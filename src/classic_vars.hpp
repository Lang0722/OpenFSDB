#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "openfsdb/fsdb.hpp"

namespace openfsdb::detail {

struct ClassicSection {
    std::vector<Variable> variables;
    size_t end = 0;  // offset just after the terminating 0xff
};

// Decode one classic variable section (all FSDB versions before the MDF d5
// encoding, and XA 5.0's postorder sections).  The section ends at token
// 0xff.  Container/property tokens are skipped.
ClassicSection parse_classic_section(const std::vector<uint8_t>& bytes, size_t start);

}  // namespace openfsdb::detail
