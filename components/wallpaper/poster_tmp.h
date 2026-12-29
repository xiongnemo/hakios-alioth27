/* PosterBoard's temporary version directories only. The caller supplies the
 * Objective-C id and SEL types so the actual retry loop runs in the host test. */
#ifndef HAKIOS_POSTER_TMP_H
#define HAKIOS_POSTER_TMP_H
#include <errno.h>
#include <stdbool.h>
#include <string.h>

static inline unsigned
pt_mode(const char *process, const char *args)
{
	const char key[] = "poster_tmp=";
	if (!process || strcmp(process, "PosterBoard") || !args) return 0;
	unsigned mode = 0;
	while (*args) {
		args += strspn(args, " \t\r\n");
		size_t n = strcspn(args, " \t\r\n");
		if (n >= sizeof(key) - 1 && !memcmp(args, key, sizeof(key) - 1)) {
			if (mode || n != sizeof(key) || (args[n - 1] != '1' && args[n - 1] != '2')) return 0;
			mode = (unsigned)(args[n - 1] - '0');
		}
		args += n;
	}
	return mode;
}

enum pt_kind { PT_NONE, PT_POSTER, PT_COCOA, PT_POSIX, PT_OTHER };
struct pt_error {
	enum pt_kind kind;
	long code;
};

/* Code 4 records the errno in the failure reason, followed by a path,
 * free space and pointers. Never print the string. Unknown formats stay
 * on the unmodified error path. */
static inline int
pt_errno(const char *s)
{
	const char *p = s ? strstr(s, "errno=") : NULL;
	if (!p || (p != s && p[-1] != ' ') || strcspn(s, "/") < (size_t)(p - s)) return 0;
	p += 6;
	unsigned n = 0;
	while (*p >= '0' && *p <= '9') {
		n = n * 10 + (unsigned)(*p++ - '0');
		if (n > 255) return 0;
	}
	return *p == ' ' ? (int)n : 0;
}

/* 24B119 reports parent creation directly, mkdtemp as PosterFoundation 4
 * (no underlying error), failed attributes as 5. A failed attribute write
 * may have left a directory. Never reuse it or relax its protection. */
static inline bool
pt_retry(struct pt_error top, struct pt_error cause)
{
	if (top.kind == PT_POSTER) {
		if (top.code != 4 || cause.kind != PT_POSIX) return false;
	} else if (top.kind != PT_COCOA && top.kind != PT_POSIX) return false;
	if (cause.kind == PT_NONE) cause = top;
	if (cause.kind == PT_POSIX)
		return cause.code == EEXIST || cause.code == ENOENT || cause.code == EINTR ||
		    cause.code == ESTALE || cause.code == EAGAIN;
	/* NSFileNoSuchFileError, NSFileReadNoSuchFileError, NSFileWriteFileExistsError */
	return cause.kind == PT_COCOA && (cause.code == 4 || cause.code == 260 || cause.code == 516);
}

typedef id (*pt_create_fn)(id, SEL, id, id, id *);
typedef bool (*pt_failure_fn)(id, unsigned);

/* Make a second *stock* call, with a fresh error and a fresh unique name.
 * The caller never sees an old error together with the new URL. */
static inline id
pt_directory(pt_create_fn create, pt_failure_fn failure, unsigned mode,
    id self, SEL sel, id parent, id prefix, id *out, bool *recovered)
{
	*recovered = false;
	if (!mode || !parent || !out) return create(self, sel, parent, prefix, out);
	for (unsigned attempt = 1; ; ++attempt) {
		id error = NULL;
		id url = create(self, sel, parent, prefix, &error);
		if (url) {
			*recovered = attempt == 2;
			*out = NULL;
			return url;
		}
		bool transient = failure(error, attempt);
		if (mode != 2 || attempt != 1 || !transient) {
			*out = error;
			return NULL;
		}
	}
}
#endif
