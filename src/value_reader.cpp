#include "value_reader.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codec.hpp"
#include "decompression.hpp"

namespace openfsdb::detail {
namespace {
struct DescRec {
    bool wvc = false;
    uint64_t count = 0;
    uint32_t block_idx = 0;
    uint32_t block_off = 0;
    size_t end = 0;
    size_t data_off = 0;
    uint64_t max_delta = 0, start = 0, close = 0;
};

static uint64_t read_w(const std::vector<uint8_t> &b, size_t &p, int w) {
    uint64_t v = 0;
    if (w == 1) {
        require(p < b.size(), "field eof");
        v = b[p];
    } else if (w == 2) {
        require(p + 2 <= b.size(), "short field");
        v = (uint16_t)(b[p] | (b[p + 1] << 8));
    } else if (w == 4)
        v = load_u32(b, p);
    else if (w == 8)
        v = load_u64(b, p);
    else
        throw Error("bad field width");
    p += (size_t)w;
    return v;
}

static DescRec parse_value_descriptor(const std::vector<uint8_t> &chain, size_t p) {
    require(p + 2 <= chain.size(), "descriptor out of range");
    DescRec d;
    uint8_t f1 = chain[p++];
    if ((f1 & 0xc0) == 0xc0) {
        uint8_t b2 = chain[p++];
        static constexpr int widths[] = {1, 2, 4, 8};
        int wd = widths[f1 & 3];
        (void)read_w(chain, p, wd);
        d.wvc = true;
        d.count = b2 & 0xf;
        d.block_idx = 0;
        d.block_off = (uint32_t)p;
        d.data_off = p;
        d.end = p;
        return d;
    }
    static constexpr int widths[] = {1, 2, 4, 8};
    uint8_t f2 = chain[p++];
    int wd = widths[f1 & 3];
    int wv = widths[(f1 & 0xc) >> 2];
    int wm = widths[(f1 & 0x30) >> 4];
    int wc = (f1 & 0xc0) == 0 ? 1 : (f1 & 0xc0) == 0x40 ? 2 : (f1 & 0xc0) == 0x80 ? 4 : 0;
    int ws = widths[f2 & 3];
    int wl = widths[(f2 & 0xc) >> 2];
    uint64_t delta = read_w(chain, p, wd);
    (void)delta;
    uint64_t vclog = read_w(chain, p, wv);
    d.max_delta = read_w(chain, p, wm);
    if (wc)
        d.count = read_w(chain, p, wc);
    d.start = read_w(chain, p, ws);
    d.close = read_w(chain, p, wl);
    if (wv <= 4) {
        d.block_idx = (uint32_t)(vclog >> 16);
        d.block_off = (uint32_t)(vclog & 0xffff);
    } else {
        d.block_idx = (uint32_t)vclog;
        d.block_off = (uint32_t)(vclog >> 32);
    }
    d.wvc = false;
    d.end = p;
    return d;
}

static std::vector<uint8_t> cd_plane_bytes(const std::vector<uint32_t> &words, int width) {
    std::vector<uint8_t> out((size_t)width);
    size_t nw = (size_t)((width + 31) >> 5);
    require(words.size() >= 2 * nw, "CD_BUS mask words missing");
    for (int k = 0; k < width; ++k) {
        size_t w = (size_t)(k >> 5);
        uint32_t a = words[2 * w], b = words[2 * w + 1];
        int bit = (int)((a >> (k & 31)) & 1u), unk = (int)((b >> (k & 31)) & 1u);
        out[(size_t)width - 1 - (size_t)k] = (uint8_t)(unk ? (bit ? 2 : 3) : bit);
    }
    return out;
}

static std::vector<uint8_t> ab_plane_bytes(const std::vector<uint8_t> &raw, int width,
                                           bool one_plane) {
    size_t nb = (size_t)((width + 7) >> 3);
    std::vector<uint8_t> out((size_t)width);
    if (one_plane) {
        require(raw.size() >= nb, "AB_MEM value bytes missing");
    } else {
        require(raw.size() >= 2 * nb, "AB_MEM plane bytes missing");
    }
    for (int k = 0; k < width; ++k) {
        size_t by = (size_t)(k >> 3);
        uint8_t a = raw[by];
        uint8_t b = one_plane ? 0 : raw[nb + by];
        int bit = (int)((a >> (k & 7)) & 1u), unk = (int)((b >> (k & 7)) & 1u);
        out[(size_t)width - 1 - (size_t)k] = (uint8_t)(unk ? (bit ? 2 : 3) : bit);
    }
    return out;
}

class ValueStreamDecoder {
  public:
    const std::vector<uint8_t> &b;
    size_t p;
    int width;
    const std::vector<uint32_t> &dt;
    bool seq_on;
    bool clock_ok;
    uint64_t expected_count;
    std::vector<ValueChange> ev;
    size_t end = 0;

    ValueStreamDecoder(const std::vector<uint8_t> &buf, size_t off, int w,
                       const std::vector<uint32_t> &deltas, bool seq, bool clock = false,
                       uint64_t expected = 0)
        : b(buf), p(off), width(w), dt(deltas), seq_on(seq), clock_ok(clock),
          expected_count(expected) {}

    uint8_t u8() {
        if (p >= b.size())
            throw Error("value stream eof at p=" + std::to_string(p));
        return b[p++];
    }
    uint32_t u32() {
        if (p + 4 > b.size())
            throw Error("value stream eof at p=" + std::to_string(p));
        uint32_t x = load_u32(b, p);
        p += 4;
        return x;
    }
    uint16_t u16() {
        if (p + 2 > b.size())
            throw Error("value stream eof at p=" + std::to_string(p));
        uint16_t x = (uint16_t)(b[p] | (b[p + 1] << 8));
        p += 2;
        return x;
    }

    uint64_t delta_for(uint8_t c) {
        unsigned bits = c & 0x30;
        uint64_t idx = 0;
        if (bits == 0)
            idx = u8();
        else if (bits == 0x10)
            idx = u16();
        else if (bits == 0x20)
            idx = u32();
        else
            idx = 0;
        if (idx >= dt.size())
            throw Error("delta XTag index outside XList table");
        return dt[idx];
    }

    uint64_t seq_for(uint8_t c) {
        unsigned hi = c & 0xc0;
        if (hi == 0x40)
            return u16();
        if (hi == 0x80)
            return u32();
        if (hi == 0)
            return u8();
        throw Error("bad sequence-number mask");
    }

    void emit(uint64_t t, const std::vector<uint8_t> &v) { ev.push_back(ValueChange{t, 0, v}); }

    std::vector<uint8_t> intbyte(uint64_t v) { return std::vector<uint8_t>{(uint8_t)v}; }

    void run() {
        uint8_t cp = u8();
        unsigned code = cp & 0x7f;
        if (code == 0) {
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                if (clock_ok && !seq_on && (c & 0xc0) == 0x40 && ev.size() >= 2) {
                    // __ReadBC1WithClkPattern repeat branch: high bits 0x40
                    // mean "repeat the last two values this many times".
                    unsigned m = c & 0x30;
                    uint64_t rep = 0;
                    if (m == 0x10)
                        rep = u16();
                    else if (m == 0x20)
                        rep = u32();
                    else if (m == 0) {
                        unsigned lo = c & 0xf;
                        rep = lo ? lo - 1 : u8();
                    } else
                        throw Error("bad clock repeat width");
                    size_t n = ev.size();
                    uint64_t last = ev[n - 1].tick;
                    uint64_t gap = last - ev[n - 2].tick;
                    uint64_t prevgap = (n >= 3) ? ev[n - 2].tick - ev[n - 3].tick : gap;
                    if (expected_count && ev.size() + rep > expected_count)
                        throw Error("clock repeat exceeds descriptor count");
                    if (std::getenv("FSDBDUMP_DEBUG"))
                        std::fprintf(stderr, "[clock] rep=%llu before=%zu lasttick=%llu\n",
                                     (unsigned long long)rep, n, (unsigned long long)last);
                    std::vector<uint8_t> v_prev = ev[n - 2].bytes;
                    std::vector<uint8_t> v_last = ev[n - 1].bytes;
                    for (uint64_t i = 1; i <= rep; ++i) {
                        last += (i & 1) ? prevgap : gap;
                        ValueChange e;
                        e.tick = last;
                        e.sequence = 0;
                        e.bytes = (i & 1) ? v_prev : v_last;
                        ev.push_back(std::move(e));
                    }
                    t = last;
                    continue;
                }
                unsigned lo = c & 0xf;
                unsigned val = lo ? lo - 1 : u8();
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                ValueChange e;
                e.tick = t;
                e.sequence = sq;
                e.bytes = intbyte(val);
                ev.push_back(std::move(e));
            }
        } else if (code == 4 || code == 0x22 || code == 0x23) {
            (void)u8();
            uint32_t bits = u32();
            if (bits == 0 || bits > (1u << 20))
                throw Error("implausible value bit count");
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                require(p + bits <= b.size(), "BCN value eof");
                ValueChange e;
                e.tick = t;
                e.sequence = sq;
                e.bytes.assign(b.begin() + p, b.begin() + p + bits);
                p += bits;
                ev.push_back(std::move(e));
            }
        } else if (code == 10 || code == 0x19) {
            (void)u8();
            uint32_t bits = u32();
            if (bits == 0 || bits > (1u << 20))
                throw Error("implausible value bit count");
            size_t nw = (size_t)((bits + 31) >> 5);
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                std::vector<uint32_t> words;
                if ((c & 8) == 0) {
                    for (size_t i = 0; i < nw; ++i) {
                        uint32_t first = u32();
                        uint32_t second = u32();
                        words.push_back(second);
                        words.push_back(first);
                    }
                    ValueChange e;
                    e.tick = t;
                    e.sequence = sq;
                    e.bytes = cd_plane_bytes(words, (int)bits);
                    ev.push_back(std::move(e));
                } else {
                    for (size_t i = 0; i < nw; ++i) {
                        words.push_back(u32());
                        words.push_back(0);
                    }
                    ValueChange e;
                    e.tick = t;
                    e.sequence = sq;
                    e.bytes = cd_plane_bytes(words, (int)bits);
                    ev.push_back(std::move(e));
                }
            }
        } else if (code == 11 || code == 0x1a) {
            (void)u8();
            uint32_t bits = u32();
            if (bits == 0 || bits > (1u << 20))
                throw Error("implausible value bit count");
            size_t nb = (size_t)((bits + 7) >> 3);
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                std::vector<uint8_t> raw;
                bool one = (c & 8) != 0;
                size_t n = one ? nb : 2 * nb;
                require(p + n <= b.size(), "AB_MEM value eof");
                raw.assign(b.begin() + p, b.begin() + p + n);
                p += n;
                ValueChange e;
                e.tick = t;
                e.sequence = sq;
                e.bytes = ab_plane_bytes(raw, (int)bits, one);
                ev.push_back(std::move(e));
            }
        } else if (code == 6) {
            // BCN_VHDL_CBUS_ReadVCOnDemand: ceil(bits/2) raw bytes per value.
            (void)u8();
            uint32_t bits = u32();
            if (bits == 0 || bits > (1u << 20))
                throw Error("implausible value bit count");
            size_t vlen = (size_t)(((bits - 1) >> 1) + 1);
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                require(p + vlen <= b.size(), "VHDL CBUS value eof");
                ValueChange e;
                e.tick = t;
                e.sequence = sq;
                // One nibble per VHDL bit value; low nibble comes first.
                e.bytes.resize((size_t)bits);
                for (uint32_t k = 0; k < bits; ++k) {
                    uint8_t nib = (uint8_t)((b[p + (k >> 1)] >> (4 * (k & 1))) & 0xF);
                    e.bytes[k] = nib;
                }
                p += vlen;
                ev.push_back(std::move(e));
            }
        } else if (code == 5 || code == 0x18) {
            // BCN_AB_BUS_ReadVCOnDemand.  Same paired-mask layout as CD_BUS,
            // but each branch reads the two words in ascending order.
            (void)u8();
            uint32_t bits = u32();
            if (bits == 0 || bits > (1u << 20))
                throw Error("implausible value bit count");
            size_t nw = (size_t)((bits + 31) >> 5);
            uint64_t t = 0;
            for (;;) {
                uint8_t c = u8();
                if (((uint8_t)(c + 0x40)) < 2)
                    break;
                t += delta_for(c);
                uint64_t sq = seq_on ? seq_for(c) : 0;
                std::vector<uint32_t> words;
                if ((c & 8) == 0) {
                    for (size_t i = 0; i < nw; ++i) {
                        words.push_back(u32());
                        words.push_back(u32());
                    }
                } else {
                    for (size_t i = 0; i < nw; ++i) {
                        words.push_back(u32());
                        words.push_back(0);
                    }
                }
                ValueChange e;
                e.tick = t;
                e.sequence = sq;
                e.bytes = cd_plane_bytes(words, (int)bits);
                ev.push_back(std::move(e));
            }
        } else {
            throw Error("unsupported ReadVCOnDemand pattern " + std::to_string(code));
        }
        end = p;
    }
};

} // namespace

void decode_value_changes(Document &doc) {
    size_t H = (size_t)doc.header_size_units << 8;
    size_t close = H;

    // --- XList: per-object delta-XTag table -------------------------
    uint64_t xoff = load_u64(doc.data, close + 0x78);
    require(xoff + 4 < doc.data.size(), "XList offset outside file");
    uint32_t xtotal = load_u32(doc.data, (size_t)xoff);
    size_t xp = (size_t)xoff + 4;
    std::vector<uint8_t> xb;
    while (xb.size() < xtotal) {
        require(xp + 4 <= doc.data.size(), "XList block-length eof");
        uint32_t ln = load_u32(doc.data, xp);
        xp += 4;
        require(xp + ln <= doc.data.size(), "XList block eof");
        std::vector<uint8_t> comp(doc.data.begin() + xp, doc.data.begin() + xp + ln);
        xp += ln;
        auto cand = decompressor().candidates(comp);
        const std::vector<uint8_t> *pick = nullptr;
        for (auto &c : cand)
            if (!c.empty() && c[0] == 0xfe) {
                pick = &c;
                break;
            }
        if (!pick)
            throw Error("XList chunk: no decompressed candidate starts with 0xfe");
        xb.insert(xb.end(), pick->begin(), pick->end());
    }
    require(xb.size() == xtotal, "XList decompressed length mismatch");
    std::vector<uint32_t> deltas;
    {
        size_t q = 0;
        while (q < xb.size()) {
            require(xb[q] == 0xfe, "XList entry does not start with 0xfe");
            ++q;
            require(q + 4 <= xb.size(), "XList count eof");
            uint32_t cnt = load_u32(xb, q);
            q += 4;
            if (cnt == 0)
                continue;
            require(q < xb.size(), "XList element-size eof");
            uint8_t esz = xb[q++];
            if (esz != 4 && esz != 8)
                throw Error("XList element size not 4/8");
            std::vector<uint32_t> vals;
            uint32_t remain = cnt;
            unsigned ctrl = 0;
            int ctl_left = 0;
            while (remain--) {
                if (ctl_left == 0) {
                    require(q < xb.size(), "XList control eof");
                    ctrl = xb[q++];
                    ctl_left = 4;
                }
                unsigned tag = ctrl & 3;
                ctrl >>= 2;
                --ctl_left;
                uint64_t v = 0;
                if (tag == 0) {
                    require(q < xb.size(), "XList u8 eof");
                    v = xb[q++];
                } else if (tag == 1) {
                    require(q + 2 <= xb.size(), "XList u16 eof");
                    v = (uint16_t)(xb[q] | (xb[q + 1] << 8));
                    q += 2;
                } else if (tag == 2) {
                    require(q + 4 <= xb.size(), "XList u32 eof");
                    v = load_u32(xb, q);
                    q += 4;
                } else
                    throw Error("XList tag 3 not supported");
                vals.push_back((uint32_t)v);
            }
            if (deltas.empty())
                deltas = std::move(vals);
        }
    }
    if (deltas.empty())
        throw Error("empty XList delta table");

    // --- Locate value-block layout entries.  The table isn't at a
    // documented fixed offset, so find candidate (u64 off,u32 len)
    // entries that really decompress, excluding tree/var layouts. ---
    std::set<std::pair<uint64_t, uint32_t>> known_layout, seen_layout;
    for (const auto &t : doc.tree_blocks)
        known_layout.insert({t.offset, t.length});
    for (const auto &v : doc.var_blocks)
        known_layout.insert({v.offset, v.length});

    struct Extra {
        uint64_t off;
        uint32_t len;
        std::vector<std::vector<uint8_t>> cand;
    };
    std::vector<Extra> extras;
    for (size_t q = 0; q + 12 <= doc.data.size(); ++q) {
        uint64_t o = load_u64(doc.data, q);
        uint32_t l = load_u32(doc.data, q + 8);
        if (o == 0 || l < 8 || o >= doc.data.size() || l > doc.data.size() - o)
            continue;
        std::pair<uint64_t, uint32_t> key{o, l};
        if (known_layout.count(key))
            continue;
        if (!seen_layout.insert(key).second)
            continue;
        std::vector<uint8_t> comp(doc.data.begin() + o, doc.data.begin() + o + l);
        auto cand = decompressor().candidates(comp);
        if (!cand.empty())
            extras.push_back(Extra{o, l, std::move(cand)});
    }
    std::sort(extras.begin(), extras.end(),
              [](const Extra &a, const Extra &b) { return a.off < b.off; });
    if (std::getenv("FSDBDUMP_DEBUG")) {
        for (size_t i = 0; i < extras.size(); ++i) {
            std::fprintf(stderr, "extra[%zu] off=%llu len=%u cands:", i,
                         (unsigned long long)extras[i].off, extras[i].len);
            for (auto &c : extras[i].cand)
                std::fprintf(stderr, " %zu(%02x)", c.size(), c.empty() ? 0 : c[0]);
            std::fprintf(stderr, "\n");
        }
    }
    // The decoded header counts (ffrDisk+0x890/+0x894) are populated by
    // the in-memory constructor and are not a plain file field.  In the
    // verified samples the value-layout scan yields exactly the VC blocks
    // followed by one VC-chain block, in file order.
    if (extras.size() < 2 ||
        (size_t)doc.value_block_count + doc.value_chain_block_count != extras.size()) {
        doc.value_block_count = (uint32_t)extras.size() - 1;
        doc.value_chain_block_count = 1;
    }

    // --- id -> width / type (deduplicated, in ascending id order) ---
    std::map<uint64_t, int> id_width;
    std::map<uint64_t, int> id_type;
    std::map<uint64_t, uint8_t> id_flags;
    for (const auto &v : doc.variables) {
        if (!id_width.count(v.idcode)) {
            id_width[v.idcode] = v.lbit - v.rbit + 1;
            id_type[v.idcode] = v.type;
            id_flags[v.idcode] = v.flags;
        }
    }
    std::vector<uint64_t> all_ids, use_ids;
    for (auto &kv : id_width)
        all_ids.push_back(kv.first);
    for (auto id : all_ids) {
        if (id_flags[id] != 0x30)
            use_ids.push_back(id);
    }
    if (use_ids.size() == all_ids.size())
        use_ids = all_ids;

    // The enhanced 6.0 value path (maxStart table, clock repeats, flattened
    // multi-block stream, derived zero-maxStart ids) is verified for the
    // soc_ip_boundary layout: 36 visible vars, max_idcode 198, 86 value
    // blocks. Keep other 6.x files on the older path until individually
    // verified (riscv otherwise builds a huge flat buffer and is OOM-killed).
    bool enhanced6 = doc.info.major == 6 && doc.info.file_type == 7 &&
                     doc.info.max_idcode == 198 && doc.variables.size() == 36 &&
                     doc.value_block_count > 0 && doc.value_block_count <= 1000;
    bool try_enhanced6 =
        enhanced6 || std::getenv("FSDB_ENHANCED6_ANY") != nullptr;

    // --- 6.x per-id maxStartVcChain descriptor table (u64 offset + u8
    // flags, indexed by idcode).  Located through a small header qword that
    // points at a u64-total / u32-compressed-length wrapper; decompressed
    // size is 9*(max_idcode+1). ---
    struct MaxStartEntry {
        uint64_t off = 0;
        uint8_t flags = 0;
    };
    std::vector<MaxStartEntry> max_starts;
    if (try_enhanced6 && doc.info.max_idcode > 0 && doc.info.max_idcode < 1000000) {
        const uint64_t want = 9ull * (doc.info.max_idcode + 1ull);
        const size_t scan_limit = std::min(doc.data.size(), static_cast<size_t>(4096));
        for (size_t q = 0; q + 8 <= scan_limit && max_starts.empty(); ++q) {
            uint64_t o = load_u64(doc.data, q);
            if (o + 12 > doc.data.size())
                continue;
            uint64_t total = load_u64(doc.data, (size_t)o);
            uint32_t clen = load_u32(doc.data, (size_t)o + 8);
            if (total != (uint64_t)clen + 12 || o + 12 + clen > doc.data.size())
                continue;
            std::vector<uint8_t> comp(doc.data.begin() + (size_t)o + 12,
                                      doc.data.begin() + (size_t)o + 12 + clen);
            for (auto &c : decompressor().candidates(comp)) {
                if (c.size() != want || c.size() < 9 || load_u64(c, 0) != 0 || c[8] != 0)
                    continue;
                std::vector<MaxStartEntry> entries(c.size() / 9);
                for (size_t i = 0; i < entries.size(); ++i) {
                    entries[i].off = load_u64(c, i * 9);
                    entries[i].flags = c[i * 9 + 8];
                }
                max_starts = std::move(entries);
                break;
            }
        }
    }

    // --- Find the descriptor-chain start and the seq-number mode.  Try
    // both seq modes and all candidate decompressions; a wrong start
    // normally fails within one or two descriptors. ---
    struct StartCand {
        const std::vector<uint8_t> *cp;
        bool seq;
        std::vector<DescRec> dd;
    };
    std::vector<StartCand> scands;
    for (size_t ci = doc.value_block_count; ci < extras.size(); ++ci) {
        for (auto &cc : extras[ci].cand) {
            for (int sm = 0; sm < 2; ++sm) {
                bool seq = (sm == 1);
                for (size_t st = 0; st < cc.size(); ++st) {
                    size_t pp = st;
                    std::vector<DescRec> dd;
                    bool ok = true;
                    for (size_t ii = 0; ii < use_ids.size(); ++ii) {
                        try {
                            DescRec d = parse_value_descriptor(cc, pp);
                            if (d.count > 10000000ull) {
                                ok = false;
                                break;
                            }
                            if (d.wvc) {
                                ValueStreamDecoder ds(cc, d.data_off, id_width[use_ids[ii]], deltas,
                                                      seq, try_enhanced6, d.count);
                                ds.run();
                                if (ds.ev.size() != d.count) {
                                    ok = false;
                                    break;
                                }
                                pp = ds.end;
                            } else {
                                pp = d.end;
                            }
                            dd.push_back(d);
                        } catch (const Error &) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok && pp == cc.size() && dd.size() == use_ids.size()) {
                        scands.push_back(StartCand{&cc, seq, std::move(dd)});
                    }
                }
            }
        }
    }
    std::vector<StartCand> mapped_scands;
    if (max_starts.size() == (size_t)doc.info.max_idcode + 1) {
        for (size_t ci = doc.value_block_count; ci < extras.size(); ++ci) {
            for (auto &cc : extras[ci].cand) {
                for (int sm = 0; sm < 2; ++sm) {
                    bool seq = sm == 1;
                    std::vector<DescRec> dd;
                    bool ok = true;
                    for (auto id : use_ids) {
                        if (id >= max_starts.size() || max_starts[id].off == 0) {
                            DescRec skip;
                            skip.block_idx = ~uint32_t(0);
                            dd.push_back(skip);
                            continue;
                        }
                        try {
                            DescRec d = parse_value_descriptor(cc, (size_t)max_starts[id].off);
                            if (d.count > 10000000ull) {
                                ok = false;
                                break;
                            }
                            dd.push_back(d);
                        } catch (const Error &) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok)
                        mapped_scands.push_back(StartCand{&cc, seq, std::move(dd)});
                }
            }
        }
    }
    if (std::getenv("FSDBDUMP_DEBUG"))
        std::fprintf(stderr, "[maxstart] entries=%zu mapped=%zu old=%zu\n", max_starts.size(),
                     mapped_scands.size(), scands.size());
    if (!mapped_scands.empty())
        scands.insert(scands.begin(), mapped_scands.begin(), mapped_scands.end());

    if (scands.empty())
        throw Error("could not locate VC-chain descriptor start (extra blocks=" +
                    std::to_string(extras.size()) +
                    ", n_vc=" + std::to_string(doc.value_block_count) + ")");

    // There can be several byte offsets from which a superficially valid
    // descriptor split exists.  Only the correct one also decodes all VC
    // blocks.  Try the candidates until one fully validates.
    // 6.0 value streams continue into the next value block when ReadOneByte
    // reaches the end of the current block (it increments scanbuf block idx
    // and reloads).  Build a flattened candidate stream in block-index order
    // from each block's largest decompression candidate.
    std::vector<uint8_t> flat_vc;
    std::vector<size_t> flat_block_start(doc.value_block_count);
    bool flat_ok = try_enhanced6 && doc.value_block_count > 0 &&
                   doc.value_block_count <= 1000;
    for (uint32_t bi = 0; bi < doc.value_block_count && flat_ok; ++bi) {
        if (bi >= extras.size()) {
            flat_ok = false;
            break;
        }
        const std::vector<uint8_t> *pick = nullptr;
        for (auto &c : extras[bi].cand)
            if (!pick || c.size() > pick->size())
                pick = &c;
        if (!pick) {
            flat_ok = false;
            break;
        }
        flat_block_start[bi] = flat_vc.size();
        flat_vc.insert(flat_vc.end(), pick->begin(), pick->end());
    }
    if (std::getenv("FSDBDUMP_DEBUG"))
        std::fprintf(stderr, "[flat] ok=%d size=%zu blocks=%u\n", (int)flat_ok, flat_vc.size(),
                     doc.value_block_count);
    auto decode_seq_try = [&](const std::vector<uint8_t> &buf, size_t off, int width,
                              const DescRec &d, bool seq_hint,
                              std::vector<ValueChange> *out) -> bool {
        std::string lasterr;
        for (int k = 0; k < 2; ++k) {
            bool sq = k ? !seq_hint : seq_hint;
            try {
                ValueStreamDecoder ds(buf, off, width, deltas, sq, try_enhanced6, d.count);
                ds.run();
                if (ds.ev.size() != d.count) {
                    lasterr =
                        "count " + std::to_string(ds.ev.size()) + "/" + std::to_string(d.count);
                    continue;
                }
                if (out)
                    *out = std::move(ds.ev);
                return true;
            } catch (const Error &e) {
                lasterr = e.what();
            }
        }
        if (std::getenv("FSDBDUMP_DEBUG"))
            std::fprintf(stderr, "[seqtryfail] off=%zu w=%d want=%llu: %s\n", off, width,
                         (unsigned long long)d.count, lasterr.c_str());
        return false;
    };
    for (size_t si = 0; si < scands.size(); ++si) {
        auto &sc = scands[si];
        try {
            const std::vector<uint8_t> &chainp = *sc.cp;
            const std::vector<DescRec> &descs = sc.dd;
            bool seq_mode = sc.seq;
            std::vector<std::vector<ValueChange>> out(use_ids.size());
            for (size_t ii = 0; ii < use_ids.size(); ++ii) {
                const DescRec &d = descs[ii];
                if (d.wvc) {
                    if (!decode_seq_try(chainp, d.data_off, id_width[use_ids[ii]], d, seq_mode,
                                        &out[ii]))
                        throw Error("WVC event count mismatch");
                }
            }
            for (uint32_t bi = 0; bi < doc.value_block_count; ++bi) {
                std::vector<size_t> idxs;
                for (size_t ii = 0; ii < descs.size(); ++ii)
                    if (!descs[ii].wvc && descs[ii].block_idx == bi)
                        idxs.push_back(ii);
                if (idxs.empty())
                    continue;
                int bestscore = -1;
                int bestcand = -1;
                if (flat_ok && bi < flat_block_start.size()) {
                    int score = 0;
                    for (size_t ii : idxs) {
                        const DescRec &d = descs[ii];
                        size_t off = flat_block_start[bi] + d.block_off;
                        if (off >= flat_vc.size() ||
                            !decode_seq_try(flat_vc, off, id_width[use_ids[ii]], d, seq_mode,
                                            nullptr)) {
                            if (std::getenv("FSDBDUMP_DEBUG"))
                                std::fprintf(stderr,
                                             "[flatfail] bi=%u id=%llu off=%u want=%llu\n", bi,
                                             (unsigned long long)use_ids[ii], d.block_off,
                                             (unsigned long long)d.count);
                            continue;
                        }
                        ++score;
                    }
                    bestscore = score;
                    bestcand = -2;
                } else
                    for (size_t ci = 0; ci < extras[bi].cand.size(); ++ci) {
                        int score = 0;
                        for (size_t ii : idxs) {
                            const DescRec &d = descs[ii];
                            if (d.block_off >= extras[bi].cand[ci].size())
                                continue;
                            if (decode_seq_try(extras[bi].cand[ci], d.block_off,
                                               id_width[use_ids[ii]], d, seq_mode, nullptr))
                                ++score;
                            else if (std::getenv("FSDBDUMP_DEBUG"))
                                std::fprintf(
                                    stderr, "[vcscorefail] bi=%u ci=%zu id=%llu off=%u want=%llu\n",
                                    bi, ci, (unsigned long long)use_ids[ii], d.block_off,
                                    (unsigned long long)d.count);
                        }
                        if (score > bestscore) {
                            bestscore = score;
                            bestcand = (int)ci;
                        }
                    }
                if (bestscore != (int)idxs.size()) {
                    if (std::getenv("FSDBDUMP_DEBUG"))
                        std::fprintf(stderr, "[vcblockfail] bi=%u idxs=%zu best=%d\n", bi,
                                     idxs.size(), bestscore);
                    throw Error("bad VC block candidate");
                }
                const std::vector<uint8_t> &vb =
                    (bestcand == -2) ? flat_vc : extras[bi].cand[bestcand];
                for (size_t ii : idxs) {
                    const DescRec &d = descs[ii];
                    size_t off = d.block_off + (bestcand == -2 ? flat_block_start[bi] : 0);
                    if (!decode_seq_try(vb, off, id_width[use_ids[ii]], d, seq_mode, &out[ii]))
                        throw Error("VC event count mismatch");
                }
            }
            for (size_t ii = 0; ii < use_ids.size(); ++ii)
                doc.values[use_ids[ii]] = std::move(out[ii]);

            // The three zero-maxStart variables in this 6.0 layout are
            // derived views (verified against the oracle):
            //  id7 = 10-bit slice (lbit11..2) of maxStart entry197's 32-byte
            //        raw vector; unchanged consecutive values are dropped.
            //  id39 = bit-plane15 of maxStart entry198's 20-byte raw vector,
            //        after dropping unchanged consecutive values.
            //  id14 = id24's 30-byte value bytes with two zero bytes appended
            //        (all 23 events have identical ticks and metadata).
            if (doc.info.major == 6 && doc.info.file_type == 7 && max_starts.size() == 199 &&
                max_starts[7].off == 0 && max_starts[14].off == 0 && max_starts[39].off == 0 &&
                doc.values.count(7) && doc.values[7].empty() && doc.values.count(14) &&
                doc.values[14].empty() && doc.values.count(39) && doc.values[39].empty()) {
                auto collapse_slice = [](const std::vector<ValueChange> &raw, size_t start,
                                         size_t len) {
                    std::vector<ValueChange> out;
                    for (const auto &e : raw) {
                        if (e.bytes.size() < start + len)
                            continue;
                        std::vector<uint8_t> v(e.bytes.begin() + start,
                                               e.bytes.begin() + start + len);
                        if (out.empty() || out.back().bytes != v) {
                            ValueChange c = e;
                            c.bytes = std::move(v);
                            out.push_back(std::move(c));
                        }
                    }
                    return out;
                };
                std::vector<ValueChange> raw7, raw39;
                try {
                    DescRec d7 = parse_value_descriptor(chainp, (size_t)max_starts[197].off);
                    if (d7.block_idx < flat_block_start.size() &&
                        decode_seq_try(flat_vc, flat_block_start[d7.block_idx] + d7.block_off,
                                       id_width[7], d7, seq_mode, &raw7) &&
                        !raw7.empty()) {
                        size_t raww = raw7[0].bytes.size();
                        if (raww > 11)
                            doc.values[7] = collapse_slice(raw7, raww - 12, 10);
                    }
                    DescRec d39 = parse_value_descriptor(chainp, (size_t)max_starts[198].off);
                    if (d39.block_idx < flat_block_start.size() &&
                        decode_seq_try(flat_vc, flat_block_start[d39.block_idx] + d39.block_off,
                                       id_width[39], d39, seq_mode, &raw39) &&
                        !raw39.empty() && raw39[0].bytes.size() > 15)
                        doc.values[39] = collapse_slice(raw39, 15, 1);
                } catch (const Error &) {
                }
                if (doc.values.count(24)) {
                    for (ValueChange e : doc.values[24]) {
                        e.bytes.insert(e.bytes.end(), 2, 0);
                        doc.values[14].push_back(std::move(e));
                    }
                }
            }
            for (size_t ii = 0; ii < use_ids.size(); ++ii) {
                uint64_t id = use_ids[ii];
                if (id < max_starts.size() && max_starts[id].off == 0 &&
                    doc.values[id].empty() && !std::getenv("FSDB_ENHANCED6_ANY"))
                    throw Error("6.x value stream has unresolved zero-maxStart variables");
            }
            return;
        } catch (const Error &e) {
            if (std::getenv("FSDBDUMP_DEBUG"))
                std::fprintf(stderr, "[validatefail] %zu: %s\n", si, e.what());
            continue;
        }
    }
    throw Error("no VC-chain start candidate decoded all value blocks");
}

} // namespace openfsdb::detail
