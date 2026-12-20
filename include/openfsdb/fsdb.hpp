// OpenFSDB - an independent, read-only FSDB metadata and value-change reader.
//
// This public interface is intentionally small: open a file, inspect the
// file header/short scope/variable metadata, and optionally decode value
// changes.  No Synopsys headers or libraries are required.
#ifndef OPENFSDB_FSDB_HPP
#define OPENFSDB_FSDB_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace openfsdb {

// All parser failures are reported as this exception type.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct FileInfo {
    std::string version;        // e.g. "6.0"
    int major = 0;
    int minor = 0;
    uint32_t file_type = 0;

    std::string scope_separator;
    std::string scale;
    std::string simulation_date;
    std::string simulator_version;

    uint32_t declared_tree_blocks = 0;
    uint32_t declared_var_blocks = 0;
    uint32_t declared_var_records = 0;
    uint32_t max_idcode = 0;
};

struct Scope {
    std::string path;
    std::string name;
    std::string module;
    uint64_t var_start = 0;     // encoded var_start_log_uoff
    uint32_t token = 0;         // tree token that introduced this scope
    uint32_t field_id = 0;      // MDF field descriptor id (0 for classic scopes)
};

struct Variable {
    uint64_t idcode = 0;
    std::string name;
    std::string path;
    int type = 0;
    int lbit = 0;
    int rbit = 0;
    int dtid = 0;
    int dir = 0;
    uint8_t flags = 0;
    int extra = -1;              // packed attribute byte, -1 when absent
};

struct ValueChange {
    uint64_t tick = 0;
    uint64_t sequence = 0;
    std::vector<uint8_t> bytes;  // normalized value bytes (see docs/FORMAT.md)
};

// Read-only view of one FSDB file.  Constructing a File loads the container
// header and all scope/variable metadata.  Value changes are decoded lazily.
class File {
public:
    explicit File(const std::string& path);

    // Convenience entry point for callers that already have the whole file.
    static File from_bytes(std::vector<uint8_t> bytes);

    ~File();
    File(File&&) noexcept;
    File& operator=(File&&) noexcept;
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    const FileInfo& info() const noexcept;
    const std::vector<Scope>& scopes() const noexcept;
    const std::vector<Variable>& variables() const noexcept;
    std::size_t tree_block_count() const noexcept;

    // Decode value changes into idcode -> ordered events.  Repeated calls are
    // cheap.  Throws Error for layouts whose value stream is not supported.
    const std::map<uint64_t, std::vector<ValueChange>>& value_changes();

private:
    struct Impl;
    explicit File(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace openfsdb

#endif  // OPENFSDB_FSDB_HPP
