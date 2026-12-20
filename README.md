# OpenFSDB

**OpenFSDB** is an independent, read-only C++17 reader for Synopsys FSDB
waveform files.  It does not load or link `libnffr.so`, `libnsys.so`, or any
Synopsys SDK.  It reads the container and stores directly from the file,
using only zlib and the generic LZO codec (loaded at run time with `dlopen`).

The project has two users in mind:

* applications that need scope/variable metadata or value changes without a
  Verdi license — link `libopenfsdb`;
* people inspecting a file from the command line — use the small
  `fsdbdump` JSON-lines tool.

```
https://github.com/Lang0722/OpenFSDB
```

## Build

Requirements: a C++17 compiler, CMake ≥ 3.16, zlib development headers, and
the liblzo2 shared library at run time (for example `apt install zlib1g-dev
liblzo2-2`).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

The public header is `include/openfsdb/fsdb.hpp`; the built library is
`build/libopenfsdb.a` and the CLI is `build/fsdbdump`.

## Library in 20 lines

```cpp
#include <openfsdb/fsdb.hpp>

openfsdb::File file("design.fsdb");          // reads metadata eagerly
for (const openfsdb::Scope& scope : file.scopes())
    std::cout << scope.path << '\n';

for (const openfsdb::Variable& var : file.variables())
    std::cout << var.idcode << ' ' << var.path << '\n';

// Value changes are decoded lazily.  The map is keyed by variable idcode
// and preserves the event order within each variable.
for (const auto& [idcode, events] : file.value_changes()) {
    for (const openfsdb::ValueChange& event : events) {
        std::cout << idcode << ' ' << event.tick << ' ' << event.bytes.size() << '\n';
    }
}
```

All parser failures throw `openfsdb::Error` (a `std::runtime_error`).  The
library never calls `exit()` and has no global parser state other than the
one-time LZO loader.  `File::from_bytes(std::vector<uint8_t>)` is the same
API for callers that already hold the file in memory.

### What the public types mean

* `FileInfo` — version, file type, scale/scope separator, simulator strings,
  and header-declared counts.  `declared_*` values are the file's claims;
  compare `variables().size()` with `declared_var_records` to see whether a
  layout was fully decoded.
* `Scope` — flattened scope path, leaf name, optional module string, and the
  first-variable offset (`var_start`) when the file records one.
* `Variable` — public metadata: idcode, name/path, type/lbit/rbit/dtid,
  direction, and the raw packed `flags`/`extra` attribute bytes.  See
  [docs/FORMAT.md](docs/FORMAT.md) for the bit-level meaning.
* `ValueChange` — a normalized value event.  `bytes` has one byte per signal
  bit (0/1 = known zero/one, 2/3 = unknown/X with a one/zero value), not the
  raw storage endianness.  `--values` exposes the same structure as JSONL.

## CLI

```bash
build/fsdbdump --stats  file.fsdb
build/fsdbdump --meta   file.fsdb       # default: file_info/scope/var JSONL
build/fsdbdump --values file.fsdb       # vc JSONL
build/fsdbdump --values --limit 20 file.fsdb
```

`--stats` prints one count line.  `--meta` prints the file info, every scope
and every variable.  `--values` prints `record:"vc"` lines with
`idcode,tick,seq,width,bpb,type,vc_dt,bytes` (hex).  The JSON-lines schema
is intentionally identical to the original `fsdbdump` output so existing
diffs/verification scripts keep working.  A `note:` on stderr means the
decoded variable count is lower than the header's declared count.

## Repository map

```
include/openfsdb/fsdb.hpp   public API (only header applications need)
src/document.cpp             container header, block-layout recovery, orchestration
src/document.hpp             internal in-memory Document model
src/codec.hpp                bounds-checked little-endian cursor/readers
src/decompression.cpp        LZO (dlopen) / zlib candidate expansion
src/field_types.cpp          5.4+ MDF field-type block (fields/arrays/enums)
src/tree_reader.cpp          scope-tree tokens
src/classic_vars.cpp         0xff-terminated classic variable sections
src/mdf_vars.cpp              5.4 dense d5 and 5.6/6.0 sparse/global d5 records
src/xa5_vars.cpp              XA 5.0 postorder variable sections
src/value_reader.cpp          NavDB value descriptors and VC streams
src/cli/fsdbdump.cpp          JSON-lines CLI
tests/                        smoke test + optional sample verification script
docs/FORMAT.md                what is known about the format and why the code
                              is shaped this way
docs/VERIFICATION.md          exact oracle comparisons measured in this tree
```

## Verified coverage

The current implementation was checked against a throw-away FsdbReader oracle
on Verdi V-2023.12-SP2 samples (the oracle is not part of OpenFSDB).  Exact
metadata comparisons cover `idcode, name, path, lbit, rbit, type` and, where
noted, `dir`/`dtid`; see [docs/VERIFICATION.md](docs/VERIFICATION.md) for the
full record.

| FSDB | sample | metadata | `--values` |
|---|---|---|---|
| 5.1 | `gate.fsdb` / `behav.fsdb` / `mixed.fsdb` | exact | exact (50,788 / 1,831 / 16,916 events) |
| 5.3 | `rtl.fsdb` | exact | exact (7,998 events) |
| 5.3 | `multi_core/design.fsdb` | 38 vars exact | not validated |
| 5.0 | nCompare Gold `pat101` / `pat102` | 127 vars exact each | not validated |
| 5.1 type7 | `PLI_memory/eg.fsdb` | 24 vars exact | exact (13,946 events) |
| 6.1 | generated `test1.fsdb` | exact | exact (25 events) |
| 5.8 type 1 | HSPICE `analog.fsdb` | 0 scopes, 6 vars exact | exact (690 events) |
| 5.4 | `FSDB_Writer_Model/.../fsdbw.fsdb` | 5 event vars exact vs `fsdbdebug -tree` | not validated |
| 5.8 digital | `multiProtocol/novas.fsdb` | 250 scopes, 1,094 event vars exact vs `fsdbdebug -tree` | not validated |
| 5.8, type0 | `VIA/demo/waveform/modport.fsdb` | 12 scopes, 24 vars exact vs FsdbReader oracle | not validated |
| 6.0 | `waveform_extract/riscv.fsdb` | 155 scopes, 1,410 vars match oracle except 97 enum `dtid`s | not validated |
| 6.0 type7 | `IDX/IP_Debug/minsoc/sim/soc.fsdb` | 165 scopes, all 4,349 oracle vars; 56 enum dtid + 1 aliased idcode differ | not validated |
| 5.8 digital | `multiDb` 5.8 samples (`directed_test`, `random_wr_rd`, `random_fulline`, `reorder_wr_rd`) | 4/4 exact vs `fsdbdebug -tree` (scopes 32/33/300/33; vars 625/625/1109/625) | not validated |

| 4.3 | ModelSim `sample.fsdb`, `fulldump.fsdb` | exact | not validated |
| 4.2 BE | four nCompare samples | exact | not validated |
| 2.3 | `transaction/ahb32.bus.fsdb` | 4 vars / 3 scopes exact | not validated |
| 5.0 type 1 | XA `xa.fsdb` | 495 vars exact | not validated |
| 5.4 | `ace_latency_throughput.fsdb` | 19,253 vars exact | not validated |
| 5.6 | `cpu.fsdb` | 1,123 vars exact | not validated |
| 6.0 | `soc_ip_boundary.fsdb` | 36 vars exact | partial: 33/36 ids exact (2,054,771/2,054,836); derived aliases pending |
| 6.0 | `test3.fsdb` | 123,623 vars exact | not validated |

## Known limits — please read before relying on a result

The following are real remaining limitations, not bugs disguised as
features.  OpenFSDB is a whitelist reader for the layouts listed above;
it throws rather than silently returning made-up metadata.

* **5.8 digital MDF** (`share/verdi_perf/.../multiProtocol/novas.fsdb`):
  metadata is now exact (250 scopes, 1,094 event variables; see
  `docs/VERIFICATION.md`), but its value-change decoding has not been
  validated.  Event-variable stream-extra lists with a non-zero dense field
  count are explicitly unsupported.
* **Value-change decoding for 5.4/5.6/6.0 MDF layouts** is not verified.
  The NavDB path that is implemented was validated on 5.1/5.3/5.8-type1/6.1
  digital and mixed files.
* Legacy FSDB 4.3, big-endian 4.2 and 2.3 are now supported and in the
  manifest (ModelSim `sample.fsdb`, `fulldump.fsdb`, four nCompare 4.2
  files, `ahb32.bus.fsdb`).  All 51 distinct bundled FSDB samples now parse
  `--stats`.
* Older/non-Verilog variable containers outside the tested matrix, and
  files produced by unknown writer versions, may stop with an unsupported
  token error.  The CLI's `note:` reports partial metadata coverage.

`docs/FORMAT.md` records the token-level facts and invariants so a future
maintainer can extend these paths without re-discovering the layout.
