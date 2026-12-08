/* Backend implementation of the shared UI interface's editor operations. Editor field offsets are
 * build-dependent; SEH contains access faults, not semantic errors from an incompatible layout. */
#ifndef B2_IFACE_ENGINE_H
#define B2_IFACE_ENGINE_H

#include <stdint.h>
#include "signatures.h"
#include "entity_state.h"

/* Bind editor callbacks after interface creation and signature resolution.
 * Return the number of bound slots. Each callback checks its dependencies;
 * installation is one-shot and can leave features partially available. */
int sh_iface_engine_install(const sig_result *results, size_t n, const uint8_t *module_base);

/* Internal backend consumers may inspect the already-resolved inline editor
 * singleton from the main-thread tick. NULL means the engine bridge has not
 * been installed yet. The returned pointer is borrowed for the process life. */
const uint8_t *sh_iface_engine_editor_base(void);

/* Reduce a copied prepared source body to the placed entity's own state in place. */
void sh_iface_declsource_own_state(void *defsub, char *buf, int len);

/* Native paste requires an explicitly enabled, readable engine copy/paste cvar. */
int sh_iface_engine_copy_paste_enabled(void);

/* Check whether the class derives from the inherit decl's base type; null arguments keep live values.
 * Returns 0 for a known incompatible pair, 1 for compatible or unknown (fail-open, not full validation). */
int sh_iface_pair_derives(const char *cls, const char *inh, char *base, size_t cap);
int sh_iface_class_inherit_ok(int id, const char *newClass, const char *newInherit);

/* The pair half of an Entity State edit for a caller that rebuilds the body itself (the entity-text commit):
 * begin validates and writes the pair, activates the new inherit's content and finds its editor row; settle,
 * after the rebuild, keeps the chosen pair and binds the entity to that row. Both return SH_EDIT_PAIR_*; a
 * begin that does not return SH_EDIT_PAIR_APPLIED left the entity as it was and has told the player why. */
int sh_iface_entity_pair_begin(int id, const char *cls, const char *inh, sh_entity_state_tx *tx);
int sh_iface_entity_pair_settle(int id, const sh_entity_state_tx *tx);
/* Puts back the pair a begun edit replaced, when its body could not be committed. */
void sh_iface_entity_pair_abort(int id, const sh_entity_state_tx *tx);

/* Format a module-qualified entity reference, owned (sh_iface_text_free).
 * Global entities produce a no-module marker that target-reference callers
 * reject. NULL when memory runs out. */
char *ie_resolve_id_string(int id);

#endif /* B2_IFACE_ENGINE_H */
