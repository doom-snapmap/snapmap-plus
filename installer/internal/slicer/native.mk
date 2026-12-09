# Invoked from the repository root by native-env.ps1. Go includes each COFF
# object in its package cache key. Clang records each object's header inputs.
sources := $(strip $(file <src/migrator/sources.txt))
package := installer/internal/slicer
depdir := build/obj/installer
name = $(subst /,_,$(basename $(1)))
object = $(package)/$(call name,$(1))_windows_amd64.syso
dep = $(depdir)/$(call name,$(1)).d

.PHONY: all missing-dependencies
.DELETE_ON_ERROR:
all: $(foreach s,$(sources),$(call object,$(s)))

define compile
$(call object,$(1)): src/$(1) $(package)/native.mk installer/native-env.ps1 $(if $(wildcard $(call dep,$(1))),,missing-dependencies)
	$(CC) -O2 -fms-extensions -Wno-comment -D_WIN32_WINNT=0x0a00 -DSH_MB_EARLIER_ASSETS -Isrc/backend -Isrc/common -MMD -MP -MF $(call dep,$(1)) -MT $$@ -c $$< -o $$@
endef
$(foreach s,$(sources),$(eval $(call compile,$(s))))

-include $(foreach s,$(sources),$(call dep,$(s)))
