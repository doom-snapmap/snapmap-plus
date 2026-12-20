-- hud.lua -- Retained HUD Kit over the DOOM 2016 Engine API (on.hud_paint,
-- hud.*, ui.*, and native createHUDElement player events).
--
-- Provides ergonomic retained panels, progress bars, custom weapon reticles /
-- crosshairs, 3D world-space markers, cursor hit-testing, and wrappers for
-- stock createHUDElement widgets.

local M = {}

local next_id = 0
local function alloc_key(prefix, explicit)
    if type(explicit) == "string" and explicit ~= "" then return explicit end
    next_id = next_id + 1
    return prefix .. ":" .. tostring(next_id)
end

local function eval_num(v, fallback)
    if type(v) == "function" then v = v() end
    return tonumber(v) or fallback
end

local function eval_str(v, fallback)
    if type(v) == "function" then v = v() end
    if v == nil then return fallback end
    return tostring(v)
end

local function vec(v)
    return physics.vec3(v.x or v[1] or 0, v.y or v[2] or 0, v.z or v[3] or 0)
end

-- Stock idPlayerHud::hudElements_t bitmask constants for ui.set_stock_mask().
M.WIDGETS = {
    NONE             = 0x00000000,
    HEALTH           = 0x00000001,
    WEAPONINFO       = 0x00000002,
    QUICKINFO        = 0x00000004,
    RETICLE          = 0x00000008,
    PERKS            = 0x00000010,
    TICKER           = 0x00000020,
    OOA              = 0x00000040,
    KILL             = 0x00000080,
    CALLOUTS         = 0x00000100,
    CHALLENGES       = 0x00000200,
    SCORE            = 0x00000400,
    COUNTDOWN        = 0x00000800,
    DAMAGE           = 0x00001000,
    ENVIRO_DMG       = 0x00002000,
    DEMON_INFO       = 0x00004000,
    WEAPON_SEL       = 0x00008000,
    THREATS          = 0x00010000,
    POI              = 0x00020000,
    TURRET           = 0x00040000,
    OBJECTIVES       = 0x00080000,
    SP_CHALLENGE     = 0x00100000,
    PAR_INFO         = 0x00200000,
    PROGRESS         = 0x00400000,
    SECURITY         = 0x00800000,
    MP_PROGRESS      = 0x01000000,
    SCOREBOARD       = 0x02000000,
    PROGRESS_BAR     = 0x04000000,
    MAP_NOTIFICATION = 0x08000000,
    MODIFIERS        = 0x10000000,
    MATCH_RANK       = 0x20000000,
    EQUIPMENT        = 0x40000000,
    ALL              = 0x7FFFFFFF,
}

-- require() caches the kit in this mod's Lua state. Each native mask bit
-- therefore has one set of owners, including aliases and the "all" group.
local claims = {}
local aliases = { ammo = "weaponinfo", crosshair = "reticle" }
local function canonical(name)
    name = name:lower()
    return aliases[name] or name
end

local function each_widget(names, visit)
    if type(names) == "string" then names = { names } end
    for _, name in ipairs(names) do
        name = canonical(name)
        if name == "all" then
            for widget, bit in pairs(M.WIDGETS) do
                if bit > 0 and bit < M.WIDGETS.ALL then visit(widget:lower()) end
            end
        else
            visit(name)
        end
    end
end

function M.suppress(owner, widgets)
    assert(owner ~= nil, "hud.suppress needs an owner")
    local ok = true
    each_widget(widgets, function(name)
        if not claims[name] then
            if ui.hide_widget(name, true) == false then ok = false; return end
            claims[name] = {}
        end
        claims[name][owner] = true
    end)
    return ok
end

function M.unsuppress(owner, widgets)
    local function release(name)
        local set = claims[name]
        if not set or not set[owner] then return end
        set[owner] = nil
        if not next(set) then
            ui.hide_widget(name, false)
            claims[name] = nil
        end
    end
    if widgets then each_widget(widgets, release)
    else for name in pairs(claims) do release(name) end end
end

function M.is_suppressed(widget)
    local hidden = true
    each_widget(widget, function(name) if not claims[name] then hidden = false end end)
    return hidden
end

if on.map_end then
    on.map_end(function()
        for name in pairs(claims) do ui.hide_widget(name, false) end
        claims = {}
    end)
end

local Canvas = {}
Canvas.__index = Canvas
local anchors = {
    top_left={0,0}, top_center={.5,0}, top_right={1,0},
    center_left={0,.5}, center={.5,.5}, center_right={1,.5},
    bottom_left={0,1}, bottom_center={.5,1}, bottom_right={1,1}
}

function M.canvas(h, opts)
    opts = opts or {}
    local height = opts.height or 720
    assert(height > 0 and h.width > 0 and h.height > 0, "hud.canvas needs positive dimensions")
    local scale = h.height / height
    local width = h.width / scale
    local safe = math.min(width, height * (opts.max_aspect or 16/9))
    local pad = math.max(0, math.min(opts.padding or 0, safe/2, height/2))
    return setmetatable({ h=h, width=width, height=height, scale=scale,
        left=(width-safe)/2+pad, right=(width+safe)/2-pad, top=pad, bottom=height-pad }, Canvas)
end

function M.anchor(c, point, dx, dy)
    local a = assert(anchors[point], "Unknown HUD anchor")
    return c.left + a[1]*(c.right-c.left) + (dx or 0), c.top + a[2]*(c.bottom-c.top) + (dy or 0)
end
Canvas.anchor = M.anchor

local function scaled(opts, key, scale)
    local out = {}
    for k,v in pairs(opts or {}) do out[k] = v end
    out[key] = (out[key] or 1) * scale
    return out
end
function Canvas:rect(x,y,w,h,color)
    local s = self.scale
    return self.h.rect(x*s,y*s,w*s,h*s,color)
end
function Canvas:bar(x,y,w,h,fraction,fill,bg)
    local s = self.scale
    return self.h.bar(x*s,y*s,w*s,h*s,fraction,fill,bg)
end
function Canvas:image(x,y,w,h,material,color,uv)
    local s = self.scale
    return self.h.image(x*s,y*s,w*s,h*s,material,color,uv)
end
function Canvas:image_rot(x,y,w,h,angle,material,color,uv)
    local s = self.scale
    return self.h.image_rot(x*s,y*s,w*s,h*s,angle,material,color,uv)
end
function Canvas:outline(x,y,w,h,t,color)
    local s = self.scale
    return self.h.outline(x*s,y*s,w*s,h*s,(t or 1)*s,color)
end
function Canvas:line(x,y,x2,y2,t,color)
    local s = self.scale
    return self.h.line(x*s,y*s,x2*s,y2*s,(t or 1)*s,color)
end
function Canvas:text(x,y,text,opts)
    local s = self.scale
    return self.h.text(x*s,y*s,tostring(text),scaled(opts,"scale",s))
end
function Canvas:measure(text,opts)
    local s = self.scale
    local w,h = ui.measure_text(tostring(text),scaled(opts,"scale",s))
    return w/s,h/s
end
function Canvas:circle(x,y,r,opts)
    local s = self.scale
    return self.h.circle(x*s,y*s,r*s,scaled(opts,"thickness",s))
end
function Canvas:arc(x,y,r,a,b,opts)
    local s = self.scale
    return self.h.arc(x*s,y*s,r*s,a,b,scaled(opts,"thickness",s))
end

local function match(spec, p, active)
    if not active then return end
    if spec.resolve then return spec.resolve(p, active) end
    local names = spec.weapons or spec.weapon
    if type(names) == "string" then names = { names } end
    for k,v in pairs(names or {}) do
        local name = type(k) == "number" and v or k
        if active == name or active:match("^mods/[^/]+/(.+)$") == name then
            return type(k) == "number" or v
        end
    end
end

local function sample(p, active, spec, recipe)
    local loaded, capacity, reserve = p:weapon_magazine()
    local hands = p:hands_state() or {}
    local busy = hands.pending_action == "reload" or (hands.node or ""):find("^reload")
        or (hands.state or ""):find("^reloading")
    return {weapon=active, loaded=loaded or p:weapon_ammo(), capacity=capacity, reserve=reserve,
        reloading=not not busy, extra=spec.extra and spec.extra(p, recipe, active) or {}}
end

-- Compare values, not Lua table identities. Retain an independent snapshot
-- because an author may update a nested counter in place between ticks.
local function copy(value, depth)
    if type(value) ~= "table" then return value end
    assert(depth > 0, "HUD state exceeds net table depth")
    local result = {}
    for k,v in pairs(value) do result[k] = copy(v, depth-1) end
    return result
end
local function same(a,b)
    if a == b then return true end
    if type(a) ~= "table" or type(b) ~= "table" then return false end
    for k,v in pairs(a) do if not same(v,b[k]) then return false end end
    for k in pairs(b) do if a[k] == nil then return false end end
    return true
end

local function replicate(key, spec, controller)
    local channel = (spec.channel or key) .. "_state"
    if net.is_client() then
        local listener = net.on(channel, function(_, data)
            controller.remote = data.weapon and data or nil
        end, {from="host", args={"table"}})
        return function() listener:remove() end
    end
    local sent = {}
    on.tick(key, function()
        if not net.is_multiplayer() then sent = {}; return end
        local current = {}
        for _, p in ipairs(player.all()) do
            if p ~= player.local_player() then
                local active = p:alive() and p:active_weapon()
                local recipe = controller:is_enabled() and match(spec, p, active)
                local old = sent[p]
                local data = recipe and sample(p, active, spec, recipe) or nil
                if not same(old, data) and net.send(p, channel, data or {}) then
                    old = copy(data, 4)
                end
                current[p] = old
            end
        end
        sent = current
    end)
    return function()
        for p in pairs(sent) do if p:exists() then net.send(p, channel, {}) end end
        on.unhook("tick", key)
    end
end

local white = {1,1,1,1}
local function default_card(ctx, c, theme)
    local x,y = c:anchor(theme.anchor or "bottom_right", theme.dx or -220, theme.dy or -86)
    c:rect(x,y,196,62,theme.background or {0,0,0,.7})
    c:text(x+10,y+6,theme.title or ctx.weapon:match("[^/]+$"),{color=theme.color or white})
    local count = ctx.loaded and tostring(ctx.loaded) or ""
    if ctx.reserve then count = count .. " | " .. ctx.reserve end
    if ctx.reloading then count = "RELOADING" end
    if count ~= "" then c:text(x+10,y+29,count,{color=theme.accent or white,scale=1.4}) end
end
local function default_sight(c, cfg)
    if type(cfg) ~= "table" then cfg = {} end
    local x,y = c:anchor("center")
    local color, size = cfg.color or white, cfg.size or 20
    if cfg.material then
        c:image(x-size/2,y-size/2,size,size,cfg.material,color)
    else
        c:line(x-size/2,y,x+size/2,y,cfg.thickness,color)
        c:line(x,y-size/2,x,y+size/2,cfg.thickness,color)
    end
end

local function controller(spec, scoped)
    local key = alloc_key(scoped and "weapon_hud" or "player_hud", spec.key)
    local sight = spec.draw_reticle or spec.reticle or spec.crosshair
    local hide = spec.hide_stock
    if hide == nil then
        hide = scoped and {"weaponinfo"} or {}
        if sight then hide[#hide+1] = "reticle" end
    end
    local handle, enabled, removed = {}, spec.enabled ~= false, false
    function handle:is_enabled() return enabled and not removed end
    function handle:set_enabled(value)
        enabled = not not value
        if not enabled then M.unsuppress(self) end
    end
    function handle:enable() self:set_enabled(true) end
    function handle:disable() self:set_enabled(false) end
    local stop
    if scoped and spec.sync ~= false then stop = replicate(key, spec, handle) end
    function handle:remove()
        if removed then return end
        removed = true
        M.unsuppress(self)
        on.unhook("hud_paint", key)
        if stop then stop() end
    end
    handle.unregister = handle.remove
    on.hud_paint(key, function(h)
        if not handle:is_enabled() then return end
        local p = player.local_player()
        if not p then M.unsuppress(handle); return end
        local alive, active = p:alive(), p:active_weapon()
        local recipe = scoped and alive and match(spec, p, active)
        if scoped and not recipe then M.unsuppress(handle); return end
        local remote = handle.remote
        local ctx
        if remote and remote.weapon == active then
            ctx = copy(remote,4)
        else
            ctx = sample(p,active,spec,recipe)
        end
        ctx.player, ctx.alive, ctx.recipe = p, alive, recipe
        if not scoped then
            ctx.health, ctx.max_health = p:health(), p:max_health()
            ctx.armor = p:get("playerHealth.components[1].cur")
            ctx.max_armor = p:get("playerHealth.components[1].max")
        end
        for name, fn in pairs(spec.bindings or {}) do ctx[name] = fn(p,ctx) end
        local canvas = M.canvas(h,spec.canvas)
        if hide then M.suppress(handle,hide) end
        if spec.draw then spec.draw(ctx,canvas,h)
        elseif scoped then default_card(ctx,canvas,spec.theme or {}) end
        if type(sight) == "function" then sight(ctx,canvas,h)
        elseif sight then default_sight(canvas,sight) end
    end)
    return handle
end

function M.weapon_hud(spec) return controller(spec,true) end
function M.player_hud(spec) return controller(spec,false) end

-- Hit-test a screen-space rectangle against the live Play-mode cursor (or explicit cx, cy).
-- Returns inside (boolean), cursor_x, cursor_y, cursor_active.
function M.cursor_hit_test(x, y, w, h, cx, cy)
    local active = true
    if cx == nil or cy == nil then
        cx, cy, active = ui.cursor()
    end
    local inside = (cx >= x and cx <= (x + w) and cy >= y and cy <= (y + h))
    return inside, cx, cy, active
end

-- Hit-test a screen-space circle against the live Play-mode cursor (or explicit cx, cy).
function M.cursor_in_circle(cx0, cy0, radius, cx, cy)
    local active = true
    if cx == nil or cy == nil then
        cx, cy, active = ui.cursor()
    end
    local dx, dy = cx - cx0, cy - cy0
    local inside = (dx * dx + dy * dy) <= (radius * radius)
    return inside, cx, cy, active
end

-- Retained rectangular HUD panel with optional border, title and custom draw callback.
-- spec: { key, x, y, w, h, bg, border, border_thickness, title, title_color, title_scale,
--         padding, visible, draw=fn(hud, self) }
function M.panel(spec)
    spec = spec or {}
    local key = alloc_key("hud:panel", spec.key)
    local state = {
        x = tonumber(spec.x) or 0,
        y = tonumber(spec.y) or 0,
        w = tonumber(spec.w) or 200,
        h = tonumber(spec.h) or 100,
        bg = spec.bg or { 0.05, 0.05, 0.07, 0.78 },
        border = spec.border,
        border_thickness = tonumber(spec.border_thickness) or 2,
        title = spec.title,
        title_color = spec.title_color or { 1, 1, 1, 1 },
        title_scale = tonumber(spec.title_scale) or 1.0,
        proportional = (spec.proportional == true),
        padding = tonumber(spec.padding) or 8,
        visible = (spec.visible ~= false),
        draw = spec.draw,
    }

    local handle = {}
    function handle:show() state.visible = true end
    function handle:hide() state.visible = false end
    function handle:set_visible(v) state.visible = (v ~= false) end
    function handle:is_visible() return state.visible end
    function handle:set_title(t) state.title = t end
    function handle:set_rect(x, y, w, h)
        state.x, state.y, state.w, state.h = x, y, w, h
    end
    function handle:rect() return state.x, state.y, state.w, state.h end
    function handle:contains(px, py)
        return px >= state.x and px <= (state.x + state.w) and
               py >= state.y and py <= (state.y + state.h)
    end
    function handle:hovered()
        local inside = M.cursor_hit_test(state.x, state.y, state.w, state.h)
        return state.visible and inside
    end
    function handle:remove()
        state.visible = false
        on.unhook("hud_paint", key)
    end

    on.hud_paint(key, function(h)
        if not state.visible then return end
        if state.bg then
            h.rect(state.x, state.y, state.w, state.h, state.bg)
        end
        if state.border then
            h.outline(state.x, state.y, state.w, state.h, state.border_thickness, state.border)
        end
        if state.title and state.title ~= "" then
            local title = eval_str(state.title, "")
            if title ~= "" then
                h.text(state.x + state.padding, state.y + state.padding, title,
                    { color = state.title_color, scale = state.title_scale, proportional = state.proportional })
            end
        end
        if type(state.draw) == "function" then
            state.draw(h, handle)
        end
    end)

    return handle
end

-- Retained progress/health/charge bar with optional label and outline.
-- spec: { key, x, y, w, h, fraction (num|fn), value, max, fill, background,
--         border, border_thickness, label (str|fn), label_color, label_scale, visible }
function M.bar(spec)
    spec = spec or {}
    local key = alloc_key("hud:bar", spec.key)
    local state = {
        x = tonumber(spec.x) or 0,
        y = tonumber(spec.y) or 0,
        w = tonumber(spec.w) or 200,
        h = tonumber(spec.h) or 16,
        fraction = spec.fraction,
        value = tonumber(spec.value) or 0,
        max = tonumber(spec.max) or 1,
        fill = spec.fill or { 0.2, 0.85, 0.35, 1 },
        background = spec.background or { 0, 0, 0, 0.6 },
        border = spec.border,
        border_thickness = tonumber(spec.border_thickness) or 1,
        label = spec.label,
        label_color = spec.label_color or { 1, 1, 1, 1 },
        label_scale = tonumber(spec.label_scale) or 1.0,
        proportional = (spec.proportional == true),
        visible = (spec.visible ~= false),
    }

    local function current_fraction()
        local f
        if state.fraction ~= nil then
            f = eval_num(state.fraction, 0)
        elseif state.max > 0 then
            f = state.value / state.max
        else
            f = 0
        end
        if f < 0 then f = 0 elseif f > 1 then f = 1 end
        return f
    end

    local handle = {}
    function handle:set_fraction(f) state.fraction = f end
    function handle:set_value(v, max_v)
        state.fraction = nil
        state.value = tonumber(v) or 0
        if max_v ~= nil then state.max = tonumber(max_v) or 1 end
    end
    function handle:set_label(s) state.label = s end
    function handle:set_visible(v) state.visible = (v ~= false) end
    function handle:set_rect(x, y, w, h)
        state.x, state.y, state.w, state.h = x, y, w, h
    end
    function handle:remove()
        state.visible = false
        on.unhook("hud_paint", key)
    end

    on.hud_paint(key, function(h)
        if not state.visible then return end
        local f = current_fraction()
        h.bar(state.x, state.y, state.w, state.h, f, state.fill, state.background)
        if state.border then
            h.outline(state.x, state.y, state.w, state.h, state.border_thickness, state.border)
        end
        if state.label ~= nil then
            local text = eval_str(state.label, "")
            if text ~= "" then
                local tw, th = ui.measure_text(text, { scale = state.label_scale, proportional = state.proportional })
                local tx = state.x + (state.w - tw) * 0.5
                local ty = state.y + (state.h - th) * 0.5
                h.text(tx, ty, text,
                    { color = state.label_color, scale = state.label_scale, proportional = state.proportional })
            end
        end
    end)

    return handle
end

-- Retained custom weapon reticle / crosshair centered on the view.
-- Supports 4-arm lines, center dot, outer ring, dynamic charge arc, rotated material
-- sprite, predicate gating, and optional stock reticle suppression.
function M.reticle(spec)
    spec = spec or {}
    local key = alloc_key("hud:reticle", spec.key)
    local owner = {}
    local state = {
        gap = spec.gap ~= nil and spec.gap or 6,
        length = tonumber(spec.length) or 10,
        thickness = tonumber(spec.thickness) or 2,
        color = spec.color or { 1, 1, 1, 0.9 },
        dot_radius = tonumber(spec.dot_radius) or 0,
        ring_radius = tonumber(spec.ring_radius) or 0,
        ring_thickness = tonumber(spec.ring_thickness) or 2,
        ring_color = spec.ring_color,
        ring_segments = tonumber(spec.ring_segments) or 32,
        arc_fraction = spec.arc_fraction,
        arc_radius = tonumber(spec.arc_radius) or 0,
        arc_thickness = tonumber(spec.arc_thickness) or 3,
        arc_start_deg = tonumber(spec.arc_start_deg) or -90,
        arc_color = spec.arc_color,
        arc_segments = tonumber(spec.arc_segments) or 24,
        material = spec.material,
        size = tonumber(spec.size) or 32,
        angle_deg = spec.angle_deg or 0,
        hide_stock = (spec.hide_stock == true),
        predicate = spec.predicate,
        visible = (spec.visible ~= false),
    }

    local function sync_stock(showing)
        if not state.hide_stock then return end
        if showing then M.suppress(owner, "reticle")
        else M.unsuppress(owner, "reticle") end
    end

    local handle = {}
    function handle:set_visible(v)
        state.visible = (v ~= false)
        if not state.visible then sync_stock(false) end
    end
    function handle:set_gap(g) state.gap = g end
    function handle:set_charge(f) state.arc_fraction = f end
    function handle:set_color(c) state.color = c end
    function handle:set_angle(deg) state.angle_deg = deg end
    function handle:remove()
        state.visible = false
        sync_stock(false)
        on.unhook("hud_paint", key)
    end

    on.hud_paint(key, function(h)
        local showing = state.visible
        if showing and type(state.predicate) == "function" then
            showing = not not state.predicate()
        end
        sync_stock(showing)
        if not showing then return end

        local cx, cy = h.width * 0.5, h.height * 0.5
        if state.material and state.material ~= "" then
            local half = state.size * 0.5
            local ang = eval_num(state.angle_deg, 0)
            h.image_rot(cx - half, cy - half, state.size, state.size, ang, state.material, state.color)
        end
        if state.length > 0 then
            local gap = math.max(0, eval_num(state.gap, 6))
            local len = state.length
            local t = state.thickness
            h.line(cx - gap - len, cy, cx - gap, cy, t, state.color)
            h.line(cx + gap, cy, cx + gap + len, cy, t, state.color)
            h.line(cx, cy - gap - len, cx, cy - gap, t, state.color)
            h.line(cx, cy + gap, cx, cy + gap + len, t, state.color)
        end
        if state.dot_radius > 0 then
            h.circle(cx, cy, state.dot_radius, { color = state.color, filled = true, thickness = 1, segments = 16 })
        end
        if state.ring_radius > 0 then
            h.circle(cx, cy, state.ring_radius,
                { color = state.ring_color or state.color, filled = false, thickness = state.ring_thickness, segments = state.ring_segments })
        end
        if state.arc_radius > 0 and state.arc_fraction ~= nil then
            local frac = math.max(0, math.min(1, eval_num(state.arc_fraction, 0)))
            if frac > 0.001 then
                local start_a = state.arc_start_deg
                local end_a = start_a + 360.0 * frac
                h.arc(cx, cy, state.arc_radius, start_a, end_a,
                    { thickness = state.arc_thickness, color = state.arc_color or state.color, segments = state.arc_segments })
            end
        end
    end)

    return handle
end

-- Alias for ergonomic crosshair authoring.
M.crosshair = M.reticle

-- Retained 3D world-space HUD marker (floating label / health bar / indicator).
-- spec: { key, target (entity|vec3|fn), offset={0,0,72}, label (str|fn), color,
--         scale, radius, bar_fraction (num|fn), bar_w, bar_h, bar_fill, clamp_edge,
--         edge_pad, visible }
function M.world_marker(spec)
    spec = spec or {}
    local key = alloc_key("hud:world_marker", spec.key)
    local state = {
        target = spec.target,
        offset = spec.offset or { 0, 0, 0 },
        label = spec.label,
        color = spec.color or { 1, 1, 1, 1 },
        scale = tonumber(spec.scale) or 1.0,
        proportional = (spec.proportional == true),
        radius = tonumber(spec.radius) or 4,
        bar_fraction = spec.bar_fraction,
        bar_w = tonumber(spec.bar_w) or 64,
        bar_h = tonumber(spec.bar_h) or 6,
        bar_fill = spec.bar_fill or { 0.9, 0.2, 0.2, 1 },
        bar_bg = spec.bar_bg or { 0, 0, 0, 0.6 },
        clamp_edge = (spec.clamp_edge == true),
        edge_pad = tonumber(spec.edge_pad) or 24,
        visible = (spec.visible ~= false),
    }

    local function resolve_pos()
        local t = state.target
        if type(t) == "function" then t = t() end
        if not t then return nil end
        if type(t) == "userdata" or (type(t) == "table" and type(t.position) == "function") then
            t = t:position()
            if not t then return nil end
        end
        if type(t) ~= "table" then return nil end
        return vec(t) + vec(state.offset)
    end

    local handle = {}
    function handle:set_target(t) state.target = t end
    function handle:set_label(s) state.label = s end
    function handle:set_visible(v) state.visible = (v ~= false) end
    function handle:remove()
        state.visible = false
        on.unhook("hud_paint", key)
    end

    on.hud_paint(key, function(h)
        if not state.visible then return end
        local pos = resolve_pos()
        if not pos then return end
        local sx, sy, on_screen = ui.world_to_screen(pos)
        if not sx then return end
        if not on_screen then
            if not state.clamp_edge then return end
            local pad = state.edge_pad
            sx = math.max(pad, math.min(h.width - pad, sx))
            sy = math.max(pad, math.min(h.height - pad, sy))
        end
        if state.radius > 0 then
            h.circle(sx, sy, state.radius, { color = state.color, filled = true, thickness = 1, segments = 16 })
        end
        if state.bar_fraction ~= nil then
            local frac = math.max(0, math.min(1, eval_num(state.bar_fraction, 0)))
            h.bar(sx - state.bar_w * 0.5, sy - state.radius - state.bar_h - 4,
                  state.bar_w, state.bar_h, frac, state.bar_fill, state.bar_bg)
        end
        if state.label ~= nil then
            local text = eval_str(state.label, "")
            if text ~= "" then
                local tw, th = ui.measure_text(text, { scale = state.scale, proportional = state.proportional })
                local top_y = sy - state.radius - th - 4
                if state.bar_fraction ~= nil then top_y = top_y - state.bar_h - 4 end
                h.text(sx - tw * 0.5, top_y, text,
                    { color = state.color, scale = state.scale, proportional = state.proportional })
            end
        end
    end)

    return handle
end

-- Retained wrapper for a local player HUD element.
-- ply: player entity; name: unique element name; spec: { x, y, w, h, color, material,
--      text, text_scale, uv, visible }
function M.stock_element(ply, name, spec)
    assert(ply ~= nil and type(name) == "string" and name ~= "",
        "hud.stock_element needs a player and a non-empty element name")
    spec = spec or {}
    local destroyed = false

    local elem, reason = ply:hud_element(name)
    if not elem then return nil, reason end

    local handle = { name = name }
    function handle:set_position(x, y, w, h)
        if destroyed then return end
        return elem:set_rect(x, y, w, h)
    end
    function handle:set_uv(u1, v1, u2, v2)
        if destroyed then return end
        return elem:set_uv(u1, v1, u2, v2)
    end
    function handle:set_color(rgba)
        if destroyed or type(rgba) ~= "table" then return end
        return elem:set_color(rgba)
    end
    function handle:set_material(mat)
        if destroyed or not mat then return end
        return elem:set_material(mat)
    end
    function handle:set_text(text)
        if destroyed then return end
        return elem:set_text(tostring(text or ""))
    end
    function handle:set_text_scale(scale)
        if destroyed then return end
        return elem:set_text_scale(tonumber(scale) or 1.0)
    end
    function handle:show(visible)
        if destroyed then return end
        if visible == false then return elem:hide() end
        return elem:show()
    end
    function handle:destroy()
        if destroyed then return end
        destroyed = elem:remove()
        return destroyed
    end

    if spec.x and spec.y and spec.w and spec.h then
        handle:set_position(spec.x, spec.y, spec.w, spec.h)
    end
    if spec.uv then
        handle:set_uv(spec.uv[1] or 0, spec.uv[2] or 0, spec.uv[3] or 1, spec.uv[4] or 1)
    end
    if spec.color then handle:set_color(spec.color) end
    if spec.material then handle:set_material(spec.material) end
    if spec.text then handle:set_text(spec.text) end
    if spec.text_scale then handle:set_text_scale(spec.text_scale) end
    if spec.visible == false then handle:show(false) end

    return handle
end

return M
