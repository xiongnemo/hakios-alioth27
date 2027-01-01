/* The motion picture only, from a read-only IMX582 lease. One table
 * written straight into a shared Metal buffer. All indices are in ints. */
#ifndef HAKIOS_CAMERA_GPU_H
#define HAKIOS_CAMERA_GPU_H
#include "camera_isp.h"
enum {
	CAM_W = 1504, CAM_H = 1128,
	CAM_X = 16, CAM_Y = CAM_X + CAM_W * 4,
	CAM_GAMMA = CAM_Y + CAM_H * 53, CAM_WORDS = CAM_GAMMA + 4096,
	/* C/E. Shared buffer texture views. Offsets in words, rows in
	 * 20 RGBA32 texels (17 gains, row position/weight and pad). */
	CAM_ROW_INTS = 20 * 4,
	CAM_LUT = CAM_Y + CAM_H * CAM_ROW_INTS, CAM_TEXTURE_WORDS = CAM_LUT + 4096/4
};
bool isp_gpu_params(int *p, const struct isp *isp, const struct hakios_camera_frame *f);
bool isp_gpu_tables(int *p, const struct isp *isp, const struct hakios_camera_frame *f);
#endif
