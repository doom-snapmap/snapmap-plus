/* Backend-owned shared interface factory and command registry.
 * The frontend calls the vtable; this module has no engine link dependency.
 * See snapmap_plus_iface.h for the fixed cross-DLL layout. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "snapmap_plus_iface.h"

/* Small command registry backed by a growable linear array. */
typedef struct cmd_entry {
    char           *name;           /* heap-owned */
    sh_cmd_handler  handler;
    void           *ctx;
} cmd_entry;

typedef struct cmd_map {
    cmd_entry *items;
    size_t     count;
    size_t     cap;
} cmd_map;

/* Keep the fixed ABI header first; private storage and locking follow it. */
typedef struct sub_impl {
    sh_iface_sub  pinned;           /* Must remain first. */
    cmd_map       map;
    CRITICAL_SECTION lock;          /* guards both the map and the work-queue */
} sub_impl;

static void iface_register_cmd(sh_iface *self, const char *name, sh_cmd_handler handler, void *ctx)
{
    if (!self || !self->sub || !name) return;
    sub_impl *si = (sub_impl *)self->sub;
    EnterCriticalSection(&si->lock);
    /* Registration replaces an existing name. */
    for (size_t i = 0; i < si->map.count; i++) {
        if (strcmp(si->map.items[i].name, name) == 0) {
            si->map.items[i].handler = handler;
            si->map.items[i].ctx     = ctx;
            LeaveCriticalSection(&si->lock);
            return;
        }
    }
    if (si->map.count == si->map.cap) {
        size_t ncap = si->map.cap ? si->map.cap * 2 : 32;
        cmd_entry *ni = (cmd_entry *)realloc(si->map.items, ncap * sizeof(cmd_entry));
        if (!ni) { LeaveCriticalSection(&si->lock); return; }
        si->map.items = ni;
        si->map.cap   = ncap;
    }
    size_t namelen = strlen(name) + 1;
    char  *namecpy = (char *)malloc(namelen);
    if (!namecpy) { LeaveCriticalSection(&si->lock); return; }
    memcpy(namecpy, name, namelen);
    si->map.items[si->map.count].name    = namecpy;
    si->map.items[si->map.count].handler = handler;
    si->map.items[si->map.count].ctx     = ctx;
    si->map.count++;
    LeaveCriticalSection(&si->lock);
}


/* Locked registry lookup; copy handler/context on a hit and return 1, else 0. */
int sh_iface_lookup_cmd(sh_iface *self, const char *name, sh_cmd_handler *handler, void **ctx)
{
    if (!self || !self->sub || !name) return 0;
    sub_impl *si = (sub_impl *)self->sub;
    int found = 0;
    EnterCriticalSection(&si->lock);
    for (size_t i = 0; i < si->map.count; i++) {
        if (strcmp(si->map.items[i].name, name) == 0) {
            if (handler) *handler = si->map.items[i].handler;
            if (ctx)     *ctx     = si->map.items[i].ctx;
            found = 1;
            break;
        }
    }
    LeaveCriticalSection(&si->lock);
    return found;
}

/* Owned text: process-heap strings, so the window frees them through
 * free_text whatever C runtime either DLL links. */
char *sh_iface_textn(const void *s, size_t n)
{
    char *out;
    if (!s || n == (size_t)-1) return NULL;
    out = (char *)HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!out) return NULL;
    if (n) memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

char *sh_iface_text(const char *s)
{
    return s ? sh_iface_textn(s, strlen(s)) : NULL;
}

char *sh_iface_textf(const char *fmt, ...)
{
    va_list ap, copy;
    int n;
    char *out;
    if (!fmt) return NULL;
    va_start(ap, fmt);
    va_copy(copy, ap);
    n = _vscprintf(fmt, copy);
    va_end(copy);
    out = n < 0 ? NULL : (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)n + 1);
    if (out) vsnprintf(out, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return out;
}

void sh_iface_text_free(void *text)
{
    if (text) HeapFree(GetProcessHeap(), 0, text);
}

int sh_iface_text_set(char **slot, const char *s)
{
    char *copy;
    if (!slot) return 1;
    copy = sh_iface_text(s);
    sh_iface_text_free(*slot);
    *slot = copy;
    return copy || !s;
}

static void iface_free_text(sh_iface *self, void *text)
{
    (void)self;
    sh_iface_text_free(text);
}

/* The shared vtable: registry and free_text slots bind here; config and engine slots bind separately and
 * optional ones may stay null. */
static sh_iface_vtbl g_iface_vtbl_live = {
    .register_cmd     = iface_register_cmd,
    .free_text        = iface_free_text,
};

/* Config is available before engine installation, so its cells bind separately from the engine slots. */
void sh_iface_bind_config_slots(const sh_iface_config_slots *slots)
{
    if (!slots) return;
    g_iface_vtbl_live.config_get_json = slots->config_get_json;
    g_iface_vtbl_live.config_set_json = slots->config_set_json;
}

/* Copy engine callbacks into the shared vtable without linking this module
 * to the engine layer. Null callbacks clear their corresponding slots. */
void sh_iface_bind_engine_slots(const sh_iface_engine_slots *s)
{
    if (!s) return;
    g_iface_vtbl_live.set_editor_vec3          = s->set_editor_vec3;
    g_iface_vtbl_live.get_editor_vec3          = s->get_editor_vec3;
    g_iface_vtbl_live.entity_count             = s->entity_count;
    g_iface_vtbl_live.id_to_string             = s->id_to_string;
    g_iface_vtbl_live.is_valid_id              = s->is_valid_id;
    g_iface_vtbl_live.editor_ready_poll        = s->editor_ready_poll;
    g_iface_vtbl_live.get_classname_copy       = s->get_classname_copy;
    g_iface_vtbl_live.get_inherit_copy         = s->get_inherit_copy;
    g_iface_vtbl_live.add_to_selection         = s->add_to_selection;
    g_iface_vtbl_live.clear_selection          = s->clear_selection;
    g_iface_vtbl_live.get_selection            = s->get_selection;
    g_iface_vtbl_live.hovered_id               = s->hovered_id;
    g_iface_vtbl_live.is_entity_mode           = s->is_entity_mode;
    g_iface_vtbl_live.toast                    = s->toast;

    g_iface_vtbl_live.serialize_entity         = s->serialize_entity;
    g_iface_vtbl_live.apply_edit               = s->apply_edit;
    g_iface_vtbl_live.read_prefab              = s->read_prefab;

    g_iface_vtbl_live.get_declsource_copy      = s->get_declsource_copy;
    g_iface_vtbl_live.rebuild_set_declsource   = s->rebuild_set_declsource;
    g_iface_vtbl_live.get_displayname          = s->get_displayname;
    g_iface_vtbl_live.set_classname            = s->set_classname;
    g_iface_vtbl_live.set_inherit              = s->set_inherit;
    g_iface_vtbl_live.set_entity_0x170         = s->set_displayname;
    g_iface_vtbl_live.serialize_selection      = s->serialize_selection;
    g_iface_vtbl_live.resolve_prefab_path      = s->resolve_prefab_path;

    g_iface_vtbl_live.enum_decls_of_resclass   = s->enum_decls_of_resclass;
    g_iface_vtbl_live.apply_entity_state       = s->apply_entity_state;
    g_iface_vtbl_live.enum_valid_classes       = s->enum_valid_classes;
    g_iface_vtbl_live.enum_inherits            = s->enum_inherits;
    g_iface_vtbl_live.id_dev_layer_hidden      = s->id_dev_layer_hidden;
    g_iface_vtbl_live.apply_sync               = s->apply_sync;
    g_iface_vtbl_live.push_to_stack            = s->push_to_stack;
    g_iface_vtbl_live.clear_stack              = s->clear_stack;
    g_iface_vtbl_live.manipulation_in_progress = s->manipulation_in_progress;

    g_iface_vtbl_live.get_preview              = s->get_preview;
    g_iface_vtbl_live.request_preview          = s->request_preview;
    g_iface_vtbl_live.list_assets              = s->list_assets;
    g_iface_vtbl_live.material_rect            = s->material_rect;
    g_iface_vtbl_live.sound_preview            = s->sound_preview;
    g_iface_vtbl_live.sound_session            = s->sound_session;
    g_iface_vtbl_live.request_prefab_mesh      = s->request_prefab_mesh;
    g_iface_vtbl_live.get_prefab_mesh          = s->get_prefab_mesh;
    g_iface_vtbl_live.resolve_prefab_defaults  = s->resolve_prefab_defaults;
    g_iface_vtbl_live.rawmap_status            = s->rawmap_status;
    g_iface_vtbl_live.rawmap_configure         = s->rawmap_configure;
    g_iface_vtbl_live.rawmap_load_now          = s->rawmap_load_now;
    g_iface_vtbl_live.navmesh_view             = s->navmesh_view;
    g_iface_vtbl_live.run_on_main              = s->run_on_main;
    g_iface_vtbl_live.delete_entities          = s->delete_entities;
    g_iface_vtbl_live.prefab_grab_status       = s->prefab_grab_status;
    g_iface_vtbl_live.module_prefab            = s->module_prefab;
    g_iface_vtbl_live.budget                   = s->budget;
    g_iface_vtbl_live.mods                     = s->mods;
    g_iface_vtbl_live.prefab_watch             = s->prefab_watch;
    g_iface_vtbl_live.features_off             = s->features_off;
    g_iface_vtbl_live.preview_failure          = s->preview_failure;
    g_iface_vtbl_live.sound_refusal            = s->sound_refusal;
    g_iface_vtbl_live.settings                 = s->settings;
    g_iface_vtbl_live.assets                   = s->assets;
    g_iface_vtbl_live.preview_event            = s->preview_event;
    g_iface_vtbl_live.sound_params             = s->sound_params;
}

/* Allocate the fixed object and private subobject with an empty registry/queue. */
sh_iface *sh_iface_create(void)
{
    sh_iface *obj = (sh_iface *)calloc(1, sizeof(sh_iface));
    if (!obj) return NULL;

    sub_impl *si = (sub_impl *)calloc(1, sizeof(sub_impl));
    if (!si) { free(obj); return NULL; }
    InitializeCriticalSection(&si->lock);

    si->map.items   = NULL;
    si->map.count   = 0;
    si->map.cap     = 0;
    /* Preserve the ABI fields while the actual registry resides in si->map. */

    obj->vtbl = &g_iface_vtbl_live;     /* +0x00 */
    /* Publish the vtable size so a frontend never reads past a shorter table; the other reserved bytes stay zero. */
    ((uint32_t *)(void *)obj->mtx)[0] = SH_IFACE_VTBL_MARK;
    ((uint32_t *)(void *)obj->mtx)[1] = (uint32_t)sizeof(sh_iface_vtbl);
    obj->sub  = (sh_iface_sub *)si;     /* +0x58: sub_impl starts with the fixed header. */

    return obj;
}
