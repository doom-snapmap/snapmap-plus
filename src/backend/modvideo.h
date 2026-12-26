/* modvideo.h -- dual-renderer Bink2 videoMap mod-serving detour (build 13954591).
 *
 * DOOM 2016's idMaterial::Parse constructs an idCinematic at material + 0x198 for any
 * material carrying a videoMap keyword, storing the normalized relative path in the
 * idStr at cinematic + 0x08 (char *data at cinematic + 0x18). On first playback frame,
 * idCinematic::InitFromBinkFile (VK 0x17EF9E0, GL 0x17F0660) converts that path via
 * idFileSystemLocal::RelativePathToOSPath and calls BINK2W64.DLL!BinkOpen directly on
 * the OS filesystem, bypassing idResourceStorage.
 *
 * When cinematic + 0x18 names a mod-served .bik or .bk2 movie, modvideo atomically
 * materializes the served bytes into <snapmap-plus-cache>\video\<sha256>.bk2 (or .bik)
 * and redirects cinematic + 0x18 for the duration of InitFromBinkFile (RelativePathToOSPath
 * passes absolute drive paths straight through via IsOSPath). Stock videos are untouched. */
#ifndef SH_MODVIDEO_H
#define SH_MODVIDEO_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include "signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Byte offset of idCinematic::fileName.data (idStr at +0x08 -> data pointer at +0x18). */
#define SH_CINEMATIC_FILENAME_DATA_OFF 0x18u

/* Maximum UTF-8 OS path length InitFromBinkFile's idStrStatic<256> buffer accepts safely. */
#define SH_MODVIDEO_OSPATH_CAP 250u

/* Reader seam: returns 1 with HeapAlloc(GetProcessHeap(), ...) bytes in *bytes and *len,
 * 0 when no mod serves `request`, or -1 on read error. NULL restores sh_modserve_open. */
typedef int (*sh_modvideo_open_fn)(const char *request, unsigned char **bytes, size_t *len);

void sh_modvideo_set_reader(sh_modvideo_open_fn fn);

/* Override the cache directory (<dir>\video\<sha256>.bk2) for offline tests.
 * Passing NULL or L"" restores the default (<profile>\cache\video). */
int  sh_modvideo_set_cache_dir(const wchar_t *cache_root);

/* Resolve a cinematic path (`mods/<salt>/...` or virtual served movie).
 * When a mod serves the video, atomically materializes `<cache>\video\<sha256>.bk2` (or `.bik`),
 * writes the Windows OS path (UTF-8, < 250 bytes) into `os_path_out`, and returns 1.
 * Returns 0 when `cin_path` is a stock/unserved video or invalid (caller passes straight through). */
int  sh_modvideo_resolve(const char *cin_path, char *os_path_out, size_t os_path_cap);

/* Simulate or run the cinematic path redirection around an InitFromBinkFile callback (used by
 * both the live detour and offline unit tests). */
typedef uint8_t (*sh_modvideo_bink_init_fn)(void *cinematic);
uint8_t sh_modvideo_invoke_init(void *cinematic, sh_modvideo_bink_init_fn orig_fn);

#ifndef SH_MODVIDEO_PURE
/* Install the CinematicInitFromBinkFile detour on build 13954591 (VK and GL). Returns 1 on success. */
int  sh_modvideo_install(const sig_result *results, size_t count, const uint8_t *module_base);
int  sh_modvideo_installed(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_MODVIDEO_H */
