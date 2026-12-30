// SPDX-License-Identifier: MIT
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { GlassSide = 320, GlassPixels = GlassSide*GlassSide, GlassBytes = GlassPixels*4 };
enum glassKind { GlassEdge, GlassLens };

static inline double glassClamp(double a)
{
    return fmin(1., fmax(0., a));
}

static inline uint8_t glassByte(double value)
{
    return (uint8_t)(glassClamp(value)*255. + .5);
}

// Four contours on a rounded square. The field is separable, so fine and
// coarse derivatives agree on each aligned quad, including at the corners.
static inline double glassField(unsigned x, unsigned y, unsigned i)
{
    const double u = x + .5 - GlassSide/2, v = y + .5 - GlassSide/2;
    const double dx = fmax(0., fabs(u) - 32.), dy = fmax(0., fabs(v) - 32.);
    const double offsets[] = {0., 1200. + 6.*u, 2200. - 8.*v, 3200. - 9.*u + 4.*v};
    return dx*dx + dy*dy - 112.*112. + offsets[i];
}

static inline double glassEdgePixel(unsigned x, unsigned y, uint8_t *bgra)
{
    double d[4];
    for (unsigned i = 0; i < 4; ++i) {
        const double dx = glassField(x|1u, y, i) - glassField(x&~1u, y, i);
        const double dy = glassField(x, y|1u, i) - glassField(x, y&~1u, i);
        d[i] = glassField(x, y, i) / fmax(fabs(dx) + fabs(dy), 1.);
    }
    const double a = glassClamp(.5 - d[0]);
    if (!a) {
        // Discard leaves the opaque magenta clear, distinct from writing transparent black.
        bgra[0] = bgra[2] = bgra[3] = 255;
        bgra[1] = 0;
        return a;
    }
    const double light = .25*glassClamp(1. - fabs(d[1])*.5) +
                         .125*glassClamp(1. - fabs(d[2])*.25) +
                         .0625*glassClamp(1. - fabs(d[3])*.125);
    for (unsigned c = 0; c < 3; ++c) bgra[c] = glassByte((.375 - .125*c + light)*a);
    bgra[3] = glassByte(a);
    return a;
}

// Bounded slopes let a subtexel rounding difference stay below one code.
// RGB has three different spatial periods. Alpha is the soft lens mask.
static inline void glassBackdrop(uint8_t *bgra)
{
    for (unsigned y = 0; y < GlassSide; ++y) for (unsigned x = 0; x < GlassSide; ++x, bgra += 4) {
        bgra[0] = (uint8_t)(20 + 3*abs((int)(x%128) - 64));
        bgra[1] = (uint8_t)(30 + 4*abs((int)(y%96) - 48));
        bgra[2] = (uint8_t)(40 + 5*abs((int)((x+y)%80) - 40));
        bgra[3] = glassByte(.5 - glassField(x, y, 0)/2048.);
    }
}

// Texel centres have integer coordinates here.
static inline double glassSample(const uint8_t *src, double x, double y, unsigned c)
{
    const double u = fmin(GlassSide-1, fmax(0., x)), v = fmin(GlassSide-1, fmax(0., y));
    const unsigned left = (unsigned)u, top = (unsigned)v;
    const unsigned right = left + (left+1 < GlassSide), bottom = top + (top+1 < GlassSide);
    const double r = u-left, b = v-top;
    const double t0 = src[4*(top*GlassSide+left)+c]*(1.-r) + src[4*(top*GlassSide+right)+c]*r;
    const double t1 = src[4*(bottom*GlassSide+left)+c]*(1.-r) + src[4*(bottom*GlassSide+right)+c]*r;
    return (t0*(1.-b) + t1*b)/255.;
}

static inline double glassLensPixel(const uint8_t *src, unsigned x, unsigned y, uint8_t *bgra)
{
    const double dx = (x+.5)*2./GlassSide-1., dy = (y+.5)*2./GlassSide-1.;
    const double r2 = dx*dx + dy*dy, shift = 2.5 + 8.*r2;
    const double a = glassSample(src, x+.25, y+.25, 3);
    const double glow = glassClamp(1. - fabs(r2 - .72)*8.)*(.15 - .06*(dx+dy));
    for (unsigned c = 0; c < 3; ++c) {
        const double b = glassSample(src, x+.25, y+.25, c);
        const double l = glassSample(src, x-dx*shift, y-dy*shift, c);
        bgra[c] = glassByte(a*(.25*b + .5*l + glow));
    }
    bgra[3] = glassByte(a);
    return a;
}

struct glassDiff { unsigned bad, worst, first; };

static inline struct glassDiff glassCompare(const uint8_t *got, const uint8_t *expected)
{
    struct glassDiff diff = {0, 0, GlassBytes};
    for (unsigned i = 0; i < GlassBytes; i += 4) {
        bool bad = false;
        for (unsigned j = i; j < i+4; ++j) {
            unsigned delta = (unsigned)abs(got[j] - expected[j]);
            if (delta > diff.worst) diff.worst = delta;
            if (delta > 1) {
                if (!diff.bad && !bad) diff.first = j;
                bad = true;
            }
        }
        diff.bad += bad;
    }
    return diff;
}

// arcturus_engine_cb_perf_counters prefixes the completed command's snapshot
// with "us=... cyc=... sp=...". CP_ALWAYS_COUNT is in GPU cycles. us comes
// from a different, fixed clock. Reject broken pairs, including counter wrap.
struct glassTime { double us; uint64_t cycles; };

static inline bool glassReadTime(const char *line, struct glassTime *out)
{
    if (!line || strncmp(line, "us=", 3)) return false;
    const char *frac = line + 3 + strspn(line+3, "0123456789");
    if (frac == line+3 || *frac != '.' || strspn(frac+1, "0123456789") != 2) return false;
    char *end;
    const double us = strtod(line+3, &end);
    if (end != frac+3 || !(us > 0. && us < 120e6) || strncmp(end, " cyc=", 5)) return false;
    const char *value = end+5;
    if (*value < '0' || *value > '9') return false;
    const uint64_t cycles = strtoull(value, &end, 10);
    if (strncmp(end, " sp=", 4) || end[4] < '0' || end[4] > '9' ||
        strstr(end, " cyc=") || strstr(end, " us=")) return false;
    const double mhz = cycles/us; // broad sanity range around alioth's 305..670 MHz
    if (mhz < 150. || mhz > 850.) return false;
    *out = (struct glassTime){us, cycles};
    return true;
}
