// SPDX-License-Identifier: MIT
// Exact binary fractions keep the CPU reference independent of shader contraction and rounding.
#pragma once
#include <stdbool.h>

enum { Width = 160, Height = 160, Channels = 10, Targets = 3 };
enum step { Seed, Green, Fetch, Light, FixedOver, ShaderOver, StepCount };
enum trial { Plain, Winding, Cleared, FromSeed, FromGreen, Overlap, Reload, Highlight, FixedOnly, ManualOnly, Switch, SwitchLoad, Trials };
struct box { unsigned x, y, w, h; };
struct draw { enum step op; unsigned box; };
struct plan { const char *name; unsigned count, reload; struct draw draws[8]; };
struct pixel { float v[Channels]; }; // half4 target 0, float2 target 1, half4 target 2
static const struct box boxes[] = {{0, 0, Width, Height}, {13, 9, 121, 119}, {35, 26, 102, 121}, {21, 43, 105, 87}};
static const struct plan plans[Trials] = {
    {"seed", 1, 0, {{Seed, 0}}},
    {"green", 2, 0, {{Seed, 0}, {Green, 1}}},
    {"clear-fetch", 1, 0, {{Fetch, 2}}},
    {"seed-fetch", 2, 0, {{Seed, 0}, {Fetch, 2}}},
    {"green-fetch", 3, 0, {{Seed, 0}, {Green, 1}, {Fetch, 2}}},
    {"overlap", 4, 0, {{Seed, 0}, {Green, 1}, {Fetch, 2}, {Fetch, 3}}},
    {"reload", 4, 3, {{Seed, 0}, {Green, 1}, {Fetch, 2}, {Fetch, 3}}},
    {"highlight", 2, 0, {{Seed, 0}, {Light, 1}}},
    {"mask-fixed", 3, 0, {{Seed, 0}, {Green, 1}, {FixedOver, 2}}},
    {"mask-manual", 3, 0, {{Seed, 0}, {Green, 1}, {ShaderOver, 3}}},
    {"mask-switch", 8, 0, {{Seed, 0}, {Green, 1}, {FixedOver, 2}, {ShaderOver, 3},
                           {FixedOver, 2}, {ShaderOver, 3}, {FixedOver, 2}, {ShaderOver, 3}}},
    {"mask-reload", 8, 5, {{Seed, 0}, {Green, 1}, {FixedOver, 2}, {ShaderOver, 3},
                           {FixedOver, 2}, {ShaderOver, 3}, {FixedOver, 2}, {ShaderOver, 3}}},
};
static const struct pixel clearPixel = {{.25f, .125f, .625f, .875f, .625f, .5f, .1875f, .375f, .5f, .625f}};
static const struct pixel seedPixel = {{.125f, .25f, .375f, .75f, .8125f, .375f, .5f, .625f, .25f, .5f}};
static const float inputs[4] = {.125f, .25f, .375f, .5f};

static inline struct pixel reference(const struct plan *test, unsigned x, unsigned y)
{
    struct pixel p = clearPixel;
    for (unsigned i = 0; i < test->count; ++i) {
        const struct draw d = test->draws[i];
        const struct box r = boxes[d.box];
        if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h) continue;
        if (d.op == Seed) {
            p = seedPixel;
        } else if (d.op == Green) {
            p.v[5] -= .0625f;
        } else if (d.op == Fetch) {
            const struct pixel old = p;
            const float *a = old.v, *b = old.v + 4, *c = old.v + 6;
            p = (struct pixel){{
                (2*a[0] + c[0] + b[0]) / 4, (2*a[1] + b[1] + inputs[1]) / 4,
                (2*a[2] + c[2] + inputs[2]) / 4, (a[3] + c[3]) / 2,
                (2*b[0] + inputs[0] + a[0]) / 4, (2*b[1] + inputs[3] + c[0]) / 4,
                c[1], a[2], (c[3] + b[0]) / 2, (c[2] + a[1]) / 2
            }};
        } else if (d.op == Light) {
            const float source[] = {.25f, .125f, .0625f, .25f};
            for (unsigned j = 0; j < 4; ++j) p.v[j] = source[j] + p.v[j] * .75f;
        } else if (d.op == FixedOver || d.op == ShaderOver) {
            // Two distinct straight colours at half opacity. Only target 0 changes.
            const float r = p.v[4], g = p.v[5];
            const float rgb[3] = {d.op == FixedOver ? r : g, d.op == FixedOver ? g : .5f, d.op == FixedOver ? .25f : r};
            for (unsigned j = 0; j < 3; ++j) p.v[j] = (rgb[j] + p.v[j]) / 2;
            p.v[3] = 1 - (1 - p.v[3]) / 2;
        }
    }
    return p;
}
