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
        size_t at = i < 28 ? i : i < 80 ? i+12 : 92+random_word()%(n-92);
        src[at] ^= 1;
        spk_put32(src+28,checksum(src,28));
        spk_put32(src+32,checksum(src+36,n-36));
        int rc = spk_decode(src,n,out,raw);
        if (i < 28 || (at >= 52 && at < 92)) CHECK(!rc);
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

int main(void)
{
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
    uint8_t *meta = spk_zopen(stored+pos,spk_u32(stored+52+24),raw,&bytes);
    CHECK(meta && bytes > HDR && meta[HDR] == 13 && !meta[bytes-2]);
    free(meta);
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
