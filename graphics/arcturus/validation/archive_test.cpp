// SPDX-License-Identifier: MIT
// Exercise the plug-in's C entry points without a window server or a GPU.
#include <cstdio>
#if defined(ARCTURUS_ARCHIVE_OPENSSL)
#include <openssl/hmac.h>
#endif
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

// Keep the private signing location separate from the disposable cache.
// Never use the developer's own home directory in a test.
struct Home {
    const bool hadHome = getenv("HOME") != nullptr;
    const std::string home = hadHome ? getenv("HOME") : "";
    char dir[48] = "/tmp/arcturus-archive-home-XXXXXX";
    bool ok = mkdtemp(dir) != nullptr;
    std::string library = std::string(dir) + "/Library";
    std::string key = library + "/.arcturus-archive-key";
    Home() {
        CHECK(ok);
        if (ok) ok = mkdir(library.c_str(), 0700) == 0 && setenv("HOME", dir, 1) == 0;
        CHECK(ok);
    }
    ~Home() {
        if (hadHome) setenv("HOME", home.c_str(), 1);
        else unsetenv("HOME");
        if (!ok) return;
        unlink(key.c_str());
        rmdir(library.c_str());
        rmdir(dir);
    }
};

struct Function {
    std::string bytes;
    explicit Function(const char* name) : bytes(readBytes(std::string("out/host/kernels/") + name + ".bc")) {
        CHECK(!bytes.empty());
    }
    operator arcturus_engine_binary_function() const { return {bytes.data(), bytes.size(), nullptr, 0}; }
};

bool fileArchivesSupported() {
#if defined(__APPLE__) || defined(ARCTURUS_ARCHIVE_OPENSSL)
    return hasCompiler();
#else
    return false;
#endif
}
unsigned requests;
}  // namespace

TEST(binary_archive_allows_an_opt_out_on_the_A650) {
    auto on = [](const char* args) { return hm_archive_requested(0x06050002u, "SystemCheck", args); };
    CHECK(on("a=1 metal_archive=SystemCheck b=2"));
    CHECK(on("metal_archive=1"));    // every client
    CHECK(on(""));
    for (const char* s : {"metal_archive", "metal_archive=", "metal_archive=0", "metal_archive=System",
                          "metal_archive=Other", "metal_archive=SystemCheck metal_archive=SystemCheck"})
        CHECK(!on(s));
    CHECK(!hm_archive_requested(0x06030500u, "SystemCheck", "metal_archive=SystemCheck"));
}

TEST(binary_archive_reopens_render_and_compute_after_full_cache_eviction) {
    if (!fileArchivesSupported()) return;
    Home privateHome;
    if (!privateHome.ok) return;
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
    const auto saved = readBytes(file.path);
    CHECK(saved.size() >= 52 && !memcmp(saved.data(), "ARBA\002\000\000\000", 8));
    CHECK(saved.find("HMCK") != std::string::npos);
    auto pos = saved.find("HMCS");
    CHECK(pos != std::string::npos && saved.find("HMCS", pos + 4) != std::string::npos);
    // A cache hit in this process is not a hit in a different, empty archive.
    requests = 0;
    setPhaseLog([](const char*) { ++requests; });
    a = arcturus_engine_archive_open(nullptr);
    CHECK(!arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, cs, nullptr));
    CHECK(!arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, vs, fs, 80, 1));
    arcturus_engine_archive_free(a);
    cache.clear();
    unsetenv("ARCTURUS_ENGINE_CACHE");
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
    // The live handle also owns its bytes and supports reserialization.
    CHECK_EQ(unlink(file.path), 0);
    CHECK(arcturus_engine_archive_save(a, file.path));
    CHECK(readBytes(file.path) == saved);
    setPhaseLog(nullptr);
    CHECK_EQ(requests, 0u);
    arcturus_engine_archive_free(a);
    CHECK(render && name == arcturus_engine_program_name(render));
    CHECK(compute && resources && resources == arcturus_engine_kernel_resource_count(compute));
    arcturus_engine_program_free(render);
    arcturus_engine_kernel_free(compute);
}

TEST(binary_archive_refuses_stale_corrupt_and_unsafe_files) {
    if (!fileArchivesSupported()) return;
    Home privateHome;
    if (!privateHome.ok) return;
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
    CHECK(bytes.find("HMCK") != std::string::npos);
    CHECK(bytes.find(cs.bytes) == std::string::npos);
    const auto reject = [&](std::string bad) {
        std::ofstream(file.path, std::ios::binary).write(bad.data(), bad.size());
        CHECK(!arcturus_engine_archive_open(file.path));
    };
    // Tamper with the version, chip, generation, count, payload and tag.
    for (size_t i : {size_t(4), size_t(8), size_t(12), size_t(16), bytes.size() / 2, bytes.size() - 1}) {
        auto bad = bytes;
        bad[i] ^= 1;
        reject(bad);
    }
#ifdef ARCTURUS_ARCHIVE_OPENSSL
    // Give malformed test records the correct tag, to test the envelope
    // parser independently of authentication. The key is a disposable fixture.
    auto key = readBytes(privateHome.key);
    const auto authenticated = [&](std::string body) {
        uint8_t tag[32];
        unsigned n = 0;
        CHECK(key.size() == 32 && HMAC(EVP_sha256(), key.data(), 32,
            reinterpret_cast<const uint8_t*>(body.data()), body.size(), tag, &n) && n == sizeof(tag));
        body.append(reinterpret_cast<const char*>(tag), sizeof(tag));
        return body;
    };
    if (bytes.size() > 63) {
        auto body = bytes.substr(0, bytes.size() - 32);
        CHECK(authenticated(body) == bytes);
        // Bad magic, version, chip, generation, count, key size, payload size.
        for (size_t i : {0u, 4u, 8u, 12u, 16u, 20u, 24u + unsigned(uint8_t(body[20]))}) {
            if (i >= body.size()) { CHECK(false); break; }
            auto bad = body;
            bad[i] ^= 1;
            reject(authenticated(bad));
        }
        auto duplicate = body + body.substr(20);
        duplicate[16] = 2;
        reject(authenticated(duplicate));
        reject(authenticated(body + "x"));
    }
#endif
    reject(bytes.substr(0, bytes.size() - 1));
    reject(bytes + "x");
    std::ofstream(file.path, std::ios::binary).write(bytes.data(), bytes.size());
    bool before = compilerSetApple3(!compilerApple3Enabled());
    CHECK(!arcturus_engine_archive_open(file.path));
    compilerSetApple3(before);
    CHECK_EQ(chmod(file.path, 0666), 0);
    CHECK(!arcturus_engine_archive_open(file.path));
    CHECK_EQ(chmod(file.path, 0600), 0);
    struct stat st{};
    CHECK_EQ(lstat(privateHome.key.c_str(), &st), 0);
    CHECK_EQ(st.st_size, 32);
    CHECK_EQ(st.st_mode & 0777u, 0600u);
    {
        Home stranger;
        if (!stranger.ok) return;
        CHECK(!arcturus_engine_archive_open(file.path));
        CHECK(access(stranger.key.c_str(), F_OK) != 0); // read never provisions a key
        auto* blank = arcturus_engine_archive_open(nullptr);
        Scratch other;
        CHECK(arcturus_engine_archive_save(blank, other.path));
        arcturus_engine_archive_free(blank);
        CHECK(!arcturus_engine_archive_open(file.path)); // a different private key
    }
    if (st.st_size == 32) {
        CHECK_EQ(chmod(privateHome.key.c_str(), 0644), 0);
        CHECK(!arcturus_engine_archive_open(file.path));
        CHECK_EQ(chmod(privateHome.key.c_str(), 0600), 0);
        Scratch keyLink;
        CHECK_EQ(unlink(keyLink.path), 0);
        CHECK_EQ(rename(privateHome.key.c_str(), keyLink.path), 0);
        CHECK_EQ(symlink(keyLink.path, privateHome.key.c_str()), 0);
        CHECK(!arcturus_engine_archive_open(file.path));
        CHECK_EQ(unlink(privateHome.key.c_str()), 0);
        CHECK_EQ(rename(keyLink.path, privateHome.key.c_str()), 0);
    }
    Scratch link;
    CHECK_EQ(unlink(link.path), 0);
    CHECK_EQ(symlink(file.path, link.path), 0);
    CHECK(!arcturus_engine_archive_open(link.path));
}

#if !defined(__APPLE__) && !defined(ARCTURUS_ARCHIVE_OPENSSL)
TEST(binary_archive_never_serializes_unsigned_when_backend_missing) {
    if (!hasCompiler()) return;
    Scratch file;
    auto* a = arcturus_engine_archive_open(nullptr);
    CHECK(a);
    CHECK(!arcturus_engine_archive_save(a, file.path));
    arcturus_engine_archive_free(a);
    CHECK(!arcturus_engine_archive_open(file.path));
}
#endif
