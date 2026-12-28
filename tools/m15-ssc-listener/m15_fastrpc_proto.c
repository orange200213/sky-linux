#define _GNU_SOURCE
#include "m15_fastrpc_proto.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

#define M15_MAX_OK_LOG_LINES        384U
#define M15_MAX_ROUTINE_LOG_LINES    64U

uint64_t m15_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static double elapsed_ms(uint64_t start_ns, uint64_t end_ns)
{
    if (end_ns <= start_ns)
        return 0.0;
    return (double)(end_ns - start_ns) / 1000000.0;
}

const char *m15_err_class_str(enum m15_vfs_err_class c)
{
    switch (c) {
    case M15_ERR_NONE:             return "OK";
    case M15_ERR_ALLOWLIST_ENOENT: return "ALLOWLIST_ENOENT";
    case M15_ERR_SANDBOX_DENY:     return "SANDBOX_DENY";
    case M15_ERR_OS_ERR:           return "OS_ERR";
    default:                       return "UNKNOWN";
    }
}

/* Sanitize fopen mode to at most 4 standard ASCII mode chars (never content) */
static void sanitize_mode(const char *raw, char out[8])
{
    if (!raw || raw[0] == '\0') {
        out[0] = '-';
        out[1] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; raw[i] != '\0' && j < 4; i++) {
        char c = raw[i];
        if (c == 'r' || c == 'w' || c == 'a' || c == 'b' ||
            c == '+' || c == 'e' || c == 'x') {
            out[j++] = c;
        } else {
            out[0] = '?';
            out[1] = '\0';
            return;
        }
    }
    if (j == 0 || raw[j] != '\0') {
        out[0] = '?';
        out[1] = '\0';
        return;
    }
    out[j] = '\0';
}

static void record_op_result(struct m15_listener_ctx *lctx,
                             bool high_prio_ok,
                             const char *op,
                             const char *path,
                             const char *raw_mode,
                             uint64_t len,
                             int rc,
                             enum m15_vfs_err_class err_class,
                             double op_ms)
{
    if (!lctx)
        return;

    char mode_s[8];
    sanitize_mode(raw_mode, mode_s);
    const char *op_s = op ? op : "-";
    const char *path_s = (path && path[0]) ? path : "-";
    double t_ms = elapsed_ms(lctx->start_ns, m15_now_ns());

    if (rc == 0) {
        if (!lctx->log_fp)
            return;
        if (!high_prio_ok && !lctx->verbose &&
            lctx->metrics.log_lines_emitted >= M15_MAX_ROUTINE_LOG_LINES) {
            lctx->metrics.log_lines_suppressed++;
            return;
        }
        if (lctx->metrics.log_lines_emitted >= M15_MAX_OK_LOG_LINES) {
            lctx->metrics.log_lines_suppressed++;
            return;
        }
        if (mode_s[0] != '-') {
            fprintf(lctx->log_fp,
                    "[%8.3f ms] op=%-18s path=%s mode=%s len=%llu rc=0 dt=%.3fms\n",
                    t_ms, op_s, path_s, mode_s, (unsigned long long)len, op_ms);
        } else {
            fprintf(lctx->log_fp,
                    "[%8.3f ms] op=%-18s path=%s len=%llu rc=0 dt=%.3fms\n",
                    t_ms, op_s, path_s, (unsigned long long)len, op_ms);
        }
        fflush(lctx->log_fp);
        lctx->metrics.log_lines_emitted++;
        return;
    }

    /* Non-zero result: classify & deduplicate so repeated denials never drown new errors */
    if (err_class == M15_ERR_NONE)
        err_class = M15_ERR_OS_ERR;

    if (err_class == M15_ERR_ALLOWLIST_ENOENT)
        lctx->metrics.allowlist_enoent_total++;
    else if (err_class == M15_ERR_SANDBOX_DENY)
        lctx->metrics.policy_denials_total++;
    else
        lctx->metrics.os_errors_total++;

    struct m15_err_entry *found = NULL;
    for (uint32_t i = 0; i < lctx->err_table_used; i++) {
        struct m15_err_entry *e = &lctx->err_table[i];
        if (e->err_class == err_class &&
            e->rc == rc &&
            strcmp(e->op, op_s) == 0 &&
            strcmp(e->path, path_s) == 0 &&
            strcmp(e->mode, mode_s) == 0) {
            found = e;
            break;
        }
    }

    uint64_t key_count = 1;
    if (!found) {
        if (lctx->err_table_used < M15_ERR_TABLE_CAP) {
            struct m15_err_entry *e = &lctx->err_table[lctx->err_table_used++];
            memset(e, 0, sizeof(*e));
            e->in_use = true;
            e->err_class = err_class;
            snprintf(e->op, sizeof(e->op), "%s", op_s);
            snprintf(e->path, sizeof(e->path), "%s", path_s);
            snprintf(e->mode, sizeof(e->mode), "%s", mode_s);
            e->rc = rc;
            e->count = 1;
            e->first_ms = t_ms;
            e->last_ms = t_ms;
            found = e;
        } else {
            lctx->err_table_overflow++;
        }

        /* Always emit first occurrence of any distinct error/denial */
        if (lctx->log_fp) {
            fprintf(lctx->log_fp,
                    "[%8.3f ms] [FIRST] class=%-16s op=%-18s path=%s mode=%s rc=%d dt=%.3fms\n",
                    t_ms, m15_err_class_str(err_class), op_s, path_s, mode_s, rc, op_ms);
            fflush(lctx->log_fp);
            lctx->metrics.log_lines_emitted++;
        }
    } else {
        found->count++;
        found->last_ms = t_ms;
        key_count = found->count;
        lctx->metrics.log_lines_suppressed++;
    }

    /* Bounded in-process denial storm guard (only on genuine SANDBOX_DENY) */
    if (err_class == M15_ERR_SANDBOX_DENY) {
        uint32_t lim_same = lctx->max_same_denial
                            ? lctx->max_same_denial : M15_DEFAULT_MAX_SAME_DENIAL;
        uint32_t lim_total = lctx->max_total_denials
                             ? lctx->max_total_denials : M15_DEFAULT_MAX_TOTAL_DENIALS;

        if ((key_count >= lim_same || lctx->metrics.policy_denials_total >= lim_total) &&
            atomic_load(&lctx->abort_reason) == M15_ABORT_NONE) {
            atomic_store(&lctx->abort_reason, M15_ABORT_DENIAL_STORM);
            snprintf(lctx->storm_op, sizeof(lctx->storm_op), "%s", op_s);
            snprintf(lctx->storm_path, sizeof(lctx->storm_path), "%s", path_s);
            snprintf(lctx->storm_mode, sizeof(lctx->storm_mode), "%s", mode_s);
            lctx->storm_rc = rc;
            lctx->storm_key_count = key_count;
            if (lctx->stop_flag)
                atomic_store(lctx->stop_flag, true);
            if (lctx->log_fp) {
                fprintf(lctx->log_fp,
                        "[%8.3f ms] [DENIAL_STORM_STOP] op=%s path=%s mode=%s rc=%d "
                        "key_count=%llu/%u total_denials=%llu/%u\n",
                        t_ms, op_s, path_s, mode_s, rc,
                        (unsigned long long)key_count, lim_same,
                        (unsigned long long)lctx->metrics.policy_denials_total, lim_total);
                fflush(lctx->log_fp);
                lctx->metrics.log_lines_emitted++;
            }
        }
    }
}

void m15_listener_print_error_summary(const struct m15_listener_ctx *lctx, FILE *fp)
{
    if (!lctx || !fp)
        return;

    fprintf(fp, "=== ERROR AND DENIAL DEDUP SUMMARY (distinct=%u overflow=%llu) ===\n",
            lctx->err_table_used, (unsigned long long)lctx->err_table_overflow);
    if (lctx->err_table_used == 0) {
        fprintf(fp, "  (none)\n");
        return;
    }
    for (uint32_t i = 0; i < lctx->err_table_used; i++) {
        const struct m15_err_entry *e = &lctx->err_table[i];
        fprintf(fp,
                "  [%2u] class=%-16s count=%-5llu first=%.3fms last=%.3fms "
                "op=%-18s path=%s mode=%s rc=%d\n",
                i + 1U,
                m15_err_class_str(e->err_class),
                (unsigned long long)e->count,
                e->first_ms,
                e->last_ms,
                e->op,
                e->path,
                e->mode,
                e->rc);
    }
}

int m15_kernel_invoke(void *ctx,
                      uint32_t handle,
                      uint32_t sc,
                      struct fastrpc_invoke_args *args,
                      uint32_t n_args,
                      int *out_errno)
{
    (void)n_args;
    int fd = *(const int *)ctx;
    struct fastrpc_invoke inv;
    memset(&inv, 0, sizeof(inv));
    inv.handle = handle;
    inv.sc = sc;
    inv.args = (uint64_t)(uintptr_t)args;

    errno = 0;
    int rc = ioctl(fd, FASTRPC_IOCTL_INVOKE, &inv);
    int e = errno;
    if (out_errno)
        *out_errno = e;
    if (rc < 0)
        return -1;
    return rc;
}

static uint32_t align8_u32(uint32_t v, bool *overflow)
{
    if (v > UINT32_MAX - 7U) {
        *overflow = true;
        return 0;
    }
    return (v + 7U) & ~7U;
}

int m15_sbuf_unpack_in(const uint8_t *in_buf,
                       uint32_t in_len,
                       uint32_t n_in,
                       uint32_t n_out,
                       struct m15_rpc_buf *pra)
{
    if (!pra || n_in + n_out > M15_MAX_RPC_ARGS)
        return M15_AEE_EBADPARM;

    memset(pra, 0, (size_t)(n_in + n_out) * sizeof(*pra));
    uint32_t off = 0;

    for (uint32_t i = 0; i < n_in; i++) {
        if (off > in_len || in_len - off < 4U)
            return M15_AEE_EBADPARM;
        uint32_t blen = 0;
        memcpy(&blen, in_buf + off, 4U);
        off += 4U;
        if (blen > 0) {
            bool ovf = false;
            off = align8_u32(off, &ovf);
            if (ovf || off > in_len || blen > in_len - off)
                return M15_AEE_EBADPARM;
            pra[i].pv = (uint8_t *)(uintptr_t)(in_buf + off);
            pra[i].len = blen;
            off += blen;
        } else {
            pra[i].pv = NULL;
            pra[i].len = 0;
        }
    }

    for (uint32_t j = 0; j < n_out; j++) {
        if (off > in_len || in_len - off < 4U)
            return M15_AEE_EBADPARM;
        uint32_t olen = 0;
        memcpy(&olen, in_buf + off, 4U);
        off += 4U;
        if (olen > M15_MAX_RPC_BUF_SZ)
            return M15_AEE_EBADPARM;
        pra[n_in + j].pv = NULL;
        pra[n_in + j].len = olen;
    }

    return M15_AEE_SUCCESS;
}

int m15_sbuf_prepare_out(uint8_t **out_buf_io,
                         uint32_t *out_cap_io,
                         uint32_t n_in,
                         uint32_t n_out,
                         struct m15_rpc_buf *pra,
                         uint32_t *out_len_out)
{
    if (!out_buf_io || !out_cap_io || !pra || !out_len_out)
        return M15_AEE_EBADPARM;

    uint32_t total = 0;
    for (uint32_t j = 0; j < n_out; j++) {
        if (total > M15_MAX_RPC_BUF_SZ - 4U)
            return M15_AEE_ENOMEMORY;
        total += 4U;
        uint32_t olen = pra[n_in + j].len;
        if (olen > 0) {
            bool ovf = false;
            total = align8_u32(total, &ovf);
            if (ovf || olen > M15_MAX_RPC_BUF_SZ || total > M15_MAX_RPC_BUF_SZ - olen)
                return M15_AEE_ENOMEMORY;
            total += olen;
        }
    }

    if (total > *out_cap_io) {
        uint32_t new_cap = total;
        if (new_cap < M15_INIT_RPC_BUF_SZ)
            new_cap = M15_INIT_RPC_BUF_SZ;
        uint8_t *nb = realloc(*out_buf_io, new_cap);
        if (!nb)
            return M15_AEE_ENOMEMORY;
        *out_buf_io = nb;
        *out_cap_io = new_cap;
    }

    if (total > 0)
        memset(*out_buf_io, 0, total);

    uint32_t off = 0;
    for (uint32_t j = 0; j < n_out; j++) {
        uint32_t olen = pra[n_in + j].len;
        memcpy(*out_buf_io + off, &olen, 4U);
        off += 4U;
        if (olen > 0) {
            bool ovf = false;
            off = align8_u32(off, &ovf);
            pra[n_in + j].pv = *out_buf_io + off;
            off += olen;
        } else {
            pra[n_in + j].pv = NULL;
        }
    }

    *out_len_out = total;
    return M15_AEE_SUCCESS;
}

static bool valid_cstr_arg(const struct m15_rpc_buf *arg, uint32_t claimed_len)
{
    if (!arg || !arg->pv || claimed_len == 0 || claimed_len > arg->len)
        return false;
    return arg->pv[claimed_len - 1U] == '\0';
}

/* Forward calls to DSP */
int m15_adsp_listener_init2(struct m15_listener_ctx *lctx, int *out_errno)
{
    if (!lctx || !lctx->transport.invoke)
        return -1;
    uint32_t sc = M15_SC_MAKE(3, 0, 0); /* 0x03000000 */
    return lctx->transport.invoke(lctx->transport.ctx,
                                  M15_STATIC_HANDLE_LISTENER,
                                  sc, NULL, 0, out_errno);
}

int m15_remotectl_open(struct m15_listener_ctx *lctx,
                       const char *name,
                       uint32_t *handle_out,
                       int32_t *dlerr_out,
                       char *dlerrstr,
                       size_t dlerrstr_sz,
                       int *out_errno)
{
    if (!lctx || !lctx->transport.invoke || !name || !handle_out)
        return -1;

    uint32_t name_len = (uint32_t)(strlen(name) + 1U);
    char local_err[256];
    memset(local_err, 0, sizeof(local_err));
    uint32_t err_cap = 255U;

    uint32_t in0[2] = { name_len, err_cap };
    uint32_t out0[2] = { 0, 0 };

    struct fastrpc_invoke_args args[4];
    memset(args, 0, sizeof(args));
    args[0].ptr = (uint64_t)(uintptr_t)in0;
    args[0].length = sizeof(in0);
    args[0].fd = -1;
    args[1].ptr = (uint64_t)(uintptr_t)name;
    args[1].length = name_len;
    args[1].fd = -1;
    args[2].ptr = (uint64_t)(uintptr_t)out0;
    args[2].length = sizeof(out0);
    args[2].fd = -1;
    args[3].ptr = (uint64_t)(uintptr_t)local_err;
    args[3].length = err_cap;
    args[3].fd = -1;

    uint32_t sc = M15_SC_MAKE(0, 2, 2); /* 0x00020200 */
    int rc = lctx->transport.invoke(lctx->transport.ctx,
                                    M15_STATIC_HANDLE_REMOTECTL,
                                    sc, args, 4, out_errno);
    *handle_out = out0[0];
    if (dlerr_out)
        *dlerr_out = (int32_t)out0[1];
    if (dlerrstr && dlerrstr_sz > 0) {
        local_err[255] = '\0';
        snprintf(dlerrstr, dlerrstr_sz, "%s", local_err);
    }
    return rc;
}

int m15_remotectl_close(struct m15_listener_ctx *lctx,
                        uint32_t handle,
                        int32_t *dlerr_out,
                        int *out_errno)
{
    if (!lctx || !lctx->transport.invoke)
        return -1;

    char local_err[256];
    memset(local_err, 0, sizeof(local_err));
    uint32_t in0[2] = { handle, 255U };
    int32_t out0 = 0;

    struct fastrpc_invoke_args args[3];
    memset(args, 0, sizeof(args));
    args[0].ptr = (uint64_t)(uintptr_t)in0;
    args[0].length = sizeof(in0);
    args[0].fd = -1;
    args[1].ptr = (uint64_t)(uintptr_t)&out0;
    args[1].length = sizeof(out0);
    args[1].fd = -1;
    args[2].ptr = (uint64_t)(uintptr_t)local_err;
    args[2].length = 255U;
    args[2].fd = -1;

    uint32_t sc = M15_SC_MAKE(1, 1, 2); /* 0x01010200 */
    int rc = lctx->transport.invoke(lctx->transport.ctx,
                                    M15_STATIC_HANDLE_REMOTECTL,
                                    sc, args, 3, out_errno);
    if (dlerr_out)
        *dlerr_out = out0;
    return rc;
}

int m15_adsp_default_listener_register(struct m15_listener_ctx *lctx,
                                       uint32_t default_listener_handle,
                                       int *out_errno)
{
    if (!lctx || !lctx->transport.invoke)
        return -1;
    uint32_t sc = M15_SC_MAKE(0, 0, 0); /* 0x00000000 */
    return lctx->transport.invoke(lctx->transport.ctx,
                                  default_listener_handle,
                                  sc, NULL, 0, out_errno);
}

/* Reverse-RPC: apps_remotectl (handle == 0) */
static int handle_apps_remotectl(struct m15_listener_ctx *lctx,
                                 uint32_t sc,
                                 struct m15_rpc_buf *pra)
{
    uint64_t t0 = m15_now_ns();
    uint32_t method = M15_SC_METHOD(sc);
    uint32_t n_in = M15_SC_INBUFS(sc);
    uint32_t n_out = M15_SC_OUTBUFS(sc);
    lctx->metrics.remotectl_calls++;

    if (method == 0) {
        if (n_in + n_out < 4 || n_in < 2 || pra[0].len < 8 || pra[n_in].len < 8)
            return M15_AEE_EBADPARM;

        uint32_t name_len = 0, dlerr_max = 0;
        memcpy(&name_len, pra[0].pv, 4);
        memcpy(&dlerr_max, pra[0].pv + 4, 4);
        if (!valid_cstr_arg(&pra[1], name_len))
            return M15_AEE_EBADPARM;
        if (pra[n_in + 1].len < dlerr_max)
            return M15_AEE_EBADPARM;

        const char *mod_name = (const char *)pra[1].pv;
        uint32_t out_handle = 0;
        int32_t dlerr = 0;
        int rc = M15_AEE_SUCCESS;
        enum m15_vfs_err_class ecls = M15_ERR_NONE;

        if (strcmp(mod_name, "apps_std") == 0 || strstr(mod_name, "apps_std") != NULL) {
            out_handle = M15_HANDLE_APPS_STD;
        } else if (strcmp(mod_name, "sns_registry") == 0 || strstr(mod_name, "sns_registry") != NULL) {
            out_handle = M15_HANDLE_SNS_REGISTRY;
        } else {
            lctx->metrics.remotectl_unknown_modules++;
            dlerr = M15_AEE_EUNSUPPORTED;
            rc = M15_AEE_EUNSUPPORTED;
            ecls = M15_ERR_SANDBOX_DENY;
            if (dlerr_max > 1 && pra[n_in + 1].pv) {
                snprintf((char *)pra[n_in + 1].pv, dlerr_max, "sandbox: module refused");
            }
        }

        memcpy(pra[n_in].pv, &out_handle, 4);
        memcpy(pra[n_in].pv + 4, &dlerr, 4);
        record_op_result(lctx, true, "remotectl_open", mod_name, NULL,
                         out_handle, rc, ecls, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }

    if (method == 1) {
        if (n_in + n_out < 3 || n_in < 1 || pra[0].len < 8 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t h = 0;
        memcpy(&h, pra[0].pv, 4);
        int32_t dlerr = 0;
        int rc = (h == M15_HANDLE_APPS_STD || h == M15_HANDLE_SNS_REGISTRY)
                 ? M15_AEE_SUCCESS : M15_AEE_EBADPARM;
        memcpy(pra[n_in].pv, &dlerr, 4);
        record_op_result(lctx, true, "remotectl_close", NULL, NULL, h, rc,
                         rc == 0 ? M15_ERR_NONE : M15_ERR_OS_ERR,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }

    return M15_AEE_EUNSUPPORTED;
}

/* Reverse-RPC: sns_registry_get_property (handle == M15_HANDLE_SNS_REGISTRY) */
static int handle_sns_registry(struct m15_listener_ctx *lctx,
                               uint32_t sc,
                               struct m15_rpc_buf *pra)
{
    uint64_t t0 = m15_now_ns();
    uint32_t method = M15_SC_METHOD(sc);
    uint32_t n_in = M15_SC_INBUFS(sc);
    uint32_t n_out = M15_SC_OUTBUFS(sc);
    lctx->metrics.sns_registry_calls++;

    if (method != 0)
        return M15_AEE_EUNSUPPORTED;
    if (n_in + n_out < 3 || n_in < 2 || n_out < 1 || pra[0].len < 8)
        return M15_AEE_EBADPARM;

    uint32_t name_len = 0, val_max_len = 0;
    memcpy(&name_len, pra[0].pv, 4);
    memcpy(&val_max_len, pra[0].pv + 4, 4);
    if (!valid_cstr_arg(&pra[1], name_len))
        return M15_AEE_EBADPARM;
    /* libsns_registry_skel.so requires val_max_len > 0x5b (>= 92) */
    if (val_max_len < 92U || pra[n_in].len < val_max_len)
        return M15_AEE_EBADPARM;

    const char *prop_name = (const char *)pra[1].pv;
    /* Verified unset on this device: return empty string "", never fabricate */
    memset(pra[n_in].pv, 0, val_max_len);
    record_op_result(lctx, true, "sns_get_property", prop_name, NULL, 0,
                     M15_AEE_SUCCESS, M15_ERR_NONE, elapsed_ms(t0, m15_now_ns()));
    return M15_AEE_SUCCESS;
}

/* Reverse-RPC: apps_std (handle == M15_HANDLE_APPS_STD) */
static int handle_apps_std(struct m15_listener_ctx *lctx,
                           uint32_t sc,
                           struct m15_rpc_buf *pra)
{
    uint64_t t0 = m15_now_ns();
    uint32_t method = M15_SC_METHOD(sc);
    uint32_t n_in = M15_SC_INBUFS(sc);
    uint32_t n_out = M15_SC_OUTBUFS(sc);
    uint32_t total = n_in + n_out;
    struct m15_vfs *vfs = lctx->vfs;
    char norm[M15_VFS_PATH_MAX];
    norm[0] = '\0';

    lctx->metrics.apps_std_calls++;

    /* QAIC extended method IDs (>= 31): real method ID is in pra[0].pv[0..3] */
    if (method == 31U) {
        if (n_in == 0 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t ext_method = 0;
        memcpy(&ext_method, pra[0].pv, 4);

        if (ext_method == 31U) {
            /* apps_std_stat */
            if (total < 3 || n_in < 2 || n_out < 1 || pra[0].len < 8 ||
                pra[n_in].len < sizeof(struct m15_apps_std_stat))
                return M15_AEE_EBADPARM;
            uint32_t name_len = 0;
            memcpy(&name_len, pra[0].pv + 4, 4);
            if (!valid_cstr_arg(&pra[1], name_len))
                return M15_AEE_EBADPARM;
            const char *path = (const char *)pra[1].pv;
            struct m15_apps_std_stat st;
            int rc = m15_vfs_stat(vfs, path, &st, norm, sizeof(norm));
            if (rc == 0)
                memcpy(pra[n_in].pv, &st, sizeof(st));
            record_op_result(lctx, false, "apps_std_stat",
                             norm[0] ? norm : path, NULL,
                             rc == 0 ? st.size : 0, rc, vfs->last_err_class,
                             elapsed_ms(t0, m15_now_ns()));
            return rc;
        }

        if (ext_method == 32U) {
            /* apps_std_ftrunc */
            if (total < 1 || pra[0].len < 12)
                return M15_AEE_EBADPARM;
            uint32_t sin = 0;
            int32_t off = 0;
            memcpy(&sin, pra[0].pv + 4, 4);
            memcpy(&off, pra[0].pv + 8, 4);
            int rc = m15_vfs_ftrunc(vfs, sin, off);
            record_op_result(lctx, false, "apps_std_ftrunc", NULL, NULL,
                             off >= 0 ? (uint64_t)off : 0, rc, vfs->last_err_class,
                             elapsed_ms(t0, m15_now_ns()));
            return rc;
        }

        if (ext_method == 33U) {
            /* apps_std_frename */
            if (total < 3 || n_in < 3 || pra[0].len < 12)
                return M15_AEE_EBADPARM;
            uint32_t old_len = 0, new_len = 0;
            memcpy(&old_len, pra[0].pv + 4, 4);
            memcpy(&new_len, pra[0].pv + 8, 4);
            if (!valid_cstr_arg(&pra[1], old_len) || !valid_cstr_arg(&pra[2], new_len))
                return M15_AEE_EBADPARM;
            char n2[M15_VFS_PATH_MAX];
            n2[0] = '\0';
            int rc = m15_vfs_frename(vfs,
                                     (const char *)pra[1].pv,
                                     (const char *)pra[2].pv,
                                     norm, sizeof(norm), n2, sizeof(n2));
            record_op_result(lctx, true, "apps_std_frename",
                             n2[0] ? n2 : (const char *)pra[2].pv, NULL,
                             0, rc, vfs->last_err_class,
                             elapsed_ms(t0, m15_now_ns()));
            return rc;
        }

        return M15_AEE_EUNSUPPORTED;
    }

    switch (method) {
    case 0: { /* fopen */
        if (total < 4 || n_in < 3 || n_out < 1 || pra[0].len < 8 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t name_len = 0, mode_len = 0;
        memcpy(&name_len, pra[0].pv, 4);
        memcpy(&mode_len, pra[0].pv + 4, 4);
        if (!valid_cstr_arg(&pra[1], name_len) || !valid_cstr_arg(&pra[2], mode_len))
            return M15_AEE_EBADPARM;
        const char *mode_s = (const char *)pra[2].pv;
        uint32_t sin = 0;
        int rc = m15_vfs_fopen(vfs, (const char *)pra[1].pv, mode_s,
                               &sin, norm, sizeof(norm));
        if (rc == 0)
            memcpy(pra[n_in].pv, &sin, 4);
        record_op_result(lctx, true, "apps_std_fopen",
                         norm[0] ? norm : (const char *)pra[1].pv, mode_s,
                         sin, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 1: { /* freopen */
        if (total < 4 || n_in < 3 || n_out < 1 || pra[0].len < 12 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, name_len = 0, mode_len = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&name_len, pra[0].pv + 4, 4);
        memcpy(&mode_len, pra[0].pv + 8, 4);
        if (!valid_cstr_arg(&pra[1], name_len) || !valid_cstr_arg(&pra[2], mode_len))
            return M15_AEE_EBADPARM;
        const char *mode_s = (const char *)pra[2].pv;
        uint32_t sout = 0;
        int rc = m15_vfs_freopen(vfs, sin, (const char *)pra[1].pv, mode_s,
                                 &sout, norm, sizeof(norm));
        if (rc == 0)
            memcpy(pra[n_in].pv, &sout, 4);
        record_op_result(lctx, true, "apps_std_freopen",
                         norm[0] ? norm : (const char *)pra[1].pv, mode_s,
                         sout, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 2: /* fflush */
    case 23: { /* fsync */
        if (total < 1 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_fflush(vfs, sin);
        record_op_result(lctx, false,
                         method == 2 ? "apps_std_fflush" : "apps_std_fsync",
                         NULL, NULL, sin, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 3: { /* fclose */
        if (total < 1 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_fclose(vfs, sin);
        record_op_result(lctx, false, "apps_std_fclose", NULL, NULL, sin, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 4: { /* fread */
        if (total < 3 || n_in < 1 || n_out < 2 || pra[0].len < 8 || pra[n_in].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, req_len = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&req_len, pra[0].pv + 4, 4);
        if (pra[n_in + 1].len < req_len)
            return M15_AEE_EBADPARM;
        uint32_t bread = 0, beof = 0;
        int rc = m15_vfs_fread(vfs, sin, pra[n_in + 1].pv, req_len, &bread, &beof);
        if (rc == 0) {
            memcpy(pra[n_in].pv, &bread, 4);
            memcpy(pra[n_in].pv + 4, &beof, 4);
        }
        record_op_result(lctx, false, "apps_std_fread", NULL, NULL, bread, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 5: { /* fwrite */
        if (total < 3 || n_in < 2 || n_out < 1 || pra[0].len < 8 || pra[n_in].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, req_len = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&req_len, pra[0].pv + 4, 4);
        if (pra[1].len < req_len)
            return M15_AEE_EBADPARM;
        uint32_t bwritten = 0, beof = 0;
        int rc = m15_vfs_fwrite(vfs, sin, pra[1].pv, req_len, &bwritten, &beof);
        if (rc == 0) {
            memcpy(pra[n_in].pv, &bwritten, 4);
            memcpy(pra[n_in].pv + 4, &beof, 4);
        }
        record_op_result(lctx, false, "apps_std_fwrite", NULL, NULL, bwritten, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 6: { /* fgetpos */
        if (total < 3 || n_in < 1 || n_out < 2 || pra[0].len < 8 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, cap = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&cap, pra[0].pv + 4, 4);
        if (pra[n_in + 1].len < cap)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0;
        int rc = m15_vfs_fgetpos(vfs, sin, pra[n_in + 1].pv, cap, &plen);
        if (rc == 0)
            memcpy(pra[n_in].pv, &plen, 4);
        return rc;
    }
    case 7: { /* fsetpos */
        if (total < 2 || n_in < 2 || pra[0].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, plen = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&plen, pra[0].pv + 4, 4);
        if (pra[1].len < plen)
            return M15_AEE_EBADPARM;
        return m15_vfs_fsetpos(vfs, sin, pra[1].pv, plen);
    }
    case 8: { /* ftell */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        int32_t pos = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_ftell(vfs, sin, &pos);
        if (rc == 0)
            memcpy(pra[n_in].pv, &pos, 4);
        return rc;
    }
    case 9: { /* fseek */
        if (total < 1 || pra[0].len < 12)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, whence = 0;
        int32_t off = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&off, pra[0].pv + 4, 4);
        memcpy(&whence, pra[0].pv + 8, 4);
        return m15_vfs_fseek(vfs, sin, off, whence);
    }
    case 10: { /* flen (u64) */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        uint64_t flen = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_flen(vfs, sin, &flen);
        if (rc == 0)
            memcpy(pra[n_in].pv, &flen, 8);
        return rc;
    }
    case 11: { /* rewind */
        if (total < 1 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        memcpy(&sin, pra[0].pv, 4);
        return m15_vfs_rewind(vfs, sin);
    }
    case 12: { /* feof */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        int32_t beof = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_feof(vfs, sin, &beof);
        if (rc == 0)
            memcpy(pra[n_in].pv, &beof, 4);
        return rc;
    }
    case 13: { /* ferror */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        int32_t ferr = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_ferror(vfs, sin, &ferr);
        if (rc == 0)
            memcpy(pra[n_in].pv, &ferr, 4);
        return rc;
    }
    case 14: { /* clearerr */
        if (total < 1 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        memcpy(&sin, pra[0].pv, 4);
        return m15_vfs_clearerr(vfs, sin);
    }
    case 15: { /* print_string: count only, never echo arbitrary payload */
        if (total < 2 || n_in < 2 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t slen = 0;
        memcpy(&slen, pra[0].pv, 4);
        if (!valid_cstr_arg(&pra[1], slen))
            return M15_AEE_EBADPARM;
        record_op_result(lctx, false, "apps_std_puts", NULL, NULL, slen, 0,
                         M15_ERR_NONE, elapsed_ms(t0, m15_now_ns()));
        return M15_AEE_SUCCESS;
    }
    case 16: { /* getenv: refused to prevent host env leakage */
        record_op_result(lctx, false, "apps_std_getenv", NULL, NULL, 0,
                         M15_AEE_ENOSUCH, M15_ERR_SANDBOX_DENY,
                         elapsed_ms(t0, m15_now_ns()));
        return M15_AEE_ENOSUCH;
    }
    case 17: /* setenv */
    case 18: /* unsetenv */
    case 21: { /* get_search_paths_with_env */
        record_op_result(lctx, false, "apps_std_env_deny", NULL, NULL, method,
                         M15_AEE_EUNSUPPORTED, M15_ERR_SANDBOX_DENY,
                         elapsed_ms(t0, m15_now_ns()));
        return M15_AEE_EUNSUPPORTED;
    }
    case 19: { /* fopen_with_env: only absolute allowlisted paths via sandbox */
        if (total < 6 || n_in < 5 || n_out < 1 || pra[0].len < 16 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t env_len = 0, delim_len = 0, name_len = 0, mode_len = 0;
        memcpy(&env_len, pra[0].pv, 4);
        memcpy(&delim_len, pra[0].pv + 4, 4);
        memcpy(&name_len, pra[0].pv + 8, 4);
        memcpy(&mode_len, pra[0].pv + 12, 4);
        if (!valid_cstr_arg(&pra[1], env_len) ||
            !valid_cstr_arg(&pra[2], delim_len) ||
            !valid_cstr_arg(&pra[3], name_len) ||
            !valid_cstr_arg(&pra[4], mode_len))
            return M15_AEE_EBADPARM;
        const char *mode_s = (const char *)pra[4].pv;
        uint32_t sin = 0;
        int rc = m15_vfs_fopen(vfs, (const char *)pra[3].pv, mode_s,
                               &sin, norm, sizeof(norm));
        if (rc == 0)
            memcpy(pra[n_in].pv, &sin, 4);
        record_op_result(lctx, true, "apps_std_fopen_env",
                         norm[0] ? norm : (const char *)pra[3].pv, mode_s,
                         sin, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 20: { /* fgets */
        if (total < 3 || n_in < 1 || n_out < 2 || pra[0].len < 8 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0, cap = 0;
        memcpy(&sin, pra[0].pv, 4);
        memcpy(&cap, pra[0].pv + 4, 4);
        if (pra[n_in + 1].len < cap)
            return M15_AEE_EBADPARM;
        uint32_t beof = 0;
        int rc = m15_vfs_fgets(vfs, sin, (char *)pra[n_in + 1].pv, cap, &beof);
        if (rc == 0)
            memcpy(pra[n_in].pv, &beof, 4);
        record_op_result(lctx, false, "apps_std_fgets", NULL, NULL, cap, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 22: { /* fileExists */
        if (total < 3 || n_in < 2 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 1)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0;
        memcpy(&plen, pra[0].pv, 4);
        if (!valid_cstr_arg(&pra[1], plen))
            return M15_AEE_EBADPARM;
        uint8_t exists = 0;
        int rc = m15_vfs_file_exists(vfs, (const char *)pra[1].pv, &exists,
                                     norm, sizeof(norm));
        if (rc == 0)
            pra[n_in].pv[0] = exists;
        record_op_result(lctx, false, "apps_std_exists",
                         norm[0] ? norm : (const char *)pra[1].pv, NULL,
                         exists, rc, M15_ERR_NONE, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 24: { /* fremove */
        if (total < 2 || n_in < 2 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0;
        memcpy(&plen, pra[0].pv, 4);
        if (!valid_cstr_arg(&pra[1], plen))
            return M15_AEE_EBADPARM;
        int rc = m15_vfs_fremove(vfs, (const char *)pra[1].pv, norm, sizeof(norm));
        record_op_result(lctx, true, "apps_std_fremove",
                         norm[0] ? norm : (const char *)pra[1].pv, NULL,
                         0, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 25: { /* fstat_size (u32) */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t sin = 0;
        uint64_t flen = 0;
        memcpy(&sin, pra[0].pv, 4);
        int rc = m15_vfs_flen(vfs, sin, &flen);
        if (rc == 0) {
            uint32_t sz32 = (flen > UINT32_MAX) ? UINT32_MAX : (uint32_t)flen;
            memcpy(pra[n_in].pv, &sz32, 4);
        }
        return rc;
    }
    case 26: { /* opendir (u64 handle) */
        if (total < 3 || n_in < 2 || n_out < 1 || pra[0].len < 4 || pra[n_in].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0;
        memcpy(&plen, pra[0].pv, 4);
        if (!valid_cstr_arg(&pra[1], plen))
            return M15_AEE_EBADPARM;
        uint64_t dh = 0;
        int rc = m15_vfs_opendir(vfs, (const char *)pra[1].pv, &dh, norm, sizeof(norm));
        if (rc == 0)
            memcpy(pra[n_in].pv, &dh, 8);
        record_op_result(lctx, true, "apps_std_opendir",
                         norm[0] ? norm : (const char *)pra[1].pv, NULL,
                         dh, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 27: { /* closedir (u64 handle) */
        if (total < 1 || pra[0].len < 8)
            return M15_AEE_EBADPARM;
        uint64_t dh = 0;
        memcpy(&dh, pra[0].pv, 8);
        int rc = m15_vfs_closedir(vfs, dh);
        record_op_result(lctx, false, "apps_std_closedir", NULL, NULL, dh, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 28: { /* readdir (264B dirent + bEOF) */
        if (total < 2 || n_in < 1 || n_out < 1 || pra[0].len < 8 ||
            pra[n_in].len < sizeof(struct m15_apps_std_dirent_wire))
            return M15_AEE_EBADPARM;
        uint64_t dh = 0;
        memcpy(&dh, pra[0].pv, 8);
        struct m15_apps_std_dirent_wire ent;
        int rc = m15_vfs_readdir(vfs, dh, &ent);
        if (rc == 0)
            memcpy(pra[n_in].pv, &ent, sizeof(ent));
        record_op_result(lctx, false, "apps_std_readdir",
                         (rc == 0 && !ent.beof) ? ent.name : NULL, NULL,
                         (rc == 0) ? (uint64_t)ent.beof : 0, rc,
                         vfs->last_err_class, elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 29: { /* mkdir */
        if (total < 2 || n_in < 2 || pra[0].len < 8)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0, mode = 0;
        memcpy(&plen, pra[0].pv, 4);
        memcpy(&mode, pra[0].pv + 4, 4);
        if (!valid_cstr_arg(&pra[1], plen))
            return M15_AEE_EBADPARM;
        int rc = m15_vfs_mkdir(vfs, (const char *)pra[1].pv, mode, norm, sizeof(norm));
        record_op_result(lctx, true, "apps_std_mkdir",
                         norm[0] ? norm : (const char *)pra[1].pv, NULL,
                         mode, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    case 30: { /* rmdir */
        if (total < 2 || n_in < 2 || pra[0].len < 4)
            return M15_AEE_EBADPARM;
        uint32_t plen = 0;
        memcpy(&plen, pra[0].pv, 4);
        if (!valid_cstr_arg(&pra[1], plen))
            return M15_AEE_EBADPARM;
        int rc = m15_vfs_rmdir(vfs, (const char *)pra[1].pv, norm, sizeof(norm));
        record_op_result(lctx, true, "apps_std_rmdir",
                         norm[0] ? norm : (const char *)pra[1].pv, NULL,
                         0, rc, vfs->last_err_class,
                         elapsed_ms(t0, m15_now_ns()));
        return rc;
    }
    default:
        return M15_AEE_EUNSUPPORTED;
    }
}

int m15_dispatch_reverse_rpc(struct m15_listener_ctx *lctx,
                             uint32_t handle,
                             uint32_t sc,
                             struct m15_rpc_buf *pra)
{
    if (!lctx || !lctx->vfs || !pra)
        return M15_AEE_EBADPARM;

    if (M15_SC_INHANDLES(sc) != 0 || M15_SC_OUTHANDLES(sc) != 0) {
        lctx->metrics.bad_requests++;
        record_op_result(lctx, false, "bad_sc_handles", NULL, NULL, sc,
                         M15_AEE_EBADPARM, M15_ERR_SANDBOX_DENY, 0.0);
        return M15_AEE_EBADPARM;
    }

    if (handle == M15_STATIC_HANDLE_REMOTECTL)
        return handle_apps_remotectl(lctx, sc, pra);
    if (handle == M15_HANDLE_APPS_STD)
        return handle_apps_std(lctx, sc, pra);
    if (handle == M15_HANDLE_SNS_REGISTRY)
        return handle_sns_registry(lctx, sc, pra);

    lctx->metrics.unknown_handle_calls++;
    record_op_result(lctx, false, "unknown_handle", NULL, NULL, handle,
                     M15_AEE_EUNSUPPORTED, M15_ERR_SANDBOX_DENY, 0.0);
    return M15_AEE_EUNSUPPORTED;
}

static int call_get_in_bufs2(struct m15_listener_ctx *lctx,
                             uint32_t ctx,
                             uint32_t offset,
                             uint8_t *dst,
                             uint32_t rem,
                             int *out_errno)
{
    uint32_t in0[3] = { ctx, offset, rem };
    uint32_t out0 = 0;

    struct fastrpc_invoke_args args[3];
    memset(args, 0, sizeof(args));
    args[0].ptr = (uint64_t)(uintptr_t)in0;
    args[0].length = sizeof(in0);
    args[0].fd = -1;
    args[1].ptr = (uint64_t)(uintptr_t)&out0;
    args[1].length = sizeof(out0);
    args[1].fd = -1;
    args[2].ptr = (uint64_t)(uintptr_t)dst;
    args[2].length = rem;
    args[2].fd = -1;

    lctx->metrics.get_in_bufs_calls++;
    uint32_t sc = M15_SC_MAKE(5, 1, 2); /* 0x05010200 */
    return lctx->transport.invoke(lctx->transport.ctx,
                                  M15_STATIC_HANDLE_LISTENER,
                                  sc, args, 3, out_errno);
}

int m15_listener_loop(struct m15_listener_ctx *lctx)
{
    if (!lctx || !lctx->transport.invoke || !lctx->vfs)
        return M15_LOOP_IO_ERR;

    uint32_t in_cap = M15_INIT_RPC_BUF_SZ;
    uint32_t out_cap = M15_INIT_RPC_BUF_SZ;
    uint8_t *in_buf = malloc(in_cap);
    uint8_t *out_buf = malloc(out_cap);
    if (!in_buf || !out_buf) {
        free(in_buf);
        free(out_buf);
        lctx->metrics.loop_exit_rc = M15_AEE_ENOMEMORY;
        return M15_LOOP_IO_ERR;
    }

    uint32_t prev_ctx = 0;
    int32_t prev_result = -1;
    uint32_t out_len = 0;
    int exit_rc = M15_LOOP_OK;

    for (;;) {
        if (atomic_load(&lctx->abort_reason) == M15_ABORT_DENIAL_STORM) {
            exit_rc = M15_LOOP_DENIAL_STORM;
            break;
        }
        if (lctx->stop_flag && atomic_load(lctx->stop_flag)) {
            exit_rc = M15_LOOP_OK;
            break;
        }

        uint32_t in0[4] = {
            prev_ctx,
            (uint32_t)prev_result,
            (prev_result == 0) ? out_len : 0U,
            in_cap
        };
        uint32_t out0[4] = { 0, 0, 0, 0 };

        struct fastrpc_invoke_args args[4];
        memset(args, 0, sizeof(args));
        args[0].ptr = (uint64_t)(uintptr_t)in0;
        args[0].length = sizeof(in0);
        args[0].fd = -1;
        args[1].ptr = (prev_result == 0 && out_len > 0)
                      ? (uint64_t)(uintptr_t)out_buf : 0;
        args[1].length = (prev_result == 0) ? out_len : 0U;
        args[1].fd = -1;
        args[2].ptr = (uint64_t)(uintptr_t)out0;
        args[2].length = sizeof(out0);
        args[2].fd = -1;
        args[3].ptr = (uint64_t)(uintptr_t)in_buf;
        args[3].length = in_cap;
        args[3].fd = -1;

        int io_err = 0;
        uint32_t next_sc = M15_SC_MAKE(4, 2, 2); /* 0x04020200 */
        int rc = lctx->transport.invoke(lctx->transport.ctx,
                                        M15_STATIC_HANDLE_LISTENER,
                                        next_sc, args, 4, &io_err);
        if (rc < 0) {
            lctx->metrics.loop_exit_rc = rc;
            lctx->metrics.loop_exit_errno = io_err;
            if (atomic_load(&lctx->abort_reason) == M15_ABORT_DENIAL_STORM) {
                exit_rc = M15_LOOP_DENIAL_STORM;
            } else if (io_err == EINTR && lctx->stop_flag && atomic_load(lctx->stop_flag)) {
                record_op_result(lctx, true, "listener_wakeup", NULL, NULL, 0, 0,
                                 M15_ERR_NONE, 0.0);
                exit_rc = M15_LOOP_OK;
            } else {
                record_op_result(lctx, false, "listener_next_err", NULL, NULL, 0,
                                 io_err ? io_err : -1, M15_ERR_OS_ERR, 0.0);
                exit_rc = M15_LOOP_IO_ERR;
            }
            break;
        }
        if (rc == M15_AEE_EEXPIRED) {
            lctx->metrics.expired_retries++;
            prev_ctx = 0;
            prev_result = -1;
            out_len = 0;
            if (lctx->stop_flag && atomic_load(lctx->stop_flag)) {
                exit_rc = M15_LOOP_OK;
                break;
            }
            continue;
        }
        if (rc != 0) {
            lctx->metrics.loop_exit_rc = rc;
            lctx->metrics.loop_exit_errno = io_err;
            record_op_result(lctx, false, "listener_next_aee", NULL, NULL, 0,
                             rc, M15_ERR_OS_ERR, 0.0);
            exit_rc = M15_LOOP_IO_ERR;
            break;
        }

        uint32_t ctx = out0[0];
        uint32_t handle = out0[1];
        uint32_t sc = out0[2];
        uint32_t in_req = out0[3];
        lctx->metrics.requests_total++;

        if (in_req > M15_MAX_RPC_BUF_SZ) {
            lctx->metrics.bad_requests++;
            record_op_result(lctx, false, "rpc_oversize", NULL, NULL, in_req,
                             M15_AEE_ENOMEMORY, M15_ERR_SANDBOX_DENY, 0.0);
            prev_ctx = ctx;
            prev_result = M15_AEE_ENOMEMORY;
            out_len = 0;
            continue;
        }

        if (in_req > in_cap) {
            uint8_t *nb = realloc(in_buf, in_req);
            if (!nb) {
                prev_ctx = ctx;
                prev_result = M15_AEE_ENOMEMORY;
                out_len = 0;
                continue;
            }
            in_buf = nb;
            uint32_t rem = in_req - in_cap;
            int g_err = 0;
            int grc = call_get_in_bufs2(lctx, ctx, in_cap, in_buf + in_cap, rem, &g_err);
            in_cap = in_req;
            if (grc != 0) {
                record_op_result(lctx, false, "get_in_bufs2_err", NULL, NULL, in_req,
                                 grc < 0 ? g_err : grc, M15_ERR_OS_ERR, 0.0);
                prev_ctx = ctx;
                prev_result = (grc > 0) ? grc : M15_AEE_EFAILED;
                out_len = 0;
                continue;
            }
        }

        if (M15_SC_INHANDLES(sc) != 0 || M15_SC_OUTHANDLES(sc) != 0) {
            lctx->metrics.bad_requests++;
            record_op_result(lctx, false, "bad_sc_handles", NULL, NULL, sc,
                             M15_AEE_EBADPARM, M15_ERR_SANDBOX_DENY, 0.0);
            prev_ctx = ctx;
            prev_result = M15_AEE_EBADPARM;
            out_len = 0;
            continue;
        }

        uint32_t n_in = M15_SC_INBUFS(sc);
        uint32_t n_out = M15_SC_OUTBUFS(sc);
        struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];

        int urc = m15_sbuf_unpack_in(in_buf, in_req, n_in, n_out, pra);
        if (urc != 0) {
            lctx->metrics.bad_requests++;
            record_op_result(lctx, false, "bad_sbuf_in", NULL, NULL, in_req,
                             urc, M15_ERR_SANDBOX_DENY, 0.0);
            prev_ctx = ctx;
            prev_result = urc;
            out_len = 0;
            continue;
        }

        uint32_t prepared_out_len = 0;
        int prc = m15_sbuf_prepare_out(&out_buf, &out_cap, n_in, n_out,
                                       pra, &prepared_out_len);
        if (prc != 0) {
            prev_ctx = ctx;
            prev_result = prc;
            out_len = 0;
            continue;
        }

        int drc = m15_dispatch_reverse_rpc(lctx, handle, sc, pra);
        prev_ctx = ctx;
        prev_result = drc;
        out_len = (drc == 0) ? prepared_out_len : 0U;
    }

    free(in_buf);
    free(out_buf);
    return exit_rc;
}
