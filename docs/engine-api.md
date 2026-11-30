# DOOM 2016 Engine API, Archetype Compilers and Lua Domain Kits

Snapmap+ exposes DOOM 2016's runtime in three explicit layers:

1. **DOOM 2016 Engine API** — the sandboxed C-to-Lua engine surface compiled into `XINPUT1_4.dll`. Every hook, entity method, render overlay, audio playing ID, and reflection write is strictly map-isolated and torn down automatically when a map ends.
2. **Snapmap+ Archetype Compilers** — plain-text files inside `entities/`, `materials/`, `effects/`, `environments/`, and `particles/` that compile into engine-native decls with DOOM 2016 conventions baked in (`type enemy`, `type entity`, `type weapon`, plus `type layered`, `type particle`, `type effect`, `type environment`, `type wound`).
3. **Lua Domain Kits** — embedded libraries loaded with `require(...)` from the DLL (`enemy`, `weapon`, `player`, plus `enemy_weapon`, `enemy_target`, `enemy_locomotion`, `enemy_snapmap`, `enemy_probe`, `pose_sync`, `ai_fsm`, `fsm_driver`).

---

## Strict Map Isolation Contract

Mods only affect maps that list them. When Play ends or a map unloads (`sh_script_map_end`), the runtime automatically:

- removes every registered `on.*` hook and zeroes all atomic hook counters (disabling idle detour dispatch),
- clears the multipart look-mirror registry,
- flushes the 2D HUD command queue and 3D Play-mode debug lines,
- releases camera overrides and 3rd-person `drawviewer` state,
- stops every Wwise playing ID started by `audio.post_event` and unregisters every custom game object created by `audio.register_obj`,
- restores every reflected decl/game-object write marked for map-end undo.

---

## 10-Pillar DOOM 2016 Engine API

### Pillar 1 — Unified Hook Bus & Pre-Damage Intercept

Register named hooks with `on.<hook>(key, fn)` or `on.add(hook_name, key, fn)`. Passing `nil` as `fn` or calling `on.unhook(hook_name, key)` removes the hook. Passing an entity as `key` binds the hook's lifetime to that entity (it is auto-removed when the entity dies and receives `me` as its first argument).

Supported hooks:
`before_damage`, `player_input`, `player_move`, `camera`, `player_anim`, `hud_paint`, `weapon_deploy`, `weapon_holster`, `weapon_fire`, `snapmap_action`.

`on.before_damage(key, fn(victim, hit))` intercepts both `idAI2` and `idPlayer` damage before health, pain, stagger, gore, or Siphon run:

- return `false` or `0` to cancel the damage,
- return a positive number to scale the damage,
- return `{ cancel = true | false, scale = number }` for structured overrides.

Scripted `e:damage(...)` and `radius_damage(...)` calls automatically apply the attacker's SnapMap `encounterMods.damageMod` (`aiVolatile.difficultyInfo`) so scripted enemies honor SnapMap encounter damage modifiers.

### Pillar 2 — Entity Binding, Bone/Tag Parenting & Look Mirroring

- `child:bind(parent, [oriented])`
- `child:bind_to_joint(parent, joint_name, [oriented])`
- `child:bind_to_tag(parent, tag_name, [oriented])`
- `child:unbind()`
- `e:parent()` -> entity or `nil`
- `e:children()` -> array of bound child entities
- `e:set_opacity(alpha)` -> wraps `idEntity::SetOpacity`
- `e:set_render_parm(name, {r, g, b, a})` -> sets a per-instance shader parameter on the entity's render model
- `child:mirror_parent_looks(enable)` -> mirrors every `idRenderModel::SetParmVec4` and `idEntity::SetOpacity` call on the parent (stagger/glory-kill highlight pulses, `FX_START_DEATH_2` burn-away fade, `modelFade`, tint/glow) to the child natively with zero per-frame Lua overhead

### Pillar 3 — Player Input, Physics & Native 3D Swimming (`WaterMove`)

- `on.player_input(key, fn(ply, cmd))` — intercepts `idPlayer::FilterUserCmd` (`cmd.forward`, `cmd.right`, `cmd.up`, `cmd.buttons`, `cmd.inhibited`, `cmd:held(name)`, `cmd:set(name)` / `cmd:set_button(name)`, `cmd:clear(name)` / `cmd:clear_button(name)`, `cmd:clear_move()`)
- `on.player_move(key, fn(ply))` — runs inside `idPhysics_Player::Evaluate` before movement integration
- `ply:velocity()`, `ply:set_velocity(vec)`, `ply:add_impulse(vec)`
- `ply:gravity([vec_or_scale])`, `ply:set_gravity(vec_or_scale)` (on projectiles, `p:gravity([units_per_sec_sq])` reads or sets projectile gravity)
- `ply:water_level()`, `ply:set_water_level(0..1)` — setting `> 0.425` activates DOOM 2016's compiled-in 3D swimming (`idPhysics_Player::WaterMove`); `> 0.74` enables full diving
- `ply:move_type()`, `ply:set_move_type("normal" | "noclip" | "spectator" | "freeze" | "dead")`
- `ply:is_crouching()`, `ply:is_on_ground()`
- `ply:view_angles()` -> `{ pitch, yaw, roll }`, `ply:set_view_angles(pitch, yaw, [roll])`

### Pillar 4 — Camera, Local 3rd-Person Body, 3P Animation & Cinematics

- `on.camera(key, fn(ply, view))` — intercepts `idPlayer::CalculateRenderView`. Return `{ origin = vec, angles = {pitch, yaw, roll}, fov = deg, drawviewer = true|false }`. Setting `drawviewer = true` sets `viewID = 0` on the frame's `idRenderView` and renders the local player's 3rd-person body while hiding 1st-person hands.
- `on.player_anim(key, fn(ply, body))` — intercepts `idPlayer::UpdateThirdPersonAnim`; return `false` to take full animation control of `body`.
- `ply:third_person_body()` -> the local player's 3P `idAnimatedEntity`
- `ply:set_fp_hands(enable)`
- `ply:set_camera(cam_ent)`, `ply:release_camera([cam_ent])`
- `ply:fade_screen(dur_sec, from_rgba, to_rgba, [hold_sec])`
- `ply:fade_letterbox(dur_sec, from_ratio, to_ratio)`

### Pillar 5 — Scripted Weapons (`SWEP`)

- `on.weapon_deploy(key, fn(ply, weapon_decl))`
- `on.weapon_holster(key, fn(ply, weapon_decl))` -> return `false` to block weapon switch
- `on.weapon_fire(key, fn(ply, weapon_decl, info))` -> intercepts `idWeapon::ResolveFire` (`info = { weapon = weapon_decl }`); return `false` to replace stock firing with custom Lua combat logic
- `ply:active_weapon()` -> weapon decl name or `nil`
- `ply:give_weapon(name)`, `ply:select_weapon(name)`

### Pillar 6 — Renderer-Agnostic 2D HUD & Play-Mode 3D Drawing

Both surfaces work identically on Vulkan and OpenGL without `.bswf` Flash movies or swapchain hooks:

- `on.hud_paint(key, fn(hud))` — drained inside `idDebugHUDLocal::Render` via `idRenderModelGui`:
  - `hud.width`, `hud.height` (live viewport dimensions read from the active `idRenderModelGui`)
  - `hud.rect(x, y, w, h, rgba)`
  - `hud.outline(x, y, w, h, thickness, rgba)`
  - `hud.bar(x, y, w, h, frac, fg_rgba, [bg_rgba])`
  - `hud.image(x, y, w, h, material_name, [rgba], [uv])`
  - `hud.text(x, y, text, [rgba], [scale])`
- Play-mode 3D line drawing (global `draw3d`, drained on the Play `idRenderWorld` via native `NavRenderLines` with hardware depth testing per line when `depth_test` is true):
  - `draw3d.line(from, to, [rgba], [depth_test])`
  - `draw3d.box(center, half_extents, [rgba], [depth_test])`
  - `draw3d.sphere(center, radius, [rgba], [segments], [depth_test])`
  - `draw3d.arrow(from, to, [rgba], [depth_test])`

### Pillar 7 & 8 — Native World, AI, Combat & Reflection

Existing entity, AI, animation, projectile, hitscan, nav/trace, and `idTypeInfo` reflection (`e:get`, `e:set`, `e:fields`, `e:class`, `decl`, `enum`, `fsm.*`) continue unchanged and integrate with the hook bus.

### Pillar 9 — Wwise Audio, Music & `AkAudioInput` PCM Seam

Global `audio`:

- `audio.id(name)` -> uint32 Wwise ID (`AK::SoundEngine::GetIDFromString`)
- `audio.post_event(name_or_id, [ent_or_id])` -> playing ID (auto-stopped on `map_end`)
- `audio.stop_playing(playing_id, [fade_ms])`
- `audio.stop_all([ent_or_id])`
- `audio.set_rtpc(name, value, [ent_or_id], [fade_ms])`
- `audio.set_state(group, state)`
- `audio.set_switch(group, state, [ent_or_id])`
- `audio.register_obj(id, [flags])`, `audio.unregister_obj(id)` (auto-unregistered on `map_end`)
- `audio.set_position(ent_or_id, pos, [forward], [up])` (accepts idTech Z-up vectors and converts to Wwise Y-up automatically; entity 0 maps to a dedicated non-zero Wwise game object cleaned up at `map_end`)
- `audio.pcm_available()` -> whether the compiled-in `AkAudioInput` PCM callback table is bound

### Pillar 10 — SnapMap Action Interception, Timelines & Encounter Linking

- `on.snapmap_action(key, fn(action, activator, info))` — intercepts `idSnapMapAction::RunAction` for every SnapMap action node (`info = { def, class }`); return `false` to suppress native execution.
- `ai:link_encounter(encounter_ent)` — calls `idAI2::LinkToEncounter` so scripted/summoned demons integrate into SnapMap encounter counters.
- Timeline control on `idTarget_Timeline` entities:
  - `tl:timeline_play([activator])`
  - `tl:timeline_stop()`
  - `tl:timeline_pause()`
  - `tl:timeline_resume()`
  - `tl:timeline_seek(ms)`
  - `tl:timeline_elapsed()` -> integer ms (`-1` when stopped)

---

## Snapmap+ Archetype Compilers

Plain-text files in `entities/*.decl` starting with `type enemy`, `type entity`, or `type weapon` compile into full DOOM 2016 `entityDef` decls at mod load time:

```text
{
    type enemy
    name "Dark Knight"
    standin hellknight
    model meshes/dark_knight.md6
    health 650
    height 180
}
```

- `type enemy` injects DOOM 2016 defaults (`FX_START_DEATH_2` burn-away, stagger/glory-kill defaults, SnapMap chassis fields, and tiered chainsaw fuel defaults).
- `type entity` emits a clean `idAnimatedEntity` / `idEntity` prop or actor scaffold ready for `bind(...)` and `mirror_parent_looks(true)`.
- `type weapon` emits a clean player weapon entity scaffold ready for `require("weapon").register(...)`.

---

## Lua Domain Kits

- `local enemy = require("enemy")` — enemy brain lifecycle (`enemy.bind(def, brain)`), replacing the previous `enemy_sdk` name cleanly.
- `local weapon = require("weapon")` — `weapon.register(def_name, { cooldown, on_deploy, on_holster, primary_fire, secondary_fire, draw_hud })`.
- `local player = require("player")` — `player.third_person_camera(opts)`, `player.water_volume(spec)`, and `player.dodge(spec)`.
