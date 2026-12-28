/*
 * M15-T1-R4 FastRPC Reverse-RPC Listener Protocol & Dispatcher.
 *
 * Byte-verified against:
 *   - Mainline Linux #93 include/uapi/misc/fastrpc.h
 *   - qualcomm/fastrpc (BSD-3-Clause) protocol definitions
 *   - Offline device libraries: libadsprpc.so, libadsp_default_listener.so,
 *     libsns_registry_skel.so
 *
 * R4 additions:
 *   - Deduplicated (op, path, rc, class, mode) error/denial table so repeated
 *     denials never drown out new errors or exhaust log budgets.
 *   - Clear separation of ALLOWLIST_ENOENT vs SANDBOX_DENY vs OS_ERR.
 *   - In-process bounded denial-storm stop condition (no shell grep reliance)
 *     with distinct abort reason and exit code (4).
 */
#ifndef M15_FASTRPC_PROTO_H
#define M15_FASTRPC_PROTO_H

#include "m15_vfs.h"

#include <misc/fastrpc.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define M15_STATIC_HANDLE_REMOTECTL      0U
#define M15_STATIC_HANDLE_LISTENER       3U

#define M15_HANDLE_APPS_STD              0x1001U
#define M15_HANDLE_SNS_REGISTRY          0x1002U

#define M15_MAX_RPC_ARGS                 32U
#define M15_INIT_RPC_BUF_SZ              (64U * 1024U)
#define M15_MAX_RPC_BUF_SZ               (4U * 1024U * 1024U)

#define M15_ERR_TABLE_CAP                64U
#define M15_DEFAULT_MAX_SAME_DENIAL      32U
#define M15_DEFAULT_MAX_TOTAL_DENIALS    128U

/* Distinct process exit codes */
#define M15_EXIT_OK                      0
#define M15_EXIT_RUNTIME_ERR             1
#define M15_EXIT_USAGE_OR_INIT           2
#define M15_EXIT_DENIAL_STORM            4

/* Distinct listener loop return codes */
#define M15_LOOP_OK                      0
#define M15_LOOP_IO_ERR                  -1
#define M15_LOOP_DENIAL_STORM            -2

enum m15_abort_reason {
    M15_ABORT_NONE = 0,
    M15_ABORT_DENIAL_STORM = 1
};

/* FastRPC scalar helpers */
#define M15_SC_MAKE(method, in, out) \
    ((((uint32_t)(method) & 0x1fU) << 24) | (((uint32_t)(in) & 0xffU) << 16) | (((uint32_t)(out) & 0xffU) << 8))
#define M15_SC_METHOD(sc)                (((uint32_t)(sc) >> 24) & 0x1fU)
#define M15_SC_INBUFS(sc)                (((uint32_t)(sc) >> 16) & 0xffU)
#define M15_SC_OUTBUFS(sc)               (((uint32_t)(sc) >> 8) & 0xffU)
#define M15_SC_INHANDLES(sc)             (((uint32_t)(sc) >> 4) & 0x0fU)
#define M15_SC_OUTHANDLES(sc)            ((uint32_t)(sc) & 0x0fU)

struct m15_rpc_buf {
    uint8_t *pv;
    uint32_t len;
};

struct m15_fastrpc_transport {
    void *ctx;
    int (*invoke)(void *ctx,
                  uint32_t handle,
                  uint32_t sc,
                  struct fastrpc_invoke_args *args,
                  uint32_t n_args,
                  int *out_errno);
};

struct m15_err_entry {
    bool in_use;
    enum m15_vfs_err_class err_class;
    char op[24];
    char path[M15_VFS_PATH_MAX];
    char mode[8];
    int rc;
    uint64_t count;
    double first_ms;
    double last_ms;
};

struct m15_listener_metrics {
    uint64_t requests_total;
    uint64_t remotectl_calls;
    uint64_t remotectl_unknown_modules;
    uint64_t apps_std_calls;
    uint64_t sns_registry_calls;
    uint64_t unknown_handle_calls;
    uint64_t get_in_bufs_calls;
    uint64_t expired_retries;
    uint64_t bad_requests;
    uint64_t policy_denials_total;
    uint64_t allowlist_enoent_total;
    uint64_t os_errors_total;
    uint64_t log_lines_emitted;
    uint64_t log_lines_suppressed;
    int      loop_exit_rc;
    int      loop_exit_errno;
};

struct m15_listener_ctx {
    struct m15_fastrpc_transport transport;
    struct m15_vfs *vfs;
    FILE *log_fp;
    bool verbose;
    uint64_t start_ns;
    atomic_bool *stop_flag;
    uint32_t max_same_denial;
    uint32_t max_total_denials;
    atomic_int abort_reason;
    char storm_op[24];
    char storm_path[M15_VFS_PATH_MAX];
    char storm_mode[8];
    int  storm_rc;
    uint64_t storm_key_count;
    struct m15_err_entry err_table[M15_ERR_TABLE_CAP];
    uint32_t err_table_used;
    uint64_t err_table_overflow;
    struct m15_listener_metrics metrics;
};

/* Real kernel ioctl transport adapter */
int m15_kernel_invoke(void *ctx,
                      uint32_t handle,
                      uint32_t sc,
                      struct fastrpc_invoke_args *args,
                      uint32_t n_args,
                      int *out_errno);

/* Timing & error summary helpers */
uint64_t m15_now_ns(void);
const char *m15_err_class_str(enum m15_vfs_err_class c);
void m15_listener_print_error_summary(const struct m15_listener_ctx *lctx, FILE *fp);

/* sbuf pack/unpack helpers (exposed for unit testing) */
int m15_sbuf_unpack_in(const uint8_t *in_buf,
                       uint32_t in_len,
                       uint32_t n_in,
                       uint32_t n_out,
                       struct m15_rpc_buf *pra);
int m15_sbuf_prepare_out(uint8_t **out_buf_io,
                         uint32_t *out_cap_io,
                         uint32_t n_in,
                         uint32_t n_out,
                         struct m15_rpc_buf *pra,
                         uint32_t *out_len_out);

/* Forward RPC calls initiated by AP to sensors_pd */
int m15_adsp_listener_init2(struct m15_listener_ctx *lctx, int *out_errno);
int m15_remotectl_open(struct m15_listener_ctx *lctx,
                       const char *name,
                       uint32_t *handle_out,
                       int32_t *dlerr_out,
                       char *dlerrstr,
                       size_t dlerrstr_sz,
                       int *out_errno);
int m15_remotectl_close(struct m15_listener_ctx *lctx,
                        uint32_t handle,
                        int32_t *dlerr_out,
                        int *out_errno);
int m15_adsp_default_listener_register(struct m15_listener_ctx *lctx,
                                       uint32_t default_listener_handle,
                                       int *out_errno);

/* Reverse RPC single-request dispatcher (exposed for direct unit tests) */
int m15_dispatch_reverse_rpc(struct m15_listener_ctx *lctx,
                             uint32_t handle,
                             uint32_t sc,
                             struct m15_rpc_buf *pra);

/* Blocking listener worker loop (adsp_listener_next2 + get_in_bufs2) */
int m15_listener_loop(struct m15_listener_ctx *lctx);

#endif /* M15_FASTRPC_PROTO_H */
