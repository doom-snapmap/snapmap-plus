#ifndef SH_MAP_RENDER_H
#define SH_MAP_RENDER_H
#include <stddef.h>
#include <stdint.h>
#include "signatures.h"

#define SH_RENDER_NATIVE_DISTANCE 8192.0f
#define SH_RENDER_MIN_DISTANCE 256.0f
#define SH_RENDER_MAX_DISTANCE 200000.0f
/* The only text written: version 4 with distance 0, the maximum distance. */
#define SH_RENDER_UNLOCKED_TEXT "4;0"
/* Where the controls appear in native Settings / Properties. Kept here so
 * moving them to another category only changes these two definitions. */
#define SH_RENDER_SETTINGS_TITLE "Map Rendering"
/* "Unlock View Distance", one on/off map setting. Off is fully native and the map carries no render setting;
 * on sets the far clip to SH_RENDER_MAX_DISTANCE (r_zfar's maximum) in the editor and in Play. The far clip is
 * extended in Blueprint too. The Object camera clears the stock Default room's distance fog when unlocked. */
typedef struct sh_map_render { int unlocked; } sh_map_render;
void sh_map_render_default(sh_map_render *settings);
void sh_map_render_from_toggle(int on, sh_map_render *settings);
int sh_map_render_unlocked(const sh_map_render *settings);
/* The far clip the setting asks for: the maximum when unlocked, else the native default. */
float sh_map_render_distance(const sh_map_render *settings);
/* The one render parm an unlocked map overwrites in a view's blended environment, by the engine's lowercase
 * resource name. */
#define SH_RENDER_DISTANCE_PARM "maxviewdistance"
int sh_map_render_valid(const sh_map_render *settings);
/* An unlocked map stores SH_RENDER_UNLOCKED_TEXT. */
int sh_map_render_decode(const char *text, sh_map_render *settings);
/* On encodes as SH_RENDER_UNLOCKED_TEXT. Off has no text: it is stored as the
 * variable's absence, so encoding it fails. */
int sh_map_render_encode(const sh_map_render *settings, char *out, size_t cap);
int sh_map_render_install(const sig_result *results, size_t count, const uint8_t *base);
/* The RenderClipRead site is an E8 rel32 call: its five bytes in `bytes`, its callee in *callee; 0 when it is not
 * that call. sh_map_render_install runs this same decode. */
int sh_map_render_decode_read(uintptr_t site, unsigned char bytes[5], uintptr_t *callee);
/* The open map's setting, held by map_settings.c (read from the map's row at
 * every parse, written back at every save; the engine's variable lists never
 * carry it). map names the map the caller means and must not be NULL. */
int sh_map_render_read(void *map, sh_map_render *settings);
/* Set the open map's setting; its next save stores SH_RENDER_UNLOCKED_TEXT
 * when on and no row when off. */
int sh_map_render_write(void *map, const sh_map_render *settings);
/* Publish the open map's setting for the build copy entering native SnapMap
 * conversion (Play). */
void sh_map_render_build(void *map);
/* After a successful DeserializeFromJson: select the parsed map's setting.
 * NULL clears the selection silently before a load. */
void sh_map_render_loaded(void *map);
void sh_map_render_select(const sh_map_render *settings);
int sh_map_render_editor_install(const sig_result *results, size_t count);
#endif
