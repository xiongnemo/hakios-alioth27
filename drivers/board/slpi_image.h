/* One split SLPI image. The pieces borrow their files from the same RAM disk
 * for the lifetime of the plan. Offsets are relative to the chosen load base.
 */
#ifndef HAKIOS_SLPI_IMAGE_H
#define HAKIOS_SLPI_IMAGE_H

#include "mdt.h"

#define SLPI_MAX_SEGMENTS 48u

struct slpi_image_piece {
	const uint8_t *data;       /* NULL for a zero-filled segment */
	uint32_t length;           /* actual length of the backing file */
	uint32_t offset;
	uint32_t file_size;        /* length the MDT requires */
	uint32_t memory_size;      /* includes any trailing zeroes */
};

struct slpi_image_plan {
	uint32_t count;            /* zero until all files have been checked */
	uint32_t span;             /* exact end of the last segment, before page rounding */
	struct slpi_image_piece piece[SLPI_MAX_SEGMENTS];
	const uint8_t *header;     /* the MDT itself, for TrustZone, and its length */
	uint32_t header_size;
};

/* Ordinary RAM only. A caller must own the destination and keep the plan and
 * its source files unchanged. Validate every range before writing a byte,
 * including aliases that would overwrite a later source or the plan itself.
 * No rounding of a segment's ends is legal, even at a partial word.
 */
static inline bool
slpi_copy_to_scratch(const struct slpi_image_plan *plan, uint8_t *dst, size_t capacity)
{
	uintptr_t start = (uintptr_t)dst;
	uint32_t high = 0;
	bool backed = false;

	if (!plan || !dst || !plan->count || plan->count > SLPI_MAX_SEGMENTS ||
	    !plan->span || plan->span > capacity || start > ~(uintptr_t)0 - plan->span) {
		return false;
	}
	uintptr_t end = start + plan->span;
	if ((uintptr_t)plan < end && (uintptr_t)plan + sizeof(*plan) > start) {
		return false;
	}
	for (unsigned i = 0; i < plan->count; i++) {
		const struct slpi_image_piece *s = &plan->piece[i];

		if (!s->memory_size || s->offset > plan->span || s->memory_size > plan->span - s->offset ||
		    s->file_size > s->memory_size || s->length != s->file_size) {
			return false;
		}
		if (s->file_size) {
			uintptr_t src = (uintptr_t)s->data;

			if (!src || src > ~(uintptr_t)0 - s->length || (src < end && src + s->length > start)) {
				return false;
			}
			backed = true;
		}
		for (unsigned j = 0; j < i; j++) {
			const struct slpi_image_piece *prev = &plan->piece[j];

			if (!mdt_apart(s->offset, s->memory_size, prev->offset, prev->memory_size)) {
				return false;
			}
		}
		if (s->offset + s->memory_size > high) {
			high = s->offset + s->memory_size;
		}
	}
	if (!backed || high != plan->span) {
		return false;
	}

	for (unsigned i = 0; i < plan->count; i++) {
		const struct slpi_image_piece *s = &plan->piece[i];
		uint8_t *to = dst + s->offset;

		if (s->file_size) {
			memcpy(to, s->data, s->file_size);
		}
		if (s->file_size < s->memory_size) {
			memset(to + s->file_size, 0, s->memory_size - s->file_size);
		}
	}
	return true;
}

#endif /* HAKIOS_SLPI_IMAGE_H */
