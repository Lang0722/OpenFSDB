#include "mdf_vars.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "classic_vars.hpp"
#include "codec.hpp"
#include "decompression.hpp"

namespace openfsdb::detail {
namespace {

// 5.4's var block is a dense sequence of d5 records.  Every record starts at
// a byte 0xd5; the following mask selects the width of its idcode.
bool walk_dense_d5(const std::vector<uint8_t> &vb, std::vector<size_t> &starts,
                   std::vector<uint64_t> &ids) {
    starts.clear();
    ids.clear();
    size_t p = 1;
    uint64_t previous_id = 0;
    while (p < vb.size()) {
        size_t start = p;
        if (p + 1 >= vb.size() || vb[p] != 0xd5)
            return false;
        uint8_t mask = vb[p + 1];
        p += 2;
        uint64_t id = 0;
        uint8_t id_mask = mask & 0x30;
        if (id_mask == 0) {
            if (p >= vb.size())
                return false;
            id = vb[p++];
        } else if (id_mask == 0x10) {
            if (p + 2 > vb.size())
                return false;
            id = static_cast<uint16_t>(vb[p] | (vb[p + 1] << 8));
            p += 2;
        } else if (id_mask == 0x20) {
            if (p + 4 > vb.size())
                return false;
            id = load_u32(vb, p);
            p += 4;
        } else {
            id = previous_id + 1;
        }
        previous_id = id;
        if (p < vb.size() && vb[p] == 0xff)
            ++p;
        while (p < vb.size() && vb[p] != 0xd5 && p < start + 8)
            ++p;
        starts.push_back(start);
        ids.push_back(id);
    }
    return p == vb.size();
}

// 5.6+ var blocks interleave non-d5 property records with d5 records.  Scan
// for d5 starts, skip the id bytes after an accepted record (they can also
// contain 0xd5) and ignore false hits whose decoded id is zero.
bool scan_sparse_d5(const std::vector<uint8_t> &vb, std::vector<size_t> &starts,
                    std::vector<uint64_t> &ids) {
    starts.clear();
    ids.clear();
    uint64_t previous_id = 0;
    for (size_t i = 1; i + 1 < vb.size();) {
        if (vb[i] != 0xd5) {
            ++i;
            continue;
        }
        uint8_t mask = vb[i + 1];
        uint64_t id = 0;
        uint8_t id_mask = mask & 0x30;
        size_t advance = 2;
        if (id_mask == 0) {
            if (i + 3 > vb.size()) {
                ++i;
                continue;
            }
            id = vb[i + 2];
            advance = 3;
        } else if (id_mask == 0x10) {
            if (i + 4 > vb.size()) {
                ++i;
                continue;
            }
            id = static_cast<uint16_t>(vb[i + 2] | (vb[i + 3] << 8));
            advance = 4;
        } else if (id_mask == 0x20) {
            if (i + 6 > vb.size()) {
                ++i;
                continue;
            }
            id = load_u32(vb, i + 2);
            advance = 6;
        } else {
            id = previous_id + 1;
            advance = 2;
        }
        if (id == 0) {
            ++i;
            continue;
        }
        previous_id = id;
        starts.push_back(i);
        ids.push_back(id);
        i += advance; // never scan inside an accepted record's id bytes
    }
    return !starts.empty();
}

// Choose the decompression candidate with the largest number of d5 records.
std::vector<uint8_t> best_sparse_candidate(const std::vector<uint8_t> &compressed,
                                           std::vector<size_t> &starts,
                                           std::vector<uint64_t> &ids) {
    std::vector<uint8_t> best;
    size_t best_count = 0;
    for (auto &candidate : decompressor().candidates(compressed)) {
        std::vector<size_t> candidate_starts;
        std::vector<uint64_t> candidate_ids;
        if (scan_sparse_d5(candidate, candidate_starts, candidate_ids) &&
            candidate_starts.size() > best_count) {
            best_count = candidate_starts.size();
            best = candidate;
            starts = std::move(candidate_starts);
            ids = std::move(candidate_ids);
        }
    }
    return best;
}

std::vector<uint8_t> var_block_bytes(const Document &doc, uint32_t block_index) {
    const Block &block = doc.var_blocks[block_index];
    return std::vector<uint8_t>(doc.data.begin() + block.offset,
                                doc.data.begin() + block.offset + block.length);
}

} // namespace

void decode_mdf54_variables(Document &doc);

// ---------------------------------------------------------------------------
// 5.4: records are dense d5 entries.  Each field descriptor's members are
// flattened into localIndex space; record mask high bits select whether the
// local index auto-increments or is carried explicitly.
// ---------------------------------------------------------------------------
void decode_mdf54_variables(Document &doc) {
    if (doc.var_blocks.empty() || doc.field_types.arrays.empty() || doc.field_types.fields.empty())
        return;

    std::vector<std::pair<uint64_t, size_t>> nonzero_scopes;
    for (size_t i = 0; i < doc.scopes.size(); ++i)
        if (doc.scopes[i].var_start)
            nonzero_scopes.emplace_back(doc.scopes[i].var_start, i);
    std::sort(nonzero_scopes.begin(), nonzero_scopes.end());
    if (nonzero_scopes.empty())
        return;

    std::vector<uint8_t> vb;
    std::vector<size_t> starts;
    std::vector<uint64_t> ids;
    bool found = false;
    for (uint32_t bi = 0; bi < doc.var_blocks.size() && !found; ++bi) {
        for (auto &candidate : decompressor().candidates(var_block_bytes(doc, bi))) {
            std::vector<size_t> candidate_starts;
            std::vector<uint64_t> candidate_ids;
            if (!walk_dense_d5(candidate, candidate_starts, candidate_ids))
                continue;
            std::set<size_t> start_set(candidate_starts.begin(), candidate_starts.end());
            bool complete = true;
            for (auto &entry : nonzero_scopes)
                if (!start_set.count(static_cast<size_t>(entry.first))) {
                    complete = false;
                    break;
                }
            if (!complete)
                continue;
            vb = candidate;
            starts = std::move(candidate_starts);
            ids = std::move(candidate_ids);
            found = true;
            break;
        }
    }
    if (!found)
        return;

    std::unordered_map<size_t, size_t> offset_to_index;
    for (size_t i = 0; i < starts.size(); ++i)
        offset_to_index[starts[i]] = i;

    for (size_t k = 0; k < nonzero_scopes.size(); ++k) {
        Scope &scope = doc.scopes[nonzero_scopes[k].second];
        auto field_it = doc.field_types.fields.find(scope.field_id);
        if (field_it == doc.field_types.fields.end())
            continue;
        FieldDescriptor &field = field_it->second;
        if (field.members.empty())
            continue;

        size_t first = offset_to_index.at(static_cast<size_t>(nonzero_scopes[k].first));
        size_t last = k + 1 < nonzero_scopes.size()
                          ? offset_to_index.at(static_cast<size_t>(nonzero_scopes[k + 1].first))
                          : starts.size();

        std::vector<uint64_t> prefix;
        prefix.push_back(0);
        for (size_t i = 0; i + 1 < field.members.size(); ++i)
            prefix.push_back(prefix.back() + doc.field_types.flatten_count(field.members[i].value));

        int64_t local = -1;
        for (size_t r = first; r < last; ++r) {
            size_t st = starts[r];
            uint8_t mask = vb[st + 1];
            uint8_t high = mask & 0xc0;
            if (high == 0xc0)
                ++local;
            else if (high == 0x40)
                local = static_cast<int16_t>(vb[st + 2] | (vb[st + 3] << 8));
            else if (high == 0x80)
                local = static_cast<int32_t>(load_u32(vb, st + 2));
            else
                local = vb[st + 2];
            if (local < 0)
                continue;

            auto it = std::lower_bound(prefix.begin(), prefix.end(), static_cast<uint64_t>(local));
            if (it == prefix.end() || *it != static_cast<uint64_t>(local))
                continue;
            size_t member_index = static_cast<size_t>(it - prefix.begin());
            if (member_index >= field.members.size())
                continue;
            const FieldMember &member = field.members[member_index];

            int lb = 0, rb = 0;
            if (member.value < 0x4f) {
                if (member.value == 8) {
                    lb = 31;
                    rb = 0;
                }
            } else {
                auto ait = doc.field_types.arrays.find(member.value);
                if (ait == doc.field_types.arrays.end() || ait->second.dims.empty())
                    continue;
                lb = static_cast<int>(ait->second.dims[0].first);
                rb = static_cast<int>(ait->second.dims[0].second);
            }
            std::string name = member.name;
            if (lb || rb)
                name += "[" + std::to_string(lb) + ":" + std::to_string(rb) + "]";
            Variable var;
            var.idcode = ids[r];
            var.name = name;
            var.path = scope.path + "." + name;
            var.type = member.tag == 2 ? 15 : 4;
            var.lbit = lb;
            var.rbit = rb;
            var.dir = member.dir;
            var.flags = 0;
            var.extra = member.dir << 4;
            doc.variables.push_back(std::move(var));
            ++doc.raw_variable_count;
        }
    }
}

// ---------------------------------------------------------------------------
// 5.6/6.0: d5 records are interleaved with property records.  A scope owns
// records whose start is at or after its var_start and before the next
// scope's var_start (in the same block, or in the concatenated 6.x stream).
// ---------------------------------------------------------------------------

// Expand the record range assigned to one scope using its field descriptor.
// This handles plain members, unpacked arrays and struct members.  The
// member-local index uses the high two bits of the record mask: 0xc0 = auto
// increment, 0x40 = int16, 0x80 = int32, 0x00 = uint8.
void expand_scope_records56(Document &doc, const Scope &scope, const std::vector<uint8_t> &vb,
                            const std::vector<size_t> &starts, const std::vector<uint64_t> &ids,
                            const std::vector<size_t> &records) {
    auto field_it = doc.field_types.fields.find(scope.field_id);
    if (field_it == doc.field_types.fields.end())
        return;
    const FieldDescriptor &field = field_it->second;
    if (field.members.empty())
        return;

    std::vector<uint64_t> prefix;
    prefix.push_back(0);
    for (size_t i = 0; i + 1 < field.members.size(); ++i)
        prefix.push_back(prefix.back() + doc.field_types.flatten_count(field.members[i].value));

    auto type_lbit = [&](uint32_t type_value, int &lbit, int &rbit) -> bool {
        if (type_value < 0x4f) {
            lbit = (type_value == 8) ? 31 : 0;
            rbit = 0;
            return true;
        }
        auto array_it = doc.field_types.arrays.find(type_value);
        if (array_it != doc.field_types.arrays.end() && !array_it->second.dims.empty()) {
            lbit = static_cast<int>(array_it->second.dims[0].first);
            rbit = static_cast<int>(array_it->second.dims[0].second);
            return true;
        }
        auto size_it = doc.field_types.type_sizes.find(type_value);
        if (size_it != doc.field_types.type_sizes.end()) {
            lbit = static_cast<int>(size_it->second) - 1;
            rbit = 0;
            return true;
        }
        return false;
    };

    int64_t local = -1;
    for (size_t ri = 0; ri < records.size(); ++ri) {
        size_t r = records[ri];
        size_t st = starts[r];
        uint8_t mask = vb[st + 1];
        uint8_t high = mask & 0xc0;
        if (high == 0xc0)
            ++local;
        else if (high == 0x40)
            local = static_cast<int16_t>(vb[st + 2] | (vb[st + 3] << 8));
        else if (high == 0x80)
            local = static_cast<int32_t>(load_u32(vb, st + 2));
        else
            local = vb[st + 2];
        if (local < 0)
            continue;

        auto it = std::lower_bound(prefix.begin(), prefix.end(), static_cast<uint64_t>(local));
        size_t member_index = 0;
        if (it != prefix.end() && *it == static_cast<uint64_t>(local)) {
            member_index = static_cast<size_t>(it - prefix.begin());
        } else {
            // A few 6.0 scopes encode local indexes with a jump to a suffix
            // range that is not present in the member prefix list.  The
            // remaining records still correspond one-to-one, in order, to
            // the suffix of remaining members (observed on soc.fsdb scopes
            // uvm_custom_install_recording and minsoc_top_0).
            if (records.size() > field.members.size())
                continue;
            size_t suffix_offset = records.size() - ri;
            if (suffix_offset > field.members.size())
                continue;
            member_index = field.members.size() - suffix_offset;
        }
        if (member_index >= field.members.size())
            continue;
        const FieldMember &member = field.members[member_index];

        auto struct_it = doc.field_types.structs.find(member.value);
        if (struct_it != doc.field_types.structs.end()) {
            const StructType &stype = struct_it->second;
            size_t count = stype.names.size();
            if (ri + count > records.size())
                break;
            for (size_t j = 0; j < count; ++j) {
                int child_lbit = 0, child_rbit = 0;
                (void)type_lbit(stype.types[j], child_lbit, child_rbit);
                std::string name = stype.names[j];
                if (child_lbit || child_rbit)
                    name +=
                        "[" + std::to_string(child_lbit) + ":" + std::to_string(child_rbit) + "]";
                Variable var;
                var.idcode = ids[records[ri + j]];
                var.name = name;
                var.path = scope.path + "." + name;
                var.type = 4;
                var.lbit = child_lbit;
                var.rbit = child_rbit;
                var.dir = 0;
                var.flags = 0;
                var.extra = 0;
                doc.variables.push_back(std::move(var));
                ++doc.raw_variable_count;
            }
            ri += count - 1;
            local += static_cast<int64_t>(count) - 1;
            continue;
        }

        auto array_it = doc.field_types.arrays.find(member.value);
        if (array_it != doc.field_types.arrays.end() && !array_it->second.dims.empty()) {
            auto base_it = doc.field_types.arrays.find(array_it->second.base);
            if (base_it != doc.field_types.arrays.end()) {
                uint64_t hi = array_it->second.dims[0].first;
                uint64_t lo = array_it->second.dims[0].second;
                if (hi < lo)
                    std::swap(hi, lo);
                uint64_t count = hi - lo + 1;
                if (ri + count > records.size())
                    break;
                int base_lbit = 0, base_rbit = 0;
                if (!base_it->second.dims.empty()) {
                    base_lbit = static_cast<int>(base_it->second.dims[0].first);
                    base_rbit = static_cast<int>(base_it->second.dims[0].second);
                }
                for (uint64_t j = 0; j < count; ++j) {
                    uint64_t element =
                        array_it->second.kind == 0x10
                            ? (array_it->second.dims[0].first <= array_it->second.dims[0].second
                                   ? array_it->second.dims[0].first + j
                                   : array_it->second.dims[0].first - j)
                            : hi - j;
                    std::string name = member.name + "[" + std::to_string(element) + "]" + "[" +
                                       std::to_string(base_lbit) + ":" + std::to_string(base_rbit) +
                                       "]";
                    Variable var;
                    var.idcode = ids[records[ri + j]];
                    var.name = name;
                    var.path = scope.path + "." + name;
                    var.type = 4;
                    var.lbit = base_lbit;
                    var.rbit = base_rbit;
                    var.dir = member.dir;
                    var.flags = 0;
                    var.extra = member.dir << 4;
                    doc.variables.push_back(std::move(var));
                    ++doc.raw_variable_count;
                }
                ri += static_cast<size_t>(count) - 1;
                local += static_cast<int64_t>(count) - 1;
                continue;
            }
            auto struct_base = doc.field_types.structs.find(array_it->second.base);
            if (struct_base != doc.field_types.structs.end()) {
                // An array whose element type is a struct flattens to
                // repeated struct-member variables (oracle names them after
                // the member only, without an array index).  Verified on
                // riscv.fsdb's csr_pmp_cfg arrays.
                const StructType &stype = struct_base->second;
                uint64_t hi = array_it->second.dims[0].first;
                uint64_t lo = array_it->second.dims[0].second;
                if (hi < lo)
                    std::swap(hi, lo);
                uint64_t count = hi - lo + 1;
                size_t members = stype.names.size();
                if (members && count > (records.size() - ri) / members)
                    break;
                for (uint64_t e = 0; e < count; ++e) {
                    for (size_t j = 0; j < members; ++j) {
                        int child_lbit = 0, child_rbit = 0;
                        (void)type_lbit(stype.types[j], child_lbit, child_rbit);
                        std::string name = stype.names[j];
                        if (child_lbit || child_rbit)
                            name += "[" + std::to_string(child_lbit) + ":" +
                                    std::to_string(child_rbit) + "]";
                        Variable var;
                        var.idcode = ids[records[ri + e * members + j]];
                        var.name = name;
                        var.path = scope.path + "." + name;
                        var.type = 4;
                        var.lbit = child_lbit;
                        var.rbit = child_rbit;
                        var.dir = member.dir;
                        var.flags = 0;
                        var.extra = member.dir << 4;
                        doc.variables.push_back(std::move(var));
                        ++doc.raw_variable_count;
                    }
                }
                ri += static_cast<size_t>(count * members) - 1;
                local += static_cast<int64_t>(count * members) - 1;
                continue;
            }
            if (array_it->second.kind == 0x10) {
                // Unpacked array of a primitive/base type: expand one
                // variable per element.  Verified on riscv pmp_req_err[0:1].
                uint64_t first = array_it->second.dims[0].first;
                uint64_t second = array_it->second.dims[0].second;
                uint64_t count = (first >= second ? first - second : second - first) + 1;
                int base_lbit = 0, base_rbit = 0;
                if (!type_lbit(array_it->second.base, base_lbit, base_rbit))
                    continue;
                if (count > records.size() - ri)
                    break;
                for (uint64_t j = 0; j < count; ++j) {
                    uint64_t element = first <= second ? first + j : first - j;
                    std::string name = member.name + "[" + std::to_string(element) + "]";
                    if (base_lbit || base_rbit)
                        name +=
                            "[" + std::to_string(base_lbit) + ":" + std::to_string(base_rbit) + "]";
                    Variable var;
                    var.idcode = ids[records[ri + j]];
                    var.name = name;
                    var.path = scope.path + "." + name;
                    var.type = 4;
                    var.lbit = base_lbit;
                    var.rbit = base_rbit;
                    var.dir = member.dir;
                    var.flags = 0;
                    var.extra = member.dir << 4;
                    doc.variables.push_back(std::move(var));
                    ++doc.raw_variable_count;
                }
                ri += static_cast<size_t>(count) - 1;
                local += static_cast<int64_t>(count) - 1;
                continue;
            }
        }

        int lb = 0, rb = 0;
        bool is_array_range = false;
        if (member.value < 0x4f) {
            if (member.value == 8) {
                lb = 31;
                rb = 0;
            } else if (member.value == 10) {
                lb = 31;
                rb = 0;
            } else if (member.value == 18) {
                lb = 63;
                rb = 0;
            }
        } else {
            auto ait = doc.field_types.arrays.find(member.value);
            if (ait != doc.field_types.arrays.end() && !ait->second.dims.empty()) {
                lb = static_cast<int>(ait->second.dims[0].first);
                rb = static_cast<int>(ait->second.dims[0].second);
                is_array_range = true;
            } else {
                auto size_it = doc.field_types.type_sizes.find(member.value);
                if (size_it == doc.field_types.type_sizes.end())
                    continue;
                lb = static_cast<int>(size_it->second) - 1;
                rb = 0;
            }
        }
        std::string name = member.name;
        if (lb || rb || is_array_range)
            name += "[" + std::to_string(lb) + ":" + std::to_string(rb) + "]";
        Variable var;
        var.idcode = ids[r];
        var.name = name;
        var.path = scope.path + "." + name;
        var.type = member.tag == 2 ? 15 : (member.tag == 3 ? 32 : 4);
        if (member.value == 10)
            var.type = 1;
        if (member.value == 18)
            var.type = 7;
        var.lbit = lb;
        var.rbit = rb;
        var.dir = member.dir;
        var.flags = 0;
        var.extra = member.dir << 4;
        if (member.value == 19) { // riscv string data type: Verdi reports type 63 / bpb 2
            var.type = 63;
            var.extra |= 2;
        }
        doc.variables.push_back(std::move(var));
        ++doc.raw_variable_count;
    }
}

void assign_scope_records56(Document &doc, const std::vector<uint8_t> &vb,
                            const std::vector<size_t> &starts, const std::vector<uint64_t> &ids,
                            const std::vector<std::pair<uint32_t, size_t>> &offsets) {
    std::vector<std::vector<size_t>> per_scope(offsets.size());
    size_t current = 0;
    for (size_t r = 0; r < starts.size(); ++r) {
        if (starts[r] < offsets[0].first)
            continue;
        while (current + 1 < offsets.size() && offsets[current + 1].first <= starts[r])
            ++current;
        per_scope[current].push_back(r);
    }
    for (size_t k = 0; k < offsets.size(); ++k) {
        if (per_scope[k].empty())
            continue;
        expand_scope_records56(doc, doc.scopes[offsets[k].second], vb, starts, ids, per_scope[k]);
    }
}

void decode_mdf56_blockwise(Document &doc) {
    std::map<uint32_t, std::vector<std::pair<uint32_t, size_t>>> groups;
    for (size_t i = 0; i < doc.scopes.size(); ++i) {
        if (!doc.scopes[i].var_start)
            continue;
        uint32_t block_index = static_cast<uint32_t>(doc.scopes[i].var_start >> 16);
        groups[block_index].emplace_back(static_cast<uint32_t>(doc.scopes[i].var_start & 0xffff),
                                         i);
    }
    for (auto &group : groups) {
        uint32_t block_index = group.first;
        if (block_index >= doc.var_blocks.size())
            continue;
        auto &offsets = group.second;
        std::sort(offsets.begin(), offsets.end());

        std::vector<size_t> starts;
        std::vector<uint64_t> ids;
        std::vector<uint8_t> vb =
            best_sparse_candidate(var_block_bytes(doc, block_index), starts, ids);
        if (vb.empty())
            continue;

        // A record can begin near the end of block i and have its id bytes
        // spill into block i+1.  Append one next block, rescan, and retain
        // only records whose start belongs to block i.
        if (block_index + 1 < doc.var_blocks.size()) {
            std::vector<size_t> next_starts;
            std::vector<uint64_t> next_ids;
            std::vector<uint8_t> next =
                best_sparse_candidate(var_block_bytes(doc, block_index + 1), next_starts, next_ids);
            if (!next.empty()) {
                size_t original_size = vb.size();
                vb.insert(vb.end(), next.begin(), next.end());
                std::vector<size_t> all_starts;
                std::vector<uint64_t> all_ids;
                if (scan_sparse_d5(vb, all_starts, all_ids)) {
                    starts.clear();
                    ids.clear();
                    for (size_t i = 0; i < all_starts.size(); ++i) {
                        if (all_starts[i] < original_size) {
                            starts.push_back(all_starts[i]);
                            ids.push_back(all_ids[i]);
                        }
                    }
                }
            }
        }
        assign_scope_records56(doc, vb, starts, ids, offsets);
    }
}

void decode_mdf60_assertion_variables(Document &doc);

void decode_mdf60_global(Document &doc) {
    const size_t block_count = doc.var_blocks.size();
    std::vector<uint64_t> cumulative(block_count + 1, 0);
    std::vector<uint8_t> global_bytes;
    for (size_t i = 0; i < block_count; ++i) {
        std::vector<size_t> starts;
        std::vector<uint64_t> ids;
        std::vector<uint8_t> block = best_sparse_candidate(var_block_bytes(doc, i), starts, ids);
        if (!block.empty())
            global_bytes.insert(global_bytes.end(), block.begin(), block.end());
        cumulative[i + 1] = global_bytes.size();
    }

    std::vector<size_t> starts;
    std::vector<uint64_t> ids;
    scan_sparse_d5(global_bytes, starts, ids);

    std::vector<std::pair<uint32_t, size_t>> offsets;
    for (size_t i = 0; i < doc.scopes.size(); ++i) {
        if (!doc.scopes[i].var_start)
            continue;
        uint32_t block_index = static_cast<uint32_t>(doc.scopes[i].var_start >> 16);
        if (block_index < block_count)
            offsets.emplace_back(
                static_cast<uint32_t>(cumulative[block_index] + (doc.scopes[i].var_start & 0xffff)),
                i);
    }
    std::sort(offsets.begin(), offsets.end());
    if (!offsets.empty())
        assign_scope_records56(doc, global_bytes, starts, ids, offsets);

    // Some 6.0 files end with a classic (non-d5) attribute block whose token
    // 0xd8 records do not participate in the d5 stream.  A minimal decoder is
    // sufficient for these fixed-width attribute variables.
    for (const Scope &scope : doc.scopes) {
        if (!scope.var_start)
            continue;
        uint32_t block_index = static_cast<uint32_t>(scope.var_start >> 16);
        if (block_index >= block_count)
            continue;
        std::vector<uint8_t> compressed = var_block_bytes(doc, block_index);
        auto candidates = decompressor().candidates(compressed);
        const std::vector<uint8_t> *block = nullptr;
        for (auto &candidate : candidates)
            if (!candidate.empty() && candidate[0] == 0xd8) {
                block = &candidate;
                break;
            }
        if (!block)
            continue;

        size_t p = static_cast<size_t>(scope.var_start & 0xffff);
        uint64_t previous_id = 0;
        while (p < block->size() && (*block)[p] != 0xff) {
            if ((*block)[p] != 0xd8) {
                ++p;
                continue;
            }
            ++p;
            size_t zero = p;
            while (zero < block->size() && (*block)[zero])
                ++zero;
            if (zero >= block->size())
                break;
            std::string name(reinterpret_cast<const char *>(&(*block)[p]), zero - p);
            p = zero + 1;
            if (p >= block->size())
                break;
            uint8_t flags = (*block)[p++];
            uint64_t id = 0;
            if ((flags & 0x30) == 0x10 && p + 2 <= block->size()) {
                id = static_cast<uint16_t>((*block)[p] | ((*block)[p + 1] << 8));
                p += 2;
            } else {
                id = previous_id + 1;
            }
            while (p < block->size() && (*block)[p] != 0xd8 && (*block)[p] != 0xff)
                ++p;
            if (!id)
                continue;
            previous_id = id;
            std::string full_name = name + "[63:0]";
            Variable var;
            var.idcode = id;
            var.name = full_name;
            var.path = scope.path + "." + full_name;
            var.type = 7;
            var.lbit = 63;
            var.rbit = 0;
            var.dir = 0;
            var.flags = 0;
            var.extra = 0;
            doc.variables.push_back(std::move(var));
            ++doc.raw_variable_count;
        }
    }
    decode_mdf60_assertion_variables(doc);
}

// 6.0 files can append a second var block of 0x3e (type 62) assertion
// variables.  Each section is addressed by scope var_start in high-word block
// index 1 and is 0xff-terminated.  Records use the classic variable header
// (lbit/rbit/idcode/extra) followed by six reserved bytes.  Verified on
// riscv.fsdb's 36 assertion variables.
void decode_mdf60_assertion_variables(Document &doc) {
    for (size_t block_index = 1; block_index < doc.var_blocks.size(); ++block_index) {
        std::vector<std::pair<size_t, const Scope *>> targets;
        for (const Scope &scope : doc.scopes) {
            if ((scope.var_start >> 16) != block_index)
                continue;
            targets.emplace_back(static_cast<size_t>(scope.var_start & 0xffff), &scope);
        }
        if (targets.empty())
            continue;
        std::sort(targets.begin(), targets.end(),
                  [](auto &a, auto &b) { return a.first < b.first; });

        for (auto &candidate :
             decompressor().candidates(var_block_bytes(doc, static_cast<uint32_t>(block_index)))) {
            std::vector<Variable> decoded;
            bool valid = true;
            for (size_t i = 0; i < targets.size(); ++i) {
                size_t start = targets[i].first;
                size_t limit = i + 1 < targets.size() ? targets[i + 1].first : candidate.size();
                if (start >= candidate.size() || limit > candidate.size() || start >= limit) {
                    valid = false;
                    break;
                }
                try {
                    Cursor c(candidate, start);
                    for (;;) {
                        if (c.p >= limit) {
                            valid = false;
                            break;
                        }
                        size_t record_start = c.p;
                        uint8_t t = c.u8();
                        if (t == 0xff) {
                            if (c.p != limit)
                                valid = false;
                            break;
                        }
                        if (t != 0x3e || c.p >= limit) {
                            valid = false;
                            break;
                        }
                        Variable v = read_variable_header(c, t);
                        for (int k = 0; k < 6; ++k)
                            (void)c.u8();
                        if (c.p > limit) {
                            valid = false;
                            break;
                        }
                        v.path = targets[i].second->path + "." + v.name;
                        decoded.push_back(std::move(v));
                        (void)record_start;
                    }
                } catch (const Error &) {
                    valid = false;
                }
                if (!valid)
                    break;
            }
            if (!valid)
                continue;
            for (Variable &var : decoded) {
                ++doc.raw_variable_count;
                doc.variables.push_back(std::move(var));
            }
            return;
        }
    }
}

// Entry point used by Document.  5.4 uses the dense walker; 5.6 from 5.6
// onward uses the sparse scanner.  6.x conceptually changes the per-block
// offsets into offsets into one concatenated stream.
void decode_mdf_variables(Document &doc) {
    if (doc.field_types.arrays.empty() || doc.field_types.fields.empty())
        return;
    const int major = doc.info.major;
    const int minor = doc.info.minor;
    if (major < 5 || (major == 5 && minor < 4))
        return;
    if (major == 5 && minor <= 5) {
        decode_mdf54_variables(doc);
        return;
    }
    if (major > 5 || (major == 5 && minor >= 6)) {
        if (major >= 6)
            decode_mdf60_global(doc);
        else
            decode_mdf56_blockwise(doc);
    }
}

} // namespace openfsdb::detail
