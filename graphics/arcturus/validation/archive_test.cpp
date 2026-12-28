// SPDX-License-Identifier: MIT
// Exercise the plug-in's C entry points without a window server or a GPU.
#include <cstdio>
#include <dirent.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

#include "arcturus-engine/archive.h"
#include "arcturus-engine/compiler.hpp"
#include "../runtime/fp32_probe.h"
#include "test.hpp"

using namespace arcturus::engine;

namespace {
struct Scratch {
    char path[48] = "/tmp/arcturus-archive-XXXXXX";
    Scratch() {
        int fd = mkstemp(path);
        CHECK(fd >= 0);
        if (fd >= 0) close(fd);
    }
    ~Scratch() { unlink(path); }
};

struct Cache {
    char dir[48] = "/tmp/arcturus-stage-XXXXXX";
    const bool hadCache = getenv("ARCTURUS_ENGINE_CACHE"), hadSeed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
    const std::string cache = hadCache ? getenv("ARCTURUS_ENGINE_CACHE") : "";
    const std::string seed = hadSeed ? getenv("ARCTURUS_ENGINE_CACHE_SEED") : "";
    bool ok;
    Cache() : ok(mkdtemp(dir) != nullptr) {
        CHECK(ok);
        if (ok) {
            setenv("ARCTURUS_ENGINE_CACHE", dir, 1);
            unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
        }
    }
    void clear() {
        unsigned stages, kernels;
        trimCompilerCaches(stages, kernels);
        DIR* d = opendir(dir);
        if (!d) return;
        while (auto* e = readdir(d)) {
            if (e->d_name[0] != '.') unlinkat(dirfd(d), e->d_name, 0);
        }
        closedir(d);
    }
    ~Cache() {
        if (!ok) return;
        clear();
        rmdir(dir);
        if (hadCache) setenv("ARCTURUS_ENGINE_CACHE", cache.c_str(), 1);
        else unsetenv("ARCTURUS_ENGINE_CACHE");
        if (hadSeed) setenv("ARCTURUS_ENGINE_CACHE_SEED", seed.c_str(), 1);
        else unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    }
};

std::string readBytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

struct Function {
    std::string bytes;
    explicit Function(const char* name) : bytes(readBytes(std::string("out/host/kernels/") + name + ".bc")) {
        CHECK(!bytes.empty());
    }
    operator arcturus_engine_binary_function() const { return {bytes.data(), bytes.size(), nullptr, 0}; }
};

unsigned requests;
}  // namespace

TEST(binary_archive_requires_one_named_A650_client) {
    auto on = [](const char* args) { return hm_archive_requested(0x06050002u, "SystemCheck", args); };
    CHECK(on("a=1 metal_archive=SystemCheck b=2"));
    for (const char* s : {"", "metal_archive", "metal_archive=", "metal_archive=1", "metal_archive=System",
                          "metal_archive=Other", "metal_archive=SystemCheck metal_archive=SystemCheck"})
        CHECK(!on(s));
    CHECK(!hm_archive_requested(0x06030500u, "SystemCheck", "metal_archive=SystemCheck"));
}

TEST(binary_archive_requires_membership_and_real_cached_stages_and_kernel) {
    if (!hasCompiler()) return;
    Cache cache;
    if (!cache.ok) return;
    const Function vs("tri_color_vs"), fs("tri_color_fs"), cs("fill_id");
    Scratch file;
    auto* a = arcturus_engine_archive_open(nullptr);
    CHECK(a);
    if (!a) return;
    auto* render = arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_ADD, vs, fs, 80, 1);
    auto* compute = arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_ADD, cs, nullptr);
    CHECK(render && compute);
    if (!render || !compute) {
        arcturus_engine_program_free(render);
        arcturus_engine_kernel_free(compute);
        arcturus_engine_archive_free(a);
        return;
    }
    const std::string name = arcturus_engine_program_name(render);
    const unsigned resources = arcturus_engine_kernel_resource_count(compute);
    arcturus_engine_kernel_free(compute);
    arcturus_engine_program_free(render);
    CHECK(arcturus_engine_archive_save(a, file.path));
    arcturus_engine_archive_free(a);
    // A cache hit in this process is not a hit in a different, empty archive.
    requests = 0;
    setPhaseLog([](const char*) { ++requests; });
    a = arcturus_engine_archive_open(nullptr);
    CHECK(!arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, cs, nullptr));
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 80, 1));
    arcturus_engine_archive_free(a);
    unsigned stages, kernels;
    trimCompilerCaches(stages, kernels);
    a = arcturus_engine_archive_open(file.path);
    CHECK(a);
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 70, 1));
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 80, 2));
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, {}, 80, 1));
    arcturus_engine_constant c{};
    c.index = 3;
    c.bits = 1;
    arcturus_engine_binary_function other = cs;
    other.constants = &c;
    other.count = 1;
    CHECK(!arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, other, nullptr));
    arcturus_engine_stage_in input{};
    input.index_type = 1;
    CHECK(!arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, cs, &input));
    render = arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 80, 1);
    compute = arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, cs, nullptr);
    // An intact index is insufficient if the compiler cache was evicted.
    cache.clear();
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 80, 1));
    CHECK(!arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, cs, nullptr));
    setPhaseLog(nullptr);
    CHECK_EQ(requests, 0u);
    arcturus_engine_archive_free(a);
    CHECK(render && name == arcturus_engine_program_name(render));
    CHECK(compute && resources && resources == arcturus_engine_kernel_resource_count(compute));
    arcturus_engine_program_free(render);
    arcturus_engine_kernel_free(compute);
}

TEST(binary_archive_refuses_stale_corrupt_and_unsafe_files) {
    if (!hasCompiler()) return;
    Cache cache;
    if (!cache.ok) return;
    Scratch file;
    CHECK(!arcturus_engine_archive_open(file.path));
    auto* a = arcturus_engine_archive_open(nullptr);
    CHECK(a);
    if (!a) return;
    const Function cs("fill_id");
    auto* k = arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_ADD, cs, nullptr);
    CHECK(k);
    arcturus_engine_kernel_free(k);
    CHECK(arcturus_engine_archive_save(a, file.path));
    arcturus_engine_archive_free(a);
    auto bytes = readBytes(file.path);
    CHECK(bytes.size() > 24);
    if (bytes.size() <= 24) return;
    CHECK(bytes.find("HMCK") == std::string::npos);
    CHECK(bytes.find(cs.bytes) == std::string::npos);
    const auto reject = [&](std::string bad) {
        std::ofstream(file.path, std::ios::binary).write(bad.data(), bad.size());
        CHECK(!arcturus_engine_archive_open(file.path));
    };
    // File version, chip, compiler generation, count, entry and checksum.
    for (size_t i : {size_t(4), size_t(8), size_t(12), size_t(16), bytes.size() / 2, bytes.size() - 1}) {
        auto bad = bytes;
        bad[i] ^= 1;
        if (i <= 16) {
            // A well-formed checksum must never mask a stale or foreign header.
            uint32_t sum = 2166136261u;
            for (size_t j = 0; j < bad.size() - 4; j++) sum = (sum ^ uint8_t(bad[j])) * 16777619u;
            memcpy(bad.data() + bad.size() - 4, &sum, 4);
        }
        reject(bad);
    }
    reject(bytes.substr(0, bytes.size() - 1));
    reject(bytes + "x");
    std::ofstream(file.path, std::ios::binary).write(bytes.data(), bytes.size());
    bool before = compilerSetApple3(!compilerApple3Enabled());
    CHECK(!arcturus_engine_archive_open(file.path));
    compilerSetApple3(before);
    CHECK_EQ(chmod(file.path, 0666), 0);
    CHECK(!arcturus_engine_archive_open(file.path));
    CHECK_EQ(chmod(file.path, 0600), 0);
    Scratch link;
    CHECK_EQ(unlink(link.path), 0);
    CHECK_EQ(symlink(file.path, link.path), 0);
    CHECK(!arcturus_engine_archive_open(link.path));
}
