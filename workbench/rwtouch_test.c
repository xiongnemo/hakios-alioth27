/* Exercise the device producer's path code with deterministic time and a sample sink. */
#include <assert.h>
#include <stdio.h>
#include "../userland/userland/src/board/input.h"

static struct {
	unsigned type;
	double x, y;
	uint64_t at;
} samples[128];
static unsigned count;
static uint64_t now, late;

static uint64_t mach_absolute_time(void) { return 1000000; }
static uint64_t elapsed_us(uint64_t start)
{
	assert(start == 1000000);
	return now;
}

static void sleep_until(uint64_t start, uint64_t at)
{
	assert(start == 1000000 && at > now);
	now = at + late;
	late = 0;
}

static void post(uint32_t type, double x, double y)
{
	assert(count < sizeof(samples) / sizeof(samples[0]));
	assert(x >= 0 && x <= 1 && y >= 0 && y <= 1);
	samples[count].type = type;
	samples[count].x = x;
	samples[count].y = y;
	samples[count++].at = now;
}

#include "../userland/userland/src/rwtouch_path.h"

static void verify(unsigned frames, unsigned ms)
{
	assert(count == frames + 1 && now == ms * 1000);
	assert(samples[0].type == HAKIOS_TOUCH_DOWN && samples[0].at == 0);
	for (unsigned i = 1; i < frames; i++) {
		assert(samples[i].type == HAKIOS_TOUCH_MOVE);
		assert(samples[i].at == (i * 1000000 + 60) / 120);
	}
	assert(samples[frames].type == HAKIOS_TOUCH_UP);
}

int main(void)
{
	char *arc[] = {"0.25,0.99@0", "0.30,0.82@100", "0.45,0.72@200", "0.64,0.74@300",
	    "0.80,0.84@400", "0.90,0.93@450", "wait", "0.5", "mark", "end"};
	assert(touch_path(10, arc) == 6);
	verify(54, 450);
	assert(samples[0].x == .25 && samples[0].y == .99);
	assert(samples[24].x == .45 && samples[24].y == .72);
	assert(samples[54].x == .90 && samples[54].y == .93);
	for (unsigned i = 1; i < count; i++) {
		assert(samples[i].x > samples[i-1].x);
		assert(i <= 24 ? samples[i].y < samples[i-1].y : samples[i].y > samples[i-1].y);
	}
	/* The horizontal component keeps moving through the apex. */
	assert(samples[24].x - samples[23].x > .01 && samples[25].x - samples[24].x > .01);

	count = now = 0;
	char *hold[] = {"0.5,0.995@0", "0.5,0.56@250", "0.5,0.56@850"};
	assert(touch_path(3, hold) == 3);
	verify(102, 850);
	for (unsigned i = 30; i < count; i++)
		assert(samples[i].x == .5 && samples[i].y == .56);

	count = now = 0;
	char *bar[] = {"0.8,0.985@0", "0.2,0.985@250"};
	assert(touch_path(2, bar) == 2);
	verify(30, 250);
	for (unsigned i = 1; i < count; i++)
		assert(samples[i].x < samples[i-1].x && samples[i].y == .985);

	count = now = 0;
	late = 18000;
	assert(touch_path(2, bar) == 2);
	assert(count == 29 && samples[2].at == 33333 && now == 250000);
	count = now = 0;
	late = 500000;
	assert(touch_path(2, bar) == 2 && count == 2 && samples[1].type == HAKIOS_TOUCH_UP);

	count = now = 0;
	char *bad[] = {"0.5,0.5@0", "0.1,0.2@10", NULL};
	assert(!touch_path(0, bad) && !touch_path(1, bad) && !touch_path(2, bad + 1));
	char *invalid[] = {"-0.1,0@50", "1,1.01@50", "nan,0@50", "1,nan@50", "0,@50",
	    "@60", "1,0@", "1,0@10", "1,0@1", "1,0@50x", "1,0@60001", "1,0@99999999999999"};
	for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		bad[2] = invalid[i];
		assert(!touch_path(3, bad) && count == 0);
	}
	puts("rwtouch: timed path tests passed");
	return 0;
}
