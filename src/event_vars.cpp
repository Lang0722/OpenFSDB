#include "event_vars.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "codec.hpp"
#include "decompression.hpp"

namespace openfsdb::detail {
namespace {} // namespace

VariableSection parse_event_variable_section(const std::vector<uint8_t> &bytes, size_t start) {
    Cursor c(bytes, start);
    std::vector<Variable> out;

    for (;;) {
        require(c.p < bytes.size(), "event variable section has no 0xff terminator");
        uint8_t t = c.u8();
        if (t == 0xff)
            return VariableSection{std::move(out), c.p};
        if (t == 0xbf)
            continue; // event variables may be split into groups
        if (t != 0x26)
            throw Error("unsupported event-variable token " + std::to_string((unsigned)t));

        uint8_t extended = 0;
        bool has_extended = false;
        Variable v = read_variable_header(c, t, &extended, &has_extended);

        // For idcode-mask 0x30 records with D&8, VarBlk_ReadVar reads a
        // width-coded field before the dtid-specific extra information.
        // This path was verified on every variable of the 5.8 digital file.
        if (has_extended && (v.flags & 0x30) == 0x30 && (extended & 8)) {
            switch (extended & 0xc0) {
            case 0x00:
                (void)c.u8();
                break;
            case 0x40:
                (void)c.u16();
                break;
            case 0x80:
                (void)c.u32();
                break;
            case 0xc0:
                (void)c.u64();
                break;
            }
        }

        // ReadVarExtraInfo_EventVar dispatches on the dtid:
        //   303 relation: one byte + target name string
        //   304 index:    flags, u16/u32 value, optional string
        //   302 stream:   flags, optional element-count array
        if (v.dtid == 303) {
            (void)c.u8();
            (void)c.str();
        } else if (v.dtid == 304) {
            uint8_t flags = c.u8();
            if (flags & 1)
                (void)c.u32();
            else
                (void)c.u16();
            if (flags & 2)
                (void)c.str();
        } else if (v.dtid == 302) {
            uint8_t flags = c.u8();
            unsigned code = flags & 3;
            uint64_t count = 0;
            if (code == 0)
                count = c.u8();
            else if (code == 1)
                count = c.u16();
            else if (code == 2)
                count = c.u32();
            // code==3 encodes a zero-length dense field list (the common
            // case: "total dense field count: 0" in the reader output).
            if (count != 0)
                throw Error("non-empty event-stream extra-info lists are not implemented");
        } else {
            throw Error("unsupported event-variable dtid " + std::to_string(v.dtid));
        }
        out.push_back(std::move(v));
    }
}

} // namespace openfsdb::detail

namespace openfsdb::detail {

void decode_event_tree_variables(Document &doc) {
    if (doc.var_blocks.empty() || doc.info.declared_var_records == 0)
        return;

    const Block &block = doc.var_blocks[0];
    std::vector<uint8_t> compressed(doc.data.begin() + block.offset,
                                    doc.data.begin() + block.offset + block.length);

    for (auto &candidate : decompressor().candidates(compressed)) {
        if (candidate.empty())
            continue;
        std::vector<std::pair<size_t, std::vector<Variable>>> sections;
        size_t p = 1;
        bool valid = true;
        size_t total = 0;
        while (p < candidate.size()) {
            while (p < candidate.size() && candidate[p] == 0xff)
                ++p;
            if (p >= candidate.size())
                break;
            try {
                VariableSection section = parse_event_variable_section(candidate, p);
                if (section.end <= p) {
                    valid = false;
                    break;
                }
                total += section.variables.size();
                sections.emplace_back(p, std::move(section.variables));
                p = section.end;
            } catch (const Error &) {
                valid = false;
                break;
            }
        }
        if (!valid || total != doc.info.declared_var_records)
            continue;

        std::map<size_t, std::string> path_by_start;
        for (const Scope &scope : doc.scopes) {
            if (!scope.var_start)
                continue;
            if (static_cast<uint32_t>(scope.var_start >> 16) != 0)
                continue;
            path_by_start[static_cast<size_t>(scope.var_start & 0xffff)] = scope.path;
        }

        std::vector<Variable> rebuilt;
        std::string previous_owner;
        bool have_previous = false;
        for (size_t index = 0; index < sections.size(); ++index) {
            const size_t start = sections[index].first;
            std::string owner;
            auto it = path_by_start.find(start);
            if (it != path_by_start.end()) {
                owner = it->second;
            } else if (index == 0) {
                owner.clear(); // root-level variables have a bare name path
            } else if (have_previous) {
                if (previous_owner.empty() && !doc.scopes.empty()) {
                    // After the root-level variables, a continuation section
                    // belongs to the first scope (fsdbwriter 5.4 sample).
                    owner = doc.scopes.front().path;
                } else {
                    size_t dot = previous_owner.rfind('.');
                    owner =
                        dot == std::string::npos ? std::string() : previous_owner.substr(0, dot);
                }
            } else {
                valid = false;
                break;
            }
            if (index == 0)
                owner.clear();
            previous_owner = owner;
            have_previous = true;

            for (Variable &var : sections[index].second) {
                var.path = owner.empty() ? var.name : owner + "." + var.name;
                rebuilt.push_back(std::move(var));
            }
        }
        if (valid) {
            doc.variables = std::move(rebuilt);
            doc.raw_variable_count = doc.variables.size();
            return;
        }
    }
}

} // namespace openfsdb::detail
