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
    local size = opts.virtual_size
    local height = size and size[2] or opts.height or 720
    assert(height > 0 and h.width > 0 and h.height > 0, "hud.canvas needs positive dimensions")
    local scale = h.height / height
    if size then
        assert(size[1] > 0, "hud.canvas needs positive dimensions")
        scale = math.min(scale, h.width / size[1])
    end
    local fw, fh = h.width/scale, h.height/scale
    local width = size and size[1] or fw
    local safe = opts.safe_frame_16_9 == false and width or math.min(width, height * (opts.max_aspect or 16/9))
    local pad = math.max(0, math.min(opts.padding or 0, safe/2, height/2))
    local i = opts.safe_insets or {}
    return setmetatable({ h=h, width=width, height=height, scale=scale,
        full_width=fw, full_height=fh, ox=(fw-width)/2, oy=(fh-height)/2,
        left=(width-safe)/2+pad+(i.left or 0), right=(width+safe)/2-pad-(i.right or 0),
        top=pad+(i.top or 0), bottom=height-pad-(i.bottom or 0) }, Canvas)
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
    return self.h.rect((x+self.ox)*s,(y+self.oy)*s,w*s,h*s,color)
end
function Canvas:quad(points,color,opts)
    local xy = {}
    for i=1,8,2 do
        xy[i],xy[i+1] = (points[i]+self.ox)*self.scale,(points[i+1]+self.oy)*self.scale
    end
    return self.h.quad(xy,color,opts)
end
function Canvas:world_to_screen(pos)
    local x,y,visible = ui.world_to_screen(pos)
    if x and y then return x/self.scale-self.ox,y/self.scale-self.oy,visible end
end
function Canvas:bar(x,y,w,h,fraction,fill,bg)
    local s = self.scale
    return self.h.bar((x+self.ox)*s,(y+self.oy)*s,w*s,h*s,fraction,fill,bg)
end
function Canvas:image(x,y,w,h,material,color,uv)
    local s = self.scale
    return self.h.image((x+self.ox)*s,(y+self.oy)*s,w*s,h*s,material,color,uv)
end
function Canvas:image_rot(x,y,w,h,angle,material,color,uv)
    local s = self.scale
    return self.h.image_rot((x+self.ox)*s,(y+self.oy)*s,w*s,h*s,angle,material,color,uv)
end
function Canvas:outline(x,y,w,h,t,color)
    local s = self.scale
    return self.h.outline((x+self.ox)*s,(y+self.oy)*s,w*s,h*s,(t or 1)*s,color)
end
function Canvas:line(x,y,x2,y2,t,color)
    local s = self.scale
    return self.h.line((x+self.ox)*s,(y+self.oy)*s,(x2+self.ox)*s,(y2+self.oy)*s,(t or 1)*s,color)
end
function Canvas:text(x,y,text,opts)
    local s = self.scale
    return self.h.text((x+self.ox)*s,(y+self.oy)*s,tostring(text),scaled(opts,"scale",s))
end
function Canvas:measure(text,opts)
    local s = self.scale
    local w,h = ui.measure_text(tostring(text),scaled(opts,"scale",s))
    return w/s,h/s
end
function Canvas:circle(x,y,r,opts)
    local s = self.scale
    return self.h.circle((x+self.ox)*s,(y+self.oy)*s,r*s,scaled(opts,"thickness",s))
end
function Canvas:arc(x,y,r,a,b,opts)
    local s = self.scale
    return self.h.arc((x+self.ox)*s,(y+self.oy)*s,r*s,a,b,scaled(opts,"thickness",s))
end

local function match(spec, p, active)
    if not active then return end
    local namespace = active:match("^mods/([^/]+)/")
    if namespace and spec.publisher_salt and namespace~=spec.publisher_salt and
        not (spec.weapons and spec.weapons[active]) then return end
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

local function hash_channel(prefix, id)
    local h = 0
    local s = tostring(id or "")
    for i = 1, #s do h = (h * 31 + s:byte(i)) & 0x3fffffff end
    return prefix .. tostring(h)
end

local function replicate_player_state(key, spec, controller, build_fn, discrete_fn)
    local channel = (spec.channel or key) .. "_state"
    if net.is_client() then
        local listener = net.on(channel, function(_, data, owner)
            local viewer = player.local_player()
            if not viewer or (owner and owner ~= viewer) then return end
            controller.remote = (type(data) == "table" and data._active) and data or nil
            controller.remote_owner = controller.remote and viewer
        end, {from="host", args={"table","player?"}})
        return function() listener:remove() end
    end
    local sent, times = {}, {}
    on.tick(key, function()
        if not net.is_multiplayer() then sent, times = {}, {}; return end
        local current, latest, t = {}, {}, clock()
        for _, p in ipairs(player.all()) do
            if p ~= player.local_player() then
                local alive = not p.alive or p:alive()
                local data = (alive and controller:is_enabled()) and build_fn(p) or nil
                local old = sent[p]
                local last = times[p]
                local age = last and t - last
                local transition = not data or not old or (discrete_fn and discrete_fn(old, data))
                if (transition or not age or age < 0 or age >= 0.1) and not same(old, data) then
                    if net.send(p, channel, data or {}, p) then
                        old, last = copy(data, 4), t
                    end
                end
                current[p], latest[p] = old, last
            end
        end
        sent, times = current, latest
    end)
    return function()
        for p in pairs(sent) do if p:exists() then net.send(p, channel, {}, p) end end
        on.unhook("tick", key)
    end
end

function M.is_default_theme()
    local cfg = ui and ui.player_hud and ui.player_hud()
    return not cfg or not cfg.theme or cfg.theme == "" or cfg.theme == "default"
end

local function replicate(key, spec, controller, packet)
    local channel = (spec.channel or key) .. "_state"
    if net.is_client() then
        local listener = net.on(channel, function(_, data, owner)
            -- Older publishers sent just the sample to the target connection.
            -- A supplied owner must still match the viewer's current life.
            local viewer = player.local_player()
            if not viewer or (owner and owner ~= viewer) then return end
            controller.remote = data.weapon and data or nil
            controller.remote_owner = controller.remote and viewer
        end, {from="host", args={"table","player?"}})
        return function() listener:remove() end
    end
    local sent, times = {}, {}
    on.tick(key, function()
        if not net.is_multiplayer() then sent, times = {}, {}; return end
        local current, latest, t = {}, {}, clock()
        for _, p in ipairs(player.all()) do
            if p ~= player.local_player() then
                local active = p:alive() and p:active_weapon()
                local recipe = controller:is_enabled() and match(spec, p, active)
                local old = sent[p]
                local data
                if recipe then
                    if packet then data = packet(p, active, recipe)
                    else data = sample(p, active, spec, recipe) end
                end
                -- A shot, pickup or reload is discrete. Only continuous
                -- gauges share the 100 ms cadence. No idle heartbeat.
                local last = times[p]
                local age = last and t - last
                local transition = not data or not old or old.weapon ~= data.weapon
                    or data.mode ~= old.mode or data.clip ~= old.clip or data.loaded ~= old.loaded
                    or data.reserve ~= old.reserve or data.count ~= old.count
                    or data.clip_size ~= old.clip_size or data.capacity ~= old.capacity
                if (transition or not age or age < 0 or age >= 0.1) and not same(old, data) then
                    if net.send(p, channel, data or {}, p) then
                        old, last = copy(data, 4), t
                    end
                end
                current[p], latest[p] = old, last
            end
        end
        sent, times = current, latest
    end)
    return function()
        for p in pairs(sent) do if p:exists() then net.send(p, channel, {}, p) end end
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

function M.legacy_sight(h)
    if ui.player_hud then
        local cfg = ui.player_hud()
        if cfg.theme == "hidden" or cfg.crosshair ~= "default" then return false end
    end
    for _,row in ipairs(h.layers or {}) do
        if row.sight or row.cursor then return false end
    end
    return true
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
        local remote = handle.remote_owner == p and handle.remote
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
        if scoped then
            for _,row in ipairs(h.layers or {}) do
                if row.weapon or row.weapon_slot then M.unsuppress(handle); return end
            end
        end
        if hide then M.suppress(handle,hide) end
        if spec.draw then spec.draw(ctx,canvas,h)
        elseif spec.display then spec.display(ctx,canvas,h)
        elseif scoped then default_card(ctx,canvas,spec.theme or {}) end
        if not M.legacy_sight(h) then M.unsuppress(handle,"reticle"); return end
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
        local showing = state.visible and M.legacy_sight(h)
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

-- The built-in adapter owns only the custom weapon readout and gadget cells.
-- All geometry is expressed in the same 1280 by 720 frame.
local ice, amber, red = {.34,.84,.98,.88}, {1,.62,.16,.92}, {1,.22,.16,.95}
local glass, rail = {.03,.06,.09,.72}, {.13,.30,.37,.64}
local function clamp(x) return math.max(0,math.min(1,x or 0)) end
local function pulse(ms) return {1,.22,.16,.80+.15*math.cos(ms*.012)} end
local function slant(c,x,y,w,h,color)
    local d = -.22*h
    c:quad({x,y,x+w,y,x+w+d,y+h,x+d,y+h},color)
end
local function plate(c,x,y,w,h,color)
    slant(c,x,y,w,h,glass)
    slant(c,x,y,w,1.5,color)
    slant(c,x,y,1.5,h,color)
    slant(c,x+w-1.5,y,1.5,h,color)
end
local function label(c,x,y,text,color,scale,font,width,align)
    local opts = {font=font or "eurostileconreg", scale=scale, align=align or "right",
        color=color, shear_x=-.18, tracking=.4, shadow=true}
    if width then
        local w = c:measure(text,{scale=scale,font=opts.font,tracking=opts.tracking})
        if w > width then opts.scale = scale*width/w end
    end
    c:text(x,y,text,opts)
end
local function meter(c,x,y,width,fraction,colors)
    slant(c,x,y,width,4,rail)
    if fraction > 0 then slant(c,x,y,width*clamp(fraction),4,colors) end
end
local function pips(c,x,y,width,n,filled,color)
    n = math.max(1,math.min(n,24))
    local step = width/n
    for i=0,n-1 do
        local f = clamp(filled-i)
        slant(c,x+i*step,y,step-2,7,rail)
        if f>0 then slant(c,x+i*step,y,(step-2)*f,7,color) end
    end
end

local function praetor(c,s)
    local w = s.weapon
    local x,y = c:anchor("bottom_right",-292,-104)
    local tint = (w.empty or w.overheated) and pulse(s.time_ms) or w.low and amber or ice
    plate(c,x,y,260,76,tint)
    if w.icon then c:image(x+4,y+20,82,36,w.icon,white) end
    local right = x+240
    local mode, status = w.mode,w.status_text
    local number, gap = nil,0
    if mode == "magazine" then
        number, gap = w.clip,65
        label(c,right,y+34,"/ "..(w.infinite and "INF" or w.reserve),ice,1.1,nil,61)
        if w.reloading then
            meter(c,x+82,y+62,151,w.reload_frac,tint)
            status = status or "RELOADING"
        end
    elseif mode == "pool" then
        number = w.infinite and "INF" or w.count
    elseif mode == "heat" then
        number = math.floor(w.heat*100+.5).."%"
        pips(c,x+85,y+59,148,12,12*w.heat,tint)
        if w.overheated then
            status = status or "OVERHEAT"
            meter(c,x+85,y+68,148,w.cooldown_frac,ice)
        end
    elseif mode == "charge" then
        number = w.charges
        pips(c,x+85,y+59,148,w.max_charges,w.charges+w.progress,tint)
        if w.ready then status = status or "READY" end
        if w.charges<w.max_charges then meter(c,x+85,y+68,148,w.progress,tint) end
    end
    if number then
        label(c,right-gap,y+19,number,tint,2.1,"tt_supermolot_bold",146-gap)
        label(c,right+3,y+3,status or w.title,white,.83,"tt_supermolot",156)
    else
        label(c,right,y+23,w.title,tint,1.27,"tt_supermolot_bold",w.icon and 149 or 216)
        if status then label(c,right,y+49,status,white,.8,nil,150) end
    end
    local a = w.aux
    if a then
        local color = a.state=="danger" and red or a.state=="warn" and amber or ice
        plate(c,x+72,y-33,195,27,color)
        if a.icon then c:image(x+76,y-29,18,18,a.icon,white) end
        if a.label then label(c,x+150,y-29,a.label,color,.8,nil,54) end
        if a.kind=="alt_pool" then label(c,x+252,y-30,a.count or 0,color,1,"tt_supermolot_bold",95)
        elseif a.kind=="pips" then pips(c,x+160,y-23,90,a.max or 1,a.count or 0,color)
        else meter(c,x+160,y-22,90,a.value or 0,color) end
    end
end

local function gadgets(c,s)
    for i,a in ipairs(s.abilities) do
        local x,y = c:anchor("bottom_right",-406-98*((i-1)%3),-92-69*math.floor((i-1)/3))
        local color = a.state=="danger" and red or a.state=="warn" and amber or a.ready and ice or white
        plate(c,x,y,90,60,color)
        if a.icon then c:image(x+3,y+7,28,26,a.icon,color) end
        label(c,x+78,y+8,a.label or a.id,color,.85,"tt_supermolot",a.icon and 45 or 68)
        label(c,x+75,y+29,a.bind_hint or a.charges or (a.ready and "READY" or ""),color,.76,nil,61)
        meter(c,x-2,y+50,72,a.ready and 1 or a.progress or 0,color)
    end
end

local function minimal(c,s)
    local v,w = s.vitals,s.weapon
    label(c,30,665,math.ceil(v.health),v.health<=25 and red or ice,1.5,"tt_supermolot_bold",95,"left")
    label(c,132,671,math.ceil(v.armor),white,1.1,nil,75,"left")
    local value = w.mode=="magazine" and (w.clip.." / "..w.reserve) or
        w.mode=="heat" and (math.floor(w.heat*100+.5).."%") or w.mode=="charge" and w.charges or
        w.mode=="pool" and (w.infinite and "INF" or w.count)
    if value then label(c,1250,665,value,w.empty and red or w.low and amber or ice,1.5,"tt_supermolot_bold",210) end
end

-- One collection pass precedes every paint. Lua states never share closures,
-- userdata or mutable tables. The publisher resolves names in its own scope.
local themes, publishers, demon_publishers, equip_publishers, prompt_publishers, trans_publishers, abilities, overlays = {}, {}, {}, {}, {}, {}, {}, {}
local pending, active_theme, local_cursor, installed = {},nil,nil,false
local masks = {
    vitals={"health","demon_info","equipment","damage","enviro_dmg","security","perks"},
    weapon={"weaponinfo","quickinfo","ooa","ar_shot","repeater_ammo","plasma",
        "plasma_mod","rocket","rocket_ammo","gauss_ammo"},
    objectives={"objectives","progress","progress_bar"},
    poi={"poi"}, match={"score","countdown"}, comms={"callouts","ticker","kill","vega_vo"},
    prompt={}
}
local order = {"vitals","weapon","abilities","objectives","poi","match","comms","prompt"}
local modes = {none=true,pool=true,magazine=true,heat=true,charge=true}
local fallback = {virtual_size={1280,720}}
local function material(name)
    if name and name ~= "" then return ui.hud_material(name) end
end
local function image(name)
    if name and name ~= "" then
        local ok,result = pcall(native,name)
        if ok then return result end
    end
end
local function packet(spec,p,active,entry)
    local data = spec.state(p,active,entry)
    if not data then return end
    assert(modes[data.mode], "Unknown HUD weapon mode")
    local out = copy(data,4)
    out.weapon, out.icon = active,material(data.icon)
    if out.aux then out.aux.icon = material(data.aux.icon) end
    return out
end
local function demon_packet(id,spec,p)
    local data = spec.state(p)
    if not data then return end
    local out = copy(data,4)
    local hp = tonumber(out.health) or 0
    local mhp = tonumber(out.health_max or out.max_health) or math.max(1,hp)
    local ar = tonumber(out.armor) or 0
    local mar = tonumber(out.armor_max or out.max_armor) or 0
    out._active = true
    out.id = tostring(out.id or id)
    out.title = tostring(out.title or spec.title or out.id)
    out.icon = material(data.icon or spec.icon)
    out.health,out.health_max,out.max_health = hp,mhp,mhp
    out.armor,out.armor_max,out.max_armor = ar,mar,mar
    if type(out.meter)=="number" then out.meter = clamp(out.meter) else out.meter = nil end
    local abs = {}
    if type(data.abilities)=="table" then
        for i,a in ipairs(data.abilities) do
            if type(a)=="table" then
                local ab = copy(a,3)
                ab.id = tostring(a.id or (out.id.."_"..i))
                ab.label = tostring(a.label or ab.id)
                ab.icon = material(a.icon)
                ab.slot = tonumber(a.slot) or i
                ab.max_charges = math.max(1,math.floor(tonumber(a.max_charges) or 1))
                local rdy = a.ready
                if rdy==nil then rdy = (tonumber(a.charges) or 0)>0 or (tonumber(a.progress) or 0)>=0.999 end
                ab.ready = not not rdy
                ab.charges = math.max(0,math.floor(tonumber(a.charges) or (ab.ready and 1 or 0)))
                ab.progress = clamp(a.progress==nil and (ab.ready and 1 or 0) or a.progress)
                ab.active = not not a.active
                abs[#abs+1] = ab
            end
        end
    end
    out.abilities = abs
    return out
end
local function equip_packet(id,spec,p)
    local data = spec.state(p)
    if not data then return end
    local out = copy(data,4)
    out._active = true
    out.id = tostring(out.id or id)
    out.slot = tostring(out.slot or spec.slot or "throwable")
    out.label = tostring(out.label or spec.label or out.id)
    out.bind_hint = out.bind_hint or spec.bind_hint
    out.icon = material(data.icon or spec.icon)
    out.max_charges = math.max(1,math.floor(tonumber(out.max_charges) or 1))
    local rdy = out.ready
    if rdy==nil then rdy = (tonumber(out.charges) or 0)>0 or (tonumber(out.progress) or 0)>=0.999 end
    out.ready = not not rdy
    out.charges = math.max(0,math.floor(tonumber(out.charges) or (out.ready and 1 or 0)))
    out.progress = clamp(out.progress==nil and (out.ready and 1 or 0) or out.progress)
    out.active = not not out.active
    return out
end
local function prompt_packet(id,spec,p)
    local data = spec.state(p)
    if not data then return end
    local txt = tostring(data.text or data.prompt or "")
    if txt == "" then return end
    local out = copy(data,3)
    out.id = tostring(out.id or id)
    out.text = txt
    out.bind_text = tostring(out.bind_text or spec.bind_text or "[USE]")
    if type(out.progress) == "number" then out.progress = clamp(out.progress) else out.progress = nil end
    return out
end
local function trans_packet(id,spec,p)
    local data = spec.state(p)
    if not data then return end
    local sub = tostring(data.subtitle or data.text or "")
    local spk = tostring(data.speaker or spec.speaker or "")
    if sub == "" and spk == "" then return end
    local out = copy(data,3)
    out.id = tostring(out.id or id)
    out.speaker = spk
    out.subtitle = sub
    out.text = sub
    local dur = math.max(0.001, tonumber(out.duration_s or out.duration) or 4.5)
    local rem = math.max(0, tonumber(out.remaining_s or out.remaining) or dur)
    out.duration_s = dur
    out.remaining_s = rem
    out.progress = clamp(1.0 - rem / dur)
    return out
end
local vm_tag = tostring({})
local function merge(s,layers)
    local stock, custom, theme, first, demon_row, prompt_row, trans_row = s.stock_weapon
    local list, eq_list, seen_ab = {}, {}, {}
    local function push_ab(a)
        if type(a)=="table" and type(a.id)=="string" and not seen_ab[a.id] then
            seen_ab[a.id] = true
            a.icon_path = type(a.icon)=="string" and a.icon or a.icon_path or ""
            a.icon = type(a.icon)=="string" and image(a.icon) or a.icon
            list[#list+1] = a
        end
    end
    for _,row in ipairs(layers) do
        if row.kit and type(row.abilities)=="table" then
            first = first or row
            if row.theme and (s.active_hud.theme_salt=="" or row.salt==s.active_hud.theme_salt) then
                if not theme or (not theme.sight and not theme.weapon_slot and (row.sight or row.weapon_slot)) then
                    theme = row
                end
            end
            if type(row.weapon)=="table" and modes[row.weapon.mode] and
                (not custom or custom.automatic and not row.automatic) then custom = row end
            if not demon_row and type(row.demon)=="table" then demon_row = copy(row.demon,4) end
            if not prompt_row and type(row.prompt)=="table" then prompt_row = copy(row.prompt,3) end
            if not trans_row and type(row.transmission)=="table" then trans_row = copy(row.transmission,3) end
            if type(row.equipments)=="table" then
                for _,eq in ipairs(row.equipments) do
                    if type(eq)=="table" and type(eq.id)=="string" then
                        local ec = copy(eq,3)
                        ec.icon_path = type(ec.icon)=="string" and ec.icon or ""
                        ec.icon = image(ec.icon)
                        eq_list[#eq_list+1] = ec
                    end
                end
            end
            for _,a in ipairs(row.abilities) do push_ab(copy(a,3)) end
        end
    end
    if demon_row then
        demon_row.icon_path = type(demon_row.icon)=="string" and demon_row.icon or ""
        demon_row.icon = image(demon_row.icon)
        for _,ab in ipairs(demon_row.abilities or {}) do
            ab.icon_path = type(ab.icon)=="string" and ab.icon or ""
            ab.icon = image(ab.icon)
            push_ab(copy(ab,3))
        end
    end
    local primary_eq = nil
    for _,eq in ipairs(eq_list) do
        if not primary_eq or (primary_eq.slot~="throwable" and eq.slot=="throwable") then primary_eq = eq end
        push_ab({
            id = "eq_"..eq.id,
            label = eq.label,
            icon = eq.icon,
            icon_path = eq.icon_path,
            charges = eq.charges,
            max_charges = eq.max_charges,
            progress = eq.progress,
            ready = eq.ready,
            active = eq.active,
            bind_hint = eq.bind_hint,
            slot = eq.slot=="throwable" and 90 or 91,
        })
    end
    table.sort(list,function(a,b)
        if a.slot ~= b.slot then return (a.slot or 9999)<(b.slot or 9999) end
        return a.id < b.id
    end)
    local w = {clip=0,clip_size=0,reserve=0,reserve_max=0,reload_frac=0,
        overheated=false,charges=0,max_charges=0,active=false,extra={}}
    for k,v in pairs(stock) do w[k] = v end
    w.mode = stock.uses_ammo and "pool" or "none"
    w.progress,w.cooldown_frac = stock.charge_frac,stock.cooling_frac
    if custom then
        local d = custom.weapon
        for k,v in pairs(d) do w[k] = v end
        w.decl = d.weapon
        w.infinite,w.reloading,w.overheated = d.infinite or false,d.reloading or false,d.overheated or false
        w.heat,w.progress,w.cooldown_frac = d.heat or 0,d.progress or 0,d.cooldown_frac or 0
        local n,cap = w.count,w.max
        if w.mode=="magazine" then n,cap = w.clip,w.clip_size
        elseif w.mode=="heat" then n,cap = w.overheated and 0 or 1-w.heat,1
        elseif w.mode=="charge" then n,cap = w.charges,w.max_charges
        elseif w.mode=="none" then n,cap = 1,1 end
        w.empty,w.low = d.empty,d.low
        if w.empty==nil then w.empty = not w.infinite and n<=0 end
        if w.low==nil then w.low = not w.infinite and cap>0 and n<=cap*.25 end
    end
    w.heat,w.cooldown_frac = clamp(w.heat),clamp(w.cooldown_frac)
    w.progress,w.reload_frac = clamp(w.progress),clamp(w.reload_frac)
    if w.ready==nil then w.ready = not (w.empty or w.reloading or w.overheated) end
    w.is_custom = custom~=nil
    w.title = w.title or (w.decl or ""):match("[^/]+$") or ""
    w.icon_path = type(w.icon)=="string" and w.icon or ""
    w.icon = image(w.icon)
    w.slots,w.wheel = copy(stock.slots,3),copy(stock.wheel,4)
    for _,slot in ipairs(w.slots) do slot.icon=image(slot.icon) end
    for _,wedge in ipairs(w.wheel.wedges or {}) do wedge.icon=image(wedge.icon) end
    if w.aux then w.aux.icon = image(w.aux.icon) end
    s.weapon,s.abilities,s.demon,s.equipment,s.equipment_list = w,list,demon_row,primary_eq,eq_list
    s.interact_prompt,s.transmission = prompt_row,trans_row
    return theme or first, custom
end
-- The engine's per-mode fire counter advances on FinishFire. A local
-- edge has a local time, even if the owner joined long after the host.
-- Equipping a gun with a nonzero counter must not replay its last shot.
local function sample_shot(pub,p,active)
    local state = p.weapon_state and p:weapon_state()
    local count = state and state.shot_count
    if not count or count<0 or (state.weapon and state.weapon~=active) then
        pub.shot = nil
        return
    end
    local shot = pub.shot
    if not shot or shot.owner~=p or shot.weapon~=active or shot.mode~=state.fire_mode or
        count<shot.count or (shot.time and now()<shot.time) then
        shot = {owner=p,weapon=active,mode=state.fire_mode,count=count}
        pub.shot = shot
    elseif count>shot.count then
        shot.count,shot.time = count,now()
    end
    return shot.time
end

-- A local magazine can be ahead of the last host packet. Never call the
-- publisher's simulation callback on a client or mutate its saved packet.
local function viewer_sample(pub,p,active,recipe)
    local d = pub.remote_owner==p and pub.remote or nil
    if d and d.weapon~=active then d=nil end
    if not p or not p.weapon_magazine or (d and d.mode and d.mode~="magazine") then return d end
    local clip,size,reserve = p:weapon_magazine()
    if clip==nil or not size or size<=0 then return d end
    if d and d.clip==clip and d.clip_size==size and d.reserve==reserve then return d end
    local out = d and copy(d,4) or {weapon=active}
    if not d and type(recipe)=="table" then
        out.title,out.icon = recipe.title,material(recipe.hud_icon or recipe.icon)
    end
    out.mode,out.clip,out.clip_size,out.reserve = "magazine",clip,size,reserve or out.reserve or 0
    out.empty,out.low,out.ready = clip==0,clip<=size*.25,nil
    return out
end

local function collect_weapons(salt,s,row,player_local)
    local active = s and s.stock_weapon.decl
    -- The HUD can trail a weapon switch or be absent during hydration.
    -- Always apply model controls to the currently equipped local item.
    if player_local and player_local.active_weapon then
        active = player_local:active_weapon()
        if player_local.alive and not player_local:alive() then active=nil end
    end
    local client = net and net.is_client and net.is_client()
    for _,pub in ipairs(publishers) do
        local spec = pub.spec
        spec.publisher_salt = salt
        local recipe = pub:is_enabled() and (s or spec.viewmodel) and match(spec,player_local,active)
        if not recipe then
            pub.shot = nil
        elseif spec.viewmodel or not row.weapon or row.automatic then
            local d
            if client then
                d = viewer_sample(pub,player_local,active,recipe)
            else
                d = packet(spec,player_local,active,recipe)
            end
            local ctx = {player=player_local,weapon=active,decl=active,entry=recipe,recipe=recipe,
                state=d,packet=d,snapshot=s}
            for k,v in pairs(d or {}) do if ctx[k]==nil then ctx[k]=v end end
            if spec.viewmodel and player_local then
                ctx.shot_time = sample_shot(pub,player_local,active)
                spec.viewmodel(ctx)
            end
            if d and s and not spec.viewmodel_only and (not row.weapon or row.automatic) then
                row.weapon,row.automatic = d,spec.automatic or false
                row.cursor = spec.cursor~=nil
                local exclusive = spec.exclusive_cursor
                if type(exclusive)=="function" then exclusive=exclusive(ctx) end
                row.exclusive = row.cursor and not not exclusive
                local_cursor = row.cursor and {draw=spec.cursor,ctx=ctx}
            end
        end
    end
end
local function collect(salt,publish)
    local s = ui.hud_state()
    if not s then return end
    local cfg = s.active_hud
    local player_local = player and player.local_player and player.local_player()
    local t = themes[cfg.theme]
    if cfg.theme_salt~="" and cfg.theme_salt~=salt then t=nil end
    local row = {kit=true,vm=vm_tag,abilities={},equipments={}}
    if t then
        row.theme,row.tokens = true,t.tokens
        row.sight,row.weapon_slot = t.slots.crosshair~=nil,t.slots.weapon~=nil
    end
    local_cursor = nil
    collect_weapons(salt,s,row,player_local)
    local client = net and net.is_client and net.is_client()
    local alive = (player_local and (not player_local.alive or player_local:alive()))
        or (not player_local and s.vitals and s.vitals.alive~=false)
    if alive then
        for _,pub in ipairs(demon_publishers) do
            if pub:is_enabled() and not row.demon then
                local d
                if client and pub.spec.sync ~= false then
                    d = pub.remote_owner == player_local and pub.remote and copy(pub.remote,4) or nil
                else
                    d = demon_packet(pub.id,pub.spec,player_local)
                end
                if d then row.demon = d end
            end
        end
        for _,pub in ipairs(equip_publishers) do
            if pub:is_enabled() then
                local eq
                if client and pub.spec.sync ~= false then
                    eq = pub.remote_owner == player_local and pub.remote and copy(pub.remote,4) or nil
                else
                    eq = equip_packet(pub.id,pub.spec,player_local)
                end
                if eq then row.equipments[#row.equipments+1] = eq end
            end
        end
        for _,pub in ipairs(prompt_publishers) do
            if pub:is_enabled() and not row.prompt then
                local pr = prompt_packet(pub.id,pub.spec,player_local)
                if pr then row.prompt = pr end
            end
        end
    end
    for _,pub in ipairs(trans_publishers) do
        if pub:is_enabled() and not row.transmission then
            local tr = trans_packet(pub.id,pub.spec,player_local)
            if tr then row.transmission = tr end
        end
    end
    for id,provider in pairs(abilities) do
        local a = provider(player_local,s)
        if a then
            local value = copy(a,4)
            value.id,value.icon = id,material(a.icon)
            value.label,value.mode = value.label or id,value.mode or "charge"
            value.progress = clamp(value.progress)
            value.ready,value.active = not not value.ready,not not value.active
            row.abilities[#row.abilities+1] = value
        end
    end
    publish(row)
end
local owned = {}
local native_visor_owned = false
local native_demon_owned = false
local native_equip_owned = false
local native_prompt_owned = false
local function release_native_visor()
    if native_visor_owned then
        native_visor_owned = false
        if ui.set_native_weapon_hud then ui.set_native_weapon_hud(nil) end
    end
end
local function release_native_demon()
    if native_demon_owned then
        native_demon_owned = false
        if ui.set_native_demon_hud then ui.set_native_demon_hud(nil) end
    end
end
local function release_native_equipment()
    if native_equip_owned then
        native_equip_owned = false
        if ui.set_native_equipment_hud then ui.set_native_equipment_hud(nil) end
    end
end
local function release_native_prompt()
    if native_prompt_owned then
        native_prompt_owned = false
        if ui.set_native_prompt_hud then ui.set_native_prompt_hud(nil) end
    end
end
local function release_all_native()
    release_native_visor()
    release_native_demon()
    release_native_equipment()
    release_native_prompt()
end
local function drive_native_visor(s)
    if not ui.set_native_weapon_hud then return false end
    local w = s.weapon
    local mode, title = w.mode, w.title or ""
    local status = w.status_text
    if (not status or status == "") and w.reloading then status = "RELOADING"
    elseif (not status or status == "") and w.overheated then status = "OVERHEAT"
    elseif (not status or status == "") and w.aux and w.aux.label and w.aux.label ~= "" then
        status = w.aux.kind == "alt_pool" and (w.aux.label .. " " .. tostring(w.aux.count or 0)) or w.aux.label
    end
    local header = title
    if status and status ~= "" and mode ~= "none" then
        header = title ~= "" and (title .. "  [" .. status .. "]") or status
    end
    local primary, pct, uses = "", 0, true
    if mode == "magazine" then
        -- Keep the short ammo field numeric. Both copies of the title
        -- have room for the reserve even with a three-digit magazine.
        primary = tostring(w.clip or 0)
        header = "/ " .. (w.infinite and "INF" or tostring(w.reserve or 0)) .. "  " .. header
        local frac = w.reloading and w.reload_frac or ((w.clip or 0) / math.max(1, w.clip_size or 1))
        pct = math.floor(clamp(frac) * 100 + 0.5)
    elseif mode == "pool" then
        primary = w.infinite and "INF" or tostring(w.count or 0)
        local frac = w.infinite and 1 or ((w.count or 0) / math.max(1, w.max or 1))
        pct = math.floor(clamp(frac) * 100 + 0.5)
    elseif mode == "heat" then
        local cap = w.overheated and clamp(w.cooldown_frac) or clamp(1 - (w.heat or 0))
        pct = math.floor(cap * 100 + 0.5)
        primary = tostring(pct) .. "%"
    elseif mode == "charge" then
        local max_c = math.max(1, w.max_charges or 1)
        if (w.max_charges or 0) > 1 then
            primary = tostring(w.charges or 0) .. " / " .. tostring(w.max_charges)
        else
            primary = w.ready and "READY" or (tostring(math.floor(clamp(w.progress) * 100 + 0.5)) .. "%")
        end
        local frac = ((w.charges or 0) + (w.ready and max_c <= 1 and 1 or clamp(w.progress))) / max_c
        pct = math.floor(clamp(frac) * 100 + 0.5)
    else
        primary = status or ""
        pct = w.active and 100 or (primary ~= "" and 100 or 0)
        uses = primary ~= "" or w.active == true
    end
    local spec = {
        title = header,
        primary_text = primary,
        bar_pct = pct,
        uses_ammo = uses,
        low = not not w.low,
        empty = not w.reloading and not not (w.empty or w.overheated),
        infinite = not not (mode == "pool" and w.infinite),
    }
    if w.icon_path and w.icon_path ~= "" then spec.icon = native(w.icon_path) end
    local ok = ui.set_native_weapon_hud(spec) == true
    if ok then native_visor_owned = true end
    return ok
end
local function drive_native_demon(s)
    if not ui.set_native_demon_hud or not s.demon then return false end
    local d = s.demon
    local a1 = d.abilities and d.abilities[1]
    local header = d.title or ""
    local primary, pct, show_visor, low, empty = "", 100, false, false, false
    local icon_path = d.icon_path or ""
    if a1 then
        show_visor = true
        local alabel = a1.label or a1.id or ""
        if alabel ~= "" then
            header = header ~= "" and (header .. "  [" .. alabel .. "]") or alabel
        end
        local max_c = math.max(1, a1.max_charges or 1)
        if max_c > 1 then
            primary = tostring(a1.charges or 0) .. " / " .. tostring(max_c)
            local frac = ((a1.charges or 0) + ((a1.charges or 0) < max_c and clamp(a1.progress) or 0)) / max_c
            pct = math.floor(clamp(frac) * 100 + 0.5)
        else
            primary = a1.ready and "READY" or (tostring(math.floor(clamp(a1.progress) * 100 + 0.5)) .. "%")
            pct = math.floor(clamp(a1.ready and 1 or a1.progress) * 100 + 0.5)
        end
        empty = not a1.ready and (a1.charges or 0) <= 0
        low = not empty and max_c > 1 and (a1.charges or 0) <= 1
        if a1.icon_path and a1.icon_path ~= "" then icon_path = a1.icon_path end
    elseif d.status_text and d.status_text ~= "" then
        show_visor = true
        primary = tostring(d.status_text)
        pct = math.floor(clamp(d.meter == nil and 1 or d.meter) * 100 + 0.5)
        empty = primary == "OVERHEAT"
    end
    local spec = {
        title = header,
        primary_text = primary,
        health = tonumber(d.health) or 0,
        max_health = math.max(1, tonumber(d.health_max or d.max_health) or 100),
        armor = tonumber(d.armor) or 0,
        max_armor = tonumber(d.armor_max or d.max_armor) or 0,
        bar_pct = pct,
        show_visor = show_visor,
        low = low,
        empty = empty,
    }
    if type(d.timer_remaining) == "number" and type(d.timer_duration) == "number" and d.timer_duration > 0 then
        spec.timer_remaining = math.max(0, d.timer_remaining)
        spec.timer_duration = d.timer_duration
    end
    if type(d.meter) == "number" then spec.meter = clamp(d.meter) end
    if icon_path ~= "" then spec.icon = native(icon_path) end
    local ok = ui.set_native_demon_hud(spec) == true
    if ok then native_demon_owned = true end
    return ok
end
local function drive_native_equipment(s)
    if not ui.set_native_equipment_hud then return false end
    local eq = s.equipment
    if not eq and s.demon and s.demon.abilities and s.demon.abilities[2] then
        eq = s.demon.abilities[2]
    elseif not eq and not s.demon and #s.abilities > 0 then
        eq = s.abilities[1]
    end
    if not eq then return false end
    local ready = not not eq.ready
    local prog = ready and 1.0 or clamp(eq.progress)
    local spec = {
        label = tostring(eq.label or eq.id or ""),
        progress = prog,
        charges = math.max(0, math.floor(tonumber(eq.charges) or (ready and 1 or 0))),
        max_charges = math.max(1, math.floor(tonumber(eq.max_charges) or 1)),
        ready = ready,
    }
    local ip = eq.icon_path or ""
    if ip ~= "" then spec.icon = native(ip) end
    local ok = ui.set_native_equipment_hud(spec) == true
    if ok then native_equip_owned = true end
    return ok
end
local function drive_native_prompt(s)
    if not ui.set_native_prompt_hud or not s.interact_prompt then return false end
    local pr = s.interact_prompt
    local spec = {
        text = tostring(pr.text or ""),
        bind_text = tostring(pr.bind_text or "[USE]"),
    }
    if type(pr.progress) == "number" and pr.progress > 0 then
        spec.progress = clamp(pr.progress)
    end
    local ok = ui.set_native_prompt_hud(spec) == true
    if ok then native_prompt_owned = true end
    return ok
end
local function claim(wanted)
    for name in pairs(owned) do
        if not wanted[name] then M.unsuppress(owned,name); owned[name]=nil end
    end
    for name in pairs(wanted) do
        if not owned[name] and M.suppress(owned,name) then owned[name]=true end
    end
end
local function paint(h)
    local events = pending
    pending = {}
    local s = ui.hud_state()
    -- A missing native frame skips hud_collect. Mesh masks and other
    -- first-person effects still need their off edge on this frame.
    if not s and #publishers>0 then
        collect_weapons(h.salt,nil,{},player and player.local_player and player.local_player())
    end
    if not s or s.active_hud.theme=="hidden" then release_all_native(); claim({}); active_theme=nil; return end
    local cfg = s.active_hud
    local owner,custom = merge(s,h.layers)
    if not owner then release_all_native(); claim({}); return end
    local draw = (owner.vm~=nil and owner.vm==vm_tag) or (owner.vm==nil and owner.salt==h.salt)
    local t = draw and owner.theme and themes[cfg.theme]
    local slots = t and t.slots or {}
    local small = cfg.theme=="minimal"
    local tokens = owner.tokens or {}
    local c = M.canvas(h,t or fallback)
    c.tokens = tokens
    if t and t~=active_theme then
        t.state,t.time = {},s.time_ms
        if t.init then t.init(t.state) end
    end
    active_theme = t
    if t then
        if t.on_event then for _,ev in ipairs(events) do t.on_event(ev,s,t.state) end end
        if t.update then t.update(math.max(0,s.time_ms-t.time)/1000,s,t.state) end
        t.time = s.time_ms
    end
    local use_native_demon = draw and not t and not small and s.demon~=nil and drive_native_demon(s) or false
    if not use_native_demon then release_native_demon() end
    local use_native_visor = draw and not t and not small and not use_native_demon and s.weapon.is_custom and drive_native_visor(s) or false
    if not use_native_visor then release_native_visor() end
    local want_native_equip = s.equipment~=nil or (s.demon and s.demon.abilities and s.demon.abilities[2]~=nil) or (not s.demon and #s.abilities>0)
    local use_native_equip = draw and not t and not small and want_native_equip and drive_native_equipment(s) or false
    if not use_native_equip then release_native_equipment() end
    local use_native_prompt = draw and not t and not small and s.interact_prompt~=nil and drive_native_prompt(s) or false
    if not use_native_prompt then release_native_prompt() end
    local wheel = slots.weapon_wheel and s.weapon.wheel.open
    local cursor = custom and custom.cursor and (custom.exclusive or not owner.sight)
    local forced = cfg.crosshair~="default"
    local wanted = {}
    for name,group in pairs(masks) do
        if slots[name] then for _,k in ipairs(group) do wanted[k]=true end end
    end
    if draw and s.weapon.is_custom and not use_native_visor and not use_native_demon then wanted.weaponinfo=true end
    if wheel then wanted.weapon_sel=true end
    if not forced and (slots.crosshair or cursor and custom.salt==h.salt) then wanted.reticle=true end
    claim(wanted)
    local function overlay(layer)
        for _,item in ipairs(overlays) do
            if item.layer==layer then item.draw(c,s,tokens) end
        end
    end
    if t then overlay("world") end
    if small then
        if draw then minimal(c,s) end
    elseif draw then
        for _,name in ipairs(order) do
            if slots[name] then slots[name](c,s,t.state)
            elseif name=="weapon" and s.weapon.is_custom and not use_native_visor and not use_native_demon then praetor(M.canvas(h,fallback),s)
            elseif name=="abilities" and #s.abilities>0 and not use_native_equip and not use_native_demon then gadgets(M.canvas(h,fallback),s) end
        end
        if wheel then slots.weapon_wheel(c,s,t.state) end
    end
    if not forced then
        if cursor then
            if custom.salt==h.salt and local_cursor then local_cursor.draw(local_cursor.ctx,c,tokens) end
        elseif slots.crosshair then slots.crosshair(c,s,t.state) end
        if t then overlay("reticle") end
    end
    -- The stock reticle mask also owns hit_x. Forward only accepted local
    -- flashes, once per viewer even when the weapon owns the cursor.
    local hit = s.vitals and s.vitals.hit_confirm
    if draw and hit and hit.active and cfg.crosshair~="hidden" and (forced or cursor or slots.crosshair) then
        if slots.hit_confirm then return slots.hit_confirm(c,s,t.state) end
        local x,y = c.width/2,c.height/2
        local tint = (hit.critical or hit.headshot) and {1,.72,.18,hit.alpha or 1}
                     or {1,1,1,hit.alpha or 1}
        for dx=-1,1,2 do for dy=-1,1,2 do
            c:line(x+6*dx,y+6*dy,x+11*dx,y+11*dy,1.6,tint)
        end end
    end
end
local function install()
    if installed then return end
    installed = true
    on.hud_collect("sdk:collect",collect)
    on.hud_event("sdk:events",function(ev) pending[#pending+1]=ev end)
    on.hud_paint("sdk:theme",paint)
    on.map_end(function() release_all_native(); pending,owned,active_theme = {},{},nil end)
end
local function register(map,id,item)
    assert(type(id)=="string" and id~="" and not map[id],"Duplicate or missing HUD id")
    install()
    map[id] = item
    local function remove() if map[id]==item then map[id]=nil end end
    return {remove=remove,unregister=remove}
end
function M.register_theme(id,spec)
    assert(id~="default" and id~="hidden" and id~="minimal","Reserved HUD theme")
    return register(themes,id,{virtual_size=spec.virtual_size or fallback.virtual_size,
        safe_insets=spec.safe_insets,safe_frame_16_9=spec.safe_frame_16_9,tokens=spec.tokens,
        slots=spec.slots or {},init=spec.init,update=spec.update,on_event=spec.on_event})
end
function M.register_ability(id,provider)
    assert(type(provider)=="function","Expected ability provider")
    return register(abilities,id,provider)
end
function M.register_overlay(id,spec)
    assert((spec.layer=="world" or spec.layer=="reticle") and type(spec.draw)=="function","Invalid HUD overlay")
    for _,o in ipairs(overlays) do assert(o.id~=id,"Duplicate HUD overlay") end
    install()
    local item = {id=id,layer=spec.layer,draw=spec.draw}
    overlays[#overlays+1]=item
    local function remove()
        for i,v in ipairs(overlays) do if v==item then table.remove(overlays,i); return end end
    end
    return {remove=remove,unregister=remove}
end
function M.publish_weapon(weapons,spec)
    assert(type(spec.state)=="function","Expected weapon state provider")
    local key = spec.channel or alloc_key("hud"):gsub(":","_")
    assert(type(key)=="string" and #key>0 and #key<=14,"HUD channel needs 1 to 14 characters")
    install()
    local pub = {spec={},enabled=true}
    for k,v in pairs(spec) do pub.spec[k]=v end
    pub.spec.weapons, pub.spec.channel = weapons, key
    pub.spec.publisher_salt = ui.hud_material("_hud"):match("^mods/([^/]+)/")
    publishers[#publishers+1] = pub
    function pub:is_enabled() return self.enabled end
    function pub:set_enabled(value) self.enabled=not not value end
    local stop
    if spec.sync~=false and net and net.is_client then
        stop = replicate("sdk:"..key,pub.spec,pub,function(p,active,entry)
            return packet(spec,p,active,entry)
        end)
    end
    function pub:remove()
        for i,item in ipairs(publishers) do
            if item==self then
                table.remove(publishers,i)
                if stop then stop() end
                return
            end
        end
    end
    pub.unregister = pub.remove
    return pub
end
function M.publish_demon(id,spec)
    assert(type(id)=="string" and id~="","Expected demon publisher id")
    assert(type(spec)=="table" and type(spec.state)=="function","Expected demon state provider")
    for _,item in ipairs(demon_publishers) do assert(item.id~=id,"Duplicate demon publisher") end
    local key = spec.channel or hash_channel("hd",id)
    assert(type(key)=="string" and #key>0 and #key<=14,"HUD channel needs 1 to 14 characters")
    install()
    local pub = {id=id,spec={},enabled=true}
    for k,v in pairs(spec) do pub.spec[k]=v end
    pub.spec.channel = key
    demon_publishers[#demon_publishers+1] = pub
    function pub:is_enabled() return self.enabled end
    function pub:set_enabled(value) self.enabled = not not value end
    local stop
    if spec.sync~=false and net and net.is_client then
        stop = replicate_player_state("sdkd:"..key,pub.spec,pub,function(p)
            return demon_packet(id,pub.spec,p)
        end,function(old,cur)
            if old.id~=cur.id or old.health~=cur.health or old.armor~=cur.armor then return true end
            local oa,ca = old.abilities or {},cur.abilities or {}
            if #oa~=#ca then return true end
            for i=1,#ca do
                if not oa[i] or oa[i].ready~=ca[i].ready or oa[i].charges~=ca[i].charges or oa[i].active~=ca[i].active then
                    return true
                end
            end
            return false
        end)
    end
    function pub:remove()
        for i,item in ipairs(demon_publishers) do
            if item==self then
                table.remove(demon_publishers,i)
                if stop then stop() end
                return
            end
        end
    end
    pub.unregister = pub.remove
    return pub
end
function M.publish_equipment(id,spec)
    assert(type(id)=="string" and id~="","Expected equipment publisher id")
    assert(type(spec)=="table" and type(spec.state)=="function","Expected equipment state provider")
    for _,item in ipairs(equip_publishers) do assert(item.id~=id,"Duplicate equipment publisher") end
    local key = spec.channel or hash_channel("he",id)
    assert(type(key)=="string" and #key>0 and #key<=14,"HUD channel needs 1 to 14 characters")
    install()
    local pub = {id=id,spec={},enabled=true}
    for k,v in pairs(spec) do pub.spec[k]=v end
    pub.spec.channel = key
    equip_publishers[#equip_publishers+1] = pub
    function pub:is_enabled() return self.enabled end
    function pub:set_enabled(value) self.enabled = not not value end
    local stop
    if spec.sync~=false and net and net.is_client then
        stop = replicate_player_state("sdke:"..key,pub.spec,pub,function(p)
            return equip_packet(id,pub.spec,p)
        end,function(old,cur)
            return old.id~=cur.id or old.ready~=cur.ready or old.charges~=cur.charges or old.active~=cur.active
        end)
    end
    function pub:remove()
        for i,item in ipairs(equip_publishers) do
            if item==self then
                table.remove(equip_publishers,i)
                if stop then stop() end
                return
            end
        end
    end
    pub.unregister = pub.remove
    return pub
end
function M.publish_prompt(id,spec)
    assert(type(id)=="string" and id~="","Expected prompt publisher id")
    assert(type(spec)=="table" and type(spec.state)=="function","Expected prompt state provider")
    for _,item in ipairs(prompt_publishers) do assert(item.id~=id,"Duplicate prompt publisher") end
    install()
    local pub = {id=id,spec={},enabled=true}
    for k,v in pairs(spec) do pub.spec[k]=v end
    prompt_publishers[#prompt_publishers+1] = pub
    function pub:is_enabled() return self.enabled end
    function pub:set_enabled(value) self.enabled = not not value end
    function pub:remove()
        for i,item in ipairs(prompt_publishers) do
            if item==self then table.remove(prompt_publishers,i); return end
        end
    end
    pub.unregister = pub.remove
    return pub
end
function M.publish_transmission(id,spec)
    assert(type(id)=="string" and id~="","Expected transmission publisher id")
    assert(type(spec)=="table" and type(spec.state)=="function","Expected transmission state provider")
    for _,item in ipairs(trans_publishers) do assert(item.id~=id,"Duplicate transmission publisher") end
    install()
    local pub = {id=id,spec={},enabled=true}
    for k,v in pairs(spec) do pub.spec[k]=v end
    trans_publishers[#trans_publishers+1] = pub
    function pub:is_enabled() return self.enabled end
    function pub:set_enabled(value) self.enabled = not not value end
    function pub:remove()
        for i,item in ipairs(trans_publishers) do
            if item==self then table.remove(trans_publishers,i); return end
        end
    end
    pub.unregister = pub.remove
    return pub
end

return M
