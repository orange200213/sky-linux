/*
 * m15_als_core.c - Bounded ON_CHANGE SSC BU27030 ambient_light sampler & offline analyzer
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_als_core.h"

#include <ctype.h>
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

const char *m15a_rc_name(enum m15a_rc rc)
{
	switch (rc) {
	case M15A_RC_OK: return "OK";
	case M15A_RC_USAGE: return "USAGE";
	case M15A_RC_NO_SERVICE: return "NO_SERVICE";
	case M15A_RC_TRANSPORT: return "TRANSPORT";
	case M15A_RC_TIMEOUT: return "TIMEOUT";
	case M15A_RC_REMOTE_REJECT: return "REMOTE_REJECT";
	case M15A_RC_PARSE_ERROR: return "PARSE_ERROR";
	case M15A_RC_EMPTY_LIST: return "EMPTY_LIST";
	case M15A_RC_TARGET_MISMATCH: return "TARGET_MISMATCH";
	case M15A_RC_INTERRUPTED: return "INTERRUPTED";
	case M15A_RC_ANALYSIS_FAIL: return "ANALYSIS_FAIL";
	default: return "UNKNOWN";
	}
}

const char *m15a_status_name(uint8_t st)
{
	switch (st) {
	case 0: return "UNRELIABLE";
	case 1: return "ACCURACY_LOW";
	case 2: return "ACCURACY_MEDIUM";
	case 3: return "ACCURACY_HIGH";
	default: return "INVALID";
	}
}

uint64_t m15a_detect_tick_hz(const char **out_source)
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

struct pbw { uint8_t *buf; size_t cap, len; bool ovf; };

static void pbw_init(struct pbw *w, uint8_t *b, size_t c) { w->buf = b; w->cap = c; w->len = 0; w->ovf = false; }
static void pbw_bytes(struct pbw *w, const void *s, size_t n)
{
	if (w->ovf || n > w->cap - w->len) { w->ovf = true; return; }
	if (n > 0) { memcpy(w->buf + w->len, s, n); w->len += n; }
}
static void pbw_varint(struct pbw *w, uint64_t v)
{
	uint8_t t[10]; size_t n = 0;
	do { uint8_t b = (uint8_t)(v & 0x7fu); v >>= 7; if (v) b |= 0x80u; t[n++] = b; } while (v && n < 10);
	pbw_bytes(w, t, n);
}
static void pbw_tag(struct pbw *w, uint32_t f, uint32_t wt) { pbw_varint(w, ((uint64_t)f << 3) | (wt & 7u)); }
static void pbw_f32(struct pbw *w, uint32_t f, uint32_t v) { uint8_t b[4]; pbw_tag(w, f, 5u); put32(b, v); pbw_bytes(w, b, 4); }
static void pbw_f64(struct pbw *w, uint32_t f, uint64_t v) { uint8_t b[8]; pbw_tag(w, f, 1u); put64(b, v); pbw_bytes(w, b, 8); }
static void pbw_len(struct pbw *w, uint32_t f, const void *d, size_t n) { pbw_tag(w, f, 2u); pbw_varint(w, n); pbw_bytes(w, d, n); }

static bool pbr_varint(const uint8_t *b, size_t l, size_t *p, uint64_t *o)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < 10; i++) {
		if (*p >= l) return false;
		uint8_t c = b[(*p)++];
		if (i == 9 && c > 0x01u) return false;
		v |= (uint64_t)(c & 0x7fu) << (i * 7u);
		if ((c & 0x80u) == 0) { *o = v; return true; }
	}
	return false;
}
static bool pbr_tag(const uint8_t *b, size_t l, size_t *p, uint32_t *f, uint32_t *w)
{
	uint64_t t = 0;
	if (!pbr_varint(b, l, p, &t) || t == 0 || t > UINT32_MAX) return false;
	*f = (uint32_t)(t >> 3); *w = (uint32_t)(t & 7u);
	return *f != 0;
}
static bool pbr_f32(const uint8_t *b, size_t l, size_t *p, uint32_t *o)
{
	if (l - *p < 4u)
		return false;
	*o = get32(b + *p);
	*p += 4u;
	return true;
}
static bool pbr_f64(const uint8_t *b, size_t l, size_t *p, uint64_t *o)
{
	if (l - *p < 8u)
		return false;
	*o = get64(b + *p);
	*p += 8u;
	return true;
}
static bool pbr_len(const uint8_t *b, size_t l, size_t *p, const uint8_t **sl, size_t *sll)
{
	uint64_t n = 0;
	if (!pbr_varint(b, l, p, &n) || n > (uint64_t)(l - *p)) return false;
	*sl = b + *p; *sll = (size_t)n; *p += (size_t)n; return true;
}
static bool pbr_skip(const uint8_t *b, size_t l, size_t *p, uint32_t wt)
{
	uint64_t t = 0; const uint8_t *sl = NULL; size_t sll = 0;
	switch (wt) {
	case 0u: return pbr_varint(b, l, p, &t);
	case 1u: if (l - *p < 8u) return false; *p += 8u; return true;
	case 2u: return pbr_len(b, l, p, &sl, &sll);
	case 5u: if (l - *p < 4u) return false; *p += 4u; return true;
	default: return false;
	}
}

static void copy_clean_str(char *dst, size_t cap, const uint8_t *src, size_t len)
{
	size_t i, n;
	while (len > 0 && src[len - 1u] == 0u) len--;
	n = len < (cap - 1u) ? len : (cap - 1u);
	for (i = 0; i < n; i++)
		dst[i] = (src[i] >= 0x20u && src[i] <= 0x7eu) ? (char)src[i] : '?';
	dst[n] = '\0';
}

/* ---------- Wire encoders ---------- */

void m15a_build_qrtr_ctrl(uint8_t out[M15A_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
	put32(out + 0, cmd);
	put32(out + 4, service);
	put32(out + 8, instance);
	put32(out + 12, node);
	put32(out + 16, port);
}

int m15a_build_qmi_req(uint16_t txn, const uint8_t *pb, size_t pb_len,
		       uint8_t *out, size_t cap, size_t *out_len)
{
	size_t t01_val = 2u + pb_len;
	size_t msg_len = (3u + t01_val) + 4u;
	size_t off = M15A_QMI_HDR_SIZE;

	if (!pb || !out || !out_len || pb_len > M15A_SNS_MAX_PAYLOAD_V01 ||
	    M15A_QMI_HDR_SIZE + msg_len > cap)
		return -EMSGSIZE;

	out[0] = M15A_QMI_TYPE_REQUEST;
	put16(out + 1, txn);
	put16(out + 3, M15A_SNS_CLIENT_REQ_V01);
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

static int encode_client_req(const struct m15a_suid *suid, uint32_t msg_id,
			     const uint8_t *inner, size_t inner_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t std_req[256], sb[32], susp[16];
	struct pbw w;

	pbw_init(&w, std_req, sizeof(std_req));
	if (inner && inner_len > 0) pbw_len(&w, 2u, inner, inner_len);
	if (w.ovf) return -EMSGSIZE;
	size_t std_len = w.len;

	pbw_init(&w, sb, sizeof(sb));
	pbw_f64(&w, 1u, suid->low);
	pbw_f64(&w, 2u, suid->high);
	if (w.ovf) return -EMSGSIZE;
	size_t sb_len = w.len;

	pbw_init(&w, susp, sizeof(susp));
	pbw_tag(&w, 1u, 0u); pbw_varint(&w, 1u); /* APSS */
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u); /* WAKEUP */
	if (w.ovf) return -EMSGSIZE;
	size_t susp_len = w.len;

	pbw_init(&w, out, cap);
	pbw_len(&w, 1u, sb, sb_len);
	pbw_f32(&w, 2u, msg_id);
	pbw_len(&w, 3u, susp, susp_len);
	pbw_len(&w, 4u, std_req, std_len);
	if (w.ovf || w.len > M15A_SNS_MAX_PAYLOAD_V01) return -EMSGSIZE;
	*out_len = w.len;
	return 0;
}

int m15a_encode_on_change_req_pb(const struct m15a_suid *suid,
				 uint8_t *out, size_t cap, size_t *out_len)
{
	if (!suid || !out || !out_len) return -EINVAL;
	/*
	 * Byte-verified from sensors.ssc.so @ 0x4693c..0x469c8:
	 * ON_CHANGE request uses msg_id=514 (0x202) and empty sns_std_request.
	 */
	return encode_client_req(suid, M15A_SNS_STD_SENSOR_MSGID_ON_CHANGE_CFG,
				 NULL, 0u, out, cap, out_len);
}

int m15a_encode_disable_req_pb(const struct m15a_suid *suid,
			       uint8_t *out, size_t cap, size_t *out_len)
{
	if (!suid || !out || !out_len) return -EINVAL;
	return encode_client_req(suid, M15A_SNS_CLIENT_MSGID_DISABLE_REQ,
				 NULL, 0u, out, cap, out_len);
}

/* ---------- QMI & Protobuf decoders ---------- */

struct qmi_resp { uint16_t qres, qerr; bool hcid, hsns; uint64_t cid; uint32_t sns; };
struct qmi_ind { uint64_t cid; const uint8_t *pl; size_t pl_len; };

static bool parse_qmi_resp(const uint8_t *t, size_t l, struct qmi_resp *o)
{
	size_t p = 0; bool h = false;
	memset(o, 0, sizeof(*o));
	while (p < l) {
		if (l - p < 3u) return false;
		uint8_t tt = t[p]; uint16_t tl = get16(t + p + 1); p += 3u;
		if (tl > l - p) return false;
		if (tt == 0x02u) { if (tl != 4u) return false; o->qres = get16(t+p); o->qerr = get16(t+p+2); h = true; }
		else if (tt == 0x10u) { if (tl != 8u) return false; o->cid = get64(t+p); o->hcid = true; }
		else if (tt == 0x11u) { if (tl != 4u) return false; o->sns = get32(t+p); o->hsns = true; }
		p += tl;
	}
	return h;
}

static bool parse_qmi_ind(uint16_t mid, const uint8_t *t, size_t l, struct qmi_ind *o)
{
	size_t p = 0; bool hcid = false, hpl = false;
	size_t max_pl = (mid == M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01)
				? M15A_SNS_MAX_JUMBO_PAYLOAD_V01 : M15A_SNS_MAX_PAYLOAD_V01;
	memset(o, 0, sizeof(*o));
	while (p < l) {
		if (l - p < 3u) return false;
		uint8_t tt = t[p]; uint16_t tl = get16(t + p + 1); p += 3u;
		if (tl > l - p) return false;
		if (tt == 0x01u) { if (tl != 8u) return false; o->cid = get64(t+p); hcid = true; }
		else if (tt == 0x02u) {
			if (tl < 2u) return false;
			uint16_t plen = get16(t+p);
			if ((size_t)plen + 2u != (size_t)tl || plen > max_pl) return false;
			o->pl = t + p + 2; o->pl_len = plen; hpl = true;
		}
		p += tl;
	}
	return hcid && hpl;
}

static bool decode_suid(const uint8_t *b, size_t l, struct m15a_suid *o)
{
	size_t p = 0; bool hlo = false, hhi = false;
	memset(o, 0, sizeof(*o));
	while (p < l) {
		uint32_t f = 0, w = 0;
		if (!pbr_tag(b, l, &p, &f, &w)) return false;
		if (f == 1u && w == 1u) { if (!pbr_f64(b, l, &p, &o->low)) return false; hlo = true; }
		else if (f == 2u && w == 1u) { if (!pbr_f64(b, l, &p, &o->high)) return false; hhi = true; }
		else { if (!pbr_skip(b, l, &p, w)) return false; }
	}
	return hlo && hhi;
}

static int calc_rem_ms(int64_t dl, int64_t now)
{
	int64_t d = dl - now;
	if (d <= 0) return 0;
	int64_t ms = (d + 999999LL) / 1000000LL;
	return (ms > INT_MAX) ? INT_MAX : (int)ms;
}

static void send_del_lookup(struct m15a_transport *tr)
{
	struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15A_QRTR_PORT_CTRL };
	uint8_t c[M15A_QRTR_CTRL_PKT_SIZE];
	m15a_build_qrtr_ctrl(c, M15A_QRTR_CMD_DEL_LOOKUP,
			     M15A_SNS_CLIENT_SVC_ID, M15A_SNS_CLIENT_SVC_VER, 0u, 0u);
	(void)tr->send_pkt(tr->ctx, &dst, c, sizeof(c));
}

static enum m15a_rc discover_ep(struct m15a_transport *tr, int64_t dl,
				struct m15a_endpoint *ep, bool *act)
{
	struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15A_QRTR_PORT_CTRL };
	uint8_t c[M15A_QRTR_CTRL_PKT_SIZE], rx[512];

	*act = false;
	m15a_build_qrtr_ctrl(c, M15A_QRTR_CMD_NEW_LOOKUP,
			     M15A_SNS_CLIENT_SVC_ID, M15A_SNS_CLIENT_SVC_VER, 0u, 0u);
	if (tr->send_pkt(tr->ctx, &dst, c, sizeof(c)) < 0) return M15A_RC_TRANSPORT;
	*act = true;

	for (;;) {
		struct m15a_qrtr_sockaddr src;
		int rem = calc_rem_ms(dl, tr->now_ns(tr->ctx));
		if (rem <= 0) return M15A_RC_NO_SERVICE;
		ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0) return M15A_RC_TRANSPORT;
		if (n == 0) return M15A_RC_NO_SERVICE;
		if (src.sq_port != M15A_QRTR_PORT_CTRL) continue;
		if ((size_t)n < M15A_QRTR_CTRL_PKT_SIZE) return M15A_RC_PARSE_ERROR;
		uint32_t cmd = get32(rx), svc = get32(rx+4), inst = get32(rx+8);
		uint32_t node = get32(rx+12), port = get32(rx+16);
		if (cmd == M15A_QRTR_CMD_NEW_SERVER) {
			if (svc == 0 && inst == 0 && node == 0 && port == 0) return M15A_RC_NO_SERVICE;
			if (svc == M15A_SNS_CLIENT_SVC_ID && (inst & 0xffu) == M15A_SNS_CLIENT_SVC_VER) {
				ep->service = svc; ep->raw_instance = inst;
				ep->node = node; ep->port = port;
				return M15A_RC_OK;
			}
		}
	}
}

/* ---------- Discovery + BU27030 attribute gate ---------- */

static bool parse_als_attrs(const uint8_t *b, size_t l, struct m15a_target *t)
{
	size_t p = 0;
	while (p < l) {
		uint32_t f = 0, w = 0;
		if (!pbr_tag(b, l, &p, &f, &w)) return false;
		if (f == 1u && w == 2u) {
			const uint8_t *ab = NULL, *vb = NULL;
			size_t al = 0, vl = 0, ap = 0;
			int32_t aid = -1; bool hid = false;
			if (!pbr_len(b, l, &p, &ab, &al)) return false;
			while (ap < al) {
				uint32_t af = 0, aw = 0;
				if (!pbr_tag(ab, al, &ap, &af, &aw)) return false;
				if (af == 1u && aw == 0u) { uint64_t r = 0; if (!pbr_varint(ab, al, &ap, &r)) return false; aid = (int32_t)(uint32_t)r; hid = true; }
				else if (af == 2u && aw == 2u) { if (!pbr_len(ab, al, &ap, &vb, &vl)) return false; }
				else { if (!pbr_skip(ab, al, &ap, aw)) return false; }
			}
			if (!hid || !vb) return false;
			size_t vp = 0;
			while (vp < vl) {
				uint32_t vf = 0, vw = 0;
				if (!pbr_tag(vb, vl, &vp, &vf, &vw)) return false;
				if (vf == 1u && vw == 2u) {
					const uint8_t *db = NULL; size_t dl = 0, dp = 0;
					if (!pbr_len(vb, vl, &vp, &db, &dl)) return false;
					while (dp < dl) {
						uint32_t df = 0, dw = 0;
						if (!pbr_tag(db, dl, &dp, &df, &dw)) return false;
						if (df == 1u && dw == 2u && aid == 11) {
							const uint8_t *sb = NULL; size_t sl = 0, sp = 0, ridx = 0;
							if (!pbr_len(db, dl, &dp, &sb, &sl)) return false;
							while (sp < sl) {
								uint32_t sf = 0, sw = 0;
								if (!pbr_tag(sb, sl, &sp, &sf, &sw)) return false;
								if (sf == 1u && sw == 2u) {
									const uint8_t *lb = NULL; size_t ll = 0, lp = 0;
									if (!pbr_len(sb, sl, &sp, &lb, &ll)) return false;
									while (lp < ll) {
										uint32_t lf = 0, lw = 0;
										if (!pbr_tag(lb, ll, &lp, &lf, &lw)) return false;
										if (lf == 3u && lw == 5u) {
											uint32_t rf = 0; float fv = 0;
											if (!pbr_f32(lb, ll, &lp, &rf)) return false;
											memcpy(&fv, &rf, 4);
											if (ridx < 2u) t->range[ridx++] = fv;
										} else { if (!pbr_skip(lb, ll, &lp, lw)) return false; }
									}
								} else { if (!pbr_skip(sb, sl, &sp, sw)) return false; }
							}
							if (ridx == 2u) t->has_range = true;
						} else if (df == 2u && dw == 2u) {
							const uint8_t *s = NULL; size_t sl = 0;
							if (!pbr_len(db, dl, &dp, &s, &sl)) return false;
							if (aid == 0) copy_clean_str(t->name, sizeof(t->name), s, sl);
							else if (aid == 1) copy_clean_str(t->vendor, sizeof(t->vendor), s, sl);
							else if (aid == 2) copy_clean_str(t->type, sizeof(t->type), s, sl);
							else if (aid == 5) copy_clean_str(t->api, sizeof(t->api), s, sl);
						} else if (df == 3u && dw == 5u && aid == 7) {
							uint32_t rf = 0; float fv = 0;
							if (!pbr_f32(db, dl, &dp, &rf)) return false;
							memcpy(&fv, &rf, 4);
							t->resolution = fv; t->has_resolution = true;
						} else if (df == 4u && dw == 1u && aid == 16) {
							uint64_t r64 = 0; int64_t sv = 0;
							if (!pbr_f64(db, dl, &dp, &r64)) return false;
							memcpy(&sv, &r64, 8);
							t->stream_type = sv; t->has_stream_type = true;
						} else if (df == 5u && dw == 0u) {
							uint64_t bv = 0;
							if (!pbr_varint(db, dl, &dp, &bv)) return false;
							if (aid == 3) { t->has_available = true; t->available = (bv != 0); }
							else if (aid == 13) { t->has_dri = true; t->dri = (bv != 0); }
							else if (aid == 21) { t->has_physical_sensor = true; t->physical_sensor = (bv != 0); }
						} else {
							if (!pbr_skip(db, dl, &dp, dw)) return false;
						}
					}
				} else { if (!pbr_skip(vb, vl, &vp, vw)) return false; }
			}
		} else { if (!pbr_skip(b, l, &p, w)) return false; }
	}
	return true;
}

enum m15a_rc m15a_discover_and_verify_als(struct m15a_transport *tr_suid,
					  struct m15a_transport *tr_attr,
					  int timeout_ms,
					  struct m15a_endpoint *out_ep,
					  struct m15a_target *out_target)
{
	uint8_t inner[64], pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0;
	struct pbw w;
	struct m15a_suid lk = { M15A_SUID_LOOKUP_LOW, M15A_SUID_LOOKUP_HIGH };
	struct m15a_endpoint aep;
	bool lk_act = false, hcid = false;
	uint64_t cid = 0;
	int64_t dl;
	enum m15a_rc rc = M15A_RC_TIMEOUT;

	if (!tr_suid || !tr_attr || !out_ep || !out_target) return M15A_RC_USAGE;
	memset(out_ep, 0, sizeof(*out_ep));
	memset(out_target, 0, sizeof(*out_target));

	rx = malloc(M15A_RECV_BUF_SIZE);
	if (!rx) return M15A_RC_TRANSPORT;

	/* Step 1: Dynamic SUID lookup for "ambient_light" */
	pbw_init(&w, inner, sizeof(inner));
	pbw_len(&w, 1u, "ambient_light", 13u);
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u);
	pbw_tag(&w, 3u, 0u); pbw_varint(&w, 0u);
	if (encode_client_req(&lk, M15A_SNS_SUID_MSGID_REQ, inner, w.len, pb, sizeof(pb), &pb_len) < 0 ||
	    m15a_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		free(rx); return M15A_RC_USAGE;
	}

	dl = tr_suid->now_ns(tr_suid->ctx) + (int64_t)timeout_ms * 1000000LL;
	rc = discover_ep(tr_suid, dl, out_ep, &lk_act);
	if (rc == M15A_RC_OK) {
		struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, out_ep->node, out_ep->port };
		if (tr_suid->send_pkt(tr_suid->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15A_RC_TRANSPORT;
		} else {
			rc = M15A_RC_TIMEOUT;
			for (;;) {
				struct m15a_qrtr_sockaddr src;
				int rem = calc_rem_ms(dl, tr_suid->now_ns(tr_suid->ctx));
				if (rem <= 0) break;
				ssize_t n = tr_suid->recv_pkt(tr_suid->ctx, &src, rx, M15A_RECV_BUF_SIZE, rem);
				if (n < 0) { rc = M15A_RC_TRANSPORT; break; }
				if (n == 0) break;
				if (src.sq_node != out_ep->node || src.sq_port != out_ep->port) continue;
				if ((size_t)n < M15A_QMI_HDR_SIZE || M15A_QMI_HDR_SIZE + get16(rx+5) != (size_t)n) { rc = M15A_RC_PARSE_ERROR; break; }
				uint8_t qt = rx[0]; uint16_t txn = get16(rx+1), mid = get16(rx+3), ml = get16(rx+5);
				if (qt == M15A_QMI_TYPE_RESPONSE && mid == M15A_SNS_CLIENT_RESP_V01 && txn == 1u) {
					struct qmi_resp qr;
					if (!parse_qmi_resp(rx + M15A_QMI_HDR_SIZE, ml, &qr)) { rc = M15A_RC_PARSE_ERROR; break; }
					hcid = qr.hcid; cid = qr.cid;
					if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) { rc = M15A_RC_REMOTE_REJECT; break; }
				} else if (qt == M15A_QMI_TYPE_INDICATION &&
					   (mid == M15A_SNS_CLIENT_REPORT_IND_V01 || mid == M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
					struct qmi_ind qi;
					if (!parse_qmi_ind(mid, rx + M15A_QMI_HDR_SIZE, ml, &qi)) { rc = M15A_RC_PARSE_ERROR; break; }
					if (hcid && qi.cid != cid) continue;
					size_t p = 0;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; }
						if (f == 2u && wt == 2u) {
							const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pll = 0, ep = 0; uint32_t emid = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; }
							while (ep < el) {
								uint32_t ef = 0, ew = 0;
								if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; }
								if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
								else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
								else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
							}
							if (emid == M15A_SNS_STD_MSGID_ERROR_EVENT) { rc = M15A_RC_REMOTE_REJECT; goto suid_end; }
							if (emid == M15A_SNS_SUID_MSGID_EVENT && pl) {
								size_t sp = 0, fcnt = 0; const uint8_t *dt = NULL; size_t dtl = 0; struct m15a_suid found[4];
								while (sp < pll) {
									uint32_t sf = 0, sw = 0;
									if (!pbr_tag(pl, pll, &sp, &sf, &sw)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; }
									if (sf == 1u && sw == 2u) { if (!pbr_len(pl, pll, &sp, &dt, &dtl)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
									else if (sf == 2u && sw == 2u) {
										const uint8_t *sb = NULL; size_t sbl = 0; struct m15a_suid s;
										if (!pbr_len(pl, pll, &sp, &sb, &sbl) || !decode_suid(sb, sbl, &s)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; }
										if (fcnt < 4u) found[fcnt] = s;
										fcnt++;
									} else { if (!pbr_skip(pl, pll, &sp, sw)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
								}
								if (!dt || dtl != 13u || memcmp(dt, "ambient_light", 13u) != 0) continue;
								if (fcnt == 0u) {
									snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason), "ambient_light SUID empty");
									rc = M15A_RC_EMPTY_LIST; goto suid_end;
								}
								if (fcnt != 1u) {
									snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason), "ambient_light SUID not unique (count=%zu)", fcnt);
									rc = M15A_RC_TARGET_MISMATCH; goto suid_end;
								}
								out_target->suid = found[0];
								rc = M15A_RC_OK; goto suid_end;
							}
						} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15A_RC_PARSE_ERROR; goto suid_end; } }
					}
				}
			}
		}
	}
suid_end:
	if (lk_act) send_del_lookup(tr_suid);
	if (rc != M15A_RC_OK) { free(rx); return rc; }

	/* Step 2: One-shot SNS_STD_ATTR_REQ (1, register_updates=0) */
	lk_act = false; hcid = false; cid = 0;
	pbw_init(&w, inner, sizeof(inner));
	pbw_tag(&w, 2u, 0u); pbw_varint(&w, 0u);
	if (encode_client_req(&out_target->suid, M15A_SNS_STD_MSGID_ATTR_REQ, inner, w.len, pb, sizeof(pb), &pb_len) < 0 ||
	    m15a_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		free(rx); return M15A_RC_USAGE;
	}

	dl = tr_attr->now_ns(tr_attr->ctx) + (int64_t)timeout_ms * 1000000LL;
	rc = discover_ep(tr_attr, dl, &aep, &lk_act);
	if (rc == M15A_RC_OK) {
		struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, aep.node, aep.port };
		if (tr_attr->send_pkt(tr_attr->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15A_RC_TRANSPORT;
		} else {
			rc = M15A_RC_TIMEOUT;
			for (;;) {
				struct m15a_qrtr_sockaddr src;
				int rem = calc_rem_ms(dl, tr_attr->now_ns(tr_attr->ctx));
				if (rem <= 0) break;
				ssize_t n = tr_attr->recv_pkt(tr_attr->ctx, &src, rx, M15A_RECV_BUF_SIZE, rem);
				if (n < 0) { rc = M15A_RC_TRANSPORT; break; }
				if (n == 0) break;
				if (src.sq_node != aep.node || src.sq_port != aep.port) continue;
				if ((size_t)n < M15A_QMI_HDR_SIZE || M15A_QMI_HDR_SIZE + get16(rx+5) != (size_t)n) { rc = M15A_RC_PARSE_ERROR; break; }
				uint8_t qt = rx[0]; uint16_t txn = get16(rx+1), mid = get16(rx+3), ml = get16(rx+5);
				if (qt == M15A_QMI_TYPE_RESPONSE && mid == M15A_SNS_CLIENT_RESP_V01 && txn == 1u) {
					struct qmi_resp qr;
					if (!parse_qmi_resp(rx + M15A_QMI_HDR_SIZE, ml, &qr)) { rc = M15A_RC_PARSE_ERROR; break; }
					hcid = qr.hcid; cid = qr.cid;
					if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) { rc = M15A_RC_REMOTE_REJECT; break; }
				} else if (qt == M15A_QMI_TYPE_INDICATION &&
					   (mid == M15A_SNS_CLIENT_REPORT_IND_V01 || mid == M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
					struct qmi_ind qi;
					if (!parse_qmi_ind(mid, rx + M15A_QMI_HDR_SIZE, ml, &qi)) { rc = M15A_RC_PARSE_ERROR; break; }
					if (hcid && qi.cid != cid) continue;
					size_t p = 0; struct m15a_suid ss = { 0, 0 }; bool hsrc = false;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
						if (f == 1u && wt == 2u) {
							const uint8_t *sb = NULL; size_t sbl = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &sb, &sbl) || !decode_suid(sb, sbl, &ss)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
							hsrc = true;
						} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; } }
					}
					if (!hsrc || ss.low != out_target->suid.low || ss.high != out_target->suid.high) continue;
					p = 0;
					while (p < qi.pl_len) {
						uint32_t f = 0, wt = 0;
						if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
						if (f == 2u && wt == 2u) {
							const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pll = 0, ep = 0; uint32_t emid = 0;
							if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
							while (ep < el) {
								uint32_t ef = 0, ew = 0;
								if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
								if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; } }
								else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; } }
								else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; } }
							}
							if (emid == M15A_SNS_STD_MSGID_ERROR_EVENT) { rc = M15A_RC_REMOTE_REJECT; goto attr_end; }
							if (emid == M15A_SNS_STD_MSGID_ATTR_EVENT && pl) {
								if (!parse_als_attrs(pl, pll, out_target)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; }
								rc = M15A_RC_OK; goto attr_check;
							}
						} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15A_RC_PARSE_ERROR; goto attr_end; } }
					}
				}
			}
		}
	}

attr_check:
	if (rc == M15A_RC_OK) {
		/*
		 * Note: PHYSICAL_SENSOR (attr 21) is NOT required because real R5 BU27030
		 * omits it; only reject if explicitly present and false.
		 */
		if (strcmp(out_target->name, "rohm_bu27030") != 0 ||
		    strcmp(out_target->vendor, "Rohm") != 0 ||
		    strcmp(out_target->type, "ambient_light") != 0 ||
		    !out_target->has_available || !out_target->available ||
		    !out_target->has_stream_type || out_target->stream_type != 1 ||
		    strcmp(out_target->api, "sns_ambient_light.proto") != 0 ||
		    (out_target->has_physical_sensor && !out_target->physical_sensor)) {
			snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason),
				 "gate failed name='%.20s' vendor='%.16s' type='%.16s' avail=%d st=%" PRId64 " api='%.24s'",
				 out_target->name, out_target->vendor, out_target->type,
				 out_target->available ? 1 : 0, out_target->stream_type, out_target->api);
			rc = M15A_RC_TARGET_MISMATCH;
		}
	}

attr_end:
	if (lk_act) send_del_lookup(tr_attr);
	free(rx);
	return rc;
}

/* ---------- Marker file tailing (independent SSH action markers) ---------- */

static void poll_marker_file(const char *path, long *offset, int64_t start_ns, int64_t now_ns,
			     struct m15a_marker *markers, size_t *n_markers)
{
	FILE *fp;
	char line[128];

	if (!path || !*path || !markers || !n_markers)
		return;
	fp = fopen(path, "r");
	if (!fp)
		return;
	if (fseek(fp, *offset, SEEK_SET) != 0) {
		fclose(fp);
		return;
	}
	while (fgets(line, sizeof(line), fp)) {
		char *s = line;
		size_t len;

		while (*s && isspace((unsigned char)*s)) s++;
		len = strlen(s);
		while (len > 0 && isspace((unsigned char)s[len - 1u])) s[--len] = '\0';
		if (len > 0 && *n_markers < M15A_MAX_MARKERS) {
			struct m15a_marker *mk = &markers[*n_markers];
			mk->seq = (uint32_t)(*n_markers + 1u);
			mk->host_mono_ns = now_ns;
			mk->host_rel_ms = (double)(now_ns - start_ns) / 1e6;
			snprintf(mk->label, sizeof(mk->label), "%.47s", s);
			(*n_markers)++;
			printf("MARKER seq=%u label=%s host_rel_ms=%.1f host_ns=%" PRId64 "\n",
			       mk->seq, mk->label, mk->host_rel_ms, mk->host_mono_ns);
			fflush(stdout);
		}
	}
	*offset = ftell(fp);
	fclose(fp);
}

/* ---------- Layer 1 explicit disable + drain ---------- */

static void disable_and_drain(struct m15a_transport *tr, const struct m15a_endpoint *ep,
			      const struct m15a_suid *suid, uint64_t cid, bool hcid,
			      int disable_timeout_ms, int drain_ms,
			      uint8_t *rx, struct m15a_release_info *rel)
{
	uint8_t pb[256], qmi[320];
	size_t pb_len = 0, qmi_len = 0;
	struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, ep->node, ep->port };
	int64_t ack_dl, drain_dl;

	if (m15a_encode_disable_req_pb(suid, pb, sizeof(pb), &pb_len) < 0 ||
	    m15a_build_qmi_req(2u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return;
	if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0) return;
	rel->disable_attempted = true;

	ack_dl = tr->now_ns(tr->ctx) + (int64_t)disable_timeout_ms * 1000000LL;
	while (!rel->disable_got_resp) {
		struct m15a_qrtr_sockaddr src;
		int rem = calc_rem_ms(ack_dl, tr->now_ns(tr->ctx));
		if (rem <= 0) break;
		ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15A_RECV_BUF_SIZE, rem);
		if (n <= 0) break;
		if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15A_QMI_HDR_SIZE) continue;
		if (M15A_QMI_HDR_SIZE + get16(rx+5) != (size_t)n) continue;
		if (rx[0] == M15A_QMI_TYPE_RESPONSE && get16(rx+3) == M15A_SNS_CLIENT_RESP_V01 && get16(rx+1) == 2u) {
			struct qmi_resp qr;
			if (parse_qmi_resp(rx + M15A_QMI_HDR_SIZE, get16(rx+5), &qr)) {
				rel->disable_got_resp = true;
				rel->disable_qmi_res = qr.qres;
				rel->disable_sns_res = qr.sns;
			}
		}
	}

	if (drain_ms > 0) {
		drain_dl = tr->now_ns(tr->ctx) + (int64_t)drain_ms * 1000000LL;
		for (;;) {
			struct m15a_qrtr_sockaddr src;
			int rem = calc_rem_ms(drain_dl, tr->now_ns(tr->ctx));
			if (rem <= 0) break;
			ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15A_RECV_BUF_SIZE, rem);
			if (n <= 0) break;
			if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15A_QMI_HDR_SIZE) continue;
			if (M15A_QMI_HDR_SIZE + get16(rx+5) != (size_t)n) continue;
			uint16_t mid = get16(rx+3);
			if (rx[0] == M15A_QMI_TYPE_INDICATION &&
			    (mid == M15A_SNS_CLIENT_REPORT_IND_V01 || mid == M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
				struct qmi_ind qi;
				if (parse_qmi_ind(mid, rx + M15A_QMI_HDR_SIZE, get16(rx+5), &qi) &&
				    (!hcid || qi.cid == cid)) {
					rel->post_disable_trailing++;
				}
			}
		}
	}
}

/* ---------- Summary stats computation ---------- */

static void compute_als_stats(const struct m15a_sample *samples, size_t n_samples,
			      size_t n_markers, int64_t start_ns, int64_t end_ns,
			      struct m15a_summary *s)
{
	size_t i;

	s->valid_events = n_samples;
	s->data_received = (n_samples > 0);
	s->unit_hal_verified = true; /* Verified offline from sensors.ssc.so @ 0x555cc */
	s->marker_count = n_markers;
	s->high_accuracy_events = 0;
	s->ts_backward_count = 0;
	s->ts_duplicate_count = 0;
	memset(s->status_counts, 0, sizeof(s->status_counts));
	s->steady_silence_max_ms = 0.0;
	s->session_elapsed_ms = (end_ns >= start_ns) ? (double)(end_ns - start_ns) / 1e6 : 0.0;

	if (n_samples == 0)
		return;

	s->first_event_ms = (samples[0].host_mono_ns >= start_ns)
				    ? (double)(samples[0].host_mono_ns - start_ns) / 1e6
				    : 0.0;
	s->initial_lux = (double)samples[0].lux_raw;
	s->final_lux = (double)samples[n_samples - 1u].lux_raw;
	s->min_lux = s->max_lux = s->initial_lux;

	for (i = 0; i < n_samples; i++) {
		double lx = (double)samples[i].lux_raw;
		if (samples[i].status < 4u)
			s->status_counts[samples[i].status]++;
		if (samples[i].status == 3u)
			s->high_accuracy_events++;
		if (lx < s->min_lux) s->min_lux = lx;
		if (lx > s->max_lux) s->max_lux = lx;

		if (i > 0) {
			if (samples[i].dsp_ts_ticks < samples[i - 1u].dsp_ts_ticks)
				s->ts_backward_count++;
			else if (samples[i].dsp_ts_ticks == samples[i - 1u].dsp_ts_ticks)
				s->ts_duplicate_count++;
			double gap_ms = (double)(samples[i].host_mono_ns - samples[i - 1u].host_mono_ns) / 1e6;
			if (gap_ms > s->steady_silence_max_ms)
				s->steady_silence_max_ms = gap_ms;
		}
	}
	/* Trailing silence from last event until session end (normal for steady ON_CHANGE!) */
	if (end_ns > samples[n_samples - 1u].host_mono_ns) {
		double tail_ms = (double)(end_ns - samples[n_samples - 1u].host_mono_ns) / 1e6;
		if (tail_ms > s->steady_silence_max_ms)
			s->steady_silence_max_ms = tail_ms;
	}

	s->relative_span_lux = s->max_lux - s->min_lux;
	s->relative_ratio = (s->min_lux > 0.01) ? (s->max_lux / s->min_lux)
						: (s->max_lux > 0.01 ? 999.0 : 1.0);
}

/* ---------- Bounded ON_CHANGE live capture ---------- */

enum m15a_rc m15a_capture_als_stream(struct m15a_transport *tr,
				     const struct m15a_target *target,
				     const struct m15a_live_opts *opts,
				     struct m15a_sample *samples, size_t *out_samples,
				     struct m15a_marker *markers, size_t *out_markers,
				     struct m15a_summary *summary)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0, scnt = 0, mcnt = 0;
	bool lk_act = false, cfg_sent = false, hcid = false;
	int64_t start_ns, end_dl, first_dl, end_ns;
	long marker_off = 0;
	enum m15a_rc rc = M15A_RC_OK;

	if (!tr || !target || !opts || !samples || !out_samples || !markers || !out_markers || !summary)
		return M15A_RC_USAGE;
	if (opts->max_events < M15A_MIN_EVENTS || opts->max_events > M15A_MAX_EVENTS)
		return M15A_RC_USAGE;

	*out_samples = 0;
	*out_markers = 0;
	memset(summary, 0, sizeof(*summary));
	snprintf(summary->source_label, sizeof(summary->source_label), "LIVE");
	summary->target = *target;
	summary->tick_hz = tr->tick_hz > 0 ? tr->tick_hz : 19200000ULL;
	summary->tick_hz_source = tr->tick_hz_source ? tr->tick_hz_source : "UNKNOWN";

	if (m15a_encode_on_change_req_pb(&target->suid, pb, sizeof(pb), &pb_len) < 0 ||
	    m15a_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return (summary->rc = M15A_RC_USAGE);

	if (opts->marker_file && opts->marker_file[0]) {
		FILE *mf = fopen(opts->marker_file, "w");
		if (!mf)
			return (summary->rc = M15A_RC_TRANSPORT);
		fclose(mf);
	}

	rx = malloc(M15A_RECV_BUF_SIZE);
	if (!rx) return (summary->rc = M15A_RC_TRANSPORT);

	start_ns = tr->now_ns(tr->ctx);
	rc = discover_ep(tr, start_ns + (int64_t)opts->lookup_timeout_ms * 1000000LL,
			 &summary->endpoint, &lk_act);
	if (rc != M15A_RC_OK)
		goto cleanup;
	summary->has_endpoint = true;

	{
		struct m15a_qrtr_sockaddr dst = { AF_QIPCRTR, summary->endpoint.node, summary->endpoint.port };
		start_ns = tr->now_ns(tr->ctx);
		if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15A_RC_TRANSPORT;
			goto cleanup;
		}
		cfg_sent = true;
	}

	end_dl = start_ns + (int64_t)opts->duration_ms * 1000000LL;
	first_dl = start_ns + (int64_t)opts->first_timeout_ms * 1000000LL;

	for (;;) {
		struct m15a_qrtr_sockaddr src;
		int64_t now_ns = tr->now_ns(tr->ctx);
		int64_t cur_dl = end_dl;
		int rem;
		ssize_t n;

		poll_marker_file(opts->marker_file, &marker_off, start_ns, now_ns, markers, &mcnt);

		if (opts->stop_flag && *opts->stop_flag != 0) {
			summary->release.stop_signal = (int)(*opts->stop_flag);
			rc = M15A_RC_INTERRUPTED;
			break;
		}
		if (scnt >= opts->max_events) {
			summary->hit_event_limit = true;
			rc = M15A_RC_OK;
			break;
		}
		if (now_ns >= end_dl) {
			rc = (scnt > 0) ? M15A_RC_OK : M15A_RC_TIMEOUT;
			break;
		}
		/*
		 * ON_CHANGE semantics:
		 *  - Before first event: enforce first_timeout_ms (ACK alone is NOT data).
		 *  - After first event: steady-state silence is NORMAL; wait until end_dl!
		 */
		if (scnt == 0 && first_dl < cur_dl)
			cur_dl = first_dl;

		rem = calc_rem_ms(cur_dl, now_ns);
		if (rem <= 0) {
			rc = (scnt > 0) ? M15A_RC_OK : M15A_RC_TIMEOUT;
			break;
		}
		if (opts->marker_file && opts->marker_file[0] && rem > 50)
			rem = 50;

		n = tr->recv_pkt(tr->ctx, &src, rx, M15A_RECV_BUF_SIZE, rem);
		if (n < 0) {
			if (n == -EINTR) {
				if (opts->stop_flag && *opts->stop_flag != 0) {
					summary->release.stop_signal = (int)(*opts->stop_flag);
					rc = M15A_RC_INTERRUPTED;
					break;
				}
				continue;
			}
			rc = M15A_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			now_ns = tr->now_ns(tr->ctx);
			poll_marker_file(opts->marker_file, &marker_off, start_ns, now_ns, markers, &mcnt);
			if (opts->stop_flag && *opts->stop_flag != 0) {
				summary->release.stop_signal = (int)(*opts->stop_flag);
				rc = M15A_RC_INTERRUPTED;
				break;
			}
			if (scnt == 0 && now_ns >= first_dl) {
				rc = M15A_RC_TIMEOUT;
				break;
			}
			if (now_ns >= end_dl) {
				rc = (scnt > 0) ? M15A_RC_OK : M15A_RC_TIMEOUT;
				break;
			}
			continue;
		}

		int64_t recv_ns = tr->now_ns(tr->ctx);
		poll_marker_file(opts->marker_file, &marker_off, start_ns, recv_ns, markers, &mcnt);

		if (src.sq_port == M15A_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15A_QRTR_CTRL_PKT_SIZE &&
			    get32(rx) == M15A_QRTR_CMD_DEL_SERVER &&
			    get32(rx+12) == summary->endpoint.node && get32(rx+16) == summary->endpoint.port) {
				summary->del_server_seen = true;
				rc = M15A_RC_NO_SERVICE;
				break;
			}
			summary->ignored_packets++;
			continue;
		}
		if (src.sq_node != summary->endpoint.node || src.sq_port != summary->endpoint.port) {
			summary->ignored_packets++;
			continue;
		}
		if ((size_t)n < M15A_QMI_HDR_SIZE || M15A_QMI_HDR_SIZE + get16(rx+5) != (size_t)n) {
			rc = M15A_RC_PARSE_ERROR;
			break;
		}

		uint8_t qt = rx[0];
		uint16_t txn = get16(rx+1), mid = get16(rx+3), ml = get16(rx+5);
		if (qt == M15A_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;
			if (mid != M15A_SNS_CLIENT_RESP_V01 || txn != 1u) {
				summary->ignored_packets++;
				continue;
			}
			if (!parse_qmi_resp(rx + M15A_QMI_HDR_SIZE, ml, &qr)) {
				rc = M15A_RC_PARSE_ERROR;
				break;
			}
			summary->cfg_qmi_res = qr.qres;
			summary->cfg_sns_res = qr.sns;
			hcid = qr.hcid;
			summary->client_id = qr.cid;
			if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) {
				rc = M15A_RC_REMOTE_REJECT;
				break;
			}
			summary->ack_ok = true;
			continue;
		}

		if (qt == M15A_QMI_TYPE_INDICATION &&
		    (mid == M15A_SNS_CLIENT_REPORT_IND_V01 || mid == M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			struct m15a_suid ss = { 0, 0 };
			bool hsrc = false;
			size_t p = 0, sev_in_batch = 0;

			if (!parse_qmi_ind(mid, rx + M15A_QMI_HDR_SIZE, ml, &qi)) {
				rc = M15A_RC_PARSE_ERROR;
				break;
			}
			if (hcid && qi.cid != summary->client_id) {
				summary->ignored_packets++;
				continue;
			}

			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
				if (f == 1u && wt == 2u) {
					const uint8_t *sb = NULL; size_t sbl = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &sb, &sbl) || !decode_suid(sb, sbl, &ss)) {
						rc = M15A_RC_PARSE_ERROR; goto cleanup;
					}
					hsrc = true;
				} else if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL; size_t el = 0, ep = 0; uint32_t emid = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (emid == M15A_SNS_STD_SENSOR_MSGID_EVENT) sev_in_batch++;
				} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
			}
			if (!hsrc) { rc = M15A_RC_PARSE_ERROR; break; }
			if (ss.low != target->suid.low || ss.high != target->suid.high) {
				summary->ignored_packets++;
				continue;
			}

			uint32_t bseq = 0, bidx = 0;
			if (sev_in_batch > 0) {
				summary->qmi_batches++;
				bseq = (uint32_t)summary->qmi_batches;
			}

			p = 0;
			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
				if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL, *pl = NULL;
					size_t el = 0, pll = 0, ep = 0;
					uint32_t emid = 0; uint64_t ets = 0;
					bool hmid = false, hts = false, hpl = false;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } hmid = true; }
						else if (ef == 2u && ew == 1u) { if (!pbr_f64(eb, el, &ep, &ets)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } hts = true; }
						else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } hpl = true; }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (!hmid || !hts || !hpl) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }

					if (emid == M15A_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT) {
						size_t pp = 0;
						summary->phys_cfg_seen = true;
						while (pp < pll) {
							uint32_t pf = 0, pw = 0;
							if (!pbr_tag(pl, pll, &pp, &pf, &pw)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
							if (pf == 1u && pw == 5u) {
								uint32_t rf = 0; if (!pbr_f32(pl, pll, &pp, &rf)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&summary->phys_sample_rate, &rf, 4);
							} else if (pf == 5u && pw == 2u) {
								const uint8_t *ms = NULL; size_t msl = 0;
								if (!pbr_len(pl, pll, &pp, &ms, &msl)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
								copy_clean_str(summary->phys_op_mode, sizeof(summary->phys_op_mode), ms, msl);
							} else { if (!pbr_skip(pl, pll, &pp, pw)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
						}
					} else if (emid == M15A_SNS_STD_MSGID_ERROR_EVENT) {
						size_t ep2 = 0; uint64_t ec = 0;
						while (ep2 < pll) {
							uint32_t ef = 0, ew = 0;
							if (!pbr_tag(pl, pll, &ep2, &ef, &ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
							if (ef == 1u && ew == 0u) { if (!pbr_varint(pl, pll, &ep2, &ec)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
							else { if (!pbr_skip(pl, pll, &ep2, ew)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
						}
						summary->got_error_event = true;
						summary->error_code = ec;
						rc = M15A_RC_REMOTE_REJECT;
						goto cleanup;
					} else if (emid == M15A_SNS_STD_SENSOR_MSGID_EVENT) {
						size_t sp = 0, dcnt = 0;
						float d[8] = { 0 };
						uint8_t st = 0;
						while (sp < pll) {
							uint32_t sf = 0, sw = 0;
							if (!pbr_tag(pl, pll, &sp, &sf, &sw)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
							if (sf == 1u && sw == 5u) {
								uint32_t rf = 0; float fv = 0;
								if (!pbr_f32(pl, pll, &sp, &rf)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&fv, &rf, 4);
								if (dcnt < 8u) d[dcnt] = fv;
								dcnt++;
							} else if (sf == 1u && sw == 2u) {
								const uint8_t *sl = NULL; size_t sll = 0, off = 0;
								if (!pbr_len(pl, pll, &sp, &sl, &sll) || (sll % 4u) != 0u) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
								while (off < sll) {
									uint32_t rf = get32(sl + off); float fv = 0;
									memcpy(&fv, &rf, 4);
									if (dcnt < 8u) d[dcnt] = fv;
									dcnt++; off += 4u;
								}
							} else if (sf == 2u && sw == 0u) {
								uint64_t sv = 0;
								if (!pbr_varint(pl, pll, &sp, &sv) || sv > 3u) { rc = M15A_RC_PARSE_ERROR; goto cleanup; }
								st = (uint8_t)sv;
							} else { if (!pbr_skip(pl, pll, &sp, sw)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
						}
						if (dcnt == 0u || dcnt > 8u) {
							summary->bad_len_events++;
							bidx++;
							continue;
						}
						bool finite_ok = isfinite(d[0]);
						if (dcnt >= 2u && !isfinite(d[1])) finite_ok = false;
						if (dcnt >= 3u && !isfinite(d[2])) finite_ok = false;
						if (!finite_ok) {
							summary->nonfinite_events++;
							bidx++;
							continue;
						}
						if (scnt < opts->max_events) {
							struct m15a_sample *s = &samples[scnt];
							s->seq = (uint32_t)(scnt + 1u);
							s->batch_seq = bseq;
							s->batch_idx = bidx;
							s->batch_len = (uint32_t)sev_in_batch;
							s->dsp_ts_ticks = ets;
							s->host_mono_ns = recv_ns;
							s->status = st;
							s->data_count = (uint8_t)dcnt;
							s->lux_raw = d[0];
							s->raw_data1 = (dcnt >= 2u) ? d[1] : 0.0f;
							s->raw_data2 = (dcnt >= 3u) ? d[2] : 0.0f;
							scnt++;
							if (opts->verbose || scnt <= 3u) {
								printf("ALS_EVENT seq=%u host_rel_ms=%.1f status=%u(%s) n=%u lux=%.3f raw1=%.3f raw2=%.3f\n",
								       s->seq, (double)(recv_ns - start_ns) / 1e6,
								       (unsigned)st, m15a_status_name(st), (unsigned)dcnt,
								       (double)s->lux_raw, (double)s->raw_data1, (double)s->raw_data2);
								fflush(stdout);
							}
						} else {
							summary->hit_event_limit = true;
						}
						bidx++;
					} else {
						summary->ignored_events++;
					}
				} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15A_RC_PARSE_ERROR; goto cleanup; } }
			}
			continue;
		}
		summary->ignored_packets++;
	}

cleanup:
	end_ns = tr->now_ns(tr->ctx);
	poll_marker_file(opts->marker_file, &marker_off, start_ns, end_ns, markers, &mcnt);
	if (cfg_sent && summary->has_endpoint && !summary->del_server_seen) {
		disable_and_drain(tr, &summary->endpoint, &target->suid, summary->client_id, hcid,
				  opts->disable_timeout_ms, opts->drain_ms, rx, &summary->release);
	}
	if (lk_act) {
		send_del_lookup(tr);
		summary->release.del_lookup_sent = true;
	}
	free(rx);

	*out_samples = scnt;
	*out_markers = mcnt;
	compute_als_stats(samples, scnt, mcnt, start_ns, end_ns, summary);
	summary->rc = rc;
	return rc;
}

/* ---------- CSV write / read & offline analysis ---------- */

int m15a_write_csv(const char *path, const struct m15a_summary *s,
		   const struct m15a_sample *samples, size_t n_samples,
		   const struct m15a_marker *markers, size_t n_markers)
{
	FILE *fp;
	size_t si = 0, mi = 0;
	uint64_t t0_ticks = (n_samples > 0) ? samples[0].dsp_ts_ticks : 0;
	int64_t h0_ns = 0;

	if (!path || !s) return -EINVAL;
	if (n_samples > 0 && n_markers > 0)
		h0_ns = (samples[0].host_mono_ns < markers[0].host_mono_ns)
				? samples[0].host_mono_ns : markers[0].host_mono_ns;
	else if (n_samples > 0) h0_ns = samples[0].host_mono_ns;
	else if (n_markers > 0) h0_ns = markers[0].host_mono_ns;

	fp = fopen(path, "w");
	if (!fp) return -errno;

	fprintf(fp, "# m15-ssc-als csv v1\n");
	fprintf(fp, "# source=%s\n", s->source_label[0] ? s->source_label : "LIVE");
	fprintf(fp, "# suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s stream_type=ON_CHANGE\n",
		s->target.suid.high, s->target.suid.low,
		s->target.name[0] ? s->target.name : "unknown",
		s->target.vendor[0] ? s->target.vendor : "unknown");
	fprintf(fp, "# unit_basis=HAL_DIRECT_LUX_NO_REF_METER tick_hz=%" PRIu64 " tick_hz_source=%s ack_ok=%d\n",
		s->tick_hz > 0 ? s->tick_hz : UINT64_C(19200000),
		s->tick_hz_source ? s->tick_hz_source : "UNKNOWN",
		s->ack_ok ? 1 : 0);
	fprintf(fp, "row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,lux_raw,raw_data1,raw_data2,marker_label\n");

	/* Interleave SAMPLE and MARKER rows in host_mono_ns chronological order */
	while (si < n_samples || mi < n_markers) {
		bool take_marker = false;
		if (mi < n_markers && si < n_samples)
			take_marker = (markers[mi].host_mono_ns <= samples[si].host_mono_ns);
		else if (mi < n_markers)
			take_marker = true;

		if (take_marker) {
			const struct m15a_marker *mk = &markers[mi++];
			double hrel = (double)(mk->host_mono_ns - h0_ns) / 1e6;
			fprintf(fp, "MARKER,%u,0,0,0,0,0.000,%" PRId64 ",%.3f,0,0,0.000000,0.000000,0.000000,%s\n",
				mk->seq, mk->host_mono_ns, hrel, mk->label);
		} else {
			const struct m15a_sample *p = &samples[si++];
			double drel = (double)((int64_t)(p->dsp_ts_ticks - t0_ticks)) * 1000.0 /
				      (double)(s->tick_hz > 0 ? s->tick_hz : 19200000ULL);
			double hrel = (double)(p->host_mono_ns - h0_ns) / 1e6;
			fprintf(fp, "SAMPLE,%u,%u,%u,%u,%" PRIu64 ",%.3f,%" PRId64 ",%.3f,%u,%u,%.6f,%.6f,%.6f,-\n",
				p->seq, p->batch_seq, p->batch_idx, p->batch_len,
				p->dsp_ts_ticks, drel, p->host_mono_ns, hrel,
				(unsigned)p->status, (unsigned)p->data_count,
				(double)p->lux_raw, (double)p->raw_data1, (double)p->raw_data2);
		}
	}

	if (fclose(fp) != 0) return -errno;
	return 0;
}

static int read_als_csv(const char *path, struct m15a_sample *samples, size_t max_s, size_t *out_s,
			struct m15a_marker *markers, size_t max_m, size_t *out_m,
			uint64_t *out_tick_hz, char *out_src, size_t src_cap,
			bool *out_ack, size_t *out_bad_lines)
{
	FILE *fp = fopen(path, "r");
	char line[512];
	size_t sc = 0, mc = 0, bad = 0;

	if (!fp) return -errno;
	*out_s = 0; *out_m = 0;
	if (out_tick_hz) *out_tick_hz = 0;
	if (out_src && src_cap > 0) snprintf(out_src, src_cap, "REPLAY");
	if (out_ack) *out_ack = false;

	while (fgets(line, sizeof(line), fp)) {
		if (line[0] == '#') {
			const char *tk = strstr(line, " tick_hz=");
			const char *ak = strstr(line, " ack_ok=");
			if (tk && out_tick_hz) {
				unsigned long long v = strtoull(tk + 9, NULL, 10);
				if (v > 0) *out_tick_hz = (uint64_t)v;
			}
			if (ak && out_ack) *out_ack = (atoi(ak + 8) != 0);
			if (strncmp(line, "# source=", 9) == 0 && out_src && src_cap > 0) {
				char tmp[32];
				if (sscanf(line + 9, "%31s", tmp) == 1)
					snprintf(out_src, src_cap, "%s", tmp);
			}
			continue;
		}
		if (strncmp(line, "row_type,", 9) == 0 || line[0] == '\n' || line[0] == '\r')
			continue;

		char rtype[16], lbl[48];
		unsigned int seq = 0, bseq = 0, bidx = 0, blen = 0, st = 0, dcnt = 0;
		uint64_t dsp_ts = 0;
		int64_t host_ns = 0;
		double drel = 0, hrel = 0, lx = 0, r1 = 0, r2 = 0;

		int m = sscanf(line,
			       "%15[^,],%u,%u,%u,%u,%" SCNu64 ",%lf,%" SCNd64 ",%lf,%u,%u,%lf,%lf,%lf,%47s",
			       rtype, &seq, &bseq, &bidx, &blen, &dsp_ts, &drel,
			       &host_ns, &hrel, &st, &dcnt, &lx, &r1, &r2, lbl);
		if (m < 14) {
			bad++;
			continue;
		}
		if (strcmp(rtype, "SAMPLE") == 0) {
			if (!isfinite(lx) || !isfinite(r1) || !isfinite(r2)) { bad++; continue; }
			if (sc < max_s) {
				samples[sc].seq = seq; samples[sc].batch_seq = bseq;
				samples[sc].batch_idx = bidx; samples[sc].batch_len = blen;
				samples[sc].dsp_ts_ticks = dsp_ts; samples[sc].host_mono_ns = host_ns;
				samples[sc].status = (uint8_t)st; samples[sc].data_count = (uint8_t)dcnt;
				samples[sc].lux_raw = (float)lx; samples[sc].raw_data1 = (float)r1;
				samples[sc].raw_data2 = (float)r2;
				sc++;
			}
		} else if (strcmp(rtype, "MARKER") == 0) {
			if (mc < max_m) {
				markers[mc].seq = seq;
				markers[mc].host_mono_ns = host_ns;
				markers[mc].host_rel_ms = hrel;
				snprintf(markers[mc].label, sizeof(markers[mc].label), "%s", (m >= 15) ? lbl : "mark");
				mc++;
			}
		} else {
			bad++;
		}
	}
	fclose(fp);
	*out_s = sc;
	*out_m = mc;
	if (out_bad_lines) *out_bad_lines = bad;
	return 0;
}

enum m15a_rc m15a_replay_csv(const char *path, uint64_t override_tick_hz,
			     struct m15a_summary *summary)
{
	struct m15a_sample *samples = malloc(M15A_MAX_EVENTS * sizeof(*samples));
	struct m15a_marker *markers = malloc(M15A_MAX_MARKERS * sizeof(*markers));
	size_t sc = 0, mc = 0, bad = 0;
	uint64_t csv_tk = 0;
	bool ack = false;
	int err;

	if (!samples || !markers) { free(samples); free(markers); return M15A_RC_TRANSPORT; }
	memset(summary, 0, sizeof(*summary));
	err = read_als_csv(path, samples, M15A_MAX_EVENTS, &sc, markers, M15A_MAX_MARKERS, &mc,
			   &csv_tk, summary->source_label, sizeof(summary->source_label), &ack, &bad);
	if (err < 0) {
		free(samples); free(markers);
		return (summary->rc = M15A_RC_TRANSPORT);
	}
	summary->ack_ok = ack;
	summary->bad_csv_lines = bad;
	if (override_tick_hz > 0) { summary->tick_hz = override_tick_hz; summary->tick_hz_source = "CLI_OVERRIDE"; }
	else if (csv_tk > 0) { summary->tick_hz = csv_tk; summary->tick_hz_source = "CSV_HEADER"; }
	else { summary->tick_hz = m15a_detect_tick_hz(&summary->tick_hz_source); }

	int64_t s0 = (sc > 0) ? samples[0].host_mono_ns : 0;
	int64_t s1 = (sc > 0) ? samples[sc - 1u].host_mono_ns : 0;
	if (mc > 0 && markers[mc - 1u].host_mono_ns > s1) s1 = markers[mc - 1u].host_mono_ns;
	compute_als_stats(samples, sc, mc, s0, s1, summary);

	if (sc == 0) summary->rc = (bad > 0) ? M15A_RC_PARSE_ERROR : M15A_RC_EMPTY_LIST;
	else summary->rc = M15A_RC_OK;

	free(samples); free(markers);
	return summary->rc;
}

static bool is_cover_label(const char *s)
{
	return strncmp(s, "cover", 5) == 0 || strncmp(s, "dark", 4) == 0;
}

static bool is_uncover_label(const char *s)
{
	return strncmp(s, "uncover", 7) == 0 || strncmp(s, "bright", 6) == 0 ||
	       strncmp(s, "light", 5) == 0 || strncmp(s, "restore", 7) == 0;
}

enum m15a_rc m15a_analyze_cycles_csv(const char *path, size_t min_cycles,
				     double min_drop_ratio, double min_recover_ratio,
				     struct m15a_cycles_report *r)
{
	struct m15a_sample *samples = malloc(M15A_MAX_EVENTS * sizeof(*samples));
	struct m15a_marker *markers = malloc(M15A_MAX_MARKERS * sizeof(*markers));
	size_t sc = 0, mc = 0, bad = 0, i;
	uint64_t csv_tk = 0;
	bool ack = false;
	int err;

	if (!path || !r) { free(samples); free(markers); return M15A_RC_USAGE; }
	if (!samples || !markers) { free(samples); free(markers); return M15A_RC_TRANSPORT; }
	memset(r, 0, sizeof(*r));

	err = read_als_csv(path, samples, M15A_MAX_EVENTS, &sc, markers, M15A_MAX_MARKERS, &mc,
			   &csv_tk, r->source_label, sizeof(r->source_label), &ack, &bad);
	if (err < 0) {
		snprintf(r->verdict, sizeof(r->verdict), "FAIL read CSV: %s", strerror(-err));
		free(samples); free(markers);
		return M15A_RC_TRANSPORT;
	}

	r->ack_ok = ack;
	r->data_received = (sc > 0);
	r->unit_hal_verified = true;
	r->total_samples = sc;
	r->total_markers = mc;
	r->order_ok = true;

	if (sc == 0 || mc < 2u) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "FAIL insufficient data (samples=%zu markers=%zu)", sc, mc);
		free(samples); free(markers);
		return M15A_RC_ANALYSIS_FAIL;
	}

	/* Pair cover -> uncover markers in strict alternating order */
	int64_t h0 = (samples[0].host_mono_ns < markers[0].host_mono_ns)
			     ? samples[0].host_mono_ns : markers[0].host_mono_ns;
	bool expect_cover = true;
	size_t cur_cover_idx = 0;

	for (i = 0; i < mc; i++) {
		if (is_cover_label(markers[i].label)) {
			if (!expect_cover) { r->order_ok = false; break; }
			cur_cover_idx = i;
			expect_cover = false;
		} else if (is_uncover_label(markers[i].label)) {
			if (expect_cover) { r->order_ok = false; break; }
			if (r->cycle_count < M15A_MAX_CYCLES) {
				struct m15a_cycle_stat *cs = &r->cycles[r->cycle_count];
				int64_t t_cov = markers[cur_cover_idx].host_mono_ns;
				int64_t t_unc = markers[i].host_mono_ns;
				int64_t t_next = INT64_MAX;

				/* Next cover marker bounds the uncover recovery window */
				for (size_t k = i + 1u; k < mc; k++) {
					if (is_cover_label(markers[k].label)) {
						t_next = markers[k].host_mono_ns;
						break;
					}
				}

				cs->cycle_idx = (uint32_t)(r->cycle_count + 1u);
				snprintf(cs->cover_label, sizeof(cs->cover_label), "%s", markers[cur_cover_idx].label);
				snprintf(cs->uncover_label, sizeof(cs->uncover_label), "%s", markers[i].label);
				cs->cover_ms = (double)(t_cov - h0) / 1e6;
				cs->uncover_ms = (double)(t_unc - h0) / 1e6;

				/* Pre-cover baseline: last sample <= t_cov (or first sample if none before) */
				double base_lx = (double)samples[0].lux_raw;
				for (size_t j = 0; j < sc; j++) {
					if (samples[j].host_mono_ns <= t_cov)
						base_lx = (double)samples[j].lux_raw;
					else
						break;
				}
				cs->base_lux = base_lx;

				/* Cover window: [t_cov, t_unc) */
				double dmin = base_lx;
				bool cov_resp = false;
				double cov_lat = 0.0;
				for (size_t j = 0; j < sc; j++) {
					if (samples[j].host_mono_ns < t_cov) continue;
					if (samples[j].host_mono_ns >= t_unc) break;
					double lx = (double)samples[j].lux_raw;
					if (lx < dmin) dmin = lx;
					if (!cov_resp && lx < base_lx * (1.0 - min_drop_ratio * 0.5)) {
						cov_resp = true;
						cov_lat = (double)(samples[j].host_mono_ns - t_cov) / 1e6;
					}
				}
				cs->dark_min_lux = dmin;
				cs->drop_lux = base_lx - dmin;
				cs->drop_ratio = (base_lx > 1e-3) ? (cs->drop_lux / base_lx) : 0.0;
				cs->cover_responded = cov_resp;
				cs->cover_latency_ms = cov_lat;

				/* Uncover window: [t_unc, t_next) */
				double bmax = dmin;
				bool unc_resp = false;
				double unc_lat = 0.0;
				for (size_t j = 0; j < sc; j++) {
					if (samples[j].host_mono_ns < t_unc) continue;
					if (samples[j].host_mono_ns >= t_next) break;
					double lx = (double)samples[j].lux_raw;
					if (lx > bmax) bmax = lx;
					if (!unc_resp && lx > dmin + (base_lx - dmin) * 0.5) {
						unc_resp = true;
						unc_lat = (double)(samples[j].host_mono_ns - t_unc) / 1e6;
					}
				}
				cs->bright_max_lux = bmax;
				cs->recover_ratio = (base_lx > 1e-3) ? (bmax / base_lx) : 0.0;
				cs->uncover_responded = unc_resp;
				cs->uncover_latency_ms = unc_lat;

				if (base_lx <= 1e-3) {
					snprintf(cs->fail_reason, sizeof(cs->fail_reason), "baseline lux too low (<=0)");
				} else if (!cov_resp || cs->drop_ratio < min_drop_ratio) {
					snprintf(cs->fail_reason, sizeof(cs->fail_reason),
						 "NO_RESPONSE or drop_ratio %.2f < %.2f", cs->drop_ratio, min_drop_ratio);
				} else if (!unc_resp || cs->recover_ratio < min_recover_ratio) {
					snprintf(cs->fail_reason, sizeof(cs->fail_reason),
						 "NO_RECOVERY or recover_ratio %.2f < %.2f", cs->recover_ratio, min_recover_ratio);
				} else {
					cs->pass = true;
					r->passed_cycles++;
				}
				r->cycle_count++;
			}
			expect_cover = true;
		}
	}
	if (!expect_cover)
		r->order_ok = false; /* Dangling cover without uncover */

	r->relative_cycles_ok = r->order_ok && r->cycle_count >= min_cycles &&
				r->passed_cycles == r->cycle_count;
	r->pass = r->data_received && r->relative_cycles_ok;

	if (r->pass) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "PASS %zu/%zu cover/uncover cycles verified (relative response only; no ref lux meter)",
			 r->passed_cycles, r->cycle_count);
		free(samples); free(markers);
		return M15A_RC_OK;
	}
	snprintf(r->verdict, sizeof(r->verdict),
		 "FAIL order_ok=%d passed=%zu/%zu required=%zu",
		 r->order_ok ? 1 : 0, r->passed_cycles, r->cycle_count, min_cycles);
	free(samples); free(markers);
	return M15A_RC_ANALYSIS_FAIL;
}

/* ---------- Real Linux AF_QIPCRTR transport ---------- */

struct qrtr_ctx { int fd; };

static int qrtr_send(void *vc, const struct m15a_qrtr_sockaddr *dst, const uint8_t *b, size_t n)
{
	struct qrtr_ctx *c = vc;
	ssize_t r = sendto(c->fd, b, n, 0, (const struct sockaddr *)dst, sizeof(*dst));
	if (r < 0) return -errno;
	return ((size_t)r == n) ? 0 : -EIO;
}

static ssize_t qrtr_recv(void *vc, struct m15a_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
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

int m15a_open_qrtr_transport(struct m15a_transport *tr)
{
	struct qrtr_ctx *c;
	struct m15a_qrtr_sockaddr self;
	socklen_t sl = sizeof(self);
	int fd;

	if (!tr) return -EINVAL;
	memset(tr, 0, sizeof(*tr));
	fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0) return -errno;
	memset(&self, 0, sizeof(self));
	if (getsockname(fd, (struct sockaddr *)&self, &sl) < 0) { int e = errno; close(fd); return -e; }
	c = malloc(sizeof(*c));
	if (!c) { close(fd); return -ENOMEM; }
	c->fd = fd;
	tr->ctx = c; tr->local_node = self.sq_node; tr->local_port = self.sq_port;
	tr->tick_hz = m15a_detect_tick_hz(&tr->tick_hz_source);
	tr->send_pkt = qrtr_send; tr->recv_pkt = qrtr_recv;
	tr->now_ns = qrtr_now_ns; tr->close_fn = qrtr_close;
	return 0;
}

void m15a_close_transport(struct m15a_transport *tr)
{
	if (!tr) return;
	if (tr->close_fn) tr->close_fn(tr->ctx);
	memset(tr, 0, sizeof(*tr));
}

/* ---------- Printers ---------- */

void m15a_print_summary(const struct m15a_summary *s)
{
	printf("=== M15-T4-A ALS SUMMARY ===\n");
	printf("source=%s rc=%d(%s) stream_type=ON_CHANGE unit_basis=HAL_DIRECT_LUX_NO_REF_METER\n",
	       s->source_label[0] ? s->source_label : "UNKNOWN", (int)s->rc, m15a_rc_name(s->rc));
	printf("verdict_layers ack_ok=%d data_received=%d unit_hal_verified=%d relative_cycles=RUN_ANALYZE_CYCLES\n",
	       s->ack_ok ? 1 : 0, s->data_received ? 1 : 0, s->unit_hal_verified ? 1 : 0);
	if (s->has_endpoint) {
		printf("target suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s avail=%d phys_attr=%s\n",
		       s->target.suid.high, s->target.suid.low, s->target.name, s->target.vendor,
		       s->target.available ? 1 : 0,
		       s->target.has_physical_sensor ? (s->target.physical_sensor ? "true" : "false") : "ABSENT");
	}
	printf("events valid=%zu high_acc(st3)=%zu bad_len=%zu nonfinite=%zu bad_csv=%zu batches=%zu markers=%zu ignored_pkt=%zu ignored_ev=%zu\n",
	       s->valid_events, s->high_accuracy_events, s->bad_len_events, s->nonfinite_events,
	       s->bad_csv_lines, s->qmi_batches, s->marker_count, s->ignored_packets, s->ignored_events);
	printf("timing first_event_ms=%.2f session_ms=%.1f steady_silence_max_ms=%.1f ts_backward=%zu ts_dup=%zu tick_hz=%" PRIu64 "(%s)\n",
	       s->first_event_ms, s->session_elapsed_ms, s->steady_silence_max_ms,
	       s->ts_backward_count, s->ts_duplicate_count,
	       s->tick_hz, s->tick_hz_source ? s->tick_hz_source : "UNKNOWN");
	printf("status unreliable=%zu low=%zu medium=%zu high=%zu\n",
	       s->status_counts[0], s->status_counts[1], s->status_counts[2], s->status_counts[3]);
	printf("lux initial=%.3f final=%.3f min=%.3f max=%.3f span=%.3f ratio=%.2fx (no ref lux meter -> relative only)\n",
	       s->initial_lux, s->final_lux, s->min_lux, s->max_lux,
	       s->relative_span_lux, s->relative_ratio);
	printf("release disable_sent=%d disable_ack=%d qmi_res=%u sns_res=%u post_disable_trailing=%zu del_lookup=%d sock_closed=%d stop_sig=%d\n",
	       s->release.disable_attempted ? 1 : 0, s->release.disable_got_resp ? 1 : 0,
	       s->release.disable_qmi_res, s->release.disable_sns_res,
	       s->release.post_disable_trailing, s->release.del_lookup_sent ? 1 : 0,
	       s->release.socket_closed ? 1 : 0, s->release.stop_signal);
}

void m15a_print_cycles_report(const struct m15a_cycles_report *r)
{
	size_t i;

	printf("=== M15-T4-A ALS COVER/UNCOVER ANALYSIS ===\n");
	printf("source=%s ack_ok=%d data_received=%d unit_hal_verified=%d relative_cycles_ok=%d samples=%zu markers=%zu\n",
	       r->source_label[0] ? r->source_label : "UNKNOWN",
	       r->ack_ok ? 1 : 0, r->data_received ? 1 : 0,
	       r->unit_hal_verified ? 1 : 0, r->relative_cycles_ok ? 1 : 0,
	       r->total_samples, r->total_markers);
	for (i = 0; i < r->cycle_count; i++) {
		const struct m15a_cycle_stat *c = &r->cycles[i];
		printf("  CYCLE[%u] %s@%.0fms->%s@%.0fms base=%.2f dark_min=%.2f drop=%.2f(%.1f%%) cov_lat=%s%.1fms"
		       " rec_max=%.2f(%.1f%%) unc_lat=%s%.1fms pass=%d%s%s\n",
		       c->cycle_idx, c->cover_label, c->cover_ms, c->uncover_label, c->uncover_ms,
		       c->base_lux, c->dark_min_lux, c->drop_lux, c->drop_ratio * 100.0,
		       c->cover_responded ? "" : "NO_RESP/", c->cover_latency_ms,
		       c->bright_max_lux, c->recover_ratio * 100.0,
		       c->uncover_responded ? "" : "NO_RESP/", c->uncover_latency_ms,
		       c->pass ? 1 : 0, c->fail_reason[0] ? " fail=" : "", c->fail_reason);
	}
	printf("NOTE: latencies include human + independent-SSH manual marker error; no ref lux meter (relative check only).\n");
	printf("ALS_CYCLES_VERDICT %s\n", r->verdict);
}
