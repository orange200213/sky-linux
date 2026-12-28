/*
 * m15_mag_test.c - Offline deterministic unit tests for M15-T4-B QMC630x mag tool
 *
 * ALL sensor inputs in this file are explicitly synthetic (SIMULATED) data covering:
 *   1. Wire encoding (20 Hz CONFIG 513, disallowed 25 Hz reject, DISABLE_REQ 10)
 *   2. Dynamic discovery & QMC630x attribute gate (valid match + wrong target/rate/type/phys)
 *   3. ACK-only timeout, streaming idle timeout, and strict release-failure -> RELEASE_FAIL(11)
 *   4. Batched events, missing axis (<3), non-zero 6/8-float tails, %.9g round-trip, 0 vs NA, tail NaN/Inf
 *   5. Remote ERROR_EVENT (130), DEL_SERVER, malformed QMI, and SIGINT with full release + drain
 *   6. 30s static baseline replay (rate, long gap, noise, status=0 spike exclusion, cal=UNKNOWN)
 *   7. Full 8-pose horizontal rotation + long/short edge tilt + return repeatability PASS
 *   8. Negative physics: stuck constant, single-spike-only, no-tilt-Z-change, non-returning drift
 *   9. Negative status gating: all status=0 FAIL & only-status=0-changes while reliable stuck FAIL
 *  10. Missing/out-of-order markers, missing/UNRECORDED core axes, corrupt CSV, backward ts, UNVERIFIED meta
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_mag_core.h"

#include <errno.h>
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

struct mrx { int64_t at_ns; struct m15m_qrtr_sockaddr src; uint8_t *d; size_t n; int sig; };
struct mtr {
	int64_t now_ns;
	struct mrx rx[64];
	size_t rxn, rxi;
	bool closed;
	int close_rc;
	volatile sig_atomic_t *sflag;
};

static int m_send(void *vc, const struct m15m_qrtr_sockaddr *d, const uint8_t *b, size_t n)
{
	(void)vc; (void)d; (void)b; (void)n; return 0;
}
static ssize_t m_recv(void *vc, struct m15m_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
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
static int m_close(void *vc) { struct mtr *m = vc; m->closed = true; return m->close_rc; }
static void m_free(struct mtr *m) { for (size_t i = 0; i < m->rxn; i++) free(m->rx[i].d); }
static void m_bind(struct mtr *m, struct m15m_transport *tr)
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
	uint8_t c[M15M_QRTR_CTRL_PKT_SIZE];
	m15m_build_qrtr_ctrl(c, cmd, M15M_SNS_CLIENT_SVC_ID, 1u, 5u, 13u);
	m_push(m, ms, 1u, M15M_QRTR_PORT_CTRL, c, sizeof(c), 0);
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
static void begin_ev(struct tpb *o, const struct m15m_suid *s)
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
static size_t mk_mag_pl(const float *vals, size_t n, uint8_t st, bool packed, uint8_t *out, size_t cap)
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
static void add_attr_floats(struct tpb *ev, int32_t id, const float *vals, size_t n)
{
	uint8_t vb[160], ab[200]; struct tpb vw, aw;
	t_init(&vw, vb, sizeof(vb));
	for (size_t i = 0; i < n; i++) {
		uint8_t db[16]; struct tpb dw;
		t_init(&dw, db, sizeof(db)); t_flt(&dw, 3, vals[i]);
		t_len(&vw, 1, db, dw.l);
	}
	t_init(&aw, ab, sizeof(ab)); t_tag(&aw, 1, 0); t_vi(&aw, (uint32_t)id); t_len(&aw, 2, vb, vw.l);
	t_len(ev, 1, ab, aw.l);
}

static void write_raw_file(const char *path, const char *content)
{
	FILE *fp = fopen(path, "w");
	CHECK(fp != NULL);
	CHECK(fputs(content, fp) >= 0);
	CHECK(fclose(fp) == 0);
}

static void init_sim_summary(struct m15m_summary *sum)
{
	memset(sum, 0, sizeof(*sum));
	snprintf(sum->source_label, sizeof(sum->source_label), "SIMULATED");
	snprintf(sum->unit_basis, sizeof(sum->unit_basis), "HAL_DIRECT_UT_NO_REF_MAG");
	snprintf(sum->cal_verdict, sizeof(sum->cal_verdict), "UNKNOWN_NO_MAG_CAL_NO_PERSIST");
	snprintf(sum->target.name, sizeof(sum->target.name), "qmc630x");
	snprintf(sum->target.vendor, sizeof(sum->target.vendor), "QST");
	sum->req_rate_hz = 20.0f;
	sum->resolution_hint = 0.1f;
	sum->tick_hz = UINT64_C(19200000);
	sum->tick_hz_source = "SIMULATED_19200000";
	sum->ack_ok = true;
}

/* Helper to build a synthetic 8-pose 20 Hz dataset (SIMULATED) */
struct pose_spec {
	const char *label;
	float vec[3];
};

static void generate_8pose_dataset(const struct pose_spec specs[8],
				   bool add_single_spike_flat0,
				   bool all_status0,
				   bool only_status0_moves,
				   struct m15m_sample *samples, size_t *out_s,
				   struct m15m_marker *markers, size_t *out_m)
{
	/* Each pose gets 5000 ms (100 samples @ 20 Hz), marker at pose start */
	size_t sc = 0, mc = 0;
	const float noise[5] = { -0.2f, 0.1f, 0.3f, -0.1f, 0.0f };

	for (int p = 0; p < 8; p++) {
		int64_t base_ms = (int64_t)p * 5000;
		markers[mc].seq = (uint32_t)(mc + 1u);
		markers[mc].host_mono_ns = INT64_C(1000000000) + base_ms * INT64_C(1000000);
		markers[mc].host_rel_ms = (double)base_ms;
		snprintf(markers[mc].label, sizeof(markers[mc].label), "%s", specs[p].label);
		mc++;

		for (int k = 0; k < 100; k++) {
			int64_t ms = base_ms + (int64_t)k * 50;
			struct m15m_sample *s = &samples[sc++];
			memset(s, 0, sizeof(*s));
			s->seq = (uint32_t)sc; s->batch_seq = (uint32_t)sc; s->batch_idx = 0; s->batch_len = 1;
			s->dsp_ts_ticks = UINT64_C(10000000) + (uint64_t)ms * UINT64_C(19200);
			s->host_mono_ns = INT64_C(1000000000) + ms * INT64_C(1000000);
			s->data_count = 3u;
			s->present_mask = 0x07u;

			float vx = specs[p].vec[0] + noise[k % 5];
			float vy = specs[p].vec[1] + noise[(k + 2) % 5];
			float vz = specs[p].vec[2] + noise[(k + 4) % 5];

			/* Simulate human transition motion in last 1000ms of pose before next pose */
			if (p < 7 && k >= 80) {
				float alpha = (float)(k - 79) / 20.0f;
				vx = specs[p].vec[0] * (1.0f - alpha) + specs[p + 1].vec[0] * alpha;
				vy = specs[p].vec[1] * (1.0f - alpha) + specs[p + 1].vec[1] * alpha;
				vz = specs[p].vec[2] * (1.0f - alpha) + specs[p + 1].vec[2] * alpha;
			}

			if (all_status0) {
				s->status = 0u;
			} else if (only_status0_moves) {
				/* Reliable status=3 stays stuck at flat_0, while status=0 carries the pose change */
				if ((k % 2) == 0) {
					s->status = 3u;
					vx = specs[0].vec[0] + noise[k % 5];
					vy = specs[0].vec[1] + noise[(k + 2) % 5];
					vz = specs[0].vec[2] + noise[(k + 4) % 5];
				} else {
					s->status = 0u;
				}
			} else {
				s->status = 3u;
			}

			if (add_single_spike_flat0 && p == 0 && k == 25) {
				vx += 450.0f; vy -= 450.0f; vz += 450.0f;
			}
			s->data[0] = vx; s->data[1] = vy; s->data[2] = vz;
		}
	}
	*out_s = sc;
	*out_m = mc;
}

/* ---------- Group 1: Wire encoding ---------- */
static void test_wire_encoding(void)
{
	struct m15m_suid s = { .high = UINT64_C(0xeeaaf8b398a70a83), .low = UINT64_C(0x6c4276983194eb92) };
	uint8_t pb[256]; size_t len = 0;
	const uint8_t needle_513[] = { 0x15, 0x01, 0x02, 0x00, 0x00 }; /* msg_id=513 */
	const uint8_t needle_20hz[] = { 0x12, 0x05, 0x0d, 0x00, 0x00, 0xa0, 0x41 }; /* 20.0f */
	const uint8_t needle_10[]  = { 0x15, 0x0a, 0x00, 0x00, 0x00 }; /* msg_id=10 */
	bool f513 = false, f20 = false, f10 = false;

	CHECK(m15m_encode_mag_config_req_pb(&s, 20.0f, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_513, 5u) == 0) f513 = true;
	for (size_t i = 0; i + 7u <= len; i++) if (memcmp(pb + i, needle_20hz, 7u) == 0) f20 = true;
	CHECK(f513 && f20);

	/* Disallowed rates (e.g. T2's 25 Hz) MUST fail */
	CHECK(m15m_encode_mag_config_req_pb(&s, 25.0f, pb, sizeof(pb), &len) < 0);
	CHECK(m15m_encode_mag_config_req_pb(&s, 0.0f, pb, sizeof(pb), &len) < 0);

	CHECK(m15m_encode_disable_req_pb(&s, pb, sizeof(pb), &len) == 0);
	for (size_t i = 0; i + 5u <= len; i++) if (memcmp(pb + i, needle_10, 5u) == 0) f10 = true;
	CHECK(f10);
	g_tests_run++;
}

/* ---------- Group 2: Discovery & QMC630x attribute gate ---------- */
static void test_discovery_and_gate(void)
{
	struct m15m_suid mag = { .high = UINT64_C(0xeeaaf8b398a70a83), .low = UINT64_C(0x6c4276983194eb92) };
	struct m15m_suid lk = { M15M_SUID_LOOKUP_LOW, M15M_SUID_LOOKUP_HIGH };
	struct mtr m1, m2; struct m15m_transport tr1, tr2;
	struct m15m_endpoint ep; struct m15m_target tgt;
	uint8_t pl[512], out[768]; struct tpb w, ow;
	const float rates_ok[4] = { 10.0f, 20.0f, 50.0f, 100.0f };
	const float rates_no20[2] = { 10.0f, 50.0f };
	const float res_val[1] = { 0.1f };

	/* 2A: Valid QST qmc630x -> OK */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "mag", 3);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, mag.low); t_f64(&sw, 2, mag.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15M_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15M_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "qmc630x"); add_attr_str(&w, 1, "QST");
	add_attr_str(&w, 2, "mag"); add_attr_str(&w, 5, "sns_mag.proto");
	add_attr_bool(&w, 3, true); add_attr_bool(&w, 21, true);
	add_attr_sint(&w, 16, 0);
	add_attr_floats(&w, 6, rates_ok, 4u);
	add_attr_floats(&w, 23, res_val, 1u);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &mag); add_ev(&ow, M15M_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15m_discover_and_verify_mag(&tr1, &tr2, 1000, 20.0f, &ep, &tgt) == M15M_RC_OK);
	CHECK(strcmp(tgt.name, "qmc630x") == 0 && tgt.physical_sensor && tgt.rates_count == 4u);
	m_free(&m1); m_free(&m2);

	/* 2B: Missing 20 Hz in RATES -> TARGET_MISMATCH */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "mag", 3);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, mag.low); t_f64(&sw, 2, mag.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15M_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15M_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "qmc630x"); add_attr_str(&w, 1, "QST");
	add_attr_str(&w, 2, "mag"); add_attr_str(&w, 5, "sns_mag.proto");
	add_attr_bool(&w, 3, true); add_attr_bool(&w, 21, true);
	add_attr_sint(&w, 16, 0);
	add_attr_floats(&w, 6, rates_no20, 2u);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &mag); add_ev(&ow, M15M_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15M_SNS_CLIENT_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15m_discover_and_verify_mag(&tr1, &tr2, 1000, 20.0f, &ep, &tgt) == M15M_RC_TARGET_MISMATCH);
	m_free(&m1); m_free(&m2);

	/* 2C: Wrong sensor (ON_CHANGE or wrong NAME/PHYSICAL_SENSOR=false) -> TARGET_MISMATCH */
	m_bind(&m1, &tr1); m_srv(&m1, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m1, 4, 1, 0x10);
	t_init(&w, pl, sizeof(pl)); t_len(&w, 1, "mag", 3);
	{ uint8_t sb[32]; struct tpb sw; t_init(&sw, sb, 32); t_f64(&sw, 1, mag.low); t_f64(&sw, 2, mag.high); t_len(&w, 2, sb, sw.l); }
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &lk); add_ev(&ow, M15M_SNS_SUID_MSGID_EVENT, 1000, pl, w.l);
	m_ind(&m1, 6, M15M_SNS_CLIENT_REPORT_IND_V01, 0x10, out, ow.l, 0);

	m_bind(&m2, &tr2); m_srv(&m2, 2, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m2, 4, 1, 0x11);
	t_init(&w, pl, sizeof(pl));
	add_attr_str(&w, 0, "mag_cal"); add_attr_str(&w, 1, "QTI");
	add_attr_str(&w, 2, "mag"); add_attr_str(&w, 5, "sns_mag_cal.proto");
	add_attr_bool(&w, 3, true); add_attr_bool(&w, 21, false);
	add_attr_sint(&w, 16, 1);
	add_attr_floats(&w, 6, rates_ok, 4u);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &mag); add_ev(&ow, M15M_SNS_STD_MSGID_ATTR_EVENT, 2000, pl, w.l);
	m_ind(&m2, 7, M15M_SNS_CLIENT_REPORT_IND_V01, 0x11, out, ow.l, 0);

	CHECK(m15m_discover_and_verify_mag(&tr1, &tr2, 1000, 20.0f, &ep, &tgt) == M15M_RC_TARGET_MISMATCH);
	m_free(&m1); m_free(&m2);
	g_tests_run++;
}

/* ---------- Group 3: ACK-only, Idle timeout, & Strict Release-Failure Enforcement ---------- */
static void test_timeouts_and_release_strictness(void)
{
	struct m15m_target tgt;
	struct mtr m; struct m15m_transport tr;
	struct m15m_sample samples[32]; struct m15m_marker markers[16];
	size_t sc = 0, mc = 0; struct m15m_summary sum;
	uint8_t pl[64], out[256]; struct tpb ow;
	const float v3[3] = { 25.0f, -15.0f, 40.0f };

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xeeaaf8b398a70a83); tgt.suid.low = UINT64_C(0x6c4276983194eb92);
	snprintf(tgt.name, sizeof(tgt.name), "qmc630x");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "QST");

	/* 3A: ACK-only -> TIMEOUT, ack=LIVE_OBSERVED_YES, data_received=0, release_ok=1 */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 5000, .max_events = 32,
			.lookup_timeout_ms = 500, .first_timeout_ms = 400, .idle_timeout_ms = 500,
			.disable_timeout_ms = 300, .drain_ms = 50, .min_status = 1,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x50);
		m_resp(&m, 430, 2, 0x50);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_TIMEOUT);
		CHECK(sum.ack_state == M15M_META_LIVE_OBSERVED_YES && !sum.data_received && sum.release.release_ok);
		m_free(&m);
	}

	/* 3B: Streaming stops mid-session -> idle TIMEOUT */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 5000, .max_events = 32,
			.lookup_timeout_ms = 500, .first_timeout_ms = 400, .idle_timeout_ms = 300,
			.disable_timeout_ms = 300, .drain_ms = 50, .min_status = 1,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x51);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_mag_pl(v3, 3, 3, true, pl, 64));
		m_ind(&m, 60, M15M_SNS_CLIENT_REPORT_IND_V01, 0x51, out, ow.l, 0);
		m_resp(&m, 390, 2, 0x51);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_TIMEOUT);
		CHECK(sum.hit_idle_timeout && sc == 1u && sum.release.release_ok);
		m_free(&m);
	}

	/* 3C: Capture completes cleanly, EXCEPT DISABLE_REQ gets NO ACK -> M15M_RC_RELEASE_FAIL! */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 1000, .max_events = 1,
			.lookup_timeout_ms = 500, .first_timeout_ms = 400, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x52);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_mag_pl(v3, 3, 3, true, pl, 64));
		m_ind(&m, 60, M15M_SNS_CLIENT_REPORT_IND_V01, 0x52, out, ow.l, 0);
		/* Deliberately NO DISABLE ACK! */
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_RELEASE_FAIL);
		CHECK(sc == 1u && sum.release.disable_attempted && !sum.release.disable_got_resp && !sum.release.release_ok);
		m_free(&m);
	}

	/* 3D: DISABLE ACK ok, EXCEPT close() fails -> M15M_RC_RELEASE_FAIL! */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 1000, .max_events = 1,
			.lookup_timeout_ms = 500, .first_timeout_ms = 400, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
		};
		m_bind(&m, &tr); m.close_rc = -EIO;
		m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x53);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_mag_pl(v3, 3, 3, true, pl, 64));
		m_ind(&m, 60, M15M_SNS_CLIENT_REPORT_IND_V01, 0x53, out, ow.l, 0);
		m_resp(&m, 80, 2, 0x53);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_RELEASE_FAIL);
		CHECK(sum.release.disable_got_resp && !sum.release.socket_closed && !sum.release.release_ok);
		m_free(&m);
	}
	g_tests_run++;
}

/* ---------- Group 4: Batch, missing axis, non-zero tails, lossless round-trip, tail NaN/Inf ---------- */
static void test_batch_axes_and_tails(void)
{
	char path[128];
	struct m15m_target tgt;
	struct mtr m; struct m15m_transport tr;
	struct m15m_sample live_s[16], read_s[16];
	struct m15m_marker live_m[4], read_m[4];
	size_t sc = 0, mc = 0, rsc = 0, rmc = 0, unrec = 0, badl = 0, nonf = 0;
	int csv_v = 0;
	struct m15m_summary sum;
	uint8_t pl[96], out[1024]; struct tpb ow;

	const float v3[3] = { 21.5f, -12.25f, 43.0f };
	const float v6[6] = { 31.2f, -14.5f, 42.8f, 0.0f, 0.1f, -7.25f };
	const float v8[8] = { 0.0f, 0.1f, -0.1f, 1.25f, -2.5f, 3.75f, 0.0f, 123.45679f };
	const float v2_bad[2] = { 10.0f, 20.0f };
	const float v6_nan[6] = { 20.0f, 10.0f, 30.0f, 0.0f, 0.0f, NAN };
	const float v8_inf[8] = { 20.0f, 10.0f, 30.0f, 0.0f, 0.0f, 0.0f, 0.0f, INFINITY };

	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_tails_%d.csv", (int)getpid());
	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xeeaaf8b398a70a83); tgt.suid.low = UINT64_C(0x6c4276983194eb92);
	snprintf(tgt.name, sizeof(tgt.name), "qmc630x"); snprintf(tgt.vendor, sizeof(tgt.vendor), "QST");

	struct m15m_live_opts opts = {
		.rate_hz = 20.0f, .duration_ms = 1000, .max_events = 3,
		.lookup_timeout_ms = 500, .first_timeout_ms = 400, .idle_timeout_ms = 500,
		.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
	};

	m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x60);
	t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_mag_pl(v3, 3, 3, true, pl, sizeof(pl)));
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1960000), pl, mk_mag_pl(v2_bad, 2, 3, true, pl, sizeof(pl)));
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(2920000), pl, mk_mag_pl(v6_nan, 6, 3, true, pl, sizeof(pl)));
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(3880000), pl, mk_mag_pl(v8_inf, 8, 3, false, pl, sizeof(pl)));
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(4840000), pl, mk_mag_pl(v6, 6, 2, false, pl, sizeof(pl)));
	add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(5800000), pl, mk_mag_pl(v8, 8, 3, true, pl, sizeof(pl)));
	m_ind(&m, 50, M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x60, out, ow.l, 0);
	m_resp(&m, 70, 2, 0x60);

	CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, live_s, &sc, live_m, &mc, &sum) == M15M_RC_OK);
	CHECK(sc == 3u && sum.bad_len_events == 1u && sum.nonfinite_events == 2u && sum.qmi_batches == 1u);
	CHECK(live_s[0].present_mask == 0x07u && live_s[1].present_mask == 0x3fu && live_s[2].present_mask == 0xffu);
	m_free(&m);

	snprintf(sum.source_label, sizeof(sum.source_label), "SIMULATED");
	CHECK(m15m_write_csv(path, &sum, live_s, sc, live_m, mc) == 0);

	/* Verify CSV text distinguishes real 0 from NA on 6-float row */
	{
		FILE *fp = fopen(path, "r");
		char buf[1024], exp[128];
		bool saw_6f = false;
		snprintf(exp, sizeof(exp), ",%.9g,%.9g,%.9g,0,%.9g,-7.25,NA,NA,-",
			 (double)v6[0], (double)v6[1], (double)v6[2], (double)v6[4]);
		CHECK(fp != NULL);
		while (fgets(buf, sizeof(buf), fp)) {
			if (strncmp(buf, "SAMPLE,2,", 9) == 0 && strstr(buf, exp) != NULL)
				saw_6f = true;
		}
		fclose(fp);
		CHECK(saw_6f);
	}

	CHECK(m15m_read_csv_samples(path, read_s, 16u, &rsc, read_m, 4u, &rmc, &csv_v, &unrec, &badl, &nonf) == 0);
	CHECK(csv_v == 1 && rsc == 3u && unrec == 0u && badl == 0u && nonf == 0u);
	for (size_t k = 0; k < 3u; k++) CHECK(read_s[0].data[k] == v3[k]);
	for (size_t k = 0; k < 6u; k++) CHECK(read_s[1].data[k] == v6[k]);
	for (size_t k = 0; k < 8u; k++) CHECK(read_s[2].data[k] == v8[k]);

	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 5: Remote ERROR_EVENT, DEL_SERVER, malformed QMI, SIGINT ---------- */
static void test_errors_and_signal_release(void)
{
	struct m15m_target tgt;
	struct mtr m; struct m15m_transport tr;
	struct m15m_sample samples[16]; struct m15m_marker markers[4];
	size_t sc = 0, mc = 0; struct m15m_summary sum;
	uint8_t pl[64], out[512]; struct tpb ow;
	const float v3[3] = { 10.0f, 20.0f, 30.0f };

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = UINT64_C(0xeeaaf8b398a70a83); tgt.suid.low = UINT64_C(0x6c4276983194eb92);

	/* 5A: ERROR_EVENT -> REMOTE_REJECT + full release */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 2000, .max_events = 16,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
		};
		const uint8_t epl[2] = { 0x08, 0x05 };
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x61);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15M_SNS_STD_MSGID_ERROR_EVENT, UINT64_C(3000000), epl, 2);
		m_ind(&m, 25, M15M_SNS_CLIENT_REPORT_IND_V01, 0x61, out, ow.l, 0);
		m_resp(&m, 40, 2, 0x61);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_REMOTE_REJECT);
		CHECK(sum.got_error_event && sum.error_code == 5u && sum.release.release_ok);
		m_free(&m);
	}

	/* 5B: DEL_SERVER -> NO_SERVICE */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 2000, .max_events = 16,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
		};
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x62);
		m_srv(&m, 25, M15M_QRTR_CMD_DEL_SERVER);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_NO_SERVICE);
		CHECK(sum.del_server_seen && sum.release.del_lookup_sent && sum.release.socket_closed);
		m_free(&m);
	}

	/* 5C: Malformed truncated QMI -> PARSE_ERROR */
	{
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 2000, .max_events = 16,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 20, .min_status = 1,
		};
		const uint8_t trunc[4] = { 0x04, 0x00, 0x00, 0x21 };
		m_bind(&m, &tr); m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER);
		m_push(&m, 10, 5u, 13u, trunc, sizeof(trunc), 0);
		m_resp(&m, 20, 2, 0x63);
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_PARSE_ERROR);
		m_free(&m);
	}

	/* 5D: SIGINT during streaming + 1 trailing packet drained -> INTERRUPTED + release_ok=1 */
	{
		volatile sig_atomic_t sflag = 0;
		struct m15m_live_opts opts = {
			.rate_hz = 20.0f, .duration_ms = 5000, .max_events = 16,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500, .idle_timeout_ms = 500,
			.disable_timeout_ms = 200, .drain_ms = 50, .min_status = 1, .stop_flag = &sflag,
		};
		m_bind(&m, &tr); m.sflag = &sflag;
		m_srv(&m, 5, M15M_QRTR_CMD_NEW_SERVER); m_resp(&m, 10, 1, 0x64);
		t_init(&ow, out, sizeof(out)); begin_ev(&ow, &tgt.suid);
		add_ev(&ow, M15M_SNS_STD_SENSOR_MSGID_EVENT, UINT64_C(1000000), pl, mk_mag_pl(v3, 3, 3, true, pl, 64));
		m_ind(&m, 50, M15M_SNS_CLIENT_REPORT_IND_V01, 0x64, out, ow.l, SIGINT);
		m_resp(&m, 65, 2, 0x64);
		m_ind(&m, 75, M15M_SNS_CLIENT_REPORT_IND_V01, 0x64, out, ow.l, 0); /* trailing during drain */
		CHECK(m15m_capture_mag_stream(&tr, &tgt, &opts, samples, &sc, markers, &mc, &sum) == M15M_RC_INTERRUPTED);
		CHECK(sum.release.stop_signal == SIGINT && sum.release.post_disable_trailing == 1u && sum.release.release_ok);
		m_free(&m);
	}
	g_tests_run++;
}

/* ---------- Group 6: 30s Static Baseline Replay (SIMULATED) ---------- */
static void test_static_baseline_replay(void)
{
	char path[128];
	struct m15m_summary sum, rsum;
	struct m15m_sample *s = calloc(600, sizeof(*s));
	const float noise[5] = { -0.3f, 0.2f, 0.0f, -0.1f, 0.2f };

	CHECK(s != NULL);
	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_static_%d.csv", (int)getpid());
	init_sim_summary(&sum);

	int64_t t_ms = 0;
	for (size_t i = 0; i < 600u; i++) {
		if (i == 300u) t_ms += 150; /* one 150ms long gap (> 2.5 * 50ms) */
		else if (i > 0) t_ms += 50;
		s[i].seq = (uint32_t)(i + 1u); s[i].batch_seq = s[i].seq; s[i].batch_len = 1u;
		s[i].dsp_ts_ticks = UINT64_C(5000000) + (uint64_t)t_ms * UINT64_C(19200);
		s[i].host_mono_ns = INT64_C(2000000000) + t_ms * INT64_C(1000000);
		s[i].data_count = 3u; s[i].present_mask = 0x07u;
		if (i < 10u) {
			/* Unreliable startup spikes MUST be excluded from reliable stats */
			s[i].status = 0u;
			s[i].data[0] = 999.0f; s[i].data[1] = -999.0f; s[i].data[2] = 999.0f;
		} else {
			s[i].status = 3u;
			s[i].data[0] = 28.0f + noise[i % 5u];
			s[i].data[1] = -14.0f + noise[(i + 1u) % 5u];
			s[i].data[2] = 39.0f + noise[(i + 3u) % 5u];
		}
	}

	CHECK(m15m_write_csv(path, &sum, s, 600u, NULL, 0u) == 0);
	CHECK(m15m_replay_csv(path, 0, 1u, &rsum) == M15M_RC_OK);
	CHECK(rsum.valid_events == 600u && rsum.reliable_events == 590u && rsum.status_counts[0] == 10u);
	CHECK(rsum.long_gap_count == 1u && rsum.gap_max_ms >= 149.0 && rsum.gap_max_ms <= 151.0);
	CHECK(rsum.effective_rate_hz >= 19.5 && rsum.effective_rate_hz <= 20.5);
	CHECK(fabs(rsum.axis[0].median - 28.0) < 0.5 && rsum.axis[0].std < 0.5);
	CHECK(strcmp(rsum.cal_verdict, "UNKNOWN_NO_MAG_CAL_NO_PERSIST") == 0);

	free(s);
	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 7: Full 8-pose Horizontal Rotation + Tilt + Return PASS (SIMULATED) ---------- */
static void test_rotation_tilt_return_pass(void)
{
	char path[128];
	struct m15m_summary sum;
	struct m15m_sample *s = calloc(1000, sizeof(*s));
	struct m15m_marker mk[16];
	size_t sc = 0, mc = 0;
	struct m15m_rot_opts ropts;
	struct m15m_rotation_report rep;

	/* Earth field (~30 horiz, -38 vert) + large arbitrary uncalibrated hard-iron bias [85, -40, 20] */
	const struct pose_spec poses[8] = {
		{ "flat_0",     { 115.0f, -40.0f, -18.0f } }, /* bias + (+30,   0, -38) */
		{ "flat_90",    {  85.0f, -10.0f, -18.0f } }, /* bias + (  0, +30, -38) */
		{ "flat_180",   {  55.0f, -40.0f, -18.0f } }, /* bias + (-30,   0, -38) */
		{ "flat_270",   {  85.0f, -70.0f, -18.0f } }, /* bias + (  0, -30, -38) */
		{ "flat_ret",   { 113.5f, -39.0f, -17.5f } }, /* slight hand return offset */
		{ "tilt_long",  { 115.0f, -78.0f,  20.0f } }, /* roll 90 deg: Y & Z swap */
		{ "tilt_short", {  47.0f, -40.0f,  50.0f } }, /* pitch 90 deg: X & Z swap */
		{ "final_ret",  { 116.2f, -41.0f, -18.5f } }, /* return flat */
	};

	CHECK(s != NULL);
	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_rot_pass_%d.csv", (int)getpid());
	init_sim_summary(&sum);
	m15m_default_rot_opts(&ropts);

	generate_8pose_dataset(poses, true /* single spike in flat_0! */, false, false, s, &sc, mk, &mc);
	CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);

	CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_OK);
	CHECK(rep.pass && rep.poses_complete && rep.poses_order_ok);
	CHECK(rep.horiz_ok && rep.tilt_ok && rep.return_ok && rep.relative_3axis_ok);
	CHECK(rep.z_axis_idx == 2 && rep.tilt_z_span > 60.0);
	CHECK(strcmp(rep.cal_verdict, "UNKNOWN_NO_MAG_CAL_NO_PERSIST") == 0);

	free(s);
	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 8: Negative physics (stuck, single-spike, no-tilt-Z, non-return) ---------- */
static void test_rotation_negative_physics(void)
{
	char path[128];
	struct m15m_summary sum;
	struct m15m_sample *s = calloc(1000, sizeof(*s));
	struct m15m_marker mk[16];
	size_t sc = 0, mc = 0;
	struct m15m_rot_opts ropts;
	struct m15m_rotation_report rep;

	CHECK(s != NULL);
	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_rot_neg_%d.csv", (int)getpid());
	init_sim_summary(&sum);
	m15m_default_rot_opts(&ropts);

	/* 8A: Constant stuck non-zero sensor -> FAIL */
	{
		const struct pose_spec stuck[8] = {
			{ "flat_0",     { 25.0f, -15.0f, 40.0f } },
			{ "flat_90",    { 25.0f, -15.0f, 40.0f } },
			{ "flat_180",   { 25.0f, -15.0f, 40.0f } },
			{ "flat_270",   { 25.0f, -15.0f, 40.0f } },
			{ "flat_ret",   { 25.0f, -15.0f, 40.0f } },
			{ "tilt_long",  { 25.0f, -15.0f, 40.0f } },
			{ "tilt_short", { 25.0f, -15.0f, 40.0f } },
			{ "final_ret",  { 25.0f, -15.0f, 40.0f } },
		};
		generate_8pose_dataset(stuck, false, false, false, s, &sc, mk, &mc);
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.horiz_ok && !rep.tilt_ok);

		/* 8B: Constant sensor with 1 single +500 spike in every pose -> STILL FAIL! */
		for (int p = 0; p < 8; p++) {
			size_t idx = (size_t)p * 100u + 25u;
			s[idx].data[0] += 500.0f; s[idx].data[1] -= 500.0f; s[idx].data[2] += 500.0f;
		}
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.horiz_ok && !rep.tilt_ok);
	}

	/* 8C: Horizontal rotates properly, EXCEPT Z axis dead during tilt -> tilt_ok=0 -> FAIL */
	{
		const struct pose_spec no_z[8] = {
			{ "flat_0",     {  30.0f,   0.0f, -38.0f } },
			{ "flat_90",    {   0.0f,  30.0f, -38.0f } },
			{ "flat_180",   { -30.0f,   0.0f, -38.0f } },
			{ "flat_270",   {   0.0f, -30.0f, -38.0f } },
			{ "flat_ret",   {  29.0f,   1.0f, -38.0f } },
			{ "tilt_long",  {  30.0f, -10.0f, -38.0f } }, /* Z stuck! */
			{ "tilt_short", {  10.0f,   0.0f, -38.0f } }, /* Z stuck! */
			{ "final_ret",  {  30.5f,  -0.5f, -38.0f } },
		};
		generate_8pose_dataset(no_z, false, false, false, s, &sc, mk, &mc);
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && rep.horiz_ok && !rep.tilt_ok);
	}

	/* 8D: Horizontal & tilt change, EXCEPT final_ret fails to return -> return_ok=0 -> FAIL */
	{
		const struct pose_spec bad_ret[8] = {
			{ "flat_0",     {  30.0f,   0.0f, -38.0f } },
			{ "flat_90",    {   0.0f,  30.0f, -38.0f } },
			{ "flat_180",   { -30.0f,   0.0f, -38.0f } },
			{ "flat_270",   {   0.0f, -30.0f, -38.0f } },
			{ "flat_ret",   {  30.0f,   0.0f, -38.0f } },
			{ "tilt_long",  {  30.0f, -38.0f,   0.0f } },
			{ "tilt_short", { -38.0f,   0.0f,  30.0f } },
			{ "final_ret",  { -35.0f,  25.0f,  20.0f } }, /* Did NOT return! */
		};
		generate_8pose_dataset(bad_ret, false, false, false, s, &sc, mk, &mc);
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && rep.horiz_ok && rep.tilt_ok && !rep.return_ok);
	}

	free(s);
	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 9: Negative status gating (all status=0 & only-status=0-moves) ---------- */
static void test_rotation_unreliable_gating(void)
{
	char path[128];
	struct m15m_summary sum;
	struct m15m_sample *s = calloc(1000, sizeof(*s));
	struct m15m_marker mk[16];
	size_t sc = 0, mc = 0;
	struct m15m_rot_opts ropts;
	struct m15m_rotation_report rep;

	const struct pose_spec good_poses[8] = {
		{ "flat_0",     {  30.0f,   0.0f, -38.0f } },
		{ "flat_90",    {   0.0f,  30.0f, -38.0f } },
		{ "flat_180",   { -30.0f,   0.0f, -38.0f } },
		{ "flat_270",   {   0.0f, -30.0f, -38.0f } },
		{ "flat_ret",   {  30.0f,   0.0f, -38.0f } },
		{ "tilt_long",  {  30.0f, -38.0f,   0.0f } },
		{ "tilt_short", { -38.0f,   0.0f,  30.0f } },
		{ "final_ret",  {  30.0f,   0.0f, -38.0f } },
	};

	CHECK(s != NULL);
	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_st0_%d.csv", (int)getpid());
	init_sim_summary(&sum);
	m15m_default_rot_opts(&ropts);

	/* 9A: All status=0 -> FAIL */
	generate_8pose_dataset(good_poses, false, true /* all status=0 */, false, s, &sc, mk, &mc);
	CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
	CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && rep.reliable_samples == 0u && rep.status_counts[0] == sc);

	/* 9B: Only status=0 changes while status=3 stays stuck -> FAIL */
	generate_8pose_dataset(good_poses, false, false, true /* only status=0 moves */, s, &sc, mk, &mc);
	CHECK(m15m_write_csv(path, &sum, s, sc, mk, mc) == 0);
	CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && rep.reliable_samples > 0u && !rep.horiz_ok && !rep.tilt_ok);

	free(s);
	(void)unlink(path);
	g_tests_run++;
}

/* ---------- Group 10: Missing/out-of-order markers, corrupt CSV, backward ts, UNVERIFIED ---------- */
static void test_missing_markers_and_corrupt_csv(void)
{
	char path[128];
	struct m15m_summary sum;
	struct m15m_rot_opts ropts;
	struct m15m_rotation_report rep;

	snprintf(path, sizeof(path), "/tmp/m15_t4b_sim_corrupt_%d.csv", (int)getpid());
	m15m_default_rot_opts(&ropts);

	/* 10A/10B: Missing marker & out-of-order markers -> ANALYSIS_FAIL */
	{
		struct m15m_sample *s = calloc(1000, sizeof(*s));
		struct m15m_marker mk[16];
		size_t sc = 0, mc = 0;
		const struct pose_spec poses[8] = {
			{ "flat_0",     {  30.0f,   0.0f, -38.0f } },
			{ "flat_90",    {   0.0f,  30.0f, -38.0f } },
			{ "flat_180",   { -30.0f,   0.0f, -38.0f } },
			{ "flat_270",   {   0.0f, -30.0f, -38.0f } },
			{ "flat_ret",   {  30.0f,   0.0f, -38.0f } },
			{ "tilt_long",  {  30.0f, -38.0f,   0.0f } },
			{ "tilt_short", { -38.0f,   0.0f,  30.0f } },
			{ "final_ret",  {  30.0f,   0.0f, -38.0f } },
		};
		CHECK(s != NULL);
		init_sim_summary(&sum);
		generate_8pose_dataset(poses, false, false, false, s, &sc, mk, &mc);

		/* Missing final_ret (only 7 markers) -> FAIL */
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, 7u) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.poses_complete);

		/* Out-of-order: swap flat_90 and flat_180 labels -> FAIL */
		snprintf(mk[1].label, sizeof(mk[1].label), "flat_180");
		snprintf(mk[2].label, sizeof(mk[2].label), "flat_90");
		CHECK(m15m_write_csv(path, &sum, s, sc, mk, 8u) == 0);
		CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
		CHECK(!rep.pass && !rep.poses_order_ok);
		free(s);
	}

	/* 10C: Missing axis (data_count=2) or UNRECORDED in data0/data1/data2 -> PARSE_ERROR */
	write_raw_file(path,
		"# m15-ssc-mag csv v1\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,10000000,0.000,1000000000,0.000,3,2,20,10,NA,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,2,2,0,1,10960000,50.000,1050000000,50.000,3,3,UNRECORDED,10,30,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,3,3,0,1,11920000,100.000,1100000000,100.000,3,3,20,NA,30,NA,NA,NA,NA,NA,-\n");
	CHECK(m15m_replay_csv(path, 0, 1u, &sum) == M15M_RC_PARSE_ERROR);
	CHECK(sum.bad_csv_lines == 3u && sum.valid_events == 0u);
	/* 10F: Missing headers -> UNVERIFIED */
	CHECK(sum.ack_state == M15M_META_UNVERIFIED && sum.unit_state == M15M_META_UNVERIFIED);

	/* 10D: Tail nan, numeric in NA slot, status=4, data_count=9 -> PARSE_ERROR */
	write_raw_file(path,
		"# m15-ssc-mag csv v1\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,10000000,0.000,1000000000,0.000,3,6,20,10,30,0,0,nan,NA,NA,-\n"
		"SAMPLE,2,2,0,1,10960000,50.000,1050000000,50.000,3,3,20,10,30,99,NA,NA,NA,NA,-\n"
		"SAMPLE,3,3,0,1,11920000,100.000,1100000000,100.000,4,3,20,10,30,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,4,4,0,1,12880000,150.000,1150000000,150.000,3,9,20,10,30,0,0,0,0,0,-\n");
	CHECK(m15m_replay_csv(path, 0, 1u, &sum) == M15M_RC_PARSE_ERROR);
	CHECK(sum.nonfinite_events == 1u && sum.bad_csv_lines == 3u);

	/* 10E: Backward DSP & host timestamps -> ANALYSIS_FAIL */
	write_raw_file(path,
		"# m15-ssc-mag csv v1\n"
		"row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n"
		"SAMPLE,1,1,0,1,20000000,0.000,1050000000,50.000,3,3,20,10,30,NA,NA,NA,NA,NA,-\n"
		"SAMPLE,2,2,0,1,19990000,-0.521,1040000000,40.000,3,3,20,10,30,NA,NA,NA,NA,NA,-\n");
	CHECK(m15m_replay_csv(path, 0, 1u, &sum) == M15M_RC_ANALYSIS_FAIL);
	CHECK(sum.ts_backward_count == 1u && sum.host_ts_backward_count == 1u);
	CHECK(m15m_analyze_rotation_csv(path, &ropts, &rep) == M15M_RC_ANALYSIS_FAIL);
	CHECK(rep.ts_backward_count == 1u && rep.host_ts_backward_count == 1u);

	(void)unlink(path);
	g_tests_run++;
}

int main(void)
{
	test_wire_encoding();
	test_discovery_and_gate();
	test_timeouts_and_release_strictness();
	test_batch_axes_and_tails();
	test_errors_and_signal_release();
	test_static_baseline_replay();
	test_rotation_tilt_return_pass();
	test_rotation_negative_physics();
	test_rotation_unreliable_gating();
	test_missing_markers_and_corrupt_csv();

	printf("ALL %d M15-SSC-MAG UNIT TEST GROUPS PASSED (SIMULATED DATA)\n", g_tests_run);
	return 0;
}
