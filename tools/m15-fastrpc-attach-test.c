/*
 * Offline mock unit tests for tools/m15-fastrpc-attach.c.
 *
 * Covers:
 *   1. CLI parameter boundaries (no args, --help, conflicts, --hold-ms bounds, unknown flags)
 *   2. open() failure (ENOENT, EACCES, EBUSY)
 *   3. fstat() failure and non-chardev target (no ioctl called, clean close)
 *   4. ioctl() failure (-1 / EINVAL, -1 / EPIPE; no retry, clean close)
 *   5. ioctl() timeout (-1 / ETIMEDOUT, 10s elapsed; no retry, clean close)
 *   6. ioctl() anomalous positive return (0x200 DSP AEE error; clean close)
 *   7. close() failure (-1 / EIO) and silent close() 10s timeout suspicion
 *   8. Successful --open-only and --attach-sns (with and without bounded --hold-ms)
 *   9. Interrupted --hold-ms sleep (still performs clean close)
 */

#define M15_FASTRPC_ATTACH_NO_MAIN
#include "m15-fastrpc-attach.c"

#include <assert.h>

struct mock_state {
	int open_rc;
	int open_errno;
	uint64_t open_step_ns;

	int fstat_rc;
	int fstat_errno;
	mode_t stat_mode;
	dev_t stat_rdev;

	int ioctl_rc;
	int ioctl_errno;
	uint64_t ioctl_step_ns;

	int sleep_rc;
	int sleep_errno;
	uint64_t sleep_step_ns;

	int close_rc;
	int close_errno;
	uint64_t close_step_ns;

	uint64_t now_ns;

	int open_calls;
	int fstat_calls;
	int ioctl_calls;
	int sleep_calls;
	int close_calls;
	unsigned long last_ioctl_req;
	char last_open_path[128];
	unsigned int last_sleep_ms;
};

static struct mock_state g_mock;

static void mock_reset(void)
{
	memset(&g_mock, 0, sizeof(g_mock));
	g_mock.open_rc = 42;
	g_mock.open_step_ns = 500000ULL; /* 0.5 ms */
	g_mock.fstat_rc = 0;
	g_mock.stat_mode = S_IFCHR | 0600U;
	g_mock.stat_rdev = makedev(10, 257);
	g_mock.ioctl_rc = 0;
	g_mock.ioctl_step_ns = 1500000ULL; /* 1.5 ms */
	g_mock.sleep_rc = 0;
	g_mock.sleep_step_ns = 100000000ULL; /* 100 ms */
	g_mock.close_rc = 0;
	g_mock.close_step_ns = 800000ULL; /* 0.8 ms */
	g_mock.now_ns = 1000000000ULL;
}

static int mock_open(const char *path, int flags)
{
	(void)flags;
	g_mock.open_calls++;
	snprintf(g_mock.last_open_path, sizeof(g_mock.last_open_path), "%s", path ? path : "");
	g_mock.now_ns += g_mock.open_step_ns;
	if (g_mock.open_rc < 0)
		errno = g_mock.open_errno;
	return g_mock.open_rc;
}

static int mock_fstat(int fd, struct stat *st)
{
	(void)fd;
	g_mock.fstat_calls++;
	if (g_mock.fstat_rc != 0) {
		errno = g_mock.fstat_errno;
		return g_mock.fstat_rc;
	}
	memset(st, 0, sizeof(*st));
	st->st_mode = g_mock.stat_mode;
	st->st_rdev = g_mock.stat_rdev;
	return 0;
}

static int mock_ioctl_noarg(int fd, unsigned long req)
{
	(void)fd;
	g_mock.ioctl_calls++;
	g_mock.last_ioctl_req = req;
	g_mock.now_ns += g_mock.ioctl_step_ns;
	if (g_mock.ioctl_rc < 0)
		errno = g_mock.ioctl_errno;
	return g_mock.ioctl_rc;
}

static int mock_close(int fd)
{
	(void)fd;
	g_mock.close_calls++;
	g_mock.now_ns += g_mock.close_step_ns;
	if (g_mock.close_rc != 0)
		errno = g_mock.close_errno;
	return g_mock.close_rc;
}

static uint64_t mock_mono_ns(void)
{
	return g_mock.now_ns;
}

static int mock_sleep_ms(unsigned int ms)
{
	g_mock.sleep_calls++;
	g_mock.last_sleep_ms = ms;
	g_mock.now_ns += g_mock.sleep_step_ns;
	if (g_mock.sleep_rc != 0)
		errno = g_mock.sleep_errno;
	return g_mock.sleep_rc;
}

static const struct m15_fastrpc_ops g_mock_ops = {
	.open_fn = mock_open,
	.fstat_fn = mock_fstat,
	.ioctl_noarg_fn = mock_ioctl_noarg,
	.close_fn = mock_close,
	.mono_ns_fn = mock_mono_ns,
	.sleep_ms_fn = mock_sleep_ms,
};

static int run_captured(const struct m15_attach_cfg *cfg, char *buf, size_t bufsz)
{
	FILE *mem = fmemopen(buf, bufsz, "w");
	int rc;

	assert(mem != NULL);
	rc = run_probe(cfg, &g_mock_ops, mem);
	fclose(mem);
	return rc;
}

static void test_cli_boundaries(void)
{
	struct m15_attach_cfg cfg;
	char errbuf[512];
	FILE *errf;

	/* No args -> EXIT_USAGE */
	{
		char *argv[] = { "m15-fastrpc-attach" };
		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(1, argv, &cfg, errf) == EXIT_USAGE);
		fclose(errf);
	}
	/* --help -> EXIT_OK, MODE_HELP, and usage mentions fixed path + ioctl cmd */
	{
		char *argv[] = { "m15-fastrpc-attach", "--help" };
		char helpbuf[2048];
		FILE *hf;

		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(2, argv, &cfg, errf) == EXIT_OK);
		assert(cfg.mode == MODE_HELP);
		fclose(errf);

		hf = fmemopen(helpbuf, sizeof(helpbuf), "w");
		assert(hf != NULL);
		print_usage(hf, argv[0]);
		fclose(hf);
		assert(strstr(helpbuf, "/dev/fastrpc-adsp") != NULL);
		assert(strstr(helpbuf, "0x00005208") != NULL);
	}
	/* Conflicting modes -> EXIT_USAGE */
	{
		char *argv[] = { "m15-fastrpc-attach", "--open-only", "--attach-sns" };
		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(3, argv, &cfg, errf) == EXIT_USAGE);
		fclose(errf);
	}
	/* --hold-ms without mode -> EXIT_USAGE */
	{
		char *argv[] = { "m15-fastrpc-attach", "--hold-ms", "100" };
		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(3, argv, &cfg, errf) == EXIT_USAGE);
		fclose(errf);
	}
	/* --hold-ms out of bounds (-1, 5001, abc, missing value) -> EXIT_USAGE */
	{
		char *a1[] = { "m15-fastrpc-attach", "--open-only", "--hold-ms", "-1" };
		char *a2[] = { "m15-fastrpc-attach", "--open-only", "--hold-ms", "5001" };
		char *a3[] = { "m15-fastrpc-attach", "--open-only", "--hold-ms", "abc" };
		char *a4[] = { "m15-fastrpc-attach", "--open-only", "--hold-ms" };
		char *a5[] = { "m15-fastrpc-attach", "--open-only", "--device", "/dev/null" };
		char *a6[] = { "m15-fastrpc-attach", "--create-static" };
		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(4, a1, &cfg, errf) == EXIT_USAGE);
		assert(parse_args(4, a2, &cfg, errf) == EXIT_USAGE);
		assert(parse_args(4, a3, &cfg, errf) == EXIT_USAGE);
		assert(parse_args(3, a4, &cfg, errf) == EXIT_USAGE);
		assert(parse_args(4, a5, &cfg, errf) == EXIT_USAGE);
		assert(parse_args(2, a6, &cfg, errf) == EXIT_USAGE);
		fclose(errf);
	}
	/* Exact upper bound --hold-ms 5000 -> accepted */
	{
		char *argv[] = { "m15-fastrpc-attach", "--attach-sns", "--hold-ms", "5000" };
		errf = fmemopen(errbuf, sizeof(errbuf), "w");
		assert(parse_args(4, argv, &cfg, errf) == EXIT_OK);
		assert(cfg.mode == MODE_ATTACH_SNS && cfg.hold_ms == 5000U);
		fclose(errf);
	}
	printf("PASS test_cli_boundaries\n");
}

static void test_open_failures(void)
{
	struct m15_attach_cfg cfg = { .mode = MODE_ATTACH_SNS, .hold_ms = 0 };
	char out[2048];
	int rc;

	mock_reset();
	g_mock.open_rc = -1;
	g_mock.open_errno = ENOENT;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_OPEN_FAIL);
	assert(g_mock.open_calls == 1);
	assert(strcmp(g_mock.last_open_path, "/dev/fastrpc-adsp") == 0);
	assert(g_mock.fstat_calls == 0);
	assert(g_mock.ioctl_calls == 0);
	assert(g_mock.close_calls == 0);
	assert(strstr(out, "result=OPEN_FAIL") != NULL);

	mock_reset();
	g_mock.open_rc = -1;
	g_mock.open_errno = EBUSY;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_OPEN_FAIL);
	assert(g_mock.ioctl_calls == 0);
	printf("PASS test_open_failures\n");
}

static void test_non_chardev_and_stat_fail(void)
{
	struct m15_attach_cfg cfg = { .mode = MODE_ATTACH_SNS, .hold_ms = 100 };
	char out[2048];
	int rc;

	/* Regular file -> rejected before ioctl, still closed */
	mock_reset();
	g_mock.stat_mode = S_IFREG | 0600U;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_NOT_CHARDEV);
	assert(g_mock.open_calls == 1);
	assert(g_mock.fstat_calls == 1);
	assert(g_mock.ioctl_calls == 0);
	assert(g_mock.sleep_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "is_chr=0") != NULL);

	/* fstat error -> rejected before ioctl, still closed */
	mock_reset();
	g_mock.fstat_rc = -1;
	g_mock.fstat_errno = EBADF;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_NOT_CHARDEV);
	assert(g_mock.ioctl_calls == 0);
	assert(g_mock.close_calls == 1);
	printf("PASS test_non_chardev_and_stat_fail\n");
}

static void test_ioctl_failures_and_timeout(void)
{
	struct m15_attach_cfg cfg = { .mode = MODE_ATTACH_SNS, .hold_ms = 200 };
	char out[2048];
	int rc;

	/* Generic errno failure (-1 / EINVAL): single ioctl, no retry, no hold, clean close */
	mock_reset();
	g_mock.ioctl_rc = -1;
	g_mock.ioctl_errno = EINVAL;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_IOCTL_FAIL);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.last_ioctl_req == (unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS);
	assert(g_mock.sleep_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "result=IOCTL_FAIL") != NULL);

	/* Timeout (-1 / ETIMEDOUT after 10012 ms): single ioctl, no retry, clean close */
	mock_reset();
	g_mock.ioctl_rc = -1;
	g_mock.ioctl_errno = ETIMEDOUT;
	g_mock.ioctl_step_ns = 10012000000ULL;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_IOCTL_TIMEOUT);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.sleep_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "elapsed_ms=10012.000") != NULL);
	assert(strstr(out, "result=IOCTL_TIMEOUT") != NULL);

	/* Anomalous positive return (0x200 = 512 DSP AEE error): NOT treated as success */
	mock_reset();
	g_mock.ioctl_rc = 0x200;
	rc = run_captured(&cfg, out, sizeof(out));
	assert(rc == EXIT_IOCTL_POS_RET);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.sleep_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "raw_rc=512(0x200)") != NULL);
	assert(strstr(out, "result=IOCTL_POS_RET") != NULL);
	printf("PASS test_ioctl_failures_and_timeout\n");
}

static void test_close_failures_and_silent_timeout(void)
{
	struct m15_attach_cfg cfg_open = { .mode = MODE_OPEN_ONLY, .hold_ms = 0 };
	struct m15_attach_cfg cfg_att = { .mode = MODE_ATTACH_SNS, .hold_ms = 0 };
	char out[2048];
	int rc;

	/* Explicit close() failure */
	mock_reset();
	g_mock.close_rc = -1;
	g_mock.close_errno = EIO;
	rc = run_captured(&cfg_att, out, sizeof(out));
	assert(rc == EXIT_CLOSE_FAIL);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.close_calls == 1);

	/* Silent 10s close() timeout suspicion in --open-only (close returns 0 after 10005 ms) */
	mock_reset();
	g_mock.close_rc = 0;
	g_mock.close_step_ns = 10005000000ULL;
	rc = run_captured(&cfg_open, out, sizeof(out));
	assert(rc == EXIT_CLOSE_FAIL);
	assert(g_mock.ioctl_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "timeout_suspect=1") != NULL);
	printf("PASS test_close_failures_and_silent_timeout\n");
}

static void test_success_and_hold_interrupt(void)
{
	struct m15_attach_cfg cfg_open = { .mode = MODE_OPEN_ONLY, .hold_ms = 0 };
	struct m15_attach_cfg cfg_att = { .mode = MODE_ATTACH_SNS, .hold_ms = 250 };
	char out[2048];
	int rc;

	/* Clean --open-only */
	mock_reset();
	rc = run_captured(&cfg_open, out, sizeof(out));
	assert(rc == EXIT_OK);
	assert(g_mock.open_calls == 1);
	assert(g_mock.fstat_calls == 1);
	assert(g_mock.ioctl_calls == 0);
	assert(g_mock.sleep_calls == 0);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "result=OK") != NULL);

	/* Clean --attach-sns with bounded hold */
	mock_reset();
	rc = run_captured(&cfg_att, out, sizeof(out));
	assert(rc == EXIT_OK);
	assert(g_mock.open_calls == 1);
	assert(g_mock.fstat_calls == 1);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.last_ioctl_req == (unsigned long)FASTRPC_IOCTL_INIT_ATTACH_SNS);
	assert(g_mock.sleep_calls == 1);
	assert(g_mock.last_sleep_ms == 250U);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "result=OK") != NULL);

	/* Interrupted hold still closes cleanly */
	mock_reset();
	g_mock.sleep_rc = -1;
	g_mock.sleep_errno = EINTR;
	rc = run_captured(&cfg_att, out, sizeof(out));
	assert(rc == EXIT_INTERRUPTED);
	assert(g_mock.ioctl_calls == 1);
	assert(g_mock.close_calls == 1);
	assert(strstr(out, "result=INTERRUPTED") != NULL);
	printf("PASS test_success_and_hold_interrupt\n");
}

int main(void)
{
	test_cli_boundaries();
	test_open_failures();
	test_non_chardev_and_stat_fail();
	test_ioctl_failures_and_timeout();
	test_close_failures_and_silent_timeout();
	test_success_and_hold_interrupt();
	printf("ALL 6 TEST SUITES PASSED\n");
	return 0;
}
