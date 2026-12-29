/*
 * The loader's screenshot (arch/arm64/boot/src/screenshot.c), compiled as it is into a host program with a made-up kernel
 * that shows three surfaces in turn and draws into the one that has just left the panel. What must hold: a picture that
 * moves comes out as one frame.
 *
 *   loader_screenshot_test SCENARIO
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

#include "efi.h"
#include "../drivers/iokit/MiniIOShot.h"

#define WIDTH 270
#define HEIGHT 600
#define STRIDE (WIDTH * 4 + 8)
#define BYTES ((uint64_t)STRIDE * HEIGHT)

struct kernel_live {
	uint64_t magic2, magic3, screen, magic4, screen_seq, screen_geometry, stop;
	struct scan_shot_link shot;
};
#define KERNEL_LIVE_MAGIC2 2
#define KERNEL_LIVE_MAGIC3 3
#define KERNEL_LIVE_MAGIC4 4
static struct kernel_live kernel = { .magic2 = 2, .magic3 = 3, .magic4 = 4 };
static const struct kernel_live *running_live = &kernel;
static struct { uint64_t base; uint32_t width, height, stride; } SCREEN;
static uint64_t shot_width, shot_height, shot_stride;
static const char *staged_data;
static uint64_t staged_len;
static char said[256];
static void print(const char *format, ...) { snprintf(said, sizeof(said), "%s", format); }

static uint64_t dropped, win_base, win_size;
static unsigned answer;
static uint64_t now_us = 5000000;
static uint8_t *surface[3], *firmware;
static int block_next;
static uint64_t frame_us, copy_piece_us = 20, next_flip, flips;

/* the kernel and the GPU as far as the time has come: the next surface shown, the one that left the panel drawn into */
static void
time_passes(uint64_t us)
{
	now_us += us;
	if (kernel.shot.request) {
		/* A delayed answer from the preceding ticket must never win. */
		if (answer == 1) kernel.shot.reply = kernel.shot.request;
		if (answer == 2) kernel.shot.reply = ~kernel.shot.request;
		if (answer == 3) now_us += 1000;
		if (answer == 4) kernel.stop = 1;
		if (answer == 5) {
			if (!dropped) kernel.shot.reply = kernel.shot.request;
			else kernel.shot.reply = ~kernel.shot.request;
		}
	}
	while (frame_us != 0 && now_us >= next_flip) {
		unsigned shown = ++flips % 3, left = (shown + 2) % 3;

		kernel.screen_seq += 2;
		kernel.screen = block_next ? ~0ULL : (uint64_t)(uintptr_t)surface[shown];
		memset(surface[left], (int)(flips + 2) & 0xff, BYTES / 2);      /* (half of it: it is being drawn) */
		memset(surface[shown] + BYTES / 2, (int)flips & 0xff, BYTES / 2);
		next_flip += frame_us;
	}
}
static uint64_t clock_read(void) { time_passes(1); return now_us * 192 / 10; }
#define READ_SYSREG(r) fake_##r
#define fake_CNTFRQ_EL0 19200000ull
#define fake_CNTVCT_EL0 clock_read()
static void
flush_dcache(uint64_t start, uint64_t end)
{
	dropped += end - start;
	time_passes(copy_piece_us);
}

static bool memory_left = true;
static unsigned allocations, given_back;
static efi_status EFIAPI
allocate(int type, int mem_type, uint64_t pages, uint64_t *addr)
{
	CHECK(type == AllocateAnyPages && mem_type == EfiLoaderData);
	if (!memory_left) return (efi_status)1 << 63 | 9;
	allocations++;
	*addr = (uint64_t)(uintptr_t)aligned_alloc(4096, pages << 12);
	return 0;
}
static efi_status EFIAPI
give_back(uint64_t addr, uint64_t pages)
{
	(void)pages;
	given_back++;
	free((void *)(uintptr_t)addr);
	return 0;
}
static efi_boot_services services = { .allocate_pages = allocate, .free_pages = give_back };
static efi_boot_services *BS = &services;

#include "src/screenshot.c"

static void
start(uint64_t us)
{
	for (unsigned i = 0; i < 3; i++) {
		surface[i] = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK(surface[i] != MAP_FAILED && (uint64_t)(uintptr_t)surface[i] >= 0x80000000ull);
		memset(surface[i], (int)i, BYTES);
	}
	firmware = calloc(1, 64 * 64 * 4);
	SCREEN.base = (uint64_t)(uintptr_t)firmware, SCREEN.width = SCREEN.height = 64, SCREEN.stride = 256;
	kernel.screen = (uint64_t)(uintptr_t)surface[0];
	kernel.screen_geometry = WIDTH | HEIGHT << 16 | (uint64_t)STRIDE << 32;
	kernel.screen_seq = 2;
	frame_us = us, next_flip = now_us + us;
}

/* the frame as the host gets it: fetched slowly, while the kernel goes on */
static bool
one_frame(void)
{
	uint8_t first = (uint8_t)staged_data[0];
	bool one = true;

	for (uint64_t i = 0; i < staged_len; i++) {
		if (i % 4096 == 0) time_passes(300);
		one &= (uint8_t)staged_data[i] == first;
	}
	return one;
}

/* 120 pages a second */
static void
moving(void)
{
	start(8333);
	for (unsigned i = 0; i < 10; i++) {
		take_screenshot();
		CHECK(shot_width == WIDTH && shot_height == HEIGHT && shot_stride == STRIDE && staged_len == BYTES);
		CHECK(one_frame());
	}
	CHECK(allocations == 1);
}

/* the same without the copy: what this test must be able to see */
static void
moving_from_the_frame_itself(void)
{
	start(8333);
	memory_left = false;
	take_screenshot();
	CHECK(staged_data == (const char *)(uintptr_t)kernel.screen || flips != 0);
	CHECK(strstr(said, "in pieces") != NULL);
	CHECK(!one_frame());
}

/* nothing moves: no long wait, one copy */
static void
still(void)
{
	start(0);
	uint64_t before = now_us;
	take_screenshot();
	CHECK(now_us - before < 60000 && dropped == BYTES);
	CHECK(one_frame() && staged_data[0] == 0);
}

/* a copy that takes longer than a page stays there: given up after some tries, and said */
static void
too_slow(void)
{
	start(8333);
	copy_piece_us = 2000;
	uint64_t before = now_us;
	take_screenshot();
	CHECK(now_us - before < 600000 && dropped == BYTES * SHOT_TRIES);
	CHECK(strstr(said, "page changes") != NULL && staged_len == BYTES);
}

/* a kernel that does not count its page changes, or none: the frame as it lies */
static void
older_kernel(void)
{
	start(0);
	kernel.magic4 = 0;
	kernel.screen = SCREEN.base + 4096;
	take_screenshot();
	CHECK(staged_data == (const char *)firmware + 4096 && staged_len == 64 * 256 && shot_width == 64 && allocations == 0);
	kernel.screen = 0x1000;
	take_screenshot();
	CHECK(staged_data == (const char *)firmware);
	running_live = NULL;
	take_screenshot();
	CHECK(staged_data == (const char *)firmware && allocations == 0);
}

/* a geometry that cannot be is not believed; a larger frame gets a larger place */
static void
geometry(void)
{
	start(0);
	kernel.screen_geometry = WIDTH | HEIGHT << 16 | (uint64_t)(WIDTH * 2) << 32;
	take_screenshot();
	CHECK(staged_data == (const char *)firmware && shot_width == 64);
	kernel.screen_geometry = WIDTH | (HEIGHT / 2) << 16 | (uint64_t)STRIDE << 32;
	take_screenshot();
	CHECK(allocations == 1 && staged_len == BYTES / 2);
	kernel.screen_geometry = WIDTH | HEIGHT << 16 | (uint64_t)STRIDE << 32;
	take_screenshot();
	CHECK(allocations == 2 && given_back == 1 && staged_len == BYTES);
}

static void
no_linear(void)
{
	start(0);
	staged_data = "old";
	staged_len = 3;
	kernel.screen = ~0ULL;
	CHECK(!take_screenshot() && !staged_data && !staged_len && !allocations && !dropped);
	CHECK(!shot_width && !shot_height && !shot_stride && strstr(said, "UBWC"));
	kernel.screen = (uint64_t)(uintptr_t)surface[0];
	block_next = 1;
	frame_us = 8333;
	next_flip = now_us + 500;
	CHECK(!take_screenshot() && !staged_data && !staged_len && !dropped);
	CHECK(!shot_width && !shot_height && !shot_stride && strstr(said, "UBWC"));
}

static void
gpu_frame(void)
{
	start(0);
	kernel.screen = ~0ULL;
	kernel.shot.magic = SCAN_SHOT_MAGIC;
	uint8_t *ram = aligned_alloc(SCAN_SHOT_PAGE, SCAN_SHOT_ALLOC);
	CHECK(ram && SCAN_SHOT_PAGES == 638 && SCAN_SHOT_ALLOC == 10452992);
	win_base = (uint64_t)(uintptr_t)ram;
	win_size = SCAN_SHOT_ALLOC;
	for (unsigned i = 0; i < SCAN_SHOT_PAGES; ++i) {
		uint8_t *p = ram + (SCAN_SHOT_PAGES - 1 - i) * SCAN_SHOT_PAGE;
		kernel.shot.pages[i] = (uint64_t)(uintptr_t)p;
		memset(p, i & 255, SCAN_SHOT_PAGE);
	}
	answer = 1;
	CHECK(take_screenshot() && !kernel.shot.request && kernel.shot.reply == 1);
	CHECK(staged_len == 10444800 && dropped == staged_len && shot_width == 1080 &&
	    shot_height == 2400 && shot_stride == 4352 && strstr(said, "reason=oem-screenshot"));
	for (unsigned i = 0; i < staged_len; ++i)
		CHECK((uint8_t)staged_data[i] == ((i / SCAN_SHOT_PAGE) & 255));
	/* The returned blob is independent of the worker and of future frames. */
	memset(ram, 88, SCAN_SHOT_ALLOC);
	CHECK(!staged_data[0] && take_screenshot() && kernel.shot.reply == 2 && staged_data[0] == 88);
	for (answer = 2; answer <= 5; ++answer) {
		dropped = 0;
		kernel.stop = 0;
		CHECK(!take_screenshot() && !kernel.shot.request && !staged_data && !staged_len && !shot_width);
		if (answer == 3) CHECK(dropped == 0);
	}
	answer = 1;
	kernel.stop = 0;
	uint64_t last = kernel.shot.pages[SCAN_SHOT_PAGES-1];
	kernel.shot.pages[SCAN_SHOT_PAGES-1] = win_base + win_size;
	CHECK(!take_screenshot() && !staged_data && !staged_len);
	kernel.shot.pages[SCAN_SHOT_PAGES-1] = last + 1;
	CHECK(!take_screenshot() && !staged_data && !staged_len);
	free(ram);
}

static void
gpu_no_room(void)
{
	start(0);
	kernel.screen = ~0ULL;
	kernel.shot.magic = SCAN_SHOT_MAGIC;
	memory_left = false;
	CHECK(!take_screenshot() && !kernel.shot.request && !staged_len && !staged_data);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "moving", moving }, { "moving_from_the_frame_itself", moving_from_the_frame_itself }, { "still", still },
		{ "too_slow", too_slow }, { "older_kernel", older_kernel }, { "geometry", geometry }, { "no_linear", no_linear },
		{ "gpu_frame", gpu_frame }, { "gpu_no_room", gpu_no_room },
	};

	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			printf("%-28s ok\n", argv[1]);
			return 0;
		}
	}
	return argc < 2 ? 0 : 2;
}
