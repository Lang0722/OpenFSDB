#pragma once

#include <cstdint>
#include <vector>

namespace openfsdb::detail {

// LZO is loaded lazily with dlopen so that the library has no link-time LZO
// dependency.  zlib is used directly.
class Decompressor {
  public:
    using LzoFunction = int (*)(const unsigned char *, unsigned long, unsigned char *,
                                unsigned long *, void *);

    Decompressor();
    bool available() const;
    std::vector<std::vector<uint8_t>> candidates(const std::vector<uint8_t> &compressed) const;

  private:
    LzoFunction lzo1x_ = nullptr;
    LzoFunction lzo1c_ = nullptr;
};

Decompressor &decompressor();

} // namespace openfsdb::detail
