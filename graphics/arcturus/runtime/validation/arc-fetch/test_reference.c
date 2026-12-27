// SPDX-License-Identifier: MIT
#include "reference.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    // At (80,80) every rectangle overlaps. The outside pixel is untouched after the seed or clear.
    static const unsigned values[Trials][Channels] = {
        {128, 256, 384, 768, 832, 384, 512, 640, 256, 512},
        {128, 256, 384, 768, 832, 320, 512, 640, 256, 512},
        {336, 256, 544, 768, 416, 432, 384, 640, 640, 320},
        {400, 288, 352, 640, 480, 448, 640, 384, 672, 256},
        {400, 272, 352, 640, 480, 416, 640, 384, 672, 256},
        {480, 304, 440, 448, 372, 496, 384, 352, 368, 472},
        {480, 304, 440, 448, 372, 496, 384, 352, 368, 472},
        {352, 320, 352, 832, 832, 384, 512, 640, 256, 512},
        {480, 288, 320, 896, 832, 320, 512, 640, 256, 512},
        {224, 384, 608, 896, 832, 320, 512, 640, 256, 512},
        {485, 445, 636, 1020, 832, 320, 512, 640, 256, 512},
        {485, 445, 636, 1020, 832, 320, 512, 640, 256, 512},
    };
    for (unsigned i = 0; i < Trials; ++i) {
        const struct pixel centre = reference(&plans[i], 80, 80);
        const struct pixel edge = reference(&plans[i], 0, 0);
        for (unsigned c = 0; c < Channels; ++c) {
            assert(centre.v[c] * 1024 == values[i][c]);
            assert(edge.v[c] == (i == Cleared ? clearPixel.v[c] : seedPixel.v[c]));
        }
    }
    unsigned changed = 0;
    for (unsigned y = 0; y < Height; ++y) {
        for (unsigned x = 0; x < Width; ++x) {
            const struct pixel a = reference(&plans[Overlap], x, y);
            const struct pixel b = reference(&plans[Reload], x, y);
            const struct pixel mask = reference(&plans[Winding], x, y);
            const struct pixel alt = reference(&plans[Switch], x, y);
            const struct pixel split = reference(&plans[SwitchLoad], x, y);
            changed += mask.v[5] != seedPixel.v[5];
            for (unsigned c = 0; c < Channels; ++c) {
                assert(a.v[c] == b.v[c]);
                assert(alt.v[c] == split.v[c]);
                if (c != 5) assert(mask.v[c] == seedPixel.v[c]);
                for (unsigned i = 0; i < Trials; ++i) {
                    float v = reference(&plans[i], x, y).v[c];
                    if (i >= FixedOnly && c >= 4) assert(v == mask.v[c]);
                    assert(v >= 0 && v <= 1 && v * 1024 == (unsigned)(v * 1024));
                }
            }
        }
    }
    assert(changed == 121 * 119);
    // Untouched by the green write, but covered by the fixed-function or manual draw.
    assert(reference(&plans[FixedOnly], 135, 100).v[1] * 1024 == 320);
    assert(reference(&plans[ManualOnly], 100, 129).v[0] * 1024 == 256);
    // A missing final transition cannot match the accumulated destination.
    struct plan shortPlan = plans[Switch];
    --shortPlan.count;
    assert(reference(&shortPlan, 80, 80).v[3] * 1024 == 1016);
    puts("ArcFetch CPU reference passed");
    return 0;
}
