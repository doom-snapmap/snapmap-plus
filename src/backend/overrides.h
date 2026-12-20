/* Resource-provider file shadowing through the open-by-name vtable slot (+0x148 on build 13954591). Opens try the
 * placement grid, navigation, Grid Room variants, built-in defaults and installed mod bundles (modserve.h), then
 * the engine; mode >= 2 bypasses shadowing, and returned streams implement the 34-slot idFile ABI. */
#ifndef BACKEND_B1_OVERRIDES_H
#define BACKEND_B1_OVERRIDES_H

#include <stdint.h>
#include <stddef.h>

/* The idFile stream ABI this implementation provides (slot count) and the
 * provider open slot it replaces; startup compares them with engine_build.h. */
#define SH_OVERRIDES_STREAM_SLOTS 34u
#define SH_OVERRIDES_OPEN_SLOT    0x148u

/* Zero for every stream except an immutable serving snapshot. */
uint64_t sh_overrides_vt_serial(const void *stream);

/* Slot indices of the 34-slot idFile layout, shared by native streams and this module's stream; the engine's
 * ReadFile (idFileSystemLocal vtable +0xF8) calls Read (slot 6) and GetLength (slot 13) on build 13954591. */
#define SH_IDFILE_SLOT_CLOSE       0u    /* +0x00 scalar deleting destructor, pass (file, 1) */
#define SH_IDFILE_SLOT_TRUE_FLAG   2u    /* +0x10 native constant true */
#define SH_IDFILE_SLOT_READ        6u    /* +0x30 Read(self, buffer, length) */
#define SH_IDFILE_SLOT_LENGTH      13u   /* +0x68 GetLength(self) */
#define SH_IDFILE_SLOT_SET_LENGTH  14u   /* +0x70 SetLength(self, length) */

/* Swap the resource-provider open slot. The constructor and three idStr helpers must be clean SIG_OK matches in
 * module_base; returns 1 on installation, otherwise 0 and logs the reason. */
int sh_overrides_install(const uint8_t *module_base,
                         void *ctor_fn,
                         void *read_string_fn,
                         void *compare_fn,
                         void *write_string_fn);

/* Read the effective navigation base (Grid generation applied, without re-entering navigation) into a new
 * process-heap buffer the caller frees. Needs a prior hook call to have captured the provider object. */
unsigned char *sh_overrides_read_engine_resource(const char *name, size_t *out_len);
int sh_observer_prepare(const char *stem);
void sh_observer_finish(void);

/* The request a render program's #include file is opened as: decls/renderprogs/<file> for /<file>.inc or a name under
 * decltree/renderprog/ that is not a program's own .decl (written to `out`), otherwise `name` itself. <file> is
 * the name after the folder of the program source this thread asked about last, when the name is in that folder. */
const char *sh_overrides_include_request(const char *name, char *out, size_t cap);

/* Restore the saved resource-open slot. Idempotent; returns 1 when restored,
 * 0 when no hook is installed.
 */
int sh_overrides_uninstall(void);

/* Optional lowest-priority built-in vanilla resource repair callbacks (vanilla_fixes.h).
 * Called only after user overrides, navigation, Grid Room, installed mods, and built-in product decls did not
 * match. wants(name) filters rapidly; patch() transforms stock bytes into a HeapAlloc buffer; synth() supplies a
 * fallback buffer when the stock resource is missing or zero-length. */
typedef int (*sh_ov_vanilla_wants_fn)(const char *name);
typedef int (*sh_ov_vanilla_patch_fn)(const char *name, const unsigned char *orig, size_t orig_len,
                                      unsigned char **out, size_t *out_len);
typedef int (*sh_ov_vanilla_synth_fn)(const char *name, unsigned char **out, size_t *out_len, int *owns_buf);
void sh_overrides_set_vanilla_fallback(sh_ov_vanilla_wants_fn wants,
                                       sh_ov_vanilla_patch_fn patch,
                                       sh_ov_vanilla_synth_fn synth);

/* Offer built-in decls the game may have parsed before the provider was installed.
 * A visitor returns 0 for a decl still waiting for its first load. */
int sh_overrides_repair_defaults(int (*visit)(void *, const char *), void *context, int *reads);
int sh_overrides_repair_enemy_route(int (*visit)(void *, const char *), void *context, int *reads);
int sh_overrides_enemy_route_pending(const char *request);

/* Runs the install's byte checks (the base idFile helper's prologue at its recorded RVA, the provider vtable
 * decoded from the constructor). Returns NULL when they hold, else the log line naming the failure. */
const char *sh_overrides_check_sites(const uint8_t *module_base, const void *ctor_fn,
                                     const uint8_t **helper_out, void **vtable_out);

#ifdef SH_OVERRIDES_TESTING
void *sh_overrides_test_vanilla_stream(const char *name, void **file);
void *sh_overrides_test_open(const char *name, unsigned int mode);
void *sh_overrides_test_memory_stream(const unsigned char *body, size_t length);
size_t sh_overrides_test_stream_vtable_slots(void);
void *sh_overrides_test_stream_vtable_slot(size_t index);
/* Run read_installed_resource against a caller-supplied engine open and
 * provider, restoring the installed ones afterwards. The result is HeapAlloc'd. */
unsigned char *sh_overrides_test_read_installed(void *open_fn, void *provider,
                                                const char *name, size_t *out_len);
int sh_overrides_test_stream_helpers_configure(void *read_string,
                                                void *compare,
                                                void *write_string);
int sh_overrides_test_stream_helpers_ready(void);
void sh_overrides_test_stream_helpers_reset(void);
int sh_overrides_test_supported_build_abi(const uint8_t *module_base,
                                          const void *ctor,
                                          const void *read_string,
                                          const void *compare,
                                          const void *write_string);
int sh_overrides_test_address_in_readonly_section(const uint8_t *module_base, const void *address);
void *sh_overrides_test_stream_open_file(const char *path);
#endif

#endif /* BACKEND_B1_OVERRIDES_H */
