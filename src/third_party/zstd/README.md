# Zstandard 1.5.7

The native transfer engine embeds the upstream single-file compressor and decoder
under the BSD license in [LICENSE](LICENSE).

Source archive [facebook/zstd v1.5.7](https://github.com/facebook/zstd/releases/tag/v1.5.7)
has SHA-256 `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3`
for `zstd-1.5.7.tar.gz`. To reproduce the source, run this command in
`build/single_file_libs` inside the extracted tree.

```
python combine.py -r ../../lib -x legacy/zstd_legacy.h -o zstd.c zstd-in.c
```

Copy the resulting `zstd.c`, `lib/zstd.h`, `lib/zstd_errors.h` and the project's
`LICENSE`. Strip trailing whitespace, normalize line endings and replace the
non-ASCII multiplication sign in a comment with ASCII `x`. No codec behavior
changes are applied.
