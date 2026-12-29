/* A650 sampler diagnostics. The guarded negative control maps the source.
 * "repack" instead imports a fresh snapshot for each pattern. */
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
fill(uint16_t *ptr, unsigned flip, unsigned size)
{
	for (unsigned i = 0; i < size / 16; ++i, ptr += 8) {
		const unsigned c = i < blocks ? pattern(i) ^ flip : 0;
		ptr[0] = 0xfdfc; /* constant-colour LDR block, all extents 0x1fff */
		ptr[1] = ptr[2] = ptr[3] = ptr[7] = 0xffff;
		for (unsigned k = 0; k < 3; ++k) ptr[k + 4] = (c & (1u << k)) ? 0xffff : 0;
	}
}

static int
probe(int repack)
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
	const unsigned size = repack ? (blocks * 16 + 16383) & ~16383u : bytes;
	__attribute__((objc_precise_lifetime)) NSData *owner = nil;
	void *data = NULL;
	id<MTLTexture> texture = nil;
	unsigned bad = 0, rawBad = 0;
	for (unsigned pass = 0; pass < 2; ++pass) {
		unsigned flip = pass ? 7 : 0;
		if (!pass || repack) {
			if (posix_memalign(&data, 16384, size)) return 4;
			owner = [[NSData alloc] initWithBytesNoCopy:data length:size freeWhenDone:YES];
			if (!owner) return 4;
			fill(data, repack ? flip : 7, size);
			texture = [dev newTextureWithBytesNoCopy:data length:size descriptor:desc
			    deallocator:^(void *p, NSUInteger n) { (void)p; (void)n; (void)owner; }];
			if (!texture) return 5;
		}
		if (repack) {
			/* Check every byte, not just the three bits observed by the shader. */
			uint8_t *raw = malloc(blocks * 16);
			if (!raw) return 9;
			memset(raw, 0x5a, blocks * 16);
			[texture getBytes:raw bytesPerRow:4320 fromRegion:MTLRegionMake2D(0, 0, 1080, 2400) mipmapLevel:0];
			for (unsigned i = 0; i < blocks * 16; i++) rawBad += raw[i] != ((const uint8_t *)data)[i];
			free(raw);
		} else {
			/* Only the old direct-mapping probe mutates bytes after import. */
			fill(data, flip, size);
		}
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
	if (repack)
		fprintf(stderr, "metal-astc: repack probe bytes=%u blocks=%u passes=2 raw_bad=%u bad=%u\n", size, blocks, rawBad, bad);
	else
		fprintf(stderr, "metal-astc: probe guarded=%u blocks=%u passes=2 bad=%u\n", bytes, blocks, bad);
	return bad || rawBad ? 8 : 0;
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		int repack = argc == 2 && !strcmp(argv[1], "repack");
		int rc = argc == 1 || repack ? probe(repack) : 10;
		fprintf(stderr, "metal-astc: probe exit=%d\n", rc);
		return rc;
	}
}
