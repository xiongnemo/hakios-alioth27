// SPDX-License-Identifier: MIT
// Private to compiler.cpp. An archive owns its compiled bytes independently of
// the optional disk cache. Its keys are identifiers, never paths to read.
namespace {
constexpr uint32_t kArchiveMagic = 0x41425241;  // ARBA
constexpr uint32_t kArchiveVersion = 2;
constexpr size_t kArchiveHeader = 20, kArchiveTag = 32;
constexpr size_t kArchiveLimit = 16u << 20, kArchiveEntries = 4096;

bool archiveRead(int fd, void* dst, size_t size) {
    auto* p = static_cast<uint8_t*>(dst);
    while (size) {
        ssize_t n = ::read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        size -= n;
    }
    return true;
}

bool archiveWrite(int fd, const void* src, size_t size) {
    auto* p = static_cast<const uint8_t*>(src);
    while (size) {
        ssize_t n = ::write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        size -= n;
    }
    return true;
}

#if defined(__APPLE__) || defined(ARCTURUS_ARCHIVE_OPENSSL)
// An imported, copied or replaced archive is not automatically trustworthy,
// even in a private app directory. Keep the installation secret outside
// Library/Caches and independent of both the URL and any cache override.
// Trust boundary: the app's own HOME and its user, like the compiler cache.
struct ArchiveSecret {
    uint8_t key[32]{};
    ~ArchiveSecret() {
        volatile uint8_t* p = key;
        for (size_t i = 0; i < sizeof(key); ++i) p[i] = 0;
    }
    bool load(bool create) {
        // Concurrent first saves of different archives share one secret.
        static std::mutex keyLock;
        std::lock_guard<std::mutex> guard(keyLock);
        const char* home = getenv("HOME");
        if (!home || *home != '/') return false;
        constexpr int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
        int h = open(home, flags | O_DIRECTORY);
        if (h < 0) return false;
        int lib = openat(h, "Library", flags | O_DIRECTORY);
        close(h);
        if (lib < 0) return false;
        struct stat st;
        bool ok = !fstat(lib, &st) && st.st_uid == geteuid() && !(st.st_mode & (S_IWGRP | S_IWOTH));
        if (ok) ok = get(lib, flags, create);
        close(lib);
        return ok;
    }
    bool get(int lib, int flags, bool create) {
        constexpr auto name = ".arcturus-archive-key";
        int fd = openat(lib, name, flags);
        if (fd < 0 && errno == ENOENT && create) {
#ifdef __APPLE__
            arc4random_buf(key, sizeof(key));
#else
            if (RAND_bytes(key, sizeof(key)) != 1) return false;
#endif
            fd = openat(lib, name, O_WRONLY | O_NOFOLLOW | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) {
                bool ok = archiveWrite(fd, key, sizeof(key));
                if (!close(fd) && ok) return true;
                unlinkat(lib, name, 0);
                return false;
            }
            if (errno == EEXIST) fd = openat(lib, name, flags);
        }
        if (fd < 0) return false;
        struct stat st;
        bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                  (st.st_mode & 0777) == 0600 && st.st_nlink == 1 && st.st_size == off_t(sizeof(key)) &&
                  archiveRead(fd, key, sizeof(key));
        close(fd);
        return ok;
    }
};
#endif

// The HMAC covers the complete envelope and every payload, verified before
// parsing. If the host lacks the crypto backend, never accept unsigned files.
bool archiveTag(const std::string& data, uint8_t* tag, bool writing) {
#if defined(__APPLE__) || defined(ARCTURUS_ARCHIVE_OPENSSL)
    ArchiveSecret secret;
    if (!secret.load(writing)) return false;
    uint8_t digest[kArchiveTag];
#ifdef __APPLE__
    CCHmac(kCCHmacAlgSHA256, secret.key, sizeof(secret.key), data.data(), data.size(), digest);
    if (!writing) return timingsafe_bcmp(digest, tag, sizeof(digest)) == 0;
#else
    unsigned size = 0;
    if (!HMAC(EVP_sha256(), secret.key, sizeof(secret.key), reinterpret_cast<const uint8_t*>(data.data()),
              data.size(), digest, &size) || size != sizeof(digest)) return false;
    if (!writing) return CRYPTO_memcmp(digest, tag, sizeof(digest)) == 0;
#endif
    memcpy(tag, digest, sizeof(digest));
    return true;
#else
    (void)data; (void)tag; (void)writing;
    return false;
#endif
}

void archiveInit(std::string& data, uint32_t gen) {
    if (!data.empty()) return;
    const uint32_t header[] = {kArchiveMagic, kArchiveVersion, a6xx::kChipId, gen, 0};
    static_assert(sizeof(header) == kArchiveHeader);
    data.append(reinterpret_cast<const char*>(header), sizeof(header));
}
}  // namespace

bool BinaryArchive::add(const std::string& key, const CompiledKernel* kernel, const CompiledProgram* program) {
    if (key.empty() || key.size() > 128 || generation_ != stageCacheGen() || bool(kernel) == bool(program)) return false;
    if (program && (!program->vs || !program->fs || program->vs->stage.kind != kStageVertex ||
                    program->fs->stage.kind != kStageFragment)) return false;
    std::lock_guard<std::mutex> guard(lock_);
    if (entries_.count(key)) return true;
    if (entries_.size() >= kArchiveEntries) return false;
    archiveInit(data_, generation_);
    CacheWriter w;
    w.out.swap(data_);
    const size_t old = w.out.size();
    w.str(key);
    w.u32(0);
    w.u32(0);
    const size_t start = w.out.size();
    if (kernel) kernelCacheEncode(w, *kernel, true);
    else stageCacheEncode(w, *program->vs);
    const size_t split = w.out.size();
    if (program) stageCacheEncode(w, *program->fs);
    w.out.swap(data_);
    if (data_.size() > kArchiveLimit - kArchiveTag) {
        data_.resize(old);
        return false;
    }
    entries_.emplace(key, Entry{start, split, data_.size()});
    const uint32_t sizes[] = {uint32_t(split - start), uint32_t(data_.size() - split)};
    const uint32_t count = uint32_t(entries_.size());
    memcpy(data_.data() + start - sizeof(sizes), sizes, sizeof(sizes));
    memcpy(data_.data() + kArchiveHeader - sizeof(count), &count, sizeof(count));
    return true;
}

std::unique_ptr<CompiledKernel> BinaryArchive::kernel(const std::string& key) {
    std::lock_guard<std::mutex> guard(lock_);
    auto it = entries_.find(key);
    if (generation_ != stageCacheGen() || it == entries_.end()) return nullptr;
    const auto& e = it->second;
    if (e.split != e.end) return nullptr;
    const auto* p = reinterpret_cast<const uint8_t*>(data_.data());
    return kernelCacheDecode({p + e.start, p + e.end}, true);
}

bool BinaryArchive::stages(const std::string& key, std::unique_ptr<CompiledStage>& vs, std::unique_ptr<CompiledStage>& fs) {
    std::lock_guard<std::mutex> guard(lock_);
    auto it = entries_.find(key);
    if (generation_ != stageCacheGen() || it == entries_.end()) return false;
    const auto& e = it->second;
    if (e.split == e.end) return false;
    const auto* p = reinterpret_cast<const uint8_t*>(data_.data());
    vs = stageCacheDecode({p + e.start, p + e.split});
    fs = stageCacheDecode({p + e.split, p + e.end});
    return vs && fs && vs->stage.kind == kStageVertex && fs->stage.kind == kStageFragment &&
           (!fs->iboBase || fs->iboBase == vs->stage.k.numSsbos);
}

bool BinaryArchive::write(const char* path) {
    if (!path || !*path || generation_ != stageCacheGen()) return false;
    std::lock_guard<std::mutex> guard(lock_);
    archiveInit(data_, generation_);
    uint8_t tag[kArchiveTag];
    if (!archiveTag(data_, tag, true)) return false;
    std::string tmp = std::string(path) + ".XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0) return false;
    bool ok = archiveWrite(fd, data_.data(), data_.size()) && archiveWrite(fd, tag, sizeof(tag));
    if (!close(fd) && ok && !rename(tmp.c_str(), path)) return true;
    unlink(tmp.c_str());
    return false;
}

// Called once, before publication. Bound all slices here. Each hit also
// applies exactly the compiler cache's stage or kernel validation.
bool BinaryArchive::read(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) || st.st_size < off_t(kArchiveHeader + kArchiveTag) ||
        uint64_t(st.st_size) > kArchiveLimit) {
        close(fd);
        return false;
    }
    data_.resize(size_t(st.st_size) - kArchiveTag);
    uint8_t tag[kArchiveTag];
    bool ok = archiveRead(fd, data_.data(), data_.size()) && archiveRead(fd, tag, sizeof(tag));
    close(fd);
    if (!ok || !archiveTag(data_, tag, false)) return false;
    const auto* bytes = reinterpret_cast<const uint8_t*>(data_.data());
    CacheReader r{bytes, bytes + data_.size()};
    if (r.u32() != kArchiveMagic || r.u32() != kArchiveVersion || r.u32() != a6xx::kChipId ||
        r.u32() != generation_) return false;
    const uint32_t count = r.count(14);
    if (!r.ok || count > kArchiveEntries) return false;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t n = r.count(1);
        if (!n || n > 128) return false;
        std::string key(reinterpret_cast<const char*>(r.p), n);
        r.p += n;
        uint32_t first = r.u32(), second = r.u32();
        if (!r.ok || !first || uint64_t(first) + second > uint64_t(r.end - r.p)) return false;
        size_t start = size_t(r.p - bytes);
        Entry e{start, start + first, start + first + second};
        if (!entries_.emplace(std::move(key), e).second) return false;
        r.p = bytes + e.end;
    }
    return r.p == r.end;
}
