/* modkey_test.c -- the publishing key (modkey.h): made, saved and read back under DPAPI, the active and inactive
 * keys, and the passphrase backup and restore with its three refusals. */
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bcrypt.h>

#include "modkey.h"
#include "modbundle.h"
#include "mod_test_util.h"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

void backend_log(const char *message) { (void)message; }

static char *read_all(const char *path)
{
    size_t len = 0;
    unsigned char *t = sh_mb_read_file(path, 1u << 20, &len);
    return (char *)t;
}

static void write_all(const char *path, const char *text)
{
    FILE *f = NULL;
    if (fopen_s(&f, path, "wb") || !f) return;
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static int b64url_val(char ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '-') return 62;
    if (ch == '_') return 63;
    return -1;
}

static size_t b64url_decode(const char *in, size_t n, unsigned char *out, size_t cap)
{
    unsigned acc = 0;
    int bits = 0;
    size_t got = 0, i;
    for (i = 0; i < n; i++) {
        int v = b64url_val(in[i]);
        if (v < 0) return 0;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (got >= cap) return 0;
            out[got++] = (unsigned char)(acc >> bits);
        }
    }
    return got;
}

/* One header's value from the signer's CRLF lines (ASCII), into out. */
static int header_value(const wchar_t *headers, const wchar_t *name, char *out, size_t cap)
{
    const wchar_t *at = wcsstr(headers, name);
    size_t n = 0;
    if (!at) return 0;
    at += wcslen(name);
    while (*at && *at != L'\r' && n + 1 < cap) out[n++] = (char)*at++;
    out[n] = 0;
    return 1;
}

/* 1 when the signer's headers carry a P-256 signature of exactly `transcript` under their X-Publisher-Key: the
 * check the store runs (api/mods_publisher.js). */
static int verify_transcript(const wchar_t *headers, const char *transcript)
{
    char pub64[128], sig64[128];
    unsigned char point[65], sig[64], digest[32], blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
    BCRYPT_ALG_HANDLE alg = NULL, sha = NULL;
    BCRYPT_KEY_HANDLE key = NULL;
    BCRYPT_ECCKEY_BLOB *hdr = (BCRYPT_ECCKEY_BLOB *)blob;
    int ok = 0;
    if (!header_value(headers, L"X-Publisher-Key: ", pub64, sizeof pub64) ||
        !header_value(headers, L"X-Publisher-Signature: ", sig64, sizeof sig64)) return 0;
    if (b64url_decode(pub64, strlen(pub64), point, sizeof point) != 65 || point[0] != 4) return 0;
    if (b64url_decode(sig64, strlen(sig64), sig, sizeof sig) != 64) return 0;
    if (BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return 0;
    ok = BCryptHash(sha, NULL, 0, (PUCHAR)transcript, (ULONG)strlen(transcript), digest, 32) >= 0;
    BCryptCloseAlgorithmProvider(sha, 0);
    if (!ok) return 0;
    hdr->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    memcpy(blob + sizeof *hdr, point + 1, 64);
    ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) >= 0 &&
         BCryptImportKeyPair(alg, NULL, BCRYPT_ECCPUBLIC_BLOB, &key, blob, (ULONG)sizeof blob, 0) >= 0 &&
         BCryptVerifySignature(key, NULL, digest, 32, sig, 64, 0) >= 0;
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* The two transcripts: v1 on /mods/ (no timestamp), v2 on /account/ and /workshop/ with X-SP-Timestamp; each
 * signature verifies against exactly its transcript and not the other's. */
static void test_transcripts(sh_key *k)
{
    modnet_signer s = sh_key_signer(k);
    const char *empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    wchar_t *h = NULL;
    char ts[32];
    CHECK(sh_key_set_name(k, ""));
    CHECK(s.sign(s.context, "POST", "/mods/map/claim", NULL, empty, &h) && h);
    if (h) {
        CHECK(!wcsstr(h, L"X-SP-Timestamp"));
        CHECK(verify_transcript(h, "snapmap-plus/request/1\nPOST\n/mods/map/claim\n\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
        CHECK(!verify_transcript(h, "snapmap-plus/request/1\nPOST\n/mods/map/claim\n\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"));
    }
    free(h); h = NULL;
    CHECK(s.sign(s.context, "GET", "/account/subscriptions", "1767225600", empty, &h) && h);
    if (h) {
        CHECK(header_value(h, L"X-SP-Timestamp: ", ts, sizeof ts) && !strcmp(ts, "1767225600"));
        CHECK(verify_transcript(h, "snapmap-plus/request/2\nGET\n/account/subscriptions\n\n1767225600\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
        CHECK(!verify_transcript(h, "snapmap-plus/request/1\nGET\n/account/subscriptions\n\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    }
    free(h); h = NULL;
    /* the name is signed as its exact header text, the query with the path */
    CHECK(sh_key_set_name(k, "\xc3\x85lice B"));
    CHECK(s.sign(s.context, "GET", "/workshop/mods?q=demons&cursor=2", "1767225601", empty, &h) && h);
    if (h) {
        CHECK(wcsstr(h, L"X-Publisher-Name: %C3%85lice%20B\r\n") != NULL);
        CHECK(verify_transcript(h, "snapmap-plus/request/2\nGET\n/workshop/mods?q=demons&cursor=2\n%C3%85lice%20B\n1767225601\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    }
    free(h); h = NULL;
    /* a timestamp the store would not read as canonical seconds is refused before signing */
    CHECK(!s.sign(s.context, "GET", "/account/subscriptions", "0123", empty, &h) && !h);
    CHECK(!s.sign(s.context, "GET", "/account/subscriptions", "-5", empty, &h) && !h);
    CHECK(!s.sign(s.context, "GET", "/account/subscriptions", "", empty, &h) && !h);
    CHECK(!s.sign(s.context, "GET", "/account/subscriptions", "12a", empty, &h) && !h);
}

int main(void)
{
    char top[MAX_PATH], folder[MAX_PATH * 2], backup[MAX_PATH * 2], bad[MAX_PATH * 2], s1[65], s2[65], id[17], id2[17];
    char *why = NULL, *text;
    sh_key *a = NULL, *b = NULL, *c = NULL, *r = NULL, *f = NULL;
    CHECK(mt_temp_dir("modkey", top, sizeof top));
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\publishing", top);
    _snprintf_s(backup, sizeof backup, _TRUNCATE, "%s\\mine" SH_KEY_BACKUP_EXT, top);
    _snprintf_s(bad, sizeof bad, _TRUNCATE, "%s\\bad" SH_KEY_BACKUP_EXT, top);

    /* the first use makes the key, writes it and makes it active; the next use reads the same key */
    CHECK(sh_key_load_or_create(folder, &a, &why) && a);
    CHECK(strlen(sh_key_public(a)) == SH_KEY_PUBLIC_B64);
    CHECK(mt_has(folder, SH_KEY_ACTIVE));
    CHECK(sh_key_load_or_create(folder, &b, &why) && b && !strcmp(sh_key_public(a), sh_key_public(b)));
    CHECK(sh_key_claim_secret(a, "item1", s1) && sh_key_claim_secret(b, "item1", s2) && !strcmp(s1, s2));
    sh_key_free(b);
    b = NULL;
    test_transcripts(a);
    CHECK(sh_key_set_name(a, ""));

    /* the backup: too short a passphrase is refused; then written, and opened only with its passphrase */
    CHECK(!sh_key_backup(a, "short", backup, &why) && why && strstr(why, "at least 8 characters"));
    free(why); why = NULL;
    CHECK(sh_key_backup(a, "correct horse battery", backup, &why));
    text = read_all(backup);
    CHECK(text && strstr(text, "\"pbkdf2-sha256\":600000") && strstr(text, sh_key_public(a)) && strstr(text, "\"sealed\":\""));
    free(text);
    CHECK(sh_key_restore(backup, "wrong horse battery", &r, &why) == SH_KEY_RESTORE_PASSPHRASE && !r);
    CHECK(why && !strcmp(why, "That passphrase does not open this backup."));
    free(why); why = NULL;
    write_all(bad, "{\"format\":1,\"public\":\"nope\"}");
    CHECK(sh_key_restore(bad, "correct horse battery", &r, &why) == SH_KEY_RESTORE_DAMAGED && !r);
    CHECK(why && !strcmp(why, "This file is not a Snapmap+ publishing key backup."));
    free(why); why = NULL;

    /* a file whose public half is another key's than the one it seals: refused as damaged */
    CHECK(sh_key_create(&c, &why) && c);
    text = read_all(backup);
    if (text) {
        char *p = strstr(text, sh_key_public(a));
        if (p) memcpy(p, sh_key_public(c), SH_KEY_PUBLIC_B64);
        write_all(bad, text);
        free(text);
    }
    CHECK(sh_key_restore(bad, "correct horse battery", &r, &why) == SH_KEY_RESTORE_DAMAGED && !r);
    free(why); why = NULL;

    /* a new key replaces the active one (a lost key); restoring the backup brings the first back as active, the
     * second stays inactive, and both still derive their claims' secrets */
    CHECK(sh_key_make_active(c, folder, &why));
    CHECK(sh_key_load_or_create(folder, &b, &why) && b && !strcmp(sh_key_public(b), sh_key_public(c)));
    sh_key_free(b);
    b = NULL;
    CHECK(sh_key_restore(backup, "correct horse battery", &r, &why) == SH_KEY_RESTORE_OK && r);
    CHECK(r && !strcmp(sh_key_public(r), sh_key_public(a)));
    CHECK(r && sh_key_claim_secret(r, "item1", s2) && !strcmp(s1, s2));   /* the same claim secrets again */
    CHECK(r && sh_key_make_active(r, folder, &why));
    CHECK(sh_key_load_or_create(folder, &b, &why) && b && !strcmp(sh_key_public(b), sh_key_public(a)));
    sh_key_claim_id(c, id);
    CHECK(strlen(id) == 16);
    CHECK(sh_key_find(folder, id, &f, &why) && f && !strcmp(sh_key_public(f), sh_key_public(c)));
    sh_key_claim_id(a, id2);
    CHECK(strcmp(id, id2) != 0);
    sh_key_free(f);
    f = NULL;
    CHECK(!sh_key_find(folder, "0000000000000000", &f, &why) && !f);
    free(why);

    sh_key_free(a);
    sh_key_free(b);
    sh_key_free(c);
    sh_key_free(r);
    sh_key_free(f);
    mt_remove_tree(top);
    if (failures) { fprintf(stderr, "modkey_test: %d check(s) failed\n", failures); return 1; }
    printf("modkey_test: all checks passed\n");
    return 0;
}
