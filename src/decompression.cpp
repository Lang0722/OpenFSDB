#include "decompression.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>

#include <zlib.h>

namespace openfsdb::detail {
namespace {

void *open_lzo() {
    for (const char *name : {"liblzo2.so.2", "liblzo2.so", "liblzo2.dylib"}) {
        if (void *h = dlopen(name, RTLD_NOW))
            return h;
    }
    return nullptr;
}

bool lzo_try(Decompressor::LzoFunction fn, const std::vector<uint8_t> &in,
             std::vector<uint8_t> &out) {
    if (!fn || in.empty())
        return false;
    size_t cap = 1u << 20;
    for (int attempt = 0; attempt < 8; ++attempt) {
        out.assign(cap, 0);
        unsigned long dstlen = static_cast<unsigned long>(out.size());
        int rc = fn(in.data(), static_cast<unsigned long>(in.size()), out.data(), &dstlen, nullptr);
        if (rc == 0) {
            out.resize(dstlen);
            return true;
        }
        // LZO's output-overrun code is -5.  Grow and retry; other errors
        // mean that this input is not in the requested LZO format.
        if (rc != -5)
            return false;
        cap <<= 1;
    }
    return false;
}

bool zlib_try(const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
    if (in.empty())
        return false;
    size_t cap = 1u << 20;
    for (int attempt = 0; attempt < 8; ++attempt) {
        out.assign(cap, 0);
        uLongf dstlen = static_cast<uLongf>(out.size());
        int rc = uncompress(out.data(), &dstlen, in.data(), static_cast<uLong>(in.size()));
        if (rc == Z_OK) {
            out.resize(dstlen);
            return true;
        }
        if (rc != Z_BUF_ERROR)
            return false;
        cap <<= 1;
    }
    return false;
}

} // namespace

Decompressor::Decompressor() {
    void *handle = open_lzo();
    if (!handle)
        return;
    lzo1x_ = reinterpret_cast<LzoFunction>(dlsym(handle, "lzo1x_decompress_safe"));
    lzo1c_ = reinterpret_cast<LzoFunction>(dlsym(handle, "lzo1c_decompress_safe"));
}

bool Decompressor::available() const {
    return lzo1x_ != nullptr || lzo1c_ != nullptr;
}

std::vector<std::vector<uint8_t>>
Decompressor::candidates(const std::vector<uint8_t> &compressed) const {
    std::vector<std::vector<uint8_t>> out;
    auto add = [&](const std::vector<uint8_t> &value) {
        if (value.empty())
            return;
        if (std::find(out.begin(), out.end(), value) == out.end())
            out.push_back(value);
    };

    std::vector<uint8_t> base, first, second;
    for (int strip = 0; strip < 2; ++strip) {
        if (compressed.size() <= static_cast<size_t>(strip))
            continue;
        base.assign(compressed.begin(), compressed.end() - strip);
        if (lzo_try(lzo1x_, base, first)) {
            add(first);
            if (lzo_try(lzo1x_, first, second))
                add(second);
        }
        if (lzo_try(lzo1c_, base, first)) {
            add(first);
            if (lzo_try(lzo1c_, first, second))
                add(second);
        }
        if (zlib_try(base, first)) {
            add(first);
            if (lzo_try(lzo1c_, first, second))
                add(second);
            if (lzo_try(lzo1x_, first, second))
                add(second);
            if (zlib_try(first, second))
                add(second);
        }
    }
    return out;
}

Decompressor &decompressor() {
    static Decompressor instance;
    return instance;
}

} // namespace openfsdb::detail
