/* Two simultaneous clients may both find the parent absent. The first
 * attempt in the model loses mkdir. The next sees the parent. */
#include <assert.h>
#include <stdio.h>
typedef void *id;
typedef const char *SEL;
#include "../components/wallpaper/poster_tmp.h"

static char receiver, parent, prefix, url, old;
static unsigned calls, reports;
static struct pt_error failures[2], cause;

static id
create(id self, SEL selector, id path, id base, id *error)
{
	assert(self == &receiver && !strcmp(selector, "create") && path == &parent && base == &prefix);
	assert(calls < 2);
	struct pt_error *e = &failures[calls++];
	if (e->kind == PT_NONE) return &url;
	if (error) *error = e;
	return NULL;
}

static bool
failed(id error, unsigned attempt)
{
	++reports;
	assert(attempt == calls && attempt == reports && error == &failures[attempt - 1]);
	return pt_retry(*(struct pt_error *)error, cause);
}

static unsigned checked;
static void
check(unsigned mode, struct pt_error first, struct pt_error under, struct pt_error second,
    bool success, unsigned count)
{
	id error = &old;
	bool recovered = true;
	calls = reports = 0;
	failures[0] = first;
	failures[1] = second;
	cause = under;
	id value = pt_directory(create, failed, mode, &receiver, "create", &parent, &prefix, &error, &recovered);
	assert(calls == count && reports == (mode ? count - success : 0));
	assert(recovered == (success && count == 2));
	if (success) assert(value == &url && error == NULL);
	else assert(!value && error == &failures[count - 1]);
	++checked;
}

int main(void)
{
	const struct pt_error ok = {0}, mkdir = {PT_COCOA, 516}, unique = {PT_POSTER, 4};
	const struct pt_error full = {PT_POSIX, ENOSPC}, deny = {PT_POSIX, EACCES};
	const struct pt_error attributes = {PT_POSTER, 5}, missing = {PT_POSIX, ENOENT};

	assert(!pt_mode("SpringBoard", "poster_tmp=2"));
	assert(!pt_mode("PosterBoard", NULL));
	assert(!pt_mode("PosterBoard", "other_poster_tmp=1 foo=poster_tmp=2"));
	assert(!pt_mode("PosterBoard", "poster_tmp=20"));
	assert(!pt_mode("PosterBoard", "poster_tmp=0 poster_tmp=2"));
	assert(!pt_mode("PosterBoard", "poster_tmp=1 poster_tmp=1"));
	assert(pt_mode("PosterBoard", "metal=1 poster_tmp=1") == 1);
	assert(pt_mode("PosterBoard", "\tposter_tmp=2  metal=1") == 2);
	assert(pt_errno("errno=2 (x)") == 2);
	assert(pt_errno("failure errno=17 (...)") == 17);
	assert(!pt_errno(NULL) && !pt_errno("unrelated"));
	assert(!pt_errno("errno=-1 ") && !pt_errno("errno=9999999999 "));
	assert(!pt_errno("errno=4") && !pt_errno("errno=2x "));
	assert(!pt_errno("othererrno=5 ") && !pt_errno("/tmp/ errno=2 "));
	check(0, mkdir, ok, ok, false, 1);
	check(1, mkdir, ok, ok, false, 1);
	check(2, ok, ok, ok, true, 1);
	check(2, mkdir, ok, ok, true, 2);
	check(2, mkdir, missing, ok, true, 2);
	check(2, unique, ok, ok, false, 1);
	check(2, unique, missing, ok, true, 2);
	check(2, missing, ok, ok, true, 2);
	check(2, mkdir, ok, full, false, 2);
	check(2, unique, missing, unique, false, 2);
	check(2, full, ok, ok, false, 1);
	check(2, deny, ok, ok, false, 1);
	check(2, mkdir, deny, ok, false, 1);
	check(2, unique, full, ok, false, 1);
	check(2, attributes, missing, ok, false, 1);
	check(2, (struct pt_error){PT_OTHER, 4}, ok, ok, false, 1);
	check(2, (struct pt_error){PT_COCOA, 260}, ok, ok, true, 2);
	check(2, (struct pt_error){PT_POSIX, EINTR}, ok, ok, true, 2);
	check(2, (struct pt_error){PT_POSIX, EEXIST}, ok, ok, true, 2);

	calls = reports = 0;
	bool recovered = true;
	assert(!pt_directory(create, failed, 2, &receiver, "create", &parent, &prefix, NULL, &recovered));
	assert(calls == 1 && reports == 0 && !recovered);
	printf("poster_tmp_test: %u directory cases, errno parsing, null error pointer and 8 argument checks OK\n", checked);
}
