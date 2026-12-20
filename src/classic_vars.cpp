#include "classic_vars.hpp"

#include "codec.hpp"

namespace openfsdb::detail {

ClassicSection parse_classic_section(const std::vector<uint8_t> &bytes, size_t start) {
    Cursor c(bytes, start);
    std::vector<Variable> out;
    for (;;) {
        require(c.p < bytes.size(), "var section has no 0xff terminator");
        uint8_t t = c.u8();
        if (t == 0xff)
            return ClassicSection{std::move(out), c.p};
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
        }                             // bus / bus element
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
        Variable v;
        v.type = t;
        v.name = c.str();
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
        out.push_back(std::move(v));
    }
    return ClassicSection{std::move(out), c.p};
}

} // namespace openfsdb::detail
