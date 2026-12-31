// SPDX-License-Identifier: MIT
// Shared, device-independent input generation and full-frame comparison.
#pragma once
#include "key_reference.h"

enum { XFCols = 4, XFRows = 5, XFLayers = 5 };
struct xfData { float rect[4], a[4], b[4], colour[4]; };

// Coefficients operate on absolute pixel centres. The vertex version
// evaluates the same function at the four *edges* of the box.
static inline struct xfData xfInputs(unsigned j)
{
    const struct keyBox box = keyBoxAt(&keyCases[0], 0, j);
    unsigned l = box.layer;
    const float dx = (l & 1 ? -1.f : 1.f) * (.831f + .013f*l);
    const float dy = (l & 2 ? -1.f : 1.f) * (.907f - .023f*l);
    const float x = 67.137f + 249.f*((j/XFLayers)%XFCols) + .271f*l;
    const float y = 97.313f + 431.f*((j/XFLayers)/XFCols) + .357f*l;
    const float sx = (.00321f + .000097f*l), sy = -(.00353f - .000067f*l);
    return (struct xfData){
        {box.x, box.y, box.side, box.side},
        {dx/KeyW, dy/KeyH, (x - dx*(box.x + (dx<0 ? box.side : 0)))/KeyW,
                           (y - dy*(box.y + (dy<0 ? box.side : 0)))/KeyH},
        {sx, sy, .051f + .007f*l - sx*box.x, .933f - .011f*l - sy*box.y},
        {9+3*l, 10+4*l, 7+3*l, 85}
    };
}

struct xfDiff {
    unsigned different, worst[4], bad, outside, seam, nearEdge, rest;
    unsigned rows[XFRows], cols[XFCols], channels[4], guard;
};

// Blue tags the quadrant and the five source-over writes independently
// of both UV paths. This also rejects matching blanks or stale readback.
static inline unsigned xfBlue(unsigned quadrant)
{
    unsigned blue = 0;
    for (unsigned l = 0; l < XFLayers; ++l)
        blue = 7 + 3*l + 8*(quadrant&1u) + 12*(quadrant>>1u) + (2*blue+1)/3;
    return blue;
}

static inline struct xfDiff xfCompare(const uint8_t *base, const uint8_t *xy)
{
    struct xfDiff d = {0};
    const struct keyBox first = keyBoxAt(&keyCases[0], 0, 0);
    const unsigned pitch = keyBoxAt(&keyCases[0], 0, XFLayers).x - first.x;
    const unsigned blue[] = {xfBlue(0), xfBlue(1), xfBlue(2), xfBlue(3)};
    const unsigned rgba[] = {2, 1, 0, 3}; // input BGRA8
    for (unsigned y = 0; y < KeyH; ++y) {
        unsigned row = (y-first.y)/pitch, v = (y-first.y)%pitch;
        for (unsigned x = 0; x < KeyW; ++x, base += 4, xy += 4) {
            unsigned col = (x-first.x)/pitch, u = (x-first.x)%pitch;
            int inside = row < XFRows && col < XFCols && u < KeySide && v < KeySide;
            unsigned b = inside ? blue[(u >= KeySide/2) + 2*(v >= KeySide/2)] : 0;
            d.guard += base[3] != 255 || base[0] != b ||
                       (!inside && (base[1] != 255*keyStripe(y) || base[2] != 255*keyStripe(x)));
            if (!memcmp(base, xy, 4)) continue;
            ++d.different;
            unsigned over = 0;
            for (unsigned c = 0; c < 4; ++c) {
                unsigned e = (unsigned)abs((int)base[rgba[c]] - xy[rgba[c]]);
                d.channels[c] += e != 0;
                if (e > d.worst[c]) d.worst[c] = e;
                over |= e > 1;
            }
            d.bad += over;
            if (!inside) { ++d.outside; continue; }
            ++d.rows[row];
            ++d.cols[col];
            // TL,TR,BL,BR strip. Pixel centres on TR--BL satisfy
            // (u + 0.5) + (v + 0.5) == side, in box-local coordinates.
            if (u + v + 1 == KeySide) ++d.seam;
            else if (u + v == KeySide || u + v + 2 == KeySide) ++d.nearEdge;
            else ++d.rest;
        }
    }
    return d;
}
