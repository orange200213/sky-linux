/*
 * m15_als_test.c - Offline deterministic unit tests for M15-T4-A BU27030 ALS tool
 *
 * ALL sensor inputs are explicitly synthetic (SIMULATED) data covering:
 *   1. ON_CHANGE (514) & DISABLE_REQ (10) wire encoding
 *   2. Dynamic discovery & attribute gate (PHYSICAL_SENSOR absent PASS; wrong stream_type FAIL)
 *   3. Initial event followed by steady-state silence (no fake idle timeout or missed frames)
 *   4. ACK-only timeout (never treating ACK as data received)
 *   5. Batched events, packed/unpacked, truncated/bad-len/non-finite/timestamp anomalies
 *   6. Remote ERROR_EVENT (130), DEL_SERVER, and SIGINT abort with full release verification
 *   7. 3-round dark/bright cover/uncover analysis (PASS + NO_RESPONSE / bad-order FAIL)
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
	int64_t tns = (int64_t)tmo * 1000000LL;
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
	tr->tick_hz = 19200000ULL; tr->tick_hz_source = "SIMULATED_19200000";
	tr->send_pkt = m_send; tr->recv_pkt = m_recv; tr->now_ns = m_now; tr->close_fn = m_close;
}
static void m_push(struct mtr *m, int64_t ms, uint32_t node, uint32_t port, const uint8_t *d, size_t n, int sig)
{
	CHECK(m->rxn < 64u);
	struct mrx *p = &m->rx[m->rxn++];
	p->at_ns = ms * 1000000LL; p->src.sq_family = AF_QIPCRTR; p->src.sq_node = node; p->src.sq_port = port;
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
		uint8_t raw[32]; CHECK(n * 4u <= sizeof(raw));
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
	t_init(&w, db, sizeof(db)); t_len(&w, 2, s, strlen(s) + 1u); size_t dl = w.l; /* include trailing NUL */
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

/* ---------- Test 1: Wire encoding ---------- */
static void test_wire_encoding(void)
{
	struct m15a_suid s = { .high = 0xe4ccdbe22a2aa3a2ULL, .low = 0xe9113fb7147aee96ULL };
	uint8_t pb[256]; size_t len = 0;
	const uint8_t needle_514[] = { 0x15, 0x02, 0x02, 0x00, 0x00 }; /* msg_id=514 (0x202) */
	const uint8_t needle_10[]  = { 0x15, 0x0a, 0x00, 0x00, 0x00 }; /* msg_id=10  (0x0a)  */
	bool f514 = false, f10 = false;

	CHECK(m15a_encode_on_change_req_pb(&s, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_514, 5u) == 0) f514 = true;
	CHECK(f514);

	CHECK(m15a_encode_disable_req_pb(&s, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_10, 5u) == 0) f10 = true;
	CHECK(f10);
	g_tests_run++;
}

/* ---------- Test 2: Discovery & BU27030 attribute gate ---------- */
static void test_discovery_and_gate(void)
{
	struct m15a_suid als = { .high = 0xe4ccdbe22a2aa3a2ULL, .low = 0xe9113fb7147aee96ULL };
	struct m15a_suid lk = { M15A_SUID_LOOKUP_LOW, M15A_SUID_LOOKUP_HIGH };
	struct mtr m1, m2; struct m15a_transport tr1, tr2;
	struct m15a_endpoint ep; struct m15a_target tgt;
	uint8_t pl[512], out[768]; struct tpb w, ow;

	/* Valid BU27030 WITHOUT PHYSICAL_SENSOR attr (matches real R5 device!) */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "ambient_light", 13);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, als.low); t_f64(&sw, 2, als.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15A_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15A_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "rohm_bu27030"); add_attr_str(&w, 1, "Rohm");
	add_attr_str(&w, 2, "ambient_light"); add_attr_str(&w, 5, "sns_ambient_light.proto");
	add_attr_bool(&w, 3, true); add_attr_sint(&w, 16, 1); /* ON_CHANGE, NO attr 21! */
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &als); add_ev(&ow, M15A_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15a_discover_and_verify_als(&tr1, &tr2, 1000, &ep, &tgt) == M15A_RC_OK);
	CHECK(strcmp(tgt.name, "rohm_bu27030") == 0 && !tgt.has_physical_sensor);
	m_free(&m1); m_free(&m2);

	/* Wrong STREAM_TYPE=0 (STREAMING) -> TARGET_MISMATCH */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "ambient_light", 13);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, als.low); t_f64(&sw, 2, als.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15A_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15A_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "rohm_bu27030"); add_attr_str(&w, 1, "Rohm");
	add_attr_str(&w, 2, "ambient_light"); add_attr_str(&w, 5, "sns_ambient_light.proto");
	add_attr_bool(&w, 3, true); add_attr_sint(&w, 16, 0); /* STREAMING -> reject */
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &als); add_ev(&ow, M15A_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15A_SNS_CLIENT_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15a_discover_and_verify_als(&tr1, &tr2, 1000, &ep, &tgt) == M15A_RC_TARGET_MISMATCH);
	m_free(&m1); m_free(&m2);
	g_tests_run++;
}

/* ---------- Test 3: Initial event + long steady silence & ACK-only timeout ---------- */
static void test_steady_silence_and_ack_only(void)
{
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample samples[32]; struct m15a_marker markers[16];
	size_t sc = 0, mc = 0; struct m15a_summary sum;
	uint8_t pl[64], out[256]; struct tpb ow;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = 0xe4ccdbe22a2aa3a2ULL; tgt.suid.low = 0xe9113fb7147aee96ULL;
	snprintf(tgt.name, sizeof(tgt.name), "rohm_bu27030");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "Rohm");

	/* 3A: Initial event at 60ms, then 5000ms complete steady silence -> OK (NOT timeout!) */
	{
		struct m15a_live_opts opts = {
			.duration_ms = 5000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 1000, .disable_timeout_ms = 300, .drain_ms = 50,
		};
		float v[3] = { 185.5f, 412.0f, 95.0f };
		size_t l = mk_als_pl(v, 3, 3, true, pl, sizeof(pl));

		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x50);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL, pl, l);
		m_ind(&m, 60, M15A_SNS_CLIENT_REPORT_IND_V01, 0x50, out, ow.l, 0);
		m_resp(&m, 5020, 2, 0x50); /* DISABLE ACK */

		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_OK);
		CHECK(sc == 1u && sum.ack_ok && sum.data_received);
		CHECK(sum.steady_silence_max_ms >= 4900.0);
		CHECK(sum.release.disable_attempted && sum.release.disable_got_resp && sum.release.del_lookup_sent);
		m_free(&m);
	}

	/* 3B: ACK-only (no initial event arrives) -> TIMEOUT, ack_ok=1, data_received=0 */
	{
		struct m15a_live_opts opts = {
			.duration_ms = 5000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 400, .disable_timeout_ms = 300, .drain_ms = 50,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x51);
		m_resp(&m, 430, 2, 0x51); /* DISABLE ACK */
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_TIMEOUT);
		CHECK(sum.ack_ok && !sum.data_received && sc == 0u && sum.release.disable_got_resp);
		m_free(&m);
	}
	g_tests_run++;
}

/* ---------- Test 4: Batched anomalies, truncation, ERROR_EVENT, DEL_SERVER, SIGINT ---------- */
static void test_anomalies_errors_and_abort(void)
{
	struct m15a_target tgt;
	struct mtr m; struct m15a_transport tr;
	struct m15a_sample samples[32]; struct m15a_marker markers[16];
	size_t sc = 0, mc = 0; struct m15a_summary sum;
	uint8_t pl[64], out[1024]; struct tpb ow;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = 0xe4ccdbe22a2aa3a2ULL; tgt.suid.low = 0xe9113fb7147aee96ULL;

	/* 4A: Batch with valid(st3) + valid(st1) + bad_len(0) + NaN + dup ts + backward ts + SIGINT */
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
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 2000000ULL, pl, mk_als_pl(v1, 3, 3, true, pl, 64));
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 2000000ULL, pl, mk_als_pl(v2, 3, 1, false, pl, 64)); /* dup ts, unpacked, st=1 */
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 1900000ULL, pl, mk_als_pl(v2, 3, 3, true, pl, 64));  /* backward ts */
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 2100000ULL, pl, mk_als_pl(NULL, 0, 3, false, pl, 64)); /* bad_len=0 */
		add_ev(&ow, M15A_SNS_STD_SENSOR_MSGID_EVENT, 2200000ULL, pl, mk_als_pl(vnan, 3, 3, true, pl, 64));  /* nonfinite */
		m_ind(&m, 50, M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x60, out, ow.l, SIGINT);
		m_resp(&m, 70, 2, 0x60);

		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_INTERRUPTED);
		CHECK(sc == 3u && sum.high_accuracy_events == 2u && sum.status_counts[1] == 1u);
		CHECK(sum.bad_len_events == 1u && sum.nonfinite_events == 1u);
		CHECK(sum.ts_duplicate_count == 1u && sum.ts_backward_count == 1u);
		CHECK(sum.release.stop_signal == SIGINT && sum.release.disable_got_resp && sum.release.del_lookup_sent);
		m_free(&m);
	}

	/* 4B: Truncated QMI packet -> PARSE_ERROR */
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

	/* 4C: ERROR_EVENT (130) -> REMOTE_REJECT + disable */
	{
		struct m15a_live_opts opts = {
			.duration_ms = 2000, .max_events = 32, .lookup_timeout_ms = 500,
			.first_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		const uint8_t epl[2] = { 0x08, 0x06 };
		m_bind(&m, &tr); m_srv(&m, 5, M15A_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x61);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15A_SNS_STD_MSGID_ERROR_EVENT, 3000000ULL, epl, 2);
		m_ind(&m, 25, M15A_SNS_CLIENT_REPORT_IND_V01, 0x61, out, ow.l, 0);
		m_resp(&m, 40, 2, 0x61);
		CHECK(m15a_capture_als_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15A_RC_REMOTE_REJECT);
		CHECK(sum.got_error_event && sum.error_code == 6u && sum.release.disable_got_resp);
		m_free(&m);
	}

	/* 4D: DEL_SERVER -> NO_SERVICE */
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

/* ---------- Test 5: 3-round dark/bright cycle CSV analysis (SIMULATED) ---------- */
static void test_three_cycles_simulated(void)
{
	char path[128], fail_path[128];
	struct m15a_summary sum, rsum;
	struct m15a_sample s[16];
	struct m15a_marker mk[6];
	struct m15a_cycles_report rep;

	snprintf(path, sizeof(path), "/tmp/m15_t4a_sim_cycles_%d.csv", (int)getpid());
	snprintf(fail_path, sizeof(fail_path), "/tmp/m15_t4a_sim_fail_%d.csv", (int)getpid());

	memset(&sum, 0, sizeof(sum));
	snprintf(sum.source_label, sizeof(sum.source_label), "SIMULATED");
	snprintf(sum.target.name, sizeof(sum.target.name), "rohm_bu27030");
	snprintf(sum.target.vendor, sizeof(sum.target.vendor), "Rohm");
	sum.tick_hz = 19200000ULL; sum.tick_hz_source = "SIMULATED_19200000"; sum.ack_ok = true;

	/* Initial 240 lux + 3 cover/uncover cycles (240 -> 8 -> 235 lux) */
	const int64_t s_ms[7] = { 100, 2180, 5150, 8200, 11140, 14190, 17160 };
	const float s_lx[7]   = { 240.0f, 8.0f, 235.0f, 6.0f, 238.0f, 9.0f, 232.0f };
	for (int i = 0; i < 7; i++) {
		s[i].seq = (uint32_t)(i + 1); s[i].batch_seq = (uint32_t)(i + 1);
		s[i].batch_idx = 0; s[i].batch_len = 1;
		s[i].dsp_ts_ticks = 10000000ULL + (uint64_t)s_ms[i] * 19200ULL;
		s[i].host_mono_ns = 1000000000LL + s_ms[i] * 1000000LL;
		s[i].status = 3; s[i].data_count = 3;
		s[i].lux_raw = s_lx[i]; s[i].raw_data1 = s_lx[i] * 2.0f; s[i].raw_data2 = s_lx[i] * 0.5f;
	}
	const int64_t m_ms[6] = { 2000, 5000, 8000, 11000, 14000, 17000 };
	const char *m_lbl[6]  = { "cover1", "uncover1", "cover2", "uncover2", "cover3", "uncover3" };
	for (int i = 0; i < 6; i++) {
		mk[i].seq = (uint32_t)(i + 1);
		mk[i].host_mono_ns = 1000000000LL + m_ms[i] * 1000000LL;
		mk[i].host_rel_ms = (double)m_ms[i];
		snprintf(mk[i].label, sizeof(mk[i].label), "%s", m_lbl[i]);
	}

	CHECK(m15a_write_csv(path, &sum, s, 7u, mk, 6u) == 0);
	CHECK(m15a_replay_csv(path, 0, &rsum) == M15A_RC_OK);
	CHECK(rsum.valid_events == 7u && rsum.marker_count == 6u && rsum.ack_ok);

	CHECK(m15a_analyze_cycles_csv(path, 3u, 0.30, 0.60, &rep) == M15A_RC_OK);
	CHECK(rep.pass && rep.cycle_count == 3u && rep.passed_cycles == 3u && rep.order_ok);
	CHECK(rep.cycles[0].cover_responded && rep.cycles[0].uncover_responded);
	CHECK(rep.cycles[0].cover_latency_ms >= 170.0 && rep.cycles[0].cover_latency_ms <= 190.0);

	/* Negative case: cycle 3 fails to recover (stuck dark at 10 lux) -> ANALYSIS_FAIL */
	s[6].lux_raw = 10.0f;
	CHECK(m15a_write_csv(fail_path, &sum, s, 7u, mk, 6u) == 0);
	CHECK(m15a_analyze_cycles_csv(fail_path, 3u, 0.30, 0.60, &rep) == M15A_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && rep.passed_cycles == 2u && !rep.cycles[2].pass);

	(void)unlink(path);
	(void)unlink(fail_path);
	g_tests_run++;
}

int main(void)
{
	test_wire_encoding();
	test_discovery_and_gate();
	test_steady_silence_and_ack_only();
	test_anomalies_errors_and_abort();
	test_three_cycles_simulated();

	printf("ALL %d M15-SSC-ALS UNIT TEST GROUPS PASSED (SIMULATED DATA)\n", g_tests_run);
	return 0;
}
