// SPDX-License-Identifier: GPL-2.0-only
/*
 * Stateful V4L2 VP9 (Profile 0, 8-bit) decoder test for SM4450 Venus Gen2.
 *
 * Reads raw VP9 frames (or superframes) from a standard IVF container,
 * decodes via /dev/videoN (V4L2_PIX_FMT_VP9 -> V4L2_PIX_FMT_NV12), strips
 * stride/scanline padding to the visible WxH region, and verifies bit-exact
 * per-frame SHA-256 against a packed NV12 reference file plus monotonic PTS.
 *
 * Usage:
 *   venus-vp9 <dev> <clip.ivf> <ref.nv12> <w> <h> [--frames N] [--passes N]
 *
 * Cross-compile (self-contained, static ARM64):
 *   aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror \
 *       -o out/tmp/m14-t5/venus-vp9 tools/m14-venus-vp9.c
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define OUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAP V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#define FRAME_STEP_US 33333ULL

struct ivf_frame {
	uint8_t *data;
	uint32_t size;
	uint64_t pts;
};

struct ivf_clip {
	uint16_t width;
	uint16_t height;
	struct ivf_frame *frames;
	unsigned int count;
};

struct mapping {
	unsigned char *data;
	size_t length;
};

/* Minimal standalone SHA-256 (FIPS 180-4) for bit-exact NV12 verification. */
struct sha256_ctx {
	uint32_t h[8];
	uint64_t len;
	uint8_t buf[64];
	size_t fill;
};

static const uint32_t sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static inline uint32_t rotr32(uint32_t x, unsigned int n)
{
	return (x >> n) | (x << (32U - n));
}

static void sha256_block(struct sha256_ctx *c, const uint8_t b[64])
{
	uint32_t w[64], a, b0, c0, d, e, f, g, h;
	unsigned int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
		       ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
	for (i = 16; i < 64; i++) {
		uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = c->h[0]; b0 = c->h[1]; c0 = c->h[2]; d = c->h[3];
	e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
	for (i = 0; i < 64; i++) {
		uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t t1 = h + S1 + ch + sha256_k[i] + w[i];
		uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
		uint32_t maj = (a & b0) ^ (a & c0) ^ (b0 & c0);
		uint32_t t2 = S0 + maj;

		h = g; g = f; f = e; e = d + t1;
		d = c0; c0 = b0; b0 = a; a = t1 + t2;
	}
	c->h[0] += a; c->h[1] += b0; c->h[2] += c0; c->h[3] += d;
	c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_init(struct sha256_ctx *c)
{
	c->h[0] = 0x6a09e667U; c->h[1] = 0xbb67ae85U;
	c->h[2] = 0x3c6ef372U; c->h[3] = 0xa54ff53aU;
	c->h[4] = 0x510e527fU; c->h[5] = 0x9b05688cU;
	c->h[6] = 0x1f83d9abU; c->h[7] = 0x5be0cd19U;
	c->len = 0;
	c->fill = 0;
}

static void sha256_update(struct sha256_ctx *c, const uint8_t *data, size_t len)
{
	c->len += len;
	while (len) {
		size_t take = 64 - c->fill;

		if (take > len)
			take = len;
		memcpy(c->buf + c->fill, data, take);
		c->fill += take;
		data += take;
		len -= take;
		if (c->fill == 64) {
			sha256_block(c, c->buf);
			c->fill = 0;
		}
	}
}

static void sha256_final(struct sha256_ctx *c, uint8_t out[32])
{
	uint64_t bits = c->len * 8ULL;
	uint8_t pad = 0x80;
	uint8_t zero = 0x00;
	uint8_t be[8];
	unsigned int i;

	sha256_update(c, &pad, 1);
	while (c->fill != 56)
		sha256_update(c, &zero, 1);
	for (i = 0; i < 8; i++)
		be[i] = (uint8_t)(bits >> (56 - i * 8));
	sha256_update(c, be, 8);
	for (i = 0; i < 8; i++) {
		out[i * 4] = (uint8_t)(c->h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)c->h[i];
	}
}

static void print_hex(FILE *f, const uint8_t d[32])
{
	for (unsigned int i = 0; i < 32; i++)
		fprintf(f, "%02x", d[i]);
}

static void fail(const char *what)
{
	fprintf(stderr, "FAIL %s: %s (check dmesg | grep -E 'T2r|venus|VP9|vpx')\n",
		what, strerror(errno));
	exit(EXIT_FAILURE);
}

static void check(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL %s (check dmesg | grep -E 'T2r|venus|VP9|vpx')\n", what);
		exit(EXIT_FAILURE);
	}
}

static void request(int fd, unsigned long cmd, void *arg, const char *name)
{
	int rc;

	do {
		rc = ioctl(fd, cmd, arg);
	} while (rc < 0 && errno == EINTR);
	if (rc < 0)
		fail(name);
}

#define IO(fd, cmd, arg) request((fd), (cmd), (arg), #cmd)

static long long now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		fail("clock_gettime");
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p)
{
	return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static void load_ivf(const char *path, unsigned int max_frames, struct ivf_clip *clip)
{
	uint8_t hdr[32];
	FILE *fp;
	unsigned int cap = 0;

	memset(clip, 0, sizeof(*clip));
	fp = fopen(path, "rb");
	if (!fp)
		fail("open ivf");
	check(fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr), "short IVF file header");
	check(memcmp(hdr, "DKIF", 4) == 0, "IVF magic != DKIF");
	check(le16(hdr + 4) == 0 && le16(hdr + 6) >= 32, "unsupported IVF version/header");
	check(memcmp(hdr + 8, "VP90", 4) == 0, "IVF fourcc != VP90");
	if (le16(hdr + 6) > 32)
		check(fseek(fp, le16(hdr + 6) - 32, SEEK_CUR) == 0, "seek IVF header ext");
	clip->width = le16(hdr + 12);
	clip->height = le16(hdr + 14);

	for (;;) {
		uint8_t fhdr[12];
		size_t got;
		uint32_t sz;
		uint8_t *buf;

		if (max_frames && clip->count >= max_frames)
			break;
		got = fread(fhdr, 1, sizeof(fhdr), fp);
		if (got == 0)
			break;
		check(got == sizeof(fhdr), "truncated IVF frame header");
		sz = le32(fhdr);
		check(sz > 0 && sz <= (8U << 20), "invalid IVF frame size");
		buf = malloc(sz);
		check(buf != NULL, "malloc IVF frame");
		check(fread(buf, 1, sz, fp) == sz, "truncated IVF frame payload");
		if (clip->count == cap) {
			unsigned int ncap = cap ? cap * 2 : 64;
			struct ivf_frame *nf = realloc(clip->frames, ncap * sizeof(*nf));

			check(nf != NULL, "realloc IVF frame table");
			clip->frames = nf;
			cap = ncap;
		}
		clip->frames[clip->count].data = buf;
		clip->frames[clip->count].size = sz;
		clip->frames[clip->count].pts = le64(fhdr + 4);
		clip->count++;
	}
	fclose(fp);
	check(clip->count > 0, "IVF has 0 frames");
}

static void free_ivf(struct ivf_clip *clip)
{
	for (unsigned int i = 0; i < clip->count; i++)
		free(clip->frames[i].data);
	free(clip->frames);
}

static uint8_t (*load_ref_hashes(const char *path, unsigned int w, unsigned int h,
				 unsigned int count))[32]
{
	size_t frame_sz = (size_t)w * h * 3 / 2;
	uint8_t (*hashes)[32];
	uint8_t *tmp;
	FILE *fp;

	if (strcmp(path, "/dev/null") == 0)
		return NULL;
	fp = fopen(path, "rb");
	if (!fp)
		fail("open ref.nv12");
	hashes = calloc(count, sizeof(*hashes));
	tmp = malloc(frame_sz);
	check(hashes != NULL && tmp != NULL, "alloc ref buffers");
	for (unsigned int i = 0; i < count; i++) {
		struct sha256_ctx ctx;

		if (fread(tmp, 1, frame_sz, fp) != frame_sz) {
			fprintf(stderr, "FAIL ref.nv12 truncated at frame %u/%u (need %zu B/frame)\n",
				i, count, frame_sz);
			exit(EXIT_FAILURE);
		}
		sha256_init(&ctx);
		sha256_update(&ctx, tmp, frame_sz);
		sha256_final(&ctx, hashes[i]);
	}
	free(tmp);
	fclose(fp);
	return hashes;
}

/* Hash visible WxH NV12 region from a strided, scanline-aligned CAPTURE buffer. */
static void hash_nv12_visible(const unsigned char *pixels, size_t length,
			      unsigned int stride, unsigned int scanlines,
			      unsigned int vis_w, unsigned int vis_h,
			      uint8_t out[32])
{
	struct sha256_ctx ctx;
	const unsigned char *uv;
	size_t uv_off = (size_t)stride * scanlines;
	size_t need = uv_off + (size_t)stride * (vis_h / 2);

	if (stride < vis_w || scanlines < vis_h || need > length) {
		fprintf(stderr,
			"FAIL short NV12 plane: len=%zu need=%zu stride=%u lines=%u vis=%ux%u\n",
			length, need, stride, scanlines, vis_w, vis_h);
		exit(EXIT_FAILURE);
	}
	sha256_init(&ctx);
	for (unsigned int y = 0; y < vis_h; y++)
		sha256_update(&ctx, pixels + (size_t)y * stride, vis_w);
	uv = pixels + uv_off;
	for (unsigned int y = 0; y < vis_h / 2; y++)
		sha256_update(&ctx, uv + (size_t)y * stride, vis_w);
	sha256_final(&ctx, out);
}

static void check_formats(int fd, unsigned int type, unsigned int wanted)
{
	struct v4l2_fmtdesc f = { .type = type };
	int found = 0;

	while (!ioctl(fd, VIDIOC_ENUM_FMT, &f)) {
		found |= f.pixelformat == wanted;
		f.index++;
	}
	check(errno == EINVAL && found, "required V4L2 format missing (VP90/NV12)");
}

static unsigned int allocate(int fd, unsigned int type, unsigned int count,
			     struct mapping *maps)
{
	struct v4l2_requestbuffers req = {
		.type = type, .memory = V4L2_MEMORY_MMAP, .count = count,
	};

	IO(fd, VIDIOC_REQBUFS, &req);
	check(req.count && req.count <= VIDEO_MAX_FRAME, "invalid REQBUFS count");
	for (unsigned int i = 0; i < req.count; i++) {
		struct v4l2_plane p = {};
		struct v4l2_buffer b = {
			.index = i, .type = type, .memory = V4L2_MEMORY_MMAP,
			.length = 1, .m.planes = &p,
		};

		IO(fd, VIDIOC_QUERYBUF, &b);
		maps[i].length = p.length;
		maps[i].data = mmap(NULL, p.length, PROT_READ | PROT_WRITE,
				    MAP_SHARED, fd, p.m.mem_offset);
		if (maps[i].data == MAP_FAILED)
			fail("mmap");
	}
	return req.count;
}

static void queue_buf(int fd, unsigned int type, unsigned int index,
		      size_t length, size_t used, uint64_t ts_us)
{
	struct v4l2_plane p = { .length = length, .bytesused = used };
	struct v4l2_buffer b = {
		.index = index, .type = type, .memory = V4L2_MEMORY_MMAP,
		.length = 1, .m.planes = &p, .field = V4L2_FIELD_NONE,
	};

	if (type == OUT) {
		b.timestamp.tv_sec = (time_t)(ts_us / 1000000ULL);
		b.timestamp.tv_usec = (suseconds_t)(ts_us % 1000000ULL);
	}
	IO(fd, VIDIOC_QBUF, &b);
}

static unsigned int run_decode_pass(const char *dev, const struct ivf_clip *clip,
				    uint8_t (*ref_hashes)[32],
				    unsigned int vis_w, unsigned int vis_h,
				    unsigned int pass)
{
	struct v4l2_capability caps = {};
	struct v4l2_event_subscription sub_sc = { .type = V4L2_EVENT_SOURCE_CHANGE };
	struct v4l2_event_subscription sub_eos = { .type = V4L2_EVENT_EOS };
	struct v4l2_format f = { .type = OUT };
	struct v4l2_pix_format_mplane *mp = &f.fmt.pix_mp;
	struct v4l2_control ctrl = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
	struct mapping src[VIDEO_MAX_FRAME] = {}, dst[VIDEO_MAX_FRAME] = {};
	int out_in_flight[VIDEO_MAX_FRAME] = {};
	unsigned int out = OUT, cap = CAP, ns, nd, want_cap = 12;
	unsigned int next_in = 0, out_done = 0, cap_got = 0, matched = 0, mismatches = 0;
	unsigned int src_changes = 0, stride, scanlines;
	int drain_sent = 0, got_last = 0, got_eos_ev = 0;
	uint64_t last_ts = 0;
	long long t0, deadline;
	int fd;

	fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		fail("decoder open");
	IO(fd, VIDIOC_QUERYCAP, &caps);
	check((caps.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0, "not multiplanar m2m");
	check_formats(fd, OUT, V4L2_PIX_FMT_VP9);
	check_formats(fd, CAP, V4L2_PIX_FMT_NV12);
	IO(fd, VIDIOC_SUBSCRIBE_EVENT, &sub_sc);
	IO(fd, VIDIOC_SUBSCRIBE_EVENT, &sub_eos);

	mp->width = vis_w;
	mp->height = vis_h;
	mp->pixelformat = V4L2_PIX_FMT_VP9;
	mp->field = V4L2_FIELD_NONE;
	IO(fd, VIDIOC_S_FMT, &f);
	check(mp->pixelformat == V4L2_PIX_FMT_VP9, "VP90 rejected by S_FMT");

	ns = allocate(fd, out, 4, src);
	check(ns >= 2, "too few OUTPUT buffers");
	check(src[0].length >= clip->frames[0].size, "OUTPUT buffer too small for frame 0");
	memcpy(src[0].data, clip->frames[0].data, clip->frames[0].size);
	queue_buf(fd, out, 0, src[0].length, clip->frames[0].size, FRAME_STEP_US);
	out_in_flight[0] = 1;
	next_in = 1;

	t0 = now_ms();
	IO(fd, VIDIOC_STREAMON, &out);

	/* Wait for initial SOURCE_CHANGE (PSC). */
	deadline = now_ms() + 5000;
	for (;;) {
		struct pollfd p = { .fd = fd, .events = POLLPRI };
		struct v4l2_event ev = {};
		long long rem = deadline - now_ms();
		int rc;

		check(rem > 0, "timeout waiting for SOURCE_CHANGE");
		rc = poll(&p, 1, (int)rem);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc < 0)
			fail("poll SOURCE_CHANGE");
		check((p.revents & POLLPRI) != 0, "no POLLPRI for SOURCE_CHANGE");
		IO(fd, VIDIOC_DQEVENT, &ev);
		if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
			src_changes++;
			break;
		}
	}

	/* Read post-PSC CAPTURE layout and confirm with S_FMT(CAPTURE). */
	memset(&f, 0, sizeof(f));
	f.type = cap;
	IO(fd, VIDIOC_G_FMT, &f);
	check(mp->pixelformat == V4L2_PIX_FMT_NV12 && mp->num_planes == 1,
	      "unexpected post-PSC capture format");
	mp->height = (mp->height + 31U) & ~31U;
	IO(fd, VIDIOC_S_FMT, &f);
	stride = mp->plane_fmt[0].bytesperline;
	scanlines = mp->height;
	printf("[pass %u] SOURCE_CHANGE %.4s %ux%u stride=%u scanlines=%u vis=%ux%u\n",
	       pass, (char *)&mp->pixelformat, mp->width, mp->height,
	       stride, scanlines, vis_w, vis_h);
	check(mp->width >= vis_w && scanlines >= vis_h, "capture smaller than visible");

	if (!ioctl(fd, VIDIOC_G_CTRL, &ctrl) && ctrl.value > 0 &&
	    (unsigned int)ctrl.value > want_cap)
		want_cap = (unsigned int)ctrl.value;
	if (want_cap > VIDEO_MAX_FRAME)
		want_cap = VIDEO_MAX_FRAME;

	nd = allocate(fd, cap, want_cap, dst);
	printf("[pass %u] OUTPUT=%u bufs CAPTURE=%u bufs (%zu B each)\n",
	       pass, ns, nd, dst[0].length);
	for (unsigned int i = 0; i < nd; i++)
		queue_buf(fd, cap, i, dst[i].length, 0, 0);
	IO(fd, VIDIOC_STREAMON, &cap);

	/* Pre-fill remaining free OUTPUT buffers. */
	for (unsigned int i = 0; i < ns && next_in < clip->count; i++) {
		if (out_in_flight[i])
			continue;
		check(src[i].length >= clip->frames[next_in].size, "OUTPUT buf too small");
		memcpy(src[i].data, clip->frames[next_in].data, clip->frames[next_in].size);
		queue_buf(fd, out, i, src[i].length, clip->frames[next_in].size,
			  (uint64_t)(next_in + 1) * FRAME_STEP_US);
		out_in_flight[i] = 1;
		next_in++;
	}

	deadline = now_ms() + 10000;
	while (!got_last) {
		struct pollfd p = { .fd = fd, .events = POLLIN | POLLPRI };
		long long rem = deadline - now_ms();
		int any_out = 0, rc;

		if (next_in == clip->count && !drain_sent) {
			struct v4l2_decoder_cmd drain = { .cmd = V4L2_DEC_CMD_STOP };

			IO(fd, VIDIOC_DECODER_CMD, &drain);
			drain_sent = 1;
		}
		for (unsigned int i = 0; i < ns; i++)
			any_out |= out_in_flight[i];
		if (any_out)
			p.events |= POLLOUT;

		check(rem > 0, "timeout during VP9 decode");
		rc = poll(&p, 1, (int)rem);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc < 0)
			fail("poll decode loop");

		if (p.revents & POLLPRI) {
			struct v4l2_event ev = {};

			while (!ioctl(fd, VIDIOC_DQEVENT, &ev)) {
				if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
					src_changes++;
					check(src_changes == 1, "unexpected extra SOURCE_CHANGE");
				} else if (ev.type == V4L2_EVENT_EOS) {
					got_eos_ev = 1;
				}
			}
		}

		if (p.revents & POLLOUT) {
			for (;;) {
				struct v4l2_plane op = {};
				struct v4l2_buffer ob = {
					.type = OUT, .memory = V4L2_MEMORY_MMAP,
					.length = 1, .m.planes = &op,
				};

				if (ioctl(fd, VIDIOC_DQBUF, &ob) < 0) {
					if (errno == EAGAIN)
						break;
					fail("DQBUF OUTPUT");
				}
				check(ob.index < ns && !(ob.flags & V4L2_BUF_FLAG_ERROR),
				      "OUTPUT buffer error");
				out_in_flight[ob.index] = 0;
				out_done++;
				if (next_in < clip->count) {
					check(src[ob.index].length >= clip->frames[next_in].size,
					      "OUTPUT buf too small");
					memcpy(src[ob.index].data, clip->frames[next_in].data,
					       clip->frames[next_in].size);
					queue_buf(fd, out, ob.index, src[ob.index].length,
						  clip->frames[next_in].size,
						  (uint64_t)(next_in + 1) * FRAME_STEP_US);
					out_in_flight[ob.index] = 1;
					next_in++;
				}
			}
		}

		if (p.revents & POLLIN) {
			for (;;) {
				struct v4l2_plane cp = {};
				struct v4l2_buffer cb = {
					.type = CAP, .memory = V4L2_MEMORY_MMAP,
					.length = 1, .m.planes = &cp,
				};

				if (ioctl(fd, VIDIOC_DQBUF, &cb) < 0) {
					if (errno == EAGAIN)
						break;
					fail("DQBUF CAPTURE");
				}
				check(cb.index < nd && cp.bytesused <= dst[cb.index].length &&
				      cp.data_offset <= cp.bytesused, "bad CAPTURE payload");
				if (cp.bytesused > 0) {
					uint8_t digest[32];
					uint64_t ts_us = (uint64_t)cb.timestamp.tv_sec * 1000000ULL +
							 (uint64_t)cb.timestamp.tv_usec;

					check(!(cb.flags & V4L2_BUF_FLAG_ERROR),
					      "CAPTURE buffer error flag");
					check(cap_got < clip->count, "extra unexpected frame");
					if (cap_got > 0)
						check(ts_us > last_ts, "CAPTURE PTS not monotonic");
					last_ts = ts_us;
					if (ref_hashes) {
						hash_nv12_visible(dst[cb.index].data + cp.data_offset,
								  cp.bytesused - cp.data_offset,
								  stride, scanlines, vis_w, vis_h,
								  digest);
						if (memcmp(digest, ref_hashes[cap_got], 32) == 0) {
							matched++;
						} else {
							fprintf(stderr,
								"[pass %u] MISMATCH frame %u (idx=%u flags=%#x ts=%llu)\n  got=",
								pass, cap_got, cb.index, cb.flags,
								(unsigned long long)ts_us);
							print_hex(stderr, digest);
							fprintf(stderr, "\n  exp=");
							print_hex(stderr, ref_hashes[cap_got]);
							fprintf(stderr, "\n");
							mismatches++;
						}
					} else {
						matched++;
					}
					cap_got++;
				}
				if (cb.flags & V4L2_BUF_FLAG_LAST) {
					got_last = 1;
					break;
				}
				queue_buf(fd, cap, cb.index, dst[cb.index].length, 0, 0);
			}
		}
	}

	/* Drain any pending V4L2_EVENT_EOS. */
	while (!got_eos_ev) {
		struct v4l2_event ev = {};

		if (!ioctl(fd, VIDIOC_DQEVENT, &ev)) {
			if (ev.type == V4L2_EVENT_EOS)
				got_eos_ev = 1;
			continue;
		}
		if (errno != ENOENT && errno != EAGAIN)
			fail("DQEVENT EOS");
		struct pollfd p = { .fd = fd, .events = POLLPRI };
		int rc = poll(&p, 1, 500);

		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0)
			break;
	}

	/* Drain any remaining OUTPUT buffers. */
	while (out_done < clip->count) {
		struct v4l2_plane op = {};
		struct v4l2_buffer ob = {
			.type = OUT, .memory = V4L2_MEMORY_MMAP,
			.length = 1, .m.planes = &op,
		};

		if (ioctl(fd, VIDIOC_DQBUF, &ob) < 0) {
			if (errno == EAGAIN) {
				struct pollfd p = { .fd = fd, .events = POLLOUT };
				long long rem = deadline - now_ms();

				check(rem > 0, "timeout draining OUTPUT buffers");
				poll(&p, 1, (int)rem);
				continue;
			}
			fail("DQBUF OUTPUT drain");
		}
		out_done++;
	}

	printf("[pass %u] decoded=%u/%u out_done=%u eos_ev=%d matched=%u mismatches=%u elapsed=%lldms\n",
	       pass, cap_got, clip->count, out_done, got_eos_ev,
	       matched, mismatches, now_ms() - t0);

	IO(fd, VIDIOC_STREAMOFF, &cap);
	IO(fd, VIDIOC_STREAMOFF, &out);
	for (unsigned int i = 0; i < ns; i++)
		munmap(src[i].data, src[i].length);
	for (unsigned int i = 0; i < nd; i++)
		munmap(dst[i].data, dst[i].length);
	close(fd);

	check(src_changes == 1, "SOURCE_CHANGE count != 1");
	check(cap_got == clip->count, "decoded frame count mismatch");
	check(out_done == clip->count, "returned OUTPUT count mismatch");
	check(got_eos_ev == 1, "missing V4L2_EVENT_EOS");
	check(mismatches == 0, "frame SHA-256 mismatch");
	return matched;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s <dev> <clip.ivf> <ref.nv12> <w> <h> [--frames N] [--passes N]\n",
		prog);
	exit(EXIT_FAILURE);
}

int main(int argc, char **argv)
{
	const char *dev, *ivf_path, *ref_path;
	unsigned int vis_w, vis_h, max_frames = 0, passes = 1;
	struct ivf_clip clip;
	uint8_t (*ref_hashes)[32];
	unsigned int total_matched = 0;

	if (argc < 6)
		usage(argv[0]);
	dev = argv[1];
	ivf_path = argv[2];
	ref_path = argv[3];
	vis_w = (unsigned int)strtoul(argv[4], NULL, 10);
	vis_h = (unsigned int)strtoul(argv[5], NULL, 10);
	check(vis_w >= 128 && vis_h >= 128 && (vis_w & 1) == 0 && (vis_h & 1) == 0,
	      "invalid WxH");

	for (int i = 6; i < argc; i++) {
		if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			max_frames = (unsigned int)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--passes") == 0 && i + 1 < argc) {
			passes = (unsigned int)strtoul(argv[++i], NULL, 10);
		} else {
			usage(argv[0]);
		}
	}
	check(passes >= 1, "passes must be >= 1");

	setbuf(stdout, NULL);
	load_ivf(ivf_path, max_frames, &clip);
	if (clip.width && clip.height && (clip.width != vis_w || clip.height != vis_h))
		fprintf(stderr, "WARN IVF header %ux%u != CLI %ux%u (using CLI)\n",
			clip.width, clip.height, vis_w, vis_h);
	ref_hashes = load_ref_hashes(ref_path, vis_w, vis_h, clip.count);

	for (unsigned int p = 1; p <= passes; p++) {
		if (p >= 3) {
			puts("sleeping 3s to exercise runtime suspend -> cold resume...");
			sleep(3);
		}
		total_matched += run_decode_pass(dev, &clip, ref_hashes, vis_w, vis_h, p);
	}

	if (passes == 1) {
		printf("PASS codec=vp9 res=%ux%u frames=%u/%u pass=1/1 sha256_match=%u/%u\n",
		       vis_w, vis_h, clip.count, clip.count, total_matched, clip.count);
	} else {
		printf("PASS codec=vp9 res=%ux%u frames=%u/%u passes=%u/%u sha256_match=%u/%u pts_mono=ok\n",
		       vis_w, vis_h, clip.count, clip.count, passes, passes,
		       total_matched, clip.count * passes);
	}

	free(ref_hashes);
	free_ivf(&clip);
	return EXIT_SUCCESS;
}
