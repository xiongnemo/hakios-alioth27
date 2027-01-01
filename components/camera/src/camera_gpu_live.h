#ifndef CAMERA_GPU_LIVE_H
#define CAMERA_GPU_LIVE_H
#include "camera_gpu.h"
#include "../../../include/board/camera_map.h"
enum cam_result {
	CAM_PREPARING, CAM_INTERMEDIATE, CAM_RENDERED, CAM_FALLBACK, CAM_UNCONFIRMED
};
void cam_gpu_warm(void);
enum cam_result cam_gpu_run(int, const struct hakios_camera_lease *, const struct isp *, CVPixelBufferRef, int, const char **);
#endif
