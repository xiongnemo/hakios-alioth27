/* Run the picker's own decoder on synthetic media, or on the two
 * private build outputs and the original 16.5 boot image, read-only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "efi.h"
#include "src/conventions.h"
#include "shared/lp_numbers.h"
#define print(...) ((void)0)
#define CHECK(x) do { ++count; if (!(x)) { ++failed; fprintf(stderr, "line %u: %s\n", __LINE__, #x); } } while (0)
static unsigned count, failed, reads, fail_read;
static uint8_t ufs_buffer[1 << 20], disk[16 * 4096], window[4 * 4096];
static efi_block_io raw;
static efi_block_io *metadata, *userdata, *legacy;
static efi_block_io *partition_named(const char *name)
{
	if (!strcmp(name, "userdata")) return userdata;
	if (!strcmp(name, "metadata")) return metadata;
	return !strcmp(name, "boot_a") ? legacy : NULL;
}
#include "shared/pick_disk.h"
#include "shared/pick.h"
#include "shared/display_defaults.h"

/* Model the controller's W1C done flag, without touching any device. */
static uint32_t regs[128], packets, raised;
static void
pause_test(unsigned us)
{
	if (regs[0x90 / 4] && us == 20) {
		regs[0x90 / 4] = 0;
		CHECK(regs[0x4c / 4] == (packets ? 8u : 4u));
		CHECK(regs[0x17c / 4] == (packets ? 0xaf0051u : 0));
		packets++;
		regs[0x110 / 4] = raised;
	}
	if (us == 1) regs[0x110 / 4] = 0;
}
#define PICK_BARRIER() ((void)0)
#define PICK_PAUSE(us) pause_test(us)
#include "shared/pick_dim.h"

static void
dimming(void)
{
	CHECK(!pick_dim(regs) && !packets);
	regs[0] = 2u << 28; regs[1] = 5; regs[2] = 4;
	CHECK(!pick_dim(regs) && !packets);
	regs[2] = 0;
	regs[0x3c/4] = 13; regs[0x4c/4] = 27; regs[0x84/4] = 11;
	CHECK(!pick_dim(regs) && packets == 1);
	packets = 0; raised = 1;
	CHECK(pick_dim(regs) && packets == 2);
	CHECK(regs[0x3c/4] == 13 && regs[0x4c/4] == 27 && regs[0x84/4] == 11);
}

/* The drawn menu: every word's runs fill its picture exactly, nothing leaves the screen, the chosen card alone is lit,
 * and the bar is as long as the seconds left. */
static uint32_t panel[1080 * 2400];
static unsigned blts, outside;
static void
blt_test(const uint32_t *p, unsigned x, unsigned y, unsigned w, unsigned h)
{
	blts++;
	if (x + w > 1080 || y + h > 2400) { outside++; return; }
	for (unsigned j = 0; j < h; j++) memcpy(&panel[(y + j) * 1080 + x], p + j * w, w * 4);
}
#define PICK_BLT blt_test
#include "shared/pick_draw.h"

#include "shared/pick_splash.h"

static efi_system_table table, *ST = &table;
static efi_boot_services services, *BS = &services;
static unsigned notices, scheduled, closed;
static efi_status
message(efi_text_output *out, const char16 *s)
{
	CHECK(s && s[0] == 13 && s[2] == 'B');
	notices++;
	return 0;
}
static efi_status
event_create(uint32_t type, uint64_t tpl, void (*notify)(void *, void *), void *ctx, void **event)
{
	CHECK(type == 0x80000200 && tpl == 8 && notify && !ctx);
	*event = ST;
	return 0;
}
static efi_status
event_timer(void *event, int kind, uint64_t interval)
{
	CHECK(event == ST && kind == 2 && interval == 100000000);
	scheduled++;
	return 0;
}
static efi_status
event_close(void *event)
{
	CHECK(event == ST);
	closed++;
	return 0;
}
#include "shared/pick_progress.h"

static void
splash(void)
{
	struct pick_art art = { .width = 2, .height = 2, .count = 1, .runs = { 0xf3 } };
	CHECK(pick_art_valid(&art));
	memset(panel, 0, sizeof(panel));
	pick_splash(&art);
	CHECK(!outside && panel[1199 * 1080 + 539] == 0xdadada && panel[1200 * 1080 + 540] == 0xdadada);
	CHECK(!panel[1198 * 1080 + 539] && !panel[1200 * 1080 + 541]);
	art.runs[0]--;
	CHECK(!pick_art_valid(&art));
	art.runs[0] += 2;
	CHECK(!pick_art_valid(&art));
	art.runs[0] = 3;
	CHECK(!pick_art_valid(&art));
	art.count = PICK_ART_LIMIT + 1;
	CHECK(!pick_art_valid(&art));
	art.width = art.height = 65535;
	CHECK(!pick_art_valid(&art));
	/* Missing or broken data selects a built-in neutral caption. */
	memset(panel, 0, sizeof(panel));
	pick_splash(&art);
	unsigned lit = 0;
	for (unsigned i = 0; i < 1080 * 2400; i++) lit += panel[i] != 0;
	CHECK(!outside && lit > 500);
	efi_text_output out = { .output_string = message };
	ST->con_out = &out;
	CHECK(!pick_watch());
	BS->create_event = event_create;
	BS->set_timer = event_timer;
	BS->close_event = event_close;
	CHECK(pick_watch() && scheduled == 1);
	pick_progress();
	CHECK(scheduled == 2 && !notices);
	pick_timeout(ST, NULL);
	pick_timeout(ST, NULL);
	pick_progress();
	CHECK(scheduled == 2 && notices == 1);
	pick_unwatch();
	pick_unwatch();
	CHECK(closed == 1 && pick_watch() && scheduled == 3);
	pick_unwatch();
	pick_timeout(ST, NULL);
	CHECK(closed == 2 && notices == 1);
	ST->con_out = NULL;
}


static void
drawing(void)
{
	static const struct pick_text all[] = { PICK_TEXT_IOS165, PICK_TEXT_IOS27, PICK_TEXT_ANDROID, PICK_TEXT_TITLE, PICK_TEXT_KEYS,
	    PICK_TEXT_LEFT, PICK_TEXT_DIGIT0, PICK_TEXT_DIGIT1, PICK_TEXT_DIGIT2, PICK_TEXT_DIGIT3, PICK_TEXT_DIGIT4, PICK_TEXT_DIGIT5,
	    PICK_TEXT_DIGIT6 };
	for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		unsigned pixels = 0;
		for (uint32_t k = 0; k < all[i].n; k++) pixels += (all[i].runs[k] & 15u) + 1;
		CHECK(pixels == (unsigned)all[i].w * all[i].h && all[i].w <= PICK_CARD_W && all[i].h <= PICK_CARD_H);
	}
	for (unsigned chosen = 0; chosen < PICK_COUNT; chosen++) {
		for (unsigned left = 0; left <= 6; left++) {
			memset(panel, 0, sizeof(panel));
			pick_draw(chosen, left, 6, 1);
			for (unsigned i = 0; i < PICK_COUNT; i++) {
				const uint32_t *row = &panel[(PICK_CARD_Y + i * PICK_CARD_STEP + 1) * 1080];
				CHECK(row[540] == (i == chosen ? 0x3d8fd1u : 0x1b1b1du));
				CHECK(row[PICK_CARD_X - 1] == 0 && panel[(PICK_CARD_Y + i * PICK_CARD_STEP) * 1080 + PICK_CARD_X] == 0);
			}
			unsigned lit = 0;
			for (unsigned x = 0; x < 1080; x++) lit += panel[(PICK_CARD_Y + 3 * PICK_CARD_STEP + 270) * 1080 + x] == 0x2f6f9f;
			CHECK(lit == PICK_CARD_W * left / 6);
		}
	}
	/* the countdown ended by a key: no number, no bar */
	memset(panel, 0xff, sizeof(panel));
	pick_draw(PICK_27, PICK_STAY / 20, 6, 1);
	for (unsigned y = PICK_CARD_Y + 3 * PICK_CARD_STEP + 180; y < PICK_CARD_Y + 3 * PICK_CARD_STEP + 278; y++) {
		unsigned seen = 0;
		for (unsigned x = PICK_CARD_X; x < PICK_CARD_X + PICK_CARD_W; x++) seen += panel[y * 1080 + x] != 0 && panel[y * 1080 + x] != 0xffffffff;
		CHECK(!seen);
	}
	/* a word larger than its room is left out whole */
	uint32_t small[4 * 4] = { 0 };
	pick_write(small, 4, 16, 0, 0, all[0], 0xffffff);
	for (unsigned i = 0; i < 16; i++) CHECK(!small[i]);
	CHECK(blts == (3 * 7 + 1) * 7 && !outside);
}

static efi_status
read_test(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *out)
{
	if (io != &raw || id != 7 || lba >= 16 || bytes > (16 - lba) * 4096 ||
	    bytes % 4096 || ++reads == fail_read) return EFI_ERROR_BIT;
	memcpy(out, disk + lba * 4096, bytes);
	return 0;
}

static void put(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }

/* Real LP structure with a historical System-only record, then Boot.
 * Only the RAM reader may tolerate the former. No real sector data. */
static uint8_t meta[16384];
static efi_status
read_lp(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *out)
{
	if (!io || id || lba || bytes != sizeof(meta)) return EFI_ERROR_BIT;
	memcpy(out, meta, bytes);
	return 0;
}

static void
make_lp(uint8_t *p, unsigned n, uint32_t sys)
{
	uint8_t *h = p + 4096, *t = h + 128;
	memset(p, 0, 8192);
	put(p, LP_GEOMETRY_MAGIC); put(p + 4, 52); put(p + 40, 262144);
	put(p + 44, 1); put(p + 48, 4096); sha256(p, 52, p + 8);
	put(h, LP_HEADER_MAGIC); put(h + 4, 10); put(h + 8, 128);
	unsigned len = n * 76 + 112;
	put(h + 44, len);
	unsigned desc[] = { 0,n,52, n*52,n,24, n*76,1,48, n*76+48,1,64 };
	memcpy(h + 80, desc, sizeof(desc));
	for (unsigned i = 0; i < n; i++) {
		uint8_t *e = t + i * 52, *ex = t + n * 52 + 24 * i;
		strcpy((char *)e, i ? "darwin27boot_gsi" : "darwin27_gsi");
		put(e + 36, 1); put(e + 40, i); put(e + 44, 1);
		put(ex, 16); put(ex + 12, (i ? 400 : sys) * 8);
	}
	put(t + len - 64, 1152); put(t + len - 48, 1000 * 4096);
	strcpy((char *)t + len - 40, "userdata");
	sha256(t, len, h + 48);
	sha256(h, 128, h + 12);
}

static void
maps(void)
{
	efi_block_media m = { .block_size = 4096, .last_block = 3 };
	efi_block_io table = { .media = &m, .read_blocks = read_lp };
	efi_block_media b = { .block_size = 4096, .last_block = 999 };
	efi_block_io data = { .media = &b, .read_blocks = read_test };
	unsigned req = (1u << D27_BOOT) | (1u << D27_SYS);
	make_lp(meta, 1, 200);
	make_lp(meta + 8192, 2, 200);
	CHECK(!d27_scan(&menu_map, &table, &data));
	CHECK(d27_scan_lp(&menu_map, &table, &data, 1) && d27_layout(&menu_map, req));
	CHECK(!d27_valid(&menu_map));
	make_lp(meta, 2, 201);
	CHECK(!d27_scan_lp(&menu_map, &table, &data, 1));
	make_lp(meta, 2, 200);
	CHECK(d27_scan(&menu_map, &table, &data));
	meta[4096 + 48] ^= 1;
	CHECK(!d27_scan_lp(&menu_map, &table, &data, 1));
	make_lp(meta, 2, 400);
	make_lp(meta + 8192, 2, 400);
	CHECK(d27_scan_lp(&menu_map, &table, &data, 1) && !d27_layout(&menu_map, req));
	memset(&menu_map, 0, sizeof(menu_map));
}

static unsigned
entry(uint8_t *p, const char *key, unsigned n)
{
	memcpy(p, key, strlen(key));
	put(p + 16, n);
	return 24 + ((n + 15) & ~15u);
}

static void
pe(uint8_t *p)
{
	memcpy(p, "MZ", 2);
	put(p + 60, 64);
	memcpy(p + 64, "PE\0\0\x64\xaa", 6);
	put(p + 88, 0x20b);
	put(p + 156, 10);
}

static unsigned
inner(uint8_t *p, const char *line)
{
	memset(p, 0, 12288);
	uint8_t *at = p + 8;
	pe(at + 24);
	at += entry(at, "loader.efi", 160);
	put(at + 24, 0xfeedfacf);
	at += entry(at, "kernel", 128);
	memcpy(at + 24 + 32, "NXSB", 4);
	put(at + 24 + 36, 4096);
	put(at + 24 + 40, 2);
	at += entry(at, "ramdisk", 8192);
	memcpy(at + 24, "IDNT", 4);
	put(at + 28, 1);
	put(at + 32, 72);
	at += entry(at, "identity", 72);
	memcpy(at + 24, line, strlen(line) + 1);
	at += entry(at, "cmdline", strlen(line) + 1);
	at += 24;
	put(p, PAYLOAD_MAGIC);
	put(p + 4, at - p - 8);
	return at - p;
}

static const char timed[] = "loader_return_after=180 bootcpu=7";
#define NORMAL "loader_return_after=0 bootcpu=7 ufs=2 dsu_data=darwin27data_gsi"
static void
display_policy(void)
{
	const char *defaults[] = {"bl_auto=1", "alioth_panel=120", "fb_alioth_pool=1", "fb_ubwc=2"};
	const char *empty[4] = {0};
	char line[1024] = NORMAL;
	CHECK(display_defaults(line, sizeof(line), empty) && !strcmp(line, NORMAL));
	CHECK(display_defaults(line, sizeof(line), defaults));
	const char expected[] = NORMAL " bl_auto=1 alioth_panel=120 fb_alioth_pool=1 fb_ubwc=2";
	CHECK(!strcmp(line, expected) && pick_line((const uint8_t *)line, sizeof(expected)) == PICK_DATA);
	CHECK(display_defaults(line, sizeof(line), defaults) && !strcmp(line, expected));
	strcpy(line, NORMAL);
	CHECK(!display_defaults(line, sizeof(expected)-1, defaults) && !strcmp(line, NORMAL));
	CHECK(display_defaults(line, sizeof(expected), defaults) && !strcmp(line, expected));
	for (unsigned i = 0; i < 4; ++i) {
		strcpy(line, "bootcpu=7 loader_return_after=180 ");
		char *eq = strchr(defaults[i], '=');
		strncat(line, defaults[i], eq - defaults[i]);
		strcat(line, "=0");
		CHECK(display_defaults(line, sizeof(line), defaults));
		CHECK(!strstr(line, defaults[i]) && !strstr(line, "fb_vsync_lock") && !strstr(line, "metal_merge"));
		for (unsigned j = 0; j < 4; ++j)
			if (i != j) CHECK(strstr(line, defaults[j]) != NULL);
		CHECK(pick_line((const uint8_t *)line, strlen(line) + 1) == PICK_RAM);
	}
	const char own[] = "bl_auto=0 alioth_panel=2 fb_alioth_pool=0 fb_ubwc=1";
	strcpy(line, own);
	CHECK(display_defaults(line, sizeof(own), defaults) && !strcmp(line, own));
	strcpy(line, "my_bl_auto=1 note=fb_ubwc=0 alioth_panelX=0 fb_hwc=0");
	CHECK(display_defaults(line, sizeof(line), defaults) && strstr(line, " bl_auto=1") &&
	    strstr(line, " fb_ubwc=2") && strstr(line, " alioth_panel=120"));
	strcpy(line, "bl_auto=0\talioth_panel=0 fb_hwc=2");
	CHECK(display_defaults(line, sizeof(line), defaults) && !strstr(line, "fb_ubwc") &&
	    !strstr(line, "bl_auto=1") && !strstr(line, "alioth_panel=120"));
	strcpy(line, "fb_hwc=2 fb_swap_wait=1");
	CHECK(display_defaults(line, sizeof(line), defaults) && !strstr(line, "fb_ubwc") &&
	    !strstr(line, "alioth_panel") && strstr(line, "fb_alioth_pool=1") && strstr(line, "bl_auto=1"));
	strcpy(line, "fb_hwc=1 fb_ubwc=2");
	CHECK(display_defaults(line, sizeof(line), defaults) && !strncmp(line, "fb_hwc=1 fb_ubwc=2 ", 19));
	memset(line, 'x', sizeof(line));
	CHECK(!display_defaults(line, sizeof(line), defaults));
}

static unsigned bundle(uint8_t *p) { return inner(p, timed); }

/* Two independent LP tables on sparse synthetic media. Production
 * selection, including reuse of the XNUP window. No write is permitted. */
enum { CAPACITY = 16000000, VAR_AT = 40000, BOOT_AT = 20000, SIZE48 = 12582912 };
static uint8_t nx[4096], old[8192], slot[16384], outer[24576];
static unsigned writes;
static void
lp_slot(uint8_t *p, int first, unsigned n)
{
	const char *names[] = { "system_gsi", "userdata_gsi", "darwin27_gsi", D27_DATA_NAME, "darwin27boot_gsi" };
	uint32_t starts[] = { 200, 400, 600, VAR_AT, BOOT_AT }, sizes[] = { 100, 100, 100, SIZE48, 16384 };
	make_lp(p, n, 200);
	uint8_t *h = p + 4096, *t = h + 128;
	unsigned len = n * 76 + 112;
	for (unsigned i = 0; i < n; i++) {
		unsigned j = i + first;
		uint8_t *e = t + i * 52, *ex = t + n * 52 + 24 * i;
		memset(e, 0, 36);
		strcpy((char *)e, names[j]);
		put(e + 36, j != 1 && j != 3);
		put(ex, sizes[j] * 8); put(ex + 12, starts[j] * 8);
	}
	uint64_t total = (uint64_t)CAPACITY * 4096;
	memcpy(t + len - 48, &total, 8);
	sha256(t, len, h + 48);
	memset(h + 12, 0, 32);
	sha256(h, 128, h + 12);
}

static efi_status
sparse(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *out)
{
	if (io == legacy && lba == 16384 && bytes == sizeof(old)) memcpy(out, old, bytes);
	else if (io == userdata && lba == VAR_AT && bytes == 4096) memcpy(out, nx, bytes);
	else if (io == userdata && lba >= BOOT_AT && lba < BOOT_AT + 4 &&
	    bytes <= (BOOT_AT + 4 - lba) * 4096) memcpy(out, slot + (lba - BOOT_AT) * 4096, bytes);
	else return EFI_ERROR_BIT;
	return 0;
}

static efi_status
no_flush(efi_block_io *io)
{
	writes++;
	return EFI_ERROR_BIT;
}

static efi_status
no_write(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *buf)
{
	return no_flush(io);
}

static void
make_outer(const char *line, int embed)
{
	memset(slot, 0, sizeof(slot));
	unsigned n = inner(slot + 4096, line);
	memcpy(slot, "HK27RAM1", 8);
	put(slot + 8, 1); put(slot + 12, 4096); put(slot + 16, n);
	sha256(slot + 4096, n, slot + 24);
	memset(outer, 0, sizeof(outer));
	uint8_t *p = outer + 8;
	p += entry(p, "loader.efi", 32);
	pe(p + 24);
	p += entry(p, "ios16.efi", 160);
	strcpy((char *)p + 24, "boot_a 4000000");
	p += entry(p, "bundle", sizeof("boot_a 4000000"));
	if (embed) {
		memcpy(p + 24, slot, 4096 + n);
		p += entry(p, "ios27.ram", 4096 + n);
	}
	put(outer, PAYLOAD_MAGIC); put(outer + 4, p - outer + 16);
}

static void
select_menu(void)
{
	struct pick_image img;
	efi_block_media m = { .block_size = 4096, .last_block = 3 };
	efi_block_media b = { .block_size = 4096, .last_block = CAPACITY - 1, .present = 1, .logical = 1 };
	efi_block_io table = { .media = &m, .read_blocks = read_lp };
	efi_block_io data = { .media = &b, .read_blocks = sparse, .write_blocks = no_write, .flush_blocks = no_flush };
	efi_block_io a = { .media = &b, .read_blocks = sparse };
	metadata = &table; userdata = &data; legacy = &a;
	/* A 16.5 kernel-first prefix. */
	memcpy(old, "HKDBNDL1", 8); put(old + 8, 4096);
	put(old + 4096, PAYLOAD_MAGIC); put(old + 4100, 4000);
	memcpy(old + 4104, "kernel", 7); put(old + 4120, 32); put(old + 4128, 0xfeedfacf);
	lp_slot(meta, 0, 2);
	lp_slot(meta + 8192, 2, 2);
	make_outer(NORMAL, 0);
	CHECK(pick_select(PICK_27, outer, &img));
	CHECK(!pick_select(PICK_ANDROID, NULL, &img));
	CHECK(!pick_select(PICK_16, outer, &img) && img.n == 160);
	make_outer(timed, 1);
	CHECK(!pick_select(PICK_27, outer, &img) && img.mode == PICK_RAM);
	make_outer(timed, 1);
	CHECK(!pick_select(PICK_16, outer, &img) && img.n == 160);
	CHECK(pick_entries(outer, d27_u32(outer+4)+8, PICK_16, &img) && !img.packed);
	make_outer(NORMAL, 1);
	CHECK(pick_select(PICK_27, outer, &img));
	lp_slot(meta + 8192, 2, 3);
	make_outer(NORMAL, 0);
	CHECK(pick_select(PICK_27, outer, &img)); /* blank Data must not be formatted */
	memcpy(nx + 32, "NXSB", 4); put(nx + 36, 4096); put(nx + 40, SIZE48);
	put(nx + 104, 128); put(nx + 112, 1);
	uint64_t s = 0, t = 0, mod = UINT32_MAX;
	for (unsigned i = 8; i < 4096; i += 4) {
		s = (s + d27_u32(nx + i)) % mod;
		t = (t + s) % mod;
	}
	put(nx, mod - (s + t) % mod); put(nx + 4, mod - (s + d27_u32(nx)) % mod);
	make_outer(NORMAL, 0);
	CHECK(!pick_select(PICK_27, outer, &img) && img.mode == PICK_DATA);
	static struct d27_map checked;
	checked = menu_map;
	CHECK(pick_offer_matches(&checked, &menu_map, 7, 7));
	CHECK(!pick_offer_matches(&checked, &menu_map, 7, 8));
	for (unsigned i = 0; i <= D27_BOOT; i++) {
		menu_map.vol[i].span[0].start++;
		CHECK(!pick_offer_matches(&checked, &menu_map, 7, 7));
		menu_map = checked;
		menu_map.vol[i].n = 0;
		CHECK(!d27_valid(&menu_map));
		menu_map = checked;
	}
	for (unsigned i = 0; i < 2; i++) {
		meta[8192*i + 4096 + 48] ^= 1;
		make_outer(NORMAL, 0);
		CHECK(pick_select(PICK_27, outer, &img));
		meta[8192*i + 4096 + 48] ^= 1;
	}
	uint8_t hash[32] = { 0 };
	CHECK(pick_data_check(&table, &data, hash));
	memset(meta, 0, 8192); /* the 16.5 protection table is missing */
	make_outer(NORMAL, 0);
	CHECK(pick_select(PICK_27, outer, &img));
	lp_slot(meta, 0, 2);
	b.read_only = 1;
	CHECK(pick_data_check(&table, &data, NULL));
	b.read_only = 0;
	nx[64] ^= 1;
	CHECK(pick_data_check(&table, &data, NULL));
	CHECK(!writes);
	metadata = userdata = legacy = NULL;
	memset(&menu_map, 0, sizeof(menu_map));
}

static int
file_check(const char *name, int target)
{
	FILE *f = fopen(name, "rb");
	if (!f) return 0;
	uint8_t header[8192], got[32];
	if (target == 16) {
		int ok = !fseek(f, 64 << 20, SEEK_SET) && fread(header, 1, sizeof(header), f) == sizeof(header) &&
		    pick_16_prefix(header, 128 << 20);
		if (!ok || fseek(f, (64 << 20) + 4096, SEEK_SET)) { fclose(f); return 0; }
		unsigned len = dsu_u64(header + 8);
		uint8_t *buf = malloc(len);
		ok = buf && fread(buf, 1, len, f) == len;
		if (ok) {
			sha256(buf, len, got);
			ok = !memcmp(header + 16, got, 32);
		}
		free(buf);
		fclose(f);
		return ok;
	}
	if (fseek(f, 0, SEEK_END)) { fclose(f); return 0; }
	long file = ftell(f);
	rewind(f);
	if (file < 32 || file > (64 << 20)) { fclose(f); return 0; }
	long len = file;
	if (target == 27) {
		if (file != (64 << 20) || fread(header, 1, 4096, f) != 4096 ||
		    memcmp(header, "HK27RAM1", 8) || d27_u32(header + 8) != 1 || d27_u32(header + 12) != 4096 ||
		    dsu_u64(header + 16) > (uint64_t)(file - 4096)) { fclose(f); return 0; }
		len = dsu_u64(header + 16);
	}
	struct pick_image img;
	uint8_t *buf = malloc(len);
	int ok = buf && fread(buf, 1, len, f) == (size_t)len &&
	    pick_entries(buf, len, target == 27 ? PICK_27 : PICK_16, &img);
	if (ok && target == 0 && img.packed) {
		ok = !pick_rehearse(buf, img.packed, img.size, &img);
	}
	if (ok && target == 27) {
		sha256(buf, len, got);
		ok = !memcmp(header + 24, got, 32);
	}
	free(buf);
	fclose(f);
	return ok;
}

int
main(int argc, char **argv)
{
	if (argc == 1) { puts("menu"); return 0; }
	if (argc == 5 && !strcmp(argv[1], "files")) {
		CHECK(file_check(argv[2], 0));
		CHECK(file_check(argv[3], 16));
		CHECK(file_check(argv[4], 27));
		printf("outer, bootpart and 27 file checks %u, failed %u\n", count, failed);
		return !!failed;
	}
	if (argc != 2 || strcmp(argv[1], "menu")) return 2;
	struct pick_menu m = { PICK_ANDROID, PICK_TICKS };
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_27);
	CHECK(pick_step(&m, 1, 0, 13) == PICK_27);
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_16);
	CHECK(pick_step(&m, 1, 0, 0) == PICK_16);
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_ANDROID);
	CHECK(pick_step(&m, 1, 2, 0) == -1 && m.selected == PICK_16);
	/* a key has been pressed: the menu waits a minute, not 6 s */
	int early = 0;
	for (unsigned i = 1; i < PICK_STAY; i++) early |= pick_step(&m, 0, 0, 0) != -1;
	CHECK(!early && pick_step(&m, 0, 0, 0) == PICK_ANDROID && PICK_ERROR_SECONDS == 6 && PICK_STAY == 1200);
	/* nobody there: 6 s */
	m = (struct pick_menu){ PICK_ANDROID, PICK_TICKS };
	for (unsigned i = 1; i < PICK_TICKS; i++) early |= pick_step(&m, 0, 0, 0) != -1;
	CHECK(!early && pick_step(&m, 0, 0, 0) == PICK_ANDROID && PICK_TICKS == 120);
	CHECK(pick_disk() == NULL);
	drawing();
	splash();
	maps();
	select_menu();
	dimming();
	display_policy();
#define LINE(str) pick_line((const uint8_t *)(str), sizeof(str))
	CHECK(LINE("bootcpu=7 loader_return_after=180") == PICK_RAM);
	CHECK(LINE(NORMAL) == PICK_DATA);
	int picture = 0;
#define MODE(str) pick_policy((const uint8_t *)(str), sizeof(str), &picture)
	CHECK(MODE(NORMAL " boot_logo=1") == PICK_DATA && picture);
	CHECK(MODE(NORMAL " boot_logo=0 -v") == PICK_DATA && !picture);
	CHECK(!LINE(NORMAL " boot_logo=1 -v"));
	CHECK(!LINE(NORMAL " boot_logo=1 boot_logo=0"));
	CHECK(!LINE(NORMAL " boot_logo=10"));
	CHECK(pick_window_free(0xf7004000, 0x104000000ULL));
	CHECK(pick_window_free(0x9c9e3400, 0x4000));
	CHECK(pick_window_free(0x90000000, 0xc000000));
	CHECK(!pick_window_free(0x9c9e33ff, 4096));
	CHECK(!pick_window_free(0x90000000, 0xc000001));
	CHECK(!pick_window_free(0xf7004000, UINT64_MAX));
	CHECK(!LINE(NORMAL " -boot_logo=1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=240 boot_logo=1"));
	CHECK(LINE("bootcpu=7 loader_return_after=240 -v") == PICK_RAM);
#undef MODE
	CHECK(!LINE(NORMAL " ufs=2"));
	CHECK(!LINE(NORMAL " dsu_data=darwin27data_gsi"));
	CHECK(!LINE(NORMAL " -dsu_format=49152"));
	CHECK(!LINE(NORMAL " dsu_probe=1"));
	CHECK(!LINE(NORMAL " ufs_write=1"));
	CHECK(!LINE(NORMAL " dsu_verify=0"));
	CHECK(!LINE(NORMAL " var_store=1"));
	CHECK(!LINE(NORMAL " rd=md0"));
	CHECK(!LINE(NORMAL " extra=userdata_gsi"));
	CHECK(!LINE(NORMAL " extra=system_gsi"));
	CHECK(!LINE(NORMAL " note=loader_return_after=1"));
	CHECK(!LINE("loader_return_after=0 bootcpu=7 ufs=2 dsu_data=userdata_gsi"));
	CHECK(!LINE("loader_return_after=0 bootcpu=7 ufs=2 dsu_data=darwin27data_gsi.extra"));
	CHECK(!LINE("loader_return_after=0 -bootcpu=7 ufs=2 dsu_data=darwin27data_gsi"));
	CHECK(!LINE("loader_return_after=180 bootcpu=7 ufs=2 dsu_data=darwin27data_gsi"));
	CHECK(!LINE("bootcpu=7 loader_return_after=0"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 bootcpu=0"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 ufs=2"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 dsu_data=darwin27data_gsi"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 -ufs_write=1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 var_apfs=1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 rd=disk1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180\0 ufs=2"));
	CHECK(!LINE("bootcpu=7"));
	static efi_block_media media = { .block_size = 4096, .media_id = 7, .last_block = 15 };
	raw = (efi_block_io){ .media = &media, .read_blocks = read_test };
	struct d27_volume *v = menu_map.vol + D27_BOOT;
	menu_map.magic = D27_MAGIC;
	menu_map.limit = 16;
	*v = (struct d27_volume){ .n = 3, .blocks = 4, .span = { {4,1}, {12,1}, {8,2} } };
	unsigned req = 1u << D27_BOOT;
	CHECK(d27_layout(&menu_map, req) && !d27_valid(&menu_map));
	CHECK(!d27_layout(&menu_map, req | (1u << D27_SYS)));
	v->span[1].start = 9;
	CHECK(!d27_layout(&menu_map, req));
	v->span[1].start = 12;
	CHECK(!pick_read(&raw, v, 4, 1, window, 0));
	CHECK(!pick_read(&raw, v, 3, 2, window, 0));
	CHECK(!pick_read(&raw, v, 0, 0, window, 0));
	struct pick_image img;
	uint8_t *h = disk + 4 * 4096;
	memcpy(h, "HK27RAM1", 8);
	put(h + 8, 1);
	put(h + 12, 4096);
	unsigned n = bundle(window);
	put(h + 16, n);
	sha256(window, n, h + 24);
	memcpy(disk + 12 * 4096, window, 4096);
	memcpy(disk + 8 * 4096, window + 4096, 8192);
	memset(window, 0xff, sizeof(window));
	CHECK(!pick_27(&raw, v, window, &img) && img.n == 160 && reads == 3);
	CHECK(pick_27(NULL, v, window, &img) != NULL);
	for (unsigned i = 1; i <= 3; i++) {
		reads = 0;
		fail_read = i;
		CHECK(pick_27(&raw, v, window, &img) != NULL);
	}
	fail_read = 0;
	h[24] ^= 1;
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	h[24] ^= 1;
	disk[8 * 4096 + 1] ^= 1;
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	disk[8 * 4096 + 1] ^= 1;
	for (unsigned i = 0; i <= 20; i += 4) {
		h[i] ^= 0x80;
		CHECK(pick_27(&raw, v, window, &img) != NULL);
		h[i] ^= 0x80;
	}
	put(h + 16, 3 * 4096 + 1);
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	n = bundle(window);
	CHECK(!pick_entries(window, n - 1, PICK_27, &img));
	CHECK(!pick_entries(window, n, PICK_16, &img));
	memset(window + 192, 0, 16);
	memcpy(window + 192, "loader.efi", 10);
	CHECK(!pick_entries(window, n, PICK_27, &img));
	bundle(window);
	put(window + 24, UINT32_MAX);
	CHECK(!pick_entries(window, n, PICK_27, &img));
	bundle(window);
	window[32] = 0;
	CHECK(!pick_entries(window, n, PICK_27, &img));
	memset(window, 0, sizeof(window));
	memcpy(window + 32, "NXSB", 4);
	put(window + 36, 4096);
	put(window + 40, 1038765);
	CHECK(pick_nx_blocks(window, 1572864, 4254781440ULL) == 1038765);
	CHECK(!pick_nx_blocks(window, 1038764, 4254781440ULL));
	CHECK(!pick_nx_blocks(window, 1572864, 4254781439ULL));
	put(window + 44, UINT32_MAX);
	CHECK(!pick_nx_blocks(window, 1572864, UINT64_MAX));
	CHECK(!pick_16_prefix(h, 0x4000000));
	printf("K40 menu and disks: %u checks, failed %u\n", count, failed);
	return !!failed;
}
