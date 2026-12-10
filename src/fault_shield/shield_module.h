#ifndef SHIELD_MODULE_H
#define SHIELD_MODULE_H

#include <stddef.h>
#include <stdint.h>

/* Resolve an address without acquiring a module reference. The supplied path buffer keeps crash-handler stacks bounded. */
int shield_module_at(const void *address, wchar_t *path, size_t path_cap, char *name, size_t name_cap, uintptr_t *rva);

#endif
