/* K40 boot menu. No storage writers or XNU handoff code.
 * Each child is a normal UEFI application with its own handoff. */
#include "efi.h"
#include "src/conventions.h"
#include "src/base.c"
#include "shared/gpt_name.h"
#include "src/partition_named.c"
#include "shared/lp_numbers.h"

static uint8_t ufs_buffer[1024 * 1024] __attribute__((aligned(4096)));

static int showing_picture;

static void
print(const char *s)
{
	if (showing_picture) return;
	while (*s) {
		char16 c[] = { (char16)*s++, 0, 0 };
		if (c[0] == '\n') {
			c[0] = '\r';
			c[1] = '\n';
		}
		ST->con_out->output_string(ST->con_out, c);
	}
}

_Static_assert(PAYLOAD_BASE >= 0x9c9e3400ULL || PAYLOAD_BASE + PAYLOAD_MAX_SIZE <= 0x9c000000ULL,
    "the payload must not overwrite the K40 boot framebuffer");
#include "shared/pick_progress.h"
#include "shared/pick_disk.h"
#include "shared/pick.h"
#include "src/platform.h"
#include "board/board.h"
#include "board_table.h"
#define PICK_BARRIER() __asm__ volatile("dsb sy" ::: "memory")
#define PICK_PAUSE(us) BS->stall(us)
#include "shared/pick_dim.h"

static efi_gop *screen;                 /* the K40's own, or NULL */

static void
find_screen(void)
{
	static const efi_guid guid = EFI_GOP_GUID;
	efi_gop *gop = NULL;
	if (!BS->locate_protocol || EFI_ERROR(BS->locate_protocol(&guid, NULL, (void **)&gop)) ||
	    !gop || !gop->mode || !gop->mode->info || gop->mode->info->width != 1080 ||
	    gop->mode->info->height != 2400 || gop->mode->fb_base != platform_alioth.fb_base)
		return;
	screen = gop;
}

static int drawn = 1;                   /* 0 from the first Blt that fails: the menu is in the console's letters then */

static void
put_pixels(uint32_t *pixels, unsigned x, unsigned y, unsigned w, unsigned h)
{
	if (drawn && EFI_ERROR(screen->blt(screen, pixels, 2, 0, 0, x, y, w, h, 0))) drawn = 0;
}
#define PICK_BLT put_pixels
#include "shared/pick_draw.h"
#include "shared/pick_splash.h"

/* Leave a data slot in the unsigned menu. The original built file is empty.
 * Packing a persistent menu sets the flag in a private copy only. */
__attribute__((section(".picture"), used))
struct pick_art menu_picture = { .magic = "HKPICT01" };

static void
start_picture(void)
{
	if (menu_picture.enabled != 1 || memcmp(menu_picture.magic, "HKPICT01", 8)) return;
	uint32_t black = 0;
	if (drawn && screen && screen->blt && screen->mode->fb_size >= 4320u * 2400 &&
	    !EFI_ERROR(screen->blt(screen, &black, 0, 0, 0, 0, 0, 1080, 2400, 0))) {
		pick_splash(&menu_picture);
		if (drawn && pick_watch()) {
			showing_picture = 1;
			return;
		}
	}
	if (ST->con_out->clear_screen) ST->con_out->clear_screen(ST->con_out);
	print("Starting...\n");
}

static int
draw(unsigned selected, unsigned seconds)
{
	static int before;
	if (!screen || !screen->blt || !drawn) return 0;
	if (!before) {
		uint32_t black = 0;
		if (EFI_ERROR(screen->blt(screen, &black, 0, 0, 0, 0, 0, 1080, 2400, 0))) return drawn = 0;
	}
	pick_draw(selected, seconds, PICK_TICKS / 20, !before);
	before = 1;
	return drawn;
}

static void
dim_menu(void)
{
	if (!screen) return;
	for (unsigned i = 0; i < hakios_board_count; i++) {
		const struct hakios_board *b = &hakios_boards[i];
		if (str_eq(b->name, "alioth") && b->backlight.type == HAKIOS_BACKLIGHT_DCS &&
		    b->backlight.dsi && !b->backlight.video_mode && b->backlight.bytes == 2 &&
		    !b->backlight.lsb_first) {
			(void)pick_dim((volatile uint32_t *)(uintptr_t)b->backlight.dsi);
			break;
		}
	}
}

struct menu_key { uint16_t scan, unicode; };
struct menu_input {
	void *reset;
	efi_status (EFIAPI *read)(struct menu_input *, struct menu_key *);
};

static void
show(unsigned selected, unsigned seconds)
{
	static const char *titles[] = { "iOS 16.5", "iOS 27", "Android" };
	efi_text_output *out = ST->con_out;
	if (draw(selected, seconds)) return;
	/* Dim text on black, including the selection. No bright inverted
	 * rectangle, even when DSI is unavailable. */
	if (out->set_attribute) out->set_attribute(out, 8);
	if (out->clear_screen) out->clear_screen(out);
	print("\n   K40   /   RAM boot\n\n");
	for (unsigned i = 0; i < PICK_COUNT; i++) {
		if (out->set_attribute) out->set_attribute(out, i == selected ? 0x03 : 0x08);
		print(i == selected ? "  >  " : "     ");
		print(titles[i]);
		print("     ");
		if (out->set_attribute) out->set_attribute(out, 8);
		print("\n\n");
	}
	print("   Volume: move   Power: start\n");
	char line[64];
	if (seconds > PICK_TICKS / 20) return;
	format_into(line, sizeof(line), "   Android in %u s\n", seconds);
	print(line);
}

static int
choose(void)
{
	struct menu_input *in = ST->con_in;
	struct pick_menu menu = { PICK_ANDROID, PICK_TICKS };
	struct menu_key key;
	if (!in || !in->read) {
		print("Keyboard unavailable. Android in 6 s.\n");
		BS->stall(6000000);
		return PICK_ANDROID;
	}
	/* Discard queued keys from fastboot entry. */
	for (unsigned i = 0; i < 16 && !EFI_ERROR(in->read(in, &key)); i++) {}
	for (;;) {
		if (menu.remaining == PICK_STAY || (menu.remaining <= PICK_TICKS && menu.remaining % 20 == 0)) show(menu.selected, menu.remaining / 20);
		BS->stall(50000);
		key = (struct menu_key){ 0, 0 };
		int pressed = !EFI_ERROR(in->read(in, &key));
		int choice = pick_step(&menu, pressed, key.scan, key.unicode);
		if (choice >= 0) return choice;
	}
}

static const char *
start_child(const struct pick_image *child)
{
	efi_status (EFIAPI *load)(uint8_t, efi_handle, void *, void *, uint64_t, efi_handle *) = BS->load_image;
	efi_status (EFIAPI *start)(efi_handle, uint64_t *, char16 **) = BS->start_image;
	efi_handle image = NULL;
	void *normal;
	if (!load || !start || EFI_ERROR(BS->allocate_pool(EfiLoaderData, child->n, &normal)))
		return "UEFI image service unavailable";
	/* Firmware PE parsing can use unaligned loads. XNUP is Device memory. */
	memcpy(normal, child->p, child->n);
	efi_status status = load(0, IMAGE, NULL, normal, child->n, &image);
	BS->free_pool(normal);
	if (EFI_ERROR(status) || !image) return "UEFI LoadImage failed";
	pick_unwatch();
	status = start(image, NULL, NULL);
	return EFI_ERROR(status) ? "UEFI StartImage failed" : "Loader returned";
}

efi_status EFIAPI
efi_main(efi_handle image, efi_system_table *st)
{
	ST = st;
	BS = st->bs;
	IMAGE = image;
	BS->set_watchdog_timer(0, 0, 0, NULL);
	if (ST->con_out && ST->con_out->output_string) {
		find_screen();
		dim_menu();
		int choice = choose();
		if (choice != PICK_ANDROID) {
			start_picture();
			struct pick_image child = { 0 };
			const char *error = pick_select(choice, (uint8_t *)(uintptr_t)PAYLOAD_BASE, &child);
			__asm__ volatile("dsb sy" ::: "memory");
			if (!error) error = start_child(&child);
			pick_unwatch();
			showing_picture = 0;
			if (ST->con_out->clear_screen) ST->con_out->clear_screen(ST->con_out);
			print("\n");
			print(error);
			print("\nAndroid in 6 seconds.\n");
			BS->stall(PICK_ERROR_SECONDS * 1000000);
		}
	}
	ST->rt->reset_system(0, 0, 0, NULL);
	for (;;) {}
}
