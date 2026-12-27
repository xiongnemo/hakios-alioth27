/*
 * A private sensor catalogue in a single uncompressed RAM-disk file.
 * Each record has a one-byte key size (including NUL), a little-endian
 * uint32 data size, then the key and the bytes. Zero-length files exist.
 * Never log a key or the file bytes. The owner must keep the validated
 * source alive and immutable for the lifetime of every lookup result.
 */
#ifndef HAKIOS_SLPI_CATALOG_H
#define HAKIOS_SLPI_CATALOG_H

#include "slpi_registry_core.h"
#include <stdint.h>

struct slpi_catalog {
	const uint8_t *begin, *end;
	unsigned count;
};

static inline uint32_t
slpi_size32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline bool
slpi_catalog_open(struct slpi_catalog *table, const uint8_t *data, uint64_t bytes)
{
	char key[200];
	const char *last = NULL;
	if (!table) return false;
	*table = (struct slpi_catalog){ 0 };
	if (!data || bytes < 12 || bytes > 8 * 1024 * 1024 || memcmp(data, "SLPIFW01", 8)) return false;
	const uint32_t count = slpi_size32(data + 8);
	if (!count || count > 1024) return false;
	const uint8_t *p = data + 12, *end = data + bytes;
	for (uint32_t i = 0; i < count; ++i) {
		if (end - p < 5) return false;
		unsigned n = p[0];
		uint32_t length = slpi_size32(p + 1);
		p += 5;
		if ((uint64_t)n + length > (uint64_t)(end - p)) return false;
		const char *name = (const char *)p;
		if (!slpi_registry_path(name, n, key, sizeof(key)) || strcmp(name, key) ||
		    (last && strcmp(last, name) >= 0)) return false;
		last = name;
		p += n + length;
	}
	if (p != end) return false;
	*table = (struct slpi_catalog){ data + 12, end, count };
	return true;
}

/* Directly usable as the read-only lookup and list callbacks of slpi_rpc_link. */
static inline const uint8_t *
slpi_catalog_lookup(const void *root, const char *key, uint32_t *size)
{
	const struct slpi_catalog *table = root;
	if (!table || !key || !size || !table->begin) return NULL;
	for (const uint8_t *p = table->begin; p < table->end; ) {
		unsigned n = p[0];
		uint32_t length = slpi_size32(p + 1);
		const char *name = (const char *)(p + 5);
		int cmp = strcmp(name, key);
		if (cmp > 0) break;
		p += 5 + n;
		if (cmp == 0) {
			*size = length;
			return p;
		}
		p += length;
	}
	return NULL;
}

/*
 * The names directly in a directory, one at a time: *cursor is 0 at first, and where the next look begins. The records
 * are sorted, so what lies under one subdirectory is together: it is told once, by its first file. A name longer than
 * the room is left out. False when there is no further name, or nothing in a directory of that name.
 */
static inline bool
slpi_catalog_list(const void *root, const char *key, uint32_t *cursor, char *name, size_t room)
{
	const struct slpi_catalog *table = root;
	size_t prefix;

	if (!table || !key || !cursor || !name || !room || !table->begin ||
	    *cursor > (size_t)(table->end - table->begin)) return false;
	prefix = strlen(key);
	for (const uint8_t *p = table->begin + *cursor; p < table->end; ) {
		const char *path = (const char *)(p + 5), *child = path + prefix + 1;
		const uint8_t *next = p + 5 + p[0] + slpi_size32(p + 1);
		size_t n;

		p = next;
		if (strncmp(path, key, prefix) != 0 || path[prefix] != '/') continue;
		for (n = 0; child[n] && child[n] != '/'; n++) {
		}
		if (child[n] == '/') {
			while (p < table->end && strncmp((const char *)(p + 5), path, prefix + 1 + n + 1) == 0) {
				p += 5 + p[0] + slpi_size32(p + 1);
			}
		}
		if (n >= room) continue;
		memcpy(name, child, n);
		name[n] = 0;
		*cursor = (uint32_t)(p - table->begin);
		return true;
	}
	return false;
}
#endif
