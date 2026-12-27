// SPDX-License-Identifier: MIT
#ifndef WINDING_INIT_H
#define WINDING_INIT_H
#include "winding_reference.h"

enum { WindingPixels = WindingSide * WindingSide, WindingTrials = 32 };

// Four directions per group. Reverse the order of groups on the second
// sweep so that clear and load each come first in one sweep.
static unsigned windingGroup(unsigned trial)
{
    unsigned group = (trial >> 2) & 3;
    return trial < 16 ? group : 3 - group;
}

static bool windingLoad(unsigned trial) { return windingGroup(trial) >= 2; }

static unsigned windingTag(unsigned trial, unsigned slot)
{
    return windingGroup(trial) & 1 ? (trial * 3 + slot + 1) * 16 : 0;
}

enum winding_match { WindingGood, WindingPrior, WindingNonfinite, WindingOther };

// Match a previous readback plus the current fan contribution only when
// all defined channels agree exactly. The signature alone cannot prove
// which memory a fragment read.
static enum winding_match windingMatchFormat(const float *v, const float *previous, unsigned slot, unsigned tag,
                                       struct winding_result want, bool havePrevious, bool unorm)
{
    const int total = 2 * want.fronts - want.winding;
    const int halves[4] = {want.fronts, want.winding, total, want.winding};
    // UNORM cannot represent a negative winding. Count the two faces separately.
    const int bytes[4] = {want.fronts, total - want.fronts, total, 2 * total};
    const int *delta = unorm ? bytes : halves;
    bool correct = true, old = havePrevious;
    for (unsigned c = 0; c < (slot == 1 ? 2u : 4u); ++c) {
        if (!isfinite(v[c])) return WindingNonfinite;
        correct = correct && v[c] == (int)tag + delta[c];
        old = old && v[c] == previous[c] + delta[c];
    }
    if (correct) return WindingGood;
    return old ? WindingPrior : WindingOther;
}
static enum winding_match windingMatch(const float *v, const float *previous, unsigned slot, unsigned tag,
                                       struct winding_result want, bool havePrevious)
{
    return windingMatchFormat(v, previous, slot, tag, want, havePrevious, false);
}

static void windingReadBytes(float v[4], const unsigned char *raw, bool bgra)
{
    v[0] = raw[bgra ? 2 : 0];
    v[1] = raw[1];
    v[2] = raw[bgra ? 0 : 2];
    v[3] = raw[3];
}
#endif
