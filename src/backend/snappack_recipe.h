/* Local, disposable proofs of page equality. A copied mod may contain
 * arbitrary .build files. Accept only records sealed for this Windows
 * user and bound to the already verified source digest and byte rule. */
#ifndef SH_SNAPPACK_RECIPE_H
#define SH_SNAPPACK_RECIPE_H
#include <windows.h>
#include <wincrypt.h>
#include <stdio.h>
#include "snappack_internal.h"
#include "snappack_pyramid.h"
#pragma comment(lib, "crypt32.lib")

#define SPK_RULE_VERSION 1u
#define SPK_PROOF_HEADER 84u

/* Root is the build or content directory. NULL matches on write means
 * the shared baker itself just produced every upper page. */
static inline int spk_recipe_record(const wchar_t *root, const char sha[65], uint64_t size,
                                    unsigned base, unsigned count, uint8_t *matches, int save)
{
    if (!root || !base || base >= count || count > SPK_CELLS || strlen(sha) != 64 ||
        strspn(sha,"0123456789abcdef") != 64) return 0;
    size_t cap = wcslen(root)+144;
    wchar_t *path = malloc(cap*sizeof *path);
    DWORD len = SPK_PROOF_HEADER+(count-base+7)/8;
    uint8_t header[SPK_PROOF_HEADER];
    memcpy(header,sha,64);
    spk_put64(header+64,size);
    spk_put32(header+72,SPK_RULE_VERSION);
    spk_put32(header+76,base);
    spk_put32(header+80,count);
    DATA_BLOB src = {0}, dst = {0};
    HANDLE h = INVALID_HANDLE_VALUE;
    int ok = 0;
    DWORD n;
    if (!path) return 0;
    if (save) CreateDirectoryW(root,NULL);
    DWORD root_attr = GetFileAttributesW(root);
    if (root_attr == INVALID_FILE_ATTRIBUTES || (root_attr&FILE_ATTRIBUTE_REPARSE_POINT)) goto done;
    int at = swprintf_s(path,cap,L"%ls\\pyramid",root);
    if (at < 0) goto done;
    if (save) CreateDirectoryW(path,NULL);
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) goto done;
    if (swprintf_s(path+at,cap-at,L"\\%hs.cache",sha) < 0) goto done;
    if (save) {
        src.cbData = len;
        src.pbData = calloc(1,len);
        if (!src.pbData) goto done;
        memcpy(src.pbData,header,sizeof header);
        for (unsigned i = base; i < count; i++) if (!matches || matches[i])
            src.pbData[SPK_PROOF_HEADER+(i-base)/8] |= (uint8_t)(1u<<((i-base)%8));
        if (!CryptProtectData(&src,L"SnapPack pyramid",NULL,NULL,NULL,CRYPTPROTECT_UI_FORBIDDEN,&dst)) goto done;
        wchar_t *tmp = malloc(cap*sizeof *tmp);
        if (!tmp) goto done;
        swprintf_s(tmp,cap,L"%ls.%lu.%lu.tmp",path,GetCurrentProcessId(),GetCurrentThreadId());
        h = CreateFileW(tmp,GENERIC_WRITE,0,NULL,CREATE_NEW,0,NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = WriteFile(h,dst.pbData,dst.cbData,&n,NULL) && n == dst.cbData;
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            ok = ok && MoveFileExW(tmp,path,MOVEFILE_REPLACE_EXISTING);
            if (!ok) DeleteFileW(tmp);
        }
        free(tmp);
    } else {
        h = CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT,NULL);
        LARGE_INTEGER bytes;
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h,&bytes) || bytes.QuadPart < len ||
            bytes.QuadPart > len+4096) goto done;
        src.cbData = (DWORD)bytes.QuadPart;
        src.pbData = malloc(src.cbData);
        if (!src.pbData || !ReadFile(h,src.pbData,src.cbData,&n,NULL) || n != src.cbData ||
            !CryptUnprotectData(&src,NULL,NULL,NULL,NULL,CRYPTPROTECT_UI_FORBIDDEN,&dst) ||
            dst.cbData != len || memcmp(dst.pbData,header,sizeof header)) goto done;
        for (unsigned i = base; i < count; i++)
            matches[i] = (dst.pbData[SPK_PROOF_HEADER+(i-base)/8]>>((i-base)%8))&1;
        ok = 1;
    }
done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    LocalFree(dst.pbData);
    free(src.pbData);
    free(path);
    return ok;
}
#endif
