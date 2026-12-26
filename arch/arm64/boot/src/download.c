/* Part of the loader (included by loader.c, not compiled alone): where a download over USB goes, and how much of it fits. */

/*
 * A download goes to one of three places, as the command before it said:
 *
 *   0   the payload's area (PAYLOAD_BASE): the kernel and what travels with it;
 *   1   the resident image's area of the kernel's window ("oem ramdisk"), from its start or, with
 *       append ("oem ramdisk append"), after what it holds already;
 *   2   inside the resident image, from patch_at on ("oem ramdisk patch"): nothing beyond its end.
 *
 * Where in that place it begins (*before, bytes) and how many bytes may come (*room); or, when there
 * is no room at all, why -- the reply to the host. Nothing here adds two numbers a host chose: a size
 * near 2^64 cannot make a small sum.
 */
static const char *
download_room(int to, int append, uint64_t patch_at, uint64_t resident, uint64_t window, uint64_t *before, uint64_t *room)
{
	uint64_t area = window > RESIDENT_RD_OFFSET + RESIDENT_RD_RESERVE ? window - RESIDENT_RD_OFFSET - RESIDENT_RD_RESERVE : 0;

	*before = 0;
	*room = 0;
	if (to == 2) {
		/* the image the patch was for may have gone since ("oem ramdisk none", "oem dsu", a run's own) */
		if (patch_at >= resident) {
			return "no resident image there";
		}
		*before = patch_at;
		*room = resident - patch_at;
		return NULL;
	}
	if (to == 1) {
		*before = append ? resident : 0;
		if (*before >= area) {
			return "no memory window";
		}
		*room = area - *before;
		return NULL;
	}
	*room = PAYLOAD_MAX_SIZE - 0x100000;
	return NULL;
}

/*
 * How a download goes, said on the screen and into the log (commands.c): a system image of 4 GB takes minutes over USB,
 * and the screen stood still all that time. One of DOWNLOAD_SHOWN bytes or more says its size as it begins, how far it
 * is and how fast at each DOWNLOAD_STEP, and its time at the end -- 17 lines for 4 GB; the small ones a run's payload
 * or a patch comes in say nothing. One that stops short says so, whatever its size.
 */
#define DOWNLOAD_SHOWN  (16ULL << 20)
#define DOWNLOAD_STEP   (256ULL << 20)

/* whether GOT of TOTAL bytes is a step past *SAID, the last step said (which it then is); the end has its own line */
static int
download_step(uint64_t got, uint64_t total, uint64_t *said)
{
	if (got >= total || got - *said < DOWNLOAD_STEP) {
		return 0;
	}
	*said = got - got % DOWNLOAD_STEP;
	return 1;
}

/* milliseconds in TICKS of a counter that counts FREQ a second */
static uint64_t
download_ms(uint64_t ticks, uint64_t freq)
{
	return freq >= 1000 ? ticks / (freq / 1000) : 0;
}

/* MB a second of BYTES in that time (0 before a millisecond has gone) */
static uint64_t
download_rate(uint64_t bytes, uint64_t ticks, uint64_t freq)
{
	uint64_t ms = download_ms(ticks, freq);

	return ms == 0 ? 0 : (bytes >> 20) * 1000 / ms;
}
