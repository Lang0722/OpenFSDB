# OpenFSDB format notes

This is the compact engineering reference for the layouts OpenFSDB knows.
It describes what the code assumes and which facts were verified against the
FsdbReader oracle.  It is not a complete specification of FSDB.

All multi-byte integers are little endian.  `H` is `data[0x3c] << 8`; a
file must have at least three such header blocks.  Named offsets in this file
are relative to `H` unless noted.

## Container

* `data[4] == 0x48d93e1c` and `data[8] == 0x01020304` identify an FSDB file.
* `data[0x40]` (u16) is `file_type`; bytes 0x42/0x43 are the displayed
  `major.minor` version.  The independent oracle and the reader use the same
  meaning for these bytes.
* Scope separator, scale, simulation date and simulator version are fixed
  C strings at `0x48/0x4c/0x60/0x80` with length limits 4/20/32/64.
* At `H` are two u64 values bounding the **block-layout region**.  At
  `2*H + 0x84/0x88` are the declared tree-block and var-block counts;
  `2*H + 0xb0` is the declared variable-record count and `+0xa4` max idcode.
* For the oldest layouts the layout region is `(prefix + pair)` records:
  prefix is 9 bytes through 5.3 (13 from 5.4), followed by
  `(u64 tree_off, u32 tree_len, u64 var_off, u32 var_len, 8 bytes)`.
* Newer layout regions contain extra tables, so 5.4+ uses a structural
  scan for such pairs and validates each tree block by decompressing and
  parsing it.  A non-matching region is not accepted merely because its
  offsets look plausible.
* Some 6.x files have 8 var blocks but only 2 tree blocks.  After the pair
  scan, every `(u64 off,u32 len)` candidate in the layout region that
  decompresses (and does not parse as a tree) is collected.  Only if their
  count equals the declared var-block count are they sorted and used.
* 5.8 digital stores length candidates rather than absolute block offsets.
  `H+0x98` is the data start.  For every next block a length candidate from
  the layout region whose bytes decompress is selected; first decompressed
  byte `0xfe` marks a tree block, anything else a var block.  This recovers
  blocks for `novas.fsdb`, but its tree token stream is not yet decoded
  (known limitation, see README).

### Compression candidates

Every compressed block may have a one-byte trailer and may use LZO1X,
LZO1C, zlib, or one of several nested combinations (zlib then LZO, LZO twice,
zlib twice).  `decompressor().candidates()` returns de-duplicated candidates
in a fixed order.  Callers must validate a candidate by parsing it; the
helper never chooses a compression recipe just by a signature.

## Field-type block (FSDB 5.4+)

`H+0xa0` points to a list: `u32 block_len`, block bytes, repeated, ending
with length zero.  Each block is a sequence of records:

* `0x15` — field descriptor.  Flags/mask encode the field id, the count
  widths, child-scope names, then flattened member entries
  `(value, dir, tag)` and member name strings.  Member values index either a
  primitive type, an array type, or a struct type.
* `0x0b/0x0f/0x10/0x16` — unpacked arrays; `0x02` — packed array.  Packed
  dimension widths are encoded in a nibble mask whose width applies to the
  dimension pair.  The first pair is repeated across alternating nibbles.
* `0x0c/0x11/0x12/0x17/0x19` — enum/struct definitions: type-id list (1-byte
  or 4-byte depending on mask) and member-name list.
* `0x01` — enum instance; `0x00` — simple field record; `0x80` ends the
  block.  Parsing succeeds only when the terminator is the final byte.
* `FieldTypeTable::flatten_count` turns a field type into the number of
  flattened variable slots.  Primitive types count as one.  Arrays multiply
  dimension span (`|hi-lo|+1`) recursively; structs sum their members.
  **5.6 WRL exception:** for `kind==0x0f` with a primitive base <=5 or
  `0x3c`, the last dimension is a zero-width marker and is not multiplied.
  This exception is visible in the exact `cpu.fsdb` and `test3.fsdb`
  comparisons; keep it if you refactor the function.
* `FieldTypeTable::element_size` is the recursive array element width used
  by enum instance records.

## Scope tree block token stream

`parse_tree_block` records scopes and maintains a stack; paths join stack
elements with the separator passed by the caller (OpenFSDB uses `.` for
oracle-compatible public paths).  Each scope push and upscope pops that
stack.  Tokens verified so far:

| token | meaning |
|---|---|
| `0xfe` | begin tree; flags carry optional `begin_var_start` |
| `0xfc/0xfd` | upscope; flags carry optional var-start/prev-link |
| `0xfa` | MDF scope: string name, field id, flags/var_start |
| `0xfb` | MDF child scope: no name; field id + child index, name comes from the parent field descriptor's child list |
| `0x3f..0x45` | SV scope (0x44 has an extra string) |
| `<=0x3e` or `0x51..0x63` | classic scope: name, module, one legacy string, flags, var_start |

Tree decompression candidates are scored before one is accepted: scope names
and paths that are empty or not printable ASCII reduce the score, printable
ones increase it.  This avoids accepting a syntactically lucky longer/shorter
compressed candidate whose first byte becomes a fake scope (observed on a 5.3
multi-core sample).  All candidates are tried; the highest score wins and ties
keep the first candidate.

All var-start widths use `flags&3`: 0=none, 1=u32, 2=u64, 3=extra-info stream
(not supported).  The `flags&4` bit with `flags&8==0` introduces a previous
link skipped by `peek_prev_link`.  A tree block must end with `0xff`.
Unsupported tokens throw `Error` with the exact offset; they are never
guessed around.

## Variable metadata

### Classic sections (`classic_vars.cpp`)

A classic var section ends at `0xff`.  Each variable starts with a type byte
`<0xbf`, a C-string name, and flag byte `B`:

* lbit width `B&3` (1→u8, 2→u16, 3→u32); rbit width `(B>>2)&3`;
* idcode width `B&0x30`; when `0x30`, byte `D` follows (with optional u16
  length prefix + bytes when `D&2`, and an E byte when `D&0x30==0x30`);
* `B&0x40` reads the packed `extra` byte (high nibble direction low nibble
  bytes-per-bit in the verified files);
* `B&0x80` reads u16 `dtid`.
The property/container tokens `c0,c9,d6,c2,ca` (u32 tag + string), `c4,c5`
(string), `c7,cb` (flavour + u32 + string) and no-payload `c1,c3,c6,c8,d7`
are skipped.  Unknown tokens ≥0xbf are errors.

### MDF dense records — FSDB 5.4 (`mdf_vars.cpp`)

The 5.4 block is a **dense** byte sequence starting at offset 1.  Every record
starts with `0xd5`; the next byte is a mask, then an idcode of width selected
by `mask&0x30` (0→u8, 0x10→u16, 0x20→u32, 0x30→prev+1).  The high mask bits
encode the member-local index: `0xc0` increments, `0x40` int16, `0x80`
int32, `0x00` uint8.  Field descriptors turn that index into member name,
array brackets, lbit/rbit and type.  The block must walk exactly to its end.

### MDF sparse records — FSDB 5.6+ (`mdf_vars.cpp`)

5.6 blocks contain non-d5 property records, so records are found by scanning
`0xd5` positions.  After accepting a record the scanner jumps over its id
bytes (they may themselves contain `0xd5`); candidates with idcode 0 are
false hits.  A scope owns every record whose offset is in
`[var_start, next_var_start)`.  In 5.6 this is done per var block.  If a
record near a block end has its id bytes drop into the next block, the next
block's bytes are appended for the scan and only starts inside the original
block are retained.

From FSDB 6.0, `var_start = block_index<<16 | offset` are offsets into one
**concatenated** var stream.  OpenFSDB concatenates all variable blocks
(choosing for each the decompression candidate with the most d5 records),
scans once, adds the cumulative previous block lengths to each scope offset,
and assigns records globally.  `test3.fsdb` then gives 123,621 d5 vars plus
two classic `0xd8` attribute vars from its 47-byte final block to reach the
oracle count 123,623.  Those two records are a C-string name, a flag byte,
and (for the first) a u16 id; their fields are `type=7,lbit=63,rbit=0`.
The small decoder for this final classic block is in `decode_mdf60_global`.

### XA 5.0 postorder sections (`xa5_vars.cpp`)

For 5.0, file_type1, the var block is a flat list of 0xff-terminated classic
sections, one per scope, ordered by **postorder** traversal of the scope
tree.  Scope records in the tree are preorder; OpenFSDB rebuilds the tree
from path prefixes, computes postorder, and maps section k to scope k.
Parent scopes whose tree var_start is zero still own a section.  `487`
variables belong to non-zero scan starts; the postorder pass recovers all
495.  Top-level root-scope variables have a bare name as their public path,
matching the oracle.  The block is accepted only when every section is
valid and their count/sum match the declared counts (235 scopes/495 vars).

## Value changes (`value_reader.cpp`)

This path targets the "new"/NavDB layout verified on 5.1/5.3/6.1 digital and
mixed files and on 5.8 type1 analog data:

1. `H+0x78` is an XList offset: u32 uncompressed total, followed by length-
   prefixed zlib/LZO chunks.  The table has `0xfe`, u32 count, byte element
   size (4/8), then a 2-bit-per-value control stream to read delta XTags.
2. Value blocks are not at a fixed offset: all `(u64 off,u32 len)` pairs in
   the file are tested for successful decompression, excluding the already
   known tree/var blocks.  In the sampled files there is exactly one
   VC-chain block after N value-block entries.
3. The descriptor chain is found by trying every byte/seq mode candidate and
   requiring all per-variable descriptors to consume the chain exactly.
   A descriptor is either `wvc` (inline stream) or a reference to
   `(block_index, block_offset)` in a value block.
4. `ValueStreamDecoder` handles the observed stream codes: 0 (byte
   integer), 4 (raw bits), 10 (CD_BUS mask words), 11 (AB_MEM bit planes),
   6 (VHDL_CBUS nibbles), 5/0x18 (AB_BUS pair words).  The normalized output
   is one byte per signal bit; `2/3` encode unknown bits with value 1/0.
   Sequence numbers are optional (consecutive descriptors); both modes are
   tried.

If no descriptor start can decode all blocks, `value_changes()` throws
`Error("could not locate VC-chain descriptor start ...")`; it does not emit
partial guessed values.

**Legacy 4.x/2.3 value data:** `--values` fails before decoding (`XList
block eof` for sample/fulldump, `empty XList delta table` for ahb32).
`close=0` is used for legacy layouts because header_size_units is 0, and
the 5.x XList pointer at close+0x78 is not an XList offset in these files
(it is 10 for 4.3, overlapping the simulator-version string, and 0 for
2.3).  Legacy value format is not implemented.  Brute-scanning all u32/u64 file offsets for an
XList pointer (decompressed 0xfe-led chunks with total match) found zero
candidates in sample, fulldump and ahb32, so the legacy XList encoding itself
differs; moving the pointer is not enough.

**Known false-positive (discovered on 6.0 `soc_ip_boundary.fsdb`):** the
chain scanner can find several internally consistent starts whose per-id
counts are tiny (the observed candidates total 468..33,510).  The FsdbReader
oracle for the same 36 ids has 2,054,836 events.  The first candidate that
passes all block checks is wrong, and the previous code returned success
with 468 events.  A fail-closed guard now throws
`6.0 type7 MDF value streams are not verified; refusing to decode` for
major=6/file_type=7 until the descriptor start/count semantics are resolved.

### Runtime trace of 6.0 value descriptors (GDB, soc_ip_boundary)

Breakpoints on `ffrRealObject::ReadNavDBWithVC` and
`ffrRealObject::ReadNavDB` while `fsdb_oracle --events --limit 1` loads the
36 selected ids show 13 WithVC calls and 22 VC calls (35 descriptor-ish
calls; the call chain is `LoadNavDB2_ReadVCChainMaxHeap<unsigned long long>`
-> `LoadNavDB2_ReadNavDBWithSbuf` -> `ReadNavDBWithVC`).

Raw first-byte flags seen:

* WithVC (13): 0xc8 x8, 0xc0 x4, 0xd8 x1
* VC (22): 0x28 x16, 0x88 x2, 0x80 x1, 0xa0 x1, 0x58 x1, 0x20 x1

None of the eight syntactically valid scands found by the current scanner
has this flag multiset (they all have 36 descriptors and flags like
0xc8,0xc8,0x08,0x08,...).  This is direct evidence that the scanner accepts
false-positive descriptor splits rather than the real chain, and gives a
runtime signature to match when the parser is corrected.

GDB also showed how the original library finds the descriptor for a variable:
`ffrVar+8` (low 32 bits) is the current descriptor offset in the chain scan
buffer (base = `ffrScanBuf+0x60`), and `ffrVar+0x28` is usually the public
idcode (for some multi-bit slices in this file the internal ids 197/198
correspond to public 7/14).  For the 36 selected `soc_ip_boundary` variables
the runtime offsets sorted are:
1,15,27,41,58,66,83,100,117,134,151,168,180,197,214,231,248,265,273,290,
307,324,336,344,361,378,388,394,400,406,414,430,440,2099,2116.

Crucial correction: the chain block is not one descriptor per selected
variable.  Starting at offset 1 our old descriptor parser consumes exactly
the same first 33 starts (through 440), but then continues sequentially at
448/467/478/486..., while the runtime jumps from 440 to 2099/2116.  The
bytes after 440 are descriptors for other variables (the file declares 198
unique vars while the tree callback exposes only 36).  The old scanner's
assumption "descriptors == use_ids.size() and consume cc.size()" is therefore
wrong for this 6.0 file; the real reader needs the per-variable
maxStartVcChain offset mapping (ffrVar+8) instead of sequential use-id order.

The original lookup function is `ffrDisk::ReadMaxStartVCChainLogUOff2_GetOneEntry`
(libnffr 0x337e42, decomp `ghidra_maxstart.log`).  It takes a
`ffrSignalPartition*`, an `ffrVCFile*`, and a variable id/key, and uses
`*(int *)(ffrVCFile+0x9c)` as the storage mode:

* mode 1: fixed-stride table at `ffrVCFile+0xd8`, stride `*(uint*)(+0xd0)`;
  entry u64 is shifted left 12 and OR'd with low flags, with optional byte
  at entry+8 inserted into bits 4..11.
* mode 2: `ReadOneVCChainEntry2_uncompressed`.
* mode 3: if bit34 of the key is clear, `ChainBlockReader::RandomRead` by
  `GetSignalPartationLocalIdcode` then `ReadOneVCChainEntry2`; otherwise
  `ReadMaxStartSPVCChainLogUOff_GetOneEntry`.

So the per-variable `maxStartVcChain` map is a separate on-disk table (three
storage modes), not derived directly from descriptor order.  Implementing
this lookup for the file's `ffrVCFile` is the next required step.  A GDB
breakpoint on `ReadMaxStartVCChainLogUOff2_GetOneEntry` did not hit during
`fsdb_oracle --events --limit1`, so which mode `soc_ip_boundary` uses (and
whether the preload path calls the function under a different symbol) is
still to be confirmed.

### Decoded 6.0 soc_ip maxStart table (round 23 breakthrough)

The actual preload path is
`ReadMaxStartVCChainLogUOff2_ToFullVarHolder(ffrVCFile*, char)` (not the
`GetOneEntry` helper) and calls `ReadOneVCChainEntry2` once per idcode in a
loop of 199 entries (`ffrVCFile+0x80=199`, `+0x8c=1`).  Runtime fields:
`+0x10=5`, `+0x14=6`, `+0x70=58451`, `+0x78=1`, `+0x79=1`, `+0x7a=1`,
`+0x9c=0`, header low dword `0x3c=60`.  Since `+0x7a != 0` and
`*(uint*)(ffrVCFile) > 0x16`, each entry is **u64 descriptor offset + u8
flags**.  (An extra byte is read only when `+0x8c > 1`; not here.)

The block is pointed at by a u64 in the file header at offset 0x410:
`58451`.  Its wrapper is u64 total `644` = compressed_length `632` + 12,
then the compressed bytes at 58463 (length 632).  Decompression gives
candidates of 811 and **1791 = 9*199 bytes**; the 1791-byte candidate is the
maxStart table.  (The layout scanner's usual `(u64 off,u32 len)` pair does
not represent this table; its wrapper is u64 total, u32 clen, data.)

Entry 0 is a zero placeholder; entries are indexed by **idcode** and the
original calls `VarManager::GetVarHolderByIdcode(index)`.  Example decoded
values matching the GDB offsets: id1=1, 2=15, 3=27, 4=41, 5=58, 6=58,
7=0, 8=66, ..., 38=440, 39=0, ..., 197=2099, 198=2116.  Ids 7,14,39 have
maxStart=0 and were precisely the three selected ids missing from the
`ReadNavDBWithVC` GDB trace; they use a special on-demand path.  Duplicate
offsets (5/6,12/13,20/21) show aliased slices.  This table is the real
per-variable descriptor map and replaces the invalid "one sequential
descriptor per use_id" assumption.

With the table applied, the non-WVC descriptor for id1 (offset1,
count=624729, vclog=0) points to block0 offset0.  Block0's valid candidate
(455 bytes from extra offset 9594) starts with byte 0x06, but the current
`ValueStreamDecoder` code6 (VHDL_CBUS: u8 + u32 bits) reads bits
0x01010231 > 1<<20 and fails "implausible value bit count"; original decode
therefore uses a different block0 stream layout/handler.  An experimental
maxStart-indexed candidate reached "bad VC block candidate" (block0 score
1/3) and then fell back to the old false positive; code was reverted so the
fail-closed guard remains.  Next target: reverse block0's actual BCN
stream for 6.0 (the GDB breakpoint on VHDL_CBUS read was not hit in the
limited trace; further dispatch tracing is needed).

### Round-24: actual block0 candidate and BC1 dispatch

The runtime BC1 entry for id1 was trapped with its `ffrScanBuf*`.
Its buffer base (`+0x50`) held 65536 bytes whose md5 exactly equals the
**second** block0 candidate (candidate index1, size65536) from the extras
scanner; the 455-byte candidate0 is a false decompression.  So id1 selects
block0 candidate1, and the first stream byte at offset0 is 0x00 (= BC1
pattern); the cursor at BC1 entry points to 0x41 (byte1), perfectly matching
`BC1_COMM_ReadVCOnDemand` after top-level dispatch consumed the 0x00 code.

Detail: original top-level dispatch case0 calls
`BC1_ReadVCOnDemand4FFR` (a thunk to `BC1_COMM_ReadVCOnDemand`), confirmed by
GDB breakpoint with ffrVar id1.  Decompiled BC1_COMM consumes the value nibble
from `c&0xf`, then calls an indirect XTag-delta decoder (function pointer at
ffrDisk+0x13d8) that writes two 32-bit words (local_58/local_54), and only if
`param_6==1` reads a sequence field from c&0xc0.  Our `ValueStreamDecoder`
collapsed this to one `delta_for(c)` table lookup.

Applying maxStart descriptors with **per-descriptor** seq-mode retry (trying
seq0/seq1 independently) still gives block0 score only 1/3: correct candidate1
decodes id3 (width32) but id1 fails at stream offset p=32 with code=0x60:
our delta decoder sees bits=32, idx=3238005128 >= xlist size178.  seq0/seq1
for id1 both fail (`implausible value bit count` / `delta XTag index outside
XList table`).  Thus the 6.0 issue is not only a global/per-variable seq flag:
the XTag delta encoding itself (two-word XTag period result from the indirect
callback) differs from our old `delta_for` simplification.  Code was reverted
again to the fail-closed HEAD; next target is identifying/decoding that
ffrDisk+0x13d8 callback for6.0.

### Round-25: callback identified and scanbuf is not linear

GDB read the actual callback pointer at `ffrData+0x13d8`: it is
`ffrDisk::ReadDeltaXTagFromSBuf_HasReduce_simplified(ffrScanBuf*, uchar,
uint2&, unsigned)`.  Decompiled it: `c&0x30` selects u8/u16/u32 index width
(0x30 means index0 with no bytes); index is passed to
`GetDeltaXTagByXIdx`, which reads either one u32 (table entry size4) or two
u32s (size8) into the uint2 output.  Our `deltas` reader currently stores
only a 32-bit value from XList, so a size8 table's high word would also need
to be retained.

GDB logged callback codes for id1's block0 stream.  After 13 callbacks the
cursor jumps from buffer offset 25 to 14658 without a callback for the bytes
in between (same base pointer `ffrScanBuf+0x50 = 0x...7c40`), and buffer bytes
changed (initial candidate at14656 was `03 ff ff ff ff`, runtime now
`07 c1 00 33 ...`).  Round-26 correction: this is **not** ReadOneByte end
exhaustion.  At BC1 entry `ffrScanBuf+0x48` (end) was base+65536, and it was
still65536 at the jump; DecompressBlk was however called from
`ReadVCOnDemand`'s `NeedDecompressBlk` at the start of the next call (GDB
backtrace confirms ReadSignalLOD_ReadVC -> ReadVCOnDemand -> DecompressBlk).

SetBlkIdxBlkOff(a,b,c) simply stores (a->+0, b->+4, c->+0x10).  Logged calls
for id1's scanbuf: initial **block idx0/off0/session0**, then after that
chunk **block idx21/off14656**, then **block idx21/off15608**.  So a value
descriptor spans several value blocks, loaded into the same ffrScanBuf buffer
in sequence; the next block index/offset comes from the caller's per-var
state (`LoadSignalLOD_ReadVC` reads it through virtual accessors 0xa8/0xb0).
Our linear parser reaches byte26 code0x60 only because it never performs this
multi-block chain transition.  Next target is the caller's next-block state
(where block21/offset14656 comes from), and then joining all chunks.


### Round-27: next block idx/off comes from VCC nodes

Decompiled `ffrRealObject::LoadSignalLOD_ReadVC` (0x4a4dca) which drives
value loading.  Its VCCMinHeap contains many `VCCMinHeapElem` nodes; for each
popped node it calls `ReadVCOnDemand(this, local_40, &elem, ...)`.  Inside
ReadVCOnDemand, the block index and offset are not read from flat ffrVar
fields but via virtual accessors on a node object `puVar13` obtained by
`(**interface+0x1f0)(*param_2)`:

* accessor `interface+0xa8` -> block_idx (uVar11)
* accessor `interface+0xb0` -> block_off (uVar10)
* `VarPtrGetVCFSDBIdx` / accessor `0xa0` -> file/session index

Then `SetBlkIdxBlkOff(scanbuf, blk_idx, blk_off, idx)` sets up the chunk.
Thus block0->block21->block21 sequences are separate VCCMinHeap nodes popped
in order.  Next target is `LoadSignalLOD_InsertMinHeap` / the per-variable
VCC node chain: where nodes for block21/off14656 are enumerated and how their
block_idx/off fields are encoded on disk.  That chain (not one descriptor)
defines the full value stream for a6.0 variable.


### Round-28: node chain comes from ffrFlexVCContainer

Decompiled `ffrRealObject::GetUnloadedDumpedNode` (0x49e22c), called by
LoadSignalLOD_InsertMinHeap.  In the 6.0 branch (`*(int*)(ffrData+0x1028)!=0`)
it walks nodes with:

* `ffrFlexVCContainer::NodeGetType(node)` (skips loads / types4,5)
* `ffrFlexVCContainer::VCCIsVCChunkLoaded(node)`
* `ffrFlexVCContainer::NodeGetNext(node)`

For type0xc it follows a sub-structure at `node+0x20`:
`+0x34` count, `+0x38` pointer to an array of 0x28-byte subnodes,
`+0x24` blk_idx, `+0x48` session_idx, `+0x40` selected subnode.  It loops
over subnodes until `VCCIsVCChunkLoaded` is false, then stores
`NavDBGetBlkIdx(subnode)` and `NavDBGetSessionIdx(subnode)` into the
container.  This is exactly where the block21/offset14656 chunk is selected.
If no subnode is unloaded it calls `ffrDisk::ResolveShuffledNode(this,
ffrVar, node)` and retries.

So the next target is the ffrFlexVCContainer node/subnode chain encoding on
disk (fields: type, NodeGetNext, 0x28-byte subnode blk_idx/session) rather
than the maxStart descriptor.  A 6.0 var value stream is the ordered sequence
of these VCC container subnodes across several value blocks.


### Round-30: subnode array memory and block21/off14656 fields

GDB stopped at `ffrDisk::ReadVCOnDemand(ffrVar*, void*&, ...)` for id1 and read
the passed node: `node = *(void**)rdx = 0x...eec8`.  Its first qwords mirror
the descriptor: `+0x00` low flags `0x40000005` / high count `0x00098859`
(624729), `+0x10` high close `0x00bea6e0`, `+0x18` high max_delta `0x14`,
and `+0x20` is a pointer to `0x...f2a0`.

Dumping the pointer target shows the subnode array data.  Within its first
0x80 bytes are the block-chain state: at `p+0x60` a qword
`0x0000001500000000` (high dword 21) and at `p+0x70` value `0x3940` (14656),
exactly the GDB SetBlk values block_idx21/off14656.  With a 0x28-byte stride
this is subnode offset+0x10 (blk_idx) and +0x20 (blk_off); the contiguous
array also includes a zero initial subnode and pointer fields.  This is
direct proof that the multi-block chain is stored as an array of
ffrVCCTNRNodeUnion subnodes inside the type0xc container, not generated on the
fly.  Next target: exact 0x28-byte subnode field map via the
NavDBGetBlkIdx/NavDBGetBlkOff getters and the container array count/base
fields.

### Round-31 CORRECTION: getter offsets and scanbuf reuse

Round-30's claim that the values at pointer+0x60/+0x70 were blk_idx/blk_off is
withdrawn.  Disassembly of the real getters gives the field map for a
`ffrVCCTNRNodeUnion` node `n` (byte0 = b0, type t=(b0>>1)&0x3f):

* if `(b0&1)==0`: block_idx=u32(n+0x20), block_off=u32(n+0x24), session=
  (u16(n)>>1)&0x3ff, type?; startX=u32(n+8)/u32(n+0xc), close=u32(n+0x10)/
  u32(n+0x14), max_delta=u32(n+0x18)/u32(n+0x1c), count=u32(n+4).
* if `(b0&1)==1`: only types2,3,6 use the pointer path
  q=u64(n+0x20), block_idx=u32(q+0x24), block_off=u32(q+0x30), session=0;
  types0,1,4,5 return0 for block fields.

The id1 node had b0=0x05 (type2, pointer path): q=node+0x20 pointer
0x...f2a0, q+0x24=0 and q+0x30=0, giving block_idx0/off0.  The round-30
"21/14656" bytes were unrelated (we had misread q+0x60/+0x70).

GDB Python FinishBreakpoint also showed that id1's `ReadVCOnDemand` call on
that thread processed exactly **13** HasReduce_simplified callbacks and then
returned ("ID1 FINISH").  During the call only SetBlk 0/0 and no block21 SetBlk
occurred.  The later block21/14656 SetBlk and callback cursor jump on the same
scanbuf happen after ID1 FINISH when the same thread reuses the scanbuf for
another variable.  Therefore earlier claims that block21/14656 is part of
id1's stream are withdrawn: filtering only by scanbuf pointer conflates
successive variables.  Future traces must delimit the actual ReadVCOnDemand
call (thread + FinishBreakpoint), not just compare scanbuf addresses.
Also with full --limit100000000, top-level ReadVCOnDemand was called only 35
times total, once per selected id; id1 once.  How the remainder of id1's
624729 oracle events is produced after its one call (only13 callbacks in
limit10000 run) still needs tracing per-call with thread isolation.
### Round-32: id1 call has only13 delta callbacks but emits3301 events

Using GDB Python breakpoints on all four delta callback entry points
(`HasReduce_simplified`, `HasReduce`, `NoReduce`, `Mixed`) while delimiting
id1's ReadVCOnDemand call with a same-thread FinishBreakpoint shows:
counts = simplified13, HasReduce0, NoReduce0, Mixed0; then ID1 FINISH.
So id1's disk ReadVCOnDemand invocation really processes only13 delta
callbacks.  Yet the same `--events --limit10000` run prints 3301 `vc` lines
for id1 (and the full oracle run has624729 id1 events).

Therefore the disk `ffrDisk::ReadVCOnDemand` call is not where most id1
values come from.  A second value retrieval path exists (candidates:
`ffrRealObject::ReadVCOnDemand_VisibleSignals(ffrVar*, ...)`,
`ffrReadVCOnDemand_VisibleSignals(...)`, or a VC cache path) that expands
the 13 loaded changes across the requested xtag range / delivers the rest.
Next target: break on the visible-signal read entry points for id1 and count
calls/returned bytes.  The value-stream semantics must be understood on that
path too, not just ReadVCOnDemand.


## Maintainer tips

* The oracle is a test-time tool only and lives outside this repository.
  Never add a dependency on Synopsys headers/libraries to the library.
* Every decompression candidate is untrusted input.  Validate by parsing;
  do not add heuristics that accept a block based on a magic byte alone
  unless it is clearly marked best-effort (the 5.8 block locator is such a
  case and its tree parser is still incomplete).
* Keep public paths stable: existing verification hashes and downstream
  JSONL consumers depend on the field names and order in `fsdbdump`.
* `--values` is intentionally parser-layout specific; do not silently return
  an empty map for an unsupported layout.


## 5.8 digital event-tree dialect

`novas.fsdb` has `max_glitch_num=1` and uses the event-tree scope reader
(`ReadScopeTree_EventTree`) instead of the ordinary `ReadScopeBlockData`.
OpenFSDB enables a 5.8-only dialect in `parse_tree_block`; ordinary tree
parsing is unchanged.

* Token `0x40` marks the end of an event-tree block (the classic `0xff` end
  marker is also accepted).  The first tree block ends with `0x40`.
* Ordinary event scopes (all non-`0x5a` classic-range tokens) contain only
  one name string (no module / legacy third string), then the usual low-two
  bit var_start mask.  There is no prev-link handling in the event reader.
* Token `0x5a` is an event scope.  After the token comes a byte, then the
  name, then a high-bit-coded integer (`bits 0xc0`: 0→u8, 0x40→u16,
  0x80→u32, 0xc0→u64), then the usual scope flag/var_start byte.
  These are the repeated `master_0`, `slave_0`, `rn_N`, `sn_N`, ... scopes.
* Event variable block: starts at offset 1 (after a leading `0xbf` at the
  block byte 0); each 0xff-terminated section contains records with token
  `0x26`.  The common variable header is followed by dtid-specific extras:
  - dtid 303 (relation): one byte + one string;
  - dtid 304 (index): flags byte; if bit0 then u32 else u16 index; if bit1
    then one string;
  - dtid 302 (stream): flags byte.  Low two bits 3 means an empty dense
    field list (the only form present in the validated file).  Other widths
    (0=u8 count, 1=u16 count, 2=u32 count) would be followed by packed
    element widths; non-empty lists intentionally throw.
* A B-mask `0x30` record with D bit 8 precedes its dtid extras with one
  more width-coded field (same high-two-bit code; 0x00→u8 here).  This is
  `VarBlk_ReadVar`'s optional field at `ffrData20+0x1928`.
* Sections are normally located by scope `var_start`.  A section that
  immediately follows a child section but has no var_start belongs to the
  parent scope (postorder ownership): on `novas.fsdb` exactly one such
  section exists (id782, owner `...chi_system_0.rn_0`).  `decode_event_tree_variables`
  rebuilds the list in stream order and resolves that one orphan structurally
  as the parent path of the previous section's owner.
* The event-variable type is exposed as `Variable::type = 0x26` (38).

### Event-variable fallback outside 5.8 event trees

The 5.4 `fsdbwriter` sample contains a classic tree/block layout whose var
block also starts with `0xbf` and uses the same 0x26 event-variable records.
`parse_classic_section` is attempted first; only when it fails does
`parse_section` try the event parser.  If the event parser succeeds, the
stream is rebuilt in section order.  Its first 0xff-terminated section (4
relation variables at offset 1) is root-level; the following section (one
stream variable, id5) belongs to the first scope `$trans_root`, giving the
path `$trans_root.stream1` and total 5 exact variables against
`fsdbdebug -tree`.


### 6.0 MDF expansion details (from riscv.fsdb)

* `ArrayType.kind == 0x10` stores unpacked dimensions from first to last
  (`dims[0] = (first, second)`).  Element order follows that direction, e.g.
  `(0,3)` expands to index 0,1,2,3.  The older kind 0x0f behavior is
  unchanged (highest first).
* An unpacked array whose base is a struct repeats the struct's member names
  for every element (oracle names are the member names only).  `dir` and
  bpb come from the outer `FieldMember`.
* An unpacked array whose base is primitive expands one variable per element
  (`name[0]`, `name[1]`, ...); element width comes from the base type.
* Field type value 19 is a string: Verdi reports `type=63` and `bpb=2`.
* A second var block (high word of scope var_start = 1) can hold 0x3e
  assertion variables (oracle `type=62`).  Sections are addressed by each
  scope's var_start in block 1 and are 0xff-terminated.  Records use the
  classic variable header (`name`, bit flags, idcode, extra byte) followed
  by six reserved bytes.  On riscv this yields the final 36 variables;
  idcode/name/path/lbit/rbit/type/dir/bpb match oracle, `dtid=0`.
* Remaining riscv gap: 97 enum variables have oracle dtid 512..533 while
  this decoder stores 0.  All other oracle fields match.  A naive
  `512 + sorted_enum_rank` mapping fits riscv exactly but gives cpu.fsdb's
  six enums 512..517 instead of its oracle 515..520, so dtid assignment
  depends on more than the field-block enum order and was left unresolved.
  One candidate mechanism is the Ghidra-decompiled
  `ffrDisk::__EncodeRealDTIdcodeToVrtlDTIdcode` (libnffr offset 0x4e9792),
  which uses piecewise boundary arrays at `ffrData20+0x1d10` (minimum real
  id per interval) and `+0x1d18` (corresponding virtual minimum): for a real
  id inside interval i, `vrtl = real + vmin[i] - rmin[i]`.  If
  `*(ffrData20+0x18c0) != -1`, a single-shift fast path is used instead.
  However a GDB breakpoint on that symbol did not trigger during a
  metadata-only `fsdb_oracle cpu.fsdb --limit0` run, so its connection to
  `fsdbTreeCBDataVar.dtidcode` is unconfirmed.  Do not treat this function
  as the proven source until a call trace/backtrace establishes it.


### 6.0 type 0x0e field-type vector (soc.fsdb)

`ReadFieldTypeDef` dispatches token 0x0e to `FieldTypeBlk_ReadVector`:

* flags byte (width masks for fid/base/dimensions)
* field id (u16/u32 via 0x40 mask), base id (u8/u16/u32 via 0x30 mask)
* two dimension endpoints, first via 0x0c mask, second via 0x03 mask
  (width 0→u8, 4/1→u16, 8/2→u32)

This is a packed vector type and contributes one flattened variable slot
(not `abs(hi-lo)+1` slots).  Adding it clears the previous field-type parse
failure in `soc.fsdb`; after primitive mappings (value 18 → type7/lbit63,
value 10 → type1/lbit31, tag 3 → type32) and the local-index fixes below,
the file emits all 4,349 oracle variables.

Two d5 local-index rules were validated on this file:

* A record local index that is not in the member prefix list is resolved by
  suffix alignment: the k-th such record maps to
  `field.members.size() - (records.size() - ri)`.  Examples:
  `uvm_custom_install_recording` records local15/16 -> members 3/4;
  `minsoc_top_0` after locals 0..115 jumps to 213..236, matching the last
  24 members (the file's flattened allocation has holes not represented by
  `flatten_count`).
* Array fields always append `[lbit:rbit]` to the name, even if both are 0
  (e.g. `internal_register_select[0:0]`).

Remaining `soc.fsdb` gaps: 56 enum-like variables have oracle dtid values
(33,35,512..515) but this decoder stores 0; one variable `wb_es_ack_o` gets
id 213 where oracle exposes aliased id 214.  All other compared fields match.
Structural types and vector records are preserved in
`FieldTypeTable::arrays` with their original kind.


## Legacy FSDB 2.3/4.2/4.3 files (all implemented)

Seven bundled files that still fail are valid older FSDB generations, not
corrupt input: the FsdbReader oracle returns file_info for all of them.

* Version 4.2 nCompare files (`RTL/pat101.fsdb`, `Gate/pat101.fsdb`,
  `Gate/ori.fsdb`, `RTL/verilog.fsdb`): implemented as big-endian FSDB.
  Bytes at offset 4 are `48 d9 3e 1c` and offset 8 is `01 02 03 04`
  (both read big-endian as the standard magic/endianness values).  Header
  version bytes at 0x42/0x43 are still ASCII-style 04/02.  `Cursor` has an
  optional big-endian flag, propagated to tree and classic-var reads; the
  legacy layout-pair scan reads its u64/u32 fields big-endian too.  All
  four samples match oracle exactly: 11/497/497/23 scopes and
  127/3619/3619/189 vars.
* Version 4.3 little-endian files (`sample.fsdb` 3,957 bytes, `fulldump.fsdb`
  23,300 bytes): magic/endianness pass, but `data[0x3c] == 0` means there is
  no 5.x header-size/layout table.  Implemented: after reading the same
  fixed version/string fields at 0x40.., scan all byte offsets for the
  standard 32-byte layout pair record.  Validate tree candidates with
  `parse_tree_block` (tree is at `st+9+/+17`), require var at `st+25/33` to
  decompress; accept unique pairs.  Found layout records:
  sample st=3799 tree=(3716,26) var=(3742,18);
  fulldump st=20664 tree=(3716,221) var=(3937,3302).
  Both yield exact oracle metadata (sample 1 scope/1 var; fulldump
  13 scopes/577 vars/503 ids).  After metadata, legacy 4.3 sets
  max_idcode and declared_var_records from the parsed result because the
  legacy header does not expose them at the 5.x offsets.
* Version 2.3 `ahb32.bus.fsdb`: implemented.  Magic bytes at offset 4 read
  little-endian as `0x48d93dfc` (different from 4.2/4.3); endianness bytes
  still pass.  Same legacy 32-byte pair scan finds
  st=31617 tree=(2816,29) var=(2845,21) and st=31670 tree=(2915,41)
  var=(2956,234).  Legacy 2.3 var_start uses 20-bit block index:
  `block_index=var_start>>20`, `offset=var_start&0xfffff` (the scope
  MyAHB_1 has 1<<20 -> block1 offset0).  Type-49 token0x31 variables carry
  a byte + u16 path count + path strings after the common header
  (22/1/0 paths here).  Header 0x1bc declares 5 trees although only two
  block pairs exist; three empty-tree placeholders are appended after
  metadata parsing.  Result: 3 scopes/4 vars, all oracle fields exact.

4.3 block-layout discovery, 4.2 big-endian parsing and 2.3 legacy support
are all implemented now (see above).  The round-13 word-swap probe below
remains invalid as a wholesale fix (only the dedicated big-endian reader
works).

Round-13 probes (all rejected, recorded so the next attempt does not repeat
them):

* The word order of 4.2 files is not solved by globally reversing every
  4-byte word: magic/endianness then pass, but file_type/version become
  `1026`/`0.0` (strings and header fields are not uniformly swapped).
* Setting the 4.3 header byte 0x3c to 1 (H=256) gets past the header-size
  check but `c0/c1` at H are invalid; the 16-bit counts at H=256 are text
  fragments, and at H=512 the counts are zero.  Thus H is not simply a
  different byte in the legacy header.
* After word-swapping a 4.2 file and trying header units 1,2,4,8,16, only
  H=4 parses as an empty file with version 0.0/file_type 1026; all others
  fail `bad layout region`.  This is not a valid decoding.
* FsdbReader confirms all seven files are valid; these probes were later
  superseded by the 4.2/4.3/2.3 implementations above.

## Round-33 6.0 value-stream implementation notes

* BC1 code0 clock pattern (`__ReadBC1WithClkPattern`): when major>=6 and seq is
  off, a control byte with high bits0x40 is a repeat count (width from0x30:
  u8 at0x00 -> nibble/extra byte, u16 at0x10, u32 at0x20), not a delta code.
  It copies the previous two values alternating (first repeat = value two
  back) and advances the tick by the alternating previous gap first then last
  gap.  After expansion the running tick must be set to the final tick.
* ReadOneByte at scanbuf end increments the scanbuf block index, resets block
  offset and reloads the next block at offset0.  Value streams therefore span
  sequentially increasing value blocks.  For major6 we build a flattened
  buffer from each block's largest decompression candidate and decode with an
  offset = block_start[idx]+block_off.  This resolves block0 after full65536
  consumption (e.g. id4 wb_dat_o).
* maxStart entry0 means special/derived (id7,14,39); nonzero entries are
  exact per-id descriptors, and per-descriptor seq retry handles mixed seq
  encoding.
* Verified alias derivations: id7=bytes[20:30] slice of entry197's32-byte
  vector then collapse equal adjacent values; id39=bit-plane15 of entry198's
  20-byte vector then collapse; id14=id24 bytes + '0000'.  These3 are now
  implemented for this6.0 layout; the fail-closed guard was removed and the
  full `soc_ip_boundary` output (2,054,836 events,36 ids) is oracle-exact
  (manifest `socip_val`).  The earlier fail-closed notes above are historical.

### Round-36 generalized 6.x notes

maxStart tables exist for riscv (1415 max_id ->12744 bytes), large soc
(2718 ->24471) and test3 (27788 ->250101), same header qword1040 and9-byte
entries.  Using maxStart+flat blocks+clock repeats globally makes riscv
produce 3,157,369 events /728 ids (726 exact); 644 missing ids have
maxStart=0 (449 exact aliases to decoded ids,195 non-copy likely slices),
so it remains partial and opt-in via FSDB_ENHANCED6_ANY=1.  Global enable
OOMs test3; default gate stays to the verified soc_ip layout.  Decoder also
now maps ReadVCOnDemand pattern aliases 0x22/0x23 to code4, 0x19 to code10
and 0x1a to code11 (original switch cases), and clock repeat rejects an
expansion that exceeds descriptor count.

### Round-37 dealias table clues

Original symbols: VarManager::IsIdcodeAliased/GetAliasedIdcode and ffrDisk::
ReadDealiasList / ReadAllDealiasListElem / ffrDumpDealiasTable.  Decompile:
ReadDealiasList seek offset `*(u64*)(ffrData+0x4e8)`, then ReadDealiasListData
reads u32 (must0) + u32 block count; ReadAllDealiasListElem consumes blocks via
ReadAndDecmpTmpFileOneBlk and per-block 2-bit masks to read alias-id and
canonical-id pairs (ReadFsdbVarIdcodeByMask).  GDB breakpoint on ReadDealiasList
was not hit in riscv --limit0 or --events --limit1, so whether this path is
used for the449 exact alias ids is unconfirmed. The195 non-copy ids are
possibly bit/element aliases.

### Round-38 dealias negative

GDB FinishBreakpoint over VarManager::GetAliasedIdcode for riscv metadata:
1467 calls, arg==RAX return for every call (0 remapped ids).  So the
dealias-table path is not the source of the449 exact-copy zero-maxStart ids;
that hypothesis is rejected.

### Round-39 riscv alias path negative

`--events --limit10000` GDB log: top-level ffrDisk::ReadVCOnDemand called729
times; ids89/93/115 (maxStart=0) were never called.  Thus missing alias ids
are served above ReadVCOnDemand, not by re-reading a hidden descriptor.

### Round-41 caveat

449 was a raw count of missing ids whose oracle event sequence equalled some
decoded id, not proven aliases: id123 instr_err_i (1 event) matched id5
rvfi_if_pc_wdata (1 event) by coincidence. Treat449 as an upper bound only;
structural name/type evidence is required. "Exact aliases" wording is withdrawn.

