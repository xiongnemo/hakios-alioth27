// SPDX-License-Identifier: MIT
// Integer oracle for a synthetic four-column keyboard. No Metal or device inputs.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    KeyW = 1080, KeyH = 2400, KeySide = 234, KeyBytes = KeyW * KeyH * 4,
    KeyPixels = KeySide * KeySide * 100, KeyRounds = 6, KeyTargets = 5
};
enum keyShape { KeyGrid, KeyStack, KeySpread, KeyLarge };
enum keyOp { KPlain, KVary, KTex, KSnap, KMulti, KAlu, KDeriv, KKill };
struct keyCase {
    const char *label, *ref, *vs, *fs;
    enum keyShape shape;
    enum keyOp op;
    unsigned count;
    int fixed;
};

static const struct keyCase keyCases[] = {
    {"fixed",    "fixed", "kv",  "kf_fixed",    KeyGrid, KPlain, 0, 1},
    {"fetch",    "fixed", "kv",  "kf_fetch",    KeyGrid, KPlain, 0, 0},
    {"per",      "fetch", "kvp", "kf_per",      KeyGrid, KVary,  0, 0},
    {"lin",      "fetch", "kvl", "kf_lin",      KeyGrid, KVary,  0, 0},
    {"xy",       "fetch", "kv",  "kf_xy",       KeyGrid, KVary,  0, 0},
    {"perxy",    "fetch", "kvp", "kf_perxy",    KeyGrid, KVary,  0, 0},
    {"linxy",    "fetch", "kvl", "kf_linxy",    KeyGrid, KVary,  0, 0},
    {"perfix",   "fixed", "kvp", "kf_perfix",   KeyGrid, KVary,  0, 1},
    {"linfix",   "fixed", "kvl", "kf_linfix",   KeyGrid, KVary,  0, 1},
    {"xyfix",    "fixed", "kv",  "kf_xyfix",    KeyGrid, KVary,  0, 1},
    {"perxyfix", "fixed", "kvp", "kf_perxyfix", KeyGrid, KVary,  0, 1},
    {"linxyfix", "fixed", "kvl", "kf_linxyfix", KeyGrid, KVary,  0, 1},
    {"tex1",     "xy",    "kv",  "kf_one",      KeyGrid, KTex,   1, 0},
    {"tex3",     "xy",    "kv",  "kf_three",    KeyGrid, KTex,   3, 0},
    {"snap1",    "tex1",  "kv",  "kf_one",      KeyGrid, KSnap,  1, 0},
    {"snap3",    "tex3",  "kv",  "kf_three",    KeyGrid, KSnap,  3, 0},
    {"multi3",   "tex3",  "kv",  "kf_three",    KeyGrid, KMulti, 3, 0},
    {"alu5",     "xy",    "kv",  "kf_alu",      KeyGrid, KAlu,   5, 0},
    {"alu50",    "alu5",  "kv",  "kf_alu",      KeyGrid, KAlu,  50, 0},
    {"alu200",   "alu5",  "kv",  "kf_alu",      KeyGrid, KAlu, 200, 0},
    {"stack",    "stack", "kv",  "kf_fetch",    KeyStack,KPlain, 0, 0},
    {"spread",   "stack", "kv",  "kf_fetch",    KeySpread,KPlain,0, 0},
    {"large",    "fetch", "kv",  "kf_fetch",    KeyLarge,KPlain, 0, 0},
    {"deriv",    "xy",    "kv",  "kf_deriv",    KeyGrid, KDeriv, 0, 0},
    {"kill0",    "xy",    "kv",  "kf_kill",     KeyGrid, KKill,  0, 0},
    {"kill50",   "kill0", "kv",  "kf_kill",     KeyGrid, KKill, 50, 0},
    {"unordered","fetch", "kv",  "kf_fetch",    KeyGrid, KPlain, 0, 0}
};
enum { KeyOrdered = sizeof(keyCases)/sizeof(keyCases[0]) - 1 };

static inline unsigned keyPasses(const struct keyCase *c)
{
    return c->shape == KeyStack || c->shape == KeySpread ? 5u : 1u;
}

static inline unsigned keyDraws(const struct keyCase *c)
{
    return c->shape == KeyLarge ? 25u : 100u/keyPasses(c);
}

struct keyBox { unsigned x, y, side, layer; };

static inline struct keyBox keyBoxAt(const struct keyCase *c, unsigned pass, unsigned draw)
{
    unsigned i = draw/5;
    if (c->shape == KeyLarge) return (struct keyBox){54 + 504*(i%2), 878 + 482*(i/2), 468, draw%5};
    // Five passes of 20 draws for BOTH sides of the overlap pair. The union
    // of one hundred disjoint squares would be larger than the screen.
    if (c->shape == KeyStack) i += pass*4;
    if (c->shape == KeySpread) i = (draw + pass*4)%20;
    return (struct keyBox){49 + 252*(i%4), 990 + 252*(i/4), KeySide, draw%5};
}

static inline int keyStripe(unsigned x) { return (x >> 4) & 1; }

static inline void keySeed(uint8_t *out)
{
    for (unsigned y = 0; y < KeyH; ++y) for (unsigned x = 0; x < KeyW; ++x, out += 4) {
        out[0] = 0;
        out[1] = (uint8_t)(255*keyStripe(y));
        out[2] = (uint8_t)(255*keyStripe(x));
        out[3] = 255;
    }
}

// UNORM8 source-over at alpha 85/255. No ties, including intermediate stores.
// The additive input is a fragment-dependent tag, never an accumulated float.
static inline void keyExpected(uint8_t *out, const struct keyCase *c, unsigned pass)
{
    keySeed(out);
    for (unsigned j = 0; j < keyDraws(c); ++j) {
        const struct keyBox b = keyBoxAt(c, pass, j);
        for (unsigned y = 0; y < b.side; ++y) for (unsigned x = 0; x < b.side; ++x) {
            if (c->op == KKill && c->count && x < b.side/2) continue;
            uint8_t *p = out + ((b.y + y)*KeyW + b.x + x)*4;
            const unsigned u = c->op == KPlain ? 0 : x >= b.side/2;
            const unsigned v = c->op == KPlain ? 0 : y >= b.side/2;
            unsigned tag = 0;
            if (c->op == KTex || c->op == KSnap || c->op == KMulti) {
                tag = 3*keyStripe(b.x+x);
                if (c->count == 3) tag += 5*keyStripe(b.y+y+7) + 7*keyStripe(b.x+x+11);
            } else if (c->op == KAlu) tag = 4*(u+1);
            else if (c->op == KDeriv) tag = 4;
            p[0] = (uint8_t)(7 + 3*b.layer + tag + (2*p[0]+1)/3);
            p[1] = (uint8_t)(19 + 4*b.layer + 12*v + (2*p[1]+1)/3);
            p[2] = (uint8_t)(11 + 5*b.layer + 8*u + (2*p[2]+1)/3);
            p[3] = 255;
        }
    }
}

static inline unsigned keyCompare(const uint8_t *got, const uint8_t *ref, unsigned *worst)
{
    unsigned bad = 0;
    for (unsigned i = 0; i < KeyBytes; i += 4) {
        if (!memcmp(got+i, ref+i, 4)) continue;
        ++bad;
        for (unsigned j = 0; j < 4; ++j) {
            const unsigned delta = (unsigned)abs((int)got[i+j] - ref[i+j]);
            if (delta > *worst) *worst = delta;
        }
    }
    return bad;
}

static inline double keyMedian6(const double *values)
{
    double a[KeyRounds];
    for (unsigned i = 0; i < KeyRounds; ++i) {
        unsigned j = i;
        while (j && a[j-1] > values[i]) { a[j] = a[j-1]; --j; }
        a[j] = values[i];
    }
    return (a[2] + a[3])*.5;
}
