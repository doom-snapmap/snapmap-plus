-- weapon.lua -- Scripted Weapon (SWEP) domain kit over the DOOM 2016 Engine API.
-- Supports single-mode custom weapons and multi-mod Benchmark B weapons
-- (weapon-mod switching, 1P idHands actions, named submesh kits, variant decl
-- swaps, heat/charge/cooldown meters, custom HUD reticles with automatic stock
-- reticle hide/restore, and K3 combat.damage_hit integration).
--
-- Simple usage (100% backward compatible):
--   local weapon = require("weapon")
--   weapon.register("weapon/player/my_blade", {
--       cooldown = 0.45,
--       on_deploy = function(ply) ... end,
--       on_holster = function(ply) ... end,
--       primary_fire = function(ply, name, info) return false end,
--       secondary_fire = function(ply, name) ... end,
--       draw_hud = function(hud, ply) ... end,
--   })
--
-- Multi-mod usage (Benchmark B):
--   weapon.register("weapon/player/heavy_cannon", {
--       mod_swap_button = "RELOAD",
--       hide_stock_reticle = true,
--       heat_decay = 0.35,
--       mods = {
--           {
--               name = "micro_missiles",
--               decl = "weapon/player/heavy_cannon_mm",
--               submeshes = { mod_missiles = true, mod_scope = false },
--               hands_action = "mod_swap",
--               archetype = "rocket",
--               gore = "rocket",
--               alt_fire = function(ply, name, cmd, self) ... end,
--               reticle = { gap = 8, length = 10, arc_radius = 20 },
--           },
--           {
--               name = "precision_bolt",
--               decl = "weapon/player/heavy_cannon_pb",
--               submeshes = { mod_missiles = false, mod_scope = true },
--               hands_action = "mod_swap",
--               archetype = "gauss",
--               gore = "gauss",
--               alt_fire = function(ply, name, cmd, self) ... end,
--               reticle = { gap = 4, length = 14, dot_radius = 2, ring_radius = 18 },
--           },
--       },
--   })

local M = {}

local function clamp01(v)
    if v < 0 then return 0 end
    if v > 1 then return 1 end
    return v
end

local function decl_text(v)
    if type(v) == "string" then return v end
    if type(v) == "userdata" then return tostring(v) end
    return nil
end

local function matches_def(actual, wanted, salt)
    local a = decl_text(actual)
    local w = decl_text(wanted)
    if not a or not w or w == "" then return false end
    if a == w then return true end
    local owner = a:match("^mods/([^/]+)/")
    if owner and salt and owner ~= salt then return false end
    local n = #w
    if #a > n and a:sub(#a - n) == "/" .. w then return true end
    return false
end

local combat = require("combat")
local hud_kit = require("hud")

local function draw_default_reticle(h, cfg, ctx)
    if type(cfg) ~= "table" then cfg = {} end
    local cx, cy = h.width * 0.5, h.height * 0.5
    local color = cfg.color or { 1, 1, 1, 0.92 }
    if ctx.overheated then
        color = cfg.overheat_color or { 1.0, 0.25, 0.2, 0.95 }
    end

    local base_gap = tonumber(cfg.gap) or 6
    local spread = (tonumber(cfg.heat_spread) or 6) * (ctx.heat or 0)
    local gap = math.max(0, base_gap + spread)
    local len = tonumber(cfg.length) or 10
    local thick = tonumber(cfg.thickness) or 2

    if cfg.material and cfg.material ~= "" then
        local sz = tonumber(cfg.size) or 32
        local ang = tonumber(cfg.angle_deg) or 0
        h.image_rot(cx - sz * 0.5, cy - sz * 0.5, sz, sz, ang, cfg.material, color)
    end
    if len > 0 then
        h.line(cx - gap - len, cy, cx - gap, cy, thick, color)
        h.line(cx + gap, cy, cx + gap + len, cy, thick, color)
        h.line(cx, cy - gap - len, cx, cy - gap, thick, color)
        h.line(cx, cy + gap, cx, cy + gap + len, thick, color)
    end
    local dot_r = tonumber(cfg.dot_radius) or 0
    if dot_r > 0 then
        h.circle(cx, cy, dot_r, { color = color, filled = true, thickness = 1, segments = 16 })
    end
    local ring_r = tonumber(cfg.ring_radius) or 0
    if ring_r > 0 then
        h.circle(cx, cy, ring_r,
            { color = cfg.ring_color or color, filled = false, thickness = tonumber(cfg.ring_thickness) or 2, segments = tonumber(cfg.ring_segments) or 32 })
    end

    local arc_val = ctx.charge or 0
    if cfg.arc_source == "heat" or (cfg.arc_source == nil and arc_val <= 0.001 and (ctx.heat or 0) > 0.001) then
        arc_val = ctx.heat or 0
    elseif cfg.arc_source == "cooldown" then
        arc_val = ctx.cooldown or 0
    end
    local arc_r = tonumber(cfg.arc_radius) or 0
    if arc_r == 0 and ((ctx.charge or 0) > 0.001 or (ctx.heat or 0) > 0.001) then
        arc_r = math.max(18, gap + len + 4)
    end
    if arc_r > 0 and arc_val > 0.001 then
        local start_a = tonumber(cfg.arc_start_deg) or -90
        local end_a = start_a + 360.0 * clamp01(arc_val)
        local arc_col = cfg.arc_color or (ctx.overheated and { 1, 0.25, 0.2, 0.95 } or { 0.35, 0.85, 1.0, 0.95 })
        h.arc(cx, cy, arc_r, start_a, end_a,
            { thickness = tonumber(cfg.arc_thickness) or 3, color = arc_col, segments = tonumber(cfg.arc_segments) or 24 })
    end

    if cfg.show_mod_label ~= false and ctx.mod and ctx.mod.name then
        local label = tostring(ctx.mod.label or ctx.mod.name)
        local scale = tonumber(cfg.label_scale) or 0.9
        local ly = cy + math.max(arc_r, gap + len) + 10
        local tw = ui.measure_text(label, { scale = scale, proportional = false })
        local lx = cx - tw * 0.5
        h.text(lx, ly, label, { color = cfg.label_color or color, scale = scale, proportional = false })
    end
end

local function client_realm()
    return net and net.is_client and net.is_client()
end

function M.damage_hit(target, opts)
    if client_realm() then return false end
    return combat.damage_hit(target, opts)
end

local function register(def_name, spec, exact)
    assert(type(def_name) == "string" and def_name ~= "", "weapon.register needs a weapon decl name")
    assert(type(spec) == "table", "weapon.register needs a spec table")

    local key = "swep:" .. def_name
    local client_only = client_realm()
    local salt = ui and ui.hud_material and ui.hud_material("_hud"):match("^mods/([^/]+)/")

    local base_cooldown = tonumber(spec.cooldown) or 0
    local base_alt_cooldown = tonumber(spec.alt_cooldown) or base_cooldown
    -- A button is a name or a bitmask, as cmd:held takes it; the input frame resolves it.
    local alt_button = spec.alt_button or "ALTFIRE"
    local swap_button = spec.mod_swap_button
    local swap_cooldown = tonumber(spec.mod_swap_cooldown) or 0.25
    local suppress_mod_swap = (spec.suppress_mod_swap ~= false)

    local mods = (type(spec.mods) == "table" and #spec.mods > 0) and spec.mods or nil
    local initial_mod_idx = nil
    if mods then
        initial_mod_idx = 1
        if type(spec.initial_mod) == "number" and spec.initial_mod >= 1 and spec.initial_mod <= #mods then
            initial_mod_idx = math.floor(spec.initial_mod)
        elseif type(spec.initial_mod) == "string" then
            for i = 1, #mods do
                if mods[i].name == spec.initial_mod then
                    initial_mod_idx = i
                    break
                end
            end
        end
    end

    local initial_heat = clamp01(tonumber(spec.initial_heat) or 0)
    local initial_charge = clamp01(tonumber(spec.initial_charge) or 0)
    local reticle_owner = {}

    -- Weak-keyed per-player mutable state so co-op players never share cooldowns,
    -- swap-button edges, active mod indices, heat/overheat, or charge meters.
    local pstate = setmetatable({}, { __mode = "k" })
    local fallback_player_key = {}

    local function new_player_state()
        return {
            last_primary = -999,
            last_secondary = -999,
            last_mod_swap = -999,
            last_meter_time = nil,
            prev_swap_down = false,
            active_mod_idx = initial_mod_idx,
            heat = initial_heat,
            charge = initial_charge,
            overheated = false,
            overheat_until = -999,
            equipped_state = false,
        }
    end

    local function state_of(ply)
        local k = ply
        if k == nil then
            k = player.local_player() or fallback_player_key
        end
        local s = pstate[k]
        if not s then
            s = new_player_state()
            if k ~= fallback_player_key then
                local fb = rawget(pstate, fallback_player_key)
                if fb then
                    for fk, fv in pairs(fb) do s[fk] = fv end
                    pstate[fallback_player_key] = nil
                end
            end
            pstate[k] = s
        end
        return s
    end

    local has_any_reticle = (spec.reticle ~= nil and spec.reticle ~= false)
    if not has_any_reticle and mods then
        for i = 1, #mods do
            if mods[i].reticle ~= nil and mods[i].reticle ~= false then
                has_any_reticle = true
                break
            end
        end
    end
    local want_hide_stock = (spec.hide_stock_reticle == true) or
                            (spec.hide_stock_reticle == nil and has_any_reticle)

    local function current_mod(s)
        if not mods or not s or not s.active_mod_idx then return nil end
        return mods[s.active_mod_idx]
    end

    local function matches_weapon(actual)
        if exact then return decl_text(actual) == def_name end
        if matches_def(actual, def_name, salt) then return true end
        if mods then
            for i = 1, #mods do
                if mods[i].decl and matches_def(actual, mods[i].decl, salt) then
                    return true
                end
            end
        end
        return false
    end

    local function sync_stock_reticle(is_equipped)
        if not want_hide_stock then return end
        if is_equipped then hud_kit.suppress(reticle_owner, "reticle")
        else hud_kit.unsuppress(reticle_owner, "reticle") end
    end

    local function apply_submeshes(ply, map)
        if not ply or ply~=player.local_player() or type(map) ~= "table" then return end
        for mesh_name, vis in pairs(map) do
            if type(mesh_name) == "string" and mesh_name ~= "" then
                ply:weapon_set_submesh(mesh_name, vis ~= false)
            end
        end
    end

    local function advance_meters(s, dt, charging)
        if not s or not dt or dt <= 0 then return end
        local mod = current_mod(s)
        local heat_decay = tonumber((mod and mod.heat_decay) or spec.heat_decay) or 0.35
        local charge_rate = tonumber((mod and mod.charge_rate) or spec.charge_rate) or 0
        local charge_decay = tonumber((mod and mod.charge_decay) or spec.charge_decay) or 0.6

        if s.heat > 0 and heat_decay > 0 then
            s.heat = clamp01(s.heat - heat_decay * dt)
        end
        if s.overheated then
            local t = now()
            if t >= s.overheat_until and s.heat <= (tonumber(spec.overheat_recover) or 0.25) then
                s.overheated = false
            end
        end
        if charging and charge_rate > 0 then
            s.charge = clamp01(s.charge + charge_rate * dt)
        elseif not charging and s.charge > 0 and charge_decay > 0 then
            s.charge = clamp01(s.charge - charge_decay * dt)
        end
    end

    local function tick_meters_from_clock(s, charging)
        if not s then return end
        local t = now()
        if s.last_meter_time == nil then
            s.last_meter_time = t
            return
        end
        local dt = t - s.last_meter_time
        s.last_meter_time = t
        if dt > 0 and dt < 2.0 then
            advance_meters(s, dt, charging)
        end
    end

    local handle = { name = def_name }

    local function add_heat_internal(ply, delta)
        local s = state_of(ply)
        if not delta or delta == 0 then return s.heat end
        s.heat = clamp01(s.heat + delta)
        local thresh = tonumber(spec.overheat_threshold) or 1.0
        if delta > 0 and s.heat >= thresh and not s.overheated then
            s.overheated = true
            local t = now()
            s.overheat_until = t + (tonumber(spec.overheat_cooldown) or 1.5)
            if type(spec.on_overheat) == "function" then
                spec.on_overheat(ply, handle)
            end
        end
        return s.heat
    end

    function handle:mod(ply) return current_mod(state_of(ply)) end
    function handle:mod_index(ply) return state_of(ply).active_mod_idx end
    function handle:mod_name(ply)
        local m = current_mod(state_of(ply))
        return m and m.name or nil
    end
    function handle:heat(ply) return state_of(ply).heat end
    function handle:set_heat(v, ply)
        local s = state_of(ply)
        s.heat = clamp01(tonumber(v) or 0)
        if s.heat <= 0 then s.overheated = false end
        return s.heat
    end
    function handle:add_heat(dv, ply) return add_heat_internal(ply, tonumber(dv) or 0) end
    function handle:is_overheated(ply) return state_of(ply).overheated end
    function handle:charge(ply) return state_of(ply).charge end
    function handle:set_charge(v, ply)
        local s = state_of(ply)
        s.charge = clamp01(tonumber(v) or 0)
        return s.charge
    end
    function handle:add_charge(dv, ply)
        local s = state_of(ply)
        s.charge = clamp01(s.charge + (tonumber(dv) or 0))
        return s.charge
    end
    function handle:update_meters(dt, charging, ply) advance_meters(state_of(ply), tonumber(dt) or 0, charging == true) end
    function handle:cooldown_fraction(ply)
        local s = state_of(ply)
        if client_only and s.remote_cooldown then return s.remote_cooldown end
        local mod = current_mod(s)
        local cd = tonumber((mod and mod.cooldown) or base_cooldown) or 0
        if cd <= 0 then return 1.0 end
        return clamp01((now() - s.last_primary) / cd)
    end

    function handle:set_mod(ply, target)
        if client_only or not mods or #mods == 0 then return false end
        local idx = nil
        if type(target) == "number" then
            idx = math.floor(target)
        elseif type(target) == "string" then
            for i = 1, #mods do
                if mods[i].name == target then
                    idx = i
                    break
                end
            end
        end
        if not idx or idx < 1 or idx > #mods then return false end

        local s = state_of(ply)
        local old_mod = current_mod(s)
        local new_mod = mods[idx]
        if old_mod and old_mod ~= new_mod and type(old_mod.on_exit) == "function" then
            old_mod.on_exit(ply, old_mod, handle)
        end

        s.active_mod_idx = idx

        local action = new_mod.hands_action
        if action == nil then action = spec.mod_swap_action end
        if action == nil then action = "mod_swap" end

        local swapped_decl = false
        if ply and new_mod.decl and new_mod.decl ~= "" then
            local cur = ply:active_weapon()
            if not matches_def(cur, new_mod.decl, salt) then
                local sopts = {}
                if type(spec.swap_opts) == "table" then
                    for k, v in pairs(spec.swap_opts) do sopts[k] = v end
                end
                if type(new_mod.swap_opts) == "table" then
                    for k, v in pairs(new_mod.swap_opts) do sopts[k] = v end
                end
                if sopts.preserve_ammo == nil then sopts.preserve_ammo = true end
                if sopts.take_old == nil then sopts.take_old = true end
                if new_mod.submeshes and sopts.submeshes == nil then
                    sopts.submeshes = new_mod.submeshes
                end
                if action and action ~= false and sopts.action == nil then
                    sopts.action = action
                end
                swapped_decl = ply:swap_weapon_variant(new_mod.decl, sopts)
            end
        end

        if ply and not swapped_decl then
            apply_submeshes(ply, new_mod.submeshes)
            if action and action ~= false then
                ply:hands_play_action(action)
            end
        end

        if type(new_mod.on_enter) == "function" then
            new_mod.on_enter(ply, new_mod, handle)
        end
        if type(spec.on_mod_change) == "function" then
            spec.on_mod_change(ply, new_mod, old_mod, handle)
        end
        return true
    end

    function handle:next_mod(ply)
        if client_only or not mods or #mods == 0 then return nil end
        local s = state_of(ply)
        local nxt = ((s.active_mod_idx or 0) % #mods) + 1
        handle:set_mod(ply, nxt)
        return current_mod(s)
    end

    function handle:damage_hit(ply, target, opts)
        if client_only then return false end
        local mod = current_mod(state_of(ply))
        local merged = {}
        if type(opts) == "table" then
            for k, v in pairs(opts) do merged[k] = v end
        end
        if merged.attacker == nil then merged.attacker = ply end
        if merged.inflictor == nil then merged.inflictor = ply end
        if merged.archetype == nil and merged.damage == nil then
            merged.archetype = (mod and mod.archetype) or spec.archetype
        end
        if merged.gore == nil then
            merged.gore = (mod and mod.gore) or spec.gore
        end
        if merged.dir == nil and ply then
            local _, fwd = ply:weapon_muzzle_pos()
            if fwd then merged.dir = fwd end
        end
        return M.damage_hit(target, merged)
    end

    function handle:hitscan(ply, opts)
        opts = opts or {}
        if client_only or not ply then return nil end
        local origin, fwd = ply:weapon_muzzle_pos(opts.slot)
        if not origin or not fwd then return nil end
        local to = origin + fwd * (tonumber(opts.range) or 4096)
        local tr = physics.trace(origin, to, { radius = opts.radius or 0, ignore = opts.ignore or ply })
        if tr and tr.entity then
            local hit_opts = {}
            for k, v in pairs(opts) do hit_opts[k] = v end
            hit_opts.range, hit_opts.radius, hit_opts.ignore, hit_opts.slot = nil, nil, nil, nil
            hit_opts.dir = hit_opts.dir or fwd
            hit_opts.point = hit_opts.point or tr.point
            tr.landed = handle:damage_hit(ply, tr.entity, hit_opts)
        end
        tr = tr or {}
        tr.origin = origin
        tr.forward = fwd
        return tr
    end

    -- Hooks: deploy & holster (server-only hooks; skipped in co-op client realm)
    local need_deploy = (not client_only) and ((spec.on_deploy ~= nil) or (mods ~= nil) or want_hide_stock)
    if need_deploy then
        on.weapon_deploy(key, function(ply, name)
            local s = state_of(ply)
            local is_hud_ply = (ply ~= nil and ply == player.local_player())
            if matches_weapon(name) then
                local was_equipped = s.equipped_state
                s.equipped_state = true
                if is_hud_ply then
                    sync_stock_reticle(true)
                end
                -- Sync active mod index if a specific variant decl was deployed directly.
                if mods then
                    for i = 1, #mods do
                        if mods[i].decl and matches_def(name, mods[i].decl, salt) then
                            s.active_mod_idx = i
                            break
                        end
                    end
                    local m = current_mod(s)
                    if m and m.submeshes then
                        apply_submeshes(ply, m.submeshes)
                    end
                end
                if not was_equipped and type(spec.on_deploy) == "function" then
                    spec.on_deploy(ply, name, handle)
                elseif was_equipped and type(spec.on_variant_deploy) == "function" then
                    spec.on_variant_deploy(ply, name, handle)
                end
            else
                if s.equipped_state then
                    s.equipped_state = false
                    if is_hud_ply then
                        sync_stock_reticle(false)
                    end
                end
            end
        end)
    end

    local need_holster = (not client_only) and ((spec.on_holster ~= nil) or want_hide_stock)
    if need_holster then
        on.before_weapon_holster(key, function(ply, name, next_name)
            if matches_weapon(name) then
                -- Switching between two variant decls of the same multi-mod weapon is not a full holster.
                if next_name and next_name ~= "" and matches_weapon(next_name) then
                    return
                end
                local res = nil
                if type(spec.on_holster) == "function" then
                    res = spec.on_holster(ply, name, next_name, handle)
                end
                if res == false then return false end
                local s = state_of(ply)
                s.equipped_state = false
                if ply ~= nil and ply == player.local_player() then
                    sync_stock_reticle(false)
                end
            end
        end)
    end

    -- Primary fire (supports spec.primary_fire and per-mod primary_fire + heat/cooldown)
    local has_primary = (not client_only) and ((spec.primary_fire ~= nil) or (spec.heat_per_shot ~= nil))
    if not client_only and not has_primary and mods then
        for i = 1, #mods do
            if mods[i].primary_fire ~= nil or mods[i].heat_per_shot ~= nil then
                has_primary = true
                break
            end
        end
    end
    if has_primary then
        on.weapon_fire(key, function(ply, name, info)
            if not matches_weapon(name) then return end
            local s = state_of(ply)
            tick_meters_from_clock(s, false)
            if s.overheated then return false end
            local mod = current_mod(s)
            local cd = tonumber((mod and mod.cooldown) or base_cooldown) or 0
            local t = now()
            if cd > 0 and (t - s.last_primary) < cd then
                return false
            end
            s.last_primary = t
            local hps = tonumber((mod and mod.heat_per_shot) or spec.heat_per_shot) or 0
            if hps > 0 then add_heat_internal(ply, hps) end
            local fn = (mod and mod.primary_fire) or spec.primary_fire
            if type(fn) == "function" then
                return fn(ply, name, info, handle)
            end
        end)
    end

    -- Secondary / alt-fire, charge button, and mod-swap input
    local has_secondary = (not client_only) and ((spec.secondary_fire ~= nil) or (spec.alt_fire ~= nil) or
                          (spec.charge_rate ~= nil) or (mods ~= nil and swap_button ~= nil))
    if not client_only and not has_secondary and mods then
        for i = 1, #mods do
            if mods[i].secondary_fire ~= nil or mods[i].alt_fire ~= nil or mods[i].charge_rate ~= nil then
                has_secondary = true
                break
            end
        end
    end
    if has_secondary then
        on.before_player_input(key .. ":alt", function(ply, cmd)
            local s = state_of(ply)
            local active = ply:active_weapon()
            if not matches_weapon(active) then
                s.prev_swap_down = false
                return
            end
            local alt_down = cmd:held(alt_button)
            tick_meters_from_clock(s, alt_down)

            -- Rising-edge weapon-mod swap button
            if mods and swap_button ~= nil then
                local swap_down = cmd:held(swap_button)
                if swap_down and not s.prev_swap_down then
                    local t = now()
                    if swap_cooldown <= 0 or (t - s.last_mod_swap) >= swap_cooldown then
                        s.last_mod_swap = t
                        handle:next_mod(ply)
                    end
                end
                s.prev_swap_down = swap_down
                if swap_down and suppress_mod_swap then
                    cmd:clear_button(swap_button)
                end
            end

            -- Alt / secondary fire (mod-specific overrides base)
            local mod = current_mod(s)
            local alt_fn = (mod and (mod.alt_fire or mod.secondary_fire)) or
                           spec.alt_fire or spec.secondary_fire
            if alt_fn and alt_down then
                local acd = tonumber((mod and mod.alt_cooldown) or base_alt_cooldown) or 0
                local t = now()
                if acd <= 0 or (t - s.last_secondary) >= acd then
                    s.last_secondary = t
                    alt_fn(ply, active, cmd, handle)
                end
                if spec.suppress_alt or (mod and mod.suppress_alt) then
                    cmd:clear_button(alt_button)
                end
            end
        end)
    end

    -- A manual publisher takes precedence over derived meters. Hashing the
    -- declaration keeps a SWEP's channel stable across registration orders.
    local telemetry
    local sync_view = mods or has_any_reticle or spec.draw_hud
    if on.hud_collect and hud_kit.publish_weapon and (spec.hud~=false or sync_view) then
        local id = 0
        for i=1,#def_name do id = (id*31+def_name:byte(i)) & 0x7fffffff end
        local opts = type(spec.hud)=="table" and spec.hud or {}
        local function derived(ply,active)
            local s = state_of(ply)
            local mod = current_mod(s) or {}
            local data = {title=opts.title or mod.title or spec.title,icon=opts.icon or mod.icon or spec.icon}
            if mod.heat_per_shot or spec.heat_per_shot or spec.initial_heat then
                data.mode,data.heat,data.overheated = "heat",s.heat,s.overheated
                data.cooldown_frac = s.overheated and 1-s.heat or 0
            elseif mod.charge_rate or spec.charge_rate or spec.initial_charge then
                data.mode,data.charges,data.max_charges = "charge",s.charge>=1 and 1 or 0,1
                data.progress,data.ready = s.charge,s.charge>=1
            else
                local clip,size,reserve = ply:weapon_magazine()
                if clip~=nil and size and size>0 then
                    data.mode,data.clip,data.clip_size,data.reserve = "magazine",clip,size,reserve or 0
                    local hands = ply:hands_state() or {}
                    data.reloading = hands.pending_action=="reload" or (hands.node or ""):find("^reload")~=nil
                        or (hands.state or ""):find("^reloading")~=nil
                    data.empty = clip == 0
                else
                    data.count,data.max = ply:weapon_ammo()
                    data.mode = data.count and "pool" or "none"
                end
            end
            return data
        end
        -- A remote reticle and its mesh variants use the same owner-scoped
        -- sample as the weapon card. No firing, swap or overheat callbacks
        -- run on the receiving machine. Never transmit a game-clock epoch.
        local function snapshot(ply,active,entry)
            local s = state_of(ply)
            tick_meters_from_clock(s,false)
            local data
            if spec.hud==false then data={mode="none"}
            else data=(opts.state or derived)(ply,active,entry) end
            if not data or not sync_view then return data end
            local out = {}
            for k,v in pairs(data) do out[k]=v end
            out.swep = {mod=s.active_mod_idx,heat=s.heat,overheated=s.overheated,
                charge=s.charge,cooldown=handle:cooldown_fraction(ply)}
            return out
        end
        local function present(ctx)
            local view = ctx.packet and ctx.packet.swep
            if client_only and view then
                local s = state_of(ctx.player)
                s.heat,s.charge,s.overheated = view.heat,view.charge,view.overheated
                s.remote_cooldown = view.cooldown
                if mods and mods[view.mod] then
                    s.active_mod_idx = view.mod
                    apply_submeshes(ctx.player,mods[view.mod].submeshes)
                end
            end
            if opts.viewmodel then opts.viewmodel(ctx) end
        end
        telemetry = hud_kit.publish_weapon({[def_name]=spec},{
            resolve=function(_,active) if matches_weapon(active) then return spec end end,
            channel=opts.channel or "sw"..id, state=snapshot, automatic=true,
            viewmodel=(client_only and sync_view) and present or opts.viewmodel,
            viewmodel_only=spec.hud==false, cursor=opts.cursor, exclusive_cursor=opts.exclusive_cursor
        })
    end

    -- HUD paint: custom reticle, stock reticle hide/restore sync, and spec.draw_hud
    local need_hud = (spec.draw_hud ~= nil) or has_any_reticle or want_hide_stock
    if need_hud then
        on.hud_paint(key .. ":hud", function(hud)
            local ply = player.local_player()
            if not ply then
                sync_stock_reticle(false)
                return
            end
            local s = state_of(ply)
            local active = ply:active_weapon()
            local is_eq = matches_weapon(active) and (not ply.alive or ply:alive())
            s.equipped_state = is_eq
            local sight = not hud_kit.legacy_sight or hud_kit.legacy_sight(hud)
            sync_stock_reticle(is_eq and sight)
            if not is_eq then return end

            if not client_only then tick_meters_from_clock(s, false) end

            local mod = current_mod(s)
            local ctx = {
                weapon = active,
                mod = mod,
                mod_index = s.active_mod_idx,
                heat = s.heat,
                charge = s.charge,
                overheated = s.overheated,
                cooldown = handle:cooldown_fraction(ply),
            }

            local ret = (mod and mod.reticle ~= nil) and mod.reticle or spec.reticle
            if not sight then ret=false end
            if type(ret) == "function" then
                ret(hud, ply, ctx, handle)
            elseif ret == true or type(ret) == "table" then
                draw_default_reticle(hud, ret == true and {} or ret, ctx)
            end

            if type(spec.draw_hud) == "function" then
                spec.draw_hud(hud, ply, active, handle)
            end
        end)
    end

    function handle:unregister()
        if telemetry then telemetry:remove() end
        for _, s in pairs(pstate) do
            s.equipped_state = false
        end
        sync_stock_reticle(false)
        if need_deploy then on.unhook("weapon_deploy", key) end
        if need_holster then on.unhook("before_weapon_holster", key) end
        if has_primary then on.unhook("weapon_fire", key) end
        if has_secondary then on.unhook("before_player_input", key .. ":alt") end
        if need_hud then on.unhook("hud_paint", key .. ":hud") end
    end

    return handle
end

function M.register(def_name, spec)
    return register(def_name, spec, false)
end

-- A single authored weapon. The native clip and ammo declarations own
-- counts and transfer timing. Lua only translates input and observes events.
local Class = {}
Class.__index = Class

function M.class(spec)
    assert(type(spec) == "table", "weapon.class needs a table")
    local fields = {
        reload = "boolean", on_fire = "function", on_reload = "function",
        on_deploy = "function", on_holster = "function", alt_fire = "function",
        cooldown = "number", alt_cooldown = "number", draw_hud = "function",
        reticle = "table", hud = "table",
    }
    local copy = {}
    for k, v in pairs(spec) do
        local kind = fields[k]
        assert(kind, "Unknown weapon.class field '" .. tostring(k) ..
            "'. Set clip and ammo in the weapon declaration. Use weapon.register for variants.")
        assert(type(v) == kind or ((k == "hud" or k == "reticle") and type(v) == "boolean"),
            "weapon.class field '" .. k .. "' needs a " .. kind)
        if kind == "number" then
            assert(v >= 0 and v < math.huge, k .. " needs a nonnegative duration in seconds")
        end
        copy[k] = v
    end
    copy.primary_fire = copy.on_fire
    return setmetatable({ spec = copy }, Class)
end

function Class:bind(id)
    assert(type(id) == "string" and id ~= "", "weapon class needs this mod's weapon name")
    -- hud_material uses the runtime's shared mod-name resolver. Like the HUD
    -- publisher, compare the entire name so another pack can use the same id.
    local name = ui.hud_material(id)
    local spec = self.spec
    local handle = register(name, spec, true)
    local key = "swep:" .. name .. ":reload"
    local client = net.is_client()
    if spec.on_reload and not client then
        on.weapon_reload(key, function(ply, weapon, mode, phase)
            if weapon and weapon:decl() == name then spec.on_reload(ply, phase, mode, handle) end
        end)
    end
    if spec.reload then
        local held = setmetatable({}, { __mode = "k" })
        on.before_player_input(key, function(ply, cmd)
            if client and ply ~= player.local_player() then return end
            if ply:active_weapon() ~= name then held[ply] = nil; return end
            local down = ply == player.local_player() and cmd:key_held("R")
            local requested = cmd:pressed("RELOAD") or (down and not held[ply])
            held[ply] = down
            if not requested or cmd.inhibited or cmd:held("MELEE") then return end
            -- A stale local magazine or hands sample can decline prediction.
            -- The host still needs the input edge to evaluate its own state.
            if client then cmd:set_button("RELOAD") end
            local clip, capacity, reserve = ply:weapon_magazine()
            if not clip or not capacity or not reserve then return end
            if clip >= capacity or reserve <= 0 then return end
            local h = ply:hands_state()
            if not h or (h.weapon and h.weapon ~= name) or h.pending_action == "reload" or
               (h.node or ""):match("^reload") or (h.state or ""):match("^reloading") then return end
            if ply:hands_play_action("reload") then
                cmd:clear_button("SPRINT")
                cmd:clear_button("PRIMARY")
            end
        end)
    end
    local unregister = handle.unregister
    function handle:unregister()
        if spec.reload then on.unhook("before_player_input", key) end
        if spec.on_reload and not client then on.unhook("weapon_reload", key) end
        unregister(self)
    end
    return handle
end

-- Server-side gravity gun. One controller per weapon, shared across
-- wielders. Use :find(owner, eye, forward), :catch(owner, target, now),
-- :hold(grip, eye, forward, now) and :release(grip, direction or nil).
-- Supply round(entity) to convert shots and actor(entity) to opt in AI.
-- A caught projectile is consumed immediately. Its fuse and attacker
-- belong to the original launch, never to the returned round.
local Tractor = {}
Tractor.__index = Tractor
local claimed = {}

function M.tractor_beam(options)
    local o = options or {}
    local pad = o.padding or 4
    local ang = o.angle or 10
    return setmetatable({
        range=o.range or 512, distance=o.distance or 96, speed=o.speed or 1200,
        slope=math.tan(math.rad(ang)), padding=pad,
        proj_slope=math.tan(math.rad(o.projectile_angle or ang)),
        proj_padding=o.projectile_padding or math.max(pad, 36),
        radius=o.radius or 96, max_speed=o.max_speed or math.huge,
        actor=o.actor, round=o.round, prop=o.prop, filter=o.filter,
        response=o.response or 18,
    }, Tractor)
end

local function body_kind(self, e)
    if e:is_projectile() then
        if self.round then return "projectile" end
        return
    end
    if e:monster_type() and e:alive() then
        if self.actor and self.actor(e) then return "actor" end
        return
    end
    if self.prop then
        if self.prop(e) then return "prop" end
    elseif e:is_pushable() then
        return "prop"
    end
end

function Tractor:find(owner, eye, forward)
    if client_realm() then return end
    local best, score
    local function consider(e)
        if e == owner or claimed[e] or not e:exists() or e:is_player() then return end
        if self.filter and not self.filter(e, owner) then return end
        local pos = e:position()
        if not pos then return end
        local kind = body_kind(self,e)
        if not kind then return end
        local shot = kind == "projectile"
        local lo, hi = e:bounds()
        local half = lo and hi and (hi-lo)*.5 or forward*0
        local offset = lo and hi and (lo+hi)*.5 or forward*0
        local delta = pos+offset-eye
        local along, size = forward:dot(delta), half:length()
        if along <= 0 or delta:length() > self.range then return end
        local pad = shot and self.proj_padding or self.padding
        local slope = shot and self.proj_slope or self.slope
        local miss = math.max(0,(delta-forward*along):length()-size)
        if miss > pad + along*slope then return end
        local velocity = e:velocity() or forward*0
        if shot then
            if velocity:dot(delta) >= 0 then return end
        elseif size >= self.radius or velocity:length() >= self.max_speed then return end
        local rank = (shot and 0 or 2) + miss/(pad+along*slope+0.001) + along/self.range
        if score and rank >= score then return end
        local hit = physics.trace(eye,pos+offset,{ignore=owner})
        if hit and hit.fraction < 1 and hit.entity ~= e
            and not (shot and hit.entity and hit.entity.monster_type and hit.entity:monster_type() ~= nil) then
            return
        end
        local round = shot and self.round(e) or nil
        if shot and not round then return end
        score = rank
        best = {entity=e, kind=kind, offset=offset, half=half, point=pos+offset, round=round}
    end
    for _,e in ipairs(physics.entities_near(eye,self.range+self.radius)) do consider(e) end
    return best
end

function Tractor:catch(owner, target, t)
    if client_realm() or not target or not owner:exists() or not owner:alive() then return end
    local e = target.entity
    if not e or e == owner or claimed[e] or not e:exists() or e:is_player() then return end
    if target.round then
        if not e:remove() then return end
        target.half = physics.vec3(self.padding,self.padding,self.padding)
    else
        if target.kind == "actor" and not e:emp_stun(true,{fx=false}) then return end
        target.solid = e:is_solid()
        if target.solid and not e:set_solid(false) then
            if target.kind == "actor" then e:emp_stun(false,{fx=false}) end
            return
        end
        e:wake_physics()
        e:set_velocity(target.point*0)
    end
    target.owner, target.time, target.controller = owner, t, self
    claimed[e] = target
    return target
end

function Tractor:hold(h, eye, forward, t)
    if client_realm() or not h or h.controller ~= self then return end
    local e = h.entity
    if claimed[e] ~= h then return end
    if not h.owner:exists() or not h.owner:alive() or
        (not h.round and (not e:exists() or (h.kind == "actor" and not e:alive()))) then
        self:release(h)
        return
    end
    local opts = {ignore=h.round and h.owner or {h.owner,e}}
    local function limit(a,b)
        local hit = physics.trace_box(a,b,h.half*(-1),h.half,opts)
        if hit and hit.fraction < 1 then
            return a+(b-a)*math.max(0,hit.fraction-.01)
        end
        return b
    end
    local goal = limit(eye,eye+forward*self.distance)
    if (goal-eye):dot(forward) < self.padding then return end
    local dt = math.max(0,t-h.time)
    local next_point = h.point+(goal-h.point)*(1-math.exp(-self.response*dt))
    h.point, h.time = limit(h.point,next_point), t
    if not h.round then
        e:set_velocity(forward*0)
        if not e:set_position(h.point-h.offset) then return end
    end
    return h.point
end

function Tractor:release(h, direction)
    if client_realm() or not h or h.controller ~= self or claimed[h.entity] ~= h then return end
    local e = h.entity
    claimed[e] = nil
    local fire = direction and h.owner:exists() and h.owner:alive()
    if h.round then
        if fire then return h.owner:launch(h.round,h.point,direction*self.speed) end
        return
    end
    if not e:exists() then return end
    if h.solid then e:set_solid(true) end
    if h.kind == "actor" then e:emp_stun(false,{fx=false}) end
    e:wake_physics()
    if fire and e:set_velocity(direction*self.speed) then return e end
end

return M
