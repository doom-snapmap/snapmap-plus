# Build the x64 XINPUT1_4.dll backend with Visual Studio 2022 C++ Build Tools.
# Run: pwsh -File build.ps1 [-Out XINPUT1_4.dll] [-Diag] [-VcVarsVer <version>]
# Backend translation units are listed in Sources below. Keep this script ASCII for PS 5.1.
param(
    [string[]]$Sources = @("dllmain.c", "host_image.c", "signatures.c", "feature_health.c", "engine_globals.c", "hook.c", "smoke.c",
                           "rawmap.c", "modlocal.c", "modupgrade.c", "local_map_copy.c", "modmanifest.c", "user_dirs.c", "editor_frame.c", "grid_room.c", "grid_room_resources.c", "grid_room_decl.c", "map_shards.c", "sha256.c", "map_carrier.c", "map_payload.c", "navmesh.c", "nav_regions.c", "nav_entitydef.c", "nav_bake.c", "nav_menu.c", "cursor_pick.c", "nav_play.c", "nav_snapshot.c", "nav_traversal.c", "aas_edit.c", "aas_augment.c", "nav_geometry.c", "nav_overlay.c", "nav_preview.c", "engine_dialog.c", "strids.c",
                           "overrides.c", "vanilla_fixes.c", "vanilla_vk.c", "vanilla_world.c", "vanilla_collision.c", "vanilla_spawn.c", "vanilla_ik.c", "vanilla_surface.c", "vanilla_audio.c", "vanilla_flares.c", "vanilla_hotbox.c", "vanilla_vt.c", "vanilla_suit.c", "vanilla_widgets.c", "vanilla_files.c", "grid_room_editor.c", "map_render.c", "map_render_native.c", "map_render_editor.c", "grid_room_asset.c", "grid_room_nav.c", "grid_room_native.c", "module_catalog.c", "module_slots.c", "module_height.c", "module_picker.c", "module_observe.c", "grid_room_areas.c", "world_area_cell.c", "editor_toast.c", "object_entry.c", "place_anywhere.c", "grid_room_snap.c", "grid_room_edit.c", "raw_deflate.c", "saved_maps.c", "map_uses.c", "decl_text.c", "decl_tree.c",
                           "cvars.c", "commands.c", "commands_decode.c", "cmd_lists.c", "clipboard.c",
                           "config.c", "config_json.c",
                           "entity.c", "cheatkeep.c", "typeinfo.c", "preview.c", "megapreview.c", "archive_index.c", "imgpreview.c", "asset_inspect.c", "asset_export.c", "asset_glb_storage.c", "prefabpreview.c", "soundpreview.c", "bcn.c", "patch.c", "x64_len.c", "target_any.c", "wiring_cleandirect.c", "swf_textedit.c", "ui_bridge.c",
                           "iface_engine.c", "editor_placed_names.c", "editor_delete.c", "editor_undo.c", "apply_engine.c", "prefab_grab.c", "entity_bounds.c", "fly_to.c", "module_prefab.c", "module_prefab_map.c", "prefab_mods.c", "prefab_block.c", "timeline_tile.c", "player_skin.c", "player_hud.c", "direct_actor_iter.c", "modserve.c", "modserve_index.c", "modserve_scope.c", "modserve_plan.c", "map_cvars.c", "modregistry.c", "modregistry_choices.c", "modserve_engine.c", "modtypeinfo.c", "modledger.c", "modswf.c", "modsound.c", "modsound_view.c", "modsound_scope.c", "modhud.c", "modhud_scene.c", "modscene_place.c", "modscene_decl.c", "modcontent.c", "modpublished.c", "modlobby.c", "modpublish.c", "modpub_sites.c", "modunit.c", "modpin.c", "modclaim.c", "modcache.c", "modworkshop.c", "modkey.c", "event_registry.c", "budget_table.c", "mp_json.c", "../common/snapmap_plus_iface.c",
                           "../common/log_rotate.c",
                           # The backend owns the SnapStack command handlers and stores.
                           "snapstack.c", "json_patch.c",
                           # The cvar unlocker is part of the backend; DOOM uses the native dinput8 DLL.
                           "cvar_unlock.c",
                           "backend_log.c", "perf.c", "xinput_proxy.c",
                           # The fault shield shares this backend's hook and signature implementations.
                           # Do not add the shield's duplicate hook.c or signatures.c.
                           "../fault_shield/veh.c", "../fault_shield/recovery.c",
                           "../fault_shield/fault_record.c", "../fault_shield/shield_sigs.c",
                           # Crash-report dialog evidence.
                           "../fault_shield/crash_record_format.c", "../fault_shield/crash_report.c",
                           # Guards for event-link walks and interactable spawning.
                           "../fault_shield/mapload_guards.c",
                           "../fault_shield/serialized_entities_guard.c",
                           # Static model guard.
                           "../fault_shield/static_model_guard.c",
                           # Stops a failed map load's loading screen at CancelMapChange.
                           "../fault_shield/load_screen_stop.c", "../fault_shield/saved_map_guard.c",
                           "../fault_shield/shield_module.c", "../fault_shield/fault_shield.c",
                           # Map bounds, Blueprint zoom and the Snapmap+ settings tab.
                           "settings_tab.c", "editor_settings.c", "editor_sheets.c", "entity_properties.c", "map_bounds.c", "map_settings.c", "editor_zoom.c",
                           # Boot preload pacing (load-screen video lock, read poll).
                           "boot_pacing.c", "saved_views.c",
                           "ribbonmotion.c", "ribbonmotion_math.c",
                           "actor_cleanup.c",
                           # Mod bundles, the local mods store, the sh_mods command and the Mods tab.
                           "modbundle.c", "sdk_module_compiler.c", "modfont.c", "modbundle_scan.c", "modbundle_closure.c", "modbundle_cache.c", "modsalt.c", "modauthor.c", "strkeys.c", "modbankinfo.c", "modstock.c", "modprog.c", "modlook.c", "sdk.c", "sdkparse.c", "sdkvalues.c", "modeffect.c", "modenv.c", "modwound.c", "modenemy.c", "sdk_archetypes.c", "sdk_frontier.c", "sdk_logic_node.c", "sdk_weapon.c", "sdk_speech.c", "sdk_runtime.c", "programs/programs_layered.c", "programs/programs_particles.c", "programs/programs_hair.c", "parmslots.c", "parmslots_rule.c", "particlemotion.c", "particlemesh_uv.c", "particlemotion_sim.c", "particlemotion_planes.c", "cachewrites.c", "cachewrites_rule.c", "cachewrites_wide.c", "entity_relink.c", "entity_relink_rule.c", "clip_events.c", "clip_events_rule.c", "md6_registry.c", "md6_registry_engine.c", "attach_tags.c", "attach_tags_rule.c", "hands_subweb.c", "level_templates.c", "level_templates_rule.c", "encounter_spawn.c", "campaign_boss_compat.c", "kill_score.c", "kill_score_rule.c", "weapon_family.c", "weapon_family_rule.c", "sync_clock.c", "sync_clock_rule.c", "phase_sync.c", "phase_sync_rule.c", "pose_driver.c", "pose_driver_rule.c", "ai_gore.c", "ai_gore_rule.c", "coop_model_sync.c", "modlibrary.c", "modcmd.c", "modscope.c", "modui.c", "modmap.c",
                           # The mod store client (WinHTTP), upload/download, the rawmap ZIP export and the ZIP form.
                           "modnet.c", "modtransfer.c", "snappack.c", "snappack_mega2.c", "snappack_vlc.c", "snappack_hdp.c", "snappack_pyramid.c",
                           "snappack_bimage.c", "snappack_geom.c", "snappack_anim.c", "snappack_audio.c", "../third_party/zstd/zstd.c", "modexport.c", "modzip.c",
                           # Mod virtual-texture families, and the sh_vt diagnostic.
                           "modvt.c", "modvt_resident.c", "modvideo.c", "vt_harness.c",
                           # Owner-bound companions a mod declares for its tiles.
                           "companion.c", "companion_engine.c",
                           # Mod scripts: the sandboxed Lua runtime and the vendored Lua 5.4 core
                           # (lstrlib.c is compiled only through script_lstrlib.c).
                           "script/script_runtime.c", "script/script_api_table.gen.c", "script/script_api_policy.gen.c", "script/script_api_sites.gen.c", "script/script_reason.c", "script/script_compile.c", "script/script_lib_base.c", "script/script_sdk_lua.c", "script/script_lstrlib.c",
                           # Mod scripts' engine side: the frame hook, map gates, entity handles and queues,
                           # the served folders' file source and the sh_scripts console command.
                           "script/script_hooks.c", "script/script_queue.c", "script/script_handles.c",
                           # Hook sites the generated table declares (placement, RTTI vtable census) and the generated
                           # policy tables' decisions every route consults.
                           "script/script_hook_sites.c", "script/script_policy.c",
                           "script/script_source.c", "script/script_console.c",
                           # Classes a mod's script supplies to the game's AI state machines.
                           "script/script_fsm.c",
                           # Mod scripts: the shared call layer, any field of any entity by name, every engine event,
                           # SnapMap event, cvar and decl, and the event bus. The domain modules under script/api/
                           # are found below, not listed here.
                           "script/script_api_common.c",
                           "script/script_reflect.c", "script/script_api_reflect.c",
                           "script/script_api_game.c",
                           "script/script_event_bus.c",
                           # Mod scripts: a mod's saved data (store.mod, store.map, store.player) and its writer.
                           "script/script_store.c", "budget_virtualize.c", "episode_transition.c", "script/script_debug.c",
                           "audio_decode.c", "audio_sysbank.c", "audio_mixer.c",
                           "../third_party/lua/lapi.c", "../third_party/lua/lauxlib.c", "../third_party/lua/lbaselib.c", "../third_party/lua/lcode.c", "../third_party/lua/lcorolib.c", "../third_party/lua/lctype.c", "../third_party/lua/ldebug.c", "../third_party/lua/ldo.c", "../third_party/lua/ldump.c", "../third_party/lua/lfunc.c", "../third_party/lua/lgc.c", "../third_party/lua/llex.c", "../third_party/lua/lmathlib.c", "../third_party/lua/lmem.c", "../third_party/lua/lobject.c", "../third_party/lua/lopcodes.c", "../third_party/lua/lparser.c", "../third_party/lua/lstate.c", "../third_party/lua/lstring.c", "../third_party/lua/ltable.c", "../third_party/lua/ltablib.c", "../third_party/lua/ltm.c", "../third_party/lua/lundump.c", "../third_party/lua/lutf8lib.c", "../third_party/lua/lvm.c", "../third_party/lua/lzio.c"),
    [string]$Out = "XINPUT1_4.dll",
    # Diag adds SH_DIAG and the crash/environment logger for troubleshooting.
    [switch]$Diag,
    # Pin the MSVC toolset for reproducible release builds. An empty value uses
    # the installed default; SNAPMAPPLUS_VCVARS_VER shares the pin with the UI build.
    [string]$VcVarsVer = $env:SNAPMAPPLUS_VCVARS_VER
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

. (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "tools\cbuild.ps1")
$toolset = Import-MsvcEnv $VcVarsVer
Write-Host "[build] MSVC toolset $toolset"

# The script SDK's Lua libraries ship as generated bytes (script\script_sdk_lua.c); a stale file stops the build.
$node = Get-Command node -ErrorAction SilentlyContinue
if ($node) {
    & $node.Source (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "tools\gen_script_sdk.js") --check
    if ($LASTEXITCODE -ne 0) { throw "script\script_sdk_lua.c does not match src\sdk\lua: run node tools\gen_script_sdk.js and commit the result" }
} else {
    Write-Host "[build] node not found: script\script_sdk_lua.c was not checked against src\sdk\lua"
}

# The script API's tables, reference and stubs are generated from src\sdk\api; a stale one stops the build. The
# same run writes the merged table beside the DLL for the leak gate (build\script_api.json).
if ($node) {
    $apiMerged = Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "build\script_api.json"
    & $node.Source (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "tools\gen_script_api.js") --check --merged $apiMerged
    if ($LASTEXITCODE -ne 0) { throw "the script API's generated files do not match src\sdk\api: run node tools\gen_script_api.js and commit the result" }
} else {
    Write-Host "[build] node not found: the script API's generated files were not checked against src\sdk\api"
}

# The engine signature tables are generated from src\sdk\sigs (tools\signatures\gen_signatures.js); a stale table
# or a lookup of a signature no table defines stops the build.
if ($node) {
    & $node.Source (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "tools\signatures\gen_signatures.js") --check
    if ($LASTEXITCODE -ne 0) { throw "the signature tables do not match src\sdk\sigs: run node tools\signatures\gen_signatures.js and commit the result" }
} else {
    Write-Host "[build] node not found: the signature tables were not checked against src\sdk\sigs"
}

# Accepts comma-separated source names as well as a PowerShell array.
if ($Sources.Count -eq 1 -and $Sources[0] -match ",") { $Sources = $Sources[0].Split(",") }

# Asset Workbench stages: every asset_stage_*.c (one stage file, plus any asset_stage_<id>_*.c helpers it adds)
# builds without a list edit, so stage work in parallel never touches this script. Sorted for a stable link.
if ($Sources -contains "asset_inspect.c") {
    $stageSources = @(Get-ChildItem -Path $here -Filter "asset_stage_*.c" -File | Sort-Object Name | ForEach-Object { $_.Name })
    $Sources = @($Sources | Where-Object { $_ -notlike "asset_stage_*.c" }) + $stageSources + @("asset_explorer_scene.c", "asset_explorer_output.c")
}

# Mod scripts' domain modules: every .c under script\api\<module>\ (src/sdk/api/README.md) builds without a list
# edit, so a domain owner adding a part never touches this script. Sorted by path for a stable link.
if ($Sources -contains "script/script_runtime.c") {
    $apiRoot = Join-Path $here "script\api"
    $apiSources = @(Get-ChildItem -Path $apiRoot -Filter "*.c" -File -Recurse |
        ForEach-Object { "script/api/" + $_.FullName.Substring($apiRoot.Length + 1).Replace('\', '/') } | Sort-Object)
    $Sources = @($Sources | Where-Object { $_ -notlike "script/api/*" }) + $apiSources
}

# The optional logger; DllMain arms it when SH_DIAG is defined.
$defs = ""
$def = "xinput1_4.def"
if ($Diag) {
    # The cs_dontuse / sh_alginfo math overrides and the daemon's status export (diag_status.h, ordinals 300 to
    # 302) exist only in this build.
    $Sources += "../fault_shield/shield_diag.c", "algo.c", "diag_status.c"
    $defs = "/DSH_DIAG"
    $def = "xinput1_4_diag.def"
    Write-Host "[build] DIAGNOSTIC variant: +shield_diag.c +algo.c +diag_status.c /DSH_DIAG, xinput1_4_diag.def"
}

# Compiles from this directory with relative paths to avoid cmd quoting issues.
# xinput1_4.def is the sole export source and fixes native XInput ordinals (the diagnostic build uses
# xinput1_4_diag.def, the same set plus sh_diag_status); DOOM imports by ordinal.
$implib  = $Out -replace '\.dll$', '.lib'   # Import libraries and .exp files go under build/obj/backend.
# shell32 supplies known-folder APIs and ole32 frees their allocations. DLL, PDB and map outputs go to the
# repository build directory; /Z7 and /DEBUG:FULL keep debug data, /Brepro and /PDBALTPATH:%_PDB% make it reproducible.
# /INCREMENTAL:NO and /OPT:REF,ICF restore release layout; only changed sources recompile, then link.
$outDir = Join-Path (Split-Path -Parent (Split-Path -Parent $here)) "build"
$objDir = Join-Path $outDir "obj\backend"
$buildLog = Join-Path $outDir "build.log"
$objs = Invoke-CbCompile -WorkDir $here -Sources $Sources -Flags "/nologo /LD /O2 /W3 /we4013 /MT /Z7 /Brepro $defs /I..\common" `
    -ObjDir $objDir -ObjDirArg "..\..\build\obj\backend\" -IncludeDirs @((Join-Path $here "..\common")) -Log $buildLog
$objs += Invoke-CbVersionResource -Source (Join-Path $here "snapmap_plus_backend.rc") -ObjDir $objDir
$objArgs = ($objs | ForEach-Object { '"..\..\build\obj\backend\' + (Split-Path -Leaf $_) + '"' }) -join " "
$cl = "cl /nologo /LD /O2 /W3 /MT /Z7 /Brepro $objArgs /Fe:..\..\build\$Out " +
      "/link /DEF:$def /IMPLIB:..\..\build\obj\backend\$implib shell32.lib ole32.lib " +
      "/DEBUG:FULL /INCREMENTAL:NO /OPT:REF /OPT:ICF /Brepro /PDBALTPATH:%_PDB% /MAP"
Invoke-CbLink -WorkDir $here -Command $cl -Objects $objs -Output (Join-Path $outDir $Out) -Log (Join-Path $outDir "link.log") `
    -Remove @((Join-Path $outDir ($Out -replace '\.dll$', '.pdb')))
Write-Host "built $(Join-Path $outDir $Out)"
# Both symbol artifacts must exist so reported crash offsets resolve.
foreach ($sym in @(($Out -replace '\.dll$', '.pdb'), ($Out -replace '\.dll$', '.map'))) {
    $symPath = Join-Path $outDir $sym
    if (-not (Test-Path $symPath)) { throw "expected symbol artifact missing: $symPath" }
    Write-Host ("  symbols: {0,-22} {1,10} bytes" -f $sym, (Get-Item $symPath).Length)
}
if ($Diag) {
    Write-Host "[build] *** DIAGNOSTIC build -- DO NOT DISTRIBUTE (troubleshooting only; writes sh_diag.log + sh_crash.dmp) ***"
} else {
    # Removes a stale diagnostic object from the release object directory.
    Remove-Item (Join-Path $outDir "obj\backend\shield_diag.obj") -ErrorAction SilentlyContinue
}
