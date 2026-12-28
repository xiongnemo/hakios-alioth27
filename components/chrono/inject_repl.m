/* chronod only. The dynamic BoardServices clients appear after launch.
 * Keep their own remoteTarget, protocol conformance and all other methods.
 * Never interrupt a shared connection or borrow the caller's NSError **. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <CommonCrypto/CommonDigest.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <time.h>
#include "reply.h"

static void note(const char *message, unsigned kind)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "chrono-repl: %s kind=%u pid=%d\n", message, kind, getpid());
		close(fd);
	}
}

static NSData *encode(NSDictionary *dict)
{
	return [NSPropertyListSerialization dataWithPropertyList:dict format:NSPropertyListBinaryFormat_v1_0
	    options:0 error:NULL];
}

static NSDictionary *dictionary(NSData *data)
{
	if (![data isKindOfClass:NSData.class] || data.length == 0 || data.length > 16384) return nil;
	id obj = [NSPropertyListSerialization propertyListWithData:data options:NSPropertyListImmutable
	    format:NULL error:NULL];
	return [obj isKindOfClass:NSDictionary.class] ? obj : nil;
}

/* GetClientDescriptor.clientDescriptor is required, including on an unpaired
 * phone. Use the same predefined descriptor as ReplicatorCore. A malformed
 * success can trap in Swift's decoder, so this experiment pins the input. */
static NSData *stockReply(void)
{
	static const unsigned char digest[CC_SHA256_DIGEST_LENGTH] = {
		0x02,0x51,0xbb,0x5f,0x77,0x3c,0xe7,0xff,0xfb,0x8e,0xaa,0x9f,0x46,0x80,0xba,0x60,
		0xe7,0x03,0xef,0xf2,0xf8,0xe5,0x26,0x6d,0x01,0x23,0x96,0x02,0xdc,0x6d,0x1a,0xe8
	};
	unsigned char hash[CC_SHA256_DIGEST_LENGTH];
	NSData *wire = [NSData dataWithContentsOfFile:
	    @"/System/Library/replicatord/clientDescriptors/com.apple.chronod.plist"];
	if (wire.length != 6930 || !CC_SHA256(wire.bytes, (CC_LONG)wire.length, hash) ||
	    memcmp(hash, digest, sizeof(hash))) return nil;
	NSDictionary *desc = dictionary(wire);
	if (![desc[@"id"] isEqual:@"com.apple.chronod"]) return nil;
	return encode(@{@"clientDescriptor":desc});
}

/* Only these three idempotent queries share a flight. Both GetDevices
 * reply types use the same keyed property list, on separate connections. */
@interface HKReplReply : NSObject {
@public
	dispatch_group_t group;
	dispatch_time_t deadline;
	NSData *value;
	NSError *failure;
	struct cr_flight status;
}
@end
@implementation HKReplReply
@end

typedef NSData *(*GetDevices)(id, SEL, NSError **);
typedef NSData *(*GetDescriptor)(id, SEL, NSData *, NSError **);
static NSData *emptyDevices, *localDescriptor;
static pthread_mutex_t stateLock = PTHREAD_MUTEX_INITIALIZER;
static HKReplReply *pending[CR_COUNT];
static unsigned notices[CR_COUNT];

static NSData *query(enum cr_kind kind, IMP original, id target, SEL op, NSData *arg, NSError **error)
{
	pthread_mutex_lock(&stateLock);
	HKReplReply *r = pending[kind];
	/* A late answer never goes to a stack which has returned. Pass it to
	 * exactly one matching query within two seconds, then ask afresh. */
	enum cr_action action = cr_action_for(r ? &r->status : NULL,
	    r && r->status.finished ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0);
	if (r && r->status.finished) pending[kind] = nil;
	if (action == CR_BEGIN) {
		r = [HKReplReply new];
		r->group = dispatch_group_create();
		dispatch_group_enter(r->group);
		r->deadline = dispatch_time(DISPATCH_TIME_NOW, (int64_t)CR_SECONDS * NSEC_PER_SEC);
		pending[kind] = r;
	}
	pthread_mutex_unlock(&stateLock);
	if (action == CR_BEGIN) {
		NSData *parameter = [arg copy];
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			@autoreleasepool {
				NSError *local = nil;
				NSData *answer = kind == CR_DESCRIPTOR ?
				    ((GetDescriptor)original)(target, op, parameter, &local) :
				    ((GetDevices)original)(target, op, &local);
				pthread_mutex_lock(&stateLock);
				r->value = answer;
				r->failure = local;
				BOOL late = cr_complete(&r->status, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
				if (!late) pending[kind] = nil;
				static bool observed[CR_COUNT];
				bool first = !observed[kind];
				observed[kind] = true;
				pthread_mutex_unlock(&stateLock);
				dispatch_group_leave(r->group);
				if (first) note(late ? "real reply after timeout" :
				    (answer ? "real reply" : "real error"), kind);
			}
		});
	}
	if (action == CR_BEGIN || action == CR_JOIN) dispatch_group_wait(r->group, r->deadline);
	pthread_mutex_lock(&stateLock);
	BOOL report = cr_timeout(&r->status) && notices[kind]++ < 4;
	BOOL real = r->status.finished;
	pthread_mutex_unlock(&stateLock);
	if (real) {
		if (error) *error = r->failure;
		return r->value;
	}
	if (report) note(kind == CR_DESCRIPTOR ? "timeout 2s stock descriptor" : "timeout 2s empty devices", kind);
	if (error) *error = nil;
	return kind == CR_DESCRIPTOR ? localDescriptor : emptyDevices;
}

/* Check the two runtime-generated proxy classes, not a local server class
 * which happens to implement a selector with the same spelling. */
static Protocol *protocols[2], *migration;
static Class proxyBase, hooked[2];
static pthread_mutex_t installLock = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t serviceBase;
static id (*remoteTarget)(id, SEL);

static Method own(Class cls, SEL sel)
{
	unsigned n = 0;
	Method *all = class_copyMethodList(cls, &n);
	Method result = NULL;
	for (unsigned i = 0; i < n; ++i) {
		if (method_getName(all[i]) == sel) { result = all[i]; break; }
	}
	free(all);
	return result;
}

static bool matches(Method m, Protocol *p, SEL op, enum cr_kind kind)
{
	struct objc_method_description d = protocol_getMethodDescription(p, op, YES, YES);
	return m && d.name == op && cr_encoding(kind, d.types) && cr_encoding(kind, method_getTypeEncoding(m));
}

static void install(Class cls, enum cr_kind kind)
{
	if (!cls || (kind != CR_DATA && kind != CR_CONTROL)) return;
	pthread_mutex_lock(&installLock);
	if (hooked[kind]) {
		pthread_mutex_unlock(&installLock);
		return;
	}
	Protocol *protocol = protocols[kind];
	SEL devices = sel_registerName("devicesAndReturnError:");
	SEL descriptor = sel_registerName("clientDescriptorWithParameters:error:");
	Method md = own(cls, devices), mc = own(cls, descriptor);
	Class base = class_getSuperclass(cls);
	while (base && base != proxyBase) base = class_getSuperclass(base);
	if (base != proxyBase || !class_conformsToProtocol(cls, protocol) ||
	    class_conformsToProtocol(cls, migration) || class_conformsToProtocol(cls, protocols[1-kind]) ||
	    !matches(md, protocol, devices, kind) ||
	    (kind == CR_DATA && !matches(mc, protocol, descriptor, CR_DESCRIPTOR))) {
		static unsigned refused;
		bool first = !(refused & (1u << kind));
		refused |= 1u << kind;
		pthread_mutex_unlock(&installLock);
		if (first) note("unchanged proxy ABI", kind);
		return;
	}
	IMP oldDevices = method_getImplementation(md);
	IMP get = imp_implementationWithBlock(^NSData *(id target, NSError **out) {
		return query(kind, oldDevices, target, devices, nil, out);
	});
	IMP describe = NULL;
	if (kind == CR_DATA) {
		IMP original = method_getImplementation(mc);
		describe = imp_implementationWithBlock(^NSData *(id target, NSData *wire, NSError **out) {
			NSDictionary *params = dictionary(wire);
			if (params.count != 1 || ![params[@"clientID"] isEqual:@"com.apple.chronod"])
				return ((GetDescriptor)original)(target, descriptor, wire, out);
			return query(CR_DESCRIPTOR, original, target, descriptor, wire, out);
		});
	}
	if (get && (kind != CR_DATA || describe)) {
		if (describe) method_setImplementation(mc, describe);
		method_setImplementation(md, get);
		hooked[kind] = cls;
	} else {
		if (get) imp_removeBlock(get);
		if (describe) imp_removeBlock(describe);
	}
	bool ok = hooked[kind] != Nil;
	pthread_mutex_unlock(&installLock);
	note(ok ? "bound proxy" : "unchanged allocation", kind);
}

__attribute__((noinline)) static id checkedTarget(id caller, SEL cmd)
{
	uintptr_t pc = (uintptr_t)__builtin_return_address(0);
	id target = remoteTarget(caller, cmd);
	enum cr_kind kind = cr_source(pc - serviceBase);
	if (target && kind != CR_COUNT) install(object_getClass(target), kind);
	return target;
}

/* 24B119 only. Verify both image identities before using any relative PC. */
static uintptr_t image(const char *name, const uint8_t uuid[16])
{
	for (uint32_t i = 0, n = _dyld_image_count(); i < n; ++i) {
		const char *path = _dyld_get_image_name(i);
		const char *leaf = path ? strrchr(path, '/') : NULL;
		if (!leaf || strcmp(leaf + 1, name)) continue;
		const struct mach_header_64 *h = (const void *)_dyld_get_image_header(i);
		if (!h || h->magic != MH_MAGIC_64) return 0;
		const uint8_t *p = (const uint8_t *)(h + 1);
		uint32_t left = h->sizeofcmds;
		for (uint32_t j = 0; j < h->ncmds && left >= sizeof(struct load_command); ++j) {
			const struct load_command *c = (const void *)p;
			if (c->cmdsize < sizeof(*c) || c->cmdsize > left) return 0;
			if (c->cmd == LC_UUID && c->cmdsize == sizeof(struct uuid_command)) {
				const struct uuid_command *u = (const void *)p;
				return memcmp(u->uuid, uuid, 16) ? 0 : (uintptr_t)h;
			}
			p += c->cmdsize;
			left -= c->cmdsize;
		}
	}
	return 0;
}

__attribute__((constructor)) static void chrono_repl_init(void)
{
	/* Boot-arg chrono_repl=1: in chronod only, bound waits for the device
	 * lists and chronod's own predefined descriptor to two seconds. */
	char args[4096];
	size_t n = sizeof(args);
	if (sysctlbyname("kern.bootargs", args, &n, NULL, 0) || !n || n > sizeof(args) ||
	    args[n - 1] || !cr_requested(getprogname(), args)) return;
	static const uint8_t rs[16] = {0xb4,0x2e,0x3c,0x47,0x58,0x35,0x36,0xcb,0x80,0x21,0x91,0xca,0x7b,0x20,0x1a,0x1a};
	static const uint8_t bs[16] = {0x42,0xc2,0xab,0x22,0x31,0xc9,0x3b,0x06,0xb7,0xbf,0x61,0x2b,0x53,0x33,0xb3,0xe8};
	serviceBase = image("ReplicatorServices", rs);
	if (!serviceBase || !image("BoardServices", bs)) {
		note("unchanged image", CR_COUNT);
		return;
	}
	@autoreleasepool {
		protocols[0] = objc_getProtocol("_TtP18ReplicatorServices20ReplicationXPCServer_");
		protocols[1] = objc_getProtocol("_TtP18ReplicatorServices26ReplicatorControlXPCServer_");
		migration = objc_getProtocol("_TtP18ReplicatorServices18MigrationXPCServer_");
		proxyBase = objc_lookUpClass("BSXPCServiceConnectionProxy");
		Class connection = objc_lookUpClass("BSServiceConnection");
		Method m = connection ? own(connection, sel_registerName("remoteTarget")) : NULL;
		if (!m || !proxyBase || !protocols[0] || !protocols[1] || !migration ||
		    !method_getTypeEncoding(m) || strcmp(method_getTypeEncoding(m), "@16@0:8")) {
			note("unchanged framework ABI", CR_COUNT);
			return;
		}
		emptyDevices = encode(@{@"devices": @[]});
		localDescriptor = stockReply();
		if (!emptyDevices || !localDescriptor) {
			note("unchanged descriptor", CR_COUNT);
			return;
		}
		remoteTarget = (id (*)(id, SEL))method_getImplementation(m);
		method_setImplementation(m, (IMP)checkedTarget);
		note("armed 24B119 bound_ms=2000", CR_COUNT);
	}
}
