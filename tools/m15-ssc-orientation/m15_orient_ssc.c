/*
 * m15_orient_ssc.c - Live 25 Hz BMA4xy SSC streaming driver for M15-T3 orientation
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_orient_ssc.h"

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

static inline uint16_t get16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

static inline void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)(v & 0xffffffffu));
	put32(p + 4, (uint32_t)(v >> 32));
}

const char *m15o_rc_name(enum m15o_rc rc)
{
	switch (rc) {
	case M15O_RC_OK: return "OK";
	case M15O_RC_USAGE: return "USAGE";
	case M15O_RC_NO_SERVICE: return "NO_SERVICE";
	case M15O_RC_TRANSPORT: return "TRANSPORT";
	case M15O_RC_TIMEOUT: return "TIMEOUT";
	case M15O_RC_REMOTE_REJECT: return "REMOTE_REJECT";
	case M15O_RC_PARSE_ERROR: return "PARSE_ERROR";
	case M15O_RC_EMPTY_LIST: return "EMPTY_LIST";
	case M15O_RC_TARGET_MISMATCH: return "TARGET_MISMATCH";
	case M15O_RC_INTERRUPTED: return "INTERRUPTED";
	default: return "UNKNOWN";
	}
}

uint64_t m15o_detect_tick_hz(const char **out_source)
{
#if defined(__aarch64__)
	uint64_t freq = 0;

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

/* ---------- Minimal Protobuf writer / reader ---------- */

struct pbw {
	uint8_t *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

static void pbw_init(struct pbw *w, uint8_t *buf, size_t cap)
{
	w->buf = buf; w->cap = cap; w->len = 0; w->overflow = false;
}

static void pbw_bytes(struct pbw *w, const void *src, size_t n)
{
	if (w->overflow || n > w->cap - w->len) { w->overflow = true; return; }
	if (n > 0) { memcpy(w->buf + w->len, src, n); w->len += n; }
}

static void pbw_varint(struct pbw *w, uint64_t v)
{
	uint8_t t[10];
	size_t n = 0;
	do {
		uint8_t b = (uint8_t)(v & 0x7fu);
		v >>= 7;
		if (v) b |= 0x80u;
		t[n++] = b;
	} while (v && n < sizeof(t));
	pbw_bytes(w, t, n);
}

static void pbw_tag(struct pbw *w, uint32_t f, uint32_t wt)
{
	pbw_varint(w, ((uint64_t)f << 3) | (wt & 7u));
}

static void pbw_f32(struct pbw *w, uint32_t f, uint32_t v)
{
	uint8_t b[4];
	pbw_tag(w, f, 5u);
	put32(b, v);
	pbw_bytes(w, b, 4);
}

static void pbw_f64(struct pbw *w, uint32_t f, uint64_t v)
{
	uint8_t b[8];
	pbw_tag(w, f, 1u);
	put64(b, v);
	pbw_bytes(w, b, 8);
}

static void pbw_len(struct pbw *w, uint32_t f, const void *d, size_t n)
{
	pbw_tag(w, f, 2u);
	pbw_varint(w, (uint64_t)n);
	pbw_bytes(w, d, n);
}

static bool pbr_varint(const uint8_t *b, size_t len, size_t *pos, uint64_t *out)
{
	uint64_t v = 0;
	unsigned int i;
	for (i = 0; i < 10; i++) {
		if (*pos >= len) return false;
		uint8_t c = b[(*pos)++];
		if (i == 9 && c > 0x01u) return false;
		v |= (uint64_t)(c & 0x7fu) << (i * 7u);
		if ((c & 0x80u) == 0) { *out = v; return true; }
	}
	return false;
}

static bool pbr_tag(const uint8_t *b, size_t len, size_t *pos, uint32_t *f, uint32_t *wt)
{
	uint64_t t = 0;
	if (!pbr_varint(b, len, pos, &t) || t == 0 || t > UINT32_MAX) return false;
	*f = (uint32_t)(t >> 3);
	*wt = (uint32_t)(t & 7u);
	return *f != 0;
}

static bool pbr_f32(const uint8_t *b, size_t len, size_t *pos, uint32_t *out)
{
	if (len - *pos < 4u) return false;
	*out = get32(b + *pos);
	*pos += 4u;
	return true;
}

static bool pbr_f64(const uint8_t *b, size_t len, size_t *pos, uint64_t *out)
{
	if (len - *pos < 8u) return false;
	*out = get64(b + *pos);
	*pos += 8u;
	return true;
}

static bool pbr_len(const uint8_t *b, size_t len, size_t *pos, const uint8_t **sl, size_t *sll)
{
	uint64_t n = 0;
	if (!pbr_varint(b, len, pos, &n) || n > (uint64_t)(len - *pos)) return false;
	*sl = b + *pos;
	*sll = (size_t)n;
	*pos += (size_t)n;
	return true;
}

static bool pbr_skip(const uint8_t *b, size_t len, size_t *pos, uint32_t wt)
{
	uint64_t tmp = 0;
	const uint8_t *sl = NULL;
	size_t sll = 0;
	switch (wt) {
	case 0u: return pbr_varint(b, len, pos, &tmp);
	case 1u: if (len - *pos < 8u) return false; *pos += 8u; return true;
	case 2u: return pbr_len(b, len, pos, &sl, &sll);
	case 5u: if (len - *pos < 4u) return false; *pos += 4u; return true;
	default: return false;
	}
}

static void copy_clean_str(char *dst, size_t cap, const uint8_t *src, size_t len)
{
	size_t i, n;
	while (len > 0 && src[len - 1u] == 0u) len--;
	n = len < (cap - 1u) ? len : (cap - 1u);
	for (i = 0; i < n; i++) {
		uint8_t c = src[i];
		dst[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
	}
	dst[n] = '\0';
}

/* ---------- Wire encoders ---------- */

void m15o_build_qrtr_ctrl(uint8_t out[M15O_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
	put32(out + 0, cmd);
	put32(out + 4, service);
	put32(out + 8, instance);
	put32(out + 12, node);
	put32(out + 16, port);
}

static int build_qmi_req(uint16_t txn, const uint8_t *pb, size_t pb_len,
			 uint8_t *out, size_t cap, size_t *out_len)
{
	size_t t01_val = 2u + pb_len;
	size_t msg_len = (3u + t01_val) + 4u;
	size_t off = M15O_QMI_HDR_SIZE;

	if (pb_len > M15O_SNS_MAX_PAYLOAD_V01 || M15O_QMI_HDR_SIZE + msg_len > cap)
		return -EMSGSIZE;
	out[0] = M15O_QMI_TYPE_REQUEST;
	put16(out + 1, txn);
	put16(out + 3, M15O_SNS_CLIENT_REQ_V01);
	put16(out + 5, (uint16_t)msg_len);

	out[off] = 0x01u;
	put16(out + off + 1, (uint16_t)t01_val);
	put16(out + off + 3, (uint16_t)pb_len);
	memcpy(out + off + 5, pb, pb_len);
	off += 3u + t01_val;

	out[off] = 0x10u;
	put16(out + off + 1, 1u);
	out[off + 3] = 1u;
	off += 4u;

	*out_len = off;
	return 0;
}

static int encode_client_req(const struct m15o_suid *suid, uint32_t msg_id,
			     const uint8_t *inner, size_t inner_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t std_req[384], sb[32], susp[16];
	struct pbw w;

	pbw_init(&w, std_req, sizeof(std_req));
	if (inner && inner_len > 0) pbw_len(&w, 2u, inner, inner_len);
	if (w.overflow) return -EMSGSIZE;
	size_t std_len = w.len;

	pbw_init(&w, sb, sizeof(sb));
	pbw_f64(&w, 1u, suid->low);
	pbw_f64(&w, 2u, suid->high);
	if (w.overflow) return -EMSGSIZE;
	size_t sb_len = w.len;

	pbw_init(&w, susp, sizeof(susp));
	pbw_tag(&w, 1u, 0u); pbw_varint(&w, 1u); /* APSS */
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u); /* WAKEUP */
	if (w.overflow) return -EMSGSIZE;
	size_t susp_len = w.len;

	pbw_init(&w, out, cap);
	pbw_len(&w, 1u, sb, sb_len);
	pbw_f32(&w, 2u, msg_id);
	pbw_len(&w, 3u, susp, susp_len);
	pbw_len(&w, 4u, std_req, std_len);
	if (w.overflow || w.len > M15O_SNS_MAX_PAYLOAD_V01) return -EMSGSIZE;
	*out_len = w.len;
	return 0;
}

/* ---------- QMI & Protobuf decoders ---------- */

struct qmi_resp {
	uint16_t qmi_res, qmi_err;
	bool has_cid;
	uint64_t cid;
	bool has_sns;
	uint32_t sns_res;
};

static bool parse_qmi_resp(const uint8_t *tlvs, size_t len, struct qmi_resp *out)
{
	size_t pos = 0;
	bool has_res = false;
	memset(out, 0, sizeof(*out));
	while (pos < len) {
		if (len - pos < 3u) return false;
		uint8_t tt = tlvs[pos];
		uint16_t tl = get16(tlvs + pos + 1);
		pos += 3u;
		if (tl > len - pos) return false;
		if (tt == 0x02u) {
			if (tl != 4u) return false;
			out->qmi_res = get16(tlvs + pos);
			out->qmi_err = get16(tlvs + pos + 2);
			has_res = true;
		} else if (tt == 0x10u) {
			if (tl != 8u) return false;
			out->cid = get64(tlvs + pos);
			out->has_cid = true;
		} else if (tt == 0x11u) {
			if (tl != 4u) return false;
			out->sns_res = get32(tlvs + pos);
			out->has_sns = true;
		}
		pos += tl;
	}
	return has_res;
}

struct qmi_ind {
	uint64_t cid;
	const uint8_t *pl;
	size_t pl_len;
};

static bool parse_qmi_ind(uint16_t mid, const uint8_t *tlvs, size_t len, struct qmi_ind *out)
{
	size_t pos = 0;
	bool h_cid = false, h_pl = false;
	size_t max_pl = (mid == M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01)
				? M15O_SNS_MAX_JUMBO_PAYLOAD_V01 : M15O_SNS_MAX_PAYLOAD_V01;
	memset(out, 0, sizeof(*out));
	while (pos < len) {
		if (len - pos < 3u) return false;
		uint8_t tt = tlvs[pos];
		uint16_t tl = get16(tlvs + pos + 1);
		pos += 3u;
		if (tl > len - pos) return false;
		if (tt == 0x01u) {
			if (tl != 8u) return false;
			out->cid = get64(tlvs + pos);
			h_cid = true;
		} else if (tt == 0x02u) {
			if (tl < 2u) return false;
			uint16_t plen = get16(tlvs + pos);
			if ((size_t)plen + 2u != (size_t)tl || plen > max_pl) return false;
			out->pl = tlvs + pos + 2;
			out->pl_len = plen;
			h_pl = true;
		}
		pos += tl;
	}
	return h_cid && h_pl;
}

static bool decode_suid(const uint8_t *b, size_t len, struct m15o_suid *out)
{
	size_t pos = 0;
	bool hlo = false, hhi = false;
	memset(out, 0, sizeof(*out));
	while (pos < len) {
		uint32_t f = 0, w = 0;
		if (!pbr_tag(b, len, &pos, &f, &w)) return false;
		if (f == 1u && w == 1u) { if (!pbr_f64(b, len, &pos, &out->low)) return false; hlo = true; }
		else if (f == 2u && w == 1u) { if (!pbr_f64(b, len, &pos, &out->high)) return false; hhi = true; }
		else { if (!pbr_skip(b, len, &pos, w)) return false; }
	}
	return hlo && hhi;
}

static int calc_rem_ms(int64_t deadline_ns, int64_t now_ns)
{
	int64_t d = deadline_ns - now_ns;
	if (d <= 0) return 0;
	int64_t ms = (d + 999999LL) / 1000000LL;
	return (ms > INT_MAX) ? INT_MAX : (int)ms;
}

static void send_del_lookup(struct m15o_transport *tr)
{
	struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15O_QRTR_PORT_CTRL };
	uint8_t ctrl[M15O_QRTR_CTRL_PKT_SIZE];
	m15o_build_qrtr_ctrl(ctrl, M15O_QRTR_CMD_DEL_LOOKUP,
			     M15O_SNS_CLIENT_SVC_ID, M15O_SNS_CLIENT_SVC_VER, 0u, 0u);
	(void)tr->send_pkt(tr->ctx, &dst, ctrl, sizeof(ctrl));
}

static enum m15o_rc discover_ep(struct m15o_transport *tr, int64_t deadline_ns,
				struct m15o_endpoint *ep, bool *active)
{
	struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15O_QRTR_PORT_CTRL };
	uint8_t ctrl[M15O_QRTR_CTRL_PKT_SIZE], rx[512];

	*active = false;
	m15o_build_qrtr_ctrl(ctrl, M15O_QRTR_CMD_NEW_LOOKUP,
			     M15O_SNS_CLIENT_SVC_ID, M15O_SNS_CLIENT_SVC_VER, 0u, 0u);
	if (tr->send_pkt(tr->ctx, &dst, ctrl, sizeof(ctrl)) < 0)
		return M15O_RC_TRANSPORT;
	*active = true;

	for (;;) {
		struct m15o_qrtr_sockaddr src;
		int rem = calc_rem_ms(deadline_ns, tr->now_ns(tr->ctx));
		ssize_t n;
		if (rem <= 0) return M15O_RC_NO_SERVICE;
		n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0) return M15O_RC_TRANSPORT;
		if (n == 0) return M15O_RC_NO_SERVICE;
		if (src.sq_port != M15O_QRTR_PORT_CTRL) continue;
		if ((size_t)n < M15O_QRTR_CTRL_PKT_SIZE) return M15O_RC_PARSE_ERROR;
		uint32_t cmd = get32(rx), svc = get32(rx + 4), inst = get32(rx + 8);
		uint32_t node = get32(rx + 12), port = get32(rx + 16);
		if (cmd == M15O_QRTR_CMD_NEW_SERVER) {
			if (svc == 0 && inst == 0 && node == 0 && port == 0)
				return M15O_RC_NO_SERVICE;
			if (svc == M15O_SNS_CLIENT_SVC_ID && (inst & 0xffu) == M15O_SNS_CLIENT_SVC_VER) {
				ep->service = svc;
				ep->raw_instance = inst;
				ep->node = node;
				ep->port = port;
				return M15O_RC_OK;
			}
		}
	}
}

/* ---------- Discovery + Target Verification ---------- */

static bool parse_attrs(const uint8_t *b, size_t len, struct m15o_target *t)
{
	size_t pos = 0;
	while (pos < len) {
		uint32_t f = 0, w = 0;
		if (!pbr_tag(b, len, &pos, &f, &w)) return false;
		if (f == 1u && w == 2u) {
			const uint8_t *ab = NULL, *vb = NULL;
			size_t al = 0, vl = 0, apos = 0;
			int32_t aid = -1;
			bool has_id = false;
			if (!pbr_len(b, len, &pos, &ab, &al)) return false;
			while (apos < al) {
				uint32_t af = 0, aw = 0;
				if (!pbr_tag(ab, al, &apos, &af, &aw)) return false;
				if (af == 1u && aw == 0u) {
					uint64_t r = 0;
					if (!pbr_varint(ab, al, &apos, &r)) return false;
					aid = (int32_t)(uint32_t)r;
					has_id = true;
				} else if (af == 2u && aw == 2u) {
					if (!pbr_len(ab, al, &apos, &vb, &vl)) return false;
				} else {
					if (!pbr_skip(ab, al, &apos, aw)) return false;
				}
			}
			if (!has_id || !vb) return false;
			size_t vpos = 0;
			while (vpos < vl) {
				uint32_t vf = 0, vw = 0;
				if (!pbr_tag(vb, vl, &vpos, &vf, &vw)) return false;
				if (vf == 1u && vw == 2u) {
					const uint8_t *db = NULL;
					size_t dl = 0, dpos = 0;
					if (!pbr_len(vb, vl, &vpos, &db, &dl)) return false;
					while (dpos < dl) {
						uint32_t df = 0, dw = 0;
						if (!pbr_tag(db, dl, &dpos, &df, &dw)) return false;
						if (df == 2u && dw == 2u) {
							const uint8_t *s = NULL; size_t sl = 0;
							if (!pbr_len(db, dl, &dpos, &s, &sl)) return false;
							if (aid == 0) copy_clean_str(t->name, sizeof(t->name), s, sl);
							else if (aid == 1) copy_clean_str(t->vendor, sizeof(t->vendor), s, sl);
							else if (aid == 2) copy_clean_str(t->type, sizeof(t->type), s, sl);
						} else if (df == 3u && dw == 5u) {
							uint32_t rf = 0; float fv = 0.0f;
							if (!pbr_f32(db, dl, &dpos, &rf)) return false;
							memcpy(&fv, &rf, 4);
							if (aid == 6 && fabsf(fv - M15O_ALLOWED_RATE_HZ) < 1e-3f)
								t->supports_25hz = true;
						} else if (df == 5u && dw == 0u) {
							uint64_t bv = 0;
							if (!pbr_varint(db, dl, &dpos, &bv)) return false;
							if (aid == 3) { t->has_available = true; t->available = (bv != 0); }
							else if (aid == 21) { t->has_physical_sensor = true; t->physical_sensor = (bv != 0); }
						} else {
							if (!pbr_skip(db, dl, &dpos, dw)) return false;
						}
					}
				} else {
					if (!pbr_skip(vb, vl, &vpos, vw)) return false;
				}
			}
		} else {
			if (!pbr_skip(b, len, &pos, w)) return false;
		}
	}
	return true;
}

enum m15o_rc m15o_discover_and_verify_accel(struct m15o_transport *tr_suid,
					    struct m15o_transport *tr_attr,
					    int timeout_ms,
					    struct m15o_endpoint *out_ep,
					    struct m15o_target *out_target)
{
	uint8_t req_inner[64], pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0;
	struct pbw w;
	struct m15o_suid lk = { M15O_SUID_LOOKUP_LOW, M15O_SUID_LOOKUP_HIGH };
	struct m15o_endpoint attr_ep;
	bool lk_act = false, has_cid = false;
	uint64_t cid = 0;
	int64_t dl;
	enum m15o_rc rc = M15O_RC_TIMEOUT;

	if (!tr_suid || !tr_attr || !out_ep || !out_target)
		return M15O_RC_USAGE;
	memset(out_ep, 0, sizeof(*out_ep));
	memset(out_target, 0, sizeof(*out_target));

	rx = malloc(M15O_RECV_BUF_SIZE);
	if (!rx) return M15O_RC_TRANSPORT;

	/* Step 1: SUID lookup for "accel" */
	pbw_init(&w, req_inner, sizeof(req_inner));
	pbw_len(&w, 1u, "accel", 5u);
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u);
	pbw_tag(&w, 3u, 0u); pbw_varint(&w, 0u);
	if (encode_client_req(&lk, M15O_SNS_SUID_MSGID_REQ, req_inner, w.len, pb, sizeof(pb), &pb_len) < 0 ||
	    build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		free(rx);
		return M15O_RC_USAGE;
	}

	dl = tr_suid->now_ns(tr_suid->ctx) + (int64_t)timeout_ms * 1000000LL;
	rc = discover_ep(tr_suid, dl, out_ep, &lk_act);
	if (rc == M15O_RC_OK) {
		struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, out_ep->node, out_ep->port };
		if (tr_suid->send_pkt(tr_suid->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15O_RC_TRANSPORT;
		} else {
			rc = M15O_RC_TIMEOUT;
			for (;;) {
				struct m15o_qrtr_sockaddr src;
				int rem = calc_rem_ms(dl, tr_suid->now_ns(tr_suid->ctx));
				if (rem <= 0) break;
				ssize_t n = tr_suid->recv_pkt(tr_suid->ctx, &src, rx, M15O_RECV_BUF_SIZE, rem);
				if (n < 0) { rc = M15O_RC_TRANSPORT; break; }
				if (n == 0) break;
				if (src.sq_port == M15O_QRTR_PORT_CTRL) {
					if ((size_t)n >= M15O_QRTR_CTRL_PKT_SIZE &&
					    get32(rx) == M15O_QRTR_CMD_DEL_SERVER &&
					    get32(rx + 12) == out_ep->node && get32(rx + 16) == out_ep->port) {
						rc = M15O_RC_NO_SERVICE; break;
					}
					continue;
				}
				if (src.sq_node != out_ep->node || src.sq_port != out_ep->port) continue;
				if ((size_t)n < M15O_QMI_HDR_SIZE || M15O_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
					rc = M15O_RC_PARSE_ERROR; break;
				}
				uint8_t qt = rx[0]; uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
				if (qt == M15O_QMI_TYPE_RESPONSE && mid == M15O_SNS_CLIENT_RESP_V01 && txn == 1u) {
					struct qmi_resp qr;
					if (!parse_qmi_resp(rx + M15O_QMI_HDR_SIZE, ml, &qr)) { rc = M15O_RC_PARSE_ERROR; break; }
					has_cid = qr.has_cid; cid = qr.cid;
					if (qr.qmi_res != 0 || (qr.has_sns && qr.sns_res != 0)) { rc = M15O_RC_REMOTE_REJECT; break; }
				} else if (qt == M15O_QMI_TYPE_INDICATION &&
					   (mid == M15O_SNS_CLIENT_REPORT_IND_V01 || mid == M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
					struct qmi_ind qi;
					if (!parse_qmi_ind(mid, rx + M15O_QMI_HDR_SIZE, ml, &qi)) { rc = M15O_RC_PARSE_ERROR; break; }
					if (has_cid && qi.cid != cid) continue;
					size_t p = 0;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
						if (f == 2u && wt == 2u) {
							const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pl_len = 0, ep = 0;
							uint32_t emid = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
							while (ep < el) {
								uint32_t ef = 0, ew = 0;
								if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
								if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; } }
								else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pl_len)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; } }
								else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; } }
							}
							if (emid == M15O_SNS_STD_MSGID_ERROR_EVENT) { rc = M15O_RC_REMOTE_REJECT; goto suid_done; }
							if (emid == M15O_SNS_SUID_MSGID_EVENT && pl) {
								size_t sp = 0, fcnt = 0;
								const uint8_t *dt = NULL; size_t dtl = 0;
								struct m15o_suid found[4];
								while (sp < pl_len) {
									uint32_t sf = 0, sw = 0;
									if (!pbr_tag(pl, pl_len, &sp, &sf, &sw)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
									if (sf == 1u && sw == 2u) { if (!pbr_len(pl, pl_len, &sp, &dt, &dtl)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; } }
									else if (sf == 2u && sw == 2u) {
										const uint8_t *sb = NULL; size_t sbl = 0; struct m15o_suid s;
										if (!pbr_len(pl, pl_len, &sp, &sb, &sbl) || !decode_suid(sb, sbl, &s)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
										if (fcnt < 4u) found[fcnt] = s;
										fcnt++;
									} else { if (!pbr_skip(pl, pl_len, &sp, sw)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; } }
								}
								if (!dt || dtl != 5u || memcmp(dt, "accel", 5u) != 0) continue;
								if (fcnt == 0u) {
									snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason), "accel SUID empty");
									rc = M15O_RC_EMPTY_LIST; goto suid_done;
								}
								if (fcnt != 1u) {
									snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason), "accel SUID not unique (count=%zu)", fcnt);
									rc = M15O_RC_TARGET_MISMATCH; goto suid_done;
								}
								out_target->suid = found[0];
								rc = M15O_RC_OK;
								goto suid_done;
							}
						} else {
							if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15O_RC_PARSE_ERROR; goto suid_done; }
						}
					}
				}
			}
		}
	}
suid_done:
	if (lk_act) send_del_lookup(tr_suid);
	if (rc != M15O_RC_OK) { free(rx); return rc; }

	/* Step 2: One-shot SNS_STD_ATTR_REQ (1, register_updates=0) */
	lk_act = false; has_cid = false; cid = 0;
	pbw_init(&w, req_inner, sizeof(req_inner));
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u);
	if (encode_client_req(&out_target->suid, M15O_SNS_STD_MSGID_ATTR_REQ, req_inner, w.len, pb, sizeof(pb), &pb_len) < 0 ||
	    build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		free(rx);
		return M15O_RC_USAGE;
	}

	dl = tr_attr->now_ns(tr_attr->ctx) + (int64_t)timeout_ms * 1000000LL;
	rc = discover_ep(tr_attr, dl, &attr_ep, &lk_act);
	if (rc == M15O_RC_OK) {
		struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, attr_ep.node, attr_ep.port };
		if (tr_attr->send_pkt(tr_attr->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15O_RC_TRANSPORT;
		} else {
			rc = M15O_RC_TIMEOUT;
			for (;;) {
				struct m15o_qrtr_sockaddr src;
				int rem = calc_rem_ms(dl, tr_attr->now_ns(tr_attr->ctx));
				if (rem <= 0) break;
				ssize_t n = tr_attr->recv_pkt(tr_attr->ctx, &src, rx, M15O_RECV_BUF_SIZE, rem);
				if (n < 0) { rc = M15O_RC_TRANSPORT; break; }
				if (n == 0) break;
				if (src.sq_node != attr_ep.node || src.sq_port != attr_ep.port) continue;
				if ((size_t)n < M15O_QMI_HDR_SIZE || M15O_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
					rc = M15O_RC_PARSE_ERROR; break;
				}
				uint8_t qt = rx[0]; uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
				if (qt == M15O_QMI_TYPE_RESPONSE && mid == M15O_SNS_CLIENT_RESP_V01 && txn == 1u) {
					struct qmi_resp qr;
					if (!parse_qmi_resp(rx + M15O_QMI_HDR_SIZE, ml, &qr)) { rc = M15O_RC_PARSE_ERROR; break; }
					has_cid = qr.has_cid; cid = qr.cid;
					if (qr.qmi_res != 0 || (qr.has_sns && qr.sns_res != 0)) { rc = M15O_RC_REMOTE_REJECT; break; }
				} else if (qt == M15O_QMI_TYPE_INDICATION &&
					   (mid == M15O_SNS_CLIENT_REPORT_IND_V01 || mid == M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
					struct qmi_ind qi;
					if (!parse_qmi_ind(mid, rx + M15O_QMI_HDR_SIZE, ml, &qi)) { rc = M15O_RC_PARSE_ERROR; break; }
					if (has_cid && qi.cid != cid) continue;
					size_t p = 0;
					struct m15o_suid ssuid = { 0, 0 };
					bool hsrc = false;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
						if (f == 1u && wt == 2u) {
							const uint8_t *sb = NULL; size_t sbl = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &sb, &sbl) || !decode_suid(sb, sbl, &ssuid)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
							hsrc = true;
						} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; } }
					}
					if (!hsrc || ssuid.low != out_target->suid.low || ssuid.high != out_target->suid.high)
						continue;
					p = 0;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
						if (f == 2u && wt == 2u) {
							const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pl_len = 0, ep = 0;
							uint32_t emid = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
							while (ep < el) {
								uint32_t ef = 0, ew = 0;
								if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
								if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; } }
								else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pl_len)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; } }
								else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; } }
							}
							if (emid == M15O_SNS_STD_MSGID_ERROR_EVENT) { rc = M15O_RC_REMOTE_REJECT; goto attr_done; }
							if (emid == M15O_SNS_STD_MSGID_ATTR_EVENT && pl) {
								if (!parse_attrs(pl, pl_len, out_target)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; }
								rc = M15O_RC_OK;
								goto attr_verify;
							}
						} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15O_RC_PARSE_ERROR; goto attr_done; } }
					}
				}
			}
		}
	}

attr_verify:
	if (rc == M15O_RC_OK) {
		if (strcmp(out_target->name, "bma4xy") != 0 ||
		    strcmp(out_target->vendor, "BOSCH") != 0 ||
		    strcmp(out_target->type, "accel") != 0 ||
		    !out_target->has_available || !out_target->available ||
		    !out_target->has_physical_sensor || !out_target->physical_sensor ||
		    !out_target->supports_25hz) {
			snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason),
				 "attr gate failed name='%.24s' vendor='%.24s' type='%.24s' avail=%d phys=%d 25hz=%d",
				 out_target->name, out_target->vendor, out_target->type,
				 out_target->available ? 1 : 0, out_target->physical_sensor ? 1 : 0,
				 out_target->supports_25hz ? 1 : 0);
			rc = M15O_RC_TARGET_MISMATCH;
		}
	}

attr_done:
	if (lk_act) send_del_lookup(tr_attr);
	free(rx);
	return rc;
}

/* ---------- Lock control helpers ---------- */

static void poll_lock_controls(struct m15_orient_sm *sm, const struct m15o_live_opts *opts,
			       uint64_t last_dsp_ts, int64_t now_ns)
{
	if (opts->lock_sig_flag) {
		sig_atomic_t sigv = *opts->lock_sig_flag;
		if (sigv != 0) {
			*opts->lock_sig_flag = 0;
			if (sigv == 1)
				m15_orient_set_locked(sm, true, last_dsp_ts, now_ns, "SIGUSR1");
			else if (sigv == 2)
				m15_orient_set_locked(sm, false, last_dsp_ts, now_ns, "SIGUSR2");
		}
	}

	if (opts->lock_file && opts->lock_file[0]) {
		FILE *fp = fopen(opts->lock_file, "r");
		bool want_lock = false;

		if (fp) {
			char buf[16];
			if (fgets(buf, sizeof(buf), fp)) {
				if (buf[0] == '1' || buf[0] == 'l' || buf[0] == 'L')
					want_lock = true;
			}
			fclose(fp);
		}
		if (want_lock != sm->locked)
			m15_orient_set_locked(sm, want_lock, last_dsp_ts, now_ns, "lock-file");
	}
}

/* ---------- Layer 1 explicit disable + drain ---------- */

static void disable_and_drain(struct m15o_transport *tr, const struct m15o_endpoint *ep,
			      const struct m15o_suid *suid, uint64_t cid, bool has_cid,
			      int disable_timeout_ms, int drain_ms,
			      uint8_t *rx, struct m15o_release_info *rel)
{
	uint8_t pb[256], qmi[320];
	size_t pb_len = 0, qmi_len = 0;
	struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, ep->node, ep->port };
	int64_t ack_dl, drain_dl;

	if (encode_client_req(suid, M15O_SNS_CLIENT_MSGID_DISABLE_REQ, NULL, 0u, pb, sizeof(pb), &pb_len) < 0 ||
	    build_qmi_req(2u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return;
	if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0)
		return;
	rel->disable_attempted = true;

	ack_dl = tr->now_ns(tr->ctx) + (int64_t)disable_timeout_ms * 1000000LL;
	while (!rel->disable_got_resp) {
		struct m15o_qrtr_sockaddr src;
		int rem = calc_rem_ms(ack_dl, tr->now_ns(tr->ctx));
		if (rem <= 0) break;
		ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15O_RECV_BUF_SIZE, rem);
		if (n <= 0) break;
		if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15O_QMI_HDR_SIZE)
			continue;
		if (M15O_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) continue;
		if (rx[0] == M15O_QMI_TYPE_RESPONSE && get16(rx + 3) == M15O_SNS_CLIENT_RESP_V01 && get16(rx + 1) == 2u) {
			struct qmi_resp qr;
			if (parse_qmi_resp(rx + M15O_QMI_HDR_SIZE, get16(rx + 5), &qr)) {
				rel->disable_got_resp = true;
				rel->disable_qmi_res = qr.qmi_res;
				rel->disable_sns_res = qr.sns_res;
			}
		}
	}

	if (drain_ms > 0) {
		drain_dl = tr->now_ns(tr->ctx) + (int64_t)drain_ms * 1000000LL;
		for (;;) {
			struct m15o_qrtr_sockaddr src;
			int rem = calc_rem_ms(drain_dl, tr->now_ns(tr->ctx));
			if (rem <= 0) break;
			ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15O_RECV_BUF_SIZE, rem);
			if (n <= 0) break;
			if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15O_QMI_HDR_SIZE)
				continue;
			if (M15O_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) continue;
			uint16_t mid = get16(rx + 3);
			if (rx[0] == M15O_QMI_TYPE_INDICATION &&
			    (mid == M15O_SNS_CLIENT_REPORT_IND_V01 || mid == M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
				struct qmi_ind qi;
				if (parse_qmi_ind(mid, rx + M15O_QMI_HDR_SIZE, get16(rx + 5), &qi) &&
				    (!has_cid || qi.cid == cid)) {
					rel->post_disable_trailing++;
				}
			}
		}
	}
}

/* ---------- Live 25 Hz orientation streaming ---------- */

enum m15o_rc m15o_run_live_orientation(struct m15o_transport *tr,
				       const struct m15o_target *target,
				       const struct m15_orient_cfg *orient_cfg,
				       const struct m15o_live_opts *opts,
				       m15_orient_change_cb on_change,
				       m15_orient_lock_cb on_lock, void *cb_ctx,
				       struct m15o_live_summary *summary)
{
	uint8_t cfg_inner[16], pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0, valid_rx = 0;
	struct pbw w;
	struct m15_orient_sm sm;
	FILE *csv_fp = NULL;
	bool lk_act = false, cfg_sent = false, has_cid = false, has_t0 = false;
	uint64_t t0_ticks = 0, last_dsp_ts = 0;
	int64_t start_ns, end_dl, first_dl, last_sample_ns = 0, h0_ns = 0;
	enum m15o_rc rc = M15O_RC_OK;
	uint32_t rate_raw = 0;
	float rate = M15O_ALLOWED_RATE_HZ;

	if (!tr || !target || !opts || !summary)
		return M15O_RC_USAGE;
	memset(summary, 0, sizeof(*summary));
	summary->target = *target;
	summary->tick_hz = tr->tick_hz > 0 ? tr->tick_hz : 19200000ULL;
	summary->tick_hz_source = tr->tick_hz_source ? tr->tick_hz_source : "UNKNOWN";

	m15_orient_init(&sm, orient_cfg, summary->tick_hz, on_change, on_lock, cb_ctx);

	memcpy(&rate_raw, &rate, 4);
	pbw_init(&w, cfg_inner, sizeof(cfg_inner));
	pbw_f32(&w, 1u, rate_raw);
	if (encode_client_req(&target->suid, M15O_SNS_STD_SENSOR_MSGID_CONFIG, cfg_inner, w.len,
			      pb, sizeof(pb), &pb_len) < 0 ||
	    build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return (summary->rc = M15O_RC_USAGE);

	if (opts->csv_path) {
		csv_fp = fopen(opts->csv_path, "w");
		if (!csv_fp)
			return (summary->rc = M15O_RC_TRANSPORT);
		fprintf(csv_fp, "# m15-ssc-orientation csv v1\n");
		fprintf(csv_fp, "# source=LIVE\n");
		fprintf(csv_fp, "# suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s\n",
			target->suid.high, target->suid.low, target->name, target->vendor);
		fprintf(csv_fp, "# rate_hz=25.000 tick_hz=%" PRIu64 " tick_hz_source=%s orient_applied=0\n",
			summary->tick_hz, summary->tick_hz_source);
		fprintf(csv_fp, "sample_idx,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,ax,ay,az,norm\n");
	}

	rx = malloc(M15O_RECV_BUF_SIZE);
	if (!rx) {
		if (csv_fp) fclose(csv_fp);
		return (summary->rc = M15O_RC_TRANSPORT);
	}

	start_ns = tr->now_ns(tr->ctx);
	rc = discover_ep(tr, start_ns + (int64_t)opts->lookup_timeout_ms * 1000000LL,
			 &summary->endpoint, &lk_act);
	if (rc != M15O_RC_OK)
		goto cleanup;
	summary->has_endpoint = true;

	{
		struct m15o_qrtr_sockaddr dst = { AF_QIPCRTR, summary->endpoint.node, summary->endpoint.port };
		start_ns = tr->now_ns(tr->ctx);
		if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15O_RC_TRANSPORT;
			goto cleanup;
		}
		cfg_sent = true;
	}

	end_dl = start_ns + (int64_t)opts->duration_ms * 1000000LL;
	first_dl = start_ns + (int64_t)opts->first_timeout_ms * 1000000LL;

	for (;;) {
		struct m15o_qrtr_sockaddr src;
		int64_t now_ns = tr->now_ns(tr->ctx);
		int64_t cur_dl = end_dl;
		int rem;
		ssize_t n;

		poll_lock_controls(&sm, opts, last_dsp_ts, now_ns);

		if (opts->stop_flag && *opts->stop_flag != 0) {
			summary->release.stop_signal = (int)(*opts->stop_flag);
			rc = M15O_RC_INTERRUPTED;
			break;
		}
		if (valid_rx >= opts->max_samples) {
			summary->hit_sample_limit = true;
			rc = M15O_RC_OK;
			break;
		}
		if (now_ns >= end_dl) {
			rc = (valid_rx > 0) ? M15O_RC_OK : M15O_RC_TIMEOUT;
			break;
		}
		if (valid_rx == 0) {
			if (first_dl < cur_dl) cur_dl = first_dl;
		} else {
			int64_t idle_dl = last_sample_ns + (int64_t)opts->idle_timeout_ms * 1000000LL;
			if (idle_dl < cur_dl) cur_dl = idle_dl;
		}

		rem = calc_rem_ms(cur_dl, now_ns);
		if (rem <= 0) {
			if (valid_rx == 0) rc = M15O_RC_TIMEOUT;
			else if (now_ns < end_dl) { summary->idle_timed_out = true; rc = M15O_RC_TIMEOUT; }
			else rc = M15O_RC_OK;
			break;
		}
		/* Keep poll bounded <= 100 ms when --lock-file is active */
		if (opts->lock_file && rem > 100)
			rem = 100;

		n = tr->recv_pkt(tr->ctx, &src, rx, M15O_RECV_BUF_SIZE, rem);
		if (n < 0) {
			if (n == -EINTR) {
				now_ns = tr->now_ns(tr->ctx);
				poll_lock_controls(&sm, opts, last_dsp_ts, now_ns);
				if (opts->stop_flag && *opts->stop_flag != 0) {
					summary->release.stop_signal = (int)(*opts->stop_flag);
					rc = M15O_RC_INTERRUPTED;
					break;
				}
				continue;
			}
			rc = M15O_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			now_ns = tr->now_ns(tr->ctx);
			poll_lock_controls(&sm, opts, last_dsp_ts, now_ns);
			if (opts->stop_flag && *opts->stop_flag != 0) {
				summary->release.stop_signal = (int)(*opts->stop_flag);
				rc = M15O_RC_INTERRUPTED;
				break;
			}
			if (now_ns >= cur_dl) {
				if (valid_rx == 0) { rc = M15O_RC_TIMEOUT; break; }
				if (now_ns >= end_dl) { rc = M15O_RC_OK; break; }
				summary->idle_timed_out = true;
				rc = M15O_RC_TIMEOUT;
				break;
			}
			continue;
		}

		int64_t recv_ns = tr->now_ns(tr->ctx);
		poll_lock_controls(&sm, opts, last_dsp_ts, recv_ns);

		if (src.sq_port == M15O_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15O_QRTR_CTRL_PKT_SIZE &&
			    get32(rx) == M15O_QRTR_CMD_DEL_SERVER &&
			    get32(rx + 12) == summary->endpoint.node &&
			    get32(rx + 16) == summary->endpoint.port) {
				summary->del_server_seen = true;
				rc = M15O_RC_NO_SERVICE;
				break;
			}
			summary->ignored_packets++;
			continue;
		}
		if (src.sq_node != summary->endpoint.node || src.sq_port != summary->endpoint.port) {
			summary->ignored_packets++;
			continue;
		}
		if ((size_t)n < M15O_QMI_HDR_SIZE || M15O_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
			rc = M15O_RC_PARSE_ERROR;
			break;
		}

		uint8_t qt = rx[0];
		uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
		if (qt == M15O_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;
			if (mid != M15O_SNS_CLIENT_RESP_V01 || txn != 1u) {
				summary->ignored_packets++;
				continue;
			}
			if (!parse_qmi_resp(rx + M15O_QMI_HDR_SIZE, ml, &qr)) {
				rc = M15O_RC_PARSE_ERROR;
				break;
			}
			summary->got_config_resp = true;
			has_cid = qr.has_cid;
			summary->client_id = qr.cid;
			if (qr.qmi_res != 0 || (qr.has_sns && qr.sns_res != 0)) {
				rc = M15O_RC_REMOTE_REJECT;
				break;
			}
			continue;
		}

		if (qt == M15O_QMI_TYPE_INDICATION &&
		    (mid == M15O_SNS_CLIENT_REPORT_IND_V01 || mid == M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			struct m15o_suid ssuid = { 0, 0 };
			bool hsrc = false;
			size_t p = 0, sev_in_batch = 0;

			if (!parse_qmi_ind(mid, rx + M15O_QMI_HDR_SIZE, ml, &qi)) {
				rc = M15O_RC_PARSE_ERROR;
				break;
			}
			if (has_cid && qi.cid != summary->client_id) {
				summary->ignored_packets++;
				continue;
			}

			/* Pass 1: src_suid + batch sensor count */
			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
				if (f == 1u && wt == 2u) {
					const uint8_t *sb = NULL; size_t sbl = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &sb, &sbl) || !decode_suid(sb, sbl, &ssuid)) {
						rc = M15O_RC_PARSE_ERROR; goto cleanup;
					}
					hsrc = true;
				} else if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL; size_t el = 0, ep = 0;
					uint32_t emid = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (emid == M15O_SNS_STD_SENSOR_MSGID_EVENT) sev_in_batch++;
				} else {
					if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
				}
			}
			if (!hsrc) { rc = M15O_RC_PARSE_ERROR; break; }
			if (ssuid.low != target->suid.low || ssuid.high != target->suid.high) {
				summary->ignored_packets++;
				continue;
			}

			uint32_t bseq = 0, bidx = 0;
			if (sev_in_batch > 0) {
				summary->qmi_batches++;
				bseq = (uint32_t)summary->qmi_batches;
			}

			/* Pass 2: decode and feed shared state machine */
			p = 0;
			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
				if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL, *pl = NULL;
					size_t el = 0, pl_len = 0, ep = 0;
					uint32_t emid = 0; uint64_t ets = 0;
					bool hmid = false, hts = false, hpl = false;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } hmid = true; }
						else if (ef == 2u && ew == 1u) { if (!pbr_f64(eb, el, &ep, &ets)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } hts = true; }
						else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pl_len)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } hpl = true; }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (!hmid || !hts || !hpl) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }

					if (emid == M15O_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT) {
						size_t pp = 0;
						summary->phys_cfg_seen = true;
						while (pp < pl_len) {
							uint32_t pf = 0, pw = 0;
							if (!pbr_tag(pl, pl_len, &pp, &pf, &pw)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
							if (pf == 1u && pw == 5u) {
								uint32_t rf = 0;
								if (!pbr_f32(pl, pl_len, &pp, &rf)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&summary->phys_sample_rate, &rf, 4);
							} else if (pf == 5u && pw == 2u) {
								const uint8_t *ms = NULL; size_t msl = 0;
								if (!pbr_len(pl, pl_len, &pp, &ms, &msl)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
								copy_clean_str(summary->phys_op_mode, sizeof(summary->phys_op_mode), ms, msl);
							} else if (pf == 8u && pw == 0u) {
								uint64_t bv = 0;
								if (!pbr_varint(pl, pl_len, &pp, &bv)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
								summary->phys_dri = (bv != 0);
							} else {
								if (!pbr_skip(pl, pl_len, &pp, pw)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
							}
						}
					} else if (emid == M15O_SNS_STD_MSGID_ERROR_EVENT) {
						size_t ep2 = 0; uint64_t ec = 0;
						while (ep2 < pl_len) {
							uint32_t ef = 0, ew = 0;
							if (!pbr_tag(pl, pl_len, &ep2, &ef, &ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
							if (ef == 1u && ew == 0u) { if (!pbr_varint(pl, pl_len, &ep2, &ec)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } }
							else { if (!pbr_skip(pl, pl_len, &ep2, ew)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; } }
						}
						summary->got_error_event = true;
						summary->error_code = ec;
						rc = M15O_RC_REMOTE_REJECT;
						goto cleanup;
					} else if (emid == M15O_SNS_STD_SENSOR_MSGID_EVENT) {
						size_t sp = 0, dcnt = 0;
						float d[4] = { 0, 0, 0, 0 };
						uint8_t st = 0;
						while (sp < pl_len) {
							uint32_t sf = 0, sw = 0;
							if (!pbr_tag(pl, pl_len, &sp, &sf, &sw)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
							if (sf == 1u && sw == 5u) {
								uint32_t rf = 0; float fv = 0.0f;
								if (!pbr_f32(pl, pl_len, &sp, &rf)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&fv, &rf, 4);
								if (dcnt < 4u) d[dcnt] = fv;
								dcnt++;
							} else if (sf == 1u && sw == 2u) {
								const uint8_t *sl = NULL; size_t sll = 0, off = 0;
								if (!pbr_len(pl, pl_len, &sp, &sl, &sll) || (sll % 4u) != 0u) {
									rc = M15O_RC_PARSE_ERROR; goto cleanup;
								}
								while (off < sll) {
									uint32_t rf = get32(sl + off); float fv = 0.0f;
									memcpy(&fv, &rf, 4);
									if (dcnt < 4u) d[dcnt] = fv;
									dcnt++; off += 4u;
								}
							} else if (sf == 2u && sw == 0u) {
								uint64_t sv = 0;
								if (!pbr_varint(pl, pl_len, &sp, &sv) || sv > 3u) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
								st = (uint8_t)sv;
							} else {
								if (!pbr_skip(pl, pl_len, &sp, sw)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
							}
						}
						if (dcnt != 3u) {
							summary->bad_len_events++;
							bidx++;
							continue;
						}
						if (!has_t0) {
							has_t0 = true;
							t0_ticks = ets;
							h0_ns = recv_ns;
							summary->first_frame_ms = (double)(recv_ns - start_ns) / 1e6;
						}
						last_dsp_ts = ets;
						last_sample_ns = recv_ns;

						if (csv_fp) {
							double drel = (double)((int64_t)(ets - t0_ticks)) * 1000.0 / (double)summary->tick_hz;
							double hrel = (double)(recv_ns - h0_ns) / 1e6;
							double nm = sqrt((double)d[0] * d[0] + (double)d[1] * d[1] + (double)d[2] * d[2]);
							fprintf(csv_fp, "%zu,%u,%u,%zu,%" PRIu64 ",%.3f,%" PRId64 ",%.3f,%u,%.6f,%.6f,%.6f,%.6f\n",
								valid_rx, bseq, bidx, sev_in_batch, ets, drel, recv_ns, hrel,
								(unsigned int)st, (double)d[0], (double)d[1], (double)d[2], nm);
						}

						m15_orient_feed(&sm, ets, recv_ns, st, d[0], d[1], d[2]);
						valid_rx++;
						bidx++;
					} else {
						summary->ignored_events++;
					}
				} else {
					if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15O_RC_PARSE_ERROR; goto cleanup; }
				}
			}
			continue;
		}
		summary->ignored_packets++;
	}

cleanup:
	if (cfg_sent && summary->has_endpoint && !summary->del_server_seen) {
		disable_and_drain(tr, &summary->endpoint, &target->suid, summary->client_id, has_cid,
				  opts->disable_timeout_ms, opts->drain_ms, rx, &summary->release);
	}
	if (lk_act) {
		send_del_lookup(tr);
		summary->release.del_lookup_sent = true;
	}
	if (csv_fp)
		fclose(csv_fp);
	free(rx);

	summary->total_elapsed_ms = (double)(tr->now_ns(tr->ctx) - start_ns) / 1e6;
	summary->final_orient = sm.current;
	summary->final_locked = sm.locked;
	summary->orient_stats = sm.stats;
	summary->rc = rc;
	return rc;
}

/* ---------- Real Linux AF_QIPCRTR transport ---------- */

struct qrtr_ctx {
	int fd;
};

static int qrtr_send(void *vc, const struct m15o_qrtr_sockaddr *dst, const uint8_t *b, size_t len)
{
	struct qrtr_ctx *c = vc;
	ssize_t n = sendto(c->fd, b, len, 0, (const struct sockaddr *)dst, sizeof(*dst));
	if (n < 0) return -errno;
	return ((size_t)n == len) ? 0 : -EIO;
}

static ssize_t qrtr_recv(void *vc, struct m15o_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
{
	struct qrtr_ctx *c = vc;
	struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
	socklen_t sl = sizeof(*src);
	int prc = poll(&pfd, 1, tmo);
	if (prc < 0) return -errno;
	if (prc == 0) return 0;
	memset(src, 0, sizeof(*src));
	ssize_t n = recvfrom(c->fd, b, cap, 0, (struct sockaddr *)src, &sl);
	return (n < 0) ? -errno : n;
}

static int64_t qrtr_now_ns(void *vc)
{
	struct timespec ts;
	(void)vc;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void qrtr_close(void *vc)
{
	struct qrtr_ctx *c = vc;
	if (!c) return;
	if (c->fd >= 0) { close(c->fd); c->fd = -1; }
	free(c);
}

int m15o_open_qrtr_transport(struct m15o_transport *tr)
{
	struct qrtr_ctx *c;
	struct m15o_qrtr_sockaddr self;
	socklen_t sl = sizeof(self);
	int fd;

	if (!tr) return -EINVAL;
	memset(tr, 0, sizeof(*tr));
	fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0) return -errno;
	memset(&self, 0, sizeof(self));
	if (getsockname(fd, (struct sockaddr *)&self, &sl) < 0) {
		int e = errno; close(fd); return -e;
	}
	c = malloc(sizeof(*c));
	if (!c) { close(fd); return -ENOMEM; }
	c->fd = fd;
	tr->ctx = c;
	tr->local_node = self.sq_node;
	tr->local_port = self.sq_port;
	tr->tick_hz = m15o_detect_tick_hz(&tr->tick_hz_source);
	tr->send_pkt = qrtr_send;
	tr->recv_pkt = qrtr_recv;
	tr->now_ns = qrtr_now_ns;
	tr->close_fn = qrtr_close;
	return 0;
}

void m15o_close_transport(struct m15o_transport *tr)
{
	if (!tr) return;
	if (tr->close_fn) tr->close_fn(tr->ctx);
	memset(tr, 0, sizeof(*tr));
}
