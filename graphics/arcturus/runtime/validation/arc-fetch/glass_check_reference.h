// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>

enum { FoldW = 128, FoldH = 96, FoldBytes = FoldW * FoldH * 4, FoldPairs = 4 };

// Matches the uint4 layout in arc_fold_sdf. Switch between two controls,
// then revisit both keys with a new position, radius and colour outside
// the 256-byte prefix. Everything here is synthetic.
struct FoldBlock {
    uint32_t control[4], shape[15][4], edge[4], tint[4];
};
_Static_assert(sizeof(struct FoldBlock) == 288, "wrong constant buffer length");

static void foldBlock(struct FoldBlock *b, unsigned trial)
{
    memset(b, 0, sizeof(*b));
    b->control[0] = trial & 1u;
    uint32_t seed = 0x65aca123u;
    for (unsigned i = 0; i < 15; i++) {
        for (unsigned j = 0; j < 4; j++) {
            seed = 1664525u * seed + 1013904223u;
            b->shape[i][j] = (j < 2 ? 34u : 6u) + (seed >> 24) % (j < 2 ? 23u : 10u);
        }
    }
    b->edge[0] = 5u * trial;
    b->edge[1] = 3u * trial;
    b->edge[2] = 7u + trial;
    b->tint[3] = trial >> 1;
}

// Independent BGRA8 oracle for the squared distance to an axis-aligned box.
static void foldReference(const struct FoldBlock *b, uint8_t *out)
{
    const uint32_t *shape = b->shape[b->control[0] & 1u];
    const int cx = (int)(shape[0] + b->edge[0]), cy = (int)(shape[1] + b->edge[1]);
    const int x0 = cx - (int)shape[2], x1 = cx + (int)shape[2];
    const int y0 = cy - (int)shape[3], y1 = cy + (int)shape[3];
    const int r = (int)b->edge[2];
    for (int y = 0; y < FoldH; y++) for (int x = 0; x < FoldW; x++) {
        const int dx = x < x0 ? x0 - x : x > x1 ? x - x1 : 0;
        const int dy = y < y0 ? y0 - y : y > y1 ? y - y1 : 0;
        const int d = dx * dx + dy * dy;
        *out++ = d <= r*r && b->tint[3] ? 255 : 0;
        *out++ = d > r*r && d <= (r+2)*(r+2) ? 255 : 0;
        *out++ = d <= r*r ? 255 : 0;
        *out++ = 255;
    }
}

struct FoldDiff { unsigned diff, bad; };

static struct FoldDiff foldCompare(const uint8_t *off, const uint8_t *on, const uint8_t *ref)
{
    struct FoldDiff d = {0, 0};
    for (unsigned i = 0; i < FoldBytes; i += 4) {
        d.diff += memcmp(off+i, on+i, 4) != 0;
        d.bad += memcmp(off+i, ref+i, 4) != 0 || memcmp(on+i, ref+i, 4) != 0;
    }
    return d;
}
