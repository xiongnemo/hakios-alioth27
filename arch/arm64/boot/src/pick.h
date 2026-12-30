/* K40 RAM picker. Keep the formats exact: no USB stanza, duplicate kernel,
 * extra staging address, or accidental fall-through into a recovery menu. */
enum { PICK_16, PICK_27, PICK_ANDROID, PICK_COUNT };
enum { PICK_TICKS = 6 * 20, PICK_ERROR_SECONDS = 10 };
struct pick_menu {
	unsigned selected, remaining;
};

static int
pick_step(struct pick_menu *menu, int key, unsigned scan, unsigned unicode)
{
	if (key && (scan == 1 || scan == 2)) {
		menu->selected = (menu->selected + (scan == 1 ? PICK_COUNT - 1 : 1)) % PICK_COUNT;
		menu->remaining = PICK_TICKS;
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

/* The 27 RAM child must remain read-only even in a tree that also
 * builds the persistent Data loader. Do not rely on the packer's CLI. */
static int
pick_line(const uint8_t *p, unsigned n)
{
	static const char *const deny[] = {
		"ufs", "dsu_", "root_apfs", "var_", "rd=", "checkpoint="
	};
	if (n < 2 || n > 781 || p[n - 1]) return 0;
	int cpu = 0, timer = 0;
	for (unsigned i = 0; i + 1 < n;) {
		if (p[i] == ' ') { i++; continue; }
		unsigned start = i;
		while (i + 1 < n && p[i] != ' ') {
			if (p[i] < 33 || p[i] > 126) return 0;
			i++;
		}
		while (start < i && p[start] == '-') start++;
		unsigned len = i - start;
		for (unsigned j = 0; j < sizeof(deny) / sizeof(deny[0]); j++) {
			unsigned k = 0;
			while (k < len && deny[j][k] && p[start + k] == deny[j][k]) k++;
			if (!deny[j][k]) return 0;
		}
		if (len >= 8 && !memcmp(p + start, "bootcpu=", 8)) {
			if (cpu++ || len != 9 || p[start + 8] != '7') return 0;
		}
		if (len >= 20 && !memcmp(p + start, "loader_return_after=", 20)) {
			if (timer++ || len > 24) return 0;
			unsigned s = 0;
			for (unsigned j = start + 20; j < i; j++) {
				if (p[j] < '0' || p[j] > '9') return 0;
				s = s * 10 + p[j] - '0';
			}
			if (s < 30 || s > 3600) return 0;
		}
	}
	return cpu && timer;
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
		if (i == 7 && !pick_line(p, n)) return 0;
		bytes -= 24 + span;
		p += span;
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
