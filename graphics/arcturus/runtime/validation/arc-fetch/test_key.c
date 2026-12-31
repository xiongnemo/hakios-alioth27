// SPDX-License-Identifier: MIT
#include "key_reference.h"
#include <assert.h>
#include <stdio.h>

static uint8_t seed[KeyBytes], reference[KeyBytes], observed[KeyBytes];

static void checkCases(void)
{
    static const struct {
        const char *name, *control;
        enum keyOp op;
        unsigned count;
    } plan[] = {
        {"fixed","fixed",KPlain,0}, {"fetch","fixed",KPlain,0},
        {"per","fetch",KVary,0}, {"lin","fetch",KVary,0}, {"xy","fetch",KVary,0},
        {"perxy","fetch",KVary,0}, {"linxy","fetch",KVary,0},
        {"perfix","fixed",KVary,0}, {"linfix","fixed",KVary,0}, {"xyfix","fixed",KVary,0},
        {"perxyfix","fixed",KVary,0}, {"linxyfix","fixed",KVary,0},
        {"tex1","xy",KTex,1}, {"tex3","xy",KTex,3},
        {"snap1","tex1",KSnap,1}, {"snap3","tex3",KSnap,3}, {"multi3","tex3",KMulti,3},
        {"alu5","xy",KAlu,5}, {"alu50","alu5",KAlu,50}, {"alu200","alu5",KAlu,200},
        {"stack","stack",KPlain,0}, {"spread","stack",KPlain,0}, {"large","fetch",KPlain,0},
        {"deriv","xy",KDeriv,0}, {"kill0","xy",KKill,0}, {"kill50","kill0",KKill,50},
        {"unordered","fetch",KPlain,0}
    };
    assert(KeyOrdered == 26 && sizeof(plan)/sizeof(plan[0]) == KeyOrdered+1);
    assert(KeyW == 1080 && KeyH == 2400 && KeySide == 234 && KeyTargets == 5 && KeyRounds == 6);
    for (unsigned i = 0; i <= KeyOrdered; ++i) {
        const struct keyCase *c = keyCases+i;
        assert(!strcmp(c->label, plan[i].name) && !strcmp(c->ref, plan[i].control));
        assert(c->op == plan[i].op && c->count == plan[i].count);
        assert(c->fixed == (strstr(c->label, "fix") != NULL));
        assert(c->shape == (i == 20 ? KeyStack : i == 21 ? KeySpread : i == 22 ? KeyLarge : KeyGrid));
        const char *vs = !strncmp(c->label, "per", 3) ? "kvp" : !strncmp(c->label, "lin", 3) ? "kvl" : "kv";
        const char *fs = c->label;
        if (c->op == KPlain && !c->fixed) fs = "fetch";
        if (c->op == KTex || c->op == KSnap || c->op == KMulti) fs = c->count == 1 ? "one" : "three";
        if (c->op == KAlu) fs = "alu";
        if (c->op == KKill) fs = "kill";
        assert(!strcmp(vs, c->vs) && !strncmp(c->fs, "kf_", 3) && !strcmp(fs, c->fs+3));
    }
}

static void checkGeometry(const struct keyCase *c)
{
    static const unsigned x[] = {49,301,553,805}, y[] = {990,1242,1494,1746,1998};
    static const unsigned bigX[] = {54,558}, bigY[] = {878,1360,1842};
    unsigned layers[20] = {0}, pixels = 0;
    const int large = c->shape == KeyLarge, spread = c->shape == KeySpread;
    const unsigned keys = large ? 5 : 20;
    assert(keyPasses(c) == (spread || c->shape == KeyStack ? 5 : 1));
    assert(keyDraws(c)*keyPasses(c) == 5*keys);
    for (unsigned pass = 0; pass < keyPasses(c); ++pass) {
        unsigned hits[20] = {0};
        for (unsigned j = 0; j < keyDraws(c); ++j) {
            struct keyBox b = keyBoxAt(c, pass, j);
            assert(b.side == (large ? 468 : 234) && b.layer == j%5);
            assert(b.x <= KeyW-b.side && b.y <= KeyH-b.side);
            if (c->count == 3) assert(b.x+b.side+11 <= KeyW && b.y+b.side+7 <= KeyH);
            unsigned k = spread ? (j+4*pass)%20 : 4*pass+j/5;
            assert(k < keys);
            assert(b.x == (large ? bigX[k%2] : x[k%4]));
            assert(b.y == (large ? bigY[k/2] : y[k/4]));
            ++hits[k];
            layers[k] |= 1u << b.layer;
            pixels += b.side*b.side;
        }
        // Spread touches every key once. All other passes stack five identical boxes.
        for (unsigned k = 0; k < keys; ++k)
            assert(spread ? hits[k] == 1 : hits[k] == 0 || hits[k] == 5);
    }
    for (unsigned k = 0; k < keys; ++k) assert(layers[k] == 31);
    assert(pixels == KeyPixels && pixels == 5475600);
}

// Independent BGRA seed. Read the texture taps from this immutable input.
static void checkSeed(void)
{
    for (unsigned y = 0; y < KeyH; ++y) for (unsigned x = 0; x < KeyW; ++x) {
        uint8_t *p = seed + 4*(y*KeyW+x);
        p[1] = y%32 < 16 ? 0 : 255;
        p[2] = x%32 < 16 ? 0 : 255;
        p[3] = 255;
    }
    keySeed(reference);
    assert(!memcmp(seed, reference, KeyBytes));
    unsigned worst = 0;
    reference[4*16+2] = 0;
    assert(keyCompare(reference, seed, &worst) == 1 && worst == 255);
}

// The two possible starting values are exact through all five FMAs per iteration.
static float alu(unsigned count, float a)
{
    for (unsigned i = 0; i < count/5; ++i)
        for (unsigned j = 0; j < 5; ++j) a = a*1.f+1.f;
    return 4.f*(a-(count-1.f));
}

static void checkFloat(const struct keyCase *c, unsigned pass)
{
    const float tags[] = {alu(c->count, 0), alu(c->count, 1)};
    unsigned written = 0, worst = 0;
    memcpy(observed, seed, KeyBytes);
    for (unsigned j = 0; j < keyDraws(c); ++j) {
        struct keyBox b = keyBoxAt(c, pass, j);
        for (unsigned y = b.y; y < b.y+b.side; ++y) for (unsigned x = b.x; x < b.x+b.side; ++x) {
            float u = c->op == KPlain ? 0.f : x+.5f-b.x;
            float v = c->op == KPlain ? 0.f : y+.5f-b.y;
            if (c->op == KKill && u < c->count*b.side/100.f) continue;
            unsigned offset = 4*(y*KeyW+x);
            float src[] = {7.f+3*b.layer, 19.f+4*b.layer, 11.f+5*b.layer, 85.f};
            if (u >= .5f*b.side) src[2] += 8.f;
            if (v >= .5f*b.side) src[1] += 12.f;
            if (c->op == KTex || c->op == KSnap || c->op == KMulti) {
                const uint8_t *t = seed+offset;
                src[0] += 3.f*t[2]/255.f;
                if (c->count == 3) src[0] += (5.f*t[7*KeyW*4+1]+7.f*t[11*4+2])/255.f;
            } else if (c->op == KAlu) src[0] += tags[u >= .5f*b.side];
            else if (c->op == KDeriv) src[0] += 4.f*((x+1.5f)-(x+.5f));
            // Store and reload UNORM8 between successive layers.
            float keep = c->fixed ? 1.f-src[3]/255.f : 2.f/3.f;
            for (unsigned ch = 0; ch < 4; ++ch) {
                float out = src[ch]*(1.f/255.f) + observed[offset+ch]/255.f*keep;
                observed[offset+ch] = (uint8_t)(255.f*out+.5f);
            }
            ++written;
        }
    }
    assert(written*keyPasses(c) == (c->op == KKill && c->count ? KeyPixels/2 : KeyPixels));
    keyExpected(reference, c, pass);
    assert(!memcmp(observed, reference, KeyBytes));
    assert(!keyCompare(observed, reference, &worst) && !worst);
}

int main(void)
{
    checkCases();
    checkSeed();
    // Unordered has the same nominal inputs as fetch. This only checks the CPU model.
    for (unsigned i = 0; i <= KeyOrdered; ++i) {
        checkGeometry(keyCases+i);
        for (unsigned p = 0; p < keyPasses(keyCases+i); ++p) checkFloat(keyCases+i, p);
    }
    // Count a one-code error. Multiple bad channels in one pixel count once.
    unsigned worst = 0;
    observed[0] = 1;
    assert(keyCompare(observed, reference, &worst) == 1 && worst == 1);
    observed[1] = 17;
    observed[KeyBytes-1] = 0;
    assert(keyCompare(observed, reference, &worst) == 2 && worst == 255);
    assert(!keyCompare(reference, reference, &worst) && worst == 255);
    assert(keyMedian6((double[]){8., 3., -4., 30., 1., 6.}) == 4.5);
    assert(keyMedian6((double[]){6., 5., 3., 3., 2., 1.}) == 3.);
    puts("key reference PASS 26+1 cases, 5475600 pixels each");
}
