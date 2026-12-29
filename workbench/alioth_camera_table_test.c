/* Synthetic RWCTAB02. No firmware, device, kernel or bus operations. */
#include <stdio.h>
#include <string.h>
#include "board/alioth_camera_table.h"

static unsigned checks, failures;
#define CHECK(expr) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "failed at line %u\n", (unsigned)__LINE__); } } while (0)

static _Alignas(4) uint8_t data[8192];

static uint32_t
word(uint32_t at, uint32_t x)
{
	for (unsigned i = 0; i < 4; i++) {
		data[at++] = (uint8_t)(x >> (i * 8));
	}
	return at;
}

static uint32_t
block(uint32_t at, const char *name, unsigned entries)
{
	memcpy(data + at, name, strlen(name));
	return word(at + 8, entries);
}

static uint32_t
reg(uint32_t at, unsigned address, unsigned value)
{
	word(at, address | value << 16);
	word(at + 4, 0x102);
	return word(at + 8, 0);
}

static uint32_t
example(unsigned modes, bool pattern)
{
	static const uint32_t header[] = { 0x20, 2, 2, 0x16, 0x582, 0xffffffff, 0x3210 };
	static const uint32_t mode[] = { 640, 480, 0, 0, 4, 0, 8, 24000000, 800, 500, 30000, 0x2b };
	static const unsigned up[] = { 8, 1, 6, 2, 3, 0, 8 }, down[] = { 8, 0, 3, 2, 6, 1 };
	static const char *const names[] = { "init", "on", "off", "holdon", "holdoff", "tpgon" };
	memset(data, 0, sizeof(data));
	memcpy(data, "RWCTAB02", 8);
	uint32_t pos = 8;
	for (unsigned i = 0; i < 7; i++) {
		pos = word(pos, header[i]);
	}
	pos = word(pos, modes);
	for (unsigned i = 0; i < modes; i++) {
		for (unsigned j = 0; j < 12; j++) {
			pos = word(pos, mode[j]);
		}
	}
	pos = block(pos, "pwrup", 7);
	for (unsigned i = 0; i < 7; i++) {
		word(pos, up[i] | (i == 0 ? 0u : i == 5 ? 19200u : 1u) << 16);
		pos = word(pos + 8, i == 6 ? 2000 : !i || i >= 4 ? 1000 : 0);
	}
	pos = block(pos, "pwrdn", 6);
	for (unsigned i = 0; i < 6; i++) {
		word(pos, down[i]);
		pos = word(pos + 8, i ? 0 : 2000);
	}
	pos = word(pos, modes + 5 + pattern);
	for (unsigned i = 0; i < modes; i++) {
		char name[16];
		snprintf(name, sizeof(name), "res%u", i);
		pos = block(pos, name, 11);
		for (unsigned j = 0; j < 3; j++) {
			pos = reg(pos, 0x112 + j, j == 2 ? 3 : 10);
		}
		for (unsigned j = 0; j < 4; j++) {
			unsigned a = j < 2 ? 0x340 + j * 2 : 0x34c + (j - 2) * 2;
			unsigned v = mode[j < 2 ? 9 - j : j - 2];
			pos = reg(pos, a, v >> 8);
			pos = reg(pos, a + 1, v & 255);
		}
	}
	for (unsigned i = 0; i < 5u + pattern; i++) {
		pos = block(pos, names[i], 1);
		pos = reg(pos, i == 0 || i == 5 ? 0x600 : i < 3 ? 0x100 : 0x104, i & 1);
	}
	return pos;
}

static void
bad(uint32_t n, uint32_t pos, uint32_t value)
{
	uint32_t old = alioth_cam_u32(data + pos);
	word(pos, value);
	CHECK(!alioth_imx582_table_valid(data, n));
	word(pos, old);
}

int
main(void)
{
	uint32_t n = example(1, false);
	CHECK(alioth_imx582_prefix(data, n));
	CHECK(alioth_imx582_table_valid(data, n));
	CHECK(!alioth_imx582_table_valid(NULL, n));
	CHECK(!alioth_imx582_table_valid(data, UINT64_MAX));
	CHECK(!alioth_imx582_table_valid(data, n + 1));
	/* Old prefix alone accepted a partial table. */
	CHECK(alioth_imx582_prefix(data, n - 1));
	for (uint32_t k = 0; k < n; k++) {
		CHECK(!alioth_imx582_table_valid(data, k));
	}
	uint32_t table = 40 + 48 + 12 * (2 + 7 + 6) + 4;
	uint32_t first = table + 12;
	uint32_t init = first + 11 * 12;
	bad(n, 24, 0x355);
	bad(n, 36, UINT32_MAX);
	bad(n, 40, 644);    /* DMA width differs from the registers */
	bad(n, 40 + 32, 801);
	bad(n, 40 + 36, 0);
	bad(n, 40 + 40, 0);
	bad(n, 40 + 44, 0x2c);
	bad(n, 40 + 48 + 12 * 3, 0);    /* wrong supply */
	bad(n, table - 4, UINT32_MAX);
	bad(n, table + 8, UINT32_MAX);
	bad(n, first, 0xc0112);        /* wrong RAW format */
	bad(n, first + 4, 0x10102);   /* operation */
	bad(n, first + 8, 100001);    /* excessive wait */
	bad(n, first + 12, 0xa0112);  /* duplicated, missing a format byte */
	bad(n, init + 12, 0x10100);   /* stream starts during initialisation */
	bad(n, init + 24, 0);         /* missing stream name */
	bad(n, init + 24 + 12, 0x100);
	bad(n, init + 48 + 12, 0x10100);
	bad(n, init + 72 + 12, 0x100);
	bad(n, init + 96 + 12, 0x104 | (1u << 16));
	n = example(16, true);
	CHECK(alioth_imx582_table_valid(data, n));
	memmove(data + 1, data, n);
	CHECK(!alioth_imx582_table_valid(data + 1, n));
	printf("alioth_camera_table_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
