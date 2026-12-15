# SnapPack version 1

SnapPack is a stored representation for [mod transfers](architecture.md).
Neither the file identity in the manifest nor the unit hash changes. A file
is one frame or an ordered sequence of bounded frames. An upload part
may contain only part of a frame. Download spans cover whole frames and
give the stored SHA-256 and the decoded offset and size. The protocol
limits both sides to 32 MiB. The encoder groups adjacent pages around
1.75 MiB and caps the input for modules 2 through 5 at 16 MiB. The Worker
can return several complete frames of one object in one GET up to 32 MiB.
A range containing several entries has no combined digest. The client
checks every stored frame and the final reconstructed file.

## Frame format

All integers in the wrapper are little-endian. Both CRCs in the payload
and the header CRC use reflected IEEE CRC-32 with initial and final XOR
0xffffffff. The payload starts at offset 32.

| Byte | Width | Field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `SPK1` |
| 4 | 1 | Version 1 |
| 5 | 1 | Module 1, 2, 3, 4 or 5 |
| 6 | 2 | Flags, zero |
| 8 | 8 | Decoded byte count |
| 16 | 8 | Payload byte count, including metadata |
| 24 | 2 | Number of streams |
| 26 | 2 | Metadata bytes, including the next two payload CRCs |
| 28 | 4 | CRC of bytes 0 through 27 |
| 32 | 4 | CRC of bytes 36 through the last stored byte |
| 36 | 4 | CRC of all decoded bytes in this frame |

ID 0 is reserved. Readers reject unknown versions, modules and flags.
The previous single-state experimental rANS payload is incompatible.

## Module 1

The usual form has 10 streams and 60 bytes of metadata. Starting at offset
40, three 32-bit words give the flags, first page ordinal and page count.
Bit 0 includes the 368-byte file prefix. Bit 1 includes the cell index and
page table. Ten 32-bit stored lengths precede the streams in this order.

1. DC magnitudes, including zero
2. LP occupancy masks in frequency order
3. Nonzero LP magnitudes minus one
4. Coded block patterns
5. HP run, last flag and small magnitude in a joint symbol
6. HP magnitude excess
7. File prefix, page mode bytes and literal lengths
8. Cell bitmap, populated-cell deltas and earlier page lengths
9. Literal planes or pages
10. Signs in coefficient traversal order, low bit first, 1 for negative

The first six each use four rANS states with 11 probability bits and
16-bit renormalization. Each starts with a 32-bit compressed frequency
table length, four 32-bit decoder states, then a Zstandard frame containing
little-endian 16-bit frequencies for each context and byte. The context
counts are 31, 60, 73, 60, 160 and 7. Context selection and symbol order
are defined by `coefficients` in `snappack_mega2.c`. Symbol i uses lane i
modulo four, starting at zero and counting escapes too. The reverse
encoder uses the total token count across blocks. The four lanes share the renormalization words in forward
decode order. Every lane must end at 65536 with all input consumed.
Streams 7 through 9 each use one Zstandard frame if present.
The sign stream is uncompressed.

In stream 7 a zero mode copies the entire page literally. Otherwise bit 3
marks the standard page header and bits 0 through 2 select coefficient
coding independently for each plane. Only an exact byte match after VLC
re-encoding enables a plane bit. The decoder derives the big-endian plane
lengths from the bytes written. This form runs no pixel transform. Unsupported plane
profiles, extra channels and unusual cover fields survive literally.

The final frame rebuilds the canonical directory without consulting any
other frame. Empty cells are implicit. Populated IDs are deltas from the
expected next ID. Earlier pages supply only their sizes. Sizes of local
pages follow from the decoder output. Offsets are cumulative from 368.

The alternative form has 1 stream and 20 bytes of metadata. The three
words at byte 40 are 4, the number of trailing delta-coded table rows and a
Zstandard selector (0 or 1). This preserves exceptional layouts including
gaps. A zero row count leaves the decoded stream unchanged. Each delta
restores the row offset relative to the previous page end, initially 368.

### Canonical MEGA2 mip recipes

The author can run `tools/build_mega2.ps1` and then
`build/mega2_canonicalize.exe input.mega2 new-output.mega2`. The output
must be new. Pass a third argument pointing to the mod's `.build`
directory to store a local recipe after a successful bake. Baking
changes the file digest. Publish the new file as its
own revision. Upload never rebakes an existing file. Ordinary textures
and older boards retain their exact bytes. Use readers with recipe support
before enabling this representation for a release.

A board has the 12-level square geometry, a bijective cell index and a
contiguous page table in level order. Within a level use the actual cell
mapping, including non-raster L0 page IDs. The baker copies the stored
L0 pages verbatim and emits higher levels in raster order. Starting at
level one, decode the previous stored level. Average each channel over
2 by 2 samples with `(sum+2)>>2`. Use the 120 by 120 interiors and a
one-cell ring for the four-texel border. Clamp source coordinates at
the square edge before averaging. At L10 and L11 respect the square's
subrectangle of the global page. Empty cells extend the nearest present
cell edge in the ring by squared cell distance with raster tie breaks.
OR coverage over each box and use the little-endian bitmap or constant
byte. Encode three spatial 4:4:4 planes with interleaved alpha at QP 30,
increasing by two for all planes until all lengths fit in 16 bits.
`snappack_hdp.c` and `snappack_pyramid.c` define the integer transform
and the recursive rule. Changing those bytes requires a new wire rule.

Probe up to four L1 pages. A mismatch in the first 48 low-frequency
plane-zero coefficients proves inequality. Confirm any possible hit
against the entire page. With no hits, use ordinary
module 1. Otherwise compare every higher page with a reconstruction from
its actual stored children. A mismatch carries its literal bytes, which
also become the input to the next level. L0 remains independently framed.
A recipe uses one stream and 32 bytes of metadata including the CRCs.

| Byte | 32-bit word |
| ---: | --- |
| 40 | Flags, 8 plus 1 for a nested L0 prefix and 2 for the directory |
| 44 | First higher-level page ID |
| 48 | Number of pages in this span |
| 52 | Stored byte count of nested L0 frame or zero |
| 56 | Raw byte count of nested L0 frame or zero |
| 60 | Stored directory byte count or zero |

Starting at byte 64, read one bit per page in increasing page-ID order,
low bit first. A set bit consumes zero page bytes. Unused bits are zero.
Next come the optional complete ordinary L0 frame (single-frame boards
under 32 MiB), unmarked literal pages and optional Zstandard directory.
The final directory uses the usual cell bitmap and ID deltas followed
by the lengths of **all** pages. Large boards split at L0 and then near
20 MiB of raw mip data per recipe. Every frame respects both 32 MiB limits.

The receiver validates gap-free raw coverage before prioritizing the first
and last requests of striped SnapPack files. The Worker can separate a
compact tail from a long page sequence and group its middle frames into
smaller ranges. This is a scheduling hint. A receiver accepts the same
frames in ordinary coalesced ranges and in any arrival order.

Each range owns disjoint spans of a writable staging view. The reader
checks stored SHA-256, header and payload CRCs, decoded lengths and the
decoded CRC of each ordinary frame. It stages literal exceptions just
before the directory and keeps the mask for each recipe. Only a complete
successful response publishes its spans under the download lock. A retry
may replace private bytes and masks. It never rewrites a published span.

The consumer waits for the header and the final span. It checks that the
whole directory lies in that span before following the index. The table
identifies the first upper page and the consumer links the complete
recipe suffix backwards. It validates span boundaries and moves the
exceptions into place. L0 IDs may follow material order. The consumer
groups occupied L1 cells by the last byte required by their child rings,
then waits for the verified prefix to reach each band. Completed ranges
are remembered even if they arrived before the recipe. Higher levels
read only finished levels. At most ten workers share one cache of 640
filtered child tiles (28.15 MiB including clamped endpoints) per active
striped board. Cancellation and transfer errors wake the consumer. All
work joins before the mapping is released. Every recipe's decoded CRC
and the whole file SHA-256 must agree before promotion.

### Local pyramid recipes

The baker can record all upper pages as canonical. A publisher that
compares an existing board records the exact equality mask, including
literal exceptions. The two lookup locations are
`cache/content/pyramid/<sha256>.cache` and
`.build/pyramid/<sha256>.cache`. The records stay local and use Windows
user data protection. Each contains the raw SHA-256, size, integer rule
version, first upper page ID, total page count and packed equality bits.
An unreadable, stale or damaged record triggers ordinary page comparison.
A cache write failure only costs time on the next publish.

The publisher verifies bytes or checks a strict read-only handle identity
before lookup. It still validates the board geometry and table. The
existing `.build/verified.cache` format is unchanged. Its file identity
alone says nothing about whether pages match the canonical rule.

## Modules 2 through 5

Each frame contains one dictionary-free Zstandard level 1 stream with
exactly the decoded byte count after inflation. The reversible filter
preserves the length and positions of all regions. Readers walk the same
unchanged metadata as writers. Unknown layouts fall back at publication.
Metadata length is eight (the two CRCs) except on a split image.

### 2. Cooked images

A BIM v7 file starts with a 42-byte header, big-endian magic 0x074d4942
at byte 4, mip count at 24 and format byte at 32. Each mip has a 20-byte
header. Its width, height and declared byte count must agree exactly,
including a final partial 4 by 4 block. The records must exhaust the file.

- Formats 2, 3, 5 and 6 use one lane per pixel byte, with the previous
  byte of the same lane subtracted modulo 256. Rows restart at zero.
- BC1 (10) and BC4 (24) use four and two endpoint byte lanes respectively,
  with the same row predictor, followed by the original selector bytes.
  BC3 (11) stores the BC4 alpha plane then BC1 color. BC5 (25) stores
  two BC4 planes.
- BC7 (23) and BC6H (22) store the first byte of each block in raster
  order then stably group the remaining 15 bytes by ascending mode.
  BC7 counts trailing zeros, with eight for zero. BC6H uses the low
  two bits for values 0 and 1 and the low five bits otherwise.

Over 16 MiB the planner divides each mip into groups of whole rows.
Metadata length 16 adds a little-endian u16 format, u16 literal prefix
length (62 for the file and first mip headers, 20 for a later mip header,
zero for continuation) and u32 columns in pixels or blocks at offset 40.
The Zstandard frame begins at 48. No other slice is needed to decode it.

### 3. Geometry

Inline BML, discrete DM and skinned MM surfaces store 48-byte vertices as
48 contiguous byte columns. Each surface restarts a predictor at zero
for its big-endian 16-bit indices. Differences are taken modulo 65536,
interpreted as signed and zigzag coded. The low bytes precede the high
bytes. Names, bounds, collision data, morph data and footers stay literal.

### 4. Animation

The R1 reader follows the declared blob size, joint map counts and
frame-set offset table in 16-byte units. Constant and first keys use byte
columns of 6, 12, 12 and 4 bytes per rotation, scale, translation and user
record. The range masks count the keys of each joint. Each range key is
XORed with its predecessor before byte transposition, starting from that
joint's first key. No floating-point arithmetic runs. All maps, masks,
padding, bounds and container trailers remain literal.

### 5. Audio

The Wwise reader walks the bank chunk sizes, checks ordered nonoverlapping
DIDX extents inside DATA and visits RIFF/WAVE media. Only 4-bit codec-2
payloads with 36 bytes per channel per block are transformed. In channel
order, store low then high byte planes of predictor differences modulo
65536, step differences modulo 256, reserved bytes and the unchanged
32-byte nibble strings. Predictors restart at zero per channel and medium.
Other media, headers, alignment gaps and non-DATA sections stay literal.

## Integrity

The publisher checks the original SHA-256 and applies the savings rule to
the entire stored file, including headers. A virtual texture over
16 MiB competes against raw storage, skipping Zstandard pricing.
Other eligible files compete against level-one Zstandard. The comparison
uses independent 16 MiB stripes for files of at least 32 MiB. Smaller
files compete against one Zstandard frame. Ties favor Zstandard.
Neither compressed representation is used at or above 95 percent of the
original size. Unrecognized virtual textures stay raw.
The store checks uploaded parts and frame headers.
A script path sharing a digest makes that digest ineligible for SnapPack.
The receiver checks the stored frame hash and decoded length, then checks
the assembled file against the canonical manifest before cache promotion.
Legacy archive and blob requests that need a SnapPack member get HTTP 409.
