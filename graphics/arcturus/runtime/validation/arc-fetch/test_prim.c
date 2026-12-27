// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "prim_reference.h"

// Cover a pixel centre exactly once on the shared diagonal. Both triangles
// have positive signed area. Horizontal and vertical boundaries are integers.
static int inside(const struct order_vertex *v, float x, float y)
{
    for (unsigned j = 0; j < 3; ++j) {
        const struct order_vertex a = v[j], b = v[(j + 1) % 3];
        float dx = b.x - a.x, dy = b.y - a.y;
        float e = dx * (y - a.y) - dy * (x - a.x);
        if (e < 0 || (e == 0 && (dy < 0 || (dy == 0 && dx < 0)))) return 0;
    }
    return 1;
}

int main(void)
{
    struct order_vertex v[6 * OrderLayers];
    unsigned hist[5] = {0};
    const unsigned keys[] = {0,1,7,38,194};
    const unsigned mirrored[] = {0,4,23,117,586};
    orderVertices(v);
    for (unsigned y = 0; y < OrderSide; ++y) {
        for (unsigned x = 0; x < OrderSide; ++x) {
            struct order_result want = orderExpected(x,y);
            unsigned key = 0, hits = 0, reverse = 0;
            for (unsigned i = 0; i < 6 * OrderLayers; i += 3) {
                if (!inside(v+i, (x+.5f)/128-1, 1-(y+.5f)/128)) continue;
                unsigned d = (unsigned)v[i].digit;
                assert(d >= 1 && d <= 4 && v[i+1].digit == d && v[i+2].digit == d);
                ++hits;
                key = key * 5 + d;
                reverse = reverse * 5 + 5 - d;
            }
            assert(hits <= 4 && hits == want.count && key == keys[hits] && key == want.key);
            assert(reverse == mirrored[hits]);
            hist[hits]++;
        }
    }
    assert(hist[0] == 0 && hist[1] == 256*256 - 224*224 && hist[2] == 224*224 - 176*176);
    assert(hist[3] == 176*176 - 112*112 && hist[4] == 112*112);
    puts("All 65536 pixel centres have the expected primitive order");
}
