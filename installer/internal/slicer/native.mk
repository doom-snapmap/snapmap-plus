# Invoked from the repository root by native-env.ps1. Go includes each COFF
# object in its package cache key. Clang records each object's header inputs.
sources := $(strip $(file <src/migrator/sources.txt))
package := installer/internal/slicer
depdir := build/obj/installer
# The toolchain lives inside the checkout, so its more specific map goes last.
prefix_maps := "-ffile-prefix-map=$(CURDIR)=/src" "-ffile-prefix-map=$(CURDIR)/build/tools/$(toolchain_package)=/toolchain"
name = $(subst /,_,$(basename $(1)))
object = $(package)/$(call name,$(1))_windows_amd64.syso
dep = $(depdir)/$(call name,$(1)).d

.PHONY: all cgo-compiler missing-dependencies
.DELETE_ON_ERROR:
all: $(foreach s,$(sources),$(call object,$(s)))

# cgo compiles its own bridge and runtime C objects after Make returns.
cgo-compiler: all
	$(info $(CC) $(prefix_maps))

define compile
$(call object,$(1)): src/$(1) $(package)/native.mk installer/native-env.ps1 $(if $(wildcard $(call dep,$(1))),,missing-dependencies)
	$(CC) $(prefix_maps) -O2 -fms-extensions -Wno-comment -D_WIN32_WINNT=0x0a00 -DSH_MB_EARLIER_ASSETS -Isrc/backend -Isrc/common -MMD -MP -MF $(call dep,$(1)) -MT $$@ -c $$< -o $$@
endef
$(foreach s,$(sources),$(eval $(call compile,$(s))))

-include $(foreach s,$(sources),$(call dep,$(s)))
