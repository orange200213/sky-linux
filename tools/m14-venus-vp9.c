// SPDX-License-Identifier: GPL-2.0-only
/*
 * Stateful V4L2 VP9 (Profile 0, 8-bit) decoder test for SM4450 Venus Gen2.
 *
 * Reads raw VP9 frames (including superframes) from a standard IVF container,
 * decodes via /dev/videoN (V4L2_PIX_FMT_VP9 -> V4L2_PIX_FMT_NV12), strips
 * stride/scanline/crop padding to the visible WxH region, and verifies
 * bit-exact per-frame SHA-256 against a packed NV12 reference plus monotonic
 * PTS across multi-session warm reuse and autosuspend cold resume.
 *
 * Also supports --expect-reject for VP9 Profile 2 (10-bit) negative testing.
 *
 * Usage:
 *   venus-vp9 <dev> <clip.ivf> <ref.nv12> <w> <h> \
 *             [--frames N] [--passes N] [--mode ip|altref|sef|multi_fbd] \
 *             [--expect-reject] [--require-sef] [--require-multi-shown] \
 *             [--delay-qbuf-ms N] [--inspect-only]
 *   venus-vp9 --inspect-only <clip.ivf> [--require-sef] [--require-multi-shown]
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define OUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAP V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#define FRAME_STEP_US 33333ULL
#define MAX_IVF_FRAME_SZ (8U << 20)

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
	unsigned int coded_frames;
	unsigned int shown_frames;
	unsigned int hidden_frames;
	unsigned int sef_frames;
	unsigned int sef_in_superframe;
	unsigned int superframes;
	unsigned int multi_shown_superframes;
	unsigned int max_subframes;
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

static void fail_stage(const char *stage, int err)
{
	fprintf(stderr, "FAIL stage=%s errno=%d (%s)\n", stage, err, strerror(err));
	exit(EXIT_FAILURE);
}

static void fail(const char *what)
{
	fail_stage(what, errno);
}

static void check(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL stage=%s\n", what);
		exit(EXIT_FAILURE);
	}
}

static int xioctl(int fd, unsigned long cmd, void *arg)
{
	int rc;

	do {
		rc = ioctl(fd, cmd, arg);
	} while (rc < 0 && errno == EINTR);
	return rc;
}

static void request(int fd, unsigned long cmd, void *arg, const char *name)
{
	if (xioctl(fd, cmd, arg) < 0)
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

/*
 * Parse one VP9 uncompressed frame header (VP9 Bitstream Spec §6.2) to classify
 * shown, hidden (show_frame=0), and show_existing_frame (SEF) subframes.
 */
static void inspect_vp9_subframe(const uint8_t *buf, uint32_t sz,
				 struct ivf_clip *clip, int in_superframe,
				 unsigned int *rec_shown)
{
	unsigned int profile, shift, sef;

	if (sz == 0)
		return;
	clip->coded_frames++;
	if ((buf[0] >> 6) != 2U)
		return;

	profile = ((buf[0] >> 5) & 1U) | (((buf[0] >> 4) & 1U) << 1);
	shift = (profile == 3U) ? 1U : 0U;
	sef = (buf[0] >> (3U - shift)) & 1U;
	if (sef) {
		clip->sef_frames++;
		if (in_superframe)
			clip->sef_in_superframe++;
		clip->shown_frames++;
		(*rec_shown)++;
	} else {
		unsigned int show_frame = (buf[0] >> (1U - shift)) & 1U;

		if (show_frame) {
			clip->shown_frames++;
			(*rec_shown)++;
		} else {
			clip->hidden_frames++;
		}
	}
}

/*
 * Read-only VP9 record classifier (does not split superframes):
 * inspects trailing Annex-B superframe index and every subframe's uncompressed
 * header so coded/shown/hidden/sef/multi-shown counts cover both standalone
 * frames and superframe subframes accurately.
 */
static void inspect_vp9_record(const uint8_t *buf, uint32_t sz, struct ivf_clip *clip)
{
	unsigned int rec_shown = 0;
	uint8_t marker;

	if (sz == 0)
		return;
	marker = buf[sz - 1];
	if ((marker & 0xe0U) == 0xc0U) {
		unsigned int bytes_per_sz = ((marker >> 3) & 3U) + 1U;
		unsigned int nframes = (marker & 7U) + 1U;
		uint32_t index_sz = 2U + nframes * bytes_per_sz;

		if (index_sz <= sz && buf[sz - index_sz] == marker) {
			uint32_t sizes[8] = {};
			uint64_t sum = 0;
			const uint8_t *p = buf + (sz - index_sz) + 1;
			int valid = 1;

			for (unsigned int i = 0; i < nframes; i++) {
				uint32_t fsz = 0;

				for (unsigned int b = 0; b < bytes_per_sz; b++)
					fsz |= (uint32_t)p[b] << (b * 8U);
				if (fsz == 0) {
					valid = 0;
					break;
				}
				sizes[i] = fsz;
				sum += fsz;
				p += bytes_per_sz;
			}
			if (valid && sum == (uint64_t)(sz - index_sz)) {
				uint32_t off = 0;

				for (unsigned int i = 0; i < nframes; i++) {
					if ((buf[off] >> 6) != 2U) {
						valid = 0;
						break;
					}
					off += sizes[i];
				}
			} else {
				valid = 0;
			}
			if (valid) {
				uint32_t off = 0;

				clip->superframes++;
				if (nframes > clip->max_subframes)
					clip->max_subframes = nframes;
				for (unsigned int i = 0; i < nframes; i++) {
					inspect_vp9_subframe(buf + off, sizes[i], clip,
							     1, &rec_shown);
					off += sizes[i];
				}
				if (rec_shown >= 2U)
					clip->multi_shown_superframes++;
				return;
			}
		}
	}

	inspect_vp9_subframe(buf, sz, clip, 0, &rec_shown);
}

static void load_ivf(const char *path, unsigned int max_frames,
		     int count_by_records, struct ivf_clip *clip)
{
	uint8_t hdr[32];
	struct stat st;
	uint64_t file_rem;
	FILE *fp;
	unsigned int cap = 0;
	uint16_t hdr_sz;

	memset(clip, 0, sizeof(*clip));
	fp = fopen(path, "rb");
	if (!fp)
		fail("open ivf");
	if (fstat(fileno(fp), &st) < 0)
		fail("fstat ivf");
	check(S_ISREG(st.st_mode) && st.st_size >= 32, "IVF not a valid regular file");
	file_rem = (uint64_t)st.st_size;

	check(fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr), "short IVF file header");
	file_rem -= sizeof(hdr);
	check(memcmp(hdr, "DKIF", 4) == 0, "IVF magic != DKIF");
	hdr_sz = le16(hdr + 6);
	check(le16(hdr + 4) == 0 && hdr_sz >= 32 && hdr_sz <= 4096,
	      "unsupported IVF version/header size");
	check(memcmp(hdr + 8, "VP90", 4) == 0, "IVF fourcc != VP90");
	if (hdr_sz > 32) {
		uint32_t skip = hdr_sz - 32U;

		check(skip <= file_rem, "IVF header extension exceeds file size");
		check(fseek(fp, (long)skip, SEEK_CUR) == 0, "seek IVF header ext");
		file_rem -= skip;
	}
	clip->width = le16(hdr + 12);
	clip->height = le16(hdr + 14);
	check(clip->width >= 16 && clip->height >= 16, "invalid IVF dimensions");

	for (;;) {
		uint8_t fhdr[12];
		size_t got;
		uint32_t sz;
		uint8_t *buf;

		if (max_frames) {
			if (count_by_records && clip->count >= max_frames)
				break;
			if (!count_by_records && clip->shown_frames >= max_frames)
				break;
		}
		if (file_rem == 0)
			break;
		check(file_rem >= sizeof(fhdr), "truncated trailing bytes in IVF");
		got = fread(fhdr, 1, sizeof(fhdr), fp);
		check(got == sizeof(fhdr), "truncated IVF frame header");
		file_rem -= sizeof(fhdr);
		sz = le32(fhdr);
		check(sz > 0 && sz <= MAX_IVF_FRAME_SZ && (uint64_t)sz <= file_rem,
		      "invalid IVF frame size");
		buf = malloc(sz);
		check(buf != NULL, "malloc IVF frame");
		check(fread(buf, 1, sz, fp) == sz, "truncated IVF frame payload");
		file_rem -= sz;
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
		inspect_vp9_record(buf, sz, clip);
		clip->count++;
	}
	fclose(fp);
	check(clip->count > 0, "IVF has 0 frames");
	if (max_frames) {
		if (count_by_records && clip->count < max_frames) {
			fprintf(stderr, "FAIL stage=load_ivf IVF has only %u records, --frames requires %u\n",
				clip->count, max_frames);
			exit(EXIT_FAILURE);
		}
		if (!count_by_records && clip->shown_frames != max_frames) {
			fprintf(stderr, "FAIL stage=load_ivf IVF yielded %u shown frames, --frames requires %u\n",
				clip->shown_frames, max_frames);
			exit(EXIT_FAILURE);
		}
	}
}

static void free_ivf(struct ivf_clip *clip)
{
	for (unsigned int i = 0; i < clip->count; i++)
		free(clip->frames[i].data);
	free(clip->frames);
}

static uint8_t (*load_ref_hashes(const char *path, unsigned int w, unsigned int h,
				 unsigned int req_frames, unsigned int *out_frames))[32]
{
	size_t frame_sz = (size_t)w * h * 3 / 2;
	struct stat st;
	uint64_t total_frames;
	unsigned int count;
	uint8_t (*hashes)[32];
	uint8_t *tmp;
	FILE *fp;

	fp = fopen(path, "rb");
	if (!fp)
		fail("open ref.nv12");
	if (fstat(fileno(fp), &st) < 0)
		fail("fstat ref.nv12");
	check(S_ISREG(st.st_mode) && st.st_size > 0, "ref.nv12 must be a non-empty regular file");
	check((uint64_t)st.st_size % frame_sz == 0, "ref.nv12 size is not a multiple of NV12 frame");
	total_frames = (uint64_t)st.st_size / frame_sz;
	check(total_frames > 0 && total_frames <= 100000ULL, "invalid ref.nv12 frame count");
	if (req_frames) {
		if (total_frames < req_frames) {
			fprintf(stderr, "FAIL stage=load_ref ref.nv12 has %llu frames, need %u\n",
				(unsigned long long)total_frames, req_frames);
			exit(EXIT_FAILURE);
		}
		count = req_frames;
	} else {
		count = (unsigned int)total_frames;
	}

	hashes = calloc(count, sizeof(*hashes));
	tmp = malloc(frame_sz);
	check(hashes != NULL && tmp != NULL, "alloc ref buffers");
	for (unsigned int i = 0; i < count; i++) {
		struct sha256_ctx ctx;

		if (fread(tmp, 1, frame_sz, fp) != frame_sz) {
			fprintf(stderr, "FAIL stage=load_ref truncated at frame %u/%u\n", i, count);
			exit(EXIT_FAILURE);
		}
		sha256_init(&ctx);
		sha256_update(&ctx, tmp, frame_sz);
		sha256_final(&ctx, hashes[i]);
	}
	free(tmp);
	fclose(fp);
	*out_frames = count;
	return hashes;
}

/* Hash visible WxH NV12 region at (crop_x, crop_y) from a strided CAPTURE buffer. */
static void hash_nv12_visible(const unsigned char *pixels, size_t length,
			      unsigned int stride, unsigned int scanlines,
			      unsigned int crop_x, unsigned int crop_y,
			      unsigned int vis_w, unsigned int vis_h,
			      uint8_t out[32])
{
	struct sha256_ctx ctx;
	const unsigned char *uv;
	size_t uv_off = (size_t)stride * scanlines;
	size_t need = uv_off + (size_t)stride * ((crop_y + vis_h) / 2);

	if (crop_x + vis_w > stride || crop_y + vis_h > scanlines || need > length) {
		fprintf(stderr,
			"FAIL stage=hash_nv12 len=%zu need=%zu stride=%u lines=%u crop=%u,%u vis=%ux%u\n",
			length, need, stride, scanlines, crop_x, crop_y, vis_w, vis_h);
		exit(EXIT_FAILURE);
	}
	sha256_init(&ctx);
	for (unsigned int y = 0; y < vis_h; y++)
		sha256_update(&ctx, pixels + (size_t)(crop_y + y) * stride + crop_x, vis_w);
	uv = pixels + uv_off;
	for (unsigned int y = 0; y < vis_h / 2; y++)
		sha256_update(&ctx, uv + (size_t)(crop_y / 2 + y) * stride + crop_x, vis_w);
	sha256_final(&ctx, out);
}

static void check_formats(int fd, unsigned int type, unsigned int wanted)
{
	struct v4l2_fmtdesc f = { .type = type };
	int found = 0;

	while (!xioctl(fd, VIDIOC_ENUM_FMT, &f)) {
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

static void unmap_all(struct mapping *maps, unsigned int count)
{
	for (unsigned int i = 0; i < count; i++) {
		if (maps[i].data && maps[i].data != MAP_FAILED)
			munmap(maps[i].data, maps[i].length);
		maps[i].data = NULL;
		maps[i].length = 0;
	}
}

static int queue_buf_try(int fd, unsigned int type, unsigned int index,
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
	return xioctl(fd, VIDIOC_QBUF, &b);
}

static void queue_buf(int fd, unsigned int type, unsigned int index,
		      size_t length, size_t used, uint64_t ts_us)
{
	if (queue_buf_try(fd, type, index, length, used, ts_us) < 0)
		fail("VIDIOC_QBUF");
}

static void probe_only_open_close(const char *dev)
{
	struct v4l2_capability caps = {};
	int fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		fail("probe-only open");
	IO(fd, VIDIOC_QUERYCAP, &caps);
	close(fd);
	printf("probe-only open/QUERYCAP/close ok (driver=%s)\n", caps.driver);
}

/*
 * Negative test for VP9 Profile 2 (10-bit):
 * 1) Verify V4L2_CID_MPEG_VIDEO_VP9_PROFILE menu exposes only Profile 0.
 * 2) Feed raw Profile 2 IVF payload and verify clean kernel/firmware rejection
 *    without timeout, hang, or decoded output frames, then close cleanly.
 */
static void run_expect_reject(const char *dev, const struct ivf_clip *clip,
			      unsigned int vis_w, unsigned int vis_h)
{
	struct v4l2_capability caps = {};
	struct v4l2_queryctrl qctrl = { .id = V4L2_CID_MPEG_VIDEO_VP9_PROFILE };
	struct v4l2_querymenu qmenu = { .id = V4L2_CID_MPEG_VIDEO_VP9_PROFILE, .index = 2 };
	struct v4l2_event_subscription sub_sc = { .type = V4L2_EVENT_SOURCE_CHANGE };
	struct v4l2_event_subscription sub_eos = { .type = V4L2_EVENT_EOS };
	struct v4l2_format f = { .type = OUT };
	struct v4l2_pix_format_mplane *mp = &f.fmt.pix_mp;
	struct mapping src[VIDEO_MAX_FRAME] = {}, dst[VIDEO_MAX_FRAME] = {};
	unsigned int out = OUT, cap = CAP, ns = 0, nd = 0;
	int out_streaming = 0, cap_streaming = 0;
	int rejected = 0, reject_err = 0;
	const char *reject_stage = "none";
	long long deadline;
	int fd;

	fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		fail("decoder open");
	IO(fd, VIDIOC_QUERYCAP, &caps);
	check((caps.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0, "not multiplanar m2m");
	check_formats(fd, OUT, V4L2_PIX_FMT_VP9);
	check_formats(fd, CAP, V4L2_PIX_FMT_NV12);

	/* Confirm userspace VP9 profile menu advertises Profile 0 only. */
	IO(fd, VIDIOC_QUERYCTRL, &qctrl);
	check(qctrl.minimum == 0 && qctrl.maximum == 0,
	      "VP9_PROFILE control allows profile > 0");
	check(xioctl(fd, VIDIOC_QUERYMENU, &qmenu) < 0 && errno == EINVAL,
	      "VP9_PROFILE menu unexpectedly accepts Profile 2");

	IO(fd, VIDIOC_SUBSCRIBE_EVENT, &sub_sc);
	IO(fd, VIDIOC_SUBSCRIBE_EVENT, &sub_eos);

	mp->width = vis_w;
	mp->height = vis_h;
	mp->pixelformat = V4L2_PIX_FMT_VP9;
	mp->field = V4L2_FIELD_NONE;
	IO(fd, VIDIOC_S_FMT, &f);
	check(mp->pixelformat == V4L2_PIX_FMT_VP9, "VP90 rejected by S_FMT");

	ns = allocate(fd, out, 4, src);
	check(ns >= 2 && src[0].length >= clip->frames[0].size, "OUTPUT buf alloc");
	memcpy(src[0].data, clip->frames[0].data, clip->frames[0].size);
	if (queue_buf_try(fd, out, 0, src[0].length, clip->frames[0].size, FRAME_STEP_US) < 0) {
		rejected = 1;
		reject_stage = "QBUF_OUT";
		reject_err = errno;
		goto cleanup;
	}
	if (xioctl(fd, VIDIOC_STREAMON, &out) < 0) {
		rejected = 1;
		reject_stage = "STREAMON_OUT";
		reject_err = errno;
		goto cleanup;
	}
	out_streaming = 1;

	/* Queue up to 1 additional frame if provided, then wait for PSC or error. */
	if (clip->count > 1 && src[1].length >= clip->frames[1].size) {
		memcpy(src[1].data, clip->frames[1].data, clip->frames[1].size);
		if (queue_buf_try(fd, out, 1, src[1].length, clip->frames[1].size,
				  2ULL * FRAME_STEP_US) < 0) {
			rejected = 1;
			reject_stage = "QBUF_OUT_1";
			reject_err = errno;
			goto cleanup;
		}
	}

	deadline = now_ms() + 3000;
	for (;;) {
		struct pollfd p = { .fd = fd, .events = POLLPRI | POLLOUT };
		long long rem = deadline - now_ms();
		int rc;

		if (rem <= 0)
			break;
		rc = poll(&p, 1, (int)rem);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc < 0)
			fail("poll expect-reject");
		if (rc == 0)
			break;

		if (p.revents & POLLERR) {
			/* vb2_queue_error() fired from settings_change(-EOPNOTSUPP) or FW error. */
			struct v4l2_plane op = {};
			struct v4l2_buffer ob = {
				.type = OUT, .memory = V4L2_MEMORY_MMAP,
				.length = 1, .m.planes = &op,
			};

			rejected = 1;
			reject_stage = "PSC_POLLERR";
			reject_err = (xioctl(fd, VIDIOC_DQBUF, &ob) < 0) ? errno : EIO;
			break;
		}

		if (p.revents & POLLOUT) {
			struct v4l2_plane op = {};
			struct v4l2_buffer ob = {
				.type = OUT, .memory = V4L2_MEMORY_MMAP,
				.length = 1, .m.planes = &op,
			};

			if (xioctl(fd, VIDIOC_DQBUF, &ob) < 0) {
				if (errno != EAGAIN) {
					rejected = 1;
					reject_stage = "DQBUF_OUT_ERR";
					reject_err = errno;
					break;
				}
			} else if (ob.flags & V4L2_BUF_FLAG_ERROR) {
				rejected = 1;
				reject_stage = "DQBUF_OUT_FLAG_ERR";
				reject_err = EIO;
				break;
			}
		}

		if (p.revents & POLLPRI) {
			struct v4l2_event ev = {};

			if (xioctl(fd, VIDIOC_DQEVENT, &ev) == 0 &&
			    ev.type == V4L2_EVENT_SOURCE_CHANGE) {
				/* Should not happen for Profile 2; verify CAPTURE fails or reject fails test. */
				memset(&f, 0, sizeof(f));
				f.type = cap;
				if (xioctl(fd, VIDIOC_G_FMT, &f) < 0) {
					rejected = 1;
					reject_stage = "G_FMT_CAP";
					reject_err = errno;
					break;
				}
				nd = allocate(fd, cap, 12, dst);
				for (unsigned int i = 0; i < nd; i++)
					queue_buf(fd, cap, i, dst[i].length, 0, 0);
				if (xioctl(fd, VIDIOC_STREAMON, &cap) < 0) {
					rejected = 1;
					reject_stage = "STREAMON_CAP";
					reject_err = errno;
					break;
				}
				cap_streaming = 1;
				fprintf(stderr,
					"FAIL stage=expect_reject Profile 2 unexpectedly passed SOURCE_CHANGE and STREAMON(CAP)\n");
				break;
			}
		}
	}

cleanup:
	if (cap_streaming)
		xioctl(fd, VIDIOC_STREAMOFF, &cap);
	if (out_streaming)
		xioctl(fd, VIDIOC_STREAMOFF, &out);
	unmap_all(dst, nd);
	unmap_all(src, ns);
	close(fd);

	if (!rejected) {
		fprintf(stderr, "FAIL stage=expect_reject Profile 2 was NOT rejected cleanly (timeout or accepted)\n");
		exit(EXIT_FAILURE);
	}
	printf("PASS codec=vp9_p2_reject expected_err=1 stage=%s errno=%d vp9_profile_max=0\n",
	       reject_stage, reject_err);
}

static unsigned int run_decode_pass(const char *dev, const struct ivf_clip *clip,
				    uint8_t (*ref_hashes)[32],
				    unsigned int expected_out,
				    unsigned int vis_w, unsigned int vis_h,
				    unsigned int pass,
				    unsigned int delay_qbuf_ms)
{
	struct v4l2_capability caps = {};
	struct v4l2_event_subscription sub_sc = { .type = V4L2_EVENT_SOURCE_CHANGE };
	struct v4l2_event_subscription sub_eos = { .type = V4L2_EVENT_EOS };
	struct v4l2_format f = { .type = OUT };
	struct v4l2_pix_format_mplane *mp = &f.fmt.pix_mp;
	struct v4l2_selection sel = {
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
		.target = V4L2_SEL_TGT_COMPOSE,
	};
	struct v4l2_control ctrl = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
	struct mapping src[VIDEO_MAX_FRAME] = {}, dst[VIDEO_MAX_FRAME] = {};
	int out_in_flight[VIDEO_MAX_FRAME] = {};
	unsigned int cap_use[VIDEO_MAX_FRAME] = {};
	unsigned int out = OUT, cap = CAP, ns, nd, want_cap = 12;
	unsigned int next_in = 0, out_done = 0, cap_got = 0, matched = 0, mismatches = 0;
	unsigned int cap_reused = 0, src_changes = 0, dup_ts = 0, stride, scanlines;
	unsigned int crop_x = 0, crop_y = 0;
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

	t0 = now_ms();
	if (delay_qbuf_ms > 0) {
		/* Start OUTPUT before queuing frame 0 to isolate HFI CMD_START from input data. */
		struct pollfd p = { .fd = fd, .events = POLLPRI | POLLERR };
		int rc;

		IO(fd, VIDIOC_STREAMON, &out);
		rc = poll(&p, 1, (int)delay_qbuf_ms);
		printf("[pass %u] delay-qbuf=%ums pre-QBUF poll rc=%d revents=%#x\n",
		       pass, delay_qbuf_ms, rc, (unsigned int)p.revents);
		check(!(p.revents & POLLERR), "POLLERR after STREAMON(OUT) before first QBUF");
		memcpy(src[0].data, clip->frames[0].data, clip->frames[0].size);
		queue_buf(fd, out, 0, src[0].length, clip->frames[0].size, FRAME_STEP_US);
		out_in_flight[0] = 1;
		next_in = 1;
	} else {
		memcpy(src[0].data, clip->frames[0].data, clip->frames[0].size);
		queue_buf(fd, out, 0, src[0].length, clip->frames[0].size, FRAME_STEP_US);
		out_in_flight[0] = 1;
		next_in = 1;
		IO(fd, VIDIOC_STREAMON, &out);
	}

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
		check(!(p.revents & POLLERR), "POLLERR waiting for SOURCE_CHANGE");
		check((p.revents & POLLPRI) != 0, "no POLLPRI for SOURCE_CHANGE");
		IO(fd, VIDIOC_DQEVENT, &ev);
		if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
			src_changes++;
			break;
		}
	}

	/* Read post-PSC CAPTURE layout and COMPOSE selection before S_FMT(CAPTURE). */
	memset(&f, 0, sizeof(f));
	f.type = cap;
	IO(fd, VIDIOC_G_FMT, &f);
	check(mp->pixelformat == V4L2_PIX_FMT_NV12 && mp->num_planes == 1,
	      "unexpected post-PSC capture format");
	if (xioctl(fd, VIDIOC_G_SELECTION, &sel) == 0 && sel.r.width > 0 && sel.r.height > 0) {
		check(sel.r.left >= 0 && sel.r.top >= 0, "negative COMPOSE crop");
		crop_x = (unsigned int)sel.r.left;
		crop_y = (unsigned int)sel.r.top;
	}
	mp->height = (mp->height + 31U) & ~31U;
	IO(fd, VIDIOC_S_FMT, &f);
	stride = mp->plane_fmt[0].bytesperline;
	scanlines = mp->height;
	printf("[pass %u] SOURCE_CHANGE %.4s %ux%u stride=%u scanlines=%u crop=%u,%u vis=%ux%u\n",
	       pass, (char *)&mp->pixelformat, mp->width, mp->height,
	       stride, scanlines, crop_x, crop_y, vis_w, vis_h);
	check(crop_x + vis_w <= mp->width && crop_y + vis_h <= scanlines,
	      "capture smaller than visible");

	if (!xioctl(fd, VIDIOC_G_CTRL, &ctrl) && ctrl.value > 0 &&
	    (unsigned int)ctrl.value > want_cap)
		want_cap = (unsigned int)ctrl.value;
	if (want_cap > VIDEO_MAX_FRAME)
		want_cap = VIDEO_MAX_FRAME;

	nd = allocate(fd, cap, want_cap, dst);
	printf("[pass %u] OUTPUT=%u bufs CAPTURE=%u bufs (%zu B each, min_cap=%d)\n",
	       pass, ns, nd, dst[0].length, ctrl.value);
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

	deadline = now_ms() + 15000;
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
		check(!(p.revents & POLLERR), "POLLERR during VP9 decode");

		if (p.revents & POLLPRI) {
			struct v4l2_event ev = {};

			while (!xioctl(fd, VIDIOC_DQEVENT, &ev)) {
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

				if (xioctl(fd, VIDIOC_DQBUF, &ob) < 0) {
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

				if (xioctl(fd, VIDIOC_DQBUF, &cb) < 0) {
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
					check(cap_got < expected_out, "extra unexpected frame");
					if (++cap_use[cb.index] > 1)
						cap_reused++;
					if (cap_got > 0) {
						check(ts_us >= last_ts, "CAPTURE PTS went backwards");
						if (ts_us == last_ts)
							dup_ts++;
						if (clip->multi_shown_superframes == 0)
							check(ts_us > last_ts,
							      "CAPTURE PTS not strictly monotonic");
					}
					last_ts = ts_us;
					hash_nv12_visible(dst[cb.index].data + cp.data_offset,
							  cp.bytesused - cp.data_offset,
							  stride, scanlines, crop_x, crop_y,
							  vis_w, vis_h, digest);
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

		if (!xioctl(fd, VIDIOC_DQEVENT, &ev)) {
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

		if (xioctl(fd, VIDIOC_DQBUF, &ob) < 0) {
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

	printf("[pass %u] decoded=%u/%u out_done=%u/%u cap_reused=%u eos_ev=%d matched=%u mismatches=%u",
	       pass, cap_got, expected_out, out_done, clip->count, cap_reused,
	       got_eos_ev, matched, mismatches);
	if (dup_ts)
		printf(" dup_ts=%u", dup_ts);
	printf(" elapsed=%lldms\n", now_ms() - t0);

	IO(fd, VIDIOC_STREAMOFF, &cap);
	IO(fd, VIDIOC_STREAMOFF, &out);
	unmap_all(src, ns);
	unmap_all(dst, nd);
	close(fd);

	check(src_changes == 1, "SOURCE_CHANGE count != 1");
	check(cap_got == expected_out, "decoded frame count mismatch");
	check(out_done == clip->count, "returned OUTPUT count mismatch");
	check(got_eos_ev == 1, "missing V4L2_EVENT_EOS");
	check(mismatches == 0, "frame SHA-256 mismatch");
	return matched;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s <dev> <clip.ivf> <ref.nv12> <w> <h> [--frames N] [--passes N]\n"
		"     [--mode ip|altref|sef|multi_fbd] [--expect-reject]\n"
		"     [--require-sef] [--require-multi-shown] [--delay-qbuf-ms N] [--inspect-only]\n"
		"  %s --inspect-only <clip.ivf> [--frames N] [--require-sef] [--require-multi-shown]\n",
		prog, prog);
	exit(EXIT_FAILURE);
}

int main(int argc, char **argv)
{
	const char *dev = NULL, *ivf_path = NULL, *ref_path = NULL, *mode = NULL;
	unsigned int vis_w = 0, vis_h = 0, max_frames = 0, passes = 1;
	unsigned int expected_out = 0, total_matched = 0, delay_qbuf_ms = 0;
	int expect_reject = 0, inspect_only = 0;
	int require_sef = 0, require_multi_shown = 0;
	int arg_start = 6;
	struct ivf_clip clip;
	uint8_t (*ref_hashes)[32] = NULL;

	if (argc >= 3 && strcmp(argv[1], "--inspect-only") == 0) {
		inspect_only = 1;
		ivf_path = argv[2];
		arg_start = 3;
	} else {
		if (argc < 6)
			usage(argv[0]);
		dev = argv[1];
		ivf_path = argv[2];
		ref_path = argv[3];
		vis_w = (unsigned int)strtoul(argv[4], NULL, 10);
		vis_h = (unsigned int)strtoul(argv[5], NULL, 10);
		check(vis_w >= 128 && vis_h >= 128 && (vis_w & 1) == 0 && (vis_h & 1) == 0,
		      "invalid WxH");
	}

	for (int i = arg_start; i < argc; i++) {
		if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			max_frames = (unsigned int)strtoul(argv[++i], NULL, 10);
			check(max_frames > 0, "--frames must be >= 1");
		} else if (strcmp(argv[i], "--passes") == 0 && i + 1 < argc) {
			passes = (unsigned int)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			mode = argv[++i];
		} else if (strcmp(argv[i], "--expect-reject") == 0) {
			expect_reject = 1;
		} else if (strcmp(argv[i], "--inspect-only") == 0) {
			inspect_only = 1;
		} else if (strcmp(argv[i], "--require-sef") == 0) {
			require_sef = 1;
		} else if (strcmp(argv[i], "--require-multi-shown") == 0) {
			require_multi_shown = 1;
		} else if (strcmp(argv[i], "--delay-qbuf-ms") == 0 && i + 1 < argc) {
			delay_qbuf_ms = (unsigned int)strtoul(argv[++i], NULL, 10);
		} else {
			usage(argv[0]);
		}
	}
	check(passes >= 1, "--passes must be >= 1");

	setbuf(stdout, NULL);
	load_ivf(ivf_path, max_frames, expect_reject, &clip);
	if (!inspect_only && (clip.width != vis_w || clip.height != vis_h))
		fprintf(stderr, "WARN IVF header %ux%u != CLI %ux%u (using CLI)\n",
			clip.width, clip.height, vis_w, vis_h);

	if (!mode) {
		if (clip.multi_shown_superframes)
			mode = "multi_fbd";
		else if (clip.sef_frames)
			mode = "sef";
		else if (clip.superframes || clip.hidden_frames)
			mode = "altref";
		else
			mode = "ip";
	}
	printf("IVF %ux%u records=%u coded=%u shown=%u hidden=%u sef=%u(in_sf=%u) superframes=%u(max_sub=%u,multi_shown=%u) mode=%s\n",
	       clip.width, clip.height, clip.count, clip.coded_frames, clip.shown_frames,
	       clip.hidden_frames, clip.sef_frames, clip.sef_in_superframe,
	       clip.superframes, clip.max_subframes, clip.multi_shown_superframes, mode);

	if (require_sef && clip.sef_frames == 0) {
		fprintf(stderr, "FAIL stage=require_sef clip has 0 show_existing_frame subframes\n");
		free_ivf(&clip);
		return EXIT_FAILURE;
	}
	if (require_multi_shown && clip.multi_shown_superframes == 0) {
		fprintf(stderr, "FAIL stage=require_multi_shown clip has 0 multi-shown superframes\n");
		free_ivf(&clip);
		return EXIT_FAILURE;
	}
	if (inspect_only) {
		free_ivf(&clip);
		return EXIT_SUCCESS;
	}

	if (expect_reject) {
		run_expect_reject(dev, &clip, vis_w, vis_h);
		free_ivf(&clip);
		return EXIT_SUCCESS;
	}

	ref_hashes = load_ref_hashes(ref_path, vis_w, vis_h, max_frames, &expected_out);
	if (clip.shown_frames && clip.shown_frames != expected_out) {
		fprintf(stderr,
			"FAIL stage=load_ref IVF shown_frames=%u != ref.nv12 frames=%u\n",
			clip.shown_frames, expected_out);
		free(ref_hashes);
		free_ivf(&clip);
		return EXIT_FAILURE;
	}
	for (unsigned int p = 1; p <= passes; p++) {
		if (p == 2) {
			probe_only_open_close(dev);
		} else if (p >= 3) {
			puts("sleeping 3s to exercise runtime suspend -> cold resume...");
			sleep(3);
		}
		total_matched += run_decode_pass(dev, &clip, ref_hashes, expected_out,
						 vis_w, vis_h, p, delay_qbuf_ms);
	}

	if (passes == 1 && expected_out == 1) {
		printf("PASS codec=vp9 res=%ux%u frames=1/1 pass=1/1 sha256_match=%u/1\n",
		       vis_w, vis_h, total_matched);
	} else {
		printf("PASS codec=vp9 res=%ux%u mode=%s frames=%u/%u passes=%u/%u sha256_match=%u/%u pts_mono=ok\n",
		       vis_w, vis_h, mode, expected_out, expected_out, passes, passes,
		       total_matched, expected_out * passes);
	}

	free(ref_hashes);
	free_ivf(&clip);
	return EXIT_SUCCESS;
}
