/*
 * m15_als_test.c - Offline deterministic unit tests for M15-T4-A-R1 BU27030 ALS tool
 *
 * ALL sensor inputs in this file are explicitly synthetic (SIMULATED) data covering:
 *   1. ON_CHANGE (514) & DISABLE_REQ (10) wire encoding
 *   2. Dynamic discovery & attribute gate (PHYSICAL_SENSOR absent PASS; wrong stream_type FAIL)
 *   3. Initial event followed by steady-state silence & ACK-only timeout
 *   4. Batched events, truncation, ERROR_EVENT (130), DEL_SERVER, SIGINT with full release
 *   5. 3-round dark/bright cover/uncover analysis (PASS + no-recovery FAIL)
 *   6. 6-float & 8-float non-zero tail preservation, %.9g lossless round-trip, real 0 vs NA
 *   7. Tail NaN / Inf rejection (live stream + CSV v2 replay/analyze)
 *   8. Legacy CSV v1 compatibility with data_count=6 (no zero-padding, unrecorded_tail flagged)
 *   9. Strict status==3 gating (all-status0 FAIL, mixed-status PASS, unreliable-only drop/rec FAIL,
 *      missing pre-cover baseline without borrowing future samples FAIL, zero-denominator ratio N/A)
 *  10. Integrity & honesty: backward DSP/host timestamps, bad/out-of-range CSV rows,
 *      out-of-order markers, and UNVERIFIED metadata when headers are absent
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_als_core.h"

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

static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void p64(uint8_t *p, uint64_t v) { p32(p, (uint32_t)v); p32(p + 4, (uint32_t)(v >> 32)); }

struct tpb { uint8_t *b; size_t c, l; };
static void t_init(struct tpb *w, uint8_t *b, size_t c) { w->b = b; w->c = c; w->l = 0; }
static void t_bytes(struct tpb *w, const void *s, size_t n) { CHECK(n <= w->c - w->l); memcpy(w->b + w->l, s, n); w->l += n; }
static void t_vi(struct tpb *w, uint64_t v) { uint8_t t[10]; size_t n = 0; do { uint8_t x = (uint8_t)(v & 0x7fu); v >>= 7; if (v) x |= 0x80u; t[n++] = x; } while (v); t_bytes(w, t, n); }
static void t_tag(struct tpb *w, uint32_t f, uint32_t wt) { t_vi(w, ((uint64_t)f << 3) | wt); }
static void t_len(struct tpb *w, uint32_t f, const void *d, size_t n) { t_tag(w, f, 2u); t_vi(w, n); t_bytes(w, d, n); }
static void t_f32(struct tpb *w, uint32_t f, uint32_t v) { uint8_t b[4]; t_tag(w, f, 5u); p32(b, v); t_bytes(w, b, 4); }
static void t_flt(struct tpb *w, uint32_t f, float v) { uint32_t r = 0; memcpy(&r, &v, 4); t_f32(w, f, r); }
static void t_f64(struct tpb *w, uint32_t f, uint64_t v) { uint8_t b[8]; t_tag(w, f, 1u); p64(b, v); t_bytes(w, b, 8); }

struct mrx { int64_t at_ns; struct m15a_qrtr_sockaddr src; uint8_t *d; size_t n; int sig; };
struct mtr { int64_t now_ns; struct mrx rx[64]; size_t rxn, rxi; bool closed; volatile sig_atomic_t *sflag; };

static int m_send(void *vc, const struct m15a_qrtr_sockaddr *d, const uint8_t *b, size_t n) { (void)vc; (void)d; (void)b; (void)n; return 0; }
static ssize_t m_recv(void *vc, struct m15a_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
{
	struct mtr *m = vc;
	int64_t tns = (int64_t)tmo * INT64_C(1000000);
	if (m->rxi < m->rxn && (m->rx[m->rxi].at_ns - m->now_ns) <= tns) {
		struct mrx *p = &m->rx[m->rxi++];
		if (p->at_ns > m->now_ns) m->now_ns = p->at_ns;
		CHECK(p->n <= cap);
		*src = p->src; memcpy(b, p->d, p->n);
		if (p->sig && m->sflag) *m->sflag = p->sig;
		return (ssize_t)p->n;
	}
	m->now_ns += tns;
	return 0;
}
static int64_t m_now(void *vc) { return ((struct mtr *)vc)->now_ns; }
static void m_close(void *vc) { ((struct mtr *)vc)->closed = true; }
static void m_free(struct mtr *m) { for (size_t i = 0; i < m->rxn; i++) free(m->rx[i].d); }
static void m_bind(struct mtr *m, struct m15a_transport *tr)
{
	memset(m, 0, sizeof(*m)); memset(tr, 0, sizeof(*tr));
	tr->ctx = m; tr->local_node = 1; tr->local_port = 100;
	tr->tick_hz = UINT64_C(19200000); tr->tick_hz_source = "SIMULATED_19200000";
	tr->send_pkt = m_send; tr->recv_pkt = m_recv; tr->now_ns = m_now; tr->close_fn = m_close;
}
static void m_push(struct mtr *m, int64_t ms, uint32_t node, uint32_t port, const uint8_t *d, size_t n, int sig)
{
	CHECK(m->rxn < 64u);
	struct mrx *p = &m->rx[m->rxn++];
	p->at_ns = ms * INT64_C(1000000); p->src.sq_family = AF_QIPCRTR; p->src.sq_node = node; p->src.sq_port = port;
	p->d = malloc(n); CHECK(p->d != NULL); memcpy(p->d, d, n); p->n = n; p->sig = sig;
}
static void m_srv(struct mtr *m, int64_t ms, uint32_t cmd)
{
	uint8_t c[M15A_QRTR_CTRL_PKT_SIZE];
	m15a_build_qrtr_ctrl(c, cmd, M15A_SNS_CLIENT_SVC_ID, 1u, 5u, 13u);
	m_push(m, ms, 1u, M15A_QRTR_PORT_CTRL, c, sizeof(c), 0);
}
static void m_resp(struct mtr *m, int64_t ms, uint16_t txn, uint64_t cid)
{
	uint8_t b[32]; size_t o = 7;
	b[o++] = 2; p16(b+o, 4); o+=2; p16(b+o, 0); o+=2; p16(b+o, 0); o+=2;
	b[o++] = 0x10; p16(b+o, 8); o+=2; p64(b+o, cid); o+=8;
	b[o++] = 0x11; p16(b+o, 4); o+=2; p32(b+o, 0); o+=4;
	b[0] = 2; p16(b+1, txn); p16(b+3, 0x20); p16(b+5, (uint16_t)(o - 7));
	m_push(m, ms, 5u, 13u, b, o, 0);
}
static void m_ind(struct mtr *m, int64_t ms, uint16_t mid, uint64_t cid, const uint8_t *pb, size_t n, int sig)
{
	uint8_t *b = malloc(7 + 11 + 5 + n); size_t o = 7; CHECK(b != NULL);
	b[o++] = 1; p16(b+o, 8); o+=2; p64(b+o, cid); o+=8;
	b[o++] = 2; p16(b+o, (uint16_t)(2+n)); o+=2; p16(b+o, (uint16_t)n); o+=2;
	memcpy(b+o, pb, n); o += n;
	b[0] = 4; p16(b+1, 0); p16(b+3, mid); p16(b+5, (uint16_t)(o - 7));
	m_push(m, ms, 5u, 13u, b, o, sig);
	free(b);
}
static void begin_ev(struct tpb *o, const struct m15a_suid *s)
{
	uint8_t sb[32]; struct tpb sw;
	t_init(&sw, sb, sizeof(sb)); t_f64(&sw, 1, s->low); t_f64(&sw, 2, s->high);
	t_len(o, 1, sb, sw.l);
}
static void add_ev(struct tpb *o, uint32_t mid, uint64_t ts, const uint8_t *pl, size_t n)
{
	uint8_t *eb = malloc(n + 64); struct tpb w; CHECK(eb != NULL);
	t_init(&w, eb, n + 64); t_f32(&w, 1, mid); t_f64(&w, 2, ts); t_len(&w, 3, pl, n);
	t_len(o, 2, eb, w.l); free(eb);
}
static size_t mk_als_pl(const float *vals, size_t n, uint8_t st, bool packed, uint8_t *out, size_t cap)
{
	struct tpb w; t_init(&w, out, cap);
	if (packed && n > 0) {
		uint8_t raw[64]; CHECK(n * 4u <= sizeof(raw));
		for (size_t i = 0; i < n; i++) { uint32_t r = 0; memcpy(&r, &vals[i], 4); p32(raw + i*4, r); }
		t_len(&w, 1, raw, n * 4u);
	} else {
		for (size_t i = 0; i < n; i++) t_flt(&w, 1, vals[i]);
	}
	t_tag(&w, 2, 0); t_vi(&w, st);
	return w.l;
}
static void add_attr_str(struct tpb *ev, int32_t id, const char *s)
{
	uint8_t db[96], vb[128], ab[160]; struct tpb w;
	t_init(&w, db, sizeof(db)); t_len(&w, 2, s, strlen(s) + 1u); size_t dl = w.l;
	t_init(&w, vb, sizeof(vb)); t_len(&w, 1, db, dl); size_t vl = w.l;
	t_init(&w, ab, sizeof(ab)); t_tag(&w, 1, 0); t_vi(&w, (uint32_t)id); t_len(&w, 2, vb, vl);
	t_len(ev, 1, ab, w.l);
}
static void add_attr_bool(struct tpb *ev, int32_t id, bool b)
{
	uint8_t db[16], vb[32], ab[48]; struct tpb w;
	t_init(&w, db, sizeof(db)); t_tag(&w, 5, 0); t_vi(&w, b ? 1u : 0u); size_t dl = w.l;
	t_init(&w, vb, sizeof(vb)); t_len(&w, 1, db, dl); size_t vl = w.l;
	t_init(&w, ab, sizeof(ab)); t_tag(&w, 1, 0); t_vi(&w, (uint32_t)id); t_len(&w, 2, vb, vl);
	t_len(ev, 1, ab, w.l);
}
static void add_attr_sint(struct tpb *ev, int32_t id, int64_t v)
{
	uint8_t db[16], vb[32], ab[48]; struct tpb w; uint64_t r = 0; memcpy(&r, &v, 8);
	t_init(&w, db, sizeof(db)); t_f64(&w, 4, r); size_t dl = w.l;
	t_init(&w, vb, sizeof(vb)); t_len(&w, 1, db, dl); size_t vl = w.l;
	t_init(&w, ab, sizeof(ab)); t_tag(&w, 1, 0); t_vi(&w, (uint32_t)id); t_len(&w, 2, vb, vl);
	t_len(ev, 1, ab, w.l);
}

static void write_raw_file(const char *path, const char *content)
{
	FILE *fp = fopen(path, "w");
	CHECK(fp != NULL);
	CHECK(fputs(content, fp) >= 0);
	CHECK(fclose(fp) == 0);
}

static void init_sim_summary(struct m15a_summary *sum)
{
	memset(sum, 0, sizeof(*sum));
	snprintf(sum->source_label, sizeof(sum->source_label), "SIMULATED");
	snprintf(sum->unit_basis, sizeof(sum->unit_basis), "HAL_DIRECT_LUX_NO_REF_METER");
	snprintf(sum->target.name, sizeof(sum->target.name), "rohm_bu27030");
	snprintf(sum->target.vendor, sizeof(sum->target.vendor), "Rohm");
	sum->tick_hz = UINT64_C(19200000);
	sum->tick_hz_source = "SIMULATED_19200000";
	sum->ack_ok = true;
}

static void fill_sample(struct m15a_sample *s, uint32_t seq, int64_t ms, uint8_t st,
			uint8_t dcnt, const float *vals)
{
	memset(s, 0, sizeof(*s));
	s->seq = seq; s->batch_seq = seq; s->batch_idx = 0; s->batch_len = 1;
	s->dsp_ts_ticks = UINT64_C(10000000) + (uint64_t)ms * UINT64_C(19200);
	s->host_mono_ns = INT64_C(1000000000) + ms * INT64_C(1000000);
	s->status = st;
	s->data_count = dcnt;
	s->present_mask = (uint8_t)((1u << dcnt) - 1u);
	for (size_t k = 0; k < dcnt; k++) s->data[k] = vals[k];
}

static void fill_3cycles_markers(struct m15a_marker mk[6])
{
	const int64_t m_ms[6] = { 2000, 5000, 8000, 11000, 14000, 17000 };
	const char *m_lbl[6]  = { "cover1", "uncover1", "cover2", "uncover2", "cover3", "uncover3" };
	for (int i = 0; i < 6; i++) {
		memset(&mk[i], 0, sizeof(mk[i]));
		mk[i].seq = (uint32_t)(i + 1);
		mk[i].host_mono_ns = INT64_C(1000000000) + m_ms[i] * INT64_C(1000000);
		mk[i].host_rel_ms = (double)m_ms[i];
		snprintf(mk[i].label, sizeof(mk[i].label), "%s", m_lbl[i]);
	}
}

/* ---------- Group 1: Wire encoding ---------- */
static void test_wire_encoding(void)
{
	struct m15a_suid s = { .high = UINT64_C(0xe4ccdbe22a2aa3a2), .low = UINT64_C(0xe9113fb7147aee96) };
	uint8_t pb[256]; size_t len = 0;
	const uint8_t needle_514[] = { 0x15, 0x02, 0x02, 0x00, 0x00 };
	const uint8_t needle_10[]  = { 0x15, 0x0a, 0x00, 0x00, 0x00 };
	bool f514 = false, f10 = false;

	CHECK(m15a_encode_on_change_req_pb(&s, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_514, 5u) == 0) f514 = true;
	CHECK(f514);

	CHECK(m15a_encode_disable_req_pb(&s, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_10, 5u) == 0) f10 = true;
	CHECK(f10);
	g_tests_run++;
}

/* ---------- Group 2: Discovery & BU27030 attribute gate ---------- */
static void test_discovery_and_gate(void)
{
	struct m15a_suid als = { .high = UINT64_C(0xe4ccdbe22a2aa3a2), .low = UINT64_C(0xe9113fb7147aee96) };
	struct m15a_suid lk = { M15A_SUID_LOOKUP_LOW, M15A_SUID_LOOKUP_HIGH };
	struct mtr m1, m2; struct m15a_transport tr1, tr2;
	struct m15a_endpoint ep; struct m15a_target tgt;
	uint8_t pl[512], out[768]; struct tpb w, ow;

	m_bind(&m1, &tr1); m_srv(&m1, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "ambient_light", 13);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, als.low); t_f64(&sw, 2, als.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15A_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15A_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "rohm_bu27030"); add_attr_str(&w, 1, "Rohm");
	add_attr_str(&w, 2, "ambient_light"); add_attr_str(&w, 5, "sns_ambient_light.proto");
	add_attr_bool(&w, 3, true); add_attr_sint(&w, 16, 1); /* ON_CHANGE, NO attr 21 */
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &als); add_ev(&ow, M15A_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15a_discover_and_verify_als(&tr1, &tr2, 1000, &ep, &tgt) == M15A_RC_OK);
	CHECK(strcmp(tgt.name, "rohm_bu27030") == 0 && !tgt.has_physical_sensor);
	m_free(&m1); m_free(&m2);

	/* Wrong STREAM_TYPE=0 -> TARGET_MISMATCH */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "ambient_light", 13);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, als.low); t_f64(&sw, 2, als.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15A_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15A_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "rohm_bu27030"); add_attr_str(&w, 1, "Rohm");
	add_attr_str(&w, 2, "ambient_light"); add_attr_str(&w, 5, "sns_ambient_light.proto");
	add_attr_bool(&w, 3, true); add_attr_sint(&w, 16, 0);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &als); add_ev(&ow, M15A_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15A_SNS_CLIENT_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15a_discover_and_verify_als(&tr1, &tr2, 1000, &ep, &tgt) == M15A_RC_TARGET_MISMATCH);
	m_free(&m1); m_free(&m2);
	g_tests_run++;
}

/* ---------- Group 3: Initial event + steady silence & ACK-only timeout ---------- */
static void test_steady_silence_and_ack_only(void)
{
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample samples[32]; struct m15a_marker markers[16];
	size_t sc = 0, mc = 0; struct m15a_summary sum;
	uint8_t pl[64], out[256]; struct tpb ow;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xe4ccdbe22a2aa3a2); tgt.suid.low = UINT64_C(0xe9113fb7147aee96);
	snprintf(tgt.name, sizeof(tgt.name), "rohm_bu27030");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "Rohm");

	{
		struct m15a_live_opts opts = {
			.duration_ms = 5000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 1000, .disable_timeout_ms = 300, .drain_ms = 50,
		};
		float v[6] = { 185.5f, 412.0f, 95.0f, 0.0f, 0.0f, 0.0f };
		size_t l = mk_als_pl(v, 6, 3, true, pl, sizeof(pl));

		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x50);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, l);
		m_ind(&m, 60, M15A_SNS_CLIENT_REPORT_IND_V01, 0x50, out, ow.l, 0);
		m_resp(&m, 5020, 2, 0x50);

		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_OK);
		CHECK(sc == 1u && sum.ack_ok && sum.ack_state == M15A_META_LIVE_OBSERVED_YES);
		CHECK(sum.data_received && sum.high_acc_received && samples[0].data_count == 6u);
		CHECK(samples[0].present_mask == 0x3fu);
		CHECK(sum.steady_silence_max_ms >= 4900.0);
		CHECK(sum.release.disable_attempted && sum.release.disable_got_resp && sum.release.del_lookup_sent);
		m_free(&m);
	}

	{
		struct m15a_live_opts opts = {
			.duration_ms = 5000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 400, .disable_timeout_ms = 300, .drain_ms = 50,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x51);
		m_resp(&m, 430, 2, 0x51);
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_TIMEOUT);
		CHECK(sum.ack_ok && sum.ack_state == M15A_META_LIVE_OBSERVED_YES);
		CHECK(!sum.data_received && !sum.high_acc_received && sc == 0u && sum.release.disable_got_resp);
		m_free(&m);
	}
	g_tests_run++;
}

/* ---------- Group 4: Batched anomalies, truncation, ERROR_EVENT, DEL_SERVER, SIGINT ---------- */
static void test_anomalies_errors_and_abort(void)
{
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample samples[32]; struct m15a_marker markers[16];
	size_t sc = 0, mc = 0; struct m15a_summary sum;
	uint8_t pl[64], out[1024]; struct tpb ow;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xe4ccdbe22a2aa3a2); tgt.suid.low = UINT64_C(0xe9113fb7147aee96);

	{
		volatile sig_atomic_t sflag = 0;
		struct m15a_live_opts opts = {
			.duration_ms = 5000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
			.stop_flag = &sflag,
		};
		float v1[3] = { 200.0f, 500.0f, 100.0f };
		float v2[3] = { 50.0f, 120.0f, 25.0f };
		float vnan[3] = { NAN, 0.0f, 0.0f };

		m_bind(&m, &tr); m.sflag = &sflag;
		m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x60);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(2000000), pl, mk_als_pl(v1, 3, 3, true, pl, 64));
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(2000000), pl, mk_als_pl(v2, 3, 1, false, pl, 64));
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1900000), pl, mk_als_pl(v2, 3, 3, true, pl, 64));
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(2100000), pl, mk_als_pl(NULL, 0, 3, false, pl, 64));
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(2200000), pl, mk_als_pl(vnan, 3, 3, true, pl, 64));
		m_ind(&m, 50, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x60, out, ow.l, SIGINT);
		m_resp(&m, 70, 2, 0x60);

		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_INTERRUPTED);
		CHECK(sc == 3u && sum.high_accuracy_events == 2u && sum.status_counts[1] == 1u);
		CHECK(sum.bad_len_events == 1u && sum.nonfinite_events == 1u);
		CHECK(sum.ts_duplicate_count == 1u && sum.ts_backward_count == 1u);
		CHECK(sum.release.stop_signal == SIGINT && sum.release.disable_got_resp && sum.release.del_lookup_sent);
		m_free(&m);
	}

	{
		struct m15a_live_opts opts = {
			.duration_ms = 2000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		const uint8_t trunc[4] = { 0x04, 0x00, 0x00, 0x21 };
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER);
		m_push(&m, 10, 5u, 13u, trunc, sizeof(trunc), 0);
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_PARSE_ERROR);
		CHECK(sum.release.del_lookup_sent);
		m_free(&m);
	}

	{
		struct m15a_live_opts opts = {
			.duration_ms = 2000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		const uint8_t epl[2] = { 0x08, 0x06 };
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x61);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15A_SNS_STD_MSGID_ERROR_EVENT, UINT64_C(3000000), epl, 2);
		m_ind(&m, 25, M15A_SNS_CLIENT_REPORT_IND_V01, 0x61, out, ow.l, 0);
		m_resp(&m, 40, 2, 0x61);
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_REMOTE_REJECT);
		CHECK(sum.got_error_event && sum.error_code == 6u && sum.release.disable_got_resp);
		m_free(&m);
	}

	{
		struct m15a_live_opts opts = {
			.duration_ms = 2000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x62);
		m_srv(&m, 25, M15A_QRTR_CMD_DEL_SERVER);
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_NO_SERVICE);
		CHECK(sum.del_server_seen && sum.release.del_lookup_sent);
		m_free(&m);
	}
	g_tests_run++;
}

/* ---------- Group 5: 3-round dark/bright cycle CSV v2 analysis (SIMULATED) ---------- */
static void test_three_cycles_simulated(void)
{
	char path[128], fail_path[128];
	struct m15a_summary sum, rsum;
	struct m15a_sample s[7];
	struct m15a_marker mk[6];
	struct m15a_cycles_report rep;
	const int64_t s_ms[7] = { 100, 2180, 5150, 8200, 11140, 14190, 17160 };
	const float s_lx[7]   = { 240.0f, 8.0f, 235.0f, 6.0f, 238.0f, 9.0f, 232.0f };

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_cycles_%d.csv", (int)getpid());
	snprintf(fail_path, sizeof(fail_path), "/tmp/m15_t4a_sim_fail_%d.csv", (int)getpid());

	init_sim_summary(&sum);
	for (int i = 0; i < 7; i++) {
		float v[6] = { s_lx[i], s_lx[i] * 2.0f, s_lx[i] * 0.5f, 0.0f, 1.25f, 0.0007f };
		fill_sample(&s[i], (uint32_t)(i + 1), s_ms[i], 3, 6, v);
	}
	fill_3cycles_markers(mk);

	CHECK(m15a_write_csv(path, &sum, s, 7u, mk, 6u) == 0);
	CHECK(m15a_replay_csv(path, 0, &rsum) == M15A_RC_OK);
	CHECK(rsum.csv_version == 2 && rsum.valid_events == 7u && rsum.marker_count == 6u);
	CHECK(rsum.ack_state == M15A_META_CSV_HEADER_YES && rsum.unit_state == M15A_META_CSV_HEADER_YES);
	CHECK(rsum.min_data_count == 6u && rsum.max_data_count == 6u && rsum.unrecorded_tail_events == 0u);

	CHECK(m15a_analyze_cycles_csv(path, 3u, 0.30, 0.60, &rep) == M15A_RC_OK);
	CHECK(rep.pass && rep.cycle_count == 3u && rep.passed_cycles == 3u && rep.order_ok);
	CHECK(rep.cycles[0].cover_responded && rep.cycles[0].uncover_responded);
	CHECK(rep.cycles[0].cover_latency_ms >= 170.0 && rep.cycles[0].cover_latency_ms <= 190.0);

	/* Cycle 3 fails to recover -> ANALYSIS_FAIL */
	s[6].data[0] = 10.0f;
	CHECK(m15a_write_csv(fail_path, &sum, s, 7u, mk, 6u) == 0);
	CHECK(m15a_analyze_cycles_csv(fail_path, 3u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && rep.passed_cycles == 2u && !rep.cycles[2].pass);

	(void)unlink(path);
	(void)unlink(fail_path);
	g_tests_run++;
}

/* ---------- Group 6: 6-float & 8-float non-zero tail + %.9g lossless round-trip + 0 vs NA ---------- */
static void test_full_6_and_8_float_roundtrip(void)
{
	char path[128];
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample live_s[8], read_s[8];
	struct m15a_marker live_m[4], read_m[4];
	size_t sc = 0, mc = 0, rsc = 0, rmc = 0;
	int csv_v = 0;
	size_t unrec = 0, badl = 0, nonf = 0;
	struct m15a_summary sum;
	uint8_t pl[96], out[512]; struct tpb ow;
	const float v6[6] = { 37.0f, 40.0f, 15.0f, 0.0f, 0.0007f, 12345.678f };
	const float v8[8] = { 0.0007f, 0.0f, 1.5f, -2.25f, 3.1415927f, 0.0f, 65535.0f, 0.00012345679f };
	struct m15a_live_opts opts = {
		.duration_ms = 1000, .max_events = 8, .lookup_timeout_ms = 500,
		.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 20,
	};

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_68f_%d.csv", (int)getpid());
	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xe4ccdbe22a2aa3a2); tgt.suid.low = UINT64_C(0xe9113fb7147aee96);
	snprintf(tgt.name, sizeof(tgt.name), "rohm_bu27030");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "Rohm");

	m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x70);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
	add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_als_pl(v6, 6, 3, true, pl, sizeof(pl)));
	add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1200000), pl, mk_als_pl(v8, 8, 3, false, pl, sizeof(pl)));
	m_ind(&m, 50, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x70, out, ow.l, 0);
	m_resp(&m, 1020, 2, 0x70);

	CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, live_s, &sc, live_m, &mc, &sum) == M15A_RC_OK);
	CHECK(sc == 2u && sum.min_data_count == 6u && sum.max_data_count == 8u);
	CHECK(live_s[0].present_mask == 0x3fu && live_s[1].present_mask == 0xffu);
	m_free(&m);

	snprintf(sum.source_label, sizeof(sum.source_label), "SIMULATED");
	CHECK(m15a_write_csv(path, &sum, live_s, sc, live_m, mc) == 0);

	/* Verify raw CSV v2 text distinguishes real 0 from absent NA for 6-float row */
	{
		FILE *fp = fopen(path, "r");
		char buf[1024], exp[128];
		bool saw_6f_na = false;
		snprintf(exp, sizeof(exp), ",37,40,15,0,%.9g,%.9g,NA,NA,-", (double)v6[4], (double)v6[5]);
		CHECK(fp != NULL);
		while (fgets(buf, sizeof(buf), fp)) {
			if (strncmp(buf, "SAMPLE,1,", 9) == 0 && strstr(buf, exp) != NULL)
				saw_6f_na = true;
		}
		fclose(fp);
		CHECK(saw_6f_na);
	}

	/* Verify lossless IEEE-754 float round-trip across ALL indices */
	CHECK(m15a_read_csv_samples(path, read_s, 8u, &rsc, read_m, 4u, &rmc, &csv_v, &unrec, &badl, &nonf) == 0);
	CHECK(csv_v == 2 && rsc == 2u && unrec == 0u && badl == 0u && nonf == 0u);
	CHECK(read_s[0].data_count == 6u && read_s[0].present_mask == 0x3fu);
	for (size_t k = 0; k < 6u; k++) CHECK(read_s[0].data[k] == v6[k]);
	CHECK(read_s[1].data_count == 8u && read_s[1].present_mask == 0xffu);
	for (size_t k = 0; k < 8u; k++) CHECK(read_s[1].data[k] == v8[k]);

	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 7: Tail NaN / Inf rejection (live + CSV v2) ---------- */
static void test_tail_nonfinite_rejection(void)
{
	char path[128];
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample samples[8]; struct m15a_marker markers[4];
	size_t sc = 0, mc = 0;
	struct m15a_summary sum;
	struct m15a_cycles_report rep;
	uint8_t pl[96], out[512]; struct tpb ow;
	const float tail_nan[6] = { 37.0f, 40.0f, 15.0f, 0.0f, 0.0f, NAN };
	const float tail_inf[8] = { 37.0f, 40.0f, 15.0f, 0.0f, 0.0f, 0.0f, 1.0f, INFINITY };
	struct m15a_live_opts opts = {
		.duration_ms = 1000, .max_events = 8, .lookup_timeout_ms = 500,
		.first_timeout_ms = 400, .disable_timeout_ms = 200, .drain_ms = 20,
	};

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xe4ccdbe22a2aa3a2); tgt.suid.low = UINT64_C(0xe9113fb7147aee96);

	/* Live stream: data[0..2] finite, but data[5]=NaN and data[7]=+Inf -> both rejected */
	m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x71);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
	add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_als_pl(tail_nan, 6, 3, true, pl, sizeof(pl)));
	add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1100000), pl, mk_als_pl(tail_inf, 8, 3, false, pl, sizeof(pl)));
	m_ind(&m, 30, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x71, out, ow.l, 0);
	m_resp(&m, 430, 2, 0x71);

	CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_TIMEOUT);
	CHECK(sc == 0u && sum.nonfinite_events == 2u && !sum.data_received);
	m_free(&m);

	/* CSV v2 replay & analyze: tail nan/inf in data5 -> M15A_RC_PARSE_ERROR */
	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_tailnf_%d.csv", (int)getpid());
	write_raw_file(path,
		"# m15-ssc-als csv v2\n"
		"# source=SIMULATED\n"
		"# unit_basis=HAL_DIRECT_LUX_NO_REF_METER tick_hz=19200000 tick_hz_source=SIM ack_ok=1\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,10000000,0.000,1000000000,0.000,3,6,37,40,15,0,0,nan,NA,NA,-\n"
		"SAMPLE,2,2,0,1,10019200,1.000,1001000000,1.000,3,6,37,40,15,0,0,inf,NA,NA,-\n");
	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_PARSE_ERROR);
	CHECK(sum.nonfinite_events == 2u);
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_PARSE_ERROR);
	CHECK(rep.nonfinite_events == 2u);

	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 8: Legacy CSV v1 compatibility with data_count=6 (no zero-padding) ---------- */
static void test_legacy_v1_compat_no_zero_pad(void)
{
	char path[128];
	struct m15a_sample rs[8]; struct m15a_marker rm[8];
	size_t rsc = 0, rmc = 0, unrec = 0, badl = 0, nonf = 0;
	int csv_v = 0;
	struct m15a_summary sum;
	struct m15a_cycles_report rep;

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_v1_%d.csv", (int)getpid());
	write_raw_file(path,
		"# m15-ssc-als csv v1\n"
		"# source=SIMULATED\n"
		"# unit_basis=HAL_DIRECT_LUX_NO_REF_METER tick_hz=19200000 tick_hz_source=SIM ack_ok=1\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,lux_raw,raw_data1,raw_data2,marker_label\n"
		"SAMPLE,1,1,0,1,10000000,0.000,1000100000,100.000,3,6,37.000,40.000,15.000,-\n"
		"MARKER,1,0,0,0,0,0.000,1002000000,2000.000,0,0,0,0,0,cover1\n"
		"SAMPLE,2,2,0,1,10040000,2083.333,1002200000,2200.000,3,6,0.000,0.000,0.000,-\n"
		"MARKER,2,0,0,0,0,0.000,1005000000,5000.000,0,0,0,0,0,uncover1\n"
		"SAMPLE,3,3,0,1,10100000,5208.333,1005200000,5200.000,3,6,37.000,40.000,15.000,-\n");

	CHECK(m15a_read_csv_samples(path, rs, 8u, &rsc, rm, 8u, &rmc, &csv_v, &unrec, &badl, &nonf) == 0);
	CHECK(csv_v == 1 && rsc == 3u && rmc == 2u && unrec == 3u && badl == 0u && nonf == 0u);
	CHECK(rs[0].data_count == 6u && rs[0].present_mask == 0x07u);
	CHECK((rs[0].present_mask & (1u << 3)) == 0u); /* tail NOT marked present / NOT zero-padded */

	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_OK);
	CHECK(sum.csv_version == 1 && sum.unrecorded_tail_events == 3u && !sum.ratio_computable);
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_OK);
	CHECK(rep.pass && rep.cycle_count == 1u && rep.passed_cycles == 1u && rep.unrecorded_tail_events == 3u);

	/* A v1 tail survives v2 export, but an absent lux value cannot prove darkness. */
	CHECK(m15a_write_csv(path, &sum, rs, rsc, rm, rmc) == 0);
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_OK);
	CHECK(rep.csv_version == 2 && rep.unrecorded_tail_events == 3u);
	rs[1].present_mask = 0x06u;
	CHECK(m15a_write_csv(path, &sum, rs, rsc, rm, rmc) == 0);
	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_PARSE_ERROR);
	CHECK(sum.bad_csv_lines == 1u);
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_PARSE_ERROR);
	CHECK(!rep.pass && rep.bad_csv_lines == 1u);

	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 9: Strict status==3 gating, pre-cover baseline, & zero-denom ratio ---------- */
static void test_status_gating_and_baseline_strictness(void)
{
	char path[128];
	struct m15a_summary sum, rsum;
	struct m15a_cycles_report rep;
	struct m15a_sample s[12];
	struct m15a_marker mk[6];
	const int64_t s_ms[7] = { 100, 2180, 5150, 8200, 11140, 14190, 17160 };
	const float s_lx[7]   = { 240.0f, 0.0f, 235.0f, 0.0f, 238.0f, 0.0f, 232.0f };

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_status_%d.csv", (int)getpid());
	init_sim_summary(&sum);
	fill_3cycles_markers(mk);

	/* 9A: All status=0 (UNRELIABLE) -> MUST FAIL --analyze-cycles! */
	for (int i = 0; i < 7; i++) {
		float v[6] = { s_lx[i], 10.0f, 5.0f, 0.0f, 0.0f, 0.0f };
		fill_sample(&s[i], (uint32_t)(i + 1), s_ms[i], 0, 6, v);
	}
	CHECK(m15a_write_csv(path, &sum, s, 7u, mk, 6u) == 0);
	CHECK(m15a_analyze_cycles_csv(path, 3u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && rep.high_acc_samples == 0u && rep.status_counts[0] == 7u);

	/* 9B: Mixed status (status=3 real cycle + status=0/1/2 spurious noise interspersed) -> PASS */
	{
		float b[3] = { 200.0f, 100.0f, 50.0f };
		float d[3] = { 0.0f, 0.0f, 0.0f };
		float noise_dark[3] = { 1.0f, 0.0f, 0.0f };
		float noise_bright[3] = { 500.0f, 0.0f, 0.0f };
		fill_sample(&s[0], 1, 100, 3, 3, b);
		fill_sample(&s[1], 2, 1500, 0, 3, noise_dark);   /* status=0 right before cover1 -> ignored for baseline! */
		fill_sample(&s[2], 3, 2100, 2, 3, noise_bright); /* status=2 in cover -> ignored */
		fill_sample(&s[3], 4, 2200, 3, 3, d);            /* real status=3 drop */
		fill_sample(&s[4], 5, 5100, 1, 3, noise_dark);   /* status=1 in uncover -> ignored */
		fill_sample(&s[5], 6, 5200, 3, 3, b);            /* real status=3 recovery */
		CHECK(m15a_write_csv(path, &sum, s, 6u, mk, 2u) == 0);
		CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_OK);
		CHECK(rep.pass && rep.cycles[0].base_lux == 200.0 && rep.cycles[0].dark_min_lux == 0.0);

		/* 9F: Zero-denominator min_lux==0 -> ratio_computable==false (no 999x!) */
		CHECK(m15a_replay_csv(path, 0, &rsum) == M15A_RC_OK);
		CHECK(!rsum.ratio_computable && rsum.relative_ratio == 0.0 && rsum.min_lux == 0.0);
	}

	/* 9C: Drop caused ONLY by status=0 while status=3 stays bright -> FAIL */
	{
		float b[3] = { 200.0f, 100.0f, 50.0f };
		float d[3] = { 5.0f, 0.0f, 0.0f };
		fill_sample(&s[0], 1, 100, 3, 3, b);
		fill_sample(&s[1], 2, 2200, 0, 3, d); /* status=0 drop -> MUST NOT PASS */
		fill_sample(&s[2], 3, 2500, 3, 3, b); /* status=3 stays bright */
		fill_sample(&s[3], 4, 5200, 3, 3, b);
		CHECK(m15a_write_csv(path, &sum, s, 4u, mk, 2u) == 0);
		CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.cycles[0].pass);
	}

	/* 9D: Recovery caused ONLY by status=2 while status=3 stays dark -> FAIL */
	{
		float b[3] = { 200.0f, 100.0f, 50.0f };
		float d[3] = { 5.0f, 0.0f, 0.0f };
		fill_sample(&s[0], 1, 100, 3, 3, b);
		fill_sample(&s[1], 2, 2200, 3, 3, d);
		fill_sample(&s[2], 3, 5200, 2, 3, b); /* status=2 recovery -> MUST NOT PASS */
		fill_sample(&s[3], 4, 5500, 3, 3, d); /* status=3 stays dark */
		CHECK(m15a_write_csv(path, &sum, s, 4u, mk, 2u) == 0);
		CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.cycles[0].pass);
	}

	/* 9E: Missing pre-cover baseline (cover1 at 2000ms BEFORE first status=3 at 2100ms) -> FAIL */
	{
		float b[3] = { 200.0f, 100.0f, 50.0f };
		float d[3] = { 5.0f, 0.0f, 0.0f };
		fill_sample(&s[0], 1, 100, 0, 3, b);  /* status=0 before cover1 -> NOT a valid baseline */
		fill_sample(&s[1], 2, 2100, 3, 3, b); /* future status=3 -> MUST NOT be borrowed as baseline! */
		fill_sample(&s[2], 3, 2500, 3, 3, d);
		fill_sample(&s[3], 4, 5200, 3, 3, b);
		CHECK(m15a_write_csv(path, &sum, s, 4u, mk, 2u) == 0);
		CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.cycles[0].has_baseline);
	}

	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 10: Timestamps, bad/out-of-range CSV, marker order, & UNVERIFIED metadata ---------- */
static void test_integrity_and_metadata_honesty(void)
{
	char path[128];
	struct m15a_summary sum;
	struct m15a_cycles_report rep;

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_integ_%d.csv", (int)getpid());

	/* 10A: Backward DSP timestamp -> FAIL in replay & analyze */
	write_raw_file(path,
		"# m15-ssc-als csv v2\n"
		"# source=SIMULATED\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,20000000,0.000,1000100000,100.000,3,3,200,100,50,NA,NA,NA,NA,NA,-\n"
		"MARKER,1,0,0,0,0,0.000,1002000000,2000.000,0,0,NA,NA,NA,NA,NA,NA,NA,NA,cover1\n"
		"SAMPLE,2,2,0,1,19990000,-0.521,1002200000,2200.000,3,3,5,1,1,NA,NA,NA,NA,NA,-\n"
		"MARKER,2,0,0,0,0,0.000,1005000000,5000.000,0,0,NA,NA,NA,NA,NA,NA,NA,NA,uncover1\n"
		"SAMPLE,3,3,0,1,20100000,5.208,1005200000,5200.000,3,3,200,100,50,NA,NA,NA,NA,NA,-\n");
	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_ANALYSIS_FAIL);
	CHECK(sum.ts_backward_count == 1u);
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
	CHECK(rep.ts_backward_count == 1u);
	/* 10E: Missing # ack_ok= / # unit_basis= -> UNVERIFIED (never falsely verified!) */
	CHECK(sum.ack_state == M15A_META_UNVERIFIED && sum.unit_state == M15A_META_UNVERIFIED);
	CHECK(rep.ack_state == M15A_META_UNVERIFIED && rep.unit_state == M15A_META_UNVERIFIED);

	/* 10B: Backward host timestamp -> FAIL */
	write_raw_file(path,
		"# m15-ssc-als csv v2\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,20000000,0.000,1000500000,500.000,3,3,200,100,50,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,2,2,0,1,20020000,1.042,1000400000,400.000,3,3,180,90,45,NA,NA,NA,NA,NA,-\n");
	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_ANALYSIS_FAIL);
	CHECK(sum.host_ts_backward_count == 1u);

	/* 10C: Out-of-range status=4, data_count=9, extra numeric in NA col -> PARSE_ERROR */
	write_raw_file(path,
		"# m15-ssc-als csv v2\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,20000000,0.000,1000100000,100.000,4,3,200,100,50,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,2,2,0,1,20010000,0.521,1000200000,200.000,3,9,200,100,50,0,0,0,0,0,-\n"
		"SAMPLE,3,3,0,1,20020000,1.042,1000300000,300.000,3,3,200,100,50,99,NA,NA,NA,NA,-\n");
	CHECK(m15a_replay_csv(path, 0, &sum) == M15A_RC_PARSE_ERROR);
	CHECK(sum.bad_csv_lines == 3u && sum.valid_events == 0u);

	/* 10D: Out-of-order markers (uncover1 before cover1) -> ANALYSIS_FAIL & !order_ok */
	write_raw_file(path,
		"# m15-ssc-als csv v2\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,20000000,0.000,1000100000,100.000,3,3,200,100,50,NA,NA,NA,NA,NA,-\n"
		"MARKER,1,0,0,0,0,0.000,1002000000,2000.000,0,0,NA,NA,NA,NA,NA,NA,NA,NA,uncover1\n"
		"MARKER,2,0,0,0,0,0.000,1005000000,5000.000,0,0,NA,NA,NA,NA,NA,NA,NA,NA,cover1\n");
	CHECK(m15a_analyze_cycles_csv(path, 1u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && !rep.order_ok);

	(void)unlink(path);
	g_tests_run++;
}

int main(void)
{
	test_wire_encoding();
	test_discovery_and_gate();
	test_steady_silence_and_ack_only();
	test_anomalies_errors_and_abort();
	test_three_cycles_simulated();
	test_full_6_and_8_float_roundtrip();
	test_tail_nonfinite_rejection();
	test_legacy_v1_compat_no_zero_pad();
	test_status_gating_and_baseline_strictness();
	test_integrity_and_metadata_honesty();

	printf("ALL %d M15-SSC-ALS UNIT TEST GROUPS PASSED (SIMULATED DATA)\n", g_tests_run);
	return 0;
}
