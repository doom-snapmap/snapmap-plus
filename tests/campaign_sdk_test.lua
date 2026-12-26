-- campaign_sdk_test.lua -- embedded Lua 5.4.9 SDK tests for require("campaign"):
-- 3-slot saves (1..3), mid-mission virtual checkpoints, host-authoritative co-op
-- progression_schema loadout clamping (superweapon rejection, stat caps, typed flags),
-- store.player tampering defense, and multi-chapter transition staging.

local campaign = require("campaign")
assert(type(campaign) == "table", "expected campaign module table")
assert(campaign.MIN_SLOT == 1 and campaign.MAX_SLOT == 3, "expected 3 save slots (1..3)")

-- 1. Save slot selection, bounds enforcement, isolation, listing, and clearing.
assert(campaign.get_slot() == 1, "default slot must be 1")
assert(not pcall(campaign.set_slot, 0), "slot 0 must be rejected")
assert(not pcall(campaign.set_slot, 4), "slot 4 must be rejected")
assert(not pcall(campaign.set_slot, 1.5), "fractional slot must be rejected")
assert(not pcall(campaign.set_slot, "2"), "string slot must be rejected")

assert(campaign.set_slot(1) == 1)
local ok1, cp1 = campaign.checkpoint("airlock_a", {
    episode_id = "mars_episode",
    chapter_id = "ch01_arrival",
    wave       = 2,
    doors      = { north = true, vault = false },
})
assert(ok1 and type(cp1) == "table" and cp1.anchor_id == "airlock_a")

assert(campaign.set_slot(3) == 3)
local ok3 = campaign.checkpoint("foundry_bridge", {
    episode_id = "mars_episode",
    chapter_id = "ch03_foundry",
    wave       = 5,
})
assert(ok3 == true)

local slots = campaign.list_slots()
assert(#slots == 3, "list_slots must describe all 3 slots")
assert(slots[1].empty == false and slots[1].anchor_id == "airlock_a" and slots[1].chapter_id == "ch01_arrival")
assert(slots[2].empty == true)
assert(slots[3].empty == false and slots[3].anchor_id == "foundry_bridge")

local loaded1 = campaign.load_checkpoint(1)
assert(loaded1 and loaded1.state.wave == 2 and loaded1.state.doors.north == true)
local loaded3 = campaign.load_checkpoint() -- active slot 3
assert(loaded3 and loaded3.anchor_id == "foundry_bridge" and loaded3.state.wave == 5)

assert(campaign.clear_slot(3) == true)
assert(campaign.load_checkpoint(3) == nil, "cleared slot 3 must have no checkpoint")
assert(campaign.load_checkpoint(1) ~= nil, "clearing slot 3 must leave slot 1 intact")

-- 2. Host-authoritative co-op progression_schema validation & clamping.
local schema = {
    carry_weapons = true,
    carry_ammo = true,
    carry_armor_and_max_stats = true,
    carry_perks = true,
    max_health_cap = 200,
    max_armor_cap = 150,
    ammo_caps = { shells = 60, cells = 250 },
    allowed_weapons = {
        "decl:weapon/pistol",
        "decl:weapon/shotgun",
        "decl:weapon/plasma_rifle",
    },
    allowed_perks = {
        "perk_fast_swap",
        "perk_equipment_cooldown",
    },
    flags = {
        security_override = { type = "bool", default = false },
        keycard_blue      = "bool",
        power_cores       = { type = "int", min = 0, max = 4, default = 0 },
    },
}

local tampered_claim = {
    health = 9999,
    max_health = 5000,
    armor = 888,
    max_armor = 900,
    weapons = {
        "decl:weapon/shotgun",
        "decl:weapon/bfg_9000",          -- unwhitelisted superweapon!
        "mod:cheat_pack:instagib_rifle", -- unwhitelisted external cheat weapon!
        "decl:weapon/shotgun",           -- duplicate should be deduplicated
        "decl:weapon/plasma_rifle",
    },
    active_weapon = "decl:weapon/bfg_9000",
    ammo = {
        shells = 9999,
        cells  = -50,
    },
    perks = {
        "perk_fast_swap",
        "perk_infinite_ammo_exploit",
    },
    flags = {
        security_override = "truthy_string_not_bool",
        keycard_blue      = true,
        power_cores       = 99,
        god_mode_injected = true,
    },
}

local clean, report = campaign.validate_loadout(tampered_claim, schema)
assert(report.clamped == true, "tampered claim must flag report.clamped")
assert(clean.max_health == 200 and clean.health == 200, "health = 9999 must clamp to 200")
assert(clean.max_armor == 150 and clean.armor == 150, "armor = 888 must clamp to 150")
assert(#clean.weapons == 2, "only the 2 whitelisted unique weapons may survive")
assert(clean.weapons[1] == "decl:weapon/shotgun" and clean.weapons[2] == "decl:weapon/plasma_rifle")
assert(clean.active_weapon == "decl:weapon/shotgun", "rejected active_weapon must fall back to valid weapon")
assert(#report.rejected_weapons >= 2, "rejected superweapons must be recorded")
assert(clean.ammo.shells == 60 and clean.ammo.cells == 0, "ammo must clamp to [0, cap]")
assert(#clean.perks == 1 and clean.perks[1] == "perk_fast_swap")
assert(#report.rejected_perks == 1 and report.rejected_perks[1] == "perk_infinite_ammo_exploit")
assert(clean.flags.security_override == false, "invalid bool flag must fall back to default false")
assert(clean.flags.keycard_blue == true)
assert(clean.flags.power_cores == 4, "bounded int flag 99 must clamp to max 4")
assert(clean.flags.god_mode_injected == nil, "undeclared flag must be stripped")
assert(#report.rejected_flags == 1 and report.rejected_flags[1] == "god_mode_injected")

-- 3. Configure active schema + save_loadout / restore_loadout tampering defense on store.player.
campaign.configure({
    episode_id = "mars_episode",
    progression_schema = schema,
    slot = 2,
})
assert(campaign.get_slot() == 2)

local ok_save = campaign.save_loadout(nil, {
    health = 160,
    max_health = 175,
    armor = 80,
    max_armor = 100,
    weapons = { "decl:weapon/shotgun" },
    flags = { keycard_blue = true, power_cores = 2 },
})
assert(ok_save == true)

-- Simulate client editing store.player JSON on disk before restore_loadout!
store.player:set("campaign.loadout.s2", {
    health = 9999,
    max_health = 9999,
    armor = 750,
    max_armor = 750,
    weapons = { "decl:weapon/bfg_9000", "decl:weapon/plasma_rifle" },
    flags = { keycard_blue = true, power_cores = 77, cheat_flag = 1 },
})

local applied = { weapons = {} }
local mock_player = {
    set_max_health = function(_, v) applied.max_health = v end,
    set_health     = function(_, v) applied.health = v end,
    set_max_armor  = function(_, v) applied.max_armor = v end,
    set_armor      = function(_, v) applied.armor = v end,
    give_weapon    = function(_, w) applied.weapons[#applied.weapons + 1] = w end,
}

local restored, rrep = campaign.restore_loadout(mock_player)
assert(restored and rrep and rrep.clamped == true)
assert(applied.max_health == 200 and applied.health == 200)
assert(applied.max_armor == 150 and applied.armor == 150)
assert(#applied.weapons == 1 and applied.weapons[1] == "decl:weapon/plasma_rifle")
assert(restored.flags.power_cores == 4 and restored.flags.cheat_flag == nil)

-- 4. Multi-map transition: reject path traversal, then stage valid chapter handoff with auto-checkpoint.
local bad_ok, bad_why = campaign.transition("ch02_alpha_labs", {
    map = "../outside_workspace.rawmap",
})
assert(bad_ok == false and type(bad_why) == "string", "path traversal map target must be refused")

local tr_ok, handoff = campaign.transition("ch02_alpha_labs", {
    spawn      = "airlock_entry",
    slot       = 2,
    map        = "chapters/ch02_alpha_labs.rawmap",
    checkpoint = true,
    state      = { keycard = "blue", power_cores = 3 },
})
assert(tr_ok == true and type(handoff) == "table")
assert(handoff.episode_id == "mars_episode")
assert(handoff.chapter_id == "ch02_alpha_labs")
assert(handoff.spawn == "airlock_entry")
assert(handoff.slot == 2)
assert(handoff.checkpoint == true)

campaign_test_passed = true
