// SPDX-License-Identifier: MIT
// The reference against the even simpler rule: a pixel of the ring between the two contours is wound once, all others not.
#include <assert.h>
#include <stdio.h>
#include "winding_reference.h"

static bool inside(const struct winding_segment *s, unsigned count, double x, double y)
{
    bool in = false;
    for (unsigned i = 0; i < count; ++i)
        if ((s[i].ay > y) != (s[i].by > y) && x < (s[i].bx - s[i].ax) * (y - s[i].ay) / (s[i].by - s[i].ay) + s[i].ax) in = !in;
    return in;
}

int main(void)
{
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
