/* A650 sampler trial. Run only in a RAM image, before enabling tight rows in
 * a compositor. Every block, including the guard pages, is valid ASTC LDR. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

@protocol AstcImport <NSObject>
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length
    descriptor:(MTLTextureDescriptor *)descriptor deallocator:(void (^)(void *, NSUInteger))deallocator;
@end

enum { cols = 270, rows = 600, blocks = cols * rows, bytes = (5120 * rows + 16383) & ~16383 };

static unsigned
pattern(unsigned i)
{
	/* Make consecutive rows distinct at either edge, including row 599. */
	return ((i / cols) ^ (i % cols) ^ (i >> 6)) & 7;
}

static void
fill(uint16_t *ptr, unsigned flip)
{
	for (unsigned i = 0; i < bytes / 16; ++i, ptr += 8) {
		const unsigned c = i < blocks ? pattern(i) ^ flip : 0;
		ptr[0] = 0xfdfc; /* constant-colour LDR block, all extents 0x1fff */
		ptr[1] = ptr[2] = ptr[3] = ptr[7] = 0xffff;
		for (unsigned k = 0; k < 3; ++k) ptr[k + 4] = (c & (1u << k)) ? 0xffff : 0;
	}
}

static int
probe(void)
{
	id<MTLDevice, AstcImport> dev = (id)MTLCreateSystemDefaultDevice();
	if (![dev respondsToSelector:@selector(newTextureWithBytesNoCopy:length:descriptor:deallocator:)]) return 1;
	NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
	    "kernel void check_rows(texture2d<float> t [[texture(0)]], device uint *out [[buffer(0)]],"
	    " uint2 p [[thread_position_in_grid]]) {"
	    " if (p.x >= 270 || p.y >= 600) return;"
	    " constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::nearest);"
	    " float2 uv = (float2(p) + 0.5f) / float2(270.0f,600.0f);"
	    " float4 v = t.sample(s, uv, level(0.0f));"
	    " out[270*p.y+p.x] = uint(v.r>0.5f) | (uint(v.g>0.5f)<<1) | (uint(v.b>0.5f)<<2) | (uint(v.a>0.5f)<<3);"
	    "}";
	id<MTLLibrary> lib = [dev newLibraryWithSource:source options:nil error:NULL];
	id<MTLFunction> fn = [lib newFunctionWithName:@"check_rows"];
	if (!fn) return 2;
	id<MTLComputePipelineState> ps = [dev newComputePipelineStateWithFunction:fn error:NULL];
	id<MTLCommandQueue> queue = [dev newCommandQueue];
	id<MTLBuffer> output = [dev newBufferWithLength:blocks * sizeof(uint32_t) options:MTLResourceStorageModeShared];
	if (!ps || !queue || !output.contents) return 3;
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatASTC_4x4_LDR
	    width:1080 height:2400 mipmapped:NO];
	desc.storageMode = MTLStorageModeShared;
	desc.usage = MTLTextureUsageShaderRead;
	void *data = NULL;
	if (posix_memalign(&data, 16384, bytes)) return 4;
	/* The probe and the callback retain the same allocation, including on
	 * the fallback path. Nothing releases storage while a sample is pending. */
	__attribute__((objc_precise_lifetime)) NSData *owner = [[NSData alloc] initWithBytesNoCopy:data length:bytes freeWhenDone:YES];
	if (!owner) return 4;
	fill(data, 7);
	id<MTLTexture> texture = [dev newTextureWithBytesNoCopy:data length:bytes descriptor:desc
	    deallocator:^(void *p, NSUInteger n) { (void)p; (void)n; (void)owner; }];
	if (!texture) return 5;

	/* Change the caller's bytes after import to detect a snapshot. */
	unsigned bad = 0;
	for (unsigned pass = 0; pass < 2; ++pass) {
		unsigned flip = pass ? 7 : 0;
		fill(data, flip);
		memset(output.contents, 0xff, output.length);
		id<MTLCommandBuffer> cmd = [queue commandBuffer];
		id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
		if (!enc) return 6;
		[enc setComputePipelineState:ps];
		[enc setTexture:texture atIndex:0];
		[enc setBuffer:output offset:0 atIndex:0];
		[enc dispatchThreadgroups:MTLSizeMake((cols+7)/8,rows/8,1) threadsPerThreadgroup:MTLSizeMake(8,8,1)];
		[enc endEncoding];
		[cmd commit];
		[cmd waitUntilCompleted];
		if (cmd.status != MTLCommandBufferStatusCompleted || cmd.error) return 7;
		const uint32_t *result = output.contents;
		for (unsigned i = 0; i < blocks; ++i) bad += result[i] != (8 | (pattern(i) ^ flip));
	}
	fprintf(stderr, "metal-astc: probe guarded=%u blocks=%u passes=2 bad=%u\n", bytes, blocks, bad);
	return bad ? 8 : 0;
}

int
main(void)
{
	@autoreleasepool {
		int rc = probe();
		fprintf(stderr, "metal-astc: probe exit=%d\n", rc);
		return rc;
	}
}
