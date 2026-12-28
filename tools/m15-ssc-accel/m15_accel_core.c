/*
 * m15_accel_core.c - Bounded 25 Hz SSC BMA4xy accelerometer sampler & offline analyzer
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_accel_core.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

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

/* ---------- Human-readable names & tick frequency ---------- */

const char *m15_rc_name(enum m15_accel_rc rc)
{
	switch (rc) {
	case M15_RC_OK: return "OK";
	case M15_RC_USAGE: return "USAGE";
	case M15_RC_NO_SERVICE: return "NO_SERVICE";
	case M15_RC_TRANSPORT: return "TRANSPORT";
	case M15_RC_TIMEOUT: return "TIMEOUT";
	case M15_RC_REMOTE_REJECT: return "REMOTE_REJECT";
	case M15_RC_PARSE_ERROR: return "PARSE_ERROR";
	case M15_RC_EMPTY_LIST: return "EMPTY_LIST";
	case M15_RC_TARGET_MISMATCH: return "TARGET_MISMATCH";
	case M15_RC_INTERRUPTED: return "INTERRUPTED";
	case M15_RC_ANALYSIS_FAIL: return "ANALYSIS_FAIL";
	default: return "UNKNOWN";
	}
}

const char *m15_status_name(uint8_t status)
{
	switch (status) {
	case 0: return "UNRELIABLE";
	case 1: return "ACCURACY_LOW";
	case 2: return "ACCURACY_MEDIUM";
	case 3: return "ACCURACY_HIGH";
	default: return "INVALID";
	}
}

const char *m15_std_error_name(uint64_t code)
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

uint64_t m15_detect_tick_hz(const char **out_source)
{
#if defined(__aarch64__)
	uint64_t freq = 0;

	/* Verified from sensors.ssc.so @ 0x3e864 (mrs x8, cntfrq_el0) */
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
	if (freq > 0) {
		if (out_source)
			*out_source = "ARM64_CNTFRQ_EL0";
		return freq;
	}
#endif
	if (out_source)
		*out_source = "OFFLINE_FALLBACK_19200000";
	return 19200000ULL;
}

/* ---------- Minimal Protobuf writer / strict reader ---------- */

struct pb_w {
	uint8_t *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

static void pb_w_init(struct pb_w *w, uint8_t *buf, size_t cap)
{
	w->buf = buf;
	w->cap = cap;
	w->len = 0;
	w->overflow = false;
}

static void pb_w_bytes(struct pb_w *w, const void *src, size_t n)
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

static void pb_w_varint(struct pb_w *w, uint64_t v)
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

static void pb_w_tag(struct pb_w *w, uint32_t fnum, uint32_t wtype)
{
	pb_w_varint(w, ((uint64_t)fnum << 3) | (wtype & 7u));
}

static void pb_w_fixed32(struct pb_w *w, uint32_t fnum, uint32_t v)
{
	uint8_t b[4];

	pb_w_tag(w, fnum, 5u);
	put_le32(b, v);
	pb_w_bytes(w, b, sizeof(b));
}

static void pb_w_fixed64(struct pb_w *w, uint32_t fnum, uint64_t v)
{
	uint8_t b[8];

	pb_w_tag(w, fnum, 1u);
	put_le64(b, v);
	pb_w_bytes(w, b, sizeof(b));
}

static void pb_w_len(struct pb_w *w, uint32_t fnum, const void *data, size_t n)
{
	pb_w_tag(w, fnum, 2u);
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
		     uint32_t *fnum, uint32_t *wtype)
{
	uint64_t tag = 0;

	if (!pb_r_varint(buf, len, pos, &tag))
		return false;
	if (tag == 0 || tag > UINT32_MAX)
		return false;
	*fnum = (uint32_t)(tag >> 3);
	*wtype = (uint32_t)(tag & 7u);
	return *fnum != 0;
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

static bool pb_r_len(const uint8_t *buf, size_t len, size_t *pos,
		     const uint8_t **sl, size_t *sl_len)
{
	uint64_t n = 0;

	if (!pb_r_varint(buf, len, pos, &n))
		return false;
	if (n > (uint64_t)(len - *pos))
		return false;
	*sl = buf + *pos;
	*sl_len = (size_t)n;
	*pos += (size_t)n;
	return true;
}

static bool pb_skip(const uint8_t *buf, size_t len, size_t *pos, uint32_t wtype)
{
	uint64_t tmp = 0;
	const uint8_t *sl = NULL;
	size_t sl_len = 0;

	switch (wtype) {
	case 0u:
		return pb_r_varint(buf, len, pos, &tmp);
	case 1u:
		if (len - *pos < 8u)
			return false;
		*pos += 8u;
		return true;
	case 2u:
		return pb_r_len(buf, len, pos, &sl, &sl_len);
	case 5u:
		if (len - *pos < 4u)
			return false;
		*pos += 4u;
		return true;
	default:
		return false;
	}
}

/* Strip trailing NUL bytes from Qualcomm nanopb strings before sanitizing */
static void copy_clean_pb_str(char *dst, size_t cap, const uint8_t *src, size_t len)
{
	size_t i, n;

	while (len > 0 && src[len - 1u] == 0u)
		len--;
	n = len < (cap - 1u) ? len : (cap - 1u);
	for (i = 0; i < n; i++) {
		uint8_t c = src[i];
		dst[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
	}
	dst[n] = '\0';
}

/* ---------- Wire encoders ---------- */

void m15_build_qrtr_ctrl(uint8_t out[M15_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			 uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
	put_le32(out + 0, cmd);
	put_le32(out + 4, service);
	put_le32(out + 8, instance);
	put_le32(out + 12, node);
	put_le32(out + 16, port);
}

int m15_build_qmi_client_req(uint16_t txn_id, const uint8_t *pb, size_t pb_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	size_t tlv01_val = 2u + pb_len;
	size_t tlv01_tot = 3u + tlv01_val;
	size_t tlv10_tot = 4u;
	size_t msg_len = tlv01_tot + tlv10_tot;
	size_t total = M15_QMI_HDR_SIZE + msg_len;
	size_t off = M15_QMI_HDR_SIZE;

	if (!pb || !out || !out_len)
		return -EINVAL;
	if (pb_len > M15_SNS_MAX_PAYLOAD_V01 || total > cap || msg_len > UINT16_MAX)
		return -EMSGSIZE;

	out[0] = M15_QMI_TYPE_REQUEST;
	put_le16(out + 1, txn_id);
	put_le16(out + 3, M15_SNS_CLIENT_REQ_V01);
	put_le16(out + 5, (uint16_t)msg_len);

	out[off] = 0x01u;
	put_le16(out + off + 1, (uint16_t)tlv01_val);
	put_le16(out + off + 3, (uint16_t)pb_len);
	memcpy(out + off + 5, pb, pb_len);
	off += tlv01_tot;

	/* TLV 0x10: use_jumbo_report = 1 */
	out[off] = 0x10u;
	put_le16(out + off + 1, 1u);
	out[off + 3] = 1u;
	off += tlv10_tot;

	*out_len = off;
	return 0;
}

static int encode_client_req(const struct m15_suid *suid, uint32_t msg_id,
			     const uint8_t *inner, size_t inner_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t std_req[384], suid_b[32], susp_b[16];
	struct pb_w w;

	pb_w_init(&w, std_req, sizeof(std_req));
	if (inner && inner_len > 0)
		pb_w_len(&w, 2u, inner, inner_len);
	if (w.overflow)
		return -EMSGSIZE;
	size_t std_len = w.len;

	pb_w_init(&w, suid_b, sizeof(suid_b));
	pb_w_fixed64(&w, 1u, suid->low);
	pb_w_fixed64(&w, 2u, suid->high);
	if (w.overflow)
		return -EMSGSIZE;
	size_t suid_len = w.len;

	pb_w_init(&w, susp_b, sizeof(susp_b));
	pb_w_tag(&w, 1u, 0u);
	pb_w_varint(&w, M15_SNS_PROC_APSS);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, M15_SNS_DELIVERY_WAKEUP);
	if (w.overflow)
		return -EMSGSIZE;
	size_t susp_len = w.len;

	pb_w_init(&w, out, cap);
	pb_w_len(&w, 1u, suid_b, suid_len);
	pb_w_fixed32(&w, 2u, msg_id);
	pb_w_len(&w, 3u, susp_b, susp_len);
	pb_w_len(&w, 4u, std_req, std_len);
	if (w.overflow || w.len > M15_SNS_MAX_PAYLOAD_V01)
		return -EMSGSIZE;

	*out_len = w.len;
	return 0;
}

int m15_encode_suid_req_pb(const char *datatype, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t suid_req[256];
	struct pb_w w;
	struct m15_suid lk = { .low = M15_SUID_LOOKUP_LOW, .high = M15_SUID_LOOKUP_HIGH };
	size_t dt_len;

	if (!datatype || !out || !out_len)
		return -EINVAL;
	dt_len = strlen(datatype);
	if (dt_len == 0 || dt_len > 128u)
		return -EINVAL;

	pb_w_init(&w, suid_req, sizeof(suid_req));
	pb_w_len(&w, 1u, datatype, dt_len);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, 0u); /* register_updates = false */
	pb_w_tag(&w, 3u, 0u);
	pb_w_varint(&w, 0u); /* default_only = false */
	if (w.overflow)
		return -EMSGSIZE;

	return encode_client_req(&lk, M15_SNS_SUID_MSGID_REQ, suid_req, w.len, out, cap, out_len);
}

int m15_encode_attr_req_pb(const struct m15_suid *suid, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t attr_req[16];
	struct pb_w w;

	if (!suid || !out || !out_len)
		return -EINVAL;

	pb_w_init(&w, attr_req, sizeof(attr_req));
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, 0u); /* register_updates = false */
	if (w.overflow)
		return -EMSGSIZE;

	return encode_client_req(suid, M15_SNS_STD_MSGID_ATTR_REQ, attr_req, w.len,
				 out, cap, out_len);
}

int m15_encode_sensor_config_pb(const struct m15_suid *suid, float rate_hz,
				uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t cfg[16];
	struct pb_w w;
	uint32_t raw_rate = 0;

	if (!suid || !out || !out_len || !isfinite(rate_hz) || rate_hz <= 0.0f)
		return -EINVAL;

	/* sns_std_sensor_config { 1: sample_rate (float, tag 0x0d) } */
	memcpy(&raw_rate, &rate_hz, sizeof(raw_rate));
	pb_w_init(&w, cfg, sizeof(cfg));
	pb_w_fixed32(&w, 1u, raw_rate);
	if (w.overflow)
		return -EMSGSIZE;

	return encode_client_req(suid, M15_SNS_STD_SENSOR_MSGID_CONFIG, cfg, w.len,
				 out, cap, out_len);
}

int m15_encode_disable_req_pb(const struct m15_suid *suid,
			      uint8_t *out, size_t cap, size_t *out_len)
{
	if (!suid || !out || !out_len)
		return -EINVAL;
	/* SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ = 10, empty sns_std_request */
	return encode_client_req(suid, M15_SNS_CLIENT_MSGID_DISABLE_REQ, NULL, 0u,
				 out, cap, out_len);
}

/* ---------- QMI response / indication parsers ---------- */

struct qmi_resp {
	uint16_t qmi_res;
	uint16_t qmi_err;
	bool has_cid;
	uint64_t client_id;
	bool has_sns_res;
	uint32_t sns_res;
};

static bool parse_qmi_resp(const uint8_t *tlvs, size_t len, struct qmi_resp *out)
{
	size_t pos = 0;
	bool has_res = false;

	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint8_t tt;
		uint16_t tl;

		if (len - pos < 3u)
			return false;
		tt = tlvs[pos];
		tl = get_le16(tlvs + pos + 1);
		pos += 3u;
		if (tl > len - pos)
			return false;
		if (tt == 0x02u) {
			if (tl != 4u)
				return false;
			out->qmi_res = get_le16(tlvs + pos);
			out->qmi_err = get_le16(tlvs + pos + 2);
			has_res = true;
		} else if (tt == 0x10u) {
			if (tl != 8u)
				return false;
			out->client_id = get_le64(tlvs + pos);
			out->has_cid = true;
		} else if (tt == 0x11u) {
			if (tl != 4u)
				return false;
			out->sns_res = get_le32(tlvs + pos);
			out->has_sns_res = true;
		}
		pos += tl;
	}
	return has_res;
}

struct qmi_ind {
	uint64_t client_id;
	const uint8_t *payload;
	size_t payload_len;
};

static bool parse_qmi_ind(uint16_t msg_id, const uint8_t *tlvs, size_t len, struct qmi_ind *out)
{
	size_t pos = 0;
	bool has_cid = false, has_pl = false;
	size_t max_pl = (msg_id == M15_SNS_CLIENT_JUMBO_REPORT_IND_V01)
				? M15_SNS_MAX_JUMBO_PAYLOAD_V01
				: M15_SNS_MAX_PAYLOAD_V01;

	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint8_t tt;
		uint16_t tl;

		if (len - pos < 3u)
			return false;
		tt = tlvs[pos];
		tl = get_le16(tlvs + pos + 1);
		pos += 3u;
		if (tl > len - pos)
			return false;
		if (tt == 0x01u) {
			if (tl != 8u)
				return false;
			out->client_id = get_le64(tlvs + pos);
			has_cid = true;
		} else if (tt == 0x02u) {
			uint16_t plen;

			if (tl < 2u)
				return false;
			plen = get_le16(tlvs + pos);
			if ((size_t)plen + 2u != (size_t)tl || plen > max_pl)
				return false;
			out->payload = tlvs + pos + 2;
			out->payload_len = plen;
			has_pl = true;
		}
		pos += tl;
	}
	return has_cid && has_pl;
}

/* ---------- Common protobuf decoders ---------- */

static bool decode_suid(const uint8_t *buf, size_t len, struct m15_suid *out)
{
	size_t pos = 0;
	bool h_lo = false, h_hi = false;

	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint32_t f = 0, w = 0;

		if (!pb_r_tag(buf, len, &pos, &f, &w))
			return false;
		if (f == 1u && w == 1u) {
			if (!pb_r_fixed64(buf, len, &pos, &out->low))
				return false;
			h_lo = true;
		} else if (f == 2u && w == 1u) {
			if (!pb_r_fixed64(buf, len, &pos, &out->high))
				return false;
			h_hi = true;
		} else {
			if (!pb_skip(buf, len, &pos, w))
				return false;
		}
	}
	return h_lo && h_hi;
}

static bool decode_error_event(const uint8_t *buf, size_t len, uint64_t *err_code)
{
	size_t pos = 0;
	bool has_err = false;

	*err_code = 0;
	while (pos < len) {
		uint32_t f = 0, w = 0;

		if (!pb_r_tag(buf, len, &pos, &f, &w))
			return false;
		if (f == 1u && w == 0u) {
			if (!pb_r_varint(buf, len, &pos, err_code))
				return false;
			has_err = true;
		} else {
			if (!pb_skip(buf, len, &pos, w))
				return false;
		}
	}
	return has_err;
}

static int calc_rem_ms(int64_t deadline_ns, int64_t now_ns)
{
	int64_t diff_ns = deadline_ns - now_ns;
	int64_t diff_ms;

	if (diff_ns <= 0)
		return 0;
	diff_ms = (diff_ns + 999999LL) / 1000000LL;
	if (diff_ms > INT_MAX)
		return INT_MAX;
	return (int)diff_ms;
}

static void send_del_lookup(struct m15_accel_transport *tr)
{
	struct m15_qrtr_sockaddr ctrl_dst = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = M15_QRTR_PORT_CTRL,
	};
	uint8_t ctrl[M15_QRTR_CTRL_PKT_SIZE];

	m15_build_qrtr_ctrl(ctrl, M15_QRTR_CMD_DEL_LOOKUP,
			    M15_SNS_CLIENT_SVC_ID, M15_SNS_CLIENT_SVC_VER, 0u, 0u);
	(void)tr->send_pkt(tr->ctx, &ctrl_dst, ctrl, sizeof(ctrl));
}

static enum m15_accel_rc discover_endpoint(struct m15_accel_transport *tr,
					   int64_t deadline_ns,
					   struct m15_endpoint *out_ep,
					   bool *lookup_active)
{
	struct m15_qrtr_sockaddr ctrl_dst = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = M15_QRTR_PORT_CTRL,
	};
	uint8_t ctrl[M15_QRTR_CTRL_PKT_SIZE], rx[512];

	*lookup_active = false;
	m15_build_qrtr_ctrl(ctrl, M15_QRTR_CMD_NEW_LOOKUP,
			    M15_SNS_CLIENT_SVC_ID, M15_SNS_CLIENT_SVC_VER, 0u, 0u);
	if (tr->send_pkt(tr->ctx, &ctrl_dst, ctrl, sizeof(ctrl)) < 0)
		return M15_RC_TRANSPORT;
	*lookup_active = true;

	for (;;) {
		struct m15_qrtr_sockaddr src;
		int rem = calc_rem_ms(deadline_ns, tr->now_ns(tr->ctx));
		ssize_t n;

		if (rem <= 0)
			return M15_RC_NO_SERVICE;
		n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0)
			return M15_RC_TRANSPORT;
		if (n == 0)
			return M15_RC_NO_SERVICE;
		if (src.sq_port != M15_QRTR_PORT_CTRL)
			continue;
		if ((size_t)n < M15_QRTR_CTRL_PKT_SIZE)
			return M15_RC_PARSE_ERROR;

		uint32_t cmd = get_le32(rx + 0);
		uint32_t svc = get_le32(rx + 4);
		uint32_t inst = get_le32(rx + 8);
		uint32_t node = get_le32(rx + 12);
		uint32_t port = get_le32(rx + 16);

		if (cmd == M15_QRTR_CMD_NEW_SERVER) {
			if (svc == 0 && inst == 0 && node == 0 && port == 0)
				return M15_RC_NO_SERVICE;
			if (svc == M15_SNS_CLIENT_SVC_ID && (inst & 0xffu) == M15_SNS_CLIENT_SVC_VER) {
				out_ep->service = svc;
				out_ep->raw_instance = inst;
				out_ep->version = inst & 0xffu;
				out_ep->instance = inst >> 8;
				out_ep->node = node;
				out_ep->port = port;
				return M15_RC_OK;
			}
		}
	}
}

/* ---------- Discovery + Target Verification ---------- */

static bool parse_attr_into_target(const uint8_t *buf, size_t len, struct m15_accel_target *t)
{
	size_t pos = 0;

	while (pos < len) {
		uint32_t f = 0, w = 0;

		if (!pb_r_tag(buf, len, &pos, &f, &w))
			return false;
		if (f == 1u && w == 2u) {
			const uint8_t *ab = NULL;
			size_t al = 0, apos = 0;
			bool has_id = false;
			int32_t attr_id = -1;
			const uint8_t *vb = NULL;
			size_t vl = 0;

			if (!pb_r_len(buf, len, &pos, &ab, &al))
				return false;
			while (apos < al) {
				uint32_t af = 0, aw = 0;

				if (!pb_r_tag(ab, al, &apos, &af, &aw))
					return false;
				if (af == 1u && aw == 0u) {
					uint64_t raw = 0;
					if (!pb_r_varint(ab, al, &apos, &raw))
						return false;
					attr_id = (int32_t)(uint32_t)raw;
					has_id = true;
				} else if (af == 2u && aw == 2u) {
					if (!pb_r_len(ab, al, &apos, &vb, &vl))
						return false;
				} else {
					if (!pb_skip(ab, al, &apos, aw))
						return false;
				}
			}
			if (!has_id || !vb)
				return false;

			/* Iterate sns_std_attr_value.values (field 1) */
			size_t vpos = 0;
			while (vpos < vl) {
				uint32_t vf = 0, vw = 0;

				if (!pb_r_tag(vb, vl, &vpos, &vf, &vw))
					return false;
				if (vf == 1u && vw == 2u) {
					const uint8_t *db = NULL;
					size_t dl = 0, dpos = 0;

					if (!pb_r_len(vb, vl, &vpos, &db, &dl))
						return false;
					while (dpos < dl) {
						uint32_t df = 0, dw = 0;

						if (!pb_r_tag(db, dl, &dpos, &df, &dw))
							return false;
						if (df == 1u && dw == 2u) {
							/* subtype (e.g. SELECTED_RANGE) */
							const uint8_t *sb = NULL;
							size_t sl = 0, spos = 0, ridx = 0;

							if (!pb_r_len(db, dl, &dpos, &sb, &sl))
								return false;
							if (attr_id == 24) {
								while (spos < sl) {
									uint32_t sf = 0, sw = 0;
									if (!pb_r_tag(sb, sl, &spos, &sf, &sw))
										return false;
									if (sf == 1u && sw == 2u) {
										const uint8_t *lb = NULL;
										size_t ll = 0, lpos = 0;
										if (!pb_r_len(sb, sl, &spos, &lb, &ll))
											return false;
										while (lpos < ll) {
											uint32_t lf = 0, lw = 0;
											if (!pb_r_tag(lb, ll, &lpos, &lf, &lw))
												return false;
											if (lf == 3u && lw == 5u) {
												uint32_t rawf = 0;
												float fv = 0.0f;
												if (!pb_r_fixed32(lb, ll, &lpos, &rawf))
													return false;
												memcpy(&fv, &rawf, sizeof(fv));
												if (ridx < 2u)
													t->selected_range[ridx++] = fv;
											} else {
												if (!pb_skip(lb, ll, &lpos, lw))
													return false;
											}
										}
									} else {
										if (!pb_skip(sb, sl, &spos, sw))
											return false;
									}
								}
								if (ridx == 2u)
									t->has_selected_range = true;
							}
						} else if (df == 2u && dw == 2u) {
							const uint8_t *s = NULL;
							size_t sl = 0;

							if (!pb_r_len(db, dl, &dpos, &s, &sl))
								return false;
							if (attr_id == 0)
								copy_clean_pb_str(t->name, sizeof(t->name), s, sl);
							else if (attr_id == 1)
								copy_clean_pb_str(t->vendor, sizeof(t->vendor), s, sl);
							else if (attr_id == 2)
								copy_clean_pb_str(t->type, sizeof(t->type), s, sl);
						} else if (df == 3u && dw == 5u) {
							uint32_t rawf = 0;
							float fv = 0.0f;

							if (!pb_r_fixed32(db, dl, &dpos, &rawf))
								return false;
							memcpy(&fv, &rawf, sizeof(fv));
							if (attr_id == 6 && fabsf(fv - M15_ACCEL_ALLOWED_RATE_HZ) < 1e-3f)
								t->supports_25hz = true;
							else if (attr_id == 23) {
								t->selected_resolution = fv;
								t->has_selected_resolution = true;
							}
						} else if (df == 4u && dw == 1u) {
							uint64_t raw64 = 0;
							int64_t sv = 0;

							if (!pb_r_fixed64(db, dl, &dpos, &raw64))
								return false;
							memcpy(&sv, &raw64, sizeof(sv));
							if (attr_id == 16) {
								t->stream_type = sv;
								t->has_stream_type = true;
							} else if (attr_id == 19) {
								t->rigid_body = sv;
								t->has_rigid_body = true;
							}
						} else if (df == 5u && dw == 0u) {
							uint64_t bv = 0;

							if (!pb_r_varint(db, dl, &dpos, &bv))
								return false;
							if (attr_id == 3) {
								t->has_available = true;
								t->available = (bv != 0);
							} else if (attr_id == 13) {
								t->has_dri = true;
								t->dri = (bv != 0);
							} else if (attr_id == 21) {
								t->has_physical_sensor = true;
								t->physical_sensor = (bv != 0);
							}
						} else {
							if (!pb_skip(db, dl, &dpos, dw))
								return false;
						}
					}
				} else {
					if (!pb_skip(vb, vl, &vpos, vw))
						return false;
				}
			}
		} else {
			if (!pb_skip(buf, len, &pos, w))
				return false;
		}
	}
	return true;
}

static enum m15_accel_rc lookup_unique_accel_suid(struct m15_accel_transport *tr,
						  int timeout_ms,
						  struct m15_endpoint *out_ep,
						  struct m15_suid *out_suid,
						  char *reason, size_t reason_cap)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0;
	bool lookup_active = false;
	int64_t deadline = tr->now_ns(tr->ctx) + (int64_t)timeout_ms * 1000000LL;
	enum m15_accel_rc rc = M15_RC_TIMEOUT;
	bool has_cid = false;
	uint64_t cid = 0;
	struct m15_qrtr_sockaddr svc_dst;

	if (m15_encode_suid_req_pb("accel", pb, sizeof(pb), &pb_len) < 0 ||
	    m15_build_qmi_client_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return M15_RC_USAGE;

	rx = malloc(M15_RECV_BUF_SIZE);
	if (!rx)
		return M15_RC_TRANSPORT;

	rc = discover_endpoint(tr, deadline, out_ep, &lookup_active);
	if (rc != M15_RC_OK)
		goto out;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = out_ep->node;
	svc_dst.sq_port = out_ep->port;
	if (tr->send_pkt(tr->ctx, &svc_dst, qmi, qmi_len) < 0) {
		rc = M15_RC_TRANSPORT;
		goto out;
	}

	for (;;) {
		struct m15_qrtr_sockaddr src;
		int rem = calc_rem_ms(deadline, tr->now_ns(tr->ctx));
		ssize_t n;

		if (rem <= 0) {
			rc = M15_RC_TIMEOUT;
			break;
		}
		n = tr->recv_pkt(tr->ctx, &src, rx, M15_RECV_BUF_SIZE, rem);
		if (n < 0) {
			rc = M15_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			rc = M15_RC_TIMEOUT;
			break;
		}
		if (src.sq_port == M15_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15_QRTR_CTRL_PKT_SIZE &&
			    get_le32(rx) == M15_QRTR_CMD_DEL_SERVER &&
			    get_le32(rx + 12) == out_ep->node &&
			    get_le32(rx + 16) == out_ep->port) {
				rc = M15_RC_NO_SERVICE;
				break;
			}
			continue;
		}
		if (src.sq_node != out_ep->node || src.sq_port != out_ep->port)
			continue;
		if ((size_t)n < M15_QMI_HDR_SIZE) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}
		uint8_t qt = rx[0];
		uint16_t txn = get_le16(rx + 1);
		uint16_t mid = get_le16(rx + 3);
		uint16_t mlen = get_le16(rx + 5);
		if ((size_t)M15_QMI_HDR_SIZE + mlen != (size_t)n) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}
		if (qt == M15_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;

			if (mid != M15_SNS_CLIENT_RESP_V01 || txn != 1u)
				continue;
			if (!parse_qmi_resp(rx + M15_QMI_HDR_SIZE, mlen, &qr)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			has_cid = qr.has_cid;
			cid = qr.client_id;
			if (qr.qmi_res != 0 || (qr.has_sns_res && qr.sns_res != 0)) {
				rc = M15_RC_REMOTE_REJECT;
				break;
			}
			continue;
		}
		if (qt == M15_QMI_TYPE_INDICATION &&
		    (mid == M15_SNS_CLIENT_REPORT_IND_V01 || mid == M15_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			size_t pos = 0;

			if (!parse_qmi_ind(mid, rx + M15_QMI_HDR_SIZE, mlen, &qi)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			if (has_cid && qi.client_id != cid)
				continue;

			while (pos < qi.payload_len) {
				uint32_t f = 0, w = 0;
				if (!pb_r_tag(qi.payload, qi.payload_len, &pos, &f, &w)) {
					rc = M15_RC_PARSE_ERROR;
					goto out;
				}
				if (f == 2u && w == 2u) {
					const uint8_t *eb = NULL;
					size_t el = 0, epos = 0;
					uint32_t emid = 0;
					const uint8_t *pl = NULL;
					size_t pl_len = 0;
					bool has_mid = false, has_pl = false;

					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &eb, &el)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
					while (epos < el) {
						uint32_t ef = 0, ew = 0;
						if (!pb_r_tag(eb, el, &epos, &ef, &ew)) {
							rc = M15_RC_PARSE_ERROR;
							goto out;
						}
						if (ef == 1u && ew == 5u) {
							if (!pb_r_fixed32(eb, el, &epos, &emid)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
							has_mid = true;
						} else if (ef == 3u && ew == 2u) {
							if (!pb_r_len(eb, el, &epos, &pl, &pl_len)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
							has_pl = true;
						} else {
							if (!pb_skip(eb, el, &epos, ew)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
						}
					}
					if (!has_mid || !has_pl) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
					if (emid == M15_SNS_STD_MSGID_ERROR_EVENT) {
						rc = M15_RC_REMOTE_REJECT;
						goto out;
					}
					if (emid == M15_SNS_SUID_MSGID_EVENT) {
						size_t sp = 0;
						const uint8_t *dt = NULL;
						size_t dt_len = 0;
						struct m15_suid found[4];
						size_t fcnt = 0;

						while (sp < pl_len) {
							uint32_t sf = 0, sw = 0;
							if (!pb_r_tag(pl, pl_len, &sp, &sf, &sw)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
							if (sf == 1u && sw == 2u) {
								if (!pb_r_len(pl, pl_len, &sp, &dt, &dt_len)) {
									rc = M15_RC_PARSE_ERROR;
									goto out;
								}
							} else if (sf == 2u && sw == 2u) {
								const uint8_t *sb = NULL;
								size_t sl = 0;
								struct m15_suid s;
								if (!pb_r_len(pl, pl_len, &sp, &sb, &sl) ||
								    !decode_suid(sb, sl, &s)) {
									rc = M15_RC_PARSE_ERROR;
									goto out;
								}
								if (fcnt < 4u)
									found[fcnt] = s;
								fcnt++;
							} else {
								if (!pb_skip(pl, pl_len, &sp, sw)) {
									rc = M15_RC_PARSE_ERROR;
									goto out;
								}
							}
						}
						if (!dt || dt_len != 5u || memcmp(dt, "accel", 5u) != 0)
							continue;
						if (fcnt == 0u) {
							snprintf(reason, reason_cap, "accel SUID list empty (count=0)");
							rc = M15_RC_EMPTY_LIST;
							goto out;
						}
						if (fcnt != 1u) {
							snprintf(reason, reason_cap, "accel SUID not unique (count=%zu)", fcnt);
							rc = M15_RC_TARGET_MISMATCH;
							goto out;
						}
						*out_suid = found[0];
						rc = M15_RC_OK;
						goto out;
					}
				} else {
					if (!pb_skip(qi.payload, qi.payload_len, &pos, w)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
				}
			}
		}
	}

out:
	if (lookup_active)
		send_del_lookup(tr);
	free(rx);
	return rc;
}

static enum m15_accel_rc fetch_and_check_attrs(struct m15_accel_transport *tr,
					       int timeout_ms,
					       struct m15_accel_target *target)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0;
	bool lookup_active = false;
	struct m15_endpoint ep;
	int64_t deadline = tr->now_ns(tr->ctx) + (int64_t)timeout_ms * 1000000LL;
	enum m15_accel_rc rc = M15_RC_TIMEOUT;
	bool has_cid = false;
	uint64_t cid = 0;
	struct m15_qrtr_sockaddr svc_dst;

	if (m15_encode_attr_req_pb(&target->suid, pb, sizeof(pb), &pb_len) < 0 ||
	    m15_build_qmi_client_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return M15_RC_USAGE;

	rx = malloc(M15_RECV_BUF_SIZE);
	if (!rx)
		return M15_RC_TRANSPORT;

	rc = discover_endpoint(tr, deadline, &ep, &lookup_active);
	if (rc != M15_RC_OK)
		goto out;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = ep.node;
	svc_dst.sq_port = ep.port;
	if (tr->send_pkt(tr->ctx, &svc_dst, qmi, qmi_len) < 0) {
		rc = M15_RC_TRANSPORT;
		goto out;
	}

	for (;;) {
		struct m15_qrtr_sockaddr src;
		int rem = calc_rem_ms(deadline, tr->now_ns(tr->ctx));
		ssize_t n;

		if (rem <= 0) {
			rc = M15_RC_TIMEOUT;
			break;
		}
		n = tr->recv_pkt(tr->ctx, &src, rx, M15_RECV_BUF_SIZE, rem);
		if (n < 0) {
			rc = M15_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			rc = M15_RC_TIMEOUT;
			break;
		}
		if (src.sq_port == M15_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15_QRTR_CTRL_PKT_SIZE &&
			    get_le32(rx) == M15_QRTR_CMD_DEL_SERVER &&
			    get_le32(rx + 12) == ep.node &&
			    get_le32(rx + 16) == ep.port) {
				rc = M15_RC_NO_SERVICE;
				break;
			}
			continue;
		}
		if (src.sq_node != ep.node || src.sq_port != ep.port)
			continue;
		if ((size_t)n < M15_QMI_HDR_SIZE) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}
		uint8_t qt = rx[0];
		uint16_t txn = get_le16(rx + 1);
		uint16_t mid = get_le16(rx + 3);
		uint16_t mlen = get_le16(rx + 5);
		if ((size_t)M15_QMI_HDR_SIZE + mlen != (size_t)n) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}
		if (qt == M15_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;

			if (mid != M15_SNS_CLIENT_RESP_V01 || txn != 1u)
				continue;
			if (!parse_qmi_resp(rx + M15_QMI_HDR_SIZE, mlen, &qr)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			has_cid = qr.has_cid;
			cid = qr.client_id;
			if (qr.qmi_res != 0 || (qr.has_sns_res && qr.sns_res != 0)) {
				rc = M15_RC_REMOTE_REJECT;
				break;
			}
			continue;
		}
		if (qt == M15_QMI_TYPE_INDICATION &&
		    (mid == M15_SNS_CLIENT_REPORT_IND_V01 || mid == M15_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			size_t pos = 0;
			struct m15_suid src_suid = { 0, 0 };
			bool has_src = false;

			if (!parse_qmi_ind(mid, rx + M15_QMI_HDR_SIZE, mlen, &qi)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			if (has_cid && qi.client_id != cid)
				continue;

			/* Check src_suid first */
			while (pos < qi.payload_len) {
				uint32_t f = 0, w = 0;
				if (!pb_r_tag(qi.payload, qi.payload_len, &pos, &f, &w)) {
					rc = M15_RC_PARSE_ERROR;
					goto out;
				}
				if (f == 1u && w == 2u) {
					const uint8_t *sb = NULL;
					size_t sl = 0;
					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &sb, &sl) ||
					    !decode_suid(sb, sl, &src_suid)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
					has_src = true;
				} else {
					if (!pb_skip(qi.payload, qi.payload_len, &pos, w)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
				}
			}
			if (!has_src) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			if (src_suid.low != target->suid.low || src_suid.high != target->suid.high)
				continue;

			pos = 0;
			while (pos < qi.payload_len) {
				uint32_t f = 0, w = 0;
				if (!pb_r_tag(qi.payload, qi.payload_len, &pos, &f, &w)) {
					rc = M15_RC_PARSE_ERROR;
					goto out;
				}
				if (f == 2u && w == 2u) {
					const uint8_t *eb = NULL;
					size_t el = 0, epos = 0;
					uint32_t emid = 0;
					const uint8_t *pl = NULL;
					size_t pl_len = 0;
					bool has_mid = false, has_pl = false;

					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &eb, &el)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
					while (epos < el) {
						uint32_t ef = 0, ew = 0;
						if (!pb_r_tag(eb, el, &epos, &ef, &ew)) {
							rc = M15_RC_PARSE_ERROR;
							goto out;
						}
						if (ef == 1u && ew == 5u) {
							if (!pb_r_fixed32(eb, el, &epos, &emid)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
							has_mid = true;
						} else if (ef == 3u && ew == 2u) {
							if (!pb_r_len(eb, el, &epos, &pl, &pl_len)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
							has_pl = true;
						} else {
							if (!pb_skip(eb, el, &epos, ew)) {
								rc = M15_RC_PARSE_ERROR;
								goto out;
							}
						}
					}
					if (!has_mid || !has_pl) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
					if (emid == M15_SNS_STD_MSGID_ERROR_EVENT) {
						rc = M15_RC_REMOTE_REJECT;
						goto out;
					}
					if (emid == M15_SNS_STD_MSGID_ATTR_EVENT) {
						if (!parse_attr_into_target(pl, pl_len, target)) {
							rc = M15_RC_PARSE_ERROR;
							goto out;
						}
						rc = M15_RC_OK;
						goto verify_fields;
					}
				} else {
					if (!pb_skip(qi.payload, qi.payload_len, &pos, w)) {
						rc = M15_RC_PARSE_ERROR;
						goto out;
					}
				}
			}
		}
	}

verify_fields:
	if (rc == M15_RC_OK) {
		if (strcmp(target->name, "bma4xy") != 0) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "unexpected NAME='%s' (expected 'bma4xy')", target->name);
			rc = M15_RC_TARGET_MISMATCH;
		} else if (strcmp(target->vendor, "BOSCH") != 0) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "unexpected VENDOR='%s' (expected 'BOSCH')", target->vendor);
			rc = M15_RC_TARGET_MISMATCH;
		} else if (strcmp(target->type, "accel") != 0) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "unexpected TYPE='%s' (expected 'accel')", target->type);
			rc = M15_RC_TARGET_MISMATCH;
		} else if (!target->has_available || !target->available) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "AVAILABLE is not true");
			rc = M15_RC_TARGET_MISMATCH;
		} else if (!target->has_physical_sensor || !target->physical_sensor) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "PHYSICAL_SENSOR is not true");
			rc = M15_RC_TARGET_MISMATCH;
		} else if (!target->supports_25hz) {
			snprintf(target->mismatch_reason, sizeof(target->mismatch_reason),
				 "RATES does not include 25 Hz");
			rc = M15_RC_TARGET_MISMATCH;
		}
	}

out:
	if (lookup_active)
		send_del_lookup(tr);
	free(rx);
	return rc;
}

enum m15_accel_rc m15_discover_and_verify_accel(struct m15_accel_transport *tr_suid,
						struct m15_accel_transport *tr_attr,
						int timeout_ms, bool verbose,
						struct m15_endpoint *out_ep,
						struct m15_accel_target *out_target)
{
	enum m15_accel_rc rc;

	(void)verbose;
	if (!tr_suid || !tr_attr || !out_ep || !out_target)
		return M15_RC_USAGE;
	memset(out_ep, 0, sizeof(*out_ep));
	memset(out_target, 0, sizeof(*out_target));

	rc = lookup_unique_accel_suid(tr_suid, timeout_ms, out_ep, &out_target->suid,
				      out_target->mismatch_reason,
				      sizeof(out_target->mismatch_reason));
	if (rc != M15_RC_OK)
		return rc;

	return fetch_and_check_attrs(tr_attr, timeout_ms, out_target);
}

/* ---------- Physical config & Sensor event decoders ---------- */

static bool decode_phys_cfg_event(const uint8_t *buf, size_t len,
				  uint64_t dsp_ts, int64_t host_ns,
				  struct m15_phys_cfg *out)
{
	size_t pos = 0;

	memset(out, 0, sizeof(*out));
	out->received = true;
	out->dsp_ts_ticks = dsp_ts;
	out->host_mono_ns = host_ns;

	while (pos < len) {
		uint32_t f = 0, w = 0;

		if (!pb_r_tag(buf, len, &pos, &f, &w))
			return false;
		if (f == 1u && w == 5u) {
			uint32_t raw = 0;
			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			memcpy(&out->sample_rate, &raw, sizeof(out->sample_rate));
			out->has_sample_rate = true;
		} else if (f == 2u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->water_mark = (uint32_t)v;
			out->has_water_mark = true;
		} else if (f == 3u && w == 5u) {
			uint32_t raw = 0;
			float fv = 0.0f;
			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			memcpy(&fv, &raw, sizeof(fv));
			if (out->range_count < 2u)
				out->range[out->range_count++] = fv;
		} else if (f == 3u && w == 2u) {
			const uint8_t *sl = NULL;
			size_t sl_len = 0, off = 0;
			if (!pb_r_len(buf, len, &pos, &sl, &sl_len))
				return false;
			if (sl_len % 4u != 0u)
				return false;
			while (off < sl_len) {
				uint32_t raw = get_le32(sl + off);
				float fv = 0.0f;
				memcpy(&fv, &raw, sizeof(fv));
				if (out->range_count < 2u)
					out->range[out->range_count++] = fv;
				off += 4u;
			}
		} else if (f == 4u && w == 5u) {
			uint32_t raw = 0;
			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			memcpy(&out->resolution, &raw, sizeof(out->resolution));
			out->has_resolution = true;
		} else if (f == 5u && w == 2u) {
			const uint8_t *sl = NULL;
			size_t sl_len = 0;
			if (!pb_r_len(buf, len, &pos, &sl, &sl_len))
				return false;
			copy_clean_pb_str(out->op_mode, sizeof(out->op_mode), sl, sl_len);
			out->has_op_mode = true;
		} else if (f == 6u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->active_current = (uint32_t)v;
			out->has_active_current = true;
		} else if (f == 7u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->stream_is_synchronous = (v != 0);
			out->has_sync = true;
		} else if (f == 8u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->dri_enabled = (v != 0);
			out->has_dri = true;
		} else if (f == 9u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->dae_watermark = (uint32_t)v;
			out->has_dae_wm = true;
		} else if (f == 10u && w == 0u) {
			uint64_t v = 0;
			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			out->sync_ts_anchor = v;
			out->has_sync_anchor = true;
		} else {
			if (!pb_skip(buf, len, &pos, w))
				return false;
		}
	}
	return true;
}

struct decoded_sensor_ev {
	size_t data_count;
	float data[4];
	uint8_t status;
};

static bool decode_sensor_event(const uint8_t *buf, size_t len, struct decoded_sensor_ev *out)
{
	size_t pos = 0;

	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint32_t f = 0, w = 0;

		if (!pb_r_tag(buf, len, &pos, &f, &w))
			return false;
		if (f == 1u && w == 5u) {
			/* Unpacked repeated float (tag 0x0d) */
			uint32_t raw = 0;
			float fv = 0.0f;

			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			memcpy(&fv, &raw, sizeof(fv));
			if (out->data_count < 4u)
				out->data[out->data_count] = fv;
			out->data_count++;
		} else if (f == 1u && w == 2u) {
			/* Packed repeated float (tag 0x0a) */
			const uint8_t *sl = NULL;
			size_t sl_len = 0, off = 0;

			if (!pb_r_len(buf, len, &pos, &sl, &sl_len))
				return false;
			if (sl_len % 4u != 0u)
				return false;
			while (off < sl_len) {
				uint32_t raw = get_le32(sl + off);
				float fv = 0.0f;
				memcpy(&fv, &raw, sizeof(fv));
				if (out->data_count < 4u)
					out->data[out->data_count] = fv;
				out->data_count++;
				off += 4u;
			}
		} else if (f == 2u && w == 0u) {
			uint64_t st = 0;

			if (!pb_r_varint(buf, len, &pos, &st))
				return false;
			if (st > 3u)
				return false;
			out->status = (uint8_t)st;
		} else {
			if (!pb_skip(buf, len, &pos, w))
				return false;
		}
	}
	return true;
}

/* ---------- Layer 1 explicit disable + drain ---------- */

static void perform_disable_and_drain(struct m15_accel_transport *tr,
				      const struct m15_endpoint *ep,
				      const struct m15_suid *suid,
				      uint64_t client_id, bool has_cid,
				      int disable_timeout_ms, int drain_ms,
				      uint8_t *rx, struct m15_release_info *rel)
{
	uint8_t pb[256], qmi[320];
	size_t pb_len = 0, qmi_len = 0;
	struct m15_qrtr_sockaddr svc_dst;
	int64_t ack_deadline, drain_deadline;
	const uint16_t disable_txn = 2u;

	if (m15_encode_disable_req_pb(suid, pb, sizeof(pb), &pb_len) < 0 ||
	    m15_build_qmi_client_req(disable_txn, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = ep->node;
	svc_dst.sq_port = ep->port;

	if (tr->send_pkt(tr->ctx, &svc_dst, qmi, qmi_len) < 0)
		return;
	rel->disable_attempted = true;

	/* Wait bounded time for DISABLE_REQ QMI_RESP (txn=2) */
	ack_deadline = tr->now_ns(tr->ctx) + (int64_t)disable_timeout_ms * 1000000LL;
	while (!rel->disable_got_resp) {
		struct m15_qrtr_sockaddr src;
		int rem = calc_rem_ms(ack_deadline, tr->now_ns(tr->ctx));
		ssize_t n;

		if (rem <= 0)
			break;
		n = tr->recv_pkt(tr->ctx, &src, rx, M15_RECV_BUF_SIZE, rem);
		if (n <= 0)
			break;
		if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15_QMI_HDR_SIZE)
			continue;

		uint8_t qt = rx[0];
		uint16_t txn = get_le16(rx + 1);
		uint16_t mid = get_le16(rx + 3);
		uint16_t mlen = get_le16(rx + 5);
		if ((size_t)M15_QMI_HDR_SIZE + mlen != (size_t)n)
			continue;

		if (qt == M15_QMI_TYPE_RESPONSE && mid == M15_SNS_CLIENT_RESP_V01 && txn == disable_txn) {
			struct qmi_resp qr;
			if (parse_qmi_resp(rx + M15_QMI_HDR_SIZE, mlen, &qr)) {
				rel->disable_got_resp = true;
				rel->disable_qmi_res = qr.qmi_res;
				rel->disable_qmi_err = qr.qmi_err;
				rel->disable_has_sns_res = qr.has_sns_res;
				rel->disable_sns_res = qr.sns_res;
			}
		}
	}

	/* Brief bounded post-disable silence check */
	if (drain_ms > 0) {
		drain_deadline = tr->now_ns(tr->ctx) + (int64_t)drain_ms * 1000000LL;
		for (;;) {
			struct m15_qrtr_sockaddr src;
			int rem = calc_rem_ms(drain_deadline, tr->now_ns(tr->ctx));
			ssize_t n;

			if (rem <= 0)
				break;
			n = tr->recv_pkt(tr->ctx, &src, rx, M15_RECV_BUF_SIZE, rem);
			if (n <= 0)
				break;
			if (src.sq_node != ep->node || src.sq_port != ep->port ||
			    (size_t)n < M15_QMI_HDR_SIZE)
				continue;
			uint8_t qt = rx[0];
			uint16_t mid = get_le16(rx + 3);
			uint16_t mlen = get_le16(rx + 5);
			if ((size_t)M15_QMI_HDR_SIZE + mlen != (size_t)n)
				continue;
			if (qt == M15_QMI_TYPE_INDICATION &&
			    (mid == M15_SNS_CLIENT_REPORT_IND_V01 ||
			     mid == M15_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
				struct qmi_ind qi;
				if (parse_qmi_ind(mid, rx + M15_QMI_HDR_SIZE, mlen, &qi) &&
				    (!has_cid || qi.client_id == client_id)) {
					rel->post_disable_trailing_events++;
				}
			}
		}
	}
}

/* ---------- Bounded 25 Hz capture stream ---------- */

enum m15_accel_rc m15_capture_accel_stream(struct m15_accel_transport *tr,
					   const struct m15_accel_target *target,
					   const struct m15_capture_opts *opts,
					   struct m15_accel_sample *samples,
					   size_t *out_count,
					   struct m15_accel_summary *summary)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0, count = 0;
	bool lookup_active = false;
	bool config_sent = false;
	bool has_cid = false;
	int64_t start_ns, end_deadline_ns, first_deadline_ns, last_sample_ns = 0;
	enum m15_accel_rc rc = M15_RC_OK;
	struct m15_qrtr_sockaddr svc_dst;

	if (!tr || !target || !opts || !samples || !out_count || !summary)
		return M15_RC_USAGE;
	if (fabsf(opts->rate_hz - M15_ACCEL_ALLOWED_RATE_HZ) > 1e-3f)
		return M15_RC_USAGE;
	if (opts->max_samples < M15_ACCEL_MIN_SAMPLES || opts->max_samples > M15_ACCEL_MAX_SAMPLES)
		return M15_RC_USAGE;

	*out_count = 0;
	memset(summary, 0, sizeof(*summary));
	snprintf(summary->source_label, sizeof(summary->source_label), "LIVE");
	summary->target = *target;
	summary->tick_hz = tr->tick_hz;
	summary->tick_hz_source = tr->tick_hz_source ? tr->tick_hz_source : "UNKNOWN";
	summary->requested_rate_hz = opts->rate_hz;

	if (m15_encode_sensor_config_pb(&target->suid, opts->rate_hz, pb, sizeof(pb), &pb_len) < 0 ||
	    m15_build_qmi_client_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return (summary->rc = M15_RC_USAGE);

	rx = malloc(M15_RECV_BUF_SIZE);
	if (!rx)
		return (summary->rc = M15_RC_TRANSPORT);

	start_ns = tr->now_ns(tr->ctx);
	rc = discover_endpoint(tr, start_ns + (int64_t)opts->lookup_timeout_ms * 1000000LL,
			       &summary->endpoint, &lookup_active);
	if (rc != M15_RC_OK)
		goto cleanup;
	summary->has_endpoint = true;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = summary->endpoint.node;
	svc_dst.sq_port = summary->endpoint.port;

	start_ns = tr->now_ns(tr->ctx);
	if (tr->send_pkt(tr->ctx, &svc_dst, qmi, qmi_len) < 0) {
		rc = M15_RC_TRANSPORT;
		goto cleanup;
	}
	config_sent = true;

	end_deadline_ns = start_ns + (int64_t)opts->duration_ms * 1000000LL;
	first_deadline_ns = start_ns + (int64_t)opts->first_timeout_ms * 1000000LL;

	for (;;) {
		struct m15_qrtr_sockaddr src;
		int64_t now_ns, cur_deadline;
		int rem;
		ssize_t n;

		if (opts->stop_flag && *opts->stop_flag != 0) {
			summary->release.stop_signal = (int)(*opts->stop_flag);
			rc = M15_RC_INTERRUPTED;
			break;
		}
		if (count >= opts->max_samples) {
			summary->hit_sample_limit = true;
			rc = M15_RC_OK;
			break;
		}

		now_ns = tr->now_ns(tr->ctx);
		if (now_ns >= end_deadline_ns) {
			rc = (count > 0) ? M15_RC_OK : M15_RC_TIMEOUT;
			break;
		}

		cur_deadline = end_deadline_ns;
		if (count == 0) {
			if (first_deadline_ns < cur_deadline)
				cur_deadline = first_deadline_ns;
		} else {
			int64_t idle_dl = last_sample_ns + (int64_t)opts->idle_timeout_ms * 1000000LL;
			if (idle_dl < cur_deadline)
				cur_deadline = idle_dl;
		}

		rem = calc_rem_ms(cur_deadline, now_ns);
		if (rem <= 0) {
			if (count == 0) {
				rc = M15_RC_TIMEOUT;
			} else if (now_ns < end_deadline_ns) {
				summary->idle_timed_out = true;
				rc = M15_RC_TIMEOUT;
			} else {
				rc = M15_RC_OK;
			}
			break;
		}

		n = tr->recv_pkt(tr->ctx, &src, rx, M15_RECV_BUF_SIZE, rem);
		if (n < 0) {
			if (n == -EINTR && opts->stop_flag && *opts->stop_flag != 0) {
				summary->release.stop_signal = (int)(*opts->stop_flag);
				rc = M15_RC_INTERRUPTED;
				break;
			}
			rc = M15_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			now_ns = tr->now_ns(tr->ctx);
			if (opts->stop_flag && *opts->stop_flag != 0) {
				summary->release.stop_signal = (int)(*opts->stop_flag);
				rc = M15_RC_INTERRUPTED;
				break;
			}
			if (count == 0) {
				rc = M15_RC_TIMEOUT;
				break;
			}
			if (now_ns >= end_deadline_ns) {
				rc = M15_RC_OK;
				break;
			}
			summary->idle_timed_out = true;
			rc = M15_RC_TIMEOUT;
			break;
		}

		int64_t recv_ns = tr->now_ns(tr->ctx);

		if (src.sq_port == M15_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15_QRTR_CTRL_PKT_SIZE &&
			    get_le32(rx) == M15_QRTR_CMD_DEL_SERVER &&
			    get_le32(rx + 12) == summary->endpoint.node &&
			    get_le32(rx + 16) == summary->endpoint.port) {
				summary->del_server_seen = true;
				rc = M15_RC_NO_SERVICE;
				break;
			}
			summary->ignored_packets++;
			continue;
		}

		if (src.sq_node != summary->endpoint.node || src.sq_port != summary->endpoint.port) {
			summary->ignored_packets++;
			continue;
		}
		if ((size_t)n < M15_QMI_HDR_SIZE) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}

		uint8_t qt = rx[0];
		uint16_t txn = get_le16(rx + 1);
		uint16_t mid = get_le16(rx + 3);
		uint16_t mlen = get_le16(rx + 5);
		if ((size_t)M15_QMI_HDR_SIZE + mlen != (size_t)n) {
			rc = M15_RC_PARSE_ERROR;
			break;
		}

		if (qt == M15_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;

			if (mid != M15_SNS_CLIENT_RESP_V01 || txn != 1u) {
				summary->ignored_packets++;
				continue;
			}
			if (!parse_qmi_resp(rx + M15_QMI_HDR_SIZE, mlen, &qr)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			summary->got_config_resp = true;
			summary->config_qmi_res = qr.qmi_res;
			summary->config_qmi_err = qr.qmi_err;
			has_cid = qr.has_cid;
			summary->client_id = qr.client_id;
			summary->config_sns_res = qr.sns_res;

			if (qr.qmi_res != 0 || (qr.has_sns_res && qr.sns_res != 0)) {
				rc = M15_RC_REMOTE_REJECT;
				break;
			}
			/* Never treat QMI RESP ACK as sample reception */
			continue;
		}

		if (qt == M15_QMI_TYPE_INDICATION &&
		    (mid == M15_SNS_CLIENT_REPORT_IND_V01 || mid == M15_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			struct m15_suid src_suid = { 0, 0 };
			bool has_src = false;
			size_t pos = 0, sensor_ev_in_batch = 0;

			if (!parse_qmi_ind(mid, rx + M15_QMI_HDR_SIZE, mlen, &qi)) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			if (has_cid && qi.client_id != summary->client_id) {
				summary->ignored_packets++;
				continue;
			}

			/* Pass 1: check src_suid and count sensor events in this batch */
			while (pos < qi.payload_len) {
				uint32_t f = 0, w = 0;
				if (!pb_r_tag(qi.payload, qi.payload_len, &pos, &f, &w)) {
					rc = M15_RC_PARSE_ERROR;
					goto cleanup;
				}
				if (f == 1u && w == 2u) {
					const uint8_t *sb = NULL;
					size_t sl = 0;
					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &sb, &sl) ||
					    !decode_suid(sb, sl, &src_suid)) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}
					has_src = true;
				} else if (f == 2u && w == 2u) {
					const uint8_t *eb = NULL;
					size_t el = 0, epos = 0;
					uint32_t emid = 0;
					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &eb, &el)) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}
					while (epos < el) {
						uint32_t ef = 0, ew = 0;
						if (!pb_r_tag(eb, el, &epos, &ef, &ew)) {
							rc = M15_RC_PARSE_ERROR;
							goto cleanup;
						}
						if (ef == 1u && ew == 5u) {
							if (!pb_r_fixed32(eb, el, &epos, &emid)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
						} else {
							if (!pb_skip(eb, el, &epos, ew)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
						}
					}
					if (emid == M15_SNS_STD_SENSOR_MSGID_EVENT)
						sensor_ev_in_batch++;
				} else {
					if (!pb_skip(qi.payload, qi.payload_len, &pos, w)) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}
				}
			}

			if (!has_src) {
				rc = M15_RC_PARSE_ERROR;
				break;
			}
			if (src_suid.low != target->suid.low || src_suid.high != target->suid.high) {
				summary->ignored_packets++;
				continue;
			}

			uint32_t batch_seq = 0;
			uint32_t batch_idx = 0;
			if (sensor_ev_in_batch > 0) {
				summary->qmi_batches++;
				batch_seq = (uint32_t)summary->qmi_batches;
				if (sensor_ev_in_batch > summary->max_batch_len)
					summary->max_batch_len = sensor_ev_in_batch;
			}

			/* Pass 2: process every repeated event in arrival order */
			pos = 0;
			while (pos < qi.payload_len) {
				uint32_t f = 0, w = 0;
				if (!pb_r_tag(qi.payload, qi.payload_len, &pos, &f, &w)) {
					rc = M15_RC_PARSE_ERROR;
					goto cleanup;
				}
				if (f == 2u && w == 2u) {
					const uint8_t *eb = NULL;
					size_t el = 0, epos = 0;
					uint32_t emid = 0;
					uint64_t ets = 0;
					const uint8_t *pl = NULL;
					size_t pl_len = 0;
					bool has_mid = false, has_ts = false, has_pl = false;

					if (!pb_r_len(qi.payload, qi.payload_len, &pos, &eb, &el)) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}
					while (epos < el) {
						uint32_t ef = 0, ew = 0;
						if (!pb_r_tag(eb, el, &epos, &ef, &ew)) {
							rc = M15_RC_PARSE_ERROR;
							goto cleanup;
						}
						if (ef == 1u && ew == 5u) {
							if (!pb_r_fixed32(eb, el, &epos, &emid)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
							has_mid = true;
						} else if (ef == 2u && ew == 1u) {
							if (!pb_r_fixed64(eb, el, &epos, &ets)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
							has_ts = true;
						} else if (ef == 3u && ew == 2u) {
							if (!pb_r_len(eb, el, &epos, &pl, &pl_len)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
							has_pl = true;
						} else {
							if (!pb_skip(eb, el, &epos, ew)) {
								rc = M15_RC_PARSE_ERROR;
								goto cleanup;
							}
						}
					}
					if (!has_mid || !has_ts || !has_pl) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}

					if (emid == M15_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT) {
						if (!decode_phys_cfg_event(pl, pl_len, ets, recv_ns,
									   &summary->phys_cfg)) {
							rc = M15_RC_PARSE_ERROR;
							goto cleanup;
						}
					} else if (emid == M15_SNS_STD_MSGID_ERROR_EVENT) {
						uint64_t ecode = 0;
						if (!decode_error_event(pl, pl_len, &ecode)) {
							rc = M15_RC_PARSE_ERROR;
							goto cleanup;
						}
						summary->got_error_event = true;
						summary->error_code = ecode;
						rc = M15_RC_REMOTE_REJECT;
						goto cleanup;
					} else if (emid == M15_SNS_STD_SENSOR_MSGID_EVENT) {
						struct decoded_sensor_ev sev;
						if (!decode_sensor_event(pl, pl_len, &sev)) {
							rc = M15_RC_PARSE_ERROR;
							goto cleanup;
						}
						if (sev.data_count != 3u) {
							summary->bad_len_events++;
							batch_idx++;
							continue;
						}
						if (!isfinite(sev.data[0]) || !isfinite(sev.data[1]) ||
						    !isfinite(sev.data[2])) {
							summary->nonfinite_events++;
							batch_idx++;
							continue;
						}
						if (count < opts->max_samples) {
							struct m15_accel_sample *s = &samples[count];
							s->sample_idx = (uint32_t)count;
							s->batch_seq = batch_seq;
							s->batch_idx = batch_idx;
							s->batch_len = (uint32_t)sensor_ev_in_batch;
							s->dsp_ts_ticks = ets;
							s->host_mono_ns = recv_ns;
							s->status = sev.status;
							s->ax = sev.data[0];
							s->ay = sev.data[1];
							s->az = sev.data[2];
							count++;
							last_sample_ns = recv_ns;
						} else {
							summary->hit_sample_limit = true;
						}
						batch_idx++;
					} else {
						summary->ignored_events++;
					}
				} else {
					if (!pb_skip(qi.payload, qi.payload_len, &pos, w)) {
						rc = M15_RC_PARSE_ERROR;
						goto cleanup;
					}
				}
			}
			continue;
		}

		summary->ignored_packets++;
	}

cleanup:
	if (config_sent && summary->has_endpoint && !summary->del_server_seen) {
		perform_disable_and_drain(tr, &summary->endpoint, &target->suid,
					  summary->client_id, has_cid,
					  opts->disable_timeout_ms, opts->drain_ms,
					  rx, &summary->release);
	}
	if (lookup_active) {
		send_del_lookup(tr);
		summary->release.del_lookup_sent = true;
	}
	free(rx);

	*out_count = count;
	m15_compute_summary(samples, count, start_ns,
			    summary->tick_hz, summary->tick_hz_source,
			    opts->rate_hz, summary);
	summary->rc = rc;
	return rc;
}

/* ---------- Summary statistics ---------- */

static int cmp_double(const void *a, const void *b)
{
	double da = *(const double *)a;
	double db = *(const double *)b;
	return (da > db) - (da < db);
}

void m15_compute_summary(const struct m15_accel_sample *samples, size_t count,
			 int64_t capture_start_ns,
			 uint64_t tick_hz, const char *tick_hz_source,
			 float requested_rate_hz,
			 struct m15_accel_summary *s)
{
	size_t i, pos_dt_count = 0;
	double *pos_dts = NULL;
	double sum_x = 0.0, sum_y = 0.0, sum_z = 0.0, sum_n = 0.0;
	double n_min = 0.0, n_max = 0.0;
	double expected_dt_ms = (requested_rate_hz > 0.0f) ? (1000.0 / (double)requested_rate_hz) : 40.0;

	s->valid_samples = count;
	s->tick_hz = tick_hz > 0 ? tick_hz : 19200000ULL;
	s->tick_hz_source = tick_hz_source ? tick_hz_source : "UNKNOWN";
	s->requested_rate_hz = requested_rate_hz;
	memset(s->status_counts, 0, sizeof(s->status_counts));
	s->ts_backward_count = 0;
	s->ts_duplicate_count = 0;
	s->est_missed_frames = 0;
	s->dt_min_ms = s->dt_p50_ms = s->dt_p95_ms = s->dt_max_ms = 0.0;
	s->first_frame_ms = s->host_span_ms = s->dsp_span_ms = 0.0;
	s->observed_tick_hz = s->clock_drift_pct = 0.0;
	s->effective_dsp_hz = s->effective_host_hz = 0.0;
	s->mean_ax = s->mean_ay = s->mean_az = 0.0;
	s->std_ax = s->std_ay = s->std_az = 0.0;
	s->norm_mean = s->norm_min = s->norm_max = s->norm_std = 0.0;
	snprintf(s->unit_verdict, sizeof(s->unit_verdict), "NO_SAMPLES");

	if (count == 0)
		return;

	if (s->qmi_batches == 0) {
		/* Reconstruct batch stats during offline CSV replay */
		uint32_t prev_bseq = 0;
		for (i = 0; i < count; i++) {
			if (samples[i].batch_seq != prev_bseq) {
				s->qmi_batches++;
				prev_bseq = samples[i].batch_seq;
			}
			if (samples[i].batch_len > s->max_batch_len)
				s->max_batch_len = samples[i].batch_len;
		}
	}
	if (s->qmi_batches > 0)
		s->avg_batch_len = (double)count / (double)s->qmi_batches;

	if (capture_start_ns > 0 && samples[0].host_mono_ns >= capture_start_ns)
		s->first_frame_ms = (double)(samples[0].host_mono_ns - capture_start_ns) / 1e6;

	if (count > 1)
		pos_dts = malloc((count - 1u) * sizeof(double));

	for (i = 0; i < count; i++) {
		double ax = (double)samples[i].ax;
		double ay = (double)samples[i].ay;
		double az = (double)samples[i].az;
		double nm = sqrt(ax * ax + ay * ay + az * az);

		if (samples[i].status < 4u)
			s->status_counts[samples[i].status]++;

		sum_x += ax;
		sum_y += ay;
		sum_z += az;
		sum_n += nm;
		if (i == 0 || nm < n_min)
			n_min = nm;
		if (i == 0 || nm > n_max)
			n_max = nm;

		if (i > 0) {
			if (samples[i].dsp_ts_ticks < samples[i - 1u].dsp_ts_ticks) {
				s->ts_backward_count++;
			} else if (samples[i].dsp_ts_ticks == samples[i - 1u].dsp_ts_ticks) {
				s->ts_duplicate_count++;
			} else {
				uint64_t dt_ticks = samples[i].dsp_ts_ticks - samples[i - 1u].dsp_ts_ticks;
				double dt_ms = (double)dt_ticks * 1000.0 / (double)s->tick_hz;
				if (pos_dts)
					pos_dts[pos_dt_count++] = dt_ms;
				if (dt_ms > expected_dt_ms * 1.5) {
					long steps = lround(dt_ms / expected_dt_ms);
					if (steps > 1)
						s->est_missed_frames += (size_t)(steps - 1);
				}
			}
		}
	}

	s->mean_ax = sum_x / (double)count;
	s->mean_ay = sum_y / (double)count;
	s->mean_az = sum_z / (double)count;
	s->norm_mean = sum_n / (double)count;
	s->norm_min = n_min;
	s->norm_max = n_max;

	if (count > 1) {
		double vx = 0.0, vy = 0.0, vz = 0.0, vn = 0.0;
		for (i = 0; i < count; i++) {
			double ax = (double)samples[i].ax;
			double ay = (double)samples[i].ay;
			double az = (double)samples[i].az;
			double nm = sqrt(ax * ax + ay * ay + az * az);
			vx += (ax - s->mean_ax) * (ax - s->mean_ax);
			vy += (ay - s->mean_ay) * (ay - s->mean_ay);
			vz += (az - s->mean_az) * (az - s->mean_az);
			vn += (nm - s->norm_mean) * (nm - s->norm_mean);
		}
		s->std_ax = sqrt(vx / (double)count);
		s->std_ay = sqrt(vy / (double)count);
		s->std_az = sqrt(vz / (double)count);
		s->norm_std = sqrt(vn / (double)count);

		if (samples[count - 1u].host_mono_ns > samples[0].host_mono_ns) {
			s->host_span_ms =
				(double)(samples[count - 1u].host_mono_ns - samples[0].host_mono_ns) / 1e6;
			s->effective_host_hz = (double)(count - 1u) / (s->host_span_ms / 1000.0);
		}
		if (samples[count - 1u].dsp_ts_ticks > samples[0].dsp_ts_ticks) {
			uint64_t span_ticks = samples[count - 1u].dsp_ts_ticks - samples[0].dsp_ts_ticks;
			s->dsp_span_ms = (double)span_ticks * 1000.0 / (double)s->tick_hz;
			s->effective_dsp_hz = (double)(count - 1u) / (s->dsp_span_ms / 1000.0);
			if (s->host_span_ms > 50.0) {
				s->observed_tick_hz = (double)span_ticks / (s->host_span_ms / 1000.0);
				s->clock_drift_pct =
					100.0 * (s->observed_tick_hz - (double)s->tick_hz) / (double)s->tick_hz;
			}
		}
	}

	if (pos_dts && pos_dt_count > 0) {
		qsort(pos_dts, pos_dt_count, sizeof(double), cmp_double);
		s->dt_min_ms = pos_dts[0];
		s->dt_p50_ms = pos_dts[(pos_dt_count - 1u) / 2u];
		s->dt_p95_ms = pos_dts[((pos_dt_count - 1u) * 95u) / 100u];
		s->dt_max_ms = pos_dts[pos_dt_count - 1u];
	}
	free(pos_dts);

	if (s->norm_mean >= 9.0 && s->norm_mean <= 11.0)
		snprintf(s->unit_verdict, sizeof(s->unit_verdict), "CONSISTENT_WITH_MPS2_GRAVITY");
	else if (s->norm_mean >= 0.85 && s->norm_mean <= 1.15)
		snprintf(s->unit_verdict, sizeof(s->unit_verdict), "WARN_LOOKS_LIKE_G_NOT_MPS2");
	else
		snprintf(s->unit_verdict, sizeof(s->unit_verdict), "OUT_OF_GRAVITY_RANGE_9_TO_11");
}

/* ---------- CSV write & read ---------- */

int m15_write_csv(const char *path, const struct m15_accel_summary *s,
		  const struct m15_accel_sample *samples, size_t count)
{
	FILE *fp;
	size_t i;
	uint64_t t0_ticks = (count > 0) ? samples[0].dsp_ts_ticks : 0;
	int64_t h0_ns = (count > 0) ? samples[0].host_mono_ns : 0;

	if (!path || !s)
		return -EINVAL;
	fp = fopen(path, "w");
	if (!fp)
		return -errno;

	fprintf(fp, "# m15-ssc-accel csv v1\n");
	fprintf(fp, "# source=%s\n", s->source_label[0] ? s->source_label : "LIVE");
	fprintf(fp, "# suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s\n",
		s->target.suid.high, s->target.suid.low,
		s->target.name[0] ? s->target.name : "unknown",
		s->target.vendor[0] ? s->target.vendor : "unknown");
	fprintf(fp, "# rate_hz=%.3f tick_hz=%" PRIu64 " tick_hz_source=%s orient_applied=0\n",
		(double)s->requested_rate_hz, s->tick_hz,
		s->tick_hz_source ? s->tick_hz_source : "UNKNOWN");
	if (s->phys_cfg.received) {
		fprintf(fp, "# phys_cfg sample_rate=%.3f wm=%u op_mode=%s dri=%d\n",
			(double)s->phys_cfg.sample_rate, s->phys_cfg.water_mark,
			s->phys_cfg.has_op_mode ? s->phys_cfg.op_mode : "-",
			s->phys_cfg.dri_enabled ? 1 : 0);
	}
	fprintf(fp, "sample_idx,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,ax,ay,az,norm\n");

	for (i = 0; i < count; i++) {
		const struct m15_accel_sample *p = &samples[i];
		double dsp_rel_ms = (double)((int64_t)(p->dsp_ts_ticks - t0_ticks)) * 1000.0 /
				    (double)(s->tick_hz > 0 ? s->tick_hz : 19200000ULL);
		double host_rel_ms = (double)(p->host_mono_ns - h0_ns) / 1e6;
		double nm = sqrt((double)p->ax * p->ax + (double)p->ay * p->ay + (double)p->az * p->az);

		fprintf(fp, "%u,%u,%u,%u,%" PRIu64 ",%.3f,%" PRId64 ",%.3f,%u,%.6f,%.6f,%.6f,%.6f\n",
			p->sample_idx, p->batch_seq, p->batch_idx, p->batch_len,
			p->dsp_ts_ticks, dsp_rel_ms, p->host_mono_ns, host_rel_ms,
			(unsigned int)p->status,
			(double)p->ax, (double)p->ay, (double)p->az, nm);
	}

	if (fclose(fp) != 0)
		return -errno;
	return 0;
}

int m15_read_csv(const char *path, struct m15_accel_sample *samples, size_t max_samples,
		 size_t *out_count, uint64_t *out_tick_hz, char *out_source, size_t source_cap)
{
	FILE *fp;
	char line[512];
	size_t count = 0;

	if (!path || !samples || !out_count)
		return -EINVAL;
	fp = fopen(path, "r");
	if (!fp)
		return -errno;

	if (out_tick_hz)
		*out_tick_hz = 0;
	if (out_source && source_cap > 0)
		snprintf(out_source, source_cap, "REPLAY");

	while (fgets(line, sizeof(line), fp)) {
		if (line[0] == '#') {
			const char *tk = strstr(line, " tick_hz=");
			if (tk && out_tick_hz) {
				unsigned long long v = strtoull(tk + 9, NULL, 10);
				if (v > 0)
					*out_tick_hz = (uint64_t)v;
			}
			if (strncmp(line, "# source=", 9) == 0 && out_source && source_cap > 0) {
				char tmp[32];
				if (sscanf(line + 9, "%31s", tmp) == 1)
					snprintf(out_source, source_cap, "%s", tmp);
			}
			continue;
		}
		if (strncmp(line, "sample_idx,", 11) == 0 || line[0] == '\n' || line[0] == '\r')
			continue;

		struct m15_accel_sample s;
		unsigned int st = 0;
		double dsp_rel = 0.0, host_rel = 0.0, ax = 0.0, ay = 0.0, az = 0.0, nm = 0.0;
		int matched = sscanf(line,
				     "%u,%u,%u,%u,%" SCNu64 ",%lf,%" SCNd64 ",%lf,%u,%lf,%lf,%lf,%lf",
				     &s.sample_idx, &s.batch_seq, &s.batch_idx, &s.batch_len,
				     &s.dsp_ts_ticks, &dsp_rel, &s.host_mono_ns, &host_rel,
				     &st, &ax, &ay, &az, &nm);
		if (matched < 12) {
			fclose(fp);
			return -EINVAL;
		}
		if (!isfinite(ax) || !isfinite(ay) || !isfinite(az))
			continue;
		s.status = (uint8_t)st;
		s.ax = (float)ax;
		s.ay = (float)ay;
		s.az = (float)az;
		if (count < max_samples)
			samples[count++] = s;
	}
	fclose(fp);
	*out_count = count;
	return 0;
}

/* ---------- Offline 6-face orientation analysis ---------- */

static const char *const k_face_names[6] = {
	"face_up", "face_down", "face_left", "face_right", "face_top", "face_bottom"
};

static void analyze_one_face(const char *face_name, const char *path,
			     int trim_ms, int min_stable_ms,
			     uint64_t override_tick_hz,
			     struct m15_face_stats *st)
{
	struct m15_accel_sample *buf;
	size_t total = 0, i, stable = 0;
	uint64_t csv_tick_hz = 0, tick_hz;
	uint64_t t_start, t_end, trim_ticks;
	double sx = 0.0, sy = 0.0, sz = 0.0;
	double vx = 0.0, vy = 0.0, vz = 0.0;
	double means[3], abs_m[3];
	int err;

	memset(st, 0, sizeof(*st));
	st->face_name = face_name;
	snprintf(st->path, sizeof(st->path), "%s", path ? path : "");

	buf = malloc(M15_ACCEL_MAX_SAMPLES * sizeof(*buf));
	if (!buf) {
		snprintf(st->fail_reason, sizeof(st->fail_reason), "OOM");
		return;
	}

	err = m15_read_csv(path, buf, M15_ACCEL_MAX_SAMPLES, &total, &csv_tick_hz, NULL, 0);
	if (err < 0) {
		snprintf(st->fail_reason, sizeof(st->fail_reason), "read CSV failed: %s", strerror(-err));
		free(buf);
		return;
	}
	st->loaded = true;
	st->total_samples = total;

	if (total < 10u) {
		snprintf(st->fail_reason, sizeof(st->fail_reason), "too few samples (%zu)", total);
		free(buf);
		return;
	}

	tick_hz = override_tick_hz > 0 ? override_tick_hz
				       : (csv_tick_hz > 0 ? csv_tick_hz : m15_detect_tick_hz(NULL));
	trim_ticks = (uint64_t)trim_ms * (tick_hz / 1000ULL);
	t_start = buf[0].dsp_ts_ticks + trim_ticks;
	t_end = (buf[total - 1u].dsp_ts_ticks > trim_ticks)
			? (buf[total - 1u].dsp_ts_ticks - trim_ticks)
			: 0;

	if (t_end <= t_start) {
		snprintf(st->fail_reason, sizeof(st->fail_reason),
			 "capture shorter than 2*trim_ms (%d ms)", trim_ms);
		free(buf);
		return;
	}

	uint64_t first_kept = 0, last_kept = 0;
	for (i = 0; i < total; i++) {
		if (buf[i].dsp_ts_ticks < t_start || buf[i].dsp_ts_ticks > t_end)
			continue;
		if (stable == 0)
			first_kept = buf[i].dsp_ts_ticks;
		last_kept = buf[i].dsp_ts_ticks;
		sx += (double)buf[i].ax;
		sy += (double)buf[i].ay;
		sz += (double)buf[i].az;
		stable++;
	}

	st->stable_samples = stable;
	if (stable < 10u || last_kept <= first_kept) {
		snprintf(st->fail_reason, sizeof(st->fail_reason),
			 "too few stable samples after trim (%zu)", stable);
		free(buf);
		return;
	}
	st->stable_duration_ms = (double)(last_kept - first_kept) * 1000.0 / (double)tick_hz;
	st->mean_ax = sx / (double)stable;
	st->mean_ay = sy / (double)stable;
	st->mean_az = sz / (double)stable;

	for (i = 0; i < total; i++) {
		if (buf[i].dsp_ts_ticks < t_start || buf[i].dsp_ts_ticks > t_end)
			continue;
		vx += ((double)buf[i].ax - st->mean_ax) * ((double)buf[i].ax - st->mean_ax);
		vy += ((double)buf[i].ay - st->mean_ay) * ((double)buf[i].ay - st->mean_ay);
		vz += ((double)buf[i].az - st->mean_az) * ((double)buf[i].az - st->mean_az);
	}
	st->std_ax = sqrt(vx / (double)stable);
	st->std_ay = sqrt(vy / (double)stable);
	st->std_az = sqrt(vz / (double)stable);
	st->norm_mean = sqrt(st->mean_ax * st->mean_ax +
			     st->mean_ay * st->mean_ay +
			     st->mean_az * st->mean_az);

	means[0] = st->mean_ax;
	means[1] = st->mean_ay;
	means[2] = st->mean_az;
	abs_m[0] = fabs(means[0]);
	abs_m[1] = fabs(means[1]);
	abs_m[2] = fabs(means[2]);

	int best = 0;
	if (abs_m[1] > abs_m[best])
		best = 1;
	if (abs_m[2] > abs_m[best])
		best = 2;
	st->dom_axis = best;
	st->dom_sign = (means[best] >= 0.0) ? +1 : -1;
	st->dom_ratio = (st->norm_mean > 1e-6) ? (abs_m[best] / st->norm_mean) : 0.0;

	if (st->stable_duration_ms < (double)min_stable_ms) {
		snprintf(st->fail_reason, sizeof(st->fail_reason),
			 "stable window %.1f ms < min %d ms", st->stable_duration_ms, min_stable_ms);
	} else if (st->norm_mean < 9.0 || st->norm_mean > 11.0) {
		snprintf(st->fail_reason, sizeof(st->fail_reason),
			 "gravity norm %.3f outside [9.0, 11.0] m/s^2", st->norm_mean);
	} else if (st->dom_ratio < 0.90) {
		snprintf(st->fail_reason, sizeof(st->fail_reason),
			 "dominant axis ratio %.3f < 0.90 (tilted/unstable)", st->dom_ratio);
	} else {
		st->valid = true;
	}

	free(buf);
}

enum m15_accel_rc m15_analyze_sixface(const char *const face_paths[6],
				      int trim_ms, int min_stable_ms,
				      uint64_t override_tick_hz,
				      struct m15_sixface_report *r)
{
	int i;
	bool all_valid = true;
	bool axis_used[3] = { false, false, false };

	if (!face_paths || !r)
		return M15_RC_USAGE;
	memset(r, 0, sizeof(*r));

	for (i = 0; i < 6; i++) {
		analyze_one_face(k_face_names[i], face_paths[i], trim_ms, min_stable_ms,
				 override_tick_hz, &r->faces[i]);
		if (!r->faces[i].valid)
			all_valid = false;
	}

	r->pair_up_down_ok = r->faces[0].valid && r->faces[1].valid &&
			     r->faces[0].dom_axis == r->faces[1].dom_axis &&
			     r->faces[0].dom_sign == -r->faces[1].dom_sign;
	r->pair_left_right_ok = r->faces[2].valid && r->faces[3].valid &&
				r->faces[2].dom_axis == r->faces[3].dom_axis &&
				r->faces[2].dom_sign == -r->faces[3].dom_sign;
	r->pair_top_bottom_ok = r->faces[4].valid && r->faces[5].valid &&
				r->faces[4].dom_axis == r->faces[5].dom_axis &&
				r->faces[4].dom_sign == -r->faces[5].dom_sign;

	if (r->pair_up_down_ok && r->pair_left_right_ok && r->pair_top_bottom_ok) {
		axis_used[r->faces[0].dom_axis] = true;
		axis_used[r->faces[2].dom_axis] = true;
		axis_used[r->faces[4].dom_axis] = true;
		r->axes_orthogonal_ok = axis_used[0] && axis_used[1] && axis_used[2];
	}

	r->pass = all_valid && r->pair_up_down_ok && r->pair_left_right_ok &&
		  r->pair_top_bottom_ok && r->axes_orthogonal_ok;

	if (r->pass) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "PASS all 6 faces valid (9-11 m/s^2, 3 opposing orthogonal pairs)");
		return M15_RC_OK;
	}

	snprintf(r->verdict, sizeof(r->verdict),
		 "FAIL all_valid=%d pairs=(ud:%d lr:%d tb:%d) orthogonal=%d",
		 all_valid ? 1 : 0, r->pair_up_down_ok ? 1 : 0,
		 r->pair_left_right_ok ? 1 : 0, r->pair_top_bottom_ok ? 1 : 0,
		 r->axes_orthogonal_ok ? 1 : 0);
	return M15_RC_ANALYSIS_FAIL;
}

/* ---------- Real Linux AF_QIPCRTR transport ---------- */

struct qrtr_ctx {
	int fd;
};

static int qrtr_send(void *vctx, const struct m15_qrtr_sockaddr *dst,
		     const uint8_t *buf, size_t len)
{
	struct qrtr_ctx *c = vctx;
	ssize_t n = sendto(c->fd, buf, len, 0, (const struct sockaddr *)dst, sizeof(*dst));

	if (n < 0)
		return -errno;
	return ((size_t)n == len) ? 0 : -EIO;
}

static ssize_t qrtr_recv(void *vctx, struct m15_qrtr_sockaddr *src,
			 uint8_t *buf, size_t cap, int timeout_ms)
{
	struct qrtr_ctx *c = vctx;
	struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
	socklen_t slen = sizeof(*src);
	int prc;
	ssize_t n;

	prc = poll(&pfd, 1, timeout_ms);
	if (prc < 0)
		return -errno;
	if (prc == 0)
		return 0;

	memset(src, 0, sizeof(*src));
	n = recvfrom(c->fd, buf, cap, 0, (struct sockaddr *)src, &slen);
	if (n < 0)
		return -errno;
	return n;
}

static int64_t qrtr_now_ns(void *vctx)
{
	struct timespec ts;

	(void)vctx;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void qrtr_close(void *vctx)
{
	struct qrtr_ctx *c = vctx;

	if (!c)
		return;
	if (c->fd >= 0) {
		close(c->fd);
		c->fd = -1;
	}
	free(c);
}

int m15_open_qrtr_transport(struct m15_accel_transport *tr)
{
	struct qrtr_ctx *c;
	struct m15_qrtr_sockaddr self;
	socklen_t slen = sizeof(self);
	int fd;

	if (!tr)
		return -EINVAL;
	memset(tr, 0, sizeof(*tr));

	fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0)
		return -errno;

	memset(&self, 0, sizeof(self));
	if (getsockname(fd, (struct sockaddr *)&self, &slen) < 0) {
		int err = errno;
		close(fd);
		return -err;
	}

	c = malloc(sizeof(*c));
	if (!c) {
		close(fd);
		return -ENOMEM;
	}
	c->fd = fd;

	tr->ctx = c;
	tr->local_node = self.sq_node;
	tr->local_port = self.sq_port;
	tr->tick_hz = m15_detect_tick_hz(&tr->tick_hz_source);
	tr->send_pkt = qrtr_send;
	tr->recv_pkt = qrtr_recv;
	tr->now_ns = qrtr_now_ns;
	tr->close_fn = qrtr_close;
	return 0;
}

void m15_close_transport(struct m15_accel_transport *tr)
{
	if (!tr)
		return;
	if (tr->close_fn)
		tr->close_fn(tr->ctx);
	memset(tr, 0, sizeof(*tr));
}

/* ---------- Printers ---------- */

void m15_print_summary(const struct m15_accel_summary *s)
{
	printf("=== M15-T2 ACCEL SUMMARY ===\n");
	printf("source=%s rc=%d(%s) requested_rate_hz=%.1f orient_applied=0\n",
	       s->source_label[0] ? s->source_label : "UNKNOWN",
	       (int)s->rc, m15_rc_name(s->rc), (double)s->requested_rate_hz);
	if (s->has_endpoint) {
		printf("endpoint node=%u port=%u suid=0x%016" PRIx64 ":0x%016" PRIx64
		       " name=%s vendor=%s avail=%d phys=%d dri=%d\n",
		       s->endpoint.node, s->endpoint.port,
		       s->target.suid.high, s->target.suid.low,
		       s->target.name, s->target.vendor,
		       s->target.available ? 1 : 0,
		       s->target.physical_sensor ? 1 : 0,
		       s->target.dri ? 1 : 0);
		if (s->target.has_selected_range) {
			printf("attr_selected range=[%.3f, %.3f] resolution=%.4f\n",
			       (double)s->target.selected_range[0],
			       (double)s->target.selected_range[1],
			       (double)s->target.selected_resolution);
		}
	}
	if (s->got_config_resp) {
		printf("config_ack qmi_res=%u qmi_err=%u client_id=0x%016" PRIx64 " sns_res=%u\n",
		       s->config_qmi_res, s->config_qmi_err, s->client_id, s->config_sns_res);
	}
	if (s->phys_cfg.received) {
		printf("phys_cfg sample_rate=%.3f wm=%u op_mode=%s dri=%d sync=%d active_uA=%u range=[%.3f,%.3f] res=%.5f\n",
		       (double)s->phys_cfg.sample_rate, s->phys_cfg.water_mark,
		       s->phys_cfg.has_op_mode ? s->phys_cfg.op_mode : "-",
		       s->phys_cfg.dri_enabled ? 1 : 0,
		       s->phys_cfg.stream_is_synchronous ? 1 : 0,
		       s->phys_cfg.active_current,
		       s->phys_cfg.range_count >= 1 ? (double)s->phys_cfg.range[0] : 0.0,
		       s->phys_cfg.range_count >= 2 ? (double)s->phys_cfg.range[1] : 0.0,
		       (double)s->phys_cfg.resolution);
	}
	if (s->got_error_event) {
		printf("stream_error code=%" PRIu64 "(%s)\n",
		       s->error_code, m15_std_error_name(s->error_code));
	}
	printf("samples valid=%zu bad_len=%zu nonfinite=%zu batches=%zu avg_batch=%.2f max_batch=%zu ignored_pkt=%zu ignored_ev=%zu\n",
	       s->valid_samples, s->bad_len_events, s->nonfinite_events,
	       s->qmi_batches, s->avg_batch_len, s->max_batch_len,
	       s->ignored_packets, s->ignored_events);
	printf("timing first_frame_ms=%.2f host_span_ms=%.2f dsp_span_ms=%.2f eff_dsp_hz=%.3f eff_host_hz=%.3f\n",
	       s->first_frame_ms, s->host_span_ms, s->dsp_span_ms,
	       s->effective_dsp_hz, s->effective_host_hz);
	printf("clock tick_hz=%" PRIu64 "(%s) observed_tick_hz=%.1f drift_pct=%.3f\n",
	       s->tick_hz, s->tick_hz_source ? s->tick_hz_source : "UNKNOWN",
	       s->observed_tick_hz, s->clock_drift_pct);
	printf("intervals backward=%zu duplicate=%zu est_missed=%zu dt_ms(min=%.2f p50=%.2f p95=%.2f max=%.2f)\n",
	       s->ts_backward_count, s->ts_duplicate_count, s->est_missed_frames,
	       s->dt_min_ms, s->dt_p50_ms, s->dt_p95_ms, s->dt_max_ms);
	printf("status unreliable=%zu low=%zu medium=%zu high=%zu\n",
	       s->status_counts[0], s->status_counts[1], s->status_counts[2], s->status_counts[3]);
	printf("axes mean=(%.4f, %.4f, %.4f) std=(%.4f, %.4f, %.4f)\n",
	       s->mean_ax, s->mean_ay, s->mean_az, s->std_ax, s->std_ay, s->std_az);
	printf("gravity norm_mean=%.4f norm_min=%.4f norm_max=%.4f norm_std=%.4f verdict=%s\n",
	       s->norm_mean, s->norm_min, s->norm_max, s->norm_std, s->unit_verdict);
	printf("release disable_sent=%d disable_ack=%d qmi_res=%u sns_res=%u post_disable_trailing=%zu del_lookup=%d sock_closed=%d stop_sig=%d\n",
	       s->release.disable_attempted ? 1 : 0,
	       s->release.disable_got_resp ? 1 : 0,
	       s->release.disable_qmi_res, s->release.disable_sns_res,
	       s->release.post_disable_trailing_events,
	       s->release.del_lookup_sent ? 1 : 0,
	       s->release.socket_closed ? 1 : 0,
	       s->release.stop_signal);
}

void m15_print_sixface_report(const struct m15_sixface_report *r)
{
	static const char axis_ch[3] = { 'X', 'Y', 'Z' };
	int i;

	printf("=== M15-T2 SIX-FACE ORIENTATION ANALYSIS ===\n");
	for (i = 0; i < 6; i++) {
		const struct m15_face_stats *f = &r->faces[i];

		printf("  %-11s valid=%d stable_ms=%.1f n=%zu/%zu mean=(%+.3f,%+.3f,%+.3f) norm=%.3f dom=%c%c ratio=%.3f%s%s\n",
		       f->face_name, f->valid ? 1 : 0, f->stable_duration_ms,
		       f->stable_samples, f->total_samples,
		       f->mean_ax, f->mean_ay, f->mean_az, f->norm_mean,
		       f->dom_sign >= 0 ? '+' : '-', axis_ch[f->dom_axis],
		       f->dom_ratio,
		       f->fail_reason[0] ? " fail=" : "", f->fail_reason);
	}
	printf("pairs up_down=%d left_right=%d top_bottom=%d orthogonal=%d\n",
	       r->pair_up_down_ok ? 1 : 0, r->pair_left_right_ok ? 1 : 0,
	       r->pair_top_bottom_ok ? 1 : 0, r->axes_orthogonal_ok ? 1 : 0);
	printf("SIXFACE_VERDICT %s\n", r->verdict);
}
