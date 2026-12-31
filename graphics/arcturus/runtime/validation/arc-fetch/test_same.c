// SPDX-License-Identifier: MIT
#include "same_reference.h"
#include <assert.h>
#include <stdio.h>

static uint16_t pixels[SameH][SameW][4];

static unsigned differences(const void *left, const void *right, size_t n)
{
    const unsigned char *a = left, *b = right;
    unsigned changes = 0;
    for (size_t i = 0; i < n; ++i) changes += a[i] != b[i];
    return changes;
}

static uint16_t halfBits(float x)
{
    _Float16 h = (_Float16)x;
    uint16_t bits;
    memcpy(&bits, &h, sizeof(bits));
    return bits;
}

// Reconstruct screen coordinates from the actual vertex bytes and test
// all four directed edges at centres independently of the integer oracle.
static void simulate(unsigned test, unsigned image)
{
    struct sameInputs d = sameData(test, image);
    float x[4], y[4];
    uint16_t colour[2][4];
    static const unsigned order[] = {0,1,3,2};
    for (unsigned k = 0; k < 4; ++k) {
        x[k] = (1.f+d.vertices[order[k]][0])*SameW/2;
        y[k] = (1.f-d.vertices[order[k]][1])*SameH/2;
        colour[0][k] = halfBits(d.clear[k]);
        colour[1][k] = halfBits(k == 3 ? (test == SameSpecial ? .875f : d.rgba[15]) : d.rgba[k]);
    }
    for (unsigned v = 0; v < SameH; ++v) for (unsigned u = 0; u < SameW; ++u) {
        int inside = 1;
        for (unsigned k = 0; k < 4; ++k) {
            unsigned j = (k+1)%4;
            float cross = (x[j]-x[k])*(v+.5f-y[k]) - (y[j]-y[k])*(u+.5f-x[k]);
            if (cross < 0) inside = 0;
        }
        memcpy(pixels[v][u], colour[inside], 8);
    }
}

static void budgetTests(void)
{
    _Static_assert(SameStatCount == 15 && SameRetryLimit == 3, "same stats ABI");
    uint64_t s[SameStatCount] = {[SameClock]=1, [SameSeen]=1};
    assert(sameDecide(s,1,1,1,0,0) == SameAccept);
    assert(sameDecide(s,1,1,0,0,0) == SameReject);
    s[4] = 1;
    assert(sameDecide(s,1,0,0,0,0) == SameAccept);
    assert(sameDecide(s,1,0,1,0,0) == SameReject);
    s[4] = 0;
    s[5] = 1;
    assert(sameDecide(s,1,0,1,0,0) == SameReject);  // capacity, not time
    s[SameBudget] = 1;
    for (unsigned i = 0; i < SameRetryLimit; ++i) {
        assert(sameDecide(s,1,0,1,0,i) == SameRetry);
        assert(sameDecide(s,1,0,0,0,i) == SameRetry);
    }
    assert(sameDecide(s,1,0,1,1,0) == SameReject);
    assert(sameDecide(s,1,0,1,0,3) == SameReject);
    assert(sameDecide(s,1,0,0,0,3) == SameReject);
    s[SameSeen] = 20;
    s[SameClock] = 0; // wall fallback
    s[5] = s[SameBudget] = 6;
    assert(sameDecide(s,20,14,20,0,0) == SameRetry);
    assert(sameDecide(s,20,14,20,0,3) == SameReject);
    assert(sameDecide(s,20,14,0,0,0) == SameReject);
    assert(sameDecide(s,20,13,20,0,0) == SameReject); // missing invalid count
    s[4] = 1;
    assert(sameDecide(s,20,13,20,0,0) == SameReject); // true key mismatch
    s[4] = 10;
    s[2] = 4;
    assert(sameDecide(s,20,0,0,0,0) == SameRetry);
    s[1] = 1;
    --s[2];
    assert(sameDecide(s,20,0,0,0,0) == SameReject);
}

int main(void)
{
    budgetTests();
    _Static_assert(sizeof(pixels) == SameBytes, "packed 448-square RGBA16F");
    _Static_assert(sizeof(((struct sameInputs *)0)->rgba) == 64, "64-byte fragment block");
    assert(SameTargets == 20 && SameW*SameH*SameTargets == 4014080 && SamePairs == 6 && SameTests == 13);
    const struct sameInputs base = sameData(SameRepeat, 0);
    for (unsigned t = 0; t < SameTests; ++t) {
        struct sameInputs d = sameData(t, 0);
        assert(sameLabels[t] && *sameLabels[t]);
        assert(differences(base.vertices,d.vertices,sizeof(d.vertices)) == (t == SameVertex));
        assert(differences(base.rgba,d.rgba,sizeof(d.rgba)) == (t == SameConstant || t == SameUnread));
        assert(differences(base.clear,d.clear,sizeof(d.clear)) == (t == SameClear));
        if (t == SameUnread) assert(((unsigned char *)d.rgba)[31] != ((const unsigned char *)base.rgba)[31]);
        unsigned expected = t == SameRepeat || t == SameUnread;
        assert(sameWant(t) == expected);
        assert(sameAccept(expected, sameWant(t), 0));
        assert(!sameAccept(!expected, sameWant(t), 0));
        simulate(t, 0);
        assert(!sameBad(pixels,t,0));
        pixels[0][0][3] ^= 1;
        pixels[220][220][1] ^= 1;
        assert(sameBad(pixels,t,0) == 2 && !sameAccept(expected, sameWant(t), 2));
    }
    simulate(SameRepeat,0);
    assert(sameBad(pixels,SameVertex,0) == 56*336/2);
    assert(sameBad(pixels,SameConstant,0) == 336*336);
    assert(sameBad(pixels,SameSpecial,0) == 336*336);
    assert(sameBad(pixels,SameClear,0) == SameW*SameH-336*336);
    assert(!sameBad(pixels,SameUnread,0));
    memset(pixels,0,sizeof(pixels));
    assert(sameBad(pixels,SameRepeat,0) == SameW*SameH);
    for (unsigned i = 0; i < SameTargets; ++i) {
        simulate(SameRepeat,i);
        assert(!sameBad(pixels,SameRepeat,i));
        assert(sameBad(pixels,SameRepeat,(i+1)%SameTargets) == 336*336);
    }
    assert(!sameAccept(19,20,0) && !sameAccept(1,0,0) && !sameAccept(20,20,1));
    puts("PASS samefill 13 cases, one-byte inputs, hit counts, pixel mutations and 20 RGBA16F targets");
    return 0;
}
