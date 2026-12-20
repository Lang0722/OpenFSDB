#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "codec.hpp"
#include "openfsdb/fsdb.hpp"

namespace openfsdb::detail {

struct VariableSection {
    std::vector<Variable> variables;
    size_t end = 0; // offset just after the terminating 0xff
};

// Decode one classic variable section (all FSDB versions before the MDF d5
// encoding, and XA 5.0's postorder sections).  The section ends at token
// 0xff.  Container/property tokens are skipped.
// Decode the common variable header (name, flags, lbit/rbit, idcode,
// optional extra/dtid bytes).  For idcode-mask 0x30, the D byte is returned
// through optional out-parameters so event-variable readers can apply it.
Variable read_variable_header(Cursor &c, unsigned char type, uint8_t *extended_flags = nullptr,
                              bool *has_extended_flags = nullptr);

VariableSection parse_classic_section(const std::vector<uint8_t> &bytes, size_t start,
                                      bool big_endian = false);

} // namespace openfsdb::detail
