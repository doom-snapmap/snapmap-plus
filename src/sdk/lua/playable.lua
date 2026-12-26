-- playable.lua -- Generalized Playable Demon, Possession, Vehicle, and Turret SDK
-- over the Snapmap+ DOOM 2016 Engine API.
--
-- Playable demons instantiate concrete native idDemonPlayer entities via
-- player:become_demon / player:revert_demon (engine-owned idPhysics_Player
-- locomotion, root motion, idDemonPlayerCamera 3P orbit, idAnimWebDemonPlayer,
-- torso blend overlays, idSimpleHealth, and snapshot replication) with zero
-- idAI2 puppets, zero per-tick set_position writes, and zero stock subclass
-- attack inheritance. Vehicles, mounted turrets, and AI possession use native
-- idEntity::Bind attachments and physics/AAS steering with O(k) tracked props.

local hud = require("hud")
local combat = require("combat")

local M = {}

local specs = {}
local archetype_bindings = {}
local turret_specs = {}
local vehicle_specs = {}
local sessions = {}          -- keyed by player key (spawn_id or handle)
local puppet_to_key = {}     -- avatar/demon/turret key -> player session key
local turret_states = {}     -- turret key -> runtime autonomous/hybrid/mounted state
local bound_props = {}       -- ent key -> live tracked rune/turret/vehicle entity (O(k))
local hud_installed = false
local last_revert_at = {}    -- player key -> last revert timestamp (prevents instant re-touch loop)
local prev_use_held = {}     -- player key -> previous frame E/USE key state
local last_prox_scan_at = 0
local server_installed = false
local client_installed = false
local props_seeded_fallback = false

local CLIENT_CAM_KEY = "playable:client_camera"
local CLIENT_TICK_KEY = "playable:client_tick"
local SERVER_TICK_KEY = "playable:server_tick"
local SERVER_INPUT_KEY = "playable:server_input"

local client_state = {
    active = false,
    spec_id = nil,
    kind = nil,
    native_demon = false,
    payload = nil,
    reticle = nil,
    hud_owner = {},
    registered_themes = {},
    watched_ply = nil,
    watched_key = nil,
    net_hook = nil,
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

local function resolve_demon_entitydef(spec, opts)
    local candidates = {}
    local function push(v)
        if type(v) == "string" and v ~= "" then
            candidates[#candidates + 1] = v
        end
    end
    if type(opts) == "table" then push(opts.demon_def) end
    push(spec.demon_def)
    push(strip_folder_prefix(spec.id) .. "_demon")
    if type(spec.base) == "string" and spec.base:lower():find("^player/") then
        push(spec.base)
    end

    for _, cand in ipairs(candidates) do
        local clean = strip_folder_prefix(cand)
        if type(decl) == "table" or type(decl) == "function" then
            local ok_own, d_own = pcall(decl, "entityDef", clean)
            if ok_own and d_own then return clean end
            if type(decl) == "table" and type(decl.list) == "function" then
                local ok_list, names = pcall(decl.list, "entityDef", { prefix = "mods/" })
                if ok_list and type(names) == "table" then
                    local suffix = "/" .. clean:lower()
                    for _, full in ipairs(names) do
                        if type(full) == "string" and full:lower():sub(-#suffix) == suffix then
                            return (type(native) == "function") and native(full) or full
                        end
                    end
                end
            end
            if type(native) == "function" then
                local nat = native(clean)
                local ok_st, d_st = pcall(decl, "entityDef", nat)
                if ok_st and d_st then return nat end
            end
        else
            return clean
        end
    end
    return (type(native) == "function") and native("player/mp/demonplayer_revenant") or "player/mp/demonplayer_revenant"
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
        copy.bind = copy.bind or copy.key or copy.button or copy.modifier or copy.slot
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
    local raw_kind = spec.kind or spec.archetype_kind or spec.type or "demon"
    if raw_kind == "playable_demon" then raw_kind = "demon" end
    spec.kind = raw_kind
    spec.label = spec.label or spec.name or id
    spec.demon_def = spec.demon_def or (strip_folder_prefix(id) .. "_demon")
    spec.avatar = spec.avatar or spec.model or "snapmaps/props/new/barrel01"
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

local function configure_possessed_ai(target_ai, ply)
    if not ent_exists(target_ai) then return end
    if type(target_ai.reclaim) == "function" then pcall(target_ai.reclaim, target_ai, true) end
    if type(target_ai.stop) == "function" then pcall(target_ai.stop, target_ai) end
    if type(target_ai.set_enemy) == "function" then pcall(target_ai.set_enemy, target_ai, nil, { clear = true }) end
    if ply and type(ply.team) == "function" and type(target_ai.set_team) == "function" then
        local ok_t, tm = pcall(ply.team, ply)
        if ok_t and tm then pcall(target_ai.set_team, target_ai, tm) end
    elseif type(target_ai.set_team) == "function" then
        pcall(target_ai.set_team, target_ai, "TEAM_ONE")
    end
end

local function spawn_vehicle_actor(spec, pos, yaw)
    if not entity or type(entity.spawn) ~= "function" then return nil end
    local vref = spec.avatar or spec.model
    if type(vref) ~= "string" or vref == "" then return nil end
    local resolved_arg = resolve_runtime_decl("entityDef", vref)
    local ok_s, ent = pcall(entity.spawn, resolved_arg or vref, pos, yaw)
    if ok_s and ent_exists(ent) then
        if type(ent.set_solid) == "function" then pcall(ent.set_solid, ent, false) end
        return ent
    end
    return nil
end

local function spawn_attachments(spec, host_ent)
    local spawned = {}
    if type(spec.attachments) ~= "table" or not ent_exists(host_ent) or not entity or type(entity.spawn) ~= "function" then
        return spawned
    end
    local pos = (type(host_ent.position) == "function" and host_ent:position()) or vec3(0, 0, 0)
    local yaw = (type(host_ent.yaw) == "function" and host_ent:yaw()) or 0
    for _, att in ipairs(spec.attachments) do
        if type(att) == "table" and (att.entity_def or att.model) then
            local target_def = att.entity_def or "prop/default"
            local resolved_arg = resolve_runtime_decl("entityDef", target_def)
            local ok_s, prop = pcall(entity.spawn, resolved_arg or target_def, pos, yaw)
            if ok_s and prop then
                local oriented = (att.oriented ~= false)
                local bound = false
                if att.tag and type(prop.bind_to_tag) == "function" then
                    local ok_b, b = pcall(prop.bind_to_tag, prop, host_ent, att.tag, oriented)
                    bound = ok_b and b == true
                end
                if not bound and att.joint and type(prop.bind_to_joint) == "function" then
                    local ok_b, b = pcall(prop.bind_to_joint, prop, host_ent, att.joint, oriented)
                    bound = ok_b and b == true
                end
                if not bound and type(prop.bind) == "function" then
                    pcall(prop.bind, prop, host_ent, oriented)
                end
                spawned[#spawned + 1] = prop
            end
        end
    end
    return spawned
end

local function sync_live_demon_vitals(sess)
    if not sess or not sess.native_demon or not ent_exists(sess.avatar) then return end
    if type(sess.avatar.health) == "function" then
        local ok_h, h = pcall(sess.avatar.health, sess.avatar)
        if ok_h and type(h) == "number" and h >= 0 then
            sess.demon_hp = h
        end
    end
    if type(sess.avatar.max_health) == "function" then
        local ok_m, mh = pcall(sess.avatar.max_health, sess.avatar)
        if ok_m and type(mh) == "number" and mh > 0 then
            sess.demon_max_hp = mh
        end
    end
end

local function build_net_state(sess)
    sync_live_demon_vitals(sess)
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
        native_demon = sess.native_demon == true,
        label = sess.spec.label,
        hud_theme = sess.spec.hud_theme,
        hp = math.floor((sess.demon_hp or sess.spec.health or 100) + 0.5),
        max_hp = math.floor((sess.demon_max_hp or sess.spec.health or 100) + 0.5),
        armor = math.floor((sess.demon_armor or 0) + 0.5),
        max_armor = math.floor((sess.demon_max_armor or 0) + 0.5),
        duration = sess.spec.duration or 0,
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

local function resolve_client_spec(pid)
    if not pid then return nil end
    return specs[pid] or vehicle_specs[pid] or turret_specs[pid] or M.spec_of(pid)
end

local function ensure_client_demon_publisher()
    if hud_installed or not hud or type(hud.publish_demon) ~= "function" then return end
    local ok, pub = pcall(hud.publish_demon, "playable_active", {
        sync = false,
        state = function(ply)
            local p = client_state.active and client_state.payload or nil
            if (not p or not p.active) and not is_client_realm() and ply then
                local psess = sessions[ent_key(ply)]
                if psess then p = build_net_state(psess) end
            end
            if not p or not p.active then return nil end
            local pid = p.id or p.archetype
            local spec = resolve_client_spec(pid) or {}
            local t = now_s()
            local timer_rem, timer_dur = nil, nil
            if (tonumber(p.ends_at) or 0) > 0 then
                timer_rem = math.max(0, tonumber(p.ends_at) - t)
                timer_dur = tonumber(p.duration or spec.duration) or math.max(1.0, timer_rem)
            end
            local meter, status_txt = nil, nil
            if p.kind == "turret" then
                local heat = clamp(tonumber(p.heat) or 0, 0, 1)
                meter = 1.0 - heat
                status_txt = p.overheated and "OVERHEAT"
                    or ("HEAT " .. tostring(math.floor(heat * 100 + 0.5)) .. "%")
            end
            local abs = {}
            if type(spec.abilities) == "table" then
                for idx, ab in ipairs(spec.abilities) do
                    local ab_id = tostring(ab.id or idx)
                    local cd = p.cooldowns and p.cooldowns[ab.id or ab_id]
                    local rem = cd and math.max(0, (tonumber(cd.ready_at) or 0) - t) or 0
                    local dur = math.max(0.001, tonumber(ab.cooldown) or 1)
                    local max_c = math.max(1, tonumber(cd and cd.max_charges or ab.charges) or 1)
                    local cur_c = tonumber(cd and cd.charges)
                    if cur_c == nil then cur_c = (rem <= 0.01) and max_c or 0 end
                    local ready = (max_c > 1 and cur_c > 0) or (rem <= 0.01)
                    abs[#abs + 1] = {
                        id = ab_id,
                        label = ab.label or ab_id,
                        icon = ab.icon,
                        slot = tonumber(ab.slot) or idx,
                        bind_hint = ab.modifier or ab.button,
                        charges = cur_c,
                        max_charges = max_c,
                        ready = ready,
                        progress = (rem <= 0.01) and 1.0 or clamp(1.0 - (rem / dur), 0, 1),
                    }
                end
            end
            return {
                id = tostring(pid or "demon"),
                title = tostring(p.label or spec.label or pid or "DEMON"),
                icon = spec.icon or (type(spec.hud) == "table" and spec.hud.icon) or nil,
                health = tonumber(p.hp) or 0,
                health_max = math.max(1, tonumber(p.max_hp) or 100),
                armor = tonumber(p.armor) or 0,
                armor_max = math.max(0, tonumber(p.max_armor) or 0),
                timer_remaining = timer_rem,
                timer_duration = timer_dur,
                meter = meter,
                status_text = status_txt,
                abilities = abs,
            }
        end,
    })
    if ok and pub then
        hud_installed = true
        client_state.demon_publisher = pub
    end
end

local function ensure_client_hud_theme(spec)
    if not spec or not hud or type(hud.register_theme) ~= "function" then return end
    local theme_id = spec.hud_theme
    if not theme_id or theme_id == "default" or theme_id == "hidden" or theme_id == "minimal" then return end
    if client_state.registered_themes[theme_id] then return end
    local ok, h = pcall(hud.register_theme, theme_id, {
        virtual_size = { 1280, 720 },
        slots = {
            vitals = function(c, s)
                local d = s and s.demon
                local p = client_state.payload
                if not d and (not p or not p.active) then return end
                local hp = d and d.health or (p and p.hp) or 0
                local max_hp = d and d.health_max or (p and p.max_hp) or 100
                local ar = d and d.armor or (p and p.armor) or 0
                local max_ar = d and d.armor_max or (p and p.max_armor) or 0
                local title = d and d.title or (p and (p.label or p.id)) or "DEMON"
                local x, y = c:anchor("bottom_left", 28, -96)
                local hp_frac = (max_hp > 0) and clamp(hp / max_hp, 0, 1) or 1
                c:rect(x, y, 268, 64, { 0.05, 0.02, 0.02, 0.78 })
                c:outline(x, y, 268, 64, 1.5, { 0.95, 0.24, 0.16, 0.92 })
                c:text(x + 12, y + 8, tostring(title):upper(),
                    { scale = 0.95, color = { 1.0, 0.42, 0.24, 0.96 } })
                c:bar(x + 12, y + 32, 184, 14, hp_frac, { 0.92, 0.20, 0.14, 0.95 }, { 0.15, 0.05, 0.05, 0.75 })
                c:text(x + 206, y + 29, tostring(math.ceil(hp)), { scale = 1.05, color = { 1, 1, 1, 0.95 } })
                if max_ar > 0 then
                    local ar_frac = clamp(ar / max_ar, 0, 1)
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
    local was_native_demon = client_state.native_demon == true
    client_state.active = false
    client_state.payload = nil
    client_state.spec_id = nil
    client_state.kind = nil
    client_state.native_demon = false

    if on and type(on.unhook) == "function" then
        pcall(on.unhook, "camera", CLIENT_CAM_KEY)
    end
    if ui and type(ui.set_native_demon_hud) == "function" then
        pcall(ui.set_native_demon_hud, nil)
    end
    if ui and type(ui.set_native_weapon_hud) == "function" then
        pcall(ui.set_native_weapon_hud, nil)
    end
    if not was_native_demon then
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
end

local function activate_client_presentation(ply, payload)
    client_state.payload = payload
    local pid = payload.id or payload.archetype
    local spec = resolve_client_spec(pid) or {}
    ensure_client_demon_publisher()
    if spec.id then ensure_client_hud_theme(spec) end

    if client_state.active and client_state.spec_id == pid then
        return
    end
    teardown_client_presentation()

    local is_native_demon = (payload.native_demon == true)
    client_state.active = true
    client_state.spec_id = pid
    client_state.kind = payload.kind or payload.mode
    client_state.native_demon = is_native_demon
    client_state.payload = payload

    if not is_native_demon and ent_exists(ply) and type(ply.set_fp_hands) == "function" then
        pcall(ply.set_fp_hands, ply, false, { reason = 4, transition = 0 })
    end

    -- Native idDemonPlayer uses DOOM 2016's C++ idDemonPlayerCamera directly (gameViewEnt == demon).
    -- Client-side Lua shoulder camera is installed only for non-demon modes (vehicle, possess, turret).
    if not is_native_demon and on and type(on.camera) == "function" then
        pcall(on.camera, CLIENT_CAM_KEY, function(cam_ply, view)
            local p = client_state.payload
            if not p or not p.active or p.native_demon == true then return nil end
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
    ensure_client_demon_publisher()
    if client_installed then return end
    if not on or type(on.tick) ~= "function" then return end
    client_installed = true

    on.tick(CLIENT_TICK_KEY, function()
        ensure_client_demon_publisher()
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

-- ---- Server-Realm Input Routing, Native Demon Control, Stock Weapon Inhibition & Revert ----

local function set_avatar_anim_dedup(sess, anim_node, force_play, blend_s)
    local av = sess.avatar
    if not ent_exists(av) or type(anim_node) ~= "string" or anim_node == "" then return end
    local target_node = anim_node
    if sess.native_demon and not target_node:find("/", 1, true) then
        target_node = "Normal/" .. target_node
    end
    if not force_play and sess.last_anim == target_node then return end
    sess.last_anim = target_node
    if force_play and type(av.force_animation) == "function" then
        pcall(av.force_animation, av, target_node, blend_s or 0.08)
    elseif type(av.animation_state) == "function" then
        pcall(av.animation_state, av, target_node)
    end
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

local function session_body(sess)
    if sess.native_demon and ent_exists(sess.avatar) then
        return sess.avatar
    end
    if sess.kind == "possess" and sess.possess_mode == "anchor" and ent_exists(sess.avatar) then
        return sess.avatar
    end
    return sess.player
end

local function session_aim_angles(sess)
    local body = session_body(sess)
    if ent_exists(body) and type(body.view_angles) == "function" then
        local ok, ang = pcall(body.view_angles, body)
        if ok and type(ang) == "table" then return ang end
    end
    if ent_exists(sess.player) and type(sess.player.view_angles) == "function" then
        local ok, ang = pcall(sess.player.view_angles, sess.player)
        if ok and type(ang) == "table" then return ang end
    end
    local y = (ent_exists(body) and type(body.yaw) == "function" and body:yaw()) or 0
    return { pitch = 0, yaw = y, roll = 0 }
end

local function make_ability_ctx(sess, ab, active_cmd)
    local body = session_body(sess)
    local ctx = {
        player = sess.player,
        demon = sess.native_demon and sess.avatar or nil,
        avatar = sess.avatar,
        body = body,
        spec = sess.spec,
        session = sess,
        ability = ab,
        play_anim = function(anim_node, lock_s, root_motion_power)
            sess.action_lock_until = now_s() + (tonumber(lock_s) or 0.45)
            if root_motion_power ~= nil and ent_exists(sess.avatar) and type(sess.avatar.set_root_motion) == "function" then
                local pwr = math.max(0.0, tonumber(root_motion_power) or 1.0)
                pcall(sess.avatar.set_root_motion, sess.avatar, pwr)
                sess.root_motion_until = (pwr > 0) and sess.action_lock_until or nil
            end
            set_avatar_anim_dedup(sess, anim_node, true, 0.06)
        end,
        play_torso_anim = function(anim_alias, opts_or_blend, additive)
            if ent_exists(sess.avatar) and type(sess.avatar.play_torso_anim) == "function" then
                local topts = type(opts_or_blend) == "table" and opts_or_blend or {
                    blend = tonumber(opts_or_blend) or 0.10,
                    additive = (additive == true),
                }
                local ok, r = pcall(sess.avatar.play_torso_anim, sess.avatar, anim_alias, topts)
                if ok and r then return true end
            end
            set_avatar_anim_dedup(sess, anim_alias, true, 0.06)
            return false
        end,
        play_sound = function(snd)
            return play_cue_sound(snd, body or sess.player)
        end,
        play_fx = function(fx_name, where)
            return play_cue_fx(fx_name, where or body or sess.player)
        end,
        swing = function(opts)
            local o = copy_shallow(opts or {})
            o.attacker = sess.player
            o.inflictor = body or sess.player
            o.ignore = { sess.player, sess.avatar }
            if o.dir == nil and physics and type(physics.angle_vectors) == "function" then
                o.dir = physics.angle_vectors(session_aim_angles(sess))
            end
            return combat.swing(body or sess.player, o)
        end,
        dash = function(speed, up_boost, dir_override)
            local mover = body
            if not ent_exists(mover) then return false end
            local ang = session_aim_angles(sess)
            local yr = math.rad(tonumber(ang.yaw) or 0)
            local dx, dy = math.cos(yr), math.sin(yr)
            if type(dir_override) == "table" then
                local ox, oy = tonumber(dir_override.x or dir_override[1]) or 0, tonumber(dir_override.y or dir_override[2]) or 0
                local m = math.sqrt(ox * ox + oy * oy)
                if m > 1e-4 then dx, dy = ox / m, oy / m end
            elseif active_cmd then
                local fi = tonumber(active_cmd.forward) or 0
                local ri = tonumber(active_cmd.right) or 0
                if math.abs(fi) > 8 or math.abs(ri) > 8 then
                    local wx = math.cos(yr) * fi + math.sin(yr) * ri
                    local wy = math.sin(yr) * fi - math.cos(yr) * ri
                    local m = math.sqrt(wx * wx + wy * wy)
                    if m > 1e-4 then dx, dy = wx / m, wy / m end
                end
            end
            local spd = tonumber(speed) or 860
            local vz_add = tonumber(up_boost) or 45
            if type(mover.set_velocity) == "function" then
                local cur_vz = 0
                if type(mover.velocity) == "function" then
                    local ok_v, cv = pcall(mover.velocity, mover)
                    if ok_v and type(cv) == "table" then cur_vz = tonumber(cv.z) or 0 end
                end
                local ok_sv, res = pcall(mover.set_velocity, mover, vec3(dx * spd, dy * spd, math.max(cur_vz, vz_add)))
                if ok_sv and res ~= false then return true end
            end
            if type(mover.add_impulse) == "function" then
                return mover:add_impulse(vec3(dx * spd, dy * spd, vz_add))
            end
            if ent_exists(sess.player) and type(sess.player.add_impulse) == "function" then
                return sess.player:add_impulse(vec3(dx * spd, dy * spd, vz_add))
            end
            return false
        end,
    }
    return setmetatable(ctx, { __index = sess })
end

local function trigger_ability(sess, ab, st, t, cmd)
    local ctx = make_ability_ctx(sess, ab, cmd)
    if type(ab.can_cast) == "function" and ab.can_cast(ctx, cmd) == false then
        return false
    end
    if ab.torso_anim then
        ctx.play_torso_anim(ab.torso_anim, ab.torso_blend or 0.10, ab.torso_additive == true)
    elseif ab.anim then
        ctx.play_anim(ab.anim, ab.anim_duration or 0.45, ab.root_motion)
    end
    if ab.sound then ctx.play_sound(ab.sound) end
    if ab.fx then ctx.play_fx(ab.fx) end

    local cb = ab.on_fire or ab.on_trigger or ab.on_start
    if type(cb) == "function" then
        cb(ctx, cmd)
    elseif ab.slot == "dash" or ab.kind == "dash" then
        ctx.dash(ab.speed or 860, ab.up_boost or 40)
    elseif ab.projectile and entity and type(entity.spawn) == "function" then
        local body = session_body(sess)
        local eye = nil
        if ent_exists(body) and type(body.position) == "function" then
            local p = body:position()
            if p then eye = vec3((p.x or 0), (p.y or 0), (p.z or 0) + 68) end
        end
        eye = eye or vec3(0, 0, 0)
        local ang = session_aim_angles(sess)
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

local function clamp_mounted_turret_aim(sess)
    local ply = sess.player
    local av = sess.avatar
    if not ent_exists(ply) or not ent_exists(av) then return end
    local t_yaw = sess.base_yaw or ((type(av.yaw) == "function" and av:yaw()) or 0)
    local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or nil
    if not ang then return end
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

local function process_session_input(sess, cmd)
    local ply = sess.player
    local t = now_s()

    -- Mounted turret: carrier stays bound via idEntity::Bind (zero per-tick set_position),
    -- aim angles clamp to turret cone, USE dismounts, PRIMARY fires with heat & overheat gating.
    if sess.kind == "turret" then
        clamp_mounted_turret_aim(sess)
        local use_down = cmd:pressed("USE")
            or (type(cmd.held) == "function" and cmd:held("USE") == true)
            or (type(cmd.key_held) == "function" and cmd:key_held("E") == true)
            or false
        local use_edge = use_down and not sess.use_was_held
        sess.use_was_held = use_down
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

    -- Anchor-mode possession steers the possessed AI via native physics velocity / navigation
    -- while the frozen carrier ignores movement commands (zero per-tick set_position).
    if sess.kind == "possess" and sess.possess_mode == "anchor" and ent_exists(sess.avatar) then
        local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { yaw = 0 }
        local yaw_deg = tonumber(ang.yaw) or 0
        if type(sess.avatar.set_yaw) == "function" then
            pcall(sess.avatar.set_yaw, sess.avatar, yaw_deg)
        end
        local fwd_in = clamp((tonumber(cmd.forward) or 0) / 127.0, -1.0, 1.0)
        local right_in = clamp((tonumber(cmd.right) or 0) / 127.0, -1.0, 1.0)
        local spd = tonumber(sess.spec.move_speed) or 340.0
        local yr = math.rad(yaw_deg)
        local vx = 0
        local vy = 0
        if math.abs(fwd_in) > 0.05 or math.abs(right_in) > 0.05 then
            vx = (math.cos(yr) * fwd_in + math.sin(yr) * right_in) * spd
            vy = (math.sin(yr) * fwd_in - math.cos(yr) * right_in) * spd
        end
        if type(sess.avatar.set_velocity) == "function" then
            local cur_vz = 0
            if type(sess.avatar.velocity) == "function" then
                local ok_v, cv = pcall(sess.avatar.velocity, sess.avatar)
                if ok_v and type(cv) == "table" then cur_vz = tonumber(cv.z) or 0 end
            end
            pcall(sess.avatar.set_velocity, sess.avatar, vec3(vx, vy, cur_vz))
        elseif (math.abs(vx) > 1.0 or math.abs(vy) > 1.0) and type(sess.avatar.move_to) == "function" then
            local cur = (type(sess.avatar.position) == "function" and sess.avatar:position()) or vec3(0, 0, 0)
            pcall(sess.avatar.move_to, sess.avatar, vec3(cur.x + vx * 0.25, cur.y + vy * 0.25, cur.z), 16, { run = true })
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
                        if ab.torso_anim then
                            make_ability_ctx(sess, ab, cmd).play_torso_anim(ab.torso_anim, ab.torso_blend or 0.08, ab.torso_additive == true)
                        elseif ab.anim then
                            set_avatar_anim_dedup(sess, ab.anim, true, 0.05)
                        end
                        if type(ab.on_start) == "function" then ab.on_start(make_ability_ctx(sess, ab, cmd), cmd) end
                        sess.dirty_net = true
                    end
                    if type(ab.on_tick) == "function" then
                        ab.on_tick(make_ability_ctx(sess, ab, cmd), 0.016, cmd)
                    end
                    local max_hold = tonumber(ab.duration) or 0
                    if max_hold > 0 and (t - (st.started_at or t)) >= max_hold then
                        st.active = false
                        if sess.active_hold == ab then sess.active_hold = nil end
                        st.ready_at = t + (tonumber(ab.cooldown) or 0)
                        if type(release_cb) == "function" then release_cb(make_ability_ctx(sess, ab, cmd)) end
                        sess.dirty_net = true
                    end
                elseif st.active then
                    st.active = false
                    if sess.active_hold == ab then sess.active_hold = nil end
                    st.ready_at = t + (tonumber(ab.cooldown) or 0)
                    if type(release_cb) == "function" then release_cb(make_ability_ctx(sess, ab, cmd)) end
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

    -- Inhibit stock weapon firing, grenade throw, melee, and weapon switching while transformed.
    inhibit_stock_weapons(cmd)
end

-- Lossless Marine Revert Contract.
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

    -- Clean up bound attachments before demon/vehicle/possess teardown.
    if type(sess.attachments) == "table" then
        for _, att in ipairs(sess.attachments) do
            if ent_exists(att) and type(att.remove) == "function" then
                pcall(att.remove, att)
            end
        end
    end

    -- Native idDemonPlayer possession handover back to idPlayer via idDemonPlayer::ReturnToPlayer.
    if sess.native_demon and ply_ok and type(ply.revert_demon) == "function" then
        pcall(ply.revert_demon, ply)
    end

    if ply_ok then
        if sess.bound_player_to_avatar and type(ply.unbind) == "function" then
            pcall(ply.unbind, ply)
        end
        if not sess.native_demon then
            if snap.skin and type(ply.set_skin) == "function" then
                pcall(ply.set_skin, ply, snap.skin)
            elseif type(ply.reset_skin) == "function" then
                pcall(ply.reset_skin, ply)
            end
            if type(ply.set_opacity) == "function" then
                pcall(ply.set_opacity, ply, snap.opacity or 1.0)
            end
            local lp = player and type(player.local_player) == "function" and player.local_player() or nil
            if sess.hid_fp_hands and (not lp or same_ent(lp, ply)) and type(ply.set_fp_hands) == "function" then
                pcall(ply.set_fp_hands, ply, true, { reason = 4, transition = 0 })
            end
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
            if type(ply.clear_body_yaw) == "function" then pcall(ply.clear_body_yaw, ply) end
            if type(ply.stop_third_person_anim) == "function" then pcall(ply.stop_third_person_anim, ply, 0) end
            if (not lp or same_ent(lp, ply)) and type(ply.release_camera) == "function" then
                pcall(ply.release_camera, ply)
            end
        end

        if snap.active_weapon and type(ply.active_weapon) == "function" and type(ply.select_weapon) == "function" then
            local ok_w, cur_w = pcall(ply.active_weapon, ply)
            if ok_w and cur_w ~= snap.active_weapon then
                pcall(ply.select_weapon, ply, snap.active_weapon)
            end
        end
        if reason_str ~= "death" and reason_str ~= "disconnect" then
            set_player_health_pool(ply,
                math.max(1, snap.health or 100),
                snap.max_health or 100,
                snap.armor or 0,
                snap.max_armor or 100)
        end
        set_player_drain_limits(ply, snap.drain_hp, snap.drain_ar)
        if not snap.invulnerable and type(ply.set_invulnerable) == "function" then
            pcall(ply.set_invulnerable, ply, false)
        end
        if type(ply.set_net_var) == "function" then
            pcall(ply.set_net_var, ply, "sh_playable", nil)
        end
        local lp = player and type(player.local_player) == "function" and player.local_player() or nil
        if not lp or same_ent(lp, ply) then
            teardown_client_presentation(ply)
        end
    end

    if not sess.native_demon and ent_exists(sess.avatar) then
        if sess.bound_avatar_to_player and type(sess.avatar.unbind) == "function" then
            pcall(sess.avatar.unbind, sess.avatar)
        end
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
    if dmg <= 0 then return 0, true end

    sync_live_demon_vitals(sess)
    local hit_tbl = type(info) == "table" and copy_shallow(info) or {}
    hit_tbl.amount = dmg
    hit_tbl.damage = dmg
    hit_tbl.attacker = attacker

    local body = session_body(sess)
    if sess.active_hold and type(sess.active_hold.on_damage) == "function" then
        local mod = sess.active_hold.on_damage(make_ability_ctx(sess, sess.active_hold), dmg, hit_tbl, attacker)
        if mod == false or mod == 0 then return 0, true end
        if type(mod) == "number" then dmg = math.max(0, mod); hit_tbl.amount = dmg; hit_tbl.damage = dmg end
    elseif sess.active_hold and sess.active_hold.frontal_block_deg and attacker and ent_exists(attacker) then
        local checker = (ent_exists(body) and type(body.view_angle_to) == "function" and body)
            or (ent_exists(sess.player) and type(sess.player.view_angle_to) == "function" and sess.player)
            or nil
        if checker then
            local ok_a, deg = pcall(checker.view_angle_to, checker, attacker, true)
            if ok_a and type(deg) == "number" and deg <= tonumber(sess.active_hold.frontal_block_deg) then
                return 0, true
            end
        end
    end
    if type(sess.spec.on_damage) == "function" then
        local mod = sess.spec.on_damage(sess, hit_tbl, attacker)
        if mod == false or mod == 0 then return 0, true end
        if type(mod) == "number" then dmg = math.max(0, mod) end
    end
    if dmg <= 0 then return 0, true end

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
            return 0, true
        end
        return dmg, false
    end

    if sess.native_demon and ent_exists(sess.avatar) and type(sess.avatar.set_health) == "function" then
        pcall(sess.avatar.set_health, sess.avatar, math.max(1, math.floor(sess.demon_hp + 0.5)))
    else
        set_player_health_pool(sess.player, sess.demon_hp, sess.demon_max_hp, sess.demon_armor, sess.demon_max_armor)
    end
    return dmg, false
end

local function query_nearby_entities(center, radius, ignore_ent)
    if physics and type(physics.overlap_sphere) == "function" then
        local ok, hits = pcall(physics.overlap_sphere, center, radius, { ignore = ignore_ent })
        if ok and type(hits) == "table" then return hits end
    end
    if physics and type(physics.entities_near) == "function" then
        local ok, hits = pcall(physics.entities_near, center, radius)
        if ok and type(hits) == "table" then return hits end
    end
    if player and type(player.all) == "function" then
        return player.all()
    end
    return {}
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
            if not ts.overheated and t >= (ts.next_shot_at or 0) then
                local tpos = (type(tent.position) == "function" and tent:position()) or nil
                if tpos then
                    local range = tonumber(ts.spec.range) or 1200
                    local best, best_d = nil, range
                    local candidates = query_nearby_entities(tpos, range, tent)
                    for _, cand in ipairs(candidates) do
                        if not same_ent(cand, tent) and ent_alive(cand) and type(cand.team) == "function" then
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
                        if ts.spec.projectile and entity and type(entity.spawn) == "function" then
                            local parg = resolve_runtime_decl("entityDef", ts.spec.projectile)
                            pcall(entity.spawn, parg or ts.spec.projectile, tpos, aim_yaw)
                        end
                    end
                end
            end
        end
    end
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

local function track_candidate_prop(ent)
    if not ent_exists(ent) then return end
    local k = ent_key(ent)
    if not k then return end
    local act, sp = find_bound_playable(ent)
    if act and sp then
        bound_props[k] = ent
        if sp.kind == "turret" and not turret_states[k] then
            turret_states[k] = {
                entity = ent,
                spec = sp,
                enabled = true,
                base_yaw = (type(ent.yaw) == "function" and ent:yaw()) or 0,
                heat = 0,
                overheated = false,
            }
        end
    end
end

local function untrack_candidate_prop(ent)
    local k = ent_key(ent)
    if k then
        bound_props[k] = nil
        turret_states[k] = nil
    end
end

local function seed_bound_props_if_no_lifecycle_hook()
    if is_client_realm() then return end
    if on and type(on.entity_created) == "function" then return end
    if props_seeded_fallback then return end
    if entity and type(entity.all) == "function" then
        props_seeded_fallback = true
        for _, ent in ipairs(entity.all()) do
            track_candidate_prop(ent)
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
        local dkey = ent_key(ply)
        if dkey and puppet_to_key[dkey] then return false end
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

    -- Event-driven O(k) bound-prop tracking (replays existing map entities on tick 1; zero entity.all() scans).
    if type(on.entity_created) == "function" then
        on.entity_created("playable:track_props", function(ent)
            track_candidate_prop(ent)
        end)
    end
    if type(on.entity_removed) == "function" then
        on.entity_removed("playable:untrack_props", function(ent)
            untrack_candidate_prop(ent)
        end)
    end

    local function try_use_playable_prop(ply)
        if not ent_exists(ply) then return false end
        if not next(bound_props) then return false end
        local ppos = type(ply.position) == "function" and ply:position() or nil
        if not ppos then return false end
        local ang = (type(ply.view_angles) == "function" and ply:view_angles())
            or { pitch = 0, yaw = (type(ply.yaw) == "function" and ply:yaw()) or 0 }
        local yr = math.rad(tonumber(ang.yaw) or 0)
        local fx, fy = math.cos(yr), math.sin(yr)

        local best_ent, best_action, best_spec, best_score = nil, nil, nil, 1e9
        for k, cand in pairs(bound_props) do
            if not ent_exists(cand) then
                bound_props[k] = nil
            elseif not same_ent(cand, ply) then
                local act, sp = find_bound_playable(cand)
                if act and sp and type(cand.position) == "function" then
                    local cpos = cand:position()
                    if cpos then
                        local dx = (cpos.x or 0) - (ppos.x or 0)
                        local dy = (cpos.y or 0) - (ppos.y or 0)
                        local dz = (cpos.z or 0) - (ppos.z or 0)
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
        on.before_player_input(SERVER_INPUT_KEY, function(ply_or_demon, cmd)
            local key = ent_key(ply_or_demon)
            local sess = key and sessions[key] or nil
            if not sess and key and puppet_to_key[key] then
                sess = sessions[puppet_to_key[key]]
            end
            if not sess and type(ply_or_demon.demon_owner) == "function" then
                local ok_o, owner = pcall(ply_or_demon.demon_owner, ply_or_demon)
                if ok_o and owner then
                    local okey = ent_key(owner)
                    sess = okey and sessions[okey] or nil
                end
            end
            if sess then
                local use_down = cmd:pressed("USE")
                    or (type(cmd.held) == "function" and cmd:held("USE") == true)
                    or (type(cmd.key_held) == "function" and cmd:key_held("E") == true)
                    or false
                prev_use_held[sess.key] = use_down
                process_session_input(sess, cmd)
            elseif key then
                local use_down = cmd:pressed("USE")
                    or (type(cmd.held) == "function" and cmd:held("USE") == true)
                    or (type(cmd.key_held) == "function" and cmd:key_held("E") == true)
                    or false
                local use_edge = use_down and not prev_use_held[key]
                prev_use_held[key] = use_down
                local recently_reverted = (now_s() - (last_revert_at[key] or -99.0)) < 0.20
                if use_edge and not recently_reverted and try_use_playable_prop(ply_or_demon) then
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
            local from_avatar = false
            if not sess and puppet_to_key[vkey] then
                sess = sessions[puppet_to_key[vkey]]
                from_avatar = true
            end
            if not sess then return nil end

            -- While a native idDemonPlayer is active, ignore stray splash on the hidden Marine carrier.
            if sess.native_demon and not from_avatar then
                return false
            end

            local amt = (type(info) == "table" and tonumber(info.amount or info.damage)) or tonumber(info) or 0
            local attacker = type(info) == "table" and info.attacker or nil
            if attacker and (same_ent(attacker, sess.player) or same_ent(attacker, sess.avatar)) then
                return false
            end
            local _, blocked = apply_demon_damage(sess, amt, info, attacker)
            if blocked or from_avatar or sess.spec.demount_on_zero ~= false then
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
                if owner_sess then
                    M.revert(owner_sess.player, owner_sess.native_demon and "depleted" or "host_killed")
                end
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
            bound_props = {}
            last_revert_at = {}
            prev_use_held = {}
            last_prox_scan_at = 0
            props_seeded_fallback = false
            resolved_decl_cache = {}
        end)
    end

    local last_t = now_s()
    on.tick(SERVER_TICK_KEY, function()
        local t = now_s()
        local dt = math.max(0.001, math.min(0.1, t - last_t))
        last_t = t

        for _, sess in pairs(copy_shallow(sessions)) do
            if not ent_exists(sess.player) or (not sess.native_demon and not ent_alive(sess.player)) then
                M.revert(sess.player, "disconnect")
            elseif sess.native_demon and (not ent_exists(sess.avatar) or not ent_alive(sess.avatar)) then
                M.revert(sess.player, "depleted")
            elseif sess.kind == "possess" and (not ent_exists(sess.avatar) or not ent_alive(sess.avatar)) then
                M.revert(sess.player, "host_killed")
            elseif sess.ends_at and sess.ends_at > 0 and t >= sess.ends_at then
                M.revert(sess.player, "expired")
            else
                if sess.root_motion_until and t >= sess.root_motion_until then
                    sess.root_motion_until = nil
                    if ent_exists(sess.avatar) and type(sess.avatar.set_root_motion) == "function" then
                        pcall(sess.avatar.set_root_motion, sess.avatar, 0.0)
                    end
                end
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

                if sess.native_demon and ent_exists(sess.avatar) and type(sess.avatar.health) == "function" then
                    local prev_hp = sess.demon_hp
                    sync_live_demon_vitals(sess)
                    if sess.demon_hp ~= prev_hp then
                        sess.dirty_net = true
                    end
                end

                if type(sess.spec.on_tick) == "function" then
                    sess.spec.on_tick(sess, dt)
                end
                if sess.dirty_net then
                    sess.dirty_net = false
                    replicate_session(sess, false)
                end
            end
        end

        -- O(k) proximity contact check (~10 Hz) over tracked bound runes/vehicles (zero entity.all()).
        if next(bound_props) ~= nil and (t - last_prox_scan_at) >= 0.10
           and player and type(player.all) == "function" then
            last_prox_scan_at = t
            for _, ply in ipairs(player.all()) do
                local pkey = ent_key(ply)
                if pkey and not sessions[pkey] and ent_alive(ply)
                   and (t - (last_revert_at[pkey] or -99.0)) >= 2.0
                   and type(ply.position) == "function" then
                    local ppos = ply:position()
                    if ppos then
                        for bkey, cand in pairs(bound_props) do
                            if not ent_exists(cand) then
                                bound_props[bkey] = nil
                            elseif not same_ent(cand, ply) and type(cand.position) == "function" then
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

function M.hud_state(ply, expected_id)
    local target = ply
    if not target and player and type(player.local_player) == "function" then
        target = player.local_player()
    end
    local want = type(expected_id) == "string" and strip_folder_prefix(expected_id) or nil
    local t = now_s()

    if not is_client_realm() then
        local key = ent_key(target)
        local sess = key and sessions[key] or nil
        if not sess then return nil end
        local sid = strip_folder_prefix(tostring(sess.spec and sess.spec.id or ""))
        if want and sid ~= want then return nil end
        sync_live_demon_vitals(sess)
        local ab_out = {}
        for _, ab in ipairs(sess.spec.abilities or {}) do
            local st = sess.ability_state[ab.id] or {}
            local max_cd = tonumber(ab.cooldown) or 0
            local charges = tonumber(st.charges) or ab.charges or 1
            local max_charges = tonumber(st.max_charges) or ab.charges or 1
            local rem = 0
            if charges <= 0 then
                rem = math.max(0, (tonumber(st.ready_at) or 0) - t)
            elseif charges < max_charges and (tonumber(st.recharge_at) or 0) > t then
                rem = math.max(0, st.recharge_at - t)
            end
            ab_out[#ab_out + 1] = {
                id = ab.id,
                label = ab.label or ab.id,
                icon = ab.icon,
                bind = ab.bind or ab.slot,
                slot = ab.slot,
                charges = charges,
                max_charges = max_charges,
                cooldown = rem,
                max_cooldown = max_cd,
                ready = charges > 0 and (tonumber(st.ready_at) or 0) <= (t + 0.01),
                active = st.active == true,
            }
        end
        return {
            id = sess.spec.id,
            title = sess.spec.label,
            kind = sess.kind,
            health = math.floor((sess.demon_hp or 0) + 0.5),
            max_health = math.floor((sess.demon_max_hp or sess.spec.health or 100) + 0.5),
            armor = math.floor((sess.demon_armor or 0) + 0.5),
            max_armor = math.floor((sess.demon_max_armor or 0) + 0.5),
            timer = (sess.ends_at and sess.ends_at > 0) and math.max(0, sess.ends_at - t) or 0,
            max_timer = tonumber(sess.spec.duration) or 0,
            heat = sess.heat or 0,
            overheated = sess.overheated == true,
            abilities = ab_out,
        }
    end

    local payload = nil
    if ent_exists(target) and type(target.net_var) == "function" then
        local ok_v, v = pcall(target.net_var, target, "sh_playable")
        if ok_v and type(v) == "table" and v.active == true then payload = v end
    end
    if not payload and client_state.active and type(client_state.payload) == "table" then
        payload = client_state.payload
    end
    if not payload or payload.active ~= true then return nil end

    local pid = tostring(payload.id or payload.archetype or "")
    if want and strip_folder_prefix(pid) ~= want then return nil end
    local spec = specs[pid] or specs[strip_folder_prefix(pid)]
        or vehicle_specs[pid] or turret_specs[pid] or M.spec_of(pid) or {}
    local ab_out = {}
    for _, ab in ipairs(spec.abilities or {}) do
        local cd = payload.cooldowns and payload.cooldowns[ab.id] or {}
        local charges = tonumber(cd.charges) or ab.charges or 1
        local max_charges = tonumber(cd.max_charges) or ab.charges or 1
        local rem = math.max(0, (tonumber(cd.ready_at) or 0) - t)
        ab_out[#ab_out + 1] = {
            id = ab.id,
            label = ab.label or ab.id,
            icon = ab.icon,
            bind = ab.bind or ab.slot,
            slot = ab.slot,
            charges = charges,
            max_charges = max_charges,
            cooldown = rem,
            max_cooldown = tonumber(ab.cooldown) or 0,
            ready = charges > 0 and rem <= 0.01,
            active = cd.active == true,
        }
    end
    return {
        id = pid,
        title = payload.label or spec.label or pid,
        kind = payload.kind or spec.kind or "demon",
        health = tonumber(payload.hp) or 0,
        max_health = tonumber(payload.max_hp) or tonumber(spec.health) or 100,
        armor = tonumber(payload.armor) or 0,
        max_armor = tonumber(payload.max_armor) or tonumber(spec.armor) or 0,
        timer = ((tonumber(payload.ends_at) or 0) > 0) and math.max(0, tonumber(payload.ends_at) - t) or 0,
        max_timer = tonumber(payload.duration or spec.duration) or 0,
        heat = tonumber(payload.heat) or 0,
        overheated = payload.overheated == true,
        abilities = ab_out,
    }
end

function M.register(id, spec)
    local norm = normalize_spec(id, spec)
    specs[id] = norm
    specs[strip_folder_prefix(id)] = norm
    ensure_client_demon_publisher()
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
    specs[strip_folder_prefix(id)] = norm
    ensure_client_demon_publisher()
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
    ensure_client_demon_publisher()
    install_server_hooks()

    local clean = strip_folder_prefix(id)
    if not is_client_realm() and on and type(on.spawn) == "function" then
        pcall(on.spawn, clean, function(ent)
            track_candidate_prop(ent)
        end)
    end
    props_seeded_fallback = false
    seed_bound_props_if_no_lifecycle_hook()

    if not is_client_realm() and on and type(on.player_use) == "function" then
        on.player_use("playable:turret_use:" .. clean, function(ply, used_ent)
            if not ent_exists(used_ent) then return end
            local pkey = ent_key(ply)
            if pkey and not M.is_transformed(ply) and (now_s() - (last_revert_at[pkey] or -99.0)) < 0.20 then return end
            local def = ent_def_name(used_ent) or ""
            if (strip_folder_prefix(def) == clean or def:find(clean, 1, true)) and
               (norm.mode == "mountable" or norm.mode == "hybrid") then
                if M.is_transformed(ply) then
                    local s = M.session(ply)
                    if not s or (now_s() - (s.started_at or 0)) > 0.25 then
                        M.revert(ply, "dismount")
                    end
                else
                    M.mount_turret(ply, used_ent, norm)
                end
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
        else
            local authored = M.spec_of(decl_name)
            if type(authored) == "table" and authored.demon_def and not reg.demon_def_explicit then
                reg.demon_def = authored.demon_def
            end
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
        kind = reg.kind
    end
    archetype_bindings[clean] = reg

    local function matches_bound_ent(ent)
        local edef = ent_def_name(ent) or ""
        return strip_folder_prefix(edef) == clean or edef:find(clean, 1, true) ~= nil
    end

    install_server_hooks()
    if not is_client_realm() and on then
        if type(on.spawn) == "function" then
            pcall(on.spawn, clean, function(ent)
                track_candidate_prop(ent)
            end)
        end
        props_seeded_fallback = false
        seed_bound_props_if_no_lifecycle_hook()

        if type(on.player_use) == "function" then
            on.player_use("playable:bind_use:" .. clean, function(ply, used_ent)
                if not ent_exists(used_ent) or not matches_bound_ent(used_ent) then return end
                local pkey = ent_key(ply)
                if pkey and not M.is_transformed(ply) and (now_s() - (last_revert_at[pkey] or -99.0)) < 0.20 then return end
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
    local snap = capture_marine_snapshot(ply)
    local pos = (type(ply.position) == "function" and ply:position()) or vec3(0, 0, 0)
    local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }
    local yaw = tonumber(ang.yaw) or ((type(ply.yaw) == "function" and ply:yaw()) or 0)

    local dur = tonumber(opts.duration) or spec.duration or 0
    local hp = tonumber(opts.health) or spec.health
    local ar = tonumber(opts.armor) or spec.armor

    local avatar = nil
    local owns_avatar = false
    local native_demon = false
    local bound_avatar_to_player = false

    if spec.kind == "demon" then
        assert(type(ply.become_demon) == "function",
            "playable.transform requires player:become_demon support for playable demons")
        local demon_def = resolve_demon_entitydef(spec, opts)
        local demon, why = ply:become_demon(demon_def, {
            health = hp,
            camera_distance = spec.camera and spec.camera.distance or 165,
            fov = spec.camera and spec.camera.fov or 96,
        })
        if not ent_exists(demon) then
            return nil, why or "become_demon_failed"
        end
        avatar = demon
        native_demon = true
    else
        -- Vehicle mode: spawn/adopt vehicle prop once and bind it to the player via idEntity::Bind.
        avatar = opts.avatar_entity
        if not ent_exists(avatar) then
            avatar = spawn_vehicle_actor(spec, pos, yaw)
            owns_avatar = ent_exists(avatar)
        end
        if ent_exists(avatar) and type(avatar.bind) == "function" then
            pcall(avatar.bind, avatar, ply, true)
            bound_avatar_to_player = true
        end
        if type(ply.set_opacity) == "function" then pcall(ply.set_opacity, ply, 0.0) end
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
    end

    local attachments = spawn_attachments(spec, avatar)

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
    local pkey = ent_exists(avatar) and ent_key(avatar) or nil
    local slot = type(ply.slot) == "function" and select(2, pcall(ply.slot, ply)) or nil
    local sess = {
        key = key,
        slot = slot,
        kind = spec.kind or "demon",
        native_demon = native_demon,
        bound_avatar_to_player = bound_avatar_to_player,
        player = ply,
        demon = native_demon and avatar or nil,
        avatar = avatar,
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
        ability_state = ab_state,
        source_node = opts.source_node or opts.rune,
        dirty_net = false,
    }
    sessions[key] = sess
    if pkey then puppet_to_key[pkey] = key end

    if not native_demon and spec.animations and spec.animations.idle then
        set_avatar_anim_dedup(sess, spec.animations.idle, false)
    end
    if spec.sound_enter then play_cue_sound(spec.sound_enter, avatar or ply) end
    if spec.fx_enter then play_cue_fx(spec.fx_enter, avatar or ply) end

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
    local orig_team = type(target_ai.team) == "function" and select(2, pcall(target_ai.team, target_ai)) or nil

    configure_possessed_ai(target_ai, ply)
    if type(ply.set_opacity) == "function" then pcall(ply.set_opacity, ply, 0.0) end
    local bound_avatar_to_player = false
    if mode == "tether" then
        if type(target_ai.set_solid) == "function" then pcall(target_ai.set_solid, target_ai, false) end
        if type(ply.set_position) == "function" then pcall(ply.set_position, ply, ai_pos) end
        if type(target_ai.bind) == "function" then
            pcall(target_ai.bind, target_ai, ply, true)
            bound_avatar_to_player = true
        end
    else
        if type(ply.set_invulnerable) == "function" then pcall(ply.set_invulnerable, ply, true) end
        if type(ply.set_move_type) == "function" then pcall(ply.set_move_type, ply, "freeze") end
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
        bound_avatar_to_player = bound_avatar_to_player,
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
    local bound_player_to_avatar = false
    if type(ply.bind) == "function" then
        pcall(ply.bind, ply, turret_ent, false)
        bound_player_to_avatar = true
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
        bound_player_to_avatar = bound_player_to_avatar,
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

function M.demon(ply)
    local sess = M.session(ply)
    return (sess and sess.native_demon) and sess.avatar or nil
end

return M
