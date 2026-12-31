/* Shared by the static init and the optional observer. XNU consumes rd.
 * The spelling of a boot argument can veto, never establish, a RAM root. */
#ifndef HAKIOS_CC_TRIAL_H
#define HAKIOS_CC_TRIAL_H

#define CC_INVENTORY_OK 77 /* never accept an older observer's generic exit(0) */

static int
cc_trial_args(const char *line)
{
	static const char *const need[] = {"cc_probe=1", "mdm=7", "mdm_probe=1", "mdm_probe_serial=1",
	    "dt_baseband=1", "mdm_match=1", "mdm_qmux=1", "rd=md0"};
	static const char *const refuse[] = {"dsu_data", "dsu_format", "dsu_probe", "root_apfs",
	    "var_apfs", "var_store", "ufs", "ufs_write"};
	unsigned seen = 0;
	const unsigned count = sizeof(need) / sizeof(need[0]);
	while (*line) {
		while (*line == ' ' || *line == '\t') line++;
		const char *p = line;
		while (*line && *line != ' ' && *line != '\t') line++;
		size_t n = (size_t)(line - p), k = 0;
		while (k < n && p[k] != '=') k++;
		for (unsigned i = 0; i < sizeof(refuse) / sizeof(refuse[0]); i++) {
			if (strlen(refuse[i]) == k && !memcmp(p, refuse[i], k)) return 0;
		}
		for (unsigned i = 0; i < count; i++) {
			if (k >= strlen(need[i]) || need[i][k] != '=' || memcmp(p, need[i], k)) continue;
			if ((seen & (1u << i)) || n != strlen(need[i]) || memcmp(p, need[i], n)) return 0;
			seen |= 1u << i;
		}
	}
	unsigned required = (1u << (count - 1)) - 1; /* rd may already be gone */
	return (seen & required) == required;
}

#ifndef CC_WATCH_TEST
static int
cc_trial_ram(void)
{
	struct stat root, small, md0, md1;
	return !lstat("/", &root) && (root.st_mode & S_IFMT) == S_IFDIR &&
	    !lstat("/hakios", &small) && (small.st_mode & S_IFMT) == S_IFDIR &&
	    !lstat("/dev/md0", &md0) && (md0.st_mode & S_IFMT) == S_IFBLK &&
	    !lstat("/dev/md1", &md1) && (md1.st_mode & S_IFMT) == S_IFBLK &&
	    md0.st_rdev != 0 && md0.st_rdev != -1 && md1.st_rdev != 0 && md1.st_rdev != -1 &&
	    root.st_dev == md0.st_rdev && small.st_dev == md1.st_rdev && root.st_dev != small.st_dev;
}
#endif
#endif
