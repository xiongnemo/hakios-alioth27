/* The same integer kernel is tested as C on the host. Four RAW scanlines
 * form one 5008-word R32Uint row, with the original 8 pad bytes per line.
 * The host substitutes only the resource bindings and texture operations. */
#include "camera_gpu.h"
#ifdef ISP_GPU_HOST
#define ISP_PROGRAM(...) __VA_ARGS__
#define ISP_INPUT const uint32_t *
#define ISP_LOAD(x,y) raw[(y)*5008+(x)]
#define ISP_KERNEL static void isp_gpu_pair(ISP_INPUT raw, const int *p, int x, int y, unsigned char *luma, unsigned char *uv, int pitch)
#define ISP_LUMA(x,y,v) luma[(y)*pitch+(x)] = (v)
#define ISP_UV(u,v) uv[(y/2)*pitch+x] = (u); uv[(y/2)*pitch+x+1] = (v)
#else
#define ISP_STRINGIFY(...) #__VA_ARGS__
#define ISP_PROGRAM(...) static const char cam_gpu_source[] = "#include <metal_stdlib>\nusing namespace metal;\n" ISP_STRINGIFY(__VA_ARGS__);
#define ISP_INPUT texture2d<uint, access::read>
#define ISP_LOAD(ix,iy) raw.read(uint2((ix),(iy))).x
#define ISP_KERNEL kernel void cam_raw(ISP_INPUT raw [[texture(0)]], texture2d<uint, access::write> luma [[texture(1)]], texture2d<uint, access::write> uv [[texture(2)]], device const int *p [[buffer(0)]], uint2 tid [[thread_position_in_grid]])
#define ISP_LUMA(x,y,v) luma.write(uint4(uint(v),0,0,0),uint2((x),(y)))
#define ISP_UV(u,v) uv.write(uint4(uint(u),uint(v),0,0),tid)
#endif
#ifdef ISP_GPU_HOST
#define ISP_COORD
#else
#define ISP_COORD int x = tid.x * 2, y = tid.y * 2;
#endif

ISP_PROGRAM(
static inline int cam_saturate(int v, int m) { return v < 0 ? 0 : v > m ? m : v; }
static inline int cam_value(unsigned hi, unsigned lo, int i) {
	int v = (int)(((hi >> (8*i)) & 255u) * 4u + ((lo >> (2*i)) & 3u)) - 64;
	return v < 0 ? 0 : v;
}
ISP_KERNEL {
	ISP_COORD
	int sums[3] = {0,0,0};
	int r = p[9], linear = p[10], card = p[11];
	for (int j = 0; j < 2; ++j) {
		int row = 6032 + (y+j)*53;
		for (int i = 0; i < 2; ++i) {
			int col = 16 + (x+i)*4;
			int v[3] = {0,0,0};
			for (int dy = 0; dy <= linear; ++dy) {
				int cy = p[row] + dy;
				for (int dx = 0; dx <= linear; ++dx) {
					int cx = p[col] + dx, k = (cx>>1)*5;
					int u = (cy & 1)*2504 + (k>>2), shift = (k & 3)*8;
					int b[4];
					for (int line = 0; line < 2; ++line) {
						int a = u + line*1252;
						unsigned w0 = ISP_LOAD(a,cy>>1), w1 = ISP_LOAD(a+1,cy>>1);
						unsigned hi = (w0 >> shift) | (shift ? w1 << ((32-shift)&31) : 0u);
						unsigned lo = w1 >> shift;
						int o = (cx&1)*2;
						b[line*2] = cam_value(hi, lo, o);
						b[line*2+1] = cam_value(hi, lo, o+1);
					}
					int weight = (dx ? p[col+1] : 256-p[col+1]) * (dy ? p[row+1] : 256-p[row+1]);
					v[0] += b[r]*weight;
					v[1] += (b[r^1]+b[r^2])*weight;
					v[2] += b[3-r]*weight;
				}
			}
			for (int c = 0; c < 3; ++c) {
				int g = row+2+c*17+p[col+2];
				int gain = p[g]+(((p[g+1]-p[g])*p[col+3]) >> 12);
				v[c] = (((v[c]+32768)>>16)*gain) >> (c==1 ? 13 : 12);
			}
			int rgb[3];
			for (int c = 0; c < 3; ++c) {
				int t = (p[c*3]*v[0]+p[c*3+1]*v[1]+p[c*3+2]*v[2]+128)>>8;
				rgb[c] = p[65816+cam_saturate(t,4095)];
				sums[c] += rgb[c];
			}
			int l = (19595*rgb[0]+38470*rgb[1]+7471*rgb[2]+32768)>>16;
			if (card) {
				int bar = card - 1;
				l = x+i >= bar && x+i < bar+48 ? 250 : 90+8*(((x+i)/64+5*((y+j)/64)) & 15);
			}
			ISP_LUMA(x+i,y+j,l);
		}
	}
	int u = (-11058*sums[0]-21710*sums[1]+32768*sums[2]+33685503)>>18;
	int v = (32768*sums[0]-27439*sums[1]-5329*sums[2]+33685503)>>18;
	ISP_UV(card ? 128 : cam_saturate(u,255),card ? 128 : cam_saturate(v,255));
}
)
_Static_assert(CAM_Y == 6032 && CAM_GAMMA == 65816 && LSC_W == 17 && LSC_H == 13, "camera compute table ABI");

#undef ISP_INPUT
#undef ISP_KERNEL
#undef ISP_LOAD
#undef ISP_LUMA
#undef ISP_UV
#undef ISP_COORD
#undef ISP_PROGRAM
#undef ISP_STRINGIFY
