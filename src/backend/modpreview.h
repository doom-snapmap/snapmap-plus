/* Read-only snapshot of the folder that supplied the current Files tree. */
#ifndef SH_MODPREVIEW_H
#define SH_MODPREVIEW_H
#include <stddef.h>
typedef struct mu_disk_file {
    char *path;
    unsigned long long size;
    const struct sh_mb_file *built;
} mu_disk_file;
unsigned sh_modpreview_publish(const char *folder, const mu_disk_file *rows, size_t count);
void sh_modpreview_install(void);
#endif
