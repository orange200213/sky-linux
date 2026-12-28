#define _GNU_SOURCE
#include "m15_fastrpc_proto.h"
#include "m15_vfs.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_tests_run = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* Helper: pack an sbuf request identical to DSP adsp_listener_next2 output */
static uint32_t pack_sbuf_in(uint8_t *dst, uint32_t cap,
                             const void *const *in_ptrs, const uint32_t *in_lens, uint32_t n_in,
                             const uint32_t *out_lens, uint32_t n_out)
{
    uint32_t off = 0;
    for (uint32_t i = 0; i < n_in; i++) {
        CHECK(off + 4 <= cap);
        memcpy(dst + off, &in_lens[i], 4);
        off += 4;
        if (in_lens[i] > 0) {
            off = (off + 7U) & ~7U;
            CHECK(off + in_lens[i] <= cap);
            memcpy(dst + off, in_ptrs[i], in_lens[i]);
            off += in_lens[i];
        }
    }
    for (uint32_t j = 0; j < n_out; j++) {
        CHECK(off + 4 <= cap);
        memcpy(dst + off, &out_lens[j], 4);
        off += 4;
    }
    return off;
}

/* Helper: invoke reverse-RPC dispatcher through full sbuf unpack/pack cycle */
static int call_rpc_sbuf(struct m15_listener_ctx *lctx,
                         uint32_t handle,
                         uint32_t sc,
                         const void *const *in_ptrs, const uint32_t *in_lens,
                         const uint32_t *out_lens,
                         uint8_t **out_buf_out,
                         struct m15_rpc_buf *pra_out)
{
    uint32_t n_in = M15_SC_INBUFS(sc);
    uint32_t n_out = M15_SC_OUTBUFS(sc);
    uint8_t in_buf[8192];
    uint32_t in_len = pack_sbuf_in(in_buf, sizeof(in_buf),
                                   in_ptrs, in_lens, n_in,
                                   out_lens, n_out);

    struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
    CHECK(m15_sbuf_unpack_in(in_buf, in_len, n_in, n_out, pra) == 0);

    uint8_t *obuf = NULL;
    uint32_t ocap = 0, olen = 0;
    CHECK(m15_sbuf_prepare_out(&obuf, &ocap, n_in, n_out, pra, &olen) == 0);

    int rc = m15_dispatch_reverse_rpc(lctx, handle, sc, pra);
    if (pra_out)
        memcpy(pra_out, pra, (size_t)(n_in + n_out) * sizeof(*pra));
    if (out_buf_out) {
        *out_buf_out = obuf;
    } else {
        free(obuf);
    }
    return rc;
}

static int rpc_fopen_env(struct m15_listener_ctx *lctx,
                         const char *path, const char *mode,
                         uint32_t *handle_out)
{
    const char *env = "ADSP_LIBRARY_PATH";
    const char *delim = ";";
    uint32_t in0[4] = {
        (uint32_t)strlen(env) + 1U,
        (uint32_t)strlen(delim) + 1U,
        (uint32_t)strlen(path) + 1U,
        (uint32_t)strlen(mode) + 1U
    };
    const void *in_p[5] = { in0, env, delim, path, mode };
    uint32_t in_l[5] = { sizeof(in0), in0[0], in0[1], in0[2], in0[3] };
    uint32_t out_l[1] = { 4 };
    uint8_t *obuf = NULL;
    struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
    int rc = call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(19, 5, 1),
                           in_p, in_l, out_l, &obuf, pra);
    if (rc == 0 && handle_out)
        memcpy(handle_out, pra[5].pv, 4);
    free(obuf);
    return rc;
}

static int rpc_fwrite(struct m15_listener_ctx *lctx, uint32_t h,
                      const void *data, uint32_t len)
{
    uint32_t in0[2] = { h, len };
    const void *in_p[2] = { in0, data };
    uint32_t in_l[2] = { sizeof(in0), len };
    uint32_t out_l[1] = { 8 };
    uint8_t *obuf = NULL;
    struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
    int rc = call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(5, 2, 1),
                           in_p, in_l, out_l, &obuf, pra);
    if (rc == 0) {
        uint32_t bw = 0;
        memcpy(&bw, pra[2].pv, 4);
        CHECK(bw == len);
    }
    free(obuf);
    return rc;
}

static int rpc_fclose(struct m15_listener_ctx *lctx, uint32_t h)
{
    uint32_t in0[1] = { h };
    const void *in_p[1] = { in0 };
    uint32_t in_l[1] = { 4 };
    return call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(3, 1, 0),
                         in_p, in_l, NULL, NULL, NULL);
}

static int rpc_frename(struct m15_listener_ctx *lctx,
                       const char *oldp, const char *newp)
{
    uint32_t in0[3] = {
        33U,
        (uint32_t)strlen(oldp) + 1U,
        (uint32_t)strlen(newp) + 1U
    };
    const void *in_p[3] = { in0, oldp, newp };
    uint32_t in_l[3] = { sizeof(in0), in0[1], in0[2] };
    return call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 3, 0),
                         in_p, in_l, NULL, NULL, NULL);
}

static int rpc_fremove(struct m15_listener_ctx *lctx, const char *path)
{
    uint32_t in0[1] = { (uint32_t)strlen(path) + 1U };
    const void *in_p[2] = { in0, path };
    uint32_t in_l[2] = { 4, in0[0] };
    return call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(24, 2, 0),
                         in_p, in_l, NULL, NULL, NULL);
}

static int rpc_stat(struct m15_listener_ctx *lctx, const char *path,
                    struct m15_apps_std_stat *st_out)
{
    uint32_t in0[2] = { 31U, (uint32_t)strlen(path) + 1U };
    const void *in_p[2] = { in0, path };
    uint32_t in_l[2] = { sizeof(in0), in0[1] };
    uint32_t out_l[1] = { sizeof(struct m15_apps_std_stat) };
    uint8_t *obuf = NULL;
    struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
    int rc = call_rpc_sbuf(lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 2, 1),
                           in_p, in_l, out_l, &obuf, pra);
    if (rc == 0 && st_out)
        memcpy(st_out, pra[2].pv, sizeof(*st_out));
    free(obuf);
    return rc;
}

static void write_file_str(const char *path, const char *content)
{
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    CHECK(fwrite(content, 1, strlen(content), fp) == strlen(content));
    fclose(fp);
}

/* 1. Test real offline config matching & dry-run check */
static void test_real_config_and_dry_run(const char *real_sensors_dir)
{
    g_tests_run++;
    char vol_tmpl[] = "/tmp/m15-r4-test-vol-XXXXXX";
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(vol_dir != NULL);

    char ro_tmpl[] = "/tmp/m15-r4-test-ro-XXXXXX";
    char *ro_dir = NULL;
    const char *use_ro = real_sensors_dir;

    if (!use_ro) {
        ro_dir = mkdtemp(ro_tmpl);
        CHECK(ro_dir != NULL);
        char p[512];
        snprintf(p, sizeof(p), "%s/config", ro_dir);
        CHECK(mkdir(p, 0700) == 0);
        snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir);
        write_file_str(p,
            "version=2\n"
            "file=hw_platform=/sys/devices/soc0/hw_platform\n"
            "file=platform_subtype=/sys/devices/soc0/platform_subtype\n"
            "file=platform_subtype_id=/sys/devices/soc0/platform_subtype_id\n"
            "file=platform_version=/sys/devices/soc0/platform_version\n"
            "file=soc_id=/sys/devices/soc0/soc_id\n"
            "file=board_id=/sys/firmware/devicetree/base/project-info/boardid\n"
            "file=revision=/sys/devices/soc0/revision\n"
            "file=output=/mnt/vendor/persist/sensors/registry/registry\n"
            "property=persist.vendor.sensors.enable.property=/mnt/vendor/persist/sensors/registry/file1\n"
            "property=persist.vendor.sensors.enable.property1=/mnt/vendor/persist/sensors/registry/file2\n");
        snprintf(p, sizeof(p), "%s/config/sky_bma4xy_first_0.json", ro_dir);
        write_file_str(p, "{\"config\":{\"hw_platform\":[\"QRD\"],\"soc_id\":[\"568\"]}}\n");
        snprintf(p, sizeof(p), "%s/config/sky_bu27030_0.json", ro_dir);
        write_file_str(p, "{\"config\":{\"hw_platform\":[\"QRD\"],\"soc_id\":[\"568\"]}}\n");
        snprintf(p, sizeof(p), "%s/config/sky_qmc630x_0_WITH-NFC.json", ro_dir);
        write_file_str(p, "{\"config\":{\"hw_platform\":[\"QRD\"],\"soc_id\":[\"568\"],\"board_id\":[\"S88029JA1\"]}}\n");
        snprintf(p, sizeof(p), "%s/config/sky_qmc630x_0__NO-NFC.json", ro_dir);
        write_file_str(p, "{\"config\":{\"hw_platform\":[\"QRD\"],\"soc_id\":[\"568\"],\"board_id\":[\"S88018AA1\"]}}\n");
        use_ro = ro_dir;
    }

    struct m15_vfs vfs;
    char errbuf[256];
    CHECK(m15_vfs_init(&vfs, use_ro, vol_dir, true, errbuf, sizeof(errbuf)) == 0);

    struct m15_dry_run_report rep;
    CHECK(m15_vfs_dry_run_check(&vfs, &rep, errbuf, sizeof(errbuf)) == 0);
    CHECK(rep.sns_reg_config_ok);
    CHECK(rep.virt_identity_ok == 7);
    CHECK(rep.virt_identity_total == 7);
    CHECK(rep.output_path_ok);
    CHECK(rep.props_found == 2);
    CHECK(rep.config_json_count >= 4);
    CHECK(rep.sky_bma4_matched);
    CHECK(rep.sky_bu27030_matched);
    CHECK(rep.sky_qmc_with_nfc_matched);
    CHECK(rep.sky_qmc_no_nfc_mismatched);

    /* Verify exact R1 virtual identity bytes (including NUL-terminated boardid) */
    uint32_t fh = 0;
    uint8_t buf[32];
    uint32_t bread = 0, beof = 0;
    CHECK(m15_vfs_fopen(&vfs, "/sys/devices/soc0/soc_id", "r", &fh, NULL, 0) == 0);
    CHECK(m15_vfs_fread(&vfs, fh, buf, sizeof(buf), &bread, &beof) == 0);
    CHECK(bread == 4 && memcmp(buf, "568\n", 4) == 0 && beof == 1);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    CHECK(m15_vfs_fopen(&vfs, "/sys/firmware/devicetree/base/project-info/boardid", "rb", &fh, NULL, 0) == 0);
    CHECK(m15_vfs_fread(&vfs, fh, buf, sizeof(buf), &bread, &beof) == 0);
    CHECK(bread == 10 && memcmp(buf, "S88029JA1\0", 10) == 0 && beof == 1);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    m15_vfs_destroy(&vfs);

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "%s/registry", vol_dir);
    rmdir(cmd);
    rmdir(vol_dir);
    if (ro_dir) {
        snprintf(cmd, sizeof(cmd), "%s/config/sky_bma4xy_first_0.json", ro_dir); unlink(cmd);
        snprintf(cmd, sizeof(cmd), "%s/config/sky_bu27030_0.json", ro_dir); unlink(cmd);
        snprintf(cmd, sizeof(cmd), "%s/config/sky_qmc630x_0_WITH-NFC.json", ro_dir); unlink(cmd);
        snprintf(cmd, sizeof(cmd), "%s/config/sky_qmc630x_0__NO-NFC.json", ro_dir); unlink(cmd);
        snprintf(cmd, sizeof(cmd), "%s/config", ro_dir); rmdir(cmd);
        snprintf(cmd, sizeof(cmd), "%s/sns_reg_config", ro_dir); unlink(cmd);
        rmdir(ro_dir);
    }
    printf("PASS test_real_config_and_dry_run (real=%d json=%u)\n",
           real_sensors_dir != NULL ? 1 : 0, rep.config_json_count);
}

/* 2. Test full normal apps_remotectl + sns_registry + apps_std RPC lifecycle */
static void test_full_rpc_lifecycle(void)
{
    g_tests_run++;
    char ro_tmpl[] = "/tmp/m15-r4-life-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r4-life-vol-XXXXXX";
    char *ro_dir = mkdtemp(ro_tmpl);
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(ro_dir && vol_dir);

    char p[512];
    snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");
    snprintf(p, sizeof(p), "%s/config/a.json", ro_dir); write_file_str(p, "{\"ok\":1}\n");

    struct m15_vfs vfs;
    CHECK(m15_vfs_init(&vfs, ro_dir, vol_dir, true, NULL, 0) == 0);

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.vfs = &vfs;
    lctx.log_fp = NULL;

    /* 2a. apps_remotectl open("apps_std") & open("sns_registry") */
    uint8_t *obuf = NULL;
    struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
    {
        const char *mod = "apps_std";
        uint32_t in0[2] = { (uint32_t)strlen(mod) + 1U, 128U };
        const void *in_p[2] = { in0, mod };
        uint32_t in_l[2] = { sizeof(in0), in0[0] };
        uint32_t out_l[2] = { 8, 128 };
        CHECK(call_rpc_sbuf(&lctx, 0, M15_SC_MAKE(0, 2, 2), in_p, in_l, out_l, &obuf, pra) == 0);
        uint32_t h = 0; int32_t dlerr = -1;
        memcpy(&h, pra[2].pv, 4); memcpy(&dlerr, pra[2].pv + 4, 4);
        CHECK(h == M15_HANDLE_APPS_STD && dlerr == 0);
        free(obuf);
    }
    {
        const char *mod = "file:///libsns_registry_skel.so?sns_registry";
        uint32_t in0[2] = { (uint32_t)strlen(mod) + 1U, 128U };
        const void *in_p[2] = { in0, mod };
        uint32_t in_l[2] = { sizeof(in0), in0[0] };
        uint32_t out_l[2] = { 8, 128 };
        CHECK(call_rpc_sbuf(&lctx, 0, M15_SC_MAKE(0, 2, 2), in_p, in_l, out_l, &obuf, pra) == 0);
        uint32_t h = 0; int32_t dlerr = -1;
        memcpy(&h, pra[2].pv, 4); memcpy(&dlerr, pra[2].pv + 4, 4);
        CHECK(h == M15_HANDLE_SNS_REGISTRY && dlerr == 0);
        free(obuf);
    }

    /* 2b. sns_registry_get_property for missing/unset property -> "" */
    {
        const char *prop = "persist.vendor.sensors.enable.property";
        uint32_t in0[2] = { (uint32_t)strlen(prop) + 1U, 96U };
        const void *in_p[2] = { in0, prop };
        uint32_t in_l[2] = { sizeof(in0), in0[0] };
        uint32_t out_l[1] = { 96U };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_SNS_REGISTRY, M15_SC_MAKE(0, 2, 1),
                            in_p, in_l, out_l, &obuf, pra) == 0);
        CHECK(pra[2].pv[0] == '\0');
        free(obuf);
    }

    /* 2c. fopen_with_env on ../sns_reg_version -> fwrite -> ftrunc -> fgets -> stat -> fclose */
    uint32_t vh = 0;
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version",
                        "w+", &vh) == 0);
    CHECK(vh >= 1);
    CHECK(rpc_fwrite(&lctx, vh, "line1\nline2\n", 12) == 0);
    {
        uint32_t in0[1] = { vh };
        const void *in_p[1] = { in0 };
        uint32_t in_l[1] = { 4 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(2, 1, 0),
                            in_p, in_l, NULL, NULL, NULL) == 0);
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(23, 1, 0),
                            in_p, in_l, NULL, NULL, NULL) == 0);
        uint32_t out_l4[1] = { 4 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(8, 1, 1),
                            in_p, in_l, out_l4, &obuf, pra) == 0);
        int32_t pos = 0; memcpy(&pos, pra[1].pv, 4);
        CHECK(pos == 12);
        free(obuf);
        uint32_t out_l8[1] = { 8 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(10, 1, 1),
                            in_p, in_l, out_l8, &obuf, pra) == 0);
        uint64_t flen = 0; memcpy(&flen, pra[1].pv, 8);
        CHECK(flen == 12);
        free(obuf);
        uint32_t t0[3] = { 32U, vh, 6U };
        const void *tp[1] = { t0 };
        uint32_t tl[1] = { sizeof(t0) };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 1, 0),
                            tp, tl, NULL, NULL, NULL) == 0);
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(11, 1, 0),
                            in_p, in_l, NULL, NULL, NULL) == 0);
        uint32_t g0[2] = { vh, 32U };
        const void *gp[1] = { g0 };
        uint32_t gl[1] = { sizeof(g0) };
        uint32_t gol[2] = { 4, 32 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(20, 1, 2),
                            gp, gl, gol, &obuf, pra) == 0);
        uint32_t beof = 1; memcpy(&beof, pra[1].pv, 4);
        CHECK(beof == 0 && strcmp((const char *)pra[2].pv, "line1\n") == 0);
        free(obuf);
        CHECK(rpc_fclose(&lctx, vh) == 0);
    }

    struct m15_apps_std_stat st;
    CHECK(sizeof(st) == 96);
    CHECK(rpc_stat(&lctx, "/mnt/vendor/persist/sensors/registry/sns_reg_version", &st) == 0);
    CHECK(st.size == 6 && S_ISREG(st.mode));

    /* 2d. opendir / readdir (264B) / closedir / fremove / fileExists */
    {
        uint32_t h1 = 0;
        CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/registry/tmp.dat", "wb", &h1) == 0);
        CHECK(rpc_fwrite(&lctx, h1, "abc", 3) == 0);
        CHECK(rpc_fclose(&lctx, h1) == 0);

        const char *oldp = "/mnt/vendor/persist/sensors/registry/registry/tmp.dat";
        const char *newp = "/mnt/vendor/persist/sensors/registry/registry/bma4_0.config";
        CHECK(rpc_frename(&lctx, oldp, newp) == 0);

        const char *dpath = "/mnt/vendor/persist/sensors/registry/registry";
        uint32_t din0[1] = { (uint32_t)strlen(dpath) + 1U };
        const void *din_p[2] = { din0, dpath };
        uint32_t din_l[2] = { 4, din0[0] };
        uint32_t dout_l[1] = { 8 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(26, 2, 1),
                            din_p, din_l, dout_l, &obuf, pra) == 0);
        uint64_t dh = 0; memcpy(&dh, pra[2].pv, 8);
        CHECK(dh != 0);
        free(obuf);

        bool found = false;
        CHECK(sizeof(struct m15_apps_std_dirent_wire) == 264);
        for (int iter = 0; iter < 16; iter++) {
            const void *rp[1] = { &dh };
            uint32_t rl[1] = { 8 };
            uint32_t rol[1] = { 264 };
            CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(28, 1, 1),
                                rp, rl, rol, &obuf, pra) == 0);
            struct m15_apps_std_dirent_wire ent;
            memcpy(&ent, pra[1].pv, sizeof(ent));
            free(obuf);
            if (ent.beof)
                break;
            if (strcmp(ent.name, "bma4_0.config") == 0)
                found = true;
        }
        CHECK(found);

        const void *cp[1] = { &dh };
        uint32_t cl[1] = { 8 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(27, 1, 0),
                            cp, cl, NULL, NULL, NULL) == 0);

        CHECK(rpc_fremove(&lctx, newp) == 0);

        uint32_t ex0[1] = { (uint32_t)strlen(newp) + 1U };
        const void *exp[2] = { ex0, newp };
        uint32_t exl[2] = { 4, ex0[0] };
        uint32_t exo[1] = { 1 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(22, 2, 1),
                            exp, exl, exo, &obuf, pra) == 0);
        CHECK(pra[2].pv[0] == 0);
        free(obuf);
    }

    m15_vfs_destroy(&vfs);
    snprintf(p, sizeof(p), "%s/sns_reg_version", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    snprintf(p, sizeof(p), "%s/config/a.json", ro_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
    rmdir(ro_dir);
    printf("PASS test_full_rpc_lifecycle\n");
}

/*
 * 3. R4 offline replay test:
 *    - Real RO sensors dir + empty private volatile dir
 *    - Direct temp.json AND registry/../temp.json
 *    - Method 19 -> write -> close -> Method 33 cross-dir rename, multi-group reuse,
 *      target overwrite, failure rollback
 *    - Outcome 4 strict negative & positive checks (version-only, temp-only,
 *      empty file, written-then-deleted, partial vs ready key groups)
 *    - Negative boundaries: root other.json, reverse rename, version rename,
 *      symlink temp.json, symlink rename target, quota cap
 */
static void test_r4_temp_json_replay_and_outcome4(const char *real_sensors_dir)
{
    g_tests_run++;
    char vol_tmpl[] = "/tmp/m15-r4-replay-vol-XXXXXX";
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(vol_dir != NULL);

    char ro_tmpl[] = "/tmp/m15-r4-replay-ro-XXXXXX";
    char *ro_dir = NULL;
    const char *use_ro = real_sensors_dir;
    if (!use_ro) {
        ro_dir = mkdtemp(ro_tmpl);
        CHECK(ro_dir != NULL);
        char p[512];
        snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
        snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");
        use_ro = ro_dir;
    }

    struct m15_vfs vfs;
    char errbuf[256];
    CHECK(m15_vfs_init(&vfs, use_ro, vol_dir, true, errbuf, sizeof(errbuf)) == 0);

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.vfs = &vfs;

    struct m15_vfs_final_state fs;
    uint32_t h = 0;

    /* 3a. Negative Outcome 4: version file ONLY -> MUST FAIL */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/sns_reg_version", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "version=2\n", 10) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(fs.version_present && fs.version_size == 10);
    CHECK(!fs.temp_present && fs.final_nonempty_group_files == 0);
    CHECK(!fs.outcome4_groups_pass && fs.key_groups_status == 0);

    /* 3b. Negative Outcome 4: residual temp.json ONLY -> MUST FAIL */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "{\"draft\":1}", 11) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(fs.temp_present && fs.temp_size == 11);
    CHECK(fs.final_nonempty_group_files == 0 && !fs.outcome4_groups_pass);

    /* Failure rollback: remove temp.json cleanly */
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json") == 0);
    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(!fs.temp_present && !fs.outcome4_groups_pass);

    /* 3c. Negative Outcome 4: 0-byte empty file in registry/ -> MUST FAIL */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/registry/empty_grp", "wb", &h) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(fs.final_empty_group_files == 1 && fs.final_nonempty_group_files == 0);
    CHECK(!fs.outcome4_groups_pass);
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/registry/empty_grp") == 0);

    /* 3d. Negative Outcome 4: written + renamed then deleted -> MUST FAIL */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/registry/../temp.json", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "ephemeral", 9) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/registry/../temp.json",
                      "/mnt/vendor/persist/sensors/registry/registry/ephemeral_grp") == 0);
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/registry/ephemeral_grp") == 0);
    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(vfs.stats.temp_to_group_renames == 1);
    CHECK(fs.final_nonempty_group_files == 0 && !fs.outcome4_groups_pass);

    /* 3e. Positive replay: method 19 -> write -> close -> method 33 across multiple groups */
    const char *groups[4] = {
        "bma4_0_platform.config",
        "bma4_0.accel.config",
        "bu27030_0_platform.config",
        "sensors_registry"
    };
    for (int i = 0; i < 4; i++) {
        const char *temp_path = (i % 2 == 0)
            ? "/mnt/vendor/persist/sensors/registry/temp.json"
            : "/mnt/vendor/persist/sensors/registry/registry/../temp.json";
        char dst_path[256];
        snprintf(dst_path, sizeof(dst_path),
                 "/mnt/vendor/persist/sensors/registry/registry/%s", groups[i]);
        CHECK(rpc_fopen_env(&lctx, temp_path, "wb", &h) == 0);
        CHECK(rpc_fwrite(&lctx, h, "group-payload-v1", 16) == 0);
        CHECK(rpc_fclose(&lctx, h) == 0);
        CHECK(rpc_frename(&lctx, temp_path, dst_path) == 0);
    }

    /* Target overwrite via temp.json -> existing bma4_0_platform.config */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "group-payload-v2-overwritten-42bytes!!!!", 40) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json",
                      "/mnt/vendor/persist/sensors/registry/registry/bma4_0_platform.config") == 0);

    struct m15_apps_std_stat st;
    CHECK(rpc_stat(&lctx, "/mnt/vendor/persist/sensors/registry/registry/bma4_0_platform.config", &st) == 0);
    CHECK(st.size == 40);

    CHECK(m15_vfs_inspect_final_state(&vfs, &fs) == 0);
    CHECK(fs.outcome4_groups_pass);
    CHECK(!fs.temp_present);
    CHECK(fs.final_nonempty_group_files == 4);
    CHECK(fs.final_group_bytes_total == 40 + 16 * 3);
    CHECK(fs.has_bma4_platform_cfg && fs.has_bma4_accel_cfg &&
          fs.has_bu27030_platform_cfg && fs.has_sensors_registry);
    CHECK(fs.key_groups_present == 4 && fs.key_groups_status == 2);
    CHECK(vfs.stats.temp_to_group_renames == 6);

    /* 3f. Negative R4 boundaries: root other.json, reverse rename, version rename, symlinks */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/other.json", "wb", &h) == M15_AEE_ENOSUCH);
    CHECK(vfs.last_err_class == M15_ERR_SANDBOX_DENY);

    /* Reverse rename: registry/<group> -> temp.json MUST FAIL */
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/registry/bma4_0.accel.config",
                      "/mnt/vendor/persist/sensors/registry/temp.json") == M15_AEE_EACCES);
    CHECK(vfs.last_err_class == M15_ERR_SANDBOX_DENY);

    /* Rename temp.json -> sns_reg_version MUST FAIL */
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "x", 1) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json",
                      "/mnt/vendor/persist/sensors/registry/sns_reg_version") == M15_AEE_EACCES);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/sns_reg_version",
                      "/mnt/vendor/persist/sensors/registry/registry/sneaky") == M15_AEE_EACCES);
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json") == 0);

    /* Symlink temp.json & symlink rename target MUST BE REJECTED */
    char sym_p[512];
    snprintf(sym_p, sizeof(sym_p), "%s/temp.json", vol_dir);
    CHECK(symlink("/etc/passwd", sym_p) == 0);
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &h) == M15_AEE_EACCES);
    CHECK(rpc_stat(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", &st) == M15_AEE_EACCES);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json",
                      "/mnt/vendor/persist/sensors/registry/registry/stolen") == M15_AEE_EACCES);
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json") == M15_AEE_EACCES);
    unlink(sym_p);

    snprintf(sym_p, sizeof(sym_p), "%s/registry/sym_target", vol_dir);
    CHECK(symlink("/etc/hosts", sym_p) == 0);
    CHECK(rpc_fopen_env(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &h) == 0);
    CHECK(rpc_fwrite(&lctx, h, "x", 1) == 0);
    CHECK(rpc_fclose(&lctx, h) == 0);
    CHECK(rpc_frename(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json",
                      "/mnt/vendor/persist/sensors/registry/registry/sym_target") == M15_AEE_EACCES);
    CHECK(rpc_fremove(&lctx, "/mnt/vendor/persist/sensors/registry/temp.json") == 0);
    unlink(sym_p);

    /* Cleanup */
    m15_vfs_destroy(&vfs);
    char p[512];
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof(p), "%s/registry/%s", vol_dir, groups[i]);
        unlink(p);
    }
    snprintf(p, sizeof(p), "%s/sns_reg_version", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    if (ro_dir) {
        snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
        snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
        rmdir(ro_dir);
    }
    printf("PASS test_r4_temp_json_replay_and_outcome4 (real_ro=%d)\n",
           real_sensors_dir != NULL ? 1 : 0);
}

/* 4. Security tests: traversal, symlinks, invalid handles, quotas, unknown modules, malformed sbuf */
static void test_sandbox_security_and_limits(void)
{
    g_tests_run++;
    char ro_tmpl[] = "/tmp/m15-r4-sec-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r4-sec-vol-XXXXXX";
    char *ro_dir = mkdtemp(ro_tmpl);
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(ro_dir && vol_dir);

    char p[512];
    snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");
    snprintf(p, sizeof(p), "%s/config/evil.json", ro_dir);
    CHECK(symlink("/etc/passwd", p) == 0);

    struct m15_vfs bad_vfs;
    CHECK(m15_vfs_init(&bad_vfs, ro_dir, "/mnt/vendor/persist/sensors/registry", true, NULL, 0) != 0);
    CHECK(m15_vfs_init(&bad_vfs, ro_dir, ro_dir, true, NULL, 0) != 0);

    struct m15_vfs vfs;
    CHECK(m15_vfs_init(&vfs, ro_dir, vol_dir, true, NULL, 0) == 0);
    vfs.max_file_write = 64;
    vfs.max_total_write = 100;

    snprintf(p, sizeof(p), "%s/registry/sym_out", vol_dir);
    CHECK(symlink("/etc/hosts", p) == 0);

    uint32_t fh = 0;
    CHECK(m15_vfs_fopen(&vfs, "/etc/passwd", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/vendor/etc/sensors/../../etc/passwd", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/../../escape", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/file1", "r", &fh, NULL, 0) != 0);

    CHECK(m15_vfs_fopen(&vfs, "/vendor/etc/sensors/config/evil.json", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/sym_out", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/sym_out", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fremove(&vfs, "/mnt/vendor/persist/sensors/registry/registry/sym_out", NULL, 0) != 0);

    struct m15_apps_std_stat st;
    CHECK(m15_vfs_stat(&vfs, "/vendor/etc/sensors/config/evil.json", &st, NULL, 0) != 0);

    uint64_t dh = 0;
    CHECK(m15_vfs_opendir(&vfs, "/vendor/etc/sensors/config", &dh, NULL, 0) == 0);
    for (;;) {
        struct m15_apps_std_dirent_wire ent;
        CHECK(m15_vfs_readdir(&vfs, dh, &ent) == 0);
        if (ent.beof)
            break;
        CHECK(strcmp(ent.name, "evil.json") != 0);
    }
    CHECK(m15_vfs_closedir(&vfs, dh) == 0);

    CHECK(m15_vfs_fopen(&vfs, "/vendor/etc/sensors/sns_reg_config", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/sys/devices/soc0/soc_id", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fremove(&vfs, "/vendor/etc/sensors/sns_reg_config", NULL, 0) != 0);
    CHECK(m15_vfs_frename(&vfs, "/vendor/etc/sensors/sns_reg_config",
                          "/mnt/vendor/persist/sensors/registry/registry/stolen",
                          NULL, 0, NULL, 0) != 0);

    /* Quota enforcement on temp.json & registry files */
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/temp.json", "wb", &fh, NULL, 0) == 0);
    uint8_t blk[80];
    memset(blk, 'A', sizeof(blk));
    uint32_t bw = 0, beof = 0;
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 80, &bw, &beof) == M15_AEE_ENOSPC);
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 60, &bw, &beof) == 0);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    CHECK(m15_vfs_fclose(&vfs, fh) == M15_AEE_EBADF);
    CHECK(m15_vfs_fread(&vfs, fh, blk, 4, &bw, &beof) == M15_AEE_EBADF);
    CHECK(m15_vfs_fread(&vfs, 9999, blk, 4, &bw, &beof) == M15_AEE_EBADF);

    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/q2", "wb", &fh, NULL, 0) == 0);
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 50, &bw, &beof) == M15_AEE_ENOSPC);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.vfs = &vfs;
    {
        const char *mod = "libevil_unknown_skel.so";
        uint32_t in0[2] = { (uint32_t)strlen(mod) + 1U, 64U };
        const void *in_p[2] = { in0, mod };
        uint32_t in_l[2] = { sizeof(in0), in0[0] };
        uint32_t out_l[2] = { 8, 64 };
        uint8_t *obuf = NULL;
        struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
        CHECK(call_rpc_sbuf(&lctx, 0, M15_SC_MAKE(0, 2, 2), in_p, in_l, out_l, &obuf, pra) == M15_AEE_EUNSUPPORTED);
        CHECK(lctx.metrics.remotectl_unknown_modules == 1);
        free(obuf);
    }

    {
        struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
        CHECK(m15_dispatch_reverse_rpc(&lctx, M15_HANDLE_APPS_STD,
                                       M15_SC_MAKE(0, 1, 0) | 0x10U, pra) == M15_AEE_EBADPARM);
        uint8_t bad_in[8] = { 0xff, 0xff, 0xff, 0x7f, 0, 0, 0, 0 };
        CHECK(m15_sbuf_unpack_in(bad_in, sizeof(bad_in), 1, 0, pra) == M15_AEE_EBADPARM);
    }

    m15_vfs_destroy(&vfs);
    snprintf(p, sizeof(p), "%s/temp.json", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry/sym_out", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry/q2", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    snprintf(p, sizeof(p), "%s/config/evil.json", ro_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
    rmdir(ro_dir);
    printf("PASS test_sandbox_security_and_limits\n");
}

/* 5. R4 denial dedup + ALLOWLIST_ENOENT separation + bounded denial-storm worker stop */
struct storm_mock_state {
    int step;
};

static int storm_mock_invoke(void *ctx,
                             uint32_t handle,
                             uint32_t sc,
                             struct fastrpc_invoke_args *args,
                             uint32_t n_args,
                             int *out_errno)
{
    struct storm_mock_state *st = (struct storm_mock_state *)ctx;
    if (out_errno)
        *out_errno = 0;
    CHECK(handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(4, 2, 2) && n_args == 4);

    const uint32_t *in0 = (const uint32_t *)(uintptr_t)args[0].ptr;
    uint32_t *out0 = (uint32_t *)(uintptr_t)args[2].ptr;
    uint8_t *in_buf = (uint8_t *)(uintptr_t)args[3].ptr;
    uint32_t in_cap = in0[3];

    st->step++;
    if (st->step <= 15) {
        /* 15x ALLOWLIST_ENOENT: stat on sns_reg_version (not created yet) -> must NOT trip storm */
        const char *path = "/mnt/vendor/persist/sensors/registry/sns_reg_version";
        uint32_t p0[2] = { 31U, (uint32_t)strlen(path) + 1U };
        const void *ip[2] = { p0, path };
        uint32_t il[2] = { 8, p0[1] };
        uint32_t ol[1] = { sizeof(struct m15_apps_std_stat) };
        uint32_t rlen = pack_sbuf_in(in_buf, in_cap, ip, il, 2, ol, 1);
        out0[0] = (uint32_t)st->step;
        out0[1] = M15_HANDLE_APPS_STD;
        out0[2] = M15_SC_MAKE(31, 2, 1);
        out0[3] = rlen;
        return 0;
    }

    /* Mix a new distinct error at step 19 to prove repeated denials do NOT drown it out */
    const char *path = (st->step == 19)
        ? "/etc/passwd"
        : "/mnt/vendor/persist/sensors/registry/other.json";
    const char *mode = (st->step == 19) ? "r" : "wb";
    const char *env = "ADSP_LIBRARY_PATH";
    const char *delim = ";";
    uint32_t p0[4] = {
        (uint32_t)strlen(env) + 1U,
        (uint32_t)strlen(delim) + 1U,
        (uint32_t)strlen(path) + 1U,
        (uint32_t)strlen(mode) + 1U
    };
    const void *ip[5] = { p0, env, delim, path, mode };
    uint32_t il[5] = { sizeof(p0), p0[0], p0[1], p0[2], p0[3] };
    uint32_t ol[1] = { 4 };
    uint32_t rlen = pack_sbuf_in(in_buf, in_cap, ip, il, 5, ol, 1);
    out0[0] = (uint32_t)st->step;
    out0[1] = M15_HANDLE_APPS_STD;
    out0[2] = M15_SC_MAKE(19, 5, 1);
    out0[3] = rlen;
    return 0;
}

struct storm_thread_arg {
    struct m15_listener_ctx *lctx;
    int rc;
};

static void *storm_worker_fn(void *arg)
{
    struct storm_thread_arg *a = (struct storm_thread_arg *)arg;
    a->rc = m15_listener_loop(a->lctx);
    return NULL;
}

static void test_r4_denial_dedup_and_storm_stop(void)
{
    g_tests_run++;
    char ro_tmpl[] = "/tmp/m15-r4-storm-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r4-storm-vol-XXXXXX";
    char *ro_dir = mkdtemp(ro_tmpl);
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(ro_dir && vol_dir);

    char p[512];
    snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");

    struct m15_vfs vfs;
    CHECK(m15_vfs_init(&vfs, ro_dir, vol_dir, true, NULL, 0) == 0);

    atomic_bool stop_flag = false;
    struct storm_mock_state sm;
    memset(&sm, 0, sizeof(sm));

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.transport.ctx = &sm;
    lctx.transport.invoke = storm_mock_invoke;
    lctx.vfs = &vfs;
    lctx.stop_flag = &stop_flag;
    lctx.max_same_denial = 5;
    lctx.max_total_denials = 20;
    atomic_init(&lctx.abort_reason, M15_ABORT_NONE);

    struct storm_thread_arg targ = { .lctx = &lctx, .rc = 0 };
    pthread_t tid;
    CHECK(pthread_create(&tid, NULL, storm_worker_fn, &targ) == 0);
    CHECK(pthread_join(tid, NULL) == 0);

    /* Must exit promptly with M15_LOOP_DENIAL_STORM and abort_reason=DENIAL_STORM */
    CHECK(targ.rc == M15_LOOP_DENIAL_STORM);
    CHECK(atomic_load(&lctx.abort_reason) == M15_ABORT_DENIAL_STORM);
    CHECK(atomic_load(&stop_flag) == true);

    /* 15 ALLOWLIST_ENOENT did NOT trigger storm; 5x other.json + 1x /etc/passwd did */
    CHECK(lctx.metrics.allowlist_enoent_total == 15);
    CHECK(lctx.metrics.policy_denials_total == 6);
    CHECK(lctx.err_table_used == 3);
    CHECK(lctx.err_table[0].err_class == M15_ERR_ALLOWLIST_ENOENT && lctx.err_table[0].count == 15);
    CHECK(lctx.err_table[1].err_class == M15_ERR_SANDBOX_DENY &&
          strcmp(lctx.err_table[1].path, "/mnt/vendor/persist/sensors/registry/other.json") == 0 &&
          strcmp(lctx.err_table[1].mode, "wb") == 0 &&
          lctx.err_table[1].count == 5);
    CHECK(lctx.err_table[2].err_class == M15_ERR_SANDBOX_DENY &&
          strcmp(lctx.err_table[2].path, "/etc/passwd") == 0 &&
          strcmp(lctx.err_table[2].mode, "r") == 0 &&
          lctx.err_table[2].count == 1);
    CHECK(strcmp(lctx.storm_path, "/mnt/vendor/persist/sensors/registry/other.json") == 0);
    CHECK(lctx.storm_key_count == 5);

    m15_vfs_destroy(&vfs);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
    rmdir(ro_dir);
    printf("PASS test_r4_denial_dedup_and_storm_stop\n");
}

/* 6. Mock full listener_loop test: init2 -> open -> register -> next2 + get_in_bufs2 -> EINTR exit */
struct mock_dsp_state {
    int step;
    atomic_bool *stop_flag;
    uint8_t big_req[M15_INIT_RPC_BUF_SZ + 256];
    uint32_t big_req_len;
    bool got_open_std;
    bool got_get_in_bufs;
    bool got_big_write_reply;
};

static int mock_invoke(void *ctx,
                       uint32_t handle,
                       uint32_t sc,
                       struct fastrpc_invoke_args *args,
                       uint32_t n_args,
                       int *out_errno)
{
    struct mock_dsp_state *st = (struct mock_dsp_state *)ctx;
    if (out_errno)
        *out_errno = 0;

    if (handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(3, 0, 0))
        return 0;
    if (handle == M15_STATIC_HANDLE_REMOTECTL && sc == M15_SC_MAKE(0, 2, 2)) {
        CHECK(n_args == 4);
        uint32_t *out0 = (uint32_t *)(uintptr_t)args[2].ptr;
        out0[0] = 0x5555U;
        out0[1] = 0;
        return 0;
    }
    if (handle == 0x5555U && sc == M15_SC_MAKE(0, 0, 0))
        return 0;

    if (handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(5, 1, 2)) {
        CHECK(n_args == 3);
        const uint32_t *in0 = (const uint32_t *)(uintptr_t)args[0].ptr;
        uint32_t offset = in0[1];
        uint32_t rem = in0[2];
        CHECK(offset + rem == st->big_req_len);
        memcpy((void *)(uintptr_t)args[2].ptr, st->big_req + offset, rem);
        st->got_get_in_bufs = true;
        return 0;
    }

    if (handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(4, 2, 2)) {
        CHECK(n_args == 4);
        const uint32_t *in0 = (const uint32_t *)(uintptr_t)args[0].ptr;
        uint32_t *out0 = (uint32_t *)(uintptr_t)args[2].ptr;
        uint8_t *in_buf = (uint8_t *)(uintptr_t)args[3].ptr;
        uint32_t in_cap = in0[3];

        if (st->step == 0) {
            st->step++;
            return M15_AEE_EEXPIRED;
        }
        if (st->step == 1) {
            const char *mod = "apps_std";
            uint32_t p0[2] = { 9U, 64U };
            const void *ip[2] = { p0, mod };
            uint32_t il[2] = { 8, 9 };
            uint32_t ol[2] = { 8, 64 };
            uint32_t rlen = pack_sbuf_in(in_buf, in_cap, ip, il, 2, ol, 2);
            out0[0] = 101; out0[1] = 0; out0[2] = M15_SC_MAKE(0, 2, 2); out0[3] = rlen;
            st->step++;
            return 0;
        }
        if (st->step == 2) {
            CHECK(in0[0] == 101 && (int32_t)in0[1] == 0);
            st->got_open_std = true;
            const char *fp = "/mnt/vendor/persist/sensors/registry/registry/big.bin";
            const char *md = "wb";
            uint32_t p0[2] = { (uint32_t)strlen(fp) + 1U, 3U };
            const void *ip[3] = { p0, fp, md };
            uint32_t il[3] = { 8, p0[0], 3 };
            uint32_t ol[1] = { 4 };
            uint32_t rlen = pack_sbuf_in(in_buf, in_cap, ip, il, 3, ol, 1);
            out0[0] = 102; out0[1] = M15_HANDLE_APPS_STD; out0[2] = M15_SC_MAKE(0, 3, 1); out0[3] = rlen;
            st->step++;
            return 0;
        }
        if (st->step == 3) {
            CHECK(in0[0] == 102 && (int32_t)in0[1] == 0);
            static uint8_t big_data[M15_INIT_RPC_BUF_SZ + 64];
            memset(big_data, 0x42, sizeof(big_data));
            uint32_t p0[2] = { 1U, sizeof(big_data) };
            const void *ip[2] = { p0, big_data };
            uint32_t il[2] = { 8, sizeof(big_data) };
            uint32_t ol[1] = { 8 };
            st->big_req_len = pack_sbuf_in(st->big_req, sizeof(st->big_req), ip, il, 2, ol, 1);
            CHECK(st->big_req_len > in_cap);
            memcpy(in_buf, st->big_req, in_cap);
            out0[0] = 103; out0[1] = M15_HANDLE_APPS_STD; out0[2] = M15_SC_MAKE(5, 2, 1); out0[3] = st->big_req_len;
            st->step++;
            return 0;
        }
        if (st->step == 4) {
            CHECK(in0[0] == 103 && (int32_t)in0[1] == 0);
            st->got_big_write_reply = true;
            atomic_store(st->stop_flag, true);
            if (out_errno)
                *out_errno = EINTR;
            return -1;
        }
    }
    return -1;
}

static void test_mock_listener_loop_and_shutdown(void)
{
    g_tests_run++;
    char ro_tmpl[] = "/tmp/m15-r4-loop-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r4-loop-vol-XXXXXX";
    char *ro_dir = mkdtemp(ro_tmpl);
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(ro_dir && vol_dir);

    char p[512];
    snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");

    struct m15_vfs vfs;
    CHECK(m15_vfs_init(&vfs, ro_dir, vol_dir, true, NULL, 0) == 0);

    atomic_bool stop_flag = false;
    struct mock_dsp_state mst;
    memset(&mst, 0, sizeof(mst));
    mst.stop_flag = &stop_flag;

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.transport.ctx = &mst;
    lctx.transport.invoke = mock_invoke;
    lctx.vfs = &vfs;
    lctx.stop_flag = &stop_flag;

    int ioe = 0;
    CHECK(m15_adsp_listener_init2(&lctx, &ioe) == 0);
    uint32_t dh = 0; int32_t dle = -1;
    CHECK(m15_remotectl_open(&lctx, "adsp_default_listener", &dh, &dle, NULL, 0, &ioe) == 0);
    CHECK(dh == 0x5555U && dle == 0);
    CHECK(m15_adsp_default_listener_register(&lctx, dh, &ioe) == 0);

    CHECK(m15_listener_loop(&lctx) == M15_LOOP_OK);
    CHECK(lctx.metrics.expired_retries == 1);
    CHECK(mst.got_open_std);
    CHECK(mst.got_get_in_bufs);
    CHECK(mst.got_big_write_reply);
    CHECK(lctx.metrics.requests_total == 3);
    CHECK(vfs.stats.bytes_written == M15_INIT_RPC_BUF_SZ + 64U);

    m15_vfs_destroy(&vfs);
    snprintf(p, sizeof(p), "%s/registry/big.bin", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
    rmdir(ro_dir);
    printf("PASS test_mock_listener_loop_and_shutdown\n");
}

int main(int argc, char **argv)
{
    const char *real_sensors_dir = (argc >= 2) ? argv[1] : NULL;
    test_real_config_and_dry_run(NULL);
    if (real_sensors_dir)
        test_real_config_and_dry_run(real_sensors_dir);
    test_full_rpc_lifecycle();
    test_r4_temp_json_replay_and_outcome4(real_sensors_dir);
    test_sandbox_security_and_limits();
    test_r4_denial_dedup_and_storm_stop();
    test_mock_listener_loop_and_shutdown();
    printf("ALL %d M15-T1-R4 OFFLINE TESTS PASSED\n", g_tests_run);
    return 0;
}
