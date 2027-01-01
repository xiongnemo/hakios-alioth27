/* Template, intentionally included once per pipeline. A is the host baseline.
 * C and E read table textures. E also reuses RAW words for the 2x crop. */
#if ISP_VERSION == 2 || ISP_VERSION == 4
#define ISP_BINDINGS constant int *p [[buffer(0)]], ISP_IN columns [[texture(3)]], ISP_IN rows [[texture(4)]], ISP_IN lut [[texture(5)]],
#define ISP_TABLES \
	ISP_I4 x0 = ISP_COLUMN(x), x1 = ISP_COLUMN(x+1); \
	ISP_I4 y0 = ISP_ROW(17,y), y1 = ISP_ROW(17,y+1);
#define ISP_ROW_BASE
#define ISP_AXES \
	ISP_I4 col = i ? x1 : x0, row = j ? y1 : y0;
#define ISP_X col.x
#define ISP_Y row.x
#define ISP_FX col.y
#define ISP_FY row.y
#define ISP_GAINS \
	ISP_I4 left = ISP_ROW(col.z,y+j), right = ISP_ROW(col.z+1,y+j);
#define ISP_GAIN \
	int a0 = c == 0 ? left.x : c == 1 ? left.y : left.z; \
	int a1 = c == 0 ? right.x : c == 1 ? right.y : right.z; \
	int gain = a0 + (((a1-a0)*col.w) >> 12);
#define ISP_LOOKUP int index = cam_saturate(t,4095); rgb[c] = ISP_GAMMA(index);
#define ISP_BASES ISP_RAW_PREP(x0.x,x1.x,y0.x,y1.x,linear)
#else
#define ISP_BINDINGS device const int *p [[buffer(0)]],
#define ISP_TABLES
#define ISP_ROW_BASE int row = 6032 + (y+j)*53;
#define ISP_AXES int col = 16 + (x+i)*4;
#define ISP_X p[col]
#define ISP_Y p[row]
#define ISP_FX p[col+1]
#define ISP_FY p[row+1]
#define ISP_GAINS
#define ISP_GAIN \
	int g = row+2+c*17+p[col+2]; \
	int gain = p[g]+(((p[g+1]-p[g])*p[col+3]) >> 12);
#define ISP_LOOKUP rgb[c] = p[65816+cam_saturate(t,4095)];
#define ISP_BASES ISP_RAW_PREP(p[16+x*4],p[16+(x+1)*4],p[6032+y*53],p[6032+(y+1)*53],linear)
#endif

#if ISP_VERSION == 4
#define ISP_PREP ISP_BASES
#define ISP_UNPACK int cx = ISP_X + dx; int b[4]; ISP_RAW_UNPACK(cx,cy,b)
#else
#define ISP_PREP
#define ISP_UNPACK \
	int cx = ISP_X + dx, k = (cx>>1)*5; \
	int u = (cy & 1)*2504 + (k>>2), shift = (k & 3)*8; \
	int b[4]; \
	for (int line = 0; line < 2; ++line) { \
		int a = u + line*1252; \
		unsigned w0 = ISP_LOAD(a,cy>>1), w1 = ISP_LOAD(a+1,cy>>1); \
		unsigned hi = (w0 >> shift) | (shift ? w1 << ((32-shift)&31) : 0u); \
		unsigned lo = w1 >> shift; \
		int o = (cx&1)*2; \
		b[line*2] = cam_value(hi, lo, o); \
		b[line*2+1] = cam_value(hi, lo, o+1); \
	}
#endif
#if ISP_VERSION
#define ISP_TAIL ISP_GUARD
#else
#define ISP_TAIL
#endif

/* Same rounded BT.601 coefficients as render_nv12_nearest and
 * render_nv12_bilinear. Chroma is computed on the sum of four pixels. */
#ifdef ISP_VIDEO
#define ISP_LUMA_SUM (16829*rgb[0]+33039*rgb[1]+6416*rgb[2]+(16<<16)+32768)
#define ISP_U_SUM (-9714*sums[0]-19070*sums[1]+28784*sums[2]+33685503)
#define ISP_V_SUM (28784*sums[0]-24103*sums[1]-4681*sums[2]+33685503)
#else
#define ISP_LUMA_SUM (19595*rgb[0]+38470*rgb[1]+7471*rgb[2]+32768)
#define ISP_U_SUM (-11058*sums[0]-21710*sums[1]+32768*sums[2]+33685503)
#define ISP_V_SUM (32768*sums[0]-27439*sums[1]-5329*sums[2]+33685503)
#endif

ISP_PROGRAM(
ISP_ABI
ISP_KERNEL {
	ISP_TAIL
	ISP_COORD
	int sums[3] = {0,0,0};
	int r = p[9], linear = p[10], card = p[11];
	ISP_TABLES
	ISP_PREP
	for (int j = 0; j < 2; ++j) {
		ISP_ROW_BASE
		for (int i = 0; i < 2; ++i) {
			ISP_AXES
			int v[3] = {0,0,0};
			for (int dy = 0; dy <= linear; ++dy) {
				int cy = ISP_Y + dy;
				for (int dx = 0; dx <= linear; ++dx) {
					ISP_UNPACK
					int weight = (dx ? ISP_FX : 256-ISP_FX) * (dy ? ISP_FY : 256-ISP_FY);
					v[0] += b[r]*weight;
					v[1] += (b[r^1]+b[r^2])*weight;
					v[2] += b[3-r]*weight;
				}
			}
			ISP_GAINS
			for (int c = 0; c < 3; ++c) {
				ISP_GAIN
				v[c] = (((v[c]+32768)>>16)*gain) >> (c==1 ? 13 : 12);
			}
			int rgb[3];
			for (int c = 0; c < 3; ++c) {
				int t = (p[c*3]*v[0]+p[c*3+1]*v[1]+p[c*3+2]*v[2]+128)>>8;
				ISP_LOOKUP
				sums[c] += rgb[c];
			}
			int l = ISP_LUMA_SUM>>16;
			if (card) {
				int bar = card - 1;
				l = x+i >= bar && x+i < bar+48 ? 250 : 90+8*(((x+i)/64+5*((y+j)/64)) & 15);
			}
			ISP_LUMA(x+i,y+j,l);
		}
	}
	int u = ISP_U_SUM>>18;
	int v = ISP_V_SUM>>18;
	ISP_UV(card ? 128 : cam_saturate(u,255),card ? 128 : cam_saturate(v,255));
}
)
#undef ISP_LUMA_SUM
#undef ISP_U_SUM
#undef ISP_V_SUM
#undef ISP_BINDINGS
#undef ISP_TABLES
#undef ISP_AXES
#undef ISP_ROW_BASE
#undef ISP_X
#undef ISP_Y
#undef ISP_FX
#undef ISP_FY
#undef ISP_GAINS
#undef ISP_GAIN
#undef ISP_LOOKUP
#undef ISP_BASES
#undef ISP_PREP
#undef ISP_UNPACK
#undef ISP_TAIL
#undef ISP_SOURCE
#undef ISP_NAME
#undef ISP_VERSION
