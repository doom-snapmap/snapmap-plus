#pragma once
#include "signatures.h"
int sh_module_height_install(const sig_result *, size_t);
int sh_module_height_ready(void);
int sh_module_height_valid(const void *record);
