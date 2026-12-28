/*
 * m15_mag_main.c - CLI for M15-T4-B bounded streaming QMC630x magnetometer sampler
 *
 * Default (no args): prints help and exits 0 without touching QRTR.
 * Explicit --live: dynamic QMC630x verify + single-client mag-only streaming subscription
 *   + optional --marker-file for independent SSH pose timestamps + strict full release.
 * Offline modes: --replay-csv and --analyze-rotation.
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_mag_core.h"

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
	printf("M15-T4-B Bounded Streaming QST QMC630x Magnetometer Sampler & Offline Analyzer\n"
	       "\n"
	       "Usage (default without options prints help and exits 0):\n"
	       "  %s --help\n"
	       "  %s --live [--rate 10|20|50|100] [--duration-ms N] [--max-events N]\n"
	       "            [--first-timeout-ms N] [--idle-timeout-ms N]\n"
	       "            [--disable-timeout-ms N] [--drain-ms N] [--min-status 1..3]\n"
	       "            [--marker-file <path>] [--csv <path>] [--verbose]\n"
	       "  %s --replay-csv <path> [--tick-hz N] [--min-status 1..3]\n"
	       "  %s --analyze-rotation <path> [--min-status 1..3] [--trim-start-ms N]\n"
	       "                               [--stable-win-ms N] [--trim-end-ms N]\n"
	       "                               [--min-seg-samples N] [--k-sigma F] [--k-res F]\n"
	       "\n"
	       "Standard 8-pose rotation/tilt marker sequence (independent SSH >> marker-file):\n"
	       "  flat_0 -> flat_90 -> flat_180 -> flat_270 -> flat_ret -> tilt_long -> tilt_short -> final_ret [-> end]\n"
	       "\n"
	       "Bounds:\n"
	       "  --rate            : 10, 20 (default), 50, or 100 Hz (verified against live RATES)\n"
	       "  --duration-ms     : %d..%d (default 5000)\n"
	       "  --max-events      : %u..%u (default 5000)\n"
	       "  --first-timeout-ms: %d..%d (default 3000)\n"
	       "  --idle-timeout-ms : %d..%d (default 2000)\n"
	       "\n"
	       "Exit codes:\n"
	       "  0=OK 1=USAGE 2=NO_SERVICE 3=TRANSPORT 4=TIMEOUT 5=REMOTE_REJECT 6=PARSE_ERROR\n"
	       "  7=EMPTY_LIST 8=TARGET_MISMATCH 9=INTERRUPTED 10=ANALYSIS_FAIL 11=RELEASE_FAIL\n",
	       argv0, argv0, argv0, argv0,
	       M15M_MIN_DURATION_MS, M15M_MAX_DURATION_MS,
	       M15M_MIN_EVENTS, M15M_MAX_EVENTS,
	       M15M_MIN_TIMEOUT_MS, M15M_MAX_TIMEOUT_MS,
	       M15M_MIN_IDLE_MS, M15M_MAX_IDLE_MS);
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
	enum { MODE_HELP = 0, MODE_LIVE, MODE_REPLAY, MODE_ROTATION } mode = MODE_HELP;
	struct m15m_live_opts opts = {
		.rate_hz = 20.0f,
		.duration_ms = 5000,
		.max_events = 5000u,
		.lookup_timeout_ms = 3000,
		.first_timeout_ms = 3000,
		.idle_timeout_ms = 2000,
		.disable_timeout_ms = 1000,
		.drain_ms = 250,
		.min_status = 1u,
		.marker_file = NULL,
		.csv_path = NULL,
		.verbose = false,
		.stop_flag = &g_stop_sig,
	};
	struct m15m_rot_opts ropts;
	const char *in_csv = NULL;
	uint64_t override_tick_hz = 0;
	int i;

	m15m_default_rot_opts(&ropts);

	if (argc <= 1) {
		print_usage(argv[0]);
		return M15M_RC_OK;
	}

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return M15M_RC_OK;
		} else if (strcmp(argv[i], "--live") == 0) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15M_RC_USAGE; }
			mode = MODE_LIVE;
		} else if (strcmp(argv[i], "--replay-csv") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15M_RC_USAGE; }
			mode = MODE_REPLAY;
			in_csv = argv[++i];
		} else if (strcmp(argv[i], "--analyze-rotation") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15M_RC_USAGE; }
			mode = MODE_ROTATION;
			in_csv = argv[++i];
		} else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
			double rv = 0.0;
			if (!parse_double_range(argv[++i], 1.0, 200.0, &rv) || !m15m_is_allowed_rate((float)rv)) {
				fprintf(stderr, "ERROR invalid --rate (allowed: 10, 20, 50, 100)\n");
				return M15M_RC_USAGE;
			}
			opts.rate_hz = (float)rv;
		} else if (strcmp(argv[i], "--duration-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15M_MIN_DURATION_MS, M15M_MAX_DURATION_MS, &opts.duration_ms)) {
				fprintf(stderr, "ERROR invalid --duration-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--max-events") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], (int)M15M_MIN_EVENTS, (int)M15M_MAX_EVENTS, &v)) {
				fprintf(stderr, "ERROR invalid --max-events\n"); return M15M_RC_USAGE;
			}
			opts.max_events = (size_t)v;
		} else if (strcmp(argv[i], "--first-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15M_MIN_TIMEOUT_MS, M15M_MAX_TIMEOUT_MS, &opts.first_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --first-timeout-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--idle-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15M_MIN_IDLE_MS, M15M_MAX_IDLE_MS, &opts.idle_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --idle-timeout-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--disable-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15M_MIN_TIMEOUT_MS, M15M_MAX_TIMEOUT_MS, &opts.disable_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --disable-timeout-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--drain-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, M15M_MAX_DRAIN_MS, &opts.drain_ms)) {
				fprintf(stderr, "ERROR invalid --drain-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--min-status") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], 1, 3, &v)) {
				fprintf(stderr, "ERROR invalid --min-status (must be 1..3; 0=UNRELIABLE forbidden)\n");
				return M15M_RC_USAGE;
			}
			opts.min_status = (uint8_t)v;
			ropts.min_status = (uint8_t)v;
		} else if (strcmp(argv[i], "--trim-start-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, 5000, &ropts.trim_start_ms)) {
				fprintf(stderr, "ERROR invalid --trim-start-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--stable-win-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 500, 30000, &ropts.stable_win_ms)) {
				fprintf(stderr, "ERROR invalid --stable-win-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--trim-end-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, 5000, &ropts.trim_end_ms)) {
				fprintf(stderr, "ERROR invalid --trim-end-ms\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--min-seg-samples") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], 5, 1000, &v)) {
				fprintf(stderr, "ERROR invalid --min-seg-samples\n"); return M15M_RC_USAGE;
			}
			ropts.min_seg_samples = (size_t)v;
		} else if (strcmp(argv[i], "--k-sigma") == 0 && i + 1 < argc) {
			if (!parse_double_range(argv[++i], 3.0, 100.0, &ropts.k_sigma)) {
				fprintf(stderr, "ERROR invalid --k-sigma\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--k-res") == 0 && i + 1 < argc) {
			if (!parse_double_range(argv[++i], 5.0, 500.0, &ropts.k_res)) {
				fprintf(stderr, "ERROR invalid --k-res\n"); return M15M_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--marker-file") == 0 && i + 1 < argc) {
			opts.marker_file = argv[++i];
		} else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
			opts.csv_path = argv[++i];
		} else if (strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], 1000, 100000000, &v)) {
				fprintf(stderr, "ERROR invalid --tick-hz\n"); return M15M_RC_USAGE;
			}
			override_tick_hz = (uint64_t)v;
		} else if (strcmp(argv[i], "--verbose") == 0) {
			opts.verbose = true;
		} else {
			fprintf(stderr, "ERROR unknown or incomplete option: %s\n", argv[i]);
			return M15M_RC_USAGE;
		}
	}

	if (mode == MODE_HELP) {
		print_usage(argv[0]);
		return M15M_RC_OK;
	}

	if (mode == MODE_REPLAY) {
		struct m15m_summary sum;
		enum m15m_rc rc = m15m_replay_csv(in_csv, override_tick_hz, opts.min_status, &sum);
		m15m_print_summary(&sum);
		return (int)rc;
	}

	if (mode == MODE_ROTATION) {
		struct m15m_rotation_report rep;
		enum m15m_rc rc = m15m_analyze_rotation_csv(in_csv, &ropts, &rep);
		m15m_print_rotation_report(&rep);
		return (int)rc;
	}

	/* MODE_LIVE */
	{
		struct m15m_transport tr_suid, tr_attr, tr_stream;
		struct m15m_endpoint ep;
		struct m15m_target tgt;
		struct m15m_summary sum;
		struct m15m_sample *samples;
		struct m15m_marker *markers;
		size_t scnt = 0, mcnt = 0;
		enum m15m_rc rc;
		int err;

		install_signals();

		err = m15m_open_qrtr_transport(&tr_suid);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR failed: %s\n", strerror(-err));
			return M15M_RC_TRANSPORT;
		}
		err = m15m_open_qrtr_transport(&tr_attr);
		if (err < 0) {
			(void)m15m_close_transport(&tr_suid);
			return M15M_RC_TRANSPORT;
		}

		rc = m15m_discover_and_verify_mag(&tr_suid, &tr_attr, opts.lookup_timeout_ms,
						  opts.rate_hz, &ep, &tgt);
		(void)m15m_close_transport(&tr_suid);
		(void)m15m_close_transport(&tr_attr);
		if (rc != M15M_RC_OK) {
			fprintf(stderr, "ERROR mag target gate failed rc=%d(%s): %s\n",
				(int)rc, m15m_rc_name(rc),
				tgt.mismatch_reason[0] ? tgt.mismatch_reason : "discovery/attr error");
			return (int)rc;
		}

		samples = malloc(opts.max_events * sizeof(*samples));
		markers = malloc(M15M_MAX_MARKERS * sizeof(*markers));
		if (!samples || !markers) {
			free(samples);
			free(markers);
			return M15M_RC_TRANSPORT;
		}

		err = m15m_open_qrtr_transport(&tr_stream);
		if (err < 0) {
			free(samples);
			free(markers);
			return M15M_RC_TRANSPORT;
		}

		/* m15m_capture_mag_stream performs DISABLE + drain + DEL_LOOKUP + close() */
		rc = m15m_capture_mag_stream(&tr_stream, &tgt, &opts, samples, &scnt, markers, &mcnt, &sum);

		if (opts.csv_path) {
			int werr = m15m_write_csv(opts.csv_path, &sum, samples, scnt, markers, mcnt);
			if (werr < 0) {
				fprintf(stderr, "ERROR write CSV '%s' failed: %s\n",
					opts.csv_path, strerror(-werr));
				if (rc == M15M_RC_OK) rc = M15M_RC_TRANSPORT;
			} else {
				printf("CSV_WRITTEN path=%s samples=%zu markers=%zu\n",
				       opts.csv_path, scnt, mcnt);
			}
		}

		m15m_print_summary(&sum);
		free(samples);
		free(markers);
		return (int)rc;
	}
}
