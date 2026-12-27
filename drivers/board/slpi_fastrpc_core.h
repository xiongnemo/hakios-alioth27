/*
 * K40 SLPI's adsp_listener next2, after the caller has completed init2.
 * One caller per session, one synchronous exchange per step. The caller
 * supplies a private workspace (off the kernel stack), its own transport
 * and a read-only snapshot of fw/sensors/. No ADSP state is shared.
 *
 * The image callback must look up an exact manifest key and lend immutable
 * bytes until the session stops. It never receives the DSP's raw name.
 * Served are what this DSP was seen to ask for on the 16.5 port of the phone
 * (some 2,350 calls a start): remotectl's open of "apps_std" and close, and of
 * apps_std the reading of files, the listing of its two directories, stat, and
 * the registry's temporary file, whose bytes are taken and dropped and whose
 * new name is agreed to and forgotten. Nothing it asks for changes the snapshot,
 * the phone's storage or our memory: no other interface is given to it.
 */
#ifndef _HAKIOS_SLPI_FASTRPC_CORE_H
#define _HAKIOS_SLPI_FASTRPC_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "slpi_registry_core.h"

enum {
	SLPI_RPC_FAILED = 1, SLPI_RPC_NO_MEMORY = 2, SLPI_RPC_BAD_PARAM = 14, SLPI_RPC_UNSUPPORTED = 20,
	SLPI_RPC_INPUT = 4096, SLPI_RPC_READ = 248 * 1024, SLPI_RPC_FILES = 32, SLPI_RPC_KEY = 192,
	SLPI_RPC_ENTRY = 4 + 256 + 4,           /* readdir's answer: an inode, a name, "that was the last" */
	SLPI_RPC_STAT = 96, SLPI_RPC_REMOTECTL = 0, SLPI_RPC_APPS_STD = 1
};
#define SLPI_RPC_NO_INTERFACE   ((uint32_t)-5)  /* remotectl's answer for a name we have no interface of */
#define SLPI_RPC_SCRATCH        "/mnt/vendor/persist/sensors/registry/registry/../temp.json"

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
	/* The next name in the directory `key', from *cursor on (0 at first); false when there is none, or no such directory. */
	bool (*list)(const void *root, const char *key, uint32_t *cursor, char *name, size_t room);
};

struct slpi_rpc_file {
	const uint8_t *data;
	uint32_t size, offset;          /* of a directory: how far it has been listed */
	bool sink, directory;
	char key[SLPI_RPC_KEY];         /* a directory's */
};

struct slpi_rpc {
	struct slpi_rpc_link link;
	struct slpi_rpc_buffers *buffers;
	struct slpi_rpc_file files[SLPI_RPC_FILES];
	uint32_t previous[4];           /* context, result, packed length, request capacity */
	/* for the log: how many were answered, with an error, and not served at all, that one's handle and scalars; the
	 * name that was not found, the DSP's own (in the request, until the next step), or NULL */
	uint32_t calls, failed, unserved, handle, scalars;
	const char *absent;
	uint32_t bytes, sizes[3];       /* of the call it did not serve: its length, and its first inputs' (~0: not there) */
};

struct slpi_rpc_arg {
	const uint8_t *data;
	uint32_t size;
};

/* The caller zero-initialises a session once. Do not replace a live link with another. */
static inline bool
slpi_rpc_begin(struct slpi_rpc *s, const struct slpi_rpc_link *link, struct slpi_rpc_buffers *buffers)
{
	if (!s || s->buffers || !link || !link->transport || !link->next2 || !link->root || !link->lookup || !link->list || !buffers) {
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
	return true;            /* (what the DSP sends after its last argument is nobody's) */
}

/* A primary output occupies one packed argument: one word or two, or the first two of a longer one. */
static inline void
slpi_rpc_primary(struct slpi_rpc *s, uint32_t size, uint32_t first, uint32_t second)
{
	uint32_t primary[4] = { size, 0, first, second };

	memcpy(s->buffers->answer, primary, sizeof(primary));
	s->previous[2] = 8 + size;
}

/* The output after a primary one of `size' bytes: `want' bytes, zeroed, or NULL where there is no room for them. */
static inline uint8_t *
slpi_rpc_second(struct slpi_rpc *s, uint32_t size, uint32_t want)
{
	uint32_t at = 8 + ((size + 3) & ~3u), data = (at + 4 + 7) & ~7u;
	uint8_t *answer = s->buffers->answer;

	if (want > SLPI_RPC_READ || data + want > sizeof(s->buffers->answer)) {
		return NULL;
	}
	memcpy(answer + at, &want, 4);
	s->previous[2] = at + 4;
	if (want) {
		memset(answer + at + 4, 0, data - at - 4 + want);
		s->previous[2] = data + want;
	}
	return answer + data;
}

/* One zeroed primary output of `size' bytes, for one longer than two words. */
static inline uint8_t *
slpi_rpc_long(struct slpi_rpc *s, uint32_t size)
{
	slpi_rpc_primary(s, size, 0, 0);
	memset(s->buffers->answer + 8, 0, size);
	return s->buffers->answer + 8;
}

static inline bool
slpi_rpc_string(struct slpi_rpc_arg a)
{
	return a.size && !a.data[a.size - 1];   /* (the text ends at its first zero; the DSP may send more of them) */
}

/* A free handle, or SLPI_RPC_FILES. */
static inline uint32_t
slpi_rpc_free(const struct slpi_rpc *s)
{
	uint32_t fd = 0;

	while (fd < SLPI_RPC_FILES && (s->files[fd].data || s->files[fd].sink || s->files[fd].directory)) {
		fd++;
	}
	return fd;
}

/* A name of the DSP's that is a string but no file of ours: what a file system says, and the DSP goes on without it (it
 * asks for a library, oemconfig.so, that this phone's Android has not either). */
static inline uint32_t
slpi_rpc_absent(struct slpi_rpc *s, struct slpi_rpc_arg name)
{
	s->absent = (const char *)name.data;
	return SLPI_RPC_FAILED;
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
			return slpi_rpc_absent(s, name);
		}
	} else if (strcmp(how, "w") == 0 && (!strcmp(raw, SLPI_RPC_SCRATCH) ||
	    !strcmp(raw, "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version"))) {
		/* The two scratch requests seen on K40. No path resolution, lookup or persistent write. */
		file.sink = true;
	} else {
		return SLPI_RPC_UNSUPPORTED;
	}
	fd = slpi_rpc_free(s);
	if (fd == SLPI_RPC_FILES) {
		return SLPI_RPC_NO_MEMORY;
	}
	if (!file.sink) {
		file.data = s->link.lookup(s->link.root, key, &file.size);
		if (!file.data) {
			return slpi_rpc_absent(s, name);
		}
	}
	s->files[fd] = file;
	slpi_rpc_primary(s, 4, fd, 0);
	return 0;
}

/* opendir (into a handle), and stat of a file or of a directory: mode, one link and the size where STAT has them. */
static inline uint32_t
slpi_rpc_look(struct slpi_rpc *s, struct slpi_rpc_arg name, bool open)
{
	char key[SLPI_RPC_KEY], first[256];
	uint32_t cursor = 0, size = 0, fd, mode, links = 1;
	const uint8_t *data;
	uint64_t wide;
	uint8_t *out;
	bool directory;

	if (!slpi_rpc_string(name)) {
		return SLPI_RPC_BAD_PARAM;
	}
	if (!slpi_registry_path((const char *)name.data, name.size, key, sizeof(key))) {
		return slpi_rpc_absent(s, name);
	}
	data = open ? NULL : s->link.lookup(s->link.root, key, &size);
	directory = !data && s->link.list(s->link.root, key, &cursor, first, sizeof(first));
	if (!data && !directory) {
		return slpi_rpc_absent(s, name);
	}
	if (open) {
		fd = slpi_rpc_free(s);
		if (fd == SLPI_RPC_FILES) {
			return SLPI_RPC_NO_MEMORY;
		}
		memset(&s->files[fd], 0, sizeof(s->files[fd]));
		s->files[fd].directory = true;
		memcpy(s->files[fd].key, key, sizeof(key));
		slpi_rpc_primary(s, 8, fd, 0);          /* (a directory's handle is 64 bits) */
		return 0;
	}
	out = slpi_rpc_long(s, SLPI_RPC_STAT);
	mode = directory ? 0040755 : 0100644;           /* (as the 16.5 port tells it; writing is refused all the same) */
	wide = directory ? 0 : size;
	memcpy(out + 24, &mode, 4);
	memcpy(out + 28, &links, 4);
	memcpy(out + 40, &wide, 8);
	return 0;
}

/* What each method of apps_std that is served takes and gives: input and output buffers, bytes of the primary input. */
static inline bool
slpi_rpc_shape(uint32_t method, uint32_t in, uint32_t out, uint32_t primary)
{
	static const struct {
		uint8_t method, in, out, primary;
	} shapes[] = {
		{ 0, 3, 1, 8 }, { 19, 5, 1, 16 },                       /* fopen, fopen_with_env */
		{ 2, 1, 0, 4 }, { 3, 1, 0, 4 }, { 4, 1, 2, 8 }, { 5, 2, 1, 8 },   /* fflush, fclose, fread, fwrite */
		{ 8, 1, 1, 4 }, { 9, 1, 0, 12 }, { 10, 1, 1, 4 }, { 11, 1, 0, 4 }, { 12, 1, 1, 4 },
		                                                        /* ftell, fseek, flen, rewind, feof */
		{ 23, 1, 0, 4 }, { 26, 2, 1, 4 }, { 27, 1, 0, 8 }, { 28, 1, 1, 8 }, /* fsync, opendir, closedir, readdir */
		{ 31, 2, 1, 8 }, { 32, 1, 0, 12 }, { 33, 3, 0, 12 },    /* stat, ftrunc, frename: the method's number first */
	};

	for (uint32_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
		if (shapes[i].method == method) {
			return in == shapes[i].in && out == shapes[i].out && primary == shapes[i].primary;
		}
	}
	return false;
}

static inline bool
slpi_rpc_served(uint32_t method)
{
	return method <= 5 ? method != 1 : (method >= 8 && method <= 12) || method == 19 || method == 23 ||
	       (method >= 26 && method <= 28) || (method >= 31 && method <= 33);
}

static inline uint32_t
slpi_rpc_apps_std(struct slpi_rpc *s, uint32_t scalars, uint32_t bytes)
{
	struct slpi_rpc_arg args[5];
	uint32_t method = (scalars >> 24) & 31, in = (scalars >> 16) & 255, out = (scalars >> 8) & 255;
	uint32_t words[4] = { 0 }, at = 0;
	struct slpi_rpc_file *file;

	if ((scalars & 0xe00000ffu) || !slpi_rpc_unpack(s->buffers->request, bytes, args, in)) {
		return SLPI_RPC_BAD_PARAM;
	}
	if (method == 31) {     /* a method numbered 31 and up says its number in the first word */
		if (!in || args[0].size < 4) {
			return SLPI_RPC_BAD_PARAM;
		}
		memcpy(&method, args[0].data, 4);
		at = 1;
		if (method < 31) {
			return SLPI_RPC_BAD_PARAM;
		}
	}
	if (!slpi_rpc_served(method)) {
		return SLPI_RPC_UNSUPPORTED;
	}
	if (!in || !slpi_rpc_shape(method, in, out, args[0].size)) {
		return SLPI_RPC_BAD_PARAM;
	}
	memcpy(words, args[0].data, args[0].size);
	/* (a string's length is told in the primary input and again with its bytes: only what came is used) */
	switch (method) {
	case 19:        /* the variable and the delimiter of a search path: strings, and never followed */
		if (!slpi_rpc_string(args[1]) || !slpi_rpc_string(args[2])) {
			return SLPI_RPC_BAD_PARAM;
		}
		return slpi_rpc_open(s, args[3], args[4]);
	case 0:
		return slpi_rpc_open(s, args[1], args[2]);
	case 26:
	case 31:
		return slpi_rpc_look(s, args[1], method == 26);
	case 33:        /* the scratch file given its lasting name: agreed to, and nothing is kept of either */
		if (!slpi_rpc_string(args[1]) || !slpi_rpc_string(args[2])) {
			return SLPI_RPC_BAD_PARAM;
		}
		return strcmp((const char *)args[1].data, SLPI_RPC_SCRATCH) == 0 ? 0 : SLPI_RPC_UNSUPPORTED;
	default:
		break;
	}
	/* the rest name a handle; a directory's has 64 bits */
	if (words[at] >= SLPI_RPC_FILES || ((method == 27 || method == 28) && words[1] != 0)) {
		return SLPI_RPC_BAD_PARAM;
	}
	file = &s->files[words[at]];
	if (!file->data && !file->sink && !file->directory) {
		return SLPI_RPC_FAILED;
	}
	if (file->directory != (method == 27 || method == 28)) {
		return SLPI_RPC_BAD_PARAM;
	}
	switch (method) {
	case 2:         /* fflush */
	case 23:        /* fsync */
		return 0;
	case 32:        /* ftrunc: of the scratch file, which has no bytes */
		return file->sink ? 0 : SLPI_RPC_BAD_PARAM;
	case 3:         /* fclose */
	case 27:        /* closedir */
		memset(file, 0, sizeof(*file));
		return 0;
	case 4: {       /* fread: the second output has the requested length even at EOF */
		uint32_t want = words[1], got = file->size - file->offset;
		uint8_t *to;

		if (file->sink || want > SLPI_RPC_READ) {
			return SLPI_RPC_BAD_PARAM;
		}
		if (got > want) {
			got = want;
		}
		slpi_rpc_primary(s, 8, got, got < want);
		to = slpi_rpc_second(s, 8, want);
		if (!to) {
			s->previous[2] = 0;
			return SLPI_RPC_NO_MEMORY;
		}
		if (want) {
			memcpy(to, file->data + file->offset, got);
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
	case 8:         /* ftell */
		slpi_rpc_primary(s, 4, file->offset, 0);
		return 0;
	case 10:        /* flen, 64 bits */
		slpi_rpc_primary(s, 8, file->size, 0);
		return 0;
	case 11:        /* rewind */
		file->offset = 0;
		return 0;
	case 12:        /* feof */
		slpi_rpc_primary(s, 4, file->offset >= file->size, 0);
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
	case 28: {      /* readdir */
		uint8_t *out_entry = slpi_rpc_long(s, SLPI_RPC_ENTRY);
		uint32_t last = 1;

		if (!s->link.list(s->link.root, file->key, &file->offset, (char *)out_entry + 4, 256)) {
			memset(out_entry, 0, SLPI_RPC_ENTRY);
			memcpy(out_entry + 260, &last, 4);
		}
		return 0;
	}
	}
	return SLPI_RPC_UNSUPPORTED;
}

/* The DSP asks for an interface of ours by its name, and gives it back: apps_std, and no other. */
static inline uint32_t
slpi_rpc_remotectl(struct slpi_rpc *s, uint32_t scalars, uint32_t bytes)
{
	struct slpi_rpc_arg args[5];
	uint32_t method = (scalars >> 24) & 31, in = (scalars >> 16) & 255, out = (scalars >> 8) & 255;
	uint32_t words[2], size;

	if ((scalars & 0xe00000ffu) || !slpi_rpc_unpack(s->buffers->request, bytes, args, in)) {
		return SLPI_RPC_BAD_PARAM;
	}
	if (method > 1) {
		return SLPI_RPC_UNSUPPORTED;
	}
	if (in < (method == 0 ? 2u : 1u) || out != 2 || args[0].size < sizeof(words)) {
		return SLPI_RPC_BAD_PARAM;
	}
	memcpy(words, args[0].data, sizeof(words));     /* open: the name's length, the room for an error's text; close: a handle, the room */
	if (method == 0) {
		/* (the length is the DSP's own word for the name; the name is what came with it) */
		if (!slpi_rpc_string(args[1])) {
			return SLPI_RPC_BAD_PARAM;
		}
		if (strcmp((const char *)args[1].data, "apps_std") != 0) {
			return SLPI_RPC_NO_INTERFACE;
		}
	}
	size = method == 0 ? 8 : 4;             /* {the handle, no error}, or {no error} */
	slpi_rpc_primary(s, size, method == 0 ? SLPI_RPC_APPS_STD : 0, 0);
	if (!slpi_rpc_second(s, size, words[1])) {
		s->previous[2] = 0;
		return SLPI_RPC_NO_MEMORY;
	}
	return 0;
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
	s->absent = NULL;
	s->previous[1] = next[1] == SLPI_RPC_APPS_STD ? slpi_rpc_apps_std(s, next[2], next[3]) :
	    next[1] == SLPI_RPC_REMOTECTL ? slpi_rpc_remotectl(s, next[2], next[3]) : SLPI_RPC_UNSUPPORTED;
	s->calls++;
	s->failed += s->previous[1] != 0;
	if (s->previous[1] != 0 && !s->absent) {
		s->unserved++;
		s->handle = next[1];
		s->scalars = next[2];
		s->bytes = next[3];
		/* how long its first inputs are, for the log: never what is in them */
		struct slpi_rpc_arg args[5] = { { NULL, 0 } };
		uint32_t in = (next[2] >> 16) & 255;
		bool whole = slpi_rpc_unpack(s->buffers->request, next[3], args, in < 5 ? in : 5);

		for (uint32_t i = 0; i < 3; i++) {
			s->sizes[i] = whole && i < in ? args[i].size : ~0u;
		}
	}
	return true;
}
#endif
