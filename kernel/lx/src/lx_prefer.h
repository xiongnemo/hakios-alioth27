/* A single join's choice of access point, shared by cached and live scans. */
#ifndef HAKIOS_LX_PREFER_H
#define HAKIOS_LX_PREFER_H

#include <stdbool.h>
#include <stdint.h>
#ifdef _KERNEL
#include <linux/string.h>
#else
#include <string.h>
#endif

/* Keep an association denial distinct from an authentication refusal,
 * station loss and every unsuccessful key exchange. */
enum { ANSWER_NONE, ANSWER_AUTHENTICATED, ANSWER_ASSOCIATED, ANSWER_REFUSED, ANSWER_GONE, ANSWER_ASSOC_REFUSED };

struct lx_preference {
	bool enabled;
	unsigned skipped;
	uint8_t refused[3][6];  /* at most three alternatives after the initial choice */
};

static inline bool
lx_prefer_unpinned(const uint8_t *pin)
{
	static const uint8_t any[6] = { 0 };
	return (memcmp(pin, any, sizeof(any)) == 0);
}

static inline bool
lx_prefer_enabled(bool qca6390, unsigned option, const uint8_t *pin)
{
	return (qca6390 && option == 1 && lx_prefer_unpinned(pin));
}

static inline bool
lx_prefer_skipped(const struct lx_preference *p, const uint8_t *sender)
{
	for (unsigned i = 0; i < p->skipped; ++i) {
		if (memcmp(sender, p->refused[i], sizeof(p->refused[i])) == 0) {
			return (true);
		}
	}
	return (false);
}

static inline bool
lx_prefer_match(const struct lx_preference *p, const uint8_t *wanted, unsigned length, const uint8_t *pin,
    const uint8_t *name, unsigned size, const uint8_t *sender)
{
	return (length && length == size && memcmp(name, wanted, length) == 0 &&
	    (lx_prefer_unpinned(pin) || memcmp(pin, sender, 6) == 0) && !lx_prefer_skipped(p, sender));
}

/* The K40's 16.5 band preference. Score alone changes, never the RSSI
 * reported to the network stack. Preserve scan order on an exact tie. */
static inline int
lx_prefer_score(const struct lx_preference *p, unsigned mhz, int signal)
{
	return (signal + (p->enabled && mhz >= 4900 && mhz < 5925 ? 15 : 0));
}

static inline bool
lx_prefer_skip(struct lx_preference *p, int answer, const uint8_t *sender)
{
	if (!p->enabled || answer != ANSWER_ASSOC_REFUSED || p->skipped >= sizeof(p->refused) / sizeof(p->refused[0]) ||
	    lx_prefer_skipped(p, sender)) {
		return (false);
	}
	memcpy(p->refused[p->skipped], sender, sizeof(p->refused[0]));
	p->skipped++;
	return (true);
}

#endif
