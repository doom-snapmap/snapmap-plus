-- frontier.lua -- Generalized Phase 8 Frontier Domain SDK over the Snapmap+
-- DOOM 2016 Engine API.
--
-- Covers custom equipment ("throwable" and "shoulder"), validated 18-class
-- status effects & powerups, perks/runes, pinata loot rules, interactive
-- cursor/video/SWF GUI terminals with validated client->host sh_term_click RPC,
-- threat-weighted adaptive music director with hysteresis, 11-language voice
-- transmissions & persistent audio logs, codex popup dispatch (0x7F),
-- atmosphere themes (render.environment_area + audio.set_area_environment),
-- universal TEAM_ONE allied idAI2 squadmates (with optional bot.add), and
-- wave_director strictly enforcing SnapMap's <= 12 active AI ceiling.

local hud = require("hud")
local combat = require("combat")
local world = require("world")

local M = {}

M.MAX_ACTIVE_AI = 12

M.STATUS_EFFECT_CLASSES = {
    "idStatusEffect",
    "idStatusEffect_Haste",
    "idStatusEffect_BonusDamage",
    "idStatusEffect_Regeneration",
    "idStatusEffect_Invulnerability",
    "idStatusEffect_InvisibilityCoop",
    "idStatusEffect_InvisibilityMP",
    "idStatusEffect_Invisibility",
    "idStatusEffect_Berzerk",
    "idStatusEffect_Juggernaut",
    "idStatusEffect_EnvironmentSuit",
    "idStatusEffect_MagneticShield",
    "idStatusEffect_SlowMotion",
    "idStatusEffect_ChargeAttack",
    "idStatusEffect_GroundPound",
    "idStatusEffect_SpecialWeapon",
    "idStatusEffect_CarryingObject",
    "idStatusEffect_GameChallengeEvent",
}

M.LANGUAGES = {
    "english", "french", "italian", "german", "spanish",
    "latam", "portuguese", "polish", "russian", "japanese", "tchinese",
}

local status_class_set = {}
for _, cls in ipairs(M.STATUS_EFFECT_CLASSES) do status_class_set[cls] = true end

local equipment_defs = {}
local equipment_cd = {}        -- player_key -> { [id] = ready_at }
local equipment_owned = {}     -- player_key -> { [id] = boolean }
local status_defs = {}
local active_effects = {}      -- entity_key -> { [id] = { ends_at, spec, target } }
local perk_defs = {}
local player_perks = {}        -- player_key -> { [id] = state }
local pinata_rules = {}
local terminals = {}           -- id -> terminal spec & runtime state
local terminal_sessions = {}   -- player_key -> { id, entity, player }
local terminal_closed_at = {}  -- player_key -> close timestamp (suppresses tail of LMB click)
local audiologs = {}
local squadmate_defs = {}
local active_squadmates = {}   -- unit_key -> squadmate runtime
local wave_directors = {}      -- director_id -> wave director controller
local music_directors = {}
local prev_use_held = {}       -- player_key -> previous frame E/USE key state
local last_orb_scan_at = 0

local tracked_entities = {}    -- ent_key -> entity
local tracked_actors = {}      -- ent_key -> non-player actor / team entity
local tracked_props = {}       -- ent_key -> non-player positioned world prop
local tracked_orbs = {}        -- ent_key -> { ent = entity, se = status_def }
local entities_seeded = false

local server_installed = false
local client_installed = false
local active_transmission = nil
local transmission_hud_pub = nil
local client_terminal = {
    active = false,
    data = nil,
    watched_ply = nil,
    watched_key = nil,
    net_hook = nil,
    paint_hooked = false,
    mouse_was_down = false,
    esc_was_down = false,
    movie = nil,
    movie_name = nil,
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
        or type(e.fire_output) == "function"
end

local function ent_method(e, name)
    if e == nil then return nil end
    local tp = type(e)
    if tp == "table" then
        local fn = e[name]
        return type(fn) == "function" and fn or nil
    end
    if tp == "userdata" then
        local ok, fn = pcall(function() return e[name] end)
        return (ok and type(fn) == "function") and fn or nil
    end
    return nil
end

local function ent_exists(e)
    if not is_entity_like(e) then return false end
    local fn = ent_method(e, "exists")
    if fn then
        local ok, v = pcall(fn, e)
        return ok and v == true
    end
    return true
end

local function ent_def_name(e)
    if not ent_exists(e) then return nil end
    local fn = ent_method(e, "definition")
    if fn then
        local ok, d = pcall(fn, e)
        if ok and type(d) == "string" then return d end
    end
    if type(e) == "table" and type(e.decl) == "function" then
        local ok, d = pcall(e.decl, e)
        if ok and type(d) == "string" then return d end
    end
    return nil
end

local handle_term_rpc

local function ent_alive(e)
    if not ent_exists(e) then return false end
    local fn = ent_method(e, "alive")
    if fn then
        local ok, v = pcall(fn, e)
        return ok and v == true
    end
    return true
end

local function ent_is_player(e)
    if not ent_exists(e) then return false end
    local fn = ent_method(e, "is_player")
    if fn then
        local ok, v = pcall(fn, e)
        return ok and v == true
    end
    return false
end

local function ent_key(e)
    if not e then return nil end
    local sid_fn = ent_method(e, "spawn_id")
    if sid_fn then
        local ok, sid = pcall(sid_fn, e)
        if ok and sid ~= nil then return "sid:" .. tostring(sid) end
    end
    if type(e) == "table" or ent_is_player(e) then
        local sl_fn = ent_method(e, "slot")
        if sl_fn then
            local ok, sl = pcall(sl_fn, e)
            if ok and sl ~= nil then return "slot:" .. tostring(sl) end
        end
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

local function copy_shallow(src)
    local out = {}
    if type(src) == "table" then
        for k, v in pairs(src) do out[k] = v end
    end
    return out
end

local function strip_prefix(raw)
    if type(raw) ~= "string" then return "" end
    return (raw:gsub("\\", "/"):gsub("%.decl$", "")
        :gsub("^mods/[^/]+/", "")
        :gsub("^entities/", "")
        :gsub("^environments/", "")
        :gsub("^sounds/", "")
        :gsub("^effects/", "")
        :gsub("^decls/[^/]+/", ""))
end

local function non_empty(s)
    return (type(s) == "string" and s ~= "") and s or nil
end

local function decode_json(str)
    if type(str) ~= "string" or str == "" then return nil end
    local pos, n = 1, #str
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
            if num ~= nil then tokens[#tokens + 1] = { kind = "num", val = num }
            elseif w == "true" or w == "yes" then tokens[#tokens + 1] = { kind = "bool", val = true }
            elseif w == "false" or w == "no" then tokens[#tokens + 1] = { kind = "bool", val = false }
            else tokens[#tokens + 1] = { kind = "word", val = w } end
            i = j
        end
    end
    local idx = 1
    local function parse_block()
        local out, list = {}, {}
        while idx <= #tokens do
            local t = tokens[idx]
            if t.kind == "}" then idx = idx + 1; break end
            if t.kind == "{" then
                idx = idx + 1
                for k, v in pairs(parse_block()) do out[k] = v end
            else
                local key = tostring(t.val)
                idx = idx + 1
                local nxt = tokens[idx]
                if not nxt or nxt.kind == "}" then
                    list[#list + 1] = t.val
                elseif nxt.kind == "{" then
                    idx = idx + 1
                    local sub = parse_block()
                    if key == "wave" or key == "page" or key == "item" or key == "drop" then
                        list[#list + 1] = sub
                    elseif out[key] ~= nil then
                        if type(out[key]) ~= "table" or out[key]._list ~= true then
                            out[key] = { _list = true, out[key] }
                        end
                        out[key][#out[key] + 1] = sub
                    else
                        out[key] = sub
                    end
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

local function hydrate_json_fields(tbl)
    if type(tbl) ~= "table" then return tbl end
    if type(tbl.pages_json) == "string" and tbl.pages == nil then tbl.pages = decode_json(tbl.pages_json) end
    if type(tbl.stems_json) == "string" and tbl.stems == nil then tbl.stems = decode_json(tbl.stems_json) end
    if type(tbl.waves_json) == "string" and tbl.waves == nil then tbl.waves = decode_json(tbl.waves_json) end
    if type(tbl.drops_json) == "string" and tbl.drops == nil then tbl.drops = decode_json(tbl.drops_json) end
    if type(tbl.abilities_json) == "string" and tbl.abilities == nil then tbl.abilities = decode_json(tbl.abilities_json) end
    if type(tbl.restrict_json) == "string" and tbl.restrict == nil then tbl.restrict = decode_json(tbl.restrict_json) end
    return tbl
end

local function resolve_decl_arg(decl_type, raw_name)
    if type(raw_name) ~= "string" or raw_name == "" then return raw_name end
    local clean = strip_prefix(raw_name)
    if type(decl) == "table" or type(decl) == "function" then
        local ok_own, d_own = pcall(decl, decl_type, clean)
        if ok_own and d_own then return clean end
        if type(decl) == "table" and type(decl.list) == "function" then
            local ok_l, list = pcall(decl.list, decl_type, { prefix = "mods/" })
            if ok_l and type(list) == "table" then
                local suf = "/" .. clean:lower()
                for _, cand in ipairs(list) do
                    if type(cand) == "string" and cand:lower():sub(-#suf) == suf then
                        return type(native) == "function" and native(cand) or cand
                    end
                end
            end
        end
        if type(native) == "function" then
            local nat = native(clean)
            local ok_s, ds = pcall(decl, decl_type, nat)
            if ok_s and ds then return nat end
        end
    end
    return raw_name
end

local function resolve_localized_subtitle(sub, explicit_lang)
    if sub == nil then return "" end
    local active_lang = explicit_lang
    if not active_lang and type(platform) == "function" then
        local ok_p, pinfo = pcall(platform)
        if ok_p and type(pinfo) == "table" and type(pinfo.language) == "string" then
            active_lang = pinfo.language:lower()
        end
    end
    active_lang = (active_lang or "english"):lower()
    if active_lang == "latin_spanish" then active_lang = "latam" end
    if active_lang == "chinese" then active_lang = "tchinese" end

    if type(sub) == "table" then
        return tostring(sub[active_lang] or sub.english or sub.en or next(sub) and select(2, next(sub)) or "")
    end
    local s = tostring(sub)
    if s:sub(1, 5):lower() == "#str_" and type(text) == "function" then
        local ok_t, resolved = pcall(text, s)
        if ok_t and type(resolved) == "string" and resolved ~= "" then
            return resolved
        end
    end
    return s
end

-- ---- Client-Realm Diegetic 3D World Terminal & Native Transmission Driver ----

local send_terminal_rpc

local function sync_terminal_movie(mv, d)
    if not mv or type(d) ~= "table" then return end
    local pages = type(d.pages) == "table" and d.pages or {}
    local page_idx = clamp(tonumber(d.page) or 1, 1, math.max(1, #pages))
    local cur_page = pages[page_idx]
    local body_txt = type(cur_page) == "table" and (cur_page.body or cur_page.subtitle or cur_page.text or "")
        or tostring(cur_page or d.subtitle or "")
    local buttons = (type(cur_page) == "table" and type(cur_page.buttons) == "table" and cur_page.buttons)
        or (type(d.buttons) == "table" and d.buttons)
        or { { id = "confirm", label = "ACTIVATE" }, { id = "__close", label = "EXIT" } }
    if type(mv.set_value) == "function" then
        pcall(mv.set_value, mv, "terminal_id", tostring(d.id or ""))
        pcall(mv.set_value, mv, "title", resolve_localized_subtitle(d.title or d.id or "TERMINAL"))
        pcall(mv.set_value, mv, "body", resolve_localized_subtitle(body_txt))
        pcall(mv.set_value, mv, "page", page_idx)
        pcall(mv.set_value, mv, "button_count", #buttons)
        for bi, btn in ipairs(buttons) do
            pcall(mv.set_value, mv, "button_" .. bi .. "_id", tostring(btn.id or ""))
            pcall(mv.set_value, mv, "button_" .. bi .. "_label", resolve_localized_subtitle(btn.label or btn.id or ""))
        end
    end
    if type(mv.call) == "function" then
        pcall(mv.call, mv, "refresh")
    end
end

local function quad_lerp_3d(sq, u, v)
    local tl, tr, br, bl = sq.tl, sq.tr, sq.br, sq.bl
    local iu, iv = 1.0 - u, 1.0 - v
    local w00, w10, w11, w01 = iu * iv, u * iv, u * v, iu * v
    return {
        x = tl.x * w00 + tr.x * w10 + br.x * w11 + bl.x * w01,
        y = tl.y * w00 + tr.y * w10 + br.y * w11 + bl.y * w01,
        z = tl.z * w00 + tr.z * w10 + br.z * w11 + bl.z * w01,
    }
end

local function project_terminal_uv_rect(sq, u0, v0, u1, v1)
    if type(sq) ~= "table" or not sq.tl or not sq.tr or not sq.br or not sq.bl then return nil end
    if not ui or type(ui.world_to_screen) ~= "function" then return nil end
    local x1, y1 = ui.world_to_screen(quad_lerp_3d(sq, u0, v0))
    local x2, y2 = ui.world_to_screen(quad_lerp_3d(sq, u1, v0))
    local x3, y3 = ui.world_to_screen(quad_lerp_3d(sq, u1, v1))
    local x4, y4 = ui.world_to_screen(quad_lerp_3d(sq, u0, v1))
    if not (x1 and y1 and x2 and y2 and x3 and y3 and x4 and y4) then return nil end
    local area2 = math.abs((x1 * y2 - y1 * x2) + (x2 * y3 - y2 * x3) + (x3 * y4 - y3 * x4) + (x4 * y1 - y4 * x1))
    if area2 < 2.0 then return nil end
    return { x1, y1, x2, y2, x3, y3, x4, y4 }
end

local function point_in_quad_2d(px, py, q)
    local pos_n, neg_n = 0, 0
    for i = 1, 4 do
        local j = (i % 4) + 1
        local ax, ay = q[i * 2 - 1], q[i * 2]
        local bx, by = q[j * 2 - 1], q[j * 2]
        local cross = (bx - ax) * (py - ay) - (by - ay) * (px - ax)
        if cross > 1e-4 then pos_n = pos_n + 1
        elseif cross < -1e-4 then neg_n = neg_n + 1 end
    end
    return not (pos_n > 0 and neg_n > 0)
end

local function paint_active_terminal(h)
    if not client_terminal.active or type(client_terminal.data) ~= "table" then return end
    local d = client_terminal.data
    local has_movie = false
    if client_terminal.movie and type(h.movie) == "function" then
        local ok_mv, queued = pcall(h.movie, client_terminal.movie)
        has_movie = ok_mv and queued == true
    end

    local pages = type(d.pages) == "table" and d.pages or {}
    local page_idx = clamp(tonumber(d.page) or 1, 1, math.max(1, #pages))
    local cur_page = pages[page_idx]
    local body_txt = type(cur_page) == "table" and (cur_page.body or cur_page.subtitle or cur_page.text or "")
        or tostring(cur_page or d.subtitle or "")
    local buttons = (type(cur_page) == "table" and type(cur_page.buttons) == "table" and cur_page.buttons)
        or (type(d.buttons) == "table" and d.buttons)
        or { { id = "confirm", label = "ACTIVATE" }, { id = "__close", label = "EXIT" } }

    local cx_raw, cy_raw, cur_on = 0, 0, false
    if ui and type(ui.cursor) == "function" then
        cx_raw, cy_raw, cur_on = ui.cursor()
    end
    cx_raw = tonumber(cx_raw) or 0
    cy_raw = tonumber(cy_raw) or 0
    local down = cur_on and ui and type(ui.key_down) == "function" and ui.key_down("MOUSE1") == true
    local clicked = down and not client_terminal.mouse_was_down
    client_terminal.mouse_was_down = down

    local sq = d.screen_quad
    local outer_q = project_terminal_uv_rect(sq, 0.0, 0.0, 1.0, 1.0)
    if not has_movie and outer_q and type(h.quad) == "function" then
        h.quad(outer_q, { 0.03, 0.05, 0.08, 0.90 })
        local hdr_q = project_terminal_uv_rect(sq, 0.0, 0.0, 1.0, 0.14)
        if hdr_q then h.quad(hdr_q, { 0.08, 0.22, 0.30, 0.92 }) end
        if type(h.text) == "function" then
            local tx = (outer_q[1] + outer_q[3]) * 0.5
            local ty = (outer_q[2] + outer_q[4]) * 0.5 + 8
            h.text(tx, ty, resolve_localized_subtitle(d.title or d.id or "TERMINAL"):upper(),
                { align = "center", scale = 0.95, color = { 0.34, 0.84, 0.98, 0.98 } })
            if body_txt ~= "" then
                local body_q = project_terminal_uv_rect(sq, 0.08, 0.22, 0.92, 0.34)
                if body_q then
                    local bx_c = (body_q[1] + body_q[3] + body_q[5] + body_q[7]) * 0.25
                    local by_c = (body_q[2] + body_q[4] + body_q[6] + body_q[8]) * 0.25 - 6
                    h.text(bx_c, by_c, resolve_localized_subtitle(body_txt),
                        { align = "center", scale = 0.82, color = { 0.88, 0.93, 0.96, 0.95 } })
                end
            end
        end
    end

    local sw = tonumber(h.width) or 1280
    local sh = tonumber(h.height) or 720
    local scale_2d = math.min(sw / 1280.0, sh / 720.0)
    local ox_2d = (sw / scale_2d - 1280.0) * 0.5
    local oy_2d = (sh / scale_2d - 720.0) * 0.5

    for bi, btn in ipairs(buttons) do
        local r = type(btn.rect) == "table" and btn.rect or nil
        local vx = r and tonumber(r[1] or r.x) or 260
        local vy = r and tonumber(r[2] or r.y) or (300 + (bi - 1) * 72)
        local vw = r and tonumber(r[3] or r.w) or 760
        local vh = r and tonumber(r[4] or r.h) or 54
        local u0, v0 = clamp(vx / 1280.0, 0, 1), clamp(vy / 720.0, 0, 1)
        local u1, v1 = clamp((vx + vw) / 1280.0, 0, 1), clamp((vy + vh) / 720.0, 0, 1)
        local bq = project_terminal_uv_rect(sq, u0, v0, u1, v1)
        local hot = false
        if bq then
            hot = cur_on and point_in_quad_2d(cx_raw, cy_raw, bq)
            if not has_movie and type(h.quad) == "function" then
                h.quad(bq, hot and { 0.14, 0.36, 0.48, 0.95 } or { 0.08, 0.14, 0.20, 0.88 })
                if type(h.text) == "function" then
                    local bcx = (bq[1] + bq[3] + bq[5] + bq[7]) * 0.25
                    local bcy = (bq[2] + bq[4] + bq[6] + bq[8]) * 0.25 - 7
                    h.text(bcx, bcy, resolve_localized_subtitle(btn.label or btn.id),
                        { align = "center", scale = 0.86, color = { 1, 1, 1, 0.96 } })
                end
            end
        else
            -- Headless / entity-less fallback hit-test only (draws zero 2D HUD boxes).
            local lx = cx_raw / scale_2d - ox_2d
            local ly = cy_raw / scale_2d - oy_2d
            hot = cur_on and lx >= vx and lx <= (vx + vw) and ly >= vy and ly <= (vy + vh)
        end
        if hot and clicked then
            send_terminal_rpc(d.id, btn.id, btn.action or "click")
        end
    end
end

local function close_client_terminal_ui()
    if not client_terminal.active then return end
    client_terminal.active = false
    client_terminal.data = nil
    client_terminal.mouse_was_down = false
    client_terminal.esc_was_down = false
    client_terminal.e_was_down = false
    client_terminal.opened_at = 0
    if client_terminal.paint_hooked and on and type(on.unhook) == "function" then
        pcall(on.unhook, "hud_paint", "frontier:terminal_gui")
        client_terminal.paint_hooked = false
    end
    if client_terminal.input_hooked and on and type(on.unhook) == "function" then
        pcall(on.unhook, "before_input_event", "frontier:terminal_input")
        client_terminal.input_hooked = false
    end
    if client_terminal.movie then
        pcall(function() client_terminal.movie:hide() end)
        client_terminal.movie = nil
        client_terminal.movie_name = nil
    end
    if ui and type(ui.set_cursor) == "function" then
        pcall(ui.set_cursor, false)
    end
    if on and type(on.unhook) == "function" then
        pcall(on.unhook, "camera", "frontier:terminal_cam")
    end
end

local function open_client_terminal_ui(data)
    local prev_page = client_terminal.data and client_terminal.data.page or nil
    client_terminal.data = data
    if not client_terminal.active then
        client_terminal.active = true
        client_terminal.mouse_was_down = true -- debounce initial click
        client_terminal.e_was_down = true     -- debounce opening E press
        client_terminal.opened_at = now_s()
        if ui and type(ui.set_cursor) == "function" then
            pcall(ui.set_cursor, true)
        end
        local movie_src = data.video or data.movie or data.swf
        if movie_src and movie_src ~= "" and ui and type(ui.movie) == "function" then
            local stem = strip_prefix(movie_src):gsub("%.bswf$", ""):gsub("%.swf$", ""):gsub("%.bk2$", "")
            local ok_m, mv = pcall(ui.movie, stem)
            if ok_m and mv then
                client_terminal.movie = mv
                client_terminal.movie_name = stem
                if type(mv.on) == "function" then
                    pcall(mv.on, mv, "click", function(btn_id, action)
                        if client_terminal.active and client_terminal.data then
                            send_terminal_rpc(client_terminal.data.id, btn_id, action or "click")
                        end
                    end)
                    pcall(mv.on, mv, "close", function()
                        if client_terminal.active and client_terminal.data then
                            send_terminal_rpc(client_terminal.data.id, "__close", "close")
                        end
                    end)
                end
                sync_terminal_movie(mv, data)
                pcall(function() mv:show() end)
            end
        end
        if on and type(on.hud_paint) == "function" and not client_terminal.paint_hooked then
            on.hud_paint("frontier:terminal_gui", paint_active_terminal)
            client_terminal.paint_hooked = true
        end
        if on and type(on.before_input_event) == "function" and not client_terminal.input_hooked then
            on.before_input_event("frontier:terminal_input", function(ev)
                if not client_terminal.active or not client_terminal.data then return true end
                if type(ev) == "table" and ev.kind == "key" and ev.down == true then
                    local k = type(ev.key) == "string" and ev.key:lower() or ""
                    if k == "escape" or (k == "e" and (now_s() - (client_terminal.opened_at or 0)) > 0.25) then
                        send_terminal_rpc(client_terminal.data.id, "__close", "close")
                        return false
                    end
                end
                return true
            end)
            client_terminal.input_hooked = true
        end
        if data.cam_origin and on and type(on.camera) == "function" then
            pcall(on.camera, "frontier:terminal_cam", function(_, view)
                local d = client_terminal.data
                if not client_terminal.active or not d or not d.cam_origin then return nil end
                return {
                    origin = vec3(d.cam_origin),
                    angles = d.cam_angles or (view and view.angles) or { pitch = 0, yaw = 0, roll = 0 },
                    fov = tonumber(d.fov) or 78,
                    drawviewer = false,
                }
            end)
        end
    elseif client_terminal.movie and prev_page ~= data.page then
        sync_terminal_movie(client_terminal.movie, data)
    end
end

send_terminal_rpc = function(term_id, button_id, action)
    if not net then return false end
    local payload = {
        terminal = tostring(term_id or ""),
        button = tostring(button_id or ""),
        action = tostring(action or "click"),
    }
    if is_client_realm() then
        if type(net.send) == "function" then
            return net.send("host", "sh_term_click", payload)
        end
    else
        -- Solo or host loopback: invoke server validator directly.
        if handle_term_rpc then
            local lp = player and type(player.local_player) == "function" and player.local_player() or nil
            return handle_term_rpc(-1, payload, lp)
        end
    end
    return false
end

local function present_native_transmission(speaker, sub, dur, opts)
    if sub == "" then return false end
    if hud and type(hud.is_default_theme) == "function" and not hud.is_default_theme() then
        return false
    end
    if ui and type(ui.queue_native_transmission) == "function" then
        local ok_q, queued = pcall(ui.queue_native_transmission, {
            speaker = speaker,
            text = sub,
            duration = dur,
            face = type(opts) == "table" and opts.face or nil,
            intro = type(opts) == "table" and opts.intro == true or false,
            encrypted = type(opts) == "table" and opts.encrypted == true or false,
            decryption_mode = type(opts) == "table" and opts.decryption_mode or nil,
            replace = true,
        })
        if ok_q and queued == true then return true end
    end
    return false
end

local function install_client_hooks()
    if client_installed then return end
    if not on then return end
    client_installed = true

    if not transmission_hud_pub and hud and type(hud.publish_transmission) == "function"
       and type(on.hud_collect) == "function" and type(on.hud_paint) == "function" then
        local ok_p, pub = pcall(hud.publish_transmission, "frontier_transmission", {
            state = function()
                local tr = active_transmission
                if not tr then return nil end
                local rem = tr.ends_at - now_s()
                if rem <= 0 then
                    active_transmission = nil
                    return nil
                end
                return {
                    speaker = tr.speaker,
                    subtitle = tr.subtitle,
                    text = tr.subtitle,
                    duration_s = tr.duration_s,
                    remaining_s = rem,
                    face = tr.face,
                }
            end,
        })
        if ok_p and pub then transmission_hud_pub = pub end
    end

    if net and type(net.on) == "function" then
        net.on("sh_transmission", function(_, packet)
            if not is_client_realm() or type(packet) ~= "table" then return end
            local dur = math.max(0.5, tonumber(packet.duration) or 4.5)
            local speaker = resolve_localized_subtitle(tostring(packet.speaker or "VEGA"))
            local sub = resolve_localized_subtitle(packet.subtitle)
            active_transmission = {
                speaker = speaker,
                subtitle = sub,
                duration_s = dur,
                ends_at = now_s() + dur,
                face = packet.face,
            }
            present_native_transmission(speaker, sub, dur, packet)
            if packet.sound and audio then
                if tostring(packet.sound):find("%.wav$") and type(audio.play_wav) == "function" then
                    pcall(audio.play_wav, packet.sound)
                elseif type(audio.post_event) == "function" then
                    local ev = strip_prefix(packet.sound)
                    if not ev:find("^play_") then ev = "play_" .. ev end
                    pcall(audio.post_event, ev)
                end
            end
        end)
    end

    if type(on.tick) == "function" then
        on.tick("frontier:client_tick", function()
            if active_transmission and now_s() >= active_transmission.ends_at then
                active_transmission = nil
            end
            local lp = player and type(player.local_player) == "function" and player.local_player() or nil
            if ent_exists(lp) then
                local lp_key = ent_key(lp)
                if not is_client_realm() then
                    client_terminal.watched_ply = lp
                    client_terminal.watched_key = lp_key
                    local tsess = lp_key and terminal_sessions[lp_key] or nil
                    if tsess and type(tsess.net_payload) == "table" and tsess.net_payload.open == true then
                        open_client_terminal_ui(tsess.net_payload)
                    elseif client_terminal.active then
                        close_client_terminal_ui()
                    end
                else
                    if client_terminal.watched_key ~= lp_key and type(on.net_var) == "function" then
                        if client_terminal.net_hook then
                            pcall(function() client_terminal.net_hook:remove() end)
                            client_terminal.net_hook = nil
                        end
                        client_terminal.watched_ply = lp
                        client_terminal.watched_key = lp_key
                        local ok_h, nh = pcall(on.net_var, lp, "sh_terminal", function(ent, val)
                            if not same_ent(ent, lp) then return end
                            if type(val) == "table" and val.open == true then open_client_terminal_ui(val)
                            else close_client_terminal_ui() end
                        end)
                        if ok_h and nh then client_terminal.net_hook = nh end
                    end
                    if type(lp.net_var) == "function" then
                        local ok_v, val = pcall(lp.net_var, lp, "sh_terminal")
                        if ok_v then
                            if type(val) == "table" and val.open == true then open_client_terminal_ui(val)
                            elseif client_terminal.active then close_client_terminal_ui() end
                        end
                    end
                end
            elseif client_terminal.active then
                close_client_terminal_ui()
            end

            if client_terminal.active and ui and type(ui.key_down) == "function" then
                local esc = ui.key_down("ESCAPE") == true
                if esc and not client_terminal.esc_was_down and client_terminal.data then
                    send_terminal_rpc(client_terminal.data.id, "__close", "close")
                end
                client_terminal.esc_was_down = esc
                local e_key = ui.key_down("E") == true
                if e_key and not client_terminal.e_was_down
                   and (now_s() - (client_terminal.opened_at or 0)) > 0.25
                   and client_terminal.data then
                    send_terminal_rpc(client_terminal.data.id, "__close", "close")
                end
                client_terminal.e_was_down = e_key
            end
        end)
    end

    if type(on.map_end) == "function" then
        on.map_end(function()
            close_client_terminal_ui()
            active_transmission = nil
            client_terminal.watched_ply = nil
            client_terminal.watched_key = nil
            if client_terminal.net_hook then
                pcall(function() client_terminal.net_hook:remove() end)
                client_terminal.net_hook = nil
            end
        end)
    end
end

-- ---- Server-Realm Frontier Runtime Hooks ----

local function resolve_sender_player(sender_peer_idx, fallback_ply)
    if fallback_ply and ent_exists(fallback_ply) then return fallback_ply end
    if net and type(net.peer) == "function" and sender_peer_idx ~= nil then
        local ok_p, peer = pcall(net.peer, sender_peer_idx)
        if ok_p and peer and type(peer.player) == "function" then
            local ok_pl, ply = pcall(peer.player, peer)
            if ok_pl and ent_exists(ply) then return ply end
        end
    end
    if sender_peer_idx == -1 and player and type(player.local_player) == "function" then
        return player.local_player()
    end
    if player and type(player.all) == "function" then
        for _, p in ipairs(player.all()) do
            if net and type(net.player_peer) == "function" and net.player_peer(p) == sender_peer_idx then
                return p
            end
        end
    end
    return nil
end

handle_term_rpc = function(sender_idx, payload, explicit_ply)
    if type(payload) ~= "table" then return false end
    local ply = resolve_sender_player(sender_idx, explicit_ply)
    if not ent_exists(ply) then return false end
    local pkey = ent_key(ply)
    local sess = pkey and terminal_sessions[pkey] or nil
    local term_id = non_empty(strip_prefix(tostring(payload.terminal or ""))) or (sess and sess.id) or ""
    local tdef = terminals[term_id] or (sess and terminals[sess.id])
    if not tdef then return false end
    if tdef.locked then return false end

    -- Range validation (anti-spoof): player must be within reach of the terminal entity if one exists.
    local tent = (sess and sess.entity) or tdef.entity
    if ent_exists(tent) and type(ply.distance) == "function" then
        local ok_d, dist = pcall(ply.distance, ply, tent)
        local max_d = tonumber(tdef.max_distance or tdef.use_distance) or 260
        if ok_d and type(dist) == "number" and dist > max_d then
            M.close_terminal(ply)
            return false
        end
    end

    local btn_id = tostring(payload.button or "")
    if btn_id == "__close" or payload.action == "close" then
        M.close_terminal(ply)
        return true
    end

    local button_spec = nil
    if type(tdef.buttons) == "table" then
        for _, b in ipairs(tdef.buttons) do
            if tostring(b.id) == btn_id then button_spec = b; break end
        end
    end
    if not button_spec and type(tdef.pages) == "table" then
        for _, pg in ipairs(tdef.pages) do
            if type(pg) == "table" and type(pg.buttons) == "table" then
                for _, b in ipairs(pg.buttons) do
                    if tostring(b.id) == btn_id then button_spec = b; break end
                end
            end
        end
    end

    if button_spec and button_spec.next_page and sess then
        sess.page = tonumber(button_spec.next_page) or 1
        if type(ply.set_net_var) == "function" then
            local cur = copy_shallow(sess.net_payload)
            cur.page = sess.page
            sess.net_payload = cur
            pcall(ply.set_net_var, ply, "sh_terminal", cur)
        end
    end

    local pin_to_fire = (button_spec and button_spec.output_pin)
        or (payload.action == "purchase" and "OnPurchase")
        or (payload.action == "unlock" and "OnUnlock")
        or (payload.action == "code" and "OnCodeAccepted")
        or "OnUsed"
    if ent_exists(tent) and type(tent.fire_output) == "function" then
        pcall(tent.fire_output, tent, pin_to_fire, ply)
    end
    if button_spec and type(button_spec.on_click) == "function" then
        button_spec.on_click(ply, tent, button_spec)
    end
    if type(tdef.on_click) == "function" then
        tdef.on_click(ply, tent or tdef, btn_id, payload)
    end
    if button_spec and button_spec.close_on_click then
        M.close_terminal(ply)
    end
    return true
end

local function is_ai_actor(e, director)
    if not ent_alive(e) then return false end
    if director and e == director.node then return false end
    if ent_is_player(e) then return false end
    if type(e) == "userdata" then
        if ai ~= nil then
            local mt_fn = ent_method(e, "monster_type")
            if mt_fn then
                local ok_m, mt = pcall(mt_fn, e)
                if ok_m and mt ~= nil then return true end
            end
        end
        local mh_fn = ent_method(e, "max_health")
        if mh_fn then
            local ok_h, mh = pcall(mh_fn, e)
            if ok_h and type(mh) == "number" and mh > 0 then return true end
        end
        local dname = strip_prefix(ent_def_name(e) or "")
        return dname:sub(1, 3) == "ai/"
    end
    if e._is_ai ~= nil then return e._is_ai == true end
    local cls_fn = ent_method(e, "class")
    if cls_fn then
        local ok_c, cls = pcall(cls_fn, e)
        if ok_c and type(cls) == "string" then
            return cls == "idAI2" or cls:sub(1, 4) == "idAI"
        end
    end
    local dname = strip_prefix(ent_def_name(e) or "")
    return dname:sub(1, 3) == "ai/"
end

local function match_orb_status_def(e)
    if not ent_exists(e) then return nil end
    local edef = ent_def_name(e) or ""
    if edef == "" then return nil end
    local eclean = strip_prefix(edef)
    local seen_se = {}
    for _, se in pairs(status_defs) do
        if se.orb_def and not seen_se[se] then
            seen_se[se] = true
            local orb_clean = strip_prefix(se.orb_def)
            if eclean == orb_clean or edef:find(orb_clean, 1, true) then
                return se
            end
        end
    end
    return nil
end

local function track_entity(e)
    if not ent_exists(e) then return end
    local k = ent_key(e)
    if k == nil then return end
    tracked_entities[k] = e
    if not ent_is_player(e) then
        if ent_method(e, "position") ~= nil then
            tracked_props[k] = e
        end
        if is_ai_actor(e, nil) or (type(e) == "table" and type(e.team) == "function") then
            tracked_actors[k] = e
        end
        local se = match_orb_status_def(e)
        if se then
            tracked_orbs[k] = { ent = e, se = se }
        end
    end
end

local function untrack_entity(e)
    if not e then return end
    local k = ent_key(e)
    if k == nil then return end
    tracked_entities[k] = nil
    tracked_actors[k] = nil
    tracked_props[k] = nil
    tracked_orbs[k] = nil
end

local function reclassify_tracked_orbs()
    for k, e in pairs(tracked_props) do
        if ent_exists(e) then
            local se = match_orb_status_def(e)
            if se then tracked_orbs[k] = { ent = e, se = se } end
        else
            tracked_props[k] = nil
            tracked_orbs[k] = nil
        end
    end
end

local function seed_tracked_entities_once()
    if entities_seeded or is_client_realm() then return end
    entities_seeded = true
    if entity and type(entity.all) == "function" then
        for _, e in ipairs(entity.all()) do
            track_entity(e)
        end
    end
end

local function count_live_hostile_ai(director)
    local alive = 0
    local own_keys = {}
    for i = #director.active_units, 1, -1 do
        local u = director.active_units[i]
        if ent_alive(u) then
            alive = alive + 1
            local uk = ent_key(u)
            if uk ~= nil then own_keys[uk] = true end
        else
            untrack_entity(u)
            table.remove(director.active_units, i)
        end
    end
    local total_ai = alive
    for k, e in pairs(tracked_actors) do
        if not ent_exists(e) then
            tracked_actors[k] = nil
            tracked_entities[k] = nil
            tracked_props[k] = nil
        elseif not ent_alive(e) then
            tracked_actors[k] = nil
        elseif not own_keys[k] and is_ai_actor(e, director) then
            total_ai = total_ai + 1
        end
    end
    return total_ai, alive
end

local function expand_wave_plan(wave, default_actor)
    if type(wave) ~= "table" then return {} end
    if wave._expanded then return wave._expanded end
    local plan = {}
    if type(wave.pool) == "table" and #wave.pool > 0 then
        local cap_budget = tonumber(wave.budget)
        local used = 0
        for _, entry in ipairs(wave.pool) do
            if type(entry) == "table" then
                local c = math.max(1, math.floor(tonumber(entry.count) or 1))
                local act = entry.actor or entry.def or default_actor or "ai/demon/imp_coop"
                for _ = 1, c do
                    if cap_budget and used >= cap_budget then break end
                    plan[#plan + 1] = act
                    used = used + 1
                end
            end
        end
    else
        local c = math.max(1, math.floor(tonumber(wave.count or wave.budget) or 1))
        local act = wave.actor or wave.def or default_actor or "ai/demon/imp_coop"
        for _ = 1, c do plan[#plan + 1] = act end
    end
    wave._expanded = plan
    return plan
end

local function tick_wave_directors(t)
    for _, wd in pairs(wave_directors) do
        if wd.running and not wd.paused and not wd.completed then
            local total_map_ai, own_alive = count_live_hostile_ai(wd)
            local cap = math.min(M.MAX_ACTIVE_AI, wd.max_alive)
            local wave = wd.waves[wd.wave_index]

            if not wave then
                wd.completed = true
                wd.running = false
                if ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                    pcall(wd.node.fire_output, wd.node, "OnAllWavesComplete")
                end
                if type(wd.spec.on_complete) == "function" then wd.spec.on_complete(wd) end
            elseif wd.in_intermission then
                if t >= wd.intermission_ends_at then
                    wd.in_intermission = false
                    wd.spawned_in_wave = 0
                    if ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                        pcall(wd.node.fire_output, wd.node, "OnWaveStart")
                    end
                    if type(wd.spec.on_wave_start) == "function" then wd.spec.on_wave_start(wd, wd.wave_index, wave) end
                end
            else
                local plan = expand_wave_plan(wave, wd.spec.default_actor)
                local target_count = math.max(1, #plan)
                local interval = math.max(0.0, tonumber(wave.interval) or 0.35)
                while wd.spawned_in_wave < target_count and total_map_ai < cap and own_alive < cap and
                      t >= (wd.next_spawn_at or 0) do
                    wd.next_spawn_at = t + interval
                    local spawn_pt = wd.spawn_points[((wd.spawned_in_wave) % math.max(1, #wd.spawn_points)) + 1]
                        or (ent_exists(wd.node) and type(wd.node.position) == "function" and wd.node:position())
                        or vec3(0, 0, 0)
                    local actor_def = plan[wd.spawned_in_wave + 1] or wave.actor or wd.spec.default_actor or "ai/demon/imp_coop"
                    local rarg = resolve_decl_arg("entityDef", actor_def)
                    local spawned = nil
                    if type(wd.spec.spawn_fn) == "function" then
                        spawned = wd.spec.spawn_fn(actor_def, spawn_pt, wave, wd)
                    elseif entity and type(entity.spawn) == "function" then
                        local ok_s, e = pcall(entity.spawn, rarg, vec3(spawn_pt), 0)
                        if ok_s then spawned = e end
                    end
                    if not spawned then break end
                    track_entity(spawned)
                    if wd.spec.team and type(spawned.set_team) == "function" then
                        pcall(spawned.set_team, spawned, wd.spec.team)
                    end
                    if wave.elite_effect then
                        M.apply_status_effect(spawned, wave.elite_effect)
                    end
                    if type(wave.mutators) == "table" then
                        for _, mut in ipairs(wave.mutators) do
                            M.apply_status_effect(spawned, mut)
                        end
                    end
                    wd.active_units[#wd.active_units + 1] = spawned
                    wd.spawned_in_wave = wd.spawned_in_wave + 1
                    total_map_ai = total_map_ai + 1
                    own_alive = own_alive + 1
                    if wave.boss and ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                        pcall(wd.node.fire_output, wd.node, "OnBossSpawned", spawned)
                    end
                    if interval > 0 then break end
                end

                if wd.spawned_in_wave >= target_count and own_alive == 0 then
                    if ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                        pcall(wd.node.fire_output, wd.node, "OnWaveCleared")
                    end
                    if type(wd.spec.on_wave_cleared) == "function" then
                        wd.spec.on_wave_cleared(wd, wd.wave_index, wave)
                    end
                    wd.wave_index = wd.wave_index + 1
                    if wd.waves[wd.wave_index] then
                        wd.in_intermission = true
                        wd.intermission_ends_at = t + (tonumber(wd.spec.cooldown) or 4.0)
                        if ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                            pcall(wd.node.fire_output, wd.node, "OnIntermissionStart")
                        end
                    else
                        wd.completed = true
                        wd.running = false
                        if ent_exists(wd.node) and type(wd.node.fire_output) == "function" then
                            pcall(wd.node.fire_output, wd.node, "OnAllWavesComplete")
                        end
                        if type(wd.spec.on_complete) == "function" then wd.spec.on_complete(wd) end
                    end
                end
            end
        end
    end
end

local function tick_music_directors(t)
    for _, md in pairs(music_directors) do
        if md.running then
            local threat = 0
            local has_boss = false
            if type(md.spec.threat_fn) == "function" then
                threat, has_boss = md.spec.threat_fn()
                threat = tonumber(threat) or 0
            else
                for k, e in pairs(tracked_actors) do
                    if not ent_exists(e) then
                        tracked_actors[k] = nil
                        tracked_entities[k] = nil
                        tracked_props[k] = nil
                    elseif not ent_alive(e) then
                        tracked_actors[k] = nil
                    elseif ent_method(e, "team") ~= nil then
                        local tm_fn = ent_method(e, "team")
                        local ok_tm, tm = pcall(tm_fn, e)
                        if ok_tm and tm == "TEAM_TWO" then
                            local mh_fn = ent_method(e, "max_health")
                            local max_hp = (mh_fn and mh_fn(e)) or 100
                            if max_hp >= 1500 then has_boss = true; threat = threat + 6
                            elseif max_hp >= 500 then threat = threat + 2.5
                            else threat = threat + 1 end
                        end
                    end
                end
            end

            local desired = "ambient"
            local heavy_key = md.stems.heavy_combat and "heavy_combat" or (md.stems.heavy and "heavy" or nil)
            local light_key = md.stems.light_combat and "light_combat" or (md.stems.combat and "combat" or nil)
            if (has_boss or (md.boss_threshold and threat >= md.boss_threshold)) and md.stems.boss then
                desired = "boss"
            elseif threat >= (md.heavy_threshold or 5) and heavy_key then
                desired = heavy_key
            elseif threat > 0 and light_key then
                desired = light_key
            end

            if desired ~= md.state then
                local is_escalating = (desired ~= "ambient")
                local delay = is_escalating and md.enter_delay or md.exit_delay
                if delay <= 0 then
                    md.set_state(desired)
                elseif md.pending_state ~= desired then
                    md.pending_state = desired
                    md.pending_since = t
                elseif (t - md.pending_since) >= delay then
                    md.set_state(desired)
                end
            else
                md.pending_state = nil
            end
        end
    end
end

local function tick_squadmates()
    for ukey, sq in pairs(copy_shallow(active_squadmates)) do
        local u = sq.entity
        if not ent_alive(u) then
            active_squadmates[ukey] = nil
            if sq.marker then pcall(function() sq.marker:remove() end) end
        else
            local leader = sq.leader or (player and type(player.all) == "function" and player.all({ alive = true })[1])
            if sq.order == "follow" and ent_exists(leader) and type(u.distance) == "function" then
                local ok_d, dist = pcall(u.distance, u, leader)
                if ok_d and type(dist) == "number" and dist > (sq.spec.follow_radius or 220) then
                    local lpos = type(leader.position) == "function" and leader:position() or nil
                    if lpos and type(u.move_to) == "function" then
                        pcall(u.move_to, u, lpos)
                    end
                end
            elseif sq.order == "hold" and sq.hold_pos and type(u.move_to) == "function" then
                local ok_d, dist = pcall(u.distance, u, sq.hold_pos)
                if ok_d and type(dist) == "number" and dist > 96 then
                    pcall(u.move_to, u, sq.hold_pos)
                end
            elseif sq.order == "focus_target" and ent_alive(sq.focus_target) then
                if type(u.set_enemy) == "function" then
                    pcall(u.set_enemy, u, sq.focus_target)
                end
            end
        end
    end
end

local function tick_status_effects(t)
    for ekey, map in pairs(copy_shallow(active_effects)) do
        for id, eff in pairs(copy_shallow(map)) do
            if not ent_exists(eff.target) or (eff.ends_at > 0 and t >= eff.ends_at) then
                map[id] = nil
                if ent_exists(eff.target) and eff.prev_speed and type(eff.target.set) == "function" then
                    pcall(eff.target.set, eff.target, "speedScalar", eff.prev_speed)
                end
                if type(eff.spec.on_expire) == "function" then
                    pcall(eff.spec.on_expire, eff.target, eff.spec)
                end
            elseif type(eff.spec.on_tick) == "function" then
                eff.spec.on_tick(eff.target, eff.spec)
            end
        end
        if next(map) == nil then active_effects[ekey] = nil end
    end
end

local function install_server_hooks()
    install_client_hooks()
    if server_installed or is_client_realm() or not on then return end
    server_installed = true
    seed_tracked_entities_once()

    if type(on.entity_created) == "function" then
        on.entity_created("frontier:entity_created", track_entity)
    end
    if type(on.entity_removed) == "function" then
        on.entity_removed("frontier:entity_removed", untrack_entity)
    end

    if net and type(net.on) == "function" then
        net.on("sh_term_click", function(sender_idx, payload)
            handle_term_rpc(sender_idx, payload, nil)
        end, { from = "any", args = { "table" } })
    end

    local function try_use_world_prop(ply)
        if not ent_exists(ply) then return false end
        if not next(terminals) and not next(audiologs) then return false end
        local ppos = type(ply.position) == "function" and ply:position() or nil
        if not ppos then return false end
        local ang = (type(ply.view_angles) == "function" and ply:view_angles())
            or { pitch = 0, yaw = (type(ply.yaw) == "function" and ply:yaw()) or 0 }
        local yr = math.rad(tonumber(ang.yaw) or 0)
        local fx, fy = math.cos(yr), math.sin(yr)

        local best_kind, best_ent, best_def, best_score = nil, nil, nil, 1e9
        for k, cand in pairs(tracked_props) do
            if not ent_exists(cand) then
                tracked_props[k] = nil
                tracked_entities[k] = nil
                tracked_orbs[k] = nil
            elseif not same_ent(cand, ply) and type(cand.position) == "function" then
                local raw_def = ent_def_name(cand) or ""
                local clean = strip_prefix(raw_def)
                local kind, def = nil, nil

                for tid, td in pairs(terminals) do
                    if not td.locked and ((td.entity and same_ent(td.entity, cand))
                       or (raw_def ~= "" and (clean == tid or raw_def:find(tid, 1, true)))) then
                        kind, def = "terminal", td
                        break
                    end
                end
                if not kind and raw_def ~= "" then
                    for aid, al in pairs(audiologs) do
                        if clean == aid or raw_def:find(aid, 1, true) then
                            kind, def = "audiolog", al
                            break
                        end
                    end
                end

                if kind and def then
                    local cpos = cand:position()
                    if cpos then
                        local dx, dy, dz = (cpos.x or 0) - (ppos.x or 0), (cpos.y or 0) - (ppos.y or 0), (cpos.z or 0) - (ppos.z or 0)
                        local planar = math.sqrt(dx * dx + dy * dy)
                        local max_d = tonumber(def.use_distance or def.max_distance) or 140.0
                        if planar <= max_d and math.abs(dz) <= 110.0 then
                            local cos_a = (planar > 1e-3) and ((dx * fx + dy * fy) / planar) or 1.0
                            if planar <= 78.0 or cos_a >= 0.30 then
                                local score = planar - (cos_a * 24.0)
                                if score < best_score then
                                    best_kind, best_ent, best_def, best_score = kind, cand, def, score
                                end
                            end
                        end
                    end
                end
            end
        end

        if not best_ent then return false end
        if best_kind == "terminal" then
            local pkey = ent_key(ply)
            if pkey and terminal_closed_at[pkey] and (now_s() - terminal_closed_at[pkey]) < 0.35 then
                return false
            end
            return M.open_terminal(ply, best_ent, best_def) == true
        elseif best_kind == "audiolog" and type(best_def.play) == "function" then
            best_def.play(ply, best_ent)
            return true
        end
        return false
    end

    if type(on.weapon_fire) == "function" then
        on.weapon_fire("frontier:terminal_inhibit_fire", function(ply)
            local pkey = ent_key(ply)
            if not pkey then return nil end
            if terminal_sessions[pkey] then return false end
            if terminal_closed_at[pkey] and (now_s() - terminal_closed_at[pkey]) < 0.25 then return false end
            return nil
        end)
    end

    if type(on.before_player_input) == "function" then
        on.before_player_input("frontier:input", function(ply, cmd)
            local pkey = ent_key(ply)
            if not pkey then return end

            local use_pr = cmd:pressed("USE")
            local e_down = type(cmd.key_held) == "function" and cmd:key_held("E") == true or false
            local use_edge = use_pr or (e_down and not prev_use_held[pkey])
            prev_use_held[pkey] = use_pr or e_down

            -- Close open terminal if player presses USE/E (after 0.25s debounce), or inhibit primary weapon fire while open / just closed.
            local tsess = terminal_sessions[pkey]
            local recent_close = terminal_closed_at[pkey] and ((now_s() - terminal_closed_at[pkey]) < 0.35)
            if tsess or recent_close then
                cmd.inhibited = true
                if type(cmd.clear_button) == "function" then
                    cmd:clear_button("PRIMARY")
                    cmd:clear_button("ATTACK1")
                    cmd:clear_button("SECONDARY")
                    cmd:clear_button("ALTFIRE")
                end
            end
            if tsess then
                if use_edge and (now_s() - (tsess.opened_at or 0)) > 0.25 then
                    if type(cmd.clear_button) == "function" then cmd:clear_button("USE") end
                    M.close_terminal(ply)
                end
            elseif not recent_close and use_edge and try_use_world_prop(ply) then
                if type(cmd.clear_button) == "function" then cmd:clear_button("USE") end
            end

            -- Custom throwable / shoulder equipment trigger (deduplicated across id + path aliases).
            local seen_eq = {}
            for _, eq in pairs(equipment_defs) do
                if not seen_eq[eq] then
                    seen_eq[eq] = true
                    if M.has_equipment(ply, eq.id) then
                        local triggered = false
                        if eq.slot == "shoulder" or eq.slot == "aux" then
                            local mod_key = eq.key or eq.modifier or eq.bind_hint
                            if mod_key and type(cmd.key_held) == "function" then
                                local down = cmd:key_held(tostring(mod_key):upper()) == true
                                triggered = down and not eq._held_by[pkey]
                                eq._held_by[pkey] = down
                            else
                                triggered = cmd:pressed("QUICK_0") or cmd:pressed("ACTIVATE_ABILITY")
                            end
                        else
                            triggered = cmd:pressed("EQUIPMENT") or cmd:pressed("QUICK_USE")
                        end
                        if triggered then
                            if eq.slot == "throwable" and type(cmd.clear_button) == "function" then
                                cmd:clear_button("EQUIPMENT")
                                cmd:clear_button("QUICK_USE")
                            end
                            M.trigger_equipment(ply, eq.id)
                        end
                    end
                end
            end

            -- Perk air-control / air-dash input hooks.
            local perks = player_perks[pkey]
            if perks then
                for _, pst in pairs(perks) do
                    if type(pst.spec.on_input) == "function" then
                        pst.spec.on_input(ply, cmd, pst)
                    end
                end
            end
        end)
    end

    if type(on.before_loot_drop) == "function" then
        on.before_loot_drop("frontier:pinata", function(victim, info)
            for _, rule in pairs(pinata_rules) do
                if rule.enabled ~= false then
                    if not rule.predicate or rule.predicate(victim, info) then
                        if type(rule.on_drop) == "function" then
                            local verdict = rule.on_drop(victim, info, rule)
                            if verdict == false then return false end
                        end
                    end
                end
            end
            return nil
        end)
    end

    if type(on.peer_leave) == "function" then
        on.peer_leave("frontier:peer_leave", function(peer)
            local ply = peer and type(peer.player) == "function" and peer:player() or nil
            if ply then M.close_terminal(ply) end
            for pkey, sess in pairs(copy_shallow(terminal_sessions)) do
                if not ent_exists(sess.player) then terminal_sessions[pkey] = nil end
            end
        end)
    end

    if type(on.kill) == "function" then
        on.kill("frontier:kill", function(victim, info)
            local vkey = ent_key(victim)
            if vkey then
                tracked_actors[vkey] = nil
                if terminal_sessions[vkey] then M.close_terminal(victim) end
            end
            local attacker = type(info) == "table" and info.attacker or nil
            local akey = ent_key(attacker)
            if akey and player_perks[akey] then
                for _, pst in pairs(player_perks[akey]) do
                    if type(pst.spec.on_kill) == "function" then
                        pst.spec.on_kill(attacker, victim, info, pst)
                    end
                end
            end
        end)
    end

    if type(on.tick) == "function" then
        on.tick("frontier:server_tick", function()
            local t = now_s()
            tick_wave_directors(t)
            tick_music_directors(t)
            tick_squadmates()
            tick_status_effects(t)

            -- Event-tracked idProp_Coop proximity pickup check (~10 Hz) over tracked_orbs only (zero entity.all scans).
            if next(tracked_orbs) ~= nil and (t - last_orb_scan_at) >= 0.10
               and player and type(player.all) == "function" then
                last_orb_scan_at = t
                local players = player.all()
                for okey, rec in pairs(tracked_orbs) do
                    local cand, se = rec.ent, rec.se
                    local pos_fn = ent_method(cand, "position")
                    if not ent_exists(cand) or not pos_fn then
                        tracked_orbs[okey] = nil
                    else
                        local cpos = pos_fn(cand)
                        if cpos then
                            for _, ply in ipairs(players) do
                                local ppos_fn = ent_method(ply, "position")
                                if ent_alive(ply) and not same_ent(cand, ply) and ppos_fn then
                                    local ppos = ppos_fn(ply)
                                    if ppos then
                                        local dx = (cpos.x or 0) - (ppos.x or 0)
                                        local dy = (cpos.y or 0) - (ppos.y or 0)
                                        local dz = math.abs((cpos.z or 0) - (ppos.z or 0))
                                        if (dx * dx + dy * dy) <= (76.0 * 76.0) and dz <= 92.0 then
                                            tracked_orbs[okey] = nil
                                            if M.apply_status_effect(ply, se.id) and type(cand.remove) == "function" then
                                                pcall(cand.remove, cand)
                                            end
                                            break
                                        end
                                    end
                                end
                            end
                        end
                    end
                end
            end
        end)
    end

    if type(on.map_end) == "function" then
        on.map_end(function()
            terminal_sessions = {}
            equipment_cd = {}
            active_effects = {}
            player_perks = {}
            active_squadmates = {}
            prev_use_held = {}
            last_orb_scan_at = 0
            tracked_entities = {}
            tracked_actors = {}
            tracked_props = {}
            tracked_orbs = {}
            entities_seeded = false
            for _, md in pairs(music_directors) do
                if md.stop then pcall(md.stop) end
            end
            music_directors = {}
            wave_directors = {}
        end)
    end
end

-- ---- Public Frontier SDK Surface ----

function M.spec_of(decl_or_ent)
    if not decl_or_ent then return nil end
    if type(decl_or_ent) == "string" then
        local clean = strip_prefix(decl_or_ent)
        local tables = { equipment_defs, status_defs, perk_defs, terminals, audiologs, squadmate_defs }
        for _, t in ipairs(tables) do
            if t[decl_or_ent] then return copy_shallow(t[decl_or_ent]) end
            if t[clean] then return copy_shallow(t[clean]) end
        end
        if type(read_data) == "function" then
            local candidates = {
                decl_or_ent:find("%.decl$") and decl_or_ent or (decl_or_ent .. ".decl"),
                "entities/" .. clean .. ".decl",
                "environments/" .. clean .. ".decl",
                "sounds/" .. clean .. ".decl",
                "decls/statuseffect/" .. clean .. ".decl",
                "decls/perks/" .. clean .. ".decl",
                "decls/jumpboots/" .. clean .. ".decl",
                "decls/lootdrop/" .. clean .. ".decl",
                "decls/throwable/" .. clean .. ".decl",
            }
            for _, p in ipairs(candidates) do
                local ok_r, raw = pcall(read_data, p)
                if ok_r and type(raw) == "string" and raw ~= "" then
                    local parsed = parse_sdk_decl_text(raw)
                    if parsed then return hydrate_json_fields(parsed) end
                end
            end
        end
        return nil
    end

    local bag = {}
    local np_fn = ent_method(decl_or_ent, "node_props")
    if np_fn then
        local ok_np, np = pcall(np_fn, decl_or_ent)
        if ok_np and type(np) == "table" then
            for k, v in pairs(np) do bag[k] = v end
        end
    end
    local sp_fn = ent_method(decl_or_ent, "sh_props")
    if sp_fn then
        local ok_sp, sp = pcall(sp_fn, decl_or_ent)
        if ok_sp and type(sp) == "table" then
            for k, v in pairs(sp) do bag[k] = v end
        end
    end
    hydrate_json_fields(bag)
    return next(bag) ~= nil and bag or nil
end

-- 1. Custom Equipment ("throwable" & "shoulder")
function M.has_equipment(ply, id)
    if not ent_exists(ply) then return false end
    local clean = strip_prefix(tostring(id or ""))
    local eq = equipment_defs[id] or equipment_defs[clean]
    if not eq then return false end
    local pkey = ent_key(ply)
    local map = pkey and equipment_owned[pkey] or nil
    if map and map[eq.id] ~= nil then return map[eq.id] == true end
    return eq.grant_on_spawn ~= false
end

function M.grant_equipment(ply, id)
    if not ent_exists(ply) then return false, "invalid_player" end
    local clean = strip_prefix(tostring(id or ""))
    local eq = equipment_defs[id] or equipment_defs[clean]
    if not eq then return false, "unknown_equipment" end
    local pkey = ent_key(ply)
    equipment_owned[pkey] = equipment_owned[pkey] or {}
    equipment_owned[pkey][eq.id] = true
    return true
end

function M.revoke_equipment(ply, id)
    if not ent_exists(ply) then return false end
    local clean = strip_prefix(tostring(id or ""))
    local eq = equipment_defs[id] or equipment_defs[clean]
    if not eq then return false end
    local pkey = ent_key(ply)
    equipment_owned[pkey] = equipment_owned[pkey] or {}
    equipment_owned[pkey][eq.id] = false
    return true
end

function M.register_equipment(id, spec)
    assert(type(id) == "string" and id ~= "", "frontier.register_equipment needs an id")
    local authored = M.spec_of(id) or {}
    local eq = copy_shallow(authored)
    for k, v in pairs(spec or {}) do eq[k] = v end
    eq.id = strip_prefix(id)
    eq.slot = (eq.slot or "throwable"):lower()
    assert(eq.slot == "throwable" or eq.slot == "shoulder" or eq.slot == "aux",
        "equipment slot must be throwable, shoulder, or aux")
    eq.cooldown = math.max(0, tonumber(eq.cooldown) or 8.0)
    eq._held_by = {}
    if equipment_defs[eq.id] and equipment_defs[eq.id]._hud_pub then
        pcall(function() equipment_defs[eq.id]._hud_pub:remove() end)
    end
    equipment_defs[eq.id] = eq
    equipment_defs[id] = eq
    install_server_hooks()

    if hud and type(hud.publish_equipment) == "function" then
        local ok_p, pub = pcall(hud.publish_equipment, "frontier_eq_" .. eq.id, {
            label = eq.label or eq.name or eq.id,
            icon = eq.icon,
            slot = eq.slot,
            bind_hint = eq.bind_hint or eq.modifier or eq.key,
            sync = true,
            state = function(ply)
                local target = ply or (player and type(player.local_player) == "function" and player.local_player()) or nil
                if not M.has_equipment(target, eq.id) then return nil end
                local pkey = ent_key(target)
                local ready_at = pkey and equipment_cd[pkey] and equipment_cd[pkey][eq.id] or 0
                local rem = math.max(0, ready_at - now_s())
                local dur = math.max(0.001, eq.cooldown)
                local ready = rem <= 0.01
                return {
                    label = eq.label or eq.name or eq.id,
                    icon = eq.icon,
                    slot = eq.slot,
                    bind_hint = eq.bind_hint or eq.modifier or eq.key,
                    charges = ready and 1 or 0,
                    max_charges = 1,
                    ready = ready,
                    progress = ready and 1.0 or clamp(1.0 - rem / dur, 0, 1),
                }
            end,
        })
        if ok_p and pub then eq._hud_pub = pub end
    end
    return eq
end

function M.trigger_equipment(ply, id, opts)
    assert(ply ~= nil, "frontier.trigger_equipment needs a player")
    local clean = strip_prefix(tostring(id))
    local eq = equipment_defs[id] or equipment_defs[clean]
    if not eq then return false, "unknown_equipment" end
    local pkey = ent_key(ply)
    local t = now_s()
    equipment_cd[pkey] = equipment_cd[pkey] or {}
    if not (opts and opts.ignore_cooldown) and t < (equipment_cd[pkey][eq.id] or 0) then
        return false, "cooldown"
    end
    equipment_cd[pkey][eq.id] = t + eq.cooldown

    local pos = nil
    if type(ply.position) == "function" then
        local p = ply:position()
        if p then pos = vec3((p.x or 0), (p.y or 0), (p.z or 0) + 68) end
    end
    pos = pos or vec3(0, 0, 0)
    local ang = (type(ply.view_angles) == "function" and ply:view_angles()) or { pitch = 0, yaw = 0, roll = 0 }

    local use_cb = eq.on_use or eq.on_fire
    if type(use_cb) == "function" then
        use_cb(ply, eq, pos, ang)
    elseif eq.projectile and entity and type(entity.spawn) == "function" then
        local parg = resolve_decl_arg("entityDef", eq.projectile)
        local ok_sp, sp_ent = pcall(entity.spawn, parg, pos, tonumber(ang.yaw) or 0)
        if ok_sp and sp_ent then track_entity(sp_ent) end
    elseif tonumber(eq.damage) and tonumber(eq.damage) > 0 then
        combat.swing(ply, { amount = tonumber(eq.damage), range = tonumber(eq.range) or 260, half_angle = 35 })
    end
    return true
end

-- 2. Validated 18-Class Status Effects & Powerups
function M.register_status_effect(id, spec)
    assert(type(id) == "string" and id ~= "", "frontier.register_status_effect needs an id")
    local authored = M.spec_of(id) or {}
    local se = copy_shallow(authored)
    for k, v in pairs(spec or {}) do se[k] = v end
    se.id = strip_prefix(id)
    se.effect_class = se.effect_class or "idStatusEffect_Haste"
    assert(status_class_set[se.effect_class] == true,
        "invalid DOOM 2016 idStatusEffect C++ class: " .. tostring(se.effect_class))
    se.duration = tonumber(se.duration) or 10.0
    status_defs[se.id] = se
    status_defs[id] = se
    install_server_hooks()
    if se.orb_def then reclassify_tracked_orbs() end
    if se.orb_def and not is_client_realm() and on and type(on.touch) == "function" then
        local orb_clean = strip_prefix(se.orb_def)
        pcall(on.touch, "idProp_Coop", function(ent, toucher)
            if not ent_exists(ent) or not ent_exists(toucher) then return end
            if type(toucher.is_player) == "function" and not toucher:is_player() then return end
            local edef = ent_def_name(ent) or ""
            if strip_prefix(edef) == orb_clean or edef:find(orb_clean, 1, true) then
                if M.apply_status_effect(toucher, se.id) and type(ent.remove) == "function" then
                    pcall(ent.remove, ent)
                end
            end
        end)
    end
    return se
end

function M.apply_status_effect(target, id, opts)
    if not ent_exists(target) then return false, "invalid_target" end
    local clean = strip_prefix(tostring(id))
    local se = status_defs[id] or status_defs[clean]
    if not se and status_class_set[tostring(id)] then
        se = M.register_status_effect(tostring(id), { effect_class = tostring(id), duration = opts and opts.duration or 10 })
    end
    if not se then return false, "unknown_status_effect" end
    install_server_hooks()

    local ekey = ent_key(target)
    active_effects[ekey] = active_effects[ekey] or {}

    -- Enforce mutual-exclusion restriction list before applying.
    if type(se.restrict) == "table" then
        for _, rname in ipairs(se.restrict) do
            local rclean = strip_prefix(tostring(rname))
            if active_effects[ekey][rclean] then
                return false, "restricted"
            end
        end
    end

    local dur = tonumber(opts and opts.duration) or se.duration or 10.0
    local prev_speed = nil
    if se.speed_scale and type(target.get) == "function" and type(target.set) == "function" then
        local ok_g, cur_s = pcall(target.get, target, "speedScalar")
        prev_speed = (ok_g and type(cur_s) == "number") and cur_s or 1.0
        pcall(target.set, target, "speedScalar", prev_speed * tonumber(se.speed_scale))
    end
    if type(target.run_event) == "function" and se.decl_name then
        local darg = resolve_decl_arg("statusEffect", se.decl_name)
        pcall(target.run_event, target, "applyStatusEffect", darg)
    end
    active_effects[ekey][se.id] = {
        target = target,
        spec = se,
        prev_speed = prev_speed,
        ends_at = (dur > 0) and (now_s() + dur) or 0,
    }
    if type(se.on_apply) == "function" then se.on_apply(target, se) end
    return true
end

-- 3. Perks, Runes & Passive Upgrades
function M.register_perk(id, spec)
    assert(type(id) == "string" and id ~= "", "frontier.register_perk needs an id")
    local authored = M.spec_of(id) or {}
    local pk = copy_shallow(authored)
    for k, v in pairs(spec or {}) do pk[k] = v end
    pk.id = strip_prefix(id)
    perk_defs[pk.id] = pk
    perk_defs[id] = pk
    install_server_hooks()
    if pk.grant_on_spawn and not is_client_realm() then
        if player and type(player.all) == "function" then
            for _, p in ipairs(player.all()) do M.grant_perk(p, pk.id) end
        end
        if on and type(on.player_spawn) == "function" then
            on.player_spawn("frontier:perk_spawn:" .. pk.id, function(p)
                M.grant_perk(p, pk.id)
            end)
        end
    end
    return pk
end

function M.grant_perk(ply, id, opts)
    if not ent_exists(ply) then return false end
    local clean = strip_prefix(tostring(id))
    local pk = perk_defs[id] or perk_defs[clean]
    if not pk then return false, "unknown_perk" end
    local pkey = ent_key(ply)
    player_perks[pkey] = player_perks[pkey] or {}
    if player_perks[pkey][pk.id] then return true end

    local st = { player = ply, spec = pk, granted_at = now_s(), opts = opts }
    player_perks[pkey][pk.id] = st
    if pk.speed_scale and type(ply.set) == "function" then
        pcall(ply.set, ply, "speedScalar", tonumber(pk.speed_scale))
    end
    if pk.gravity_scale and type(ply.set_gravity) == "function" then
        pcall(ply.set_gravity, ply, tonumber(pk.gravity_scale))
    end
    if type(pk.on_grant) == "function" then pk.on_grant(ply, st) end
    return true
end

function M.revoke_perk(ply, id)
    if not ent_exists(ply) then return false end
    local clean = strip_prefix(tostring(id))
    local pkey = ent_key(ply)
    local st = pkey and player_perks[pkey] and player_perks[pkey][clean] or nil
    if not st then return false end
    player_perks[pkey][clean] = nil
    if st.spec.speed_scale and type(ply.set) == "function" then pcall(ply.set, ply, "speedScalar", 1.0) end
    if st.spec.gravity_scale and type(ply.set_gravity) == "function" then pcall(ply.set_gravity, ply, 1.0) end
    if type(st.spec.on_revoke) == "function" then st.spec.on_revoke(ply, st) end
    return true
end

function M.has_perk(ply, id)
    local pkey = ent_key(ply)
    local clean = strip_prefix(tostring(id))
    return pkey ~= nil and player_perks[pkey] ~= nil and player_perks[pkey][clean] ~= nil
end

-- 4. Pinata Loot Rules
function M.register_pinata(id, spec)
    assert(type(id) == "string" and id ~= "", "frontier.register_pinata needs an id")
    local authored = M.spec_of(id) or {}
    local rule = copy_shallow(authored)
    for k, v in pairs(spec or {}) do rule[k] = v end
    rule.id = strip_prefix(id)
    rule.enabled = (rule.enabled ~= false)
    if not rule.on_drop and type(rule.drops) == "table" then
        rule.on_drop = function(victim)
            if not ent_exists(victim) or not entity or type(entity.spawn) ~= "function" then return end
            local pos = (type(victim.position) == "function" and victim:position()) or vec3(0, 0, 0)
            for k, entry in pairs(rule.drops) do
                local item_def = type(entry) == "table" and (entry.entity or entry.item) or (type(k) == "string" and k)
                local chance = type(entry) == "table" and (tonumber(entry.chance) or 1.0) or (tonumber(entry) or 1.0)
                if item_def and math.random() <= chance then
                    local rarg = resolve_decl_arg("entityDef", item_def)
                    local ok_sp, sp_ent = pcall(entity.spawn, rarg, vec3(pos.x, pos.y, pos.z + 18), 0)
                    if ok_sp and sp_ent then track_entity(sp_ent) end
                end
            end
        end
    end
    pinata_rules[rule.id] = rule
    install_server_hooks()
    return rule
end

-- 5. Diegetic 3D World GUI, Cursor Terminals & Video Kiosks
function M.register_terminal(id_or_ent, spec)
    local id = (type(id_or_ent) == "string" and non_empty(strip_prefix(id_or_ent)))
        or (ent_exists(id_or_ent) and non_empty(strip_prefix(ent_def_name(id_or_ent) or "")))
        or (type(spec) == "table" and non_empty(strip_prefix(spec.id or "")))
        or "terminal"
    local authored = M.spec_of(id_or_ent) or {}
    local tdef = copy_shallow(authored)
    for k, v in pairs(spec or {}) do tdef[k] = v end
    tdef.id = id
    if type(id_or_ent) ~= "string" and ent_exists(id_or_ent) then
        tdef.entity = id_or_ent
        track_entity(id_or_ent)
    end
    terminals[id] = tdef
    local leaf = id:match("([^/]+)$")
    if leaf and not terminals[leaf] then terminals[leaf] = tdef end
    install_server_hooks()

    if not is_client_realm() and on then
        if type(on.player_use) == "function" then
            on.player_use("frontier:term_use:" .. id, function(ply, used_ent)
                if not ent_exists(used_ent) then return end
                local raw_def = ent_def_name(used_ent) or ""
                local udef = strip_prefix(raw_def)
                if (tdef.entity and same_ent(used_ent, tdef.entity)) or udef == id or raw_def:find(id, 1, true) then
                    local pkey = ent_key(ply)
                    if pkey and (terminal_sessions[pkey] or (terminal_closed_at[pkey] and (now_s() - terminal_closed_at[pkey]) < 0.35)) then
                        return
                    end
                    if not tdef.locked then M.open_terminal(ply, used_ent, tdef) end
                end
            end)
        end
        if type(on.node_input) == "function" then
            on.node_input(id, "Lock", function() tdef.locked = true end)
            on.node_input(id, "Unlock", function() tdef.locked = false end)
            on.node_input(id, "OpenTerminal", function(node, activator)
                if activator then M.open_terminal(activator, node, tdef) end
            end)
        end
    end
    return tdef
end

function M.open_terminal(ply, id_or_ent, explicit_spec)
    if not ent_exists(ply) or is_client_realm() then return false end
    install_server_hooks()
    local tent = (type(id_or_ent) ~= "string" and ent_exists(id_or_ent)) and id_or_ent or nil
    local matched_tdef = nil
    if tent then
        for _, td in pairs(terminals) do
            if same_ent(td.entity, tent) then
                matched_tdef = td
                break
            end
        end
    end
    local id = (type(id_or_ent) == "string" and non_empty(strip_prefix(id_or_ent)))
        or (matched_tdef and matched_tdef.id)
        or (tent and non_empty(strip_prefix(ent_def_name(tent) or "")))
        or (explicit_spec and non_empty(explicit_spec.id))
        or "terminal"
    local tdef = explicit_spec or matched_tdef or terminals[id] or M.register_terminal(id, {})
    if tdef.locked then return false, "locked" end
    tent = tent or tdef.entity
    if tent then track_entity(tent) end

    local cam_origin, cam_angles, screen_quad = nil, nil, tdef.screen_quad
    if ent_exists(tent) and type(tent.position) == "function" then
        local tpos = tent:position()
        local tyaw = (type(tent.yaw) == "function" and tent:yaw()) or 0
        local yr = math.rad(tyaw)
        local fx, fy = math.cos(yr), math.sin(yr)
        local rx, ry = -fy, fx
        local dist = tonumber(tdef.camera_distance) or 74
        cam_origin = { x = tpos.x + fx * dist, y = tpos.y + fy * dist, z = tpos.z + 52 }
        cam_angles = { pitch = 6, yaw = (tyaw + 180) % 360, roll = 0 }
        if type(screen_quad) ~= "table" then
            local sfwd = tonumber(tdef.screen_forward) or 10.0
            local sz = tonumber(tdef.screen_z) or 45.3
            local hw = (tonumber(tdef.screen_width) or 64.0) * 0.5
            local hh = (tonumber(tdef.screen_height) or 42.0) * 0.5
            local cx = tpos.x + fx * sfwd
            local cy = tpos.y + fy * sfwd
            local cz = tpos.z + sz
            screen_quad = {
                tl = { x = cx - rx * hw, y = cy - ry * hw, z = cz + hh },
                tr = { x = cx + rx * hw, y = cy + ry * hw, z = cz + hh },
                br = { x = cx + rx * hw, y = cy + ry * hw, z = cz - hh },
                bl = { x = cx - rx * hw, y = cy - ry * hw, z = cz - hh },
            }
        end
    end

    local net_payload = {
        open = true,
        id = tdef.id,
        title = tdef.title or tdef.label or tdef.name or tdef.id,
        subtitle = tdef.subtitle,
        video = tdef.video or tdef.movie or tdef.swf,
        fov = tonumber(tdef.fov) or 78,
        page = 1,
        pages = tdef.pages,
        buttons = tdef.buttons,
        cam_origin = cam_origin,
        cam_angles = cam_angles,
        screen_quad = screen_quad,
    }
    local pkey = ent_key(ply)
    terminal_sessions[pkey] = {
        id = tdef.id,
        entity = tent,
        player = ply,
        page = 1,
        opened_at = now_s(),
        net_payload = net_payload,
    }
    if type(ply.set_net_var) == "function" then
        pcall(ply.set_net_var, ply, "sh_terminal", net_payload)
    end
    local lp = player and type(player.local_player) == "function" and player.local_player() or nil
    if not lp or same_ent(lp, ply) then
        open_client_terminal_ui(net_payload)
    end
    return true
end

function M.close_terminal(ply)
    if not ply then return false end
    local pkey = ent_key(ply)
    local sess = pkey and terminal_sessions[pkey] or nil
    if not sess then return false end
    terminal_sessions[pkey] = nil
    terminal_closed_at[pkey] = now_s()
    if ent_exists(ply) and type(ply.set_net_var) == "function" then
        pcall(ply.set_net_var, ply, "sh_terminal", nil)
    end
    local lp = player and type(player.local_player) == "function" and player.local_player() or nil
    if not lp or same_ent(lp, ply) then
        close_client_terminal_ui()
    end
    if ent_exists(sess.entity) and type(sess.entity.fire_output) == "function" then
        pcall(sess.entity.fire_output, sess.entity, "OnClosed", ply)
    end
    return true
end

-- 6. Adaptive Stem Music Director with Hysteresis
function M.music_director(id_or_spec, spec)
    local base = type(id_or_spec) == "string" and (M.spec_of(id_or_spec) or {}) or copy_shallow(id_or_spec or {})
    for k, v in pairs(spec or {}) do base[k] = v end
    local raw = base
    local id = type(id_or_spec) == "string" and strip_prefix(id_or_spec)
        or (type(raw.pack) == "string" and strip_prefix(raw.pack))
        or (type(raw.id) == "string" and strip_prefix(raw.id))
        or "music_director"

    local stems = type(raw.stems) == "table" and raw.stems or {}
    local md = {
        id = id,
        spec = raw,
        stems = stems,
        state = "stopped",
        running = (raw.auto_start ~= false),
        enter_delay = tonumber(raw.combat_enter_delay) or 0.75,
        exit_delay = tonumber(raw.combat_exit_delay or raw.cooldown) or 4.5,
        heavy_threshold = tonumber(raw.heavy_threshold) or 5.0,
        boss_threshold = tonumber(raw.boss_threshold),
        playing_handle = nil,
        is_wav = false,
    }

    local function stop_current()
        if md.playing_handle and audio then
            if md.is_wav and type(audio.stop_voice) == "function" then
                pcall(audio.stop_voice, md.playing_handle)
            elseif not md.is_wav and type(audio.stop_playing) == "function" then
                pcall(audio.stop_playing, md.playing_handle, math.floor((tonumber(raw.fade_s) or 0.8) * 1000))
            end
        end
        md.playing_handle = nil
    end

    local function play_stem(state_name)
        local cue = stems[state_name]
        stop_current()
        md.state = state_name
        md.pending_state = nil
        if not is_client_realm() and net and type(net.set_var) == "function" then
            pcall(net.set_var, "sh_music_state:" .. id, state_name)
        end
        if type(cue) ~= "string" or cue == "" or not audio then return true end
        if cue:find("%.wav$") and type(audio.play_wav) == "function" then
            local ok, vid = pcall(audio.play_wav, cue, { loop = (state_name ~= "outro_sting") })
            if ok and vid then md.playing_handle = vid; md.is_wav = true end
        elseif type(audio.post_event) == "function" then
            local ev = strip_prefix(cue)
            if not ev:find("^play_") then ev = "play_" .. ev end
            local ok, pid = pcall(audio.post_event, ev)
            if ok and pid then md.playing_handle = pid; md.is_wav = false end
        end
        return true
    end

    md.set_state = play_stem
    md.start = function() md.running = true; return play_stem("ambient") end
    md.stop = function() md.running = false; stop_current(); md.state = "stopped"; return true end
    md.current_state = function() return md.state end

    music_directors[id] = md
    install_server_hooks()
    if is_client_realm() and net and type(net.on_var) == "function" then
        net.on_var("sh_music_state:" .. id, function(val)
            if type(val) == "string" and val ~= md.state then play_stem(val) end
        end)
    elseif md.running and stems.ambient then
        play_stem("ambient")
    end
    return md
end

-- 7. 11-Language Voice Transmissions, Audio Logs & Codex Entries
function M.transmission(target_or_spec, maybe_spec)
    local spec
    if type(maybe_spec) == "table" then
        spec = copy_shallow(maybe_spec)
        if target_or_spec ~= nil then spec.target = spec.target or target_or_spec end
    else
        spec = target_or_spec
    end
    assert(type(spec) == "table", "frontier.transmission needs a spec table")
    install_client_hooks()
    local speaker = resolve_localized_subtitle(spec.speaker or "VEGA", spec.language)
    local dur = math.max(0.5, tonumber(spec.duration) or 4.5)
    local resolved = resolve_localized_subtitle(spec.subtitle, spec.language)

    if not is_client_realm() and net and type(net.send) == "function" then
        pcall(net.send, spec.target or "all", "sh_transmission", {
            speaker = type(spec.speaker) == "string" and spec.speaker or speaker,
            subtitle = type(spec.subtitle) == "string" and spec.subtitle or resolved,
            sound = spec.sound,
            duration = dur,
            face = spec.face,
            intro = spec.intro,
            encrypted = spec.encrypted,
            decryption_mode = spec.decryption_mode,
        })
    end
    active_transmission = {
        speaker = speaker,
        subtitle = resolved,
        duration_s = dur,
        ends_at = now_s() + dur,
        face = spec.face,
    }
    present_native_transmission(speaker, resolved, dur, spec)
    if spec.sound and audio then
        local s = tostring(spec.sound)
        local played = false
        if s:find("%.wav$") and type(audio.play_wav) == "function" then
            local ok, vid = pcall(audio.play_wav, s)
            played = ok and vid ~= nil and vid ~= false and vid ~= 0
        end
        if not played and type(audio.play_speech) == "function" then
            local ok, vid = pcall(audio.play_speech, s)
            played = ok and vid ~= nil and vid ~= false and vid ~= 0
        end
        if not played and type(audio.post_event) == "function" then
            local ev = strip_prefix(s)
            if not ev:find("^play_") then ev = "play_" .. ev end
            pcall(audio.post_event, ev)
        end
    end
    return resolved
end

function M.register_audiolog(id_or_ent, spec)
    local id = (type(id_or_ent) == "string" and non_empty(strip_prefix(id_or_ent)))
        or (ent_exists(id_or_ent) and non_empty(strip_prefix(ent_def_name(id_or_ent) or "")))
        or "audiolog"
    local al = copy_shallow(M.spec_of(id_or_ent) or {})
    for k, v in pairs(spec or {}) do al[k] = v end
    al.id = id
    audiologs[id] = al
    if type(id_or_ent) ~= "string" and ent_exists(id_or_ent) then track_entity(id_or_ent) end
    install_server_hooks()

    local function collect(ply, node)
        local skey = al.store_key or ("audiolog:" .. id)
        if store and store.player and type(store.player.set) == "function" then
            pcall(store.player.set, store.player, skey, true)
        end
        if type(al.on_collect) == "function" then
            al.on_collect(ply, node)
        else
            M.transmission({
                target = ply or "all",
                speaker = al.speaker or al.label or "AUDIO LOG",
                subtitle = al.subtitle or al.description or "",
                sound = al.sound,
                duration = al.duration or 5.0,
            })
        end
        if al.codex then M.show_codex(ply or "all", al.codex) end
        if ent_exists(node) and type(node.fire_output) == "function" then
            pcall(node.fire_output, node, "OnCollected", ply)
        end
    end

    al.play = collect
    if not is_client_realm() and on then
        if type(on.player_use) == "function" then
            on.player_use("frontier:audiolog:" .. id, function(ply, used_ent)
                local raw_def = ent_def_name(used_ent) or ""
                if ent_exists(used_ent) and (strip_prefix(raw_def) == id or raw_def:find(id, 1, true)) then
                    collect(ply, used_ent)
                end
            end)
        end
        if type(on.node_input) == "function" then
            on.node_input(id, "Play", function(node, activator) collect(activator, node) end)
        end
    end
    return al
end

function M.show_codex(target_ply, codex_ent_or_decl)
    if is_client_realm() or not net or type(net.send_codex) ~= "function" then return false end
    local target = target_ply or "all"
    if type(codex_ent_or_decl) ~= "string" and ent_exists(codex_ent_or_decl) then
        local ok, sent = pcall(net.send_codex, target, codex_ent_or_decl)
        return ok and sent == true
    end
    if type(codex_ent_or_decl) == "string" then
        install_server_hooks()
        local clean = strip_prefix(codex_ent_or_decl)
        for k, e in pairs(tracked_entities) do
            if not ent_exists(e) then
                tracked_entities[k] = nil
            else
                local raw_def = ent_def_name(e) or ""
                if strip_prefix(raw_def) == clean or raw_def:find(clean, 1, true) then
                    local ok, sent = pcall(net.send_codex, target, e)
                    return ok and sent == true
                end
            end
        end
    end
    return false
end

-- 8. Atmosphere, Skyboxes, Weather & Acoustic Zones
function M.apply_atmosphere(theme_or_spec, opts)
    opts = copy_shallow(opts or {})
    local spec
    if type(theme_or_spec) == "table" then
        spec = copy_shallow(theme_or_spec)
        if spec.mins and not opts.mins then opts.mins = spec.mins end
        if spec.maxs and not opts.maxs then opts.maxs = spec.maxs end
    else
        spec = M.spec_of(theme_or_spec) or { env = tostring(theme_or_spec or "") }
    end
    local env_name = opts.environment or opts.env or spec.environment or spec.env
        or (type(theme_or_spec) == "string" and strip_prefix(theme_or_spec))
        or nil
    local handles = {}

    if env_name and env_name ~= "" and render then
        if opts.mins and opts.maxs and type(render.environment_area) == "function" then
            local ok_a, area = pcall(render.environment_area, env_name, vec3(opts.mins), vec3(opts.maxs))
            if ok_a and area then handles.env_area = area end
        elseif type(render.set_environment) == "function" then
            pcall(render.set_environment, env_name)
            handles.global_env = true
        end
    end
    local reverb = opts.reverb_bus or spec.reverb_bus
    if reverb and audio and type(audio.set_area_environment) == "function" then
        pcall(audio.set_area_environment, opts.area or 0, reverb)
        handles.reverb = reverb
    end
    local wfx = opts.weather_fx or spec.weather_fx
    if wfx and opts.origin and render and type(render.play_effect) == "function" then
        local farg = resolve_decl_arg("fx", wfx)
        pcall(render.play_effect, farg, vec3(opts.origin))
    end
    handles.clear = function()
        if handles.env_area and type(handles.env_area.remove) == "function" then
            pcall(handles.env_area.remove, handles.env_area)
        end
        if handles.global_env and render and type(render.clear_environment) == "function" then
            pcall(render.clear_environment)
        end
        return true
    end
    return handles
end

-- 9. Allied Squadmates (Universal TEAM_ONE idAI2 + optional bot.add)
function M.register_squadmate(id, spec)
    assert(type(id) == "string" and id ~= "", "frontier.register_squadmate needs an id")
    local sq = copy_shallow(M.spec_of(id) or {})
    for k, v in pairs(spec or {}) do sq[k] = v end
    sq.id = strip_prefix(id)
    sq.team = sq.team or "TEAM_ONE"
    sq.mode = sq.mode or "ai_actor"
    sq.follow_radius = tonumber(sq.follow_radius) or 220
    squadmate_defs[sq.id] = sq
    squadmate_defs[id] = sq
    install_server_hooks()
    return sq
end

function M.spawn_squadmate(id, pos, opts)
    if is_client_realm() then return nil, "server_only" end
    opts = opts or {}
    local clean = strip_prefix(tostring(id))
    local sq = squadmate_defs[id] or squadmate_defs[clean] or M.register_squadmate(clean, opts)

    -- Optional bot.add attempt for solo player_bot mode, falling back cleanly to universal TEAM_ONE idAI2.
    if sq.mode == "player_bot" and bot and type(bot.add) == "function" then
        local ok_b, added, client_idx = pcall(bot.add, sq.bot_def, { team = sq.team })
        if ok_b and added then
            return { kind = "player_bot", client_index = client_idx, spec = sq }
        end
    end

    if not entity or type(entity.spawn) ~= "function" then return nil, "spawn_unavailable" end
    local actor_def = sq.avatar or sq.actor or "ai/demon/imp_coop"
    local rarg = resolve_decl_arg("entityDef", actor_def)
    local ok_s, unit = pcall(entity.spawn, rarg, vec3(pos or { 0, 0, 0 }), tonumber(opts.yaw) or 0)
    if not ok_s or not ent_exists(unit) then return nil, "spawn_failed" end
    track_entity(unit)

    if type(unit.set_team) == "function" then pcall(unit.set_team, unit, sq.team) end
    local marker = nil
    if opts.show_hud_marker == true and hud and type(hud.world_marker) == "function" and on and type(on.hud_paint) == "function" then
        local ok_m, mk = pcall(hud.world_marker, {
            target = function()
                if hud and type(hud.is_default_theme) == "function" and hud.is_default_theme() then return nil end
                return unit
            end,
            offset = { 0, 0, 88 },
            label = sq.label or sq.name or "ALLY",
            color = { 0.34, 0.92, 0.56, 0.95 },
        })
        if ok_m then marker = mk end
    end

    local ukey = ent_key(unit)
    local rec = {
        id = sq.id,
        entity = unit,
        spec = sq,
        order = opts.order or "follow",
        leader = opts.leader,
        marker = marker,
    }
    active_squadmates[ukey] = rec
    return unit, rec
end

function M.order_squadmate(unit_or_id, order, target)
    assert(order == "follow" or order == "hold" or order == "focus_target" or order == "revive_cover",
        "squadmate order must be follow, hold, focus_target, or revive_cover")
    local matched = 0
    for _, rec in pairs(active_squadmates) do
        if rec.entity == unit_or_id or rec.id == strip_prefix(tostring(unit_or_id)) then
            rec.order = order
            if order == "hold" then
                rec.hold_pos = target and vec3(target)
                    or (type(rec.entity.position) == "function" and rec.entity:position())
            elseif order == "focus_target" then
                rec.focus_target = target
                if ent_exists(target) and type(rec.entity.set_enemy) == "function" then
                    pcall(rec.entity.set_enemy, rec.entity, target)
                end
            elseif order == "follow" and target then
                rec.leader = target
            end
            matched = matched + 1
        end
    end
    return matched > 0
end

-- 10. Encounter Wave Director (strict <= 12 active AI cap)
function M.wave_director(node_or_id, spec)
    if type(node_or_id) == "table" and not ent_exists(node_or_id) and spec == nil then
        spec = node_or_id
        node_or_id = spec.node or spec.def or spec.id or "wave_director"
    end
    local node = (type(node_or_id) ~= "string" and ent_exists(node_or_id)) and node_or_id or nil
    local id = (type(node_or_id) == "string" and non_empty(strip_prefix(node_or_id)))
        or (node and non_empty(strip_prefix(ent_def_name(node) or "")))
        or (type(spec) == "table" and type(spec.def) == "string" and non_empty(strip_prefix(spec.def)))
        or "wave_director"
    local base = copy_shallow(M.spec_of(node_or_id) or {})
    for k, v in pairs(spec or {}) do base[k] = v end

    local max_alive = tonumber(base.max_alive) or M.MAX_ACTIVE_AI
    assert(max_alive >= 1 and max_alive <= M.MAX_ACTIVE_AI,
        "wave_director max_alive cannot exceed SnapMap's 12-AI cap")

    local waves = type(base.waves) == "table" and base.waves or {}
    local wd = {
        id = id,
        node = node,
        spec = base,
        max_alive = math.floor(max_alive),
        waves = waves,
        wave_index = 1,
        spawned_in_wave = 0,
        active_units = {},
        spawn_points = type(base.spawn_points) == "table" and base.spawn_points or {},
        running = (base.auto_start == true),
        paused = false,
        completed = false,
        in_intermission = false,
        intermission_ends_at = 0,
        budget = tonumber(base.budget) or 0,
    }

    function wd:start()
        self.running = true
        self.paused = false
        self.completed = false
        self.in_intermission = false
        self.wave_index = 1
        self.spawned_in_wave = 0
        if ent_exists(self.node) and type(self.node.fire_output) == "function" then
            pcall(self.node.fire_output, self.node, "OnWaveStart")
        end
        return true
    end
    function wd:pause() self.paused = true; return true end
    function wd:resume() self.paused = false; return true end
    function wd:next_wave()
        self.wave_index = self.wave_index + 1
        self.spawned_in_wave = 0
        self.in_intermission = false
        return true
    end
    function wd:reset()
        for _, u in ipairs(self.active_units) do
            if ent_exists(u) and type(u.remove) == "function" then pcall(u.remove, u) end
        end
        self.active_units = {}
        self.running = false
        self.paused = false
        self.completed = false
        self.wave_index = 1
        self.spawned_in_wave = 0
        return true
    end
    function wd:add_budget(amount)
        self.budget = self.budget + (tonumber(amount) or 1)
        return self.budget
    end
    function wd:step(sim_time)
        tick_wave_directors(tonumber(sim_time) or now_s())
        return #self.active_units
    end
    function wd:active_count()
        local _, own = count_live_hostile_ai(self)
        return own
    end

    wave_directors[id] = wd
    install_server_hooks()

    if not is_client_realm() and on and type(on.node_input) == "function" then
        on.node_input(id, "Start", function(n) wd.node = wd.node or n; wd:start() end)
        on.node_input(id, "Pause", function() wd:pause() end)
        on.node_input(id, "Resume", function() wd:resume() end)
        on.node_input(id, "NextWave", function() wd:next_wave() end)
        on.node_input(id, "Reset", function() wd:reset() end)
        on.node_input(id, "AddBudget", function() wd:add_budget(1) end)
    end
    return wd
end

return M
