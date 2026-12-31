// SPDX-License-Identifier: MIT
#pragma once

#include "../../fp32_probe.h"
#include "fixed_reference.h"
#include <strings.h>

// Guard the known lab override before ARC_ARGS is set or Metal is opened.
// Only an explicit command line can request the one-shot test.
// Never add this to an rc job, a retry script or a normal validation run.
enum recoveryRequest { RecoveryNormal, RecoverySkip, RecoveryOnce };
enum { RecoverySkipped = 77, RecoveryObserved = 76 };

static inline bool recoveryOverride(const char *s)
{
    for (; s && *s; ++s) if (!strncasecmp(s, "8e07:8/8", 8)) return true;
    return false;
}

static inline enum recoveryRequest recoveryRequested(int argc, char *const argv[], const char *own)
{
    if (argc == 5 && !own && !strcmp(argv[1], "--fill") && !strcmp(argv[2], "fixed") &&
        !strcmp(argv[3], "metal_perfctr=ArcFetch+metal_fb=gmem:ArcFetch+metal_regs=8e07:8/8") &&
        !strcmp(argv[4], "--recovery-once")) return RecoveryOnce;
    if (recoveryOverride(own)) return RecoverySkip;
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--recovery-once") || recoveryOverride(argv[i])) return RecoverySkip;
    return RecoveryNormal;
}

static inline bool recoveryBoot(const char *args, size_t n)
{
    const char *value;
    size_t length;
    return args && n && memchr(args, 0, n) == args + n - 1 &&
           hm_device_option(args, "gpu_recover", &value, &length) &&
           (!value || (length == 1 && *value == '0')) &&
           hm_device_option(args, "adreno_recover", &value, &length) && length == 1 && *value == '1';
}

static inline bool recoveryTrial(unsigned round, struct fixedTrial t)
{
    return !round && t.draw == 1 && t.tag == 2 && fixedCounts[t.index] == 1;
}
