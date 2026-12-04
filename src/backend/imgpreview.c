/* Reads the installed resource containers for image and material previews: decodes DEFLATE and BCn on the
 * CPU and publishes RGBA. Compact catalog metadata stays in memory while payloads stay on disk. */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <share.h>

#include "imgpreview.h"
#include "preview.h"
#include "bcn.h"
#include "megapreview.h"   /* the .vmtr atlas: the other half of the material catalog */
#include "host_image.h"
#include "backend_log.h"
#include "raw_deflate.h"

#define MAX_PREVIEW 240u        /* matches megapreview's 2x2-page budget, so both routes agree */

typedef struct { const char *name; unsigned long long roff; unsigned usz, csz;
                 unsigned char kind, box, hidden, patch, rtype; } rec_t;
/* kind: one of SH_ASSET_*, below.  box: which container (0 = SnapMap, 1 = Campaign).
 * hidden: excluded from the browser listing (a duplicate of a SnapMap record, or a base-game
 * record of a type we do not offer). Still findable by name -- see find_rec.
 * patch: the row's backing file, from its .pindex row: 0 = <stem>.resources, 1 = <stem>.patch.
 * rtype: the g_kinds entry the row matched, which names its resource type. */

/* Maps indexed decl types to browser kinds, optionally filtered by filename suffix. Models combine
 * .lwo, md6Def and discreteAnimation records; baked .bmodel geometry is its own kind. */
#define KT(type, kind)               { type, sizeof(type) - 1u, kind, NULL, 0 }
#define KS(type, kind, suffix)       { type, sizeof(type) - 1u, kind, suffix, sizeof(suffix) - 1u }
static const struct { const char *type; unsigned len; unsigned char kind; const char *suffix; unsigned slen; } g_kinds[] = {
    KT("material",            SH_ASSET_MATERIAL),
    KT("image",               SH_ASSET_IMAGE),
    KT("transsortatlas",      SH_ASSET_IMAGE),
    KS("model",               SH_ASSET_MODEL,      ".lwo"),
    KT("md6Def",              SH_ASSET_MODEL),
    KT("sound",               SH_ASSET_SOUND),
    KT("fx",                  SH_ASSET_FX),
    KT("particle",            SH_ASSET_PARTICLE),
    KT("decalatlas",          SH_ASSET_DECALATLAS),
    KT("snapEditorEntityDef", SH_ASSET_SNAPDEF),
    KT("entityDef",           SH_ASSET_ENTITYDEF),
    /* Baked brush geometry; recognized palette modules are promoted during catalog loading. */
    KS("model",               SH_ASSET_BMODEL,     ".bmodel"),
    KT("cm",                  SH_ASSET_CLIPMODEL),
    /* Breakable .lwo props can be indexed as discreteAnimation; they are listed with Models. */
    KT("discreteAnimation",   SH_ASSET_MODEL),
    KT("perks",               SH_ASSET_PERK),
    KT("projectile",          SH_ASSET_PROJECTILE),
    KT("weapon",              SH_ASSET_WEAPON),
    /* Animations and animWebs from both SnapMap and campaign gameresources. */
    KT("anim",                SH_ASSET_ANIMATION),
    KT("animWeb",             SH_ASSET_ANIMATION),
    /* .bswf records enter the browser under their .swf names; .bimage records (lightprobe cubemaps
     * and UI atlases) enter Images so they are lookupable and previewable. */
    KS("file",                SH_ASSET_SWF,        ".bswf"),
    KS("file",                SH_ASSET_IMAGE,      ".bimage"),
    /* Cooked MD6 geometry. An md6Def is the public logical model and names one of these rows through
     * its `mesh` field. Keep the row addressable by exact name, but never expose it as a browser kind. */
    KT("baseModel",           SH_IMGPREVIEW_BASEMODEL_KIND),
    /* Light projection images. Names repeat light-material names, so they keep their own kind; the
     * ones with no light material are listed under Lights (imgpreview_load). */
    KT("lightatlas",          SH_ASSET_LIGHTATLAS),
    /* Particle meshes, listed under Models when no model row shares the name. */
    KT("staticParticleModel", SH_ASSET_PARTMESH),
    /* Asset Workbench catalogs. */
    KT("env",                 SH_ASSET_ENV),
    KT("skins",               SH_ASSET_SKIN),
    KT("ribbon",              SH_ASSET_RIBBON),
    KT("flare",               SH_ASSET_FLARE),
    KT("ebolt",               SH_ASSET_EBOLT),
    KT("snapCustomIcon",      SH_ASSET_ICON),
    KT("snapTileImage",       SH_ASSET_ICON),
    KT("weaponReticle",       SH_ASSET_ICON),
    KT("font",                SH_ASSET_FONT),
    KT("ammo",                SH_ASSET_AMMO),
    KT("upgrade",             SH_ASSET_UPGRADE),
    KT("damage",              SH_ASSET_DAMAGE),
    KT("explosion",           SH_ASSET_EXPLOSION),
    KT("statusEffect",        SH_ASSET_STATUSEFFECT),
    KT("throwable",           SH_ASSET_THROWABLE),
    KT("inventoryItem",       SH_ASSET_INVENTORY),
    KT("lootDrop",            SH_ASSET_LOOTDROP),
    KT("snapAIEncounter",     SH_ASSET_ENCOUNTER),
    KT("snapAIEncounterTable",SH_ASSET_ENCOUNTER),
    KT("gameEventCallout",    SH_ASSET_CALLOUT),
    KT("advancedScreenViewShake", SH_ASSET_SCREENSHAKE),
    KT("screenViewShake",     SH_ASSET_SCREENSHAKE),
    KT("rumble",              SH_ASSET_RUMBLE),
    KT("table",               SH_ASSET_TABLE),
    KT("projectileImpactEffect", SH_ASSET_IMPACT),
    KT("breakable",           SH_ASSET_BREAKABLE),
    KT("syncInteractions",    SH_ASSET_SYNC),
    KT("gorewounds",          SH_ASSET_GORE),
    KT("goreBehavior",        SH_ASSET_GORE),
    KT("goreGraph",           SH_ASSET_GORE),
    KT("aiFSMManager",        SH_ASSET_AI),
    KT("aiBehavior",          SH_ASSET_AI),
    KT("faction",             SH_ASSET_AI),
    KT("skeleton",            SH_ASSET_SKELETON),
    KT("articulatedFigure",   SH_ASSET_SKELETON)
};
#undef KT
#undef KS
#define KIND_COUNT ((int)(sizeof g_kinds / sizeof g_kinds[0]))

/* idx: the raw index until names are compacted. res/patch: the two payload files a row's selector picks
 * between; patch stays NULL when the box was read from a plain .index. pindex: the index was <stem>.pindex. */
typedef struct { unsigned char *idx; size_t idxLen; HANDLE res, patch; int pindex; } box_t;

/* Union of sound decls and soundbanksinfo.xml events, deduplicated case-insensitively (neither source has
 * every name); path-form decl wrappers need the later play_<leaf> deduplication pass. */
static unsigned char *g_wwise;           /* compact strings; relevant tag stream only on pool OOM */
static size_t         g_wwiseBytes;
static size_t         g_wwiseSourceBytes;
static size_t         g_wwiseTagBytes;
static const char   **g_ev;              /* event names NOT already present as a decl */
static int            g_evCount;

/* Union of material decl names and VMTR atlas names. The decl record wins on duplicates; has_decl tells
 * a decl (customMaterial) from an atlas-only rectangle (virtualmapping). */
static const char   **g_vt;              /* .vmtr names with NO material decl; point into megapreview */
static int            g_vtCount;

/* Groups sounds by Wwise bank; an event in several banks prefers a specific bank over doom_initial. */
typedef struct { const char *name; const char *bank; } sndbank_t;
static sndbank_t     *g_sb;              /* one row per DISTINCT event; both ptrs into g_wwise      */
static int            g_sbCount;
#define SB_BASE_BANK  "doom_initial"     /* the always-loaded bank a specific one should win over   */

static box_t   g_box[2];                 /* 0 = snap_gameresources, 1 = gameresources */
static rec_t  *g_rec;
static int     g_recCount;
static char   *g_namePool;               /* compact record names after raw indexes are parsed */
static size_t  g_namePoolBytes;
static int     g_loaded;
static int     g_soundLoaded;            /* optional Wwise union attempted */
static int     g_vmtrLoaded;             /* optional decl-less material union attempted */
static int    *g_byName;                 /* record indices sorted by (kind, name, index) */
static wchar_t g_baseDir[32768];         /* <game>\base, held whole */
/* Loose base\video .bik/.bk2 files, named video/<path>.bik|.bk2, sorted case-insensitively; listed on first use. */
static char  **g_video;
static int     g_videoCount;
static int     g_videoLoaded;
static SRWLOCK g_lock = SRWLOCK_INIT;

static unsigned be32(const unsigned char *p) { return ((unsigned)p[0]<<24)|((unsigned)p[1]<<16)|((unsigned)p[2]<<8)|p[3]; }
static unsigned long long be64(const unsigned char *p)
{ unsigned long long v=0; for (int i=0;i<8;++i) v=(v<<8)|p[i]; return v; }
static unsigned le32(const unsigned char *p)
{ return (unsigned)p[0]|((unsigned)p[1]<<8)|((unsigned)p[2]<<16)|((unsigned)p[3]<<24); }

/* Converts generated/swf/<name>.bswf to swf/<name>.swf in place (the result is shorter, so the prefix pointer
 * advances); unexpected names are left unchanged. */
static const char *imgpreview_swf_name(char *name, unsigned nl)
{
    if (nl >= 5 && _stricmp(name + nl - 5, ".bswf") == 0)
        memcpy(name + nl - 5, ".swf", 5);           /* copies the terminator too */
    return (_strnicmp(name, "generated/", 10) == 0) ? name + 10 : name;
}

static int imgpreview_take_field(unsigned char *buf, size_t len, size_t *offset,
                                 unsigned char **value, unsigned *value_len)
{
    if (!buf || !offset || !value || !value_len || *offset > len || len - *offset < 4u) return 0;
    unsigned n = le32(buf + *offset);
    *offset += 4u;
    if ((size_t)n > len - *offset) return 0;
    *value = buf + *offset;
    *value_len = n;
    *offset += n;
    return 1;
}

/* Parse one complete index buffer. A malformed record rejects the whole box and rolls back every
 * record appended from it, so callers never expose a partial catalog assembled from corrupt input. */
static int imgpreview_parse_box_index(int b, unsigned char *buf, size_t len, int allow_patch)
{
    if (b < 0 || b >= (int)(sizeof g_box / sizeof g_box[0]) || !buf || len < 0x28u) return 0;
    if (buf[0] != 0x05 || memcmp(buf + 1, "SER", 3) != 0) return 0;

    unsigned n = be32(buf + 0x20);
    size_t o = 0x28;
    int first_record = g_recCount;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char *type_bytes = NULL, *name_bytes = NULL, *path_bytes = NULL;
        unsigned tl = 0, nl = 0, pl = 0;
        if (!imgpreview_take_field(buf, len, &o, &type_bytes, &tl) ||
            !imgpreview_take_field(buf, len, &o, &name_bytes, &nl) ||
            !imgpreview_take_field(buf, len, &o, &path_bytes, &pl) ||
            o > len) {
            g_recCount = first_record;
            return 0;
        }
        /* Every non-final record carries a 25-byte block. Both shipped indexes omit the final
         * four inter-record bytes at EOF, leaving a complete 21-byte terminal block. Accept that
         * exact terminal shape; any other short block is truncation and rejects the whole box. */
        size_t block_len = 25u;
        if (i + 1u == n && len - o == 21u) block_len = 21u;
        if (len - o < block_len) {
            g_recCount = first_record;
            return 0;
        }
        /* Byte 20 of the fixed block selects the payload file: 0 = .resources, 1 = .patch. A plain
         * .index always carries 0. Any other value is not a row this reader understands. */
        if (buf[o + 20u] > 1u || (buf[o + 20u] == 1u && !allow_patch)) {
            g_recCount = first_record;
            return 0;
        }
        (void)path_bytes; (void)pl;
        const char *type = (const char *)type_bytes;
        const char *name = (const char *)name_bytes;
        const unsigned char *blk = buf + o;
        o += block_len;

        int kind = -1, rtype = -1;
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (tl != g_kinds[k].len || memcmp(type, g_kinds[k].type, tl) != 0) continue;
            /* Names are not NUL-terminated here (that happens below), so match the suffix against
             * the known length rather than with strcmp. */
            /* Continue after a suffix miss: later rows can map the same decl
             * type to another browser kind.
             */
            if (g_kinds[k].suffix &&
                (nl < g_kinds[k].slen ||
                 _strnicmp(name + nl - g_kinds[k].slen, g_kinds[k].suffix, g_kinds[k].slen) != 0))
                continue;
            kind = g_kinds[k].kind;
            rtype = k;
            break;
        }
        if (kind < 0) continue;

        /* Campaign gameresources (box 1) mounts all browser asset kinds except SnapMap's own
         * editor palette definitions (snapEditorEntityDef). */
        if (b == 1 && kind == SH_ASSET_SNAPDEF)
            continue;

        if ((g_recCount & 1023) == 0) {
            rec_t *bigger = (rec_t *)realloc(g_rec, (size_t)(g_recCount + 1024) * sizeof *bigger);
            if (!bigger) {
                g_recCount = first_record;
                return 0;
            }
            g_rec = bigger;
        }
        rec_t *r = &g_rec[g_recCount++];
        r->name = name; r->roff = be64(blk); r->usz = be32(blk + 8); r->csz = be32(blk + 12);
        r->kind = (unsigned char)kind; r->box = (unsigned char)b; r->hidden = 0;
        r->patch = blk[20]; r->rtype = (unsigned char)rtype;
        /* The path-length prefix immediately follows the name. It has already been decoded, so its
         * first byte can safely terminate the retained name in place. */
        ((char *)name)[nl] = '\0';
        if (kind == SH_ASSET_SWF) r->name = imgpreview_swf_name((char *)name, nl);
    }
    return 1;
}

/* Reads a whole index file, or returns NULL. */
static unsigned char *imgpreview_read_index(const wchar_t *path, size_t *out_len)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 ||
        (unsigned long long)sz.QuadPart > 0xFFFFFFFFull ||
        (unsigned long long)sz.QuadPart > (size_t)-1) {
        CloseHandle(f);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    unsigned char *buf = (unsigned char *)malloc(len);
    DWORD got = 0;
    if (!buf || !ReadFile(f, buf, (DWORD)len, &got, NULL) || got != (DWORD)len) {
        CloseHandle(f); free(buf); return NULL;
    }
    CloseHandle(f);
    *out_len = len;
    return buf;
}

static HANDLE imgpreview_open_payload(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

/* Loads one container. The game reads <stem>.pindex, whose rows point into <stem>.resources or
 * <stem>.patch (the patched copies of changed records), so that is the index read here. A plain
 * <stem>.index, which names only .resources and carries the pre-patch bytes, is the fallback when the
 * .pindex or its .patch is absent or unreadable. */
static int imgpreview_load_box(int b, const wchar_t *stem)
{
    static wchar_t p[32768];
    const size_t pcap = sizeof p / sizeof p[0];
    _snwprintf_s(p, pcap, _TRUNCATE, L"%ls\\%ls.resources", g_baseDir, stem);
    HANDLE res = imgpreview_open_payload(p);
    if (!res) return 0;

    for (int pindex = 1; pindex >= 0; --pindex) {
        HANDLE patch = NULL;
        if (pindex) {
            _snwprintf_s(p, pcap, _TRUNCATE, L"%ls\\%ls.patch", g_baseDir, stem);
            if (!(patch = imgpreview_open_payload(p))) continue;
        }
        size_t len = 0;
        _snwprintf_s(p, pcap, _TRUNCATE, L"%ls\\%ls.%ls", g_baseDir, stem, pindex ? L"pindex" : L"index");
        unsigned char *buf = imgpreview_read_index(p, &len);
        /* Header: magic "\x05SER", BE count at +0x20, records at +0x28. Each record is three
         * length-prefixed ASCII strings then a 25-byte fixed block. */
        if (!buf || !imgpreview_parse_box_index(b, buf, len, pindex)) {
            free(buf);
            if (patch) CloseHandle(patch);
            continue;
        }
        g_box[b].idx = buf;
        g_box[b].idxLen = len;
        g_box[b].res = res;
        g_box[b].patch = patch;
        g_box[b].pindex = pindex;
        return 1;
    }
    CloseHandle(res);
    return 0;
}

static const rec_t *g_sortRec;

/* Sort record indices by case-insensitive name, then original position. The position tie-break
 * makes the earliest spelling the canonical string when the two boxes differ only in case. */
static int __cdecl cmp_rec_name(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    int c = _stricmp(g_sortRec[ia].name, g_sortRec[ib].name);
    return c ? c : ia - ib;
}

/* Interns recognized names into one immutable pool and releases the raw index buffers; records keep their
 * disk offsets and sizes. Returns the number of raw bytes released. */
static size_t imgpreview_compact_names(void)
{
    if (g_namePool) return 0;

    int *ord = g_recCount ? (int *)malloc((size_t)g_recCount * sizeof *ord) : NULL;
    if (ord) {
        for (int i = 0; i < g_recCount; ++i) ord[i] = i;
        g_sortRec = g_rec;
        qsort(ord, (size_t)g_recCount, sizeof *ord, cmp_rec_name);
    }

    size_t need = 0;
    for (int i = 0; i < g_recCount; ++i) {
        int at = ord ? ord[i] : i;
        if (ord && i > 0 && _stricmp(g_rec[at].name, g_rec[ord[i - 1]].name) == 0) continue;
        size_t n = strlen(g_rec[at].name) + 1u;
        if (n > (size_t)-1 - need) { free(ord); return 0; }
        need += n;
    }

    char *pool = need ? (char *)malloc(need) : NULL;
    if (need && !pool) { free(ord); return 0; }

    char *dst = pool;
    const char *shared = NULL;
    for (int i = 0; i < g_recCount; ++i) {
        int at = ord ? ord[i] : i;
        int same = ord && i > 0 && _stricmp(g_rec[at].name, g_rec[ord[i - 1]].name) == 0;
        if (!same) {
            size_t n = strlen(g_rec[at].name) + 1u;
            memcpy(dst, g_rec[at].name, n);
            shared = dst;
            dst += n;
        }
        g_rec[at].name = shared;
    }
    free(ord);

    size_t released = 0;
    for (int b = 0; b < (int)(sizeof g_box / sizeof g_box[0]); ++b) {
        if (!g_box[b].idx) continue;
        released += g_box[b].idxLen;
        free(g_box[b].idx);
        g_box[b].idx = NULL;
        g_box[b].idxLen = 0;
    }
    g_namePool = pool;
    g_namePoolBytes = need;
    return released;
}

/* Sort/search helper: the two sources disagree on case, so every comparison here is case-folded. */
static int __cdecl cmp_ci(const void *a, const void *b)
{
    return _stricmp(*(const char * const *)a, *(const char * const *)b);
}

/* Sorts indices by kind, box, name and original index, so the earliest record wins for duplicate names;
 * g_sortRec supplies qsort context. */
static int __cdecl cmp_rec_kind_name(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    const rec_t *x = &g_sortRec[ia], *y = &g_sortRec[ib];
    if (x->kind != y->kind) return (int)x->kind - (int)y->kind;
    if (x->box  != y->box)  return (int)x->box  - (int)y->box;
    int c = _stricmp(x->name, y->name);
    if (c) return c;
    return ia - ib;
}

/* Sort indices by kind, name and original index: the order find_rec searches. */
static int __cdecl cmp_rec_lookup(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    const rec_t *x = &g_sortRec[ia], *y = &g_sortRec[ib];
    if (x->kind != y->kind) return (int)x->kind - (int)y->kind;
    int c = _stricmp(x->name, y->name);
    return c ? c : ia - ib;
}

/* Build the lookup order once the record table is final. Without it (out of memory) lookups
 * answer nothing rather than scanning. */
static void imgpreview_index_names(void)
{
    free(g_byName);
    g_byName = g_recCount ? (int *)malloc((size_t)g_recCount * sizeof *g_byName) : NULL;
    if (!g_byName) return;
    for (int i = 0; i < g_recCount; ++i) g_byName[i] = i;
    g_sortRec = g_rec;
    qsort(g_byName, (size_t)g_recCount, sizeof *g_byName, cmp_rec_lookup);
}

/* Same, over the (event, bank) pair table -- groups an event's per-bank repeats together. */
static int __cdecl cmp_sb_name(const void *a, const void *b)
{
    return _stricmp(((const sndbank_t *)a)->name, ((const sndbank_t *)b)->name);
}

static int __cdecl cmp_sb_key(const void *a, const void *b)
{
    return _stricmp(*(const char * const *)a, ((const sndbank_t *)b)->name);
}

static int imgpreview_add_string_bytes(size_t *total, const char *value)
{
    size_t n = strlen(value) + 1u;
    if (n > (size_t)-1 - *total) return 0;
    *total += n;
    return 1;
}

static char *imgpreview_copy_string(char **next, const char *value)
{
    size_t n = strlen(value) + 1u;
    char *copy = *next;
    memcpy(copy, value, n);
    *next += n;
    return copy;
}

static void *imgpreview_shrink_array(void *items, size_t count, size_t itemBytes)
{
    if (!items) return NULL;
    if (!count) { free(items); return NULL; }
    if (itemBytes > (size_t)-1 / count) return items;
    void *exact = realloc(items, count * itemBytes);
    return exact ? exact : items;
}

static void imgpreview_shrink_wwise_tables(void)
{
    g_ev = (const char **)imgpreview_shrink_array(g_ev, (size_t)g_evCount, sizeof *g_ev);
    g_sb = (sndbank_t *)imgpreview_shrink_array(g_sb, (size_t)g_sbCount, sizeof *g_sb);
}

/* Intern distinct event and bank names so g_sb and its g_ev subset share
 * retained strings after parsing.
 */
static size_t imgpreview_compact_wwise_strings(void)
{
    const char **banks = g_sbCount ? (const char **)malloc((size_t)g_sbCount * sizeof *banks) : NULL;
    int *sbBank = g_sbCount ? (int *)malloc((size_t)g_sbCount * sizeof *sbBank) : NULL;
    int *evRow = g_evCount ? (int *)malloc((size_t)g_evCount * sizeof *evRow) : NULL;
    if ((g_sbCount && (!banks || !sbBank)) || (g_evCount && !evRow)) {
        free(banks); free(sbBank); free(evRow);
        return g_wwiseBytes;
    }

    for (int i = 0; i < g_sbCount; ++i) banks[i] = g_sb[i].bank;
    qsort(banks, (size_t)g_sbCount, sizeof *banks, cmp_ci);
    int bankCount = 0;
    for (int i = 0; i < g_sbCount; ++i)
        if (i == 0 || _stricmp(banks[i], banks[i - 1]) != 0) banks[bankCount++] = banks[i];

    for (int i = 0; i < g_sbCount; ++i) {
        const char *key = g_sb[i].bank;
        const char **found = (const char **)bsearch(&key, banks, (size_t)bankCount,
                                                    sizeof *banks, cmp_ci);
        if (!found) { free(banks); free(sbBank); free(evRow); return g_wwiseBytes; }
        sbBank[i] = (int)(found - banks);
    }
    for (int i = 0; i < g_evCount; ++i) {
        const char *key = g_ev[i];
        sndbank_t *found = (sndbank_t *)bsearch(&key, g_sb, (size_t)g_sbCount,
                                                sizeof *g_sb, cmp_sb_key);
        if (!found) { free(banks); free(sbBank); free(evRow); return g_wwiseBytes; }
        evRow[i] = (int)(found - g_sb);
    }

    size_t need = 0;
    for (int i = 0; i < g_sbCount; ++i)
        if (!imgpreview_add_string_bytes(&need, g_sb[i].name)) {
            free(banks); free(sbBank); free(evRow); return g_wwiseBytes;
        }
    for (int i = 0; i < bankCount; ++i)
        if (!imgpreview_add_string_bytes(&need, banks[i])) {
            free(banks); free(sbBank); free(evRow); return g_wwiseBytes;
        }

    unsigned char *pool = need ? (unsigned char *)malloc(need) : NULL;
    if (need && !pool) {
        free(banks); free(sbBank); free(evRow); return g_wwiseBytes;
    }

    char *next = (char *)pool;
    for (int i = 0; i < g_sbCount; ++i)
        g_sb[i].name = imgpreview_copy_string(&next, g_sb[i].name);
    for (int i = 0; i < bankCount; ++i)
        banks[i] = imgpreview_copy_string(&next, banks[i]);
    for (int i = 0; i < g_sbCount; ++i) g_sb[i].bank = banks[sbBank[i]];
    for (int i = 0; i < g_evCount; ++i) g_ev[i] = g_sb[evRow[i]].name;

    free(g_wwise);
    g_wwise = pool;
    g_wwiseBytes = need;
    free(banks); free(sbBank); free(evRow);
    return need;
}

/* Takes ownership of the mutable NUL-padded Wwise tag buffer and keeps the events that have no equal sound
 * decl, compacted. sourceBytes is the manifest size, for diagnostics. */
static void imgpreview_parse_wwise_buffer_sized(unsigned char *buf, size_t len, size_t sourceBytes)
{
    if (!buf) return;
    buf[len] = '\0';
    g_wwise = buf;
    g_wwiseBytes = len + 1u;
    g_wwiseSourceBytes = sourceBytes;
    g_wwiseTagBytes = len + 1u;

    /* Sort decl names case-insensitively for binary-search deduplication. */
    const char **decl = (const char **)malloc((size_t)g_recCount * sizeof *decl);
    int dn = 0;
    if (decl) {
        for (int i = 0; i < g_recCount; ++i)
            if (g_rec[i].kind == SH_ASSET_SOUND) decl[dn++] = g_rec[i].name;
        qsort(decl, (size_t)dn, sizeof *decl, cmp_ci);
    }

    int cap = 1024, dup = 0;
    g_ev = (const char **)malloc((size_t)cap * sizeof *g_ev);
    if (!g_ev) {
        free(decl);
        free(g_wwise);
        g_wwise = NULL;
        g_wwiseBytes = 0;
        return;
    }

    /* Collect event/bank pairs before collapsing repeated events. */
    int sbCap = 4096;
    sndbank_t *sbRaw = (sndbank_t *)malloc((size_t)sbCap * sizeof *sbRaw);
    int sbRawCount = 0;

    /* Track ShortName only inside SoundBank, not nested streamed-file records. */
    const char *bank = "";

    for (char *s = (char *)buf; ; ) {
        char *nb = strstr(s, "<SoundBank ");
        char *ne = strstr(s, "<Event ");
        if (!ne) break;                                       /* no events left */
        if (nb && nb < ne) {                                  /* a new bank starts first */
            char *sn = strstr(nb, "<ShortName>");
            char *se = sn ? strstr(sn + 11, "</ShortName>") : NULL;
            if (sn && se && sn < ne) { *se = '\0'; bank = sn + 11; s = se + 1; }
            else s = nb + 11;
            continue;
        }
        s = ne;
        char *nm = strstr(s, "Name=\"");
        char *end = strchr(s, '>');
        if (!nm || (end && nm > end)) { s += 7; continue; }   /* no Name on this element */
        nm += 6;
        char *q = strchr(nm, '"');
        if (!q) break;
        *q = '\0';                                            /* terminate in place */
        s = q + 1;

        if (sbRaw) {                                          /* record the pair before any dedup */
            if (sbRawCount == sbCap) {
                sndbank_t *bigger = (sndbank_t *)realloc(sbRaw, (size_t)(sbCap * 2) * sizeof *bigger);
                if (bigger) { sbRaw = bigger; sbCap *= 2; }
            }
            if (sbRawCount < sbCap) { sbRaw[sbRawCount].name = nm; sbRaw[sbRawCount].bank = bank; sbRawCount++; }
        }

        if (decl && bsearch(&nm, decl, (size_t)dn, sizeof *decl, cmp_ci)) { dup++; continue; }
        if (g_evCount == cap) {
            const char **bigger = (const char **)realloc(g_ev, (size_t)(cap * 2) * sizeof *bigger);
            if (!bigger) break;
            g_ev = bigger; cap *= 2;
        }
        g_ev[g_evCount++] = nm;
    }
    free(decl);

    /* Sort event names case-insensitively and collapse repeated names. */
    int raw = g_evCount;
    if (g_evCount > 1) {
        qsort(g_ev, (size_t)g_evCount, sizeof *g_ev, cmp_ci);
        int w = 1;
        for (int i = 1; i < g_evCount; ++i)
            if (_stricmp(g_ev[i], g_ev[w - 1]) != 0) g_ev[w++] = g_ev[i];
        g_evCount = w;
    }

    /* Collapse the raw (event, bank) pairs to one row per event, preferring a specific bank over
     * the always-loaded base one. Sorting by name groups the repeats; within a group the first
     * non-base bank wins, and a group that is ONLY the base bank keeps it. */
    if (sbRaw && sbRawCount > 0) {
        qsort(sbRaw, (size_t)sbRawCount, sizeof *sbRaw, cmp_sb_name);
        g_sb = sbRaw;
        int w = 0;
        for (int i = 0; i < sbRawCount; ) {
            int j = i;
            const char *best = sbRaw[i].bank;
            while (j < sbRawCount && _stricmp(sbRaw[j].name, sbRaw[i].name) == 0) {
                if (_stricmp(best, SB_BASE_BANK) == 0 && _stricmp(sbRaw[j].bank, SB_BASE_BANK) != 0)
                    best = sbRaw[j].bank;
                j++;
            }
            g_sb[w].name = sbRaw[i].name;
            g_sb[w].bank = best;
            w++;
            i = j;
        }
        g_sbCount = w;
    } else {
        free(sbRaw);
    }

    size_t retainedBytes = imgpreview_compact_wwise_strings();
    imgpreview_shrink_wwise_tables();
    char line[500];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "imgpreview: Wwise manifest: %d distinct event(s) with no decl added to the sound "
        "catalog (%d bank-repeats collapsed, %d already had a decl); %d event(s) mapped to a bank; "
        "%llu source bytes streamed through %llu relevant tag bytes to %llu retained string bytes",
        g_evCount, raw - g_evCount, dup, g_sbCount,
        (unsigned long long)sourceBytes, (unsigned long long)(len + 1u),
        (unsigned long long)retainedBytes);
    backend_log(line);
}

static void imgpreview_parse_wwise_buffer(unsigned char *buf, size_t len)
{
    imgpreview_parse_wwise_buffer_sized(buf, len, len + 1u);
}

#define WWISE_RELEVANT_MAX (16u * 1024u * 1024u)

static int imgpreview_append_wwise(unsigned char **buf, size_t *len, size_t *cap,
                                   const char *value, size_t valueLen)
{
    if (!buf || !len || !cap || !value || valueLen > WWISE_RELEVANT_MAX - *len) return 0;
    size_t need = *len + valueLen + 1u;
    if (need > *cap) {
        size_t grown = *cap ? *cap : 65536u;
        while (grown < need) {
            if (grown > WWISE_RELEVANT_MAX / 2u) { grown = WWISE_RELEVANT_MAX; break; }
            grown *= 2u;
        }
        if (grown < need) return 0;
        unsigned char *bigger = (unsigned char *)realloc(*buf, grown);
        if (!bigger) return 0;
        *buf = bigger;
        *cap = grown;
    }
    memcpy(*buf + *len, value, valueLen);
    *len += valueLen;
    (*buf)[*len] = '\0';
    return 1;
}

static int imgpreview_append_wwise_tag(unsigned char **buf, size_t *len, size_t *cap,
                                       const char *prefix, const char *value, size_t valueLen,
                                       const char *suffix)
{
    return imgpreview_append_wwise(buf, len, cap, prefix, strlen(prefix)) &&
           imgpreview_append_wwise(buf, len, cap, value, valueLen) &&
           imgpreview_append_wwise(buf, len, cap, suffix, strlen(suffix));
}

/* Lazily stream only relevant tags from soundbanksinfo.xml. Failure leaves
 * the decl catalog available.
 */
static void imgpreview_load_wwise_file(void)
{
    static wchar_t p[32768];
    _snwprintf_s(p, sizeof p / sizeof p[0], _TRUNCATE, L"%ls\\sound\\soundbanks\\pc\\soundbanksinfo.xml",
                 g_baseDir);
    FILE *f = _wfsopen(p, L"rb", _SH_DENYNO);
    if (!f) {
        backend_log("imgpreview: no soundbanksinfo.xml; Wwise events unavailable");
        return;
    }
    if (_fseeki64(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long long fileEnd = _ftelli64(f);
    if (fileEnd < 0 || (unsigned long long)fileEnd > (size_t)-1) {
        fclose(f);
        backend_log("imgpreview: soundbanksinfo.xml is too large to read safely");
        return;
    }
    size_t sourceBytes = (size_t)fileEnd;
    if (_fseeki64(f, 0, SEEK_SET) != 0) { fclose(f); return; }

    unsigned char *buf = NULL;
    size_t len = 0, cap = 0;
    char line[4096], bank[256] = {0};
    int inBank = 0, ok = 1;
    while (ok && fgets(line, sizeof line, f)) {
        if (strstr(line, "<SoundBank ")) { inBank = 1; bank[0] = '\0'; }
        if (inBank && !bank[0]) {
            char *start = strstr(line, "<ShortName>");
            char *end = start ? strstr(start + 11, "</ShortName>") : NULL;
            if (start && end && (size_t)(end - (start + 11)) < sizeof bank) {
                size_t n = (size_t)(end - (start + 11));
                memcpy(bank, start + 11, n); bank[n] = '\0';
                ok = imgpreview_append_wwise_tag(&buf, &len, &cap,
                    "<SoundBank ><ShortName>", bank, n, "</ShortName>");
            }
        }
        if (inBank && bank[0]) {
            char *event = strstr(line, "<Event ");
            char *name = event ? strstr(event, "Name=\"") : NULL;
            char *end = name ? strchr(name + 6, '\"') : NULL;
            if (name && end)
                ok = imgpreview_append_wwise_tag(&buf, &len, &cap,
                    "<Event Name=\"", name + 6, (size_t)(end - (name + 6)), "\">");
        }
        if (strstr(line, "</SoundBank>")) { inBank = 0; bank[0] = '\0'; }
    }
    if (ferror(f)) ok = 0;
    fclose(f);
    if (!ok || !buf) {
        free(buf);
        backend_log("imgpreview: the Wwise event list could not be built");
        return;
    }
    imgpreview_parse_wwise_buffer_sized(buf, len, sourceBytes);
}

/* Hides a path-form sound decl when play_<leaf> exists as a Wwise event or visible flat sound decl, so a
 * wrapper and its event are not offered separately. Flat and unmatched path names stay. */
static int imgpreview_hide_wrapped_sounds(void)
{
    /* The sound rows the browser would list right now, sorted for a binary search. */
    const char **snd = (const char **)malloc((size_t)g_recCount * sizeof *snd);
    int sn = 0;
    if (snd) {
        for (int i = 0; i < g_recCount; ++i)
            if (g_rec[i].kind == SH_ASSET_SOUND && !g_rec[i].hidden) snd[sn++] = g_rec[i].name;
        qsort(snd, (size_t)sn, sizeof *snd, cmp_ci);
    }

    int hid = 0;
    for (int i = 0; i < g_recCount; ++i) {
        if (g_rec[i].kind != SH_ASSET_SOUND || g_rec[i].hidden) continue;
        const char *leaf = strrchr(g_rec[i].name, '/');
        if (!leaf) continue;                    /* flat name -- already exact-deduped */
        char want[320];
        _snprintf_s(want, sizeof want, _TRUNCATE, "Play_%s", leaf + 1);
        const char *key = want;                 /* both arrays are sorted case-insensitively */
        int twin = 0;
        if (g_ev && g_evCount > 0 && bsearch(&key, g_ev, (size_t)g_evCount, sizeof *g_ev, cmp_ci))
            twin = 1;                           /* twin is a Wwise event */
        else if (snd && sn > 0 && bsearch(&key, snd, (size_t)sn, sizeof *snd, cmp_ci))
            twin = 1;                           /* twin is a flat `play_*` decl */
        if (twin) { g_rec[i].hidden = 1; hid++; }
    }
    free(snd);
    return hid;
}

/* Sound-only augmentation is deliberately separate from the base resource index. Opening Images,
 * Models, or any other unrelated category must not read or retain Wwise metadata. */
static void imgpreview_load_sound_catalog(void)
{
    if (g_soundLoaded) return;
    g_soundLoaded = 1;
    ULONGLONG started = GetTickCount64();
    imgpreview_load_wwise_file();

    int wrapped = imgpreview_hide_wrapped_sounds();
    char line[220];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "imgpreview: sound catalog ready in %llu ms; "
        "%d wrapper sound decl(s) hidden behind a Play_ event",
        (unsigned long long)(GetTickCount64() - started), wrapped);
    backend_log(line);
}

/* Retain references to process-lifetime VMTR names for atlas-only materials. */
static void imgpreview_load_vmtr(void)
{
    if (g_vmtrLoaded) return;
    g_vmtrLoaded = 1;
    ULONGLONG started = GetTickCount64();

    const char **decl = (const char **)malloc((size_t)g_recCount * sizeof *decl);
    int dn = 0;
    if (decl) {
        for (int i = 0; i < g_recCount; ++i)
            if (g_rec[i].kind == SH_ASSET_MATERIAL && !g_rec[i].hidden) decl[dn++] = g_rec[i].name;
        qsort(decl, (size_t)dn, sizeof *decl, cmp_ci);
    }

    int cap = 1024, dup = 0;
    g_vt = (const char **)malloc((size_t)cap * sizeof *g_vt);
    if (!g_vt) { free(decl); return; }

    for (int i = 0; ; ++i) {
        const char *nm = sh_megapreview_name_at(i);
        if (!nm) break;
        if (decl && bsearch(&nm, decl, (size_t)dn, sizeof *decl, cmp_ci)) { dup++; continue; }
        if (g_vtCount == cap) {
            const char **bigger = (const char **)realloc(g_vt, (size_t)(cap * 2) * sizeof *bigger);
            if (!bigger) break;
            g_vt = bigger; cap *= 2;
        }
        g_vt[g_vtCount++] = nm;
    }
    free(decl);

    /* The atlas lists a name once per shard it appears in, so collapse adjacent equals after
     * sorting -- same reason the Wwise manifest needs it. */
    int raw = g_vtCount;
    if (g_vtCount > 1) {
        qsort(g_vt, (size_t)g_vtCount, sizeof *g_vt, cmp_ci);
        int w = 1;
        for (int i = 1; i < g_vtCount; ++i)
            if (_stricmp(g_vt[i], g_vt[w - 1]) != 0) g_vt[w++] = g_vt[i];
        g_vtCount = w;
    }
    g_vt = (const char **)imgpreview_shrink_array(g_vt, (size_t)g_vtCount, sizeof *g_vt);

    char line[280];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "imgpreview: .vmtr atlas: %d distinct decl-less material(s) added to the material "
        "catalog (%d shard-repeats collapsed, %d already had a decl) in %llu ms",
        g_vtCount, raw - g_vtCount, dup,
        (unsigned long long)(GetTickCount64() - started));
    backend_log(line);
}

static const rec_t *find_rec(const char *name, int kind);

static int imgpreview_load(void)
{
    if (g_loaded) return g_loaded > 0;
    g_loaded = -1;
    ULONGLONG started = GetTickCount64();
    const wchar_t *game = sh_host_dir();
    if (!game || !game[0]) return 0;
    _snwprintf_s(g_baseDir, sizeof g_baseDir / sizeof g_baseDir[0], _TRUNCATE, L"%ls\\base", game);

    int a = imgpreview_load_box(0, L"snap_gameresources");
    int b = imgpreview_load_box(1, L"gameresources");
    size_t indexBytes = g_box[0].idxLen + g_box[1].idxLen;
    size_t releasedIndexBytes = imgpreview_compact_names();
    size_t retainedIndexBytes =
        (releasedIndexBytes == indexBytes) ? g_namePoolBytes : indexBytes;
    const char *indexMode = (releasedIndexBytes == indexBytes) ? "compacted" : "raw retained";

    /* Promote the SnapMap palette's module bmodels (.../palettes/mega_blessed/) into Modules. */
    int modules = 0;
    for (int i = 0; i < g_recCount; ++i)
        if (g_rec[i].box == 0 && g_rec[i].kind == SH_ASSET_BMODEL &&
            strstr(g_rec[i].name, "/palettes/mega_blessed/")) {
            g_rec[i].kind = SH_ASSET_MODULE;
            modules++;
        }

    /* Add light-material decls while retaining them in Materials. Atlas-only
     * images cannot resolve through lightMaterial.
     */
    int lights = 0;
    for (int i = 0, n0 = g_recCount; i < n0; ++i) {
        if (g_rec[i].kind != SH_ASSET_MATERIAL) continue;
        /* Accept both light-material prefixes. */
        if (_strnicmp(g_rec[i].name, "lights/", 7) != 0 &&
            _strnicmp(g_rec[i].name, "lights_blended/", 15) != 0)
            continue;
        if ((g_recCount & 1023) == 0) {
            rec_t *bigger = (rec_t *)realloc(g_rec, (size_t)(g_recCount + 1024) * sizeof *bigger);
            if (!bigger) break;
            g_rec = bigger;
        }
        g_rec[g_recCount] = g_rec[i];
        g_rec[g_recCount].kind = SH_ASSET_LIGHT;
        g_recCount++;
        lights++;
    }

    /* For duplicate records in one box, keep the earliest index entry. */
    int boxdup = 0;
    {
        int *ord = (int *)malloc((size_t)g_recCount * sizeof *ord);
        if (ord) {
            for (int i = 0; i < g_recCount; ++i) ord[i] = i;
            g_sortRec = g_rec;
            qsort(ord, (size_t)g_recCount, sizeof *ord, cmp_rec_kind_name);
            for (int i = 1; i < g_recCount; ++i) {
                const rec_t *a = &g_rec[ord[i - 1]], *b = &g_rec[ord[i]];
                if (a->kind != b->kind || a->box != b->box) continue;
                if (_stricmp(a->name, b->name) != 0) continue;
                /* Sorted by (kind, box, name, ORIGINAL INDEX), so ord[i] is always the later
                 * record of the pair and the first one indexed is the one left standing. */
                if (!g_rec[ord[i]].hidden) { g_rec[ord[i]].hidden = 1; boxdup++; }
            }
            free(ord);
        }
    }

    /* Cross-box deduplication across all kinds: SnapMap (box 0) wins duplicate names;
     * Campaign-exclusive (box 1) records stay visible with box=1 so the Asset Browser can
     * tag and filter them by source ("snapmap" vs "campaign"). */
    int *snapOrd = g_recCount ? (int *)malloc((size_t)g_recCount * sizeof *snapOrd) : NULL;
    int snapCount = 0;
    if (snapOrd) {
        for (int i = 0; i < g_recCount; ++i)
            if (g_rec[i].box == 0 && !g_rec[i].hidden)
                snapOrd[snapCount++] = i;
        g_sortRec = g_rec;
        qsort(snapOrd, (size_t)snapCount, sizeof *snapOrd, cmp_rec_lookup);
    }

    int dup = 0, extra = 0;
    for (int i = 0; i < g_recCount; ++i) {
        if (g_rec[i].box == 0 || g_rec[i].hidden) continue;
        if (g_rec[i].kind == SH_IMGPREVIEW_BASEMODEL_KIND) { g_rec[i].hidden = 1; continue; }

        int twin = 0;
        if (snapOrd && snapCount > 0) {
            int lo = 0, hi = snapCount;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                const rec_t *m = &g_rec[snapOrd[mid]];
                int c = (int)m->kind - (int)g_rec[i].kind;
                if (!c) c = _stricmp(m->name, g_rec[i].name);
                if (c < 0) lo = mid + 1;
                else hi = mid;
            }
            if (lo < snapCount) {
                const rec_t *m = &g_rec[snapOrd[lo]];
                if (m->kind == g_rec[i].kind && _stricmp(m->name, g_rec[i].name) == 0) twin = 1;
            }
        } else if (!snapOrd) {
            for (int j = 0; j < g_recCount && !twin; ++j)
                if (g_rec[j].box == 0 && g_rec[j].kind == g_rec[i].kind &&
                    !g_rec[j].hidden && _stricmp(g_rec[j].name, g_rec[i].name) == 0)
                    twin = 1;
        }
        if (twin) { g_rec[i].hidden = 1; dup++; }
        else extra++;
    }
    free(snapOrd);

    /* Brush models: everything under maps/modules/ that is not a palette module is a module's own
     * internal piece (flight and Umbra volumes, AAS obstacles, wall and hazard pieces: 9,720 SnapMap rows on
     * 13954591, none in Campaign). The module itself is the placeable unit, so these leave the listing; they
     * stay readable by name for the module reader. */
    int pieces = 0;
    for (int i = 0; i < g_recCount; ++i)
        if (g_rec[i].kind == SH_ASSET_BMODEL && !g_rec[i].hidden &&
            _strnicmp(g_rec[i].name, "maps/modules/", 13) == 0) {
            g_rec[i].hidden = 1;
            pieces++;
        }

    g_rec = (rec_t *)imgpreview_shrink_array(g_rec, (size_t)g_recCount, sizeof *g_rec);
    imgpreview_index_names();

    /* A light atlas image whose name is also a light material is that material's projection, already
     * listed; one with no material is listed under Lights by itself. Likewise a particle mesh that shares a
     * model row's name is that model. Hidden rows remain readable by their own kind. */
    int atlasOnly = 0, meshOnly = 0;
    for (int i = 0; i < g_recCount; ++i) {
        if (g_rec[i].hidden) continue;
        if (g_rec[i].kind == SH_ASSET_LIGHTATLAS) {
            if (find_rec(g_rec[i].name, SH_ASSET_LIGHT)) g_rec[i].hidden = 1;
            else atlasOnly++;
        } else if (g_rec[i].kind == SH_ASSET_PARTMESH) {
            if (find_rec(g_rec[i].name, SH_ASSET_MODEL)) g_rec[i].hidden = 1;
            else meshOnly++;
        }
    }

    char line[800];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "imgpreview: indexed %d records (snap=%s game=%s); %d SnapMap modules; "
        "%d module piece(s) left out of Brush models; "
        "%d light material(s) also listed under Lights with %d atlas-only light image(s); "
        "%d particle mesh(es) listed under Models; "
        "%d record(s) collapsed as a repeat of a name in the same box; "
        "index metadata %llu raw bytes -> %llu retained bytes (%s); "
        "campaign-exclusive records offered: %d (%d duplicates of SnapMap records dropped); "
        "optional sound and .vmtr catalogs remain unloaded; base catalog ready in %llu ms",
        g_recCount, a ? (g_box[0].pindex ? "pindex+patch" : "index") : "MISSING",
        b ? (g_box[1].pindex ? "pindex+patch" : "index") : "missing",
        modules, pieces, lights, atlasOnly, meshOnly, boxdup,
        (unsigned long long)indexBytes, (unsigned long long)retainedIndexBytes, indexMode,
        extra, dup, (unsigned long long)(GetTickCount64() - started));
    backend_log(line);
    g_loaded = (g_recCount > 0) ? 1 : -1;
    return g_loaded > 0;
}

/* Videos are loose files, not archive rows: every .bik/.bk2 under base/video, listed once on first use. Bounded in
 * depth and count so a damaged or unexpected tree cannot stall the catalog. */
#define VIDEO_MAX_DEPTH 8
#define VIDEO_MAX_FILES 20000

static void imgpreview_video_add(const char *name)
{
    if (g_videoCount >= VIDEO_MAX_FILES) return;
    if ((g_videoCount & 255) == 0) {
        char **bigger = (char **)realloc(g_video, (size_t)(g_videoCount + 256) * sizeof *bigger);
        if (!bigger) return;
        g_video = bigger;
    }
    size_t n = strlen(name) + 1u;
    char *copy = (char *)malloc(n);
    if (!copy) return;
    memcpy(copy, name, n);
    g_video[g_videoCount++] = copy;
}

/* dir: absolute directory; rel: its catalog name ("video" or "video/sub"), ASCII or UTF-8. */
static void imgpreview_video_scan(const wchar_t *dir, const char *rel, int depth)
{
    wchar_t pattern[1024];
    if (_snwprintf_s(pattern, sizeof pattern / sizeof pattern[0], _TRUNCATE, L"%ls\\*", dir) < 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2])))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char leaf[512], name[1024];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, leaf, (int)sizeof leaf, NULL, NULL)) continue;
        if (_snprintf_s(name, sizeof name, _TRUNCATE, "%s/%s", rel, leaf) < 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            wchar_t sub[1024];
            if (depth < VIDEO_MAX_DEPTH &&
                _snwprintf_s(sub, sizeof sub / sizeof sub[0], _TRUNCATE, L"%ls\\%ls", dir, fd.cFileName) >= 0)
                imgpreview_video_scan(sub, name, depth + 1);
            continue;
        }
        size_t n = strlen(name);
        if (n > 4 && (_stricmp(name + n - 4, ".bik") == 0 || _stricmp(name + n - 4, ".bk2") == 0))
            imgpreview_video_add(name);
    } while (g_videoCount < VIDEO_MAX_FILES && FindNextFileW(h, &fd));
    FindClose(h);
}

static void imgpreview_load_videos(void)
{
    if (g_videoLoaded) return;
    g_videoLoaded = 1;
    wchar_t dir[1024];
    if (_snwprintf_s(dir, sizeof dir / sizeof dir[0], _TRUNCATE, L"%ls\\video", g_baseDir) < 0) return;
    imgpreview_video_scan(dir, "video", 0);
    if (g_videoCount > 1) qsort(g_video, (size_t)g_videoCount, sizeof *g_video, cmp_ci);
    char line[160];
    _snprintf_s(line, sizeof line, _TRUNCATE, "imgpreview: %d loose video file(s) listed", g_videoCount);
    backend_log(line);
}

static const char *imgpreview_find_video(const char *name)
{
    if (!g_video || !g_videoCount) return NULL;
    const char *const *hit = (const char *const *)bsearch(&name, g_video, (size_t)g_videoCount,
                                                           sizeof *g_video, cmp_ci);
    return hit ? *hit : NULL;
}

static void imgpreview_prepare_list_kind(int kind)
{
    if (kind == SH_ASSET_SOUND || kind == SH_ASSET_SNDBANK) {
        imgpreview_load_sound_catalog();
    } else if (kind == SH_ASSET_MATERIAL || kind == SH_ASSET_VTONLY) {
        imgpreview_load_vmtr();
    } else if (kind == SH_ASSET_VIDEO) {
        imgpreview_load_videos();
    }
}

/* (kind, name) against a record, case-folded like every name comparison here. */
static int rec_key_cmp(int kind, const char *name, size_t n, const rec_t *r)
{
    if (kind != r->kind) return kind - (int)r->kind;
    return n ? _strnicmp(name, r->name, n) : _stricmp(name, r->name);
}

/* The first position in g_byName whose record is not below (kind, name); with n > 0 only the
 * first n characters of the record's name take part, which finds a prefix range. */
static int rec_lower_bound(int kind, const char *name, size_t n)
{
    int lo = 0, hi = g_recCount;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (rec_key_cmp(kind, name, n, &g_rec[g_byName[mid]]) > 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* The earliest-indexed record of this kind and name. */
static const rec_t *find_rec(const char *name, int kind)
{
    if (!g_byName) return NULL;
    int at = rec_lower_bound(kind, name, 0);
    if (at < g_recCount && rec_key_cmp(kind, name, 0, &g_rec[g_byName[at]]) == 0)
        return &g_rec[g_byName[at]];
    return NULL;
}

/* The earliest-indexed record of this kind and name in one box (box < 0: any box). Hidden rows count:
 * a Campaign row hidden behind a same-named SnapMap row is still the Campaign record. */
static const rec_t *find_rec_box(const char *name, int kind, int box)
{
    if (!g_byName) return NULL;
    for (int at = rec_lower_bound(kind, name, 0); at < g_recCount; ++at) {
        const rec_t *r = &g_rec[g_byName[at]];
        if (rec_key_cmp(kind, name, 0, r) != 0) break;
        if (box < 0 || r->box == box) return r;
    }
    return NULL;
}

/* Validate names against this catalog before native lookup. */
int sh_imgpreview_has(int kind, const char *name)
{
    if (!name || !name[0]) return 0;
    AcquireSRWLockExclusive(&g_lock);
    int ok = 0;
    if (imgpreview_load()) {
        if (kind == SH_ASSET_SOUND) imgpreview_load_sound_catalog();
        ok = find_rec(name, kind) != NULL;
        /* Admits Wwise event-only names with no sound decl (g_ev is sorted case-insensitively). The native
         * find-or-create makes their wrappers, and its missing-resource error obeys resource_errorInGame (2 is fatal). */
        if (!ok && kind == SH_ASSET_SOUND && g_ev && g_evCount > 0)
            ok = bsearch(&name, g_ev, (size_t)g_evCount, sizeof *g_ev, cmp_ci) != NULL;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* Images carry sampler-variant suffixes (`$nearest`, `$bc7`, `$borderclamp$alpha`), and transsortatlas
 * rows omit a trailing `.tga`, so an exact miss falls back to variant suffixes and then without `.tga`. */
static const rec_t *find_image_base(const char *name)
{
    const rec_t *r = find_rec(name, SH_ASSET_IMAGE);
    if (r) return r;
    size_t n = strlen(name);
    if (!n || !g_byName) return NULL;
    /* Every name starting with `name` sits in one sorted run; the earliest-indexed variant wins. */
    const rec_t *best = NULL;
    for (int at = rec_lower_bound(SH_ASSET_IMAGE, name, n); at < g_recCount; ++at) {
        const rec_t *c = &g_rec[g_byName[at]];
        if (rec_key_cmp(SH_ASSET_IMAGE, name, n, c) != 0) break;
        if (c->name[n] == '$' && (!best || c < best)) best = c;
    }
    return best;
}

static const rec_t *find_image(const char *name)
{
    const rec_t *r = find_image_base(name);
    if (r) return r;
    size_t n = strlen(name);
    if (n > 4 && n < 256 && _stricmp(name + n - 4, ".tga") == 0) {
        char alt[256];
        memcpy(alt, name, n - 4);
        alt[n - 4] = '\0';
        return find_image_base(alt);
    }
    return NULL;
}

/* Read a record's payload, inflating if needed. Caller frees. */
static unsigned char *read_payload(const rec_t *r, size_t *out_len)
{
    HANDLE h = r->patch ? g_box[r->box].patch : g_box[r->box].res;
    if (!h || !r->usz) return NULL;
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)r->roff;
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) return NULL;
    unsigned char *raw = (unsigned char *)malloc(r->csz);
    DWORD got = 0;
    if (!raw || !ReadFile(h, raw, r->csz, &got, NULL) || got != r->csz) { free(raw); return NULL; }
    if (r->csz == r->usz) { *out_len = r->usz; return raw; }
    unsigned char *out = (unsigned char *)malloc(r->usz);
    if (!out) { free(raw); return NULL; }
    size_t n = sh_inflate_raw(raw, r->csz, out, r->usz);
    free(raw);
    *out_len = n;
    return out;
}

int sh_imgpreview_read_payload(int kind, const char *name, size_t max_bytes,
                               unsigned char **out_bytes, size_t *out_len)
{
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    if (!out_bytes || !out_len || !name || !name[0] || max_bytes == 0) return 0;

    AcquireSRWLockExclusive(&g_lock);
    int ok = 0;
    if (imgpreview_load()) {
        const rec_t *r = find_rec(name, kind);
        if (r && r->usz > 0 && (size_t)r->usz <= max_bytes) {
            size_t n = 0;
            unsigned char *body = read_payload(r, &n);
            if (body && n == (size_t)r->usz && n <= max_bytes) {
                *out_bytes = body;
                *out_len = n;
                ok = 1;
            } else {
                free(body);
            }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* Find a field ending in map, skip underscore-prefixed engine built-ins, and
 * prefer albedo-like names over normal or specular maps.
 */
static const char *PREF[] = { "texturemap","transmap","transsortmap","transatlasmap",
                              "virtualtransmap","basecolormap","albedomap","diffusemap",
                              "colormap","sparediffusemap", NULL };

static int decl_find_image(const char *txt, size_t len, char *out, size_t cap)
{
    char best[256] = {0}; int bestRank = 9999;
    size_t i = 0;
    while (i < len) {
        while (i < len && (txt[i]=='\n' || txt[i]=='\r' || txt[i]==' ' || txt[i]=='\t')) ++i;
        size_t ks = i;
        while (i < len && (txt[i]>='a'&&txt[i]<='z')) ++i;
        size_t ke = i;
        if (ke > ks && ke - ks >= 4 && memcmp(txt + ke - 3, "map", 3) == 0) {
            while (i < len && (txt[i]==' ' || txt[i]=='\t')) ++i;
            size_t vs = i;
            if (i < len && txt[i]=='"') {
                /* A quoted value can carry sampler words before the image: "borderClamp uncompressed
                 * lights/biground1" names lights/biground1, its last whitespace-separated token. */
                ++vs; ++i;
                while (i < len && txt[i] != '"' && txt[i] != '\n') ++i;
                size_t ve = i;
                while (ve > vs && (txt[ve-1] == ' ' || txt[ve-1] == '\t')) --ve;
                size_t ts = ve;
                while (ts > vs && txt[ts-1] != ' ' && txt[ts-1] != '\t') --ts;
                vs = ts;
                i = ve;   /* the value ends here; the rest of the line is skipped below */
            }
            else while (i < len && txt[i] != '\n' && txt[i] != '\r' && txt[i] != ' ' && txt[i] != '\t') ++i;
            size_t vlen = i - vs;
            if (vlen && vlen < 250 && txt[vs] != '_' && txt[vs] != '{') {
                char key[64]; size_t klen = ke - ks; if (klen > 63) klen = 63;
                memcpy(key, txt + ks, klen); key[klen] = 0;
                int rank = 500;
                for (int p = 0; PREF[p]; ++p) if (strcmp(key, PREF[p]) == 0) { rank = p; break; }
                if (rank < bestRank) {
                    bestRank = rank;
                    size_t c = vlen < sizeof best - 1 ? vlen : sizeof best - 1;
                    memcpy(best, txt + vs, c); best[c] = 0;
                }
            }
        }
        while (i < len && txt[i] != '\n') ++i;
    }
    if (!best[0]) return 0;
    strncpy_s(out, cap, best, _TRUNCATE);
    return 1;
}

static void downscale(const unsigned char *src, unsigned sw, unsigned sh, unsigned pitch,
                      unsigned char *dst, unsigned dw, unsigned dh)
{
    for (unsigned y = 0; y < dh; ++y) {
        unsigned y0 = y * sh / dh, y1 = (y + 1) * sh / dh; if (y1 <= y0) y1 = y0 + 1;
        for (unsigned x = 0; x < dw; ++x) {
            unsigned x0 = x * sw / dw, x1 = (x + 1) * sw / dw; if (x1 <= x0) x1 = x0 + 1;
            unsigned acc[4] = {0,0,0,0}, n = 0;
            for (unsigned yy = y0; yy < y1; ++yy)
                for (unsigned xx = x0; xx < x1; ++xx) {
                    const unsigned char *s = src + ((size_t)yy * pitch + xx) * 4;
                    acc[0]+=s[0]; acc[1]+=s[1]; acc[2]+=s[2]; acc[3]+=s[3]; ++n;
                }
            unsigned char *d = dst + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 4; ++c) d[c] = (unsigned char)(acc[c] / (n ? n : 1));
        }
    }
}

/* A .bimage holds one record per mip and face, level-major (a cube map lists its six faces of
 * level 0, then of level 1): BE u32 level, BE u32 face, BE u32 width, BE u32 height, BE u32 size,
 * then the data. The first record is at +0x2A. */
#define BIM_MIP0     0x2Au
#define BIM_MIP_HEAD 0x14u
typedef struct { unsigned level, face, w, h, size; size_t data; } bim_mip;

static int bim_read_mip(const unsigned char *bim, size_t blen, size_t at, bim_mip *m)
{
    if (at > blen || blen - at < BIM_MIP_HEAD) return 0;
    m->level = be32(bim + at);
    m->face = be32(bim + at + 4);
    m->w = be32(bim + at + 8);
    m->h = be32(bim + at + 0x0C);
    m->size = be32(bim + at + 0x10);
    m->data = at + BIM_MIP_HEAD;
    return m->w && m->h && m->w <= 16384 && m->h <= 16384 && m->size <= blen - m->data;
}

/* Face 0 of the smallest mip still at least `target` on its longer side, so a large image is not
 * decoded at full size. The walk follows face-0 records that are each the next level of the last. */
static int bim_pick_mip_target(const unsigned char *bim, size_t blen, unsigned target, bim_mip *out)
{
    bim_mip m, next;
    if (!bim_read_mip(bim, blen, BIM_MIP0, &m) || m.level != 0 || m.face != 0) return 0;
    size_t at = m.data + m.size;
    while ((m.w > target || m.h > target) && bim_read_mip(bim, blen, at, &next)) {
        at = next.data + next.size;
        if (next.face != 0) continue;
        unsigned w = m.w > 1 ? m.w / 2 : 1, h = m.h > 1 ? m.h / 2 : 1;
        if (next.level != m.level + 1 || next.w != w || next.h != h ||
            (w < target && h < target))
            break;
        m = next;
    }
    *out = m;
    return 1;
}

static int bim_pick_mip(const unsigned char *bim, size_t blen, bim_mip *out)
{
    return bim_pick_mip_target(bim, blen, MAX_PREVIEW, out);
}

static int bim_is_cube(const unsigned char *bim, size_t blen)
{
    bim_mip m0, m1;
    if (!bim_read_mip(bim, blen, BIM_MIP0, &m0) || m0.level != 0 || m0.face != 0) return 0;
    return bim_read_mip(bim, blen, m0.data + m0.size, &m1) && m1.level == 0 && m1.face == 1;
}

static int bim_collect_cube_faces(const unsigned char *bim, size_t blen, unsigned level,
                                  unsigned w, unsigned h, bim_mip faces[6])
{
    unsigned mask = 0;
    bim_mip m;
    size_t at = BIM_MIP0;
    while (bim_read_mip(bim, blen, at, &m)) {
        at = m.data + m.size;
        if (m.level == level && m.face < 6u && m.w == w && m.h == h) {
            faces[m.face] = m;
            mask |= (1u << m.face);
            if (mask == 0x3Fu) return 1;
        }
    }
    return mask == 0x3Fu;
}

/* Plain reasons for an asset with no picture, as the Assets tab shows them. */
#define WHY_NO_RECORD   "This asset is not in the game's files."
#define WHY_NO_IMAGE    "This material has no image to preview."
#define WHY_NOT_IMAGE   "This asset's image could not be read."
#define WHY_FORMAT      "This image uses a format the preview cannot show."
#define WHY_MEMORY      "There was not enough memory to preview this asset."

static int imgpreview_produce_kind(const char *name, unsigned long generation, int direct_image,
                                   const char **why)
{
    ULONGLONG started = GetTickCount64();
    int ok = SH_PREVIEW_FAILED;
    const char *reason = WHY_NO_RECORD;
    unsigned char *decl = NULL, *bim = NULL, *rgba = NULL, *cross = NULL, *thumb = NULL;
    char img[256];
    const char *image_name = name;
    size_t blen = 0;

    /* The catalog and its file handles are shared, so finding and reading the payload holds the
     * lock; decoding works on this call's own copy and does not, so a sound check on the main
     * thread never waits on a decode. */
    AcquireSRWLockExclusive(&g_lock);
    if (imgpreview_load()) {
        const rec_t *ir = NULL;
        const rec_t *mr = direct_image ? NULL : find_rec(name, SH_ASSET_MATERIAL);
        if (mr) {
            size_t dlen = 0;
            decl = read_payload(mr, &dlen);
            if (!decl || !dlen) reason = WHY_NO_RECORD;
            else if (!decl_find_image((const char *)decl, dlen, img, sizeof img)) reason = WHY_NO_IMAGE;
            else if (!(ir = find_image(img)) && !(ir = find_rec(img, SH_ASSET_LIGHTATLAS))) reason = WHY_NO_IMAGE;
            else image_name = img;
        } else {
            ir = find_image(name);
            /* An atlas-only light (listed under Lights with no material) previews its atlas image. */
            if (!ir && !direct_image) ir = find_rec(name, SH_ASSET_LIGHTATLAS);
            if (ir) image_name = ir->name;
        }
        if (ir) {
            bim = read_payload(ir, &blen);
            if (!bim) reason = WHY_NOT_IMAGE;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);

    __try {
        if (!bim) __leave;
        bim_mip mip;
        int is_cube = (blen >= 0x40 && memcmp(bim + 4, "\x07MIB", 4) == 0) ? bim_is_cube(bim, blen) : 0;
        if (blen < 0x40 || memcmp(bim + 4, "\x07MIB", 4) != 0 ||
            !bim_pick_mip_target(bim, blen, is_cube ? (MAX_PREVIEW / 4u) : MAX_PREVIEW, &mip)) {
            reason = WHY_NOT_IMAGE; __leave;
        }
        unsigned fmt = le32(bim + 0x20), w = mip.w, h = mip.h;

        size_t need = bcn_rgba_size(w, h);
        rgba = need ? (unsigned char *)malloc(need) : NULL;
        if (!rgba) { reason = WHY_MEMORY; __leave; }

        unsigned pw = BCN_PAD(w);
        const unsigned char *src_px = rgba;
        unsigned sw = w, sh = h, spitch = pw;
        bim_mip cfaces[6];
        if (is_cube && bim_collect_cube_faces(bim, blen, mip.level, w, h, cfaces)) {
            /* Horizontal cross (4*w x 3*h): +Y top (col 1, row 0), -X/+Z/+X/-Z middle row, -Y bottom. */
            static const unsigned cell[6][2] = { {2, 1}, {0, 1}, {1, 0}, {1, 2}, {1, 1}, {3, 1} };
            unsigned cw = w * 4u, ch = h * 3u;
            cross = (unsigned char *)calloc((size_t)cw * ch, 4u);
            if (!cross) { reason = WHY_MEMORY; __leave; }
            for (unsigned f = 0; f < 6u; ++f) {
                if (!bcn_decode(fmt, bim + cfaces[f].data, cfaces[f].size, w, h, rgba)) {
                    char l[300]; _snprintf_s(l, sizeof l, _TRUNCATE,
                        "imgpreview: '%s' uses format code %u, which the preview does not decode", name, fmt);
                    backend_log(l);
                    reason = WHY_FORMAT; __leave;
                }
                unsigned ox = cell[f][0] * w, oy = cell[f][1] * h;
                for (unsigned row = 0; row < h; ++row)
                    memcpy(cross + ((size_t)(oy + row) * cw + ox) * 4u,
                           rgba + (size_t)row * pw * 4u, (size_t)w * 4u);
            }
            src_px = cross; sw = cw; sh = ch; spitch = cw;
        } else {
            if (!bcn_decode(fmt, bim + mip.data, mip.size, w, h, rgba)) {
                char l[300]; _snprintf_s(l,sizeof l,_TRUNCATE,
                    "imgpreview: '%s' uses format code %u, which the preview does not decode", name, fmt);
                backend_log(l);
                reason = WHY_FORMAT; __leave;
            }
        }

        unsigned dw = sw, dh = sh;
        if (dw > MAX_PREVIEW || dh > MAX_PREVIEW) {
            if (dw >= dh) { dh = dh * MAX_PREVIEW / dw; dw = MAX_PREVIEW; }
            else          { dw = dw * MAX_PREVIEW / dh; dh = MAX_PREVIEW; }
            if (!dw) dw = 1; if (!dh) dh = 1;
        }
        thumb = (unsigned char *)malloc((size_t)dw * dh * 4);
        if (!thumb) { reason = WHY_MEMORY; __leave; }
        downscale(src_px, sw, sh, spitch, thumb, dw, dh);

        ok = sh_preview_publish(generation, thumb, dw, dh);
        if (ok == SH_PREVIEW_FAILED) reason = WHY_MEMORY;
        if (ok != SH_PREVIEW_PUBLISHED) __leave;
        char l[400];
        _snprintf_s(l, sizeof l, _TRUNCATE,
            "imgpreview: '%s' -> image '%s' %ux%u fmt=%u -> %ux%u preview in %llu ms",
            name, image_name, sw, sh, fmt, dw, dh,
            (unsigned long long)(GetTickCount64() - started));
        backend_log(l);
    } __finally {
        free(decl); free(bim); free(rgba); free(cross); free(thumb);
    }
    if (ok == SH_PREVIEW_FAILED) {
        char l[400];
        _snprintf_s(l, sizeof l, _TRUNCATE, "imgpreview: no preview for '%s': %s", name, reason);
        backend_log(l);
    }
    if (why) *why = ok == SH_PREVIEW_FAILED ? reason : NULL;
    return ok;
}

int sh_imgpreview_produce(const char *name, unsigned long generation, const char **why)
{
    return imgpreview_produce_kind(name, generation, 0, why);
}

int sh_imgpreview_produce_image(const char *name, unsigned long generation, const char **why)
{
    return imgpreview_produce_kind(name, generation, 1, why);
}

/* The listing being built: owned interface text that grows to hold every name. */
typedef struct {
    char *out; size_t cap, used;
    int failed;
} list_page;

static void list_emit(list_page *p, const char *name, const char *bank)
{
    if (p->failed) return;
    size_t n = strlen(name), m = bank ? strlen(bank) + 1u : 0u;
    if (p->used + n + m + 2 > p->cap) {   /* room for '\n' and NUL */
        size_t cap = p->cap ? p->cap : 64u * 1024u;
        char *grown;
        while (p->used + n + m + 2 > cap) cap *= 2;
        grown = p->out ? (char *)HeapReAlloc(GetProcessHeap(), 0, p->out, cap)
                       : (char *)HeapAlloc(GetProcessHeap(), 0, cap);
        if (!grown) { p->failed = 1; return; }
        p->out = grown;
        p->cap = cap;
    }
    memcpy(p->out + p->used, name, n); p->used += n;
    if (bank) { p->out[p->used++] = '|'; memcpy(p->out + p->used, bank, m - 1); p->used += m - 1; }
    p->out[p->used++] = '\n';
}

char *sh_imgpreview_list(int kind)
{
    int flags = kind & ~SH_ASSET_KIND_MASK;
    int base_kind = kind & SH_ASSET_KIND_MASK;
    int want_snap, want_camp;
    /* Validate the public SH_ASSET_* range and optional source-filter flags. */
    if (base_kind < 0 || base_kind >= SH_ASSET_COUNT) return NULL;
    if ((flags & ~(SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN)) != 0) return NULL;
    want_snap = (flags == 0) || ((flags & SH_ASSET_FLAG_SNAPMAP) != 0);
    want_camp = (flags == 0) || ((flags & SH_ASSET_FLAG_CAMPAIGN) != 0);

    AcquireSRWLockExclusive(&g_lock);
    list_page p = { NULL, 0, 0, 0 };
    int loaded = imgpreview_load();
    if (loaded) {
        imgpreview_prepare_list_kind(base_kind);
        /* `hidden` is decided once at load: duplicate names across boxes yield to SnapMap (box 0).
         * Campaign-exclusive records keep box == 1 and can be queried independently via
         * SH_ASSET_FLAG_CAMPAIGN. See imgpreview_load. */
        /* Lights also list atlas-only light images and Models particle meshes; their qualifier kinds
         * list the same rows alone, so the browser can tell them apart. */
        int also = base_kind == SH_ASSET_LIGHT ? SH_ASSET_LIGHTATLAS :
                   base_kind == SH_ASSET_MODEL ? SH_ASSET_PARTMESH : -1;
        for (int i = 0; i < g_recCount; ++i) {
            if ((g_rec[i].kind != base_kind && g_rec[i].kind != also) || g_rec[i].hidden) continue;
            if (g_rec[i].box == 0 && !want_snap) continue;
            if (g_rec[i].box == 1 && !want_camp) continue;
            list_emit(&p, g_rec[i].name, NULL);
        }
        if (base_kind == SH_ASSET_SOUND && want_snap)
            for (int e = 0; e < g_evCount; ++e) list_emit(&p, g_ev[e], NULL);
        /* Publish event|bank lines on a separate pseudo-kind. The sound-name list is applied
         * verbatim and must contain only names. */
        if (base_kind == SH_ASSET_SNDBANK && want_snap)
            for (int b = 0; b < g_sbCount; ++b) list_emit(&p, g_sb[b].name, g_sb[b].bank);
        /* Atlas-only materials remain selectable through their VMTR rectangle. */
        if ((base_kind == SH_ASSET_MATERIAL || base_kind == SH_ASSET_VTONLY) && want_snap)
            for (int v = 0; v < g_vtCount; ++v) list_emit(&p, g_vt[v], NULL);
        /* Loose videos belong to neither container; they are offered once, with SnapMap's names. */
        if (base_kind == SH_ASSET_VIDEO && want_snap)
            for (int v = 0; v < g_videoCount; ++v) list_emit(&p, g_video[v], NULL);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!loaded || p.failed) {
        if (p.out) HeapFree(GetProcessHeap(), 0, p.out);
        return NULL;
    }
    if (!p.out) return sh_iface_text("");
    p.out[p.used] = '\0';
    return p.out;
}

/* The row a listed (kind, source, name) stands for. Pseudo kinds read their base kind; Lights and Models
 * fall back to their qualifier rows; Images accept a sampler-variant suffix. A source flag picks that box
 * when it has the row. */
static const rec_t *imgpreview_resolve(int kind, const char *name)
{
    int flags = kind & ~SH_ASSET_KIND_MASK, base = kind & SH_ASSET_KIND_MASK;
    int box = (flags & SH_ASSET_FLAG_CAMPAIGN) ? 1 : (flags & SH_ASSET_FLAG_SNAPMAP) ? 0 : -1;
    int tries[2] = { base, -1 };
    if (base == SH_ASSET_VTONLY) tries[0] = SH_ASSET_MATERIAL;
    else if (base == SH_ASSET_SNDBANK) tries[0] = SH_ASSET_SOUND;
    else if (base == SH_ASSET_LIGHT) tries[1] = SH_ASSET_LIGHTATLAS;
    else if (base == SH_ASSET_MODEL) tries[1] = SH_ASSET_PARTMESH;
    for (int pass = 0; pass < 2; ++pass) {
        int want = pass ? -1 : box;
        if (pass && box < 0) break;
        for (int t = 0; t < 2 && tries[t] >= 0; ++t) {
            const rec_t *r = find_rec_box(name, tries[t], want);
            if (r) return r;
        }
    }
    return base == SH_ASSET_IMAGE ? find_image(name) : NULL;
}

static void imgpreview_fill_record(const rec_t *r, sh_imgpreview_record *rec)
{
    memset(rec, 0, sizeof *rec);
    rec->name = r->name;
    rec->type = g_kinds[r->rtype].type;
    rec->kind = r->kind;
    rec->box = r->box;
    rec->patched = r->patch;
    rec->hidden = r->hidden;
    rec->usz = r->usz;
    rec->csz = r->csz;
}

static int imgpreview_valid_kind(int kind)
{
    int flags = kind & ~SH_ASSET_KIND_MASK, base = kind & SH_ASSET_KIND_MASK;
    if ((flags & ~(SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN)) != 0) return 0;
    return (base >= 0 && base < SH_ASSET_COUNT) || base == SH_IMGPREVIEW_BASEMODEL_KIND;
}

int sh_imgpreview_lookup(int kind, const char *name, sh_imgpreview_record *rec)
{
    if (rec) memset(rec, 0, sizeof *rec);
    if (!rec || !name || !name[0] || !imgpreview_valid_kind(kind)) return 0;
    AcquireSRWLockExclusive(&g_lock);
    int ok = 0;
    if (imgpreview_load()) {
        const rec_t *r = imgpreview_resolve(kind, name);
        if (r) { imgpreview_fill_record(r, rec); ok = 1; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int sh_imgpreview_read_record(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                              unsigned char **out_bytes, size_t *out_len)
{
    sh_imgpreview_record local;
    if (!rec) rec = &local;
    memset(rec, 0, sizeof *rec);
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    if (!out_bytes || !out_len || !name || !name[0] || !imgpreview_valid_kind(kind))
        return SH_IMGPREVIEW_READ_MISSING;
    AcquireSRWLockExclusive(&g_lock);
    int result = SH_IMGPREVIEW_READ_MISSING;
    if (imgpreview_load()) {
        const rec_t *r = imgpreview_resolve(kind, name);
        if (r) {
            imgpreview_fill_record(r, rec);
            if ((size_t)r->usz > max_bytes) {
                result = SH_IMGPREVIEW_READ_TOO_LARGE;
            } else if (!r->usz) {
                /* An empty record (some shipped images are) reads as zero bytes, not as a failure. */
                *out_bytes = (unsigned char *)malloc(1);
                result = *out_bytes ? SH_IMGPREVIEW_READ_OK : SH_IMGPREVIEW_READ_FAILED;
            } else {
                size_t n = 0;
                unsigned char *body = read_payload(r, &n);
                if (body && n == (size_t)r->usz) {
                    *out_bytes = body;
                    *out_len = n;
                    result = SH_IMGPREVIEW_READ_OK;
                } else {
                    free(body);
                    result = SH_IMGPREVIEW_READ_FAILED;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}

int sh_imgpreview_loose_path(int kind, const char *name, wchar_t *out, size_t cap)
{
    if (out && cap) out[0] = L'\0';
    if (!out || cap == 0 || !name || (kind & SH_ASSET_KIND_MASK) != SH_ASSET_VIDEO) return 0;
    AcquireSRWLockExclusive(&g_lock);
    int ok = 0;
    if (imgpreview_load()) {
        imgpreview_load_videos();
        const char *hit = imgpreview_find_video(name);
        wchar_t rel[1024];
        if (hit && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, hit, -1, rel,
                                       (int)(sizeof rel / sizeof rel[0]))) {
            for (wchar_t *c = rel; *c; ++c) if (*c == L'/') *c = L'\\';
            ok = _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\%ls", g_baseDir, rel) > 0;
            if (!ok) out[0] = L'\0';
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void sh_imgpreview_shutdown(void)
{
    AcquireSRWLockExclusive(&g_lock);
    for (int b = 0; b < (int)(sizeof g_box / sizeof g_box[0]); ++b) {
        if (g_box[b].res) CloseHandle(g_box[b].res);
        if (g_box[b].patch) CloseHandle(g_box[b].patch);
        free(g_box[b].idx);
        memset(&g_box[b], 0, sizeof g_box[b]);
    }
    for (int v = 0; v < g_videoCount; ++v) free(g_video[v]);
    free(g_video); g_video = NULL; g_videoCount = 0; g_videoLoaded = 0;
    free(g_rec); g_rec = NULL; g_recCount = 0;
    free(g_namePool); g_namePool = NULL; g_namePoolBytes = 0;
    free(g_byName); g_byName = NULL;
    free(g_wwise); g_wwise = NULL; g_wwiseBytes = g_wwiseSourceBytes = g_wwiseTagBytes = 0;
    free(g_ev); g_ev = NULL; g_evCount = 0;
    free(g_sb); g_sb = NULL; g_sbCount = 0;
    free((void *)g_vt); g_vt = NULL; g_vtCount = 0;
    g_loaded = g_soundLoaded = g_vmtrLoaded = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

int sh_imgpreview_install(void)
{
    backend_log("imgpreview: ready; the game's resource indexes load on the first request");
    return 1;
}
