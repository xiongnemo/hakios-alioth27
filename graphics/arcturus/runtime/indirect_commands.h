// SPDX-License-Identifier: MIT
// Included once by ArcturusEngineCA.m. GPU ranges are consumed on device.
#include "icb.h"

_Static_assert(HM_ICB_DRAW == MTLIndirectCommandTypeDraw && HM_ICB_INDEXED == MTLIndirectCommandTypeDrawIndexed &&
    HM_ICB_GROUPS == MTLIndirectCommandTypeConcurrentDispatch && HM_ICB_THREADS == MTLIndirectCommandTypeConcurrentDispatchThreads &&
    HM_ICB_BUFFERS == HM_MAX_BUFFERS, "ICB layout");

static bool hm_icb_compute, hm_icb_render, hm_icb_gpu;
static bool hm_signed_base;

/* The terminal draw/dispatch freezes a record. Reset drops the slot's
 * reference, never changing a record a concurrent replay has retained. */
@interface ArcturusIndirectCommand : NSObject {
@public
	id _pipeline;
	BOOL _inheritBuffers;
	ArcturusBuffer *_buffers[HM_MAX_BUFFERS], *_fragment[HM_MAX_BUFFERS];
	uint64_t _offsets[HM_MAX_BUFFERS], _fragOffsets[HM_MAX_BUFFERS];
	unsigned _highest, _fragHighest;
	NSUInteger _gpuAt;   /* index into filtered or in-place GPU arguments */
	NSUInteger _lengths[8];
	MTLSize _grid, _group;
	BOOL _threads;
	ArcturusBuffer *_indexBuffer;
	MTLPrimitiveType _primitive;
	MTLIndexType _indexType;
	NSUInteger _indexOffset, _start, _count, _instances, _baseInstance;
	NSInteger _baseVertex;
}
@end

@implementation ArcturusIndirectCommand
- (void)dealloc
{
	[_pipeline release];
	[_indexBuffer release];
	for (unsigned i = 0; i < _highest; ++i) [_buffers[i] release];
	for (unsigned i = 0; i < _fragHighest; ++i) [_fragment[i] release];
	[super dealloc];
}
@end

@interface ArcturusIndirectBuffer : _MTLResource {
@public
	ArcturusDevice *_owner;
	struct hm_icb_layout _layout;
	struct hm_icb_slot *_slots;
	ArcturusIndirectCommand **_records;
	BOOL _invalid;
	id<MTLComputePipelineState> _filter[2];
	id<MTLBuffer> _encoded;
	BOOL _cpuProxy;
}
- (void)resetWithRange:(NSRange)range;
@end

/* A proxy always names a slot, even when reset through a different proxy. */
@interface ArcturusIndirectSlot : NSObject {
@public
	ArcturusIndirectBuffer *_icb;
	NSUInteger _slot;
}
@end
@interface ArcturusComputeSlot : ArcturusIndirectSlot
@end
@interface ArcturusRenderSlot : ArcturusIndirectSlot
@end

static BOOL
hm_icb_pipeline(id pipeline, id device, BOOL compute)
{
	Class cls = compute ? [ArcturusComputePipelineState class] : [ArcturusRenderPipelineState class];
	return [pipeline isKindOfClass:cls] && [pipeline device] == device &&
	       [(id<MTLComputePipelineState>)pipeline supportIndirectCommandBuffers];
}

static BOOL
hm_icb_buffer(ArcturusBuffer *buffer, id device)
{
	return [buffer isKindOfClass:[ArcturusBuffer class]] && [(id<MTLBuffer>)buffer device] == device;
}

@implementation ArcturusIndirectSlot
- (void)dealloc
{
	[_icb release];
	[super dealloc];
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
	return [super methodSignatureForSelector:sel] ?: hm_signature([self class], sel);
}
- (void)forwardInvocation:(NSInvocation *)invocation
{
	@synchronized (_icb) { _icb->_slots[_slot].invalid = true; }
	hm_forward(self, invocation);
}
- (void)reset { [_icb resetWithRange:NSMakeRange(_slot, 1)]; }

/* All edits hold the ICB lock. The record is built lazily so an empty
 * command buffer does not reserve two buffer tables per possible draw. */
- (ArcturusIndirectCommand *)edit
{
	struct hm_icb_slot *s = &_icb->_slots[_slot];
	if (s->op || s->invalid) {
		s->invalid = true;
		return nil;
	}
	ArcturusIndirectCommand *c = _icb->_records[_slot];
	if (!c) {
		c = _icb->_records[_slot] = [ArcturusIndirectCommand new];
		if (!c) s->invalid = true;
		else c->_inheritBuffers = _icb->_layout.inherit_buffers;
	}
	return c;
}
- (void)bindPipeline:(id)pipeline
{
	id old;
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		struct hm_icb_slot *s = &_icb->_slots[_slot];
		if (!c || _icb->_layout.inherit_pipeline || !hm_icb_pipeline(pipeline, _icb->_owner, _icb->_layout.compute)) {
			s->invalid = true;
			return;
		}
		old = c->_pipeline;
		c->_pipeline = [pipeline retain];
		s->pipeline = true;
	}
	[old release];
}
- (void)bindBuffer:(ArcturusBuffer *)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)i fragment:(BOOL)fragment
{
	ArcturusBuffer *old;
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		if (!c || !hm_icb_buffer(buffer, _icb->_owner) ||
		    !hm_icb_binding(&_icb->_layout, fragment, i, offset, [(id<MTLBuffer>)buffer length])) {
			_icb->_slots[_slot].invalid = true;
			return;
		}
		ArcturusBuffer **buffers = fragment ? c->_fragment : c->_buffers;
		unsigned *highest = fragment ? &c->_fragHighest : &c->_highest;
		old = buffers[i];
		buffers[i] = [buffer retain];
		(fragment ? c->_fragOffsets : c->_offsets)[i] = offset;
		if (*highest <= i) *highest = (unsigned)i + 1;
	}
	/* A no-copy buffer's deallocator may reset this same slot. */
	[old release];
}
@end

@implementation ArcturusComputeSlot
+ (void)load { hm_adopt(self, @protocol(MTLIndirectComputeCommand), "MTLIndirectComputeCommand"); }
- (void)setComputePipelineState:(id)state { [self bindPipeline:state]; }
- (void)setKernelBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [self bindBuffer:b offset:o atIndex:i fragment:NO]; }
- (void)setThreadgroupMemoryLength:(NSUInteger)bytes atIndex:(NSUInteger)i
{
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		if (!c || i >= 8 || bytes > 32768 || (bytes & 15)) _icb->_slots[_slot].invalid = true;
		else c->_lengths[i] = bytes;
	}
}
/* Each dispatch already flushes and the next invalidates. */
- (void)setBarrier {}
- (void)clearBarrier {}
- (void)recordGrid:(MTLSize)grid group:(MTLSize)group threads:(BOOL)threads
{
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		const unsigned op = threads ? HM_ICB_THREADS : HM_ICB_GROUPS;
		if (c && (!grid.width || !grid.height || !grid.depth)) {
			hm_icb_record_empty(&_icb->_layout, &_icb->_slots[_slot], op);
			return;
		}
		if (!c || !hm_icb_record(&_icb->_layout, &_icb->_slots[_slot], op)) return;
		c->_grid = grid;
		c->_group = group;
		c->_threads = threads;
	}
}
- (void)concurrentDispatchThreadgroups:(MTLSize)grid threadsPerThreadgroup:(MTLSize)group
{ [self recordGrid:grid group:group threads:NO]; }
- (void)concurrentDispatchThreads:(MTLSize)grid threadsPerThreadgroup:(MTLSize)group
{ [self recordGrid:grid group:group threads:YES]; }
@end

@implementation ArcturusRenderSlot
+ (void)load { hm_adopt(self, @protocol(MTLIndirectRenderCommand), "MTLIndirectRenderCommand"); }
- (void)setRenderPipelineState:(id)state { [self bindPipeline:state]; }
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [self bindBuffer:b offset:o atIndex:i fragment:NO]; }
- (void)setFragmentBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [self bindBuffer:b offset:o atIndex:i fragment:YES]; }
- (void)drawPrimitives:(MTLPrimitiveType)p vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)n baseInstance:(NSUInteger)base
{
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		if (c && p <= 4 && (!count || !n)) {
			hm_icb_record_empty(&_icb->_layout, &_icb->_slots[_slot], HM_ICB_DRAW);
			return;
		}
		if (!c || !hm_icb_draw_ok(p, start, count, n, base) ||
		    !hm_icb_record(&_icb->_layout, &_icb->_slots[_slot], HM_ICB_DRAW)) {
			_icb->_slots[_slot].invalid = true;
			return;
		}
		c->_primitive = p;
		c->_start = start;
		c->_count = count;
		c->_instances = n;
		c->_baseInstance = base;
	}
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)p indexCount:(NSUInteger)count indexType:(MTLIndexType)type
                 indexBuffer:(id)buffer indexBufferOffset:(NSUInteger)offset instanceCount:(NSUInteger)n
                  baseVertex:(NSInteger)vertex baseInstance:(NSUInteger)base
{
	@synchronized (_icb) {
		ArcturusIndirectCommand *c = [self edit];
		if (c && p <= 4 && (!count || !n)) {
			hm_icb_record_empty(&_icb->_layout, &_icb->_slots[_slot], HM_ICB_INDEXED);
			return;
		}
		if (!c || !hm_icb_draw_ok(p, 0, count, n, base) || !hm_icb_buffer(buffer, _icb->_owner) ||
		    !hm_icb_indices_ok(type, offset, count, [(id<MTLBuffer>)buffer length], vertex, hm_signed_base) ||
		    !hm_icb_record(&_icb->_layout, &_icb->_slots[_slot], HM_ICB_INDEXED)) {
			_icb->_slots[_slot].invalid = true;
			return;
		}
		c->_primitive = p;
		c->_indexBuffer = [buffer retain];
		c->_indexType = type;
		c->_indexOffset = offset;
		c->_count = count;
		c->_instances = n;
		c->_baseVertex = vertex;
		c->_baseInstance = base;
	}
}
@end

@implementation ArcturusIndirectBuffer
+ (void)load { hm_adopt(self, @protocol(MTLIndirectCommandBuffer), "MTLIndirectCommandBuffer"); }
HM_REFUSES_OUT_LOUD
- (void)dealloc
{
	if (_records) for (NSUInteger i = 0; i < _layout.count; ++i) [_records[i] release];
	free(_records);
	free(_slots);
	[_filter[0] release];
	[_filter[1] release];
	[_encoded release];
	[_owner release];
	[super dealloc];
}
- (NSUInteger)size { return _layout.count; }
- (NSUInteger)allocatedSize { return _layout.count * (sizeof(*_slots) + sizeof(*_records)) + _encoded.length; }
- (id)device { return _owner; }
- (id)heap { return nil; }
- (NSUInteger)heapOffset { return 0; }
- (BOOL)isAliasable { return NO; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
- (MTLResourceOptions)resourceOptions { return MTLResourceStorageModeShared; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){0}; }
- (void)resetWithRange:(NSRange)range
{
	ArcturusIndirectCommand *single = nil;
	ArcturusIndirectCommand **removed = &single;
	@synchronized (self) {
		if (!hm_binding_range(range.location, range.length, _layout.count)) {
			_invalid = YES;
			return;
		}
		if (_encoded) {
			uint64_t offset, length;
			if (!hm_icb_reset_span(_layout.count,range.location,range.length,&offset,&length)) {
				_invalid = YES;
				return;
			}
			memset((uint8_t *)_encoded.contents + offset, 0, length);
			arcturus_engine_buffer_reset_icb_slots([(ArcturusBuffer *)_encoded hakiosBuffer],
			    (unsigned)range.location, (unsigned)range.length);
			return;
		}
		if (range.length > 1) {
			removed = calloc(range.length, sizeof(*removed));
			if (!removed) {
				_invalid = YES;
				return;
			}
		}
		for (NSUInteger i = range.location; i < NSMaxRange(range); ++i) {
			hm_icb_reset(_slots + i);
			removed[i - range.location] = _records[i];
			_records[i] = nil;
		}
	}
	for (NSUInteger i = 0; i < range.length; ++i) [removed[i] release];
	if (removed != &single) free(removed);
}
- (id)proxyAtIndex:(NSUInteger)i compute:(BOOL)compute
{
	@synchronized (self) {
		if (_encoded || i >= _layout.count || compute != _layout.compute) {
			_invalid = YES;
			return nil;
		}
		ArcturusIndirectSlot *slot = compute ? (ArcturusIndirectSlot *)[ArcturusComputeSlot new] : [ArcturusRenderSlot new];
		if (!slot) {
			_invalid = YES;
			return nil;
		}
		_cpuProxy = YES;
		slot->_icb = [self retain];
		slot->_slot = i;
		return [slot autorelease];
	}
}
- (id)indirectComputeCommandAtIndex:(NSUInteger)i { return [self proxyAtIndex:i compute:YES]; }
- (id)indirectRenderCommandAtIndex:(NSUInteger)i { return [self proxyAtIndex:i compute:NO]; }
@end

// One allocation per ICB. The argument encoder publishes only its GPU
// address. The translator bounds the slot index and the host binding
// validates the full allocation before it can be used as a device buffer.
static id<MTLBuffer>
hm_icb_storage(id object, id device)
{
	ArcturusIndirectBuffer *icb = object;
	if (!hm_icb_gpu || ![object isKindOfClass:[ArcturusIndirectBuffer class]] || icb->_owner != device) return nil;
	@synchronized (icb) {
		if (!hm_icb_gpu_layout(&icb->_layout) || icb->_invalid || icb->_cpuProxy) {
			icb->_invalid = YES;
			return nil;
		}
		if (icb->_encoded) return icb->_encoded;
		const NSUInteger bytes = HM_ICB_HEADER_BYTES + HM_ICB_RECORD_BYTES*icb->_layout.count;
		id<MTLBuffer> store = [(id<MTLDevice>)device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
		if (!store.contents || !store.gpuAddress) {
			[store release];
			icb->_invalid = YES;
			return nil;
		}
		uint32_t *words = store.contents;
		memset(words,0,bytes);
		words[0] = (uint32_t)icb->_layout.count;
		words[1] = (uint32_t)icb->_layout.types;
		arcturus_engine_buffer *raw = [(ArcturusBuffer *)store hakiosBuffer];
		if ((icb->_layout.types == HM_ICB_INDEXED && !arcturus_engine_buffer_prepare_indexed_icb(raw)) ||
		    (!icb->_layout.inherit_buffers && !arcturus_engine_buffer_prepare_icb_slots(raw,
		        (unsigned)icb->_layout.primary,(unsigned)icb->_layout.fragment))) {
			[store release];
			icb->_invalid = YES;
			return nil;
		}
		icb->_encoded = store;
		return store;
	}
}

static id
hm_icb_new(id device, SEL sel, MTLIndirectCommandBufferDescriptor *d, NSUInteger count, MTLResourceOptions options)
{
	(void)sel;
	if (![d isKindOfClass:[MTLIndirectCommandBufferDescriptor class]]) return nil;
	BOOL compute = (d.commandTypes & HM_ICB_COMPUTE) != 0;
	struct hm_icb_layout layout = {
		d.commandTypes, count, compute ? d.maxKernelBufferBindCount : d.maxVertexBufferBindCount,
		compute ? 0 : d.maxFragmentBufferBindCount, compute, d.inheritPipelineState, d.inheritBuffers
	};
	SEL dynamic = sel_getUid("supportDynamicAttributeStride");
	if (options || d.supportRayTracing ||
	    ([d respondsToSelector:dynamic] && ((BOOL (*)(id, SEL))objc_msgSend)(d, dynamic)) ||
	    !hm_icb_layout_ok(&layout, hm_icb_compute, hm_icb_render)) {
		HM_ONCE("metal-icb: unsupported descriptor, storage or capacity\n");
		return nil;
	}
	ArcturusIndirectBuffer *icb = [ArcturusIndirectBuffer new];
	if (!icb) return nil;
	icb->_owner = [device retain];
	icb->_layout = layout;
	icb->_slots = calloc(count, sizeof(*icb->_slots));
	icb->_records = calloc(count, sizeof(*icb->_records));
	if (!icb->_slots || !icb->_records) {
		[icb release];
		return nil;
	}
	return icb;
}

static BOOL
hm_icb_inherited(ArcturusBuffer *const *buffers, const uint64_t *offsets, unsigned count, id device, BOOL compute)
{
	if (count > HM_MAX_BUFFERS) return NO;
	for (unsigned i = 0; i < count; ++i) {
		if (buffers[i] && ((compute && (offsets[i] & 3)) || !hm_icb_buffer(buffers[i], device) ||
		    offsets[i] >= [(id<MTLBuffer>)buffers[i] length])) return NO;
	}
	return YES;
}

static BOOL
hm_icb_dispatch_ok(ArcturusIndirectCommand *c, id<MTLComputePipelineState> pipeline)
{
	uint64_t grid[] = { c->_grid.width, c->_grid.height, c->_grid.depth };
	uint64_t group[] = { c->_group.width, c->_group.height, c->_group.depth };
	NSUInteger total = [pipeline staticThreadgroupMemoryLength];
	for (unsigned i = 0; i < 8; ++i) {
		if (total > 32768 || c->_lengths[i] > 32768 - total) return NO;
		total += c->_lengths[i];
	}
	return hm_icb_grid_ok(grid, group, c->_threads, [pipeline maxTotalThreadsPerThreadgroup]);
}

static NSArray *
hm_icb_commands(id buffer, NSRange range, id device, BOOL compute, id parent, arcturus_engine_cb *cb, uint16_t *slots)
{
	ArcturusIndirectBuffer *icb = buffer;
	if (![buffer isKindOfClass:[ArcturusIndirectBuffer class]] || icb->_owner != device) {
		arcturus_engine_cb_fail(cb, "an indirect command buffer from another device");
		return nil;
	}
	@synchronized (icb) {
		uint16_t *indices = slots ?: __builtin_alloca(sizeof(uint16_t) * HM_ICB_SLOTS);
		int n = hm_icb_plan(&icb->_layout, icb->_slots, compute, parent != nil,
		                    range.location, range.length, indices);
		if (n < 0 || icb->_invalid) {
			arcturus_engine_cb_fail(cb, "an invalid indirect command, encoder or range");
			return nil;
		}
		NSMutableArray *result = [NSMutableArray arrayWithCapacity:n];
		if (!result) {
			arcturus_engine_cb_fail(cb, "cannot snapshot indirect commands");
			return nil;
		}
		for (int i = 0; i < n; ++i) {
			ArcturusIndirectCommand *c = icb->_records[indices[i]];
			id pipeline = icb->_layout.inherit_pipeline ? parent : (c ? c->_pipeline : nil);
			if (!c || !hm_icb_pipeline(pipeline, device, compute) || c->_highest > HM_MAX_BUFFERS ||
			    c->_fragHighest > HM_MAX_BUFFERS || (compute && !hm_icb_dispatch_ok(c, pipeline))) {
				arcturus_engine_cb_fail(cb, "an indirect command has incompatible pipeline, grid or buffers");
				return nil;
			}
			[result addObject:c];
		}
		return result;
	}
}

// A compute prepass reads the range at execution, after earlier GPU writes
// in this very CB. Its output is only data for CP_{DRAW,EXEC_CS}_INDIRECT,
// never a command stream. Retain the compiler result per ICB, not per process.
static id<MTLComputePipelineState>
hm_icb_filter(ArcturusIndirectBuffer *icb, BOOL encoded)
{
	@synchronized (icb) {
		if (icb->_filter[encoded ? 1 : 0]) return icb->_filter[encoded ? 1 : 0];
		id<MTLDevice> dev = (id)icb->_owner;
		NSError *error = nil;
		id<MTLLibrary> lib = [dev newLibraryWithSource:(encoded ? @HM_ICB_ENCODE_MSL : @HM_ICB_MSL) options:nil error:&error];
		id<MTLFunction> fn = [lib newFunctionWithName:@"hm_filter_icb"];
		if (fn) icb->_filter[encoded ? 1 : 0] = [dev newComputePipelineStateWithFunction:fn error:&error];
		[fn release];
		[lib release];
		return icb->_filter[encoded ? 1 : 0];
	}
}

static id
hm_icb_run_filter(ArcturusIndirectBuffer *icb, id<MTLCommandBuffer> owner, id<MTLBuffer> range,
                  NSUInteger offset, id<MTLBuffer> in, NSUInteger n, BOOL encoded, arcturus_engine_cb *cb)
{
	id<MTLDevice> dev = owner.device;
	id<MTLComputePipelineState> filter = hm_icb_filter(icb, encoded);
	id<MTLBuffer> out = [[dev newBufferWithLength:32*n options:MTLResourceStorageModeShared] autorelease];
	if (!filter || !out) {
		arcturus_engine_cb_fail(cb,"could not create GPU ICB argument filter or data buffer");
		return nil;
	}
	const unsigned skipped = arcturus_engine_cb_skipped(cb,NULL);
	id<MTLComputeCommandEncoder> enc = [owner computeCommandEncoder];
	[enc setComputePipelineState:filter];
	[enc setBuffer:range offset:offset atIndex:0];
	[enc setBuffer:in offset:0 atIndex:1];
	[enc setBuffer:out offset:0 atIndex:2];
	[enc dispatchThreadgroups:MTLSizeMake(n,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
	[enc endEncoding];
	if (!enc || arcturus_engine_cb_error(cb)[0] || skipped != arcturus_engine_cb_skipped(cb,NULL)) {
		arcturus_engine_cb_fail(cb,"could not encode GPU ICB range filter");
		return nil;
	}
	HM_ONCE("metal-icb-gpu: range filter, %lu active slots\n",(unsigned long)n);
	return out;
}

static id
hm_icb_arguments(ArcturusIndirectBuffer *icb, NSArray *commands, const uint16_t *indices, BOOL compute,
                 id<MTLCommandBuffer> owner, id<MTLBuffer> range, NSUInteger offset, arcturus_engine_cb *cb)
{
	id<MTLDevice> dev = owner.device;
	const NSUInteger n = commands.count;
	if (!n || n > HM_ICB_SLOTS || !hm_icb_buffer((id)range,dev) || !hm_icb_range_buffer(range.length, offset)) {
		arcturus_engine_cb_fail(cb,"invalid GPU ICB range buffer, alignment or extent");
		return nil;
	}
	id<MTLBuffer> in = [[dev newBufferWithLength:32*n options:MTLResourceStorageModeShared] autorelease];
	if (!in.contents) {
		arcturus_engine_cb_fail(cb,"could not allocate GPU ICB command data");
		return nil;
	}
	uint32_t *p = in.contents;
	for (NSUInteger i = 0; i < n; ++i, p += 8) {
		ArcturusIndirectCommand *c = commands[i];
		p[0] = indices[i];
		p[1] = (uint32_t)icb->_layout.count;
		if (compute) {
			const MTLSize g = c->_grid, t = c->_group;
			if (c->_threads && (g.width % t.width || g.height % t.height || g.depth % t.depth)) {
				arcturus_engine_cb_fail(cb,"non-uniform thread grids need a fixed ICB range");
				return nil;
			}
			p[2] = (uint32_t)(c->_threads ? g.width/t.width : g.width);
			p[3] = (uint32_t)(c->_threads ? g.height/t.height : g.height);
			p[4] = (uint32_t)(c->_threads ? g.depth/t.depth : g.depth);
			p[5] = p[6] = 0;
		} else {
			p[2] = (uint32_t)c->_count;
			p[3] = (uint32_t)c->_instances;
			p[4] = c->_indexBuffer ? 0 : (uint32_t)c->_start;
			p[5] = c->_indexBuffer ? (uint32_t)c->_baseVertex : (uint32_t)c->_baseInstance;
			p[6] = c->_indexBuffer ? (uint32_t)c->_baseInstance : 0;
		}
		p[7] = 0;
	}
	return hm_icb_run_filter(icb,owner,range,offset,in,n,NO,cb);
}

// Reuse the encoder's save/restore logic for per-slot bindings. Only
// GPU argument offsets are provided by this path, never CPU counts.
struct hm_icb_rebind { NSArray *commands; id args; };

static NSArray *
hm_icb_slot_commands(ArcturusIndirectBuffer *icb, NSRange range, ArcturusBuffer *indices,
                     NSUInteger base, unsigned width, NSUInteger stride, NSUInteger prefix)
{
	NSMutableArray *commands = [NSMutableArray arrayWithCapacity:range.length];
	arcturus_engine_buffer *store = [(ArcturusBuffer *)icb->_encoded hakiosBuffer];
	for (NSUInteger i = range.location; i < NSMaxRange(range); ++i) {
		struct arcturus_engine_icb_source src[2*HM_MAX_BUFFERS];
		int count = arcturus_engine_buffer_icb_slot(store,(unsigned)i,src,2*HM_MAX_BUFFERS);
		if (count < 0) return nil;
		if (count == 0) continue;  /* hole with no producer */
		ArcturusIndirectCommand *cmd = [[ArcturusIndirectCommand new] autorelease];
		BOOL valid = cmd != nil;
		for (int j = 0; j < count; ++j) {
			const unsigned index = src[j].index;
			const BOOL fragment = src[j].fragment;
			if (!valid || index >= (fragment ? icb->_layout.fragment : icb->_layout.primary)) {
				arcturus_engine_buffer_free(src[j].buffer);
				valid = NO;
				continue;
			}
			ArcturusBuffer *b = [ArcturusBuffer alloc];
			if (!b) arcturus_engine_buffer_free(src[j].buffer);
			if (!b || !(b = [b initWithHakiosDevice:icb->_owner indices:src[j].buffer])) {
				valid = NO;
				continue;
			}
			(fragment ? cmd->_fragment : cmd->_buffers)[index] = b;
			(fragment ? cmd->_fragOffsets : cmd->_offsets)[index] = src[j].offset;
			unsigned *highest = fragment ? &cmd->_fragHighest : &cmd->_highest;
			if (*highest <= index) *highest = index + 1;
		}
		if (!valid) return nil;
		cmd->_gpuAt = prefix + i*stride;
		cmd->_group = MTLSizeMake(1,1,1);
		cmd->_primitive = MTLPrimitiveTypeTriangle;
		cmd->_indexBuffer = [indices retain];
		cmd->_indexType = width == 4 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
		cmd->_indexOffset = base;
		[commands addObject:cmd];
	}
	return commands;
}

// A GPU-authored ICB has a fixed class of operation and inherits the
// encoder's pipeline. Commands cannot supply addresses, register numbers,
// pipeline objects or unchecked packet sizes. Direct ranges can consume
// the standard argument prefix in place, with no intervening copy.
static BOOL
hm_icb_replay_encoded(id object, id<MTLCommandBuffer> owner, id encoder, id pipeline, BOOL compute,
                      NSRange range, id<MTLBuffer> gpuRange, NSUInteger offset, struct hm_icb_rebind *rebind,
                      const char *refused, arcturus_engine_cb *cb)
{
	if (!hm_icb_gpu || ![object isKindOfClass:[ArcturusIndirectBuffer class]]) return NO;
	ArcturusIndirectBuffer *icb = object;
	id<MTLBuffer> args;
	@synchronized (icb) {
		if (!icb->_encoded) return NO;
		args = icb->_encoded;
		if (icb->_invalid || icb->_owner != owner.device || icb->_layout.compute != compute ||
		    !hm_icb_pipeline(pipeline, owner.device, compute) || !hm_icb_gpu_layout(&icb->_layout) ||
		    !hm_binding_range(range.location,range.length,icb->_layout.count) || refused[0]) {
			arcturus_engine_cb_fail(cb,"invalid GPU-encoded ICB, range or inherited state");
			return YES;
		}
	}
	if (!range.length) return YES;
	// Only scalar indirect arguments come from the GPU. The producer's host
	// binding owns the index buffer and fixes its type and base for this ICB.
	ArcturusBuffer *indices = nil;
	uint64_t base = 0;
	unsigned width = 0;
	if (icb->_layout.types == HM_ICB_INDEXED) {
		arcturus_engine_buffer *source = arcturus_engine_buffer_icb_indices(
		    [(ArcturusBuffer *)args hakiosBuffer], &base, &width);
		if (source) {
			ArcturusBuffer *wrapper = [ArcturusBuffer alloc];
			if (wrapper) indices = [[wrapper initWithHakiosDevice:(id)owner.device indices:source] autorelease];
			else arcturus_engine_buffer_free(source);
		}
		if (!indices) {
			arcturus_engine_cb_fail(cb,"GPU-encoded indexed ICB has no bound index stream");
			return YES;
		}
	}
	NSUInteger stride = HM_ICB_RECORD_BYTES, prefix = HM_ICB_HEADER_BYTES + 8;
	if (gpuRange) {
		args = hm_icb_run_filter(icb, owner, gpuRange, offset, args, range.length, YES, cb);
		if (!args) return YES;
		stride = 32;
		prefix = 0;
	}
	if (!icb->_layout.inherit_buffers) {
		rebind->commands = hm_icb_slot_commands(icb,range,indices,base,width,stride,prefix);
		if (!rebind->commands) {
			arcturus_engine_cb_fail(cb,"cannot snapshot GPU ICB slot bindings");
			return YES;
		}
		rebind->args = args;
		HM_ONCE("metal-icb-gpu: slot resources, CPU-validated streams\n");
		return NO;
	}
	const unsigned skipped = arcturus_engine_cb_skipped(cb,NULL);
	for (NSUInteger i=range.location; i<NSMaxRange(range); ++i) {
		const NSUInteger at = prefix + i*stride;
		if (compute) [(id<MTLComputeCommandEncoder>)encoder dispatchThreadgroupsWithIndirectBuffer:args
		    indirectBufferOffset:at threadsPerThreadgroup:MTLSizeMake(1,1,1)];
		else if (indices) [(id<MTLRenderCommandEncoder>)encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
		    indexType:(width == 2 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32)
		    indexBuffer:(id)indices indexBufferOffset:base indirectBuffer:args indirectBufferOffset:at];
		else [(id<MTLRenderCommandEncoder>)encoder drawPrimitives:MTLPrimitiveTypeTriangle
		    indirectBuffer:args indirectBufferOffset:at];
		if (arcturus_engine_cb_error(cb)[0] || arcturus_engine_cb_skipped(cb,NULL)!=skipped) {
			arcturus_engine_cb_fail(cb,"GPU-authored ICB replay refused");
			return YES;
		}
	}
	if (indices) {
		HM_ONCE("metal-icb-gpu: indexed replay, CPU-bound stream\n");
	}
	HM_ONCE("metal-icb-gpu: encoded replay %s\n",compute?"compute":"render");
	return YES;
}

/* Keep the compute and blit selectors absent where they are turned off. Render
 * already has two selectors, which reject the request when disabled. */
static BOOL
hm_icb_method(Class cls, SEL publicSelector, const char *privateSelector)
{
	Method method = class_getInstanceMethod(cls, sel_registerName(privateSelector));
	return method && class_addMethod(cls, publicSelector, method_getImplementation(method), method_getTypeEncoding(method));
}

static void
hm_icb_install(uint32_t chip, const char *name, const char *args)
{
	hm_icb_compute = hm_icb_enabled(chip, name, args, true);
	hm_icb_render = hm_icb_enabled(chip, name, args, false);
	if (!hm_icb_compute && !hm_icb_render) return;
	hm_icb_gpu = hm_icb_gpu_on(chip, name, args);

	SEL create = @selector(newIndirectCommandBufferWithDescriptor:maxCommandCount:options:);
	Class blit = [ArcturusBlitCommandEncoder class], compute = [ArcturusComputeCommandEncoder class];
	if ((hm_icb_compute && (!hm_icb_method(compute, @selector(executeCommandsInBuffer:withRange:),
	                                      "hm_executeCommandsInBuffer:withRange:") ||
	                        !hm_icb_method(compute, @selector(executeCommandsInBuffer:indirectBuffer:indirectBufferOffset:),
	                                      "hm_executeCommandsInBuffer:indirectBuffer:indirectBufferOffset:"))) ||
	    !hm_icb_method(blit, @selector(resetCommandsInBuffer:withRange:), "hm_resetCommandsInBuffer:withRange:") ||
	    !hm_icb_method(blit, @selector(copyIndirectCommandBuffer:sourceRange:destination:destinationIndex:),
	                   "hm_copyIndirectCommandBuffer:sourceRange:destination:destinationIndex:") ||
	    !hm_icb_method(blit, @selector(optimizeIndirectCommandBuffer:withRange:), "hm_optimizeIndirectCommandBuffer:withRange:") ||
	    !class_addMethod([ArcturusDevice class], create, (IMP)hm_icb_new, "@@:@QQ")) {
		hm_icb_compute = hm_icb_render = false;
		hm_icb_gpu = false;
		hm_print("metal-icb: creation method unavailable\n");
		return;
	}
	if (hm_icb_gpu && !hm_icb_method([ArcturusArgumentEncoder class], @selector(setIndirectCommandBuffer:atIndex:),
	                                "hm_setIndirectCommandBuffer:atIndex:")) {
		hm_print("metal-icb-gpu: no argument encoder method\n");
		hm_icb_gpu = false;
	}
	arcturus_engine_compiler_gpu_icb(hm_icb_gpu);
	if (hm_icb_gpu) hm_print("metal-icb-gpu: enabled for %s\n", name);
}
