# Capabilities

What the clone does, grouped by kind. This is the user-facing feature inventory; for how the pieces
fit together see [`architecture.md`](architecture.md), and for the intentionally-faithful quirks
see [`fidelity.md`](fidelity.md).

Snapmap+ activates only in SnapMap (`+com_gameType 1`). You can leave it installed
while playing Campaign or Multiplayer, including with Campaign mods. In those
modes it only forwards controller input. The companion window, editor features
and mod sync stay off.

## Grid Room dimensions

Classic and modern Grid Rooms expose independent XYZ dimensions in DOOM's native
Module Properties panel, including Blueprint X. Fixed-size doors, connected
branch translation, built-in lighting, collision and navigation follow the
resized shell. Authored objects retain their module-local transforms. Values
clamp to doorway minimums and placement-dependent world limits. See the
[Grid Room instructions](https://www.snapmapplus.com/snapmap-plus-guide.html#resizing-grid-rooms).
Maps using resized rooms require Snapmap+ on the player's PC.

Every built-in room light (the probe, the modern room's five fill lights and
its ceiling light, the classic room's light) scales per axis with the room:
origins about the room center, coverage along each light's own axes, height by
the interior below the ceiling, and the ceiling light keeps its stock clearance
under the roof (at most a quarter of the height). Distance cutoffs grow with
the largest ratio and never shrink; intensity and color are unchanged. A resize
in the editor and a later map load or Play compute the same values from the
installed room declaration.

A size edit changes only the axes you changed. When the world limit stops an
axis, the panel shows the value that fits and a toast names the axis, the
limiting module, the coordinate it reached and the limit; a refused edit says
why in the same toast, and "Room size not changed: ..." on the console. A room that
already extends past the limit (a lowered cvar, an older map) can still be
shrunk. `sh_gridsize` resizes the selected room from the console through the
same path.

Play divides the map into world areas, culling cells at most 512 units wide
on X and Y, and DOOM refuses to load a map with more than 8192 areas or 8192
area nodes (on its own, its loading screen then never returns; Snapmap+ stops
the loading screen and returns to the menu with DOOM's error). A single modern room
reaches that at about 32768 x 32768. Snapmap+ counts the areas when Play
builds the map: a map that fits keeps DOOM's 512-unit areas exactly, and a
larger one is built with the smallest coarser size (1024, 2048 and so on)
that fits, so oversized rooms load. A map too large even for the coarsest size is
told in the editor, before Play, as soon as an edit makes it so: a toast ("Map Too Large")
says how many world areas it needs and that it must be made smaller. Coarser areas mean coarser visibility
culling, so very large maps draw more of themselves each frame. The log names
the size Play uses when a map is opened, on each Play and after a resize that
needs a coarser size. On a build where the size cannot be changed, a resize
that would cross the limit is cut back on the changed axis to the largest
size that loads instead.

TAB from Blueprint places the Object Mode camera by dropping straight down
from the top of the map onto the hovered spot. DOOM gives up when that drop
crosses more than 18364 units of empty space, which a room taller than that
always contains: you landed under the tall room's roof, or, for a module far
below its roof, back at your last Object Mode position, often inside the
tall room. `object_entry.c` lets the drop cross the whole map height, so TAB
lands on the floor under the cursor. Maps with stock-height rooms behave
exactly as before.

## Map rendering

DOOM's native Settings > Properties panel includes a per-map Unlock View
Distance toggle on the Snapmap+ tab. Off is the unmodified game: each
environment keeps its own far clip and fog, so modules, Set Environment and
Player Set Environment nodes and campaign environments decide them. On sets
the far clip to 200000, the largest the game accepts (not an infinite one), in
the editor (every camera, Blueprint included) and in Play. In Object mode it
also clears the Default room's distance fog so you can see the far wall.
Choosing an Environment FX previews its authored fog, colour and lighting.
Play keeps the map's authored fog, including Set Environment effects. With the
toggle off, a Default room uses the native 60000-unit Object-mode clip and
darkens beyond 32000. The ordinary Default room in Play clips at 8192.
The editor's own camera cvars are
not touched. Apply commits the draft to the map and marks it modified: On
is saved in the map's own Snapmap+ data (one extra section of the map file that
the game ignores, never a map variable); Off saves nothing, so a map with
nothing else of Snapmap+'s saves exactly as the unmodified game writes it. The
settings never appear in the editor's Toybox variables list. Maps saved by earlier
Snapmap+ builds with a `smp.render.v1` variable are refused at load with a prompt to run
the installer; the current decoder accepts only the `4;0` toggle value. Both editor
playtests and direct saved-map loads use it, with bindings for OpenGL and Vulkan. Fog is
not a map setting. See the
[view distance guide](https://www.snapmapplus.com/snapmap-plus-guide.html#unlock-view-distance).

## Map bounds and Blueprint zoom

The native Settings / Properties panel gains a third category, **SNAPMAP+ MOD
SETTINGS**, for built-in mod settings (`settings_tab.c`). It owns the panel
hooks and keeps each registered group's map-owned draft, committed by native
Apply and discarded by Cancel or Revert. When the category cannot be installed
the groups appear first in category 0, or last if the row injection site is
missing too.

**Unlock Map Bounds** (`map_bounds.c`) is an on/off row (a native toggle row,
`sh_settings_tab_add_bool`). It is saved in the map's Snapmap+ data
(`1;32671`), like Unlock View Distance: on writes the 32671 ceiling, off saves
nothing, and the decoder accepts only `1;32671` (earlier `smp.bounds.v1` maps
are refused with the installer update prompt). A map that sets it raises
`snapEdit_environmentModuleBounds` and `snapEdit_cameraDistanceLimit` to that
value and scales `snapEdit_minBlueprintFloor` / `snapEdit_maxBlueprintFloor` in
proportion, from map load (editor, Play, or a direct saved-map load) until the
next load restores the values captured before the first override. Values clamp
to 16000..32671: assembled collision and navigation use signed 16-bit world
coordinates and navigation reaches 96 units past a module. Unmodified clients
recompute module validity from their own 16000 limit, so maps using the wider
space require Snapmap+. Native maps never gain the variable. See the
[map bounds guide](https://www.snapmapplus.com/snapmap-plus-guide.html#map-bounds-and-blueprint-zoom).

`editor_zoom.c` raises the Blueprint zoom-out to 2.75x by default (range 1x to
4x) on every map, enough to show the whole map square from above (the camera
sees about 0.40 x its height to the top and bottom edges at 16:9): the free
orbit camera's height limit (native
`snapEdit_cameraDistanceLimit`, or the unlocked map bounds when larger), its pan
range and the sky view's limit are read from Snapmap+ values instead of the
engine constants. In Blueprint frames the editor forces r_zfar while the
environment blend writes the map distance back. Both are raised to the same
Blueprint far plane, 33000 times the zoom ratio: the editor's two 33000 loads
read the Snapmap+ value, and the blend's maxViewDistance read
(`map_render_native.c`) asks `sh_editor_zoom_far_plane()`, which applies it under
the editor's own condition. Above the 33000-unit editor environment volume the
blend stops writing, so the editor's write alone keeps the floor in view; if
that write cannot be redirected, the height stays below 32000. Elsewhere the far
clip is unchanged. The editor environment volume (`snapEdit_environmentFogBounds`,
built once with the editor render world as a +/-33000 environment area and a
32768-scaled `_unitCube`) is sized at install for the highest reachable camera
(130684: the ceiling bounds 32671 at scale 4) to a half-size of 134768 (the native 33000:32000 margin), so the camera never looks through the cube's thick blue fog and the
environment blend keeps running; without that patch the height stays inside the
native volume. When map bounds change, the Blueprint ground plane (the faint
grid, a `_unitSquare` scaled to the module bound when the editor is set up) is
rescaled in place. Module hover and selection trace a ray of
`snapEdit_modulePickingDistance` (50000) from the camera; both of its loads read
a Snapmap+ length instead, 50000 x (far plane / 33000) (137500 at native
bounds, about 280770 unlocked), so a module the camera can see can be picked.
Client-side only; no map data changes.

## Mods

When you open a local map or export a map or prefab as a ZIP, Snapmap+ can
recover missing cached mod content from your installed copy. The installed mod
must still contain everything the map or prefab uses. This includes a mod a map
uses throughout the level even when it has no placed objects. Complete cached
versions keep their original contents.

Opening a local save or rawmap during startup waits for the installed mods to
finish indexing before the editor resolves the map's content.

When Play uses only part of a mod, the level builds templates for the private
entities that selection supplies. Other objects from the same Toybox can stay
available in the editor without loading their models during Play.

A mod is a folder in `%LOCALAPPDATA%\snapmap-plus\mods\` holding `mod.json` and folders named for what the
files in them are (`materials/`, `images/`, `meshes/`, `collision/`, `animations/`, `effects/`, `entities/`, `sounds/`,
`scripts/`, `native/` and the rest; the table is in [the author's guide](authoring.md)) of already-cooked
idTech 6 files. Converting assets from other games is Doomforge's job, not this product's. Each mod has a
salt, eight letters and digits it is given once, the first time Snapmap+ sees the folder, and you never
write it: a name in the mod's texts that begins with one of its folders is the mod's own
(`materials/crate_glow`), every other name is the game's, `native:` before a name says it is DOOM's
when it begins like one of your folders, and a strings key of yours is written plain (`imp_blue_name`,
referenced `#str_imp_blue_name`). Write one flat table of keys and text in `editor/strings.json`, or under `strings` in
`mod.json` when the mod has no `editor/` folder. Players see the same text in every game language.
Existing catalogs and published mods still load. String references also resolve when their capitalization differs from the catalog. When the engine is handed the mod, its names are under `mods/<salt>/` and
its keys are `<salt>_<name>`; nothing in the folder carries the salt. A key the game
or Snapmap+ already defines (`snapentity_demon_baron`, referenced `#str_snapentity_demon_baron`; or a key of
another prefix written whole, `#swf_guis_bfgmarq3`) is
a string edit instead: it keeps its name in any mod, the Mods tab lists it as "Changes the text of N
game strings", and it applies where the mod's other edits apply (an editor-tweaks mod's in your
editor, any other mod's in the maps that use it). The folder's
name is yours and you can rename it at any time. A stock file
the mod replaces is derived from its path (the bundle's `shadows`). A shadow may keep a name the stock text already carries and the game ships
without (the stock hands model names six animations no archive holds): the builder reports it and
does not refuse, since the engine already tolerates those names.

To change a game file, put your edited copy of it at the game's own path under `native/`; `mod.json` says nothing
about it. The builder records what your copy changes against the game's text (fields set and removed,
list entries, named entries such as an AI graph or a body clip, added rows) and the build log says
"edits <path>: N operations". The copy itself is never served: a map that uses the mod gets the game's
text with your edits and those of every other mod it uses, so two mods that add to one list or one
body both apply. A copy that differs from the game's only in line endings (CRLF or LF, a final newline)
is the game's own file and is borrowed, not edited. A copy that does not read as a decl is refused with
the line it stops at. A binary at a game name with other bytes (a model, an image) replaces the game's file,
in the maps that use the mod only; a binary identical to the game's is not needed, and the build says so. A file
in `native/` at a path the game does not hold is the mod's own and is refused with the folder it belongs in. Shader files are the exception to all of this: Snapmap+ serves all DOOM campaign and SnapMap shaders
automatically and ignores leftover shader/renderprog files in mod folders (a `programs/` folder, `decls/renderprog/`,
and the shader paths under `native/`), so they never stop a build and are never served in place of DOOM's. A material that names a shader only the campaign ships
brings the shader's whole program along from the player's install (its decl, compiled files and
permutations), so a mod of just that material works. Mods you download or import are never refused
on their files. A map whose mods need Snapmap+ features records the version it needs.

- `mod.json` holds your settings and a permanent ID that Snapmap+ assigns on first scan. Each build records
  file hashes, dependencies and its result under `.build/manifest.json`. Everything else in
  the file (name, description, author, homepage, strings, requirements, hud, companions,
  animation_events, attachment_tags, any key of your own) is never reformatted or reordered. A mod has no version: a `version` you write is kept
  like any key of your own and means nothing to Snapmap+. A mod folder in a recognized earlier format shows the installer prompt. Files beside `mod.json` (a README,
  notes, `desktop.ini`) are ignored and never carried. A mistake in `scenes` or `hud` fails the
  build with a sentence naming the block. When a mod brings campaign content into SnapMap, the
  builder sets `g_useResourceBlackList` and `g_useImageBlackList` to 0. The mods folder holds your mod folders and `snapmap-plus.json` (publish claims, links and mod IDs). Shared map downloads and engine-ready files live beside it under `cache/`.
- A mod's identity is its salt: eight characters the product writes once into `mod.json`. The
  folder name is yours; rename a folder any time and it stays the same mod. A folder you drop into
  `mods\` with a `mod.json` of your own (no `snapmap-plus` part) is a new mod: at the next Refresh
  (the Mods tab's button, `sh_mods rescan`), or the next start, it keeps its name, gets its salt
  (written into `mod.json`; no file is moved or rewritten) and is built. A copy of a mod folder is a new
  mod: the folder that held the salt keeps it (else the one created first) and the copy gets its
  own, with one line saying so. A folder named like another mod's salt is refused until renamed.
  A new folder whose `mod.json` already names a salt (`"snapmap-plus": {"format": 2, "salt":
  "<salt>"}`, as an outside converter such as Doomforge writes it, its binaries naming that salt)
  keeps that salt and is built; when another root folder built earlier holds the salt, the copy
  rule applies.
  A folder whose files or `mod.json` changed is built again at the next Refresh; a build that fails
  shows its cause and the mod serves nothing until it is fixed.
  The rescan (the Mods tab's refresh, `sh_mods rescan`) also brings what changed into the running
  game: every decl whose served bytes changed, and every served decl that inherits from it, is
  parsed again, and changed models and images are reloaded in place, so an edit to a mod's FSM,
  entityDef or animWeb applies at the next Play without a map reload or a restart. New, changed
  or removed Toybox rows appear or disappear in the open editor's ADD OBJECT browser at once (the
  palette is rebuilt, unless an entity or wire is held), with new `strings` names, and new decls
  of a mod already in use are registered. During Play the changes wait for the return to the
  editor. New names of a mod no map has used yet register when a map that uses it loads, a changed
  movie applies at the next map load, and a changed animation is reloaded in place at the next map
  load (with the md6Defs and animWebs that name it). A sound bank whose bytes changed under a name
  the game already loaded, a changed skeleton and other raw files besides models, images and
  animations, or a stock decl no mod serves that inherits a changed one, need a restart. A decl
  name a mod no longer carries stays registered until the game restarts, since the engine cannot
  unregister a name, but nothing serves it. Two builds
  of one mod played in one session each get their own animations, models, images and decls at
  their map load, with no restart. A shadow a newly installed mod adds for a decl, model or image the game already holds is
  treated like a changed one and takes effect the same way. Toybox rows a rescan adds or changes
  keep what their editor previews name (a private md6Def and its poses, an `fxInfo` FX, an
  attachment's model) for the rest of the session, as rows present at startup do, so Play and the
  return to the editor after an in-session install behave as after a restart. Whatever a mod's
  object the session keeps holds (a pickup's animations, a model's mesh and skeleton) is kept with
  it, also when the map's own load created it before the mod was activated, so the first Play
  after a map was opened in the editor no longer frees it. The same holds for what the mod's
  objects found already loaded from the map open before: reloading a map or adding a mod to it
  while the editor is open no longer crashes the next Play. Everything a mod's objects use is kept
  with them for the session, whenever the game loads it, so Play after Play never finds a freed
  model or material; what the map's own memory holds is left for the next load to recreate whole.
  A mod prop's model is loaded for the session while the mod serves it, so a Play in a map that
  does not use the mod no longer turns its rocks and other props into black boxes in the next map
  that does.
  The rescan's result
  and the backend log's `MODS: refresh:` lines say which applied.
  `sh_mods build "<folder>"` does it at once; `sh_mods install "<folder>"` copies a folder from
  elsewhere into `mods\<its name>\`, verifies it and makes it available at once (a folder never
  built gets its salt there, as its first scan in `mods\` would, and the source folder is only
  read); given a folder without
  `mod.json` it installs every mod folder found below it, with one rescan at the end. `sh_mods list`,
  `sh_mods verify` and `sh_mods status` report what is installed, whether its files still match,
  and what it serves. The Studio window's Mods tab runs the same actions and shows what the open
  map needs (see [The Studio window](#the-studio-window)).
- A mod file that is an unchanged copy of the game's own content is not uploaded (an install keeps
  it in the folder, as every file of the folder): the bundle names it as a stock pointer to the installed file (any archive, the `.patch` store
  included, or a loose file such as a `.pages`), and it is read from your install when the game
  asks for it. `sh_mods build` and `sh_mods install` say how many files are installed content; the
  Mods tab shows them as "from the installed game". A player whose game lacks that content, or holds a different revision
  of it, is told so and the mod is not installed.
- A mod that borrows campaign or multiplayer content brings along everything that content needs. SnapMap loads
  only its own archive, so when a mod's decls name a declaration, model, mesh, skeleton, clip, effect, screen,
  table, shader parameter or image that only the base-game archive holds (including dependencies reached back
  through a SnapMap declaration), the build adds it, and whatever it needs in turn, as a stock pointer from
  your install. Nothing
  is copied or uploaded; the build notes "N game files borrowed for completeness". The set is
  worked out again on every build, so what nothing needs any more is dropped, and a mod brings its
  own even when another installed mod already points at the same files.
- A mod's models are kept whole. For every model a mod serves, the build reads the skeleton name
  from the model's mesh and records that skeleton and its default animation beside the mesh, so
  the game keeps all three for the session together and never finds a model whose skeleton was
  released. This also covers a model that inherits its mesh from another model.
  Entering Play only reloads preview models whose files the active map can serve.
- Installed mods are served after the product's own files and before the game's archives. A mod's
  editor rows appear in the palette when the editor is first opened, and a Refresh or install
  adds, changes or removes them in the open editor (`sh_mods palette rebuild` does the same by
  hand). A mod that fails a check is skipped on its own with one logged reason; the rest still load.
- A map serves exactly the mods it uses, at the build it was saved with, then the game: while a map
  is open in the editor or played, a mod it does not use serves nothing in it, and one mod never takes
  precedence over another. A map uses a mod when it places something the mod provides or when the mod
  was added to the whole map (below). Opening the map brings the mod's replaced player definition, HUD
  movie or material in (decls are parsed again, models and images reloaded), and leaving it for the
  hub, or opening a map that does not use the mod, gives the game's own files back. In the editor, and
  with no map open, a mod the map does not use still offers its Toybox rows and everything under
  the mod's own names (placing one makes the map use the mod at the next save), never its replacements; in
  Play it offers nothing. Only a mod the open map declares applies its requirements (its cvars and
  console lines), in the editor, in Play and with no map open: a mod that adds Toybox rows registers
  them without its requirements until a placement declares the mod, then its requirements apply and
  what was read without them is read again. A mod that
  replaces something the editor itself uses (an editor settings, palette or property-inspector decl, or
  the editor's own movies: the editor tweaks) applies in every map, with one log line. When several mods a map uses
  replace the same file with different bytes, the one whose needs the map's mods satisfy, then the
  bytes most of them carry, then the first in the map's list serves, with their list entries combined
  (the encounter conductor, the player body's event rows); the order you installed them never
  matters. Opening the Settings screen from the editor's Start menu keeps
  the map's mods applied. `sh_mods status`, `sh_mods doctor` and `sh_mods map` print whether each mod
  is active in the open map, and `sh_mods doctor` prints which mod serves each replaced
  file for the open map. A published map played from the hub keeps its mods applied until the next map
  opens.
- A placed weapon pickup brings its use component and referenced inventory content.
  Its custom weapon family can appear in both the editor's weapon properties and an
  active mod's changes to a stock weapon. If a generated Toybox tile refers
  to a missing inspector, the build identifies the affected tile and inspector.
  Direct pickups can expose their pickup style in Properties. The builder reports
  spawner-only controls copied onto a pickup.
  Spawn Weapon and Loadout can also offer a mod's pickup of a stock inventory weapon.
  Player Loadout can pair a family-less weapon with another weapon in a separate slot.
- Every game file a mod edits is generated per map from the game's text and the edits of the mods
  the map uses: the encounter conductor's demon list (the spawn-type numbers assigned per map, so two boss
  packs never collide), the player body's clips (two packs that add rows to one clip both keep them), the
  player entity, weapons, AI FSM states, whitelists. Identical edits merge and additions combine. When two
  mods a map uses set one field to different values, the map's choice (`sh_mods choose "<game file>/<path>"
  "<mod name>"`, the mod named by its name or its folder, which applies now and is saved with the map's next save) decides, else the first in the map's list, with one log line.
- A saved map records each mod a placed entity needs in its Snapmap+ data (one `snapmap-plus`
  section of the map file, never a map variable, so the Toybox variables list shows only the
  author's own), and the next load activates exactly those mods. A map saved by an earlier build
  of Snapmap+ in a shape this one does not read is refused with "This map was saved by an earlier
  Snapmap+; run the Snapmap+ installer to update it." and its file is not changed.
  Toybox rows, modules and encounter demons make a mod placeable. A placement or asset reference
  brings the shared changes automatically, including native edits, scripts, settings and strings.
  Deleting the last reference removes those changes and the mod's row. For a gameplay mod with
  nothing to place, **Apply to map** (`sh_mods map add "<mod folder>"`) adds the `map` root.
  Save or publish to keep it. **Remove from map** takes it out again.
  Snapmap+ reads these rows from the map before passing its JSON to the engine.
  Publishing uploads the map's mod content. Rawmap and prefab ZIP exports carry their pinned units
  and files for offline sharing.
- Share a rawmap that uses mods as a `.zip`. Saving as JSON writes a companion `<name>.zip`
  (by default `rawmap.zip`). Saving directly as ZIP writes the export at the chosen path.
  It contains `<name>.json`, the units for the placed objects or whole-map mods
  (`units/<hash>.json`, each named by the SHA-256 of its manifest) and the files they carry
  (`files/<sha256>`), byte for byte; a mod of yours that is not built on this computer, or content of a
  downloaded map that is not all here, refuses the export. One toast and one console line say to
  share the `.zip`, which carries content a standalone `.json` omits. **Save
  Rawmap As...** offers `.zip` first for such a map. Opening a `.zip` (**Load Rawmap...**,
  `sh_rawmaps load`, `sh_mods import`) puts each unit and file it carries into the content cache
  (each checked against its name; nothing is installed in your mods folder), and the map opens, its
  objects served from that content as a downloaded map's are. A `.zip` saved by an earlier release
  (one that carries whole mod folders) is refused: "This export was saved by an earlier Snapmap+; run the Snapmap+ installer to update it."; a refusal in **Load Rawmap...** (a prefab's export, an
  earlier release's `.zip`) is also written to the console ("The rawmap was not loaded: ...") and
  the logs. **Load Rawmap...** and **Save Rawmap As...** each open in the folder last used for them
  (`dialogs.rawmap_load`, `dialogs.rawmap_save` in `config.json`), the rawmaps folder
  (`%LOCALAPPDATA%\snapmap-plus\rawmaps`) the first time. A rawmap's content is here before the map opens: when
  its rows name content the mod store holds, the game gets it with no question, as for a My Maps map
  (the progress line reads "Getting this map's mod content: ..."), and opens the map; a row that
  names no content and whose folder is not on this computer opens the map with its objects standing in, as below.
- Publishing a map that uses mods uploads what those mods give the map to the mod store first, so
  other players can get it: the map names each placed object's unit (`modunit.h`: the files that one
  object needs from its mod, named by the SHA-256 of its manifest; see
  [Units](architecture.md#units)), and only the units the store does not hold already are sent, of
  any size (a file larger than one request, 95 MB, goes in parts, and a publish that was cut off
  sends only the parts the store does not hold yet). The publish is held at Publish while Snapmap+
  works out what the store lacks ("Preparing this map's mod content."). When there is something to
  send, the game asks "Publishing uploads 212 MB of mod content that the mod store does not have
  yet. Publish?"; No ends it and nothing is published, and Yes uploads with the editor's progress
  line ("Uploading mod content: 84 of 212 MB.") and then publishes. Nothing to send asks nothing.
  The first publish makes this computer's publishing key, which signs what it uploads and claims
  (it is kept in `%LOCALAPPDATA%\snapmap-plus\publishing\`), with the SnapMap account name the game
  shows as signed in. The Snapmap+ window then offers once to save a backup of it, and **Settings >
  Workshop & Publishing** has **Save backup...** and **Restore...**: a `.snapmap-plus-key`
  file sealed with a passphrase, which brings the key back on another computer so the maps it
  published can still be republished and unpublished (the earlier key stays, for the maps it
  published). If an object cannot be built, or its content is missing from both this computer
  and the store, publishing stops. Restore the missing mod or remove the object and try again.
  Content removed from the store must also be removed from the map.
  Before the map is published, the store is asked to keep its content under a provisional claim,
  and the map is published only once the store agrees, so a map is never public without its
  content. A busy store is waited out for two minutes; after that, or when the store cannot be
  reached, the map is not published ("The map was not published: the mod store could not be
  reached."), and so it is when Snapmap+ cannot write its own record of published maps. A publish
  stopped or cancelled after that releases the provisional claim (at the next start when the store
  does not answer). A map over the map service's 10 MB limit, its Snapmap+ data
  counted, is refused before anything is sent (any map that carries Snapmap+ data: mods, settings
  or navigation). A published map that needs Snapmap+ (a mod row, or a Snapmap+ feature: a resized
  module, AI navigation, an actor placed directly, DOOM campaign content SnapMap does not offer)
  carries the search tag `mods`, written into the map's tags by the publish's own save when it is
  missing, and its description begins with the line `Needs Snapmap+: snapmapplus.com` (written once),
  because players without Snapmap+ cannot play it. A map with neither publishes as you wrote it.
  Campaign content a map names travels as stock units: pointers to the player's own DOOM files,
  checked by hash, so a player whose files differ sees only that object as a stand-in
  (see [Stock content](authoring.md#stock-content)). PLAY opens ordinary Bethesda.net maps directly. Maps that pin
  campaign assets prepare those assets from the player's DOOM installation.
  Once the map is published, its content is claimed for the published map and the provisional claim
  is released. A claim the store could not take is retried every time DOOM starts ("The map is
  published and its mod content is in the mod store; Snapmap+ finishes linking them the next time
  DOOM starts."); a refusal that would recur, such as a publishing key that has used all of its
  storage on the store, is asked again a day later and said once. A start also settles any
  provisional claim a publish left (a crash, or a publish the game did not finish): it reads your
  published maps, claims any that lacks its content, and releases the provisional claim only when
  the whole list was read, every map in it is accounted for, and the claim is at least ten minutes
  old. A publish still in progress keeps its claim. If the store lost a unit, Snapmap+ can send
  it again when this computer still has its files. Unpublishing in the game queues the release
  of both the map's claim and any matching provisional claim immediately. Deleting a map from
  My Maps leaves its published copy available. Snapmap+ can release that copy's claim only
  once the publish is ten minutes old and the game's full listing confirms it is gone.
  The console command `sh_mods release "<published item id>"` releases the
  claim stored for that map and `sh_mods retry` retries the claims and releases that were queued.
  A published map over the limit cannot be copied to My Maps. A published map you copy to My Maps
  fetches its content in the background, so the kept map opens offline.
- A published map carries the units of what it uses, never a whole mod: each object it places, each mod
  file an entity names without placing its object, and for each mod the one unit of what the mod changes
  for the whole map (its edits to game files, its map-wide scripts, its requirements). A player gets only
  what the map needs, and what this computer already has (the same unit from a mod you installed, or
  from another map) is not downloaded again. Two maps that use the same unit share one upload.
- The store the product talks to is the `mods.store` setting (default `https://api.snapmapplus.com`;
  https, or http only for a loopback host). A change applies to the next request, not the next launch.
- A mod is its salt, eight characters in its `mod.json`, never its folder name, which you may
  rename at any time. Installing someone else's Workshop folder as your own mod assigns a fresh
  salt. Your own folders sit at the root of the mods folder, one build per mod. The
  content of a map that came from elsewhere (a published map, a map or prefab ZIP) does not: its
  units are kept in the content cache (`cache\content\`), which **Settings -> Mods** summarizes and
  clears via **Clear cache** (keeping content pinned by My Maps, Downloaded Maps, rawmaps, and Prefabs).
  Open **Workshop** in the Mods tab. **Subscribed**, **Browse** and **This PC** keep Check for updates
  beside Close. Subscribed shows updates and mods that need attention. Its More menu includes
  Unsubscribe, which shows the maps and objects affected before you confirm. Browse shows covers
  and up to three tags. Open a mod to see all tags and step through its gallery with the arrow keys.
  This PC links the computer to your account and opens publishing key settings.
  The Workshop offers one current download per mod. A new subscription downloads automatically.
  Once installed, a newer release appears under **Subscribed** with an **Update** button. Checking
  downloads only the listing. Update reuses unchanged files and applies in the menus or editor.
  During Play or in a lobby, the new files wait until you return.
  Your copy in mods takes priority. Snapmap+ keeps the subscription and removes the duplicate
  Workshop folder. Move your copy out and the next check downloads the current release.
  Snapmap+ reads matching files directly from installed mods and active Workshop releases.
  Clear cache removes redundant copies and keeps the files saved maps and prefabs still need.
  Publishing a map does not reserve local cache space. If a Workshop listing disappears, subscribers
  keep their active release. A republished mod can start again at release 1. Unsubscribing removes
  the subscription's folder and checks for unused cached files.
- Choose **Publish to the Workshop** or **Publish update** on a ready mod. Review the name
  (required, up to 100 characters), description (up to 500) and optional `tags` from `mod.json`.
  When updating, an empty description or tag list can come from the published listing until you
  edit that field. Pick categories or type a tag and press Enter or comma. Snapmap+ trims whitespace,
  lowercases letters, turns runs of spaces and underscores into hyphens and removes duplicates.
  Use up to 12 tags of 1 to 32 letters, digits or hyphens, starting with a letter or digit.
  For example, `"tags": ["props", "sound-fx"]` is a top-level field. Add up to eight screenshots
  and select one to make it the cover. Publishing saves edits to the local `mod.json` and rebuilds
  the mod before uploading. Listing changes can be published even when the files are unchanged.
  Unpublishing a map automatically purges its cached published-map entry and sweeps unused content.
  Deleting a map from My Maps or Downloaded Maps unpins its saved copy while keeping its played online
  cache warm until **Clear cache** runs. Nothing reads or writes `mods\maps\`, where earlier versions
  kept the mods of downloaded maps; "maps" stays a reserved name at the top of `mods\`, and a mod
  folder given by hand inside it is refused with "This folder is in the "maps" folder of your mods, where earlier
  versions kept the mods of downloaded maps; this version does not read it. Move it to the top of
  your mods folder and press Refresh". Where a map finds its mods is part of its rows: a row that
  names units (content that came from elsewhere) plays from the content-cache composition of those
  units only, whatever you have installed; a row of your own map (it names no units and no build)
  plays with your root folder of the mod, whatever build the map was saved with; when that folder
  is not on this computer the map opens with that mod's objects standing in for it, as below. A map
  copied to My Maps gets the content of its rows in the background.
  With no map open only your root folders offer Toybox rows, each ready with its required console
  settings; a map's content serves only for the map that declares it. `sh_mods doctor` lists one row per
  build under the mod. A folder in an earlier shape, or whose build failed, serves nothing, and the
  Mods tab shows the build error or the installer prompt.
- A mod you install (the Mods tab's install, `sh_mods install`) lands at the top of `mods\` under
  its own folder name (` (2)` when taken); a build you already have is not installed again, and a
  second folder of a mod you already have becomes a new mod with its own salt. A map or prefab ZIP
  installs no mod: its content goes into the content cache.
- Playing your own map from My Maps uses your own mod folders: a row whose mod one of your
  folders builds follows that folder's current build, and nothing is downloaded for it. A
  published map, yours included, plays exactly the content its rows pin. Nothing installed is
  replaced, and nothing is ever refused for "same version, different files".
- Playing a published map (or a My Maps map) whose rows name content no installed folder or
  content-cache entry provides gets that content first, with no question: after one console line per
  mod ("This map uses Hell Guards, which is not installed." or "Hell Guards is installed but does not
  provide hell_guard_combo_enc, which this map uses."), the game's own progress line reads "Getting
  this map's mod content: Eternal Demons (2 of 3), 84 of 212 MB.", updated in place every two
  seconds, and the map starts when it is here. Each unit is checked against the hash the map names
  before anything serves, and up to four units download at a time. Nothing in it can be cancelled
  or approved; leaving the lobby or starting another map stops it, and what arrived is kept for
  next time. What cannot be had does not stop the map: the objects stand in for it (they keep their
  place, their wires and their saves, and show as labelled bounds), and one notice says why, for
  example "This map is playing without the Tyrant from Eternal Demons, which is not on this
  computer. Connect to the internet and open the map again to get it." (offline), "...: the mod
  store could not be reached. Open the map again later to get it.", "..., which is not in the mod
  store yet.", "..., which was removed from the mod store.", "..., which needs a newer Snapmap+; run
  the Snapmap+ installer to update." or "..., which needs a different version of DOOM's own files.".
  Playing a My Maps map offline works the same way: what is on this computer plays, the rest
  stands in. With "Play Maps Whose Mods Include Scripts" turned off in **Settings > Editor**, such a map
  is not played: "This map's mods include scripts, which you turned off. To play it, turn on "Play
  Maps Whose Mods Include Scripts" in the Settings menu of the Snapmap+ window." The check runs once the content is here, so what arrived stays on this computer; your own
  maps always play. A rawmap or prefab ZIP whose units include scripts is refused at import with the
  same sentence while the setting is off, and nothing is brought in; a rawmap imported with its content
  while the setting was on does not open again once it is off, with the same sentence. Joining a
  co-op lobby whose map's content comes from the mod store: you stay in the lobby while it
  downloads, the host sees "Waiting for this map's mod content: Sam 40%." and the host's Start waits
  until every player has it ("The match starts when every player has this map's mod content."). A
  player whose content cannot all be had leaves the lobby with one sentence and can join again
  later. When the party disbands during a download, the wait closes and any completed files stay
  cached. A lobby that replays the same published revision keeps its map content between matches.
  Joining still works with mod scripts turned off. If the host's map includes downloaded
  scripts, a message on the HUD and in the console tells you they are off on your computer.
  Content downloaded for Play does not add objects to the editor's Toybox.
- A row that names no content is a mod that follows its author's own folder (a map of your own, a
  map saved before its content was sent to the store, or a rawmap). No guard stops such a map from
  loading. If that folder is not on this computer the map still opens: the objects of that mod stand
  in for it (they keep their place, their wires and their saves, and show as labelled bounds), and one
  sentence says so, for example "This map is playing without the Tyrant from Eternal Demons, which is
  not on this computer." A folder that is here but no longer has an object the map places gets that
  object stood in beside the folder (the folder's own objects are untouched): "This map is playing
  without the Tyrant from Eternal Demons, which your folder of the mod no longer has." A mod the map
  uses as a whole (it places nothing of it) whose content is not here loads without it ("This map is
  playing without Eternal Demons, which is not on this computer.", with " Connect to the internet and
  open the map again to get it." for a published map's mod). The only refusal left is for a mod that
  places objects whose stand-ins could not be written: "This map was not loaded: Snapmap+ could not
  write the stand-ins for its mod content that is not on this computer. Free some disk space, then
  open it again." (the editor: "This map was not opened: Snapmap+ could not write the stand-ins for
  <mod>, which is not on this computer. Free some disk space, then open it again."). Each row of a map's
  Snapmap+ data may carry `"labels"`, the name each placed object has in your Toybox, so the notice
  names an absent object as its author named it. A prefab whose mods are not on this computer is not placed: "This prefab was not placed: it
  needs door-kit, which is not on this computer. Ask its author for the prefab's .zip export." When
  Snapmap+ runs out of memory preparing a mod's content, the map is not loaded and says "The mod
  content of Eternal Demons could not be prepared: ...".
- My Maps, rawmaps and prefabs use the mods installed on this computer, including when you load
  a ZIP. Snapmap+ follows the author's renames. Retired objects become selectable Unknown objects
  in place. Wires to unsupported inputs are removed. Missing materials reset and obsolete selections
  disappear. A missing room stops the load and names the room. The editor shows a brief notice when
  a recorded version changes or something is retired. Saving records the changes.
  With no installed copy, a local map keeps the original names behind temporary stand-ins and a
  shared ZIP can still use its included content.
- Published maps and co-op lobbies play the exact content chosen at publication. A Workshop update
  leaves that content intact. Your installed files can supply matching bytes.

- For an earlier native save in My Maps, run the installer and open the copy it lists under
  `rawmaps/Updated saves/` with **File > Load Rawmap**. Choose **Save As** in DOOM to create
  a playable native save.

- A mod can carry cooked Flash movies (`.bswf`, with their `.bimage` atlases) in
  `movies/`: a replacement for a stock movie is your copy at the game's own path under `native/generated/swf/`, a new movie lives in
  `movies/`. They load whenever the game asks for the movie, in the editor and in
  Play; a replaced movie the game already holds changes at the next map load, and one held since
  startup after a restart.
- A successful build records the two blacklist settings in `mod.json` when the mod brings
  campaign resources into SnapMap. Published maps carry the same settings to other players.
  When you remove the last campaign resource and rebuild, Snapmap+ removes the settings it
  added and restores any values it replaced. A zero from an older build that kept no record
  of the change stays in the file.
- A mod's `requirements` set console variables and run console commands while a map that uses it is
  open or played:
  `"requirements": {"cvars": {"<cvar>": <value>}, "commands": {"activate": ["<line>"], "deactivate":
  ["<line>"]}}`. Any cvar works at any value (a string, an integer, or `true`/`false` for 1/0; write a
  decimal as a string), as many as the mod needs; each command is one non-empty console line of
  printable ASCII without `;`, as many as the mod needs. Snapmap+ keeps no list of allowed settings or commands: installing the mod accepts them. The
  cvars are set when a map that uses the mod loads, checked again before Play, and put back to the
  value they replaced when that map closes, the mod is uninstalled or a rescan no longer finds it; the
  `activate` lines run once when the mod's requirements start, the `deactivate` lines when they stop.
  A cvar the game refuses (read-only, or settable only on the command line) or does not have is
  logged, the mod's content stays unloaded, and `sh_mods status` and `sh_mods doctor` show each
  requirement's state for that mod: live, not active for this map (also when another mod holds the
  same value), refused with the reason, or restored after it stopped. When two mods ask different values for one cvar the later
  install loses, both are named in the log, and none of its requirements apply. The Mods tab lists
  them under Console settings.
- A mod's `hud` setting chooses how the ammo panel shows a weapon: `"ammo_display": "weapon"` for a
  weapon decl lets the panel show the weapon's own capacity (the campaign pistol's infinity symbol
  and full bar) instead of SnapMap's forced number. It changes only the display and follows the mods
  the open map uses: an install, download, rebuild, Refresh or removal takes effect at the next Play
  with no restart. Two mods asking different things for one weapon leave that weapon as the game
  shows it, with both named in the log; their other weapons keep their settings.

- A scene a mod plays through a sync animation can hide the HUD for its duration with the game's
  own animation events on the player's third-person body: `ae_hideHudForContextPrompt` on the
  frame the scene starts and `ae_showHudForContextPrompt` on the frame it releases the player, in
  the mod's `player/mp/tp_body_mp.md6` event rows for that animation. In the engine the hide event
  reaches nothing and the show event only restores the campaign HUD screen, so during SnapMap Play
  the backend turns the two events into `g_showHud` 0 and 1 (the base event dispatcher); in
  the editor and the campaign they are left to the engine. A hide whose show never fired (a show row
  on a frame the sync no longer plays) is undone when a mod scene node raises On Scene Finished, and
  otherwise at the next Play entry. The log says `scene-hud installed` and, once
  per Play each way, `hidden by a scene` and `shown again`.
- A mod's scene node (a logic hexagon whose Activate input is the mod's `entities/actions/scene_play`
  row, an `idSnapMapAction_Interaction` with `IA_ACTIVATE`) plays its scene where the activating
  player stands, facing the way they look, instead of at the node: during SnapMap Play the backend
  moves the node to the player's feet with the player's view yaw before the engine starts the sync,
  and when the node raises On Scene Finished (`SNAP_EVENT_INTERACTABLE_USED`) it teleports that player
  back to where they stood, with the same view angles. An Activate on such a row from anything but a
  player (a demon walking into a trigger) is dropped, and the engine's interaction request with no
  requester, which would end Play with an engine error, is refused. Other
  interaction actions and the editor are left to the engine. The log says `scene-place installed`
  and, once per Play, `a scene node plays at`, `returned after the scene`, `dropped an Activate` and
  `refused interaction action`.
- A mod's `scenes` setting can give each of its scene nodes a second frame: an anchor, which is the
  node's own placement in the editor. The entry for a node (its `entities/...` entityDef) gives
  poses as `[x, y, z, yaw]` in the frame of the node's sync: `anchor` is the scene pose the node
  marks (where a demon arrives, facing the way the node is turned), and `player` is the player's first
  pose in the scene. Each `spawn` entity (any number, an `entityDef` and optionally its own `at` pose,
  the anchor when omitted) is spawned at the node's placement the moment the node's sync starts, the
  way the game's own spawn targets spawn (position and orientation set before the spawn chain, then
  `show`); a sync that does not start (the node is busy, disabled or used up) spawns nothing. An
  entity with an entrance animation (`spawnSettings.initialState` `AIOVERRIDE_PLAY_ENTRANCE_ANIMATION`
  and `entranceAnimPath`) plays it from there, as campaign demons arrive. With `player` the sync still
  plays where the activating player stands, with the scene's first player pose on their feet, and
  `reaim` (on by default) turns it so that the player faces the bearing toward the node the scene
  was authored with; the sync's own pull-in blends the view. `"plays": "at_node"` plays the whole
  sync at the node instead and leaves the player where they are. `return` (off for an entry with
  `spawn` or `at_node`, on otherwise) teleports the player back after On Scene Finished as above.
  A node's anchor is where it was placed in the editor for the whole Play, even after the backend
  moved it onto a player. A mod may only list its own nodes; an unknown key, a malformed pose or a
  foreign name refuses the mod's whole block with a log line (`SCENES: <salt>: its scenes entry
  ...`), and that mod's nodes then play at the player. The entries come from the builds the Play
  serves, read again at every Play, so a downloaded map plays
  the scenes of the content its rows pin. Spawned entityDefs are recorded as needs of their node, as companions are. Numbers are
  plain integers or fixed decimals. The log says `scene spawns available` once, and for each
  activation, each starting `Scene <node>:`, `plays at <player> (... turned toward the anchor ...)`,
  `plays at its node`, `spawned <entityDef> at ... with its sync`, `could not spawn`, `its sync did
  not start` and `finished; the player stays`:

      "scenes": { "entities/imp_arrival": {
        "anchor": [563.095, 16.698, 0.352, 179.998], "player": [-33.678, 0, 0, 0],
        "spawn": [ { "entityDef": "entities/entrance/imp" } ] } }

- A mod's `companions` setting gives one of its tiles its own helper entities: GUI displays, props
  or speakers that appear with every placed copy of the tile when the map plays, sit where the
  author put them relative to that copy, move with it, are removed with it, and are switched on in
  the listed order when using the tile activates its targets (`activateTargetsOnUse`). Each entry
  names an entityDef and its owner-local `origin` and `axis` (rows); `"activate": false` keeps one
  out of the Use order and `"bind": false` leaves it unbound, so it neither follows nor is removed
  with the tile. A mod may only list its own tiles (`entities/...`), any number of companions each.
  Each companion entityDef is recorded as a need of its tile, so a map that places the tile also
  registers the companions (they are the mod's own or DOOM's) and the bundle validator
  checks that they resolve. A companion can inherit a campaign declaration such as `func/gui`. Snapmap+ registers the
  supplied parent before the child when the map uses that companion. Numbers in a mod.json are plain integers or fixed decimals such as
  `-0.7071` (no exponent), kept as written in the bundle's canonical text. Nothing is spawned on a co-op client. A mod with
  companions installed while the game runs gets them at its next map load or Play, with no restart:

      "companions": { "entities/my_panel": [
        { "entityDef": "entities/screen_left", "origin": [-57.4, 80.6, 98.3],
          "axis": [[-0.7071, -0.7071, 0], [0.7071, -0.7071, 0], [0, 0, 1]] } ] }
- A mod's `animation_events` setting adds animation event rows to its own clips when they play on a game
  model, without replacing any game file. The mod writes an md6Def of its own that inherits the model
  the clip plays on and gives the rows in its `events` block, the game's own grammar, so every event
  the game has is available (`ae_attachCamera`, `ae_releasePlayerFromSync` and the rest); `mod.json`
  names that md6Def. When the engine looks for a listed clip's events on that model, or on a model
  above or below it in its own chain, and the model has none, the rows written there are used; the
  model's own rows always win. Only clips under the mod's own `animations/` can get rows,
  so no mod changes a stock clip or another mod's. A mistake never stops the mod: an entry that is not
  one of the mod's md6Defs, names no model to inherit, has no event row or lists another's clip is
  left out with one warning in the Mods tab saying what to write instead, and the rest builds. In
  Play an md6Def that does not load logs one line and its clips play as DOOM 2016 plays them.
  `sh_mods clip-events` lists the open map's rows, each md6Def's model and whether it is loaded:

      "animation_events": ["meshes/player/kill_rows.md6"]

      // meshes/player/kill_rows.md6.decl
      { init { inherit "player/mp/tp_body_mp.md6" }
        events { anim "animations/player/kill_front.md6anim" {
          event "ae_attachCamera" { frame 0 string "camera" } } } }
- A mod's `attachment_tags` setting gives the tag info for an animated attachment of its own on a game
  model, without replacing any game file. When a clip event attaches the mod's own md6Def to the
  player's body, the game reads where it attaches (the tag, its joint, position and rotation) from the
  body's md6Def, which is the game's and is never edited; the mod writes an md6Def of its own that
  inherits that body and gives the info in its `props` block, the game's own grammar, and `mod.json`
  names that md6Def. When the game finds no tag info for one of the mod's own md6Defs on that body, or
  on a model above or below it in its own chain, the info written there is used; the game's own
  info always wins. Only props under the mod's own folders are answered, so no mod
  changes what a game model attaches or what another mod does. A mistake never stops the mod: an
  entry that is not one of the mod's md6Defs, names no model to inherit, has no prop with a tag or
  gives info for another's md6Def is left out with one warning in the Mods tab saying what to write
  instead, and the rest builds. In Play an md6Def that does not load logs one line and the attachment
  fails as it does in DOOM 2016. `sh_mods attachment-tags` lists the open map's rows, each md6Def's
  model and whether it is loaded:

      "attachment_tags": ["meshes/player/human/base/tp_body.md6"]

      // meshes/player/human/base/tp_body.md6.decl
      { init { inherit "player/mp/tp_body_mp.md6" }
        props { prop "meshes/weapons/gun.md6" {
          tag "hand_r" { trans ( 0 0 0 ) rot ( 0 0 0 1 ) parent "Rhand" } } } }
- A mod's demon and the player stay in step through its glory and berserk kills. DOOM 2016 keeps a
  demon's animation on a finer clock than the player's, which drifts about 8 % apart: unseen in the
  game's own short kills, half a second by the end of a long one. While a kill whose target is a mod's
  demon plays, the demon runs on the player's clock, so the blade lands as the head is cut and the body
  falls as the camera returns. Nothing of the player changes and DOOM 2016's own kills are left as they
  are. `sh_mods sync-clock` says whether it is on and how many of this Play's kills used it.
- A mod can carry sounds: a sound decl under `sounds/` plays the Wwise
  event its name gives (`sounds/<stem>.decl` plays `play_<stem>`, served as `<salt>_<stem>.decl` and posting
  `play_<salt>_<stem>`), so it can reuse any stock sound without a
  bank, and a mod's own Wwise bank (`sounds/<name>.bnk`, which the engine is handed as
  `<salt>_<name>.bnk`; name its events `play_<stem>` and Snapmap+ renames them to the namespace; built with Wwise or
  snaphak-re's `make_bank.py`) is loaded into the game when the editor is first opened or a map
  loads, and right away when the mod is installed during a session; each map load takes the bank
  from the build of the mod that map uses, so a downloaded map hears
  the bank of the content its rows pin. Entities the mod adds can name

  those sounds (`soundShader`). A changed bank takes effect after a restart. Music, switch and
  blend containers and streamed media still need Wwise itself.
- A mod can serve a SnapMap module, including a multiplayer map's arena: a module decl at
  `map-modules/<name>.decl` with its `snapModuleInfo`, and stock pointers for the render
  model, collision, navigation, sound BSP (`.sbsp`), light grid (`.ambientsh`), occlusion tome,
  light probes and virtual texture (`.pages`) under the names the game derives from the module.
  `.sbsp`, `.ambientsh`, `.tome` and `.pages` files are accepted only as pointers to the installed
  game, never carried. A material the multiplayer map uses and SnapMap's archive lacks is pointed at
  under its own name and needs no `shadows` entry. The module has no tile in the Add browser: a map
  or a module prefab that names it loads it into its own private palette, as resized Grid Rooms
  are, and it then moves, saves and plays like a stock module. Saved maps name its mod in their
  Snapmap+ data.
- A mod can carry its own virtual-texture board (the pages a lit material streams its diffuse,
  specular and normal detail from): the members `virtual-textures/<name>_sq<N>.mega2`
  (N 1 to 16), and materials naming it with `landpagefile "virtual-textures/<name>"` and explicit mapping
  lines, on the game's own demon programs (`skinvmtr`, `skinvmtrwounds`). The board draws in full
  fidelity like the game's own, on Vulkan and on OpenGL with any graphics card; nothing of it goes
  into the game's own board and no game file changes. A board is registered for each mod the loaded
  map uses (in the editor, each mod the Toybox shows) before any of its materials is read, and
  released once the map no longer uses it. `sh_mods status` shows the registered boards.
  A board uses about 14 MB for its own page-source record. Boards can also share the 16 squares
  in one record. Snapmap+ assigns those squares automatically when the material cache has no
  independent record available. DOOM keeps occupied coarse pages resident as its texture
  budget allows and streams finer detail as the camera moves. Only a map whose boards fill
  every square of every free record is told "DOOM has no room for another mod texture board on this
  map, so <mod> draws with plain textures; a map with fewer mods that carry their own textures avoids
  this." The format a tool must write is in [vt-baker.md](vt-baker.md).
- Install or update converts recognized earlier mod folders, maps, rawmaps and prefabs in your
  library. Drop an external JSON or ZIP export onto `snapmap-plus.exe`. Keep a prefab's
  metadata file beside its JSON. Make a manual copy before accepting the migration. The summary
  names earlier maps whose original mod files are missing. Accepting makes each of those maps
  vanilla. A converted local save opens from the same **My Maps** entry with its surviving stock content.
  An earlier prefab is always converted and keeps everything it places: one whose missing mod only carried
  DOOM's own files needs no mod afterwards, and one whose missing mod had content of its own is listed in the
  Prefabs tab with that mod marked as missing content.
  [Installer upgrade details](../installer/README.md#updating-earlier-mods-maps-and-prefabs)
- A mod folder you add by
  hand is built at the next Refresh (or start). Its first scan gives it its salt, eight random characters
  written in the part of `mod.json` Snapmap+ writes; no file of yours is moved or rewritten, the folder's
  name stays yours and can change at any time, and you never need to know the salt. A folder copied in
  Explorer carries its original's salt: the folder that held the salt first keeps it and the copy gets a
  new one. Files beside `mod.json` (a README, notes) are left
  alone and never carried.
- The installer leaves the DOOM folder holding exactly the two Snapmap+ files for the installed
  build, removing the other build's files, files of earlier releases and the backups earlier
  installers kept of their own DLLs, and naming any file that is not Snapmap+'s as left in place.
  It leaves `%LOCALAPPDATA%\snapmap-plus` holding `snapmap-plus.exe`,
  `install.json` (its only record) and your data; retired bookkeeping files and empty `override-backups\`, `package-cache\` and `package-staging\` folders are
  removed, and an executable an earlier release placed there that this release does not ship is removed.
  See [installer/README.md](../installer/README.md#layout-contract).

## Console commands

Registered with the engine command system; run from the DOOM console.

| Command | What it does |
|---|---|
| `sh_rawmaps` | Raw map files: state, paths, load, save. Run it bare (or `sh_rawmaps status`) to see what is set and what the last save wrote, including the `.zip` beside it for a map with mods, or `sh_rawmaps help` (or `?`) for every verb. `load <path>` opens a `.json` or a `.zip` in the editor now as a new map (with a map open in the editor; otherwise it is refused and nothing is kept), and `load` with no path opens the load path again; `list` shows both, `savepath` chooses where saves go, `overwrite` chooses whether a rawmap you open may replace the map it opened over. |
| `sh` | The SnapStack dispatcher &mdash; routes the 20 SnapStack subcommands (below). |
| `sh_spawn` | Spawn `<entitydef> <name>` at the player and teleport to it. |
| `sh_dumpdef` | Print (and copy to clipboard) an existing entity's resolved entity definition. |
| `sh_spawninfo` | Generate `spawnOrientation` / `spawnPosition` from the current map position. |
| `sh_entlist` | List the editor entities. |
| `sh_listres` | List all resources of a given class (optionally copy to clipboard). |
| `sh_type` | Print the members of an idTech class or the values of an enum (runtime introspection). Add `-v` to also show each field's byte offset and size. |
| `sh_validclasses` | List the engine-valid classnames for a given inherit (the same enumerator that feeds the Classname dropdown). |
| `sh_target_any` | Reveal / re-hide the campaign-only and normally-hidden placeable entity decls in the SnapMap editor palette. |
| `sh_dumpmap` | Dump the current generated `.map` from memory to `<game dir>\snapmap-plus\mapdumps\<name>.map` (debugging), never into the game's own folders. Never overwrites an earlier dump. |
| `sh_genbmodel` | Generate a bmodel from a `.obj` / `.ase` / `.lwo`. |
| `sh_genmd6model` | Compile a `.md6model` into a `bmd6model`. |
| `sh_staticmodels` | What the static model guard has done since the start: render models rebuilt after a reloaded static model, drawn empty, and reloads moved to process heap 0 (also in the backend log). |
| `sh_prefab` | `sh_prefab mods "<name>"` shows whether the prefab's local mods or pinned units are available. `sh_prefab export "<name>" "<path.zip>"` writes the prefab and its units to one ZIP. `sh_prefab import "<path.zip or path.json>"` reads the ZIP or the JSON in an extracted export. A stock-only prefab can be imported from its JSON alone (see the Prefabs tab). |
| `sh_particles` | Count what the simulated particle motion has drawn since the start: particles moved, moved against the scene's surfaces, died on a surface, child particles drawn at their parent (test bench; also written to the backend log). `sh_particles trace N` writes the next N simulated particles to the backend log: the start the motion read and the place it drew. |
| `sh_perf` | Report how much time each Snapmap+ hot path has taken this session: the engine resource opens that pass through the override hook, the engine writing the open map as JSON, the navigation parse, the green preview build, and the session log. `sh_perf reset` starts the counting again. `sh_perf read` times reading the open editor map whole and entity by entity, and estimates the cost of reading only the marked navigation volumes. |
| `sh_gridsize` | Print the selected Grid Room's size, or `sh_gridsize <x> <y> <z> [instance]` to resize it through the same path as Module Properties. Prints the applied size and the reason any axis was limited or the edit refused. `sh_gridsize templates` lists, for the stock modern room and each resized variant, the module entity templates a loaded room receives (diagnostic). Without an instance it uses the Blueprint selection, then the room whose properties are open. |
| `sh_event` | The live engine event registry: `sh_event info <name>` prints an event's number, argument format, types and names; `sh_event list [filter]` prints every event (1611 on this build), or those whose line contains the filter. |
| `sh_help` | List every Snapmap+ console command and cvar with its description in one place. |
| `sh_scripts` | Mod scripts in this map: for each mod, whether its scripts are waiting for Play, running (files loaded, handlers registered, entities driven), stopped (the stop line with file and line) or ended with the map. `sh_scripts log [mod]` prints a mod's script log (its prints, warnings and the stop line); `sh_scripts reload` during Play ends the scripts and starts them again from their files at the next frame, and outside Play compiles every script of the open map's mods and prints any error with its file and line. A script file edited since its mod was last built keeps that mod from starting: the status and the reload name the file and say to run `sh_mods rescan` (or press Refresh in the Mods tab) and play the map again; DOOM also rebuilds a changed mod when it starts. |
| `sh_mods` | Installed mods (see [Mods](#mods)). Bare or `status`: what the serving table holds and serves. `rescan` (or `refresh`) rereads the mods folder; `palette rebuild` adds rows of mods installed after the editor first opened. `rescan` also builds every mod folder whose files or `mod.json` changed and applies what changed to the running game, printing one `MODS: refresh:` line per category: decls re-parsed by type, models and images reloaded, anims waiting for the next map load, new names that need a map reload or `palette rebuild`, changes that need a restart, and changes left pending during Play; `status` says when changes are pending. `build "<folder>"` checks a mod and writes its generated manifest to `.build/manifest.json`; `install "<folder>"` copies it into the mods folder under its own name, verifies it and rescans; `list` shows every mod folder and its state; `verify "<folder>"` rehashes one installed mod. `copystock "<engine path>" "<file>"` writes the bytes of an installed game file to a new file, so a stock mesh or animation can be placed in a mod under a new name; it never replaces a file. `map` prints the open map (name, last save, published and uploaded state, search tag) and each mod it uses, by its name and folder, with its placed entities and the wires and Timelines pointing at them and whether it is used by the whole map. `map add "<mod folder>"` enables a gameplay mod with nothing to place in the open map. `status` and `doctor` print whether each mod is active in the open map. `map remove "<mod folder>"` prints what removing that mod from the open map does, and with `--yes` does it (the Mods tab's Remove from map); `uninstall "<mod folder>"` prints what uninstalling does (the open map first, the Toybox rows, the folder moved to the Windows Recycle Bin, how many of your saved maps use it, and that the undo history is cleared) and does it with `--yes`; it removes the one folder it names, as the Mods tab does. `choose "<game file>/<path>" "<mod folder>"` picks whose edit serves a field several of the open map's mods set to different values (`entitydef/player/coop/edit/handsModelMPUseDoomHands`; none clears). `new "<name>"` makes a mod folder named after the mod. `clip-events` lists the event rows the open map's mods add to their own clips (`animation_events`), the model each md6Def inherits and whether it is loaded; `attachment-tags` lists the tag info the open map's mods give for their own attachments (`attachment_tags`) the same way; `sync-clock` says whether a mod demon's kills run on the player's animation clock in this Play. `doctor` prints every mod folder with its state and its plain cause, which layer serves each path several mods carry, and the registries with their clashes. `release "<ref>"` and `retry` release claims and retry queued uploads/claims against the mod store on a worker thread, and `cancel` asks the running transfer to stop; `export "<path.zip>"` writes the open map with the units of the content its mods give it; `import "<path.zip>"` opens such a ZIP as File > Load Rawmap does. Console lines name mods by name or folder. A folder or file without a drive is taken relative to the mods folder. |
| `sh_navmesh` | Report the baked AI navigation the loaded map is serving &mdash; for each marked module copy, each demon size's outcome (built, built with parts left out, keeps its shipped navigation, or not baked yet) with its reason and which faces of each marked box carry a floor climb for how many demons (or the commonest reason none does), and every box the map read left out with why; it also says which map the last Play read its boxes from. Leads with how many map loads have reached the navigation table this session and what the last one found, so a map that quietly brought none is distinguishable from a load that never happened. `sh_navmesh reads` counts what reading the editor's boxes has cost this session; `sh_navmesh detail` adds the bake's internal state (geometry revision, map tables, the engine's navigation opens and the bake cache). |
| `sh_mods held`, `sh_mods palette check`, `sh_overrides_off`, `sh_resread`, `sh_dialogtest`, `sh_dialogpoll`, `sh_dialogdump`, `sh_debugrender`, `sh_superscriptop`, `cs_dumpeventdefs`, `cs_fieldinfo`, `cs_start_render_logging`, `sh_vt`, `cs_dontuse`, `sh_alginfo`, `sh_navmesh marks` | Developer diagnostics, registered only by the diagnostic build (`build.ps1 -Diag`); a release has none of them. |
| `sh_disable_devmode` | Turn developer features off while keeping Bethesda.net connectivity. |
| `sh_reenable_devmode` | Turn developer features back on. |
| `noClip` / `infiniteHealth` / `noPlayerDeath` / `noPlayerKill` / `noTarget` | The five player-cheat toggles for the local player: no-collision flight, infinite health, can't die, can't be killed, enemies ignore you. A cheat turned on stays on when the game places the player at its spawn point (which rewrites the player's cheats) until it is turned off; the next Play starts with none. |

## Cvars

Console variables; defaults shown in parentheses.

| Cvar | What it does |
|---|---|
| `sh_copy_reslist_to_clipboard` (0) | Copy `sh_listres` output to the clipboard. |
| `sh_pretty_on` (0) | Pretty-print saved rawmap JSON. |

## SnapStack ops

Subcommands of `sh`, operating on numbered entity-id stacks and named groups. A numbered stack
is one-shot scratch &mdash; apply/use ops drain it; move a set into a named group (`pop2g`) to reuse it.
Stacks and groups hold the open map's entity ids, so opening another map empties them all. A stack
index is any number from 0 up, a group name any length, and a bulk edit (`bss`, `bsi`, `bsf`, `bsb`,
`bse`, `accl`, `acctargets`, `bsin`, `bscls`, `bsincls`) changes every entity on its stack at once.
Each edit reports the true count: "Changed N of M entities".

The SnapStack stores + all 20 handlers live in the **backend** (`src/backend/snapstack.c` +
`json_patch.c`), registered once before the frontend loads. See
[architecture](architecture.md#threads-and-edit-results) for command execution and declaration-commit threading.

**The 20 OG subcommands** (usage `sh <op> <stack> ...`; a numbered stack index; several ops also accept a
letter-first **group name** in place of the stack index):

| Op | What it does |
|---|---|
| `psel` | Push the current editor selection onto the stack, then clear the selection. |
| `popsel` | Add the stacked ids (or a named group's) back into the editor selection. |
| `phov` | Push the hovered entity onto the stack (de-duplicated). |
| `pr` | Push every valid id in an inclusive `[lo..hi]` range. |
| `pg` | `sh pg <stack> <grp>`: push a named group's ids onto the stack. `sh pg <grp>` alone implies stack 0; a group that does not exist is named in the refusal. |
| `pop2g` | Move the stack into a named group. `sh pop2g <grp>` alone implies stack 0. |
| `cstk` | Empty the stack. |
| `filtinh` | Keep only the stacked ids whose inherit matches the argument. |
| `filtcls` | Keep only the stacked ids whose classname matches the argument. |
| `bss` | Bulk-set a string property on the stacked entities. |
| `bsi` | Bulk-set an integer property. |
| `bsf` | Bulk-set a float property. |
| `bsb` | Bulk-set a boolean property. |
| `bse` | Pop the last id; set each remaining id's chosen property to that id's id-string. |
| `bsin` | Set the inherit of each stacked entity. The resulting pair is checked first, so an inherit the classname cannot take is refused instead of faulting the game. |
| `bscls` | Set the classname of each stacked entity, checked the same way. |
| `bsincls` | Set an inherit and classname together, checked as one pair. Each of the three is one Entity State edit per entity, with the entity's values carried over as Save carries them, and reports how many changed, how many were refused, and how many need the command run again. |
| `accl` | Pop the last id as the receiver; reference-assign the remaining ids to it. |
| `acctargets` | Pop the last id; append the remaining ids to its `targets` list. |
| `mkcmd` | Synthesize a reusable command-entity macro from the stacked ids. |

**New SnapStack+ commands** (clone additions &mdash; not part of OG's 20). They read and manage the same
backend stores every SnapStack op runs against, so they always reflect live stack/group state. Output
goes to the `~` console with a summary toast.

| Op | What it does |
|---|---|
| `chkstk [N]` | Inspect stack `N` (ids + id-strings); omit `N` to summarize every non-empty stack. |
| `chkgrp [name]` | Inspect a group's ids; omit `name` to list all groups + counts. |
| `clrgrp <name>\|*` | Delete a named group entirely (`*` deletes all). |

## The Studio window

The Snapmap+ window &mdash; HTML/CSS/JS rendered in a WebView2 control, opened inside the SnapMap
editor, beside the game. Full detail: [`webview-ui.md`](webview-ui.md).
The backend loads it from `<DOOM>\snapmap-plus\snapmap-plus-ui-13954591.dll`, a path that names the
supported build; a `snapmap-plus\snapmap-plus-ui.dll` is the 2018 release's frontend, which this build
never loads and the installer removes (see [packaging](packaging.md#the-installed-file-contract)).
Its WebView2 profile is regenerable cache in `%LOCALAPPDATA%\snapmap-plus\cache\webview2\`; the first
start of this release renames an older `snapmap-plus\webview2\` folder into it, and the installer never
backs up or copies `cache\` (it keeps its own `cache\installer\` there).

| Surface | What it does |
|---|---|
| Window shell | The Win32 host window + the manual 30 Hz think-loop; native Windows 11 rounded corners and drop shadow retained around the custom captionless chrome through the same one-pixel DWM frame treatment as snapmap-midi; a menu bar with a persistent light/dark theme toggle (seeded before the page is first shown, so a saved dark theme never flashes light); and three footer groups for the connection dot/version plus selection, editable live camera X/Y/Z coordinates with a Lock position checkbox, and Updated/help. Camera feedback is sampled at the frontend's full 30 Hz cadence and publishes only when a coordinate changes. Committing a coordinate edit moves the editor camera, while Lock position pins all three coordinates until released. The green dot is the sole visible connection indicator. The tabs share a keyboard-accessible vertical divider, 40px headers and inset separators. The Assets tab and Apply asset dialog each remember their explorer width. At compact widths the camera controls reflow onto a second row, while the page remains clamped to the WebView client area so header and footer never scroll out of the viewport. The expanded declaration editor uses a client-bounded modal and dims the stationary shell underneath. The tab strip is a keyboard tab list; every dialog closes on Escape, keeps Tab inside and returns focus; menus and right-click menus walk with the arrow keys (Shift+F10 opens a row's right-click menu); toasts are read out and an error toast stays until dismissed. A window whose backend comes from another release shows only a notice to reinstall Snapmap+. |
| Entities tab | A filterable entity list (multi-select, a persistent Show Hidden toggle, and one persistent selection direction: Follow Selection or Select in 3D; right-click for Copy ID / Fly to entity / Delete / Add to SnapStack (stack 0) / Clear SnapStack (stack 0)) plus the Entity State panel: classname / inherit / displayname fields and the declaration editor &mdash; line numbers, syntax coloring, structural lint, advisory schema checks, and a modal expanded mode that reparents the live editor without losing selection, scroll, or undo state. Diagnostic rows remain click-to-jump targets with pointer cursors but no hover highlight. Long entity rows ellipsize inside the same pane inset used by Entity State instead of painting into the divider, with the complete path/name available on hover. "Save" applies the classname, inherit, name and declaration as one edit and one undo step, and the 3D view redraws the entity once, from the finished state. Changing Inherit from one definition to another drops the values the entity only had from the first, so the second definition's take their place, and keeps the ones you changed. Changing Inherit to a definition with no values of its own, such as `snapmaps/unknown`, keeps every value as the entity's own: this is how a stock demon becomes a custom one. An Inherit the editor has no entry for and cannot make one for is refused, with nothing changed. Setting `isNetworkStatic` in an entity's JSON changes the network cost the editor counts at once, as the native Static toggle does, and turning Static off is refused, with the edit undone, when it would put the map at or over the editor's limits. Clicking a blank structural surface outside Entity State clears the current page and 3D-editor selection; the entire Entity State pane remains protected inspection space, including its blank padding and the expanded declaration editor. SnapMap's own built-in filter/droppable helper entities are excluded from the list and from every entity picker (dev-layer-only; a mapper's own filters are unaffected). |
| Keyboard paging | ArrowUp/ArrowDown page the Entities, Timelines and Prefabs lists, and &mdash; while their dropdown is open &mdash; the Inherit / Classname combos and the Timelines "Runs on" picker. Filtering still works alongside it; text fields, list boxes, dialogs and menus keep their own keys: a list moves only from its filter box or when nothing else has focus. In the asset browser, paging onto a **file** row also selects it (debounced, so holding the key down previews only the row you stop on); **folder** rows still need Enter/Space, since opening one replaces the whole list. |
| Native selection parity ("Select in 3D") | Entities selected from the list behave exactly like ones clicked in the 3D view: an empty-space click deselects them, Delete removes all of them, Move works, and the bottom-bar controls apply &mdash; single or multi-entity, including switching between entities. Deselecting natively also clears the list highlight. Previously only the now-removed explicit Deselect button worked, and Delete/Move misbehaved (Move could soft-lock the game); the cause was that the editor's own mode state was never told a selection existed. |
| Native Delete from the Entities list | Right-click Delete runs the editor's own Delete Selection on exactly the chosen entities, with the same rules as the Delete key: objects the editor protects, room doors and caps, and maps that restrict deleting are refused, and the deletion is one undo step ("Delete Selection"). Whatever the 3D cursor points at is never added. The list keeps its selection and shows why when a delete is refused; success is reported only after the engine has removed the entities. |
| Fly to entity | With one entity selected, the Fly to button in the Entity State header or the right-click **Fly to entity** item puts the editor in Object mode (from Blueprint it reproduces Tab: the three ModuleMode fields and `GridSetEditorState(2)`) and places the camera in front of the entity, looking 20 degrees down at its world bounds centre from a distance that scales with its size (128 to 512 units), so the centre-screen cursor rests on it. The walk camera sinks to the floor under `snapEdit_fpsGravity`, so the request keeps re-aiming for up to 60 frames until the eye settles. It refuses with a toast while a panel is open, while something is held, or when the entity cannot be located; Lock position is released first because it would pin the eye. Apply kind 4; serviced on the game thread by the EditorFrame detour. |
| Selection guard while holding | Selecting from the Entities list is refused (with an explanatory toast) while you're grabbing an entity or holding a staged prefab. The engine's Escape/cancel path restores a snapshot keyed positionally to the selection that was live when the grab began, so changing the selection first makes Escape swap entity pointers inside the live map &mdash; duplicating entities, deleting others outright, and freezing the game. A pre-existing engine bug (reproduces on released builds); only cancellation triggers it, never accept. Placing a *new* palette entity captures no snapshot and is left unrestricted. |
| List-assembled group grab | With a selection pushed from the Entities list, grabbing any one of those entities in the 3D view grabs **all** of them &mdash; not previously possible. Practical use: browse a logic chain in the 3D view, add the other entities you want to bring along from the Entities list, then grab the node you're on and move the whole group. Assemble the selection before grabbing; the selection guard refuses list changes while a protected grab or staged prefab is active. |
| Selection boxes for placed assets | An entity is selected, outlined and grabbed by one box. Where the game authored that box it stands: a stock object keeps its row's box (a Door Node is picked on its hexagon, a marker or logic node on its gizmo), and a Blocking Volume, trigger or other sized volume is its own size whatever model or material is put on it. Where the game authored none, or the entity's own definition names a different model than its row draws, the box is the drawn model's bounds at the entity's scale: a placed campaign prop, a model on a carrier and a direct-placed entity are picked on their mesh, an animated model by its md6 bounds. Two cases a mesh's box cannot serve are handled the way the game handles an object with no size. **Picking:** from a view the game's pick cannot return the mesh's box from at all (the view is inside it, as with a sky dome or a room-sized piece you stand in, or all of it lies beyond the pick's reach, as with a sky card thousands of units from where it was placed), the entity is picked by the game's standard 32 x 32 x 16 box at its origin; aim at the point where it was placed. From any view that can reach the mesh's box, only the mesh's box is tested. **Grabbing:** an entity with a mesh box is carried by the point of the view line level with its origin, so it stays at its own distance and turns with the view about you, where the game's rule (the middle of the view line's stretch inside the box) would hold a sky card or dome at the distance of its far-off mesh. Objects with a game-authored box are grabbed exactly as before. |
| Prefabs tab | Save and load selection prefabs as JSON files under `%LOCALAPPDATA%\snapmap-plus\prefabs\` &mdash; one folder level with rename/delete and moving between folders by dragging rows or with **Move to folder...** in the right-click menu (a deleted prefab and its sidecar go to the Windows Recycle Bin, deleted outright only when the bin refuses them). The tabs run Assets, Entities, Timelines, Prefabs, Mods. The list follows the folder: a prefab added, renamed or deleted outside the window appears or goes within a moment, keeping the selection while that prefab exists. Folders start collapsed; the ones you open stay open across refreshes, tab switches and restarts (setting `prefabs.open_folders`), a filter shows every matching folder open, and a guide line runs from under the caret down each open folder's rows. Shift-click selects a range of rows and Ctrl-click toggles one, folders included; a selection of more than one prefab blanks Prefab Details and is a move set: drag it onto a folder or onto blank list space (the root), and every prefab lands in one host operation with one toast. A selected folder stands for its prefabs, so dragging a folder onto another merges its contents and leaves it empty. Delete or the right-click menu removes the whole set after one confirmation; per-prefab description + tags (a prefab is one file of plain JSON: Create removes the comments the engine's serializer writes before each member, and the description and tags live in its own product-owned `snapmap-plus` block after the engine's JSON, which every reader strips before the engine sees the file; a prefab saved by an earlier version (a `<name>.meta.json` sidecar and no block) shows no details, Load / Place and Export refuse it with a prompt to run the installer, and an edit writes nothing; the filter box matches tags across folders); compact Lucide Create-from-Selection and New-Folder actions (Create, and the Create dialog's confirm, stay disabled until the editor has a selection: selected entities in Object mode, selected modules in Blueprint, with the tooltip "Select entities first" or "Select modules first"); and blank-list-space deselection through the shared selection router while Prefab Details remains protected. Create guards the engine's grab frame: PrefabPopulate anchors the prefab on the view-centre line clipped against the hovered entity, keeping the clip midpoint even on a miss, so a cursor hover the centre line does not cross used to save a meaningless `grabDistance` (about -3e10) and float-collapsed positions. A detour on that grab-frame helper (VK 0x1412164d0 / GL 0x141215920, armed only inside Create) keeps a hit, and otherwise re-anchors the frame on the hovered entity's box centre with its own axis and a `grabDistance` equal to that centre's depth along the view (32 to 113175 units). The engine then stores every entity exactly relative to it; paste reads only `grabAxis`, `grabDistance` and `cameraYaw`. The window log records the correction. The engine's copy check also needs the hovered entity to be one of the selected ones; Create tells a cursor over an unselected entity apart from an empty selection and says to hover a selected one. Create refuses only when no finite frame can be built, or when a backend without the detour produced a file whose `grabDistance` or positions are absurd. Selecting a prefab reconstructs its saved transforms in an interactive, orbitable 3D preview above Name, placed through the prefab's `grabAxis` as the paste places them, so a prefab anchored on a tilted, rolled or mirrored entity previews level. Sparse saved rotations and dimensions are composed over their identity and installed entityDef defaults (16/128/64 for a Blocking Box whose decl cannot be resolved), so rotated props and thin/non-uniform blocking boxes retain their in-game placement and size. Blocking Boxes ticked for AI Navigation are tinted green, with their count beside the entity count; placing a prefab that brings them in requests the navmesh update automatically once they are dropped. The preview carries no orbit hints (dragging orbits, the wheel zooms, a double-click frames), a key button at the bottom left opens the colour legend upwards (at the smallest preview height the status line steps aside while it is open), `N entity/entities` is bottom-right, and Name, Description, and Tags use the same field typography as Entity State. Geometry is decoded on demand from the user's installed resource containers with neutral lighting: multi-surface props and pickup-spawner contents use their real models; demons (red) and player starts (pink) draw the md6 model their palette row draws in the editor, in its bind pose without damage overlays or attachments, clustered to at most 65,536 triangles; blocking shells, invisible triggers, decals, interactables, full-size logic hexagons, and half-size input/output circles and filter diamonds receive distinct scene treatment. An entity whose model cannot be resolved or decoded is drawn as a box (a demon or player start at its palette row's size; an entity or model a mod adds is drawn so too, since the preview reads only the game's own resources), and the status line then reads "N models unavailable" instead of "Interactive preview". The Cartesian floor grid extends beyond the scene and fades under a circular mask. No textures or game-resource bytes ship with or persist in Snapmap+. "Load / Place" stages the prefab and queues the editor's native paste action when its guards allow it. Once the game has decided, the toast says which: the prefab is in hand (position it, Space places it, Esc cancels), or it is staged but not in hand, with the reason, and Ctrl+V in the 3D view places it. It degrades to stage-only whenever the engine itself would refuse &mdash; copy/paste disabled or unavailable, not in EntityMode, already holding something, hovering an entity, or a selection that could not be cleared. A staged prefab also **survives a Play round-trip and a map change** &mdash; come back and Ctrl+V still works, matching the engine's own Ctrl+C clipboard. See [allocation lifetimes](architecture.md#engine-data-ownership). **Module prefabs** (Blueprint): with one or more modules selected, Create saves them with every entity inside them, their door and cap slots, the wires and entity references that stay inside the set and the map variables those entities use, as an `idSnapMap` file beside the object prefabs; a wire or reference that leaves the set is dropped (references keep their slot as unset) and counted in the file's `snapmap-plus` block, which also records the module count, entity, door-slot and variable counts, AI Navigation boxes, environments and each module's footprint relative to the first module. Load / Place, the list and Prefab Details all decide the kind by the file's top-level `~type` (`idSnapMap` a module prefab, with or without its block; `idSnapEntityPrefab` an object prefab): a module prefab places only in Blueprint, merging into the open map with fresh entity ids and variables, landing under the cursor and grabbed like a native Duplicate, so the group follows the cursor, rotates, and is placed with Space (one "Duplicate Modules" undo step) or removed with Esc. A placement that would put the map over the editor's limits is taken back and refused (when the map cannot be put back, the placement is one undo step and the toast says to press Ctrl+Z), and every placement that stays, grabbed and accepted or kept where it landed, requests the navigation update. Before anything is merged, Load / Place checks every module the file names against this editor: a room that is not in its palette (a DLC room the player does not own, or a mod module they do not have) refuses the placement with nothing sent to the engine, naming the rooms in a toast and in one console line (`needs module <name>; this room is not in your palette (DLC or a mod you do not have)`). Selecting a module prefab runs the same check, and Prefab Details shows a warning line with the missing rooms above Limits before Load is pressed. Grid Room sizes and modules an installed mod serves count as present. **Limits**: under the preview, a Limits section shows what the selected prefab would add to each of the editor's five meters (NETWORK, OBJECTS, MEMORY, DEMONS, DECALS) as a percentage, the raw counts in a tooltip, the map's meter after placing it (blue below 75%, yellow from 75%, red at the limit and past it), kept live: the host sends the map's usage again whenever it changes, and while the selected prefab is held in the 3D view after Load / Place the editor already counts it, so "Map after" shows the map as it is and the bar's current part grows to it instead of adding the prefab a second time; a note for entity types or modules the editor palette does not know and entities on layers it does not count, and a collapsible Details list of the twelve budget fields. A placed entity costs exactly its palette row's authored `limits` block (network 0 when it is network-static), and a module costs its own block, its GAME template entities, the VIEW entities the engine instantiates into the room and two 50 KB block bases, all filtered by the instance's layer mask OR the snapLayers autoView mask; the backend reads these per-row and per-module blocks once per palette build and the page adds them up. Predictions matched the measured usage change exactly for object and module prefabs on both renderers. **Mods**: saving a prefab of either kind records, in the file's block, every mod its entities and modules use (found the way a map's save finds them), and the list marks it "Mods: <id>" or, when one is not installed, "Needs mods: <id>"; Prefab Details lists each mod with its state in the Mods tab's words: not installed, in this map or not in this map, or installed when no map is open. Load / Place never hands the engine a prefab whose mods are missing: each mod is recorded as a row in the block, and when every row is here (the mod's folder in your own mods, or content an imported ZIP put in the content cache) the game restores whole-map selections and places the prefab with the support its objects need; otherwise it denies the placement with the cause in the game's notice and one console line, for example "This prefab was not placed: it needs door-kit, which is not on this computer. Ask its author for the prefab's .zip export.", and nothing is downloaded; the prefab's ZIP export carries the content itself. A module that is DLC the player lacks is refused with the module message above, since nothing can install it. Prefab Details lists campaign-only models placed in the room under **DOOM campaign content**, including when an older prefab omitted that entry. Their units travel with the prefab. **Export** (Prefab Details) always writes one ZIP, also for a prefab without mods: `<name>.json` (the prefab file with its block, its rows pinned to the objects the prefab places), the units of those objects (`units/<hash>.json`) and the files they carry (`files/<sha256>`), with no index file; the dialog proposes `<name>.zip`. The Export and Import dialogs open in the last folder used for each (kept in `config.json` as `dialogs.prefab_export` and `dialogs.prefab_import`), Downloads the first time. **Import** (the list head, "Prefab exports (*.zip, *.json)") takes that ZIP, or the `.json` inside an extracted export folder (its `units/` and `files/` folders beside it); it adds the prefab under the `.json`'s name, then puts the units and files it carries into the content cache (nothing is installed in your mods folder); an import whose content cannot be written takes the prefab out again and leaves nothing. Importing one already in the library writes nothing, and a different prefab of that name is kept beside it as "<name> (2)". Placing the prefab joins its content to the open map as its own rows, and never changes where the open map finds its mods.
 A map's export is refused, and the map importer refuses a prefab's; an earlier export shows a prompt to run the installer. On the console: `sh_prefab mods "<name>"`, `sh_prefab export "<name>" "<path.zip>"`, `sh_prefab import "<path.zip or path.json>"`. |
| Mods tab | Seen only while the editor has a map open (the window hides at Play, at the hub and in the map browser), so a player who only plays maps never sees it. The list shows **Your mods** (the folders of `mods\`, with the organizing folders you made inside it, such as `mods\demon-mods\`, each under its own caret row), while **Settings -> Mods** reports the map content cache size and offers **Clear cache**. Each mod row shows the mod's name and size, and one status glyph: needs attention (its hover is the reason), in this map (the map glyph), or ready. The header has an attention filter when needed, a labeled Workshop button, Refresh and Install. A failed mod has muted italic text and a full-color warning icon. The folder path at the bottom opens Explorer. **Map > Installed Mods** groups map details, conflict choices, player requirements and the mods in use. Removal and uninstall confirmations keep Cancel and the final action in view while you scroll. **Refresh** is the one action that reads the folder and builds what changed; after you change a mod's files, press it to see the change, and when a change still needs something it says so in one sentence ("Some of the changes take effect only after you restart DOOM.", "... when you next open the map.", "... when you are back in the editor."). Install and Refresh build off the game's thread, for as long as a build takes, with a progress line; the game keeps running meanwhile. **Install** opens one dialog for mod ZIPs (a prefab or map export carries its mods so) and a mod folder's `mod.json`, which installs its folder; a ZIP installs every mod folder in it, and the result names every one that was not installed and why. The filter matches the name and the folder. Every mod's details show, right under its sentence, an **In this map** block: one state in plain words with the action it allows, the same words and glyph the list, the map window and the Prefabs tab use. "No map open"; "Not in this map" with "Place its objects from the Toybox" for a mod with something to place, or **Apply to map** for a mod with nothing to place (a player-side change, console settings, scripts that run when the map starts), which the whole map then uses; "In this map: 2 objects placed (Tyrant and Arachnotron)", whose pieces the map carries, or "In this map: the whole map uses it", each with **Remove from map**; "In this map: needed by other objects in the map"; and "Not used by maps" for a mod of editor tweaks only. A placed mod carries [shared changes](authoring.md#how-a-map-uses-a-mod) automatically until its last object or asset reference goes. The block shows what the map would carry if you saved or published it now, and follows every object you place, delete or undo. Local maps open with the installed version automatically. The details then show the description, what the mod adds (its Toybox rows by name), what it changes in the game (the game files it edits, in words: fields set or removed, entries added or replaced; the game files a received mod replaces; the encounters it lists; the game sound banks it loads; its editor tweaks, which stay on this computer), what it borrows from the game (a count that opens to the game files it reads from your install), the console settings and commands it needs, its files, its warnings and how many of your published maps use it. A mod that cannot be used says what is wrong and what to do in one plain sentence, for example "This mod could not be built: ...; fix that in its folder and press Refresh."; a folder made for an earlier Snapmap+ reads "Run the Snapmap+ installer to update this mod from an earlier version.". When another of your mods carries at least half of the same files, the details say so ("Carries N files that <name> also carries. They stay two separate mods."); nothing is merged. Nothing the tab shows names a salt, a hash or a build number, and an author never needs the salt: put new files in the mod's folders by kind (`materials\`, `entities\`, ...), name them there by those folders and write plain string names in your files (How mods work says so); **Files** shows the files where they are, with **Why included** for each (what a map must place for the file to travel with it, and the files that lead to it; a file no published map would carry says so and how to fix it), and **Open in editor** opens one in your editor. When several of the map's mods want one thing in different ways (a field of a game file set to different values, a game file two of them replace, a console setting asked at different values, a script hook only one mod can answer), **Choices between mods** lists each with its kind and lets you pick whose the map uses, by the mods' names, or clear the choice (the first mod the map lists decides); the choice applies now and is saved with the map's next save. **Map > Installed Mods** opens the open map: its name, last save, whether it is published, and each mod it uses in the In this map block's words, with the wires and Timelines pointing at its objects; a mod it needs that is not here reads "not installed on this computer". **Remove from map** first lists what it does (those entities, the references severed with them, the map's row of the mod) and, after you confirm, deletes the entities in one editor undo step (Ctrl+Z brings them back) and, once that delete has committed and none of the mod's objects is left, drops the row and, with the last mod, the search tag; the map's content in the mod store changes only when you publish again. **Uninstall** moves the one folder you chose to the Windows Recycle Bin (another folder of the same mod stays): its confirmation is headed "Undo history is cleared. The folder can be restored from the Recycle Bin by hand." (with a map open) and lists the same for the open map when it uses the mod, the Toybox rows it removes, "Moves its folder, <folder>, to the Windows Recycle Bin." and "N of your saved maps use it; they will open without its objects until you restore it from the Recycle Bin.", then cleans the open map, clears its undo and redo history (once the editor's delete has committed), moves the folder to the Recycle Bin and refreshes. When the Recycle Bin cannot take the folder it is deleted outright and the result says so. Remove from map and Uninstall are refused during Play or a map load, a mod placed as Blueprint modules is removed in Blueprint mode, and an entity another object refers to is deleted in the editor. When Wwise can only load a changed bank by its old filename and still holds the previous bytes, Refresh says "Restart DOOM to hear the new <bank>." and the mod's details keep that line until the restart. Opening the tab reads the current library on a worker. A real change to the map's mod usage updates the view automatically. Browsing Toybox previews only updates the budget display. The selected mod's script log updates each second while visible. A change made from the console (`sh_mods map add`, `sh_mods uninstall`, `sh_mods choose`, a build or rescan) or a map opened in the editor reaches an open Mods tab within half a second. `sh_mods map`, `sh_mods map remove` and `sh_mods uninstall` do the same from the console, in the same words, and `sh_mods doctor [verify]` prints every mod folder's state, conflicts, the game files mods replace and, with `verify`, a check of every mod's files. |
| Assets tab | The 7-stage Asset Workbench &mdash; the shipped game catalog (SnapMap and Campaign), searchable across 45 categories, with interactive preview/inspection stages, built-in single-asset and folder-batch export, and one click to apply or place an asset on the map. Full detail in the section below. Also reachable as a modal from the Entities tab ("Apply asset..."), scoped to the selected entity. |
| Timelines tab | The list of timeline entities as a folder tree; opening one edits its events and per-event parameters, with reference/decl/enum parameters constrained to valid choices, entity pickers for entity-typed args, and per-event documentation. **Create New Timeline** (the primary plus) authors a one-entity prefab (`idTarget_Timeline` on the portable `snapmaps/unknown` inherit, named after the selected folder when there is one) and stages it through the same New-entity path as the asset browser; the native paste places it under the cursor in Object mode, and the next entity rescan selects and opens it. **Folders** are the display-name convention `Folder/Name`: a timeline's folder is the text before its first slash, so folders travel inside the map, need no storage of their own and read the same in the in-game logic view; **New Folder** adds an empty folder for this window until a timeline is dropped into it. Drag a timeline (or a Shift/Ctrl multi-selection, folders standing for their members) onto a folder or onto blank list space, or use the right-click **Move to** items, and the host renames the entities in one `setDisplayNames` batch; renaming a folder renames its members, deleting one moves them to the root after a confirmation. Folders start collapsed and the open ones are kept in the `timelines.open_folders` setting. The tree shares the Prefabs tab's styles and pure row/range/drop helpers; the handlers are separate because the operations are entity renames, not file moves. Blank list space still closes the current timeline through the shared selection router while the Timeline editor remains protected. **Timeline tile**: ADD OBJECT's *Custom tab carries a Timeline row (`snapeditorentitydef/custom/timeline`, a built-in decl the backend registers before the editor builds its palette) on the native `snapmaps/unknown` entityDef; its prototype record is given class `idTarget_Timeline`, so a toybox placement is a timeline from creation under the native "Add Entity" undo step and saves as vanilla `className idTarget_Timeline`, `inherit snapmaps/unknown`. No entityDef is overridden and the engine's ADD LOGIC placeholder is served unchanged. After map load or paste, entities on `snapmaps/unknown` are rebound by class to the Timeline or Unknown row (`timeline_tile.c`). **Events**: the event picker lists all 1611 events of the engine registry (the same names and argument types `sh_event list` prints), and each argument gets a widget for its type; values are saved keyed by type in signature order, the stock `idEventCallInfo` shape, so a saved timeline is vanilla data. A timeline finds each **Runs on** entity once, when the map starts, so a player (`player1` to `player8`) cannot be a target: the engine reports "references bad entity" and those events never run, and the tab says so under the field. Entity arguments are found when the event fires, so a player name works there. |
| Feedback (help icon) | The Lucide Circle Help button at the statusbar's right edge opens the Send-feedback dialog: category (bug / feature / incorrect info / other), title, details, optional contact. Sending files it as a labeled issue on this repo's tracker &mdash; no GitHub account needed. See the network note below + [`feedback.md`](feedback.md). |
| Crash reports | Fault capture attempts a bounded local record. New recovery-class records show a notice; terminal or unknown records prompt for a report in the current session when possible or on a later launch. The dialog shows recorded details and offers optional scrubbed log tails. Capture, dump creation and duplicate matching are best effort. See [`feedback.md`](feedback.md). |

## The Asset Workbench (Assets tab)

The Assets tab and the Apply asset dialog share an explorer. Expand a category to read names
from the installed game. Each view keeps its own folders and filters. Counts survive cache
eviction. Materials requests its atlas-only names, Lights its lightatlas-only names, Models its
particle meshes, and Sounds its soundbank map when opened.

Favorites sits above **45 categories**: **21 top-level categories** (Materials, Models, Modules,
Sounds, FX, Particles, Brush models, Clip models, Images, Decal atlases, Lights, SWF / Flash,
Animations, Environments, Skins, Ribbons, Flares, Electric bolts, Icons, Fonts, Videos) followed
by a collapsible **Gameplay & Logic** folder holding **24 categories** (Editor defs, Entity defs,
Weapons, Projectiles, Perks, Ammo, Upgrades, Damage, Explosions, Status effects, Throwables,
Inventory items, Loot drops, Encounters, Callouts, Screen shakes, Rumble, Tables, Impact effects,
Breakables, Sync interactions, Gore, AI & Factions, Skeletons & Ragdolls). Star an asset in the
tree or in its inspector to keep it in Favorites. **Matches selection** shows categories and
favorites that can apply to the current entity. The Assets tab starts with this filter off.
Opening Apply asset for an entity turns the dialog's filter on. With no single entity selected,
the switch is unavailable. Combine it with **Cross-platform textures** to find tested textures
for a surface that can take a material.

The source filter chooses All, SnapMap or Campaign-only assets. Search covers the open catalogs
and falls back to already loaded catalogs. Results are grouped by category, with a notice when
more than 400 entries match. The tree is windowed (virtualized), so folders of any size scroll
as one flat list without pagination.

**Explore a campaign level.** In **Assets > Brush models**, choose a Campaign
`_world.bmodel`. Choose **Explore** beside **Textured** and **Wireframe**.
Other 3D models have **Expand** for a larger preview. The level shows installed
static geometry. Actors, scripts and lighting can differ from Play.

**Tab** switches between Fly and a whole-level Orbit. Returning to Fly restores
your position. **Home** resets the current view. In Orbit, drag to turn,
right- or middle-drag to pan, and use the wheel to zoom. Hold Shift for a
faster pan. Double-click a surface or aim and press **F** to fly to it.

In Fly, use **WASD** to move, **E** or **Space** to climb and **Q** or **C**
to descend. Hold **Shift** to sprint or **Ctrl** or **Alt** to slow down.
The wheel adjusts speed. Click to replace the selection, **Ctrl-click** to
toggle the highlighted piece or **Alt-click** to remove it. You can keep
flying while selecting. **Ctrl+Z** undoes an edit. **Ctrl+Y** or
**Ctrl+Shift+Z** redoes it.

A prop can include several materials. Aim at a step's tread or its front
to pick the step. On a platform, a light and its panel can highlight with
the surrounding frame. The picker follows the shape across changes in
finish and can stop at the corner where a wall meets a step. A shared strip
or a crowded junction can still highlight separately. Check the highlight
and add or remove pieces as needed.

On a continuous cliff, aim at the rock you want. Studio looks for valleys
around the formation so you can select its crest and sides together. A
shallow saddle can still connect two rocks or divide one formation.

Use **[** and **]** or **Alt+wheel** to narrow or broaden the highlighted
region. **0** resets it. **1** picks objects, **2** follows a connected
surface of one material and **3** picks triangles. **H** hides the selection.
**U** or **Shift+H** restores hidden geometry.

**I** toggles **Isolate**, framing the selection as one mesh with its original
spacing. Studio can close narrow gaps and small corner openings on a curved
surface. The level, Isolate and output all show the same repairs. Open backs
and wider gaps can remain. Clearing the selection restores the source.

**X** toggles **Inspect** over the view. Review the dimensions, destination,
pivot, collision and materials here, and use the **Place in map** split button
in the **Inspect** footer to place, save or export. **Escape** backs out one
step at a time, closing menus, Inspect and Isolate, resetting pick settings,
releasing the cursor, clearing selection and finally closing the viewer.

Choose an existing local mod, **Extracted Assets** or **Create new mod...**.
**Place in map** saves or reuses the static mesh in that destination, then starts
native placement in Object mode. Confirm the position in SnapMap. Cancelling
placement or undoing it keeps the saved mesh. In **Mods > Files**, select an
extracted mesh to check usage and archive it. Archived files can be restored.
See [authoring a prop](authoring.md#extract-a-prop-from-a-level) for other destinations.

**Seven interactive Workbench stages** sit between the explorer and the resizable inspector drawer
(falling back to a syntax-highlighted declaration / hex stage when no specialized stage claims the
row; per-stage view preferences persist in `assets.stage_prefs`):

- **Material / Image / Decal (`asset_stage_material.js`):** 2D tile, 3D box, 3D sphere, and selected-mesh
  preview with PBR channel inspection (albedo, normal, specular, smoothness, emissive, alpha), cubemap face
  inspection, BC1/3/4/5/6H/7 and `.pages` v3 / Mega2 decoding, and tile-grid overlay. Each selection starts in Lit view. Movie materials have playback controls.
- **3D Model / Module / Animation / Skin / Skeleton (`asset_stage_model.js`):** Orbitable 3D viewport for
  `.lwo`, `.bmodel`, `.md6`, `.dmodel`, particle meshes, clip models, modules, skins, skeletons and animation
  clips, with clip playback/scrubbing, bone/attach-tag inspection, and live **Try Material / VT...** preview.
  Animation choices show the declaration path for each state that plays a clip. The copy icon next to the clip selector
  copies that path, with the model alias or clip stem available for animations outside a web.
- **Audio (`asset_stage_audio.js`):** Waveform display, full bank/locale/event inspection, and in-game
  audition with live volume and pitch controls.
- **FX / Particles / Ribbons / Flares / Electric bolts (`asset_stage_fx.js`):** Choose a trigger or
  variant and orbit the combined effect. Inspect its timeline, isolate a layer, or draw a ribbon
  path. Single sound cues use the waveform player. Lighting, movement and refraction are simulated.
- **Environments & Lights (`asset_stage_env.js`):** Fog, color grading, bloom, exposure, lens effects, and
  light projection inspection.
- **Media (`asset_stage_media.js`):** Icons/reticles, legacy `idf*` and modern fonts, Flash timeline previews
  without script execution, and muted Bink video playback with frame seeking.
- **Gameplay & Logic (`asset_stage_gameplay.js`):** Search declarations, compare key values and
  look up editor property IDs. Use the header's Copy menu to copy a mod override.

**Built-in Export (`asset_export.c`).** Export individual assets or whole category folders directly from the
Workbench to a user-chosen path (remembered in `dialogs.asset_export`), keeping canonical DOOM relative paths
and names: raw archive bytes, PNG textures or full PBR channel sets, textured/animated glTF 2.0 `.glb` or
`.obj` + `.mtl` models, full-length PCM16 `.wav` audio, and UTF-8 `.decl` files.
Static GLB and OBJ meshes use the same Y-up coordinates and counterclockwise front
faces. Both use the base-color texture directly. Use raw export to keep the original
vertex bytes, which can carry data unrelated to surface color. Rigged GLBs rotate
the joint hierarchy to Y-up and retain skinning and animation.
GLB includes available base-color, tangent normal and metallic-roughness maps.
Roughness comes from smoothness. Metalness is estimated from specular reflectance.
When the single-file limit is exceeded, keep the sibling texture folder beside the GLB.
OBJ writes separate PNGs under `textures/` and links them from the MTL, including
the original specular color. A lightmap on its own supplies no normal map.
Export All Channels also reads virtual albedo, normal, specular, smoothness and
emissive data when available, keeping the source channel conventions.

Blender 5.3.0 reads GLB data maps as Non-Color automatically. Its native OBJ
importer connects the maps but assumes sRGB for every PNG. For OBJ, the
[Blender import helper](import_studio_obj.py) loads normals, roughness and
metalness as Non-Color and scales the specular input for the Principled shader.
From this checkout, run `blender --python docs/import_studio_obj.py -- path/to/mesh.obj`.

The native side is demand-driven too. Its first request parses the installed resource indexes into
names and payload offsets, interns equal names in compact storage, drops base-game record classes no
browser route can use, and releases the complete index buffers. Wwise metadata is not read until
Sounds is selected; the XML is streamed for only event and bank tags, then reduced to one copy of
each retained name. The `.vmtr` name union waits for Materials and uses exact strings rather than
fixed-width rows. Preview payload bytes stay in the installed game files and only the selected record
is read.

| Category | What it holds |
|---|---|
| **Favorites** | Star an asset to save it here. The folder stays at the top of the explorer. Favorites are saved in `config.json` under `assets.pins`. |
| Materials | Surfaces. Previewed as real pixels &mdash; see below. The **union** of `material` decls and `.vmtr` megatexture atlas rows: a material is addressable by name *or* by rectangle and neither set contains the other, so a decl-only list hid thousands of rows that are paintable via Virtual Mapping. A **Cross-platform textures** filter narrows the list to the 224 megatexture rects hand-tested to render identically on PC, Xbox and PlayStation. |
| Images | The lower-level image records the materials sample. They preview directly through the same bounded BC1/BC3/BC7 container decoder used by non-atlased materials. |
| Models | Props: `.lwo`, the `md6Def` set, and the `discreteAnimation` set &mdash; the last of these being the breakable/gib models that a `breakable` decl names, which are indexed under their own decl type and were invisible to a `model`-only catalog. |
| **Modules** | The 232 `mega_blessed` palette modules &mdash; whole SnapMap rooms, placeable as a single entity that is both visible **and solid**. |
| **Brush models** | Every other baked `.bmodel`, including Campaign, Multiplayer and Classic `_world.bmodel` geometry with inline surface and map megatexture materials. Placeable without collision or as a solid prop when paired `.bcm` collision exists. |
| **Clip models** | The `cm` type (`.bcm` / `.lwo` / `.md6`) &mdash; collision shapes, appliable on their own. |
| Sounds | The **union** of `sound` decls and Wwise events, deduplicated case-insensitively. Neither set contains the other, and the event-only half is ~2,600 names including the generic SnapMap VO, so a decl-only list is missing thousands of sounds a mapper can hear in the editor. Base-game-only sounds are offered too, and they work. Filed by **soundbank** rather than by name &mdash; see below. |
| **Lights** | The light **materials**: the projection a light shines through, written as `lightMaterial`. Point vs spot is not the asset &mdash; it is which entity carries it, so it is the Create-as choice. |
| FX, Particles | The remaining placeable decl types. |
| Entity defs | Place any placeable SnapMap, Campaign or Multiplayer entity definition directly in the map (drawing its inherited 3D model or effect in the editor instead of an Unknown box), or apply it to the selected entity's Inherit field in Entity State. |
| Editor defs | Copy a Toybox tile's editor ID. Show property IDs lists the IDs you can copy from its property sheets. Inherited property sheets update when the mod library finishes loading. |
| Images, Decal atlases, Projectiles, Weapons, Animations, Perks, SWF / Flash | Copy the path for a mod or map logic. Each category explains where the asset is used. |

**Previews are real, and cover the catalog.** A material's pixels are produced by locating its pages
in the shipped megatexture set and decoding them with **DOOM's own page decoder, called in-process**.
That decoder is a pure function &mdash; no renderer, no GPU, no virtual-texture state and no map residency
&mdash; so a preview does not depend on the loaded map having the material on screen, which is what makes
whole-catalog browsing possible at all. Materials with no atlas rect (roughly half) fall back to
reading the image out of the `.index`/`.resources` containers and decoding BC1/BC3/BC7 directly.
Rows in the Images category enter that same container path at the image record instead of requiring
a material decl first. The selected kind is preserved, so an Image bypasses VMTR and wins even when
the installed index also contains a same-named Material. Sounds are auditioned through the editor's
own preview path with working play/stop. Mega2 previews read only the selected cell's page id,
offset/size entry, and payload; full shard tables are never copied into the process. The preview
worker sleeps while idle, and both its decode scratch and completed encoded image are released when
no longer needed.

The details card previews materials and images with their dimensions, offers Play and Stop
for sounds with their soundbank when known, and identifies geometry with paired collision.
**Apply to selection** names the target and saves through Entity State. **Place in map**
creates a one-entity prefab and requests the editor's paste action. It becomes the primary
button when Apply is unavailable. Materials offer an aspect-sized blocking volume. Materials
with a decal atlas also offer a projected decal that aligns to a floor, wall, or ceiling.
Select an existing stamp and use Apply to replace its material while keeping its size and
orientation. If the Decal list has no matching entry, editing depth, size or another
property in Object Properties keeps the assigned material. Confirming a choice in
the Decal list replaces it, including when you choose the first entry.

**Surface & Material** identifies previews that use a whole map's texture. For a
standalone prop, use its own material with the corresponding UVs. Keep the original
surface patches and map UVs when using the whole map texture.

Models and brush models offer no-collision or solid prop placement, sounds offer three
speaker choices, lights offer point or spot, and entity definitions place their resolved class directly with an editor preview of their inherited model or effect; a placed model is selected by its mesh's
box and a volume by its own size (Selection boxes for placed assets, above). A refused paste can leave the entity staged for Ctrl+V. **Copy & reference**
is available for every asset, including those used only in mods.

**What may be applied is decided per target class**, in one place, and each carrier is gated to the
classes that own the field it writes:

| Asset | Writes | Allowed on |
|---|---|---|
| Material (by name or Virtual Mapping) | `customMaterial` / `virtualmapping` | the render-capable classes: blocking volumes, triggers, props, movers, `idAI2*`, cap entities, dynamic SnapMap entities |
| Material with a decal atlas | `edit.material` | a selected projected decal (`idDynamicStampEntity` or `idDynamicStampEntity_Coop`) |
| Model &middot; Brush model &middot; Module &middot; Clip model | `renderModelInfo.model` (+ `clipModelInfo.clipModelName`) | the same set, **plus** interactables &mdash; minus three whose model *is* the mechanic (`idInteractable_Obstacle_SnapDoor`, `idInteractable_WorldCache`, `idInteractable_EliteGuard_Coop`) |
| Sound | `sound` | speakers (`idSnapMapGameEntity_Speaker`, `idSpeaker*`) |
| Light material | `lightMaterial` | lights (`idSnapMapGameEntity_Light`, `idLight`) |
| Particle | `particleSystem` | emitters (`idSnapMapParticleEmitter`, `idParticleEmitter`) |
| FX | `fxDecl` | FX entities (`idVolume_ToggleableDamageOverTime`, `idLaserHazard`, `idDynamicStampEntity*`) |
| Entity definition | Entity State's `inherit` value (and `classname` when needed) | A single loaded entity with no unsaved edits. All installed SnapMap, Campaign and Multiplayer definitions appear in the Inherit list; Apply aligns `classname` to the definition's resolved class when needed, and the editor checks the pair together when saving. |
| All assets | &mdash; | The player start (`idSnapMapGameEntity_ComboStart*`) refuses every Apply action. |

Materials and models can both change the appearance of a mover or make a trigger volume
visible. Some interactables also accept models. If the editor refuses an Inherit change,
Entity State keeps the edit so you can correct the class or definition and save again.
The Inherit list includes available definitions from installed mods. Choosing one adds its
mod to the map on Save. Refresh the mod in the Mods tab if its definition is missing.
Placing a prefab is refused, with the reason, when one of its entities names a class
that does not derive from the class of its Inherit.

The gate keys on the entity's **class**, never on whether that class is placeable from the editor's
palette &mdash; those are different questions. `idSnapMapParticleEmitter` has no placeable palette entry at
all, yet Snapmap+ creates one by overriding the classname on `snapmaps/unknown`, so gating on
placeability would refuse the emitter this tool just made.

A refusal explains what the target needs directly above the disabled Apply button.

A module is placed by writing **both** halves &mdash; the baked geometry into `renderModelInfo.model` and
its paired collision into `clipModelInfo.clipModelName`. The two live at different paths and pair
232-for-232; the browser derives the collision name for you. The def's inherited `CLIPMODEL_AUTO` is
left alone, because naming a clip model overrides the automatic derivation on its own.

A **light** is placed by picking the light material and then choosing Point light or Spotlight under
Create as. Only `lightMaterial` is written; the cone, the colour and the intensity come from the
inherited def. Applying a light material to a light already on the map replaces its existing value.
Three of the shipped light materials contain a literal **space** in the name (`lights/gaus
_slowpulse` and two more) and the unspaced forms do not exist, so they are listed verbatim &mdash; anything
that trims or splits on whitespace corrupts them.

**Sounds are filed by soundbank, not by name.** After the duplicate collapse nearly every sound name
is a flat `Play_something`, so a name-derived folder tree was one root folder of ~8,000 rows. The
Wwise `<SoundBank>` grouping is the only real structure the catalog has &mdash; 24 non-empty banks, none of
them enormous, with `doom_snapmaps` being the set SnapMap itself loads. An event listed in several
banks is filed under one home (a specific bank in preference to the always-loaded `doom_initial`), so
no sound appears twice. Search deliberately cuts **across** banks rather than within the open one.

**No Refresh control, by design.** The catalog is indexed once per process out of `.resources` files
that cannot change while the game is running, so re-fetching returned identical bytes; a type whose
names never arrived re-asks when it is selected, which is the only retry that was ever needed.

## Persistent settings

`%LOCALAPPDATA%\snapmap-plus\config.json` holds player preferences shared through the backend-owned
settings service. The registered settings are `theme` (`"light"` by default, or `"dark"`),
`entities.show_hidden` (off by default), and `entities.selection_mode` (off by default; `off`, `follow`,
or `select_in_3d`), `navmesh.enabled`, `navmesh.preview` and `navmesh.embed_in_saved_maps` (all on by
default), `prefabs.open_folders` and `timelines.open_folders` (the folders open in the Prefabs and
Timelines tabs), `assets.tab_split` and `assets.modal_split` (the explorer width ratios), `assets.inspector_width` and `assets.inspector_open` (the Assets tab inspector drawer: 220 to 640 pixels, 300 by default, shown by default), `assets.stage_prefs` (per-stage Asset Workbench view preferences), `assets.pins` (Favorites), `editor.settings` (mod-declared editor-scoped settings), `mods.collapsed_groups` (the collapsed groups of the Mods tab), `mods.store` (the mod
store address, `https://api.snapmapplus.com` by default), `mods.scripted_maps` (on by default; see Mods)
and `dialogs.prefab_export`, `dialogs.prefab_import`, `dialogs.rawmap_save`, `dialogs.rawmap_load` and `dialogs.asset_export`
(the folder each file dialog last opened in). Show Hidden and the exclusive Entity selection direction survive restarts. The runtime creates
the file when needed, so deleting it resets preferences and the next startup recreates the defaults.
Manual config edits take effect at the next startup. During a confirmed upgrade, the installer removes
`packages.embed_in_saved_maps`, `mods.upload_confirmed` and `overrides.user_enabled` from earlier releases.
If loose overrides are disabled, the installer keeps their files and preference together. The active
`navmesh.embed_in_saved_maps` preference still controls whether carried navigation is written back on save.

**Favorites** are an ordered array of asset type and name pairs in `settings["assets.pins"]`.
The default is an empty list. An invalid list resets only Favorites. The installer and backend
import the first occurrence of each name from an earlier `pinned.json` when Favorites is empty.
Existing Favorites take priority. If saving fails, the old file stays available for retry.
The configuration file can hold up to 256 KiB.

The schema and registry are intentionally extensible: registered values are type-checked and repaired
individually, while unrecognized root and `settings` members survive normal rewrites. A damaged file is
backed up and replaced with defaults; a file from a newer schema is left untouched; and an I/O failure keeps
ordinary settings for the current session while warning that they were not saved. The installer treats
this file as player data and preserves it across update, uninstall, and reinstall.

## Player Skin

The **\*Custom** Toybox category includes **Player Skin**. Choose Default Armor,
Bare Hands or Praetor Suit without installing a mod. **Apply** and **Reset to Default**
require an activating player. **On Applied** forwards the activator on success.
**Apply to All Players** works even when the signal has no player.
**Apply On Spawn** also covers respawns. The host sends each selection to peers.
The [authoring guide](authoring.md#player-skins) explains how to ship additional
skins, use them with other mods' weapons and include just the chosen skin in a map.

The [player API](api/player.md) exposes the same controls to server scripts.
[on.weapon_projectile](api/weapon.md) lets the declaring mod adjust a live shot
at native launch return on an idle game thread. Worker and nested launches use
deferred delivery.

## Co-op weapon magazines

Custom weapons can keep a private clip and a separate reserve. For a
weapon and ammo supplied by the same mod, a completed reload event tells
the host to check the transfer against its inventory and send the count
back to the player. This also works one shell at a time. The joining
player can run the hands animation and draw the ammunition display.
Inventory changes made by Lua run on the host. Both players need a
version that understands the reload request.

## Network use

The clone makes network requests only on an explicit user action. Clicking
**Send** in the feedback dialog &mdash; or in the crash-report dialog &mdash; POSTs the typed report (category /
title / details / optional contact), the installed version string, and one token naming the renderer the
game is running (`vulkan` / `opengl`, read from which renderer library the process loaded &mdash; nothing
else about the machine is gathered) over HTTPS to the project's feedback relay
([`feedback/`](../feedback/README.md)), which files it as a public issue on this repo's tracker. A
crash report can additionally attach the tails of the local log files, but only when its
"Attach recent logs" box is checked, and the text is anonymized first (account / profile / machine
names scrubbed in every encoding a log can hold them in; the oldest log lines are dropped when a report would pass the relay's size cap &mdash; see [`feedback.md`](feedback.md)); the local crash dump is never uploaded. The one
download is a map's missing mod content, which only a map that names it asks for (see
[Mods](#mods)); each file is verified by hash, and the game's progress line shows it. Publishing a
map with mods uploads that content, after the question that sizes it, and a start of the game
retries a claim or an upload a publish left queued. Nothing else
runs in the background, and nothing else is ever sent. (The installer
separately talks to GitHub Releases for `snapmap-plus update`, and to Microsoft's bootstrapper if the
WebView2 runtime is missing &mdash; both documented in [`packaging.md`](packaging.md).)

## Hook behaviors

Engine detours and resource-loader shadows the backend installs.

| Hook | What it does |
|---|---|
| Rawmap load | **File &#9656; Load Rawmap...** and `sh_rawmaps load` open a rawmap in the editor at once, through an editor reload whose one parse reads the rawmap instead of the saved map it borrows; no other map load is ever replaced, so a published or lobby map always loads as itself. Opening a ZIP verifies and caches the units and files it carries. A standalone rawmap JSON supplies only the map. If it names published units missing locally, Snapmap+ can fetch those units from the mod store. A missing local mod with no unit pin uses stand-ins. |
| Rawmap save | **Save Rawmap** and `sh_rawmaps save` write the open map's JSON to the save path. That is `%LOCALAPPDATA%\snapmap-plus\rawmaps\rawmap.json` until **File &#9656; Save Rawmap As...** or `sh_rawmaps savepath` names another file, and opening a different map returns it to the default. A file someone downloads and opens is an archive entry, so nothing about opening one aims a save at it. The engine's own Save never writes a rawmap. Saving a modded map as JSON also writes `<name>.zip` beside it, with a toast and a console line saying to share the ZIP. Paths may hold any characters Windows allows. |
| Rawmap branch answer | A map opened from a rawmap counts as a new map, so the engine's own Save asks for a name instead of replacing whichever map the rawmap opened over. Detours `idSnapEditorLocal::IsBranchMap`, the one function the editor's save menus ask, and answers for a substituted map without writing to the map. A sibling function in the image has the same body around the `map:new` check, so the scan confirms its target by the literal the callee names. `sh_rawmaps overwrite on` allows the replacement instead, for that session only, and says so when it is turned on. Loads are refused if the protective hook is unavailable unless overwrite was explicitly enabled. |
| Rawmap file menu | **File > Load Rawmap...** picks a `.json` or `.zip` file (both are listed) and, after a confirmation that unsaved editor work is discarded, opens it in place at once; with no map open in the editor it is refused; a `.zip` brings the content of its mods into the content cache, content missing from it that the mod store holds is downloaded with no question, and a mod of the author's own that is not on this computer stands in. **Save Rawmap As...** offers `.zip` first when the map uses mods, and the status names the `.zip` to share after a save. **Save Rawmap / Save Rawmap As...** serialize the live map, including unsaved edits; a missing or busy editor is refused, and a map change cancels queued saves. **Settings > Rawmaps** shows the save destination and lets the user choose a path or reset to default. See the [rawmap guide](https://www.snapmapplus.com/snapmap-plus-guide.html#rawmaps). |
| Overrides file-shadow | Serves map navigation, the generated Grid Room variants, the built-in default declarations and then installed mods through native file opens, falling back to installed originals, which it reads through the provider's own open (`read_installed_resource`). The only user files it reads are the files of installed mod bundles, through a table built at startup. The custom stream requires the audited native ABI. |
| Installed mods | Serves the files of every admitted bundle in `mods\` below the product's own sources and above the game's archives, from one table read at startup (sizes checked, never hashes) and replaced only by a rescan. Sets up resource tracking during startup so a first campaign asset can be placed without installing it on the editor thread. The resource hooks pass through until needed. The existence probe answers only for served decls and active actor rows. Registers the bundles' new editor rows inside the palette build, and a map's gameplay decls when a map whose manifest names their bundle loads, at the engine's own map lifetime (the decls of a mod that adds Toybox rows are kept for the session, as the editor pass keeps its rows' decls, unless the game already holds them permanently). A runtime palette rebuild runs inside process heap 0 and is refused while the editor holds an entity or a wire. An empty `mods\` folder can still serve stock campaign content from the player's game. See [Mods](#mods). |
| Maps in an earlier shape | Opening an earlier map asks you to run the installer. It converts recognized older content and lists each map that will lose its mods before you confirm. After a local save is made vanilla, Edit and Play open its verified conversion from the same My Maps entry. See [Mods](#mods). |
| Baked navigation | Marked Blocking Boxes are baked into the AI navigation of each placed module copy whenever a map is converted for play, and by Build Navmesh in the editor. This covers maps started from the editor, from the SnapMap hub or map browser without opening the editor, joined in co-op, or loaded directly: the bake reads the map actually being converted, so a map edited earlier in the session cannot stand in for it. Each copy is baked separately, so a module placed several times gets navigation for each copy. Nothing new is written into the saved map; navigation is rebuilt from the marked boxes at each Play, which also means it needs Snapmap+ on the machine running the map. A map may carry baked navigation in its Snapmap+ data (a map saved by an earlier release with `smnav1.` map variables is refused as an earlier shape); it is pass-through only: they are still validated, served for module copies without a bake of their own, and written back on save into the map's Snapmap+ data, and a module those shards describe that is placed more than once keeps its shipped navmesh. A copy, or one demon size of a copy, that cannot be baked keeps its shipped navmesh; its reason is logged and shown by `sh_navmesh`, which also says which map the last Play read its boxes from. `navmesh.enabled` turns the whole thing off; `navmesh.embed_in_saved_maps` turns off only the write-back. |
| AI Navigation on a volume | Enable **AI Navigation** and **Block Demons** on Blocking Boxes. Boxes with inherited default dimensions support navigation, including in existing maps. Green outlines preview the smallest demon size; `navmesh.preview` controls its display. **Build Navmesh** in the native Start menu and **Map > Bake Navmesh** run the same bake, even with preview disabled or in Blueprint mode. The added row sits below **Save As** and above **Play**, appears with the rest of the menu when it opens and is hidden as it closes. The native action uses the game's busy modal and completion toast without saving or checking for a player start. The View menu says when a marked box has changed since, and after a build how many rooms (module copies) were built and why one was not. Map-text reads at load and after Save take an omitted size from the box's entityDef, so default-sized boxes keep their preview. Refusals are as narrow as the engine allows: a box with an unusable size, rotation or room claim, or in a room whose position cannot be read, is left out alone and named, and only a malformed room table refuses the map; a module copy that cannot be baked keeps its shipped navmesh while the others are built; each demon size is baked and refused on its own, and a size already refused at the same geometry is not baked again at Play. An unchanged map reuses the preview's smallest-demon bakes at editor Play: the map Play converts lists the same boxes in another order and with other entity indices, so reads are compared by box shape, room and flags (within 0.05 units, the float round trip of a converted read), and only a moved, added, removed or reflagged box takes a new bake. Every successful bake of every demon size is kept in a bake cache keyed per room copy by its module, its shipped navigation file, the traversal table and the same shape comparison, so an unchanged copy is served at the next Play, after a reload and on a launch outside the editor, and an edit re-bakes only the copies it touched (the preview reuses the cache the same way). The cache holds at most 128 MiB and 1,024 payloads, evicting the least recently used and never one the current Play uses; `sh_navmesh` reports its use. A box top leaps to a farther top only when no nearer top it leaps to has a shorter leap of its own there, so each demon still reaches every top it could with far fewer routes (a 600-box Grid Room copy: 93,742 links to 49,942). Where one area would pass the engine's 256 outgoing routes, the boxes contributing most give up just enough of their routes there. Once every link is placed, the tree below each shipped leaf a box claimed is rebuilt over the same areas with Doom 3's splitter choice, so every point keeps its area and the depth stays near the logarithm of the box count (the same copy: 121 to 23); where the tree would still pass the engine's 128 depth, the copy keeps three quarters of its floors at a time until it fits. Where one copy's navigation file would pass 16 MiB (a product bound on memory: the engine's loader has no size check, and a bake is served from memory rather than stored in the map), the copy keeps each area's shortest routes and drops its longest leaps to a per-area budget chosen to fit, then sheds floors as for depth; a 600-box Grid Room copy measured 5.0 MiB. Boxes that lost something are drawn amber. The toast reads **Navmesh Built**, **Navmesh Partly Built** ("3 of 4 rooms built. <room> (copy 2): <reason>") or **Navmesh Build Failed**, the last only when nothing could be built or the map could not be read. Ceilings, each leaving out the excess with a note: 65,536 boxes and 8,192 rooms per map (about 11 MB and 1.2 MB of tables at most), 2,048 boxes and walkable pieces per room and demon size (about 11 MB of scratch per bake), 131,072 edge strips (about 26 MB), 8,192 edge segments per area. Climb approaches clear the rotated solid, and traversal candidate storage grows with geometry. A floor climb may start on whichever walkable module floor area its run-up lands on, so a box centred on a Grid Room's door strip is climbable from its sides as well as its ends; climbs are placed along each box edge about every 192 units, midpoint first and at least 128 units apart, within each area's route budget, and never from the cut lines inside a box whose top another box splits. The module floor under a box, and under a box hanging lower over it than the demon size is tall, is cut around the box grown by that size's clearance, by the same rule that cuts a box top around a box standing on it, so a floor route goes around the box to a climb instead of into its face; a floor area that would need more than 192 pieces is left whole and counted. `sh_navmesh` and the bake log report, per demon size, which faces of each box carry a floor climb and the commonest reason the others do not. Refused bakes log their reason. The [player guide](https://www.snapmapplus.com/snapmap-plus-guide.html#ai-navigation-on-blocking-boxes) explains clearance and authoring limits. Backend marker, geometry and bake rules are documented in their source files. |
| Placement grid around marked boxes | The faint green grid the editor shows while a demon is held is a stock model per module and demon size (`<module>/<leaf>_aas_<size>.bmodel`), loaded by name whenever the editor rebuilds its placement surfaces. After each preview bake, every copy whose floor the bake cut gets that model rewritten so its floor triangles cover only the floor the bake kept: the grid stops around each box grown by that size's clearance and continues under a box high enough to walk beneath, as demons will. The preview therefore bakes all three demon sizes, and Play reuses those bakes. The native rebuild asks for a cut copy's model under a private name (`maps/smpnavgrid/<hash>/<stock name>`, substituted at the call that completes the name, VK 0x1198E7F / GL 0x11980AF) and still creates, shows and hides it for the held demon. A changed set of cut models rebuilds the placement surfaces once, inside a process-heap scope; unmarking every box restores the stock models, and copies with nothing cut load the stock model unchanged. A model that cannot be cut keeps its stock model and is logged. Cut models already loaded stay in the engine's model list until it purges them, a few kilobytes each. |
| Unrestricted placement | Any entity can be placed or moved anywhere in the editor, including open air. DOOM refuses a held entity whose placement flags ask for a floor (every demon, the player start, encounter spawners, AI path and combat points, item hints and pickups) when no floor is under it, showing it red; `place_anywhere.c` turns off only that refusal, in the test that colours the held entity and in the one that admits Place. A floor or wall under the entity still counts as before, Drop to Floor still drops it, and an entity that overlaps another or lies outside every module is still refused. Nothing new is written into the map. In Play the player starts on the floor below a floating player start, and floating demons are found on the floor once they are active. If the two tests are not found on the running executable, the log says unrestricted placement is unavailable and the native rule applies. |
| Strids injector | Combines active mods' labels with built-in strings in every game language. Refresh updates owned keys and restores withdrawn edits to the game's current translation. See `src/backend/strids.h`. |
| Text-field clipboard | **Ctrl+C / Ctrl+V in the editor's text fields** &mdash; every free-text property (datapad and transmission message bodies) plus the text-backed int / float / vec3 / size inspectors. Copies the selection, or the whole field when nothing is selected; pastes over the selection, or at the caret. Multi-line text pasted into a single-line field collapses each break to a space; datapad bodies keep their newlines. Text is Unicode on the Windows clipboard, so accented and non-Latin text copies and pastes intact. Respects the field's own character cap, cutting at a whole character, and a paste the cap cuts short says so in a toast ("Pasted text was cut to the field's N-character limit."). Vanilla has no text clipboard at all here (only the dev console accepts a paste) &mdash; and it is genuinely absent rather than disabled: the engine's SWF text-edit key handler has no Ctrl branch whatsoever. Entity-level Ctrl+C/Ctrl+V and Ctrl+X are untouched. Exceeds the original. |
| Boot pacing | DOOM reaches the SnapMap hub in about 19 s on Vulkan and 22 s on OpenGL instead of about 158 s and 141 s (warm boots on the test machine). The engine's startup resource preload was paced by waits, not by the disk: the load-screen video slept 10 ms at a time while holding the lock the file-stream thread needs, and the main thread polled every read with `Sleep(1)`. `boot_pacing.c` releases that lock for the video's sleep and lets the poll spin and yield before it sleeps. The load-screen video and progress ring look and play as before. Both sites are byte-checked and patched about 0.1 s after launch; when a site does not match, it is logged and left alone. Map loads run through the same two sites. |
| Owner-bound companions | When an installed mod declares `companions`, detours `idClass::CallSpawn` so that each entity spawned from a listed tile gets its companions right after its own spawn: spawned the way the game's own spawners spawn at a position, relative to the tile, bound to it and added to its targets in order. With no such mod the spawn path is untouched. See [Mods](#mods). |
| Clip events | When the open map's mods list `animation_events`, detours the engine's three animation event lookups on both renderers at the first such Play: the engine answers first, and only a lookup it leaves empty for a clip under a mod's own `md6/mods/` is asked again of that mod's md6Def. Every other lookup returns after one name test, and nothing of a game model is written. |
| Attachment tags | When the open map's mods list `attachment_tags`, detours the engine's tag-info lookup (where an animated attachment finds its tag on a host model) on both renderers at the first such Play: the engine answers first, and only a lookup it leaves without a tag for an md6Def under a mod's own `mods/` is asked again of that mod's md6Def on the host's chain. Every other lookup returns after one name test, and nothing of a game model is written. |
| Built-in vanilla fixes | An isolated internal backend module (`vanilla_fixes.c`) repairs stock DOOM 2016 boot console warning floods, expands `_decalsImageAtlas` to 16384x16384 with a safe clear detour, and supplies lowest-priority stock decl, binary and string repairs when no higher override or mod claims the path. Never surfaced as a mod or written to maps; disable via `SNAPMAP_PLUS_NO_VANILLA_FIXES=1`. |
| Fault handling | A fault the fault shield understands, in the editor or during a map load, returns the player to the menu instead of ending DOOM, and the game's own error dialog says: "Snapmap+ caught a problem in the game and returned you to the menu. Unsaved changes to this map were lost." Catching a declaration error alone does not schedule an editor exit. The shield schedules an editor exit when the game completes a map cancellation in the recorded frame. A save the game cannot read is never deleted: the game's offer to delete it is dismissed and a dialog says the map could not be opened because its save file is damaged and that Snapmap+ kept the file. A fault the shield does not handle, or one that keeps recurring, ends DOOM as before and leaves a crash record the window offers to report. See [Failure reporting](architecture.md#failure-reporting). |
| Features off | When another program has changed the game's code where Snapmap+ attaches, the affected features stay off for the session; the Snapmap+ window shows one line, "These features are unavailable in this session: ...", and those features say they are unavailable when used from the window. |

## Placed rooms and interactive worlds

Use `require("world")` to run the same script in every copy of a module. For example,
this registers a lift in each generator room. Each copy needs a solid mover named
`lift` at the first stop. The first player to enter an empty room calls the lift.

```lua
local world = require("world")
local registration = world.register_module("generator", {
    on_ready = function(room)
        room.state.lift = world.elevator(room, {
            id = "lift", entity = "lift", speed = 96,
            stops = { {0, 0, 0}, {0, 0, 192} }
        })
    end,
    on_first_enter = function(room, player)
        if room.state.lift then room.state.lift:go(2) end
    end
})
```

`world.modules(name)` lists active placements in build order. Omit the name for
all modules, use a full `maps/modules/...decl` path, or use `map-modules/generator`
or `generator` within your own mod. Lua arrays start at one. The **placement index
is zero-based** and can have gaps. Pass `room.index` to
[`snapmap.module_entities`](api/snapmap.md) and to a teleporter's destination
`instance`. A placement has a name, origin, rotation (0..7), yaw, mirror flag,
basis, local and world bounds, and a generation valid for this Play session.

- Convert positions with `room:point` and `room:local_point`, vectors with
  `room:dir` and orientations with `room:angles`. Rotations 4..7 reflect the
  frame. `room:box(lo, hi)` returns world minima, maxima, center and half extents.
  `room:contains(position, subbox)` includes each lower face and excludes each
  upper face. Supply optional local `cells` for irregular rooms or named `zones`.
- On the host, `room:entities(filter)` accepts a name or a table of `class`, `def`,
  `name` and `id`. `room:entity(id_or_name)` requires one live match. Removing
  an entity retires its handle even if another spawn gets its number.
- Each placement has its own `room.state`. Shared `on_ready` runs after binding.
  The host calls `on_enter`, `on_exit`, `on_first_enter`, `on_empty`, `on_tick`
  and `on_lockdown`. `room:lockdown(true, reason)` closes and locks room doors.
  Clients receive changes to scalar state and feature state in `on_present(room, state)`.
  Give features stable, distinct IDs in both realms. Keep handles local.
- `registration:remove()` or `:unregister()` releases all copies and their features.
  `on_remove(room, reason)` runs on unregister and map end. The underlying
  `on.modules_ready` and `on.modules_end` hooks bracket a Play session or reload.

All constructors take `(room, spec)` for local coordinates or `(nil, spec)` for
world coordinates. Handles support `:state()`, `:set_enabled(bool)`,
`:is_enabled()` and `:remove()`. Times are seconds and angles are degrees.

| Constructor | Controls and behavior |
| --- | --- |
| `world.mover` | Give a solid `entity` and two or more `stops` or `path` entries. Set `duration` or `speed`, `accel`, `decel`, `loop`, `ping_pong` and `blocked` (`stop` or `reverse`). Use `:go(i)` for a one-based stop. |
| `world.elevator` | Queues distinct calls up to `queue_limit`. Use `:next()` and `:current_stop()`. Obstructions stop the lift by default. |
| `world.door` | Supply one entity or two `leaves`, a closed and open pose, `open_offset` or `open_angles`. Call `:open()`, `:close()`, `:toggle()` or `:set_locked(bool)`. Optional `auto_open_radius`, `hold_time` and `portal_sound_door` control proximity and sound. |
| `world.rotator` | Set `axis`, `deg_per_sec` and optional `duration`, or specify `angles`. Mirrored rooms reverse handedness. |
| `world.hazard_volume` | Apply `damage` at fixed `interval` after `grace` to `players`, `ai` or `all`. Optional `archetype`, `damage_decl`, `knockback`, `fx` and `sound`. |
| `world.jump_pad` | Sweep the launch arc for `target` and `flight_time`, or set `velocity`. Use `cooldown` to space launches. |
| `world.teleporter` | Give a world point, callback or `destination = {module="generator", instance=0, anchor={0,0,8}, yaw=90}`. Travel works between disconnected rooms. Momentum follows the frames unless `momentum` is `preserve` or `clear`. The arrival pad waits for exit. |
| `world.interactable` | Give an `entity` or `at` point. The host checks Use, `reach`, optional `los`, `locked`, `hold_time` and `cooldown` before forwarding a `signal` or invoking `on_use`. |
| `world.ambience` | Bind an `environment_area`, animate `lights` with `color`, `intensity`, `fade` and `flicker`, and set a `reverb` bus at `at` or the center. Removal restores the previous settings. |

Volume bounds accept `mins` and `maxs` or `center` and `half_extents`.
[Native movers](api/physics.md) need a working clip and pusher, plus synchronization
in co-op. The engine carries riders. Arrival requires both a stopped mover and the
requested pose. `physics.try_travel` checks the destination hull before changing
position, orientation or velocity. [Sound areas](api/audio.md) use a separate
numbering system. Zero means void and nil means unavailable.


## Also in the backend

Beyond the manifest entries above, the backend `XINPUT1_4.dll` also bundles **cvar-unlock**
(developer cvars and `+<cvar>` launch options), a fixed **XInput proxy** (controller input keeps
working, connected or not), and the resident **fault-shield**. See [`README.md`](../README.md)
and [`fidelity.md`](fidelity.md).

The backend carries the **Graphics SDK** ([the guide](graphics-sdk.md)) and **Archetype Compilers** ([engine-api.md](engine-api.md)): a mod's materials may be typed
(`type layered`, `type particle`, `type distortion`, `type ribbon`, `type softsurface`, `type recolourable`, `type sky`) and may write values that change over time (`pulse`, `flicker`, `curve`); its
effects (`effects/x.decl`, `type effect`: lights, decals, shakes, flashes, screen images, blurs, flares, trails,
models, sounds, glows, environment changes, wind and particles in plain items), environments
(`environments/x.decl`, `type environment`), wound sites (`decls/gorewounds/x.decl`, `type wound`),
entity/weapon/enemy/playable-demon/logic-node archetypes (`entities/x.decl`: `type prop`, `light`, `trigger`, `volume`, `pickup`,
`fx_emitter`, `door`, `hazard`, `entity`, `enemy`, `weapon`, `playable_demon`, `logic_node`, plus the Frontier interactive world
and powerup archetypes), and baked speech lines (`sounds/` or
`audio/`, `type speech`) are written in plain fields. The build compiles each into the game's own decls (a mistake
fails the build with one sentence) and the server serves what the game reads; `type playable_demon` synthesizes a concrete
`idDemonPlayer` definition, locomotion `animWeb` and `goreGraph` so `ply:become_demon` and `require("playable")` hand over
player control on the engine's own playable-demon movement, camera, collision, replication and revert lifecycle without
inheriting a stock demon's attacks; scripts play effects at a point or on
an entity (`play_effect`), lay an environment over the view (`set_environment`, `clear_environment`), recolour an
entity's colour regions (`demon:recolour`), and use the 792 Engine API rows across 13 modules plus 18 embedded Lua
Domain Kits (`world`, `hud`, `combat`, `player`, `weapon`, `playable`, `frontier`, `squad`, `enemy` and its `enemy_*` submodules; see
[engine-api.md](engine-api.md)).

The backend also carries **mod scripts**: a mod's `scripts\*.lua` run during Play,
on the host, in one sandboxed Lua 5.4 state per mod per map, with no count or size limit of the product's own (a call still running after 5 seconds is stopped) and a
plain stop line naming the file and line; a script that fails or runs away stops only its own mod.
API version 1 registers handlers (`on.spawn`, `on.think`, `on.remove`, `on.damage`, `on.death`,
`on.pain`, `on.animation`, `on.frame_event`, `on.projectile`, `on.weapon_projectile`, `on.input`, `on.map_start`, `on.map_end`),
keeps game time
(`now`, `after`, `every`, `run`, `wait`) and writes the mod's script log (`print`, `warn`). With
entities and the world it can `spawn` its own entities and the game's (`native("...")` names the
game's own content wherever a name is taken), read any entity's position, facing, velocity, health
and animation, move, turn, push, heal, animate and remove any entity of the map, find `player.all()`,
`entities()` and `entities_near`, and `trace` lines through the world. Beyond the purpose-built
calls it reaches the whole game by name: `e:get`, `e:set` and `e:fields` read and write permitted fields
the game describes on any entity (a placed demon's team, spawn behaviour and health modifier among
them), `e:bounds()` gives the current body collision box around an entity's origin, including a player's crouching stance (two corners, or nil when it has none). `e:run_event` and `e:queue_event` run any engine event, `e:signal` fires and `on.signal` hears
SnapMap's own events on any object, `console.get` and `console.set` access cvars and `decl` opens permitted decls; what a
script or a map's `idTarget_Cvar` / `idTarget_Command` node sets in a cvar (or a script sets in a decl) is put back when the map ends, unless someone else (the player, the console, a mod's requirement) changed it since, and a cvar a quit or crash mid-map left in the game's saved settings is put back at the next start (`%LOCALAPPDATA%\snapmap-plus\script-cvars.json`). It drives demons (`move_to`, `move_done`, `face`, `turn_done`, `set_enemy`, `can_see`, `awareness`,
`path_length`, `path_points`, `find_position`, `firing_position`, `trigger`, `weapon_ready`,
`recoil`, `weapon_use` (selects by name which entry of the demon's `weaponUseBehaviorList` is its weapon-use
behaviour: the recoil clip and its weights, the trigger-hold times; the game picks `default` at spawn and
never again), `aim_point`, `equip`, `laser`, `focus_tag`, `animation_fits`, `force_animation_via`, the game's
own fire control (`fire_mode` sets the engine's fire mode so it pulls, holds and releases the
trigger by itself; `pull_trigger`, `release_trigger`, `trigger_pulled`, `held`, `muzzle_on_target`, `focus`,
`tracking`, `body_rotation`; `hold` stands a demon the engine's way and lets the engine turn it
toward its focus), gives a demon lasers of its own on the game's laser targeter (`laser_add`,
`laser_remove`) and a footstep table of their own to its rear feet (`rear_footsteps`), hides
named meshes of its model when the game shows one of its gore wounds (`wound_hides`, on a demon or
on any entity with a gore component, such as a mod's `idGoreEntity` body), starts an owned entity's
effect when a specific wound opens (`wound_effect(wound, condition)`), removes one of the demon's
named hit-test groups on a wound (`wound_disables_hit_group(wound, group)`), opens each
of a demon's gore wounds on the damage that landed inside that wound's own hit spheres as DOOM
Eternal does, where the game counts the health the wound's whole damage group has lost so two
wounds on one group open together (`wound_damage_counts`), scales a demon's additive hit
reactions by damage amount or damage name (`twitch_response`), reads which sync an entity is
bound in and its target, instigator and sync entity (`entity:sync_partner()`), scales the articulated
figure's gravity on activation (`entity:ragdoll_gravity(factor)`), reads which gore wounds are open
on an entity (`entity:wounds_open()`, the node names `ae_goreEnableByName` takes, so a body can show the
wounds its demon had), and removes one named constraint of an entity's articulated figure with the
game's own removal (`entity:break_constraint(name)`; the impulse argument is accepted and not applied); each
answers nil or false and a plain reason on an entity without the part, lets the
game's leg rig follow legs that a demon's clips pose themselves so they keep every animation layer
and still stand on slopes and steps (`posed_legs`), takes a demon's fk reference pose from the
animation its fkGraph names as DOOM Eternal does, so its head and weapon do not jump when a blend's
new clip becomes the heavier one (`fk_reference_pose`), gives a demon's animation orders DOOM
Eternal's interrupt mode so a change or a forced via blends over a blend still running rather than
waiting for it or cutting it (`eternal_interrupts`),
throws the pieces a demon's gore breaks off the way DOOM Eternal's destructibles do, each from
where its model places it at the speed and spin its decl draws, and keeps the hit away from a
piece whose decl ignores it, where the game throws them by explosions the hit joins, and lets
the pieces' explosion effect tint and fade the pieces themselves as DOOM Eternal's does
(`destructible`),
`spline_clear`, `pain_string`, `block_pain`, `request_pain` (a pain reaction asked of the engine with no hit, the clip its pain graph picks) and the rest; `animation_state` and `force_animation` work on
demons too; `monster_type` names any demon's type, `ground_below` finds the floor under a point, `note` leaves a line for a development tool when one listens (`noting`) and
`difficulty` reads the game's difficulty, `relations` reads a demon's social relations as the game keeps
them (who it hates, players, bots and demons of other teams alike), `anim_variable` sets a variable of a demon's anim web by
name, so a node that picks its clip by it plays the clip the script chose): a commanded demon waits in
the engine's own script state and keeps its pain and death, and `release` hands it back to its own
behaviour until the next command (a ported demon that has lost the player then searches with DOOM
2016's own search). A call to a name Snapmap+ does not have stops the mod's scripts with one line
naming it, even inside `pcall`. In combat it deals its own damage decls to any entity (`damage`,
`hitscan`, `radius_damage`, `explode`), fires its own projectiles from its demons (`ai:fire`, or `ai:launch` with an exact velocity for a thrown arc), sees the projectiles flying at an entity (`e:incoming_projectiles`) and
steers or explodes them, starts and stops effects (`play_effect`, `move_effect`, `stop_effect`), lets its own effects end the way DOOM Eternal ends them, a stopped model gone in that frame instead of fading and a sound already playing not started a second time over itself (`end_effects_at_once`), plays its own sounds
(`sound`), reads a tag of its md6Def or a joint (`e:tag`) and the pain a demon is in (`e:pain`); the game reports damage
(amount, decl, damage zone, direction, attacker), death, pain reactions, `ae_notify` rows and
launched projectiles to the mod's handlers. A mod whose scripts handle an input gets a **Script** node in its Toybox
category: a wire into a node runs the script's `on.input` handler for the node's name,
`node(name):fire()` raises On Fired on the mod's nodes of that name, and `vars.get` / `vars.set`
read and write the map's Integer, Number, Boolean and String variables so wired logic reacts; a map
with a Script node records the mod like any mod row. A script is checked when its mod builds: a
syntax error, compiled Lua, a `require` of a file the mod does not carry or a name of another mod
refuses the build with the file and line (scripts have no count or size limit)
on the mod's row. Scripts travel with the mod everywhere it goes (publish, download, rawmap and
prefab exports, installs); a Play runs the scripts as they were built at the last Refresh.
`owner:summon("ai/soul", "mouth", true)` creates one of the mod's AI actors at a model
tag or joint on the owner's team. It returns a child you can use immediately, or
`nil` and the reason the summon failed. The child receives its usual spawn callbacks. Set the third
argument to `true` to carry the child on the joint until `child:release_summon()`, or
`false` to spawn it freely. The child faces along the tag unless the fourth argument is
`false`, which uses the owner's facing. The child inherits the owner's faction
and social group even when SnapMap leaves their team unassigned.

An owned demon's death animation can start its ragdoll early when another hit lands.
At the beginning of that window, emit `ae_aFBeginSync` followed by an `ae_notify`
with the string `snapmap+:ragdoll_on_damage`. The next hit accepted by the host
starts that actor's ragdoll once. Immediately before the clip's usual `ae_startRagdoll`,
emit `ae_notify` with `snapmap+:cancel_ragdoll_on_damage` to close the window.
Doomforge emits these rows for source death clips that request them.

Doomforge can give one imported actor several animated models. The primary actor owns the ragdoll.
Its other models follow shared physical joints, and all models use the same simulated hair pose.
The generated bindings travel with the mod. A map author places the actor once.

`sh_scripts` reports each mod's scripts; see [Mod scripts](architecture.md#mod-scripts).
In the Mods tab a mod with scripts reads "runs scripts" on its row and has a Scripts section in
plain words (the objects its scripts drive and on which events, the Script nodes they answer and
fire, the files, which open in the Files view as text with Lua colours) and a Script log: its
scripts' state in the current or last Play, their `print` and `warn` lines and the stop line,
with Copy log. While a script is stopped, its stop line is the row's state until the next Play; a
script that does not build shows its file, line and sentence as the row's cause and on that file in
the Files view. In the Entities
tab a Script node says which script its name runs, offers the names its mod's scripts handle and
fire as its Displayname's choices, and says so when no script uses its name; an object a script
drives reads "Driven by a script in <mod>.". The **Settings > Editor** checkbox "Play Maps Whose Mods Include
Scripts" (on by default) is saved as `mods.scripted_maps`; while it is off, a map or rawmap that came with mods
carrying scripts is not opened (a published map's content that was fetched for it stays in the content cache), and
the scripts of content from elsewhere never run, whatever opened the map; your own folders' scripts always run.

## Not user-facing

Some internals of the original SnapHak are absent here or are not features you drive directly:

- The original's 5 `cs_*` SuperScript objects (`cs_invert_activator`, `cs_flyto_target`,
  `cs_test_equipped_weapon`, `cs_clone_activator`, `cs_dash`) are not in this build. (The original's six `cs_*` tuning cvars for this
  cluster are not registered either &mdash; see [unsupported SnapHak features](fidelity.md#unsupported-snaphak-features).)
- The original's `snaphak_ext` (a VFS / shader-compile library) is not in this build. The original's `snaphak_algo` engine-math
  overrides exist only as the diagnostic build's `cs_dontuse` (double-precision matrix, inverse, colour
  packing and curve evaluation; no SIMD or threading).
