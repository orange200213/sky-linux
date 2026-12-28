#define _GNU_SOURCE
#include "m15_fastrpc_proto.h"
#include "m15_vfs.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define M15_DEFAULT_DEVICE     "/dev/fastrpc-adsp"
#define M15_DEFAULT_DURATION_S 20
#define M15_MIN_DURATION_S     1
#define M15_MAX_DURATION_S     300

static atomic_bool g_stop_requested = false;
static atomic_int  g_stop_signal = 0;

static void on_term_signal(int sig)
{
    atomic_store(&g_stop_signal, sig);
    atomic_store(&g_stop_requested, true);
}

static void on_wakeup_signal(int sig)
{
    (void)sig;
    /* Intentionally empty: wakes blocking FASTRPC_IOCTL_INVOKE with EINTR */
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [OPTIONS]\n"
            "\n"
            "M15-T1-R4 strictly sandboxed FastRPC apps_std / SSC Registry listener.\n"
            "Default mode is OFFLINE validation only (never opens /dev/fastrpc-adsp).\n"
            "\n"
            "Options:\n"
            "  --ro-sensors-dir <dir>     Read-only staged sensors dir (sns_reg_config + config/)\n"
            "  --volatile-dir <dir>       Private writable dir under /tmp/ or /run/ (required for --run-live)\n"
            "  --run-live                 Explicit opt-in to attach SENSORS_PD and serve reverse-RPC\n"
            "  --device <path>            FastRPC char device (default: %s)\n"
            "  --duration-s <sec>         Bounded live run duration, %d..%d s (default: %d)\n"
            "  --max-same-denial <N>      Stop after N repeats of the same sandbox denial (default: %u)\n"
            "  --max-total-denials <N>    Stop after N total sandbox denials (default: %u)\n"
            "  --verbose                  Emit additional routine read/write event lines (capped)\n"
            "  --help                     Show this help\n",
            prog, M15_DEFAULT_DEVICE, M15_MIN_DURATION_S, M15_MAX_DURATION_S,
            M15_DEFAULT_DURATION_S, M15_DEFAULT_MAX_SAME_DENIAL,
            M15_DEFAULT_MAX_TOTAL_DENIALS);
}

struct worker_state {
    struct m15_listener_ctx *lctx;
    atomic_bool started;
    atomic_bool exited;
    int rc;
};

static void *listener_worker_main(void *arg)
{
    struct worker_state *ws = (struct worker_state *)arg;
    atomic_store(&ws->started, true);
    ws->rc = m15_listener_loop(ws->lctx);
    atomic_store(&ws->exited, true);
    return NULL;
}

static int install_signals(void)
{
    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = on_term_signal;
    sigemptyset(&sa_term.sa_mask);
    sa_term.sa_flags = 0; /* No SA_RESTART */
    if (sigaction(SIGINT, &sa_term, NULL) != 0 ||
        sigaction(SIGTERM, &sa_term, NULL) != 0)
        return -errno;

    struct sigaction sa_wake;
    memset(&sa_wake, 0, sizeof(sa_wake));
    sa_wake.sa_handler = on_wakeup_signal;
    sigemptyset(&sa_wake.sa_mask);
    sa_wake.sa_flags = 0; /* No SA_RESTART so ioctl returns EINTR */
    if (sigaction(SIGUSR1, &sa_wake, NULL) != 0)
        return -errno;

    return 0;
}

static void sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000U;
    ts.tv_nsec = (long)(ms % 1000U) * 1000000L;
    nanosleep(&ts, NULL);
}

static const char *key_groups_status_str(int s)
{
    if (s == 2)
        return "PASS";
    if (s == 1)
        return "PARTIAL";
    return "NONE";
}

static int run_offline_check(struct m15_vfs *vfs)
{
    struct m15_dry_run_report rep;
    char errbuf[256];
    errbuf[0] = '\0';

    int rc = m15_vfs_dry_run_check(vfs, &rep, errbuf, sizeof(errbuf));
    printf("MODE=OFFLINE_CHECK\n");
    printf("sns_reg_config_ok=%d\n", rep.sns_reg_config_ok ? 1 : 0);
    printf("virtual_identity_ok=%u/%u\n", rep.virt_identity_ok, rep.virt_identity_total);
    printf("output_path_ok=%d\n", rep.output_path_ok ? 1 : 0);
    printf("props_declared=%u (unset -> empty string)\n", rep.props_found);
    printf("config_json_count=%u\n", rep.config_json_count);
    printf("sky_bma4_matched=%d\n", rep.sky_bma4_matched ? 1 : 0);
    printf("sky_bu27030_matched=%d\n", rep.sky_bu27030_matched ? 1 : 0);
    printf("sky_qmc_with_nfc_matched=%d\n", rep.sky_qmc_with_nfc_matched ? 1 : 0);
    printf("sky_qmc_no_nfc_mismatched=%d\n", rep.sky_qmc_no_nfc_mismatched ? 1 : 0);
    if (rc != 0) {
        fprintf(stderr, "OFFLINE_CHECK_FAILED: %s (rc=%d)\n", errbuf, rc);
        return M15_EXIT_RUNTIME_ERR;
    }
    printf("OFFLINE_CHECK_RESULT=PASS (device untouched; pass --run-live for hardware run)\n");
    return M15_EXIT_OK;
}

static bool parse_u32_range(const char *arg, uint32_t min_v, uint32_t max_v, uint32_t *out)
{
    char *endp = NULL;
    unsigned long val = strtoul(arg, &endp, 10);
    if (!arg || arg[0] == '\0' || arg[0] == '-' || !endp || *endp != '\0')
        return false;
    if (val < min_v || val > max_v)
        return false;
    *out = (uint32_t)val;
    return true;
}

int main(int argc, char **argv)
{
    const char *ro_dir = NULL;
    const char *vol_dir = NULL;
    const char *dev_path = M15_DEFAULT_DEVICE;
    bool run_live = false;
    bool verbose = false;
    uint32_t duration_s = M15_DEFAULT_DURATION_S;
    uint32_t max_same_denial = M15_DEFAULT_MAX_SAME_DENIAL;
    uint32_t max_total_denials = M15_DEFAULT_MAX_TOTAL_DENIALS;

    static const struct option long_opts[] = {
        { "ro-sensors-dir",    required_argument, NULL, 'r' },
        { "volatile-dir",      required_argument, NULL, 'v' },
        { "device",            required_argument, NULL, 'd' },
        { "duration-s",        required_argument, NULL, 't' },
        { "max-same-denial",   required_argument, NULL, 'S' },
        { "max-total-denials", required_argument, NULL, 'T' },
        { "run-live",          no_argument,       NULL, 'L' },
        { "verbose",           no_argument,       NULL, 'V' },
        { "help",              no_argument,       NULL, 'h' },
        { NULL,                0,                 NULL,  0  }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "r:v:d:t:S:T:LVh", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'r':
            ro_dir = optarg;
            break;
        case 'v':
            vol_dir = optarg;
            break;
        case 'd':
            dev_path = optarg;
            break;
        case 't':
            if (!parse_u32_range(optarg, M15_MIN_DURATION_S, M15_MAX_DURATION_S, &duration_s)) {
                fprintf(stderr, "ERROR: --duration-s must be %d..%d\n",
                        M15_MIN_DURATION_S, M15_MAX_DURATION_S);
                return M15_EXIT_USAGE_OR_INIT;
            }
            break;
        case 'S':
            if (!parse_u32_range(optarg, 1, 10000, &max_same_denial)) {
                fprintf(stderr, "ERROR: --max-same-denial must be 1..10000\n");
                return M15_EXIT_USAGE_OR_INIT;
            }
            break;
        case 'T':
            if (!parse_u32_range(optarg, 1, 100000, &max_total_denials)) {
                fprintf(stderr, "ERROR: --max-total-denials must be 1..100000\n");
                return M15_EXIT_USAGE_OR_INIT;
            }
            break;
        case 'L':
            run_live = true;
            break;
        case 'V':
            verbose = true;
            break;
        case 'h':
            print_usage(argv[0]);
            return M15_EXIT_OK;
        default:
            print_usage(argv[0]);
            return M15_EXIT_USAGE_OR_INIT;
        }
    }

    if (!ro_dir) {
        fprintf(stderr, "ERROR: --ro-sensors-dir is required\n");
        print_usage(argv[0]);
        return M15_EXIT_USAGE_OR_INIT;
    }

    struct m15_vfs vfs;
    char errbuf[256];
    errbuf[0] = '\0';
    if (m15_vfs_init(&vfs, ro_dir, vol_dir, run_live, errbuf, sizeof(errbuf)) != 0) {
        fprintf(stderr, "SANDBOX_INIT_FAILED: %s\n", errbuf);
        return M15_EXIT_USAGE_OR_INIT;
    }

    /* Always run offline config & sandbox verification before touching hardware */
    if (!run_live) {
        int crc = run_offline_check(&vfs);
        m15_vfs_destroy(&vfs);
        return crc;
    }

    struct m15_dry_run_report pre_rep;
    if (m15_vfs_dry_run_check(&vfs, &pre_rep, errbuf, sizeof(errbuf)) != 0) {
        fprintf(stderr, "PREFLIGHT_CHECK_FAILED: %s\n", errbuf);
        m15_vfs_destroy(&vfs);
        return M15_EXIT_USAGE_OR_INIT;
    }
    /* Reset VFS stats after preflight check so live counters reflect DSP traffic only */
    memset(&vfs.stats, 0, sizeof(vfs.stats));

    if (install_signals() != 0) {
        fprintf(stderr, "ERROR: failed to install signal handlers\n");
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }

    uint64_t t_start = m15_now_ns();
    printf("MODE=LIVE_SANDBOXED device=%s duration_s=%u ro_dir=%s volatile_dir=%s "
           "max_same_denial=%u max_total_denials=%u\n",
           dev_path, duration_s, ro_dir, vol_dir, max_same_denial, max_total_denials);
    printf("PREFLIGHT=PASS json_count=%u virt_identity=%u/%u\n",
           pre_rep.config_json_count, pre_rep.virt_identity_ok, pre_rep.virt_identity_total);
    fflush(stdout);

    int fd = open(dev_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "STAGE_OPEN_FAILED: open(%s) errno=%d (%s)\n",
                dev_path, errno, strerror(errno));
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }

    struct stat dev_st;
    if (fstat(fd, &dev_st) != 0 || !S_ISCHR(dev_st.st_mode)) {
        fprintf(stderr, "STAGE_OPEN_FAILED: %s is not a character device\n", dev_path);
        close(fd);
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }

    /* Step 1: Single FASTRPC_IOCTL_INIT_ATTACH_SNS (no retries, no PD switch) */
    uint64_t t_att0 = m15_now_ns();
    errno = 0;
    int att_rc = ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS);
    int att_err = errno;
    double att_ms = (double)(m15_now_ns() - t_att0) / 1000000.0;
    printf("STEP_ATTACH_SNS rc=%d errno=%d elapsed_ms=%.3f\n", att_rc, att_err, att_ms);
    fflush(stdout);
    if (att_rc != 0) {
        close(fd);
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }

    struct m15_listener_ctx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.transport.ctx = &fd;
    lctx.transport.invoke = m15_kernel_invoke;
    lctx.vfs = &vfs;
    lctx.log_fp = stdout;
    lctx.verbose = verbose;
    lctx.start_ns = t_start;
    lctx.stop_flag = &g_stop_requested;
    lctx.max_same_denial = max_same_denial;
    lctx.max_total_denials = max_total_denials;
    atomic_init(&lctx.abort_reason, M15_ABORT_NONE);

    /* Step 2: adsp_listener_init2 (handle=3, sc=0x03000000) */
    int init2_err = 0;
    uint64_t t_i0 = m15_now_ns();
    int init2_rc = m15_adsp_listener_init2(&lctx, &init2_err);
    double init2_ms = (double)(m15_now_ns() - t_i0) / 1000000.0;
    printf("STEP_LISTENER_INIT2 rc=%d errno=%d elapsed_ms=%.3f\n",
           init2_rc, init2_err, init2_ms);
    fflush(stdout);
    if (init2_rc != 0) {
        close(fd);
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }

    /* Step 3: Start 1 listener worker thread BEFORE registering default listener */
    struct worker_state ws;
    memset(&ws, 0, sizeof(ws));
    ws.lctx = &lctx;
    atomic_init(&ws.started, false);
    atomic_init(&ws.exited, false);

    pthread_t worker_tid;
    int pt_rc = pthread_create(&worker_tid, NULL, listener_worker_main, &ws);
    if (pt_rc != 0) {
        fprintf(stderr, "STEP_THREAD_FAILED: pthread_create rc=%d\n", pt_rc);
        close(fd);
        m15_vfs_destroy(&vfs);
        return M15_EXIT_RUNTIME_ERR;
    }
    while (!atomic_load(&ws.started))
        sleep_ms(5);
    sleep_ms(20);

    /* Step 4: remotectl_open("adsp_default_listener") + register() (no retry loop!) */
    uint32_t def_handle = 0;
    int32_t def_dlerr = 0;
    int open_err = 0;
    char dlerrstr[256];
    dlerrstr[0] = '\0';
    uint64_t t_ro0 = m15_now_ns();
    int ro_rc = m15_remotectl_open(&lctx, "adsp_default_listener",
                                   &def_handle, &def_dlerr,
                                   dlerrstr, sizeof(dlerrstr), &open_err);
    double ro_ms = (double)(m15_now_ns() - t_ro0) / 1000000.0;
    printf("STEP_OPEN_DEFAULT_LISTENER rc=%d errno=%d handle=0x%x dlerr=%d elapsed_ms=%.3f\n",
           ro_rc, open_err, def_handle, def_dlerr, ro_ms);
    if (dlerrstr[0] != '\0')
        printf("STEP_OPEN_DEFAULT_LISTENER_DLERRSTR=%s\n", dlerrstr);
    fflush(stdout);

    int reg_rc = -1;
    int reg_err = 0;
    bool outcome1_attach_ok = false;

    if (ro_rc == 0 && def_dlerr == 0 && def_handle != 0) {
        uint64_t t_reg0 = m15_now_ns();
        reg_rc = m15_adsp_default_listener_register(&lctx, def_handle, &reg_err);
        double reg_ms = (double)(m15_now_ns() - t_reg0) / 1000000.0;
        printf("STEP_DEFAULT_LISTENER_REGISTER rc=%d errno=%d elapsed_ms=%.3f\n",
               reg_rc, reg_err, reg_ms);
        fflush(stdout);
        if (reg_rc == 0)
            outcome1_attach_ok = true;
    }

    /* Step 5: Wait bounded duration or signal / worker early exit (incl. denial storm) */
    if (outcome1_attach_ok) {
        uint64_t deadline_ns = m15_now_ns() + (uint64_t)duration_s * UINT64_C(1000000000);
        while (!atomic_load(&g_stop_requested) && !atomic_load(&ws.exited)) {
            if (m15_now_ns() >= deadline_ns)
                break;
            sleep_ms(50);
        }
    }

    /* Step 6: Graceful shutdown: stop flag + SIGUSR1 wakeup + pthread_join + close(fd) */
    atomic_store(&g_stop_requested, true);
    if (!atomic_load(&ws.exited)) {
        pthread_kill(worker_tid, SIGUSR1);
    }

    for (int i = 0; i < 30 && !atomic_load(&ws.exited); i++) {
        sleep_ms(100);
        if (i == 5 || i == 15)
            pthread_kill(worker_tid, SIGUSR1);
    }

    if (atomic_load(&ws.exited)) {
        pthread_join(worker_tid, NULL);
        printf("STEP_WORKER_JOIN rc=%d loop_exit_rc=%d loop_exit_errno=%d\n",
               ws.rc, lctx.metrics.loop_exit_rc, lctx.metrics.loop_exit_errno);
    } else {
        fprintf(stderr, "STEP_WORKER_JOIN_TIMEOUT: worker did not wake in 3s; closing fd\n");
    }

    if (def_handle != 0 && ro_rc == 0 && def_dlerr == 0 && atomic_load(&ws.exited)) {
        int32_t cl_dlerr = 0;
        int cl_err = 0;
        int cl_rc = m15_remotectl_close(&lctx, def_handle, &cl_dlerr, &cl_err);
        printf("STEP_CLOSE_DEFAULT_LISTENER rc=%d dlerr=%d errno=%d\n",
               cl_rc, cl_dlerr, cl_err);
    }

    uint64_t t_cl0 = m15_now_ns();
    int close_rc = close(fd);
    int close_err = errno;
    double close_ms = (double)(m15_now_ns() - t_cl0) / 1000000.0;
    printf("STEP_CLOSE_FD rc=%d errno=%d elapsed_ms=%.3f\n", close_rc, close_err, close_ms);

    if (!atomic_load(&ws.exited)) {
        pthread_kill(worker_tid, SIGUSR1);
        pthread_join(worker_tid, NULL);
    }

    /* Inspect final volatile state via confined dirfds (content-free!) */
    struct m15_vfs_final_state fstate;
    m15_vfs_inspect_final_state(&vfs, &fstate);

    /* Emit deduplicated error/denial table before outcome summary */
    m15_listener_print_error_summary(&lctx, stdout);

    int abort_r = atomic_load(&lctx.abort_reason);
    int exit_code = M15_EXIT_OK;
    if (abort_r == M15_ABORT_DENIAL_STORM) {
        exit_code = M15_EXIT_DENIAL_STORM;
    } else if (!outcome1_attach_ok || close_rc != 0) {
        exit_code = M15_EXIT_RUNTIME_ERR;
    }

    printf("=== M15-T1-R4 LISTENER SUMMARY ===\n");
    printf("stop_signal=%d abort_reason=%s exit_code=%d\n",
           atomic_load(&g_stop_signal),
           abort_r == M15_ABORT_DENIAL_STORM ? "DENIAL_STORM" : "NONE",
           exit_code);
    printf("OUTCOME_1_ATTACH_AND_REGISTER=%s\n", outcome1_attach_ok ? "PASS" : "FAIL");
    printf("OUTCOME_2_DSP_REQUESTS_RECEIVED=%s "
           "(total=%llu remotectl=%llu apps_std=%llu sns_registry=%llu unknown_mod=%llu)\n",
           lctx.metrics.requests_total > 0 ? "PASS" : "NONE",
           (unsigned long long)lctx.metrics.requests_total,
           (unsigned long long)lctx.metrics.remotectl_calls,
           (unsigned long long)lctx.metrics.apps_std_calls,
           (unsigned long long)lctx.metrics.sns_registry_calls,
           (unsigned long long)lctx.metrics.remotectl_unknown_modules);
    printf("OUTCOME_3_REAL_CONFIG_SERVED=%s (ro_cfg_opens=%llu virt_id_opens=%llu bytes_read=%llu)\n",
           (vfs.stats.opens_ro_cfg > 0 && vfs.stats.bytes_read > 0) ? "PASS" : "NONE",
           (unsigned long long)vfs.stats.opens_ro_cfg,
           (unsigned long long)vfs.stats.opens_virt_id,
           (unsigned long long)vfs.stats.bytes_read);
    printf("OUTCOME_4_REGISTRY_GROUPS=%s "
           "(version_present=%d version_bytes=%llu temp_residual=%d temp_bytes=%llu "
           "temp_to_group_renames=%llu renames_ok=%llu removes_ok=%llu "
           "final_nonempty_groups=%u final_empty_groups=%u final_group_bytes=%llu)\n",
           (fstate.inspected_ok && fstate.outcome4_groups_pass) ? "PASS" : "FAIL",
           fstate.version_present ? 1 : 0,
           (unsigned long long)fstate.version_size,
           fstate.temp_present ? 1 : 0,
           (unsigned long long)fstate.temp_size,
           (unsigned long long)vfs.stats.temp_to_group_renames,
           (unsigned long long)vfs.stats.renames_ok,
           (unsigned long long)vfs.stats.removes_ok,
           fstate.final_nonempty_group_files,
           fstate.final_empty_group_files,
           (unsigned long long)fstate.final_group_bytes_total);
    printf("OUTCOME_4B_KEY_GROUPS_READY=%s "
           "(present=%u/%u bma4_plat=%d bma4_accel=%d lis2hh12_plat=%d "
           "bu27030_plat=%d qmc630x_plat=%d mmc56x3x_plat=%d default_accel=%d sensors_registry=%d; "
           "NOT_HARDWARE_SUID)\n",
           key_groups_status_str(fstate.key_groups_status),
           fstate.key_groups_present,
           fstate.key_groups_total,
           fstate.has_bma4_platform_cfg ? 1 : 0,
           fstate.has_bma4_accel_cfg ? 1 : 0,
           fstate.has_lis2hh12_platform_cfg ? 1 : 0,
           fstate.has_bu27030_platform_cfg ? 1 : 0,
           fstate.has_qmc630x_platform_cfg ? 1 : 0,
           fstate.has_mmc56x3x_platform_cfg ? 1 : 0,
           fstate.has_default_accel ? 1 : 0,
           fstate.has_sensors_registry ? 1 : 0);
    printf("OUTCOME_5_ACCEL_SUID=CHECK_SEPARATELY_VIA_M15_SSC_PROBE\n");
    printf("ERRORS policy_denials=%llu allowlist_enoent=%llu os_errors=%llu "
           "bad_requests=%llu distinct_errors=%u log_emitted=%llu log_suppressed=%llu\n",
           (unsigned long long)lctx.metrics.policy_denials_total,
           (unsigned long long)lctx.metrics.allowlist_enoent_total,
           (unsigned long long)lctx.metrics.os_errors_total,
           (unsigned long long)lctx.metrics.bad_requests,
           lctx.err_table_used,
           (unsigned long long)lctx.metrics.log_lines_emitted,
           (unsigned long long)lctx.metrics.log_lines_suppressed);
    fflush(stdout);

    m15_vfs_destroy(&vfs);
    return exit_code;
}
