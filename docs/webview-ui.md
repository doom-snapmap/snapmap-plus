# WebView2 frontend

`snapmap-plus-ui.dll` hosts the Snapmap+ companion window. Its HTML, CSS and
JavaScript are embedded at build time and rendered by the system WebView2
runtime. The native host owns the window, message bridge and UI thread; engine
operations use the interface in `src/common/snapmap_plus_iface.h`.

Studio enables the WebView2 DevTools shortcuts only in a diagnostic build with a valid
profile `devtools-port`. Editing and navigation use the normal WebView2 shortcuts.

The Model Workbench's animation selector shows the selected model's animWeb state paths.
The copy icon beside the animation selector copies the selected state, or the clip alias or filename stem when no state
names it. Multiple states can play the same clip.

## Source layout

| File | Responsibility |
|---|---|
| `src/ui/webview/snapmap_plus_ui_webview.cpp` | Window, WebView2 startup, message bridge, file operations and polling. |
| `src/ui/webview/mockup.html` | Layout, controls, entity and timeline editors, Asset Workbench shell, Settings modal and player-facing messages. |
| `src/ui/webview/timeline_canvas.js` | The Timelines node canvas: graph model over the open timeline, snap grid, chronological Auto-Layout, wiring, exact time shifts, undo and the canvas view. Node-testable; `tests/timeline_canvas_test.js`. |
| `src/ui/webview/typed_inspector.js` | Shared typed property inspector for custom logic node fields (`bool`, `int`, `float`, `string`, `enum`, `vec3`, `color`, `decl`) and the Settings modal's Editor, Map and Mods sections. Node-testable; `tests/typed_inspector_test.js`. |
| `src/ui/webview/assets_workbench.js` | The Asset Workbench stage registry and controller: `registerStage`, stage choice by type and priority, mount and unmount, `assetRequest` replies and messages routed to the mounted stage, and the built-in declaration stage. Node-testable; `tests/asset_browser_test.js`. |
| `src/ui/webview/asset_stage_*.js` | One file per Workbench stage (material, model, audio, fx, env, media, gameplay), each registering its own stage with `assetsWorkbench`. |
| `src/ui/webview/page_keys.js` | Keyboard ownership, the dialog stack (Escape, Tab kept inside, focus restored), menu and tab-strip arrow keys. No page state; `tests/page_keys_test.js`. |
| `src/ui/webview/tree_drag.js` | Dragging rows of the Prefabs and Timelines trees with pointer events: travel threshold, ghost, drop target (a folder, the root list, or nowhere), edge scrolling and cancel. No page state; `tests/tree_drag_test.js`. |
| `src/ui/webview/preview_standin.js` | The browser preview's stand-in host: a fake `window.chrome.webview` answering the page with sample data. Loaded only by a page opened from disk; `embed-page.ps1` leaves it out of the DLL. |
| `src/ui/webview/studio.css` | Shared layout, controls and light/dark themes. |
| `src/ui/webview/decl_language.js` | Declaration tokens, parsing, schema checks, highlighting and completion; each instance owns its schema cache. |
| `src/ui/webview/prefab_viewport.js` | Prefab rendering, mesh transport, framing and orbit controls. |
| `src/ui/webview/prefab_transform.js` | Sparse saved transforms and inherited scale composition. |
| `src/ui/webview/publishing_key.js` | Settings' publishing key (**Workshop & Publishing**): its status, the backup and restore dialogs and the backup offer after the first publish; the passphrase is never kept. Node-testable. |
| `src/ui/webview/mods_message.h` | The host's route of a page's mods action by name to the backend's action number, and back. `tests/publishing_key_dispatch_test.cpp`. |
| `src/ui/webview/mods_tab.js` | The Mods tab: payload model, the list (Your mods and Workshop mods), the selected mod's details with its In this map block, the one rule for a mod and the open map (`mapState`), the map modal and its confirmations, and the action messages. |
| `src/ui/webview/prefab_budget.js` | What a prefab adds to the editor's limits: block sums, the five HUD meter ratios, the reached rule, the meter colour levels and a bounded memo. No DOM. |
| `src/ui/webview/prefab_host.h` | The host's Prefabs tab decisions: Create's precheck, a prefab's kind by its file's `~type`, and the live usage gate. Pure; `tests/prefab_host_test.cpp`. |
| `src/ui/sh_entity_desc.h`, `src/ui/sh_event_docs.h` | Compiled entity and Timeline descriptions. The generators remove research notes and name-only entries before these tables are built. |
| `src/ui/webview/report_scrub.h` | Crash-report attachments: the account, profile-folder and machine names scrubbed as UTF-8, ANSI, UTF-16LE and short-path text; whole-line log tails; the logs trimmed oldest-first to fit the relay's 64 KB cap. `tests/report_scrub_test.c`. |
| `src/ui/webview/game_identity.h` | The game identity (`--game=`) and the backend's release (`--version=`) from the startup arguments. `tests/game_identity_arg_test.cpp`. |
| `src/ui/webview/folder_watch.h` | The debounce behind the prefabs folder watcher. `tests/folder_watch_test.c`. |
| `src/ui/webview/webview_profile.h` | The WebView2 profile folder under `cache\`. |
| `src/ui/webview/rawmap_picker.h` | The file dialogs' types and the folder each opens in (its key in `config.json`, its default). Pure; `tests/rawmap_picker_test.cpp`. |
| `src/ui/webview/schema_slice.js` | Declaration schema slicing for the property editor. |
| `src/ui/webview/config_message.{h,cpp}` | Bounded extraction of configuration messages. |
| `src/ui/webview/webview_json.{h,cpp}` | Text encoding, JSON escaping and field access for WebView messages. |
| `src/ui/webview/crash_pending.h` | Pending-report ordering and complete filename-inventory change detection. |
| `src/ui/webview/theme_bootstrap.{h,cpp}` | Saved-theme validation and initial document styling. |
| `src/ui/webview/LUCIDE_LICENSE.md` | License for embedded Lucide icons. |
| `src/ui/build.ps1` | SDK retrieval (the WebView2 package is pinned by version and SHA-256), embedded assets and frontend compilation. |
| `src/ui/embed-page.ps1` | Assemble the page's local assets into the embedded page, refusing missing or duplicate assets, and leave the preview stand-in out. |
| `src/ui/snapmap-plus-ui.def` | The DLL's one export, `sh_ui_init` at ordinal 10. |

## Build and preview

From the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File package.ps1
installer\snapmap-plus.exe install --local dist
```

Close DOOM before installing. Build both DLLs together to keep their interface
layouts matched. The frontend statically links the WebView2 loader; the runtime
is installed separately. Logs go to
`<DOOM>\snapmap-plus\logs\snapmap-plus-ui.log`.

Open `src/ui/webview/mockup.html` in a browser for sample-data preview. Its
`preview_standin.js` installs a stand-in `window.chrome.webview` that answers the
page with sample data and keeps the theme in browser storage; the page itself is
unchanged and never calls the engine there. The DLL's page has no stand-in and no
browser storage: settings go through the backend configuration service. See [contributing](contributing.md) for
the build and test requirements.

Normal builds read committed assets and write only build outputs. To refresh the
organization avatar deliberately, run `tools/update-avatar.ps1` and review the
change to `mockup.html`; `-ImagePath <png-or-jpeg>` uses a local image without a
download. Declaration-language tests run directly against the module, and
`tests/ui_assets_test.js` checks embedding and avatar updates without networking.

### Entity declaration assistance

The declaration checker and completion menu share the reflected class hierarchy,
the editor's serialization rules and the Properties tab's registered schema.
It unwraps reflected `idList` fields against the entity's `inherit` chain to flag
unpopulated list slots and orphaned items, checks all shipped `idDeclRenderParm`
names and `Vec4` values, warns on non-editable runtime flags, and validates
`bindParent` entity IDs against the open map and joint or tag names against the
resolved `.md6` skeleton. Fixable diagnostics offer a one-click **Fix** button in
the Problems bar, and **Check Map** in the Entities tab scans every placed entity
before Play. The Description tab covers all 893 `idEntity` classes and 3,556
`entityDef` inherits.
Door properties illustrate why those rules matter. SnapMap also writes
`interaction.initalState` on caps. This graph path uses the game's spelling
and is distinct from the `props.initialState` enum. The native save path still
validates class and inherit compatibility.

Ctrl+Space requests completions at the caret. For typed asset references the
page can request the matching Assets catalog. Missing catalog entries are
allowed because a mod can supply additional paths. Enter and Tab accept a
suggestion, Escape dismisses it, and F8 or Shift+F8 moves between problems.

## Engine interface

The header defines the complete ABI. These are the main entry points:

| Feature | Interface |
|---|---|
| Entity list and state | Count, validity, classname, inherit, display name and serialization slots. |
| Selection | `get_selection`, `add_to_selection`, and `clear_selection`. |
| Camera position | `get_editor_vec3` and `set_editor_vec3`. Position lock reapplies saved coordinates, and **Copy Vec3** in the statusbar copies `{ x, y, z }` coordinates for multi-axis paste across vector inputs. |
| Create prefab | `serialize_selection`; the engine's copy check (PrefabPopulate) requires the hovered entity to be one of the selected ones. In one `run_on_main` call the host reads `get_selection` and `hovered_id` (`prefab_host.h`), serializes and reads the grab-frame verdict, then writes the file on its own thread. It answers `createPrefabResult` 0 nothing selected, 2 nothing hovered, 4 the hovered entity is not selected, 5 the copy check refused for its other causes (a wired or referenced entity left out, or one the editor does not copy; the backend logs its status), 6 the file was not written whole (the partial file is removed), 7 the game did not run the request in time, -1 the name is one Windows cannot hold. |
| Load / Place | `apply_edit`, kind 2: stage the prefab and request the native paste action. The game thread decides on its next frame whether the paste was queued or the prefab only staged, and why (`prefab_watch`'s `place_seq`, `place_result`, `place_reason`); the host waits up to 2.5 s for that and posts `loadPrefabResult` with `placed`. |
| Prefabs tab watch | `prefab_watch`: the modules selected in Blueprint, whether a Load / Place is held in the 3D view (`SH_PREFAB_HELD_OBJECTS` while EntityMode `+0x1AC` reads 4 after a queued paste, `SH_PREFAB_HELD_MODULES` from a module placement's install to Space or Esc) and the last paste decision. Guarded reads from the host's thread, nothing waits for the game. |
| Timeline Save | `apply_sync`, kind 0, with the target entity ID. |
| Mods tab | The `mods` slot builds LIST_VIEW on the worker, with one game-thread callback to capture the open map. PREPARE_MAP reads installed metadata before a map decision. RUN handles the action, using the same callback for native edits and publishing a prepared index. FETCH returns the result, ROOT returns the store folder and STORE reports a store write. The host's Open dialog accepts mod ZIPs and a mod folder's `mod.json`, which stands for its folder (`rawmap_picker.h` `kModInstall`, `install_target`). See [Mods tab](#mods-tab). |
| Prefab limits | `budget`: TABLE copies the budget table the backend built after the last palette build, USAGE the map's limits, usage and reached byte from the last editor frame. |
| Persistent settings | `config_get_json` and `config_set_json`. |
| Prefab geometry | `request_prefab_mesh`, `get_prefab_mesh`, and `resolve_prefab_defaults`. `resolve_prefab_defaults` also reports a palette-row model (`SH_PREFAB_DEFAULT_EDITOR`) and, given six floats, that row's `renderInfo.size` (`SH_PREFAB_DEFAULT_SIZE`); see [Prefabs 3D preview](#prefabs-3d-preview). |
| File menu rawmap I/O | `rawmap_status`, `rawmap_configure` and `rawmap_load_now`. The picker is host-side and touches no engine state; its file types come from `rawmap_picker.h` (Load lists `.json` and `.zip`; Save As puts `.zip` first when the status's `mapMods` is above zero, read on the UI thread before the picker thread starts). Load Rawmap opens the picked file in the editor at once, after the page's confirm; nothing is kept for a later map. Save destination path and Reset to Default live in **Settings > Rawmaps**. A file `rawmap_configure` refuses (a prefab's export, an earlier release's `.zip`) is logged by the backend (`RAWMAP: load of <path> refused: <reason>`), printed to the console on the next game tick ("The rawmap was not loaded: <reason>.") and logged by the host (`rawmap load: refused`), besides the page's error toast with the backend's reason (the host marks a refusal with `error` on `rawmapStatus`). The status's `lastZip` fields name the export the last save wrote, and the path readout says to share it. |
| File dialog folders | Every dialog opens in the last folder the player used for its kind, kept in `config.json`: `dialogs.rawmap_load`, `dialogs.rawmap_save`, `dialogs.prefab_export`, `dialogs.prefab_import`, `dialogs.asset_export` (UI read and write, `""` until first used). Without a kept folder, or when it no longer exists, the prefab and asset export dialogs open in Downloads (`SHGetKnownFolderPath(FOLDERID_Downloads)`) and the rawmap dialogs in the rawmaps folder, `%LOCALAPPDATA%\snapmap-plus\rawmaps`. The host reads the folder on the UI thread before the dialog's thread starts and keeps the picked file's folder when the dialog returns. |
| Map menu navigation | `navmesh_view` reports whether the preview is out of date and, when asked (**Map > Bake Navmesh**), requests an update on the game's next frame. **Map > Installed Mods** opens the map mods modal (`#modsMapModal`). |
| Engine edits | `run_on_main`. Selection, delete, Entity State save, camera writes, Create Prefab's serialize and the entity serialize behind opening a timeline and resolving an event's target run on the game's thread; the window waits up to one second for the game to start the call, then drops it and logs it. |
| Health, diagnostics & text | `features_off`, `preview_failure`, `sound_refusal`, and `free_text` (releases process-heap strings returned by backend slots). |
| Settings modal | `settings`: lists and commits built-in and mod-declared editor and map settings rendered by `typed_inspector.js` inside `#settingsModal` (**Editor**, **Map**, **Mods**, **Workshop & Publishing**, **Rawmaps**; each with a Lucide icon in the nav, arrows move between them). The filter searches every section's row titles, descriptions and `data-keywords`, and hides a group, card or section with no match. |
| Asset Workbench & Export | `assets` and `sound_params`: dispatches read-only declaration/stage inspection (`declText`, `inspect`, `stages`) and single-asset or folder-batch export (`SH_ASSETS_EXPORT`, `SH_ASSETS_EXPORT_FOLDER`) on a worker thread, plus live in-game volume/pitch preview parameters. |
| Install check | At load the window compares the backend's interface-table size with its own and, when the backend passes `--version=`, its release with its own compiled-in `SNAPMAP_PLUS_VERSION` (`dev` for a local build). A mismatch shows one notice, "Reinstall Snapmap+", and the window calls nothing else. |

Prefab files use the path returned by `resolve_prefab_path` (UTF-8); every file call
on it is the wide Windows one. Names are refused when Windows cannot hold them
(`prefab_host.h`: reserved characters, a trailing dot or space, device names such as
CON). Rename, delete and folder operations are native filesystem work, and a failure carries its `reason`
(`exists`, `inUse`, `missing`, `notEmpty`) so the page can say what to do. Feedback and
crash submission use a short-lived HTTPS worker in the host and the
[feedback pipeline](feedback.md).

## Asset explorer

The model inspector's Surface & Material section uses the texture reply's
`pages` metadata to explain map UVs and surface patches. A failed preview
also shows a short check for the author. Hover the affected material for
the individual reason, when available.

The Assets tab and the entity's Apply asset dialog each own a workspace.
Their open folders, filters, keyboard cursor and selected asset are independent.
The asset tree shows its focus outline during keyboard navigation and clears it on pointer clicks.
Throughout Studio, nested rows keep their icons and labels indented while hover and selection
extend to the left edge of the list.
The shared splitter saves a width fraction to `assets.tab_split` or
`assets.modal_split` on a completed drag or keyboard resize. Double-click restores 40%.

The dialog has an explorer and inspector. In the Assets tab the selection, source,
Favorite, Copy and Export stay in the header even when the inspector is closed.
The stage owns its view controls and, for time-based assets, a single playback bar.
The inspector contains properties, related assets and settings for placing or
applying the selection. Its footer holds map actions when available. The drawer
is 220 to 640 pixels wide, initially 300. Double-click the splitter to restore the
default. Studio saves the width and visibility in `assets.inspector_width` and
`assets.inspector_open`. `assets_workbench.js` picks the highest-priority
stage for the selected asset from the 7 registered Workbench stages (`material` for materials, images and
decal atlases with 2D/3D PBR channel inspection; `model` for 3D models, modules, brush models, clip models,
animations, skins and skeletons with clip playback and Try Material/VT; `audio` for sounds with waveform,
audition and in-game volume/pitch; `fx` for FX, particles, ribbons, flares and electric bolts; `env` for
environments and lights; `media` for icons, fonts, SWF/Flash and Bink videos; and `gameplay` for gameplay
and logic declarations), falling back to the built-in `decl` stage (syntax-highlighted declaration text, or
the first 256 bytes in hex for a binary row). Per-stage preferences persist in `assets.stage_prefs`.

Gameplay declarations open on searchable source with key values in the inspector.
Overview moves those values next to the source. Copy mod override is in the header
Copy menu. Editor definitions expose property names alongside their copyable IDs.
Include mods requests the editor's active property sheets. Translated labels come
from an owned copy of the language dictionary published after sorting. Archive
workers never access the live dictionary.

Each new material opens in Lit view. You can isolate individual maps without
carrying an empty mask over to the next selection. Materials driven by a
movie use the video viewer. The model stage resolves merged MD6 surfaces
from their per-vertex material ranges before sampling the virtual atlas.

FX previews combine the visual layers of the chosen trigger. Conditional
variants such as Quad Damage are separate choices. A single sound cue opens
the waveform player. Timeline shows timed actions including nonvisual events. Drag to orbit, Shift-drag to pan
and use the wheel to zoom. For standalone ribbons choose an emitter path or draw
one. These previews use decoded textures and parameters with simulated emitters.
They approximate owner transforms, scene lighting, distortion and shader behavior.
The model stage uses leg controls where available. In place removes movement of
the driving joint on a rigid part and horizontal root travel on an articulated rig.

Static Flash frames have no transport. A single-frame root with animated children
has a play control on the preview. Multi-frame roots have a scrubber. Flash scripts
do not run. The Bink viewer plays muted, requests frames according to the source
clock and skips late frames. The worker keeps one decoder open during playback,
advances adjacent frames sequentially, and releases it on pause, tab change or
selection change. Scrubbing still supports random access.

Single-asset and folder-batch export run through `asset_export.c` on the `assets` slot (raw archive
bytes, PNG, channel sets, glTF 2.0 `.glb`, `.obj` + `.mtl`, full-length `.wav`, and UTF-8 `.decl`) and
remember their destination in `dialogs.asset_export`. GLB and OBJ render meshes use counterclockwise
front faces, so the exterior is visible with backface culling enabled in Blender. A GLB embeds
the available base-color, tangent normal and metallic-roughness textures when the complete
file fits the format's 32-bit length field. OBJ writes an MTL with separate PNG maps
in a `textures/` folder. For larger GLB exports, Studio saves the images in a sibling
`textures-...` folder and links them from the GLB. Keep that folder beside the model
when moving or sharing the export.
After the destination is chosen, the Workbench shows export progress. Model exports count
materials as they are processed. Folder exports count assets, with material counts for the
current model. The bar switches to an activity indicator for stages with no known total.
Requests use
`assetRequest {id, op, assetKind, name, stage, action, args}`; the host answers
`assetResult {id, op, ok, data | error}`. The preview worker replaces the oldest of
16 waiting requests on overflow. The kind carries 0x100 or 0x200 to read the SnapMap or the Campaign row.

The expanded 3D viewer uses the Studio dialog stack. `asset_explorer.js` moves the
existing canvas into the dialog and restores its anchor and focus on exit. Only
campaign world models offer Fly and extraction. The ordinary Orbit controls stay
with the model stage. Mouse capture, the pinned selection and the camera mode
are independent. Loss of focus releases movement and pointer capture.

`explore` and `exploreOutput` use a separate serial worker. `asset_explorer_stream.js`
coalesces camera changes, requests visible batches and releases stale GPU objects.
Orbit and Fly request every visible spatial leaf. They also prefetch outside
the viewport. Distance, field of view and viewport height choose among four
detail levels. Near, selected, repaired and partially hidden leaves retain
their source triangles. The three reductions simplify short edges. The most
distant overview also quantizes subpixel geometry on a shared grid. Each
leaf retains a representative face. The stream evicts offscreen buffers first
when the cache exceeds 96 MiB. Once coverage is complete the renderer skips
the coarse startup mesh. Draw order follows source IDs so distance changes
cannot swap coplanar layers. The depth range tracks the orbit distance and
world radius, with separate near planes for Fly and Isolate.

**Explore** or **Expand** appears in the inline model toolbar. In a world,
**Explore** starts in whole-level Orbit and **Tab** switches between Fly and
Orbit. **Home** resets the current mode. **F** or a double-click dives from
Orbit. **Shift** speeds movement and panning. An unmodified click replaces the
selection, releases flight and opens the Inspect overlay; while flight is
released, world hover highlighting pauses and hovering the 3D viewport frames it
in the accent color to indicate that clicking resumes flight while keeping
Inspect open so live selection stats update in place. Shift-click or Ctrl-click
toggles and Alt-click subtracts without releasing flight or changing Inspect
visibility. **X** toggles Inspect without resizing the canvas, and **Esc**
releases active flight before closing Inspect. **I** isolates, **H** hides and
**U** or **Shift+H** restores. The output split button sits in the sticky footer
of Inspect.

The hover controller coalesces motion to one outstanding request. Native
preview snapshots retain at most three face masks in the current world.
The renderer distinguishes the uploaded preview from the last one it drew.
Selection references the drawn ID and revision. A new ray can reject that
selection but cannot regroup it. The current neighborhood caches shared-edge
connections in source space. The same highlight supports replacement,
addition, subtraction and toggling. The click modifier changes only the operation.
Switching between automatic grouping, connected parts and individual
triangles clears the preview. The worker never filters a pick by distance
from the camera or an earlier selection.

When building adjacency, coincident triangles with the same material, corner
positions and winding contribute one set of edges. Their vertex IDs can
differ and the starting corner can rotate. The pick retains every original
source triangle, including its UVs and other per-vertex data.
Exact matches take precedence. A second pass pairs only open edges with one
reciprocal, oppositely directed match at both endpoints within 1/512 game
unit per axis. The match never moves vertices or changes UVs. Ambiguous
joins, back-to-back sheets and model-to-world contacts remain separate.
The renderer depth-tests the hover tint once per coincident surface.

Automatic grouping grows its search buffers on demand and can cross
material seams on props. Before joining finishes, the worker records
which connected regions have every boundary edge paired with one larger
surrounding region. Compact props retain their original grouping, including
right-angle folds. The picker also preserves large placed models such as trees.

On broad sculpted surfaces, the serial worker follows shared edges
across draws, then compares valleys around a formation with the curvature
on both sides. A closed shell stays together. The last two complete partitions
are cached in memory and invalidated when visibility changes or the world closes.
Isolate and manual refinement stay independent of this cache. A cancelled
walk never publishes partial results.

For flat-shaded terrain the worker checks for bends in independent
directions. Closed convex bands can follow the axial folds around a prism
or a tapered collar. Brackets and Alt+wheel change the cut in the merge
tree along the aimed face's branch. **0** resets it. The preview token
includes this setting. **1**, **2** and **3** choose Object, Surface and
Triangle. Undo and redo work during flight.

For framed structures the worker follows smooth faces across a finish change.
Unit normals must have a dot product above 0.97 across finishes or 0.90 within
one finish. A proven frame can claim an entire panel within its bounds when
more than half its perimeter touches that frame and no other frame competes.
The worker verifies the contributing regions independently. Dense or incomplete
queries can fall back to the finish under the cursor.

Automatic picking can
reconnect an isolated face to a longer collinear edge in the same draw and
finish. A disputed edge with coincident endpoints needs shared source indices.
The optional pass has a linear comparison limit and applies no partial result
when exhausted. Surface keeps the original connected finish across folds.
An incomplete material search produces no highlight or edit.
When the target exactly matches the selection, the renderer changes its
tint directly. Hovering one piece of a larger selection includes only its
supported repairs. A ray on a generated triangle resolves to its source
object. Individual triangle edits continue to use original faces.
Orbit delays a plain surface click so a second click can enter flight.
An explicit toggle or removal commits immediately.

Clicking or editing a selection computes repairs once on the asset worker.
The level, Isolate and output share the result. Picking and undo use source
IDs. Only two unambiguous open edges on the same connected, textured bend
qualify. The worker checks curvature, UV continuity, winding and the original
world, including faces omitted from the selection. The new triangles reuse
the original corners. A missing strip or half strip up to about 3 mm wide
can also have small holes at its ends. The worker follows closed borders
of up to eight edges there and checks the triangulation against the original
texture coordinates. The worker leaves broad closed rims alone and accepts
each connected patch only if it reduces the number of open edges without
introducing a winding conflict or a third face along an edge.
No vertices move. Repair scratch space grows with the selection.
The worker keeps the original mesh if the checks exceed their
work limit or require more than 256 new triangles.

The destination picker opens on demand. It remembers the chosen local mod
by identity during the Studio session. Creating a mod is deferred until
output. A failed editor pickup after saving keeps the new mod identity for
retry. Repeated placement can reuse the indexed asset without a library scan.

The shared-buffer handler dispatches by message kind and releases the buffer in
`finally`. Never keep typed views into a delivered buffer after the callback.
Use the small descriptors to retain draw ranges. The same bounded batches have a
base64 fallback for older WebView2 hosts. Stage unmount closes the session while
the workbench still accepts requests.

Opening a category requests its catalog. Materials also requests atlas-only names, and
Sounds requests the soundbank map. Replies and folder indexes are shared across mounts.
At startup, `configGet` reads `assets.pins` for both mounts. Even an empty array makes
Favorites ready. Toggling a star sends the array through `configSet`.
Opening Favorites can request its members' catalogs to identify Campaign-only entries.
The permanent Favorites folder precedes the 21 top-level categories; Editor defs, Entity defs,
Weapons, Projectiles, Perks and the other 19 gameplay catalogs (24 total) sit in the **Gameplay & Logic**
folder after them (45 categories in all). The folder opens by itself while a search or Matches selection narrows its
contents, until it is folded by hand. Lights also requests the lightatlas-only names and Models
the particle meshes; both stay browsable and copyable with nothing to apply or place. The star beside an asset
and the Favorite action in the header update both views when the pin list changes.

**Matches selection** starts off in the tab and turns on each time the Apply asset
dialog opens for an entity. It uses the same carrier and class rules as Apply.
The tree, Favorites, and search results also respect the source and cross-platform
filters. With no single loaded entity the tab hides the switch and the picker disables it. A new or cleared
selection updates the tree, target name and actions in both views.

Search starts with open categories, or with resident catalogs when all categories are closed.
The global result limit is 400. The tree is windowed: only the rows near the scroll position are in the page, so a folder of any size scrolls as one list.
The tree keeps the real asset type and path on each visible leaf, including soundbank entries and
Favorites. The inspector uses that pair for the image preview and dimensions, sound
audition and bank, or geometry and collision details. **Apply to selection** names
the target and explains any class restriction. **Place in map** lists the available
entity variants and becomes the primary action when Apply is unavailable.
Placement prepares the content used by the new entity before the model appears
at the cursor. If a required mod or stock resource cannot be prepared, the editor
reports the failed placement. A variant
that needs saying what it makes carries one muted line under its title in the
**Create as** list (`AB_NEW` `why`: a material's Blocking volume and Projected decal).
Projected decal and Apply to a selected decal stamp use the same material check. The cooked
material must declare a decal diffuse, bump, or specular map. Folder names and preview dimensions
do not determine eligibility. Both actions write the stamp's `edit.material`.
An inspector list that opens is scrolled whole into the pane's view (`abOpenCombo`),
so the last control's options are never cut off at the pane's edge.
Material placement shares the inspector's Custom Material or Virtual Mapping
choice, tiling and bloom settings. **Custom Material** on a blocking volume
pairs a material from the hotspots directory with
`industrial/metal_panels_darkgrey.hotspot` for native panel layout on resize.
**Use hotspot tiling** opts another panel atlas into the same layout. Switching
a procedural volume to an ordinary material or Virtual Mapping restores the
stock box. Other models keep their geometry.

**Center on cursor** appears for models and brush models whose pivot falls
outside the sphere enclosing their vertex bounds (centered on the box, radius
half its diagonal). The host supplies those bounds in `modelPlacementInfoResult`.
Place subtracts the local bounds center from the prefab translation before
the editor applies the camera transform. Turn centering off to align several
pieces around their original shared pivot. In both modes SnapMap needs the
entity pivot inside a room to accept the placement.

In the Sound Workbench, the clock, waveform ruler, hover time and Length use
playback seconds. Seeking uses the original recording's samples. Preview volume
and speed stay in the workbench. Stock speakers take the sound event alone.
At an adjusted speed, **Copy Lua snippet** also shows the equivalent
`audio.play_wav` pitch multiplier for a WAV supplied by a mod.

Entity State reserves the four `sh_*` logic fields and the contents of
`sh_props` for custom logic nodes on `idSnapMapLogic_Relay`. An explicit class
takes precedence over hints in a standalone declaration. For `custom/player_hud`,
the inspector shows independent theme, crosshair and font pickers and an
**Apply On Spawn** checkbox. Missing catalog keys remain visible as unavailable
so editing another field preserves the saved choice.

Entity defs set the Entity State **Inherit**
field through its ordinary save path. **Copy & reference** holds the path and
copy buttons, guidance for reference assets, and the Editor defs property ID lookup.

## Page and host messages added for the tab trees

| Direction | Message | Meaning |
|---|---|---|
| host to page | `editorMode {entityMode, blueprint, modules}` | The editor state, posted on change: module prefabs place only in Blueprint, object prefabs and new timelines in Object mode. `modules` is the number of modules selected in Blueprint (0 outside it, -1 when the backend cannot say); with `selCount {count}`, the selected entities, it gates Create (below). |
| host to page | `createPrefabResult {result, name}` | 1 saved; 0 nothing selected; 2 nothing hovered; 3 no usable grab frame; 4 the hovered entity is not selected ("The cursor is over an entity that is not selected -- hover one of the selected entities in the 3D view, then try again"); 5 the copy check refused the selection; 6 not written whole; 7 the game did not answer; -1 the name was refused. A corrected grab frame is logged, not shown. |
| page to host | `movePrefabs {names, fromFolders, toFolder}` / `deletePrefabs {names, folders}` | A multi-selection move (a drop or **Move to folder...**) or delete, one tick, one `movePrefabsResult` / `deletePrefabsResult`, one list refresh. A move takes any prefab, including one an earlier release saved, and carries the `<name>.meta.json` beside it (`sh_prefab_host::move_with_sidecar`); a destination that already holds a prefab or a details file of that name answers `exists`. |
| page to host | `flyTo {eid}` | Apply kind 4: the EditorFrame detour switches to Object mode and aims the camera at the entity; `flyToResult` confirms the queue only. |
| page to host | `createModulePrefab {name}` | Save the modules selected in Blueprint, with their entities, as a module prefab (`~type` `idSnapMap`); `createModulePrefabResult` carries the view of the summary the backend wrote into the file's block. `loadPrefab` routes by the file's `~type` and answers with `prefabKind`. A refused save carries the backend's `message`, and so does a module placement's `loadPrefabResult`; the page shows that message when it is a whole sentence (it tells apart, for example, a prefab over the editor's limits that was put back from one left as an undo step to undo with Ctrl+Z) and otherwise its own sentence for the result (`pfModulePlaceToast`, `pfModuleCreateToast`). |
| page to host | `budgetTable` | Ask once for the budget table; the host answers `budgetTable {data}` (null until an editor has been entered) and re-sends it from its 330 ms poll whenever the table generation changes, that is after a palette rebuild. |
| page to host | `budgetUsage` | The map's current `{limits, usage, reached}` as `budgetUsage {data, held}`; asked when the Prefabs tab opens and on each prefab selection. Once asked, the host posts it again from its 330 ms poll whenever the usage text or the held prefab changed (`prefab_host.h`'s gate), never an unchanged value. `held` is `{name, folder, kind}` of the prefab held in the 3D view after Load / Place, or null. |
| host to page | `loadPrefabResult {result, name, placed, reason}` | For an object prefab, posted once the game thread has decided: `placed` is `queued` ("<name>" is in hand: position it and press Space, or Esc to cancel), `staged` ("<name>" is staged but not in hand because <reason>: press Ctrl+V in the 3D view to place it; for a hovered entity, move the cursor off it first) or `unknown` (no decision within 2.5 s). Module prefabs and the mod outcomes below keep their own fields. |
| host to page | `prefabDetail {..., folder, sig}` | The selected prefab now also carries its folder and a `size:mtime` content signature, and a module prefab carries its scene, so the Limits section can count its entities. |
| page to host | `setDisplayNames {eids, names}` | Batch display-name writes through the `set_displayname` slot; the Timelines tree uses them for folder moves and renames. |
| host to page | `prefabs {..., mods}` / `prefabDetail {..., modsStatus}` | The mods each prefab's block records, keyed like `meta`, as escaped `MODS_STATUS` JSON (`{count, missing, mods: [{id, salt, build, size, installed, state, cause}]}`, `id` is the display name and `installed` indicates whether the required content is available); see [Prefabs and their mods](#prefabs-and-their-mods). |
| host to page | `loadPrefabResult {result: 3 \| -7, message}` | 3 means local content is being prepared. -7 means placement was refused. The backend supplies the reason when available. |
| page to host | `exportPrefab {name, folder}` / `importPrefab` | Open the Windows Save dialog for a prefab's ZIP, or the Open dialog for a ZIP or an extracted export's `.json`; the host answers `prefabFileResult {op, ok, message, name?, cancelled?}` and refreshes the list after an import. |

## Prefabs 3D preview

`prefab_viewport.js` gives each entity a role from its class and inherit, and
each role its own drawing:

| Role | Drawn as |
|---|---|
| Prop, pickup, interactable | Its model, neutral grey (amber for interactables). A pickup spawner draws the pickup its `spawnerEntityPair.entityStatic` names. |
| Demon (`idPlaceableSnapAIEncounter`, `ai/` inherits) | The md6 its palette row draws in the editor, red, in the bind pose. |
| Player start (`ComboStart`, `player/` inherits) | The same rule; pink. |
| Blocking Box, trigger | Their shell models or a box of their saved or default size (triggers translucent with an outline; AI Navigation boxes green). |
| Logic, listener, action, filter, light, speaker | The editor's hexagon, circle and diamond glyphs. |
| Decal | A flat translucent slab of the stamp size; no texture. |

The model comes from the backend, keyed by the entity's inherit: the entityDef's
`renderModelInfo` model when it is an `.lwo`, `.bmodel` or `.md6`, otherwise the
`renderInfo.renderModelName` of the palette row that owns the inherit, read live
at the last palette build with the installed snapEditorEntityDef text as the
fallback. That row's `renderInfo.size` sizes the box a demon or player start
falls back to. The page holds no model table of its own.

The backend reads geometry from the installed resource containers on its preview
worker. An `.md6` is an md6Def whose `mesh` names a cooked `.md6mesh`; the
decoder takes every surface's bind-pose positions, normals and indices, leaves
out the surfaces the md6Def lists in its `Gore` and `Melee_Highlight` mesh kits,
and draws no attachment (the player start's shotgun). A model above 65,536
triangles is vertex-clustered down to that bound, which keeps a blob near 1 MB
(the player start: 92,238 triangles without its kits, clustered to 62,086, 1.09 MB;
the imp: 16,328 triangles, 0.35 MB).
The blob format is unchanged. The page draws at most 400,000 entity triangles
a frame and keeps 40 MB of meshes, evicting the least recently used mesh nothing
in the scene uses.

The status line reads `N models unavailable` when an entity that should have a
model is drawn as a box because its model resolved to nothing or could not be
decoded or delivered; Blocking Boxes, triggers, glyphs and decals never count.
Models skipped by the triangle budget are reported separately.

A module prefab uses the same viewport. Each module is drawn from the merged
model the Blueprint palette shows for it, `maps/modules/palettes/mega_blessed/`
plus the module's path with `.bmodel` for `.decl`
(`prefabTransform.modulePaletteModel`; all 232 stock modules have one). It is
placed at its saved `origin`, turned by its `orientation` code, the eight codes
of `backend/module_orientation.h` (`prefabTransform.moduleFrame`). An entity in an
instance's `instanceEntities` group is stored in that module's space and is
placed through it (`placeInModule`), while the global group is not moved. A Grid
Room or a mod module's stand-in asks for the same name, and the backend derives
it from the stock room through `sh_grid_asset_open`
(`sh_prefabpreview_set_module_source`). The palette models run from 32 to 1.2
million triangles, up to 56 MB inflated. The worker clusters one above 40,000
triangles while reading it: it keeps a lattice of cells split into floor,
ceiling and wall normals, needs a few MB of tables and never holds the full
mesh. Over the stock set this takes 17 ms on average and 74 ms at most, and the
largest blob is 1.1 MB. The worker keeps the last 16 MB of module blobs, so a
module drawn again is not read again. The page asks for at most three module
models at a time, in instance order, and draws them under their own budget of
1,200,000 triangles. A module whose model is missing, not yet loaded or over
that budget stands in as the box the prefab's summary saved for it (a 512 x 512
x 256 box on its origin without one). The status then reads `N modules drawn as
bounds`, followed by the environment and any dropped links. Module walls are
see-through by default, drawn over the opaque entities, so the entities and
doorways inside read. The wall toggle beside the legend key (`pcShellBtn`,
pressed for solid) draws them opaque.

The preview carries no orbit hints; dragging orbits, the wheel zooms and a
double-click frames the prefab. Its top-left row holds the "Module prefab"
pill (module prefabs only) and the status in one flex row, so an object
prefab's status starts at the corner. A key button at the bottom left opens the
legend of entity colours upwards (`pfLegendSetOpen` and `pfLegendAction` in the
page, marked for test extraction). It is collapsed by default and stays open
across prefab selections until the button, Escape with the focus on it,
or a press elsewhere in the preview closes it. Its Modules row, the pill and the
wall toggle show for a module prefab only (`pfPreviewChrome`). The open list stays inside the preview (the control is at
most the preview's height less 12px, the list scrolls past that), and at the
smallest preview height, 130px when the window is at most 520px tall, the
status row is hidden while the list is open (`pc-legend-open` on the preview),
because two columns of four reach it there.

A prefab's kind is its file's top-level `~type`: `idSnapMap` is a module
prefab, with or without a `snapmap-plus` block, and `idSnapEntityPrefab` an
object prefab. The list (`kinds`), Prefab Details (`prefabKind`, always sent)
and Load / Place decide it the same way; the list reads the type from the last
256 KB of the file with the block left out, and only a file whose tail names no
type falls back to the view's `kind`. A module prefab without a block has no
summary, so its preview corner counts its modules and objects from the scene.

In the list a module prefab's row has the layers icon and an object prefab's
the package (`pfRowIcon`). The `pf-module` row tints the icon and the "Module"
badge with `--pfModule`, or `--pfModuleSel` on a selected row. Each theme
defines both, and they keep at least 4.5:1 on the row's panel, hover and
selection backgrounds. The rows share one geometry: 24px high, the icon at 8px
in a 14px box and the name at 28px.

## Creating a prefab

Create (the list head's plus) and the Create dialog's confirm follow the
editor's live selection (`pfCreateGate`, marked for test extraction): in Object
mode the selected entities (`selCount`), in Blueprint the selected modules
(`editorMode.modules`). With none selected both are disabled with the tooltip
"Select entities first" or "Select modules first", and they enable as soon as a
selection exists; the open dialog follows changes too. A backend that cannot
count modules (-1) leaves the gate to the engine, and the host's precheck and
the engine's own refusals stay the last line of defence.
`tests/prefab_details_test.js` lifts the gate, the Load / Place toast
(`pfPlaceToast`), the kind decision and the held Limits rule from the page and
runs them, with the layout checks for the legend and the Limits table.

## Prefabs Limits section

The prefab card shows, under the preview, what placing the selected prefab adds
to the editor's five HUD meters and what each meter would read afterwards.
`prefab_budget.js` applies the editor's own accounting: a placed entity costs
exactly its palette row's sedef `limits` block, with network 0 when it is
network-static (an explicit `isNetworkStatic` in the saved entity wins over the
row's default), and an entity whose inherit has no palette row costs 1 entity,
1 render model and 1 network. A module costs its own block (floors + 3 walls +
2 (portals + 2) render models and the card's memory KB), its GAME template
entities and palette misses, its VIEW entities (instantiated into the room by
the engine, so a module prefab's scene copy of one is not counted again) and
two 50 KB block bases; templates and scene entities count only when their layer
overlaps the instance's saved `layerMask` OR the snapLayers autoView mask.
The meters are NETWORK = network / limit, OBJECTS = max(entities, memory KB sum
over the KB limit sum), MEMORY = max(render models, lights, world areas,
decals), DEMONS = AI / 64 and DECALS = decals / limit; a result is red when
NETWORK, OBJECTS or MEMORY would reach 1.0 or DEMONS would pass it. The limits
and usage are always read live, never hard-coded.

The editor counts every placed thing on its own, so two instances of one module
cost twice one and nothing is shared between them. `prefabBudget.sum` shares
only the arithmetic: each entity is one palette-row lookup and an in-place add,
its module's filter is read from a per-instance table, and a module's block is
worked out once per decl and saved layer mask. N entities over M modules of U
kinds therefore cost O(N + M + U x parts), and `moduleScene` indexes the groups
by uniqueId in one pass. `tests/prefab_budget_test.js` checks a 96-module,
4,000-entity prefab against a naive scan of every group for every entity. It
times 200 modules with 2,000 entities at about 0.3 ms and 1,024 with 50,000 at
about 6 ms, and checks that four times the input takes under nine times as
long. The result's `parts` splits the block into the modules' share and the
objects', and Details shows that split in each field's tooltip for a module
prefab.

The section is one table: the "Limits" head is the first column head, beside
"This prefab" and "Map after", then a row per meter with a thin bar (the map's
use now faint, this prefab's share solid). `prefabBudget.meterLevel` colours
"Map after" and the bar: below 75% (`WARN_AT`) the info colour, from 75% up to
the limit the warning colour, at 100% (`OVER_AT`) and over the danger colour.
Every meter the editor would report as reached is therefore red; DEMONS at
exactly 64 of 64 is red as well, although the editor's flag waits for the 65th.
The text uses `--infoText`, `--warnText` and `--dangerText`, the accent and
danger colours tuned to at least 4.5:1 on `--panel` in both themes; the bars use
`--accent`, `--warnText` and `--danger`. Tooltips give the raw counts and the
current use. Details lists the twelve summed block fields, muted, in as many
columns as the pane allows. The four columns are `minmax` tracks (54-76px,
24-150px, 58-74px, 58-74px, 12px gaps), so the table fits the narrowest Prefab
Details pane (297px, 282px of content) without a horizontal scrollbar.

"Map after" is live. Every `budgetUsage` the host sends re-renders the rows and
bars, and the host sends one whenever the map's usage changes. The rule while a
prefab is held: the editor's usage already counts a Load / Place that is held in
the 3D view, before Space (the paste instantiates the entities, and a module
placement installs its modules, before the grab; snaphak-re measured the usage
held and after Space identical for object and module prefabs on both
renderers). So while the selected prefab is the held one (`held` names its name
and folder), "Map after" is the live usage itself and the bar's faint current
part grows to it, with no solid share added; "This prefab" still shows the
prefab's own share and a note says it is held. After Space or Esc `held` is
null and the row reads usage plus this prefab again, which after Space is
placing it a second time. Any other prefab, held or not, uses that ordinary
rule (`prefabBudget.meters(add, usage, limits, held)`).

## Prefabs and their mods

A prefab is one file of plain JSON. Its description, tags, a module prefab's summary and the
mods its entities and modules need live in the file's own top-level
`snapmap-plus` block (the member a map carries, at its format; the `snapmapPlus` block earlier versions
wrote is read the same and replaced by the next write), after the engine's members (`backend/prefab_block.h`,
`backend/prefab_mods.c`, see [architecture](architecture.md#prefabs-that-name-mods)).
Create from Selection removes the comments the engine's serializer writes
before each member (`sh_prefab_block_strip_comments`, the backend's function,
which `MODS_RECORD` applies again), writes the file and then asks the backend
to write the block into it (`MODS_RECORD`); a module prefab's save
writes the file with its block. Description and tag edits go through
`META_WRITE`, which rewrites the block in place and keeps its summary and mod
rows; clearing both fields clears them. No sidecar is written. The host never
hands the block to the engine: Load / Place strips it after the mods are
resolved and before the paste or the module merge, and Prefab Details sends
the page the scene without it (`prefabTransform.parseScene` also drops the key,
so the preview and Limits never see it).

The page reads a prefab's details as the view, the flat object
`{desc, tags, ...summary..., mods}` that `META_READ` returns from the block.
A prefab whose file has no block but a `<name>.meta.json` beside it, or a block
in an earlier shape, is refused for placement and export with "This prefab was
saved by an earlier Snapmap+; run the Snapmap+ installer to update it."; the host sets `earlier: true` on `prefabDetail`.
The preview remains available. Description and Tags are read-only, the card points to the installer,
and leaving either field sends no edit. The list
reads from the last 1 MB, extending the window if necessary to find the block
with its tags, module kind and mods. A list message carries no scene,
and a `.meta.json` is never listed as a prefab. Such a prefab still moves
between folders, with its `.meta.json`, so a library can be organized before
the installer has run; renaming and deleting it wait for the installer.

The list shows "Mods" when all recorded content is ready and "Needs mods" when
some is missing. The pill names the first relevant mod, counts any others, and
lists each mod's state in its tooltip. The filter matches "mods" and "needs mods".

`MODS_STATUS` checks a local row against the content that serves its recorded
object names. For a pinned row it checks the completed composition or its exact
units and their files. The existing `installed` flag means the required content
is available locally, including from an imported prefab. The row can report
`served`, `missing` or `incomplete`. A local row may also include a reason in
`cause`.

Prefab Details shows "Content ready", "Missing content" or "Content incomplete".
When a map is open, a ready row shows "In this map" or "Not in this map" using
the Mods tab's map state for that salt. A missing row keeps its warning even
when the map names that mod. If content is missing, the details direct the
player to **Prefabs > Import** to open the author's prefab ZIP, then **Load / Place**
on the imported prefab. The module warning and Blueprint placement check still
apply. A mod without a recorded name appears as "an unnamed mod".

Load / Place checks the whole prefab with `MODS_RESOLVE` before passing either
object or module data to the editor. A local source can supply the objects
directly. When pinned content needs preparation the host polls `MODS_POLL`,
then retries the original placement in the same map. A refusal gives the
backend's reason. Load / Place uses local content without contacting the store.

**Export** in Prefab Details writes one ZIP with the prefab JSON, its required
unit manifests under `units/` and the files those units need under `files/`.
**Import** in the Prefabs tab reads that ZIP or the JSON in an extracted
export alongside those directories. It adds the prefab to the library and
reuses or caches its verified content. Import does not create an editable mod
folder. A bare JSON can enter the library with missing content. Importing its
full ZIP can repair an existing identical prefab without changing the prefab
file. The host refreshes the list and the selected prefab's status after either
kind of successful import. The dialogs remember their most recent folders
and start in Downloads on first use.

The list follows the prefabs folder: the host's folder watcher (`folder_watch.h`)
sends a fresh `prefabs` list 300 ms after the last change of a burst under
`%LOCALAPPDATA%\snapmap-plus\prefabs\`, the product's own writes included. The
page renders it as any list and keeps its selection while that prefab exists;
otherwise Prefab Details is cleared. The
pure helpers sit between `// --- prefab mods (pure) ---` markers in
`mockup.html` and are tested by `tests/prefab_mods_test.js`. A list row's
leading text node is the prefab's file name and its Module and Mods pills
follow it, so Rename takes the name with `pfItemName` and restores the row's
markup when the field closes (`tests/prefab_rename_test.js`).

## Mods tab

**Where it is seen.** The window, and so the Mods tab, is shown only while the editor is ready
(an editor map is open and the editor screen is up); it hides at Play, at the hub and in the map
browser. A player who only plays maps never sees the tab: a map's mod content comes with the map,
with no question.

`mods_tab.js` renders the tab from the document `backend/modui.c` builds behind the `mods` slot.
Showing the tab subscribes with `modsWatch` and reads the first document through `modsList`. A later visit reuses the current document and catches up if its generation changed while hidden. The Refresh button sends `modsAction {action: "rescan"}` to build changed files. Each mutation receives its result followed by the updated document. Read-only requests keep their own results. An author's edit shows after the next Refresh, which the empty state and How mods work ("A map
carries the mods it uses: the pieces of the objects you place, or the whole of a mod used in the whole
map. A player who opens the map gets them with it.") say.
The page renders only from the last document and the last dry run, never from its own
bookkeeping. Every folder's state, conflicts, replaced game files and verification stay in
`sh_mods doctor [verify]`.

**File work and publication.** Install, New mod, Refresh, Uninstall and Workshop file actions
prepare the serving index on the window's worker. The main thread publishes the result and applies
the changes to the game. An unchanged index keeps any pending refresh work. If another index
was published in the meantime, the worker repeats preparation without repeating the original
action. Workshop downloads use a background worker and publish at a safe point in the editor
or menus.

The status line reports file work and switches to "Bringing the change into the game..." when
the host posts `modsProgress {action, phase: "game"}`. If the files landed but the game did
not start its part, the result is posted with `applyPending` and the page adds "The game has not taken the change
yet; press Refresh to bring it in." A Refresh says nothing when nothing is left to do, and always
shows the one sentence a change still needs: "Some of the changes take effect only after you
restart DOOM.", "... when you next open the map." or "... when you are back in the editor." When
the change replaced a sound bank the game had already loaded (Wwise keeps the bytes it loaded first
under a name until DOOM restarts; `modsound.h` `sh_modsound_restart_banks`), the sentence is
"Restart DOOM to hear the new <bank>." (once per bank), and the mod's details keep that line
(`restartBanks`) until the restart.

**Scripts.** Scripted mods show their Lua file count in the identity row. Overview describes what
the scripts drive and when they run. Console shows the current or last Play state and the newest
1,000 log lines. View scripts opens Files at `scripts/`. Copy log requests every line of the
current or last run, including the reason a script stopped. The next Play clears the log.
While a script is stopped, its stop
line ("Script stopped: <mod>, scripts\<file>.lua line <n>: <what went wrong>. <what to do>.") is the
row's state (a red glyph, the line as the hover and the details sentence) until the next Play; the
mod stays usable, so it is not "needs attention". A build that fails on a script shows the script's
own sentence as the row's cause ("scripts\door.lua line 4: "end" expected to close "function" on
line 2. Correct it, then press Refresh."), and the Files view puts it on that file. The window hides
during Play, so while a Play runs the log is read with `sh_scripts log` on the console; the tab shows
the last Play's lines when the editor is back.

The page asks for the script states and the selected mod's log with `modsScripts {salt}` each second
while the Mods tab shows and any mod has scripts (`modsTab.show` and `hide`; the timer is the page's,
passed as `every` and `cancel`). The host answers at once on its own thread from the read-only
`SH_MODS_SCRIPTS` op (`modui.h` `sh_modui_scripts`: the script runtime's state, never the shared
document, so it runs beside a job) with `{"kind": "modsScripts", "data": {"mods": [{salt, status,
stop, lines}], salt, log: [...]}}`; the page updates the rows' states and the log in place and draws
the details again only when the selected mod's state changed.

**The setting for scripts from downloaded maps.** In the **Settings** dialog (`#settingsModal`), under **Mods > Playing**
(`#modsSettingsHost`): the switch "Play maps whose mods include scripts" (rendered via `typed_inspector.js`, on by default,
`mods.scripted_maps`) with its sentence, "When this is off, Snapmap+ refuses a map whose mods include scripts before it downloads
anything." The refusal is the download gate's (`SH_MODUI_SCRIPTS_OFF`), read through
`sh_modui_scripted_maps_allowed`.

**Settings > Mods > Storage.** Two rows the Mods tab keeps in step (`settings_modal.js`
`settingsSyncExternalRows`, refreshed each time the dialog opens): **Mods folder**, its path in Consolas with
Open folder (`openFolder` with no argument); and **Map content cache**, the amount **Clear cache**
can remove plus any bytes kept for maps, prefabs or mods. The button is disabled during a cache read or Mods action,
when a saved reference is unreadable, and when there are no clearable bytes. It says "Clearing..." during the sweep.
If a background status read still holds the worker, the sweep runs when that read finishes.

**Settings > Workshop & Publishing.** **This PC**: a status pill (Checking..., Linked, Linking..., Not linked, from
`wsUi.linkState()`) and Link this PC... (or Open Workshop once linked), which open the Workshop window's This PC page.
**Publishing key > Backup and restore**: the key's note ("Publishing key 1a2b3c4d" or "No publishing key yet"),
Save backup... and Restore... (`publishing_key.js`), then the note "When to back it up".

**The Entities tab.** For a selected entity of a mod with scripts the editor shows one line under its
fields (`#fScriptNote`, from `modsTab` `scriptInfo`): a Script node (entityDef `mods/<salt>/script`)
reads "Script node: runs "switch_used" in Doors." for a name its mod's scripts handle, "Script node:
the scripts of Doors fire it as "open_door"; wire its On Fired." for a name they fire, and "No script in
Doors uses the name "opne_door"; pick a name its scripts use." otherwise (plus "Names its scripts
set while running are not listed." when some are); its Displayname offers those names as choices
(`#fScriptNames`), and Save renames the node. An object whose entityDef a script binds by name reads
"Driven by a script in <mod>." With no mods document yet, the page asks for one (`modsList`, no
rescan).

**Vocabulary.** Nothing a player reads names a salt, a hash, a build number, "bundle", "key",
"pointer", "surface", "legacy" or "migrate". Each cause, warning and result is one plain sentence
written where it is raised; the window adds the next step only for the causes it knows one for
(`mu_plain_cause`: a short list of the builder's and the store's own causes, kept in step with them by `modui_test`). The page labels the mod's stable identifier as ID in Mod Details.
`tests/mods_tab_test.js` and `tests/modui_test.c` check every text a player reads against that list.

**List pane.** The header shows a count, the attention filter when needed, the package-shaped **Workshop**
button with its update dot, Refresh and Install. The **Map > Installed Mods** menu item
(`modsMapBtn`) opens the map dialog. The filter matches name, folder and organizing folder.
Install accepts multiple ZIPs or mod folders' `mod.json` files in a single Open dialog. The
action carries newline-separated paths. The host unpacks ZIPs and reports the result for each mod.
The footer's folder path opens Explorer on click, Enter or Space.
The folder icon and path share the muted text color, turn link blue together on hover and get a
keyboard focus outline. Each mod has its own Open folder action in the details pane.

The list has **Your mods** (the root of `mods\`), a Prefabs folder row (caret, title, count) that closes for
the session, holding the organizing folders of `mods\` first (their own caret rows, `group`) and then the mods
at the top. All mod names use regular weight. Organizing folders use medium weight.
Inside a group the rows are sorted by display name without case, then by folder. A closed group
with a mod that needs attention shows the triangle on its row; a filter, the attention filter and
selecting a mod inside open it. Each row is one status glyph, the mod's name and its size (a mod has no
version). A folder refused before anything was built (`state` `attention` with `files` and `size` both 0:
an earlier format, an unreadable `mod.json`, a first build that failed) carries no built file, so its row
and its details say "Not built" (`mods_tab.js` `unbuilt`), never "0 B" or "0 files (0 B)", which would
call a folder with files in it empty. Only the name and size of a failed mod take the hidden entity style
(muted italic text, selection text color while selected). The separate status glyph retains its
full color. The glyph is a yellow triangle when the mod needs attention (`state` `attention`; its hover is
the cause), else the map glyph when the open map uses it (its state is In this map, below; the hover
adds the state's words), else a green check (`ready`; hover "Ready to use."). Arrows, Home and End move
the selection over the rows shown.

### A mod and the open map

One rule says whether, and how, the open map uses a mod, and it is said with the same words and the
same glyph wherever a mod's relation to the map shows: the details pane's This map card, the list
row's glyph, the This map window and the Prefabs tab (`mods_tab.js` `mapState`, `MAP_STATE`,
`MAP_LINES`; `modsUi.mapStateOf(salt)` for the Prefabs tab).

**What it reads.** The document's `map.mods` are exactly the rows the open map's save would write now
(`modui.c` `mu_map_build` over `sh_modmanifest_rows_for` with the live placed names): each mod whose
objects are placed, a row that uses its mod
map-wide (Apply to map: its roots hold `map`), a published or downloaded map's pinned row (`pinned`) with the installed folder of the same
mod alongside in the editor overlay, and a row kept for placed objects whose mod is not installed. A mod
of editor tweaks only is never a row, and the Snapmap+ entry of a map that uses Snapmap+'s own features
(resized modules, navigation, direct actors) is no mod. A mod is matched to its entry by its namespace (`salt`), then by its folder (`key`),
so every folder of a mod shows the map's use of it. `tests/mods_inmap_test.c` holds `map.mods` equal to
what `sh_modmanifest_on_save` writes at every step an author takes (placing before any save, a second
object, a mod reached through needs, Apply to map, deleting the last object, undo, an editor tweak,
a downloaded map's content beside the installed folder of its mod, Remove from map, a published map's content, Update, the product self-entry, no map), and
`tests/mods_inmap_test.js` runs the page's rule over the same steps.

**When it moves.** The backend checks the committed editor snapshot for changes in placed mod references. Adding or deleting another copy of the same mod object updates the visible count. The mod's scope changes only when its set of names changes. The native budget includes a temporary Toybox preview. Budget updates feed the Limits view independently of the Mods document. Every action
(Apply to map, Remove from map, Update, Uninstall) answers with a fresh document.

**The states, word for word.**

| State | When | Line under it | Action |
|---|---|---|---|
| "No map open" | no map is open in the editor | "Open a map in the editor, then place its objects from the Toybox." (a mod with something to place), else "Open a map in the editor to use it in the whole map." | none |
| "Not used by maps" | a folder of editor tweaks only (`facts.editorOnly`) | "It changes only this computer's editor; a map never carries it." | none |
| "Not in this map" | the save writes no row of it | "Place its objects from the Toybox; the map then carries their pieces." for a mod with Toybox rows, modules or demons it lists for encounters; else "It has nothing to place, so a map uses it as a whole." | Apply to map (`mapAddMod`) only for a mod with nothing to place; disabled, with the cause as its hover, while the mod needs attention |
| "In this map: 2 objects placed (Tyrant and Arachnotron)" | its row names placed objects (`objects`, as the Toybox names them) | "The map carries these objects' pieces." | Remove from map |
| "In this map: the whole map uses it" (", and 2 objects placed (...)" when some are placed too) | its row names the map root (`usesMap`) | "The map carries what the mod changes in the whole map." | Remove from map |
| "In this map: listed, with nothing of it placed" | a leftover local row without any content in use | "An earlier save listed it. The next save drops it, or remove it now." | Remove from map |

The **Enabled** switch controls availability in the editor for both local and installed Workshop
mods. The profile stores disabled mod IDs in `disabledMods`. Switching a mod leaves its author
files, build and Workshop subscription intact. The switch waits for publication before changing
state. The editor refuses to disable content the current map or its undo history still needs.
Opening a map with a disabled dependency shows **Enable** beside that dependency. A published
map can still supply its own pinned copy.

The block follows the rows a save would write. A placeable mod joins through an object or asset
reference. Removing the last reference removes the row and undo restores it. Only a gameplay mod
with whole-map changes and nothing to place offers **Apply to map**. Editor tweaks stay local.
The backend sends `placeable` and `mapWide` for both sources. Counts of visible rows alone
cannot identify a player skin, HUD theme, script node or room.

A pinned row adds "The map holds its own published copy of this mod." The **This map** section
follows the identity and warning sections. Apply to map is neutral when the pane already offers
Publish. Remove from map takes the danger color on hover or keyboard focus.

**Choices between mods** lists
conflicts between current rows for declaration fields, binary replacements, CVars and exclusive
script hooks. Removing a row takes its entries out of this list.

**Mod Details.** Open folder and Uninstall
(Remove folder for a failed build) live in the header. Ready mods also offer Publish to the Workshop or Publish update. Subscribed Workshop
mods offer Open folder and Unsubscribe, and shadowed subscriptions display the active local
copy's details and files alongside a notice that the copy in mods is used. The identity row
shows the mod name and green On Workshop text on the left with the Enabled switch right-aligned
inline on the same row. The line below shows the file count, size and ID.
A third line holds the description. Long descriptions end in an ellipsis and hovering reveals the full text.
Reserving that line keeps the tabs aligned with Entity State. Build warnings, missing files,
restart notices and script errors appear just below the tabs.

Publish update opens the current Workshop name, description, tags and gallery,
including edits made on the website. A field edited while the listing loads keeps
the new input. An untouched gallery sends no media changes. The button stays
disabled when the listing matches and the release unit is known to be unchanged.
If the publishing account conflicts with an owned release, the update stops and
keeps the local mod's ID.

- **Overview** opens by default. This map shows the current placement or whole-map state. For a
  gameplay mod with nothing to place, Apply to map adds it or previews removal. A placed mod
  has a Remove from map button. Selecting a Toybox item opens actions in the grid. Copy entity ID copies its full entity definition name. An item without a definition offers Copy name. View declaration opens the tile's file. Each tile carries
  its display name, category, file, entityDef and previewImage. The read-only modTile worker
  resolves pictures from the selected bundle or installed resources. Tiles sharing a picture
  reuse the result by salt and image name. Capabilities & technical details groups scripts, modules,
  changed and borrowed files, console settings and published-map use.
- **Files** shows the folder tree, filter and read-only inspector side by side.
- **Console** appears on scripted mods and shows their status and scrollable log.

**Map modal.** **Map > Installed Mods** uses the same `.st-modal` shell as Workshop. The close button
stays in the header. Cards group Map details, Choices between mods, Who can play it and Mods
in this map. Who can play it shows the audience in blue text. A missing mod's **Get from Workshop** button names the mod in its tooltip. Remove from map previews the changes.
Removal and uninstall previews pin Cancel and the final destructive
action below the scrolling consequences. Cancel has initial focus and returns to the originating
row or pane. Tab stays inside `#modsMapModal`. Escape and the backdrop close the dialog and restore
focus to its opener. Map details lists the name, publication state, mod count, total size and last save.
The size is labeled "for a player to download" when every row is the map's published copy. If the store
has yet to receive a published map's content, a note explains when Snapmap+ will send it.
There is one row per mod the map uses, with the
map glyph, its name, its size, what the map uses of it ("1 object placed (Imp (R2))", "The whole map uses it",
"Listed, with nothing of it placed"), the wires and Timelines pointing at its entities, the published
copy's line and Remove from map where the block offers it. A mod the map
needs that is not installed shows the triangle and reads "...; not installed on this computer" (a map
never published, and the editor's own Play, download nothing). When several of the map's mods want one
thing in different ways (`registryClashes`), **Choices between mods** shows one row per conflict: a
badge for its kind (Field, a field of a game file two mods set differently, named "<path> in <game
file>"; File, a game file two mods replace; Console setting, a cvar two mods ask at other values, each
mod shown with its value; Script, a hook only one mod's script can answer, named `on.<hook>`), a select
naming the mods, its first option "The first mod the map lists (<name>)" clearing the map's choice,
and "Used now: <name>" when the mod in use is not the one the select shows; a change sends
`chooseRegistry` with `"<slot>\t<salt>"` (an empty salt clears). Remove from map and Uninstall first send a dry run; its answer is the consequence list the
confirmation shows, with exactly two buttons (Cancel, and Remove from map or Uninstall). A map left with
no mods reads "This map uses no mods now; it plays without Snapmap+."

**Files tab.** The tree mirrors the local mod folder, including empty
folders and ordinary dotfiles. It skips `.build`, `.builds`, `.git`, `.studio` and reparse points.
An asset that only lives in a DOOM archive has no row. A local copy still appears.
View declaration selects an available local declaration. View scripts filters the tree.

Folders start closed on each visit and switch between the same closed and open icons as
Assets. Files share the Assets icon and color for their resource type, with path and
extension fallbacks for unbuilt files. A warning triangle marks a problem on the right.
Hovering a file or folder shows only its path relative to the mod. Filtering opens matching
folders and updates their right-aligned counts. The header and tab retain the whole
folder's totals. Clearing the filter restores the folder choices. The right pane shows the highlighted
read-only code without a header or footer. Only a loaded local text file with a supported
extension gets the Open in editor icon. It uses the prefab preview's legend button style,
stays inside both scrollbars and sends `openFile` to use the Windows file association.
File reads and Open in editor leave the page available.

Explorer meshes with a matching content digest offer **Check usage**, then
**Archive mesh** when unused. The `modMesh` worker action checks references
on demand, captures the open map on the main thread and rechecks before a move.
Restore and archive rebuild the destination mod. The Files tree exposes the
excluded `.archived-meshes` folder for recovery.

**Creating a mod.** Authors create mod folders directly under `%LOCALAPPDATA%\snapmap-plus\mods\` (or run
`sh_mods new "<name>"` in the console to generate a working example crate) and press **Refresh** in the
Mods tab. Refresh builds the contents of the folder.

**The status line is about the map it was raised on.** The document's `map.session` is the host's number
for the current opening of the current map (`modscope.h` `sh_modscope_map_session`: it moves when a map is
loaded and when the scope lets go of the map it held). When a document arrives whose `session`, or whose
open state, differs from the last one's, the page empties `#modsStatus`, so a notice such as "<mod> is now
used by the whole of <map>; save the map to keep it." never stays under another map. A running action's
progress line is left alone.

**The map's name.** A map DOOM names by a string tag (a template: `#str_snapmap_template_basic`) is named
by the game's own text for that tag in the game's language (`modui.c` `mu_map_name_plain`, through the
engine op `label`, which is `strids.h` `sh_strids_label`). A tag the string table does not hold is no name:
the document's `name` is empty and every sentence says "this map" (`mu_where`), as it does for a map not
saved yet. No `#str_` tag reaches a sentence. Every name, typed or the game's, is said as DOOM draws it
(`mu_drawn_text`): a colour escape (a `^` and the character after it, `0` to `p`) is dropped, so the Basic
template's text "^fTemplate: ^7Basic" reads "Template: Basic", and a name that is only escapes is no name.

**Uninstall goes to the Windows Recycle Bin.** Its confirmation reads "Undo history is cleared. The
folder can be restored from the Recycle Bin by hand. Uninstalling:" (with a map open; without one,
the second sentence alone) and lists the map part, the Toybox rows it removes, "Moves its folder,
<folder>, to the Windows Recycle Bin." and "N of your saved maps use it; they will open without its objects until
you restore it from the Recycle Bin." (`install.savedMaps` above 0), or, when another folder of the
mod stays installed (`install.keptBuild`: the player's own, or the copy a map brought), "Another
folder of this mod, <folder>, stays installed; maps that use the mod open with it."

With no other build installed, the preview lists affected My Maps titles,
rawmap paths and prefab paths in separate groups. Saved titles come from
`game.details`, then the map name, then the slot ID. Each group is sorted
and deduplicated. Up to five names appear inline. Larger groups open with
**Show all N**. The console dry run prints the same names. An incomplete scan
shows a warning alongside the names that could be read.

On confirmation, the game thread checks the open map again and dispatches any native delete.
The editor tick drops the manifest row and clears undo history after that delete commits.
The worker checks that the selected directory still has the same file ID before moving it to
the Recycle Bin. A folder failure is reported separately from any edit already made to the map.

The page sends `modsWatch {active: 1}` when the Mods tab, its map window, a modded entity's script details, or a prefab with mod information needs updates. While the window is visible and subscribed, the host compares generations every 500 ms and posts `{"kind":"mods","pushed":true,"data":...}` after a change. It catches up after a hidden interval. Each document carries the generation at the start of its read, so changes during capture trigger another update. A pushed document preserves the status line.

In the browser preview, `preview_standin.js` answers the document and Refresh with
`tests/fixtures/mods_tab_payload_v4.json` (`PREVIEW_MODS` must equal it), the content answer with two
kept maps' mods, and the Files view from `PREVIEW_MOD_FILES`; every other action says it runs in the
game. `mods_tab.js`, which the release
page carries, holds no stand-in. `tests/mods_tab_test.js` drives the page through its own fake host,
and `tests/modui_test.c` checks the document against a temporary store and a fake editor, including
that every key of that fixture is one the backend writes.

### Colour in the details pane

The details pane colours a thing by its kind with the declaration editor's own token hues
(`studio.css`, both themes). Colour marks a kind, never decoration; every coloured part, or the line
holding it, has a hover title naming its meaning.

| Thing | Class | Hue token | Meaning (hover title) |
|---|---|---|---|
| A path's folder | `mk-dir` | `--muted` | where the file sits |
| A path in the mod's own folders (Files view) | `mk-own` | `--tkStr` | "the mod's own file" |
| A game path's file name (Edits, Replaces, Borrows) | `mk-game` | `--tkBool` | "a game file this mod edits", "replaces", "reads from your install" |
| A game sound bank | `mk-game` | `--tkBool` | "a game sound bank, read from your install" |
| What an edit sets or adds | `mk-set` | `--tkNum` | "what this mod sets or adds in the game's text" |
| What an edit removes | `mk-removed` | `--muted` | "what this mod removes from the game's text" |
| A console setting's name | `mk-key` | `--tkKey` | "a console setting this mod needs" |
| A console setting's value: a number, else a string | `mk-num`, `mk-str` | `--tkNum`, `--tkStr` | "the value it is set to while a map uses this mod" |
| A Toybox row name, an encounter | `mk-str` | `--tkStr` | "a Toybox row this mod adds" |

### Payload v4 (`modui.c`)

`{"v": 4, "gen", "root", "storeReadable", "mods": [...], "map": {...}}`. There is no `migrate`
object and no build list: one folder is one row.

Per entry of `mods`:

| Key | Type | Meaning |
|---|---|---|
| `"key"` | string | The folder's path under `mods\` (`campaign-interactables\doors`): what every action names. |
| `"salt"` | string | The mod's identity (its `snapmap-plus.salt`); "" before its first build. The Files view shows paths in the mod folder and does not need it. |
| `"name"`, `"author"`, `"description"` | string | The author's part of `mod.json` (a folder that is not built is named by its `mod.json` when that parses). |
| `"size"`, `"files"` | number | The carried bytes and files (game files read from the install not counted). Both 0 for a folder that is not built; with `state` `attention` the page says "Not built". |
| `"folderSize"`, `"folderFiles"` | number | Bytes and files on disk using the Files tree exclusions. Workshop continues to use the build totals. |
| `"tags"` | array of strings | Up to 12 normalized Workshop tags in author order. An unavailable or untagged mod has an empty array. |
| `"state"` | string | `ready` or `attention`. |
| `"cause"` | string | For `attention`: one plain sentence saying what is wrong and what to do. |
| `"editorRows"`, `"editorRowNames"` | number, string[] | The Toybox rows it adds and their display names (strings resolved, else the decl name without the mod's namespace). |
| `"modules"` | number | The SnapMap modules it adds (its own snapModule decls). With its Toybox rows and the demons it lists for encounters, what an author can place of it; a mod with none is used by a map as a whole. |
| `"folder"`, `"group"` | string | The folder's own name, and the organizing folder it sits in at the root ("" at the top). |
| `"requirements"` | object | The builder's canonical `{commands?: {activate?, deactivate?}, cvars: {name: "value"}}`. |
| `"facts"` | object | For a built mod: `{adds, borrows, surfaces, editor, replaces, editorOnly, editorTweaks, replacements: [{path, edits}], edits: [{file, ops, set, remove, list, keyed, bag, drop}], registries, stockBanks?}`; `registries.stringEdits` lists the game strings the mod changes (shown as "Changes the text of N game strings"). |
| `"borrows"` | object | For a built mod: `{paths: [the game file each borrowed file reads], count}`. |
| `"warnings"` | string[] | The builder's warnings, in plain words. |
| `"publishedMaps"` | number | How many of the player's published maps record its build; absent when unknown. |
| `"sameFilesAs"` | object | `{name, folder, count}` when another of the player's mods carries at least half of its files at equal bytes; absent otherwise. |
| `"scripts"` | object | For a built mod that carries scripts: the builder block's member as built, `{dynamic?, entities: [{events, name}], files, inputs, node?, outputs}` (names mod-relative; `dynamic` counts names set while running); absent otherwise. |
| `"scriptRun"` | object | `{status, stop, lines}` of its scripts in the current or last Play (`status` none, running, stopped, ended or waiting; `stop` the stop line while stopped); absent when no Play has run them. |
| `"closureMisses"` | object[] | `{file, request, fix}` per file of the mod the game read in the current or last Play that nothing the map places reaches (a published copy of the map would not carry it): the file in the mod's folder, the path the game asked for, and the fix, `uses("<name>")` in one of its scripts. Shown under "Not carried by a published map". |
| `"restartBanks"` | string[] | Its sound banks whose new bytes the game plays only after a restart. |

`map` keeps `entities` (-1 when no map is open), `session` (the number of the current opening of the current
map; the status line's reset reads it), `names`, `rows` (`{salt, name, build, size,
state, cause, key, nameCount, names, usesMap}`: `state` active, incomplete, skipped or missing,
`cause` the plain refusal) and `placed` (`{salt, build, size, key, inManifest,
nameCount, names}`), and while a map is open in the editor adds `name`, `saved`, `published`
(`{state, at}`), `uploaded` (`{claimed, at}`), `mods` (one `{key, salt, name, state, "placedEntities",
placedCount, placedModules, "references", size, inManifest, "usesMap", nothingPlaced, pinned,
"objects", build, update}` per row the open map's save would write now; `key` the installed folder of
the mod, also for a pinned row its composition serves; `objects` the placed objects as the Toybox names
them; `pinned` a row the save writes with units; the map's stock content is no row), `"vanilla"` (no mod and no
Snapmap+ feature), `audience` (`snapmap` or `snapmapplus`), `uses` (the product entry's words: `module-sizes`,
`navigation`, `direct-actors`, `stock-content`), `notice` (for `snapmapplus`, the first line its publish gives the
description, and `noticeRoom`, the remaining UTF-8 byte budget for the mapper's description. The map window shows both under **Who can play it**) and `registryClashes`
(`{slot, kind, what, providers: [{id: salt, name, value?}], chosen, serving}`; `kind` is `decl`, `binary`,
`cvar` or `hook`, `what` the file, the cvar or the hook the slot is about, `value` what a mod asks for a
cvar).

The Files pane hosts the Assets workbench for binary previews. Images and mapped
virtual textures use the material view. Meshes, collision shapes, skeletons and
animation clips use the model view. A built static mesh can also supply `modelName`
for **Copy model name**, ready to paste into `renderModelInfo.model`. A sound bank
opens the waveform and variant controls. Its playback runs in the WebView.

For a texture square or sound bank, filter the material or event list under the
preview. **View declaration** opens the matching local file. **Inspector** temporarily
replaces the file tree, and **Files** brings it back. Expanding the preview gives it
the full width. Changing files or leaving the tab unmounts the stage and drops
outstanding replies, including thumbnail requests.

### Actions

A request is `{cmd: "modsAction", action, arg}`: the host routes every page message by its `cmd`
(`mods_message.h`, which the host and `publishing_key_dispatch_test` share) and logs one that names
no route. `arg` is a mod's `key` (for a map row that is not installed, its salt). Each is answered with
`modsActionResult {action, ok, message, data}` and then a fresh `mods` document. While another
action runs, a request is turned away (`ok: false`, no `data`, a "turned away" line in the window's
log); the Settings page's Not now on the key backup offer is sent again until the answer shows the
offer answered.

| Action | Meaning |
|---|---|
| `rescan` | Refresh: the scan (new folders get their salt, copies a salt of their own, changed folders are built), the serving index, and what changed brought into the running game. Its message is only the sentence a change still needs ("Some of the changes take effect only after you restart DOOM.", "... when you next open the map.", "... when you are back in the editor."), shown even though Refresh is otherwise quiet. |
| `install` | Install mod ZIPs and mod folders (the host's one Open dialog; a picked `mod.json` stands for its folder); a ZIP is unpacked and every mod folder in it installed. File work off the game's thread. |
| `openFolder` | The host's own: opens the mods folder, or with `arg` that folder under it. |
| `mapAddMod` | Enable a gameplay mod with nothing to place. The backend checks the same eligibility for `sh_mods map add`. The next save records `map` and publishing pins that unit. |
| `chooseRegistry` | `"<slot>\t<salt>"` (an empty salt clears): the open map's choice of the mod that decides that slot, of any kind (a field, `binary/<path>`, `cvar/<name>`, `hook/<name>`). |
| `mapRemoveModPreview`, `mapRemoveMod` | The dry run and the removal of a mod from the open map: its placed entities in one undo step, the wires and timeline references to them, then its row, and with the last mod the search tag. With placed entities the row goes only once the editor's delete has committed and the map holds none of the mod's objects; objects still there keep their row. |
| `uninstallPreview`, `uninstall` | The dry run and the uninstall of the one folder `arg` names: the open map cleaned of the mod, its undo history cleared, the folder moved to the Recycle Bin, the rescan. Another folder of the same mod stays. Any folder the list shows can be named: a mod that is not built, and an empty folder that is no mod (the tab words both as Remove folder). |
| `modFiles`, `modFileText` | The Files view's reads (no fresh document follows). |
| `editorIds` | Reads native property sheet and property IDs for a selected Editor def in the Assets Workbench (no fresh document follows). |
| `openFile` | `"<folder>\t<path below it>"`: the host opens one file of the mod folder in the program Windows opens it with (Windows' Open with dialog for a kind with none); answered by the host, nothing reaches the backend. |
| `content` | `arg` empty: the map content cache report, `{storage, lines, rows, evictableBytes, retainedBytes, unreadable}` for Settings -> Mods; `removePlayed`: Clear cache (evicts cached content not pinned by My Maps, Downloaded Maps, rawmaps or Prefabs), then the same answer. |
| `mapUpdate` | `arg` is a salt: the Update of the This map card and the map modal; every placed object of the mod moves to the installed version's files, unless that version lacks one of them, and then nothing moves and the message says which. Nothing is saved until the author saves. |
| `publishingKey` | Settings modal's Workshop & Publishing section (`publishing_key.js`, never the Mods tab): `status`, `later` (the backup offer's Not now), `backup\t<path>\t<passphrase>` or `restore\t<path>\t<passphrase>`; the answer carries `{ok, message, key}`, and the passphrase is never logged. |
| `palette` | The editor palette rebuild (`sh_mods palette rebuild`); routed by the host, not sent by the tab. |
| `newMod` | `arg` is a display name: routed by `mods_message.h` (`SH_MODS_ACT_NEW_MOD`), not sent by the Mods tab UI (`sh_mods new "<name>"` provides this from the console). |
| `workshop` | Sends `subscribe`, `unsubscribe`, `update`, `copy`, `edit` or `publish` through `sh_ws_ui`. File work runs off the game thread. Changes to what serves finish with the game-side apply step. |
| `workshopRead` | Sends `sync`, `list`, `browse`, `detail`, `linkStart`, `linkPoll` or `unsubscribePreview`. Replies carry the requested data without a fresh Mods document. |

**Workshop.** The package button opens `#modsWorkshopModal`. Subscribed, Browse and This PC share
a single-line header. Check for updates stays beside Close and spins during sync. A fixed tab strip
and a scrollable body remain in place while requests run. Status appears in the header on tabs.
Only detail, publish and unsubscribe have action footers. The window serializes requests.

- **Subscribed** shows size and relevant ownership, local copy, update or warning information in
  bordered rows with cover thumbnails and status pills. Visible rows reuse cached covers or load
  missing artwork from the listing when the Workshop is idle. Update downloads the new release. More offers the applicable local actions
  and Unsubscribe. Arrows, Home and End move through the menu. Escape returns to More and Tab
  continues to the next control. A separate section names published maps that predate an update.
- **Browse** matches the website catalog controls with a multi-select category Filter menu (count badge, All tags reset, keyboard arrows/Home/End/Escape), Sort selector (Best match when searching, Recently updated, Most rated, Most subscribed, Most discussed, Newest), Enter, Search, inline Clear and a filtered result count bar with Clear filters. Each result has a 112x63 cover or placeholder,
  a title followed by the author and subscriber count, a two-line summary and up to three clickable tag pills with a `+N` overflow count. The disabled Subscribed button uses a green check and muted text in the Subscribe column. The cover and title open detail with all tags, a 16:9 stage and,
  for multiple images, arrow keys, a counter and a 56x32 filmstrip. Back restores the originating row.
  Unsubscribe previews affected maps and objects before confirmation.
- **This PC** offers account linking, including code and link copy actions and a new code on expiry.
  The account card groups green link status text with the subscription sync note. Manage key opens Settings > Workshop & Publishing.
- **Publish** opens with the folder, file count and size, Name (required, 100 characters),
  Description (500 characters), removable tags and category shortcuts. Enter or comma adds a
  custom tag. The input shows its hint only when the list is empty. Backspace in an empty input removes the last tag. On updates a quiet detail read
  can fill an empty, untouched description or tag list for the same draft. The first of up to
  eight screenshots is the cover. Its preview sits beside the four-column thumbnail grid
  and above it in narrow dialogs. Selecting another thumbnail promotes it. Publish update is disabled when the local build, listing text, tags, and screenshots match the published release. The footer shows upload progress.

The tab-delimited publish argument starts with `publish`, folder key, label and notes. The listing fields are
`@listing`, name, description and comma-separated tags. Every owned listing requests detail on open.
A complete media response enables gallery editing and preloads the remote slots. The client sends
`@media` followed by ordered `remote:<key>` slots and local paths. An empty marked gallery removes
all images. After publishing, the backend reads the current gallery, deletes removed images, uploads
local files and signs an order update when the cover or sequence changes. Without the marker it
only appends new uploads. A new salt discards remote references from the previous listing.
Notes and description escape backslashes, tabs and newlines. Legacy requests omit the listing group.
Listing edits are saved in the local `mod.json` before upload. A changed descriptor triggers a locked
rebuild and a refreshed Mods document. The release request includes `name`, `summary` and `tags`
alongside `unit`, including when the server already has the files.

An action the host does not know is answered "Unknown mods action."; an action number the
backend does not know is answered "Unknown action.". `modsScripts {salt}` is not an action: it never
touches the busy state or the job, and is answered with `modsScripts` (above).

`data.preview` is `{action, key, name, map, install}`, plus `editorRows` for `uninstallPreview`.
`map` is null when the open map does not use the mod, else `{name, entities, entityCount,
references: [{kind, name}], manifestRow, tagRemoved, vanillaAfter, published, usesMap?}`; `install`
is null for `mapRemoveMod`, else `{folder, disposition: "recycle", "savedMaps", "undoCleared",
savedMapNames: string[], rawmaps: string[], prefabs: string[], incomplete?, keptBuild?}`.
`savedMaps` counts slots even when two titles match. A refused dry run is `ok: false` with the plain reason in `message`.

| Console verb | Tab equivalent |
|---|---|
| `sh_mods map` | **Map > Installed Mods** modal |
| `sh_mods map add "<mod folder>"` | Apply to map (`mapAddMod`) |
| `sh_mods map remove "<mod folder>" [--yes]` | Remove from map |
| `sh_mods uninstall "<mod folder>" [--yes]` | Uninstall (the one folder it names, the player's own first, as the tab does) |
| `sh_mods choose "<slot>" "<mod name>"` (its name or its folder) | Choices between mods (`chooseRegistry`) |
| `sh_mods build "<folder>"` | Refresh (`rescan`) builds every changed folder |
| `sh_mods install "<folder>"` | Install (`install`) |
| `sh_mods rescan` | Refresh (`rescan`) |
| `sh_mods new "<name>"` | none (console-only helper to create an example mod folder) |
| `sh_mods verify "<folder>"`, `sh_mods doctor [verify]` | none (every folder's state, conflicts, replaced game files, a check of every file) |

## Timeline events

The Timelines editor draws the open timeline as a node graph (`timeline_canvas.js`): a root node for the
timeline, a node per target entity (`entityEvents[i]` of `componentTimeLine` or `encounterComponent`)
and a node per event call (`events[j]`), on a 20 px snap grid with pan, zoom, Fit View and
Auto-Layout. There is no time ruler: a node's position never stands for its `eventTime`, and moving a
node never changes one. Auto-Layout puts the root, then the entities, then each entity's calls left to
right in `eventTime` order, evenly spaced however close the times are; unconnected calls get a row
below. Each call shows its time exactly as stored (`Immediate` when it has none) and its firing order.

The graph edits `tlModel.tabs` directly. Node ids and positions (`cid`, `x`, `y`), the unconnected
calls (`tlModel.loose`) and the root's position are canvas state that Save never writes; positions and
the view are kept per timeline for the session only (`tlLayoutCache`), since the map has no place for
them. Dragging from an entity's output port onto a call wires it there, and onto empty canvas adds a
call; dragging from a call's input port onto an entity rewires it, and onto empty canvas disconnects
it. Save asks before leaving unconnected calls out. A batch time shift adds one exact decimal delta to
every selected call and is refused when one would move before 0. Undo (`Ctrl+Z`, `Ctrl+Y`) records
every graph and inspector edit, groups the keystrokes typed into one field, and resets when another
timeline opens or on Revert. While the open timeline has unsaved changes its clock icon in the list
takes `--warnText`.

The inspector beside the canvas edits the selected node with the earlier controls: **Runs on** with
`#tlRunsOn` and `#tlUseSelection`, and for a call its time, the event catalogue combo, the typed
argument editors and the explanation. It is a fixed-width drawer, not a resizable pane.

The event picker is fed by `enumEvents` from the generated `sh_event_catalog.h`, which on
build 13954591 lists the same 1611 events and argument types as the live registry
(`sh_event list`). Save builds each call with `tlBuildPatchedEntityJson`: the event under
the engine's `"\neventHandle_t eventDef"` key and each argument keyed by its type in
signature order. `eventTime` is written only for a whole, non-negative number of milliseconds; any
other time is kept and shown exactly in the editor, flagged on its node and in the inspector, and left
out of the saved call. `tlRuntimeTargetNote` shows a note under **Runs on** when the target is
`player1` to `player8`, because a timeline resolves its targets when the map starts, before
any player exists. The page asks for the catalogue (and the event docs) when the first
timeline opens and renders that timeline before they arrive, so the `events` and
`eventDocs` handlers render the open timeline again; until then an argument is labelled by
its stored type ("bool  (not in the event catalogue)"). `tests/timeline_eventcall_test.js`
lifts these functions from the page and checks the saved shape, the reopen, the note and
that every named bool argument is labelled by its catalogue name. `tests/timeline_canvas_test.js`
covers the grid, the layout, wiring, shifts, undo, the list icon, and that canvas edits save as the
stock component with no extra fields.

## Moving rows in the Prefabs and Timelines trees

The window takes no native drag. The host refuses external drops
(`put_AllowExternalDrop(FALSE)`), and WebView2 then delivers no `dragover` or
`drop` to the page for a drag the page starts itself either, so an HTML5 drag
of a row can never land. The page's capture handlers refuse every `dragstart`,
`dragover` and `drop` as well: nothing in the page starts a drag and a file
dragged in from another program never navigates the window.

Rows move with pointer events instead (`tree_drag.js`, one module for both
trees). A primary-button press on a row that travels 4 px becomes a drag: the
tree takes pointer capture, the pressed row is dragged with the selection it
belongs to (a row outside the selection replaces it; a folder row stands for
its items), a ghost names it, and the folder under the pointer or the root
list is marked. A release on a folder or on the root list moves the
selection; a release outside the tree, Escape, a cancelled pointer or the
window losing focus moves nothing. Held near the top or bottom edge, the list
scrolls. The release is not also a click. A touch scrolls the list and does
not drag.

**Move to folder...** in a row's right-click menu (a single row or a
multi-selection, both trees) does the same from the keyboard: it opens the
destinations as a second menu, **Root list** first, leaving out a place that
already holds everything selected, and is absent when there is nowhere to go.
Both paths end in the tree's one move function (`pfMoveSelection`,
`tlMoveSelection`). A menu opened near the window's edge is moved inside it,
and a long one scrolls.

## Keyboard, dialogs and messages

In the Asset Workbench, Ctrl+A selects just the declaration text when its source pane has focus
or contains the selection. The line numbers stay outside the selection. Search inputs and editable
declaration fields keep their own shortcuts.

Keys belong to the control they are typed in (`page_keys.js`): arrow keys, Delete and
Escape act on a list only from its filter box or when no text field, list box, dialog or
menu has focus. Every dialog opens through one stack: Escape closes the top one (after
any popup inside it used the key), Tab stays inside, and focus returns to where it was.
Menus, right-click menus and the tab strip (`role="tablist"`) walk with the arrow keys;
Shift+F10 or the menu key opens the selected row's right-click menu. Toasts are read out
(a polite live region); an error toast is an alert and stays until it is dismissed.

A message the player sees says the cause and the next step in plain words. It never
points at a log, guesses ("editor down?"), names a console command, or uses the
reverse-engineering vocabulary; `tests/page_messages_test.js` scans every string the page
and the host can show. Each tab's empty state says what the tab is for.

## Threading and polling

WebView callbacks capture pending edits. The host applies them from its UI
think-loop under the loop mutex, then pumps window messages and sleeps about
33 ms. The loop runs on the frontend thread. Engine commands and declaration
commits have a separate main-thread path in the backend.

The message wait also listens for two auto-reset events. The asset worker
signals when the first reply enters an empty completion queue. The image
worker signals success or failure for the current request generation.
Replacing or canceling the request clears its signal under the same lock.
The window delivers the result directly and the page never polls for pixels.
Video playback schedules one frame deadline after each decoder reply.

`apply_sync` returns an applied count after the main-thread operation completes.
Off-main callers submit a copied batch through `clone_bss_apply`; missing thread
identity or transport refuses the operation. A timed-out operation already running
returns an in-progress status, so the page must not report completion or retry it
automatically. See [architecture](architecture.md#threads-and-edit-results).

The prefabs folder watcher runs on its own thread (`ReadDirectoryChangesW`) and only notes
changes; the think loop decides when the Prefabs list refreshes (`folder_watch.h`, tested by
`tests/folder_watch_test.c`) and logs one `watch:` line per refresh.

Camera polling runs at the loop cadence and posts only changed coordinates.
The prefab list never reads a prefab scene: previews, and the Limits section,
are only ever loaded for the one selected prefab. That scene is parsed once
and the parsed document is shared by the 3D preview, the AI Navigation count
and the Limits sum, which is memoized (32 entries) by folder, name, file
signature and table generation, so reselecting a prefab costs one cache hit
and the meters are recomputed from the latest usage. The budget table is held
once by the page and looked up by key. The map's usage is read at the same
330 ms cadence once the page has asked for it and posted only when it or the
held prefab changed.
Entity state and selection are sampled roughly every 330 ms: the backend exposes no
generation for entity or declaration edits, so the host copies the shown entity's
declaration and compares a hash (the budget table and the Mods tab already follow the
backend's generations). While the Mods tab shows a mod with scripts, the page asks for the script
log once a second (`modsScripts`, answered on the UI thread from the script runtime's own lock).
Timeline scanning
is change-gated. Prefab rendering redraws when scene data, input, theme or
viewport dimensions change.

## Configuration startup

Before navigation, the host reads `theme` and seeds the document's root class.
The window stays hidden until navigation succeeds. The page requests both
Entities settings before applying either, preventing a restored selection mode
from pushing an empty selection into the editor.

Messages use `configGet {key}` and `configSet {key, valueJson}`. Values remain
complete UTF-8 JSON fragments across the bridge. Replies distinguish rejection,
persistence and session-only changes; startup recovery produces one status
message. The page never opens `config.json` itself. Format, ownership and
recovery are described in [persistent configuration](architecture.md#configuration).

## Limitations

- Committing a declaration does not recreate an already spawned editor entity.
- Revert and text undo cover unsaved edits; there is no general undo for a
  committed engine edit.
- Browser preview verifies page behavior, not engine calls, native window
  behavior or gameplay. Changes to those paths need the corresponding tests.
- A new timeline is found by comparing the timeline list before and after its
  paste: the backend does not report the pasted entity's ID.
- Timeline canvas layout is not saved: node positions and unconnected event calls
  last only for the session, because stock timeline JSON has no field for them.
- The File menu answers in browser preview with the default path pair, so the
  readout and layout can be checked outside the game. Load and Save As are inert
  there and report preview only.

Rawmap saves capture the live map and destination as one queued request. The
frame checks editor state and the load generation before serializing; a new
map can reuse the same pointer. Save Rawmap resolves its destination in the
backend rather than sending a path from an earlier page status. Neither a
refused save nor a cancelled request falls back to another map on disk.
