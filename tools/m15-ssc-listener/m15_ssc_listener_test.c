#define _GNU_SOURCE
#include "m15_fastrpc_proto.h"
#include "m15_vfs.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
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
    char vol_tmpl[] = "/tmp/m15-r3-test-vol-XXXXXX";
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(vol_dir != NULL);

    char ro_tmpl[] = "/tmp/m15-r3-test-ro-XXXXXX";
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
    char ro_tmpl[] = "/tmp/m15-r3-life-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r3-life-vol-XXXXXX";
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

    /* 2c. fopen_with_env on ../sns_reg_version (normalized inside volatile root!) */
    uint32_t vh = 0;
    {
        const char *env = "ADSP_LIBRARY_PATH";
        const char *delim = ";";
        const char *path = "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version";
        const char *mode = "w+";
        uint32_t in0[4] = { (uint32_t)strlen(env) + 1U, (uint32_t)strlen(delim) + 1U,
                            (uint32_t)strlen(path) + 1U, (uint32_t)strlen(mode) + 1U };
        const void *in_p[5] = { in0, env, delim, path, mode };
        uint32_t in_l[5] = { sizeof(in0), in0[0], in0[1], in0[2], in0[3] };
        uint32_t out_l[1] = { 4 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(19, 5, 1),
                            in_p, in_l, out_l, &obuf, pra) == 0);
        memcpy(&vh, pra[5].pv, 4);
        CHECK(vh >= 1);
        free(obuf);
    }

    /* 2d. fwrite + fflush + ftell + flen + fseek + fread + fgetpos/fsetpos + ftrunc + fgets + feof + ferror + clearerr + fclose */
    {
        const char *payload = "line1\nline2\n";
        uint32_t in0[2] = { vh, (uint32_t)strlen(payload) };
        const void *in_p[2] = { in0, payload };
        uint32_t in_l[2] = { sizeof(in0), in0[1] };
        uint32_t out_l[1] = { 8 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(5, 2, 1),
                            in_p, in_l, out_l, &obuf, pra) == 0);
        uint32_t bw = 0, beof = 1;
        memcpy(&bw, pra[2].pv, 4); memcpy(&beof, pra[2].pv + 4, 4);
        CHECK(bw == 12 && beof == 0);
        free(obuf);
    }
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
    }
    /* ftrunc (method 31 ext 32) to 6 bytes ("line1\n"), rewind, fgets */
    {
        uint32_t in0[3] = { 32U, vh, 6U };
        const void *in_p[1] = { in0 };
        uint32_t in_l[1] = { sizeof(in0) };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 1, 0),
                            in_p, in_l, NULL, NULL, NULL) == 0);
        uint32_t r0[1] = { vh };
        const void *rp[1] = { r0 };
        uint32_t rl[1] = { 4 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(11, 1, 0),
                            rp, rl, NULL, NULL, NULL) == 0);
        uint32_t g0[2] = { vh, 32U };
        const void *gp[1] = { g0 };
        uint32_t gl[1] = { sizeof(g0) };
        uint32_t gol[2] = { 4, 32 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(20, 1, 2),
                            gp, gl, gol, &obuf, pra) == 0);
        uint32_t beof = 1; memcpy(&beof, pra[1].pv, 4);
        CHECK(beof == 0 && strcmp((const char *)pra[2].pv, "line1\n") == 0);
        free(obuf);
        /* fclose */
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(3, 1, 0),
                            rp, rl, NULL, NULL, NULL) == 0);
    }

    /* 2e. stat (method 31 ext 31 -> 96-byte apps_std_STAT) */
    {
        const char *path = "/mnt/vendor/persist/sensors/registry/sns_reg_version";
        uint32_t in0[2] = { 31U, (uint32_t)strlen(path) + 1U };
        const void *in_p[2] = { in0, path };
        uint32_t in_l[2] = { sizeof(in0), in0[1] };
        uint32_t out_l[1] = { sizeof(struct m15_apps_std_stat) };
        CHECK(sizeof(struct m15_apps_std_stat) == 96);
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 2, 1),
                            in_p, in_l, out_l, &obuf, pra) == 0);
        struct m15_apps_std_stat st;
        memcpy(&st, pra[2].pv, sizeof(st));
        CHECK(st.size == 6 && S_ISREG(st.mode));
        free(obuf);
    }

    /* 2f. frename (method 31 ext 33) + fileExists + opendir/readdir/closedir + fremove */
    {
        uint32_t h1 = 0;
        CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/tmp.dat", "wb", &h1, NULL, 0) == 0);
        uint32_t bw = 0, beof = 0;
        CHECK(m15_vfs_fwrite(&vfs, h1, (const uint8_t *)"abc", 3, &bw, &beof) == 0);
        CHECK(m15_vfs_fclose(&vfs, h1) == 0);

        const char *oldp = "/mnt/vendor/persist/sensors/registry/registry/tmp.dat";
        const char *newp = "/mnt/vendor/persist/sensors/registry/registry/bma4_0.config";
        uint32_t in0[3] = { 33U, (uint32_t)strlen(oldp) + 1U, (uint32_t)strlen(newp) + 1U };
        const void *in_p[3] = { in0, oldp, newp };
        uint32_t in_l[3] = { sizeof(in0), in0[1], in0[2] };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(31, 3, 0),
                            in_p, in_l, NULL, NULL, NULL) == 0);

        /* opendir / readdir (264B) / closedir */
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

        /* fremove */
        uint32_t rm0[1] = { (uint32_t)strlen(newp) + 1U };
        const void *rmp[2] = { rm0, newp };
        uint32_t rml[2] = { 4, rm0[0] };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(24, 2, 0),
                            rmp, rml, NULL, NULL, NULL) == 0);

        /* fileExists -> 0 */
        uint32_t exl[1] = { 1 };
        CHECK(call_rpc_sbuf(&lctx, M15_HANDLE_APPS_STD, M15_SC_MAKE(22, 2, 1),
                            rmp, rml, exl, &obuf, pra) == 0);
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

/* 3. Security tests: traversal, symlinks, invalid handles, quotas, unknown modules, malformed sbuf */
static void test_sandbox_security_and_limits(void)
{
    g_tests_run++;
    char ro_tmpl[] = "/tmp/m15-r3-sec-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r3-sec-vol-XXXXXX";
    char *ro_dir = mkdtemp(ro_tmpl);
    char *vol_dir = mkdtemp(vol_tmpl);
    CHECK(ro_dir && vol_dir);

    char p[512];
    snprintf(p, sizeof(p), "%s/config", ro_dir); CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); write_file_str(p, "version=2\n");
    /* Place a symlink inside RO config/ pointing to /etc/passwd */
    snprintf(p, sizeof(p), "%s/config/evil.json", ro_dir);
    CHECK(symlink("/etc/passwd", p) == 0);

    /* Reject unsafe volatile_dir pointing to real Android persist */
    struct m15_vfs bad_vfs;
    CHECK(m15_vfs_init(&bad_vfs, ro_dir, "/mnt/vendor/persist/sensors/registry", true, NULL, 0) != 0);
    /* Reject volatile_dir == ro_dir */
    CHECK(m15_vfs_init(&bad_vfs, ro_dir, ro_dir, true, NULL, 0) != 0);

    struct m15_vfs vfs;
    CHECK(m15_vfs_init(&vfs, ro_dir, vol_dir, true, NULL, 0) == 0);
    /* Tighten quota for fast test */
    vfs.max_file_write = 64;
    vfs.max_total_write = 100;

    /* Place a symlink inside volatile/registry pointing outside */
    snprintf(p, sizeof(p), "%s/registry/sym_out", vol_dir);
    CHECK(symlink("/etc/hosts", p) == 0);

    /* Path traversal & escape attempts must fail */
    uint32_t fh = 0;
    CHECK(m15_vfs_fopen(&vfs, "/etc/passwd", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/vendor/etc/sensors/../../etc/passwd", "r", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/../../escape", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/file1", "r", &fh, NULL, 0) != 0);

    /* Symlinks must be rejected on open, stat, rename, remove, and skipped in readdir */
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

    /* RO write, RO remove, cross-boundary rename must fail */
    CHECK(m15_vfs_fopen(&vfs, "/vendor/etc/sensors/sns_reg_config", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fopen(&vfs, "/sys/devices/soc0/soc_id", "w", &fh, NULL, 0) != 0);
    CHECK(m15_vfs_fremove(&vfs, "/vendor/etc/sensors/sns_reg_config", NULL, 0) != 0);
    CHECK(m15_vfs_frename(&vfs, "/vendor/etc/sensors/sns_reg_config",
                          "/mnt/vendor/persist/sensors/registry/registry/stolen",
                          NULL, 0, NULL, 0) != 0);

    /* Quota enforcement */
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/q1", "wb", &fh, NULL, 0) == 0);
    uint8_t blk[80];
    memset(blk, 'A', sizeof(blk));
    uint32_t bw = 0, beof = 0;
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 80, &bw, &beof) == M15_AEE_ENOSPC); /* > 64 per-file cap */
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 60, &bw, &beof) == 0);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    /* Invalid handle lifecycle (use-after-close, out-of-range, double close) */
    CHECK(m15_vfs_fclose(&vfs, fh) == M15_AEE_EBADF);
    CHECK(m15_vfs_fread(&vfs, fh, blk, 4, &bw, &beof) == M15_AEE_EBADF);
    CHECK(m15_vfs_fread(&vfs, 9999, blk, 4, &bw, &beof) == M15_AEE_EBADF);

    /* Total quota enforcement across files (60 + 50 > 100) */
    CHECK(m15_vfs_fopen(&vfs, "/mnt/vendor/persist/sensors/registry/registry/q2", "wb", &fh, NULL, 0) == 0);
    CHECK(m15_vfs_fwrite(&vfs, fh, blk, 50, &bw, &beof) == M15_AEE_ENOSPC);
    CHECK(m15_vfs_fclose(&vfs, fh) == 0);

    /* Unknown module in apps_remotectl must be refused (no dlopen!) */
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

    /* Non-zero handles in sc & malformed sbuf length overflow must be rejected */
    {
        struct m15_rpc_buf pra[M15_MAX_RPC_ARGS];
        CHECK(m15_dispatch_reverse_rpc(&lctx, M15_HANDLE_APPS_STD,
                                       M15_SC_MAKE(0, 1, 0) | 0x10U, pra) == M15_AEE_EBADPARM);
        uint8_t bad_in[8] = { 0xff, 0xff, 0xff, 0x7f, 0, 0, 0, 0 };
        CHECK(m15_sbuf_unpack_in(bad_in, sizeof(bad_in), 1, 0, pra) == M15_AEE_EBADPARM);
    }

    m15_vfs_destroy(&vfs);
    snprintf(p, sizeof(p), "%s/registry/sym_out", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry/q1", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry/q2", vol_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/registry", vol_dir); rmdir(p);
    rmdir(vol_dir);
    snprintf(p, sizeof(p), "%s/config/evil.json", ro_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/config", ro_dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/sns_reg_config", ro_dir); unlink(p);
    rmdir(ro_dir);
    printf("PASS test_sandbox_security_and_limits\n");
}

/* 4. Mock full listener_loop test: init2 -> open -> register -> next2 + get_in_bufs2 -> EINTR exit */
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

    /* Forward calls */
    if (handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(3, 0, 0))
        return 0; /* init2 */
    if (handle == M15_STATIC_HANDLE_REMOTECTL && sc == M15_SC_MAKE(0, 2, 2)) {
        CHECK(n_args == 4);
        uint32_t *out0 = (uint32_t *)(uintptr_t)args[2].ptr;
        out0[0] = 0x5555U; /* default_listener handle */
        out0[1] = 0;
        return 0;
    }
    if (handle == 0x5555U && sc == M15_SC_MAKE(0, 0, 0))
        return 0; /* adsp_default_listener_register */

    /* get_in_bufs2 */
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

    /* next2 */
    if (handle == M15_STATIC_HANDLE_LISTENER && sc == M15_SC_MAKE(4, 2, 2)) {
        CHECK(n_args == 4);
        const uint32_t *in0 = (const uint32_t *)(uintptr_t)args[0].ptr;
        uint32_t *out0 = (uint32_t *)(uintptr_t)args[2].ptr;
        uint8_t *in_buf = (uint8_t *)(uintptr_t)args[3].ptr;
        uint32_t in_cap = in0[3];

        if (st->step == 0) {
            /* Return AEE_EEXPIRED once to verify graceful retry */
            st->step++;
            return M15_AEE_EEXPIRED;
        }
        if (st->step == 1) {
            /* Request 1: remotectl_open("apps_std") */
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
            /* Check previous reply succeeded */
            CHECK(in0[0] == 101 && (int32_t)in0[1] == 0);
            st->got_open_std = true;
            /* Request 2: fopen RW file */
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
            /* Request 3: oversized fwrite (>64 KiB) triggering get_in_bufs2 */
            CHECK(in0[0] == 102 && (int32_t)in0[1] == 0);
            static uint8_t big_data[M15_INIT_RPC_BUF_SZ + 64];
            memset(big_data, 0x42, sizeof(big_data));
            uint32_t p0[2] = { 1U /* handle 1 */, sizeof(big_data) };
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
            /* Simulate timeout / SIGUSR1 wakeup -> EINTR */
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
    char ro_tmpl[] = "/tmp/m15-r3-loop-ro-XXXXXX";
    char vol_tmpl[] = "/tmp/m15-r3-loop-vol-XXXXXX";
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

    /* Run loop until graceful EINTR exit */
    CHECK(m15_listener_loop(&lctx) == 0);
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
    test_sandbox_security_and_limits();
    test_mock_listener_loop_and_shutdown();
    printf("ALL %d M15-T1-R3 OFFLINE TESTS PASSED\n", g_tests_run);
    return 0;
}
