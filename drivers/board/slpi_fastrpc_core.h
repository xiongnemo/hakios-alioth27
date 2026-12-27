/*
 * K40 SLPI's adsp_listener next2, after the caller has completed init2.
 * One caller per session, one synchronous exchange per step. The caller
 * supplies a private workspace (off the kernel stack), its own transport
 * and a read-only snapshot of fw/sensors/. No ADSP state is shared.
 *
 * The image callback must look up an exact manifest key and lend immutable
 * bytes until the session stops. It never receives the DSP's raw name.
 * The only file methods here are the registry's open/read/seek/close and
 * the matching temporary write sink. No command can update the snapshot.
 */
#ifndef _HAKIOS_SLPI_FASTRPC_CORE_H
#define _HAKIOS_SLPI_FASTRPC_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "slpi_registry_core.h"

enum {
	SLPI_RPC_FAILED = 1, SLPI_RPC_NO_MEMORY = 2, SLPI_RPC_BAD_PARAM = 14, SLPI_RPC_UNSUPPORTED = 20,
	SLPI_RPC_INPUT = 4096, SLPI_RPC_READ = 64 * 1024, SLPI_RPC_FILES = 32
};

struct slpi_rpc_buffers {
	uint8_t request[SLPI_RPC_INPUT];
	uint8_t answer[24 + SLPI_RPC_READ];     /* two output lengths, alignment, {read, eof}, data */
};

struct slpi_rpc_link {
	void *transport;
	/* Listener handle 3, method 4. False ends this session, including any pending answer. */
	bool (*next2)(void *transport, const uint32_t previous[4], const uint8_t *answer, uint32_t next[4], uint8_t *request);
	const void *root;
	const uint8_t *(*lookup)(const void *root, const char *key, uint32_t *size);
};

struct slpi_rpc_file {
	const uint8_t *data;
	uint32_t size, offset;
	bool sink;
};

struct slpi_rpc {
	struct slpi_rpc_link link;
	struct slpi_rpc_buffers *buffers;
	struct slpi_rpc_file files[SLPI_RPC_FILES];
	uint32_t previous[4];           /* context, result, packed length, request capacity */
};

struct slpi_rpc_arg {
	const uint8_t *data;
	uint32_t size;
};

/* The caller zero-initialises a session once. Do not replace a live link with another. */
static inline bool
slpi_rpc_begin(struct slpi_rpc *s, const struct slpi_rpc_link *link, struct slpi_rpc_buffers *buffers)
{
	if (!s || s->buffers || !link || !link->transport || !link->next2 || !link->root || !link->lookup || !buffers) {
		return false;
	}
	s->link = *link;
	s->buffers = buffers;
	s->previous[1] = UINT32_MAX;    /* first next2 has no previous result */
	s->previous[3] = SLPI_RPC_INPUT;
	return true;
}

static inline void
slpi_rpc_stop(struct slpi_rpc *s)
{
	if (s->buffers) {
		memset(s->buffers, 0, sizeof(*s->buffers));
	}
	memset(s, 0, sizeof(*s));
}

/* Each packed argument is a little-endian size and, if nonempty, 8-byte aligned data. */
static inline bool
slpi_rpc_unpack(const uint8_t *data, uint32_t bytes, struct slpi_rpc_arg *args, uint32_t count)
{
	uint32_t at = 0;

	if (bytes > SLPI_RPC_INPUT || count > 5) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		uint32_t size;

		if (bytes - at < 4) {
			return false;
		}
		memcpy(&size, data + at, 4);
		at += 4;
		if (size) {
			at = (at + 7) & ~7u;
		}
		if (at > bytes || size > bytes - at) {
			return false;
		}
		args[i] = (struct slpi_rpc_arg){ data + at, size };
		at += size;
	}
	return at == bytes;
}

/* A primary output occupies one packed argument, either {fd} or two words. */
static inline void
slpi_rpc_primary(struct slpi_rpc *s, uint32_t size, uint32_t first, uint32_t second)
{
	uint32_t primary[4] = { size, 0, first, second };

	memcpy(s->buffers->answer, primary, sizeof(primary));
	s->previous[2] = 8 + size;
}

static inline bool
slpi_rpc_string(struct slpi_rpc_arg a)
{
	return a.size && !a.data[a.size - 1] && !memchr(a.data, 0, a.size - 1);
}

static inline uint32_t
slpi_rpc_open(struct slpi_rpc *s, struct slpi_rpc_arg name, struct slpi_rpc_arg mode)
{
	char key[200];
	const char *raw = (const char *)name.data;
	const char *how = (const char *)mode.data;
	struct slpi_rpc_file file = { 0 };
	uint32_t fd;

	if (!slpi_rpc_string(name) || !slpi_rpc_string(mode)) {
		return SLPI_RPC_BAD_PARAM;
	}
	if (strcmp(how, "r") == 0 || strcmp(how, "rb") == 0) {
		if (!slpi_registry_path(raw, name.size, key, sizeof(key))) {
			return SLPI_RPC_BAD_PARAM;
		}
	} else if (strcmp(how, "w") == 0 &&
	    (!strcmp(raw, "/mnt/vendor/persist/sensors/registry/registry/../temp.json") ||
	    !strcmp(raw, "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version"))) {
		/* The two scratch requests seen on K40. No path resolution, lookup or persistent write. */
		file.sink = true;
	} else {
		return SLPI_RPC_UNSUPPORTED;
	}
	for (fd = 0; fd < SLPI_RPC_FILES && (s->files[fd].data || s->files[fd].sink); fd++) {
	}
	if (fd == SLPI_RPC_FILES) {
		return SLPI_RPC_NO_MEMORY;
	}
	if (!file.sink) {
		file.data = s->link.lookup(s->link.root, key, &file.size);
		if (!file.data) {
			return SLPI_RPC_FAILED;
		}
	}
	s->files[fd] = file;
	slpi_rpc_primary(s, 4, fd, 0);
	return 0;
}

static inline uint32_t
slpi_rpc_apps_std(struct slpi_rpc *s, uint32_t scalars, uint32_t bytes)
{
	struct slpi_rpc_arg args[5];
	uint32_t method = (scalars >> 24) & 31, in = (scalars >> 16) & 255, out = (scalars >> 8) & 255;
	uint32_t words[3] = { 0 };
	struct slpi_rpc_file *file;
	uint32_t primary_size, count_out;

	if ((scalars & 0xe00000ffu) || !slpi_rpc_unpack(s->buffers->request, bytes, args, in)) {
		return SLPI_RPC_BAD_PARAM;
	}
	if (method == 0 || method == 19) {
		/* fopen, or fopen_with_env. Validate the extra strings but never follow a search path. */
		if (in != (method == 0 ? 3u : 5u) || out != 1 || args[0].size != (in - 1) * 4 ||
		    (method == 19 && (!slpi_rpc_string(args[1]) || !slpi_rpc_string(args[2])))) {
			return SLPI_RPC_BAD_PARAM;
		}
		for (uint32_t i = 1; i < in; i++) {
			uint32_t expected;

			memcpy(&expected, args[0].data + (i - 1) * 4, 4);
			if (expected != args[i].size) {
				return SLPI_RPC_BAD_PARAM;
			}
		}
		return slpi_rpc_open(s, args[in - 2], args[in - 1]);
	}
	if (method != 2 && method != 3 && method != 4 && method != 5 && method != 9 && method != 23) {
		return SLPI_RPC_UNSUPPORTED;
	}
	primary_size = method == 9 ? 12 : (method == 4 || method == 5) ? 8 : 4;
	count_out = method == 4 ? 2 : method == 5 ? 1 : 0;
	if (in != (method == 5 ? 2u : 1u) || out != count_out || args[0].size != primary_size) {
		return SLPI_RPC_BAD_PARAM;
	}
	memcpy(words, args[0].data, args[0].size);
	if (words[0] >= SLPI_RPC_FILES) {
		return SLPI_RPC_BAD_PARAM;
	}
	file = &s->files[words[0]];
	if (!file->data && !file->sink) {
		return SLPI_RPC_FAILED;
	}
	switch (method) {
	case 2:         /* fflush */
	case 23:        /* fsync */
		return 0;
	case 3:         /* fclose */
		memset(file, 0, sizeof(*file));
		return 0;
	case 4: {       /* fread: the second output has the requested length even at EOF */
		uint32_t want = words[1], got = file->size - file->offset;
		uint8_t *answer = s->buffers->answer;

		if (file->sink || want > SLPI_RPC_READ) {
			return SLPI_RPC_BAD_PARAM;
		}
		if (got > want) {
			got = want;
		}
		slpi_rpc_primary(s, 8, got, got < want);
		memcpy(answer + 16, &want, 4);
		s->previous[2] = 20;
		if (want) {
			memset(answer + 20, 0, 4);
			memcpy(answer + 24, file->data + file->offset, got);
			memset(answer + 24 + got, 0, want - got);
			s->previous[2] = 24 + want;
			file->offset += got;
		}
		return 0;
	}
	case 5:         /* fwrite: acknowledge only the exact size actually sent to a scratch handle */
		if (!file->sink || words[1] != args[1].size) {
			return SLPI_RPC_BAD_PARAM;
		}
		slpi_rpc_primary(s, 8, words[1], 0);
		return 0;
	case 9: {       /* fseek */
		uint32_t whence = words[2];
		int64_t base = whence == 0 ? 0 : whence == 1 ? file->offset : file->size;
		int64_t to = base + (int32_t)words[1];

		if (file->sink || whence > 2 || to < 0 || to > file->size) {
			return SLPI_RPC_BAD_PARAM;
		}
		file->offset = (uint32_t)to;
		return 0;
	}
	}
	return SLPI_RPC_UNSUPPORTED;
}

/* Send the previous answer and prepare exactly one reply. A transport
 * failure invalidates every handle. An invalid request gets no payload. */
static inline bool
slpi_rpc_step(struct slpi_rpc *s)
{
	uint32_t next[4] = { 0 };       /* context, handle, scalars, input length */

	if (!s || !s->buffers) {
		return false;
	}
	if (!s->link.next2(s->link.transport, s->previous, s->buffers->answer, next, s->buffers->request)) {
		slpi_rpc_stop(s);
		return false;
	}
	s->previous[0] = next[0];
	s->previous[2] = 0;
	s->previous[1] = next[1] == 1 ? slpi_rpc_apps_std(s, next[2], next[3]) : SLPI_RPC_UNSUPPORTED;
	return true;
}
#endif
