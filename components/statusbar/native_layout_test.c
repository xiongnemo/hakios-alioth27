/* cc -std=c11 -Wall -Wextra -Werror native_layout_test.c -o /tmp/statusbar_test */
#include "native_layout.h"
#include <assert.h>
#include <stdio.h>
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
}
