/* site_runtime_decls.h -- the runtime calls generated site code makes (tools/gen_script_api.js, siteCode and
 * genSitesC), force-included by script_api_table_test.js when it compiles generated trampolines. script_hook_sites.h
 * and script_runtime.h implement them; a declaration there that disagrees with one here fails that compile. */
#ifndef SH_SITE_RUNTIME_DECLS_H
#define SH_SITE_RUNTIME_DECLS_H

/* script_runtime.h: `place(kind)` runs before each new registration of a handler on hook `kind`; it returns NULL when
 * the hook can fire, or the sentence the registration raises. (Written without the header's typedef,
 * sh_script_hook_place_fn, which a second definition would warn about.) */
void sh_script_set_hook_place(int kind, const char *(*place)(int kind));

/* 1 when the site's patch is placed (or already was), 0 when it is refused. */
int sh_hook_site_place(unsigned site);
/* Why the site was refused, or "". */
const char *sh_hook_site_why(unsigned site);
/* The function a trampoline continues to: for a vslot, the original of the object's vtable; otherwise the stock
 * function's own trampoline. */
void *sh_hook_site_original(unsigned site, const void *object);
/* 1 when a trampoline called with this return address runs its hooks (a callsite: only from its own call). */
int sh_hook_site_from(unsigned site, const void *return_address);

#endif
