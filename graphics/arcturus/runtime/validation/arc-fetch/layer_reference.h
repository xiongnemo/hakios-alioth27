// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "reference.h"

enum layer { Pack10, To8, Relay8, MaskOver, TwiceOver, LayerTests };
static const unsigned side[] = {130, 96, 128, 130, 130};
static const char *const layerNames[] = {"pack10", "to8", "relay8", "alpha-over", "alpha-twice"};
static const struct box second = {13, 7, 111, 104};
static const struct pixel packedClear = {{0, 0, 1, 1, .5f, -.25f, 1, 0, 0, 1}};
static const struct pixel overClear = {{1.5f, -.5f, .25f, .5f, .5f, -.25f, -.25f, .125f, 1.5f, .5f}};

// Straight channels for the format test. Alpha visits all four 2-bit codes.
// Blue overflows at both ends. The signed half targets must retain those values.
static inline float source16(unsigned x, unsigned y, unsigned c)
{
    static const float alpha[] = {0, .25f, .75f, 1};
    if (c == 0) return x & 1 ? .75f : .25f;
    if (c == 1) return y & 1 ? .875f : .125f;
    if (c == 2) return x & 1 ? -.25f : 1.25f;
    return alpha[(x >> 1) & 3];
}

static inline unsigned unorm(float f, unsigned max)
{
    return f <= 0 ? 0 : f >= 1 ? max : (unsigned)(f * max + .5f);
}

// Logical RGBA codes. The host uploads the tint in physical BGRA order.
static inline unsigned tint8(unsigned x, unsigned y, unsigned c)
{
    if (c == 0) return x & 1 ? 192 : 0;
    if (c == 1) return y & 1 ? 192 : 0;
    if (c == 2) return x & 1 ? 64 : 128;
    return y & 1 ? 128 : 64;
}

static inline unsigned mask8(unsigned x) { return (x & 1) * 128; }

// At x + .75, y + 1.25 relative to an integer texel corner, the four
// weights are 3, 1, 9, 3 sixteenths. Accumulate codes before normalization.
static inline unsigned layerCode(enum layer stage, unsigned x, unsigned y, unsigned c)
{
    const unsigned max = c == 3 ? 3 : 1023;
    if (stage == Pack10) return unorm(source16(x, y, c), max);
    unsigned sum = 0;
    for (unsigned k = 0; k < 4; ++k) {
        const unsigned weight = (k & 1 ? 1 : 3) * (k & 2 ? 3 : 1);
        sum += weight * layerCode(stage == To8 ? Pack10 : To8, (x & 63) + (k & 1), (y & 63) + (k >> 1), c);
    }
    const unsigned denom = 16 * (stage == To8 ? max : 255);
    return (sum * 255 + denom / 2) / denom;
}

// The first three cases report packed target channels in integer codes.
// All other expected values are exactly representable by the target type.
static inline struct pixel layerReference(enum layer stage, unsigned x, unsigned y)
{
    if (stage <= Relay8) {
        struct pixel p = {{0, 0, 0, 0, .75f, -.5f, 1, .25f, 0, .75f}};
        for (unsigned c = 0; c < 4; ++c) {
            p.v[c] = layerCode(stage, x, y, c);
            if (stage == Pack10) p.v[6 + c] += source16(x, y, c);
            else p.v[6 + c] = unorm(p.v[6 + c], 255);
        }
        return p;
    }
    const float alpha = (3 * mask8(x) + mask8(x + 1)) / 1024.0f;
    float tint[4];
    for (unsigned c = 0; c < 4; ++c)
        tint[c] = (3 * tint8(x, y, c) + tint8(x + 1, y, c) +
                   9 * tint8(x, y + 1, c) + 3 * tint8(x + 1, y + 1, c)) / 16.0f;
    struct pixel p = overClear;
    const unsigned repeat = stage == TwiceOver && x >= second.x && x < second.x + second.w &&
                            y >= second.y && y < second.y + second.h;
    for (unsigned i = 0; i <= repeat; ++i) {
        for (unsigned c = 0; c < 3; ++c)
            p.v[c] += ((tint[c] / 64 - 1) - p.v[c]) * alpha;
        p.v[3] += (1 - p.v[3]) * alpha;
        p.v[6] += alpha;
        p.v[7] += p.v[4] + layerCode(Pack10, x, y, 3) / 16.0f;
        p.v[8] += tint[3] / 256;
        p.v[9] += p.v[5] + layerCode(Relay8, x, y, 3) / 256.0f;
        p.v[4] += alpha;
        p.v[5] -= alpha;
    }
    return p;
}
