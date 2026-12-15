# SnapPack version 1

SnapPack is a stored representation for [mod transfers](architecture.md).
Neither the file identity in the manifest nor the unit hash changes. A file
is one frame or an ordered sequence of independent frames. An upload part
may contain only part of a frame. Download spans cover whole frames and
give both the stored SHA-256 and the decoded offset and size. Each frame
is limited to 32 MiB on both sides.

## Frame format

All integers in the wrapper are little-endian. Both CRCs in the payload
and the header CRC use reflected IEEE CRC-32 with initial and final XOR
0xffffffff. The payload starts at offset 32.

| Byte | Width | Field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `SPK1` |
| 4 | 1 | Version 1 |
| 5 | 1 | Module 1 for `.mega2` |
| 6 | 2 | Flags, zero |
| 8 | 8 | Decoded byte count |
| 16 | 8 | Payload byte count, including metadata |
| 24 | 2 | Number of streams |
| 26 | 2 | Metadata bytes, including the next two payload CRCs |
| 28 | 4 | CRC of bytes 0 through 27 |
| 32 | 4 | CRC of bytes 36 through the last stored byte |
| 36 | 4 | CRC of all decoded bytes in this frame |

IDs 0, 2, 3, 4 and 5 are reserved for solid, image, geometry, animation
and audio modules. Readers reject unknown versions, modules and flags.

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

The first six use independent rANS states with 11 probability bits and
16-bit renormalization. Each starts with a 32-bit compressed frequency
table length, a 32-bit decoder state, then a Zstandard frame containing
little-endian 16-bit frequencies for each context and byte. The context
selection and symbol order are defined by `coefficients` in
`snappack_mega2.c`. Decoding must finish with all input consumed and
state 65536. Streams 7 through 9 each use one Zstandard frame if present.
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

## Integrity

The publisher checks the original SHA-256 and applies the savings rule to
the entire stored file. The store checks uploaded parts and frame headers.
A script path sharing a digest makes that digest ineligible for SnapPack.
The receiver checks the stored frame hash and decoded length, then checks
the assembled file against the canonical manifest before cache promotion.
Legacy archive and blob requests that need a SnapPack member get HTTP 409.
