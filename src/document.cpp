#include "document.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "classic_vars.hpp"
#include "codec.hpp"
#include "decompression.hpp"
#include "event_vars.hpp"
#include "mdf_vars.hpp"
#include "tree_reader.hpp"
#include "value_reader.hpp"
#include "xa5_vars.hpp"

namespace openfsdb::detail {
namespace {

void load_field_type_table(Document &doc) {
    if (doc.field_types_loaded)
        return;
    doc.field_types_loaded = true;
    const size_t header_size = static_cast<size_t>(doc.header_size_units) << 8;

    try {
        uint64_t table_offset = load_u64(doc.data, header_size + 0xa0);
        if (table_offset + 8 >= doc.data.size())
            return;
        size_t p = static_cast<size_t>(table_offset) + 4;
        for (;;) {
            require(p + 4 <= doc.data.size(), "field-type block list eof");
            uint32_t length = load_u32(doc.data, p);
            p += 4;
            if (length == 0)
                break;
            require(p + length <= doc.data.size(), "field-type block eof");
            std::vector<uint8_t> compressed(doc.data.begin() + p, doc.data.begin() + p + length);
            p += length;

            for (auto &candidate : decompressor().candidates(compressed)) {
                FieldTypeTable table;
                if (!parse_field_type_block(candidate, table))
                    continue;
                for (auto &entry : table.fields)
                    doc.field_types.fields[entry.first] = std::move(entry.second);
                for (auto &entry : table.arrays)
                    doc.field_types.arrays[entry.first] = std::move(entry.second);
                for (auto &entry : table.type_sizes)
                    doc.field_types.type_sizes[entry.first] = entry.second;
                for (auto &entry : table.structs)
                    doc.field_types.structs[entry.first] = std::move(entry.second);
                break;
            }
        }
    } catch (const std::exception &) {
        doc.field_types = FieldTypeTable{};
    }
}

std::optional<std::vector<uint8_t>> first_valid_tree(Document &doc, const Block &block,
                                                     std::vector<Scope> *scopes_out,
                                                     bool require_nonempty = true) {
    std::vector<uint8_t> compressed(doc.data.begin() + block.offset,
                                    doc.data.begin() + block.offset + block.length);
    for (auto &candidate : decompressor().candidates(compressed)) {
        try {
            TreeBlock tree = parse_tree_block(
                candidate, doc.field_types.fields.empty() ? nullptr : &doc.field_types, ".", false,
                doc.big_endian_data);
            if (require_nonempty && tree.scopes.empty())
                continue;
            if (scopes_out)
                *scopes_out = std::move(tree.scopes);
            return candidate;
        } catch (const Error &) {
        }
    }
    return std::nullopt;
}

bool decompresses_at(const std::vector<uint8_t> &data, uint64_t offset, uint32_t length) {
    if (offset >= data.size() || length == 0 || length > data.size() - offset)
        return false;
    std::vector<uint8_t> compressed(data.begin() + offset, data.begin() + offset + length);
    return !decompressor().candidates(compressed).empty();
}

// FSDB 4.3 has no usable header layout table in this parser.  Recover its
// (tree,var) block pairs by scanning for the same 32-byte layout record
// shape that newer files store in a header array.  Verified on the two
// bundled 4.3 samples (sample.fsdb and fulldump.fsdb).
void load_layout_legacy43(Document &doc) {
    auto rd32 = [&](size_t p) -> uint32_t {
        if (!doc.big_endian_data)
            return load_u32(doc.data, p);
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
            v = (v << 8) | doc.data[p + i];
        return v;
    };
    auto rd64 = [&](size_t p) -> uint64_t {
        if (!doc.big_endian_data)
            return load_u64(doc.data, p);
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v = (v << 8) | doc.data[p + i];
        return v;
    };
    std::set<std::pair<uint64_t, uint32_t>> seen_trees;
    for (size_t st = 0; st + 41 <= doc.data.size(); ++st) {
        Block tree;
        tree.offset = rd64(st + 9);
        tree.length = rd32(st + 17);
        Block var;
        var.offset = rd64(st + 25);
        var.length = rd32(st + 33);
        if (!(tree.offset < doc.data.size() && var.offset < doc.data.size() && tree.length &&
              var.length && tree.length <= doc.data.size() - tree.offset &&
              var.length <= doc.data.size() - var.offset))
            continue;
        if (!seen_trees.insert({tree.offset, tree.length}).second)
            continue;
        if (!first_valid_tree(doc, tree, nullptr, false)) {
            seen_trees.erase({tree.offset, tree.length});
            continue;
        }
        if (!decompresses_at(doc.data, var.offset, var.length))
            continue;
        doc.tree_blocks.push_back(tree);
        doc.var_blocks.push_back(var);
    }
    doc.info.declared_tree_blocks = static_cast<uint32_t>(doc.tree_blocks.size());
    doc.info.declared_var_blocks = static_cast<uint32_t>(doc.var_blocks.size());
    if (doc.tree_blocks.empty())
        throw Error("could not locate legacy FSDB 4.x block layout");
}

void load_layout_standard(Document &doc, size_t c0, size_t prefix) {
    size_t p = c0;
    for (uint32_t i = 0; i < doc.info.declared_tree_blocks; ++i) {
        p += prefix;
        Block tree;
        tree.offset = load_u64(doc.data, p);
        tree.length = load_u32(doc.data, p + 8);
        Block var;
        var.offset = load_u64(doc.data, p + 16);
        var.length = load_u32(doc.data, p + 24);
        p += 32;
        require(tree.offset < doc.data.size() && var.offset < doc.data.size() &&
                    tree.length <= doc.data.size() - tree.offset &&
                    var.length <= doc.data.size() - var.offset,
                "block layout outside file");
        doc.tree_blocks.push_back(tree);
        doc.var_blocks.push_back(var);
    }
}

void load_layout_mdf(Document &doc, size_t c0, size_t c1) {
    require(c1 <= doc.data.size() && c1 > c0, "bad layout region");
    if (doc.info.major > 5 || (doc.info.major == 5 && doc.info.minor >= 4))
        load_field_type_table(doc);

    // Fallback layouts store complete (tree-block, var-block) pairs at an
    // unaligned offset.  Validate tree candidates by actually decoding them;
    // a random byte pattern must never become a block.
    std::set<std::pair<uint64_t, uint32_t>> seen_trees;
    for (size_t st = c0; st + 41 <= c1; ++st) {
        Block tree;
        tree.offset = load_u64(doc.data, st + 9);
        tree.length = load_u32(doc.data, st + 17);
        Block var;
        var.offset = load_u64(doc.data, st + 25);
        var.length = load_u32(doc.data, st + 33);
        if (!(tree.offset < doc.data.size() && var.offset < doc.data.size() &&
              tree.length <= doc.data.size() - tree.offset &&
              var.length <= doc.data.size() - var.offset && tree.length && var.length))
            continue;
        if (!seen_trees.insert({tree.offset, tree.length}).second)
            continue;
        if (!first_valid_tree(doc, tree, nullptr, false)) {
            seen_trees.erase({tree.offset, tree.length});
            continue;
        }
        doc.tree_blocks.push_back(tree);
        doc.var_blocks.push_back(var);
    }

    // 5.8 digital files store candidate lengths in the layout region and the
    // absolute data start at close+0x98.  Best-effort recovery: walk forward
    // by choosing a region length whose bytes actually decompress.  (Tree
    // token decoding for that generation is still a known limitation.)
    if (doc.tree_blocks.empty()) {
        uint64_t start =
            load_u64(doc.data, (static_cast<size_t>(doc.header_size_units) << 8) + 0x98);
        if (start > 0 && start < doc.data.size()) {
            std::set<uint32_t> lengths;
            for (size_t q = c0; q + 4 <= c1; ++q) {
                uint32_t length = load_u32(doc.data, q);
                if (length > 0 && length <= doc.data.size())
                    lengths.insert(length);
            }
            size_t pos = static_cast<size_t>(start);
            const size_t wanted =
                static_cast<size_t>(doc.info.declared_tree_blocks) + doc.info.declared_var_blocks;
            for (size_t step = 0; step < wanted; ++step) {
                uint32_t picked = 0;
                bool is_tree = false;
                for (uint32_t length : lengths) {
                    if (length == 0 || pos + length > doc.data.size())
                        continue;
                    std::vector<uint8_t> compressed(doc.data.begin() + pos,
                                                    doc.data.begin() + pos + length);
                    auto candidates = decompressor().candidates(compressed);
                    if (candidates.empty())
                        continue;
                    is_tree = std::any_of(
                        candidates.begin(), candidates.end(),
                        [](const std::vector<uint8_t> &c) { return !c.empty() && c[0] == 0xfe; });
                    picked = length;
                    break;
                }
                if (!picked)
                    break;
                Block block{pos, picked};
                if (is_tree)
                    doc.tree_blocks.push_back(block);
                else
                    doc.var_blocks.push_back(block);
                pos += picked;
            }
        }
    }
    if (doc.tree_blocks.empty())
        throw Error("this FSDB block-layout variant is not implemented");

    // A 6.x layout can contain more var blocks than tree blocks because one
    // tree block (or the stream) spans several variable blocks.
    if (doc.var_blocks.size() != doc.info.declared_var_blocks) {
        std::set<std::pair<uint64_t, uint32_t>> seen_vars;
        std::vector<Block> all_vars;
        for (const Block &block : doc.var_blocks) {
            seen_vars.insert({block.offset, block.length});
            all_vars.push_back(block);
        }
        for (size_t st = c0; st + 12 <= c1; ++st) {
            Block block;
            block.offset = load_u64(doc.data, st);
            block.length = load_u32(doc.data, st + 8);
            if (!(block.offset < doc.data.size() && block.length &&
                  block.length <= doc.data.size() - block.offset))
                continue;
            if (!seen_vars.insert({block.offset, block.length}).second)
                continue;
            if (first_valid_tree(doc, block, nullptr))
                continue; // not a var block
            if (!decompresses_at(doc.data, block.offset, block.length))
                continue;
            all_vars.push_back(block);
        }
        if (all_vars.size() == static_cast<size_t>(doc.info.declared_var_blocks)) {
            std::sort(all_vars.begin(), all_vars.end(),
                      [](const Block &a, const Block &b) { return a.offset < b.offset; });
            doc.var_blocks = std::move(all_vars);
        }
    }
}

void parse_header(Document &doc) {
    require(doc.data.size() > 0x100, "file too small");
    if (load_u32(doc.data, 4) == 0x1c3ed948 && load_u32(doc.data, 8) == 0x04030201 &&
        doc.data[0x42] == 4 && doc.data[0x43] == 2) {
        doc.info.file_type = static_cast<uint16_t>(load_u32(doc.data, 0x40));
        doc.info.major = doc.data[0x42];
        doc.info.minor = doc.data[0x43];
        doc.info.version = "4.2";
        doc.info.scope_separator = cstr_at(doc.data, 0x48, 4);
        doc.info.scale = cstr_at(doc.data, 0x4c, 20);
        doc.info.simulation_date = cstr_at(doc.data, 0x60, 32);
        doc.info.simulator_version = cstr_at(doc.data, 0x80, 64);
        doc.info.max_idcode = 0xffffffffu;
        doc.big_endian_data = true;
        doc.legacy_42_layout = true;
        load_layout_legacy43(doc);
        return;
    }
    require(load_u32(doc.data, 4) == 0x48d93e1c || load_u32(doc.data, 4) == 0x48d93dfc,
            "bad FSDB magic");
    require(load_u32(doc.data, 8) == 0x01020304, "unsupported endianness");

    if (doc.data.size() > 0x100 && load_u32(doc.data, 4) == 0x48d93dfc && doc.data[0x42] == 2 &&
        doc.data[0x43] == 3) {
        doc.info.file_type = static_cast<uint16_t>(load_u32(doc.data, 0x40));
        doc.info.major = 2;
        doc.info.minor = 3;
        doc.info.version = "2.3";
        doc.info.scope_separator = cstr_at(doc.data, 0x48, 4);
        doc.info.scale = cstr_at(doc.data, 0x4c, 20);
        doc.info.simulation_date = cstr_at(doc.data, 0x60, 32);
        doc.info.simulator_version = cstr_at(doc.data, 0x80, 64);
        doc.info.max_idcode = 0xffffffffu;
        doc.legacy_23_layout = true;
        load_layout_legacy43(doc);
        // The 2.3 header keeps declared block counts at these offsets; five
        // declared trees include three empty trees that have no layout pair.
        doc.info.declared_tree_blocks = load_u32(doc.data, 0x1bc);
        doc.info.declared_var_blocks = load_u32(doc.data, 0x1c0);
        return;
    }
    if (doc.data.size() > 0x100 && doc.data[0x3c] == 0 && doc.data[0x42] == 4 &&
        doc.data[0x43] == 3) {
        doc.info.file_type = static_cast<uint16_t>(load_u32(doc.data, 0x40));
        doc.info.major = doc.data[0x42];
        doc.info.minor = doc.data[0x43];
        doc.info.version = "4.3";
        doc.info.scope_separator = cstr_at(doc.data, 0x48, 4);
        doc.info.scale = cstr_at(doc.data, 0x4c, 20);
        doc.info.simulation_date = cstr_at(doc.data, 0x60, 32);
        doc.info.simulator_version = cstr_at(doc.data, 0x80, 64);
        doc.info.max_idcode = 0xffffffffu;
        doc.legacy_43_layout = true;
        load_layout_legacy43(doc);
        return;
    }

    doc.header_size_units = doc.data[0x3c];
    const size_t header_size = static_cast<size_t>(doc.header_size_units) << 8;
    require(doc.header_size_units >= 1 && 3 * header_size < doc.data.size(),
            "bad header-size byte");
    const size_t flush = 2 * header_size;

    doc.info.file_type = static_cast<uint16_t>(load_u32(doc.data, 0x40));
    doc.info.major = doc.data[0x42];
    doc.info.minor = doc.data[0x43];
    doc.info.version = std::to_string(doc.info.major) + "." + std::to_string(doc.info.minor);
    doc.info.scope_separator = cstr_at(doc.data, 0x48, 4);
    doc.info.scale = cstr_at(doc.data, 0x4c, 20);
    doc.info.simulation_date = cstr_at(doc.data, 0x60, 32);
    doc.info.simulator_version = cstr_at(doc.data, 0x80, 64);
    doc.info.declared_tree_blocks = load_u32(doc.data, flush + 0x84);
    doc.info.declared_var_blocks = load_u32(doc.data, flush + 0x88);
    doc.value_block_count = load_u32(doc.data, flush + 0x890);
    doc.value_chain_block_count = load_u32(doc.data, flush + 0x894);
    doc.info.declared_var_records = load_u32(doc.data, flush + 0xb0);
    doc.info.max_idcode = load_u32(doc.data, flush + 0xa4);

    const uint64_t c0 = load_u64(doc.data, header_size);
    const uint64_t c1 = load_u64(doc.data, header_size + 8);
    const size_t prefix =
        (doc.info.major < 5 || (doc.info.major == 5 && doc.info.minor <= 3)) ? 9 : 13;
    const uint64_t expected = static_cast<uint64_t>(prefix) * doc.info.declared_tree_blocks +
                              32ull * doc.info.declared_tree_blocks;
    if (doc.info.declared_tree_blocks == doc.info.declared_var_blocks && c1 - c0 == expected) {
        load_layout_standard(doc, static_cast<size_t>(c0), prefix);
    } else {
        load_layout_mdf(doc, static_cast<size_t>(c0), static_cast<size_t>(c1));
    }
}

} // namespace

void parse_metadata_impl(Document &doc) {
    if (!decompressor().available())
        throw Error("liblzo2 not found (dlopen liblzo2.so.2)");

    std::vector<std::vector<uint8_t>> var_cache(doc.var_blocks.size());
    std::vector<uint8_t> have(doc.var_blocks.size(), 0);
    std::map<std::pair<uint32_t, uint32_t>, std::vector<Variable>> cache;

    auto parse_section = [&](const std::vector<uint8_t> &bytes, size_t offset) -> VariableSection {
        if (doc.fsdb58_event_tree)
            return parse_event_variable_section(bytes, offset);
        try {
            return parse_classic_section(bytes, offset, doc.big_endian_data);
        } catch (const Error &) {
            // Some otherwise classic blocks end in a 0xbf event-variable
            // group (seen in the 5.4 fsdbwriter sample).  Only try the event
            // grammar when the classic parse has genuinely failed.
            VariableSection section = parse_event_variable_section(bytes, offset);
            doc.event_variable_stream = true;
            return section;
        }
    };

    auto load_var_block = [&](uint32_t block_index, uint32_t offset) -> bool {
        if (have[block_index] == 1)
            return true;
        if (have[block_index] == 2)
            return false;
        std::vector<uint8_t> compressed(doc.data.begin() + doc.var_blocks[block_index].offset,
                                        doc.data.begin() + doc.var_blocks[block_index].offset +
                                            doc.var_blocks[block_index].length);
        for (auto &candidate : decompressor().candidates(compressed)) {
            try {
                auto probe = parse_section(candidate, offset);
                bool sane = !probe.variables.empty();
                for (const Variable &var : probe.variables) {
                    if (var.name.empty() || var.type >= 0xbf || var.idcode == 0 ||
                        var.idcode > doc.info.max_idcode || !printable_ascii(var.name)) {
                        sane = false;
                        break;
                    }
                }
                if (!sane)
                    continue;
                var_cache[block_index] = candidate;
                have[block_index] = 1;
                return true;
            } catch (const Error &) {
            }
        }
        if (doc.field_types_loaded) {
            have[block_index] = 2; // a newer MDF var block; decoded after scopes
            return false;
        }
        throw Error("could not decompress var block " + std::to_string(block_index));
    };

    for (size_t tree_index = 0; tree_index < doc.tree_blocks.size(); ++tree_index) {
        const Block &tree_block = doc.tree_blocks[tree_index];
        std::vector<uint8_t> compressed(doc.data.begin() + tree_block.offset,
                                        doc.data.begin() + tree_block.offset + tree_block.length);
        std::vector<Scope> local_scopes;
        uint64_t begin_var_start = 0;
        bool parsed = false;
        bool best_uses_event_tree = false;
        int best_quality = -1000000;
        bool have_clean_standard = false;
        int clean_standard_quality = -1000000;
        std::vector<Scope> clean_standard_scopes;
        uint64_t clean_standard_begin = 0;
        for (auto &candidate : decompressor().candidates(compressed)) {
            for (int dialect = 0; dialect < 2; ++dialect) {
                if (dialect == 1 && !(doc.info.major == 5 && doc.info.minor == 8))
                    continue;
                try {
                    TreeBlock tree = parse_tree_block(
                        candidate, doc.field_types.fields.empty() ? nullptr : &doc.field_types, ".",
                        dialect == 1, doc.big_endian_data);
                    // A shorter candidate can occasionally leave a valid-looking
                    // trailer ahead of the token stream (e.g. a leading 0x2a
                    // byte that is parsed as a scope with binary-garbage name).
                    // Prefer candidates whose scope names are printable.
                    int quality = 0;
                    for (const Scope &scope : tree.scopes) {
                        if (!scope.name.empty() && printable_ascii(scope.name) &&
                            printable_ascii(scope.path))
                            ++quality;
                        else
                            --quality;
                    }
                    if (dialect == 0 && quality == static_cast<int>(tree.scopes.size()) &&
                        quality > clean_standard_quality) {
                        clean_standard_quality = quality;
                        clean_standard_scopes = tree.scopes;
                        clean_standard_begin = tree.begin_var_start;
                        have_clean_standard = true;
                    }
                    if (quality > best_quality) {
                        best_quality = quality;
                        local_scopes = std::move(tree.scopes);
                        begin_var_start = tree.begin_var_start;
                        best_uses_event_tree = dialect == 1;
                        parsed = true;
                    }
                } catch (const Error &) {
                }
            }
        }
        if (have_clean_standard) {
            local_scopes = std::move(clean_standard_scopes);
            begin_var_start = clean_standard_begin;
            best_uses_event_tree = false;
            parsed = true;
        }
        if (parsed && best_uses_event_tree)
            doc.fsdb58_event_tree = true;
        if (parsed)
            doc.root_var_start = begin_var_start;
        if (!parsed)
            throw Error("could not parse tree block " + std::to_string(tree_index));

        for (Scope &scope : local_scopes) {
            if (scope.var_start == 0) {
                doc.scopes.push_back(scope);
                continue;
            }
            uint32_t block_index =
                static_cast<uint32_t>(scope.var_start >> (doc.legacy_23_layout ? 20 : 16));
            uint32_t offset =
                static_cast<uint32_t>(scope.var_start & (doc.legacy_23_layout ? 0xfffff : 0xffff));
            if (block_index >= doc.var_blocks.size() || have[block_index] == 2) {
                doc.scopes.push_back(scope);
                continue;
            }
            if (!load_var_block(block_index, offset)) {
                doc.scopes.push_back(scope);
                continue;
            }
            auto key = std::make_pair(block_index, offset);
            auto it = cache.find(key);
            if (it == cache.end()) {
                it = cache.emplace(key, parse_section(var_cache[block_index], offset).variables)
                         .first;
            }
            for (Variable var : it->second) {
                var.path = scope.path + "." + var.name;
                ++doc.raw_variable_count;
                doc.variables.push_back(std::move(var));
            }
            doc.scopes.push_back(scope);
        }

        // A tree block may carry a root-level variable list with no scopes
        // (e.g. HSPICE analog files begin with var_start=1).
        if (begin_var_start != 0) {
            uint32_t block_index =
                static_cast<uint32_t>(begin_var_start >> (doc.legacy_23_layout ? 20 : 16));
            uint32_t offset =
                static_cast<uint32_t>(begin_var_start & (doc.legacy_23_layout ? 0xfffff : 0xffff));
            if (block_index >= doc.var_blocks.size())
                throw Error("begin-tree var_start block index out of range");
            if (!load_var_block(block_index, offset))
                throw Error("could not decompress begin-tree var block");
            auto list = parse_section(var_cache[block_index], offset).variables;
            for (Variable var : list) {
                var.path = var.name;
                ++doc.raw_variable_count;
                doc.variables.push_back(std::move(var));
            }
        }
    }

    if (doc.fsdb58_event_tree || doc.event_variable_stream)
        decode_event_tree_variables(doc);
    decode_mdf_variables(doc);
    if (doc.info.major == 5 && doc.info.minor == 0 && doc.info.file_type == 1)
        decode_xa5_variables(doc);
    if (doc.legacy_43_layout || doc.legacy_42_layout || doc.legacy_23_layout) {
        uint32_t max_id = 0;
        for (const Variable &var : doc.variables)
            max_id = std::max<uint32_t>(max_id, static_cast<uint32_t>(var.idcode));
        doc.info.max_idcode = max_id;
        doc.info.declared_var_records = static_cast<uint32_t>(doc.variables.size());
    }
    if (doc.legacy_23_layout) {
        // 2.3's header declares empty trees without layout blocks (ahb32
        // declares five but only two have block pairs).  Keep placeholders
        // after metadata parsing so tree_block_count() reports the declared
        // total without affecting scope/var decoding.
        while (doc.tree_blocks.size() < doc.info.declared_tree_blocks)
            doc.tree_blocks.push_back(Block{});
    }
}

std::vector<uint8_t> read_file_bytes(const std::string &path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        throw Error("cannot open " + path);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(stream),
                                std::istreambuf_iterator<char>());
}

Document::Document(std::vector<uint8_t> bytes) : data(std::move(bytes)) {
    parse_header(*this);
    if (this->info.major > 5 || (this->info.major == 5 && this->info.minor >= 4))
        load_field_type_table(*this);
    parse_metadata();
}

void Document::parse_metadata() {
    parse_metadata_impl(*this);
}

void Document::decode_values() {
    if (values_decoded)
        return;
    decode_value_changes(*this);
    values_decoded = true;
}

} // namespace openfsdb::detail

namespace openfsdb {

struct File::Impl : detail::Document {
    using detail::Document::Document;
};

File::File(const std::string &path)
    : impl_(std::make_unique<Impl>(detail::read_file_bytes(path))) {}

File File::from_bytes(std::vector<uint8_t> bytes) {
    return File(std::make_unique<Impl>(std::move(bytes)));
}

File::File(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
File::~File() = default;
File::File(File &&) noexcept = default;
File &File::operator=(File &&) noexcept = default;

const FileInfo &File::info() const noexcept {
    return impl_->info;
}
const std::vector<Scope> &File::scopes() const noexcept {
    return impl_->scopes;
}
const std::vector<Variable> &File::variables() const noexcept {
    return impl_->variables;
}
std::size_t File::tree_block_count() const noexcept {
    return impl_->tree_blocks.size();
}

const std::map<uint64_t, std::vector<ValueChange>> &File::value_changes() {
    impl_->decode_values();
    return impl_->values;
}

} // namespace openfsdb
