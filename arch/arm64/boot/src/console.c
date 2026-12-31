/* Part of the loader (included by loader.c, not compiled alone): what the loader says, on the screen and into its log; the caches. */
/*
 * Set once the loader takes commands over USB: its log travels that way, and
 * the screen is left to the kernel (and to "oem screenshot").
 */
static int screen_quiet;

enum {
	EFI_TEXT_LIGHTGRAY = 7,
	EFI_TEXT_LIGHTCYAN = 11,
	EFI_TEXT_LIGHTRED = 12,
	EFI_TEXT_YELLOW = 14,
	EFI_TEXT_BLACK = 0,
};

#define EFI_TEXT_ATTRIBUTE(fg, bg) ((fg) | ((bg) << 4))

static void print(const char *fmt, ...);

static void
console_attribute(uint64_t attribute)
{
	if (!screen_quiet && ST->con_out != NULL && ST->con_out->set_attribute != NULL) {
		ST->con_out->set_attribute(ST->con_out, attribute);
	}
}

static void
put_char(char c)
{
	char16 w[3] = { 0, 0, 0 };

	if (log_len < sizeof(log_buf) - 1) {
		log_buf[log_len++] = c;
	}
	if (ST->con_out != NULL && !screen_quiet) {
		if (c == '\n') {
			w[0] = '\r', w[1] = '\n';
		} else {
			w[0] = (char16)c;
		}
		ST->con_out->output_string(ST->con_out, w);
	}
}

static void
console_put(char c, void *unused)
{
	(void)unused;
	put_char(c);
}

/* onto the screen and into the log: the subset of printf format_with() knows */
static void
print(const char *fmt, ...)
{
	__builtin_va_list ap;

	__builtin_va_start(ap, fmt);
	format_with(console_put, NULL, fmt, ap);
	__builtin_va_end(ap);
}

/*
 * print(), and onto the screen even once the USB commands keep it quiet: what the person at the phone waits on while no
 * kernel has the screen -- a download's progress (commands.c, which takes none while a kernel runs).
 */
static void
print_shown(const char *fmt, ...)
{
	__builtin_va_list ap;
	int quiet = screen_quiet;

	screen_quiet = 0;
	__builtin_va_start(ap, fmt);
	format_with(console_put, NULL, fmt, ap);
	__builtin_va_end(ap);
	screen_quiet = quiet;
}

/*
 * A heart for the banner's "<3". The console draws the glyphs its font has, and a UEFI's font has none for a heart;
 * so the loader adds one to the system font the way EDK2's graphics console adds its own letters: a package list in
 * the HII database holding a simple-font package of one narrow glyph (8 x 19, a byte a row, the highest bit the
 * leftmost pixel). The list's GUID is the loader's own.
 */
#define HEART 0x2764                    /* U+2764 HEAVY BLACK HEART */

struct heart_font {
	efi_guid list;
	uint32_t list_length;           /* the whole list, this header and the end's included */
	uint32_t font_header;           /* the package's length (24 bits) and type (EFI_HII_PACKAGE_SIMPLE_FONTS, 7) */
	uint16_t narrow, wide;          /* glyphs of each kind */
	uint16_t weight;                /* EFI_NARROW_GLYPH: the character, */
	uint8_t attributes;             /* not wide, not a combining mark, */
	uint8_t rows[19];               /* its pixels */
	uint32_t end_header;            /* EFI_HII_PACKAGE_END: 4 bytes, type 0xdf */
} __attribute__((packed));

static const struct heart_font heart_font = {
	{ 0x15cbe422, 0x35cf, 0x48d4, { 0x9b, 0x02, 0xeb, 0x84, 0xad, 0x2f, 0x2c, 0x3c } },
	sizeof(struct heart_font),
	(uint32_t)(offsetof(struct heart_font, end_header) - offsetof(struct heart_font, font_header)) | 0x07u << 24,
	1, 0, HEART, 0,
	{ 0x00, 0x00, 0x00, 0x00,
	  0x6c, 0xfe, 0xfe, 0xfe, 0xfe, 0x7c, 0x38, 0x10,       /* (rows 4 to 11: about where a capital letter is) */
	  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	4 | 0xdfu << 24,
};

/* whether the system font has a glyph for C (EFI_HII_FONT_PROTOCOL's GetGlyph, as EDK2's console asks in TestString) */
static int
font_has(efi_hii_font *font, char16 c)
{
	efi_image_output *glyph = NULL;

	if (EFI_ERROR(font->get_glyph(font, c, NULL, &glyph, NULL)) || glyph == NULL) {
		return 0;
	}
	if (glyph->bitmap != NULL) {
		BS->free_pool(glyph->bitmap);
	}
	BS->free_pool(glyph);
	return 1;
}

/* the heart in the system font: there already, or added. 0 without the HII protocols (U-Boot's EFI, say) */
static int
console_heart(void)
{
	static const efi_guid font_guid = EFI_HII_FONT_GUID, database_guid = EFI_HII_DATABASE_GUID;
	efi_hii_font *font;
	efi_hii_database *database;
	void *handle;

	if (EFI_ERROR(BS->locate_protocol(&font_guid, NULL, (void **)&font))) {
		return 0;
	}
	if (font_has(font, HEART)) {
		return 1;
	}
	if (EFI_ERROR(BS->locate_protocol(&database_guid, NULL, (void **)&database)) ||
	    EFI_ERROR(database->new_package_list(database, &heart_font, NULL, &handle))) {
		return 0;
	}
	return font_has(font, HEART);
}

/*
 * The screen cleared, and the banner: HakiOS in its frame, and the board's line under it -- its own (BANNER, the
 * board file's loader { banner }) or, without one, "Open XNU boot environment" and its DESCRIPTION. Where the firmware
 * has a display (SCREEN) and its font can be given the heart, a "<3" of the line is shown as one, in red; the log
 * keeps the "<3", and so does a console without a display (a serial line).
 */
static void
console_banner(const char *banner, const char *description, int screen)
{
	static const char16 heart[2] = { HEART, 0 };
	int hearts;

	if (!screen_quiet && ST->con_out != NULL && ST->con_out->clear_screen != NULL) {
		ST->con_out->clear_screen(ST->con_out);
	}
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTCYAN, EFI_TEXT_BLACK));
	print("+--------------------------------------------------+\n");
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_YELLOW, EFI_TEXT_BLACK));
	print("|  HakiOS                                          |\n");
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTCYAN, EFI_TEXT_BLACK));
	print("+--------------------------------------------------+\n");
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
	if (banner == NULL) {
		print("  Open XNU boot environment  /  %s\n\n", description);
		return;
	}
	hearts = !screen_quiet && screen && ST->con_out != NULL && console_heart();
	print("  ");
	for (const char *c = banner; *c != 0; c++) {
		if (hearts && c[0] == '<' && c[1] == '3') {
			for (const char *k = "<3"; *k != 0; k++) {
				if (log_len < sizeof(log_buf) - 1) {
					log_buf[log_len++] = *k;
				}
			}
			console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTRED, EFI_TEXT_BLACK));
			ST->con_out->output_string(ST->con_out, heart);
			console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
			c++;
			continue;
		}
		put_char(*c);
	}
	print("\n\n");
}

#define READ_SYSREG(name) ({ uint64_t _v; __asm__ volatile ("mrs %0, " #name : "=r" (_v)); _v; })

/*
 * Write back and drop cached copies of a range. Required for memory the
 * kernel will touch with the MMU (and so the data cache) off: its early code
 * builds page tables that way, and a stale cached copy of those pages would
 * be what the table walker sees once caches are turned on again.
 */
static void
flush_dcache(uint64_t start, uint64_t end)
{
	uint64_t line = 4ULL << ((READ_SYSREG(CTR_EL0) >> 16) & 0xF);
	for (uint64_t p = start & ~(line - 1); p < end; p += line) {
		__asm__ volatile ("dc civac, %0" : : "r" (p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
clean_dcache(uint64_t start, uint64_t end)
{
	uint64_t line = 4ULL << ((READ_SYSREG(CTR_EL0) >> 16) & 0xF);
	for (uint64_t p = start & ~(line - 1); p < end; p += line) {
		__asm__ volatile ("dc cvac, %0" : : "r" (p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

/*
 * The same over memory the firmware may not have mapped all of: a page by page, each page asked of the MMU first (AT S1E1R,
 * PAR_EL1's bit 0 set: no translation) and left alone if it has none. A cache maintenance instruction on an address with no
 * translation is a data abort on a real core; EDK2 leaves a guard page under its stacks unmapped (PcdCpuStackGuard), and the
 * loader's clean of the whole memory map before the kernel stopped there under a hypervisor (QEMU with HVF), where under
 * QEMU's emulation the instruction had passed.
 */
static void
clean_mapped_dcache(uint64_t start, uint64_t end)
{
	for (uint64_t page = start & ~0xfffULL; page < end; page += 0x1000) {
		uint64_t par;

		__asm__ volatile ("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r" (par) : "r" (page) : "memory");
		if ((par & 1) == 0) {
			clean_dcache(page < start ? start : page, page + 0x1000 < end ? page + 0x1000 : end);
		}
	}
}
