/* The driver's real parser, up/down state machine and DMA slot checks. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board/alioth_camera_steps.h"

static unsigned checks;
#define REQUIRE(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static unsigned live[10], count, fail, stop;
static bool up(unsigned n)
{
	REQUIRE(count < 9 && (!count || live[count - 1] < n));
	live[count++] = n;
	return n != fail;
}
static bool down(unsigned n)
{
	REQUIRE(count && n == live[count - 1]);
	if (stop == n) return false;
	--count;
	return true;
}

static void walk(const char *args, const char *expected)
{
	struct kona_request r;
	REQUIRE(kona_request_parse(args, &r));
	for (unsigned bad = 0; bad <= strlen(expected); ++bad) {
		struct kona_progress progress = {0};
		fail = bad ? expected[bad - 1] - '0' : 0;
		REQUIRE(!count && kona_advance(&progress, &r, up) == !fail);
		REQUIRE(count == (bad ? bad : strlen(expected)));
		for (unsigned k = 0; k < count; ++k) REQUIRE(live[k] == (unsigned)(expected[k] - '0'));
		REQUIRE(!kona_advance(&progress, &r, up));
		REQUIRE(kona_unwind(&progress, &r, down) && !count && !progress.last);
		REQUIRE(kona_unwind(&progress, &r, down) && !count);
	}
	fail = 0;
	for (unsigned at = 0; at < strlen(expected); ++at) {
		struct kona_progress progress = {0};
		stop = expected[at] - '0';
		REQUIRE(kona_advance(&progress, &r, up));
		REQUIRE(!kona_unwind(&progress, &r, down) && progress.quarantine);
		REQUIRE(count == at + 1 && progress.last == stop);
		REQUIRE(!kona_advance(&progress, &r, up));
		stop = 0;
		REQUIRE(kona_unwind(&progress, &r, down) && !count);
		REQUIRE(!kona_advance(&progress, &r, up));
	}
}

int main(void)
{
	static const char *bad[] = { NULL, "", "cam=1", "alioth_cam=1", "alioth_cam_bus=1 cam=1",
	    "alioth_cam=0 cam=1", "alioth_cam=1 cam=0", "alioth_cam=1 cam=6", "alioth_cam=1 cam=4",
	    "alioth_cam=1 cam=1 cam=1", "alioth_cam=1 cam=1 cam=0", "alioth_cam=1 cam=1 cam_step=5",
	    "alioth_cam=1 cam=1 cam_step=0", "alioth_cam=1 cam=2 cam_fake=1", "alioth_cam=1 cam=1 cam_mode=2",
	    "alioth_cam=1 cam=1 cam_fake=2", "alioth_cam=1 cam=1 alioth_cam_bus=1", "alioth_cam=1 cam=2 cam=2x",
	    "alioth_cam=1 cam=3 alioth_cam_nom=1 cam_step=5", "alioth_cam=1 cam=1 alioth_cam_nom=1",
	    "alioth_cam=1 cam=5 cam_fake=1 alioth_cam_nom=1", "alioth_cam=1 cam=5 cam_fake=1 cam_step=1",
	    "alioth_cam=1 cam=5 cam_pattern=1 alioth_cam_nom=1", "alioth_cam=1 cam=1 alioth_cam_plan=1" };
	struct kona_request r;
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) REQUIRE(!kona_request_parse(bad[i], &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 cam_fake=1", &r));
	struct kona_progress p = {0};
	REQUIRE(r.fake && !r.nom && !kona_advance(&p, &r, up) && !count);
	/* the user space's words beside the driver's: the camera starts as without them; any other cam_ word, or a value of two
	 * digits, still refuses (12-31: cam_zoom=2 kept the sensor off) */
	REQUIRE(kona_request_parse("cam_noover=1 alioth_cam=1 cam=5 alioth_cam_nom=1 cam_preview_trace=1 cam_zoom=2 cam_noprimary=0 cam_graph_trace=1 cam_noiris=1", &r) &&
	    r.cam == 5 && r.nom && !r.fake && r.last == K_START);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris=1 cam_zoom=1 cam_isp4=1", &r) &&
	    r.cam == 5 && r.nom && !r.fake && r.last == K_START);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43=1 cam_zoom=1 cam_isp4=1 cam_ae30=2", &r) &&
	    r.cam == 5 && r.nom && !r.fake && r.last == K_START);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=1 cam_43=1 cam_isp4=1", &r) &&
	    r.cam == 5 && r.nom && !r.fake && r.last == K_START);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=0", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=1 cam_photo_jpeg=1", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_jpeg=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_jpeg", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_jpeg=yes", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_jpegx=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_front=1 cam_front=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_front=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 cam_fake=1 cam_front=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1", &r) && !r.front && !r.wide);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=1", &r) && r.wide && !r.front && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=0", &r) && !r.wide);
	REQUIRE(kona_request_parse("alioth_cam=1 cam_wide=1 cam=5 cam_front=1 alioth_cam_nom=1", &r) && r.wide && r.front);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=1 cam_lens=0", &r) && r.wide);
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=1 cam_wide=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_wide=1 cam_lens=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_wide=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 cam_fake=1 cam_wide=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_trace=1 cam_photo_trace=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_trace=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_trace=1 cam_video_trace=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_trace=2", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_avc=1 cam_video_drain=1 cam_video_trace=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_avc=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_avc=1 cam_video_avc=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_avc=2", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_drain=1 cam_video_trace=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_drain=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_drain=1 cam_video_drain=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_video_drain=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=1 cam_photo_trace=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_tracex=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=1 cam_ae30=3", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu_video=1 cam_video_avc=1 cam_video_drain=1 cam_video_trace=1", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu_video=0", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=2 cam_gpu_video=1", &r) && !r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=0 cam_gpu_video=1", &r) && !r.gpu);
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu_video=1 cam_gpu_video=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu_video=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu_try=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_fast=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43=0 cam_43=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_43x=1", &r));
	for (unsigned i = 0; i <= 2; ++i) {
		char line[] = "alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=0";
		line[sizeof(line) - 2] += i;
		REQUIRE(kona_request_parse(line, &r) && r.gpu == (i == 1));
	}
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1", &r) && r.gpu);
	REQUIRE(kona_request_parse("cam_lens=0 cam=5 alioth_cam=1 alioth_cam_nom=1", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 cam_fake=1", &r) && !r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 cam_fake=1 cam_gpu=1", &r) && !r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_lens=1 cam_gpu=1", &r) && !r.gpu);
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=1 cam_gpu=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=3", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_gpu=1 cam_photo_trace=1", &r) && r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_photo_trace=1 cam_gpu=2", &r) && !r.gpu);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=0", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=1 cam_isp4=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=2", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=3", &r) && r.gpu);
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=4", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=3 cam_ae30=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_ae30=2 cam_ae30=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_isp4=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_isp4=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_isp4=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_isp4", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_isp4=1 cam_isp4=1", &r));
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris=0", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris=2", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris=01", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_noiris=0 cam_noiris=1", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom=12", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zoom", &r));
	REQUIRE(!kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_zooms=1", &r));
	REQUIRE(kona_request_parse("foo=3 cam=1\talioth_cam=1 cam_step=3", &r) && r.limit == 3);
	/* another module, for a trial: cam=1, 2 and 4. None named is the main one, and so is 0; its own bars with cam=4 alone */
	REQUIRE(r.lens == 0 && !r.bars);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=1 cam_lens=3 cam_step=2", &r) && r.lens == 3 && r.limit == 2 && r.last == K_SENSOR);
	REQUIRE(kona_request_parse("cam_lens=2 alioth_cam=1 cam=2", &r) && r.lens == 2 && r.last == K_MODE && !r.nom);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_bars=1 cam_lens=1", &r) && r.lens == 1 && r.bars && r.last == K_START);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_lens=1 cam_bars=0 cam_step=2", &r) && !r.bars && r.last == K_DMA);
	REQUIRE(kona_request_parse("alioth_cam=1 cam=5 alioth_cam_nom=1 cam_lens=0 cam_bars=0 cam_zoom=1", &r) && !r.lens && !r.bars && r.cam == 5);
	static const char *const other[] = { "cam=5 alioth_cam_nom=1 cam_lens=1", "cam=3 alioth_cam_nom=1 cam_lens=1", "cam=5 cam_fake=1 cam_lens=1",
	    "cam=1 cam_lens=4", "cam=1 cam_lens=9", "cam=1 cam_lens", "cam=1 cam_lens=", "cam=1 cam_lens=12", "cam=1 cam_lens=x", "cam=1 cam_lens=1 cam_lens=1",
	    "cam=1 cam_lens=0 cam_lens=1", "cam=1 cam_bars=1", "cam=2 cam_bars=1", "cam=3 alioth_cam_nom=1 cam_bars=1",
	    "cam=5 alioth_cam_nom=1 cam_bars=1", "cam=4 alioth_cam_nom=1 cam_bars=2", "cam=4 alioth_cam_nom=1 cam_bars=1 cam_bars=1",
	    "cam=4 alioth_cam_nom=1 cam_bars=1 cam_step=5", "cam=4 cam_bars=1", "cam=4 alioth_cam_nom=1 cam_bar=1", "cam=1 cam_lenses=1" };
	for (unsigned i = 0; i < sizeof(other) / sizeof(*other); ++i) {
		char args[96];
		snprintf(args, sizeof(args), "alioth_cam=1 %s", other[i]);
		REQUIRE(!kona_request_parse(args, &r));
	}
	walk("alioth_cam=1 cam=1 cam_lens=1", "1");
	walk("alioth_cam=1 cam=2 cam_lens=3", "123");
	walk("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_lens=2 cam_bars=1", "123456789");
	walk("alioth_cam=1 cam=1", "1");
	walk("alioth_cam=1 cam=2 cam_step=1", "12");
	walk("alioth_cam=1 cam=2", "123");
	walk("alioth_cam=1 cam=3 alioth_cam_nom=1 cam_step=1", "14");
	walk("alioth_cam=1 cam=3 alioth_cam_nom=1 cam_step=2", "145");
	walk("alioth_cam=1 cam=3 alioth_cam_nom=1 cam_step=3", "1456");
	walk("alioth_cam=1 cam=3 alioth_cam_nom=1 cam_step=4", "14567");
	walk("alioth_cam=1 cam=3 alioth_cam_nom=1", "145679");
	walk("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_step=5", "12345678");
	walk("alioth_cam=1 cam=4 alioth_cam_nom=1", "123456789");
	walk("alioth_cam=1 cam=5 alioth_cam_nom=1", "123456789");
	uint32_t adr;
	const uint64_t a = 0x40000000, bytes = 5008 * 3000;
	const uint64_t slot = ((bytes + 16383) & ~16383ull) + 262144;
	for (unsigned i = 0; i < 3; ++i)
		REQUIRE(kona_slot(a, 3 * slot, slot, 3, i, bytes, &adr) && adr == a + i * slot);
	REQUIRE(!kona_slot(a, 3 * slot, slot, 3, 3, bytes, &adr));
	REQUIRE(!kona_slot(a, 3 * slot, slot, 3, 0, slot + 1, &adr));
	REQUIRE(!kona_slot(a, 3 * slot - 1, slot, 3, 2, bytes, &adr));
	REQUIRE(!kona_slot(a, 3 * slot, slot, 0, 0, bytes, &adr));
	REQUIRE(!kona_slot(a, 3 * slot, slot, 3, 0, 0, &adr));
	REQUIRE(!kona_slot(a+1, 3 * slot, slot, 3, 2, bytes, &adr));
	REQUIRE(!kona_slot(UINT32_MAX - slot + 1, 3 * slot, slot, 3, 1, bytes, &adr));
	REQUIRE(!kona_slot(a, UINT64_MAX, UINT64_MAX - 15, 3, 2, bytes, &adr));
	printf("alioth_camera_steps: %u checks passed\n", checks);
	return 0;
}
