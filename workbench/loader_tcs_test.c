/* APPS RSC at handoff. The model has no write operation. An unexpected
 * read, including the IRQ clear register, immediately fails the test. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static struct platform { const char *name; uint64_t fb_base, watchdog; } board = { "alioth", 0x9c000000, 0x17c10000 };
static struct platform *PLAT = &board;
enum { WDT_SOC = 2 };
static int wdt_armed = WDT_SOC;
static int starts_with(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }

static uint64_t par;
static uint64_t alioth_tcs_translation(void) { return par; }
static const unsigned offsets[] = { 0, 4, 12, 0xd00, 0xd04, 0xd10, 0xd14, 0xd18, 0xd1c, 0xfb0, 0xfb4, 0xfb8, 0xfbc };
static uint32_t values[] = { 0x20000, 0x4010100, 0x800c8104, 1, 0, 0, 0, 1, 0, 0, 0x10000, 1, 0 };
static unsigned reads, changed;

static uint32_t
get_reg(unsigned off)
{
	unsigned i = reads < 3 ? reads : 3 + (reads - 3) % 10;
	assert(i < sizeof(offsets) / sizeof(*offsets) && off == offsets[i] && reads < 23);
	reads++;
	return values[i] ^ (changed == reads ? 1u : 0u);
}

static char lines[512];
static void
print(const char *fmt, ...)
{
	va_list ap;
	char *to = lines + strlen(lines);
	size_t left = sizeof(lines) - strlen(lines);
	va_start(ap, fmt);
	while (*fmt) {
		if (*fmt != '%') {
			assert(left > 1);
			*to++ = *fmt++;
			--left;
			continue;
		}
		++fmt;
		int n;
		if (*fmt == 's') {
			n = snprintf(to, left, "%s", va_arg(ap, const char *));
		} else if (*fmt == 'x') {
			n = snprintf(to, left, "%llx", (unsigned long long)va_arg(ap, uint64_t));
		} else {
			assert(*fmt == 'u');
			n = snprintf(to, left, "%u", va_arg(ap, unsigned));
		}
		assert(n > 0 && (size_t)n < left);
		to += n;
		left -= n;
		fmt++;
	}
	*to = 0;
	va_end(ap);
}
#define ALIOTH_TCS_READ(off) get_reg(off)
#include "src/alioth_tcs.c"

static void
arguments(void)
{
	const char *bad[] = { "", "alias_alioth_tcs=1", "alioth_tcs", "alioth_tcs=", "alioth_tcs=10",
	    "alioth_tcs=1.0", "alioth_tcs=0 alioth_tcs=1", "alioth_tcs=1 alioth_tcs=1", "alioth_tcs=1 alioth_tcs=" };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) assert(!alioth_tcs_wanted(bad[i]));
	const char *opt = "a=1 alioth_tcs=1 other";
	assert(alioth_tcs_wanted(opt));
	assert(alioth_tcs_wanted("alioth_tcs=1"));
	wdt_armed = 1;
	assert(!alioth_tcs_wanted(opt));
	wdt_armed = WDT_SOC;
	board.name = "alioth2";
	assert(!alioth_tcs_wanted(opt));
	board.name = "alioth";
	board.fb_base++;
	assert(!alioth_tcs_wanted(opt));
	board.fb_base--;
	board.watchdog = 0;
	assert(!alioth_tcs_wanted(opt));
	PLAT = NULL;
	assert(!alioth_tcs_wanted(opt) && reads == 0);
}

static void
translation(void)
{
	const uint64_t bad[] = { 1, ALIOTH_DRV2 | 1, 0, ALIOTH_DRV2 + 0x1000, ALIOTH_DRV2 | 1ull << 48,
	    ALIOTH_DRV2 | 0xffull << 56, ALIOTH_DRV2 | 0x44ull << 56, ALIOTH_DRV2 | 1ull << 56 };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
		par = bad[i];
		assert(!alioth_tcs_log("before") && reads == 0);
	}
	for (unsigned i = 0; i < 4; ++i) {
		par = ALIOTH_DRV2 | ((uint64_t)i << 58);
		reads = 0;
		lines[0] = 0;
		assert(alioth_tcs_log("before") && reads == 23);
		assert(strstr(lines, "stable=1 valid=1") && strstr(lines, "active=1 wait=0 control=10000 status=1 cmd_en=0"));
	}
}

static void
geometry(void)
{
	par = ALIOTH_DRV2;
	for (unsigned i = 0; i < 3; i++) {
		reads = 0;
		changed = 1 + i;
		assert(!alioth_tcs_log("before") && reads == changed);
	}
}

static void
samples(void)
{
	par = ALIOTH_DRV2;
	for (unsigned i = 3; i < 13; i++) {
		reads = 0;
		lines[0] = 0;
		changed = i + 1;
		assert(alioth_tcs_log("after") && reads == 23 && strstr(lines, "stable=0 valid=1"));
		changed = 0;
		uint32_t saved = values[i];
		values[i] = ~0u;
		reads = 0;
		lines[0] = 0;
		assert(!alioth_tcs_log("after") && reads == 23 && strstr(lines, "stable=1 valid=0"));
		values[i] = saved;
	}
	values[4] = 1;
	values[5] = values[8] = 3;
	values[6] = 0x1010000;
	values[7] = 0;
	lines[0] = 0;
	reads = 0;
	assert(alioth_tcs_log("after") && reads == 23);
	assert(strstr(lines, "irq_status=1") && strstr(lines, "active=0 wait=3 control=1010000 status=0 cmd_en=3"));
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("arguments translation geometry samples");
	} else if (!strcmp(argv[1], "arguments")) arguments();
	else if (!strcmp(argv[1], "translation")) translation();
	else if (!strcmp(argv[1], "geometry")) geometry();
	else if (!strcmp(argv[1], "samples")) samples();
	else return 2;
	return 0;
}
