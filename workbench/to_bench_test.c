/* One parent batch contains two users. Reading the first user's entries must
 * leave the sibling directory name intact. No device or host files are used. */
#ifdef __clang__
#pragma clang diagnostic ignored "-Wincompatible-library-redeclaration"
#endif
#define main bench_main
#define errno bench_errno
#define open bench_open
#define close bench_close
#define lstat bench_lstat
#define getdirentries bench_entries
#define write bench_write
#include "../init/to_bench.c"
#undef main

int bench_errno;
static const char *const paths[] = {
	"cache", "cache/501", "cache/0", "cache/501/a.stage", "cache/501/b.stage", "cache/0/c.kernel"
};
static unsigned visited;

int
bench_open(const char *path, int flags, int mode)
{
	(void)flags;
	(void)mode;
	for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (strcmp(paths[i], path) == 0) {
			if (i >= 3) visited |= 1u << i;
			return (int)i;
		}
	}
	return -1;
}

int
bench_close(int fd)
{
	(void)fd;
	return 0;
}

int
bench_lstat(const char *path, struct stat *st)
{
	for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (strcmp(paths[i], path) == 0) {
			st->st_mode = i < 3 ? S_IFDIR : S_IFREG;
			st->st_size = 0;
			return 0;
		}
	}
	return -1;
}

ssize_t
bench_entries(int fd, void *mem, size_t capacity, off_t *position)
{
	static const char *const entries[][2] = { { "501", "0" }, { "a.stage", "b.stage" }, { "c.kernel", NULL } };
	struct dirent *batch = mem;

	if (fd < 0 || fd > 2 || capacity < 2 * sizeof(*batch)) return -1;
	if ((*position)++ != 0) return 0;
	size_t n = 0;
	while (n < 2 && entries[fd][n] != NULL) {
		const char *name = entries[fd][n];
		batch[n].d_reclen = sizeof(*batch);
		memcpy(batch[n].d_name, name, strlen(name) + 1);
		n++;
	}
	return (ssize_t)(n * sizeof(*batch));
}

ssize_t
bench_write(int fd, const void *data, size_t size)
{
	(void)fd;
	(void)data;
	return (ssize_t)size;
}

int
main(void)
{
	int files = 0;
	uint64_t bytes = 0;

	if (scan_dir(7, "cache", 1, &files, &bytes) != 0 || files != 3 || visited != 0x38 ||
	    bytes != 3 * 16 + strlen("a.stageb.stagec.kernel")) {
		printf("to_bench: visited mask %x, %d files\n", visited, files);
		return 1;
	}
	printf("to_bench: all three files from both users in the same batch\n");
	return 0;
}
