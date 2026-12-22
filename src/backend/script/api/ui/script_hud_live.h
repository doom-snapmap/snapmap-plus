/* Readers for the shared 13954591 HUD layouts. Call inside a UI_FAULT
 * boundary. Objects never outlive the native callback that supplied them. */
#ifndef SH_HUD_LIVE_H
#define SH_HUD_LIVE_H
#include "script_api_hud.h"
#include "script_ui.h"
#include "../../script_api_reflect.h"
#include "../../script_hook_sites.h"
#include "../../../strids.h"
#include "../../../entity.h"
#include "../../../engine_globals.h"

typedef unsigned char *hud_ptr;
#define PTR(p,o) UI_FIELD(p,o,hud_ptr)
#define INT32_AT(p,o) UI_FIELD(p,o,int)
#define BYTE_AT(p,o) UI_FIELD(p,o,unsigned char)
#define FLOAT_AT(p,o) UI_FIELD(p,o,float)
#define VFN(p,o,type) ((type)PTR(PTR(p,0),o))
#define COPY(dest,src) hud_copy(dest,sizeof(dest),src)
#define STR(dest,p) hud_string_copy(dest,sizeof(dest),p)
#define LABEL(dest,id) hud_label(dest,sizeof(dest),id)
#define ASSET(dest,p) COPY(dest,sh_script_reflect_name_of(p))

static inline float real_at(hud_ptr p, int off)
{
    float v = FLOAT_AT(p,off);
    return isfinite(v) ? v : 0;
}
static inline float unit(float v) { return fminf(1, fmaxf(v, 0)); }
static inline int millis(long long ticks)
{
    return (int)min(INT_MAX, max(0LL, ticks) * 1000 / 960);
}
static inline void hud_copy(char *out, size_t size, const char *s)
{
    if (!s) { *out = 0; return; }
    size_t len = strnlen(s, size);
    if (len == size) {
        len--;
        while (len && ((unsigned char)s[len] & 0xc0) == 0x80) --len;
    }
    memcpy(out, s, len);
    out[len] = 0;
}
static inline void hud_label(char *out, size_t size, unsigned id)
{
    char *label = sh_strids_label_id(id);
    hud_copy(out, size, label);
    free(label);
}
static inline void hud_string_copy(char *out, size_t size, hud_ptr str)
{
    int n = INT32_AT(str,8);
    const char *s = (const char *)PTR(str,16);
    *out = 0;
    if (n <= 0 || n > 65536 || !s || s[n]) return;
    char *label = !_strnicmp(s, "#str_", 5) ? sh_strids_label(s) : NULL;
    hud_copy(out, size, label ? label : s);
    free(label);
}
static inline int hud_count(hud_ptr list, int limit)
{
    int n = INT32_AT(list,8);
    return n > 0 && n <= limit && n <= INT32_AT(list,12) && PTR(list,0) ? n : 0;
}
static inline hud_ptr hud_list_row(hud_ptr list, int index, int size)
{
    if ((unsigned)index >= (unsigned)hud_count(list, 65536)) return NULL;
    uintptr_t data = (uintptr_t)PTR(list,0), offset = (uintptr_t)index * size;
    return data <= UINTPTR_MAX - offset - size ? (hud_ptr)(data + offset) : NULL;
}
static inline int hud_is(hud_ptr p, const char *type)
{
    const char *cls = p ? sh_rtti_class_of((const void *const *)PTR(p,0)) : NULL;
    return cls && (!strcmp(cls,type) || sh_rtti_is_a(cls,type));
}
static inline hud_ptr hud_ref(hud_ptr ref, const char *type)
{
    int id = INT32_AT(ref,0);
    if (id == 0x1fffffe || id != INT32_AT(ref,4)) return NULL;
    hud_ptr p = PTR(ref,8);
    return p && (!type || hud_is(p,type)) ? p : NULL;
}
static inline hud_ptr hud_screen(hud_ptr p)
{
    hud_ptr m = PTR(p,0x14060);
    return m ? PTR(m,0x908) : NULL;
}
static inline void hud_color(float color[4], hud_ptr src)
{
    for (int i = 0; i < 4; ++i) color[i] = unit(real_at(src,i*4));
}
static inline void *hud_sig(const uint8_t *base, sh_sig_id id)
{
    sig_result r;
    return sh_sig_resolve_id(base, id, &r) == SIG_OK ? (void *)r.addr : NULL;
}
void sh_hud_readers_init(const uint8_t *base);
void sh_hud_attack(void *player, int down);
void sh_hud_observe_start(void);
#endif
