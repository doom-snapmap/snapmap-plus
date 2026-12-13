# The script API table

## Purpose

Every name a mod script can call is one row in a JSON file here. `tools/gen_script_api.js` turns the rows into the
C tables the runtime registers, the reference (the index in `docs/engine-api.md` and one page per module,
`docs/api/<module>.md`), the editor stubs (one file per module, `src/sdk/lua/types/<module>.d.lua`) and
`build/script_api.json`. Nothing registers a call by hand.

## Contents

- `schema.json`: the api version the table describes, and the realms, teardown classes, hook compose modes and value
  types a row may name.
- `kinds/<module>.json`: the handle kinds a module declares (below).
- `<module>/`: one directory per module (`core`, `entity`, `anim`, `physics`, `render`, `audio`, `ui`, `player`,
  `weapon`, `ai`, `game`, `snapmap`, `net`). Each holds part files, `<part>.json`, and each part holds the rows of
  one C file:
  - A part's C is `src/backend/script/api/<module>/script_api_<module>_<part>.c`, or
    `script_api_<module>.c` for the part named after its module. The module's other C (engine layers, signatures,
    helpers) sits in the same directory.
  - A `core` part instead names, as `source`, the runtime or route file under `src/backend/script/` that implements
    it. Those files belong to the foundation, not to a domain.
  - A domain part that shares an implementation with another module can name that C file under
    `api/<module>/` as its `source`. Each part registers its own generated rows.
  - The generator writes the part's `script_api_<module>[_<part>].gen.h` beside its C, which includes it above its
    register function.

Beside this directory:

- `src/sdk/hooks/<module>.json`: the hook sites a module's hooks use (below).
- `src/sdk/ledger/<lane>.json`: the research ledger's projection for one census lane; `events.json`, the one
  event list's formats; `types.json`, every reflected type with its direct parent; `enums.json`, every engine enum
  with its members. They are written by the research repository's `tools.api_ledger project` and never edited
  here. The policy tables of the generic routes are generated from them (below).
- `src/sdk/ledger/open/<lane>.json`: a lane's ratchet (below).
- `src/sdk/sigs/<module>.json`: the engine signatures, which a row's `needs` and a site's `target` name
  (`tools/signatures/README.md`).

The backend build compiles every `.c` under `src/backend/script/api/`, and `tests/run-tests.ps1` runs every
`tests/script_api_<module>_<part>_test.c`, so adding a part or its test edits no list.

## Working here

Add or change a row, write the C function it names, then run `node tools/gen_script_api.js` and commit the
generated files with the row. `--check` exits 1 when a generated file is stale; the backend build and the tests
run it. `--format` rewrites the JSON files in the canonical layout.

A row names a C function of its part's C file, and a function a script calls is written
`static int l_<name>(lua_State *L)`. The generator reads that file and refuses a row whose function the file does
not define, and an `l_` function no row names. (The compiler catches the first too. It cannot catch the second:
MSVC reports an unused static function in C++ only.) A function scripts never call keeps another prefix.

A module test is a pure build (`SH_SCRIPT_PURE`) with a fake engine. It links the script runtime, the shared call
layer and every C file of its module. A line `// run-tests: <sources>` in the test adds more sources, relative to
`tests/`; `// run-tests-defs:` adds defines and `// run-tests-libs:` adds libraries.

The generated files are never merged by hand: `.gitattributes` marks them `merge=binary`, so a merge keeps one side,
and the merger runs the generator and commits what it writes.

### A row

```json
{ "name": "set_water_level", "form": "method", "on": "player", "c": "l_set_water_level",
  "args": [{ "name": "level", "type": "number", "doc": "0 dry to 1 submerged" }],
  "returns": [{ "type": "boolean" }],
  "realm": "server", "teardown": "entity", "covers": ["player.idPlayer.waterLevel"],
  "probe": { "fixture": "arena_player", "lua": "local p = first('player'); r = p:set_water_level(1)", "expect": "r == true" },
  "doc": "Sets how deep the player is in water; above 0.425 the player swims." }
```

| Field | Values | Meaning |
|---|---|---|
| `name` | text | The name a script writes. A `field` row's name is dotted: `audio.post_event`. |
| `form` | `global`, `method`, `field`, `hook` | A global function; a call on a handle; a function in a namespace table or on an object; an `on.<name>` registration. |
| `on` | a handle kind, or `*` | Methods only: the kind of handle that has the call, and every kind that descends from it. `*` is every root kind, entity or not, and so every handle (below). |
| `not_on` | list of root kinds | Optional, with `"on": "*"`: the root kinds, and so the kinds below them, that do not have the call. |
| `bus` | `engine`, `entity`, `none` | Hooks only. `engine`: the keyed hook bus (`on.<name>(key, fn)`). `entity`: a handler per entityDef (`on.<name>(entitydef, fn)`). `none`: the row's own `c` registers it. |
| `c` | a C function name | The module's static function. Hooks on the `engine` and `entity` buses have none, and neither does a bound row. |
| `binds` | `{ "event" \| "field" \| "cvar": "<key>" }` | Instead of `c`: the generator writes the function over one generic route (below). |
| `upvalue` | integer | Optional, on a global or a field with `c`: the function is registered as a closure over this number. |
| `args`, `returns` | lists of `{ name, type, optional, doc }` | For the reference and the stubs. The C function keeps its own checks. |
| `opts` | list of `{ name, type, doc }` | The keys of the row's options table, which is its last argument `{ "name": "opts", "type": "table", "optional": true }`. Not on hooks: every hook takes the same registration options. |
| `handler` | `{ args, returns }` | Hooks only: what the registered function receives and may return. |
| `compose` | `notify`, `filter`, `exclusive` | Hooks only: how several mods' handlers combine. |
| `site` | `"<module>:<site>"`, or a site | Hooks on the `engine` bus only: the hook site that delivers it (below). Its handler takes what the site gives. |
| `realm` | `server`, `client`, `shared` | Where the call runs in co-op. |
| `client_callable` | boolean | Optional, on `realm: "server"` non-hook rows: `true` allows co-op clients to call a read-only query or client-safe dispatcher; omitted or `false` refuses on clients. |
| `teardown` | a teardown class, or a list of them | What the call can leave behind at map end. A list never includes `none`. The leak gate is planned to pick its probes by these classes once the runtime's teardown journal and the derived gate land. |
| `write_only` | one sentence | Optional, on a `set_<noun>` row: why it has no `<noun>` getter. |
| `needs` | signature names | The signatures the row's function needs, entries of `src/sdk/sigs` that record an RVA in both executables (G9). The table holds them as `SH_SIG_<name>`; when one did not resolve in this build, only this row is unavailable. |
| `covers` | ledger ids | The research ledger rows this row reaches (`<lane>.<owner>.<item>`). Every row needs at least one. The ledger's `covered_by` is generated from these. |
| `probe` | a probe, or `"via <module or kind>:<name>"` | How the live probe runner proves the row (below). Every new row needs one. |
| `doc` | one sentence | What the call does, for the reference and the stub comment. |

A type is a name from `schema.json`, a handle kind, an object namespace of any module (`hud`, `cmd`, `decl`,
`node`, `timer`), an engine enum, an array of one (`entity[]`) or a union (`entity|nil`). An argument named `...`
takes any number of values. An engine enum is written `enum:<Name>`, its C++ name (`enum:idPlayer::flashlightMode_t`):
a script passes and gets its member names. It must be in `src/sdk/ledger/enums.json`, and a ledger row must route it
to the `enums` table; the stubs give it an alias of its member names, `idPlayer.flashlightMode_t`.

### Entry scripts

Each entry file starts with `api = 1`. The compiler and loader check the declaration. Each call has one name and one
signature at its location. Update callers, tests and probes together when changing a call.

### Bound rows

A row with `binds` has no C of its own. The generator writes a function that hands the row's binding
(`sh_api_binding` in `script_api_table.gen.h`) to `sh_script_bound_call`, the generic route:

- `{ "event": "<name>" }`: a method that sends the engine event to its handle. Its arguments are checked against the
  event's format and C++ types in `src/sdk/ledger/events.json`, one row argument per event argument (an entity
  argument takes a handle of the event's class or a kind descending from it; `f` a number; `i` an integer, number or
  enum name; `b` a boolean; `s` and `d` a string; `v` a vec3; `a` angles; `c` a color). An event with an animation
  (`4`) or damage-parameter (`7`) argument cannot be sent. The row returns a boolean when the event returns nothing,
  and else the event's value.
- `{ "field": "<class>.<path>" }`: a method that reads the reflected field (`<noun>()`, no argument) or writes it
  (`set_<noun>(value)`).
- `{ "cvar": "<name>" }`: a global or namespace function that reads or writes the cvar, the same way.

A bound row is its own permission: it was reviewed as a row. The generator refuses one whose item the ledger denies
(an event no script may send; a field or cvar that is not offered, or is read-only, for a setter).

### Probes

The live probe runner proves a row with its `probe`:

```json
"probe": { "fixture": "arena_ai", "key": "g_gravity",
           "lua": "r = console.set('g_gravity', 400); v = console.get('g_gravity')",
           "expect": "r == true and v == 400",
           "observe": { "read": "cvar_read", "params": { "names": ["$key"] }, "where": { "name": "$key" },
                        "field": "value", "op": "eq", "value": "400" },
           "provoke": { "step": "player_move", "params": { "to": "trigger" } },
           "frames": 0 }
```

- `fixture` names a probe map, `tests/fixtures/probe/<fixture>/` with its `fixture.json`. The generator refuses one
  that does not exist, is not a JSON object, has a `name` other than its directory, or has `needs` that is not a
  list of names. The fixture's other fields belong to the probe runner. The probe mod's prelude (`first(kind)`, `all(kind)`, the fixture's
  named entities) is described in `tests/fixtures/probe/README.md`.
- `lua` runs in an environment of its own, one per row: the globals it assigns are its locals, and `expect` is a Lua
  expression evaluated in that environment.
- `key` (optional) names the item the probe observes or provokes. In `observe.where`, `observe.params` and
  `provoke.params`, the string `"$key"` stands for it; the generator refuses `"$key"` in a probe without `key`.
- `observe` (optional) is an independent check through a daemon reader `read`, called with `params` (optional, an
  object, such as `cvar_read`'s names or `decl_resource`'s type and decl). `where` (optional) is an object of item
  fields and values that selects one item of the reader's list; `field` is a dotted path in that item; `op` is `eq`,
  `ne`, `lt`, `le`, `gt`, `ge`, `near`, `exists` or `gone`, against `value`.
- `provoke` (optional) is the physical cause a hook needs, a daemon step the runner drives inside the probe, with its
  `params`.
- `frames` (optional) waits before observing.
- `"via <module or kind>:<name>"` says another row's probe covers this one; that row must have a probe of its own.

## Handle kinds

`kinds/<module>.json` declares the kinds a module owns:

```json
{ "kinds": [
  { "name": "ai", "parent": "entity", "class": "idAI2", "label": "demon", "lua": "AI", "var": "ai",
    "doc": "A demon or any other AI actor." } ] }
```

A file is named after an existing module, and each kind is declared once, by the module that owns it. Entity kinds
form a chain rooted at `entity`; a kind with `"entity": false` (a handle on something that is not an entity, such as
the `ui` module's `movie` or `hud_element`) is a root of its own or descends from another non-entity kind, and the
two never mix. Its `class` is the engine class the handle points at. When `src/sdk/ledger/types.json` is present,
that class must be a reflected type, and the class of its parent kind one of its ancestors there (a parent with no
entry of its own ends the chain). A handle's kind is the most derived kind whose
engine class its entity descends from. A method exists on its kind and that kind's descendants, so two kinds may each
have a method of the same name. A kind exists only when it has a method row or a kind descends from it. The generated enum lists the entity kinds first, parents
before children and children in name order, then the other roots.

A method with `"on": "*"` is a method of every root kind, those with no `parent`, including a root a module adds
later; it is how a generic call such as `run_event` reaches entities and non-entity handles alike. `"not_on"` names
the root kinds it makes no sense on: each a root kind, none twice, and at least one root left. Only a whole root's
tree can be left out. The generator writes the row once per root it is on, so the C table, the index and the
runtime treat it as that many methods of one C function; the reference writes it once, as `handle:<name>(...)`,
with the kinds it is not on; the stubs declare the class `Handle` in `core.d.lua`, make every root kind's class
inherit it, and write the method on `Handle`, or, for a row with `not_on`, on each root kind's class it is on. A
method of the same name on a kind it reaches is refused as a method on a kind and its
ancestor is; a root in `not_on` may have its own. No kind may be named `handle`, nor have `lua` `Handle` or `var`
`handle`.

The generator refuses a method that is on a kind and on one of its ancestors, a second row with the same `form`,
`on` and `name`, an unknown kind, realm, teardown class, compose mode or type, and a row
without `doc`. Calling a method on a handle of another kind raises one sentence:
`"gravity" is a player and projectile call; this is an idAI2`.

A non-entity root may declare a `singleton` with `global`, `deref`, `root_class` and a dotted `path` (empty for the root).
Give the kind its accessor's `covers` and `probe`. The generator checks the global and reflected root, writes
`SH_API_SINGLETONS` and adds a zero-argument getter to the module's global namespace. Its name defaults to the
kind's name and can be set with `accessor`. Each access resolves the live object again.

### Namespaces

A module lists the tables its `field` rows fill under `namespaces`:

```json
{ "name": "hud", "global": false, "call": ".", "lua": "Hud",
  "doc": "The drawing surface on.hud_paint passes to its handler.",
  "fields": [{ "name": "width", "type": "number", "doc": "The view's width in pixels." }] }
```

`global` namespaces become global tables in every script. The others are objects a module hands to a script; the
module fills one with `sh_script_api_fill`. `call` is `.` or `:` and says how a script calls its functions.
`readonly` (one sentence) makes a global namespace refuse assignment with that sentence. `fields` lists the plain
values an object carries beside its functions.

## Hook sites

`src/sdk/hooks/<module>.json` holds `{ "sites": [ ... ] }`, the engine moments a module's hooks observe. A hook row
names one as `"site": "<module>:<site>"`, or declares one inline as its `site`.

```json
{ "site": "ai_think", "kind": "vslot", "class": "idAI2", "slot": 272, "subtree": false,
  "call": { "returns": "void", "params": ["idAI2*"] },
  "args": [{ "name": "self", "type": "ai", "from": 0 }],
  "bypass_audit": { "vk": [], "gl": [], "evidence": ".local/shared-ghidra/engine-api-complete/architecture/feasibility-receipts.json#xref-ai2-think" },
  "doc": "Every think of a demon." }
```

| Kind | Fields | The moment |
|---|---|---|
| `event` | `event` | The event bus delivers the engine event. `from` 0 is the receiver, 1 the event's first argument; values decode by the event's C++ types. |
| `vslot` | `class`, `slot`, `subtree`, `except_subtrees`, `call`, `bypass_audit` | Slot `slot` of every vtable of `class` (and of every class descending from it when `subtree`, except the subtrees `except_subtrees` names). `bypass_audit` lists, per renderer, each direct caller of the slot's implementation as `{ "caller": "0x...", "why": "..." }`, with the `evidence`; a slot with an unexplained direct caller is not a site. |
| `inline` | `target`, `call`, `stolen`, `fix`, `fix_at` | A detour at the entry of the function the signature `target` finds. |
| `callsite` | `target`, `call`, `stolen`, `fix`, `fix_at`, `phase` | A detour on the one call instruction the signature `target` finds (the signature is of the call itself); only that call reaches the hooks. `"phase": true` makes it a frame phase. |
| `signal` | | A SnapMap signal. |
| `phase` | `phase` | `map_start`, `map_end` or `tick`. |

`call` is the native function the patch takes over, `{ "returns": <C++ type>, "params": [<C++ type>, ...] }`, the
object first for a method; each handler value names in `from` the parameter it is read from. `args` are the values
every handler gets, and a hook row's `handler.args` must be exactly these. `needs` lists any other signature a site
uses. `target` and `needs` name entries of `src/sdk/sigs` with an RVA in both executables (G9); the site table holds
`target` as `SH_SIG_<name>`, `SH_SIG_NONE` for a site without one.

A `vslot` site over a subtree may leave subtrees below its class alone: `"except_subtrees": ["idPlayer", "idAI2"]`
names up to 64 C++ classes, each a strict descendant of `class`, none twice. Each is a class that overrides the slot
and is reached another way: its own site, a hand-written detour, or a body that does nothing. Without it, one damage
call could reach a hook twice through an override's call of its base. The generator refuses the key without
`"subtree": true`, and, when `src/sdk/ledger/types.json` is present, a class that is no strict descendant of `class`.
The site table holds the list as `except_subtrees`, a NULL-terminated array of class names (NULL when there is
none). On the running game the site runtime checks each class is in the RTTI below the site's class. It writes vtable
slots only, keeps each patched vtable's own original, and refuses a site that would patch a vtable slot another site
already holds, with `slot 130 of idFoo is already patched by another site; that subtree belongs in this site's
except_subtrees`. So a missing exception is a refused site, never a hook that fires twice.

An `inline` or `callsite` patch overwrites a window at the function's entry (for a callsite, the callee's entry):
`stolen` is its length, 14 to 48 bytes of whole instructions. `fix` names the one relative instruction inside the
window the trampoline relocates: `none` (the default), `rip_lea`, `rip_load`, `relative_call`, `relative_jcc` or
`rip_cmp32`, starting at byte `fix_at`. The site runtime (`script_hook_sites.c`) decodes the window again on the
running game and refuses the site, with one sentence, when it differs.

The generated `src/backend/script/script_api_sites.gen.c` holds the table `SH_API_SITES`, every site by
`"<module>:<site>"`; each hook's `sh_api_hook_info.site` names its own. The site runtime keeps every original
function the patches replace (per vtable, for a vslot), so the table holds none.

### Patched sites

For a `vslot`, `inline` or `callsite` site that a hook uses, the generator also writes, in that file:

- the **trampoline** the patch installs. It takes the native call's parameters, asks the site runtime for the
  original (for a vslot, the object's own class's), and calls only the original when no hook of the site has a
  handler, or when a callsite was reached from another call;
- the **pusher**, which gives the handlers the site's `args`, read from the parameters they name;
- one **result consumer** per hook that is not `notify`;
- the **lazy install**: `sh_api_sites_register()`, run once at install, gives each of the site's hooks a place
  function (`sh_script_set_hook_place`). The runtime asks it before each new registration of a handler: the first
  places the patch (`sh_hook_site_place`), and on a refused site the registration raises
  `"on.<hook>" is not available in this game build: <why>` and keeps nothing. The site runtime logs a refusal once.

The handlers of all the site's hooks run before the call, hook by hook in name order. How a handler's return is
applied depends on the hook's compose mode:

| Compose | The handler returns | Effect |
|---|---|---|
| `notify` | nothing | The call runs after every handler. |
| `filter` | `boolean`, `nil`, and optionally one of `number` or `integer` | `false` cancels: the call is skipped (one that returns a value returns 0) and no later handler runs. A number replaces the site value the return names in `"name"`, a scalar the call was passed, for the next handler and the call. `nil` or `true` leaves it. |
| `exclusive` | one answer type and `nil` | `nil` asks the next handler. If the call returns nothing, the answer is `boolean`: `true` replaces the call, `false` lets it run. If it returns a number, integer or boolean, the answer is what the call returns, and the call is skipped. |

A value is read from a parameter by its type:

- an entity kind, from a pointer;
- `vec3`, from a pointer to three floats;
- `number`, from any number;
- `integer` or `boolean`, from an integer or `bool`;
- `string`, from `const char *`.

Each may also be `|nil`. For other conversions, name a C function in the site's `push` or `result`. A push function takes
`(lua_State *, void *)` and returns the number of handler arguments it pushed. A result function takes
`(lua_State *, int first, int count, void *)` and returns the dispatch stop flag. The context is the generated
`site_<module>_<site>` frame in `script_api_table.gen.h`. The frame holds the native parameters, the return value for
a non-void call and `skip`. Set `skip` to suppress the original call.

A patched site can name one hook or an array of hook names in `feeds`. Each site must supply that hook's argument
names and types. The first registration installs all its sites. With `after_call: true` the original runs first
and the frame holds its result. Only notification hooks can run at this point.

`tests/script_api_table_test.js` compiles the generated trampolines with `cl /Zs` when the compiler is on `PATH`, which
`tests/run-tests.ps1` arranges. `tests/fixtures/sites/site_runtime_decls.h` holds the site-runtime prototypes they
call; `script_hook_sites.h` must agree with it.

## The ledger projection and the policy tables

`src/sdk/ledger/<lane>.json` is `{ lane, build, generated_by, rows }`; each row is `{ id, kind, owner, name,
disposition, route, reason, set: { selector, count, members } }`, with each set member written as its policy key
(`<class>.<field>`, `<decl type>.<field>`, or the plain name; a bare class name is every field that class declares).
The generator checks each projection: ids of its lane, kinds and dispositions, a reason on every exclusion (G4), a
set count equal to its members and no member twice (G5).

The generic routes act only on what these tables allow. A `generic` row gives its items the `route.policy` of its
`route.table`; an `exclude` row gives its items a denying entry that carries its reason; a `wrap` or `wrapped` row is
reached through its own API row and gives none. One item has one policy: two rows that give one key different
policies are refused. A field entry that says what its class's entry says is left out, so a lookup falls back to the
class.

| Table | Key | Policy | Generated as |
|---|---|---|---|
| `events` | event name | `{ call: run\|queue\|both\|none, observe, cancel, realm, teardown }` | `SH_API_EVENT_POLICY` |
| `fields` | `<class>.<field>`, or `<class>` | `{ access: none\|read\|write\|write_restore, range?, realm }` | `SH_API_FIELD_POLICY` |
| `decl_fields` | `<decl type>.<field>` | as `fields` | `SH_API_DECL_FIELD_POLICY` |
| `cvars` | cvar name | `{ access: none\|read\|write_restore, realm }` | `SH_API_CVAR_POLICY` |
| `commands` | command name | `{ run }` | `SH_API_COMMAND_POLICY` |
| `decl_types` | decl type | `{ read, edit, create }` | `SH_API_DECL_POLICY` |
| `enums` | enum name | `{}` | `SH_API_ENUMS` |
| `nodes` | SnapMap node class | as `events` | `SH_API_NODE_POLICY` |
| `signals` | SnapMap signal | as `events` | `SH_API_SIGNAL_POLICY` |

Each table is sorted by its key in byte order for a binary search, and ends with an entry whose key is `NULL`. An
event, node, signal, cvar, command or decl type with no entry is refused; a field with neither an entry nor an entry
for its class is read under the defaults and never written. Nodes and signals use the event policy format.
`on.signal` refuses a signal with no entry or with `observe: false`, and `e:signal` one with no entry or with
`call: "none"`, as `run_event` refuses an event; a node's inputs and outputs are checked the same way. Every key a
table defines is required except a field's `range`; a projected policy without its `realm` (or, for events, nodes
and signals, its `teardown`) is refused. Event, cvar, command and decl type keys are spelled as the engine
registers them. A field key is written in its canonical form, `<class>[.<path>]` or `<decl type>[.<path>]`, dotted
and without element brackets: the generator writes `idAI2.aiConstants.animation.animWebs[1].name.str` as
`idAI2.aiConstants.animation.animWebs.name.str`, which is the key the route looks up once it strips a script's
indices. Keys that become one must give one policy, or the generator refuses them.

`src/sdk/ledger/events.json` is `{ build, generated_by, events: [{ name, format, cpp_types, returns }] }`, the
build's event definitions, which bound rows and event sites are checked against. `types.json` is `{ build,
generated_by, types: [{ name, parent }] }`, every reflected type with its direct parent (`null` for a root), which
the kinds are checked against. `enums.json` is `{ build, generated_by, enums: [{ name, members }] }`, every engine
enum with its member names in value order (two names of one value are both listed), which `enum:` types are checked
against.

`src/sdk/ledger/open/<lane>.json` is `{ lane, open: [ids] }` in byte order, the lane's ratchet: the ids the lane
leaves open. Those are its `wrap` rows that no API row covers, and its `generic` rows whose mechanism does not exist
yet (`route.exists: false`) or that name no policy table. A lane's ratchet is seeded once, by `--ratchet`, from a
projection of the reconciled census. A seeded lane keeps its file, with an empty list once nothing is open.
`open/conventions.json` records inherited G6, G7 and G8 exceptions individually by part, call and rule. Adding a
different violation to a listed call still fails. Resolve the underlying issue and run `--ratchet` to drop the entry.

## The gates

`node tools/gen_script_api.js` (and `--check`, which the build and the tests run) refuses a table that fails one:

| Gate | Refuses |
|---|---|
| G1 | A row without `covers`, or a row that covers an id its lane's projection lacks. |
| G2 | A seeded lane that leaves an id open that its ratchet does not list, a ratchet that lists an id no longer open, and a ratchet of a lane with no projection. |
| G3 | The same, for a `generic` row whose mechanism does not exist or that names no table: it is open until it reaches a table. |
| G4 | An excluded ledger row without a reason. |
| G5 | A ledger set whose `count` is not its members' count, or that names a member twice. |
| G6 | A row outside the module of the lane its first `covers` id names (core may reach any lane), and a global outside core. |
| G7 | One C function under two names, a `get_` name, a `set_<noun>` without a `<noun>`, `is_<noun>` or `has_<noun>` getter in its place (or on an ancestor kind) unless `write_only` says why, more than two optional positional arguments, a call that changes the game (a teardown class other than `none`) whose first return is not a boolean or a handle (core's pass-through calls may return `any`), a `doc` of more than one sentence, a `filter` hook not named `before_<event>`, and a `notify` hook that is. |
| G8 | A row without `probe`, a probe on a missing fixture, and a hand-written (`c`) row that its part's test, `tests/script_api_<module>_<part>_test.c` (`script_api_<module>_test.c` for the part named after its module), never names by its C function or its call. |
| G9 | A `needs` or site `target` that is not an entry of `src/sdk/sigs` with an RVA in both executables. |

- `--ratchet` seeds each projected lane and removes resolved items. It refuses any additions to an existing list.
  `--check --against <ref>` also rejects an edit that puts a new item into an already seeded list by hand.
- `--coverage` prints, per lane, the items it wraps (an API row covers them), reaches through a generic route,
  leaves open and excludes (a set counts its members), and the module's hand-written and bound rows.
