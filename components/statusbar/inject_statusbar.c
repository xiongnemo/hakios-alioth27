/*
 * Move the status bar's leading region past a hole-punch camera at the top left, by the points the
 * board's file gives (screen { } statusbar_leading_shift; nothing is done on a board that gives none).
 * Darwin 27's live status bar uses STUIStatusBarVisualProvider, not UIKit's
 * retained _UIStatusBarVisualProvider classes. Both use leadingCenteringOffset.
 * Keep native layout and apply the offset once across superclass calls.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <CoreGraphics/CGGeometry.h>
#include <fcntl.h>
#include <objc/message.h>
#include <sys/sysctl.h>
#include "native_layout.h"
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "user_boards.h"      /* generated from arch/arm64/boot/dts/NAME/board.dts by tools/boards.py gen */

static const char *const providers[] = {
	"_UIStatusBarVisualProvider_Split", "_UIStatusBarVisualProvider_Split828", "_UIStatusBarVisualProvider_Split1080",
	"_UIStatusBarVisualProvider_Split1080_Wide", "_UIStatusBarVisualProvider_Split1125",
	"_UIStatusBarVisualProvider_Split1170", "_UIStatusBarVisualProvider_Split1170_Wide",
	"_UIStatusBarVisualProvider_Split1242", "_UIStatusBarVisualProvider_Split1284",
	"_UIStatusBarVisualProvider_Split1284_Wide", "_UIStatusBarVisualProvider_FixedSplit",
	"_UIStatusBarVisualProvider_CustomSplit",
	"STUIStatusBarVisualProvider_FixedSplit", "STUIStatusBarVisualProvider_Split1125",
	"STUIStatusBarVisualProvider_Split1080", "STUIStatusBarVisualProvider_Split1080_Wide",
	"STUIStatusBarVisualProvider_Split1170_Wide", "STUIStatusBarVisualProvider_Split828",
	"STUIStatusBarVisualProvider_Split1284_Wide",
};

static __thread int depth;      /* > 0 inside a hooked metric: a call to the superclass's is not shifted again */

/* The points this board's status bar is shifted by: its row of the generated table, by the name the
 * loader put in /chosen/darwin-board. 0 for a board that is not there or asks for none. */
static double
leading_shift(int *alioth)
{
	double points = 0;
	io_registry_entry_t chosen = IORegistryEntryFromPath(MACH_PORT_NULL, "IODeviceTree:/chosen");

	if (chosen) {
		CFTypeRef board = IORegistryEntryCreateCFProperty(chosen, CFSTR("darwin-board"), kCFAllocatorDefault, 0);
		if (board && CFGetTypeID(board) == CFDataGetTypeID()) {
			CFIndex n = CFDataGetLength((CFDataRef)board);
			const UInt8 *p = CFDataGetBytePtr((CFDataRef)board);

			if (n > 0 && p[n - 1] == 0) n--;        /* (the property is a string with its end) */
			for (size_t i = 0; i < sizeof(hakios_user_boards) / sizeof(hakios_user_boards[0]); i++) {
				const char *name = hakios_user_boards[i].name;

				if (strlen(name) == (size_t)n && memcmp(p, name, (size_t)n) == 0) {
					points = hakios_user_boards[i].statusbar_leading_shift;
					*alioth = !strcmp(name, "alioth");
				}
			}
		}
		if (board) CFRelease(board);
		IOObjectRelease(chosen);
	}
	return points;
}

/* Ignore inherited methods: changing one must not hook its superclass twice. */
static Method
own_class_method(Class cls, SEL sel)
{
	Method method = class_getClassMethod(cls, sel);
	Class parent = class_getSuperclass(cls);
	return method && (!parent || method != class_getClassMethod(parent, sel)) ? method : NULL;
}

static int
has_signature(id obj, SEL sel, const char *type)
{
	Method m = obj ? class_getInstanceMethod(object_getClass(obj), sel) : NULL;
	const char *t = m ? method_getTypeEncoding(m) : NULL;
	return t && strcmp(t, type) == 0;
}

static Class
phone_child(Class phone, const char *name)
{
	Class candidate = objc_getClass(name);
	for (Class c = candidate; c; c = class_getSuperclass(c))
		if (c == phone) return candidate;
	return Nil;
}

/* 24B119 normally finds a split provider by native width AND scaled cutout.
 * Our N104 cutout can miss every class at 3x. Observe the phone's result here,
 * before the outer chooser replaces nil with its network/battery-only fallback.
 * Never replace a successful match, including any DynamicSplit variant. */
static int
hook_phone(int mode, const char *name, const char *wide, const char *regular)
{
	Class phone = objc_getClass(name);
	SEL sel = sel_registerName("visualProviderSubclassForScreen:visualProviderInfo:");
	Method m = phone ? own_class_method(phone, sel) : NULL;
	const char *types = m ? method_getTypeEncoding(m) : NULL;
	if (!types || strcmp(types, "#32@0:8@16@24")) return 0;
	Class p1080 = phone_child(phone, wide), p1125 = phone_child(phone, regular);
	if (!p1080 && !p1125) return 0;
	Class (*original)(id, SEL, id, id) = (Class (*)(id, SEL, id, id))method_getImplementation(m);
	__block unsigned logged = 0;
	Class (^choose)(id, id, id) = ^Class(id self, id screen, id info) {
		Class prior = original(self, sel, screen, info);
		if ((Class)self != phone || !screen) return prior;
		SEL embed = sel_registerName("_isEmbeddedScreen"), bounds = sel_registerName("_nativeDisplayBounds");
		SEL scale = sel_registerName("_scale"), native = sel_registerName("_nativeScale");
		SEL area = sel_registerName("_exclusionArea"), rect = sel_registerName("rect");
		const char *rect_type = "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8";
		int valid = (has_signature(screen, embed, "B16@0:8") || has_signature(screen, embed, "c16@0:8")) &&
		    has_signature(screen, bounds, rect_type) && has_signature(screen, scale, "d16@0:8") &&
		    has_signature(screen, native, "d16@0:8");
		int embedded = valid && ((BOOL (*)(id, SEL))objc_msgSend)(screen, embed);
		CGRect box = {0}, cut = {0};
		double s = 0, n = 0;
		if (embedded) {
			box = ((CGRect (*)(id, SEL))objc_msgSend)(screen, bounds);
			s = ((double (*)(id, SEL))objc_msgSend)(screen, scale);
			n = ((double (*)(id, SEL))objc_msgSend)(screen, native);
			id a = has_signature(screen, area, "@16@0:8") ? ((id (*)(id, SEL))objc_msgSend)(screen, area) : nil;
			if (has_signature(a, rect, rect_type)) cut = ((CGRect (*)(id, SEL))objc_msgSend)(a, rect);
		}
		enum statusbar_layout pick = statusbar_layout(mode, embedded, prior != Nil, box.size.width, box.size.height, s, n);
		Class result = (pick == SPLIT_1080_WIDE && p1080) ? p1080 :
		    (pick == SPLIT_1125 && p1125) ? p1125 : prior;
		unsigned flag = !valid ? 1 : !embedded ? 2 : prior ? 4 : result ? 8 : 16;
		if (!(__atomic_fetch_or(&logged, flag, __ATOMIC_RELAXED) & flag)) {
			int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
			if (fd >= 0) {
				dprintf(fd, "status-native: %s[%d] %s mode=%d abi=%d embedded=%d px=%.0fx%.0f scale=%.2f/%.2f cut=%.2fx%.2f prior=%s result=%s\n",
				    getprogname(), getpid(), name, mode, valid, embedded, box.size.width, box.size.height,
				    s, n, cut.size.width, cut.size.height, prior ? class_getName(prior) : "nil",
				    result ? class_getName(result) : "nil");
				close(fd);
			}
		}
		return result;
	};
	IMP hook = imp_implementationWithBlock((id)(void *)choose);
	if (hook) method_setImplementation(m, hook);
	return hook != NULL;
}

static void
native_layout_init(void)
{
	char args[4096];
	size_t size = sizeof(args);
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) || !size || size > sizeof(args) || args[size - 1]) return;
	int mode = statusbar_mode(args);
	if (!mode) return;
	int stui = hook_phone(mode, "STUIStatusBarVisualProvider_Phone",
	    "STUIStatusBarVisualProvider_Split1080_Wide", "STUIStatusBarVisualProvider_Split1125");
	int ui = hook_phone(mode, "_UIStatusBarVisualProvider_Phone",
	    "_UIStatusBarVisualProvider_Split1080_Wide", "_UIStatusBarVisualProvider_Split1125");
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "status-native: %s[%d] mode=%d STUI=%d UIKit=%d\n", getprogname(), getpid(), mode, stui, ui);
		close(fd);
	}
}

__attribute__((constructor))
static void
statusbar26_init(void)
{
	SEL sel = sel_registerName("leadingCenteringOffset");
	int alioth = 0;
	const double shift = leading_shift(&alioth);
	unsigned hooked = 0;

	if (alioth) native_layout_init();
	if (shift <= 0) return;
	for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) {
		Class cls = objc_getClass(providers[i]);
		Method method = cls ? own_class_method(cls, sel) : NULL;
		const char *types = method ? method_getTypeEncoding(method) : NULL;

		if (types == NULL || strcmp(types, "d16@0:8") != 0) continue;
		double (*original)(id, SEL) = (double (*)(id, SEL))method_getImplementation(method);
		double (^shifted)(id) = ^double (id self) {
			depth++;
			double offset = original(self, sel);
			depth--;
			return depth == 0 ? offset + shift : offset;
		};
		method_setImplementation(method, imp_implementationWithBlock((id)(void *)shifted));
		hooked++;
	}
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "hakios: statusbar %s[%d]: leading metric +%.0f pt in %u UIKit/StatusKitUI providers\n",
		    getprogname(), getpid(), shift, hooked);
		close(fd);
	}
}
