/*
 * m15_accel_test.c - Offline deterministic unit tests for m15-ssc-accel
 *
 * ALL sensor inputs here are explicitly synthetic (SIMULATED) data for offline
 * protocol, edge-case, cancellation, CSV round-trip, and six-face validation.
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_accel_core.h"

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

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)(v & 0xffffffffu));
	put32(p + 4, (uint32_t)(v >> 32));
}

struct tpb {
	uint8_t *buf;
	size_t cap;
	size_t len;
};

static void tpb_init(struct tpb *w, uint8_t *buf, size_t cap)
{
	w->buf = buf;
	w->cap = cap;
	w->len = 0;
}

static void tpb_bytes(struct tpb *w, const void *src, size_t n)
{
	CHECK(n <= w->cap - w->len);
	memcpy(w->buf + w->len, src, n);
	w->len += n;
}

static void tpb_varint(struct tpb *w, uint64_t v)
{
	uint8_t tmp[10];
	size_t n = 0;

	do {
		uint8_t b = (uint8_t)(v & 0x7fu);
		v >>= 7;
		if (v)
			b |= 0x80u;
		tmp[n++] = b;
	} while (v);
	tpb_bytes(w, tmp, n);
}

static void tpb_tag(struct tpb *w, uint32_t f, uint32_t wt)
{
	tpb_varint(w, ((uint64_t)f << 3) | wt);
}

static void tpb_len(struct tpb *w, uint32_t f, const void *d, size_t n)
{
	tpb_tag(w, f, 2u);
	tpb_varint(w, n);
	tpb_bytes(w, d, n);
}

static void tpb_f32(struct tpb *w, uint32_t f, uint32_t v)
{
	uint8_t b[4];
	tpb_tag(w, f, 5u);
	put32(b, v);
	tpb_bytes(w, b, 4);
}

static void tpb_flt(struct tpb *w, uint32_t f, float v)
{
	uint32_t r = 0;
	memcpy(&r, &v, sizeof(r));
	tpb_f32(w, f, r);
}

static void tpb_f64(struct tpb *w, uint32_t f, uint64_t v)
{
	uint8_t b[8];
	tpb_tag(w, f, 1u);
	put64(b, v);
	tpb_bytes(w, b, 8);
}

/* ---------- Mock QRTR transport ---------- */

struct mock_rx {
	int64_t at_ns;
	struct m15_qrtr_sockaddr src;
	uint8_t *data;
	size_t len;
	int trigger_sig; /* Optional: raise stop_flag after delivering this packet */
};

struct mock_tx {
	struct m15_qrtr_sockaddr dst;
	uint8_t data[1536];
	size_t len;
};

struct mock_tr {
	int64_t now_ns;
	struct mock_rx rx[64];
	size_t rx_n;
	size_t rx_i;
	struct mock_tx tx[32];
	size_t tx_n;
	bool closed;
	volatile sig_atomic_t *sig_flag;
};

static void mock_free(struct mock_tr *m)
{
	size_t i;
	for (i = 0; i < m->rx_n; i++) {
		free(m->rx[i].data);
		m->rx[i].data = NULL;
	}
}

static int mock_send(void *vc, const struct m15_qrtr_sockaddr *dst,
		     const uint8_t *buf, size_t len)
{
	struct mock_tr *m = vc;
	struct mock_tx *t;

	CHECK(m->tx_n < 32u && len <= sizeof(t->data));
	t = &m->tx[m->tx_n++];
	t->dst = *dst;
	memcpy(t->data, buf, len);
	t->len = len;
	return 0;
}

static ssize_t mock_recv(void *vc, struct m15_qrtr_sockaddr *src,
			 uint8_t *buf, size_t cap, int timeout_ms)
{
	struct mock_tr *m = vc;
	int64_t tmo_ns = (int64_t)timeout_ms * 1000000LL;

	if (m->rx_i < m->rx_n) {
		struct mock_rx *p = &m->rx[m->rx_i];
		int64_t need = p->at_ns - m->now_ns;

		if (need <= tmo_ns) {
			if (p->at_ns > m->now_ns)
				m->now_ns = p->at_ns;
			CHECK(p->len <= cap);
			*src = p->src;
			memcpy(buf, p->data, p->len);
			if (p->trigger_sig && m->sig_flag)
				*m->sig_flag = p->trigger_sig;
			m->rx_i++;
			return (ssize_t)p->len;
		}
	}
	m->now_ns += tmo_ns;
	return 0;
}

static int64_t mock_now_ns(void *vc)
{
	return ((struct mock_tr *)vc)->now_ns;
}

static void mock_close(void *vc)
{
	((struct mock_tr *)vc)->closed = true;
}

static void mock_bind(struct mock_tr *m, struct m15_accel_transport *tr)
{
	memset(m, 0, sizeof(*m));
	memset(tr, 0, sizeof(*tr));
	tr->ctx = m;
	tr->local_node = 1u;
	tr->local_port = 100u;
	tr->tick_hz = 19200000ULL;
	tr->tick_hz_source = "SIMULATED_19200000";
	tr->send_pkt = mock_send;
	tr->recv_pkt = mock_recv;
	tr->now_ns = mock_now_ns;
	tr->close_fn = mock_close;
}

static void push_rx(struct mock_tr *m, int64_t at_ms, uint32_t node, uint32_t port,
		    const uint8_t *data, size_t len, int sig)
{
	struct mock_rx *p;

	CHECK(m->rx_n < 64u);
	p = &m->rx[m->rx_n++];
	p->at_ns = at_ms * 1000000LL;
	p->src.sq_family = AF_QIPCRTR;
	p->src.sq_node = node;
	p->src.sq_port = port;
	p->data = malloc(len);
	CHECK(p->data != NULL);
	memcpy(p->data, data, len);
	p->len = len;
	p->trigger_sig = sig;
}

static void push_new_srv(struct mock_tr *m, int64_t at_ms, uint32_t node, uint32_t port)
{
	uint8_t c[M15_QRTR_CTRL_PKT_SIZE];
	m15_build_qrtr_ctrl(c, M15_QRTR_CMD_NEW_SERVER, M15_SNS_CLIENT_SVC_ID,
			    M15_SNS_CLIENT_SVC_VER, node, port);
	push_rx(m, at_ms, 1u, M15_QRTR_PORT_CTRL, c, sizeof(c), 0);
}

static void push_del_srv(struct mock_tr *m, int64_t at_ms, uint32_t node, uint32_t port)
{
	uint8_t c[M15_QRTR_CTRL_PKT_SIZE];
	m15_build_qrtr_ctrl(c, M15_QRTR_CMD_DEL_SERVER, M15_SNS_CLIENT_SVC_ID,
			    M15_SNS_CLIENT_SVC_VER, node, port);
	push_rx(m, at_ms, 1u, M15_QRTR_PORT_CTRL, c, sizeof(c), 0);
}

static void push_resp(struct mock_tr *m, int64_t at_ms, uint32_t node, uint32_t port,
		      uint16_t txn, uint16_t qres, uint16_t qerr,
		      uint64_t cid, uint32_t sns_res)
{
	uint8_t b[64];
	size_t o = M15_QMI_HDR_SIZE;

	b[o++] = 0x02u; put16(b + o, 4u); o += 2; put16(b + o, qres); o += 2; put16(b + o, qerr); o += 2;
	b[o++] = 0x10u; put16(b + o, 8u); o += 2; put64(b + o, cid); o += 8;
	b[o++] = 0x11u; put16(b + o, 4u); o += 2; put32(b + o, sns_res); o += 4;
	b[0] = M15_QMI_TYPE_RESPONSE;
	put16(b + 1, txn);
	put16(b + 3, M15_SNS_CLIENT_RESP_V01);
	put16(b + 5, (uint16_t)(o - M15_QMI_HDR_SIZE));
	push_rx(m, at_ms, node, port, b, o, 0);
}

static void push_ind(struct mock_tr *m, int64_t at_ms, uint32_t node, uint32_t port,
		     uint16_t mid, uint64_t cid, const uint8_t *pb, size_t pb_len, int sig)
{
	size_t tot = M15_QMI_HDR_SIZE + 11u + 5u + pb_len;
	uint8_t *b = malloc(tot);
	size_t o = M15_QMI_HDR_SIZE;

	CHECK(b != NULL);
	b[o++] = 0x01u; put16(b + o, 8u); o += 2; put64(b + o, cid); o += 8;
	b[o++] = 0x02u; put16(b + o, (uint16_t)(2u + pb_len)); o += 2;
	put16(b + o, (uint16_t)pb_len); o += 2;
	memcpy(b + o, pb, pb_len); o += pb_len;
	b[0] = M15_QMI_TYPE_INDICATION;
	put16(b + 1, 0u);
	put16(b + 3, mid);
	put16(b + 5, (uint16_t)(o - M15_QMI_HDR_SIZE));
	push_rx(m, at_ms, node, port, b, o, sig);
	free(b);
}

static void add_ev_entry(struct tpb *outer, uint32_t msg_id, uint64_t ts,
			 const uint8_t *pl, size_t pl_len)
{
	uint8_t *eb = malloc(pl_len + 64u);
	struct tpb w;

	CHECK(eb != NULL);
	tpb_init(&w, eb, pl_len + 64u);
	tpb_f32(&w, 1u, msg_id);
	tpb_f64(&w, 2u, ts);
	tpb_len(&w, 3u, pl, pl_len);
	tpb_len(outer, 2u, eb, w.len);
	free(eb);
}

static void begin_client_ev(struct tpb *outer, const struct m15_suid *suid)
{
	uint8_t sb[32];
	struct tpb sw;

	tpb_init(&sw, sb, sizeof(sb));
	tpb_f64(&sw, 1u, suid->low);
	tpb_f64(&sw, 2u, suid->high);
	tpb_len(outer, 1u, sb, sw.len);
}

static size_t build_sensor_ev_pl(const float *vals, size_t n, uint8_t status,
				 bool packed, uint8_t *out, size_t cap)
{
	struct tpb w;
	size_t i;

	tpb_init(&w, out, cap);
	if (packed) {
		uint8_t raw[32];
		CHECK(n * 4u <= sizeof(raw));
		for (i = 0; i < n; i++) {
			uint32_t u = 0;
			memcpy(&u, &vals[i], 4);
			put32(raw + i * 4u, u);
		}
		tpb_len(&w, 1u, raw, n * 4u);
	} else {
		for (i = 0; i < n; i++)
			tpb_flt(&w, 1u, vals[i]);
	}
	tpb_tag(&w, 2u, 0u);
	tpb_varint(&w, status);
	return w.len;
}

static void add_attr_str_nul(struct tpb *ev, int32_t id, const char *s, bool trailing_nul)
{
	uint8_t db[128], vb[160], ab[192];
	struct tpb w;
	size_t n = strlen(s) + (trailing_nul ? 1u : 0u);

	tpb_init(&w, db, sizeof(db));
	tpb_len(&w, 2u, s, n);
	size_t dl = w.len;
	tpb_init(&w, vb, sizeof(vb));
	tpb_len(&w, 1u, db, dl);
	size_t vl = w.len;
	tpb_init(&w, ab, sizeof(ab));
	tpb_tag(&w, 1u, 0u); tpb_varint(&w, (uint32_t)id);
	tpb_len(&w, 2u, vb, vl);
	tpb_len(ev, 1u, ab, w.len);
}

static void add_attr_bool(struct tpb *ev, int32_t id, bool b)
{
	uint8_t db[16], vb[32], ab[48];
	struct tpb w;

	tpb_init(&w, db, sizeof(db));
	tpb_tag(&w, 5u, 0u); tpb_varint(&w, b ? 1u : 0u);
	size_t dl = w.len;
	tpb_init(&w, vb, sizeof(vb));
	tpb_len(&w, 1u, db, dl);
	size_t vl = w.len;
	tpb_init(&w, ab, sizeof(ab));
	tpb_tag(&w, 1u, 0u); tpb_varint(&w, (uint32_t)id);
	tpb_len(&w, 2u, vb, vl);
	tpb_len(ev, 1u, ab, w.len);
}

static void add_attr_rates(struct tpb *ev, const float *rates, size_t n)
{
	uint8_t vb[128], ab[160];
	struct tpb w;
	size_t i;

	tpb_init(&w, vb, sizeof(vb));
	for (i = 0; i < n; i++) {
		uint8_t db[16];
		struct tpb dw;
		tpb_init(&dw, db, sizeof(db));
		tpb_flt(&dw, 3u, rates[i]);
		tpb_len(&w, 1u, db, dw.len);
	}
	size_t vl = w.len;
	tpb_init(&w, ab, sizeof(ab));
	tpb_tag(&w, 1u, 0u); tpb_varint(&w, 6u);
	tpb_len(&w, 2u, vb, vl);
	tpb_len(ev, 1u, ab, w.len);
}

/* ---------- Test 1: Wire encoding ---------- */

static void test_wire_encoding(void)
{
	struct m15_suid s = { .high = 0x424d9ff8d50e42b6ULL, .low = 0xe8118510b84e37ceULL };
	uint8_t pb[256], qmi[320];
	size_t pb_len = 0, qmi_len = 0;
	/* 25.0f IEEE-754 LE = 0x41c80000 -> 0d 00 00 c8 41 */
	const uint8_t needle_25hz[] = { 0x0d, 0x00, 0x00, 0xc8, 0x41 };
	/* msg_id=513 (0x201) fixed32 tag 0x15 -> 15 01 02 00 00 */
	const uint8_t needle_cfg_id[] = { 0x15, 0x01, 0x02, 0x00, 0x00 };
	/* msg_id=10 (0x0a) fixed32 tag 0x15 -> 15 0a 00 00 00 */
	const uint8_t needle_dis_id[] = { 0x15, 0x0a, 0x00, 0x00, 0x00 };
	bool found_25 = false, found_cfg = false, found_dis = false;
	size_t i;

	CHECK(m15_encode_sensor_config_pb(&s, 25.0f, pb, sizeof(pb), &pb_len) == 0);
	for (i = 0; i + 5u <= pb_len; i++) {
		if (memcmp(pb + i, needle_25hz, 5u) == 0)
			found_25 = true;
		if (memcmp(pb + i, needle_cfg_id, 5u) == 0)
			found_cfg = true;
	}
	CHECK(found_25 && found_cfg);

	CHECK(m15_encode_disable_req_pb(&s, pb, sizeof(pb), &pb_len) == 0);
	for (i = 0; i + 5u <= pb_len; i++) {
		if (memcmp(pb + i, needle_dis_id, 5u) == 0)
			found_dis = true;
	}
	CHECK(found_dis);

	CHECK(m15_build_qmi_client_req(2u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) == 0);
	CHECK(qmi[0] == M15_QMI_TYPE_REQUEST && qmi[1] == 2u && qmi[2] == 0u);
	g_tests_run++;
}

/* ---------- Test 2: Dynamic discovery & target mismatch gating ---------- */

static void test_discovery_and_target_verification(void)
{
	struct m15_suid acc = { .high = 0x424d9ff8d50e42b6ULL, .low = 0xe8118510b84e37ceULL };
	struct m15_suid lk = { .low = M15_SUID_LOOKUP_LOW, .high = M15_SUID_LOOKUP_HIGH };
	struct mock_tr m1, m2;
	struct m15_accel_transport tr1, tr2;
	struct m15_endpoint ep;
	struct m15_accel_target tgt;
	float rates_ok[3] = { 12.5f, 25.0f, 50.0f };
	float rates_no25[2] = { 12.5f, 50.0f };
	uint8_t pl[512], out[768];
	struct tpb w, ow;

	/* Case A: valid BOSCH bma4xy (with trailing NUL bytes matching R5 real device!) */
	mock_bind(&m1, &tr1);
	push_new_srv(&m1, 2, 5u, 13u);
	push_resp(&m1, 4, 5u, 13u, 1u, 0, 0, 0x10ULL, 0);
	tpb_init(&w, pl, sizeof(pl));
	tpb_len(&w, 1u, "accel", 5u);
	{
		uint8_t sb[32]; struct tpb sw;
		tpb_init(&sw, sb, sizeof(sb));
		tpb_f64(&sw, 1u, acc.low); tpb_f64(&sw, 2u, acc.high);
		tpb_len(&w, 2u, sb, sw.len);
	}
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &lk);
	add_ev_entry(&ow, M15_SNS_SUID_MSGID_EVENT, 1000ULL, pl, w.len);
	push_ind(&m1, 6, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x10ULL, out, ow.len, 0);

	mock_bind(&m2, &tr2);
	push_new_srv(&m2, 2, 5u, 13u);
	push_resp(&m2, 4, 5u, 13u, 1u, 0, 0, 0x11ULL, 0);
	tpb_init(&w, pl, sizeof(pl));
	add_attr_str_nul(&w, 0, "bma4xy", true);
	add_attr_str_nul(&w, 1, "BOSCH", true);
	add_attr_str_nul(&w, 2, "accel", true);
	add_attr_bool(&w, 3, true);
	add_attr_bool(&w, 21, true);
	add_attr_rates(&w, rates_ok, 3u);
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &acc);
	add_ev_entry(&ow, M15_SNS_STD_MSGID_ATTR_EVENT, 2000ULL, pl, w.len);
	push_ind(&m2, 7, 5u, 13u, M15_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x11ULL, out, ow.len, 0);

	CHECK(m15_discover_and_verify_accel(&tr1, &tr2, 1000, false, &ep, &tgt) == M15_RC_OK);
	CHECK(strcmp(tgt.name, "bma4xy") == 0 && strcmp(tgt.vendor, "BOSCH") == 0);
	CHECK(tgt.available && tgt.physical_sensor && tgt.supports_25hz);
	mock_free(&m1); mock_free(&m2);

	/* Case B: missing 25 Hz -> TARGET_MISMATCH */
	mock_bind(&m1, &tr1);
	push_new_srv(&m1, 2, 5u, 13u);
	push_resp(&m1, 4, 5u, 13u, 1u, 0, 0, 0x10ULL, 0);
	tpb_init(&w, pl, sizeof(pl));
	tpb_len(&w, 1u, "accel", 5u);
	{
		uint8_t sb[32]; struct tpb sw;
		tpb_init(&sw, sb, sizeof(sb));
		tpb_f64(&sw, 1u, acc.low); tpb_f64(&sw, 2u, acc.high);
		tpb_len(&w, 2u, sb, sw.len);
	}
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &lk);
	add_ev_entry(&ow, M15_SNS_SUID_MSGID_EVENT, 1000ULL, pl, w.len);
	push_ind(&m1, 6, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x10ULL, out, ow.len, 0);

	mock_bind(&m2, &tr2);
	push_new_srv(&m2, 2, 5u, 13u);
	push_resp(&m2, 4, 5u, 13u, 1u, 0, 0, 0x11ULL, 0);
	tpb_init(&w, pl, sizeof(pl));
	add_attr_str_nul(&w, 0, "bma4xy", true);
	add_attr_str_nul(&w, 1, "BOSCH", true);
	add_attr_str_nul(&w, 2, "accel", true);
	add_attr_bool(&w, 3, true);
	add_attr_bool(&w, 21, true);
	add_attr_rates(&w, rates_no25, 2u);
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &acc);
	add_ev_entry(&ow, M15_SNS_STD_MSGID_ATTR_EVENT, 2000ULL, pl, w.len);
	push_ind(&m2, 7, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x11ULL, out, ow.len, 0);

	CHECK(m15_discover_and_verify_accel(&tr1, &tr2, 1000, false, &ep, &tgt) == M15_RC_TARGET_MISMATCH);
	mock_free(&m1); mock_free(&m2);

	/* Case C: non-unique SUID (2 SUIDs) -> TARGET_MISMATCH */
	mock_bind(&m1, &tr1);
	mock_bind(&m2, &tr2);
	push_new_srv(&m1, 2, 5u, 13u);
	push_resp(&m1, 4, 5u, 13u, 1u, 0, 0, 0x10ULL, 0);
	tpb_init(&w, pl, sizeof(pl));
	tpb_len(&w, 1u, "accel", 5u);
	for (int k = 0; k < 2; k++) {
		uint8_t sb[32]; struct tpb sw;
		tpb_init(&sw, sb, sizeof(sb));
		tpb_f64(&sw, 1u, acc.low + (uint64_t)k); tpb_f64(&sw, 2u, acc.high);
		tpb_len(&w, 2u, sb, sw.len);
	}
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &lk);
	add_ev_entry(&ow, M15_SNS_SUID_MSGID_EVENT, 1000ULL, pl, w.len);
	push_ind(&m1, 6, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x10ULL, out, ow.len, 0);
	CHECK(m15_discover_and_verify_accel(&tr1, &tr2, 1000, false, &ep, &tgt) == M15_RC_TARGET_MISMATCH);
	mock_free(&m1); mock_free(&m2);
	g_tests_run++;
}

/* ---------- Test 3: Batched events, packed/unpacked, bad len, NaN, out-of-order, missed ---------- */

static void test_batched_anomalies_and_stats(void)
{
	struct m15_accel_target tgt;
	struct mock_tr m;
	struct m15_accel_transport tr;
	struct m15_capture_opts opts = {
		.rate_hz = 25.0f,
		.duration_ms = 500,
		.max_samples = 100u,
		.lookup_timeout_ms = 500,
		.first_timeout_ms = 500,
		.idle_timeout_ms = 500,
		.disable_timeout_ms = 300,
		.drain_ms = 50,
	};
	struct m15_accel_sample samples[100];
	struct m15_accel_summary sum;
	size_t count = 0;
	uint8_t pl[128], pcfg[128], out[2048];
	struct tpb w, ow;
	const uint64_t dt40 = 19200ULL * 40ULL; /* 40 ms @ 19.2 MHz */

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = 0x424d9ff8d50e42b6ULL;
	tgt.suid.low = 0xe8118510b84e37ceULL;
	snprintf(tgt.name, sizeof(tgt.name), "bma4xy");
	snprintf(tgt.vendor, sizeof(tgt.vendor), "BOSCH");

	mock_bind(&m, &tr);
	push_new_srv(&m, 5, 5u, 13u);
	push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x77ULL, 0);

	/* Batch 1 (delivered at host t=120ms): PHYS_CFG + 3 packed valid + 1 bad_len(2) + 1 NaN */
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &tgt.suid);
	{
		tpb_init(&w, pcfg, sizeof(pcfg));
		tpb_flt(&w, 1u, 25.0f);
		tpb_tag(&w, 2u, 0u); tpb_varint(&w, 1u);
		tpb_flt(&w, 3u, -16.0f); tpb_flt(&w, 3u, 16.0f);
		tpb_flt(&w, 4u, 0.488f);
		tpb_len(&w, 5u, "NORMAL", 7u);
		tpb_tag(&w, 8u, 0u); tpb_varint(&w, 1u);
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT, 1000000ULL, pcfg, w.len);
	}
	{
		float v1[3] = { 0.0f, 0.0f, 9.81f };
		float v2[3] = { 0.01f, -0.01f, 9.80f };
		float v3[3] = { -0.01f, 0.01f, 9.82f };
		float vbad[2] = { 1.0f, 2.0f };
		float vnan[3] = { NAN, 0.0f, 9.8f };
		size_t l;

		l = build_sensor_ev_pl(v1, 3, 3, true, pl, sizeof(pl));
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL, pl, l);
		l = build_sensor_ev_pl(v2, 3, 3, true, pl, sizeof(pl));
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40, pl, l);
		l = build_sensor_ev_pl(vbad, 2, 3, true, pl, sizeof(pl));
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40 * 2, pl, l);
		l = build_sensor_ev_pl(vnan, 3, 3, true, pl, sizeof(pl));
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40 * 3, pl, l);
		/* 120 ms jump = 2 missed frames */
		l = build_sensor_ev_pl(v3, 3, 2, false, pl, sizeof(pl)); /* unpacked! */
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40 * 4, pl, l);
	}
	push_ind(&m, 120, 5u, 13u, M15_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x77ULL, out, ow.len, 0);

	/* Batch 2 (t=240ms): duplicate timestamp + backward timestamp + unrelated msg_id */
	tpb_init(&ow, out, sizeof(out));
	begin_client_ev(&ow, &tgt.suid);
	{
		float v4[3] = { 0.0f, 0.0f, 9.81f };
		size_t l = build_sensor_ev_pl(v4, 3, 3, true, pl, sizeof(pl));
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40 * 4, pl, l); /* dup */
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 1000000ULL + dt40 * 3, pl, l); /* backward */
		add_ev_entry(&ow, 9999u, 1000000ULL + dt40 * 5, (const uint8_t *)"x", 1u);       /* unrelated */
	}
	push_ind(&m, 240, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x77ULL, out, ow.len, 0);

	/* Disable ACK arrives at t=520ms after 500ms duration finishes */
	push_resp(&m, 520, 5u, 13u, 2u, 0, 0, 0x77ULL, 0);

	CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_OK);
	CHECK(count == 5u);
	CHECK(sum.phys_cfg.received && fabsf(sum.phys_cfg.sample_rate - 25.0f) < 1e-3f);
	CHECK(strcmp(sum.phys_cfg.op_mode, "NORMAL") == 0);
	CHECK(sum.bad_len_events == 1u);
	CHECK(sum.nonfinite_events == 1u);
	CHECK(sum.ignored_events == 1u);
	CHECK(sum.ts_duplicate_count == 1u);
	CHECK(sum.ts_backward_count == 1u);
	CHECK(sum.est_missed_frames == 2u);
	CHECK(sum.qmi_batches == 2u);
	CHECK(samples[0].host_mono_ns == samples[1].host_mono_ns); /* Same batch delivery time */
	CHECK(samples[1].dsp_ts_ticks > samples[0].dsp_ts_ticks);  /* Distinct DSP sample timestamps */
	CHECK(sum.release.disable_attempted && sum.release.disable_got_resp);
	CHECK(sum.release.disable_qmi_res == 0 && sum.release.disable_sns_res == 0);
	CHECK(sum.release.post_disable_trailing_events == 0u);
	CHECK(sum.release.del_lookup_sent);
	mock_free(&m);
	g_tests_run++;
}

/* ---------- Test 4: Timeouts (ACK-only, idle), Error event, DEL_SERVER, SIGINT cancellation ---------- */

static void test_timeouts_errors_and_signal_cancel(void)
{
	struct m15_accel_target tgt;
	struct mock_tr m;
	struct m15_accel_transport tr;
	struct m15_accel_sample samples[32];
	struct m15_accel_summary sum;
	size_t count = 0;
	uint8_t pl[64], out[256];
	struct tpb ow;

	memset(&tgt, 0, sizeof(tgt));
	tgt.suid.high = 0x1111ULL;
	tgt.suid.low = 0x2222ULL;

	/* 4A: ACK-only first-frame timeout -> TIMEOUT (never PASS!) */
	{
		struct m15_capture_opts opts = {
			.rate_hz = 25.0f, .duration_ms = 2000, .max_samples = 32u,
			.lookup_timeout_ms = 500, .first_timeout_ms = 300,
			.idle_timeout_ms = 300, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		mock_bind(&m, &tr);
		push_new_srv(&m, 5, 5u, 13u);
		push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x80ULL, 0);
		push_resp(&m, 330, 5u, 13u, 2u, 0, 0, 0x80ULL, 0);
		CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_TIMEOUT);
		CHECK(sum.got_config_resp && count == 0u && sum.release.disable_got_resp);
		mock_free(&m);
	}

	/* 4B: Mid-stream idle timeout -> TIMEOUT */
	{
		struct m15_capture_opts opts = {
			.rate_hz = 25.0f, .duration_ms = 5000, .max_samples = 32u,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500,
			.idle_timeout_ms = 250, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		float v[3] = { 0.0f, 0.0f, 9.8f };
		size_t l = build_sensor_ev_pl(v, 3, 3, true, pl, sizeof(pl));

		mock_bind(&m, &tr);
		push_new_srv(&m, 5, 5u, 13u);
		push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x81ULL, 0);
		tpb_init(&ow, out, sizeof(out));
		begin_client_ev(&ow, &tgt.suid);
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 500000ULL, pl, l);
		push_ind(&m, 50, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x81ULL, out, ow.len, 0);
		push_resp(&m, 320, 5u, 13u, 2u, 0, 0, 0x81ULL, 0);
		CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_TIMEOUT);
		CHECK(count == 1u && sum.idle_timed_out && sum.release.disable_got_resp);
		mock_free(&m);
	}

	/* 4C: Stream ERROR_EVENT (130) -> REMOTE_REJECT + disable */
	{
		struct m15_capture_opts opts = {
			.rate_hz = 25.0f, .duration_ms = 2000, .max_samples = 32u,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500,
			.idle_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		const uint8_t err_pl[2] = { 0x08, 0x06 };

		mock_bind(&m, &tr);
		push_new_srv(&m, 5, 5u, 13u);
		push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x82ULL, 0);
		tpb_init(&ow, out, sizeof(out));
		begin_client_ev(&ow, &tgt.suid);
		add_ev_entry(&ow, M15_SNS_STD_MSGID_ERROR_EVENT, 600000ULL, err_pl, 2u);
		push_ind(&m, 30, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x82ULL, out, ow.len, 0);
		push_resp(&m, 40, 5u, 13u, 2u, 0, 0, 0x82ULL, 0);
		CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_REMOTE_REJECT);
		CHECK(sum.got_error_event && sum.error_code == 6u && sum.release.disable_got_resp);
		mock_free(&m);
	}

	/* 4D: DEL_SERVER mid-stream -> NO_SERVICE */
	{
		struct m15_capture_opts opts = {
			.rate_hz = 25.0f, .duration_ms = 2000, .max_samples = 32u,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500,
			.idle_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
		};
		mock_bind(&m, &tr);
		push_new_srv(&m, 5, 5u, 13u);
		push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x83ULL, 0);
		push_del_srv(&m, 25, 5u, 13u);
		CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_NO_SERVICE);
		CHECK(sum.del_server_seen && sum.release.del_lookup_sent);
		mock_free(&m);
	}

	/* 4E: SIGINT mid-stream -> clean DISABLE_REQ + ACK + drain + DEL_LOOKUP + INTERRUPTED */
	{
		volatile sig_atomic_t sig_flag = 0;
		struct m15_capture_opts opts = {
			.rate_hz = 25.0f, .duration_ms = 10000, .max_samples = 32u,
			.lookup_timeout_ms = 500, .first_timeout_ms = 500,
			.idle_timeout_ms = 500, .disable_timeout_ms = 200, .drain_ms = 50,
			.stop_flag = &sig_flag,
		};
		float v[3] = { 0.0f, 0.0f, 9.81f };
		size_t l = build_sensor_ev_pl(v, 3, 3, true, pl, sizeof(pl));

		mock_bind(&m, &tr);
		m.sig_flag = &sig_flag;
		push_new_srv(&m, 5, 5u, 13u);
		push_resp(&m, 10, 5u, 13u, 1u, 0, 0, 0x84ULL, 0);
		tpb_init(&ow, out, sizeof(out));
		begin_client_ev(&ow, &tgt.suid);
		add_ev_entry(&ow, M15_SNS_STD_SENSOR_MSGID_EVENT, 700000ULL, pl, l);
		/* Deliver sample and immediately simulate SIGINT */
		push_ind(&m, 40, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x84ULL, out, ow.len, SIGINT);
		/* Disable ACK + 1 trailing in-flight event during drain */
		push_resp(&m, 50, 5u, 13u, 2u, 0, 0, 0x84ULL, 0);
		push_ind(&m, 60, 5u, 13u, M15_SNS_CLIENT_REPORT_IND_V01, 0x84ULL, out, ow.len, 0);

		CHECK(m15_capture_accel_stream(&tr, &tgt, &opts, samples, &count, &sum) == M15_RC_INTERRUPTED);
		CHECK(count == 1u);
		CHECK(sum.release.stop_signal == SIGINT);
		CHECK(sum.release.disable_attempted && sum.release.disable_got_resp);
		CHECK(sum.release.post_disable_trailing_events == 1u);
		CHECK(sum.release.del_lookup_sent);
		mock_free(&m);
	}
	g_tests_run++;
}

/* ---------- Test 5: CSV round-trip & 6-face orientation analysis (SIMULATED data) ---------- */

static void write_sim_face_csv(const char *path, float gx, float gy, float gz,
			       int total_ms, bool add_edge_jitter)
{
	const uint64_t tick_hz = 19200000ULL;
	const int step_ms = 40;
	size_t n = (size_t)(total_ms / step_ms) + 1u;
	struct m15_accel_sample *s = calloc(n, sizeof(*s));
	struct m15_accel_summary sum;
	size_t i;

	CHECK(s != NULL);
	memset(&sum, 0, sizeof(sum));
	snprintf(sum.source_label, sizeof(sum.source_label), "SIMULATED");
	snprintf(sum.target.name, sizeof(sum.target.name), "bma4xy");
	snprintf(sum.target.vendor, sizeof(sum.target.vendor), "BOSCH");
	sum.requested_rate_hz = 25.0f;
	sum.tick_hz = tick_hz;
	sum.tick_hz_source = "SIMULATED_19200000";

	for (i = 0; i < n; i++) {
		int t_ms = (int)i * step_ms;
		bool edge = add_edge_jitter && (t_ms < 400 || t_ms > total_ms - 400);

		s[i].sample_idx = (uint32_t)i;
		s[i].batch_seq = (uint32_t)(i + 1u);
		s[i].batch_idx = 0u;
		s[i].batch_len = 1u;
		s[i].dsp_ts_ticks = 10000000ULL + (uint64_t)t_ms * (tick_hz / 1000ULL);
		s[i].host_mono_ns = 1000000000LL + (int64_t)t_ms * 1000000LL;
		s[i].status = 3u;
		if (edge) {
			/* Transition handling jitter that --trim-ms 500 must cleanly discard */
			s[i].ax = 4.0f;
			s[i].ay = -5.0f;
			s[i].az = 2.0f;
		} else {
			s[i].ax = gx;
			s[i].ay = gy;
			s[i].az = gz;
		}
	}

	CHECK(m15_write_csv(path, &sum, s, n) == 0);
	free(s);
}

static void test_csv_replay_and_sixface_simulated(void)
{
	char paths[6][128];
	const char *ptrs[6];
	struct m15_sixface_report rep;
	struct m15_accel_sample rbuf[512];
	struct m15_accel_summary rsum;
	size_t rcnt = 0;
	uint64_t rtick = 0;
	char rsrc[32];
	int i;

	for (i = 0; i < 6; i++) {
		snprintf(paths[i], sizeof(paths[i]), "/tmp/m15_t2_sim_face_%d_%d.csv",
			 (int)getpid(), i);
		ptrs[i] = paths[i];
	}

	/* 6 simulated faces: 6500 ms each with 400 ms transition jitter at both ends -> 5500 ms clean after 500 ms trim */
	write_sim_face_csv(paths[0], 0.05f, -0.04f, +9.81f, 6500, true); /* up: +Z */
	write_sim_face_csv(paths[1], -0.05f, 0.03f, -9.80f, 6500, true); /* down: -Z */
	write_sim_face_csv(paths[2], +9.79f, 0.02f, -0.01f, 6500, true); /* left: +X */
	write_sim_face_csv(paths[3], -9.82f, -0.02f, 0.03f, 6500, true); /* right: -X */
	write_sim_face_csv(paths[4], 0.01f, +9.80f, 0.04f, 6500, true);  /* top: +Y */
	write_sim_face_csv(paths[5], -0.02f, -9.81f, -0.03f, 6500, true);/* bottom: -Y */

	/* Replay CSV check */
	CHECK(m15_read_csv(paths[0], rbuf, 512u, &rcnt, &rtick, rsrc, sizeof(rsrc)) == 0);
	CHECK(rcnt > 150u && rtick == 19200000ULL && strcmp(rsrc, "SIMULATED") == 0);
	memset(&rsum, 0, sizeof(rsum));
	m15_compute_summary(rbuf, rcnt, rbuf[0].host_mono_ns, rtick, "CSV_HEADER", 25.0f, &rsum);
	CHECK(fabs(rsum.effective_dsp_hz - 25.0) < 0.1);
	CHECK(rsum.ts_backward_count == 0u && rsum.ts_duplicate_count == 0u);

	/* 6-face PASS check */
	CHECK(m15_analyze_sixface(ptrs, 500, 5000, 0, &rep) == M15_RC_OK);
	CHECK(rep.pass && rep.pair_up_down_ok && rep.pair_left_right_ok &&
	      rep.pair_top_bottom_ok && rep.axes_orthogonal_ok);

	/* Negative test 1: same-sign pair (down has +Z instead of -Z) -> FAIL */
	write_sim_face_csv(paths[1], 0.0f, 0.0f, +9.80f, 6500, false);
	CHECK(m15_analyze_sixface(ptrs, 500, 5000, 0, &rep) == M15_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && !rep.pair_up_down_ok);

	/* Negative test 2: wrong unit (~1.0 g instead of ~9.8 m/s^2) -> FAIL */
	write_sim_face_csv(paths[1], 0.0f, 0.0f, -1.0f, 6500, false);
	CHECK(m15_analyze_sixface(ptrs, 500, 5000, 0, &rep) == M15_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && !rep.faces[1].valid);

	/* Negative test 3: non-orthogonal duplicate axis (top/bottom also Z) -> FAIL */
	write_sim_face_csv(paths[1], 0.0f, 0.0f, -9.80f, 6500, false);
	write_sim_face_csv(paths[4], 0.0f, 0.0f, +9.80f, 6500, false);
	write_sim_face_csv(paths[5], 0.0f, 0.0f, -9.80f, 6500, false);
	CHECK(m15_analyze_sixface(ptrs, 500, 5000, 0, &rep) == M15_RC_ANALYSIS_FAIL);
	CHECK(!rep.pass && !rep.axes_orthogonal_ok);

	for (i = 0; i < 6; i++)
		(void)unlink(paths[i]);
	g_tests_run++;
}

int main(void)
{
	test_wire_encoding();
	test_discovery_and_target_verification();
	test_batched_anomalies_and_stats();
	test_timeouts_errors_and_signal_cancel();
	test_csv_replay_and_sixface_simulated();

	printf("ALL %d M15-SSC-ACCEL UNIT TEST GROUPS PASSED (SIMULATED DATA)\n", g_tests_run);
	return 0;
}
