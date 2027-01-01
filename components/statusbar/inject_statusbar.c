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
#include "../../userland/userland/src/heading_stats.h"
#include "scroll_rate.h"
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/vm_prot.h>
#include "rate_policy.h"
#include "app_motion.h"
#include "../../userland/userland/src/motion_pace.h"
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "user_boards.h"      /* generated from arch/arm64/boot/dts/NAME/board.dts by tools/boards.py gen */

#ifndef HAKIOS_RATE_ONLY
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

#endif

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

#ifndef HAKIOS_RATE_ONLY
/* Ignore inherited methods: changing one must not hook its superclass twice. */
static Method
own_class_method(Class cls, SEL sel)
{
	Method method = class_getClassMethod(cls, sel);
	Class parent = class_getSuperclass(cls);
	return method && (!parent || method != class_getClassMethod(parent, sel)) ? method : NULL;
}

#endif

static int
has_signature(id obj, SEL sel, const char *type)
{
	Method m = obj ? class_getInstanceMethod(object_getClass(obj), sel) : NULL;
	const char *t = m ? method_getTypeEncoding(m) : NULL;
	return t && strcmp(t, type) == 0;
}

/* The private policy queries aren't exports and read CFBundle directly.
 * Publish the per-process opt-ins, not altered Info.plist keys or new link
 * preferences. Never turn a request for e.g. 30 fps into a 120 fps request. */
static struct {
	int app, scroll, first, phone, apt, vfd, sdk;
	unsigned applied;
	struct rate_answer min, onPhone, odd, isPhone, supports, effective, restrictHigh, variable;
} rate;

static const uint8_t *
rate_uuid(const struct mach_header_64 *mh, int *sdk)
{
	const uint8_t *uuid = NULL;
	const uint8_t *p = (const uint8_t *)(mh + 1);
	size_t left = mh->sizeofcmds;
	for (uint32_t i = 0; i < mh->ncmds; i++) {
		const struct load_command *lc = (const struct load_command *)p;
		if (left < sizeof(*lc) || lc->cmdsize > left || lc->cmdsize < sizeof(*lc) || (lc->cmdsize & 7)) return NULL;
		if (lc->cmd == LC_UUID && lc->cmdsize == sizeof(struct uuid_command))
			uuid = ((const struct uuid_command *)p)->uuid;
		if (sdk && lc->cmd == LC_BUILD_VERSION && lc->cmdsize >= sizeof(struct build_version_command))
			*sdk = (int)(((const struct build_version_command *)p)->sdk >> 16);
		if (sdk && lc->cmd == LC_VERSION_MIN_IPHONEOS && lc->cmdsize == sizeof(struct version_min_command))
			*sdk = (int)(((const struct version_min_command *)p)->sdk >> 16);
		left -= lc->cmdsize;
		p += lc->cmdsize;
	}
	return uuid;
}

static struct rate_answer
rate_answer_at(const struct mach_header_64 *mh, intptr_t slide, uintptr_t token, uintptr_t byte)
{
	struct rate_answer a = {0};
	if (token % sizeof(dispatch_once_t)) return a;
	/* rate_uuid validated the load-command boundaries. Require the
	 * exact section and a writable mapping for both halves independently. */
	const uint8_t *p = (const uint8_t *)(mh + 1);
	for (uint32_t i = 0; i < mh->ncmds; ++i) {
		const struct load_command *lc = (const struct load_command *)p;
		p += lc->cmdsize;
		if (lc->cmd != LC_SEGMENT_64 || lc->cmdsize < sizeof(struct segment_command_64)) continue;
		const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
		if (!(seg->initprot & VM_PROT_WRITE) ||
		    (strncmp(seg->segname, "__DATA", 16) && strncmp(seg->segname, "__DATA_DIRTY", 16)) ||
		    seg->nsects > (lc->cmdsize - sizeof(*seg)) / sizeof(struct section_64)) continue;
		const struct section_64 *s = (const struct section_64 *)(seg + 1);
		for (uint32_t j = 0; j < seg->nsects; ++j, ++s) {
			if (strncmp(s->sectname, "__bss", 16) || (s->flags & SECTION_TYPE) != S_ZEROFILL ||
			    !rate_contains(seg->vmaddr, seg->vmsize, s->addr, s->size)) continue;
			if (rate_contains(s->addr, s->size, token, sizeof(dispatch_once_t)))
				a.token = (dispatch_once_t *)(token + slide);
			if (rate_contains(s->addr, s->size, byte, 1)) a.byte = (uint8_t *)(byte + slide);
		}
	}
	return a;
}

static int
rate_key(CFDictionaryRef info, CFStringRef name)
{
	CFTypeRef v = info ? CFDictionaryGetValue(info, name) : NULL;
	int n;
	if (!v) return -1;
	if (CFGetTypeID(v) == CFBooleanGetTypeID()) return CFBooleanGetValue(v);
	if (CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, kCFNumberIntType, &n)) return n != 0;
	return -2;
}

static int
rate_preference(void)
{
	return rate_apt(rate_read(rate.odd), rate_read(rate.isPhone), rate_read(rate.supports));
}

static long
rate_maximum(void)
{
	Class screen = objc_getClass("UIScreen");
	SEL main = sel_registerName("mainScreen"), max = sel_registerName("maximumFramesPerSecond");
	id display = has_signature((id)screen, main, "@16@0:8") ? ((id (*)(id, SEL))objc_msgSend)((id)screen, main) : nil;
	return has_signature(display, max, "q16@0:8") ? ((long (*)(id, SEL))objc_msgSend)(display, max) : -1;
}

/* One line on the main queue, after image loading. Observation never calls
 * the private once blocks, which would itself decide the result. */
static void
rate_report(void *unused)
{
	(void)unused;
	long max = rate_maximum();
	CFBundleRef bundle = CFBundleGetMainBundle();
	CFDictionaryRef info = bundle ? CFBundleGetInfoDictionary(bundle) : NULL;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "app-120: %s[%d] mode=%d fixed=%d sdk=%d keys=%d/%d cache=%d/%d->%d/%d disable=%d->%d apt=%d->%d phone=%d supports=%d policy=%d limit=%d vfd=%d->%d applied=%x max=%ld\n",
		    getprogname(), getpid(), rate.app, rate.scroll, rate.sdk,
		    rate_key(info, CFSTR("CADisableMinimumFrameDuration")),
		    rate_key(info, CFSTR("CADisableMinimumFrameDurationOnPhone")),
		    rate.first, rate.phone, rate_read(rate.min), rate_read(rate.onPhone),
		    rate.sdk >= 11 ? 1 : rate.first, rate.sdk >= 11 ? 1 : rate_read(rate.min),
		    rate.apt, rate_preference(), rate_read(rate.isPhone), rate_read(rate.supports),
		    rate_read(rate.effective), rate_read(rate.restrictHigh), rate.vfd,
		    rate_read(rate.variable), rate.applied, max);
		close(fd);
	}
}

static void
rate_start(const char *args)
{
	if (!statusbar_option(args, "app_120=") && !statusbar_option(args, "scroll_fixed=")) return;
	char path[1024];
	uint32_t len = sizeof(path);
	if (_NSGetExecutablePath(path, &len)) return;
	CFBundleRef bundle = CFBundleGetMainBundle();
	CFStringRef name = bundle ? CFBundleGetIdentifier(bundle) : NULL;
	if (!name || !CFStringGetLength(name)) return;
	rate.app = rate_app_mode(args, path, CFStringHasPrefix(name, CFSTR("com.apple.")));
	rate.scroll = rate_scroll_mode(args, path, CFEqual(name, CFSTR("com.apple.springboard")));
	if (!rate.app && !rate.scroll) return;
	/* Both images are dependencies of UIKit applications. Never load a
	 * framework just to change its policy. Unknown layouts stay untouched. */
	for (uint32_t i = 0, count = _dyld_image_count(); i < count; ++i) {
		const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(i);
		if (!mh || mh->magic != MH_MAGIC_64) continue;
		if (!i) (void)rate_uuid(mh, &rate.sdk);
		intptr_t slide = _dyld_get_image_vmaddr_slide(i);
		uintptr_t base = (uintptr_t)mh - slide;
		if (base != RATE_QC_BASE && base != RATE_UI_BASE) continue;
		if (!rate_build(base, rate_uuid(mh, NULL))) continue;
		if (base == RATE_UI_BASE) {
			rate.variable = rate_answer_at(mh, slide, 0x1ede1be10UL, 0x1ede1be00UL);
		} else {
			rate.min = rate_answer_at(mh, slide, 0x1eb03f7f8UL, 0x1eb03f800UL);
			rate.onPhone = rate_answer_at(mh, slide, 0x1edec6748UL, 0x1eb03db30UL);
			rate.odd = rate_answer_at(mh, slide, 0x1edeca128UL, 0x1edec9ef0UL);
			rate.isPhone = rate_answer_at(mh, slide, 0x1edeca168UL, 0x1edeca0b0UL);
			rate.supports = rate_answer_at(mh, slide, 0x1edeca378UL, 0x1edeca1e0UL);
			rate.effective = rate_answer_at(mh, slide, 0x1edec67b8UL, 0x1edec6770UL);
			rate.restrictHigh = rate_answer_at(mh, slide, 0x1edec6788UL, 0x1edec6700UL);
		}
	}
	rate.first = rate_read(rate.min);
	rate.phone = rate_read(rate.onPhone);
	rate.apt = rate_preference();
	rate.vfd = rate_read(rate.variable);
	if (rate.min.token && rate.min.byte && rate.onPhone.token && rate.onPhone.byte) {
		rate.applied = rate_prime(rate.min, rate.app, 1);
		rate.applied |= rate_prime(rate.onPhone, rate.app, 1) << 1;
	}
	/* _UIVariableFrameDurationEnabled is a narrower choice than changing
	 * the process-wide CA_FRAME_RATE_POLICY. Use UIKit's fixed timer path,
	 * including after lift-off. Don't replace a published decision. */
	rate.applied |= rate_prime(rate.variable, rate.scroll, 0) << 2;
	dispatch_async_f(dispatch_get_main_queue(), NULL, rate_report);
}

extern const void *_dyld_get_shared_cache_range(size_t *length);

/* CMDeviceMotion for this application (app_motion.h; app_motion=0 without). Before its own code runs, so before any fusion.
 * Not the home screen: its glass would follow every small movement of the phone, which has a price of its own. */
static void
motion_start(const char *args)
{
	if (!motion_wanted(args) || !strcmp(getprogname(), "SpringBoard")) return;
	size_t length = 0;
	uintptr_t start = (uintptr_t)_dyld_get_shared_cache_range(&length);
	if (!start) return;
	uintptr_t slide = start - 0x180000000UL;
	enum motion_state state = motion_look(slide, start, length);
	unsigned done = 0;
	/* (the rate's words after the five, and only where the hub gives that rate) */
	unsigned words = MOTION_WORDS + (motion_rate_wanted(args) && motion_rate_look(slide, start, length) ? MOTION_RATE_WORDS : 0);
	for (unsigned i = 0; state == MOTION_AS_SHIPPED && i < words; i++) {
		const struct motion_word *word = i < MOTION_WORDS ? &motion_words[i] : &motion_rate_words[i - MOTION_WORDS];
		uint32_t *at = (uint32_t *)((uintptr_t)word->at + slide);
		vm_address_t page = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
		if (vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) break;
		*at = word->now;
		vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
		sys_icache_invalidate(at, 4);
		done++;
	}
	/* (a line for every program only when it was asked for by name) */
	int fd = statusbar_option(args, "app_motion=") == 1 ? open("/dev/console", O_WRONLY | O_NOCTTY) : -1;
	if (fd >= 0) {
		dprintf(fd, "app-motion: %s[%d] state=%d changed=%u of %u\n", getprogname(), getpid(), (int)state, done, words);
		close(fd);
	}
}

#ifdef HAKIOS_RATE_ONLY
/* The small image's @apps list is static. A later installation can use
 * this companion without importing the status bar, HEIC or other changes. */
__attribute__((constructor))
static void
rate_only_init(void)
{
	int alioth = 0;
	(void)leading_shift(&alioth);
	char args[4096];
	size_t size = sizeof(args);
	if (alioth && !sysctlbyname("kern.bootargs", args, &size, NULL, 0) && size && size <= sizeof(args) && !args[size - 1]) {
		motion_start(args);
		rate_start(args);
	}
}
#else
static Class
phone_child(Class phone, const char *name)
{
	Class candidate = objc_getClass(name);
	for (Class c = candidate; c; c = class_getSuperclass(c))
		if (c == phone) return candidate;
	return Nil;
}

struct native_screen {
	CGRect bounds;
	double scale, native;
	int valid, embedded;
};

static struct native_screen
read_screen(id screen)
{
	SEL embed = sel_registerName("_isEmbeddedScreen"), bounds = sel_registerName("_nativeDisplayBounds");
	SEL scale = sel_registerName("_scale"), native = sel_registerName("_nativeScale");
	struct native_screen d = {0};
	d.valid = (has_signature(screen, embed, "B16@0:8") || has_signature(screen, embed, "c16@0:8")) &&
	    has_signature(screen, bounds, "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8") &&
	    has_signature(screen, scale, "d16@0:8") && has_signature(screen, native, "d16@0:8");
	d.embedded = d.valid && ((BOOL (*)(id, SEL))objc_msgSend)(screen, embed);
	if (d.embedded) {
		d.bounds = ((CGRect (*)(id, SEL))objc_msgSend)(screen, bounds);
		d.scale = ((double (*)(id, SEL))objc_msgSend)(screen, scale);
		d.native = ((double (*)(id, SEL))objc_msgSend)(screen, native);
	}
	return d;
}

/* 24B119 FixedSplit applies this metric to the compact trailing constraint.
 * Its class offset is also used for expanded leading geometry: leave that
 * alone. Add only the inherited instance getter to our selected subclass.
 * The compact constraints are built once, before later mode/rotation changes. */
static void
install_trailing(Class wide, double points)
{
	SEL sel = sel_registerName("trailingCenteringEdgeInset");
	SEL reference = sel_registerName("referenceScreenScale");
	SEL bar = sel_registerName("statusBar"), target = sel_registerName("_effectiveTargetScreen");
	Method inherited = class_getInstanceMethod(wide, sel);
	if (!inherited || inherited != class_getInstanceMethod(class_getSuperclass(wide), sel) ||
	    !has_signature((id)wide, reference, "d16@0:8")) return;
	const char *types = method_getTypeEncoding(inherited);
	if (!types || strcmp(types, "d16@0:8")) return;
	double ref = ((double (*)(id, SEL))objc_msgSend)((id)wide, reference);
	double (*original)(id, SEL) = (double (*)(id, SEL))method_getImplementation(inherited);
	__block unsigned logged = 0;
	double (^metric)(id) = ^double(id self) {
		double base = original(self, sel);
		if (object_getClass(self) != wide || !has_signature(self, bar, "@16@0:8")) return base;
		id (*obj)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
		id status = obj(self, bar);
		if (!has_signature(status, target, "@16@0:8")) return base;
		struct native_screen d = read_screen(obj(status, target));
		enum statusbar_layout layout = statusbar_layout(1, d.embedded, 0,
		    d.bounds.size.width, d.bounds.size.height, d.scale, d.native);
		double delta = statusbar_trailing_delta(layout, points, ref);
		if (!delta) return base;
		if (!__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED)) {
			int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
			if (fd >= 0) {
				dprintf(fd, "status-native: %s[%d] trailing=%s shift_pt=%.3f shift_px=%.1f ref=%.2f edge=%.3f->%.3f\n",
				    getprogname(), getpid(), class_getName(wide), points, delta * ref, ref, base, base + delta);
				close(fd);
			}
		}
		return base + delta;
	};
	IMP hook = imp_implementationWithBlock((id)(void *)metric);
	if (hook && !class_addMethod(wide, sel, hook, types)) imp_removeBlock(hook);
}

/* 24B119 normally finds a split provider by native width AND scaled cutout.
 * Our N104 cutout can miss every class at 3x. Observe the phone's result here,
 * before the outer chooser replaces nil with its network/battery-only fallback.
 * Never replace a successful match, including any DynamicSplit variant. */
static int
hook_phone(int mode, double trailing, const char *name, const char *wide, const char *regular)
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
		struct native_screen d = read_screen(screen);
		int valid = d.valid, embedded = d.embedded;
		CGRect box = d.bounds, cut = {0};
		double s = d.scale, n = d.native;
		if (embedded) {
			SEL area = sel_registerName("_exclusionArea"), rect = sel_registerName("rect");
			const char *rect_type = "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8";
			id a = has_signature(screen, area, "@16@0:8") ? ((id (*)(id, SEL))objc_msgSend)(screen, area) : nil;
			if (has_signature(a, rect, rect_type)) cut = ((CGRect (*)(id, SEL))objc_msgSend)(a, rect);
		}
		enum statusbar_layout pick = statusbar_layout(mode, embedded, prior != Nil, box.size.width, box.size.height, s, n);
		Class result = (pick == SPLIT_1080_WIDE && p1080) ? p1080 :
		    (pick == SPLIT_1125 && p1125) ? p1125 : prior;
		if (pick == SPLIT_1080_WIDE && p1080 && trailing > 0) install_trailing(p1080, trailing);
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

/* Observe just UIScrollView's own deceleration callback. No global change to
 * CADisplayLink, the compositor, or the meaning of a completed swap. */
static int
scroll_abi(Class cls, SEL sel, const char *encoding)
{
	Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
	const char *types = m ? method_getTypeEncoding(m) : NULL;
	return types && !strcmp(types, encoding);
}

static int
scroll_link_abi(Class link, SEL reason, SEL target, SEL get, SEL set)
{
	return scroll_abi(link, reason, "I16@0:8") && scroll_abi(link, target, "d16@0:8") &&
	    scroll_abi(link, get, "{CAFrameRateRange=fff}16@0:8") &&
	    scroll_abi(link, set, "v28@0:8{CAFrameRateRange=fff}16");
}

static int
scroll_hook(int mode)
{
	Class view = objc_getClass("UIScrollView"), link = objc_getClass("CADisplayLink");
	Class screen = objc_getClass("UIScreen"), system = objc_getClass("_CASystemDisplayLink");
	SEL tick = sel_registerName("_smoothScrollDisplayLink:");
	SEL reason = sel_registerName("highFrameRateReason"), target = sel_registerName("targetTimestamp");
	SEL get = sel_registerName("preferredFrameRateRange"), set = sel_registerName("setPreferredFrameRateRange:");
	SEL main = sel_registerName("mainScreen"), max = sel_registerName("maximumFramesPerSecond");
	SEL window = sel_registerName("window"), display = sel_registerName("screen");
	mach_timebase_info_data_t tb;
	if (!scroll_abi(view, tick, "v24@0:8@16") || !scroll_abi(view, window, "@16@0:8") ||
	    !scroll_abi(objc_getClass("UIWindow"), display, "@16@0:8") ||
	    !scroll_abi(screen, max, "q16@0:8") || !has_signature((id)screen, main, "@16@0:8") ||
	    !scroll_link_abi(link, reason, target, get, set) || mach_timebase_info(&tb) || !tb.denom) return 0;
	if (!scroll_link_abi(system, reason, target, get, set)) system = Nil;
	Method m = class_getInstanceMethod(view, tick);
	if (m == class_getInstanceMethod(class_getSuperclass(view), tick)) return 0;
	void (*original)(id, SEL, id) = (void (*)(id, SEL, id))method_getImplementation(m);
	/* UIKit calls this on the main thread. Keep no reference to a link or view.
	 * Log eight inputs at a time, with at most 48 records per process. */
	__block struct {
		unsigned count, eligible, applied, kept;
		char in[9], gaps[9];
		double prev;
	} trace = {0};
	void (^observe)(id, id) = ^(id self, id dl) {
		Class actual = object_getClass(dl);
		if (pthread_main_np() && actual && (actual == link || actual == system)) {
			id (*obj)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
			id w = obj(self, window), s = w ? obj(w, display) : nil;
			long hz = s && s == obj((id)screen, main) ? ((long (*)(id, SEL))objc_msgSend)(s, max) : 0;
			unsigned why = ((unsigned (*)(id, SEL))objc_msgSend)(dl, reason);
			struct scroll_range (*read_range)(id, SEL) = (struct scroll_range (*)(id, SEL))objc_msgSend;
			struct scroll_range r = read_range(dl, get), before = r;
			char code = scroll_code(why, r);
			double next = ((double (*)(id, SEL))objc_msgSend)(dl, target);
			int apply = scroll_request(mode, hz, code, &r);
			if (apply) ((void (*)(id, SEL, struct scroll_range))objc_msgSend)(dl, set, r);
			if (trace.count < 384) {
				unsigned i = trace.count++ % 8;
				trace.in[i] = code;
				trace.gaps[i] = scroll_gap(trace.prev, next);
				trace.prev = next;
				trace.eligible += scroll_eligible(hz, code);
				trace.applied += apply;
				trace.kept += apply && scroll_code(why, read_range(dl, get)) == 'a';
				if (i == 7) {
					unsigned long long us = mach_absolute_time() * (double)tb.numer / tb.denom / 1000;
					int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
					if (fd >= 0) {
						dprintf(fd, "scroll-rate: m=%d n=%u us=%llu hz=%ld in=%s dt=%s eligible=%u set=%u kept=%u last=%#x/%.0f,%.0f,%.0f\n",
						    mode, trace.count, us, hz, trace.in, trace.gaps,
						    trace.eligible, trace.applied, trace.kept, why, before.min, before.max, before.preferred);
						close(fd);
					}
					trace.eligible = trace.applied = trace.kept = 0;
				}
			}
		}
		original(self, tick, dl);
	};
	IMP hook = imp_implementationWithBlock((id)(void *)observe);
	if (hook) method_setImplementation(m, hook);
	return hook != NULL;
}

#include "compass_dial.h"

/* Observe only calls Compass already makes. Sample the first result
 * and at most one per second thereafter. No subscriptions or timers. */
static void
heading_report(const char *event, id mgr, unsigned long requested, id sample)
{
	static struct heading_stats stats;
	static double next;
	static unsigned lines;
	if (!pthread_main_np() || lines >= 48) return;
	Class cls = objc_getClass("CMMotionManager");
	double now = CFAbsoluteTimeGetCurrent();
	if (mgr && !requested) {
		if (now < next) { heading_observe(&stats, sample != nil, 0, -1, -1); return; }
		next = now + 1;
	}
	int cal = -1, valid = -1;
	double stamp = 0;
	if (sample) {
		Class sc = object_getClass(sample);
		SEL lev = sel_registerName("magneticFieldCalibrationLevel");
		SEL hd = sel_registerName("heading"), ts = sel_registerName("timestamp");
		Method mc = class_getInstanceMethod(sc, lev);
		const char *type = mc ? method_getTypeEncoding(mc) : NULL;
		if (type && (*type == 'i' || *type == 'I')) cal = ((int (*)(id, SEL))objc_msgSend)(sample, lev) != 0;
		if (type && (*type == 'q' || *type == 'Q')) cal = ((long (*)(id, SEL))objc_msgSend)(sample, lev) != 0;
		if (class_getInstanceMethod(sc, hd)) {
			double value = ((double (*)(id, SEL))objc_msgSend)(sample, hd);
			valid = value >= 0 && value < 360;
		}
		if (class_getInstanceMethod(sc, ts)) stamp = ((double (*)(id, SEL))objc_msgSend)(sample, ts);
	}
	if (mgr && !requested) heading_observe(&stats, sample != nil, stamp, cal, valid);
	unsigned long mask = ((unsigned long (*)(id, SEL))objc_msgSend)((id)cls, sel_registerName("availableAttitudeReferenceFrames"));
	unsigned long ref = ((unsigned long (*)(id, SEL))objc_msgSend)(mgr, sel_registerName("attitudeReferenceFrame"));
	int active = ((BOOL (*)(id, SEL))objc_msgSend)(mgr, sel_registerName("isDeviceMotionActive"));
	double interval = ((double (*)(id, SEL))objc_msgSend)(mgr, sel_registerName("deviceMotionUpdateInterval"));
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "mag: app %s req=%lu mask=%lx ref=%lu active=%d interval_ok=%d calls=%u samples=%u advance=%u cal=%d valid=%d\n",
		    event, requested, mask, ref, active, interval > 0, stats.calls, stats.samples, stats.progress, cal, valid);
		close(fd);
	}
	lines++;
}

static void
heading_install(void)
{
	Class cls = objc_getClass("CMMotionManager");
	SEL get = sel_registerName("deviceMotion"), start = sel_registerName("startDeviceMotionUpdatesUsingReferenceFrame:");
	Method gm = cls ? class_getInstanceMethod(cls, get) : NULL, sm = cls ? class_getInstanceMethod(cls, start) : NULL;
	int model = cls && class_getClassMethod(cls, sel_registerName("availableAttitudeReferenceFrames")) &&
	    class_getInstanceMethod(cls, sel_registerName("attitudeReferenceFrame")) &&
	    class_getInstanceMethod(cls, sel_registerName("isDeviceMotionActive")) &&
	    class_getInstanceMethod(cls, sel_registerName("deviceMotionUpdateInterval"));
	int armed = 0;
	if (model && gm && !strcmp(method_getTypeEncoding(gm), "@16@0:8")) {
		id (*prior)(id, SEL) = (id (*)(id, SEL))method_getImplementation(gm);
		id (^read_motion)(id) = ^id (id self) {
			id sample = prior(self, get);
			heading_report("read", self, 0, sample);
			return sample;
		};
		IMP hook = imp_implementationWithBlock((id)(void *)read_motion);
		if (hook) { method_setImplementation(gm, hook); armed |= 1; }
	}
	if (model && sm && !strcmp(method_getTypeEncoding(sm), "v24@0:8Q16")) {
		void (*prior)(id, SEL, unsigned long) = (void (*)(id, SEL, unsigned long))method_getImplementation(sm);
		void (^start_motion)(id, unsigned long) = ^(id self, unsigned long req) {
			prior(self, start, req);
			heading_report("start", self, req, nil);
		};
		IMP hook = imp_implementationWithBlock((id)(void *)start_motion);
		if (hook) { method_setImplementation(sm, hook); armed |= 2; }
	}
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) { dprintf(fd, "mag: app armed=%d model=%d\n", armed, model); close(fd); }
}

static void
native_layout_init(void)
{
	char args[4096];
	size_t size = sizeof(args);
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) || !size || size > sizeof(args) || args[size - 1]) return;
	if (!strcmp(getprogname(), "Compass") && heading_enabled(args)) heading_install();
	if (!strcmp(getprogname(), "Compass") && dial_enabled(args)) {
		dial.trace = heading_enabled(args);
		int armed = dial_install();
		dial_log("armed", 0, 0, armed);
	}
	motion_start(args);
	rate_start(args);
	int rate = scroll_rate_mode(args, getprogname());
	if (rate) {
		int armed = scroll_hook(rate);
		int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
		if (fd >= 0) {
			dprintf(fd, "scroll-rate: Preferences mode=%d armed=%d\n", rate, armed);
			close(fd);
		}
	}
	int mode = statusbar_mode(args);
	if (!mode) return;
	double trailing = statusbar_trailing(args);
	int stui = hook_phone(mode, trailing, "STUIStatusBarVisualProvider_Phone",
	    "STUIStatusBarVisualProvider_Split1080_Wide", "STUIStatusBarVisualProvider_Split1125");
	int ui = hook_phone(mode, trailing, "_UIStatusBarVisualProvider_Phone",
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

#endif /* HAKIOS_RATE_ONLY */
