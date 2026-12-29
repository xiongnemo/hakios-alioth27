/* Private surf_snapshot positive control. Only synthetic pages. No GPU
 * submits. Close the client (and both handles) before releasing the surfaces. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <string.h>
#include "../../userland/userland/src/board/drawable.h"

enum { SIDE = 64, ROW = 4 * SIDE, BYTES = ROW * SIDE, TAKE = 0x7e };
static unsigned char pixels[BYTES] __attribute__((aligned(16384)));

static IOSurfaceRef
make_surface(bool client)
{
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!props) return NULL;
	const CFStringRef keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
	    kIOSurfaceBytesPerRow, kIOSurfaceAllocSize, kIOSurfacePixelFormat, CFSTR("IOSurfaceAddress")};
	const int64_t values[] = {SIDE, SIDE, 4, ROW, BYTES, 0x42475241, (int64_t)(uintptr_t)pixels};
	const unsigned count = sizeof(values) / sizeof(values[0]);
	for (unsigned i = 0; i < (client ? count : count - 1); ++i) {
		CFNumberRef n = CFNumberCreate(NULL, kCFNumberSInt64Type, &values[i]);
		if (!n) {
			CFRelease(props);
			return NULL;
		}
		CFDictionarySetValue(props, keys[i], n);
		CFRelease(n);
	}
	IOSurfaceRef s = IOSurfaceCreate(props);
	CFRelease(props);
	return s;
}

static bool
take(io_connect_t connection, IOSurfaceRef s, uint32_t *handle)
{
	if (!s || !IOSurfaceGetID(s)) return false;
	for (unsigned i = 0; i < 3; ++i) {
		struct rwd_surface in = {.surface = IOSurfaceGetID(s), .handle = i ? 0 : RWD_DESCRIBE};
		struct rwd_surface out = {0};
		size_t n = sizeof(out);
		if (IOConnectCallStructMethod(connection, TAKE, &in, sizeof(in), &out, &n) ||
		    n != sizeof(out) || out.surface != in.surface || out.width != SIDE || out.height != SIDE ||
		    out.rowBytes != ROW || out.size < BYTES || (i == 0 ? out.handle != 0 : out.handle == 0))
			return false;
		if (i == 1) *handle = out.handle;
		if (i == 2 && out.handle != *handle) return false;
	}
	return true;
}

int
main(void)
{
	io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching("HakiosGPU"));
	io_connect_t connection = IO_OBJECT_NULL;
	if (service) {
		if (IOServiceOpen(service, mach_task_self(), 0, &connection) != KERN_SUCCESS)
			connection = IO_OBJECT_NULL;
		IOObjectRelease(service);
	}
	if (!connection) {
		printf("surf-snap: probe no service\n");
		return 1;
	}
	memset(pixels, 0xa5, sizeof(pixels));
	IOSurfaceRef plain = make_surface(false);
	IOSurfaceRef client = make_surface(true);
	uint32_t a = 0, b = 0;
	bool normal = take(connection, plain, &a);
	bool wrapped = take(connection, client, &b);
	bool own = client && IOSurfaceGetBaseAddress(client) == pixels;
	bool ok = normal && wrapped && own && a != b;
	printf("surf-snap: probe normal=%d client=%d original=%d distinct=%d bytes=%u ok=%d!\n",
	    normal, wrapped, own, a && b && a != b, BYTES, ok);
	IOServiceClose(connection);
	if (client) CFRelease(client);
	if (plain) CFRelease(plain);
	return !ok;
}
