// Packet validation and a CPU model of the read through the descriptors the fake saw.
// The end-only program makes the boundary explicit: no shader instructions run here.
#include <cerrno>
#include <cstring>

#include "arcturus-engine/command.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "fixtures/end_only.hpp"
#include "test.hpp"

using namespace arcturus::engine;

namespace {
// The A650 reads a dword, even for a ushort (ir3-ssbo-subdword.patch). Model its
// bound in texels separately from the start offset, which never enlarges the view.
uint32_t sampleWord(FakeGpu& gpu, const a6xx::TexConst& view, uint32_t index) {
    const auto* d = view.dword;
    const uint32_t count = (d[1] & 0x7fff) | (((d[1] >> 15) & 0x7fff) << 15);
    if (index >= count) return 0;
    const uint64_t base = d[4] | (uint64_t(d[5] & 0x1ffff) << 32);
    const uint32_t start = (d[2] >> 16) & 63;
    const auto bytes = gpu.memory(base + 4ull * (start + index), 4);
    CHECK_EQ(bytes.size(), 4u);
    if (bytes.size() != 4) return 0;
    return bytes[0] | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

enum class Change { None, Format, Stride, Start, Base, Size, Sampler, DifferentView };

void bufferView(uint32_t offset, Change change, uint32_t count = 19) {
    auto model = std::make_unique<FakeGpu>();
    auto* fake = model.get();
    Gpu gpu(std::move(model));
    std::string why;
    Kernel k = kernels::end_only;
    k.numSsbos = k.numIbos = 1;
    k.numTextureSlots = k.numSamp = 2;
    k.samplerMask = change == Change::Sampler ? 1u : 2u;
    if (change != Change::Sampler) k.isamBuffer[1] = 1;
    auto program = newBuffer(gpu, 4ull * k.numWords, &why);
    auto table = newBuffer(gpu, compute::kTableBytes, &why);
    auto data = newBuffer(gpu, offset + count * 4 + 2, &why);
    CHECK(program && table && data);
    if (!program || !table || !data) return;
    memcpy(program->contents(), k.words, 4ull * k.numWords);
    auto* source = static_cast<uint8_t*>(data->contents());
    for (uint32_t i = 0; i < data->length(); ++i) source[i] = uint8_t(1 + (37 * i % 251));

    Bindings b;
    b.buffers.push_back({data.get(), offset});
    pm4::Stream stream;
    const uint32_t groups[3] = {1, 1, 1};
    auto* bytes = static_cast<uint8_t*>(table->contents());
    bool ok = compute::encode(stream, k, groups, k.localSize, b, nullptr, program->gpuAddress(), table->gpuAddress(), bytes, &why);
    CHECK(ok);
    if (!ok) return;

    // Use an actual IBO from compute::encode. Load the mirror at t#1, leaving t#0
    // as a hole. Corrupt both copies to test shape checks independently of equality.
    a6xx::TexConst view;
    memcpy(view.dword, bytes + compute::kTableIbosAt, sizeof view.dword);
    if (change != Change::Sampler) CHECK(!memcmp(view.dword, bytes + compute::kTableTexConstAt + 64, 64));
    switch (change) {
    case Change::Format: view.dword[0] = a6xx::A6XX_TEX_CONST_0_FMT(a6xx::FMT6_16_UINT); break;
    case Change::Stride: view.dword[2] ^= a6xx::A6XX_TEX_CONST_2_STRUCTSIZETEXELS(1); break;
    case Change::Start: view.dword[2] |= a6xx::A6XX_TEX_CONST_2_STARTOFFSETTEXELS(16); break;
    case Change::Base: view.dword[4] |= 32; break;
    case Change::Size: view.dword[1] |= 0x80000000u; break;
    case Change::DifferentView: --view.dword[1]; break;
    default: break;
    }
    if (change != Change::DifferentView)
        memcpy(bytes + compute::kTableIbosAt, view.dword, sizeof view.dword);
    memcpy(bytes + compute::kTableTexConstAt + 64, view.dword, sizeof view.dword);
    int error = 0;
    const auto& words = stream.words();
    auto commands = gpu.newBo(4ull * words.size(), 0, &error);
    CHECK(commands && !error);
    if (!commands) return;
    memcpy(commands->cpu(), words.data(), 4 * words.size());
    uint32_t fence = 0;
    error = gpu.submit(0, *commands, 0, uint32_t(words.size()), {}, &fence);
    CHECK_EQ(error, 0);
    if (error) return;
    error = gpu.wait(0, fence, 1000000000);
    const auto stats = fake->stats();
    if (change != Change::None) {
        CHECK_EQ(error, ETIMEDOUT);
        CHECK(stats.lastFault.find("ISAM") != std::string::npos);
        return;
    }
    CHECK_EQ(error, 0);
    CHECK_EQ(stats.faults, 0u);
    const auto& d = stats.lastDispatch;
    CHECK_EQ(d.ibo.size(), 1u);
    CHECK_EQ(d.tex.size(), 2u);
    if (d.ibo.size() != 1 || d.tex.size() != 2) return;
    CHECK(memcmp(d.ibo[0].dword, d.tex[1].dword, sizeof view.dword) == 0);
    // Compare to ordinary aligned loads from the original binding, independently
    // of either table. A final partial word still contains the last legal half.
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t word;
        uint16_t lo, hi;
        const auto* p = source + offset + 4 * i;
        memcpy(&word, p, 4);
        memcpy(&lo, p, 2);
        memcpy(&hi, p + 2, 2);
        const uint32_t got = sampleWord(*fake, d.tex[1], i);
        CHECK_EQ(got, word);
        CHECK_EQ(got & 0xffffu, lo);
        CHECK_EQ(got >> 16, hi);
    }
    uint16_t tail;
    memcpy(&tail, source + offset + 4*count, sizeof tail);
    CHECK_EQ(sampleWord(*fake, d.tex[1], count) & 0xffffu, tail);
    CHECK_EQ(sampleWord(*fake, d.tex[1], count + 1), 0u);
    CHECK_EQ(sampleWord(*fake, d.tex[1], UINT32_MAX), 0u);
}
}  // namespace

TEST(fake_isam_buffer_words_and_halves) {
    for (uint32_t offset = 0; offset < 64; offset += 4) bufferView(offset, Change::None);
    bufferView(60, Change::None, 32769);   // crosses TEX_CONST_1's low 15 bits
}

TEST(fake_isam_rejects_bad_buffer_views) {
    for (Change c : {Change::Format, Change::Stride, Change::Start, Change::Base, Change::Size, Change::Sampler, Change::DifferentView})
        bufferView(4, c);
}
