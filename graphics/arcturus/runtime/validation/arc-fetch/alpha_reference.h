// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

enum { MaskWidth = 129, MaskHeight = 67, MaskPixels = MaskWidth * MaskHeight };
enum maskPlane { MaskRead, MaskSample, MaskOverGreen, MaskPlanes };

static inline uint8_t maskCode(unsigned x, unsigned y)
{
    return (uint8_t)(11 + 37*x + 73*y);
}

// read and sample at texel centres. The final target uses premultiplied
// magenta over opaque green, so source-over has exact UNORM8 results.
static inline void maskExpected(uint8_t code, int alphaOnly, enum maskPlane plane, uint8_t out[4])
{
    const uint8_t a = alphaOnly ? code : 255;
    if (plane == MaskOverGreen) {
        out[0] = out[2] = a;
        out[1] = 255 - a;
        out[3] = 255;
    } else {
        out[0] = alphaOnly ? 0 : code;
        out[1] = out[2] = 0;
        out[3] = a;
    }
}
