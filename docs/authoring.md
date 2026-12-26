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
| `player/` | [skins](#player-skin-files), [HUDs and crosshairs](#player-hud-files) in separate `.decl` files | Player selections |
| `fonts/` | custom HUD fonts (`.ttf`, `.otf` compiled to bitmap atlases on Refresh, or pre-baked `.json` glyph atlases) | |
| `scripts/` | Lua scripts using the [DOOM 2016 Engine API and Domain Kits](engine-api.md) (`.lua`), and in `scripts/lib/` the ones loaded with `require` | |
| `movies/` | Flash movies (`.bswf`) and their atlases | swf |
| `map-modules/` | SnapMap modules, companion files and optional [source recipes](#stock-room-recipes) | snapModule |
| `gameplay/` | Console settings and commands in [requirements.json](#console-settings-and-commands), explicit registrations in [carriers.json](#explicit-registrations) | |
| `virtual-textures/` | a private virtual-texture family (`vt-baker.md`) | |
| `atlases/decals/`, `atlases/lights/`, `atlases/transparency/` | atlas images a converter writes | |
| `editor/` | Toybox tiles and tabs, property sheets, settings and translated labels | SnapMap editor |
| `decls/<kind>/` | other declarations in a folder named for their type, such as `decls/damage/` or `decls/breakable/` | |
| `native/` | DOOM's own files your mod changes, at DOOM's own path: `native/generated/decls/entitydef/ai/conductor.decl` | |

### Static props

For a mesh saved as `meshes/props/chair.bmodel`, use that path in the mod's
`renderModelInfo.model`. In the SnapMap editor, open the mod's Files view,
select the mesh, and copy **Model name** into the placed prop's model field.
The map then carries the mesh and its referenced material and images into Play.

The mesh supplies the UV coordinates and a material name for each surface.
A surface exported as `textures/common/missing_material` displays DOOM's pink
missing-material texture. Give the surface a material when exporting, or set
`renderModelInfo.customMaterial` on the prop. For an unlit image on ordinary
UVs, place the cooked image in `images/` and use this material in `materials/`.

```text
{
    stageprogram textureonly
    texturemap "images/chair.tga"
}
```

This example reads `images/chair.bimage`.

### Shaders

Snapmap+ serves all DOOM campaign and SnapMap shaders automatically and ignores leftover shader/renderprog files in
mod folders. A material names a shader by DOOM's name for it (`stageprogram "newwater"`); if only the campaign
holds that shader, the build brings its program along from the player's install. Shader files a folder still holds
(a `programs/` folder, `decls/renderprog/`, or anything under `native/` at `decls/renderprogs/`,
`generated/decls/renderprog/`, `generated/renderprogs/` or `generated/spirv/`) are left out of the build without a
message: they never stop a build and are never served in place of DOOM's.

An articulated figure can name a custom collision shape with `model custom( "collision/<path>.lwo", ... )`.
Place its compiled hull at `collision/<path>.bcm`. SnapMap+ includes that hull when a map uses the figure.

Snapmap+ keeps the permanent ID in `mod.json` and writes build information to `.build/manifest.json`.
An existing `"snapmap-plus"` object can hold just the `"salt"`. Older identities with
`"format": 2` still work. Keep the ID unchanged when reorganizing a mod.
You can leave `.build/` out of source control and ZIPs. Refresh recreates it from the mod's files.
When content needs the two campaign blacklist settings, Refresh records the plan there.
Your `requirements` and any older `campaign_cvars` history stay as written. The build applies
the settings to the effective mod and its shared unit. Leave out those settings when making a new mod.

After editing a mod's files, press **Refresh** to build your changes. Opening the Mods tab displays the current library. Placing or removing a modded object updates **This map** automatically. You can browse Toybox previews without asking Snapmap+ to rebuild anything.

Building the example crate produces this layout in the data folder.

```text
snapmap-plus/
+-- mods/
|   +-- snapmap-plus.json
|   \-- spark-crate/
|       +-- mod.json
|       +-- entities/
|       +-- effects/
|       +-- editor/
|       |   +-- toybox.json
|       |   \-- strings.json
|       +-- scripts/
|       \-- .build/
|           \-- manifest.json
\-- cache/
    +-- served/
    \-- content/
        +-- units/
        +-- files/
        +-- served/
        \-- partial/
```

The shared `mods/snapmap-plus.json` records local mod identities and publishing history. Snapmap+ maintains it.
Snapmap+ writes prepared local files into `cache/served/` when the game needs them.
A pinned mod in a published map, rawmap or prefab ZIP names the exact versions of the files it needs.
Snapmap+ records these lists in `cache/content/units/` and each map's selection in `cache/content/served/`.
It can read matching files directly from `mods/` or your active Workshop releases. The cache stores downloaded files once by hash under `content/files/`. Interrupted downloads can resume from `content/partial/`.
If you edit a mod or switch releases, Snapmap+ can fetch just the missing files for the original version when you next open the map.
Opening another published map reuses files already present and fetches any missing ones. Playing a map leaves the author's `mods/` folder alone.
When you upgrade, the installer keeps the exact units used by your older maps and prefabs. For a separate old export, supply its original mod build or a self-contained export.

A file beside `mod.json` (a README, notes) and a folder whose name starts with `.` are not part of the mod. A file in
any other top-level folder (`assets/` and `game/` included) is a mistake the build names, file by file.

### `native/`

`native/` holds only the DOOM files you change, each at DOOM's own path below it. The DOOM files your mod uses without
changing them are found by the build and never copied; a copy that is the same as DOOM's own file is not needed, and
the build says so. A binary in `native/` (a model, an image) replaces DOOM's file only in the maps that use the mod.

Two mods can change different fields of the same file. Both changes apply. When both set the same field differently,
one value wins, and which one depends on where the change lives:

- **A change in `native/`, in a map.** The mod listed first in the map's list of mods supplies the value. The Mods tab
  shows the clash under the map's mods, and the mapper can pick the other mod's value there, or with
  `sh_mods choose "<setting>" "<mod name>"`; the choice is saved with the map. Clearing the choice returns to the
  first mod in the list. Only active mods can compete for the same setting.
- **A change in `editor/`, on this computer.** The mod whose identity (its salt) sorts first supplies the value.
  Editor tweaks belong to this computer's editor, not to a map, so there is no map list to order them. Removing that
  mod reveals the remaining mod's value.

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
- Put labels in `editor/strings.json` as one object, for example `{"crate_name":"Cassa stellata"}`.
  Without an `editor/` folder, put the same object under `"strings"` in `mod.json`. An engine declaration
  refers to a label as `#str_<key>`. Players see the text you wrote in every game language.
  Reusing a game or Snapmap+ key edits its caption.
- Existing folders still work. If you keep older files under `editor/strings/`, new entries in
  `editor/strings.json` win. The builder fills missing keys from `en.json` and then the other JSON
  files in alphabetical order, ignoring case. Older inline tables follow the same rule, with direct
  text first, then `en`, then the other groups.
- A strings key is read the same with or without its prefix: `crate_name` and `#str_crate_name` are one key (give it
  once per file). A key of the game's is any key of its language table, whatever it begins with: `#str_...`,
  `#swf_...` (text a screen or a sign shows, such as `#swf_guis_bfgmarq3`), `#dlc_...`. Write it whole, or without
  the `#`; a key that begins with `#` and is not `#str_` always names that row of the game's table. String edits
  apply where the mod is active. Local editor tweaks keep their labels in the editor and local Play.
- Text typed into a map (a subtitle, an objective, a HUD message) can name one of the mod's strings as
  `#str_<key>`, exactly as the key is written here. The map must use the mod: place one of its objects, or turn on
  **Apply to map** for it in the Mods tab. A map carries the strings its text can name with the mod.
- A script names a mod asset without its folder. `render.play_effect("sparks", pos)` plays `effects/sparks.decl`
  and `entity.spawn("crate", pos)` places `entities/crate.decl`. Use `native("...")` for DOOM's assets.
- A published map carries the files of your mod that what it places reaches. A script reaches every file it names
  in a call or in any string, written out. When a script builds a name while it runs (`"effects/boss_" .. n`),
  say so once with `uses("effects/boss_")`: the start of a path in your mod's folder. Every file under it then
  travels with the script.

### A sound's event name

A sound decl is named for the Wwise event it plays: `sounds/hit.decl` plays the event `play_hit`, so in a bank of your
own name that event `play_hit`. Snapmap+ keeps your mod's events apart from DOOM's and from every other mod's; you never
write anything for that, in the decl, the bank, a text (`sounds/hit`) or a script (`self:play_sound("hit")`,
`audio.post_event("play_hit")`). The file's name is the event's, so name it with letters, digits, `_` and `-` only:
a `.` in it stops the build. Refresh warns when a sound in `sounds/` names an event none of your banks holds, since
that sound would be silent. To play one
of DOOM's own events, name it by its event name (`soundShader = "play_arcade_ui_17";`): every DOOM event is a sound of
that name. To change how that event sounds for one tile, put its settings in `decls/sound/titan_beam_2.decl` and
refer to `decls/sound/titan_beam_2` on that tile. The leaf chooses the stock event `play_titan_beam_2`.
Other uses of the stock event keep their own settings.

## A small mod from an empty folder

New mod with the example enabled opens `entities/example_crate.decl`. You can also
start in an empty folder with the following two files. The game supplies the model and
icon. The prop compiler supplies the entity, Toybox tile and strings.

1. `mod.json` names the mod. Refresh adds its permanent identity.

   ```json
   {
     "name": "Example crate",
     "description": "",
     "author": ""
   }
   ```

2. `entities/example_crate.decl` is the only content file you need.

   ```text
   {
       type prop
       name "Example crate"
       description "A solid crate you can place in your map."
       category "Examples"
       model native("models/snapmaps/props/new/crate01.lwo")
       icon native("textures/guis/snapmaps/entity_icons/prop/crate01")
       collision yes
       edit {
           dynamicObstacle = true;
       }
   }
   ```

Press **Refresh** in the Mods tab. Find **Example crate** under **Examples** in the Toybox.
Try changing its name and refreshing again. The filename gives the object its permanent ID.
Keep that filename after publishing a map.

### Adding behavior to the crate

You can now add two optional files without changing the descriptor.

3. `effects/crate_sparks.decl` plays one of the game's [particles](graphics-sdk.md#effects).

   ```text
   {
       type effect
       particles {
           use env/sparks/sparks_med_01
       }
   }
   ```

4. `scripts/crate.lua` plays the effect and an orange glow when the crate takes damage.

   ```lua
   api = 1
   owns("entities/example_crate")
   on.damage("example_crate", function(crate, hit)
     render.play_effect("crate_sparks", crate)
     crate:glow(1, 0.45, 0.1, 0.3)
   end)
   ```

Refresh again. The script follows this crate into the map. For custom tabs, translations
or inspector sheets, keep the corresponding editor files under `editor/`.

## A choice in Object Properties

Add `entity_properties` beside `tiles` in your editor JSON. Use the same tile key in both.
An enum appears on the first sheet as a native left/right switch. Give its title and each
option a matching entry in `editor/strings.json`. An option can supply its own `description`
for help text. Otherwise it uses the property's description.

```json
{
  "entity_properties": {
    "demons/example": {
      "variant": {
        "type": "enum",
        "title": "variant",
        "description": "variant_help",
        "default": "standard",
        "options": [
          { "value": "standard", "title": "standard",
            "when_selected": { "encounterToSpawn": "decls/snapaiencounter/standard" } },
          { "value": "alternate", "title": "alternate",
            "when_selected": { "encounterToSpawn": "decls/snapaiencounter/alternate" } }
        ]
      }
    }
  }
}
```

The map stores the chosen string in `edit.sh_props.variant` on that instance. Keep values
unique and stable when reordering options. A missing or unknown value selects the default,
falling back to the first option. Put the matching default encounter on the placeable so
an untouched instance also spawns correctly. Supply one to sixteen options and up to eight
string field overrides per option. Paths start inside `edit`. Mod paths resolve with your salt.
The aliases `key` for `value` and `overrides` for `when_selected` are also accepted.

## A demon in SnapMap

The Toybox places an encounter. Its conductor chooses the actor to spawn. The actor's own definition and
its parents supply the demon's health, model and behavior. Both a directly placed Baron and the Toybox
Baron can therefore use the same combat behavior.

For one placeable demon, save the following as `entities/guard.decl`. This example
uses a model at `meshes/guard.md6.decl` with a cooked skeleton containing a joint named
`head`. Leave out the two headshot fields when the model has no head joint.

```text
{
    type enemy
    name "Guard"
    description "A close-range fighter."
    standin hellknight
    model "meshes/guard.md6"
    health 650
    toybox yes
    tab "Demons"
    category "Guards"
    head_joint head
    headshot_scale 2
}
```

`toybox yes` adds a single-demon encounter, its placeable wrapper, the stand-in's
editor appearance, the Toybox labels and the two conductor entries. Give `icon` a
material name to customize the tile. Omit `toybox` or set it to `no` for a summoned
helper or a later boss phase. You can bind its script directly to `guard` either way.

Refresh checks `head_joint` against the rig and supplies a headshot damage group
and an aim point. The scale defaults to 2 and must be positive. Explicit `damage`
and `targeting` declarations take precedence for their respective fields.

The compiler assigns an encounter identity within the mod. SnapMap resolves it
alongside other mods and honors saved map assignments. Keep existing hand-authored
encounters and `native/` conductor changes in place when retaining their published
IDs. Define each encounter once. No manual conductor copy is needed for new actors.

A Follow Path action wired to a path point gives the game control of the demon while it follows that path.
A demon with a scripted ranged attack can follow it even when its attack never requests a move.

The Toybox, Single Demon Encounter, Encounter List and Miniboss pickers let authors place the demon's own encounter.
The selected single always spawns its actor. Stock encounters, waves and director tables keep their shipped contents.
A map's AI Filter offers up to eleven distinct port classes. Additional ports share a class, preferring a port with
the same stock stand-in. The filter, class modifiers and type-based score then follow the shared class.

Selecting a Toybox demon in **Entities -> Entity State** opens its placed encounter. The panel shows the class,
the definition it inherits and the values changed on that placement. To read the demon's shared actor definition,
open its file under `entities/` in the Mods tab. The same rule applies to pickups. An unmodified pickup can show
an empty `edit` block and still inherit its model and interaction.

For a boss bar, select the demon in a Miniboss Event and enable **Show On HUD** and **Show Health Bar**.
Set Point of Interest wired to the placed encounter marks its living demon. Clear Point of Interest removes the marker.

To place a demon or other actor definition directly, select it under **Gameplay & Logic -> Entity defs** in the Assets
tab and click **Place in map**, or select an Unknown in **Entities -> Entity State**, set **Inherit** to the full
definition name (such as `ai/demon/baron_coop` for the stock Baron, a campaign definition, or
`mods/zjpq12lo/ai/demon/tyrant` for the Eternal Demons Tyrant), set **Classname** to its class (`idAI2` for demons), and
click **Save**. Position and orientation are enough. The actor definition
supplies its health, model and behavior. Add an override only for a property you want to change on this placement.
Once spawned, the same actor uses the same team relationships, movement and combat behavior through either placement.
A Toybox encounter also controls when the demon spawns and which encounter events fire.
A published map that uses this named mod actor can carry its actor slice.

An existing placement can also define its actor inline. Its `edit.aiEditable.behaviors.decl` must identify one
registered brain in the owning mod for the Enemy SDK to run it. A published map carries the slice of each mod file an
inline reference names.

**For Each AI** visits both named and inline demons. Its iterated actor can receive **Set Point of Interest**,
**Clear Point of Interest** or **Kill** through an **AI Proxy**.

## Pickup properties

For a pickup, point the entity's `useableComponentDecl` at the component that handles
the pickup. For example, `decls/propitem/<name>` selects an item in your mod.
The item's `inventoryDecl` selects the weapon or other inventory declaration it gives.
A stock weapon with no SnapMap family can share a Player Loadout with other weapons.
Use the full authoring path for a custom Toybox inspector as well. A missing inspector
produces a build diagnostic naming the tile and inspector. A generated tile can omit
the affected property when the other properties can keep their inherited positions.
The stock weapon tile points to a spawner. Use its `renderModelToUse` field for
the world model. If the tile places an `idProp2` pickup directly, its preview
can read the pickup's `renderModelInfo.model`. The builder corrects that path
in a copied spawner template when it can resolve the prop and its model.
The direct pickup stores its pickup style at `lootStyle`. When adapting a
spawner sheet, the builder moves the matching control there and names each
spawner-only setting it omits. To expose respawn delays or a user filter,
place the spawner that owns those settings.

## Build a Blueprint module

Create `map-modules/arena.decl` in the mod folder and press **Refresh** in **Mods**.
This room has a floor at zero and a door in the middle of each wall.

```text
{
    type module
    title "Transfer hall"
    description "Four exits at floor level"
    source room
    size { 2048, 2048, 512 }
    portals four_way
    ambient true
}
```

`title` also accepts the spelling `name`. Use `theme` for the stock theme key,
`icon` for the card image and `category` or `tab` for the Blueprint group.
For a generated room, `finish` selects the surface material and `sky` selects
the ceiling material. `environment` selects the default environment declaration
used in the editor and Play whenever a placed copy keeps the Default Atmosphere,
and travels with the module slice.
See [Blueprint groups](editor.md#group-and-place-modules) for an example.

For a detached room, set `portals none` and provide a way to reach it in the
map. For selected exits, use `portals explicit` and one block per opening.
The point is the bottom center on the east, north, west or south boundary.
Each opening needs 512 units of wall and 256 units of headroom. Keep the
approach clear and leave space between adjacent exits.

```text
    portal {
        facing east
        at { 1024, 0, 0 }
    }
    anchor {
        id "landing"
        at { 0, 0, 32 }
    }
    flight {
        id "upper"
        at { 0, 0, 256 }
        size { 1024, 1024, 256 }
    }
```

An `entity` block takes `id`, `at` and `parent` (the inherited entity definition).
It can also set `model`, `clip` and `soundShader`. An anchor is a named point.
Place player starts and travel logic separately.

| Source | Input |
|---|---|
| `room` | Width, depth and height in `size`. The room is centered horizontally. |
| `scene` | Set `model "meshes/hall.bmodel"` or supply `map-modules/palettes/mega_blessed/arena.bmodel`. Cut any openings in the mesh first. |
| `stock` | Set `map "maps/game/mp/mp_basin/mp_basin"` and `portals none` for Basin. Use the installed map stem under `maps/game/sp/` or `maps/game/mp/`, without an extension. |

Stock modules reuse the local level resources, including patch files and the
loose virtual texture pages. The manifest records installed file identities
and a recipe for floor collision. Each player needs the matching game files.
The map stem supplies level geometry. Add gameplay and spawn points in SnapMap.

### Companion files and ownership

Keep the source and edit it between builds. Refresh writes generated files
under `.build/`. A raw SnapModule declaration and a readable palette model
can also use the companion builder. For `map-modules/deck/arena.decl`, the
module directory is `map-modules/deck/arena/` and the file stem is `arena`.
The builder fills missing world collision in `_combo/world.bcm`, upward
supports in `arena_floor_collision.bcm`, sound areas in `arena.sbsp`, and
base navigation in `arena.baas_monster48`, `96` and `128`. Blocking Boxes
operate on these navigation files. Use `ambient true` for a default indirect
light sample. For separate acoustic spaces, supply a compiled sound BSP.
Refresh checks the structure of authored sound BSPs and ambient grids.

Give a script that belongs to this room an explicit
`owns("map-modules/deck/arena")`. That keeps its event handlers with the
room even when the script registers a tick handler. A second module at
`deck/arena/annex` has its own identity and dependencies. Multiple copies
of a room share the same files. Deleting the last copy drops that room's
exclusive files from the map unless another reference still needs them.

### Stock room recipes

A converter that can rebuild a room from installed assets can put its reconstruction
record in `map-modules/hall.source.json` beside `map-modules/hall.decl`. Use the room
ID as the filename. The JSON object is the original `module_sources.modules.hall`
entry, with the source name, recipe, resource references and file inventory including
digests. Carry it with the source folder. Only the selected build products become
game files. A format-2 release retains the reconstruction record in its descriptor.

Keep old inline `module_sources` records for other IDs or give each its own sidecar.
Refresh rejects two sources for the same ID. A simple `source room` declaration
needs no sidecar.

### Console settings and commands

Save intentional requirements as `gameplay/requirements.json`. Include only the
fields you use. Activation and deactivation commands are arrays of single console lines.

```json
{
  "cvars": { "g_weaponDoomMPUseDoomHands": "1" },
  "commands": { "activate": ["echo enter"], "deactivate": ["echo leave"] }
}
```

Inline `mod.json` requirements still work. Define each console variable and each
command list in one location. Refresh checks variable names without regard to case.
Keep generated campaign settings out of both files. Refresh records them in `.build/`.

For co-op, use presentation settings only. Resource and image availability
requirements generated for campaign assets still apply. Command lists and
general gameplay settings require a solo session. Use host-side script
bindings for gameplay changes and local HUD callbacks for presentation.

### Explicit registrations

Use `gameplay/carriers.json` when a converted pack needs to register files explicitly.
Move each complete list or object out of `mod.json` with its original paths and order.
Keep each key in one file. Refresh combines them in memory and leaves both sources intact.

```json
{
  "hands_subwebs": ["decls/hands_subweb/rifle.decl"],
  "attachment_tags": ["meshes/rifle/hands.md6", "meshes/rifle/body.md6"],
  "animation_events": ["meshes/rifle/hands.md6"]
}
```

`hands_subwebs` lists graph fragments. The other two lists name models that
provide attachment tags and clip events. The same file accepts the `fonts`
list and the `companions` and `scenes` objects used by grouped entities.
The registrations follow their selected content into the map. The source JSON
stays in the mod folder. A typed weapon with a generated rig needs no lists.

## How a map uses a mod

Put your files in the top-level folders for their types. Snapmap+ decides how the map uses the mod from what it offers.

| What the mod offers | How to include it | What travels with the map |
|---|---|---|
| HUD themes, crosshairs and fonts | Choose each item on a **Player HUD** node in **\*Custom**. | The selected scripts, materials, glyph metrics and images with their dependencies. |
| Player skins | Choose the skin on a **Player Skin** node in **\*Custom**, or use its key in a script. | The selected models and their dependencies. |
| Toybox objects, modules or encounter demons | Place an object or room, use a demon, or reference an asset in an entity edit. | Each object or asset the map uses, its dependencies and the mod's shared support. |
| Changes to the game with nothing to place | Select **Apply to map** in the Mods tab or enter `sh_mods map add "<mod folder>"`. | The mod's whole-map changes. Choose **Remove from map** to turn them off. |
| Only editor tweaks | Install the mod on your computer. | Nothing. The Mods tab says **Not used by maps**. |

The **Enabled** switch in Mods controls which local and Workshop mods are available in your editor.
It leaves the mod folder and subscription intact. Close a map that uses the mod before disabling it.
Enable a disabled dependency from the map notice. Placing an object or choosing a skin or HUD in a
logic node includes the corresponding content automatically.

Shared support can change gameplay. It includes edits and replacements under `native/`, console settings and commands,
unowned scripts, shared HUD and scene content, player models and strings. If you want mappers to choose a gameplay
change independently of an object pack, put the change in a separate mod with nothing to place.

The editor keeps the installed cards and previews available. Removing the last object or asset reference removes
its mod from the map, including shared changes. Undo brings it back. An installed whole-map mod stays inactive
until you choose it for this map. Save to keep your selection. Published maps carry the same selection.

Use **Files** and **Why included** to see which object or asset needs a file, or whether the mod shares it.
When two active mods set the same field, replace a file, request different values for a console setting or
answer an exclusive script hook, **Choices between mods** lets you choose which one the map uses.

**Which script belongs to which object.** Use the author's path to declare an owner.
A script may have several owners. Give each one a separate line.

```lua
api = 1
owns("entities/crate")
```

Refresh checks literal paths against physical and compiler-generated objects, including
weapon pickups. Correct a missing or ambiguous name in the indicated script. The
owner can be an entity, weapon, module or Toybox row. Explicit owners take priority
even for an entry that registers a tick hook. A selected HUD or crosshair brings its
own script and the libraries it requires.

The compiler also recognizes direct literal kit bindings such as
`enemy.ground_class({...}):bind("guard")`, `weapon.class({...}):bind("rifle")`,
`weapon.register("rifle", spec)` and `world.register_module("hall", spec)`. Use
`owns` for computed IDs, wrapper functions and ambiguous aliases. A mod library
with the same name as a kit takes precedence. Use `uses("effects/boss_")` for
assets your script looks up by prefix. Ordinary bindings and asset calls can also
identify owners. Unowned entry scripts and unscoped map-wide hooks travel in shared
support or with **Apply to map** for a whole-map mod.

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
  gameplay\requirements.json
  entities\player_tp_body_bare.decl
  meshes\tp_body_bare.md6.decl
  native\generated\decls\entitydef\player\coop.decl
```

`mod.json` lists the mod.

```json
{
  "name": "Bare Hands",
  "description": "Bare arms in the maps that use this mod."
}
```

`gameplay/requirements.json` applies the console setting while the map uses the mod.

```json
{ "cvars": { "g_weaponDoomMPUseDoomHands": "1" } }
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

## Stock content

A map can name DOOM's own content that SnapMap does not offer: an entity, a material, a model or a sound that only the
campaign's files hold, typed into an entity's fields in the Assets tab or placed by a prefab. Such a name is the map's
stock content. It needs no mod: every player who owns DOOM has the files. What it needs is Snapmap+, which serves those
files to SnapMap and turns off the two settings that keep SnapMap from loading them (`g_useResourceBlackList 0` and
`g_useImageBlackList 0`).

The build's campaign closure decides it, the same walk that finds what a mod borrows from DOOM's files: a name is stock
content when it reaches at least one file that only the campaign's archive holds, as any kind a map's entity can name
(an entity, a material, a model and its collision mesh, an animation, a particle and its static mesh, an effect, a sound,
an image, a movie, or a gameplay or prop component declaration), together with every such file and skipped campaign Wwise
sound bank those files need in turn. Placing a native room, pickup, or loadout choice uses the game's definition.
An explicit model or material on that placement gets its own dependency check, including when its logical name
also names a native entity. A resident model can still require campaign files. Names under `mods/` belong to the mod.

- **Save and export.** The editable map records `"uses":["stock-content"]`. Its ZIP export pins the campaign units
  and carries their manifests. A map with campaign content alone also gets its companion ZIP.
- **Publish.** Each stock name gets one unit: no file, each DOOM file it reaches as a pointer by path and SHA-256 at its
  own path, and the two settings. The published copy's entry names them, `"units":{"<stock name>":"<unit hash>"}`, and
  the publish claims them with the map's other units before the item exists (Claim First).
- **Play.** The editor, its Play and a published map's Play serve stock content the same way: the map's units (a local
  map's made from its names on this computer) are composed and served as a mod's are. A published map with no stock
  units opens directly. For a pinned stock unit, the player's DOOM archives can reproduce its manifest by hash,
  including the earlier placement recipe. If the exact pin cannot be reproduced, a portable export or the store can
  supply its original manifest. Each pointer is checked against the player's own file by its hash. When a player's DOOM files differ, only that object is replaced by a stand-in, the
  rest of the map plays, and the map says "This map is playing without the <object> from DOOM campaign content, which
  needs a different version of DOOM's own files."

## Who can play a map

A map that has no mod row and uses no Snapmap+ feature plays in SnapMap, and publishing leaves it exactly as you wrote
it. A map with a mod row, or that uses a Snapmap+ feature (a module resized past its stock size, a Blocking Box marked
for AI navigation, an actor placed directly, stock content), needs Snapmap+. Publishing it:

- gives it the search tag `mods`, so players can find or skip maps that need Snapmap+;
- makes the first line of its description `Needs Snapmap+: snapmapplus.com`, so a player without Snapmap+ reads where
  to get it. The line is written once: publishing again leaves a description that already begins with it unchanged.
  DOOM's publish page takes descriptions of up to 128 characters, and the published one stays within that: after
  the line, the first 96 characters of your description are kept.

The Mods tab's map window (**Map > Installed Mods**) shows which of the two the open map is, under **Who can play it**,
with what makes it need Snapmap+ and the description line its publish will carry.

### Testing a map with other players

Start both machines on the same published revision. After a republish, open
a fresh lobby and check the selected revision if the old room still appears.
Keep the same room placements, order, collision files and navigation data
for everyone. Spawn interactive objects once on the host. Use the world kit
to present the result on each machine.

Try joining after a skin change and during a reload. Equip different weapons
on the two players, fire each one, release the trigger, then die and respawn.
Each player should see the other's chosen body and hear the world sound.
Check hands, crosshair, ammo and timed effects from each local view, including
with the HUD hidden. Repeat after a round restart.

Use the weapon's declared clips, projectile and damage links. Keep predicted
damage within its declared maximum. Let the engine account for shots and the
weapon kit reconcile reloads. Run developer commands and Studio edits in a
solo session. Shared sessions restrict console changes and editor writes.
See [co-op authority and replication](engine-api.md#co-op-authority-and-replication).

## Zero-Lua objects, custom logic nodes, audio and kits

You do not need Lua to add new world objects or wire them into SnapMap.

- **Level 1 archetypes (`entities/*.decl`).** Write `type prop`, `type light`, `type trigger`, `type volume`
  (including water), `type weapon`, `type pickup`, `type fx_emitter`, `type door`, `type hazard`, or `type entity`
  with plain fields (`label`/`name`, `description`, `category`, `model`, `scale`, `color`, `radius`, `damage`,
  `locked`, and optional `edit { ... }` overrides). Refresh emits both the entity definition and its Toybox tile.
- **Custom logic nodes (`type logic_node`).** Declare named `inputs`, `outputs`, and typed `properties`
  (`bool`, `int`, `float`, `string`, `enum`, `vec3`, `color`, `decl`). The Entities tab and Settings tab share one
  typed inspector for those fields, Timeline tiles target live players dynamically (`player1`..`player8`), and scripts
  handle pins with `on.node_input`, `node:node_props()`, and `node:fire_output("done", activator)` for an output named `done`.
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
  `ui.world_to_screen`, stock HUD hide masks), `combat` (spatial overlaps/sweeps and weapon-agnostic `damage_hit`),
  `player` (third-person root-motion clips, decoupled body yaw, omni-roll, lock-on, parry), `weapon` (first-person
  `idHands` actions, submesh toggles, ammo, muzzle position), and `enemy` (with its `enemy_*` submodules), alongside
  built-in Engine API modules such as `net` (realm-gated co-op messages and variables).
- **Choices between mods.** When two mods in a map claim the same decl field, replaced game file, console setting, or
  exclusive script hook (`camera`, `player_anim`, `player_move`, `weapon_fire`), **Map > Installed Mods -> Choices
  between mods** lists every conflict with its kind badge so the map author pins the winner once.

### Extract a prop from a level

If the asset already has a standalone model in **Assets**, place that model
directly to keep the game reference. A campaign world may contain baked copies
or variations of the same object. A matching material name alone cannot prove
that the mesh, orientation or UVs are identical.

For a cutout, open a campaign `_world.bmodel` in **Assets > Brush models** and
choose **Explore**. The viewer opens in whole-level **Orbit**; press **Tab** or
double-click a surface to enter **Fly**. Click the highlighted prop or surface to
select it, free the cursor and open **Inspect**, where **Place in map** sits in
the bottom footer. Click the 3D viewport to resume flight while keeping
**Inspect** open so live triangle, part, dimension and material stats stay
visible as you fly around. **Shift-click** or **Ctrl-click** adds or toggles
pieces without leaving flight, **Alt-click** removes a piece, and **X** toggles
**Inspect** at any time. Press **1** for Object, **2** for a connected Surface of
one material or **3** for Triangle, and use the bracket keys to adjust an
object's region.

Everything selected in this level becomes **one static mesh**. Pieces keep
their original spacing, even if they are far apart. Check the dimensions
in the drawer and use **Isolate** to see the entire result and adjust its
pivot, rotation, scale and collision. For props you want to move independently
in SnapMap, place each selection separately.

**Box** fits the transformed bounds. **Convex hull** spans indentations.
**Exact mesh** follows the selected triangles, including any repairs.
Both mesh-based choices write a clip model in `collision/` for mod outputs.
Choose **None** for a prop without collision.

Clicking a piece automatically closes narrow gaps and small openings at
their corners when the shape and texture line up. You see the repair in the
level as soon as you select the piece. **Isolate**, placement, saving and
export use that same result. Clearing the selection reveals the original
level again. Open backs and larger holes can remain.

**Inspect** shows the destination for placement, saving and Toybox creation.
Choose a local mod or **Create new mod...** to keep a collection separate.
The default **Extracted Assets** mod is created on first use. Studio remembers
your choice for the session. Browsing and selecting do not write mesh files.

| Action | Result |
|---|---|
| Place in map | Saves or reuses the mesh in the selected mod, then starts placement. Switch to Object mode and deselect any current map object first. |
| Save to mod | Writes the mesh into `meshes/` in the chosen local mod. An identical mesh can be reused. **Place in map** loads the mod automatically. To load it without placing a prop, click **Refresh** in Mods. |
| Create Toybox entry | Adds the mesh, entity definition, tile and editor strings. You can supply an installed icon path or keep the crate icon. Use Refresh in Mods to load the new entry. |
| Export BMODEL | Writes the selected cooked mesh into the folder you choose. |
| Export OBJ or GLB | Exports the selection into a new folder. Keep any companion files beside the model. |

Cancelling or undoing placement leaves the mesh in the mod. To review it,
open **Mods > Files**, select the generated file in `meshes/` and choose
**Check usage**. This checks the current mod, open map, local saves, rawmaps
and library prefabs. A reference to the mod in a prefab can block archiving
when its exact use is unclear. Check any external copies and dynamic script
references yourself. **Archive mesh** rechecks and moves the file to
`.archived-meshes/` inside the mod, outside the build. Archiving keeps the
file on disk. Choose **Restore** there to put it back.

The mesh preserves the original material names and surface coordinates unless
you supply overrides. For a stock material such as `models/mapobjects/prop/arcademachine`,
the installed game provides the texture. Do not copy the stock declaration into
the mod. Level-specific virtual texture pages or lighting can look different
outside the original scene. Verify the result in Object mode and Play and assign
a suitable material if needed. A mesh carries no scripts, actors or animations.

Exploration leaves the mod library untouched. Saving or placing an extraction
creates mod content. Keep the mod with your project and use the normal map
sharing workflow for its dependencies.

### Watching a volume

This script gives each player a brief glow on entering a box. Its floor is at z = 0 and its ceiling at z = 64.
The watcher checks for players already inside when it starts. Only the host needs to watch the box.

```lua
api = 1
local world = require("world")
local zone

on.map_start(function()
  if net.is_client() then return end
  local center = physics.vec3(0, 0, 32)
  local half = physics.vec3(64, 64, 32)
  zone = world.volume_watcher(center, half, {
    filter = function(e) return e:is_player() end,
    on_enter = function(ply) ply:glow(0.2, 0.7, 1, 0.5) end,
  })
end)

on.map_end(function()
  if zone then zone:remove() end
end)
```

Pass a trigger entity as the center to receive its touch and untouch events. A coordinate box uses spawn and
movement events to detect crossings. Set `on_exit` to handle departures. An optional `on_stay` runs for known
occupants every `interval` seconds (default 0.05). Use `zone:pause()` and `zone:resume()` to suspend and recheck
the box. Calling `zone:remove()` releases the hooks and any stay timer.

### Using the kits with the Engine API

Scripts declaring `api = 1` can use all 13 Engine API modules directly. Give a kit a distinct local name when
you need both, for example `local player_kit = require("player")` for `player_kit.third_person_camera()` alongside
`player.local_player()`. The weapon kit registers fire and input handlers on the host and draws the reticle
for the local player on each machine.

`enemy.bind(def, brain)` tracks the demon's SnapMap encounter through spawn, relinking and removal.
`enemy_target` checks living actors, team disposition and awareness before choosing a combat target.
For a custom player weapon, set the pickup's `offensive_capabilities` string in `sh_props` to space-separated
tags such as `RANGE_SHORT MELEE`. The kit reads it from the player with `ply:weapon_prop("offensive_capabilities")`.

### Player skins

Place **Player Skin** from **\*Custom**. Choose **Default Armor**, **Bare Hands**,
**Praetor Suit**, or a skin from an installed mod. **Apply** affects the activating
player. **Reset to Default** restores that player's armor. Both inputs ignore
signals without a player, including timers and props. Use **Apply to All Players**
to change everyone from a timer or map start. **On Applied** passes the original
activator to the next wire only when the input succeeds.
Enable **Apply On Spawn** to apply the selection at spawn and respawn. If several
nodes enable it, the last one in map order supplies the spawn selection.

### Player skin files

Save this as `player/skins/doom3_marine.decl`. The filename supplies the ID.

```text
{
    type player_skin
    name "DOOM 3 Marine"
    description "Marine armor and gloves."
    first_person "meshes/skins/doom3_marine/fp_hands.md6"
    third_person "entities/skins/doom3_marine/tp_body"
    fallback default
}
```

Existing `mod.json` lists still work. The equivalent entry follows. Give each ID once across
both sources. Keep the same ID when moving an entry so saved selections still work.

```json
{
  "player_skins": [
    {
      "id": "doom3_marine",
      "name": "DOOM 3 Marine",
      "description": "Marine armor and gloves.",
      "first_person": "meshes/skins/doom3_marine/fp_hands.md6",
      "third_person": "entities/skins/doom3_marine/tp_body",
      "fallback": "default"
    }
  ]
}
```

Use a unique lowercase ID containing letters, digits, hyphens or underscores.
The display name is required and the description is optional. Supply at least
one side from this mod. First-person hands use an md6Def with the player hands
skeleton. For third person, inherit `player_tp_body_mp` in an entityDef or give
a compatible md6Def to use with the multiplayer animation web. An omitted side
uses `default`, `bare_hands` or `praetor` as selected by `fallback`, which defaults
to `default`. Keep the skeleton, attachment joints and sync animations compatible.
Use the stock 91-joint multiplayer sync skeleton and include the head and torso
for a complete third-person skin. Snapmap+ adapts the same mesh to the game's
movement skeleton. Check the result in third person and during a Glory Kill.

The node saves `edit.sh_props.sh_player_skin` as a key and
`edit.sh_props.sh_apply_on_spawn` as a boolean. Selecting
`mods/<salt>/player_skins/doom3_marine` includes the skin without **Apply to map**.
A missing selection logs a warning and applies Default Armor. For a mod that
also ships weapons, use `owns("entities/my_pickup")` or the weapon declaration
in its entry script. Keep weapon-only assets reachable from that weapon.

```lua
on.player_spawn("suit", function(ply)
  if not ply:set_skin("doom3_marine") then ply:reset_skin() end
end)
```

### Player HUD

Place **Player HUD** from **\*Custom**. Choose **HUD Theme**, **Crosshair** and
**HUD Font** independently. **Apply** and **Reset to Default** target the player
who triggered the signal. With no player activator they target everyone.
**Apply to All Players** always targets everyone. **Apply On Spawn** also runs
the node for each player on spawn and respawn. Wire **On Applied** to the next
action. The host sends each player's selection to joining clients.

Built-in choices need no external mod. Minimal keeps health, ammo and the
weapon reticle. No HUD hides the stock widgets. A crosshair choice can hide
the weapon reticle or draw a dot, cross, circle or chevron. A font choice
overrides Lua HUD text unless the call sets `allow_override = false`.

### Player HUD files

Put the theme in `player/huds/visor.decl` and its drawing code in `scripts/huds/visor.lua`.

```text
{ type hud, name "Visor", script "scripts/huds/visor.lua" }
```

For a material crosshair, save this as `player/crosshairs/ring.decl`.

```text
{ type crosshair, name "Ring", material "materials/hud/ring", size 48 }
```

Each selection includes its files with the map or prefab without a separate **Apply to map** step. Existing `mod.json` arrays work
too. A helper script can use `owns("player_huds/visor")` or `owns("crosshairs/ring")`
to load with the corresponding entry script. To give a font a custom label, add
this list to `gameplay/carriers.json`.

```json
{
  "fonts": [
    {"id": "panel", "name": "Panel Bold", "file": "fonts/panel.ttf"}
  ]
}
```

Use a `script` such as `scripts/crosshairs/ring.lua` for a dynamic crosshair.
A material crosshair draws at screen center with a default size of 48 pixels.
Choose lowercase IDs with letters, digits, underscores or hyphens.
A `.ttf`, `.otf` or `.json` directly in `fonts/` gets an entry automatically.
For example, `fonts/small_digits.ttf` appears as **Small Digits**. Give an
explicit entry to change the ID or label.

A theme script runs for every player when the map includes it. Test the
local selection before painting. Here `scripts/huds/visor.lua` draws a sloped
panel. Replace `visor123` with your mod's salt.

```lua
api = 1
on.hud_paint("visor", function(hud)
  if ui.player_hud().theme_key ~= "mods/visor123/player_huds/visor" then return end
  local w = ui.measure_text("READY", {font = "panel", tracking = 1})
  hud.quad({24, 40, 56+w, 28, 64+w, 92, 32, 104}, {0, 0.15, 0.2, 0.8})
  hud.text(36, 42, "READY", {
    font = "panel", tracking = 1, shear_x = 0.15, shear_y = -0.08, shadow = true
  })
end)
```

`ui.player_hud()` and `ui.active_player_hud()` return the same fields.
`theme`, `crosshair` and `font` hold short IDs. Each also has a full
`_key` and a `_salt` field. Built-ins have an empty salt. The table includes
`crosshair_material` and `crosshair_size`. Register a handler with
`on.player_hud_changed("visor", function(cfg) ... end)` to react to a change
before the next paint. Use the same font, tracking, scale and override options
for drawing and measurement. Width includes tracking on every advance.
Shear and shadow affect the painted corners only. See the [UI API](api/ui.md).

For a bitmap font, put a PNG, TGA or DOOM `.bimage` in `fonts/` beside
a descriptor such as `fonts/digits.json`. Coordinates start at the top left.
Use a character or its decimal Unicode value as the glyph key. The keys
`"0"` and `"48"` both mean the digit zero. Offsets are measured from the
pen's horizontal position and the top of the line. Optional kerning entries
are arrays of two codepoints and a pixel adjustment.

```json
{
  "name": "Digits",
  "texture": "fonts/digits.png",
  "atlas_width": 64, "atlas_height": 48,
  "line_height": 48, "baseline": 38,
  "glyphs": {
    "0": {"x": 0, "y": 0, "w": 28, "h": 36, "y_off": 2, "advance": 30},
    "49": {"x": 32, "y": 0, "w": 22, "h": 36, "x_off": 3, "y_off": 2, "advance": 30}
  }
}
```

### Player projectiles

Use `on.weapon_projectile` to control a player's shot on the host. A projectile defined
in `decls/projectile/bullets/grenade.decl` reaches the handler as `bullets/grenade`.
On an idle game thread the handler runs immediately after native launch, before
control returns to the caller. A launch inside another script or on a worker
waits for the queue to drain. Both handles must still exist. Put any setting
needed during native launch itself in the projectile decl. Each mod receives
only its own projectile declarations. Hitscan shots have no projectile to control.

```lua
on.weapon_projectile("grenade_arc", function(player, shot, decl)
  if decl == "bullets/grenade" then
    shot:set_gravity(800)
  end
end)
```

The shot also supports `shot:steer(target, speed)` and `shot:explode()`. If you keep
the shot for a later frame, check `shot:exists()` before using it.

### A scripted enemy

Put the following in `scripts/guard.lua` for an actor defined in `entities/guard.decl`.
Use `type enemy` with a co-op stand-in and leave scripted combat enabled. The class takes
care of the encounter, orders and interruptions. This guard faces a sensed opponent and
counts the animation's attack cues.

```lua
api = 1
local enemy = require("enemy")
local Guard = enemy.class({
  init = function(actor, state) state.cues = 0 end,
  combat_think = function(actor, dt, target, state)
    actor:face_body(target, 1, 0)
  end,
})
Guard:extend({
  frame_events = {"guard"},
  frame = function(actor, channel, args, state)
    if channel == "guard" and args[1] == "attack" then
      state.cues = state.cues + 1
    end
  end,
}):bind("guard")
```

Every callback is optional. Use `Guard:state(actor)` or `enemy.state(actor)` for this
spawn's state. Pass the actor as `attacker` to `combat.damage_hit` or `combat.swing`.
The engine bridge applies the current damage factor once. Use `enemy.scale_damage` for
predictions only. See [Enemy lifecycle](engine-api.md#enemy-lifecycle) for control and cleanup.

### Starting with a combat parent

Choose `enemy.ground_class` for a pursuer, `enemy.flight_class` for a flyer,
`enemy.stationary_class` for a mount or `enemy.boss_class` for a ground boss.
Give the actor an appropriate movement graph and its own behavior. The following
guard closes to striking distance. Its armored sibling takes one quarter of
incoming damage from the front. Both hit on the sixth frame of a 20 fps swing.

```lua
api = 1
local enemy = require("enemy")
local Guard = enemy.ground_class({
  standoff = 56, idle_anim = "idle",
  attacks = {
    {kind = "melee", animation = "swing", range = 90, amount = 15,
     frame = 6, fps = 20, duration = 0.65, cooldown = 0.3},
  },
})
Guard:bind("guard")
Guard:extend({shield = {half_angle = 55, scale = 0.25}}):bind("armored_guard")
```

Use the node names from your own animation web. For a volley, set
`kind = "projectile"`, `decl = "bolt"`, `tags = {"left", "right"}`,
`count = 2` and `interval = 0.15`. Supply a projectile and both muzzle tags.
Add `gravity` and `speed` (plus optional `arc = "high"` and `lead`) for a
gravity-arcing lob, or set `kind = "bullet"` for hitscan firearms and turrets.
The first ready melee attack takes precedence over ranged attacks. Set a
numeric `priority` on a row to change that order. Higher values go first,
melee defaults to 1, other kinds to 0, and ties keep declaration order.
Use `contact = true` on a leap, charge or dive to hold the hit until
the target enters reach or the action ends.
Set `rotate_attacks = true` on the class to cycle through ready variants
with equal priority. For a combo with distinct damage on each contact,
pair `frames` with a `hits` list of `{damage=..., amount=...}` rows.
Use `hull = true` for distances between collision boxes at selection and
impact. Use `frames = {3, 8, 15}, fps = 24` for an uneven volley.
Bind a summon with `helper = true`. A summon attack passes its hostile
target to the child while its own senses start. A scripted summon can call
`enemy.own(owner, child, target)` for the same behavior.
Set `death_anim` to the death node for a boss with a scripted death.
For a mount, use `enemy.turret_class` (an alias for `stationary_class`)
with static movement, `yaw_limit` and `pitch_limit`. Add
`ambush = {emerge_radius = 320}` for a pop-up mount. See the
[combat parent options](engine-api.md#combat-parents) for timing and movement.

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

## A weapon with a magazine

For a weapon in `entities/field_rifle.decl`, use `clip` to set the number of rounds.
The following fields assume a compatible base, models and a reload animation. Put your own
ammo in `decls/ammo/rifle_rounds.decl`. Give it a reserve `count`, a `maxCount` and
`sharedAmmoPoolDecl = NULL`. The weapon and its ammo must be in the same mod for native
magazine handling. `starting_ammo` controls a pickup's grant separately.

```text
{
    type weapon
    name "Field Rifle"
    ammo "decls/ammo/rifle_rounds"
    clip 30
    fire_interval 100
}
```

This sets a 100 millisecond firing interval and a full-magazine reload with one round per shot.
Variants inherit those settings. Use the native `edit` block for a different reload amount.
Existing weapons without `clip` keep their current settings.

For optional R-key handling and magazine HUD data, add `scripts/field_rifle.lua`.

```lua
api = 1
owns("entities/field_rifle")
local weapon = require("weapon")
local rifle = weapon.class({ reload = true }):bind("field_rifle")
```

`owns` tells the slicer which entry to include. `:bind` selects this mod's weapon at run time.
The kit reads the native magazine, forwards a reload request from the client and asks the
hands to play the reload action. The engine moves the rounds. Use `on_reload(player, phase,
mode, handle)` on the host to observe `"start"` and `"finish"`. Returning `false` from
`on_fire(player, name, info, handle)` replaces the native shot. Leave it out for normal fire.
`cooldown` and `alt_cooldown` are seconds. The class also accepts `alt_fire`, `on_deploy`,
`on_holster`, `draw_hud`, `reticle` and `hud` as in `weapon.register`. Call
`rifle:unregister()` to remove its hooks. For multiple modes use `weapon.register`.

### Viewmodel clips and frame cues

Omit `family` for an independent weapon. The compiler derives a symbolic family from
the mod ID and full weapon path. Set the same symbolic name on related weapons to
share a family. Existing numeric values still work. Low numeric values select stock
masks and can join unrelated weapons.

For a moving viewmodel, add this block inside `type weapon`. It uses the view model
`meshes/rifle/view.md6.decl`, local cooked clips and a sound declaration. Supply a
compatible rig for each track. The optional `hands` and `body` fields can replace
the stock bases with your own `.md6` names.

```text
viewmodel {
    model "meshes/rifle/view.md6"
    attach righthandattach
    muzzle tag_flash
    clip idle {
        animation "animations/rifle/idle.md6anim"
        loop yes
    }
    clip shoot {
        animation "animations/rifle/fire.md6anim"
        view_animation "animations/rifle/bolt.md6anim"
        fps 30
        at 1 sound "decls/sound/common"
        at 1 fire
        at 2 hide mag
        at 3 show mag
        at 4 fx FX_CINEMATIC_5
        at 5 event done
    }
    clip reload {
        animation "animations/rifle/reload.md6anim"
        at 8 reload
    }
}
```

Author frames start at 1. Refresh resolves `.md6anim` references to `.bmd6anim` files,
checks available frame counts and converts cues to native frames. `fps` must be
positive. The optional `view_animation` receives the visual cues. The hands track
carries the firing, sound, reload and notification events. Use an `FX_` condition
for `fx` and a mesh name for `hide` or `show`. Put cues for a reused clip in one place.

The compiler supplies the additive hands graph, model attachments and frame events.
Use either this block or the existing `viewmodel "meshes/rifle/view.md6"` with
a hand-authored `subweb`. A referenced local graph and its carriers can be discovered
without registration arrays. [Explicit registrations](#explicit-registrations)
still control discovery of hand-authored files.

## Player and weapon HUDs

### Publishing weapons and abilities

Use `require("hud")` or `require("sdk.hud")` in an API 1 script. Both names
load the same kit in your mod. Publish the numbers a theme needs once per
equipped weapon. The host calls `state(player, active_decl, entry)` for each
wielder. Return nil to yield. Assign each publisher a distinct channel of up
to 14 characters. Changed values travel to the owning co-op client. Keep
the whole packet, including `extra`, within the [net limits](api/net.md).

```lua
api = 1
local hud = require("hud")
hud.publish_weapon({["weapon/rifle"] = {name = "Rifle"}}, {
    channel = "rifle",
    state = function(ply, decl, entry)
        local n, capacity, reserve = ply:weapon_magazine()
        if not n then return end
        return {
            mode = "magazine", title = entry.name, icon = "materials/hud/rifle",
            clip = n, clip_size = capacity, reserve = reserve or 0
        }
    end
})
```

| Mode | Values to provide |
| --- | --- |
| `magazine` | `clip`, `clip_size`, `reserve`, optionally `reserve_max`, `reloading` and `reload_frac` |
| `pool` | `count`, `max`, optionally `infinite` |
| `heat` | `heat`, `overheated`, `cooldown_frac` |
| `charge` | `charges`, `max_charges`, `progress`, `active`, `ready` |
| `none` | `title` and an optional `icon` |

Fractions run from zero to one. The default adapter uses an amber accent at
one quarter remaining and a red pulse at zero or on overheat. Set `low`,
`empty` or `status_text` to supply your own status. Add an `aux` table with
`kind="meter"` and `value`, or `kind="pips"` or `"alt_pool"` with `count`
and `max`. It can also have a label, icon and state. The publisher resolves
its material names. Pass the resulting `s.weapon.icon` straight to
`c:image`, including in a theme from a different mod. Use `native(name)`
for a game material when publishing.

`weapon.register` supplies basic telemetry automatically. Give its spec a
`hud` table with a `state` function to customize it, or use `hud=false` to
opt out. An explicit publisher takes priority. A publisher's optional
`viewmodel(ctx)` runs locally while held, including with the HUD hidden.
The viewer can read its own magazine between host messages. Clip and reserve
changes go out immediately. Unchanged samples generate no traffic.
When the theme or weapon replaces the reticle, the kit draws the local hit
confirmation. A theme can paint it through `slots.hit_confirm(c,s,state)`.
The context includes `player`, `decl`, `entry`, `packet` and `snapshot`.
An explicit Player HUD crosshair takes priority over the weapon's
`cursor(ctx, c, tokens)`. Use `exclusive_cursor=true` or a function of
`ctx` returning true for a functional cursor that must take precedence
over a theme's crosshair.

Register a demon or equipment publisher to drive DOOM's native HUD on the
Default HUD and feed `s.demon` and `s.equipment` when a Player HUD theme is
selected. You can also register a local ability provider to share a gadget
with themes. Return nil while unavailable. Spatial overlays keep their
callbacks in the registering mod.

```lua
local hud = require("hud")
hud.register_ability("boost", function(ply, s)
    local v = s.vitals
    return {label="BOOST", slot=1, progress=v.stamina, ready=v.stamina>=1}
end)
hud.register_overlay("target", {
    layer = "world",
    draw = function(c, s, tokens)
        local target = s.pois[1]
        if not target or target.occluded then return end
        local x, y, visible = c:world_to_screen(physics.vec3(target.x, target.y, target.z))
        if visible then c:circle(x, y, 9, {color=tokens.accent or {1,1,1,1}}) end
    end
})
```

### Selecting a theme

The kit matches the registered ID and the owning mod's salt against the
Player HUD selection. Each selected theme gets private state. Events reach
`on_event` before `update`, which receives elapsed seconds. Snapshot and
event times use milliseconds. This theme replaces the weapon readout alone.

```lua
api = 1
local hud = require("hud")
hud.register_theme("visor", {
    virtual_size = {640, 480}, safe_frame_16_9 = true,
    safe_insets = {right=12, bottom=12},
    tokens = {accent={0.3,0.8,0.7,1}},
    init = function(state) state.flash = 0 end,
    on_event = function(ev, s, state)
        if ev.kind == "weapon_pickup" then state.flash = 0.4 end
    end,
    update = function(dt, s, state) state.flash = math.max(0, state.flash-dt) end,
    slots = {
        weapon = function(c, s, state)
            local w = s.weapon
            local x, y = c:anchor("bottom_right", 0, -34)
            if w.icon then c:image(x-188, y, 48, 24, w.icon) end
            c:text(x, y, w.title, {align="right", scale=1+state.flash, color=c.tokens.accent})
        end
    }
})
```

Slots are `vitals`, `weapon`, `abilities`, `crosshair`, `objectives`, `poi`,
`match`, `comms` and `weapon_wheel`. The kit releases each slot's stock
widgets when the theme changes. The interactive stock wheel stays visible
unless the selected theme draws an open wheel. The canvas centers a virtual
frame, defaulting to 1280 by 720. Its full display extends from `-c.ox`
to `c.full_width-c.ox` and from `-c.oy` to `c.full_height-c.oy`. Use
`c:quad` for four corners in virtual coordinates. World overlays draw
before the slots and reticle overlays after the selected sight.

The default theme presents exclusively through DOOM's native 3D HUD without
drawing 2D fallback plates or suppressing stock widgets: custom weapons drive
the native Praetor weapon visor (`ui.set_native_weapon_hud`), playable demons
drive the native demon vitals and ability timer screens (`ui.set_native_demon_hud`),
custom equipment drives the native equipment slot (`ui.set_native_equipment_hud`),
and voice transmissions and world interact prompts drive DOOM's native transmission
and interact widgets (`ui.set_native_transmission`, `ui.set_native_interact_prompt`).
Custom 2D theme slots and overlays render only when a **Player HUD** node selects
a custom theme (`s.demon`, `s.equipment`, `s.transmission` and `s.interact_prompt`
carry the same published telemetry to the theme). Minimal shows compact health,
armor and ammo, retains the sight, objectives and native wheel, and drops overlays.
Hidden clears the HUD. In-world interactive kiosk surfaces remain independent while
actively used. Each registration returns a handle with `:remove()`. Legacy weapon
cards yield their drawing when the kit supplies a weapon display.

### Retained cards and panels

A pickup can bring its own display. Equipping the weapon activates it with
any player skin. The skin still controls only the body and hands.

```lua
local hud = require("hud")
local card = hud.weapon_hud({
    key = "rifle", weapon = "weapon/player/rifle", channel = "rifle",
    theme = {title = "RIFLE", accent = {0.3, 1, 1, 1}},
    reticle = {size = 14, thickness = 1}
})
local status = hud.player_hud({
    hide_stock = {"health"}, bindings = {score = function(p) return 10 end},
    draw = function(ctx, c, h)
        local x,y = c:anchor("bottom_left", 30, -64)
        c:text(x,y,ctx.health .. " HP   " .. ctx.armor .. " ARMOR")
    end
})
```

Use one weapon name, a list in `weapons`, or `resolve(player, active_weapon)`
returning a recipe or true for a match. The weapon card hides `weaponinfo`
while equipped and alive. A `reticle`, `crosshair` or `draw_reticle` also hides
the stock reticle. Supply `hide_stock` to replace that list, or false to
overlay only. The optional `theme` takes title, background, color, accent,
anchor, dx and dy. A reticle can specify a material, size, thickness and color.

Use `draw(ctx, canvas, h)` and `draw_reticle(ctx, canvas, h)` to replace
either default. Both controllers expose player, alive, weapon, loaded,
capacity, reserve, reloading, recipe, extra and the results of
`bindings` functions called with (player, ctx). A pool may have no capacity
or reserve. Player panels also read health, max_health, armor and max_armor.
Use `:enable()`, `:disable()`, `:set_enabled(bool)`, `:is_enabled()` and
`:remove()` on either handle. Removing a controller releases its widgets.

Register matching weapon controllers on both peers. The host sends changed
magazine and reload state and the result of `extra(player, recipe, weapon)`
to each remote owner on `channel .. "_state"`. Choose a unique stable channel
per controller. Return small network-safe tables. Derive moving counters from
timestamps where possible. Set `sync=false` for local presentation only.

`hud.canvas(h, {height=720, max_aspect=16/9, padding=0})` uses virtual units.
The centered safe area narrows on 16:10 and stays centered on wider displays.
Use `c:anchor(point, dx, dy)` or `hud.anchor(c, point, dx, dy)`. Choose
top_left, top_center, top_right, center_left, center, center_right,
bottom_left, bottom_center or bottom_right. Positive offsets go right and down.
Use colon calls for rect, outline, bar, text, image, image_rot, line, circle
and arc with the same arguments as the paint functions. `c:measure(text, opts)`
returns virtual width and height.

For manual visibility, use `hud.suppress(owner, widgets)` with a unique
owner key and a widget name or list. Repeating a claim is harmless.
`hud.unsuppress(owner, widgets)` releases a subset. Omit widgets to release
all of that owner's claims. `hud.is_suppressed(name)` checks this mod's
kit claims. Other mods have their own masks. Avoid mixing raw
`ui.hide_widget` calls with kit claims on the same bit.
