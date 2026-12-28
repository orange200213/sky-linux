/*
 * m15_orient_test.c - Offline unit tests for M15-T3 orientation & rotation lock
 *
 * Explicitly distinguishes:
 *   - SIMULATED synthetic streams (labeled SIMULATED)
 *   - SYNTHETIC_SPLICE multi-segment CSVs (labeled SYNTHETIC_SPLICE_NOT_LIVE_CONTINUOUS)
 * Real T2 hardware CSV verification is run separately via `make realcheck` on out/tmp/m15-t2/review/.
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_orient_sm.h"
#include "m15_orient_ssc.h"

#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_tests_run = 0;

#define CHECK(cond)                                                                     \
	do {                                                                            \
		if (!(cond)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			exit(1);                                                        \
		}                                                                       \
	} while (0)

struct ev_log {
	size_t chg_n;
	struct m15_orient_change_event chg[64];
	size_t lck_n;
	struct m15_orient_lock_event lck[32];
};

static void log_chg(const struct m15_orient_change_event *ev, void *vc)
{
	struct ev_log *l = vc;
	if (l->chg_n < 64u)
		l->chg[l->chg_n++] = *ev;
}

static void log_lck(const struct m15_orient_lock_event *ev, void *vc)
{
	struct ev_log *l = vc;
	if (l->lck_n < 32u)
		l->lck[l->lck_n++] = *ev;
}

static void feed_const(struct m15_orient_sm *sm, uint64_t *ts, int ms_dur,
		       uint8_t status, float ax, float ay, float az)
{
	const uint64_t dt40 = 19200ULL * 40ULL; /* 25 Hz */
	int t;

	for (t = 0; t < ms_dur; t += 40) {
		*ts += dt40;
		m15_orient_feed(sm, *ts, (int64_t)(*ts) * 52LL, status, ax, ay, az);
	}
}

/* ---------- Test 1: All 4 directions x 3 cycles (SIMULATED) ---------- */

static void test_four_directions_3x_simulated(void)
{
	struct m15_orient_cfg cfg;
	struct m15_orient_sm sm;
	struct ev_log log;
	uint64_t ts = 10000000ULL;
	const float vecs[4][3] = {
		{  0.0f, +9.85f, -0.35f }, /* top (+Y) */
		{ -9.98f, +0.16f, -0.09f }, /* left (-X) */
		{ -0.35f, -9.72f, -1.05f }, /* bottom (-Y) */
		{ +9.54f, +0.06f, -0.66f }, /* right (+X) */
	};
	const enum m15_orient expect[4] = {
		M15_ORIENT_TOP, M15_ORIENT_LEFT, M15_ORIENT_BOTTOM, M15_ORIENT_RIGHT
	};
	int round, d;

	m15_orient_default_cfg(&cfg);
	memset(&log, 0, sizeof(log));
	m15_orient_init(&sm, &cfg, 19200000ULL, log_chg, log_lck, &log);

	for (round = 0; round < 3; round++) {
		for (d = 0; d < 4; d++) {
			/* Hold each direction for 1600 ms -> strictly 1 switch per direction */
			feed_const(&sm, &ts, 1600, 3u, vecs[d][0], vecs[d][1], vecs[d][2]);
		}
	}

	CHECK(log.chg_n == 12u);
	for (size_t i = 0; i < 12u; i++) {
		CHECK(log.chg[i].to == expect[i % 4u]);
		CHECK(log.chg[i].latency_ms >= 699.0 && log.chg[i].latency_ms <= 760.0);
	}
	CHECK(sm.current == M15_ORIENT_RIGHT);
	g_tests_run++;
}

/* ---------- Test 2: Diagonal jitter & hysteresis (SIMULATED) ---------- */

static void test_diagonal_jitter_simulated(void)
{
	struct m15_orient_cfg cfg;
	struct m15_orient_sm sm;
	struct ev_log log;
	uint64_t ts = 10000000ULL;
	int i;

	m15_orient_default_cfg(&cfg);
	memset(&log, 0, sizeof(log));
	m15_orient_init(&sm, &cfg, 19200000ULL, log_chg, log_lck, &log);

	/* Establish top */
	feed_const(&sm, &ts, 1200, 3u, 0.0f, 9.8f, 0.0f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);

	/* Oscillate near 45 deg diagonal between 35 deg and 55 deg for 4 seconds -> 0 switches! */
	for (i = 0; i < 100; i++) {
		double ang_deg = (i % 2 == 0) ? 35.0 : 55.0;
		double rad = ang_deg * 3.141592653589793 / 180.0;
		float ax = (float)(9.8 * sin(rad));
		float ay = (float)(9.8 * cos(rad));
		ts += 19200ULL * 40ULL;
		m15_orient_feed(&sm, ts, (int64_t)ts * 52LL, 3u, ax, ay, 0.0f);
	}
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);
	CHECK(sm.stats.reject_diagonal >= 50u);

	/* Brief excursion into right (320 ms < 700 ms) then diagonal -> stale candidate cleared */
	feed_const(&sm, &ts, 320, 3u, 9.8f, 0.0f, 0.0f);
	feed_const(&sm, &ts, 160, 3u, 6.93f, 6.93f, 0.0f); /* 45 deg */
	feed_const(&sm, &ts, 440, 3u, 9.8f, 0.0f, 0.0f);   /* 440 ms fresh < 700 ms */
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);

	/* Hold another 400 ms (total 840 ms continuous) -> switches once to right */
	feed_const(&sm, &ts, 400, 3u, 9.8f, 0.0f, 0.0f);
	CHECK(log.chg_n == 2u && sm.current == M15_ORIENT_RIGHT);
	g_tests_run++;
}

/* ---------- Test 3: Flat-phone start & flat edge-swap (SIMULATED) ---------- */

static void test_flat_phone_and_swap_simulated(void)
{
	struct m15_orient_cfg cfg;
	struct m15_orient_sm sm;
	struct ev_log log;
	uint64_t ts = 10000000ULL;

	m15_orient_default_cfg(&cfg);
	memset(&log, 0, sizeof(log));
	m15_orient_init(&sm, &cfg, 19200000ULL, log_chg, log_lck, &log);

	/* Start flat face-up and face-down (real Z asymmetry +9.52 / -10.37) -> stays unknown */
	feed_const(&sm, &ts, 2000, 3u, -0.24f, 0.13f, +9.52f);
	feed_const(&sm, &ts, 2000, 3u, -0.15f, 0.10f, -10.37f);
	CHECK(log.chg_n == 0u && sm.current == M15_ORIENT_UNKNOWN);

	/* Stand upright -> top */
	feed_const(&sm, &ts, 1200, 3u, 0.0f, +9.85f, 0.0f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);

	/* Lay flat (tilt ~80 deg) with slight -X bias -> must hold top */
	feed_const(&sm, &ts, 2000, 3u, -1.7f, 0.0f, +9.65f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);
	CHECK(sm.stats.reject_flat > 40u);

	/* Lift upright to left (-X) -> switches top -> left after ~700 ms */
	feed_const(&sm, &ts, 1200, 3u, -9.90f, 0.1f, 0.0f);
	CHECK(log.chg_n == 2u && sm.current == M15_ORIENT_LEFT);
	g_tests_run++;
}

/* ---------- Test 4: Rotation lock, change while locked, unlock re-accumulation (SIMULATED) ---------- */

static void test_lock_unlock_reaccumulation_simulated(void)
{
	struct m15_orient_cfg cfg;
	struct m15_orient_sm sm;
	struct ev_log log;
	uint64_t ts = 10000000ULL;

	m15_orient_default_cfg(&cfg);
	memset(&log, 0, sizeof(log));
	m15_orient_init(&sm, &cfg, 19200000ULL, log_chg, log_lck, &log);

	/* Confirm top */
	feed_const(&sm, &ts, 1200, 3u, 0.0f, +9.8f, 0.0f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);

	/* Lock and rotate to right for 3 seconds -> 0 changes! */
	m15_orient_set_locked(&sm, true, ts, (int64_t)ts * 52LL, "test-lock");
	CHECK(log.lck_n == 1u && log.lck[0].locked);
	feed_const(&sm, &ts, 3000, 3u, +9.8f, 0.0f, 0.0f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);
	CHECK(sm.stats.reject_locked >= 70u);

	/* Unlock: after 400 ms MUST STILL BE top (re-accumulating from 0!) */
	m15_orient_set_locked(&sm, false, ts, (int64_t)ts * 52LL, "test-unlock");
	CHECK(log.lck_n == 2u && !log.lck[1].locked);
	feed_const(&sm, &ts, 400, 3u, +9.8f, 0.0f, 0.0f);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);

	/* Another 500 ms (total 900 ms post-unlock) -> switches once to right */
	feed_const(&sm, &ts, 500, 3u, +9.8f, 0.0f, 0.0f);
	CHECK(log.chg_n == 2u && sm.current == M15_ORIENT_RIGHT);
	CHECK(log.chg[1].latency_ms >= 699.0 && log.chg[1].latency_ms <= 760.0);
	g_tests_run++;
}

/* ---------- Test 5: Gaps, dynamic accel, unreliable, NaN, backward/dup ts (SIMULATED) ---------- */

static void test_gaps_and_anomalies_simulated(void)
{
	struct m15_orient_cfg cfg;
	struct m15_orient_sm sm;
	struct ev_log log;
	uint64_t ts = 10000000ULL;
	const uint64_t dt40 = 19200ULL * 40ULL;

	m15_orient_default_cfg(&cfg);
	memset(&log, 0, sizeof(log));
	m15_orient_init(&sm, &cfg, 19200000ULL, log_chg, log_lck, &log);

	/* Establish top */
	feed_const(&sm, &ts, 1200, 3u, 0.0f, +9.8f, 0.0f);
	CHECK(log.chg_n == 1u);

	/* Start left for 400 ms, then inject 600 ms gap (>250 ms), then 400 ms left -> MUST NOT switch! */
	feed_const(&sm, &ts, 400, 3u, -9.8f, 0.0f, 0.0f);
	ts += 19200ULL * 600ULL; /* 600 ms gap */
	m15_orient_feed(&sm, ts, (int64_t)ts * 52LL, 3u, -9.8f, 0.0f, 0.0f);
	feed_const(&sm, &ts, 400, 3u, -9.8f, 0.0f, 0.0f);
	CHECK(log.chg_n == 1u && sm.stats.gap_resets == 1u);

	/* Inject dynamic accel spike (16 m/s^2 & 3 m/s^2), status=0 unreliable, NaN, duplicate & backward ts */
	ts += dt40; m15_orient_feed(&sm, ts, 0, 3u, -16.0f, 0.0f, 0.0f); /* dyn high */
	ts += dt40; m15_orient_feed(&sm, ts, 0, 3u, -3.0f, 0.0f, 0.0f);  /* dyn low */
	ts += dt40; m15_orient_feed(&sm, ts, 0, 0u, -9.8f, 0.0f, 0.0f);  /* unreliable */
	ts += dt40; m15_orient_feed(&sm, ts, 0, 3u, NAN, 0.0f, 0.0f);    /* nonfinite (does not advance last_ts) */
	ts += dt40; m15_orient_feed(&sm, ts, 0, 3u, 0.0f, +9.8f, 0.0f);  /* valid anchor for last_ts */
	m15_orient_feed(&sm, ts, 0, 3u, -9.8f, 0.0f, 0.0f);              /* duplicate ts */
	m15_orient_feed(&sm, ts - dt40, 0, 3u, -9.8f, 0.0f, 0.0f);       /* backward ts */

	CHECK(sm.stats.reject_dyn_accel == 2u);
	CHECK(sm.stats.reject_unreliable == 1u);
	CHECK(sm.stats.reject_nonfinite == 1u);
	CHECK(sm.stats.reject_ts_nonmono == 2u);
	CHECK(log.chg_n == 1u && sm.current == M15_ORIENT_TOP);
	g_tests_run++;
}

/* ---------- Test 6: Synthetic splice CSV + lock schedule + corrupted lines ---------- */

static void test_synthetic_splice_csv_and_corruption(void)
{
	char path[128], bad_path[128];
	FILE *fp;
	uint64_t ts = 20000000ULL;
	const uint64_t dt40 = 19200ULL * 40ULL;
	size_t idx = 0;
	struct m15_orient_cfg cfg;
	struct m15_lock_schedule sched;
	struct m15_replay_report rep;
	struct ev_log log;

	snprintf(path, sizeof(path), "/tmp/m15_t3_synth_splice_%d.csv", (int)getpid());
	snprintf(bad_path, sizeof(bad_path), "/tmp/m15_t3_corrupt_%d.csv", (int)getpid());

	fp = fopen(path, "w");
	CHECK(fp != NULL);
	fprintf(fp, "# source=SYNTHETIC_SPLICE\n");
	fprintf(fp, "# rate_hz=25.000 tick_hz=19200000 orient_applied=0\n");
	fprintf(fp, "sample_idx,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,ax,ay,az,norm\n");

	/* Segment 1 (0..1600ms): top; Segment 2 (1600..4000ms): left (locked at 1500ms, unlocked at 3000ms);
	 * Segment 3 (4000..5600ms): bottom; include 1 corrupted row cleanly skipped */
	for (int t = 0; t < 5600; t += 40) {
		float ax = 0.0f, ay = +9.85f, az = -0.3f;
		if (t >= 1600 && t < 4000) { ax = -9.95f; ay = 0.1f; az = 0.0f; }
		else if (t >= 4000) { ax = -0.2f; ay = -9.75f; az = -0.9f; }
		if (t == 5000)
			fprintf(fp, "CORRUPTED_GARBAGE_ROW\n");
		fprintf(fp, "%zu,%zu,0,1,%" PRIu64 ",%.3f,%" PRId64 ",%.3f,3,%.6f,%.6f,%.6f,9.850000\n",
			idx, idx + 1u, ts, (double)t, (int64_t)t * INT64_C(1000000), (double)t,
			(double)ax, (double)ay, (double)az);
		ts += dt40;
		idx++;
	}
	fclose(fp);

	m15_orient_default_cfg(&cfg);
	CHECK(m15_parse_lock_schedule("lock@1500,unlock@3000", &sched));
	memset(&log, 0, sizeof(log));
	CHECK(m15_orient_replay_csv(path, &cfg, 0, &sched, log_chg, log_lck, &log, &rep) == 0);
	CHECK(strcmp(rep.source_label, "SYNTHETIC_SPLICE") == 0);
	CHECK(rep.bad_csv_lines == 1u);
	/* Expected: unknown->top (~720ms), locked@1500, unlocked@3000, top->left (~3720ms), left->bottom (~4720ms) */
	CHECK(log.lck_n == 2u);
	CHECK(log.chg_n == 3u);
	CHECK(log.chg[0].to == M15_ORIENT_TOP);
	CHECK(log.chg[1].to == M15_ORIENT_LEFT && log.chg[1].dsp_rel_ms >= 3650.0);
	CHECK(log.chg[2].to == M15_ORIENT_BOTTOM);

	/* Completely corrupted CSV -> PARSE_ERROR (6) */
	fp = fopen(bad_path, "w");
	CHECK(fp != NULL);
	fprintf(fp, "not,a,valid,csv\nstill,bad\n");
	fclose(fp);
	CHECK(m15_orient_replay_csv(bad_path, &cfg, 0, NULL, NULL, NULL, NULL, &rep) == 6);

	(void)unlink(path);
	(void)unlink(bad_path);
	g_tests_run++;
}

/* ---------- Test 7: Full live mock with SIGUSR1/SIGUSR2/SIGINT & DISABLE_REQ release ---------- */

static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void p64(uint8_t *p, uint64_t v) { p32(p, (uint32_t)v); p32(p + 4, (uint32_t)(v >> 32)); }

struct mrx { int64_t at_ns; struct m15o_qrtr_sockaddr src; uint8_t *d; size_t n; int set_stop; int set_lock; };
struct mtr { int64_t now_ns; struct mrx rx[64]; size_t rxn, rxi; bool closed; volatile sig_atomic_t *sflag; volatile sig_atomic_t *lflag; };

static int m_send(void *vc, const struct m15o_qrtr_sockaddr *dst, const uint8_t *b, size_t n)
{ (void)vc; (void)dst; (void)b; (void)n; return 0; }
static ssize_t m_recv(void *vc, struct m15o_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
{
	struct mtr *m = vc;
	int64_t tns = (int64_t)tmo * 1000000LL;
	if (m->rxi < m->rxn && (m->rx[m->rxi].at_ns - m->now_ns) <= tns) {
		struct mrx *p = &m->rx[m->rxi++];
		if (p->at_ns > m->now_ns) m->now_ns = p->at_ns;
		CHECK(p->n <= cap);
		*src = p->src;
		memcpy(b, p->d, p->n);
		if (p->set_lock && m->lflag) *m->lflag = p->set_lock;
		if (p->set_stop && m->sflag) *m->sflag = p->set_stop;
		return (ssize_t)p->n;
	}
	m->now_ns += tns;
	return 0;
}
static int64_t m_now(void *vc) { return ((struct mtr *)vc)->now_ns; }
static void m_close(void *vc) { ((struct mtr *)vc)->closed = true; }

static void m_push(struct mtr *m, int64_t ms, uint32_t node, uint32_t port,
		   const uint8_t *d, size_t n, int stop_s, int lock_s)
{
	CHECK(m->rxn < 64u);
	struct mrx *p = &m->rx[m->rxn++];
	p->at_ns = ms * 1000000LL;
	p->src.sq_family = AF_QIPCRTR; p->src.sq_node = node; p->src.sq_port = port;
	p->d = malloc(n); CHECK(p->d != NULL); memcpy(p->d, d, n); p->n = n;
	p->set_stop = stop_s; p->set_lock = lock_s;
}

static void m_push_resp(struct mtr *m, int64_t ms, uint16_t txn, uint64_t cid)
{
	uint8_t b[32]; size_t o = 7;
	b[o++] = 2; p16(b+o, 4); o+=2; p16(b+o, 0); o+=2; p16(b+o, 0); o+=2;
	b[o++] = 0x10; p16(b+o, 8); o+=2; p64(b+o, cid); o+=8;
	b[o++] = 0x11; p16(b+o, 4); o+=2; p32(b+o, 0); o+=4;
	b[0] = 2; p16(b+1, txn); p16(b+3, 0x20); p16(b+5, (uint16_t)(o - 7));
	m_push(m, ms, 5u, 13u, b, o, 0, 0);
}

static void m_push_sample(struct mtr *m, int64_t ms, uint64_t cid, const struct m15o_suid *s,
			  uint64_t dsp_ts, float ax, float ay, float az, int stop_s, int lock_s)
{
	uint8_t inner[32], ev[64], pb[128], qmi[192];
	size_t io = 0, eo = 0, po = 0, qo = 7;
	uint32_t rx = 0, ry = 0, rz = 0;

	memcpy(&rx, &ax, 4); memcpy(&ry, &ay, 4); memcpy(&rz, &az, 4);
	/* sns_std_sensor_event { 1(packed): 3 floats, 2: status=3 } */
	inner[io++] = 0x0a; inner[io++] = 12;
	p32(inner + io, rx); io += 4; p32(inner + io, ry); io += 4; p32(inner + io, rz); io += 4;
	inner[io++] = 0x10; inner[io++] = 3;

	/* sns_client_event { 1: msg_id=1025, 2: ts, 3: payload } */
	ev[eo++] = 0x0d; p32(ev + eo, 1025u); eo += 4;
	ev[eo++] = 0x11; p64(ev + eo, dsp_ts); eo += 8;
	ev[eo++] = 0x1a; ev[eo++] = (uint8_t)io; memcpy(ev + eo, inner, io); eo += io;

	/* sns_client_event_msg { 1: suid(18 bytes), 2: ev } */
	pb[po++] = 0x0a; pb[po++] = 18;
	pb[po++] = 0x09; p64(pb + po, s->low); po += 8;
	pb[po++] = 0x11; p64(pb + po, s->high); po += 8;
	pb[po++] = 0x12; pb[po++] = (uint8_t)eo; memcpy(pb + po, ev, eo); po += eo;

	qmi[qo++] = 1; p16(qmi + qo, 8); qo += 2; p64(qmi + qo, cid); qo += 8;
	qmi[qo++] = 2; p16(qmi + qo, (uint16_t)(2u + po)); qo += 2; p16(qmi + qo, (uint16_t)po); qo += 2;
	memcpy(qmi + qo, pb, po); qo += po;
	qmi[0] = 4; p16(qmi + 1, 0); p16(qmi + 3, 0x21); p16(qmi + 5, (uint16_t)(qo - 7));
	m_push(m, ms, 5u, 13u, qmi, qo, stop_s, lock_s);
}

static void test_live_mock_signals_and_release(void)
{
	struct mtr m;
	struct m15o_transport tr;
	struct m15o_target tgt;
	struct m15_orient_cfg ocfg;
	volatile sig_atomic_t sflag = 0, lflag = 0;
	struct m15o_live_opts opts = {
		.duration_ms = 20000, .max_samples = 200u,
		.lookup_timeout_ms = 500, .first_timeout_ms = 500,
		.idle_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		.stop_flag = &sflag, .lock_sig_flag = &lflag,
	};
	struct m15o_live_summary sum;
	struct ev_log log;
	uint8_t ctrl[M15O_QRTR_CTRL_PKT_SIZE];
	uint64_t ts = 50000000ULL;
	int i;

	memset(&m, 0, sizeof(m));
	memset(&tr, 0, sizeof(tr));
	m.sflag = &sflag; m.lflag = &lflag;
	tr.ctx = &m; tr.local_node = 1; tr.local_port = 100;
	tr.tick_hz = 19200000ULL; tr.tick_hz_source = "SIMULATED_19200000";
	tr.send_pkt = m_send; tr.recv_pkt = m_recv; tr.now_ns = m_now; tr.close_fn = m_close;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = 0x424d9ff8d50e42b6ULL; tgt.suid.low = 0xe8118510b84e37ceULL;
	snprintf(tgt.name, sizeof(tgt.name), "bma4xy");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "BOSCH");

	m15o_build_qrtr_ctrl(ctrl, M15O_QRTR_CMD_NEW_SERVER, M15O_SNS_CLIENT_SVC_ID, 1u, 5u, 13u);
	m_push(&m, 5, 1u, M15O_QRTR_PORT_CTRL, ctrl, sizeof(ctrl), 0, 0);
	m_push_resp(&m, 10, 1u, 0x99ULL);

	/* 20 samples of top (800 ms) -> confirms top; sample #19 raises SIGUSR1 (lock) */
	for (i = 0; i < 20; i++) {
		ts += 19200ULL * 40ULL;
		m_push_sample(&m, 40 + i * 40, 0x99ULL, &tgt.suid, ts, 0.0f, +9.85f, 0.0f,
			      0, (i == 19) ? 1 : 0);
	}
	/* 25 samples of left while locked (1000 ms) -> MUST NOT switch; last raises SIGINT */
	for (i = 0; i < 25; i++) {
		ts += 19200ULL * 40ULL;
		m_push_sample(&m, 840 + i * 40, 0x99ULL, &tgt.suid, ts, -9.95f, 0.0f, 0.0f,
			      (i == 24) ? SIGINT : 0, 0);
	}
	/* DISABLE_REQ (txn=2) ACK */
	m_push_resp(&m, 1860, 2u, 0x99ULL);

	m15_orient_default_cfg(&ocfg);
	memset(&log, 0, sizeof(log));
	CHECK(m15o_run_live_orientation(&tr, &tgt, &ocfg, &opts, log_chg, log_lck, &log, &sum) == M15O_RC_INTERRUPTED);
	m15o_close_transport(&tr);

	CHECK(log.chg_n == 1u && log.chg[0].to == M15_ORIENT_TOP);
	CHECK(log.lck_n == 1u && log.lck[0].locked);
	CHECK(sum.final_orient == M15_ORIENT_TOP && sum.final_locked);
	CHECK(sum.orient_stats.reject_locked >= 20u);
	CHECK(sum.release.stop_signal == SIGINT);
	CHECK(sum.release.disable_attempted && sum.release.disable_got_resp);
	CHECK(sum.release.del_lookup_sent && m.closed);

	for (size_t k = 0; k < m.rxn; k++)
		free(m.rx[k].d);
	g_tests_run++;
}

int main(void)
{
	test_four_directions_3x_simulated();
	test_diagonal_jitter_simulated();
	test_flat_phone_and_swap_simulated();
	test_lock_unlock_reaccumulation_simulated();
	test_gaps_and_anomalies_simulated();
	test_synthetic_splice_csv_and_corruption();
	test_live_mock_signals_and_release();

	printf("ALL %d M15-SSC-ORIENTATION UNIT TEST GROUPS PASSED (SIMULATED/SYNTHETIC)\n", g_tests_run);
	return 0;
}
