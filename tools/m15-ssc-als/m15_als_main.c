/*
 * m15_als_main.c - CLI for M15-T4-A bounded ON_CHANGE BU27030 ambient_light sampler
 *
 * Default (no args): prints help and exits 0 without touching QRTR.
 * Explicit --live: dynamic BU27030 verify + ON_CHANGE subscription + optional
 *   --marker-file for independent SSH cover/uncover timestamps + clean release.
 * Offline modes: --replay-csv and --analyze-cycles.
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_als_core.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop_sig = 0;

static void on_stop_signal(int sig)
{
	g_stop_sig = sig;
}

static void install_signals(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_stop_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}

static void print_usage(const char *argv0)
{
	printf("M15-T4-A Bounded ON_CHANGE BU27030 Ambient Light Sampler & Offline Analyzer\n"
	       "\n"
	       "Usage (default without options prints help and exits 0):\n"
	       "  %s --help\n"
	       "  %s --live [--duration-ms N] [--max-events N] [--first-timeout-ms N]\n"
	       "            [--disable-timeout-ms N] [--drain-ms N]\n"
	       "            [--marker-file <path>] [--csv <path>] [--verbose]\n"
	       "  %s --replay-csv <path> [--tick-hz N]\n"
	       "  %s --analyze-cycles <path> [--min-cycles N] [--min-drop-ratio F]\n"
	       "                             [--min-recover-ratio F]\n"
	       "\n"
	       "Independent SSH action markers (when --marker-file is set in --live):\n"
	       "  echo cover1   >> <marker-file>\n"
	       "  echo uncover1 >> <marker-file>\n"
	       "\n"
	       "Bounds:\n"
	       "  --duration-ms : %d..%d (default 5000)\n"
	       "  --max-events  : %u..%u (default 2000)\n"
	       "  --first-timeout-ms : %d..%d (default 3000)\n"
	       "\n"
	       "Exit codes:\n"
	       "  0=OK 1=USAGE 2=NO_SERVICE 3=TRANSPORT 4=TIMEOUT 5=REMOTE_REJECT\n"
	       "  6=PARSE_ERROR 7=EMPTY_LIST 8=TARGET_MISMATCH 9=INTERRUPTED 10=ANALYSIS_FAIL\n",
	       argv0, argv0, argv0, argv0,
	       M15A_MIN_DURATION_MS, M15A_MAX_DURATION_MS,
	       M15A_MIN_EVENTS, M15A_MAX_EVENTS,
	       M15A_MIN_TIMEOUT_MS, M15A_MAX_TIMEOUT_MS);
}

static bool parse_int_range(const char *s, int lo, int hi, int *out)
{
	char *end = NULL;
	long v;

	if (!s || !*s) return false;
	errno = 0;
	v = strtol(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v < lo || v > hi) return false;
	*out = (int)v;
	return true;
}

static bool parse_double_range(const char *s, double lo, double hi, double *out)
{
	char *end = NULL;
	double v;

	if (!s || !*s) return false;
	errno = 0;
	v = strtod(s, &end);
	if (errno != 0 || !end || *end != '\0' || v < lo || v > hi) return false;
	*out = v;
	return true;
}

int main(int argc, char **argv)
{
	enum { MODE_HELP = 0, MODE_LIVE, MODE_REPLAY, MODE_CYCLES } mode = MODE_HELP;
	struct m15a_live_opts opts = {
		.duration_ms = 5000,
		.max_events = 2000u,
		.lookup_timeout_ms = 3000,
		.first_timeout_ms = 3000,
		.disable_timeout_ms = 1000,
		.drain_ms = 250,
		.marker_file = NULL,
		.csv_path = NULL,
		.verbose = false,
		.stop_flag = &g_stop_sig,
	};
	const char *in_csv = NULL;
	uint64_t override_tick_hz = 0;
	int min_cycles = 3;
	double min_drop_ratio = 0.30;
	double min_recover_ratio = 0.60;
	int i;

	if (argc <= 1) {
		print_usage(argv[0]);
		return M15A_RC_OK;
	}

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return M15A_RC_OK;
		} else if (strcmp(argv[i], "--live") == 0) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15A_RC_USAGE; }
			mode = MODE_LIVE;
		} else if (strcmp(argv[i], "--replay-csv") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15A_RC_USAGE; }
			mode = MODE_REPLAY;
			in_csv = argv[++i];
		} else if (strcmp(argv[i], "--analyze-cycles") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15A_RC_USAGE; }
			mode = MODE_CYCLES;
			in_csv = argv[++i];
		} else if (strcmp(argv[i], "--duration-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15A_MIN_DURATION_MS, M15A_MAX_DURATION_MS, &opts.duration_ms)) {
				fprintf(stderr, "ERROR invalid --duration-ms\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--max-events") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], (int)M15A_MIN_EVENTS, (int)M15A_MAX_EVENTS, &v)) {
				fprintf(stderr, "ERROR invalid --max-events\n"); return M15A_RC_USAGE;
			}
			opts.max_events = (size_t)v;
		} else if (strcmp(argv[i], "--first-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15A_MIN_TIMEOUT_MS, M15A_MAX_TIMEOUT_MS, &opts.first_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --first-timeout-ms\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--disable-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15A_MIN_TIMEOUT_MS, M15A_MAX_TIMEOUT_MS, &opts.disable_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --disable-timeout-ms\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--drain-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, M15A_MAX_DRAIN_MS, &opts.drain_ms)) {
				fprintf(stderr, "ERROR invalid --drain-ms\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--marker-file") == 0 && i + 1 < argc) {
			opts.marker_file = argv[++i];
		} else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
			opts.csv_path = argv[++i];
		} else if (strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], 1000, 100000000, &v)) {
				fprintf(stderr, "ERROR invalid --tick-hz\n"); return M15A_RC_USAGE;
			}
			override_tick_hz = (uint64_t)v;
		} else if (strcmp(argv[i], "--min-cycles") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 1, (int)M15A_MAX_CYCLES, &min_cycles)) {
				fprintf(stderr, "ERROR invalid --min-cycles\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--min-drop-ratio") == 0 && i + 1 < argc) {
			if (!parse_double_range(argv[++i], 0.05, 0.99, &min_drop_ratio)) {
				fprintf(stderr, "ERROR invalid --min-drop-ratio\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--min-recover-ratio") == 0 && i + 1 < argc) {
			if (!parse_double_range(argv[++i], 0.10, 1.00, &min_recover_ratio)) {
				fprintf(stderr, "ERROR invalid --min-recover-ratio\n"); return M15A_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--verbose") == 0) {
			opts.verbose = true;
		} else {
			fprintf(stderr, "ERROR unknown or incomplete option: %s\n", argv[i]);
			return M15A_RC_USAGE;
		}
	}

	if (mode == MODE_HELP) {
		print_usage(argv[0]);
		return M15A_RC_OK;
	}

	if (mode == MODE_REPLAY) {
		struct m15a_summary sum;
		enum m15a_rc rc = m15a_replay_csv(in_csv, override_tick_hz, &sum);
		m15a_print_summary(&sum);
		return (int)rc;
	}

	if (mode == MODE_CYCLES) {
		struct m15a_cycles_report rep;
		enum m15a_rc rc = m15a_analyze_cycles_csv(in_csv, (size_t)min_cycles,
							  min_drop_ratio, min_recover_ratio, &rep);
		m15a_print_cycles_report(&rep);
		return (int)rc;
	}

	/* MODE_LIVE */
	{
		struct m15a_transport tr_suid, tr_attr, tr_stream;
		struct m15a_endpoint ep;
		struct m15a_target tgt;
		struct m15a_summary sum;
		struct m15a_sample *samples;
		struct m15a_marker *markers;
		size_t scnt = 0, mcnt = 0;
		enum m15a_rc rc;
		int err;

		install_signals();

		err = m15a_open_qrtr_transport(&tr_suid);
		if (err < 0) { fprintf(stderr, "ERROR open AF_QIPCRTR failed: %s\n", strerror(-err)); return M15A_RC_TRANSPORT; }
		err = m15a_open_qrtr_transport(&tr_attr);
		if (err < 0) { m15a_close_transport(&tr_suid); return M15A_RC_TRANSPORT; }

		rc = m15a_discover_and_verify_als(&tr_suid, &tr_attr, opts.lookup_timeout_ms, &ep, &tgt);
		m15a_close_transport(&tr_suid);
		m15a_close_transport(&tr_attr);
		if (rc != M15A_RC_OK) {
			fprintf(stderr, "ERROR ambient_light target gate failed rc=%d(%s): %s\n",
				(int)rc, m15a_rc_name(rc),
				tgt.mismatch_reason[0] ? tgt.mismatch_reason : "discovery/attr error");
			return (int)rc;
		}

		samples = malloc(opts.max_events * sizeof(*samples));
		markers = malloc(M15A_MAX_MARKERS * sizeof(*markers));
		if (!samples || !markers) { free(samples); free(markers); return M15A_RC_TRANSPORT; }

		err = m15a_open_qrtr_transport(&tr_stream);
		if (err < 0) { free(samples); free(markers); return M15A_RC_TRANSPORT; }

		rc = m15a_capture_als_stream(&tr_stream, &tgt, &opts, samples, &scnt, markers, &mcnt, &sum);
		m15a_close_transport(&tr_stream);
		sum.release.socket_closed = true;

		if (opts.csv_path) {
			int werr = m15a_write_csv(opts.csv_path, &sum, samples, scnt, markers, mcnt);
			if (werr < 0) {
				fprintf(stderr, "ERROR write CSV '%s' failed: %s\n", opts.csv_path, strerror(-werr));
				if (rc == M15A_RC_OK) rc = M15A_RC_TRANSPORT;
			} else {
				printf("CSV_WRITTEN path=%s samples=%zu markers=%zu\n", opts.csv_path, scnt, mcnt);
			}
		}

		m15a_print_summary(&sum);
		free(samples);
		free(markers);
		return (int)rc;
	}
}
