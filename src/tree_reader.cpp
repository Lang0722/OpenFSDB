#include "tree_reader.hpp"

#include "codec.hpp"

namespace openfsdb::detail {
namespace {

void peek_prev_link(Cursor &c) {
    uint8_t b = c.u8();
    if (b & 0x80)
        return;
    if (b & 0x40)
        return;
    unsigned width = b & 3;
    c.skip(width == 0 ? 1 : width == 1 ? 2 : width == 2 ? 4 : 8);
}

void skip_upscope_prev_link(Cursor &c) {
    uint8_t b = c.u8();
    if (b == 0xff)
        return;
    if (!(b & 0x80)) {
        unsigned width = b & 3;
        c.skip(width == 0 ? 1 : width == 1 ? 2 : width == 2 ? 4 : 8);
    }
    if (b & 0x40)
        return;
    unsigned width = b & 0x0c;
    if (width == 0)
        c.skip(1);
    else if (width == 4)
        c.skip(2);
    else if (width == 8)
        c.skip(4);
    else if (width == 0x0c)
        c.skip(8);
}

} // namespace

TreeBlock parse_tree_block(const std::vector<uint8_t> &bytes, const FieldTypeTable *field_types,
                           const std::string &path_separator, bool fsdb58_dialect,
                           bool big_endian) {
    Cursor c(bytes, 0, big_endian);
    std::vector<Scope> out;
    uint64_t begin_var_start = 0;
    std::vector<std::string> stack;
    std::vector<uint32_t> fidstack;
    bool ended = false;
    while (c.p < bytes.size()) {
        size_t p0 = c.p;
        uint8_t t = c.u8();
        if (t == 0xff || (fsdb58_dialect && t == 0x40)) {
            ended = true;
            break;
        }
        if (t == 0xfc || t == 0xfd) {
            uint8_t A = c.u8();
            if ((A & 3) == 3)
                throw Error("upscope extra-info stream not supported");
            if ((A & 3) == 1)
                c.u32();
            else if ((A & 3) == 2)
                c.u64();
            if (A & 4)
                skip_upscope_prev_link(c);
            if (stack.empty())
                throw Error("upscope with empty stack");
            stack.pop_back();
            fidstack.pop_back();
            continue;
        }
        if (t == 0xfe) {
            uint8_t A = c.u8();
            if ((A & 3) == 3)
                throw Error("begin-tree extra-info stream not supported");
            if ((A & 3) == 1) {
                uint32_t vs = c.u32();
                begin_var_start = vs;
            } else if ((A & 3) == 2) {
                uint64_t vs = c.u64();
                begin_var_start = vs;
            }
            if ((A & 4) && !(A & 8))
                peek_prev_link(c);
            continue;
        }
        if (t == 0xfa) {
            // ScopeBlk_ReadMDFScope: name comes from the stream.
            Scope s;
            s.token = t;
            s.name = c.str();
            uint8_t A = c.u8();
            uint32_t fid = (A & 0x40) ? c.u32() : c.u16();
            s.field_id = fid;
            uint8_t B = c.u8();
            if ((B & 3) == 3)
                throw Error("MDF scope extra info not supported");
            if ((B & 3) == 1)
                s.var_start = c.u32();
            else if ((B & 3) == 2)
                s.var_start = c.u64();
            if ((B & 4) && !(B & 8))
                peek_prev_link(c);
            stack.push_back(s.name);
            fidstack.push_back(fid);
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i)
                    s.path += path_separator;
                s.path += stack[i];
            }
            out.push_back(std::move(s));
            continue;
        }
        if (t == 0xfb) {
            // ScopeBlk_ReadMDFScope2: no name in the stream; it is the child
            // name from the parent field descriptor at child_index.
            Scope s;
            s.token = t;
            uint8_t A = c.u8();
            uint32_t fid = (A & 0x40) ? c.u32() : c.u16();
            s.field_id = fid;
            uint32_t ci = 0;
            if ((A & 0x30) == 0)
                ci = c.u8();
            else if ((A & 0x30) == 0x10)
                ci = c.u16();
            else if ((A & 0x30) == 0x20)
                ci = c.u32();
            else
                throw Error("bad MDF child index width");
            uint8_t B = c.u8();
            if ((B & 3) == 3)
                throw Error("MDF scope extra info not supported");
            if ((B & 3) == 1)
                s.var_start = c.u32();
            else if ((B & 3) == 2)
                s.var_start = c.u64();
            if ((B & 4) && !(B & 8))
                peek_prev_link(c);
            if (!field_types || fidstack.empty())
                throw Error("MDF child without field map");
            auto it = field_types->fields.find(fidstack.back());
            if (it == field_types->fields.end() || ci >= it->second.children.size())
                throw Error("MDF child name not in field descriptor");
            s.name = it->second.children[ci];
            stack.push_back(s.name);
            fidstack.push_back(fid);
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i)
                    s.path += path_separator;
                s.path += stack[i];
            }
            out.push_back(std::move(s));
            continue;
        }
        if (t >= 0x3f && t <= 0x45) {
            // ScopeBlk_ReadSVScope.  Token 0x44 ('D') has an extra string.
            Scope s;
            s.token = t;
            s.name = c.str();
            if (t == 0x44)
                c.str();
            uint8_t A = c.u8();
            if ((A & 3) == 3)
                throw Error("SV scope extra info not supported");
            if ((A & 3) == 1)
                s.var_start = c.u32();
            else if ((A & 3) == 2)
                s.var_start = c.u64();
            if ((A & 4) && !(A & 8))
                peek_prev_link(c);
            stack.push_back(s.name);
            fidstack.push_back(0);
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i)
                    s.path += path_separator;
                s.path += stack[i];
            }
            out.push_back(std::move(s));
            continue;
        }
        if (t <= 0x3e || (t >= 0x51 && t <= 0x63)) {
            // FSDB 5.8's event-tree scope reader uses a different grammar for
            // the classic token range: ordinary scopes carry only a name,
            // token 0x5a adds a type byte first and one extra width-coded
            // integer after the name (see ScopeBlk_ReadEventScope).
            bool event_scope = fsdb58_dialect && t == 0x5a;
            Scope s;
            s.token = t;
            if (fsdb58_dialect) {
                if (event_scope) {
                    (void)c.u8(); // event-tree type byte after 'Z'
                    s.name = c.str();
                    uint8_t width_code = c.u8() & 0xc0;
                    if (width_code == 0)
                        (void)c.u8();
                    else if (width_code == 0x40)
                        (void)c.u16();
                    else if (width_code == 0x80)
                        (void)c.u32();
                    else
                        (void)c.u64();
                } else {
                    s.name = c.str();
                }
            } else {
                s.name = c.str();
                s.module = c.str();
                (void)c.str(); // third legacy string, not exposed by the public API
            }
            uint8_t A = c.u8();
            if ((A & 3) == 3)
                throw Error("scope-extra attribute stream not supported");
            if ((A & 3) == 1)
                s.var_start = c.u32();
            else if ((A & 3) == 2)
                s.var_start = c.u64();
            if (!fsdb58_dialect && (A & 4) && !(A & 8))
                peek_prev_link(c);
            stack.push_back(s.name);
            fidstack.push_back(0);
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i)
                    s.path += path_separator;
                s.path += stack[i];
            }
            out.push_back(std::move(s));
            continue;
        }
        throw Error("unsupported tree token at offset " + std::to_string(p0) + " (0x" +
                    std::to_string((unsigned)t) + ")");
    }
    if (!ended)
        throw Error("tree stream lacks 0xff terminator");
    return TreeBlock{std::move(out), begin_var_start};
}

} // namespace openfsdb::detail
