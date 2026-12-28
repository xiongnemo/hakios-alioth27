#ifndef HAKIOS_INSTALL27_H
#define HAKIOS_INSTALL27_H

#include <stdbool.h>
#include <string.h>

/* Two private, disjoint trials. Do not accept truncated or duplicate keys. The kernel blanks rd=md0 in kern.bootargs once it
 * has the root, so its absence says nothing; another root device is refused. That /private/var is the ramfs is asked apart. */
static inline bool ipa_requested(const char *args, unsigned trial)
{
    if (!args || (trial != 1 && trial != 2)) return false;
    unsigned runs = 0, ram = 0;
    const char *ws = " \t\n\r";
    for (const char *p = args; *p;) {
        p += strspn(p, ws);
        size_t n = strcspn(p, ws);
        if (!n) break;
        size_t key = 0;
        while (key < n && p[key] != '=') ++key;
#define KEY(s) (key == sizeof(s)-1 && !memcmp(p, s, sizeof(s)-1))
        if (KEY("root_apfs") || KEY("var_apfs") || KEY("var_store")) return false;
        if (KEY("rd")) {
            if (n != 6 || memcmp(p, "rd=md0", 6)) return false;
            ++ram;
        }
        if (KEY("ipa_test")) {
            if (n != key + 2 || p[key+1] != '0' + (int)trial) return false;
            ++runs;
        }
#undef KEY
        p += n;
    }
    return runs == 1 && ram <= 1;
}

struct ipa_record {
    bool installed, placeholder, matches_id, user, version, bundle, data;
};

static inline bool ipa_verified(struct ipa_record item)
{
    return item.installed && !item.placeholder && item.matches_id && item.user &&
        item.version && item.bundle && item.data;
}

static inline bool ipa_start_allowed(unsigned trial, bool completed, struct ipa_record item)
{
    return trial == 1 && completed && ipa_verified(item);
}
#endif
