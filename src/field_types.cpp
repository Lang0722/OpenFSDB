#include "field_types.hpp"

#include <algorithm>

#include "codec.hpp"

namespace openfsdb::detail {
namespace {
static uint64_t element_size_impl(uint32_t v,
                                  const std::unordered_map<uint32_t, ArrayType> &arrays) {
    if (v < 0x4f) {
        if (v == 8)
            return 32; // verified primitive widths
        return 1;
    }
    auto it = arrays.find(v);
    if (it == arrays.end())
        return 1;
    const ArrayType &ad = it->second;
    uint64_t r = element_size_impl(ad.base, arrays);
    for (auto &d : ad.dims) {
        uint64_t a = d.first, b = d.second;
        r *= (a > b ? a - b : b - a) + 1;
    }
    return r;
}

} // namespace

// Sequential walk of a decompressed 5.4 field-type block: field descriptors,
// array/enum/struct type definitions and all member entries.  The block is
// rejected unless the 0x80 end marker lands at the exact end of the buffer.
bool parse_field_type_block(const std::vector<uint8_t> &fx, FieldTypeTable &out) {
    try {
        Cursor c(fx);
        auto &fm = out.fields;
        auto &arrays = out.arrays;
        auto &type_sizes = out.type_sizes;
        auto &structs = out.structs;
        while (c.p < fx.size()) {
            uint8_t t = c.u8();
            if (t == 0x80) {
                return c.p == fx.size();
            }
            if (t == 0x15) {
                c.u8(); // per-record flag
                uint8_t mask = c.u8();
                uint32_t fid = (mask & 0x40) ? c.u32() : c.u16();
                auto rd_count = [&](uint8_t bits) -> uint64_t {
                    uint8_t m = mask & bits;
                    if (m == 0)
                        return c.u8();
                    if (m == 0x10 || m == 4)
                        return c.u16();
                    if (m == 0x20 || m == 8)
                        return c.u32();
                    throw Error("bad MDF field count width");
                };
                uint64_t nv = rd_count(0x30), ns = rd_count(0x0c);
                if (nv > 100000 || ns > 100000)
                    return false;
                FieldDescriptor d;
                if (!(mask & 2)) {
                    d.name = c.str();
                    d.has_name = true;
                }
                for (uint64_t i = 0; i < ns; ++i)
                    d.children.push_back(c.str());
                d.members.resize((size_t)nv);
                uint8_t g = 0;
                for (uint64_t i = 0; i < nv; ++i) {
                    if ((i & 3) == 0)
                        g = c.u8();
                    unsigned w;
                    if ((i & 3) == 0) {
                        uint8_t m = g & 0xc0;
                        w = m == 0 ? 1 : m == 0x40 ? 2 : m == 0x80 ? 4 : 0;
                    } else if ((i & 3) == 1) {
                        uint8_t m = g & 0x30;
                        w = m == 0 ? 1 : m == 0x10 ? 2 : m == 0x20 ? 4 : 0;
                    } else if ((i & 3) == 2) {
                        uint8_t m = g & 0x0c;
                        w = m == 0 ? 1 : m == 4 ? 2 : m == 8 ? 4 : 0;
                    } else {
                        uint8_t m = g & 3;
                        w = m == 0 ? 1 : m == 1 ? 2 : m == 2 ? 4 : 0;
                    }
                    if (!w)
                        return false;
                    uint32_t val = w == 1 ? c.u8() : w == 2 ? c.u16() : c.u32();
                    uint8_t a = c.u8(), b = c.u8();
                    d.members[(size_t)i].value = val;
                    d.members[(size_t)i].dir = a;
                    d.members[(size_t)i].tag = b;
                }
                for (uint64_t i = 0; i < nv; ++i)
                    d.members[(size_t)i].name = c.str();
                fm[fid] = std::move(d);
                continue;
            }
            if (t == 0x0b || t == 0x0f || t == 0x10 || t == 0x16) {
                uint8_t st = c.u8();
                uint32_t fid = (st & 0x40) ? c.u32() : c.u16();
                uint8_t bt = st & 0x30;
                uint32_t base = bt == 0x10 ? c.u16() : bt == 0x20 ? c.u32() : c.u8();
                uint8_t cm = st & 0x0c;
                uint64_t n = cm == 4 ? c.u16() : cm == 8 ? c.u32() : c.u8();
                if (n > 100000)
                    return false;
                std::vector<std::pair<uint32_t, uint32_t>> dims;
                dims.reserve((size_t)n);
                uint8_t prev = 0;
                auto rdw = [&](unsigned w) -> uint32_t {
                    return w == 0 ? 0 : w == 1 ? c.u8() : w == 2 ? c.u16() : c.u32();
                };
                for (uint64_t i = 0; i < n; ++i) {
                    if ((i & 1) == 0)
                        prev = c.u8();
                    uint8_t a = prev;
                    unsigned w1, w2;
                    if ((i & 1) == 0) {
                        uint8_t m1 = a & 0xc0, m2 = a & 0x30;
                        w1 = m1 == 0 ? 0 : m1 == 0x40 ? 1 : m1 == 0x80 ? 2 : 4;
                        w2 = m2 == 0 ? 0 : m2 == 0x10 ? 1 : m2 == 0x20 ? 2 : 4;
                    } else {
                        uint8_t m1 = a & 0x0c, m2 = a & 3;
                        w1 = m1 == 0 ? 0 : m1 == 4 ? 1 : m1 == 8 ? 2 : 4;
                        w2 = m2 == 0 ? 0 : m2 == 1 ? 1 : m2 == 2 ? 2 : 4;
                    }
                    uint32_t v1 = rdw(w1), v2 = rdw(w2);
                    dims.emplace_back(v1, v2);
                }
                ArrayType ad;
                ad.kind = t;
                ad.base = base;
                ad.dims = std::move(dims);
                arrays[fid] = std::move(ad);
                continue;
            }
            if (t == 0x02) {
                uint8_t st = c.u8();
                uint32_t fid = (st & 0x40) ? c.u32() : c.u16();
                uint8_t bt = st & 0x30;
                uint32_t base = bt == 0x10 ? c.u16() : bt == 0x20 ? c.u32() : c.u8();
                uint64_t n = (st & 8) ? c.u16() : c.u8();
                if (n > 100000)
                    return false;
                std::vector<std::pair<uint32_t, uint32_t>> dims;
                dims.reserve((size_t)n);
                uint8_t prev = 0;
                auto rdw = [&](unsigned w) -> uint32_t {
                    return w == 0 ? 0 : w == 1 ? c.u8() : w == 2 ? c.u16() : c.u32();
                };
                for (uint64_t i = 0; i < n; ++i) {
                    if ((i & 1) == 0)
                        prev = c.u8();
                    uint8_t a = prev;
                    unsigned w1, w2;
                    if ((i & 1) == 0) {
                        uint8_t m1 = a & 0xc0, m2 = a & 0x30;
                        w1 = m1 == 0 ? 0 : m1 == 0x40 ? 1 : m1 == 0x80 ? 2 : 4;
                        w2 = m2 == 0 ? 0 : m2 == 0x10 ? 1 : m2 == 0x20 ? 2 : 4;
                    } else {
                        uint8_t m1 = a & 0x0c, m2 = a & 3;
                        w1 = m1 == 0 ? 0 : m1 == 4 ? 1 : m1 == 8 ? 2 : 4;
                        w2 = m2 == 0 ? 0 : m2 == 1 ? 1 : m2 == 2 ? 2 : 4;
                    }
                    uint32_t v1 = rdw(w1), v2 = rdw(w2);
                    dims.emplace_back(v1, v2);
                }
                ArrayType ad;
                ad.kind = t;
                ad.base = base;
                ad.dims = std::move(dims);
                arrays[fid] = std::move(ad);
                continue;
            }
            if (t == 0x0c || t == 0x11 || t == 0x12 || t == 0x17 || t == 0x19) {
                uint8_t st = c.u8();
                uint32_t sfid = (st & 0x40) ? c.u32() : c.u16();
                uint64_t mc = (st & 0x30) == 0x10   ? c.u16()
                              : (st & 0x30) == 0x20 ? c.u32()
                                                    : c.u8();
                (void)((st & 3) == 1 ? c.u16() : (st & 3) == 2 ? c.u32() : c.u8());
                if (mc > 100000)
                    return false;
                uint8_t gmask = 0;
                std::vector<uint32_t> stypes;
                stypes.reserve((size_t)mc);
                for (uint64_t i = 0; i < mc; ++i) {
                    if ((i & 7) == 0)
                        gmask = c.u8();
                    if (gmask & (1u << (i & 7)))
                        stypes.push_back(c.u32());
                    else
                        stypes.push_back(c.u8());
                }
                std::vector<std::string> snames;
                snames.reserve((size_t)mc);
                for (uint64_t i = 0; i < mc; ++i)
                    snames.push_back(c.str());
                StructType sd;
                sd.types = std::move(stypes);
                sd.names = std::move(snames);
                structs[sfid] = std::move(sd);
                continue;
            }
            if (t == 0x01) {
                uint8_t st = c.u8();
                uint32_t fid = (st & 0x40) ? c.u32() : c.u16();
                uint8_t bt = st & 0x30;
                uint32_t base = bt == 0x10 ? c.u16() : bt == 0x20 ? c.u32() : c.u8();
                uint8_t cm = st & 0x0c;
                uint64_t n = cm == 4 ? c.u16() : cm == 8 ? c.u32() : c.u8();
                if (n > 100000)
                    return false;
                if (st & 2)
                    c.str();
                for (uint64_t i = 0; i < n; ++i)
                    c.str();
                uint64_t es = element_size_impl(base, arrays);
                type_sizes[fid] = es;
                if (n && es > (uint64_t)fx.size() / n)
                    return false;
                c.skip((size_t)(n * es));
                continue;
            }
            if (t == 0x0e) {
                // FieldTypeBlk_ReadVector: packed vector type (Ghidra log).
                uint8_t st = c.u8();
                uint32_t fid = (st & 0x40) ? c.u32() : c.u16();
                uint8_t bt = st & 0x30;
                uint32_t base = bt == 0x10 ? c.u16() : bt == 0x20 ? c.u32() : c.u8();
                auto rdw = [&](uint8_t bits) -> uint32_t {
                    uint8_t m = st & bits;
                    if (m == 0)
                        return c.u8();
                    if (m == 4 || m == 1)
                        return c.u16();
                    if (m == 8 || m == 2)
                        return c.u32();
                    throw Error("bad vector dimension width");
                };
                uint32_t d0 = rdw(0x0c);
                uint32_t d1 = rdw(0x03);
                ArrayType ad;
                ad.kind = t;
                ad.base = base;
                ad.dims.emplace_back(d0, d1);
                arrays[fid] = std::move(ad);
                continue;
            }
            if (t == 0x00) {
                uint8_t st = c.u8();
                (void)((st & 0x40) ? c.u32() : c.u16());
                uint8_t bt = st & 0x30;
                (void)(bt == 0x10 ? c.u16() : bt == 0x20 ? c.u32() : c.u8());
                c.str();
                continue;
            }
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

uint64_t FieldTypeTable::element_size(uint32_t type) const {
    return element_size_impl(type, arrays);
}

uint64_t FieldTypeTable::flatten_count(uint32_t type) const {
    if (type < 0x4f)
        return 1;
    auto it = arrays.find(type);
    if (it == arrays.end()) {
        auto sit = structs.find(type);
        if (sit != structs.end()) {
            uint64_t sum = 0;
            for (uint32_t member_type : sit->second.types)
                sum += flatten_count(member_type);
            return sum;
        }
        return 1;
    }
    const ArrayType &ad = it->second;
    if (ad.kind == 0x0e)
        return 1; // packed vector: one flattened variable slot
    size_t dimensions = ad.dims.size();
    // 5.6 WRL arrays use a zero-width last dimension that is not a real
    // flattened variable slot.  Keep this historical correction explicit.
    if (ad.kind == 0x0f && ad.base < 0x4f && (ad.base <= 5 || ad.base == 0x3c) && dimensions > 0)
        --dimensions;
    uint64_t result = ad.base >= 0x4f ? flatten_count(ad.base) : 1;
    for (size_t i = 0; i < dimensions; ++i) {
        uint64_t a = ad.dims[i].first;
        uint64_t b = ad.dims[i].second;
        result *= (a > b ? a - b : b - a) + 1;
    }
    return result;
}

} // namespace openfsdb::detail
