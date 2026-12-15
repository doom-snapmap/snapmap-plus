/* Canonical mip rule, shared by the offline baker and both ends of SPK1. */
#include "snappack_internal.h"
#include "snappack_pyramid.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <emmintrin.h>

int spk_locate(spk_directory *d, const uint8_t *file, size_t n)
{
    if (n < SPK_HEADER_BYTES || spk_u32(file+76) != SPK_CELLS) return 0;
    d->index = spk_u64(file+64);
    d->table = spk_u64(file+56);
    d->count = spk_u32(file+72);
    return d->index >= SPK_HEADER_BYTES && d->index <= n && n-d->index >= SPK_CELLS*4 &&
           d->table == d->index + SPK_CELLS*4 && d->count <= SPK_CELLS && n-d->table == 16ull*d->count;
}

static unsigned side(unsigned level) { return level < 9 ? 512u>>level : 1; }

int spk_board_open(spk_board *b, const uint8_t *file, size_t n)
{
    spk_directory d;
    if (!spk_locate(&d,file,n) || spk_u32(file) != 0xa63fbb21 || spk_u32(file+4) != 2 ||
        spk_u32(file+12) != 12 || spk_u32(file+16) != 245760 || spk_u32(file+20) != 245760 ||
        spk_u32(file+40) != 512 || spk_u32(file+44) != 512) return 0;
    b->x = spk_u32(file+80);
    b->y = spk_u32(file+84);
    if (b->x%512 || b->y%512 || b->x > 1536 || b->y > 1536) return 0;
    b->data = file;
    b->index = file+d.index;
    b->table = file+d.table;
    unsigned first = 0, count = 0;
    uint8_t *seen = calloc(d.count+1,1);
    if (!seen) return 0;
    int ok = 0;
    for (unsigned l = 0; l < 12; l++) {
        const uint8_t *row = file+80+24*l;
        unsigned w = side(l);
        if (spk_u32(row) != b->x>>l || spk_u32(row+4) != b->y>>l ||
            spk_u32(row+8) != w || spk_u32(row+12) != w ||
            spk_u32(row+16) != first || spk_u32(row+20) != w*w) goto done;
        b->start[l] = count;
        for (unsigned j = 0; j < w*w; j++) {
            unsigned id = spk_u32(b->index+4*first++);
            if (id == UINT32_MAX) continue;
            if (id < b->start[l] || id >= d.count || seen[id]) goto done;
            seen[id] = 1;
            count++;
        }
    }
    b->start[12] = count;
    if (count != d.count || !b->start[1] || b->start[1] == b->start[2]) goto done;
    size_t pos = SPK_HEADER_BYTES;
    for (unsigned i = 0; i < count; i++) {
        size_t len = spk_u64(b->table+16*i+8);
        if (spk_u64(b->table+16*i) != pos || len < 16 || len > SPK_PAGE_CAP || len > d.index-pos) goto done;
        pos += len;
    }
    ok = pos == d.index;
done:
    free(seen);
    return ok;
}

static int decode(spk_hdp *h, const uint8_t *src, size_t len, spk_pixels pixels, int planes)
{
    if (len < 16 || (src[3]&~12) || (src[14]&~0x20) != 0x40 || spk_u32(src+10)) return 0;
    size_t pos = 16;
    for (int i = 0; i < planes; i++) {
        unsigned n = spk_be16(src+4+2*i);
        if (n > len-pos || !spk_hdp_decode(h,src+pos,n,src[i],&pixels[i][0][0][0])) return 0;
        pos += n;
    }
    if (planes < 3) return 1;
    int bits = (src[3]&8) && !(src[14]&32);
    if (pos + (bits ? 2048 : 0) != len) return 0;
    /* Expand four cover bits in the blue byte of four RGBA pixels. */
    const __m128i lane = _mm_set_epi32(8,4,2,1), blue = _mm_set1_epi32(0x00ff0000);
    for (unsigned y = 0; y < 128; y++) for (unsigned x = 0; x < 128; x+=8) {
        unsigned v = bits ? src[pos+y*16+x/8] : (src[3]&8) ? src[15] : 255;
        for (unsigned i = 0; i < 8; i+=4) {
            __m128i *row = (__m128i *)pixels[2][y][x+i];
            __m128i mask = _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(v>>i),lane),lane);
            _mm_storeu_si128(row,_mm_or_si128(_mm_andnot_si128(blue,_mm_loadu_si128(row)),_mm_and_si128(mask,blue)));
        }
    }
    return 1;
}

int spk_page_decode(spk_hdp *h, const uint8_t *src, size_t len, spk_pixels pixels)
{
    return decode(h,src,len,pixels,3);
}

size_t spk_page_encode(spk_hdp *h, const spk_pixels pixels, uint8_t *dst)
{
    for (unsigned q = 30; q <= 254; q+=2) {
        size_t pos = 16;
        memset(dst,0,16);
        dst[3] = 4;
        dst[14] = 96;
        int k;
        for (k = 0; k < 3; k++) {
            size_t len = spk_hdp_encode(h,&pixels[k][0][0][0],q,dst+pos,65535);
            if (!len) break;
            dst[k] = (uint8_t)q;
            dst[4+2*k] = (uint8_t)(len>>8);
            dst[5+2*k] = (uint8_t)len;
            pos += len;
        }
        if (k != 3) continue;
        uint8_t *cover = dst+pos;
        for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x+=16) {
            const __m128i *p = (const __m128i *)pixels[2][y][x];
            __m128i a = _mm_packs_epi32(_mm_srai_epi32(_mm_slli_epi32(_mm_loadu_si128(p),8),31),
                                        _mm_srai_epi32(_mm_slli_epi32(_mm_loadu_si128(p+1),8),31));
            __m128i b = _mm_packs_epi32(_mm_srai_epi32(_mm_slli_epi32(_mm_loadu_si128(p+2),8),31),
                                        _mm_srai_epi32(_mm_slli_epi32(_mm_loadu_si128(p+3),8),31));
            spk_put16(cover+16*y+x/8,_mm_movemask_epi8(_mm_packs_epi16(a,b)));
        }
        if (memcmp(cover,cover+1,2047)) {
            dst[3] |= 8;
            dst[14] = 64;
            dst[15] = 255;
            return pos+2048;
        }
        dst[15] = cover[0];
        if (cover[0] != 255) dst[3] |= 8;
        return pos;
    }
    return 0;
}

/* Each child contributes its 60x60 filtered interior. A sliding cache
 * keeps overlap across bands. Even a full square uses 640*46128 bytes
 * for the filtered band and ten private full-page workspaces. */
enum { SLOTS = 640, BATCH = 96, SAMPLE = 4 };
typedef uint8_t tile[3][62][62][4];
typedef struct {
    unsigned cell, id, x, y;
    unsigned child[16], needed;
    uint8_t *bytes;
    size_t size;
} parent;

typedef struct pool pool;
typedef struct {
    pool *owner;
    spk_hdp *h;
    spk_pixels pixels;
    uint8_t encoded[SPK_PAGE_CAP];
} worker;

struct pool {
    spk_board *b;
    spk_baker *baker;
    uint8_t *matches, *output;
    const uint8_t *restore;
    spk_wait_fn wait;
    void *context;
    tile *cache;
    unsigned *slot, ids[SLOTS], active[SLOTS], queue[SLOTS], epoch;
    parent jobs[BATCH];
    unsigned count, inputs, level, first, width;
    int probe, encoding;
    volatile LONG next, failed;
    worker *workers[SPK_WORKERS];
    PTP_WORK task;
    volatile LONG worker_index;
};

static const uint8_t *page(const spk_board *b, unsigned id, size_t *size)
{
    const uint8_t *row = b->table+16*id;
    *size = spk_u64(row+8);
    return b->data+spk_u64(row);
}

/* Pair horizontally in 16-bit lanes. Keep all ten sum bits until
 * the single half-up rounding step, including on replicated rows. */
SPK_INLINE __m128i pair_sum(const void *ptr)
{
    __m128i v = _mm_loadu_si128((const __m128i *)ptr);
    v = _mm_shuffle_epi32(v,_MM_SHUFFLE(3,1,2,0));
    return _mm_add_epi16(_mm_unpacklo_epi8(v,_mm_setzero_si128()),_mm_unpackhi_epi8(v,_mm_setzero_si128()));
}

SPK_INLINE __m128i box(const void *a, const void *b)
{
    return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(pair_sum(a),pair_sum(b)),_mm_set1_epi16(2)),2);
}

static int reduce(worker *w, unsigned slot)
{
    pool *p = w->owner;
    size_t len;
    const uint8_t *src = page(p->b,p->ids[slot],&len);
    int planes = p->probe ? 1 : 3;
    if (!decode(w->h,src,len,w->pixels,planes)) return 0;
    /* Two extra rows/columns hold the filter with each source coordinate
     * clamped BEFORE addition. At L10 only half a global page belongs to
     * this square, so the endpoints can be internal to the page. */
    unsigned prev = p->level-1;
    int left = prev == 10 ? (p->b->x*120 >> prev)%120 : 0;
    int top = prev == 10 ? (p->b->y*120 >> prev)%120 : 0;
    int width = prev == 10 ? 60 : 120;
    for (int k = 0; k < planes; k++) for (int y = -1; y <= 60; y++) {
        int sy = y < 0 ? top : y == 60 ? top+width-1 : y*2;
        uint8_t (*a)[4] = w->pixels[k][4+sy]+4;
        uint8_t (*b)[4] = (y < 0 || y == 60) ? a : w->pixels[k][5+sy]+4;
        uint8_t (*out)[4] = p->cache[slot][k][y+1]+1;
        for (int x = 0; x < 60; x+=4) {
            __m128i v = _mm_packus_epi16(box(a+2*x,b+2*x),box(a+2*x+4,b+2*x+4));
            if (k == 2) {
                __m128i nonzero = _mm_andnot_si128(_mm_cmpeq_epi8(v,_mm_setzero_si128()),_mm_set1_epi32(0xff0000));
                v = _mm_or_si128(v,nonzero);
            }
            _mm_storeu_si128((__m128i *)(out+x),v);
        }
        for (int x = -1; x <= 60; x+=61) {
            int sx = x < 0 ? left : left+width-1;
            for (int c = 0; c < 4; c++) out[x][c] = (uint8_t)((a[sx][c]+b[sx][c]+1)>>1);
            if (k == 2) out[x][2] = out[x][2] ? 255 : 0;
        }
    }
    return 1;
}

static unsigned children(const pool *p, parent *j)
{
    unsigned n = 0, w = p->width;
    for (int i = 0; i < 16; i++) {
        unsigned x = j->x*2+i%4-1, y = j->y*2+i/4-1;
        unsigned id = x < w && y < w ? spk_u32(p->b->index+4*(p->first+y*w+x)) : UINT32_MAX;
        j->child[i] = id;
        if (id != UINT32_MAX) n++;
    }
    return n;
}

static int nearest(const parent *j, int t)
{
    if (j->child[t] != UINT32_MAX) return t;
    int best = 100, index = -1;
    for (int i = 0; i < 16; i++) if (j->child[i] != UINT32_MAX) {
        int dx = i%4-t%4, dy = i/4-t/4, dist = dx*dx+dy*dy;
        if (dist < best) { best = dist; index = i; }
    }
    return index; /* children() has already found at least one source */
}

/* Empty quadrants extend the nearest occupied child edge. Ties follow
 * raster order. Never average implicit black into an isolated material. */
static int compose(worker *w, parent *j, int planes)
{
    pool *p = w->owner;
    int extent = 61440 >> p->level;
    int ox = (p->b->x*120 >> p->level)%120;
    int oy = (p->b->y*120 >> p->level)%120;
    int xmin = ox-(int)j->x*120, ymin = oy-(int)j->y*120;
    int xmax = xmin+extent-1, ymax = ymin+extent-1;
    /* In levels 10 and 11 the square occupies a subrectangle of one
     * global page. Translate through the previous level's origin. */
    int bx = ox - (int)((p->b->x*120 >> (p->level-1))%120)/2;
    int by = oy - (int)((p->b->y*120 >> (p->level-1))%120)/2;
    int map[16];
    for (int t = 0; t < 16; t++) map[t] = nearest(j,t);
    int limit = p->probe ? 20 : 128;
    for (int y = 0; y < limit; y++) {
        int v = max(ymin,min(y-4,ymax));
        for (int x = 0; x < limit;) {
            int u = max(xmin,min(x-4,xmax));
            int i = map[((v+60)/60)*4+(u+60)/60];
            int dx = (i%4-1)*60+bx, dy = (i/4-1)*60+by;
            int sx = max(0,min(59,u-dx)), sy = max(0,min(59,v-dy));
            if (x-4 < xmin) sx = -1;
            if (x-4 > xmax) sx = 60;
            if (y-4 < ymin) sy = -1;
            if (y-4 > ymax) sy = 60;
            unsigned slot = p->slot[j->child[i]];
            int run = u == x-4 && u == sx+dx ? min(limit-x,min(60-sx,xmax-u+1)) : 1;
            for (int k = 0; k < planes; k++)
                memcpy(w->pixels[k][y][x],p->cache[slot][k][sy+1][sx+1],4*run);
            x += run;
        }
    }
    return 1;
}

static int produce(worker *w, parent *j)
{
    pool *p = w->owner;
    size_t len = 0;
    const uint8_t *src = p->baker ? NULL : page(p->b,j->id,&len);
    if (!compose(w,j,p->probe ? 1 : 3)) return 0;
    if (p->probe) {
        size_t n = len >= 16 ? spk_be16(src+4) : 0;
        j->size = n && n <= len-16 && spk_hdp_corner(w->h,&w->pixels[0][0][0][0],src+16,n,src[0]);
        return 1;
    }
    size_t n = spk_page_encode(w->h,w->pixels,w->encoded);
    if (!n) return 0;
    if (p->baker) {
        j->bytes = malloc(n);
        if (!j->bytes) return 0;
        memcpy(j->bytes,w->encoded,n);
        j->size = n;
    } else if (p->output) {
        if (n != len) return 0;
        memcpy(p->output+(src-p->b->data),w->encoded,n);
    } else p->matches[j->id] = n == len && !memcmp(src,w->encoded,n);
    return 1;
}

static VOID CALLBACK run(PTP_CALLBACK_INSTANCE instance, void *arg, PTP_WORK task)
{
    pool *p = arg;
    worker *w = p->workers[InterlockedIncrement(&p->worker_index)-1];
    (void)instance; (void)task;
    unsigned n = p->encoding ? p->count : p->inputs;
    while (!InterlockedCompareExchange(&p->failed,0,0)) {
        unsigned i = (unsigned)InterlockedIncrement(&p->next)-1;
        if (i >= n) break;
        if (!w->h) w->h = spk_hdp_new();
        if (!w->h || !(p->encoding ? produce(w,p->jobs+i) : reduce(w,p->queue[i])))
            InterlockedExchange(&p->failed,1);
    }
}

static int dispatch(pool *p, int encode)
{
    p->encoding = encode;
    p->next = 0;
    unsigned count = encode ? p->count : p->inputs;
    p->worker_index = 0;
    if (count <= 1) run(NULL,p,NULL);
    else {
        unsigned n = min(count,SPK_WORKERS);
        for (unsigned i = 1; i < n; i++) SubmitThreadpoolWork(p->task);
        run(NULL,p,NULL);
        WaitForThreadpoolWorkCallbacks(p->task,FALSE);
    }
    return !p->failed;
}

static int band(pool *p)
{
    if (!p->count) return 1;
    p->epoch++;
    p->inputs = 0;
    for (unsigned i = 0; i < p->count; i++) {
        unsigned *ids = p->jobs[i].child;
        for (int k = 0; k < 16; k++) {
            if (p->probe && !(p->jobs[i].needed & (1u<<k))) continue;
            unsigned id = ids[k];
            if (id != UINT32_MAX && p->slot[id] != UINT32_MAX) p->active[p->slot[id]] = p->epoch;
        }
    }
    unsigned cursor = 0;
    for (unsigned i = 0; i < p->count; i++) {
        unsigned *ids = p->jobs[i].child;
        for (int k = 0; k < 16; k++) {
            if (p->probe && !(p->jobs[i].needed & (1u<<k))) continue;
            unsigned id = ids[k];
            if (id == UINT32_MAX || p->slot[id] != UINT32_MAX) continue;
            while (cursor < SLOTS && p->active[cursor] == p->epoch) cursor++;
            if (cursor == SLOTS) return 0;
            if (p->ids[cursor] != UINT32_MAX) p->slot[p->ids[cursor]] = UINT32_MAX;
            p->ids[cursor] = id;
            p->slot[id] = cursor;
            p->active[cursor] = p->epoch;
            p->queue[p->inputs++] = cursor++;
        }
    }
    /* Only L1 reads incoming data. Higher levels consume completed
     * bands of the preceding level, but still poll cancellation. */
    size_t end = 0;
    if (p->wait && p->level == 1) for (unsigned i = 0; i < p->inputs; i++) {
        unsigned id = p->ids[p->queue[i]];
        size_t next = spk_u64(p->b->table+16*(id+1));
        if (next > end) end = next;
    }
    int ok = (!p->wait || p->wait(p->context,end)) && dispatch(p,0) && dispatch(p,1);
    for (unsigned i = 0; i < p->count; i++) {
        parent *j = p->jobs+i;
        if (p->baker && ok) ok = p->baker->append(p->baker->context,j->cell,j->id,j->bytes,j->size);
        free(j->bytes);
        j->bytes = NULL;
    }
    p->count = 0;
    return ok;
}

static int sample(pool *p)
{
    unsigned first = 512*512, count = p->b->start[2]-p->b->start[1];
    unsigned n = min(count,SAMPLE), ord = 0;
    unsigned best[SAMPLE] = {0};
    p->width = 512;
    p->first = 0;
    p->probe = 1;
    p->level = 1;
    /* Favor detailed albedo near sparse edges. A flat empty corner
     * often has identical coefficients even on an unrelated board. */
    for (unsigned i = 0; i < 256*256; i++) {
        unsigned id = spk_u32(p->b->index+4*(first+i));
        if (id == UINT32_MAX) continue;
        unsigned slot = ord++*n/count;
        if (best[slot] && (ord&15)) continue;
        parent j = {first+i,id,i%256,i/256};
        unsigned used = children(p,&j);
        size_t len;
        const uint8_t *src = page(p->b,id,&len);
        unsigned score = (spk_be16(src+4)+1u)*(j.child[5] == UINT32_MAX ? 24 : 48)/(4+used);
        if (used && score > best[slot]) {
            /* Only these four source cells can influence the first
             * macroblock. Resolve sparse extensions before scheduling. */
            for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++)
                j.needed |= 1u << nearest(&j,4*y+x);
            best[slot] = score;
            p->jobs[slot] = j;
        }
    }
    for (unsigned i = 0; i < n; i++) if (!best[i]) return 0;
    p->count = n;
    if (!band(p)) return 0;
    p->probe = 0;
    /* Most legacy probes stop at the corner. Require an exact page
     * hit before starting the full pass, even on constant albedo. */
    memset(p->slot,255,p->b->start[12]*sizeof *p->slot);
    memset(p->ids,255,sizeof p->ids);
    for (unsigned i = 0; i < n; i++) if (p->jobs[i].size)
        p->jobs[p->count++] = p->jobs[i];
    n = p->count;
    if (!n || !band(p)) return 0;
    for (unsigned i = 0; i < n; i++) if (p->matches[p->jobs[i].id]) return 1;
    return 0;
}

/* L0 IDs can be grouped by material. A raster walk can need a page
 * near EOF in its first band. Sort L1 by the last byte of its child
 * ring, retaining raster locality within each group of nearby pages.
 * Output offsets come from the validated table, independent of order. */
typedef struct { size_t group; unsigned cell; } cell_order;
static int earlier(const void *lhs, const void *rhs)
{
    const cell_order *a = lhs, *b = rhs;
    if (a->group != b->group) return a->group < b->group ? -1 : 1;
    return (int)a->cell-(int)b->cell;
}

static int level(pool *p, unsigned first, unsigned size)
{
    spk_board *b = p->b;
    unsigned count = size*size, bound = 0;
    cell_order *order = NULL;
    if (p->level == 1 && p->wait) {
        order = malloc((b->start[2]-b->start[1])*sizeof *order);
        if (!order) return 0;
        count = 0;
        for (unsigned i = 0; i < size*size; i++) {
            unsigned id = spk_u32(b->index+4*(first+i));
            if (id == UINT32_MAX || (p->restore && !p->restore[id])) continue;
            parent j = {first+i,id,i%size,i/size};
            children(p,&j);
            unsigned last = 0;
            for (unsigned k = 0; k < 16; k++)
                if (j.child[k] != UINT32_MAX && j.child[k] > last) last = j.child[k];
            order[count].group = spk_u64(b->table+16*(last+1)) >> 21;
            order[count++].cell = i;
        }
        qsort(order,count,sizeof *order,earlier);
    }
    int ok = 0;
    for (unsigned k = 0; k < count; k++) {
        /* With all source pages present, walk narrow vertical strips
         * to retain the preceding row of children in the band cache. */
        unsigned i = order ? order[k].cell : k;
        if (!order && !p->baker && size > 32)
            i = (k/(size*32))*32 + ((k/32)%size)*size + k%32;
        unsigned id = spk_u32(b->index+4*(first+i));
        if (id == UINT32_MAX || (p->restore && !p->restore[id])) continue;
        parent j = {first+i,id,i%size,i/size};
        unsigned n = children(p,&j);
        if (!n) goto done;
        if (p->count == BATCH || bound+n > SLOTS) {
            if (!band(p)) goto done;
            bound = 0;
        }
        bound += n;
        p->jobs[p->count++] = j;
    }
    ok = band(p);
done:
    free(order);
    return ok;
}

static int pyramid(pool *p)
{
    spk_board *b = p->b;
    p->slot = malloc(b->start[12]*sizeof *p->slot);
    p->cache = malloc((p->matches ? SAMPLE*16 : SLOTS)*sizeof(tile));
    if (!p->slot || !p->cache) return 0;
    for (unsigned i = 0; i < SPK_WORKERS; i++) {
        worker *w = p->workers[i] = malloc(sizeof *w);
        if (!w) return 0;
        w->owner = p;
        w->h = NULL;
    }
    if (!(p->task = CreateThreadpoolWork(run,p,NULL))) return 0;
    memset(p->slot,255,b->start[12]*sizeof *p->slot);
    memset(p->ids,255,sizeof p->ids);
    if (p->matches) {
        if (!sample(p)) return 0;
        tile *cache = realloc(p->cache,SLOTS*sizeof(tile));
        if (!cache) return 0;
        p->cache = cache;
    }
    unsigned first = 0;
    for (unsigned l = 1; l < 12; l++) {
        p->level = l;
        p->width = side(l-1);
        p->first = first;
        first += p->width*p->width;
        if (!level(p,first,side(l))) return 0;
        if (p->baker && l < 11 && !p->baker->advance(p->baker->context,b)) return 0;
    }
    return 1;
}

static int execute(pool *p)
{
    int ok = pyramid(p);
    if (p->task) CloseThreadpoolWork(p->task);
    for (unsigned i = 0; i < SPK_WORKERS; i++) {
        if (p->workers[i]) spk_hdp_free(p->workers[i]->h);
        free(p->workers[i]);
    }
    free(p->slot);
    free(p->cache);
    return ok;
}

int spk_pyramid_bake(spk_board *b, spk_baker *writer)
{
    pool p = {0};
    p.b = b;
    p.baker = writer;
    return execute(&p);
}

int spk_pyramid_match(spk_board *b, uint8_t *matches)
{
    pool p = {0};
    p.b = b;
    p.matches = matches;
    return execute(&p);
}

int spk_pyramid_restore(spk_board *b, uint8_t *file, const uint8_t *matches, spk_wait_fn wait, void *context)
{
    pool p = {0};
    p.b = b;
    p.output = file;
    p.restore = matches;
    p.wait = wait;
    p.context = context;
    return execute(&p);
}
