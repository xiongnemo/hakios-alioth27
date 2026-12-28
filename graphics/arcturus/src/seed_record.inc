// SPDX-License-Identifier: MIT
// Optional private request metadata for a cold bench run. The sidecar has no
// bitcode, instructions, source paths, process name or unselected uniforms.
// Length + fingerprint are only catalogue hints. The host checks the full
// cache key, then compares the complete serialization to a private reference.
static uint64_t seedFingerprint(const void* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    auto data = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ data[i]) * 0x100000001b3ull;
    return h;
}

static void seedRequest(const std::string& path, char kind, const void* p, size_t n,
                        const FunctionConstants& constants, unsigned ibo, unsigned samples,
                        const KnownBuffer* known, const KernelStageInput* desc, bool split) {
    const char* enabled = getenv("ARCTURUS_ENGINE_RECIPE");
    if (!enabled || strcmp(enabled, "1") || path.empty() || cacheReadOnly.load() || probe().mask ||
        constants.size() > 4096 || tLinked.size() > 256) return;
    if (known && (known->fold.empty() || known->bytes.size() != known->fold.size() ||
                  known->bytes.size() > 256 || std::all_of(known->fold.begin(), known->fold.end(),
                      [](uint8_t x) { return x != 0; }))) return; // never export a whole unmasked uniform block
    std::string row = "R1 ";
    row += kind;
    auto put = [&](uint64_t x) { row += ' '; row += std::to_string(x); };
    auto module = [&](const void* b, size_t size, const FunctionConstants& fc) {
        put(size);
        put(seedFingerprint(b, size));
        put(fc.size());
        for (const auto& c : fc) {
            put(c.index);
            put(c.bits);
            for (auto high : c.more) put(high);
        }
    };
    module(p, n, constants);
    put(tLinked.size());
    for (const auto& l : tLinked) {
        if (l.name.empty() || l.name.size() > 4096 || l.constants.size() > 4096) return;
        put(l.scoped);
        row += ' ';
        const char* hex = "0123456789abcdef";
        for (unsigned char x : l.name) { row += hex[x >> 4]; row += hex[x & 15]; }
        module(l.bitcode.data(), l.bitcode.size(), l.constants);
    }
    if (kind == 'S') {
        put(ibo); put(samples);
        put(known ? known->binding : 0);
        put(known ? known->bytes.size() : 0);
        if (known) {
            for (auto bit : known->fold) put(bit);
            for (size_t i = 0; i < known->bytes.size(); ++i)
                if (known->fold[i]) put(known->bytes[i]);
        }
    } else if (kind == 'K') {
        put(split); put(desc != nullptr);
        if (desc) {
            put(desc->indexType); put(desc->indexBufferIndex);
            put(desc->attributes.size());
            for (auto& a : desc->attributes) {
                put(a.location); put(a.format); put(a.offset); put(a.bufferIndex);
            }
            put(desc->layouts.size());
            for (auto& a : desc->layouts) {
                put(a.bufferIndex); put(a.stride); put(a.stepFunction); put(a.stepRate);
            }
        }
    } else {
        put(ibo); put(samples); // F: binding and length
    }
    if (row.size() >= 65536) return;
    row += '\n';
    std::string dest = path + ".req", tmp = dest + ".XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0) return;
    bool ok = write(fd, row.data(), row.size()) == ssize_t(row.size());
    if (close(fd) != 0 || !ok || rename(tmp.c_str(), dest.c_str()) != 0) unlink(tmp.c_str());
}

static void seedFold(const void* p, size_t n, const FunctionConstants& fc, uint32_t binding, size_t length) {
    if (!getenv("ARCTURUS_ENGINE_RECIPE") || !length || length > 256) return;
    // Same inputs and order as hm_fold_key in the runtime.
    uint64_t h = seedFingerprint(p, n);
    auto mix = [&](uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
    for (auto& c : fc) { mix(c.index); mix(c.bits); }
    mix(binding); mix(length);
    for (const char* b = kCacheBuild; *b; ++b) mix(uint8_t(*b));
    char leaf[80];
    snprintf(leaf, sizeof leaf, "/%08x-fold-%016llx.stage", stageCacheGeneration(), (unsigned long long)h);
    seedRequest(stageCacheLocalPath(leaf), 'F', p, n, fc, binding, unsigned(length), nullptr, nullptr, false);
}
