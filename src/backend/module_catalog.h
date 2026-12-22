#pragma once
#include <stddef.h>
typedef struct sh_module_row {
    char name[512], model[640], revision[65], title[256], group[128], reason[160], provider[64];
    int order;
} sh_module_row;
int sh_module_admit(const char *request, sh_module_row *out);
int sh_module_revision(const char *name, char *revision);
int sh_module_preview(const char *, size_t, unsigned char **, size_t *);
size_t sh_module_catalog(sh_module_row **rows);
