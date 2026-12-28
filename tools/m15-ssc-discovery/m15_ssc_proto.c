/*
 * m15_ssc_proto.c - Bounded read-only QRTR/QMI/SSC SUID & Attribute protocol
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_ssc_proto.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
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

/* ---------- Human-readable names ---------- */

const char *ssc_std_error_name(uint64_t code)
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

/* Verified from device libsnsapi.so @ 0x5871b */
const char *ssc_attr_id_name(int32_t attr_id)
{
	switch (attr_id) {
	case 0:  return "NAME";
	case 1:  return "VENDOR";
	case 2:  return "TYPE";
	case 3:  return "AVAILABLE";
	case 4:  return "VERSION";
	case 5:  return "API";
	case 6:  return "RATES";
	case 7:  return "RESOLUTIONS";
	case 8:  return "FIFO_SIZE";
	case 9:  return "ACTIVE_CURRENT";
	case 10: return "SLEEP_CURRENT";
	case 11: return "RANGES";
	case 12: return "OP_MODES";
	case 13: return "DRI";
	case 14: return "STREAM_SYNC";
	case 15: return "EVENT_SIZE";
	case 16: return "STREAM_TYPE";
	case 17: return "DYNAMIC";
	case 18: return "HW_ID";
	case 19: return "RIGID_BODY";
	case 20: return "PLACEMENT";
	case 21: return "PHYSICAL_SENSOR";
	case 22: return "PHYSICAL_SENSOR_TESTS";
	case 23: return "SELECTED_RESOLUTION";
	case 24: return "SELECTED_RANGE";
	case 25: return "ADDITIONAL_LOW_LATENCY_RATES";
	case 26: return "PASSIVE_REQUEST";
	case 27: return "DIRECT_CHANNEL_MAX_SAMPLE_RATE";
	case 28: return "DIRECT_CHANNEL_MAX_REPORT_RATE";
	default: return "UNKNOWN_ATTR";
	}
}

const char *ssc_stream_type_name(int64_t v)
{
	switch (v) {
	case 0: return "STREAMING";
	case 1: return "ON_CHANGE";
	case 2: return "SINGLE_OUTPUT";
	default: return "UNKNOWN";
	}
}

const char *ssc_rigid_body_name(int64_t v)
{
	switch (v) {
	case 0: return "DISPLAY";
	case 1: return "KEYBOARD";
	case 2: return "EXTERNAL";
	default: return "UNKNOWN";
	}
}

const char *ssc_exit_code_name(enum ssc_disc_exit_code rc)
{
	switch (rc) {
	case SSC_DISC_EXIT_OK: return "OK";
	case SSC_DISC_EXIT_USAGE: return "USAGE";
	case SSC_DISC_EXIT_NO_SERVICE: return "NO_SERVICE";
	case SSC_DISC_EXIT_TRANSPORT: return "TRANSPORT";
	case SSC_DISC_EXIT_TIMEOUT: return "TIMEOUT";
	case SSC_DISC_EXIT_REMOTE_REJECT: return "REMOTE_REJECT";
	case SSC_DISC_EXIT_PARSE_ERROR: return "PARSE_ERROR";
	case SSC_DISC_EXIT_EMPTY_LIST: return "EMPTY_LIST";
	default: return "UNKNOWN";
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

/* ---------- Common SSC request wrapper ---------- */

static int encode_client_request_msg(const struct ssc_suid *target_suid,
				     uint32_t msg_id,
				     const uint8_t *inner_payload,
				     size_t inner_len,
				     uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t std_req_buf[384];
	uint8_t suid_buf[32];
	uint8_t susp_buf[16];
	struct pb_writer w;

	/* sns_std_request { 2: payload = inner_payload } */
	pb_w_init(&w, std_req_buf, sizeof(std_req_buf));
	if (inner_len > 0)
		pb_w_len_field(&w, 2u, inner_payload, inner_len);
	if (w.overflow)
		return -EMSGSIZE;
	size_t std_req_len = w.len;

	/* sns_std_suid { 1: suid_low, 2: suid_high } */
	pb_w_init(&w, suid_buf, sizeof(suid_buf));
	pb_w_fixed64(&w, 1u, target_suid->low);
	pb_w_fixed64(&w, 2u, target_suid->high);
	if (w.overflow)
		return -EMSGSIZE;
	size_t suid_len = w.len;

	/* suspend_config { 1: APSS(1), 2: WAKEUP(0) } */
	pb_w_init(&w, susp_buf, sizeof(susp_buf));
	pb_w_tag(&w, 1u, 0u);
	pb_w_varint(&w, SSC_STD_CLIENT_PROCESSOR_APSS);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, SSC_CLIENT_DELIVERY_WAKEUP);
	if (w.overflow)
		return -EMSGSIZE;
	size_t susp_len = w.len;

	/* sns_client_request_msg { 1: suid, 2: msg_id, 3: susp_config, 4: request } */
	pb_w_init(&w, out, cap);
	pb_w_len_field(&w, 1u, suid_buf, suid_len);
	pb_w_fixed32(&w, 2u, msg_id);
	pb_w_len_field(&w, 3u, susp_buf, susp_len);
	pb_w_len_field(&w, 4u, std_req_buf, std_req_len);
	if (w.overflow || w.len > SSC_SNS_CLIENT_MAX_PAYLOAD_V01)
		return -EMSGSIZE;

	*out_len = w.len;
	return 0;
}

int ssc_encode_suid_req_pb(const char *datatype, bool register_updates, bool default_only,
			   uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t suid_req_buf[256];
	struct pb_writer w;
	struct ssc_suid lookup_suid = {
		.low = SSC_SUID_LOOKUP_SUID_LOW,
		.high = SSC_SUID_LOOKUP_SUID_HIGH,
	};
	size_t dt_len;

	if (!datatype || !out || !out_len)
		return -EINVAL;
	dt_len = strlen(datatype);
	if (dt_len == 0 || dt_len > 200u)
		return -EINVAL;

	/* sns_suid_req { 1: data_type, 2: register_updates, 3: default_only } */
	pb_w_init(&w, suid_req_buf, sizeof(suid_req_buf));
	pb_w_len_field(&w, 1u, datatype, dt_len);
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, register_updates ? 1u : 0u);
	pb_w_tag(&w, 3u, 0u);
	pb_w_varint(&w, default_only ? 1u : 0u);
	if (w.overflow)
		return -EMSGSIZE;

	return encode_client_request_msg(&lookup_suid, SSC_SUID_MSGID_REQ,
					 suid_req_buf, w.len, out, cap, out_len);
}

int ssc_encode_attr_req_pb(const struct ssc_suid *target_suid,
			   uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t attr_req_buf[16];
	struct pb_writer w;

	if (!target_suid || !out || !out_len)
		return -EINVAL;

	/*
	 * sns_std_attr_req { 2: register_updates = false }
	 * Byte-verified against device libsnsapi.so & libsns_api.so:
	 * field 2 tag = 0x10 (varint bool), strictly 0 for one-shot read-only query.
	 */
	pb_w_init(&w, attr_req_buf, sizeof(attr_req_buf));
	pb_w_tag(&w, 2u, 0u);
	pb_w_varint(&w, 0u);
	if (w.overflow)
		return -EMSGSIZE;

	return encode_client_request_msg(target_suid, SSC_STD_MSGID_ATTR_REQ,
					 attr_req_buf, w.len, out, cap, out_len);
}

/* ---------- Protobuf decoders ---------- */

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

struct decoded_suid_msg {
	bool matched_suid_event;
	bool ignored_unrelated_event;
	bool got_error_event;
	uint64_t error_code;
	uint64_t event_timestamp;
	size_t suid_count;
	struct ssc_suid suids[SSC_MAX_SUIDS_PER_EVENT];
};

static bool decode_suid_event_payload(const uint8_t *buf, size_t len,
				      const char *want_dt, uint64_t ts,
				      bool verbose, struct decoded_suid_msg *res)
{
	size_t pos = 0;
	const uint8_t *dt = NULL;
	size_t dt_len = 0;
	struct ssc_suid tmp_suids[SSC_MAX_SUIDS_PER_EVENT];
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
			if (tmp_count < SSC_MAX_SUIDS_PER_EVENT)
				tmp_suids[tmp_count++] = s;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}

	if (!dt)
		return false;

	if (dt_len != strlen(want_dt) || memcmp(dt, want_dt, dt_len) != 0) {
		res->ignored_unrelated_event = true;
		if (verbose) {
			fprintf(stderr, "[info] ignoring SUID event for unrelated datatype='%.*s'\n",
				(int)(dt_len < 64u ? dt_len : 64u), (const char *)dt);
		}
		return true;
	}

	res->matched_suid_event = true;
	res->event_timestamp = ts;
	res->suid_count = tmp_count;
	if (tmp_count > 0)
		memcpy(res->suids, tmp_suids, tmp_count * sizeof(tmp_suids[0]));
	return true;
}

static bool decode_suid_client_event_msg(const uint8_t *buf, size_t len,
					 const char *want_dt, bool verbose,
					 struct decoded_suid_msg *res)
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
			size_t epos = 0;
			bool has_msgid = false, has_ts = false, has_payload = false;
			uint32_t msg_id = 0;
			uint64_t ts = 0;
			const uint8_t *payload = NULL;
			size_t payload_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			while (epos < sub_len) {
				uint32_t ef = 0, ew = 0;

				if (!pb_r_tag(sub, sub_len, &epos, &ef, &ew))
					return false;
				if (ef == 1u && ew == 5u) {
					if (!pb_r_fixed32(sub, sub_len, &epos, &msg_id))
						return false;
					has_msgid = true;
				} else if (ef == 2u && ew == 1u) {
					if (!pb_r_fixed64(sub, sub_len, &epos, &ts))
						return false;
					has_ts = true;
				} else if (ef == 3u && ew == 2u) {
					if (!pb_r_len_slice(sub, sub_len, &epos, &payload, &payload_len))
						return false;
					has_payload = true;
				} else {
					if (!pb_skip_field(sub, sub_len, &epos, ew))
						return false;
				}
			}
			if (!has_msgid || !has_ts || !has_payload)
				return false;

			if (msg_id == SSC_SUID_MSGID_EVENT) {
				if (!decode_suid_event_payload(payload, payload_len, want_dt,
							       ts, verbose, res))
					return false;
			} else if (msg_id == SSC_STD_MSGID_ERROR_EVENT) {
				uint64_t err_code = 0;

				if (!decode_std_error_event(payload, payload_len, &err_code))
					return false;
				res->got_error_event = true;
				res->error_code = err_code;
				res->event_timestamp = ts;
			} else {
				res->ignored_unrelated_event = true;
				if (verbose) {
					fprintf(stderr, "[info] ignoring unrelated SSC event msg_id=%u ts=%" PRIu64 "\n",
						msg_id, ts);
				}
			}
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return has_suid;
}

/* ---------- Attribute event protobuf decoder ---------- */

static void copy_sanitized_str(char *dst, size_t dst_cap, const uint8_t *src, size_t src_len)
{
	size_t i, n = src_len < (dst_cap - 1u) ? src_len : (dst_cap - 1u);

	for (i = 0; i < n; i++) {
		uint8_t c = src[i];
		dst[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
	}
	dst[n] = '\0';
}

static bool decode_attr_leaf_data(const uint8_t *buf, size_t len, struct ssc_attr_leaf *leaf)
{
	size_t pos = 0;

	memset(leaf, 0, sizeof(*leaf));
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 2u && wtype == 2u) {
			const uint8_t *s = NULL;
			size_t sl = 0;

			if (!pb_r_len_slice(buf, len, &pos, &s, &sl))
				return false;
			leaf->kind = SSC_ATTR_VAL_STR;
			copy_sanitized_str(leaf->str, sizeof(leaf->str), s, sl);
		} else if (fnum == 3u && wtype == 5u) {
			uint32_t raw = 0;

			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			leaf->kind = SSC_ATTR_VAL_FLT;
			memcpy(&leaf->flt, &raw, sizeof(leaf->flt));
		} else if (fnum == 4u && wtype == 1u) {
			/* sfixed64 (wire type 1, tag 0x21) verified from libsnsapi.so */
			uint64_t raw = 0;

			if (!pb_r_fixed64(buf, len, &pos, &raw))
				return false;
			leaf->kind = SSC_ATTR_VAL_SINT;
			memcpy(&leaf->sint, &raw, sizeof(leaf->sint));
		} else if (fnum == 5u && wtype == 0u) {
			uint64_t v = 0;

			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			leaf->kind = SSC_ATTR_VAL_BOOL;
			leaf->boolean = (v != 0);
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

static bool decode_attr_subtype_value(const uint8_t *buf, size_t len, struct ssc_attr_item *item)
{
	size_t pos = 0;

	item->kind = SSC_ATTR_VAL_SUBTYPE;
	item->sub_count = 0;
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;
			struct ssc_attr_leaf leaf;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_attr_leaf_data(sub, sub_len, &leaf))
				return false;
			if (item->sub_count < SSC_MAX_ATTR_SUB_ITEMS)
				item->sub_items[item->sub_count++] = leaf;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

static bool decode_attr_value_data(const uint8_t *buf, size_t len, struct ssc_attr_item *item)
{
	size_t pos = 0;

	memset(item, 0, sizeof(*item));
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_attr_subtype_value(sub, sub_len, item))
				return false;
		} else if (fnum == 2u && wtype == 2u) {
			const uint8_t *s = NULL;
			size_t sl = 0;

			if (!pb_r_len_slice(buf, len, &pos, &s, &sl))
				return false;
			item->kind = SSC_ATTR_VAL_STR;
			copy_sanitized_str(item->str, sizeof(item->str), s, sl);
		} else if (fnum == 3u && wtype == 5u) {
			uint32_t raw = 0;

			if (!pb_r_fixed32(buf, len, &pos, &raw))
				return false;
			item->kind = SSC_ATTR_VAL_FLT;
			memcpy(&item->flt, &raw, sizeof(item->flt));
		} else if (fnum == 4u && wtype == 1u) {
			/* sfixed64 (wire type 1, tag 0x21) verified from libsnsapi.so */
			uint64_t raw = 0;

			if (!pb_r_fixed64(buf, len, &pos, &raw))
				return false;
			item->kind = SSC_ATTR_VAL_SINT;
			memcpy(&item->sint, &raw, sizeof(item->sint));
		} else if (fnum == 5u && wtype == 0u) {
			uint64_t v = 0;

			if (!pb_r_varint(buf, len, &pos, &v))
				return false;
			item->kind = SSC_ATTR_VAL_BOOL;
			item->boolean = (v != 0);
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

static bool decode_attr_value(const uint8_t *buf, size_t len, struct ssc_attr_entry *entry)
{
	size_t pos = 0;

	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;
			struct ssc_attr_item item;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_attr_value_data(sub, sub_len, &item))
				return false;
			if (entry->item_count < SSC_MAX_ATTR_ITEMS)
				entry->items[entry->item_count++] = item;
			else
				entry->truncated_items++;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

static bool decode_std_attr(const uint8_t *buf, size_t len, struct ssc_attr_entry *entry)
{
	size_t pos = 0;
	bool has_id = false, has_val = false;

	memset(entry, 0, sizeof(*entry));
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 0u) {
			uint64_t raw = 0;

			if (!pb_r_varint(buf, len, &pos, &raw))
				return false;
			entry->attr_id = (int32_t)(uint32_t)raw;
			has_id = true;
		} else if (fnum == 2u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_attr_value(sub, sub_len, entry))
				return false;
			has_val = true;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return has_id && has_val;
}

struct decoded_attr_msg {
	bool matched_attr_event;
	bool ignored_unrelated_event;
	bool got_error_event;
	uint64_t error_code;
	uint64_t event_timestamp;
	size_t attr_count;
	size_t truncated_attrs;
	struct ssc_attr_entry attrs[SSC_MAX_ATTRS];
};

static bool decode_attr_event_payload(const uint8_t *buf, size_t len,
				      uint64_t ts, struct decoded_attr_msg *res)
{
	size_t pos = 0;

	res->matched_attr_event = true;
	res->event_timestamp = ts;
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 1u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;
			struct ssc_attr_entry entry;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			if (!decode_std_attr(sub, sub_len, &entry))
				return false;
			if (res->attr_count < SSC_MAX_ATTRS)
				res->attrs[res->attr_count++] = entry;
			else
				res->truncated_attrs++;
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

static bool decode_attr_client_event_msg(const uint8_t *buf, size_t len,
					 const struct ssc_suid *want_suid,
					 bool verbose,
					 struct decoded_attr_msg *res)
{
	size_t pos = 0;
	bool has_suid = false;
	struct ssc_suid src_suid;

	memset(res, 0, sizeof(*res));
	memset(&src_suid, 0, sizeof(src_suid));

	/* First pass: locate src_suid so we can ignore events from other SUIDs */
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
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	if (!has_suid)
		return false;

	if (src_suid.low != want_suid->low || src_suid.high != want_suid->high) {
		res->ignored_unrelated_event = true;
		if (verbose) {
			fprintf(stderr, "[info] ignoring event from unrelated SUID high=0x%016" PRIx64 " low=0x%016" PRIx64 "\n",
				src_suid.high, src_suid.low);
		}
		return true;
	}

	/* Second pass: decode events */
	pos = 0;
	while (pos < len) {
		uint32_t fnum = 0, wtype = 0;

		if (!pb_r_tag(buf, len, &pos, &fnum, &wtype))
			return false;
		if (fnum == 2u && wtype == 2u) {
			const uint8_t *sub = NULL;
			size_t sub_len = 0;
			size_t epos = 0;
			bool has_msgid = false, has_ts = false, has_payload = false;
			uint32_t msg_id = 0;
			uint64_t ts = 0;
			const uint8_t *payload = NULL;
			size_t payload_len = 0;

			if (!pb_r_len_slice(buf, len, &pos, &sub, &sub_len))
				return false;
			while (epos < sub_len) {
				uint32_t ef = 0, ew = 0;

				if (!pb_r_tag(sub, sub_len, &epos, &ef, &ew))
					return false;
				if (ef == 1u && ew == 5u) {
					if (!pb_r_fixed32(sub, sub_len, &epos, &msg_id))
						return false;
					has_msgid = true;
				} else if (ef == 2u && ew == 1u) {
					if (!pb_r_fixed64(sub, sub_len, &epos, &ts))
						return false;
					has_ts = true;
				} else if (ef == 3u && ew == 2u) {
					if (!pb_r_len_slice(sub, sub_len, &epos, &payload, &payload_len))
						return false;
					has_payload = true;
				} else {
					if (!pb_skip_field(sub, sub_len, &epos, ew))
						return false;
				}
			}
			if (!has_msgid || !has_ts || !has_payload)
				return false;

			if (msg_id == SSC_STD_MSGID_ATTR_EVENT) {
				if (!decode_attr_event_payload(payload, payload_len, ts, res))
					return false;
			} else if (msg_id == SSC_STD_MSGID_ERROR_EVENT) {
				uint64_t err_code = 0;

				if (!decode_std_error_event(payload, payload_len, &err_code))
					return false;
				res->got_error_event = true;
				res->error_code = err_code;
				res->event_timestamp = ts;
			} else {
				res->ignored_unrelated_event = true;
				if (verbose) {
					fprintf(stderr, "[info] ignoring unrelated SSC event msg_id=%u ts=%" PRIu64 "\n",
						msg_id, ts);
				}
			}
		} else {
			if (!pb_skip_field(buf, len, &pos, wtype))
				return false;
		}
	}
	return true;
}

/* ---------- QMI encode / decode ---------- */

int ssc_build_qmi_client_req(uint16_t txn_id, const uint8_t *pb, size_t pb_len,
			     uint8_t *out, size_t cap, size_t *out_len)
{
	size_t tlv01_val_len = 2u + pb_len;
	size_t tlv01_total = 3u + tlv01_val_len;
	size_t tlv10_total = 4u;
	size_t msg_len = tlv01_total + tlv10_total;
	size_t total = SSC_QMI_HDR_SIZE + msg_len;
	size_t off = 0;

	if (!pb || !out || !out_len)
		return -EINVAL;
	if (pb_len > SSC_SNS_CLIENT_MAX_PAYLOAD_V01 || total > cap || msg_len > UINT16_MAX)
		return -EMSGSIZE;

	out[0] = SSC_QMI_TYPE_REQUEST;
	put_le16(out + 1, txn_id);
	put_le16(out + 3, SSC_SNS_CLIENT_REQ_V01);
	put_le16(out + 5, (uint16_t)msg_len);
	off = SSC_QMI_HDR_SIZE;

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
	size_t max_payload = (msg_id == SSC_SNS_CLIENT_JUMBO_REPORT_IND_V01)
				     ? SSC_SNS_CLIENT_MAX_JUMBO_PAYLOAD_V01
				     : SSC_SNS_CLIENT_MAX_PAYLOAD_V01;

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

/* ---------- QRTR helpers ---------- */

void ssc_build_qrtr_ctrl(uint8_t out[QRTR_CTRL_PKT_SIZE], uint32_t cmd,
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

static void send_del_lookup_best_effort(struct ssc_disc_transport *tr,
					uint32_t service, uint32_t instance)
{
	struct ssc_qrtr_sockaddr ctrl_dst = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = QRTR_PORT_CTRL,
	};
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];

	ssc_build_qrtr_ctrl(ctrl, SSC_QRTR_CMD_DEL_LOOKUP, service, instance, 0u, 0u);
	(void)tr->send_pkt(tr->ctx, &ctrl_dst, ctrl, sizeof(ctrl));
}

static enum ssc_disc_exit_code discover_sns_client_endpoint(struct ssc_disc_transport *tr,
							    int64_t deadline_ms,
							    struct ssc_service_entry *out_ep,
							    bool *lookup_active)
{
	struct ssc_qrtr_sockaddr ctrl_dst = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = QRTR_PORT_CTRL,
	};
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];
	uint8_t rx[512];
	int rc;

	*lookup_active = false;
	ssc_build_qrtr_ctrl(ctrl, SSC_QRTR_CMD_NEW_LOOKUP,
			    SSC_SNS_CLIENT_SVC_ID, SSC_SNS_CLIENT_SVC_VER, 0u, 0u);
	rc = tr->send_pkt(tr->ctx, &ctrl_dst, ctrl, sizeof(ctrl));
	if (rc < 0)
		return SSC_DISC_EXIT_TRANSPORT;
	*lookup_active = true;

	for (;;) {
		struct ssc_qrtr_sockaddr src;
		int rem = calc_remaining_ms(deadline_ms, tr->now_ms(tr->ctx));
		ssize_t n;

		if (rem <= 0)
			return SSC_DISC_EXIT_NO_SERVICE;
		n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0)
			return SSC_DISC_EXIT_TRANSPORT;
		if (n == 0)
			return SSC_DISC_EXIT_NO_SERVICE;
		if (src.sq_port != QRTR_PORT_CTRL)
			continue;
		if ((size_t)n < QRTR_CTRL_PKT_SIZE)
			return SSC_DISC_EXIT_PARSE_ERROR;

		uint32_t cmd = get_le32(rx + 0);
		uint32_t svc = get_le32(rx + 4);
		uint32_t inst = get_le32(rx + 8);
		uint32_t node = get_le32(rx + 12);
		uint32_t port = get_le32(rx + 16);

		if (cmd == SSC_QRTR_CMD_NEW_SERVER) {
			if (svc == 0 && inst == 0 && node == 0 && port == 0)
				return SSC_DISC_EXIT_NO_SERVICE;
			if (svc == SSC_SNS_CLIENT_SVC_ID && (inst & 0xffu) == SSC_SNS_CLIENT_SVC_VER) {
				out_ep->service = svc;
				out_ep->raw_instance = inst;
				out_ep->version = inst & 0xffu;
				out_ep->instance = inst >> 8;
				out_ep->node = node;
				out_ep->port = port;
				return SSC_DISC_EXIT_OK;
			}
		}
	}
}

/* ---------- High-level operations ---------- */

enum ssc_disc_exit_code ssc_disc_list_services(struct ssc_disc_transport *tr,
					       int timeout_ms,
					       struct ssc_service_entry *out_entries,
					       size_t max_entries,
					       size_t *out_count)
{
	struct ssc_qrtr_sockaddr ctrl_dst = {
		.sq_family = AF_QIPCRTR,
		.sq_node = tr->local_node,
		.sq_port = QRTR_PORT_CTRL,
	};
	uint8_t ctrl[QRTR_CTRL_PKT_SIZE];
	uint8_t rx[512];
	int64_t deadline = tr->now_ms(tr->ctx) + timeout_ms;
	enum ssc_disc_exit_code exit_rc = SSC_DISC_EXIT_OK;
	size_t count = 0;

	if (!tr || !out_count)
		return SSC_DISC_EXIT_USAGE;
	*out_count = 0;

	ssc_build_qrtr_ctrl(ctrl, SSC_QRTR_CMD_NEW_LOOKUP, 0u, 0u, 0u, 0u);
	if (tr->send_pkt(tr->ctx, &ctrl_dst, ctrl, sizeof(ctrl)) < 0)
		return SSC_DISC_EXIT_TRANSPORT;

	for (;;) {
		struct ssc_qrtr_sockaddr src;
		int rem = calc_remaining_ms(deadline, tr->now_ms(tr->ctx));
		ssize_t n;

		if (rem <= 0) {
			exit_rc = (count > 0) ? SSC_DISC_EXIT_OK : SSC_DISC_EXIT_TIMEOUT;
			break;
		}
		n = tr->recv_pkt(tr->ctx, &src, rx, sizeof(rx), rem);
		if (n < 0) {
			exit_rc = SSC_DISC_EXIT_TRANSPORT;
			break;
		}
		if (n == 0) {
			exit_rc = (count > 0) ? SSC_DISC_EXIT_OK : SSC_DISC_EXIT_TIMEOUT;
			break;
		}
		if (src.sq_port != QRTR_PORT_CTRL)
			continue;
		if ((size_t)n < QRTR_CTRL_PKT_SIZE) {
			exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
			break;
		}
		uint32_t cmd = get_le32(rx + 0);
		uint32_t svc = get_le32(rx + 4);
		uint32_t inst = get_le32(rx + 8);
		uint32_t node = get_le32(rx + 12);
		uint32_t port = get_le32(rx + 16);

		if (cmd == SSC_QRTR_CMD_NEW_SERVER) {
			if (svc == 0 && inst == 0 && node == 0 && port == 0) {
				exit_rc = SSC_DISC_EXIT_OK;
				break;
			}
			if (out_entries && count < max_entries) {
				out_entries[count].service = svc;
				out_entries[count].raw_instance = inst;
				out_entries[count].version = inst & 0xffu;
				out_entries[count].instance = inst >> 8;
				out_entries[count].node = node;
				out_entries[count].port = port;
			}
			count++;
		}
	}

	send_del_lookup_best_effort(tr, 0u, 0u);
	*out_count = count;
	return exit_rc;
}

enum ssc_disc_exit_code ssc_disc_lookup_suid(struct ssc_disc_transport *tr,
					     const struct ssc_lookup_opts *opts,
					     struct ssc_lookup_result *res)
{
	uint8_t pb_buf[SSC_SNS_CLIENT_MAX_PAYLOAD_V01];
	uint8_t qmi_req[SSC_SNS_CLIENT_MAX_PAYLOAD_V01 + 64u];
	uint8_t *rx_buf = NULL;
	size_t pb_len = 0, qmi_req_len = 0;
	int64_t start_ms, first_deadline_ms, window_deadline_ms;
	bool lookup_active = false;
	const uint16_t txn_id = 1u;
	struct ssc_qrtr_sockaddr svc_dst;
	enum ssc_disc_exit_code exit_rc = SSC_DISC_EXIT_TIMEOUT;

	if (!tr || !opts || !opts->datatype || !res)
		return SSC_DISC_EXIT_USAGE;
	memset(res, 0, sizeof(*res));
	res->rc = SSC_DISC_EXIT_USAGE;

	if (ssc_encode_suid_req_pb(opts->datatype, opts->register_updates, opts->default_only,
				   pb_buf, sizeof(pb_buf), &pb_len) < 0)
		return (res->rc = SSC_DISC_EXIT_USAGE);
	if (ssc_build_qmi_client_req(txn_id, pb_buf, pb_len,
				     qmi_req, sizeof(qmi_req), &qmi_req_len) < 0)
		return (res->rc = SSC_DISC_EXIT_USAGE);

	rx_buf = malloc(SSC_RECV_BUF_SIZE);
	if (!rx_buf)
		return (res->rc = SSC_DISC_EXIT_TRANSPORT);

	start_ms = tr->now_ms(tr->ctx);
	first_deadline_ms = start_ms + opts->timeout_ms;
	window_deadline_ms = start_ms + (opts->register_updates ? opts->wait_ms : 0);

	exit_rc = discover_sns_client_endpoint(tr, first_deadline_ms,
					       &res->endpoint, &lookup_active);
	if (exit_rc != SSC_DISC_EXIT_OK)
		goto out;
	res->has_endpoint = true;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = res->endpoint.node;
	svc_dst.sq_port = res->endpoint.port;

	if (tr->send_pkt(tr->ctx, &svc_dst, qmi_req, qmi_req_len) < 0) {
		exit_rc = SSC_DISC_EXIT_TRANSPORT;
		goto out;
	}

	/*
	 * Event loop:
	 *  - Before first SUID event: wait up to first_deadline_ms (or window_deadline_ms
	 *    if register_updates && wait_ms > timeout_ms after RESP is received).
	 *  - Never treat QMI_RESP ACK as a discovery result.
	 *  - After first SUID event:
	 *      * if !register_updates: return immediately (OK if count>0, EMPTY_LIST if 0).
	 *      * if register_updates: stay until window_deadline_ms recording all subsequent
	 *        events with monotonic timestamps, then exit cleanly based on latest event.
	 */
	for (;;) {
		struct ssc_qrtr_sockaddr src;
		int64_t now = tr->now_ms(tr->ctx);
		int64_t cur_deadline;
		int rem;
		ssize_t n;

		if (res->event_count > 0) {
			if (!opts->register_updates || now >= window_deadline_ms) {
				size_t last_idx = res->event_count - 1u;
				if (last_idx >= SSC_MAX_EVENT_RECORDS)
					last_idx = SSC_MAX_EVENT_RECORDS - 1u;
				exit_rc = (res->events[last_idx].suid_count > 0)
						  ? SSC_DISC_EXIT_OK
						  : SSC_DISC_EXIT_EMPTY_LIST;
				break;
			}
			cur_deadline = window_deadline_ms;
		} else {
			cur_deadline = first_deadline_ms;
			if (res->got_qmi_resp && opts->register_updates &&
			    window_deadline_ms > cur_deadline)
				cur_deadline = window_deadline_ms;
		}

		rem = calc_remaining_ms(cur_deadline, now);
		if (rem <= 0) {
			if (res->event_count > 0) {
				size_t last_idx = res->event_count - 1u;
				if (last_idx >= SSC_MAX_EVENT_RECORDS)
					last_idx = SSC_MAX_EVENT_RECORDS - 1u;
				exit_rc = (res->events[last_idx].suid_count > 0)
						  ? SSC_DISC_EXIT_OK
						  : SSC_DISC_EXIT_EMPTY_LIST;
			} else {
				exit_rc = SSC_DISC_EXIT_TIMEOUT;
			}
			break;
		}

		n = tr->recv_pkt(tr->ctx, &src, rx_buf, SSC_RECV_BUF_SIZE, rem);
		if (n < 0) {
			exit_rc = SSC_DISC_EXIT_TRANSPORT;
			break;
		}
		if (n == 0) {
			if (res->event_count > 0) {
				size_t last_idx = res->event_count - 1u;
				if (last_idx >= SSC_MAX_EVENT_RECORDS)
					last_idx = SSC_MAX_EVENT_RECORDS - 1u;
				exit_rc = (res->events[last_idx].suid_count > 0)
						  ? SSC_DISC_EXIT_OK
						  : SSC_DISC_EXIT_EMPTY_LIST;
			} else {
				exit_rc = SSC_DISC_EXIT_TIMEOUT;
			}
			break;
		}

		/* Handle QRTR control messages (service disappearance) */
		if (src.sq_port == QRTR_PORT_CTRL) {
			if ((size_t)n >= QRTR_CTRL_PKT_SIZE) {
				uint32_t cmd = get_le32(rx_buf + 0);
				uint32_t node = get_le32(rx_buf + 12);
				uint32_t port = get_le32(rx_buf + 16);

				if (cmd == SSC_QRTR_CMD_DEL_SERVER &&
				    node == res->endpoint.node && port == res->endpoint.port) {
					res->del_server_seen = true;
					exit_rc = SSC_DISC_EXIT_NO_SERVICE;
					break;
				}
			}
			res->ignored_packets++;
			continue;
		}

		/* Ignore packets from unrelated QRTR endpoints */
		if (src.sq_node != res->endpoint.node || src.sq_port != res->endpoint.port) {
			res->ignored_packets++;
			continue;
		}

		if ((size_t)n < SSC_QMI_HDR_SIZE) {
			exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
			break;
		}

		uint8_t qmi_type = rx_buf[0];
		uint16_t rx_txn = get_le16(rx_buf + 1);
		uint16_t msg_id = get_le16(rx_buf + 3);
		uint16_t msg_len = get_le16(rx_buf + 5);

		if ((size_t)SSC_QMI_HDR_SIZE + (size_t)msg_len != (size_t)n) {
			exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
			break;
		}

		if (qmi_type == SSC_QMI_TYPE_RESPONSE) {
			struct qmi_sns_resp qresp;

			if (msg_id != SSC_SNS_CLIENT_RESP_V01 || rx_txn != txn_id) {
				res->ignored_packets++;
				continue;
			}
			if (!parse_qmi_sns_resp(rx_buf + SSC_QMI_HDR_SIZE, msg_len, &qresp)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			res->got_qmi_resp = true;
			res->qmi_result = qresp.qmi_result;
			res->qmi_error = qresp.qmi_error;
			res->has_client_id = qresp.has_client_id;
			res->client_id = qresp.client_id;
			res->has_sns_result = qresp.has_sns_result;
			res->sns_result = qresp.sns_result;

			if (qresp.qmi_result != 0 || (qresp.has_sns_result && qresp.sns_result != 0)) {
				exit_rc = SSC_DISC_EXIT_REMOTE_REJECT;
				break;
			}
			/* Explicitly continue waiting for SUID event; never treat ACK as result */
			continue;
		}

		if (qmi_type == SSC_QMI_TYPE_INDICATION &&
		    (msg_id == SSC_SNS_CLIENT_REPORT_IND_V01 ||
		     msg_id == SSC_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_sns_ind qind;
			struct decoded_suid_msg dec;

			if (!parse_qmi_sns_ind(msg_id, rx_buf + SSC_QMI_HDR_SIZE, msg_len, &qind)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			if (res->has_client_id && qind.client_id != res->client_id) {
				res->ignored_packets++;
				continue;
			}
			if (!decode_suid_client_event_msg(qind.payload, qind.payload_len,
							  opts->datatype, opts->verbose, &dec)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			if (dec.got_error_event) {
				res->got_error_event = true;
				res->error_code = dec.error_code;
				exit_rc = SSC_DISC_EXIT_REMOTE_REJECT;
				break;
			}
			if (dec.matched_suid_event) {
				int64_t ev_elapsed = tr->now_ms(tr->ctx) - start_ms;

				if (res->event_count < SSC_MAX_EVENT_RECORDS) {
					struct ssc_suid_event_record *rec =
						&res->events[res->event_count];
					rec->seq = (uint32_t)(res->event_count + 1u);
					rec->elapsed_ms = ev_elapsed;
					rec->dsp_timestamp = dec.event_timestamp;
					rec->suid_count = dec.suid_count;
					if (dec.suid_count > 0) {
						memcpy(rec->suids, dec.suids,
						       dec.suid_count * sizeof(rec->suids[0]));
					}
					res->event_count++;
				} else {
					res->dropped_events++;
				}

				if (!opts->register_updates) {
					exit_rc = (dec.suid_count > 0)
							  ? SSC_DISC_EXIT_OK
							  : SSC_DISC_EXIT_EMPTY_LIST;
					break;
				}
			} else if (dec.ignored_unrelated_event) {
				res->ignored_packets++;
			}
			continue;
		}

		res->ignored_packets++;
	}

out:
	if (lookup_active)
		send_del_lookup_best_effort(tr, SSC_SNS_CLIENT_SVC_ID, SSC_SNS_CLIENT_SVC_VER);
	free(rx_buf);
	res->total_elapsed_ms = tr->now_ms(tr->ctx) - start_ms;
	res->rc = exit_rc;
	return exit_rc;
}

enum ssc_disc_exit_code ssc_disc_query_attrs(struct ssc_disc_transport *tr,
					     const struct ssc_suid *target_suid,
					     int timeout_ms,
					     bool verbose,
					     struct ssc_attr_result *res)
{
	uint8_t pb_buf[SSC_SNS_CLIENT_MAX_PAYLOAD_V01];
	uint8_t qmi_req[SSC_SNS_CLIENT_MAX_PAYLOAD_V01 + 64u];
	uint8_t *rx_buf = NULL;
	size_t pb_len = 0, qmi_req_len = 0;
	int64_t start_ms, deadline_ms;
	bool lookup_active = false;
	const uint16_t txn_id = 1u;
	struct ssc_qrtr_sockaddr svc_dst;
	enum ssc_disc_exit_code exit_rc = SSC_DISC_EXIT_TIMEOUT;

	if (!tr || !target_suid || !res)
		return SSC_DISC_EXIT_USAGE;
	memset(res, 0, sizeof(*res));
	res->target_suid = *target_suid;
	res->rc = SSC_DISC_EXIT_USAGE;

	if (ssc_encode_attr_req_pb(target_suid, pb_buf, sizeof(pb_buf), &pb_len) < 0)
		return (res->rc = SSC_DISC_EXIT_USAGE);
	if (ssc_build_qmi_client_req(txn_id, pb_buf, pb_len,
				     qmi_req, sizeof(qmi_req), &qmi_req_len) < 0)
		return (res->rc = SSC_DISC_EXIT_USAGE);

	rx_buf = malloc(SSC_RECV_BUF_SIZE);
	if (!rx_buf)
		return (res->rc = SSC_DISC_EXIT_TRANSPORT);

	start_ms = tr->now_ms(tr->ctx);
	deadline_ms = start_ms + timeout_ms;

	exit_rc = discover_sns_client_endpoint(tr, deadline_ms, &res->endpoint, &lookup_active);
	if (exit_rc != SSC_DISC_EXIT_OK)
		goto out;
	res->has_endpoint = true;

	memset(&svc_dst, 0, sizeof(svc_dst));
	svc_dst.sq_family = AF_QIPCRTR;
	svc_dst.sq_node = res->endpoint.node;
	svc_dst.sq_port = res->endpoint.port;

	if (tr->send_pkt(tr->ctx, &svc_dst, qmi_req, qmi_req_len) < 0) {
		exit_rc = SSC_DISC_EXIT_TRANSPORT;
		goto out;
	}

	for (;;) {
		struct ssc_qrtr_sockaddr src;
		int rem = calc_remaining_ms(deadline_ms, tr->now_ms(tr->ctx));
		ssize_t n;

		if (rem <= 0) {
			exit_rc = SSC_DISC_EXIT_TIMEOUT;
			break;
		}
		n = tr->recv_pkt(tr->ctx, &src, rx_buf, SSC_RECV_BUF_SIZE, rem);
		if (n < 0) {
			exit_rc = SSC_DISC_EXIT_TRANSPORT;
			break;
		}
		if (n == 0) {
			exit_rc = SSC_DISC_EXIT_TIMEOUT;
			break;
		}

		if (src.sq_port == QRTR_PORT_CTRL) {
			if ((size_t)n >= QRTR_CTRL_PKT_SIZE) {
				uint32_t cmd = get_le32(rx_buf + 0);
				uint32_t node = get_le32(rx_buf + 12);
				uint32_t port = get_le32(rx_buf + 16);

				if (cmd == SSC_QRTR_CMD_DEL_SERVER &&
				    node == res->endpoint.node && port == res->endpoint.port) {
					res->del_server_seen = true;
					exit_rc = SSC_DISC_EXIT_NO_SERVICE;
					break;
				}
			}
			res->ignored_packets++;
			continue;
		}

		if (src.sq_node != res->endpoint.node || src.sq_port != res->endpoint.port) {
			res->ignored_packets++;
			continue;
		}

		if ((size_t)n < SSC_QMI_HDR_SIZE) {
			exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
			break;
		}

		uint8_t qmi_type = rx_buf[0];
		uint16_t rx_txn = get_le16(rx_buf + 1);
		uint16_t msg_id = get_le16(rx_buf + 3);
		uint16_t msg_len = get_le16(rx_buf + 5);

		if ((size_t)SSC_QMI_HDR_SIZE + (size_t)msg_len != (size_t)n) {
			exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
			break;
		}

		if (qmi_type == SSC_QMI_TYPE_RESPONSE) {
			struct qmi_sns_resp qresp;

			if (msg_id != SSC_SNS_CLIENT_RESP_V01 || rx_txn != txn_id) {
				res->ignored_packets++;
				continue;
			}
			if (!parse_qmi_sns_resp(rx_buf + SSC_QMI_HDR_SIZE, msg_len, &qresp)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			res->got_qmi_resp = true;
			res->qmi_result = qresp.qmi_result;
			res->qmi_error = qresp.qmi_error;
			res->has_client_id = qresp.has_client_id;
			res->client_id = qresp.client_id;
			res->has_sns_result = qresp.has_sns_result;
			res->sns_result = qresp.sns_result;

			if (qresp.qmi_result != 0 || (qresp.has_sns_result && qresp.sns_result != 0)) {
				exit_rc = SSC_DISC_EXIT_REMOTE_REJECT;
				break;
			}
			continue;
		}

		if (qmi_type == SSC_QMI_TYPE_INDICATION &&
		    (msg_id == SSC_SNS_CLIENT_REPORT_IND_V01 ||
		     msg_id == SSC_SNS_CLIENT_JUMBO_REPORT_IND_V01)) {
			struct qmi_sns_ind qind;
			struct decoded_attr_msg dec;

			if (!parse_qmi_sns_ind(msg_id, rx_buf + SSC_QMI_HDR_SIZE, msg_len, &qind)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			if (res->has_client_id && qind.client_id != res->client_id) {
				res->ignored_packets++;
				continue;
			}
			if (!decode_attr_client_event_msg(qind.payload, qind.payload_len,
							  target_suid, verbose, &dec)) {
				exit_rc = SSC_DISC_EXIT_PARSE_ERROR;
				break;
			}
			if (dec.got_error_event) {
				res->got_error_event = true;
				res->error_code = dec.error_code;
				exit_rc = SSC_DISC_EXIT_REMOTE_REJECT;
				break;
			}
			if (dec.matched_attr_event) {
				res->dsp_timestamp = dec.event_timestamp;
				res->attr_count = dec.attr_count;
				res->truncated_attrs = dec.truncated_attrs;
				if (dec.attr_count > 0) {
					memcpy(res->attrs, dec.attrs,
					       dec.attr_count * sizeof(res->attrs[0]));
				}
				exit_rc = (dec.attr_count > 0)
						  ? SSC_DISC_EXIT_OK
						  : SSC_DISC_EXIT_EMPTY_LIST;
				break;
			}
			if (dec.ignored_unrelated_event)
				res->ignored_packets++;
			continue;
		}

		res->ignored_packets++;
	}

out:
	if (lookup_active)
		send_del_lookup_best_effort(tr, SSC_SNS_CLIENT_SVC_ID, SSC_SNS_CLIENT_SVC_VER);
	free(rx_buf);
	res->total_elapsed_ms = tr->now_ms(tr->ctx) - start_ms;
	res->rc = exit_rc;
	return exit_rc;
}

/* ---------- Real Linux AF_QIPCRTR transport ---------- */

struct qrtr_fd_ctx {
	int fd;
};

static int qrtr_fd_send(void *vctx, const struct ssc_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len)
{
	struct qrtr_fd_ctx *ctx = vctx;
	ssize_t n;

	n = sendto(ctx->fd, buf, len, 0,
		   (const struct sockaddr *)dst, sizeof(*dst));
	if (n < 0)
		return -errno;
	if ((size_t)n != len)
		return -EIO;
	return 0;
}

static ssize_t qrtr_fd_recv(void *vctx, struct ssc_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms)
{
	struct qrtr_fd_ctx *ctx = vctx;
	struct pollfd pfd;
	socklen_t slen = sizeof(*src);
	int prc;
	ssize_t n;

	pfd.fd = ctx->fd;
	pfd.events = POLLIN;
	pfd.revents = 0;

	do {
		prc = poll(&pfd, 1, timeout_ms);
	} while (prc < 0 && errno == EINTR);

	if (prc < 0)
		return -errno;
	if (prc == 0)
		return 0;

	memset(src, 0, sizeof(*src));
	do {
		n = recvfrom(ctx->fd, buf, cap, 0,
			     (struct sockaddr *)src, &slen);
	} while (n < 0 && errno == EINTR);

	if (n < 0)
		return -errno;
	return n;
}

static int64_t qrtr_fd_now_ms(void *vctx)
{
	struct timespec ts;

	(void)vctx;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void qrtr_fd_close(void *vctx)
{
	struct qrtr_fd_ctx *ctx = vctx;

	if (!ctx)
		return;
	if (ctx->fd >= 0) {
		close(ctx->fd);
		ctx->fd = -1;
	}
	free(ctx);
}

int ssc_disc_open_qrtr(struct ssc_disc_transport *tr, int *out_fd)
{
	struct qrtr_fd_ctx *ctx;
	struct ssc_qrtr_sockaddr self;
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

	ctx = malloc(sizeof(*ctx));
	if (!ctx) {
		close(fd);
		return -ENOMEM;
	}
	ctx->fd = fd;

	tr->ctx = ctx;
	tr->local_node = self.sq_node;
	tr->local_port = self.sq_port;
	tr->send_pkt = qrtr_fd_send;
	tr->recv_pkt = qrtr_fd_recv;
	tr->now_ms = qrtr_fd_now_ms;
	tr->close_fn = qrtr_fd_close;

	if (out_fd)
		*out_fd = fd;
	return 0;
}

void ssc_disc_close_transport(struct ssc_disc_transport *tr)
{
	if (!tr)
		return;
	if (tr->close_fn)
		tr->close_fn(tr->ctx);
	memset(tr, 0, sizeof(*tr));
}

/* ---------- Formatting helper ---------- */

static void append_fmt(char *buf, size_t cap, size_t *off, const char *s)
{
	size_t n;

	if (*off >= cap - 1u)
		return;
	n = strlen(s);
	if (n > (cap - 1u - *off))
		n = cap - 1u - *off;
	memcpy(buf + *off, s, n);
	*off += n;
	buf[*off] = '\0';
}

static void format_leaf(int32_t attr_id, const struct ssc_attr_leaf *leaf,
			char *buf, size_t cap, size_t *off)
{
	char tmp[224];

	switch (leaf->kind) {
	case SSC_ATTR_VAL_STR:
		snprintf(tmp, sizeof(tmp), "\"%s\"", leaf->str);
		break;
	case SSC_ATTR_VAL_FLT:
		snprintf(tmp, sizeof(tmp), "%.6g", (double)leaf->flt);
		break;
	case SSC_ATTR_VAL_SINT:
		if (attr_id == 16) {
			snprintf(tmp, sizeof(tmp), "%" PRId64 "(%s)",
				 leaf->sint, ssc_stream_type_name(leaf->sint));
		} else if (attr_id == 19) {
			snprintf(tmp, sizeof(tmp), "%" PRId64 "(%s)",
				 leaf->sint, ssc_rigid_body_name(leaf->sint));
		} else {
			snprintf(tmp, sizeof(tmp), "%" PRId64, leaf->sint);
		}
		break;
	case SSC_ATTR_VAL_BOOL:
		snprintf(tmp, sizeof(tmp), "%s", leaf->boolean ? "true" : "false");
		break;
	default:
		snprintf(tmp, sizeof(tmp), "<empty>");
		break;
	}
	append_fmt(buf, cap, off, tmp);
}

void ssc_format_attr_entry(const struct ssc_attr_entry *attr, char *buf, size_t cap)
{
	size_t off = 0, i;

	if (!attr || !buf || cap == 0)
		return;
	buf[0] = '\0';

	for (i = 0; i < attr->item_count; i++) {
		const struct ssc_attr_item *it = &attr->items[i];
		struct ssc_attr_leaf tmp_leaf;

		if (i > 0)
			append_fmt(buf, cap, &off, ", ");
		if (it->kind == SSC_ATTR_VAL_SUBTYPE) {
			size_t j;

			append_fmt(buf, cap, &off, "[");
			for (j = 0; j < it->sub_count; j++) {
				if (j > 0)
					append_fmt(buf, cap, &off, ", ");
				format_leaf(-1, &it->sub_items[j], buf, cap, &off);
			}
			append_fmt(buf, cap, &off, "]");
		} else {
			memset(&tmp_leaf, 0, sizeof(tmp_leaf));
			tmp_leaf.kind = it->kind;
			memcpy(tmp_leaf.str, it->str, sizeof(tmp_leaf.str));
			tmp_leaf.flt = it->flt;
			tmp_leaf.sint = it->sint;
			tmp_leaf.boolean = it->boolean;
			format_leaf(attr->attr_id, &tmp_leaf, buf, cap, &off);
		}
	}
	if (attr->truncated_items > 0) {
		char more[48];
		snprintf(more, sizeof(more), " ...(+%zu)", attr->truncated_items);
		append_fmt(buf, cap, &off, more);
	}
}
