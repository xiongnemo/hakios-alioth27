// SPDX-License-Identifier: MIT
// Shared GLES / Metal workload. The warm-up is round zero. All targets
// remain live through readback, and colours change between submissions.
#pragma once
enum { FixedMax = 44, FixedSizes = 3, FixedCounts = 4, FixedRounds = 6 };
static const unsigned fixedSides[FixedSizes] = {64, 192, 448};
static const unsigned fixedCounts[FixedCounts] = {1, 8, 22, FixedMax};

struct fixedTrial {
    unsigned index, draw, tag;
};

static inline struct fixedTrial fixedTrialAt(unsigned round, unsigned step)
{
    unsigned k = step / 2;
    return (struct fixedTrial){round & 1 ? FixedCounts-1-k : k, (step ^ round) & 1,
                               1 + round*2*FixedCounts + step};
}

// R=B, so both BGRA and RGBA must match. The central quad covers 1/4 of
// the pixels. Unique colour per target and trial even on the quad itself.
static inline void fixedColour(unsigned target, unsigned tag, unsigned centre, float out[4])
{
    out[0] = out[2] = (target + 1 + centre*128) / 255.f;
    out[1] = (tag + centre*128) / 255.f;
    out[3] = 1.f;
}

static inline unsigned fixedBad(const unsigned char *image, unsigned side, unsigned target,
                                struct fixedTrial trial)
{
    unsigned bad = 0;
    for (unsigned y = 0; y < side; ++y) for (unsigned x = 0; x < side; ++x) {
        unsigned add = trial.draw && x >= side/4 && x < 3*side/4 && y >= side/4 && y < 3*side/4 ? 128 : 0;
        const unsigned char *p = image + 4*(y*side+x);
        bad += p[0] != target+1+add || p[1] != trial.tag+add || p[2] != target+1+add || p[3] != 255;
    }
    return bad;
}

struct fixedFit {
    double slope, base;
};

static inline struct fixedFit fixedFitTime(const double times[FixedCounts])
{
    double x = 0, y = 0, xx = 0, xy = 0;
    for (unsigned i = 0; i < FixedCounts; ++i) {
        double n = fixedCounts[i];
        x += n;
        y += times[i];
        xx += n*n;
        xy += times[i]*n;
    }
    double slope = (FixedCounts*xy - x*y) / (FixedCounts*xx - x*x);
    return (struct fixedFit){slope, (y - slope*x) / FixedCounts};
}

static inline double fixedMedian(double slopes[FixedRounds])
{
    for (unsigned i = 1; i < FixedRounds; ++i) {
        double v = slopes[i];
        unsigned j = i;
        for (; j && slopes[j-1] > v; --j) slopes[j] = slopes[j-1];
        slopes[j] = v;
    }
    return .5*(slopes[FixedRounds/2-1]+slopes[FixedRounds/2]);
}
