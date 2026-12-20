#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "field_types.hpp"
#include "openfsdb/fsdb.hpp"

namespace openfsdb::detail {

struct Block {
    uint64_t offset = 0;
    uint32_t length = 0;
};

// Internal in-memory representation shared by the parser modules.
struct Document {
    std::vector<uint8_t> data;
    uint8_t header_size_units = 0; // FSDB header block size is this << 8
    FileInfo info;
    FieldTypeTable field_types;
    bool field_types_loaded = false;
    bool fsdb58_event_tree = false;
    bool event_variable_stream = false;
    bool legacy_43_layout = false;
    bool legacy_42_layout = false;
    bool legacy_23_layout = false;
    bool big_endian_data = false;
    uint64_t root_var_start = 0;

    std::vector<Block> tree_blocks;
    std::vector<Block> var_blocks;
    std::vector<Scope> scopes;
    std::vector<Variable> variables;

    // Number of Variable records emitted so far; may be larger than
    // variables.size() for readers that expand a record into several vars.
    size_t raw_variable_count = 0;

    // Header fields used only by the value-change layout heuristic.
    uint32_t value_block_count = 0;
    uint32_t value_chain_block_count = 0;

    bool values_decoded = false;
    std::map<uint64_t, std::vector<ValueChange>> values;

    explicit Document(std::vector<uint8_t> bytes);
    void parse_metadata();
    void decode_values();
};

} // namespace openfsdb::detail
