# HD Photo tables and transforms

`vlc_tables.h` contains the adaptive Huffman tables used by SnapPack.
They are derived from Microsoft jxrlib's `sys/adapthuff.c`. The entropy
reader and writer in `../../backend/snappack_vlc.c` adapt the spatial
4:4:4 and alpha coding rules for the headerless HD Photo v1 planes in
virtual texture pages. The fixed-profile forward and inverse
lifting and overlap steps in `transform.h` are adapted from jxrlib's
encoder, decoder and shared transform sources. Only the integer 128 by
128 profile used by the MEGA2 pyramid is supported. The channel prediction,
quantization and calibrated gains live in `../../backend/snappack_hdp.c`.

The tables and adapted code are covered by the [BSD 2-Clause License](LICENSE).
The backend carries the full notice and disclaimer in its
`IDJXR_LICENSE` resource.
