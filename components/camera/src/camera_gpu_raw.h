/* D/E. One thread covers two columns and two rows of output.
 * 1x: source step 2000/1504 or 1500/1128, rounded down, so adjacent
 * cells differ by 1 or 2 (the X table uses a 16.16 step). 2x: half
 * that, so 0 or 1. The extra bilinear tap at 2x makes the span at
 * most 2 either way. Video at 2x has an even smaller source step
 * (1000/1920 in X). Reversal only swaps the two bases. Thus there
 * are at most 3 Bayer rows and 2 adjacent RAW10 groups per line.
 *
 * Group q starts at byte 5*q and consumes two words. The next starts
 * one word later, except at byte offset 3, where it starts two later.
 * Keep the four high bytes of each group and both fifth bytes per line.
 * No arrays indexed by a varying thread coordinate. */
#define ISP_RAW_LINE(cy_,line_,a_,b_,tails_) { \
	int addr = ((cy_) & 1)*2504 + (line_)*1252 + (raw_k>>2); \
	unsigned w0 = ISP_LOAD(addr,(cy_)>>1); \
	unsigned w1 = ISP_LOAD(addr+1,(cy_)>>1); \
	a_ = (w0 >> raw_s) | (raw_s ? w1 << ((32-raw_s)&31) : 0u); \
	tails_ = (w1 >> raw_s) & 255u; \
	if (raw_two) { \
		unsigned w2 = ISP_LOAD(addr+2,(cy_)>>1); \
		unsigned next = raw_s == 24 ? w2 : w1; \
		unsigned last = raw_s == 24 ? ISP_LOAD(addr+3,(cy_)>>1) : w2; \
		int shift = (raw_s+8)&31; \
		b_ = (next >> shift) | (shift ? last << ((32-shift)&31) : 0u); \
		tails_ |= ((last >> shift) & 255u) << 8; \
	} \
}
#define ISP_RAW_ROW(cy_,dst_) { \
	unsigned lt0, lt1; \
	ISP_RAW_LINE(cy_,0,dst_.a0,dst_.b0,lt0) \
	ISP_RAW_LINE(cy_,1,dst_.a1,dst_.b1,lt1) \
	dst_.tails = lt0 | (lt1 << 16); \
}
#define ISP_RAW_PREP(xa_,xb_,ya_,yb_,linear_) \
	int raw_xa = (xa_), raw_xb = (xb_), raw_ya = (ya_), raw_yb = (yb_); \
	int raw_q = (raw_xa < raw_xb ? raw_xa : raw_xb)>>1; \
	int raw_two = (((raw_xa > raw_xb ? raw_xa : raw_xb)+(linear_))>>1) != raw_q; \
	int raw_k = raw_q*5, raw_s = (raw_k & 3)*8; \
	int raw_first = raw_ya < raw_yb ? raw_ya : raw_yb; \
	int raw_last = (raw_ya > raw_yb ? raw_ya : raw_yb)+(linear_); \
	struct raw_pair { unsigned a0, a1, b0, b1, tails; }; \
	struct raw_pair raw_f = {0,0,0,0,0}, raw_l = {0,0,0,0,0}, raw_m = {0,0,0,0,0}; \
	ISP_RAW_ROW(raw_first,raw_f) \
	ISP_RAW_ROW(raw_last,raw_l) \
	if ((linear_) && raw_last - raw_first == 2) ISP_RAW_ROW(raw_first+1,raw_m)
#define ISP_RAW_UNPACK(cx_,cy_,out_) { \
	struct raw_pair pair = (cy_) == raw_first ? raw_f : (cy_) == raw_last ? raw_l : raw_m; \
	int second = ((cx_) >> 1) != raw_q, offset = ((cx_) & 1)*2; \
	unsigned h0 = second ? pair.b0 : pair.a0, h1 = second ? pair.b1 : pair.a1; \
	unsigned lows = pair.tails >> (second*8); \
	out_[0] = cam_value(h0,lows,offset); \
	out_[1] = cam_value(h0,lows,offset+1); \
	out_[2] = cam_value(h1,lows>>16,offset); \
	out_[3] = cam_value(h1,lows>>16,offset+1); \
}
