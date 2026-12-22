/* The Play detour owns both native arguments. Only copied data outlives it. */
#ifndef SH_WORLD_MODULES_REGISTRY_H
#define SH_WORLD_MODULES_REGISTRY_H
#ifdef SH_PATCH_TESTING
#define sh_world_capture(edit) ((void)0)
#define sh_world_finish(build, status) ((void)0)
#else
void sh_world_capture(const void *edit);
void sh_world_finish(const void *build, int status);
#endif
void sh_world_register(void);
#endif
