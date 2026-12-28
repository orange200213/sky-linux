/*
 * m15-ssc-probe.c - Minimal QRTR / QMI / SSC SUID discovery probe for SM4450 sky
 *
 * Read-only T1 bring-up tool with zero third-party runtime dependencies:
 *   ./m15-ssc-probe --list [--timeout-ms 5000]
 *   ./m15-ssc-probe --lookup <datatype> [--timeout-ms 8000]
 *
 * Protocol constants verified against Linux 7.3 net/qrtr & qmi_interface.c
 * and the device's SNS_CLIENT_SVC (service 400 / 0x190, IDL v1.3).
 *
 * Build (host):
 *   gcc -O2 -Wall -Wextra -Werror -o out/tmp/m15-t1/m15-ssc-probe-host tools/m15-ssc-probe.c
 * Build (static AArch64):
 *   aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror \
 *       -o out/tmp/m15-t1/m15-ssc-probe tools/m15-ssc-probe.c
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define QRTR_PORT_CTRL 0xfffffffeu

enum qrtr_pkt_type_local {
	QRTR_CMD_DATA = 1,
	QRTR_CMD_HELLO = 2,
	QRTR_CMD_BYE = 3,
	QRTR_CMD_NEW_SERVER = 4,
	QRTR_CMD_DEL_SERVER = 5,
	QRTR_CMD_DEL_CLIENT = 6,
	QRTR_CMD_RESUME_TX = 7,
	QRTR_CMD_EXIT = 8,
	QRTR_CMD_PING = 9,
	QRTR_CMD_NEW_LOOKUP = 10,
	QRTR_CMD_DEL_LOOKUP = 11,
};

struct qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

#define QRTR_CTRL_PKT_SIZE 20u

/* QMI wire definitions (include/linux/soc/qcom/qmi.h) */
#define QMI_HDR_SIZE 7u
#define QMI_TYPE_REQUEST 0x00u
#define QMI_TYPE_RESPONSE 0x02u
#define QMI_TYPE_INDICATION 0x04u

/* SNS_CLIENT_SVC (service 400 / 0x190, IDL v1.3) */
#define SNS_CLIENT_SVC_ID 400u
#define SNS_CLIENT_SVC_VER 1u
#define SNS_CLIENT_REQ_V01 0x0020u
#define SNS_CLIENT_RESP_V01 0x0020u
#define SNS_CLIENT_REPORT_IND_V01 0x0021u
#define SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define SNS_CLIENT_MAX_PAYLOAD_V01 1000u
#define SNS_CLIENT_MAX_JUMBO_PAYLOAD_V01 62000u
#define SNS_RECV_BUF_SIZE 65536u

/* SSC protobuf constants (verified from sns_client/sns_suid/sns_std) */
#define SNS_SUID_LOOKUP_SUID_LOW 0xababababababababULL
#define SNS_SUID_LOOKUP_SUID_HIGH 0xababababababababULL
#define SNS_SUID_MSGID_REQ 512u
#define SNS_SUID_MSGID_EVENT 768u
#define SNS_STD_MSGID_ERROR_EVENT 130u
#define SNS_STD_CLIENT_PROCESSOR_APSS 1u
#define SNS_CLIENT_DELIVERY_WAKEUP 0u

/* Distinct exit codes */
enum ssc_exit_code {
	SSC_EXIT_OK = 0,
	SSC_EXIT_USAGE = 1,
	SSC_EXIT_NO_SERVICE = 2,
	SSC_EXIT_TRANSPORT = 3,
	SSC_EXIT_TIMEOUT = 4,
	SSC_EXIT_REMOTE_REJECT = 5,
	SSC_EXIT_PARSE_ERROR = 6,
	SSC_EXIT_EMPTY_LIST = 7,
};

struct ssc_service_entry {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t version;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

struct ssc_suid {
	uint64_t low;
	uint64_t high;
};

struct ssc_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	/* Returns 0 on success, -errno on error */
	int (*send_pkt)(void *ctx, const struct qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	/*
	 * Wait up to timeout_ms for one packet.
	 * Returns:
	 *   > 0 : packet byte length copied into buf (<= cap)
	 *     0 : timed out before packet arrived
	 *   < 0 : -errno transport error
	 */
	ssize_t (*recv_pkt)(void *ctx, struct qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ms)(void *ctx);
};

/* ---------- Little-endian helpers ---------- */

static inline uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t get_le64(const uint8_t *p)
{
	return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

static inline void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void put_le64(uint8_t *p, uint64_t v)
{
	put_le32(p, (uint32_t)(v & 0xffffffffu));
	put_le32(p + 4, (uint32_t)(v >> 32));
}

static const char *sns_std_error_name(uint64_t code)
{
	switch (code) {
	case 0: return "SNS_STD_ERROR_NO_ERROR";
	case 1: return "SNS_STD_ERROR_FAILED";
	case 2: return "SNS_STD_ERROR_NOT_SUPPORTED";
	case 3: return "SNS_STD_ERROR_INVALID_TYPE";
	case 4: return "SNS_STD_ERROR_INVALID_STATE";
	case 5: return "SNS_STD_ERROR_INVALID_VALUE";
	case 6: return "SNS_STD_ERROR_NOT_AVAILABLE";
	case 7: return "SNS_STD_ERROR_POLICY";
	default: return "SNS_STD_ERROR_UNKNOWN";
	}
}

/* ---------- Minimal Protobuf wire encoder / strict decoder ---------- */

struct pb_writer {
	uint8_t *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

static void pb_w_init(struct pb_writer *w, uint8_t *buf, size_t cap)
{
	w->buf = buf;
	w->cap = cap;
	w->len = 0;
	w->overflow = false;
}

static void pb_w_bytes(struct pb_writer *w, const void *src, size_t n)
{
	if (w->overflow || n > w->cap - w->len) {
		w->overflow = true;
		return;
	}
	if (n > 0) {
		memcpy(w->buf + w->len, src, n);
		w->len += n;
	}
}

static void pb_w_varint(struct pb_writer *w, uint64_t v)
{
	uint8_t tmp[10];
	size_t n = 0;

	do {
		uint8_t b = (uint8_t)(v & 0x7fu);
		v >>= 7;
		if (v)
			b |= 0x80u;
		tmp[n++] = b;
	} while (v && n < sizeof(tmp));
	pb_w_bytes(w, tmp, n);
}

static void pb_w_tag(struct pb_writer *w, uint32_t field_num, uint32_t wire_type)
{
	pb_w_varint(w, ((uint64_t)field_num << 3) | (wire_type & 7u));
}

static void pb_w_fixed32(struct pb_writer *w, uint32_t field_num, uint32_t v)
{
	uint8_t b[4];

	pb_w_tag(w, field_num, 5u);
	put_le32(b, v);
	pb_w_bytes(w, b, sizeof(b));
}

static void pb_w_fixed64(struct pb_writer *w, uint32_t field_num, uint64_t v)
{
	uint8_t b[8];

	pb_w_tag(w, field_num, 1u);
	put_le64(b, v);
	pb_w_bytes(w, b, sizeof(b));
}

static void pb_w_len_field(struct pb_writer *w, uint32_t field_num,
			   const void *data, size_t n)
{
	pb_w_tag(w, field_num, 2u);
	pb_w_varint(w, (uint64_t)n);
	pb_w_bytes(w, data, n);
}

static bool pb_r_varint(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out)
{
	uint64_t v = 0;
	unsigned int i;

	for (i = 0; i < 10; i++) {
		uint8_t b;

		if (*pos >= len)
			return false;
		b = buf[(*pos)++];
		/* 10th byte can only carry bit 63 (0x00 or 0x01) */
		if (i == 9 && b > 0x01u)
			return false;
		v |= (uint64_t)(b & 0x7fu) << (i * 7u);
		if ((b & 0x80u) == 0) {
			*out = v;
			return true;
		}
	}
	return false;
}

static bool pb_r_tag(const uint8_t *buf, size_t len, size_t *pos,
		     uint32_t *field_num, uint32_t *wire_type)
{
	uint64_t tag = 0;

	if (!pb_r_varint(buf, len, pos, &tag))
		return false;
	if (tag == 0 || tag > UINT32_MAX)
		return false;
	*field_num = (uint32_t)(tag >> 3);
	*wire_type = (uint32_t)(tag & 7u);
	return *field_num != 0;
}

static bool pb_r_fixed32(const uint8_t *buf, size_t len, size_t *pos, uint32_t *out)
{
	if (len - *pos < 4u)
		return false;
	*out = get_le32(buf + *pos);
	*pos += 4u;
	return true;
}

static bool pb_r_fixed64(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out)
{
	if (len - *pos < 8u)
		return false;
	*out = get_le64(buf + *pos);
	*pos += 8u;
	return true;
}

static bool pb_r_len_slice(const uint8_t *buf, size_t len, size_t *pos,
			   const uint8_t **slice, size_t *slice_len)
{
	uint64_t n = 0;

	if (!pb_r_varint(buf, len, pos, &n))
		return false;
	if (n > (uint64_t)(len - *pos))
		return false;
	*slice = buf + *pos;
	*slice_len = (size_t)n;
	*pos += (size_t)n;
	return true;
}

static bool pb_skip_field(const uint8_t *buf, size_t len, size_t *pos, uint32_t wire_type)
{
	uint64_t tmp = 0;
	const uint8_t *sl = NULL;
	size_t sl_len = 0;

	switch (wire_type) {
	case 0u:
		return pb_r_varint(buf, len, pos, &tmp);
	case 1u:
		if (len - *pos < 8u)
			return false;
		*pos += 8u;
		return true;
	case 2u:
		return pb_r_len_slice(buf, len, pos, &sl, &sl_len);
	case 5u:
		if (len - *pos < 4u)
			return false;
		*pos += 4u;
		return true;
	default:
		return false;
	}
}

/* ---------- SSC SUID protobuf encode / decode ---------- */

static int encode_suid_lookup_pb(const char *datatype, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t suid_req_buf[256];
	uint8_t std_req_buf[320];
	uint8_t suid_buf[32];
	uint8_t susp_buf[16];
	struct pb_writer w;
	size_t dt_len = strlen(datatype);

	if (dt_len == 0 || dt_len > 200u)
		return -EINVAL;

	/* 1. sns_suid_req { 1: data_type, 2: register_updates=false, 3: default_only=false } */
	pb_w_init(&w, suid_req_buf, sizeof(suid_req_buf));
	pb_w_len_field(&w, 1u, datatype, dt_len);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, 0u);
	pb_w_tag(&w, 3u, 0u);
	pb_w_varint(&w, 0u);
	if (w.overflow)
		return -EMSGSIZE;
	size_t suid_req_len = w.len;

	/* 2. sns_std_request { 2: payload = suid_req } */
	pb_w_init(&w, std_req_buf, sizeof(std_req_buf));
	pb_w_len_field(&w, 2u, suid_req_buf, suid_req_len);
	if (w.overflow)
		return -EMSGSIZE;
	size_t std_req_len = w.len;

	/* 3. sns_std_suid { 1: suid_low, 2: suid_high } */
	pb_w_init(&w, suid_buf, sizeof(suid_buf));
	pb_w_fixed64(&w, 1u, SNS_SUID_LOOKUP_SUID_LOW);
	pb_w_fixed64(&w, 2u, SNS_SUID_LOOKUP_SUID_HIGH);
	if (w.overflow)
		return -EMSGSIZE;
	size_t suid_len = w.len;

	/* 4. suspend_config { 1: client_proc_type=APSS(1), 2: delivery_type=WAKEUP(0) } */
	pb_w_init(&w, susp_buf, sizeof(susp_buf));
	pb_w_tag(&w, 1u, 0u);
	pb_w_varint(&w, SNS_STD_CLIENT_PROCESSOR_APSS);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, SNS_CLIENT_DELIVERY_WAKEUP);
	if (w.overflow)
		return -EMSGSIZE;
	size_t susp_len = w.len;

	/* 5. sns_client_request_msg { 1: suid, 2: msg_id=512, 3: susp_config, 4: request } */
	pb_w_init(&w, out, cap);
	pb_w_len_field(&w, 1u, suid_buf, suid_len);
	pb_w_fixed32(&w, 2u, SNS_SUID_MSGID_REQ);
	pb_w_len_field(&w, 3u, susp_buf, susp_len);
	pb_w_len_field(&w, 4u, std_req_buf, std_req_len);
	if (w.overflow || w.len > SNS_CLIENT_MAX_PAYLOAD_V01)
		return -EMSGSIZE;

	*out_len = w.len;
	return 0;
}

static bool decode_std_suid(const uint8_t *buf, size_t len, struct ssc_suid *out)
{
	size_t pos = 0;
	bool has_low = false, has_high = false;

	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 1u) {
			if (!pb_r_fixed64(buf, len, &pos, &out->low))
				return false;
			has_low = true;
		} else if (fnum == 2u && wtype == 1u) {
			if (!pb_r_fixed64(buf, len, &pos, &out->high))
				return false;
			has_high = true;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return has_low && has_high;
}

struct suid_event_result {
	bool matched_suid_event;
	bool got_error_event;
	uint64_t error_code;
	uint64_t event_timestamp;
	size_t suid_count;
	struct ssc_suid suids[64];
};

static bool decode_std_error_event(const uint8_t *buf, size_t len, uint64_t *err_code)
{
	size_t pos = 0;
	bool has_err = false;

	*err_code = 0;
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 0u) {
			if (!pb_r_varint(buf, len, &pos, err_code))
				return false;
			has_err = true;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return has_err;
}

static bool decode_suid_event(const uint8_t *buf, size_t len, const char *want_dt,
			      uint64_t ts, struct suid_event_result *res)
{
	size_t pos = 0;
	const uint8_t *dt = NULL;
	size_t dt_len = 0;
	struct ssc_suid tmp_suids[64];
	size_t tmp_count = 0;

	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			if (!pb_r_len_slice(buf, len, &pos, &dt, &dt_len))
				return false;
		} else if (fnum == 2u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;
			struct ssc_suid s;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_std_suid(sub, sub_len, &s))
				return false;
			if (tmp_count < sizeof(tmp_suids) / sizeof(tmp_suids[0]))
				tmp_suids[tmp_count++] = s;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}

	if (!dt)
		return false;

	if (dt_len != strlen(want_dt) || memcmp(dt, want_dt, dt_len) != 0) {
		fprintf(stderr, "[info] ignoring SUID event for unrelated datatype='%.*s'\n",
			(int)(dt_len < 64u ? dt_len : 64u), (const char *)dt);
		return true;
	}

	res->matched_suid_event = true;
	res->event_timestamp = ts;
	res->suid_count = tmp_count;
	if (tmp_count > 0)
		memcpy(res->suids, tmp_suids, tmp_count * sizeof(tmp_suids[0]));
	return true;
}

static bool decode_client_event_entry(const uint8_t *buf, size_t len, const char *want_dt,
				      struct suid_event_result *res)
{
	size_t pos = 0;
	bool has_msgid = false, has_ts = false, has_payload = false;
	uint32_t msg_id = 0;
	uint64_t ts = 0;
	const uint8_t *payload = NULL;
	size_t payload_len = 0;

	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 5u) {
			if (!pb_r_fixed32(buf, len, &pos, &msg_id))
				return false;
			has_msgid = true;
		} else if (fnum == 2u && wtype == 1u) {
			if (!pb_r_fixed64(buf, len, &pos, &ts))
				return false;
			has_ts = true;
		} else if (fnum == 3u && wtype == 2u) {
			if (!pb_r_len_slice(buf, len, &pos, &payload, &payload_len))
				return false;
			has_payload = true;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}

	if (!has_msgid || !has_ts || !has_payload)
		return false;

	if (msg_id == SNS_SUID_MSGID_EVENT) {
		return decode_suid_event(payload, payload_len, want_dt, ts, res);
	}
	if (msg_id == SNS_STD_MSGID_ERROR_EVENT) {
		uint64_t err_code = 0;

		if (!decode_std_error_event(payload, payload_len, &err_code))
			return false;
		res->got_error_event = true;
		res->error_code = err_code;
		res->event_timestamp = ts;
		return true;
	}

	fprintf(stderr, "[info] ignoring unrelated SSC event msg_id=%u ts=%" PRIu64 "\n",
		msg_id, ts);
	return true;
}

static bool decode_client_event_msg(const uint8_t *buf, size_t len, const char *want_dt,
				    struct suid_event_result *res)
{
	size_t pos = 0;
	bool has_suid = false;
	struct ssc_suid src_suid;

	memset(res, 0, sizeof(*res));
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_std_suid(sub, sub_len, &src_suid))
				return false;
			has_suid = true;
		} else if (fnum == 2u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_client_event_entry(sub, sub_len, want_dt, res))
				return false;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return has_suid;
}

/* ---------- QMI encode / decode ---------- */

static int build_qmi_sns_client_req(uint16_t txn_id, const uint8_t *pb, size_t pb_len,
				    uint8_t *out, size_t cap, size_t *out_len)
{
	size_t tlv01_val_len = 2u + pb_len;
	size_t tlv01_total = 3u + tlv01_val_len;
	size_t tlv10_total = 4u; /* type(1) + len(2) + u8(1) */
	size_t msg_len = tlv01_total + tlv10_total;
	size_t total = QMI_HDR_SIZE + msg_len;
	size_t off = 0;

	if (pb_len > SNS_CLIENT_MAX_PAYLOAD_V01 || total > cap || msg_len > UINT16_MAX)
		return -EMSGSIZE;

	/* QMI header */
	out[0] = QMI_TYPE_REQUEST;
	put_le16(out + 1, txn_id);
	put_le16(out + 3, SNS_CLIENT_REQ_V01);
	put_le16(out + 5, (uint16_t)msg_len);
	off = QMI_HDR_SIZE;

	/* TLV 0x01: payload (u16 length prefix + bytes) */
	out[off] = 0x01u;
	put_le16(out + off + 1, (uint16_t)tlv01_val_len);
	put_le16(out + off + 3, (uint16_t)pb_len);
	memcpy(out + off + 5, pb, pb_len);
	off += tlv01_total;

	/* TLV 0x10: use_jumbo_report = 1 */
	out[off] = 0x10u;
	put_le16(out + off + 1, 1u);
	out[off + 3] = 1u;
	off += tlv10_total;

	*out_len = off;
	return 0;
}

struct qmi_sns_resp {
	uint16_t qmi_result;
	uint16_t qmi_error;
	bool has_client_id;
	uint64_t client_id;
	bool has_sns_result;
	uint32_t sns_result;
};

static bool parse_qmi_sns_resp(const uint8_t *tlvs, size_t tlvs_len, struct qmi_sns_resp *out)
{
	size_t pos = 0;
	bool has_resp = false;

	memset(out, 0, sizeof(*out));
	while (pos < tlvs_len) {
		uint8_t ttype;
		uint16_t tlen;

		if (tlvs_len - pos < 3u)
			return false;
		ttype = tlvs[pos];
		tlen = get_le16(tlvs + pos + 1);
		pos += 3u;
		if (tlen > tlvs_len - pos)
			return false;

		if (ttype == 0x02u) {
			if (tlen != 4u)
				return false;
			out->qmi_result = get_le16(tlvs + pos);
			out->qmi_error = get_le16(tlvs + pos + 2);
			has_resp = true;
		} else if (ttype == 0x10u) {
			if (tlen != 8u)
				return false;
			out->client_id = get_le64(tlvs + pos);
			out->has_client_id = true;
		} else if (ttype == 0x11u) {
			if (tlen != 4u)
				return false;
			out->sns_result = get_le32(tlvs + pos);
			out->has_sns_result = true;
		}
		pos += tlen;
	}
	return has_resp;
}

struct qmi_sns_ind {
	uint64_t client_id;
	const uint8_t *payload;
	size_t payload_len;
};

static bool parse_qmi_sns_ind(uint16_t msg_id, const uint8_t *tlvs, size_t tlvs_len,
			      struct qmi_sns_ind *out)
{
	size_t pos = 0;
	bool has_cid = false, has_payload = false;
	size_t max_payload = (msg_id == SNS_CLIENT_JUMBO_REPORT_IND_V01)
				     ? SNS_CLIENT_MAX_JUMBO_PAYLOAD_V01
				     : SNS_CLIENT_MAX_PAYLOAD_V01;

	memset(out, 0, sizeof(*out));
	while (pos < tlvs_len) {
		uint8_t ttype;
		uint16_t tlen;

		if (tlvs_len - pos < 3u)
			return false;
		ttype = tlvs[pos];
		tlen = get_le16(tlvs + pos + 1);
		pos += 3u;
		if (tlen > tlvs_len - pos)
			return false;

		if (ttype == 0x01u) {
			if (tlen != 8u)
				return false;
			out->client_id = get_le64(tlvs + pos);
			has_cid = true;
		} else if (ttype == 0x02u) {
			uint16_t plen;

			if (tlen < 2u)
				return false;
			plen = get_le16(tlvs + pos);
			if ((size_t)plen + 2u != (size_t)tlen || plen > max_payload)
				return false;
			out->payload = tlvs + pos + 2;
			out->payload_len = plen;
			has_payload = true;
		}
		pos += tlen;
	}
	return has_cid && has_payload;
}

/* ---------- QRTR discovery & lookup state machines ---------- */

static void build_qrtr_ctrl(uint8_t out[QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			    uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
	put_le32(out + 0, cmd);
	put_le32(out + 4, service);
	put_le32(out + 8, instance);
	put_le32(out + 12, node);
	put_le32(out + 16, port);
}

static int calc_remaining_ms(int64_t deadline_ms, int64_t now_ms)
{
	int64_t rem = deadline_ms - now_ms;

	if (rem <= 0)
		return 0;
	if (rem > INT_MAX)
		return INT_MAX;
	return (int)rem;
}

static int qrtr_discover(struct ssc_transport *tr, uint32_t filter_service,
			 int64_t deadline_ms, bool print_table,
			 struct ssc_service_entry *out_entries, size_t max_entries,
			 size_t *out_count, size_t *out_target_total,
			 size_t *out_target_v1, bool keep_lookup)
{
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];
	struct qrtr_sockaddr ns = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = QRTR_PORT_CTRL,
	};
	uint8_t rx[512];
	size_t count = 0, target_total = 0, target_v1 = 0;
	int ret;

	build_qrtr_ctrl(ctrl, QRTR_CMD_NEW_LOOKUP, filter_service, 0u, 0u, 0u);
	ret = tr->send_pkt(tr->ctx, &ns, ctrl, sizeof(ctrl));
	if (ret < 0) {
		fprintf(stderr, "ERROR transport: send QRTR NEW_LOOKUP failed: %s (%d)\n",
			strerror(-ret), -ret);
		return SSC_EXIT_TRANSPORT;
	}

	if (print_table) {
		printf("LOCAL node=%u port=%u filter_service=0x%x\n",
		       tr->local_node, tr->local_port, filter_service);
		printf("%-10s %-10s %-5s %-8s %-6s %-8s %s\n",
		       "service", "raw_inst", "ver", "inst", "node", "port", "note");
	}

	for (;;) {
		struct qrtr_sockaddr src = {0};
		int rem = calc_remaining_ms(deadline_ms, tr->now_ms(tr->ctx));
		ssize_t n;
		uint32_t cmd, svc, raw_inst, node, port;

		if (rem <= 0) {
			fprintf(stderr, "ERROR timeout: QRTR service listing timed out before end marker\n");
			ret = SSC_EXIT_TIMEOUT;
			goto done;
		}

		n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0) {
			fprintf(stderr, "ERROR transport: recv QRTR listing failed: %s (%zd)\n",
				strerror((int)(-n)), -n);
			ret = SSC_EXIT_TRANSPORT;
			goto done;
		}
		if (n == 0) {
			fprintf(stderr, "ERROR timeout: QRTR service listing timed out before end marker\n");
			ret = SSC_EXIT_TIMEOUT;
			goto done;
		}
		if (src.sq_port != QRTR_PORT_CTRL) {
			fprintf(stderr, "[info] ignoring non-ctrl pkt during discovery from %u:%u (%zd B)\n",
				src.sq_node, src.sq_port, n);
			continue;
		}
		if ((size_t)n != QRTR_CTRL_PKT_SIZE) {
			fprintf(stderr, "ERROR parse: short/invalid QRTR ctrl pkt (%zd B)\n", n);
			ret = SSC_EXIT_PARSE_ERROR;
			goto done;
		}

		cmd = get_le32(rx + 0);
		svc = get_le32(rx + 4);
		raw_inst = get_le32(rx + 8);
		node = get_le32(rx + 12);
		port = get_le32(rx + 16);

		/* Kernel net/qrtr/ns.c:198,579 sends NEW_SERVER with all-zero tuple as end marker */
		if ((cmd == QRTR_CMD_NEW_SERVER || cmd == 0u) &&
		    svc == 0u && raw_inst == 0u && node == 0u && port == 0u) {
			ret = SSC_EXIT_OK;
			goto done;
		}
		if (cmd != QRTR_CMD_NEW_SERVER) {
			fprintf(stderr, "[info] ignoring QRTR ctrl cmd=%u during listing\n", cmd);
			continue;
		}

		{
			struct ssc_service_entry e = {
				.service = svc,
				.raw_instance = raw_inst,
				.version = raw_inst & 0xffu,
				.instance = raw_inst >> 8,
				.node = node,
				.port = port,
			};
			const char *note = "";

			if (svc == SNS_CLIENT_SVC_ID) {
				target_total++;
				if (e.version == SNS_CLIENT_SVC_VER) {
					target_v1++;
					note = "SNS_CLIENT_SVC (v1 match)";
				} else {
					note = "SNS_CLIENT_SVC (other ver)";
				}
			} else if (svc == 66u && e.instance == 74u) {
				note = "SERVREG_NOTIF (sensor_pd=74)";
			}

			if (print_table) {
				printf("0x%04x/%-3u 0x%08x %-5u %-8u %-6u %-8u %s\n",
				       e.service, e.service, e.raw_instance,
				       e.version, e.instance, e.node, e.port, note);
			}
			if (out_entries && count < max_entries)
				out_entries[count] = e;
			count++;
		}
	}

done:
	if (!keep_lookup) {
		build_qrtr_ctrl(ctrl, QRTR_CMD_DEL_LOOKUP, filter_service, 0u, 0u, 0u);
		(void)tr->send_pkt(tr->ctx, &ns, ctrl, sizeof(ctrl));
	}
	if (out_count)
		*out_count = count;
	if (out_target_total)
		*out_target_total = target_total;
	if (out_target_v1)
		*out_target_v1 = target_v1;
	return ret;
}

static int ssc_cmd_list(struct ssc_transport *tr, int timeout_ms)
{
	int64_t t0 = tr->now_ms(tr->ctx);
	int64_t deadline = t0 + timeout_ms;
	size_t total = 0, tgt_all = 0, tgt_v1 = 0;
	int rc;

	rc = qrtr_discover(tr, 0u, deadline, true, NULL, 0,
			   &total, &tgt_all, &tgt_v1, false);
	if (rc != SSC_EXIT_OK)
		return rc;

	printf("LIST_END marker=yes total=%zu target_0x190=%zu target_0x190_v1=%zu elapsed_ms=%" PRId64 "\n",
	       total, tgt_all, tgt_v1, tr->now_ms(tr->ctx) - t0);
	return SSC_EXIT_OK;
}

static int ssc_cmd_lookup(struct ssc_transport *tr, const char *datatype, int timeout_ms)
{
	int64_t t0 = tr->now_ms(tr->ctx);
	int64_t deadline = t0 + timeout_ms;
	struct ssc_service_entry entries[32];
	size_t n_entries = 0, tgt_all = 0, tgt_v1 = 0;
	const struct ssc_service_entry *chosen = NULL;
	uint8_t pb_req[SNS_CLIENT_MAX_PAYLOAD_V01];
	size_t pb_req_len = 0;
	uint8_t qmi_req[1040];
	size_t qmi_req_len = 0;
	uint8_t *rx_buf = NULL;
	struct qrtr_sockaddr dst = {0};
	struct qrtr_sockaddr ns = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = QRTR_PORT_CTRL,
	};
	uint8_t del_ctrl[QRTR_CTRL_PKT_SIZE];
	const uint16_t txn_id = 1u;
	bool got_resp = false;
	struct qmi_sns_resp resp = {0};
	bool got_ind_match = false;
	uint64_t ind_cid = 0;
	struct suid_event_result ind_res = {0};
	int rc;

	/* Keep NEW_LOOKUP(0x190) active so we receive DEL_SERVER/BYE if service disappears */
	rc = qrtr_discover(tr, SNS_CLIENT_SVC_ID, deadline, false,
			   entries, sizeof(entries) / sizeof(entries[0]),
			   &n_entries, &tgt_all, &tgt_v1, true);
	if (rc != SSC_EXIT_OK)
		goto out_del_lookup;

	for (size_t i = 0; i < n_entries && i < 32u; i++) {
		if (entries[i].service != SNS_CLIENT_SVC_ID ||
		    entries[i].version != SNS_CLIENT_SVC_VER)
			continue;
		if (!chosen || (entries[i].instance == 0u && chosen->instance != 0u))
			chosen = &entries[i];
	}

	if (!chosen) {
		fprintf(stderr, "ERROR no_service: SNS_CLIENT_SVC (0x%x v%u) not found (0x190_total=%zu)\n",
			SNS_CLIENT_SVC_ID, SNS_CLIENT_SVC_VER, tgt_all);
		rc = SSC_EXIT_NO_SERVICE;
		goto out_del_lookup;
	}

	printf("ENDPOINT service=0x%x raw_inst=0x%08x ver=%u inst=%u node=%u port=%u\n",
	       chosen->service, chosen->raw_instance, chosen->version,
	       chosen->instance, chosen->node, chosen->port);

	if (encode_suid_lookup_pb(datatype, pb_req, sizeof(pb_req), &pb_req_len) != 0 ||
	    build_qmi_sns_client_req(txn_id, pb_req, pb_req_len,
				     qmi_req, sizeof(qmi_req), &qmi_req_len) != 0) {
		fprintf(stderr, "ERROR usage: failed to encode SUID request for '%s'\n", datatype);
		rc = SSC_EXIT_USAGE;
		goto out_del_lookup;
	}

	dst.sq_family = AF_QIPCRTR;
	dst.sq_node = chosen->node;
	dst.sq_port = chosen->port;
	rc = tr->send_pkt(tr->ctx, &dst, qmi_req, qmi_req_len);
	if (rc < 0) {
		fprintf(stderr, "ERROR transport: send QMI SNS_CLIENT_REQ failed: %s (%d)\n",
			strerror(-rc), -rc);
		rc = SSC_EXIT_TRANSPORT;
		goto out_del_lookup;
	}

	rx_buf = malloc(SNS_RECV_BUF_SIZE);
	if (!rx_buf) {
		fprintf(stderr, "ERROR transport: out of memory\n");
		rc = SSC_EXIT_TRANSPORT;
		goto out_del_lookup;
	}

	for (;;) {
		struct qrtr_sockaddr src = {0};
		int rem = calc_remaining_ms(deadline, tr->now_ms(tr->ctx));
		ssize_t n;
		uint8_t qtype;
		uint16_t qtxn, qmsg, qlen;

		if (rem <= 0) {
			fprintf(stderr, "ERROR timeout: %s (datatype=%s elapsed_ms=%" PRId64 ")\n",
				got_resp ? "received QMI RESP ACK but timed out waiting for SUID event"
					 : "timed out waiting for QMI RESP",
				datatype, tr->now_ms(tr->ctx) - t0);
			rc = SSC_EXIT_TIMEOUT;
			goto out_free;
		}

		n = tr->recv_pkt(tr->ctx, &src, rx_buf, SNS_RECV_BUF_SIZE, rem);
		if (n < 0) {
			fprintf(stderr, "ERROR transport: recv failed: %s (%zd)\n",
				strerror((int)(-n)), -n);
			rc = SSC_EXIT_TRANSPORT;
			goto out_free;
		}
		if (n == 0) {
			fprintf(stderr, "ERROR timeout: %s (datatype=%s elapsed_ms=%" PRId64 ")\n",
				got_resp ? "received QMI RESP ACK but timed out waiting for SUID event"
					 : "timed out waiting for QMI RESP",
				datatype, tr->now_ms(tr->ctx) - t0);
			rc = SSC_EXIT_TIMEOUT;
			goto out_free;
		}

		/* Control packets: check service disappearance / node BYE */
		if (src.sq_port == QRTR_PORT_CTRL) {
			if ((size_t)n == QRTR_CTRL_PKT_SIZE) {
				uint32_t c_cmd = get_le32(rx_buf + 0);
				uint32_t c_svc = get_le32(rx_buf + 4);
				uint32_t c_node = (c_cmd == QRTR_CMD_BYE)
							  ? get_le32(rx_buf + 4)
							  : get_le32(rx_buf + 12);
				uint32_t c_port = get_le32(rx_buf + 16);

				if ((c_cmd == QRTR_CMD_DEL_SERVER &&
				     c_svc == chosen->service &&
				     c_node == chosen->node && c_port == chosen->port) ||
				    (c_cmd == QRTR_CMD_BYE && c_node == chosen->node)) {
					fprintf(stderr,
						"ERROR no_service: target 0x%x at %u:%u disappeared (ctrl cmd=%u)\n",
						chosen->service, chosen->node, chosen->port, c_cmd);
					rc = SSC_EXIT_NO_SERVICE;
					goto out_free;
				}
			}
			continue;
		}

		/* Ignore packets from unrelated QRTR endpoints */
		if (src.sq_node != chosen->node || src.sq_port != chosen->port) {
			fprintf(stderr, "[info] ignoring pkt from unrelated endpoint %u:%u (%zd B)\n",
				src.sq_node, src.sq_port, n);
			continue;
		}

		if ((size_t)n < QMI_HDR_SIZE) {
			fprintf(stderr, "ERROR parse: truncated QMI packet (%zd B < 7)\n", n);
			rc = SSC_EXIT_PARSE_ERROR;
			goto out_free;
		}

		qtype = rx_buf[0];
		qtxn = get_le16(rx_buf + 1);
		qmsg = get_le16(rx_buf + 3);
		qlen = get_le16(rx_buf + 5);

		if ((size_t)qlen + QMI_HDR_SIZE != (size_t)n) {
			fprintf(stderr,
				"ERROR parse: QMI length mismatch (hdr_len=%u actual_payload=%zu)\n",
				qlen, (size_t)n - QMI_HDR_SIZE);
			rc = SSC_EXIT_PARSE_ERROR;
			goto out_free;
		}

		if (qtype == QMI_TYPE_RESPONSE) {
			if (qmsg != SNS_CLIENT_RESP_V01 || qtxn != txn_id) {
				fprintf(stderr,
					"[info] ignoring unrelated QMI RESP msg=0x%04x txn=%u\n",
					qmsg, qtxn);
				continue;
			}
			if (!parse_qmi_sns_resp(rx_buf + QMI_HDR_SIZE, qlen, &resp)) {
				fprintf(stderr, "ERROR parse: malformed QMI SNS_CLIENT_RESP\n");
				rc = SSC_EXIT_PARSE_ERROR;
				goto out_free;
			}
			printf("QMI_RESP txn=%u qmi_result=%u qmi_error=%u",
			       qtxn, resp.qmi_result, resp.qmi_error);
			if (resp.has_client_id)
				printf(" client_id=0x%016" PRIx64, resp.client_id);
			if (resp.has_sns_result)
				printf(" sns_result=%u(%s)", resp.sns_result,
				       sns_std_error_name(resp.sns_result));
			printf("\n");

			if (resp.qmi_result != 0u || resp.qmi_error != 0u ||
			    (resp.has_sns_result && resp.sns_result != 0u)) {
				fprintf(stderr,
					"ERROR remote_reject: QMI RESP rejected request\n");
				rc = SSC_EXIT_REMOTE_REJECT;
				goto out_free;
			}
			got_resp = true;

			/* If a valid indication arrived before RESP, validate client_id now */
			if (got_ind_match && resp.has_client_id && ind_cid != resp.client_id) {
				fprintf(stderr,
					"[info] discarding pre-RESP IND with mismatched client_id=0x%016" PRIx64 "\n",
					ind_cid);
				got_ind_match = false;
			}
		} else if (qtype == QMI_TYPE_INDICATION) {
			struct qmi_sns_ind ind;
			struct suid_event_result ev;

			if (qmsg != SNS_CLIENT_REPORT_IND_V01 &&
			    qmsg != SNS_CLIENT_JUMBO_REPORT_IND_V01) {
				fprintf(stderr, "[info] ignoring unrelated QMI IND msg=0x%04x\n", qmsg);
				continue;
			}
			if (!parse_qmi_sns_ind(qmsg, rx_buf + QMI_HDR_SIZE, qlen, &ind)) {
				fprintf(stderr, "ERROR parse: malformed QMI SNS_CLIENT IND (msg=0x%04x)\n", qmsg);
				rc = SSC_EXIT_PARSE_ERROR;
				goto out_free;
			}
			if (got_resp && resp.has_client_id && ind.client_id != resp.client_id) {
				fprintf(stderr,
					"[info] ignoring IND for unrelated client_id=0x%016" PRIx64 "\n",
					ind.client_id);
				continue;
			}
			if (!decode_client_event_msg(ind.payload, ind.payload_len, datatype, &ev)) {
				fprintf(stderr, "ERROR parse: malformed SSC protobuf in IND\n");
				rc = SSC_EXIT_PARSE_ERROR;
				goto out_free;
			}
			if (ev.got_error_event) {
				fprintf(stderr,
					"ERROR remote_reject: SSC SNS_STD_ERROR_EVENT code=%" PRIu64 " (%s) ts=%" PRIu64 "\n",
					ev.error_code, sns_std_error_name(ev.error_code),
					ev.event_timestamp);
				rc = SSC_EXIT_REMOTE_REJECT;
				goto out_free;
			}
			if (ev.matched_suid_event) {
				got_ind_match = true;
				ind_cid = ind.client_id;
				ind_res = ev;
			}
		} else {
			fprintf(stderr, "[info] ignoring QMI pkt type=0x%02x msg=0x%04x\n", qtype, qmsg);
			continue;
		}

		if (got_resp && got_ind_match) {
			int64_t elapsed = tr->now_ms(tr->ctx) - t0;

			printf("SUID_EVENT datatype=%s client_id=0x%016" PRIx64
			       " ts=%" PRIu64 " count=%zu\n",
			       datatype, ind_cid, ind_res.event_timestamp, ind_res.suid_count);
			for (size_t i = 0; i < ind_res.suid_count; i++) {
				printf("SUID[%zu] high=0x%016" PRIx64 " low=0x%016" PRIx64 "\n",
				       i, ind_res.suids[i].high, ind_res.suids[i].low);
			}
			if (ind_res.suid_count == 0u) {
				fprintf(stderr,
					"EMPTY datatype=%s count=0 node=%u port=%u elapsed_ms=%" PRId64 "\n",
					datatype, chosen->node, chosen->port, elapsed);
				rc = SSC_EXIT_EMPTY_LIST;
			} else {
				printf("PASS datatype=%s count=%zu node=%u port=%u elapsed_ms=%" PRId64 "\n",
				       datatype, ind_res.suid_count, chosen->node, chosen->port, elapsed);
				rc = SSC_EXIT_OK;
			}
			goto out_free;
		}
	}

out_free:
	free(rx_buf);
out_del_lookup:
	build_qrtr_ctrl(del_ctrl, QRTR_CMD_DEL_LOOKUP, SNS_CLIENT_SVC_ID, 0u, 0u, 0u);
	(void)tr->send_pkt(tr->ctx, &ns, del_ctrl, sizeof(del_ctrl));
	return rc;
}

/* ---------- Live AF_QIPCRTR transport ---------- */

#ifndef M15_SSC_PROBE_NO_MAIN

struct qrtr_live_ctx {
	int fd;
};

static int64_t live_now_ms(void *ctx)
{
	struct timespec ts;

	(void)ctx;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int live_send_pkt(void *ctx, const struct qrtr_sockaddr *dst,
			 const uint8_t *buf, size_t len)
{
	struct qrtr_live_ctx *l = ctx;
	ssize_t n;

	do {
		n = sendto(l->fd, buf, len, 0,
			   (const struct sockaddr *)dst, sizeof(*dst));
	} while (n < 0 && errno == EINTR);

	if (n < 0)
		return -errno;
	if ((size_t)n != len)
		return -EIO;
	return 0;
}

static ssize_t live_recv_pkt(void *ctx, struct qrtr_sockaddr *src,
			     uint8_t *buf, size_t cap, int timeout_ms)
{
	struct qrtr_live_ctx *l = ctx;
	int64_t end_ms = live_now_ms(NULL) + timeout_ms;

	for (;;) {
		struct pollfd pfd = { .fd = l->fd, .events = POLLIN };
		int rem = calc_remaining_ms(end_ms, live_now_ms(NULL));
		int prc = poll(&pfd, 1, rem);

		if (prc < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (prc == 0)
			return 0;
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
			return -EIO;
		if (pfd.revents & POLLIN) {
			socklen_t slen = sizeof(*src);
			ssize_t n;

			memset(src, 0, sizeof(*src));
			n = recvfrom(l->fd, buf, cap, MSG_DONTWAIT,
				     (struct sockaddr *)src, &slen);
			if (n < 0) {
				if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
					continue;
				return -errno;
			}
			return n;
		}
	}
}

static int open_qrtr_transport(struct qrtr_live_ctx *lctx, struct ssc_transport *tr)
{
	struct qrtr_sockaddr addr;
	socklen_t alen = sizeof(addr);
	int fd;

	fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0) {
		fprintf(stderr, "ERROR transport: socket(AF_QIPCRTR) failed: %s (%d)\n",
			strerror(errno), errno);
		return SSC_EXIT_TRANSPORT;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sq_family = AF_QIPCRTR;
	if (getsockname(fd, (struct sockaddr *)&addr, &alen) < 0) {
		fprintf(stderr, "ERROR transport: getsockname(pre-bind) failed: %s (%d)\n",
			strerror(errno), errno);
		close(fd);
		return SSC_EXIT_TRANSPORT;
	}
	addr.sq_port = 0;
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "ERROR transport: bind(AF_QIPCRTR) failed: %s (%d)\n",
			strerror(errno), errno);
		close(fd);
		return SSC_EXIT_TRANSPORT;
	}
	alen = sizeof(addr);
	if (getsockname(fd, (struct sockaddr *)&addr, &alen) < 0) {
		fprintf(stderr, "ERROR transport: getsockname(post-bind) failed: %s (%d)\n",
			strerror(errno), errno);
		close(fd);
		return SSC_EXIT_TRANSPORT;
	}

	lctx->fd = fd;
	tr->ctx = lctx;
	tr->local_node = addr.sq_node;
	tr->local_port = addr.sq_port;
	tr->send_pkt = live_send_pkt;
	tr->recv_pkt = live_recv_pkt;
	tr->now_ms = live_now_ms;
	return SSC_EXIT_OK;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s --list [--timeout-ms N]\n"
		"  %s --lookup <datatype> [--timeout-ms N]\n"
		"\n"
		"Exit codes:\n"
		"  0=OK/PASS  1=USAGE  2=NO_SERVICE  3=TRANSPORT\n"
		"  4=TIMEOUT  5=REMOTE_REJECT  6=PARSE_ERROR  7=EMPTY_LIST\n",
		prog, prog);
}

int main(int argc, char **argv)
{
	bool do_list = false;
	const char *lookup_dt = NULL;
	int timeout_ms = 5000;
	bool timeout_set = false;
	struct qrtr_live_ctx lctx = { .fd = -1 };
	struct ssc_transport tr = {0};
	int rc;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--list") == 0) {
			do_list = true;
		} else if (strcmp(argv[i], "--lookup") == 0) {
			if (i + 1 >= argc) {
				usage(argv[0]);
				return SSC_EXIT_USAGE;
			}
			lookup_dt = argv[++i];
		} else if (strcmp(argv[i], "--timeout-ms") == 0) {
			char *end = NULL;
			long v;

			if (i + 1 >= argc) {
				usage(argv[0]);
				return SSC_EXIT_USAGE;
			}
			errno = 0;
			v = strtol(argv[++i], &end, 10);
			if (errno || !end || *end != '\0' || v <= 0 || v > 600000) {
				fprintf(stderr, "ERROR usage: invalid --timeout-ms\n");
				return SSC_EXIT_USAGE;
			}
			timeout_ms = (int)v;
			timeout_set = true;
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
			return SSC_EXIT_OK;
		} else {
			usage(argv[0]);
			return SSC_EXIT_USAGE;
		}
	}

	if ((do_list && lookup_dt) || (!do_list && !lookup_dt)) {
		usage(argv[0]);
		return SSC_EXIT_USAGE;
	}
	if (!timeout_set)
		timeout_ms = do_list ? 5000 : 8000;

	rc = open_qrtr_transport(&lctx, &tr);
	if (rc != SSC_EXIT_OK)
		return rc;

	if (do_list)
		rc = ssc_cmd_list(&tr, timeout_ms);
	else
		rc = ssc_cmd_lookup(&tr, lookup_dt, timeout_ms);

	close(lctx.fd);
	return rc;
}

#endif /* M15_SSC_PROBE_NO_MAIN */
