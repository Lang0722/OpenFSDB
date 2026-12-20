#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "openfsdb/fsdb.hpp"

namespace openfsdb::detail {

inline void require(bool condition, const char *message) {
    if (!condition)
        throw Error(message);
}

// Bounds-checked little-endian reader over one in-memory FSDB block.
class Cursor {
  public:
    explicit Cursor(const std::vector<uint8_t> &bytes, size_t offset = 0, bool big_endian = false)
        : bytes_(bytes), p(offset), big_endian_(big_endian) {}

    const std::vector<uint8_t> &bytes_;
    size_t p;
    bool big_endian_ = false;

    uint8_t u8() {
        require(p < bytes_.size(), "truncated byte");
        return bytes_[p++];
    }
    uint16_t u16() {
        require(p + 2 <= bytes_.size(), "truncated u16");
        uint16_t v = big_endian_ ? static_cast<uint16_t>((bytes_[p] << 8) | bytes_[p + 1])
                                 : static_cast<uint16_t>(bytes_[p] | (bytes_[p + 1] << 8));
        p += 2;
        return v;
    }
    uint32_t u32() {
        require(p + 4 <= bytes_.size(), "truncated u32");
        uint32_t v = 0;
        if (big_endian_) {
            for (int i = 0; i < 4; ++i)
                v = (v << 8) | bytes_[p + i];
        } else {
            std::memcpy(&v, &bytes_[p], 4);
        }
        p += 4;
        return v;
    }
    uint64_t u64() {
        require(p + 8 <= bytes_.size(), "truncated u64");
        uint64_t v = 0;
        if (big_endian_) {
            for (int i = 0; i < 8; ++i)
                v = (v << 8) | bytes_[p + i];
        } else {
            std::memcpy(&v, &bytes_[p], 8);
        }
        p += 8;
        return v;
    }
    std::string str() {
        size_t q = p;
        while (q < bytes_.size() && bytes_[q] != 0)
            ++q;
        require(q < bytes_.size(), "unterminated string");
        std::string s(reinterpret_cast<const char *>(&bytes_[p]), q - p);
        p = q + 1;
        return s;
    }
    void skip(size_t n) {
        require(p + n <= bytes_.size(), "skip past end");
        p += n;
    }
};

inline uint32_t load_u32(const std::vector<uint8_t> &bytes, size_t offset) {
    require(offset + 4 <= bytes.size(), "u32 out of range");
    uint32_t v;
    std::memcpy(&v, &bytes[offset], 4);
    return v;
}

inline uint64_t load_u64(const std::vector<uint8_t> &bytes, size_t offset) {
    require(offset + 8 <= bytes.size(), "u64 out of range");
    uint64_t v;
    std::memcpy(&v, &bytes[offset], 8);
    return v;
}

inline std::string cstr_at(const std::vector<uint8_t> &bytes, size_t offset, size_t limit) {
    size_t end = offset;
    while (end < offset + limit && end < bytes.size() && bytes[end])
        ++end;
    return std::string(reinterpret_cast<const char *>(&bytes[offset]), end - offset);
}

inline bool printable_ascii(const std::string &s) {
    for (unsigned char c : s)
        if (c < 0x20 || c >= 0x7f)
            return false;
    return true;
}

} // namespace openfsdb::detail
