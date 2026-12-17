/* asset_stage_audio_test.c -- the Workbench audio stage through the ext 41 assets slot: event resolution over
 * synthetic Wwise v113 banks, a file package and an events catalog written to a temporary install (random
 * container, streamed and in-bank media, a silent source, a music-free miss, an English(US) PCM line, long media
 * that the WAV plan must downsample or cut), the IMA decoder against hand-computed samples, the peaks and the WAV
 * data URI. With doom=<game dir> every installed event is resolved and a spread of them decoded (read-only). */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/modpreview.h"

static int failures;
#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } \
} while (0)

static wchar_t g_root[MAX_PATH];
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_root; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }

/* ---- byte builder ---- */
typedef struct { unsigned char *p; size_t n, cap; } buf_t;
static void put(buf_t *b, const void *s, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        b->p = (unsigned char *)realloc(b->p, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void wu8(buf_t *b, unsigned v) { unsigned char c = (unsigned char)v; put(b, &c, 1); }
static void wu16(buf_t *b, unsigned v) { wu8(b, v & 0xFF); wu8(b, (v >> 8) & 0xFF); }
static void wu32(buf_t *b, uint32_t v) { wu16(b, v & 0xFFFF); wu16(b, v >> 16); }
static void wbe32(buf_t *b, uint32_t v) { wu8(b, v >> 24); wu8(b, (v >> 16) & 0xFF); wu8(b, (v >> 8) & 0xFF); wu8(b, v & 0xFF); }
static void wf32(buf_t *b, float f) { uint32_t v; memcpy(&v, &f, 4); wu32(b, v); }
static void wbef32(buf_t *b, float f) { uint32_t v; memcpy(&v, &f, 4); wbe32(b, v); }
static void chunk(buf_t *b, const char *tag, const buf_t *body) { put(b, tag, 4); wu32(b, (uint32_t)body->n); put(b, body->p, body->n); }

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) { unsigned char c = (unsigned char)*s; if (c >= 'A' && c <= 'Z') c += 32; h = (h * 16777619u) ^ c; }
    return h;
}

/* ---- Wwise objects (v113) ---- */
typedef struct { int vol, pitch, loop; float v, p; uint32_t l; uint32_t att; uint32_t parent; } node_t;
static void node(buf_t *b, const node_t *n)
{
    int count = (n->vol ? 1 : 0) + (n->pitch ? 1 : 0) + (n->loop ? 1 : 0);
    wu8(b, 0); wu8(b, 0);                 /* initial FX: no override, no slots */
    wu8(b, 0);                           /* attachment override */
    wu32(b, 0x9B8E862Fu);                /* bus */
    wu32(b, n->parent);
    wu8(b, 0);                           /* priority bits */
    wu8(b, (unsigned)count);
    if (n->vol) wu8(b, 0);
    if (n->pitch) wu8(b, 2);
    if (n->loop) wu8(b, 58);
    if (n->vol) wf32(b, n->v);
    if (n->pitch) wf32(b, n->p);
    if (n->loop) wu32(b, n->l);
    wu8(b, 0);                           /* ranged properties */
    if (n->att) { wu8(b, 0x09); wu8(b, 0x01); wu32(b, n->att); } else wu8(b, 0x00);
    wu8(b, 0);                           /* aux */
    wu8(b, 0); wu8(b, 0); wu16(b, 0); wu8(b, 0); wu8(b, 0);   /* advanced */
    wu32(b, 0);                          /* state groups */
    wu16(b, 0);                          /* RTPCs */
}
static void obj(buf_t *hirc, unsigned *count, unsigned type, const buf_t *body)
{
    wu8(hirc, type); wu32(hirc, (uint32_t)body->n); put(hirc, body->p, body->n);
    (*count)++;
}
static void sound(buf_t *hirc, unsigned *count, uint32_t id, uint32_t plugin, unsigned stream, uint32_t wem, const node_t *n)
{
    buf_t b = {0};
    wu32(&b, id); wu32(&b, plugin); wu8(&b, stream); wu32(&b, wem); wu32(&b, 0); wu8(&b, 0);
    if ((plugin & 0x0F) == 2) wu32(&b, 0);
    node(&b, n);
    obj(hirc, count, 2, &b); free(b.p);
}
static void ranseq(buf_t *hirc, unsigned *count, uint32_t id, unsigned mode, const uint32_t *kids, unsigned nkids)
{
    buf_t b = {0};
    node_t n = {0};
    n.vol = 1; n.v = -6.0f; n.loop = 1; n.l = 0;
    wu32(&b, id); node(&b, &n);
    wu16(&b, 1); wu16(&b, 0); wu16(&b, 0); wu32(&b, 0); wu32(&b, 0); wu32(&b, 0); wu16(&b, 1);
    wu8(&b, 0); wu8(&b, 0); wu8(&b, mode); wu8(&b, 0);
    wu32(&b, nkids);
    for (unsigned i = 0; i < nkids; i++) wu32(&b, kids[i]);
    wu16(&b, 0);
    obj(hirc, count, 5, &b); free(b.p);
}
static void action(buf_t *hirc, unsigned *count, uint32_t id, unsigned type, uint32_t target)
{
    buf_t b = {0};
    wu32(&b, id); wu16(&b, type); wu32(&b, target); wu8(&b, 0); wu8(&b, 0); wu8(&b, 0); wu8(&b, 4); wu32(&b, 0x1234);
    obj(hirc, count, 3, &b); free(b.p);
}
static void event(buf_t *hirc, unsigned *count, const char *name, const uint32_t *actions, unsigned n)
{
    buf_t b = {0};
    wu32(&b, fnv(name)); wu32(&b, n);
    for (unsigned i = 0; i < n; i++) wu32(&b, actions[i]);
    obj(hirc, count, 4, &b); free(b.p);
}
static void attenuation(buf_t *hirc, unsigned *count, uint32_t id)
{
    buf_t b = {0};
    wu32(&b, id); wu8(&b, 0);
    wu8(&b, 0); for (int i = 0; i < 6; i++) wu8(&b, 0xFF);
    wu8(&b, 1);                                  /* one curve */
    wu8(&b, 2); wu16(&b, 3);
    wf32(&b, 0.0f);    wf32(&b, 0.0f);   wu32(&b, 4);
    wf32(&b, 100.0f);  wf32(&b, 0.0f);   wu32(&b, 4);
    wf32(&b, 1000.0f); wf32(&b, -96.0f); wu32(&b, 4);
    wu16(&b, 0);
    obj(hirc, count, 14, &b); free(b.p);
}

/* ---- media ---- */
/* Mono Wwise IMA, `blocks` blocks: predictor 1000 + 7 * block, step index 0, every nibble 1, so each block decodes
 * to start, start + 2, ..., start + 126 (delta ((2*1+1)*7)>>3 = 2, index stays 0). Stereo: right is -left. */
static void ima_wem(buf_t *w, int channels, uint32_t rate, unsigned blocks)
{
    buf_t d = {0}, f = {0};
    for (unsigned k = 0; k < blocks; k++)
        for (int c = 0; c < channels; c++) {
            int start = (int)(1000 + 7 * (k % 1000));
            if (c == 1) {
                /* right channel: predictor -start, nibble 9 (magnitude 1, negative) */
                wu16(&d, (unsigned)(uint16_t)(int16_t)(-start)); wu8(&d, 0); wu8(&d, 0);
                for (int i = 0; i < 32; i++) wu8(&d, 0x99);
            } else {
                wu16(&d, (unsigned)start); wu8(&d, 0); wu8(&d, 0);
                for (int i = 0; i < 32; i++) wu8(&d, 0x11);
            }
        }
    wu16(&f, 2); wu16(&f, (unsigned)channels); wu32(&f, rate); wu32(&f, rate * 36u * (unsigned)channels / 64u);
    wu16(&f, 36u * (unsigned)channels); wu16(&f, 4); wu16(&f, 6); wu16(&f, 0); wu32(&f, channels == 1 ? 4u : 3u);
    {
        buf_t body = {0};
        put(&body, "WAVE", 4);
        chunk(&body, "fmt ", &f);
        chunk(&body, "data", &d);
        put(w, "RIFF", 4); wu32(w, (uint32_t)body.n); put(w, body.p, body.n);
        free(body.p);
    }
    free(d.p); free(f.p);
}
static void pcm_wem_val(buf_t *w, unsigned frames, int16_t amp)
{
    buf_t d = {0}, f = {0}, body = {0};
    for (unsigned i = 0; i < frames; i++) wu16(&d, (unsigned)(uint16_t)(int16_t)(i % 2 ? -amp : amp));
    wu16(&f, 1); wu16(&f, 1); wu32(&f, 24000); wu32(&f, 48000); wu16(&f, 2); wu16(&f, 16);
    put(&body, "WAVE", 4); chunk(&body, "fmt ", &f); chunk(&body, "data", &d);
    put(w, "RIFF", 4); wu32(w, (uint32_t)body.n); put(w, body.p, body.n);
    free(d.p); free(f.p); free(body.p);
}
static void pcm_wem(buf_t *w, unsigned frames) { pcm_wem_val(w, frames, 16384); }

/* Non-RIFF impulse response blob: 4 float32 header params + float32 payload. */
static void ir_blob(buf_t *w)
{
    wf32(w, 0.5f); wf32(w, 800.0f); wf32(w, 8000.0f); wf32(w, 1.0f);
    for (int i = 0; i < 12; i++) wf32(w, 0.01f * (float)i);
}

/* Wwise Vorbis (0xFFFF) WEM: either embedded vorb (fmt 0x42) or standalone vorb (0x34) with packet granule. */
static void vorbis_wem(buf_t *w, int embedded, uint32_t rate, int channels, uint32_t samples)
{
    buf_t f = {0}, v = {0}, d = {0}, body = {0};
    wu16(&f, 0xFFFF); wu16(&f, (unsigned)channels); wu32(&f, rate); wu32(&f, 16000);
    wu16(&f, 0); wu16(&f, 0);
    if (embedded) {
        wu16(&f, 0x30); wu16(&f, 0); wu32(&f, channels == 1 ? 4u : 3u);
        wu32(&f, samples); wu32(&f, 0x0000004Au); wu32(&f, 0); wu32(&f, 0);
        wu32(&f, 0x10u); wu32(&f, 0x40u); wu32(&f, 0); wu32(&f, 0); wu32(&f, 0);
        wu32(&f, 0x12345678u); wu8(&f, 8); wu8(&f, 11);
        for (int i = 0; i < 0x50; i++) wu8(&d, 0);
        put(&body, "WAVE", 4); chunk(&body, "fmt ", &f); chunk(&body, "data", &d);
    } else {
        wu16(&f, 6); wu16(&f, 0); wu32(&f, channels == 1 ? 4u : 3u);
        wu32(&v, samples); wu32(&v, 0); wu32(&v, 0); wu32(&v, 0); wu32(&v, 0); wu32(&v, 0);
        wu32(&v, 0x08u); wu32(&v, 0x20u); wu32(&v, 0); wu32(&v, 0);
        wu32(&v, 0x87654321u); wu8(&v, 7); wu8(&v, 10); wu16(&v, 0); wu32(&v, 0);
        for (int i = 0; i < 0x20; i++) wu8(&d, 0);
        wu16(&d, 16); wu32(&d, 1024);   /* packet size + first granule */
        for (int i = 0; i < 16; i++) wu8(&d, 0);
        put(&body, "WAVE", 4); chunk(&body, "fmt ", &f); chunk(&body, "vorb", &v); chunk(&body, "data", &d);
    }
    put(w, "RIFF", 4); wu32(w, (uint32_t)body.n); put(w, body.p, body.n);
    free(f.p); free(v.p); free(d.p); free(body.p);
}

static void bank(buf_t *out, const buf_t *hirc, unsigned count, const uint32_t *ids, const buf_t *media, unsigned nmedia)
{
    buf_t bk = {0}, didx = {0}, data = {0}, hc = {0};
    wu32(&bk, 113); wu32(&bk, 0xABCDEF01u); wu32(&bk, 0); wu32(&bk, 0x2C1); wu32(&bk, 0); wu32(&bk, 0); wu32(&bk, 0); wu32(&bk, 0);
    chunk(out, "BKHD", &bk);
    if (nmedia) {
        for (unsigned i = 0; i < nmedia; i++) {
            while (data.n % 16) wu8(&data, 0);
            wu32(&didx, ids[i]); wu32(&didx, (uint32_t)data.n); wu32(&didx, (uint32_t)media[i].n);
            put(&data, media[i].p, media[i].n);
        }
        chunk(out, "DIDX", &didx);
        chunk(out, "DATA", &data);
    }
    wu32(&hc, count); put(&hc, hirc->p, hirc->n);
    chunk(out, "HIRC", &hc);
    free(bk.p); free(didx.p); free(data.p); free(hc.p);
}

static void package(buf_t *out, const uint32_t *ids, const buf_t *media, unsigned n)
{
    const uint32_t block = 16;
    buf_t lang = {0}, banks = {0}, streams = {0}, ext = {0}, data = {0};
    size_t header;
    wu32(&lang, 0); wu32(&banks, 0); wu32(&ext, 0);
    header = 28 + 4 + 4 + (4 + 20u * n) + 4;
    while (header % block) header++;
    wu32(&streams, n);
    for (unsigned i = 0; i < n; i++) {
        while ((header + data.n) % block) wu8(&data, 0);
        wu32(&streams, ids[i]); wu32(&streams, block); wu32(&streams, (uint32_t)media[i].n);
        wu32(&streams, (uint32_t)((header + data.n) / block)); wu32(&streams, 0);
        put(&data, media[i].p, media[i].n);
    }
    put(out, "AKPK", 4);
    wu32(out, (uint32_t)(20 + lang.n + banks.n + streams.n + ext.n));
    wu32(out, 1); wu32(out, (uint32_t)lang.n); wu32(out, (uint32_t)banks.n); wu32(out, (uint32_t)streams.n); wu32(out, (uint32_t)ext.n);
    put(out, lang.p, lang.n); put(out, banks.p, banks.n); put(out, streams.p, streams.n); put(out, ext.p, ext.n);
    while (out->n < header) wu8(out, 0);
    put(out, data.p, data.n);
    free(lang.p); free(banks.p); free(streams.p); free(ext.p); free(data.p);
}

static void lestr(buf_t *b, const char *s) { wu32(b, (uint32_t)strlen(s)); put(b, s, strlen(s)); }
static void catalog(buf_t *b)
{
    wbe32(b, 1);
    wbe32(b, fnv("play_test_sound"));
    lestr(b, "Play_Test_Sound"); lestr(b, "test/group/"); lestr(b, "World_SFX"); lestr(b, "att_test");
    wu8(b, 1); wu8(b, 1); wu8(b, 0); wu8(b, 0); wu8(b, 1);
    wbef32(b, 1.5f); wbef32(b, 2.0f); wbef32(b, 1000.0f);
    wbe32(b, 50); wbe32(b, 3);
    wbe32(b, 0); wbe32(b, 0); wbe32(b, 0);   /* bus, state and switch tables */
}

/* ---- fixture files ---- */
static void path_in(wchar_t *out, size_t cap, const wchar_t *leaf)
{
    _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\base\\sound\\soundbanks\\pc%ls%ls", g_root, leaf[0] ? L"\\" : L"", leaf);
}
static int write_leaf(const wchar_t *leaf, const buf_t *b)
{
    wchar_t p[MAX_PATH];
    DWORD put_n = 0;
    HANDLE h;
    path_in(p, MAX_PATH, leaf);
    h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, b->p, (DWORD)b->n, &put_n, NULL);
    CloseHandle(h);
    return put_n == (DWORD)b->n;
}

#define S_RAN   0x1000u
#define S_ONE   0x1001u
#define S_TWO   0x1002u
#define S_SIL   0x1003u
#define S_LONG  0x1004u
#define S_SLOW  0x1005u
#define S_VO    0x1006u
#define S_VOM   0x1007u
#define S_IR    0x1008u
#define S_VORBE 0x1009u
#define S_VORBS 0x100Au
#define ATT_ID  0x2000u
#define W_ONE   0x3001u
#define W_TWO   0x3002u
#define W_LONG  0x3004u
#define W_SLOW  0x3005u
#define W_VO    0x3006u
#define W_VO_EN 0x3007u
#define W_VO_FR 0x3008u
#define W_VO_AR 0x3009u
#define W_IR    0x300Au
#define W_VORBE 0x300Bu
#define W_VORBS 0x300Cu

static void make_install(void)
{
    wchar_t p[MAX_PATH];
    buf_t hirc = {0}, out = {0}, media[4] = {{0}}, pk[3] = {{0}}, cat = {0};
    buf_t vo = {0}, vohirc = {0}, vomedia[2] = {{0}};
    buf_t fr = {0}, frhirc = {0}, frmedia[1] = {{0}};
    buf_t ar = {0}, arhirc = {0}, armedia[1] = {{0}};
    unsigned count = 0, vocount = 0, frcount = 0, arcount = 0;
    uint32_t kids[2] = { S_ONE, S_TWO }, a;
    node_t n1 = {0}, n2 = {0}, plain = {0};
    const wchar_t *dirs[] = { L"\\base", L"\\base\\sound", L"\\base\\sound\\soundbanks", L"\\base\\sound\\soundbanks\\pc",
                              L"\\base\\sound\\soundbanks\\pc\\English(US)",
                              L"\\base\\sound\\soundbanks\\pc\\French(France)",
                              L"\\base\\sound\\soundbanks\\pc\\Arabic(Test)" };
    for (int i = 0; i < 7; i++) { _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls%ls", g_root, dirs[i]); CreateDirectoryW(p, NULL); }

    n1.vol = 1; n1.v = -3.0f; n1.pitch = 1; n1.p = 100.0f; n1.att = ATT_ID; n1.parent = S_RAN;
    n2.parent = S_RAN;
    attenuation(&hirc, &count, ATT_ID);
    sound(&hirc, &count, S_ONE, 0x00020001u, 0, W_ONE, &n1);
    sound(&hirc, &count, S_TWO, 0x00020001u, 2, W_TWO, &n2);
    ranseq(&hirc, &count, S_RAN, 0, kids, 2);
    sound(&hirc, &count, S_SIL, 0x00650002u, 0, 0, &plain);
    sound(&hirc, &count, S_LONG, 0x00020001u, 2, W_LONG, &plain);
    sound(&hirc, &count, S_SLOW, 0x00020001u, 2, W_SLOW, &plain);
    sound(&hirc, &count, S_IR, 0x00020001u, 0, W_IR, &plain);
    sound(&hirc, &count, S_VORBE, 0x00040001u, 0, W_VORBE, &plain);
    sound(&hirc, &count, S_VORBS, 0x00040001u, 0, W_VORBS, &plain);
    action(&hirc, &count, 0x4001, 0x0403, S_RAN);  a = 0x4001; event(&hirc, &count, "play_test_sound", &a, 1);
    action(&hirc, &count, 0x4002, 0x0403, S_ONE);  a = 0x4002; event(&hirc, &count, "play_single", &a, 1);
    action(&hirc, &count, 0x4003, 0x0403, S_SIL);  a = 0x4003; event(&hirc, &count, "play_silent", &a, 1);
    action(&hirc, &count, 0x4004, 0x0403, S_LONG); a = 0x4004; event(&hirc, &count, "play_long", &a, 1);
    action(&hirc, &count, 0x4005, 0x0403, S_SLOW); a = 0x4005; event(&hirc, &count, "play_slow", &a, 1);
    action(&hirc, &count, 0x4006, 0x0103, S_ONE);  a = 0x4006; event(&hirc, &count, "stop_single", &a, 1);
    action(&hirc, &count, 0x4007, 0x0403, S_ONE);  a = 0x4007; event(&hirc, &count, "pause_all", &a, 1);
    action(&hirc, &count, 0x4008, 0x0403, S_IR);   a = 0x4008; event(&hirc, &count, "play_plugin_ir", &a, 1);
    action(&hirc, &count, 0x4009, 0x0403, S_VORBE); a = 0x4009; event(&hirc, &count, "play_vorbis_emb", &a, 1);
    action(&hirc, &count, 0x400A, 0x0403, S_VORBS); a = 0x400A; event(&hirc, &count, "play_vorbis_sep", &a, 1);
    ima_wem(&media[0], 1, 48000, 2);
    ir_blob(&media[1]);
    vorbis_wem(&media[2], 1, 48000, 2, 96000);
    vorbis_wem(&media[3], 0, 44100, 1, 44100);
    {
        uint32_t ids[4] = { W_ONE, W_IR, W_VORBE, W_VORBS };
        bank(&out, &hirc, count, ids, media, 4);
    }
    CHECK(write_leaf(L"test.bnk", &out));

    ima_wem(&pk[0], 2, 44100, 3);
    ima_wem(&pk[1], 1, 48000, 40000);    /* 2,560,000 frames: mono 16-bit needs 5 MB, so the WAV halves the rate */
    ima_wem(&pk[2], 1, 8000, 40000);     /* 320 s at 8 kHz: no lower rate is allowed, so the WAV holds the start */
    {
        uint32_t ids[3] = { W_TWO, W_LONG, W_SLOW };
        buf_t pack = {0};
        package(&pack, ids, pk, 3);
        CHECK(write_leaf(L"streamed.pck", &pack));
        free(pack.p);
    }

    plain.vol = 1; plain.v = 2.0f;
    sound(&vohirc, &vocount, S_VO, 0x00010001u, 0, W_VO, &plain);
    action(&vohirc, &vocount, 0x4010, 0x0403, S_VO); a = 0x4010; event(&vohirc, &vocount, "play_vo_line", &a, 1);
    sound(&vohirc, &vocount, S_VOM, 0x00010001u, 0, W_VO_EN, &plain);
    action(&vohirc, &vocount, 0x4011, 0x0403, S_VOM); a = 0x4011; event(&vohirc, &vocount, "play_vo_multi", &a, 1);
    pcm_wem(&vomedia[0], 2400);
    pcm_wem_val(&vomedia[1], 1200, 12000);
    {
        uint32_t ids[2] = { W_VO, W_VO_EN };
        bank(&vo, &vohirc, vocount, ids, vomedia, 2);
    }
    CHECK(write_leaf(L"English(US)\\vo.bnk", &vo));

    /* French and Arabic (alphabetically before English) copies of play_vo_multi sharing S_VOM with per-locale WEMs. */
    sound(&frhirc, &frcount, S_VOM, 0x00010001u, 0, W_VO_FR, &plain);
    action(&frhirc, &frcount, 0x4011, 0x0403, S_VOM); a = 0x4011; event(&frhirc, &frcount, "play_vo_multi", &a, 1);
    pcm_wem_val(&frmedia[0], 1200, 6000);
    {
        uint32_t ids[1] = { W_VO_FR };
        bank(&fr, &frhirc, frcount, ids, frmedia, 1);
    }
    CHECK(write_leaf(L"French(France)\\vo.bnk", &fr));

    sound(&arhirc, &arcount, S_VOM, 0x00010001u, 0, W_VO_AR, &plain);
    action(&arhirc, &arcount, 0x4011, 0x0403, S_VOM); a = 0x4011; event(&arhirc, &arcount, "play_vo_multi", &a, 1);
    pcm_wem_val(&armedia[0], 1200, 3000);
    {
        uint32_t ids[1] = { W_VO_AR };
        bank(&ar, &arhirc, arcount, ids, armedia, 1);
    }
    CHECK(write_leaf(L"Arabic(Test)\\vo.bnk", &ar));

    catalog(&cat);
    CHECK(write_leaf(L"soundbanksinfo.events", &cat));
    free(hirc.p); free(out.p);
    for (int i = 0; i < 4; i++) free(media[i].p);
    free(pk[0].p); free(pk[1].p); free(pk[2].p); free(cat.p);
    free(vo.p); free(vohirc.p); free(vomedia[0].p); free(vomedia[1].p);
    free(fr.p); free(frhirc.p); free(frmedia[0].p);
    free(ar.p); free(arhirc.p); free(armedia[0].p);
}
static void remove_install(void)
{
    const wchar_t *leaves[] = { L"test.bnk", L"streamed.pck", L"English(US)\\vo.bnk", L"French(France)\\vo.bnk",
                                L"Arabic(Test)\\vo.bnk", L"soundbanksinfo.events" };
    const wchar_t *dirs[] = { L"\\base\\sound\\soundbanks\\pc\\English(US)",
                              L"\\base\\sound\\soundbanks\\pc\\French(France)",
                              L"\\base\\sound\\soundbanks\\pc\\Arabic(Test)",
                              L"\\base\\sound\\soundbanks\\pc",
                              L"\\base\\sound\\soundbanks", L"\\base\\sound", L"\\base", L"" };
    wchar_t p[MAX_PATH];
    for (int i = 0; i < 6; i++) { path_in(p, MAX_PATH, leaves[i]); DeleteFileW(p); }
    for (int i = 0; i < 8; i++) { _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls%ls", g_root, dirs[i]); RemoveDirectoryW(p); }
}

/* ---- slot calls ---- */
static char *slot(int op, int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = op; call.kind = kind; call.name = name; call.stage = "audio"; call.action = action; call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}
static char *info(const char *name, int *ok) { return slot(SH_ASSETS_INSPECT, SH_ASSET_SOUND, name, "info", NULL, ok); }
static char *wave(const char *name, const char *args, int *ok) { return slot(SH_ASSETS_INSPECT, SH_ASSET_SOUND, name, "waveform", args, ok); }

/* The number after "key": in json (first occurrence), or NAN. */
static double num(const char *json, const char *key)
{
    char pat[96];
    const char *p;
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "\"%s\":", key);
    p = json ? strstr(json, pat) : NULL;
    return p ? atof(p + strlen(pat)) : NAN;
}

static int b64v(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}
/* Decodes the "wav" data URI of a waveform reply into a malloc'd buffer. */
static unsigned char *wav_of(const char *json, size_t *len)
{
    const char *p = json ? strstr(json, "\"wav\":\"data:audio/wav;base64,") : NULL, *e;
    unsigned char *out;
    size_t n = 0;
    *len = 0;
    if (!p) return NULL;
    p += strlen("\"wav\":\"data:audio/wav;base64,");
    e = strchr(p, '"');
    if (!e) return NULL;
    out = (unsigned char *)malloc((size_t)(e - p) / 4 * 3 + 3);
    for (const char *q = p; q + 3 < e; q += 4) {
        int a = b64v(q[0]), b = b64v(q[1]), c = q[2] == '=' ? 0 : b64v(q[2]), d = q[3] == '=' ? 0 : b64v(q[3]);
        out[n++] = (unsigned char)((a << 2) | (b >> 4));
        if (q[2] != '=') out[n++] = (unsigned char)((b << 4) | (c >> 2));
        if (q[3] != '=') out[n++] = (unsigned char)((c << 6) | d);
    }
    *len = n;
    return out;
}
static int16_t sample_at(const unsigned char *wav, size_t i) { return (int16_t)(wav[44 + 2 * i] | (wav[45 + 2 * i] << 8)); }

static void check_synthetic(void)
{
    int ok = 0;
    char *out;
    size_t wl = 0;
    unsigned char *w;

    out = slot(SH_ASSETS_STAGES, 0, NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "{\"id\":\"audio\",\"actions\":[\"info\",\"waveform\"]}"));
    sh_iface_text_free(out);

    /* A random container of two media sources, one in the bank and one streamed from the package. */
    out = info("play_test_sound", &ok);
    CHECK(ok && out);
    CHECK(out && strstr(out, "\"event\":\"Play_Test_Sound\""));
    CHECK(out && num(out, "eventId") == (double)fnv("play_test_sound"));
    CHECK(out && strstr(out, "\"banks\":[\"test.bnk\"]") && strstr(out, "\"found\":true") && strstr(out, "\"pick\":\"random\""));
    CHECK(out && num(out, "variantTotal") == 2 && strstr(out, "\"containerLoop\":1"));
    CHECK(out && strstr(out, "\"target\":{\"volume\":-6,\"pitch\":null,\"loop\":0}"));
    CHECK(out && strstr(out, "{\"index\":0,\"wemId\":12289,\"codec\":\"Wwise IMA ADPCM\",\"stream\":\"bank\",\"container\":\"test.bnk\""));
    CHECK(out && strstr(out, "\"volume\":-3,\"pitch\":100,\"loop\":null"));
    CHECK(out && strstr(out, "{\"index\":1,\"wemId\":12290,\"codec\":\"Wwise IMA ADPCM\",\"stream\":\"streamed\",\"container\":\"streamed.pck\""));
    CHECK(out && strstr(out, "\"catalog\":{\"group\":\"test/group/\",\"bus\":\"World_SFX\",\"attenuation\":\"att_test\",\"looping\":true,\"isSfx\":true,\"is2d\":false,\"streaming\":true"));
    CHECK(out && num(out, "durationMin") == 1.5 && num(out, "priority") == 50 && num(out, "limit") == 3);
    CHECK(out && strstr(out, "\"attenuation\":{\"id\":8192,\"minDistance\":100,\"maxDistance\":1000,\"points\":[[0,0],[100,0],[1000,-96]]}"));
    CHECK(out && strstr(out, "\"decl\":null"));
    sh_iface_text_free(out);

    /* A decl spelling (path, extension, capitals) names the same event, as the engine converts it. */
    out = info("Sounds/Test/Test_Sound.decl", &ok);
    CHECK(ok && out && strstr(out, "\"event\":\"Play_Test_Sound\"") && num(out, "variantTotal") == 2);
    sh_iface_text_free(out);

    /* A single sound; a Stop event plays nothing; a synthesized source has no media; a miss is reported. */
    out = info("play_single", &ok);
    CHECK(ok && out && strstr(out, "\"pick\":\"single\"") && num(out, "variantTotal") == 1 && strstr(out, "\"catalog\":null"));
    sh_iface_text_free(out);
    out = info("stop_single", &ok);
    CHECK(ok && out && strstr(out, "\"found\":true") && num(out, "actions") == 0 && strstr(out, "\"variants\":[]"));
    sh_iface_text_free(out);
    out = info("play_silent", &ok);
    CHECK(ok && out && num(out, "silentSources") == 1 && strstr(out, "\"variants\":[]"));
    sh_iface_text_free(out);
    out = wave("play_silent", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This sound's event plays no recorded audio.") == 0);
    sh_iface_text_free(out);
    /* An event row is its own event whatever it is called; a slash or a miss falls back to the decl rule. */
    out = info("Pause_All", &ok);
    CHECK(ok && out && strstr(out, "\"event\":\"Pause_All\"") && strstr(out, "\"found\":true") && strstr(out, "\"pick\":\"single\""));
    sh_iface_text_free(out);
    out = info("sounds/pause_all", &ok);
    CHECK(ok && out && strstr(out, "\"event\":\"play_pause_all\"") && strstr(out, "\"found\":false"));
    sh_iface_text_free(out);
    out = info("play_missing", &ok);
    CHECK(ok && out && strstr(out, "\"found\":false") && strstr(out, "\"pick\":\"none\"") && strstr(out, "\"banks\":[]"));
    sh_iface_text_free(out);
    out = wave("play_missing", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This sound names no event in the game's sound banks.") == 0);
    sh_iface_text_free(out);

    /* Variant 0: mono IMA in the bank. Block k decodes to 1000 + 7k, then +2 per frame. */
    out = wave("play_test_sound", "{\"variant\":0,\"buckets\":64}", &ok);
    CHECK(ok && out && strstr(out, "\"decoded\":true") && num(out, "sampleRate") == 48000 && num(out, "channels") == 1);
    CHECK(out && num(out, "frames") == 128 && strstr(out, "\"container\":\"test.bnk\"") && strstr(out, "\"partial\":false"));
    /* Bucket 0 holds frames 1000 and 1002, bucket 1 frames 1004 and 1006 (of 32768). */
    CHECK(out && strstr(out, "\"peaks\":{\"count\":64,\"min\":[0.031,0.031,") && strstr(out, "\"max\":[0.031,0.031,"));
    CHECK(out && num(out, "wavRate") == 48000 && num(out, "wavChannels") == 1 && num(out, "wavBytes") == 44 + 256);
    w = wav_of(out, &wl);
    CHECK(w && wl == 300 && !memcmp(w, "RIFF", 4) && !memcmp(w + 8, "WAVEfmt ", 8) && !memcmp(w + 36, "data", 4));
    CHECK(w && sample_at(w, 0) == 1000 && sample_at(w, 1) == 1002 && sample_at(w, 63) == 1126 && sample_at(w, 64) == 1007 && sample_at(w, 127) == 1133);
    free(w);
    sh_iface_text_free(out);

    /* Variant 1: stereo IMA streamed from the package; right is the negative of left. */
    out = wave("play_test_sound", "{\"variant\":1}", &ok);
    CHECK(ok && out && strstr(out, "\"container\":\"streamed.pck\"") && strstr(out, "\"stream\":\"streamed\""));
    CHECK(out && num(out, "channels") == 2 && num(out, "sampleRate") == 44100 && num(out, "frames") == 192 && num(out, "wavChannels") == 2);
    CHECK(out && strstr(out, "\"peaks\":{\"count\":1024,"));
    w = wav_of(out, &wl);
    CHECK(w && wl == 44 + 192 * 4 && sample_at(w, 0) == 1000 && sample_at(w, 1) == -1000 && sample_at(w, 2) == 1002 && sample_at(w, 3) == -1002);
    free(w);
    sh_iface_text_free(out);

    out = wave("play_test_sound", "{\"variant\":5}", &ok);
    CHECK(!ok && out && strcmp(out, "That variant is not part of this sound.") == 0);
    sh_iface_text_free(out);

    /* Long media: 53 s mono at 48 kHz does not fit 4 MiB, so the WAV is mono at 24 kHz and still whole. */
    out = wave("play_long", NULL, &ok);
    CHECK(ok && out && num(out, "frames") == 2560000 && num(out, "wavRate") == 24000 && num(out, "wavChannels") == 1);
    CHECK(out && num(out, "wavBytes") <= 4.0 * 1024 * 1024 && fabs(num(out, "wavSeconds") - num(out, "duration")) < 0.01);
    w = wav_of(out, &wl);
    /* Each output sample averages two input frames: (1000 + 1002) / 2. */
    CHECK(w && sample_at(w, 0) == 1001 && sample_at(w, 1) == 1005);
    free(w);
    sh_iface_text_free(out);

    /* 320 s at 8 kHz cannot go lower, so the WAV holds the opening 262 s. */
    out = wave("play_slow", NULL, &ok);
    CHECK(ok && out && num(out, "wavRate") == 8000 && num(out, "duration") == 320);
    CHECK(out && num(out, "wavSeconds") > 262 && num(out, "wavSeconds") < 263 && num(out, "wavBytes") <= 4.0 * 1024 * 1024);
    sh_iface_text_free(out);

    /* A PCM line in the language folder. */
    out = info("play_vo_line", &ok);
    CHECK(ok && out && strstr(out, "\"banks\":[\"English(US)/vo.bnk\"]") && strstr(out, "\"codec\":\"PCM\"") && strstr(out, "\"volume\":2,"));
    CHECK(out && strstr(out, "\"locale\":\"English(US)\"") && strstr(out, "\"indexedLocales\":[\"English(US)\",\"Arabic(Test)\",\"French(France)\"]"));
    sh_iface_text_free(out);
    out = wave("play_vo_line", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"PCM\"") && num(out, "sampleRate") == 24000 && num(out, "frames") == 2400 && num(out, "duration") == 0.1);
    CHECK(out && strstr(out, "\"locale\":\"English(US)\"") && strstr(out, "\"kind\":\"audio\""));
    CHECK(out && strstr(out, "\"max\":[0.5,"));
    w = wav_of(out, &wl);
    CHECK(w && sample_at(w, 0) == 16384 && sample_at(w, 1) == -16384);
    free(w);
    sh_iface_text_free(out);

    /* Multi-locale VO event: English(US) stays default even when Arabic(Test) sorts before it alphabetically. */
    out = info("play_vo_multi", &ok);
    CHECK(ok && out && strstr(out, "\"banks\":[\"English(US)/vo.bnk\",\"Arabic(Test)/vo.bnk\",\"French(France)/vo.bnk\"]"));
    CHECK(out && strstr(out, "\"locale\":\"English(US)\""));
    CHECK(out && strstr(out, "\"locales\":[\"English(US)\",\"Arabic(Test)\",\"French(France)\"]"));
    sh_iface_text_free(out);
    out = wave("play_vo_multi", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"locale\":\"English(US)\"") && strstr(out, "\"container\":\"English(US)/vo.bnk\""));
    w = wav_of(out, &wl);
    CHECK(w && sample_at(w, 0) == 12000);
    free(w);
    sh_iface_text_free(out);
    out = wave("play_vo_multi", "{\"variant\":0,\"locale\":\"French(France)\"}", &ok);
    CHECK(ok && out && strstr(out, "\"locale\":\"French(France)\"") && strstr(out, "\"container\":\"French(France)/vo.bnk\""));
    w = wav_of(out, &wl);
    CHECK(w && sample_at(w, 0) == 6000);
    free(w);
    sh_iface_text_free(out);

    /* Non-RIFF plugin / impulse-response DIDX blob: structured metadata instead of opaque error. */
    out = wave("play_plugin_ir", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"kind\":\"plugin_data\"") && strstr(out, "\"decoded\":false"));
    CHECK(out && strstr(out, "\"pluginData\":{\"kind\":\"plugin_data\",\"subtype\":\"impulse_response\",\"bytes\":64"));
    CHECK(out && strstr(out, "\"headerFloats\":[0.5,800,8000,1]") && strstr(out, "Reverb impulse response"));
    sh_iface_text_free(out);
    out = wave("play_plugin_ir", "{\"wemId\":12298}", &ok);   /* W_IR = 0x300A = 12298 */
    CHECK(ok && out && strstr(out, "\"kind\":\"plugin_data\"") && strstr(out, "\"subtype\":\"impulse_response\""));
    sh_iface_text_free(out);

    /* Wwise Vorbis (0xFFFF): embedded vorb in fmt (0x42) and standalone vorb chunk with granule. */
    out = wave("play_vorbis_emb", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Wwise Vorbis\"") && strstr(out, "\"decoded\":false"));
    CHECK(out && num(out, "sampleRate") == 48000 && num(out, "channels") == 2 && num(out, "frames") == 96000 && num(out, "duration") == 2);
    CHECK(out && strstr(out, "\"vorbis\":{\"sampleCount\":96000,\"setupOffset\":16,\"audioOffset\":64,\"blocksize0\":256,\"blocksize1\":2048"));
    CHECK(out && strstr(out, "\"hasGranule\":false,\"embedded\":true"));
    sh_iface_text_free(out);
    out = wave("play_vorbis_sep", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Wwise Vorbis\"") && strstr(out, "\"decoded\":false"));
    CHECK(out && num(out, "sampleRate") == 44100 && num(out, "channels") == 1 && num(out, "frames") == 44100 && num(out, "duration") == 1);
    CHECK(out && strstr(out, "\"blocksize0\":128,\"blocksize1\":1024") && strstr(out, "\"hasGranule\":true,\"embedded\":false,\"firstGranule\":1024"));
    sh_iface_text_free(out);

    /* The install moves away: the stage says so, then finds it again. */
    {
        wchar_t keep[MAX_PATH];
        wcscpy_s(keep, MAX_PATH, g_root);
        wcscat_s(g_root, MAX_PATH, L"-gone");
        out = info("play_test_sound", &ok);
        CHECK(!ok && out && strcmp(out, "The game's sound banks could not be found.") == 0);
        sh_iface_text_free(out);
        wcscpy_s(g_root, MAX_PATH, keep);
        out = info("play_test_sound", &ok);
        CHECK(ok && out && num(out, "variantTotal") == 2);
        sh_iface_text_free(out);
    }
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_SOUND, "play_test_sound", "nope", NULL, &ok);
    CHECK(!ok && out && strstr(out, "no action named"));
    sh_iface_text_free(out);
}

/* ---- the installed game (read-only) ---- */
static void check_installed(const char *dir)
{
    wchar_t keep[MAX_PATH], events[MAX_PATH];
    unsigned char *raw = NULL;
    size_t len = 0, at = 4;
    unsigned count, resolved = 0, decl_dead = 0, with_media = 0, decoded = 0, tried = 0, slow = 0, localized = 0, fr_decoded = 0;
    ULONGLONG t0, worst = 0, first;
    int ok = 0;
    char *out;
    wcscpy_s(keep, MAX_PATH, g_root);
    MultiByteToWideChar(CP_UTF8, 0, dir, -1, g_root, MAX_PATH);
    _snwprintf_s(events, MAX_PATH, _TRUNCATE, L"%ls\\base\\sound\\soundbanks\\pc\\soundbanksinfo.events", g_root);
    {
        HANDLE h = CreateFileW(events, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        LARGE_INTEGER sz;
        DWORD got = 0;
        if (h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &sz) && sz.QuadPart < (1 << 26)) {
            raw = (unsigned char *)malloc((size_t)sz.QuadPart);
            if (raw && ReadFile(h, raw, (DWORD)sz.QuadPart, &got, NULL)) len = got;
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    CHECK(raw && len > 4);
    if (!raw || len <= 4) { free(raw); wcscpy_s(g_root, MAX_PATH, keep); return; }
    t0 = GetTickCount64();
    out = info("Play_gl_smoke_recharged_alert", &ok);
    first = GetTickCount64() - t0;
    CHECK(ok && out && strstr(out, "\"found\":true") && strstr(out, "\"catalog\":{"));
    CHECK(out && num(out, "indexedFiles") >= 107);
    CHECK(out && strstr(out, "\"indexedLocales\":[\"English(US)\",\"French(France)\",\"German\",\"Italian\",\"Japanese\",\"Polish\",\"Portuguese(Brazil)\",\"Russian\",\"Spanish(Mexico)\",\"Spanish(Spain)\"]"));
    sh_iface_text_free(out);

    /* Inspect all 17 non-RIFF DIDX plugin/impulse blobs shipped in doom_ambience.bnk / doom_effects.bnk. */
    {
        static const uint32_t ir_ids[17] = {
            881213u, 147632110u, 28968810u, 34230949u, 59904618u, 101336029u, 103650773u, 280502388u,
            320784072u, 468134466u, 549794241u, 606914820u, 810134381u, 858604703u, 873919184u, 875305838u,
            1003161333u
        };
        int ir_ok = 0;
        for (int k = 0; k < 17; k++) {
            char args[64];
            _snprintf_s(args, sizeof args, _TRUNCATE, "{\"wemId\":%u}", ir_ids[k]);
            char *wv = wave("doom_effects", args, &ok);
            if (ok && wv && strstr(wv, "\"kind\":\"plugin_data\"") && strstr(wv, "\"subtype\":\"impulse_response\"")) ir_ok++;
            sh_iface_text_free(wv);
        }
        CHECK(ir_ok == 17);
        printf("installed non-RIFF plugin/IR DIDX blobs: %d of 17 classified cleanly\n", ir_ok);
    }

    count = (unsigned)raw[0] << 24 | (unsigned)raw[1] << 16 | (unsigned)raw[2] << 8 | raw[3];
    for (unsigned i = 0; i < count && at + 4 < len; i++) {
        char name[256];
        uint32_t n;
        at += 4;
        n = raw[at] | raw[at + 1] << 8 | raw[at + 2] << 16 | (uint32_t)raw[at + 3] << 24;
        if (n >= sizeof name || at + 4 + n > len) break;
        memcpy(name, raw + at + 4, n); name[n] = 0;
        for (int s = 0; s < 4; s++) { uint32_t k = raw[at] | raw[at + 1] << 8 | raw[at + 2] << 16 | (uint32_t)raw[at + 3] << 24; at += 4 + k; }
        at += 25;
        out = info(name, &ok);
        if (ok && out && strstr(out, "\"found\":true")) resolved++;
        else if (ok && out && strstr(out, "\"isDecl\":true")) decl_dead++;   /* the decl's converted event is not filed */
        if (ok && out && strstr(out, "\"locale\":\"English(US)\"") && strstr(out, "\"French(France)\"")) {
            localized++;
            if (fr_decoded == 0) {
                char *fwv = wave(name, "{\"variant\":0,\"locale\":\"French(France)\"}", &ok);
                if (ok && fwv && strstr(fwv, "\"decoded\":true") && strstr(fwv, "\"locale\":\"French(France)\"")) fr_decoded++;
                sh_iface_text_free(fwv);
            }
        }
        if (ok && out && num(out, "variantTotal") > 0) {
            with_media++;
            /* Decode a spread of them: every 40th event with media. */
            if (with_media % 40 == 1) {
                char *wv;
                ULONGLONG w0 = GetTickCount64(), took;
                tried++;
                wv = wave(name, NULL, &ok);
                took = GetTickCount64() - w0;
                if (took > worst) worst = took;
                if (took > 500) slow++;
                if (ok && wv && strstr(wv, "\"decoded\":true") && num(wv, "duration") > 0 && strstr(wv, "\"wav\":\"data:audio/wav;base64,")) decoded++;
                else fprintf(stderr, "waveform of %s: %s\n", name, wv ? wv : "(none)");
                sh_iface_text_free(wv);
            }
        }
        sh_iface_text_free(out);
    }
    /* 7,649 catalog events on 13954591. Every event row is filed by a bank; the two Set_State_ rows are sound decls
     * the engine converts to play_set_state_..., which nothing files. All but the Stop / state events (no Play
     * source) resolve to media. */
    CHECK(count > 7000 && resolved + decl_dead == count && decl_dead <= 8 && with_media > 7300);
    CHECK(tried > 150 && decoded == tried);
    CHECK(localized > 100 && fr_decoded == 1);
    CHECK(slow == 0);
    printf("installed sound banks: %u catalog events, %u filed by a bank, %u decls whose converted event is not "
           "filed, %u with media, %u multi-locale VO events (French decode %u); %u of %u decoded (slowest %llu ms); first request with the index build %llu ms\n",
           count, resolved, decl_dead, with_media, localized, fr_decoded, decoded, tried, worst, first);
    free(raw);
    wcscpy_s(g_root, MAX_PATH, keep);
}

/* Local previews must resolve the original event and media in the selected
 * bank, without leaking into subsequent requests against the install. */
static void check_mod_files(void)
{
    wchar_t dir[MAX_PATH];
    char folder[4 * MAX_PATH], args[512];
    mu_disk_file files[] = {{"test.bnk",0,NULL}, {"sounds/test_sound.decl",0,NULL}};
    int ok;
    path_in(dir, MAX_PATH, L"");
    CHECK(WideCharToMultiByte(CP_UTF8,0,dir,-1,folder,sizeof folder,NULL,NULL)>0);
    sh_modpreview_install();
    unsigned generation = sh_modpreview_publish(folder,files,2);
    CHECK(generation != 0);
    sprintf_s(args,sizeof args,"{\"modPreview\":%u,\"modFile\":\"test.bnk\",\"modList\":1}",generation);
    char *out = slot(SH_ASSETS_INSPECT,SH_ASSET_SOUND,"test.bnk","info",args,&ok);
    CHECK(ok && out && strstr(out,"sounds/test_sound.decl") && num(out,"clips")==4);
    sh_iface_text_free(out);
    sprintf_s(args,sizeof args,"{\"modPreview\":%u,\"modFile\":\"test.bnk\",\"modItem\":%u,\"variant\":0}",generation,fnv("play_test_sound"));
    out = wave("test_sound",args,&ok);
    CHECK(ok && out && strstr(out,"\"decoded\":true") && num(out,"sampleRate")==48000);
    sh_iface_text_free(out);
    CHECK(!sh_asset_source);
    sh_modpreview_publish(NULL,NULL,0);
    out = wave("test_sound",args,&ok);
    CHECK(!ok && out && strstr(out,"Reopen Files"));
    sh_iface_text_free(out);
    sprintf_s(args,sizeof args,"{\"modPreview\":%u,\"modFile\":\"../test.bnk\",\"modList\":1}",
              sh_modpreview_publish(folder,files,2));
    out=slot(SH_ASSETS_INSPECT,SH_ASSET_SOUND,"test.bnk","info",args,&ok);
    CHECK(!ok);
    sh_iface_text_free(out);
    sh_modpreview_publish(NULL,NULL,0);
    out=info("play_test_sound",&ok);
    CHECK(ok && out && num(out,"variantTotal")==2);
    sh_iface_text_free(out);

    int rect[4]; char family[64];
    const char *decl="{\nlandpagefile \"virtual-textures/metal\"\nvirtualmapping { 0.25, 0.125, 0.5, 0.25 }\n}";
    CHECK(sh_asset_material_rect(decl,strlen(decl),family,sizeof family,rect));
    CHECK(!strcmp(family,"virtual-textures/metal") && rect[0]==122880 && rect[3]==30720);
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsaudst-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    make_install();
    check_synthetic();
    check_mod_files();
    remove_install();
    sh_imgpreview_shutdown();

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed sound banks: skipped (no -Doom)\n");

    if (failures) { fprintf(stderr, "asset_stage_audio_test: %d failure(s)\n", failures); return 1; }
    puts("asset_stage_audio_test: OK");
    return 0;
}
