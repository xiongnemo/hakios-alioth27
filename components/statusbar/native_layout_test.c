/* cc -std=c11 -Wall -Wextra -Werror native_layout_test.c -o /tmp/statusbar_test */
#include "scroll_rate.h"
#include <math.h>
#include <assert.h>
#include <stdio.h>
static void
scroll_test(void)
{
	const char *app = "Preferences";
	assert(!scroll_rate_mode("", app));
	assert(!scroll_rate_mode("scroll_rate=2", "SpringBoard"));
	assert(!scroll_rate_mode("scroll_rate=2", NULL));
	assert(!scroll_rate_mode("scroll_rate=2", "Preferences2"));
	assert(!scroll_rate_mode("xscroll_rate=1", app));
	assert(!scroll_rate_mode("scroll_rate=0 scroll_rate=1", app));
	assert(!scroll_rate_mode("scroll_rate=2 scroll_rate=2", app));
	assert(!scroll_rate_mode("scroll_rate=3", app));
	assert(!scroll_rate_mode("scroll_rate=2x", app));
	assert(scroll_rate_mode("statusbar_native=1 scroll_rate=2", app) == 2);
	assert(scroll_rate_mode("scroll_rate=1\tstatusbar_native=2", app) == 1);

	const unsigned why = SCROLL_VFD_REASON;
	const int rates[] = {48, 60, 80};
	for (int i = 0; i < 3; i++) {
		struct scroll_range in = {rates[i], 120, rates[i]}, out = in;
		char code = scroll_code(why, in);
		assert(code == "468"[i]);
		assert(!scroll_request(1, 120, code, &out));
		assert(!scroll_request(0, 120, code, &out));
		assert(!scroll_request(2, 60, code, &out));
		assert(!scroll_request(2, 0, code, &out));
		assert(!scroll_request(2, 120, scroll_code(31, in), &out));
		assert(!memcmp(&out, &in, sizeof(out)));
		assert(scroll_request(2, 120, code, &out));
		assert(out.min == 120 && out.max == 120 && out.preferred == 120);
		assert(!scroll_request(2, 120, scroll_code(why, out), &out));
	}
	struct scroll_range veto[] = {{80,120,120}, {60,60,60}, {48,120,80}, {0,0,0},
	                              {60,119,60}, {60,120,NAN}, {72,120,72}};
	for (size_t i = 0; i < sizeof(veto) / sizeof(veto[0]); i++)
		assert(!scroll_request(2, 120, scroll_code(why, veto[i]), &veto[i]));
	assert(scroll_gap(0, .0083) == 'x');
	assert(scroll_gap(1, 1.0083) == '1');
	assert(scroll_gap(1, 1.0166) == '2');
	assert(scroll_gap(1, 2) == 'x');
	assert(scroll_gap(1, NAN) == 'x');
	puts("scroll rate PASS");
}

int
main(void)
{
	assert(statusbar_mode("") == 0);
	assert(statusbar_mode("statusbar_native=0") == 0);
	assert(statusbar_mode("xstatusbar_native=1") == 0);
	assert(statusbar_mode("a=statusbar_native=1") == 0);
	assert(statusbar_mode("statusbar_native=1x") == 0);
	assert(statusbar_mode("statusbar_native=2 statusbar_native=1") == 0);
	assert(statusbar_mode("statusbar_native=0 statusbar_native=1") == 0);
	assert(statusbar_mode("fbwidth=720 statusbar_native=1\tfbscale=3") == 1);
	assert(statusbar_mode(" statusbar_native=2\n") == 2);
	assert(statusbar_layout(1, 1, 0, 1080, 2400, 3, 3) == SPLIT_1080_WIDE);
	assert(statusbar_layout(1, 1, 0, 1125, 2436, 3, 3) == SPLIT_1125);
	assert(statusbar_layout(1, 1, 0, 828, 1792, 2, 2) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 0, 1080, 2340, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 0, 1125, 2400, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 1, 1080, 2400, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 1, 1125, 2436, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 0, 0, 1080, 2400, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(0, 1, 0, 1080, 2400, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(2, 1, 0, 1080, 2400, 3, 3) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 0, 1080, 2400, 3, 2.88) == KEEP_LAYOUT);
	assert(statusbar_layout(1, 1, 0, 1080, 2400, 2, 3) == KEEP_LAYOUT);
	puts("statusbar native layout PASS");
	scroll_test();
}
