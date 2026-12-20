#include "openfsdb/fsdb.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::string json_escape(const std::string &s) {
    std::string out;
    for (unsigned char ch : s) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20 || ch >= 0x7f) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                out += buffer;
            } else {
                out += static_cast<char>(ch);
            }
        }
    }
    return out;
}

void print_metadata(const openfsdb::File &file) {
    const openfsdb::FileInfo &info = file.info();
    std::cout << "{\"record\":\"file_info\",\"version\":\"" << info.version
              << "\",\"file_type\":" << info.file_type << ",\"scope_separator\":\""
              << json_escape(info.scope_separator) << "\",\"scale\":\"" << json_escape(info.scale)
              << "\",\"sim_date\":\"" << json_escape(info.simulation_date)
              << "\",\"sim_version\":\"" << json_escape(info.simulator_version)
              << "\",\"total_tree_count\":" << file.tree_block_count()
              << ",\"total_var_count\":" << info.declared_var_records
              << ",\"parsed_var_records\":" << file.variables().size()
              << ",\"max_var_idcode\":" << info.max_idcode << "}\n";
    for (const openfsdb::Scope &scope : file.scopes()) {
        std::cout << "{\"record\":\"scope\",\"name\":\"" << json_escape(scope.name)
                  << "\",\"path\":\"" << json_escape(scope.path) << "\",\"module\":\""
                  << json_escape(scope.module) << "\",\"token\":" << scope.token
                  << ",\"var_start_log_uoff\":" << scope.var_start << "}\n";
    }
    for (const openfsdb::Variable &var : file.variables()) {
        std::cout << "{\"record\":\"var\",\"idcode\":" << var.idcode << ",\"name\":\""
                  << json_escape(var.name) << "\",\"path\":\"" << json_escape(var.path) << "\""
                  << ",\"lbit\":" << var.lbit << ",\"rbit\":" << var.rbit
                  << ",\"dtid\":" << var.dtid << ",\"type\":" << var.type
                  << ",\"flags\":" << static_cast<unsigned>(var.flags);
        if (var.extra >= 0)
            std::cout << ",\"extra\":" << var.extra;
        std::cout << "}\n";
    }
}

std::string hex_bytes(const std::vector<uint8_t> &bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t c : bytes) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

void print_values(openfsdb::File &file, uint64_t limit) {
    std::map<uint64_t, int> type;
    std::map<uint64_t, int> width;
    std::map<uint64_t, int> bpb;
    for (const openfsdb::Variable &var : file.variables()) {
        if (!type.count(var.idcode)) {
            type[var.idcode] = var.type;
            width[var.idcode] = var.lbit - var.rbit + 1;
            bpb[var.idcode] = var.extra >= 0 ? (var.extra & 0xf) : 0;
        }
    }

    uint64_t count = 0;
    for (const auto &entry : file.value_changes()) {
        for (const openfsdb::ValueChange &event : entry.second) {
            if (count >= limit)
                return;
            std::cout << "{\"record\":\"vc\",\"idcode\":" << entry.first
                      << ",\"tick\":" << event.tick << ",\"seq\":" << event.sequence
                      << ",\"width\":" << width[entry.first] << ",\"bpb\":" << bpb[entry.first]
                      << ",\"type\":" << type[entry.first] << ",\"vc_dt\":0,\"bytes\":\""
                      << hex_bytes(event.bytes) << "\"}\n";
            ++count;
        }
    }
}

void usage(const char *argv0) {
    std::fprintf(stderr,
                 "usage: %s [--meta] [--stats] [--values] [--limit N] FILE.fsdb\n"
                 "  --meta   print scope and variable metadata as JSON lines (default)\n"
                 "  --stats  print a one-line count summary\n"
                 "  --values decode digital value changes (verified FSDB 5.3 and 6.1 layouts)\n"
                 "  --limit N stop after N value-change records\n",
                 argv0);
}

} // namespace

int main(int argc, char **argv) {
    try {
        const char *path = nullptr;
        bool meta = false, stats = false, want_values = false;
        uint64_t limit = UINT64_MAX;
        for (int i = 1; i < argc; ++i) {
            if (!std::strcmp(argv[i], "--meta"))
                meta = true;
            else if (!std::strcmp(argv[i], "--stats"))
                stats = true;
            else if (!std::strcmp(argv[i], "--values"))
                want_values = true;
            else if (!std::strcmp(argv[i], "--limit") && i + 1 < argc)
                limit = strtoull(argv[++i], nullptr, 0);
            else
                path = argv[i];
        }
        if (!path) {
            usage(argv[0]);
            return 2;
        }

        openfsdb::File file(path);
        if (file.variables().size() != file.info().declared_var_records) {
            std::fprintf(stderr,
                         "fsdbdump: note: parsed %zu of %u declared variable records; "
                         "this file uses a variable record kind not handled by this build\n",
                         file.variables().size(), file.info().declared_var_records);
        }
        if (stats) {
            std::unordered_map<uint64_t, int> unique;
            for (const openfsdb::Variable &var : file.variables())
                unique[var.idcode] = 1;
            std::printf("file=%s version=%s file_type=%d trees=%zu scopes=%zu "
                        "var_records=%zu unique_ids=%zu\n",
                        path, file.info().version.c_str(), file.info().file_type,
                        file.tree_block_count(), file.scopes().size(), file.variables().size(),
                        unique.size());
        }
        if (want_values) {
            (void)file.value_changes();
            if (meta)
                print_metadata(file);
            print_values(file, limit);
        } else if (meta || !stats) {
            print_metadata(file);
        }
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "fsdbdump: error: %s\n", e.what());
        return 1;
    }
}
