/* K40 RAM picker. Keep the formats exact: no USB stanza, duplicate kernel,
 * extra staging address, or accidental fall-through into a recovery menu. */
enum { PICK_16, PICK_27, PICK_ANDROID, PICK_COUNT };
/* Android after 6 s with nobody there. A volume key ends that countdown: somebody is choosing, and the menu stays. Left alone
 * for a minute it counts down again, so that a key pressed in a pocket does not keep the screen lit. */
enum { PICK_TICKS = 6 * 20, PICK_STAY = 60 * 20 };
struct pick_menu {
	unsigned selected, remaining;
};

static int
pick_step(struct pick_menu *menu, int key, unsigned scan, unsigned unicode)
{
	if (key && (scan == 1 || scan == 2)) {
		menu->selected = (menu->selected + (scan == 1 ? PICK_COUNT - 1 : 1)) % PICK_COUNT;
		menu->remaining = PICK_STAY;
	} else if (key && (unicode == 13 || !unicode)) {
		/* K40 ConIn has two navigation keys and a non-printing Power
		 * key. Some firmwares translate Power to Enter. */
		return (int)menu->selected;
	} else if (--menu->remaining == 0) {
		return PICK_ANDROID;
	}
	return -1;
}

struct pick_image {
	const uint8_t *p;
	unsigned n;
	int mode;
	const uint8_t *packed;
	unsigned size;
};

static int
pick_pe(const uint8_t *p, unsigned n)
{
	if (n < 128 || p[0] != 'M' || p[1] != 'Z') return 0;
	uint32_t h = d27_u32(p + 60);
	return h >= 64 && h <= n - 96 && !memcmp(p + h, "PE\0\0", 4) &&
	    (d27_u32(p + h + 4) & 65535) == 0xaa64 &&
	    (d27_u32(p + h + 24) & 65535) == 0x20b &&
	    (d27_u32(p + h + 92) & 65535) == 10;
}

static int
pick_entries(const uint8_t *p, uint64_t bytes, int target, struct pick_image *img)
{
	static const char names[][16] = {
		"loader.efi", "ios16.efi", "bundle",
		"loader.efi", "kernel", "ramdisk", "identity", "cmdline"
	};
	static const char bundle[] = "boot_a 4000000";
	static const uint8_t end[24];
	unsigned first = target == PICK_16 ? 0 : 3, last = target == PICK_16 ? 3 : 8;
	*img = (struct pick_image){ 0 };
	if (bytes < 32 || bytes > PAYLOAD_MAX_SIZE || d27_u32(p) != PAYLOAD_MAGIC ||
	    d27_u32(p + 4) != bytes - 8) return 0;
	p += 8;
	bytes -= 8;
	for (unsigned i = first; i < last; i++) {
		if (bytes < 24 || memcmp(p, names[i], 16) || d27_u32(p + 20)) return 0;
		uint32_t n = d27_u32(p + 16);
		uint64_t span = (n + 15ULL) & ~15ULL;
		if (!n || span > bytes - 24) return 0;
		p += 24;
		if (i == 1 || i == 3) {
			if (!pick_pe(p, n)) return 0;
			img->p = p;
			img->n = n;
		}
		if (i == 2 && (n != sizeof(bundle) || memcmp(p, bundle, n))) return 0;
		if (i == 4 && (n < 32 || d27_u32(p) != 0xfeedfacf)) return 0;
		if (i == 5 && (n < 4096 || n % 4096 || pick_nx_blocks(p, n / 4096, n) != n / 4096)) return 0;
		if (i == 6 && (n < 72 || memcmp(p, "IDNT", 4) || d27_u32(p + 4) != 1 || d27_u32(p + 8) != n)) return 0;
		if (i == 7) {
			img->mode = pick_line(p, n);
			if (!img->mode) return 0;
		}
		bytes -= 24 + span;
		p += span;
	}
	/* A RAM rehearsal may carry the complete short 27 file. A broken
	 * rehearsal must never silently switch to the on-disk child. */
	static const char key[16] = "ios27.ram";
	if (target == PICK_16 && bytes >= 48 && !memcmp(p, key, 16) && !d27_u32(p + 20)) {
		img->size = d27_u32(p + 16);
		uint64_t len = 24 + ((img->size + 15ULL) & ~15ULL);
		if (img->size < 4096 + 32 || len > bytes - sizeof(end)) return 0;
		img->packed = p + 24;
		bytes -= len;
		p += len;
	}
	return bytes == sizeof(end) && !memcmp(p, end, sizeof(end));
}

/* Only the child reads the 16.5 bundle. Require a kernel-first XNUP so a
 * different package cannot cause the child's standalone menu to run. */
static int
pick_16_prefix(const uint8_t *h, uint64_t available)
{
	const uint8_t *p = h + 4096;
	uint64_t n = dsu_u64(h + 8);
	return !memcmp(h, "HKDBNDL1", 8) && available >= 8192 &&
	    n >= 64 && n <= 0x3f00000 && n <= available - 4096 &&
	    d27_u32(p) == PAYLOAD_MAGIC && d27_u32(p + 4) + 8ULL <= n &&
	    !memcmp(p + 8, "kernel\0", 7) && d27_u32(p + 24) >= 32 &&
	    d27_u32(p + 24) + 32ULL <= d27_u32(p + 4) + 8ULL &&
	    d27_u32(p + 32) == 0xfeedfacf;
}

static const char *
pick_rehearse(uint8_t *window, const uint8_t *p, unsigned bytes, struct pick_image *child)
{
	uint8_t hash[32];
	if (bytes < 4096 + 32 || bytes > PAYLOAD_MAX_SIZE || memcmp(p, "HK27RAM1", 8) ||
	    d27_u32(p + 8) != 1 || d27_u32(p + 12) != 4096 || dsu_u64(p + 16) != bytes - 4096)
		return "Bad RAM rehearsal header";
	unsigned n = bytes - 4096;
	sha256(p + 4096, n, hash);
	if (memcmp(hash, p + 24, 32)) return "RAM rehearsal SHA-256 mismatch";
	/* Move down inside the same Device reservation. */
	for (unsigned i = 0; i < n; i++) window[i] = p[4096 + i];
	if (!pick_entries(window, n, PICK_27, child) || child->mode != PICK_RAM)
		return "Expected a timed, read-only RAM rehearsal";
	return NULL;
}

static const char *
pick_27(efi_block_io *disk, const struct d27_volume *v, uint8_t *dest, struct pick_image *img)
{
	uint8_t wanted[32], got[32];
	if (!disk || !pick_read(disk, v, 0, 1, ufs_buffer, 0)) return "Cannot read darwin27boot_gsi";
	uint64_t n = dsu_u64(ufs_buffer + 16);
	if (memcmp(ufs_buffer, "HK27RAM1", 8) || d27_u32(ufs_buffer + 8) != 1 ||
	    d27_u32(ufs_buffer + 12) != 4096 || n < 32 || n > PAYLOAD_MAX_SIZE - 4096 ||
	    n > (uint64_t)(v->blocks - 1) * 4096) return "Invalid iOS 27 header or length";
	memcpy(wanted, ufs_buffer + 24, 32);
	if (!pick_read(disk, v, 1, (uint32_t)((n + 4095) >> 12), dest, 1)) return "iOS 27 read failed";
	sha256(dest, n, got);
	if (memcmp(wanted, got, 32)) return "iOS 27 SHA-256 mismatch";
	if (!pick_entries(dest, n, PICK_27, img)) return "Invalid iOS 27 payload";
	return NULL;
}

static const char *
pick_select(int which, uint8_t *window, struct pick_image *child)
{
	struct pick_image outer;
	if (which == PICK_ANDROID) return NULL;
	if (!pick_entries(window, d27_u32(window + 4) + 8ULL, PICK_16, &outer))
		return "Invalid menu payload";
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
		*child = outer;
		if (outer.packed) {
			/* Present exactly the old three entries to the 16.5 loader. */
			uint8_t *end = (uint8_t *)outer.packed - 24;
			uint32_t size = (uint32_t)(end - window + 24 - 8);
			memset(end, 0, 24);
			memcpy(window + 4, &size, 4);
		}
		return NULL;
	}
	const char *error;
	if (outer.packed) {
		print("iOS 27 RAM rehearsal, no Data disk\n");
		error = pick_rehearse(window, outer.packed, outer.size, child);
	} else {
		print("Reading darwin27boot_gsi ...\n");
		efi_block_io *disk = pick_disk();
		if (!disk) return "Missing Boot or invalid LP layout";
		error = pick_27(disk, &menu_map.vol[D27_BOOT], window, child);
		if (!error && child->mode == PICK_DATA) {
			uint8_t expected[32];
			sha256((const uint8_t *)&menu_map, sizeof(menu_map), expected);
			error = pick_data_check(partition_named("metadata"), disk, expected);
			if (!error) print("Data 48 GiB, protected=3, LP and APFS header OK\n");
		}
	}
	if (!error) {
		print("iOS 27 SHA-256 OK\n");
	}
	return error;
}
