/* cc -std=c11 -Wall -Wextra -Werror native_layout_test.c -o /tmp/statusbar_test */
#include "../../userland/userland/src/heading_stats.h"
#include "scroll_rate.h"
#include <math.h>
#include <assert.h>
#include <stdio.h>
/* Simulate a competing initializer winning the first publication. */
typedef long dispatch_once_t;
static int rate_compete;
static void
dispatch_once_f(dispatch_once_t *once, void *ctx, void (*run)(void *))
{
	assert(!*once);
	if (!rate_compete) run(ctx);
	*once = -1;
}
#include "rate_policy.h"

static void
app_rate_test(void)
{
	const char *app = "/private/var/containers/Bundle/Application/id/Game.app/Game";
	const char *ext = "/Applications/Example.app/PlugIns/Widget.appex/Widget";
	assert(!rate_app_mode("", app, 0));
	assert(!rate_app_mode("app_120=0", app, 0));
	assert(!rate_app_mode("app_120=1 app_120=2", app, 0));
	assert(!rate_app_mode("app_120=1", app, 1));
	assert(!rate_app_mode("app_120=1", "/Foo.app/bin/helper", 0));
	assert(!rate_app_mode("app_120=1", "/Foo.app/", 0));
	assert(rate_app_mode("app_120=1", app, 0) == 1);
	assert(rate_app_mode("app_120=2", ext, 0) == 2);
	assert(!rate_scroll_mode("app_120=1", app, 0));
	assert(!rate_scroll_mode("scroll_fixed=1 scroll_rate=1", app, 0));
	assert(!rate_scroll_mode("scroll_fixed=1", "/usr/bin/worker", 0));
	assert(rate_scroll_mode("scroll_fixed=1", app, 0) == 1);
	assert(rate_scroll_mode("scroll_fixed=2", "/SpringBoard", 1) == 2);
	assert(rate_apt(1, 1, 1) == 1 && rate_apt(0, -1, -1) == 0 && rate_apt(1, 0, 0) == -1);
	assert(rate_contains(32, 16, 40, 8));
	assert(!rate_contains(32, 16, 41, 8) && !rate_contains(32, 16, UINTPTR_MAX, 8));
	uint8_t qc[] = {0x1f,0xba,0xcb,0x38,0xcb,0xcd,0x39,0xcd,0x8d,0x9a,0xd0,0x64,0x39,0x26,0x54,0xf7};
	assert(rate_build(RATE_QC_BASE, qc) && !rate_build(RATE_UI_BASE, qc));
	qc[15] ^= 1;
	assert(!rate_build(RATE_QC_BASE, qc) && !rate_build(RATE_QC_BASE, NULL));
	dispatch_once_t token = 0;
	uint8_t value = 0;
	struct rate_answer answer = {&token, &value};
	assert(rate_read(answer) == -1 && !rate_prime(answer, 2, 1) && !token && !value);
	assert(!rate_prime((struct rate_answer){&token, NULL}, 1, 1));
	assert(rate_prime(answer, 1, 1) && rate_read(answer) == 1);
	assert(!rate_prime(answer, 1, 0) && rate_read(answer) == 1);
	token = 1;
	assert(!rate_prime(answer, 1, 0) && rate_read(answer) == -1 && value == 1);
	token = 0;
	rate_compete = 1;
	assert(!rate_prime(answer, 1, 0) && rate_read(answer) == 1);
	token = rate_compete = 0;
	assert(rate_prime(answer, 1, 0) && rate_read(answer) == 0);
	puts("app and fixed rate PASS");
}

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

static void
trailing_test(void)
{
	const double pt = statusbar_trailing("statusbar_native=1");
	assert(statusbar_trailing("statusbar_native=1 statusbar_trailing=0") == 0);
	assert(statusbar_trailing("statusbar_trailing=18.25\tstatusbar_native=1") == 18.25);
	assert(statusbar_trailing("statusbar_native=1 statusbar_trailing=32") == 32);
	assert(statusbar_trailing("statusbar_native=1 xstatusbar_trailing=0") == pt);
	assert(statusbar_trailing("statusbar_native=2 statusbar_trailing=18") == 0);
	assert(statusbar_trailing("statusbar_trailing=18") == 0);
	assert(statusbar_trailing("statusbar_native=1 statusbar_trailing=4 statusbar_trailing=7") == 0);
	const char *bad[] = { "", "-2", "32.001", "1.", ".1", "0x10", "nan", "2.3.4", "2.0001", "4pt", "123456789" };
	for (size_t n = 0; n < sizeof(bad)/sizeof(*bad); n++) {
		char cmdline[100];
		snprintf(cmdline, sizeof(cmdline), "statusbar_native=1 statusbar_trailing=%s", bad[n]);
		assert(statusbar_trailing(cmdline) == 0);
	}
	assert(!statusbar_trailing_delta(KEEP_LAYOUT, pt, 2.88));
	assert(!statusbar_trailing_delta(SPLIT_1125, pt, 2.88));
	assert(!statusbar_trailing_delta(SPLIT_1080_WIDE, pt, 3.0));
	assert(!statusbar_trailing_delta(SPLIT_1080_WIDE, NAN, 2.88));
	assert(!statusbar_trailing_delta(statusbar_layout(1, 1, 0, 2400, 1080, 3, 3), pt, 2.88));
	assert(!statusbar_trailing_delta(statusbar_layout(1, 0, 0, 1080, 2400, 3, 3), pt, 2.88));
	const double ref = 2.88;
	double shift = statusbar_trailing_delta(statusbar_layout(1, 1, 0, 1080, 2400, 3, 3), pt, ref);
	assert(fabs(shift * ref - 55) < 1e-8);
	/* FixedSplit builds the region around this centre. Equal and opposite
	 * changes of its two edge insets leave the allotted width unchanged. */
	double region = (58.0/3 + 17 + 82.0/3 + 2 * 19.0/3);
	double before = 1067 / ref - region/2;
	assert(fabs((before - shift + region/2) * ref - 1012) < 1e-8);
	assert(fabs((before - shift - region/2) * ref - (1012 - 219.84)) < 1e-8);
	/* Measured inclusive Wi-Fi + charging battery, plus four bars and a gap.
	 * Reserve another 64 px for an even wider variant in the stress case. */
	int width = 1067 - 918 + 1 + 56 + 19;
	assert(1012 - width - 673 == 114);
	assert(1067 - 32 * 3 - width - 64 - 673 == 9);
	assert(fabs(1080 - (1067 - shift * ref) - 68) < 1e-8);
	puts("statusbar trailing PASS");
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
	trailing_test();
	scroll_test();
	assert(!heading_enabled("") && !heading_enabled("mag_trace=1") && !heading_enabled("slpi_mag=1"));
	assert(!heading_enabled("slpi_mag=1 xmag_trace=1") && !heading_enabled("slpi_mag=1 mag_trace=10"));
	assert(!heading_enabled("slpi_mag=1 mag_trace=1 mag_trace=0"));
	assert(heading_enabled("sensors=1 mag_trace=1\tslpi_mag=1 "));
	struct heading_stats samples = {0};
	heading_observe(&samples, 0, 0, 0, 0);
	heading_observe(&samples, 1, 1, -1, -1);
	heading_observe(&samples, 1, 1, 0, 1);
	heading_observe(&samples, 1, 2, 1, 1);
	assert(samples.calls == 4 && samples.samples == 3 && samples.progress == 2 &&
	    samples.calibrated == 1 && samples.valid == 2);
	struct heading_source source = {0};
	heading_received(&source, 2, 11, 0);
	heading_received(&source, 2, 11, 1);
	heading_received(&source, 2, 10, 9);
	assert(source.seen[2] == 3 && source.advances[2] == 1 && source.positive == 1);
	app_rate_test();
}
