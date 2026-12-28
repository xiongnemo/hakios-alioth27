/* A single real query per wire operation can outlive the caller. State
 * transitions run under the owner's mutex. Times are monotonic. */
#ifndef HAKIOS_CHRONO_REPLY_H
#define HAKIOS_CHRONO_REPLY_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

enum cr_kind { CR_DATA, CR_CONTROL, CR_DESCRIPTOR, CR_COUNT };
enum cr_action { CR_BEGIN, CR_JOIN, CR_TIMEOUT, CR_REAL };
enum { CR_SECONDS = 2 };

static inline bool cr_requested(const char *process, const char *args)
{
	const char key[] = "chrono_repl=";
	if (!process || strcmp(process, "chronod") || !args) return false;
	unsigned count = 0;
	while (*args) {
		args += strspn(args, " \t\r\n");
		size_t n = strcspn(args, " \t\r\n");
		if (n >= sizeof(key) - 1 && !memcmp(args, key, sizeof(key) - 1)) {
			if (n != sizeof(key) || args[n - 1] != '1') return false;
			++count;
		}
		args += n;
	}
	return count == 1;
}

/* Return PCs of the two ReplicatorServices clients taking a remote target.
 * Only for the image UUID in inject_repl.m. In particular not Migration. */
static inline enum cr_kind cr_source(uintptr_t pc)
{
	if (pc == 0x2c8c || pc == 0x2864) return CR_DATA;
	if (pc == 0xb7a9c || pc == 0x20040) return CR_CONTROL;
	return CR_COUNT;
}

static inline bool cr_encoding(enum cr_kind k, const char *type)
{
	if (!type || (unsigned)k >= CR_COUNT) return false;
	if (k == CR_DESCRIPTOR)
		return !strcmp(type, "@32@0:8@16^@24") || !strcmp(type, "@\"NSData\"32@0:8@\"NSData\"16^@24");
	return !strcmp(type, "@24@0:8^@16") || !strcmp(type, "@\"NSData\"24@0:8^@16");
}

/* A second caller shares the first deadline, even on a permanently wedged
 * connection. Never replace a completed result, including an actual error. */
struct cr_flight {
	bool finished, expired;
	uint64_t valid_until;
};

static inline enum cr_action cr_action_for(const struct cr_flight *f, uint64_t now)
{
	if (!f) return CR_BEGIN;
	if (f->finished) return now < f->valid_until ? CR_REAL : CR_BEGIN;
	return f->expired ? CR_TIMEOUT : CR_JOIN;
}

static inline bool cr_timeout(struct cr_flight *f)
{
	if (f->finished || f->expired) return false;
	f->expired = true;
	return true;
}

static inline bool cr_complete(struct cr_flight *f, uint64_t now)
{
	f->finished = true;
	if (f->expired) f->valid_until = now + (uint64_t)CR_SECONDS * 1000000000;
	return f->expired;
}
#endif
