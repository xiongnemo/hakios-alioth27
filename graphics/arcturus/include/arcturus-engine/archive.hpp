// SPDX-License-Identifier: MIT
#pragma once

#include "compiler.hpp"
#include <map>
#include <mutex>

namespace arcturus::engine {

// Private archive for this user, target and compiler. A single owned byte
// vector backs all records. A lookup never consults a cache or recompiles.
class BinaryArchive {
public:
    bool read(const char* path);
    bool write(const char* path);
    bool add(const std::string& key, const CompiledKernel* kernel, const CompiledProgram* program);
    std::unique_ptr<CompiledKernel> kernel(const std::string& key);
    bool stages(const std::string& key, std::unique_ptr<CompiledStage>& vs, std::unique_ptr<CompiledStage>& fs);
    static std::string kernelKey(const void* bytes, size_t size, const FunctionConstants& constants);
    static std::string renderKey(const void* v, size_t vn, const FunctionConstants& vc, const void* f, size_t fn,
                                 const FunctionConstants& fc, unsigned format, unsigned samples);
private:
    // Compute stores a single kernel (split == end). Render stores VS then FS.
    struct Entry { size_t start, split, end; };
    std::mutex lock_;
    std::map<std::string, Entry> entries_;
    std::string data_;
    const uint32_t generation_ = stageCacheGen();
};
}  // namespace arcturus::engine
