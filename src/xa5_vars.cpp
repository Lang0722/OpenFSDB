#include "xa5_vars.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "classic_vars.hpp"
#include "codec.hpp"
#include "decompression.hpp"

namespace openfsdb::detail {
namespace {

// XA 5.0's variable block is one flat sequence of 0xff-terminated sections,
// ordered by a postorder walk of the scope tree.  Build that walk from the
// preorder scope list using the scope paths.
std::vector<int> make_postorder(const std::vector<Scope> &scopes) {
    const size_t n = scopes.size();
    std::vector<std::vector<int>> children(n);
    std::vector<int> roots;
    std::vector<int> stack;

    for (size_t i = 0; i < n; ++i) {
        const std::string &path = scopes[i].path;
        while (!stack.empty()) {
            const std::string &parent = scopes[stack.back()].path;
            if (path.size() > parent.size() && path.compare(0, parent.size(), parent) == 0 &&
                path[parent.size()] == '.')
                break;
            stack.pop_back();
        }
        if (stack.empty())
            roots.push_back(static_cast<int>(i));
        else
            children[stack.back()].push_back(static_cast<int>(i));
        stack.push_back(static_cast<int>(i));
    }

    std::vector<int> postorder;
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
        std::vector<int> pending{*it};
        std::vector<size_t> next_child{0};
        while (!pending.empty()) {
            int node = pending.back();
            if (next_child.back() < children[node].size()) {
                int child = children[node][next_child.back()++];
                pending.push_back(child);
                next_child.push_back(0);
            } else {
                postorder.push_back(node);
                pending.pop_back();
                next_child.pop_back();
            }
        }
    }
    return postorder;
}

} // namespace

void decode_xa5_variables(Document &doc) {
    if (doc.var_blocks.empty() || doc.scopes.empty())
        return;
    const size_t n = doc.scopes.size();
    const std::vector<int> postorder = make_postorder(doc.scopes);
    if (postorder.size() != n)
        return;

    const Block &var_block = doc.var_blocks[0];
    std::vector<uint8_t> compressed(doc.data.begin() + var_block.offset,
                                    doc.data.begin() + var_block.offset + var_block.length);
    for (auto &candidate : decompressor().candidates(compressed)) {
        if (candidate.size() < 2)
            continue;

        std::vector<std::vector<Variable>> sections;
        size_t pos = 1;
        bool valid = true;
        while (pos < candidate.size()) {
            try {
                VariableSection section = parse_classic_section(candidate, pos);
                if (section.end <= pos) {
                    valid = false;
                    break;
                }
                if (section.variables.empty() && section.end == candidate.size())
                    break;
                sections.push_back(std::move(section.variables));
                pos = section.end;
            } catch (const Error &) {
                valid = false;
                break;
            }
            if (sections.size() > n + 2) {
                valid = false;
                break;
            }
        }
        if (!valid || sections.size() != n)
            continue;
        size_t total = 0;
        for (const auto &section : sections)
            total += section.size();
        if (total != doc.info.declared_var_records)
            continue;

        doc.variables.clear();
        doc.raw_variable_count = 0;
        for (size_t k = 0; k < n; ++k) {
            const Scope &scope = doc.scopes[postorder[k]];
            for (Variable var : sections[k]) {
                var.path = (scope.path.find('.') == std::string::npos)
                               ? var.name
                               : (scope.path + "." + var.name);
                doc.variables.push_back(std::move(var));
                ++doc.raw_variable_count;
            }
        }
        return;
    }
}

} // namespace openfsdb::detail
