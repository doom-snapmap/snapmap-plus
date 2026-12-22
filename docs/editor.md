# Customizing the SnapMap editor

Use the `editor/` folder inside your mod (create the mod folder under `%LOCALAPPDATA%\snapmap-plus\mods\`, or run `sh_mods new "<name>"` in the console for a working example). Press **Refresh** in the Mods tab after editing it.

```text
my-mod/
  mod.json
  editor/
    toybox.json
    panels.json
    strings/
      en.json
      it.json
  entities/
  materials/
  images/
```

You choose the names of the JSON files directly under `editor/`. Give each entry a single definition within your mod. A tile refers to an entity and optionally inherits a stock tile's behavior. Its icon refers to a material. The material can use one of your images. A saved map refers to the placed entity by its stable identity.

## Group and place modules

Use the extensionless path of a [module source](authoring.md#build-a-blueprint-module)
as its key in `editor/toybox.json`. The following example puts
`map-modules/arena.decl` in a group called **Halls**.

```json
{
  "tabs": { "halls": { "title": "Halls" } },
  "modules": {
    "map-modules/arena": { "tab": "halls", "order": 10, "title": "Transfer hall" }
  }
}
```

Press **Refresh** in **Mods**. Expand the mod to check each module, preview
its model and choose **Place in Blueprint** with a map open in Blueprint
mode. **Assets > Modules** also lists available models. Check the indicated
file if a row is unavailable. The declaration, module card, palette model,
world collision and floor collision must come from the same version. Restart
the game if it already loaded an older version of the same module.

In Blueprint Add mode, custom groups follow the stock groups. Ungrouped
rooms appear under **\*Custom**. If the group indicator runs out of space,
custom groups combine. Restricted views keep the game's choices. Browsing
and previewing a room leave the map's dependencies alone.

Use matching openings to attach rooms. Place a room with no exits freely.
It has no door slots. When a prefab's slot count is stale, the editor can
rebuild the caps of a single room with no connections or references to
preserve. If the editor refuses a placement or load, check that the module
version matches the saved layout. Recreate affected prefabs with the correct
openings before retrying.

Diagnostic builds expose `moduleBlueprint` in engine status. The picker
counts describe the current list. Play receipts record module builds,
collision pointers and model requests. Check the rendered result in game.

## Move a tile

In **Assets -> Gameplay & Logic -> Editor defs**, select a tile and choose **Copy editor ID**. The stock chainsaw pickup is `weapons/chainsaw_mp_base`. This example moves it to the built-in Custom tab. Its pickup behavior, icon and property bindings come from the original tile.

```json
{
  "tiles": {
    "weapons/chainsaw_mp_base": { "tab": "snapmap-plus/custom" }
  }
}
```

The same rule works for `unknown/unknown`, stock demons and installed mod tiles. To target another mod's tile, use `mods/<salt>/<tile-id>`, with the salt from its `mod.json` and the tile ID from its editor definition. A row for an existing tile supplies just the fields you want to change. Use `order` for its native integer sort priority within the tab. Custom appears first even when a mod translates or renames it.

## Add a tile and a tab

```json
{
  "tabs": {
    "equipment": { "title": "equipment_tab" }
  },
  "tiles": {
    "control_panel": {
      "entity": "entities/control_panel",
      "base": "interactives/use_panel",
      "title": "panel_name",
      "description": "panel_help",
      "icon": "materials/panel_icon",
      "tab": "equipment"
    }
  }
}
```

Put the entity in `entities/control_panel.decl` and your icon material in `materials/panel_icon.decl`. Put the English text in `editor/strings/en.json`.

```json
{
  "equipment_tab": "Equipment",
  "panel_name": "Control panel",
  "panel_help": "Opens the service hatch."
}
```

Italian players see that English text until you supply the corresponding keys in `editor/strings/it.json`. You can translate one label at a time. The other supported game languages use `de`, `es`, `es-419`, `fr`, `ja`, `pl`, `pt`, `ru` and `zh-Hant`. The same catalogs serve titles, descriptions, sheet labels and settings.

A simple tab ID like `equipment` belongs to its mod. Two mods may both display "Equipment" and still have independent tabs. For a tab that several mods deliberately share, each participating mod declares the same ID and supplies its own caption. The six Campaign Interactables packs each declare `"shared/campaign-interactables": { "title": "ci_tab" }` and put their visible tiles there. Each pack works on its own. A stock tab can be targeted by its existing `#str_...` category tag.

On a tile that defines an `entity`, add `"fx": "effects/mist"` to start a preview at the tile's origin. This sets `edit.fxInfo.fxDecl` and `startCondition = "FX_NONE"`. The template can still specify the scale and attachment. In Play, an effect emitter uses its own `fxEffect`. A prop with an `fxDecl` needs a matching start event.

### Blocking Volume materials

To add a material to the native picker, include this section in a JSON file directly under `editor/`.

```json
{
  "blocking_materials": {
    "night": {
      "material": "materials/night",
      "icon": "materials/icons/night",
      "title": "night_title",
      "description": "night_desc",
      "category": "skyboxes"
    }
  }
}
```

Supply both material declarations and the two keys in `editor/strings/en.json`. A [sky material](graphics-sdk.md#a-sky-opening) opens a view through the volume. Use `skyboxes` for category 05 or the native category keys `#str_snapeditor_blocking_category01` through `#str_snapeditor_blocking_category06`.

Refresh rebuilds the list after the game's entries, sorted by mod salt and then entry ID. A material appears once. The picker stays local. Choosing the material saves its mod-qualified name on the volume, so the map can carry the material and its images.

An advanced tile can specify a native `template` under `editor/templates/`. This carries native features such as event wiring, animation or rendering data. The named JSON fields override the template. The installer keeps the original bytes of older tiles here so a migrated tile can reproduce its original build.

## Arrange a property sheet

Choose **Show property IDs** on an editor definition to find its native pages and property paths. Click an ID to copy it. For example, this adds a Collision sheet to Blocking Volume and moves two existing controls.

```json
{
  "sheets": {
    "volume/blocking": {
      "collision": {
        "title": "collision_title",
        "before": "native/displayName",
        "properties": {
          "blockPlayers": {},
          "blockDemons": { "after": "blockPlayers" }
        }
      }
    }
  }
}
```

Add `"collision_title": "Collision"` to your English catalog. Each control keeps its original inspector, binding and stored value. A property can override its `title`, `description` or native `inspector`. An existing binding can appear more than once in native data. The browser gives you its qualified ID in that case. A missing target contributes no change. Existing advanced native editor declarations live at `editor/native/generated/decls/<type>/<name>.decl`.

## Add a setting

```json
{
  "settings": {
    "show_collision": { "scope": "editor", "title": "show_collision_label", "default": true },
    "alarm_enabled": { "scope": "map", "title": "alarm_label", "default": true }
  }
}
```

Provide the two label keys in the English catalog. Each setting is a checkbox and can have a `description`. Native Settings applies or cancels edits together. An editor-scoped value belongs to the player. Put `"when": { "show_collision": true }` on the Collision sheet to make that arrangement optional. A map-scoped value belongs to the map using the mod. Its gameplay script reads it with `map_setting("alarm_enabled")`. The exact script build supplies the default on a clean installation.

## Multiple mods

Each installed mod contributes the fields it explicitly sets. One mod can move Unknown while another changes its icon or adds a sheet. If two mods change the same field, the mod with the alphabetically earlier salt wins. Removing it reveals the other contribution. A shared tab uses its stable ID in every language. The order of installation and the spelling of the on-screen label cannot change which object a rule targets.

A new tile's own `tab` and `order` are its defaults. Another installed mod can override either field. Removing that mod restores the tile owner's choice.

## Opening a map or placing a prefab

My Maps, rawmaps and prefabs use your installed copy of a mod. A folder in mods takes priority over a Workshop subscription. Choose **Update** in Workshop to install the latest release. Your maps pick it up when you open them.

If the author removed an object, the editor keeps its position and name on an Unknown object. You can replace it or delete it. Connections that still work remain in place. A removed room stops the load so you can restore the mod that supplied it. Save to keep the changes. If the entire mod is missing, temporary stand-ins preserve the original objects' names until you install it again.

## What a published map downloads

A published map records the exact slices for its placed objects and any mods the author enabled map-wide. Community Play and co-op keep those slices even after the author updates the Workshop listing. For example, placing the Crucible from Campaign Interactables includes its entity, interaction and animation dependencies, as well as its own Toybox icon and description. Someone who opens a copy to edit or remix can identify that same placed object. Files already in the player's cache can be reused.

The player's Toybox layout, custom property sheets and editor preferences come from locally installed mods. Playing a map leaves those choices alone. A map-scoped gameplay setting travels with the map and its script.
