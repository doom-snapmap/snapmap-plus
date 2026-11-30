-- combat.lua -- Weapon-Agnostic Combat, Melee Arc & Damage Archetype SDK kit.
-- Built over overlap_box, overlap_sphere, sweep_capsule and damage_hit.
-- Usage:
--   local combat = require("combat")
--   combat.damage_hit(target, { amount = 55, archetype = "heavy_melee", attacker = ply, gore = "chainsaw" })
--   local hits = combat.swing(ply, { range = 110, radius = 26, amount = 45, archetype = "melee" })
--   local cone = combat.cone_hits(origin, forward, 160, 45, { ignore = ply })

local M = {}

local DEG2RAD = math.pi / 180.0

-- Stock SnapMap damage archetypes whose aiThreatOverrideDamageDecl (+0x670) and
-- declGoreBehavior (+0x540) drive native demon pain, falter, stagger, weakpoint and gore reactions.
M.archetypes = {
    melee         = "damage/player/coop/loadout/fists",
    heavy_melee   = "damage/player/coop/loadout/fists_berserk",
    shotgun       = "damage/player/coop/loadout/combat_shotgun_mp_base",
    super_shotgun = "damage/player/coop/loadout/super_shotgun_mp_base",
    plasma        = "damage/player/coop/loadout/plasma_rifle_mp_base",
    plasma_stun   = "damage/player/coop/loadout/plasma_rifle_sp_stun",
    rocket        = "damage/player/coop/loadout/rocket_launcher_mp_base",
    gauss         = "damage/player/coop/loadout/gauss_rifle_mp_base",
    chainsaw      = "damage/player/coop/loadout/chainsaw_sp_slash",
    explosive     = "damage/mapobjects/explosive/coop_propane_tank",
    fire          = "damage/player/coop/loadout/flare_rifle_mp_burn",
    bfg           = "damage/player/coop/loadout/bfg_mp_base",
    rifle         = "damage/player/coop/loadout/heavy_assault_rifle_mp_base",
    har           = "damage/player/coop/loadout/heavy_assault_rifle_mp_base",
    chaingun      = "damage/player/coop/loadout/chaingun_mp_base",
    pistol        = "damage/player/coop/loadout/pistol_mp_base",
}

-- Stock gorebehavior decl presets for per-hit gore overrides.
M.gore_presets = {
    none          = "",
    default       = "gorebehavior/default",
    melee         = "gorebehavior/ai/melee_default",
    heavy_melee   = "gorebehavior/fists_berserk",
    shotgun       = "gorebehavior/firearm/12_gauge",
    super_shotgun = "gorebehavior/firearm/12_gauge_mp",
    plasma        = "gorebehavior/mp/firearm/plasma_rifle",
    rocket        = "gorebehavior/firearm/rocket_launcher",
    gauss         = "gorebehavior/firearm/gauss_cannon",
    chainsaw      = "gorebehavior/firearm/chainsaw",
    explosive     = "gorebehavior/mapobjects/explosive/sp_barrel",
    bfg           = "gorebehavior/firearm/bfg",
}

local function vx(v) return v.x or v[1] or 0 end
local function vy(v) return v.y or v[2] or 0 end
local function vz(v) return v.z or v[3] or 0 end

local function normalize_vec(v)
    local x, y, z = vx(v), vy(v), vz(v)
    local len = math.sqrt(x * x + y * y + z * z)
    if len <= 1e-6 then return nil end
    return { x = x / len, y = y / len, z = z / len }, len
end

local function forward_from_entity(ent)
    if not ent then return { x = 1, y = 0, z = 0 } end
    if ent.view_angles then
        local ok, ang = pcall(function() return ent:view_angles() end)
        if ok and type(ang) == "table" then
            local p = (ang.pitch or ang[1] or 0) * DEG2RAD
            local y = (ang.yaw or ang[2] or 0) * DEG2RAD
            local cp = math.cos(p)
            return { x = cp * math.cos(y), y = cp * math.sin(y), z = -math.sin(p) }
        end
    end
    if ent.forward then
        local ok, fwd = pcall(function() return ent:forward() end)
        if ok and type(fwd) == "table" then
            local n = normalize_vec(fwd)
            if n then return n end
        end
    end
    return { x = 1, y = 0, z = 0 }
end

local function build_ignore_list(attacker, extra)
    local list = {}
    if attacker ~= nil then list[#list + 1] = attacker end
    if type(extra) == "table" then
        for i = 1, #extra do list[#list + 1] = extra[i] end
    elseif extra ~= nil then
        list[#list + 1] = extra
    end
    if #list == 0 then return nil end
    if #list == 1 then return list[1] end
    return list
end

-- Resolves an archetype preset name (case-insensitive) to a stock idDeclDamage path,
-- or returns an explicit decl path / GameName untouched.
function M.resolve_archetype(name)
    if name == nil then return M.archetypes.melee end
    if type(name) == "string" then
        local mapped = M.archetypes[name:lower()]
        if mapped then return mapped end
    end
    return name
end

-- Resolves a gore preset name (case-insensitive) to a stock idDeclGoreBehavior path,
-- or returns false for "none"/false and passes explicit decl names through.
function M.resolve_gore(name)
    if name == false then return false end
    if type(name) == "string" then
        local mapped = M.gore_presets[name:lower()]
        if mapped ~= nil then
            if mapped == "" then return false end
            return mapped
        end
    end
    return name
end

-- Applies a weapon-agnostic hit mapped to a stock damage archetype with optional
-- amount, gore, impulse, falter, dir, point, attacker and inflictor.
function M.damage_hit(target, opts)
    assert(target ~= nil, "combat.damage_hit needs a target entity")
    assert(type(opts) == "table", "combat.damage_hit needs an options table")
    local call_opts = {}
    for k, v in pairs(opts) do call_opts[k] = v end
    if call_opts.archetype ~= nil then
        call_opts.archetype = M.resolve_archetype(call_opts.archetype)
    elseif call_opts.damage == nil then
        call_opts.archetype = M.archetypes.melee
    end
    if call_opts.gore ~= nil then
        call_opts.gore = M.resolve_gore(call_opts.gore)
    end
    return damage_hit(target, call_opts)
end

-- Finds entities within a forward cone synchronously via overlap_sphere.
-- Returns an array of { entity = Entity, distance = number, dot = number, point = Vec3 } nearest first.
function M.cone_hits(origin, forward, range, half_angle_deg, opts)
    assert(origin ~= nil, "combat.cone_hits needs an origin position or entity")
    assert(type(forward) == "table", "combat.cone_hits needs a forward direction")
    assert(type(range) == "number" and range >= 0, "combat.cone_hits needs a non-negative range")
    assert(type(half_angle_deg) == "number" and half_angle_deg >= 0, "combat.cone_hits needs a non-negative half_angle_deg")
    opts = opts or {}

    local fwd = assert(normalize_vec(forward), "combat.cone_hits needs a non-zero forward direction")
    local orig = origin
    if type(origin) ~= "table" and origin.position then
        orig = origin:position()
        if not orig then return {} end
    end
    local ox, oy, oz = vx(orig), vy(orig), vz(orig)
    local cos_min = math.cos(math.min(180, half_angle_deg) * DEG2RAD)

    local query_opts = {
        content_mask = opts.content_mask,
        ignore       = opts.ignore,
        max_results  = opts.max_results,
    }
    local candidates = overlap_sphere(orig, range, query_opts)
    local out = {}
    for i = 1, #candidates do
        local ent = candidates[i]
        local pos = ent and ent:position()
        if pos then
            local dx = vx(pos) - ox
            local dy = vy(pos) - oy
            local dz = vz(pos) - oz
            local dist = math.sqrt(dx * dx + dy * dy + dz * dz)
            local dot = 1.0
            if dist > 1e-6 then
                dot = (dx * fwd.x + dy * fwd.y + dz * fwd.z) / dist
            end
            if dot >= cos_min - 1e-6 then
                local blocked = false
                if opts.los then
                    local tr = trace(orig, pos, 0, opts.los_ignore or (type(opts.ignore) ~= "table" and opts.ignore or nil))
                    if tr and tr.entity ~= ent and tr.fraction and tr.fraction < 0.98 then
                        blocked = true
                    end
                end
                if not blocked then
                    out[#out + 1] = {
                        entity   = ent,
                        distance = dist,
                        dot      = dot,
                        point    = pos,
                    }
                end
            end
        end
    end
    return out
end

-- Executes a synchronous melee swing / weapon slash and applies mapped damage to every hit entity.
-- opts:
--   start_pos, end_pos (optional vec3: explicit capsule sweep endpoints)
--   range (number, default 96), radius (number, default 24), height (number, default 48)
--   half_angle (optional number in degrees: if set without start_pos/end_pos, uses cone_hits)
--   dir (optional vec3 forward direction; defaults to attacker view/facing)
--   amount (number, default 35), archetype (string, default "melee"), gore, impulse, falter, force_gib, scale
--   ignore (entity|entity[]), content_mask, max_results, hit_set (table for multi-frame swing dedup)
--   predicate (fn(entity, hit) -> bool), on_hit (fn(hit, landed))
-- Returns array of { entity, landed, fraction, distance, point }.
function M.swing(attacker, opts)
    opts = opts or {}
    local radius = tonumber(opts.radius) or 24
    local range = tonumber(opts.range) or 96
    local height = tonumber(opts.height) or 48
    local fwd = opts.dir and normalize_vec(opts.dir) or forward_from_entity(attacker)
    local ignore = build_ignore_list(attacker, opts.ignore)
    local query_opts = {
        content_mask = opts.content_mask,
        ignore       = ignore,
        max_results  = opts.max_results,
    }

    local raw_hits
    if opts.start_pos and opts.end_pos then
        raw_hits = sweep_capsule(opts.start_pos, opts.end_pos, radius, query_opts)
    elseif opts.half_angle ~= nil then
        local base = opts.origin or (attacker and attacker:position())
        if not base then return {} end
        local origin = { x = vx(base), y = vy(base), z = vz(base) + (opts.origin and 0 or height) }
        raw_hits = M.cone_hits(origin, fwd, range, tonumber(opts.half_angle), {
            content_mask = opts.content_mask,
            ignore       = ignore,
            max_results  = opts.max_results,
            los          = opts.los,
            los_ignore   = attacker,
        })
    else
        local base = opts.origin or (attacker and attacker:position())
        if not base then return {} end
        local ox, oy, oz = vx(base), vy(base), vz(base) + (opts.origin and 0 or height)
        local start_off = tonumber(opts.start_offset) or 12
        local start_pos = {
            x = ox + fwd.x * start_off,
            y = oy + fwd.y * start_off,
            z = oz + fwd.z * start_off,
        }
        local end_pos = {
            x = ox + fwd.x * range,
            y = oy + fwd.y * range,
            z = oz + fwd.z * range,
        }
        raw_hits = sweep_capsule(start_pos, end_pos, radius, query_opts)
    end

    local hit_set = opts.hit_set
    local results = {}
    for i = 1, #raw_hits do
        local h = raw_hits[i]
        local ent = h.entity
        if ent and (not hit_set or not hit_set[ent]) then
            if type(opts.predicate) ~= "function" or opts.predicate(ent, h) then
                if hit_set then hit_set[ent] = true end
                local landed = M.damage_hit(ent, {
                    amount    = opts.amount,
                    archetype = opts.archetype or "melee",
                    damage    = opts.damage,
                    attacker  = attacker,
                    inflictor = opts.inflictor or attacker,
                    dir       = fwd,
                    point     = h.point,
                    gore      = opts.gore,
                    impulse   = opts.impulse,
                    falter    = opts.falter,
                    force_gib = opts.force_gib,
                    scale     = opts.scale,
                })
                local rec = {
                    entity   = ent,
                    landed   = landed,
                    fraction = h.fraction or 0,
                    distance = h.distance or 0,
                    point    = h.point,
                }
                results[#results + 1] = rec
                if type(opts.on_hit) == "function" then
                    opts.on_hit(rec, landed)
                end
            end
        end
    end
    return results
end

return M
