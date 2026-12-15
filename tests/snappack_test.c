/* Synthetic quantized planes exercise both sides of the VLC boundary.
 * No engine, installed mod, or external fixture is required. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snappack_internal.h"
#include "snappack_vlc.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
enum { HDR = 368, CELLS = 349527, CAP = 4*1024*1024 };

static uint32_t random_word(void)
{
    static uint32_t seed = 426729u;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static uint32_t checksum(const uint8_t *p, size_t n)
{
    uint32_t v = ~0u;
    while (n--) {
        v ^= *p++;
        for (int i = 0; i < 8; i++) v = (v>>1) ^ ((v&1) ? 0xedb88320 : 0);
    }
    return ~v;
}

static void make_plane(spk_plane *p, int dense)
{
    memset(p,0,sizeof *p);
    for (unsigned m = 0; m < 256; m++) {
        p->low[m][0] = (int16_t)((int)(random_word()%2048)-1024);
        if (!dense && m%4 != 3) continue;
        for (unsigned i = 1; i < 16; i++) if (random_word()&1)
            p->low[m][i] = (int16_t)((int)(random_word()%79)-39);
        p->cbp[m] = (uint16_t)random_word();
        for (unsigned bits = p->cbp[m]; bits; bits &= bits-1) {
            int pos = 0;
            do {
                unsigned run = random_word()%(15-pos);
                unsigned mag = random_word()%9 ? random_word()%4 : random_word()%1024;
                pos += run+1;
                p->hp[p->used++] = (uint16_t)((mag<<6) | (random_word()&32) | run);
            } while (pos < 15 && (random_word()&3));
            p->hp[p->used-1] |= 16;
        }
    }
}

static size_t test_planes(uint8_t *out)
{
    spk_vlc *v = spk_vlc_new();
    spk_plane *p = calloc(1,sizeof *p), *q = calloc(1,sizeof *q);
    CHECK(v && p && q);
    size_t len = 0;
    for (int i = 0; i < 36; i++) {
        if (i) make_plane(p,i%2);
        len = spk_repack(v,p,out,65535);
        CHECK(len && !spk_repack(v,p,out,len-1));
        CHECK(!spk_unpack(v,q,out,len-1));
        CHECK(spk_unpack(v,q,out,len));
        CHECK(!memcmp(p->low,q->low,sizeof p->low) && !memcmp(p->cbp,q->cbp,sizeof p->cbp));
        CHECK(p->used == q->used && !memcmp(p->hp,q->hp,p->used*sizeof *p->hp));
    }
    /* Keep a real entropy header and randomly damage or shorten its body. */
    for (int i = 0; i < 512; i++) {
        size_t at = 23+random_word()%(len-23);
        out[at] ^= 0x91;
        spk_unpack(v,q,out,i&1 ? len : at);
        out[at] ^= 0x91;
    }
    free(p); free(q); free(v);
    return len;
}

static size_t roundtrip(uint8_t *file, size_t len, uint8_t *stored, uint8_t *out)
{
    spk_span *spans;
    CHECK(spk_plan(file,len,&spans) == 1);
    size_t n = spk_encode(file,len,spans,stored,CAP);
    CHECK(n && n < len);
    CHECK(!spk_encode(file,len,spans,stored,40));
    CHECK(spk_decode(stored,n,out,len));
    CHECK(!memcmp(out,file,len));
    free(spans);
    return n;
}

static void corrupt(uint8_t *src, size_t n, size_t raw, uint8_t *out)
{
    CHECK(!spk_decode(src,n,out,raw-1));
    CHECK(!spk_decode(src,n-1,out,raw));
    CHECK(!spk_decode(src,n+1,out,raw));
    for (size_t i = 0; i <= 40; i++) CHECK(!spk_decode(src,i,out,raw));
    for (size_t i = 0; i < 160; i++) {
        size_t at = i < 40 ? i : random_word()%n;
        unsigned bit = 1u<<(i&7);
        src[at] ^= (uint8_t)bit;
        CHECK(!spk_decode(src,n,out,raw));
        src[at] ^= (uint8_t)bit;
    }
    /* Recompute checksums to reach the inner parser, including model
     * headers, token bodies and final-state and raw checksum checks. */
    for (int i = 0; i < 96; i++) {
        size_t at = i < 28 ? i : i < 80 && n > 92 ? i+12 : 40+random_word()%(n-40);
        src[at] ^= 1;
        spk_put32(src+28,checksum(src,28));
        spk_put32(src+32,checksum(src+36,n-36));
        int rc = spk_decode(src,n,out,raw);
        if (i < 28 || (src[5] == SPK_MOD_MEGA2 && at >= 52 && at < 92)) CHECK(!rc);
        if (rc) CHECK(checksum(out,raw) == spk_u32(src+36));
        src[at] ^= 1;
    }
    spk_put32(src+28,checksum(src,28));
    spk_put32(src+32,checksum(src+36,n-36));
    CHECK(spk_decode(src,n,out,raw));
    /* A self-consistent shorter frame still lacks a stream byte. */
    spk_put64(src+16,n-33);
    spk_put32(src+28,checksum(src,28));
    spk_put32(src+32,checksum(src+36,n-37));
    CHECK(!spk_decode(src,n-1,out,raw));
}

static void be16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v>>8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, unsigned v) { be16(p,v>>16); be16(p+2,v); }

static void filter_case(uint8_t *file, size_t len, unsigned module, size_t bad)
{
    uint8_t *out = malloc(CAP), *stored = malloc(CAP);
    spk_span *plan = NULL;
    spk_workspace w = {0};
    CHECK(out && stored && spk_plan(file,len,&plan) == 1 && plan->module == module);
    size_t n = spk_encode_ctx(&w,file,len,plan,stored,CAP);
    CHECK(n > 40 && stored[5] == module && spk_decode_ctx(&w,stored,n,out,len) && !memcmp(out,file,len));
    free(plan);
    corrupt(stored,n,len,out);

    /* Recompress a broken inner layout and repair both outer checksums.
     * In particular, this reaches the offset validators behind Zstandard. */
    CHECK(spk_zdecode(&w,stored+40,n-40,out,len));
    memset(out+bad,255,4);
    n = spk_zpack(&w,out,len,stored+40,CAP-40);
    CHECK(n);
    spk_put64(stored+16,n+8);
    spk_put32(stored+28,checksum(stored,28));
    spk_put32(stored+32,checksum(stored+36,n+4));
    CHECK(!spk_decode_ctx(&w,stored,n+40,out,len));
    for (size_t i = 0; i < 48; i++) {
        size_t at = random_word()%len;
        file[at] ^= 0x80;
        if (spk_plan(file,len,&plan)) {
            n = spk_encode_ctx(&w,file,len,plan,stored,CAP);
            CHECK(n && spk_decode_ctx(&w,stored,n,out,len) && !memcmp(file,out,len));
            free(plan);
        }
        file[at] ^= 0x80;
    }
    for (size_t i = 0; i < 42; i++) CHECK(!spk_plan(file,i,&plan));
    memset(file+bad,255,4);
    CHECK(!spk_plan(file,len,&plan));
    spk_release(&w);
    free(out);
    free(stored);
}

static void image_header(uint8_t *p, unsigned fmt, unsigned width, unsigned height, unsigned size)
{
    memset(p,0,62);
    be32(p+4,0x074d4942);
    be32(p+12,width); be32(p+16,height); be32(p+24,1);
    p[32] = (uint8_t)fmt;
    be32(p+50,width); be32(p+54,height); be32(p+58,size);
}

static void test_images(void)
{
    static const unsigned formats[][2] = {{2,8},{3,4},{5,1},{6,2},{10,8},{11,16},{22,16},{23,16},{24,8},{25,16}};
    uint8_t file[5000], out[5000];
    spk_span *plan = NULL;
    for (unsigned i = 0; i < sizeof formats/sizeof *formats; i++) {
        unsigned fmt = formats[i][0], width = fmt < 10 ? 16 : 63, n = 256*formats[i][1];
        image_header(file,fmt,width,width,n);
        for (unsigned j = 0; j < n; j++) file[62+j] = (uint8_t)random_word();
        CHECK(!spk_plan(file,n+61,&plan) && !spk_plan(file,n+63,&plan));
        filter_case(file,n+62,SPK_MOD_BIMAGE,58);
    }
    spk_workspace w = {0};
    int filtered;
    image_header(file,3,32,32,4096);
    for (unsigned i = 62; i < 4158; i++) file[i] = (uint8_t)random_word();
    CHECK(!spk_best(&w,file,4158,out,spk_saving_limit(4158),0,&filtered) && !filtered);
    memset(file+62,0,4096);
    CHECK(spk_best(&w,file,4158,out,spk_saving_limit(4158),0,&filtered) && !filtered);
    CHECK(spk_saving_limit(20) == 18 && spk_saving_limit(21) == 19);
    /* The first block row starts after both headers. Rows in the next
     * frame do not depend on the previous frame's decoder state. */
    size_t bytes = (16u<<20)+62;
    uint8_t *large = calloc(bytes,1), *decoded = malloc(bytes), *stored = malloc(CAP);
    CHECK(large && decoded && stored);
    image_header(large,25,4096,4096,16u<<20);
    large[bytes-1] = 42;
    CHECK(spk_plan(large,bytes,&plan) == 2);
    for (int i = 1; i >= 0; i--) {
        size_t n = spk_encode_ctx(&w,large,bytes,plan+i,stored,CAP);
        CHECK(n && spk_decode_ctx(&w,stored,n,decoded+plan[i].offset,plan[i].size));
        spk_put32(stored+44,0);
        spk_put32(stored+32,checksum(stored+36,n-36));
        CHECK(!spk_decode_ctx(&w,stored,n,decoded+plan[i].offset,plan[i].size));
    }
    CHECK(!memcmp(large,decoded,bytes));
    spk_release(&w);
    free(plan); free(large); free(decoded); free(stored);
}

static void test_filters(void)
{
    test_images();
    uint8_t file[4096] = {0};
    spk_put32(file,0x424d4c1b); be32(file+8,1);
    be32(file+32,6); be32(file+36,12); be32(file+40,0x1801f);
    for (int i = 0; i < 6*48+24; i++) file[84+i] = (uint8_t)random_word();
    spk_put32(file+84+6*48+24+28,0x424d4c1b);
    filter_case(file,84+6*48+24+36,SPK_MOD_GEOM,32);

    memset(file,0,sizeof file);
    be32(file,0x2602414d); be32(file+40,320);
    uint8_t *blob = file+44, *set = blob+192;
    be32(blob+8,320); be16(blob+20,1); be16(blob+22,176); be16(blob+24,180);
    for (int i = 0; i < 4; i++) be16(blob+26+2*i,176);
    be16(blob+144,1);
    for (int i = 0; i < 8; i++) be16(blob+148+2*i,i == 4 || i == 6 ? 21 : 20);
    blob[165] = 1; blob[166] = 1;
    be16(blob+180,12); be16(blob+182,20);
    const unsigned fields[] = {48,64,64,80,80,96,96,112,112,113,113,114,48,64,64,80,128,0,4};
    for (int i = 0; i < 19; i++) be16(set+2*i,fields[i]);
    for (int i = 48; i < 112; i++) set[i] = (uint8_t)random_word();
    set[112] = set[113] = 64;
    filter_case(file,366,SPK_MOD_ANIM,44+180);

    memset(file,0,sizeof file);
    memcpy(file,"BKHD",4); spk_put32(file+4,8);
    memcpy(file+16,"DIDX",4); spk_put32(file+20,24);
    spk_put32(file+32,4); spk_put32(file+40,12); spk_put32(file+44,44+72*40);
    memcpy(file+48,"DATA",4); spk_put32(file+52,12+44+72*40);
    memcpy(file+56,"keep padding",12);
    uint8_t *wem = file+68;
    memcpy(wem,"RIFF",4); spk_put32(wem+4,36+72*40);
    memcpy(wem+8,"WAVEfmt ",8); spk_put32(wem+16,16);
    spk_put16(wem+20,2); spk_put16(wem+22,2); spk_put16(wem+32,72); spk_put16(wem+34,4);
    memcpy(wem+36,"data",4); spk_put32(wem+40,72*40);
    for (int i = 0; i < 72*40; i++) wem[44+i] = (uint8_t)random_word();
    filter_case(file,68+44+72*40,SPK_MOD_AUDIO,40);
}

static void check_division(void)
{
    for (uint32_t f = 1; f <= SPK_SLOTS; f++) {
        /* The rounding term times any state is bounded by the worst
         * state. It cannot carry even at remainder f-1. */
        uint64_t scale = 1ull<<32;
        while (scale < ((uint64_t)f<<32)) scale <<= 1;
        uint64_t reciprocal = (scale+f-1)/f;
        CHECK(reciprocal*f >= scale && (reciprocal*f-scale)*UINT32_MAX < scale);
        CHECK(spk_quotient(0,f) == 0);
        CHECK(spk_quotient(UINT32_MAX,f) == UINT32_MAX/f);
        for (unsigned i = 0; i < 80; i++) {
            uint32_t x = i == 0 ? UINT32_MAX : i <= 32 ? 1u<<(i-1) : random_word();
            uint32_t edge = x-x%f;
            CHECK(spk_quotient(x,f) == x/f);
            CHECK(spk_quotient(edge,f) == edge/f);
            if (edge) CHECK(spk_quotient(edge-1,f) == edge/f-1);
        }
    }
}

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "pyramid_fixture.h"

typedef struct prefix_probe {
    size_t limit;
    unsigned calls, stop;
} prefix_probe;

static int verified_prefix(void *ctx, size_t end)
{
    prefix_probe *p = ctx;
    CHECK(end <= p->limit);
    if (!p->calls) CHECK(end == p->limit); /* reversed IDs put the first children last */
    else CHECK(!end); /* the next level has no incoming dependencies */
    return ++p->calls != p->stop;
}

static void check_pyramid(void)
{
    mip_fixture f = mip_board(0);
    spk_span *sp = NULL;
    uint8_t *out = malloc(f.size), *frame = malloc(f.size);
    CHECK(out && frame && spk_plan(f.file,f.size,&sp)==1 && sp->synth);
    CHECK(sp->pages == 3 && sp->synth[3] && sp->synth[4] && sp->synth[5]);
    size_t n = spk_encode(f.file,f.size,sp,frame,f.size);
    CHECK(n && spk_is_mip(frame,n) && frame[64]==7);
    CHECK(spk_decode(frame,n,out,f.size) && !memcmp(out,f.file,f.size));
    free(sp);

    /* A literal L1 with different cover header must survive. The next
     * level still matches and must be restored after the exception. */
    f.file[spk_u64(f.table+16*4)+15] ^= 1;
    CHECK(spk_plan(f.file,f.size,&sp)==1 && sp->synth);
    n = spk_encode(f.file,f.size,sp,frame,f.size);
    CHECK(n && frame[64]==5);
    CHECK(spk_decode(frame,n,out,f.size) && !memcmp(out,f.file,f.size));
    free(sp);
    unsigned offsets[] = {36,40,44,48,52,56,60,64};
    for (unsigned i=0; i<sizeof offsets/sizeof offsets[0]; i++) {
        size_t pos = offsets[i];
        frame[pos] ^= 1;
        spk_put32(frame+32,checksum(frame+36,n-36));
        CHECK(!spk_decode(frame,n,out,f.size));
        frame[pos] ^= 1;
    }
    f.file[f.prefix+15] ^= 1; /* same albedo, no complete L1 hit */
    CHECK(spk_plan(f.file,f.size,&sp)==1 && !sp->synth);
    free(sp);
    for (unsigned i=3; i<=4; i++) f.file[spk_u64(f.table+16*i)+20] ^= 1;
    LARGE_INTEGER rate, start, stop;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&start);
    for (unsigned i=0; i<20; i++) {
        CHECK(spk_plan(f.file,f.size,&sp)==1 && !sp->synth);
        free(sp);
    }
    QueryPerformanceCounter(&stop);
    printf("Legacy probe and plan (20 calls): %lld us mean\n",
           (stop.QuadPart-start.QuadPart)*50000/rate.QuadPart);
    free(frame); free(out); free(f.file);

    f = mip_board(1);
    size_t count = spk_plan(f.file,f.size,&sp);
    CHECK(count>2 && f.size>SPK_SLICE && sp[count-1].synth);
    frame = malloc(SPK_SLICE);
    out = malloc(f.size);
    CHECK(frame && out);
    spk_workspace w = {0};
    spk_mip_part *part = NULL;
    for (size_t i=count; i-->0;) {
        n = spk_encode_ctx(&w,f.file,f.size,sp+i,frame,SPK_SLICE);
        CHECK(n && n<=SPK_SLICE && sp[i].size<=SPK_SLICE);
        if (i==count-1) {
            part = spk_mip_stage(&w,frame,n,out+sp[i].offset,sp[i].size,sp[i].offset);
            CHECK(part && !spk_decode(frame,n,out+sp[i].offset,sp[i].size));
        } else CHECK(spk_decode_ctx(&w,frame,n,out+sp[i].offset,sp[i].size));
    }
    CHECK(spk_mip_base(out,f.size,part) == f.base);
    size_t skip = part->skip;
    part->skip = part->raw;
    CHECK(!spk_mip_base(out,f.size,part));
    part->skip = skip;
    prefix_probe probe = {f.prefix,0,1};
    CHECK(!spk_mip_stream(out,f.size,part,verified_prefix,&probe) && probe.calls==1);
    probe.calls = 0;
    probe.stop = 2;
    CHECK(!spk_mip_stream(out,f.size,part,verified_prefix,&probe) && probe.calls==2);
    probe.calls = probe.stop = 0;
    CHECK(spk_mip_stream(out,f.size,part,verified_prefix,&probe) && probe.calls==2);
    CHECK(!memcmp(out,f.file,f.size));
    CHECK(spk_mip_finish(out,f.size,part) && !memcmp(out,f.file,f.size));
    part->crc ^= 1;
    CHECK(!spk_mip_finish(out,f.size,part));
    free(part); free(sp); free(out); free(frame); free(f.file);
    spk_release(&w);
}

int main(void)
{
    check_pyramid();
    check_division();
    test_filters();
    uint8_t *file = calloc(1,CAP), *stored = malloc(CAP), *out = malloc(CAP);
    CHECK(file && stored && out);
    spk_put32(file,0xa63fbb21);
    spk_put32(file+4,2);
    spk_put32(file+12,12);
    spk_put32(file+16,245760);
    spk_put32(file+20,245760);
    spk_put32(file+40,512);
    spk_put32(file+44,512);
    uint8_t *page = file+HDR;
    size_t len = test_planes(page+16);
    for (int k = 0; k < 3; k++) {
        page[k] = 30;
        page[4+k*2] = (uint8_t)(len>>8);
        page[5+k*2] = (uint8_t)len;
        if (k) memcpy(page+16+k*len,page+16,len);
    }
    page[3] = 4; page[14] = 96; page[15] = 255;
    /* A nonstandard plane and a page with an extra field must survive. */
    page[16+len] ^= 1;
    size_t page1 = 16+len*3, index = HDR+page1+21, table = index+4*CELLS;
    page[page1+13] = 5;
    memcpy(page+page1+16,"extra",5);
    size_t raw = table+32;
    spk_put64(file+56,table);
    spk_put64(file+64,index);
    spk_put32(file+72,2);
    spk_put32(file+76,CELLS);
    memset(file+index,255,4*CELLS);
    spk_put32(file+index+12,1);
    spk_put32(file+index+28,0);
    spk_put64(file+table,HDR);
    spk_put64(file+table+8,page1);
    spk_put64(file+table+16,HDR+page1);
    spk_put64(file+table+24,21);
    size_t n = roundtrip(file,raw,stored,out);
    CHECK(!memcmp(stored,"SPK1",4) && stored[4]==1 && stored[5]==SPK_MOD_MEGA2);
    CHECK(spk_u32(stored+28) == checksum(stored,28));
    CHECK(spk_u16(stored+24)==10);
    size_t pos = 52+10*4;
    for (int k = 0; k < 6; k++) pos += spk_u32(stored+52+k*4);
    size_t bytes;
    spk_workspace work = {0};
    uint8_t *meta = spk_zopen(&work,stored+pos,spk_u32(stored+52+24),raw,&bytes);
    CHECK(meta && bytes > HDR && meta[HDR] == 13 && !meta[bytes-2]);
    free(meta);
    spk_release(&work);
    corrupt(stored,n,raw,out);
    /* Swap table rows to force independent non-canonical delta storage. */
    uint8_t row[16];
    memcpy(row,file+table,16);
    memcpy(file+table,file+table+16,16);
    memcpy(file+table+16,row,16);
    roundtrip(file,raw,stored,out);
    CHECK(spk_u16(stored+24)==1);
    spk_span *sp = NULL;
    CHECK(!spk_plan(file,raw-1,&sp) && !spk_plan(file,raw+1,&sp));
    for (int i = 0; i < HDR; i++) CHECK(!spk_plan(file,i,&sp));
    free(file); free(stored); free(out);
    puts("snappack_test: all checks passed");
    return 0;
}
