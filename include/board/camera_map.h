/*
 * A camera on the K40 that returns a read-only, single-frame lease.
 */
#ifndef HAKIOS_CAMERA_MAP_H
#define HAKIOS_CAMERA_MAP_H

#ifndef _SYS_HAKIOS_CAMERA_H_
#include "camera.h"
#endif

#define HAKIOS_CAMERA_LOAN_UID 501u   /* private /dev/hakios-camera, mode 0600 */
#define HAKIOS_CAMERA_LOAN     0x81u  /* unused field of a header-only read */
/* Pair BEGIN and END around an asynchronous camera reader. Same token
 * and slot as RELEASE. END means the fence was seen or nothing submitted. */
#define HAKIOS_CAMERA_GPU      6u     /* d: retained output surface ID on begin, 0 on end */
#define HAKIOS_CAMERA_RELEASE  5u     /* a/b: token low/high, c: slot, d: 0 */
#define HAKIOS_CAMERA_SLOTS    3u
#define HAKIOS_CAMERA_RAW      (5008u * 3000u)
#define HAKIOS_CAMERA_FRONT_RAW (3248u * 1940u)
#define HAKIOS_CAMERA_WIDE_RAW (4112u * 2464u)
#define HAKIOS_CAMERA_PAGE     16384u

struct hakios_camera_lease {
	struct hakios_camera_frame frame;
	uint64_t address, token;
	uint32_t bytes, slot;
};

_Static_assert(sizeof(struct hakios_camera_lease) == 144, "camera lease ABI");

/* The RAW bytes of one frame of a K40 module, by its number in the headers (Android's: 0 main, 1 front, 2 ultra-wide). */
static inline uint32_t
hakios_camera_raw_bytes(uint32_t sensor)
{
	return sensor == 2 ? HAKIOS_CAMERA_WIDE_RAW : sensor == 1 ? HAKIOS_CAMERA_FRONT_RAW : HAKIOS_CAMERA_RAW;
}

static inline int
hakios_camera_loan_shape(const struct hakios_camera_frame *f)
{
	for (unsigned i = 0; i < 8; ++i) if (f->magic[i] != HAKIOS_CAMERA_MAGIC[i]) return 0;
	if (f->unused != HAKIOS_CAMERA_LOAN || f->header_bytes != sizeof(*f) || f->format != 1) return 0;
	if (f->sensor == 1)
		return f->width == 2592 && f->height == 1940 && f->stride == 3248 &&
		    f->bayer == 2 && f->gain_unity == 32 && f->gain_max == 512 && f->margin == 40 &&
		    f->frame_lines_min == 2064 && f->line_ns == 16080 && f->focus == HAKIOS_CAMERA_NO_FOCUS &&
		    f->upside_down == 1 && f->darwin_back == 0 && f->darwin_front == 1 &&
		    f->chip[0] == 'S' && f->chip[1] == '5' && f->chip[2] == 'K' && f->chip[3] == '3' &&
		    f->chip[4] == 'T' && f->chip[5] == '2' && !f->chip[6];
	/* (the module's one mode: 2506 lines at 30.020 frames a second, so 13292 ns a line) */
	if (f->sensor == 2)
		return f->width == 3280 && f->height == 2464 && f->stride == 4112 &&
		    f->bayer == 0 && f->gain_unity == 256 && f->gain_max == 4096 && f->margin == 40 &&
		    f->frame_lines_min == 2506 && f->line_ns == 13292 && f->focus == HAKIOS_CAMERA_NO_FOCUS &&
		    f->upside_down == 0 && f->darwin_back == 0 &&
		    f->chip[0] == 'I' && f->chip[1] == 'M' && f->chip[2] == 'X' && f->chip[3] == '3' &&
		    f->chip[4] == '5' && f->chip[5] == '5' && !f->chip[6];
	return f->sensor == 0 && f->width == 4000 && f->height == 3000 && f->stride == 5008 &&
	    f->bayer <= 3 && f->gain_unity && f->line_ns &&
	    f->chip[0] == 'I' && f->chip[1] == 'M' && f->chip[2] == 'X' && f->chip[3] == '5' &&
	    f->chip[4] == '8' && f->chip[5] == '2' && !f->chip[6];
}

static inline int
hakios_camera_lease_valid(const struct hakios_camera_lease *l)
{
	return hakios_camera_loan_shape(&l->frame) && l->token && l->slot < HAKIOS_CAMERA_SLOTS &&
	    l->bytes == hakios_camera_raw_bytes(l->frame.sensor) &&
	    l->address && !(l->address & (HAKIOS_CAMERA_PAGE - 1)) &&
	    l->address <= UINT64_MAX - l->bytes;
}

#endif
