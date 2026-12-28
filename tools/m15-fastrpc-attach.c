/*
 * M15-T1-R2 minimal Stage-2 FastRPC sensors PD attach probe.
 *
 * Strictly limited single-shot diagnostic tool:
 * - Fixed target path: /dev/fastrpc-adsp (verified with fstat S_ISCHR).
 * - Default (no mode flag) / --help: argument check or usage only; never opens device.
 * - --open-only: open -> fstat -> optional bounded hold (0..5000 ms) -> close.
 * - --attach-sns: open -> fstat -> SINGLE FASTRPC_IOCTL_INIT_ATTACH_SNS ->
 *                 optional bounded hold (only if attach == 0) -> close.
 * - Explicitly forbids retries, fallback ioctls, ROOT_PD attach, CREATE_STATIC,
 *   DMA/heap allocations, SCM operations, or persistent daemon/listener loops.
 *
 * Kernel blocking note (Linux 7.3 drivers/misc/fastrpc.c):
 *   Both FASTRPC_IOCTL_INIT_ATTACH_SNS and close()->fastrpc_release_current_dsp_process()
 *   call fastrpc_internal_invoke(..., kernel=true, ...) which sleeps in
 *   TASK_UNINTERRUPTIBLE (D state) via wait_for_completion_timeout(..., 10 * HZ).
 *   Userspace timeout/signals cannot interrupt D state until the 10 s kernel timer expires.
 *   close() also discards the internal release return value; this tool therefore flags
 *   close() >= 9000 ms as a suspected silent release timeout (EXIT_CLOSE_FAIL).
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include <misc/fastrpc.h>

_Static_assert(FASTRPC_IOCTL_INIT_ATTACH_SNS == _IO('R', 8),
	       "UAPI FASTRPC_IOCTL_INIT_ATTACH_SNS must equal _IO('R', 8)");

#define M15_FASTRPC_DEV_PATH "/dev/fastrpc-adsp"
#define M15_MAX_HOLD_MS 5000U
#define M15_CLOSE_WARN_MS 9000ULL

enum m15_attach_mode {
	MODE_NONE = 0,
	MODE_HELP = 1,
	MODE_OPEN_ONLY = 2,
	MODE_ATTACH_SNS = 3,
};

enum m15_exit_code {
	EXIT_OK = 0,
	EXIT_USAGE = 2,
	EXIT_OPEN_FAIL = 3,
	EXIT_NOT_CHARDEV = 4,
	EXIT_IOCTL_FAIL = 5,
	EXIT_IOCTL_TIMEOUT = 6,
	EXIT_IOCTL_POS_RET = 7,
	EXIT_CLOSE_FAIL = 8,
	EXIT_INTERRUPTED = 9,
};

struct m15_attach_cfg {
	enum m15_attach_mode mode;
	unsigned int hold_ms;
};

struct m15_fastrpc_ops {
	int (*open_fn)(const char *path, int flags);
	int (*fstat_fn)(int fd, struct stat *st);
	int (*ioctl_noarg_fn)(int fd, unsigned long req);
	int (*close_fn)(int fd);
	uint64_t (*mono_ns_fn)(void);
	int (*sleep_ms_fn)(unsigned int ms);
};

#ifndef M15_FASTRPC_ATTACH_NO_MAIN
static int default_open(const char *path, int flags)
{
	return open(path, flags);
}

static int default_fstat(int fd, struct stat *st)
{
	return fstat(fd, st);
}

static int default_ioctl_noarg(int fd, unsigned long req)
{
	return ioctl(fd, req);
}

static int default_close(int fd)
{
	return close(fd);
}

static uint64_t default_mono_ns(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int default_sleep_ms(unsigned int ms)
{
	struct timespec req;

	if (ms == 0)
		return 0;
	req.tv_sec = (time_t)(ms / 1000U);
	req.tv_nsec = (long)((ms % 1000U) * 1000000UL);
	return nanosleep(&req, NULL);
}

static const struct m15_fastrpc_ops g_default_ops = {
	.open_fn = default_open,
	.fstat_fn = default_fstat,
	.ioctl_noarg_fn = default_ioctl_noarg,
	.close_fn = default_close,
	.mono_ns_fn = default_mono_ns,
	.sleep_ms_fn = default_sleep_ms,
};
#endif

static void print_usage(FILE *out, const char *prog)
{
	fprintf(out,
		"Usage: %s (--open-only | --attach-sns) [--hold-ms 0..%u]\n"
		"       %s -h | --help\n"
		"\n"
		"Fixed device: %s (verified as character device via fstat)\n"
		"Modes (exactly one required; no mode never opens the device):\n"
		"  --open-only     Open and close %s without any ioctl (Stage-2 control/IOVA gate)\n"
		"  --attach-sns    Call FASTRPC_IOCTL_INIT_ATTACH_SNS (0x%08lx) exactly once, then close\n"
		"  --hold-ms N     Optional bounded hold before close (0..%u ms; only after ok open/attach)\n"
		"  -h, --help      Print this help and exit 0\n"
		"\n"
		"Exit codes:\n"
		"  0=OK  2=USAGE  3=OPEN_FAIL  4=NOT_CHARDEV  5=IOCTL_FAIL\n"
		"  6=IOCTL_TIMEOUT  7=IOCTL_POS_RET  8=CLOSE_FAIL/SUSPECT_TIMEOUT  9=INTERRUPTED\n"
		"\n"
		"Blocking warning:\n"
		"  In mainline drivers/misc/fastrpc.c, both INIT_ATTACH_SNS and close() INIT_RELEASE\n"
		"  wait up to 10 s in uninterruptible D state (max ~20 s total). Do not retry on timeout.\n",
		prog ? prog : "m15-fastrpc-attach",
		M15_MAX_HOLD_MS,
		prog ? prog : "m15-fastrpc-attach",
		M15_FASTRPC_DEV_PATH,
		M15_FASTRPC_DEV_PATH,
		(unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS,
		M15_MAX_HOLD_MS);
}

static const char *mode_name(enum m15_attach_mode m)
{
	switch (m) {
	case MODE_OPEN_ONLY:
		return "open-only";
	case MODE_ATTACH_SNS:
		return "attach-sns";
	case MODE_HELP:
		return "help";
	default:
		return "none";
	}
}

static const char *exit_code_name(int code)
{
	switch (code) {
	case EXIT_OK:
		return "OK";
	case EXIT_USAGE:
		return "USAGE";
	case EXIT_OPEN_FAIL:
		return "OPEN_FAIL";
	case EXIT_NOT_CHARDEV:
		return "NOT_CHARDEV";
	case EXIT_IOCTL_FAIL:
		return "IOCTL_FAIL";
	case EXIT_IOCTL_TIMEOUT:
		return "IOCTL_TIMEOUT";
	case EXIT_IOCTL_POS_RET:
		return "IOCTL_POS_RET";
	case EXIT_CLOSE_FAIL:
		return "CLOSE_FAIL";
	case EXIT_INTERRUPTED:
		return "INTERRUPTED";
	default:
		return "UNKNOWN";
	}
}

static int parse_u32_bounded(const char *s, unsigned int max_val, unsigned int *out)
{
	char *end = NULL;
	unsigned long val;

	if (!s || s[0] == '\0' || s[0] == '-' || s[0] == '+')
		return -1;
	errno = 0;
	val = strtoul(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || val > (unsigned long)max_val)
		return -1;
	*out = (unsigned int)val;
	return 0;
}

static int parse_args(int argc, char *const argv[], struct m15_attach_cfg *cfg, FILE *err_out)
{
	int i;
	bool saw_hold = false;

	memset(cfg, 0, sizeof(*cfg));
	cfg->mode = MODE_NONE;
	cfg->hold_ms = 0;

	if (argc <= 1) {
		fprintf(err_out, "ERROR: explicit mode required (--open-only or --attach-sns); use --help\n");
		return EXIT_USAGE;
	}

	for (i = 1; i < argc; i++) {
		const char *arg = argv[i];

		if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
			cfg->mode = MODE_HELP;
			return EXIT_OK;
		} else if (strcmp(arg, "--open-only") == 0) {
			if (cfg->mode != MODE_NONE) {
				fprintf(err_out, "ERROR: --open-only conflicts with previous mode\n");
				return EXIT_USAGE;
			}
			cfg->mode = MODE_OPEN_ONLY;
		} else if (strcmp(arg, "--attach-sns") == 0) {
			if (cfg->mode != MODE_NONE) {
				fprintf(err_out, "ERROR: --attach-sns conflicts with previous mode\n");
				return EXIT_USAGE;
			}
			cfg->mode = MODE_ATTACH_SNS;
		} else if (strcmp(arg, "--hold-ms") == 0) {
			if (saw_hold) {
				fprintf(err_out, "ERROR: --hold-ms specified more than once\n");
				return EXIT_USAGE;
			}
			if (i + 1 >= argc) {
				fprintf(err_out, "ERROR: --hold-ms requires an integer in 0..%u\n",
					M15_MAX_HOLD_MS);
				return EXIT_USAGE;
			}
			i++;
			if (parse_u32_bounded(argv[i], M15_MAX_HOLD_MS, &cfg->hold_ms) != 0) {
				fprintf(err_out, "ERROR: invalid --hold-ms '%s' (allowed: 0..%u)\n",
					argv[i], M15_MAX_HOLD_MS);
				return EXIT_USAGE;
			}
			saw_hold = true;
		} else {
			fprintf(err_out, "ERROR: unsupported argument '%s'\n", arg);
			return EXIT_USAGE;
		}
	}

	if (cfg->mode == MODE_NONE) {
		fprintf(err_out, "ERROR: missing required mode (--open-only or --attach-sns)\n");
		return EXIT_USAGE;
	}

	return EXIT_OK;
}

static uint64_t diff_ns(uint64_t start_ns, uint64_t end_ns)
{
	return (end_ns >= start_ns) ? (end_ns - start_ns) : 0ULL;
}

static void fmt_ms(uint64_t ns, char *buf, size_t sz)
{
	uint64_t whole_ms = ns / 1000000ULL;
	uint64_t frac_us = (ns % 1000000ULL) / 1000ULL;

	snprintf(buf, sz, "%" PRIu64 ".%03" PRIu64, whole_ms, frac_us);
}

static int run_probe(const struct m15_attach_cfg *cfg,
		     const struct m15_fastrpc_ops *ops,
		     FILE *out)
{
	uint64_t t_total_start, t0, t1;
	uint64_t open_ns = 0, ioctl_ns = 0, hold_ns = 0, close_ns = 0, total_ns = 0;
	char ms_buf[32];
	int fd = -1;
	int open_err = 0;
	int stat_rc = 0, stat_err = 0;
	int ioctl_rc = 0, ioctl_err = 0;
	int hold_rc = 0, hold_err = 0;
	int close_rc = 0, close_err = 0;
	int exit_code = EXIT_OK;
	struct stat st;
	bool do_hold = false;
	bool close_timeout_suspect = false;

	t_total_start = ops->mono_ns_fn();

	fprintf(out,
		"CONFIG path=%s mode=%s ioctl_cmd=0x%08lx hold_ms=%u close_warn_ms=%" PRIu64 "\n",
		M15_FASTRPC_DEV_PATH,
		mode_name(cfg->mode),
		(unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS,
		cfg->hold_ms,
		(uint64_t)M15_CLOSE_WARN_MS);
	fflush(out);

	/* Stage 1: open fixed device path */
	t0 = ops->mono_ns_fn();
	errno = 0;
	fd = ops->open_fn(M15_FASTRPC_DEV_PATH, O_RDWR | O_CLOEXEC);
	open_err = (fd < 0) ? errno : 0;
	t1 = ops->mono_ns_fn();
	open_ns = diff_ns(t0, t1);
	fmt_ms(open_ns, ms_buf, sizeof(ms_buf));
	fprintf(out, "STAGE open fd=%d errno=%d(%s) elapsed_ms=%s\n",
		fd, open_err, strerror(open_err), ms_buf);
	fflush(out);

	if (fd < 0) {
		exit_code = EXIT_OPEN_FAIL;
		goto done_no_fd;
	}

	/* Stage 2: verify character device */
	memset(&st, 0, sizeof(st));
	errno = 0;
	stat_rc = ops->fstat_fn(fd, &st);
	stat_err = (stat_rc != 0) ? errno : 0;
	if (stat_rc != 0) {
		fprintf(out, "STAGE stat rc=%d errno=%d(%s) is_chr=0\n",
			stat_rc, stat_err, strerror(stat_err));
		fflush(out);
		exit_code = EXIT_NOT_CHARDEV;
		goto do_close;
	}

	fprintf(out, "STAGE stat rc=0 mode=0%o major=%u minor=%u is_chr=%d\n",
		(unsigned int)(st.st_mode & 07777U),
		(unsigned int)major(st.st_rdev),
		(unsigned int)minor(st.st_rdev),
		S_ISCHR(st.st_mode) ? 1 : 0);
	fflush(out);

	if (!S_ISCHR(st.st_mode)) {
		exit_code = EXIT_NOT_CHARDEV;
		goto do_close;
	}

	/* Stage 3: optional single FASTRPC_IOCTL_INIT_ATTACH_SNS */
	if (cfg->mode == MODE_ATTACH_SNS) {
		t0 = ops->mono_ns_fn();
		errno = 0;
		ioctl_rc = ops->ioctl_noarg_fn(fd, (unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS);
		ioctl_err = (ioctl_rc < 0) ? errno : 0;
		t1 = ops->mono_ns_fn();
		ioctl_ns = diff_ns(t0, t1);
		fmt_ms(ioctl_ns, ms_buf, sizeof(ms_buf));

		fprintf(out,
			"STAGE ioctl cmd=0x%08lx(FASTRPC_IOCTL_INIT_ATTACH_SNS) raw_rc=%d(0x%x) errno=%d(%s) elapsed_ms=%s\n",
			(unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS,
			ioctl_rc,
			(unsigned int)ioctl_rc,
			ioctl_err,
			strerror(ioctl_err),
			ms_buf);
		fflush(out);

		if (ioctl_rc < 0) {
			exit_code = (ioctl_err == ETIMEDOUT) ? EXIT_IOCTL_TIMEOUT : EXIT_IOCTL_FAIL;
		} else if (ioctl_rc > 0) {
			/* Mainline fastrpc returns ctx->retval directly; >0 indicates DSP AEE error */
			exit_code = EXIT_IOCTL_POS_RET;
		} else {
			do_hold = (cfg->hold_ms > 0);
		}
	} else {
		do_hold = (cfg->hold_ms > 0);
	}

	/* Stage 4: optional bounded hold for parallel operator observation */
	if (do_hold) {
		t0 = ops->mono_ns_fn();
		errno = 0;
		hold_rc = ops->sleep_ms_fn(cfg->hold_ms);
		hold_err = (hold_rc != 0) ? errno : 0;
		t1 = ops->mono_ns_fn();
		hold_ns = diff_ns(t0, t1);
		fmt_ms(hold_ns, ms_buf, sizeof(ms_buf));
		fprintf(out, "STAGE hold req_ms=%u rc=%d errno=%d(%s) elapsed_ms=%s\n",
			cfg->hold_ms, hold_rc, hold_err, strerror(hold_err), ms_buf);
		fflush(out);
		if (hold_rc != 0 && exit_code == EXIT_OK)
			exit_code = EXIT_INTERRUPTED;
	}

do_close:
	/* Stage 5: close (triggers kernel INIT_RELEASE in mainline fastrpc.c) */
	t0 = ops->mono_ns_fn();
	errno = 0;
	close_rc = ops->close_fn(fd);
	close_err = (close_rc != 0) ? errno : 0;
	t1 = ops->mono_ns_fn();
	close_ns = diff_ns(t0, t1);
	close_timeout_suspect = (close_ns / 1000000ULL) >= M15_CLOSE_WARN_MS;
	fmt_ms(close_ns, ms_buf, sizeof(ms_buf));
	fprintf(out, "STAGE close raw_rc=%d errno=%d(%s) elapsed_ms=%s timeout_suspect=%d\n",
		close_rc, close_err, strerror(close_err), ms_buf,
		close_timeout_suspect ? 1 : 0);
	fflush(out);

	if ((close_rc != 0 || close_timeout_suspect) && exit_code == EXIT_OK)
		exit_code = EXIT_CLOSE_FAIL;

done_no_fd:
	total_ns = diff_ns(t_total_start, ops->mono_ns_fn());
	fmt_ms(total_ns, ms_buf, sizeof(ms_buf));
	fprintf(out, "SUMMARY mode=%s result=%s exit_code=%d total_ms=%s\n",
		mode_name(cfg->mode), exit_code_name(exit_code), exit_code, ms_buf);
	fflush(out);
	return exit_code;
}

#ifndef M15_FASTRPC_ATTACH_NO_MAIN
int main(int argc, char *argv[])
{
	struct m15_attach_cfg cfg;
	int rc;

	rc = parse_args(argc, argv, &cfg, stderr);
	if (rc != EXIT_OK) {
		print_usage(stderr, argv[0]);
		return rc;
	}
	if (cfg.mode == MODE_HELP) {
		print_usage(stdout, argv[0]);
		return EXIT_OK;
	}

	return run_probe(&cfg, &g_default_ops, stdout);
}
#endif
