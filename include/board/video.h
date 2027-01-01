/*
 * /dev/hakios-video0 and /dev/hakios-video1: the SM8250's video unit for Darwin (boot-arg venus=2; the kernel's
 * bsd/dev/board/venus_service.h). Each is one session of the encoder, and is open once at a time (EBUSY).
 *
 *   open()   switches the unit on if it is not (a third of a second), or says that it cannot be had: EIO, ENXIO
 *   BEGIN    the codec, the pictures' size and how a line of them lies in memory
 *   PICTURE  an IOSurface of that size, 420v or 420f, encoded from where it lies: nothing is copied. It is held until it is done.
 *            EAGAIN: as many as there is room for are on their way. EOPNOTSUPP: its memory is not laid out as the unit reads it
 *   TAKE     the next encoded picture, in the order they were given, copied out (that is the one copy, of some ten kilobytes).
 *            EAGAIN: none within that time. ENOSPC: `room' is too small, and nothing is lost: `bytes' says how much it takes
 *   SET      another bit rate, from the next picture on
 *   END      everything given is encoded and waits for TAKE; PICTURE is refused from then on
 *   close()  ends the session, whatever it was doing
 *
 * ENXIO: the unit is not there, or has failed too often in this run. EIO: this session has failed; close it.
 * What comes is as the standards' Annex B has it, each unit behind a start code; a picture that needs no other brings the
 * parameters with it.
 */
#ifndef _SYS_HAKIOS_VIDEO_H_
#define _SYS_HAKIOS_VIDEO_H_

#include <stdint.h>
#include <sys/ioccom.h>

#define HAKIOS_VIDEO_DEVICES    2
#define HAKIOS_VIDEO_DEVICE     "/dev/hakios-video%u"
#define HAKIOS_VIDEO_VERSION    1u

enum { HAKIOS_VIDEO_H264 = 1, HAKIOS_VIDEO_HEVC = 2 };
#define HAKIOS_VIDEO_KEY        1u      /* PICTURE: encode it so that it needs no other. TAKE: it is one of those */

struct hakios_video_begin {
	uint32_t        version;        /* HAKIOS_VIDEO_VERSION */
	uint32_t        codec;
	uint32_t        width, height;  /* pixels */
	uint32_t        stride;         /* bytes from one line to the next, in both planes: a multiple of 128 */
	uint32_t        fps_milli;      /* pictures a second, a thousandfold */
	uint32_t        bitrate;        /* bits a second */
	uint32_t        key_interval;   /* a picture that needs no other after so many; 0: only the first and where PICTURE asks */
	uint32_t        room;           /* back: no encoded picture is longer */
	uint32_t        places;         /* back: so many pictures may be on their way */
};
struct hakios_video_picture {
	uint32_t        surface;        /* the IOSurface's ID */
	uint32_t        flags;
	uint64_t        time;           /* microseconds; comes back with the encoded picture */
};
struct hakios_video_take {
	uint64_t        to;             /* where it is copied */
	uint32_t        room;
	uint32_t        wait_ms;
	uint32_t        bytes;          /* back */
	uint32_t        flags;          /* back */
	uint64_t        time;           /* back */
	uint32_t        last;           /* back: 1 after END, when there is nothing more to come (and nothing was copied) */
	uint32_t        unused;
};
struct hakios_video_set {
	uint32_t        bitrate;
	uint32_t        unused;
};

#define HAKIOS_VIDEO_BEGIN      _IOWR('V', 1, struct hakios_video_begin)
#define HAKIOS_VIDEO_PICTURE    _IOW('V', 2, struct hakios_video_picture)
#define HAKIOS_VIDEO_TAKE       _IOWR('V', 3, struct hakios_video_take)
#define HAKIOS_VIDEO_SET        _IOW('V', 4, struct hakios_video_set)
#define HAKIOS_VIDEO_END        _IO('V', 5)

_Static_assert(sizeof(struct hakios_video_begin) == 40 && sizeof(struct hakios_video_picture) == 16 &&
    sizeof(struct hakios_video_take) == 40, "the kernel and the Darwin side are built apart");

#endif /* _SYS_HAKIOS_VIDEO_H_ */
