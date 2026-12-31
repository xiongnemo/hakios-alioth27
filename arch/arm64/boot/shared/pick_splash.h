/* Data in the menu PE only. A private packer can populate this section of a
 * copy. No pointer, code, device address or second PE comes from the picture. */
#define PICK_ART_LIMIT 32768
struct pick_art {
	uint8_t magic[8];
	uint32_t enabled;
	uint16_t width, height;
	uint32_t count;
	uint8_t runs[PICK_ART_LIMIT];
};
_Static_assert(sizeof(struct pick_art) == 20 + PICK_ART_LIMIT, "menu picture layout");

static int
pick_art_valid(const struct pick_art *art)
{
	unsigned pixels = (unsigned)art->width * art->height;
	if (!pixels || art->width > 240 || art->height > 240 || art->count > PICK_ART_LIMIT)
		return 0;
	unsigned lit = 0;
	for (unsigned i = 0; i < art->count; i++) {
		unsigned n = (art->runs[i] & 15u) + 1;
		if (pixels < n) return 0;
		pixels -= n;
		lit |= art->runs[i] >> 4;
	}
	return !pixels && lit;
}

static void
pick_splash(const struct pick_art *art)
{
	struct pick_text label = PICK_TEXT_STARTING;
	if (pick_art_valid(art))
		label = (struct pick_text){ art->width, art->height, art->runs, art->count };
	for (unsigned i = 0; i < label.w * label.h; i++) pick_canvas[i] = 0;
	pick_write(pick_canvas, label.w, PICK_CARD_W * PICK_CARD_H, 0, 0, label, 0xdadada);
	PICK_BLT(pick_canvas, (PICK_W - label.w) / 2, (2400 - label.h) / 2, label.w, label.h);
}
