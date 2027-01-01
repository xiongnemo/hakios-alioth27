/* Expand one integer program as C in the pixel tests and as MSL for
 * the device. Only A is compiled on the phone in ordinary operation.
 * One R32Uint row is four RAW scanlines, padding included. */
#include "camera_gpu.h"
#include "camera_gpu_raw.h"
_Static_assert(CAM_Y == 6032 && CAM_GAMMA == 65816 && LSC_W == 17 && LSC_H == 13, "camera compute table ABI");
_Static_assert(CAM_LUT == 96272 && CAM_X%16 == 0 && CAM_Y%16 == 0, "camera texture views");

#define ISP_HELPERS \
static inline int cam_saturate(int v, int m) { return v < 0 ? 0 : v > m ? m : v; } \
static inline int cam_value(unsigned hi, unsigned lo, int i) { \
	int v = (int)(((hi >> (8*i)) & 255u) * 4u + ((lo >> (2*i)) & 3u)) - 64; \
	return v < 0 ? 0 : v; \
}
#ifdef ISP_GPU_HOST
ISP_HELPERS
#define ISP_PROGRAM(...) __VA_ARGS__
#define ISP_LOAD(x,y) raw[(y)*5008+(x)]
#define ISP_KERNEL static void ISP_NAME(const uint32_t *raw, const int *p, int x, int y, unsigned char *luma, unsigned char *uv, int pitch)
#define ISP_LUMA(x,y,v) luma[(y)*pitch+(x)] = (v)
#define ISP_UV(u,v) uv[(y/2)*pitch+x] = (u); uv[(y/2)*pitch+x+1] = (v)
#define ISP_COORD
#define ISP_ABI
#define ISP_GUARD if (y >= 1128) return;
typedef struct { int x,y,z,w; } isp_i4;
#define ISP_I4 isp_i4
static inline isp_i4 isp_gpu_texel(const int *p) { return (isp_i4){p[0], p[1], p[2], p[3]}; }
#define ISP_COLUMN(i) isp_gpu_texel(p + CAM_X + (i)*4)
#define ISP_ROW(i,j) isp_gpu_texel(p + CAM_Y + (j)*CAM_ROW_INTS + (i)*4)
#define ISP_GAMMA(i) ((const uint8_t *)(p + CAM_LUT))[i]
#else
#define ISP_STRINGIFY(...) #__VA_ARGS__
#define ISP_PROGRAM(...) static const char ISP_SOURCE[] = "#include <metal_stdlib>\nusing namespace metal;\n" ISP_STRINGIFY(__VA_ARGS__);
#define ISP_LOAD(ix,iy) raw.read(uint2((ix),(iy))).x
#define ISP_OUT texture2d<uint, access::write>
#define ISP_IN texture2d<uint, access::read>
#define ISP_KERNEL kernel void ISP_NAME(ISP_IN raw [[texture(0)]], ISP_OUT luma [[texture(1)]], ISP_OUT uv [[texture(2)]], ISP_BINDINGS uint2 tid [[thread_position_in_grid]])
#define ISP_LUMA(x,y,v) luma.write(uint4(uint(v),0,0,0),uint2((x),(y)))
#define ISP_UV(u,v) uv.write(uint4(uint(u),uint(v),0,0),tid)
#define ISP_COORD int x = tid.x * 2, y = tid.y * 2;
#define ISP_ABI ISP_HELPERS
#define ISP_GUARD if (tid.y >= 564u) return;
#define ISP_I4 int4
#define ISP_COLUMN(i) int4(columns.read(uint2(i,0)))
#define ISP_ROW(i,j) int4(rows.read(uint2(i,j)))
#define ISP_GAMMA(i) int(lut.read(uint2((i)&63,(i)>>6)).x)
#endif

#define ISP_SOURCE cam_gpu_source
#ifdef ISP_GPU_HOST
#define ISP_NAME isp_gpu_pair
#else
#define ISP_NAME cam_raw
#endif
#define ISP_VERSION 0
#include "camera_gpu_pair.h"

#define ISP_SOURCE cam_b_source
#define ISP_NAME cam_b
#define ISP_VERSION 1
#include "camera_gpu_pair.h"

#define ISP_SOURCE cam_c_source
#define ISP_NAME cam_c
#define ISP_VERSION 2
#include "camera_gpu_pair.h"

#define ISP_SOURCE cam_d_source
#define ISP_NAME cam_d
#define ISP_VERSION 3
#include "camera_gpu_pair.h"

#define ISP_SOURCE cam_e_source
#define ISP_NAME cam_e
#define ISP_VERSION 4
#include "camera_gpu_pair.h"

#ifndef ISP_GPU_HOST
/* F. Only the private scratch views are ever bound for output. An
 * externally supplied impossible match keeps the RAW loads live. No
 * pixel is written on the read probe (match[0] = 65536). */
#define ISP_SOURCE cam_read_source
ISP_PROGRAM(
kernel void cam_read(ISP_IN raw [[texture(0)]], ISP_OUT scratch [[texture(1)]],
    device const int *p [[buffer(0)]], constant int *match [[buffer(1)]], uint2 tid [[thread_position_in_grid]]) {
	ISP_COORD
	unsigned sum = 0;
	int linear = p[10];
	for (int j = 0; j < 2; ++j) {
		for (int i = 0; i < 2; ++i) {
			for (int dy = 0; dy <= linear; ++dy) {
				int cy = p[6032+(y+j)*53] + dy;
				for (int dx = 0; dx <= linear; ++dx) {
					int cx = p[16+(x+i)*4] + dx;
					int a = (cy & 1)*2504 + (((cx>>1)*5)>>2);
					sum += ISP_LOAD(a,cy>>1) + ISP_LOAD(a+1,cy>>1);
					sum += ISP_LOAD(a+1252,cy>>1) + ISP_LOAD(a+1253,cy>>1);
				}
			}
		}
	}
	if ((sum & 65535u) == uint(match[0])) scratch.write(uint4(0,0,0,0),tid);
}
)
#undef ISP_SOURCE
#define ISP_SOURCE cam_write_source
ISP_PROGRAM(
kernel void cam_write(ISP_OUT luma [[texture(1)]], ISP_OUT uv [[texture(2)]], uint2 tid [[thread_position_in_grid]]) {
	ISP_COORD
	ISP_LUMA(x,y,90);
	ISP_LUMA(x+1,y,90);
	ISP_LUMA(x,y+1,90);
	ISP_LUMA(x+1,y+1,90);
	ISP_UV(128,128);
}
)
#undef ISP_SOURCE
#undef ISP_OUT
#undef ISP_IN
#undef ISP_STRINGIFY
#endif
#undef ISP_HELPERS
#undef ISP_LOAD
#undef ISP_KERNEL
#undef ISP_LUMA
#undef ISP_UV
#undef ISP_COORD
#undef ISP_PROGRAM
#undef ISP_ABI
#undef ISP_GUARD
#undef ISP_I4
#undef ISP_COLUMN
#undef ISP_ROW
#undef ISP_GAMMA
