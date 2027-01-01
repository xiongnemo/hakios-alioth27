/*
 * Device motion for applications (24B119's shared cache). CoreMotion fuses it inside the application itself:
 * -[CMMotionManager deviceMotion] reads CLDeviceMotion::getLastSample, whose sources enableSensorFusionWithMode makes.
 * Where the capability mask says there is a sensor processor (bits 4 and 5, the gyroscope alone bit 9) it takes the
 * processor's fused report; an iPhone 11's mask says so, this phone has none, and every application got no CMDeviceMotion
 * at all: Compass read nil 5,424 times while accelerometer, gyroscope and magnetometer came at 100 a second. locationd
 * has the same code of its own, put right in components/location/inject_locationd_gnss.c (7); this is CoreMotion's copy,
 * the same five choices: the application processor's fusion, from the raw services the event server has.
 *
 * All five words are compared before any is changed. The mask itself, read in many other places, stays as it is.
 */
#ifndef HAKIOS_APP_MOTION_H
#define HAKIOS_APP_MOTION_H
#include <stdint.h>

static const struct motion_word {
	uint64_t at;            /* in the shared cache, unslid */
	uint32_t was, now;
} motion_words[] = {
	{ 0x1a87623c0ULL, 0x37202960, 0x14000003 },     /* enableSensorFusionWithMode, 6 axes: tbnz w0, #4 -> b past both SPU branches */
	{ 0x1a8762420ULL, 0x37281100, 0xd503201f },     /* 9 axes: tbnz w0, #5 -> nop */
	{ 0x1a876250cULL, 0x374812a0, 0xd503201f },     /* the gyroscope alone: tbnz w0, #9 -> nop */
	{ 0x1a874daf0ULL, 0x374809e0, 0xd503201f },     /* disableSensorFusionWithMode */
	{ 0x1a877a9a4ULL, 0x37480d60, 0xd503201f },     /* getLastSample */
};
#define MOTION_WORDS (sizeof(motion_words) / sizeof(motion_words[0]))

enum motion_state { MOTION_OTHER_BUILD, MOTION_AS_SHIPPED, MOTION_DONE };

/* SLIDE and RANGE: where the cache is mapped here and how long it is. Nothing is read outside it. */
static inline enum motion_state
motion_look(uintptr_t slide, uintptr_t start, size_t length)
{
	unsigned was = 0, now = 0;
	for (unsigned i = 0; i < MOTION_WORDS; i++) {
		uintptr_t at = (uintptr_t)motion_words[i].at + slide;
		if (length < 4 || at < start || at - start > length - 4) return MOTION_OTHER_BUILD;
		uint32_t word = *(const uint32_t *)at;
		was += word == motion_words[i].was;
		now += word == motion_words[i].now;
	}
	return was == MOTION_WORDS ? MOTION_AS_SHIPPED : now == MOTION_WORDS ? MOTION_DONE : MOTION_OTHER_BUILD;
}
#endif