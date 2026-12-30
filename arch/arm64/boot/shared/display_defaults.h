/* Apply only the four validated display defaults of the selected board.
 * The finished XNU line is shared by the kernel and both user-space
 * clients. The picker and USB transport still check the original line. */
#ifndef HAKIOS_DISPLAY_DEFAULTS_H
#define HAKIOS_DISPLAY_DEFAULTS_H

static const char *
display_option(const char *line, const char *word)
{
	while (*line) {
		if (*line == ' ' || *line == '\t') { ++line; continue; }
		unsigned k = 0;
		while (word[k] && word[k] != '=' && line[k] == word[k]) ++k;
		/* A bare option also counts as supplied. Never override it. */
		if ((word[k] == '=' || !word[k]) &&
		    (!line[k] || line[k] == '=' || line[k] == ' ' || line[k] == '\t'))
			return line + k;
		while (*line && *line != ' ' && *line != '\t') ++line;
	}
	return NULL;
}

static int
display_defaults(char *line, unsigned room, const char *const words[4])
{
	unsigned end = 0, need = 0, add = 0;
	while (end < room && line[end]) ++end;
	if (end == room) return 0;
	const char *hwc = display_option(line, "fb_hwc");
	for (unsigned i = 0; i < 4 && words[i]; ++i) {
		if (display_option(line, words[i])) continue;
		/* A plane experiment needs the 60 Hz linear route. Do not suppress
		 * its startup with an implicit request for compression. */
		if (hwc && !(hwc[0] == '=' && hwc[1] == '0' &&
		    (!hwc[2] || hwc[2] == ' ' || hwc[2] == '\t')) &&
		    (display_option(words[i], "fb_ubwc") || display_option(words[i], "alioth_panel"))) continue;
		add |= 1u << i;
		if (end || need) ++need;
		for (const char *p = words[i]; *p; ++p) ++need;
	}
	/* Count the terminator before writing anything. Never truncate a
	 * caller's last word or apply a partial policy. */
	if (need >= room - end) return 0;
	for (unsigned i = 0; i < 4; ++i) {
		if (!(add & (1u << i))) continue;
		if (end) line[end++] = ' ';
		for (const char *p = words[i]; *p; ++p) line[end++] = *p;
	}
	line[end] = 0;
	return 1;
}
#endif
