#include <cstdint>
#include <vector>

#include "openfsdb/fsdb.hpp"

int main() {
    bool rejected_magic = false;
    try {
        auto file = openfsdb::File::from_bytes(std::vector<uint8_t>(0x2000, 0));
        (void)file;
    } catch (const openfsdb::Error &) {
        rejected_magic = true;
    }
    if (!rejected_magic)
        return 1;

    bool rejected_missing = false;
    try {
        openfsdb::File missing("/definitely/not/an/fsdb/file.fsdb");
        (void)missing;
    } catch (const openfsdb::Error &) {
        rejected_missing = true;
    }
    return rejected_missing ? 0 : 2;
}
