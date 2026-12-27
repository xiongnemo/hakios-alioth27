// SPDX-License-Identifier: MIT
// A bounded descriptor history. Callers serialize access and own the table.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { HM_ORIGIN_SLOTS = 512, HM_ORIGIN_LIMIT = 48 };

struct hm_origin {
	uint64_t id, input;
	unsigned slot;
	char writer[65];
};

struct hm_origins {
	struct hm_origin slot[HM_ORIGIN_SLOTS];
	unsigned reports;
	bool frozen;
};

static inline void
hm_origin_note(struct hm_origins *h, uint64_t id, uint64_t input, unsigned slot, const char *writer)
{
	if (!id || h->frozen) return;
	struct hm_origin *entry = &h->slot[id % HM_ORIGIN_SLOTS];
	entry->id = id;
	entry->input = input;
	entry->slot = slot;
	unsigned i = 0;
	while (i < sizeof(entry->writer) - 1 && writer[i]) {
		entry->writer[i] = writer[i];
		i++;
	}
	entry->writer[i] = 0;
}

/* One report per matching pre-trigger writer. A collision loses history
 * instead of associating an input with a different object's writer. */
static inline bool
hm_origin_lookup(struct hm_origins *h, uint64_t id, struct hm_origin *out)
{
	h->frozen = true;
	struct hm_origin *entry = &h->slot[id % HM_ORIGIN_SLOTS];
	if (!id || entry->id != id || h->reports >= HM_ORIGIN_LIMIT) return false;
	*out = *entry;
	entry->id = 0;
	h->reports++;
	return true;
}
