// SPDX-License-Identifier: MIT
#pragma once
#include <cstdio>
#include <cstdlib>
#include <map>
#include "arcturus-engine/fake_gpu.hpp"
#include "test.hpp"

namespace {
using namespace arcturus::engine;
// Save the *inputs* of the first submission of each shape, before the fake writes even one byte.
// The main IB alone would miss the draws replayed in tiles, draw groups and descriptor tables.
// The fake allocates deterministic handles and addresses. No process addresses are saved.
class Capture : public FakeGpu {
public:
    explicit Capture(FILE* file) : file_(file) {}
    int call(uint32_t request, void* data, size_t size) override {
        if (request == kGemSubmit && file_ != nullptr) {
            const auto* s = static_cast<const MsmGemSubmit*>(data);
            const auto* bos = reinterpret_cast<const MsmSubmitBo*>(uintptr_t(s->bos));
            const auto* cmds = reinterpret_cast<const MsmSubmitCmd*>(uintptr_t(s->cmds));
            auto write = [&](const void* p, size_t count) { CHECK_EQ(std::fwrite(p, 1, count, file_), count); };
            write(&s->nr_cmds, sizeof s->nr_cmds);
            write(cmds, sizeof(*cmds) * s->nr_cmds);
            write(&s->nr_bos, sizeof s->nr_bos);
            write(bos, sizeof(*bos) * s->nr_bos);
            for (unsigned i = 0; i < s->nr_bos; i++) {
                const uint64_t bytes = sizes_.at(bos[i].handle);
                const auto all = memory(bos[i].presumed, bytes);
                CHECK_EQ(all.size(), bytes);
                write(&bytes, sizeof bytes);
                write(all.data(), all.size());
            }
            file_ = nullptr;
        }
        const int e = FakeGpu::call(request, data, size);
        if (e == 0 && request == kGemNew && file_ != nullptr) {
            const auto* b = static_cast<const MsmGemNew*>(data);
            sizes_[b->handle] = b->size;
        }
        if (e == 0 && request == kHakiosSurface && file_ != nullptr) {
            const auto* b = static_cast<const HakiosSurface*>(data);
            if (b->handle) sizes_[b->handle] = b->size;
        }
        return e;
    }
private:
    FILE* file_;
    std::map<uint32_t, uint64_t> sizes_;
};
}  // namespace
