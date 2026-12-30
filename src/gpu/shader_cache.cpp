// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/shader_cache.hpp"

#include "core/log.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unistd.h>
#include <vector>

namespace kestrel {

namespace {
// Shaders are well below this. The 3D tables libplacebo makes for tone mapping
// are above it: they change with the picture and would push the shaders out.
constexpr size_t kMaxObject = 1u << 20;
constexpr size_t kMaxTotal = 32u << 20;
constexpr size_t kMaxFile = 2 * kMaxTotal;

// Tells whether anything was added. (pl_cache_signature() says it exactly, but
// only libplacebo 7 has it; Ubuntu 24.04 has 6.338.)
uint64_t contents(pl_cache c) { return uint64_t(pl_cache_objects(c)) << 40 ^ uint64_t(pl_cache_size(c)); }
} // namespace

std::string ShaderCache::default_dir()
{
    const char *d = std::getenv("CACHE_DIRECTORY");
    const std::string s = d ? d : "";
    return s.substr(0, s.find(':')); // systemd lists several with ':'
}

ShaderCache::~ShaderCache()
{
    if (saver_.joinable())
        saver_.join();
    pl_cache_destroy(&cache_);
}

void ShaderCache::open(pl_log log, pl_gpu gpu, const std::string &dir)
{
    if (dir.empty() || cache_)
        return;
    path_ = dir + "/shaders.cache";
    pl_cache_params p{};
    p.log = log;
    p.max_object_size = kMaxObject;
    p.max_total_size = kMaxTotal;
    cache_ = pl_cache_create(&p);
    if (std::ifstream f(path_, std::ios::binary); f) {
        std::vector<uint8_t> data(kMaxFile + 1);
        f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()));
        const size_t n = size_t(f.gcount());
        // Every object is checked against its own hash; what is damaged is left out.
        if (n > kMaxFile || pl_cache_load(cache_, data.data(), n) < 0) {
            pl_cache_reset(cache_);
            KLOGW("gpu", "shader cache %s can't be used: shaders are built again", path_.c_str());
        }
    }
    saved_ = contents(cache_);
    KLOGI("gpu", "shader cache %s: %d shaders", path_.c_str(), objects());
    pl_gpu_set_cache(gpu, cache_);
}

void ShaderCache::save()
{
    if (!cache_)
        return;
    std::lock_guard<std::mutex> lk(save_m_);
    const uint64_t now = contents(cache_);
    if (now == saved_)
        return;
    // To memory first: the cache is locked meanwhile, and the display thread may need it.
    std::vector<uint8_t> data;
    pl_cache_save_ex(
        cache_,
        [](void *priv, size_t size, const void *ptr) {
            auto *v = static_cast<std::vector<uint8_t> *>(priv);
            const auto *b = static_cast<const uint8_t *>(ptr);
            v->insert(v->end(), b, b + size);
        },
        &data);
    const std::string tmp = path_ + "." + std::to_string(getpid());
    errno = 0;
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
    bool ok = f && std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (f && std::fclose(f) != 0)
        ok = false;
    ok = ok && std::rename(tmp.c_str(), path_.c_str()) == 0;
    if (ok) {
        saved_ = now;
        save_failed_ = false;
        return;
    }
    const std::string why = std::strerror(errno);
    if (f)
        std::remove(tmp.c_str());
    if (!save_failed_)
        KLOGW("gpu", "can't write the shader cache %s: %s (shaders are built again next time)", path_.c_str(),
              why.c_str());
    save_failed_ = true;
}

void ShaderCache::save_soon()
{
    if (!cache_ || saving_.exchange(true))
        return;
    if (saver_.joinable())
        saver_.join(); // finished: saving_ was false
    saver_ = std::thread([this] {
        save();
        saving_ = false;
    });
}

} // namespace kestrel
