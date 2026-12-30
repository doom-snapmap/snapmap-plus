/* The engine's two command lists (idCmdSystemLocal): every command, and those the dispatcher searches in developer
 * mode; Snapmap+ keeps every command in both, with the cheat-exempt and developer flags. A list grown on the main
 * thread inside a frame allocates from a heap the engine destroys at the next level load, so room is reserved from a
 * helper thread (process heap) while the caller waits, and the backfill never grows a list. */
#ifndef SH_CMD_LISTS_H
#define SH_CMD_LISTS_H

#include <stdint.h>

/* The engine's idList growth helper; its one argument is the list. */
typedef void (*sh_idlist_grow_fn)(void *idlist);

/* idCmdSystemLocal: two idLists of idCommand pointers. */
#define SH_CMD_FULL_OFF     0x08u   /* array; count +8, capacity +0xC */
#define SH_CMD_DEV_OFF      0x20u
#define SH_CMD_FLAGS_OFF    0x20u   /* idCommand: name 0, handler 8, completion 0x10, help 0x18, flags 0x20 */
#define SH_CMD_BOTH_FLAGS   0x6u    /* 0x2 cheat-exempt | 0x4 developer list membership */

/* Makes room, off the calling thread, for `extra` more commands in the full list and for every command of the
 * full list in the developer list, waiting for the helper thread. Returns 1 when both lists have the room, 0 when
 * growth is unavailable or did not give it (see sh_cmd_lists_room). */
int sh_cmd_lists_reserve(uint8_t *cmdsys, sh_idlist_grow_fn grow, uint32_t extra);

/* Returns 1 when the full list and the developer list both take `extra` more commands without growing. */
int sh_cmd_lists_room(const uint8_t *cmdsys, uint32_t extra);

/* Capture stock restrictions before either exposure pass. Unknown argument
 * lists may fall through to the CVar writer and are refused with peers. */
void sh_cmd_note_flags(const char *name, uint32_t flags);
int sh_cmd_online_allowed(const uint8_t *cmdsys, const char *name, int argc, int product);

/* Authoritative host idTarget_Command::Activate queue: map-authored command
 * statements queued on the host may run gameplay commands and CVar sets in
 * shared sessions while still refusing product mutations, keybind/config
 * clobbers, and meta/file escapes. */
void sh_cmd_map_target_queue(const char *command_text);
int sh_cmd_map_target_consume(const char *name);
void sh_cmd_map_target_clear(void);
int sh_cmd_map_target_allowed(const char *name, int argc, int product);
int sh_cmd_map_target_solo_allowed(const char *name, int argc, int product);
int sh_cmd_map_target_cvar_allowed(const char *cvar_name);
const char *sh_cmd_map_target_cvar_arg(const uint8_t *cmdsys, const char *argv0, const char *argv1, int argc);

/* Sets the flags and backfills the developer list without growing it.
 * Returns commands walked and counts those without room in *left_out. */
uint32_t sh_cmd_lists_unlock(uint8_t *cmdsys, uint32_t *left_out);

#endif
