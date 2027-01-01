/*
 * Host tests of Darwin's capture device (components/camera/src/camera_device.c), the file itself included here with the
 * picture processor it is built with (camera_isp.c): what it is given of CoreFoundation, CoreMedia, CoreVideo, libdispatch
 * and the vendor's dlsym() is this file's (just enough of each, every CF object counted), and /dev/hakios-camera is a
 * kernel of the test's, read and written through the file's own open(), read(), write() and close(). The device is made
 * with its create function, as the capture stack's vendor makes it; the scenarios set its streams' properties, start and
 * stop them as the capture graph does, and look at what the kernel saw and what was left allocated. Darwin's headers are
 * not on a Linux host: workbench/run.sh builds this against empty ones of the same names, with clang for the file's one
 * block type (-fblocks; the handler given here is a block laid out by hand, so no blocks runtime is needed).
 *
 *   camera_device_test               the scenarios' names
 *   camera_device_test SCENARIO      one scenario a process
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "../userland/userland/src/board/camera.h"
#include "../include/board/camera_map.h"
#include "../include/board/cpu_mhz.h"

static int failures, checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

/* ---- the allocations of the two files, counted ---------------------------------------------------------------- */

static long outstanding;                /* their malloc()s and calloc()s less their free()s */

static void *
counted(void *p)
{
	if (p != NULL) {
		__atomic_add_fetch(&outstanding, 1, __ATOMIC_RELAXED);
	}
	return p;
}

static unsigned raw_allocs;
static void *counted_malloc(size_t n)
{
	if (n >= HAKIOS_CAMERA_RAW) { ++raw_allocs; return NULL; }
	return counted(malloc(n));
}

static void *counted_calloc(size_t n, size_t size)
{
	if (n && size > (HAKIOS_CAMERA_RAW - 1) / n) { ++raw_allocs; return NULL; }
	return counted(calloc(n, size));
}

static void
counted_free(void *p)
{
	if (p != NULL) {
		__atomic_sub_fetch(&outstanding, 1, __ATOMIC_RELAXED);
	}
	free(p);
}

/* ---- CoreFoundation, CoreMedia and CoreVideo: one kind of object, counted ------------------------------------- */

typedef unsigned char Boolean;
typedef long CFIndex;
typedef unsigned long CFTypeID;
typedef int32_t OSStatus;
typedef int32_t CVReturn;
typedef uint32_t CFStringEncoding;
typedef uint32_t CVAttachmentMode, CMAttachmentMode;
typedef uint64_t CVPixelBufferLockFlags;
typedef const void *CFTypeRef;
typedef const struct cf *CFStringRef, *CFNumberRef, *CFBooleanRef, *CFDictionaryRef, *CFArrayRef, *CFAllocatorRef, *CFSetRef;
typedef struct cf *CFMutableDictionaryRef, *CFMutableSetRef, *CVPixelBufferRef, *CVImageBufferRef, *CVPixelBufferPoolRef,
    *CMSampleBufferRef, *CMClockRef, *CMVideoFormatDescriptionRef;
typedef enum { kCFNumberSInt64Type = 4, kCFNumberFloatType = 5, kCFNumberDoubleType = 6 } CFNumberType;
typedef void (*CFDictionaryApplierFunction)(const void *key, const void *value, void *context);
typedef struct {
	int64_t value;
	int32_t timescale;
	uint32_t flags;
	int64_t epoch;
} CMTime;
typedef void *dispatch_queue_t;
typedef struct {
	uint32_t numer, denom;
} mach_timebase_info_data_t;

#define CF_MAGIC                0x43464f42      /* (a block, or anything else not made here, has none: never counted) */
enum { T_STRING = 1, T_NUMBER, T_BOOLEAN, T_DICTIONARY, T_ARRAY, T_SET, T_POOL, T_PIXEL_BUFFER, T_CLOCK, T_OTHER, T_DERIVED };

struct cf {
	uint32_t        magic;
	CFTypeID        type;
	int             refs;                   /* -1: a constant, never freed */
	double          number;
	int64_t         integer;
	const char *    string;
	CFIndex         count, capacity;
	const void **   keys, **values;         /* a dictionary's (a set's keys only), an array's values */
	struct cf *     attachments;
	uint32_t        width, height, format;  /* a pool's and its pixel buffers' */
	uint8_t *       plane[2];
	size_t          row_bytes[2], plane_height[2];
	struct cf *     pool;
	int             outstanding;            /* a pool's buffers not released */
	const void *    vtable;                 /* a derived object's */
	void *          storage;
};

static long live;                       /* CF objects made here and not freed */
static void derived_finalize(struct cf *o);

#define kCFStringEncodingUTF8   0x08000100
#define kCVReturnSuccess        0
#define kCVAttachmentMode_ShouldPropagate 1
#define kCMAttachmentMode_ShouldPropagate 1
#define QOS_CLASS_USER_INTERACTIVE 0x21
#define CF_CONSTANT(t, ...)     { .magic = CF_MAGIC, .type = (t), .refs = -1, __VA_ARGS__ }
#define CFSTR(s)                ({ static struct cf cfstr_ = CF_CONSTANT(T_STRING, .string = (s)); (CFStringRef)&cfstr_; })

static struct cf true_object = CF_CONSTANT(T_BOOLEAN, .number = 1), false_object = CF_CONSTANT(T_BOOLEAN, .number = 0);
#define kCFBooleanTrue          ((CFBooleanRef)&true_object)
#define kCFBooleanFalse         ((CFBooleanRef)&false_object)
static const int kCFTypeArrayCallBacks, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks, kCFTypeSetCallBacks;
static struct cf cv_keys[6] = {
	CF_CONSTANT(T_STRING, .string = "ColorPrimaries"), CF_CONSTANT(T_STRING, .string = "YCbCrMatrix"),
	CF_CONSTANT(T_STRING, .string = "TransferFunction"), CF_CONSTANT(T_STRING, .string = "ITU_R_709_2"),
	CF_CONSTANT(T_STRING, .string = "ITU_R_601_4"), CF_CONSTANT(T_STRING, .string = "ITU_R_709_2 (transfer)"),
};
#define kCVImageBufferColorPrimariesKey                 ((CFStringRef)&cv_keys[0])
#define kCVImageBufferYCbCrMatrixKey                    ((CFStringRef)&cv_keys[1])
#define kCVImageBufferTransferFunctionKey               ((CFStringRef)&cv_keys[2])
#define kCVImageBufferColorPrimaries_ITU_R_709_2        ((CFStringRef)&cv_keys[3])
#define kCVImageBufferYCbCrMatrix_ITU_R_601_4           ((CFStringRef)&cv_keys[4])
#define kCVImageBufferTransferFunction_ITU_R_709_2      ((CFStringRef)&cv_keys[5])

static struct cf *
cf_new(CFTypeID type)
{
	struct cf *o = calloc(1, sizeof(*o));

	o->magic = CF_MAGIC;
	o->type = type;
	o->refs = 1;
	__atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
	return o;
}

static bool
counted_object(CFTypeRef p)
{
	return p != NULL && ((const struct cf *)p)->magic == CF_MAGIC;
}

static CFTypeRef
CFRetain(CFTypeRef p)
{
	struct cf *o = (struct cf *)p;

	if (p == NULL) {
		printf("FAIL: CFRetain(NULL)\n");
		abort();
	}
	if (counted_object(p) && o->refs >= 0) {
		__atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
	}
	return p;
}

static void
CFRelease(CFTypeRef p)
{
	struct cf *o = (struct cf *)p;

	if (p == NULL) {
		printf("FAIL: CFRelease(NULL)\n");
		abort();
	}
	if (!counted_object(p) || o->refs < 0 || __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) > 0) {
		return;
	}
	if (o->type == T_DERIVED) {
		derived_finalize(o);
		free(o->storage);
	}
	for (CFIndex i = 0; i < o->count; i++) {
		if (o->keys != NULL) {
			CFRelease(o->keys[i]);
		}
		if (o->values != NULL) {
			CFRelease(o->values[i]);
		}
	}
	free(o->keys);
	free(o->values);
	free((void *)(o->type == T_STRING ? o->string : NULL));
	if (o->attachments != NULL) {
		CFRelease(o->attachments);
	}
	if (o->type == T_PIXEL_BUFFER) {
		free(o->plane[0]);
		free(o->plane[1]);
		__atomic_sub_fetch(&o->pool->outstanding, 1, __ATOMIC_RELAXED);
		CFRelease(o->pool);
	}
	o->magic = 0;
	free(o);
	__atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED);
}

static CFTypeID CFStringGetTypeID(void) { return T_STRING; }
static CFTypeID CFNumberGetTypeID(void) { return T_NUMBER; }
static CFTypeID CFBooleanGetTypeID(void) { return T_BOOLEAN; }
static CFTypeID CFDictionaryGetTypeID(void) { return T_DICTIONARY; }
static CFTypeID CFArrayGetTypeID(void) { return T_ARRAY; }
static CFTypeID CVPixelBufferPoolGetTypeID(void) { return T_POOL; }
static CFTypeID CFGetTypeID(CFTypeRef p) { return counted_object(p) ? ((const struct cf *)p)->type : 0; }
static Boolean CFBooleanGetValue(CFBooleanRef b) { return b->number != 0; }

static Boolean
CFEqual(CFTypeRef a, CFTypeRef b)
{
	const struct cf *x = a, *y = b;

	if (a == b) {
		return true;
	}
	if (!counted_object(a) || !counted_object(b) || x->type != y->type) {
		return false;
	}
	return x->type == T_STRING ? strcmp(x->string, y->string) == 0 : x->type == T_NUMBER ? x->number == y->number : false;
}

static CFStringRef
string_take(char *s)
{
	struct cf *o = cf_new(T_STRING);

	o->string = s;
	return o;
}

static CFStringRef
CFStringCreateWithCString(CFAllocatorRef allocator, const char *s, CFStringEncoding encoding)
{
	(void)allocator;
	(void)encoding;
	return string_take(strdup(s));
}

static Boolean
CFStringGetCString(CFStringRef s, char *out, CFIndex size, CFStringEncoding encoding)
{
	(void)encoding;
	if (!counted_object(s) || s->type != T_STRING || strlen(s->string) >= (size_t)size) {
		return false;
	}
	strcpy(out, s->string);
	return true;
}

static CFStringRef
CFCopyDescription(CFTypeRef p)
{
	const struct cf *o = p;
	char text[64];

	if (counted_object(p) && o->type == T_STRING) {
		return CFStringCreateWithCString(NULL, o->string, 0);
	}
	snprintf(text, sizeof(text), counted_object(p) && o->type == T_NUMBER ? "%g" : "<object>", o->number);
	return CFStringCreateWithCString(NULL, text, 0);
}

/* (as the file uses it: %s and %@ only) */
static CFStringRef
CFStringCreateWithFormat(CFAllocatorRef allocator, CFDictionaryRef options, CFStringRef format, ...)
{
	char out[512] = "";
	size_t n = 0;
	va_list ap;

	(void)allocator;
	(void)options;
	va_start(ap, format);
	for (const char *f = format->string; *f != '\0' && n + 1 < sizeof(out); f++) {
		const char *piece = NULL;
		char one[2] = { *f, 0 };

		if (f[0] == '%' && f[1] == 's') {
			piece = va_arg(ap, const char *);
			f++;
		} else if (f[0] == '%' && f[1] == '@') {
			CFTypeRef o = va_arg(ap, CFTypeRef);

			piece = counted_object(o) && ((const struct cf *)o)->type == T_STRING ? ((const struct cf *)o)->string : "<object>";
			f++;
		} else {
			piece = one;
		}
		n += (size_t)snprintf(out + n, sizeof(out) - n, "%s", piece);
		n = n >= sizeof(out) ? sizeof(out) - 1 : n;
	}
	va_end(ap);
	return string_take(strdup(out));
}

static CFNumberRef
CFNumberCreate(CFAllocatorRef allocator, CFNumberType type, const void *value)
{
	struct cf *o = cf_new(T_NUMBER);

	(void)allocator;
	o->number = type == kCFNumberSInt64Type ? (double)*(const int64_t *)value :
	    type == kCFNumberFloatType ? *(const float *)value : *(const double *)value;
	o->integer = type == kCFNumberSInt64Type ? *(const int64_t *)value : fabs(o->number) < 9e18 ? (int64_t)o->number : 0;
	return o;
}

static Boolean
CFNumberGetValue(CFNumberRef n, CFNumberType type, void *out)
{
	if (type == kCFNumberSInt64Type) {
		*(int64_t *)out = n->integer;
	} else if (type == kCFNumberFloatType) {
		*(float *)out = (float)n->number;
	} else {
		*(double *)out = n->number;
	}
	return true;
}

static void
put_pair(struct cf *d, const void *key, const void *value)
{
	if (d->count == d->capacity) {
		d->capacity = d->capacity * 2 + 8;
		d->keys = realloc(d->keys, sizeof(void *) * (size_t)d->capacity);
		d->values = d->type == T_SET ? NULL : realloc(d->values, sizeof(void *) * (size_t)d->capacity);
	}
	d->keys[d->count] = CFRetain(key);
	if (d->values != NULL) {
		d->values[d->count] = CFRetain(value);
	}
	d->count++;
}

static CFIndex
find_key(CFDictionaryRef d, const void *key)
{
	for (CFIndex i = 0; d != NULL && i < d->count; i++) {
		if (CFEqual(d->keys[i], key)) {
			return i;
		}
	}
	return -1;
}

static CFMutableDictionaryRef
CFDictionaryCreateMutable(CFAllocatorRef allocator, CFIndex capacity, const void *key_callbacks, const void *value_callbacks)
{
	(void)allocator;
	(void)capacity;
	(void)key_callbacks;
	(void)value_callbacks;
	return cf_new(T_DICTIONARY);
}

static CFDictionaryRef
CFDictionaryCreate(CFAllocatorRef allocator, const void **keys, const void **values, CFIndex n, const void *key_callbacks,
    const void *value_callbacks)
{
	struct cf *d = CFDictionaryCreateMutable(allocator, n, key_callbacks, value_callbacks);

	for (CFIndex i = 0; i < n; i++) {
		put_pair(d, keys[i], values[i]);
	}
	return d;
}

static CFMutableDictionaryRef
CFDictionaryCreateMutableCopy(CFAllocatorRef allocator, CFIndex capacity, CFDictionaryRef from)
{
	struct cf *d = CFDictionaryCreateMutable(allocator, capacity, NULL, NULL);

	for (CFIndex i = 0; i < from->count; i++) {
		put_pair(d, from->keys[i], from->values[i]);
	}
	return d;
}

static const void *
CFDictionaryGetValue(CFDictionaryRef d, const void *key)
{
	CFIndex i = find_key(d, key);

	return i >= 0 ? d->values[i] : NULL;
}

static Boolean CFDictionaryContainsKey(CFDictionaryRef d, const void *key) { return find_key(d, key) >= 0; }
static CFIndex CFDictionaryGetCount(CFDictionaryRef d) { return d->count; }

static void
CFDictionarySetValue(CFMutableDictionaryRef d, const void *key, const void *value)
{
	CFIndex i = find_key(d, key);

	if (i < 0) {
		put_pair(d, key, value);
		return;
	}
	CFRetain(value);
	CFRelease(d->values[i]);
	d->values[i] = value;
}

static void
CFDictionaryGetKeysAndValues(CFDictionaryRef d, const void **keys, const void **values)
{
	for (CFIndex i = 0; i < d->count; i++) {
		keys[i] = d->keys[i];
		values[i] = d->values[i];
	}
}

static void
CFDictionaryApplyFunction(CFDictionaryRef d, CFDictionaryApplierFunction applier, void *context)
{
	for (CFIndex i = 0; i < d->count; i++) {
		applier(d->keys[i], d->values[i], context);
	}
}

static CFArrayRef
CFArrayCreate(CFAllocatorRef allocator, const void **values, CFIndex n, const void *callbacks)
{
	struct cf *a = cf_new(T_ARRAY);

	(void)allocator;
	(void)callbacks;
	a->values = calloc((size_t)n + 1, sizeof(void *));
	for (CFIndex i = 0; i < n; i++) {
		a->values[i] = CFRetain(values[i]);
	}
	a->count = n;
	return a;
}

static CFIndex CFArrayGetCount(CFArrayRef a) { return a->count; }
static const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) { return a->values[i]; }

static CFMutableSetRef
CFSetCreateMutable(CFAllocatorRef allocator, CFIndex capacity, const void *callbacks)
{
	(void)allocator;
	(void)capacity;
	(void)callbacks;
	return cf_new(T_SET);
}

static Boolean CFSetContainsValue(CFSetRef s, const void *value) { return find_key(s, value) >= 0; }

static void
CFSetAddValue(CFMutableSetRef s, const void *value)
{
	if (find_key(s, value) < 0) {
		put_pair(s, value, NULL);
	}
}

static struct cf host_clock = CF_CONSTANT(T_CLOCK);

static CMClockRef CMClockGetHostTimeClock(void) { return &host_clock; }
static CMTime CMClockMakeHostTimeFromSystemUnits(uint64_t t) { return (CMTime){ (int64_t)t, 1000000000, 1, 0 }; }

static CFDictionaryRef
CMTimeCopyAsDictionary(CMTime t, CFAllocatorRef allocator)
{
	struct cf *d = CFDictionaryCreateMutable(allocator, 0, NULL, NULL);
	CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt64Type, &t.value);

	CFDictionarySetValue(d, CFSTR("value"), v);
	CFRelease(v);
	return d;
}

static OSStatus
CMVideoFormatDescriptionCreate(CFAllocatorRef allocator, uint32_t codec, int32_t width, int32_t height, CFDictionaryRef extensions,
    CMVideoFormatDescriptionRef *out)
{
	(void)allocator;
	(void)codec;
	(void)width;
	(void)height;
	(void)extensions;
	*out = cf_new(T_OTHER);
	return 0;
}

static CVImageBufferRef CMSampleBufferGetImageBuffer(CMSampleBufferRef sbuf) { return sbuf->pool; }

static CFTypeRef
CMGetAttachment(CFTypeRef target, CFStringRef key, CMAttachmentMode *mode)
{
	(void)mode;
	return ((const struct cf *)target)->attachments != NULL ? CFDictionaryGetValue(((const struct cf *)target)->attachments, key) : NULL;
}

static void
CMSetAttachment(CFTypeRef target, CFStringRef key, CFTypeRef value, CMAttachmentMode mode)
{
	struct cf *o = (struct cf *)target;

	(void)mode;
	if (o->attachments == NULL) {
		o->attachments = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
	}
	CFDictionarySetValue(o->attachments, key, value);
}

#define CVBufferGetAttachment   CMGetAttachment
#define CVBufferSetAttachment   CMSetAttachment

#define kCVPixelBufferPixelFormatTypeKey CFSTR("PixelFormatType")
static __attribute__((unused)) CFDictionaryRef
CVPixelBufferPoolGetPixelBufferAttributes(CVPixelBufferPoolRef pool)
{
	return pool->attachments;
}

static CVPixelBufferPoolRef
pool_make(uint32_t width, uint32_t height, uint32_t format)
{
	struct cf *p = cf_new(T_POOL);

	p->width = width;
	p->height = height;
	p->format = format;
	int64_t fmt = format;
	CFNumberRef code = CFNumberCreate(NULL, kCFNumberSInt64Type, &fmt);
	p->attachments = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
	CFDictionarySetValue(p->attachments, kCVPixelBufferPixelFormatTypeKey, code);
	CFRelease(code);
	return p;
}

static CVReturn
CVPixelBufferPoolCreatePixelBuffer(CFAllocatorRef allocator, CVPixelBufferPoolRef pool, CVPixelBufferRef *out)
{
	struct cf *b = cf_new(T_PIXEL_BUFFER);
	bool bgra = pool->format == 0x42475241;

	(void)allocator;
	b->width = pool->width;
	b->height = pool->height;
	b->format = pool->format;
	b->row_bytes[0] = bgra ? 4 * (size_t)pool->width : pool->width;
	b->plane_height[0] = pool->height;
	b->row_bytes[1] = bgra ? 0 : ((size_t)pool->width + 1) / 2 * 2;
	b->plane_height[1] = bgra ? 0 : ((size_t)pool->height + 1) / 2;
	b->plane[0] = malloc(b->row_bytes[0] * b->plane_height[0]);
	b->plane[1] = bgra ? NULL : malloc(b->row_bytes[1] * b->plane_height[1]);
	b->pool = (struct cf *)CFRetain(pool);
	__atomic_add_fetch(&pool->outstanding, 1, __ATOMIC_RELAXED);
	*out = b;
	return kCVReturnSuccess;
}

static void CVPixelBufferRelease(CVPixelBufferRef b) { if (b != NULL) CFRelease(b); }
static uint32_t CVPixelBufferGetPixelFormatType(CVPixelBufferRef b) { return b->format; }
static size_t CVPixelBufferGetWidth(CVPixelBufferRef b) { return b->width; }
static size_t CVPixelBufferGetHeight(CVPixelBufferRef b) { return b->height; }
static size_t CVPixelBufferGetPlaneCount(CVPixelBufferRef b) { return b->plane[1] != NULL ? 2 : 0; }
static void *CVPixelBufferGetBaseAddress(CVPixelBufferRef b) { return b->plane[0]; }
static size_t CVPixelBufferGetBytesPerRow(CVPixelBufferRef b) { return b->row_bytes[0]; }
static void *CVPixelBufferGetBaseAddressOfPlane(CVPixelBufferRef b, size_t i) { return i < 2 ? b->plane[i] : NULL; }
static size_t CVPixelBufferGetBytesPerRowOfPlane(CVPixelBufferRef b, size_t i) { return i < 2 ? b->row_bytes[i] : 0; }
static size_t CVPixelBufferGetHeightOfPlane(CVPixelBufferRef b, size_t i) { return i < 2 ? b->plane_height[i] : 0; }
static CVReturn CVPixelBufferLockBaseAddress(CVPixelBufferRef b, CVPixelBufferLockFlags f) { (void)b; (void)f; return 0; }
static CVReturn CVPixelBufferUnlockBaseAddress(CVPixelBufferRef b, CVPixelBufferLockFlags f) { (void)b; (void)f; return 0; }

/* ---- libdispatch and mach ------------------------------------------------------------------------------------- */

static dispatch_queue_t dispatch_get_global_queue(long qos, unsigned long flags) { (void)qos; (void)flags; return NULL; }

static void
dispatch_apply_f(size_t n, dispatch_queue_t queue, void *context, void (*work)(void *, size_t))
{
	(void)queue;
	for (size_t i = 0; i < n; i++) {
		work(context, i);
	}
}

static _Thread_local uint64_t mock_delay;
static uint64_t
mach_absolute_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return mock_delay + (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static int mach_timebase_info(mach_timebase_info_data_t *tb) { tb->numer = tb->denom = 1; return 0; }

/* the still's queue (one serial queue of utility class, made once): here the work is done at once, on the caller's
 * thread; dispatch_once's block calls nothing of a blocks runtime (a global block: its isa is all it needs) */
typedef unsigned int dispatch_qos_class_t;
typedef long dispatch_once_t;
typedef void *dispatch_queue_attr_t;
#define QOS_CLASS_UTILITY       0x11
#define DISPATCH_QUEUE_SERIAL   NULL
void *_NSConcreteGlobalBlock[32];
static void
dispatch_once(dispatch_once_t *once, void (^block)(void))
{
	if (*once == 0) {
		*once = 1;
		block();
	}
}
static dispatch_queue_attr_t
dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t attr, dispatch_qos_class_t qos, int relative)
{
	(void)qos;
	(void)relative;
	return attr;
}
static dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t attr) { (void)label; (void)attr; return (dispatch_queue_t)1; }
static void dispatch_async_f(dispatch_queue_t queue, void *context, void (*work)(void *)) { (void)queue; work(context); }
/* the capture thread's class (user interactive, as the preview's frames need): the host's scheduler is left as it is */
static int pthread_set_qos_class_self_np(unsigned int qos, int relative) { (void)qos; (void)relative; return 0; }

/* the thread's processor time, as Darwin's clock_gettime_nsec_np gives it */
static uint64_t
clock_gettime_nsec_np(clockid_t clock)
{
	struct timespec ts;

	clock_gettime(clock, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* ---- the kernel's /dev/hakios-camera, the test's ----------------------------------------------------------------- */

#define CAMERA_FD       900             /* (no file of the process's has this number) */
#define WIDTH           64
#define HEIGHT          48
#define STRIDE          ((WIDTH * 10 / 8 + 15) & ~15u)

static struct {
	pthread_mutex_t lock;
	unsigned        tries, opens, closes, reads, sensor_commands;  /* (tries: opens, failed ones too) */
	uint32_t        sensor;         /* whose frames it gives */
	uint64_t        sequence;
	uint64_t        fault_after;    /* frames given before the camera has a fault (0: never) */
	unsigned        pipe_at, pipe_errors; /* simulate a session that restored and needs a new fd */
	bool            broken;         /* EIO, for the rest of the run, as the kernel's give_up() */
} kernel = { .lock = PTHREAD_MUTEX_INITIALIZER };
static const char *tuning_path;         /* what /hakios/fw/camera-<chip>.isp is here (NULL: none) */

static uintptr_t raw_address;
static uint64_t loan_token;
static unsigned returned, bad_loan;
static bool front_capable, reject_select, selected, wrong_header, wrong_lease, force_pipe;
static unsigned absent;                 /* the modules the kernel has not, or refuses for the rest of its run: a bit each */
static unsigned torch_tries, torch_zero, front_given;
static bool wide_capable;               /* the kernel was started with the ultra-wide module asked for */
static int ports_due;                           /* the streams a device is to have (0: one on the K40, two elsewhere) */
#define TORCH_FD 901

static int
test_stat(const char *path, struct stat *st)
{
	if (!raw_address || strcmp(path, HAKIOS_CAMERA_DEVICE)) return -1;
	*st = (struct stat){ .st_mode = S_IFCHR | 0600, .st_uid = HAKIOS_CAMERA_LOAN_UID };
	return 0;
}

static int
test_open(const char *path, int flags, ...)
{
	if (front_capable && !strcmp(path, "/dev/hakios-torch")) {
		++torch_tries;
		return TORCH_FD;
	}
	if (strcmp(path, HAKIOS_CAMERA_DEVICE) == 0) {
		int fd = CAMERA_FD;

		pthread_mutex_lock(&kernel.lock);
		kernel.tries++;
		if (kernel.broken) {
			errno = EIO;
			fd = -1;
		} else {
			if (front_capable && (kernel.opens != kernel.closes || loan_token)) ++bad_loan;
			selected = false;
			kernel.opens++;
		}
		pthread_mutex_unlock(&kernel.lock);
		return fd;
	}
	if (strncmp(path, "/hakios/fw/camera-", 18) == 0 && tuning_path != NULL) {
		return open(tuning_path, flags);
	}
	errno = ENOENT;
	return -1;
}

static ssize_t
test_read(int fd, void *buffer, size_t bytes)
{
	struct hakios_camera_frame f = { .header_bytes = sizeof(f), .width = WIDTH, .height = HEIGHT, .stride = STRIDE, .format = 1,
		.black = 64, .exposure_lines = 1000, .line_ns = 10000, .gain = 32, .gain_unity = 32, .gain_max = 512, .frame_lines = 3300,
		.frame_lines_min = 3300, .frame_lines_max = 60000, .margin = 8, .focus = HAKIOS_CAMERA_NO_FOCUS, .chip = "S5KHM2SD",
		.darwin_back = 0, .darwin_front = 1 };
	size_t n;

	if (fd != CAMERA_FD) {
		return read(fd, buffer, bytes);
	}
	usleep(500);                    /* (a frame's time, short) */
	pthread_mutex_lock(&kernel.lock);
	kernel.reads++;
	if (force_pipe || (kernel.pipe_at == kernel.opens && (kernel.opens == 2 || kernel.sequence == 5))) {
		kernel.pipe_errors++;
		pthread_mutex_unlock(&kernel.lock);
		errno = EPIPE;
		return -1;
	}
	if (!kernel.broken && kernel.fault_after != 0 && kernel.sequence >= kernel.fault_after) {
		kernel.broken = true;
	}
	if (kernel.broken) {
		pthread_mutex_unlock(&kernel.lock);
		errno = EIO;
		return -1;
	}
	memcpy(f.magic, HAKIOS_CAMERA_MAGIC, 8);
	f.sequence = ++kernel.sequence;
	f.time = f.sequence * 33000000;
	f.sensor = kernel.sensor;
	pthread_mutex_unlock(&kernel.lock);
	if (raw_address) {
		f.width = 4000;
		f.height = 3000;
		f.stride = 5008;
		f.unused = HAKIOS_CAMERA_LOAN;
		f.darwin_front = front_capable ? 1 : HAKIOS_CAMERA_NONE;
		if (front_capable && !selected) ++bad_loan;
		if (bytes == sizeof(f) ? wrong_header : wrong_lease) f.sensor = f.sensor == 2 ? 0 : f.sensor ^ 1;
		f.focus = 300;  /* even a reported position must not enable a motor */
		memcpy(f.chip, "IMX582", 7);
		if (f.sensor == 1) {
			memcpy(f.chip, "S5K3T2", 7);
			f.width = 2592;
			f.height = 1940;
			f.stride = 3248;
			f.bayer = 2;
			f.upside_down = 1;
			f.line_ns = 16080;
			f.margin = 40;
			f.frame_lines = f.frame_lines_min = 2064;
			f.frame_lines_max = 0xfff0;
			f.focus = HAKIOS_CAMERA_NO_FOCUS;
		} else if (f.sensor == 2) {
			memcpy(f.chip, "IMX355", 7);
			f.width = 3280;
			f.height = 2464;
			f.stride = 4112;
			f.line_ns = 13292;
			f.margin = 40;
			f.gain = f.gain_unity = 256;
			f.gain_max = 4096;
			f.frame_lines = f.frame_lines_min = 2506;
			f.frame_lines_max = 0xfff0;
			f.focus = HAKIOS_CAMERA_NO_FOCUS;
		}
		if (bytes == sizeof(f) && (front_capable || f.sequence == 1 || kernel.opens > 1)) {
			memcpy(buffer, &f, sizeof(f));
			return sizeof(f);
		}
		if (loan_token || bytes != sizeof(struct hakios_camera_lease)) {
			bad_loan++;
			errno = EINVAL;
			return -1;
		}
		loan_token = (1ull << 38) + f.sequence;
		struct hakios_camera_lease lease = { .frame = f, .address = raw_address, .bytes = f.stride * f.height,
			.slot = 2, .token = loan_token };
		memcpy(buffer, &lease, sizeof(lease));
		return sizeof(lease);
	}
	n = bytes < sizeof(f) ? bytes : sizeof(f);
	memcpy(buffer, &f, n);
	if (bytes > sizeof(f)) {
		size_t data = bytes - sizeof(f) < (size_t)STRIDE * HEIGHT ? bytes - sizeof(f) : (size_t)STRIDE * HEIGHT;

		memset((uint8_t *)buffer + sizeof(f), 0x50, data);
		n += data;
	}
	return (ssize_t)n;
}

static unsigned mhz_reads;
static char timing[2048];

static ssize_t
test_write(int fd, const void *buffer, size_t bytes)
{
	const struct hakios_camera_command *c = buffer;

	if (fd == 2 && memmem(buffer, bytes, "IMX582 timing", 13) && bytes < sizeof(timing) - strlen(timing)) {
		memcpy(timing + strlen(timing), buffer, bytes);
		return (ssize_t)bytes;
	}
	if (fd == TORCH_FD && bytes == sizeof(uint32_t)) {
		if (!*(const uint32_t *)buffer) ++torch_zero;
		return (ssize_t)bytes;
	}
	if (fd != CAMERA_FD) {
		return write(fd, buffer, bytes);
	}
	if (raw_address) {
		if (bytes != sizeof(*c)) bad_loan++;
		else if (c->command == HAKIOS_CAMERA_RELEASE && loan_token && c->c == 2 && !c->d &&
		    c->a == (uint32_t)loan_token && c->b == (uint32_t)(loan_token >> 32)) {
			loan_token = 0;
			returned++;
		} else if (front_capable && c->command == HAKIOS_CAMERA_SENSOR) {
			if (selected || c->a > (wide_capable ? 2u : 1u) || c->b != ~0u || c->c || c->d || c->bytes) ++bad_loan;
			if (reject_select || (absent >> c->a & 1)) {
				errno = reject_select ? EBUSY : ENXIO;
				return -1;
			}
			selected = true;
		} else if (c->command != HAKIOS_CAMERA_EXPOSURE) bad_loan++;
	}
	if (bytes >= sizeof(*c) && c->command == HAKIOS_CAMERA_SENSOR) {
		pthread_mutex_lock(&kernel.lock);
		kernel.sensor_commands++;
		kernel.sensor = c->a;
		pthread_mutex_unlock(&kernel.lock);
	}
	return (ssize_t)bytes;
}

static int
test_close(int fd)
{
	if (fd != CAMERA_FD) {
		if (fd == TORCH_FD) return 0;
		return close(fd);
	}
	pthread_mutex_lock(&kernel.lock);
	if (front_capable && wrong_lease) loan_token = 0; /* kernel revoke on close */
	kernel.closes++;
	pthread_mutex_unlock(&kernel.lock);
	return 0;
}

static void *test_dlsym(void *handle, const char *name);

/* ---- the files ------------------------------------------------------------------------------------------------- */

#define malloc(n)                       counted_malloc(n)
#define calloc(n, s)                    counted_calloc(n, s)
#define free(p)                         counted_free(p)
#define open                            test_open
#define read                            test_read
#define write                           test_write
#define close                           test_close
#define dlsym                           test_dlsym
#define stat(path, st)                  test_stat(path, st)
#define pthread_setname_np(name)        pthread_setname_np(pthread_self(), name)
/* (as cameracaptured's library builds it, with iOS 27's formats; Darwin's uint64_t is an unsigned long long, and the
 * file's initializers leave the fields at the end to be zero) */
#define HAKIOS_IOS27
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#include "../components/camera/src/camera_isp.c"
/* The live device reads the boot line at creation and CPU limits only
 * on the primary render. Count only successful frequency samples. */
static const char *camera_args = "";
static int
sysctlbyname(const char *key, void *dst, size_t *len, void *src, size_t size)
{
	if (!key || !dst || !len || src || size) return -1;
	if (!strcmp(key, "kern.bootargs")) {
		if (*len <= strlen(camera_args)) return -1;
		*len = strlen(camera_args) + 1;
		memcpy(dst, camera_args, *len);
		return 0;
	}
	if (!strcmp(key, "hw.thermal.cpu_mhz_v1")) {
		const struct hakios_cpu_mhz_v1 sample = { 3, { 1000, 2000, 2500 }, { 1200, 2100, 3000 } };
		if (*len != sizeof(sample)) return -1;
		memcpy(dst, &sample, sizeof(sample));
		++mhz_reads;
		return 0;
	}
	return -1;
}
#pragma push_macro("__APPLE__")
#define __APPLE__ 1
#include "../components/camera/src/camera_device.c"
#pragma pop_macro("__APPLE__")
static enum cam_result gpu_result;
static bool gpu_late, video_pool, video_enabled;
static unsigned gpu_calls, gpu_warms;
static bool warmed_video;
void cam_gpu_warm(bool video) { ++gpu_warms; warmed_video = video; }
enum cam_result cam_gpu_run(int fd, const struct hakios_camera_lease *l, const struct isp *isp, CVPixelBufferRef pb, int card,
    const char **why, struct cam_gpu_time *t)
{
	*t = (struct cam_gpu_time){0};
	(void)isp;
	if (fd != CAMERA_FD || !l || !loan_token || l->token != loan_token || l->address != raw_address ||
	    !pb || (video_pool ? pb->width != 1920 || pb->height != 1080 || pb->format != PF_420V :
	    pb->width != CAM_W || pb->height != CAM_H || pb->format != PF_420F)) ++bad_loan;
	*why = "mock";
	/* First preview was on CPU with the photograph, followed by two GPU frames. */
	if (card != (strstr(camera_args, "camera_card=1") ? 1 + (int)((gpu_calls+1)*48 % CAM_W) : 0))
		++bad_loan;
	++gpu_calls;
	if (gpu_late && gpu_calls == 1) mock_delay += 1000000000u;
	return gpu_result;
}
#pragma clang diagnostic pop
#undef malloc
#undef calloc
#undef free
#undef open
#undef read
#undef write
#undef close
#undef dlsym
#undef stat
#undef access

/* CoreMedia's derived objects, as the file lays out their tables */
static OSStatus
test_derived_create(CFAllocatorRef allocator, const struct vtable *vtable, CMBaseClassID class_id, CMBaseObjectRef *out)
{
	struct cf *o = cf_new(T_DERIVED);

	(void)allocator;
	(void)class_id;
	o->vtable = vtable;
	o->storage = calloc(1, vtable->base->storage_size);
	*out = (CMBaseObjectRef)o;
	return 0;
}

static void *test_derived_storage(CMBaseObjectRef o) { return ((struct cf *)o)->storage; }

static void
derived_finalize(struct cf *o)
{
	const struct vtable *v = o->vtable;

	v->base->finalize((CMBaseObjectRef)o);
}

static int device_class_tag, stream_class_tag;
static CMBaseClassID test_device_class(void) { return &device_class_tag; }
static CMBaseClassID test_stream_class(void) { return &stream_class_tag; }

/* the names the file looks up: CoreMedia's and CMCapture's functions and keys */
static CFStringRef dlsym_strings[MD_KEYS + 4];

static void *
test_dlsym(void *handle, const char *name)
{
	static const char *const ports[4] = { "kFigCapturePortType_BackFacingCamera", "kFigCapturePortType_FrontFacingCamera",
		"kFigCaptureSampleBufferAttachmentKey_MetadataDictionary", "kFigCapturePortType_BackFacingSuperWideCamera" };

	(void)handle;
	if (strcmp(name, "CMDerivedObjectCreate") == 0) {
		return (void *)test_derived_create;
	}
	if (strcmp(name, "CMBaseObjectGetDerivedStorage") == 0) {
		return (void *)test_derived_storage;
	}
	if (strcmp(name, "FigCaptureDeviceGetClassID") == 0) {
		return (void *)test_device_class;
	}
	if (strcmp(name, "FigCaptureStreamGetClassID") == 0) {
		return (void *)test_stream_class;
	}
	for (int i = 0; i < MD_KEYS + 4; i++) {
		const char *known = i < 4 ? ports[i] : md_names[i - 4];

		if (strcmp(name, known) == 0) {
			if (dlsym_strings[i] == NULL) {
				dlsym_strings[i] = CFStringCreateWithCString(NULL, known, 0);
			}
			return &dlsym_strings[i];
		}
	}
	return NULL;
}

/* ---- the capture graph's side ---------------------------------------------------------------------------------- */

/* a block as clang lays one out, made by hand: ^(CVPixelBufferRef, CMTime), counting the pictures it is given */
static unsigned pictures, large_previews;
static long live_at[2];                 /* CF objects there are at the 10th picture and at the 40th */
static double zoom_given;               /* what the last picture says the camera zoomed it by */

static void
picture_given(void *block, CVPixelBufferRef pb, CMTime t)
{
	(void)block;
	(void)t;
	if (raw_address && pb && (video_pool ? pb->width == 1920 && pb->height == 1080 && pb->format == PF_420V :
	    pb->width == 1504 && pb->height == 1128)) {
		++large_previews;
	} else {
		CHECK(pb != NULL && pb->width == WIDTH / 2 && pb->height == HEIGHT / 2, "a picture of the pool's size");
	}
	if (wide_capable) {
		CFDictionaryRef md = CVBufferGetAttachment(pb, md_attachment, NULL);
		const struct cf *zoom = md ? CFDictionaryGetValue(md, md_key[MD_ZOOM]) : NULL;

		zoom_given = zoom ? zoom->number : -1;
	}
	if (front_capable) __atomic_add_fetch(&front_given, 1, __ATOMIC_RELEASE);
	pictures++;
	if (pictures == 10 || pictures == 40) {
		live_at[pictures == 40] = __atomic_load_n(&live, __ATOMIC_RELAXED);
	}
}

static struct {
	unsigned long reserved, size;
} handler_descriptor = { 0, 40 };
static struct {
	void *isa;
	int flags, reserved;
	void (*invoke)(void *, CVPixelBufferRef, CMTime);
	const void *descriptor;
} handler_block = { NULL, 1 << 28, 0, picture_given, &handler_descriptor };

static CMBaseObjectRef device_made, stream_back;

static void
device_make(void)
{
	CMBaseObjectRef d = NULL;
	CFArrayRef streams = NULL;

	CHECK(hakios_camera_device_create(NULL, NULL, &d) == 0 && d != NULL, "the device is made");
	CHECK(device_copy_property(d, CFSTR("StreamArray"), NULL, &streams) == 0 &&
	    CFArrayGetCount(streams) == (ports_due ? ports_due : raw_address && (!front_capable || (absent & 2)) ? 1 : 2),
	    "only the installed cameras");
	device_made = d;
	stream_back = (CMBaseObjectRef)CFArrayGetValueAtIndex(streams, 0);
	CFRelease(streams);
}

static void
set_one(CMBaseObjectRef st, const char *key, const char *output, CFTypeRef value)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, 0), o = CFStringCreateWithCString(NULL, output, 0);
	CFDictionaryRef d = CFDictionaryCreate(NULL, (const void **)&o, &value, 1, NULL, NULL);

	CHECK(stream_set_property(st, k, d) == 0, "%s is taken", key);
	CFRelease(d);
	CFRelease(o);
	CFRelease(k);
}

/* the graph's preview output: its pool (half the sensor's size each way, 420f), its handler, on */
static void
preview_configure(CMBaseObjectRef st)
{
	CVPixelBufferPoolRef pool = pool_make(WIDTH / 2, HEIGHT / 2, PF_420F);
	CFDictionaryRef config = CFDictionaryCreate(NULL, (const void *[]){ CFSTR("BufferPool") }, (const void *[]){ pool }, 1, NULL, NULL);
	CFDictionaryRef handler = CFDictionaryCreate(NULL, (const void *[]){ CFSTR("PixelBufferHandler") },
	    (const void *[]){ &handler_block }, 1, NULL, NULL);

	set_one(st, "VideoOutputConfigurations", "PrimaryScaler", config);
	set_one(st, "VideoOutputHandlers", "PrimaryScaler", handler);
	set_one(st, "VideoOutputsEnabled", "PrimaryScaler", kCFBooleanTrue);
	if (raw_address) {
		set_one(st, "VideoOutputConfigurations", "StillImage", config);
		set_one(st, "VideoOutputHandlers", "Depth", handler); /* an optional key in 24B119 */
		CHECK(output_index(CFSTR("Depth")) < 0, "no manufactured depth output");
		set_one(st, "VideoOutputHandlers", "StillImage", handler);
		set_one(st, "VideoOutputsEnabled", "StillImage", kCFBooleanTrue);
	}
	CFRelease(handler);
	CFRelease(config);
	CFRelease(pool);
}

static bool
wait_for(bool (*done)(void), int ms)
{
	for (int i = 0; i < ms && !done(); i++) {
		usleep(1000);
	}
	return done();
}

static unsigned want_pictures;
static bool enough_pictures(void) { return pictures >= want_pictures; }
static bool worker_ended(void) { return __atomic_load_n(&stream_of(stream_back)->worker_done, __ATOMIC_ACQUIRE); }

static void
device_end(void)
{
	CFRelease(device_made);
	CHECK(kernel.opens == kernel.closes, "each open of the camera closed: %u opens, %u closes", kernel.opens, kernel.closes);
}

/* Exercise the same typed selectors as the capture library. A nil movie
 * edge used to get all the way to BWGraph's exception before start:. */
typedef void *id;
typedef const char *SEL;
typedef void (*IMP)(void);
static unsigned movie_count, movie_types[2];
static bool test_spatial(id source, SEL cmd) { (void)cmd; return source != NULL; }
static int edges, skipped, finished, failures_logged;
static id test_tap(id request, SEL cmd) { (void)cmd; return request; }
static unsigned long movie_list_count(id list) { return list ? movie_count : 0; }
static int movie_sink_type(id list, unsigned long i) { return list && i < 2 ? (int)movie_types[i] : 0; }
static void graph_missing(id input, id stage) { (void)input; (void)stage; skipped++; }
static bool test_edge(id g, SEL cmd, id output, id input, id stage, bool defer)
{
	(void)g; (void)cmd; (void)stage;
	edges++;
	return output && input && !defer;
}
static bool test_start(id g, SEL cmd, id *e) { (void)cmd; (void)e; return g != NULL; }
static bool test_commit(id g, SEL cmd, int64_t n, id *e) { return n && test_start(g, cmd, e); }
static void test_finish(id s, SEL cmd, id g, int32_t status)
{
	(void)s; (void)cmd; (void)g;
	finished = status;
}
static void
graph_test_log(const char *fmt, ...)
{
	va_list ap;
	char text[160];
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	if (strstr(text, "failed")) failures_logged++;
}
static bool
replace(const char *cls, const char *method, const char *types, IMP hook, IMP *saved)
{
	(void)cls; (void)hook;
	if (!strcmp(types, "@@:")) *saved = (IMP)test_tap;
	else if (!strcmp(method, "connectOutput:toInput:pipelineStage:deferredAttach:")) *saved = (IMP)test_edge;
	else if (!strcmp(cls, "FigCaptureSourceConfiguration") && !strcmp(method, "spatialOverCaptureEnabled") &&
	    !strcmp(types, "B@:")) *saved = (IMP)test_spatial;
	else if (!strcmp(method, "start:")) *saved = (IMP)test_start;
	else if (!strcmp(method, "commitConfigurationWithID:error:")) *saved = (IMP)test_commit;
	else if (!strcmp(method, "graph:didFinishStartingWithError:")) *saved = (IMP)test_finish;
	else return false;
	return true;
}
#undef say
#define say graph_test_log
#include "../components/camera/src/camera_graph.h"
#include "../components/camera/src/camera_live.h"

/* The capture service and CameraUI have independent capability caches.
 * Stand in only for the Objective-C runtime, including a build mismatch. */
typedef const char *Class;
typedef struct iris_getter { Class cls; SEL sel; const char *abi; IMP implementation; } *Method;
static struct iris_getter iris_model[] = {
	{ "FigCaptureSourceVideoFormat", "isIrisSupported", "B16@0:8", (IMP)test_spatial },
	{ "CAMCaptureCapabilities", "isBackLivePhotoSupported", "B16@0:8", (IMP)test_spatial },
	{ "CAMCaptureCapabilities", "isFrontLivePhotoSupported", "B16@0:8", (IMP)test_spatial },
	{ "CAMCaptureCapabilities", "isLivePhotoAutoModeSupported", "B16@0:8", (IMP)test_spatial },
	{ "CAMCaptureCapabilities", "isVideoSupported", "B16@0:8", (IMP)test_spatial },
};
static Class objc_getClass(const char *name) { return name; }
static Class class_getSuperclass(Class cls) { (void)cls; return NULL; }
static SEL sel_registerName(const char *name) { return name; }
static Method class_getInstanceMethod(Class cls, SEL sel)
{
	for (unsigned i = 0; i < sizeof(iris_model) / sizeof(*iris_model); ++i)
		if (cls && !strcmp(iris_model[i].cls, cls) && !strcmp(iris_model[i].sel, sel)) return &iris_model[i];
	return NULL;
}
static const char *method_getTypeEncoding(Method m) { return m->abi; }
static IMP method_getImplementation(Method m) { return m->implementation; }
static void method_setImplementation(Method m, IMP hook) { m->implementation = hook; }
#include "../components/camera/src/camera_iris.h"

static bool
answer(unsigned n)
{
	Method m = &iris_model[n];
	return ((bool (*)(id, SEL))m->implementation)(m, m->sel);
}

static void
check_iris(void)
{
	/* the K40's own camera word turns it on by itself; cam_noiris=0 leaves Apple's answers alone */
	CHECK(preview_live_word("cam=5 alioth_cam=1", "cam_photo_jpeg") && preview_live_word("cam_photo_jpeg=1", "cam_photo_jpeg"), "JPEG by itself with the K40's rear camera, or when asked");
	CHECK(!preview_live_word("cam=5 alioth_cam=1 cam_photo_jpeg=0", "cam_photo_jpeg") && !preview_live_word("cam_photo_jpeg=0 cam=5 alioth_cam=1", "cam_photo_jpeg") &&
	    !preview_live_word("", "cam_photo_jpeg") && !preview_live_word("cam=5", "cam_photo_jpeg") && !preview_live_word("cam=1 alioth_cam=1", "cam_photo_jpeg") &&
	    !preview_live_word("cam=5 alioth_cam=10", "cam_photo_jpeg") && !preview_live_word("cam=5 alioth_cam=1 cam_photo_jpeg=2", "cam_photo_jpeg") &&
	    !preview_live_word("cam=5 alioth_cam=1 cam_photo_jpeg=1 cam_photo_jpeg=1", "cam_photo_jpeg"), "not without it, not when turned off, not on an unclear word");
	CHECK(iris_requested("cam=5 alioth_cam=1 cam_graph_trace=1") && iris_requested("alioth_cam=1\tcam=5"), "on by itself with the K40's rear camera");
	CHECK(!iris_requested("cam=5 alioth_cam=1 cam_noiris=0") && !iris_requested("cam_noiris=0 cam=5 alioth_cam=1"), "the word turns it off, wherever it stands");
	CHECK(!iris_requested("cam=5") && !iris_requested("cam=1 alioth_cam=1") && !iris_requested("cam=5 alioth_cam=10") &&
	    !iris_requested("cam=5 xalioth_cam=1") && !iris_requested("cam=50 alioth_cam=1"), "another board, or another step of the camera, is left alone");
	CHECK(!iris_requested("cam=5 alioth_cam=1 cam_noiris=2") && !iris_requested("cam=5 alioth_cam=1 cam_noiris=1 cam_noiris=0"), "an unclear word changes nothing");
	CHECK(!iris_requested("") && !iris_requested("cam_noiris=0") && !iris_requested("xcam_noiris=1") &&
	    !iris_requested("cam_noiris=10") && !iris_requested("cam_noiris=1 cam_noiris=0") &&
	    iris_requested("cam=5\tcam_noiris=1 cam_zoom=2"), "exact opt-in only");
	CHECK(!iris_install(true, false) && answer(0) && answer(1), "other devices untouched");
	iris_model[3].abi = "i16@0:8";
	CHECK(!iris_install(true, true) && answer(0) && answer(1) && answer(2) && answer(3), "no partial edits on ABI mismatch");
	iris_model[3].abi = "B16@0:8";
	CHECK(iris_install(false, true) && !answer(0) && answer(1) && answer(2), "service disables only the format capability");
	iris_model[0].implementation = (IMP)test_spatial;
	CHECK(iris_install(true, true) && !answer(0) && !(answer(1) || answer(2)) && !answer(3) && answer(4),
	    "no paired movie requested and no Live modes on either camera, regular video stays available");
}

#undef say

static void
check_connections(bool one)
{
	char token;
	id g = &token;
	graph_hooks();
	CHECK(!install_plain_source(false, true) && !install_plain_source(true, false), "explicit opt-in and live sink hook required");
	CHECK(install_plain_source(true, true), "source flag selector and type");
	bool spatial = source_spatial(g, NULL);
	CHECK(!source_spatial(NULL, NULL) && spatial == !one, "only the live rear device drops the spatial request");
	CHECK(!(spatial && one), "parsed camera source cannot pair spatial=YES with primary=NO");
	movie_count = 1; movie_types[0] = 10;
	CHECK(tap_thumbnails(g, NULL) == (one ? NULL : g) && !tap_thumbnails(NULL, NULL), "thumbnail tap");
	CHECK(tap_companion(g, NULL) == (one ? NULL : g) && tap_iris(g, NULL) == (one ? NULL : g),
	    "movie scaler is absent in the one-camera photo graph");
	movie_types[0] = 4;
	CHECK(tap_companion(g, NULL) == g, "Video keeps its real movie even beside a still");
	movie_types[0] = 0;
	CHECK(tap_companion(g, NULL) == g, "an unknown sink is never proof of Iris");
	movie_types[0] = 10; movie_types[1] = 4; movie_count = 2;
	CHECK(tap_companion(g, NULL) == g, "a mixed list keeps the real movie");
	movie_count = 0;
	CHECK(tap_companion(g, NULL) == g, "an empty movie list stays empty");
	CHECK(tap_depth(g, NULL) == (one ? NULL : g) && tap_lidar(g, NULL) == (one ? NULL : g) &&
	    tap_cloud(g, NULL) == (one ? NULL : g) && tap_cinema(g, NULL) == (one ? NULL : g), "no depth sources");
	CHECK(tap_vision(g, NULL) == (one ? NULL : g) && tap_secure(g, NULL) == (one ? NULL : g) &&
	    tap_calibration(g, NULL) == (one ? NULL : g), "no special-purpose ISP taps");
	movie_count = 1; movie_types[0] = 4;
	CHECK(tap_companion(g, NULL) == g, "standalone movie still requested");
	CHECK(graph_connect(g, NULL, NULL, g, g, false) == one && skipped == one && edges == !one,
	    "nil source guarded only on the IMX582");
	CHECK(graph_connect(g, NULL, g, g, g, false) && !graph_connect(g, NULL, g, g, g, true) && edges == 2 + !one,
	    "real edges and deferred failures are passed through");
	CHECK(graph_commit(g, NULL, 1, NULL) && graph_start(g, NULL, NULL), "real configuration and start");
	CHECK(!graph_commit(g, NULL, 0, NULL) && !graph_start(NULL, NULL, NULL), "synchronous errors retained");
	graph_finished(g, NULL, g, -16401);
	CHECK(finished == -16401 && failures_logged == 3 * one, "async error forwarded, live graph failures logged");
}

/* ---- the scenarios ------------------------------------------------------------------------------------------------ */

/* Frames to the preview, as the graph starts and stops the stream: no CF object left behind by a frame, nothing kept. */
static void
scenario_frames(void)
{
	device_make();
	preview_configure(stream_back);
	check_connections(false);
	CHECK(stream_start(stream_back) == 0, "the stream starts");
	want_pictures = 45;
	CHECK(wait_for(enough_pictures, 20000), "pictures given: %u", pictures);
	CHECK(stream_stop(stream_back) == 0, "the stream stops");
	CHECK(live_at[0] != 0 && live_at[0] == live_at[1], "as many CF objects at the 40th picture as at the 10th: %ld, %ld",
	    live_at[0], live_at[1]);
	CHECK(kernel.opens == 1 && kernel.closes == 1, "the camera opened once and closed: %u, %u", kernel.opens, kernel.closes);
	device_end();
	CHECK(outstanding == 0, "nothing the files allocated is left: %ld", outstanding);
}

/* Synthetic read-only pages, one descriptor per picture, one port even
 * before the first read. A fourth read of a lease would get EIO. */
/* CAM7: first the graph asks for a stream configuration before a
 * videoFormat exists, then reads it back, then sends just the pool. */
static void
check_picture_configs(CMBaseObjectRef st)
{
	CFStringRef property = CFSTR("VideoOutputConfigurations"), pf = CFSTR("PixelFormat");
	CFStringRef count = CFSTR("BufferPoolCountForCaptureStream");
	CFMutableDictionaryRef request = (CFMutableDictionaryRef)new_dict();
	CFMutableDictionaryRef unset = (CFMutableDictionaryRef)new_dict();
	put(unset, "PixelFormat", number_i(0));
	put(unset, "BufferPoolCountForCaptureStream", number_i(4));
	CFDictionarySetValue(request, CFSTR("PrimaryScaler"), unset);
	CFDictionarySetValue(request, CFSTR("SecondaryScaler"), unset);
	put(request, "StillImage", new_dict());
	put(request, "Metadata", new_dict());
	CHECK(stream_set_property(st, property, request) == 0, "first format request");
	CFDictionaryRef answered = NULL;
	CHECK(stream_copy_property(st, property, NULL, &answered) == 0 && answered, "format readback");
	for (int i = 0; i < OUTPUTS; i++) {
		CFStringRef key = CFStringCreateWithCString(NULL, output_names[i], 0);
		CFDictionaryRef c = CFDictionaryGetValue(answered, key);
		const struct cf *v = c ? CFDictionaryGetValue(c, pf) : NULL;
		CHECK(v && v->integer == PF_420F, "zero or absent -> 420f for %s", output_names[i]);
		CFRelease(key);
	}
	CHECK(CFDictionaryGetValue(answered, CFSTR("Metadata")) && output_index(CFSTR("Metadata")) < 0,
	    "metadata survives negotiation without a new output");
	CHECK(((const struct cf *)CFDictionaryGetValue(unset, pf))->integer == 0, "no mutation of caller");
	CFRelease(answered);
	CFMutableDictionaryRef patch = (CFMutableDictionaryRef)new_dict();
	put(patch, "BufferPool", pool_make(8, 8, PF_420F));
	set_one(st, "VideoOutputConfigurations", "PrimaryScaler", patch);
	CHECK(stream_copy_property(st, property, NULL, &answered) == 0, "pool readback");
	CFDictionaryRef c = CFDictionaryGetValue(answered, CFSTR("PrimaryScaler"));
	CHECK(c && CFDictionaryGetValue(c, count) && CFDictionaryGetValue(c, pf) &&
	    CFDictionaryGetValue(c, CFSTR("BufferPool")), "pool assignment retains format and count");
	put(patch, "PixelFormat", number_i(PF_BGRA));
	CFDictionarySetValue(request, CFSTR("StillImage"), patch);
	CHECK(stream_set_property(st, property, request) == ERR_PARAM, "pool and explicit request must agree");
	CHECK(stream_of(st)->out[0].config == c, "failed request rolls back all outputs");
	CFRelease(answered);
	put(patch, "BufferPool", pool_make(8, 8, PF_BGRA));
	set_one(st, "VideoOutputConfigurations", "StillImage", patch);
	c = stream_of(st)->out[2].config;
	CHECK(c && ((const struct cf *)CFDictionaryGetValue(c, pf))->integer == PF_BGRA, "explicit BGRA preserved");
	CFMutableDictionaryRef crop = (CFMutableDictionaryRef)new_dict();
	CFDictionarySetValue(crop, CFSTR("GeometricDistortionCorrectionEnabled"), kCFBooleanFalse);
	set_one(st, "VideoOutputConfigurations", "StillImage", crop);
	c = stream_of(st)->out[2].config;
	const struct cf *retained = c ? CFDictionaryGetValue(c, pf) : NULL;
	CHECK(retained && retained->integer == PF_BGRA, "GDC delta does not reset the negotiated format");
	set_one(st, "VideoOutputConfigurations", "StillImage", unset);
	CHECK(!CFDictionaryGetValue(stream_of(st)->out[2].config, CFSTR("BufferPool")), "new request drops old pool");
	CFRelease(crop);
	CFRelease(patch);
	CFRelease(unset);
	CFRelease(request);
}

static void
check_zoom_points(struct stream *s)
{
	struct camera_zoom_points wide = { {1, 5}, {1, 5} }, dual = { {1, 2, 10}, {0.5, 1, 5} }, result;
	CHECK(camera_zoom_option("cam=5 cam_zoom=1 x=0") == 1 && camera_zoom_option("cam_zoom=2") == 2 &&
	    !camera_zoom_option("cam_zoom=10") && !camera_zoom_option("xcam_zoom=1") &&
	    !camera_zoom_option("cam_zoom=1 cam_zoom=2"), "whole, unambiguous boot word");
	CHECK(camera_zoom_option("alioth_cam=1 cam=5 cam_graph_trace=1") == 1 && camera_zoom_option("cam=5 alioth_cam=1") == 1,
	    "the K40's rear camera has the two buttons by itself");
	CHECK(!camera_zoom_option("alioth_cam=1 cam=5 cam_zoom=0") && camera_zoom_option("cam_zoom=2 alioth_cam=1 cam=5") == 2,
	    "the word still decides");
	CHECK(!camera_zoom_option("cam=5") && !camera_zoom_option("alioth_cam=1 cam=1") && !camera_zoom_option("") &&
	    !camera_zoom_option("alioth_cam=1 cam=5 cam_zoom=3") && !camera_zoom_option("alioth_cam=1 cam=5 cam_zoom=1 cam_zoom=1"),
	    "another board, another step or an unclear word is left alone");
	CHECK(camera_zoom_plan(1, 0, 6, false, 3, &dual, &result) &&
	    result.raw[0] == 2 && result.raw[1] == 4 && result.raw[2] == 10 &&
	    result.display[0] == 1 && result.display[1] == 2 && result.display[2] == 5, "two buttons and dial end");
	CHECK(camera_zoom_plan(1, 0, 2, false, 2, &wide, &result) &&
	    result.raw[0] == 2 && result.raw[1] == 4 && result.raw[2] == 5 &&
	    result.display[0] == 1 && result.display[1] == 2 && result.display[2] == 2.5,
	    "plain wide retains its raw maximum");
	CHECK(!camera_zoom_plan(0, 0, 6, false, 3, &dual, &result) &&
	    !camera_zoom_plan(2, 0, 6, false, 3, &dual, &result), "default and observe leave the lists alone");
	CHECK(!camera_zoom_plan(1, 1, 6, false, 3, &dual, &result) &&
	    !camera_zoom_plan(1, 0, 1, false, 3, &dual, &result) &&
	    !camera_zoom_plan(1, 0, 6, true, 3, &dual, &result), "video, front and simultaneous excluded");
	CHECK(!camera_zoom_plan(1, 0, 6, false, 4, &dual, &result), "unknown points");
	dual.display[0] = 1;
	wide.raw[1] = NAN;
	CHECK(!camera_zoom_plan(1, 0, 6, false, 3, &dual, &result) &&
	    !camera_zoom_plan(1, 0, 2, false, 2, &wide, &result), "unrecognized scale or nonfinite maximum");
	CHECK(!s->zoom_mode && s->camera->base_zoom == CAMERA_WIDE_BASE, "legacy scale and default");
	s->zoom_mode = 1;
	struct hakios_camera_frame f = { .width = 4000, .height = 3000 };
	struct isp isp = { .digital = 1 };
	struct isp_stats stats = { 0 };
	float prior = 0;
	for (unsigned i = 0; i < 5; i++) {
		double graph = i == 2 ? 4 : i == 4 ? 1 : 2, read = 0;
		CFNumberRef answer = NULL;
		if (i) {
			CFNumberRef request = number_f(graph);
			CHECK(!stream_set_property(stream_back, CFSTR("ZoomFactor"), request), "valid zoom");
			CFRelease(request);
		}
		CHECK(!stream_copy_property(stream_back, CFSTR("ZoomFactor"), NULL, &answer), "zoom read");
		CFNumberGetValue(answer, kCFNumberDoubleType, &read);
		CFRelease(answer);
		CHECK(read == graph, "graph units even before first request: %g", read);
		if (i == 3) {
			CFStringRef old = md_attachment, key = md_key[MD_ZOOM];
			md_attachment = CFSTR("sample");
			md_key[MD_ZOOM] = CFSTR("zoom");
			CFDictionaryRef md = frame_metadata(&isp, &f, &stats, s->port, s, prior);
			const struct cf *value = CFDictionaryGetValue(md, md_key[MD_ZOOM]);
			CHECK(value && value->number == 4, "in-flight crop retains original graph attachment");
			CFRelease(md);
			md_attachment = old;
			md_key[MD_ZOOM] = key;
		}
		prior = wide_request(s);
		isp.zoom = wide_crop(s, prior);
		for (unsigned still = 0; still < 2; ++still) {
			uint32_t x, y, w, h;
			crop(&isp, &f, still ? 4000 : 1504, still ? 3000 : 1128, &x, &y, &w, &h);
			CHECK(i == 2 ? x == 500 && y == 375 && w == 1000 && h == 750 :
			    !x && !y && w == 2000 && h == 1500, "same centered field for preview and still");
		}
	}
	s->zoom_mode = 0;
	s->zoom_asked = 0;
}

static int
dimension(CFDictionaryRef d, CFStringRef key)
{
	CFNumberRef n = CFDictionaryGetValue(d, key);
	return n && n->type == T_NUMBER ? (int)n->integer : -1;
}

static bool wide_still;
static double graph_request;
static CFStringRef still_zoom_key;

static void
photo_given(void *block, CVPixelBufferRef pb, CMTime t)
{
	(void)block;
	(void)t;
	uint8_t *y = pb->plane[0];
	size_t stride = pb->row_bytes[0];
	CHECK(pb->format == PF_420F && pb->width == (wide_still ? 4224u : 4032u) &&
	    pb->height == (wide_still ? 2376u : 3024u), "the graph owns the full-sized still pool");
	CHECK((y[0] > 200) == !wide_still && (y[stride * (pb->height - 1)] > 200) == !wide_still &&
	    !y[stride * (pb->height / 2)], "both edge bands survive 4:3, both fall outside explicit wide");
	/* CAM18. StillImage is stream-output index 3 on the source, not
	 * the primary scaler. In the single-wide graph with a 1x base the
	 * source uses the format factor here, not the ordinary ZoomFactor. */
	struct cf *sb = cf_new(T_OTHER);
	sb->pool = (struct cf *)pb; /* borrowed image */
	CHECK(!stream_add_attachments(stream_back, sb, NULL), "attach the still to the sample");
	CFDictionaryRef md = CMGetAttachment(sb, md_attachment, NULL);
	const struct cf *zoom = md ? CFDictionaryGetValue(md, md_key[MD_ZOOM]) : NULL;
	const struct cf *format = md ? CFDictionaryGetValue(md, still_zoom_key) : NULL;
	double applied = format && format->type == T_NUMBER && format->number > 1 ? format->number : 1;
	CHECK(zoom && zoom->number == graph_request, "ordinary per-frame zoom survives");
	CHECK(applied == graph_request, "StillImage has its own applied zoom %g, got %g", graph_request, applied);
	double remaining = graph_request > applied ? graph_request / applied : 1;
	CHECK(remaining == 1, "the graph would crop by %gx a second time", remaining);
	size_t first = (size_t)((1 - 1 / remaining) * .5 * pb->height);
	CHECK(wide_still || (y[first * stride] > 200 && y[(pb->height - 1 - first) * stride] > 200),
	    "edge bands still visible after the graph crop");
	CFRelease(sb);
	pictures++;
}

static void
scenario_photo43(void)
{
	#define LIVE_REAR "alioth_cam=1 cam=5 alioth_cam_nom=1 "
	CHECK(preview_gpu_mode(LIVE_REAR "cam_lens=0 cam_fake=0 cam_bars=0") == 1, "explicit main");
	CHECK(preview_gpu_mode(LIVE_REAR "cam_lens=0 cam_gpu=2") == 2, "measure only");
	const char *deny[] = { "cam=5 cam_gpu=1", "alioth_cam=1 cam=5", LIVE_REAR "cam_gpu=0",
	    LIVE_REAR "cam_gpu=1 cam_lens=1", LIVE_REAR "cam_fake=1", LIVE_REAR "cam_bars=1",
	    LIVE_REAR "cam_gpu=01", LIVE_REAR "cam_gpu=1 cam_gpu=1", LIVE_REAR "cam_lens=0 cam_lens=0",
	    LIVE_REAR "alioth_cam_plan=1", LIVE_REAR "cam_step=0", LIVE_REAR "alioth_cam_bus=0" };
	for (unsigned i = 0; i < sizeof(deny) / sizeof(*deny); ++i)
		CHECK(!preview_gpu_mode(deny[i]), "no automatic lease outside real main");
	const char *on = LIVE_REAR "cam_zoom=1 cam_isp4=1 cam_43=1 cam_ae30=3";
#undef LIVE_REAR
	const char *off[] = { on, "", "alioth_cam=1 cam=5 cam_43=0", "cam=5", "alioth_cam=1", "alioth_cam=1 cam=1",
	    "alioth_cam=1 cam=5 cam_43=1 cam_43=0", "cam_43=0", "cam_43=2", "cam_43=1 cam_43=1", "xcam_43=1", "cam_43=01" };
	struct hakios_camera_frame f = { .width = 4000, .height = 3000, .stride = 5008, .format = 1, .black = 64 };
	uint8_t *raw = calloc(f.height, f.stride);
	CHECK(raw != NULL, "synthetic RAW10");
	if (!raw) return;
	for (unsigned i = 0; i < sizeof(off) / sizeof(*off); i++) {
		raw_address = i ? (uintptr_t)raw : 0; /* first case has two cameras */
		camera_args = off[i];
		device_make();
		CFDictionaryRef fes = CFArrayGetValueAtIndex(stream_of(stream_back)->formats, 1);
		CFDictionaryRef outputs = CFDictionaryGetValue(fes, CFSTR("SupportedOutputs"));
		CFDictionaryRef still = CFDictionaryGetValue(outputs, CFSTR("StillImage"));
		CHECK(dimension(fes, CFSTR("SensorCropWidth")) == 4224 && dimension(fes, CFSTR("SensorCropHeight")) == 2376 &&
		    dimension(still, CFSTR("NativeWidth")) == 4224 && dimension(still, CFSTR("NativeHeight")) == 2376,
		    "unchanged without opt-in and live node");
		device_end();
	}

	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1";
	device_make();
	CFDictionaryRef def = CFArrayGetValueAtIndex(stream_of(stream_back)->formats, 1);
	CHECK(stream_of(stream_back)->gpu_preview == 1 && stream_of(stream_back)->ae30 == 3,
	    "GPU and continuous exposure on live main by default");
	CHECK(dimension(def, CFSTR("SensorCropWidth")) == 4032 && dimension(def, CFSTR("SensorCropHeight")) == 3024,
	    "K40 live rear sensor defaults to Photo aspect");
	device_end();
	const char *cadence[] = {
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=0",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=1",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=2",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=3",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_lens=1",
	    "alioth_cam=1 cam=5 cam_fake=1", "alioth_cam=1 cam=4 alioth_cam_nom=1",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=1 cam_ae30=3"
	};
	for (unsigned i = 0; i < sizeof(cadence)/sizeof(*cadence); ++i) {
		camera_args = cadence[i];
		device_make();
		CHECK(stream_of(stream_back)->ae30 == (i < 4 ? i : 0), "cadence choice %u", i);
		device_end();
	}
	camera_args = on;
	device_make();
	struct stream *s = stream_of(stream_back);
	CFArrayRef formats = NULL;
	CHECK(!stream_copy_property(stream_back, CFSTR("SupportedFormatsArray"), NULL, &formats) &&
	    CFArrayGetCount(formats) == 3 && s->preview4 && s->zoom_mode == 1 && s->ae30 == 3, "three formats, preview and zoom intact");
	CFDictionaryRef fes = CFArrayGetValueAtIndex(formats, 1);
	CFDictionaryRef outputs = CFDictionaryGetValue(fes, CFSTR("SupportedOutputs"));
	CFDictionaryRef still = CFDictionaryGetValue(outputs, CFSTR("StillImage"));
	int w = dimension(still, CFSTR("NativeWidth")), h = dimension(still, CFSTR("NativeHeight"));
	CHECK(w == 4032 && h == 3024, "Photo with format 1 must advertise a 4:3 still before pool creation");
	CHECK(dimension(fes, CFSTR("SensorWidth")) == 4224 && dimension(fes, CFSTR("SensorHeight")) == 3168 &&
	    dimension(fes, CFSTR("VideoMaxFrameRate")) == 30 && dimension(fes, CFSTR("FrontEndScalerOutputWidth")) == 2304 &&
	    dimension(fes, CFSTR("FrontEndScalerOutputHeight")) == 1728, "same sensor, rate and FES match");
	CHECK(dimension(fes, CFSTR("SensorCropWidth")) == w && dimension(fes, CFSTR("SensorCropHeight")) == h &&
	    dimension(fes, CFSTR("PreGDCSensorCropWidth")) == w && dimension(fes, CFSTR("PreGDCSensorCropHeight")) == h &&
	    dimension(fes, CFSTR("PostGDCCropWidth")) == w && dimension(fes, CFSTR("PostGDCCropHeight")) == h &&
	    dimension(fes, CFSTR("GeometricDistortionCorrectedNativeWidth")) == w &&
	    dimension(fes, CFSTR("GeometricDistortionCorrectedNativeHeight")) == h, "all crop dimensions agree");
	for (int i = 0; i < 2; ++i) {
		CFDictionaryRef scaler = CFDictionaryGetValue(outputs, i ? CFSTR("SecondaryScaler") : CFSTR("PrimaryScaler"));
		CHECK(dimension(scaler, CFSTR("NativeWidth")) == 2304 && dimension(scaler, CFSTR("NativeHeight")) == 1728,
		    "moving outputs keep their size");
	}
	CFDictionaryRef photo = CFArrayGetValueAtIndex(formats, 0), video = CFArrayGetValueAtIndex(formats, 2);
	CHECK(dimension(photo, CFSTR("SensorCropWidth")) == 4032 && dimension(photo, CFSTR("SensorCropHeight")) == 3024 &&
	    dimension(video, CFSTR("SensorCropWidth")) == 4224 && dimension(video, CFSTR("SensorCropHeight")) == 2376,
	    "Photo and Video-60 untouched");
	CFRelease(formats);
	if (w <= 0 || h <= 0) {
		device_end();
		free(raw);
		return;
	}
	CFNumberRef index = number_i(1);
	CHECK(!stream_set_property(stream_back, CFSTR("FormatIndex"), index), "CAM17 selects FES-30");
	CFRelease(index);
	handler_block.invoke = photo_given;
	preview_configure(stream_back);
	struct isp isp;
	isp_init(&isp);
	/* White bands at both edges of the 1x and 2x fields on an otherwise black sensor. */
	for (unsigned row = 0; row < f.height; row++) {
		if (row < 16 || row >= 2984 || (row >= 744 && row < 760) || (row >= 2240 && row < 2256))
			memset(raw + row * f.stride, 255, f.stride);
	}
	CFStringRef old = md_attachment, key = md_key[MD_ZOOM];
	md_attachment = CFSTR("sample");
	md_key[MD_ZOOM] = CFSTR("ZoomFactor");
	still_zoom_key = CFSTR("NondisruptiveSwitchingFormatZoomFactor");
	for (int i = 0; i < 3; ++i) {
		wide_still = i == 2;
		isp.zoom = wide_crop(s, i ? 4 : 2);
		uint32_t x, y, cw, ch, px, py, pw, ph;
		crop(&isp, &f, 1504, 1128, &px, &py, &pw, &ph);
		int width = wide_still ? 4224 : w, height = wide_still ? 2376 : h;
		crop(&isp, &f, width, height, &x, &y, &cw, &ch);
		CHECK(x == px && cw == pw && (wide_still ? y > py && ch < ph : y == py && ch == ph),
		    "only the explicit wide pool crops the preview field");
		CFMutableDictionaryRef config = (CFMutableDictionaryRef)new_dict();
		put(config, "BufferPool", pool_make(width, height, PF_420F));
		set_one(stream_back, "VideoOutputConfigurations", "StillImage", config);
		CFRelease(config);
		struct isp_stats st = {0};
		graph_request = i ? 4 : 2;
		CFDictionaryRef md = frame_metadata(&isp, &f, &st, s->port, s, (float)graph_request);
		/* Simulate a new dial request while the previous picture is in flight. */
		s->zoom_asked = i ? 2 : 4;
		CHECK(deliver(s, &s->out[2], &isp, &f, raw, md, NULL, QOS_CLASS_USER_INTERACTIVE, NULL), "full-size still delivered");
		CHECK(!CFDictionaryGetValue(md, still_zoom_key), "no format factor leaked into the shared preview metadata");
		CFRelease(md);
	}
	/* Do not invent an applied zoom without the per-frame number, on
	 * unrelated streams, or when the graph already provided the key. */
	CFMutableDictionaryRef trial = (CFMutableDictionaryRef)new_dict();
	still_format_zoom(s, trial);
	CHECK(!CFDictionaryGetValue(trial, still_zoom_key), "missing zoom is not borrowed from the new request");
	md_put(trial, MD_ZOOM, number_f(2));
	s->kona_live = false;
	still_format_zoom(s, trial);
	CHECK(!CFDictionaryGetValue(trial, still_zoom_key), "other camera configurations stay unchanged");
	s->kona_live = true;
	for (unsigned mode = 0; mode <= 2; mode += 2) {
		s->zoom_mode = mode;
		still_format_zoom(s, trial);
		CHECK(!CFDictionaryGetValue(trial, still_zoom_key), "original/observer modes stay unchanged");
	}
	s->zoom_mode = 1;
	put(trial, "NondisruptiveSwitchingFormatZoomFactor", number_f(1.25));
	still_format_zoom(s, trial);
	const struct cf *keep = CFDictionaryGetValue(trial, still_zoom_key);
	CHECK(keep && keep->number == 1.25, "keep explicit metadata");
	CFRelease(trial);
	md_attachment = old;
	md_key[MD_ZOOM] = key;
	CHECK(pictures == 3 && !raw_allocs, "three photos, no RAW copy");
	CHECK(!mhz_reads, "boot arguments and three full-size stills never sample the primary clock");
	device_end();
	free(raw);
	CHECK(!outstanding, "no allocations left");
}

void hakios_video_given(uint32_t w, uint32_t h, uint32_t pf, bool gpu, CMTime pts)
{
	CHECK((w && h && pf && pts.timescale > 0) || (!w && !h && !pf && !gpu), "primary frame or dropped");
}

static unsigned trace_given;
void
hakios_photo_given(CMTime pts, uint64_t requested)
{
	CHECK(requested && requested <= clock_gettime_nsec_np(CLOCK_MONOTONIC), "accepted request before handoff");
	CHECK(pts.timescale > 0 && pictures == large_previews, "handoff before the graph sees this still");
	trace_given++;
}

static void
scenario_imx582(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

	CHECK(p != MAP_FAILED, "a read-only test frame");
	if (p == MAP_FAILED) return;
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
	kernel.fault_after = 4;
	device_make();
	check_picture_configs(stream_back);
	preview_configure(stream_back);
	struct stream *s = stream_of(stream_back);
	CHECK(s->kona_live && !s->camera->front, "only the wired rear camera");
	check_iris();
	check_connections(true);
	check_zoom_points(s);
	unsigned mode = strstr(camera_args, "cam_gpu=2") ? 2 :
	    (strstr(camera_args, "alioth_cam=1") && !strstr(camera_args, "cam_gpu=0"));
	CHECK(!s->preview4 && s->ae30 == (strstr(camera_args, "alioth_cam=1") ? 3u : 0u) && s->gpu_preview == mode, "GPU default, opt out and timing only");
	CHECK(preview_option("cam=5 cam_ae30=1 cam_isp4=1", "cam_ae30", 3) == 1 &&
	    preview_option("cam_ae30=2", "cam_ae30", 3) == 2 && preview_option("cam_ae30=3", "cam_ae30", 3) == 3 &&
	    !preview_option("cam_ae30=4", "cam_ae30", 3) &&
	    !preview_option("cam_ae30=1 cam_ae30=2", "cam_ae30", 3) &&
	    !preview_option("cam_ae30=01", "cam_ae30", 3) && !preview_option("xcam_ae30=1", "cam_ae30", 3),
	    "cadence needs one exact request");
	s->ae30 = 3;
	double before = stream_maximum(s);
	s->max_fps = 24;
	CHECK(!preview_cadence(s, true), "client maximum wins");
	s->max_fps = 30;
	CHECK(!preview_cadence(s, false) && preview_cadence(s, true) == 3, "leased preview only");
	s->kona_live = false;
	CHECK(!preview_cadence(s, true), "single rear camera only");
	s->kona_live = true;
	s->max_fps = before;
	s->ae30 = 0;
	s->preview4 = true;
	CVPixelBufferPoolRef pool = video_pool ? pool_make(1920, 1080, PF_420V) : pool_make(1504, 1128, PF_420F);
	CFMutableDictionaryRef config = (CFMutableDictionaryRef)new_dict();
	put(config, "BufferPool", CFRetain(pool));
	if (video_pool) put(config, "PixelFormat", number_i(PF_420V));
	set_one(stream_back, "VideoOutputConfigurations", "PrimaryScaler", config);
	CFRelease(config);
	CFRelease(pool);
	struct lease_times t = {0};
	struct hakios_camera_frame frame = { .time = 300, .line_ns = 20000, .frame_lines = 3300 };
	lease_time(&t, &frame, 100, 330, 18);
	frame.frame_lines = 1650;
	lease_time(&t, &frame, 400, 450, 20);
	lease_time(&t, &frame, 100, 200, 1000);
	CHECK(t.ready == 200 && t.tail == 80 && t.cpu_ns == 38 && t.long_frame == 1 &&
	    t.queued == 1 && t.invalid == 1 && t.period_ns == 99000000, "READY split, queued, malformed and sensor cadence");
	CHECK(preview4_requested("cam=5\tcam_isp4=1 cam_zoom=1") && !preview4_requested("") &&
	    !preview4_requested("cam_isp4=0") && !preview4_requested("cam_isp4=11") &&
	    !preview4_requested("xcam_isp4=1") && !preview4_requested("cam_isp4=1 cam_isp4=1"), "one explicit preview word");
	CHECK(output_index(CFSTR("PrimaryScaler")) >= 0 && output_index(CFSTR("StillImage")) >= 0,
	    "preview and still connections remain");
	s->af_now = true;
	CHECK(stream_set_property(stream_back, CFSTR("StillImageCaptureNow"), kCFBooleanTrue) == 0, "one still");
	CHECK(stream_start(stream_back) == 0, "a live start");
	CHECK(wait_for(worker_ended, 20000), "worker stopped at the simulated fault");
	CHECK(stream_stop(stream_back) == 0, "a live stop");
	if (gpu_result == CAM_UNCONFIRMED) {
		CHECK(pictures == 2 && large_previews == 1 && s->stills_given == 1, "no delivery without a fence");
		CHECK(gpu_calls == 1 && returned == 1 && loan_token && !bad_loan, "no RELEASE after unconfirmed work");
		device_end();
		CHECK(!outstanding, "worker cleanup");
		munmap(p,bytes);
		return;
	}
	CHECK(pictures == 4 && large_previews == 3 && s->stills_given == 1, "three previews and one still");
	CHECK(gpu_warms == (mode == 1), "only an armed rear stream prepares");
	CHECK(warmed_video == (mode == 1 && (!video_pool || video_enabled)), "1080p is made ready with the GPU, unless its word is off");
	CHECK(gpu_calls == (video_pool && !video_enabled ? 0u : gpu_result == CAM_RENDERED ? 2u : gpu_result == CAM_FALLBACK ? 1u : 0u),
	    "GPU receives only previews, refused once per stream");
	CHECK(trace_given == (unsigned)(strstr(camera_args, "cam_photo_trace=1") != NULL),
	    "a single accepted still logged only by request, no preview events");
	CHECK(mhz_reads == 3, "one read per primary, no still read");
	CHECK(s->render_four == (video_pool || gpu_result == CAM_RENDERED ? 0u : 2u), "an isolated late completion keeps GPU preview");
	CHECK(returned == 3 && !loan_token, "all leases returned after rendering");
	CHECK(!bad_loan && !kernel.sensor_commands, "only a header, leases, releases and exposure commands");
	CHECK(!raw_allocs, "no second RAW frame");
	device_end();
	CHECK(!outstanding && kernel.opens == 1, "no worker allocations left");
	munmap(p, bytes);
}

static void
movie_pool(const char *args, bool enabled)
{
	camera_args = args;
	video_pool = true;
	CHECK(!cam_gpu_shape(1920, 1080, PF_420V, false) && !cam_gpu_shape(1920, 1080, PF_420F, true) &&
	    !cam_gpu_shape(1504, 1128, PF_420V, true) && !cam_gpu_shape(1920, 1088, PF_420V, true) &&
	    !cam_gpu_shape(1280, 720, PF_420V, true) && cam_gpu_shape(1504, 1128, PF_420F, true),
	    "only the two verified shape/format pairs");
	video_enabled = enabled;
	gpu_result = CAM_RENDERED;
	scenario_imx582();
}
static void scenario_gpu_video(void) { movie_pool("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_gpu_video=1", true); }
static void scenario_gpu_video_default(void) { movie_pool("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0", true); }
static void scenario_gpu_video_word(void) { movie_pool("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_gpu_video=0", false); }
static void scenario_gpu_video_profile(void) { movie_pool("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_gpu=2 cam_gpu_video=1", false); }
static void scenario_gpu_video_off(void) { movie_pool("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_gpu=0 cam_gpu_video=1", false); }

/* A switch is a new session, even when the previous one ended before
 * the first header. No frame of one port can fulfil the other's ask. */
static unsigned aim;
static bool delivered(void) { return __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) >= aim; }
static bool front_ended(void) { return __atomic_load_n(&stream_of(all_streams[1])->worker_done, __ATOMIC_ACQUIRE); }

static void
scenario_front(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "one RAW ring");
	if (p == MAP_FAILED) return;
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
#define LIVE_BOTH "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=1 "
	const char *deny[] = { "cam_front=1", LIVE_BOTH "cam_front=1", LIVE_BOTH "cam_fake=1", LIVE_BOTH "cam_lens=1",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=0", "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=01" };
	for (unsigned i = 0; i < sizeof(deny) / sizeof(*deny); ++i) {
		camera_args = deny[i];
		device_make();
		CHECK(!all_streams[1], "only a clean request on the real board can add a second port");
		device_end();
	}
	camera_args = LIVE_BOTH "cam_isp4=1 cam_gpu=1";
#undef LIVE_BOTH
	front_capable = true;
	device_make();
	CMBaseObjectRef front = all_streams[1];
	CHECK(front && hakios_camera_single_live(), "two ports, one live service");
	CHECK(kernel.opens == 1 && kernel.closes == 1 && !kernel.reads, "the kernel asked for the module, and nothing started");
	kernel.opens = kernel.closes = kernel.sensor_commands = 0;
	if (!front) goto end;
	struct stream *s = stream_of(front);
	CHECK(s->camera->front && s->port == port_front && s->camera->base_zoom == 1 && !s->zoom_mode, "front identity and zoom");
	CHECK(!s->gpu_preview && !s->preview4 && preview_cadence(s, true) == 3, "CPU preview and continuous exposure");
	CHECK(CFArrayGetCount(s->formats) == 3, "N104 photo, FES and video");
	CFDictionaryRef info = NULL;
	CHECK(!stream_copy_property(front, CFSTR("ModuleInfo"), NULL, &info) && info, "front module");
	if (info) {
		const struct cf *id = CFDictionaryGetValue(info, CFSTR("sensorID"));
		const struct cf *af = CFDictionaryGetValue(info, CFSTR("ModuleActuatorID"));
		CHECK(id && id->integer == 0x0514 && af && !af->integer, "N104 fixed focus");
		CFRelease(info);
	}
	CFNumberRef on = number_f(1);
	stream_set_property(front, CFSTR("TorchLevel"), on);
	stream_set_property(front, CFSTR("AutoFocusNow"), kCFBooleanTrue);
	CHECK(!torch_tries && !s->af_now, "no focus or torch on front");
	CFArrayRef pair = CFArrayCreate(NULL, (const void *[]){ stream_back, front }, 2, &kCFTypeArrayCallBacks);
	OSStatus both = device_request_streams(device_made, pair, NULL);
	CFRelease(pair);
	CHECK(both == ERR_NOT_AVAILABLE && !kernel.opens, "never offer two running streams at once");
	if (both != ERR_NOT_AVAILABLE) {
		stream_stop(stream_back);
		stream_stop(front);
		CFRelease(on);
		goto end;
	}
	check_picture_configs(front);
	preview_configure(front);
	preview_configure(stream_back);
	/* Refused selection, camera returning the other header, and camera
	 * changing between header and lease must all close without output. */
	for (int i = 0; i < 3; ++i) {
		reject_select = i == 0;
		wrong_header = i == 1;
		wrong_lease = i == 2;
		unsigned before = kernel.reads;
		CHECK(!stream_start(front), "worker started");
		CHECK(wait_for(front_ended, 2000), "worker refused wrong sensor");
		stream_stop(front);
		CHECK(!pictures && kernel.reads == before + (unsigned)i && !kernel_fault, "no substituted frame on refusal %d", i);
	}
	wrong_lease = false;
	for (int i = 0; i < 6; ++i) {
		CMBaseObjectRef st = i % 2 ? stream_back : front;
		CHECK(!stream_start(st), "start port %u", i % 2);
		aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + 2;
		CHECK(wait_for(delivered, 2000), "two frames in new session");
		if (!i) {
			CHECK(!stream_set_property(st, CFSTR("StillImageCaptureNow"), kCFBooleanTrue), "front shutter accepted");
			aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + 3;
			CHECK(wait_for(delivered, 2000) && __atomic_load_n(&s->stills_given, __ATOMIC_RELAXED) == 1, "front photograph delivered");
		}
		pthread_mutex_lock(&kernel.lock);
		CHECK(kernel.sensor == (unsigned)!(i % 2), "right port active");
		pthread_mutex_unlock(&kernel.lock);
		if (st == stream_back) stream_set_property(st, CFSTR("TorchLevel"), on);
	}
	pthread_mutex_lock(&kernel.lock);
	force_pipe = true; /* a clean failure while the rear torch is on */
	pthread_mutex_unlock(&kernel.lock);
	CHECK(wait_for(worker_ended, 2000), "rear session is gone");
	force_pipe = false;
	stream_set_property(stream_back, CFSTR("TorchLevel"), on);
	CHECK(stream_of(stream_back)->torch < 0 && torch_zero == 3, "a late request cannot relight a dead stream");
	for (int i = 0; i < 16; ++i)
		CHECK(!stream_start(i % 2 ? stream_back : front), "rapid switch");
	CHECK(!stream_stop(stream_back) && !stream_stop(front), "both stopped");
	CHECK(kernel.sensor_commands + 1 == kernel.opens && !bad_loan && !loan_token, "one selection after each open, before read");
	CHECK(torch_tries && torch_zero && !raw_allocs && !gpu_calls && gpu_warms == 11, "rear only warms GPU and releases torch");
	CFRelease(on);
end:
	device_end();
	CHECK(!outstanding, "released all workers' allocations");
	munmap(p, bytes);
}

/* The boot asks for the front camera and the kernel has none (its file is missing, or is not the phone's): none is shown, and the rear one
 * runs by itself. A device made again under a session, which has the node, goes by what the kernel said before. */
static void
scenario_front_absent(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

	CHECK(p != MAP_FAILED, "one RAW ring");
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=1 cam_gpu=0";
	front_capable = true;
	absent = 2;
	device_make();
	CHECK(!all_streams[1] && stream_of(stream_back)->switchable, "a camera that cannot run is shown");
	CHECK(kernel.opens == 1 && kernel.closes == 1 && !kernel.reads, "started to find out");
	preview_configure(stream_back);
	aim = 2;
	CHECK(!stream_start(stream_back) && wait_for(delivered, 2000) && !stream_stop(stream_back), "the rear one alone");
	device_end();
	absent = 0;
	device_make();
	CHECK(all_streams[1] != NULL, "asked anew for each device");
	device_end();
	reject_select = true;
	device_make();
	CHECK(all_streams[1] != NULL, "a busy node is no answer");
	device_end();
	CHECK(!outstanding && !bad_loan, "released all workers' allocations");
	munmap(p, bytes);
}

static bool
more_from(CMBaseObjectRef st, unsigned n)
{
	aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + n;
	return wait_for(delivered, 2000) && stream_of(st)->graph_running && !__atomic_load_n(&stream_of(st)->worker_done, __ATOMIC_ACQUIRE);
}

/* A port that is only reserved, whoever asks and whether or not it is given back, takes nothing from the one that runs: the change is at its
 * start. And one the kernel refuses for good is told so before the running one is stopped for it. */
static void
scenario_reserved(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

	CHECK(p != MAP_FAILED, "one RAW ring");
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=1 cam_gpu=0";
	front_capable = true;
	device_make();
	CMBaseObjectRef front = all_streams[1];
	CFArrayRef one[2] = { CFArrayCreate(NULL, (const void *[]){ stream_back }, 1, &kCFTypeArrayCallBacks),
		CFArrayCreate(NULL, (const void *[]){ front }, 1, &kCFTypeArrayCallBacks) };

	preview_configure(front);
	preview_configure(stream_back);
	/* the service reserves every port in turn when it is made: one session, the first one's */
	kernel.opens = kernel.closes = 0;
	CHECK(!device_request_streams(device_made, one[0], NULL) && !device_request_streams(device_made, one[1], NULL), "both taken");
	CHECK(!stream_start(stream_back) && more_from(stream_back, 2), "the rear one runs");
	CHECK(kernel.opens == 1 && !stream_of(front)->worker_started, "%u sessions for a reservation of each", kernel.opens);
	for (int i = 0; i < 2; i++) {
		CMBaseObjectRef runs = i ? front : stream_back, idle = i ? stream_back : front;
		unsigned opens = kernel.opens;

		for (int n = 0; n < 4; n++) {
			CHECK(!device_request_streams(device_made, one[!i], NULL), "reserved");
			CHECK(!device_relinquish_streams(device_made, one[!i], NULL) && more_from(runs, 1), "the running one goes on, %d", n);
		}
		CHECK(kernel.opens == opens && !stream_of(idle)->graph_running, "%u sessions more for a reservation", kernel.opens - opens);
		CHECK(!device_request_streams(device_made, one[!i], NULL) && !stream_start(idle) && more_from(idle, 2) && kernel.opens == opens + 1 &&
		    !stream_of(runs)->graph_running && stream_of(runs)->worker_done, "changed at the start");
	}
	/* the kernel refuses the front module from now on, as it does one that failed for good */
	absent = 2;
	CHECK(!stream_start(front) && wait_for(front_ended, 2000), "asked once");
	CHECK(!stream_start(stream_back) && more_from(stream_back, 2), "the rear one runs again");
	unsigned opens = kernel.opens;

	CHECK(device_request_streams(device_made, one[1], NULL) == ERR_NOT_AVAILABLE && stream_start(front) == ERR_NOT_AVAILABLE, "not told");
	CHECK(more_from(stream_back, 2) && kernel.opens == opens && !kernel_fault, "the rear one stopped for a module that is gone");
	CHECK(!stream_stop(stream_back) && !stream_stop(front) && !bad_loan && !loan_token, "both stopped");
	CFRelease(one[0]);
	CFRelease(one[1]);
	device_end();
	CHECK(!outstanding, "released all workers' allocations");
	munmap(p, bytes);
}

/* ---- the ultra-wide module as the second rear camera (cam_wide=1) ---- */

#define LIVE_WIDE "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=1 "

static double
zoom_set(CMBaseObjectRef st, double factor)
{
	struct stream *s = stream_of(st);
	CFNumberRef request = number_f(factor);

	CHECK(!stream_set_property(st, CFSTR("ZoomFactor"), request), "a zoom is taken");
	CFRelease(request);
	return wide_crop(s, wide_request(s));
}

static const struct cf *
module_info(CMBaseObjectRef st, CFStringRef key)
{
	static struct cf answer;
	CFDictionaryRef info = NULL;

	CHECK(!stream_copy_property(st, CFSTR("ModuleInfo"), NULL, &info) && info, "the module's numbers");
	const struct cf *v = CFDictionaryGetValue(info, key);
	answer = v != NULL ? *v : (struct cf){ .integer = -1 };
	CFRelease(info);
	return &answer;
}

/* what CMCapture finds a stream's format by, for a rear camera of N104's whose sensor has so many lines */
static void
check_formats(CFArrayRef formats, int lines, int fes_lines)
{
	static const struct { int fps, width, fes; } plist[3] = { { 60, 4224, 0 }, { 30, 4224, 2304 }, { 60, 4224, 0 } };

	CHECK(CFArrayGetCount(formats) == 3, "Photo, its FES companion, Video-60");
	for (int i = 0; i < 3; i++) {
		CFDictionaryRef f = CFArrayGetValueAtIndex(formats, i);
		CFDictionaryRef still = CFDictionaryGetValue(CFDictionaryGetValue(f, CFSTR("SupportedOutputs")), CFSTR("StillImage"));
		int fps = i == 0 && lines == 3024 ? 30 : plist[i].fps, height = i == 2 ? 2384 : lines;

		CHECK(dimension(f, CFSTR("SensorWidth")) == plist[i].width && dimension(f, CFSTR("SensorHeight")) == height &&
		    dimension(f, CFSTR("VideoMaxFrameRate")) == fps && CFDictionaryGetValue(f, CFSTR("SIFREnabled")) == kCFBooleanTrue,
		    "format %d: %dx%d at %d", i, dimension(f, CFSTR("SensorWidth")), dimension(f, CFSTR("SensorHeight")), dimension(f, CFSTR("VideoMaxFrameRate")));
		CHECK(i == 1 ? dimension(f, CFSTR("FrontEndScalerOutputWidth")) == 2304 && dimension(f, CFSTR("FrontEndScalerOutputHeight")) == fes_lines :
		    !CFDictionaryGetValue(f, CFSTR("FrontEndScalerOutputWidth")), "format %d: its front-end scaler", i);
		CHECK(dimension(still, CFSTR("NativeWidth")) == (i == 2 ? 4224 : 4032) && dimension(still, CFSTR("NativeHeight")) == (i == 2 ? 2376 : 3024),
		    "format %d: %dx%d photographs", i, dimension(still, CFSTR("NativeWidth")), dimension(still, CFSTR("NativeHeight")));
	}
}

static void
scenario_wide(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "one RAW ring");
	if (p == MAP_FAILED) return;
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);

	/* One rear camera, and its base of 2, unless the word, the board and the module's own file all say otherwise. */
	const char *deny[] = { "cam_wide=1", LIVE_WIDE "cam_wide=1", LIVE_WIDE "cam_fake=1", LIVE_WIDE "cam_lens=2",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=0", "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=01",
	    "alioth_cam=1 cam=5 alioth_cam_nom=1 xcam_wide=1" };
	for (unsigned i = 0; i < sizeof(deny) / sizeof(*deny); ++i) {
		camera_args = deny[i];
		device_make();
		CHECK(!all_streams[1] && !all_streams[2] && stream_of(stream_back)->base_zoom == CAMERA_WIDE_BASE, "a second rear camera for \"%s\"", deny[i]);
		device_end();
	}
	CHECK(!kernel.opens, "the kernel asked for a camera nobody wants");
	front_capable = wide_capable = true;    /* (the kernel takes a choice from here on) */
	/* ... and of each of the two it says whether it serves it, neither for the other */
	static const struct { const char *words; unsigned absent; int due; } there[] = {
		{ LIVE_WIDE, 4, 1 }, { LIVE_WIDE "cam_front=1", 4, 2 }, { LIVE_WIDE "cam_front=1", 2, 2 }, { LIVE_WIDE "cam_front=1", 6, 1 },
	};
	for (unsigned i = 0; i < sizeof(there) / sizeof(there[0]); i++) {
		const bool wide = !(there[i].absent & 4), front = there[i].due == 2 && !wide;

		camera_args = there[i].words;
		absent = there[i].absent;
		ports_due = there[i].due;
		device_make();
		CHECK((all_streams[1] != NULL) == front && (all_streams[2] != NULL) == wide, "case %u: a camera the kernel does not serve", i);
		CHECK(stream_of(stream_back)->base_zoom == (wide ? 1 : CAMERA_WIDE_BASE) && !kernel.reads, "case %u: the main one's units", i);
		device_end();
	}
	absent = 0;
	ports_due = 2;
	camera_args = LIVE_WIDE;
	device_make();
	kernel.opens = kernel.closes = kernel.sensor_commands = 0;
	CHECK(!all_streams[1] && all_streams[2] && all_streams[2] != stream_back, "the ultra-wide alone beside the main one");
	for (int i = 2; i >= 0 && all_streams[2]; i -= 2) {
		preview_configure(all_streams[i]);
		CHECK(!stream_start(all_streams[i]), "each of the two");
		aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + 2;
		CHECK(wait_for(delivered, 2000) && kernel.sensor == (uint32_t)i, "gives its own sensor's frames");
	}
	CFArrayRef one = CFArrayCreate(NULL, (const void *[]){ all_streams[2] }, 1, &kCFTypeArrayCallBacks);
	CHECK(!device_request_streams(device_made, one, NULL) && more_from(stream_back, 2), "the main one goes on while the ultra-wide is only reserved");
	CFRelease(one);
	CHECK(!stream_stop(stream_back) && kernel.opens == 2 && kernel.sensor_commands == 2, "the ultra-wide put back before the main one is opened");
	device_end();
	kernel.opens = kernel.closes = kernel.sensor_commands = kernel.reads = pictures = 0;

	ports_due = 3;
	camera_args = LIVE_WIDE "cam_front=1 cam_isp4=1 cam_gpu=1";
	device_make();
	CHECK(kernel.opens == 2 && kernel.closes == 2 && !kernel.reads, "the kernel asked for each, and nothing started");
	kernel.opens = kernel.closes = kernel.sensor_commands = 0;
	CMBaseObjectRef main = all_streams[0], front = all_streams[1], wide = all_streams[2];
	CHECK(main == stream_back && front && wide && hakios_camera_single_live(), "three ports, one live service");
	if (!wide || !front) goto end;
	struct stream *s = stream_of(wide);
	CFStringRef id = NULL;
	CHECK(s->port == port_wide && s->port != port_back && !s->camera->front, "its own port");
	CHECK(!stream_copy_property(wide, CFSTR("UniqueID"), NULL, &id) && key_is(id, "com.apple.avfoundation.avcapturedevice.built-in_video:5"),
	    "N104's ultra-wide, by the ID CMCapture gives that device");
	CFRelease(id);
	CHECK(module_info(wide, CFSTR("sensorID"))->integer == 0x0372 && module_info(wide, CFSTR("ModuleLensID"))->integer == 1 &&
	    !module_info(wide, CFSTR("ModuleActuatorID"))->integer, "no focus motor");
	CHECK(module_info(main, CFSTR("sensorID"))->integer == 0x0503 && module_info(main, CFSTR("ModuleActuatorID"))->integer == 1, "the main one's as ever");
	check_formats(s->formats, 3024, 1648);
	check_formats(stream_of(main)->formats, 3168, 1728);
	CHECK(!s->gpu_preview && !s->gpu_video && !s->preview4 && preview_cadence(s, true) == 3 && stream_of(main)->gpu_preview == 1 &&
	    stream_of(main)->preview4, "the processor draws the ultra-wide, the main one keeps its quick ways");
	stream_set_property(wide, CFSTR("AutoFocusNow"), kCFBooleanTrue);
	CHECK(!s->af_now, "nothing to focus");
	CMBaseObjectRef pairs[3][3] = { { main, wide }, { wide, front }, { wide, main, front } };
	for (int i = 0; i < 3; i++) {
		CFArrayRef some = CFArrayCreate(NULL, (const void **)pairs[i], i == 2 ? 3 : 2, &kCFTypeArrayCallBacks);

		CHECK(device_request_streams(device_made, some, NULL) == ERR_NOT_AVAILABLE && !kernel.opens, "two sensors asked for at once");
		CFRelease(some);
	}

	/* Every rear camera is a device of its own: 1 is its whole picture, 2 the middle half of it each way. */
	CHECK(s->base_zoom == 1 && stream_of(main)->base_zoom == 1 && s->zoom_mode == 1 && stream_of(main)->zoom_mode == 1, "their units");
	for (int i = 0; i < 2; i++) {
		CMBaseObjectRef st = i ? main : wide;

		CHECK(wide_crop(stream_of(st), wide_request(stream_of(st))) == 1, "the whole picture before anything is asked");
		CHECK(zoom_set(st, 1) == 1 && zoom_set(st, 1.5) == 1.5 && zoom_set(st, 2) == 2 && zoom_set(st, 5) == 5 && zoom_set(st, 0.5) == 1 &&
		    zoom_set(st, 1) == 1, "camera %d: a crop other than the zoom asked for", i);
	}

	check_picture_configs(wide);
	preview_configure(wide);
	preview_configure(front);
	preview_configure(main);
	/* A refused choice, the main module's header, its lease after the right header: no picture of another lens, no fault. */
	for (int i = 0; i < 3; ++i) {
		reject_select = i == 0;
		wrong_header = i == 1;
		wrong_lease = i == 2;
		unsigned before = kernel.reads;
		CHECK(!stream_start(wide), "worker started");
		for (int ms = 0; ms < 2000 && !__atomic_load_n(&s->worker_done, __ATOMIC_ACQUIRE); ms++) usleep(1000);
		stream_stop(wide);
		CHECK(!pictures && kernel.reads == before + (unsigned)i && !kernel_fault, "no substituted frame on refusal %d", i);
	}
	wrong_lease = false;

	/* 0.5x, 1x, the front one, back to 0.5x, 2x, 0.5x: one sensor at a time, each chosen by its number before the first read. */
	static const struct { int camera; double zoom; } taps[] = { { 2, 1 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 0, 2 }, { 2, 1.5 } };
	CFNumberRef on = number_f(1);
	for (unsigned i = 0; i < sizeof(taps) / sizeof(taps[0]); ++i) {
		CMBaseObjectRef st = all_streams[taps[i].camera];
		unsigned lit = torch_tries;

		if (taps[i].camera != 1) (void)zoom_set(st, taps[i].zoom);
		CHECK(!stream_start(st), "tap %u", i);
		aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + 2;
		CHECK(wait_for(delivered, 2000), "tap %u: two frames in a new session", i);
		CHECK(!stream_set_property(st, CFSTR("StillImageCaptureNow"), kCFBooleanTrue), "the shutter");
		aim = __atomic_load_n(&front_given, __ATOMIC_ACQUIRE) + 3;
		CHECK(wait_for(delivered, 2000) && __atomic_load_n(&stream_of(st)->stills_given, __ATOMIC_RELAXED) >= 1, "tap %u: a photograph", i);
		pthread_mutex_lock(&kernel.lock);
		CHECK(kernel.sensor == (unsigned)taps[i].camera, "tap %u: sensor %u", i, kernel.sensor);
		pthread_mutex_unlock(&kernel.lock);
		stream_set_property(st, CFSTR("TorchLevel"), on);
		CHECK((torch_tries != lit) == (taps[i].camera != 1), "the rear lamp with a rear camera");
		CHECK(!stream_stop(st) && zoom_given == taps[i].zoom, "tap %u: the picture says %g, not %g", i, zoom_given, taps[i].zoom);
	}
	CFRelease(on);
	for (int i = 0; i < 18; ++i) CHECK(!stream_start(all_streams[(i * 2) % 3]), "rapid switch");
	for (int i = 0; i < 3; ++i) CHECK(!stream_stop(all_streams[i]), "stopped");
	CHECK(kernel.sensor_commands + 1 == kernel.opens && !bad_loan && !loan_token, "one selection after each open, before read");
	CHECK(torch_zero == 5 && !raw_allocs && !gpu_calls, "the lamp off at every switch, no copy of a picture, the GPU never for the ultra-wide");
end:
	device_end();
	CHECK(!outstanding, "released all workers' allocations");
	munmap(p, bytes);
}

/* The same field in the viewfinder and on the photograph, for each rear camera at 1 and at 2: bright bands on the edges of those
 * fields and darkness elsewhere, through the picture processor to the graph's own pool. */
static void
scenario_wide_photo(void)
{
	static const struct hakios_camera_frame module[2] = {
		{ .width = 4000, .height = 3000, .stride = 5008, .format = 1, .black = 64 },
		{ .width = 3280, .height = 2464, .stride = 4112, .format = 1, .black = 64, .sensor = 2 },
	};
	uint8_t *raw = calloc(3000, 5008);

	CHECK(raw != NULL, "synthetic RAW10");
	if (!raw) return;
	raw_address = (uintptr_t)raw;
	camera_args = LIVE_WIDE;
	front_capable = wide_capable = true;
	device_make();
	handler_block.invoke = photo_given;
	CFStringRef old = md_attachment, key = md_key[MD_ZOOM];
	md_attachment = CFSTR("sample");
	md_key[MD_ZOOM] = CFSTR("ZoomFactor");
	still_zoom_key = CFSTR("NondisruptiveSwitchingFormatZoomFactor");
	for (int camera = 0; camera < 2; camera++) {
		const struct hakios_camera_frame *f = &module[camera];
		CMBaseObjectRef st = all_streams[camera * 2];

		CHECK(st != NULL, "camera %d", camera);
		if (!st) break;
		struct stream *s = stream_of(st);
		preview_configure(st);
		CFMutableDictionaryRef config = (CFMutableDictionaryRef)new_dict();
		put(config, "BufferPool", pool_make(4032, 3024, PF_420F));
		set_one(st, "VideoOutputConfigurations", "StillImage", config);
		CFRelease(config);
		memset(raw, 0, 3000 * 5008);
		for (uint32_t row = 0; row < f->height; row++) {
			const uint32_t quarter = f->height / 4;

			if (row < 16 || row >= f->height - 16 || (row >= quarter - 6 && row < quarter + 10) ||
			    (row >= 3 * quarter - 10 && row < 3 * quarter + 6)) memset(raw + row * f->stride, 255, f->stride);
		}
		for (int i = 0; i < 2; i++) {
			struct isp isp;
			struct isp_stats stats = { 0 };
			uint32_t v[4], p[4];

			isp_init(&isp);
			graph_request = i + 1;
			isp.zoom = (float)zoom_set(st, graph_request);
			crop(&isp, f, 1504, 1128, &v[0], &v[1], &v[2], &v[3]);
			crop(&isp, f, 4032, 3024, &p[0], &p[1], &p[2], &p[3]);
			for (int k = 0; k < 4; k++) CHECK(abs((int)v[k] - (int)p[k]) <= 2, "camera %d at %d: the viewfinder's field is not the photograph's", camera, i + 1);
			CHECK(abs((int)p[2] - (int)f->width / (2 * (i + 1))) <= 4, "camera %d at %d: %u cells across", camera, i + 1, p[2]);
			CFDictionaryRef md = frame_metadata(&isp, f, &stats, s->port, s, wide_request(s));
			CHECK(deliver(s, &s->out[2], &isp, f, raw, md, NULL, QOS_CLASS_USER_INTERACTIVE, NULL), "a photograph");
			CFRelease(md);
		}
	}
	md_attachment = old;
	md_key[MD_ZOOM] = key;
	CHECK(pictures == 4 && !raw_allocs, "%u photographs, no RAW copy", pictures);
	device_end();
	free(raw);
	CHECK(!outstanding, "no allocations left");
}

static void scenario_gpu_card(void)
{
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 camera_card=1 cam_gpu=1";
	gpu_result = CAM_RENDERED;
	scenario_imx582();
}
static void scenario_gpu_trace(void)
{
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_photo_trace=1 cam_gpu=1";
	gpu_result = CAM_RENDERED;
	scenario_imx582();
}
static void scenario_gpu_default(enum cam_result result)
{
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0";
	gpu_result = result;
	scenario_imx582();
}
static void scenario_gpu_success(void) { scenario_gpu_default(CAM_RENDERED); }
static void scenario_gpu_late(void) { gpu_late = true; scenario_gpu_success(); }
static void
scenario_gpu_timing(void)
{
	struct preview_gpu_watch g = {0};
	struct cam_gpu_time t = {
	    .import_ms = 1, .commit = 20, .submit = 20.001, .accepted = 20.004,
	    .start = 20.011, .end = 20.031, .told = 20.034, .dispatch_ms = 19.8, .fence = 37 };
	preview_gpu_measure(&g, &t, 1, 40640000);
	CHECK(g.bin[0].pictures == 1 && !g.bin[0].sampled, "host-only bounds never count as hardware");
	t.sampled = true;
	preview_gpu_measure(&g, &t, 2, 39200000);
	struct preview_gpu_bin *b = &g.bin[1];
	CHECK(b->pictures == 1 && b->sampled == 1 && b->import_ms == 1 && b->dispatch_ms == 19.8,
	    "2x profile apart from 1x");
	CHECK(fabs(b->before_ms-11)<0.001 && fabs(b->gpu_ms-20)<0.001 && fabs(b->told_ms-3)<0.001 &&
	    fabs(b->submit_ms-3)<0.001 && fabs(b->queue_ms-7)<0.001, "uptime seconds into ms; submit is inside commit to start");
	t.end = t.told + .001;
	preview_gpu_measure(&g, &t, 2, 40640000);
	t.end = t.start - .001;
	preview_gpu_measure(&g, &t, 2, 42000000);
	t.end = NAN;
	preview_gpu_measure(&g, &t, 2, 43000000);
	t.end = 20.031;
	t.dispatch_ms = 39;
	preview_gpu_measure(&g, &t, 2, 44000000);
	CHECK(b->pictures == 5 && b->sampled == 1 && b->dispatch_ms == 19.8, "bad clock, ordering or dispatch duration rejected");
	CHECK(g.peak_fence == 37 && g.peak_ns == 44000000 && !g.peak.sampled, "no fabricated stages for an unmeasured peak");
	g.pictures = 6;
	preview_gpu_report(&g);
	CHECK(!g.bin[0].pictures && !g.bin[1].pictures && !g.peak_ns, "next window starts empty");
}

static void
scenario_gpu_cadence(void)
{
	struct preview_gpu_watch g = {0};
	const uint64_t now = 7000000000ull, period = 34880000;
	preview_gpu_completed(&g, now, 40640000, period);
	CHECK(g.late == 1 && g.streak == 1 && preview_gpu_ready(&g, now), "ae3 slow frame still leaves GPU available");
	preview_gpu_completed(&g, now, period, period);
	CHECK(!g.streak && g.longest == 1 && g.late == 1, "meeting deadline resets only the streak");
	for (unsigned i = 0; i < 54; i++) preview_gpu_completed(&g, now, 21700000, period);
	for (unsigned i = 0; i < 7; i++) preview_gpu_completed(&g, now, period + 1, period);
	CHECK(g.streak == 7 && g.late == 7 && !g.retry_ns, "seven across two reports; oldest bit expired");
	preview_gpu_completed(&g, now, period + 1, period);
	CHECK(!preview_gpu_ready(&g, now + 4999999999ull), "eight in a row, still paused");
	CHECK(preview_gpu_ready(&g, now + 5000000000ull) && !g.valid && !g.late && !g.streak,
	    "exactly five seconds, clean retry");
	for (unsigned i = 0; i < 60; i++) preview_gpu_completed(&g, now, period + (i % 3 == 2), period);
	CHECK(g.late == 20 && !g.retry_ns && g.pictures == 0, "exactly one third passes");
	preview_gpu_completed(&g, now, period + 1, period);
	CHECK(g.late == 21 && g.retry_ns && g.streak == 2, "rolling 21/60 crosses report boundary");
	CHECK(preview_gpu_ready(&g, now + 5000000000ull), "retry also after distributed misses");
	preview_gpu_completed(&g, now, 40640000, 66620000);
	preview_gpu_completed(&g, now, 33000000, 0);
	CHECK(!g.late && !g.streak && g.pictures == 2, "use actual long exposure period and 30 Hz floor");
}

static void scenario_gpu_refusal(void) { scenario_gpu_default(CAM_FALLBACK); }
static void scenario_gpu_failure(void) { scenario_gpu_default(CAM_UNCONFIRMED); }
static void scenario_gpu_profile(void)
{
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_lens=0 cam_gpu=2";
	scenario_imx582();
}
static void
scenario_photo_trace(void)
{
	camera_args = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=0 cam_photo_trace=1 cam_gpu=0";
	scenario_imx582();
}

/* writes a camera tuning of the smallest kind (one light, one colour temperature: components/camera/tools/camtuning.py) */
static void
tuning_write(const char *path)
{
	FILE *f = fopen(path, "wb");
	uint32_t one = 1, zero = 0;
	float range[2] = { 0, 1000 }, cct[2] = { 2000, 8000 }, identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, flat = 1;

	fwrite("RWCISP02", 1, 8, f);
	for (int set = 0; set < 2; set++) {
		fwrite(&one, 4, 1, f);
		fwrite(range, 4, 2, f);
		fwrite(&one, 4, 1, f);
		fwrite(cct, 4, 2, f);
		if (set == 0) {
			fwrite(identity, 4, 9, f);
		} else {
			for (int i = 0; i < 4 * LSC_W * LSC_H; i++) {
				fwrite(&flat, 4, 1, f);
			}
		}
	}
	fwrite(&zero, 4, 1, f);
	fclose(f);
}

/*
 * The camera started and stopped again and again -- Camera.app opened and closed, a turn to the other camera and back --
 * with a tuning for its sensor: each worker loads the tuning, and nothing of it is left once the worker has ended.
 */
static void
scenario_restarts_leave_nothing(void)
{
	char path[512];
	int fd;

	snprintf(path, sizeof(path), "%s/camera_device_test.XXXXXX", getenv("TMPDIR") != NULL ? getenv("TMPDIR") : "/tmp");
	fd = mkstemp(path);

	CHECK(fd >= 0, "a file for the tuning");
	close(fd);
	tuning_write(path);
	tuning_path = path;
	device_make();
	preview_configure(stream_back);
	for (int i = 0; i < 4; i++) {
		pictures = 0;
		want_pictures = 3;
		CHECK(stream_start(stream_back) == 0, "the stream starts (%d)", i);
		CHECK(wait_for(enough_pictures, 20000), "pictures given (%d): %u", i, pictures);
		CHECK(stream_stop(stream_back) == 0, "the stream stops (%d)", i);
		CHECK(outstanding == 0, "nothing of the worker's left once it has ended (start %d): %ld allocations", i + 1,
		    outstanding);
	}
	device_end();
	unlink(path);
}

/* Four delivered previews following a header, then a restored session
 * ends. Reopening may also fail before its first header. Only a terminal
 * EIO blocks all future reservations. */
static void
scenario_imx582_reopen(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "a read-only test frame");
	if (p == MAP_FAILED) return;
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
	device_make();
	struct stream *s = stream_of(stream_back);
	CFArrayRef only = NULL;
	device_copy_property(device_made, CFSTR("StreamArray"), NULL, &only);
	CHECK(s->kona_live && CFArrayGetCount(only) == 1, "the single rear device");
	preview_configure(stream_back);
	kernel.pipe_at = 1;
	CHECK(stream_start(stream_back) == 0, "live");
	CHECK(wait_for(worker_ended, 20000), "recoverable end during preview");
	CHECK(returned == 4 && pictures == 4 && !loan_token, "four real frames before interruption");
	CHECK(!s->graph_running && kernel.pipe_errors == 1 && kernel.closes == 1, "a broken fd is closed immediately");
	CHECK(stream_set_property(stream_back, CFSTR("StillImageCaptureNow"), kCFBooleanTrue) == ERR_NOT_AVAILABLE &&
	    !s->stills_wanted, "a stalled stream cannot accept a shutter");
	CHECK(!kernel_fault, "a clean end does not latch a hard fault");

	kernel.pipe_at = 2;
	CHECK(device_request_streams(device_made, only, NULL) == 0, "reservation can reopen");
	CHECK(wait_for(worker_ended, 20000), "recoverable end before the header");
	CHECK(kernel.pipe_errors == 2 && kernel.closes == 2 && pictures == 4 && !kernel_fault, "no repeats or fake frames");
	kernel.fault_after = 7;
	CHECK(stream_start(stream_back) == 0, "restart on a new descriptor");
	CHECK(wait_for(worker_ended, 20000), "permanent end after one more preview");
	CHECK(returned == 5 && pictures == 5 && !bad_loan && !loan_token && !s->stills_given, "only a fresh preview");
	CHECK(kernel_fault && !s->graph_running, "EIO keeps the stream down");
	for (unsigned i = 0; i < 50; ++i) {
		CHECK(device_request_streams(device_made, only, NULL) == ERR_NOT_AVAILABLE, "reject before graph allocation");
	}
	CHECK(stream_start(stream_back) == ERR_NOT_AVAILABLE && !s->graph_running, "a failed start cannot deliver");
	CHECK(kernel.tries == 3 && kernel.closes == 3, "no more workers");
	CFRelease(only);
	CHECK(stream_stop(stream_back) == 0, "a failed stream still stops");
	device_end();
	CHECK(!outstanding, "all handles released");
	munmap(p, bytes);
}

/*
 * The kernel's camera has a fault while it streams: EIO at once, from then on, for the rest of the run (open() too). The
 * frames end; the graph's later reservations and starts make no worker that fails at once each time, and a start
 * says the stream did not start, not that it did.
 */
static void
scenario_fault_is_final(void)
{
	device_make();
	preview_configure(stream_back);
	kernel.fault_after = 20;
	CHECK(stream_start(stream_back) == 0, "the stream starts");
	CHECK(wait_for(worker_ended, 20000), "the frames end at the fault");
	CHECK(kernel.opens == 1, "the camera opened once: %u", kernel.opens);
	unsigned reads = kernel.reads;
	CFArrayRef both = NULL;

	device_copy_property(device_made, CFSTR("StreamArray"), NULL, &both);
	for (int i = 0; i < 50; i++) {
		device_request_streams(device_made, both, NULL);       /* (the reservations the graph makes again and again) */
		device_relinquish_streams(device_made, both, NULL);
	}
	CFRelease(both);
	CHECK(stream_start(stream_back) != 0, "a start after the fault fails");
	usleep(20000);
	CHECK(kernel.tries == 1 && kernel.reads == reads, "no worker made again after the fault: the camera opened %u times, "
	    "read %u times more", kernel.tries, kernel.reads - reads);
	CHECK(stream_stop(stream_back) == 0, "the stream stops");
	device_end();
}

/*
 * What the graph sets the stream's zoom and focus window to, as floating-point numbers it may get wrong: a zoom that is
 * not a number is no zoom, never a NaN in the crop the pictures are made of; a window not a number, or wider than the
 * frame, is a window within the frame (isp_sharpness() takes fractions of it), never a NaN or a negative start.
 */
static void
scenario_floats_from_the_graph(void)
{
	struct stream *s;
	double nan_value = NAN;
	CFNumberRef nan_number = CFNumberCreate(NULL, kCFNumberDoubleType, &nan_value);
	CFNumberRef zoom = NULL;
	double z = 0;

	device_make();
	s = stream_of(stream_back);
	CHECK(stream_set_property(stream_back, CFSTR("ZoomFactor"), nan_number) == 0, "a zoom taken");
	CHECK(stream_copy_property(stream_back, CFSTR("ZoomFactor"), NULL, &zoom) == 0, "the zoom answered");
	CFNumberGetValue(zoom, kCFNumberDoubleType, &z);
	CFRelease(zoom);
	CHECK(z >= 1 && z <= MAX_ZOOM, "a zoom of NaN is no zoom: %g", z);
	CHECK(s->zoom >= 1 && s->zoom <= MAX_ZOOM, "the pictures' zoom: %g", s->zoom);

	static const double windows[][4] = {
		{ NAN, NAN, 200, 200 }, { 100, 100, 5000, 5000 }, { -1e9, 1e9, 3000, 50 }, { INFINITY, -INFINITY, 1e30, 1e30 },
		{ 400, 400, 200, 200 },
	};
	for (size_t i = 0; i < sizeof(windows) / sizeof(windows[0]); i++) {
		const char *names[4] = { "hStart", "vStart", "width", "height" };
		CFMutableDictionaryRef w = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
		CFArrayRef a;

		for (int k = 0; k < 4; k++) {
			CFStringRef name = CFStringCreateWithCString(NULL, names[k], 0);
			CFNumberRef v = CFNumberCreate(NULL, kCFNumberDoubleType, &windows[i][k]);

			CFDictionarySetValue(w, name, v);
			CFRelease(v);
			CFRelease(name);
		}
		a = CFArrayCreate(NULL, (const void **)&w, 1, NULL);
		CHECK(stream_set_property(stream_back, CFSTR("AFWindowParams"), a) == 0, "a window taken");
		CFRelease(a);
		CFRelease(w);
		CHECK(s->af_window[0] >= 0 && s->af_window[1] >= 0 && s->af_window[2] <= 1 && s->af_window[3] <= 1 &&
		    s->af_window[0] < s->af_window[2] && s->af_window[1] < s->af_window[3],
		    "window %zu within the frame: %g %g %g %g", i, s->af_window[0], s->af_window[1], s->af_window[2], s->af_window[3]);
	}
	CHECK(fabsf(s->af_window[0] - 0.4f) < 1e-6f && fabsf(s->af_window[3] - 0.6f) < 1e-6f, "a window within the frame as asked");
	CFRelease(nan_number);
	device_end();
}

/* The second sink never announces a live format. Stop must not be
 * necessary for real PrimaryScaler buffers to pass our tracing shim. */
static unsigned observed, at_sink;
static bool still_active;
static void watch_graph(id g) { if (g) observed++; }
static void receive_preview(id node, SEL sel, void *picture, id input)
{
	(void)sel;
	int locked = pthread_mutex_trylock(&live_lock);
	CHECK(locked == 0, "observer has released its lock before calling the real sink");
	if (!locked) pthread_mutex_unlock(&live_lock);
	CHECK(node == stream_back && input == stream_back && picture && !still_active, "only the preview is live");
	at_sink++;
}
static void primary_given(void *block, CVPixelBufferRef pb, CMTime time)
{
	picture_given(block, pb, time);
	live_source_result(0);
	live_render(stream_back, NULL, pb, stream_back, receive_preview);
}

static void
scenario_live_preview(void)
{
	size_t bytes = HAKIOS_CAMERA_RAW + HAKIOS_CAMERA_PAGE;
	void *p = mmap(NULL, bytes, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "a read-only test frame");
	if (p == MAP_FAILED) return;
	raw_address = ((uintptr_t)p + HAKIOS_CAMERA_PAGE - 1) & ~(uintptr_t)(HAKIOS_CAMERA_PAGE - 1);
	kernel.fault_after = 4;
	device_make();
	handler_block.invoke = primary_given;
	preview_configure(stream_back);
	graph_hooks();
	CHECK(graph_start(stream_back, NULL, NULL) && !observed, "off by default");
	struct live_build b = live_take_build();
	CHECK(!b.reads && b.parsed == -1 && b.connections == -1 && b.metal == -1 && b.queue == -1,
	    "no observation is not an empty list or a failed Metal request");
	live_parsed_result(1, "Preview", 1, 2);
	live_parsed_result(1, "Preview", 1, 1);
	live_metal_result(false, false);
	b = live_take_build();
	CHECK(b.reads == 2 && b.items == 1 && b.connections == 1 && b.metal == 0 && b.queue == -1,
	    "CAM12 parsed primary, no Metal device, no queue request");
	live_parsed_result(1, "Preview", 1, 1);
	live_metal_result(false, true);
	live_metal_result(true, true);
	b = live_take_build();
	CHECK(b.reads == 1 && b.parsed == 1 && b.metal == 1 && b.queue == 1, "device and queue observed");
	live_parsed_result(0, "-", 0, 0);
	b = live_take_build();
	CHECK(b.parsed == 0 && !b.items && !b.connections && b.metal == -1 && b.queue == -1,
	    "next graph cannot inherit a device observation");
	graph_observe = watch_graph;
	CHECK(graph_start(stream_back, NULL, NULL) && observed == 1, "armed before stream start");
	CHECK(stream_start(stream_back) == 0, "live with the StillImage port present and idle");
	CHECK(wait_for(worker_ended, 20000), "three leased frames and the simulated fault");
	CHECK(at_sink == 3 && !stream_of(stream_back)->stills_given && !finished, "preview before graph completion");
	CHECK(stream_stop(stream_back) == 0 && returned == 3 && !loan_token, "all leases returned");
	live_source_result(-99);
	CHECK(live_counts.calls == 4 && live_counts.errors == 1 && live_counts.last == -99 &&
	    live_counts.sink == 3, "source errors are distinct from renders");
	device_end();
	CHECK(!outstanding, "observation kept no pictures");
	munmap(p, bytes);
}

static void
scenario_timing(void)
{
	struct hakios_cpu_mhz_v1 sample = { 0 };
	size_t bytes = sizeof(sample);
	CHECK(sysctlbyname("hw.thermal.unknown", &sample, &bytes, NULL, 0) && !mhz_reads, "reject other keys");
	CHECK(!sysctlbyname("hw.thermal.cpu_mhz_v1", &sample, &bytes, NULL, 0) && bytes == sizeof(sample) &&
	    sample.groups == 3 && sample.limit[0] == 1000 && sample.asked[2] == 3000 && mhz_reads == 1, "clock reply");
	struct preview_window w = { 0 };
	struct preview_sample p = { .paths = ISP_FOUR, .cpu_ns = 1000000, .wall = 5,
	    .mhz = { 3, { 1100, 2200, 2500 }, { 1200, 2400, 3000 } } };
	preview_add(&w, &p, 1, 10, 12);
	p.mhz.limit[0] = 1300;
	p.cpu_ns = 3000000;
	preview_add(&w, &p, 1, 20, 14);
	p.paths = ISP_NEAREST;
	preview_add(&w, &p, 1, 30, 20);
	p.paths = ISP_BILINEAR;
	p.mhz.groups = 0;
	preview_add(&w, &p, 2, 40, 20);
	p.mhz.groups = 5;
	preview_add(&w, &p, 2, 40, 20);
	p.paths = ISP_REFERENCE | ISP_FOUR;
	preview_add(&w, &p, 1.99f, 10, 12);
	p.paths = ISP_SKIPPED;
	preview_add(&w, &p, 1, 10, 12);
	preview_report(&w, 60, 1, "IMX582");
	CHECK(strstr(timing, "end=60 crop=1x path=isp4 n=2 cpu_ms=2.00 wall_ms=5.00 read_ms=15.00 stats_ms=13.00 "
	    "samples=2 limit/asked_MHz g0=1200/1200 g1=2200/2400 g2=2500/3000"), "primary sums and averages: %s", timing);
	CHECK(strstr(timing, "crop=1x path=nearest n=1"), "same zoom and different path");
	CHECK(strstr(timing, "crop=2x path=bilinear n=2") && strstr(timing, "samples=0 limit/asked_MHz unavailable"),
	    "missing clock data keeps timing");
	CHECK(strstr(timing, "crop=other path=mixed n=1") && !strstr(timing, "crop=1x path=mixed"), "partial fallback and zoom");
	timing[0] = 0;
	preview_report(&w, 120, 1, "IMX582");
	CHECK(!timing[0], "no stale data from previous interval");
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "front", scenario_front },
	{ "front_absent", scenario_front_absent },
	{ "reserved", scenario_reserved },
	{ "wide", scenario_wide },
	{ "wide_photo", scenario_wide_photo },
	{ "frames", scenario_frames },
	{ "timing", scenario_timing },
	{ "imx582", scenario_imx582 },
	{ "gpu_card", scenario_gpu_card },
	{ "gpu_video", scenario_gpu_video },
	{ "gpu_video_default", scenario_gpu_video_default },
	{ "gpu_video_word", scenario_gpu_video_word },
	{ "gpu_video_profile", scenario_gpu_video_profile },
	{ "gpu_video_off", scenario_gpu_video_off },
	{ "gpu_profile", scenario_gpu_profile },
	{ "gpu_trace", scenario_gpu_trace },
	{ "gpu_success", scenario_gpu_success },
	{ "gpu_refusal", scenario_gpu_refusal },
	{ "gpu_late", scenario_gpu_late },
	{ "gpu_cadence", scenario_gpu_cadence },
	{ "gpu_timing", scenario_gpu_timing },
	{ "gpu_failure", scenario_gpu_failure },
	{ "photo_trace", scenario_photo_trace },
	{ "photo43", scenario_photo43 },
	{ "live_preview", scenario_live_preview },
	{ "restarts_leave_nothing", scenario_restarts_leave_nothing },
	{ "imx582_reopen", scenario_imx582_reopen },
	{ "fault_is_final", scenario_fault_is_final },
	{ "floats_from_the_graph", scenario_floats_from_the_graph },
};

int
main(int argc, char **argv)
{
	size_t n = sizeof(scenarios) / sizeof(scenarios[0]);

	if (argc < 2) {
		for (size_t i = 0; i < n; i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (size_t i = 0; i < n; i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			printf("camera_device_test %s: %d checks, %d failed\n", argv[1], checks, failures);
			return failures != 0;
		}
	}
	printf("camera_device_test: no scenario %s\n", argv[1]);
	return 2;
}
