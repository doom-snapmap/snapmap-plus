/* Font source files are build inputs. Play consumes only the material,
 * the one-mip atlas and the metrics retained in the selected catalog row. */
#define COBJMACROS
#include "modbundle_internal.h"
#include "modfont.h"
#include "snappack_internal.h"
#include <wincodec.h>
#include <math.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "gdi32.lib")

static int codepoint(const char *s)
{
    size_t n = strlen(s);
    if (n == 1 && (unsigned char)*s < 128) return (unsigned char)*s;
    if (n && n <= 7 && strspn(s, "0123456789") == n) return atoi(s);
    wchar_t w[2];
    int count = n && n <= 4 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)n, w, 2) : 0;
    if (count == 1) return w[0];
    if (count == 2 && w[0] >= 0xd800 && w[0] <= 0xdbff)
        return 0x10000 + (w[0]-0xd800)*1024 + w[1]-0xdc00;
    return -1;
}

static int glyph_order(const void *l, const void *r)
{
    return (int)((const sh_font_glyph *)l)->code - (int)((const sh_font_glyph *)r)->code;
}

static int pair_order(const void *l, const void *r)
{
    uint64_t a = ((const sh_font_pair *)l)->key, b = ((const sh_font_pair *)r)->key;
    return (a > b) - (a < b);
}

void sh_font_release(sh_custom_font *f)
{
    if (f && !InterlockedDecrement(&f->refs)) {
        free(f->glyphs);
        free(f->pairs);
        free(f);
    }
}

static int dimension(const mpj *row, const char *name)
{
    const mpj *v = mpj_get(row, name);
    double x = mpj_num(v);
    return x >= 1 && x <= 65535 && (int)x == x ? (int)x : 0;
}

sh_custom_font *sh_font_load(const mpj *row, const char *salt)
{
    const char *id = hud_string(row, "id");
    const mpj *m = mpj_get(row, "metrics"), *glyphs = mpj_get(m, "glyphs"), *pairs = mpj_get(m, "kerning");
    int w = dimension(m, "atlas_width"), h = dimension(m, "atlas_height");
    if (!id || !w || !h || !glyphs || glyphs->type != MPJ_OBJ || !glyphs->n) return NULL;
    sh_custom_font *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->refs = 1;
    if (snprintf(f->key, sizeof f->key, "mods/%s/fonts/%s", salt, id) >= (int)sizeof f->key ||
        !hud_material(row, HUD_FONT, salt, f->material, sizeof f->material)) goto fail;
    f->line_height = (float)dimension(m, "line_height");
    f->ascent = (float)mpj_num(mpj_get(m, "baseline"));
    f->descent = f->line_height - f->ascent;
    if (!f->line_height || !mpj_is_num(mpj_get(m, "baseline")) ||
        !(f->ascent >= 0 && f->ascent <= f->line_height)) goto fail;
    f->glyphs = calloc(glyphs->n, sizeof *f->glyphs);
    if (!f->glyphs) goto fail;
    for (int i = 0; i < glyphs->n; i++) {
        const mpj *row_g = glyphs->items[i];
        sh_font_glyph *g = f->glyphs + i;
        int cp = codepoint(glyphs->keys[i]);
        if (cp <= 0 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ||
            strlen(glyphs->keys[i]) != glyphs->klens[i]) goto fail;
        g->code = cp;
        static const char *const fields[] = { "x", "y", "w", "h", "advance", "x_off", "y_off" };
        float v[7] = {0};
        for (int j = 0; j < 7; j++) {
            const mpj *a = mpj_get(row_g, fields[j]);
            if (j >= 5 && !a) continue;
            if (!mpj_is_num(a) || !(fabs(mpj_num(a)) <= 65535)) goto fail;
            v[j] = (float)mpj_num(a);
        }
        if (v[0] < 0 || v[1] < 0 || v[2] < 0 || v[3] < 0 || v[0]+v[2] > w || v[1]+v[3] > h) goto fail;
        g->s1 = v[0]/w; g->t1 = v[1]/h; g->s2 = (v[0]+v[2])/w; g->t2 = (v[1]+v[3])/h;
        g->w = v[2]; g->h = v[3]; g->advance = v[4]; g->x_off = v[5]; g->y_off = v[6];
    }
    f->count = glyphs->n;
    qsort(f->glyphs, f->count, sizeof *f->glyphs, glyph_order);
    for (int i = 1; i < f->count; i++) if (f->glyphs[i-1].code == f->glyphs[i].code) goto fail;
    if (pairs && pairs->type != MPJ_ARR) goto fail;
    if (pairs && pairs->n) {
        if (!(f->pairs = calloc(pairs->n, sizeof *f->pairs))) goto fail;
        for (int i = 0; i < pairs->n; i++) {
            const mpj *p = pairs->items[i];
            if (p->type != MPJ_ARR || p->n != 3) goto fail;
            double a = mpj_num(p->items[0]), b = mpj_num(p->items[1]), amount = mpj_num(p->items[2]);
            if (!(a >= 1 && a <= 0x10ffff && a == (int)a && b >= 1 && b <= 0x10ffff && b == (int)b &&
                  mpj_is_num(p->items[2]) && fabs(amount) <= 65535)) goto fail;
            f->pairs[i].key = ((uint64_t)a << 32) | (uint32_t)b;
            f->pairs[i].amount = (float)amount;
        }
        f->npairs = pairs->n;
        qsort(f->pairs, f->npairs, sizeof *f->pairs, pair_order);
        for (int i = 1; i < f->npairs; i++) if (f->pairs[i-1].key == f->pairs[i].key) goto fail;
    }
    return f;
fail:
    sh_font_release(f);
    return NULL;
}

static unsigned be16(const BYTE *p) { return ((unsigned)p[0] << 8) | p[1]; }
static unsigned be32(const BYTE *p) { return (be16(p) << 16) | be16(p+2); }
static void put32(BYTE *p, unsigned x)
{
    p[0] = (BYTE)(x >> 24); p[1] = (BYTE)(x >> 16); p[2] = (BYTE)(x >> 8); p[3] = (BYTE)x;
}

/* BIM v7, format 3. SnapPack recognizes this header and splits RGBA
 * into byte planes. Alpha stays straight so guiBlend can tint the text. */
static BYTE *new_atlas(unsigned w, unsigned h, size_t *len)
{
    size_t pixels = (size_t)w*h;
    if (!pixels || pixels > (UINT_MAX-62)/4) return NULL;
    *len = 62 + 4*pixels;
    BYTE *b = calloc(1, *len);
    if (!b) return NULL;
    put32(b+4, 0x074d4942);
    put32(b+12, w); put32(b+16, h); put32(b+24, 1);
    b[32] = 3; b[36] = 5;
    put32(b+50, w); put32(b+54, h); put32(b+58, (unsigned)pixels*4);
    return b;
}

/* GDI memory fonts cannot be enumerated. Read the Windows family and
 * style from this sfnt and verify the selected face before measuring it. */
static const BYTE *sfnt(const BYTE *src, size_t n, const char *tag, size_t *len)
{
    if (n < 12 || be16(src+4) > (n-12)/16) return NULL;
    for (unsigned i = 0; i < be16(src+4); i++) {
        const BYTE *t = src+12+16*i;
        if (memcmp(t, tag, 4)) continue;
        size_t off = be32(t+8);
        *len = be32(t+12);
        if (off <= n && *len <= n-off) return src+off;
    }
    return NULL;
}

static int family_name(const BYTE *p, size_t n, WCHAR out[LF_FACESIZE])
{
    if (!p || n < 6 || be16(p+2) > (n-6)/12) return 0;
    int found = 0;
    for (unsigned i = 0; i < be16(p+2); i++) {
        const BYTE *r = p+6+12*i;
        size_t at = be16(p+4)+be16(r+10), len = be16(r+8);
        if ((be16(r) != 3 && be16(r) != 0) || be16(r+6) != 1 || !len || len%2 ||
            len/2 >= LF_FACESIZE || at+len > n) continue;
        for (size_t k = 0; k < len/2; k++) out[k] = (WCHAR)be16(p+at+2*k);
        out[len/2] = 0;
        found = 1;
        if (be16(r+4) == 0x409) break;
    }
    return found;
}

static int printable(unsigned cp) { return (cp >= 32 && cp <= 126) || (cp >= 160 && cp <= 255); }

static int rasterize(BYTE *src, size_t n, mpj *m, BYTE **image, size_t *len)
{
    static SRWLOCK lock = SRWLOCK_INIT;
    size_t size = 0, os_len = 0;
    WCHAR face[LF_FACESIZE];
    const BYTE *names = sfnt(src, n, "name", &size), *os = sfnt(src, n, "OS/2", &os_len);
    if (n > MAXDWORD || !family_name(names, size, face)) return 0;
    int weight = os && os_len >= 6 ? (int)be16(os+4) : FW_NORMAL;
    int italic = os && os_len >= 64 && (be16(os+62) & 1);
    DWORD count = 0;
    /* AddFontMemResourceEx is process-wide. Keep concurrent builds of
     * different versions of the same family from selecting one another. */
    AcquireSRWLockExclusive(&lock);
    HANDLE resource = AddFontMemResourceEx(src, (DWORD)n, NULL, &count);
    HDC dc = resource ? CreateCompatibleDC(NULL) : NULL;
    HFONT font = dc ? CreateFontW(-48, 0, 0, 0, weight, italic, 0, 0, DEFAULT_CHARSET,
        OUT_OUTLINE_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face) : NULL;
    HGDIOBJ old = font ? SelectObject(dc, font) : NULL;
    TEXTMETRICW tm;
    MAT2 identity = { {0,1}, {0,0}, {0,0}, {0,1} };
    int ok = 0, x = 2, y = 2, shelf = 0;
    enum { SIDE = 1024 };
    BYTE *buf = NULL, *pixels = NULL;
    BITMAPINFO dib = {0};
    HBITMAP bitmap = NULL;
    HGDIOBJ old_bitmap = NULL;
    KERNINGPAIR *kern = NULL;
    mpj *glyphs, *pairs;
    if (!old || !GetTextMetricsW(dc, &tm) || GetFontData(dc, 0x656d616e, 0, NULL, 0) != size ||
        !(buf = malloc(size)) || GetFontData(dc, 0x656d616e, 0, buf, (DWORD)size) != size || memcmp(names, buf, size))
        goto done;
    free(buf); buf = NULL;
    /* A top-down 32-bit surface keeps the shelf origin at the top left.
     * GGO supplies individual coverage values, independent of ClearType. */
    dib.bmiHeader.biSize = sizeof dib.bmiHeader;
    dib.bmiHeader.biWidth = SIDE;
    dib.bmiHeader.biHeight = -SIDE;
    dib.bmiHeader.biPlanes = 1;
    dib.bmiHeader.biBitCount = 32;
    bitmap = CreateDIBSection(dc, &dib, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    if (!bitmap || !pixels || !(old_bitmap = SelectObject(dc, bitmap))) goto done;
    if (!mpj_set(m,"line_height",mpj_new_int(tm.tmHeight)) || !mpj_set(m,"baseline",mpj_new_int(tm.tmAscent)) ||
        !mpj_set(m,"atlas_width",mpj_new_int(SIDE)) || !mpj_set(m,"atlas_height",mpj_new_int(SIDE)) ||
        !mpj_set(m,"glyphs",mpj_new(MPJ_OBJ)) || !mpj_set(m,"kerning",mpj_new(MPJ_ARR))) goto done;
    glyphs = mpj_get(m, "glyphs"); pairs = mpj_get(m, "kerning");
    for (int i = 0; i < SIDE*SIDE; i++) ((DWORD *)pixels)[i] = 0x00ffffff;
    for (unsigned cp = 32; cp <= 255; cp++) {
        if (!printable(cp)) continue;
        GLYPHMETRICS gm;
        DWORD bytes = GetGlyphOutlineW(dc, cp, GGO_GRAY8_BITMAP, &gm, 0, NULL, &identity);
        if (bytes == GDI_ERROR || gm.gmBlackBoxX > SIDE-4 || gm.gmBlackBoxY > SIDE-4) goto done;
        int w = (int)gm.gmBlackBoxX, h = (int)gm.gmBlackBoxY, stride = (w+3)&~3;
        if (x+w+2 > SIDE) { y += shelf+4; x = 2; shelf = 0; }
        if (y+h+2 > SIDE) goto done;
        if (!bytes) w = h = 0;
        if (w && h) {
            if (bytes < (DWORD)(stride*h) || !(buf = malloc(bytes)) ||
                GetGlyphOutlineW(dc,cp,GGO_GRAY8_BITMAP,&gm,bytes,buf,&identity) != bytes) goto done;
            for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
                pixels[4*((y+j)*SIDE+x+i)+3] = (BYTE)((buf[stride*j+i]*255+32)/64);
            free(buf); buf = NULL;
        }
        char key[8];
        snprintf(key, sizeof key, "%u", cp);
        mpj *g = mpj_new(MPJ_OBJ);
        if (!g || !mpj_set(glyphs,key,g) || !mpj_set(g,"x",mpj_new_int(x)) || !mpj_set(g,"y",mpj_new_int(y)) ||
            !mpj_set(g,"w",mpj_new_int(w)) || !mpj_set(g,"h",mpj_new_int(h)) ||
            !mpj_set(g,"x_off",mpj_new_int(gm.gmptGlyphOrigin.x)) ||
            !mpj_set(g,"y_off",mpj_new_int(tm.tmAscent-gm.gmptGlyphOrigin.y)) ||
            !mpj_set(g,"advance",mpj_new_int(gm.gmCellIncX))) goto done;
        x += w+4;
        if (h > shelf) shelf = h;
    }
    count = GetKerningPairsW(dc, 0, NULL);
    if (count) {
        if (!(kern = calloc(count, sizeof *kern))) goto done;
        DWORD got = GetKerningPairsW(dc, count, kern);
        if (got != count) goto done;
        for (DWORD i = 0; i < got; i++) {
            KERNINGPAIR p = kern[i];
            if (!p.iKernAmount || !printable(p.wFirst) || !printable(p.wSecond)) continue;
            mpj *a = mpj_new(MPJ_ARR);
            if (!a || !mpj_push(pairs,a) || !mpj_push(a,mpj_new_int(p.wFirst)) ||
                !mpj_push(a,mpj_new_int(p.wSecond)) || !mpj_push(a,mpj_new_int(p.iKernAmount))) goto done;
        }
    }
    if (!(*image = new_atlas(SIDE, SIDE, len))) goto done;
    memcpy(*image+62, pixels, SIDE*SIDE*4);
    ok = 1;
done:
    free(buf); free(kern);
    if (old_bitmap) SelectObject(dc, old_bitmap);
    if (bitmap) DeleteObject(bitmap);
    if (old) SelectObject(dc, old);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    if (resource) RemoveFontMemResourceEx(resource);
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

static int read_png(BYTE *src, size_t n, unsigned w, unsigned h, BYTE *dst)
{
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT x, y;
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int ok = n <= UINT_MAX && n >= 8 && !memcmp(src, "\211PNG\r\n\032\n", 8) &&
        SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IWICImagingFactory, (void **)&factory)) &&
        SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
        SUCCEEDED(IWICStream_InitializeFromMemory(stream, src, (DWORD)n)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                           WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) &&
        SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &x, &y)) && x == w && y == h &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &conv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA,
                                               WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, 4*w, 4*w*h, dst));
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

static int read_tga(const BYTE *p, size_t n, unsigned w, unsigned h, BYTE *dst)
{
    if (n < 18 || p[1] || (p[2] != 2 && p[2] != 10 && p[2] != 3 && p[2] != 11) ||
        p[12]+256u*p[13] != w || p[14]+256u*p[15] != h || (p[17]&192)) return 0;
    int gray = (p[2]&7) == 3;
    if (gray ? p[16] != 8 : (p[16] != 24 && p[16] != 32)) return 0;
    unsigned step = p[16]/8, run = 0, repeat = 0;
    size_t at = 18+p[0];
    for (unsigned i = 0; i < w*h; i++) {
        if (!run) {
            unsigned tag = 0;
            if (at >= n) return 0;
            if (p[2] & 8) tag = p[at++];
            run = (tag&127)+1; repeat = tag&128;
            if (run > w*h-i) return 0;
        }
        if (at+step > n) return 0;
        unsigned x = i%w, y = i/w;
        if (p[17]&16) x = w-1-x;
        if (!(p[17]&32)) y = h-1-y;
        BYTE *d = dst+4*(y*w+x);
        d[0] = gray ? 255 : p[at+2]; d[1] = gray ? 255 : p[at+1]; d[2] = gray ? 255 : p[at];
        d[3] = gray ? p[at] : step == 4 ? p[at+3] : 255;
        if (!--run || !repeat) at += step;
    }
    return 1;
}

/* Only open a path recorded by the ordinary walk, which rejects links and
 * non-portable names. A descriptor cannot name a file outside the mod. */
static BYTE *font_source(mb_walk *w, const char *file, size_t *len)
{
    if (!file) return NULL;
    for (int i = 0; w->font_files && i < w->font_files->n; i++) {
        const char *path = w->font_files->items[i]->text;
        if (_stricmp(path, file)) continue;
        wchar_t *full = mb_file_wpath(w->root, path);
        BYTE *data = full ? mb_read_wfile(full, UINT_MAX, len) : NULL;
        free(full);
        return data;
    }
    return NULL;
}

static int read_bitmap(mb_walk *walk, const mpj *m, BYTE **out, size_t *len)
{
    const char *file = hud_string(m, "texture");
    unsigned w = dimension(m, "atlas_width"), h = dimension(m, "atlas_height");
    if (!w || !h || !file) return 0;
    size_t n;
    BYTE *src = font_source(walk, file, &n);
    if (!src) return 0;
    int ok = 0;
    if (mb_ends(file, ".bimage")) {
        const spk_span whole = {0};
        if (n >= 62 && be32(src+12) == w && be32(src+16) == h && be32(src+50) == w && be32(src+54) == h &&
            spk_bimage(src, NULL, n, 0, &whole)) {
            *out = src; *len = n;
            return 1;
        }
    } else if ((*out = new_atlas(w, h, len)) != NULL) {
        ok = mb_ends(file, ".png") ? read_png(src,n,w,h,*out+62) :
             mb_ends(file, ".tga") && read_tga(src,n,w,h,*out+62);
    }
    free(src);
    return ok;
}

static int emit_file(mb_walk *w, const char *path, const void *data, size_t size)
{
    wchar_t *file = mb_compiled_path(w->root, path, 1);
    size_t old_size = 0;
    BYTE *old = file ? mb_read_wfile(file, size, &old_size) : NULL;
    int ok = file && ((old && old_size == size && !memcmp(old,data,size)) || mb_write_wfile(file,data,size));
    free(old); free(file);
    if (ok) mb_walk_file(w, path, size);
    return ok;
}

static int compile_font(mb_walk *w, mpj *row, const char *id, const char *file)
{
    size_t n, len = 0;
    BYTE *data = font_source(w, file, &n), *image = NULL;
    if (!data) return 0;
    int bitmap = mb_ends(file,".json");
    mpj *m = bitmap ? mpj_parse_decoded((const char *)data,n,64) : mpj_new(MPJ_OBJ);
    int ok = m && (bitmap ? read_bitmap(w,m,&image,&len) :
                    (mb_ends(file,".ttf") || mb_ends(file,".otf")) && rasterize(data,n,m,&image,&len));
    free(data);
    if (ok) {
        const char *name = hud_string(m,"name");
        if (name && !mpj_get(row,"name")) ok = mpj_set(row,"name",mpj_new_str(name));
        mpj_drop(m,"texture"); mpj_drop(m,"name");
        if (!mpj_get(m,"baseline")) ok &= mpj_set(m,"baseline",mpj_new_int(dimension(m,"line_height")));
        ok &= mpj_set(m,"ascent",mpj_clone(mpj_get(m,"baseline")));
        ok &= mpj_set(m,"descent",mpj_new_int(dimension(m,"line_height")-mpj_int(mpj_get(m,"baseline"))));
        ok &= mpj_set(row,"metrics",m);
        m = NULL;
        sh_custom_font *font = sh_font_load(row,w->b->id);
        if (!font) ok = 0;
        sh_font_release(font);
    }
    if (ok) {
        char path[SH_HUD_KEY_CAP+64], decl[SH_HUD_KEY_CAP+96];
        snprintf(path,sizeof path,"images/__sh_fonts/%s.bimage",id);
        ok = emit_file(w,path,image,len);
        snprintf(path,sizeof path,"materials/__sh_fonts/%s.decl",id);
        snprintf(decl,sizeof decl,"{\nstageprogram guiblend\ntransmap \"images/__sh_fonts/%s.tga\"\n}\n",id);
        ok = ok && emit_file(w,path,decl,strlen(decl));
    }
    free(image); mpj_free(m);
    return ok;
}

static int file_order(const void *a, const void *b)
{
    return strcmp((*(mpj *const *)a)->text, (*(mpj *const *)b)->text);
}

static int discover(mb_walk *w, mpj *root)
{
    mpj *list = mpj_get(root,"fonts");
    if (list && list->type != MPJ_ARR) return 0;
    int declared = list ? list->n : 0;
    if (!w->font_files) return 1;
    qsort(w->font_files->items,w->font_files->n,sizeof(mpj *),file_order);
    for (int i = 0; i < w->font_files->n; i++) {
        const char *path = w->font_files->items[i]->text;
        if (strchr(path+6,'/') || !(mb_ends(path,".ttf") || mb_ends(path,".otf") || mb_ends(path,".json"))) continue;
        int j = 0;
        for (; j < declared; j++) {
            const char *file = hud_string(list->items[j],"file");
            if (file && !_stricmp(file,path)) break;
        }
        if (j < declared) continue;
        char *id = sh_textn(path+6,(size_t)(strrchr(path,'.')-(path+6)));
        if (!id) return 0;
        mpj *row = (mpj *)hud_row(root,HUD_FONT,id);
        if (row && mpj_get(row,"file")) {
            free(id);
            continue;
        }
        if (!list && !mpj_set(root,"fonts",list = mpj_new(MPJ_ARR))) { free(id); return 0; }
        if (!row && (!mpj_push(list,row = mpj_new(MPJ_OBJ)) || !mpj_set(row,"id",mpj_new_str(id)))) {
            free(id); return 0;
        }
        free(id);
        if (!mpj_set(row,"file",mpj_new_str(path))) return 0;
    }
    return 1;
}

void mb_hud_compile(mb_walk *w)
{
    sh_mb_bundle *b = w->b;
    if (!w->font_files && !hud_has_catalog(b->extra)) return;
    mpj *root = b->extra ? mpj_parse_decoded(b->extra,strlen(b->extra),128) : mpj_new(MPJ_OBJ);
    if (!root || (w->authored && !discover(w, root))) mb_error(b,"Use an array for fonts in mod.json.");
    for (int k = 0; k < HUD_KINDS && !b->errors; k++) {
        const char *kind = hud_catalogs[k];
        const mpj *list = mpj_get(root,kind);
        if (!list) continue;
        if (list->type != MPJ_ARR) { mb_error(b,"mod.json %s must be an array",kind); break; }
        for (int i = 0; i < list->n && !b->errors; i++) {
            mpj *row = list->items[i];
            const char *id = hud_string(row,"id");
            if (!id || strspn(id,"abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(id) ||
                7+strlen(b->id)+strlen("player_huds")+strlen(id) >= SH_HUD_KEY_CAP ||
                hud_row(root,k,id) != row) {
                mb_error(b,"Give each %s entry a unique short id using a-z, 0-9, _ or -.",kind);
                break;
            }
            if (k == HUD_FONT && w->authored) {
                const char *file = hud_string(row,"file");
                if (!file) { mb_error(b,"Give font %s a file under fonts/.",id); break; }
                if (!compile_font(w,row,id,file)) {
                    mb_error(b,"Check %s and its glyphs, texture and dimensions, then refresh the mod.",file);
                    break;
                }
                if (!mpj_get(row,"name")) {
                    char title[SH_HUD_KEY_CAP];
                    strcpy_s(title,sizeof title,id);
                    for (int j = 0; title[j]; j++) {
                        if (title[j]=='_' || title[j]=='-') title[j]=' ';
                        else if (!j || title[j-1]==' ') title[j]=(char)toupper((unsigned char)title[j]);
                    }
                    if (!mpj_set(row,"name",mpj_new_str(title))) mb_error(b,"out of memory");
                }
            }
            const char *name = hud_string(row,"name");
            const mpj *desc = mpj_get(row,"description"), *size = mpj_get(row,"size");
            if (!name || !name[strspn(name," \r\n\t")] || (desc && desc->type != MPJ_STR) ||
                (k == HUD_CROSS && size && !(mpj_num(size)>0 && mpj_num(size)<=65535)))
                mb_error(b,"Check the name, description and size of %s/%s in mod.json.",kind,id);
        }
    }
    /* An atlas without a font adds no catalog. Keep absent metadata absent in the build hash. */
    if (!b->errors && root && root->n) {
        char *text = mpj_dump_canonical(root,NULL,NULL,0);
        if (text) { free(b->extra); b->extra = text; }
        else mb_error(b,"Could not save HUD metrics. Use plain decimal pixel values.");
    }
    mpj_free(root);
}

void mb_hud_check(sh_mb_bundle *b)
{
    mpj *root = hud_extra(b->extra);
    for (int k = 0; root && k < HUD_KINDS; k++) {
        const mpj *list = mpj_get(root,hud_catalogs[k]);
        for (int i = 0; list && i < list->n; i++) {
            const mpj *row = list->items[i];
            const char *id = hud_string(row,"id"), *script = hud_string(row,"script");
            char buf[SH_HUD_KEY_CAP];
            const char *material = hud_material(row,k,b->id,buf,sizeof buf);
            int entry = 0, mat = 0;
            for (size_t j = 0; j < b->file_count; j++) {
                const sh_mb_file *f = b->files+j;
                if (script && !_stricmp(f->request,script) && sh_mb_script_request(f->request,NULL,NULL)==SH_MB_SCRIPT_ENTRY) entry = 1;
                if (material && f->pname && !_stricmp(f->pname,material) && f->ptype && !_stricmp(f->ptype,"material")) mat = 1;
            }
            if (k == HUD_FONT) {
                sh_custom_font *font = sh_font_load(row,b->id);
                if (!font || !mat) mb_error(b,"Give font %s a .ttf, .otf or bitmap .json file in fonts/.",id);
                sh_font_release(font);
            } else if ((script && !entry) || (material && !mat) || (!entry && (k == HUD_THEME || !mat)))
                mb_error(b,"Check the %s/%s script or material path in mod.json.",hud_catalogs[k],id);
        }
    }
    mpj_free(root);
}
