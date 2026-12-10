#include "asset_glb_storage.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile LONG serial;

/* All temporary names are siblings of the selected file. CREATE_NEW or
 * CreateDirectory reserves the name across simultaneous exports. */
static int sibling(const sh_glb_images *s, const char *leaf, wchar_t *out, size_t cap)
{
    const wchar_t *slash = wcsrchr(s->target, L'\\');
    return slash && _snwprintf_s(out, cap, _TRUNCATE, L"%.*ls%hs",
                                  (int)(slash + 1 - s->target), s->target, leaf) >= 0;
}

static int temporary(const sh_glb_images *s, wchar_t *path, size_t cap, HANDLE *file)
{
    for (;;) {
        char leaf[64];
        sprintf_s(leaf, sizeof leaf, ".snapmap-glb-%lu-%lu%s", GetCurrentProcessId(),
                  (unsigned long)InterlockedIncrement(&serial), file ? ".tmp" : "");
        if (!sibling(s, leaf, path, cap)) return 0;
        if (file) {
            *file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (*file != INVALID_HANDLE_VALUE) return 1;
        } else if (CreateDirectoryW(path, NULL)) return 1;
        DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return 0;
    }
}

static int image_path(const wchar_t *folder, unsigned i, wchar_t *out, size_t cap)
{
    return _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\%u.png", folder, i) >= 0;
}

static int write_all(HANDLE h, const void *data, size_t n)
{
    const unsigned char *p = data;
    while (n) {
        DWORD chunk = (DWORD)(n > (1u << 28) ? 1u << 28 : n), wrote;
        if (!WriteFile(h, p, chunk, &wrote, NULL) || wrote != chunk) return 0;
        p += chunk;
        n -= chunk;
    }
    return 1;
}

int sh_glb_images_init(sh_glb_images *s, const wchar_t *target, unsigned capacity)
{
    /* The sibling texture directory may cross MAX_PATH even when the GLB itself does not. */
    int written;
    if (!wcsncmp(target, L"\\\\?\\", 4))
        written = _snwprintf_s(s->target, _countof(s->target), _TRUNCATE, L"%ls", target);
    else if (!wcsncmp(target, L"\\\\", 2))
        written = _snwprintf_s(s->target, _countof(s->target), _TRUNCATE, L"\\\\?\\UNC\\%ls", target + 2);
    else written = _snwprintf_s(s->target, _countof(s->target), _TRUNCATE, L"\\\\?\\%ls", target);
    if (written < 0) return 0;
    sh_sha256_init(&s->digest);
    s->capacity = capacity;
    s->lengths = calloc(capacity ? capacity : 1, sizeof *s->lengths);
    return s->lengths != NULL;
}

int sh_glb_stage_png(sh_glb_images *s, const void *png, size_t n)
{
    wchar_t path[4096];
    if (s->count == s->capacity || !n) return 0;
    if (!s->staging[0]) {
        wchar_t folder[4096];
        if (!temporary(s, folder, _countof(folder), NULL)) return 0;
        wcscpy_s(s->staging, _countof(s->staging), folder);
    }
    if (!image_path(s->staging, s->count, path, _countof(path))) return 0;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int ok = write_all(f, png, n);
    if (!CloseHandle(f)) ok = 0;
    if (!ok) { DeleteFileW(path); return 0; }
    s->lengths[s->count++] = n;
    s->padded_size += ((uint64_t)n + 3u) & ~(uint64_t)3u;
    sh_sha256_update(&s->digest, &n, sizeof n);
    sh_sha256_update(&s->digest, png, n);
    return 1;
}

/* Read equal-sized blocks until EOF, either copying them into the GLB or
 * checking a previous export's companion directory before reusing it. */
static int transfer(const wchar_t *src, HANDLE dest, const wchar_t *existing, size_t length)
{
    unsigned char buf[65536], other[65536];
    FILE *in = NULL, *compare = NULL;
    if (_wfopen_s(&in, src, L"rb")) return 0;
    int ok = !existing || !_wfopen_s(&compare, existing, L"rb");
    while (ok && length) {
        size_t n = length < sizeof buf ? length : sizeof buf;
        ok = fread(buf, 1, n, in) == n &&
             (compare ? (fread(other, 1, n, compare) == n && !memcmp(buf, other, n)) : write_all(dest, buf, n));
        length -= n;
    }
    ok = ok && fgetc(in) == EOF && !ferror(in) && (!compare || (fgetc(compare) == EOF && !ferror(compare)));
    if (compare) fclose(compare);
    fclose(in);
    return ok;
}

static int images_match(const sh_glb_images *s, const wchar_t *folder)
{
    wchar_t src[4096], dest[4096];
    for (unsigned i = 0; i < s->count; i++) {
        if (!image_path(s->staging, i, src, _countof(src)) || !image_path(folder, i, dest, _countof(dest)) ||
            !transfer(src, INVALID_HANDLE_VALUE, dest, s->lengths[i])) return 0;
    }
    return 1;
}

int sh_glb_companion_name(sh_glb_images *s)
{
    char digest[65];
    wchar_t folder[4096];
    sh_sha256_hex(&s->digest, digest, 64);
    for (unsigned version = 1; version; ++version) {
        if (version == 1) sprintf_s(s->companion, sizeof s->companion, "textures-%s", digest);
        else sprintf_s(s->companion, sizeof s->companion, "textures-%s-%u", digest, version);
        if (!sibling(s, s->companion, folder, _countof(folder))) return 0;
        DWORD attributes = GetFileAttributesW(folder);
        if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) && images_match(s, folder)) return 1;
        /* Someone edited the earlier set. A new copy keeps those changes available. */
    }
    return 0;
}

static int publish_images(sh_glb_images *s)
{
    wchar_t folder[4096];
    if (!sibling(s, s->companion, folder, _countof(folder))) return 0;
    if (MoveFileW(s->staging, folder)) {
        s->staging[0] = 0;
        return 1;
    }
    /* Another exporter may have published the same immutable set in the meantime. */
    return images_match(s, folder);
}

int sh_glb_publish(sh_glb_images *s, const char *json, size_t json_len,
                   const void *geometry, size_t geometry_len, int embed_images)
{
    uint64_t bin_len = geometry_len + (embed_images ? s->padded_size : 0);
    uint64_t total = 20 + (uint64_t)json_len + (bin_len ? 8 + bin_len : 0);
    if (total > UINT32_MAX) return 0;
    uint32_t hdr[] = {0x46546c67, 2, (uint32_t)total, (uint32_t)json_len, 0x4e4f534a};
    uint32_t bin[] = {(uint32_t)bin_len, 0x004e4942}, zero = 0;
    wchar_t tmp[4096], path[4096];
    HANDLE f;
    if (!temporary(s, tmp, _countof(tmp), &f)) return 0;
    int ok = write_all(f, hdr, sizeof hdr) && write_all(f, json, json_len) &&
             (!bin_len || (write_all(f, bin, sizeof bin) && write_all(f, geometry, geometry_len)));
    for (unsigned i = 0; ok && embed_images && i < s->count; i++) {
        size_t n = s->lengths[i];
        ok = image_path(s->staging, i, path, _countof(path)) &&
             transfer(path, f, NULL, n) && write_all(f, &zero, (4 - n % 4) % 4);
    }
    if (!CloseHandle(f)) ok = 0;
    if (ok && !embed_images && s->count) ok = publish_images(s);
    /* Prior GLBs keep referencing complete, immutable image sets across replacement. */
    if (ok) ok = MoveFileExW(tmp, s->target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp);
    return ok;
}

void sh_glb_images_free(sh_glb_images *s)
{
    if (s->staging[0]) {
        wchar_t path[4096];
        for (unsigned i = 0; i < s->count; i++)
            if (image_path(s->staging, i, path, _countof(path))) DeleteFileW(path);
        RemoveDirectoryW(s->staging);
    }
    free(s->lengths);
}
