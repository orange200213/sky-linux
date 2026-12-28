/*
 * m15_orient_main.c - CLI for M15-T3 4-way orientation & rotation-lock daemon/replayer
 *
 * Default (no args): prints help and exits 0 (offline safe).
 * Offline mode: --replay-csv <path> [--lock-events "lock@3000,unlock@9000"]
 * Live mode: explicit --live (dynamic accel verify + 25 Hz bounded stream +
 *   SIGUSR1/SIGUSR2 or --lock-file lock/unlock + SIGINT/SIGTERM clean release).
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_orient_sm.h"
#include "m15_orient_ssc.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop_sig = 0;
static volatile sig_atomic_t g_lock_sig = 0; /* 1=SIGUSR1(lock), 2=SIGUSR2(unlock) */

static void on_stop_signal(int sig)
{
	g_stop_sig = sig;
}

static void on_lock_signal(int sig)
{
	if (sig == SIGUSR1)
		g_lock_sig = 1;
	else if (sig == SIGUSR2)
		g_lock_sig = 2;
}

static void install_signals(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* Do NOT set SA_RESTART so poll() wakes immediately */
	sa.sa_handler = on_stop_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	sa.sa_handler = on_lock_signal;
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGUSR2, &sa, NULL);
}

static void print_change_event(const struct m15_orient_change_event *ev, void *ctx)
{
	(void)ctx;
	printf("ORIENT_CHANGE seq=%u from=%s to=%s latency_ms=%.1f dsp_rel_ms=%.1f"
	       " dsp_ts=%" PRIu64 " host_ns=%" PRId64 " samples=%u xyz=(%.3f,%.3f,%.3f)\n",
	       ev->seq, m15_orient_name(ev->from), m15_orient_name(ev->to),
	       ev->latency_ms, ev->dsp_rel_ms, ev->dsp_ts_ticks, ev->host_mono_ns,
	       ev->cand_samples, (double)ev->ax, (double)ev->ay, (double)ev->az);
	fflush(stdout);
}

static void print_lock_event(const struct m15_orient_lock_event *ev, void *ctx)
{
	(void)ctx;
	printf("LOCK_STATE locked=%d current=%s reason=%s dsp_rel_ms=%.1f"
	       " dsp_ts=%" PRIu64 " host_ns=%" PRId64 "\n",
	       ev->locked ? 1 : 0, m15_orient_name(ev->current), ev->reason,
	       ev->dsp_rel_ms, ev->dsp_ts_ticks, ev->host_mono_ns);
	fflush(stdout);
}

static void print_orient_stats(const struct m15_orient_stats *st,
			       enum m15_orient final_o, bool final_locked)
{
	double avg_lat = (st->change_count > 0) ? (st->sum_latency_ms / (double)st->change_count) : 0.0;

	printf("state final_orient=%s final_locked=%d changes=%zu lock_transitions=%zu\n",
	       m15_orient_name(final_o), final_locked ? 1 : 0,
	       st->change_count, st->lock_transitions);
	printf("latency_ms min=%.1f avg=%.1f max=%.1f\n",
	       st->min_latency_ms, avg_lat, st->max_latency_ms);
	printf("samples total=%zu accepted=%zu gap_resets=%zu\n",
	       st->total_samples, st->accepted_samples, st->gap_resets);
	printf("rejects flat=%zu diagonal=%zu dyn_accel=%zu locked=%zu unreliable=%zu nonfinite=%zu ts_nonmono=%zu\n",
	       st->reject_flat, st->reject_diagonal, st->reject_dyn_accel,
	       st->reject_locked, st->reject_unreliable, st->reject_nonfinite,
	       st->reject_ts_nonmono);
}

static void print_usage(const char *argv0)
{
	printf("M15-T3 4-Way Physical Orientation & Rotation-Lock Tool (BMA4xy 25 Hz)\n"
	       "\n"
	       "Physical top-edge labels: top (+Y), bottom (-Y), left (-X), right (+X), initial unknown\n"
	       "\n"
	       "Usage (default without options prints help and exits 0):\n"
	       "  %s --help\n"
	       "  %s --replay-csv <path> [--stable-ms N] [--lock-events <spec>]\n"
	       "                         [--start-locked] [--tick-hz N]\n"
	       "  %s --live [--duration-ms N] [--max-samples N] [--stable-ms N]\n"
	       "            [--start-locked] [--lock-file <path>] [--pid-file <path>]\n"
	       "            [--csv <path>] [--first-timeout-ms N] [--idle-timeout-ms N]\n"
	       "            [--disable-timeout-ms N] [--drain-ms N] [--verbose]\n"
	       "\n"
	       "Scriptable lock/unlock:\n"
	       "  Live   : SIGUSR1=lock, SIGUSR2=unlock, or write '1'/'0' to --lock-file\n"
	       "  Offline: --lock-events \"lock@3000,unlock@9000\" (relative DSP ms)\n"
	       "\n"
	       "Bounds:\n"
	       "  --stable-ms   : 300..3000 (default 700)\n"
	       "  --duration-ms : %d..%d (default 30000)\n"
	       "  --max-samples : %u..%u (default 10000)\n"
	       "\n"
	       "Exit codes:\n"
	       "  0=OK 1=USAGE 2=NO_SERVICE 3=TRANSPORT 4=TIMEOUT 5=REMOTE_REJECT\n"
	       "  6=PARSE_ERROR 7=EMPTY_LIST 8=TARGET_MISMATCH 9=INTERRUPTED\n",
	       argv0, argv0, argv0,
	       M15O_MIN_DURATION_MS, M15O_MAX_DURATION_MS,
	       M15O_MIN_SAMPLES, M15O_MAX_SAMPLES);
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

static bool parse_u64_pos(const char *s, uint64_t *out)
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
	enum { MODE_HELP = 0, MODE_REPLAY, MODE_LIVE } mode = MODE_HELP;
	struct m15_orient_cfg ocfg;
	struct m15o_live_opts lopts = {
		.duration_ms = 30000,
		.max_samples = 10000u,
		.lookup_timeout_ms = 3000,
		.first_timeout_ms = 2000,
		.idle_timeout_ms = 1500,
		.disable_timeout_ms = 1000,
		.drain_ms = 250,
		.lock_file = NULL,
		.csv_path = NULL,
		.verbose = false,
		.stop_flag = &g_stop_sig,
		.lock_sig_flag = &g_lock_sig,
	};
	const char *replay_path = NULL;
	const char *lock_events_spec = NULL;
	const char *pid_file = NULL;
	uint64_t override_tick_hz = 0;
	int i;

	m15_orient_default_cfg(&ocfg);

	if (argc <= 1) {
		print_usage(argv[0]);
		return M15O_RC_OK;
	}

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return M15O_RC_OK;
		} else if (strcmp(argv[i], "--replay-csv") == 0 && i + 1 < argc) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15O_RC_USAGE; }
			mode = MODE_REPLAY;
			replay_path = argv[++i];
		} else if (strcmp(argv[i], "--live") == 0) {
			if (mode != MODE_HELP) { fprintf(stderr, "ERROR conflicting modes\n"); return M15O_RC_USAGE; }
			mode = MODE_LIVE;
		} else if (strcmp(argv[i], "--stable-ms") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], 300, 3000, &v)) {
				fprintf(stderr, "ERROR invalid --stable-ms (300..3000)\n");
				return M15O_RC_USAGE;
			}
			ocfg.stable_ms = (double)v;
		} else if (strcmp(argv[i], "--start-locked") == 0) {
			ocfg.start_locked = true;
		} else if (strcmp(argv[i], "--lock-events") == 0 && i + 1 < argc) {
			lock_events_spec = argv[++i];
		} else if (strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) {
			if (!parse_u64_pos(argv[++i], &override_tick_hz)) {
				fprintf(stderr, "ERROR invalid --tick-hz\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--duration-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15O_MIN_DURATION_MS, M15O_MAX_DURATION_MS,
					     &lopts.duration_ms)) {
				fprintf(stderr, "ERROR invalid --duration-ms\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--max-samples") == 0 && i + 1 < argc) {
			int v = 0;
			if (!parse_int_range(argv[++i], (int)M15O_MIN_SAMPLES, (int)M15O_MAX_SAMPLES, &v)) {
				fprintf(stderr, "ERROR invalid --max-samples\n");
				return M15O_RC_USAGE;
			}
			lopts.max_samples = (size_t)v;
		} else if (strcmp(argv[i], "--first-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15O_MIN_TIMEOUT_MS, M15O_MAX_TIMEOUT_MS,
					     &lopts.first_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --first-timeout-ms\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--idle-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15O_MIN_TIMEOUT_MS, M15O_MAX_TIMEOUT_MS,
					     &lopts.idle_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --idle-timeout-ms\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--disable-timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], M15O_MIN_TIMEOUT_MS, M15O_MAX_TIMEOUT_MS,
					     &lopts.disable_timeout_ms)) {
				fprintf(stderr, "ERROR invalid --disable-timeout-ms\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--drain-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, M15O_MAX_DRAIN_MS, &lopts.drain_ms)) {
				fprintf(stderr, "ERROR invalid --drain-ms\n");
				return M15O_RC_USAGE;
			}
		} else if (strcmp(argv[i], "--lock-file") == 0 && i + 1 < argc) {
			lopts.lock_file = argv[++i];
		} else if (strcmp(argv[i], "--pid-file") == 0 && i + 1 < argc) {
			pid_file = argv[++i];
		} else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
			lopts.csv_path = argv[++i];
		} else if (strcmp(argv[i], "--verbose") == 0) {
			lopts.verbose = true;
		} else {
			fprintf(stderr, "ERROR unknown or incomplete option: %s\n", argv[i]);
			return M15O_RC_USAGE;
		}
	}

	if (mode == MODE_HELP) {
		print_usage(argv[0]);
		return M15O_RC_OK;
	}

	if (mode == MODE_REPLAY) {
		struct m15_lock_schedule sched;
		struct m15_replay_report rep;

		if (!m15_parse_lock_schedule(lock_events_spec, &sched)) {
			fprintf(stderr, "ERROR invalid --lock-events (expected e.g. lock@3000,unlock@9000)\n");
			return M15O_RC_USAGE;
		}
		m15_orient_replay_csv(replay_path, &ocfg, override_tick_hz, &sched,
				      print_change_event, print_lock_event, NULL, &rep);
		printf("=== M15-T3 ORIENTATION SUMMARY ===\n");
		printf("mode=REPLAY source=%s file=%s rc=%d(%s) stable_ms=%.0f tick_hz=%" PRIu64 "(%s) bad_csv_lines=%zu\n",
		       rep.source_label, replay_path, rep.rc, m15o_rc_name((enum m15o_rc)rep.rc),
		       ocfg.stable_ms, rep.tick_hz,
		       rep.tick_hz_source ? rep.tick_hz_source : "UNKNOWN", rep.bad_csv_lines);
		print_orient_stats(&rep.stats, rep.final_orient, rep.final_locked);
		return rep.rc;
	}

	/* MODE_LIVE */
	{
		struct m15o_transport tr_suid, tr_attr, tr_stream;
		struct m15o_endpoint ep;
		struct m15o_target tgt;
		struct m15o_live_summary sum;
		enum m15o_rc rc;
		int err;

		install_signals();

		if (pid_file) {
			FILE *pf = fopen(pid_file, "w");
			if (!pf) {
				fprintf(stderr, "ERROR write --pid-file '%s' failed: %s\n",
					pid_file, strerror(errno));
				return M15O_RC_TRANSPORT;
			}
			fprintf(pf, "%ld\n", (long)getpid());
			fclose(pf);
		}

		err = m15o_open_qrtr_transport(&tr_suid);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (suid) failed: %s\n", strerror(-err));
			if (pid_file) (void)unlink(pid_file);
			return M15O_RC_TRANSPORT;
		}
		err = m15o_open_qrtr_transport(&tr_attr);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (attr) failed: %s\n", strerror(-err));
			m15o_close_transport(&tr_suid);
			if (pid_file) (void)unlink(pid_file);
			return M15O_RC_TRANSPORT;
		}

		rc = m15o_discover_and_verify_accel(&tr_suid, &tr_attr,
						    lopts.lookup_timeout_ms, &ep, &tgt);
		m15o_close_transport(&tr_suid);
		m15o_close_transport(&tr_attr);

		if (rc != M15O_RC_OK) {
			fprintf(stderr, "ERROR accel target gate failed rc=%d(%s): %s\n",
				(int)rc, m15o_rc_name(rc),
				tgt.mismatch_reason[0] ? tgt.mismatch_reason : "discovery/attr error");
			if (pid_file) (void)unlink(pid_file);
			return (int)rc;
		}

		err = m15o_open_qrtr_transport(&tr_stream);
		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR (stream) failed: %s\n", strerror(-err));
			if (pid_file) (void)unlink(pid_file);
			return M15O_RC_TRANSPORT;
		}

		printf("ORIENT_START mode=LIVE pid=%ld suid=0x%016" PRIx64 ":0x%016" PRIx64
		       " name=%s vendor=%s rate_hz=25 stable_ms=%.0f duration_ms=%d start_locked=%d\n",
		       (long)getpid(), tgt.suid.high, tgt.suid.low, tgt.name, tgt.vendor,
		       ocfg.stable_ms, lopts.duration_ms, ocfg.start_locked ? 1 : 0);
		fflush(stdout);

		rc = m15o_run_live_orientation(&tr_stream, &tgt, &ocfg, &lopts,
					       print_change_event, print_lock_event, NULL, &sum);
		m15o_close_transport(&tr_stream);
		sum.release.socket_closed = true;

		if (pid_file)
			(void)unlink(pid_file);

		printf("=== M15-T3 ORIENTATION SUMMARY ===\n");
		printf("mode=LIVE rc=%d(%s) stable_ms=%.0f first_frame_ms=%.2f elapsed_ms=%.1f"
		       " tick_hz=%" PRIu64 "(%s) batches=%zu bad_len=%zu ignored_pkt=%zu ignored_ev=%zu\n",
		       (int)rc, m15o_rc_name(rc), ocfg.stable_ms,
		       sum.first_frame_ms, sum.total_elapsed_ms,
		       sum.tick_hz, sum.tick_hz_source ? sum.tick_hz_source : "UNKNOWN",
		       sum.qmi_batches, sum.bad_len_events, sum.ignored_packets, sum.ignored_events);
		if (sum.phys_cfg_seen) {
			printf("phys_cfg sample_rate=%.1f op_mode=%s dri=%d\n",
			       (double)sum.phys_sample_rate,
			       sum.phys_op_mode[0] ? sum.phys_op_mode : "-",
			       sum.phys_dri ? 1 : 0);
		}
		print_orient_stats(&sum.orient_stats, sum.final_orient, sum.final_locked);
		printf("release disable_sent=%d disable_ack=%d qmi_res=%u sns_res=%u post_disable_trailing=%zu"
		       " del_lookup=%d sock_closed=%d stop_sig=%d\n",
		       sum.release.disable_attempted ? 1 : 0,
		       sum.release.disable_got_resp ? 1 : 0,
		       sum.release.disable_qmi_res, sum.release.disable_sns_res,
		       sum.release.post_disable_trailing,
		       sum.release.del_lookup_sent ? 1 : 0,
		       sum.release.socket_closed ? 1 : 0,
		       sum.release.stop_signal);
		return (int)rc;
	}
}
