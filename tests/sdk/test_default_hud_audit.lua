-- test_default_hud_audit.lua -- Enforces the product-wide Default-HUD invariant:
-- When ui.player_hud().theme == "default" (no Player HUD logic node selecting a
-- custom theme) and no interactive cursor modal is open, custom weapons, playable
-- demons/vehicles/turrets, custom shoulder/throwable equipment, voice transmissions,
-- world interact prompts, squadmate markers, and registered themes/overlays must
-- queue ZERO 2D player-HUD primitives and suppress ZERO stock HUD widgets, routing
-- exclusively through DOOM 2016's native 3D SWF HUD drivers.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local root = here .. "/../.."
local dir = os.getenv("SNAPMAP_SDK_LUA") or (root .. "/src/sdk/lua")
package.path = here .. "/?.lua;" .. dir .. "/?.lua;" .. package.path

physics = require("sdk_physics")

local sim_time = 1.0
function now() return sim_time end
function clock() return sim_time end
function native(s) return "native:" .. tostring(s) end
function platform() return { language = "english" } end
function text(k) return k end

local hooks = {}
on = {
    unhook = function(kind, key)
        if hooks[kind] and key then hooks[kind][key] = nil end
        return true
    end,
    map_end = function(fn)
        hooks.map_end = hooks.map_end or {}
        hooks.map_end[#hooks.map_end + 1] = fn
    end,
    before_event = function() return true end,
    node_input = function() return true end,
    net_var = function() return { remove = function() end } end,
}
for _, kind in ipairs({
    "tick", "camera", "hud_paint", "hud_collect", "hud_event",
    "before_player_input", "before_damage", "weapon_fire",
    "before_weapon_alt_fire", "before_melee", "before_throw_item",
    "before_weapon_holster", "before_loot_drop", "player_use",
    "touch", "untouch", "peer_leave", "peer_join", "kill",
    "player_spawn", "spawn", "entity_created", "entity_removed",
    "physics_update", "modules_ready", "modules_end",
}) do
    on[kind] = function(k, fn)
        hooks[kind] = hooks[kind] or {}
        if type(k) == "function" then hooks[kind][#hooks[kind] + 1] = k
        else hooks[kind][tostring(k)] = fn end
        return true
    end
end

local function fire(kind, ...)
    for _, fn in pairs(hooks[kind] or {}) do fn(...) end
end

local cfg = { theme = "default", theme_salt = "", crosshair = "default", font = "default" }
local cursor_on = false
local hidden_widgets = {}
local stock_hide_mask = 0
local native_drivers = { weapon = nil, demon = nil, equipment = nil, prompt = nil, transmissions = 0 }

local local_ply = {
    _is_entity = true,
    _pos = physics.vec3(0, 0, 0),
    _hp = 100, _mhp = 100, _ar = 50, _mar = 100,
    _weapon = "mods/mod00001/weapon/plasma_lance",
}
function local_ply:exists() return true end
function local_ply:alive() return true end
function local_ply:is_player() return true end
function local_ply:spawn_id() return 1 end
function local_ply:slot() return 0 end
function local_ply:position() return self._pos end
function local_ply:set_position(p) self._pos = physics.vec3(p.x or p[1], p.y or p[2], p.z or p[3]); return true end
function local_ply:view_angles() return { pitch = 0, yaw = 0, roll = 0 } end
function local_ply:yaw() return 0 end
function local_ply:set_yaw() return true end
function local_ply:team() return "TEAM_ONE" end
function local_ply:health() return self._hp end
function local_ply:max_health() return self._mhp end
function local_ply:set_health(v) self._hp = v; return true end
function local_ply:set_max_health(v) self._mhp = v; return true end
function local_ply:armor() return self._ar end
function local_ply:max_armor() return self._mar end
function local_ply:set_armor(v) self._ar = v; return true end
function local_ply:set_max_armor(v) self._mar = v; return true end
function local_ply:skin() return "default" end
function local_ply:set_skin() return true end
function local_ply:reset_skin() return true end
function local_ply:opacity() return 1 end
function local_ply:set_opacity() return true end
function local_ply:set_fp_hands() return true end
function local_ply:active_weapon() return self._weapon end
function local_ply:select_weapon(w) self._weapon = w; return true end
function local_ply:weapon_magazine() return 12, 12, 60 end
function local_ply:weapon_ammo() return 60 end
function local_ply:hands_state() return {} end
function local_ply:is_invulnerable() return false end
function local_ply:set_invulnerable() return true end
function local_ply:move_type() return "normal" end
function local_ply:set_move_type() return true end
function local_ply:speed_scale() return 1 end
function local_ply:set_speed_scale() return true end
function local_ply:gravity() return physics.vec3(0, 0, -1066), 1 end
function local_ply:set_gravity() return true end
function local_ply:clear_body_yaw() return true end
function local_ply:stop_third_person_anim() return true end
function local_ply:release_camera() return true end
function local_ply:become_demon(def_name, opts)
    local d = entity.spawn(def_name, self._pos or { 0, 0, 0 })
    d._hp = (opts and opts.health) or 600
    d._max_hp = d._hp
    d._armor = (opts and opts.armor) or 0
    function d:is_demon_player() return true end
    function d:demon_owner() return local_ply end
    function d:health() return self._hp end
    function d:max_health() return self._max_hp end
    function d:set_health(v) self._hp = v; return true end
    function d:armor() return self._armor end
    function d:set_armor(v) self._armor = v; return true end
    function d:set_demon_camera() return true end
    function d:set_root_motion() return true end
    function d:play_torso_anim() return true end
    function d:launch() return true end
    function d:set_view_angles() return true end
    function d:view_angles() return { pitch = 0, yaw = 0, roll = 0 } end
    self._demon = d
    return d
end
function local_ply:revert_demon()
    local d = self._demon
    self._demon = nil
    if d then d:remove() end
    return true
end
function local_ply:demon_entity() return self._demon end
function local_ply:set_net_var() return true end
function local_ply:net_var() return nil end

local spawned_id = 10
local live_ents = { local_ply }
player = {
    local_player = function() return local_ply end,
    all = function() return { local_ply } end,
}
entity = {
    all = function() return live_ents end,
    spawn = function(def_name, pos)
        spawned_id = spawned_id + 1
        local id = spawned_id
        local p = physics.vec3(pos and (pos.x or pos[1]) or 0, pos and (pos.y or pos[2]) or 0, pos and (pos.z or pos[3]) or 0)
        local e = { _is_entity = true }
        function e:exists() return self._gone ~= true end
        function e:alive() return self._gone ~= true end
        function e:is_player() return false end
        function e:spawn_id() return id end
        function e:definition() return tostring(def_name) end
        function e:position() return p end
        function e:set_position(np) p = physics.vec3(np.x or np[1], np.y or np[2], np.z or np[3]); return true end
        function e:yaw() return 0 end
        function e:set_yaw() return true end
        function e:team() return self._tm or "TEAM_ONE" end
        function e:set_team(t) self._tm = t; return true end
        function e:set_solid() return true end
        function e:reclaim() return true end
        function e:release() return true end
        function e:stop() return true end
        function e:animation_state() return true end
        function e:force_animation() return true end
        function e:bind_to_tag() return true end
        function e:remove() self._gone = true; fire("entity_removed", self); return true end
        live_ents[#live_ents + 1] = e
        fire("entity_created", e)
        return e
    end,
}

decl = setmetatable({ list = function() return {} end }, {
    __call = function(_, _, name) return { name = function() return tostring(name) end } end,
})
function create_decl() return true end
net = {
    is_client = function() return false end,
    is_host = function() return true end,
    is_multiplayer = function() return false end,
    on = function() return { remove = function() end } end,
    send = function() return true end,
    set_var = function() return true end,
}
audio = { post_event = function() return 1 end, play_wav = function() return 1 end }
render = { play_effect = function() return 1 end }

ui = {
    screen_size = function() return 1920, 1080 end,
    player_hud = function() return cfg end,
    active_player_hud = function() return cfg end,
    hud_state = function()
        return {
            time_ms = math.floor(sim_time * 1000),
            active_hud = cfg,
            vitals = { alive = true, health = 100, max_health = 100, armor = 50, max_armor = 100 },
            stock_weapon = { decl = local_ply._weapon, uses_ammo = true, count = 12, max = 60, slots = {}, wheel = { wedges = {} } },
            abilities = {},
        }
    end,
    hud_material = function(m) return "mods/mod00001/" .. tostring(m) end,
    measure_text = function(t, o)
        local s = type(o) == "table" and tonumber(o.scale) or 1
        return #tostring(t) * 8 * s, 16 * s
    end,
    world_to_screen = function() return 960, 540, true end,
    set_cursor = function(v) cursor_on = (v == true); return true end,
    cursor = function() return 960, 540, cursor_on end,
    key_down = function() return false end,
    hide_widget = function(name, hide)
        hidden_widgets[name] = (hide ~= false) or nil
        return true
    end,
    set_stock_mask = function(opts)
        stock_hide_mask = type(opts) == "table" and tonumber(opts.hide_mask) or 0
        return true
    end,
    stock_mask = function() return stock_hide_mask, 0, 0, 0 end,
    set_native_weapon_hud = function(spec) native_drivers.weapon = spec; return true end,
    set_native_demon_hud = function(spec) native_drivers.demon = spec; return true end,
    set_native_equipment_hud = function(spec) native_drivers.equipment = spec; return true end,
    set_native_prompt_hud = function(spec) native_drivers.prompt = spec; return true end,
    queue_native_transmission = function() native_drivers.transmissions = native_drivers.transmissions + 1; return true end,
}

local function audit_default_hud_frame(label)
    assert(cfg.theme == "default" and not cursor_on, "audit_default_hud_frame requires Default HUD with cursor off")
    local painted_ops = {}
    local h = { width = 1920, height = 1080, salt = "mod00001", layers = {} }
    for _, op_name in ipairs({
        "rect", "quad", "outline", "bar", "image", "image_rot",
        "line", "circle", "arc", "text", "movie",
    }) do
        h[op_name] = function(...)
            painted_ops[#painted_ops + 1] = op_name
            return true
        end
    end
    fire("hud_collect", h.salt, function(row)
        row.salt = h.salt
        h.layers[#h.layers + 1] = row
    end)
    fire("hud_paint", h)
    if #painted_ops > 0 then
        return false, string.format("%s painted %d player-HUD primitive(s) on Default HUD (%s)",
            label, #painted_ops, table.concat(painted_ops, ", "))
    end
    if stock_hide_mask ~= 0 or next(hidden_widgets) ~= nil then
        local names = {}
        for k in pairs(hidden_widgets) do names[#names + 1] = k end
        return false, string.format("%s suppressed stock HUD widget(s) on Default HUD (mask=%d, widgets=%s)",
            label, stock_hide_mask, table.concat(names, ","))
    end
    return true
end

local hud = require("hud")
local weapon = require("weapon")
local playable = require("playable")
local frontier = require("frontier")
local world = require("world")

-- 1. Register custom weapon, custom Player HUD theme + overlay, shoulder equipment,
--    playable demon, squadmate with show_hud_marker, world.interactable prompt,
--    closed terminal, and live voice transmission all at once on Default HUD.
local swep = weapon.register("weapon/plasma_lance", { initial_heat = 0.35, icon = "icons/lance" })
hud.register_theme("custom_theme", {
    slots = {
        vitals = function(c) c:rect(10, 10, 200, 40, { 1, 0, 0, 1 }) end,
        comms = function(c) c:rect(10, 60, 200, 40, { 0, 1, 0, 1 }) end,
        prompt = function(c) c:text(640, 420, "PROMPT") end,
    },
})
hud.register_overlay("custom_world_ov", {
    layer = "world",
    draw = function(c) c:circle(640, 360, 24) end,
})
hud.register_overlay("custom_reticle_ov", {
    layer = "reticle",
    draw = function(c) c:circle(640, 360, 8) end,
})

frontier.register_equipment("flame_belch", {
    slot = "shoulder",
    label = "FLAME BELCH",
    icon = "icons/flame_belch",
    cooldown = 6.0,
})
frontier.trigger_equipment(local_ply, "flame_belch")
frontier.transmission(local_ply, { speaker = "VEGA", subtitle = "Default HUD check.", duration = 4.0 })
frontier.register_terminal("frontier/audit_kiosk", { title = "KIOSK" })
frontier.spawn_squadmate("audit_ally", { 40, 0, 0 }, { show_hud_marker = true, leader = local_ply })
world.interactable(nil, { at = { 32, 0, 0 }, reach = 96, prompt = "Activate Conduit" })

-- Weapon + equipment + prompt + transmission active on Default HUD -> ZERO 2D primitives!
local ok1, err1 = audit_default_hud_frame("human+weapon+belch+prompt+transmission")
assert(ok1, err1)
assert(type(native_drivers.weapon) == "table", "custom weapon must drive native 3D weapon visor")
assert(type(native_drivers.equipment) == "table", "Flame Belch must drive native 3D MpQuickUse equipment widget")
assert(type(native_drivers.prompt) == "table" and native_drivers.prompt.text == "Activate Conduit",
    "world.interactable prompt must drive native 3D interactInfo widget")
assert(native_drivers.transmissions == 1, "voice transmission must queue native Coop transmission widget")

-- Transform into Playable Marauder on Default HUD -> ZERO 2D primitives, native demon HUD driven!
playable.register("audit_marauder", {
    kind = "demon",
    puppet_def = "ai/demon/marauder",
    health = 600,
    armor = 200,
    duration = 30.0,
    hud_theme = "custom_theme",
    hide_stock_hud = { "WEAPONINFO", "RETICLE", "EQUIPMENT" },
    abilities = {
        { id = "axe", label = "AXE WAVE", button = "PRIMARY", cooldown = 1.0 },
    },
})
playable.transform(local_ply, "audit_marauder")
local ok2, err2 = audit_default_hud_frame("playable_marauder_default_hud")
assert(ok2, err2)
assert(type(native_drivers.demon) == "table" and native_drivers.demon.health == 600,
    "Playable Marauder on Default HUD must drive native 3D demon HUD")
playable.revert(local_ply)
swep:unregister()

-- 2. Negative self-check: verify the audit catches a rogue mod painting 2D HUD primitives on Default HUD!
on.hud_paint("rogue_mod:illegal_default_paint", function(h)
    h.rect(100, 100, 200, 50, { 1, 0, 0, 1 })
end)
local ok_rogue, err_rogue = audit_default_hud_frame("rogue_mod")
assert(ok_rogue == false and tostring(err_rogue):find("painted 1 player%-HUD primitive"),
    "Default-HUD audit must fail when a mod paints player-HUD primitives on Default HUD")
on.unhook("hud_paint", "rogue_mod:illegal_default_paint")

-- 3. Static SDK kit audit: playable.lua and world.lua must register zero on.hud_paint hooks.
for _, kit_file in ipairs({ "playable.lua", "world.lua" }) do
    local f = assert(io.open(dir .. "/" .. kit_file, "rb"))
    local src = f:read("*a")
    f:close()
    assert(not src:find("on%.hud_paint%s*%("),
        kit_file .. " must not register scratch on.hud_paint hooks")
end

print("test_default_hud_audit: Default-HUD invariant verified across all SDK kits")
