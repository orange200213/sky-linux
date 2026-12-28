/*
 * m15_ssc_discovery_test.c - Offline deterministic unit tests for m15-ssc-discovery
 *
 * Covers:
 *   1. Wire encoding checks (sns_suid_req default_only/register_updates, sns_std_attr_req)
 *   2. Non-empty SUID discovery + DEL_LOOKUP cleanup
 *   3. Valid empty SUID list (rc=7, never PASS)
 *   4. Delayed SUID appearance under register_updates=true (initial empty -> later non-empty)
 *   5. Pre-RESP timeout & ACK-only timeout (never treating QMI RESP ACK as discovery result)
 *   6. Unrelated events / datatypes / endpoints / client_id / DEL_SERVER / SNS_STD_ERROR_EVENT
 *   7. SNS_STD_ATTR_EVENT decoding (normal 0x0021 & JUMBO 0x0022 >1000B, str/flt/sfixed64 sint/bool/subtype)
 *   8. Malformed / truncated packet rejection (PARSE_ERROR)
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_ssc_proto.h"

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Minimal test helpers ---------- */

static int g_tests_run = 0;

#define CHECK(cond)                                                                           \
	do {                                                                                  \
		if (!(cond)) {                                                                \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
			exit(1);                                                              \
		}                                                                             \
	} while (0)

static void put_le16_t(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32_t(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le64_t(uint8_t *p, uint64_t v)
{
	put_le32_t(p, (uint32_t)(v & 0xffffffffu));
	put_le32_t(p + 4, (uint32_t)(v >> 32));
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

static void tpb_tag(struct tpb *w, uint32_t fnum, uint32_t wtype)
{
	tpb_varint(w, ((uint64_t)fnum << 3) | wtype);
}

static void tpb_len(struct tpb *w, uint32_t fnum, const void *data, size_t n)
{
	tpb_tag(w, fnum, 2u);
	tpb_varint(w, n);
	tpb_bytes(w, data, n);
}

static void tpb_fixed32(struct tpb *w, uint32_t fnum, uint32_t v)
{
	uint8_t b[4];
	tpb_tag(w, fnum, 5u);
	put_le32_t(b, v);
	tpb_bytes(w, b, 4);
}

static void tpb_fixed64(struct tpb *w, uint32_t fnum, uint64_t v)
{
	uint8_t b[8];
	tpb_tag(w, fnum, 1u);
	put_le64_t(b, v);
	tpb_bytes(w, b, 8);
}

/* ---------- Mock QRTR transport ---------- */

struct mock_pkt {
	int64_t deliver_at_ms;
	struct ssc_qrtr_sockaddr src;
	uint8_t *data;
	size_t len;
};

struct mock_tx {
	struct ssc_qrtr_sockaddr dst;
	uint8_t data[1536];
	size_t len;
};

struct mock_ctx {
	int64_t clock_ms;
	struct mock_pkt rx[32];
	size_t rx_count;
	size_t rx_pos;
	struct mock_tx tx[32];
	size_t tx_count;
	bool closed;
};

static void mock_init(struct mock_ctx *m, struct ssc_disc_transport *tr)
{
	memset(m, 0, sizeof(*m));
	memset(tr, 0, sizeof(*tr));
	tr->ctx = m;
	tr->local_node = 1u;
	tr->local_port = 100u;
}

static void mock_free(struct mock_ctx *m)
{
	size_t i;

	for (i = 0; i < m->rx_count; i++) {
		free(m->rx[i].data);
		m->rx[i].data = NULL;
	}
}

static void mock_push_rx(struct mock_ctx *m, int64_t at_ms,
			 uint32_t node, uint32_t port,
			 const uint8_t *data, size_t len)
{
	struct mock_pkt *p;

	CHECK(m->rx_count < 32u);
	p = &m->rx[m->rx_count++];
	p->deliver_at_ms = at_ms;
	p->src.sq_family = AF_QIPCRTR;
	p->src.sq_node = node;
	p->src.sq_port = port;
	p->data = malloc(len);
	CHECK(p->data != NULL);
	memcpy(p->data, data, len);
	p->len = len;
}

static int mock_send(void *vctx, const struct ssc_qrtr_sockaddr *dst,
		     const uint8_t *buf, size_t len)
{
	struct mock_ctx *m = vctx;
	struct mock_tx *t;

	CHECK(m->tx_count < 32u);
	CHECK(len <= sizeof(t->data));
	t = &m->tx[m->tx_count++];
	t->dst = *dst;
	memcpy(t->data, buf, len);
	t->len = len;
	return 0;
}

static ssize_t mock_recv(void *vctx, struct ssc_qrtr_sockaddr *src,
			 uint8_t *buf, size_t cap, int timeout_ms)
{
	struct mock_ctx *m = vctx;

	if (m->rx_pos < m->rx_count) {
		struct mock_pkt *p = &m->rx[m->rx_pos];
		int64_t wait_need = p->deliver_at_ms - m->clock_ms;

		if (wait_need <= (int64_t)timeout_ms) {
			if (p->deliver_at_ms > m->clock_ms)
				m->clock_ms = p->deliver_at_ms;
			CHECK(p->len <= cap);
			*src = p->src;
			memcpy(buf, p->data, p->len);
			m->rx_pos++;
			return (ssize_t)p->len;
		}
	}

	m->clock_ms += timeout_ms;
	return 0;
}

static int64_t mock_now(void *vctx)
{
	struct mock_ctx *m = vctx;
	return m->clock_ms;
}

static void mock_close(void *vctx)
{
	struct mock_ctx *m = vctx;
	m->closed = true;
}

static void bind_mock(struct mock_ctx *m, struct ssc_disc_transport *tr)
{
	mock_init(m, tr);
	tr->send_pkt = mock_send;
	tr->recv_pkt = mock_recv;
	tr->now_ms = mock_now;
	tr->close_fn = mock_close;
}

/* ---------- Packet builders for mock ADSP ---------- */

static void push_new_server(struct mock_ctx *m, int64_t at_ms, uint32_t node, uint32_t port)
{
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];

	ssc_build_qrtr_ctrl(ctrl, SSC_QRTR_CMD_NEW_SERVER,
			    SSC_SNS_CLIENT_SVC_ID, SSC_SNS_CLIENT_SVC_VER, node, port);
	mock_push_rx(m, at_ms, 1u, QRTR_PORT_CTRL, ctrl, sizeof(ctrl));
}

static void push_del_server(struct mock_ctx *m, int64_t at_ms, uint32_t node, uint32_t port)
{
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];

	ssc_build_qrtr_ctrl(ctrl, SSC_QRTR_CMD_DEL_SERVER,
			    SSC_SNS_CLIENT_SVC_ID, SSC_SNS_CLIENT_SVC_VER, node, port);
	mock_push_rx(m, at_ms, 1u, QRTR_PORT_CTRL, ctrl, sizeof(ctrl));
}

static void push_qmi_resp(struct mock_ctx *m, int64_t at_ms,
			  uint32_t node, uint32_t port,
			  uint16_t txn, uint16_t qres, uint16_t qerr,
			  uint64_t client_id, uint32_t sns_res)
{
	uint8_t buf[64];
	size_t off = SSC_QMI_HDR_SIZE;

	/* TLV 0x02: result(4) */
	buf[off++] = 0x02u;
	put_le16_t(buf + off, 4u); off += 2;
	put_le16_t(buf + off, qres); off += 2;
	put_le16_t(buf + off, qerr); off += 2;
	/* TLV 0x10: client_id(8) */
	buf[off++] = 0x10u;
	put_le16_t(buf + off, 8u); off += 2;
	put_le64_t(buf + off, client_id); off += 8;
	/* TLV 0x11: sns_result(4) */
	buf[off++] = 0x11u;
	put_le16_t(buf + off, 4u); off += 2;
	put_le32_t(buf + off, sns_res); off += 4;

	buf[0] = SSC_QMI_TYPE_RESPONSE;
	put_le16_t(buf + 1, txn);
	put_le16_t(buf + 3, SSC_SNS_CLIENT_RESP_V01);
	put_le16_t(buf + 5, (uint16_t)(off - SSC_QMI_HDR_SIZE));
	mock_push_rx(m, at_ms, node, port, buf, off);
}

static void push_qmi_ind(struct mock_ctx *m, int64_t at_ms,
			 uint32_t node, uint32_t port,
			 uint16_t qmi_msg_id, uint64_t client_id,
			 const uint8_t *pb, size_t pb_len)
{
	size_t total = SSC_QMI_HDR_SIZE + 11u + 5u + pb_len;
	uint8_t *buf = malloc(total);
	size_t off = SSC_QMI_HDR_SIZE;

	CHECK(buf != NULL);
	/* TLV 0x01: client_id(8) */
	buf[off++] = 0x01u;
	put_le16_t(buf + off, 8u); off += 2;
	put_le64_t(buf + off, client_id); off += 8;
	/* TLV 0x02: payload (u16 len + pb) */
	buf[off++] = 0x02u;
	put_le16_t(buf + off, (uint16_t)(2u + pb_len)); off += 2;
	put_le16_t(buf + off, (uint16_t)pb_len); off += 2;
	memcpy(buf + off, pb, pb_len); off += pb_len;

	buf[0] = SSC_QMI_TYPE_INDICATION;
	put_le16_t(buf + 1, 0u);
	put_le16_t(buf + 3, qmi_msg_id);
	put_le16_t(buf + 5, (uint16_t)(off - SSC_QMI_HDR_SIZE));
	mock_push_rx(m, at_ms, node, port, buf, off);
	free(buf);
}

static size_t build_client_event_pb(const struct ssc_suid *src_suid,
				    uint32_t msg_id, uint64_t ts,
				    const uint8_t *inner, size_t inner_len,
				    uint8_t *out, size_t cap)
{
	uint8_t suid_b[32];
	uint8_t *ev_b = malloc(inner_len + 64u);
	struct tpb w;

	CHECK(ev_b != NULL);
	tpb_init(&w, suid_b, sizeof(suid_b));
	tpb_fixed64(&w, 1u, src_suid->low);
	tpb_fixed64(&w, 2u, src_suid->high);
	size_t suid_len = w.len;

	tpb_init(&w, ev_b, inner_len + 64u);
	tpb_fixed32(&w, 1u, msg_id);
	tpb_fixed64(&w, 2u, ts);
	tpb_len(&w, 3u, inner, inner_len);
	size_t ev_len = w.len;

	tpb_init(&w, out, cap);
	tpb_len(&w, 1u, suid_b, suid_len);
	tpb_len(&w, 2u, ev_b, ev_len);
	free(ev_b);
	return w.len;
}

static void push_suid_ind(struct mock_ctx *m, int64_t at_ms,
			  uint32_t node, uint32_t port, uint64_t client_id,
			  uint64_t ts, const char *dt,
			  const struct ssc_suid *suids, size_t n_suids)
{
	uint8_t payload[512], outer[768];
	struct tpb w;
	size_t i, outer_len;
	struct ssc_suid lookup_suid = {
		.low = SSC_SUID_LOOKUP_SUID_LOW,
		.high = SSC_SUID_LOOKUP_SUID_HIGH,
	};

	tpb_init(&w, payload, sizeof(payload));
	tpb_len(&w, 1u, dt, strlen(dt));
	for (i = 0; i < n_suids; i++) {
		uint8_t sb[32];
		struct tpb sw;

		tpb_init(&sw, sb, sizeof(sb));
		tpb_fixed64(&sw, 1u, suids[i].low);
		tpb_fixed64(&sw, 2u, suids[i].high);
		tpb_len(&w, 2u, sb, sw.len);
	}
	outer_len = build_client_event_pb(&lookup_suid, SSC_SUID_MSGID_EVENT, ts,
					  payload, w.len, outer, sizeof(outer));
	push_qmi_ind(m, at_ms, node, port, SSC_SNS_CLIENT_REPORT_IND_V01,
		     client_id, outer, outer_len);
}

static void assert_del_lookup_sent(const struct mock_ctx *m)
{
	size_t i;
	bool found = false;

	for (i = 0; i < m->tx_count; i++) {
		if (m->tx[i].dst.sq_port == QRTR_PORT_CTRL && m->tx[i].len == QRTR_CTRL_PKT_SIZE) {
			uint32_t cmd = (uint32_t)m->tx[i].data[0] |
				       ((uint32_t)m->tx[i].data[1] << 8) |
				       ((uint32_t)m->tx[i].data[2] << 16) |
				       ((uint32_t)m->tx[i].data[3] << 24);
			if (cmd == SSC_QRTR_CMD_DEL_LOOKUP)
				found = true;
		}
	}
	CHECK(found);
}

/* ---------- Helper to build sns_std_attr submessages ---------- */

static void add_attr_str(struct tpb *ev, int32_t attr_id, const char *s)
{
	size_t slen = strlen(s);
	uint8_t *data_b = malloc(slen + 32u);
	uint8_t *val_b = malloc(slen + 64u);
	uint8_t *attr_b = malloc(slen + 96u);
	struct tpb w;

	CHECK(data_b != NULL && val_b != NULL && attr_b != NULL);
	tpb_init(&w, data_b, slen + 32u);
	tpb_len(&w, 2u, s, slen);
	size_t dlen = w.len;

	tpb_init(&w, val_b, slen + 64u);
	tpb_len(&w, 1u, data_b, dlen);
	size_t vlen = w.len;

	tpb_init(&w, attr_b, slen + 96u);
	tpb_tag(&w, 1u, 0u);
	tpb_varint(&w, (uint32_t)attr_id);
	tpb_len(&w, 2u, val_b, vlen);
	tpb_len(ev, 1u, attr_b, w.len);

	free(data_b);
	free(val_b);
	free(attr_b);
}

static void add_attr_bool(struct tpb *ev, int32_t attr_id, bool b)
{
	uint8_t data_b[16], val_b[32], attr_b[48];
	struct tpb w;

	tpb_init(&w, data_b, sizeof(data_b));
	tpb_tag(&w, 5u, 0u);
	tpb_varint(&w, b ? 1u : 0u);
	size_t dlen = w.len;

	tpb_init(&w, val_b, sizeof(val_b));
	tpb_len(&w, 1u, data_b, dlen);
	size_t vlen = w.len;

	tpb_init(&w, attr_b, sizeof(attr_b));
	tpb_tag(&w, 1u, 0u);
	tpb_varint(&w, (uint32_t)attr_id);
	tpb_len(&w, 2u, val_b, vlen);
	tpb_len(ev, 1u, attr_b, w.len);
}

static void add_attr_sint(struct tpb *ev, int32_t attr_id, int64_t v)
{
	uint8_t data_b[16], val_b[32], attr_b[48];
	struct tpb w;
	uint64_t raw;

	memcpy(&raw, &v, sizeof(raw));
	/* Field 4, wire type 1 = sfixed64 (tag 0x21) */
	tpb_init(&w, data_b, sizeof(data_b));
	tpb_fixed64(&w, 4u, raw);
	size_t dlen = w.len;

	tpb_init(&w, val_b, sizeof(val_b));
	tpb_len(&w, 1u, data_b, dlen);
	size_t vlen = w.len;

	tpb_init(&w, attr_b, sizeof(attr_b));
	tpb_tag(&w, 1u, 0u);
	tpb_varint(&w, (uint32_t)attr_id);
	tpb_len(&w, 2u, val_b, vlen);
	tpb_len(ev, 1u, attr_b, w.len);
}

static void add_attr_flts(struct tpb *ev, int32_t attr_id, const float *vals, size_t n)
{
	uint8_t val_b[256], attr_b[300];
	struct tpb w;
	size_t i;

	tpb_init(&w, val_b, sizeof(val_b));
	for (i = 0; i < n; i++) {
		uint8_t db[16];
		struct tpb dw;
		uint32_t raw;

		memcpy(&raw, &vals[i], sizeof(raw));
		tpb_init(&dw, db, sizeof(db));
		tpb_fixed32(&dw, 3u, raw);
		tpb_len(&w, 1u, db, dw.len);
	}
	size_t vlen = w.len;

	tpb_init(&w, attr_b, sizeof(attr_b));
	tpb_tag(&w, 1u, 0u);
	tpb_varint(&w, (uint32_t)attr_id);
	tpb_len(&w, 2u, val_b, vlen);
	tpb_len(ev, 1u, attr_b, w.len);
}

static void add_attr_range_subtype(struct tpb *ev, int32_t attr_id, float lo, float hi)
{
	uint8_t sub_val_b[64], data_b[80], val_b[96], attr_b[128];
	struct tpb w;
	float pair[2] = { lo, hi };
	size_t i;

	tpb_init(&w, sub_val_b, sizeof(sub_val_b));
	for (i = 0; i < 2; i++) {
		uint8_t lb[16];
		struct tpb lw;
		uint32_t raw;

		memcpy(&raw, &pair[i], sizeof(raw));
		tpb_init(&lw, lb, sizeof(lb));
		tpb_fixed32(&lw, 3u, raw);
		tpb_len(&w, 1u, lb, lw.len);
	}
	size_t svlen = w.len;

	tpb_init(&w, data_b, sizeof(data_b));
	tpb_len(&w, 1u, sub_val_b, svlen);
	size_t dlen = w.len;

	tpb_init(&w, val_b, sizeof(val_b));
	tpb_len(&w, 1u, data_b, dlen);
	size_t vlen = w.len;

	tpb_init(&w, attr_b, sizeof(attr_b));
	tpb_tag(&w, 1u, 0u);
	tpb_varint(&w, (uint32_t)attr_id);
	tpb_len(&w, 2u, val_b, vlen);
	tpb_len(ev, 1u, attr_b, w.len);
}

/* ---------- Test cases ---------- */

static void test_wire_encoding(void)
{
	uint8_t pb0[256], pb1[256], attr_pb[256], qmi[512];
	size_t len0 = 0, len1 = 0, attr_len = 0, qmi_len = 0;
	struct ssc_suid als = { .high = 0xe4ccdbe22a2aa3a2ULL, .low = 0xe9113fb7147aee96ULL };
	const uint8_t needle_reg1_def1[] = { 0x10, 0x01, 0x18, 0x01 };
	const uint8_t needle_attr_reg0[] = { 0x10, 0x00 };
	size_t i;
	bool found_suid_flags = false, found_attr_flag = false;

	CHECK(ssc_encode_suid_req_pb("accel", false, false, pb0, sizeof(pb0), &len0) == 0);
	CHECK(ssc_encode_suid_req_pb("accel", true, true, pb1, sizeof(pb1), &len1) == 0);
	CHECK(len0 == len1);
	for (i = 0; i + sizeof(needle_reg1_def1) <= len1; i++) {
		if (memcmp(pb1 + i, needle_reg1_def1, sizeof(needle_reg1_def1)) == 0)
			found_suid_flags = true;
	}
	CHECK(found_suid_flags);

	CHECK(ssc_encode_attr_req_pb(&als, attr_pb, sizeof(attr_pb), &attr_len) == 0);
	for (i = 0; i + sizeof(needle_attr_reg0) <= attr_len; i++) {
		if (memcmp(attr_pb + i, needle_attr_reg0, sizeof(needle_attr_reg0)) == 0)
			found_attr_flag = true;
	}
	CHECK(found_attr_flag);

	CHECK(ssc_build_qmi_client_req(1u, attr_pb, attr_len, qmi, sizeof(qmi), &qmi_len) == 0);
	/* Verify trailing TLV 0x10 use_jumbo_report=1 */
	CHECK(qmi_len >= 4u);
	CHECK(qmi[qmi_len - 4u] == 0x10u);
	CHECK(qmi[qmi_len - 3u] == 0x01u);
	CHECK(qmi[qmi_len - 2u] == 0x00u);
	CHECK(qmi[qmi_len - 1u] == 0x01u);
	g_tests_run++;
}

static void test_suid_nonempty_and_cleanup(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "accel",
		.default_only = false,
		.register_updates = false,
		.timeout_ms = 2000,
		.wait_ms = 0,
	};
	struct ssc_lookup_result res;
	struct ssc_suid s = { .high = 0x1122334455667788ULL, .low = 0x99aabbccddeeff00ULL };

	bind_mock(&m, &tr);
	push_new_server(&m, 5, 5u, 13u);
	push_qmi_resp(&m, 8, 5u, 13u, 1u, 0u, 0u, 0x21ULL, 0u);
	push_suid_ind(&m, 11, 5u, 13u, 0x21ULL, 10001ULL, "accel", &s, 1u);

	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_OK);
	CHECK(res.event_count == 1u);
	CHECK(res.events[0].elapsed_ms == 11);
	CHECK(res.events[0].suid_count == 1u);
	CHECK(res.events[0].suids[0].high == s.high);
	CHECK(res.events[0].suids[0].low == s.low);
	assert_del_lookup_sent(&m);
	ssc_disc_close_transport(&tr);
	CHECK(m.closed);
	mock_free(&m);
	g_tests_run++;
}

static void test_suid_valid_empty_list(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "accel",
		.timeout_ms = 2000,
	};
	struct ssc_lookup_result res;

	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	push_qmi_resp(&m, 4, 5u, 13u, 1u, 0u, 0u, 0x22ULL, 0u);
	push_suid_ind(&m, 6, 5u, 13u, 0x22ULL, 10002ULL, "accel", NULL, 0u);

	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_EMPTY_LIST);
	CHECK(res.event_count == 1u);
	CHECK(res.events[0].suid_count == 0u);
	assert_del_lookup_sent(&m);
	mock_free(&m);
	g_tests_run++;
}

static void test_suid_delayed_appearance(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "accel",
		.default_only = false,
		.register_updates = true,
		.timeout_ms = 1000,
		.wait_ms = 600,
	};
	struct ssc_lookup_result res;
	struct ssc_suid delayed = { .high = 0xaaaa111122223333ULL, .low = 0xbbbb444455556666ULL };

	bind_mock(&m, &tr);
	push_new_server(&m, 5, 5u, 13u);
	push_qmi_resp(&m, 10, 5u, 13u, 1u, 0u, 0u, 0x23ULL, 0u);
	/* First event is empty at t=15ms */
	push_suid_ind(&m, 15, 5u, 13u, 0x23ULL, 20001ULL, "accel", NULL, 0u);
	/* Delayed appearance at t=240ms within 600ms wait window */
	push_suid_ind(&m, 240, 5u, 13u, 0x23ULL, 20240ULL, "accel", &delayed, 1u);

	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_OK);
	CHECK(res.event_count == 2u);
	CHECK(res.events[0].seq == 1u);
	CHECK(res.events[0].elapsed_ms == 15);
	CHECK(res.events[0].suid_count == 0u);
	CHECK(res.events[1].seq == 2u);
	CHECK(res.events[1].elapsed_ms == 240);
	CHECK(res.events[1].suid_count == 1u);
	CHECK(res.events[1].suids[0].high == delayed.high);
	CHECK(res.events[1].suids[0].low == delayed.low);
	CHECK(res.total_elapsed_ms == 600);
	assert_del_lookup_sent(&m);
	mock_free(&m);
	g_tests_run++;
}

static void test_timeouts_never_treat_ack_as_pass(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "accel",
		.timeout_ms = 500,
	};
	struct ssc_lookup_result res;

	/* Case A: pre-RESP timeout */
	bind_mock(&m, &tr);
	push_new_server(&m, 5, 5u, 13u);
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_TIMEOUT);
	CHECK(!res.got_qmi_resp);
	CHECK(res.event_count == 0u);
	assert_del_lookup_sent(&m);
	mock_free(&m);

	/* Case B: QMI_RESP ACK received with sns_result=0, but NO SUID event ever arrives */
	bind_mock(&m, &tr);
	push_new_server(&m, 5, 5u, 13u);
	push_qmi_resp(&m, 10, 5u, 13u, 1u, 0u, 0u, 0x24ULL, 0u);
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_TIMEOUT);
	CHECK(res.got_qmi_resp);
	CHECK(res.qmi_result == 0u && res.sns_result == 0u);
	CHECK(res.event_count == 0u);
	assert_del_lookup_sent(&m);
	mock_free(&m);
	g_tests_run++;
}

static void test_unrelated_events_del_server_and_error_event(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "mag",
		.timeout_ms = 1000,
	};
	struct ssc_lookup_result res;
	struct ssc_suid als = { .high = 0xe4ccdbe22a2aa3a2ULL, .low = 0xe9113fb7147aee96ULL };
	struct ssc_suid mag = { .high = 0xfeedface00000001ULL, .low = 0xdeadbeef00000002ULL };
	uint8_t dummy_pb[64];
	size_t dummy_len;

	/* Unrelated endpoint, wrong client_id, unrelated datatype, unrelated msg_id -> all ignored */
	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	push_qmi_resp(&m, 5, 5u, 13u, 1u, 0u, 0u, 0x30ULL, 0u);
	/* Wrong endpoint */
	push_suid_ind(&m, 7, 9u, 99u, 0x30ULL, 100ULL, "mag", &als, 1u);
	/* Wrong client_id */
	push_suid_ind(&m, 9, 5u, 13u, 0x99ULL, 101ULL, "mag", &als, 1u);
	/* Unrelated datatype */
	push_suid_ind(&m, 11, 5u, 13u, 0x30ULL, 102ULL, "ambient_light", &als, 1u);
	/* Unrelated msg_id=999 */
	dummy_len = build_client_event_pb(&als, 999u, 103ULL, (const uint8_t *)"x", 1u,
					  dummy_pb, sizeof(dummy_pb));
	push_qmi_ind(&m, 13, 5u, 13u, SSC_SNS_CLIENT_REPORT_IND_V01, 0x30ULL, dummy_pb, dummy_len);
	/* Real matching mag event */
	push_suid_ind(&m, 20, 5u, 13u, 0x30ULL, 104ULL, "mag", &mag, 1u);

	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_OK);
	CHECK(res.ignored_packets == 4u);
	CHECK(res.event_count == 1u);
	CHECK(res.events[0].suids[0].high == mag.high);
	assert_del_lookup_sent(&m);
	mock_free(&m);

	/* DEL_SERVER mid-wait -> NO_SERVICE */
	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	push_qmi_resp(&m, 5, 5u, 13u, 1u, 0u, 0u, 0x31ULL, 0u);
	push_del_server(&m, 12, 5u, 13u);
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_NO_SERVICE);
	CHECK(res.del_server_seen);
	assert_del_lookup_sent(&m);
	mock_free(&m);

	/* SNS_STD_ERROR_EVENT (130) -> REMOTE_REJECT */
	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	push_qmi_resp(&m, 5, 5u, 13u, 1u, 0u, 0u, 0x32ULL, 0u);
	{
		uint8_t err_pl[8] = { 0x08, 0x06 }; /* error = 6 (NOT_AVAILABLE) */
		uint8_t outer[128];
		struct ssc_suid lk = { SSC_SUID_LOOKUP_SUID_LOW, SSC_SUID_LOOKUP_SUID_HIGH };
		size_t olen = build_client_event_pb(&lk, SSC_STD_MSGID_ERROR_EVENT, 555ULL,
						    err_pl, 2u, outer, sizeof(outer));
		push_qmi_ind(&m, 15, 5u, 13u, SSC_SNS_CLIENT_REPORT_IND_V01, 0x32ULL, outer, olen);
	}
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_REMOTE_REJECT);
	CHECK(res.got_error_event && res.error_code == 6u);
	assert_del_lookup_sent(&m);
	mock_free(&m);
	g_tests_run++;
}

static void test_attr_decode_normal_and_jumbo(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_suid als = { .high = 0xe4ccdbe22a2aa3a2ULL, .low = 0xe9113fb7147aee96ULL };
	struct ssc_suid other = { .high = 0x0101010101010101ULL, .low = 0x0202020202020202ULL };
	struct ssc_attr_result ar;
	uint8_t *ev_pl = malloc(4096u);
	uint8_t *outer = malloc(4608u);
	struct tpb w;
	float rates[3] = { 1.0f, 5.0f, 10.0f };
	char long_api[1200];
	size_t outer_len, i;
	bool saw_name = false, saw_vendor = false, saw_avail = false, saw_stream = false;
	bool saw_neg_sint = false, saw_rates = false, saw_range = false, saw_phys = false;

	CHECK(ev_pl != NULL && outer != NULL);
	memset(long_api, 'A', sizeof(long_api) - 1u);
	long_api[sizeof(long_api) - 1u] = '\0';

	tpb_init(&w, ev_pl, 4096u);
	add_attr_str(&w, 0, "rohm_bu27030");
	add_attr_str(&w, 1, "Rohm");
	add_attr_str(&w, 2, "ambient_light");
	add_attr_bool(&w, 3, true);
	add_attr_sint(&w, 4, 1);
	add_attr_str(&w, 5, long_api); /* Forces payload > 1000 bytes -> JUMBO_REPORT_IND */
	add_attr_flts(&w, 6, rates, 3u);
	add_attr_range_subtype(&w, 11, 0.0f, 65535.0f);
	add_attr_bool(&w, 13, false);
	add_attr_sint(&w, 16, 1); /* ON_CHANGE */
	add_attr_sint(&w, 19, 0); /* DISPLAY */
	add_attr_bool(&w, 21, true);
	add_attr_sint(&w, 99, -42); /* Negative sfixed64 check */

	CHECK(w.len > SSC_SNS_CLIENT_MAX_PAYLOAD_V01);
	outer_len = build_client_event_pb(&als, SSC_STD_MSGID_ATTR_EVENT, 99999ULL,
					  ev_pl, w.len, outer, 4608u);

	bind_mock(&m, &tr);
	push_new_server(&m, 3, 5u, 13u);
	push_qmi_resp(&m, 6, 5u, 13u, 1u, 0u, 0u, 0x40ULL, 0u);
	/* First inject an unrelated SUID event to verify filtering */
	{
		uint8_t other_ev[128];
		size_t oel = build_client_event_pb(&other, SSC_STD_MSGID_ATTR_EVENT, 88888ULL,
						   (const uint8_t *)"", 0u,
						   other_ev, sizeof(other_ev));
		push_qmi_ind(&m, 8, 5u, 13u, SSC_SNS_CLIENT_REPORT_IND_V01, 0x40ULL, other_ev, oel);
	}
	/* Now deliver the real JUMBO attribute event */
	push_qmi_ind(&m, 14, 5u, 13u, SSC_SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x40ULL, outer, outer_len);

	CHECK(ssc_disc_query_attrs(&tr, &als, 2000, false, &ar) == SSC_DISC_EXIT_OK);
	CHECK(ar.ignored_packets == 1u);
	CHECK(ar.attr_count == 13u);
	CHECK(ar.dsp_timestamp == 99999ULL);

	for (i = 0; i < ar.attr_count; i++) {
		const struct ssc_attr_entry *e = &ar.attrs[i];

		if (e->attr_id == 0) {
			CHECK(e->item_count == 1u && e->items[0].kind == SSC_ATTR_VAL_STR);
			CHECK(strcmp(e->items[0].str, "rohm_bu27030") == 0);
			saw_name = true;
		} else if (e->attr_id == 1) {
			CHECK(strcmp(e->items[0].str, "Rohm") == 0);
			saw_vendor = true;
		} else if (e->attr_id == 3) {
			CHECK(e->items[0].kind == SSC_ATTR_VAL_BOOL && e->items[0].boolean);
			saw_avail = true;
		} else if (e->attr_id == 6) {
			CHECK(e->item_count == 3u);
			CHECK(fabsf(e->items[2].flt - 10.0f) < 1e-4f);
			saw_rates = true;
		} else if (e->attr_id == 11) {
			CHECK(e->item_count == 1u && e->items[0].kind == SSC_ATTR_VAL_SUBTYPE);
			CHECK(e->items[0].sub_count == 2u);
			CHECK(fabsf(e->items[0].sub_items[1].flt - 65535.0f) < 1e-2f);
			saw_range = true;
		} else if (e->attr_id == 16) {
			CHECK(e->items[0].kind == SSC_ATTR_VAL_SINT && e->items[0].sint == 1);
			saw_stream = true;
		} else if (e->attr_id == 21) {
			CHECK(e->items[0].kind == SSC_ATTR_VAL_BOOL && e->items[0].boolean);
			saw_phys = true;
		} else if (e->attr_id == 99) {
			CHECK(e->items[0].kind == SSC_ATTR_VAL_SINT && e->items[0].sint == -42);
			saw_neg_sint = true;
		}
	}
	CHECK(saw_name && saw_vendor && saw_avail && saw_stream &&
	      saw_neg_sint && saw_rates && saw_range && saw_phys);
	assert_del_lookup_sent(&m);

	free(ev_pl);
	free(outer);
	mock_free(&m);
	g_tests_run++;
}

static void test_malformed_packets_rejected(void)
{
	struct mock_ctx m;
	struct ssc_disc_transport tr;
	struct ssc_lookup_opts opts = {
		.datatype = "accel",
		.timeout_ms = 1000,
	};
	struct ssc_lookup_result res;
	const uint8_t bad_qmi[5] = { 0x02, 0x01, 0x00, 0x20, 0x00 }; /* Truncated header */
	const uint8_t bad_pb[4] = { 0x0a, 0x7f, 0x01, 0x02 };        /* Truncated LEN */

	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	mock_push_rx(&m, 5, 5u, 13u, bad_qmi, sizeof(bad_qmi));
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_PARSE_ERROR);
	assert_del_lookup_sent(&m);
	mock_free(&m);

	bind_mock(&m, &tr);
	push_new_server(&m, 2, 5u, 13u);
	push_qmi_resp(&m, 5, 5u, 13u, 1u, 0u, 0u, 0x50ULL, 0u);
	push_qmi_ind(&m, 8, 5u, 13u, SSC_SNS_CLIENT_REPORT_IND_V01, 0x50ULL, bad_pb, sizeof(bad_pb));
	CHECK(ssc_disc_lookup_suid(&tr, &opts, &res) == SSC_DISC_EXIT_PARSE_ERROR);
	assert_del_lookup_sent(&m);
	mock_free(&m);
	g_tests_run++;
}

int main(void)
{
	test_wire_encoding();
	test_suid_nonempty_and_cleanup();
	test_suid_valid_empty_list();
	test_suid_delayed_appearance();
	test_timeouts_never_treat_ack_as_pass();
	test_unrelated_events_del_server_and_error_event();
	test_attr_decode_normal_and_jumbo();
	test_malformed_packets_rejected();

	printf("ALL %d M15-SSC-DISCOVERY UNIT TESTS PASSED\n", g_tests_run);
	return 0;
}
