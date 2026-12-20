#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "openfsdb/fsdb.hpp"
#include "field_types.hpp"

namespace openfsdb::detail {

struct TreeBlock {
    std::vector<Scope> scopes;
    uint64_t begin_var_start = 0;
};

// Decode one decompressed scope-tree token block.  MDF child-name tokens
// (0xfb) need the field-descriptor table; pass nullptr for classic blocks.
TreeBlock parse_tree_block(const std::vector<uint8_t>& bytes,
                           const FieldTypeTable* field_types = nullptr,
                           const std::string& path_separator = ".");
}  // namespace openfsdb::detail
