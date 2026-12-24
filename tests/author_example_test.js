const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');

const guide = fs.readFileSync(path.join(__dirname, '../docs/authoring.md'), 'utf8').replace(/\r\n/g, '\n');
const section = guide.match(/^## A small mod from an empty folder\n([\s\S]*?)(?=^## )/m)[1];
const files = [...section.matchAll(/^\d+\. `([\w./-]+)`[^\n]*(?:\n(?!\d+\. |   ```)[^\n]*)*?\n   ```[^\n]*\n([\s\S]*?)^   ```/gm)];
const watcher = guide.match(/^### Watching a volume\n[\s\S]*?^```lua\n([\s\S]*?)^```/m)[1];
assert.deepEqual(files.map(file => file[1]), [
  'mod.json', 'entities/example_crate.decl', 'effects/crate_sparks.decl',
  'scripts/crate.lua',
]);

const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'smp-author-example-'));
try {
  const library = fs.readFileSync(path.join(__dirname, '../src/backend/modlibrary.c'), 'utf8');
  const example = library.match(/static const char prop\[\] =([\s\S]*?);\s*if \(!ms_example_file/)[1];
  const starter = [...example.matchAll(/^\s*(".*")$/gm)].map(m => JSON.parse(m[1])).join('').replace(/\r\n/g, '\n');
  assert.equal(starter, files[1][2].replace(/^   /gm, ''));
  for (const [,name,body] of files) {
    const dest = path.join(folder, name);
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.writeFileSync(dest, body.replace(/^   /gm, ''));
    if (name === 'entities/example_crate.decl') {
      execFileSync(path.join(__dirname, 'obj/modlook_mod_test.exe'), ['--author-example', folder, ...process.argv.slice(2)], { stdio: 'inherit' });
    }
  }
  execFileSync(path.join(__dirname, 'obj/modlook_mod_test.exe'), ['--author-example', folder, ...process.argv.slice(2)], { stdio: 'inherit' });

  // Compiling a script doesn't resolve globals inside its callbacks. Run the
  // guide's actual code with only the documented calls available to it.
  const lua = path.join(__dirname, 'obj/sdk_lua_host/lua54.exe');
  const crate = fs.readFileSync(path.join(folder, 'scripts/crate.lua'), 'utf8');
  execFileSync(lua, ['-e', `
    local damage, effect, glow
    local box = { glow = function(self, r, g, b, t) glow = r == 1 and g == 0.45 and b == 0.1 and t == 0.3 end }
    function owns(path) assert(path == "entities/example_crate") end
    on = { damage = function(def, fn) assert(def == "example_crate"); damage = fn end }
    render = { play_effect = function(name, e) effect = name == "crate_sparks" and e == box end }
    ${crate}
    assert(api == 1)
    damage(box, {})
    assert(effect and glow)
  `], { stdio: 'inherit' });
  execFileSync(lua, ['-e', `
    package.path = arg[1] .. "/?.lua;" .. arg[2] .. "/?.lua;" .. package.path
    physics = require("sdk_physics")
    local start, finish, client, queries, glows = nil, nil, true, 0, 0
    local hooks = {}
    net = { is_client = function() return client end }
    on = {
      map_start = function(fn) start = fn end, map_end = function(fn) finish = fn end,
      unhook = function(kind, key, event_key)
        if kind == "event" then kind, key = key, event_key end
        assert(hooks[kind] == key)
        hooks[kind] = nil
      end,
    }
    for _, kind in ipairs({"touch", "untouch", "entity_created", "entity_removed", "physics_update"}) do
      on[kind] = function(key, fn) assert(type(fn) == "function"); hooks[kind] = key end
    end
    function physics.overlap_box(center, half)
      queries = queries + 1
      assert(center.z - half.z == 0 and center.z + half.z == 64)
      return {
        { is_player = function() return false end },
        { is_player = function() return true end, glow = function() glows = glows + 1 end },
      }
    end
    ${watcher}
    assert(api == 1)
    start()
    finish()
    assert(queries == 0 and next(hooks) == nil)
    client = false
    start()
    assert(queries == 1 and glows == 1 and hooks.touch and hooks.untouch)
    finish()
    assert(next(hooks) == nil)
  `, path.join(__dirname, 'sdk'), path.join(__dirname, '../src/sdk/lua')], { stdio: 'inherit' });
  const guard = guide.match(/^### A scripted enemy\n[\s\S]*?^```lua\n([\s\S]*?)^```/m)[1];
  execFileSync(lua, ['-e', `
    package.path = arg[1] .. "/?.lua;" .. arg[2] .. "/?.lua;" .. package.path
    physics = require("sdk_physics")
    local hooks,frames = {},{}
    local function listen() end
    entity = {all = function() return {} end}
    on = {enemy = function() return on end, entity_created = listen, entity_removed = listen,
          wire = listen, signal = listen, frame_event = function(_,channel,f) frames[channel] = f end}
    for _,key in ipairs({"spawn","think","damage","pain","death","remove"}) do
      on[key] = function(def, f) assert(def == "guard"); hooks[key] = f end
    end
    local target = {alive = function() return true end, is_player = function() return true end}
    local e = {
      position = function() return physics.vec3(0,0,0) end, alive = target.alive,
      enemy = function() return target end, distance = function() return 100 end,
      relations = function() return {{entity=target,respect="peer",emotion="hate",awareness="confirmed"}} end,
      face_body = function(self,t) self.facing=t end,
    }
    ${guard}
    hooks.spawn(e)
    hooks.think(e,0.05)
    frames.guard(e,{"attack"})
    assert(api == 1 and e.facing == target and enemy.state(e).cues == 1)
    hooks.remove(e)
    assert(enemy.state(e) == nil)
  `, path.join(__dirname, 'sdk'), path.join(__dirname, '../src/sdk/lua')], { stdio: 'inherit' });
  console.log('Authoring examples passed (crate, volume, scripted enemy)');
} finally {
  fs.rmSync(folder, { recursive: true, force: true });
}
