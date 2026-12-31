/* 24B119 Compass presentation only, opt-in on alioth. Keep CoreMotion
 * subscriptions and authorization checks on the ordinary client path.
 * Do not manufacture CMDeviceMotion, calibration, locations or true north. */
#include "dial.h"

static struct {
	Ivar manager, cm, label;
	struct dial_state wait;
	id reader;
	int trace, shown;
	unsigned lines;
	double start, next;
} dial;

static id
dial_object(id obj, const char *name)
{
	return ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName(name));
}

static void
dial_command(id obj, const char *name)
{
	((void (*)(id, SEL))objc_msgSend)(obj, sel_registerName(name));
}

static void
dial_log(const char *kind, int a, int m, int result)
{
	if (!dial.trace || dial.lines >= 44) return;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "mag: dial %s accel=%d mag=%d result=%d\n", kind, a, m, result);
		close(fd);
	}
	++dial.lines;
}

static void
dial_stop(void)
{
	dial.wait.since = 0;
	if (!dial.reader) return;
	id reader = dial.reader;
	dial.reader = nil;
	dial_command(reader, "stopAccelerometerUpdates");
	dial_command(reader, "stopMagnetometerUpdates");
	dial_command(reader, "release");
	dial_log("stop", 0, 0, 0);
}

static void
dial_inactive(CFNotificationCenterRef center, void *observer, CFStringRef name, const void *object, CFDictionaryRef userInfo)
{
	(void)center; (void)observer; (void)name; (void)object; (void)userInfo;
	if (pthread_main_np()) dial_stop();
}

static double
dial_now(void)
{
	id info = dial_object((id)objc_getClass("NSProcessInfo"), "processInfo");
	return ((double (*)(id, SEL))objc_msgSend)(info, sel_registerName("systemUptime"));
}

/* Only request normal raw updates while the app itself requests magnetic
 * north, is active in the foreground and gets no native motion samples. */
static int
dial_update(id page)
{
	id wrapper = object_getIvar(page, dial.manager);
	if (!wrapper || object_getClass(wrapper) != objc_getClass("CompassMotionManager")) {
		dial_stop();
		return 0;
	}
	id cm = object_getIvar(wrapper, dial.cm);
	id app = dial_object((id)objc_getClass("UIApplication"), "sharedApplication");
	int foreground = app && !((long (*)(id, SEL))objc_msgSend)(app, sel_registerName("applicationState"));
	int active = cm && ((BOOL (*)(id, SEL))objc_msgSend)(cm, sel_registerName("isDeviceMotionActive"));
	unsigned long ref = cm ? ((unsigned long (*)(id, SEL))objc_msgSend)(cm, sel_registerName("attitudeReferenceFrame")) : 0;
	int native = foreground && active && ref == 4 && dial_object(wrapper, "deviceMotion") != nil;
	if (!dial_poll(&dial.wait, foreground, active, ref, native, dial_now())) {
		if (dial.reader) dial_stop();
		return 0;
	}
	if (!dial.reader) {
		dial.start = dial_now();
		dial.reader = dial_object((id)objc_getClass("CMMotionManager"), "new");
		if (!dial.reader) return 0;
		void (*period)(id, SEL, double) = (void (*)(id, SEL, double))objc_msgSend;
		period(dial.reader, sel_registerName("setAccelerometerUpdateInterval:"), .02);
		period(dial.reader, sel_registerName("setMagnetometerUpdateInterval:"), .02);
		dial_command(dial.reader, "startAccelerometerUpdates");
		dial_command(dial.reader, "startMagnetometerUpdates");
		dial.next = 0;
		dial_log("start", 0, 0, 0);
	}
	id a = dial_object(dial.reader, "accelerometerData"), m = dial_object(dial.reader, "magnetometerData");
	double now = dial_now(), angle = 0;
	struct dial_vec gravity = {0};
	int result = -1;
	if (a && m) {
		struct dial_vec (*vec)(id, SEL) = (struct dial_vec (*)(id, SEL))objc_msgSend;
		double (*stamp)(id, SEL) = (double (*)(id, SEL))objc_msgSend;
		SEL ts = sel_registerName("timestamp");
		gravity = vec(a, sel_registerName("acceleration"));
		result = dial_project(gravity, vec(m, sel_registerName("magneticField")),
		    stamp(a, ts), stamp(m, ts), dial.start, now, &angle);
	}
	id label = object_getIvar(page, dial.label);
	SEL text = sel_registerName("setText:");
	if (result == DIAL_OK && !has_signature(label, text, "v24@0:8@16")) result = -2;
	if (dial.trace && now >= dial.next) {
		dial_log("read", a != nil, m != nil, result);
		dial.next = now + 1;
	}
	if (result != DIAL_OK) return 0;
	CFStringRef value = CFStringCreateWithFormat(NULL, NULL, CFSTR("≈%u"), (unsigned)(angle + .5) % 360);
	if (!value) return 0;
	((void (*)(id, SEL, double, BOOL))objc_msgSend)(page, sel_registerName("setCompassToAngle:force:"), angle, !dial.shown);
	((void (*)(id, SEL, struct dial_vec))objc_msgSend)(page, sel_registerName("setCrosshairLevelForData:"), gravity);
	/* The app has a separate degree symbol. Leave its calibration flag
	 * alone, label this magnetic estimate explicitly as approximate. */
	((void (*)(id, SEL, id))objc_msgSend)(label, text, (id)value);
	CFRelease(value);
	return 1;
}

static int
dial_method(Class cls, const char *name, const char *type)
{
	Method m = cls ? class_getInstanceMethod(cls, sel_registerName(name)) : NULL;
	return m && method_getTypeEncoding(m) && !strcmp(method_getTypeEncoding(m), type);
}

static int
dial_install(void)
{
	Class page = objc_getClass("CompassPageViewController"), wrap = objc_getClass("CompassMotionManager");
	Class motion = objc_getClass("CMMotionManager");
	if (!page || !wrap || !motion) return 0;
	const char *required[] = {
		"isDeviceMotionActive", "attitudeReferenceFrame", "setAccelerometerUpdateInterval:",
		"setMagnetometerUpdateInterval:", "startAccelerometerUpdates", "startMagnetometerUpdates",
		"stopAccelerometerUpdates", "stopMagnetometerUpdates", "accelerometerData", "magnetometerData",
	};
	for (unsigned i = 0; i < sizeof(required) / sizeof(required[0]); ++i)
		if (!class_getInstanceMethod(motion, sel_registerName(required[i]))) return 0;
	dial.manager = class_getInstanceVariable(page, "_manager");
	dial.cm = class_getInstanceVariable(wrap, "_CMManager");
	dial.label = class_getInstanceVariable(page, "_degreesLabel");
	if (!dial.manager || !dial.cm || !dial.label || !ivar_getTypeEncoding(dial.manager) ||
	    !ivar_getTypeEncoding(dial.cm) || !ivar_getTypeEncoding(dial.label) || *ivar_getTypeEncoding(dial.manager) != '@' ||
	    *ivar_getTypeEncoding(dial.cm) != '@' || *ivar_getTypeEncoding(dial.label) != '@' ||
	    !dial_method(page, "updateDisplay:", "v24@0:8@16") ||
	    !dial_method(page, "setCompassToAngle:force:", "v28@0:8d16B24") ||
	    !dial_method(page, "setCrosshairLevelForData:", "v40@0:8{?=ddd}16") ||
	    !dial_method(page, "_updateDegreesLabel:", "v20@0:8B16") ||
	    !dial_method(wrap, "stopDeviceMotionUpdates", "v16@0:8") ||
	    !dial_method(wrap, "deviceMotion", "@16@0:8")) return 0;
	SEL update = sel_registerName("updateDisplay:"), stop = sel_registerName("stopDeviceMotionUpdates");
	Method um = class_getInstanceMethod(page, update), sm = class_getInstanceMethod(wrap, stop);
	if (um == class_getInstanceMethod(class_getSuperclass(page), update) ||
	    sm == class_getInstanceMethod(class_getSuperclass(wrap), stop)) return 0;
	void (*paint)(id, SEL, id) = (void (*)(id, SEL, id))method_getImplementation(um);
	void (*end)(id, SEL) = (void (*)(id, SEL))method_getImplementation(sm);
	void (^paint_dial)(id, id) = ^(id self, id link) {
		if (!pthread_main_np()) { paint(self, update, link); return; }
		if (dial_update(self)) { dial.shown = 1; return; }
		paint(self, update, link);
		if (dial.shown) {
			dial.shown = 0;
			((void (*)(id, SEL, BOOL))objc_msgSend)(self, sel_registerName("_updateDegreesLabel:"), 1);
		}
	};
	void (^stop_dial)(id) = ^(id self) {
		if (pthread_main_np()) dial_stop();
		end(self, stop);
	};
	IMP p = imp_implementationWithBlock((id)(void *)paint_dial);
	IMP s = imp_implementationWithBlock((id)(void *)stop_dial);
	if (!p || !s) return 0;
	CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), &dial, dial_inactive,
	    CFSTR("UIApplicationWillResignActiveNotification"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
	method_setImplementation(sm, s);
	method_setImplementation(um, p);
	return 1;
}
