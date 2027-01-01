/* cc -std=c11 -Wall -Wextra -Werror app_motion_test.c -o /tmp/app_motion_test: the five words of app_motion.h in a made-up cache */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_motion.h"
#include "native_layout.h"

#define FIRST 0x1a8740000ULL
#define SIZE  0x40000u

int
main(void)
{
	uint8_t *cache = calloc(1, SIZE);
	uintptr_t slide = (uintptr_t)cache - (uintptr_t)FIRST, start = (uintptr_t)cache;
	uint32_t *w[MOTION_WORDS];

	assert(cache != NULL);
	assert(motion_look(slide, start, SIZE) == MOTION_OTHER_BUILD);
	for (unsigned i = 0; i < MOTION_WORDS; i++) {
		w[i] = (uint32_t *)(cache + (motion_words[i].at - FIRST));
		*w[i] = motion_words[i].was;
	}
	assert(motion_look(slide, start, SIZE) == MOTION_AS_SHIPPED);
	/* one word of another build, or one changed and the others not: nothing is to be touched */
	for (unsigned i = 0; i < MOTION_WORDS; i++) {
		*w[i] ^= 0x20;
		assert(motion_look(slide, start, SIZE) == MOTION_OTHER_BUILD);
		*w[i] = motion_words[i].now;
		assert(motion_look(slide, start, SIZE) == MOTION_OTHER_BUILD);
		*w[i] = motion_words[i].was;
	}
	/* a cache that ends before the last of them, or begins after the first, is not read there */
	assert(motion_look(slide, start, 0x22000) == MOTION_OTHER_BUILD);
	assert(motion_look(slide, start, 0) == MOTION_OTHER_BUILD);
	assert(motion_look(slide, start + 0x10000, SIZE - 0x10000) == MOTION_OTHER_BUILD);
	for (unsigned i = 0; i < MOTION_WORDS; i++) *w[i] = motion_words[i].now;
	assert(motion_look(slide, start, SIZE) == MOTION_DONE);
	/* what the words are: a test of bit 4, 5 or 9 of w0 that jumps forward; what becomes of them goes on, or past both tests */
	for (unsigned i = 0; i < MOTION_WORDS; i++) {
		unsigned bit = motion_words[i].was >> 19 & 31;
		assert((motion_words[i].was & 0xff00001f) == 0x37000000 && (bit == 4 || bit == 5 || bit == 9));
		assert(motion_words[i].now == (i ? 0xd503201f : 0x14000003));
	}
	/* the two intervals made 10 ms: both known words, inside the cache; then nothing, and a load from the same object */
	uint32_t *r0 = (uint32_t *)(cache + (motion_rate_words[0].at - FIRST)), *r1 = (uint32_t *)(cache + (motion_rate_words[1].at - FIRST));
	assert(MOTION_RATE_WORDS == 2 && !motion_rate_look(slide, start, SIZE));
	*r0 = motion_rate_words[0].was;
	assert(!motion_rate_look(slide, start, SIZE));
	*r1 = motion_rate_words[1].was;
	assert(motion_rate_look(slide, start, SIZE) && !motion_rate_look(slide, start, motion_rate_words[1].at - FIRST + 3) && !motion_rate_look(slide, start, 0));
	assert(motion_rate_words[0].now == 0xd503201f && motion_rate_words[1].now == (0xfd400000u | 21 << 5));
	*r0 = motion_rate_words[0].now;
	assert(!motion_rate_look(slide, start, SIZE));
	/* on wherever the phone's sensors are, app_motion=0 takes it away; asked for, also without them */
	assert(motion_wanted("cpus=7 sensors=1 slpi=1") && motion_wanted("sensors=1 app_motion=1") && motion_wanted("app_motion=1"));
	assert(!motion_wanted("sensors=1 app_motion=0") && !motion_wanted("cpus=7") && !motion_wanted(""));
	assert(!motion_wanted("sensors=2") && !motion_wanted("xsensors=1") && !motion_wanted("sensors=10"));
	assert(!motion_wanted("app_motion=1 app_motion=0") && !motion_wanted("sensors=1 app_motion=10"));
	assert(!statusbar_option("app_motion=1 app_motion=0", "app_motion=") && !statusbar_option("app_motion=10", "app_motion="));
	free(cache);
	puts("app_motion: OK");
	return 0;
}