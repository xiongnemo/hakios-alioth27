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
	bool sampled, probe_ok;
	unsigned trial;
	double probe_ms;
};
/* Steps 1..1080 for each integer zoom. Step zero is ordinary A.
 * F is still A on screen, with a second, offscreen command. */
enum { CAM_A, CAM_B, CAM_C, CAM_D, CAM_E, CAM_F, CAM_READ, CAM_WRITE, CAM_PIPELINES };
enum { CAM_WINDOW = 60, CAM_TURN = 6*CAM_WINDOW, CAM_TRIAL = 3*CAM_TURN };
static inline unsigned cam_trial_pass(unsigned step) { return step ? (step-1) % CAM_TURN / CAM_WINDOW : CAM_A; }
static inline unsigned cam_trial_turn(unsigned step) { return step ? 1 + (step-1) / CAM_TURN : 0; }
static inline unsigned cam_trial_live(unsigned step)
{
	unsigned k = cam_trial_pass(step);
	return k == CAM_F ? CAM_A : k;
}
static inline unsigned cam_trial_probe(unsigned step)
{
	return cam_trial_pass(step) == CAM_F ? (step & 1 ? CAM_READ : CAM_WRITE) : 0;
}
static inline bool cam_trial_tables(unsigned step)
{
	return cam_trial_pass(step) == CAM_C || cam_trial_pass(step) == CAM_E;
}
void cam_gpu_warm(bool trial);
enum cam_result cam_gpu_run(int, const struct hakios_camera_lease *, const struct isp *, CVPixelBufferRef, int, unsigned, const char **, struct cam_gpu_time *);
#endif
