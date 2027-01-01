#ifndef CAMERA_GPU_LIVE_H
#define CAMERA_GPU_LIVE_H
#include "camera_gpu.h"
#include "../../../include/board/camera_map.h"
enum cam_result {
	CAM_PREPARING, CAM_INTERMEDIATE, CAM_RENDERED, CAM_FALLBACK, CAM_UNCONFIRMED
};
/* Metal and the first six absolute times use CLOCK_UPTIME_RAW seconds.
 * A nonzero GPUStartTime alone can be a host bound. */
struct cam_gpu_time {
	double commit, submit, accepted, start, end, told;
	double import_ms, dispatch_ms;
	uint32_t fence;
	bool sampled;
};
void cam_gpu_warm(void);
enum cam_result cam_gpu_run(int, const struct hakios_camera_lease *, const struct isp *, CVPixelBufferRef, int, const char **, struct cam_gpu_time *);
#endif
