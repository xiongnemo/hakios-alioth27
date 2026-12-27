// SPDX-License-Identifier: MIT
#include "alpha_reference.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t unorm8(float x)
{
    return (uint8_t)(x * 255.f + .5f);
}

int main(void)
{
    unsigned seen[256] = {0};
    assert(MaskPixels == 8643 && maskCode(0, 0) == 11 && maskCode(128, 66) == 93);
    for (unsigned y = 0, row = 11; y < MaskHeight; ++y, row += 73) {
        for (unsigned x = 0, counter = row; x < MaskWidth; ++x, counter += 37) {
            uint8_t code = maskCode(x, y);
            assert(code == counter % 256);
            ++seen[code];
            for (int alpha = 0; alpha <= 1; ++alpha) {
                float value = (counter % 256) / 255.f;
                float sampled[] = {alpha ? 0.f : value, 0.f, 0.f, alpha ? value : 1.f};
                float src[] = {sampled[3], 0.f, sampled[3], sampled[3]};
                float dst[] = {0.f, 1.f, 0.f, 1.f};
                uint8_t raw[4], linear[4], over[4], other[4];
                maskExpected(code, alpha, MaskRead, raw);
                maskExpected(code, alpha, MaskSample, linear);
                maskExpected(code, alpha, MaskOverGreen, over);
                maskExpected(code, !alpha, MaskRead, other);
                assert(!memcmp(raw, linear, 4) && memcmp(raw, other, 4));
                for (unsigned c = 0; c < 4; ++c) {
                    assert(raw[c] == unorm8(sampled[c]));
                    assert(over[c] == unorm8(src[c] + (1.f - src[3]) * dst[c]));
                }
            }
        }
    }
    for (unsigned i = 0; i < 256; ++i) assert(seen[i] > 0);
    puts("ArcFetch alpha-view PASS, 256 codes, 8643 pixels, read/sample/over");
}
