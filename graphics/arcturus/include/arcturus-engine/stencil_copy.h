/* Validate the client's rows before staging rounds the pitch up. Width is in
 * bytes, one per S8 pixel and four per D32 pixel. Reject a truncated last row. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

static inline bool hm_stencil_rows_fit(uint64_t width, uint64_t height, uint64_t pitch, uint64_t offset, uint64_t length)
{
	/* The 2D pitch field is sixteen bits in units of 64 bytes. */
	return width && height && pitch >= width && pitch <= 0xffffu * 64u && offset <= length &&
	       width <= length - offset && height - 1 <= (length - offset - width) / pitch;
}
