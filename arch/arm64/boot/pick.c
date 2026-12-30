/* RAM-only K40 boot menu. No storage writers or XNU handoff code.
 * Each child is a normal UEFI application with its own handoff. */
#include "efi.h"
#include "src/conventions.h"
#include "src/base.c"
#include "shared/gpt_name.h"
#include "src/partition_named.c"
#include "shared/lp_numbers.h"

static uint8_t ufs_buffer[1024 * 1024] __attribute__((aligned(4096)));

static void
print(const char *s)
{
	while (*s) {
		char16 c[] = { (char16)*s++, 0, 0 };
		if (c[0] == '\n') {
			c[0] = '\r';
			c[1] = '\n';
		}
		ST->con_out->output_string(ST->con_out, c);
	}
}

#include "shared/pick_disk.h"
#include "shared/pick.h"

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
	if (out->clear_screen) out->clear_screen(out);
	print("\n   K40   /   RAM boot\n\n");
	for (unsigned i = 0; i < PICK_COUNT; i++) {
		if (out->set_attribute) out->set_attribute(out, i == selected ? 0x70 : 0x07);
		print(i == selected ? "  >  " : "     ");
		print(titles[i]);
		print("     ");
		if (out->set_attribute) out->set_attribute(out, 7);
		print("\n\n");
	}
	print("   Volume: move   Power: start\n");
	char line[64];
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
		if (menu.remaining % 20 == 0) show(menu.selected, menu.remaining / 20);
		BS->stall(50000);
		key = (struct menu_key){ 0, 0 };
		int pressed = !EFI_ERROR(in->read(in, &key));
		int choice = pick_step(&menu, pressed, key.scan, key.unicode);
		if (choice >= 0) return choice;
	}
}

static const char *
select_image(int which, struct pick_image *child)
{
	uint8_t *window = (uint8_t *)(uintptr_t)PAYLOAD_BASE;
	if (which == PICK_16) {
		efi_block_io *part = partition_named("boot_a");
		if (!part || !part->media || !part->read_blocks) return "No boot_a";
		uint32_t bs = part->media->block_size;
		if (bs < 512 || bs > 4096 || 4096 % bs ||
		    part->media->last_block >= UINT64_MAX / bs ||
		    part->media->last_block < (0x4000000 + 8192) / bs - 1 ||
		    EFI_ERROR(part->read_blocks(part, part->media->media_id, 0x4000000 / bs, 8192, ufs_buffer)) ||
		    !pick_16_prefix(ufs_buffer, (part->media->last_block + 1) * bs - 0x4000000))
			return "No 16.5 kernel at boot_a + 64 MiB";
		if (!pick_entries(window, d27_u32(window + 4) + 8ULL, which, child)) return "Bad 16.5 loader";
		return NULL;
	}
	print("Reading darwin27boot_gsi ...\n");
	const char *error = pick_27(pick_disk(), &menu_map.vol[D27_BOOT], window, child);
	if (!error) {
		__asm__ volatile("dsb sy" ::: "memory");
		print("iOS 27 SHA-256 OK\n");
	}
	return error;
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
		int choice = choose();
		if (choice != PICK_ANDROID) {
			struct pick_image child = { 0 };
			const char *error = select_image(choice, &child);
			if (!error) error = start_child(&child);
			print("\n");
			print(error);
			print("\nAndroid in 10 seconds.\n");
			BS->stall(PICK_ERROR_SECONDS * 1000000);
		}
	}
	ST->rt->reset_system(0, 0, 0, NULL);
	for (;;) {}
}
