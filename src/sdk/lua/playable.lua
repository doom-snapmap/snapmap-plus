-- playable.lua -- Generalized Playable Demon, Possession, Vehicle, and Turret SDK
-- over the Snapmap+ DOOM 2016 Engine API.
--
-- Implements authoritative hidden Marine carrier + networked 3rd-person puppet,
-- stock weapon trigger/switch inhibition (preserving 0x12 magazine sync and
-- avoiding ClientWeaponFire flyhack checks during flight), 2-peer 0x32 sh_playable
-- net-var replication with timestamp cooldowns and late-join sync, client-realm
-- shoulder camera with wall-clip trace and custom HUD/reticle/abilities, AI
-- mind-control possession ("tether" and "anchor"), mountable/autonomous/hybrid
-- turrets with yaw/pitch clamping and heat, demount_on_zero lethal-damage
-- interception, mandatory lifecycle cleanup, and the 11-Point Lossless Marine
-- Revert Contract.

local hud = require("hud")
local combat = require("combat")

local M = {}

local specs = {}
local archetype_bindings = {}
local turret_specs = {}
local vehicle_specs = {}
local sessions = {}          -- keyed by player key (spawn_id or handle)
local puppet_to_key = {}     -- puppet key -> player session key
local turret_states = {}     -- turret key -> runtime autonomous/hybrid/mounted state
local last_revert_at = {}    -- player key -> last revert timestamp (prevents instant re-touch loop)
local prev_use_held = {}     -- player key -> previous frame E/USE key state
local last_prox_scan_at = 0
local server_installed = false
local client_installed = false
local hud_installed = false

local CLIENT_CAM_KEY = "playable:client_camera"
local CLIENT_HUD_KEY = "playable:client_hud"
local CLIENT_TICK_KEY = "playable:client_tick"
local SERVER_TICK_KEY = "playable:server_tick"
local SERVER_INPUT_KEY = "playable:server_input"

local client_state = {
    active = false,
    spec_id = nil,
    kind = nil,
    payload = nil,
    reticle = nil,
    hud_owner = {},
    watched_ply = nil,
    net_hook = nil,
    registered_themes = {},
    ability_handles = {},
}

local function now_s()
    if type(clock) == "function" then
        local ok, v = pcall(clock)
        if ok and type(v) == "number" then return v end
    end
    if type(now) == "function" then
        local ok, v = pcall(now)
        if ok and type(v) == "number" then return v end
    end
    return 0
end

local function is_client_realm()
    return net ~= nil and type(net.is_client) == "function" and net.is_client() == true
end

local function is_entity_like(e)
    local tp = type(e)
    if tp == "userdata" then return true end
    if tp ~= "table" then return false end
    return e._is_entity == true
        or type(e.exists) == "function"
        or type(e.position) == "function"
        or type(e.spawn_id) == "function"
        or type(e.slot) == "function"
        or type(e.health) == "function"
end

local function ent_exists(e)
    if not is_entity_like(e) then return false end
    if type(e.exists) == "function" then
        local ok, v = pcall(e.exists, e)
        return ok and v == true
    end
    return true
end

local function ent_def_name(e)
    if not ent_exists(e) then return nil end
    if type(e.definition) == "function" then
        local ok, d = pcall(e.definition, e)
        if ok and type(d) == "string" then return d end
    end
    if type(e) == "table" and type(e.decl) == "function" then
        local ok, d = pcall(e.decl, e)
        if ok and type(d) == "string" then return d end
    end
    return nil
end

local function ent_alive(e)
    if not ent_exists(e) then return false end
    if type(e.alive) == "function" then
        local ok, v = pcall(e.alive, e)
        return ok and v == true
    end
    return true
end

local function ent_key(e)
    if not e then return nil end
    if type(e.spawn_id) == "function" then
        local ok, sid = pcall(e.spawn_id, e)
        if ok and sid ~= nil then return "sid:" .. tostring(sid) end
    end
    if type(e.slot) == "function" then
        local ok, sl = pcall(e.slot, e)
        if ok and sl ~= nil then return "slot:" .. tostring(sl) end
    end
    return e
end

local function same_ent(a, b)
    if a == nil or b == nil then return false end
    if a == b then return true end
    local ka, kb = ent_key(a), ent_key(b)
    return ka ~= nil and ka == kb
end

local function vec3(x, y, z)
    if type(x) == "table" then
        return physics.vec3(x.x or x[1] or 0, x.y or x[2] or 0, x.z or x[3] or 0)
    end
    return physics.vec3(x or 0, y or 0, z or 0)
end

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function wrap_deg(a)
    a = (tonumber(a) or 0) % 360.0
    if a > 180.0 then a = a - 360.0 end
    if a < -180.0 then a = a + 360.0 end
    return a
end

local function lerp_yaw(cur, target, alpha)
    local diff = wrap_deg((tonumber(target) or 0) - (tonumber(cur) or 0))
    return (tonumber(cur) or 0) + diff * clamp(alpha or 0.35, 0.0, 1.0)
end

local function copy_shallow(src)
    local out = {}
    if type(src) == "table" then
        for k, v in pairs(src) do out[k] = v end
    end
    return out
end

local function merge_tables(base_t, over_t)
    local out = copy_shallow(base_t)
    if type(over_t) == "table" then
        for k, v in pairs(over_t) do
            if type(v) == "table" and type(out[k]) == "table" and k ~= "camera" and k ~= "hud" then
                local m = copy_shallow(out[k])
                for sk, sv in pairs(v) do m[sk] = sv end
                out[k] = m
            else
                out[k] = v
            end
        end
    end
    return out
end

-- Minimal JSON decoder for C-emitted abilities_json / sh_props payloads.
local function decode_json(str)
    if type(str) ~= "string" or str == "" then return nil end
    local pos = 1
    local n = #str
    local function skip_ws()
        while pos <= n do
            local b = str:byte(pos)
            if b == 32 or b == 9 or b == 10 or b == 13 then pos = pos + 1 else break end
        end
    end
    local parse_val
    local function parse_str()
        pos = pos + 1
        local parts = {}
        while pos <= n do
            local ch = str:sub(pos, pos)
            pos = pos + 1
            if ch == '"' then return table.concat(parts) end
            if ch == "\\" and pos <= n then
                local esc = str:sub(pos, pos)
                pos = pos + 1
                if esc == "n" then parts[#parts + 1] = "\n"
                elseif esc == "t" then parts[#parts + 1] = "\t"
                elseif esc == "r" then parts[#parts + 1] = "\r"
                else parts[#parts + 1] = esc end
            else
                parts[#parts + 1] = ch
            end
        end
        return table.concat(parts)
    end
    local function parse_arr()
        pos = pos + 1
        local arr = {}
        skip_ws()
        if pos <= n and str:sub(pos, pos) == "]" then pos = pos + 1; return arr end
        while pos <= n do
            arr[#arr + 1] = parse_val()
            skip_ws()
            local c = str:sub(pos, pos)
            if c == "]" then pos = pos + 1; break end
            if c == "," then pos = pos + 1 end
        end
        return arr
    end
    local function parse_obj()
        pos = pos + 1
        local obj = {}
        skip_ws()
        if pos <= n and str:sub(pos, pos) == "}" then pos = pos + 1; return obj end
        while pos <= n do
            skip_ws()
            if str:sub(pos, pos) ~= '"' then break end
            local k = parse_str()
            skip_ws()
            if str:sub(pos, pos) == ":" then pos = pos + 1 end
            obj[k] = parse_val()
            skip_ws()
            local c = str:sub(pos, pos)
            if c == "}" then pos = pos + 1; break end
            if c == "," then pos = pos + 1 end
        end
        return obj
    end
    parse_val = function()
        skip_ws()
        if pos > n then return nil end
        local c = str:sub(pos, pos)
        if c == '"' then return parse_str() end
        if c == "[" then return parse_arr() end
        if c == "{" then return parse_obj() end
        if str:sub(pos, pos + 3) == "true" then pos = pos + 4; return true end
        if str:sub(pos, pos + 4) == "false" then pos = pos + 5; return false end
        if str:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil end
        local s, e = str:find("^[%+%-]?%d+%.?%d*[eE]?[%+%-]?%d*", pos)
        if s then
            local num = tonumber(str:sub(s, e))
            pos = e + 1
            return num
        end
        pos = pos + 1
        return nil
    end
    local ok, res = pcall(parse_val)
    return ok and res or nil
end

-- Parse authored declarative SDK .decl files when read_data() is available.
local function parse_sdk_decl_text(txt)
    if type(txt) ~= "string" or txt == "" then return nil end
    local clean = txt:gsub("//[^\n]*", ""):gsub("/%*.-%*/", "")
    local tokens = {}
    local i, n = 1, #clean
    while i <= n do
        local c = clean:sub(i, i)
        if c:match("%s") or c == ";" or c == "," or c == "=" then
            i = i + 1
        elseif c == "{" or c == "}" then
            tokens[#tokens + 1] = { kind = c, val = c }
            i = i + 1
        elseif c == '"' then
            local j = i + 1
            local parts = {}
            while j <= n do
                local ch = clean:sub(j, j)
                if ch == '"' then j = j + 1; break end
                if ch == "\\" and j < n then
                    j = j + 1
                    parts[#parts + 1] = clean:sub(j, j)
                else
                    parts[#parts + 1] = ch
                end
                j = j + 1
            end
            tokens[#tokens + 1] = { kind = "str", val = table.concat(parts) }
            i = j
        else
            local j = i
            while j <= n and not clean:sub(j, j):match('[%s;={},"]') do j = j + 1 end
            local w = clean:sub(i, j - 1)
            local num = tonumber(w)
            if num ~= nil then
                tokens[#tokens + 1] = { kind = "num", val = num }
            elseif w == "true" or w == "yes" then
                tokens[#tokens + 1] = { kind = "bool", val = true }
            elseif w == "false" or w == "no" then
                tokens[#tokens + 1] = { kind = "bool", val = false }
            else
                tokens[#tokens + 1] = { kind = "word", val = w }
            end
            i = j
        end
    end
    local idx = 1
    local function parse_block()
        local out = {}
        local list = {}
        while idx <= #tokens do
            local t = tokens[idx]
            if t.kind == "}" then idx = idx + 1; break end
            if t.kind == "{" then
                idx = idx + 1
                local sub = parse_block()
                for k, v in pairs(sub) do out[k] = v end
            else
                local key = tostring(t.val)
                idx = idx + 1
                local nxt = tokens[idx]
                if not nxt or nxt.kind == "}" then
                    list[#list + 1] = t.val
                elseif nxt.kind == "{" then
                    idx = idx + 1
                    local sub = parse_block()
                    if out[key] ~= nil then
                        if type(out[key]) ~= "table" or out[key]._is_list ~= true then
                            out[key] = { _is_list = true, out[key] }
                        end
                        out[key][#out[key] + 1] = sub
                    else
                        out[key] = sub
                    end
                elseif nxt.kind == "word" and tokens[idx + 1] and tokens[idx + 1].kind == "{" then
                    local sub_id = tostring(nxt.val)
                    idx = idx + 2
                    local sub = parse_block()
                    sub.id = sub.id or sub_id
                    sub.kind = sub.kind or key
                    list[#list + 1] = sub
                else
                    out[key] = nxt.val
                    idx = idx + 1
                end
            end
        end
        if #list > 0 and next(out) == nil then return list end
        if #list > 0 then out._items = list end
        return out
    end
    local parsed = parse_block()
    if type(parsed) == "table" and type(parsed.sh_props) == "table" then
        for k, v in pairs(parsed.sh_props) do
            if parsed[k] == nil then parsed[k] = v end
        end
    end
    return parsed
end

local function hydrate_props_json(tbl)
    if type(tbl) ~= "table" then return tbl end
    if type(tbl.abilities_json) == "string" and tbl.abilities == nil then
        tbl.abilities = decode_json(tbl.abilities_json)
    end
    if type(tbl.pages_json) == "string" and tbl.pages == nil then
        tbl.pages = decode_json(tbl.pages_json)
    end
    if type(tbl.stems_json) == "string" and tbl.stems == nil then
        tbl.stems = decode_json(tbl.stems_json)
    end
    if type(tbl.waves_json) == "string" and tbl.waves == nil then
        tbl.waves = decode_json(tbl.waves_json)
    end
    if type(tbl.restrict_json) == "string" and tbl.restrict == nil then
        tbl.restrict = decode_json(tbl.restrict_json)
    end
    return tbl
end

-- Cross-mod decl & sound resolution (own mod -> companion map mods -> stock DOOM).
local resolved_decl_cache = {}
local function strip_folder_prefix(raw)
    if type(raw) ~= "string" then return "" end
    local s = raw:gsub("\\", "/"):gsub("%.decl$", "")
    s = s:gsub("^mods/[^/]+/", "")
         :gsub("^entities/", "")
         :gsub("^effects/", "")
         :gsub("^environments/", "")
         :gsub("^sounds/", "")
         :gsub("^decls/[^/]+/", "")
    return s
end

local function resolve_runtime_decl(decl_type, raw_name)
    if type(raw_name) ~= "string" or raw_name == "" then return nil, false, nil end
    local cache_k = decl_type .. "|" .. raw_name
    local cached = resolved_decl_cache[cache_k]
    if cached then return cached.arg, cached.is_native, cached.full end

    local clean = strip_folder_prefix(raw_name)
    if type(decl) == "table" or type(decl) == "function" then
        local ok_own, d_own = pcall(decl, decl_type, clean)
        if ok_own and d_own then
            local full = (type(d_own.name) == "function" and d_own:name()) or clean
            resolved_decl_cache[cache_k] = { arg = clean, is_native = false, full = full }
            return clean, false, full
        end
        if type(decl) == "table" and type(decl.list) == "function" then
            local ok_list, names = pcall(decl.list, decl_type, { prefix = "mods/" })
            if ok_list and type(names) == "table" then
                local suffix = "/" .. clean:lower()
                for _, cand in ipairs(names) do
                    if type(cand) == "string" and cand:lower():sub(-#suffix) == suffix then
                        local arg = (type(native) == "function") and native(cand) or cand
                        resolved_decl_cache[cache_k] = { arg = arg, is_native = true, full = cand }
                        return arg, true, cand
                    end
                end
            end
        end
        if type(native) == "function" then
            local nat = native(clean)
            local ok_stock, d_stock = pcall(decl, decl_type, nat)
            if ok_stock and d_stock then
                resolved_decl_cache[cache_k] = { arg = nat, is_native = true, full = clean }
                return nat, true, clean
            end
        end
    end
    return raw_name, false, clean
end

local function play_cue_sound(raw_snd, where)
    if type(raw_snd) ~= "string" or raw_snd == "" or not audio then return false end
    local clean = strip_folder_prefix(raw_snd)
    if clean:find("%.wav$") and type(audio.play_wav) == "function" then
        local ok, id = pcall(audio.play_wav, raw_snd)
        if ok and id then return true end
    end
    local stem = clean:gsub("^play_", "")
    if type(decl) == "table" and type(decl.list) == "function" and type(audio.post_event) == "function" then
        local ok_list, names = pcall(decl.list, "sound", { prefix = "mods/" })
        if ok_list and type(names) == "table" then
            for _, sname in ipairs(names) do
                local salt, leaf = sname:match("^mods/([^/]+)/.-([^/]+)$")
                if salt and leaf then
                    local expected1 = (stem .. "_" .. salt):lower()
                    local expected2 = ("play_" .. stem .. "_" .. salt):lower()
                    if leaf:lower() == expected1 or leaf:lower() == expected2 then
                        local ev = leaf:lower():find("^play_") and leaf or ("play_" .. leaf)
                        local ok, pid = pcall(audio.post_event, ev)
                        if ok and pid then return true end
                    end
                end
            end
        end
    end
    if type(audio.post_event) == "function" then
        local ev = clean:find("^play_") and clean or ("play_" .. clean)
        local ok, pid = pcall(audio.post_event, ev)
        if ok and pid then return true end
    end
    if where and type(audio.play_at) == "function" then
        local ok = pcall(audio.play_at, clean, where)
        if ok then return true end
    end
    return false
end

local function play_cue_fx(raw_fx, pos_or_ent)
    if type(raw_fx) ~= "string" or raw_fx == "" or not render or type(render.play_effect) ~= "function" then
        return false
    end
    local arg = resolve_runtime_decl("fx", raw_fx)
    local where = pos_or_ent
    if type(pos_or_ent) == "userdata" or (type(pos_or_ent) == "table" and type(pos_or_ent.position) == "function") then
        local ok_p, p = pcall(pos_or_ent.position, pos_or_ent)
        if ok_p and p then where = p end
    end
    if where then
        pcall(render.play_effect, arg, where)
        return true
    end
    return false
end

-- Safe reflected health, armor, and speedScalar readers/writers (works on live DOOM 1-based reflection + mock players).
local function get_player_armor(ply)
    if type(ply) == "table" and type(ply.armor) == "function" then
        local ok, v = pcall(ply.armor, ply)
        if ok and type(v) == "number" then return v end
    end
    if type(ply.get) == "function" then
        local ok, v = pcall(ply.get, ply, "playerHealth.components[2].cur")
        if ok and type(v) == "number" then return v end
    end
    return 0
end

local function get_player_max_armor(ply)
    if type(ply) == "table" and type(ply.max_armor) == "function" then
        local ok, v = pcall(ply.max_armor, ply)
        if ok and type(v) == "number" then return v end
    end
    if type(ply.get) == "function" then
        local ok, v = pcall(ply.get, ply, "playerHealth.components[2].max")
        if ok and type(v) == "number" then return v end
    end
    return 100
end

local function get_player_drain_limits(ply)
    if type(ply.get) ~= "function" then return nil, nil end
    local ok_h, dh = pcall(ply.get, ply, "playerHealth.components[1].drainLimit")
    local ok_a, da = pcall(ply.get, ply, "playerHealth.components[2].drainLimit")
    return (ok_h and type(dh) == "number") and dh or nil, (ok_a and type(da) == "number") and da or nil
end

-- The engine drains health/armor above drainLimit (stock 100) back down each second; a demon pool
-- keeps its own ceiling as the drain limit so a 600 HP Marauder stays at 600.
local function set_player_drain_limits(ply, hp_limit, ar_limit)
    if type(ply.set) ~= "function" then return end
    if hp_limit ~= nil then pcall(ply.set, ply, "playerHealth.components[1].drainLimit", hp_limit) end
    if ar_limit ~= nil then pcall(ply.set, ply, "playerHealth.components[2].drainLimit", ar_limit) end
end

local function set_player_health_pool(ply, hp, max_hp, ar, max_ar)
    local is_tbl = (type(ply) == "table")
    if max_hp and max_hp > 0 then
        if is_tbl and type(ply.set_max_health) == "function" then pcall(ply.set_max_health, ply, max_hp) end
        if type(ply.set) == "function" then pcall(ply.set, ply, "playerHealth.components[1].max", max_hp) end
    end
    if hp ~= nil then
        local clamped_hp = math.max(1, hp)
        if type(ply.set) == "function" then
            local ok = pcall(ply.set, ply, "playerHealth.components[1].cur", clamped_hp)
            if not ok and type(ply.set_health) == "function" then pcall(ply.set_health, ply, clamped_hp) end
        elseif type(ply.set_health) == "function" then
            pcall(ply.set_health, ply, clamped_hp)
        end
    end
    if max_ar ~= nil then
        if is_tbl and type(ply.set_max_armor) == "function" then pcall(ply.set_max_armor, ply, max_ar) end
        if type(ply.set) == "function" then pcall(ply.set, ply, "playerHealth.components[2].max", math.max(0, max_ar)) end
    end
    if ar ~= nil then
        if is_tbl and type(ply.set_armor) == "function" then pcall(ply.set_armor, ply, ar) end
        if type(ply.set) == "function" then pcall(ply.set, ply, "playerHealth.components[2].cur", math.max(0, ar)) end
    end
end

local function get_player_speed_scale(ply)
    if type(ply) == "table" and type(ply.speed_scale) == "function" then
        local ok, v = pcall(ply.speed_scale, ply)
        if ok and type(v) == "number" then return v end
    end
    if type(ply.get) == "function" then
        local ok, v = pcall(ply.get, ply, "speedScalar")
        if ok and type(v) == "number" then return v end
    end
    return 1.0
end

local function set_player_speed_scale(ply, scale)
    local s = tonumber(scale) or 1.0
    if type(ply) == "table" and type(ply.set_speed_scale) == "function" then pcall(ply.set_speed_scale, ply, s) end
    if type(ply.set) == "function" then pcall(ply.set, ply, "speedScalar", s) end
end

local function prefix_anim(web_prefix, node)
    if type(node) ~= "string" or node == "" then return nil end
    if type(web_prefix) ~= "string" or web_prefix == "" then return node end
    if node:sub(1, #web_prefix) == web_prefix or node:sub(1, 8) == "animweb/" then
        return node
    end
    return web_prefix .. node
end

local function normalize_abilities(raw_list, web_prefix)
    local out = {}
    if type(raw_list) ~= "table" then return out end
    local function finish_ab(copy, fallback_id)
        copy.id = copy.id or fallback_id
        copy.slot = copy.slot or copy.button or copy.modifier or copy.trigger or copy.key or "primary"
        copy.cooldown = tonumber(copy.cooldown) or 0
        copy.charges = math.max(1, math.floor(tonumber(copy.charges) or 1))
        if copy.anim then copy.anim = prefix_anim(web_prefix, copy.anim) end
        return copy
    end
    if raw_list[1] ~= nil then
        for idx, ab in ipairs(raw_list) do
            if type(ab) == "table" then
                out[#out + 1] = finish_ab(copy_shallow(ab), "ability_" .. tostring(idx))
            end
        end
    else
        for k, ab in pairs(raw_list) do
            if type(ab) == "table" then
                out[#out + 1] = finish_ab(copy_shallow(ab), tostring(k))
            end
        end
        table.sort(out, function(a, b) return tostring(a.id) < tostring(b.id) end)
    end
    return out
end

local function normalize_spec(id, raw)
    assert(type(id) == "string" and id ~= "", "playable spec needs a non-empty string id")
    assert(type(raw) == "table", "playable spec needs a table")
    local cam = type(raw.camera) == "table" and raw.camera or {}
    local loco = type(raw.locomotion) == "table" and raw.locomotion or {}
    local web_prefix = type(loco.web_prefix) == "string" and loco.web_prefix or ""
    local spec = copy_shallow(raw)
    spec.id = id
    spec.kind = spec.kind or "demon"
    spec.label = spec.label or spec.name or id
    spec.avatar = spec.avatar or spec.puppet_def or "ai/demon/imp_coop"
    spec.health = tonumber(spec.health or spec.max_health) or 400
    spec.armor = tonumber(spec.armor or spec.max_armor) or 100
    spec.duration = tonumber(spec.duration) or 0
    spec.speed_scale = tonumber(spec.speed_scale) or 1.0
    spec.gravity_scale = tonumber(spec.gravity_scale or loco.gravity_scale) or 1.0
    spec.flight = (spec.flight == true) or (loco.flight == true)
    spec.demount_on_zero = (spec.health_policy ~= "kill_player") and (spec.demount_on_zero ~= false)
    spec.allow_manual_revert = (spec.allow_manual_revert ~= false)
    spec.revert_hold_s = tonumber(spec.revert_hold_s) or 0.45
    spec.cooldown = tonumber(spec.cooldown or spec.fire_interval) or 0.14
    spec.cool_rate = tonumber(spec.cool_rate or spec.cool_per_sec) or 0.25
    spec.sound = spec.sound or spec.fire_sound
    spec.camera = {
        mode = cam.mode or "third_person",
        distance = tonumber(cam.distance or cam.dist or spec.camera_distance) or 165,
        right = tonumber(cam.right or spec.camera_right) or 26,
        up = tonumber(cam.up or spec.camera_up) or 44,
        fov = tonumber(cam.fov or spec.fov) or 96,
        clip_padding = tonumber(cam.clip_padding or cam.wall_pad) or 14,
        pitch_min = tonumber(cam.pitch_min) or -65,
        pitch_max = tonumber(cam.pitch_max) or 65,
    }
    local anims = copy_shallow(type(spec.animations) == "table" and spec.animations or {})
    anims.idle = anims.idle or prefix_anim(web_prefix, loco.idle_node)
    anims.move = anims.move or prefix_anim(web_prefix, loco.run_node or loco.walk_node)
    anims.walk = anims.walk or prefix_anim(web_prefix, loco.walk_node)
    anims.sprint = anims.sprint or prefix_anim(web_prefix, loco.sprint_node)
    anims.block_idle = anims.block_idle or prefix_anim(web_prefix, loco.block_idle_node)
    anims.block_move = anims.block_move or prefix_anim(web_prefix, loco.block_move_node)
    spec.animations = anims
    spec.hud_theme = type(spec.hud_theme) == "string" and spec.hud_theme
        or (type(spec.hud) == "table" and spec.hud.theme)
        or ("playable_" .. id)
    spec.abilities = normalize_abilities(spec.abilities, web_prefix)
    return spec
end

-- Spawn a scripted-combat puppet actor cleanly across own, companion, or stock mods (no runtime create_decl).
local dynamic_puppets = {}
local function spawn_puppet_actor(spec, pos, yaw)
    if not entity or type(entity.spawn) ~= "function" then return nil end
    local avatar_ref = spec.avatar or "ai/demon/imp_coop"
    local puppet_candidates = { strip_folder_prefix(spec.id) .. "_puppet" }
    if type(spec.puppet_def) == "string" and spec.puppet_def ~= "" then
        local pclean = strip_folder_prefix(spec.puppet_def)
        if pclean ~= puppet_candidates[1] then
            puppet_candidates[#puppet_candidates + 1] = pclean
        end
    end

    for _, pdef in ipairs(puppet_candidates) do
        local ok_d, found = pcall(decl, "entityDef", pdef)
        if ok_d and found then
            local ok_s, spawned = pcall(entity.spawn, pdef, pos, yaw)
            if ok_s and spawned then return spawned end
        end
    end

    local resolved_arg = resolve_runtime_decl("entityDef", avatar_ref)
    local ok_direct, ent = pcall(entity.spawn, resolved_arg or avatar_ref, pos, yaw)
    if ok_direct and ent then return ent end
    return nil
end

local function configure_puppet_actor(puppet, ply)
    if not ent_exists(puppet) then return end
    if type(puppet.reclaim) == "function" then pcall(puppet.reclaim, puppet, true) end
    if type(puppet.stop) == "function" then pcall(puppet.stop, puppet) end
    if type(puppet.set_enemy) == "function" then pcall(puppet.set_enemy, puppet, nil, { clear = true }) end
    if type(puppet.set_solid) == "function" then pcall(puppet.set_solid, puppet, false) end
    if ply and type(ply.team) == "function" and type(puppet.set_team) == "function" then
        local ok_t, tm = pcall(ply.team, ply)
        if ok_t and tm then pcall(puppet.set_team, puppet, tm) end
    elseif type(puppet.set_team) == "function" then
        pcall(puppet.set_team, puppet, "TEAM_ONE")
    end
end

local function spawn_attachments(spec, puppet)
    local spawned = {}
    if type(spec.attachments) ~= "table" or not ent_exists(puppet) or not entity or type(entity.spawn) ~= "function" then
        return spawned
    end
    local pos = (type(puppet.position) == "function" and puppet:position()) or vec3(0, 0, 0)
    local yaw = (type(puppet.yaw) == "function" and puppet:yaw()) or 0
    for _, att in ipairs(spec.attachments) do
        if type(att) == "table" and (att.entity_def or att.model) then
            local target_def = att.entity_def or "prop/default"
            local resolved_arg = resolve_runtime_decl("entityDef", target_def)
            local ok_s, prop = pcall(entity.spawn, resolved_arg or target_def, pos, yaw)
            if ok_s and prop then
                local oriented = (att.oriented ~= false)
                local bound = false
                if att.tag and type(prop.bind_to_tag) == "function" then
                    local ok_b, b = pcall(prop.bind_to_tag, prop, puppet, att.tag, oriented)
                    bound = ok_b and b == true
                end
                if not bound and att.joint and type(prop.bind_to_joint) == "function" then
                    local ok_b, b = pcall(prop.bind_to_joint, prop, puppet, att.joint, oriented)
                    bound = ok_b and b == true
                end
                if not bound and type(prop.bind) == "function" then
                    pcall(prop.bind, prop, puppet, oriented)
                end
                spawned[#spawned + 1] = prop
            end
        end
    end
    return spawned
end

local function build_net_state(sess)
    local cd = {}
    for id, st in pairs(sess.ability_state) do
        cd[id] = {
            ready_at = st.ready_at or 0,
            charges = st.charges or 1,
            max_charges = st.max_charges or 1,
            active = st.active == true,
        }
    end
    local avatar_sid = nil
    if sess.avatar and type(sess.avatar.spawn_id) == "function" then
        local ok, sid = pcall(sess.avatar.spawn_id, sess.avatar)
        if ok then avatar_sid = sid end
    end
    local payload = {
        active = true,
        id = sess.spec.id,
        kind = sess.kind,
        label = sess.spec.label,
        hud_theme = sess.spec.hud_theme,
        hp = math.floor((sess.demon_hp or sess.spec.health or 100) + 0.5),
        max_hp = math.floor((sess.demon_max_hp or sess.spec.health or 100) + 0.5),
        armor = math.floor((sess.demon_armor or 0) + 0.5),
        max_armor = math.floor((sess.demon_max_armor or 0) + 0.5),
        ends_at = sess.ends_at or 0,
        heat = sess.heat or 0,
        overheated = sess.overheated == true,
        avatar_sid = avatar_sid,
        camera = sess.spec.camera,
        cooldowns = cd,
    }
    if type(sess.custom_net) == "table" then
        for k, v in pairs(sess.custom_net) do
            if k ~= "active" and k ~= "id" and k ~= "kind" and type(v) ~= "userdata" and type(v) ~= "function" then
                payload[k] = v
            end
        end
    end
    return payload
end

local function replicate_session(sess, force_send)
    local ply = sess.player
    if not ent_exists(ply) or type(ply.set_net_var) ~= "function" then return end
    local t = now_s()
    if not force_send and sess.last_net_push and (t - sess.last_net_push) < 0.08 then return end
    sess.last_net_push = t
    local payload = build_net_state(sess)
    pcall(ply.set_net_var, ply, "sh_playable", payload)
end

-- ---- Client-Realm Camera, 1P Hands, and HUD Presentation ----

local function ensure_client_hud_theme(spec)
    if not spec or not hud or type(hud.register_theme) ~= "function" then return end
    local theme_id = spec.hud_theme
    if not theme_id or theme_id == "default" or theme_id == "hidden" or theme_id == "minimal" then return end
    if client_state.registered_themes[theme_id] then return end
    local ok, h = pcall(hud.register_theme, theme_id, {
        virtual_size = { 1280, 720 },
        slots = {
            vitals = function(c)
                local p = client_state.payload
                if not p or not p.active then return end
                local x, y = c:anchor("bottom_left", 28, -96)
                local hp_frac = (p.max_hp and p.max_hp > 0) and clamp((p.hp or 0) / p.max_hp, 0, 1) or 1
                c:rect(x, y, 268, 64, { 0.05, 0.02, 0.02, 0.78 })
                c:outline(x, y, 268, 64, 1.5, { 0.95, 0.24, 0.16, 0.92 })
                c:text(x + 12, y + 8, tostring(p.label or p.id):upper(),
                    { scale = 0.95, color = { 1.0, 0.42, 0.24, 0.96 } })
                c:bar(x + 12, y + 32, 184, 14, hp_frac, { 0.92, 0.20, 0.14, 0.95 }, { 0.15, 0.05, 0.05, 0.75 })
                c:text(x + 206, y + 29, tostring(p.hp or 0), { scale = 1.05, color = { 1, 1, 1, 0.95 } })
                if (p.max_armor or 0) > 0 then
                    local ar_frac = clamp((p.armor or 0) / p.max_armor, 0, 1)
                    c:bar(x + 12, y + 50, 184, 6, ar_frac, { 0.98, 0.68, 0.18, 0.92 }, { 0.12, 0.10, 0.04, 0.7 })
                end
            end,
        },
    })
    if ok and h then client_state.registered_themes[theme_id] = h end
end

local function teardown_client_presentation(ply)
    if not client_state.active then return end
    local prev_watched = client_state.watched_ply
    client_state.active = false
    client_state.payload = nil
    client_state.spec_id = nil
    client_state.kind = nil

    if on and type(on.unhook) == "function" then
        pcall(on.unhook, "camera", CLIENT_CAM_KEY)
        pcall(on.unhook, "hud_paint", CLIENT_HUD_KEY)
    end
    if client_state.reticle then
        pcall(function() client_state.reticle:remove() end)
        client_state.reticle = nil
    end
    for _, ah in ipairs(client_state.ability_handles) do
        pcall(function() ah.remove() end)
    end
    client_state.ability_handles = {}
    if hud and type(hud.unsuppress) == "function" then
        pcall(hud.unsuppress, client_state.hud_owner)
    end
    if ui and type(ui.set_native_weapon_hud) == "function" then
        pcall(ui.set_native_weapon_hud, nil)
    end
    local target_ply = (ent_exists(ply) and ply)
        or (ent_exists(prev_watched) and prev_watched)
        or (player and type(player.local_player) == "function" and player.local_player())
        or nil
    if ent_exists(target_ply) then
        if type(target_ply.set_fp_hands) == "function" then
            pcall(target_ply.set_fp_hands, target_ply, true, { reason = 4, transition = 0 })
        end
        if type(target_ply.release_camera) == "function" then
            pcall(target_ply.release_camera, target_ply)
        end
    end
end

local function activate_client_presentation(ply, payload)
    client_state.payload = payload
    local pid = payload.id or payload.archetype
    local spec = (pid and (specs[pid] or vehicle_specs[pid] or turret_specs[pid] or M.spec_of(pid))) or {}
    if spec.id then ensure_client_hud_theme(spec) end

    if client_state.active and client_state.spec_id == pid then
        return
    end
    teardown_client_presentation()

    client_state.active = true
    client_state.spec_id = pid
    client_state.kind = payload.kind or payload.mode

    if ent_exists(ply) and type(ply.set_fp_hands) == "function" then
        pcall(ply.set_fp_hands, ply, false, { reason = 4, transition = 0 })
    end
    if hud and type(hud.suppress) == "function" then
        local hide = { "weaponinfo", "equipment" }
        if type(spec.hide_stock_hud) == "table" and #spec.hide_stock_hud > 0 then
            hide = {}
            for _, w in ipairs(spec.hide_stock_hud) do
                if type(w) == "string" then hide[#hide + 1] = w:lower() end
            end
        end
        pcall(hud.suppress, client_state.hud_owner, hide)
    end

    local ret_cfg = (type(spec.hud) == "table" and type(spec.hud.reticle) == "table") and spec.hud.reticle or {
        gap = 8,
        length = 12,
        thickness = 2,
        dot_radius = 2,
        color = { 0.96, 0.28, 0.18, 0.92 },
        hide_stock = true,
    }
    if hud and type(hud.reticle) == "function" and on and type(on.hud_paint) == "function" then
        local rspec = copy_shallow(ret_cfg)
        rspec.key = "playable:reticle"
        rspec.hide_stock = (rspec.hide_stock ~= false)
        local ok_r, rh = pcall(hud.reticle, rspec)
        if ok_r and rh then client_state.reticle = rh end
    end

    if hud and type(hud.register_ability) == "function" and type(spec.abilities) == "table" then
        for _, ab in ipairs(spec.abilities) do
            local ab_id = ab.id
            local ok_a, ah = pcall(hud.register_ability, "playable_" .. tostring(payload.id) .. "_" .. tostring(ab_id), function()
                local p = client_state.payload
                if not p or not p.active then return nil end
                local cd = p.cooldowns and p.cooldowns[ab_id]
                local t = now_s()
                local rem = cd and math.max(0, (cd.ready_at or 0) - t) or 0
                local dur = math.max(0.001, tonumber(ab.cooldown) or 1)
                return {
                    label = ab.label or ab_id,
                    icon = ab.icon,
                    charges = cd and cd.charges or ab.charges or 1,
                    max_charges = cd and cd.max_charges or ab.charges or 1,
                    ready = rem <= 0.01,
                    progress = rem <= 0.01 and 1.0 or clamp(1.0 - (rem / dur), 0, 1),
                }
            end)
            if ok_a and ah then client_state.ability_handles[#client_state.ability_handles + 1] = ah end
        end
    end

    if on and type(on.hud_paint) == "function" then
        on.hud_paint(CLIENT_HUD_KEY, function(h)
            local p = client_state.payload
            if not p or not p.active then return end
            local c = hud.canvas(h, { virtual_size = { 1280, 720 } })
            local x, y = c:anchor("bottom_right", -300, -108)
            c:rect(x, y, 272, 82, { 0.06, 0.02, 0.02, 0.76 })
            c:outline(x, y, 272, 82, 1.5, { 0.95, 0.26, 0.16, 0.9 })
            c:text(x + 12, y + 8, tostring(p.label or p.id):upper(),
                { scale = 0.92, color = { 1.0, 0.48, 0.24, 0.96 } })
            local hp_frac = (p.max_hp and p.max_hp > 0) and clamp((p.hp or 0) / p.max_hp, 0, 1) or 1
            c:bar(x + 12, y + 32, 186, 12, hp_frac, { 0.92, 0.22, 0.16, 0.95 }, { 0.16, 0.05, 0.05, 0.75 })
            c:text(x + 206, y + 28, tostring(p.hp or 0), { scale = 0.95, color = { 1, 1, 1, 0.95 } })
            if (p.ends_at or 0) > 0 then
                local rem = math.max(0, p.ends_at - now_s())
                c:text(x + 12, y + 54, string.format("TIME %.1fs", rem),
                    { scale = 0.82, color = { 1.0, 0.80, 0.35, 0.92 } })
            elseif p.kind == "turret" then
                local heat_pct = math.floor(clamp(p.heat or 0, 0, 1) * 100 + 0.5)
                c:text(x + 12, y + 54, p.overheated and "OVERHEAT" or ("HEAT " .. tostring(heat_pct) .. "%"),
                    { scale = 0.82, color = p.overheated and { 1, 0.2, 0.2, 1 } or { 0.7, 0.9, 1, 0.9 } })
            end
        end)
    end

    if on and type(on.camera) == "function" then
        pcall(on.camera, CLIENT_CAM_KEY, function(cam_ply, view)
            local p = client_state.payload
            if not p or not p.active then return nil end
            local lp = player and type(player.local_player) == "function" and player.local_player() or cam_ply
            if lp and cam_ply and not same_ent(cam_ply, lp) then return nil end

            local cam = p.camera or (spec and spec.camera) or { distance = 165, right = 26, up = 44, fov = 96, clip_padding = 14 }
            local base_pos = (view and view.origin)
                or (ent_exists(cam_ply) and type(cam_ply.position) == "function" and cam_ply:position())
                or vec3(0, 0, 0)
            local ang = (view and view.angles)
                or (ent_exists(cam_ply) and type(cam_ply.view_angles) == "function" and cam_ply:view_angles())
                or { pitch = 0, yaw = 0, roll = 0 }

            local fwd, right_v, up_v
            if physics and type(physics.angle_vectors) == "function" then
                local ok_av, f, r, u = pcall(physics.angle_vectors, ang)
                if ok_av and f then fwd, right_v, up_v = f, r, u end
            end
            if not fwd then
                local pr = math.rad(tonumber(ang.pitch) or 0)
                local yr = math.rad(tonumber(ang.yaw) or 0)
                local cp = math.cos(pr)
                fwd = vec3(cp * math.cos(yr), cp * math.sin(yr), -math.sin(pr))
                right_v = vec3(math.sin(yr), -math.cos(yr), 0)
                up_v = vec3(0, 0, 1)
            end

            local pivot = vec3(
                (base_pos.x or 0) + (up_v.x or 0) * (cam.up or 44),
                (base_pos.y or 0) + (up_v.y or 0) * (cam.up or 44),
                (base_pos.z or 0) + (up_v.z or 0) * (cam.up or 44)
            )
            local dist = tonumber(cam.distance or cam.dist) or 165
            local lat = tonumber(cam.right) or 26
            local desired = vec3(
                pivot.x - fwd.x * dist + right_v.x * lat,
                pivot.y - fwd.y * dist + right_v.y * lat,
                pivot.z - fwd.z * dist + right_v.z * lat
            )

            if physics and type(physics.trace) == "function" then
                local ok_tr, tr = pcall(physics.trace, pivot, desired, { ignore = cam_ply })
                if ok_tr and type(tr) == "table" and type(tr.fraction) == "number" and tr.fraction < 1.0 then
                    local pad = tonumber(cam.clip_padding or cam.wall_pad) or 14
                    local safe_f = math.max(0.12, tr.fraction - (pad / math.max(1.0, dist)))
                    desired = vec3(
                        pivot.x + (desired.x - pivot.x) * safe_f,
                        pivot.y + (desired.y - pivot.y) * safe_f,
                        pivot.z + (desired.z - pivot.z) * safe_f
                    )
                end
            end

            return {
                origin = desired,
                angles = ang,
                fov = clamp(tonumber(cam.fov) or 96, 30, 140),
                drawviewer = false,
            }
        end)
    end
end

local function handle_local_playable_var(ply, val)
    if type(val) == "table" and val.active == true then
        activate_client_presentation(ply, val)
    else
        teardown_client_presentation(ply)
    end
end

local function install_client_watcher()
    if client_installed then return end
    if not on or type(on.tick) ~= "function" then return end
    client_installed = true

    on.tick(CLIENT_TICK_KEY, function()
        local lp = player and type(player.local_player) == "function" and player.local_player() or nil
        if not ent_exists(lp) then
            if client_state.active then teardown_client_presentation() end
            return
        end
        local lp_key = ent_key(lp)
        if not is_client_realm() then
            client_state.watched_ply = lp
            client_state.watched_key = lp_key
            local psess = lp_key and sessions[lp_key] or nil
            if psess then
                handle_local_playable_var(lp, build_net_state(psess))
            elseif client_state.active then
                teardown_client_presentation(lp)
            end
            return
        end
        if client_state.watched_key ~= lp_key and type(on.net_var) == "function" then
            if client_state.net_hook then
                pcall(function() client_state.net_hook:remove() end)
                client_state.net_hook = nil
            end
            client_state.watched_ply = lp
            client_state.watched_key = lp_key
            local ok_h, nh = pcall(on.net_var, lp, "sh_playable", function(ent, val)
                if same_ent(ent, lp) then handle_local_playable_var(lp, val) end
            end)
            if ok_h and nh then client_state.net_hook = nh end
        end
        if type(lp.net_var) == "function" then
            local ok_v, val = pcall(lp.net_var, lp, "sh_playable")
            if ok_v then handle_local_playable_var(lp, val) end
        end
    end)

    if type(on.map_end) == "function" then
        on.map_end(function()
            teardown_client_presentation()
            if client_state.net_hook then
                pcall(function() client_state.net_hook:remove() end)
                client_state.net_hook = nil
            end
            client_state.watched_ply = nil
            client_state.watched_key = nil
        end)
    end
end

-- ---- Server-Realm Puppet Sync, Input Routing, Stock Weapon Inhibition & 11-Point Revert ----

local function set_puppet_anim_dedup(sess, anim_node, force_play, blend_s)
    local av = sess.avatar
    if not ent_exists(av) or type(anim_node) ~= "string" or anim_node == "" then return end
    if not force_play and sess.last_anim == anim_node then return end
    sess.last_anim = anim_node
    if force_play and type(av.force_animation) == "function" then
        pcall(av.force_animation, av, anim_node, blend_s or 0.08)
    elseif type(av.animation_state) == "function" then
        pcall(av.animation_state, av, anim_node)
    end
end

local function sync_puppet_to_carrier(sess, dt)
    local ply = sess.player
    local av = sess.avatar
    if not ent_exists(ply) or not ent_exists(av) then return end

    if sess.kind == "possess" and sess.possess_mode == "anchor" then
        -- Anchor mode: Marine carrier stays hidden/invulnerable at anchor_pos; camera/input drives possessed AI.
        if sess.anchor_pos and type(ply.set_position) == "function" then
            pcall(ply.set_position, ply, sess.anchor_pos)
        end
        local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }
        local target_yaw = tonumber(ang.yaw) or 0
        sess.puppet_yaw = lerp_yaw(sess.puppet_yaw or target_yaw, target_yaw, math.min(1.0, (dt or 0.016) * 18.0))
        if type(av.set_yaw) == "function" then pcall(av.set_yaw, av, sess.puppet_yaw) end
        return
    end

    if sess.kind == "turret" then
        -- Mounted turret: keep carrier seated at turret + seat_offset and clamp view angles to turret cone.
        local t_pos = (type(av.position) == "function" and av:position()) or sess.mount_origin
        local t_yaw = sess.base_yaw or ((type(av.yaw) == "function" and av:yaw()) or 0)
        if t_pos and type(ply.set_position) == "function" then
            local so = sess.seat_offset or vec3(0, 0, 0)
            pcall(ply.set_position, ply, vec3(t_pos.x + so.x, t_pos.y + so.y, t_pos.z + so.z))
        end
        local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or nil
        if ang then
            local yaw_lim = tonumber(sess.spec.yaw_limit) or 180
            local pmin = tonumber(sess.spec.pitch_limit_min) or -45
            local pmax = tonumber(sess.spec.pitch_limit_max) or 60
            local rel_yaw = wrap_deg((tonumber(ang.yaw) or t_yaw) - t_yaw)
            local clamped_rel = clamp(rel_yaw, -yaw_lim, yaw_lim)
            local clamped_pitch = clamp(tonumber(ang.pitch) or 0, pmin, pmax)
            local new_yaw = t_yaw + clamped_rel
            if (math.abs(clamped_rel - rel_yaw) > 0.05 or math.abs(clamped_pitch - (tonumber(ang.pitch) or 0)) > 0.05)
               and type(ply.set_view_angles) == "function" then
                pcall(ply.set_view_angles, ply, clamped_pitch, new_yaw, 0)
            end
            if type(av.set_yaw) == "function" then pcall(av.set_yaw, av, new_yaw) end
        end
        return
    end

    -- Standard playable_demon, vehicle, or tether-mode possess: puppet tracks carrier position & smoothed yaw.
    local pos = (type(ply.position) == "function" and ply:position()) or nil
    if pos and type(av.set_position) == "function" then
        pcall(av.set_position, av, pos)
    end
    local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or nil
    local target_yaw = (ang and tonumber(ang.yaw)) or ((type(ply.yaw) == "function" and ply:yaw()) or 0)
    sess.puppet_yaw = lerp_yaw(sess.puppet_yaw or target_yaw, target_yaw, math.min(1.0, (dt or 0.016) * 20.0))
    if type(av.set_yaw) == "function" then
        pcall(av.set_yaw, av, sess.puppet_yaw)
    end

    -- Drive locomotion animWeb state cleanly via animation_state (never play_animation).
    if pos and sess.last_pos then
        local dx = (pos.x or 0) - (sess.last_pos.x or 0)
        local dy = (pos.y or 0) - (sess.last_pos.y or 0)
        local horiz_spd = math.sqrt(dx * dx + dy * dy) / math.max(0.004, dt or 0.016)
        if not sess.action_lock_until or now_s() >= sess.action_lock_until then
            local anims = type(sess.spec.animations) == "table" and sess.spec.animations or {}
            if horiz_spd > 45.0 then
                if anims.move then set_puppet_anim_dedup(sess, anims.move, false) end
            else
                if anims.idle then set_puppet_anim_dedup(sess, anims.idle, false) end
            end
        end
    end
    sess.last_pos = pos and vec3(pos) or sess.last_pos
end

local function check_slot_name(cmd, slot_name)
    if not cmd or type(slot_name) ~= "string" then return false, false end
    local s = slot_name:lower()
    if s == "primary" or s == "attack1" or s == "fire" then
        return cmd:pressed("PRIMARY") or cmd:pressed("ATTACK1"), cmd:held("PRIMARY") or cmd:held("ATTACK1")
    elseif s == "secondary" or s == "altfire" or s == "alt" then
        return cmd:pressed("SECONDARY") or cmd:pressed("ALTFIRE"), cmd:held("SECONDARY") or cmd:held("ALTFIRE")
    elseif s == "melee" or s == "attack2" then
        local pr = cmd:pressed("MELEE") or cmd:pressed("ATTACK2")
        local hl = cmd:held("MELEE") or cmd:held("ATTACK2")
        if not pr and not hl and type(cmd.key_held) == "function" and cmd:key_held("F") then
            return false, true
        end
        return pr, hl
    elseif s == "equipment" or s == "quick_use" or s == "grenade" then
        local pr = cmd:pressed("EQUIPMENT") or cmd:pressed("QUICK_USE")
        local hl = cmd:held("EQUIPMENT") or cmd:held("QUICK_USE")
        if not pr and not hl and type(cmd.key_held) == "function"
           and (cmd:key_held("G") or cmd:key_held("CTRL")) then
            return false, true
        end
        return pr, hl
    elseif s == "dash" or s == "shift" or s == "sprint" then
        if type(cmd.pressed) == "function" and cmd:pressed("SPRINT") then
            return true, true
        end
        local kh = (type(cmd.key_held) == "function" and cmd:key_held("SHIFT")) or cmd:held("SPRINT")
        return false, kh == true
    elseif s == "ctrl" or s == "crouch" then
        local kh = type(cmd.key_held) == "function" and cmd:key_held("CTRL") or false
        return false, kh == true
    elseif s == "alt_key" then
        local kh = type(cmd.key_held) == "function" and cmd:key_held("ALT") or false
        return false, kh == true
    end
    if type(cmd.pressed) == "function" then
        local ok_p, pr = pcall(cmd.pressed, cmd, slot_name:upper())
        local ok_h, hl = pcall(cmd.held, cmd, slot_name:upper())
        if (ok_p and pr) or (ok_h and hl) then return ok_p and pr == true, ok_h and hl == true end
    end
    if type(cmd.key_held) == "function" then
        local ok, kh = pcall(cmd.key_held, cmd, slot_name:upper())
        if ok and kh then return false, true end
    end
    return false, false
end

local function check_slot_input(cmd, ab)
    if type(ab) ~= "table" then return check_slot_name(cmd, ab) end
    if type(ab.modifier) == "string" and ab.modifier ~= "" then
        local mp, mh = check_slot_name(cmd, ab.modifier)
        if mp or mh then return mp, mh end
    end
    if type(ab.button) == "string" and ab.button ~= "" then
        local bp, bh = check_slot_name(cmd, ab.button)
        if bp or bh then return bp, bh end
    end
    return check_slot_name(cmd, ab.slot)
end

local function make_ability_ctx(sess, ab)
    local ctx = {
        player = sess.player,
        avatar = sess.avatar,
        spec = sess.spec,
        session = sess,
        ability = ab,
        play_anim = function(anim_node, lock_s)
            sess.action_lock_until = now_s() + (tonumber(lock_s) or 0.45)
            set_puppet_anim_dedup(sess, anim_node, true, 0.06)
        end,
        play_sound = function(snd)
            return play_cue_sound(snd, sess.avatar or sess.player)
        end,
        play_fx = function(fx_name, where)
            return play_cue_fx(fx_name, where or sess.avatar or sess.player)
        end,
        swing = function(opts)
            local o = copy_shallow(opts or {})
            o.attacker = sess.player
            o.inflictor = sess.avatar or sess.player
            o.ignore = { sess.player, sess.avatar }
            return combat.swing(sess.player, o)
        end,
        dash = function(speed, up_boost)
            local ply = sess.player
            if not ent_exists(ply) or type(ply.add_impulse) ~= "function" then return false end
            local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }
            local yr = math.rad(tonumber(ang.yaw) or 0)
            local spd = tonumber(speed) or 820
            local imp = vec3(math.cos(yr) * spd, math.sin(yr) * spd, tonumber(up_boost) or 45)
            return ply:add_impulse(imp)
        end,
    }
    return setmetatable(ctx, { __index = sess })
end

local function trigger_ability(sess, ab, st, t, cmd)
    local ctx = make_ability_ctx(sess, ab)
    if type(ab.can_cast) == "function" and ab.can_cast(ctx, cmd) == false then
        return false
    end
    if ab.anim then ctx.play_anim(ab.anim, ab.anim_duration or 0.45) end
    if ab.sound then ctx.play_sound(ab.sound) end
    if ab.fx then ctx.play_fx(ab.fx) end

    local cb = ab.on_fire or ab.on_trigger or ab.on_start
    if type(cb) == "function" then
        cb(ctx, cmd)
    elseif ab.slot == "dash" or ab.kind == "dash" then
        ctx.dash(ab.speed or 820, ab.up_boost or 40)
    elseif ab.projectile and entity and type(entity.spawn) == "function" then
        local ply = sess.player
        local eye = nil
        if type(ply.position) == "function" then
            local p = ply:position()
            if p then eye = vec3((p.x or 0), (p.y or 0), (p.z or 0) + 68) end
        end
        eye = eye or vec3(0, 0, 0)
        local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }
        local proj_arg = resolve_runtime_decl("entityDef", ab.projectile)
        pcall(entity.spawn, proj_arg or ab.projectile, eye, tonumber(ang.yaw) or 0)
    elseif ab.damage and tonumber(ab.damage) and tonumber(ab.damage) > 0 then
        ctx.swing({ amount = tonumber(ab.damage), range = tonumber(ab.range) or 150, half_angle = 42 })
    end

    st.charges = math.max(0, (st.charges or 1) - 1)
    local cd = math.max(0, tonumber(ab.cooldown) or 0)
    if st.charges < st.max_charges and (st.recharge_at or 0) <= t then
        st.recharge_at = t + cd
    end
    st.ready_at = (st.charges > 0) and t or st.recharge_at
    sess.dirty_net = true
    return true
end

local STOCK_INHIBIT_BUTTONS = {
    "PRIMARY", "ATTACK1", "SECONDARY", "ALTFIRE", "MELEE", "ATTACK2",
    "EQUIPMENT", "QUICK_USE", "CHANGEWEAPON", "WEAP_NEXT", "WEAP_PREV",
    "WEAP_0", "WEAP_1", "WEAP_2", "WEAP_3", "WEAP_4", "WEAP_5",
    "WEAP_6", "WEAP_7", "WEAP_8", "WEAP_9",
}

local function inhibit_stock_weapons(cmd)
    if not cmd or type(cmd.clear_button) ~= "function" then return end
    for _, btn in ipairs(STOCK_INHIBIT_BUTTONS) do
        pcall(cmd.clear_button, cmd, btn)
    end
end

local function process_session_input(sess, cmd)
    local ply = sess.player
    local t = now_s()

    -- Turret dismount on USE/E press (after 0.25s debounce) or primary fire with heat & overheat gating.
    if sess.kind == "turret" then
        local use_pr = cmd:pressed("USE")
        local e_down = type(cmd.key_held) == "function" and cmd:key_held("E") == true or false
        local use_edge = use_pr or (e_down and not sess.use_was_held)
        sess.use_was_held = use_pr or e_down
        if (t - sess.started_at) > 0.25 and use_edge then
            if type(cmd.clear_button) == "function" then cmd:clear_button("USE") end
            inhibit_stock_weapons(cmd)
            M.revert(ply, "dismount")
            return
        end
        local firing = cmd:held("PRIMARY") or cmd:held("ATTACK1")
        if firing and not sess.overheated and t >= (sess.next_shot_at or 0) then
            local cd = math.max(0.05, tonumber(sess.spec.cooldown) or 0.14)
            sess.next_shot_at = t + cd
            sess.heat = clamp((sess.heat or 0) + (tonumber(sess.spec.heat_per_shot) or 0.12), 0, 1)
            if sess.heat >= 1.0 then
                sess.overheated = true
                if sess.turret_ent and type(sess.turret_ent.fire_output) == "function" then
                    pcall(sess.turret_ent.fire_output, sess.turret_ent, "OnOverheated", ply)
                end
            end
            if type(sess.spec.on_fire) == "function" then
                sess.spec.on_fire({ player = ply, turret = sess.avatar, session = sess })
            elseif sess.spec.projectile and entity and type(entity.spawn) == "function" then
                local pos = (sess.avatar and type(sess.avatar.position) == "function" and sess.avatar:position())
                    or ply:position()
                local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { yaw = 0 }
                local parg = resolve_runtime_decl("entityDef", sess.spec.projectile)
                pcall(entity.spawn, parg or sess.spec.projectile, pos, tonumber(ang.yaw) or 0)
            end
            if sess.spec.sound then play_cue_sound(sess.spec.sound, sess.avatar or ply) end
            sess.dirty_net = true
        end
        inhibit_stock_weapons(cmd)
        if type(cmd.clear_move) == "function" then cmd:clear_move() end
        return
    end

    -- Hold-RELOAD/R manual revert (default 0.45s).
    if sess.spec.allow_manual_revert then
        local rel_held = cmd:held("RELOAD") or (type(cmd.key_held) == "function" and cmd:key_held("R") == true)
        if rel_held then
            if type(cmd.clear_button) == "function" then cmd:clear_button("RELOAD") end
            sess.reload_hold_start = sess.reload_hold_start or t
            if (t - sess.reload_hold_start) >= (sess.spec.revert_hold_s or 0.45) then
                inhibit_stock_weapons(cmd)
                M.revert(ply, "manual")
                return
            end
        else
            sess.reload_hold_start = nil
        end
    end

    -- Anchor-mode possession steers the possessed AI directly from cmd.forward / cmd.right.
    if sess.kind == "possess" and sess.possess_mode == "anchor" and ent_exists(sess.avatar) then
        local fwd_in = clamp((tonumber(cmd.forward) or 0) / 127.0, -1.0, 1.0)
        local right_in = clamp((tonumber(cmd.right) or 0) / 127.0, -1.0, 1.0)
        if math.abs(fwd_in) > 0.05 or math.abs(right_in) > 0.05 then
            local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { yaw = 0 }
            local yr = math.rad(tonumber(ang.yaw) or 0)
            local step = (tonumber(sess.spec.move_speed) or 340.0) * 0.016
            local cur = (type(sess.avatar.position) == "function" and sess.avatar:position()) or vec3(0, 0, 0)
            local nx = cur.x + (math.cos(yr) * fwd_in + math.sin(yr) * right_in) * step
            local ny = cur.y + (math.sin(yr) * fwd_in - math.cos(yr) * right_in) * step
            if type(sess.avatar.set_position) == "function" then
                pcall(sess.avatar.set_position, sess.avatar, vec3(nx, ny, cur.z))
            end
        end
        if type(cmd.clear_move) == "function" then cmd:clear_move() end
    end

    -- Ability slots (instant, multi-charge, and hold/directional-shield).
    for _, ab in ipairs(sess.spec.abilities) do
        local st = sess.ability_state[ab.id]
        if st then
            local pressed, held = check_slot_input(cmd, ab)
            local edge_fire = pressed or (held and not st.was_held)
            st.was_held = held

            if ab.hold == true then
                local release_cb = ab.on_stop or ab.on_release
                if held and (st.active or (st.charges > 0 and t >= (st.ready_at or 0))) then
                    if not st.active then
                        st.active = true
                        st.started_at = t
                        sess.active_hold = ab
                        if ab.anim then set_puppet_anim_dedup(sess, ab.anim, true, 0.05) end
                        if type(ab.on_start) == "function" then ab.on_start(make_ability_ctx(sess, ab), cmd) end
                        sess.dirty_net = true
                    end
                    if type(ab.on_tick) == "function" then
                        ab.on_tick(make_ability_ctx(sess, ab), 0.016, cmd)
                    end
                    local max_hold = tonumber(ab.duration) or 0
                    if max_hold > 0 and (t - (st.started_at or t)) >= max_hold then
                        st.active = false
                        if sess.active_hold == ab then sess.active_hold = nil end
                        st.ready_at = t + (tonumber(ab.cooldown) or 0)
                        if type(release_cb) == "function" then release_cb(make_ability_ctx(sess, ab)) end
                        sess.dirty_net = true
                    end
                elseif st.active then
                    st.active = false
                    if sess.active_hold == ab then sess.active_hold = nil end
                    st.ready_at = t + (tonumber(ab.cooldown) or 0)
                    if type(release_cb) == "function" then release_cb(make_ability_ctx(sess, ab)) end
                    sess.dirty_net = true
                end
            elseif edge_fire and st.charges > 0 and (t >= (st.ready_at or 0) or st.charges >= 1) then
                if t >= (st.min_next_fire or 0) then
                    st.min_next_fire = t + 0.06
                    trigger_ability(sess, ab, st, t, cmd)
                end
            end
        end
    end

    -- Always inhibit stock Marine weapon firing, grenade throw, melee, and weapon switching while transformed.
    inhibit_stock_weapons(cmd)
end

-- Lossless 11-Point Marine Revert Contract (R-011 Section 2.1.4).
function M.revert(ply, reason)
    local key = ent_key(ply)
    local sess = key and sessions[key] or nil
    if not sess then return false end

    sessions[key] = nil
    last_revert_at[key] = now_s()
    prev_use_held[key] = true
    if sess.puppet_key then puppet_to_key[sess.puppet_key] = nil end
    if sess.turret_state then sess.turret_state.occupant = nil end

    local snap = sess.snapshot or {}
    local ply_ok = ent_exists(ply)
    local reason_str = tostring(reason or "manual")

    if ply_ok then
        -- 1. Skin restoration
        if snap.skin and type(ply.set_skin) == "function" then
            pcall(ply.set_skin, ply, snap.skin)
        elseif type(ply.reset_skin) == "function" then
            pcall(ply.reset_skin, ply)
        end
        -- 2. Opacity restoration
        if type(ply.set_opacity) == "function" then
            pcall(ply.set_opacity, ply, snap.opacity or 1.0)
        end
        -- 3. 1P Hands & viewmodel restoration (local host/solo viewer + replicated net_var nil for clients)
        local lp = player and type(player.local_player) == "function" and player.local_player() or nil
        if (not lp or same_ent(lp, ply)) and type(ply.set_fp_hands) == "function" then
            pcall(ply.set_fp_hands, ply, true, { reason = 4, transition = 0 })
        end
        -- 4. Active weapon & untouched 0x12 magazine restoration
        if snap.active_weapon and type(ply.active_weapon) == "function" and type(ply.select_weapon) == "function" then
            local ok_w, cur_w = pcall(ply.active_weapon, ply)
            if ok_w and cur_w ~= snap.active_weapon then
                pcall(ply.select_weapon, ply, snap.active_weapon)
            end
        end
        -- 5. Pre-transform Marine health & armor restoration
        if reason_str ~= "death" and reason_str ~= "disconnect" then
            set_player_health_pool(ply,
                math.max(1, snap.health or 100),
                snap.max_health or 100,
                snap.armor or 0,
                snap.max_armor or 100)
        end
        set_player_drain_limits(ply, snap.drain_hp, snap.drain_ar)
        -- 6. Invulnerability timer restoration
        if not snap.invulnerable and type(ply.set_invulnerable) == "function" then
            pcall(ply.set_invulnerable, ply, false)
        end
        -- 7. Movement mode, speedScalar, gravity vector & scale restoration
        if type(ply.set_move_type) == "function" then
            pcall(ply.set_move_type, ply, snap.move_type or "normal")
        end
        set_player_speed_scale(ply, snap.speed_scale or 1.0)
        if type(ply.set_gravity) == "function" then
            if snap.grav_vec then pcall(ply.set_gravity, ply, snap.grav_vec) end
            if snap.grav_scale ~= nil then pcall(ply.set_gravity, ply, snap.grav_scale) end
        end
        if sess.kind == "turret" and sess.dismount_pos and type(ply.set_position) == "function" then
            pcall(ply.set_position, ply, sess.dismount_pos)
        end
        -- 8. Decoupled body yaw & 3P anim restoration
        if type(ply.clear_body_yaw) == "function" then pcall(ply.clear_body_yaw, ply) end
        if type(ply.stop_third_person_anim) == "function" then pcall(ply.stop_third_person_anim, ply, 0) end
        -- 9 & 10. Camera & HUD restoration (clear sh_playable net var + local client teardown)
        if (not lp or same_ent(lp, ply)) and type(ply.release_camera) == "function" then
            pcall(ply.release_camera, ply)
        end
        if type(ply.set_net_var) == "function" then
            pcall(ply.set_net_var, ply, "sh_playable", nil)
        end
        if not lp or same_ent(lp, ply) then
            teardown_client_presentation(ply)
        end
    end

    -- 11. Puppet & bound attachment cleanup (or AI brain release on non-lethal possess end)
    if type(sess.attachments) == "table" then
        for _, att in ipairs(sess.attachments) do
            if ent_exists(att) and type(att.remove) == "function" then
                pcall(att.remove, att)
            end
        end
    end
    if ent_exists(sess.avatar) then
        if sess.kind == "possess" then
            if ent_alive(sess.avatar) then
                if sess.orig_ai_team and type(sess.avatar.set_team) == "function" then
                    pcall(sess.avatar.set_team, sess.avatar, sess.orig_ai_team)
                end
                if type(sess.avatar.set_solid) == "function" then pcall(sess.avatar.set_solid, sess.avatar, true) end
                if type(sess.avatar.release) == "function" then pcall(sess.avatar.release, sess.avatar, true) end
            end
        elseif sess.owns_avatar and type(sess.avatar.remove) == "function" then
            pcall(sess.avatar.remove, sess.avatar)
        end
    end

    if sess.spec and sess.spec.sound_exit and ply_ok then
        play_cue_sound(sess.spec.sound_exit, ply)
    end
    if sess.spec and sess.spec.fx_exit and ply_ok then
        play_cue_fx(sess.spec.fx_exit, ply)
    end
    if sess.source_node and ent_exists(sess.source_node) and type(sess.source_node.fire_output) == "function" then
        local out_pin = (sess.kind == "turret" or sess.kind == "vehicle") and "OnDismounted" or "OnReverted"
        pcall(sess.source_node.fire_output, sess.source_node, out_pin, ply)
    end
    if sess.spec and type(sess.spec.on_exit) == "function" then
        pcall(sess.spec.on_exit, sess, reason_str)
    end
    if sess.spec and type(sess.spec.on_revert) == "function" then
        pcall(sess.spec.on_revert, ply, reason_str, sess)
    end
    return true
end

local function apply_demon_damage(sess, amount, info, attacker)
    local dmg = tonumber(amount) or 0
    if dmg <= 0 then return 0 end

    local hit_tbl = type(info) == "table" and copy_shallow(info) or {}
    hit_tbl.amount = dmg
    hit_tbl.damage = dmg
    hit_tbl.attacker = attacker

    -- Custom directional shield / damage modifier callback (e.g. Marauder frontal shield).
    if sess.active_hold and type(sess.active_hold.on_damage) == "function" then
        local mod = sess.active_hold.on_damage(make_ability_ctx(sess, sess.active_hold), dmg, hit_tbl, attacker)
        if mod == false or mod == 0 then return 0 end
        if type(mod) == "number" then dmg = math.max(0, mod); hit_tbl.amount = dmg; hit_tbl.damage = dmg end
    elseif sess.active_hold and sess.active_hold.frontal_block_deg and attacker and ent_exists(attacker) then
        if type(sess.player.view_angle_to) == "function" then
            local ok_a, deg = pcall(sess.player.view_angle_to, sess.player, attacker, true)
            if ok_a and type(deg) == "number" and deg <= tonumber(sess.active_hold.frontal_block_deg) then
                return 0
            end
        end
    end
    if type(sess.spec.on_damage) == "function" then
        local mod = sess.spec.on_damage(sess, hit_tbl, attacker)
        if mod == false or mod == 0 then return 0 end
        if type(mod) == "number" then dmg = math.max(0, mod) end
    end
    if dmg <= 0 then return 0 end

    local ar_absorb = math.min(sess.demon_armor or 0, dmg * 0.6)
    sess.demon_armor = math.max(0, (sess.demon_armor or 0) - ar_absorb)
    local hp_loss = dmg - ar_absorb
    sess.demon_hp = (sess.demon_hp or 1) - hp_loss
    sess.dirty_net = true

    if sess.demon_hp <= 0 then
        sess.demon_hp = 0
        if sess.source_node and ent_exists(sess.source_node) and type(sess.source_node.fire_output) == "function" then
            pcall(sess.source_node.fire_output, sess.source_node, "OnDemonKilled", attacker or sess.player)
        end
        if sess.spec.demount_on_zero ~= false then
            M.revert(sess.player, "depleted")
            return 0
        end
    else
        set_player_health_pool(sess.player, sess.demon_hp, sess.demon_max_hp, sess.demon_armor, sess.demon_max_armor)
    end
    return dmg
end

local function tick_autonomous_turrets(dt)
    if not next(turret_states) then return end
    local t = now_s()
    for _, ts in pairs(turret_states) do
        local tent = ts.entity
        if ent_exists(tent) and ts.enabled ~= false and not ts.occupant and
           (ts.spec.mode == "autonomous" or ts.spec.mode == "hybrid") then
            ts.heat = math.max(0, (ts.heat or 0) - (tonumber(ts.spec.cool_rate) or 0.25) * dt)
            if ts.overheated and ts.heat <= 0.15 then ts.overheated = false end
            if not ts.overheated and t >= (ts.next_shot_at or 0) and entity and type(entity.all) == "function" then
                local tpos = (type(tent.position) == "function" and tent:position()) or nil
                if tpos then
                    local best, best_d = nil, tonumber(ts.spec.range) or 1200
                    for _, cand in ipairs(entity.all()) do
                        if cand ~= tent and ent_alive(cand) and type(cand.team) == "function" then
                            local ok_tm, ctm = pcall(cand.team, cand)
                            if ok_tm and ctm and ctm ~= (ts.spec.team or "TEAM_ONE") and ctm ~= "TEAM_NONE" then
                                local cpos = type(cand.position) == "function" and cand:position() or nil
                                if cpos then
                                    local dx, dy, dz = cpos.x - tpos.x, cpos.y - tpos.y, cpos.z - tpos.z
                                    local dist = math.sqrt(dx * dx + dy * dy + dz * dz)
                                    if dist < best_d then
                                        local deg = math.deg(math.atan(dy, dx))
                                        local rel = math.abs(wrap_deg(deg - (ts.base_yaw or 0)))
                                        if rel <= (tonumber(ts.spec.yaw_limit) or 180) then
                                            best, best_d = cand, dist
                                        end
                                    end
                                end
                            end
                        end
                    end
                    if best then
                        local bpos = best:position()
                        local aim_yaw = math.deg(math.atan(bpos.y - tpos.y, bpos.x - tpos.x))
                        if type(tent.set_yaw) == "function" then pcall(tent.set_yaw, tent, aim_yaw) end
                        ts.next_shot_at = t + math.max(0.08, tonumber(ts.spec.cooldown) or 0.25)
                        if ts.spec.projectile and type(entity.spawn) == "function" then
                            local parg = resolve_runtime_decl("entityDef", ts.spec.projectile)
                            pcall(entity.spawn, parg or ts.spec.projectile, tpos, aim_yaw)
                        end
                    end
                end
            end
        end
    end
end

local function install_server_hooks()
    if server_installed then return end
    install_client_watcher()
    if is_client_realm() or not on or type(on.tick) ~= "function" then return end
    server_installed = true

    local function block_if_transformed(ply)
        local key = ent_key(ply)
        if key and sessions[key] then return false end
        return nil
    end

    if type(on.weapon_fire) == "function" then
        on.weapon_fire("playable:inhibit_fire", function(ply) return block_if_transformed(ply) end)
    end
    if type(on.before_weapon_alt_fire) == "function" then
        on.before_weapon_alt_fire("playable:inhibit_alt", function(ply) return block_if_transformed(ply) end)
    end
    if type(on.before_melee) == "function" then
        on.before_melee("playable:inhibit_melee", function(ply) return block_if_transformed(ply) end)
    end
    if type(on.before_throw_item) == "function" then
        on.before_throw_item("playable:inhibit_throw", function(ply) return block_if_transformed(ply) end)
    end
    if type(on.before_player_equipment) == "function" then
        on.before_player_equipment("playable:inhibit_equip", function(ply) return block_if_transformed(ply) end)
    end
    if type(on.before_weapon_holster) == "function" then
        on.before_weapon_holster("playable:inhibit_holster", function(ply) return block_if_transformed(ply) end)
    end

    local function find_bound_playable(ent)
        if not ent_exists(ent) then return nil, nil end
        local raw_def = ent_def_name(ent) or ""
        if raw_def == "" then return nil, nil end
        local clean = strip_folder_prefix(raw_def)
        local ts = turret_specs[raw_def] or turret_specs[clean]
        if not ts then
            for k, v in pairs(turret_specs) do
                local kc = strip_folder_prefix(k)
                if kc ~= "" and (clean == kc or raw_def:find(kc, 1, true)) then
                    ts = v
                    break
                end
            end
        end
        if ts and (ts.mode == "mountable" or ts.mode == "hybrid") then
            return "turret", ts
        end
        local ab = archetype_bindings[clean]
        if not ab then
            for k, v in pairs(archetype_bindings) do
                if k ~= "" and (clean == k or raw_def:find(k, 1, true)) then
                    ab = v
                    break
                end
            end
        end
        if ab then
            return (ab.kind == "turret" and "turret" or "transform"), ab
        end
        return nil, nil
    end

    local function try_use_playable_prop(ply)
        if not ent_exists(ply) or not entity or type(entity.all) ~= "function" then return false end
        if not next(turret_specs) and not next(archetype_bindings) then return false end
        local ppos = type(ply.position) == "function" and ply:position() or nil
        if not ppos then return false end
        local ang = (type(ply.view_angles) == "function" and ply:view_angles())
            or { pitch = 0, yaw = (type(ply.yaw) == "function" and ply:yaw()) or 0 }
        local yr = math.rad(tonumber(ang.yaw) or 0)
        local fx, fy = math.cos(yr), math.sin(yr)

        local best_ent, best_action, best_spec, best_score = nil, nil, nil, 1e9
        for _, cand in ipairs(entity.all()) do
            if not same_ent(cand, ply) then
                local act, sp = find_bound_playable(cand)
                if act and sp and type(cand.position) == "function" then
                    local cpos = cand:position()
                    if cpos then
                        local dx, dy, dz = (cpos.x or 0) - (ppos.x or 0), (cpos.y or 0) - (ppos.y or 0), (cpos.z or 0) - (ppos.z or 0)
                        local planar = math.sqrt(dx * dx + dy * dy)
                        if planar <= 140.0 and math.abs(dz) <= 110.0 then
                            local cos_a = (planar > 1e-3) and ((dx * fx + dy * fy) / planar) or 1.0
                            if planar <= 78.0 or cos_a >= 0.30 then
                                local score = planar - (cos_a * 24.0)
                                if score < best_score then
                                    best_ent, best_action, best_spec, best_score = cand, act, sp, score
                                end
                            end
                        end
                    end
                end
            end
        end
        if not best_ent then return false end
        if best_action == "turret" then
            return M.mount_turret(ply, best_ent, merge_tables(best_spec, { source_node = best_ent })) ~= nil
        end
        return M.transform(ply, best_spec.id, { source_node = best_ent }) ~= nil
    end

    if type(on.before_player_input) == "function" then
        on.before_player_input(SERVER_INPUT_KEY, function(ply, cmd)
            local key = ent_key(ply)
            local sess = key and sessions[key] or nil
            if sess then
                prev_use_held[key] = cmd:pressed("USE") or (type(cmd.key_held) == "function" and cmd:key_held("E") == true)
                process_session_input(sess, cmd)
            elseif key then
                local use_pr = cmd:pressed("USE")
                local e_down = type(cmd.key_held) == "function" and cmd:key_held("E") == true or false
                local use_edge = use_pr or (e_down and not prev_use_held[key])
                prev_use_held[key] = use_pr or e_down
                if use_edge and try_use_playable_prop(ply) then
                    if type(cmd.clear_button) == "function" then cmd:clear_button("USE") end
                end
            end
        end)
    end

    if type(on.before_damage) == "function" then
        on.before_damage("playable:damage_intercept", function(victim, info)
            local vkey = ent_key(victim)
            if not vkey then return nil end
            local sess = sessions[vkey]
            local from_puppet = false
            if not sess and puppet_to_key[vkey] then
                sess = sessions[puppet_to_key[vkey]]
                from_puppet = true
            end
            if not sess then return nil end

            local amt = (type(info) == "table" and tonumber(info.amount or info.damage)) or tonumber(info) or 0
            local attacker = type(info) == "table" and info.attacker or nil
            if attacker and (same_ent(attacker, sess.player) or same_ent(attacker, sess.avatar)) then
                return false
            end
            apply_demon_damage(sess, amt, info, attacker)
            if from_puppet or sess.spec.demount_on_zero ~= false then
                return false
            end
            return nil
        end)
    end

    -- Mandatory lifecycle cleanup: disconnect, kill, respawn, and map_end.
    if type(on.peer_leave) == "function" then
        on.peer_leave("playable:peer_leave", function(peer)
            local ply = peer and type(peer.player) == "function" and peer:player() or nil
            if ply then
                M.revert(ply, "disconnect")
            end
            local peer_slot = peer and type(peer.slot) == "function" and peer:slot() or nil
            for _, sess in pairs(copy_shallow(sessions)) do
                if not ent_exists(sess.player) or (peer_slot ~= nil and sess.slot == peer_slot) then
                    M.revert(sess.player, "disconnect")
                end
            end
        end)
    end

    if type(on.peer_join) == "function" then
        on.peer_join("playable:peer_join_sync", function()
            for _, sess in pairs(sessions) do
                replicate_session(sess, true)
            end
        end)
    end

    if type(on.kill) == "function" then
        on.kill("playable:kill_cleanup", function(victim)
            local vkey = ent_key(victim)
            if not vkey then return end
            if sessions[vkey] then
                M.revert(victim, "death")
            elseif puppet_to_key[vkey] then
                local owner_sess = sessions[puppet_to_key[vkey]]
                if owner_sess then M.revert(owner_sess.player, "host_killed") end
            end
        end)
    end

    if type(on.player_spawn) == "function" then
        on.player_spawn("playable:spawn_cleanup", function(ply)
            local key = ent_key(ply)
            if key and sessions[key] then
                M.revert(ply, "respawn")
            end
        end)
    end

    if type(on.map_end) == "function" then
        on.map_end(function()
            for _, sess in pairs(copy_shallow(sessions)) do
                M.revert(sess.player, "map_end")
            end
            sessions = {}
            puppet_to_key = {}
            turret_states = {}
            last_revert_at = {}
            prev_use_held = {}
            last_prox_scan_at = 0
            dynamic_puppets = {}
            resolved_decl_cache = {}
        end)
    end

    local last_t = now_s()
    on.tick(SERVER_TICK_KEY, function()
        local t = now_s()
        local dt = math.max(0.001, math.min(0.1, t - last_t))
        last_t = t

        for _, sess in pairs(copy_shallow(sessions)) do
            if not ent_exists(sess.player) or not ent_alive(sess.player) then
                M.revert(sess.player, "disconnect")
            elseif sess.kind == "possess" and (not ent_exists(sess.avatar) or not ent_alive(sess.avatar)) then
                M.revert(sess.player, "host_killed")
            elseif sess.ends_at and sess.ends_at > 0 and t >= sess.ends_at then
                M.revert(sess.player, "expired")
            else
                -- Recharge multi-charge abilities & cool down mounted turrets.
                for _, ab in ipairs(sess.spec.abilities) do
                    local st = sess.ability_state[ab.id]
                    if st and st.charges < st.max_charges and (st.recharge_at or 0) > 0 and t >= st.recharge_at then
                        st.charges = st.charges + 1
                        if st.charges < st.max_charges then
                            st.recharge_at = t + math.max(0.05, tonumber(ab.cooldown) or 1)
                        else
                            st.recharge_at = 0
                        end
                        st.ready_at = t
                        sess.dirty_net = true
                    end
                end
                if sess.kind == "turret" and (sess.heat or 0) > 0 then
                    sess.heat = math.max(0, sess.heat - (tonumber(sess.spec.cool_rate) or 0.25) * dt)
                    if sess.overheated and sess.heat <= 0.15 then
                        sess.overheated = false
                    end
                    sess.dirty_net = true
                end

                sync_puppet_to_carrier(sess, dt)
                if type(sess.spec.on_tick) == "function" then
                    sess.spec.on_tick(sess, dt)
                end
                if sess.dirty_net then
                    sess.dirty_net = false
                    replicate_session(sess, false)
                end
            end
        end

        -- Generalized idProp_Coop proximity contact scan (~10 Hz) for bound demon runes & vehicles.
        if next(archetype_bindings) ~= nil and (t - last_prox_scan_at) >= 0.10
           and player and type(player.all) == "function"
           and entity and type(entity.all) == "function" then
            last_prox_scan_at = t
            local world_ents = nil
            for _, ply in ipairs(player.all()) do
                local pkey = ent_key(ply)
                if pkey and not sessions[pkey] and ent_alive(ply)
                   and (t - (last_revert_at[pkey] or -99.0)) >= 2.0
                   and type(ply.position) == "function" then
                    local ppos = ply:position()
                    if ppos then
                        world_ents = world_ents or entity.all()
                        for _, cand in ipairs(world_ents) do
                            if not same_ent(cand, ply) and ent_exists(cand) and type(cand.position) == "function" then
                                local act, sp = find_bound_playable(cand)
                                if act == "transform" and sp and sp.kind ~= "turret" then
                                    local cpos = cand:position()
                                    if cpos then
                                        local dx = (cpos.x or 0) - (ppos.x or 0)
                                        local dy = (cpos.y or 0) - (ppos.y or 0)
                                        local dz = math.abs((cpos.z or 0) - (ppos.z or 0))
                                        if (dx * dx + dy * dy) <= (80.0 * 80.0) and dz <= 96.0 then
                                            M.transform(ply, sp.id, { source_node = cand })
                                            break
                                        end
                                    end
                                end
                            end
                        end
                    end
                end
            end
        end

        tick_autonomous_turrets(dt)
    end)
end

-- ---- Public Playable SDK Surface ----

function M.spec_of(decl_or_ent)
    if not decl_or_ent then return nil end
    if type(decl_or_ent) == "string" then
        local clean = strip_folder_prefix(decl_or_ent)
        if specs[decl_or_ent] then return copy_shallow(specs[decl_or_ent]) end
        if specs[clean] then return copy_shallow(specs[clean]) end
        if turret_specs[decl_or_ent] then return copy_shallow(turret_specs[decl_or_ent]) end
        if turret_specs[clean] then return copy_shallow(turret_specs[clean]) end
        if vehicle_specs[decl_or_ent] then return copy_shallow(vehicle_specs[decl_or_ent]) end
        if vehicle_specs[clean] then return copy_shallow(vehicle_specs[clean]) end
        if archetype_bindings[clean] then return copy_shallow(archetype_bindings[clean]) end

        if type(read_data) == "function" then
            local paths = {
                decl_or_ent:find("%.decl$") and decl_or_ent or (decl_or_ent .. ".decl"),
                "entities/" .. clean .. ".decl",
            }
            for _, p in ipairs(paths) do
                local ok_r, raw = pcall(read_data, p)
                if ok_r and type(raw) == "string" and raw ~= "" then
                    local parsed = parse_sdk_decl_text(raw)
                    if parsed then return hydrate_props_json(parsed) end
                end
            end
        end
        return nil
    end

    local bag = {}
    if type(decl_or_ent.node_props) == "function" then
        local ok_np, np = pcall(decl_or_ent.node_props, decl_or_ent)
        if ok_np and type(np) == "table" then bag = merge_tables(bag, np) end
    end
    if type(decl_or_ent.sh_props) == "function" then
        local ok_sp, sp = pcall(decl_or_ent.sh_props, decl_or_ent)
        if ok_sp and type(sp) == "table" then bag = merge_tables(bag, sp) end
    end
    hydrate_props_json(bag)
    local dname = ent_def_name(decl_or_ent)
    if type(dname) == "string" then
        local base = M.spec_of(dname)
        if base then bag = merge_tables(base, bag) end
    end
    return next(bag) ~= nil and bag or nil
end

function M.register(id, spec)
    local norm = normalize_spec(id, spec)
    specs[id] = norm
    specs[strip_folder_prefix(id)] = norm
    install_client_watcher()
    return norm
end

function M.register_vehicle(id, spec)
    local raw = copy_shallow(spec or {})
    raw.kind = "vehicle"
    local norm = normalize_spec(id, raw)
    vehicle_specs[id] = norm
    vehicle_specs[strip_folder_prefix(id)] = norm
    specs[id] = norm
    install_client_watcher()
    return norm
end

function M.register_turret(id, spec)
    local raw = copy_shallow(spec or {})
    raw.kind = "turret"
    raw.mode = raw.mode or "mountable"
    raw.yaw_limit = tonumber(raw.yaw_limit) or 75
    if type(raw.pitch_limit) == "table" then
        raw.pitch_limit_min = tonumber(raw.pitch_limit[1] or raw.pitch_limit.min) or -35
        raw.pitch_limit_max = tonumber(raw.pitch_limit[2] or raw.pitch_limit.max) or 60
    else
        local pl = tonumber(raw.pitch_limit) or 45
        raw.pitch_limit_min = tonumber(raw.pitch_limit_min) or -pl
        raw.pitch_limit_max = tonumber(raw.pitch_limit_max) or pl
    end
    local norm = normalize_spec(id, raw)
    turret_specs[id] = norm
    turret_specs[strip_folder_prefix(id)] = norm
    install_server_hooks()

    local clean = strip_folder_prefix(id)
    if not is_client_realm() and on and type(on.spawn) == "function" then
        pcall(on.spawn, clean, function(ent)
            local tkey = ent_key(ent)
            if tkey then
                turret_states[tkey] = {
                    entity = ent,
                    spec = norm,
                    enabled = true,
                    base_yaw = (type(ent.yaw) == "function" and ent:yaw()) or 0,
                    heat = 0,
                    overheated = false,
                }
            end
        end)
    end
    if not is_client_realm() and on and type(on.player_use) == "function" then
        on.player_use("playable:turret_use:" .. clean, function(ply, used_ent)
            if not ent_exists(used_ent) then return end
            local def = ent_def_name(used_ent) or ""
            if (strip_folder_prefix(def) == clean or def:find(clean, 1, true)) and
               (norm.mode == "mountable" or norm.mode == "hybrid") then
                if M.is_transformed(ply) then M.revert(ply, "dismount")
                else M.mount_turret(ply, used_ent, norm) end
            end
        end)
    end
    return norm
end

function M.bind_archetype(decl_name, target_or_overrides)
    assert(type(decl_name) == "string" and decl_name ~= "", "playable.bind_archetype needs a decl_name")
    local clean = strip_folder_prefix(decl_name)
    local reg
    local kind
    if type(target_or_overrides) == "string" and target_or_overrides ~= "" then
        local tid = strip_folder_prefix(target_or_overrides)
        reg = specs[target_or_overrides] or specs[tid]
            or turret_specs[target_or_overrides] or turret_specs[tid]
            or vehicle_specs[target_or_overrides] or vehicle_specs[tid]
        if not reg then
            local authored = M.spec_of(decl_name) or {}
            reg = M.register(tid, authored)
        end
        kind = reg.kind or "demon"
    else
        local authored = M.spec_of(decl_name) or {}
        local merged = merge_tables(authored, target_or_overrides or {})
        kind = merged.archetype_kind or merged.type or merged.kind or "playable_demon"
        local id = merged.id or clean
        if kind == "turret" then
            reg = M.register_turret(id, merged)
        elseif kind == "vehicle" then
            reg = M.register_vehicle(id, merged)
        else
            reg = M.register(id, merged)
        end
    end
    archetype_bindings[clean] = reg

    local function matches_bound_ent(ent)
        local edef = ent_def_name(ent) or ""
        return strip_folder_prefix(edef) == clean or edef:find(clean, 1, true) ~= nil
    end

    install_server_hooks()
    if not is_client_realm() and on then
        if type(on.player_use) == "function" then
            on.player_use("playable:bind_use:" .. clean, function(ply, used_ent)
                if not ent_exists(used_ent) or not matches_bound_ent(used_ent) then return end
                if kind == "turret" then
                    M.mount_turret(ply, used_ent, merge_tables(reg, { source_node = used_ent }))
                else
                    M.transform(ply, reg.id, { source_node = used_ent })
                end
            end)
        end
        if kind ~= "turret" and type(on.touch) == "function" then
            pcall(on.touch, "idProp_Coop", function(ent, toucher)
                if not ent_exists(ent) or not ent_exists(toucher) then return end
                if type(toucher.is_player) == "function" and not toucher:is_player() then return end
                if matches_bound_ent(ent) and not M.is_transformed(toucher) then
                    M.transform(toucher, reg.id, { source_node = ent })
                end
            end)
        end
        if type(on.node_input) == "function" then
            on.node_input(clean, "TransformPlayer", function(node, activator)
                local target = (activator and type(activator.is_player) == "function" and activator:is_player())
                    and activator
                    or (player and type(player.all) == "function" and player.all()[1])
                if target then M.transform(target, reg.id, { source_node = node }) end
            end)
            on.node_input(clean, "MountPlayer", function(node, activator)
                local target = (activator and type(activator.is_player) == "function" and activator:is_player())
                    and activator
                    or (player and type(player.all) == "function" and player.all()[1])
                if target then
                    if kind == "turret" then M.mount_turret(target, node, reg)
                    else M.transform(target, reg.id, { source_node = node }) end
                end
            end)
            on.node_input(clean, "RevertPlayer", function(_, activator)
                if activator and M.is_transformed(activator) then M.revert(activator, "logic_pin") end
            end)
            on.node_input(clean, "DismountPlayer", function(_, activator)
                if activator and M.is_transformed(activator) then M.revert(activator, "logic_pin") end
            end)
        end
    end
    return reg
end

local function capture_marine_snapshot(ply)
    local loaded, cap, res = nil, nil, nil
    if type(ply.weapon_magazine) == "function" then
        local ok_m, l, c, r = pcall(ply.weapon_magazine, ply)
        if ok_m then loaded, cap, res = l, c, r end
    end
    local gvec, gscale = nil, nil
    if type(ply.gravity) == "function" then
        local ok_g, gv, gs = pcall(ply.gravity, ply)
        if ok_g then gvec, gscale = gv, gs end
    end
    return {
        skin = type(ply.skin) == "function" and select(2, pcall(ply.skin, ply)) or nil,
        opacity = (type(ply.opacity) == "function" and select(2, pcall(ply.opacity, ply))) or 1.0,
        active_weapon = type(ply.active_weapon) == "function" and select(2, pcall(ply.active_weapon, ply)) or nil,
        mag_loaded = loaded,
        mag_capacity = cap,
        mag_reserve = res,
        weapon_ammo = type(ply.weapon_ammo) == "function" and select(2, pcall(ply.weapon_ammo, ply)) or nil,
        health = (type(ply.health) == "function" and select(2, pcall(ply.health, ply))) or 100,
        max_health = (type(ply.max_health) == "function" and select(2, pcall(ply.max_health, ply))) or 100,
        armor = get_player_armor(ply),
        max_armor = get_player_max_armor(ply),
        invulnerable = type(ply.is_invulnerable) == "function" and select(2, pcall(ply.is_invulnerable, ply)) == true or false,
        move_type = (type(ply.move_type) == "function" and select(2, pcall(ply.move_type, ply))) or "normal",
        speed_scale = get_player_speed_scale(ply),
        grav_vec = gvec,
        grav_scale = gscale,
        drain_hp = select(1, get_player_drain_limits(ply)),
        drain_ar = select(2, get_player_drain_limits(ply)),
    }
end

function M.transform(ply, id, opts)
    assert(ply ~= nil, "playable.transform needs a player")
    if is_client_realm() then return nil, "server_only" end
    install_server_hooks()

    local spec = (type(id) == "table" and normalize_spec(id.id or "inline", id))
        or specs[id]
        or specs[strip_folder_prefix(tostring(id))]
    if not spec and type(id) == "string" then
        local authored = M.spec_of(id)
        if authored then spec = M.register(strip_folder_prefix(id), authored) end
    end
    assert(spec ~= nil, "playable.transform unknown playable spec: " .. tostring(id))

    if M.is_transformed(ply) then
        M.revert(ply, "retransform")
    end

    opts = opts or {}
    if opts.puppet_def and not spec.puppet_def then
        spec = copy_shallow(spec)
        spec.puppet_def = opts.puppet_def
        spec.avatar = opts.puppet_def
    end
    local snap = capture_marine_snapshot(ply)
    local pos = (type(ply.position) == "function" and ply:position()) or vec3(0, 0, 0)
    local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }
    local yaw = tonumber(ang.yaw) or ((type(ply.yaw) == "function" and ply:yaw()) or 0)

    local puppet = opts.avatar_entity
    local owns_avatar = false
    if not ent_exists(puppet) then
        puppet = spawn_puppet_actor(spec, pos, yaw)
        owns_avatar = ent_exists(puppet)
    end
    if ent_exists(puppet) then
        configure_puppet_actor(puppet, ply)
    end
    local attachments = spawn_attachments(spec, puppet)

    -- Hide authoritative Marine carrier and apply demon/vehicle combat & movement tuning.
    if type(ply.set_opacity) == "function" then pcall(ply.set_opacity, ply, 0.0) end
    local dur = tonumber(opts.duration) or spec.duration or 0
    local hp = tonumber(opts.health) or spec.health
    local ar = tonumber(opts.armor) or spec.armor
    set_player_health_pool(ply, hp, hp, ar, ar)
    set_player_drain_limits(ply, hp, ar)

    if spec.flight or spec.move_type == "noclip" then
        if type(ply.set_move_type) == "function" then pcall(ply.set_move_type, ply, "noclip") end
    end
    if spec.speed_scale and spec.speed_scale ~= 1.0 then
        set_player_speed_scale(ply, spec.speed_scale)
    end
    if spec.gravity_scale and spec.gravity_scale ~= 1.0 and type(ply.set_gravity) == "function" then
        pcall(ply.set_gravity, ply, spec.gravity_scale)
    end

    local t = now_s()
    local ab_state = {}
    for _, ab in ipairs(spec.abilities) do
        ab_state[ab.id] = {
            charges = ab.charges or 1,
            max_charges = ab.charges or 1,
            ready_at = 0,
            recharge_at = 0,
            active = false,
            was_held = false,
        }
    end

    local key = ent_key(ply)
    local pkey = ent_exists(puppet) and ent_key(puppet) or nil
    local slot = type(ply.slot) == "function" and select(2, pcall(ply.slot, ply)) or nil
    local sess = {
        key = key,
        slot = slot,
        kind = spec.kind or "demon",
        player = ply,
        avatar = puppet,
        puppet_key = pkey,
        owns_avatar = owns_avatar,
        attachments = attachments,
        spec = spec,
        snapshot = snap,
        started_at = t,
        ends_at = (dur > 0) and (t + dur) or 0,
        demon_hp = hp,
        demon_max_hp = hp,
        demon_armor = ar,
        demon_max_armor = ar,
        puppet_yaw = yaw,
        last_pos = vec3(pos),
        ability_state = ab_state,
        source_node = opts.source_node or opts.rune,
        dirty_net = false,
    }
    sessions[key] = sess
    if pkey then puppet_to_key[pkey] = key end

    if spec.animations and spec.animations.idle then
        set_puppet_anim_dedup(sess, spec.animations.idle, false)
    end
    if spec.sound_enter then play_cue_sound(spec.sound_enter, puppet or ply) end
    if spec.fx_enter then play_cue_fx(spec.fx_enter, puppet or ply) end

    replicate_session(sess, true)
    local lp = player and type(player.local_player) == "function" and player.local_player() or nil
    if not lp or same_ent(lp, ply) then
        handle_local_playable_var(ply, build_net_state(sess))
    end

    if opts.source_node and ent_exists(opts.source_node) and type(opts.source_node.fire_output) == "function" then
        local out_pin = (sess.kind == "vehicle") and "OnMounted" or "OnTransformed"
        pcall(opts.source_node.fire_output, opts.source_node, out_pin, ply)
    end
    if type(spec.on_enter) == "function" then
        spec.on_enter(sess)
    end
    if type(spec.on_transform) == "function" then
        spec.on_transform(ply, sess)
    end
    return sess
end

function M.possess(ply, target_ai, opts)
    assert(ply ~= nil and ent_exists(target_ai), "playable.possess needs a player and a live target AI")
    if is_client_realm() then return nil, "server_only" end
    if not ent_alive(target_ai) then return nil, "target_dead" end
    install_server_hooks()

    if M.is_transformed(ply) then
        M.revert(ply, "repossess")
    end

    opts = opts or {}
    local mode = (opts.mode == "anchor") and "anchor" or "tether"
    local snap = capture_marine_snapshot(ply)
    local orig_pos = (type(ply.position) == "function" and ply:position()) or vec3(0, 0, 0)
    local ai_pos = (type(target_ai.position) == "function" and target_ai:position()) or orig_pos
    local ai_yaw = (type(target_ai.yaw) == "function" and target_ai:yaw()) or 0
    local orig_team = type(target_ai.team) == "function" and select(2, pcall(target_ai.team, target_ai)) or nil

    configure_puppet_actor(target_ai, ply)
    if type(ply.set_opacity) == "function" then pcall(ply.set_opacity, ply, 0.0) end
    if mode == "tether" then
        if type(ply.set_position) == "function" then pcall(ply.set_position, ply, ai_pos) end
    else
        if type(ply.set_invulnerable) == "function" then pcall(ply.set_invulnerable, ply, true) end
    end

    local ai_hp = (type(target_ai.health) == "function" and select(2, pcall(target_ai.health, target_ai))) or 300
    local ai_max_hp = (type(target_ai.max_health) == "function" and select(2, pcall(target_ai.max_health, target_ai))) or ai_hp
    local pspec = normalize_spec(opts.id or "possessed_demon", {
        kind = "possess",
        label = opts.label or "Possessed Demon",
        health = ai_hp,
        armor = 0,
        duration = tonumber(opts.duration) or 0,
        camera = opts.camera,
        abilities = opts.abilities,
        demount_on_zero = (opts.demount_on_zero ~= false),
    })

    local t = now_s()
    local ab_state = {}
    for _, ab in ipairs(pspec.abilities) do
        ab_state[ab.id] = { charges = ab.charges or 1, max_charges = ab.charges or 1, ready_at = 0, recharge_at = 0 }
    end

    local key = ent_key(ply)
    local pkey = ent_key(target_ai)
    local sess = {
        key = key,
        slot = type(ply.slot) == "function" and select(2, pcall(ply.slot, ply)) or nil,
        kind = "possess",
        possess_mode = mode,
        anchor_pos = vec3(orig_pos),
        orig_ai_team = orig_team,
        player = ply,
        avatar = target_ai,
        puppet_key = pkey,
        owns_avatar = false,
        attachments = {},
        spec = pspec,
        snapshot = snap,
        started_at = t,
        ends_at = (pspec.duration > 0) and (t + pspec.duration) or 0,
        demon_hp = ai_hp,
        demon_max_hp = ai_max_hp,
        demon_armor = 0,
        demon_max_armor = 0,
        puppet_yaw = ai_yaw,
        last_pos = vec3(ai_pos),
        ability_state = ab_state,
    }
    sessions[key] = sess
    if pkey then puppet_to_key[pkey] = key end

    replicate_session(sess, true)
    local lp = player and type(player.local_player) == "function" and player.local_player() or nil
    if not lp or same_ent(lp, ply) then
        handle_local_playable_var(ply, build_net_state(sess))
    end
    return sess
end

function M.mount_turret(ply, turret_ent, opts)
    assert(ply ~= nil and ent_exists(turret_ent), "playable.mount_turret needs a player and a turret entity")
    if is_client_realm() then return nil, "server_only" end
    install_server_hooks()

    local tkey = ent_key(turret_ent)
    local ts = tkey and turret_states[tkey] or nil
    if ts and ts.occupant and ent_exists(ts.occupant) and not same_ent(ts.occupant, ply) then
        return nil, "occupied"
    end
    if tkey and puppet_to_key[tkey] then
        local occ = sessions[puppet_to_key[tkey]]
        if occ and not same_ent(occ.player, ply) and ent_exists(occ.player) then
            return nil, "occupied"
        end
    end

    if M.is_transformed(ply) then
        M.revert(ply, "remount")
    end

    local raw_spec = merge_tables(M.spec_of(turret_ent) or {}, opts or {})
    raw_spec.kind = "turret"
    raw_spec.yaw_limit = tonumber(raw_spec.yaw_limit) or 75
    if type(raw_spec.pitch_limit) == "table" then
        raw_spec.pitch_limit_min = tonumber(raw_spec.pitch_limit[1] or raw_spec.pitch_limit.min) or -35
        raw_spec.pitch_limit_max = tonumber(raw_spec.pitch_limit[2] or raw_spec.pitch_limit.max) or 60
    else
        local pl = tonumber(raw_spec.pitch_limit) or 45
        raw_spec.pitch_limit_min = tonumber(raw_spec.pitch_limit_min) or -pl
        raw_spec.pitch_limit_max = tonumber(raw_spec.pitch_limit_max) or pl
    end
    local tspec = normalize_spec(raw_spec.id or "mounted_turret", raw_spec)

    local snap = capture_marine_snapshot(ply)
    local dismount_pos = (type(ply.position) == "function" and ply:position()) or vec3(0, 0, 0)
    local tpos = (type(turret_ent.position) == "function" and turret_ent:position()) or dismount_pos
    local base_yaw = (ts and ts.base_yaw) or ((type(turret_ent.yaw) == "function" and turret_ent:yaw()) or 0)
    local seat = raw_spec.seat_offset and vec3(raw_spec.seat_offset) or vec3(0, 0, 12)

    if type(ply.set_opacity) == "function" then pcall(ply.set_opacity, ply, 0.0) end
    if type(ply.set_position) == "function" then
        pcall(ply.set_position, ply, vec3(tpos.x + seat.x, tpos.y + seat.y, tpos.z + seat.z))
    end
    if type(ply.set_view_angles) == "function" then
        pcall(ply.set_view_angles, ply, 0, base_yaw, 0)
    end

    if not ts and tkey then
        ts = {
            entity = turret_ent,
            spec = tspec,
            enabled = true,
            base_yaw = base_yaw,
            heat = 0,
            overheated = false,
        }
        turret_states[tkey] = ts
    end
    if ts then ts.occupant = ply end
    local key = ent_key(ply)
    local sess = {
        key = key,
        slot = type(ply.slot) == "function" and select(2, pcall(ply.slot, ply)) or nil,
        kind = "turret",
        player = ply,
        avatar = turret_ent,
        turret_ent = turret_ent,
        turret_state = ts,
        puppet_key = tkey,
        owns_avatar = false,
        attachments = {},
        spec = tspec,
        snapshot = snap,
        started_at = now_s(),
        ends_at = 0,
        mount_origin = vec3(tpos),
        dismount_pos = vec3(dismount_pos),
        seat_offset = seat,
        base_yaw = base_yaw,
        heat = ts and ts.heat or 0,
        overheated = ts and ts.overheated or false,
        demon_hp = tspec.health,
        demon_max_hp = tspec.health,
        demon_armor = 0,
        demon_max_armor = 0,
        ability_state = {},
        use_was_held = true,
        source_node = raw_spec.source_node or turret_ent,
    }
    sessions[key] = sess
    if tkey then puppet_to_key[tkey] = key end

    replicate_session(sess, true)
    local lp = player and type(player.local_player) == "function" and player.local_player() or nil
    if not lp or same_ent(lp, ply) then
        handle_local_playable_var(ply, build_net_state(sess))
    end
    if type(turret_ent.fire_output) == "function" then
        pcall(turret_ent.fire_output, turret_ent, "OnMounted", ply)
    end
    return sess
end

function M.session(ply)
    local key = ent_key(ply)
    return key and sessions[key] or nil
end

function M.is_transformed(ply, expected_id)
    local want = type(expected_id) == "string" and strip_folder_prefix(expected_id) or nil
    if is_client_realm() then
        if ent_exists(ply) and type(ply.net_var) == "function" then
            local ok, v = pcall(ply.net_var, ply, "sh_playable")
            if not (ok and type(v) == "table" and v.active == true) then return false end
            if not want then return true end
            local vid = strip_folder_prefix(tostring(v.id or v.archetype or ""))
            return vid == want
        end
        if client_state.active ~= true then return false end
        return (not want) or strip_folder_prefix(tostring(client_state.spec_id or "")) == want
    end
    local key = ent_key(ply)
    local sess = key and sessions[key] or nil
    if not sess then return false end
    if not want then return true end
    return strip_folder_prefix(tostring(sess.spec and sess.spec.id or "")) == want
end

function M.avatar(ply)
    local sess = M.session(ply)
    return sess and sess.avatar or nil
end

return M
