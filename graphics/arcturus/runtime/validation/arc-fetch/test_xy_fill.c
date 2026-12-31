// SPDX-License-Identifier: MIT
#include "xy_fill_reference.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static uint8_t base[KeyBytes], xy[KeyBytes];

static void checkCoordinates(void)
{
    _Static_assert(sizeof(struct xfData) == 64, "four float4 constants");
    assert(KeyW == 1080 && KeyH == 2400 && KeySide == 234 && KeyPixels == 5475600 && KeyRounds == 6);
    assert(keyDraws(keyCases) == 100 && keyPasses(keyCases) == 1 && keyCases[0].shape == KeyGrid);
    keySeed(base);
    for (unsigned j = 0; j < 100; ++j) {
        struct xfData d = xfInputs(j);
        unsigned x = 49 + 252*((j/5)%4), y = 990 + 252*(j/20);
        assert(d.rect[0] == x && d.rect[1] == y && d.rect[2] == 234 && d.rect[3] == 234);
        for (unsigned k = 0; k < 2; ++k) {
            const float *t = k ? d.b : d.a;
            for (unsigned axis = 0; axis < 2; ++axis) {
                float p = d.rect[axis], scale = t[axis], offset = t[axis+2];
                float lo = fmaf(p,scale,offset), hi = fmaf(p+234,scale,offset);
                assert(lo > 0 && lo < 1 && hi > 0 && hi < 1 && fabsf(hi-lo) > .07f);
                for (unsigned i = 0; i < 234; ++i) {
                    float interp = lo + (hi-lo)*((i+.5f)/234);
                    assert(fabsf(interp-fmaf(p+i+.5f,scale,offset)) < .000002f);
                }
            }
        }
        for (unsigned v = 0; v < 234; ++v) for (unsigned u = 0; u < 234; ++u) {
            uint8_t *p = base + 4*((y+v)*KeyW + x+u);
            p[0] = (uint8_t)lroundf(7 + 3*(j%5) + 8*(u>=117) + 12*(v>=117) + (2.f/3.f)*p[0]);
        }
    }
}

int main(void)
{
    checkCoordinates();
    memcpy(xy, base, KeyBytes);
    struct xfDiff d = xfCompare(base, xy);
    assert(!d.guard && !d.different && !d.bad && !d.outside);
    // One red code on every covered pixel, including both sides of every seam.
    for (unsigned y = 0; y < 5; ++y) for (unsigned x = 0; x < 4; ++x)
        for (unsigned v = 0; v < 234; ++v) for (unsigned u = 0; u < 234; ++u)
            xy[4*((990+252*y+v)*KeyW + 49+252*x+u)+2] ^= 1;
    d = xfCompare(base, xy);
    assert(!d.bad && !d.guard && !d.outside && d.different == 1095120);
    assert(d.seam == 4680 && d.nearEdge == 9320 && d.rest == 1081120);
    assert(d.channels[0] == d.different && d.worst[0] == 1 && !d.channels[2]);
    for (unsigned r = 0; r < 5; ++r) assert(d.rows[r] == 4*234*234);
    for (unsigned c = 0; c < 4; ++c) assert(d.cols[c] == 5*234*234);
    memcpy(xy, base, KeyBytes);
    unsigned p = 4*(990*KeyW + 49 + 233);
    xy[p] += 2;
    xy[p+1] ^= 1;
    xy[p+4+3] -= 1; // gap just to the right of the first box
    xy[p-4+2] ^= 1;
    d = xfCompare(base, xy);
    assert(d.seam == 1 && d.nearEdge == 1 && !d.rest && d.different == 3);
    assert(d.bad == 1 && d.outside == 1 && d.rows[0] == 2 && d.cols[0] == 2);
    for (unsigned i = 0; i < 4; ++i) assert(d.worst[i] == 1+(i==2) && d.channels[i] == 1);
    base[p] ^= 1;
    assert(xfCompare(base, base).guard == 1);
    memset(base, 0, KeyBytes);
    assert(xfCompare(base, base).guard == KeyW*KeyH);
    puts("PASS xyfill host coordinates, seam, distribution, RGBA, tolerance and baseline guards");
    return 0;
}
