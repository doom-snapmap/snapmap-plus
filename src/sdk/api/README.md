# The script API table

## Purpose

Every name a mod script can call is one row in a JSON file here. `tools/gen_script_api.js` turns the rows into the
C tables the runtime registers, the reference in `docs/engine-api.md`, the editor stubs in
`src/sdk/lua/types/snapmap-plus.d.lua` and `build/script_api.json`. Nothing registers a call by hand.

## Contents

- `schema.json`: the handle kinds, realms, teardown classes, hook compose modes and value types a row may name.
- `<module>.json`: the rows of one C file (`source`, under `src/backend/script/`). The generator writes that
  module's `script_api_<module>.gen.h`, which the C file includes above its register function.

## Working here

Add or change a row, write the C function it names, then run `node tools/gen_script_api.js` and commit the
generated files with the row. `--check` exits 1 when a generated file is stale; the backend build and the tests
run it. `--format` rewrites the JSON files in the canonical layout.

A row names a C function of its module, and a function a script calls is written `static int l_<name>(lua_State *L)`.
The generator reads the module's C file and refuses a row whose function the file does not define, and an `l_`
function no row names. (The compiler catches the first too. It cannot catch the second: MSVC reports an unused
static function in C++ only.) A function scripts never call keeps another prefix.

### A row

```json
{ "name": "set_water_level", "form": "method", "on": "player", "c": "l_set_water_level",
  "args": [{ "name": "level", "type": "number", "doc": "0 dry to 1 submerged" }],
  "returns": [{ "type": "boolean" }],
  "realm": "server", "teardown": "entity", "since": 1,
  "doc": "Sets how deep the player is in water; above 0.425 the player swims." }
```

| Field | Values | Meaning |
|---|---|---|
| `name` | text | The name a script writes. A `field` row's name is dotted: `audio.post_event`. |
| `form` | `global`, `method`, `field`, `hook` | A global function; a call on an entity handle; a function in a namespace table or on an object; an `on.<name>` registration. |
| `on` | a handle kind | Methods only: the kind of handle that has the call. `entity` means every handle. |
| `c` | a C function name | The module's static function. Hooks on the `engine` and `entity` buses have none. |
| `upvalue` | integer | Optional, on a global or a field: the function is registered as a closure over this number. |
| `args`, `returns` | lists of `{ name, type, optional, doc }` | For the reference and the stubs. The C function keeps its own checks. |
| `handler` | `{ args, returns }` | Hooks only: what the registered function receives and may return. |
| `bus` | `engine`, `entity`, `none` | Hooks only. `engine`: the keyed hook bus (`on.<name>(key, fn)`). `entity`: a handler per entityDef (`on.<name>(entitydef, fn)`). `none`: the row's own `c` registers it. |
| `compose` | `notify`, `filter`, `exclusive` | Hooks only: how several mods' handlers combine. |
| `realm` | `server`, `client`, `shared` | Where the call runs in co-op. |
| `client_callable` | boolean | Optional, on `realm: "server"` non-hook rows: `true` allows co-op clients to call a read-only query or client-safe dispatcher; omitted or `false` refuses on clients. |
| `teardown` | a teardown class | What the call can leave behind at map end. The leak gate picks its probes by this. |
| `since` | integer | The `api =` version that introduced the row. |
| `doc` | one sentence | What the call does, for the reference and the stub comment. |

A type is a name from `schema.json`, a handle kind, an object namespace of any module (`hud`, `cmd`, `decl`,
`node`, `timer`), an array of one (`entity[]`) or a union (`entity|nil`). An argument named `...` takes any number
of values.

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

### Handle kinds

Kinds form a chain rooted at `entity` (`schema.json`). A handle's kind is the most derived kind whose engine class
its entity descends from. A method exists on its kind and that kind's descendants, so two kinds may each have a
method of the same name. The generator refuses a method that is on a kind and on one of its ancestors, a second
row with the same `form`, `on` and `name`, an unknown kind, realm, teardown class, compose mode or type, and a row
without `doc`.

Calling a method on a handle of another kind raises one sentence:
`"gravity" is a player and projectile call; this is an idAI2`.
