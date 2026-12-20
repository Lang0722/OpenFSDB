#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "classic_vars.hpp"
#include "document.hpp"
#include "openfsdb/fsdb.hpp"

namespace openfsdb::detail {

// FSDB 5.8 event-tree variable section.
//
// Records begin with token 0x26 and use the common variable header.  They
// then carry extra fields selected by their dtid (302 stream, 303 relation,
// 304 index).  Sections are terminated by 0xff, just like classic sections.
VariableSection parse_event_variable_section(const std::vector<uint8_t> &bytes, size_t start);

// Rebuild the complete variable list for a 5.8 event-tree document in
// stream order.  Most sections start at a scope var_start; a section that
// immediately follows a child section without its own var_start belongs to
// the parent scope (postorder ownership).
void decode_event_tree_variables(Document &doc);

} // namespace openfsdb::detail
