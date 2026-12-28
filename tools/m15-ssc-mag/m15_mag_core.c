/*
 * m15_mag_core.c - Bounded streaming SSC QMC630x magnetometer sampler & offline analyzer
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_mag_core.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ---------- Helpers ---------- */

const char *m15m_rc_name(enum m15m_rc rc)
{
	switch (rc) {
	case M15M_RC_OK: return "OK";
	case M15M_RC_USAGE: return "USAGE";
	case M15M_RC_NO_SERVICE: return "NO_SERVICE";
	case M15M_RC_TRANSPORT: return "TRANSPORT";
	case M15M_RC_TIMEOUT: return "TIMEOUT";
	case M15M_RC_REMOTE_REJECT: return "REMOTE_REJECT";
	case M15M_RC_PARSE_ERROR: return "PARSE_ERROR";
	case M15M_RC_EMPTY_LIST: return "EMPTY_LIST";
	case M15M_RC_TARGET_MISMATCH: return "TARGET_MISMATCH";
	case M15M_RC_INTERRUPTED: return "INTERRUPTED";
	case M15M_RC_ANALYSIS_FAIL: return "ANALYSIS_FAIL";
	case M15M_RC_RELEASE_FAIL: return "RELEASE_FAIL";
	default: return "UNKNOWN";
	}
}

const char *m15m_status_name(uint8_t st)
{
	switch (st) {
	case 0: return "UNRELIABLE";
	case 1: return "ACCURACY_LOW";
	case 2: return "ACCURACY_MEDIUM";
	case 3: return "ACCURACY_HIGH";
	default: return "UNKNOWN";
	}
}

const char *m15m_meta_state_name(enum m15m_meta_state st)
{
	switch (st) {
	case M15M_META_LIVE_OBSERVED_YES: return "LIVE_OBSERVED_YES";
	case M15M_META_LIVE_OBSERVED_NO: return "LIVE_OBSERVED_NO";
	case M15M_META_CSV_HEADER_YES: return "CSV_HEADER_CLAIMED_YES";
	case M15M_META_CSV_HEADER_NO: return "CSV_HEADER_CLAIMED_NO";
	case M15M_META_UNVERIFIED:
	default: return "UNVERIFIED";
	}
}

uint64_t m15m_detect_tick_hz(const char **out_source)
{
#if defined(__aarch64__)
	uint64_t frq = 0;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
	if (frq > 0) {
		if (out_source) *out_source = "cntfrq_el0";
		return frq;
	}
#endif
	if (out_source) *out_source = "FALLBACK_19200000";
	return UINT64_C(19200000);
}

bool m15m_is_allowed_rate(float rate_hz)
{
	static const float allowed[4] = { 10.0f, 20.0f, 50.0f, 100.0f };
	for (size_t i = 0; i < 4u; i++) {
		if (fabsf(rate_hz - allowed[i]) < 0.01f)
			return true;
	}
	return false;
}

void m15m_default_rot_opts(struct m15m_rot_opts *opts)
{
	if (!opts) return;
	memset(opts, 0, sizeof(*opts));
	opts->min_status = 1u;
	opts->trim_start_ms = 300;
	opts->stable_win_ms = 2500;
	opts->trim_end_ms = 500;
	opts->min_seg_samples = 20u;
	opts->k_sigma = 10.0;
	opts->k_res = 20.0;
	opts->resolution_override = 0.0;
	opts->ret_span_frac = 0.30;
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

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

static int calc_rem_ms(int64_t deadline_ns, int64_t now_ns)
{
	int64_t diff = deadline_ns - now_ns;
	if (diff <= 0) return 0;
	int64_t ms = (diff + INT64_C(999999)) / INT64_C(1000000);
	if (ms > 60000) ms = 60000;
	return (int)ms;
}

static void copy_clean_str(char *dst, size_t cap, const uint8_t *src, size_t len)
{
	size_t n = len, o = 0;
	if (!dst || cap == 0) return;
	while (n > 0 && src[n - 1u] == 0u) n--;
	for (size_t i = 0; i < n && o + 1u < cap; i++) {
		unsigned char c = src[i];
		dst[o++] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
	}
	dst[o] = '\0';
}

/* ---------- Protobuf writer & reader ---------- */

struct pbw { uint8_t *b; size_t cap, len; };

static int pbw_bytes(struct pbw *w, const void *src, size_t n)
{
	if (n > w->cap - w->len) return -ENOBUFS;
	memcpy(w->b + w->len, src, n);
	w->len += n;
	return 0;
}

static int pbw_varint(struct pbw *w, uint64_t v)
{
	uint8_t t[10];
	size_t n = 0;
	do {
		uint8_t x = (uint8_t)(v & 0x7fu);
		v >>= 7;
		if (v) x |= 0x80u;
		t[n++] = x;
	} while (v);
	return pbw_bytes(w, t, n);
}

static int pbw_tag(struct pbw *w, uint32_t f, uint32_t wt)
{
	return pbw_varint(w, ((uint64_t)f << 3) | (wt & 7u));
}

static int pbw_f32(struct pbw *w, uint32_t f, uint32_t v)
{
	uint8_t b[4];
	put32(b, v);
	if (pbw_tag(w, f, 5u) < 0) return -ENOBUFS;
	return pbw_bytes(w, b, 4u);
}

static int pbw_flt(struct pbw *w, uint32_t f, float v)
{
	uint32_t raw = 0;
	memcpy(&raw, &v, 4u);
	return pbw_f32(w, f, raw);
}

static int pbw_f64(struct pbw *w, uint32_t f, uint64_t v)
{
	uint8_t b[8];
	put64(b, v);
	if (pbw_tag(w, f, 1u) < 0) return -ENOBUFS;
	return pbw_bytes(w, b, 8u);
}

static int pbw_len(struct pbw *w, uint32_t f, const void *d, size_t n)
{
	if (pbw_tag(w, f, 2u) < 0 || pbw_varint(w, n) < 0) return -ENOBUFS;
	return pbw_bytes(w, d, n);
}

static bool pbr_varint(const uint8_t *b, size_t n, size_t *p, uint64_t *out)
{
	uint64_t v = 0;
	unsigned sh = 0;
	while (*p < n && sh < 64u) {
		uint8_t x = b[(*p)++];
		v |= (uint64_t)(x & 0x7fu) << sh;
		if (!(x & 0x80u)) { *out = v; return true; }
		sh += 7u;
	}
	return false;
}

static bool pbr_tag(const uint8_t *b, size_t n, size_t *p, uint32_t *f, uint32_t *wt)
{
	uint64_t v = 0;
	if (!pbr_varint(b, n, p, &v) || (v >> 3) == 0u) return false;
	*f = (uint32_t)(v >> 3);
	*wt = (uint32_t)(v & 7u);
	return true;
}

static bool pbr_f32(const uint8_t *b, size_t n, size_t *p, uint32_t *out)
{
	if (*p + 4u > n) return false;
	*out = get32(b + *p);
	*p += 4u;
	return true;
}

static bool pbr_f64(const uint8_t *b, size_t n, size_t *p, uint64_t *out)
{
	if (*p + 8u > n) return false;
	*out = get64(b + *p);
	*p += 8u;
	return true;
}

static bool pbr_len(const uint8_t *b, size_t n, size_t *p, const uint8_t **d, size_t *dl)
{
	uint64_t l = 0;
	if (!pbr_varint(b, n, p, &l) || l > n - *p) return false;
	*d = b + *p;
	*dl = (size_t)l;
	*p += (size_t)l;
	return true;
}

static bool pbr_skip(const uint8_t *b, size_t n, size_t *p, uint32_t wt)
{
	uint64_t v = 0;
	const uint8_t *d = NULL;
	size_t dl = 0;
	switch (wt) {
	case 0u: return pbr_varint(b, n, p, &v);
	case 1u: if (*p + 8u > n) return false; *p += 8u; return true;
	case 2u: return pbr_len(b, n, p, &d, &dl);
	case 5u: if (*p + 4u > n) return false; *p += 4u; return true;
	default: return false;
	}
}

/* ---------- Wire builders ---------- */

void m15m_build_qrtr_ctrl(uint8_t out[M15M_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
	put32(out + 0, cmd);
	put32(out + 4, service);
	put32(out + 8, instance);
	put32(out + 12, node);
	put32(out + 16, port);
}

int m15m_build_qmi_req(uint16_t txn, const uint8_t *pb, size_t pb_len,
		       uint8_t *out, size_t cap, size_t *out_len)
{
	size_t tlv1_val = 2u + pb_len;
	size_t msg_len = (3u + tlv1_val) + 4u;
	size_t o = M15M_QMI_HDR_SIZE;

	if (!pb || !out || !out_len || pb_len == 0 || pb_len > M15M_SNS_MAX_PAYLOAD_V01)
		return -EINVAL;
	if (M15M_QMI_HDR_SIZE + msg_len > cap)
		return -ENOBUFS;

	out[0] = M15M_QMI_TYPE_REQUEST;
	put16(out + 1, txn);
	put16(out + 3, M15M_SNS_CLIENT_REQ_V01);
	put16(out + 5, (uint16_t)msg_len);

	out[o++] = 0x01u;
	put16(out + o, (uint16_t)tlv1_val); o += 2u;
	put16(out + o, (uint16_t)pb_len);   o += 2u;
	memcpy(out + o, pb, pb_len);        o += pb_len;

	out[o++] = 0x10u; /* use_jumbo_report = 1 */
	put16(out + o, 1u); o += 2u;
	out[o++] = 1u;

	*out_len = o;
	return 0;
}

static int encode_client_req(const struct m15m_suid *suid, uint32_t msg_id,
			     const uint8_t *std_req, size_t std_req_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t suid_b[32], susp_b[8];
	struct pbw sw = { suid_b, sizeof(suid_b), 0 };
	struct pbw sp = { susp_b, sizeof(susp_b), 0 };
	struct pbw mw = { out, cap, 0 };

	if (pbw_f64(&sw, 1u, suid->low) < 0 || pbw_f64(&sw, 2u, suid->high) < 0)
		return -ENOBUFS;
	if (pbw_tag(&sp, 1u, 0u) < 0 || pbw_varint(&sp, 0u) < 0 ||
	    pbw_tag(&sp, 2u, 0u) < 0 || pbw_varint(&sp, 0u) < 0)
		return -ENOBUFS;

	if (pbw_len(&mw, 1u, suid_b, sw.len) < 0 ||
	    pbw_f32(&mw, 2u, msg_id) < 0 ||
	    pbw_len(&mw, 3u, susp_b, sp.len) < 0 ||
	    pbw_len(&mw, 4u, std_req, std_req_len) < 0)
		return -ENOBUFS;

	*out_len = mw.len;
	return 0;
}

static int encode_suid_req_pb(const char *dt, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t pl[64], req[96];
	struct pbw pw = { pl, sizeof(pl), 0 }, rw = { req, sizeof(req), 0 };
	struct m15m_suid lk = { M15M_SUID_LOOKUP_LOW, M15M_SUID_LOOKUP_HIGH };

	if (pbw_len(&pw, 1u, dt, strlen(dt)) < 0 ||
	    pbw_tag(&pw, 2u, 0u) < 0 || pbw_varint(&pw, 0u) < 0 ||
	    pbw_len(&rw, 2u, pl, pw.len) < 0)
		return -ENOBUFS;
	return encode_client_req(&lk, M15M_SNS_SUID_MSGID_REQ, req, rw.len, out, cap, out_len);
}

static int encode_attr_req_pb(const struct m15m_suid *suid, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t pl[8], req[24];
	struct pbw pw = { pl, sizeof(pl), 0 }, rw = { req, sizeof(req), 0 };

	if (pbw_tag(&pw, 1u, 0u) < 0 || pbw_varint(&pw, 0u) < 0 ||
	    pbw_len(&rw, 2u, pl, pw.len) < 0)
		return -ENOBUFS;
	return encode_client_req(suid, M15M_SNS_STD_MSGID_ATTR_REQ, req, rw.len, out, cap, out_len);
}

int m15m_encode_mag_config_req_pb(const struct m15m_suid *suid, float rate_hz,
				  uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t cfg[16], req[32];
	struct pbw cw = { cfg, sizeof(cfg), 0 };
	struct pbw rw = { req, sizeof(req), 0 };

	if (!suid || !out || !out_len || !m15m_is_allowed_rate(rate_hz))
		return -EINVAL;
	/* sns_std_sensor_config { sample_rate = rate_hz } (field 1, tag 0x0d, fixed32 float) */
	if (pbw_flt(&cw, 1u, rate_hz) < 0)
		return -ENOBUFS;
	/* sns_std_request { payload = cfg } (field 2, tag 0x12; no batching) */
	if (pbw_len(&rw, 2u, cfg, cw.len) < 0)
		return -ENOBUFS;
	return encode_client_req(suid, M15M_SNS_STD_SENSOR_MSGID_CONFIG,
				 req, rw.len, out, cap, out_len);
}

int m15m_encode_disable_req_pb(const struct m15m_suid *suid,
			       uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t empty = 0;
	if (!suid || !out || !out_len) return -EINVAL;
	return encode_client_req(suid, M15M_SNS_CLIENT_MSGID_DISABLE_REQ,
				 &empty, 0u, out, cap, out_len);
}

/* ---------- QMI & Protobuf decoders ---------- */

struct qmi_resp { uint16_t qres, qerr; bool hcid, hsns; uint64_t cid; uint32_t sns; };
struct qmi_ind  { uint64_t cid; const uint8_t *pl; size_t pl_len; };

static bool parse_qmi_resp(const uint8_t *b, size_t n, struct qmi_resp *r)
{
	size_t o = 0;
	bool hres = false;
	memset(r, 0, sizeof(*r));
	while (o < n) {
		if (o + 3u > n) return false;
		uint8_t t = b[o];
		uint16_t l = get16(b + o + 1u);
		o += 3u;
		if (o + l > n) return false;
		if (t == 0x02u && l == 4u) { r->qres = get16(b + o); r->qerr = get16(b + o + 2u); hres = true; }
		else if (t == 0x10u && l == 8u) { r->cid = get64(b + o); r->hcid = true; }
		else if (t == 0x11u && l == 4u) { r->sns = get32(b + o); r->hsns = true; }
		o += l;
	}
	return hres;
}

static bool parse_qmi_ind(uint16_t mid, const uint8_t *b, size_t n, struct qmi_ind *q)
{
	size_t o = 0;
	bool hcid = false, hpl = false;
	size_t max_pl = (mid == M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01)
				? M15M_SNS_MAX_JUMBO_PAYLOAD_V01 : M15M_SNS_MAX_PAYLOAD_V01;
	memset(q, 0, sizeof(*q));
	while (o < n) {
		if (o + 3u > n) return false;
		uint8_t t = b[o];
		uint16_t l = get16(b + o + 1u);
		o += 3u;
		if (o + l > n) return false;
		if (t == 0x01u && l == 8u) { q->cid = get64(b + o); hcid = true; }
		else if (t == 0x02u) {
			if (l < 2u) return false;
			uint16_t pl = get16(b + o);
			if ((size_t)pl + 2u != l || pl > max_pl) return false;
			q->pl = b + o + 2u; q->pl_len = pl; hpl = true;
		}
		o += l;
	}
	return hcid && hpl;
}

static bool decode_suid(const uint8_t *b, size_t n, struct m15m_suid *s)
{
	size_t p = 0;
	bool hl = false, hh = false;
	while (p < n) {
		uint32_t f = 0, wt = 0;
		if (!pbr_tag(b, n, &p, &f, &wt)) return false;
		if (f == 1u && wt == 1u) { if (!pbr_f64(b, n, &p, &s->low)) return false; hl = true; }
		else if (f == 2u && wt == 1u) { if (!pbr_f64(b, n, &p, &s->high)) return false; hh = true; }
		else { if (!pbr_skip(b, n, &p, wt)) return false; }
	}
	return hl && hh;
}

static bool parse_attr_val_data(const uint8_t *b, size_t n, char *sbuf, size_t scap, bool *hs,
				float *flt, bool *hf, int64_t *si, bool *hi, bool *bl, bool *hb,
				float subf[2], size_t *nsubf)
{
	size_t p = 0;
	*hs = *hf = *hi = *hb = false;
	*nsubf = 0;
	while (p < n) {
		uint32_t f = 0, wt = 0;
		if (!pbr_tag(b, n, &p, &f, &wt)) return false;
		if (f == 1u && wt == 2u) {
			const uint8_t *sub = NULL; size_t subl = 0, sp = 0;
			if (!pbr_len(b, n, &p, &sub, &subl)) return false;
			while (sp < subl) {
				uint32_t sf = 0, sw = 0;
				if (!pbr_tag(sub, subl, &sp, &sf, &sw)) return false;
				if (sf == 1u && sw == 2u) {
					const uint8_t *ib = NULL; size_t il = 0, ip = 0;
					if (!pbr_len(sub, subl, &sp, &ib, &il)) return false;
					while (ip < il) {
						uint32_t kf = 0, kw = 0;
						if (!pbr_tag(ib, il, &ip, &kf, &kw)) return false;
						if (kf == 3u && kw == 5u) {
							uint32_t rf = 0; float fv = 0;
							if (!pbr_f32(ib, il, &ip, &rf)) return false;
							memcpy(&fv, &rf, 4);
							if (*nsubf < 2u) subf[(*nsubf)++] = fv;
						} else { if (!pbr_skip(ib, il, &ip, kw)) return false; }
					}
				} else { if (!pbr_skip(sub, subl, &sp, sw)) return false; }
			}
		} else if (f == 2u && wt == 2u) {
			const uint8_t *d = NULL; size_t dl = 0;
			if (!pbr_len(b, n, &p, &d, &dl)) return false;
			copy_clean_str(sbuf, scap, d, dl); *hs = true;
		} else if (f == 3u && wt == 5u) {
			uint32_t rf = 0;
			if (!pbr_f32(b, n, &p, &rf)) return false;
			memcpy(flt, &rf, 4); *hf = true;
		} else if (f == 4u && wt == 1u) {
			uint64_t r64 = 0;
			if (!pbr_f64(b, n, &p, &r64)) return false;
			memcpy(si, &r64, 8); *hi = true;
		} else if (f == 5u && wt == 0u) {
			uint64_t bv = 0;
			if (!pbr_varint(b, n, &p, &bv)) return false;
			*bl = (bv != 0u); *hb = true;
		} else { if (!pbr_skip(b, n, &p, wt)) return false; }
	}
	return true;
}

static bool parse_mag_attrs(const uint8_t *b, size_t n, struct m15m_target *tgt)
{
	size_t p = 0;
	while (p < n) {
		uint32_t f = 0, wt = 0;
		if (!pbr_tag(b, n, &p, &f, &wt)) return false;
		if (f == 1u && wt == 2u) {
			const uint8_t *ab = NULL, *vb = NULL;
			size_t al = 0, vl = 0, ap = 0;
			int32_t aid = -1;
			if (!pbr_len(b, n, &p, &ab, &al)) return false;
			while (ap < al) {
				uint32_t af = 0, aw = 0;
				if (!pbr_tag(ab, al, &ap, &af, &aw)) return false;
				if (af == 1u && aw == 0u) {
					uint64_t v = 0;
					if (!pbr_varint(ab, al, &ap, &v)) return false;
					aid = (int32_t)v;
				} else if (af == 2u && aw == 2u) {
					if (!pbr_len(ab, al, &ap, &vb, &vl)) return false;
				} else { if (!pbr_skip(ab, al, &ap, aw)) return false; }
			}
			if (vb) {
				size_t vp = 0;
				while (vp < vl) {
					uint32_t vf = 0, vw = 0;
					if (!pbr_tag(vb, vl, &vp, &vf, &vw)) return false;
					if (vf == 1u && vw == 2u) {
						const uint8_t *db = NULL; size_t dl = 0;
						char sbuf[64] = ""; float fv = 0, subf[2] = {0, 0};
						int64_t si = 0; bool bl = false;
						bool hs = false, hf = false, hi = false, hb = false;
						size_t nsubf = 0;
						if (!pbr_len(vb, vl, &vp, &db, &dl) ||
						    !parse_attr_val_data(db, dl, sbuf, sizeof(sbuf), &hs,
									 &fv, &hf, &si, &hi, &bl, &hb, subf, &nsubf))
							return false;
						if (aid == 0 && hs) snprintf(tgt->name, sizeof(tgt->name), "%s", sbuf);
						else if (aid == 1 && hs) snprintf(tgt->vendor, sizeof(tgt->vendor), "%s", sbuf);
						else if (aid == 2 && hs) snprintf(tgt->type, sizeof(tgt->type), "%s", sbuf);
						else if (aid == 5 && hs) snprintf(tgt->api, sizeof(tgt->api), "%s", sbuf);
						else if (aid == 3 && hb) { tgt->has_available = true; tgt->available = bl; }
						else if (aid == 6 && hf && isfinite(fv) && tgt->rates_count < M15M_MAX_RATES) {
							tgt->rates[tgt->rates_count++] = fv;
						} else if ((aid == 7 || aid == 23) && hf && isfinite(fv)) {
							tgt->has_resolution = true; tgt->resolution = fv;
						} else if (aid == 8 && hi) { tgt->has_fifo_size = true; tgt->fifo_size = si; }
						else if ((aid == 11 || aid == 24) && nsubf == 2u) {
							tgt->has_range = true; tgt->range[0] = subf[0]; tgt->range[1] = subf[1];
						} else if (aid == 13 && hb) { tgt->has_dri = true; tgt->dri = bl; }
						else if (aid == 16 && hi) { tgt->has_stream_type = true; tgt->stream_type = si; }
						else if (aid == 21 && hb) { tgt->has_physical_sensor = true; tgt->physical_sensor = bl; }
					} else { if (!pbr_skip(vb, vl, &vp, vw)) return false; }
				}
			}
		} else { if (!pbr_skip(b, n, &p, wt)) return false; }
	}
	return true;
}

/* ---------- QRTR lookup helpers ---------- */

static int send_del_lookup(struct m15m_transport *tr)
{
	uint8_t ctrl[M15M_QRTR_CTRL_PKT_SIZE];
	struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15M_QRTR_PORT_CTRL };
	m15m_build_qrtr_ctrl(ctrl, M15M_QRTR_CMD_DEL_LOOKUP, M15M_SNS_CLIENT_SVC_ID,
			     M15M_SNS_CLIENT_SVC_VER, 0u, 0u);
	return tr->send_pkt(tr->ctx, &dst, ctrl, sizeof(ctrl));
}

static enum m15m_rc discover_ep(struct m15m_transport *tr, int64_t dl_ns,
				struct m15m_endpoint *ep, bool *lk_act)
{
	uint8_t ctrl[M15M_QRTR_CTRL_PKT_SIZE], rx[256];
	struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, tr->local_node, M15M_QRTR_PORT_CTRL };
	*lk_act = false;
	m15m_build_qrtr_ctrl(ctrl, M15M_QRTR_CMD_NEW_LOOKUP, M15M_SNS_CLIENT_SVC_ID,
			     M15M_SNS_CLIENT_SVC_VER, 0u, 0u);
	if (tr->send_pkt(tr->ctx, &dst, ctrl, sizeof(ctrl)) < 0)
		return M15M_RC_TRANSPORT;
	*lk_act = true;
	for (;;) {
		struct m15m_qrtr_sockaddr src;
		int rem = calc_rem_ms(dl_ns, tr->now_ns(tr->ctx));
		if (rem <= 0) return M15M_RC_NO_SERVICE;
		ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0) { if (n == -EINTR) return M15M_RC_INTERRUPTED; return M15M_RC_TRANSPORT; }
		if (n == 0) return M15M_RC_NO_SERVICE;
		if (src.sq_port == M15M_QRTR_PORT_CTRL && (size_t)n >= M15M_QRTR_CTRL_PKT_SIZE &&
		    get32(rx) == M15M_QRTR_CMD_NEW_SERVER &&
		    get32(rx + 4) == M15M_SNS_CLIENT_SVC_ID && (get32(rx + 8) & 0xffu) == M15M_SNS_CLIENT_SVC_VER) {
			ep->service = get32(rx + 4); ep->raw_instance = get32(rx + 8);
			ep->node = get32(rx + 12); ep->port = get32(rx + 16);
			return M15M_RC_OK;
		}
	}
}

/* ---------- Dynamic discovery & QMC630x attribute gate ---------- */

enum m15m_rc m15m_discover_and_verify_mag(struct m15m_transport *tr_suid,
					  struct m15m_transport *tr_attr,
					  int timeout_ms, float req_rate_hz,
					  struct m15m_endpoint *out_ep,
					  struct m15m_target *out_target)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0;
	bool lk_act = false, hcid = false;
	uint64_t cid = 0;
	enum m15m_rc rc = M15M_RC_OK;
	int64_t dl;

	if (!tr_suid || !tr_attr || !out_ep || !out_target || !m15m_is_allowed_rate(req_rate_hz))
		return M15M_RC_USAGE;
	memset(out_ep, 0, sizeof(*out_ep));
	memset(out_target, 0, sizeof(*out_target));

	rx = malloc(M15M_RECV_BUF_SIZE);
	if (!rx) return M15M_RC_TRANSPORT;

	/* Phase 1: lookup datatype="mag" SUID (must be unique count==1) */
	dl = tr_suid->now_ns(tr_suid->ctx) + (int64_t)timeout_ms * INT64_C(1000000);
	rc = discover_ep(tr_suid, dl, out_ep, &lk_act);
	if (rc != M15M_RC_OK) goto suid_end;

	if (encode_suid_req_pb("mag", pb, sizeof(pb), &pb_len) < 0 ||
	    m15m_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		rc = M15M_RC_USAGE; goto suid_end;
	}
	{
		struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, out_ep->node, out_ep->port };
		if (tr_suid->send_pkt(tr_suid->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15M_RC_TRANSPORT; goto suid_end;
		}
	}

	for (;;) {
		struct m15m_qrtr_sockaddr src;
		int rem = calc_rem_ms(dl, tr_suid->now_ns(tr_suid->ctx));
		if (rem <= 0) { rc = M15M_RC_TIMEOUT; goto suid_end; }
		ssize_t n = tr_suid->recv_pkt(tr_suid->ctx, &src, rx, M15M_RECV_BUF_SIZE, rem);
		if (n < 0) { rc = (n == -EINTR) ? M15M_RC_INTERRUPTED : M15M_RC_TRANSPORT; goto suid_end; }
		if (n == 0) { rc = M15M_RC_TIMEOUT; goto suid_end; }
		if (src.sq_node != out_ep->node || src.sq_port != out_ep->port) continue;
		if ((size_t)n < M15M_QMI_HDR_SIZE || M15M_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
			rc = M15M_RC_PARSE_ERROR; goto suid_end;
		}
		uint8_t qt = rx[0]; uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
		if (qt == M15M_QMI_TYPE_RESPONSE && mid == M15M_SNS_CLIENT_RESP_V01 && txn == 1u) {
			struct qmi_resp qr;
			if (!parse_qmi_resp(rx + M15M_QMI_HDR_SIZE, ml, &qr)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
			if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) { rc = M15M_RC_REMOTE_REJECT; goto suid_end; }
			hcid = qr.hcid; cid = qr.cid;
		} else if (qt == M15M_QMI_TYPE_INDICATION &&
			   (mid == M15M_SNS_CLIENT_REPORT_IND_V01 || mid == M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			if (!parse_qmi_ind(mid, rx + M15M_QMI_HDR_SIZE, ml, &qi)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
			if (hcid && qi.cid != cid) continue;
			size_t p = 0;
			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
				if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pll = 0, ep = 0; uint32_t emid = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; } }
						else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; } }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; } }
					}
					if (emid == M15M_SNS_SUID_MSGID_EVENT && pl) {
						size_t sp = 0, cnt = 0;
						while (sp < pll) {
							uint32_t sf = 0, sw = 0;
							if (!pbr_tag(pl, pll, &sp, &sf, &sw)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; }
							if (sf == 2u && sw == 2u) {
								const uint8_t *sb = NULL; size_t sl = 0; struct m15m_suid tmp;
								if (!pbr_len(pl, pll, &sp, &sb, &sl) || !decode_suid(sb, sl, &tmp)) {
									rc = M15M_RC_PARSE_ERROR; goto suid_end;
								}
								if (cnt == 0) out_target->suid = tmp;
								cnt++;
							} else { if (!pbr_skip(pl, pll, &sp, sw)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; } }
						}
						if (cnt == 0) { rc = M15M_RC_EMPTY_LIST; goto suid_end; }
						if (cnt != 1) {
							snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason),
								 "expected unique mag SUID, got %zu", cnt);
							rc = M15M_RC_TARGET_MISMATCH; goto suid_end;
						}
						rc = M15M_RC_OK; goto suid_done;
					}
				} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15M_RC_PARSE_ERROR; goto suid_end; } }
			}
		}
	}

suid_done:
	if (lk_act) { (void)send_del_lookup(tr_suid); lk_act = false; }

	/* Phase 2: single-shot read-only ATTR_REQ (1) & strict QMC630x gate */
	{
		struct m15m_endpoint aep;
		dl = tr_attr->now_ns(tr_attr->ctx) + (int64_t)timeout_ms * INT64_C(1000000);
		rc = discover_ep(tr_attr, dl, &aep, &lk_act);
		if (rc != M15M_RC_OK) goto attr_end;
		*out_ep = aep;

		if (encode_attr_req_pb(&out_target->suid, pb, sizeof(pb), &pb_len) < 0 ||
		    m15m_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
			rc = M15M_RC_USAGE; goto attr_end;
		}
		{
			struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, aep.node, aep.port };
			if (tr_attr->send_pkt(tr_attr->ctx, &dst, qmi, qmi_len) < 0) {
				rc = M15M_RC_TRANSPORT; goto attr_end;
			}
		}

		hcid = false; cid = 0;
		for (;;) {
			struct m15m_qrtr_sockaddr src;
			int rem = calc_rem_ms(dl, tr_attr->now_ns(tr_attr->ctx));
			if (rem <= 0) { rc = M15M_RC_TIMEOUT; goto attr_end; }
			ssize_t n = tr_attr->recv_pkt(tr_attr->ctx, &src, rx, M15M_RECV_BUF_SIZE, rem);
			if (n < 0) { rc = (n == -EINTR) ? M15M_RC_INTERRUPTED : M15M_RC_TRANSPORT; goto attr_end; }
			if (n == 0) { rc = M15M_RC_TIMEOUT; goto attr_end; }
			if (src.sq_node != aep.node || src.sq_port != aep.port) continue;
			if ((size_t)n < M15M_QMI_HDR_SIZE || M15M_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
				rc = M15M_RC_PARSE_ERROR; goto attr_end;
			}
			uint8_t qt = rx[0]; uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
			if (qt == M15M_QMI_TYPE_RESPONSE && mid == M15M_SNS_CLIENT_RESP_V01 && txn == 1u) {
				struct qmi_resp qr;
				if (!parse_qmi_resp(rx + M15M_QMI_HDR_SIZE, ml, &qr)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
				if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) { rc = M15M_RC_REMOTE_REJECT; goto attr_end; }
				hcid = qr.hcid; cid = qr.cid;
			} else if (qt == M15M_QMI_TYPE_INDICATION &&
				   (mid == M15M_SNS_CLIENT_REPORT_IND_V01 || mid == M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
				struct qmi_ind qi;
				if (!parse_qmi_ind(mid, rx + M15M_QMI_HDR_SIZE, ml, &qi)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
				if (hcid && qi.cid != cid) continue;
				size_t p = 0;
				while (p < qi.pl_len) {
					uint32_t f = 0, wt = 0;
					if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
					if (f == 2u && wt == 2u) {
						const uint8_t *eb = NULL, *pl = NULL; size_t el = 0, pll = 0, ep = 0; uint32_t emid = 0;
						if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
						while (ep < el) {
							uint32_t ef = 0, ew = 0;
							if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
							if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; } }
							else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; } }
							else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; } }
						}
						if (emid == M15M_SNS_STD_MSGID_ERROR_EVENT) { rc = M15M_RC_REMOTE_REJECT; goto attr_end; }
						if (emid == M15M_SNS_STD_MSGID_ATTR_EVENT && pl) {
							if (!parse_mag_attrs(pl, pll, out_target)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; }
							rc = M15M_RC_OK; goto attr_check;
						}
					} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15M_RC_PARSE_ERROR; goto attr_end; } }
				}
			}
		}
	}

attr_check:
	if (rc == M15M_RC_OK) {
		bool rate_ok = false;
		for (size_t i = 0; i < out_target->rates_count; i++) {
			if (fabsf(out_target->rates[i] - req_rate_hz) < 0.01f) {
				rate_ok = true;
				break;
			}
		}
		if (strcmp(out_target->name, "qmc630x") != 0 ||
		    strcmp(out_target->vendor, "QST") != 0 ||
		    strcmp(out_target->type, "mag") != 0 ||
		    !out_target->has_available || !out_target->available ||
		    !out_target->has_physical_sensor || !out_target->physical_sensor ||
		    !out_target->has_stream_type || out_target->stream_type != 0 ||
		    strcmp(out_target->api, "sns_mag.proto") != 0 ||
		    !rate_ok) {
			snprintf(out_target->mismatch_reason, sizeof(out_target->mismatch_reason),
				 "gate failed name='%.18s' vendor='%.12s' type='%.12s' avail=%d phys=%d st=%" PRId64 " api='%.18s' rate_ok=%d(req=%.1f)",
				 out_target->name, out_target->vendor, out_target->type,
				 out_target->available ? 1 : 0,
				 (out_target->has_physical_sensor && out_target->physical_sensor) ? 1 : 0,
				 out_target->stream_type, out_target->api,
				 rate_ok ? 1 : 0, (double)req_rate_hz);
			rc = M15M_RC_TARGET_MISMATCH;
		}
	}

attr_end:
	if (lk_act) (void)send_del_lookup(tr_attr);
	free(rx);
	return rc;

suid_end:
	if (lk_act) (void)send_del_lookup(tr_suid);
	free(rx);
	return rc;
}

/* ---------- Marker file tailing ---------- */

static void poll_marker_file(const char *path, long *offset, int64_t start_ns, int64_t now_ns,
			     struct m15m_marker *markers, size_t *n_markers)
{
	FILE *fp;
	char line[128];

	if (!path || !*path || !markers || !n_markers) return;
	fp = fopen(path, "r");
	if (!fp) return;
	if (fseek(fp, *offset, SEEK_SET) != 0) { fclose(fp); return; }
	while (fgets(line, sizeof(line), fp)) {
		char *s = line;
		size_t len;
		while (*s && isspace((unsigned char)*s)) s++;
		len = strlen(s);
		while (len > 0 && isspace((unsigned char)s[len - 1u])) s[--len] = '\0';
		if (len > 0 && *n_markers < M15M_MAX_MARKERS) {
			struct m15m_marker *mk = &markers[*n_markers];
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

/* ---------- Explicit DISABLE_REQ (10) + drain ---------- */

static void disable_and_drain(struct m15m_transport *tr, const struct m15m_endpoint *ep,
			      const struct m15m_suid *suid, uint64_t cid, bool hcid,
			      int disable_timeout_ms, int drain_ms,
			      uint8_t *rx, struct m15m_release_info *rel)
{
	uint8_t pb[256], qmi[320];
	size_t pb_len = 0, qmi_len = 0;
	struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, ep->node, ep->port };
	int64_t ack_dl, drain_dl;

	if (m15m_encode_disable_req_pb(suid, pb, sizeof(pb), &pb_len) < 0 ||
	    m15m_build_qmi_req(2u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0)
		return;
	if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0)
		return;
	rel->disable_attempted = true;

	ack_dl = tr->now_ns(tr->ctx) + (int64_t)disable_timeout_ms * INT64_C(1000000);
	while (!rel->disable_got_resp) {
		struct m15m_qrtr_sockaddr src;
		int rem = calc_rem_ms(ack_dl, tr->now_ns(tr->ctx));
		if (rem <= 0) break;
		ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15M_RECV_BUF_SIZE, rem);
		if (n <= 0) break;
		if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15M_QMI_HDR_SIZE) continue;
		if (M15M_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) continue;
		if (rx[0] == M15M_QMI_TYPE_RESPONSE && get16(rx + 3) == M15M_SNS_CLIENT_RESP_V01 && get16(rx + 1) == 2u) {
			struct qmi_resp qr;
			if (parse_qmi_resp(rx + M15M_QMI_HDR_SIZE, get16(rx + 5), &qr)) {
				rel->disable_got_resp = true;
				rel->disable_qmi_res = qr.qres;
				rel->disable_sns_res = qr.sns;
			}
		}
	}

	if (drain_ms > 0) {
		drain_dl = tr->now_ns(tr->ctx) + (int64_t)drain_ms * INT64_C(1000000);
		for (;;) {
			struct m15m_qrtr_sockaddr src;
			int rem = calc_rem_ms(drain_dl, tr->now_ns(tr->ctx));
			if (rem <= 0) break;
			ssize_t n = tr->recv_pkt(tr->ctx, &src, rx, M15M_RECV_BUF_SIZE, rem);
			if (n <= 0) break;
			if (src.sq_node != ep->node || src.sq_port != ep->port || (size_t)n < M15M_QMI_HDR_SIZE) continue;
			if (M15M_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) continue;
			uint16_t mid = get16(rx + 3);
			if (rx[0] == M15M_QMI_TYPE_INDICATION &&
			    (mid == M15M_SNS_CLIENT_REPORT_IND_V01 || mid == M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
				struct qmi_ind qi;
				if (parse_qmi_ind(mid, rx + M15M_QMI_HDR_SIZE, get16(rx + 5), &qi) &&
				    (!hcid || qi.cid == cid)) {
					rel->post_disable_trailing++;
				}
			}
		}
	}
}

/* ---------- Statistical helpers (median / MAD / std) ---------- */

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a;
	double y = *(const double *)b;
	return (x > y) - (x < y);
}

static double calc_median_sorted(const double *a, size_t n)
{
	if (n == 0) return 0.0;
	if ((n & 1u) != 0u) return a[n / 2u];
	return 0.5 * (a[n / 2u - 1u] + a[n / 2u]);
}

static void calc_1d_stats(const double *vals, size_t n, struct m15m_axis_stats *out)
{
	double *tmp = NULL, *dev = NULL;
	double sum = 0.0, var = 0.0;

	memset(out, 0, sizeof(*out));
	if (n == 0) return;

	tmp = malloc(n * sizeof(double));
	dev = malloc(n * sizeof(double));
	if (!tmp || !dev) { free(tmp); free(dev); return; }

	out->min_v = out->max_v = vals[0];
	for (size_t i = 0; i < n; i++) {
		double v = vals[i];
		tmp[i] = v;
		sum += v;
		if (v < out->min_v) out->min_v = v;
		if (v > out->max_v) out->max_v = v;
	}
	out->mean = sum / (double)n;
	out->span = out->max_v - out->min_v;

	if (n > 1u) {
		for (size_t i = 0; i < n; i++) {
			double d = vals[i] - out->mean;
			var += d * d;
		}
		out->std = sqrt(var / (double)(n - 1u));
	}

	qsort(tmp, n, sizeof(double), cmp_double);
	out->median = calc_median_sorted(tmp, n);

	for (size_t i = 0; i < n; i++)
		dev[i] = fabs(vals[i] - out->median);
	qsort(dev, n, sizeof(double), cmp_double);
	out->mad_sigma = 1.4826 * calc_median_sorted(dev, n);

	free(tmp);
	free(dev);
}

static void compute_mag_stats(const struct m15m_sample *samples, size_t n_samples,
			      const struct m15m_marker *markers, size_t n_markers,
			      int64_t start_ns, int64_t end_ns,
			      struct m15m_summary *s)
{
	size_t i;
	uint8_t min_st = (s->min_status >= 1u && s->min_status <= 3u) ? s->min_status : 1u;
	double exp_period_ms = (s->req_rate_hz > 0.0f) ? (1000.0 / (double)s->req_rate_hz) : 50.0;

	s->valid_events = n_samples;
	s->data_received = (n_samples > 0);
	s->marker_count = n_markers;
	s->reliable_events = 0;
	s->high_accuracy_events = 0;
	s->ts_backward_count = 0;
	s->ts_duplicate_count = 0;
	s->host_ts_backward_count = 0;
	s->min_data_count = 0;
	s->max_data_count = 0;
	memset(s->status_counts, 0, sizeof(s->status_counts));
	s->session_elapsed_ms = (end_ns >= start_ns) ? (double)(end_ns - start_ns) / 1e6 : 0.0;
	s->effective_rate_hz = 0.0;
	s->gap_min_ms = s->gap_med_ms = s->gap_max_ms = 0.0;
	s->long_gap_count = 0;
	s->observed_tick_hz = 0.0;
	s->tick_err_pct = 0.0;
	memset(s->axis, 0, sizeof(s->axis));
	memset(&s->norm, 0, sizeof(s->norm));

	for (i = 1; i < n_markers; i++) {
		if (markers[i].host_mono_ns < markers[i - 1u].host_mono_ns)
			s->host_ts_backward_count++;
	}

	if (n_samples == 0) {
		s->reliable_received = false;
		return;
	}

	s->first_event_ms = (samples[0].host_mono_ns >= start_ns)
				    ? (double)(samples[0].host_mono_ns - start_ns) / 1e6
				    : 0.0;

	double *gaps = (n_samples > 1u) ? malloc((n_samples - 1u) * sizeof(double)) : NULL;
	size_t ngaps = 0;

	for (i = 0; i < n_samples; i++) {
		if (i == 0 || samples[i].data_count < s->min_data_count)
			s->min_data_count = samples[i].data_count;
		if (i == 0 || samples[i].data_count > s->max_data_count)
			s->max_data_count = samples[i].data_count;
		if (samples[i].status < 4u)
			s->status_counts[samples[i].status]++;
		if (samples[i].status >= min_st)
			s->reliable_events++;
		if (samples[i].status == 3u)
			s->high_accuracy_events++;

		if (i > 0) {
			if (samples[i].dsp_ts_ticks < samples[i - 1u].dsp_ts_ticks)
				s->ts_backward_count++;
			else if (samples[i].dsp_ts_ticks == samples[i - 1u].dsp_ts_ticks)
				s->ts_duplicate_count++;
			else if (gaps && s->tick_hz > 0) {
				double dt_ms = (double)(samples[i].dsp_ts_ticks - samples[i - 1u].dsp_ts_ticks) *
					       1000.0 / (double)s->tick_hz;
				gaps[ngaps++] = dt_ms;
				if (dt_ms > exp_period_ms * 2.5)
					s->long_gap_count++;
			}
			if (samples[i].host_mono_ns < samples[i - 1u].host_mono_ns)
				s->host_ts_backward_count++;
		}
	}

	if (ngaps > 0 && gaps) {
		qsort(gaps, ngaps, sizeof(double), cmp_double);
		s->gap_min_ms = gaps[0];
		s->gap_med_ms = calc_median_sorted(gaps, ngaps);
		s->gap_max_ms = gaps[ngaps - 1u];
	}
	free(gaps);

	if (n_samples > 1u && samples[n_samples - 1u].dsp_ts_ticks > samples[0].dsp_ts_ticks && s->tick_hz > 0) {
		double dsp_span_s = (double)(samples[n_samples - 1u].dsp_ts_ticks - samples[0].dsp_ts_ticks) /
				    (double)s->tick_hz;
		if (dsp_span_s > 0.0)
			s->effective_rate_hz = (double)(n_samples - 1u) / dsp_span_s;

		int64_t host_span_ns = samples[n_samples - 1u].host_mono_ns - samples[0].host_mono_ns;
		if (host_span_ns > INT64_C(100000000)) {
			double host_span_s = (double)host_span_ns / 1e9;
			s->observed_tick_hz = (double)(samples[n_samples - 1u].dsp_ts_ticks - samples[0].dsp_ts_ticks) /
					      host_span_s;
			s->tick_err_pct = (s->observed_tick_hz - (double)s->tick_hz) * 100.0 / (double)s->tick_hz;
		}
	}

	s->reliable_received = (s->reliable_events > 0);
	s->stats_reliable_only = s->reliable_received;

	size_t n_use = s->stats_reliable_only ? s->reliable_events : n_samples;
	double *ax = malloc(n_use * sizeof(double));
	double *ay = malloc(n_use * sizeof(double));
	double *az = malloc(n_use * sizeof(double));
	double *nm = malloc(n_use * sizeof(double));
	if (ax && ay && az && nm) {
		size_t k = 0;
		for (i = 0; i < n_samples && k < n_use; i++) {
			if (s->stats_reliable_only && samples[i].status < min_st)
				continue;
			double x = (double)samples[i].data[0];
			double y = (double)samples[i].data[1];
			double z = (double)samples[i].data[2];
			ax[k] = x; ay[k] = y; az[k] = z;
			nm[k] = sqrt(x * x + y * y + z * z);
			k++;
		}
		calc_1d_stats(ax, k, &s->axis[0]);
		calc_1d_stats(ay, k, &s->axis[1]);
		calc_1d_stats(az, k, &s->axis[2]);
		calc_1d_stats(nm, k, &s->norm);
	}
	free(ax); free(ay); free(az); free(nm);
}

/* ---------- Bounded streaming live capture ---------- */

enum m15m_rc m15m_capture_mag_stream(struct m15m_transport *tr,
				     const struct m15m_target *target,
				     const struct m15m_live_opts *opts,
				     struct m15m_sample *samples, size_t *out_samples,
				     struct m15m_marker *markers, size_t *out_markers,
				     struct m15m_summary *summary)
{
	uint8_t pb[256], qmi[320];
	uint8_t *rx = NULL;
	size_t pb_len = 0, qmi_len = 0, scnt = 0, mcnt = 0;
	bool lk_act = false, cfg_sent = false, hcid = false;
	int64_t start_ns = 0, end_dl = 0, first_dl = 0, last_ev_ns = 0, end_ns = 0;
	long marker_off = 0;
	enum m15m_rc rc = M15M_RC_OK;

	if (!tr || !target || !opts || !samples || !out_samples || !markers || !out_markers || !summary)
		return M15M_RC_USAGE;
	if (opts->max_events < M15M_MIN_EVENTS || opts->max_events > M15M_MAX_EVENTS ||
	    !m15m_is_allowed_rate(opts->rate_hz))
		return M15M_RC_USAGE;

	*out_samples = 0;
	*out_markers = 0;
	memset(summary, 0, sizeof(*summary));
	summary->csv_version = 1;
	snprintf(summary->source_label, sizeof(summary->source_label), "LIVE");
	snprintf(summary->unit_basis, sizeof(summary->unit_basis), "HAL_DIRECT_UT_NO_REF_MAG");
	snprintf(summary->cal_verdict, sizeof(summary->cal_verdict), "UNKNOWN_NO_MAG_CAL_NO_PERSIST");
	summary->req_rate_hz = opts->rate_hz;
	summary->resolution_hint = (target->has_resolution && target->resolution > 0.0f) ? target->resolution : 0.1f;
	summary->min_status = (opts->min_status >= 1u && opts->min_status <= 3u) ? opts->min_status : 1u;
	summary->ack_state = M15M_META_LIVE_OBSERVED_NO;
	summary->unit_state = M15M_META_LIVE_OBSERVED_YES;
	summary->target = *target;
	summary->tick_hz = tr->tick_hz > 0 ? tr->tick_hz : UINT64_C(19200000);
	summary->tick_hz_source = tr->tick_hz_source ? tr->tick_hz_source : "UNKNOWN";

	if (m15m_encode_mag_config_req_pb(&target->suid, opts->rate_hz, pb, sizeof(pb), &pb_len) < 0 ||
	    m15m_build_qmi_req(1u, pb, pb_len, qmi, sizeof(qmi), &qmi_len) < 0) {
		(void)m15m_close_transport(tr);
		return (summary->rc = M15M_RC_USAGE);
	}

	if (opts->marker_file && opts->marker_file[0]) {
		FILE *mf = fopen(opts->marker_file, "w");
		if (!mf) {
			(void)m15m_close_transport(tr);
			return (summary->rc = M15M_RC_TRANSPORT);
		}
		fclose(mf);
	}

	rx = malloc(M15M_RECV_BUF_SIZE);
	if (!rx) {
		(void)m15m_close_transport(tr);
		return (summary->rc = M15M_RC_TRANSPORT);
	}

	start_ns = tr->now_ns(tr->ctx);
	rc = discover_ep(tr, start_ns + (int64_t)opts->lookup_timeout_ms * INT64_C(1000000),
			 &summary->endpoint, &lk_act);
	if (rc != M15M_RC_OK) goto cleanup;
	summary->has_endpoint = true;

	{
		struct m15m_qrtr_sockaddr dst = { AF_QIPCRTR, summary->endpoint.node, summary->endpoint.port };
		start_ns = tr->now_ns(tr->ctx);
		if (tr->send_pkt(tr->ctx, &dst, qmi, qmi_len) < 0) {
			rc = M15M_RC_TRANSPORT;
			goto cleanup;
		}
		cfg_sent = true;
		summary->release.subscribed = true;
	}

	end_dl = start_ns + (int64_t)opts->duration_ms * INT64_C(1000000);
	first_dl = start_ns + (int64_t)opts->first_timeout_ms * INT64_C(1000000);
	last_ev_ns = start_ns;

	for (;;) {
		struct m15m_qrtr_sockaddr src;
		int64_t now_ns = tr->now_ns(tr->ctx);
		int64_t cur_dl = end_dl;
		int rem;
		ssize_t n;

		poll_marker_file(opts->marker_file, &marker_off, start_ns, now_ns, markers, &mcnt);

		if (opts->stop_flag && *opts->stop_flag != 0) {
			summary->release.stop_signal = (int)(*opts->stop_flag);
			rc = M15M_RC_INTERRUPTED;
			break;
		}
		if (scnt >= opts->max_events) {
			summary->hit_event_limit = true;
			rc = M15M_RC_OK;
			break;
		}
		if (now_ns >= end_dl) {
			rc = (scnt > 0) ? M15M_RC_OK : M15M_RC_TIMEOUT;
			break;
		}
		if (scnt == 0) {
			if (first_dl < cur_dl) cur_dl = first_dl;
		} else {
			int64_t idle_dl = last_ev_ns + (int64_t)opts->idle_timeout_ms * INT64_C(1000000);
			if (now_ns >= idle_dl) {
				summary->hit_idle_timeout = true;
				rc = M15M_RC_TIMEOUT;
				break;
			}
			if (idle_dl < cur_dl) cur_dl = idle_dl;
		}

		rem = calc_rem_ms(cur_dl, now_ns);
		if (rem <= 0) {
			if (scnt == 0) rc = M15M_RC_TIMEOUT;
			else if (now_ns >= end_dl) rc = M15M_RC_OK;
			else { summary->hit_idle_timeout = true; rc = M15M_RC_TIMEOUT; }
			break;
		}
		if (opts->marker_file && opts->marker_file[0] && rem > 50)
			rem = 50;

		n = tr->recv_pkt(tr->ctx, &src, rx, M15M_RECV_BUF_SIZE, rem);
		if (n < 0) {
			if (n == -EINTR) {
				if (opts->stop_flag && *opts->stop_flag != 0) {
					summary->release.stop_signal = (int)(*opts->stop_flag);
					rc = M15M_RC_INTERRUPTED;
					break;
				}
				continue;
			}
			rc = M15M_RC_TRANSPORT;
			break;
		}
		if (n == 0) {
			now_ns = tr->now_ns(tr->ctx);
			poll_marker_file(opts->marker_file, &marker_off, start_ns, now_ns, markers, &mcnt);
			if (opts->stop_flag && *opts->stop_flag != 0) {
				summary->release.stop_signal = (int)(*opts->stop_flag);
				rc = M15M_RC_INTERRUPTED;
				break;
			}
			if (scnt == 0 && now_ns >= first_dl) { rc = M15M_RC_TIMEOUT; break; }
			if (now_ns >= end_dl) { rc = (scnt > 0) ? M15M_RC_OK : M15M_RC_TIMEOUT; break; }
			if (scnt > 0 && now_ns >= last_ev_ns + (int64_t)opts->idle_timeout_ms * INT64_C(1000000)) {
				summary->hit_idle_timeout = true;
				rc = M15M_RC_TIMEOUT;
				break;
			}
			continue;
		}

		int64_t recv_ns = tr->now_ns(tr->ctx);
		poll_marker_file(opts->marker_file, &marker_off, start_ns, recv_ns, markers, &mcnt);

		if (src.sq_port == M15M_QRTR_PORT_CTRL) {
			if ((size_t)n >= M15M_QRTR_CTRL_PKT_SIZE &&
			    get32(rx) == M15M_QRTR_CMD_DEL_SERVER &&
			    get32(rx + 12) == summary->endpoint.node && get32(rx + 16) == summary->endpoint.port) {
				summary->del_server_seen = true;
				rc = M15M_RC_NO_SERVICE;
				break;
			}
			summary->ignored_packets++;
			continue;
		}
		if (src.sq_node != summary->endpoint.node || src.sq_port != summary->endpoint.port) {
			summary->ignored_packets++;
			continue;
		}
		if ((size_t)n < M15M_QMI_HDR_SIZE || M15M_QMI_HDR_SIZE + get16(rx + 5) != (size_t)n) {
			rc = M15M_RC_PARSE_ERROR;
			break;
		}

		uint8_t qt = rx[0];
		uint16_t txn = get16(rx + 1), mid = get16(rx + 3), ml = get16(rx + 5);
		if (qt == M15M_QMI_TYPE_RESPONSE) {
			struct qmi_resp qr;
			if (mid != M15M_SNS_CLIENT_RESP_V01 || txn != 1u) { summary->ignored_packets++; continue; }
			if (!parse_qmi_resp(rx + M15M_QMI_HDR_SIZE, ml, &qr)) { rc = M15M_RC_PARSE_ERROR; break; }
			summary->cfg_qmi_res = qr.qres;
			summary->cfg_sns_res = qr.sns;
			hcid = qr.hcid;
			summary->client_id = qr.cid;
			if (qr.qres != 0 || (qr.hsns && qr.sns != 0)) { rc = M15M_RC_REMOTE_REJECT; break; }
			summary->ack_ok = true;
			summary->ack_state = M15M_META_LIVE_OBSERVED_YES;
			continue;
		}

		if (qt == M15M_QMI_TYPE_INDICATION &&
		    (mid == M15M_SNS_CLIENT_REPORT_IND_V01 || mid == M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_ind qi;
			struct m15m_suid ss = { 0, 0 };
			bool hsrc = false;
			size_t p = 0, sev_in_batch = 0;

			if (!parse_qmi_ind(mid, rx + M15M_QMI_HDR_SIZE, ml, &qi)) { rc = M15M_RC_PARSE_ERROR; break; }
			if (hcid && qi.cid != summary->client_id) { summary->ignored_packets++; continue; }

			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
				if (f == 1u && wt == 2u) {
					const uint8_t *sb = NULL; size_t sbl = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &sb, &sbl) || !decode_suid(sb, sbl, &ss)) {
						rc = M15M_RC_PARSE_ERROR; goto cleanup;
					}
					hsrc = true;
				} else if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL; size_t el = 0, ep = 0; uint32_t emid = 0;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (emid == M15M_SNS_STD_SENSOR_MSGID_EVENT) sev_in_batch++;
				} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
			}
			if (!hsrc) { rc = M15M_RC_PARSE_ERROR; break; }
			if (ss.low != target->suid.low || ss.high != target->suid.high) { summary->ignored_packets++; continue; }

			uint32_t bseq = 0, bidx = 0;
			if (sev_in_batch > 0) { summary->qmi_batches++; bseq = (uint32_t)summary->qmi_batches; }

			p = 0;
			while (p < qi.pl_len) {
				uint32_t f = 0, wt = 0;
				if (!pbr_tag(qi.pl, qi.pl_len, &p, &f, &wt)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
				if (f == 2u && wt == 2u) {
					const uint8_t *eb = NULL, *pl = NULL;
					size_t el = 0, pll = 0, ep = 0;
					uint32_t emid = 0; uint64_t ets = 0;
					bool hmid = false, hts = false, hpl = false;
					if (!pbr_len(qi.pl, qi.pl_len, &p, &eb, &el)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
					while (ep < el) {
						uint32_t ef = 0, ew = 0;
						if (!pbr_tag(eb, el, &ep, &ef, &ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
						if (ef == 1u && ew == 5u) { if (!pbr_f32(eb, el, &ep, &emid)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } hmid = true; }
						else if (ef == 2u && ew == 1u) { if (!pbr_f64(eb, el, &ep, &ets)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } hts = true; }
						else if (ef == 3u && ew == 2u) { if (!pbr_len(eb, el, &ep, &pl, &pll)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } hpl = true; }
						else { if (!pbr_skip(eb, el, &ep, ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
					}
					if (!hmid || !hts || !hpl) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }

					if (emid == M15M_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT) {
						size_t pp = 0;
						summary->phys_cfg_seen = true;
						while (pp < pll) {
							uint32_t pf = 0, pw = 0;
							if (!pbr_tag(pl, pll, &pp, &pf, &pw)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
							if (pf == 1u && pw == 5u) {
								uint32_t rf = 0; if (!pbr_f32(pl, pll, &pp, &rf)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&summary->phys_sample_rate, &rf, 4);
							} else if (pf == 5u && pw == 2u) {
								const uint8_t *ms = NULL; size_t msl = 0;
								if (!pbr_len(pl, pll, &pp, &ms, &msl)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
								copy_clean_str(summary->phys_op_mode, sizeof(summary->phys_op_mode), ms, msl);
							} else { if (!pbr_skip(pl, pll, &pp, pw)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
						}
					} else if (emid == M15M_SNS_STD_MSGID_ERROR_EVENT) {
						size_t ep2 = 0; uint64_t ec = 0;
						while (ep2 < pll) {
							uint32_t ef = 0, ew = 0;
							if (!pbr_tag(pl, pll, &ep2, &ef, &ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
							if (ef == 1u && ew == 0u) { if (!pbr_varint(pl, pll, &ep2, &ec)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
							else { if (!pbr_skip(pl, pll, &ep2, ew)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
						}
						summary->got_error_event = true;
						summary->error_code = ec;
						rc = M15M_RC_REMOTE_REJECT;
						goto cleanup;
					} else if (emid == M15M_SNS_STD_SENSOR_MSGID_EVENT) {
						size_t sp = 0, dcnt = 0;
						float d[M15M_MAX_DATA_FLOATS] = { 0 };
						uint8_t st = 0;
						while (sp < pll) {
							uint32_t sf = 0, sw = 0;
							if (!pbr_tag(pl, pll, &sp, &sf, &sw)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
							if (sf == 1u && sw == 5u) {
								uint32_t rf = 0; float fv = 0;
								if (!pbr_f32(pl, pll, &sp, &rf)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
								memcpy(&fv, &rf, 4);
								if (dcnt < M15M_MAX_DATA_FLOATS) d[dcnt] = fv;
								dcnt++;
							} else if (sf == 1u && sw == 2u) {
								const uint8_t *sl = NULL; size_t sll = 0, off = 0;
								if (!pbr_len(pl, pll, &sp, &sl, &sll) || (sll % 4u) != 0u) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
								while (off < sll) {
									uint32_t rf = get32(sl + off); float fv = 0;
									memcpy(&fv, &rf, 4);
									if (dcnt < M15M_MAX_DATA_FLOATS) d[dcnt] = fv;
									dcnt++; off += 4u;
								}
							} else if (sf == 2u && sw == 0u) {
								uint64_t sv = 0;
								if (!pbr_varint(pl, pll, &sp, &sv) || sv > 3u) { rc = M15M_RC_PARSE_ERROR; goto cleanup; }
								st = (uint8_t)sv;
							} else { if (!pbr_skip(pl, pll, &sp, sw)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
						}
						if (dcnt < M15M_MIN_DATA_FLOATS || dcnt > M15M_MAX_DATA_FLOATS) {
							summary->bad_len_events++;
							bidx++;
							continue;
						}
						bool all_finite = true;
						for (size_t k = 0; k < dcnt; k++) {
							if (!isfinite(d[k])) { all_finite = false; break; }
						}
						if (!all_finite) {
							summary->nonfinite_events++;
							bidx++;
							continue;
						}
						last_ev_ns = recv_ns;
						if (scnt < opts->max_events) {
							struct m15m_sample *s = &samples[scnt];
							memset(s, 0, sizeof(*s));
							s->seq = (uint32_t)(scnt + 1u);
							s->batch_seq = bseq;
							s->batch_idx = bidx;
							s->batch_len = (uint32_t)sev_in_batch;
							s->dsp_ts_ticks = ets;
							s->host_mono_ns = recv_ns;
							s->status = st;
							s->data_count = (uint8_t)dcnt;
							s->present_mask = (uint8_t)((1u << dcnt) - 1u);
							memcpy(s->data, d, dcnt * sizeof(float));
							scnt++;
							if (opts->verbose || scnt <= 3u) {
								printf("MAG_EVENT seq=%u host_rel_ms=%.1f status=%u(%s) n=%u data=[",
								       s->seq, (double)(recv_ns - start_ns) / 1e6,
								       (unsigned)st, m15m_status_name(st), (unsigned)dcnt);
								for (size_t k = 0; k < dcnt; k++)
									printf("%s%.9g", k ? "," : "", (double)s->data[k]);
								printf("]\n");
								fflush(stdout);
							}
						} else {
							summary->hit_event_limit = true;
						}
						bidx++;
					} else {
						summary->ignored_events++;
					}
				} else { if (!pbr_skip(qi.pl, qi.pl_len, &p, wt)) { rc = M15M_RC_PARSE_ERROR; goto cleanup; } }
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
		summary->release.del_lookup_sent = (send_del_lookup(tr) == 0);
	}
	summary->release.socket_closed = (m15m_close_transport(tr) == 0);
	free(rx);

	/* Strict release verification: release failure MUST NOT report rc=0 */
	if (cfg_sent) {
		if (summary->del_server_seen) {
			summary->release.release_ok = summary->release.del_lookup_sent &&
						      summary->release.socket_closed;
		} else {
			summary->release.release_ok = summary->release.disable_attempted &&
						      summary->release.disable_got_resp &&
						      summary->release.disable_qmi_res == 0 &&
						      summary->release.disable_sns_res == 0 &&
						      summary->release.del_lookup_sent &&
						      summary->release.socket_closed;
		}
		if (!summary->release.release_ok && rc == M15M_RC_OK)
			rc = M15M_RC_RELEASE_FAIL;
	} else {
		summary->release.release_ok = (!lk_act || summary->release.del_lookup_sent) &&
					      summary->release.socket_closed;
	}

	*out_samples = scnt;
	*out_markers = mcnt;
	compute_mag_stats(samples, scnt, markers, mcnt, start_ns, end_ns, summary);
	summary->rc = rc;
	return rc;
}

/* ---------- Strict CSV v1 writer & reader ---------- */

int m15m_write_csv(const char *path, const struct m15m_summary *s,
		   const struct m15m_sample *samples, size_t n_samples,
		   const struct m15m_marker *markers, size_t n_markers)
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

	fprintf(fp, "# m15-ssc-mag csv v1\n");
	fprintf(fp, "# source=%s\n", s->source_label[0] ? s->source_label : "LIVE");
	fprintf(fp, "# suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s stream_type=STREAMING rate_hz=%.9g resolution=%.9g\n",
		s->target.suid.high, s->target.suid.low,
		s->target.name[0] ? s->target.name : "unknown",
		s->target.vendor[0] ? s->target.vendor : "unknown",
		(double)(s->req_rate_hz > 0.0f ? s->req_rate_hz : 20.0f),
		(double)(s->resolution_hint > 0.0f ? s->resolution_hint : 0.1f));
	fprintf(fp, "# unit_basis=%s tick_hz=%" PRIu64 " tick_hz_source=%s ack_ok=%d\n",
		s->unit_basis[0] ? s->unit_basis : "HAL_DIRECT_UT_NO_REF_MAG",
		s->tick_hz > 0 ? s->tick_hz : UINT64_C(19200000),
		s->tick_hz_source ? s->tick_hz_source : "UNKNOWN",
		s->ack_ok ? 1 : 0);
	fprintf(fp, "row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label\n");

	while (si < n_samples || mi < n_markers) {
		bool take_marker = false;
		if (mi < n_markers && si < n_samples)
			take_marker = (markers[mi].host_mono_ns <= samples[si].host_mono_ns);
		else if (mi < n_markers)
			take_marker = true;

		if (take_marker) {
			const struct m15m_marker *mk = &markers[mi++];
			double hrel = (double)(mk->host_mono_ns - h0_ns) / 1e6;
			fprintf(fp, "MARKER,%u,0,0,0,0,0.000,%" PRId64 ",%.3f,0,0,NA,NA,NA,NA,NA,NA,NA,NA,%s\n",
				mk->seq, mk->host_mono_ns, hrel, mk->label);
		} else {
			const struct m15m_sample *p = &samples[si++];
			double drel = (double)((int64_t)(p->dsp_ts_ticks - t0_ticks)) * 1000.0 /
				      (double)(s->tick_hz > 0 ? s->tick_hz : UINT64_C(19200000));
			double hrel = (double)(p->host_mono_ns - h0_ns) / 1e6;
			fprintf(fp, "SAMPLE,%u,%u,%u,%u,%" PRIu64 ",%.3f,%" PRId64 ",%.3f,%u,%u",
				p->seq, p->batch_seq, p->batch_idx, p->batch_len,
				p->dsp_ts_ticks, drel, p->host_mono_ns, hrel,
				(unsigned)p->status, (unsigned)p->data_count);
			for (size_t k = 0; k < M15M_MAX_DATA_FLOATS; k++) {
				if (k < p->data_count && (p->present_mask & (1u << k)))
					fprintf(fp, ",%.9g", (double)p->data[k]);
				else if (k < p->data_count)
					fprintf(fp, ",UNRECORDED");
				else
					fprintf(fp, ",NA");
			}
			fprintf(fp, ",-\n");
		}
	}

	if (fclose(fp) != 0) return -errno;
	return 0;
}

static bool parse_strict_u64(const char *s, uint64_t *out)
{
	char *end = NULL;
	unsigned long long v;
	if (!s || !*s || s[0] == '-' || isspace((unsigned char)s[0])) return false;
	errno = 0;
	v = strtoull(s, &end, 10);
	if (errno != 0 || !end || *end != '\0') return false;
	*out = (uint64_t)v;
	return true;
}

static bool parse_strict_i64(const char *s, int64_t *out)
{
	char *end = NULL;
	long long v;
	if (!s || !*s || isspace((unsigned char)s[0])) return false;
	errno = 0;
	v = strtoll(s, &end, 10);
	if (errno != 0 || !end || *end != '\0') return false;
	*out = (int64_t)v;
	return true;
}

static bool parse_strict_float(const char *s, float *out, bool *was_nonfinite)
{
	char *end = NULL;
	float v;
	*was_nonfinite = false;
	if (!s || !*s || isspace((unsigned char)s[0])) return false;
	errno = 0;
	v = strtof(s, &end);
	if (!end || *end != '\0') return false;
	if (!isfinite(v)) { *was_nonfinite = true; return false; }
	if (errno == ERANGE && v != 0.0f) return false;
	*out = v;
	return true;
}

static size_t split_csv_line(char *line, char **toks, size_t max_toks)
{
	size_t n = 0;
	size_t len = strlen(line);
	char *p = line;

	while (len > 0 && (line[len - 1u] == '\n' || line[len - 1u] == '\r'))
		line[--len] = '\0';
	while (n < max_toks) {
		toks[n++] = p;
		char *c = strchr(p, ',');
		if (!c) break;
		*c = '\0';
		p = c + 1;
	}
	return n;
}

struct csv_meta {
	int csv_version;
	bool has_source;
	char source_label[32];
	bool has_unit_basis;
	char unit_basis[48];
	bool has_ack;
	bool ack_val;
	uint64_t tick_hz;
	float rate_hz;
	float resolution;
	size_t bad_lines;
	size_t nonfinite_events;
	size_t unrecorded_tail_events;
};

static int read_mag_csv_full(const char *path, struct m15m_sample *samples, size_t max_s, size_t *out_s,
			     struct m15m_marker *markers, size_t max_m, size_t *out_m,
			     struct csv_meta *meta)
{
	FILE *fp = fopen(path, "r");
	char line[1024];
	size_t sc = 0, mc = 0;

	if (!fp) return -errno;
	*out_s = 0; *out_m = 0;
	memset(meta, 0, sizeof(*meta));
	snprintf(meta->source_label, sizeof(meta->source_label), "UNKNOWN_UNVERIFIED");
	snprintf(meta->unit_basis, sizeof(meta->unit_basis), "UNVERIFIED");

	while (fgets(line, sizeof(line), fp)) {
		if (line[0] == '#') {
			if (strstr(line, "m15-ssc-mag csv v1")) meta->csv_version = 1;
			if (strncmp(line, "# source=", 9) == 0) {
				char tmp[32];
				if (sscanf(line + 9, "%31s", tmp) == 1) {
					snprintf(meta->source_label, sizeof(meta->source_label), "%s", tmp);
					meta->has_source = true;
				}
			}
			const char *tk = strstr(line, " tick_hz=");
			if (tk) {
				unsigned long long v = strtoull(tk + 9, NULL, 10);
				if (v > 0) meta->tick_hz = (uint64_t)v;
			}
			const char *rt = strstr(line, " rate_hz=");
			if (rt) {
				float rv = strtof(rt + 9, NULL);
				if (isfinite(rv) && rv > 0.0f) meta->rate_hz = rv;
			}
			const char *rs = strstr(line, " resolution=");
			if (rs) {
				float rv = strtof(rs + 12, NULL);
				if (isfinite(rv) && rv > 0.0f) meta->resolution = rv;
			}
			const char *ub = strstr(line, "unit_basis=");
			if (ub) {
				char tmp[48];
				if (sscanf(ub + 11, "%47s", tmp) == 1) {
					snprintf(meta->unit_basis, sizeof(meta->unit_basis), "%s", tmp);
					meta->has_unit_basis = true;
				}
			}
			const char *ak = strstr(line, " ack_ok=");
			if (ak) {
				meta->has_ack = true;
				meta->ack_val = (atoi(ak + 8) != 0);
			}
			continue;
		}
		if (strncmp(line, "row_type,", 9) == 0) {
			if (strstr(line, ",data0,data1,data2,data3,data4,data5,data6,data7,"))
				meta->csv_version = 1;
			continue;
		}
		if (line[0] == '\n' || line[0] == '\r' || line[0] == '\0')
			continue;

		char *toks[24];
		size_t nt = split_csv_line(line, toks, 24u);
		if (nt != 20u) {
			meta->bad_lines++;
			continue;
		}
		if (meta->csv_version == 0)
			meta->csv_version = 1;

		uint64_t seq = 0, bseq = 0, bidx = 0, blen = 0, dsp_ts = 0, st = 0, dcnt = 0;
		int64_t host_ns = 0;
		float drel_f = 0, hrel_f = 0;
		bool nf1 = false, nf2 = false;

		if (!parse_strict_u64(toks[1], &seq) || !parse_strict_u64(toks[2], &bseq) ||
		    !parse_strict_u64(toks[3], &bidx) || !parse_strict_u64(toks[4], &blen) ||
		    !parse_strict_u64(toks[5], &dsp_ts) || !parse_strict_float(toks[6], &drel_f, &nf1) ||
		    !parse_strict_i64(toks[7], &host_ns) || host_ns < 0 ||
		    !parse_strict_float(toks[8], &hrel_f, &nf2) ||
		    !parse_strict_u64(toks[9], &st) || !parse_strict_u64(toks[10], &dcnt)) {
			if (nf1 || nf2) meta->nonfinite_events++;
			meta->bad_lines++;
			continue;
		}

		if (strcmp(toks[0], "MARKER") == 0) {
			const char *lbl = toks[19];
			if (!lbl || !*lbl || strcmp(lbl, "-") == 0) {
				meta->bad_lines++;
				continue;
			}
			if (mc < max_m) {
				markers[mc].seq = (uint32_t)seq;
				markers[mc].host_mono_ns = host_ns;
				markers[mc].host_rel_ms = (double)hrel_f;
				snprintf(markers[mc].label, sizeof(markers[mc].label), "%.47s", lbl);
				mc++;
			}
		} else if (strcmp(toks[0], "SAMPLE") == 0) {
			/* 3-axis magnetometer requires 3..8 floats and status 0..3 */
			if (st > 3u || dcnt < M15M_MIN_DATA_FLOATS || dcnt > M15M_MAX_DATA_FLOATS) {
				meta->bad_lines++;
				continue;
			}
			struct m15m_sample s;
			memset(&s, 0, sizeof(s));
			s.seq = (uint32_t)seq; s.batch_seq = (uint32_t)bseq;
			s.batch_idx = (uint32_t)bidx; s.batch_len = (uint32_t)blen;
			s.dsp_ts_ticks = dsp_ts; s.host_mono_ns = host_ns;
			s.status = (uint8_t)st; s.data_count = (uint8_t)dcnt;

			bool row_ok = true;
			bool row_nf = false;
			bool row_unrec = false;
			for (size_t k = 0; k < M15M_MAX_DATA_FLOATS; k++) {
				const char *tk = toks[11u + k];
				if (k < dcnt) {
					if (strcmp(tk, "UNRECORDED") == 0) {
						/* NEVER allow missing/UNRECORDED on core 3 axes data0..data2! */
						if (k < M15M_MIN_DATA_FLOATS) {
							row_ok = false;
							break;
						}
						row_unrec = true;
					} else {
						float fv = 0.0f; bool nf = false;
						if (!parse_strict_float(tk, &fv, &nf)) {
							if (nf) row_nf = true;
							row_ok = false;
							break;
						}
						s.data[k] = fv;
						s.present_mask |= (uint8_t)(1u << k);
					}
				} else {
					/* Absent slot (k >= dcnt): MUST be NA (never a number) */
					if (strcmp(tk, "NA") != 0) {
						row_ok = false;
						break;
					}
				}
			}

			if (!row_ok) {
				if (row_nf) meta->nonfinite_events++;
				else meta->bad_lines++;
				continue;
			}
			if (row_unrec)
				meta->unrecorded_tail_events++;
			if (sc < max_s)
				samples[sc++] = s;
		} else {
			meta->bad_lines++;
		}
	}

	fclose(fp);
	*out_s = sc;
	*out_m = mc;
	return 0;
}

int m15m_read_csv_samples(const char *path, struct m15m_sample *samples, size_t max_s,
			  size_t *out_s, struct m15m_marker *markers, size_t max_m,
			  size_t *out_m, int *out_csv_version, size_t *out_unrecorded_tail,
			  size_t *out_bad_lines, size_t *out_nonfinite)
{
	struct csv_meta meta;
	int err = read_mag_csv_full(path, samples, max_s, out_s, markers, max_m, out_m, &meta);
	if (err < 0) return err;
	if (out_csv_version) *out_csv_version = meta.csv_version;
	if (out_unrecorded_tail) *out_unrecorded_tail = meta.unrecorded_tail_events;
	if (out_bad_lines) *out_bad_lines = meta.bad_lines;
	if (out_nonfinite) *out_nonfinite = meta.nonfinite_events;
	return 0;
}

static void apply_csv_meta_states(const struct csv_meta *meta,
				  enum m15m_meta_state *ack_st,
				  enum m15m_meta_state *unit_st)
{
	if (!meta->has_ack) *ack_st = M15M_META_UNVERIFIED;
	else if (meta->ack_val) *ack_st = M15M_META_CSV_HEADER_YES;
	else *ack_st = M15M_META_CSV_HEADER_NO;

	if (meta->has_unit_basis && strcmp(meta->unit_basis, "HAL_DIRECT_UT_NO_REF_MAG") == 0)
		*unit_st = M15M_META_CSV_HEADER_YES;
	else
		*unit_st = M15M_META_UNVERIFIED;
}

enum m15m_rc m15m_replay_csv(const char *path, uint64_t override_tick_hz,
			     uint8_t min_status, struct m15m_summary *summary)
{
	struct m15m_sample *samples = malloc(M15M_MAX_EVENTS * sizeof(*samples));
	struct m15m_marker *markers = malloc(M15M_MAX_MARKERS * sizeof(*markers));
	struct csv_meta meta;
	size_t sc = 0, mc = 0;
	int err;

	if (!samples || !markers || !path || !summary) {
		free(samples); free(markers); return M15M_RC_USAGE;
	}
	memset(summary, 0, sizeof(*summary));
	err = read_mag_csv_full(path, samples, M15M_MAX_EVENTS, &sc,
				markers, M15M_MAX_MARKERS, &mc, &meta);
	if (err < 0) {
		free(samples); free(markers);
		return (summary->rc = M15M_RC_TRANSPORT);
	}

	summary->csv_version = meta.csv_version;
	snprintf(summary->source_label, sizeof(summary->source_label), "%s", meta.source_label);
	snprintf(summary->unit_basis, sizeof(summary->unit_basis), "%s", meta.unit_basis);
	snprintf(summary->cal_verdict, sizeof(summary->cal_verdict), "UNKNOWN_NO_MAG_CAL_NO_PERSIST");
	apply_csv_meta_states(&meta, &summary->ack_state, &summary->unit_state);
	summary->ack_ok = (summary->ack_state == M15M_META_CSV_HEADER_YES);
	summary->req_rate_hz = (meta.rate_hz > 0.0f) ? meta.rate_hz : 20.0f;
	summary->resolution_hint = (meta.resolution > 0.0f) ? meta.resolution : 0.1f;
	summary->min_status = (min_status >= 1u && min_status <= 3u) ? min_status : 1u;
	summary->bad_csv_lines = meta.bad_lines;
	summary->nonfinite_events = meta.nonfinite_events;
	summary->unrecorded_tail_events = meta.unrecorded_tail_events;

	if (override_tick_hz > 0) { summary->tick_hz = override_tick_hz; summary->tick_hz_source = "CLI_OVERRIDE"; }
	else if (meta.tick_hz > 0) { summary->tick_hz = meta.tick_hz; summary->tick_hz_source = "CSV_HEADER"; }
	else { summary->tick_hz = m15m_detect_tick_hz(&summary->tick_hz_source); }

	int64_t s0 = (sc > 0) ? samples[0].host_mono_ns : 0;
	int64_t s1 = (sc > 0) ? samples[sc - 1u].host_mono_ns : 0;
	if (mc > 0 && markers[mc - 1u].host_mono_ns > s1) s1 = markers[mc - 1u].host_mono_ns;
	compute_mag_stats(samples, sc, markers, mc, s0, s1, summary);

	if (summary->bad_csv_lines > 0 || summary->nonfinite_events > 0)
		summary->rc = M15M_RC_PARSE_ERROR;
	else if (sc == 0)
		summary->rc = M15M_RC_EMPTY_LIST;
	else if (summary->ts_backward_count > 0 || summary->host_ts_backward_count > 0)
		summary->rc = M15M_RC_ANALYSIS_FAIL;
	else
		summary->rc = M15M_RC_OK;

	free(samples); free(markers);
	return summary->rc;
}

/* ---------- Offline 8-pose rotation, tilt, & return-repeatability analysis ---------- */

static const char *const k_req_poses[M15M_NUM_REQ_POSES] = {
	"flat_0",
	"flat_90",
	"flat_180",
	"flat_270",
	"flat_ret",
	"tilt_long",
	"tilt_short",
	"final_ret",
};

static int match_req_pose(const char *lbl)
{
	for (int i = 0; i < (int)M15M_NUM_REQ_POSES; i++) {
		if (strcmp(lbl, k_req_poses[i]) == 0)
			return i;
	}
	return -1;
}

static bool is_boundary_marker(const char *lbl)
{
	return strncmp(lbl, "end", 3) == 0 || strncmp(lbl, "move", 4) == 0 ||
	       strncmp(lbl, "trans", 5) == 0 || strncmp(lbl, "pause", 5) == 0;
}

static double vec3_dist(const double a[3], const double b[3])
{
	double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
	return sqrt(dx * dx + dy * dy + dz * dz);
}

enum m15m_rc m15m_analyze_rotation_csv(const char *path, const struct m15m_rot_opts *in_opts,
				       struct m15m_rotation_report *r)
{
	struct m15m_sample *samples = malloc(M15M_MAX_EVENTS * sizeof(*samples));
	struct m15m_marker *markers = malloc(M15M_MAX_MARKERS * sizeof(*markers));
	struct m15m_rot_opts opts;
	struct csv_meta meta;
	size_t sc = 0, mc = 0, i;
	int err;

	if (!path || !r) { free(samples); free(markers); return M15M_RC_USAGE; }
	if (!samples || !markers) { free(samples); free(markers); return M15M_RC_TRANSPORT; }

	if (in_opts) opts = *in_opts;
	else m15m_default_rot_opts(&opts);
	if (opts.min_status < 1u || opts.min_status > 3u) opts.min_status = 1u;
	if (opts.min_seg_samples < 5u) opts.min_seg_samples = 5u;

	memset(r, 0, sizeof(*r));
	snprintf(r->cal_verdict, sizeof(r->cal_verdict), "UNKNOWN_NO_MAG_CAL_NO_PERSIST");
	r->min_status = opts.min_status;
	for (i = 0; i < M15M_NUM_REQ_POSES; i++)
		snprintf(r->poses[i].expected_label, sizeof(r->poses[i].expected_label), "%s", k_req_poses[i]);

	err = read_mag_csv_full(path, samples, M15M_MAX_EVENTS, &sc,
				markers, M15M_MAX_MARKERS, &mc, &meta);
	if (err < 0) {
		snprintf(r->verdict, sizeof(r->verdict), "FAIL read CSV: %s", strerror(-err));
		free(samples); free(markers);
		return M15M_RC_TRANSPORT;
	}

	r->csv_version = meta.csv_version;
	snprintf(r->source_label, sizeof(r->source_label), "%s", meta.source_label);
	snprintf(r->unit_basis, sizeof(r->unit_basis), "%s", meta.unit_basis);
	apply_csv_meta_states(&meta, &r->ack_state, &r->unit_state);
	r->resolution_used = (opts.resolution_override > 0.0)
				     ? opts.resolution_override
				     : ((meta.resolution > 0.0f) ? (double)meta.resolution : 0.1);
	r->total_samples = sc;
	r->total_markers = mc;
	r->bad_csv_lines = meta.bad_lines;
	r->nonfinite_events = meta.nonfinite_events;
	r->unrecorded_tail_events = meta.unrecorded_tail_events;
	r->data_received = (sc > 0);

	for (i = 0; i < sc; i++) {
		if (samples[i].status < 4u) r->status_counts[samples[i].status]++;
		if (samples[i].status >= opts.min_status) r->reliable_samples++;
		if (i > 0) {
			if (samples[i].dsp_ts_ticks < samples[i - 1u].dsp_ts_ticks) r->ts_backward_count++;
			if (samples[i].host_mono_ns < samples[i - 1u].host_mono_ns) r->host_ts_backward_count++;
		}
	}
	for (i = 1; i < mc; i++) {
		if (markers[i].host_mono_ns < markers[i - 1u].host_mono_ns) r->host_ts_backward_count++;
	}
	r->reliable_received = (r->reliable_samples > 0);

	if (r->bad_csv_lines > 0 || r->nonfinite_events > 0) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "FAIL corrupt CSV (bad_lines=%zu nonfinite=%zu)",
			 r->bad_csv_lines, r->nonfinite_events);
		free(samples); free(markers);
		return M15M_RC_PARSE_ERROR;
	}
	if (r->ts_backward_count > 0 || r->host_ts_backward_count > 0) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "FAIL non-monotonic timestamps (dsp_back=%zu host_back=%zu)",
			 r->ts_backward_count, r->host_ts_backward_count);
		free(samples); free(markers);
		return M15M_RC_ANALYSIS_FAIL;
	}
	if (sc == 0 || r->reliable_samples == 0 || mc < M15M_NUM_REQ_POSES) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "FAIL insufficient reliable data or markers (samples=%zu reliable=%zu markers=%zu req=%u)",
			 sc, r->reliable_samples, mc, (unsigned)M15M_NUM_REQ_POSES);
		free(samples); free(markers);
		return M15M_RC_ANALYSIS_FAIL;
	}

	/* Locate the 8 required pose markers in strict order */
	int pose_mk_idx[M15M_NUM_REQ_POSES];
	for (i = 0; i < M15M_NUM_REQ_POSES; i++) pose_mk_idx[i] = -1;
	int next_expected = 0;
	r->poses_order_ok = true;

	for (i = 0; i < mc; i++) {
		int p = match_req_pose(markers[i].label);
		if (p >= 0) {
			if (p != next_expected) {
				r->poses_order_ok = false;
			}
			if (pose_mk_idx[p] >= 0) {
				r->poses_order_ok = false; /* duplicate pose marker */
			} else {
				pose_mk_idx[p] = (int)i;
				if (p == next_expected) next_expected++;
			}
		} else if (!is_boundary_marker(markers[i].label)) {
			/* Unknown non-boundary marker doesn't break order but isn't a pose */
		}
	}

	int64_t h0 = (samples[0].host_mono_ns < markers[0].host_mono_ns)
			     ? samples[0].host_mono_ns : markers[0].host_mono_ns;
	int64_t last_sample_ns = samples[sc - 1u].host_mono_ns;
	bool all_found = true, all_enough = true;

	for (i = 0; i < M15M_NUM_REQ_POSES; i++) {
		struct m15m_pose_stat *ps = &r->poses[i];
		if (pose_mk_idx[i] < 0) {
			all_found = false;
			all_enough = false;
			continue;
		}
		int mki = pose_mk_idx[i];
		int64_t t_mk = markers[mki].host_mono_ns;
		int64_t t_next = (mki + 1 < (int)mc) ? markers[mki + 1].host_mono_ns : (last_sample_ns + 1);
		int64_t w_start = t_mk + (int64_t)opts.trim_start_ms * INT64_C(1000000);
		int64_t w_end_cap = w_start + (int64_t)opts.stable_win_ms * INT64_C(1000000);
		int64_t w_end_lim = (mki + 1 < (int)mc)
					    ? (t_next - (int64_t)opts.trim_end_ms * INT64_C(1000000))
					    : (last_sample_ns + 1);
		int64_t w_end = (w_end_cap < w_end_lim) ? w_end_cap : w_end_lim;

		ps->found = true;
		ps->marker_ms = (double)(t_mk - h0) / 1e6;
		ps->win_start_ms = (double)(w_start - h0) / 1e6;
		ps->win_end_ms = (double)(w_end - h0) / 1e6;

		if (w_end <= w_start) {
			all_enough = false;
			continue;
		}

		size_t n_rel = 0, n_tot = 0;
		for (size_t j = 0; j < sc; j++) {
			if (samples[j].host_mono_ns < w_start) continue;
			if (samples[j].host_mono_ns >= w_end) break;
			n_tot++;
			if (samples[j].status >= opts.min_status) n_rel++;
		}
		ps->n_total = n_tot;
		ps->n_reliable = n_rel;
		ps->enough_samples = (n_rel >= opts.min_seg_samples);
		if (!ps->enough_samples) all_enough = false;

		if (n_rel > 0) {
			double *vx = malloc(n_rel * sizeof(double));
			double *vy = malloc(n_rel * sizeof(double));
			double *vz = malloc(n_rel * sizeof(double));
			if (vx && vy && vz) {
				size_t k = 0;
				for (size_t j = 0; j < sc && k < n_rel; j++) {
					if (samples[j].host_mono_ns < w_start) continue;
					if (samples[j].host_mono_ns >= w_end) break;
					if (samples[j].status < opts.min_status) continue;
					vx[k] = (double)samples[j].data[0];
					vy[k] = (double)samples[j].data[1];
					vz[k] = (double)samples[j].data[2];
					k++;
				}
				struct m15m_axis_stats sx, sy, sz;
				calc_1d_stats(vx, k, &sx);
				calc_1d_stats(vy, k, &sy);
				calc_1d_stats(vz, k, &sz);
				ps->med[0] = sx.median; ps->std[0] = sx.std; ps->mad_sigma[0] = sx.mad_sigma;
				ps->med[1] = sy.median; ps->std[1] = sy.std; ps->mad_sigma[1] = sy.mad_sigma;
				ps->med[2] = sz.median; ps->std[2] = sz.std; ps->mad_sigma[2] = sz.mad_sigma;
				ps->norm_med = sqrt(ps->med[0] * ps->med[0] +
						    ps->med[1] * ps->med[1] +
						    ps->med[2] * ps->med[2]);
			}
			free(vx); free(vy); free(vz);
		}
	}

	r->poses_complete = all_found && all_enough;
	if (!r->poses_complete || !r->poses_order_ok) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "FAIL pose segments incomplete or out of order (complete=%d order_ok=%d)",
			 r->poses_complete ? 1 : 0, r->poses_order_ok ? 1 : 0);
		free(samples); free(markers);
		return M15M_RC_ANALYSIS_FAIL;
	}

	/* Same-session robust static noise floor & adaptive threshold from flat_0 */
	for (int a = 0; a < 3; a++) {
		double s0 = r->poses[0].std[a];
		double m0 = r->poses[0].mad_sigma[a];
		/* Prefer outlier-resistant MAD-sigma; fall back to std only if MAD==0 (quantized) */
		r->noise_sigma[a] = (m0 > 0.0) ? m0 : s0;
		double t_noise = opts.k_sigma * r->noise_sigma[a];
		double t_res = opts.k_res * r->resolution_used;
		r->thr[a] = (t_noise > t_res) ? t_noise : t_res;
	}

	/* Horizontal rotation check: flat_0 (0), flat_90 (1), flat_180 (2), flat_270 (3) */
	r->horiz_active_axes = 0;
	r->horiz_opp_active_axes = 0;
	for (int a = 0; a < 3; a++) {
		double mn = r->poses[0].med[a], mx = r->poses[0].med[a];
		for (int p = 1; p < 4; p++) {
			double v = r->poses[p].med[a];
			if (v < mn) mn = v;
			if (v > mx) mx = v;
		}
		r->horiz_span[a] = mx - mn;
		double d02 = fabs(r->poses[2].med[a] - r->poses[0].med[a]);
		double d13 = fabs(r->poses[3].med[a] - r->poses[1].med[a]);
		r->horiz_opp_diff[a] = (d02 > d13) ? d02 : d13;
		if (r->horiz_span[a] >= r->thr[a]) r->horiz_active_axes++;
		if (r->horiz_opp_diff[a] >= r->thr[a]) r->horiz_opp_active_axes++;
	}
	r->horiz_ok = (r->horiz_active_axes >= 2 && r->horiz_opp_active_axes >= 2);

	/* Identify plane-normal (least horizontal swing) axis & check tilt_long (5), tilt_short (6) */
	r->z_axis_idx = 0;
	if (r->horiz_span[1] < r->horiz_span[r->z_axis_idx]) r->z_axis_idx = 1;
	if (r->horiz_span[2] < r->horiz_span[r->z_axis_idx]) r->z_axis_idx = 2;

	{
		int zi = r->z_axis_idx;
		double z0 = r->poses[0].med[zi], z1 = r->poses[5].med[zi], z2 = r->poses[6].med[zi];
		double zmn = z0, zmx = z0;
		if (z1 < zmn) zmn = z1;
		if (z1 > zmx) zmx = z1;
		if (z2 < zmn) zmn = z2;
		if (z2 > zmx) zmx = z2;
		r->tilt_z_span = zmx - zmn;
	}

	bool all3_active = true;
	for (int a = 0; a < 3; a++) {
		double mn = r->poses[0].med[a], mx = r->poses[0].med[a];
		for (size_t p = 1; p < M15M_NUM_REQ_POSES; p++) {
			double v = r->poses[p].med[a];
			if (v < mn) mn = v;
			if (v > mx) mx = v;
		}
		r->all_span[a] = mx - mn;
		if (r->all_span[a] < r->thr[a]) all3_active = false;
	}
	r->tilt_ok = all3_active && (r->tilt_z_span >= r->thr[r->z_axis_idx]);

	/* Return-to-initial repeatability: flat_ret (4) & final_ret (7) vs flat_0 (0) */
	r->full_3d_span = sqrt(r->all_span[0] * r->all_span[0] +
			       r->all_span[1] * r->all_span[1] +
			       r->all_span[2] * r->all_span[2]);
	r->max_horiz_excursion = 0.0;
	for (int p = 1; p <= 3; p++) {
		double d = vec3_dist(r->poses[p].med, r->poses[0].med);
		if (d > r->max_horiz_excursion) r->max_horiz_excursion = d;
	}
	double sigma_3d = sqrt(r->noise_sigma[0] * r->noise_sigma[0] +
			       r->noise_sigma[1] * r->noise_sigma[1] +
			       r->noise_sigma[2] * r->noise_sigma[2]);
	r->ret_tol = opts.ret_span_frac * r->full_3d_span;
	if (10.0 * sigma_3d > r->ret_tol) r->ret_tol = 10.0 * sigma_3d;
	if (5.0 > r->ret_tol) r->ret_tol = 5.0;

	r->flat_ret_err = vec3_dist(r->poses[4].med, r->poses[0].med);
	r->final_ret_err = vec3_dist(r->poses[7].med, r->poses[0].med);
	r->return_ok = (r->flat_ret_err <= r->ret_tol) &&
		       (r->final_ret_err <= r->ret_tol) &&
		       (r->flat_ret_err < r->max_horiz_excursion) &&
		       (r->final_ret_err < r->max_horiz_excursion);

	r->relative_3axis_ok = r->poses_complete && r->poses_order_ok &&
			       r->horiz_ok && r->tilt_ok && r->return_ok;
	r->pass = r->reliable_received && r->relative_3axis_ok;

	if (r->pass) {
		snprintf(r->verdict, sizeof(r->verdict),
			 "PASS relative 3-axis rotation+tilt+return verified (status>=%u; calibration=UNKNOWN; no heading claim)",
			 (unsigned)opts.min_status);
		free(samples); free(markers);
		return M15M_RC_OK;
	}
	snprintf(r->verdict, sizeof(r->verdict),
		 "FAIL horiz_ok=%d(axes=%d/%d) tilt_ok=%d(z_idx=%d span=%.2f<thr=%.2f?) return_ok=%d(err=%.2f,%.2f tol=%.2f)",
		 r->horiz_ok ? 1 : 0, r->horiz_active_axes, r->horiz_opp_active_axes,
		 r->tilt_ok ? 1 : 0, r->z_axis_idx, r->tilt_z_span, r->thr[r->z_axis_idx],
		 r->return_ok ? 1 : 0, r->flat_ret_err, r->final_ret_err, r->ret_tol);
	free(samples); free(markers);
	return M15M_RC_ANALYSIS_FAIL;
}

/* ---------- Real Linux AF_QIPCRTR transport ---------- */

struct qrtr_ctx { int fd; };

static int qrtr_send(void *vc, const struct m15m_qrtr_sockaddr *dst, const uint8_t *b, size_t n)
{
	struct qrtr_ctx *c = vc;
	ssize_t r = sendto(c->fd, b, n, 0, (const struct sockaddr *)dst, sizeof(*dst));
	if (r < 0) return -errno;
	return ((size_t)r == n) ? 0 : -EIO;
}

static ssize_t qrtr_recv(void *vc, struct m15m_qrtr_sockaddr *src, uint8_t *b, size_t cap, int tmo)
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
	return (int64_t)ts.tv_sec * INT64_C(1000000000) + (int64_t)ts.tv_nsec;
}

static int qrtr_close(void *vc)
{
	struct qrtr_ctx *c = vc;
	int ret = 0;
	if (!c) return 0;
	if (c->fd >= 0) {
		if (close(c->fd) != 0) ret = -errno;
		c->fd = -1;
	}
	free(c);
	return ret;
}

int m15m_open_qrtr_transport(struct m15m_transport *tr)
{
	struct qrtr_ctx *c;
	struct m15m_qrtr_sockaddr self;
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
	tr->tick_hz = m15m_detect_tick_hz(&tr->tick_hz_source);
	tr->send_pkt = qrtr_send; tr->recv_pkt = qrtr_recv;
	tr->now_ns = qrtr_now_ns; tr->close_fn = qrtr_close;
	return 0;
}

int m15m_close_transport(struct m15m_transport *tr)
{
	int ret = 0;
	if (!tr) return 0;
	if (tr->close_fn) ret = tr->close_fn(tr->ctx);
	memset(tr, 0, sizeof(*tr));
	return ret;
}

/* ---------- Printers ---------- */

void m15m_print_summary(const struct m15m_summary *s)
{
	printf("=== M15-T4-B MAG SUMMARY ===\n");
	printf("source=%s csv_v=%d rc=%d(%s) stream_type=STREAMING req_rate=%.1fHz unit_basis=%s\n",
	       s->source_label[0] ? s->source_label : "UNKNOWN_UNVERIFIED",
	       s->csv_version, (int)s->rc, m15m_rc_name(s->rc),
	       (double)s->req_rate_hz,
	       s->unit_basis[0] ? s->unit_basis : "UNVERIFIED");
	printf("verdict_layers ack=%s data_received=%d reliable_received(st>=%u)=%d unit_meta=%s cal=%s relative_3axis=RUN_ANALYZE_ROTATION\n",
	       m15m_meta_state_name(s->ack_state),
	       s->data_received ? 1 : 0, (unsigned)s->min_status, s->reliable_received ? 1 : 0,
	       m15m_meta_state_name(s->unit_state),
	       s->cal_verdict[0] ? s->cal_verdict : "UNKNOWN_NO_MAG_CAL_NO_PERSIST");
	if (s->has_endpoint) {
		printf("target suid=0x%016" PRIx64 ":0x%016" PRIx64 " name=%s vendor=%s avail=%d phys=%d res=%.4g range=[%.0f,%.0f]\n",
		       s->target.suid.high, s->target.suid.low, s->target.name, s->target.vendor,
		       s->target.available ? 1 : 0, s->target.physical_sensor ? 1 : 0,
		       (double)s->target.resolution, (double)s->target.range[0], (double)s->target.range[1]);
	}
	printf("events valid=%zu reliable(st>=%u)=%zu high_acc(st3)=%zu bad_len=%zu nonfinite=%zu bad_csv=%zu unrecorded_tail=%zu data_count=[%u..%u] batches=%zu markers=%zu ignored_pkt=%zu ignored_ev=%zu\n",
	       s->valid_events, (unsigned)s->min_status, s->reliable_events, s->high_accuracy_events,
	       s->bad_len_events, s->nonfinite_events, s->bad_csv_lines, s->unrecorded_tail_events,
	       (unsigned)s->min_data_count, (unsigned)s->max_data_count,
	       s->qmi_batches, s->marker_count, s->ignored_packets, s->ignored_events);
	printf("timing first_event_ms=%.2f session_ms=%.1f eff_rate=%.2fHz gap_ms(min/med/max)=%.2f/%.2f/%.2f long_gaps=%zu ts_back=%zu ts_dup=%zu host_back=%zu tick_hz=%" PRIu64 "(%s) obs_tick_hz=%.0f(err=%.2f%%)\n",
	       s->first_event_ms, s->session_elapsed_ms, s->effective_rate_hz,
	       s->gap_min_ms, s->gap_med_ms, s->gap_max_ms, s->long_gap_count,
	       s->ts_backward_count, s->ts_duplicate_count, s->host_ts_backward_count,
	       s->tick_hz, s->tick_hz_source ? s->tick_hz_source : "UNKNOWN",
	       s->observed_tick_hz, s->tick_err_pct);
	printf("status unreliable=%zu low=%zu medium=%zu high=%zu\n",
	       s->status_counts[0], s->status_counts[1], s->status_counts[2], s->status_counts[3]);
	printf("axes(%s) X: med=%.4f std=%.4f mad=%.4f span=%.4f | Y: med=%.4f std=%.4f mad=%.4f span=%.4f | Z: med=%.4f std=%.4f mad=%.4f span=%.4f\n",
	       s->stats_reliable_only ? "reliable" : "all_diag",
	       s->axis[0].median, s->axis[0].std, s->axis[0].mad_sigma, s->axis[0].span,
	       s->axis[1].median, s->axis[1].std, s->axis[1].mad_sigma, s->axis[1].span,
	       s->axis[2].median, s->axis[2].std, s->axis[2].mad_sigma, s->axis[2].span);
	printf("norm(%s) |B| med=%.4f min=%.4f max=%.4f std=%.4f (raw HAL direct units; NO ref mag; cal=UNKNOWN)\n",
	       s->stats_reliable_only ? "reliable" : "all_diag",
	       s->norm.median, s->norm.min_v, s->norm.max_v, s->norm.std);
	printf("release subscribed=%d disable_sent=%d disable_ack=%d qmi_res=%u sns_res=%u post_disable_trailing=%zu del_lookup=%d sock_closed=%d release_ok=%d stop_sig=%d\n",
	       s->release.subscribed ? 1 : 0,
	       s->release.disable_attempted ? 1 : 0, s->release.disable_got_resp ? 1 : 0,
	       s->release.disable_qmi_res, s->release.disable_sns_res,
	       s->release.post_disable_trailing, s->release.del_lookup_sent ? 1 : 0,
	       s->release.socket_closed ? 1 : 0, s->release.release_ok ? 1 : 0,
	       s->release.stop_signal);
}

void m15m_print_rotation_report(const struct m15m_rotation_report *r)
{
	size_t i;
	printf("=== M15-T4-B MAG ROTATION & TILT ANALYSIS ===\n");
	printf("source=%s csv_v=%d ack=%s data_received=%d reliable_received(st>=%u)=%d unit_meta=%s unit_basis=%s cal=%s relative_3axis_ok=%d\n",
	       r->source_label[0] ? r->source_label : "UNKNOWN_UNVERIFIED",
	       r->csv_version, m15m_meta_state_name(r->ack_state),
	       r->data_received ? 1 : 0, (unsigned)r->min_status, r->reliable_received ? 1 : 0,
	       m15m_meta_state_name(r->unit_state),
	       r->unit_basis[0] ? r->unit_basis : "UNVERIFIED",
	       r->cal_verdict[0] ? r->cal_verdict : "UNKNOWN_NO_MAG_CAL_NO_PERSIST",
	       r->relative_3axis_ok ? 1 : 0);
	printf("counts samples=%zu reliable=%zu status=[%zu,%zu,%zu,%zu] markers=%zu bad_csv=%zu nonfinite=%zu unrecorded_tail=%zu dsp_back=%zu host_back=%zu\n",
	       r->total_samples, r->reliable_samples,
	       r->status_counts[0], r->status_counts[1], r->status_counts[2], r->status_counts[3],
	       r->total_markers, r->bad_csv_lines, r->nonfinite_events, r->unrecorded_tail_events,
	       r->ts_backward_count, r->host_ts_backward_count);
	for (i = 0; i < M15M_NUM_REQ_POSES; i++) {
		const struct m15m_pose_stat *p = &r->poses[i];
		if (!p->found) {
			printf("  POSE[%-10s] MISSING\n", p->expected_label);
		} else {
			printf("  POSE[%-10s] win=[%.0f..%.0f]ms n=%zu/%zu med=[%.3f, %.3f, %.3f] std=[%.3f, %.3f, %.3f] |B|=%.3f ok=%d\n",
			       p->expected_label, p->win_start_ms, p->win_end_ms,
			       p->n_reliable, p->n_total,
			       p->med[0], p->med[1], p->med[2],
			       p->std[0], p->std[1], p->std[2],
			       p->norm_med, p->enough_samples ? 1 : 0);
		}
	}
	printf("thresholds(flat_0 noise+res=%.3g) sigma=[%.3f,%.3f,%.3f] thr=[%.3f,%.3f,%.3f]\n",
	       r->resolution_used,
	       r->noise_sigma[0], r->noise_sigma[1], r->noise_sigma[2],
	       r->thr[0], r->thr[1], r->thr[2]);
	printf("checks horiz_span=[%.3f,%.3f,%.3f] opp_diff=[%.3f,%.3f,%.3f] horiz_ok=%d | z_idx=%d tilt_z_span=%.3f all_span=[%.3f,%.3f,%.3f] tilt_ok=%d | ret_err=(%.3f,%.3f) tol=%.3f max_exc=%.3f return_ok=%d\n",
	       r->horiz_span[0], r->horiz_span[1], r->horiz_span[2],
	       r->horiz_opp_diff[0], r->horiz_opp_diff[1], r->horiz_opp_diff[2],
	       r->horiz_ok ? 1 : 0,
	       r->z_axis_idx, r->tilt_z_span,
	       r->all_span[0], r->all_span[1], r->all_span[2],
	       r->tilt_ok ? 1 : 0,
	       r->flat_ret_err, r->final_ret_err, r->ret_tol, r->max_horiz_excursion,
	       r->return_ok ? 1 : 0);
	printf("MAG_ROTATION_VERDICT %s\n", r->verdict);
}
