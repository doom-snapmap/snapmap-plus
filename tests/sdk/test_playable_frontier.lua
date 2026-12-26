-- test_playable_frontier.lua -- Offline engine-parity & 2-peer Host/Client co-op
-- unit tests for require("playable") and require("frontier").
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local root = here .. "/../.."
local dir = os.getenv("SNAPMAP_SDK_LUA") or (root .. "/src/sdk/lua")
package.path = here .. "/?.lua;" .. dir .. "/?.lua;" .. package.path

physics = require("sdk_physics")

local sim_time = 10.0
local realm_is_client = false
local local_viewer = nil
local next_sid = 100
local world_entities = {}
local spawned_log = {}
local fired_pins = {}
local played_events = {}
local sent_rpc = {}
local sent_codex = {}
local cursor_state = { x = 0, y = 0, on = false }
local keys_down = {}
local trace_fraction = 1.0
local env_state = { global = nil, areas = {}, reverb = {} }
local saved_store = {}
local string_table = {
    ["#str_sentinel_chronicler_speaker"] = "Sentinel Chronicler",
    ["#str_sentinel_audiolog_01"] = "He stood at the gates of Argent D'Nur.",
    ["#str_kiosk_title"] = "Sentinel Armory",
    ["#str_kiosk_upgrade"] = "Blessing of Steel",
}
local active_language = "english"

function now() return sim_time end
function clock() return sim_time end
function platform() return { language = active_language } end
function text(k) return string_table[k] or k end
function native(s) return "native:" .. tostring(s) end

local companion_decls = {
    entityDef = {
        ["mods/zjpq12lo/ai/demon/marauder"] = true,
        ["mods/zjpq12lo/ai/superheavy/marauder_wolf"] = true,
        ["mods/zjpq12lo/ai/superheavy/marauder/shield_large_b"] = true,
        ["mods/zjpq12lo/projectile_ent/ai/marauder/axe"] = true,
        ["mods/pmr8f7s2/playable/marauder_rune_demon"] = true,
    },
    sound = {
        ["mods/zjpq12lo/play_marauder_eyes_flare_zjpq12lo"] = true,
        ["mods/zjpq12lo/play_marauder_vox_pain_zjpq12lo"] = true,
        ["mods/zjpq12lo/play_marauder_whoosh_dodge_zjpq12lo"] = true,
    },
    fx = {},
}
local dynamic_decls = {}

decl = setmetatable({
    list = function(dtype)
        local out = {}
        for k in pairs(companion_decls[dtype] or {}) do out[#out + 1] = k end
        table.sort(out)
        return out
    end,
}, {
    __call = function(_, dtype, name)
        if dynamic_decls[dtype .. "|" .. tostring(name)] then
            return { name = function() return tostring(name) end }
        end
        if companion_decls[dtype] and companion_decls[dtype][name] then
            return { name = function() return name end }
        end
        local stripped = tostring(name):gsub("^native:", "")
        if stripped:find("^projectile/") or stripped:find("^ai/demon/") or stripped:find("^prop/")
           or stripped:find("^player/") or stripped:find("_demon$") then
            return { name = function() return stripped end }
        end
        return nil
    end,
})

-- Hook registry supporting both Server and Client realms cleanly
local hooks = { server = {}, client = {} }
local net_var_watchers = { server = {}, client = {} }
local net_channels = { server = {}, client = {} }

local function cur_hooks() return realm_is_client and hooks.client or hooks.server end
local function cur_watchers() return realm_is_client and net_var_watchers.client or net_var_watchers.server end
local function cur_channels() return realm_is_client and net_channels.client or net_channels.server end

on = {
    unhook = function(kind, key)
        local tbl = cur_hooks()[kind]
        if tbl and key then tbl[key] = nil end
    end,
    net_var = function(ent, key, fn)
        local w = cur_watchers()
        w[#w + 1] = { ent = ent, key = key, fn = fn, active = true }
        local entry = w[#w]
        return { remove = function() entry.active = false end }
    end,
    map_end = function(fn)
        local tbl = cur_hooks().map_end or {}
        cur_hooks().map_end = tbl
        tbl[#tbl + 1] = fn
    end,
    node_input = function(def_id, pin, fn)
        local tbl = cur_hooks().node_input or {}
        cur_hooks().node_input = tbl
        tbl[def_id .. ":" .. pin] = fn
    end,
}

for _, kind in ipairs({
    "tick", "camera", "hud_paint", "hud_collect", "hud_event",
    "before_player_input", "before_damage", "weapon_fire",
    "before_weapon_alt_fire", "before_melee", "before_throw_item",
    "before_player_equipment", "before_weapon_holster",
    "before_loot_drop", "player_use", "touch", "peer_leave",
    "peer_join", "kill", "player_spawn", "spawn",
    "entity_created", "entity_removed",
}) do
    on[kind] = function(key_or_fn, maybe_fn)
        local tbl = cur_hooks()[kind] or {}
        cur_hooks()[kind] = tbl
        if type(key_or_fn) == "function" then
            tbl[#tbl + 1] = key_or_fn
        else
            tbl[tostring(key_or_fn)] = maybe_fn
        end
    end
end

local function fire_hook(realm_name, kind, ...)
    local prev = realm_is_client
    realm_is_client = (realm_name == "client")
    local tbl = cur_hooks()[kind]
    local verdict = nil
    if tbl then
        local keys = {}
        for k in pairs(tbl) do keys[#keys + 1] = k end
        for _, k in ipairs(keys) do
            local fn = tbl[k]
            if type(fn) == "function" then
                local r = fn(...)
                if r ~= nil then verdict = r end
            end
        end
    end
    realm_is_client = prev
    return verdict
end

local function make_entity(def_name, opts)
    opts = opts or {}
    next_sid = next_sid + 1
    local e = {
        _is_entity = true,
        _sid = opts.sid or next_sid,
        _def = def_name,
        _alive = true,
        _exists = true,
        _is_player = opts.is_player == true,
        _is_demon_player = opts.is_demon_player == true,
        _demon_owner = opts.demon_owner,
        _demon_entity = nil,
        _slot = opts.slot,
        _pos = physics.vec3(opts.x or 0, opts.y or 0, opts.z or 0),
        _vel = physics.vec3(0, 0, 0),
        _set_pos_calls = 0,
        _yaw = opts.yaw or 0,
        _angles = { pitch = opts.pitch or 0, yaw = opts.yaw or 0, roll = 0 },
        _hp = opts.hp or 100,
        _max_hp = opts.max_hp or 100,
        _armor = opts.armor or 0,
        _max_armor = opts.max_armor or 100,
        _skin = opts.skin or "default_praetor",
        _opacity = 1.0,
        _fp_hands = true,
        _fp_hands_opts = nil,
        _weapon = opts.weapon or "weapon/player/double_barrel",
        _mag = opts.mag or { 2, 2, 28 },
        _ammo = opts.ammo or 28,
        _invuln = false,
        _move_type = "normal",
        _speed_scale = 1.0,
        _grav_vec = physics.vec3(0, 0, -1066),
        _grav_scale = 1.0,
        _team = opts.team or (opts.is_player and "TEAM_ONE" or "TEAM_TWO"),
        _solid = true,
        _reclaimed = false,
        _released = false,
        _anim_states = {},
        _forced_anims = {},
        _play_anim_calls = 0,
        _net_vars = {},
        _props = opts.sh_props or {},
        _bound_to = nil,
        _impulses = {},
        _torso_anims = {},
        _root_motion = { power = 0, enabled = false },
        _demon_cam_dist = 0,
    }
    function e:exists() return self._exists end
    function e:alive() return self._exists and self._alive end
    function e:spawn_id() return self._sid end
    function e:slot() return self._slot end
    function e:is_player() return self._is_player end
    function e:is_demon_player() return self._is_demon_player == true end
    function e:demon_owner() return self._demon_owner end
    function e:demon_entity() return (self._demon_entity and self._demon_entity:exists()) and self._demon_entity or nil end
    function e:definition() return self._def end
    function e:decl() return self._def end
    function e:position() return physics.vec3(self._pos.x, self._pos.y, self._pos.z) end
    function e:velocity() return physics.vec3(self._vel.x, self._vel.y, self._vel.z) end
    function e:set_velocity(v)
        self._vel = physics.vec3(v.x or v[1] or 0, v.y or v[2] or 0, v.z or v[3] or 0)
        return true
    end
    function e:eye_position()
        if type(self.is_player) == "function" and self:is_player() then
            error('"eye_position" is a demon call; this is an idPlayer.')
        end
        return physics.vec3(self._pos.x, self._pos.y, self._pos.z + 74)
    end
    function e:set_position(p)
        self._set_pos_calls = self._set_pos_calls + 1
        self._pos = physics.vec3(p.x or p[1], p.y or p[2], p.z or p[3])
        return true
    end
    function e:yaw() return self._yaw end
    function e:set_yaw(y) self._yaw = y; return true end
    function e:view_angles() return { pitch = self._angles.pitch, yaw = self._angles.yaw, roll = self._angles.roll } end
    function e:set_view_angles(p, y, r) self._angles = { pitch = p or 0, yaw = y or 0, roll = r or 0 }; self._yaw = y or 0; return true end
    function e:distance(other)
        local op = type(other.position) == "function" and other:position() or other
        return (self._pos - physics.vec3(op.x or op[1], op.y or op[2], op.z or op[3])):length()
    end
    function e:health() return self._hp end
    function e:max_health() return self._max_hp end
    function e:set_health(v) self._hp = v; return true end
    function e:set_max_health(v) self._max_hp = v; return true end
    function e:armor() return self._armor end
    function e:max_armor() return self._max_armor end
    function e:set_armor(v) self._armor = v; return true end
    function e:set_max_armor(v) self._max_armor = v; return true end
    function e:skin() return self._skin end
    function e:set_skin(s) self._skin = s; return true end
    function e:reset_skin() self._skin = "default_praetor"; return true end
    function e:opacity() return self._opacity end
    function e:set_opacity(o) self._opacity = o; return true end
    function e:set_fp_hands(vis, o) self._fp_hands = vis; self._fp_hands_opts = o; return true end
    function e:active_weapon() return self._weapon end
    function e:select_weapon(w) self._weapon = w; return true end
    function e:weapon_magazine() return self._mag[1], self._mag[2], self._mag[3] end
    function e:weapon_ammo() return self._ammo end
    function e:is_invulnerable() return self._invuln end
    function e:set_invulnerable(v) self._invuln = v; return true end
    function e:move_type() return self._move_type end
    function e:set_move_type(m) self._move_type = m; return true end
    function e:speed_scale() return self._speed_scale end
    function e:set_speed_scale(s) self._speed_scale = s; return true end
    function e:get(field)
        if field == "speedScalar" then return self._speed_scale end
        if field == "playerHealth.components[1].cur" then return self._hp end
        if field == "playerHealth.components[1].max" then return self._max_hp end
        if field == "playerHealth.components[2].cur" then return self._armor end
        if field == "playerHealth.components[2].max" then return self._max_armor end
        return nil
    end
    function e:set(field, val)
        if field == "speedScalar" then self._speed_scale = val; return true end
        if field == "playerHealth.components[1].cur" then self._hp = val; return true end
        if field == "playerHealth.components[1].max" then self._max_hp = val; return true end
        if field == "playerHealth.components[2].cur" then self._armor = val; return true end
        if field == "playerHealth.components[2].max" then self._max_armor = val; return true end
        return false
    end
    function e:gravity() return self._grav_vec, self._grav_scale end
    function e:set_gravity(g)
        if type(g) == "number" then self._grav_scale = g else self._grav_vec = g end
        return true
    end
    function e:clear_body_yaw() self._body_yaw_cleared = true; return true end
    function e:stop_third_person_anim() self._tp_stopped = true; return true end
    function e:release_camera() self._cam_released = true; return true end
    function e:team() return self._team end
    function e:set_team(t) self._team = t; return true end
    function e:set_solid(s) self._solid = s; return true end
    function e:reclaim(flag) self._reclaimed = (flag ~= false); return true end
    function e:release() self._released = true; self._reclaimed = false; return true end
    function e:stop() self._stopped = true; return true end
    function e:set_enemy(foe) self._enemy = foe; return true end
    function e:move_to(dest) self._move_goal = dest; return true end
    function e:animation_state(node) self._anim_states[#self._anim_states + 1] = node; return true end
    function e:force_animation(node) self._forced_anims[#self._forced_anims + 1] = node; return true end
    function e:play_animation() self._play_anim_calls = self._play_anim_calls + 1; error("play_animation forbidden on co-op puppet") end
    function e:bind_to_tag(parent, tag) self._bound_to = { parent = parent, tag = tag }; return true end
    function e:bind_to_joint(parent, joint) self._bound_to = { parent = parent, joint = joint }; return true end
    function e:bind(parent, oriented) self._bound_to = { parent = parent, oriented = oriented ~= false }; return true end
    function e:unbind() self._bound_to = nil; return true end
    function e:set_demon_camera(dist) self._demon_cam_dist = dist; return true end
    function e:set_root_motion(pwr) self._root_motion = { power = pwr, enabled = (tonumber(pwr) or 0) > 0 }; return true end
    function e:play_torso_anim(alias, topts)
        self._torso_anims[#self._torso_anims + 1] = { alias = alias, opts = topts }
        return true
    end
    function e:become_demon(def_name, bopts)
        assert(self._is_player, "become_demon requires an idPlayer")
        bopts = bopts or {}
        local dhp = tonumber(bopts.health) or 600
        local d = make_entity(tostring(def_name), {
            is_player = false,
            is_demon_player = true,
            demon_owner = self,
            x = self._pos.x, y = self._pos.y, z = self._pos.z,
            yaw = self._yaw, pitch = self._angles.pitch,
            hp = dhp, max_hp = dhp,
            team = self._team,
        })
        d._demon_cam_dist = tonumber(bopts.camera_distance) or 165
        self._demon_entity = d
        return d
    end
    function e:revert_demon()
        local d = self._demon_entity
        if not d or not d._exists then return false end
        self._pos = physics.vec3(d._pos.x, d._pos.y, d._pos.z)
        self._yaw = d._yaw
        self._angles = { pitch = d._angles.pitch, yaw = d._angles.yaw, roll = 0 }
        d._exists = false
        d._alive = false
        self._demon_entity = nil
        return true
    end
    function e:add_impulse(imp) self._impulses[#self._impulses + 1] = imp; return true end
    function e:damage(amt) self._hp = self._hp - (tonumber(amt) or 0); if self._hp <= 0 then self._alive = false end; return true end
    function e:sh_props() return self._props end
    function e:node_props() return self._props end
    function e:fire_output(pin, activator)
        fired_pins[#fired_pins + 1] = { ent = self, pin = pin, activator = activator }
        return true
    end
    function e:remove()
        fire_hook("server", "entity_removed", self)
        self._exists = false
        self._alive = false
        return true
    end
    function e:net_var(k) return self._net_vars[k] end
    function e:set_net_var(k, v)
        assert(not realm_is_client, "client must never call set_net_var")
        self._net_vars[k] = v
        local prev = realm_is_client
        realm_is_client = true
        for _, w in ipairs(net_var_watchers.client) do
            if w.active and w.ent == self and w.key == k then
                w.fn(self, v, k)
            end
        end
        realm_is_client = prev
        return true
    end
    world_entities[#world_entities + 1] = e
    fire_hook("server", "entity_created", e)
    return e
end

local host_marine = make_entity("player/marine", {
    is_player = true, slot = 0, x = 0, y = 0, z = 0,
    hp = 150, max_hp = 150, armor = 50, max_armor = 100,
})
local peer1_marine = make_entity("player/marine", {
    is_player = true, slot = 1, x = 200, y = 100, z = 0, yaw = 90,
    hp = 135, max_hp = 150, armor = 80, max_armor = 100,
    skin = "sentinel_praetor", weapon = "weapon/player/double_barrel", mag = { 2, 2, 28 }, ammo = 28,
})
local target_imp = make_entity("ai/demon/imp_coop", {
    is_player = false, x = 200, y = 210, z = 0, hp = 250, max_hp = 250, team = "TEAM_TWO",
})

local_viewer = host_marine

player = {
    local_player = function() return local_viewer end,
    all = function()
        local out = {}
        for _, e in ipairs(world_entities) do
            if e._exists and e._is_player then out[#out + 1] = e end
        end
        return out
    end,
}

local entity_all_calls = 0
entity = {
    spawn = function(def_name, pos, yaw)
        local spawned = make_entity(tostring(def_name), {
            x = pos and (pos.x or pos[1]) or 0,
            y = pos and (pos.y or pos[2]) or 0,
            z = pos and (pos.z or pos[3]) or 0,
            yaw = tonumber(yaw) or 0,
            hp = 300, max_hp = 300,
        })
        spawned_log[#spawned_log + 1] = spawned
        return spawned
    end,
    all = function()
        entity_all_calls = entity_all_calls + 1
        local out = {}
        for _, e in ipairs(world_entities) do
            if e._exists then out[#out + 1] = e end
        end
        return out
    end,
    damage = function(target, opts)
        local amt = type(opts) == "table" and (opts.amount or 0) or tonumber(opts) or 0
        return target:damage(amt)
    end,
}

physics.trace = function(a, b)
    local hit_pos = a + (b - a) * trace_fraction
    return { fraction = trace_fraction, pos = hit_pos, hit = trace_fraction < 1.0 }
end
physics.overlap_sphere = function(origin, radius)
    local out = {}
    for _, e in ipairs(world_entities) do
        if e._exists and (e:position() - origin):length() <= radius then
            out[#out + 1] = e
        end
    end
    return out
end
physics.sweep_capsule = function() return {} end

ui = {
    screen_size = function() return 1920, 1080 end,
    hud_state = function()
        return {
            time_ms = math.floor(sim_time * 1000),
            active_hud = { theme = "default", theme_salt = "" },
            vitals = { health = 100, max_health = 100, armor = 50, max_armor = 100 },
            stock_weapon = { uses_ammo = true, slots = {}, wheel = { wedges = {} } },
            abilities = {},
        }
    end,
    hud_material = function(m) return m end,
    set_native_reticle = function() return true end,
    set_native_hud = function() return true end,
    set_native_weapon_hud = function() return true end,
    hide_widget = function() return true end,
    set_stock_mask = function() return true end,
    set_cursor = function(on_flag) cursor_state.on = (on_flag == true); return true end,
    cursor = function() return cursor_state.x, cursor_state.y, cursor_state.on end,
    key_down = function(k) return keys_down[k] == true end,
    world_to_screen = function() return 640, 360, true end,
}

audio = {
    post_event = function(ev) played_events[#played_events + 1] = ev; return #played_events end,
    stop_playing = function() return true end,
    play_wav = function(w) played_events[#played_events + 1] = w; return #played_events end,
    stop_voice = function() return true end,
    set_area_environment = function(area, bus) env_state.reverb[area] = bus; return true end,
}

render = {
    play_effect = function(fx_name) played_events[#played_events + 1] = "fx:" .. tostring(fx_name); return 1 end,
    set_environment = function(name) env_state.global = name; return true end,
    clear_environment = function() env_state.global = nil; return true end,
    environment_area = function(name, mins, maxs)
        local rec = { name = name, mins = mins, maxs = maxs, removed = false }
        function rec:remove() self.removed = true end
        env_state.areas[#env_state.areas + 1] = rec
        return rec
    end,
}

store = {
    player = {
        set = function(_, k, v) saved_store[k] = v; return true end,
        get = function(_, k) return saved_store[k] end,
    },
}

local replicated_vars = {}
net = {
    is_client = function() return realm_is_client end,
    is_host = function() return not realm_is_client end,
    is_multiplayer = function() return true end,
    peer = function(idx)
        if idx == 1 then
            return { index = function() return 1 end, slot = function() return 1 end, player = function() return peer1_marine end }
        end
        return { index = function() return -1 end, slot = function() return 0 end, player = function() return host_marine end }
    end,
    player_peer = function(p) return p == peer1_marine and 1 or -1 end,
    on = function(ch, fn)
        cur_channels()[ch] = fn
        return { remove = function() cur_channels()[ch] = nil end }
    end,
    send = function(target, ch, payload)
        sent_rpc[#sent_rpc + 1] = { from_client = realm_is_client, target = target, ch = ch, payload = payload }
        if realm_is_client and target == "host" and net_channels.server[ch] then
            local prev = realm_is_client
            realm_is_client = false
            net_channels.server[ch](1, payload)
            realm_is_client = prev
        elseif not realm_is_client and net_channels.client[ch] then
            local prev = realm_is_client
            realm_is_client = true
            net_channels.client[ch](0, payload)
            realm_is_client = prev
        end
        return true
    end,
    send_codex = function(target, ent)
        sent_codex[#sent_codex + 1] = { target = target, ent = ent }
        return true
    end,
    set_var = function(k, v) replicated_vars[k] = v; return true end,
    var = function(k) return replicated_vars[k] end,
    on_var = function() return { remove = function() end } end,
}

local function make_usercmd(opts)
    opts = opts or {}
    local pressed_map = {}
    local held_map = {}
    local keys_map = {}
    for _, b in ipairs(opts.pressed or {}) do pressed_map[b] = true; held_map[b] = true end
    for _, b in ipairs(opts.held or {}) do held_map[b] = true end
    for _, k in ipairs(opts.keys or {}) do keys_map[k] = true end
    local cleared = {}
    local cmd = {
        forward = opts.forward or 0,
        right = opts.right or 0,
        up = opts.up or 0,
        cleared = cleared,
        move_cleared = false,
    }
    function cmd:pressed(b) return not cleared[b] and pressed_map[b] == true end
    function cmd:held(b) return not cleared[b] and held_map[b] == true end
    function cmd:key_held(k) return keys_map[k] == true end
    function cmd:clear_button(b) cleared[b] = true end
    function cmd:clear_move() self.move_cleared = true; self.forward = 0; self.right = 0 end
    return cmd
end

local function make_mock_hud()
    local draws = { texts = {}, rects = 0 }
    local h = {
        width = 1920,
        height = 1080,
        salt = "pmr8f7s2",
        layers = {},
        draws = draws,
    }
    function h.rect() draws.rects = draws.rects + 1; return true end
    function h.outline() return true end
    function h.line() return true end
    function h.bar() return true end
    function h.image() return true end
    function h.image_rot() return true end
    function h.quad() return true end
    function h.circle() return true end
    function h.arc() return true end
    function h.movie() return true end
    function h.text(_, _, txt) draws.texts[#draws.texts + 1] = tostring(txt); return true end
    return h
end

-- Load real SDK kits in isolated Server and Client instances (mirroring two separate co-op VMs)
local hud_kit = require("hud")
local playable = require("playable")
local frontier = require("frontier")

local function with_client_peer1(fn)
    local prev_r, prev_v = realm_is_client, local_viewer
    realm_is_client = true
    local_viewer = peer1_marine
    local a, b, c = fn()
    realm_is_client = prev_r
    local_viewer = prev_v
    return a, b, c
end

local client_playable = with_client_peer1(function()
    return assert(loadfile(dir .. "/playable.lua"))()
end)
local client_frontier = with_client_peer1(function()
    return assert(loadfile(dir .. "/frontier.lua"))()
end)

-- ============================================================================
-- 1. Native idDemonPlayer Marauder Transform, Abilities, 2-Peer Sync & Revert
-- ============================================================================
do
    local axe_casts, ssg_casts, shield_state = 0, 0, false
    local published_feeds = {}
    hud_kit.publish_demon = function(id, feed)
        published_feeds[id] = feed
        return { remove = function() published_feeds[id] = nil end }
    end

    playable.register("marauder", {
        kind = "demon",
        demon_def = "playable/marauder_rune_demon",
        health = 600,
        armor = 200,
        duration = 45.0,
        speed_scale = 1.22,
        hud_theme = "playable_marauder",
        hide_stock_hud = { "WEAPONINFO", "RETICLE", "EQUIPMENT" },
        sound_enter = "play_marauder_eyes_flare",
        sound_exit = "play_marauder_vox_pain",
        camera = { distance = 175, right = 26, up = 74, fov = 98, wall_pad = 12 },
        attachments = {
            { entity_def = "ai/superheavy/marauder/shield_large_b", tag = "shield_3" },
        },
        abilities = {
            {
                id = "axe_wave",
                label = "AXE WAVE",
                button = "PRIMARY",
                cooldown = 0.85,
                torso_anim = "animations/characters/monsters/marauder/base/motion/combat/axe_throw_01.md6anim",
                projectile = "projectile_ent/ai/marauder/axe",
                on_start = function(session)
                    axe_casts = axe_casts + 1
                    session.swing({ amount = 90, range = 150 })
                end,
            },
            {
                id = "super_shotgun",
                label = "SUPER SHOTGUN",
                button = "MELEE",
                cooldown = 2.5,
                torso_anim = "animations/characters/monsters/marauder/base/motion/combat/quickdraw.md6anim",
                on_start = function() ssg_casts = ssg_casts + 1 end,
            },
            {
                id = "argent_dash",
                label = "DASH",
                button = "ACTIVATE_ABILITY",
                modifier = "SHIFT",
                cooldown = 1.6,
                charges = 2,
                anim = "evade_left",
                on_start = function(session) session.dash(720, 35) end,
            },
            {
                id = "argent_shield",
                label = "ARGENT SHIELD",
                button = "SECONDARY",
                hold = true,
                cooldown = 0.1,
                frontal_block_deg = 65,
                torso_anim = "animations/characters/monsters/marauder/base/motion/combat/deflect_top_left.md6anim",
                on_start = function() shield_state = true end,
                on_release = function() shield_state = false end,
            },
        },
        on_damage = function(_, hit)
            if shield_state and hit.frontal == true then
                return 0
            end
            return nil
        end,
    })
    assert(published_feeds.marauder ~= nil and type(published_feeds.marauder.state) == "function",
        "playable.register must publish demon HUD data feed to hud.publish_demon")

    -- Install client watcher on Peer 1 before transforming
    with_client_peer1(function()
        client_playable.register("marauder", playable.spec_of("marauder"))
        fire_hook("client", "tick")
    end)

    playable.bind_archetype("playable/marauder_rune", "marauder")
    local rune_pedestal = make_entity("mods/pmr8f7s2/playable/marauder_rune", { x = 200, y = 100, z = 0 })

    -- Peer 1 presses USE near the Marauder Demon Rune pedestal: must find tracked O(k) rune with ZERO entity.all() scans!
    local all_before_use = entity_all_calls
    fire_hook("server", "before_player_input", peer1_marine, make_usercmd({ pressed = { "USE" } }))
    assert(entity_all_calls == all_before_use, "USE interaction must use O(k) tracked props, never entity.all()")
    assert(rune_pedestal:exists())

    assert(playable.is_transformed(peer1_marine) == true, "Peer 1 should be transformed")
    assert(playable.is_transformed(peer1_marine, "marauder") == true)
    assert(playable.is_transformed(peer1_marine, "archvile") == false)
    assert(playable.is_transformed(host_marine) == false, "Host Marine must remain untransformed")

    local sess = playable.session(peer1_marine)
    assert(sess ~= nil and sess.native_demon == true and sess.avatar ~= nil)
    local demon = playable.demon(peer1_marine)
    assert(demon == sess.avatar and demon:exists() and demon:is_demon_player() == true)
    assert(demon:demon_owner() == peer1_marine and peer1_marine:demon_entity() == demon)
    assert(demon:health() == 600 and demon._demon_cam_dist == 175)
    assert(#sess.attachments == 1 and sess.attachments[1]._bound_to.tag == "shield_3")

    -- Verify HUD state data feed on both Server and Client, and ZERO 2D hud_paint draws on Default HUD!
    local srv_hud = playable.hud_state(peer1_marine, "marauder")
    assert(srv_hud ~= nil and srv_hud.health == 600 and srv_hud.armor == 200 and #srv_hud.abilities == 4)

    with_client_peer1(function()
        assert(client_playable.is_transformed(peer1_marine, "marauder") == true)
        local cli_hud = published_feeds.marauder.state(peer1_marine)
        assert(cli_hud ~= nil and cli_hud.health == 600 and cli_hud.armor == 200 and #cli_hud.abilities == 4)

        -- Native idDemonPlayer uses C++ idDemonPlayerCamera directly: no Lua on.camera override and zero 2D scratch HUD rects!
        local cam_view = fire_hook("client", "camera", peer1_marine, {
            origin = peer1_marine:position(),
            angles = { pitch = 0, yaw = 90, roll = 0 },
        })
        assert(cam_view == nil, "native idDemonPlayer must leave camera ownership to C++ idDemonPlayerCamera")

        local mh = make_mock_hud()
        fire_hook("client", "hud_paint", mh)
        assert(mh.draws.rects == 0, "playable.lua must never draw 2D scratch rects on Default HUD")
    end)
    assert(host_marine._fp_hands == true, "Host Marine 1P hands must remain untouched")

    -- Stock weapon inhibition on transformed Peer 1 vs allowed on Host Marine
    assert(fire_hook("server", "weapon_fire", peer1_marine) == false)
    assert(fire_hook("server", "before_weapon_alt_fire", peer1_marine) == false)
    assert(fire_hook("server", "before_melee", peer1_marine) == false)
    assert(fire_hook("server", "before_throw_item", peer1_marine) == false)
    assert(fire_hook("server", "before_weapon_holster", peer1_marine) == false)
    assert(fire_hook("server", "weapon_fire", host_marine) == nil)

    -- Input routed directly on the idDemonPlayer entity: Primary Axe Wave + MELEE SSG + Dual-Charge SHIFT Dash!
    local cmd1 = make_usercmd({ pressed = { "PRIMARY", "MELEE" }, keys = { "SHIFT" } })
    fire_hook("server", "before_player_input", demon, cmd1)
    assert(axe_casts == 1 and ssg_casts == 1, "abilities must read buttons on idDemonPlayer input")
    assert(#demon._torso_anims == 2, "upper-body abilities must blend via play_torso_anim")
    assert(cmd1.cleared.PRIMARY == true and cmd1.cleared.MELEE == true and cmd1.cleared.CHANGEWEAPON == true)
    assert(sess.ability_state.argent_dash.charges == 1, "single SHIFT press must consume exactly 1 of 2 charges")
    assert(demon:velocity():length() > 700, "dash must propel idDemonPlayer via native physics set_velocity")

    -- Holding SHIFT on next frame must NOT burn the 2nd dash charge
    sim_time = sim_time + 0.1
    local cmd_hold_shift = make_usercmd({ keys = { "SHIFT" } })
    fire_hook("server", "before_player_input", demon, cmd_hold_shift)
    assert(sess.ability_state.argent_dash.charges == 1, "held SHIFT must not double-consume charges")

    -- Releasing and tapping SHIFT consumes the 2nd dash charge, then tick recharges with ZERO set_position & ZERO entity.all()!
    fire_hook("server", "before_player_input", demon, make_usercmd({}))
    sim_time = sim_time + 0.1
    fire_hook("server", "before_player_input", demon, make_usercmd({ keys = { "SHIFT" } }))
    assert(sess.ability_state.argent_dash.charges == 0)

    -- Simulate engine idPhysics_Player advancing demon to (240, 180, 0) natively
    demon._pos = physics.vec3(240, 180, 0)
    local all_before_tick = entity_all_calls
    sim_time = sim_time + 1.65
    fire_hook("server", "tick")
    assert(sess.ability_state.argent_dash.charges == 1, "1st dash charge must recharge after 1.6s")
    assert(demon._set_pos_calls == 0 and peer1_marine._set_pos_calls == 0,
        "native idDemonPlayer must execute ZERO set_position calls per tick")
    assert(entity_all_calls == all_before_tick,
        "server tick must execute ZERO entity.all() scans")
    assert(demon._play_anim_calls == 0)

    -- Directional Argent Shield blocks frontal hit on demon (0 dmg) and releases cleanly
    fire_hook("server", "before_player_input", demon, make_usercmd({ held = { "SECONDARY" } }))
    assert(shield_state == true)
    local pre_hp = sess.demon_hp
    assert(fire_hook("server", "before_damage", demon, { amount = 120, attacker = target_imp, frontal = true }) == false)
    assert(sess.demon_hp == pre_hp, "frontal hit against raised Argent Shield must deal 0 damage")

    fire_hook("server", "before_player_input", demon, make_usercmd({}))
    assert(shield_state == false)

    -- Lethal hit on idDemonPlayer under demount_on_zero calls revert_demon() and preserves the Slayer at demon's position!
    local attachment_ref = sess.attachments[1]
    local cancel_verdict = fire_hook("server", "before_damage", demon, { amount = 950, attacker = target_imp })
    assert(cancel_verdict == false, "demount_on_zero must intercept lethal idDemonPlayer damage before Killed forwards to Slayer")
    assert(playable.is_transformed(peer1_marine) == false)

    -- Verify clean ReturnToPlayer handover & Marine state preservation!
    assert(peer1_marine:alive() == true, "Marine must survive demon-form depletion")
    assert((peer1_marine:position() - physics.vec3(240, 180, 0)):length() < 0.01,
        "ReturnToPlayer must hand position back from idDemonPlayer to Slayer")
    assert(peer1_marine:skin() == "sentinel_praetor")
    assert(peer1_marine:opacity() == 1.0)
    with_client_peer1(function()
        assert(client_playable.is_transformed(peer1_marine) == false)
        assert(client_playable.hud_state(peer1_marine) == nil)
    end)
    assert(peer1_marine:active_weapon() == "weapon/player/double_barrel")
    local ml, mc, mr = peer1_marine:weapon_magazine()
    assert(ml == 2 and mc == 2 and mr == 28)
    assert(peer1_marine:health() == 135 and peer1_marine:max_health() == 150)
    assert(peer1_marine:armor() == 80 and peer1_marine:max_armor() == 100)
    assert(peer1_marine:net_var("sh_playable") == nil)
    assert(not demon:exists() and not attachment_ref:exists(), "idDemonPlayer and attachments must be cleaned up on revert")
end

-- ============================================================================
-- 2. Peer 1 Disconnect Mid-Flight Cleanup, Possession & Turret Clamping/Heat
-- ============================================================================
do
    -- Flying vehicle transform + sudden Peer 1 disconnect cleanup (zero per-tick set_position)
    playable.register_vehicle("cacodemon_flyer", {
        avatar = "ai/demon/imp_coop",
        flight = true,
        gravity_scale = 0.25,
        health = 450,
        attachments = { { entity_def = "prop/thruster", tag = "origin" } },
    })
    local vsess = playable.transform(peer1_marine, "cacodemon_flyer")
    assert(vsess ~= nil and peer1_marine:move_type() == "noclip")
    local v_puppet = vsess.avatar
    local v_att = vsess.attachments[1]
    assert(v_puppet._bound_to and v_puppet._bound_to.parent == peer1_marine,
        "vehicle must bind once via idEntity::Bind")
    with_client_peer1(function()
        trace_fraction = 0.5
        local cam_view = fire_hook("client", "camera", peer1_marine, {
            origin = peer1_marine:position(),
            angles = { pitch = 0, yaw = 90, roll = 0 },
        })
        trace_fraction = 1.0
        assert(type(cam_view) == "table" and cam_view.drawviewer == false)
    end)
    sim_time = sim_time + 0.1
    fire_hook("server", "tick")
    assert(v_puppet._set_pos_calls == 0, "vehicle must execute ZERO per-tick set_position calls")
    fire_hook("server", "peer_leave", net.peer(1))
    assert(playable.is_transformed(peer1_marine) == false)
    assert(peer1_marine:move_type() == "normal")
    assert(not v_puppet:exists() and not v_att:exists(), "peer_leave must destroy vehicle & attachments")

    -- Mind-control playable.possess ("anchor" mode + zero set_position + safe demount on host AI death)
    local knight = make_entity("ai/demon/hellknight", { x = 500, y = 500, z = 0, hp = 400, max_hp = 400, team = "TEAM_TWO" })
    local anchor_start = host_marine:position()
    host_marine._set_pos_calls = 0
    local psess = playable.possess(host_marine, knight, { mode = "anchor" })
    assert(psess ~= nil and host_marine:is_invulnerable() == true and host_marine:opacity() == 0.0)
    assert(host_marine:move_type() == "freeze", "anchor carrier must freeze once without per-tick set_position")
    assert(knight:team() == "TEAM_ONE" and knight._reclaimed == true)

    fire_hook("server", "before_player_input", host_marine, make_usercmd({ forward = 127 }))
    sim_time = sim_time + 0.05
    fire_hook("server", "tick")
    assert(knight:velocity():length() > 300.0, "anchor mode input must steer possessed AI via set_velocity")
    assert(knight._set_pos_calls == 0 and host_marine._set_pos_calls == 0,
        "anchor mode possession must execute ZERO set_position calls")
    assert((host_marine:position() - anchor_start):length() < 0.01, "anchor carrier must stay at anchor origin")

    -- Killing the possessed demon safely reverts the Marine without killing the Marine!
    knight._alive = false
    fire_hook("server", "kill", knight)
    assert(playable.is_transformed(host_marine) == false)
    assert(host_marine:alive() == true and host_marine:is_invulnerable() == false and host_marine:opacity() == 1.0)
    assert(host_marine:move_type() == "normal")

    -- Mountable/Hybrid Turret: bind once, yaw/pitch clamping on input, heat -> overheat -> cool, dismount
    playable.register_turret("frontier/sentinel_turret", {
        mode = "hybrid",
        yaw_limit = 75,
        pitch_limit = { -30, 50 },
        seat_offset = { x = -32, y = 0, z = 8 },
        projectile = "projectile/turret_bolt",
        fire_interval = 0.05,
        heat_per_shot = 0.6,
        cool_per_sec = 2.0,
    })
    local turret_ent = make_entity("mods/pmr8f7s2/frontier/sentinel_turret", { x = 100, y = 0, z = 0, yaw = 0 })
    local tsess = playable.mount_turret(host_marine, turret_ent)
    assert(tsess ~= nil)
    assert(host_marine._bound_to and host_marine._bound_to.parent == turret_ent,
        "mounted turret must bind player once via idEntity::Bind")
    local pos_calls_after_mount = host_marine._set_pos_calls
    -- Peer 1 cannot mount an occupied turret
    local denied, reason = playable.mount_turret(peer1_marine, turret_ent)
    assert(denied == nil and reason == "occupied")

    -- Aim outside +/-75 yaw and -30..50 pitch -> input clamps angles cleanly with ZERO per-tick set_position
    host_marine:set_view_angles(80, 130, 0)
    sim_time = sim_time + 0.1
    fire_hook("server", "before_player_input", host_marine, make_usercmd({}))
    fire_hook("server", "tick")
    assert(host_marine._set_pos_calls == pos_calls_after_mount,
        "mounted turret must execute ZERO per-tick set_position calls")
    local clamped = host_marine:view_angles()
    assert(math.abs(clamped.yaw - 75) < 0.5 and math.abs(clamped.pitch - 50) < 0.5, "turret must clamp view cone")

    -- Fire twice to trigger overheat (0.6 + 0.6 >= 1.0)
    fire_hook("server", "before_player_input", host_marine, make_usercmd({ held = { "PRIMARY" } }))
    sim_time = sim_time + 0.08
    fire_hook("server", "before_player_input", host_marine, make_usercmd({ held = { "PRIMARY" } }))
    assert(tsess.overheated == true, "turret must overheat at heat >= 1.0")

    -- Dismount via USE unbinds and restores pre-mount Marine position, and a trailing USE+E frame
    -- during the same physical keypress must NOT re-mount the turret.
    sim_time = sim_time + 0.35
    fire_hook("server", "before_player_input", host_marine, make_usercmd({ keys = { "E" } }))
    assert(playable.is_transformed(host_marine) == false)
    sim_time = sim_time + 0.016
    fire_hook("server", "before_player_input", host_marine, make_usercmd({ pressed = { "USE" }, keys = { "E" } }))
    fire_hook("server", "player_use", host_marine, turret_ent)
    assert(playable.is_transformed(host_marine) == false, "trailing USE frame on dismount must not re-mount turret")
    assert(host_marine._bound_to == nil)
    assert((host_marine:position() - anchor_start):length() < 0.01)
    sim_time = sim_time + 0.25
    fire_hook("server", "before_player_input", host_marine, make_usercmd({}))
end

-- ============================================================================
-- 3. Frontier SDK: Equipment, 18-Class Status, Perks, Terminal RPC, Music,
--    11-Language Subtitles, Atmosphere, Squadmates & 12-AI Wave Director
-- ============================================================================
do
    -- Equipment ("shoulder" on CTRL)
    local belch_fires = 0
    frontier.register_equipment("argent_belch", {
        slot = "shoulder",
        modifier = "CTRL",
        cooldown = 5.0,
        on_fire = function() belch_fires = belch_fires + 1 end,
    })
    fire_hook("server", "before_player_input", host_marine, make_usercmd({ keys = { "CTRL" } }))
    assert(belch_fires == 1)
    local ok_cd, why_cd = frontier.trigger_equipment(host_marine, "argent_belch")
    assert(ok_cd == false and why_cd == "cooldown")

    -- 18-Class Status Effects & Mutual Exclusion
    assert(#frontier.STATUS_EFFECT_CLASSES == 18)
    local ok_bad = pcall(frontier.register_status_effect, "bad", { effect_class = "idStatusEffect_NotReal" })
    assert(ok_bad == false, "must reject non-DOOM-2016 idStatusEffect classes")

    frontier.register_status_effect("coop_berzerk", { effect_class = "idStatusEffect_Berzerk", duration = 10 })
    frontier.register_status_effect("sentinel_haste", {
        effect_class = "idStatusEffect_Haste",
        duration = 4.0,
        speed_scale = 1.4,
        restrict = { "coop_berzerk" },
    })
    assert(frontier.apply_status_effect(host_marine, "coop_berzerk") == true)
    local ok_res, why_res = frontier.apply_status_effect(host_marine, "sentinel_haste")
    assert(ok_res == false and why_res == "restricted", "mutual exclusion restrict list must block conflicting status")

    -- Expire berzerk, then apply haste and verify speedScalar boost & expiry restore
    sim_time = sim_time + 11.0
    fire_hook("server", "tick")
    assert(frontier.apply_status_effect(host_marine, "sentinel_haste") == true)
    assert(math.abs(host_marine:speed_scale() - 1.4) < 1e-4)
    sim_time = sim_time + 5.0
    fire_hook("server", "tick")
    assert(math.abs(host_marine:speed_scale() - 1.0) < 1e-4)

    -- Perks
    frontier.register_perk("vampiric_rune", { speed_scale = 1.15 })
    assert(frontier.grant_perk(host_marine, "vampiric_rune") == true)
    assert(frontier.has_perk(host_marine, "vampiric_rune") == true)
    assert(frontier.revoke_perk(host_marine, "vampiric_rune") == true)
    assert(frontier.has_perk(host_marine, "vampiric_rune") == false)

    -- Pinata loot drop
    local pinata_drops = 0
    frontier.register_pinata("burning_shards", {
        on_drop = function() pinata_drops = pinata_drops + 1 end,
    })
    fire_hook("server", "before_loot_drop", target_imp, { burning = true })
    assert(pinata_drops == 1)

    -- Interactive GUI Terminal: sh_terminal replication -> Client cursor hit-test -> sh_term_click RPC -> Host validation
    local kiosk_ent = make_entity("mods/pmr8f7s2/frontier/armory_kiosk", { x = 210, y = 100, z = 0 })
    local purchased_by = nil
    frontier.register_terminal("frontier/armory_kiosk", {
        title = "#str_kiosk_title",
        use_distance = 180.0,
        buttons = {
            {
                id = "upgrade_armor",
                label = "#str_kiosk_upgrade",
                output_pin = "OnPurchase",
                rect = { 420, 290, 440, 54 },
            },
        },
        on_click = function(ply, term, btn_id)
            if btn_id == "upgrade_armor" then
                purchased_by = ply
                assert(term == kiosk_ent)
            end
        end,
    })

    -- Ensure client hooks are installed on Peer 1 before opening terminal
    with_client_peer1(function()
        client_frontier.transmission({ speaker = "VEGA", subtitle = "Boot", duration = 1.0 })
        fire_hook("client", "tick")
    end)

    fire_hook("server", "player_use", peer1_marine, kiosk_ent)
    assert(type(peer1_marine:net_var("sh_terminal")) == "table" and peer1_marine:net_var("sh_terminal").open == true)

    -- Peer 1 moves cursor onto button rect (420..860, 290..344 in 1280x720 virtual space -> 640, 310; screen is 1920x1080 -> scale 1.5 -> 960, 465)
    with_client_peer1(function()
        assert(cursor_state.on == true, "opening terminal must enable cursor on client")
        cursor_state.x, cursor_state.y = 960, 465
        keys_down.MOUSE1 = false
        fire_hook("client", "hud_paint", make_mock_hud())
        keys_down.MOUSE1 = true
        local kh = make_mock_hud()
        fire_hook("client", "hud_paint", kh)
        keys_down.MOUSE1 = false
    end)
    assert(purchased_by == peer1_marine, "client HUD click must fire validated server on_click via sh_term_click RPC")

    -- Anti-spoof range check: if Peer 1 teleports 900u away, spoofed RPC closes terminal and refuses action
    purchased_by = nil
    peer1_marine:set_position({ 2000, 2000, 0 })
    with_client_peer1(function()
        net.send("host", "sh_term_click", { terminal = "armory_kiosk", button = "upgrade_armor", action = "purchase" })
    end)
    assert(purchased_by == nil, "out-of-range terminal click RPC must be rejected")
    assert(peer1_marine:net_var("sh_terminal") == nil and cursor_state.on == false)

    -- Adaptive Music Director with Hysteresis
    local cur_threat, cur_boss = 0, false
    local md = frontier.music_director("arena_music", {
        combat_enter_delay = 0.5,
        combat_exit_delay = 3.0,
        heavy_threshold = 6,
        stems = {
            ambient = "play_amb",
            combat = "play_light",
            heavy = "play_heavy",
            boss = "play_boss",
        },
        threat_fn = function() return cur_threat, cur_boss end,
    })
    assert(md.current_state() == "ambient")
    cur_threat = 3
    fire_hook("server", "tick")
    assert(md.current_state() == "ambient", "hysteresis must hold ambient before enter_delay elapses")
    sim_time = sim_time + 0.6
    fire_hook("server", "tick")
    assert(md.current_state() == "combat", "music must escalate after enter_delay")
    cur_threat = 0
    sim_time = sim_time + 1.0
    fire_hook("server", "tick")
    assert(md.current_state() == "combat", "hysteresis must not drop combat stem before 3.0s exit_delay")
    sim_time = sim_time + 3.1
    fire_hook("server", "tick")
    assert(md.current_state() == "ambient", "music must return to ambient after exit_delay")

    -- 11-Language Subtitle Resolution & Persistent Audio Logs + Codex
    assert(#frontier.LANGUAGES == 11)
    active_language = "japanese"
    local sub_jp = frontier.transmission(host_marine, {
        speaker = "#str_sentinel_chronicler_speaker",
        subtitle = {
            english = "Beware the false idol.",
            japanese = "Itsuwari no guzo ni ki o tsukero.",
        },
        duration = 4.0,
    })
    assert(sub_jp == "Itsuwari no guzo ni ki o tsukero.")
    active_language = "english"

    local al = frontier.register_audiolog("sentinel_log_01", {
        speaker = "#str_sentinel_chronicler_speaker",
        subtitle = "#str_sentinel_audiolog_01",
        store_key = "sentinel_log_01",
    })
    al.play(host_marine)
    assert(saved_store["sentinel_log_01"] == true)

    local codex_ent = make_entity("mods/pmr8f7s2/frontier/marauder_codex", {})
    assert(frontier.show_codex(host_marine, "frontier/marauder_codex") == true)
    assert(#sent_codex == 1 and sent_codex[1].ent == codex_ent)

    -- Atmosphere & Reverb Zone
    local atmo = frontier.apply_atmosphere(
        { mins = { -512, -512, -64 }, maxs = { 512, 512, 256 } },
        { environment = "sentinel_citadel", reverb_bus = "hell_cathedral_large", area = 2 }
    )
    assert(#env_state.areas == 1 and env_state.areas[1].name == "sentinel_citadel")
    assert(env_state.reverb[2] == "hell_cathedral_large")
    atmo.clear()
    assert(env_state.areas[1].removed == true)

    -- Allied Squadmate (universal TEAM_ONE idAI2 + orders)
    frontier.register_squadmate("sentinel_wolf_ally", {
        avatar = "ai/superheavy/marauder_wolf",
        team = "TEAM_ONE",
        follow_radius = 120,
    })
    local ally = frontier.spawn_squadmate("sentinel_wolf_ally", { 0, 0, 0 }, { leader = host_marine })
    assert(ally ~= nil and ally:team() == "TEAM_ONE")
    assert(frontier.order_squadmate(ally, "focus_target", target_imp) == true)
    assert(ally._enemy == target_imp)

    -- Wave Director: strictly enforces <= 12 active AI cap even when wave requests 20 demons!
    for _, e in ipairs(world_entities) do
        if not e._is_player then e:remove() end
    end

    local ok_over = pcall(frontier.wave_director, { max_alive = 13 })
    assert(ok_over == false, "wave_director must refuse max_alive > 12")

    local wd_node = make_entity("mods/pmr8f7s2/frontier/horde_director", {})
    local waves_cleared, all_done = 0, false
    local wd = frontier.wave_director(wd_node, {
        max_alive = 12,
        cooldown = 0.5,
        waves = {
            { actor = "ai/demon/imp_coop", count = 20, interval = 0.0 },
        },
        on_wave_cleared = function() waves_cleared = waves_cleared + 1 end,
        on_complete = function() all_done = true end,
    })
    wd:start()
    wd:step(sim_time)
    assert(wd:active_count() == 12, "wave_director must cap concurrent spawned AI at 12, got " .. tostring(wd:active_count()))

    sim_time = sim_time + 1.0
    wd:step(sim_time)
    assert(wd:active_count() == 12)

    for i = 1, 5 do wd.active_units[i]:remove() end
    sim_time = sim_time + 0.5
    wd:step(sim_time)
    assert(wd:active_count() == 12)

    for i = 1, 10 do wd.active_units[i]:remove() end
    sim_time = sim_time + 0.5
    wd:step(sim_time)
    assert(wd:active_count() == 5)

    for i = 1, #wd.active_units do wd.active_units[i]:remove() end
    sim_time = sim_time + 0.5
    wd:step(sim_time)
    assert(waves_cleared == 1 and all_done == true and wd.completed == true)

    -- Regression: playable.register in scripts/*.lua must allow an authored scripts/huds/*.lua
    -- loading afterwards to register spec.hud_theme cleanly.
    playable.register("authored_hud_demon", {
        hud_theme = "authored_sentinel_hud",
    })
    local custom_th = hud_kit.register_theme("authored_sentinel_hud", {
        virtual_size = { 1280, 720 },
        slots = { vitals = function() end },
    })
    assert(custom_th ~= nil and type(custom_th.remove) == "function")
    custom_th.remove()

    -- Regression: idProp_Coop pedestals/kiosks/turrets in DOOM 2016 do not fire native on.touch
    -- or on.player_use; O(k) tracked server tick proximity + before_player_input E-edge must activate them cleanly.
    host_marine:set_position(physics.vec3(100, 200, 0))
    host_marine:set_view_angles(0, 0, 0)
    playable.bind_archetype("playable/prox_marauder_rune", "marauder")
    local prox_rune = make_entity("mods/pmr8f7s2/playable/prox_marauder_rune", {
        x = 148, y = 200, z = 0,
        class = "idProp_Coop",
    })
    local all_before_prox = entity_all_calls
    sim_time = sim_time + 3.0
    for _, fn in pairs(hooks.server.tick) do fn() end
    assert(entity_all_calls == all_before_prox, "proximity scan must use O(k) tracked props, never entity.all()")
    assert(playable.is_transformed(host_marine, "marauder") == true, "proximity contact on idProp_Coop rune must transform player")
    local host_demon = playable.demon(host_marine)
    assert(host_demon ~= nil and host_demon:is_demon_player() == true)

    -- Hold-R manual revert on idDemonPlayer + 2.0s post-revert cooldown prevents immediate re-transform loop
    local hold_r = make_usercmd({ keys = { "R" } })
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_demon, hold_r) end
    sim_time = sim_time + 0.70
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_demon, hold_r) end
    assert(playable.is_transformed(host_marine) == false, "hold-R must revert Playable Marauder")
    sim_time = sim_time + 0.25
    for _, fn in pairs(hooks.server.tick) do fn() end
    assert(playable.is_transformed(host_marine) == false, "2.0s post-revert cooldown must prevent immediate re-touch transform")
    prox_rune:remove()

    -- E-key edge opens & closes idProp_Coop terminal kiosk without firing native on.player_use
    frontier.register_terminal("frontier/prox_kiosk", { title = "PROX KIOSK" })
    local prox_kiosk = make_entity("mods/pmr8f7s2/frontier/prox_kiosk", {
        x = 152, y = 200, z = 0,
        class = "idProp_Coop",
    })
    local release_cmd = make_usercmd({})
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_marine, release_cmd) end
    local press_e = make_usercmd({ keys = { "E" } })
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_marine, press_e) end
    assert(type(host_marine:net_var("sh_terminal")) == "table" and host_marine:net_var("sh_terminal").open == true,
        "E-key edge near idProp_Coop terminal must open sh_terminal")
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_marine, release_cmd) end
    sim_time = sim_time + 0.35
    for _, fn in pairs(hooks.server.before_player_input) do fn(host_marine, press_e) end
    assert(host_marine:net_var("sh_terminal") == nil, "second E-key edge after debounce must close sh_terminal")
    prox_kiosk:remove()
end

print("test_playable_frontier: all playable & frontier 2-peer co-op checks passed")
