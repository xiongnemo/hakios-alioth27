// SPDX-License-Identifier: MIT
#include "glass_reference.h"
#include "glass_check_reference.h"
#include "fixed_reference.h"
#include <assert.h>
#include <stdio.h>

static uint8_t backdrop[GlassBytes], reference[GlassBytes], observed[GlassBytes];

// Exercise the proposed colour range on the host. The widths and alpha
// stay full precision. This checks the arithmetic, not Metal compilation.
static void tintHalf(unsigned x, unsigned y, double a, uint8_t *p)
{
    if (!a) {
        memcpy(p, (uint8_t[]){255, 0, 255, 255}, 4);
        return;
    }
    _Float16 light = 0;
    for (unsigned i = 1; i <= 3; ++i) {
        double dx = glassField(x^1, y, i) - glassField(x, y, i);
        double dy = glassField(x, y^1, i) - glassField(x, y, i);
        double width = fmax(1., fabs(dx)+fabs(dy));
        _Float16 band = (_Float16)glassClamp(1. - fabs(glassField(x, y, i))/(width*(1u<<i)));
        light = (_Float16)(light + band*(_Float16)(.5/(1u<<i)));
    }
    for (unsigned c = 0; c < 3; ++c) {
        _Float16 tint = (_Float16)(light + (_Float16)(.375 - .125*c));
        p[c] = glassByte(tint*a);
    }
    p[3] = glassByte(a);
}

static void checkPair(enum glassKind kind)
{
    unsigned zero = 0, partial = 0;
    for (unsigned y = 0; y < GlassSide; ++y) for (unsigned x = 0; x < GlassSide; ++x) {
        unsigned j = 4*(y*GlassSide+x);
        double a;
        if (kind == GlassEdge) {
            a = glassEdgePixel(x, y, reference+j);
            tintHalf(x, y, a, observed+j);
        } else {
            a = glassLensPixel(backdrop, x, y, reference+j);
            if (glassSample(backdrop, x+.25, y+.25, 3) == 0.) memset(observed+j, 0, 4);
            else glassLensPixel(backdrop, x, y, observed+j);
        }
        zero += a == 0.;
        partial += a > 0. && a < 1.;
    }
    struct glassDiff d = glassCompare(observed, reference);
    if (kind == GlassEdge) assert(zero == 29544 && partial == 1156);
    else assert(zero == 25431 && partial == 9852);
    assert(!d.bad && d.worst <= (kind == GlassEdge ? 1u : 0u));
    printf("host %s zero=%u partial=%u full=%u max=%u\n",
           kind == GlassEdge ? "edge" : "lens", zero, partial, GlassPixels-zero-partial, d.worst);
}

static void checkFixed(void)
{
    unsigned total = 0, tag = 0;
    for (unsigned round = 0; round <= FixedRounds; ++round) {
        unsigned mask = 0;
        for (unsigned step = 0; step < 2*FixedCounts; ++step) {
            struct fixedTrial t = fixedTrialAt(round, step);
            unsigned target = fixedCounts[t.index]-1;
            assert(t.tag == ++tag && t.tag + 128 <= 255);
            assert(t.index == (round%2 ? 3-step/2 : step/2));
            assert(t.draw == (round+step)%2 && target < FixedMax);
            for (unsigned g = 0; g < 2; ++g) {
                assert(!fixedExpectedClears(0, g, 448*448, t));
                assert(!fixedExpectedClears(1, g, 65535, t));
                assert(fixedExpectedClears(1, g, 65536, t) == (g && t.draw ? 0 : target+1));
                assert(fixedExpectedClears(1, g, 256*320, t) == (g && t.draw ? 0 : target+1));
            }
            mask |= 1u << (t.index*2+t.draw);
            total += target+1;
            for (unsigned i = 0; i <= target; ++i) {
                for (unsigned inside = 0; inside < 2; ++inside) {
                    float c[4];
                    fixedColour(i, t.tag, inside, c);
                    // Metal returns half through fl_half. The UNORM8
                    // conversion must survive half rounding on the quad.
                    for (unsigned ch = 0; ch < 4; ++ch) {
                        float f = inside ? (float)(_Float16)c[ch] : c[ch];
                        assert((unsigned)(255.f*f+.5f) == (ch == 3 ? 255 : (ch == 1 ? t.tag : i+1) + inside*128));
                    }
                }
            }
        }
        assert(mask == 255);
    }
    assert(total == 1050);
    unsigned char image[4*64*64];
    struct fixedTrial draw = fixedTrialAt(1, 0);
    assert(draw.draw == 1 && draw.index == 3 && draw.tag == 9);
    for (unsigned i = 0; i < 64*64; ++i) memcpy(image+4*i, (unsigned char[]){44, 9, 44, 255}, 4);
    assert(fixedBad(image, 64, 43, draw) == 32*32);
    for (unsigned y = 16; y < 48; ++y) for (unsigned x = 16; x < 48; ++x)
        memcpy(image+4*(y*64+x), (unsigned char[]){172, 137, 172, 255}, 4);
    assert(!fixedBad(image, 64, 43, draw));
    assert(fixedBad(image, 64, 42, draw) == 4096);
    assert(fixedBad(image, 64, 43, fixedTrialAt(1, 1)) == 4096);
    image[sizeof(image)-1] = 0;
    assert(fixedBad(image, 64, 43, draw) == 1);
    struct fixedFit fit = fixedFitTime((double[]){5.25, 21, 52.5, 102});
    assert(fit.slope == 2.25 && fit.base == 3.);
    assert(fixedMedian((double[]){8., 3., -4., 30., 1., 5.}) == 4.);
    puts("fixed reference PASS");
}

static void checkFixedTiles(void)
{
    unsigned hits[2] = {0}, batches = 0, outputs = 0;
    assert(fixedCounts[0] == 1 && fixedCounts[1] == 8);
    for (unsigned priv = 0; priv < 2; ++priv) for (unsigned j = 0; j <= FixedSizes; ++j) {
        const struct fixedShape s = fixedShapeAt(j);
        if (s.w*s.h < 65536) continue;
        for (unsigned r = 0; r <= FixedRounds; ++r) {
            unsigned mask = 0;
            for (unsigned k = 0; k < 2*FixedCounts; ++k) {
                const struct fixedTrial t = fixedTrialAt(r, k);
                const unsigned n = fixedCounts[t.index];
                if (n > fixedCounts[1]) continue;
                assert(t.index < 2 && t.draw < 2);
                mask |= 1u << (t.index*2+t.draw);
                for (unsigned fp = 0; fp < 2; ++fp) {
                    assert(!fixedExpectedTiles(0, 0, s.w, s.h, fp, t));
                    assert(!fixedExpectedTiles(1, 1, s.w, s.h, fp, t));
                    unsigned got = fixedExpectedTiles(1, 0, s.w, s.h, fp, t);
                    assert(got == (t.draw && s.w*s.h*(fp ? 8 : 4) <= 1024*1024 ? n : 0));
                    hits[fp] += got;
                }
                ++batches;
                outputs += n;
            }
            assert(mask == 15);
        }
    }
    assert(batches == 112 && outputs == 504 && hits[0] == 252 && hits[1] == 126);
    puts("fixed tile schedule PASS");
}

static void checkFixedSeams(unsigned w, unsigned h)
{
    static _Float16 a[448*640][4], b[448*640][4];
    assert(w <= 448 && h <= 640 && (w*8)%256 == 0);
    for (unsigned flip = 0; flip < 2; ++flip) {
        // Construct A in clear and scissored-draw order. Sample that
        // actual host image into B independently of the pixel oracle.
        for (unsigned i = 0; i < w*h; ++i)
            memcpy(a[i], (_Float16[]){flip, 1, 1-flip, 1}, 8);
        for (unsigned y = 5; y < h-11; ++y) for (unsigned x = 3; x < w-7; ++x) {
            const unsigned key = 1 + (x >> 8) + 4*(y >> 8) + flip*64;
            memcpy(a[w*y+x], (_Float16[]){(x&255)/256.f, (y&255)/256.f, key/256.f, .5f}, 8);
        }
        for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
            const int dx = flip ? -1 : 1;
            unsigned u = (unsigned)fmin(w-1, fmax(0, (int)x+dx));
            unsigned v = (unsigned)fmin(h-1, fmax(0, (int)y-dx));
            const _Float16 *p = a[v*w+u];
            memcpy(b[y*w+x], (_Float16[]){p[1],p[2],p[0],p[3]}, 8);
        }
        for (unsigned read = 0; read < 2; ++read) {
            unsigned char *raw = (unsigned char *)(read ? b : a);
            assert(!fixedSeamDiff(raw, w, h, flip, read).bad);
            assert(fixedSeamDiff(raw, w, h, 1-flip, read).bad == w*h);
            // Corrupt the top and bottom edges, both sides of row 224
            // and, on the three-row image, both sides of row 448.
            const unsigned rows[] = {0, h-1, 223, 224, 447, 448};
            const unsigned count = h == 640 ? 6 : 4;
            for (unsigned i = 0; i < count; ++i) raw[8*(w*rows[i] + 11)+i] ^= 1;
            struct fixedDiff d = fixedSeamDiff(raw, w, h, flip, read);
            assert(d.bad == count && d.first == 11);
        }
    }
}

static void checkFixedCaps(void)
{
    const unsigned expectedHits[] = {0,126,378,504}, expectedBlocks[] = {0,126,630,1008};
    const struct fixedShape sizes[] = {{256,320}, {448,448}, {384,448}, {448,640}};
    const unsigned plans[] = {1,2,2,3};
    assert(FixedExtra == 2 && !fixedBlocks(384,448,0));
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned w = sizes[i].w, h = sizes[i].h;
        assert(fixedBlocks(w, h, 1) == plans[i]);
        if (i >= 2) assert(fixedExtra[i-2].w == w && fixedExtra[i-2].h == h);
        if (i) checkFixedSeams(w, h);
    }
    for (unsigned cap = 1; cap <= 3; ++cap) for (unsigned on = 0; on <= 1; ++on) {
        unsigned hits = 0, blocks = 0, batches = 0, outputs = 0, pairs = 0;
        for (unsigned layout = 0; layout < 2; ++layout) for (unsigned i = 0; i < 4; ++i) {
            unsigned n = plans[i];
            assert(!fixedExpectedPasses(on, 1, cap, n, 8));
            if (n > 1) pairs += 2*fixedExpectedPasses(on, 0, cap, n, 2);
            for (unsigned r = 0; r <= FixedRounds; ++r) for (unsigned k = 0; k < 2*FixedCounts; ++k) {
                const struct fixedTrial t = fixedTrialAt(r,k);
                if (t.index > 1) continue;
                unsigned got = fixedExpectedPasses(on, 0, cap, n, t.draw ? fixedCounts[t.index] : 0);
                hits += got;
                blocks += got*n;
                outputs += fixedCounts[t.index];
                ++batches;
            }
        }
        assert(batches == 224 && outputs == 1008);
        assert(hits == expectedHits[cap*on] && blocks == expectedBlocks[cap*on]);
        assert(pairs == (!on || cap == 1 ? 0u : cap == 2 ? 16u : 24u));
    }
    puts("fixed caps and seam references PASS");
}

static void checkFixedSizes(void)
{
    static unsigned char image[8*448*448];
    const struct fixedShape expected[] = {{64,64}, {192,192}, {448,448}, {256,320}};
    assert(FixedSizes + 1 == sizeof(expected)/sizeof(expected[0]));
    for (unsigned i = 0; i <= FixedSizes; ++i) {
        struct fixedShape s = fixedShapeAt(i);
        assert(s.w == expected[i].w && s.h == expected[i].h && s.w*4 % 256 == 0);
        unsigned bytes = 4*s.w*s.h;
        assert(bytes > 0 && bytes <= sizeof(image));
        struct fixedTrial clear = fixedTrialAt(0, 0), draw = fixedTrialAt(0, 1);
        memset(image, 0xa5, bytes);
        assert(fixedBadRect(image, s.w, s.h, 0, clear) == s.w*s.h);
        for (unsigned j = 0; j < bytes; j += 4) memcpy(image+j, (unsigned char[]){1,1,1,255}, 4);
        assert(!fixedBadRect(image, s.w, s.h, 0, clear));
        for (unsigned j = 1; j < bytes; j += 4) image[j] = 2;
        assert(fixedBadRect(image, s.w, s.h, 0, draw) == s.w*s.h/4);
        for (unsigned y = 0; y < s.h/2; ++y) for (unsigned x = 0; x < s.w/2; ++x)
            memcpy(image + 4*((s.h/4+y)*s.w+s.w/4+x), (unsigned char[]){129,130,129,255}, 4);
        assert(!fixedBadRect(image, s.w, s.h, 0, draw));
        image[0] ^= 1;
        image[bytes-1] ^= 1;
        assert(fixedBadRect(image, s.w, s.h, 0, draw) == 2);

        if (s.w*s.h < 65536) continue;
        for (unsigned d = 0; d < 2; ++d) {
            struct fixedTrial t = fixedTrialAt(6, 6+d);
            assert(t.draw == d && t.index == 3);
            for (unsigned y = 0; y < s.h; ++y) for (unsigned x = 0; x < s.w; ++x) {
                unsigned centre = d && x-s.w/4 < s.w/2 && y-s.h/4 < s.h/2;
                float c[4];
                fixedColourScale(43, t.tag, centre, 256.f, c);
                _Float16 rgba[4] = {c[0], c[1], c[2], c[3]};
                memcpy(image+8*(s.w*y+x), rgba, 8);
            }
            assert(!fixedBad16(image, s.w, s.h, 43, t));
            assert(fixedBad16(image, s.w, s.h, 42, t) == s.w*s.h);
            for (unsigned c = 0; c < 8; ++c) image[bytes*2-1-9*c] ^= 1;
            assert(fixedBad16(image, s.w, s.h, 43, t) == 8);
        }
    }
}

static void checkFold(void)
{
    static uint8_t ref[FoldPairs][FoldBytes], a[FoldBytes], b[FoldBytes];
    struct FoldBlock block[FoldPairs];
    for (unsigned i = 0; i < FoldPairs; ++i) {
        foldBlock(&block[i], i);
        foldReference(&block[i], ref[i]);
        const uint32_t *box = block[i].shape[i & 1u];
        unsigned cx = box[0] + block[i].edge[0], cy = box[1] + block[i].edge[1];
        unsigned edge = cx + box[2] + block[i].edge[2];
        const uint8_t *row = ref[i] + 4*FoldW*cy;
        assert(edge + 3 < FoldW);
        assert(row[4*cx] == (i >= 2 ? 255 : 0));
        assert(row[4*edge+2] == 255 && row[4*edge+1] == 0);
        assert(row[4*(edge+1)+1] == 255 && row[4*(edge+3)+1] == 0);
        assert(!foldCompare(ref[i], ref[i], ref[i]).bad);
        for (unsigned j = 0; j < i; ++j) {
            assert((memcmp(&block[i], &block[j], 256) == 0) == ((i & 1u) == (j & 1u)));
            assert(foldCompare(ref[i], ref[j], ref[i]).diff > 0);
        }
    }
    memcpy(a, ref[0], sizeof(a));
    memcpy(b, a, sizeof(b));
    b[0] ^= 1;
    b[1] ^= 1;
    struct FoldDiff d = foldCompare(a, b, ref[0]);
    assert(d.diff == 1 && d.bad == 1);
    d = foldCompare(b, b, ref[0]);
    assert(d.diff == 0 && d.bad == 1);
    a[FoldBytes-1] ^= 1;
    d = foldCompare(a, b, ref[0]);
    assert(d.diff == 2 && d.bad == 2);
}

int main(void)
{
    checkFold();
    checkFixed();
    checkFixedSizes();
    checkFixedTiles();
    checkFixedCaps();
    glassBackdrop(backdrop);
    assert(glassSample(backdrop, 0., 0., 0) == 212./255.);
    assert(glassSample(backdrop, .25, .25, 0) == 211.25/255.);
    checkPair(GlassEdge);
    checkPair(GlassLens);
    // One code is allowed. Two bad channels in a pixel count once.
    observed[0] = 1;
    assert(glassCompare(observed, reference).bad == 0);
    observed[1] = observed[2] = 2;
    observed[GlassBytes-1] = 255;
    struct glassDiff d = glassCompare(observed, reference);
    assert(d.bad == 2 && d.first == 1 && d.worst == 255);
    struct glassTime sample;
    assert(glassReadTime("us=512.00 cyc=204800 sp=73 spalu=3", &sample));
    assert(sample.us == 512. && sample.cycles == 204800 && (double)sample.cycles/GlassPixels == 2.);
    const char *invalid[] = {
        NULL, "", "us=nan cyc=1 sp=0", "us=1.02e3 cyc=600000 sp=1", "us=0.00 cyc=1 sp=1",
        "us=8.00 cyc=0 sp=1", "us=8.00 cyc=16 sp=1", "us=8.00 cyc=99999 sp=1",
        "us=8.00 cyc=-3200 sp=1", "us=8.00 cyc=18446744073709551616 sp=1",
        "us=8.00 cyc=3200", "us=8.00 cyc=3200 sp=", "us=8.00 cyc=3200 sp=1 cyc=3299"
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) assert(!glassReadTime(invalid[i], &sample));
    puts("glass reference PASS");
}
