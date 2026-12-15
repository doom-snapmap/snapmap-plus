# SnapPack version 1

SnapPack is a stored representation for [mod transfers](architecture.md).
Neither the file identity in the manifest nor the unit hash changes. A file
is one frame or an ordered sequence of independent frames. An upload part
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
lengths from the bytes written. No pixel transform runs. Unsupported plane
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
the entire stored file, including headers. Every module must beat
level-one Zstandard strictly. The comparison uses 16 MiB Zstandard
stripes for files of at least 32 MiB and virtual textures over 16 MiB.
Smaller files compete against one Zstandard frame. Ties favor Zstandard.
Neither compressed representation is used at or above 95 percent of the
original size. Unrecognized virtual textures stay raw.
The store checks uploaded parts and frame headers.
A script path sharing a digest makes that digest ineligible for SnapPack.
The receiver checks the stored frame hash and decoded length, then checks
the assembled file against the canonical manifest before cache promotion.
Legacy archive and blob requests that need a SnapPack member get HTTP 409.
