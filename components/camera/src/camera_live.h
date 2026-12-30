/* SPDX-License-Identifier: MIT
 * Optional IMX582 diagnostics for 24B119. Capture topology on the thread
 * entering BWGraph start:, before any prepare can block. No graph waits,
 * sample retains, synthetic configuration messages or fence acknowledgments.
 */
#ifndef HAKIOS_CAMERA_LIVE_H
#define HAKIOS_CAMERA_LIVE_H

/* The counters are independent. An inactive photographic branch must not
 * gate a preview. This callback runs after dropping the diagnostic lock. */
struct cam_live_counts {
	unsigned calls, errors, sink;
	int last;
};

static pthread_mutex_t live_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cam_live_counts live_counts;

/* The session can ask for the same parsed list several times while
 * building a graph. Keep just the latest observation since the last
 * start, without keeping any session, queue or client object alive. */
struct live_build {
	unsigned reads;
	int parsed, items, connections, metal, queue;
	const char *type;
};
static struct live_build live_building = { 0, -1, -1, -1, -1, -1, "-" };

static void
live_parsed_result(int present, const char *type, int items, int connections)
{
	pthread_mutex_lock(&live_lock);
	live_building.reads++;
	live_building.parsed = present;
	live_building.type = type;
	live_building.items = items;
	live_building.connections = connections;
	pthread_mutex_unlock(&live_lock);
}

static void
live_metal_result(bool queue, bool ok)
{
	pthread_mutex_lock(&live_lock);
	if (queue) live_building.queue = ok;
	else live_building.metal = ok;
	pthread_mutex_unlock(&live_lock);
}

static struct live_build
live_take_build(void)
{
	pthread_mutex_lock(&live_lock);
	struct live_build result = live_building;
	live_building = (struct live_build){ 0, -1, -1, -1, -1, -1, "-" };
	pthread_mutex_unlock(&live_lock);
	return result;
}

static void
live_source_result(int status)
{
	pthread_mutex_lock(&live_lock);
	live_counts.calls++;
	if (status) {
		live_counts.errors++;
		live_counts.last = status;
	}
	pthread_mutex_unlock(&live_lock);
}

static void
live_render(id node, SEL sel, void *sample, id input, void (*render)(id, SEL, void *, id))
{
	pthread_mutex_lock(&live_lock);
	bool first = sample && !live_counts.sink;
	if (sample) live_counts.sink++;
	pthread_mutex_unlock(&live_lock);
	if (first) say("hakios: camera: IMX582 graph render first=1\n");
	render(node, sel, sample, input);
}

#ifdef __OBJC__
#include <dispatch/dispatch.h>

#define LIVE "hakios: camera: IMX582 graph "
enum { LIVE_NODES = 128, LIVE_PORTS = 512, LIVE_STARTS = 4 };
struct live_port {
	id port, connection;
	unsigned node, index;
	bool output;
};
struct live_trace {
	unsigned serial, count, ports;
	bool truncated;
	struct cam_live_counts before;
	struct live_build build;
	id graph, nodes[LIVE_NODES];
	struct live_port list[LIVE_PORTS];
};
static IMP live_was_emit, live_was_display, live_was_wait, live_was_remote;
static unsigned live_started;
static IMP live_was_parsed, live_was_metal, live_was_queue;
static bool replace_class_method(const char *, const char *, const char *, IMP, IMP *);

/* Observe the calls made by CMCapture. An extra metalDevice request
 * would itself populate the process-wide once cache on this build. */
static id
live_metal(id obj, SEL sel)
{
	id device = ((graph_getter)live_was_metal)(obj, sel);
	if (hakios_camera_single_live()) live_metal_result(false, device != nil);
	return device;
}

static id
live_queue(id obj, SEL sel)
{
	id q = ((graph_getter)live_was_queue)(obj, sel);
	if (hakios_camera_single_live()) live_metal_result(true, q != nil);
	return q;
}

static int
live_list_count(id array)
{
	if (!array) return 0;
	SEL count = sel_registerName("count");
	if (!types_are(class_getInstanceMethod(object_getClass(array), count), "Q@:")) return -1;
	unsigned long n = ((unsigned long (*)(id, SEL))objc_msgSend)(array, count);
	return n <= LIVE_NODES ? (int)n : -1;
}

static id
live_parsed(id obj, SEL sel)
{
	id list = ((graph_getter)live_was_parsed)(obj, sel);
	if (!hakios_camera_single_live()) return list;
	@try {
		int count = live_list_count(list), connections = count < 0 ? -1 : 0;
		const char *type = "-";
		id it = count > 0 ? graph_object(list, "objectEnumerator") : nil;
		for (int i = 0; i < count; ++i) {
			id cfg = graph_object(it, "nextObject");
			if (i == 0 && cfg) type = object_getClassName(cfg);
			if (!cfg || strcmp(object_getClassName(cfg), "FigCaptureSessionParsedPreviewSinkConfiguration")) {
				connections = -1;
				break;
			}
			/* Both selectors are plain getters. Do not consume any source output. */
			int other = live_list_count(graph_object(cfg, "secondaryVideoPreviewSinkConnectionConfigurations"));
			if (other < 0) { connections = -1; break; }
			connections += other + (graph_object(cfg, "videoPreviewSinkConnectionConfiguration") != nil);
		}
		live_parsed_result(list != nil, type, count, connections);
	} @catch (id ex) {
		live_parsed_result(list != nil, "-", -1, -1);
	}
	return list;
}

/* The device build is non-ARC. No graph-owned array is enumerated on the
 * timer queue. Hold the objects, not the *contents* of any pixel buffers. */
static id
live_hold(id obj)
{
	return obj ? ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName("retain")) : nil;
}

static void
live_drop(id obj)
{
	if (obj) ((void (*)(id, SEL))objc_msgSend)(obj, sel_registerName("release"));
}

static long long
live_number(id obj, const char *key)
{
	if (!obj) return -1;
	SEL sel = sel_registerName(key);
	Method m = class_getInstanceMethod(object_getClass(obj), sel);
	if (types_are(m, "q@:")) return ((int64_t (*)(id, SEL))objc_msgSend)(obj, sel);
	if (types_are(m, "I@:")) return ((unsigned (*)(id, SEL))objc_msgSend)(obj, sel);
	if (types_are(m, "i@:")) return ((int (*)(id, SEL))objc_msgSend)(obj, sel);
	if (types_are(m, "B@:")) return !!((BOOL (*)(id, SEL))objc_msgSend)(obj, sel);
	return -1;
}

/* Only the named, scalar fields of this build. Unknown stays unknown.
 * Never read an object reference through an untyped offset. */
static const char *
live_field(id obj, const char *name, const char *encoding, size_t size)
{
	if (!obj) return NULL;
	Class cls = object_getClass(obj);
	Ivar iv = class_getInstanceVariable(cls, name);
	const char *type = iv ? ivar_getTypeEncoding(iv) : NULL;
	if (!type || strcmp(type, encoding)) return NULL;
	size_t pos = (size_t)ivar_getOffset(iv), total = class_getInstanceSize(cls);
	return pos <= total && size <= total - pos && pos % size == 0 ? (const char *)obj + pos : NULL;
}

static int
live_flag(id obj, const char *name)
{
	const char *p = live_field(obj, name, "B", 1);
	if (!p) p = live_field(obj, name, "AB", 1);
	return p ? !!__atomic_load_n(p, __ATOMIC_RELAXED) : -1;
}

static long long
live_scalar(id obj, const char *name, const char *type)
{
	unsigned n = type[strlen(type) - 1] == 'q' ? 8 : 4;
	const char *p = live_field(obj, name, type, n);
	if (!p) return -1;
	if (n == 8) return __atomic_load_n((const int64_t *)p, __ATOMIC_RELAXED);
	if (type[0] == 'I') return __atomic_load_n((const uint32_t *)p, __ATOMIC_RELAXED);
	return __atomic_load_n((const int32_t *)p, __ATOMIC_RELAXED);
}

/* No client descriptions or arbitrary NSStrings in the log. Only constant
 * role names, otherwise identify the actual instance by class and number. */
static const char *
live_role(id obj)
{
	static const char *const roles[] = { "Preview Scaler", "PrimaryScaler", "Preview", "StillImage",
	    "Still Image", "Video", "Preview Stitcher", "Image Queue", "Audio", "Metadata", "Video Capture" };
	id name = graph_object(obj, "name");
	SEL utf = sel_registerName("UTF8String");
	if (name && types_are(class_getInstanceMethod(object_getClass(name), utf), "*@:")) {
		const char *s = ((const char *(*)(id, SEL))objc_msgSend)(name, utf);
		for (unsigned i = 0; s && i < sizeof(roles)/sizeof(*roles); i++)
			if (!strcmp(s, roles[i])) return roles[i];
	}
	return "-";
}

static void
live_source(id source, unsigned serial, unsigned i)
{
	/* PrimaryScaler is slot zero. Only inspect its two booleans when
	 * the runtime confirms the complete prefix, including field names. */
	const char *prefix = "[23{BWStreamOutputStorage=\"type\"i\"flags\"I\"ready\"B\"enabled\"B";
	Class cls = object_getClass(source);
	Ivar field = class_getInstanceVariable(cls, "_outputsStorage");
	const char *type = field ? ivar_getTypeEncoding(field) : NULL;
	int ready = -1, enabled = -1;
	if (type && !strncmp(type, prefix, strlen(prefix)) && ivar_getOffset(field) >= 0 &&
	    (size_t)ivar_getOffset(field) + 10 <= class_getInstanceSize(cls)) {
		const unsigned char *p = (const unsigned char *)source + ivar_getOffset(field);
		ready = __atomic_load_n(p + 8, __ATOMIC_RELAXED);
		enabled = __atomic_load_n(p + 9, __ATOMIC_RELAXED);
	}
	say(LIVE "g=%u n=%u primary ready=%d enabled=%d discard=%d aspect=%d prepared=%d first=%d\n",
	    serial, i, ready, enabled, live_flag(source, "_discardOutputSampleBuffers"),
	    live_flag(source, "_dynamicAspectRatioChangePending"), live_flag(source, "_dynamicAspectRatioGraphPrepared"),
	    live_flag(source, "_dynamicAspectRatioFirstBufferReceived"));
}

static unsigned
live_link(struct live_trace *t, unsigned index)
{
	id c = t->list[index].connection;
	if (!c) return 0;
	for (unsigned j = 0; j < index; j++)
		if (t->list[j].connection == c) return j + 1;
	return index + 1;
}

/* A cancellable prepare wraps the plain call, but direct prepares do not
 * set the cancellation flag. Track the common selector on each distinct
 * implementation reached from this graph, including inherited ones. */
static pthread_mutex_t live_methods_lock = PTHREAD_MUTEX_INITIALIZER;
static Method live_methods[LIVE_NODES];
static unsigned live_method_count;
static id live_busy[LIVE_NODES];

static void
live_watch_prepare(id node)
{
	SEL sel = sel_registerName("prepareForCurrentConfigurationToBecomeLive");
	Method m = class_getInstanceMethod(object_getClass(node), sel);
	if (!types_are(m, "v@:")) return;
	pthread_mutex_lock(&live_methods_lock);
	@try {
		unsigned i = 0;
		while (i < live_method_count && live_methods[i] != m) i++;
		if (i == live_method_count && i < LIVE_NODES) {
			IMP original = method_getImplementation(m);
			IMP trace = imp_implementationWithBlock(^(id current) {
				pthread_mutex_lock(&live_lock);
				unsigned slot = 0;
				while (slot < LIVE_NODES && live_busy[slot]) slot++;
				if (slot < LIVE_NODES) live_busy[slot] = current;
				pthread_mutex_unlock(&live_lock);
				@try {
					((void (*)(id, SEL))original)(current, sel);
				} @finally {
					pthread_mutex_lock(&live_lock);
					if (slot < LIVE_NODES) live_busy[slot] = nil;
					pthread_mutex_unlock(&live_lock);
				}
			});
			if (trace) {
				live_methods[live_method_count++] = m;
				method_setImplementation(m, trace);
			}
		}
	} @finally {
		pthread_mutex_unlock(&live_methods_lock);
	}
}

static int
live_preparing(id node)
{
	Method m = class_getInstanceMethod(object_getClass(node), sel_registerName("prepareForCurrentConfigurationToBecomeLive"));
	int busy = -1;
	pthread_mutex_lock(&live_methods_lock);
	for (unsigned i = 0; i < live_method_count; i++) if (live_methods[i] == m) busy = 0;
	pthread_mutex_unlock(&live_methods_lock);
	pthread_mutex_lock(&live_lock);
	for (unsigned i = 0; i < LIVE_NODES; i++) if (live_busy[i] == node) busy = 1;
	pthread_mutex_unlock(&live_lock);
	return busy;
}

static void
live_snapshot(void *context)
{
	struct live_trace *t = context;
	unsigned s = t->serial;
	@autoreleasepool {
	@try {
		pthread_mutex_lock(&live_lock);
		struct cam_live_counts now = live_counts;
		pthread_mutex_unlock(&live_lock);
		say(LIVE "g=%u 2s running=%d err=%lld deferred=%lld started=%d nodes=%u ports=%u truncated=%d\n", s,
		    live_flag(t->graph, "_running"), live_number(t->graph, "errorStatus"),
		    live_scalar(t->graph, "_deferredPrepareState", "Ai"),
		    live_flag(t->graph, "_haveStartedOrCancelledDeferredSourceNodes"), t->count, t->ports, t->truncated);
		say(LIVE "g=%u parsed=%d type=%.48s configs=%d connections=%d reads=%u metal=%d queue=%d\n",
		    s, t->build.parsed, t->build.type, t->build.items, t->build.connections, t->build.reads,
		    t->build.metal, t->build.queue);
		say(LIVE "g=%u willEmit=%u errors=%u last=%d sink=%u\n", s, now.calls - t->before.calls,
		    now.errors - t->before.errors, now.errors == t->before.errors ? 0 : now.last, now.sink - t->before.sink);
		for (unsigned i = 0; i < t->count; i++) {
			id node = t->nodes[i];
			say(LIVE "g=%u n=%u %.48s %.18s re=%lld req=%lld prep=%lld live=%lld busy=%d active=%lld src=%lld\n",
			    s, i, object_getClassName(node), live_role(node), live_number(node, "supportsLiveReconfiguration"),
			    live_number(node, "requestedConfigurationID"), live_number(node, "preparedConfigurationID"),
			    live_number(node, "liveConfigurationID"), live_preparing(node),
			    live_number(node, "isActive"), live_number(node, "sourceStartState"));
			if (!strcmp(object_getClassName(node), "BWMultiStreamCameraSourceNode")) live_source(node, s, i);
		}
		for (unsigned i = 0; i < t->ports; i++) {
			struct live_port *p = t->list + i;
			id v = p->port, c = p->connection;
			unsigned link = live_link(t, i);
			say(LIVE "g=%u n=%u %c%u %.18s link=%u fmt=%d req=%lld live=%lld msgs=%lld in=%lld out=%lld drop=%lld gate=%lld\n",
			    s, p->node, p->output ? 'o' : 'i', p->index, live_role(v), link, types_are(class_getInstanceMethod(object_getClass(v), sel_registerName("liveFormat")), "@@:") ?
			    (graph_object(v, "liveFormat") != nil) : -1,
			    live_number(v, "requestedConfigurationID"), live_number(v, "liveConfigurationID"),
			    live_scalar(v, "_numberOfConfigurationDidBecomeLiveMessagesReceived", "I"),
			    live_scalar(v, "_numberOfBuffersReceived", "I"), live_number(v, "numberOfBuffersEmitted"),
			    live_number(v, "numberOfBuffersDropped"), live_number(v, p->output ? "discardsSampleData" : "isEnabled"));
			if (link == i + 1)
				say(LIVE "g=%u link=%u suspended=%d resume=%d attach=%d events=%d allow=%lld bypass=%d\n",
				    s, link, live_flag(c, "_suspended"), live_flag(c, "_waitingForDeferredResume"),
				    live_flag(c, "_waitingForDeferredAttach"), live_flag(c, "_resumedForEventsOnly"),
				    live_scalar(c, "_allowedLiveConfigurationID", "Aq"), live_flag(c, "_bypassed"));
		}
		say(LIVE "g=%u end\n", s);
	} @catch (id ex) {
		say(LIVE "g=%u snapshot refused %.48s\n", s, object_getClassName(ex));
	}
	for (unsigned i = 0; i < t->ports; i++) {
		live_drop(t->list[i].connection);
		live_drop(t->list[i].port);
	}
	for (unsigned i = 0; i < t->count; i++) live_drop(t->nodes[i]);
	live_drop(t->graph);
	free(t);
	}
}

static void
live_arm(id graph)
{
	unsigned s = __atomic_add_fetch(&live_started, 1, __ATOMIC_RELAXED);
	if (!graph || s > LIVE_STARTS) return;
	struct live_trace *t = calloc(1, sizeof(*t));
	if (!t) return;
	t->serial = s;
	t->build = live_take_build();
	t->graph = live_hold(graph);
	pthread_mutex_lock(&live_lock);
	t->before = live_counts;
	pthread_mutex_unlock(&live_lock);
	@try {
		/* Snapshot even disconnected graph members, not just reachable sinks. */
		Ivar iv = class_getInstanceVariable(object_getClass(graph), "_nodes");
		const char *type = iv ? ivar_getTypeEncoding(iv) : NULL;
		id list = type && !strcmp(type, "@\"NSMutableArray\"") ? object_getIvar(graph, iv) : nil;
		id it = list ? graph_object(list, "objectEnumerator") : graph_object(graph, "_breadthFirstEnumerator");
		id node;
		while ((node = graph_object(it, "nextObject"))) {
			if (t->count == LIVE_NODES) { t->truncated = true; break; }
			unsigned n = t->count++;
			t->nodes[n] = live_hold(node);
			live_watch_prepare(node);
			for (unsigned o = 0; o < 2; o++) {
				id ports = graph_object(node, o ? "outputs" : "inputs");
				id iter = graph_object(ports, "objectEnumerator");
				id v;
				unsigned j = 0;
				while ((v = graph_object(iter, "nextObject"))) {
					if (t->ports == LIVE_PORTS) { t->truncated = true; break; }
					struct live_port *p = &t->list[t->ports++];
					p->node = n;
					p->output = o;
					p->index = j++;
					p->port = live_hold(v);
					p->connection = live_hold(graph_object(v, "connection"));
				}
			}
		}
		if (!it || !t->count || !t->ports) t->truncated = true;
	} @catch (id ex) {
		t->truncated = true;
	}
	say(LIVE "g=%u start nodes=%u ports=%u\n", s, t->count, t->ports);
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC),
	    dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), t, live_snapshot);
}

static int
live_emit(id stream, SEL sel, void *sample, BOOL controls, BOOL stills)
{
	int status = ((int (*)(id, SEL, void *, BOOL, BOOL))live_was_emit)(stream, sel, sample, controls, stills);
	if (hakios_camera_single_live()) live_source_result(status);
	return status;
}

static void
live_display(id session, SEL sel, id sink, BOOL timeout)
{
	if (hakios_camera_single_live()) say(LIVE "display timeout=%d\n", !!timeout);
	((void (*)(id, SEL, id, BOOL))live_was_display)(session, sel, sink, timeout);
}

static void
live_remote(id session, SEL sel, id sink)
{
	if (hakios_camera_single_live()) say(LIVE "remote first=1\n");
	((void (*)(id, SEL, id))live_was_remote)(session, sel, sink);
}

static void
live_wait(id graph, SEL sel, BOOL stopping)
{
	if (hakios_camera_single_live()) say(LIVE "wait stop=%d\n", !!stopping);
	((void (*)(id, SEL, BOOL))live_was_wait)(graph, sel, stopping);
}

static void
live_install(bool render)
{
	bool src = replace("BWFigVideoCaptureStream", "sourceNodeWillEmitVideoSampleBuffer:drivesCameraControls:deliversStills:",
	    "i@:^{}BB", (IMP)live_emit, &live_was_emit);
	bool display = replace("BWFigCaptureSession", "imageQueueSinkNodeDidDisplayFirstFrame:timedOut:",
	    "v@:@B", (IMP)live_display, &live_was_display);
	bool remote = replace("BWFigCaptureSession", "remoteQueueSinkNodeDidDeliverFirstVideoFrame:",
	    "v@:@", (IMP)live_remote, &live_was_remote);
	bool wait = replace("BWGraph", "waitForStartOrCommitToCompleteWithWillBeStoppedImmediately:",
	    "v@:B", (IMP)live_wait, &live_was_wait);
	bool parsed = replace("FigCaptureSessionParsedConfiguration", "parsedPreviewSinkConfigurations", "@@:", (IMP)live_parsed, &live_was_parsed);
	bool metal = replace_class_method("FigMetalContext", "metalDevice", "@@:", (IMP)live_metal, &live_was_metal);
	bool q = replace("CMMTLDevice", "newCommandQueue", "@@:", (IMP)live_queue, &live_was_queue);
	say(LIVE "armed render=%d emit=%d display=%d remote=%d wait=%d parsed=%d metal=%d queue=%d\n",
	    render, src, display, remote, wait, parsed, metal, q);
	graph_observe = live_arm;
}
#undef LIVE
#endif
#endif
