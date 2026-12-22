#ifndef SH_MODFONT_H
#define SH_MODFONT_H
#include "player_hud_def.h"
#include <stdint.h>
#include <stdlib.h>

typedef struct sh_font_glyph {
    uint32_t code;
    float s1, t1, s2, t2, w, h, x_off, y_off, advance;
} sh_font_glyph;

typedef struct sh_font_pair { uint64_t key; float amount; } sh_font_pair;
typedef struct sh_custom_font {
    char key[SH_HUD_KEY_CAP], material[SH_HUD_KEY_CAP];
    float line_height, ascent, descent;
    sh_font_glyph *glyphs;
    sh_font_pair *pairs;
    int count, npairs;
    volatile long refs;
} sh_custom_font;

/* Metrics in the canonical font row travel with the atlas. The game and
 * builder both validate them before use, including composed units. */
sh_custom_font *sh_font_load(const mpj *row, const char *salt);
void sh_font_release(sh_custom_font *font);
static inline const sh_font_glyph *sh_font_lookup(const sh_custom_font *font, uint32_t code)
{
    int lo = 0, hi = font->count;
    while (lo < hi) {
        int mid = lo + (hi - lo)/2;
        if (font->glyphs[mid].code < code) lo = mid + 1;
        else hi = mid;
    }
    return lo < font->count && font->glyphs[lo].code == code ? font->glyphs + lo : NULL;
}
static inline float sh_font_kern(const sh_custom_font *font, uint32_t a, uint32_t b)
{
    uint64_t key = ((uint64_t)a << 32) | b;
    int lo = 0, hi = font->npairs;
    while (lo < hi) {
        int mid = lo + (hi - lo)/2;
        if (font->pairs[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < font->npairs && font->pairs[lo].key == key ? font->pairs[lo].amount : 0;
}
#endif
