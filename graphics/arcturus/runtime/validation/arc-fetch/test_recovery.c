// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "recovery.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    char *a[] = {"ArcFetch", "--fill", "fixed",
        "metal_perfctr=ArcFetch+metal_fb=gmem:ArcFetch+metal_regs=8e07:8/8", "--recovery-once"};
    assert(recoveryRequested(5, a, NULL) == RecoveryOnce);
    assert(recoveryRequested(5, a, "") == RecoverySkip);
    assert(recoveryRequested(4, a, NULL) == RecoverySkip);
    assert(recoveryRequested(3, a, a[3]) == RecoverySkip);
    assert(recoveryRequested(3, a, "metal_regs=8E07:8/8") == RecoverySkip);
    a[4] = "--args";
    assert(recoveryRequested(5, a, NULL) == RecoverySkip);
    a[4] = "--recovery-once";
    a[2] = "fixed16";
    assert(recoveryRequested(5, a, NULL) == RecoverySkip);
    a[3] = "metal_perfctr=ArcFetch";
    assert(recoveryRequested(5, a, NULL) == RecoverySkip);
    assert(recoveryRequested(4, a, NULL) == RecoveryNormal);
    a[2] = "fixed";
    assert(recoveryRequested(4, a, NULL) == RecoveryNormal);
    assert(recoveryRequested(3, a, a[3]) == RecoveryNormal);
    a[3] = "metal_perfctr=ArcFetch+metal_fb=gmem:ArcFetch+metal_small_clear=1";
    assert(recoveryRequested(4, a, NULL) == RecoveryNormal);
    assert(recoveryRequested(3, a, "metal_regs=80a0:0/18") == RecoveryNormal);

    const char ok[] = "gpu=1\tadreno_recover=1 metal=1";
    assert(recoveryBoot(ok, sizeof(ok)));
    assert(!recoveryBoot(ok, sizeof(ok)-1));
    assert(!recoveryBoot(NULL, 0));
    const char hidden[] = "adreno_recover=1\0adreno_recover=0";
    assert(!recoveryBoot(hidden, sizeof(hidden)));
    const char *bad[] = {"", "adreno_recover", "adreno_recover=", "adreno_recover=0", "adreno_recover=10",
        "adreno_recover=1x", "x_adreno_recover=1", "gpu_recover=1", "adreno_recover=1 gpu_recover=1", "arg=adreno_recover=1",
        "adreno_recover=1 adreno_recover=0", "adreno_recover=1 adreno_recover=1"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) assert(!recoveryBoot(bad[i], strlen(bad[i])+1));
    unsigned selected = 0;
    for (unsigned r = 0; r <= FixedRounds; ++r) for (unsigned k = 0; k < 2*FixedCounts; ++k) {
        if (recoveryTrial(r, fixedTrialAt(r, k))) {
            assert(r == 0 && k == 1);
            ++selected;
        }
    }
    assert(selected == 1);
    puts("recovery gate PASS (host only)");
}
