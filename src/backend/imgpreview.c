/* Reads the installed resource containers for image and material previews via the shared archive_index:
 * decodes DEFLATE and BCn on the CPU and publishes RGBA. Sound bank metadata is consumed from modbankinfo. */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "archive_index.h"
#include "modbankinfo.h"
#include "imgpreview.h"
#include "preview.h"
#include "bcn.h"
#include "megapreview.h"   /* the .vmtr atlas: the other half of the material catalog */
#include "host_image.h"
#include "backend_log.h"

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

/* Test-only container handles/buffers (imgpreview_index_test / imgpreview_catalog_test).
 * Production loads go through the shared archive_index HANDLE pool instead. */
typedef struct { unsigned char *idx; size_t idxLen; HANDLE res, patch; int pindex; } box_t;

/* Union of sound decls and soundbanksinfo.xml events (supplied by modbankinfo), deduplicated
 * case-insensitively; path-form decl wrappers need the later play_<leaf> deduplication pass. */
static unsigned char *g_wwise;           /* compact interned strings for g_ev and g_sb */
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

static box_t   g_box[2];                 /* test-only overrides; production uses archive_index */
static rec_t  *g_rec;
static int     g_recCount;
static char   *g_namePool;               /* compact record names (test buffers or transformed SWF names) */
static size_t  g_namePoolBytes;
static int     g_loaded;
static int     g_usedArchive;            /* 1 when g_rec was populated from shared archive_index */
static uint32_t g_archiveGen;            /* sh_archive_generation() when g_rec was built */
static int     g_soundLoaded;            /* optional Wwise union attempted */
static int     g_vmtrLoaded;             /* optional decl-less material union attempted */
static int    *g_byName;                 /* record indices sorted by (kind, name, index) */
static wchar_t g_rootDir[32768];         /* <game>, held whole */
static wchar_t g_baseDir[32768];         /* <game>\base, held whole */
/* Loose base\video .bik/.bk2 files, named video/<path>.bik|.bk2, sorted case-insensitively; listed on first use. */
static char  **g_video;
static int     g_videoCount;
static int     g_videoLoaded;
static SRWLOCK g_lock = SRWLOCK_INIT;

static unsigned be32(const unsigned char *p) { return ((unsigned)p[0]<<24)|((unsigned)p[1]<<16)|((unsigned)p[2]<<8)|p[3]; }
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

static int imgpreview_classify(int b, const char *type, unsigned tl, const char *name, unsigned nl,
                               int *out_kind, int *out_rtype)
{
    for (int k = 0; k < KIND_COUNT; ++k) {
        if (tl != g_kinds[k].len || memcmp(type, g_kinds[k].type, tl) != 0) continue;
        if (g_kinds[k].suffix &&
            (nl < g_kinds[k].slen ||
             _strnicmp(name + nl - g_kinds[k].slen, g_kinds[k].suffix, g_kinds[k].slen) != 0))
            continue;
        /* Campaign gameresources (box 1) mounts all browser asset kinds except SnapMap's own
         * editor palette definitions (snapEditorEntityDef). */
        if (b == 1 && g_kinds[k].kind == SH_ASSET_SNAPDEF) return 0;
        *out_kind = g_kinds[k].kind;
        *out_rtype = k;
        return 1;
    }
    return 0;
}

static int imgpreview_append_rec(const char *name, unsigned long long roff, unsigned usz, unsigned csz,
                                 int kind, int box, int patch, int rtype)
{
    if ((g_recCount & 1023) == 0) {
        rec_t *bigger = (rec_t *)realloc(g_rec, (size_t)(g_recCount + 1024) * sizeof *bigger);
        if (!bigger) return 0;
        g_rec = bigger;
    }
    rec_t *r = &g_rec[g_recCount++];
    r->name = name; r->roff = roff; r->usz = usz; r->csz = csz;
    r->kind = (unsigned char)kind; r->box = (unsigned char)box; r->hidden = 0;
    r->patch = (unsigned char)patch; r->rtype = (unsigned char)rtype;
    return 1;
}

typedef struct { int box; } parse_box_ctx_t;

static int imgpreview_parse_box_visit(void *user, const sh_archive_raw_row *raw)
{
    parse_box_ctx_t *c = (parse_box_ctx_t *)user;
    int kind = -1, rtype = -1;
    if (!imgpreview_classify(c->box, raw->type, raw->type_len, raw->name, raw->name_len, &kind, &rtype))
        return 1;
    /* The path-length prefix immediately follows raw->name in the mutable buffer; terminating in place
     * matches the standalone imgpreview_index_test contract. */
    ((char *)raw->name)[raw->name_len] = '\0';
    const char *nm = kind == SH_ASSET_SWF ? imgpreview_swf_name((char *)raw->name, raw->name_len) : raw->name;
    return imgpreview_append_rec(nm, raw->offset, raw->size, raw->zsize, kind, c->box, raw->selector, rtype) ? 1 : -1;
}

/* Parse one complete index buffer through the shared archive_index parser (used by imgpreview_index_test).
 * Rolls back every appended record if any record fails validation. */
static int imgpreview_parse_box_index(int b, unsigned char *buf, size_t len, int allow_patch)
{
    if (b < 0 || b >= (int)(sizeof g_box / sizeof g_box[0]) || !buf || len < 0x28u) return 0;
    int first_record = g_recCount;
    parse_box_ctx_t ctx = { b };
    int ok = sh_archive_parse_buffer(buf, len, allow_patch, imgpreview_parse_box_visit, &ctx);
    if (ok != 1) {
        g_recCount = first_record;
        return 0;
    }
    return 1;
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

typedef struct {
    const char **decl;
    int dn;
    int evCap;
    int sbCap;
    int dup;
    int oom;
} wwise_mbi_ctx_t;

static void imgpreview_mbi_visit(void *user, const char *name, const char *bank)
{
    wwise_mbi_ctx_t *c = (wwise_mbi_ctx_t *)user;
    if (c->oom) return;
    if (g_sbCount == c->sbCap) {
        int nc = c->sbCap ? c->sbCap * 2 : 4096;
        sndbank_t *bigger = (sndbank_t *)realloc(g_sb, (size_t)nc * sizeof *bigger);
        if (!bigger) { c->oom = 1; return; }
        g_sb = bigger; c->sbCap = nc;
    }
    g_sb[g_sbCount].name = name;
    g_sb[g_sbCount].bank = bank ? bank : "";
    g_sbCount++;

    if (c->decl && c->dn > 0 && bsearch(&name, c->decl, (size_t)c->dn, sizeof *c->decl, cmp_ci)) {
        c->dup++;
        return;
    }
    if (g_evCount == c->evCap) {
        int nc = c->evCap ? c->evCap * 2 : 1024;
        const char **bigger = (const char **)realloc(g_ev, (size_t)nc * sizeof *bigger);
        if (!bigger) { c->oom = 1; return; }
        g_ev = bigger; c->evCap = nc;
    }
    g_ev[g_evCount++] = name;
}

/* Populate g_ev and g_sb from the centralized modbankinfo soundbanksinfo.xml index. */
static void imgpreview_populate_wwise_from_mbi(void)
{
    wwise_mbi_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);

    free(g_wwise); g_wwise = NULL; g_wwiseBytes = 0;
    free(g_ev); g_ev = NULL; g_evCount = 0;
    free(g_sb); g_sb = NULL; g_sbCount = 0;

    ctx.decl = g_recCount ? (const char **)malloc((size_t)g_recCount * sizeof *ctx.decl) : NULL;
    if (ctx.decl) {
        for (int i = 0; i < g_recCount; ++i)
            if (g_rec[i].kind == SH_ASSET_SOUND) ctx.decl[ctx.dn++] = g_rec[i].name;
        if (ctx.dn > 1) qsort(ctx.decl, (size_t)ctx.dn, sizeof *ctx.decl, cmp_ci);
    }

    if (!sh_mbi_for_each_event(imgpreview_mbi_visit, &ctx)) {
        free(ctx.decl);
        backend_log("imgpreview: no soundbanksinfo.xml; Wwise events unavailable");
        return;
    }
    free(ctx.decl);

    g_wwiseSourceBytes = sh_mbi_source_bytes();
    g_wwiseTagBytes = 0;
    size_t retainedBytes = imgpreview_compact_wwise_strings();
    imgpreview_shrink_wwise_tables();

    char line[400];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "imgpreview: Wwise manifest (shared modbankinfo): %d distinct event(s) with no decl added "
        "to the sound catalog (%d already had a decl); %d event(s) mapped to a bank; "
        "%llu source bytes -> %llu retained string bytes",
        g_evCount, ctx.dup, g_sbCount,
        (unsigned long long)g_wwiseSourceBytes, (unsigned long long)retainedBytes);
    backend_log(line);
}

/* Test entry point (imgpreview_catalog_test): parses supplied XML via modbankinfo and takes ownership of buf. */
static void imgpreview_parse_wwise_buffer(unsigned char *buf, size_t len)
{
    if (!buf) return;
    int ok = sh_mbi_load_text((const char *)buf, len);
    free(buf);
    if (ok == 1) imgpreview_populate_wwise_from_mbi();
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
    if (g_evCount == 0 && g_sbCount == 0) {
        if (g_rootDir[0]) sh_mbi_set_install_w(g_rootDir);
        imgpreview_populate_wwise_from_mbi();
    }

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

static void imgpreview_clear_tables_locked(void)
{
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
    g_loaded = g_usedArchive = g_soundLoaded = g_vmtrLoaded = 0;
    g_archiveGen = 0;
}

static int imgpreview_load(void)
{
    if (g_loaded && !g_usedArchive) return g_loaded > 0;
    const wchar_t *game = sh_host_dir();
    if (g_loaded && g_usedArchive && game && game[0] &&
        _wcsicmp(game, g_rootDir) == 0 && g_archiveGen == sh_archive_generation())
        return g_loaded > 0;
    if (g_usedArchive) imgpreview_clear_tables_locked();
    g_loaded = -1;
    ULONGLONG started = GetTickCount64();
    if (!game || !game[0]) return 0;
    wcsncpy_s(g_rootDir, sizeof g_rootDir / sizeof g_rootDir[0], game, _TRUNCATE);
    _snwprintf_s(g_baseDir, sizeof g_baseDir / sizeof g_baseDir[0], _TRUNCATE, L"%ls\\base", game);

    sh_archive_set_root_w(game);
    int archive_ok = sh_archive_ready();
    int a = sh_archive_box_loaded(SH_ARCHIVE_SNAP);
    int b = sh_archive_box_loaded(SH_ARCHIVE_CAMPAIGN);
    size_t indexBytes = sh_archive_raw_index_bytes();
    size_t swfNeed = 0;

    if (archive_ok) {
        const sh_archive_row *arows = sh_archive_rows();
        const char *astr = sh_archive_strings();
        uint32_t total = sh_archive_row_count();
        for (uint32_t i = 0; i < total; ++i) {
            const sh_archive_row *ar = &arows[i];
            const char *type = sh_archive_type_name(ar->type_id);
            const char *name = astr + ar->name_off;
            unsigned tl = (unsigned)strlen(type), nl = (unsigned)strlen(name);
            int kind = -1, rtype = -1;
            if (!imgpreview_classify(ar->container, type, tl, name, nl, &kind, &rtype))
                continue;
            if (!imgpreview_append_rec(name, ar->offset, ar->size, ar->zsize,
                                       kind, ar->container, ar->selector, rtype))
                break;
            if (kind == SH_ASSET_SWF) swfNeed += (size_t)nl + 1u;
        }
        /* Copy only SWF names into g_namePool so generated/swf/*.bswf can rewrite to swf/*.swf
         * without mutating the shared archive_index string pool. All other names are borrowed directly. */
        if (swfNeed) {
            char *pool = (char *)malloc(swfNeed);
            if (pool) {
                char *dst = pool;
                for (int i = 0; i < g_recCount; ++i) {
                    if (g_rec[i].kind != SH_ASSET_SWF) continue;
                    unsigned nl = (unsigned)strlen(g_rec[i].name);
                    memcpy(dst, g_rec[i].name, (size_t)nl + 1u);
                    g_rec[i].name = imgpreview_swf_name(dst, nl);
                    dst += (size_t)nl + 1u;
                }
                g_namePool = pool;
                g_namePoolBytes = swfNeed;
            }
        }
        g_usedArchive = 1;
        g_archiveGen = sh_archive_generation();
    }
    size_t retainedIndexBytes = g_namePoolBytes;
    const char *indexMode = "shared archive_index";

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
        g_recCount, a ? (sh_archive_box_pindex(SH_ARCHIVE_SNAP) ? "pindex+patch" : "index") : "MISSING",
        b ? (sh_archive_box_pindex(SH_ARCHIVE_CAMPAIGN) ? "pindex+patch" : "index") : "missing",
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

/* Read a record's payload via the shared archive_index HANDLE pool (or a test-injected handle),
 * inflating if needed. Caller frees with free(). */
static unsigned char *read_payload(const rec_t *r, size_t *out_len)
{
    HANDLE h = r->patch ? g_box[r->box].patch : g_box[r->box].res;
    if (h) return sh_archive_read_handle(h, r->roff, r->usz, r->csz, 0, out_len);
    return sh_archive_read_slice(r->box, r->patch, r->roff, r->usz, r->csz, 0, out_len);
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

static size_t (*module_list)(sh_module_row **);
static int (*module_read)(const char *,size_t,unsigned char **,size_t *);
void sh_imgpreview_bind_modules(size_t (*catalog)(sh_module_row **),
                               int (*read)(const char *,size_t,unsigned char **,size_t *))
{
    module_list=catalog;
    module_read=read;
}
static int custom_request(int kind,const char *name,char out_req[640],const char **out_type)
{
    int base=kind&SH_ASSET_KIND_MASK;
    const char *prefix="maps/modules/palettes/mega_blessed/mods/";
    if(!module_read||!name||!name[0])return 0;
    if((base==SH_ASSET_MODULE||base==SH_ASSET_BMODEL)&&!_strnicmp(name,prefix,strlen(prefix))){
        if(strlen(name)>=640)return 0;
        strcpy_s(out_req,640,name);
        *out_type="model";
        return 1;
    }
    if(base==SH_ASSET_MATERIAL&&!_strnicmp(name,"mods/",5)){
        size_t n=strlen(name);
        if(n>5&&!_stricmp(name+n-5,".decl"))n-=5;
        if(n<=5||n+32>=640)return 0;
        snprintf(out_req,640,"generated/decls/material/%.*s.decl",(int)n,name);
        *out_type="material";
        return 1;
    }
    if(base==SH_ASSET_IMAGE&&!_strnicmp(name,"mods/",5)){
        size_t n=strlen(name);
        if(n>7&&!_stricmp(name+n-7,".bimage"))n-=7;
        else if(n>4&&(!_stricmp(name+n-4,".tga")||!_stricmp(name+n-4,".png")||!_stricmp(name+n-4,".dds")))n-=4;
        if(n<=5||n+25>=640)return 0;
        snprintf(out_req,640,"generated/image/%.*s.bimage",(int)n,name);
        *out_type="file";
        return 1;
    }
    return 0;
}
static int read_module(int kind,const char *name,const char *req,const char *type,size_t max,sh_imgpreview_record *rec,
                       unsigned char **bytes,size_t *len,int keep_name)
{
    int status=module_read(req,max,bytes,len);
    if(status==SH_IMGPREVIEW_READ_OK||status==SH_IMGPREVIEW_READ_TOO_LARGE){
        rec->name=keep_name?name:NULL;
        rec->kind=kind&SH_ASSET_KIND_MASK;
        rec->type=type;
        rec->usz=rec->csz=(unsigned)*len;
    }
    return status;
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
    if (loaded && want_snap && base_kind==SH_ASSET_MODULE && module_list) {
        sh_module_row *rows=NULL;
        size_t n=module_list(&rows);
        for(size_t i=0;i<n;i++)if(!rows[i].reason[0])list_emit(&p,rows[i].model,NULL);
        free(rows);
    }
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
    char req[640];
    const char *ctype = NULL;
    if (rec) memset(rec, 0, sizeof *rec);
    if (!rec || !name || !name[0] || !imgpreview_valid_kind(kind)) return 0;
    if (custom_request(kind, name, req, &ctype)) {
        size_t len = 0;
        if (module_read(req, 0, NULL, &len) != SH_IMGPREVIEW_READ_OK) return 0;
        rec->name = name;
        rec->type = ctype;
        rec->kind = kind & SH_ASSET_KIND_MASK;
        rec->usz = rec->csz = (unsigned)len;
        return 1;
    }
    AcquireSRWLockExclusive(&g_lock);
    int ok = 0;
    if (imgpreview_load()) {
        const rec_t *r = imgpreview_resolve(kind, name);
        if (r) { imgpreview_fill_record(r, rec); ok = 1; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int sh_imgpreview_read_snapshot(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                                unsigned char **out_bytes, size_t *out_len, const volatile long *cancelled)
{
    char req[640];
    const char *ctype = NULL;
    if (!rec || !out_bytes || !out_len) return SH_IMGPREVIEW_READ_FAILED;
    memset(rec, 0, sizeof *rec);
    *out_bytes = NULL;
    *out_len = 0;
    if (!name || !*name || !imgpreview_valid_kind(kind)) return SH_IMGPREVIEW_READ_MISSING;

    if(custom_request(kind,name,req,&ctype))return read_module(kind,name,req,ctype,max_bytes,rec,out_bytes,out_len,0);
    HANDLE file = NULL;
    uint64_t offset = 0;
    int result = SH_IMGPREVIEW_READ_MISSING;
    AcquireSRWLockExclusive(&g_lock);
    const rec_t *r = imgpreview_load() ? imgpreview_resolve(kind, name) : NULL;
    if (r) {
        /* No catalog pointers or shared handles escape the lock, even on shutdown. */
        imgpreview_fill_record(r, rec);
        rec->name = rec->type = NULL;
        if (!r->usz) result = SH_IMGPREVIEW_READ_FAILED;
        else if (r->usz > max_bytes || r->csz > max_bytes) result = SH_IMGPREVIEW_READ_TOO_LARGE;
        else {
            HANDLE h = r->patch ? g_box[r->box].patch : g_box[r->box].res;
            if (!h) h = sh_archive_handle(r->box, r->patch);
            offset = r->roff;
            result = h && h != INVALID_HANDLE_VALUE &&
                     DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &file, 0, FALSE, DUPLICATE_SAME_ACCESS)
                   ? SH_IMGPREVIEW_READ_OK : SH_IMGPREVIEW_READ_FAILED;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (result != SH_IMGPREVIEW_READ_OK) return result;
    if (!cancelled || !InterlockedCompareExchange((volatile LONG *)cancelled, 0, 0))
        *out_bytes = sh_archive_read_handle(file, offset, rec->usz, rec->csz, 0, out_len);
    CloseHandle(file);
    return *out_bytes ? SH_IMGPREVIEW_READ_OK : SH_IMGPREVIEW_READ_FAILED;
}

int sh_imgpreview_read_record(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                              unsigned char **out_bytes, size_t *out_len)
{
    char req[640];
    const char *ctype = NULL;
    sh_imgpreview_record local;
    if (!rec) rec = &local;
    memset(rec, 0, sizeof *rec);
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    if (!out_bytes || !out_len || !name || !name[0] || !imgpreview_valid_kind(kind))
        return SH_IMGPREVIEW_READ_MISSING;
    if(custom_request(kind,name,req,&ctype))return read_module(kind,name,req,ctype,max_bytes,rec,out_bytes,out_len,1);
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

static int g_warm;

static DWORD WINAPI imgpreview_warm(void *context)
{
    (void)context;
    AcquireSRWLockExclusive(&g_lock);
    if (g_warm) (void)imgpreview_load();
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

void sh_imgpreview_shutdown(void)
{
    AcquireSRWLockExclusive(&g_lock);
    g_warm = 0;
    int used = g_usedArchive;
    imgpreview_clear_tables_locked();
    ReleaseSRWLockExclusive(&g_lock);
    if (used) sh_archive_shutdown();
}

void sh_imgpreview_prepare(void)
{
    if (!TryAcquireSRWLockExclusive(&g_lock)) return;
    int queue = !g_loaded && !g_warm;
    g_warm = 1;
    ReleaseSRWLockExclusive(&g_lock);
    if (queue && !QueueUserWorkItem(imgpreview_warm, NULL, WT_EXECUTEDEFAULT))
        backend_log("imgpreview: the game's resource indexes will load on first request");
}
