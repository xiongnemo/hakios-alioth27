// SPDX-License-Identifier: MIT
// A650 only. Inspect an already compiled camera pipeline, including a cache
// hit. Never include this diagnostic in a shader or its cache generation.
#pragma once

#include "kernel.hpp"
#include <cstdio>
#include <cstring>

namespace arcturus::engine {

inline bool cameraStats(const Kernel& k, const char* name, char* line, size_t capacity) {
    static constexpr const char* names[] = {"cam_raw", "cam_b", "cam_c", "cam_d", "cam_e", "cam_read", "cam_write"};
    if (!name || !line || !capacity || !k.words || !k.instrlen || k.instrlen > k.numWords / 32) return false;
    bool known = false;
    for (auto candidate : names) known |= !strcmp(name, candidate);
    if (!known) return false;

    // Only the instruction region. Constant data can look like instructions.
    // Trim trailing alignment zeroes, not internal NOPs (or code past a branch).
    unsigned slots = k.instrlen * 16;
    if (k.constantDataSize && k.constantDataOffset / 8 < slots) return false;
    while (slots && !(k.words[2 * slots - 1] | k.words[2 * slots - 2])) --slots;
    if (!slots) return false;

    // Mesa src/freedreno/isa/ir3-cat*.xml (gen 6), ir3-common.xml and
    // ir3/ir3.c. Count the static schedule, including repeats and delay
    // slots. No weighting by executed branches, loop counts or waves.
    unsigned cat[8] = {}, instr = 0, nop = 0, ldib = 0, isam = 0, stib = 0, pre = 0;
    bool preamble = false;
    for (unsigned i = 0; i < slots; ++i) {
        const unsigned lo = k.words[i * 2], hi = k.words[i * 2 + 1], c = hi >> 29;
        // cat1 multi-destination moves use the repeat field for a sub-opcode.
        const bool multi = c == 1 && ((hi >> 25) & 3) == 2;
        const unsigned rep = (hi >> 8) & (!c ? 7u : c <= 4 && !multi ? 3u : 0u);
        unsigned delay = 0;
        if ((c == 2 || c == 3) && !rep)
            delay = ((hi >> 11) & 1) | (((c == 2 ? hi >> 19 : lo >> 15) & 1) << 1);
        // Mesa lists preamble instructions separately (SHPS through SHPE).
        const unsigned op0 = hi & 0xe7820000u;
        if (op0 == 0x03820000u) preamble = true;
        if (preamble) {
            pre += 1 + rep + delay;
            if (op0 == 0x04020000u) preamble = false;
            continue;
        }
        cat[c] += 1 + rep;
        cat[0] += delay;
        instr += 1 + rep + delay;
        nop += delay;
        if (!op0) nop += 1 + rep;
        if (c == 5 && ((hi >> 22) & 31) <= 2) ++isam; // ISAM, ISAML or ISAMM
        if (c == 6 && (hi & 0x00300100u) == 0x00200000u && ((lo >> 20) & 7) == 6) {
            const unsigned op = (lo >> 14) & 63;
            ldib += op == 6;
            stib += op == 29 && !(lo & 1);
        }
    }
    if (preamble) return false;
    int n = std::snprintf(line, capacity, "cam-gpu ir3 %s slots=%u instr=%u nop=%u cat=%u/%u/%u/%u/%u/%u/%u/%u "
                          "ldib=%u isam=%u stib=%u full=%d half=%d wave=%u pre=%u", name, slots, instr, nop,
                          cat[0], cat[1], cat[2], cat[3], cat[4], cat[5], cat[6], cat[7], ldib, isam, stib,
                          k.maxReg + 1, k.maxHalfReg + 1, k.doubleThreadsize ? 128u : 64u, pre);
    return n > 0 && size_t(n) < capacity;
}

}  // namespace arcturus::engine
