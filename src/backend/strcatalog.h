/* Merge older mod tables by engine key before salting or slicing. */
#ifndef SH_STRCATALOG_H
#define SH_STRCATALOG_H
#include <stdlib.h>
#include <string.h>
#include "mp_json.h"
#include "config_json.h"
#include "strkeys.h"

typedef struct sh_catalog_row {
    mpj *source;
    int index, raw, priority;
    const char *name, *bucket;
} sh_catalog_row;

static inline int sh_catalog_order(const void *a, const void *b)
{
    const sh_catalog_row *x = a, *y = b;
    int order = x->raw - y->raw;
    if (!order) order = _stricmp(x->name, y->name);
    if (!order) order = x->priority - y->priority;
    if (!order) order = _stricmp(x->bucket, y->bucket);
    return order ? order : strcmp(x->bucket, y->bucket);
}

/* A file collection uses "" for editor/strings.json and the complete leaf
 * for each older file. Inline tables can mix direct text and old objects.
 * Validate lower-priority entries too, before transferring ownership. */
static inline int sh_catalog_fold(mpj *table, int files, const char **duplicate)
{
    size_t count = 0, used = 0;
    sh_catalog_row *rows;
    mpj *flat;
    int nested = 0;
    if (!table || table->type != MPJ_OBJ) return 0;
    for (int i = 0; i < table->n; i++) {
        mpj *v = table->items[i];
        if ((!files && !table->klens[i]) || strlen(table->keys[i]) != table->klens[i]) return 0;
        if (v->type == MPJ_OBJ) { nested = 1; count += v->n; }
        else if (!files && v->type == MPJ_STR && strlen(v->text) == v->len) count++;
        else return 0;
    }
    if (!nested && !duplicate) return 1;
    rows = calloc(count + 1, sizeof *rows);
    if (!rows) return 0;
    for (int i = 0; i < table->n; i++) {
        int direct = table->items[i]->type == MPJ_STR;
        mpj *source = direct ? table : table->items[i];
        const char *bucket = direct ? "" : table->keys[i];
        for (int j = direct ? i : 0; j < (direct ? i + 1 : source->n); j++) {
            const mpj *v = source->items[j];
            const char *key = source->keys[j];
            sh_catalog_row *row = rows + used++;
            if (!*key || strlen(key) != source->klens[j] || v->type != MPJ_STR || strlen(v->text) != v->len) {
                free(rows);
                return 0;
            }
            row->source = source;
            row->index = j;
            row->bucket = bucket;
            row->priority = !*bucket ? 0 : !_stricmp(bucket, files ? "en.json" : "en") ? 1 : 2;
            row->raw = sh_strkey_author(key, source->klens[j], &row->name, NULL) == SH_STRKEY_RAW;
        }
    }
    qsort(rows, used, sizeof *rows, sh_catalog_order);
    for (size_t i = 1; i < used; i++) {
        if (!sh_catalog_order(&rows[i-1], &rows[i])) {
            if (duplicate) *duplicate = rows[i].name;
            free(rows);
            return 0;
        }
    }
    if (!nested) { free(rows); return 1; }
    flat = mpj_new(MPJ_OBJ);
    if (!flat) { free(rows); return 0; }
    for (size_t i = 0; i < used; i++) {
        mpj *source = rows[i].source;
        int j = rows[i].index;
        if (i && rows[i].raw == rows[i-1].raw && !_stricmp(rows[i].name, rows[i-1].name)) continue;
        if (!mpj_obj_append(flat, source->keys[j], source->klens[j], source->items[j])) {
            free(rows);
            mpj_free(flat);
            return 0;
        }
        source->keys[j] = NULL;
        source->items[j] = NULL;
    }
    free(rows);
    mpj old = *table;
    *table = *flat;
    *flat = old;
    mpj_free(flat);
    return 1;
}

/* Runtime consumers normally receive a flat validated extra. Also accept a
 * legacy snapshot supplied directly, with the same precedence as a build. */
static inline int sh_catalog_read(const char *json, sh_json_object *out)
{
    if (!json || !sh_json_parse_object(json, strlen(json), 2, out)) return 0;
    for (size_t i = 0; i < out->count; i++) {
        if (*out->members[i].value_json == '"') continue;
        sh_json_object_free(out);
        mpj *table = mpj_parse_decoded(json, strlen(json), 2);
        size_t n = 0;
        char *flat = sh_catalog_fold(table, 0, NULL) ? mpj_dump_canonical(table, &n, NULL, 0) : NULL;
        int ok = flat && sh_json_parse_object(flat, n, 1, out);
        free(flat);
        mpj_free(table);
        return ok;
    }
    return 1;
}
#endif
