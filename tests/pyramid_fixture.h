/* Real HD Photo pages on a sparse square. The large variant forces the
 * planner to split L0 without requiring a game installation. */
#include "snappack_internal.h"
#include "snappack_pyramid.h"

typedef struct mip_fixture {
    uint8_t *file, *table;
    size_t size, prefix;
    unsigned base;
} mip_fixture;

static int mip_append(void *context, unsigned cell, unsigned id, const uint8_t *page, size_t n)
{
    mip_fixture *f = context;
    (void)cell;
    spk_put64(f->table+16*id,f->size);
    spk_put64(f->table+16*id+8,n);
    memcpy(f->file+f->size,page,n);
    f->size += n;
    return 1;
}

static int mip_advance(void *ctx, spk_board *b)
{
    (void)ctx;
    (void)b;
    return 1;
}

static mip_fixture mip_board(int large)
{
    spk_hdp *h = spk_hdp_new();
    uint8_t *pg = malloc(SPK_PAGE_CAP);
    spk_pixels *pixels = malloc(sizeof *pixels);
    unsigned seed = 13;
    CHECK(h && pg && pixels);
    for (size_t i = 0; i < sizeof *pixels; i++) {
        seed = seed*1664525u+1013904223u;
        ((uint8_t *)pixels)[i] = (uint8_t)(seed>>24);
    }
    size_t n = spk_page_encode(h,*pixels,pg);
    CHECK(n > 16000 && (pg[3]&8) && pg[14]==64);
    CHECK(spk_page_decode(h,pg,n,*pixels));
    spk_hdp_free(h);
    free(pixels);
    mip_fixture f = {0};
    f.base = large ? (unsigned)(SPK_SLICE/n)+1 : 3;
    unsigned count = f.base+3;
    size_t directory = SPK_CELLS*4+16*count;
    uint8_t *index = malloc(directory);
    f.table = index+4*SPK_CELLS;
    f.size = SPK_HEADER_BYTES;
    f.file = calloc(1,f.size+n*f.base+3*SPK_PAGE_CAP+directory);
    CHECK(index && f.file);
    memset(index,255,4*SPK_CELLS);
    uint8_t *data = f.file;
    spk_put32(data,0xa63fbb21);
    spk_put32(data+4,2);
    spk_put32(data+12,12);
    spk_put32(data+16,245760);
    spk_put32(data+20,245760);
    spk_put32(data+40,512);
    spk_put32(data+44,512);
    spk_put32(data+72,count);
    spk_put32(data+76,SPK_CELLS);
    unsigned cell = 0;
    for (unsigned l = 0; l < 12; l++) {
        unsigned side = l < 9 ? 512u>>l : 1;
        uint8_t *row = data+80+24*l;
        spk_put32(row+8,side);
        spk_put32(row+12,side);
        spk_put32(row+16,cell);
        spk_put32(row+20,side*side);
        cell += side*side;
    }
    for (unsigned i = 0; i < f.base; i++) {
        spk_put32(index+4*i,f.base-1-i);
        mip_append(&f,i,i,pg,n);
    }
    free(pg);
    f.prefix = f.size;
    spk_put32(index+4*262144,f.base);
    spk_put32(index+4*262145,f.base+1);
    spk_put32(index+4*327680,f.base+2);
    spk_board b = {data,index,f.table};
    b.start[12] = count;
    spk_baker writer = {&f,mip_append,mip_advance};
    CHECK(spk_pyramid_bake(&b,&writer));
    spk_put64(data+64,f.size);
    spk_put64(data+56,f.size+4*SPK_CELLS);
    memcpy(data+f.size,index,directory);
    f.table = data+f.size+4*SPK_CELLS;
    f.size += directory;
    free(index);
    return f;
}
