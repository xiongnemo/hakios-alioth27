// SPDX-License-Identifier: MIT
// The reference against the even simpler rule: a pixel of the ring between the two contours is wound once, all others not.
#include <assert.h>
#include <stdio.h>
#include "winding_init.h"

static bool inside(const struct winding_segment *s, unsigned count, double x, double y)
{
    bool in = false;
    for (unsigned i = 0; i < count; ++i)
        if ((s[i].ay > y) != (s[i].by > y) && x < (s[i].bx - s[i].ax) * (y - s[i].ay) / (s[i].by - s[i].ay) + s[i].ax) in = !in;
    return in;
}

static void checkInit(void)
{
    unsigned counts[4] = {0};
    for (unsigned i = 0; i < WindingTrials; ++i) {
        unsigned g = windingGroup(i);
        assert(g < 4 && windingLoad(i) == (g >= 2));
        ++counts[g];
        for (unsigned slot = 0; slot < 3; ++slot) {
            const int tag = (int)windingTag(i, slot);
            assert(tag >= 0 && tag + WindingSegments <= 2048);
            assert((tag != 0) == ((g & 1) != 0));
            const struct winding_result back = {0, -1, false};
            const float prior[] = {1, 1, 1, 1};
            float now[] = {tag, tag - 1, tag + 1, tag - 1};
            assert(windingMatch(now, prior, slot, tag, back, true) == WindingGood);
            float stale[] = {1, 0, 2, 0};
            assert(windingMatch(stale, prior, slot, tag, back, true) == WindingPrior);
            assert(windingMatch(stale, prior, slot, tag, back, false) == WindingOther);
            stale[3] = 9;
            assert(windingMatch(stale, prior, slot, tag, back, true) == (slot == 1 ? WindingPrior : WindingOther));
            if (slot != 1) {
                const unsigned u = (unsigned)tag / 16;
                assert(u + 2 * WindingSegments <= 255);
                const unsigned char rgba[4] = {u, u + 1, u + 1, u + 2};
                const unsigned char bgra[4] = {u + 1, u + 1, u, u + 2};
                float decoded[4];
                windingReadBytes(decoded, slot == 0 ? rgba : bgra, slot == 2);
                assert(windingMatchFormat(decoded, prior, slot, u, back, true, true) == WindingGood);
                windingReadBytes(decoded, slot == 0 ? rgba : bgra, slot != 2);
                assert(windingMatchFormat(decoded, prior, slot, u, back, true, true) == WindingOther);
                const float wrong[] = {1, 2, 2, 3};
                assert(windingMatchFormat(wrong, prior, slot, u, back, true, true) == WindingPrior);
            }
            now[1] = NAN;
            assert(windingMatch(now, prior, slot, tag, back, true) == WindingNonfinite);
        }
    }
    for (unsigned g = 0; g < 4; ++g) assert(counts[g] == 8);
}

int main(void)
{
    checkInit();
    for (unsigned reverse = 0; reverse < 2; ++reverse) {
        struct winding_segment s[WindingSegments];
        windingShape(s, reverse != 0);
        unsigned close = 0, wound = 0, cancelled = 0;
        for (unsigned y = 0; y < WindingSide; ++y) {
            for (unsigned x = 0; x < WindingSide; ++x) {
                const struct winding_result cw = windingExpected(s, WindingSegments, x, y, true), cc = windingExpected(s, WindingSegments, x, y, false);
                assert(cw.close == cc.close);
                if (cw.close) { ++close; continue; }
                assert(cw.winding == -cc.winding);
                const bool in = inside(s, WindingSegments, x + 0.5, y + 0.5);
                assert(cw.winding == (in ? (reverse ? -1 : 1) : 0));
                wound += in;
                cancelled += !in && cw.fronts != 0;
            }
        }
        printf("reverse=%u wound=%u cancelled=%u close=%u\n", reverse, wound, cancelled, close);
        assert(wound > 9000 && cancelled > 2000 && close < 400);
    }
    return 0;
}
