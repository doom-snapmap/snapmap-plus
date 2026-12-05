/* archive_index.h -- shared read-only index and HANDLE pool for DOOM 2016's two resource containers
 * (base\snap_gameresources and base\gameresources). Parses <stem>.pindex (falling back to <stem>.index)
 * once into one immutable table shared by modstock and imgpreview, and serves lock-free positional reads
 * with raw-DEFLATE decompression over one shared HANDLE[2][2] pool. */
#ifndef SNAPMAP_PLUS_ARCHIVE_INDEX_H
#define SNAPMAP_PLUS_ARCHIVE_INDEX_H

#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_ARCHIVE_CONTAINERS   2
#define SH_ARCHIVE_SNAP         0   /* snap_gameresources */
#define SH_ARCHIVE_CAMPAIGN     1   /* gameresources */
#define SH_ARCHIVE_MAX_SLICE    (512ull << 20)
#define SH_ARCHIVE_MAX_FIELD    4096u

extern const char *const sh_archive_container_name[SH_ARCHIVE_CONTAINERS];

/* One parsed row from a .pindex or .index file. All strings live in the archive_index pool and stay
 * valid until sh_archive_shutdown or a root change. */
typedef struct sh_archive_row {
    uint64_t offset;
    uint32_t size;          /* decoded byte count (usz) */
    uint32_t zsize;         /* stored byte count (csz) */
    uint32_t name_off;      /* offset into pool: original-case logical name (field 1) */
    uint32_t path_off;      /* offset into pool: folded lowercase '/' path (field 2, else field 1) */
    uint16_t type_id;       /* index into interned type string table (field 0) */
    uint8_t  container;     /* SH_ARCHIVE_SNAP or SH_ARCHIVE_CAMPAIGN */
    uint8_t  selector;      /* 0 = .resources, 1 = .patch */
} sh_archive_row;

/* Raw parsed record passed to the streaming callback sh_archive_parse_buffer. Strings are NOT
 * NUL-terminated; lengths are explicit. */
typedef struct sh_archive_raw_row {
    const char *type;
    uint32_t    type_len;
    const char *name;
    uint32_t    name_len;
    const char *path;
    uint32_t    path_len;
    uint64_t    offset;
    uint32_t    size;
    uint32_t    zsize;
    uint8_t     selector;
} sh_archive_raw_row;

/* Transactional parser for a complete .pindex / .index buffer. Invokes `visit` for every row;
 * returning 0 aborts with return 0, returning < 0 aborts with -1 (OOM). Returns 1 on full valid parse. */
int sh_archive_parse_buffer(const unsigned char *buf, size_t len, int allow_patch,
                            int (*visit)(void *ctx, const sh_archive_raw_row *row), void *ctx);

/* Install root management (UTF-8 or wide). NULL or "" restores the default executable folder.
 * sh_archive_set_root_w is a no-op if the normalized path matches the already-active root, so
 * consumers sharing the default game folder never trigger a reload. */
void sh_archive_set_root_utf8(const char *doom_root);
void sh_archive_set_root_w(const wchar_t *doom_root);

/* Current install root as UTF-8 (falls back to the host executable directory). */
const char *sh_archive_root_utf8(void);

/* Ensure both containers are loaded from the current root (lazy, thread-safe, once per root).
 * Returns 1 if at least one container loaded, 0 on failure (see sh_archive_cause). */
int sh_archive_ready(void);

/* Monotonic generation incremented on every load, shutdown, or root change. */
uint32_t sh_archive_generation(void);

/* Read-only accessors to the loaded immutable table (valid while sh_archive_ready() == 1). */
uint32_t              sh_archive_row_count(void);
const sh_archive_row *sh_archive_rows(void);
const char           *sh_archive_strings(void);
size_t                sh_archive_strings_len(void);
const char           *sh_archive_type_name(uint16_t type_id);
uint16_t              sh_archive_type_count(void);
int                   sh_archive_box_loaded(int container);   /* 1 loaded, 0 absent */
int                   sh_archive_box_pindex(int container);   /* 1 .pindex+patch, 0 .index */
size_t                sh_archive_raw_index_bytes(void);       /* raw bytes read from .pindex/.index */
double                sh_archive_load_ms(void);
const char           *sh_archive_cause(void);                 /* "" when ready */
uint32_t              sh_archive_parse_count(void);           /* how many times disk indexes were parsed */

/* Shared HANDLE pool accessor (returns INVALID_HANDLE_VALUE if unavailable). Handles are opened
 * read-only with FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_FLAG_RANDOM_ACCESS for concurrent
 * OVERLAPPED positional reads. */
HANDLE sh_archive_handle(int container, int selector);

/* Positional read on any handle (OVERLAPPED ReadFile; thread-safe on a shared handle). */
int sh_archive_pread(HANDLE h, uint64_t offset, void *buf, uint32_t n);

/* Read and (if csz != usz) raw-DEFLATE inflate one slice from `h` into a newly allocated buffer
 * (process heap when to_process_heap != 0, else C malloc). Returns NULL on failure. */
unsigned char *sh_archive_read_handle(HANDLE h, uint64_t offset, uint32_t usz, uint32_t csz,
                                      int to_process_heap, size_t *out_len);

/* Convenience: read a slice from the shared HANDLE pool for (container, selector). */
unsigned char *sh_archive_read_slice(int container, int selector, uint64_t offset,
                                     uint32_t usz, uint32_t csz, int to_process_heap, size_t *out_len);

/* Read the first min(usz, want_cap) decoded bytes of a slice from `h` (inflating only a prefix when
 * possible). Returns the decoded byte count written (== min(usz, want_cap) on success, 0 on failure). */
size_t sh_archive_read_head(HANDLE h, uint64_t offset, uint32_t usz, uint32_t csz,
                            unsigned char *out, size_t want_cap);

/* Open a private read-only handle to a container payload file (for multi-threaded prefetchers).
 * Caller closes with CloseHandle. */
HANDLE sh_archive_open_container_file(int container, int selector);

/* Close all shared HANDLEs and release the loaded table (tests and explicit teardown). */
void sh_archive_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* SNAPMAP_PLUS_ARCHIVE_INDEX_H */
