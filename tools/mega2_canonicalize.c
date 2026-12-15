/* Build an independent canonical board. The source is always read-only.
 * L0 page IDs and bytes stay unchanged. Write the remaining pages in
 * raster order, updating the cell index as each page is appended. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "snappack_internal.h"
#include "snappack_recipe.h"
#include "file_digest.h"

typedef struct {
    HANDLE file;
    const uint8_t *view;
    uint8_t *index, *table;
    size_t offset;
    unsigned next, largest, coarsened;
} writer;

static const uint8_t *map_read(HANDLE file)
{
    HANDLE map = CreateFileMappingW(file,NULL,PAGE_READONLY,0,0,NULL);
    if (!map) return NULL;
    const uint8_t *view = MapViewOfFile(map,FILE_MAP_READ,0,0,0);
    CloseHandle(map);
    return view;
}

static int put(HANDLE file, const uint8_t *bytes, size_t len)
{
    while (len) {
        DWORD chunk = (DWORD)min(len,8u<<20), written;
        if (!WriteFile(file,bytes,chunk,&written,NULL) || written != chunk) return 0;
        bytes += chunk;
        len -= chunk;
    }
    return 1;
}

static int append(void *ctx, unsigned cell, unsigned old, const uint8_t *page, size_t len)
{
    writer *w = ctx;
    (void)old;
    if (!put(w->file,page,len)) return 0;
    for (int i = 0; i < 3; i++) w->largest = max(w->largest,spk_be16(page+4+2*i));
    w->coarsened += page[0] > 30;
    spk_put32(w->index+4*cell,w->next);
    spk_put64(w->table+16*w->next,w->offset);
    spk_put64(w->table+16*w->next+8,len);
    w->offset += len;
    w->next++;
    return 1;
}

static int advance(void *ctx, spk_board *b)
{
    writer *w = ctx;
    if (w->view) UnmapViewOfFile(w->view);
    w->view = map_read(w->file);
    b->data = w->view;
    return w->view != NULL;
}

static int bake(spk_board b, HANDLE out)
{
    writer w = {0};
    unsigned count = b.start[12];
    size_t directory = 4*SPK_CELLS+16*count;
    uint8_t header[SPK_HEADER_BYTES];
    memcpy(header,b.data,sizeof header);
    w.file = out;
    w.index = malloc(directory);
    if (!w.index) return 0;
    memcpy(w.index,b.index,directory);
    w.table = w.index+4*SPK_CELLS;
    b.index = w.index;
    b.table = w.table;
    w.next = b.start[1];
    w.offset = spk_u64(w.table+16*w.next);
    spk_baker writer_api = {&w,append,advance};
    int ok = put(out,b.data,w.offset) && spk_pyramid_bake(&b,&writer_api);
    if (w.view) UnmapViewOfFile(w.view);
    spk_put64(header+64,w.offset);
    spk_put64(header+56,w.offset+4*SPK_CELLS);
    LARGE_INTEGER zero = {0};
    ok = ok && w.next == count && put(out,w.index,directory) &&
         SetFilePointerEx(out,zero,NULL,FILE_BEGIN) && put(out,header,sizeof header);
    if (ok) printf("{\"bytes\":%zu,\"pages\":%u,\"l0\":%u,\"largest\":%u,\"coarsened\":%u}\n",
                   w.offset+directory,count,b.start[1],w.largest,w.coarsened);
    free(w.index);
    return ok;
}

static int record(HANDLE out, const wchar_t *root, const spk_board *b)
{
    LARGE_INTEGER size;
    if (!GetFileSizeEx(out,&size)) return 0;
    const uint8_t *file = map_read(out);
    if (!file) return 0;
    char sha[65];
    sh_file_digest digest;
    sh_file_digest_init(&digest,size.QuadPart);
    int ok = 1;
    for (size_t i = 0; ok && i < (size_t)size.QuadPart; i += SPK_SLICE)
        ok = sh_file_digest_update(&digest,file+i,(DWORD)min(SPK_SLICE,(size_t)size.QuadPart-i));
    ok = ok && sh_file_digest_final(&digest,sha);
    sh_file_digest_drop(&digest);
    UnmapViewOfFile(file);
    return ok && spk_recipe_record(root,sha,size.QuadPart,b->start[1],b->start[12],NULL,1);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 3 && argc != 4) {
        fputs("Usage: mega2_canonicalize input.mega2 new-output.mega2 [build-directory]\n",stderr);
        return 2;
    }
    HANDLE in = CreateFileW(argv[1],GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    LARGE_INTEGER size;
    const uint8_t *data = in != INVALID_HANDLE_VALUE && GetFileSizeEx(in,&size) ? map_read(in) : NULL;
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    spk_board b;
    int ok = 0;
    if (data && spk_board_open(&b,data,(size_t)size.QuadPart)) {
        HANDLE out = CreateFileW(argv[2],GENERIC_READ|GENERIC_WRITE,0,NULL,CREATE_NEW,0,NULL);
        if (out != INVALID_HANDLE_VALUE) {
            ok = bake(b,out);
            if (ok && argc == 4 && !record(out,argv[3],&b))
                fputs("Could not cache the pyramid. Publish will check the pages again.\n",stderr);
            CloseHandle(out);
            if (!ok) DeleteFileW(argv[2]);
        } else fputs("Choose a new writable output path.\n",stderr);
    }
    if (data) UnmapViewOfFile(data);
    if (!ok) fputs("Cannot build this board. Check the page layout, HD Photo profile and output path.\n",stderr);
    return !ok;
}
