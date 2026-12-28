// SPDX-License-Identifier: MIT
#pragma once
#include "fp32_probe.h"

// The shorthand selects only the compositor. A test process must name
// itself explicitly, so enabling the trial cannot change its control.
static inline bool hm_fetch_requested(uint32_t chip, const char *name, const char *args)
{
    const char *value;
    size_t n;
    if (chip != 0x06050002u || !name || !hm_device_option(args, "metal_fetch_blend", &value, &n) || !value)
        return false;
    if (n == 1 && value[0] == '1') return !strcmp(name, "backboardd");
    return (!strcmp(name, "backboardd") || !strcmp(name, "ArcFetch")) &&
           n == strlen(name) && !memcmp(name, value, n);
}
