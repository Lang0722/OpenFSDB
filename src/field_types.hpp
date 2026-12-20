#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace openfsdb::detail {

struct FieldMember {
    uint32_t value = 0;
    uint8_t dir = 0;
    uint8_t tag = 0;
    std::string name;
};

struct FieldDescriptor {
    bool has_name = false;
    std::string name;
    std::vector<std::string> children;
    std::vector<FieldMember> members;
};

struct ArrayType {
    uint8_t kind = 0;
    uint32_t base = 0;
    std::vector<std::pair<uint32_t, uint32_t>> dims;
};

struct StructType {
    std::vector<uint32_t> types;
    std::vector<std::string> names;
};

// The MDF field-type block (FSDB 5.4+) defines field descriptors, arrays,
// enums/structs and their flattened variable counts.  One table bundles all
// four record families because array/struct definitions reference each other.
struct FieldTypeTable {
    std::unordered_map<uint32_t, FieldDescriptor> fields;
    std::unordered_map<uint32_t, ArrayType> arrays;
    std::unordered_map<uint32_t, uint64_t> type_sizes;
    std::unordered_map<uint32_t, StructType> structs;

    uint64_t element_size(uint32_t type) const;
    uint64_t flatten_count(uint32_t type) const;
};

// Parse one decompressed field-type block.  Returns false (leaving `out`
// unmodified) if the bytes are not a complete, valid field-type block.
bool parse_field_type_block(const std::vector<uint8_t>& fx, FieldTypeTable& out);

}  // namespace openfsdb::detail
