// SPDX-License-Identifier: MIT
// The CPU oracle compares complete RGBA16F images, including the cleared border.
#pragma once
#include <stdint.h>
#include <string.h>

enum { SameW = 448, SameH = 448, SamePitch = SameW*8, SameBytes = SamePitch*SameH,
       SameTargets = 20, SameRepeats = 4, SamePairs = 6 };
enum sameTest { SameRepeat, SameConstant, SameVertex, SameUnread, SameClear, SamePass, SameBlit,
                SameCPU, SameSpecial, SameTarget, SameVolatile, SameEmpty, SameQueue, SameTests };
static const char *const sameLabels[SameTests] = {
    "repeat", "constant", "vertex", "unread", "clear", "pass", "blit",
    "cpu", "special", "target", "volatile", "empty", "queue"
};

static inline unsigned sameWant(unsigned test)
{
    return test == SameRepeat || test == SameUnread;
}

static inline int sameAccept(unsigned actual, unsigned expected, unsigned bad)
{
    return actual == expected && !bad;
}

struct sameInputs { float vertices[4][2], rgba[16], clear[4]; };
static inline struct sameInputs sameData(unsigned test, unsigned image)
{
    // Float bit patterns .25 -> .375 and -.75 -> -.5 differ by one byte.
    // The 64-byte UBO reads through its last float. Its byte 31 is unused.
    struct sameInputs d = {
        {{-.75f,.75f},{.75f,.75f},{-.75f,-.75f},{.75f,-.75f}},
        {.25f,.5f,.625f + image/64.f,[15]=.75f},
        {.125f,.25f,.375f,1.f}
    };
    if (test == SameConstant) d.rgba[0] = .375f;
    if (test == SameVertex) d.vertices[0][0] = -.5f;
    if (test == SameUnread) d.rgba[7] = .5f;
    if (test == SameClear) d.clear[0] = .1875f;
    return d;
}

static inline unsigned sameBad(const void *bytes, unsigned test, unsigned image)
{
    // These binary16 values are independent of the float buffers supplied to Metal.
    const uint16_t clear[4] = {test == SameClear ? 0x3200 : 0x3000, 0x3400, 0x3600, 0x3c00};
    const uint16_t draw[4] = {test == SameConstant ? 0x3600 : 0x3400, 0x3800,
                              (uint16_t)(0x3900 + 32*image), test == SameSpecial ? 0x3b00 : 0x3a00};
    unsigned bad = 0;
    const unsigned char *p = bytes;
    for (unsigned y = 0; y < SameH; ++y) for (unsigned x = 0; x < SameW; ++x, p += 8) {
        int inside = x >= 56 && x < 392 && y >= 56 && y < 392;
        // Moving the top left corner to (112,56) puts the left edge on
        // 6*x + y = 728. No pixel centre lies on that edge.
        if (test == SameVertex && 12*x + 2*y + 7 < 1456) inside = 0;
        bad += memcmp(p, inside ? draw : clear, 8) != 0;
    }
    return bad;
}
