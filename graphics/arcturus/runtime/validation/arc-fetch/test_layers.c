// SPDX-License-Identifier: MIT
#include "layer_reference.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    // Each channel depends on a single axis. These tables apply one
    // quarter / three quarters to the adjacent *quantized* channel codes.
    static const unsigned expected[3][4][8] = {
        {{256,767}, {128,895}, {1023,0}, {0,0,1,1,2,2,3,3}},
        {{96,159}, {175,80}, {191,64}, {0,21,85,106,170,191,255,191}},
        {{112,143}, {104,151}, {159,96}, {5,37,90,122,175,207,239,143}},
    };
    static const float bgra[] = {255, 64, 0, 191};
    size_t changed = 0, negative = 0, above = 0;
    for (enum layer s = Pack10; s < LayerTests; ++s) {
        for (unsigned y = 0; y < side[s]; ++y) for (unsigned x = 0; x < side[s]; ++x) {
            const struct pixel p = layerReference(s, x, y);
            if (s <= Relay8) {
                assert(p.v[4] == .75f && p.v[5] == -.5f);
                for (unsigned c = 0; c < 4; ++c) {
                    unsigned n = c == 1 ? y % 2 : c == 3 ? x % 8 : x % 2;
                    assert(p.v[c] == expected[s][c][n]);
                    if (s != Pack10) assert(p.v[6 + c] == bgra[c]);
                }
                if (s == Pack10) {
                    assert(p.v[8] == (x & 1 ? -.25f : 1.25f));
                    assert(p.v[6] == (x & 1 ? 1.75f : 1.25f));
                }
                continue;
            }
            const unsigned twice = s == TwiceOver && x >= 13 && x <= 123 && y >= 7 && y <= 110;
            const float a = x & 1 ? .375f : .125f;
            const float transmittance = twice ? (1-a)*(1-a) : 1-a;
            const float src[] = {x & 1 ? 1.25f : -.25f, y & 1 ? -.25f : 1.25f, x & 1 ? .25f : .75f, 1};
            for (unsigned c = 0; c < 4; ++c)
                assert(p.v[c] == src[c] * (1-transmittance) + overClear.v[c] * transmittance);
            assert(p.v[4] == .5f + (1+twice)*a && p.v[5] == -.25f - (1+twice)*a);
            assert(p.v[6] == -.25f + (1+twice)*a);
            assert(p.v[7] == .125f + (1+twice)*(.5f + (x%8/2)/16.f) + twice*a);
            assert(p.v[8] == 1.5f + (1+twice)*(y & 1 ? 80 : 112)/256.f);
            assert(p.v[9] == .5f + (1+twice)*(-.25f + expected[2][3][x%8]/256.f) - twice*a);
            for (unsigned c = 0; c < Channels; ++c) {
                // Every result is on a 1/256 grid and inside [-4,4],
                // so binary16 introduces no rounding on either draw.
                assert(p.v[c] >= -4 && p.v[c] <= 4 && p.v[c]*256 == (int)(p.v[c]*256));
            }
            negative += p.v[1] < 0;
            above += p.v[0] > 1;
            changed += twice;
        }
    }
    assert(negative && above && changed == 111 * 104);
    // A second linear pass must change every red value in the first pass.
    for (unsigned x = 0; x < 2; ++x) assert(expected[1][0][x] != expected[2][0][x]);
    puts("ArcFetch layers PASS: packed codes, alpha, extended values and repeated source-over");
    return 0;
}
