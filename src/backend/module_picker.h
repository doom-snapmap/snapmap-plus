#pragma once
#include "signatures.h"
int sh_module_picker_install(const sig_result *, size_t);
void sh_module_picker_detach(void);
int sh_module_picker_before_conversion(void);
