# HD Photo entropy tables

`vlc_tables.h` contains the adaptive Huffman tables used by SnapPack.
They are derived from Microsoft jxrlib's `sys/adapthuff.c`. The entropy
reader and writer in `../../backend/snappack_vlc.c` adapt the spatial
4:4:4 and alpha coding rules for the headerless HD Photo v1 planes in
virtual texture pages. SnapPack includes no image transform or pixel
codec from the reference implementation.

The tables and adapted code are covered by the [BSD 2-Clause License](LICENSE).
The backend carries the full notice and disclaimer in its
`IDJXR_LICENSE` resource.
