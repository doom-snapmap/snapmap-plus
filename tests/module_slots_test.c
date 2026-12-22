#include "module_slots.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
static int expect, checks, failures;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)
static int count(const char *key, void *ctx)
{
    (void)ctx;
    return strcmp(key, "room") ? -1 : expect;
}
static mpj *make(const mpj *instance, void *ctx)
{
    char buf[4096], *p = buf;
    (void)instance;
    int n = *(int *)ctx;
    p += sprintf(p, "{\"instances\":[{\"moduleName\":\"room\"}],\"entities\":[");
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s{\"uniqueId\":%d,\"entityDef\":{\"className\":\"idSnapMapCapEntity\"}}", i ? "," : "", i);
    p += sprintf(p, "],\"instanceEntities\":{\"keyValues\":[0,%d,%d],\"values\":[", n, n);
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s%d", i ? "," : "", i);
    p += sprintf(p, "]},\"targets\":{\"connections\":[]},\"references\":{\"entityEntRefs\":{\"values\":[]},"
                    "\"entityVarRefs\":{\"values\":[]}},\"doorsAndCaps\":{\"portalDoors\":[");
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s%d", i ? "," : "", i);
    p += sprintf(p, "],\"portalFrames\":[");
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s-1", i ? "," : "");
    p += sprintf(p, "]}}");
    return mpj_parse(buf, p - buf);
}
int main(void)
{
    int counts[] = {0, 2, 0, 4}, keys[5];
    CHECK(sh_module_slots_prefix(counts, 4, keys) && keys[1] == 0 && keys[2] == 2 && keys[3] == 2 && keys[4] == 6);
    counts[2] = INT_MAX;
    CHECK(!sh_module_slots_prefix(counts, 4, keys));
    int two = 2;
    mpj *m = make(NULL, &two);
    char *json = mpj_dump(m, NULL), *fixed = NULL;
    mpj_free(m);
    for (int i = 0; i < 2; i++) {
        expect = i ? 0 : 4;
        CHECK(!sh_module_slots_prepare(json, strlen(json), count, NULL, NULL, &fixed));
        CHECK(sh_module_slots_prepare(json, strlen(json), count, make, &expect, &fixed));
        if (!fixed)
            return 1;
        free(json);
        json = fixed;
        fixed = NULL;
        m = mpj_parse(json, strlen(json));
        CHECK(sh_module_slots_check(m, count, NULL, NULL));
        CHECK(mpj_get(mpj_get(m, "doorsAndCaps"), "portalDoors")->n == expect);
        mpj_free(m);
    }
    free(json);
    unsigned char d[512] = {0}, info[600] = {0}, w[256] = {0}, caps[160] = {0}, over[65 * 32] = {0};
    void *rec = w, *def = w;
    *(void **)w = d;
    *(void **)(w + 0x80) = info;
    CHECK(sh_module_slots_caps(&rec, NULL));
    *(int *)(d + 0xf0) = 65;
    *(int *)(info + 0x1e0) = 65;
    *(void **)(info + 0x1d8) = over;
    *(void **)(caps + 0x68) = *(void **)(caps + 0x80) = &def;
    *(int *)(caps + 0x70) = *(int *)(caps + 0x88) = 1;
    for (int i = 0; i < 65; i++)
        *(void **)(over + i * 32 + 24) = caps;
    CHECK(sh_module_slots_caps(&rec, NULL));
    *(int *)(d + 0xf0) = 66;
    CHECK(!sh_module_slots_caps(&rec, NULL));
    *(void **)(info + 0x1d0) = caps;
    CHECK(sh_module_slots_caps(&rec, NULL));
    printf("module_slots_test: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
