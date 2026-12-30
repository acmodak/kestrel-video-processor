// SPDX-License-Identifier: GPL-3.0-or-later
// Shaders built before, kept in a file between runs (libplacebo's own cache:
// translated shaders and the driver's pipelines), so an AI upscaling model
// doesn't hold the picture for seconds each time it is loaded. The file only
// ever saves time: missing, damaged or not writable, shaders are built as usual.
#pragma once

#include <libplacebo/cache.h>
#include <libplacebo/gpu.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace kestrel {

class ShaderCache {
public:
    ShaderCache() = default;
    ~ShaderCache(); // after the GPU is gone: it uses the cache until then
    ShaderCache(const ShaderCache &) = delete;
    ShaderCache &operator=(const ShaderCache &) = delete;

    // The folder systemd made for the service (CacheDirectory=), "" without one.
    static std::string default_dir();

    // Read `dir`/shaders.cache and give it to the GPU. "": no cache.
    void open(pl_log log, pl_gpu gpu, const std::string &dir);
    // Write the file if anything was added. Not for the display thread.
    void save();
    // The same on a thread of its own; nothing if one is still writing.
    void save_soon();

    int objects() const { return cache_ ? pl_cache_objects(cache_) : 0; }

private:
    pl_cache cache_ = nullptr;
    std::string path_;
    std::mutex save_m_;
    uint64_t saved_ = 0;       // what the file holds, see contents(); under save_m_
    bool save_failed_ = false; // said once; under save_m_
    std::atomic<bool> saving_{false};
    std::thread saver_;
};

} // namespace kestrel
