// SPDX-License-Identifier: MIT
// Use the same APFS transaction code as the kernel. Standard input is a read-only
// image. Output is the set of writes for a new image. Never open an image for writing.
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "apfs_fsw.h"

static struct apfs_w container;
static struct apfs_wvol volume;

static int
read_at(void *ctx, uint64_t off, void *buf, size_t n)
{
	(void)ctx;
	return pread(STDIN_FILENO, buf, n, (off_t)off) == (ssize_t)n ? 0 : EIO;
}

static int
emit(void *ctx, uint64_t off, const void *buf, size_t n)
{
	(void)ctx;
	return n == 4096 && fwrite(&off, sizeof(off), 1, stdout) && fwrite(buf, n, 1, stdout) ? 0 : EIO;
}

static void
require(int err, const char *what)
{
	if (err) {
		fprintf(stderr, "app_blocks %s: %s (%s)\n", what, strerror(err), container.why ? container.why : "");
		exit(1);
	}
}

static void
add(uint64_t parent, int dir, const char *name)
{
	struct stat st;
	uint64_t id;
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0 || fstat(fd, &st)) require(errno, name);
	if (S_ISDIR(st.st_mode)) {
		require(apfs_fs_mkdir(&volume, parent, name, 0755, &id), name);
		DIR *children = fdopendir(fd);
		if (children == NULL) require(errno, name);
		for (;;) {
			errno = 0;
			struct dirent *item = readdir(children);
			if (item == NULL) {
				require(errno, name);
				break;
			}
			if (strcmp(item->d_name, ".") && strcmp(item->d_name, "..")) add(id, fd, item->d_name);
		}
		closedir(children);
	} else {
		if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 1024 * 1024) require(EINVAL, name);
		require(apfs_fs_create(&volume, parent, name, st.st_mode & 0111 ? 0755 : 0644, &id), name);
		if (st.st_size) {
			size_t n = (size_t)st.st_size;
			void *bytes = malloc(n);
			if (bytes == NULL) require(ENOMEM, name);
			if (read(fd, bytes, n) != (ssize_t)n) require(EIO, name);
			require(apfs_fs_write(&volume, id, 0, bytes, n), name);
			free(bytes);
		}
		close(fd);
	}
}

int
main(int argc, char **argv)
{
	struct stat st;
	struct apfs_dev dev = { .read = read_at, .write = emit };
	uint64_t apps;
	uint8_t type;

	if (argc != 2 || strchr(argv[1], '/') || fstat(STDIN_FILENO, &st) || !S_ISREG(st.st_mode)) return 2;
	dev.size = (uint64_t)st.st_size;
	require(apfs_w_open(&container, &dev), "container");
	if (container.block_count * 4096 != dev.size) require(EINVAL, "image size");
	require(apfs_wvol_open(&container, 0, &volume), "volume");
	const struct apfs_superblock *sb = (const void *)volume.vsb;
	if (memcmp(apfs_wvol_name(&volume), "System", sizeof("System")) ||
	    memcmp(sb->apfs_formatted_by.id, "mkapfs.py (hakios)", sizeof("mkapfs.py (hakios)"))) {
		require(EINVAL, "expected a test System image from mkapfs.py");
	}
	/* The same local input must produce the same blocks in a dry run and a later copy. */
	volume.now = (uint64_t)st.st_mtime * 1000000000;
	require(apfs_fs_lookup(&volume, APFS_ROOT_DIR_INO_NUM, "Applications", 12, &apps, &type), "Applications");
	if (type != APFS_DT_DIR) require(ENOTDIR, "Applications");
	add(apps, AT_FDCWD, argv[1]);
	require(apfs_wvol_flush(&volume), "flush");
	require(apfs_w_commit(&container), "commit");
	apfs_wvol_close(&volume);
	apfs_w_close(&container);
	return fflush(stdout) == 0 ? 0 : 1;
}
