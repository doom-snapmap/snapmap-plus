/* Shared source grammar for the enemy actor, its build products and their labels. */
#ifndef SH_ENEMY_PLACEMENT_H
#define SH_ENEMY_PLACEMENT_H
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "sdkparse.h"

typedef struct enemy_placement {
    int toybox;
    char title[128], description[512], category[128], icon[256], tab[128], joint[128];
    double scale;
} enemy_placement;

static inline int enemy_placement_field(const sdk_atom *key)
{
    static const char *const fields[] = {
        "toybox", "description", "category", "icon", "tab", "head_joint", "headshot_scale"
    };
    for (int i = 0; i < 7; ++i) if (sdk_is(key, fields[i])) return i;
    return -1;
}

static inline int enemy_placement_read(const sdk_doc *doc, enemy_placement *p, char *why, size_t cap)
{
    char *names[] = { NULL, p->description, p->category, p->icon, p->tab, p->joint };
    const size_t sizes[] = { 0, sizeof p->description, sizeof p->category, sizeof p->icon, sizeof p->tab, sizeof p->joint };
    unsigned seen = 0;
    memset(p, 0, sizeof *p);
    p->scale = 2;
    const sdk_item *name = sdk_find(doc->root, "name");
    if (name && name->count == 2) sdk_text(name->atoms + 1, p->title, sizeof p->title);
    for (size_t i = 1; i < doc->root->count; ++i) {
        const sdk_item *it = doc->root->items + i;
        int field = it->count ? enemy_placement_field(it->atoms) : -1;
        if (field < 0) continue;
        const sdk_atom *v = it->count == 2 ? it->atoms + 1 : NULL;
        char key[32];
        sdk_text(it->atoms, key, sizeof key);
        if (seen & (1u << field)) {
            sdk_say(why, cap, doc, it->line, "Write '%s' only once per enemy.", key);
            return 0;
        }
        seen |= 1u << field;
        if (!field) {
            if (v && (sdk_is(v, "yes") || sdk_is(v, "true"))) p->toybox = 1;
            else if (!v || !(sdk_is(v, "no") || sdk_is(v, "false"))) {
                sdk_say(why, cap, doc, it->line, "Set 'toybox' to yes or no.");
                return 0;
            }
        } else if (field == 6) {
            if (!v || v->kind != SDK_A_NUMBER || !(v->num > 0) || !isfinite((float)v->num) || !(float)v->num) {
                sdk_say(why, cap, doc, it->line, "Give 'headshot_scale' a positive number.");
                return 0;
            }
            p->scale = v->num;
        } else {
            if (!v || (v->kind != SDK_A_WORD && v->kind != SDK_A_STRING) || !v->n || v->n >= sizes[field] ||
                memchr(v->p, '\0', v->n)) {
                sdk_say(why, cap, doc, it->line, "Give '%s' one name or quoted string shorter than %zu bytes.", key, sizes[field]);
                return 0;
            }
            sdk_text(v, names[field], sizes[field]);
            if ((field == 3 || field == 5) && strpbrk(names[field], "\"\\\n\r{}; \t")) {
                sdk_say(why, cap, doc, it->line, "Give '%s' a single valid path or joint name.", key);
                return 0;
            }
        }
    }
    if ((seen & (1u << 6)) && !*p->joint) {
        sdk_say(why, cap, doc, doc->root->line, "Name the 'head_joint' that uses 'headshot_scale'.");
        return 0;
    }
    if (!*p->description && *p->title) strcpy_s(p->description, sizeof p->description, p->title);
    return 1;
}

/* Keys depend on the full logical actor ID, independent of file enumeration and of the visible title. */
static inline unsigned long long enemy_key(const char *name)
{
    unsigned long long h = 14695981039346656037ull;
    for (; *name; name++) h = (h ^ (unsigned char)*name) * 1099511628211ull;
    return h;
}

/* A supplied #str_ key already has a translation. Only literal labels get
 * a new string entry from the SDK's entity row provider. */
static inline int enemy_string_key(char *key, size_t cap, const char *name, const char *field, const char *text)
{
    if (!_strnicmp(text, "#str_", 5) && text[5] && strlen(text + 5) < cap &&
        strspn(text + 5, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == strlen(text + 5)) {
        strcpy_s(key, cap, text + 5);
        return 0;
    }
    snprintf(key, cap, "sh_enemy_%016llx_%s", enemy_key(name), field);
    return 1;
}
#endif
