/* modbundle_scan.c -- hashing, path/name rules, script/bank/decl scanning (see modbundle.h). */
#include "modbundle_internal.h"
#include "file_digest.h"
#include "strcatalog.h"

/* ------------------------------------------------------------ SHA-256 ---- */

void sh_mb_sha256_hex(const void *data, size_t len, char out[SH_MB_HASH_HEX + 1])
{
    sh_sha256 s;
    if (len >= 64 && len <= ULONG_MAX) {
        sh_file_digest d;
        sh_file_digest_init(&d, len);
        if (sh_file_digest_update(&d, data, (DWORD)len) && sh_file_digest_final(&d, out)) return;
        sh_file_digest_drop(&d);
    }
    sh_sha256_init(&s);
    sh_sha256_update(&s, data, len);
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
}

/* ------------------------------------------------------------- buffers ---- */


void mb_put(mb_buf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        char *grown;
        while (b->n + n + 1 > cap) cap *= 2;
        grown = (char *)realloc(b->p, cap);
        if (!grown) { b->oom = 1; return; }
        b->p = grown;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

void mb_puts(mb_buf *b, const char *s) { mb_put(b, s, strlen(s)); }

/* A JSON string in the canonical spelling (JSON.stringify's). */
void mb_put_jstr(mb_buf *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, run = 0;
    mb_put(b, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char u[7];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20) {
            u[0] = '\\'; u[1] = 'u'; u[2] = '0'; u[3] = '0';
            u[4] = hex[c >> 4]; u[5] = hex[c & 15]; u[6] = 0;
            esc = u;
        }
        if (esc) {
            if (run) mb_put(b, s + i - run, run);
            run = 0;
            mb_puts(b, esc);
        } else {
            run++;
        }
    }
    if (run) mb_put(b, s + n - run, run);
    mb_put(b, "\"", 1);
}

void mb_put_jcstr(mb_buf *b, const char *s) { mb_put_jstr(b, s, strlen(s)); }

void mb_put_u64(mb_buf *b, unsigned long long v)
{
    char t[32];
    _snprintf_s(t, sizeof t, _TRUNCATE, "%llu", v);
    mb_puts(b, t);
}

char *mb_strndup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *mb_strdup(const char *s) { return s ? mb_strndup(s, strlen(s)) : NULL; }

void mb_lower(char *s)
{
    for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

int mb_ieq_n(const char *a, size_t an, const char *b)
{
    size_t bn = strlen(b), i;
    if (an != bn) return 0;
    for (i = 0; i < an; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

static int mb_iends(const char *s, size_t n, const char *suffix)
{
    size_t m = strlen(suffix);
    return n >= m && mb_ieq_n(s + n - m, m, suffix);
}

int mb_starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

int mb_ends(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

/* --------------------------------------------------- wide path helpers ---- */

char *sh_mb_utf8(const wchar_t *wide)
{
    int n;
    char *out;
    if (!wide) return NULL;
    n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    out = (char *)malloc((size_t)n);
    if (!out) return NULL;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out, n, NULL, NULL) != n) {
        free(out);
        return NULL;
    }
    return out;
}

wchar_t *sh_mb_wpath(const char *utf8)
{
    int n;
    wchar_t *raw, *full, *out;
    DWORD need;
    size_t len;
    if (!utf8 || !utf8[0]) return NULL;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    raw = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (!raw) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, raw, n);
    for (wchar_t *p = raw; *p; p++) if (*p == L'/') *p = L'\\';
    if (wcsncmp(raw, L"\\\\?\\", 4) == 0) return raw;
    need = GetFullPathNameW(raw, 0, NULL, NULL);
    if (!need) { free(raw); return NULL; }
    full = (wchar_t *)malloc(sizeof(wchar_t) * need);
    if (!full || !GetFullPathNameW(raw, need, full, NULL)) { free(raw); free(full); return NULL; }
    free(raw);
    len = wcslen(full);
    out = (wchar_t *)malloc(sizeof(wchar_t) * (len + 8));
    if (!out) { free(full); return NULL; }
    if (full[0] == L'\\' && full[1] == L'\\') {
        wcscpy_s(out, len + 8, L"\\\\?\\UNC\\");
        wcscat_s(out, len + 8, full + 2);
    } else {
        wcscpy_s(out, len + 8, L"\\\\?\\");
        wcscat_s(out, len + 8, full);
    }
    free(full);
    return out;
}

const char *sh_mb_user_root(void)
{
    static char *volatile root;
    PWSTR known = NULL;
    char *made;
    if (root) return root;
    known = sh_profile_dir();
    if (!known) return NULL;
    made = sh_mb_utf8(known);
    CoTaskMemFree(known);
    if (!made) return NULL;
    /* The first thread to resolve it keeps its copy; a later one frees its own. */
    if (InterlockedCompareExchangePointer((void *volatile *)&root, made, NULL) != NULL) free(made);
    return root;
}

wchar_t *mb_wjoin(const wchar_t *dir, const wchar_t *name)
{
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (a + b + 2));
    if (!p) return NULL;
    memcpy(p, dir, sizeof(wchar_t) * a);
    p[a] = L'\\';
    memcpy(p + a + 1, name, sizeof(wchar_t) * (b + 1));
    return p;
}

unsigned char *mb_read_wfile(const wchar_t *path, size_t max, size_t *out_len)
{
    HANDLE h;
    LARGE_INTEGER size;
    unsigned char *buf;
    DWORD got;
    size_t done = 0;
    if (out_len) *out_len = 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || (unsigned long long)size.QuadPart > max) {
        CloseHandle(h);
        return NULL;
    }
    buf = (unsigned char *)malloc((size_t)size.QuadPart + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    while (done < (size_t)size.QuadPart) {
        DWORD want = (DWORD)(((size_t)size.QuadPart - done) > MB_READ_CHUNK ? MB_READ_CHUNK
                                                                            : ((size_t)size.QuadPart - done));
        if (!ReadFile(h, buf + done, want, &got, NULL) || got == 0) break;
        done += got;
    }
    CloseHandle(h);
    if (done != (size_t)size.QuadPart) { free(buf); return NULL; }
    buf[done] = 0;
    if (out_len) *out_len = done;
    return buf;
}

unsigned char *sh_mb_read_file(const char *path, size_t max, size_t *out_len)
{
    wchar_t *w = sh_mb_wpath(path);
    unsigned char *r;
    if (out_len) *out_len = 0;
    if (!w) return NULL;
    r = mb_read_wfile(w, max, out_len);
    free(w);
    return r;
}

/* The namespaces a binary spells: every mods/<salt>/ in its bytes (a chunk's last 13 bytes are kept for the next). */

int mb_spell_salt_char(unsigned char c, int first) { return (c >= 'a' && c <= 'z') || (!first && c >= '0' && c <= '9'); }

void mb_spell_at(mb_spell *sp, const unsigned char *p, size_t n, size_t limit)
{
    size_t i, k;
    for (i = 0; i + 14 <= n && i < limit; ++i) {
        if (memcmp(p + i, "mods/", 5) || p[i + 13] != '/') continue;
        for (k = 0; k < 8 && mb_spell_salt_char(p[i + 5 + k], k == 0); ++k) {}
        if (k < 8) continue;
        /* a namespace other than the mod's own wins: it is the one serving has to map */
        if (!sp->found[0] || (sp->own && !strncmp(sp->found, sp->own, 8) && strncmp((const char *)p + i + 5, sp->own, 8))) {
            memcpy(sp->found, p + i + 5, 8);
            sp->found[8] = 0;
        }
    }
}

static void mb_spell_feed(mb_spell *sp, const unsigned char *buf, size_t got)
{
    unsigned char win[26];
    size_t head = got < 13 ? got : 13;
    if (sp->ntail) {
        memcpy(win, sp->tail, sp->ntail);
        memcpy(win + sp->ntail, buf, head);
        mb_spell_at(sp, win, sp->ntail + head, sp->ntail);
    }
    mb_spell_at(sp, buf, got, got);
    if (got >= 13) { memcpy(sp->tail, buf + got - 13, 13); sp->ntail = 13; }
    else {
        size_t keep = sp->ntail + got > 13 ? 13 - got : sp->ntail;
        memmove(sp->tail, sp->tail + sp->ntail - keep, keep);
        memcpy(sp->tail + keep, buf, got);
        sp->ntail = keep + got;
    }
}

/* A file's first bytes, kept beside its hash for the stock match (SH_MB_STOCK_HEAD). */

void mb_head_feed(mb_head *hd, const unsigned char *p, size_t n)
{
    size_t room = sizeof hd->bytes - hd->len;
    if (n > room) n = room;
    memcpy(hd->bytes + hd->len, p, n);
    hd->len += n;
}


/* Remember large read-only cache files after the manifest's SHA has been checked. Building
 * the hardlinked release still opens each file (denying writes) and compares Windows file
 * identity, birth, length and write time. A copy, edit, eviction or collision just costs a
 * hash. Never skip spell scanning or a caller's explicit request to hash a file. */
typedef struct mb_verified {
    BY_HANDLE_FILE_INFORMATION info;
    LARGE_INTEGER changed;
    int loaded;
    char sha[65];
} mb_verified;

static mb_verified g_verified[4096];
static SRWLOCK g_verified_lock = SRWLOCK_INIT;

static mb_verified *mb_verified_slot(const BY_HANDLE_FILE_INFORMATION *f)
{
    unsigned pos = f->nFileIndexLow ^ f->nFileIndexHigh ^ f->dwVolumeSerialNumber;
    return &g_verified[pos % _countof(g_verified)];
}

static int mb_verified_digest(HANDLE h, unsigned long long *bytes, char digest[65], int record, int strict)
{
    BY_HANDLE_FILE_INFORMATION f;
    if (!GetFileInformationByHandle(h, &f) || !(f.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ||
        (!f.nFileIndexLow && !f.nFileIndexHigh)) return 0;
    unsigned long long size = ((unsigned long long)f.nFileSizeHigh << 32) | f.nFileSizeLow;
    if (size < 256 * 1024) return 0;
    FILE_BASIC_INFO basic;
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic)) return 0;
    mb_verified *slot = mb_verified_slot(&f);
    if (record) {
        if (*bytes != size) return 0;
        AcquireSRWLockExclusive(&g_verified_lock);
        slot->info = f;
        slot->changed = basic.ChangeTime;
        slot->loaded = 0;
        memcpy(slot->sha, digest, 65);
        ReleaseSRWLockExclusive(&g_verified_lock);
        return 1;
    }
    AcquireSRWLockShared(&g_verified_lock);
    const BY_HANDLE_FILE_INFORMATION *old = &slot->info;
    int hit = slot->sha[0] && old->nFileIndexLow == f.nFileIndexLow && old->nFileIndexHigh == f.nFileIndexHigh &&
              old->dwVolumeSerialNumber == f.dwVolumeSerialNumber && old->nFileSizeLow == f.nFileSizeLow &&
              old->nFileSizeHigh == f.nFileSizeHigh && !CompareFileTime(&old->ftCreationTime, &f.ftCreationTime) &&
              !CompareFileTime(&old->ftLastWriteTime, &f.ftLastWriteTime) &&
              ((!strict && !slot->loaded) || (basic.ChangeTime.QuadPart && slot->changed.QuadPart == basic.ChangeTime.QuadPart));
    if (hit) {
        memcpy(digest, slot->sha, 65);
        if (bytes) *bytes = size;
    }
    ReleaseSRWLockShared(&g_verified_lock);
    return hit;
}

void sh_mb_note_verified(const wchar_t *path, unsigned long long size, const char sha[65])
{
    if (size < 256 * 1024) return;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char digest[65];
        memcpy(digest, sha, 65);
        (void)mb_verified_digest(h, &size, digest, 1, 0);
        CloseHandle(h);
    }
}

int sh_mb_handle_verified(void *h, unsigned long long size, const char sha[65])
{
    char digest[65];
    unsigned long long actual = 0;
    return mb_verified_digest(h, &actual, digest, 0, 1) && actual == size && !memcmp(sha, digest, 65);
}

int sh_mb_is_verified(const char *path, unsigned long long size, const char sha[65])
{
    if (size < 256 * 1024) return 0;
    wchar_t *w = sh_mb_wpath(path);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int ok = sh_mb_handle_verified(h, size, sha);
    if (ok) {
        char digest[65];
        memcpy(digest, sha, 65);
        (void)mb_verified_digest(h, &size, digest, 1, 0);
    }
    CloseHandle(h);
    return ok;
}

/* Keep one optional verification index beside the immutable release build. Use only
 * identities we can still open read-only, and include filesystem change time after
 * making the hardlinks. Missing, stale or torn indexes cause normal verification. */
void sh_mb_release_index(const char *folder, const sh_mb_bundle *built)
{
    wchar_t *root = sh_mb_wpath(folder);
    if (!root) return;
    wchar_t *name = mb_file_wpath(root, ".build/verified.cache");
    if (!name) { free(root); return; }
    HANDLE file = CreateFileW(name, built ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, NULL,
                              built ? CREATE_NEW : OPEN_EXISTING, 0, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        if (built) {
            for (size_t i = 0; i < built->file_count; i++) {
                const sh_mb_file *f = &built->files[i];
                if (f->stock || f->absent || f->size < 256 * 1024 || !f->blob[0]) continue;
                wchar_t *path = mb_file_wpath(root, f->path);
                HANDLE h = path ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL)
                                : INVALID_HANDLE_VALUE;
                free(path);
                if (h == INVALID_HANDLE_VALUE) continue;
                FILE_BASIC_INFO basic;
                mb_verified row = {0};
                int ok = GetFileInformationByHandle(h, &row.info) && (row.info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) &&
                         GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic);
                CloseHandle(h);
                if (!ok) continue;
                row.changed = basic.ChangeTime;
                memcpy(row.sha, f->blob, 65);
                if (!WriteFile(file, &row, sizeof row, &n, NULL) || n != sizeof row) break;
            }
        } else {
            mb_verified row;
            while (ReadFile(file, &row, sizeof row, &n, NULL) && n == sizeof row) {
                if (row.sha[64] || strspn(row.sha, "0123456789abcdef") != 64) continue;
                AcquireSRWLockExclusive(&g_verified_lock);
                row.loaded = 1;
                *mb_verified_slot(&row.info) = row;
                ReleaseSRWLockExclusive(&g_verified_lock);
            }
        }
        CloseHandle(file);
    }
    free(name);
    free(root);
}

/* The file cache's records (see "the file cache" below). */

static int mb_hash_wfile(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1])
{
    return mb_hash_wfile_spell(path, size, out, NULL, NULL);
}

int mb_hash_wfile_spell(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1], mb_spell *sp,
                               mb_head *hd)
{
    HANDLE h;
    unsigned char *buf;
    DWORD got;
    sh_file_digest s;
    unsigned long long total = 0;
    int ok = 1;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!sp && hd && mb_verified_digest(h, size, out, 0, 0)) {
        ok = ReadFile(h, hd->bytes, sizeof hd->bytes, &got, NULL);
        if (ok) hd->len = got;
        CloseHandle(h);
        return ok;
    }
    buf = (unsigned char *)malloc(MB_READ_CHUNK);
    if (!buf) { CloseHandle(h); return 0; }
    sh_file_digest_init(&s, MB_READ_CHUNK);
    for (;;) {
        if (!ReadFile(h, buf, MB_READ_CHUNK, &got, NULL)) { ok = 0; break; }
        if (got == 0) break;
        if (!sh_file_digest_update(&s, buf, got)) { ok = 0; break; }
        if (sp) mb_spell_feed(sp, buf, got);
        if (hd) mb_head_feed(hd, buf, got);
        total += got;
    }
    free(buf);
    if (ok) {
        ok = sh_file_digest_final(&s, out);
        if (ok && !sp && !hd) (void)mb_verified_digest(h, &total, out, 1, 0);
    } else sh_file_digest_drop(&s);
    CloseHandle(h);
    if (!ok) return 0;
    if (size) *size = total;
    return 1;
}

int sh_mb_sha256_file(const char *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1])
{
    wchar_t *w = sh_mb_wpath(path);
    int ok;
    if (!w) return 0;
    ok = mb_hash_wfile(w, size, out);
    free(w);
    return ok;
}

/* ----------------------------------------------------------- JSON tree ---- */
/* Strict validation (UTF-8, duplicate keys, syntax) then shared decoded DOM (mp_json.h). */

mpj *mb_json_parse(const char *text, size_t len, char **cause)
{
    sh_json_kind kind;
    sh_json_error err = {0};
    mpj *v;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) { text += 3; len -= 3; }
    if (!sh_json_validate_ex(text, len, MB_JSON_DEPTH, &kind, &err)) {
        mb_cause(cause, "invalid JSON at byte %zu: %s", err.offset, err.reason ? err.reason : "syntax error");
        return NULL;
    }
    v = mpj_parse_decoded(text, len, MB_JSON_DEPTH);
    if (!v) {
        mb_cause(cause, "JSON could not be read (strings must be valid Unicode)");
        return NULL;
    }
    return v;
}

int mb_json_canon(const mpj *v, mb_buf *b, char **cause)
{
    char bad[128] = "";
    size_t len = 0;
    char *text = mpj_dump_canonical(v, &len, bad, sizeof bad);
    if (!text) {
        if (bad[0]) mb_cause(cause, "number %s is not a plain integer or fixed decimal", bad);
        return 0;
    }
    mb_put(b, text, len);
    free(text);
    return !b->oom;
}

/* qsort_s comparator over member indices of an mpj object passed as context. */
int mb_key_cmp(void *ctx, const void *a, const void *b)
{
    const mpj *o = (const mpj *)ctx;
    int x = *(const int *)a, y = *(const int *)b;
    size_t nx = o->klens[x], ny = o->klens[y];
    int c = memcmp(o->keys[x], o->keys[y], nx < ny ? nx : ny);
    if (c) return c;
    return nx < ny ? -1 : nx > ny ? 1 : 0;
}

/* The type sh_mb_scan_needs reports a sound of DOOM's own named by its event with (compared by address): no file
 * holds it, so it is not a need (mb_need_cb keeps it in the file's events). */
const char MB_SOUND_EVENT[] = "soundEvent";

/* ------------------------------------------------- decl type spellings ---- */
/* generated/decls/<folder>/ to the engine's type name, from the 13954591 snap_gameresources.index and
 * gameresources.index decl rows (278 folders), sorted by folder for bsearch. `renderparm` carries one
 * renderProg row in the archive; its type is renderParm. */
const mb_decl_type MB_DECL_TYPES[] = {
    {"accolade","accolade"},{"actormodifier","actorModifier"},{"actorpopulation","actorPopulation"},{"advancedscreenviewshake","advancedScreenViewShake"},
    {"aibehavior","aiBehavior"},{"aibehaviorevents","aiBehaviorEvents"},{"aibehaviorvo","aiBehaviorVo"},{"aicomponent_attack","aiComponent_Attack"},
    {"aicomponent_cacodemon","aiComponent_Cacodemon"},{"aicomponent_cyberdemon","aiComponent_Cyberdemon"},{"aicomponent_extendedsense","aiComponent_ExtendedSense"},{"aicomponent_flight","aiComponent_Flight"},
    {"aicomponent_hellknight","aiComponent_Hellknight"},{"aicomponent_jetpack","aiComponent_Jetpack"},{"aicomponent_lasertargeter","aiComponent_LaserTargeter"},{"aicomponent_lostsoul","aiComponent_LostSoul"},
    {"aicomponent_missilebarrage","aiComponent_MissileBarrage"},{"aicomponent_oliviasguard","aiComponent_OliviasGuard"},{"aicomponent_pathmanager","aiComponent_PathManager"},{"aicomponent_positionawareness","aiComponent_PositionAwareness"},
    {"aicomponent_prototypes","aiComponent_Prototypes"},{"aicomponent_resurrector","aiComponent_Resurrector"},{"aicomponent_scythe","aiComponent_Scythe"},{"aicomponent_spidermastermind","aiComponent_SpiderMastermind"},
    {"aicomponent_strategy","aiComponent_Strategy"},{"aicomponent_transientfocus","aiComponent_TransientFocus"},{"aicomponent_waveblast","aiComponent_WaveBlast"},{"aievent","aiEvent"},
    {"aifsmmanager","aiFSMManager"},{"aiglobalsettings","aiGlobalSettings"},{"aimassist","aimAssist"},{"aimonstertypeinheritance","aiMonsterTypeInheritance"},
    {"aimovementgraph","aiMovementGraph"},{"aipaingraph","AIPainGraph"},{"aipoolnumbers","aiPoolNumbers"},{"aipositioningparms","aiPositioningParms"},
    {"aisensorysettings","aiSensorySettings"},{"aispawntimesettings","aiSpawnTimeSettings"},{"aithreatmanagement","aiThreatManagement"},{"aiturnparms","aiTurnParms"},
    {"aivignettegraph","aiVignetteGraph"},{"aivoiceover","aiVoiceOver"},{"ammo","ammo"},{"animweb","animWeb"},
    {"arcadescoring","arcadeScoring"},{"argui","arGui"},{"articulatedfigure","articulatedFigure"},{"attackgraph","attackGraph"},
    {"audiolog","audioLog"},{"audiologstory","audioLogStory"},{"berzerkattack","berzerkattack"},{"boostpack","boostPack"},
    {"botbehaviortreemanager","botBehaviorTreeManager"},{"botdef","botDef"},{"botskilldef","botSkillDef"},{"breakable","breakable"},
    {"cameratrigger","cameraTrigger"},{"challengelist","challengeList"},{"chargeattack","chargeattack"},{"cheatcode","cheatCode"},
    {"cloth","cloth"},{"codex","codex"},{"collectibles","collectibles"},{"combatencounterscoring","combatEncounterScoring"},
    {"commodities","commodities"},{"commodityconversion","commodityconversion"},{"commoditywallet","commodityWallet"},{"credits","credits"},
    {"damage","damage"},{"deathcamdef","deathCamDef"},{"decoyhologram","decoyHologram"},{"designsystem_turret_upgrades","designSystem_turret_upgrades"},
    {"designsystem_upgrades","designSystem_upgrades"},{"devinvloadout","devInvLoadout"},{"devmenuoption","devMenuOption"},{"dynamicchallenge","dynamicChallenge"},
    {"ebolt","ebolt"},{"entitydamage","entityDamage"},{"entitydef","entityDef"},{"entitydeffloatlist","entityDefFloatList"},
    {"env","env"},{"explosion","explosion"},{"faction","faction"},{"factiongraph","factionGraph"},
    {"fkgraph","FKGraph"},{"flare","flare"},{"focusattack","focusattack"},{"footstepevents","footstepEvents"},
    {"fx","fx"},{"gamedifficulty","gameDifficulty"},{"gameeventcallout","gameEventCallout"},{"gamefacts","gamefacts"},
    {"gamemode","gameMode"},{"gorebehavior","goreBehavior"},{"goregraph","goreGraph"},{"gorewounds","gorewounds"},
    {"hackmodule","hackModule"},{"handsbobcycle","handsBobCycle"},{"hotspot","hotSpot"},{"ignoremodeui","ignoreModeUI"},
    {"impactsounds","impactSounds"},{"interaction","interaction"},{"inventoryitem","inventoryItem"},{"jumpboots","jumpBoots"},
    {"layer","layer"},{"loadout","loadout"},{"loadoutarmor","loadoutArmor"},{"lootdrop","lootDrop"},
    {"mapeolstats","mapEOLStats"},{"mapinfo","mapInfo"},{"material","material"},{"md6def","md6Def"},
    {"metric","metric"},{"missionselectinfolist","missionSelectInfoList"},{"nineslice","nineSlice"},{"objective","objective"},
    {"onlinelevel","onlineLevel"},{"outlines","outlines"},{"particle","particle"},{"perkgroups","perkGroups"},
    {"perks","perks"},{"playerprops","playerProps"},{"progressionmanager","progressionManager"},{"projectile","projectile"},
    {"projectileimpacteffect","projectileImpactEffect"},{"proparcademode","propArcadeMode"},{"propattribs","propAttribs"},{"propbecomedemon","propBecomeDemon"},
    {"propbecomedemonthink","propBecomeDemonThink"},{"propbillboard","propBillboard"},{"propbreakable","propBreakable"},{"propcoopammo","propCoopAmmo"},
    {"propcoopbackpack","propCoopBackpack"},{"propcooprotatebob","propCoopRotateBob"},{"propdamage","propDamage"},{"prophealth","propHealth"},
    {"propincomingdemon","propIncomingDemon"},{"propitem","propItem"},{"propmoveable","propMoveable"},{"propstatuseffect","propStatusEffect"},
    {"propthinkfreezetag","propThinkFreezeTag"},{"propthinksouldrop","propThinkSoulDrop"},{"propuniversalammo","propUniversalAmmo"},{"propusefreezetag","propUseFreezeTag"},
    {"propusesouldrop","propUseSoulDrop"},{"pvpmap","pvpMap"},{"renderparm","renderParm"},{"renderprog","renderProg"},
    {"renderprogflag","renderProgFlag"},{"researchdossierorder","researchDossierOrder"},{"researchunlockablegroup","researchUnlockableGroup"},{"rewardtable","rewardTable"},
    {"ribbon","ribbon"},{"rumble","rumble"},{"screenviewshake","screenViewShake"},{"securityunlock","securityUnlock"},
    {"shellmenu","shellMenu"},{"simplehealthcomponents","simpleHealthComponents"},{"skins","skins"},{"snapaiencounter","snapAIEncounter"},
    {"snapaiencountertable","snapAIEncounterTable"},{"snapaiscore","snapAIScore"},{"snapbackgrounddef","snapBackgroundDef"},{"snapcaplist","snapCapList"},
    {"snapcustomicon","snapCustomIcon"},{"snapcustomtileoptions","snapCustomTileOptions"},{"snapdroppable","snapDroppable"},{"snapeditorassetbank","snapEditorAssetBank"},
    {"snapeditorentitybank","snapEditorEntityBank"},{"snapeditorentitydef","snapEditorEntityDef"},{"snapeditorsettings","snapEditorSettings"},{"snapentitystateiconbank","snapEntityStateIconBank"},
    {"snaplayers","snapLayers"},{"snapmoduleinfo","snapModuleInfo"},{"snappalette","snapPalette"},{"snappalettegroup","snapPaletteGroup"},
    {"snappropertyinspector_angle","snapPropertyInspector_Angle"},{"snappropertyinspector_animwebpath","snapPropertyInspector_AnimWebPath"},{"snappropertyinspector_bitflag","snapPropertyInspector_BitFlag"},{"snappropertyinspector_blockingvolumerendermodel","snapPropertyInspector_BlockingVolumeRenderModel"},
    {"snappropertyinspector_bool","snapPropertyInspector_Bool"},{"snappropertyinspector_cachedentity","snapPropertyInspector_CachedEntity"},{"snappropertyinspector_capdecl","snapPropertyInspector_CapDecl"},{"snappropertyinspector_color","snapPropertyInspector_Color"},
    {"snappropertyinspector_colorswatch","snapPropertyInspector_ColorSwatch"},{"snappropertyinspector_decal","snapPropertyInspector_Decal"},{"snappropertyinspector_doorproperties","snapPropertyInspector_DoorProperties"},{"snappropertyinspector_droppabledecl","snapPropertyInspector_DroppableDecl"},
    {"snappropertyinspector_echoproperty","snapPropertyInspector_EchoProperty"},{"snappropertyinspector_enablebobandrotate","snapPropertyInspector_EnableBobAndRotate"},{"snappropertyinspector_encounterdecl","snapPropertyInspector_EncounterDecl"},{"snappropertyinspector_encounterdecllist","snapPropertyInspector_EncounterDeclList"},
    {"snappropertyinspector_entitypicker","snapPropertyInspector_EntityPicker"},{"snappropertyinspector_enum","snapPropertyInspector_Enum"},{"snappropertyinspector_enum_powercorestation","snapPropertyInspector_Enum_PowerCoreStation"},{"snappropertyinspector_environment","snapPropertyInspector_Environment"},
    {"snappropertyinspector_float","snapPropertyInspector_Float"},{"snappropertyinspector_gamecalloutdecl","snapPropertyInspector_GameCalloutDecl"},{"snappropertyinspector_guiscale","snapPropertyInspector_GuiScale"},{"snappropertyinspector_hideatstart","snapPropertyInspector_HideAtStart"},
    {"snappropertyinspector_hudinfo","snapPropertyInspector_HudInfo"},{"snappropertyinspector_icon","snapPropertyInspector_Icon"},{"snappropertyinspector_int","snapPropertyInspector_Int"},{"snappropertyinspector_inventorydecl","snapPropertyInspector_InventoryDecl"},
    {"snappropertyinspector_lightcolor","snapPropertyInspector_LightColor"},{"snappropertyinspector_lightintensity","snapPropertyInspector_LightIntensity"},{"snappropertyinspector_loadoutweapons","snapPropertyInspector_LoadoutWeapons"},{"snappropertyinspector_material","snapPropertyInspector_Material"},
    {"snappropertyinspector_musicdecl","snapPropertyInspector_MusicDecl"},{"snappropertyinspector_percentage","snapPropertyInspector_Percentage"},{"snappropertyinspector_playermodifier","snapPropertyInspector_PlayerModifier"},{"snappropertyinspector_playerresource","snapPropertyInspector_PlayerResource"},
    {"snappropertyinspector_propfx","snapPropertyInspector_PropFX"},{"snappropertyinspector_publishedmap","snapPropertyInspector_PublishedMap"},{"snappropertyinspector_radius","snapPropertyInspector_Radius"},{"snappropertyinspector_range_float","snapPropertyInspector_Range_Float"},
    {"snappropertyinspector_range_int","snapPropertyInspector_Range_Int"},{"snappropertyinspector_range_time","snapPropertyInspector_Range_Time"},{"snappropertyinspector_rendermodel","snapPropertyInspector_RenderModel"},{"snappropertyinspector_rotation","snapPropertyInspector_Rotation"},
    {"snappropertyinspector_spawnerpair","snapPropertyInspector_SpawnerPair"},{"snappropertyinspector_speakerdecl","snapPropertyInspector_SpeakerDecl"},{"snappropertyinspector_statuseffectdecl","snapPropertyInspector_StatusEffectDecl"},{"snappropertyinspector_stringbuilder","snapPropertyInspector_StringBuilder"},
    {"snappropertyinspector_stringparamlist","snapPropertyInspector_StringParamList"},{"snappropertyinspector_text","snapPropertyInspector_Text"},{"snappropertyinspector_time","snapPropertyInspector_Time"},{"snappropertyinspector_vec2","snapPropertyInspector_Vec2"},
    {"snappropertyinspector_vec3","snapPropertyInspector_Vec3"},{"snappropertyinspector_vec4","snapPropertyInspector_Vec4"},{"snappropertyinspector_vodecl","snapPropertyInspector_VoDecl"},{"snappropertyinspector_weaponcomponentfromentity","snapPropertyInspector_WeaponComponentFromEntity"},
    {"snappropertyinspector_weaponfilter","snapPropertyInspector_WeaponFilter"},{"snappropertyinspector_whitelistencounterdecl","snapPropertyInspector_WhiteListEncounterDecl"},{"snappropertyinspector_whitelistencounterdecllist","snapPropertyInspector_WhiteListEncounterDeclList"},{"snaptileimage","snapTileImage"},
    {"snaptutorial","snapTutorial"},{"snaptutorialmaplist","snapTutorialMapList"},{"sound","sound"},{"spawninfluencer","spawnInfluencer"},
    {"staticimage","staticImage"},{"statuseffect","statusEffect"},{"summonweapon","summonweapon"},{"syncinteractions","syncInteractions"},
    {"table","table"},{"targeting","targeting"},{"throwable","throwable"},{"tooltip","tooltip"},
    {"trackingparms","trackingParms"},{"tutorialevent","tutorialEvent"},{"twitchpain","twitchPain"},{"uicallout","uicallout"},
    {"universaltraversaltable","universalTraversalTable"},{"unlock","unlock"},{"unlockable","unlockable"},{"unlockarmor","unlockArmor"},
    {"unlockinventory","unlockInventory"},{"unlockmodel","unlockModel"},{"unlocksnaptile","unlockSnapTile"},{"unlockvanity","unlockVanity"},
    {"upgrade","upgrade"},{"walkik","walkIK"},{"weapon","weapon"},{"weapondataarccannon","weaponDataArcCannon"},
    {"weapondatachaingun","weaponDataChainGun"},{"weapondatachainsaw","weaponDataChainsaw"},{"weapondatachainsawslice","weaponDataChainsawSlice"},{"weapondatachargeablepistol","weaponDataChargeablePistol"},
    {"weapondatachargeball","weaponDataChargeball"},{"weapondatadoublebarrelshotgun","weaponDataDoubleBarrelShotgun"},{"weapondatalightninggun","weaponDataLightningGun"},{"weapondatamancubusgland","weaponDataMancubusGland"},
    {"weapondataplasmarifle","weaponDataPlasmaRifle"},{"weapondatarailgun","weaponDataRailGun"},{"weapondatasalvocannon","weaponDataSalvoCannon"},{"weapondatastaticcannon","weaponDataStaticCannon"},
    {"weaponreticle","weaponReticle"},{"weaponreticleswfinfo","weaponReticleSWFInfo"}
};
const size_t MB_DECL_TYPES_COUNT = sizeof MB_DECL_TYPES / sizeof MB_DECL_TYPES[0];

static int mb_decl_type_cmp(const void *key, const void *row)
{
    return strcmp((const char *)key, ((const mb_decl_type *)row)->folder);
}

const char *sh_mb_decl_type(const char *folder, size_t folder_len)
{
    char key[64];
    const mb_decl_type *hit;
    size_t i;
    if (!folder || folder_len == 0 || folder_len >= sizeof key) return NULL;
    for (i = 0; i < folder_len; i++) {
        char c = folder[i];
        key[i] = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    }
    key[folder_len] = 0;
    hit = (const mb_decl_type *)bsearch(key, MB_DECL_TYPES, sizeof MB_DECL_TYPES / sizeof MB_DECL_TYPES[0],
                                        sizeof MB_DECL_TYPES[0], mb_decl_type_cmp);
    return hit ? hit->type : NULL;
}

/* ------------------------------------------------------ name rules -------- */

static int mb_path_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c && strchr("._-$+@~()[]' ", c) != NULL);
}

/* Set *cause (when cause is not NULL) to the formatted sentence, replacing
 * what it held. Returns 0, the failure the caller returns. */
int mb_cause(char **cause, const char *fmt, ...)
{
    va_list ap;
    char *text;
    if (!cause) return 0;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    free(*cause);
    *cause = text ? text : _strdup("out of memory");
    return 0;
}

int sh_mb_check_request(const char *r, char **cause)
{
    size_t n, i, seg = 0;
    if (!r || !r[0]) return mb_cause(cause, "empty path");
    n = strlen(r);
    if (r[0] == '/' || r[0] == '\\' || (n > 1 && r[1] == ':'))
        return mb_cause(cause, "absolute path: %s", r);
    for (i = 0; i <= n; i++) {
        char c = r[i];
        if (c == '/' || c == 0) {
            size_t len = i - seg;
            if (len == 0) return mb_cause(cause, "empty path segment: %s", r);
            if ((len == 1 && r[seg] == '.') || (len == 2 && r[seg] == '.' && r[seg + 1] == '.'))
                return mb_cause(cause, "path traversal segment: %s", r);
            if (r[i - 1] == '.' || r[i - 1] == ' ')
                return mb_cause(cause, "path segment ends with '.' or a space: %s", r);
            if (r[seg] == ' ') return mb_cause(cause, "path segment starts with a space: %s", r);
            seg = i + 1;
            continue;
        }
        if (c == '\\') return mb_cause(cause, "backslash in path: %s", r);
        if (!mb_path_char(c)) {
            /* The character itself (a UTF-8 sequence decoded), named in plain words. */
            const unsigned char *u = (const unsigned char *)r + i;
            unsigned long cp = u[0];
            char *why;
            if (u[0] >= 0xc2 && u[0] < 0xe0 && (u[1] & 0xc0) == 0x80) cp = ((u[0] & 0x1fu) << 6) | (u[1] & 0x3fu);
            else if (u[0] >= 0xe0 && u[0] < 0xf0 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80)
                cp = ((u[0] & 0x0fu) << 12) | ((u[1] & 0x3fu) << 6) | (u[2] & 0x3fu);
            else if (u[0] >= 0xf0 && u[0] < 0xf5 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80 && (u[3] & 0xc0) == 0x80)
                cp = ((u[0] & 0x07ul) << 18) | ((u[1] & 0x3ful) << 12) | ((u[2] & 0x3ful) << 6) | (u[3] & 0x3ful);
            why = sh_reason(SH_REASON_NAME, (long)cp, r, 0);
            mb_cause(cause, "%s", why ? why : "a file name holds a character the game does not accept; rename it");
            free(why);
            return 0;
        }
    }
    return 1;
}

int sh_mb_extension_allowed(const char *request)
{
    static const char *const allowed[] = { ".decl", ".bmd6model", ".bmd6skl", ".bmd6anim", ".bimage",
                                           ".bmodel", ".bcm", ".bnk", ".json", ".bin", ".vspv",
                                           ".fspv", ".cspv", ".mrpr", ".dmodel", ".pmodel", NULL };
    const char *slash = strrchr(request, '/');
    const char *dot = strrchr(slash ? slash : request, '.');
    size_t i;
    if (!dot) return 0;
    for (i = 0; allowed[i]; i++) if (mb_ieq_n(dot, strlen(dot), allowed[i])) return 1;
    /* A cooked movie only where the engine asks for one (modswf.c serves it). */
    if (mb_ieq_n(dot, strlen(dot), ".bswf")) return _strnicmp(request, "generated/swf/", 14) == 0;
    /* A script only in the mod's scripts folder (sh_mb_script_request). */
    if (mb_ieq_n(dot, strlen(dot), ".lua")) return sh_mb_script_request(request, NULL, NULL) > 0;
    /* Plain PCM audio assets served only under the mod's own mods/<salt>/ tree. */
    if (mb_ieq_n(dot, strlen(dot), ".wav")) return _strnicmp(request, "mods/", 5) == 0;
    /* A virtual-texture family member only at a name the engine's loader builds. */
    if (mb_ieq_n(dot, strlen(dot), ".mega2")) return sh_mb_vt_member(request, NULL, NULL);
    /* .baas_<class>, for example .baas_monster48 */
    if (strlen(dot) > 6 && mb_ieq_n(dot, 6, ".baas_")) {
        for (i = 6; dot[i]; i++)
            if (!((dot[i] >= 'a' && dot[i] <= 'z') || (dot[i] >= 'A' && dot[i] <= 'Z') ||
                  (dot[i] >= '0' && dot[i] <= '9') || dot[i] == '_')) return 0;
        return 1;
    }
    return 0;
}

int sh_mb_pointer_only_kind(const char *request)
{
    static const char *const kinds[] = { ".sbsp", ".ambientsh", ".tome", ".pages", NULL };
    const char *slash, *dot;
    size_t i;
    if (!request) return 0;
    slash = strrchr(request, '/');
    dot = strrchr(slash ? slash : request, '.');
    if (!dot) return 0;
    for (i = 0; kinds[i]; i++) if (mb_ieq_n(dot, strlen(dot), kinds[i])) return 1;
    return 0;
}

/* ------------------------------------------------------- mod scripts ---- */

int mb_sdk_lib(const char *name)
{
    const sh_script_sdk_lib *lib;
    for (lib = SH_SCRIPT_SDK_LIBS; lib->name; lib++)
        if (!strcmp(lib->name, name)) return 1;
    return 0;
}

int mb_script_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

int sh_mb_script_request(const char *request, const char **name, size_t *name_len)
{
    const char *p, *at, *slash;
    size_t n, i, len;
    int kind = SH_MB_SCRIPT_ENTRY;
    if (name) *name = NULL;
    if (name_len) *name_len = 0;
    n = request ? strlen(request) : 0;
    if (n < 4 || !mb_ieq_n(request + n - 4, 4, ".lua")) return 0;
    /* Entry scripts may also live under huds/ or crosshairs/. Only lib/ is require-only. */
    if (_strnicmp(request, "mods/", 5) != 0) return SH_MB_SCRIPT_MISPLACED;
    slash = strchr(request + 5, '/');
    if (!slash || slash == request + 5 || _strnicmp(slash + 1, "scripts/", 8) != 0) return SH_MB_SCRIPT_MISPLACED;
    p = slash + 9;
    if (_strnicmp(p, "lib/", 4) == 0) { p += 4; kind = SH_MB_SCRIPT_LIB; }
    at = request + n - 4;
    len = (size_t)(at - p);
    if (!len) return SH_MB_SCRIPT_MISPLACED;
    for (i = 0; i < len; i++) {
        if (kind == SH_MB_SCRIPT_ENTRY && p[i] == '/' && i && i+1 < len && p[i-1] != '/' &&
            ((i == 4 && !_strnicmp(p, "huds", 4)) || (i == 10 && !_strnicmp(p, "crosshairs", 10)))) continue;
        if (!mb_script_name_char(p[i])) return SH_MB_SCRIPT_MISPLACED;
    }
    if (name) *name = p;
    if (name_len) *name_len = len;
    return kind;
}

char *sh_mb_script_file_name(const char *request)
{
    const char *name = NULL;
    size_t len = 0;
    int kind = sh_mb_script_request(request, &name, &len);
    if (kind > 0) {
        char *path = sh_textf("scripts\\%s%.*s.lua", kind == SH_MB_SCRIPT_LIB ? "lib\\" : "", (int)len, name);
        char *slash = path ? strchr(path, '/') : NULL;
        if (slash) *slash = '\\';
        return path;
    }
    return sh_text(request ? request : "");
}

char *sh_mb_script_where(const char *child, const char *salt, const char *folder)
{
    char *where, *out, *p;
    (void)salt;
    (void)folder;
    where = sh_text(child ? child : "");
    if (!where) return NULL;
    for (p = where; *p; p++) if (*p == '/') *p = '\\';
    out = sh_textf("%s: a script goes in the mod's scripts folder, scripts\\ for the files that run or scripts\\lib\\ "
                   "for the files loaded with require, named with letters, digits, _ and -; move it there", where);
    free(where);
    return out;
}

volatile sh_mb_script_check_fn g_mb_script_check;

void sh_mb_set_script_check(sh_mb_script_check_fn fn)
{
    g_mb_script_check = fn;
}

sh_mb_extra_check_fn g_mb_extra_check;

void sh_mb_set_extra_check(sh_mb_extra_check_fn fn)
{
    g_mb_extra_check = fn;
}

/* The static pass's lexer: just enough of Lua 5.4's to step over comments,
 * strings and numbers and to see the registration calls. */
static int mbs_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int mbs_ident(char c) { return mbs_ident_start(c) || (c >= '0' && c <= '9'); }

/* At t[i] == '[': the level of a long bracket ([[ is 0, [==[ is 2), or -1. */
static int mbs_long_level(const char *t, size_t n, size_t i)
{
    size_t j = i + 1;
    int level = 0;
    while (j < n && t[j] == '=') { level++; j++; }
    return j < n && t[j] == '[' ? level : -1;
}

/* Past the long bracket opening at i (level `level`) and its closing. */
static size_t mbs_skip_long(const char *t, size_t n, size_t i, int level, int *line)
{
    size_t j = i + (size_t)level + 2;
    for (; j < n; j++) {
        if (t[j] == '\n') (*line)++;
        else if (t[j] == ']') {
            size_t k = j + 1;
            int e = 0;
            while (k < n && t[k] == '=') { e++; k++; }
            if (e == level && k < n && t[k] == ']') return k + 1;
        }
    }
    return n;
}

/* Past the short string opening at i; *escaped when it holds a backslash. */
static size_t mbs_skip_short(const char *t, size_t n, size_t i, int *line, int *escaped)
{
    char q = t[i];
    size_t j = i + 1;
    if (escaped) *escaped = 0;
    while (j < n && t[j] != q) {
        if (t[j] == '\n') { (*line)++; return j; }          /* unfinished: the compile check names it */
        if (t[j] == '\\') {
            if (escaped) *escaped = 1;
            if (j + 1 < n && t[j + 1] == '\n') (*line)++;
            j += 2;
            continue;
        }
        j++;
    }
    return j < n ? j + 1 : n;
}

/* Past whitespace and comments from i. */
static size_t mbs_skip_space(const char *t, size_t n, size_t i, int *line)
{
    while (i < n) {
        char c = t[i];
        if (c == '\n') { (*line)++; i++; }
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') i++;
        else if (c == '-' && i + 1 < n && t[i + 1] == '-') {
            int level;
            i += 2;
            if (i < n && t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) i = mbs_skip_long(t, n, i, level, line);
            else while (i < n && t[i] != '\n') i++;
        } else break;
    }
    return i;
}

/* A string literal at i: 1 with its contents (a short string without escapes,
 * or a long string), 0 for anything else. *end is past what was read. */
static int mbs_literal(const char *t, size_t n, size_t i, int *line, const char **s, size_t *len, size_t *end)
{
    int level, escaped = 0;
    *end = i;
    if (i >= n) return 0;
    if (t[i] == '"' || t[i] == '\'') {
        size_t j = mbs_skip_short(t, n, i, line, &escaped);
        *end = j;
        if (escaped || j < i + 2 || t[j - 1] != t[i]) return 0;
        *s = t + i + 1;
        *len = j - i - 2;
        return 1;
    }
    if (t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) {
        size_t open = i + (size_t)level + 2, j = mbs_skip_long(t, n, i, level, line);
        *end = j;
        if (j < open + (size_t)level + 2) return 0;
        if (open < n && t[open] == '\n') open++;               /* Lua drops a first newline */
        *s = t + open;
        *len = j - (size_t)level - 2 - open;
        return 1;
    }
    return 0;
}

/* After the callee at i: "(" literal, or a bare string argument when
 * `bare_ok`. 1 literal, 0 a call with another argument, -1 not a call. */
static int mbs_call_arg(const char *t, size_t n, size_t i, int bare_ok, const char **s, size_t *len)
{
    int line = 0;
    size_t end;
    i = mbs_skip_space(t, n, i, &line);
    if (i >= n) return -1;
    if (t[i] == '(') {
        i = mbs_skip_space(t, n, i + 1, &line);
        if (!mbs_literal(t, n, i, &line, s, len, &end)) return 0;
        end = mbs_skip_space(t, n, end, &line);
        return end < n && (t[end] == ',' || t[end] == ')') ? 1 : 0;
    }
    if (bare_ok && (t[i] == '"' || t[i] == '\'' || t[i] == '[')) return mbs_literal(t, n, i, &line, s, len, &end) ? 1 : 0;
    return -1;
}

/* One argument of a call, at i (after its "(" or ","): 1 with a string literal, 2 with the literal of
 * native("<name>") (*native_at the word native), 0 for anything computed. *next is at the "," or ")" that ends the
 * argument (n when the text ends first). */
static int mbs_arg(const char *t, size_t n, size_t i, const char **s, size_t *len, size_t *native_at, size_t *next)
{
    int line = 0, depth = 0;
    size_t end, j;
    i = mbs_skip_space(t, n, i, &line);
    if (mbs_literal(t, n, i, &line, s, len, &end)) {
        j = mbs_skip_space(t, n, end, &line);
        if (j >= n || t[j] == ',' || t[j] == ')') { *next = j; return 1; }
    } else if (i + 6 < n && !memcmp(t + i, "native", 6) && !mbs_ident(t[i + 6]) && mbs_call_arg(t, n, i + 6, 1, s, len) == 1) {
        const char *skip;
        size_t skip_len;
        j = mbs_skip_space(t, n, i + 6, &line);
        if (t[j] == '(') {
            j = mbs_skip_space(t, n, j + 1, &line);
            (void)mbs_literal(t, n, j, &line, &skip, &skip_len, &end);
            j = mbs_skip_space(t, n, end, &line) + 1;              /* past its ")" */
        } else {
            (void)mbs_literal(t, n, j, &line, &skip, &skip_len, &end);
            j = end;
        }
        j = mbs_skip_space(t, n, j, &line);
        if (j >= n || t[j] == ',' || t[j] == ')') { *native_at = i; *next = j; return 2; }
    }
    /* computed: to the "," or ")" that ends it, over brackets, blocks, strings and comments */
    for (j = i; j < n;) {
        size_t k = mbs_skip_space(t, n, j, &line);
        char c;
        if (k != j) { j = k; continue; }
        c = t[j];
        if (c == '"' || c == '\'') { j = mbs_skip_short(t, n, j, &line, NULL); continue; }
        if (c == '[') {
            int level = mbs_long_level(t, n, j);
            if (level >= 0) { j = mbs_skip_long(t, n, j, level, &line); continue; }
        }
        if (mbs_ident_start(c)) {
            size_t w = j;
            while (j < n && mbs_ident(t[j])) j++;
            if ((j - w == 8 && !memcmp(t + w, "function", 8)) || (j - w == 2 && (!memcmp(t + w, "do", 2) || !memcmp(t + w, "if", 2))) ||
                (j - w == 6 && !memcmp(t + w, "repeat", 6)))
                depth++;
            else if (depth && ((j - w == 3 && !memcmp(t + w, "end", 3)) || (j - w == 5 && !memcmp(t + w, "until", 5)))) depth--;
            continue;
        }
        if (c == '(' || c == '{' || c == '[') depth++;
        else if (c == ')' || c == '}' || c == ']') { if (!depth) break; depth--; }
        else if (c == ',' && !depth) break;
        j++;
    }
    *next = j;
    return 0;
}

/* The local a script gave an SDK library: `<name> = require("<lib>")`, for the calls made through it. */
typedef struct mbs_alias { const char *name; size_t len; char lib; } mbs_alias;
typedef struct mbs_scan {
    mbs_alias alias[32];
    int naliases, local_name, function_args, depth;
    int scopes[32];
    size_t native_done;        /* a native(...) reported as its call's argument: not reported again by itself */
} mbs_scan;

/* Keep the historical dot-bind convention for wrapper libraries. Only
 * known kits can imply ownership from a chained constructor. */
static char mbs_lib_kind(const char *lib, size_t lib_len)
{
    if (lib_len == 6 && !memcmp(lib, "weapon", 6)) return 'w';
    if (lib_len == 5 && !memcmp(lib, "enemy", 5)) return 'e';
    if (lib_len == 5 && !memcmp(lib, "world", 5)) return 'm';
    return lib_len ? 'b' : 0;
}

static int mbs_constructor(char lib, const char *word, size_t len)
{
    static const char *const enemy[] = { "ground_class", "flight_class", "stationary_class",
                                        "turret_class", "boss_class", NULL };
    if (lib != 'e' && lib != 'w') return 0;
    if (len == 5 && !memcmp(word, "class", 5)) return 1;
    for (int k = 0; lib == 'e' && enemy[k]; ++k)
        if (strlen(enemy[k]) == len && !memcmp(word, enemy[k], len)) return 1;
    return 0;
}

/* Consume a balanced constructor argument, including comments, strings and
 * nested callbacks. Return just past the immediately chained :bind. */
static size_t mbs_class_bind(const char *t, size_t n, size_t pos)
{
    int line = 0, depth = 0;
    pos = mbs_skip_space(t, n, pos, &line);
    if (pos >= n || (t[pos] != '(' && t[pos] != '{')) return 0;
    do {
        pos = mbs_skip_space(t, n, pos, &line);
        if (pos >= n) return 0;
        char c = t[pos];
        if (c == '"' || c == '\'') { pos = mbs_skip_short(t, n, pos, &line, NULL); continue; }
        if (c == '[') {
            int level = mbs_long_level(t, n, pos);
            if (level >= 0) { pos = mbs_skip_long(t, n, pos, level, &line); continue; }
        }
        if (c == '(' || c == '{' || c == '[') ++depth;
        if (c == ')' || c == '}' || c == ']') --depth;
        ++pos;
    } while (depth);
    pos = mbs_skip_space(t, n, pos, &line);
    if (pos >= n || t[pos] != ':') return 0;
    pos = mbs_skip_space(t, n, pos + 1, &line);
    if (pos + 4 >= n || memcmp(t + pos, "bind", 4) || mbs_ident(t[pos + 4])) return 0;
    return pos + 4;
}

/* require("<lib>") at `at` is assigned to a name: remember it for its asset calls. */
static void mbs_note_alias(mbs_scan *st, const char *t, size_t at, const char *lib, size_t lib_len)
{
    size_t e = at, s;
    char which = mbs_lib_kind(lib, lib_len);
    if (!which || st->naliases == (int)(sizeof st->alias / sizeof st->alias[0])) return;
    while (e && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r' || t[e - 1] == '\n')) e--;
    if (!e || t[e - 1] != '=' || (e > 1 && strchr("=~<>", t[e - 2]))) return;
    e--;
    while (e && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r' || t[e - 1] == '\n')) e--;
    s = e;
    while (s && mbs_ident(t[s - 1])) s--;
    if (s == e || !mbs_ident_start(t[s])) return;
    size_t pre = s;
    while (pre && isspace((unsigned char)t[pre - 1])) --pre;
    if (pre && (t[pre - 1] == '.' || t[pre - 1] == ':' || t[pre - 1] == ',')) return;
    st->scopes[st->naliases] = st->depth;
    st->alias[st->naliases].name = t + s;
    st->alias[st->naliases].len = e - s;
    st->alias[st->naliases++].lib = which;
}

/* The word [s, s + wl) is no field of anything: when it starts a call that takes an asset's name, report it
 * (modbundle.h SH_MB_SCRIPT_ASSET, SH_MB_SCRIPT_USES). `i` is past the word. */
static void mbs_asset_call(mbs_scan *st, const char *t, size_t n, size_t s, size_t wl, size_t i, int line,
                           sh_mb_script_call_fn fn, void *context, char forced)
{
    static const struct { const char *word; int arg; } plain[] = {
        { "native", 1 }, { "play_effect", 1 }, { "decl", 2 }, { "uses", 1 }, { "owns", 1 } };
    static const char *const audio[] = { "post_event", "play_wav", "play_speech", "play_at", "play_ai_sound", "event_action", "event_info" };
    const char *call = NULL, *name = NULL, *first = NULL;
    char callee[96];
    size_t nlen = 0, flen = 0, native_at = (size_t)-1, next = 0, k, j;
    int which = 1, l2 = 0, got, what = SH_MB_SCRIPT_ASSET;
    char lib = forced;
    if (forced == ':') call = "sound";
    for (k = 0; !forced && k < sizeof plain / sizeof plain[0] && !call; k++)
        if (strlen(plain[k].word) == wl && !memcmp(t + s, plain[k].word, wl)) { call = plain[k].word; which = plain[k].arg; }
    if (!call) {
        size_t e;
        if (lib) {}
        else if (wl == 6 && !memcmp(t + s, "entity", 6)) lib = 'E';
        else if (wl == 5 && !memcmp(t + s, "audio", 5)) lib = 'a';
        else if (wl == 3 && !memcmp(t + s, "hud", 3)) lib = 'h';
        for (k = 0; !lib && k < (size_t)st->naliases; k++)
            if (st->alias[k].len == wl && !memcmp(st->alias[k].name, t + s, wl)) lib = st->alias[k].lib;
        if (!lib) return;
        j = mbs_skip_space(t, n, i, &l2);
        if (j >= n || t[j] != '.' || (j + 1 < n && t[j + 1] == '.')) return;
        j = mbs_skip_space(t, n, j + 1, &l2);
        for (e = j; e < n && mbs_ident(t[e]); e++) {}
        if (lib == 'E' && e - j == 5 && !memcmp(t + j, "spawn", 5)) call = "spawn";
        else if ((lib == 'e' || lib == 'b') && e - j == 4 && !memcmp(t + j, "bind", 4)) call = "enemy.bind";
        else if (lib == 'm' && e - j == 15 && !memcmp(t + j, "register_module", 15)) call = "world.register_module";
        else if (mbs_constructor(lib, t + j, e - j)) {
            e = mbs_class_bind(t, n, e);
            if (!e) return;
            call = lib == 'e' ? "enemy.class" : "weapon.class";
        }
        else if (lib == 'w' && e - j == 8 && !memcmp(t + j, "register", 8)) call = "weapon.register";
        else if (lib == 'h' && e - j == 5 && !memcmp(t + j, "image", 5)) call = "hud.image";
        else if (lib == 'h' && e - j == 9 && !memcmp(t + j, "image_rot", 9)) call = "hud.image_rot";
        for (k = 0; lib == 'a' && k < sizeof audio / sizeof audio[0]; k++)
            if (strlen(audio[k]) == e - j && !memcmp(t + j, audio[k], e - j)) {
                _snprintf_s(callee, sizeof callee, _TRUNCATE, "audio.%s", audio[k]);
                call = callee;
                if (!strcmp(call, "audio.play_ai_sound")) { call = "sound"; which = 3; }
                else if (!strcmp(call, "audio.play_at")) call = "sound";
                else if (!strcmp(call, "audio.event_info") || !strcmp(call, "audio.event_action")) call = "audio.post_event";
            }
        if (!call) return;
        i = e;
    }
    j = mbs_skip_space(t, n, i, &l2);
    if (j >= n) return;
    if (t[j] == '(') {
        got = mbs_arg(t, n, j + 1, &name, &nlen, &native_at, &next);
        while (which-- > 1) {
            if (got == 1) { first = name; flen = nlen; }
            if (next >= n || t[next] != ',') return;       /* the argument that names the asset is not given */
            native_at = (size_t)-1;
            got = mbs_arg(t, n, next + 1, &name, &nlen, &native_at, &next);
        }
    } else if (which == 1 && (t[j] == '"' || t[j] == '\'' || (t[j] == '[' && mbs_long_level(t, n, j) >= 0))) {
        size_t end;
        got = mbs_literal(t, n, j, &l2, &name, &nlen, &end) ? 1 : 0;       /* f"name" */
    } else return;
    if (!strcmp(call, "native")) {
        if (s == st->native_done) return;
        if (got == 2) got = 0;                             /* native(native("x")) names nothing */
        what |= SH_MB_SCRIPT_NATIVE;
    } else if (!strcmp(call, "uses")) {
        what = SH_MB_SCRIPT_USES;
        if (got == 2) got = 0;
    } else if (!strcmp(call, "owns")) {
        what = SH_MB_SCRIPT_OWNS;
        if (got == 2) got = 0;
    } else if (got == 2) {
        what |= SH_MB_SCRIPT_NATIVE;
        st->native_done = native_at;
    }
    if (!strcmp(call, "decl") && first && flen && flen < sizeof callee - 8) {
        _snprintf_s(callee, sizeof callee, _TRUNCATE, "decl %.*s", (int)flen, first);
        call = callee;
    }
    fn(context, got ? what : what | SH_MB_SCRIPT_DYNAMIC, call, got ? name : NULL, got ? nlen : 0, line);
}

void sh_mb_script_scan(const char *t, size_t n, sh_mb_script_call_fn fn, void *context)
{
    size_t i = 0;
    int line = 1, field = 0;   /* field: the previous token was a single '.' or ':' */
    mbs_scan st;
    if (!t || !fn) return;
    memset(&st, 0, sizeof st);
    st.native_done = (size_t)-1;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) i = 3;
    if (i + 1 < n && t[i] == '#') while (i < n && t[i] != '\n') i++;   /* a first line "#..." is skipped by Lua */
    while (i < n) {
        char c = t[i];
        size_t next = mbs_skip_space(t, n, i, &line);
        if (next != i) { i = next; continue; }
        if (c == '"' || c == '\'') { i = mbs_skip_short(t, n, i, &line, NULL); field = 0; continue; }
        if (c == '[') {
            int level = mbs_long_level(t, n, i);
            if (level >= 0) { i = mbs_skip_long(t, n, i, level, &line); field = 0; continue; }
        }
        if (c >= '0' && c <= '9') {
            i++;
            while (i < n && (mbs_ident(t[i]) || t[i] == '.' ||
                             ((t[i] == '+' || t[i] == '-') && strchr("eEpP", t[i - 1])))) i++;
            field = 0;
            continue;
        }
        if (mbs_ident_start(c)) {
            size_t s = i, wl;
            const char *name = NULL;
            size_t nlen = 0;
            while (i < n && mbs_ident(t[i])) i++;
            wl = i - s;
            if (!field) {
                /* Lose an alias conservatively on assignment, shadowing or
                 * scope exit. Requiring a kit again establishes a new one. */
                int dummy = 0;
                size_t after = mbs_skip_space(t, n, i, &dummy);
                int assign = after < n && t[after] == '=' && (after + 1 == n || t[after + 1] != '=');
                int ending = (wl == 3 && !memcmp(t+s, "end", 3)) || (wl == 5 && !memcmp(t+s, "until", 5));
                int branch = (wl == 4 && !memcmp(t+s, "else", 4)) || (wl == 6 && !memcmp(t+s, "elseif", 6));
                if (ending && st.depth) --st.depth;
                for (int a = st.naliases - 1; a >= 0; --a) {
                    if (st.scopes[a] > st.depth || (branch && st.scopes[a] == st.depth) ||
                        ((assign || st.local_name || st.function_args) && st.alias[a].len == wl &&
                         !memcmp(st.alias[a].name, t + s, wl))) {
                        --st.naliases;
                        st.alias[a] = st.alias[st.naliases];
                        st.scopes[a] = st.scopes[st.naliases];
                    }
                }
                if (wl == 8 && !memcmp(t+s, "function", 8)) { st.function_args = 1; ++st.depth; }
                else if ((wl == 2 && (!memcmp(t+s, "do", 2) || !memcmp(t+s, "if", 2))) ||
                         (wl == 6 && !memcmp(t+s, "repeat", 6))) ++st.depth;
                st.local_name = (wl == 5 && !memcmp(t+s, "local", 5)) || (wl == 3 && !memcmp(t+s, "for", 3)) ||
                                (st.local_name && after < n && t[after] == ',');
            }
            if (field == 2 && ((wl == 10 && !memcmp(t + s, "play_sound", 10)) ||
                               (wl == 9 && !memcmp(t + s, "set_sound", 9))))
                mbs_asset_call(&st, t, n, s, wl, i, line, fn, context, ':');
            if (!field) {
                if (wl == 2 && !memcmp(t + s, "on", 2)) {
                    int l2 = 0;
                    size_t j = mbs_skip_space(t, n, i, &l2), e;
                    if (j < n && t[j] == '.' && !(j + 1 < n && t[j + 1] == '.')) {
                        j = mbs_skip_space(t, n, j + 1, &l2);
                        e = j;
                        while (e < n && mbs_ident(t[e])) e++;
                        if (e > j && mbs_ident_start(t[j])) {
                            char ev[64];
                            int what = 0, got;
                            size_t el = e - j;
                            if (el < sizeof ev) {
                                memcpy(ev, t + j, el);
                                ev[el] = 0;
                                if (!strcmp(ev, "spawn") || !strcmp(ev, "think") || !strcmp(ev, "remove") ||
                                    !strcmp(ev, "damage") || !strcmp(ev, "death") || !strcmp(ev, "animation") ||
                                    !strcmp(ev, "pain") || !strcmp(ev, "projectile") || !strcmp(ev, "frame_event"))
                                    what = SH_MB_SCRIPT_BIND;
                                else if (!strcmp(ev, "input")) what = SH_MB_SCRIPT_INPUT;
                                else if (!strcmp(ev, "map_start") || !strcmp(ev, "map_end")) what = SH_MB_SCRIPT_MAP;
                                else what = SH_MB_SCRIPT_HOOK;
                            }
                            if (what && (got = mbs_call_arg(t, n, e, 0, &name, &nlen)) >= 0) {
                                if (what == SH_MB_SCRIPT_HOOK || what == SH_MB_SCRIPT_MAP) fn(context, what, ev, NULL, 0, line);
                                else fn(context, got ? what : what | SH_MB_SCRIPT_DYNAMIC, ev, got ? name : NULL,
                                        got ? nlen : 0, line);
                            }
                        }
                    }
                } else if (wl == 7 && !memcmp(t + s, "snapmap", 7)) {
                    int lines = 0, got = -1;
                    size_t j = mbs_skip_space(t, n, i, &lines);
                    if (j < n && t[j] == '.') {
                        j = mbs_skip_space(t, n, j + 1, &lines);
                        if (n - j >= 4 && !memcmp(t + j, "node", 4))
                            got = mbs_call_arg(t, n, j + 4, 0, &name, &nlen);
                    }
                    if (got >= 0)
                        fn(context, got ? SH_MB_SCRIPT_OUTPUT : SH_MB_SCRIPT_OUTPUT | SH_MB_SCRIPT_DYNAMIC, "",
                           got ? name : NULL, got ? nlen : 0, line);
                } else if (wl == 7 && !memcmp(t + s, "require", 7)) {
                    int got = mbs_call_arg(t, n, i, 1, &name, &nlen);
                    if (got >= 0)
                        fn(context, got ? SH_MB_SCRIPT_REQUIRE : SH_MB_SCRIPT_REQUIRE | SH_MB_SCRIPT_DYNAMIC, "",
                           got ? name : NULL, got ? nlen : 0, line);
                    if (got == 1) mbs_note_alias(&st, t, s, name, nlen);
                    if (got == 1) {
                        /* require("<lib>").bind(<name>, ...) and require("weapon").register(<name>, ...), no local
                         * between: the call takes the asset's name as through an alias */
                        char lib = mbs_lib_kind(name, nlen);
                        int l3 = 0;
                        size_t j = mbs_skip_space(t, n, i, &l3);
                        if (lib && j < n && t[j] == '(') {
                            const char *lit = NULL;
                            size_t ll = 0, end = 0;
                            j = mbs_skip_space(t, n, j + 1, &l3);
                            if (j < n && mbs_literal(t, n, j, &l3, &lit, &ll, &end)) {
                                j = mbs_skip_space(t, n, end, &l3);
                                if (j < n && t[j] == ')') mbs_asset_call(&st, t, n, s, wl, j + 1, line, fn, context, lib);
                            }
                        }
                    }
                } else mbs_asset_call(&st, t, n, s, wl, i, line, fn, context, 0);
            }
            field = 0;
            continue;
        }
        if (c == ')') st.function_args = 0;
        if (c == '.') {
            if (i + 1 < n && t[i + 1] == '.') { i += 2; while (i < n && t[i] == '.') i++; field = 0; }
            else { i++; field = 1; }
            continue;
        }
        if (c == ':') {
            if (i + 1 < n && t[i + 1] == ':') { i += 2; field = 0; }
            else { i++; field = 2; }
            continue;
        }
        i++;
        field = 0;
    }
}

int sh_mb_script_literals(const char *t, size_t n, sh_mb_script_literal_fn fn, void *context)
{
    size_t i = 0;
    if (!t || !fn) return 1;
    while (i < n) {
        char ch = t[i];
        if (ch == '-' && i + 1 < n && t[i + 1] == '-') {
            int level, line = 0;
            i += 2;
            if (i < n && t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) i = mbs_skip_long(t, n, i, level, &line);
            else while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            char *buf = (char *)malloc(n - i + 1);
            size_t bl = 0;
            int go;
            if (!buf) return 0;
            for (i++; i < n && t[i] != ch && t[i] != '\n'; i++) {
                if (t[i] == '\\' && i + 1 < n) {
                    char e = t[++i];
                    buf[bl++] = e == 'n' ? '\n' : e == 't' ? '\t' : e;
                } else buf[bl++] = t[i];
            }
            i++;
            go = fn(context, buf, bl);
            free(buf);
            if (!go) return 1;
            continue;
        }
        if (ch == '[') {
            int level = mbs_long_level(t, n, i);
            if (level >= 0) {
                size_t start = i + (size_t)level + 2, j, close = n;   /* unclosed: to the end */
                for (j = start; j < n; j++) {
                    size_t q = j + 1;
                    int e = 0;
                    if (t[j] != ']') continue;
                    while (q < n && t[q] == '=') { e++; q++; }
                    if (e == level && q < n && t[q] == ']') { close = j; j = q; break; }
                }
                if (start < n && t[start] == '\n') start++;
                i = j + 1;
                if (close > start && !fn(context, t + start, close - start)) return 1;
                continue;
            }
        }
        i++;
    }
    return 1;
}

int sh_mb_script_module_name(const char *s, size_t n)
{
    size_t i;
    if (!s || !n) return 0;
    for (i = 0; i < n; i++) if (!mb_script_name_char(s[i])) return 0;
    return 1;
}

int sh_mb_stock_restore(const char *request, const char *source)
{
    size_t rn, sn;
    const char *slash;
    if (!request || !source || !request[0] || !source[0]) return 0;
    if (_stricmp(request, source) == 0) return 1;
    /* generated/decls/<type>/<source>.decl, for a source that is itself an
     * own-path decl file of a type this game ships. */
    if (_strnicmp(request, "generated/decls/", 16) != 0) return 0;
    slash = strchr(request + 16, '/');
    if (!slash || slash == request + 16 || !sh_mb_decl_type(request + 16, (size_t)(slash - (request + 16)))) return 0;
    rn = strlen(slash + 1);
    sn = strlen(source);
    return mb_iends(source, sn, ".decl") && _strnicmp(source, "generated/", 10) != 0 &&
           rn == sn + 5 && _strnicmp(slash + 1, source, sn) == 0 && _stricmp(slash + 1 + sn, ".decl") == 0;
}

int sh_mb_product_decl(const char *request)
{
    const char *slash, *name;
    size_t rn = request ? strlen(request) : 0, pn = sizeof SH_MB_PRODUCT_ROOT - 1;
    if (rn < 22 || _strnicmp(request, "generated/decls/", 16) != 0 || !mb_iends(request, rn, ".decl")) return 0;
    slash = strchr(request + 16, '/');
    if (!slash || slash == request + 16) return 0;
    name = slash + 1;
    return _strnicmp(name, SH_MB_PRODUCT_ROOT, pn) == 0 && (name[pn] == '/' || name[pn] == '_') &&
           strlen(name) > pn + 1 + 5;
}

/* `s` holds 16 hex digits and then exactly `tail`. */
static int mb_hex16_then(const char *s, const char *tail)
{
    int i;
    for (i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) return 0;
    return _stricmp(s + 16, tail) == 0;
}

int sh_mb_product_hashed(const char *request)
{
    static const char img[] = "generated/image/" SH_MB_PRODUCT_ROOT "/look/";
    const char *slash, *name;
    if (!request) return 0;
    if (!_strnicmp(request, img, sizeof img - 1)) {
        name = request + sizeof img - 1;
        if (*name == 'c' || *name == 'C') name++;
        return mb_hex16_then(name, ".bimage");
    }
    if (_strnicmp(request, "generated/decls/", 16) != 0 || !(slash = strchr(request + 16, '/')) || slash == request + 16)
        return 0;
    name = slash + 1;
    if (!_strnicmp(name, SH_MB_PRODUCT_ROOT "/sdk/", sizeof SH_MB_PRODUCT_ROOT + 4))
        return mb_hex16_then(name + sizeof SH_MB_PRODUCT_ROOT + 4, ".decl");
    if (!_strnicmp(name, SH_MB_PRODUCT_ROOT "_sdk_", sizeof SH_MB_PRODUCT_ROOT + 4))
        return mb_hex16_then(name + sizeof SH_MB_PRODUCT_ROOT + 4, ".decl");
    return 0;
}

/* maps/modules/<path>.decl outside maps/modules/palettes/: a snapModule decl. */
static int mb_is_module_request(const char *r)
{
    size_t n = r ? strlen(r) : 0;
    return n > 18 && _strnicmp(r, "maps/modules/", 13) == 0 && _strnicmp(r, "maps/modules/palettes/", 22) != 0 &&
           mb_iends(r, n, ".decl");
}

int sh_mb_is_map_material_decl(const char *request)
{
    size_t n = request ? strlen(request) : 0;
    return n > 10 && _strnicmp(request, "maps/", 5) == 0 && mb_iends(request, n, ".decl") &&
           request[n - 6] != '/' && !mb_is_module_request(request);
}

char *sh_mb_module_info_request(const char *request)
{
    char *out;
    if (!mb_is_module_request(request)) return NULL;
    /* "maps/modules/" + <path> + ".decl" -> "generated/decls/snapmoduleinfo/" + <path> + ".decl" */
    out = sh_textf("generated/decls/snapmoduleinfo/%s", request + 13);
    if (out) mb_lower(out);
    return out;
}

/* The mega2 loader opens <path without extension>_sq1..16.mega2 for the path SetSource is given, and modvt.c
 * gives "virtualtextures/" + the family name + ".pages", so a member's family is the request without
 * "virtualtextures/" and "_sq<N>.mega2". The family must sit in a folder below mods/ and must not contain
 * "_vmtr" (a material whose landpagefile contains it binds the stock family). */
int sh_mb_vt_member(const char *request, char **family, int *member)
{
    const char *leaf, *digits, *end;
    size_t n, fam_len, i;
    int num;
    if (!request || _strnicmp(request, "virtualtextures/mods/", 21) != 0) return 0;
    n = strlen(request);
    if (n < 28 || _stricmp(request + n - 6, ".mega2") != 0) return 0;
    end = request + n - 6;                                  /* the '.' of .mega2 */
    leaf = strrchr(request, '/');
    if (leaf <= request + 21) return 0;                     /* no <id>/ folder below mods/ */
    for (digits = end; digits > leaf + 1 && digits[-1] >= '0' && digits[-1] <= '9'; --digits) {}
    if (end - digits < 1 || end - digits > 2 || digits[0] == '0') return 0;
    if (digits - 3 <= leaf + 1 || _strnicmp(digits - 3, "_sq", 3) != 0) return 0;
    num = atoi(digits);
    if (num < 1 || num > 16) return 0;
    fam_len = (size_t)(digits - 3 - (request + 16));        /* "mods/<id>/.../<family>" */
    for (i = 16; i + 5 <= 16 + fam_len; ++i)
        if (!_strnicmp(request + i, "_vmtr", 5)) return 0;
    if (family && !(*family = sh_textn(request + 16, fam_len))) return 0;
    if (member) *member = num;
    return 1;
}

/* ----------------------------------------------------- sound banks ---- */

uint32_t sh_mb_fnv1_lower(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h = h * 16777619u;
        h ^= c;
    }
    return h;
}

uint32_t sh_mb_fnv1_continue(uint32_t h, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h = h * 16777619u;
        h ^= c;
    }
    return h;
}

uint32_t sh_mb_sound_event(uint32_t bank_event, const char *salt)
{
    return sh_mb_fnv1_continue(sh_mb_fnv1_continue(bank_event, "_", 1), salt, salt ? strlen(salt) : 0);
}

/* Every Event object (type 4) of a bank's HIRC chunk: `fn` gets where its id is and the rest of the object. A
 * damaged chunk ends the walk; what came before stands. */
typedef void (*mb_bank_object_fn)(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len);
static size_t mb_bank_objects(const unsigned char *bytes, size_t len, mb_bank_object_fn fn, void *context)
{
    size_t at = 0, count = 0;
    if (!bytes) return 0;
    while (at + 8 <= len) {
        uint32_t size;
        memcpy(&size, bytes + at + 4, 4);
        if (size > len - at - 8) break;
        if (!memcmp(bytes + at, "HIRC", 4) && size >= 4) {
            const size_t end = at + 8 + size;
            size_t o = at + 12;
            uint32_t n, i;
            memcpy(&n, bytes + at + 8, 4);
            for (i = 0; i < n && o + 5 <= end; ++i) {
                uint32_t body;
                memcpy(&body, bytes + o + 1, 4);
                if (body > end - o - 5) break;
                if (bytes[o] == 4 && body >= 4) {
                    fn(context, bytes + o + 5, bytes + o + 9, body - 4);
                    count++;
                }
                o += 5 + (size_t)body;
            }
        }
        at += 8 + (size_t)size;
    }
    return count;
}

typedef struct mb_bank_ids { sh_mb_bank_event_fn fn; void *context; } mb_bank_ids;
static void mb_bank_id_cb(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len)
{
    mb_bank_ids *c = (mb_bank_ids *)context;
    uint32_t v, sum = 2166136261u;
    size_t i;
    memcpy(&v, id, 4);
    for (i = 0; i < rest_len; i++) sum = (sum * 16777619u) ^ rest[i];
    c->fn(c->context, v, sum);
}

size_t sh_mb_bank_event_ids(const unsigned char *bytes, size_t len, sh_mb_bank_event_fn fn, void *context)
{
    mb_bank_ids c = { fn, context };
    return fn ? mb_bank_objects(bytes, len, mb_bank_id_cb, &c) : 0;
}

static void mb_bank_salt_cb(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len)
{
    uint32_t v;
    (void)rest;
    (void)rest_len;
    memcpy(&v, id, 4);
    v = sh_mb_sound_event(v, (const char *)context);
    memcpy((unsigned char *)id, &v, 4);   /* the walk was given the caller's own writable bytes */
}

size_t sh_mb_bank_salt_events(unsigned char *bytes, size_t len, const char *salt)
{
    return salt && salt[0] ? mb_bank_objects(bytes, len, mb_bank_salt_cb, (void *)salt) : 0;
}

int sh_mb_bank_stem(const char *request, char *stem, size_t cap)
{
    static const char dir[] = "sound/soundbanks/pc/";
    const char *leaf;
    size_t n;
    if (!request || _strnicmp(request, dir, sizeof dir - 1) != 0) return 0;
    leaf = request + sizeof dir - 1;
    n = strlen(leaf);
    if (n <= 4 || _stricmp(leaf + n - 4, ".bnk") != 0 || strchr(leaf, '/') || strchr(leaf, 0x5C)) return 0;
    if (stem) {
        if (n - 4 + 1 > cap) return 0;
        memcpy(stem, leaf, n - 4);
        stem[n - 4] = 0;
    }
    return 1;
}

int sh_mb_bank_rule(const char *request, const char *id, char **cause)
{
    char stem[SH_MB_BANK_STEM_MAX + 1], prefix[SH_MB_ID_MAX + 2], low[SH_MB_BANK_STEM_MAX + 1];
    size_t i, n, pn;
    if (!sh_mb_bank_stem(request, stem, sizeof stem))
        return mb_cause(cause, "%s: a sound bank goes in sound/soundbanks/pc/ itself, with a file name of at most 238 "
                        "characters (Windows holds a file name of 255, and the game is handed the bank under its "
                        "name with a short code added); move or rename it", request ? request : "");
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "%s_", id);
    pn = strlen(prefix);
    n = strlen(stem);
    for (i = 0; i < n; i++) {
        char c = stem[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return mb_cause(cause, "%s: a sound bank's file name may hold only letters, digits and _; rename it",
                            request);
        low[i] = c;
    }
    low[n] = 0;
    if (n <= pn || strncmp(low, prefix, pn) != 0)
        return mb_cause(cause, "%s: a sound bank's file name must start with this mod folder's name and _ (for "
                        "example <folder name>_music.bnk); rename it and press Refresh", request);
    /* The engine's listed-bank filter skips these in some game mode (doom_*_sp
     * in SnapMap, *_snapmaps outside it, *initial* and Init always), and the
     * product submits banks through that filter. */
    if (strstr(low, "_sp") || strstr(low, "_snapmaps") || strstr(low, "initial") || !strcmp(low, "init"))
        return mb_cause(cause, "%s: the game skips a sound bank whose file name contains _sp, _snapmaps or "
                        "initial; rename it", request);
    return 1;
}

int sh_mb_bank_header_ok(const unsigned char *bytes, size_t len, const char *stem, char **cause)
{
    uint32_t size, version, id, want;
    if (!bytes || len < 16 || memcmp(bytes, "BKHD", 4) != 0)
        return mb_cause(cause, "%s.bnk is not a Wwise sound bank; export it from Wwise again", stem);
    memcpy(&size, bytes + 4, 4);
    memcpy(&version, bytes + 8, 4);
    memcpy(&id, bytes + 12, 4);
    if (size < 8 || (size_t)size + 8 > len)
        return mb_cause(cause, "%s.bnk is cut short; export it from Wwise again", stem);
    if (version != SH_MB_BANK_VERSION)
        return mb_cause(cause, "%s.bnk is a Wwise bank of version %u, and this game reads only version %u; export "
                        "it with the Wwise version DOOM uses", stem, (unsigned)version, (unsigned)SH_MB_BANK_VERSION);
    /* The id is the serving index's to give (ms_bank_stems: the bank is served under a stem of its own hash) */
    (void)id;
    (void)want;
    return 1;
}

static int mb_copy_out(char *dst, size_t cap, const char *src, size_t n)
{
    if (n + 1 > cap) return 0;
    memcpy(dst, src, n);
    dst[n] = 0;
    return 1;
}

/* *name = the n bytes at s followed by tail (malloc'd). */
static int mb_name_out(char **name, const char *s, size_t n, const char *tail)
{
    *name = sh_textf("%.*s%s", (int)n, s, tail);
    return *name != NULL;
}

/* The logical-name table, on a lower-cased request path. */
int sh_mb_logical_name(const char *r, char type[SH_MB_TYPE_CAP], char **name)
{
    size_t n = strlen(r);
    const char *cls = "file";
    const size_t tcap = SH_MB_TYPE_CAP;
    *name = NULL;
    if (mb_starts(r, "generated/decls/") && mb_ends(r, ".decl")) {
        const char *rest = r + 16, *slash = strchr(rest, '/');
        const char *spelled;
        size_t nlen;
        if (!slash) return 0;
        spelled = sh_mb_decl_type(rest, (size_t)(slash - rest));
        if (!spelled) return 0;
        nlen = (size_t)((r + n - 5) - (slash + 1));
        if (nlen == 0) return 0;
        return mb_copy_out(type, tcap, spelled, strlen(spelled)) && mb_name_out(name, slash + 1, nlen, "");
    }
    if (mb_starts(r, "generated/basemodel/") && mb_ends(r, ".bmd6model") && n > 30)
        return mb_copy_out(type, tcap, "baseModel", 9) && mb_name_out(name, r + 20, n - 20 - 10, ".md6mesh");
    if (mb_starts(r, "generated/skeleton/") && mb_ends(r, ".bmd6skl") && n > 27)
        return mb_copy_out(type, tcap, "skeleton", 8) && mb_name_out(name, r + 19, n - 19 - 8, ".md6skl");
    if (mb_starts(r, "cooked/anim/") && mb_ends(r, ".bmd6anim") && n > 21)
        return mb_copy_out(type, tcap, "anim", 4) && mb_name_out(name, r + 12, n - 12 - 9, ".md6anim");
    if (mb_starts(r, "generated/image/") && mb_ends(r, ".bimage") && n > 23)
        return mb_copy_out(type, tcap, "image", 5) && mb_name_out(name, r + 16, n - 16 - 7, "");
    /* generated/swf/<stem>.bswf is the movie a consumer names swf/<stem>.swf. */
    if (mb_starts(r, "generated/swf/") && mb_ends(r, ".bswf") && n > 19)
        return mb_copy_out(type, tcap, "swf", 3) && mb_name_out(name, r + 10, n - 10 - 5, ".swf");
    /* A SnapMap module decl is named by its own path, as a map's moduleName holds it. */
    if (mb_is_module_request(r)) return mb_copy_out(type, tcap, "snapModule", 10) && mb_name_out(name, r, n, "");
    /* A raw .decl-suffixed map megatexture material is opened directly at its own path by DeclFind. */
    if (sh_mb_is_map_material_decl(r)) return mb_copy_out(type, tcap, "material", 8) && mb_name_out(name, r, n, "");
    /* A permutation decl (generated/renderprogs/permutations/<program>_<mask>.decl) is named by its request
     * path, the string the permutation lookup passes to DeclFind (VK 0x141910010). It is never registered;
     * it is served when opened and checked with its program (mb_check_renderprogs). */
    if (sh_mb_bank_stem(r, NULL, 0)) cls = "soundBank";
    else if (sh_mb_script_request(r, NULL, NULL) > 0) cls = "script";
    else if (mb_starts(r, "mods/") && strstr(r, "/hands_subweb/") && mb_ends(r, ".decl")) cls = "handsSubweb";
    else if (mb_ends(r, ".bmodel")) cls = "model";
    else if (mb_ends(r, ".bcm")) cls = "cm";
    else if (strstr(r, ".baas_") && !strchr(strstr(r, ".baas_"), '/')) cls = "aas";
    else if (mb_starts(r, "generated/renderprogs/") || mb_starts(r, "generated/spirv/") ||
             mb_ends(r, ".vspv") || mb_ends(r, ".fspv") || mb_ends(r, ".cspv") ||
             mb_ends(r, ".mrpr")) cls = "renderProg";
    else if (mb_starts(r, "generated/discreteanimation/") || mb_ends(r, ".dmodel")) cls = "discreteAnimation";
    /* The mesh a particle stage draws per particle (systemProperties.staticData
     * "<name>.lwo"): the engine opens generated/<name>.pmodel, a vertex list
     * with no reference inside it. */
    else if (mb_ends(r, ".pmodel")) cls = "staticParticleModel";
    else if (mb_starts(r, "generated/anim/")) cls = "anim";
    else if (mb_starts(r, "generated/decalatlas/")) cls = "decalatlas";
    else if (mb_starts(r, "generated/lightatlas/")) cls = "lightatlas";
    else if (mb_starts(r, "generated/transsortatlas/")) cls = "transsortatlas";
    return mb_copy_out(type, tcap, cls, strlen(cls)) && mb_name_out(name, r, n, "");
}

/* The engine's binary name for an extension-differs load: "<root>/<list type>/<stem>.<ext>", stem = name
 * without extension or compression suffix, then every character outside [A-Za-z0-9$./\\] becomes '_' (':' kept at
 * index 1). The product lower-cases what the hook sees. */
static char *mb_binary_spelling(const char *root, const char *list, const char *name, const char *ext, int sanitize)
{
    const char *slash = strrchr(name, '/');
    const char *dot = strrchr(slash ? slash : name, '.');
    const char *dollar = strchr(name, '$');
    size_t stem = dot ? (size_t)(dot - name) : strlen(name), i;
    char *out;
    if (dollar && (size_t)(dollar - name) < stem) stem = (size_t)(dollar - name);
    if (stem == 0) return NULL;
    out = sh_textf("%s/%s/%.*s.%s", root, list, (int)stem, name, ext);
    if (!out) return NULL;
    for (i = 0; out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '$' || c == '.' || c == '/' || c == '\\' || (c == ':' && i == 1);
        if (sanitize && !keep) c = '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

char *mb_binary_name(const char *root, const char *list, const char *name, const char *ext)
{
    return mb_binary_spelling(root, list, name, ext, 1);
}

/* An image name that carries options ("<path>.tga$bc7", "<path>$borderclamp$alpha") names one generated file: the
 * whole name, its source extension included, through the generated-path sanitizer (letters, digits, '$', '/' and
 * '.' stay; every other character becomes '_'). Only a name without options loses its extension (mb_binary_name).
 * All 810 option-bearing image rows of 13954591's two archives follow it. */
static char *mb_image_variant(const char *list, const char *name)
{
    char *out = sh_textf("generated/%s/%s.bimage", list, name);
    size_t i;
    if (!out) return NULL;
    for (i = 0; out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '$' || c == '.' || c == '/';
        c = keep ? c : '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

/* A particle stage's static mesh (systemProperties.staticData "<name>.lwo"): "generated/<stem>.pmodel", where a
 * basename (".pmodel" included) of 38 or more characters is split into 30-character components like SPIR-V stages. */
static char *mb_pmodel_request(const char *name)
{
    const char *slash = strrchr(name, '/'), *base = slash ? slash + 1 : name, *dot = strrchr(base, '.');
    const char *dollar = strchr(base, '$');
    size_t dir_n = (size_t)(base - name), base_n = dot ? (size_t)(dot - base) : strlen(base);
    size_t pos = 0, i;
    char *out;
    if (dollar && (size_t)(dollar - base) < base_n) base_n = (size_t)(dollar - base);
    if (dir_n + base_n == 0) return NULL;
    out = (char *)malloc(10 + dir_n + base_n + base_n / 30 + 7 + 1);
    if (!out) return NULL;
    memcpy(out, "generated/", 10);
    pos = 10;
    memcpy(out + pos, name, dir_n);
    pos += dir_n;
    if (base_n + 7 < 38) {
        memcpy(out + pos, base, base_n);
        pos += base_n;
    } else {
        for (i = 0; i < base_n; i++) {
            if (i && i % 30 == 0) out[pos++] = '/';
            out[pos++] = base[i];
        }
    }
    memcpy(out + pos, ".pmodel", 8);
    for (i = 0; out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '$' || c == '.' || c == '/' || c == '\\' || (c == ':' && i == 1);
        c = keep ? c : '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

static char *mb_own_name(const char *name)
{
    char *out = mb_strdup(name);
    if (out) mb_lower(out);
    return out;
}

/* Put a heap request into out[*k] when it is not NULL. */
static void mb_put_req(char *out[], int *k, int max, char *req)
{
    if (!req) return;
    if (*k < max) out[(*k)++] = req;
    else free(req);
}

void sh_mb_requests_free(char *out[], int count)
{
    int i;
    for (i = 0; out && i < count; i++) { free(out[i]); out[i] = NULL; }
}

static int mb_model_source_ext(const char *name, size_t n)
{
    return mb_iends(name, n, ".lwo") || mb_iends(name, n, ".ase") || mb_iends(name, n, ".ma") ||
           mb_iends(name, n, ".obj") || mb_iends(name, n, ".fbx");
}

/* The loader opens a binary spelling literally. An authored mesh has one cooked file and
 * the product serves its short binary spelling as an alias of that file. */
static int mb_model_requests(const char *name, size_t n, char *out[], int max)
{
    int k = 0;
    if (mb_iends(name, n, ".bmodel")) {
        char *request = !_strnicmp(name, "mods/", 5) ? sh_textf("cooked/model/%s", name) : mb_strdup(name);
        if (request) mb_lower(request);
        mb_put_req(out, &k, max, request);
        return k;
    }
    mb_put_req(out, &k, max, mb_binary_name("cooked", "model", name, "bmodel"));
    if (k && k < max && !_strnicmp(name, "mods/", 5)) {
        /* The engine folds punctuation in a source name. The request table serves that spelling,
         * while the manifest contains the mesh file's original punctuation. */
        char *literal = mb_binary_spelling("cooked", "model", name, "bmodel", 0);
        if (literal && strcmp(out[0], literal)) {
            mb_put_req(out, &k, max, literal);
            return k;
        }
        free(literal);
    }
    if (k < max) mb_put_req(out, &k, max, mb_binary_name("generated", "model", name, "bmodel"));
    return k;
}

int sh_mb_model_keys(const char *name, char *out[], int max)
{
    if (!name || !out || max <= 0 || !*name || strchr(name, '"') || strchr(name, ' ')) return 0;
    size_t n = strlen(name);
    const char *leaf = strrchr(name, '/');
    if (!mb_model_source_ext(name, n) && !mb_iends(name, n, ".bmodel") &&
        (_strnicmp(name, "mods/", 5) || !leaf || !leaf[1] || strchr(leaf, '.'))) return 0;
    return mb_model_requests(name, n, out, max);
}

char *sh_mb_model_key(const char *name)
{
    char *request = NULL;
    sh_mb_model_keys(name, &request, 1);
    return request;
}

int sh_mb_editor_time(const char *request)
{
    static const char *const prefixes[] = {
        "generated/decls/snapeditor", "generated/decls/snappropertyinspector", "generated/decls/snappalette",
        "generated/swf/snapmaps/snap_editor", "generated/swf/snapmaps/entity_menu", "generated/swf/snapmaps/list_view",
        NULL
    };
    int i;
    if (!request) return 0;
    for (i = 0; prefixes[i]; ++i) if (!_strnicmp(request, prefixes[i], strlen(prefixes[i]))) return 1;
    return 0;
}

int sh_mb_editor_only(const sh_mb_bundle *bundle)
{
    size_t i;
    if (!bundle || bundle->requirements) return 0;
    if (!bundle->file_count) {
        mpj *extra = bundle->extra ? mb_json_parse(bundle->extra, strlen(bundle->extra), NULL) : NULL;
        int layout = mpj_get(extra, "editor") != NULL;
        mpj_free(extra);
        return layout;
    }
    for (i = 0; i < bundle->file_count; i++)
        if (!sh_mb_editor_time(bundle->files[i].request) || strstr(bundle->files[i].request, "/mods/")) return 0;
    return 1;
}

int sh_mb_need_requests(const char *type, const char *name, char *out[], int max)
{
    size_t tl, nl;
    int k = 0;
    if (!type || !name || !name[0] || !out || max <= 0) return 0;
    tl = strlen(type);
    nl = strlen(name);
    /* Only images have built-in names. A material like _white is a decl. */
    if (name[0] == '_' && mb_ieq_n(type, tl, "image")) {
        mb_put_req(out, &k, max, mb_own_name(name));
        return k;
    }
    if (mb_ieq_n(type, tl, "handsSubweb")) {
        mb_put_req(out, &k, max, mb_own_name(name));
        return k;
    }
    if (mb_ieq_n(type, tl, "baseModel")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".bmd6model") ? mb_own_name(name)
                                                                  : mb_binary_name("generated", "baseModel", name, "bmd6model"));
        return k;
    }
    if (mb_ieq_n(type, tl, "skeleton")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".bmd6skl") ? mb_own_name(name)
                                                                : mb_binary_name("generated", "skeleton", name, "bmd6skl"));
        return k;
    }
    if (mb_ieq_n(type, tl, "anim")) {
        if (mb_iends(name, nl, ".bmd6anim")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
        /* cooked/ at load state >= 2, generated/ as the retry form. */
        mb_put_req(out, &k, max, mb_binary_name("cooked", "anim", name, "bmd6anim"));
        mb_put_req(out, &k, max, mb_binary_name("generated", "anim", name, "bmd6anim"));
        return k;
    }
    if (mb_ieq_n(type, tl, "image")) {
        if (mb_iends(name, nl, ".bimage")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
        const char *slash = strrchr(name, '/'), *suffix = strchr(slash ? slash : name, '$');
        int decal = nl > 5 && !_strnicmp(name, "mods/", 5);
        if (suffix && suffix[1]) {
            /* The file the game opens for a name with options comes first; a mod's own name keeps the file
             * without them as a second spelling, and a DOOM name has no other file. */
            mb_put_req(out, &k, max, mb_image_variant("image", name));
            if (decal) mb_put_req(out, &k, max, mb_image_variant("decalatlas", name));
            if (!decal) return k;
        }
        mb_put_req(out, &k, max, mb_binary_name("generated", "image", name, "bimage"));
        if (decal) mb_put_req(out, &k, max, mb_binary_name("generated", "decalatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, "decalatlas")) {
        const char *slash = strrchr(name, '/');
        mb_put_req(out, &k, max, strchr(slash ? slash : name, '$') ? mb_image_variant("decalatlas", name)
                                                                  : mb_binary_name("generated", "decalatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, "transsortatlas")) {
        const char *slash = strrchr(name, '/');
        mb_put_req(out, &k, max, strchr(slash ? slash : name, '$') ? mb_image_variant("transsortatlas", name)
                                                                  : mb_binary_name("generated", "transsortatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, "lightatlas")) {
        mb_put_req(out, &k, max, mb_binary_name("generated", "lightatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, SH_MB_RENDER_INCLUDE)) {
        /* A render program's include, by its path below decls/renderprogs/ (mb_scan_shader). */
        char *req = sh_textf("decls/renderprogs/%s", name);
        if (req) mb_lower(req);
        mb_put_req(out, &k, max, req);
        return k;
    }
    if (mb_ieq_n(type, tl, "model")) {
        return mb_model_requests(name, nl, out, max);
    }
    if (mb_ieq_n(type, tl, "discreteAnimation")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".dmodel") ? mb_own_name(name)
                                                                : mb_binary_name("generated", "discreteanimation", name, "dmodel"));
        return k;
    }
    if (mb_ieq_n(type, tl, "staticParticleModel")) {
        if (mb_iends(name, nl, ".pmodel")) mb_put_req(out, &k, max, mb_own_name(name));
        else if (mb_iends(name, nl, ".lwo") || mb_iends(name, nl, ".ase") || mb_iends(name, nl, ".ma") ||
                 mb_iends(name, nl, ".obj") || mb_iends(name, nl, ".fbx"))
            mb_put_req(out, &k, max, mb_pmodel_request(name));
        return k;
    }
    if (mb_ieq_n(type, tl, "cm")) {
        if (mb_iends(name, nl, ".bcm")) {
            if (mb_starts(name, "generated/cm/") || mb_starts(name, "maps/"))
                mb_put_req(out, &k, max, mb_own_name(name));
            return k;
        }
        if (mb_iends(name, nl, ".bmodel")) {
            if (mb_starts(name, "maps/")) {
                char *req = sh_textf("%.*s.bcm", (int)(nl - 7), name);
                if (req) mb_lower(req);
                mb_put_req(out, &k, max, req);
            } else if (nl > 13 && !_strnicmp(name, "cooked/model/", 13)) {
                mb_put_req(out, &k, max, mb_binary_name("generated", "cm", name + 13, "bcm"));
            } else if (nl > 16 && !_strnicmp(name, "generated/model/", 16)) {
                mb_put_req(out, &k, max, mb_binary_name("generated", "cm", name + 16, "bcm"));
            } else if (!_strnicmp(name, "mods/", 5)) {
                mb_put_req(out, &k, max, mb_binary_name("generated", "cm", name, "bcm"));
            }
            return k;
        }
        if (mb_model_source_ext(name, nl))
            mb_put_req(out, &k, max, mb_binary_name("generated", "cm", name, "bcm"));
        return k;
    }
    if (mb_ieq_n(type, tl, "swf")) {
        /* A movie named swf/<stem>.swf is served as generated/swf/<stem>.bswf,
         * the inverse of sh_mb_logical_name (no character is replaced). */
        const char *slash = strrchr(name, '/'), *dot = strrchr(slash ? slash : name, '.');
        size_t stem = dot ? (size_t)(dot - name) : nl;
        char *req;
        if (stem > 4 && mb_ieq_n(name, 4, "swf/")) { name += 4; stem -= 4; }
        req = sh_textf("generated/swf/%.*s.bswf", (int)stem, name);
        if (req) mb_lower(req);
        mb_put_req(out, &k, max, req);
        return k;
    }
    if (sh_mb_decl_type(type, tl)) {
        if (mb_iends(name, nl, ".decl")) {
            mb_put_req(out, &k, max, mb_own_name(name));
            return k;
        }
        char *req = sh_textf("generated/decls/%s/%s.decl", type, name);
        if (req) mb_lower(req);
        mb_put_req(out, &k, max, req);
        return k;
    }
    return 0;
}

int sh_mb_need_companions(const char *type, const char *name, char **out, int max)
{
    int k = 0;
    if (!type || !name || !out || max <= 0) return 0;
    if (!_stricmp(type, "swf")) {
        /* generated/swf/<stem>.bswf and its atlas generated/swf/<stem>.bimage */
        char *movie[SH_MB_NEED_REQUESTS];
        int n = sh_mb_need_requests(type, name, movie, SH_MB_NEED_REQUESTS);
        size_t m = n > 0 ? strlen(movie[0]) : 0;
        if (m > 5 && !strcmp(movie[0] + m - 5, ".bswf") && (out[k] = sh_textf("%.*s.bimage", (int)(m - 5), movie[0])) != NULL) k++;
        sh_mb_requests_free(movie, n);
    }
    return k;
}

void sh_mb_row_strings(const char *extra, sh_json_object *strings)
{
    sh_json_object root = {0};
    memset(strings, 0, sizeof *strings);
    if (extra && sh_json_parse_object(extra, strlen(extra), MB_JSON_DEPTH, &root))
        (void)sh_catalog_read(sh_json_object_get(&root, "strings"), strings);
    sh_json_object_free(&root);
}

char *sh_mb_row_title(const sh_json_object *strings, const char *salt, const char *tag)
{
    if (!tag || !strings->count) return NULL;
    if (!_strnicmp(tag, "#str_", 5)) tag += 5;
    size_t prefix = strlen(salt);
    for (size_t i = 0; i < strings->count; i++) {
        const sh_json_member *m = &strings->members[i];
        const char *k = m->key;
        if (_stricmp(k, tag) && (!prefix || _strnicmp(k, salt, prefix) || k[prefix] != '_' ||
            _stricmp(k + prefix + 1, tag))) continue;
        size_t len = strlen(m->value_json);
        char *title = malloc(len + 1);
        if (title && sh_json_decode_string(m->value_json, len, title, len + 1, NULL)) return title;
        free(title);
    }
    return NULL;
}

char *sh_mb_strip_key(const char *in)
{
    size_t n, i;
    if (!in) return NULL;
    n = strlen(in);
    for (i = 0; i + 5 < n; i++) {
        const char *seg, *end;
        char *out;
        size_t head, tail;
        if (i && in[i - 1] != '/') continue;
        if (_strnicmp(in + i, "mods/", 5) != 0) continue;
        seg = in + i + 5;
        end = strchr(seg, '/');
        if (!end || end == seg || !end[1]) continue;
        head = i;
        tail = strlen(end + 1);
        out = (char *)malloc(head + tail + 1);
        if (!out) return NULL;
        memcpy(out, in, head);
        memcpy(out + head, end + 1, tail + 1);
        mb_lower(out);
        return out;
    }
    return NULL;
}

/* ------------------------------------------------------- decl scanning ---- */
/* A lexical pass over decl text that records references; it is not a parser and accepts anything the
 * structural check admits. Tokens are quoted strings (no escapes: the engine's decl lexer keeps
 * backslashes), words, braces, '=', ';', ',' and skipped groups; mb_scan_value holds the scanned keys. */


mb_tok mb_next_tok(const unsigned char *t, size_t len, size_t *pos)
{
    mb_tok k = { TK_END, NULL, 0 };
    size_t i = *pos;
    for (;;) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') {
            while (i < len && t[i] != '\n') i++;
            continue;
        }
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= len ? i + 2 : len;
            continue;
        }
        break;
    }
    if (i >= len) { *pos = len; return k; }
    switch (t[i]) {
    case '"': {
        size_t s = ++i;
        while (i < len && t[i] != '"' && t[i] != '\n') i++;
        k.kind = TK_STR; k.p = (const char *)t + s; k.n = i - s;
        if (i < len && t[i] == '"') i++;
        break;
    }
    case '{': k.kind = TK_LBRACE; i++; break;
    case '}': k.kind = TK_RBRACE; i++; break;
    case '=': k.kind = TK_EQ; i++; break;
    case ';': k.kind = TK_SEMI; i++; break;
    case ',': k.kind = TK_COMMA; i++; break;
    case '(': {
        int depth = 0;
        size_t start = i + 1;
        while (i < len) {
            if (t[i] == '(') depth++;
            else if (t[i] == ')' && --depth == 0) { i++; break; }
            i++;
        }
        k.kind = TK_GROUP;
        k.p = (const char *)t + start;
        k.n = i > start ? i - start - 1 : 0;
        break;
    }
    default: {
        size_t s = i;
        while (i < len && !strchr(" \t\r\n{}=;,\"()", t[i])) i++;
        if (i == s) i++;   /* a stray ')' */
        k.kind = TK_WORD; k.p = (const char *)t + s; k.n = i - s;
        break;
    }
    }
    *pos = i;
    return k;
}

typedef struct mb_scan {
    const char *decl_type;
    int is_md6, is_sedef, is_material, is_animweb, is_fx, is_emitter, is_entitydef;
    sh_mb_need_fn fn, optional;
    void *ctx;
    const char *block[MB_SCAN_DEPTH];
    size_t block_n[MB_SCAN_DEPTH];
    int depth;
    mb_tok render_model, clip_name, clip_type;
} mb_scan;

/* 1 when a referenced name is a mod's ("mods/...") or one the Graphics SDK derives ("snapmapplus/..." or
 * "snapmapplus_sdk_..."). */
int mb_sdk_or_mod(const char *v, size_t vn)
{
    return (vn > 5 && mb_ieq_n(v, 5, "mods/")) || (vn > 12 && mb_ieq_n(v, 12, "snapmapplus/")) ||
           (vn > 16 && mb_ieq_n(v, 16, "snapmapplus_sdk_"));
}

static int mb_in_block(const mb_scan *sc, const char *name)
{
    int i;
    for (i = 0; i < sc->depth && i < MB_SCAN_DEPTH; i++)
        if (sc->block[i] && mb_ieq_n(sc->block[i], sc->block_n[i], name)) return 1;
    return 0;
}

static void mb_scan_af_shape(mb_scan *sc, const unsigned char *text, size_t len, size_t pos)
{
    mb_tok args = mb_next_tok(text, len, &pos), model;
    char *name, *request;
    size_t first = 0;
    if (args.kind != TK_GROUP) return;
    model = mb_next_tok((const unsigned char *)args.p, args.n, &first);
    if (model.kind != TK_STR || !model.n) return;
    name = sh_textn(model.p, model.n);
    request = name ? mb_binary_name("generated", "cm", name, "bcm") : NULL;
    if (request) sc->fn(sc->ctx, "cm", request, strlen(request));
    free(request);
    free(name);
}

typedef struct mb_ref_field {
    const char *owner, *field, *type;
    int list;
} mb_ref_field;

static const mb_ref_field MB_REF_FIELDS[] = {
#include "mod_asset_fields.inc"
};

static int mb_ref_field_cmp(const char *owner, const char *field, size_t len, int list, const mb_ref_field *row)
{
    int cmp = strcmp(owner, row->owner);
    if (!cmp) {
        size_t n = strlen(row->field);
        cmp = _strnicmp(field, row->field, len < n ? len : n);
        if (!cmp) cmp = len < n ? -1 : len > n ? 1 : list - row->list;
    }
    return cmp;
}

static size_t mb_reflected_span(const char *owner, const char *field, size_t len, int list, size_t *first)
{
    size_t total = sizeof MB_REF_FIELDS / sizeof *MB_REF_FIELDS, lo = 0, hi = total, end;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (mb_ref_field_cmp(owner, field, len, list, &MB_REF_FIELDS[mid]) <= 0) hi = mid;
        else lo = mid + 1;
    }
    end = lo;
    while (end < total && mb_ref_field_cmp(owner, field, len, list, &MB_REF_FIELDS[end]) == 0) end++;
    if (first) *first = lo;
    return end - lo;
}

static const char *mb_reflected_field(const char *owner, const char *field, size_t len, int list)
{
    size_t at = 0;
    return mb_reflected_span(owner, field, len, list, &at) ? MB_REF_FIELDS[at].type : NULL;
}

const char *mb_entity_field_type(const char *field, size_t length, int list, size_t index)
{
    size_t first = 0;
    return index < mb_reflected_span("entityDef", field, length, list, &first) ? MB_REF_FIELDS[first + index].type : NULL;
}

static const char *mb_contextual_field(const mb_scan *sc, const char *key, size_t len)
{
    if (!strcmp(sc->decl_type, "snapModule") && mb_ieq_n(key, len, "environment") && mb_in_block(sc, "module"))
        return "env";
    if (sc->is_md6 && mb_ieq_n(key, len, "sound")) return "sound";
    if (sc->is_md6 && mb_ieq_n(key, len, "rumble")) return "rumble";
    if (sc->is_entitydef) {
        if (mb_ieq_n(key, len, "componentDecl") && mb_in_block(sc, "aiConstants") && mb_in_block(sc, "components") &&
            sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH) {
            static const char *const types[] = {
#include "mod_ai_component_types.inc"
            };
            const char *p = sc->block[sc->depth-1];
            size_t n = sc->block_n[sc->depth-1], index = 0, i = 4;
            if (n < 6 || n > 7 || !mb_ieq_n(p, 4, "ptr[") || p[n-1] != ']') return NULL;
            for (; i+1 < n; i++) {
                if (p[i] < '0' || p[i] > '9') return NULL;
                index = index * 10 + (size_t)(p[i]-'0');
            }
            return index < sizeof types / sizeof *types ? types[index] : NULL;
        }
        if (mb_ieq_n(key, len, "inventoryDecl") && mb_in_block(sc, "startingInventory")) return "inventory";
        if (mb_ieq_n(key, len, "decl")) {
            if (mb_in_block(sc, "behaviors")) return "aiBehavior";
            if (mb_in_block(sc, "threatManagementDecls")) return "aiThreatManagement";
        }
        if (len > 8 && mb_ieq_n(key, 8, "animwebs") && key[8] == '[' && mb_in_block(sc, "animWebs")) return "animWeb";
        if (mb_in_block(sc, "actorConstants") &&
            ((len >= 19 && mb_ieq_n(key, 19, "footstepEffectTable") && (len == 19 || key[19] == '_')) ||
             (len >= 20 && mb_ieq_n(key, 20, "ledgeGrabEffectTable") && (len == 20 || key[20] == '_'))))
            return "projectileImpactEffect";
    }
    return NULL;
}

static int mb_geometry_or_movie_ext(const char *v, size_t vn)
{
    static const char *const exts[] = {
        ".md6", ".lwo", ".ase", ".ma", ".obj", ".fbx", ".bmodel", ".bcm",
        ".md6mesh", ".md6skl", ".md6anim", ".dmodel", ".pmodel", ".swf", ".bswf", ".bimage", ".bnk", NULL
    };
    int i;
    for (i = 0; exts[i]; i++) if (mb_iends(v, vn, exts[i])) return 1;
    return 0;
}

static void mb_emit_typed_optional(const mb_scan *sc, const char *type, int ambiguous, const char *v, size_t vn)
{
    char probed[SH_MB_TYPE_CAP + 2];
    const char *pass = type;
    if (!strcmp(type, "anyModel")) {
        if (mb_iends(v, vn, ".break")) { sc->optional(sc->ctx, "breakable", v, vn - 6); return; }
        if (mb_iends(v, vn, ".md6")) type = "md6Def";
        else if (mb_iends(v, vn, ".lwo") || mb_iends(v, vn, ".ase") || mb_iends(v, vn, ".ma") ||
                 mb_iends(v, vn, ".obj") || mb_iends(v, vn, ".fbx") || mb_iends(v, vn, ".bmodel"))
            type = "model";
        else return;
        pass = type;
    } else if (strcmp(type, "md6Def") != 0 && strcmp(type, "model") != 0 && strcmp(type, "cm") != 0 &&
               strcmp(type, "discreteAnimation") != 0 && strcmp(type, "staticParticleModel") != 0 &&
               strcmp(type, "swf") != 0 && strcmp(type, "image") != 0 && mb_geometry_or_movie_ext(v, vn)) {
        return;
    }
    if (ambiguous) {
        _snprintf_s(probed, sizeof probed, _TRUNCATE, "?%s", type);
        pass = probed;
    }
    sc->optional(sc->ctx, pass, v, vn);
    if (!strcmp(type, "sound") && !mb_sdk_or_mod(v, vn))
        sc->fn(sc->ctx, MB_SOUND_EVENT, v, vn);
}

static void mb_emit_asset_field(const mb_scan *sc, const char *key, size_t len, const char *v, size_t vn)
{
    int list = len > 5 && mb_ieq_n(key, 5, "item[") && sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH;
    size_t first = 0, i;
    size_t count = list ? mb_reflected_span(sc->decl_type, sc->block[sc->depth-1], sc->block_n[sc->depth-1], 1, &first)
                        : mb_reflected_span(sc->decl_type, key, len, 0, &first);
    if (count) {
        for (i = 0; i < count; i++)
            mb_emit_typed_optional(sc, MB_REF_FIELDS[first + i].type, count > 1, v, vn);
        return;
    }
    {
        const char *ctx_type = mb_contextual_field(sc, key, len);
        if (ctx_type) mb_emit_typed_optional(sc, ctx_type, 0, v, vn);
    }
}

/* The native breakable grammar accepts unquoted paths, including Windows separators. */
static void mb_breakable_need(mb_scan *sc, const char *type, const mb_tok *value)
{
    if (!value->n || value->p[0] == '_') return;
    if (!memchr(value->p, '\\', value->n)) {
        sc->optional(sc->ctx, type, value->p, value->n);
    } else {
        char *name = sh_textn(value->p, value->n);
        size_t i;
        if (!name) return;
        for (i = 0; i < value->n; i++) if (name[i] == '\\') name[i] = '/';
        sc->optional(sc->ctx, type, name, value->n);
        free(name);
    }
}

static void mb_scan_value(mb_scan *sc, const mb_tok *key, const mb_tok *val)
{
    const char *k = key->p, *v = val->p;
    size_t kn = key->n, vn = val->n;
    int quoted = val->kind == TK_STR;
    const char *parent = sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH ? sc->block[sc->depth - 1] : NULL;
    size_t parent_n = sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH ? sc->block_n[sc->depth - 1] : 0;
    if (sc->is_animweb && key->kind == TK_STR && parent &&
        (mb_ieq_n(parent, parent_n, "modelInfos") || mb_ieq_n(parent, parent_n, "models"))) {
        /* modelInfos { "<md6>" "<alias>" ... } pairs; models { "<md6>" ... } a list. */
        if (mb_iends(k, kn, ".md6")) sc->fn(sc->ctx, "md6Def", k, kn);
        if (quoted && vn && mb_ieq_n(parent, parent_n, "models") && mb_iends(v, vn, ".md6")) sc->fn(sc->ctx, "md6Def", v, vn);
        return;
    }
    if (vn == 0 || v[0] == '_') return;
    if (sc->optional && !strcmp(sc->decl_type, "breakable") && (quoted || val->kind == TK_WORD)) {
        const char *type = NULL;
        if (sc->depth == 1 && mb_ieq_n(k, kn, "model")) type = "discreteAnimation";
        else if (parent && sc->depth == 2 && (mb_ieq_n(parent, parent_n, "explosion") ||
                 mb_ieq_n(parent, parent_n, "trail") || mb_ieq_n(parent, parent_n, "decal")))
            type = mb_reflected_field("breakable", k, kn, 0);
        if (type) { mb_breakable_need(sc, type, val); return; }
    }
    if (sc->is_material && mb_iends(k, kn, "program") && (quoted || val->kind == TK_WORD)) {
        sc->fn(sc->ctx, "renderProg", v, vn);
        return;
    }
    if (sc->is_material && (quoted || val->kind == TK_WORD) &&
        (mb_ieq_n(k, kn, "decaldiffusemap") || mb_ieq_n(k, kn, "decalspecularmap") || mb_ieq_n(k, kn, "decalbumpmap"))) {
        sc->fn(sc->ctx, "decalatlas", v, vn);
        return;
    }
    if (sc->is_material && (quoted || val->kind == TK_WORD) && mb_ieq_n(k, kn, "transatlasmap")) {
        sc->fn(sc->ctx, "transsortatlas", v, vn);
        return;
    }
    if (sc->is_material && (quoted || val->kind == TK_WORD) &&
        (mb_ieq_n(k, kn, "lightprojectmap") || mb_ieq_n(k, kn, "lightfalloffmap"))) {
        size_t i = vn;
        while (i && !isspace((unsigned char)v[i - 1])) --i;
        if (i < vn && v[i] != '_') sc->fn(sc->ctx, "lightatlas", v + i, vn - i);
        return;
    }
    /* A material's register expression can index a table (`temp5 snapmapplus_sdk_<hex>[temp2]` or a
     * campaign curve such as `c4flickertable[time * 2]`): derived/mod tables are required needs and
     * stock tables are optional probes so campaign-only tables enter the closure automatically. */
    if (!quoted && sc->is_material && val->kind == TK_WORD && memchr(v, '[', vn)) {
        size_t i = 0, any_table = 0;
        while (i < vn) {
            if ((isalpha((unsigned char)v[i]) || v[i] == '_') &&
                (i == 0 || !(isalnum((unsigned char)v[i - 1]) || v[i - 1] == '_' || v[i - 1] == '/'))) {
                size_t start = i;
                while (i < vn && (isalnum((unsigned char)v[i]) || v[i] == '_' || v[i] == '/')) i++;
                if (i < vn && v[i] == '[' && i > start) {
                    const char *t = v + start;
                    size_t tn = i - start;
                    if (mb_sdk_or_mod(t, tn)) sc->fn(sc->ctx, "table", t, tn);
                    else if (sc->optional) sc->optional(sc->ctx, "table", t, tn);
                    any_table = 1;
                }
            } else {
                i++;
            }
        }
        if (any_table) return;
    }
    /* A compiled look writes the layerparms image unquoted; the build must see it as it sees a quoted one */
    if (!quoted && sc->is_material && mb_ieq_n(k, kn, "layerparms")) { sc->fn(sc->ctx, "image", v, vn); return; }
    /* A look's keys the compiler passes through as the author wrote them (a particle look's transmap, a base
     * surface's maps) may be bare words: a bare mod image path is the same need a quoted one is. */
    if (!quoted && sc->is_material && val->kind == TK_WORD && vn > 5 && mb_ieq_n(v, 5, "mods/") &&
        (mb_iends(k, kn, "map") || mb_iends(k, kn, "mask") || (kn > 18 && mb_ieq_n(k, 18, "multilayerextramap")))) {
        sc->fn(sc->ctx, "image", v, vn);
        return;
    }
    if (sc->is_material && sc->optional && (quoted || val->kind == TK_WORD) &&
        (mb_ieq_n(k, kn, "transmap") || (kn > 8 && mb_ieq_n(k, 8, "transmap") && k[8] >= '0' && k[8] <= '9'))) {
        size_t i = 8;
        while (i < kn && k[i] >= '0' && k[i] <= '9') i++;
        if (i == kn) { sc->optional(sc->ctx, "image", v, vn); if (!quoted) return; }
    }
    /* The game's cooked material text writes the image of every texture parm as a bare path (sparediffusemap,
     * sparebumpmap2, tilingpatternmap, texturemap, envmap, flowvariation, woundbloodblend ...: 13954591 declares
     * 157 texture render parms, and a key's spelling does not tell them apart) and quotes only the strings its
     * virtual texture is built from. A bare path is probed as an image, as transmap is: a need only when a file
     * of the mod, the campaign's archive or SnapMap's blacklist provides that image. */
    if (!quoted && sc->is_material && sc->optional && val->kind == TK_WORD && memchr(v, '/', vn)) {
        sc->optional(sc->ctx, "image", v, vn);
        return;
    }
    if (!quoted) return;
    if (sc->is_md6 && sc->depth == 2 && mb_ieq_n(parent, parent_n, "init") &&
        mb_ieq_n(k, kn, "inherit")) {
        sc->fn(sc->ctx, "md6Def", v, vn);
        return;
    }
    if (sc->depth == 1 && mb_ieq_n(k, kn, "inherit")) {
        if (vn > 5 && mb_ieq_n(v, 5, "mods/")) sc->fn(sc->ctx, sc->decl_type, v, vn);
        else if (sc->optional) sc->optional(sc->ctx, sc->decl_type, v, vn);
        return;
    }
    if (sc->is_entitydef && sc->optional && parent && sc->depth == 3 &&
        mb_ieq_n(sc->block[1], sc->block_n[1], "edit")) {
        if (mb_ieq_n(parent, parent_n, "renderModelInfo") && mb_ieq_n(k, kn, "model")) sc->render_model = *val;
        if (mb_ieq_n(parent, parent_n, "clipModelInfo")) {
            if (mb_ieq_n(k, kn, "type")) sc->clip_type = *val;
            if (mb_ieq_n(k, kn, "clipModelName")) sc->clip_name = *val;
        }
    }
    if (sc->optional) mb_emit_asset_field(sc, k, kn, v, vn);
    if (sc->optional && sc->is_fx && parent && mb_ieq_n(parent, parent_n, "modelParms") &&
        mb_ieq_n(k, kn, "modelName") && !mb_iends(v, vn, ".md6")) {
        sc->optional(sc->ctx, "model", v, vn);
        return;
    }
    if (sc->is_animweb && mb_ieq_n(k, kn, "name") && mb_iends(v, vn, ".md6anim")) {
        sc->fn(sc->ctx, "anim", v, vn);
        return;
    }
    if (sc->is_fx) {
        /* An effect spawns its particles and ribbons by decl name. */
        if (mb_ieq_n(k, kn, "declPrt")) { sc->fn(sc->ctx, "particle", v, vn); return; }
        if (mb_ieq_n(k, kn, "declRibbon")) { sc->fn(sc->ctx, "ribbon", v, vn); return; }
        if (mb_ieq_n(k, kn, "lightMtr") || mb_ieq_n(k, kn, "decalMtr")) { sc->fn(sc->ctx, "material", v, vn); return; }
        if (mb_ieq_n(k, kn, "triggerDef")) { sc->fn(sc->ctx, "entityDef", v, vn); return; }
        if (mb_ieq_n(k, kn, "damageDecl")) { sc->fn(sc->ctx, "damage", v, vn); return; }
        /* The tables, flares and envs an effect names, when they are the mod's or the product's (the Graphics SDK's
         * derived ones: snapmapplus_sdk_<hex>, snapmapplus/sdk/<hex>); the game's own stay unscanned. */
        if (mb_sdk_or_mod(v, vn)) {
            if (mb_ieq_n(k, kn, "intensityTable") || mb_ieq_n(k, kn, "sizeTable") || mb_ieq_n(k, kn, "customTable1") ||
                mb_ieq_n(k, kn, "customTable2") || (kn > 11 && mb_ieq_n(k, 11, "offsetTable")) ||
                (kn > 11 && mb_ieq_n(k, 11, "rotateTable"))) { sc->fn(sc->ctx, "table", v, vn); return; }
            if (mb_ieq_n(k, kn, "declFlare")) { sc->fn(sc->ctx, "flare", v, vn); return; }
            if (mb_ieq_n(k, kn, "declEnv")) { sc->fn(sc->ctx, "env", v, vn); return; }
            if (mb_ieq_n(k, kn, "overlay")) { sc->fn(sc->ctx, "material", v, vn); return; }
        }
    }
    if (sc->is_emitter && mb_ieq_n(k, kn, "material")) { sc->fn(sc->ctx, "material", v, vn); return; }
    /* a particle decl's curve tables (edit.tableDecls item[N]), the mod's or the product's */
    if (sc->is_emitter && parent && mb_ieq_n(parent, parent_n, "tableDecls") && kn > 5 && mb_ieq_n(k, 5, "item[") &&
        mb_sdk_or_mod(v, vn)) {
        sc->fn(sc->ctx, "table", v, vn);
        return;
    }
    if (sc->is_entitydef && mb_iends(v, vn, ".swf")) { sc->fn(sc->ctx, "swf", v, vn); return; }
    if (sc->is_md6) {
        if (mb_ieq_n(k, kn, "mesh")) { sc->fn(sc->ctx, "baseModel", v, vn); return; }
        if (mb_ieq_n(k, kn, "skeleton")) { sc->fn(sc->ctx, "skeleton", v, vn); return; }
        if (mb_ieq_n(k, kn, "anim")) { sc->fn(sc->ctx, "anim", v, vn); return; }
    }
    if (mb_ieq_n(k, kn, "model") || mb_ieq_n(k, kn, "renderModelName")) {
        if (sc->optional && mb_iends(v, vn, ".break")) { sc->optional(sc->ctx, "breakable", v, vn - 6); return; }
        if (mb_iends(v, vn, ".md6")) sc->fn(sc->ctx, "md6Def", v, vn);
        else if (mb_iends(v, vn, ".lwo") || mb_iends(v, vn, ".ase") || mb_iends(v, vn, ".ma") ||
                 mb_iends(v, vn, ".obj") || mb_iends(v, vn, ".fbx") || mb_iends(v, vn, ".bmodel"))
            sc->fn(sc->ctx, "model", v, vn);
        return;
    }
    if (mb_ieq_n(k, kn, "md6Def")) { sc->fn(sc->ctx, "md6Def", v, vn); return; }
    /* A sound decl a mod provides: stock names are Wwise events registered
     * from the events file, not files, so only a mods/ name is a need. */
    if ((mb_ieq_n(k, kn, "soundShader") || mb_ieq_n(k, kn, "sound")) && vn > 5 && mb_ieq_n(v, 5, "mods/")) {
        sc->fn(sc->ctx, "sound", v, vn);
        return;
    }
    /* DOOM's own event, named by itself: not a need (no file), but the stock-bank question asks about it */
    if ((mb_ieq_n(k, kn, "soundShader") || mb_ieq_n(k, kn, "sound")) && vn > 5 &&
        (mb_ieq_n(v, 5, "play_") || mb_ieq_n(v, 5, "stop_"))) {
        sc->fn(sc->ctx, MB_SOUND_EVENT, v, vn);
        return;
    }
    /* renderModelInfo customMaterial names the material the decl's model is
     * drawn with, so the plan registers it before the entityDef that names it. */
    if (mb_ieq_n(k, kn, "customMaterial")) { sc->fn(sc->ctx, "material", v, vn); return; }
    if (mb_ieq_n(k, kn, "entityDef")) { sc->fn(sc->ctx, "entityDef", v, vn); return; }
    if (parent && mb_ieq_n(parent, parent_n, "buildGameRefEntityDefs") && kn > 5 && mb_ieq_n(k, 5, "item[")) {
        sc->fn(sc->ctx, "entityDef", v, vn);
        return;
    }
    if (sc->is_sedef && mb_ieq_n(k, kn, "previewImage")) { sc->fn(sc->ctx, "material", v, vn); return; }
    if (sc->is_material && (mb_iends(k, kn, "map") || mb_iends(k, kn, "mask") ||
                            mb_ieq_n(k, kn, "editorimage") || mb_ieq_n(k, kn, "qer_editorimage") ||
                            mb_ieq_n(k, kn, "layerparms") || (kn > 18 && mb_ieq_n(k, 18, "multilayerextramap")))) {
        sc->fn(sc->ctx, "image", v, vn);
    }
}

/* Shader source is read on either renderer when the cooked program is unavailable.
 * Keep each include and $renderParm on the file that reads it so slicing a unit
 * retains the same dependencies as building the whole mod. */
static void mb_scan_shader(const unsigned char *text, size_t len, sh_mb_need_fn optional, void *ctx)
{
    const char folder[] = "decls/renderprogs/";
    size_t i = 0;
    while (i < len) {
        unsigned char ch = text[i++];
        if (ch == '/' && i < len && text[i] == '/') {
            while (i < len && text[i] != '\n') ++i;
        } else if (ch == '/' && i < len && text[i] == '*') {
            ++i;
            while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            i = i + 1 < len ? i + 2 : len;
        } else if (ch == '"') {
            while (i < len && text[i] != '"' && text[i] != '\n') ++i;
            if (i < len && text[i] == '"') ++i;
        } else if (ch == '$' && i < len && (isalpha(text[i]) || text[i] == '_')) {
            size_t start = i++;
            while (i < len && (isalnum(text[i]) || text[i] == '_')) ++i;
            optional(ctx, "renderParm", (const char *)text + start, i - start);
        } else if (ch == '#') {
            size_t start, end;
            unsigned char close;
            while (i < len && (text[i] == ' ' || text[i] == '\t')) ++i;
            if (len - i < 7 || memcmp(text + i, "include", 7)) continue;
            i += 7;
            while (i < len && (text[i] == ' ' || text[i] == '\t')) ++i;
            if (i == len || (text[i] != '"' && text[i] != '<')) continue;
            close = text[i++] == '<' ? '>' : '"';
            start = i;
            while (i < len && text[i] != close && text[i] != '\n') ++i;
            if (i == len || text[i] != close) continue;
            end = i++;
            while (start < end && text[start] == '/') ++start;
            if (end - start >= sizeof folder - 1 &&
                !_strnicmp((const char *)text + start, folder, sizeof folder - 1)) start += sizeof folder - 1;
            size_t k = start;
            while (k < end && text[k] != '\\' && text[k] != ':' &&
                   !(text[k] == '.' && k + 1 < end && text[k + 1] == '.')) ++k;
            if (k == end && k > start) optional(ctx, SH_MB_RENDER_INCLUDE, (const char *)text + start, end - start);
        }
    }
}

typedef struct mb_component_text {
    const char *salt, *next;
    sh_mb_component_fn bind;
    void *context;
    mb_buf output;
    int bare;
} mb_component_text;

static void mb_component_ref(void *context, const char *type, const char *value, size_t len)
{
    mb_component_text *c = context;
    if (c->output.oom || strcmp(type, "propUseComponent") ||
        (len >= 5 && !_strnicmp(value, "mods/", 5)) || (len >= 6 && !_strnicmp(value, "decls/", 6)) ||
        (len >= 7 && !_strnicmp(value, "native:", 7))) return;
    c->bare = 1;
    char *bare = sh_textn(value, len), *qualified = bare ? sh_textf("mods/%s/%s", c->salt, bare) : NULL;
    int bind = qualified ? c->bind(c->context, bare, qualified) : -1;
    if (bind > 0) {
        mb_put(&c->output, c->next, (size_t)(value - c->next));
        mb_puts(&c->output, qualified);
        c->next = value + len;
    } else if (bind < 0) c->output.oom = 1;
    free(bare);
    free(qualified);
}

static void mb_ignore_ref(void *context, const char *type, const char *name, size_t len)
{ (void)context; (void)type; (void)name; (void)len; }

int sh_mb_bind_use_components(const char *salt, const char *text, size_t len, sh_mb_component_fn bind, void *context,
                              char **out, size_t *out_len, int *has_bare)
{
    mb_component_text c = {salt, text, bind, context};
    *out = NULL;
    mb_scan_refs("entityDef", (const unsigned char *)text, len, mb_component_ref, mb_ignore_ref, &c);
    if (has_bare) *has_bare = c.bare;
    if (c.next != text) mb_put(&c.output, c.next, (size_t)(text + len - c.next));
    if (c.output.oom) { free(c.output.p); return 0; }
    *out = c.output.p;
    if (*out) *out_len = c.output.n;
    return 1;
}

void mb_scan_refs(const char *decl_type, const unsigned char *text, size_t len, sh_mb_need_fn optional,
                      sh_mb_need_fn fn, void *ctx)
{
    mb_scan sc;
    mb_tok key = { TK_END, NULL, 0 }, t;
    size_t pos = 0;
    enum { EXPECT_KEY, AFTER_KEY, AFTER_VALUE } state = EXPECT_KEY;
    if (!decl_type || !text || !fn) return;
    if (optional && (!strcmp(decl_type, "renderProg") || !strcmp(decl_type, SH_MB_RENDER_INCLUDE)))
        mb_scan_shader(text, len, optional, ctx);
    if (!strcmp(decl_type, SH_MB_RENDER_INCLUDE)) return;   /* shader text: no key and value of a decl */
    memset(&sc, 0, sizeof sc);
    sc.decl_type = decl_type;
    sc.is_md6 = strcmp(decl_type, "md6Def") == 0;
    sc.is_sedef = strcmp(decl_type, "snapEditorEntityDef") == 0;
    sc.is_material = strcmp(decl_type, "material") == 0 || strcmp(decl_type, "material2") == 0;
    sc.is_animweb = strcmp(decl_type, "animWeb") == 0;
    sc.is_fx = strcmp(decl_type, "fx") == 0;
    sc.is_emitter = strcmp(decl_type, "particle") == 0 || strcmp(decl_type, "ribbon") == 0;
    sc.is_entitydef = strcmp(decl_type, "entityDef") == 0;
    sc.fn = fn;
    sc.optional = optional;
    sc.ctx = ctx;
    for (;;) {
        t = mb_next_tok(text, len, &pos);
        if (t.kind == TK_END) break;
        switch (t.kind) {
        case TK_LBRACE:
            if (sc.depth < MB_SCAN_DEPTH) {
                int named = state != EXPECT_KEY && key.p != NULL;
                sc.block[sc.depth] = named ? key.p : "";
                sc.block_n[sc.depth] = named ? key.n : 0;
            }
            sc.depth++;
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_RBRACE:
            if (state == AFTER_KEY && key.p) {
                mb_tok none = { TK_STR, key.p + key.n, 0 };
                mb_scan_value(&sc, &key, &none);
            }
            if (sc.depth > 0) sc.depth--;
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_EQ:
            break;
        case TK_SEMI:
        case TK_COMMA:
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_GROUP:
            if (state == AFTER_KEY) state = AFTER_VALUE;
            break;
        case TK_WORD:
        case TK_STR:
            if (sc.optional && !strcmp(sc.decl_type, "breakable") && sc.depth == 3 &&
                mb_ieq_n(sc.block[1], sc.block_n[1], "decal")) {
                const char *type = mb_reflected_field("breakable", sc.block[2], sc.block_n[2], 1);
                if (type) { mb_breakable_need(&sc, type, &t); break; }
            }
            if (state == AFTER_KEY && key.p) {
                if (!strcmp(sc.decl_type, "articulatedFigure") && mb_ieq_n(key.p, key.n, "model") &&
                    mb_ieq_n(t.p, t.n, "custom") && mb_in_block(&sc, "body"))
                    mb_scan_af_shape(&sc, text, len, pos);
                mb_scan_value(&sc, &key, &t);
                state = AFTER_VALUE;
            } else {
                key = t;
                state = AFTER_KEY;
            }
            break;
        }
    }
    if (sc.is_entitydef && sc.optional) {
        mb_tok model = {0};
        if (!sc.clip_type.p || mb_ieq_n(sc.clip_type.p, sc.clip_type.n, "CLIPMODEL_RENDERMODEL"))
            model = sc.render_model;
        else if (mb_ieq_n(sc.clip_type.p, sc.clip_type.n, "CLIPMODEL_CUSTOM")) model = sc.clip_name;
        if (model.n && !mb_iends(model.p, model.n, ".md6"))
            sc.optional(sc.ctx, "cm", model.p, model.n);
    }
}

void sh_mb_scan_needs(const char *decl_type, const unsigned char *text, size_t len, sh_mb_need_fn fn, void *ctx)
{
    mb_scan_refs(decl_type, text, len, NULL, fn, ctx);
}

/* A bare (unquoted) word naming a mod resource whose name holds '-'. The engine's breakable and material
 * lexers end a bare word at '-', so `fx mods/<salt>/fx/x-y` reaches the game as two tokens and the decl
 * falls back to defaults. A decl name is therefore quoted; a raw file (an image, a model) may instead use
 * '_', the spelling the engine derives its path with. A salt itself never has '-'. */
int sh_mb_scan_bare_hyphen(const unsigned char *text, size_t len, sh_mb_bare_fn fn, void *ctx)
{
    size_t pos = 0, counted = 0;
    int line = 1, found = 0;
    if (!text) return 0;
    for (;;) {
        mb_tok t = mb_next_tok(text, len, &pos);
        size_t at;
        if (t.kind == TK_END) break;
        if (t.kind != TK_WORD || t.n <= 5 || !mb_ieq_n(t.p, 5, "mods/") || !memchr(t.p, '-', t.n)) continue;
        at = (size_t)((const unsigned char *)t.p - text);
        for (; counted < at; counted++) if (text[counted] == '\n') line++;
        found++;
        if (fn) fn(ctx, line, t.p, t.n);
    }
    return found;
}

