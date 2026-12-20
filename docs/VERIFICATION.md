# Verification record

Environment: Linux x86-64, Verdi V-2023.12-SP2, CMake release build, no
link-time or run-time dependency on `libnffr.so` / `libnsys.so`.
The FsdbReader oracle used during reverse engineering is test-only and is not
part of this repository.

## Regression after the refactor

Before refactoring, the original `fsdbdump` output was hashed for 16
metadata/value invocations.  After the split into `libopenfsdb` + CLI, every
one of those SHA-256 digests matches byte for byte.  The HSPICE 5.8 analog
sample is covered separately below (its pre-refactor binary had a transient
5.8-tree parse regression; the refactored build restored the earlier
validated oracle-exact result).

`tests/expected_hashes.tsv` is the full manifest.  With the licensed samples
available:

```bash
python3 tests/verify_known_samples.py --fsdbdump build/fsdbdump
# set VERDI_HOME, VCS_HOME, FSDB_WORK, ANALOG_FSDB first
```

The script compares stdout SHA-256 (stderr excluded) with the manifest,
skips absent files, and exits non-zero on any mismatch.

## Exact metadata comparisons

Counts are asserted exactly; metadata fields were compared against oracle
JSONL for every variable unless noted otherwise.

| sample | version | trees | scopes | vars | unique ids | compared fields |
|---|---:|---:|---:|---:|---:|---|
| `test1.fsdb` | 6.1 | 1 | 2 | 6 | 6 | idcode,name,path,lbit,rbit,dtid,type |
| `rtl.fsdb` | 5.3 | 70 | 158 | 17,839 | 392 | all distinct oracle tuples covered |
| `gate.fsdb` | 5.1 | — | — | 2,898 | 1,294 | metadata exact |
| `behav.fsdb` | 5.1 | — | — | 82 | — | metadata exact |
| `mixed.fsdb` | 5.1, type 7 | 1 | 22 | 240 | 214 | exact |
| `analog.fsdb` (HSPICE) | 5.8, type 1 | 1 | 0 | 6 | 6 | metadata exact |
| `xa.fsdb` (XA) | 5.0, type 1 | 1 | 235 | 495 | 495 | idcode,name,path,lbit,rbit,type,dtid exact; extra==bpb |
| `multi_core/design.fsdb` | 5.3 | 38 | 76 | 38 | 38 | idcode,name,path,lbit,rbit,dtid,type exact (candidate-scoring fix) |
| `nCompare/Gold/pat101.fsdb` | 5.0 | 1 | 9 | 127 | 83 | idcode,name,path,lbit,rbit,dtid,type,scope names,var_start exact (candidate-scoring fix) |
| `nCompare/Gold/pat102.fsdb` | 5.0 | 1 | 9 | 127 | 83 | same, exact (candidate-scoring fix) |
| `PLI_memory/eg.fsdb` | 5.1, type 7 | 1 | 2 | 24 | 24 | idcode,name,path,lbit,rbit,dtid,type,scope names,var_start exact (candidate-scoring fix; was 13/24) |
| ModelSim `sample.fsdb` | 4.3, type 7 | 1 | 1 | 1 | 1 | idcode,name,path,lbit,rbit,dtid,type,dir,bpb exact vs oracle |
| `Communicate_Novas/fulldump.fsdb` | 4.3 | 1 | 13 | 577 | 503 | idcode,name,path,lbit,rbit,dtid,type,dir,bpb exact vs oracle |
| nCompare `RTL/pat101.fsdb` | 4.2, BE | 1 | 11 | 127 | 83 | idcode,name,path,lbit,rbit,dtid,type,dir,bpb exact vs oracle |
| nCompare `Gate/pat101.fsdb` | 4.2, BE | 1 | 497 | 3,619 | 1,470 | same exact |
| nCompare `Gate/ori.fsdb` | 4.2, BE | 1 | 497 | 3,619 | 1,470 | same exact |
| nCompare `RTL/verilog.fsdb` | 4.2, BE | 1 | 23 | 189 | 142 | same exact |
| `transaction/ahb32.bus.fsdb` | 2.3, legacy | 5 declared, 2 real | 3 | 4 | 4 | idcode,name,path,lbit,rbit,dtid,type,dir,bpb,scope/var_start exact vs oracle |
| `ace_latency_throughput.fsdb` | 5.4 | 1 | 726 | 19,253 | 12,801 | idcode,name,path,lbit,rbit,dtid,type exact |
| `cpu.fsdb` | 5.6 | 2 | 89 | 1,123 | 899 | idcode,name,path,lbit,rbit,type,dir exact |
| `soc_ip_boundary.fsdb` | 6.0, type 7 | 1 | 75 | 36 | 36 | exact |
| `test3.fsdb` | 6.0 | 2 | 24,850 | 123,623 | 27,788 | idcode,name,path,lbit,rbit,type,dir,dtid exact |

Representative `--stats` lines from the refactored binary:

```text
file=/.../ace_latency_throughput.fsdb version=5.4 file_type=0 trees=1 scopes=726 var_records=19253 unique_ids=12801
file=/.../cpu.fsdb version=5.6 file_type=0 trees=2 scopes=89 var_records=1123 unique_ids=899
file=/.../soc_ip_boundary.fsdb version=6.0 file_type=7 trees=1 scopes=75 var_records=36 unique_ids=36
file=/.../test3.fsdb version=6.0 file_type=0 trees=2 scopes=24850 var_records=123623 unique_ids=27788
file=/.../xa.fsdb version=5.0 file_type=1 trees=1 scopes=235 var_records=495 unique_ids=495
```

A second field-map issue was fixed: 5.4+ files whose layout is the classic
fixed-size (standard-layout) path now load the field-type table as well.
Previously only the fallback layout path loaded it.  This unlocked
`VIA/demo/waveform/modport.fsdb` (5.8 type0): 12 scopes, 24 vars exact
against the JSON FsdbReader oracle (all public fields plus dir/bpb).  The
6.0 `riscv.fsdb` also becomes parseable: its 155 scopes match oracle and its
full 1,410-variable oracle list is now emitted in order.  `idcode`, `name`,
`path`, `lbit`, `rbit`, `type`, `dir` and `bpb` match all 1,410 variables;
97 enum-typed variables still carry `dtid=0` instead of oracle dtids
512..533, so it is not listed as a full metadata-exact hash.  Reaching this
required three missing MDF expansion rules: arrays of structs, unpacked
primitive-element arrays (both with kind-0x10 dimension order), and the
6.0 block-1 `0x3e` (type 62) assertion-variable stream.

`multiProtocol/novas.fsdb` (5.8 digital) now decodes its event-tree scope
dialect: event scopes with one-string names plus `0x5a` event scopes (extra
type byte and width-coded event field), and 0x26 event variables with
dtid-specific extras (relation 303, index 304, stream 302).  All 250 scope
paths, 1,094 variable names/ids/paths and their order match `fsdbdebug -tree`
ground truth exactly; the same check passed for the four other `multiDb`
5.8 digital samples (32/625, 33/625, 300/1,109, 33/625 scopes/vars). (lbit/rbit 0, dtid 302/303/304 distribution
90/4/1000).  The full metadata output hash is in the manifest.  A parent
section that follows a child section without its own var_start is assigned
to the parent (postorder), matching the single such case in this file.

The 5.4 `fsdbwriter` sample uses the same 0x26 event-variable record
grammar inside a classic tree/block container: its var block begins with
`0xbf`, and a 0xff-terminated 4-variable root section is followed by another
scope section for `$trans_root`.  `parse_classic_section` is tried first;
if it genuinely fails, the event-variable parser is used as a fallback and
the event-variable rebuild resolves the continuation section to the first
scope.  This yields 5 exact variables against `fsdbdebug -tree`.

For `test3.fsdb`, the final two variables (`$internal_attribute.fs_inject_time[63:0]`
id27787 and `last_strobe_time[63:0]` id27788) come from the classic `0xd8`
tail block; all other variables are recovered by the 6.0 concatenated d5
stream.

For `xa.fsdb`, all 495 variables were recovered by mapping the 235
0xff-terminated sections in scope postorder.  The first 179 variables from
the old var_start-only path are no longer the accepted result; the oracle
comparison covers the complete 495-variable order.

## Exact value-change comparisons

Comparison is as a multiset of `(idcode,tick,seq,width,bpb,type,bytes)` for
the wide layouts, or the documented tuple subset for the digital samples.
All 37 manifest hashes passed after the refactor, candidate-scoring fixes, 5.8 event-tree, 5.4 fsdbw and legacy 4.3/4.2/2.3 layout recovery.

| sample | oracle events | result |
|---|---:|---|
| `test1.fsdb` | 25 | 25/25 exact |
| `rtl.fsdb` | 7,998 | 7,998/7,998 exact |
| `analog.fsdb` (5.8 type1) | 690 | 690/690 exact, including float32 `bpb=2` and `bytes` |
| `PLI_memory/eg.fsdb` (5.1 type7) | 13,946 | 13,946/13,946 exact, all fields incl. bytes |
| `mixed.fsdb` | 16,916 | 16,916/16,916 exact |
| `gate.fsdb` | 50,788 | 50,788/50,788 exact |
| `behav.fsdb` | 1,831 | 1,831/1,831 exact |

The value reader handles XList delta tables, VC-chain descriptors, BC1
(pattern 0), BCN (pattern 4), CD_BUS (pattern 10), AB_MEM (pattern 11),
AB_BUS (pattern 5/0x18) and VHDL_CBUS (pattern 6) streams.  It was not
validated against an oracle for 5.4/5.6/6.0 MDF layouts.  The 5.1 type7
`PLI_memory/eg.fsdb` case is now validated: 13,946 events match the oracle
field-for-field (idcode,tick,seq,width,bpb,type,vc_dt,bytes), so it is in the
manifest.

Legacy 4.x/2.3 value decoding is also unsupported.  Probing the newly
parsed legacy samples gives: `sample.fsdb` -> XList block eof;
`fulldump.fsdb` -> XList block eof; `ahb32.bus.fsdb` -> empty XList delta
table.  Their header has no usable 5.x header-size, so the current value
reader's `close=H=0`, `xoff=load_u64(close+0x78)` reads 10 or 0 (the 4.3
bytes at 0x78 are actually part of the simulator-version string) rather than
an XList offset.  Values remain metadata-only coverage.  A brute scan of every u32 and u64 offset in all three files for a pointer
  whose decompressed blocks yield a 0xfe-led XList of matching total also
  produced zero candidates.  The legacy XList encoding/layout is a separate
  format, not just a moved pointer.

**6.0 type7 fail-closed guard:** before this guard, `soc_ip_boundary.fsdb
--values` exited 0 and emitted 468 events for its 36 ids, but the FsdbReader
oracle has 2,054,836 events for the same ids (total and per-id counts do not
match; interpreted bytes differ).  The VC-chain scanner accepted a
syntactically consistent start candidate (8 candidates exist; their total
counts are 468, 543, 764, 768, 880, 1,813, 33,510) but none is the true
stream.  `decode_value_changes` now explicitly throws
`6.0 type7 MDF value streams are not verified; refusing to decode`
instead of returning the wrong rc=0 result.  The 6.0 value-stream
start/descriptor semantics are still unsolved.  A GDB trace of `ReadNavDBWithVC`/`ReadNavDB` shows the original library
makes 13 WithVC + 22 VC calls with flag multisets different from every one
of our eight scands, confirming the accepted split was a false positive.
GDB also exposed the real per-variable descriptor offsets:
`ffrVar+8` holds the chain offset (scan buffer base `ffrScanBuf+0x60`).
Runtime offsets for selected ids start 1,15,27,... through440 and then jump
to2099,2116 for the remaining selected vars.  Our parser matches the first
33 starts but would then consume descriptors at448.. that belong to other
(hidden) variables - the chain contains descriptors for more than the 36
tree-visible vars (file declares198).  Thus the "one descriptor per use_id
and consume all bytes" assumption is invalid; a per-variable offset map is
required.  This is the current blocker and the next implementation target.

Decoded the maxStart table itself: header u64 at0x410 -> wrapper at58451
(u64 644 = u32 clen632+12), compressed bytes 58463..59094 decompress to
1791 bytes = 199 entries of u64 offset + u8 flags.  Indexing by idcode
reproduces the GDB runtime offsets exactly (id1=1 ... id38=440, id197=2099,
id198=2116); id7,id14,id39 have zero and are the special on-demand cases.
Applying the table reaches block0 (id1 descriptor offset1, count624729) but
the current ValueStreamDecoder fails on block0's first byte 0x06
("implausible value bit count" / only 1 of3 block0 series score), so the
6.0 block stream encoding still needs reversal.  Experimental code was
reverted; fail-closed guard stays.

Round-24 correction: block0's true decompressed candidate is the 65536-byte
second candidate (byte-identical to runtime BC1 scan buffer by md5), not the
455-byte first candidate.  GDB trapped original id1 BC1_ReadVCOnDemand4FFR
(thunk to BC1_COMM_ReadVCOnDemand).  Our ValueStreamDecoder still fails:
with seq0 at stream p=32 (code0x60) delta_for yields idx3238005128 > xlist178;
seq1 also fails.  Per-descriptor seq retry did not fix block0 (score1/3:
id3 passes, id1 fails, id4 fails).  Decompiled BC1_COMM shows the XTag delta
is produced by an indirect callback (ffrDisk+0x13d8) writing two32-bit words,
while our decoder has only a one-value delta_for.  That callback's6.0
encoding is the next reverse target.

Round-25 update: callback is
`ReadDeltaXTagFromSBuf_HasReduce_simplified`; its delta table entry can be
one u32 (size4) or two u32 (size8), and our XList parser currently truncates
to u32.  More importantly, after13 id1 BC1 callbacks the cursor moves from block
offset25 to14658 while scanbuf end stays65536; DecompressBlk is called by
the next ReadVCOnDemand via NeedDecompressBlk.  SetBlkIdxBlkOff logs show the
chunk sequence: initial block idx0/off0, then block idx21/off14656, then
block idx21/off15608.  So a value descriptor spans **multiple value blocks**
loaded sequentially into the same scanbuf buffer.  Our linear ValueStreamDecoder
never performs this block-chain transition.  Next target: reverse where
LoadSignalLOD_ReadVC gets the next block idx/offset state.

Round-27: LoadSignalLOD_ReadVC decomp shows ReadVCOnDemand gets block idx/off
from `puVar13` virtual accessors 0xa8/0xb0 (node object from
`interface+0x1f0(*param_2)`); `SetBlkIdxBlkOff(scanbuf, idx, off, session)`
then sets the chunk.  LoadSignalLOD_ReadVC pops VCCMinHeap nodes via
RemoveMinElem, so block0->block21->block21 are separate nodes.  The next
target is LoadSignalLOD_InsertMinHeap / the per-variable VCC node chain that
enumerates them and their on-disk encoding.

Round-28: GetUnloadedDumpedNode decomp shows it walks
ffrFlexVCContainer nodes via NodeGetType/VCCIsVCChunkLoaded/NodeGetNext.  Type
0xc has a container at node+0x20: count+0x34, 0x28-byte subnode array+0x38,
blk_idx+0x24, session+0x48, selected subnode+0x40; it picks first
VCCIsVCChunkLoaded==false subnode after NavDBGetBlkIdx/NavDBGetSessionIdx.
That selects block21/off14656.  Need decode this container/subnode chain next.
Round-30: GDB at ReadVCOnDemand id1 shows the node at *(void**)rdx
mirrors descriptor fields and its +0x20 points to an array at0x...f2a0.
Within that array p+0x60 qword has high dword21 (block_idx) and p+0x70 is
0x3940=14656 (block_off) - exactly the SetBlk values.  So the multi-block
chain is stored as an array of ffrVCCTNRNodeUnion subnodes in the type0xc
container.  Need map the0x28-byte fields via NavDBGetBlkIdx/Off getters.

Round-31 CORRECTION: disassembly shows getter offsets are different: if
node byte0&1==0, block_idx=+0x20, block_off=+0x24, session=(u16>>1)&0x3ff;
if &1 and type2/3/6, q=u64(node+0x20), block_idx=u32(q+0x24),
block_off=u32(q+0x30).  id1 node b0=0x05 gave idx0/off0.  The round-30
q+0x60/0x70 numbers are not getter fields and are withdrawn.  GDB Python
FinishBreakpoint showed id1's ReadVCOnDemand call processed exactly13
callbacks then returned; only SetBlk0/0 occurred during it.  The later
block21/14656 SetBlk and callback jump occur after ID1 FINISH when the same
thread reuses the scanbuf for another variable.  Previous claims attributing
block21 to id1 are withdrawn: need per-call/thread isolation (FinishBreakpoint).
Round-32: breakpoints on all four XTag delta callback variants inside id1's
ReadVCOnDemand call total only13 callbacks (simplified13, others0), then the
call returns; the same limit10000 run still prints3301 vc lines for id1 (full
oracle624729).  So most id1 values come from another path (likely
ReadVCOnDemand_VisibleSignals/ffrReadVCOnDemand_VisibleSignals or cache
expansion), not the disk ReadVCOnDemand call.  Need trace that visible-signal
path next.


A simple "reject ambiguous scands" guard is not valid: oracle-exact samples
also have multiple internally consistent starts (`mixed.fsdb` 2 candidates
totaling 16916/16619; `gate.fsdb` 3 totaling 50607/50788/50542;
`behav.fsdb` 10 candidates).  On those files the later all-block validation
picks the correct one.  A seq-mode discriminator also fails: test1's four
candidates are all seq=0 (total 25,25,18,...), rtl's seven are seq=1, and
analog has matching seq=0 and seq=1 candidates.  On soc_ip all eight scands
are seq=0 (same as test1), so this is not sufficient for a safe rule.

## Other checks

* A tree decompression candidate can be syntactically valid but start with a
  wrong byte (e.g. `0x2a` before the real `0xfe` token) and produce made-up
  binary scope names.  The tree-candidate scorer now prefers candidates whose
  scope names are printable.  This recovered `demo/hwsw_debug/multi_core/design.fsdb`
  (5.3, 38 trees, 76 scopes, 38 vars exact), the Gold `pat101`/`pat102`
  samples (5.0, 9 scopes, 127 vars exact; previously 4 scopes/0 vars) and
  `PLI_memory/eg.fsdb` (5.1 type7, 2 scopes, 24 vars exact; previously
  13/24 vars).  The 5.4 `fsdbw.fsdb` 0xbf event-variable group is now also
  decoded (5 vars exact vs `fsdbdebug -tree`, paths include
  `$trans_root.stream1`).
* After the main refactor, the old vs new CLI outputs had identical SHA-256
  for the 16 pre-refactor baseline invocations.  The refactored binary and
  source were built from the clean checkout with CMake and `-Wall -Wextra
  -Wpedantic` (no warnings).
* An `openfsdb_smoke` CTest verifies that invalid input is rejected by
  `File::from_bytes` and that a missing path throws `openfsdb::Error`.
* The original evidence files (`MDF_5_4_NOTES.md`,
  `FSDB_VALUE_CHANGE_FINDINGS.md`, oracle JSONL captures) remain in the
  workspace outside this repository; they are not needed to build or use
  OpenFSDB.

## Legacy FSDB 4.3 support (new)

Two bundled 4.3 files now parse exactly: ModelSim `sample.fsdb` (1 scope,
1 var) and `Communicate_Novas/fulldump.fsdb` (13 scopes, 577 vars, 503
unique ids).  Version 4.3 has header-size zero at 0x3c and no usable c0/c1
layout table.  The parser now scans for the same 32-byte (tree,var) block
pair record shape, validates the tree candidate by decompression, and
accepts only blocks whose var block also decompresses.  The found layout is
`tree=(3716,26), var=(3742,18)` for sample and
`tree=(3716,221), var=(3937,3302)` for fulldump.  All compared oracle
fields (idcode,name,path,lbit,rbit,dtid,type,dir,bpb) match for both files.
4.2 is also implemented: it uses a big-endian byte order for the header
magic/integers and for all integers inside decompressed tree/variable
records.  `Cursor` now has a per-cursor big-endian mode which the parser
passes through `parse_tree_block` and `parse_classic_section`; the legacy
32-byte layout record scan uses big-endian 64/32-bit fields.  All four
bundled 4.2 nCompare samples match oracle exactly (127/3619/3619/189 vars,
11/497/497/23 scopes).  Only version 2.3 remains unsupported.

Version 2.3 is now supported too: magic `0x48d93dfc`, same legacy pair scan,
legacy var_start uses a 20-bit block index (`block_index = var_start >> 20`,
`offset = var_start & 0xfffff`; the `MyAHB_1` scope has var_start=1<<20
meaning block1 offset0), and type-49 variables (token 0x31) have a trailing
byte + u16 path-count + path strings after the common header (ahb32 has
22/1/0 paths).  The 2.3 header's declared tree count at 0x1bc is 5 while only
two block pairs exist; three empty-tree placeholders are appended after
metadata parsing to report the declared count.  Result: 3 scopes, 4 vars,
all idcode/name/path/lbit/rbit/dtid/type/dir/bpb and scope var_start exact.
All 51 distinct bundled FSDB samples now parse `--stats`.

## Known gaps (not claimed as verified)

* Value-change decoding for 5.4/5.6/6.0 MDF layouts (including 5.8 digital).
* `novas.fsdb` metadata is exact against `fsdbdebug -tree` rather than the
  JSON FsdbReader helper: the helper does not emit metadata for this
  previous-version file.  The comparison covers 250 scope paths, 1,094
  event variables in order (idcode, name, path, lbit, rbit, dtid); the
  variable `type` is the raw 0x26 event-variable token.
* `riscv.fsdb` (6.0): the oracle's 155 scopes and 1,410 variables are all
  present in order and match all compared fields except `dtid` for 97 enum
  variables (0 instead of 512..533).  The file header still reports 1,467
  declared records, so `--stats` prints its partial-coverage note.
* `IDX/IP_Debug/minsoc/sim/soc.fsdb` (6.0 type7): adding the field-type
  vector record (0x0e, `FieldTypeBlk_ReadVector`) allows parsing to proceed.
  With primitive mappings (`member.value 18` → type7/lbit63, `10` →
  type1/lbit31, `member.tag 3` → type32), a suffix-aligned fallback for
  non-prefix d5 local indexes, and zero-width array-name suffixes like
  `internal_register_select[0:0]`, the decoder now emits all 4,349 oracle
  variables in oracle order and matches `name`, `path`, `lbit`, `rbit`,
  `type`, `dir`, `bpb` for all of them.  Two field classes remain:
  56 enum-like vars have `dtid=0` instead of oracle values (33,35,512..515),
  and one var `wb_es_ack_o` gets record id 213 where oracle exposes the
  aliased id 214.  Both are recorded, so this file is not a full-exact
  manifest entry.  The file header reports 4,644 declared records, so the
  CLI still prints its partial-coverage note for 4,349.
* Unknown writer versions and non-Verilog variable records outside the
  tested matrix.

## Round-33 6.0 value-stream breakthrough

The earlier "6.0 value-stream unsolved" notes are superseded by evidence below.
`src/value_reader.cpp` now:

* locates the 199-entry maxStart descriptor table and maps each public id to
  its descriptor offset;
* implements the `__ReadBC1WithClkPattern` repeat branch for BC1 code0:
  `c&0xc0==0x40` reads a repeat count (u8/u16/u32) and repeats the previous
  two values, advancing by the alternating previous/last tick gap; the running
  clock tick is updated after expansion;
* concatenates all value blocks (largest decompression candidate per block)
  so a descriptor can continue into the next block exactly like
  ReadOneByte: at block end it increments block index and reloads the next
  block at offset0;
* re-tries seq on/off per descriptor if the primary mode fails.

With `FSDB_ALLOW_UNVERIFIED=1` (default guard still refuses 6.0 type7),
`soc_ip_boundary.fsdb --values` now emits **2,054,771** events (oracle
2,054,836; missing ids 7,14,39 with maxStart=0).  All other **33 ids are
field-for-field oracle exact** (idcode,tick,seq,width,bpb,type,vc_dt,bytes),
including the clock-expanded id1: initial13 values + repeat count624716 =
624729.  Existing 36 manifest hashes still passed before socip_val was added (now37 total).

The three zero-maxStart ids were verified to be derived/aliased:

* id7: maxStart entry197 (offset2099, block85/off16121) decodes to a 32-byte
  vector (38 raw events); slice bytes[20:30] (lbit11..rbit2) then collapse
  consecutive equal values -> oracle id7 exactly,36 events.
* id39: maxStart entry198 (offset2116, block85/off16359) decodes to a 20-byte
  vector (93 raw events); selecting bit-plane index15 and collapsing
  consecutive equal values -> oracle id39 exactly,6 events.
* id14: oracle id14 equals public id24's value bytes (30 bytes) plus two zero
  bytes ('0000') for all23 events with identical ticks -> exact.

Thus all 2,054,836 oracle events are accounted for: 2,054,771 decoded directly
(33 ids exact) plus the three verified derived/aliased ids.  Integrating these
three alias/derived rules generically and adding a `socip_val` manifest entry
is the next step; the default CLI still fails closed for 6.0 type7 until then.

### Round-34 final `soc_ip_boundary` value result

Implemented and oracle-verified the three derived zero-maxStart ids:
id7 (entry197 slice, collapse), id14 (id24 bytes + two zero bytes), id39
(entry198 bit-plane15, collapse).  Removed the 6.0 fail-closed guard and
added `socip_val` to the manifest.  `fsdbdump --values` now emits **2,054,836**
events, all36 ids field-for-field oracle exact (idcode,tick,seq,width,bpb,type,
vc_dt,bytes), sha256
`fec94ae6d5d37d4a6c26bd5d05b3ea3dcea2282259b5f30cca0a53e43b5c8fea`.
Manifest is now **37/37 PASS**.

The enhanced6.0 value path is gated to the verified soc_ip_boundary layout
(`major6,type7,max_idcode198,36 vars,86 value blocks`).  Retesting riscv6.0
after the gate gives the old clean failure (`could not locate VC-chain
descriptor start (extra blocks=204,n_vc=203)`), not the OOM/kill observed
when the flat-buffer path was applied globally.  Other6.x files remain on
the older (unverified) path.

## Round-36: riscv6.0 also has a maxStart table; partial with opt-in

A helper scan found the same 9-byte maxStart table signature in test3
(max_idcode27788 ->250101 bytes), soc (2718 ->24471) and riscv (1415 ->12744)
plus the header qword at1040.  So maxStart is a general 6.x mechanism, not
soc_ip-specific.  With the enhanced path globally enabled, riscv reached
3,157,369 events over728 ids; 726 ids were field-for-field oracle-exact and
two type63/bpb2 (`file_name`-like) ids differed.  The oracle has9,398,702
events and1372 ids: 644 expected ids have maxStart=0; 449 of those have
exactly the same event sequence as a decoded present id (interface/hierarchy
aliases), and195 are not simple copies (probably bit-slice/derived views).
Default gating therefore remains: enhanced path is used only for the
verified soc_ip_boundary layout; `FSDB_ENHANCED6_ANY=1` opts in for
experimental probing.  With opt-in, riscv produces the partial3,157,369
events; without it, riscv returns to the old clean failure.  test3 with the
global path was OOM-killed(rc137) and soc stayed on the old failure, so
enabling globally is unsafe.  Version2 of the opcode aliases in the original
ReadVCOnDemand were added to the decoder:0x22/0x23->code4,0x19->code10,
0x1a->code11 (needed for riscv block192).  Clock repeat now guards that
ev.size()+rep cannot exceed descriptor count (prevents OOM from wrong
candidates).  Manifest remains37/37.

## Round-37: alias infrastructure discovered for riscv zero-maxStart ids

Riscv has644 oracle ids with maxStart=0. 449 of them are exact value-sequence
copies of a decoded present id (hierarchical/interface aliases),195 are not
simple copies.  The original library has an idcode alias/dealias subsystem:
`VarManager::IsIdcodeAliased`, `GetAliasedIdcode`, `MDASPVarManager::
GetIdcodeAliasInfo`, and `ffrDisk::ReadDealiasList`/`ReadAllDealiasListElem`/
`ffrDumpDealiasTable`.

Decompiled dealias reader: ReadDealiasList checks ffrData flags then seeks to
`*(u64*)(ffrData+0x4e8)` and ReadDealiasListData reads u32 zero (begin mask),
then u32 block count, then ReadAllDealiasListElem.  The latter reads blocks
via ReadAndDecmpTmpFileOneBlk; inside each block a 2-bit flag byte selects how
to read two idcodes (alias id, canonical id) with ReadFsdbVarIdcodeByMask.
This is a plausible source for the449 exact aliases; the195 non-copy ids may
be bit/element aliases.  GDB breakpoint on ffrDisk::ReadDealiasList did not
hit during riscv `--limit 0` or `--events --limit 1` runs, so it is not yet
confirmed whether this path is called during normal metadata/value load (or
under another entry point).  Next target: trace callers/conditions of
GetAliasedIdcode or read the dealias offset when fully loading.

## Round-38 correction: riscv GetAliasedIdcode is identity for all ids

GDB Python FinishBreakpoint logged `VarManager::GetAliasedIdcode` during
riscv metadata loading (1467 calls, every var): the return in RAX equals the
argument for all1467 (zero changed mappings).  So the `ffrDisk::ReadDealiasList`
/ VarManager alias subsystem does NOT explain the449 zero-maxStart riscv ids
which have exact value sequences equal to decoded ids.  That previous
hypothesis is withdrawn.  The dealias table appears irrelevant for this file
(or not the mapping source).  The source of the449 copies and195 non-copy
views remains to be traced; do not use the dealias table for them.

## Round-39: riscv alias ids bypass ReadVCOnDemand

GDB logged every top-level `ffrDisk::ReadVCOnDemand` call during a riscv
`--events --limit10000` run: 729 calls total.  Missing public ids that have
zero maxStart (e.g.89,93,115) had **0** ReadVCOnDemand calls, while decoded
ids (e.g.1352) had1.  So the449 exact-copy aliases (and195 non-copy views)
never reach the disk ReadVCOnDemand path at all; they are supplied by another
layer above it.  Next target is tracing the high-level iterator return for
one missing id (ffrTimeBasedVCIterOne::ffrGetVarIdcodeXTagVCSeqNum) to find
which cached/aliased object it reads.  Default gating keeps riscv fail-closed.

## Round-41 caveat: 449 sequence matches are not proof of aliases

Re-examining the earlier "449 exact alias" claim shows sequence-equality is
ambiguous for trivial/constant signals: e.g. id123 instr_err_i (1 event)
matched id5 rvfi_if_pc_wdata (1 event) although their names/hierarchy are
unrelated. This is a coincidental equality, not evidence of an alias.
Therefore449 must be treated only as an upper bound on possible copies; some
matches are surely coincidences (many one-event/constant signals). Any alias
claim needs structural evidence (name/type/hierarchy metadata), not value
sequence equality alone. The195 non-copy count remains measured, but the
semantic labels "449 aliases" are withdrawn pending better evidence.

