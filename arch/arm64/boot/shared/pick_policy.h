/* Validate the whole child line, including the terminator, on both sides
 * of LoadImage. A timed RAM run can never acquire a writable disk. */
enum { PICK_RAM = 1, PICK_DATA = 2, PICK_ERROR_SECONDS = 6 };
/* Check the full chosen XNU range before the first read into it. */
static int
pick_window_free(uint64_t base, uint64_t n)
{
	return n && n <= UINT64_MAX - base &&
	    (base >= 0x9c000000ULL + 4320 * 2400 || base + n <= 0x9c000000ULL);
}

static int
pick_policy(const uint8_t *p, unsigned n, int *picture)
{
	static const char *const deny[] = {
		"ufs", "dsu_", "root_apfs", "var_", "rd=", "checkpoint=", "apfs_", "rootdev", "rootdevname", "root-dmg",
		"loader_return_after", "bootcpu"
	};
	if (n < 2 || n > 781 || p[n - 1]) return 0;
	int logo = -1, verbose = 0;
	int cpu = 0, timer = 0, ufs = 0, volume = 0, human = 0;
	/* A root alias in an unrelated token must not be accepted either.
	 * run.c also scans for the budget inside the line. */
	for (unsigned i = 0; i < n; i++) {
		if ((n - i >= 10 && !memcmp(p + i, "system_gsi", 10)) ||
		    (n - i >= 12 && !memcmp(p + i, "userdata_gsi", 12)) ||
		    (n - i >= 20 && i && p[i - 1] != ' ' && !memcmp(p + i, "loader_return_after=", 20)))
			return 0;
	}
	for (unsigned i = 0; i + 1 < n;) {
		if (p[i] == ' ') { i++; continue; }
		unsigned start = i;
		while (i + 1 < n && p[i] != ' ') {
			if (p[i] < 33 || p[i] > 126) return 0;
			i++;
		}
		unsigned token = start;
		while (start < i && p[start] == '-') start++;
		unsigned len = i - start;
		if (i - token == 2 && !memcmp(p + token, "-v", 2)) verbose = 1;
		if (len >= 9 && !memcmp(p + start, "boot_logo", 9)) {
			if (token != start || logo >= 0 || len != 11 || p[start + 9] != '=' ||
			    (p[start + 10] != '0' && p[start + 10] != '1')) return 0;
			logo = p[start + 10] - '0';
			continue;
		}
		if (start == token && len == 5 && !memcmp(p + start, "ufs=2", len)) {
			if (ufs++) return 0;
			continue;
		}
		if (start == token && len == sizeof("dsu_data=" D27_DATA_NAME) - 1 &&
		    !memcmp(p + start, "dsu_data=" D27_DATA_NAME, len)) {
			if (volume++) return 0;
			continue;
		}
		if (len >= 8 && !memcmp(p + start, "bootcpu=", 8)) {
			if (token != start || cpu++ || len != 9 || p[start + 8] != '7') return 0;
			continue;
		}
		if (len >= 20 && !memcmp(p + start, "loader_return_after=", 20)) {
			if (token != start || timer++ || len > 24 || len == 20) return 0;
			unsigned s = 0;
			for (unsigned j = start + 20; j < i; j++) {
				if (p[j] < '0' || p[j] > '9') return 0;
				s = s * 10 + p[j] - '0';
			}
			human = len == 21 && s == 0;
			if (!human && (s < 30 || s > 3600)) return 0;
			continue;
		}
		for (unsigned j = 0; j < sizeof(deny) / sizeof(deny[0]); j++) {
			unsigned k = 0;
			while (k < len && deny[j][k] && p[start + k] == deny[j][k]) k++;
			if (!deny[j][k]) return 0;
		}
	}
	if (!cpu || !timer || ufs != volume || human != volume) return 0;
	if (logo == 1 && (!human || verbose)) return 0;
	if (picture) *picture = logo == 1;
	return human ? PICK_DATA : PICK_RAM;
}

static int
pick_line(const uint8_t *p, unsigned n)
{
	return pick_policy(p, n, NULL);
}
