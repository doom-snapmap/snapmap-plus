#ifndef SH_SCRIPT_WOUND_SPHERES_H
#define SH_SCRIPT_WOUND_SPHERES_H
#include <stdint.h>

int sh_wound_sphere_rule(void *owner, uint32_t id, void *wound, const char *group);
void sh_wound_sphere_accept(void *owner, uint32_t id, void *wound);
void sh_wound_sphere_remove(uint32_t id);
void sh_wound_spheres_close(void);

typedef struct sh_wound_sphere_lease {
    void *bucket;
    int exclusive;
} sh_wound_sphere_lease;

/* A filtered view is valid only through the native selector's synchronous call. */
const void *sh_wound_sphere_borrow(uint32_t id, const void *geometry, sh_wound_sphere_lease *lease);
void sh_wound_sphere_return(sh_wound_sphere_lease *lease);
#endif
