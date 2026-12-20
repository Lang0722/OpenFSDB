#include "classic_vars.hpp"

#include "codec.hpp"

namespace openfsdb::detail {

Variable read_variable_header(Cursor &c, unsigned char type, uint8_t *extended_flags,
                              bool *has_extended_flags) {
    Variable v;
    v.type = type;
    v.name = c.str();
    uint8_t extended = 0;
    bool has_extended = false;
    uint8_t B = c.u8();
    v.flags = B;
    if ((B & 3) == 1)
        v.lbit = c.u8();
    else if ((B & 3) == 2)
        v.lbit = c.u16();
    else if ((B & 3) == 3)
        v.lbit = c.u32();
    if (((B >> 2) & 3) == 1)
        v.rbit = c.u8();
    else if (((B >> 2) & 3) == 2)
        v.rbit = c.u16();
    else if (((B >> 2) & 3) == 3)
        v.rbit = c.u32();

    uint8_t idmask = B & 0x30;
    if (idmask == 0x30) {
        uint8_t D = c.u8();
        extended = D;
        has_extended = true;
        if (D & 2) {
            uint16_t dim = c.u16();
            c.skip(dim);
        }
        if ((D & 0x30) == 0x30) {
            c.u8(); // E; deeper flags are not needed for metadata
        }
        idmask = D & 0x30;
    }
    if (idmask == 0)
        v.idcode = c.u8();
    else if (idmask == 0x10)
        v.idcode = c.u16();
    else if (idmask == 0x20)
        v.idcode = c.u32();
    else
        throw Error("var idcode mask 0x30/0x30 not implemented");
    if (B & 0x40)
        v.extra = c.u8();
    if (B & 0x80)
        v.dtid = c.u16();
    if (extended_flags)
        *extended_flags = extended;
    if (has_extended_flags)
        *has_extended_flags = has_extended;
    return v;
}

VariableSection parse_classic_section(const std::vector<uint8_t> &bytes, size_t start,
                                      bool big_endian) {
    Cursor c(bytes, start, big_endian);
    std::vector<Variable> out;
    for (;;) {
        require(c.p < bytes.size(), "var section has no 0xff terminator");
        uint8_t t = c.u8();
        if (t == 0xff)
            return VariableSection{std::move(out), c.p};
        if (t == 0xfe)
            throw Error("var property token 0xfe not implemented");
        if (t == 0xc0 || t == 0xc9 || t == 0xd6 || t == 0xc2 || t == 0xca) {
            // array/record begin: u32 payload tag + description string
            c.u32();
            c.str();
            continue;
        }
        if (t == 0xc4 || t == 0xc5) {
            c.str();
            continue;
        } // bus / bus element
        if (t == 0xc7 || t == 0xcb) { // struct begin (with flavour byte)
            c.u8();
            c.u32();
            c.str();
            continue;
        }
        if (t == 0xc1 || t == 0xc3 || t == 0xc6 || t == 0xc8 || t == 0xd7)
            continue;
        if (t >= 0xbf)
            throw Error("unsupported var container token " + std::to_string((unsigned)t));
        Variable v = read_variable_header(c, t);
        if (t == 0x31) {
            // Legacy 2.3 type-49 bus/transaction variable: after the common
            // header comes a byte, a u16 child-path count, then that many
            // C strings.  Verified on ahb32.bus.fsdb (22/1/0 paths).
            (void)c.u8();
            uint16_t npaths = c.u16();
            for (uint16_t i = 0; i < npaths; ++i)
                (void)c.str();
        }
        out.push_back(std::move(v));
    }
    return VariableSection{std::move(out), c.p};
}

} // namespace openfsdb::detail
