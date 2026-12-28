/* SPDX-License-Identifier: MIT
 * Arcturus binary archives. A null path creates a new archive. Only an explicit
 * ADD compiles. LOOKUP requires membership and a matching engine cache record. */
#pragma once

#include "arcturus_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arcturus_engine_archive arcturus_engine_archive;
typedef struct {
	const void *bytes;
	size_t size;
	const arcturus_engine_constant *constants;
	unsigned count;
} arcturus_engine_binary_function;

enum arcturus_engine_archive_mode { ARCTURUS_ARCHIVE_LOOKUP, ARCTURUS_ARCHIVE_ADD };

arcturus_engine_archive *arcturus_engine_archive_open(const char *path);
int arcturus_engine_archive_save(arcturus_engine_archive *archive, const char *path);
void arcturus_engine_archive_free(arcturus_engine_archive *archive);

arcturus_engine_kernel *arcturus_engine_archive_kernel(arcturus_engine_archive *archive, enum arcturus_engine_archive_mode mode,
	arcturus_engine_binary_function function, const arcturus_engine_stage_in *stage_in);
arcturus_engine_program *arcturus_engine_archive_program(arcturus_engine_archive *archive, enum arcturus_engine_archive_mode mode,
	arcturus_engine_binary_function vertex, arcturus_engine_binary_function fragment, unsigned format, unsigned samples);

#ifdef __cplusplus
}
#endif
