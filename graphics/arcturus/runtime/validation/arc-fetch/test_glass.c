// SPDX-License-Identifier: MIT
#include "glass_reference.h"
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

int main(void)
{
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
