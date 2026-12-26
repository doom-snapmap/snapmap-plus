-- campaign.lua -- Multi-Map Episode Progression, 3-Slot Save Engine & Co-op Loadout Clamping Kit.
-- Built over store.mod, store.map and store.player with host-authoritative schema validation.
-- Usage:
--   local campaign = require("campaign")
--   campaign.set_slot(1)
--   campaign.checkpoint("reactor_core", { doors = { airlock = true }, wave_cleared = 3 })
--   local clean = campaign.validate_loadout(claim, schema)
--   campaign.transition("ch02_alpha_labs", { spawn = "airlock_entry", checkpoint = true })

local M = {}

M.MIN_SLOT = 1
M.MAX_SLOT = 3

local active_slot = nil
local active_episode_id = ""
local active_schema = nil

local KEY_ACTIVE_SLOT = "campaign.active_slot"
local KEY_HANDOFF     = "campaign.handoff"
local KEY_CP_PREFIX   = "campaign.cp.s"
local KEY_LO_PREFIX   = "campaign.loadout.s"

local function is_client_realm()
    return type(net) == "table" and type(net.is_client) == "function" and net.is_client() == true
end

local function has_store(kind)
    return type(store) == "table" and store[kind] ~= nil
end

local function get_bridge()
    if type(package) == "table" and type(package.loaded) == "table" then
        local b = package.loaded["episode-bridge"]
        if type(b) == "table" then return b end
    end
    local ok, b = pcall(require, "episode-bridge")
    if ok and type(b) == "table" then return b end
    return nil
end

local function deep_copy(v, depth)
    local t = type(v)
    if t ~= "table" then
        if t == "nil" or t == "boolean" or t == "number" or t == "string" then
            return v
        end
        return nil
    end
    depth = (depth or 0) + 1
    assert(depth <= 8, "campaign state tables may nest at most 8 levels deep")
    local out = {}
    for k, val in pairs(v) do
        local kt = type(k)
        if kt == "string" or kt == "number" then
            local cv = deep_copy(val, depth)
            if cv ~= nil then out[k] = cv end
        end
    end
    return out
end

local function finite_number(v)
    if type(v) ~= "number" then return nil end
    if v ~= v or v == math.huge or v == -math.huge then return nil end
    return v
end

local function clamp_int(v, lo, hi, fallback)
    local n = finite_number(v)
    if n == nil then return fallback end
    local iv = math.floor(n)
    if lo ~= nil and iv < lo then iv = lo end
    if hi ~= nil and iv > hi then iv = hi end
    return iv
end

local function check_slot(slot)
    assert(type(slot) == "number" and slot % 1 == 0 and slot >= M.MIN_SLOT and slot <= M.MAX_SLOT,
        "campaign slot must be an integer from 1 to 3")
    return slot
end

local function check_ident(id, label)
    assert(type(id) == "string" and #id > 0 and #id < 96,
        label .. " must be a non-empty string under 96 characters")
    assert(not id:find("..", 1, true) and id:match("^[%w_%-.:]+$") ~= nil,
        label .. " may contain only letters, digits, '_', '-', '.', and ':'")
    return id
end

local function player_suffix(ply)
    if ply == nil or ply == "local" then return "" end
    if type(ply) == "string" and #ply > 0 and #ply <= 16 and ply:match("^[%w_%-]+$") then
        return "." .. ply
    end
    if type(ply) == "number" and ply % 1 == 0 and ply >= 0 and ply < 16 then
        return ".p" .. tostring(ply)
    end
    if (type(ply) == "table" or type(ply) == "userdata") and ply.slot then
        local ok, s = pcall(function() return ply:slot() end)
        if ok and type(s) == "number" and s >= 0 and s < 16 then
            return ".p" .. tostring(math.floor(s))
        end
    end
    if type(ply) == "table" and type(ply.id) == "string" and #ply.id <= 16 and ply.id:match("^[%w_%-]+$") then
        return "." .. ply.id
    end
    return ""
end

-- Configures optional episode-wide defaults (episode_id and progression_schema).
function M.configure(spec)
    assert(type(spec) == "table", "campaign.configure needs a table")
    if spec.episode_id ~= nil then
        if spec.episode_id == "" then active_episode_id = ""
        else active_episode_id = check_ident(spec.episode_id, "episode_id") end
    end
    if spec.progression_schema ~= nil or spec.schema ~= nil then
        local s = spec.progression_schema or spec.schema
        assert(type(s) == "table", "campaign.configure progression_schema must be a table")
        active_schema = deep_copy(s)
    end
    if spec.slot ~= nil then
        M.set_slot(spec.slot)
    end
    return true
end

-- Returns the active save slot (1..3), reading persisted selection on first query.
function M.get_slot()
    if active_slot ~= nil then return active_slot end
    local s = nil
    if not is_client_realm() and has_store("mod") then
        s = store.mod:get(KEY_ACTIVE_SLOT)
    end
    if s == nil and has_store("player") then
        s = store.player:get(KEY_ACTIVE_SLOT)
    end
    if type(s) == "number" and s % 1 == 0 and s >= M.MIN_SLOT and s <= M.MAX_SLOT then
        active_slot = s
    else
        active_slot = 1
    end
    return active_slot
end

-- Selects save slot 1..3 and persists the choice in store.mod (host) and store.player.
function M.set_slot(slot)
    slot = check_slot(slot)
    active_slot = slot
    if not is_client_realm() and has_store("mod") then
        store.mod:set(KEY_ACTIVE_SLOT, slot)
    end
    if has_store("player") then
        store.player:set(KEY_ACTIVE_SLOT, slot)
    end
    return slot
end

-- Clears saved checkpoint and loadout entries for the given slot (defaults to active slot).
function M.clear_slot(slot)
    local s = slot ~= nil and check_slot(slot) or M.get_slot()
    local cp_key = KEY_CP_PREFIX .. tostring(s)
    local lo_key = KEY_LO_PREFIX .. tostring(s)
    if not is_client_realm() then
        if has_store("map") then store.map:remove(cp_key) end
        if has_store("mod") then store.mod:remove(cp_key) end
    end
    if has_store("player") then
        store.player:remove(lo_key)
    end
    return true
end

-- Summarizes slots 1..3 for save-slot selection UI or HUD menus.
function M.list_slots()
    local list = {}
    for s = M.MIN_SLOT, M.MAX_SLOT do
        local cp = nil
        if has_store("mod") then cp = store.mod:get(KEY_CP_PREFIX .. tostring(s)) end
        if cp == nil and has_store("map") then cp = store.map:get(KEY_CP_PREFIX .. tostring(s)) end
        if type(cp) == "table" then
            list[s] = {
                slot       = s,
                empty      = false,
                episode_id = cp.episode_id or "",
                chapter_id = cp.chapter_id or "",
                anchor_id  = cp.anchor_id or "",
            }
        else
            list[s] = { slot = s, empty = true, episode_id = "", chapter_id = "", anchor_id = "" }
        end
    end
    return list
end

-- Snapshots a virtual mid-mission checkpoint into store.map and store.mod for the active slot.
function M.checkpoint(anchor_id, state_tbl)
    check_ident(anchor_id, "anchor_id")
    if state_tbl ~= nil then
        assert(type(state_tbl) == "table", "campaign.checkpoint state_tbl must be a table or nil")
    end
    if is_client_realm() then
        return false, "campaign.checkpoint runs on the host"
    end
    local slot = M.get_slot()
    local state_copy = state_tbl and deep_copy(state_tbl) or {}
    local chapter_id = type(state_copy.chapter_id) == "string" and state_copy.chapter_id or ""
    local ep_id = type(state_copy.episode_id) == "string" and state_copy.episode_id or active_episode_id
    local rec = {
        slot       = slot,
        episode_id = ep_id,
        chapter_id = chapter_id,
        anchor_id  = anchor_id,
        state      = state_copy,
    }
    local key = KEY_CP_PREFIX .. tostring(slot)
    if has_store("map") then
        local ok, why = store.map:set(key, rec)
        if not ok then return false, why end
    end
    if has_store("mod") then
        local ok, why = store.mod:set(key, rec)
        if not ok then return false, why end
    end
    if type(net) == "table" and type(net.set_var) == "function" then
        pcall(net.set_var, "campaign.checkpoint", {
            slot       = slot,
            chapter_id = chapter_id,
            anchor_id  = anchor_id,
        })
    end
    return true, deep_copy(rec)
end

-- Loads the saved virtual checkpoint for `slot` (defaults to active slot), preferring store.map.
function M.load_checkpoint(slot)
    local s = slot ~= nil and check_slot(slot) or M.get_slot()
    local key = KEY_CP_PREFIX .. tostring(s)
    local rec = nil
    if has_store("map") then rec = store.map:get(key) end
    if rec == nil and has_store("mod") then rec = store.mod:get(key) end
    if type(rec) ~= "table" then return nil end
    return deep_copy(rec)
end

local function build_whitelist(list)
    if type(list) ~= "table" then return nil end
    local allow = {}
    local any = false
    for k, v in pairs(list) do
        if type(k) == "number" and type(v) == "string" then
            allow[v] = true
            any = true
        elseif type(k) == "string" and v == true then
            allow[k] = true
            any = true
        end
    end
    return any and allow or {}
end

-- Host-authoritative co-op schema validator and clamper.
-- Sanitizes untrusted client store.player claims against episode.json's progression_schema.
function M.validate_loadout(claim, progression_schema)
    local schema = progression_schema or active_schema or {}
    assert(type(schema) == "table", "campaign.validate_loadout progression_schema must be a table")
    if type(claim) ~= "table" then claim = {} end

    local report = {
        clamped          = false,
        rejected_weapons = {},
        rejected_perks   = {},
        rejected_flags   = {},
    }
    local out = {
        weapons = {},
        ammo    = {},
        perks   = {},
        flags   = {},
    }

    local carry_stats = schema.carry_armor_and_max_stats ~= false
    local max_hp_cap = clamp_int(schema.max_health_cap, 1, 100000, 200)
    local min_hp     = clamp_int(schema.min_health, 1, max_hp_cap, 1)
    local max_ar_cap = clamp_int(schema.max_armor_cap, 0, 100000, 150)

    if carry_stats then
        local eff_max_hp = max_hp_cap
        if claim.max_health ~= nil then
            local raw = finite_number(claim.max_health)
            eff_max_hp = clamp_int(raw, min_hp, max_hp_cap, max_hp_cap)
            if raw == nil or math.floor(raw) ~= eff_max_hp then report.clamped = true end
            out.max_health = eff_max_hp
        else
            out.max_health = max_hp_cap
        end

        if claim.health ~= nil then
            local raw = finite_number(claim.health)
            local hp = clamp_int(raw, min_hp, eff_max_hp, eff_max_hp)
            if raw == nil or math.floor(raw) ~= hp then report.clamped = true end
            out.health = hp
        else
            out.health = math.min(100, eff_max_hp)
        end

        local eff_max_ar = max_ar_cap
        if claim.max_armor ~= nil then
            local raw = finite_number(claim.max_armor)
            eff_max_ar = clamp_int(raw, 0, max_ar_cap, max_ar_cap)
            if raw == nil or math.floor(raw) ~= eff_max_ar then report.clamped = true end
            out.max_armor = eff_max_ar
        else
            out.max_armor = max_ar_cap
        end

        if claim.armor ~= nil then
            local raw = finite_number(claim.armor)
            local ar = clamp_int(raw, 0, eff_max_ar, 0)
            if raw == nil or math.floor(raw) ~= ar then report.clamped = true end
            out.armor = ar
        else
            out.armor = 0
        end
    else
        out.max_health = math.min(100, max_hp_cap)
        out.health     = out.max_health
        out.max_armor  = math.min(50, max_ar_cap)
        out.armor      = 0
    end

    local carry_weapons = schema.carry_weapons ~= false
    local allowed_weapons = build_whitelist(schema.allowed_weapons)
    local seen_weapons = {}
    if carry_weapons and type(claim.weapons) == "table" then
        for i = 1, #claim.weapons do
            local w = claim.weapons[i]
            if type(w) == "string" and #w > 0 and #w <= 128 then
                if allowed_weapons ~= nil and not allowed_weapons[w] then
                    report.clamped = true
                    report.rejected_weapons[#report.rejected_weapons + 1] = w
                elseif not seen_weapons[w] then
                    seen_weapons[w] = true
                    out.weapons[#out.weapons + 1] = w
                end
            else
                report.clamped = true
            end
        end
    elseif not carry_weapons and type(claim.weapons) == "table" and #claim.weapons > 0 then
        report.clamped = true
    end

    if carry_weapons and type(claim.active_weapon) == "string" then
        if seen_weapons[claim.active_weapon] then
            out.active_weapon = claim.active_weapon
        else
            report.clamped = true
            if allowed_weapons ~= nil and not allowed_weapons[claim.active_weapon] then
                report.rejected_weapons[#report.rejected_weapons + 1] = claim.active_weapon
            end
            out.active_weapon = out.weapons[1]
        end
    else
        out.active_weapon = out.weapons[1]
    end

    local carry_ammo = schema.carry_ammo ~= false
    local default_ammo_cap = clamp_int(schema.max_ammo_cap, 0, 100000, 999)
    local ammo_caps = type(schema.ammo_caps) == "table" and schema.ammo_caps or nil
    if carry_ammo and type(claim.ammo) == "table" then
        for k, v in pairs(claim.ammo) do
            if type(k) == "string" and #k > 0 and #k <= 64 then
                local cap = default_ammo_cap
                if ammo_caps ~= nil and ammo_caps[k] ~= nil then
                    cap = clamp_int(ammo_caps[k], 0, 100000, default_ammo_cap)
                end
                local raw = finite_number(v)
                local amt = clamp_int(raw, 0, cap, 0)
                if raw == nil or math.floor(raw) ~= amt then report.clamped = true end
                out.ammo[k] = amt
            else
                report.clamped = true
            end
        end
    end

    local carry_perks = schema.carry_perks ~= false
    local allowed_perks = build_whitelist(schema.allowed_perks)
    local seen_perks = {}
    if carry_perks and type(claim.perks) == "table" then
        for i = 1, #claim.perks do
            local p = claim.perks[i]
            if type(p) == "string" and #p > 0 and #p <= 96 then
                if allowed_perks ~= nil and not allowed_perks[p] then
                    report.clamped = true
                    report.rejected_perks[#report.rejected_perks + 1] = p
                elseif not seen_perks[p] then
                    seen_perks[p] = true
                    out.perks[#out.perks + 1] = p
                end
            else
                report.clamped = true
            end
        end
    end

    local flag_specs = type(schema.flags) == "table" and schema.flags or nil
    if flag_specs ~= nil then
        local raw_flags = type(claim.flags) == "table" and claim.flags or {}
        for k, rv in pairs(raw_flags) do
            if type(k) ~= "string" or flag_specs[k] == nil then
                report.clamped = true
                report.rejected_flags[#report.rejected_flags + 1] = tostring(k)
            end
        end
        for fk, fspec in pairs(flag_specs) do
            local rv = raw_flags[fk]
            local fkind = type(fspec) == "string" and fspec or (type(fspec) == "table" and fspec.type or "")
            if fkind == "bool" or fkind == "boolean" then
                local def = (type(fspec) == "table" and type(fspec.default) == "boolean") and fspec.default or false
                if rv == nil then
                    out.flags[fk] = def
                elseif type(rv) == "boolean" then
                    out.flags[fk] = rv
                else
                    report.clamped = true
                    out.flags[fk] = def
                end
            elseif fkind == "int" or fkind == "integer" then
                local lo = type(fspec) == "table" and finite_number(fspec.min) or 0
                local hi = type(fspec) == "table" and finite_number(fspec.max) or 2147483647
                local def = type(fspec) == "table" and clamp_int(fspec.default, lo, hi, lo) or lo
                if rv == nil then
                    out.flags[fk] = def
                else
                    local raw_n = finite_number(rv)
                    local cv = clamp_int(raw_n, lo, hi, def)
                    if raw_n == nil or math.floor(raw_n) ~= cv then report.clamped = true end
                    out.flags[fk] = cv
                end
            end
        end
    elseif type(claim.flags) == "table" and next(claim.flags) ~= nil then
        for k in pairs(claim.flags) do
            report.clamped = true
            report.rejected_flags[#report.rejected_flags + 1] = tostring(k)
        end
    end

    return out, report
end

-- Saves a player's loadout into store.player (and host party cache when multiplayer slot is distinct).
function M.save_loadout(ply, data)
    assert(type(data) == "table", "campaign.save_loadout needs a loadout table")
    local slot = M.get_slot()
    local copy = deep_copy(data)
    if active_schema ~= nil then
        copy = M.validate_loadout(copy, active_schema)
    end
    local suffix = player_suffix(ply)
    local key = KEY_LO_PREFIX .. tostring(slot) .. suffix
    if has_store("player") and (suffix == "" or is_client_realm()) then
        local ok, why = store.player:set(KEY_LO_PREFIX .. tostring(slot), copy)
        if not ok then return false, why end
    end
    if not is_client_realm() and has_store("mod") and suffix ~= "" then
        local ok, why = store.mod:set(key, copy)
        if not ok then return false, why end
    elseif has_store("player") and suffix ~= "" then
        local ok, why = store.player:set(key, copy)
        if not ok then return false, why end
    end
    return true, deep_copy(copy)
end

local function apply_loadout_to_actor(ply, clean)
    if type(ply) ~= "table" and type(ply) ~= "userdata" then return end
    if is_client_realm() then return end
    if clean.max_health ~= nil and ply.set_max_health then pcall(function() ply:set_max_health(clean.max_health) end) end
    if clean.health ~= nil and ply.set_health then pcall(function() ply:set_health(clean.health) end) end
    if clean.max_armor ~= nil and ply.set_max_armor then pcall(function() ply:set_max_armor(clean.max_armor) end) end
    if clean.armor ~= nil and ply.set_armor then pcall(function() ply:set_armor(clean.armor) end) end
    if type(clean.weapons) == "table" and ply.give_weapon then
        for i = 1, #clean.weapons do
            local w = clean.weapons[i]
            pcall(function() ply:give_weapon(w) end)
        end
    end
end

-- Restores and clamps a player's saved loadout against `schema`, applying stats on the host when `ply` supports it.
function M.restore_loadout(ply, schema)
    local slot = M.get_slot()
    local suffix = player_suffix(ply)
    local raw = nil
    if suffix ~= "" and not is_client_realm() and has_store("mod") then
        raw = store.mod:get(KEY_LO_PREFIX .. tostring(slot) .. suffix)
    end
    if raw == nil and suffix ~= "" and has_store("player") then
        raw = store.player:get(KEY_LO_PREFIX .. tostring(slot) .. suffix)
    end
    if raw == nil and has_store("player") then
        raw = store.player:get(KEY_LO_PREFIX .. tostring(slot))
    end
    if raw == nil then return nil end
    local clean, report = M.validate_loadout(raw, schema or active_schema)
    apply_loadout_to_actor(ply, clean)
    return clean, report
end

-- Flushes dirty stores and stages a chapter transition into episode_transition.c and store.mod.
function M.transition(chapter_id, opts)
    check_ident(chapter_id, "chapter_id")
    if opts ~= nil then
        assert(type(opts) == "table", "campaign.transition opts must be a table or nil")
    end
    if is_client_realm() then
        return false, "campaign.transition runs on the host"
    end
    opts = opts or {}
    local slot = opts.slot ~= nil and check_slot(opts.slot) or M.get_slot()
    if opts.slot ~= nil and opts.slot ~= active_slot then
        M.set_slot(slot)
    end
    local spawn_tag = opts.spawn or opts.spawn_tag or ""
    if spawn_tag ~= "" then check_ident(spawn_tag, "spawn") end
    local ep_id = opts.episode_id or active_episode_id or ""
    if ep_id ~= "" then check_ident(ep_id, "episode_id") end
    local map_target = type(opts.map) == "string" and opts.map or ""
    local do_cp = opts.checkpoint == true

    if do_cp then
        local cp_state = type(opts.state) == "table" and deep_copy(opts.state) or {}
        cp_state.chapter_id = chapter_id
        cp_state.episode_id = ep_id
        local ok, why = M.checkpoint(spawn_tag ~= "" and spawn_tag or chapter_id, cp_state)
        if not ok then return false, why end
    end

    local handoff = {
        episode_id = ep_id,
        chapter_id = chapter_id,
        spawn      = spawn_tag,
        slot       = slot,
        map        = map_target,
        checkpoint = do_cp,
    }
    if has_store("mod") then
        local ok, why = store.mod:set(KEY_HANDOFF, handoff)
        if not ok then return false, why end
    end

    local bridge = get_bridge()
    if bridge and type(bridge.stage) == "function" then
        local ok, why = bridge.stage(ep_id, chapter_id, spawn_tag, slot, map_target, do_cp)
        if not ok then
            if has_store("mod") then store.mod:remove(KEY_HANDOFF) end
            return false, why
        end
    end
    return true, deep_copy(handoff)
end

-- Resolves and consumes (unless opts.consume == false) the pending spawn anchor on the next chapter load.
-- Returns `spawn_tag, handoff_tbl` when a transition is pending, or `nil`.
function M.pending_spawn(opts)
    local consume = not (type(opts) == "table" and opts.consume == false)
    local handoff = nil

    local bridge = get_bridge()
    if bridge and type(bridge.pending_spawn) == "function" then
        handoff = bridge.pending_spawn(consume)
    end

    if handoff == nil and has_store("mod") then
        local stored = store.mod:get(KEY_HANDOFF)
        if type(stored) == "table" then
            handoff = stored
        end
    end

    if consume and has_store("mod") then
        store.mod:remove(KEY_HANDOFF)
    end

    if type(handoff) ~= "table" then return nil end
    if type(handoff.slot) == "number" and handoff.slot >= M.MIN_SLOT and handoff.slot <= M.MAX_SLOT then
        active_slot = handoff.slot
    end
    return handoff.spawn or "", deep_copy(handoff)
end

return M
