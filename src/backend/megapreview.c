/* Read .vmtr tables and _vmtr_sq*.mega2 shards from virtualtextures, decode selected pages with the native codec,
 * then publish preview pixels. Installed files remain read-only. */

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "megapreview.h"
#include "imgpreview.h"   /* the producer for images and for materials with no atlas rect */
#include "preview.h"
#include "host_image.h"
#include "backend_log.h"
#include "asset_export.h"   /* the exporter reads atlas-only materials through megapreview_extract */
#include "bcn.h"            /* BC6H_UF16 decoder for unique .pages plane-4 payloads */
#include "vt_channel.h"     /* bounded PBR channel reader for Material and FX Workbench stages */

/* Mega2PageDecode, resolved through the shared signature database (signatures.c records its RVA
 * per renderer). Without it the atlas route is off; every other preview still runs. */
typedef void (*decode_fn)(const unsigned char *hdr, const unsigned char *payload,
                          void *unused, unsigned char *out);

#define OUT_SIZE     SH_MEGA2_PAGE_OUT
#define PAGE_FULL    128u        /* decoded page edge                                              */
#define PAGE_CORE    120u        /* usable pixels; the rest is a 4px border per side               */
#define PAGE_BORDER  4u
#define PAGE_SLACK   SH_MEGA2_PAGE_SLACK
#define PAGE_MAX     SH_MEGA2_PAGE_MAX

/* The atlas is 245760 x 245760 px = 2048 x 2048 pages of 120 px, split into a 4x4 grid of shards each covering
 * 512 x 512 pages. */
#define ATLAS_PAGE_PX 120u
#define SHARD_PAGES   512u
#define MAX_LEVELS    10         /* 512x512, 256x256, ... 1x1                                      */

/* Index cell layout: the mip chain concatenated, each level row-major, level 0 first. */
static unsigned g_levelAxis[MAX_LEVELS];
static unsigned g_levelBase[MAX_LEVELS];

static void megapreview_levels(void)
{
    for (int L = 0, axis = SHARD_PAGES, base = 0; L < MAX_LEVELS; ++L) {
        g_levelAxis[L] = (unsigned)axis;
        g_levelBase[L] = (unsigned)base;
        base += axis * axis;
        axis /= 2;
    }
}

typedef struct {
    const char *name;
    unsigned x, y, w, h;
} vmtr_rect;

typedef struct {
    FILE               *f;
    unsigned long long  fileBytes;
    unsigned long long  tableOff;   /* pageCount x { u64 offset, u64 size }                        */
    unsigned long long  indexOff;   /* idxCount x u32: cell -> page id                             */
    unsigned            idxCount;
    unsigned            pageCount;
    int                 tried;      /* so a missing/corrupt shard is only reported once            */
} shard_t;

static decode_fn      g_decode;
static vmtr_rect     *g_rects;
static int            g_rectCount;
static int            g_rectCap;
static char          *g_rectNames;
static size_t         g_rectNameBytes;
static shard_t        g_shard[17];          /* 1-based, shards 1..16                              */
static unsigned char *g_out;                /* OUT_SIZE decode target                             */
static unsigned char *g_page;               /* PAGE_MAX + PAGE_SLACK, zero-tailed                 */
static unsigned char *g_levelTmp[MAX_LEVELS];  /* per-level 120x120 RGBA scratch for mip fallback */
static SRWLOCK        g_lock = SRWLOCK_INIT; /* serializes the tables and scratch above           */
static LONG           g_installed;
static HANDLE         g_requestEvent;        /* worker sleeps until slot_request_preview signals  */
static int            g_atlas;               /* the decoder and the atlas folder are both present */

static wchar_t        g_vtDir[32768];        /* <game>\virtualtextures, held whole                */

static void megapreview_free_scratch(void)
{
    free(g_out); g_out = NULL;
    free(g_page); g_page = NULL;
    for (int L = 0; L < MAX_LEVELS; ++L) {
        free(g_levelTmp[L]);
        g_levelTmp[L] = NULL;
    }
}

static int megapreview_alloc_scratch(void)
{
    if (g_out && g_page) return 1;
    megapreview_free_scratch();
    g_out  = (unsigned char *)malloc(OUT_SIZE);
    g_page = (unsigned char *)malloc(PAGE_MAX + PAGE_SLACK);
    if (!g_out || !g_page) { megapreview_free_scratch(); return 0; }
    for (int L = 0; L < MAX_LEVELS; ++L) {
        g_levelTmp[L] = (unsigned char *)malloc(PAGE_CORE * PAGE_CORE * 4);
        if (!g_levelTmp[L]) { megapreview_free_scratch(); return 0; }
    }
    return 1;
}


static int megapreview_vt_dir(void)
{
    const wchar_t *game = sh_host_dir();
    if (!game || !game[0]) return 0;
    _snwprintf_s(g_vtDir, sizeof g_vtDir / sizeof g_vtDir[0], _TRUNCATE, L"%ls\\virtualtextures", game);
    DWORD a = GetFileAttributesW(g_vtDir);
    return (a != INVALID_FILE_ATTRIBUTES) && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* `.vmtr` rows are CRLF text of the form `x y width height flags timeStamp mtrCheck "name"` (mtrCheck is often
 * negative); lines that do not match, including the three header lines, are skipped. */
static void megapreview_load_one_vmtr(const wchar_t *path)
{
    FILE *f = _wfopen(path, L"r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        int x, y, w, h, flags; long long ts, chk;
        char name[192];
        if (sscanf_s(line, " %d %d %d %d %d %lld %lld \"%191[^\"]\"",
                     &x, &y, &w, &h, &flags, &ts, &chk, name,
                     (unsigned)sizeof name) != 8) continue;
        if (w <= 0 || h <= 0 || x < 0 || y < 0) continue;
        char *copy = _strdup(name);
        if (!copy) break;
        if (g_rectCount == g_rectCap) {
            int grown = g_rectCap ? g_rectCap * 2 : 1024;
            vmtr_rect *bigger = (vmtr_rect *)realloc(g_rects, (size_t)grown * sizeof *bigger);
            if (!bigger) { free(copy); break; }
            g_rects = bigger; g_rectCap = grown;
        }
        vmtr_rect *r = &g_rects[g_rectCount++];
        r->name = copy;
        r->x = (unsigned)x; r->y = (unsigned)y; r->w = (unsigned)w; r->h = (unsigned)h;
    }
    fclose(f);
}

/* Allocate names individually while parsing, then compact them into one pool
 * and shrink the rectangle array.
 */
static void megapreview_compact_rects(void)
{
    size_t need = 0;
    for (int i = 0; i < g_rectCount; ++i) {
        size_t n = strlen(g_rects[i].name) + 1u;
        if (n > (size_t)-1 - need) return;
        need += n;
    }

    char *pool = need ? (char *)malloc(need) : NULL;
    if (need && pool) {
        char *next = pool;
        for (int i = 0; i < g_rectCount; ++i) {
            size_t n = strlen(g_rects[i].name) + 1u;
            memcpy(next, g_rects[i].name, n);
            free((void *)g_rects[i].name);
            g_rects[i].name = next;
            next += n;
        }
        g_rectNames = pool;
    }
    g_rectNameBytes = need;

    if (g_rectCount > 0) {
        vmtr_rect *exact = (vmtr_rect *)realloc(g_rects, (size_t)g_rectCount * sizeof *exact);
        if (exact) { g_rects = exact; g_rectCap = g_rectCount; }
    }
}

static int megapreview_load_rects(void)
{
    if (g_rectCount) return 1;
    if (!g_vtDir[0]) return 0;
    static wchar_t path[32768];
    const size_t cap = sizeof path / sizeof path[0];
    _snwprintf_s(path, cap, _TRUNCATE, L"%ls\\*.vmtr", g_vtDir);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(path, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        backend_log("megapreview: no .vmtr tables in virtualtextures; atlas previews unavailable");
        return 0;
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        _snwprintf_s(path, cap, _TRUNCATE, L"%ls\\%ls", g_vtDir, fd.cFileName);
        megapreview_load_one_vmtr(path);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    megapreview_compact_rects();

    char line[200];
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "megapreview: loaded %d atlas rects; retained %llu name bytes and %llu rect bytes",
                g_rectCount, (unsigned long long)g_rectNameBytes,
                (unsigned long long)((size_t)g_rectCap * sizeof *g_rects));
    backend_log(line);
    return g_rectCount > 0;
}

static const vmtr_rect *megapreview_find(const char *name)
{
    for (int i = 0; i < g_rectCount; ++i)
        if (_stricmp(g_rects[i].name, name) == 0) return &g_rects[i];
    return NULL;
}

/* Look up an atlas rectangle under the producer lock. The browser uses it to
 * enable virtualmapping and compute {w,h,x,y}/245760.
 */
int sh_megapreview_rect(const char *name, int *out_xywh)
{
    if (!name || !out_xywh) return 0;
    int got = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (megapreview_load_rects()) {
        const vmtr_rect *r = megapreview_find(name);
        if (r) {
            out_xywh[0] = (int)r->x; out_xywh[1] = (int)r->y;
            out_xywh[2] = (int)r->w; out_xywh[3] = (int)r->h;
            got = 1;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return got;
}

/* Row `i` of the parsed atlas, or NULL past the end. Loads the tables on first use like the rect
 * lookup does, so the caller need not care who touched it first. Takes the same lock. */
const char *sh_megapreview_name_at(int i)
{
    if (i < 0) return NULL;
    const char *out = NULL;
    AcquireSRWLockExclusive(&g_lock);
    if (megapreview_load_rects() && i < g_rectCount) out = g_rects[i].name;
    ReleaseSRWLockExclusive(&g_lock);
    return out;
}

/* Open a shard and retain only its header metadata. The layout follows idMegaTexture2::Load (FUN_140e10bf0):
 *
 *     0x000        0x170-byte header (magic 0xA63FBB21, version 2)
 *     0x170        page payloads, contiguous
 *     [hdr +0x40]  PAGE INDEX  idxCount(+0x4C) x u32
 *     [hdr +0x38]  PAGE TABLE  pageCount(+0x48) x { u64 offset, u64 size } */
static shard_t *megapreview_shard(int n)
{
    if (n < 1 || n > 16) return NULL;
    shard_t *s = &g_shard[n];
    if (s->f) return s;
    if (s->tried)  return NULL;
    s->tried = 1;

    static wchar_t path[32768];
    _snwprintf_s(path, sizeof path / sizeof path[0], _TRUNCATE, L"%ls\\_vmtr_sq%d.mega2", g_vtDir, n);
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;

    unsigned char hdr[0x170];
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr) { fclose(f); return NULL; }
    unsigned magic = *(unsigned *)(hdr + 0x00), ver = *(unsigned *)(hdr + 0x04);
    if (magic != 0xA63FBB21u || ver != 2u) {
        char line[200];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "megapreview: _vmtr_sq%d.mega2 has magic/version %08X/%u, not mega2 version 2",
                    n, magic, ver);
        backend_log(line);
        fclose(f); return NULL;
    }
    unsigned long long tableOff = *(unsigned long long *)(hdr + 0x38);
    unsigned long long idxOff   = *(unsigned long long *)(hdr + 0x40);
    unsigned pageCount = *(unsigned *)(hdr + 0x48);
    unsigned idxCount  = *(unsigned *)(hdr + 0x4C);
    if (!pageCount || !idxCount || idxCount > (1u << 24) || pageCount > (1u << 24)) {
        fclose(f); return NULL;
    }

    if (_fseeki64(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long long fileEnd = _ftelli64(f);
    if (fileEnd < 0) { fclose(f); return NULL; }
    unsigned long long fileBytes = (unsigned long long)fileEnd;
    if (idxOff > fileBytes || tableOff > fileBytes ||
        (unsigned long long)idxCount > (fileBytes - idxOff) / 4u ||
        (unsigned long long)pageCount > (fileBytes - tableOff) / 16u) {
        fclose(f);
        return NULL;
    }

    s->f = f; s->fileBytes = fileBytes;
    s->indexOff = idxOff; s->idxCount = idxCount;
    s->tableOff = tableOff; s->pageCount = pageCount;
    return s;
}

/* Read one u32 page ID and one 16-byte page-table entry on demand instead of
 * retaining complete shard tables.
 */
static int megapreview_page_entry(shard_t *s, unsigned cell,
                                  unsigned long long *out_off, unsigned long long *out_size)
{
    if (!s || !s->f || !out_off || !out_size || cell >= s->idxCount) return 0;

    unsigned pid = 0;
    unsigned long long indexAt = s->indexOff + (unsigned long long)cell * 4u;
    if (_fseeki64(s->f, (long long)indexAt, SEEK_SET) != 0 ||
        fread(&pid, sizeof pid, 1, s->f) != 1 ||
        pid == 0xFFFFFFFFu || pid >= s->pageCount)
        return 0;

    unsigned long long entry[2] = {0, 0};
    unsigned long long tableAt = s->tableOff + (unsigned long long)pid * 16u;
    if (_fseeki64(s->f, (long long)tableAt, SEEK_SET) != 0 ||
        fread(entry, sizeof entry, 1, s->f) != 1 ||
        entry[0] > s->fileBytes || entry[1] > s->fileBytes - entry[0])
        return 0;

    *out_off = entry[0];
    *out_size = entry[1];
    return 1;
}


void sh_mega2_swap_page_header(unsigned char *p)
{
    for (int k = 4; k <= 0xC; k += 2) {
        unsigned char t = p[k];
        p[k] = p[k + 1];
        p[k + 1] = t;
    }
}

static int mega2_fault_filter(unsigned long code, unsigned long *fault)
{
    if (fault) *fault = code;
    return EXCEPTION_EXECUTE_HANDLER;
}

int sh_mega2_decode_page(unsigned char *page, size_t size, unsigned char *out, unsigned long *fault)
{
    if (fault) *fault = 0;
    if (!g_decode || !page || !out || size < 17 || size > PAGE_MAX) return 0;
    memset(page + size, 0, PAGE_SLACK);
    sh_mega2_swap_page_header(page);
    memset(out, 0, OUT_SIZE);
    __try {
        g_decode(page, page + 16, NULL, out);
    } __except (mega2_fault_filter(GetExceptionCode(), fault)) {
        return -1;
    }
    return 1;
}

/* Decode one page into g_out. Returns 1 on success, 0 if the cell has no page (absent) or the read
 * or decode failed. `level`/`px`/`py` are in that level's page grid. */
static int megapreview_decode_page(int level, unsigned px, unsigned py)
{
    if (!g_levelAxis[0]) megapreview_levels();
    unsigned axis = g_levelAxis[level];
    if (px >= axis * 4u || py >= axis * 4u) return 0;

    int n = 1 + (int)(px / axis) + 4 * (int)(py / axis);
    shard_t *s = megapreview_shard(n);
    if (!s) return 0;

    unsigned cell = g_levelBase[level] + (py % axis) * axis + (px % axis);
    unsigned long long off = 0, size = 0;
    if (!megapreview_page_entry(s, cell, &off, &size)) return 0;
    if (size < 17 || size > PAGE_MAX) return 0;

    if (_fseeki64(s->f, (long long)off, SEEK_SET) != 0) return 0;
    if (fread(g_page, 1, (size_t)size, s->f) != (size_t)size) return 0;

    unsigned long fault = 0;
    int rc = sh_mega2_decode_page(g_page, (size_t)size, g_out, &fault);
    if (rc < 0) {
        char line[120];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "megapreview: the page decoder faulted (exception 0x%08lX)", fault);
        backend_log(line);
    }
    return rc == 1;
}

/* Unpack one PBR channel (SH_VT_PLANE_*) from Mega2PageDecode's five 128x128 RGBA planes into a
 * 128x128 RGBA8 buffer. When is_bc6h is set (unique .pages with hdr[0x0E] & 0x80), out5 plane 0
 * already holds the decoded BC6H RGB and planes 1..2 are absent. */
static void megapreview_unpack_channel_128(const unsigned char *out5, int plane, int is_bc6h,
                                           unsigned char *dst128)
{
    const unsigned char *p0 = out5;
    const unsigned char *p1 = out5 + (size_t)PAGE_FULL * PAGE_FULL * 4u;
    const unsigned char *p2 = out5 + (size_t)2u * PAGE_FULL * PAGE_FULL * 4u;
    const size_t n = (size_t)PAGE_FULL * PAGE_FULL;
    for (size_t i = 0; i < n; ++i) {
        size_t o = i * 4u;
        unsigned char *d = dst128 + o;
        if (plane == SH_VT_PLANE_ALBEDO) {
            d[0] = p0[o]; d[1] = p0[o + 1]; d[2] = p0[o + 2]; d[3] = 0xFF;
        } else if (plane == SH_VT_PLANE_NORMAL) {
            if (is_bc6h) {
                d[0] = 128; d[1] = 128; d[2] = 255; d[3] = 0xFF;
            } else {
                unsigned char nx = p0[o + 3], ny = p1[o + 3];
                float fx = (float)nx * (2.0f / 255.0f) - 1.0f;
                float fy = (float)ny * (2.0f / 255.0f) - 1.0f;
                float z2 = 1.0f - fx * fx - fy * fy;
                float fz = z2 > 0.0f ? sqrtf(z2) : 0.0f;
                int nz = (int)(fz * 127.5f + 127.5f + 0.5f);
                if (nz < 0) nz = 0; else if (nz > 255) nz = 255;
                d[0] = nx; d[1] = ny; d[2] = (unsigned char)nz; d[3] = 0xFF;
            }
        } else if (plane == SH_VT_PLANE_SPECULAR) {
            if (is_bc6h) { d[0] = d[1] = d[2] = 0; d[3] = 0xFF; }
            else { d[0] = p1[o]; d[1] = p1[o + 1]; d[2] = p1[o + 2]; d[3] = 0xFF; }
        } else if (plane == SH_VT_PLANE_SMOOTHNESS) {
            unsigned char s = is_bc6h ? 0u : p2[o + 3];
            d[0] = d[1] = d[2] = s; d[3] = 0xFF;
        } else if (plane == SH_VT_PLANE_EMISSIVE) {
            unsigned char e = is_bc6h ? 0u : p2[o];
            d[0] = d[1] = d[2] = e; d[3] = 0xFF;
        } else {
            d[0] = p0[o]; d[1] = p0[o + 1]; d[2] = p0[o + 2]; d[3] = 0xFF;
        }
    }
}

/* Extract the 120x120 core of one PBR channel from g_out. */
static void megapreview_unpack_core_120(const unsigned char *out5, int plane, unsigned char *dst120)
{
    const unsigned char *p0 = out5;
    const unsigned char *p1 = out5 + (size_t)PAGE_FULL * PAGE_FULL * 4u;
    const unsigned char *p2 = out5 + (size_t)2u * PAGE_FULL * PAGE_FULL * 4u;
    for (unsigned row = 0; row < PAGE_CORE; ++row) {
        size_t srow = ((size_t)(row + PAGE_BORDER) * PAGE_FULL + PAGE_BORDER) * 4u;
        unsigned char *drow = dst120 + (size_t)row * PAGE_CORE * 4u;
        for (unsigned col = 0; col < PAGE_CORE; ++col) {
            size_t o = srow + (size_t)col * 4u;
            unsigned char *d = drow + (size_t)col * 4u;
            if (plane == SH_VT_PLANE_ALBEDO) {
                d[0] = p0[o]; d[1] = p0[o + 1]; d[2] = p0[o + 2]; d[3] = 0xFF;
            } else if (plane == SH_VT_PLANE_NORMAL) {
                unsigned char nx = p0[o + 3], ny = p1[o + 3];
                float fx = (float)nx * (2.0f / 255.0f) - 1.0f;
                float fy = (float)ny * (2.0f / 255.0f) - 1.0f;
                float z2 = 1.0f - fx * fx - fy * fy;
                float fz = z2 > 0.0f ? sqrtf(z2) : 0.0f;
                int nz = (int)(fz * 127.5f + 127.5f + 0.5f);
                if (nz < 0) nz = 0; else if (nz > 255) nz = 255;
                d[0] = nx; d[1] = ny; d[2] = (unsigned char)nz; d[3] = 0xFF;
            } else if (plane == SH_VT_PLANE_SPECULAR) {
                d[0] = p1[o]; d[1] = p1[o + 1]; d[2] = p1[o + 2]; d[3] = 0xFF;
            } else if (plane == SH_VT_PLANE_SMOOTHNESS) {
                d[0] = d[1] = d[2] = p2[o + 3]; d[3] = 0xFF;
            } else if (plane == SH_VT_PLANE_EMISSIVE) {
                d[0] = d[1] = d[2] = p2[o]; d[3] = 0xFF;
            } else {
                d[0] = p0[o]; d[1] = p0[o + 1]; d[2] = p0[o + 2]; d[3] = 0xFF;
            }
        }
    }
}

/* Read the 120x120 core for PBR channel `plane`. If a page is absent, try coarser mips and
 * upscale the corresponding parent quadrant.
 */
static int megapreview_page_core_plane(int level, unsigned px, unsigned py, int plane, unsigned char *dst)
{
    if (level >= MAX_LEVELS) return 0;

    if (megapreview_decode_page(level, px, py)) {
        megapreview_unpack_core_120(g_out, plane, dst);
        return 1;
    }

    unsigned char *parent = g_levelTmp[level];
    if (!parent) return 0;
    if (!megapreview_page_core_plane(level + 1, px / 2, py / 2, plane, parent)) return 0;

    /* Point-sample the parent's quadrant: 60x60 -> 120x120, each source pixel becoming a 2x2 block. */
    unsigned qx = (px & 1u) * (PAGE_CORE / 2), qy = (py & 1u) * (PAGE_CORE / 2);
    for (unsigned row = 0; row < PAGE_CORE; ++row) {
        const unsigned char *src = parent + ((size_t)(qy + row / 2) * PAGE_CORE + qx) * 4;
        unsigned char       *out = dst + (size_t)row * PAGE_CORE * 4;
        for (unsigned col = 0; col < PAGE_CORE; ++col)
            memcpy(out + (size_t)col * 4, src + (size_t)(col / 2) * 4, 4);
    }
    return 1;
}

static int megapreview_page_core(int level, unsigned px, unsigned py, unsigned char *dst)
{
    return megapreview_page_core_plane(level, px, py, SH_VT_PLANE_ALBEDO, dst);
}


/* Limit previews to a 2x2-page budget (240x240 pixels); choose the finest mip
 * that fits.
 */
#define PREVIEW_MAX_PAGES_PER_AXIS 2u

static int megapreview_produce(const char *name, unsigned long generation)
{
    ULONGLONG started = GetTickCount64();
    const vmtr_rect *r = megapreview_find(name);
    if (!r) return SH_PREVIEW_FAILED;

    /* Finest level whose page span fits the budget. Coarser levels always span fewer pages, so the
     * first match walking up from 0 is the most detailed one that fits. */
    int level = -1; unsigned px0 = 0, py0 = 0, nx = 0, ny = 0, ps = 0;
    for (int L = 0; L < MAX_LEVELS; ++L) {
        unsigned size = ATLAS_PAGE_PX << L;
        unsigned a = r->x / size, b = r->y / size;
        unsigned c = (r->x + r->w - 1) / size, d = (r->y + r->h - 1) / size;
        if (c - a + 1 <= PREVIEW_MAX_PAGES_PER_AXIS && d - b + 1 <= PREVIEW_MAX_PAGES_PER_AXIS) {
            level = L; px0 = a; py0 = b; nx = c - a + 1; ny = d - b + 1; ps = size;
            break;
        }
    }
    if (level < 0) return SH_PREVIEW_FAILED;

    unsigned cw = nx * PAGE_CORE, ch = ny * PAGE_CORE;
    unsigned char *canvas = (unsigned char *)malloc((size_t)cw * ch * 4);
    if (!canvas) return SH_PREVIEW_FAILED;
    memset(canvas, 0, (size_t)cw * ch * 4);

    unsigned char *tile = (unsigned char *)malloc(PAGE_CORE * PAGE_CORE * 4);
    if (!tile) { free(canvas); return SH_PREVIEW_FAILED; }

    int got = 0;
    for (unsigned j = 0; j < ny; ++j) {
        for (unsigned i = 0; i < nx; ++i) {
            if (!megapreview_page_core(level, px0 + i, py0 + j, tile)) continue;
            /* The albedo plane has no coverage alpha. Set decoded pixels
             * opaque; failed pages retain pre-cleared alpha zero.
             */
            for (unsigned p = 3; p < PAGE_CORE * PAGE_CORE * 4; p += 4) tile[p] = 0xFF;
            for (unsigned row = 0; row < PAGE_CORE; ++row)
                memcpy(canvas + (((size_t)(j * PAGE_CORE + row) * cw) + i * PAGE_CORE) * 4,
                       tile + (size_t)row * PAGE_CORE * 4, PAGE_CORE * 4);
            got++;
        }
    }
    free(tile);
    if (!got) {
        char line[300];
        _snprintf_s(line, sizeof line, _TRUNCATE, "megapreview: '%s' decoded no page at mip L%d",
                    name, level);
        backend_log(line);
        free(canvas);
        return SH_PREVIEW_FAILED;
    }

    /* The pages cover at least the material's rect and often more, because the rect need not be page-aligned at the
     * chosen level. Crop to the material itself so the preview never shows a neighbour's pixels. */
    unsigned sx = (r->x - px0 * ps) * PAGE_CORE / ps;
    unsigned sy = (r->y - py0 * ps) * PAGE_CORE / ps;
    unsigned sw = r->w * PAGE_CORE / ps, sh = r->h * PAGE_CORE / ps;
    if (sw == 0) sw = 1;
    if (sh == 0) sh = 1;
    if (sx + sw > cw) sw = cw - sx;
    if (sy + sh > ch) sh = ch - sy;

    unsigned char *crop = canvas;
    if (sx || sy || sw != cw || sh != ch) {
        crop = (unsigned char *)malloc((size_t)sw * sh * 4);
        if (!crop) { free(canvas); return SH_PREVIEW_FAILED; }
        for (unsigned row = 0; row < sh; ++row)
            memcpy(crop + (size_t)row * sw * 4,
                   canvas + (((size_t)(sy + row) * cw) + sx) * 4, (size_t)sw * 4);
    }

    int published = sh_preview_publish(generation, crop, sw, sh);

    char line[360];
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "megapreview: '%s' %ux%u px: mip L%d, %u page(s), %d decoded -> "
                "%ux%u preview in %llu ms",
                name, r->w, r->h, level, nx * ny, got, sw, sh,
                (unsigned long long)(GetTickCount64() - started));
    backend_log(line);

    if (crop != canvas) free(crop);
    free(canvas);
    return published;
}


/* ---- Full-resolution extraction for the Asset Workbench exporter ---- */

/* The material's whole rectangle at the finest mip whose longer side fits max_edge, page by page (pages a level
 * does not store fall back to their parent, as the preview does), cropped to the rectangle. Holds the producer
 * lock; runs on a thread with the decoder's 8 MB stack (megapreview_extract). */
typedef struct { const char *name; int plane; unsigned max_edge; unsigned char *rgba; unsigned w, h; int rect[4]; int result; } extract_job;

static void megapreview_extract_locked(extract_job *job)
{
    const vmtr_rect *r = megapreview_find(job->name);
    if (!r || !r->w || !r->h) { job->result = 0; return; }
    job->rect[0] = (int)r->x; job->rect[1] = (int)r->y;
    job->rect[2] = (int)r->w; job->rect[3] = (int)r->h;
    job->result = -1;
    int level = 0;
    while (level + 1 < MAX_LEVELS && ((r->w >> level) > job->max_edge || (r->h >> level) > job->max_edge)) level++;
    unsigned ps = ATLAS_PAGE_PX << level;
    unsigned px0 = r->x / ps, py0 = r->y / ps;
    unsigned nx = (r->x + r->w - 1) / ps - px0 + 1, ny = (r->y + r->h - 1) / ps - py0 + 1;
    unsigned long long cw = (unsigned long long)nx * PAGE_CORE, ch = (unsigned long long)ny * PAGE_CORE;
    if (cw * ch > (1ull << 28)) return;                 /* 1 GB of RGBA: refuse rather than thrash */
    unsigned char *canvas = (unsigned char *)calloc((size_t)(cw * ch), 4);
    unsigned char *tile = (unsigned char *)malloc(PAGE_CORE * PAGE_CORE * 4);
    if (!canvas || !tile) { free(canvas); free(tile); return; }
    unsigned got = 0;
    for (unsigned j = 0; j < ny; ++j)
        for (unsigned i = 0; i < nx; ++i) {
            if (!megapreview_page_core_plane(level, px0 + i, py0 + j, job->plane, tile)) continue;
            for (unsigned p = 3; p < PAGE_CORE * PAGE_CORE * 4; p += 4) tile[p] = 0xFF;
            for (unsigned row = 0; row < PAGE_CORE; ++row)
                memcpy(canvas + (((size_t)(j * PAGE_CORE + row) * (size_t)cw) + (size_t)i * PAGE_CORE) * 4,
                       tile + (size_t)row * PAGE_CORE * 4, PAGE_CORE * 4);
            got++;
        }
    free(tile);
    if (!got) { free(canvas); return; }
    unsigned sx = (r->x - px0 * ps) >> level, sy = (r->y - py0 * ps) >> level;
    unsigned sw = r->w >> level, sh = r->h >> level;
    if (!sw) sw = 1;
    if (!sh) sh = 1;
    if (sx + sw > cw) sw = (unsigned)cw - sx;
    if (sy + sh > ch) sh = (unsigned)ch - sy;
    unsigned char *crop = (unsigned char *)malloc((size_t)sw * sh * 4);
    if (!crop) { free(canvas); return; }
    for (unsigned row = 0; row < sh; ++row)
        memcpy(crop + (size_t)row * sw * 4, canvas + (((size_t)(sy + row) * (size_t)cw) + sx) * 4, (size_t)sw * 4);
    free(canvas);
    job->rgba = crop; job->w = sw; job->h = sh; job->result = 1;
    char line[360];
    _snprintf_s(line, sizeof line, _TRUNCATE, "megapreview: exported '%s' plane %d %ux%u px at mip L%d from %u of %u page(s)",
                job->name, job->plane, sw, sh, level, got, nx * ny);
    backend_log(line);
}

static DWORD WINAPI megapreview_extract_thread(LPVOID arg)
{
    extract_job *job = (extract_job *)arg;
    AcquireSRWLockExclusive(&g_lock);
    if (g_atlas && megapreview_load_rects() && megapreview_alloc_scratch()) megapreview_extract_locked(job);
    else job->result = megapreview_find(job->name) ? -1 : 0;
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

static int megapreview_extract(const char *material, unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h)
{
    extract_job job;
    memset(&job, 0, sizeof job);
    job.name = material; job.max_edge = max_edge ? max_edge : 16384u;
    *rgba = NULL; *w = *h = 0;
    HANDLE t = CreateThread(NULL, 8u << 20, megapreview_extract_thread, &job, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return -1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    if (job.result == 1) { *rgba = job.rgba; *w = job.w; *h = job.h; }
    return job.result;
}


/* ---- Unique virtual texture (.pages v3) quadtree reader ---- */

#define PAGES_MAGIC        0x77339906u
#define PAGES_NODE_MAGIC   0xCABFED06u
#define PAGES_HDR_BYTES    0x50u
#define PAGES_NODE_BYTES   0x28u
#define PAGES_MAX_OPEN     4
#define PAGES_CACHE_SLOTS  4096u  /* power of two; ~256 KB per open .pages file */

typedef struct {
    unsigned magic;
    unsigned page_format;
    unsigned child_off[4];
    unsigned short child_sz[4];
    unsigned short x, y, level, pad;
} pages_node_hdr;

typedef struct {
    unsigned long long key;  /* 0 = empty; ((lv + 1) << 32) | (py << 16) | px */
    pages_node_hdr hdr;
} pages_cache_slot;

typedef struct {
    char               stem[256];
    FILE              *f;
    unsigned long long file_bytes;
    unsigned           pages_wide;
    unsigned           num_levels;
    unsigned           disk_scale;
    unsigned long long root_off;
    unsigned long long root_sz;
    unsigned long long last_use;
    pages_cache_slot  *cache;
    unsigned           cache_used;
} pages_file_t;

static pages_file_t       g_pages[PAGES_MAX_OPEN];
static unsigned long long g_pages_tick;

static unsigned pages_le32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}
static unsigned short pages_le16(const unsigned char *p)
{
    return (unsigned short)((unsigned)p[0] | ((unsigned)p[1] << 8));
}
static unsigned long long pages_le64(const unsigned char *p)
{
    return (unsigned long long)pages_le32(p) | ((unsigned long long)pages_le32(p + 4) << 32);
}

static void pages_parse_node_hdr(const unsigned char *b, pages_node_hdr *h)
{
    h->magic = pages_le32(b + 0x00);
    h->page_format = pages_le32(b + 0x04);
    for (int i = 0; i < 4; ++i) h->child_off[i] = pages_le32(b + 0x08 + (size_t)i * 4u);
    for (int i = 0; i < 4; ++i) h->child_sz[i] = pages_le16(b + 0x18 + (size_t)i * 2u);
    h->x = pages_le16(b + 0x20);
    h->y = pages_le16(b + 0x22);
    h->level = pages_le16(b + 0x24);
    h->pad = pages_le16(b + 0x26);
}

int sh_megapreview_decl_pages_stem(const char *decl, size_t len, char *out, size_t cap)
{
    if (!decl || !len || !out || cap < 2) return 0;
    size_t i = 0;
    while (i < len) {
        size_t s = i;
        while (i < len && decl[i] != '\n') ++i;
        size_t e = i;
        if (i < len) ++i;
        while (s < e && (decl[s] == ' ' || decl[s] == '\t')) ++s;
        while (e > s && (decl[e - 1] == '\r' || decl[e - 1] == ' ' || decl[e - 1] == '\t')) --e;
        if (e - s < 14) continue;
        if (decl[s] == '/' && decl[s + 1] == '/') continue;
        if (_strnicmp(decl + s, "landPageFile", 12) != 0) continue;
        size_t p = s + 12;
        if (p >= e || (decl[p] != ' ' && decl[p] != '\t' && decl[p] != '=')) continue;
        while (p < e && (decl[p] == ' ' || decl[p] == '\t' || decl[p] == '=')) ++p;
        int quoted = 0;
        if (p < e && decl[p] == '"') { quoted = 1; ++p; }
        size_t v0 = p;
        while (p < e) {
            char c = decl[p];
            if (quoted ? (c == '"') : (c == ' ' || c == '\t' || c == ';')) break;
            ++p;
        }
        size_t vn = p - v0;
        if (!vn || vn >= cap) return 0;
        char tmp[256];
        if (vn >= sizeof tmp) return 0;
        size_t n = 0;
        for (size_t k = 0; k < vn; ++k) {
            unsigned char c = (unsigned char)decl[v0 + k];
            if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') return 0;
            char ch = (c == '\\') ? '/' : (char)c;
            if (n == 0 && ch == '/') continue;
            tmp[n++] = ch;
        }
        tmp[n] = 0;
        if (n >= 6 && _stricmp(tmp + n - 6, ".pages") == 0) { n -= 6; tmp[n] = 0; }
        if (!n || n >= cap) return 0;
        /* Reject parent-directory traversal segments. */
        for (size_t k = 0; k < n; ) {
            size_t seg = k;
            while (k < n && tmp[k] != '/') ++k;
            if (k - seg == 2 && tmp[seg] == '.' && tmp[seg + 1] == '.') return 0;
            if (k < n) ++k;
        }
        memcpy(out, tmp, n + 1);
        return 1;
    }
    return 0;
}

static void pages_close_slot(pages_file_t *pf)
{
    if (pf->f) { fclose(pf->f); pf->f = NULL; }
    free(pf->cache); pf->cache = NULL;
    pf->cache_used = 0;
    pf->stem[0] = 0;
}

static void pages_close_all_locked(void)
{
    for (int i = 0; i < PAGES_MAX_OPEN; ++i) pages_close_slot(&g_pages[i]);
}

static pages_file_t *pages_open_locked(const char *stem)
{
    if (!stem || !stem[0] || !g_vtDir[0]) return NULL;
    for (int i = 0; i < PAGES_MAX_OPEN; ++i) {
        if (g_pages[i].f && _stricmp(g_pages[i].stem, stem) == 0) {
            g_pages[i].last_use = ++g_pages_tick;
            return &g_pages[i];
        }
    }
    /* Normalize relative path separators to backslashes and open <vtDir>\<stem>.pages. */
    wchar_t rel[260];
    size_t sl = strlen(stem);
    if (sl >= 250) return NULL;
    for (size_t k = 0; k < sl; ++k) {
        unsigned char c = (unsigned char)stem[k];
        if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') return NULL;
        rel[k] = (c == '/') ? L'\\' : (wchar_t)c;
    }
    rel[sl] = 0;
    if (wcsstr(rel, L"..") != NULL) return NULL;

    static wchar_t path[32768];
    _snwprintf_s(path, sizeof path / sizeof path[0], _TRUNCATE, L"%ls\\%ls.pages", g_vtDir, rel);
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;

    unsigned char hdr[PAGES_HDR_BYTES];
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr) { fclose(f); return NULL; }
    unsigned magic = pages_le32(hdr + 0x00);
    unsigned ver   = pages_le32(hdr + 0x04);
    unsigned wide  = pages_le32(hdr + 0x0C);
    int num_levels = (short)pages_le16(hdr + 0x14);
    unsigned scale = pages_le32(hdr + 0x1C);
    if (!scale) scale = 0x40u;
    unsigned long long hdr_size = pages_le64(hdr + 0x20);
    if (magic != PAGES_MAGIC || ver != 3u || !wide || wide > 65536u || (wide & (wide - 1u)) != 0 ||
        num_levels < 1 || num_levels > 17 || (1u << (num_levels - 1)) != wide) {
        fclose(f);
        return NULL;
    }
    if (_fseeki64(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long long end = _ftelli64(f);
    if (end < (long long)PAGES_HDR_BYTES) { fclose(f); return NULL; }
    unsigned long long file_bytes = (unsigned long long)end;
    if (hdr_size > file_bytes) { fclose(f); return NULL; }

    pages_node_hdr droot;
    pages_parse_node_hdr(hdr + 0x28, &droot);
    unsigned long long root_off = (unsigned long long)droot.child_off[0] * scale;
    unsigned long long root_sz  = (unsigned long long)droot.child_sz[0]  * scale;
    if (droot.magic != PAGES_NODE_MAGIC || root_sz < PAGES_NODE_BYTES ||
        root_off > file_bytes || root_sz > file_bytes - root_off) {
        fclose(f);
        return NULL;
    }

    int slot = 0;
    for (int i = 0; i < PAGES_MAX_OPEN; ++i) {
        if (!g_pages[i].f) { slot = i; break; }
        if (g_pages[i].last_use < g_pages[slot].last_use) slot = i;
    }
    pages_file_t *pf = &g_pages[slot];
    pages_close_slot(pf);
    pf->cache = (pages_cache_slot *)calloc(PAGES_CACHE_SLOTS, sizeof *pf->cache);
    if (!pf->cache) { fclose(f); return NULL; }
    strncpy_s(pf->stem, sizeof pf->stem, stem, _TRUNCATE);
    pf->f = f;
    pf->file_bytes = file_bytes;
    pf->pages_wide = wide;
    pf->num_levels = (unsigned)num_levels;
    pf->disk_scale = scale;
    pf->root_off = root_off;
    pf->root_sz = root_sz;
    pf->last_use = ++g_pages_tick;
    return pf;
}

static int pages_read_node_hdr(pages_file_t *pf, int lv, unsigned px, unsigned py,
                               unsigned long long off, unsigned long long sz, pages_node_hdr *out)
{
    if (sz < PAGES_NODE_BYTES || off > pf->file_bytes || sz > pf->file_bytes - off) return 0;
    unsigned long long key = ((unsigned long long)(lv + 1) << 32) | ((unsigned long long)py << 16) | px;
    unsigned idx = (unsigned)((key * 11400714819323198485ull) >> 52) & (PAGES_CACHE_SLOTS - 1u);
    for (unsigned probe = 0; probe < PAGES_CACHE_SLOTS; ++probe) {
        pages_cache_slot *s = &pf->cache[(idx + probe) & (PAGES_CACHE_SLOTS - 1u)];
        if (s->key == key) { *out = s->hdr; return 1; }
        if (s->key == 0) break;
    }
    unsigned char raw[PAGES_NODE_BYTES];
    if (_fseeki64(pf->f, (long long)off, SEEK_SET) != 0 ||
        fread(raw, 1, sizeof raw, pf->f) != sizeof raw) return 0;
    pages_parse_node_hdr(raw, out);
    if (out->magic != PAGES_NODE_MAGIC) return 0;

    if (pf->cache_used >= (PAGES_CACHE_SLOTS * 3u) / 4u) {
        memset(pf->cache, 0, PAGES_CACHE_SLOTS * sizeof *pf->cache);
        pf->cache_used = 0;
    }
    for (unsigned probe = 0; probe < PAGES_CACHE_SLOTS; ++probe) {
        pages_cache_slot *s = &pf->cache[(idx + probe) & (PAGES_CACHE_SLOTS - 1u)];
        if (s->key == 0) {
            s->key = key;
            s->hdr = *out;
            pf->cache_used++;
            break;
        }
    }
    return 1;
}

static void pages_sample_tile(const unsigned char *src, unsigned char *dst_full, unsigned d, unsigned px, unsigned py)
{
    if (!d) {
        memcpy(dst_full, src, PAGE_FULL * PAGE_FULL * 4u);
    } else {
        unsigned scale = d < 16u ? (1u << d) : (1u << 16);
        unsigned sub_x = px & (scale - 1u), sub_y = py & (scale - 1u);
        for (unsigned oy = 0; oy < PAGE_FULL; ++oy) {
            double fy = 4.0 + ((double)sub_y + ((double)oy - 4.0) / 120.0) * 120.0 / (double)scale;
            int ay = (int)fy;
            if (ay < 0) ay = 0; else if (ay >= (int)PAGE_FULL) ay = (int)PAGE_FULL - 1;
            for (unsigned ox = 0; ox < PAGE_FULL; ++ox) {
                double fx = 4.0 + ((double)sub_x + ((double)ox - 4.0) / 120.0) * 120.0 / (double)scale;
                int ax = (int)fx;
                if (ax < 0) ax = 0; else if (ax >= (int)PAGE_FULL) ax = (int)PAGE_FULL - 1;
                memcpy(dst_full + ((size_t)oy * PAGE_FULL + ox) * 4u,
                       src + ((size_t)ay * PAGE_FULL + (unsigned)ax) * 4u, 4);
            }
        }
    }
}

static int pages_decode_tile_ex_locked(pages_file_t *pf, int target_lv, unsigned px, unsigned py,
                                       int plane, int unpack_pbr, unsigned char *dst_full, int *has_pbr)
{
    if (!pf || !pf->f || !dst_full || target_lv < 0 || (unsigned)target_lv >= pf->num_levels) return 0;
    unsigned grid = pf->pages_wide >> target_lv;
    if (!grid || px >= grid || py >= grid) return 0;

    int cur_lv = (int)pf->num_levels - 1;
    unsigned cur_x = 0, cur_y = 0;
    unsigned long long cur_off = pf->root_off, cur_sz = pf->root_sz;

    int best_lv = -1;
    unsigned best_fmt = 0;
    unsigned long long best_off = 0, best_sz = 0;

    for (;;) {
        pages_node_hdr nh;
        if (!pages_read_node_hdr(pf, cur_lv, cur_x, cur_y, cur_off, cur_sz, &nh)) break;
        if (nh.page_format == 1u || nh.page_format == 4u) {
            best_lv = cur_lv; best_fmt = nh.page_format;
            best_off = cur_off; best_sz = cur_sz;
        }
        if (cur_lv <= target_lv) break;
        int shift = cur_lv - 1 - target_lv;
        unsigned bx = (px >> shift) & 1u, by = (py >> shift) & 1u;
        unsigned ci = (by << 1) | bx;
        if (!nh.child_off[ci] || !nh.child_sz[ci]) break;
        unsigned long long noff = (unsigned long long)nh.child_off[ci] * pf->disk_scale;
        unsigned long long nsz  = (unsigned long long)nh.child_sz[ci]  * pf->disk_scale;
        if (nsz < PAGES_NODE_BYTES || noff > pf->file_bytes || nsz > pf->file_bytes - noff) break;
        cur_lv--;
        cur_x = (cur_x << 1) | bx;
        cur_y = (cur_y << 1) | by;
        cur_off = noff;
        cur_sz = nsz;
    }
    if (best_lv < 0) return 0;

    unsigned long long pay_off = best_off + PAGES_NODE_BYTES;
    unsigned long long pay_sz  = best_sz - PAGES_NODE_BYTES;
    int is_bc6h = 0;
    if (best_fmt == 4u) {
        if (pay_sz < 17u || pay_sz > PAGE_MAX) return 0;
        if (_fseeki64(pf->f, (long long)pay_off, SEEK_SET) != 0 ||
            fread(g_page, 1, (size_t)pay_sz, pf->f) != (size_t)pay_sz) return 0;
        unsigned long fault = 0;
        int rc = sh_mega2_decode_page(g_page, (size_t)pay_sz, g_out, &fault);
        if (rc < 0) {
            char line[120];
            _snprintf_s(line, sizeof line, _TRUNCATE,
                        "megapreview: .pages decoder faulted (exception 0x%08lX)", fault);
            backend_log(line);
        }
        if (rc != 1) return 0;
        /* Unique .pages files with hdr[0x0E] bit 7 set (e.g. 0xF3) decode stream 3 into 0x4000 bytes
         * of 128x128 BC6H_UF16 at g_out + 0x40000 while leaving planes 0..3 zeroed. Decode it into
         * plane 0 (0x00000..0x0FFFF, non-overlapping with +0x40000) so exact and ancestor paths work. */
        if ((g_page[0x0E] & 0x80u) != 0u) {
            is_bc6h = 1;
            if (!bcn_decode(22u, g_out + 0x40000u, 0x4000u, PAGE_FULL, PAGE_FULL, g_out)) return 0;
        }
    } else if (best_fmt == 1u) {
        if (pay_sz < OUT_SIZE) return 0;
        if (_fseeki64(pf->f, (long long)pay_off, SEEK_SET) != 0 ||
            fread(g_out, 1, OUT_SIZE, pf->f) != OUT_SIZE) return 0;
    } else {
        return 0;
    }

    if (has_pbr && !is_bc6h) *has_pbr = 1;
    if (plane == SH_PAGES_SURFACE) {
        sh_pages_tile *tile = (sh_pages_tile *)dst_full;
        for (unsigned p = 0; p < 3; ++p) {
            if (!is_bc6h || !p)
                pages_sample_tile(g_out + p * sizeof tile->plane[0], tile->plane[p],
                                  (unsigned)(best_lv - target_lv), px, py);
            else memset(tile->plane[p], 0, sizeof tile->plane[p]);
        }
        if (is_bc6h) {
            for (size_t a = 3; a < sizeof tile->plane[0]; a += 4)
                tile->plane[0][a] = tile->plane[1][a] = 128;
        }
        return 1;
    }
    if (plane < 0 || plane > 4) plane = 0;
    unsigned char *unpacked = NULL;
    const unsigned char *src = g_out + (size_t)plane * (PAGE_FULL * PAGE_FULL * 4u);
    if (unpack_pbr) {
        unpacked = (unsigned char *)malloc((size_t)PAGE_FULL * PAGE_FULL * 4u);
        if (!unpacked) return 0;
        megapreview_unpack_channel_128(g_out, plane, is_bc6h, unpacked);
        src = unpacked;
    } else if (is_bc6h && plane == 4) {
        src = g_out;
    }

    pages_sample_tile(src, dst_full, (unsigned)(best_lv - target_lv), px, py);
    free(unpacked);
    if (plane == 0 || unpack_pbr) {
        for (size_t p = 3; p < PAGE_FULL * PAGE_FULL * 4u; p += 4) dst_full[p] = 0xFF;
    }
    return 1;
}

static int pages_decode_tile_locked(pages_file_t *pf, int target_lv, unsigned px, unsigned py,
                                    int plane, unsigned char *dst_full)
{
    return pages_decode_tile_ex_locked(pf, target_lv, px, py, plane, 0, dst_full, NULL);
}

typedef struct {
    const char    *stem;
    int            level;
    const uint32_t *pairs;
    unsigned       count;
    int            plane;
    unsigned char *out_tiles;
    sh_pages_info  info;
    int            decoded;
} pages_read_job;

static DWORD WINAPI megapreview_pages_thread(LPVOID arg)
{
    pages_read_job *job = (pages_read_job *)arg;
    job->decoded = -1;
    AcquireSRWLockExclusive(&g_lock);
    if (g_atlas && megapreview_alloc_scratch()) {
        pages_file_t *pf = pages_open_locked(job->stem);
        if (pf) {
            job->info.pages_wide = pf->pages_wide;
            job->info.num_levels = pf->num_levels;
            int got = 0;
            size_t stride = job->plane == SH_PAGES_SURFACE ? sizeof(sh_pages_tile) : PAGE_FULL * PAGE_FULL * 4u;
            for (unsigned i = 0; i < job->count; ++i) {
                unsigned char *dst = job->out_tiles + i * stride;
                memset(dst, 0, stride);
                if (pages_decode_tile_ex_locked(pf, job->level, job->pairs[i * 2u], job->pairs[i * 2u + 1u],
                                                job->plane, 0, dst, &job->info.has_pbr)) got++;
            }
            job->decoded = got;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

static int megapreview_read_pages(const char *stem, int level, const uint32_t *px_py_pairs, unsigned count,
                                  int plane, unsigned char *out_tiles, sh_pages_info *out_info)
{
    if (!stem || !stem[0] || !g_atlas) return 0;
    if (!px_py_pairs || count == 0) {
        int ok = 0;
        AcquireSRWLockExclusive(&g_lock);
        pages_file_t *pf = pages_open_locked(stem);
        if (pf) {
            if (out_info) { out_info->pages_wide = pf->pages_wide; out_info->num_levels = pf->num_levels; }
            ok = 1;
        }
        ReleaseSRWLockExclusive(&g_lock);
        return ok;
    }
    if (!out_tiles) return -1;
    pages_read_job job;
    memset(&job, 0, sizeof job);
    job.stem = stem; job.level = level; job.pairs = px_py_pairs;
    job.count = count; job.plane = plane; job.out_tiles = out_tiles;
    HANDLE t = CreateThread(NULL, 8u << 20, megapreview_pages_thread, &job, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return -1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    if (out_info && job.decoded >= 0) *out_info = job.info;
    return job.decoded;
}

/* ---- Bounded PBR channel reader for Material and FX Workbench stages (vt_channel.h) ---- */

typedef struct {
    const char         *material;
    const char         *pages_stem;
    int                 plane;
    unsigned            max_edge;
    unsigned char      *rgba;
    unsigned            w, h;
    sh_vt_channel_info  info;
    int                 result;
} vt_channel_job;

static void megapreview_vt_pages_locked(vt_channel_job *job)
{
    pages_file_t *pf = pages_open_locked(job->pages_stem);
    if (!pf) { job->result = 0; return; }
    job->info.available = 1;
    job->info.is_pages = 1;
    job->info.rect[0] = 0; job->info.rect[1] = 0;
    job->info.rect[2] = (int)(pf->pages_wide * PAGE_CORE);
    job->info.rect[3] = (int)(pf->pages_wide * PAGE_CORE);
    job->result = -1;

    int level = (int)pf->num_levels - 1;
    unsigned grid = 1u;
    while (level > 0 && (grid * 2u * PAGE_CORE) <= job->max_edge &&
           (uint64_t)grid * grid * 4u * PAGE_CORE * PAGE_CORE * 4u <= SH_ASSET_PNG_MAX_RAW) {
        level--;
        grid *= 2u;
    }
    unsigned cw = grid * PAGE_CORE, ch = grid * PAGE_CORE;
    unsigned char *canvas = (unsigned char *)calloc((size_t)cw * ch, 4u);
    unsigned char *tile = (unsigned char *)malloc((size_t)PAGE_FULL * PAGE_FULL * 4u);
    if (!canvas || !tile) { free(canvas); free(tile); return; }

    int got = 0, has_pbr = 0;
    for (unsigned j = 0; j < grid; ++j) {
        for (unsigned i = 0; i < grid; ++i) {
            if (!pages_decode_tile_ex_locked(pf, level, i, j, job->plane, 1, tile, &has_pbr)) continue;
            for (unsigned row = 0; row < PAGE_CORE; ++row) {
                const unsigned char *src = tile + ((size_t)(row + PAGE_BORDER) * PAGE_FULL + PAGE_BORDER) * 4u;
                memcpy(canvas + (((size_t)(j * PAGE_CORE + row) * cw) + i * PAGE_CORE) * 4u,
                       src, PAGE_CORE * 4u);
            }
            got++;
        }
    }
    free(tile);
    if (!got) { free(canvas); return; }
    if (!has_pbr && job->plane != SH_VT_PLANE_ALBEDO) {
        free(canvas);
        job->result = 0;
        return;
    }
    job->rgba = canvas;
    job->w = cw;
    job->h = ch;
    job->result = 1;
}

static DWORD WINAPI megapreview_vt_channel_thread(LPVOID arg)
{
    vt_channel_job *job = (vt_channel_job *)arg;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_atlas || !megapreview_alloc_scratch()) {
        job->result = 0;
    } else if (job->pages_stem && job->pages_stem[0]) {
        megapreview_vt_pages_locked(job);
    } else if (job->material && job->material[0] && megapreview_load_rects()) {
        extract_job ej;
        memset(&ej, 0, sizeof ej);
        ej.name = job->material;
        ej.plane = job->plane;
        ej.max_edge = job->max_edge;
        megapreview_extract_locked(&ej);
        job->result = ej.result;
        if (ej.result == 1) {
            job->rgba = ej.rgba;
            job->w = ej.w;
            job->h = ej.h;
            job->info.available = 1;
            job->info.is_pages = 0;
            memcpy(job->info.rect, ej.rect, sizeof job->info.rect);
        }
    } else {
        job->result = 0;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

static int megapreview_read_vt_channel(const char *material, const char *pages_stem, int plane,
                                       unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                                       sh_vt_channel_info *out_info)
{
    if (out_info) memset(out_info, 0, sizeof *out_info);
    if (rgba) *rgba = NULL;
    if (w) *w = 0;
    if (h) *h = 0;
    if (!g_atlas || plane < 0 || plane > 4) return 0;

    if (!rgba) {
        int ok = 0;
        AcquireSRWLockExclusive(&g_lock);
        if (pages_stem && pages_stem[0]) {
            pages_file_t *pf = pages_open_locked(pages_stem);
            if (pf) {
                ok = 1;
                if (out_info) {
                    out_info->available = 1;
                    out_info->is_pages = 1;
                    out_info->rect[2] = (int)(pf->pages_wide * PAGE_CORE);
                    out_info->rect[3] = (int)(pf->pages_wide * PAGE_CORE);
                }
            }
        } else if (material && material[0] && megapreview_load_rects()) {
            const vmtr_rect *r = megapreview_find(material);
            if (r && r->w && r->h) {
                ok = 1;
                if (out_info) {
                    out_info->available = 1;
                    out_info->is_pages = 0;
                    out_info->rect[0] = (int)r->x; out_info->rect[1] = (int)r->y;
                    out_info->rect[2] = (int)r->w; out_info->rect[3] = (int)r->h;
                }
            }
        }
        ReleaseSRWLockExclusive(&g_lock);
        return ok;
    }

    vt_channel_job job;
    memset(&job, 0, sizeof job);
    job.material = material;
    job.pages_stem = pages_stem;
    job.plane = plane;
    job.max_edge = max_edge ? max_edge : 512u;
    HANDLE t = CreateThread(NULL, 8u << 20, megapreview_vt_channel_thread, &job,
                            STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return -1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    if (job.result == 1) {
        *rgba = job.rgba;
        if (w) *w = job.w;
        if (h) *h = job.h;
        if (out_info) *out_info = job.info;
    }
    return job.result;
}

static int megapreview_produce_pages(const char *name, const char *stem, unsigned long generation)
{
    ULONGLONG started = GetTickCount64();
    pages_file_t *pf = pages_open_locked(stem);
    if (!pf) return SH_PREVIEW_FAILED;
    int level = pf->num_levels >= 2u ? (int)pf->num_levels - 2 : 0;
    unsigned grid = pf->pages_wide >> level;
    if (!grid || grid > 2u) { level = (int)pf->num_levels - 1; grid = 1u; }

    unsigned cw = grid * PAGE_CORE, ch = grid * PAGE_CORE;
    unsigned char *canvas = (unsigned char *)calloc((size_t)cw * ch, 4);
    unsigned char *tile = (unsigned char *)malloc(PAGE_FULL * PAGE_FULL * 4u);
    if (!canvas || !tile) { free(canvas); free(tile); return SH_PREVIEW_FAILED; }

    int got = 0;
    for (unsigned j = 0; j < grid; ++j) {
        for (unsigned i = 0; i < grid; ++i) {
            if (!pages_decode_tile_locked(pf, level, i, j, 0, tile)) continue;
            for (unsigned row = 0; row < PAGE_CORE; ++row) {
                const unsigned char *src = tile + ((size_t)(row + PAGE_BORDER) * PAGE_FULL + PAGE_BORDER) * 4u;
                memcpy(canvas + (((size_t)(j * PAGE_CORE + row) * cw) + i * PAGE_CORE) * 4u,
                       src, PAGE_CORE * 4u);
            }
            got++;
        }
    }
    free(tile);
    if (!got) { free(canvas); return SH_PREVIEW_FAILED; }

    int published = sh_preview_publish(generation, canvas, cw, ch);
    char line[360];
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "megapreview: .pages '%s' (%s.pages): mip L%d, %ux%u pages, %d decoded -> %ux%u in %llu ms",
                name, stem, level, grid, grid, got, cw, ch,
                (unsigned long long)(GetTickCount64() - started));
    backend_log(line);
    free(canvas);
    return published;
}

/* The one event-driven worker owns the decode scratch, allocating it per atlas request and releasing it after 30 s
 * idle. Returns SH_PREVIEW_* and, on failure, the reason the Assets tab shows in *why. */
static int megapreview_service_request(const char *want, unsigned long generation, int kind,
                                       const char **why)
{
    /* A catalog-typed Image is already the final resource. It must not load or search VMTR, and
     * it must not be captured by a same-named Material record. */
    if (kind == SH_ASSET_IMAGE)
        return sh_imgpreview_produce_image(want, generation, why);

    AcquireSRWLockExclusive(&g_lock);
    int ok = SH_PREVIEW_FAILED;
    if (g_atlas && megapreview_load_rects() && megapreview_find(want) && megapreview_alloc_scratch())
        ok = megapreview_produce(want, generation);
    ReleaseSRWLockExclusive(&g_lock);
    if (ok != SH_PREVIEW_FAILED) return ok;

    /* Unique virtual texture (.pages) materials declare `landPageFile "<stem>"` and have no VMTR rect. */
    if (g_atlas) {
        unsigned char *decl = NULL;
        size_t dlen = 0;
        char stem[256] = "";
        if (sh_imgpreview_read_record(SH_ASSET_MATERIAL, want, 256u * 1024u, NULL, &decl, &dlen) == SH_IMGPREVIEW_READ_OK &&
            sh_megapreview_decl_pages_stem((const char *)decl, dlen, stem, sizeof stem)) {
            AcquireSRWLockExclusive(&g_lock);
            if (megapreview_alloc_scratch()) ok = megapreview_produce_pages(want, stem, generation);
            ReleaseSRWLockExclusive(&g_lock);
        }
        free(decl);
        if (ok != SH_PREVIEW_FAILED) return ok;
    }

    /* When the atlas declines, try the ordinary material/image resources outside this lock; that
     * producer owns separate scratch. */
    return sh_imgpreview_produce(want, generation, why);
}

static DWORD WINAPI megapreview_worker(LPVOID unused)
{
    (void)unused;

    for (;;) {
        DWORD wait = WaitForSingleObject(g_requestEvent, 30000);
        if (wait == WAIT_TIMEOUT) {
            AcquireSRWLockExclusive(&g_lock);
            megapreview_free_scratch();
            ReleaseSRWLockExclusive(&g_lock);
            continue;
        }
        if (wait != WAIT_OBJECT_0) break;

        unsigned long generation = 0;
        int kind = SH_PREVIEW_KIND_AUTO;
        const char *why = NULL;
        char *want = sh_preview_take_request(&generation, &kind);
        if (!want) continue;
        if (megapreview_service_request(want, generation, kind, &why) == SH_PREVIEW_FAILED)
            sh_preview_fail(generation, why);
        free(want);
    }
    return 0;
}

void sh_megapreview_wake(void)
{
    if (g_requestEvent) SetEvent(g_requestEvent);
}

int sh_megapreview_install(const sig_result *results, size_t n, const uint8_t *module_base)
{
    (void)module_base;
    if (InterlockedCompareExchange(&g_installed, 1, 0) != 0) return 0;
    megapreview_levels();

    /* Images and decl materials preview without the decoder; only the atlas route needs it. */
    g_decode = (decode_fn)sig_addr_by_name(results, n, "Mega2PageDecode");
    int dir = megapreview_vt_dir();
    g_atlas = g_decode && dir;
    if (!g_decode)
        backend_log("megapreview: Mega2PageDecode did not resolve; atlas materials have no preview");
    else if (!dir)
        backend_log("megapreview: <game>\\virtualtextures not found; atlas materials have no preview");

    g_requestEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_requestEvent) { backend_log("megapreview: request event failed; no asset previews"); return 0; }

    /* Reserve an 8 MB worker stack for the native decoder and recursive plane
     * codec.
     */
    HANDLE t = CreateThread(NULL, 8u << 20, megapreview_worker, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) {
        CloseHandle(g_requestEvent); g_requestEvent = NULL;
        backend_log("megapreview: the preview worker could not start; no asset previews");
        return 0;
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);

    if (g_atlas) {
        sh_asset_export_set_vt_reader(megapreview_extract);
        sh_asset_model_set_pages_reader(megapreview_read_pages);
        sh_vt_channel_set_reader(megapreview_read_vt_channel);
    }
    backend_log(g_atlas ? "megapreview: preview worker started, atlas route on"
                        : "megapreview: preview worker started, atlas route off");
    return 1;
}
