// SPDX-License-Identifier: MIT
// Shared GLES / Metal workload. The warm-up is round zero. All targets
// remain live through readback, and colours change between submissions.
#pragma once
enum { FixedMax = 44, FixedSizes = 3, FixedCounts = 4, FixedRounds = 6 };
static const unsigned fixedSides[FixedSizes] = {64, 192, 448};
static const unsigned fixedCounts[FixedCounts] = {1, 8, 22, FixedMax};

// Metal also checks a non-square target. Keep the three original GLES
// sizes and the square-only fixedBad interface intact.
struct fixedShape { unsigned w, h; };

static inline struct fixedShape fixedShapeAt(unsigned i)
{
    if (i == FixedSizes) return (struct fixedShape){256, 320};
    return (struct fixedShape){fixedSides[i], fixedSides[i]};
}

struct fixedTrial {
    unsigned index, draw, tag;
};

static inline struct fixedTrial fixedTrialAt(unsigned round, unsigned step)
{
    unsigned k = step / 2;
    return (struct fixedTrial){round & 1 ? FixedCounts-1-k : k, (step ^ round) & 1,
                               1 + round*2*FixedCounts + step};
}

// A clear-only pass stays in sysmem. A GMEM draw clears its tile instead.
static inline unsigned fixedExpectedClears(unsigned enabled, unsigned gmem, unsigned pixels, struct fixedTrial t)
{
    return enabled && pixels >= 65536 && (!t.draw || !gmem) ? fixedCounts[t.index] : 0;
}

// In the 1/8-pass comparison both BGRA8 shapes fit a single tile.
// Of the two RGBA16F shapes, only 256x320 fits. Clear-only passes bypass it.
static inline unsigned fixedExpectedTiles(unsigned enabled, unsigned sysmem, unsigned w, unsigned h,
                                          unsigned fp16, struct fixedTrial t)
{
    return enabled && !sysmem && t.draw && (!fp16 || (w == 256 && h == 320)) ? fixedCounts[t.index] : 0;
}

// R=B, so both BGRA and RGBA must match. The central quad covers 1/4 of
// the pixels. Unique colour per target and trial even on the quad itself.
static inline void fixedColourScale(unsigned target, unsigned tag, unsigned centre, float scale, float out[4])
{
    out[0] = out[2] = (target + 1 + centre*128) / scale;
    out[1] = (tag + centre*128) / scale;
    out[3] = 255.f / scale;
}

static inline void fixedColour(unsigned target, unsigned tag, unsigned centre, float out[4])
{
    fixedColourScale(target, tag, centre, 255.f, out);
}

static inline unsigned fixedCentre(unsigned x, unsigned y, unsigned w, unsigned h, unsigned draw)
{
    return draw && x >= w/4 && x < 3*w/4 && y >= h/4 && y < 3*h/4;
}

// All reference values are exact binary16 fractions. Compare the complete
// 8-byte pixel, including alpha and the border left by the partial draw.
static inline unsigned fixedBad16(const unsigned char *image, unsigned w, unsigned h, unsigned target,
                                  struct fixedTrial trial)
{
    _Float16 ref[2][4];
    for (unsigned i = 0; i < 2; ++i) {
        ref[i][0] = ref[i][2] = (target + 1 + 128*i) / 256.f;
        ref[i][1] = (trial.tag + 128*i) / 256.f;
        ref[i][3] = 255.f / 256.f;
    }
    unsigned bad = 0;
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        unsigned inside = fixedCentre(x, y, w, h, trial.draw);
        bad += __builtin_memcmp(image + 8*(y*w+x), ref[inside], 8) != 0;
    }
    return bad;
}

static inline unsigned fixedBadRect(const unsigned char *image, unsigned w, unsigned h, unsigned target,
                                    struct fixedTrial trial)
{
    unsigned bad = 0;
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        unsigned add = fixedCentre(x, y, w, h, trial.draw) * 128;
        const unsigned char *p = image + 4*(y*w+x);
        bad += p[0] != target+1+add || p[1] != trial.tag+add || p[2] != target+1+add || p[3] != 255;
    }
    return bad;
}

static inline unsigned fixedBad(const unsigned char *image, unsigned side, unsigned target,
                                struct fixedTrial trial)
{
    return fixedBadRect(image, side, side, target, trial);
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
