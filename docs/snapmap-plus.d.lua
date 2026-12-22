---@meta enemy
---Types for require("world"). Native calls and hooks live in src/sdk/lua/types.
---@alias WorldPoint Vec3|number[]
---@class WorldPlacement
---@field index integer Zero-based placement slot.
---@field instance_id string
---@field generation integer
---@field name string Full module decl.
---@field origin Vec3
---@field rotation integer
---@field yaw number
---@field mirrored boolean
---@field basis Vec3[]
---@field local_min Vec3
---@field local_max Vec3
---@field bounds_min Vec3
---@field bounds_max Vec3

---@class WorldRoom: WorldPlacement
---@field state table
---@field client boolean
---@field locked boolean
---@field point fun(self:WorldRoom, p:WorldPoint):Vec3
---@field local_point fun(self:WorldRoom, p:WorldPoint):Vec3
---@field dir fun(self:WorldRoom, v:WorldPoint):Vec3
---@field angles fun(self:WorldRoom, a:Angles|number[]):Angles,boolean
---@field box fun(self:WorldRoom, lo:WorldPoint, hi:WorldPoint):Vec3,Vec3,Vec3,Vec3
---@field contains fun(self:WorldRoom, pos:WorldPoint, subbox?:table|string):boolean
---@field entities fun(self:WorldRoom, filter?:table|string):Entity[]|nil,string?
---@field entity fun(self:WorldRoom, key:integer|string):Entity|nil,string?
---@field lockdown fun(self:WorldRoom, locked:boolean, reason?:string):boolean

---@class WorldRoomSpec
---@field cells? table[]
---@field zones? table<string,table>
---@field interval? number
---@field on_ready? fun(room:WorldRoom)
---@field on_enter? fun(room:WorldRoom, actor:Entity)
---@field on_exit? fun(room:WorldRoom, actor:Entity, reason:string)
---@field on_first_enter? fun(room:WorldRoom, player:Player)
---@field on_empty? fun(room:WorldRoom)
---@field on_tick? fun(room:WorldRoom, dt:number)
---@field on_lockdown? fun(room:WorldRoom, locked:boolean, reason?:string)
---@field on_present? fun(room:WorldRoom, state:table)
---@field on_remove? fun(room:WorldRoom, reason:string)

---@class WorldRegistration
---@field rooms table<integer,WorldRoom> Keyed by placement index.
---@field remove fun(self:WorldRegistration)
---@field unregister fun(self:WorldRegistration)

---@class WorldFeature
---@field state fun(self:WorldFeature):table
---@field is_enabled fun(self:WorldFeature):boolean
---@field set_enabled fun(self:WorldFeature, enabled:boolean):boolean
---@field remove fun(self:WorldFeature)

---@class WorldMover: WorldFeature
---@field go fun(self:WorldMover, stop:integer):boolean,string?
---@field next fun(self:WorldMover):boolean
---@field current_stop fun(self:WorldMover):integer
---@field start fun(self:WorldMover):boolean
---@field stop fun(self:WorldMover):boolean
---@field reverse fun(self:WorldMover):boolean

---@class WorldDoor: WorldMover
---@field open fun(self:WorldDoor):boolean
---@field close fun(self:WorldDoor):boolean
---@field toggle fun(self:WorldDoor):boolean
---@field set_locked fun(self:WorldDoor, locked:boolean):boolean

---@class WorldInteractable: WorldFeature
---@field set_locked fun(self:WorldInteractable, locked:boolean):boolean

---@class World
---@field modules fun(decl_name?:string):WorldPlacement[]
---@field register_module fun(name:string, spec:WorldRoomSpec):WorldRegistration
---@field mover fun(room:WorldRoom|nil, spec:table):WorldMover|nil,string?
---@field door fun(room:WorldRoom|nil, spec:table):WorldDoor|nil,string?
---@field elevator fun(room:WorldRoom|nil, spec:table):WorldMover|nil,string?
---@field rotator fun(room:WorldRoom|nil, spec:table):WorldMover|nil,string?
---@field hazard_volume fun(room:WorldRoom|nil, spec:table):WorldFeature
---@field jump_pad fun(room:WorldRoom|nil, spec:table):WorldFeature
---@field teleporter fun(room:WorldRoom|nil, spec:table):WorldFeature
---@field interactable fun(room:WorldRoom|nil, spec:table):WorldInteractable
---@field ambience fun(room:WorldRoom|nil, spec:table):WorldFeature


---Enemy SDK. Native Entity and AI signatures live in src/sdk/lua/types.
---@class EnemyState
---@field target? Entity
---@field released? boolean
---@field claiming? boolean

---@class EnemySpec
---@field adapter? table
---@field phases? table[]
---@field archetype? table
---@field locomotion? table
---@field weapon? boolean|table
---@field frame_events? string[]
---@field native_search? boolean|fun(actor:AI, state:EnemyState):boolean
---@field manual_orders? boolean|"raw"
---@field helper? boolean
---@field client? table
---@field bind? fun(def:string)
---@field init? fun(actor:AI, state:EnemyState)
---@field spawn? fun(actor:AI, state:EnemyState)
---@field on_phase? fun(actor:AI, index:integer, state:EnemyState)
---@field think? fun(actor:AI, dt:number, state:EnemyState)
---@field combat_think? fun(actor:AI, dt:number, target:Entity, state:EnemyState)
---@field idle_think? fun(actor:AI, dt:number, state:EnemyState)
---@field leave_combat? fun(actor:AI, state:EnemyState)
---@field suspend? fun(actor:AI, reason:string, state:EnemyState)
---@field resume? fun(actor:AI, previous:string, state:EnemyState)
---@field damage? fun(actor:AI, hit:table, state:EnemyState)
---@field hit? fun(actor:AI, victim:Entity, hit:table, state:EnemyState)
---@field pain? fun(actor:AI, reaction:string, damage:number, attacker:Entity?, state:EnemyState)
---@field projectile? fun(actor:AI, shot:Entity, decl:string, origin:table, dir:table, state:EnemyState)
---@field frame? fun(actor:AI, channel:string, args:table, state:EnemyState)
---@field death? fun(actor:AI, hit:table?, state:EnemyState)
---@field remove? fun(actor:AI, state:EnemyState?)

---@class EnemyClass
---@field extend fun(self:EnemyClass, spec:EnemySpec):EnemyClass
---@field bind fun(self:EnemyClass, def:string):EnemyClass
---@field state fun(self:EnemyClass, actor:AI):EnemyState?

---@class Enemy
---@field class fun(spec?:EnemySpec):EnemyClass
---@field bind fun(def:string, spec?:EnemySpec):EnemySpec
---@field on_spawn fun(def:string, fn:fun(actor:AI, state:EnemyState))
---@field state fun(actor:AI):EnemyState?
---@field scale_damage fun(actor:AI, amount:number):number
---@field suspended fun(actor:AI):boolean|string|nil
---@field own fun(owner:Entity, helper:Entity):boolean
---@field disown fun(owner:Entity, helper:Entity):boolean
---@field helper_ids fun(actor:Entity):integer[]
---@field phase table
---@field FRAME_EVENTS string[]
local enemy = {}
return enemy
