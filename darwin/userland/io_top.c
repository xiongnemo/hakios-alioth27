/*
 * io_top [SECONDS [COUNT]]: which processes write the most. IO_TOP=1 puts it into the image; it never runs by itself.
 *
 * With SECONDS 0 (the default) every process's writes since it began, else what each wrote within that time: the bytes its
 * files changed in the page cache (logical) and the bytes that went to a device in its name. Then the data volume's own
 * counters (kern.apfs_rw) and the flash's (kern.hakios.ufs_var_*). Process names and numbers alone, no file names.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>

int proc_listallpids(void *buffer, int size);
int proc_name(int pid, void *buffer, uint32_t size);
int proc_pid_rusage(int pid, int flavor, rusage_info_t *buffer);

#define PIDS 2048

struct row {
	int pid;
	uint64_t logical, device, read;
	char name[40];
};

static int
look(struct row *rows)
{
	static int pids[PIDS];
	int n = proc_listallpids(pids, sizeof(pids)), kept = 0;

	for (int i = 0; i < n && i < PIDS; i++) {
		struct rusage_info_v4 u;

		memset(&u, 0, sizeof(u));
		if (pids[i] <= 0 || proc_pid_rusage(pids[i], RUSAGE_INFO_V4, (rusage_info_t *)&u) != 0) {
			continue;
		}
		rows[kept] = (struct row){ .pid = pids[i], .logical = u.ri_logical_writes, .device = u.ri_diskio_byteswritten,
			.read = u.ri_diskio_bytesread };
		if (proc_name(pids[i], rows[kept].name, sizeof(rows[kept].name)) <= 0) {
			strlcpy(rows[kept].name, "?", sizeof(rows[kept].name));
		}
		kept++;
	}
	return kept;
}

static int
most(const void *a, const void *b)
{
	const struct row *x = a, *y = b;
	uint64_t p = x->logical > x->device ? x->logical : x->device, q = y->logical > y->device ? y->logical : y->device;

	return p < q ? 1 : p > q ? -1 : 0;
}

static void
counter(const char *name)
{
	uint64_t v = 0;
	size_t size = sizeof(v);

	if (sysctlbyname(name, &v, &size, NULL, 0) == 0) {
		printf("io-top: %s %llu\n", name, (unsigned long long)v);
	}
}

int
main(int argc, char **argv)
{
	static struct row before[PIDS], now[PIDS];
	static char text[8192];
	int seconds = argc > 1 ? atoi(argv[1]) : 0, count = argc > 2 ? atoi(argv[2]) : 20, had = 0, n;
	uint64_t logical = 0, device = 0;
	size_t size = sizeof(text) - 1;

	if (seconds > 0) {
		had = look(before);
		sleep((unsigned)seconds);
	}
	n = look(now);
	for (int i = 0; i < n; i++) {
		for (int j = 0; j < had; j++) {
			if (before[j].pid == now[i].pid && now[i].logical >= before[j].logical && now[i].device >= before[j].device) {
				now[i].logical -= before[j].logical, now[i].device -= before[j].device;
				now[i].read -= now[i].read >= before[j].read ? before[j].read : now[i].read;
				break;
			}
		}
		logical += now[i].logical, device += now[i].device;
	}
	qsort(now, (size_t)n, sizeof(now[0]), most);
	printf("io-top: %d processes, %s %d s: %llu KB changed, %llu KB to a device\n", n, seconds > 0 ? "within" : "since each began,",
	    seconds, (unsigned long long)logical / 1024, (unsigned long long)device / 1024);
	for (int i = 0; i < n && i < count; i++) {
		if (now[i].logical == 0 && now[i].device == 0) {
			break;
		}
		printf("io-top: %8llu KB changed %8llu KB to a device %8llu KB read  %s[%d]\n", (unsigned long long)now[i].logical / 1024,
		    (unsigned long long)now[i].device / 1024, (unsigned long long)now[i].read / 1024, now[i].name, now[i].pid);
	}
	if (sysctlbyname("kern.apfs_rw", text, &size, NULL, 0) == 0) {
		int line = 0;

		text[size < sizeof(text) ? size : sizeof(text) - 1] = '\0';
		for (char *at = strtok(text, "\n"); at != NULL && line < 6; at = strtok(NULL, "\n"), line++) {
			printf("io-top: %.700s\n", at);
		}
	}
	counter("kern.hakios.ufs_var_writes");
	counter("kern.hakios.ufs_var_write_bytes");
	counter("kern.hakios.ufs_var_flushes");
	return 0;
}
