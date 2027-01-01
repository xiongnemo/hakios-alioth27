/*
 * An IOSurface's two planes for the video unit (board/venus_service.h), which reads them where they lie: the surface is held
 * until the unit is through with it, and nothing of it is copied.
 */
#include <IOKit/IOLib.h>
#include "MiniIOSurface.h"

extern "C" {
struct hakios_video_shape {
	uint32_t width, height;
	struct { vm_offset_t at; uint32_t stride, lines; } plane[2];
};
void *hakios_video_hold(uint32_t sid, struct hakios_video_shape *to);
void hakios_video_drop(void *held);
}

#define VIDEO_GPU_WAIT_MS       200     /* the GPU may still be drawing the picture */

void *
hakios_video_hold(uint32_t sid, struct hakios_video_shape *to)
{
	MiniIOSurface *s = MiniIOSurfaceCopy(sid);

	if (s == NULL) {
		return NULL;
	}
	const bool nv12 = s->info.pixelFormat == '420v' || s->info.pixelFormat == '420f';

	if (!nv12 || s->ubwcOwner || s->info.planeCount != 2 || !MiniIOSurfaceDrawn(s, VIDEO_GPU_WAIT_MS)) {
		MiniIOSurfaceDrop(s);
		return NULL;
	}
	to->width = s->planes[0].width;
	to->height = s->planes[0].height;
	for (unsigned i = 0; i < 2; i++) {
		const struct minisurf_plane *p = &s->planes[i];

		if (p->bytesPerRow == 0 || p->height == 0 || !s->holds(p->offset, (uint64_t)p->bytesPerRow * p->height)) {
			MiniIOSurfaceDrop(s);
			return NULL;
		}
		to->plane[i].at = (vm_offset_t)s->pixels() + p->offset;
		to->plane[i].stride = p->bytesPerRow;
		to->plane[i].lines = p->height;
	}
	return s;
}

void
hakios_video_drop(void *held)
{
	MiniIOSurfaceDrop(static_cast<MiniIOSurface *>(held));
}
