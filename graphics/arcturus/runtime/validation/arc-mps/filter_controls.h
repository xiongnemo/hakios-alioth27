// SPDX-License-Identifier: MIT
// Compiled only into build.sh --fp32.
#include "filter_model.h"

// Each output probes one 2 x 2 footprint in both pixel and normalised coordinates.
// The two samples use separate sampler objects and share the same texture binding.
static NSString *const filter_source =
    @"\nkernel void linear_pairs(texture2d<float> src [[texture(0)]],"
     " sampler pixel [[sampler(0)]], sampler norm [[sampler(1)]],"
     " device float4 *out [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {"
     " float2 uv=2.0f*float2(p)+1.0f;"
     " uint slot=2u*(p.y*16u+p.x);"
     " out[slot]=src.sample(pixel,uv);"
     " out[slot+1u]=src.sample(norm,uv/float2(32.0f,16.0f)); }\n";

static void
linear_test(const char *name, MTLPixelFormat format, unsigned channels)
{
	report("BEGIN %s", name);
	float input[Height * Width * 4];
	for (unsigned i = 0; i < Width * Height; i++) {
		for (unsigned c = 0; c < channels; ++c)
			input[i * channels + c] = filter_texel(i % Width, i / Width, c);
	}
	id<MTLTexture> src = texture(format, Width, Height, input, channels * 4 * Width);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
	d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear;
	d.sAddressMode = d.tAddressMode = MTLSamplerAddressModeClampToZero;
	d.normalizedCoordinates = NO;
	id<MTLSamplerState> pixel = [device newSamplerStateWithDescriptor:d];
	d.normalizedCoordinates = YES;
	id<MTLSamplerState> norm = [device newSamplerStateWithDescriptor:d];
	if (!pixel || !norm) {
		report("FAIL linear sampler %s", name);
		_exit(2);
	}
	enum { count = Width * Height / 4 };
	id<MTLBuffer> dst = buffer(count * 8 * sizeof(float));
	id<MTLComputeCommandEncoder> e = control(cb, "linear_pairs");
	[e setTexture:src atIndex:0];
	[e setBuffer:dst offset:0 atIndex:0];
	[e setSamplerState:pixel atIndex:0];
	[e setSamplerState:norm atIndex:1];
	dispatch_grid(e, Width / 2, Height / 2);
	finish(cb, name);
	const float *got = dst.contents;
	unsigned bad[2] = {0, 0};
	for (unsigned i = 0; i < count; ++i) {
		for (unsigned c = 0; c < 4; ++c) {
			const float ref = filter_reference(i % (Width / 2), i / (Width / 2), c, channels);
			for (unsigned mode = 0; mode < 2; ++mode)
				bad[mode] += !equalf(got[8 * i + 4 * mode + c], ref);
		}
	}
	report("INFO %s pixel_bad=%u norm_bad=%u first=%.7g,%.7g expected=%.7g",
	    name, bad[0], bad[1], got[0], got[4], filter_reference(0, 0, 0, channels));
	result(name, count * 8, bad[0] + bad[1]);
}
