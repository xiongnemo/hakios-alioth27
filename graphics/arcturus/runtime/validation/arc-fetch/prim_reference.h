// SPDX-License-Identifier: MIT
// Four nested squares. Each covers a pixel once, including on the diagonal.
// Accumulate layer numbers as base-five digits. Every permutation and every
// subsequence of four digits fits exactly even in binary16 (at most 624).
enum { OrderSide = 256, OrderLayers = 4 };
static const unsigned orderInset[OrderLayers] = { 0, 16, 40, 72 };

struct order_result {
    unsigned key;
    unsigned count;
};

static inline struct order_result orderExpected(unsigned x, unsigned y)
{
    struct order_result result = {0, 0};
    for (unsigned l = 0; l < OrderLayers; l++) {
        unsigned inset = orderInset[l];
        if (x >= inset && y >= inset && x < OrderSide - inset && y < OrderSide - inset) {
            result.key = result.key * 5 + l + 1;
            result.count++;
        }
    }
    return result;
}

struct order_vertex { float x, y, digit, pad; };

static inline void orderVertices(struct order_vertex *v)
{
    static const unsigned corners[6] = { 0, 1, 2, 2, 1, 3 };
    for (unsigned l = 0; l < OrderLayers; l++) {
        const float bound = 1.f - 2.f * orderInset[l] / OrderSide;
        for (unsigned j = 0; j < 6; ++j) {
            const unsigned c = corners[j];
            *v++ = (struct order_vertex){ c & 1 ? bound : -bound, c & 2 ? bound : -bound, l + 1.f, 0 };
        }
    }
}
