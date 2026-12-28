/* SPDX-License-Identifier: MIT
 * 24B119 staging compatibility. A client selection, never an authorization.
 * All arguments to these helpers are borrowed. No allocation or vnode lookup
 * is allowed under the mount spin lock. */
#ifndef HAKIOS_RAMFS_INSTALL_H
#define HAKIOS_RAMFS_INSTALL_H

static inline bool
rf_inst_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* rd=md0 can already have been blanked. The returned mount must separately
 * be the in-memory /private/var. Reject ambiguous or persistent layouts. */
static inline bool
rf_inst_args(const char *p)
{
	unsigned enabled = 0, trial = 0, root = 0;
	if (!p) return false;
	while (*p) {
		while (rf_inst_space(*p)) p++;
		const char *word = p;
		while (*p && *p != '=' && !rf_inst_space(*p)) p++;
		const size_t key = (size_t)(p - word);
		while (*p && !rf_inst_space(*p)) p++;
		const size_t n = (size_t)(p - word);
#define RF_KEY(s) (key == sizeof(s) - 1 && !memcmp(word, s, sizeof(s) - 1))
		if (RF_KEY("var_apfs") || RF_KEY("root_apfs") || RF_KEY("var_store")) return false;
		if (RF_KEY("rd") && (n != 6 || memcmp(word, "rd=md0", 6) || ++root != 1)) return false;
		if (RF_KEY("ramfs_install") && (n != key + 2 || word[key + 1] != '1' || ++enabled != 1)) return false;
		if (RF_KEY("ipa_test") && (n != key + 2 || (word[key + 1] != '1' && word[key + 1] != '2') ||
		    ++trial != 1)) return false;
#undef RF_KEY
	}
	return enabled == 1 && trial == 1;
}

/* p_name is limited to 32 characters. In particular a prefix comparison
 * alone would include unrelated helpers. Use the build's LC_UUID as well.
 * These public executable version IDs have no relation to the volume UUID. */
static inline unsigned
rf_inst_client(bool enabled, const char *mountpoint, const char *name, const unsigned char *image)
{
	static const struct {
		const char *name;
		unsigned char uuid[16];
	} clients[] = {
		{"com.apple.MobileInstallationHelp",
		    {0x1e,0x13,0xf8,0xa6,0x7f,0xff,0x3f,0xb2,0x9c,0x6e,0x1f,0xd2,0xb0,0x47,0x70,0x2b}},
		{"installd",
		    {0x38,0x4c,0x90,0x4b,0xf5,0x40,0x3e,0x5e,0x9f,0x23,0xf1,0x6a,0x7c,0x00,0x59,0xc5}},
		{"installcoordinationd",
		    {0x2b,0x81,0xc2,0xf2,0xda,0x77,0x36,0x6b,0xb4,0xe2,0x84,0xc3,0x76,0x8c,0x61,0x82}},
	};
	if (!enabled || !mountpoint || strcmp(mountpoint, "/private/var") || !name || !image) return 0;
	for (unsigned i = 0; i < sizeof(clients) / sizeof(clients[0]); i++) {
		if (!strcmp(name, clients[i].name) && !memcmp(image, clients[i].uuid, 16)) return 1u << i;
	}
	return 0;
}
#endif
