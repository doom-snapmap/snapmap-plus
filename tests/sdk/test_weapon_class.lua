local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
package.path = here .. "/?.lua;" .. (os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua") .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local hooks, client, time = {}, false, 1
on = {}
for _, event in ipairs({"before_player_input", "weapon_fire", "weapon_reload"}) do
    on[event] = function(key, fn)
        assert(not hooks[event])
        hooks[event] = { key, fn }
    end
end
function on.unhook(event, key)
    assert(hooks[event][1] == key)
    hooks[event] = nil
end
function now() return time end
net = { is_client = function() return client end }
ui = { hud_material = function(id) return "mods/first000/" .. id end }
local name, other = "mods/first000/rifle", "mods/other000/rifle"
local ply, peer = {}, {}
player = { local_player = function() return ply end }
local clip, reserve, active, hands, actions = 8, 22, name, {}, 0
function ply:active_weapon() return active end
function ply:weapon_magazine() return clip, 30, reserve end
function ply:hands_state() return hands end
function ply:hands_play_action(action)
    assert(action == "reload")
    actions = actions + 1
    return true
end
setmetatable(peer, {__index = ply})
local cmd = { cleared = {} }
function cmd:key_held(key) assert(key == "R"); return self.r end
function cmd:pressed(button) assert(button == "RELOAD"); return self.edge end
function cmd:held(button) assert(button == "MELEE"); return self.melee end
function cmd:clear_button(button) self.cleared[button] = true end
function cmd:set_button(button) assert(button == "RELOAD"); self.forwarded = true end
local weapon = require("weapon")
for _, bad in ipairs({{clip=30}, {reload=1}, {on_fire=true}, {cooldown=-1}, {cooldown=math.huge}}) do
    assert(not pcall(weapon.class, bad))
end
local shots, phases = 0, {}
local class = weapon.class {
    reload = true, cooldown = 0.5,
    on_fire = function(p, n, info, gun)
        assert(n == name and gun.name == n and info)
        shots = shots + 1
        return false
    end,
    on_reload = function(p, phase, mode, gun)
        assert(mode == 0 and gun.name == name)
        phases[#phases+1] = phase
    end
}
assert(not pcall(class.bind, class, ""))
local gun = class:bind("rifle")
local fire, input, reload = hooks.weapon_fire[2], hooks.before_player_input[2], hooks.weapon_reload[2]
assert(fire(ply, other, {}) == nil and shots == 0)
assert(fire(ply, name, {}) == false)
fire(ply, name, {})
fire(peer, name, {})
assert(shots == 2)
local item = { decl = function() return active end }
reload(ply, item, 0, "start")
active = other
reload(ply, item, 0, "finish")
reload(ply, nil, 0, "finish")
cmd.edge = true
input(ply, cmd)
assert(actions == 0)
active = name
reload(ply, item, 0, "finish")
assert(table.concat(phases, ",") == "start,finish")
for _, state in ipairs({{node="reloadinto"}, {pending_action="reload"}, {state="reloading"}, {weapon=other}}) do
    hands = state
    input(ply, cmd)
end
hands = {}
clip = 30; input(ply, cmd)
clip, reserve = 8, 0; input(ply, cmd)
reserve, cmd.inhibited = 22, true; input(ply, cmd)
cmd.inhibited, cmd.melee = false, true; input(ply, cmd)
assert(actions == 0 and not next(cmd.cleared))
cmd.melee, cmd.edge, cmd.r = false, false, true
input(ply, cmd); input(ply, cmd); input(peer, cmd)
assert(actions == 1 and cmd.cleared.PRIMARY and cmd.cleared.SPRINT)
cmd.edge = true
input(peer, cmd)
assert(actions == 2 and not cmd.forwarded)
gun:unregister()
assert(not next(hooks))
client = true
gun = class:bind("rifle")
assert(not hooks.weapon_fire and not hooks.weapon_reload)
clip = nil
hooks.before_player_input[2](ply, cmd)
assert(cmd.forwarded and actions == 2)
cmd.forwarded, clip = false, 30
hooks.before_player_input[2](ply, cmd)
assert(cmd.forwarded and actions == 2)
cmd.forwarded, clip, hands = false, 4, {node="reload"}
hooks.before_player_input[2](ply, cmd)
assert(cmd.forwarded and actions == 2)
cmd.forwarded, hands = false, {}
hooks.before_player_input[2](peer, cmd)
assert(not cmd.forwarded and actions == 2)
hooks.before_player_input[2](ply, cmd)
assert(cmd.forwarded and actions == 3)
gun:unregister()
assert(not next(hooks))
print("weapon.class: validated fields, exact owner, cooldown, input, native reload phases and teardown pass")
