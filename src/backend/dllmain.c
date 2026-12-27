/* XInput backend bootstrap: a worker identifies the host image, resolves engine signatures, installs
 * feature hooks, starts the frontend and arms the fault shield. A feature that cannot install is
 * recorded in feature_health.h by the name the player knows it by. */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#pragma comment(lib, "user32.lib")   /* MessageBoxW: the unsupported-build notice */
#include "signatures.h"
#include "game_mode.h"
#include "hook.h"
#include "smoke.h"
#include "rawmap.h"
#include "editor_frame.h"
#include "map_payload.h"
#include "user_dirs.h"
#include "engine_dialog.h"
#include "../fault_shield/mapload_guards.h"
#include "../fault_shield/serialized_entities_guard.h"
#include "../fault_shield/static_model_guard.h"
#include "../fault_shield/load_screen_stop.h"
#include "process_heap_scope.h"
#include "strids.h"
#include "asset_inspect.h"
#include "overrides.h"
#include "vanilla_fixes.h"
#include "grid_room_native.h"
#include "module_catalog.h"
#include "module_picker.h"
#include "module_height.h"
#include "module_slots.h"
#include "grid_room_editor.h"
#include "fly_to.h"
#include "module_prefab.h"
#include "prefab_mods.h"
#include "timeline_tile.h"
#include "modserve.h"
#include "modregistry.h"
#include "modswf.h"
#include "modsound.h"
#include "modvideo.h"
#include "modbankinfo.h"
#include "modhud.h"
#include "modhud_scene.h"
#include "modscene_place.h"
#include "modlibrary.h"
#include "modunit.h"
#include "modscope.h"
#include "modpin.h"
#include "modcache.h"
#include "modmanifest.h"
#include "map_uses.h"
#include "modstock.h"
#include "modlook.h"
#include "modprog.h"
#include "sdk.h"
#include "sdk_runtime.h"
#include "sdk_speech.h"
#include "modpublished.h"
#include "modlobby.h"
#include "modpublish.h"
#include "modworkshop.h"
#include "modclaim.h"
#include "modui.h"
#include "modnet.h"
#include "budget_table.h"
#include "map_render.h"
#include "settings_tab.h"
#include "editor_settings.h"
#include "entity_properties.h"
#include "map_bounds.h"
#include "editor_zoom.h"
#include "world_area_cell.h"
#include "object_entry.h"
#include "place_anywhere.h"
#include "boot_pacing.h"
#include "grid_room_snap.h"
#include "navmesh.h"
#include "nav_bake.h"
#include "nav_menu.h"
#include "cursor_pick.h"
#include "nav_play.h"
#include "direct_actor_iter.h"
#include "commands.h"
#include "cvars.h"
#include "entity.h"
#include "companion_engine.h"
#include "parmslots.h"
#include "particlemotion.h"
#include "cachewrites.h"
#include "entity_relink.h"
#include "clip_events.h"
#include "attach_tags.h"
#include "level_templates.h"
#include "saved_views.h"
#include "encounter_spawn.h"
#include "campaign_boss_compat.h"
#include "ribbonmotion.h"
#include "kill_score.h"
#include "weapon_family.h"
#include "sync_clock.h"
#include "phase_sync.h"
#include "pose_driver.h"
#include "ai_gore.h"
#include "coop_model_sync.h"
#include "actor_cleanup.h"
#include "typeinfo.h"
#include "megapreview.h"
#include "modvt.h"
#include "imgpreview.h"
#include "modpreview.h"
#include "prefabpreview.h"
#include "grid_room_asset.h"
#include "soundpreview.h"
#include "patch.h"
#include "target_any.h"
#include "wiring_cleandirect.h"
#include "swf_textedit.h"
#include "ui_bridge.h"
#include "config.h"
#include "iface_engine.h"
#include "editor_undo.h"
#include "apply_engine.h"
#include "backend_log.h"
#include "host_image.h"
#include "engine_globals.h"
#include "saved_maps.h"
#include "feature_health.h"
#include "script/script_hooks.h"
#include "script/api/weapon/script_api_weapon.h"
#include "script/script_compile.h"
#include "script/api/snapmap/script_node.h"
#include "script/script_fsm.h"
#include "script/api/ai/script_api_ai.h"
#include "modcontent.h"
#include "../fault_shield/fault_shield.h"
#include "../fault_shield/fault_record.h"
#ifdef SH_DIAG
#include "../fault_shield/shield_diag.h"
#include "algo.h"
#endif

static uint8_t *g_doom_base = NULL;
static size_t   g_doom_size = 0;

/* What the private module palette asks the serving index (grid_room_native.h). */
static int validate_module_record(const void *record, const void *palette)
{
    return sh_module_height_valid(record) && sh_module_slots_caps(record, palette);
}

static int bundle_module_served(const char *request, int module)
{
    return module ? sh_module_admit(request,NULL) : sh_modserve_lookup(request, NULL);
}

/* Only the first open during startup needs to read the carrier early. An
 * import or an older save may ask for a different set after conversion. */
static void boot_map_wait(const char *json, size_t len)
{
    if (!sh_ms_boot_busy()) return;
    sh_modmanifest_list rows = {0};
    unsigned rejected = 0;
    if (json) sh_modmanifest_read(json, len, &rows, &rejected);
    sh_ms_boot_wait_for_rows(json && !rejected && !rows.earlier ? &rows : NULL);
    sh_modmanifest_list_free(&rows);
}

/* The boot build's stock check (modlibrary.h sh_ms_boot_sync): the install's indexes. */
static int boot_stock_exists(void *context, const char *request)
{
    (void)context;
    return sh_modstock_exists(request);
}

/* Only a settled editor or the menus may switch Workshop folders. */
static int boot_ws_safe_point(void)
{
    int shows;
    if (sh_modlobby_in_lobby()) return SH_WS_SAFE_NEVER;
    if (sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY || sh_modscope_game_busy()) return SH_WS_SAFE_NEVER;
    shows = sh_modscope_editor_shows_map();
    if (shows < 0) return SH_WS_SAFE_NEVER;
    return shows ? SH_WS_SAFE_EDITOR : SH_WS_SAFE_MENU;
}

/* The publishing key as the Workshop's signer (made now when there is none, as a publish makes it). */
static int boot_ws_signer(modnet_signer *out, char **why)
{
    int made = 0;
    return modclaim_signer(out, &made, why);
}

/* The Workshop's folders as the serving index's third area. */
static size_t boot_ws_source(sh_modserve_workshop_fn fn, void *context)
{
    return sh_ws_each_active((sh_ws_folder_fn)fn, context);
}

/* Sweep before syncing so downloads can populate the cache directly. */
static DWORD WINAPI boot_sweep_and_sync(LPVOID unused)
{
    (void)unused;
    (void)sh_cache_sweep_kept(0, NULL);
    (void)sh_ws_sync_start();
    return 0;
}

static int boot_composition_whole(const char *build)
{
    int complete = 0;
    return sh_cache_composed(build, &complete) && complete;
}

/* Record each named feature off when an install reported failure. */
/* The open map's choice of the mod that answers a hook only one handler can (modregistry.h SH_MR_SLOT_HOOK). */
static int script_hook_choice(const char *hook, char *salt, size_t cap, long *revision)
{
    char slot[96];
    if (revision) *revision = sh_modserve_scope_choice_revision();
    if (!hook) return 0;
    _snprintf_s(slot, sizeof slot, _TRUNCATE, SH_MR_SLOT_HOOK "%s", hook);
    return sh_modserve_scope_choice(slot, salt, cap);
}

static int need(int installed, const char *why, const char *feature, const char *also, const char *more)
{
    if (installed) return 1;
    sh_feature_off(feature, why);
    if (also) sh_feature_off(also, why);
    if (more) sh_feature_off(more, why);
    return 0;
}

/* The PC save manager uses the current Steam user ID as the profile directory name. */
static unsigned long long save_account(void)
{
    typedef void *(*get_user_fn)(void);
    typedef unsigned long long (*get_id_fn)(void *);
    HMODULE steam = GetModuleHandleW(L"steam_api64.dll");
    if (!steam) return 0;
    get_user_fn get_user = (get_user_fn)GetProcAddress(steam, "SteamUser");
    get_id_fn get_id = (get_id_fn)GetProcAddress(steam, "SteamAPI_ISteamUser_GetSteamID");
    void *user = get_user ? get_user() : NULL;
    return user && get_id ? get_id(user) : 0;
}

/* The Prefabs preview's derived module geometry: a Grid Room's or a stand-in's palette model, warped from the stock
 * room's installed model by the same code that serves it to the engine. Worker thread; files only. */
static unsigned char *preview_read_installed(void *context, const char *name, size_t *length)
{
    unsigned char *bytes = NULL;
    (void)context;
    *length = 0;
    if (sh_imgpreview_read_payload(SH_ASSET_MODULE, name, 64u * 1024u * 1024u, &bytes, length) ||
        sh_imgpreview_read_payload(SH_ASSET_BMODEL, name, 64u * 1024u * 1024u, &bytes, length)) return bytes;
    return NULL;
}
static void preview_release_installed(void *context, void *bytes) { (void)context; free(bytes); }
static int preview_module_source(const char *name, unsigned char **out, size_t *length)
{
    return sh_grid_asset_open(name, preview_read_installed, preview_release_installed, NULL, out, length);
}

static int vf_has_mod_renderprog(const char *prog_name)
{
    char req[256];
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (!prog_name || !*prog_name || !sh_modserve_active()) return 0;
    _snprintf_s(req, sizeof req, _TRUNCATE, "generated/decls/renderprog/%s.decl", prog_name);
    if (sh_modserve_open(req, &bytes, &len) > 0) {
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        return 1;
    }
    _snprintf_s(req, sizeof req, _TRUNCATE, "generated/renderprogs/%s.decl", prog_name);
    if (sh_modserve_open(req, &bytes, &len) > 0) {
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        return 1;
    }
    return 0;
}

static void install_features(const sig_result *results, size_t db)
{
    /* Arm time-critical vanilla engine fixes (_decalsImageAtlas 16K expansion, Vulkan stale pipeline
     * warning fix, and stock engine patches) first, before idRenderSystemLocal::Init runs on boot. */
    sh_vanilla_fixes_install_early(results, db, g_doom_base);

    /* Register built-in isolated vanilla fixes, the #str_ injector, and the resource-provider shadow
     * before mod-bundle indexing runs: indexing many installed mods can take seconds, whereas the
     * engine starts reading remaplist.md6remap, english.lang, and stock decls right away. The shadow
     * queries the published mod index dynamically at open time, and mod strings refresh once the boot
     * index publishes. */
    sh_vanilla_fixes_install(results, db, g_doom_base, vf_has_mod_renderprog);
    {
        static sh_process_heap_api strids_heap;
        void *sort_body = sig_pointer(results, db, "StridsSortBody");
        if (sh_process_heap_bind(&strids_heap, results, db, g_doom_base))
            sh_strids_set_process_heap(&strids_heap);
        sh_asset_gameplay_labels(sh_strids_cached_label);
        need(sh_strids_install(sort_body,
                               sig_pointer(results, db, "StridsTableLea"),
                               sig_pointer(results, db, "StridsInsert"),
                               sig_pointer(results, db, "StridsHash"),
                               sig_pointer(results, db, "IdStrAssign")),
             "the language table cannot be extended", SH_FEATURE_TEXT, NULL, NULL);
    }
    void *res_ctor = sig_pointer(results, db, "ResProviderCtor");
    void *read_string = sig_pointer(results, db, "IdFileReadString");
    void *compare = sig_pointer(results, db, "IdFileCompare");
    void *write_string = sig_pointer(results, db, "IdFileWriteString");
    int overrides_installed = need(sh_overrides_install(g_doom_base, res_ctor,
                                                        read_string, compare,
                                                        write_string),
                                   "the resource provider cannot be extended",
                                   SH_FEATURE_MODS, SH_FEATURE_GRID_SIZES, SH_FEATURE_TIMELINES);

    /* Stock player hands initialize while the editor mod index is still loading. */
    if (sh_script_weapon_install_cook_duration(g_doom_base))
        backend_log("HANDS: optional cook animation duration ready");
    else
        backend_log("HANDS: optional cook animation duration unavailable");
    if (sh_script_weapon_install_level_stats_growth(g_doom_base))
        backend_log("WEAPONS: dynamic idLevelStats weapon-stat capacity ready");
    else
        backend_log("WEAPONS: dynamic idLevelStats weapon-stat capacity unavailable");
    sh_saved_maps_bind((const void *)glb_resolve(g_doom_base, "cvar_system_slot", NULL), save_account);
    /* Map loading: rawmaps and the map carrier (mods, map settings) run inside
     * the DeserializeFromJson detour. */
    void *deser = sig_pointer(results, db, "DeserializeFromJson");
    sh_ms_boot_begin();
    sh_rawmap_set_boot_wait(boot_map_wait);
    need(sh_rawmap_swap_install(deser), "map loads cannot be intercepted",
         SH_FEATURE_RAWMAPS, SH_FEATURE_MODS, SH_FEATURE_MAP_SETTINGS);
    /* Answer "is the open map a branch?" for a swapped map, so the engine's own Save asks for
     * a name rather than overwriting the map the rawmap opened over. */
    sh_rawmap_branch_install(g_doom_base);

    /* The editor-frame hook: a main-thread frame boundary, and the in-place map
     * reload it drives for the File menu's Load Rawmap. */
    {
        void *ed_frame = sig_pointer(results, db, "EditorFrame");
        need(sh_editor_frame_install(ed_frame, sig_pointer(results, db, "EditorLoadMap"), g_doom_base),
             "the editor frame hook is not installed", SH_FEATURE_RAWMAPS, NULL, NULL);
        {
            void *read_text = sig_pointer(results, db, "ReadLocalSavedMapText");
            if (!sh_rawmap_bind_local_reads(sig_pointer(results, db, "LocalMapReadCall"), read_text, deser))
                backend_log("MAP: the local map read could not be identified; updated copies remain available in Rawmaps");
            need(sh_editor_frame_carrier_install(read_text, sig_pointer(results, db, "IdStrAssignCStr")),
                 "a rawmap cannot be opened without reading one of your saved maps", SH_FEATURE_RAWMAPS, NULL, NULL);
        }
        /* Save Rawmap serializes the open map, not the newest save on disk. The tag
         * function also derives the engine's idStr ctor/dtor. */
        sh_rawmap_set_live_serialize(sig_pointer(results, db, "EditorMapToJson"),
                                     sig_pointer(results, db, "SnapMapAddBranchTag"));
    }

    /* Saves: mirror to rawmap JSON and write the map carrier. */
    {
        void *serialize = sig_pointer(results, db, "SerializeToJson");
        need(sh_rawmap_save_install(serialize), "map saves cannot be intercepted",
             SH_FEATURE_RAWMAPS, SH_FEATURE_MODS, SH_FEATURE_MAP_SETTINGS);
    }
    need(sh_map_payload_install(results, db), "the map size limits are not raised",
         SH_FEATURE_LARGE_MAPS, NULL, NULL);
    sh_rawmap_embed_install(g_doom_base);

    /* Guard stale event-wire lists and interactables whose subsystem is absent.
     * Their implementations define the engine-layout checks and recovery limits. */
    sh_evwire_guard_install(g_doom_base, results, db);
    sh_interactable_guard_install(g_doom_base, results, db);
    sh_static_model_guard_install(g_doom_base, results, db);
    sh_static_model_heap_rule_install(g_doom_base, results, db);
    sh_serialized_entities_guard_install(results, db);
    /* Stop a failed map load's loading screen before the engine returns to the menu;
     * while it is armed the shield recovers faults during a load (redirect_policy.h). */
    if (!sh_load_screen_stop_add_map_end(sh_modscope_map_cancel))
        backend_log("scope: could not subscribe to CancelMapChange");
    sh_load_screen_stop_install(g_doom_base, results, db);

    void *get_decls = sig_pointer(results, db, "GetDeclsOfType");

    /* Installed mods: read every bundle index before the provider can be
     * asked for a file, so the first open already sees the table. Stock
     * pointers read the installed game through the bridge (modstock.h). */
    sh_modstock_register();
    /* Borrowed sound events: the game's bank index answers which stock bank
     * a sound decl needs (modbankinfo.h); read on the first question. */
    sh_mb_set_bank_need(sh_mbi_bundle_need);
    /* Mod scripts are compiled (never run) by every build that carries one. */
    sh_mb_set_script_check(sh_script_compile_check);
    /* A mod's "scenes" and "hud" blocks are checked when it is built. */
    sh_mb_set_extra_check(sh_modcontent_check);
    /* A folder a crash took away mid-replacement is put back first, so it serves on this boot, and
     * the work folders a crash left are removed. */
    (void)sh_ms_recover_work();
    /* A mod's material, effect and environment are served as the Graphics SDK compiles them (sdk.h): a look, values
     * that change, an effect's fx decl, an environment's env decl. */
    sh_modserve_set_material_filter(sh_sdk_serve_compile);
    /* Custom logic_node and Level 1 archetype entityDefs synthesize their Toybox rows, pins, and #str_ labels. */
    sh_modserve_set_entity_rows_provider(sh_sdk_entity_rows);
    /* What the product derives itself is registered by every pass as a mod's own decl is. */
    sh_modserve_set_product_owner(sh_modprog_owns);
    /* and a look's derived images are served wherever their material has compiled, with no pointer */
    sh_modserve_set_product_reader(sh_modprog_read);
    sh_mb_set_look_compiler(sh_look_compile_notes);
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    /* a speech decl is spoken once, when its mod is built: a played map holds the recorded line */
    sh_mb_set_speech_baker(sh_sdk_speech_build);
    /* a Refresh leaves the build's closure graph whole: entering Play and pinning read no file again */
    sh_ms_set_build_listener(sh_unit_built);
    /* and in Play a map's own mods serve what a published copy would carry (modserve.h, the Play view) */
    sh_modscope_set_view_source(sh_modpin_row_view, sh_modpin_view_free);
    sh_modscope_set_rule_view_source(sh_modpin_row_rule_view);
    /* the mod a map chose for a hook only one handler answers is asked first */
    sh_script_set_hook_choice(script_hook_choice);
    sh_sdk_runtime_install();                         /* the script calls that play them */
    /* A new serving table may change a module's shipped navigation. */
    sh_modserve_set_index_listener(sh_nav_bake_invalidate_sources);
    sh_editor_settings_prepare();
    /* Recover interrupted switches and migrate subscriptions before the first index. */
    {
        sh_mb_resolver ws_r;
        memset(&ws_r, 0, sizeof ws_r);
        ws_r.stock = boot_stock_exists;
        sh_cache_set_store_root(sh_ms_root);
        sh_cache_set_library(sh_prefab_mods_kept);
        sh_ws_set_product_version(modnet_version());
        sh_ws_set_resolver(&ws_r);
        sh_ws_set_safe_point(boot_ws_safe_point);
        sh_ws_set_signer(boot_ws_signer);
        sh_ws_set_rescan(sh_modui_workshop_poll);
        sh_modui_set_workshop(sh_ws_ui);
        sh_modpublish_set_published_listener(sh_ws_note_published);
        sh_modserve_set_workshop_source(boot_ws_source);
        sh_modserve_set_blob_source(sh_cache_file_source, sh_cache_local_changed);
        (void)sh_ws_boot();
    }
    sh_modserve_boot_strings(g_doom_base);
    (void)sh_modserve_index_boot();
    sh_strids_request_refresh();   /* also cover a boot with no main-thread declaration reads */
    /* Folders not built yet are built off this thread as a rescan builds
     * them, then indexed, once this install has released the store
     * (sh_ms_boot_release below), so the install never waits on it. */
    {
        sh_mb_resolver boot_r;
        memset(&boot_r, 0, sizeof boot_r);
        boot_r.stock = boot_stock_exists;
        (void)sh_ms_boot_sync(&boot_r, sh_modserve_boot_finished, 1);
        /* The map content cache (modcache.h): compositions build as the store builds, the index admits them, and
         * every load composes its rows' units; at start the cache drops what no kept map names. */
        sh_cache_set_resolver(&boot_r);
        sh_cache_set_rescan(sh_modserve_index_rescan);
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_set_restore_pin(sh_modpin_restore_installed);
        sh_modmanifest_set_stock_field(sh_mb_stock_field);
        sh_modmanifest_set_stock(sh_cache_stock_unit, sh_cache_stock_ready);
        sh_modmanifest_set_stock_lookup(sh_cache_stock_lookup);
        sh_modmanifest_set_whole(boot_composition_whole);
        {
            /* Sweep unused cache entries before starting the background Workshop sync. */
            HANDLE h = CreateThread(NULL, 0, boot_sweep_and_sync, NULL, 0, NULL);
            if (h) CloseHandle(h);
            else (void)sh_ws_sync_start();
        }
    }
    /* What a map uses of Snapmap+ itself flags it at every save (map_uses.h). */
    sh_modmanifest_set_uses(sh_map_uses);
    sh_modmanifest_set_actor_rows(sh_modserve_prepare_direct_actors, sh_modserve_direct_actor_map_uses,
                                 sh_modserve_restore_direct_actors);
    /* The free spawn-type bits' enum members, for the AI Filter's flags (modregistry.h). */
    sh_modserve_set_enum_extend(sh_typeinfo_enum_extend);

    /* Dimension-bearing module names use the same backend resource provider.
     * Construct native variants only when a map actually requests one. */
    int grid_installed = overrides_installed &&
        need(sh_grid_native_install(results, db, g_doom_base), "native module variants are unavailable",
             SH_FEATURE_GRID_SIZES, NULL, NULL);
    /* Bundle modules take the same private palette route. */
    if (grid_installed) {
        sh_grid_native_set_module_source(bundle_module_served);
        sh_grid_native_set_revision(sh_module_native_revision);
        sh_grid_native_set_refresh(sh_modserve_refresh_module);
        sh_grid_native_set_validator(validate_module_record);
        sh_grid_native_set_keeper(sh_modserve_keep);
        sh_grid_native_set_standins(sh_cache_module_standin);
        if(!sh_module_height_install(results,db))backend_log("MODULE: zero-portal placement unavailable");
        if(!sh_module_picker_install(results,db))backend_log("MODULE: Blueprint picker unavailable");
        need(sh_grid_snap_install(results, db, g_doom_base), "exact doorway attachment is unavailable",
             SH_FEATURE_GRID_DOORWAYS, NULL, NULL);
    }

    /* Navigation uses the resource shadow and map funnel; report its startup state. */
    sh_navmesh_install();

    /* Mod decl registration and the existence probe (needs the provider). */
    if (overrides_installed) {
        need(sh_modserve_install(results, db, g_doom_base), "mod declarations cannot be registered",
             SH_FEATURE_MODS, NULL, NULL);
        /* Mod virtual-texture families, cooked movies and ammo displays, and sound banks. */
        need(sh_modvt_install(results, db, g_doom_base), "mod texture families cannot be registered",
             SH_FEATURE_MOD_TEXTURES, NULL, NULL);
        need(sh_modswf_install(results, db, g_doom_base), "mod movies cannot be served",
             SH_FEATURE_MOD_MOVIES, NULL, NULL);
        (void)sh_modvideo_install(results, db, g_doom_base);
        need(sh_modsound_install(results, db, g_doom_base), "mod sound banks cannot be served",
             SH_FEATURE_MOD_SOUNDS, NULL, NULL);
    }
    (void)sh_modhud_install(results, db);

    /* Register cvars before commands. Commands additionally need cmdSystem;
     * each registration path handles missing dependencies independently. */
    sh_cvars_install(sig_pointer(results, db, "CvarRegister"), g_doom_base);

    void *cmdsys = sh_resolve_cmdsys(results, db, g_doom_base);
    need(sh_commands_install(sig_pointer(results, db, "AddCommand"), cmdsys,
                             sig_pointer(results, db, "Printf"), get_decls, g_doom_base),
         "the console command system is unavailable", SH_FEATURE_CONSOLE, NULL, NULL);

    /* Create the shared interface and launch the frontend after sh registration. */
    sh_ui_bridge_install();

    /* Bind apply dependencies before publishing their interface slots. */
    need(sh_apply_engine_install(results, db, g_doom_base, cmdsys), "the editor apply path is incomplete",
         SH_FEATURE_PREFABS, NULL, NULL);
    need(sh_fly_to_install(results, db), "the editor state switch is unavailable", SH_FEATURE_FLY_TO, NULL, NULL);
    need(sh_module_prefab_install(results, db, g_doom_base), "module save and place are unavailable",
         SH_FEATURE_PREFABS, NULL, NULL);
    /* The tile's decl text is served by the override provider; the palette
     * build registers it before the first editor entry. */
    if (overrides_installed) {
        need(sh_timeline_tile_install(results, db, g_doom_base), "the editor palette cannot be extended",
             SH_FEATURE_TIMELINES, NULL, NULL);
        /* Extended snapWeaponFamily IDs (1..16383) in editor palette & loadout pickers. */
        (void)sh_weapon_family_install(g_doom_base);
    }
    sh_budget_table_install(results, db);
    if (grid_installed)
        need(sh_grid_editor_install(results, db, sh_grid_native_read, sh_grid_native_apply),
             "the native property panel cannot be extended", SH_FEATURE_GRID_PROPERTIES, NULL, NULL);
    /* The Snapmap+ settings tab owns the Settings / Properties hooks and the
     * grid editor's property slot; mod settings register groups into it. */
    need(sh_settings_tab_install(results, db), "the settings screen cannot be extended",
         SH_FEATURE_SETTINGS_TAB, NULL, NULL);
    (void)sh_entity_props_install(results, db, g_doom_base);
    need(sh_map_render_install(results, db, g_doom_base) && sh_map_render_editor_install(results, db),
         "the rendering controls cannot be bound", SH_FEATURE_RENDERING, NULL, NULL);
    if (need(sh_map_bounds_install(results, db, g_doom_base), "the editor bounds cannot be changed",
             SH_FEATURE_MAP_BOUNDS, NULL, NULL))
        (void)sh_map_bounds_settings_register();
    need(sh_editor_settings_register(), "authored settings could not join the settings screen",
         SH_FEATURE_SETTINGS_TAB, NULL, NULL);
    need(sh_editor_zoom_install(results, db, g_doom_base), "the Blueprint camera limits cannot be changed",
         SH_FEATURE_ZOOM, NULL, NULL);
    /* After the Grid Room install: the cell choice counts its module bounds. */
    need(sh_world_area_cell_install(results, db, g_doom_base), "the world cell size cannot be changed",
         SH_FEATURE_WORLD_CELLS, NULL, NULL);
    need(sh_object_entry_install(results, db), "the Object Mode entry drop cannot be changed",
         SH_FEATURE_OBJECT_ENTRY, NULL, NULL);
    need(sh_place_anywhere_install(results, db), "the placement gates cannot be changed",
         SH_FEATURE_PLACE_ANYWHERE, NULL, NULL);

    /* Navigation geometry follows editor actions rather than a poll. */
    sh_apply_engine_install_edit_hook(results, db);
    /* Scenes hide and show the HUD through their own animation events. */
    (void)sh_modhud_scene_install(results, db);
    /* Mod scene nodes play at the player who activated them. */
    need(sh_modscene_place_install(results, db, g_doom_base), "scene actions cannot be redirected",
         SH_FEATURE_MOD_SCENES, NULL, NULL);

    /* Expose live entity reads so navigation sees marks edited since map load. */
    sh_nav_bake_set_live_editor(sh_apply_engine_entity_valid,
                                sh_apply_engine_entity_json,
                                sh_apply_engine_entity_transform, NULL);
    sh_nav_bake_set_snapshot(sh_apply_engine_nav_regions, NULL);
    need(sh_nav_menu_install(results, db), "the Start menu cannot be extended", SH_FEATURE_NAVIGATION, NULL, NULL);
    backend_log(sh_cursor_pick_install(results, db, g_doom_base)
        ? "Input: world cursor picks run when a world-space menu needs them"
        : "Input: native eager world cursor picks retained");

    /* Read marks at entry to edit-to-build conversion, on the engine main thread.
     * Later bake callbacks can see entities with incomplete defsub state and
     * cannot safely clone them. Install only after the live read surface exists. */
    {
        void *snapbuild = sig_pointer(results, db, "SnapMapEditToSnapBuild");
        need(sh_nav_play_install(snapbuild), "the play build cannot be observed",
             SH_FEATURE_NAVIGATION, NULL, NULL);
        need(sh_nav_play_install_actor_source(results, db, sh_modserve_actor_play_text),
             "the Play build cannot isolate unavailable named actors", SH_FEATURE_MODS, NULL, NULL);
        sh_nav_play_install_instances(results, db);
        sh_nav_play_install_volume_contents(results, db);
        sh_nav_play_install_overlay(results, db);
    }

    /* Bind engine slots after the interface and apply dependencies exist.
     * The editor singleton resolves through the engine-globals anchor. */
    sh_iface_engine_install(results, db, g_doom_base);
    /* Uninstall's undo-history clear: the push EditorCommitEdit calls (editor_undo.h). */
    (void)sh_editor_undo_install(results, db, g_doom_base);

    /* The native dialog binding the product raises its own questions through. */
    sh_engine_dialog_install(results, db, g_doom_base);

    /* Published-map and offline-play gates: a map whose manifest names a
     * missing bundle is held for the native Yes/No; needs the parse detour's
     * classification and the dialog binding above. */
    need(sh_modpublished_install(results, db, g_doom_base), "published maps cannot be checked for their mods",
         SH_FEATURE_PUBLISHING, NULL, NULL);
    need(sh_modpublish_install(results, db, g_doom_base), "publishing cannot carry mods",
         SH_FEATURE_PUBLISHING, NULL, NULL);
    /* Co-op lobbies for modded maps: the host's start waits for every player's map content, a joiner downloads in
     * the lobby (modlobby.h); needs the published-map gates above. */
    need(sh_modlobby_install(results, db, g_doom_base), "a co-op lobby cannot wait for its players' map content",
         SH_FEATURE_PUBLISHING, NULL, NULL);

    /* Bind dependencies for the already-registered entity commands. */
    sh_entity_install(results, db, g_doom_base, cmdsys);

    /* Bind reflection functions and the signed decl-manager accessor call site. */
    sh_typeinfo_install(results, db, g_doom_base);
    sh_modserve_set_actor_derives(sh_typeinfo_class_derives);

    /* Owner-bound companions (companion_engine.h): CallSpawn is detoured only
     * when an admitted bundle declares companions. */
    if (overrides_installed) {
        (void)sh_companions_install(results, db, g_doom_base);
        need(sh_companions_spawn_ready() && sh_direct_iter_install(results, db, g_doom_base),
             "For Each AI cannot visit directly placed actors", SH_FEATURE_MODS, NULL, NULL);
    }
    /* A render parm always gets a parm state slot (parmslots.h): the product's programs keep theirs, a parm past
     * a full range shares one instead of stopping the load. */
    (void)sh_parmslots_install(results, db, g_doom_base);
    /* Simulated motion for a CPU particle stage that asks for it in its decl (particlemotion.h): only a mod's
     * stage can, so the particle vertex writer is detoured only when mods are served. */
    if (overrides_installed) (void)sh_particlemotion_install(results, db, g_doom_base);
    /* Cache writes out of the game folder (cachewrites.h): the atomic write is handed the save path for the
     * engine's generated files and its flight file, which the engine's search path finds there. */
    if (overrides_installed) (void)sh_cachewrites_install(g_doom_base);
    /* Placed entities follow a level purge (entity_relink.h): one that names a campaign material, decal or sound
     * inline holds a level-1 resource, which Play frees; it reads its definition again when the editor is active. */
    (void)sh_entity_relink_install(g_doom_base);
    if (!sh_actor_cleanup_install(results, db, g_doom_base))
        backend_log("Actor cleanup: one or more model or wave cleanup hooks are unavailable");
    /* Clip events (clip_events.h): the three event lookups, detoured at the first Play whose mods add rows to
     * their own clips. */
    if (overrides_installed) (void)sh_clip_events_install(g_doom_base);
    else sh_feature_off(SH_FEATURE_CLIP_EVENTS, "mods are not served");
    /* Attachment tags (attach_tags.h): the tag-info lookup, detoured at the first Play whose mods give tag info
     * for their own attachments. */
    if (overrides_installed) (void)sh_attach_tags_install(g_doom_base);
    else sh_feature_off(SH_FEATURE_ATTACHMENT_TAGS, "mods are not served");
    /* Level templates (level_templates.h): a level load builds entity templates only for the mods its map
     * declares, so an installed mod's entityDefs never reach a map that does not use it. */
    if (overrides_installed) (void)sh_level_templates_install(g_doom_base);
    if (!sh_saved_views_install(g_doom_base))
        backend_log("MAP: explicit room-view preservation could not be installed");
    /* The kill score (kill_score.h): a ported demon's kill scores in the map's Player Score as the stock demon its
     * conductor row says it stands in for. */
    if (overrides_installed) {
        (void)sh_kill_score_install(g_doom_base);
        if (!sh_ribbon_motion_install(results, db))
            backend_log("RIBBON: custom motion or width is unavailable");
        if (!sh_encounter_spawn_install(results, db))
            backend_log("MODS: exact selection of ported actors sharing a spawn class is unavailable");
        if (!sh_campaign_boss_capture_install(results, db))
            backend_log("MODS: Campaign boss authored health capture is unavailable");
        if (!sh_campaign_boss_health_install(results, db))
            backend_log("MODS: Cyberdemon percentage checks will use unscaled health");
        if (!sh_campaign_boss_cyber_install(results, db))
            backend_log("MODS: Cyberdemon stun will only recognize the Campaign BFG arc");
        if (!sh_campaign_boss_guard_install(results, db))
            backend_log("MODS: guard team selection, health scaling and co-op stun are unavailable");
        if (!sh_campaign_boss_spider_install(results, db))
            backend_log("MODS: Spider Mastermind health, co-op stun and helper cleanup are unavailable");
    }
    /* The sync clock (sync_clock.h): the animation re-anchor, detoured at the first Play that serves a mod, so every
     * participant of a mod demon's sync re-anchors as the player does. */
    if (overrides_installed) (void)sh_sync_clock_install(g_doom_base);
    else sh_feature_off(SH_FEATURE_SYNC_CLOCK, "mods are not served");
    /* Phase-sync bounds guard (phase_sync.h): stops UpdateSyncGroups reading syncData[-1] on companion models. */
    if (overrides_installed) (void)sh_phase_sync_install(g_doom_base);
    /* Native MD6 pose-driver injection and projected-role phase sync (pose_driver.h). */
    if (overrides_installed) (void)sh_pose_driver_install(g_doom_base);
    /* Null-goreGraph serialization guards and generic-demon spawn gore init (ai_gore.h). */
    if (overrides_installed) (void)sh_ai_gore_install();
    /* Main-thread hydration for co-op entities receiving a dynamic render model (coop_model_sync.h). */
    (void)sh_coop_model_sync_install(g_doom_base);

    /* Mod scripts (script/script_hooks.h): the frame hook (committed only at a Play whose mods carry
     * scripts), the CallSpawn-chain spawn subscriber and the map-end subscriber. A failed install records
     * mod scripts off with its reason. */
    if (overrides_installed) (void)sh_script_hooks_install(results, db, g_doom_base);
    if (overrides_installed && !sh_campaign_boss_targets_install(results, db))
        backend_log("MODS: Campaign boss target selection is unavailable");
    /* before any mod decl is parsed: a graph's script classes resolve at its parse */
    if (overrides_installed) (void)sh_script_fsm_install(g_doom_base);
    else sh_feature_off(SH_FEATURE_MOD_SCRIPTS, "mods are not served");
    /* Script nodes (script/api/snapmap/script_node.h): node():fire, vars and the Relay
     * hook committed at the first Play with scripts. A mod's Script node row
     * is served whatever happens here, so a map holding one always loads. */
    if (sh_feature_is_off(SH_FEATURE_MOD_SCRIPTS)) sh_feature_off(SH_FEATURE_SCRIPT_NODES, "mod scripts are off");
    else need(sh_script_node_install(results, db, g_doom_base),
              "the game's Relay, output or variable functions are not the expected ones", SH_FEATURE_SCRIPT_NODES,
              NULL, NULL);
    /* Scripts driving their own demons (script/api/ai/script_api_ai.h): the calls run
     * through the entity calls' event helper; the demon park (a detour of the
     * engine's IsRunningScript) is committed at the first command. */
    if (sh_feature_is_off(SH_FEATURE_MOD_SCRIPTS)) sh_feature_off(SH_FEATURE_SCRIPT_DEMONS, "mod scripts are off");
    else need(sh_script_ai_install(g_doom_base),
              "the game's AI functions are not the expected ones", SH_FEATURE_SCRIPT_DEMONS, NULL, NULL);

    /* Decode virtual-texture previews from installed files through the signed
     * engine page decoder; no renderer or GPU calls are needed. */
    sh_megapreview_install(results, db, g_doom_base);
    sh_imgpreview_bind_modules(sh_module_catalog,sh_module_preview);
    sh_modpreview_install();
    /* Start bounded prefab geometry previews using the installed-resource index. */
    sh_prefabpreview_set_module_source(preview_module_source);
    sh_prefabpreview_install();
    /* Bind editor audio audition and stop functions together. */
    sh_soundpreview_install(results, db, g_doom_base, cmdsys);

#ifdef SH_DIAG
    /* The cs_dontuse math overrides: the diagnostic build only, off until toggled. */
    sh_algo_install(g_doom_base);
#endif

    /* Bind registry enumeration for the visibility-toggle command. */
    sh_target_any_install(get_decls);

    /* Bare wire targets receive native references; real nodes retain stock wiring. */
    sh_wiring_cleandirect_install(g_doom_base);

    /* Add SWF clipboard shortcuts; paste requires its own assignment signature. */
    sh_swf_textedit_install(g_doom_base);
}

static DWORD WINAPI bootstrap_thread(LPVOID p)
{
    char line[256];
    (void)p;
    /* The host image is identified once: the executable is not wrapped, and
     * nothing about it changes while the process runs. */
    g_doom_base = (uint8_t *)sh_host_image_base();
    g_doom_size = sh_host_image_size();
    if (g_doom_base == NULL) {
        backend_log("FATAL: host process is not a supported DOOM 2016 build "
                    "(expected DOOMx64vk.exe or DOOMx64.exe)");
        return 0;
    }

    /* Every engine address and layout here is for one build, identified by the
     * executable's SHA-256. On anything else this DLL only forwards XInput. */
    if (!sh_host_is_supported_build()) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
            "game: unsupported executable %s (%s); Snapmap+ is off and only forwards controller input",
            sh_host_image_name(), sh_host_executable_hash8()[0] ? sh_host_executable_hash8() : "unhashed");
        backend_log(line);
        /* The player is told too, once at boot, on this thread (the game is not waiting on it). */
        MessageBoxW(NULL,
                    L"This copy of DOOM is not the build this Snapmap+ release supports (the April 2024 "
                    L"update, Steam build 13954591), so Snapmap+ is off for this session and the game "
                    L"runs without it.\n\nDOOM was probably updated. Run the Snapmap+ installer again: it "
                    L"installs the release that matches your copy of DOOM, or tells you that none does yet.",
                    L"Snapmap+ is off", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    {
        char game[SH_GAME_IDENTITY_MAX];
        sh_host_game_identity(game, sizeof game);
        _snprintf_s(line, sizeof line, _TRUNCATE,
            "game: %s, %s renderer, base %p, size %zx, process age %lu ms", game,
            sh_host_identity()->vulkan ? "Vulkan" : "OpenGL", (void *)g_doom_base, g_doom_size,
            sh_boot_pacing_process_age_ms());
        backend_log(line);
    }

    /* The engine's "common" preload starts a few seconds after launch and is
     * paced by waits that boot_pacing.c shortens; patch those first. */
    {
        sig_result boot[SH_BOOT_PACING_SIGS];
        (void)sh_boot_pacing_match(g_doom_base, boot, SH_BOOT_PACING_SIGS);
        (void)sh_boot_pacing_install(boot, SH_BOOT_PACING_SIGS, SH_BOOT_PACING_DEFAULT,
                                     sh_boot_pacing_process_age_ms());
    }

    sh_user_dirs_ensure();
    if (!sh_rawmap_migrate_default()) backend_log("rawmap: could not finish moving earlier default files");
    sh_config_init(); /* nonfatal: the service retains defaults and status flags on failure */

    /* Every signature at its recorded RVA, once (src/sdk/sigs): one short byte compare each. A signature that
     * fails turns off only the code that needs it. */
    size_t total = 0, db = SH_SIG_COUNT;
    const sig_result *results = sh_sig_results();
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    size_t resolved = sh_sigs_resolve(g_doom_base);
    QueryPerformanceCounter(&t1);
    unsigned long resolve_us = (unsigned long)((t1.QuadPart - t0.QuadPart) * 1000000 / freq.QuadPart);
    for (size_t i = 0; i < db; i++) total += !sh_sig_other_renderer(&SH_SIGNATURES[i], &results[i]);
    _snprintf_s(line, sizeof line, _TRUNCATE, "signatures: %zu/%zu at their recorded addresses (%lu us)",
                resolved, total, resolve_us);
    backend_log(line);
    for (size_t i = 0; i < db; i++) {
        if (results[i].status == SIG_OK || sh_sig_other_renderer(&SH_SIGNATURES[i], &results[i])) continue;
        _snprintf_s(line, sizeof line, _TRUNCATE, "signature %s: %s", results[i].name,
                    sig_status_reason(results[i].status));
        backend_log(line);
    }

    /* The patch primitive and a scratch detour are checked before any engine code is touched. */
    int patching_ok = sh_patch_selftest();
#ifdef SH_DIAG
    if (!sh_algo_selftest()) backend_log("algo: the math override self-test failed");
#endif
    patching_ok = sh_smoke_run(g_doom_base, results, db, resolve_us / 1000) && patching_ok;

    /* Resolve and log all data anchors here so unsupported dependencies are visible. */
    {
        size_t gtotal = glb_db_count();
        size_t gok    = glb_resolve_all(g_doom_base);
        _snprintf_s(line, sizeof line, _TRUNCATE, "engine globals: %zu/%zu resolved", gok, gtotal);
        backend_log(line);
    }

    if (patching_ok) install_features(results, db);
    else {
        sh_iface_engine_slots slots;
        sh_feature_off(SH_FEATURE_ALL, "the patch self-test failed, so no engine code was changed");
        /* Bind features_off before opening the window so the player can read why. */
        memset(&slots, 0, sizeof slots);
        slots.features_off = sh_feature_health_slot;
        sh_iface_bind_engine_slots(&slots);
        sh_ui_bridge_install();
    }

    /* Arm the resident fault shield after startup resolution. */
    /* Its Frame hook is the main-thread tick: console registration and the
     * window's main-thread calls run there. */
    if (!shield_install(g_doom_base, g_doom_size, results, patching_ok ? db : 0) && patching_ok) {
        sh_feature_off(SH_FEATURE_CONSOLE, "the main-frame hook is not installed");
        sh_feature_off(SH_FEATURE_PREFABS, "the main-frame hook is not installed");
    }

    /* The install is done with the mod store: the boot build may start. */
    sh_ms_boot_release();

    {
        char *off = sh_features_off_text();
        if (off) backend_log(off);
        free(off);
    }
    _snprintf_s(line, sizeof line, _TRUNCATE, "startup: install complete at process age %lu ms",
                sh_boot_pacing_process_age_ms());
    backend_log(line);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
#ifdef SH_DIAG
    static int diag_started;
#endif
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        /* Campaign and Multiplayer only need the independent XInput proxy.
         * Switching to SnapMap starts a new process with +com_gameType 1. */
        if (!sh_game_is_snapmap(GetCommandLineA())) return TRUE;
        backend_set_logpath_from_module(hinst);   /* sh_backend.log under <DOOM>\snapmap-plus\logs\ */
        shield_set_logpath_from_module(hinst);     /* shield_faults.log beside it */
#ifdef SH_DIAG
        /* Diagnostic builds record faults and environment details without recovering. */
        shield_diag_install(hinst);
        diag_started = 1;
#endif
        /* Don't do engine work in DllMain (loader lock). Spin the bootstrap onto its own thread. */
        HANDLE h = CreateThread(NULL, 0, bootstrap_thread, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
    else if (reason == DLL_PROCESS_DETACH) {
#ifdef SH_DIAG
        if (diag_started) shield_diag_detach();   /* record crash-vs-clean-exit in sh_diag.log */
#endif
        /* Process exit releases the preview worker and log handle.
         * Waiting or taking their locks here can deadlock the loader. */
    }
    return TRUE;
}
