/*
 * m15_accel_main.c - CLI for M15-T2 bounded 25 Hz BMA4xy accelerometer sampler
 *
 * Default (no args): prints help and exits 0 without touching QRTR.
 * Explicit --live: dynamically discovers & verifies BOSCH bma4xy accel,
 *   subscribes at 25 Hz only with strict time/sample/memory/idle bounds,
 *   handles SIGINT/SIGTERM, performs Layer 1 DISABLE_REQ + Layer 2 close.
 * Offline modes: --replay-csv and --analyze-sixface require zero device access.
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_accel_core.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop_signal = 0;

static void handle_stop_signal(int sig)
{
	g_stop_signal = sig;
}

static void install_signal_handlers(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_stop_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* Do NOT set SA_RESTART so poll() wakes immediately */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}

static void print_usage(const char *argv0)
{
	printf("M15-T2 Bounded 25 Hz BMA4xy Accelerometer Sampler & Offline Analyzer\n"
	       "\n"
	       "Usage (default without options prints this help and exits 0):\n"
	       "  %s --help\n"
	       "  %s --live [--rate 25] [--duration-ms N] [--max-samples N]\n"
	       "            [--lookup-timeout-ms N] [--first-timeout-ms N] [--idle-timeout-ms N]\n"
	       "            [--disable-timeout-ms N] [--drain-ms N] [--csv <path>] [--verbose]\n"
	       "  %s --replay-csv <path> [--tick-hz N]\n"
	       "  %s --analyze-sixface --face-up <csv> --face-down <csv>\n"
	       "                       --face-left <csv> --face-right <csv>\n"
	       "                       --face-top <csv> --face-bottom <csv>\n"
	       "                       [--trim-ms N] [--min-stable-ms N] [--tick-hz N]\n"
	       "\n"
	       "Strict T2 bounds:\n"
	       "  --rate               : ONLY 25 Hz permitted\n"
	       "  --duration-ms        : %d..%d (default 5000)\n"
	       "  --max-samples        : %u..%u (default 2000)\n"
	       "  --lookup-timeout-ms  : %d..%d (default 3000)\n"
	       "  --first-timeout-ms   : %d..%d (default 2000)\n"
	       "  --idle-timeout-ms    : %d..%d (default 1500)\n"
	       "  --disable-timeout-ms : %d..%d (default 1000)\n"
	       "  --drain-ms           : 0..%d (default 250)\n"
	       "  --trim-ms            : 0..5000 (default 500)\n"
	       "  --min-stable-ms      : 500..60000 (default 4500)\n"
	       "\n"
	       "Exit codes:\n"
	       "  0=OK 1=USAGE 2=NO_SERVICE 3=TRANSPORT 4=TIMEOUT 5=REMOTE_REJECT\n"
	       "  6=PARSE_ERROR 7=EMPTY_LIST 8=TARGET_MISMATCH 9=INTERRUPTED 10=ANALYSIS_FAIL\n",
	       argv0, argv0, argv0, argv0,
	       M15_ACCEL_MIN_DURATION_MS, M15_ACCEL_MAX_DURATION_MS,
	       M15_ACCEL_MIN_SAMPLES, M15_ACCEL_MAX_SAMPLES,
	       M15_ACCEL_MIN_TIMEOUT_MS, M15_ACCEL_MAX_TIMEOUT_MS,
	       M15_ACCEL_MIN_TIMEOUT_MS, M15_ACCEL_MAX_TIMEOUT_MS,
	       M15_ACCEL_MIN_TIMEOUT_MS, M15_ACCEL_MAX_TIMEOUT_MS,
	       M15_ACCEL_MIN_TIMEOUT_MS, M15_ACCEL_MAX_TIMEOUT_MS,
	       M15_ACCEL_MAX_DRAIN_MS);
}

static bool parse_int_range(const char *s, int lo, int hi, int *out)
{
	char *end = NULL;
	long v;

	if (!s || !*s)
		return false;
	errno = 0;
	v = strtol(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v < lo || v > hi)
		return false;
	*out = (int)v;
	return true;
}

static bool parse_u64_positive(const char *s, uint64_t *out)
{
	char *end = NULL;
	unsigned long long v;

	if (!s || !*s || s[0] == '-')
		return false;
	errno = 0;
	v = strtoull(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v == 0)
		return false;
	*out = (uint64_t)v;
	return true;
}

int main(int argc, char **argv)
{
	enum { MODE_HELP = 0, MODE_LIVE, MODE_REPLAY, MODE_SIXFACE } mode = MODE_HELP;
	struct m15_capture_opts opts = {
		.rate_hz = M15_ACCEL_ALLOWED_RATE_HZ,
		.duration_ms = 5000,
		.max_samples = 2000u,
		.lookup_timeout_ms = 3000,
		.first_timeout_ms = 2000,
		.idle_timeout_ms = 1500,
		.disable_timeout_ms = 1000,
		.drain_ms = 250,
		.verbose = false,
		.stop_flag = &g_stop_signal,
	};
	const char *csv_path = NULL;
	const char *replay_path = NULL;
	const char *face_paths[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
	uint64_t override_tick_hz = 0;
	int trim_ms = 500;
	int min_stable_ms = 4500;
	int i;

	if (argc <= 1) {
		print_usage(argv[0]);
		return M15_RC_OK;
	}

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return M15_RC_OK;
		} else if (strcmp(argv[i], "--live") == 0) {
			if (mode != MODE_HELP) {
				fprintf(stderr, "ERROR conflicting modes\n");
				return M15_RC_USAGE;
			}
			mode = MODE_LIVE;
		} else if (strcmp(argv[i], "--replay-csv") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) {
				fprintf(stderr, "ERROR conflicting modes\n");
				return M15_RC_USAGE;
			}
			mode = MODE_REPLAY;
			replay_path = argv[++i];
		} else if (strcmp(argv[i], "--analyze-sixface") == 0) {
			if (mode != MODE_HELP) {
				fprintf(stderr, "ERROR conflicting modes\n");
				return M15_RC_USAGE;
			}
			mode = MODE_SIXFACE;
		} else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
			char *end = NULL;
			float rv = strtof(argv[++i], &end);
			if (!end || *end != '\0' || fabsf(rv - M15_ACCEL_ALLOWED_RATE_HZ) > 1e-3f) {
				fprintf(stderr, "ERROR --rate only permits 25 Hz in M15-T2\n");
				return M15_RC_USAGE;
			}
			opts.rate_hz = M15_ACCEL_ALLOWED_RATE_HZ;
		} else if (strcmp(argv[i], "--duration-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15_ACCEL_MIN_DURATION_MS,
					     M15_ACCEL_MAX_DURATION_MS, &opts.duration_ms)) {
				fprintf(stderr, "ERROR invalid --duration-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--max-samples") == 0 && i + 1 < argc) {
			int ms = 0;
			if (!parse_int_range(argv[++i], (int)M15_ACCEL_MIN_SAMPLES,
					     (int)M15_ACCEL_MAX_SAMPLES, &ms)) {
				fprintf(stderr, "ERROR invalid --max-samples\n");
				return M15_RC_USAGE;
			}
			opts.max_samples = (size_t)ms;
		} else if (strcmp(argv[i], "--lookup-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15_ACCEL_MIN_TIMEOUT_MS,
					     M15_ACCEL_MAX_TIMEOUT_MS, &opts.lookup_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --lookup-timeout-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--first-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15_ACCEL_MIN_TIMEOUT_MS,
					     M15_ACCEL_MAX_TIMEOUT_MS, &opts.first_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --first-timeout-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--idle-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15_ACCEL_MIN_TIMEOUT_MS,
					     M15_ACCEL_MAX_TIMEOUT_MS, &opts.idle_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --idle-timeout-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--disable-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15_ACCEL_MIN_TIMEOUT_MS,
					     M15_ACCEL_MAX_TIMEOUT_MS, &opts.disable_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --disable-timeout-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--drain-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, M15_ACCEL_MAX_DRAIN_MS, &opts.drain_ms)) {
				fprintf(stderr, "ERROR invalid --drain-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
			csv_path = argv[++i];
		} else if (strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) {
			if (!parse_u64_positive(argv[++i], &override_tick_hz)) {
				fprintf(stderr, "ERROR invalid --tick-hz\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--trim-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, 5000, &trim_ms)) {
				fprintf(stderr, "ERROR invalid --trim-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--min-stable-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 500, 60000, &min_stable_ms)) {
				fprintf(stderr, "ERROR invalid --min-stable-ms\n");
				return M15_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--face-up") == 0 && i + 1 < argc) {
			face_paths[0] = argv[++i];
		} else if (strcmp(argv[i], "--face-down") == 0 && i + 1 < argc) {
			face_paths[1] = argv[++i];
		} else if (strcmp(argv[i], "--face-left") == 0 && i + 1 < argc) {
			face_paths[2] = argv[++i];
		} else if (strcmp(argv[i], "--face-right") == 0 && i + 1 < argc) {
			face_paths[3] = argv[++i];
		} else if (strcmp(argv[i], "--face-top") == 0 && i + 1 < argc) {
			face_paths[4] = argv[++i];
		} else if (strcmp(argv[i], "--face-bottom") == 0 && i + 1 < argc) {
			face_paths[5] = argv[++i];
		} else if (strcmp(argv[i], "--verbose") == 0) {
			opts.verbose = true;
		} else {
			fprintf(stderr, "ERROR unknown or incomplete option: %s\n", argv[i]);
			return M15_RC_USAGE;
		}
	}

	if (mode == MODE_HELP) {
		print_usage(argv[0]);
		return M15_RC_OK;
	}

	if (mode == MODE_REPLAY) {
		struct m15_accel_sample *samples = malloc(M15_ACCEL_MAX_SAMPLES * sizeof(*samples));
		struct m15_accel_summary sum;
		size_t count = 0;
		uint64_t csv_tick_hz = 0, tick_hz;
		const char *tick_src = "CSV_HEADER";
		char src_label[32];
		int err;

		if (!samples)
			return M15_RC_TRANSPORT;
		err = m15_read_csv(replay_path, samples, M15_ACCEL_MAX_SAMPLES,
				   &count, &csv_tick_hz, src_label, sizeof(src_label));
		if (err < 0) {
			fprintf(stderr, "ERROR reading CSV '%s': %s\n", replay_path, strerror(-err));
			free(samples);
			return M15_RC_PARSE_ERROR;
		}
		if (override_tick_hz > 0) {
			tick_hz = override_tick_hz;
			tick_src = "CLI_OVERRIDE";
		} else if (csv_tick_hz > 0) {
			tick_hz = csv_tick_hz;
			tick_src = "CSV_HEADER";
		} else {
			tick_hz = m15_detect_tick_hz(&tick_src);
		}
		memset(&sum, 0, sizeof(sum));
		snprintf(sum.source_label, sizeof(sum.source_label), "%s", src_label);
		sum.rc = (count > 0) ? M15_RC_OK : M15_RC_EMPTY_LIST;
		m15_compute_summary(samples, count, count > 0 ? samples[0].host_mono_ns : 0,
				    tick_hz, tick_src, opts.rate_hz, &sum);
		m15_print_summary(&sum);
		free(samples);
		return (int)sum.rc;
	}

	if (mode == MODE_SIXFACE) {
		struct m15_sixface_report rep;
		enum m15_accel_rc rc;

		for (i = 0; i < 6; i++) {
			if (!face_paths[i]) {
				fprintf(stderr, "ERROR --analyze-sixface requires all 6 --face-* CSV paths\n");
				return M15_RC_USAGE;
			}
		}
		rc = m15_analyze_sixface(face_paths, trim_ms, min_stable_ms, override_tick_hz, &rep);
		m15_print_sixface_report(&rep);
		return (int)rc;
	}

	/* MODE_LIVE */
	{
		struct m15_accel_transport tr_suid, tr_attr, tr_stream;
		struct m15_endpoint ep;
		struct m15_accel_target target;
		struct m15_accel_summary summary;
		struct m15_accel_sample *samples;
		size_t count = 0;
		enum m15_accel_rc rc;
		int err;

		install_signal_handlers();

		err = m15_open_qrtr_transport(&tr_suid);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (suid) failed: %s\n", strerror(-err));
			return M15_RC_TRANSPORT;
		}
		err = m15_open_qrtr_transport(&tr_attr);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (attr) failed: %s\n", strerror(-err));
			m15_close_transport(&tr_suid);
			return M15_RC_TRANSPORT;
		}

		rc = m15_discover_and_verify_accel(&tr_suid, &tr_attr,
						   opts.lookup_timeout_ms, opts.verbose,
						   &ep, &target);
		m15_close_transport(&tr_suid);
		m15_close_transport(&tr_attr);

		if (rc != M15_RC_OK) {
			fprintf(stderr, "ERROR accel target verification failed rc=%d(%s): %s\n",
				(int)rc, m15_rc_name(rc),
				target.mismatch_reason[0] ? target.mismatch_reason : "discovery/attr error");
			return (int)rc;
		}

		samples = malloc(opts.max_samples * sizeof(*samples));
		if (!samples) {
			fprintf(stderr, "ERROR sample buffer allocation failed\n");
			return M15_RC_TRANSPORT;
		}

		err = m15_open_qrtr_transport(&tr_stream);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (stream) failed: %s\n", strerror(-err));
			free(samples);
			return M15_RC_TRANSPORT;
		}

		rc = m15_capture_accel_stream(&tr_stream, &target, &opts, samples, &count, &summary);
		m15_close_transport(&tr_stream);
		summary.release.socket_closed = true;

		if (csv_path) {
			int werr = m15_write_csv(csv_path, &summary, samples, count);
			if (werr < 0) {
				fprintf(stderr, "ERROR write CSV '%s' failed: %s\n",
					csv_path, strerror(-werr));
				if (rc == M15_RC_OK)
					rc = M15_RC_TRANSPORT;
			} else {
				printf("CSV_WRITTEN path=%s rows=%zu\n", csv_path, count);
			}
		}

		m15_print_summary(&summary);
		free(samples);
		return (int)rc;
	}
}
