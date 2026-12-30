# Changelog

Every Snapmap+ release, newest first. Beta versions are opt-in previews; the
latest stable version is what `snapmap-plus update` installs.

## v1.0.0-beta.27 -- 2026-12-30 (beta)

**Remove the redundant Check Map button from Entities**

Declaration error checks and one-click Fix actions run automatically inside the Declaration editor, removing the separate Check Map button and its false warning toast from the Entities tab.

### Fixed
- Removed the extra Check Map button from the Entities tab, eliminating its false map-readiness warning toast while keeping automatic real-time declaration checks and one-click Fix buttons inside the Declaration editor.

## v1.0.0-beta.26 -- 2026-12-30 (beta)

**Playable demons, Vulkan fixes, and map preflight checks**

Mods can now add custom playable demons, interactive 3D terminals, turrets, Bink videos, and multi-chapter campaign episodes while keeping DOOM's native visor on Default HUD. This release also stops Vulkan pixel corruption and HDR flashbang glitches on dense maps, restores map cvar and command changes on exit, and adds one-click declaration fixes and a Check Map scan.

### New
- Mods can introduce custom playable demons on DOOM's native possession, movement, and camera framework alongside mountable turrets, interactive 3D world terminals, Bink video screens, and multi-chapter campaign episodes with persistent save slots.
- In the Entities tab, Check Map scans placed objects for declaration errors before Play, the declaration editor offers one-click Fix buttons for broken list counts, shader parameters, skeleton joints, and parent links, and Copy Vec3 in the statusbar copies camera coordinates.

### Improved
- Workshop Browse now matches the website with a multi-select tag Filter menu, Sort selector, search relevance ranking, and page numbers, while every entity class and inherit now shows an accurate Description and Mods skips local authoring workspace folders.
- Running the installer or snapmap-plus migrate now checks external folders where you previously opened or saved rawmaps, accepts dropped rawmap files and folders, and offers pending content migration on startup even when Snapmap+ is already up to date.

### Fixed
- Dense maps on Vulkan no longer trigger rainbow pixel corruption, flickering environment reflections, or blinding full-screen HDR exposure flashes during Play or editing.
- Game settings changed by a map's command or cvar target nodes now reset automatically when you leave the match, return to the editor, or restart after an interrupted session, and map nodes cannot overwrite your saved config or keybinds.
- Placing objects in 3D keeps Toybox icons intact while mods finish loading, demon rune transformations and co-op demon spawns no longer crash or drop guests, console Tab completion unlocks reliably on warm boots, and legacy maps with empty shader slots play without crashing.

_Plus 9 smaller fixes and internal changes._

## v1.0.0-beta.25 -- 2026-12-25 (beta)

**Faster startup, smoother mod switches, and campaign fixes**

Starting DOOM with large mod libraries, switching mods on or off, and placing modded or campaign items in your map now finish much faster. This release also restores DOOM campaign assets that failed to prepare, prevents false map-logic errors on heavy Play loads, and smooths co-op lobbies, skins, and HUDs.

### Improved
- Starting DOOM, switching mods on or off, and browsing Toybox thumbnails finish much faster by reusing verified mod records across launches.
- Toybox previews, sound banks, and textures load on demand for items you select or place, and switches show immediate feedback.

### Fixed
- Maps using DOOM campaign effects and props prepare their campaign content cleanly and report clear errors if an asset cannot be placed.
- Heavy on-demand asset loading at the start of Play no longer triggers a false map-logic hang error, and repeat Play spawns updated demon encounters.
- Map command nodes run on the host in co-op matches while shared sessions keep interactive console cheats locked.
- Co-op sessions pace network updates, keep late host Player HUD choices, hide Praetor cosmetics on custom skins, and avoid unnecessary publish re-uploads.

_Plus 2 smaller fixes and internal changes._

## v1.0.0-beta.24 -- 2026-12-23 (beta)

**Co-op skin sync, multiplayer fixes, and Mods tab details**

Co-op matches synchronize custom player skins across players, keep modded entity snapshots aligned during Play, and enforce shared multiplayer cheat restrictions. The Mods tab also shows full details and files for Workshop subscriptions when you keep a local copy.

### Improved
- Other players in co-op now see your active custom third-person player skin while your first-person hands and HUD stay local.
- The Mods tab keeps the Enabled switch right-aligned beside the mod title and On Workshop label in Mod Details.
- Shared multiplayer sessions block gameplay console settings and Studio cheat changes so every player follows the host rules.

### Fixed
- Joining or playing modded co-op matches avoids entity snapshot mismatches that disconnected players during Play.
- Custom weapon and HUD scripts start reliably in published Play and time muzzle flash effects from local shots.
- Workshop subscriptions that match a local copy in your mods folder show their description, Toybox items, technical details, and files in Mod Details.

## v1.0.0-beta.23 -- 2026-12-23 (beta)

**Faster mod placement, per-mod toggles, and cleaner mods**

Placing modded objects and starting Play pause much less because Snapmap+ now loads and prepares audio only for the mod items your map uses. You can also turn individual mod packs on or off in the Mods tab without restarting DOOM, and Workshop updates preserve your live listing edits and screenshots.

### New
- You can enable or disable individual mod packs in the Mods tab without restarting DOOM.
- Mod authors can define player choices, weapon rigs, and single-demon encounters in their own folder files instead of listing them in mod.json.

### Improved
- Placing modded items and entering Play finish much faster by activating content and sound banks only for the mod items your map uses.
- Placing or selecting modded items includes them in your map automatically, while Apply to map handles packs that have nothing to place.
- Publishing a Workshop update preserves your live listing edits and screenshots and waits cleanly while asset thumbnails finish loading.

### Fixed
- Local maps open cleanly with a stand-in weapon when a loadout uses a disabled or missing mod, and missing room prompts name the exact mod to restore.

_Plus 3 smaller fixes and internal changes._

## v1.0.0-beta.22 -- 2026-12-22 (beta)

**Custom Blueprint modules and full HUD themes**

Place custom room modules and imported DOOM levels directly in Blueprint mode, complete with their own lighting, fog, and interactive room mechanics. You can also switch full HUD themes, crosshairs, and fonts during Play with the new Player HUD node.

### New
- Place custom room modules and imported DOOM campaign or multiplayer levels directly from Blueprint Add, with 3D previews in Studio and built-in outdoor lighting and fog.
- Modded rooms can include synced elevators, doors, moving platforms, jump pads, hazards, teleporters, and usable switches that work across rotated or mirrored copies in co-op.
- The Player HUD logic node in the Custom tab switches full HUD themes, crosshairs, and custom fonts during Play, while keeping DOOM's visor cohesive by default.

### Improved
- Custom weapons and enemies support physics tractor-beam capture, hitscan bullet tracers, arched projectiles, centerline headshots, and multi-hit attacks timed to exact animation frames.
- Exporting GLB models and animations from Studio now uses standard meter scale so exported assets open at real-world size in Blender.

### Fixed
- Player Loadout grants reserve ammo for modded weapons that use reserves, and custom weapon HUDs keep stock HUD elements hidden throughout Play.

## v1.0.0-beta.21 -- 2026-12-20 (beta)

**Explore campaign levels and switch player skins**

Explore DOOM campaign levels in Assets to select, isolate, and place props directly into your map, and switch player hand and armor models during Play with the new Player Skin node. Mods can also display custom weapon HUDs, and the Mods tab now lists your subscribed Workshop mods.

### New
- In Assets under Brush models, choose Explore on a campaign world model to orbit or fly through the level, select whole props across material seams, and place or save them from the Inspect footer.
- The Player Skin logic node in the Custom Toybox category switches players between Default Armor, Bare Hands, Praetor Suit, or custom mod skins on signal or on spawn, including in co-op.
- Weapon and gameplay mods can display custom weapon and player status HUDs that sync ammo in co-op and restore the stock DOOM HUD when you switch back.
- A Workshop mods section below Your mods in the Mods tab lets you inspect subscribed mods, open their folders, and unsubscribe directly.

### Improved
- Opening your first map, indexing large mod folders at startup, and placing your first modded or campaign asset finish much faster.
- Publish update in the Workshop dialog stays disabled when your mod files, name, description, tags, and screenshots already match the published release.

_Plus 1 smaller fix and internal change._

## v1.0.0-beta.20 -- 2026-12-18 (beta)

**Smoother editing and faster returns from Play**

SnapMap pauses less when you place modded objects or refresh your mods. Repeated trips between Play and the editor also use less memory.

### Improved
- Placing your first modded object or picking up a prefab with modded objects causes a shorter pause.
- You can keep editing while Refresh checks your installed mods in the background.
- Returning from Play is faster when the editor can reuse unchanged mod textures and Toybox items.
- If a map opens with missing mods, a blue notice explains why some objects appear as stand-ins.

### Fixed
- Repeatedly testing a map leaves much less unused data in memory, including after combat.
- Snapmap+ stops an uninstall if it detects that the mod folder changed after you reviewed what would be removed.

_Plus 4 smaller fixes and internal changes._

## v1.0.0-beta.19 -- 2026-12-17 (beta)

**Try effects and preview mod files in Studio**

Studio now shows the missing textures on models such as the large airlock. You can switch between effect variants, play video previews and check mod files before publishing.

### New
- Preview an effect in Assets, isolate a layer or draw a path for a ribbon. A single sound cue opens in the audio player.

### Improved
- Open Files in Mod Details to preview textures, models, animations and sound banks from the mod's own folder.
- Update a Workshop listing's name, description, tags and screenshots even when the mod files haven't changed.
- Placing a mod's objects now includes its shared changes automatically. They stay while the map uses those objects or assets.

### Fixed
- Campaign bosses have to spot you again after you respawn.
- Published mods show Publish update as soon as the Mods tab loads. Older Workshop mods with bundled editor definitions can load again.

_Plus 2 smaller fixes and internal changes._

## v1.0.0-beta.18 -- 2026-12-16 (beta)

**Campaign boss encounters and custom enemy improvements**

Campaign boss mods now support multi-phase boss combat, scaled health thresholds, and grounded Spider Mastermind pillars in SnapMap. Custom enemies also gain choice property switches and shared behavior for SnapMap orders, damage buffs, team fights, and BFG stun.

### New
- Modded objects can offer multi-choice property switches alongside true-or-false switches.
- Campaign boss encounters support multi-phase boss fights and scale their phase health thresholds with SnapMap health modifiers.

### Improved
- Custom scripted enemies share built-in handling for SnapMap orders, defend radius, hidden state, teleport entrances, team targeting, search, and helper cleanup.
- Scripted enemy attacks and launched projectiles scale automatically with SnapMap damage modifiers and damage buffs.

### Fixed
- Spider Mastermind boss encounters raise cover pillars flush from the floor instead of floating above it.
- Co-op BFG tendrils stun custom enemies reliably, and combining multiple AI mods preserves behavior transition order.

## v1.0.0-beta.17 -- 2026-12-15 (beta)

**Language-free mod strings and editor override fixes**

Mod labels and captions now use a single plain string table without language tags so players see the mod author's text regardless of their DOOM language setting. Existing language-folder mods still load automatically, and local editor override labels stay visible in Play.

### Improved
- Mod authors write one flat table of keys and text without language codes, and players see those labels in whichever game language DOOM uses.
- Existing language-folder string files and already-published mods load and combine automatically without manual edits.

### Fixed
- Custom strings from non-English mod catalogs and local editor overrides appear instead of blank labels across game languages and during local Play.

## v1.0.0-beta.16 -- 2026-12-15 (beta)

**Simpler Workshop updates and automatic local map upgrades**

Subscribed Workshop mods now keep one installed folder and wait for you to choose Update before downloading changed files. Local maps, rawmaps, and prefabs upgrade to your installed mods automatically and turn retired objects into selectable Unknown objects with a brief editor notice.

### Improved
- Installed Workshop subscriptions wait for you to choose Update under Subscribed before downloading changed files, applying updates in the menus or editor.
- Keeping your own copy of a subscribed mod in your mods folder takes priority and removes the duplicate Workshop folder.
- My Maps, rawmaps, and prefabs upgrade to your installed mods automatically, follow renamed objects, and show a brief editor notice.
- Objects retired by an updated mod become selectable Unknown objects in place while unsupported wires, missing materials, and removed map rules clear.

### Fixed
- Opening a local map, rawmap, or prefab after updating an installed mod no longer stops over an older recorded version unless a custom room is missing.

## v1.0.0-beta.15 -- 2026-12-15 (beta)

**Custom Blocking Volume materials and visual effects**

Mods can now add skyboxes and surface materials directly to Blocking Volumes, show live effect previews on custom tiles in the editor, and spawn spherical particle volumes evenly.

### New
- Mods can add custom skyboxes and surface materials directly to the Blocking Volume material picker without replacing built-in materials.
- Custom editor tiles can play a live visual effect preview at their placement point while you build in the editor.

### Fixed
- Custom spherical particle effects spread evenly throughout their volume instead of clustering near the outer shell, and support plain numeric effect settings.

## v1.0.0-beta.14 -- 2026-12-14 (beta)

**Faster mod transfers, smaller downloads, and live Toybox**

Workshop mods and published maps now upload and download in parallel with smaller compressed transfers, and newly subscribed mods appear in their Toybox tabs without restarting DOOM.

### Improved
- Workshop publishing, subscription sync, map publishing, and co-op lobby downloads transfer files in parallel without temporary archive copies.
- Mod textures, virtual textures, 3D models, animations, and soundbanks compress automatically before transfer and reconstruct the exact original files on download.
- Large virtual-texture packs transfer full-detail textures and rebuild distant detail levels during download, shrinking large Workshop uploads and downloads.

### Fixed
- Newly subscribed or updated mods refresh their Toybox tabs and 3D previews live in the editor without requiring a game restart.
- Browsing Toybox tabs that include objects with an empty or missing 3D model and decals enabled no longer crashes DOOM on Vulkan or OpenGL.

## v1.0.0-beta.13 -- 2026-12-14 (beta)

**Fix stock template map publishing**

Stock starting templates and maps without mods publish normally instead of failing on save because of built-in room decorations.

### Fixed
- Stock starting templates and maps without mods no longer fail to publish or get flagged as using campaign content from built-in room decorations.
- Stock particle materials using transparency atlases resolve from SnapMap archives instead of pulling unused campaign image files.

## v1.0.0-beta.12 -- 2026-12-14 (beta)

**Zero-copy local mod serving and faster cache cleanup**

Published maps now read matching mod files directly from your installed mods and active Workshop subscriptions instead of saving duplicate copies in the cache, and Clear cache reclaims unused space right away.

### Improved
- Published maps read matching files directly from your installed mods and active Workshop releases without downloading or storing duplicate cache copies.
- Unpublishing a map releases its pending publish claims and cleans up unused cached files immediately, and unfinished publish claims clear after ten minutes instead of seven days.
- Subscribers keep their active release if a Workshop mod disappears and receive updates normally if the author publishes it again starting at release 1.

### Fixed
- Clear cache is no longer blocked from freeing disk space by maps you published, old unfinished publishes, or installed Workshop subscriptions.

## v1.0.0-beta.11 -- 2026-12-14 (beta)

**Complete mod scripting API and vanilla map publishing fix**

Completes the mod scripting surface across gameplay, AI, animation, weapons, physics, rendering, audio, HUD, co-op, and SnapMap logic so scripted mods work consistently on Vulkan and OpenGL. Also fixes publishing maps that have no mods.

### New
- **Scripting:** Scripted mods can inspect and control entities, triggers, movers, rigid bodies, lights, effects, cameras, sound speakers, and SnapMap logic objects on Vulkan and OpenGL.
- **AI:** Scripted demons and bots can query navigation meshes, sense combat stimuli, link into SnapMap encounters, and react to faction hostility and state transitions.
- **Animation:** Scripted models can query skeleton joints, change surface visibility and materials, apply damage skins, and blend animation channels smoothly across frame-rate changes.
- **Weapons:** Custom weapon scripts can manage player inventory, status effects, reloads, melee swings, thrown equipment, hitscan shots, and projectile impacts.
- **Audio and HUD:** Scripted mods can drive spatial 3D sound, room reverb, custom HUD elements, fonts, notifications, and input or sound filters that restore cleanly when a match ends.
- **Gameplay:** Match scripts can adjust time scale, slow motion, difficulty, scores, teams, loadouts, respawns, and game notices within the open map.

### Improved
- **Co-op:** Players joining a co-op match in progress receive current synced variables and entity state before join scripts run, along with team, ping, and disconnect details.
- **Editor:** Custom melee and ranged spawn-behavior choices defined by installed mods appear directly in SnapMap AI spawn pickers.

### Fixed
- **Publishing:** Maps without mods publish to Bethesda.net normally even when they carry Snapmap+ map settings or navigation data.
- **AI:** Scripted demons that are not assigned to a player team detect and attack hostile targets instead of ignoring them.
- **Weapons:** Rocket and explosive projectile impact scripts fire reliably on direct hits, and stopped spatial sounds cut off cleanly instead of pausing.

_Plus 41 smaller fixes and internal changes._

## v1.0.0-beta.10 -- 2026-12-13 (beta)

**Surface map exports, co-op weapon reloads, and lobby fixes**

Snapmap+ now stays off in Campaign and Multiplayer so you can leave it installed, and GLB and OBJ exports include available normal, roughness, and metalness maps. This update also syncs compatible custom weapon reloads in co-op, improves blocking volume and brush placement, and fixes demon kill and lobby crashes.

### New
- GLB and OBJ exports include available normal, roughness, and metalness maps, upright Y-up static meshes, and untinted base-color textures.
- In co-op, custom weapons using ammo from the same mod sync clip and reserve counts on reload when host and joining players are updated.

### Improved
- Snapmap+ stays off during Campaign and Multiplayer while forwarding controller input, so you can leave it installed outside SnapMap.
- Hotspot textures auto-tile on blocking volumes, off-origin brush pieces can center on the cursor, and uninstall previews name affected saved maps, rawmaps, and prefabs.
- When upgrading an older map with missing mod files, the installer keeps other recoverable mods and campaign placements instead of stripping every mod.

### Fixed
- Co-op demon kills and lobby replays of published maps no longer crash, disbanding a party closes download waits, and decal edits keep custom materials.

_Plus 4 smaller fixes and internal changes._

## v1.0.0-beta.9 -- 2026-12-12 (beta)

**Installer reports each item's migration outcome**

The installer now shows the result for each mod, map, and prefab while upgrading older Snapmap+ content, verifies backups before changing files, and resumes interrupted upgrades on retry.

### Improved
- The installer lists each migrated, skipped, failed, or stock-only mod, map, and prefab with the reason beside the item, followed by a counts-only summary.
- Install and update verify backups before changing files, keep upgrading independent items when one fails or is locked, and resume unfinished items on retry.

_Plus 1 smaller fix and internal change._

## v1.0.0-beta.8 -- 2026-12-10 (beta)

**Campaign models in maps and prefabs**

Ordinary Bethesda.net maps open directly in PLAY. When a map uses stock campaign models, Snapmap+ can find the files in your installed copy of DOOM.

### New
- Studio shows export progress as it processes each material in a model or each asset in a folder.

### Improved
- Room prefabs keep their campaign models when you share them. Prefab Details also lists the models used by older prefabs.

### Fixed
- With view distance unlocked, the stock Default environment no longer hides distant walls in Object mode. Custom Environment FX and Play keep their fog.
- GLB and OBJ models show their outer surfaces correctly in Blender with backface culling enabled.
- When a model and its textures exceed the GLB file limit, Studio saves its base-color textures in a folder beside the model. Keep them together when moving or sharing the export.
- Changing the material on a projected decal with Apply keeps its size and orientation.

_Plus 16 smaller fixes and internal changes._

## v1.0.0-beta.7 -- 2026-12-09 (beta)

**Place Campaign entities and fix Play, prefab, and AI issues**

Lets you place Campaign and Multiplayer entity definitions from the Assets tab, keeps custom textures and models intact across Play and undo, and restores flying demon movement in resized Grid Rooms. Also fixes older mod and prefab upgrades, folder drag-and-drop, screen text mods, and editor selection boxes.

### New
- Place Campaign, Multiplayer, and SnapMap entity definitions from the Assets tab, with their models, effects, textures, and sounds loaded in the editor and Play.

### Improved
- Mods in an open map keep a Remove from map option, compatible mod updates show a corner notice instead of a blocking dialog, and leftover shader files in mods are ignored.

### Fixed
- Placed Campaign props, materials, decals, and boss demons keep their textures, models, and sounds across Play trips and undo steps.
- Changing Inherit in Entity State updates the object in one step, and Blocking Volumes, Door Nodes, and large sky models select and grab accurately.
- Updating converts older mods and prefabs whose stock files moved or disappeared, and prefabs and timelines drag into folders or move from the right-click menu.
- Custom text mods replace on-screen GUI labels, HUD messages, and Codex entries cleanly while keeping custom strings isolated to maps that use the mod.
- Flying demons navigate resized Grid Rooms normally instead of hovering in place, and Unlock View Distance removes the far black cutoff without changing environment fog.

_Plus 1 smaller fix and internal change._

## v1.0.0-beta.6 -- 2026-12-07 (beta)

**Fix co-op, publishing, migrated map caches, and asset edits**

Fixes menu corruption after publishing or co-op, false lobby kicks, custom weapon pickups and co-op script controls, missing textures on placed world models, empty entity declarations, and false missing-mod notices on upgraded saves. Also activates new Workshop subscriptions live and speeds up mod transfers.

### Improved
- Subscribing to a Workshop mod adds its Toybox objects without reopening the editor, and publishing or joining matches reuses installed mods with faster parallel transfers.
- Placed materials, models, and particles match their visual size for easy selection in the editor, with projected decal and solid or no-collision prop placement options.

### Fixed
- Finishing map publication or leaving a co-op lobby no longer corrupts SnapMap menus, and modded players are no longer falsely kicked when joining.
- Published maps let players pick up custom weapons, copied mods build without missing-material errors, and co-op scripts keep each player's controls and weapon state separate.
- Upgraded saves keep their cached mod content after startup and recover missing pieces from local backups, and mods without custom objects stop affecting unrelated maps.
- Entity State shows the full declaration for unmodified objects, and placed Campaign or Multiplayer world models load their surface and megatexture materials instead of missing-texture colors.

_Plus 2 smaller fixes and internal changes._

## v1.0.0-beta.5 -- 2026-12-06 (beta)

**Open upgraded modded My Maps saves directly from My Maps**

Fixes the update loop where upgraded modded saves still showed the earlier-Snapmap+ notice in My Maps while the installer reported nothing left to migrate. My Maps now opens your upgraded modded copies automatically, and updating links any saves already upgraded by earlier 1.0 betas.

### Fixed
- **My Maps:** Opening an upgraded modded pre-1.0 map from My Maps now loads its updated format-3 copy automatically instead of showing the earlier-Snapmap+ notice.
- **Installer:** Updating or running `snapmap-plus migrate --maps` automatically links My Maps saves that were already upgraded in earlier 1.0 betas without duplicating files, and notes when all earlier saves are already linked.
- **Compatibility:** Multi-account Windows `savegame.user` folders now resolve local save redirects reliably when opening upgraded maps from My Maps.

## v1.0.0-beta.4 -- 2026-12-06 (beta)

**Fix startup crash on Steam launches and finish per-item migration isolation**

Fixes a startup crash on Steam launches where Snapmap+ could call itself in a loop while DOOM initialized controller support, fixes a Vulkan decal texture sampling bug, and finishes isolating individual broken files across the installer and pre-1.0 migrator so one bad mod, save, or setting never stops the rest of your library from upgrading.

### Fixed
- **Startup:** DOOM no longer crashes or hangs right after launch on Steam when controller polling starts, even when no controller is plugged in.
- **Vulkan:** Fixed decal atlas texture filtering on Vulkan so decals sample their full mipmap range correctly.
- **Installer:** Installing or updating no longer fails the entire run when an older config, cache file, mod folder, loose override, or native save is damaged or busy.
- **Migration:** Maps with damaged embedded mods or missing pre-1.0 mod pieces isolate only the broken items so surviving mods, rooms, prefabs, and saves still upgrade cleanly.

## v1.0.0-beta.3 -- 2026-12-06 (beta)

**Skip leftover override copies and isolate failing mods**

Leftover mod folders in the old overrides folder that already exist in your mods folder are skipped cleanly instead of stopping migration, and individual broken legacy mod folders, loose overrides, or catalogs no longer block the rest of your library.

### Fixed
- Leftover folders in overrides that already exist in your mods folder are skipped with a notice instead of cancelling migration.
- One broken or conflicting legacy mod folder, loose override set, or string catalog is skipped cleanly while the rest of your mods, maps, rawmaps, and prefabs still migrate.

## v1.0.0-beta.2 -- 2026-12-06 (beta)

**Fix pre-1.0 map migration caps, overrides, and isolation**

Removes artificial size and file-count limits when upgrading older maps with embedded mod packages, handles indexed entity property overrides during recovery, and isolates per-map failures so one unreadable save never blocks the rest of your library.

### Fixed
- Removed artificial file size, total size, and file count limits when unpacking older maps that carry embedded mod packages during migration.
- Indexed entity overrides such as animWebs no longer stop migration when a map recovers without a missing mod.
- One unreadable or damaged map save, rawmap, or prefab is now skipped with a warning instead of cancelling migration for the rest of your library.

## v1.0.0-beta.1 -- 2026-12-06 (beta)

**Per-map mod sharing, Lua scripting, and Asset Workbench**

Maps now share and automatically download only the exact mod pieces they use, keeping your own mods separate while unavailable objects open as labeled stand-ins. This beta also adds sandboxed Lua mod scripting, the Asset Workbench with Campaign asset previews, a node-based Timelines canvas, and Workshop mod browsing.

### New
- **Mods:** Maps and prefabs share and automatically download the exact mod pieces they use into a local cache instead of whole mod folders.
- **Mods:** Missing or unavailable mod objects open as labeled stand-ins that keep their place and wires so the rest of the map still plays.
- **Mods:** Maps on this computer in the Mods tab lets you inspect cached map content, clear played-map downloads, or copy a map's mod into your own mods.
- **Workshop:** Browse, subscribe to, and inspect community mods with screenshot galleries directly in the Snapmap+ window.
- **Workshop:** Back up and restore your publishing key with a passphrase under Workshop & Publishing in Settings to manage published maps on another computer.
- **Scripting:** Mods can include sandboxed Lua scripts that run on the match host during Play for custom enemies, weapons, logic nodes, HUD text, and effects.
- **Assets:** Preview materials, textures, animated 3D models, audio waveforms, particles, environments, and DOOM 2016 Campaign assets in the Asset Workbench, then apply, place, or export them.
- **Timelines:** Wire, rewire, and disconnect timeline event calls on a new snap-grid node canvas with Auto-Layout, marquee selection, bulk time shifting, and local undo.
- **Prefabs:** Module prefabs now render in 3D in the Prefabs tab with rooms, placed objects, and separate module and object budget details.
- **Weapons:** Custom weapons appear on the SnapMap weapon wheel, support pickup animations and starting ammo options, and refill from SnapMap ammo crates, drops, and logic.
- **Co-op:** Safe client-side scripts sync custom effects, animations, HUD text, and 3D audio across co-op players without letting clients change host gameplay.

### Improved
- **Mods:** Publishing uploads missing mod content once with live MB progress and multi-part support, pinning the published copy while My Maps follows your local folders.
- **Mods:** Map Rules and Choices between mods pick which mod wins conflicting edits, while each map applies its own settings, weapon HUD rules, and sound banks.
- **Mods:** Install mods from ZIP archives or folders, refresh mods in the background with plain error messages, and view script summaries and logs in the Mods tab.
- **Assets:** Custom mod textures stream on Vulkan and OpenGL on any graphics card without changing game files, alongside custom particle physics, layered wounds, and character attachments.
- **Editor:** Searchable Settings, collapsible module groups in Entities, custom demons in AI and encounter pickers, full keyboard navigation, and immediate Load Rawmap opening streamline map editing.
- **Co-op:** Lobbies wait until every player finishes downloading the map's mod content, show per-player progress, and remove unmodded players before desyncs occur.
- **Performance:** Cached mod scans, background ZIP and mod preparation, on-demand mod views, and sub-millisecond startup checks cut editor lag and load pauses.
- **Installer:** Installing or updating upgrades earlier SnapHak and beta mods, maps, rawmaps, and prefabs with a summary, keeping surviving rooms and logic when old mods are missing.

### Fixed
- **Mods:** Installed mods no longer leak settings or replacements into maps that do not use them, and Toybox hover previews no longer add mod requirements.
- **Mods:** Stalled mod downloads cancel and resume accurately, and modded rocks and props no longer turn into black boxes after playing a map without that mod.
- **Mods:** Saving and publishing keep mod priority order, map-wide mods, and custom demon choices, while custom demon kills award proper Player Score.
- **Editor:** Unreadable My Maps saves are backed up safely instead of being silently deleted, and missing mods show a plain notice instead of a damaged-save dialog.
- **Editor:** Applying an asset or saving entity edits updates the viewport right away without resetting position, and navmesh builds time out with a reason instead of hanging.
- **Assets:** Ported demons stay in sync with the player during long glory kills, dissolve hair on death, restore pain and turn animations, and stop layered wounds drawing black.
- **Scripting:** Settings, overrides, and cheats changed by a script or mod restore cleanly on map exit or crash, and custom HUD overlays hide during pause and menus.
- **Audio:** Sound previews restore your personal audio settings afterward, solo voice capture no longer stalls on Left Shift, and custom 2D audio plays reliably.
- **Compatibility:** Mod paths and exports work with long Windows paths and non-Latin characters, controllers work on non-default drives, and map string commands are limited to verified Snapmap+ events.

_Plus 407 smaller fixes and internal changes._

## v0.2.1-beta.26 -- 2026-11-10 (beta)

**Mods keep their content loaded and load complete**

Mod objects and everything they use now stay loaded for the whole session, so repeated Play runs and editing with a mod active stop crashing. Mods that borrow campaign content now bring along everything it needs, and your old overrides and custom strings move into a My overrides mod.

### New
- A mod that borrows campaign content now brings along the models, meshes, skeletons, animations, effects, screens and images that content needs, as pointers to your own game install, so it loads complete in SnapMap.
- At install, your old loose overrides files and custom strings file become a mod called My overrides, and the old folders go to the Recycle Bin once everything in them has moved.

### Improved
- A mod's objects, including their models with mesh, skeleton and default animation, stay loaded for the whole session, so Play after Play no longer runs into freed content.

### Fixed
- Reloading a map, or adding a mod to it while the editor is open, no longer crashes the next Play.
- Installing a newer version of a mod next to the one a map uses no longer hides that mod's objects from the editor.
- Two mods that both carry the same door or character model file no longer produce a file the game refuses to read.
- A crash while a map is loading now returns you to the menu with DOOM's error instead of leaving a loading screen that never finishes.

_Plus 7 smaller fixes and internal changes._

## v0.2.1-beta.25 -- 2026-11-10 (beta)

**Each map keeps playing the exact mods it was saved with**

A map remembers the exact version of each mod it was saved with, so changing a mod later never changes a finished map, and several versions of one mod can live side by side. You can edit a game file by putting your edited copy at the game's own name, and the edits of the mods a map uses are combined, with a choice when two of them set the same field. The Mods tab also gains New mod, a read-only Files view and rows for organizing folders. Maps saved by this release do not open in beta.24 or earlier.

### New
- **Versions:** A map keeps playing the exact version of each mod it was saved with; a newer version of the same mod installs beside it instead of replacing it.
- **Edits:** Edit a game file by putting your edited copy at the game's own name; the build records what it changes instead of replacing the file.
- **Edits:** A map gets the game's text with the edits of every mod it uses, so two mods adding to one list or one body both apply.
- **Choices:** When several of a map's mods set one field to different values, you pick whose edit the map uses; the choice applies now and is saved with the map's next save.
- **New mod:** Create a mod folder from the Mods list; it comes with a working example crate you can build on.
- **Files:** A mod's Files button opens a read-only view of its folder, with each file's path and text.
- **Folders:** Organizing folders inside your mods folder now show as collapsible rows with the number of mods inside.
- **Substitution:** Your own maps, rawmaps and prefabs play with the version of a mod you have installed when the saved one cannot be obtained; community maps still stop.
- **Denials:** When a map needs a mod that cannot be obtained, you get one plain reason and what to do next instead of a damaged-save dialog.
- **Map data:** A map's mods, settings and navigation live in their own section of the map file, so the Toybox variables list shows only your own variables.
- **Sounds:** A mod that borrows stock sound events loads the game sound bank it needs, so those sounds work on the first Play.
- **Warnings:** Mod details list the build warnings about names the mod store would refuse, naming the field and the fix.

### Improved
- **Mods tab:** The header is now icon buttons like the Prefabs tab, and each row shows one status glyph that stays inside the pane at its smallest width.
- **Mods tab:** Paths, counts, console settings and row names in the details pane are coloured by kind, each with a hover note explaining it.
- **Mods tab:** A change made from the console reaches an open Mods tab within about half a second instead of waiting for a rescan.
- **Editor tweaks:** Tweaks to the editor itself apply in every map you open here, while a mod's other files only serve in maps that use it.
- **Editor tweaks:** A folder of editor tweaks alone is no longer offered for use in a map, and says it changes only this computer's editor.
- **Rebuilds:** When an edit to a mod fails to build, the last working version keeps serving and the row shows the cause.
- **Folders:** A mod folder you copy in by hand gets its own identity at its first build, so two folders with the same name never clash.
- **Maps:** Your map follows your own rebuilt mod folder when you open and save it, with nothing to confirm.
- **Maps:** Adding, removing or choosing mods marks the map as modified, so the editor asks you to save.
- **Startup:** Mod folders that were never built, or were built by an earlier release, are built again at the first start, so maps are not refused after an update.
- **Reloading:** Changed animations come back at the next map load, and a mod with companions works without restarting the game.
- **Imports:** Rawmap and prefab ZIPs install the mods they carry beside yours, and ZIPs made by earlier Snapmap+ releases back to beta.20 open again.

### Fixed
- **Crashes:** A cold My Maps launch no longer crashes a few seconds into Play with certain mods installed, and a rare crash when pressing Play after installing or removing mods is prevented.
- **Mod objects:** Objects from a mod no longer show a hidden icon above them or log a warning every frame while the cursor is on them in the editor.
- **Maps:** Opening a map whose mod folder was removed now names the missing mod and how to get it back.
- **Folders:** A profile folder with accented characters no longer makes the mods folder go missing, and a mod named like doom.old-school builds again.
- **Prefabs:** Renaming a prefab that shows a Mods or Blueprint pill no longer fails.

_Plus 108 smaller fixes and internal changes._

## v0.2.1-beta.24 -- 2026-11-04 (beta)

**Mod scenes play at the player and spawn demons**

Mods can now play a scene where the activating player stands, spawn entities at the scene node as the scene starts, and hide the HUD for the scene's duration. Installing a mod while the editor is open is also safe now.

### New
- A mod's scene node now plays its scene where the activating player stands and faces, and can put them back where they were once the scene finishes.
- A mod's scenes setting can spawn up to four entities, such as an arriving demon, at the node's placement the moment the scene starts, entrance animation included.
- Scenes can hide the health and ammo panels while they play and bring them back when the scene releases the player, during Play only.

### Improved
- A scene entry can instead play the whole scene at the node and leave the player where they are standing.

### Fixed
- Play no longer ends with an engine error when a demon walks into a scene trigger; the activation is simply ignored.
- Installing a mod while the editor is open no longer leads to a crash on the next Play or when leaving, so the session behaves as after a restart.

_Plus 1 smaller fix and internal change._

## v0.2.1-beta.23 -- 2026-11-03 (beta)

**Mod tiles can bring their own helper entities**

Mods can now give a tile companion entities such as displays, props or speakers that appear with every placed copy, move with it and switch on when the tile is used. You can also install a whole folder of mods at once and group mod folders in subfolders.

### New
- A mod can give one of its tiles up to 16 companion entities that appear with every placed copy, sit where the author put them, move with the tile and switch on in order when it is used.
- The install button now accepts several folders at once, and picking a folder that holds mods installs every mod found below it, reporting how many installed and how many were refused.
- Mod folders can sit inside organizing subfolders under the mods folder, and they are listed, rebuilt, verified and uninstalled just like top-level ones.

### Improved
- Several mods that each add extra rows to the same shared game definition are now served together instead of one of them winning.
- Mod settings accept decimal numbers such as -0.7071, not just whole numbers.

### Fixed
- Installing a mod no longer fails with an access-denied error when Windows briefly holds the old folder, and a companion whose definition cannot load is skipped with an explanatory log line instead of appearing as an empty object.

_Plus 3 smaller fixes and internal changes._

## v0.2.1-beta.22 -- 2026-11-01 (beta)

**Packages added to overrides later now get moved**

Mod packages you drop into the overrides folder after the first conversion are now picked up and moved into the mods folder. A new migrate command runs that conversion on its own, without reinstalling.

### New
- Run snapmap-plus migrate to convert your overrides packages on its own, without downloading or reinstalling anything.

### Improved
- Packages you add to overrides after the first conversion are moved into mods the next time you run update or migrate.
- Help text now reads in the same clear, sectioned style as the rest of the installer's output.

## v0.2.1-beta.21 -- 2026-11-01 (beta)

**Map-wide mods, prefab sharing and a safer installer**

Mods can now be used by a whole map without placing anything, and a mod's replaced game files apply only in maps that use it. Prefabs and rawmaps with mods are shared as a single ZIP, deleted mods and prefabs go to the Recycle Bin, and the installer now converts old mod folders for you.

### New
- **Mods:** Use a mod in the whole open map without placing anything, and the map saves, publishes and downloads it like any other mod.
- **Mods:** A mod's requirements can now set console settings to any value and run console lines when it starts and stops, restoring what they replaced.
- **Prefabs:** Export and Import a prefab as one ZIP that carries the mods it needs, installing them on import.
- **Maps:** A rawmap of a map that uses mods also saves a .zip beside it holding the map and its mod folders, so others can open it.
- **Logic:** A Set (String) node whose text starts with smp: runs a command on the activating player, while games without Snapmap+ just store the string.
- **Installer:** Install and update now run a store tool that converts mod folders from earlier releases, sending anything it removes to the Recycle Bin.

### Improved
- **Mods:** Files a mod replaces apply only while a map that uses it is open or played, unless its mod.json sets the always scope.
- **Mods:** The tab shows one list sorted by name, marks mods the open map uses with an In this map pill, and says where each folder came from.
- **Mods:** Uninstall moves the folder to the Windows Recycle Bin so you can restore it by hand, and deleted prefabs go there too.
- **Mods:** A mod folder you add, change or delete by hand is picked up automatically shortly after the folder goes quiet.
- **Prefabs:** Placing a module prefab is refused up front when it names rooms your editor does not have, naming each missing room.
- **Maps:** A map now plays with any installed mod folder that provides the content it uses, rather than one exact build.

### Fixed
- **Mods:** Leaving a play session of a map that uses certain mods no longer crashes the game while the menu loads again.
- **Mods:** A map no longer lists mods that only change the editor, so players who download it are not asked to install them.
- **Maps:** A published or lobby map whose mods are missing no longer starts without them; the download prompt appears or the map is refused.
- **Mods:** Pressing Play again on a map whose mods are downloading now waits for that download instead of restarting it.

_Plus 38 smaller fixes and internal changes._

## v0.2.1-beta.20 -- 2026-10-30 (beta)

**April 2024 DOOM support and a new mods system**

Snapmap+ now runs on the April 2024 DOOM update (Steam build 13954591) and replaces the old package system with mods: folders you install, maps that remember which mods they need, and uploads when you publish. The editor also gains unlocked view distance and map bounds, module prefabs, timeline folders, and navigation that bakes for maps played outside the editor.

### New
- **Mods:** Install mods as folders in the mods folder; a saved map records the mods it uses and activates them at the next load.
- **Mods:** A map that needs a mod you do not have asks first, then downloads and checks only what you approve.
- **Mods:** Publishing a map uploads the mods it uses so other players can play it, asking once before the first upload.
- **Mods:** A mod can bring its own sounds and sound banks, HUD movies, a multiplayer arena as a placeable module, and virtual textures.
- **Mods tab:** A new Mods tab lists your installed mods with their status, what each one adds, and buttons to verify, rebuild or uninstall.
- **Mods tab:** See which mods the open map uses, remove one from the map, or uninstall it after a preview of exactly what changes.
- **Mods tab:** An uninstalled mod moves to a removed-mods folder and comes back on its own when a map still needs it.
- **Mods:** Packages left by earlier releases are converted into mods the first time this release starts, and your old folders are left untouched.
- **Mods:** A rescan applies your mod edits to the running game, so changed definitions, models and Toybox rows show up without a restart.
- **Editor:** An Unlock View Distance toggle per map draws the whole room in the editor and in Play instead of stopping at the environment's fog.
- **Editor:** An Unlock Map Bounds toggle lets modules spread further and zooms Blueprint out enough to see the whole map.
- **Editor:** You can now place demons, player starts, spawners, path points and pickups in open air.
- **Prefabs:** Save selected modules as a module prefab and place it in Blueprint, grabbed like a duplicate.
- **Prefabs:** A Limits section shows what the selected prefab adds to each of the editor's five meters before you place it.
- **Timelines:** Create new timelines and sort them into folders that travel inside the map.
- **Entities:** Fly to entity puts the camera in front of the selected entity from either editing mode.
- **Navigation:** Maps started from the hub, a published listing or a saved slot now get custom navigation for marked boxes too.

### Improved
- **Startup:** Reaching the main menu takes about 20 seconds instead of about 160.
- **Install:** The installer checks which DOOM build you have and installs the matching release (the 2018 build stays on v0.2.1-beta.19), refusing unrecognized or mixed copies with an explanation.
- **Navigation:** Each room copy and demon size bakes on its own, so one dense room no longer fails the whole map, and unchanged rooms reuse their earlier bake.
- **Navigation:** The floor is cut around marked boxes and climbs and drops are swept clear of solids, so demons stop walking through them.
- **Prefabs:** Demons and player starts draw their real editor models in the preview instead of plain boxes.
- **Editor:** Built-in Grid Room lights scale with the room on every axis, and a resize changes only the axes you edited.

### Fixed
- **Editor:** Tab from Blueprint lands on the floor of a very tall Grid Room instead of leaving you on its roof.
- **Maps:** A very large map builds with coarser culling cells so it loads instead of hanging on the loading screen.
- **Entities:** Editing isNetworkStatic changes the counted network cost right away rather than after a map reload.
- **Prefabs:** Prefab previews read scenes written by the April 2024 build again, and a prefab created with the cursor off a box keeps its real placement.
- **Install:** The bootstrap script finds a download again, every download is checked against its published size and digest, and a refused install leaves your files unchanged.

_Plus 101 smaller fixes and internal changes._

## v0.2.1-beta.19 -- 2026-10-22 (beta)

**Published maps start again, plus safer remote delete**

Published maps that don't use add-on packages launch normally again. Deleting entities from the list now behaves exactly like pressing Delete in the 3D editor, including undo and protected objects.

### Improved
- Deleting entities from the list now follows the same rules as pressing Delete in the editor, and Ctrl+Z undoes it like any other delete.
- A message tells you what was deleted or why nothing was, and the list keeps your selection.
- Release notes now read cleanly on the website and in the installer, with command names left intact.

### Fixed
- Published maps that don't include add-on packages start correctly again instead of being rejected.
- Deleting from the list leaves unrelated entities, room doors and caps untouched, and no longer removes whatever the 3D cursor happens to point at.

_Plus 1 smaller fix and internal change._

## v0.2.1-beta.18 -- 2026-10-11 (beta)

**Build demon navigation from the editor's Start menu**

Rebuild the paths demons use from the editor's Start menu. **Build Navmesh** sits beside **Save** and does not save your map or require a player start.

### New
- **Build Navmesh** shows in-game progress and a completion message. It also works in Blueprint mode and with the green preview turned off.

### Improved
- Navigation previews refresh on map open or with **Update Navmesh** in the **View** menu. Relevant box edits mark the preview out of date.
- Play rebuilds navigation for the current map when it has changed since the last update.

### Fixed
- Every rawmap save now respects the formatting setting. Use `sh_pretty_on 1` to save these editable map files with line breaks and indentation.
- Fixed a freeze when first activating certain packaged sounds.

## v0.2.1-beta.17 -- 2026-09-18 (beta)

**Older map text loads correctly, and compatible mods combine**

Maps containing older text characters now open without the UTF-8 error. Compatible editor changes combine, while broken or conflicting packages no longer disable unrelated mods.

### Improved
- Packages can move an editor property between pages while other packages edit that property or add different properties.
- Editor actions and event responses added by packages now combine with built-in entries.
- Supported lists recover incorrect counts, numbering gaps and identical duplicates without changing your package files.

### Fixed
- Maps with older text characters no longer fail to open with "invalid UTF-8 in string." Their text remains unchanged when saved.
- Broken packages are skipped individually. Packages making incompatible changes are skipped together, while unrelated packages and built-in editor support remain available.

## v0.2.1-beta.16 -- 2026-09-17 (beta)

**Older maps convert as they open**

Supported legacy packages embedded in maps now convert during loading. You do not need to enter the map first or export a rawmap, and the original saved map stays untouched. The installer and map loader share conversion rules for declarations, resource paths and package policies.

### New
- The map loader reconstructs supported older embedded packages, including their legacy requirements, strings and manifest resource imports, before normal compilation.
- The guide explains each kind of package-related DOOM prompt and what happens to the map and installed files.

### Improved
- Package IDs accept uppercase letters and surrounding whitespace automatically. Display names keep their capitalization, asset files stay untouched, and the installer backs up corrected descriptors. UTF-8 byte-order marks in package.json are also accepted.
- Loose override migration uses my-overrides, adding a numeric suffix if necessary. Existing packages keep their grouping, and fresh installations include an empty starter package.
- Original SnapHak onboarding and older Snapmap+ packages use the same conversion rules as map-carried content; disk migration retains backups of the originals.
- Installation continues to ask for consent only when required resources are missing, installs complete bundles and resumes the same map request without restarting DOOM.

### Fixed
- Maps retain different complete bundles that share a package ID instead of letting one replace the other's embedded content. Installing a missing variant also preserves other variants needed by that map.
- Locked temporary files no longer block another map after their game resources have been released.
- Unchanged declarations imported from the installed game may finish with the engine's normal fallback instead of causing the entire map to be refused. Modified declarations still require successful activation.
- An installation rollback no longer replaces the original error with a generic cancellation notice; normal cancellation does not show an error.

## v0.2.1-beta.15 -- 2026-09-16 (beta)

**Packages from earlier releases convert automatically**

Installing or updating Snapmap+ now converts packages made for earlier releases to the current format before the new files are copied, keeping your originals byte for byte. A single broken package no longer stops the rest of your library from loading.

### New
- Install and update convert packages from earlier releases to the current format, including loose files, manifests and shader includes, before the new runtime files are copied.
- The migrate-overrides command runs the same conversion for manually copied files and for older packages unzipped into your overrides folder later.
- Originals are moved byte for byte into a separate backup folder that is never loaded or deleted automatically, so you can undo a conversion by hand.

### Improved
- Each package converts completely or not at all, and an interrupted run is finished or restored on the next attempt without ever overwriting a path that appeared in the meantime.
- A package with a problem of its own is skipped on its own while every other package still loads, and sh_packages lists each skipped package folder with its reason.
- A package that cannot be converted is reported with the reason and left untouched on disk, so you can fix it and run the conversion again.

### Fixed
- A failed modded-map load now restores local resources and rolls back its new packages, allowing another installation attempt without restarting DOOM.

_Plus 2 smaller fixes and internal changes._

## v0.2.1-beta.14 -- 2026-09-16 (beta)

**Complete mod packages travel with maps, with steadier editor previews**

Author packages with one `package.json` and an `assets/` tree using extracted engine paths. Maps carry their complete authored packages, reuse resources already installed on another player's machine, and preserve their own gameplay values without changing that player's local files.

### New
- Packages use `package.json` for identity, requirements, localized strings and supported presentation settings, with game resources under `assets/`. Package authors no longer need separate manifest files or hand-written mappings for every resource.
- Maps carry the complete packages whose gameplay resources they use, including nested components and their editor support. When resources are missing, an in-game prompt installs the complete supplying bundles and continues loading without restarting DOOM.

### Improved
- Installation checks use available resources, so a different package name, grouping or local gameplay value does not by itself trigger another installation. Each map's authored values remain active in Play and Edit without rewriting local packages or game archives.
- Compatible changes from multiple packages and built-in overrides compose against the original resources, including supported MD6 collections and animation events. Conflicting edits report the resource and contributing packages.
- Unchanged vanilla SnapMap resources and editor-only exposure do not cause packages to be embedded. Ordinary stock-entity authoring retains vanilla compatibility when it needs no additional gameplay resources or features.
- Package discovery and delivery no longer impose fixed package-count or total-payload quotas; available memory, storage and engine limits still apply.
- An interrupted or failed installation cancels the whole new install group instead of leaving part of a package behind.

### Fixed
- Packages installed from a map stay available in your library after you leave that map, so you can use them in new maps.
- Package refresh preserves unchanged editor caches and restores World Text fonts, preventing the associated toybox disconnects. Custom entities and inherited Doors entries receive their intended editor properties.
- Resource classification no longer creates declarations while inspecting them, preventing a crash caused by declarations retaining released skeleton data.

## v0.2.1-beta.13 -- 2026-09-13 (beta)

**Simpler map rendering and navigation on default boxes**

Map Rendering no longer needs an enable switch: all seven settings stay editable, and leaving View Distance and Fog Strength at their defaults restores each module's original environments automatically. AI Navigation now also works on Blocking Boxes that still use their inherited default dimensions.

### Improved
- All seven Map Rendering settings are always editable, with distance and fog each falling back to the module's original environment at their default values instead of using a separate enable switch.
- Blocking Boxes that keep their inherited default dimensions now support AI Navigation, including in maps created before Snapmap+ was installed, so you do not need to resize a box or recreate the map.

### Fixed
- A Fog Strength of zero now restores native fog, including a module's built-in fog.
- Maps saved with the former enable switch turned off load with native defaults instead of applying values that were never meant to be active.

## v0.2.1-beta.12 -- 2026-09-12 (beta)

**Map rendering controls and reliable Grid Room placement**

Adjust view distance and fog per map, place objects inside tall Grid Rooms, and restore the game's original environments when customization is off. Reset resized rooms and remove package-dependent content to return otherwise stock maps to vanilla compatibility.

### New
- DOOM's **Settings / Properties** panel now offers **Custom Rendering**, with view distance and fog strength, range and color controls saved inside each map on OpenGL and Vulkan.

### Improved
- Turning **Custom Rendering** off restores each module's original environment, while saved custom values remain available when re-enabled.
- Restoring every Grid Room to its original dimensions and removing package-dependent content permits otherwise stock maps to load in vanilla after saving with **Custom Rendering** off.

### Fixed
- Objects can be placed inside tall resized Grid Rooms, and resizing refreshes the faint native placement grid.
- **Grid Room Size** no longer inherits the **Grid Offset** field's 0-63 input range; dimensions still clamp to the door and portal limits.

## v0.2.1-beta.11 -- 2026-09-12 (beta)

**Resizable Grid Rooms, a rawmap File menu and steadier navigation**

Resize individual Grid Rooms in DOOM's Module Properties, open and export rawmaps through the File menu, and keep navigation previews steady after moving or duplicating boxes. Navigation baking runs in the background, with fixes for dense routes and rotated climb approaches.

### New
- Classic and modern Grid Rooms have independent X, Y and Z dimensions under **Grid Room Size** in DOOM's **Module Properties**, including Blueprint mode. Doors retain their size and placed objects retain their local positions and sizes; built-in lighting, collision and navigation adjust to the room. **Players need Snapmap+ to load maps with resized Grid Rooms; vanilla and console players cannot use them.**
- The **File** menu can load rawmaps and export the open map, including unsaved edits, with **Save Rawmap** and **Save Rawmap As...**. Opening a rawmap protects the saved map it opened over by default, and changing maps resets the export destination.

### Improved
- Navigation previews retain box shapes from the latest complete map snapshot instead of returning to stale spawn positions during live flag refreshes. Placement and module movement refresh the snapshot without requiring a save.
- Preview baking runs in the background to reduce editor stalls. Refused bakes report their reason; route-limit diagnostics can mark affected volumes red, and `sh_perf` reports editing costs.

### Fixed
- Duplicated boxes sharing an ID retain navigation when their owning module is unambiguous. Until the IDs are unique, refreshes read the whole map; IDs assigned across modules still refuse the bake.
- Dense bakes no longer hit the former 2,048-traversal candidate cutoff, and repeated path-search candidates cannot overflow the native queue. Engine route limits still apply.
- Climb approaches clear the physical rotated box and select traversal animations for each anchor height, repairing blocked approaches without changing the authored surface.

## v0.2.1-beta.10 -- 2026-09-10 (beta)

**Connected navigation for custom bridges and ramps**

Navigation now follows the exposed surfaces of rotated and intersecting Blocking Boxes, with repairs for demons crossing bridges and returning to module floors. Editing refreshes the bake automatically, and the green preview is visible on both renderers. Existing navigation marks migrate without manual retoggling.

### New
- Weapon packages can select ammo presentation from the weapon's capacity, including the existing infinity display, without changing ammunition or gameplay.

### Improved
- Rotated boxes, floating decks and intersecting structures bake from their exposed walkable surfaces. Shared supports retain contact, while buried surfaces are removed.
- Moving, rotating, copying or deleting boxes refreshes navigation. Each placed module keeps its own bake, including maps with multiple Grid Rooms.
- Platforms can connect directly, with gap leaps where the demon's native traversal data allows them. Modules that already contain climbs can receive additional custom traversal links.

### Fixed
- Repaired bridge and ramp-to-floor transitions by preserving floor contact, rebuilding navigation visibility and keeping marked volumes out of the native avoidance obstacle list. This also applies to maps saved with the replacement AI Navigation marker.
- Dense bakes respect the engine's connection limits. Candidates that cannot fit are refused before loading, preventing the associated Play failure.
- The green navigation preview now displays correctly in the OpenGL editor as well as Vulkan.

## v0.2.1-beta.9 -- 2026-09-08 (beta)

**Marks take effect on Play, and the bake no longer crashes**

Climb links are now placed to suit each demon, so more of your platforms are reachable, and marks ticked during a session reach the bake without a save-and-reload. Several crashes around map building and console commands are gone, and reports now say which renderer you were running.

### New
- Feedback and crash reports now carry which renderer version of the game you are running, shown as a Renderer line, so renderer-specific bugs can be told apart.

### Improved
- Climb links are placed along a ledge where each demon can actually stand, so a demon whose climb starts further out no longer loses the edge, and platforms that no demon could reach become reachable.
- Six dash and meathook tuning settings that nothing could ever read are no longer offered, and the documentation no longer lists them.

### Fixed
- Surfaces you mark during a session now reach the navigation bake without saving and reloading the map.
- The game no longer dies with a fatal error while building a map that has live navigation marks.
- Console commands that edit game data now run on the game's own thread, ending the crashes some players hit when using them.

_Plus 6 smaller fixes and internal changes._

## v0.2.1-beta.8 -- 2026-09-07 (beta)

**Demons walk and climb your own geometry**

Mark the Blocking Boxes you build in DOOM's own object settings and Snapmap+ bakes navigation onto them at map load, so demons walk and even climb onto your platforms. Snapmap+ also now runs on both the Vulkan and OpenGL versions of the game.

### New
- An AI Navigation switch on any Blocking Box, in DOOM's own object settings, marks its top surface as ground demons may walk on.
- Demons now climb onto marked surfaces well above step height, using the animation that suits each one.

### Improved
- Snapmap+ attaches to whichever DOOM executable is running, so everything keeps working after you switch between Vulkan and OpenGL.
- The installer now spots the game running under either renderer and asks you to close it instead of failing on a locked file.

### Fixed
- Marks made during a session survive pressing Play instead of being quietly discarded for the rest of the session.
- The Entity State tab accepts valid values again instead of rejecting them as unknown and suggesting ones the game refuses.

_Plus 23 smaller fixes and internal changes._

## v0.2.1-beta.7 -- 2026-09-03 (beta)

**Release notes you can actually read**

Each release now ships one short, hand-written entry instead of a wall of commit messages, shown the same way on the website, the releases page and in the mod's own history command. Snapmap+ also tidies away a stale log file left behind by an earlier rename.

### New
- The history command lays its notes out for a terminal and can show any version you name.

### Improved
- Every release now comes with one short, reviewed summary shared by the website, the releases page and the mod itself.

### Fixed
- The leftover log file from the old naming no longer sits alongside the current one.

## v0.2.1-beta.6 -- 2026-09-03 (beta)

**Mod packs install and play in one step**

A map that needs mod packs now installs all of them from a single prompt and
plays straight away, instead of asking once per pack and sending you back to
restart DOOM.

### New
- Install every mod pack a map needs from a single prompt.
- Play a map's mod pack straight after installing it, with no restart.

### Improved
- The mod-pack consent prompt uses a dialog that cannot delete anything.
- Logs and crash records are rolled aside instead of growing without limit.

### Fixed
- Choosing Yes on the mod-pack prompt now actually installs the pack.

_Plus 15 smaller fixes and internal changes._

## v0.2.1-beta.5 -- 2026-08-26 (beta)

**Packages carry their own images and text**

An override package can now ship the pictures and names for the content it
adds, so a mod that adds an entity no longer borrows another demon's Toybox
tile or asks you to hand-edit a file every other mod shares.

### New
- Packages can ship their own images and their own text.

### Improved
- Your own overrides move into a package you can name, share and uninstall.
- An added entity survives a playtest and stays usable in the editor.

### Fixed
- Two packages whose names differ only in letter case no longer conflict.

_Plus 3 smaller fixes and internal changes._

## v0.2.1-beta.4 -- 2026-08-21 (beta)

**Override packages and a real asset browser**

Overrides become self-contained packages that can overlap without refusing each
other, and the asset browser gains sound auditioning, pinning, folder trees and
29 new textures.

### New
- Add declarations DOOM never shipped, through override packages.
- Pin a shortlist of assets, and browse sounds by soundbank as a folder tree.

### Improved
- Overlapping override packages compose instead of refusing each other.
- Prefab previews are interactive, and the Studio workspace is unified.

### Fixed
- Every material is searchable, and a timeline larger than 1 MB opens.

_Plus 57 smaller fixes and internal changes._

## v0.2.1-beta.3 -- 2026-07-28 (beta)

**Settings that stick, and keyboard paging**

The editor remembers your Entities menu and override-loading preferences
between sessions, lists and dropdowns page from the keyboard, and text fields
copy and paste.

### New
- Page through lists and dropdowns from the keyboard, and copy and paste in
  text fields.

### Improved
- Entities menu and override-loading settings persist between sessions.

### Fixed
- Recovering from a fault during a play transition no longer causes a second
  crash.

_Plus 7 smaller fixes and internal changes._

## v0.2.1-beta.2 -- 2026-07-21 (beta)

**A community section on the site**

The website gains a Community section backed by GitHub Discussions: sign in with
GitHub to post, comment, reply and react, with search, sorting and tags.

### New
- Post, comment, reply and react in a new Community section, using your GitHub
  sign-in.
- Browse the community with search, sorting, tags and a rich-text composer.

### Improved
- The site is redesigned, with a mobile menu and a Discord link in the nav.

### Fixed
- Console commands for Snapmap+ settings work without turning on developer mode.
- Turning the user override layer off now sticks across restarts.

_Plus 18 smaller fixes and internal changes._

## v0.2.1-beta.1 -- 2026-07-19 (beta)

**SnapHak becomes Snapmap+**

The project is renamed Snapmap+, and your saved content moves into a folder of
its own under your local app data.

### New
- Snapmap+ keeps your maps, prefabs and overrides in their own folder.

### Improved
- Existing content is migrated once, and the move is verified before the old
  copy is removed.
- The installer carries a version resource and manifest, so fewer antivirus
  tools flag the download.

_Plus 1 smaller fix and internal change._
