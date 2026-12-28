// SPDX-License-Identifier: MIT
#pragma once

#include "compiler.hpp"
#include <set>
#include <mutex>

namespace arcturus::engine {

// An app URL holds only the index. Shader bytes always come from the
// compiler's usual cache or seed and a key derived from the current AIR.
class BinaryArchive {
public:
    bool read(const char* path);
    bool write(const char* path);
    bool add(const std::string& key);
    bool contains(const std::string& key);
    static std::string kernelKey(const void* bytes, size_t size, const FunctionConstants& constants);
    static std::unique_ptr<CompiledKernel> cachedKernel(const std::string& computedKey);
private:
    std::mutex lock_;
    std::set<std::string> keys_;
    const uint32_t generation_ = stageCacheGen();
};
}  // namespace arcturus::engine
