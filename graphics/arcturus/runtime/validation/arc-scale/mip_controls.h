// SPDX-License-Identifier: MIT
#pragma once
#include "mip_reference.h"

// One dispatch reads the same texture using three dynamic sampler bindings.
static NSString *const mip_source =
    @"\nkernel void compare_mips(texture2d<float> tex [[texture(0)]], sampler intra [[sampler(0)]],"
     " sampler tri [[sampler(1)]], sampler limited [[sampler(2)]],"
     " constant float4 *coords [[buffer(0)]], device float4 *out [[buffer(1)]],"
     " uint i [[thread_position_in_grid]]) { float4 p=coords[i];"
     " out[3u*i]=tex.sample(intra,p.xy,level(p.z));"
     " out[3u*i+1u]=tex.sample(tri,p.xy,level(p.w));"
     " out[3u*i+2u]=tex.sample(limited,p.xy,level(p.w)); }\n";

static id<MTLTexture>
mip_texture(const char *name, MTLPixelFormat format, unsigned channels)
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
	    width:MipWidth height:MipHeight mipmapped:YES];
	desc.storageMode = MTLStorageModeShared;
	desc.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> tex = [device newTextureWithDescriptor:desc];
	if (tex.mipmapLevelCount != MipLevels) {
		report("FAIL %s texture levels=%lu", name, (unsigned long)tex.mipmapLevelCount);
		_exit(2);
	}
	float pixels[MipWidth * MipHeight * 4], copy[MipWidth * MipHeight * 4];
	for (unsigned l = 0; l < MipLevels; ++l) {
		unsigned w = mip_span(MipWidth, l), h = mip_span(MipHeight, l);
		for (unsigned y = 0; y < h; ++y)
			for (unsigned x = 0; x < w; ++x)
				for (unsigned c = 0; c < channels; ++c)
					pixels[(y * w + x) * channels + c] = mip_value(l, x, y, c);
		MTLRegion region = MTLRegionMake2D(0, 0, w, h);
		unsigned pitch = w * channels * sizeof(float);
		[tex replaceRegion:region mipmapLevel:l withBytes:pixels bytesPerRow:pitch];
		memset(copy, 0xff, pitch * h);
		[tex getBytes:copy bytesPerRow:pitch fromRegion:region mipmapLevel:l];
		if (memcmp(copy, pixels, pitch * h)) {
			report("FAIL %s upload level=%u", name, l);
			_exit(2);
		}
	}
	return tex;
}

static void
mip_checks(id<MTLLibrary> lib)
{
	NSError *error = nil;
	id<MTLFunction> fn = [lib newFunctionWithName:@"compare_mips"];
	id<MTLComputePipelineState> pipeline = fn ? [device newComputePipelineStateWithFunction:fn error:&error] : nil;
	if (!pipeline) {
		report("FAIL mips compile code=%ld %.96s", (long)error.code, error.localizedDescription.UTF8String ?: "");
		_exit(2);
	}
	float points[MipPoints][4];
	for (unsigned i = 0; i < MipPoints; ++i) mip_point(i, points[i]);
	MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
	d.sAddressMode = d.tAddressMode = MTLSamplerAddressModeClampToEdge;
	d.normalizedCoordinates = YES;
	d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear;
	d.mipFilter = MTLSamplerMipFilterNearest;
	id<MTLSamplerState> intra = [device newSamplerStateWithDescriptor:d];
	d.mipFilter = MTLSamplerMipFilterLinear;
	id<MTLSamplerState> tri = [device newSamplerStateWithDescriptor:d];
	id<MTLBuffer> out = [device newBufferWithLength:MipWords * sizeof(float) options:MTLResourceStorageModeShared];
	if (!intra || !tri || !out.contents) {
		report("FAIL mips setup");
		_exit(2);
	}
	static const struct {
		const char *name;
		MTLPixelFormat format;
		unsigned channels;
	} formats[] = {
	    {"mip_r32", MTLPixelFormatR32Float, 1},
	    {"mip_rg32", MTLPixelFormatRG32Float, 2},
	    {"mip_rgba32", MTLPixelFormatRGBA32Float, 4},
	};
	for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); ++f) {
		const char *name = formats[f].name;
		report("BEGIN %s", name);
		id<MTLTexture> in = mip_texture(name, formats[f].format, formats[f].channels);
		memset(out.contents, 0xff, MipWords * sizeof(float));
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
		if (!e) {
			report("FAIL %s encoder", name);
			_exit(2);
		}
		[e setComputePipelineState:pipeline];
		[e setTexture:in atIndex:0];
		[e setSamplerState:intra atIndex:0];
		[e setSamplerState:tri atIndex:1];
		[e setSamplerState:tri lodMinClamp:1 lodMaxClamp:3 atIndex:2];
		[e setBytes:points length:sizeof(points) atIndex:0];
		[e setBuffer:out offset:0 atIndex:1];
		[e dispatchThreadgroups:MTLSizeMake(MipPoints / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
		[e endEncoding];
		finish(cb, name);
		const float *got = out.contents;
		unsigned bad[MipPaths] = {0}, first = MipWords;
		float want = 0;
		for (unsigned i = 0; i < MipPoints; ++i) {
			for (unsigned path = 0; path < MipPaths; ++path) {
				for (unsigned c = 0; c < 4; ++c) {
					const unsigned j = (i * MipPaths + path) * 4 + c;
					float ref = mip_reference(points[i], path, c, formats[f].channels);
					if (equalf(got[j], ref)) continue;
					++bad[path];
					if (first == MipWords) {
						first = j;
						want = ref;
					}
				}
			}
		}
		report("INFO %s levels=%u points=%u within_bad=%u cross_bad=%u clamp_bad=%u first=%u got=%.8g want=%.8g",
		    name, MipLevels, MipPoints, bad[0], bad[1], bad[2], first, first < MipWords ? got[first] : 0, want);
		result(name, MipWords, bad[0] + bad[1] + bad[2]);
	}
}
