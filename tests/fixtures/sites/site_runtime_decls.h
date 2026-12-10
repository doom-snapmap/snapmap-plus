/* site_runtime_decls.h -- the site-runtime calls a generated trampoline makes (tools/gen_script_api.js, siteCode),
 * force-included by script_api_table_test.js when it compiles generated trampolines. script_hook_sites.h implements
 * them; a declaration there that disagrees with one here fails that compile. */
#ifndef SH_SITE_RUNTIME_DECLS_H
#define SH_SITE_RUNTIME_DECLS_H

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
