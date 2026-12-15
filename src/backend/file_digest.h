/* Use Windows' accelerated SHA-256 for large streams. Keep sh_sha256 for short inputs and as
 * the fallback when the provider is unavailable. Never complete a partially hashed stream. */
#ifndef SNAPMAP_PLUS_FILE_DIGEST_H
#define SNAPMAP_PLUS_FILE_DIGEST_H

#include <windows.h>
#include <bcrypt.h>
#include "sha256.h"
#pragma comment(lib, "bcrypt.lib")

typedef struct sh_file_digest {
    BCRYPT_HASH_HANDLE hash;
    sh_sha256 portable;
} sh_file_digest;

static __inline void sh_file_digest_init(sh_file_digest *d, unsigned long long size)
{
    d->hash = NULL;
    if (size >= 64 && BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &d->hash, NULL, 0, NULL, 0, 0) >= 0) return;
    d->hash = NULL;
    sh_sha256_init(&d->portable);
}

static __inline int sh_file_digest_update(sh_file_digest *d, const void *p, DWORD n)
{
    if (d->hash) return BCryptHashData(d->hash, (PUCHAR)p, n, 0) >= 0;
    sh_sha256_update(&d->portable, p, n);
    return 1;
}

static __inline void sh_file_digest_drop(sh_file_digest *d)
{
    if (d->hash) BCryptDestroyHash(d->hash);
    d->hash = NULL;
}

static __inline int sh_file_digest_final(sh_file_digest *d, char out[65])
{
    static const char digits[] = "0123456789abcdef";
    unsigned char bytes[32];
    if (!d->hash) { sh_sha256_hex(&d->portable, out, 64); return 1; }
    int ok = BCryptFinishHash(d->hash, bytes, sizeof bytes, 0) >= 0;
    sh_file_digest_drop(d);
    if (!ok) return 0;
    for (size_t i = 0; i < sizeof bytes; i++) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[64] = 0;
    return 1;
}

#endif
