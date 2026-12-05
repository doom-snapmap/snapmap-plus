# Making a mod

A mod is a folder in `%LOCALAPPDATA%\snapmap-plus\mods\`: a `mod.json` and folders named for what the files in them
are. You name your files by their place in that folder and refer to them by the same names. Snapmap+ gives the mod
its identity and keeps its names apart from the game's and from every other mod's; you never write it.

## The folder

| Folder | Holds | The game's name for it |
|---|---|---|
| `materials/` | materials (`.decl`), including the [Graphics SDK's](graphics-sdk.md) `type layered` and `type particle` | material |
| `images/` | images (`.bimage`) | image |
| `meshes/` | models (`<name>.md6.decl`), their meshes (`.bmd6model`) and skeletons (`.bmd6skl`), static models (`.bmodel`), destructible models (`.dmodel`), particle models (`.pmodel`) | md6Def, model |
| `collision/` | the collision models of an md6 mesh, at the mesh's path: `collision/<mesh path>/collision/<name>.bmodel` (the render model) and `<name>.bcm` (the collision mesh); a text names one as `collision/<mesh path>/collision/<name>` and it reads as `md6/mods/<salt>/...` | model |
| `animations/` | animation clips (`.bmd6anim`) | anim |
| `effects/` | effects (`.decl`): lights, decals, particles, shakes, ribbons, played together | fx |
| `environments/` | environments (`.decl`): fog, bloom, colour and the rest of how the level looks, laid over the view ([Graphics SDK](graphics-sdk.md#environments)) | env |
| `particles/` | particle systems (`.decl`) | particle |
| `entities/` | entity definitions (`.decl`), including [Archetype Compiler](engine-api.md#snapmap-archetype-compilers) files (`type prop`, `type light`, `type trigger`, `type volume`, `type weapon`, `type pickup`, `type fx_emitter`, `type door`, `type hazard`, `type entity`, `type enemy`, and `type logic_node`) | entityDef |
| `sounds/` | sound definitions (`.decl`), Wwise banks (`.bnk`, in `sounds/` itself) and plain sound files (`.wav`) | sound |
| `audio/` | plain sound files (`.wav`) a script plays, and lines of speech (`.decl` beginning `type speech`), which Snapmap+ records as `audio/<name>.wav` when it builds the mod | |
| `scripts/` | Lua scripts using the [DOOM 2016 Engine API and Domain Kits](engine-api.md) (`.lua`), and in `scripts/lib/` the ones loaded with `require` | |
| `movies/` | Flash movies (`.bswf`) and their atlases | swf |
| `programs/` | render programs, for the rare mod that carries its own (`permutations/` and `spirv/` below it) | renderProg |
| `map-modules/` | SnapMap modules and the files the game opens beside them | snapModule |
| `virtual-textures/` | a private virtual-texture family (`vt-baker.md`) | |
| `atlases/decals/`, `atlases/lights/`, `atlases/transparency/` | atlas images a converter writes | |
| `editor/` | Toybox tiles and tabs, property sheets, settings and translated labels | SnapMap editor |
| `decls/<kind>/` | other declarations in a folder named for their type, such as `decls/damage/` or `decls/breakable/` | |
| `native/` | DOOM's own files your mod changes, at DOOM's own path: `native/generated/decls/entitydef/ai/conductor.decl` | |

An articulated figure can name a custom collision shape with `model custom( "collision/<path>.lwo", ... )`.
Place its compiled hull at `collision/<path>.bcm`. SnapMap+ includes that hull when a map uses the figure.

Snapmap+ keeps the permanent ID in `mod.json` and writes build information to `.build/manifest.json`.
You can leave `.build/` out of source control and ZIPs. Refresh recreates it from the mod’s files.

After editing a mod's files, press **Refresh** to build your changes. Opening the Mods tab displays the current library. Placing or removing a modded object updates **This map** automatically. You can browse Toybox previews without asking Snapmap+ to rebuild anything.

Building the example crate produces this layout in the data folder.

```text
snapmap-plus/
├── mods/
│   ├── snapmap-plus.json
│   └── spark-crate/
│       ├── mod.json
│       ├── entities/
│       ├── effects/
│       ├── editor/
│       │   ├── toybox.json
│       │   └── strings/en.json
│       ├── scripts/
│       └── .build/
│           └── manifest.json
└── cache/
    ├── served/
    └── content/
        ├── units/
        ├── files/
        ├── served/
        └── partial/
```

The shared `mods/snapmap-plus.json` records local mod identities and publishing history. Snapmap+ maintains it.
Snapmap+ writes prepared local files into `cache/served/` when the game needs them.
Opening a published map or importing a rawmap or prefab ZIP puts its verified units and files in `cache/content/`.
Each unit lists the files its map needs. Their contents are stored once by hash under `files/`.
`content/served/` records which of those files each map's mods use; the game reads the files themselves from `files/`. Interrupted downloads can resume from `partial/`.
Opening another published map reuses files already present and fetches any missing ones. Playing a map leaves the author's `mods/` folder alone.
When you upgrade, the installer keeps the exact units used by your older maps and prefabs. For a separate old export, supply its original mod build or a self-contained export.

A file beside `mod.json` (a README, notes) and a folder whose name starts with `.` are not part of the mod. A file in
any other top-level folder (`assets/` and `game/` included) is a mistake the build names, file by file.

### `native/`

`native/` holds only the DOOM files you change, each at DOOM's own path below it. The DOOM files your mod uses without
changing them are found by the build and never copied; a copy that is the same as DOOM's own file is not needed, and
the build says so. A binary in `native/` (a model, an image) replaces DOOM's file only in the maps that use the mod.

Two installed mods can edit different fields of the same stock Toybox row or editor settings declaration. Both
changes apply. If both set the same field differently, the mod whose salt sorts first supplies the value.
Removing that mod reveals the remaining mod's value.

Put your editor changes in `editor/`. Snapmap+ discovers each JSON file directly in that folder.
You can keep everything in `editor/toybox.json` or group tiles, sheets and settings into separate files.
The [editor authoring guide](editor.md) covers moving existing items, sharing a tab across mods and arranging property sheets.

A file that is not in a folder of the mod gets one of two sentences, depending on whether DOOM holds a file at that
path:

- `This mod was not built: <path> is in none of the mod's folders, and DOOM has no file at that path. Put each file in
  the folder for its kind: ...` (the sentence lists the folders, each with an example).
- `This mod was not built: <path> is DOOM's own file, outside native/. If you changed it, move it to native/<path>; if
  you did not, delete it: the build finds DOOM's files the mod uses by itself.`

A file in `native/` at a path DOOM does not hold is the mod's own, not DOOM's, and the build says where it belongs:
`This mod was not built: native/<path> is not one of DOOM's files, so it is the mod's own; move it to <the folder for
its kind>.`

## Names

**A name that begins with one of your folders is yours; every other name is the game's.**

- In a decl you write `materials/crate_glow`, `images/crate/rust.tga`, `meshes/boss/body.md6`,
  `animations/boss/walk.md6anim`, `effects/sparks`, `entities/crate`, `decls/damage/crate_burst`. A decl is named by its
  path without `.decl`; an image as materials name images, with `.tga` for the `.bimage` file.
- `models/monsters/imp/imp_skin`, `textures/guis/...`, `art/...` and every other name are the game's own, written as
  the game writes them.
- The game keeps a few names that begin like one of your folders (452 under `effects/`, one under `particles/`). To
  name one of those, write `native:` before it: `native:effects/explosion`.
- Put English labels in `editor/strings/en.json` and translate individual keys in the corresponding language file.
  An engine declaration refers to a key as `#str_<key>`. Reusing an existing game or Snapmap+ string key edits its caption.
  A translation missing in the active language falls back to the English entry.
- In a script a call that takes one of your mod's things takes its name without the folder (`play_effect("sparks",
  pos)` plays `effects/sparks.decl`, `spawn("crate", pos)` places `entities/crate.decl`); `native("...")` names
  DOOM's.
- A published map carries the files of your mod that what it places reaches. A script reaches every file it names
  in a call or in any string, written out. When a script builds a name while it runs (`"effects/boss_" .. n`),
  say so once with `uses("effects/boss_")`: the start of a path in your mod's folder. Every file under it then
  travels with the script. The Files view shows, for each file, **Why included**, and marks a file no published
  map would carry.

### A sound's event name

A sound decl is named for the Wwise event it plays: `sounds/hit.decl` plays the event `play_hit`, so in a bank of your
own name that event `play_hit`. Snapmap+ keeps your mod's events apart from DOOM's and from every other mod's; you never
write anything for that, in the decl, the bank, a text (`sounds/hit`) or a script (`sound(self, "hit")`,
`audio.post_event("play_hit")`). The file's name is the event's, so name it with letters, digits, `_` and `-` only:
a `.` in it stops the build. Refresh warns when a sound in `sounds/` names an event none of your banks holds, since
that sound would be silent. To play one
of DOOM's own events, name it by its event name (`soundShader = "play_arcade_ui_17";`): every DOOM event is a sound of
that name. To change how that event sounds for one tile, put its settings in `decls/sound/titan_beam_2.decl` and
refer to `decls/sound/titan_beam_2` on that tile. The leaf chooses the stock event `play_titan_beam_2`.
Other uses of the stock event keep their own settings.

## A small mod from an empty folder

A crate that throws sparks and glows when it is hit. It draws the game's own SnapMap crate and the game's own sparks,
so the mod carries no binary file.

1. Make the folder yourself (or run `sh_mods new "<name>"` in the console to start a folder with an example crate of its own):

   ```
   %LOCALAPPDATA%\snapmap-plus\mods\spark-crate\
     mod.json
     entities\crate.decl
     effects\crate_sparks.decl
     editor\toybox.json
     editor\strings\en.json
     scripts\crate.lua
   ```

2. `mod.json`, the mod's own part (Snapmap+ adds its ID under `"snapmap-plus"`, the first time it scans the folder):

   ```json
   {
     "name": "Spark crate",
     "description": "A crate that throws sparks when it is hit.",
     "author": "you"
   }
   ```

3. `entities/crate.decl`, the game's SnapMap crate under a name of the mod's own:

   ```
   {
   	class = "idProp_Coop";
   	edit = {
   		renderModelInfo = {
   			model = "models/snapmaps/props/new/crate01.lwo";
   		}
   		clipModelInfo = {
   			type = "CLIPMODEL_AUTO";
   		}
   		dynamicObstacle = true;
   	}
   }
   ```

4. `effects/crate_sparks.decl`, a [Graphics SDK effect](graphics-sdk.md#effects) that plays one of the game's own
   spark particles:

   ```
   {
   	type		effect
   	particles {
   		use		env/sparks/sparks_med_01
   	}
   }
   ```

5. `editor/toybox.json` gives the crate a tile and a tab.

   ```json
   {
     "tabs": { "crates": { "title": "crate_category" } },
     "tiles": {
       "crate": {
         "entity": "entities/crate",
         "base": "prop/prop_base",
         "title": "crate_name",
         "description": "crate_desc",
         "icon": "textures/guis/snapmaps/entity_icons/prop/crate01",
         "tab": "crates"
       }
     }
   }
   ```

6. `editor/strings/en.json` supplies the labels.

   ```json
   {
     "crate_name": "Spark crate",
     "crate_desc": "Throws sparks and glows when it is hit.",
     "crate_category": "Spark crate"
   }
   ```

7. `scripts/crate.lua` runs the effect when the crate takes damage.

   ```lua
   api = 1

   on.damage("crate", function(crate, hit)
     play_effect("crate_sparks", crate)   -- the effect plays on the crate and follows it
     crate:glow(1, 0.45, 0.1, 0.3)   -- an orange glow, fading in over 0.3 seconds
   end)
   ```

8. Press **Refresh** in the Mods tab. The build reads every file as the game will and says in one sentence what to
   change if something is wrong. Open SnapMap; the crate is in the Toybox under **Spark crate**.

What the game is handed is the same files under the mod's identity: `entities/crate.decl` is served as
`generated/decls/entitydef/mods/<salt>/crate.decl`, the row's `entityDef` as `mods/<salt>/crate`, `#str_crate_name`
as `#str_<salt>_crate_name`. A material of your own goes in `materials/` and is named the same way
(`customMaterial = "materials/crate_rust"`); the [Graphics SDK](graphics-sdk.md) shows two.
## A demon in SnapMap

The Toybox places an encounter. Its conductor chooses the actor to spawn. The actor's own definition and
its parents supply the demon's health, model and behavior. Both a directly placed Baron and the Toybox
Baron can therefore use the same combat behavior.

To give a port a SnapMap encounter class, add a row beside the stock rows in your copy of the encounter
conductor (`native/generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl`).

```
item[18] = {
	aiType = "SPAWN_AI_TYPE_MANCUBUS 524288";
	entityDef = "entities/my_demon";
}
```

Use the stock demon's flag and a number unique to your mod for each port. Use that same number in its single encounter
(`memberType = "524288";`) and, if supplied, its score (`aiType = "524288";`). Doomforge writes these rows for you.

A Follow Path action wired to a path point gives the game control of the demon while it follows that path.
A demon with a scripted ranged attack can follow it even when its attack never requests a move.

The Toybox, Single Demon Encounter, Encounter List and Miniboss pickers let authors place the demon's own encounter.
The selected single always spawns its actor. Stock encounters, waves and director tables keep their shipped contents.
A map's AI Filter offers up to eleven distinct port classes. Additional ports share a class, preferring a port with
the same stock stand-in. The filter, class modifiers and type-based score then follow the shared class.

Selecting a Toybox demon in **Entities → Entity State** opens its placed encounter. The panel shows the class,
the definition it inherits and the values changed on that placement. To read the demon's shared actor definition,
open its file under `entities/` in the Mods tab. The same rule applies to pickups. An unmodified pickup can show
an empty `edit` block and still inherit its model and interaction.

For a boss bar, select the demon in a Miniboss Event and enable **Show On HUD** and **Show Health Bar**.
Set Point of Interest wired to the placed encounter marks its living demon. Clear Point of Interest removes the marker.

To place a demon directly, select an Unknown in **Entities → Entity State**. Set **Inherit** to the demon's full actor
name, such as `ai/demon/baron_coop` for the stock Baron or `mods/zjpq12lo/ai/demon/tyrant` for the Eternal Demons
Tyrant. Set **Classname** to `idAI2` and click **Save**. Position and orientation are enough. The actor definition
supplies its health, model and behavior. Add an override only for a property you want to change on this placement.
Once spawned, the same actor uses the same team relationships, movement and combat behavior through either placement.
A Toybox encounter also controls when the demon spawns and which encounter events fire.
A published map that uses this named mod actor can carry its actor slice.

An existing placement can also define its actor inline. Its `edit.aiEditable.behaviors.decl` must identify one
registered brain in the owning mod for the Enemy SDK to run it. A published map carries the slice of each mod file an
inline reference names.

**For Each AI** visits both named and inline demons. Its iterated actor can receive **Set Point of Interest**,
**Clear Point of Interest** or **Kill** through an **AI Proxy**.

## A mod with nothing to place

Some mods change the game and give the author nothing to place: no Toybox row, no module. A player-side change is one
(different hands, a console setting, a change to a DOOM file), and so is a set of scripts that run when the map starts.
A map uses such a mod as a whole: in the Mods tab, select the mod with the map open in the editor and press **Use in
this map** in its In this map block, which then reads "In this map: the whole map uses it". Save the map. In the
editor's own Play the mod applies at once. When you publish the map, what the mod changes for the whole map goes with
it (its changes to DOOM's files, its scripts that belong to no one object, its requirements and settings), and a player
who opens the map gets it with the map, in that map only. **Remove from map** in the same block takes it out again.

A mod that has something to place never needs the button: place its objects from the Toybox, and the map carries the
pieces of the objects you placed and nothing else.

The editor's Play shows you the map as a player will get it. While you play, your mod serves only the pieces the map
carries: what the placed objects reach, and what the mod gives the whole map. If the game asks for another file of
your folder, Play still serves it so your test goes on, the log says `MODS: closure miss` with the file, and the Mods
tab lists it under **Not carried by a published map** with the line to add. Such a file is one nothing the map places
names: name it from the object that uses it, or declare it as the tab says, then press Refresh.

**Worked example: bare hands.** First-person hands that are the campaign's pre-suit arms, and a third-person body that
wears them, in the maps that use the mod.

```
%LOCALAPPDATA%\snapmap-plus\mods\bare-hands\
  mod.json
  entities\player_tp_body_bare.decl
  meshes\tp_body_bare.md6.decl
  native\generated\decls\entitydef\player\coop.decl
```

`mod.json` names the mod and the console setting the hands slots need while a map uses it:

```json
{
  "name": "Bare Hands",
  "description": "Bare arms in the maps that use this mod.",
  "requirements": { "cvars": { "g_weaponDoomMPUseDoomHands": "1" } }
}
```

`meshes/tp_body_bare.md6.decl` is the multiplayer body's model with the campaign's bare arms mesh:

```
{
	init {
		inherit "player/mp/tp_body_mp.md6"
		mesh "md6/player/human/base/assets/mesh/arms.md6mesh"
	}
}
```

`entities/player_tp_body_bare.decl` is the multiplayer third-person body drawing that model:

```
{
	inherit = "player_tp_body_mp";
	edit = {
		renderModelInfo = {
			model = "meshes/tp_body_bare.md6";
		}
	}
}
```

`native/generated/decls/entitydef/player/coop.decl` is **DOOM's whole `player/coop` decl**, copied from the game, with
only the three hands fields changed:

```
	handsModelMPUseDoomHands = "player/fp_hands.md6";
	handsModelMPUseDoomHands_D1 = "player/fp_hands_d1.md6";
	thirdPersonBodyMPUseDoomHands = "entities/player_tp_body_bare";
```

Copy the whole file and change only what you mean to change. The build compares your copy with DOOM's own text, field
by field, and a field your copy leaves out is removed from the game's decl in the maps that use the mod (the player
would then take it from `player/mp`, its starting inventory and weapon list included). The Mods tab's "What it changes
in the game" lists what the build found ("entitydef/player/coop: 3 fields set"); a count of removed fields you did not
mean is the sign of a partial copy. Your own names work inside a `native/` file too: `entities/player_tp_body_bare` is
the mod's entity, whatever the mod's identity on this computer.

## Zero-Lua objects, custom logic nodes, audio and kits

You do not need Lua to add new world objects or wire them into SnapMap.

- **Level 1 archetypes (`entities/*.decl`).** Write `type prop`, `type light`, `type trigger`, `type volume`
  (including water), `type weapon`, `type pickup`, `type fx_emitter`, `type door`, `type hazard`, or `type entity`
  with plain fields (`label`/`name`, `description`, `category`, `model`, `scale`, `color`, `radius`, `damage`,
  `locked`, and optional `edit { ... }` overrides). Refresh emits both the entity definition and its Toybox tile.
- **Custom logic nodes (`type logic_node`).** Declare named `inputs`, `outputs`, and typed `properties`
  (`bool`, `int`, `float`, `string`, `enum`, `vec3`, `color`, `decl`). The Entities tab and Settings tab share one
  typed inspector for those fields, Timeline tiles target live players dynamically (`player1`..`player8`), and scripts
  handle pins with `on.node_input`, `node:node_props()`, and `node:fire_output()`.
- **Plain `.wav` audio and baked speech (`sounds/` and `audio/`).** Drop a `.wav` in `sounds/` or `audio/` and play it
  with `audio.play_wav("line.wav")`. Write a `type speech` decl (`text`, optional `voice`, `rate`, `pitch`, `volume`)
  in `sounds/` or `audio/`; Refresh speaks it once into a cached PCM `.wav` shipped inside the map's slice, and
  scripts play it with `audio.play_speech("name")`.
- **Assets Workbench.** The Studio Assets tab mounts DOOM's campaign index beside SnapMap's (`All`,
  `SnapMap`, `Campaign` filter) across 7 interactive stages (Materials/Images/Decals, 3D Models/Animations,
  Audio, FX/Particles/Ribbons, Environments/Lights, Icons/Fonts/SWF/Video, and Gameplay & Logic), with plain
  path **Copy** and built-in single-asset or folder-batch **Export** (raw archive bytes, PNG, GLB, OBJ+MTL, WAV, decl).
- **Lua Domain Kits (`require`) and Engine API modules.** For gameplay mechanics beyond decls, scripts load the
  bundled Lua kits documented in [engine-api.md](engine-api.md): `world`, `hud` (vector shapes, proportional text,
  `world_to_screen`, stock HUD hide masks), `combat` (spatial overlaps/sweeps and weapon-agnostic `damage_hit`),
  `player` (third-person root-motion clips, decoupled body yaw, omni-roll, lock-on, parry), `weapon` (first-person
  `idHands` actions, submesh toggles, ammo, muzzle position), and `enemy` (with its `enemy_*` submodules), alongside
  built-in Engine API modules such as `net` (realm-gated co-op messages and variables).
- **Choices between mods.** When two mods in a map claim the same decl field, replaced game file, console setting, or
  exclusive script hook (`camera`, `player_anim`, `player_move`, `weapon_fire`), **Map > Installed Mods -> Choices
  between mods** lists every conflict with its kind badge so the map author pins the winner once.

## What the build checks

Every file is checked when the mod is built (a Refresh, or the first scan of a folder): its folder and kind, every
decl as the game parses it, every name a decl writes against what the mod and the game hold, every script with the
Lua compiler, every Graphics SDK material against its fields. A mistake stops the build with one sentence naming the
file, the line and what to write instead; the mod then serves nothing until it is fixed. Nothing about the game's
limits is reported: the product fits every mod into them.

## For converters

A converter (Doomforge) writes this same folder: it composes the game's own layout and translates it as its last
step (snaphak-re `doomforge/doom2016/modfolder/authoring.py`), checking that the product's reading of every text gives
back the bytes the converter meant the game to read.
