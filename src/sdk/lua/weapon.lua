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

local function matches_def(actual, wanted)
    local a = decl_text(actual)
    local w = decl_text(wanted)
    if not a or not w or w == "" then return false end
    if a == w then return true end
    local n = #w
    if #a > n and a:sub(#a - n) == "/" .. w then return true end
    return false
end

local function is_client_realm()
    if type(is_client) == "function" then return is_client() == true end
    if type(net) == "table" and type(net.is_client) == "function" then
        return net.is_client() == true
    end
    return false
end

local function resolve_hud_player()
    if type(player) == "table" and type(player.local_player) == "function" then
        local lp = player.local_player()
        if lp then return lp end
        if is_client_realm() then return nil end
    end
    local ps = (type(player) == "table" and type(player.all) == "function") and player.all() or nil
    if not ps or #ps == 0 then return nil end
    if type(net) == "table" and type(net.local_peer) == "function" and type(net.player_peer) == "function" then
        local lp_idx = net.local_peer()
        if lp_idx ~= nil then
            for i = 1, #ps do
                local ok, peer = pcall(net.player_peer, ps[i])
                if ok and peer ~= nil and peer == lp_idx then return ps[i] end
            end
        end
        if is_client_realm() then return nil end
    end
    if is_client_realm() then return nil end
    return ps[1]
end

local function get_combat_kit()
    local ok, kit = pcall(require, "combat")
    if ok and type(kit) == "table" then return kit end
    return nil
end

local function set_stock_reticle_hidden(hide)
    if type(ui) == "table" and type(ui.hide_widget) == "function" then
        ui.hide_widget("reticle", hide == true)
        return true
    end
    return false
end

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

    if cfg.material and cfg.material ~= "" and type(h.image_rot) == "function" then
        local sz = tonumber(cfg.size) or 32
        local ang = tonumber(cfg.angle_deg) or 0
        h.image_rot(cx - sz * 0.5, cy - sz * 0.5, sz, sz, ang, cfg.material, color)
    end
    if len > 0 and type(h.line) == "function" then
        h.line(cx - gap - len, cy, cx - gap, cy, thick, color)
        h.line(cx + gap, cy, cx + gap + len, cy, thick, color)
        h.line(cx, cy - gap - len, cx, cy - gap, thick, color)
        h.line(cx, cy + gap, cx, cy + gap + len, thick, color)
    end
    local dot_r = tonumber(cfg.dot_radius) or 0
    if dot_r > 0 and type(h.circle) == "function" then
        h.circle(cx, cy, dot_r, { color = color, filled = true, thickness = 1, segments = 16 })
    end
    local ring_r = tonumber(cfg.ring_radius) or 0
    if ring_r > 0 and type(h.circle) == "function" then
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
    if arc_r > 0 and arc_val > 0.001 and type(h.arc) == "function" then
        local start_a = tonumber(cfg.arc_start_deg) or -90
        local end_a = start_a + 360.0 * clamp01(arc_val)
        local arc_col = cfg.arc_color or (ctx.overheated and { 1, 0.25, 0.2, 0.95 } or { 0.35, 0.85, 1.0, 0.95 })
        h.arc(cx, cy, arc_r, start_a, end_a,
            { thickness = tonumber(cfg.arc_thickness) or 3, color = arc_col, segments = tonumber(cfg.arc_segments) or 24 })
    end

    if cfg.show_mod_label ~= false and ctx.mod and ctx.mod.name and type(h.text) == "function" then
        local label = tostring(ctx.mod.label or ctx.mod.name)
        local scale = tonumber(cfg.label_scale) or 0.9
        local ly = cy + math.max(arc_r, gap + len) + 10
        local lx = cx - (#label * 4 * scale)
        if type(ui.measure_text) == "function" then
            local tw = ui.measure_text(label, { scale = scale, proportional = false })
            if tw then lx = cx - tw * 0.5 end
        end
        h.text(lx, ly, label, { color = cfg.label_color or color, scale = scale, proportional = false })
    end
end

-- Weapon-agnostic damage helper delegating to K3 combat.damage_hit.
function M.damage_hit(target, opts)
    local kit = get_combat_kit()
    if kit and type(kit.damage_hit) == "function" then
        return kit.damage_hit(target, opts)
    end
    if target and type(target.damage_hit) == "function" then
        return target:damage_hit(opts)
    end
    return false
end

function M.register(def_name, spec)
    assert(type(def_name) == "string" and def_name ~= "", "weapon.register needs a weapon decl name")
    assert(type(spec) == "table", "weapon.register needs a spec table")

    local key = "swep:" .. def_name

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
    local hid_stock_reticle = false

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
            k = resolve_hud_player() or fallback_player_key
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
        if matches_def(actual, def_name) then return true end
        if mods then
            for i = 1, #mods do
                if mods[i].decl and matches_def(actual, mods[i].decl) then
                    return true
                end
            end
        end
        return false
    end

    local function sync_stock_reticle(is_equipped)
        if not want_hide_stock then return end
        if is_equipped and not hid_stock_reticle then
            if set_stock_reticle_hidden(true) then
                hid_stock_reticle = true
            end
        elseif not is_equipped and hid_stock_reticle then
            set_stock_reticle_hidden(false)
            hid_stock_reticle = false
        end
    end

    local function apply_submeshes(ply, map)
        if not ply or type(map) ~= "table" or type(ply.weapon_set_submesh) ~= "function" then return end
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
            local t = (type(now) == "function") and now() or 0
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
        if not s or type(now) ~= "function" then return end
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
            local t = (type(now) == "function") and now() or 0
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
        local mod = current_mod(s)
        local cd = tonumber((mod and mod.cooldown) or base_cooldown) or 0
        if cd <= 0 or type(now) ~= "function" then return 1.0 end
        return clamp01((now() - s.last_primary) / cd)
    end

    function handle:set_mod(ply, target)
        if not mods or #mods == 0 then return false end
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
        if ply and new_mod.decl and new_mod.decl ~= "" and type(ply.swap_weapon_variant) == "function" then
            local cur = type(ply.active_weapon) == "function" and ply:active_weapon() or nil
            if not matches_def(cur, new_mod.decl) then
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
            if action and action ~= false and type(ply.hands_play_action) == "function" then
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
        if not mods or #mods == 0 then return nil end
        local s = state_of(ply)
        local nxt = ((s.active_mod_idx or 0) % #mods) + 1
        handle:set_mod(ply, nxt)
        return current_mod(s)
    end

    function handle:damage_hit(ply, target, opts)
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
        if merged.dir == nil and ply and type(ply.weapon_muzzle_pos) == "function" then
            local _, fwd = ply:weapon_muzzle_pos()
            if fwd then merged.dir = fwd end
        end
        return M.damage_hit(target, merged)
    end

    function handle:hitscan(ply, opts)
        opts = opts or {}
        if not ply or type(physics.trace) ~= "function" then return nil end
        local origin, fwd = nil, nil
        if type(ply.weapon_muzzle_pos) == "function" then
            origin, fwd = ply:weapon_muzzle_pos(opts.slot)
        end
        if not origin or not fwd then return nil end
        local range = tonumber(opts.range) or 4096
        local to = {
            x = (origin.x or origin[1] or 0) + (fwd.x or fwd[1] or 1) * range,
            y = (origin.y or origin[2] or 0) + (fwd.y or fwd[2] or 0) * range,
            z = (origin.z or origin[3] or 0) + (fwd.z or fwd[3] or 0) * range,
        }
        local tr = physics.trace(origin, to, { radius = opts.radius or 0, ignore = opts.ignore or ply })
        if tr and tr.entity then
            local hit_opts = {}
            for k, v in pairs(opts) do hit_opts[k] = v end
            hit_opts.dir = hit_opts.dir or fwd
            hit_opts.point = hit_opts.point or tr.position or tr.point or tr.end_pos
            tr.landed = handle:damage_hit(ply, tr.entity, hit_opts)
        end
        tr = tr or {}
        tr.origin = origin
        tr.forward = fwd
        return tr
    end

    local client_only = is_client_realm()

    -- Hooks: deploy & holster (server-only hooks; skipped in co-op client realm)
    local need_deploy = (not client_only) and ((spec.on_deploy ~= nil) or (mods ~= nil) or want_hide_stock)
    if need_deploy then
        on.weapon_deploy(key, function(ply, name)
            local s = state_of(ply)
            local is_hud_ply = (ply ~= nil and ply == resolve_hud_player())
            if matches_weapon(name) then
                local was_equipped = s.equipped_state
                s.equipped_state = true
                if is_hud_ply then
                    sync_stock_reticle(true)
                end
                -- Sync active mod index if a specific variant decl was deployed directly.
                if mods then
                    for i = 1, #mods do
                        if mods[i].decl and matches_def(name, mods[i].decl) then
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
                if ply ~= nil and ply == resolve_hud_player() then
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
            local t = (type(now) == "function") and now() or 0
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
                    local t = (type(now) == "function") and now() or 0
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
                local t = (type(now) == "function") and now() or 0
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

    -- HUD paint: custom reticle, stock reticle hide/restore sync, and spec.draw_hud
    local need_hud = (spec.draw_hud ~= nil) or has_any_reticle or want_hide_stock
    if need_hud then
        on.hud_paint(key .. ":hud", function(hud)
            local ply = resolve_hud_player()
            if not ply then
                sync_stock_reticle(false)
                return
            end
            local s = state_of(ply)
            local active = ply:active_weapon()
            local is_eq = matches_weapon(active)
            s.equipped_state = is_eq
            sync_stock_reticle(is_eq)
            if not is_eq then return end

            tick_meters_from_clock(s, false)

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
        for _, s in pairs(pstate) do
            s.equipped_state = false
        end
        sync_stock_reticle(false)
        if not client_only then
            on.unhook("weapon_deploy", key)
            on.unhook("before_weapon_holster", key)
            on.unhook("weapon_fire", key)
            on.unhook("before_player_input", key .. ":alt")
        end
        on.unhook("hud_paint", key .. ":hud")
    end

    return handle
end

return M
