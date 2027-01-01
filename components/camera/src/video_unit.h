/*
 * The video unit's encoder from a program of Darwin's (/dev/hakios-video0 and 1, include/board/video.h): one session opened,
 * pictures given to it and taken back, and what it writes -- units behind start codes, as the standards' Annex B has them --
 * turned into what CoreMedia and a movie file want: the parameters apart, and a length of four bytes before every other unit.
 * Nothing here knows CoreMedia, so that it is tested on any computer (workbench/video_unit_test.c).
 */
#ifndef HAKIOS_VIDEO_UNIT_H
#define HAKIOS_VIDEO_UNIT_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../../include/board/video.h"

/* ---- what it writes ---- */

struct video_nal {
	const uint8_t *at;
	uint32_t bytes;
};

/* The next unit from *at on, without its start code and the zeroes behind it. False: no more. */
static inline bool
video_next_nal(const uint8_t *from, uint32_t bytes, uint32_t *at, struct video_nal *n)
{
	uint32_t i = *at, end;

	while (i + 3 <= bytes && !(from[i] == 0 && from[i + 1] == 0 && from[i + 2] == 1)) {
		i++;
	}
	if (i + 3 >= bytes) {
		*at = bytes;
		return false;
	}
	i += 3;
	for (end = i; end + 3 <= bytes && !(from[end] == 0 && from[end + 1] == 0 && from[end + 2] <= 1); end++) {
	}
	if (end + 3 > bytes) {
		end = bytes;
	}
	*at = end;
	while (end > i && from[end - 1] == 0) {         /* (a unit's last byte is never 0) */
		end--;
	}
	n->at = from + i;
	n->bytes = end - i;
	return n->bytes != 0 || video_next_nal(from, bytes, at, n);
}

#define VIDEO_PARAMETERS 3      /* HEVC's video, sequence and picture parameters; H.264 has the last two */
struct video_parts {
	struct video_nal parameter[VIDEO_PARAMETERS];   /* in the picture's own memory; 0 bytes: not there */
	uint32_t bytes;                 /* of the picture with lengths, as written to `to' */
	uint32_t pictures;              /* units of a picture among them */
};

/*
 * A picture as the unit wrote it, into `to' (`room' of them: bytes + 64 always do) with a length of four bytes, the highest
 * first, before each unit. Parameters are only pointed at, delimiters left out. False if it has no unit of a picture, or no room.
 */
static inline bool
video_to_lengths(bool hevc, const uint8_t *from, uint32_t bytes, uint8_t *to, uint32_t room, struct video_parts *p)
{
	struct video_nal n;
	uint32_t at = 0;

	memset(p, 0, sizeof(*p));
	while (video_next_nal(from, bytes, &at, &n)) {
		const unsigned kind = hevc ? n.at[0] >> 1 & 0x3f : n.at[0] & 0x1f;
		const int parameter = hevc ? (kind >= 32 && kind <= 34 ? (int)kind - 32 : -1) : kind == 7 ? 1 : kind == 8 ? 2 : -1;

		if (parameter >= 0) {
			p->parameter[parameter] = n;
			continue;
		}
		if (kind == (hevc ? 35 : 9)) {
			continue;
		}
		if (n.bytes > room || room - n.bytes < p->bytes + 4) {
			return false;
		}
		to[p->bytes] = (uint8_t)(n.bytes >> 24);
		to[p->bytes + 1] = (uint8_t)(n.bytes >> 16);
		to[p->bytes + 2] = (uint8_t)(n.bytes >> 8);
		to[p->bytes + 3] = (uint8_t)n.bytes;
		memcpy(to + p->bytes + 4, n.at, n.bytes);
		p->bytes += 4 + n.bytes;
		p->pictures += hevc ? kind < 32 : kind >= 1 && kind <= 5;
	}
	return p->pictures != 0;
}

/* ---- a session ---- */

struct video_unit {
	int fd;
	struct hakios_video_begin asked;
	uint8_t *room;                  /* an encoded picture, as it came */
};

/* The first of the devices that is free, and with it the unit switched on. 0, or an errno: ENOENT where there is none. */
static inline int
video_unit_have(struct video_unit *u)
{
	int error = ENOENT;

	memset(u, 0, sizeof(*u));
	u->fd = -1;
	for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES && u->fd < 0; i++) {
		char path[32];

		snprintf(path, sizeof(path), HAKIOS_VIDEO_DEVICE, i);
		u->fd = open(path, O_RDWR | O_CLOEXEC);
		error = u->fd < 0 ? errno : 0;
	}
	return error;
}

/* ... and a session of it. EOPNOTSUPP: a size it has not. */
static inline int
video_unit_begin(struct video_unit *u, uint32_t codec, uint32_t width, uint32_t height, uint32_t stride, uint32_t fps_milli, uint32_t bitrate,
    uint32_t key_interval)
{
	int error;

	u->asked = (struct hakios_video_begin){ .version = HAKIOS_VIDEO_VERSION, .codec = codec, .width = width, .height = height, .stride = stride,
		.fps_milli = fps_milli, .bitrate = bitrate, .key_interval = key_interval };
	error = ioctl(u->fd, HAKIOS_VIDEO_BEGIN, &u->asked) != 0 ? errno : (u->room = malloc(u->asked.room)) == NULL ? ENOMEM : 0;
	if (error != 0) {
		close(u->fd);
		u->fd = -1;
	}
	return error;
}

static inline void
video_unit_close(struct video_unit *u)
{
	if (u->fd >= 0) {
		close(u->fd);
	}
	free(u->room);
	u->room = NULL;
	u->fd = -1;
}

static inline int
video_unit_give(struct video_unit *u, uint32_t surface, bool key, uint64_t time)
{
	struct hakios_video_picture p = { surface, key ? HAKIOS_VIDEO_KEY : 0, time };

	return ioctl(u->fd, HAKIOS_VIDEO_PICTURE, &p) != 0 ? errno : 0;
}

/* The next encoded picture into u->room. */
static inline int
video_unit_take(struct video_unit *u, uint32_t wait_ms, struct hakios_video_take *t)
{
	*t = (struct hakios_video_take){ .to = (uint64_t)(uintptr_t)u->room, .room = u->asked.room, .wait_ms = wait_ms };
	return ioctl(u->fd, HAKIOS_VIDEO_TAKE, t) != 0 ? errno : 0;
}

static inline int
video_unit_end(struct video_unit *u)
{
	return ioctl(u->fd, HAKIOS_VIDEO_END) != 0 ? errno : 0;
}

static inline int
video_unit_rate(struct video_unit *u, uint32_t bitrate)
{
	struct hakios_video_set s = { bitrate, 0 };

	return ioctl(u->fd, HAKIOS_VIDEO_SET, &s) != 0 ? errno : 0;
}

#endif /* HAKIOS_VIDEO_UNIT_H */
