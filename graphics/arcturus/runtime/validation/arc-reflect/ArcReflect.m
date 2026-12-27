// SPDX-License-Identifier: MIT
// Build and bind pipelines with the public Metal APIs used by older framework clients.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <unistd.h>

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> shaders;

static void report(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void
report(const char *format, ...)
{
	char message[196], line[224];
	va_list ap;
	va_start(ap, format);
	int size = vsnprintf(message, sizeof(message), format, ap);
	va_end(ap);
	int n = snprintf(line, sizeof(line), "ArcReflect[%d] %s\n", getpid(),
	    size < 0 || (size_t)size >= sizeof(message) ? "FAIL diagnostic overflow" : message);
	if (n > 0 && (size_t)n < sizeof(line)) write(STDERR_FILENO, line, (size_t)n);
}

static void
finish(id<MTLCommandBuffer> cb, const char *name)
{
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	[cb addCompletedHandler:^(__unused id<MTLCommandBuffer> completed) {
		dispatch_semaphore_signal(done);
	}];
	[cb commit];
	if (!cb || dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC)) ||
	    cb.status != MTLCommandBufferStatusCompleted || cb.error) {
		report("FAIL command %s status=%lu code=%ld", name, (unsigned long)cb.status, (long)cb.error.code);
		_exit(2);
	}
}

#define REQUIRE(exp, reason) do { if (!(exp)) { report("FAIL %s line=%d", reason, __LINE__); _exit(1); } } while (0)

static NSString *const source =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "struct Params { float4 shift; float4 tint; };\n"
     "struct V { float4 pos [[position]]; float4 color; };\n"
     "vertex V reflect_v(uint i [[vertex_id]], constant Params& node [[buffer(1)]],\n"
     "                   constant float2* positions [[buffer(18)]]) {\n"
     "  V v; v.pos=float4(positions[i],0,1)+node.shift; v.color=node.tint; return v; }\n"
     "fragment float4 reflect_f(V v [[stage_in]], constant float4& material [[buffer(2)]],\n"
     "                          texture2d<float> art [[texture(0)]], sampler filterState [[sampler(0)]]) {\n"
     "  return art.sample(filterState,float2(0.5))*v.color*material; }\n"
     "fragment float4 reflect_flat(V v [[stage_in]]) { return v.color; }\n"
     "kernel void reflect_k(device uint* output [[buffer(0)]], threadgroup uint* scratch [[threadgroup(0)]],\n"
     "                      uint i [[thread_position_in_threadgroup]]) {\n"
     "  scratch[i]=i+9u; threadgroup_barrier(mem_flags::mem_threadgroup); output[i]=scratch[15u-i]; }\n";

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static const MTLPipelineOption full = MTLPipelineOptionArgumentInfo | MTLPipelineOptionBufferTypeInfo;

static void
agree(NSArray<MTLArgument *> *args, NSArray<id<MTLBinding>> *bindings, NSUInteger n)
{
	REQUIRE(args && bindings && args.count == n && bindings.count == n, "reflection count");
	for (NSUInteger i = 0; i < n; ++i) {
		MTLArgument *a = args[i];
		id<MTLBinding> b = bindings[i];
		REQUIRE([a isKindOfClass:[MTLArgument class]] && a.name.length && [a.name isEqualToString:b.name],
		    "argument class/name");
		REQUIRE((NSInteger)a.type == b.type && a.access == b.access && a.index == b.index && a.active == b.used,
		    "argument type/access/index/activity");
		if (a.type == MTLArgumentTypeBuffer) {
			id<MTLBufferBinding> buf = (id)b;
			REQUIRE(a.bufferAlignment == buf.bufferAlignment && a.bufferDataSize == buf.bufferDataSize &&
			    a.bufferDataType == buf.bufferDataType && a.bufferStructType == buf.bufferStructType &&
			    a.bufferPointerType == buf.bufferPointerType, "buffer details");
		} else if (a.type == MTLArgumentTypeTexture) {
			id<MTLTextureBinding> tex = (id)b;
			REQUIRE(a.textureType == tex.textureType && a.textureDataType == tex.textureDataType &&
			    a.arrayLength == tex.arrayLength && a.isDepthTexture == tex.depthTexture, "texture details");
		} else if (a.type == MTLArgumentTypeThreadgroupMemory) {
			id<MTLThreadgroupBinding> tg = (id)b;
			REQUIRE(a.threadgroupMemoryAlignment == tg.threadgroupMemoryAlignment &&
			    a.threadgroupMemoryDataSize == tg.threadgroupMemoryDataSize, "threadgroup details");
		}
	}
}

static MTLArgument *
named(NSArray<MTLArgument *> *args, NSString *name, MTLArgumentType type, NSUInteger slot)
{
	MTLArgument *result = nil;
	for (MTLArgument *a in args) {
		if (![a.name isEqualToString:name]) continue;
		REQUIRE(!result && a.type == type && a.index == slot && a.active, name.UTF8String);
		result = a;
	}
	REQUIRE(result, name.UTF8String);
	return result;
}

static id<MTLRenderPipelineState>
render(MTLRenderPipelineDescriptor *d, MTLPipelineOption options, MTLRenderPipelineReflection **reflection)
{
	NSError *error = nil;
	id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:d options:options
	    reflection:reflection error:&error];
	REQUIRE(state && !error, "render pipeline");
	return state;
}

static void
check_render(void)
{
	MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
	d.vertexFunction = [shaders newFunctionWithName:@"reflect_v"];
	d.fragmentFunction = [shaders newFunctionWithName:@"reflect_f"];
	d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
	REQUIRE(d.vertexFunction && d.fragmentFunction, "render functions");
	MTLRenderPipelineReflection *plain = nil, *r = nil;
	render(d, MTLPipelineOptionArgumentInfo, &plain);
	agree(plain.vertexArguments, plain.vertexBindings, 2);
	MTLArgument *before = named(plain.vertexArguments, @"node", MTLArgumentTypeBuffer, 1);
	REQUIRE(!before.bufferStructType && !before.bufferPointerType, "argument-only");
	id<MTLRenderPipelineState> pipeline = render(d, full, &r);
	NSArray<MTLArgument *> *vs = r.vertexArguments, *fs = r.fragmentArguments;
	agree(vs, r.vertexBindings, 2);
	agree(fs, r.fragmentBindings, 3);
	MTLArgument *node = named(vs, @"node", MTLArgumentTypeBuffer, 1);
	MTLArgument *pos = named(vs, @"positions", MTLArgumentTypeBuffer, 18);
	MTLArgument *mat = named(fs, @"material", MTLArgumentTypeBuffer, 2);
	MTLArgument *art = named(fs, @"art", MTLArgumentTypeTexture, 0);
	MTLArgument *sampler = named(fs, @"filterState", MTLArgumentTypeSampler, 0);
	REQUIRE(node.access == MTLArgumentAccessReadOnly && node.bufferDataSize == 32 && node.bufferAlignment == 16 &&
	    node.bufferDataType == MTLDataTypeStruct && node.bufferPointerType.elementType == MTLDataTypeStruct,
	    "node layout");
	MTLStructMember *shift = [node.bufferStructType memberByName:@"shift"];
	MTLStructMember *tint = [node.bufferStructType memberByName:@"tint"];
	REQUIRE(shift && shift.offset == 0 && tint && tint.offset == 16 && tint.dataType == MTLDataTypeFloat4 &&
	    ![node.bufferStructType memberByName:@"missing"], "members");
	REQUIRE(art.textureType == MTLTextureType2D && art.textureDataType == MTLDataTypeFloat &&
	    !art.isDepthTexture && art.arrayLength == 1, "texture declaration");
	report("PASS render vs=2 fs=3 node=1 positions=18 material=2 texture=0 sampler=0");
	report("PASS members size=32 align=16 shift=0 tint=16");
	render(d, MTLPipelineOptionArgumentInfo, &plain);
	MTLArgument *after = named(plain.vertexArguments, @"node", MTLArgumentTypeBuffer, 1);
	REQUIRE(!after.bufferStructType && !after.bufferPointerType && !before.bufferStructType &&
	    node.bufferStructType && [node.bufferStructType memberByName:@"tint"].offset == 16, "type cache isolation");
	render(d, MTLPipelineOptionNone, &plain);
	REQUIRE(!plain, "reflection without request");
	render(d, full, NULL);
	d.fragmentFunction = [shaders newFunctionWithName:@"reflect_flat"];
	REQUIRE(d.fragmentFunction, "flat function");
	render(d, full, &plain);
	agree(plain.vertexArguments, plain.vertexBindings, 2);
	agree(plain.fragmentArguments, plain.fragmentBindings, 0);
	report("PASS options argument-full-argument none null empty-fragment");

	// No fixed slot numbers during encoding. Both vertex buffers, the constant
	// and the sampler/texture pair are looked up through the old API above.
	uint8_t params[32] = {};
	const float delta[] = {1, 0, 0, 0}, color[] = {1, 0, 1, 1};
	memcpy(params + shift.offset, delta, sizeof(delta));
	memcpy(params + tint.offset, color, sizeof(color));
	const float vertices[] = {-2, -1, 2, -1, -2, 3}, white[] = {1, 1, 1, 1};
	MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:16 height:16 mipmapped:NO];
	td.storageMode = MTLStorageModeShared;
	td.usage = MTLTextureUsageRenderTarget;
	id<MTLTexture> target = [device newTextureWithDescriptor:td];
	td.width = td.height = 1;
	td.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> tex = [device newTextureWithDescriptor:td];
	id<MTLSamplerState> ss = [device newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
	REQUIRE(target && tex && ss, "textures and sampler");
	uint32_t pixel = UINT32_MAX;
	[tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&pixel bytesPerRow:4];
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 1, 0, 1);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
	REQUIRE(enc, "render encoder");
	[enc setRenderPipelineState:pipeline];
	[enc setVertexBytes:params length:sizeof(params) atIndex:node.index];
	[enc setVertexBytes:vertices length:sizeof(vertices) atIndex:pos.index];
	[enc setFragmentBytes:white length:sizeof(white) atIndex:mat.index];
	[enc setFragmentTexture:tex atIndex:art.index];
	[enc setFragmentSamplerState:ss atIndex:sampler.index];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	finish(cb, "render");
	uint32_t pixels[256] = {};
	[target getBytes:pixels bytesPerRow:64 fromRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0];
	for (unsigned i = 0; i < 256; ++i) {
		if (pixels[i] != 0xffff00ffu) {
			report("FAIL render pixel=%u bgra=%08x", i, pixels[i]);
			_exit(1);
		}
	}
	report("PASS render-readback pixels=256 bgra=ffff00ff");
}

static void
check_compute(void)
{
	id<MTLFunction> fn = [shaders newFunctionWithName:@"reflect_k"];
	REQUIRE(fn, "compute function");
	NSError *error = nil;
	MTLComputePipelineReflection *r = nil;
	id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:fn options:full
	    reflection:&r error:&error];
	REQUIRE(pipeline && !error, "compute pipeline");
	agree(r.arguments, r.bindings, 2);
	MTLArgument *out = named(r.arguments, @"output", MTLArgumentTypeBuffer, 0);
	MTLArgument *tg = named(r.arguments, @"scratch", MTLArgumentTypeThreadgroupMemory, 0);
	REQUIRE(tg.threadgroupMemoryAlignment == 4 && tg.threadgroupMemoryDataSize == 4, "scratch layout");
	MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new];
	d.computeFunction = fn;
	pipeline = [device newComputePipelineStateWithDescriptor:d options:MTLPipelineOptionBufferTypeInfo
	    reflection:&r error:&error];
	REQUIRE(pipeline && !error, "compute descriptor");
	agree(r.arguments, r.bindings, 2);
	named(r.arguments, @"output", MTLArgumentTypeBuffer, 0);
	named(r.arguments, @"scratch", MTLArgumentTypeThreadgroupMemory, 0);
	REQUIRE([device newComputePipelineStateWithFunction:fn options:MTLPipelineOptionNone reflection:&r error:&error]
	    && !r && !error, "unrequested compute reflection");
	report("PASS compute function descriptor none buffer=0 threadgroup=0");
	id<MTLBuffer> result = [device newBufferWithLength:64 options:MTLResourceStorageModeShared];
	REQUIRE(result.contents, "compute output");
	memset(result.contents, 0xff, 64);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
	REQUIRE(enc, "compute encoder");
	[enc setComputePipelineState:pipeline];
	[enc setBuffer:result offset:0 atIndex:out.index];
	[enc setThreadgroupMemoryLength:64 atIndex:tg.index];
	[enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
	[enc endEncoding];
	finish(cb, "compute");
	uint32_t *words = result.contents;
	for (unsigned i = 0; i < 16; ++i) {
		if (words[i] != 24 - i) {
			report("FAIL compute word=%u got=%u", i, words[i]);
			_exit(1);
		}
	}
	report("PASS compute-readback words=16 first=24 last=9");
}
#pragma clang diagnostic pop

int
main(void)
{
	@autoreleasepool {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_SEC),
		    dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			report("FAIL timeout 100s");
			_exit(2);
		});
		device = MTLCreateSystemDefaultDevice();
		REQUIRE([device.name hasPrefix:@"Adreno 650 ("] && [device.name containsString:@"Arcturus"], "device");
		report("PASS device Adreno 650 Arcturus");
		queue = [device newCommandQueue];
		REQUIRE(queue, "queue");
		NSError *error = nil;
		shaders = [device newLibraryWithSource:source options:nil error:&error];
		if (!shaders) {
			report("FAIL library code=%ld", (long)error.code);
			return 1;
		}
		report("PASS library");
		check_render();
		check_compute();
		report("PASS done");
		return 0;
	}
}
