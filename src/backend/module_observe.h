#pragma once
#include "signatures.h"
int sh_module_observe_install(const sig_result *, size_t);
void sh_module_observe_picker(int view, int stock, int custom, int groups);
char *sh_module_observe_snapshot(void);
