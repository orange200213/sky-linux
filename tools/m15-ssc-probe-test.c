/*
 * m15-ssc-probe-test.c - Offline mock unit tests for tools/m15-ssc-probe.c
 *
 * ALL packet data in this file is synthetic/simulated (mocked offline) to verify
 * QRTR discovery, instance/version decoding, QMI framing, SSC protobuf encoding
 * and decoding, unknown fields, truncation, overlong varints, remote errors,
 * ACK-only timeout, unrelated notifications, service disappearance, empty list,
 * and normal + jumbo non-empty SUID responses.
 *
 * Build & run (host):
 *   gcc -O2 -Wall -Wextra -Werror -o out/tmp/m15-t1/m15-ssc-probe-test tools/m15-ssc-probe-test.c
 *   ./out/tmp/m15-t1/m15-ssc-probe-test
 */
#define M15_SSC_PROBE_NO_MAIN
#include "m15-ssc-probe.c"

#include <assert.h>

struct mock_pkt {
	struct qrtr_sockaddr src;
	uint8_t data[2048];
	size_t len;
	int delay_ms;
	int err_no; /* if non-zero, recv returns -err_no */
};

struct mock_ctx {
	int64_t now;
	size_t rx_head;
	size_t rx_count;
	struct mock_pkt rx[32];

	size_t tx_count;
	struct qrtr_sockaddr tx_dst[16];
	uint8_t tx_data[16][1200];
	size_t tx_len[16];
};

static int64_t mock_now_ms(void *ctx)
{
	return ((struct mock_ctx *)ctx)->now;
}

static int mock_send_pkt(void *ctx, const struct qrtr_sockaddr *dst,
			 const uint8_t *buf, size_t len)
{
	struct mock_ctx *m = ctx;

	assert(m->tx_count < 16u);
	assert(len <= sizeof(m->tx_data[0]));
	m->tx_dst[m->tx_count] = *dst;
	memcpy(m->tx_data[m->tx_count], buf, len);
	m->tx_len[m->tx_count] = len;
	m->tx_count++;
	return 0;
}

static ssize_t mock_recv_pkt(void *ctx, struct qrtr_sockaddr *src,
			     uint8_t *buf, size_t cap, int timeout_ms)
{
	struct mock_ctx *m = ctx;

	if (m->rx_head >= m->rx_count) {
		m->now += timeout_ms;
		return 0;
	}
	{
		struct mock_pkt *p = &m->rx[m->rx_head];

		if (p->delay_ms >= timeout_ms) {
			m->now += timeout_ms;
			return 0;
		}
		m->now += p->delay_ms;
		m->rx_head++;
		if (p->err_no)
			return -p->err_no;
		assert(p->len <= cap);
		*src = p->src;
		memcpy(buf, p->data, p->len);
		return (ssize_t)p->len;
	}
}

static void mock_init(struct mock_ctx *m, struct ssc_transport *tr)
{
	memset(m, 0, sizeof(*m));
	m->now = 1000;
	tr->ctx = m;
	tr->local_node = 1u;
	tr->local_port = 16500u;
	tr->send_pkt = mock_send_pkt;
	tr->recv_pkt = mock_recv_pkt;
	tr->now_ms = mock_now_ms;
}

static void push_ctrl(struct mock_ctx *m, uint32_t cmd, uint32_t svc,
		      uint32_t raw_inst, uint32_t node, uint32_t port)
{
	struct mock_pkt *p = &m->rx[m->rx_count++];

	p->src.sq_family = AF_QIPCRTR;
	p->src.sq_node = 1u;
	p->src.sq_port = QRTR_PORT_CTRL;
	build_qrtr_ctrl(p->data, cmd, svc, raw_inst, node, port);
	p->len = QRTR_CTRL_PKT_SIZE;
	p->delay_ms = 1;
}

static void push_raw(struct mock_ctx *m, uint32_t node, uint32_t port,
		     const uint8_t *data, size_t len, int delay_ms)
{
	struct mock_pkt *p = &m->rx[m->rx_count++];

	p->src.sq_family = AF_QIPCRTR;
	p->src.sq_node = node;
	p->src.sq_port = port;
	memcpy(p->data, data, len);
	p->len = len;
	p->delay_ms = delay_ms;
}

static size_t build_mock_qmi_resp(uint8_t *out, uint16_t txn, uint16_t qres, uint16_t qerr,
				  bool with_cid, uint64_t cid, bool with_sns, uint32_t sns_err)
{
	size_t off = QMI_HDR_SIZE;

	/* TLV 0x02: resp */
	out[off] = 0x02u;
	put_le16(out + off + 1, 4u);
	put_le16(out + off + 3, qres);
	put_le16(out + off + 5, qerr);
	off += 7u;

	if (with_cid) {
		out[off] = 0x10u;
		put_le16(out + off + 1, 8u);
		put_le64(out + off + 3, cid);
		off += 11u;
	}
	if (with_sns) {
		out[off] = 0x11u;
		put_le16(out + off + 1, 4u);
		put_le32(out + off + 3, sns_err);
		off += 7u;
	}
	/* Unknown optional TLV 0x1f (must be skipped cleanly) */
	out[off] = 0x1fu;
	put_le16(out + off + 1, 2u);
	out[off + 3] = 0xdeu;
	out[off + 4] = 0xadu;
	off += 5u;

	out[0] = QMI_TYPE_RESPONSE;
	put_le16(out + 1, txn);
	put_le16(out + 3, SNS_CLIENT_RESP_V01);
	put_le16(out + 5, (uint16_t)(off - QMI_HDR_SIZE));
	return off;
}

static size_t build_mock_qmi_ind(uint8_t *out, uint16_t msg_id, uint64_t cid,
				 const uint8_t *pb, size_t pb_len)
{
	size_t off = QMI_HDR_SIZE;

	out[off] = 0x01u;
	put_le16(out + off + 1, 8u);
	put_le64(out + off + 3, cid);
	off += 11u;

	out[off] = 0x02u;
	put_le16(out + off + 1, (uint16_t)(2u + pb_len));
	put_le16(out + off + 3, (uint16_t)pb_len);
	memcpy(out + off + 5, pb, pb_len);
	off += 5u + pb_len;

	out[0] = QMI_TYPE_INDICATION;
	put_le16(out + 1, 0u);
	put_le16(out + 3, msg_id);
	put_le16(out + 5, (uint16_t)(off - QMI_HDR_SIZE));
	return off;
}

static size_t build_mock_suid_event_pb(uint8_t *out, size_t cap, const char *dt,
				       const struct ssc_suid *suids, size_t n_suids,
				       bool add_unknown_fields)
{
	uint8_t suid_ev[512];
	uint8_t client_ev[640];
	uint8_t src_suid[32];
	struct pb_writer w;

	/* sns_suid_event */
	pb_w_init(&w, suid_ev, sizeof(suid_ev));
	pb_w_len_field(&w, 1u, dt, strlen(dt));
	for (size_t i = 0; i < n_suids; i++) {
		uint8_t sb[32];
		struct pb_writer sw;

		pb_w_init(&sw, sb, sizeof(sb));
		pb_w_fixed64(&sw, 1u, suids[i].low);
		pb_w_fixed64(&sw, 2u, suids[i].high);
		if (add_unknown_fields) {
			pb_w_tag(&sw, 99u, 0u);
			pb_w_varint(&sw, 42u);
		}
		pb_w_len_field(&w, 2u, sb, sw.len);
	}
	if (add_unknown_fields)
		pb_w_len_field(&w, 88u, "ign", 3u);
	assert(!w.overflow);
	size_t suid_ev_len = w.len;

	/* sns_client_event */
	pb_w_init(&w, client_ev, sizeof(client_ev));
	pb_w_fixed32(&w, 1u, SNS_SUID_MSGID_EVENT);
	pb_w_fixed64(&w, 2u, 123456789ULL);
	pb_w_len_field(&w, 3u, suid_ev, suid_ev_len);
	assert(!w.overflow);
	size_t client_ev_len = w.len;

	/* src suid */
	pb_w_init(&w, src_suid, sizeof(src_suid));
	pb_w_fixed64(&w, 1u, SNS_SUID_LOOKUP_SUID_LOW);
	pb_w_fixed64(&w, 2u, SNS_SUID_LOOKUP_SUID_HIGH);
	assert(!w.overflow);
	size_t src_suid_len = w.len;

	/* sns_client_event_msg */
	pb_w_init(&w, out, cap);
	pb_w_len_field(&w, 1u, src_suid, src_suid_len);
	pb_w_len_field(&w, 2u, client_ev, client_ev_len);
	if (add_unknown_fields)
		pb_w_fixed32(&w, 77u, 0x12345678u);
	assert(!w.overflow);
	return w.len;
}

static size_t build_mock_error_event_pb(uint8_t *out, size_t cap, uint64_t err_code)
{
	uint8_t err_ev[32];
	uint8_t client_ev[96];
	uint8_t src_suid[32];
	struct pb_writer w;

	pb_w_init(&w, err_ev, sizeof(err_ev));
	pb_w_tag(&w, 1u, 0u);
	pb_w_varint(&w, err_code);
	size_t err_ev_len = w.len;

	pb_w_init(&w, client_ev, sizeof(client_ev));
	pb_w_fixed32(&w, 1u, SNS_STD_MSGID_ERROR_EVENT);
	pb_w_fixed64(&w, 2u, 999ULL);
	pb_w_len_field(&w, 3u, err_ev, err_ev_len);
	size_t client_ev_len = w.len;

	pb_w_init(&w, src_suid, sizeof(src_suid));
	pb_w_fixed64(&w, 1u, SNS_SUID_LOOKUP_SUID_LOW);
	pb_w_fixed64(&w, 2u, SNS_SUID_LOOKUP_SUID_HIGH);
	assert(!w.overflow);
	size_t src_suid_len = w.len;

	pb_w_init(&w, out, cap);
	pb_w_len_field(&w, 1u, src_suid, src_suid_len);
	pb_w_len_field(&w, 2u, client_ev, client_ev_len);
	return w.len;
}

static void test_list_simulated_table(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	size_t total = 0, tgt_all = 0, tgt_v1 = 0;
	struct ssc_service_entry ents[8];
	int rc;

	printf("=== [MOCK] test_list_simulated_table ===\n");
	mock_init(&m, &tr);
	/* Simulated Android-like services: 400 v1 inst 0 on dynamic port 42, 66 v1 inst 74 on port 3 */
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 66u, (74u << 8) | 1u, 5u, 3u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, (0u << 8) | 1u, 5u, 42u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u); /* kernel end marker */

	rc = qrtr_discover(&tr, 0u, m.now + 5000, true, ents, 8, &total, &tgt_all, &tgt_v1, false);
	assert(rc == SSC_EXIT_OK);
	assert(total == 2u && tgt_all == 1u && tgt_v1 == 1u);
	assert(ents[0].service == 66u && ents[0].version == 1u && ents[0].instance == 74u);
	assert(ents[1].service == 400u && ents[1].version == 1u && ents[1].instance == 0u && ents[1].port == 42u);
}

static void test_lookup_no_service(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;

	printf("=== [MOCK] test_lookup_no_service ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_NO_SERVICE);
}

static void test_lookup_success_and_unrelated_skip(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	uint8_t pkt[1024], pb[512];
	size_t len, pblen;
	struct ssc_suid expected[2] = {
		{ .low = 0x1122334455667788ULL, .high = 0x99aabbccddeeff00ULL },
		{ .low = 0x0102030405060708ULL, .high = 0x090a0b0c0d0e0f10ULL },
	};

	printf("=== [MOCK] test_lookup_success_and_unrelated_skip (dynamic port 99, jumbo IND) ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, (0u << 8) | 1u, 5u, 99u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);

	/* Unrelated endpoint packet (must be ignored) */
	push_raw(&m, 5u, 3u, (const uint8_t *)"junk", 4u, 1);

	/* Valid QMI RESP with client_id = 0x55aa */
	len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x55aaULL, true, 0u);
	push_raw(&m, 5u, 99u, pkt, len, 5);

	/* Unrelated datatype IND ("als", must be ignored) */
	pblen = build_mock_suid_event_pb(pb, sizeof(pb), "als", expected, 1, false);
	len = build_mock_qmi_ind(pkt, SNS_CLIENT_REPORT_IND_V01, 0x55aaULL, pb, pblen);
	push_raw(&m, 5u, 99u, pkt, len, 5);

	/* Matching datatype IND ("accel") via JUMBO IND with unknown protobuf fields */
	pblen = build_mock_suid_event_pb(pb, sizeof(pb), "accel", expected, 2, true);
	len = build_mock_qmi_ind(pkt, SNS_CLIENT_JUMBO_REPORT_IND_V01, 0x55aaULL, pb, pblen);
	push_raw(&m, 5u, 99u, pkt, len, 5);

	assert(ssc_cmd_lookup(&tr, "accel", 5000) == SSC_EXIT_OK);
	/* Verify TX[1] went to dynamic endpoint 5:99 and carried valid QMI 0x0020 REQ */
	assert(m.tx_count >= 2u);
	assert(m.tx_dst[1].sq_node == 5u && m.tx_dst[1].sq_port == 99u);
	assert(m.tx_data[1][0] == QMI_TYPE_REQUEST);
	assert(get_le16(m.tx_data[1] + 3) == SNS_CLIENT_REQ_V01);
}

static void test_lookup_empty_list(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	uint8_t pkt[1024], pb[512];
	size_t len, pblen;

	printf("=== [MOCK] test_lookup_empty_list ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x10ULL, true, 0u);
	push_raw(&m, 5u, 18u, pkt, len, 5);
	pblen = build_mock_suid_event_pb(pb, sizeof(pb), "accel", NULL, 0, false);
	len = build_mock_qmi_ind(pkt, SNS_CLIENT_REPORT_IND_V01, 0x10ULL, pb, pblen);
	push_raw(&m, 5u, 18u, pkt, len, 5);

	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_EMPTY_LIST);
}

static void test_lookup_ack_only_timeout(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	uint8_t pkt[256];
	size_t len;

	printf("=== [MOCK] test_lookup_ack_only_timeout ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x22ULL, true, 0u);
	push_raw(&m, 5u, 18u, pkt, len, 5);
	/* No IND follows -> must time out cleanly */
	assert(ssc_cmd_lookup(&tr, "accel", 500) == SSC_EXIT_TIMEOUT);
}

static void test_lookup_remote_reject_qmi_and_ssc(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	uint8_t pkt[512], pb[128];
	size_t len, pblen;

	printf("=== [MOCK] test_lookup_remote_reject (QMI error) ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	len = build_mock_qmi_resp(pkt, 1u, 1u, 0x0047u, false, 0u, false, 0u);
	push_raw(&m, 5u, 18u, pkt, len, 5);
	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_REMOTE_REJECT);

	printf("=== [MOCK] test_lookup_remote_reject (SNS_STD_ERROR_EVENT) ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x33ULL, true, 0u);
	push_raw(&m, 5u, 18u, pkt, len, 5);
	pblen = build_mock_error_event_pb(pb, sizeof(pb), 6u /* NOT_AVAILABLE */);
	len = build_mock_qmi_ind(pkt, SNS_CLIENT_REPORT_IND_V01, 0x33ULL, pb, pblen);
	push_raw(&m, 5u, 18u, pkt, len, 5);
	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_REMOTE_REJECT);
}

static void test_parse_errors_and_service_disappear(void)
{
	struct mock_ctx m;
	struct ssc_transport tr;
	uint8_t pkt[512];
	size_t len;

	printf("=== [MOCK] test_truncated_qmi_packet ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	push_raw(&m, 5u, 18u, (const uint8_t *)"\x02\x01\x00", 3u, 5);
	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_PARSE_ERROR);

	printf("=== [MOCK] test_overlong_varint_in_protobuf ===\n");
	{
		/* 11-byte unterminated varint in protobuf payload */
		uint8_t bad_pb[12] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01, 0x00 };

		mock_init(&m, &tr);
		push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
		push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
		len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x44ULL, true, 0u);
		push_raw(&m, 5u, 18u, pkt, len, 5);
		len = build_mock_qmi_ind(pkt, SNS_CLIENT_REPORT_IND_V01, 0x44ULL, bad_pb, sizeof(bad_pb));
		push_raw(&m, 5u, 18u, pkt, len, 5);
		assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_PARSE_ERROR);
	}

	printf("=== [MOCK] test_service_disappeared_mid_lookup ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 18u);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
	push_ctrl(&m, QRTR_CMD_DEL_SERVER, 400u, 1u, 5u, 18u);
	assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_NO_SERVICE);

	printf("=== [MOCK] test_list_timeout_no_end_marker ===\n");
	mock_init(&m, &tr);
	push_ctrl(&m, QRTR_CMD_NEW_SERVER, 66u, (74u << 8) | 1u, 5u, 3u);
	assert(ssc_cmd_list(&tr, 200) == SSC_EXIT_TIMEOUT);

	printf("=== [MOCK] test_ind_before_resp_reordering ===\n");
	{
		uint8_t pb[256];
		struct ssc_suid one = { .low = 0x1111ULL, .high = 0x2222ULL };
		size_t pblen = build_mock_suid_event_pb(pb, sizeof(pb), "accel", &one, 1, false);

		mock_init(&m, &tr);
		push_ctrl(&m, QRTR_CMD_NEW_SERVER, 400u, 1u, 5u, 77u);
		push_ctrl(&m, QRTR_CMD_NEW_SERVER, 0u, 0u, 0u, 0u);
		len = build_mock_qmi_ind(pkt, SNS_CLIENT_REPORT_IND_V01, 0x99ULL, pb, pblen);
		push_raw(&m, 5u, 77u, pkt, len, 2);
		len = build_mock_qmi_resp(pkt, 1u, 0u, 0u, true, 0x99ULL, true, 0u);
		push_raw(&m, 5u, 77u, pkt, len, 2);
		assert(ssc_cmd_lookup(&tr, "accel", 2000) == SSC_EXIT_OK);
	}

	printf("=== [MOCK] test_transport_error ===\n");
	mock_init(&m, &tr);
	m.rx[0].err_no = ECONNRESET;
	m.rx[0].delay_ms = 1;
	m.rx_count = 1;
	assert(ssc_cmd_list(&tr, 2000) == SSC_EXIT_TRANSPORT);
}

int main(void)
{
	test_list_simulated_table();
	test_lookup_no_service();
	test_lookup_success_and_unrelated_skip();
	test_lookup_empty_list();
	test_lookup_ack_only_timeout();
	test_lookup_remote_reject_qmi_and_ssc();
	test_parse_errors_and_service_disappear();
	printf("ALL OFFLINE MOCK TESTS PASSED (7/7 suites)\n");
	return 0;
}
