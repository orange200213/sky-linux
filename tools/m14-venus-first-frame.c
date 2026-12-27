// SPDX-License-Identifier: GPL-2.0-only
/*
 * One-frame stateful V4L2 decoder smoke test for SM4450.
 * Build from a scratch directory (no FFmpeg dependency on the target):
 *
 * ffmpeg -f lavfi -i smptebars=size=320x256:rate=30 -frames:v 1 -pix_fmt yuv420p \
 *   -c:v libx264 -profile:v baseline -level:v 3.0 -qp 20 \
 *   -x264-params keyint=1:threads=1 -bsf:v filter_units=remove_types=6 -f h264 bars.h264
 * ffmpeg -i bars.h264 -frames:v 1 -pix_fmt nv12 -f rawvideo bars.nv12
 * aarch64-linux-gnu-ld -r -b binary bars.h264 bars.nv12 -o bars.o
 * aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror -Wl,-z,noexecstack \
 *   /mnt/d/redmi125g/tools/m14-venus-first-frame.c bars.o -o venus-first-frame
 * ./venus-first-frame /dev/video1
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
#define WIDTH 320
#define HEIGHT 256

extern const unsigned char _binary_bars_h264_start[], _binary_bars_h264_end[];
extern const unsigned char _binary_bars_nv12_start[], _binary_bars_nv12_end[];

struct mapping {
	unsigned char *data;
	size_t length;
};

static int fd;

static void fail(const char *what)
{
	perror(what);
	exit(EXIT_FAILURE);
}

static void check(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL %s\n", what);
		exit(EXIT_FAILURE);
	}
}

static void request(unsigned long cmd, void *arg, const char *name)
{
	int rc;

	do {
		rc = ioctl(fd, cmd, arg);
	} while (rc < 0 && errno == EINTR);
	if (rc < 0)
		fail(name);
}

#define IO(cmd, arg) request(cmd, arg, #cmd)

static void formats(unsigned int type, unsigned int wanted)
{
	struct v4l2_fmtdesc f = { .type = type };
	int found = 0;

	while (!ioctl(fd, VIDIOC_ENUM_FMT, &f)) {
		printf("%s %.4s\n", type == OUT ? "OUTPUT" : "CAPTURE", (char *)&f.pixelformat);
		found |= f.pixelformat == wanted;
		f.index++;
	}
	check(errno == EINVAL && found, "required format missing");
}

static unsigned int allocate(unsigned int type, struct mapping *maps)
{
	struct v4l2_requestbuffers req = {
		.type = type, .memory = V4L2_MEMORY_MMAP, .count = type == CAP ? 8 : 4,
	};

	IO(VIDIOC_REQBUFS, &req);
	check(req.count && req.count <= VIDEO_MAX_FRAME, "invalid REQBUFS count");
	for (unsigned int i = 0; i < req.count; i++) {
		struct v4l2_plane p = {};
		struct v4l2_buffer b = {
			.index = i, .type = type, .memory = V4L2_MEMORY_MMAP,
			.length = 1, .m.planes = &p,
		};

		IO(VIDIOC_QUERYBUF, &b);
		maps[i].length = p.length;
		maps[i].data = mmap(NULL, p.length, PROT_READ | PROT_WRITE,
				    MAP_SHARED, fd, p.m.mem_offset);
		if (maps[i].data == MAP_FAILED)
			fail("mmap");
	}
	printf("%s allocated %u buffers, %zu bytes each\n",
	       type == CAP ? "CAPTURE" : "OUTPUT", req.count, maps[0].length);
	return req.count;
}

static void queue(unsigned int type, unsigned int index, size_t length, size_t used)
{
	struct v4l2_plane p = { .length = length, .bytesused = used };
	struct v4l2_buffer b = {
		.index = index, .type = type, .memory = V4L2_MEMORY_MMAP,
		.length = 1, .m.planes = &p, .field = V4L2_FIELD_NONE,
	};

	if (type == OUT)
		b.timestamp.tv_sec = 1;
	IO(VIDIOC_QBUF, &b);
}

static long long now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		fail("clock_gettime");
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void wait_ready(short events, long long deadline, const char *stage)
{
	struct pollfd p = { .fd = fd, .events = events };
	long long remaining;
	int rc;

	do {
		remaining = deadline - now_ms();
		check(remaining > 0, stage);
		rc = poll(&p, 1, remaining);
	} while (rc < 0 && errno == EINTR);
	if (rc < 0)
		fail("poll");
	if (!(p.revents & events))
		fprintf(stderr, "poll revents=%#x\n", p.revents);
	check(p.revents & events, stage);
}

static size_t compare(const unsigned char *pixels, size_t length, size_t stride)
{
	size_t diff = 0;

	check(stride >= WIDTH && stride <= length / (HEIGHT * 3 / 2), "short NV12 plane");
	for (unsigned int y = 0; y < HEIGHT * 3 / 2; y++)
		for (unsigned int x = 0; x < WIDTH; x++)
			diff += pixels[y * stride + x] != _binary_bars_nv12_start[y * WIDTH + x];
	return diff;
}

int main(int argc, char **argv)
{
	struct v4l2_capability caps = {};
	struct v4l2_event_subscription sub = { .type = V4L2_EVENT_SOURCE_CHANGE };
	struct v4l2_format f = { .type = OUT };
	struct v4l2_pix_format_mplane *mp = &f.fmt.pix_mp;
	struct mapping src[VIDEO_MAX_FRAME], dst[VIDEO_MAX_FRAME];
	struct v4l2_decoder_cmd drain = { .cmd = V4L2_DEC_CMD_STOP };
	struct v4l2_plane input_plane = {};
	struct v4l2_buffer input = {
		.type = OUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &input_plane,
	};
	unsigned int out = OUT, cap = CAP, ns, nd;
	size_t bytes = (uintptr_t)_binary_bars_h264_end - (uintptr_t)_binary_bars_h264_start;
	long long deadline;
	size_t diff;

	setbuf(stdout, NULL);
	check((uintptr_t)_binary_bars_nv12_end - (uintptr_t)_binary_bars_nv12_start ==
	      WIDTH * HEIGHT * 3 / 2 && bytes, "bad embedded test data");
	fd = open(argc > 1 ? argv[1] : "/dev/video1", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		fail("decoder open");
	IO(VIDIOC_QUERYCAP, &caps);
	printf("driver=%s card=%s\n", caps.driver, caps.card);
	check(caps.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE, "not multiplanar m2m");
	formats(OUT, V4L2_PIX_FMT_H264);
	formats(CAP, V4L2_PIX_FMT_NV12);
	IO(VIDIOC_SUBSCRIBE_EVENT, &sub);
	mp->width = WIDTH;
	mp->height = HEIGHT;
	mp->pixelformat = V4L2_PIX_FMT_H264;
	mp->field = V4L2_FIELD_NONE;
	IO(VIDIOC_S_FMT, &f);
	check(mp->pixelformat == V4L2_PIX_FMT_H264, "H264 rejected");
	ns = allocate(out, src);
	check(src[0].length >= bytes, "input too small");
	memcpy(src[0].data, _binary_bars_h264_start, bytes);
	queue(out, 0, src[0].length, bytes);
	printf("STREAMON OUTPUT, %zu bytes Annex B SPS/PPS/IDR\n", bytes);
	IO(VIDIOC_STREAMON, &out);
	deadline = now_ms() + 5000;
	for (;;) {
		struct v4l2_event ev = {};

		wait_ready(POLLPRI, deadline, "waiting for SOURCE_CHANGE");
		IO(VIDIOC_DQEVENT, &ev);
		if (ev.type == V4L2_EVENT_SOURCE_CHANGE)
			break;
	}
	memset(&f, 0, sizeof(f));
	f.type = cap;
	IO(VIDIOC_G_FMT, &f);
	printf("SOURCE_CHANGE %.4s %ux%u stride=%u\n", (char *)&mp->pixelformat,
	       mp->width, mp->height, mp->plane_fmt[0].bytesperline);
	check(mp->pixelformat == V4L2_PIX_FMT_NV12 && mp->width == WIDTH &&
	      mp->height == HEIGHT && mp->num_planes == 1, "unexpected capture layout");
	nd = allocate(cap, dst);
	for (unsigned int i = 0; i < nd; i++)
		queue(cap, i, dst[i].length, 0);
	puts("STREAMON CAPTURE, then DRAIN");
	IO(VIDIOC_STREAMON, &cap);
	IO(VIDIOC_DECODER_CMD, &drain);
	deadline = now_ms() + 5000;
	for (;;) {
		struct v4l2_plane p = {};
		struct v4l2_buffer b = {
			.type = CAP, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p,
		};

		wait_ready(POLLIN, deadline, "waiting for decoded NV12");
		IO(VIDIOC_DQBUF, &b);
		printf("CAPTURE index=%u used=%u offset=%u flags=%#x\n",
		       b.index, p.bytesused, p.data_offset, b.flags);
		check(b.index < nd && p.bytesused <= dst[b.index].length &&
		      p.data_offset <= p.bytesused, "bad CAPTURE payload");
		if (!p.bytesused && !(b.flags & V4L2_BUF_FLAG_LAST))
			continue;
		check(!(b.flags & V4L2_BUF_FLAG_ERROR), "decoder returned an error buffer");
		diff = compare(dst[b.index].data + p.data_offset, p.bytesused - p.data_offset,
			       mp->plane_fmt[0].bytesperline);
		break;
	}
	wait_ready(POLLOUT, now_ms() + 5000, "waiting for input buffer return");
	IO(VIDIOC_DQBUF, &input);
	printf("OUTPUT returned index=%u flags=%#x\n", input.index, input.flags);
	check(input.index == 0 && !(input.flags & V4L2_BUF_FLAG_ERROR), "input buffer error");
	IO(VIDIOC_STREAMOFF, &cap);
	IO(VIDIOC_STREAMOFF, &out);
	for (unsigned int i = 0; i < ns; i++)
		munmap(src[i].data, src[i].length);
	for (unsigned int i = 0; i < nd; i++)
		munmap(dst[i].data, dst[i].length);
	close(fd);
	printf("%s NV12 %ux%u differing bytes=%zu\n", diff ? "FAIL" : "PASS", WIDTH, HEIGHT, diff);
	return diff ? EXIT_FAILURE : EXIT_SUCCESS;
}
