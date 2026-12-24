// script_api_table_test.js -- the script API table (src/sdk/api/<module>/<part>.json) and tools/gen_script_api.js. The
// generated C tables, reference and stubs are checked in, so a row that is not regenerated fails here; and the
// generator refuses each table it must never accept, shown on a small tree of its own.
const { test } = require('node:test');
const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const root = path.resolve(__dirname, '..');
const genPath = path.join(root, 'tools', 'gen_script_api.js');
const gen = require(genPath);
// The checked-in tree is read-only across these assertions. Synthetic
// trees and CLI checks still reload their fixtures after every mutation.
const product = gen.outputs(root);
const run = (args) => spawnSync(process.execPath, [genPath, ...args], { encoding: 'utf8' });

const row = (over) => Object.assign({
  name: 'thing', form: 'global', c: 'l_thing', args: [], returns: [],
  realm: 'server', teardown: 'none', doc: 'Does a thing.',
}, over);
const ON = { name: 'on', global: true, call: '.', lua: 'On', doc: 'Registers handlers.' };

// The real handle kinds, by name.
const KINDS = new Map();
for (const f of fs.readdirSync(path.join(root, 'src', 'sdk', 'api', 'kinds')))
  for (const k of JSON.parse(fs.readFileSync(path.join(root, 'src', 'sdk', 'api', 'kinds', f), 'utf8')).kinds) KINDS.set(k.name, k);

// The signature table every test tree has (src/sdk/sigs/core.json): the names its rows need and its sites patch.
const sig = (name, i, over) => Object.assign({ name, pattern: '48 89 5C 24', rva_vk: `0x${(0x1000 + i * 16).toString(16).toUpperCase()}`,
  rva_gl: `0x${(0x9000 + i * 16).toString(16).toUpperCase()}` }, over);
const SIGS = ['AICount', 'AIDamage', 'AIThink', 'PlayerJump', 'PlayerLand', 'ThinkCall'].map((n, i) => sig(n, i));

// A tree the generator can read: the real schema, the given modules (one part each, named after the module), a C file
// per part that defines the listed functions, and a reference page with the two markers. A core part names its C file
// directly under src/backend/script; any other part's C is src/backend/script/api/<module>/script_api_<module>.c.
// The first module declares the real kinds its methods name (and their ancestors), unless opts.kinds gives the kinds
// files; opts.hooks, opts.ledger ({ lane: projection }), opts.events, opts.open, opts.fixtures, opts.sigs (else SIGS)
// and opts.files ({ path: text }) write the rest.
function tree(modules, opts = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'api-table-'));
  const api = path.join(dir, 'src', 'sdk', 'api');
  const script = path.join(dir, 'src', 'backend', 'script');
  fs.mkdirSync(api, { recursive: true });
  fs.mkdirSync(script, { recursive: true });
  fs.mkdirSync(path.join(dir, 'docs'), { recursive: true });
  fs.copyFileSync(path.join(root, 'src', 'sdk', 'api', 'schema.json'), path.join(api, 'schema.json'));
  const write = (rel, doc) => {
    fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
    fs.writeFileSync(path.join(dir, rel), JSON.stringify(doc, null, 1));
  };
  // Give small synthetic tables real coverage and proof data unless a case explicitly supplies its own.
  const defaults = { fixture: 'empty', lua: 'r = true', expect: 'r' };
  write('tests/fixtures/probe/empty/fixture.json', { name: 'empty' });
  const fallback = 'core.test.thing';
  if (!opts.ledger?.core) write('src/sdk/ledger/core.json', {
    lane: 'core', build: '13954591', generated_by: 'test', rows: [{ id: fallback, kind: 'system', name: 'thing', disposition: 'wrapped' }],
  });
  for (const m of modules) {
    const f = `tests/script_api_${m.module}_test.c`;
    if (!opts.ledger?.[m.module] && m.module !== 'core')
      write(`src/sdk/ledger/${m.module}.json`, { lane: m.module, build: '13954591', generated_by: 'test',
        rows: [{ id: `${m.module}.test.thing`, kind: 'system', name: 'thing', disposition: 'wrapped' }] });
    if (!opts.files || (Object.keys(opts.files).length && !opts.files[f])) {
      fs.mkdirSync(path.join(dir, 'tests'), { recursive: true });
      fs.writeFileSync(path.join(dir, f), m.api.map((r) => r.c).join(' '));
    }
  }
  let kinds = opts.kinds;
  if (!kinds) {
    const used = new Set(['entity']);
    for (const m of modules) for (const r of m.api) for (let k = KINDS.get(r.on); k; k = KINDS.get(k.parent)) used.add(k.name);
    kinds = { [modules[0].module]: { kinds: [...KINDS.values()].filter((k) => used.has(k.name)) } };
  }
  for (const [file, doc] of Object.entries(kinds)) write(`src/sdk/api/kinds/${file}.json`, doc);
  for (const [file, doc] of Object.entries(opts.hooks || {})) write(`src/sdk/hooks/${file}.json`, doc);
  for (const [lane, doc] of Object.entries(opts.ledger || {})) write(`src/sdk/ledger/${lane}.json`, Object.assign({ lane, build: '13954591', generated_by: 'test' }, doc));
  if (opts.events) write('src/sdk/ledger/events.json', { build: '13954591', generated_by: 'test', events: opts.events });
  for (const [lane, doc] of Object.entries(opts.open || {})) write(`src/sdk/ledger/open/${lane}.json`, doc);
  for (const name of opts.fixtures || []) write(`tests/fixtures/probe/${name}/fixture.json`, { name, needs: [], notes: '' });
  write('src/sdk/sigs/core.json', { doc: ['The signatures the tests name.'], signatures: opts.sigs || SIGS });
  for (const m of modules) {
    const functions = m.functions || [...new Set(m.api.filter((r) => r.c).map((r) => r.c))];
    const core = m.module === 'core';
    fs.mkdirSync(path.join(api, m.module), { recursive: true });
    fs.writeFileSync(path.join(api, m.module, `${m.module}.json`), JSON.stringify(Object.assign(core ? { source: `${m.module}.c` } : {},
      { doc: 'A module.', namespaces: m.namespaces || [], api: m.api.map((r) => ({ covers: [`${m.module}.test.thing`], probe: defaults, ...r })) })));
    const cdir = core ? script : path.join(script, 'api', m.module);
    fs.mkdirSync(cdir, { recursive: true });
    fs.writeFileSync(path.join(cdir, core ? `${m.module}.c` : `script_api_${m.module}.c`),
      functions.map((f) => `static int ${f}(lua_State *L)\n{\n    return 0;\n}\n`).join('\n') +
      `\n#include "script_api_${m.module}.gen.h"\n` +
      (m.unregistered ? '' : `\nvoid ${m.module}_register(void)\n{\n    sh_script_api_add_rows(k_api_${m.module}, K_API_${m.module.toUpperCase()}_COUNT);\n}\n`));
  }
  fs.writeFileSync(path.join(dir, 'docs', 'engine-api.md'),
    'Before.\n\n<!-- api-reference:begin (generated by tools/gen_script_api.js; edit src/sdk/api/*.json) -->\n<!-- api-reference:end -->\n\nAfter.\n');
  for (const [rel, text] of Object.entries(opts.files || {})) { fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true }); fs.writeFileSync(path.join(dir, rel), text); }
  // Unless the test gives the ratchets, the tree's are what its lanes leave open (gen_script_api.js --ratchet); a tree
  // the generator refuses keeps none, and the test sees the refusal.
  if (opts.ledger && !opts.open) { try { gen.writeRatchets(dir, gen.load(dir, { ratchet: true })); } catch (e) { if (!(e instanceof gen.ApiError)) throw e; } }
  return dir;
}
const refuses = (modules, pattern, opts) => {
  const dir = tree(modules, opts);
  try {
    assert.throws(() => gen.load(dir), (e) => {
      if (e instanceof gen.ApiError && pattern.test(e.message)) return true;
      throw new Error(`expected ${pattern}, got: ${e.message}`);
    });
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
};
// The generator's outputs for a tree, and the tree removed.
const built = (modules, opts) => {
  const dir = tree(modules, opts);
  try { return gen.outputs(dir); } finally { fs.rmSync(dir, { recursive: true, force: true }); }
};
const genFile = (out, name) => out.files.get(path.join('src', 'backend', 'script', name));
const base = (api, extra) => [Object.assign({ module: 'core', namespaces: [ON], api }, extra || {})];

test('the checked-in generated files are what the table gives (gen_script_api.js --check)', () => {
  const r = run(['--check']);
  assert.strictEqual(r.status, 0, r.stderr || r.stdout);
});

test('every row records a realm and a teardown class, and every hook how it composes', () => {
  const t = product.t;
  const realms = t.schema.realms.map((x) => x.name), teardown = t.schema.teardown.map((x) => x.name);
  assert.deepStrictEqual(teardown, ['none', 'entity', 'cvar', 'decl', 'audio', 'hud', 'camera', 'time', 'hooks', 'environment', 'net', 'command']);
  for (const r of t.rows) {
    assert.ok(realms.includes(r.realm), `${r.name}: realm`);
    assert.ok(r.teardowns.length && r.teardowns.every((x) => teardown.includes(x)), `${r.name}: teardown`);
    if (r.form === 'hook') assert.ok(['notify', 'filter', 'exclusive'].includes(r.compose), `${r.name}: compose`);
  }
});

test('enemy policy, identity and placement snapshots are read-only and nil when gone', () => {
  const rows = product.t.rows;
  for (const [on, leaf, results] of [
    ['ai', 'combat_mods', ['number|nil', 'number|nil', 'boolean|nil']],
    ['ai', 'stagger_policy', ['number|nil', 'boolean|nil']],
    ['entity', 'spawn_id', ['integer|nil', 'boolean|nil']],
    ['entity', 'sh_props', ['table|nil']],
  ]) {
    const row = rows.find(r => r.on === on && r.leaf === leaf);
    assert.deepStrictEqual(row.teardowns, ['none']);
    assert.deepStrictEqual(row.returns.map(r => r.type), results);
    assert.strictEqual(row.args.length, 0);
  }
});

test('net probes retain their session observations and both camera actions keep cross-module coverage', () => {
  const rows = product.t.rows.filter((r) => r.module === 'net');
  for (const r of rows) {
    assert.match(r.covers[0], /^net\./, r.name);
    if (typeof r.probe === 'string') continue; // The generator resolves and checks "via" targets.
    assert.ok(r.probe.frames >= 2, r.name);
    assert.strictEqual(r.probe.observe.read, 'net_session', r.name);
  }
  for (const op of ['activate', 'deactivate']) {
    const r = rows.find((x) => x.name === 'net.' + op + '_camera');
    assert.ok(r.covers.includes('game.Snapmap+.CameraControl'));
    assert.ok(r.covers.includes('render.message.idClientGameMsg_' + (op === 'activate' ? 'Activate' : 'Deactivate') + 'SnapCamera'));
  }
  assert.strictEqual(rows.find((r) => r.name === 'before_chat').compose, 'filter');
  assert.ok(rows.find((r) => r.name === 'player_join').covers.includes('net.system.late_join_state'));
});

test('gravity is a player call and a projectile call, each with its own function', () => {
  const t = product.t;
  const rows = t.rows.filter((r) => r.form === 'method' && r.name === 'gravity');
  assert.deepStrictEqual(rows.map((r) => r.on).sort(), ['player', 'projectile']);
  assert.notStrictEqual(rows[0].c + rows[0].module, rows[1].c + rows[1].module);
});

test('a second row with the same form, kind and name is refused', () => {
  refuses(base([row({}), row({ c: 'l_other' })]), /global "thing".*already declared/);
  refuses(base([row({ form: 'method', on: 'player' }), row({ form: 'method', on: 'player', c: 'l_other' })]), /already declared/);
  refuses([...base([row({})]), { module: 'more', api: [row({ c: 'l_more' })] }], /already declared in core\/core\.json/);
});

test('the same method on two unrelated kinds is accepted and generated for both', () => {
  const dir = tree(base([row({ name: 'gravity', form: 'method', on: 'player', c: 'l_player_gravity' }),
    row({ name: 'gravity', form: 'method', on: 'projectile', c: 'l_projectile_gravity' })]));
  try {
    const h = gen.outputs(dir).files.get(path.join('src', 'backend', 'script', 'script_api_core.gen.h'));
    assert.match(h, /"gravity", l_player_gravity, SH_SCRIPT_API_METHOD, SH_API_KIND_PLAYER,/);
    assert.match(h, /"gravity", l_projectile_gravity, SH_SCRIPT_API_METHOD, SH_API_KIND_PROJECTILE,/);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('a method on a kind and on its ancestor is refused', () => {
  refuses(base([row({ form: 'method', on: 'entity' }), row({ form: 'method', on: 'ai', c: 'l_other' })]),
    /method "thing".*on "ai" and on its ancestor "entity"/);
});

test('an unknown kind, realm, teardown class, compose mode or type is refused', () => {
  refuses(base([row({ form: 'method', on: 'vehicle' })]), /unknown handle kind "vehicle"/);
  refuses(base([row({ realm: 'everywhere' })]), /"realm" is one of/);
  refuses(base([row({ teardown: 'memory' })]), /"teardown" is one of/);
  refuses(base([row({ args: [{ name: 'x', type: 'quaternion' }] })]), /unknown type "quaternion"/);
  refuses(base([row({ form: 'hook', bus: 'engine', c: undefined, compose: 'vote', handler: { args: [], returns: [] } })]),
    /"compose" is one of/);
});

test('a row without a doc sentence is refused', () => {
  refuses(base([row({ doc: '' })]), /needs "doc"/);
  refuses(base([row({ doc: 'TODO' })]), /needs "doc"/);
});

test('a row whose C function the module does not define is refused', () => {
  refuses(base([row({})], { functions: ['l_else'] }), /names the C function "l_thing"|defines the script call "l_else"/);
  refuses(base([row({})], { functions: [] }), /names the C function "l_thing", which core\.c does not define/);
});

test('a script call the module defines and no row names is refused', () => {
  refuses(base([row({})], { functions: ['l_thing', 'l_forgotten'] }), /defines the script call "l_forgotten", which no row/);
});

test('a module that never adds its rows is refused', () => {
  refuses(base([row({})], { unregistered: true }), /never adds its rows/);
});

test('--check exits 1 on a stale generated file and 0 once it is regenerated', () => {
  const dir = tree(base([row({})]));
  try {
    assert.strictEqual(run(['--root', dir, '--check']).status, 1);
    assert.strictEqual(run(['--root', dir]).status, 0);
    assert.strictEqual(run(['--root', dir, '--check']).status, 0);
    const api = path.join(dir, 'src', 'sdk', 'api', 'core', 'core.json');
    fs.writeFileSync(api, fs.readFileSync(api, 'utf8').replace('Does a thing.', 'Does another thing.'));
    const stale = run(['--root', dir, '--check']);
    assert.strictEqual(stale.status, 1);
    assert.match(stale.stderr, /docs[\\/]api[\\/]core\.md/);
    assert.match(stale.stderr, /types[\\/]core\.d\.lua/);
    // a page or stub file no module backs is reported, and so is the stubs file of the single-file layout
    fs.writeFileSync(path.join(dir, 'docs', 'api', 'gone.md'), '# The gone module\n');
    fs.writeFileSync(path.join(dir, 'src', 'sdk', 'lua', 'types', 'snapmap-plus.d.lua'), '---@meta snapmap-plus\n');
    run(['--root', dir]);
    const left = run(['--root', dir, '--check']);
    assert.strictEqual(left.status, 1);
    assert.match(left.stderr, /docs[\\/]api[\\/]gone\.md \(no source row file\)/);
    assert.match(left.stderr, /snapmap-plus\.d\.lua \(no source row file\)/);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

// One module's page and stubs, from a tree's outputs.
const page = (out, mod) => out.files.get(path.join('docs', 'api', `${mod || 'core'}.md`));
const stubsOf = (out, mod) => out.files.get(path.join('src', 'sdk', 'lua', 'types', `${mod || 'core'}.d.lua`));

test('the reference and the stubs carry every row, each on its module\'s page and in its module\'s stubs', () => {
  const out = product, { t, merged } = out;
  const table = JSON.parse(merged);
  assert.match(stubsOf(out, 'core'), /function on\.event\(name, key, fn, opts\) end/);
  assert.match(stubsOf(out, 'core'), /function on\.before_event\(name, key, fn, opts\) end/);
  assert.strictEqual(table.api.find((r) => r.name === 'event' && r.form === 'hook').signature, 'on.event(name, key, fn [, opts])');
  assert.strictEqual(table.api.length, t.rows.filter((r) => !r.every || !r.every.n).length);
  const modules = [...new Set(t.modules.map((m) => m.module))].sort();
  const index = out.files.get(path.join('docs', 'engine-api.md'));
  for (const mod of modules) {
    assert.ok(index.includes(`| [\`${mod}\`](api/${mod}.md) |`), `the index lacks ${mod}`);
    assert.match(stubsOf(out, mod), new RegExp(`^---@meta snapmap-plus\\.${mod}\\n`));
  }
  for (const r of table.api) {
    assert.ok(page(out, r.module).includes('`' + r.signature.replace(/\|/g, '\\|') + '`'), `docs/api/${r.module}.md lacks ${r.signature}`);
    const leaf = r.name.split('.').pop();
    assert.match(stubsOf(out, r.module), new RegExp(`function [\\w.:]*\\b${leaf}\\(`), `${r.module}.d.lua lacks ${r.name}`);
  }
  // core holds the value types every module's stubs name; a kind is declared once, by its module
  assert.match(stubsOf(out, 'core'), /---@class Vec3\b|---@alias Vec3\b/);
  for (const k of t.kinds) {
    const decl = new RegExp(`^---@class ${k.lua}( : \\w+)?$`, 'm');
    assert.match(stubsOf(out, k.module), decl, `${k.module}.d.lua does not declare ${k.lua}`);
    for (const mod of modules.filter((x) => x !== k.module)) assert.doesNotMatch(stubsOf(out, mod), new RegExp(`^---@class ${k.lua} : `, 'm'));
  }
});

test('client_callable is visible on the flagged server calls in the guide and LuaLS', () => {
  const out = product;
  const rows = JSON.parse(out.merged).api;
  const index = out.files.get(path.join('docs', 'engine-api.md'));
  assert.match(index, /`server` call marked `client_callable`/);
  for (const mod of new Set(rows.map(r => r.module))) {
    const flags = rows.filter(r => r.module === mod && r.client_callable);
    const doc = page(out, mod);
    assert.equal(doc.split('(`client_callable`)').length - 1, flags.length, mod);
    const stubs = stubsOf(out, mod).split('\n\n').filter(chunk => chunk.includes('(client_callable)'));
    assert.equal(stubs.length, flags.length, mod);
    const summary = index.split('\n').find(line => line.includes('](api/' + mod + '.md)'));
    assert.ok(summary && summary.endsWith('| ' + flags.length + ' |'), mod);
    for (const flag of flags) {
      const spelled = flag.signature.replace(/\|/g, '\\|');
      assert.ok(doc.split('\n').some(line => line.startsWith('| `' + spelled + '` |') &&
        line.includes('| server (`client_callable`) |')), flag.signature);
      assert.ok(stubs.some(chunk => chunk.includes('---Realm: server. Also callable on remote co-op clients') &&
        chunk.includes(flag.name.split('.').pop() + '(')), flag.name);
    }
  }
});

test('client_callable is validated and combat mutators stay host-only', () => {
  refuses(base([row({ client_callable: 'yes' })]), /"client_callable" is true or false/);
  refuses(base([row({ realm: 'client', client_callable: true })]), /"client_callable" only applies to "server" realm rows/);
  refuses(base([row({ form: 'hook', bus: 'engine', c: undefined, compose: 'notify', client_callable: true, handler: { args: [], returns: [] } })]),
    /hooks use "realm" directly/);
  const t = product.t;
  const blocked = new Set(['render.hitscan', 'weapon.radius_damage', 'damage', 'damage_hit', 'start_fx', 'stop_fx', 'emp_stun', 'weapon.explode']);
  const mutators = t.rows.filter((x) => x.form !== 'hook' && blocked.has(x.name));
  assert.ok(mutators.length >= blocked.size, 'every combat mutator is still in the table');
  for (const r of mutators) {
    assert.strictEqual(r.realm, 'server', `${r.form} ${r.name} must be server realm`);
    assert.notStrictEqual(r.client_callable, true, `${r.form} ${r.name} must not be client_callable`);
  }
});

// ---------------------------------------------------------------- handle kinds

test('the handle kinds come from src/sdk/api/kinds, parents first and children in name order', () => {
  const t = product.t;
  assert.deepStrictEqual(t.kinds.map((k) => k.name), ['entity', 'animated', 'actor', 'ai', 'player', 'mover', 'projectile', 'camera', 'effect', 'light', 'snapmap_camera', 'speaker', 'timeline', 'trigger', 'ai_manager', 'game_local', 'hands', 'hud_element', 'item', 'weapon', 'movie', 'peer', 'physics_body', 'sound', 'status_effect', 'view', 'damage_view']);
  const h = product.files.get(path.join('src', 'backend', 'script', 'script_api_table.gen.h'));
  assert.match(h, /SH_API_KIND_ENTITY,\n    SH_API_KIND_ANIMATED,\n    SH_API_KIND_ACTOR,\n    SH_API_KIND_AI,\n    SH_API_KIND_PLAYER,/);
});

test('a kinds file is named after a module, and its kinds descend from the entity unless they are not entities', () => {
  const k = (over) => Object.assign({ name: 'crate', parent: 'entity', class: 'idCrate', label: 'crate', lua: 'Crate', var: 'c', doc: 'A crate.' }, over);
  const kinds = (extra) => ({ core: { kinds: [KINDS.get('entity'), ...extra] } });
  const method = (on) => row({ form: 'method', on, name: 'open', c: 'l_open' });
  refuses(base([row({})]), /names no module/, { kinds: { core: { kinds: [KINDS.get('entity')] }, vehicle: { kinds: [k({})] } } });
  refuses(base([method('crate')]), /needs a parent/, { kinds: kinds([k({ parent: undefined })]) });
  refuses(base([method('crate')]), /unknown parent "box"/, { kinds: kinds([k({ parent: 'box' })]) });
  refuses(base([method('crate')]), /descends from itself/, { kinds: kinds([k({ parent: 'lid' }), k({ name: 'lid', parent: 'crate', lua: 'Lid' })]) });
  refuses(base([method('crate')]), /entity and non-entity kinds do not mix/, { kinds: kinds([k({ entity: false, parent: 'entity' })]) });
  refuses(base([row({})]), /kind "crate".*has no method row/, { kinds: kinds([k({})]) });
  const out = built(base([method('weapon')]), { kinds: kinds([k({ name: 'weapon', entity: false, parent: undefined, class: 'idWeapon', lua: 'Weapon' })]) });
  assert.match(genFile(out, 'script_api_table.gen.c'), /\{ "weapon", "crate", "idWeapon", -1, 0 \}/);
});

// ---------------------------------------------------------------- versions

// What a row needs: an id of a projected lane it covers, and a probe on a known fixture.
const LINK = { covers: ['core.test.thing'], probe: { fixture: 'empty', lua: 'r = thing()', expect: 'r == true' } };
const TEST_TREE = { ledger: { core: { rows: [{ id: 'core.test.thing', kind: 'system', name: 'thing', disposition: 'wrap' }] } }, fixtures: ['empty'],
  files: { 'tests/script_api_core_test.c': '/* r = thing() */\n' } };

test('a row says what it covers and how it is proved, and covers only ids its lane projects (G1, G8)', () => {
  refuses(base([row({ covers: undefined, probe: LINK.probe })]), /needs "covers", the ledger ids it reaches \(G1\)/, TEST_TREE);
  refuses(base([row({ probe: undefined, covers: LINK.covers })]), /needs "probe"/, TEST_TREE);
  refuses(base([row(Object.assign({  }, LINK, { covers: ['core.test.other'] }))]), /covers core\.test\.other, which src\/sdk\/ledger\/core\.json does not have \(G1\)/, TEST_TREE);
  refuses(base([row(Object.assign({  }, LINK, { covers: ['player.idPlayer.Jump'] }))]), /the lane player has no projection/, TEST_TREE);
  refuses(base([row({ covers: ['core.test.other'] })]), /does not have \(G1\)/, TEST_TREE);
  refuses(base([row({ covers: ['player.idPlayer.Jump'] })]), /the lane player has no projection/);
  assert.ok(built(base([row(Object.assign({  }, LINK))]), TEST_TREE));
});

test('the schema accepts only canonical, unversioned rows', () => {
  for (const key of ['since', 'until', 'replaced_by'])
    refuses(base([row({ [key]: 1 })]), /unknown field/);
});

test('one C function is one call: a second name for it is the old name of the other (G7)', () => {
  const NS = { name: 'hud', global: true, call: '.', lua: 'Hud', doc: 'The HUD.' };
  const UI = { name: 'ui', global: true, call: '.', lua: 'Ui', doc: 'The UI.' };
  const field = (name, over) => row(Object.assign({ name, form: 'field', c: 'l_hud_hide_widget' }, over));
  const two = (a, b) => base([a, b], { namespaces: [ON, NS, UI] });
  refuses(two(field('hud.hide_widget'), field('ui.hide_widget')),
    /field "ui\.hide_widget": names the C function "l_hud_hide_widget", which field "hud\.hide_widget" names too.*\(G7\)/);
  // a global and the method of the same call: the global is the old name, and a method is named <kind>:<name>
  const method = row({ form: 'method', on: 'entity', name: 'damage', c: 'l_damage' });
  refuses(base([row({ name: 'damage', c: 'l_damage' }), method]), /method "entity:damage": names the C function "l_damage", which global "damage"/);
  // one function told apart by its upvalue, and one static name in two C files, are separate calls
  assert.ok(built(base([row({ name: 'one', c: 'l_reg', upvalue: 0 }), row({ name: 'two', c: 'l_reg', upvalue: 1 })])));
  refuses(base([row({ name: 'one', c: 'l_reg', upvalue: 1 }), row({ name: 'two', c: 'l_reg', upvalue: 1 })]), /\(G7\)/);
  assert.ok(built([...base([row({})]), { module: 'more', api: [row({ name: 'more', form: 'method', on: 'entity', c: 'l_thing' })] }]));
});

test('a module declares the non-entity kinds it owns in kinds/<module>.json (architecture 3.2, R5)', () => {
  const kind = (name, cls, lua) => ({ name, entity: false, class: cls, label: name.replace('_', ' '), lua, var: 'h', doc: `A ${name.replace('_', ' ')}.` });
  const ui = { module: 'ui', api: [
    row({ form: 'method', on: 'movie', name: 'play', c: 'l_movie_play' }),
    row({ form: 'method', on: 'hud_element', name: 'show', c: 'l_element_show' }),
  ] };
  const kinds = { core: { kinds: [KINDS.get('entity')] }, ui: { kinds: [kind('movie', 'idSWF', 'Movie'), kind('hud_element', 'idSWFSpriteInstance', 'HudElement')] } };
  const out = built([...base([row({})]), ui], { kinds });
  const c = genFile(out, 'script_api_table.gen.c');
  assert.match(c, /\{ "hud_element", "hud element", "idSWFSpriteInstance", -1, 0 \}/);
  assert.match(c, /\{ "movie", "movie", "idSWF", -1, 0 \}/);
  assert.match(genFile(out, 'script_api_table.gen.h'), /SH_API_KIND_HUD_ELEMENT,\n    SH_API_KIND_MOVIE,/);
  refuses([...base([row({})]), ui], /kinds\/ui\.json: kind "movie_clip".*has no method row/,
    { kinds: { core: kinds.core, ui: { kinds: [...kinds.ui.kinds, kind('movie_clip', 'idSWFSprite', 'MovieClip')] } } });
});

test('a method with "on": "*" is on every root kind, written once as handle:<name> and on Handle in the stubs', () => {
  const widget = { name: 'widget', entity: false, class: 'idSWF', label: 'widget', lua: 'Widget', var: 'w', doc: 'A widget.' };
  const kinds = (extra) => ({ core: { kinds: [KINDS.get('entity'), KINDS.get('animated'), KINDS.get('actor'), KINDS.get('ai'), widget, ...(extra || [])] } });
  const poke = (over) => row(Object.assign({ form: 'method', on: '*', name: 'poke', c: 'l_poke' }, over));
  const wake = row({ form: 'method', on: 'ai', name: 'wake', c: 'l_wake' });
  // widget has no call of its own: the method of every kind is one
  const out = built(base([poke({}), wake]), { kinds: kinds() });
  const c = genFile(out, 'script_api_table.gen.c');
  assert.match(c, /\{ "poke", 2, SH_API_KIND_ENTITY, [^\n]*\n[^]*\{ "poke", 2, SH_API_KIND_WIDGET, /);
  const part = genFile(out, 'script_api_core.gen.h');
  assert.strictEqual((part.match(/l_poke/g) || []).length, 2, part);
  assert.strictEqual((page(out).match(/handle:poke\(\)/g) || []).length, 1);
  const stubs = stubsOf(out);
  assert.match(stubs, /---@class Handle\nlocal Handle = \{\}\n\n---Does a thing\.\n[^]*function Handle:poke\(\) end/);
  assert.match(stubs, /---@class Entity : Handle\n/);
  assert.match(stubs, /---@class Widget : Handle\n/);
  assert.match(stubs, /---@class Animated : Entity\n/);
  assert.match(stubs, /---@class AI : Actor\n/);
  assert.doesNotMatch(stubs, /function (Entity|Widget):poke/);
  const merged = JSON.parse(out.merged).api.filter((r) => r.name === 'poke');
  assert.deepStrictEqual(merged.map((r) => [r.on, r.signature]), [['*', 'handle:poke()']]);
  // a kind below a root, or a root, may not have a method of the same name in the same versions
  refuses(base([poke({}), wake, row({ form: 'method', on: 'ai', name: 'poke', c: 'l_ai_poke' })]), /method "poke".*is on "ai" and on its ancestor "entity"/, { kinds: kinds() });
  refuses(base([poke({}), wake, row({ form: 'method', on: 'widget', name: 'poke', c: 'l_widget_poke' })]), /is already declared/, { kinds: kinds() });
  // "not_on" leaves root kinds out: the reference says so, and the stubs write it on each root kind it is on
  const left = built(base([poke({ not_on: ['widget'] }), wake, row({ form: 'method', on: 'widget', name: 'poke', c: 'l_widget_poke' })]), { kinds: kinds() });
  const leftPart = genFile(left, 'script_api_core.gen.h');
  assert.deepStrictEqual([(leftPart.match(/\bl_poke\b/g) || []).length, (leftPart.match(/\bl_widget_poke\b/g) || []).length], [1, 1], leftPart);
  assert.match(page(left), /\| `handle:poke\(\)` \|[^\n]*Not on `widget` or the kinds that descend from it\. Does a thing\./);
  assert.match(stubsOf(left), /function Entity:poke\(\) end/);
  assert.doesNotMatch(stubsOf(left), /function Handle:poke/);
  assert.deepStrictEqual(JSON.parse(left.merged).api.filter((r) => r.name === 'poke').map((r) => [r.on, r.not_on]), [['*', ['widget']], ['widget', undefined]]);
  refuses(base([row({ form: 'method', on: 'ai', name: 'poke', c: 'l_poke', not_on: ['widget'] }), wake]), /"not_on" goes with "on": "\*"/, { kinds: kinds() });
  refuses(base([poke({ not_on: ['ai'] }), wake]), /"not_on" names "ai", which is no root kind \(the roots are entity, widget\)/, { kinds: kinds() });
  refuses(base([poke({ not_on: ['widget', 'widget'] }), wake]), /"not_on" names a kind twice/, { kinds: kinds() });
  refuses(base([poke({ not_on: ['entity', 'widget'] }), wake]), /"not_on" leaves the method on no kind/, { kinds: kinds() });
  refuses(base([poke({}), wake]), /is named handle/, { kinds: kinds([Object.assign({}, widget, { name: 'handle', lua: 'Handle', var: 'hd' })]) });
});

// ---------------------------------------------------------------- teardown, covers, needs, opts, write_only

test('a row may leave several teardown classes, each one bit of its mask', () => {
  refuses(base([row({ teardown: ['entity', 'entity'] })]), /names a class twice/);
  refuses(base([row({ teardown: ['none', 'entity'] })]), /"none" leaves nothing/);
  refuses(base([row({ teardown: [] })]), /"teardown" is one of/);
  const c = genFile(built(base([row({ teardown: ['entity', 'decl'], returns: [{ type: 'boolean' }] })])), 'script_api_table.gen.c');
  assert.match(c, /\(1u << SH_API_TEARDOWN_ENTITY\) \| \(1u << SH_API_TEARDOWN_DECL\)/);
  const h = genFile(built(base([row({ teardown: 'command', returns: [{ type: 'boolean' }] })])), 'script_api_core.gen.h');
  assert.match(h, /SH_API_TEARDOWN_COMMAND/);
});

test('covers names ledger ids and needs names signatures, each once', () => {
  refuses(base([row({ covers: ['player'] })]), /"covers" holds "player", which is not ledger ids/);
  refuses(base([row({ covers: ['a.b.c', 'a.b.c'] })]), /"covers" names one twice/);
  refuses(base([row({ covers: [] })]), /"covers" is a list/);
  refuses(base([row({ needs: ['not a name'] })]), /"needs" holds "not a name"/);
  const c = genFile(built(base([row({ needs: ['PlayerJump', 'PlayerLand'], covers: [LINK.covers[0]] })])), 'script_api_table.gen.c');
  assert.match(c, /SH_API_NEEDS\[\] = \{\n {4}SH_SIG_PlayerJump,\n {4}SH_SIG_PlayerLand,\n {4}SH_SIG_NONE/);
  assert.match(c, /SH_API_PART_CORE, 0, 0, 2, 0, 0 \}/);
});

test('the signature loader rejects malformed masks and detour offsets before generation', () => {
  const check = (over, why) => refuses(base([row({ needs: ['PlayerJump'] })]), why, { sigs: [sig('PlayerJump', 0, over)] });
  check({ pattern: '' }, /needs a "pattern"/);
  check({ pattern: '48 ZZ' }, /neither a hex byte/);
  check({ pattern: '?? 48' }, /starts with a wildcard/);
  check({ pattern: '48 '.repeat(257) }, /at most 256/);
  check({ rva_vk: null, rva_gl: null }, /no RVA in either/);
  const usesA = base([row({ needs: ['A'] })]);
  refuses(usesA, /signature name is global/, { sigs: [sig('A', 0), sig('A', 1)] });
  refuses(usesA, /shares rva_gl/, { sigs: [sig('A', 0), sig('B', 1, { rva_gl: '0x9000' })] });
  check({ detours: [{ in: 'x.c', steal: 14, relocates: '0xE' }] }, /inside a fixed window/);
  check({ detours: [{ in: 'x.c', decoded: true, stub_ret: '0x1' }] }, /within a fixed window/);
});

test('a signature a row needs or a site patches is in src/sdk/sigs with an RVA in both executables (G9)', () => {
  refuses(base([row({ needs: ['PlayerDuck'] })]), /global "thing": needs the signature "PlayerDuck", which no table of src\/sdk\/sigs defines \(G9\)/);
  refuses(base([row({ needs: ['PlayerJump'] })]), /needs the signature "PlayerJump", which src\/sdk\/sigs\/core\.json records for one renderer only/,
    { sigs: [sig('PlayerJump', 0, { rva_gl: null })] });
  refuses(base([row({ needs: ['PlayerJump'] })]), /src\/sdk\/sigs: core\.json: "PlayerJump": "rva_gl" must be an upper-case hex string/,
    { sigs: [sig('PlayerJump', 0, { rva_gl: '1234' })] });
});

test('opts declares the keys of a last optional table argument; write_only explains a setter without a getter', () => {
  const opts = { name: 'opts', type: 'table', optional: true };
  refuses(base([row({ opts: [{ name: 'radius', type: 'number', doc: 'How far.' }] })]), /takes them last/);
  refuses(base([row({ args: [opts], opts: [{ name: 'radius', type: 'number' }] })]), /"opts" "radius" needs a "doc"/);
  refuses(base([row({ args: [opts], opts: [{ name: 'radius', type: 'number', doc: 'A.' }, { name: 'radius', type: 'number', doc: 'B.' }] })]), /names "radius" twice/);
  refuses(base([row({ write_only: 'The engine keeps no copy.' })]), /"write_only" explains why a setter/);
  const out = built(base([row({ name: 'set_glow', c: 'l_glow', args: [{ name: 'on', type: 'boolean' }, opts], write_only: 'The engine keeps no copy.',
    opts: [{ name: 'radius', type: 'number', doc: 'How far it reaches.' }] })]));
  assert.match(stubsOf(out), /---@param opts\? \{ radius\?: number \}/);
  assert.match(page(out), /Options: `radius` \(number\) How far it reaches\./);
  assert.match(genFile(out, 'script_api_table.gen.c'), /SH_API_OPTS\[\] = \{\n {4}\{ "radius", "number" \},/);
});

// ---------------------------------------------------------------- the sorted index

test('the index lists every row with a function, by form, place, name in byte order', () => {
  const t = product.t;
  const h = product.files.get(path.join('src', 'backend', 'script', 'script_api_table.gen.h'));
  const withFn = t.rows.filter((r) => r.c !== undefined || r.binds !== undefined);
  assert.match(h, new RegExp(`#define SH_API_ROW_COUNT +${withFn.length}\\b`));
  const c = product.files.get(path.join('src', 'backend', 'script', 'script_api_table.gen.c'));
  const rows = c.slice(c.indexOf('SH_API_ROWS['), c.indexOf('SH_API_PLACES[')).split('\n')
    .map((l) => l.match(/^ {4}\{ "([^"]+)", (\d), ([A-Z_0-9]+), .*?, (\d+), (\d+), /)).filter(Boolean);
  assert.strictEqual(rows.length, withFn.length);
  const where = (w) => (w === '0' ? 0 : w.startsWith('SH_API_KIND_') ? t.kinds.findIndex((k) => `SH_API_KIND_${k.name.toUpperCase()}` === w)
    : t.namespaces.findIndex((n) => `SH_API_NS_${n.name.toUpperCase()}` === w));
  for (let i = 1; i < rows.length; i++) {
    const a = rows[i - 1], b = rows[i];
    const order = (Number(a[2]) - Number(b[2])) || (where(a[3]) - where(b[3])) || (a[1] < b[1] ? -1 : a[1] > b[1] ? 1 : 0);
    assert.ok(order < 0, `${a[1]} sorts before ${b[1]}`);
  }
});

// ---------------------------------------------------------------- bound rows

const EVENTS = [
  { name: 'activate', format: 'e', cpp_types: ['idEntity*'], returns: null },
  { name: 'setColor', format: 'fff', cpp_types: ['float', 'float', 'float'], returns: null },
  { name: 'getHealth', format: '', cpp_types: [], returns: 'f' },
  { name: 'playAnim', format: '4', cpp_types: ['idMD6Anim*'], returns: null },
];
const bound = (over) => row(Object.assign({ form: 'method', on: 'entity', c: undefined, returns: [{ type: 'boolean' }] }, over));

test('a bound row is checked against the event it sends, and the generator writes its function', () => {
  refuses(base([bound({ binds: { event: 'activate' }, args: [{ name: 'by', type: 'entity|nil' }] })]), /needs src\/sdk\/ledger\/events\.json/);
  const opts = { events: EVENTS };
  refuses(base([bound({ binds: { event: 'missing' }, args: [] })]), /names the event "missing", which the event list does not have/, opts);
  refuses(base([bound({ name: 'set_color', binds: { event: 'setColor' }, args: [{ name: 'c', type: 'color' }] })]), /takes 1 arguments but setColor takes 3/, opts);
  refuses(base([bound({ binds: { event: 'setColor' }, args: ['r', 'g', 'b'].map((name) => ({ name, type: 'string' })) })]), /argument 1 of setColor is float \(format "f"\): a number, not string/, opts);
  refuses(base([bound({ binds: { event: 'activate' }, args: [{ name: 'by', type: 'entity' }], returns: [{ type: 'number' }] })]), /returns number but activate returns nothing/, opts);
  refuses(base([bound({ binds: { event: 'playAnim' }, args: [{ name: 'a', type: 'string' }] })]), /has no script value: the event is observe-only/, opts);
  refuses(base([bound({ binds: { event: 'activate' }, c: 'l_thing', args: [] })]), /a bound row has no "c"/, opts);
  refuses(base([row({ c: undefined, binds: { event: 'activate' } })]), /an event binding is a method/, opts);
  const out = built(base([bound({ name: 'activate', binds: { event: 'activate' }, args: [{ name: 'by', type: 'entity|nil' }] }),
    bound({ name: 'health', binds: { event: 'getHealth' }, args: [], returns: [{ type: 'number|nil' }] })]), opts);
  const h = genFile(out, 'script_api_core.gen.h');
  assert.match(h, /static const sh_api_binding bound_entity_activate_b = \{ SH_API_BIND_EVENT, 0, 2, SH_API_KIND_ENTITY, "activate", "activate", "entity\|nil", "boolean", \(1u << SH_API_TEARDOWN_NONE\) \};/);
  assert.match(h, /static int bound_entity_activate\(lua_State \*L\) \{ return sh_script_bound_call\(L, &bound_entity_activate_b\); \}/);
  assert.match(h, /\{ "activate", bound_entity_activate, SH_SCRIPT_API_METHOD,/);
  assert.match(genFile(out, 'script_api_table.gen.c'), /\{ "activate", 2, SH_API_KIND_ENTITY, SH_API_REALM_SERVER, SH_API_BIND_EVENT,/);
});

test('a bound field or cvar row is a getter or a one-value setter, and the ledger must not deny it', () => {
  refuses(base([bound({ binds: { field: 'idPlayer' } })]), /"binds.field" is "<class>.<path>"/);
  refuses(base([bound({ binds: { field: 'idEntity.health' }, args: [{ name: 'x', type: 'number' }] })]), /a bound getter takes no argument/);
  refuses(base([bound({ name: 'set_health', binds: { field: 'idEntity.health' }, args: [] })]), /a bound setter takes one value/);
  refuses(base([row({ c: undefined, binds: { field: 'idEntity.health' } })]), /a field binding is a method/);
  refuses(base([bound({ binds: { cvar: 'g_gravity' } })]), /a cvar binding is a global/);
  refuses(base([bound({ binds: { event: 'activate', field: 'idEntity.health' } })]), /"binds" is one of/);
  const ledger = { entity: { rows: [{ id: 'entity.idEntity.health', kind: 'field', owner: 'idEntity', name: 'health', disposition: 'generic',
    route: { mechanism: 'reflect', exists: true, table: 'fields', key: 'idEntity.health', policy: { access: 'read', realm: 'server' } } }] } };
  refuses(base([bound({ name: 'set_health', binds: { field: 'idEntity.health' }, args: [{ name: 'v', type: 'number' }] })]),
    /writes idEntity.health, which the ledger row entity.idEntity.health lets a script only read/, { ledger });
  const out = built(base([bound({ name: 'health', binds: { field: 'idEntity.health' }, returns: [{ type: 'number|nil' }] }),
    row({ name: 'set_gravity', c: undefined, binds: { cvar: 'g_gravity' }, args: [{ name: 'v', type: 'number' }], teardown: 'cvar', write_only: 'The test has no reader.', returns: [{ type: 'boolean' }] })]), { ledger });
  const h = genFile(out, 'script_api_core.gen.h');
  assert.match(h, /bound_entity_health_b = \{ SH_API_BIND_FIELD, 0, 2, SH_API_KIND_ENTITY, "health", "idEntity.health", "", "number\|nil",/);
  assert.match(h, /bound_g_set_gravity_b = \{ SH_API_BIND_CVAR, 1, 1, 0, "set_gravity", "g_gravity", "number", "boolean",/);
});

// ---------------------------------------------------------------- probes

test('a probe names a known fixture, its Lua and its expectation, or another row whose probe covers it', () => {
  const probe = { fixture: 'arena_ai', lua: 'r = thing()', expect: 'r == true' };
  refuses(base([row({ probe })]), /names "arena_ai", which is no fixture/);
  const fx = { fixtures: ['arena_ai'] };
  refuses(base([row({ probe: Object.assign({}, probe, { lua: '' }) })]), /"probe.lua" is Lua text/, fx);
  refuses(base([row({ probe: Object.assign({}, probe, { wait: 3 }) })]), /"probe" has the unknown field "wait"/, fx);
  refuses(base([row({ probe: Object.assign({}, probe, { observe: { read: 'world_entities', field: 'health', op: 'about' } }) })]), /"probe.observe" is/, fx);
  refuses(base([row({ probe: Object.assign({}, probe, { provoke: { params: {} } }) })]), /"probe.provoke" is \{ "step"/, fx);
  refuses(base([row({ probe: 'via core:other' })]), /points at core:other, which is no row/, fx);
  refuses(base([row({ probe: 'via core:other' }), row({ name: 'other', c: 'l_other', probe: undefined })]), /which has no probe of its own/, fx);
  const t = (() => { const dir = tree(base([row({ probe: Object.assign({}, probe, { provoke: { step: 'player_move', params: { to: 'trigger' } }, frames: 2 }) }),
    row({ name: 'other', c: 'l_other', probe: 'via core:thing' })]), fx); try { return gen.outputs(dir); } finally { fs.rmSync(dir, { recursive: true, force: true }); } })();
  const merged = JSON.parse(t.merged);
  assert.deepStrictEqual(merged.api.find((r) => r.name === 'thing').probe.provoke, { step: 'player_move', params: { to: 'trigger' } });
  assert.strictEqual(merged.api.find((r) => r.name === 'other').probe, 'via core:thing');
});

test('a probe names its item in "key", which "$key" stands for in observe.where, observe.params and provoke.params', () => {
  const fx = { fixtures: ['arena_ai'] };
  const observe = { read: 'cvar_read', params: { names: ['$key'] }, where: { name: '$key' }, field: 'value', op: 'eq', value: '0.5' };
  const probe = (over) => Object.assign({ fixture: 'arena_ai', key: 'g_gravity', lua: 'r = thing()', expect: 'r == true', observe }, over);
  refuses(base([row({ probe: probe({ key: undefined }) })]), /"probe.observe" names "\$key" but the probe has no "key"/, fx);
  refuses(base([row({ probe: probe({ key: undefined, observe: undefined, provoke: { step: 'cvar_set', params: { name: '$key' } } }) })]),
    /"probe.provoke.params" names "\$key" but the probe has no "key"/, fx);
  refuses(base([row({ probe: probe({ key: '' }) })]), /"probe.key" names the item/, fx);
  refuses(base([row({ probe: probe({ observe: Object.assign({}, observe, { params: ['g_gravity'] }) }) })]), /"probe.observe.params" is an object/, fx);
  refuses(base([row({ probe: probe({ observe: Object.assign({}, observe, { where: { name: { is: 'x' } } }) }) })]), /"probe.observe.where" is an object of item fields/, fx);
  refuses(base([row({ probe: probe({ observe: Object.assign({}, observe, { field: 'value[0]' }) }) })]), /"probe.observe" is \{ "read"/, fx);
  const out = built(base([row({ probe: probe({ observe: Object.assign({}, observe, { field: 'state.value' }) }) })]), fx);
  assert.deepStrictEqual(JSON.parse(out.merged).api[0].probe.observe.params, { names: ['$key'] });
  // a fixture.json is a JSON object whose name is its directory and whose needs are names; its other fields are free
  const dir = tree(base([row({ probe: probe({}) })]), fx);
  const fixture = path.join(dir, 'tests', 'fixtures', 'probe', 'arena_ai', 'fixture.json');
  try {
    for (const [text, pattern] of [['[]', /fixture\.json: is a JSON object/], ['{"name": "arena"}', /fixture\.json: has "name" "arena", but it is the fixture "arena_ai"/],
      ['{"needs": "ai"}', /fixture\.json: "needs" is a list of names/]]) {
      fs.writeFileSync(fixture, text);
      assert.throws(() => gen.load(dir), pattern);
    }
    fs.writeFileSync(fixture, '{"name": "arena_ai", "needs": ["ai"], "spawns": 3}');
    assert.doesNotThrow(() => gen.load(dir));
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

// ---------------------------------------------------------------- hook sites

const HOOK = (over) => row(Object.assign({ name: 'ai_think', form: 'hook', bus: 'engine', c: undefined, compose: 'notify', site: 'core:ai_think',
  handler: { args: [{ name: 'self', type: 'ai' }], returns: [] } }, over));
const VSLOT = (over) => Object.assign({ site: 'ai_think', kind: 'vslot', class: 'idAI2', slot: 272, subtree: false,
  call: { returns: 'void', params: ['idAI2*'] }, args: [{ name: 'self', type: 'ai', from: 0 }],
  bypass_audit: { vk: [], gl: [], evidence: '.local/shared-ghidra/engine-api-complete/architecture/feasibility-receipts.json#xref-ai2-think' },
  doc: 'Every think of a demon.' }, over);
const sites = (list) => ({ hooks: { core: { sites: list } } });
const withAi = (api) => base([...api, row({ form: 'method', on: 'ai', name: 'wake', c: 'l_wake' })]);

test('a hook site is declared in src/sdk/hooks/<module>.json and the hook that uses it takes what it gives', () => {
  refuses(withAi([HOOK({})]), /"site" names core:ai_think, which src\/sdk\/hooks\/core\.json does not declare/);
  refuses(withAi([HOOK({})]), /names no module/, { hooks: { vehicle: { sites: [VSLOT({})] } } });
  refuses(withAi([HOOK({})]), /"bypass_audit" is/, sites([VSLOT({ bypass_audit: undefined })]));
  refuses(withAi([HOOK({})]), /"bypass_audit" is/, sites([VSLOT({ bypass_audit: { vk: [{ caller: '0x140B26660' }], gl: [], evidence: 'x' } })]));
  refuses(withAi([HOOK({})]), /names a path inside a repository/, sites([VSLOT({ bypass_audit: { vk: [], gl: [], evidence: 'C:\\Users\\someone\\receipt.json' } })]));
  refuses(withAi([HOOK({})]), /"call" is \{ "returns"/, sites([VSLOT({ call: { returns: 'void', params: ['idAI2'] } })]));
  refuses(withAi([HOOK({})]), /"from" is the index of the "call" parameter/, sites([VSLOT({ args: [{ name: 'self', type: 'ai', from: 1 }] })]));
  refuses(withAi([HOOK({})]), /a vslot site has no field "event"/, sites([VSLOT({ event: 'think' })]));
  refuses(withAi([HOOK({ handler: { args: [{ name: 'self', type: 'entity' }], returns: [] } })]), /its handler takes \(self:entity\) but the site core:ai_think gives \(self:ai\)/, sites([VSLOT({})]));
  refuses(withAi([HOOK({ bus: 'entity' })]), /a hook with a "site" is on the engine bus/, sites([VSLOT({})]));
  const out = built(withAi([HOOK({}), HOOK({ name: 'touch_box', site: { site: 'box', kind: 'phase', phase: 'tick', args: [], doc: 'Every frame.' }, handler: { args: [], returns: [] } })]), sites([VSLOT({})]));
  const h = genFile(out, 'script_api_table.gen.h'), c = genFile(out, 'script_api_table.gen.c'), s = genFile(out, 'script_api_sites.gen.c');
  assert.match(h, /enum sh_api_site \{\n {4}SH_API_SITE_CORE_AI_THINK,\n {4}SH_API_SITE_CORE_BOX,\n {4}SH_API_SITE_COUNT/);
  assert.match(s, /\{ "core:ai_think", SH_API_SITE_KIND_VSLOT, 0, 0, 1, 0, SH_SITE_FIX_NONE, 0, 272, NULL, "idAI2", NULL, SH_SIG_NONE, SH_API_TRAMPOLINE\(tramp_core_ai_think\) \},/);
  assert.match(s, /\{ "core:box", SH_API_SITE_KIND_PHASE, 0, 0, 0, 0, SH_SITE_FIX_NONE, 0, -1, "tick", NULL, NULL, SH_SIG_NONE, NULL \},/);
  assert.match(c, /\{ "ai_think", SH_API_COMPOSE_NOTIFY, SH_API_REALM_SERVER, SH_API_SITE_CORE_AI_THINK \},/);
  assert.match(s, /#include "script_hook_sites\.h"/);
  assert.doesNotMatch(c, /SH_API_SITES/);
  assert.doesNotMatch(h, /\boriginal;/);
  assert.strictEqual(JSON.parse(out.merged).sites.length, 2);
});

test('a vslot site over a subtree may leave the subtrees below it alone, each a class that descends from its own', () => {
  const sub = (over) => sites([VSLOT(Object.assign({ class: 'idActor', subtree: true }, over))]);
  refuses(withAi([HOOK({})]), /"except_subtrees" goes with "subtree": true/, sub({ subtree: false, except_subtrees: ['idAI2'] }));
  refuses(withAi([HOOK({})]), /"except_subtrees" is a list of 1 to 64 engine class names/, sub({ except_subtrees: [] }));
  refuses(withAi([HOOK({})]), /"except_subtrees" is a list of 1 to 64 engine class names/, sub({ except_subtrees: ['id AI2'] }));
  refuses(withAi([HOOK({})]), /"except_subtrees" is a list of 1 to 64 engine class names/, sub({ except_subtrees: Array.from({ length: 65 }, (_, i) => `idC${i}`) }));
  refuses(withAi([HOOK({})]), /"except_subtrees" names a class twice/, sub({ except_subtrees: ['idAI2', 'idAI2'] }));
  refuses(withAi([HOOK({})]), /"except_subtrees" names the site's own class idActor/, sub({ except_subtrees: ['idActor'] }));
  // without types.json the names are only checked as names; the running game's RTTI checks the rest
  const s = genFile(built(withAi([HOOK({})]), sub({ except_subtrees: ['idPlayer', 'idAI2'] })), 'script_api_sites.gen.c');
  assert.match(s, /static const char \*const k_except_core_ai_think\[\] = \{ "idPlayer", "idAI2", NULL \};\n\nconst sh_api_site_info SH_API_SITES\[\] = \{/);
  assert.match(s, /\{ "core:ai_think", SH_API_SITE_KIND_VSLOT, 1, 0, 1, 0, SH_SITE_FIX_NONE, 0, 272, NULL, "idActor", k_except_core_ai_think, SH_SIG_NONE, SH_API_TRAMPOLINE\(tramp_core_ai_think\) \},/);
  assert.doesNotMatch(genFile(built(withAi([HOOK({})]), sites([VSLOT({})])), 'script_api_sites.gen.c'), /k_except_/);
  // with types.json each is a strict descendant of the site's class; a parent with no entry ends a chain
  const types = { 'src/sdk/ledger/types.json': JSON.stringify({ build: '13954591', generated_by: 'test', types: [
    { name: 'idEntity', parent: 'idClass' }, { name: 'idActor', parent: 'idAnimatedEntity' }, { name: 'idAnimatedEntity', parent: 'idEntity' }, { name: 'idAI2', parent: 'idActor' },
    { name: 'idAI2_Imp', parent: 'idAI2' }, { name: 'idProp', parent: 'idEntity' }] }) };
  const typed = (list) => Object.assign(sub({ except_subtrees: list }), { files: types });
  refuses(withAi([HOOK({})]), /"except_subtrees" names idProp, which does not descend from idActor/, typed(['idAI2', 'idProp']));
  refuses(withAi([HOOK({})]), /"except_subtrees" names idPlayer, which is no reflected type of src\/sdk\/ledger\/types\.json/, typed(['idPlayer']));
  assert.match(genFile(built(withAi([HOOK({})]), typed(['idAI2_Imp', 'idAI2'])), 'script_api_sites.gen.c'), /\{ "idAI2_Imp", "idAI2", NULL \}/);
  assert.deepStrictEqual(JSON.parse(built(withAi([HOOK({})]), typed(['idAI2'])).merged).sites[0].except_subtrees, ['idAI2']);
});

test('an inline or callsite site declares the entry window its patch overwrites and the instruction it relocates', () => {
  const INLINE = (over) => Object.assign({ site: 'ai_think', kind: 'inline', target: 'AIThink', stolen: 16,
    call: { returns: 'void', params: ['idAI2*'] }, args: [{ name: 'self', type: 'ai', from: 0 }], doc: 'Every think of a demon.' }, over);
  refuses(withAi([HOOK({})]), /"stolen" is the entry window/, sites([INLINE({ stolen: undefined })]));
  refuses(withAi([HOOK({})]), /"stolen" is the entry window/, sites([INLINE({ stolen: 13 })]));
  refuses(withAi([HOOK({})]), /"stolen" is the callee's entry window/, sites([INLINE({ kind: 'callsite', stolen: 49 })]));
  refuses(withAi([HOOK({})]), /"fix" is one of none, rip_lea, rip_load, relative_call, relative_jcc, rip_cmp32/, sites([INLINE({ fix: 'jmp' })]));
  refuses(withAi([HOOK({})]), /"fix_at" is the byte of the window where its rip_lea instruction starts/, sites([INLINE({ fix: 'rip_lea' })]));
  refuses(withAi([HOOK({})]), /"fix_at" goes with a "fix" other than none/, sites([INLINE({ fix_at: 3 })]));
  refuses(withAi([HOOK({})]), /"fix_at" is a byte inside the window/, sites([INLINE({ fix: 'relative_call', fix_at: 16 })]));
  refuses(withAi([HOOK({})]), /a vslot site has no field "stolen"/, sites([VSLOT({ stolen: 16 })]));
  const c = genFile(built(withAi([HOOK({})]), sites([INLINE({ fix: 'rip_cmp32', fix_at: 7 })])), 'script_api_sites.gen.c');
  assert.match(c, /\{ "core:ai_think", SH_API_SITE_KIND_INLINE, 0, 0, 1, 16, SH_SITE_FIX_RIP_CMP32, 7, -1, NULL, NULL, NULL, SH_SIG_AIThink, SH_API_TRAMPOLINE\(tramp_core_ai_think\) \},/);
  const cs = genFile(built(withAi([HOOK({})]), sites([INLINE({ kind: 'callsite', target: 'ThinkCall', stolen: 15 })])), 'script_api_sites.gen.c');
  assert.match(cs, /\{ "core:ai_think", SH_API_SITE_KIND_CALLSITE, 0, 0, 1, 15, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, SH_SIG_ThinkCall, SH_API_TRAMPOLINE\(tramp_core_ai_think\) \},/);
  // G9: the target and any other signature a site needs are in src/sdk/sigs
  refuses(withAi([HOOK({})]), /site "ai_think": has the target the signature "Nowhere", which no table of src\/sdk\/sigs defines \(G9\)/, sites([INLINE({ target: 'Nowhere' })]));
  refuses(withAi([HOOK({})]), /site "ai_think": needs the signature "Nowhere"/, sites([VSLOT({ needs: ['Nowhere'] })]));
  refuses(withAi([HOOK({})]), /has the target the signature "AIThink", which src\/sdk\/sigs\/core\.json records for one renderer only/,
    Object.assign(sites([INLINE({})]), { sigs: [sig('AIThink', 0, { rva_vk: null })] }));
  assert.match(genFile(built(withAi([HOOK({})]), sites([VSLOT({ needs: ['AIThink'] })])), 'script_api_sites.gen.c'), /"idAI2", NULL, SH_SIG_NONE, SH_API_TRAMPOLINE/);
});

test('an event site reads its values from the event by their C++ types', () => {
  const ev = (over) => Object.assign({ site: 'used', kind: 'event', event: 'activate', args: [{ name: 'self', type: 'entity', from: 0 }, { name: 'by', type: 'entity', from: 1 }], doc: 'An entity is used.' }, over);
  const hook = HOOK({ name: 'used', site: 'core:used', handler: { args: [{ name: 'self', type: 'entity' }, { name: 'by', type: 'entity' }], returns: [] } });
  refuses(base([hook]), /an event site needs src\/sdk\/ledger\/events\.json/, sites([ev({})]));
  refuses(base([hook]), /"from" 2 is past the 1 arguments of activate/, Object.assign(sites([ev({ args: [{ name: 'self', type: 'entity', from: 0 }, { name: 'by', type: 'entity', from: 2 }] })]), { events: EVENTS }));
  refuses(base([HOOK({ name: 'used', site: 'core:used', handler: { args: [{ name: 'self', type: 'entity' }, { name: 'by', type: 'number' }], returns: [] } })]),
    /argument 1 of activate is idEntity\*/, Object.assign(sites([ev({ args: [{ name: 'self', type: 'entity', from: 0 }, { name: 'by', type: 'number', from: 1 }] })]), { events: EVENTS }));
  const c = genFile(built(base([hook]), Object.assign(sites([ev({})]), { events: EVENTS })), 'script_api_sites.gen.c');
  assert.match(c, /\{ "core:used", SH_API_SITE_KIND_EVENT, 0, 0, 2, 0, SH_SITE_FIX_NONE, 0, -1, "activate", NULL, NULL, SH_SIG_NONE, NULL \},/);
  assert.doesNotMatch(c, /tramp_/);
});

// A site the trampoline tests share: an inline detour on a damage function, (idAI2*, float, const idVec3&, bool) -> R.
const DAMAGE = (over) => Object.assign({ site: 'ai_damage', kind: 'inline', target: 'AIDamage', stolen: 16,
  call: { returns: 'void', params: ['idAI2*', 'float', 'const idVec3&', 'bool'] },
  args: [{ name: 'self', type: 'ai', from: 0 }, { name: 'amount', type: 'number', from: 1 }, { name: 'dir', type: 'vec3|nil', from: 2 },
    { name: 'crit', type: 'boolean', from: 3 }], doc: 'A demon takes damage.' }, over);
const DHOOK = (over) => HOOK(Object.assign({ name: 'ai_damage', site: 'core:ai_damage', handler: { args: [{ name: 'self', type: 'ai' },
  { name: 'amount', type: 'number' }, { name: 'dir', type: 'vec3|nil' }, { name: 'crit', type: 'boolean' }], returns: [] } }, over));
const ret = (type, name) => [Object.assign({ type, doc: 'What the handler decides.' }, name ? { name } : {})];

test('a patched site with hooks gets a trampoline, a pusher, a result consumer per hook and the lazy install', () => {
  const out = built(withAi([DHOOK({}), DHOOK({ name: 'before_ai_damage_scale', compose: 'filter', handler: Object.assign({}, DHOOK({}).handler, { returns: ret('boolean|number|nil', 'amount') }) })]),
    sites([DAMAGE({})]));
  const s = genFile(out, 'script_api_sites.gen.c');
  assert.match(s, /typedef struct site_core_ai_damage \{\n {4}void \*p0;\n {4}float p1;\n {4}void \*p2;\n {4}unsigned char p3;\n {4}int skip;\n\} site_core_ai_damage;/);
  assert.match(s, /sh_script_api_push_engine_entity\(L, f->p0\);\n {4}lua_pushnumber\(L, \(lua_Number\)f->p1\);\n {4}if \(f->p2\) sh_script_api_push_vec\(L, \(const float \*\)f->p2\); else lua_pushnil\(L\);\n {4}lua_pushboolean\(L, f->p3 != 0\);\n {4}return 4;/);
  // F3's shape: the original first, NULL for a site that is not a vslot; the return-address and active tests
  assert.match(s, /static void tramp_core_ai_damage\(void \*p0, float p1, void \*p2, unsigned char p3\)\n\{\n {4}void \(\*orig\)\(void \*, float, void \*, unsigned char\) = \(void \(\*\)\(void \*, float, void \*, unsigned char\)\)sh_hook_site_original\(SH_API_SITE_CORE_AI_DAMAGE, NULL\);/);
  assert.match(s, /if \(!sh_hook_site_from\(SH_API_SITE_CORE_AI_DAMAGE, _ReturnAddress\(\)\) \|\| !\(sh_script_hook_active\(SH_SCRIPT_HOOK_AI_DAMAGE\) \|\| sh_script_hook_active\(SH_SCRIPT_HOOK_BEFORE_AI_DAMAGE_SCALE\)\)\) \{\n {8}orig\(p0, p1, p2, p3\);\n {8}return;/);
  // hooks dispatch in name order; a cancel stops the later ones and the call
  assert.match(s, /if \(sh_script_hook_active\(SH_SCRIPT_HOOK_AI_DAMAGE\)\)\n {8}\(void\)sh_script_hook_dispatch\(SH_SCRIPT_HOOK_AI_DAMAGE, push_core_ai_damage, NULL, &f\);\n {4}if \(!f\.skip && sh_script_hook_active\(SH_SCRIPT_HOOK_BEFORE_AI_DAMAGE_SCALE\)\)\n {8}\(void\)sh_script_hook_dispatch\(SH_SCRIPT_HOOK_BEFORE_AI_DAMAGE_SCALE, push_core_ai_damage, result_before_ai_damage_scale, &f\);\n {4}if \(!f\.skip\) orig\(f\.p0, f\.p1, f\.p2, f\.p3\);/);
  // the filter's number replaces the value it names, a scalar the call was passed
  assert.match(s, /static int result_before_ai_damage_scale[^]*f->skip = 1;\n {8}return 1;[^]*isfinite\(lua_tonumber\(L, first\)\)\)\n {8}f->p1 = \(float\)lua_tonumber\(L, first\);/);
  assert.match(s, /void sh_api_sites_register\(void\)\n\{\n {4}sh_script_set_hook_place\(SH_SCRIPT_HOOK_AI_DAMAGE, place_core_ai_damage\);\n {4}sh_script_set_hook_idle\(SH_SCRIPT_HOOK_AI_DAMAGE, sh_hook_sites_idle\);\n {4}sh_script_set_hook_place\(SH_SCRIPT_HOOK_BEFORE_AI_DAMAGE_SCALE, place_core_ai_damage\);\n {4}sh_script_set_hook_idle\(SH_SCRIPT_HOOK_BEFORE_AI_DAMAGE_SCALE, sh_hook_sites_idle\);\n\}/);
  // a registration asks the site first, records the hook on it, and a refused site's sentence refuses it
  assert.match(s, /static const char \*place_core_ai_damage\(int kind\)\n\{\n {4}if \(!sh_hook_site_place\(SH_API_SITE_CORE_AI_DAMAGE\)\) return sh_hook_site_why\(SH_API_SITE_CORE_AI_DAMAGE\);\n {4}sh_hook_site_use\(SH_API_SITE_CORE_AI_DAMAGE, kind\);\n {4}return NULL;\n\}/);
  assert.match(s, /#ifdef SH_SCRIPT_PURE\n#define SH_API_TRAMPOLINE\(fn\) NULL/);
  assert.strictEqual(JSON.parse(out.merged).sites[0].plan, undefined);
  // a vslot passes its object, from which the runtime finds that vtable's original
  const v = genFile(built(withAi([HOOK({})]), sites([VSLOT({})])), 'script_api_sites.gen.c');
  assert.match(v, /sh_hook_site_original\(SH_API_SITE_CORE_AI_THINK, \(const void \*\)p0\)/);
  // an exclusive hook on a call that returns a value answers it
  const x = genFile(built(withAi([DHOOK({ compose: 'exclusive', handler: Object.assign({}, DHOOK({}).handler, { returns: ret('integer|nil') }) })]),
    sites([DAMAGE({ call: { returns: 'int', params: ['idAI2*', 'float', 'const idVec3&', 'bool'] } })])), 'script_api_sites.gen.c');
  assert.match(x, /lua_tointegerx\(L, first, &isint\) : 0;\n {8}if \(!isint\) return 0;\n {8}f->ret = \(int\)v;\n {4}\}\n {4}f->skip = 1;/);
  assert.match(x, /return f\.skip \? f\.ret : orig\(f\.p0, f\.p1, f\.p2, f\.p3\);/);
});

test('a hook on a patched site is refused what the generator cannot write', () => {
  const H = (compose, returns) => withAi([DHOOK({ compose, handler: Object.assign({}, DHOOK({}).handler, { returns }) })]);
  refuses(H('notify', ret('boolean|nil')), /is notify on a patched site, so its handler returns nothing/, sites([DAMAGE({})]));
  refuses(H('filter', []), /is filter on a patched site and declares the one value its handler returns/, sites([DAMAGE({})]));
  refuses(H('filter', ret('number|nil')), /is filter, so its handler returns false to cancel the call/, sites([DAMAGE({})]));
  refuses(H('filter', ret('boolean|number|nil', 'self')), /"name" names the number value of the site/, sites([DAMAGE({})]));
  refuses(H('filter', ret('boolean|table|nil')), /returns boolean\|table\|nil; a hook on a patched site returns/, sites([DAMAGE({})]));
  refuses(H('exclusive', ret('boolean')), /is exclusive, so its handler returns one type of answer, or nil/, sites([DAMAGE({})]));
  refuses(H('exclusive', ret('number|nil')), /on a call that returns nothing, so its handler returns boolean\|nil/, sites([DAMAGE({})]));
  refuses(H('exclusive', ret('boolean|nil')), /this call returns a pointer, so the hook is hand-written/,
    sites([DAMAGE({ call: { returns: 'idEntity*', params: ['idAI2*', 'float', 'const idVec3&', 'bool'] } })]));
  refuses(H('exclusive', ret('integer|nil')), /answers integer for a call that returns float; it answers number/,
    sites([DAMAGE({ call: { returns: 'float', params: ['idAI2*', 'float', 'const idVec3&', 'bool'] } })]));
  refuses(withAi([DHOOK({ handler: { args: [{ name: 'self', type: 'ai' }, { name: 'amount', type: 'string' }, { name: 'dir', type: 'vec3|nil' }, { name: 'crit', type: 'boolean' }], returns: [] } })]),
    /is string read from parameter 1 \(float\); a patched site reads/,
    sites([DAMAGE({ args: [{ name: 'self', type: 'ai', from: 0 }, { name: 'amount', type: 'string', from: 1 }, { name: 'dir', type: 'vec3|nil', from: 2 }, { name: 'crit', type: 'boolean', from: 3 }] })]));
  refuses(withAi([HOOK({ handler: { args: [{ name: 'self', type: 'ai' }], returns: [] } })]), /a vslot site's first "call" parameter is the object, a pointer/,
    sites([VSLOT({ call: { returns: 'void', params: ['int'] }, args: [{ name: 'self', type: 'ai', from: 0 }] })]));
});

// The generated trampolines compile against the product's headers (cl /Zs: a syntax and type check, no link). The
// prototypes F1 calls in the site runtime come from script_hook_sites.h; until that header declares them,
// tests/fixtures/sites/site_runtime_decls.h states them, and a conflict with the header fails here.
test('the generated trampolines compile as C', { skip: !spawnSync('where', ['cl'], { encoding: 'utf8' }).stdout.trim() && 'cl is not on PATH (tests\\run-tests.ps1 imports it)' }, () => {
  const H = (name, compose, returns) => DHOOK({ name, compose, handler: Object.assign({}, DHOOK({}).handler, { returns }) });
  const dir = tree(withAi([H('ai_damage', 'notify', []), H('before_ai_damage_scale', 'filter', ret('boolean|number|nil', 'amount')),
    H('before_ai_damage_crit', 'filter', ret('boolean|nil')), HOOK({}), HOOK({ name: 'ai_count', compose: 'exclusive', site: 'core:ai_count',
      handler: { args: [{ name: 'self', type: 'ai' }, { name: 'name', type: 'string|nil' }], returns: ret('integer|nil') } }),
    HOOK({ name: 'ai_skip', compose: 'exclusive', site: 'core:ai_think', handler: { args: [{ name: 'self', type: 'ai' }], returns: ret('boolean|nil') } }),
    HOOK({ name: 'think', bus: 'entity', site: undefined, handler: { args: [{ name: 'self', type: 'entity' }], returns: [] } })]),   // C has no empty array
    sites([DAMAGE({}), DAMAGE({ site: 'extra_hit', target: 'PlayerLand', feeds: ['before_ai_damage_crit'], push: 'push_hit', result: 'consume_hit' }), DAMAGE({ site: 'post_hit', target: 'PlayerJump', feeds: 'ai_damage', after_call: true }), VSLOT({}), VSLOT({ site: 'actor_think', class: 'idActor', subtree: true, except_subtrees: ['idAI2', 'idPlayer'] }), DAMAGE({ site: 'ai_count', kind: 'callsite', target: 'AICount', call: { returns: '__int64', params: ['idAI2*', 'const char*'] },
      args: [{ name: 'self', type: 'ai', from: 0 }, { name: 'name', type: 'string|nil', from: 1 }] })]));
  try {
    const out = gen.outputs(dir);
    // The tree's generated table and sites beside each other, and its signature ids where the table header includes
    // them ("../signatures.gen.h", as gen_signatures.js writes them); the rest of the headers are the product's.
    const script = path.join(dir, 'src', 'backend', 'script');
    const file = path.join(script, 'script_api_sites.gen.c');
    fs.writeFileSync(file, genFile(out, 'script_api_sites.gen.c'));
    fs.writeFileSync(path.join(script, 'script_api_table.gen.h'), genFile(out, 'script_api_table.gen.h'));
    fs.writeFileSync(path.join(dir, 'src', 'backend', 'signatures.gen.h'), '#ifndef SH_SIGNATURES_GEN_H\n#define SH_SIGNATURES_GEN_H\n' +
      `typedef enum sh_sig_id {\n${SIGS.map((x) => `    SH_SIG_${x.name},\n`).join('')}    SH_SIG_COUNT,\n    SH_SIG_NONE = -1\n} sh_sig_id;\n#endif\n`);
    const inc = (rel) => `/I${path.join(root, rel)}`;
    const r = spawnSync('cl', ['/nologo', '/Zs', '/W3', '/WX', inc('src/backend/script'), inc('src/backend'),
      `/FI${path.join(root, 'tests', 'fixtures', 'sites', 'site_runtime_decls.h')}`, file], { encoding: 'utf8', cwd: dir });
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

// ---------------------------------------------------------------- the ledger projection and the policy tables

const lrow = (over) => Object.assign({ id: 'entity.idEntity.thing', kind: 'event', name: 'thing', disposition: 'generic',
  route: { mechanism: 'event_call', exists: true, table: 'events', key: 'thing', policy: { call: 'run', observe: true, cancel: false, realm: 'server', teardown: 'entity' } } }, over);

test('a projection is checked: its lane, ids, dispositions, reasons and set counts', () => {
  refuses(base([row({})]), /is the projection of the lane "entity"/, { ledger: { entity: { lane: 'ai', rows: [] } } });
  refuses(base([row({})]), /needs an "id" of the lane/, { ledger: { entity: { rows: [lrow({ id: 'ai.idAI2.thing' })] } } });
  refuses(base([row({})]), /is also in ledger\/entity\.json/, { ledger: { entity: { rows: [lrow({}), lrow({})] } } });
  refuses(base([row({})]), /is excluded without a reason \(G4\)/, { ledger: { entity: { rows: [lrow({ disposition: 'exclude', route: undefined })] } } });
  refuses(base([row({})]), /"set.count" says 3 but the set lists 2 members \(G5\)/,
    { ledger: { entity: { rows: [lrow({ set: { selector: 's', count: 3, members: ['a', 'b'] } })] } } });
  refuses(base([row({})]), /"route.policy.call" is not a policy of the events table/,
    { ledger: { entity: { rows: [lrow({ route: Object.assign({}, lrow({}).route, { policy: { call: 'sometimes', observe: true, cancel: false } }) })] } } });
  refuses(base([row({})]), /"route.table" is one of/, { ledger: { entity: { rows: [lrow({ route: Object.assign({}, lrow({}).route, { table: 'everything' }) })] } } });
  refuses(base([row({})]), /"route.table" is one of/, { ledger: { entity: { rows: [lrow({ route: { mechanism: 'node', exists: false, policy: { call: 'run' } } })] } } });
  // a generic row written before the tables (LEDGER.md "Generic routes" is additive) stays valid and gives no entry
  const h = genFile(built(base([row({})]), { ledger: { entity: { rows: [lrow({ route: { mechanism: 'node', exists: false, example: 'on.wire(x, fn)' } })] } } }), 'script_api_table.gen.h');
  assert.match(h, /#define SH_API_EVENT_POLICY_COUNT +0\b/);
});

test('the policy tables are sorted by key, give an excluded item a denying entry with its reason, and one policy per item', () => {
  const ledger = { entity: { rows: [
    lrow({ id: 'entity.events.many', set: { selector: 'every action event', count: 2, members: ['zap', 'activate'] } }),
    lrow({ id: 'entity.idEntity.remove', name: 'remove', disposition: 'exclude', route: undefined, reason: 'A script removes only what it spawned.' }),
    lrow({ id: 'entity.idEntity.fields', kind: 'field', disposition: 'generic', set: { selector: 'idEntity', count: 3, members: ['idEntity', 'idEntity.health', 'idEntity.name'] },
      route: { mechanism: 'reflect', exists: true, table: 'fields', policy: { access: 'read', realm: 'server' } } }),
    lrow({ id: 'entity.idEntity.speed', kind: 'field', owner: 'idEntity', name: 'speed', disposition: 'generic',
      route: { mechanism: 'reflect', exists: true, table: 'fields', key: 'idEntity.speed', policy: { access: 'write', range: [0, 400], realm: 'server' } } }),
    lrow({ id: 'entity.cvars.g_gravity', kind: 'cvar', name: 'g_gravity', disposition: 'generic',
      route: { mechanism: 'cvar', exists: true, table: 'cvars', key: 'g_gravity', policy: { access: 'write_restore', realm: 'server' } } }),
  ] } };
  const c = genFile(built(base([row({})]), { ledger }), 'script_api_policy.gen.c');
  assert.match(c, /static const char sh_api_reason_0\[\] = "A script removes only what it spawned\.";/);
  assert.match(c, /SH_API_EVENT_POLICY\[\] = \{\n {4}\{ "activate", SH_API_CALL_RUN, 1, 0, SH_API_REALM_SERVER, \(1u << SH_API_TEARDOWN_ENTITY\), NULL \},\n {4}\{ "remove", SH_API_CALL_NONE, 0, 0, SH_API_REALM_SERVER, \(1u << SH_API_TEARDOWN_ENTITY\), sh_api_reason_0 \},\n {4}\{ "zap",/);
  // A field that says what its class says is left to the class's entry.
  assert.match(c, /SH_API_FIELD_POLICY\[\] = \{\n {4}\{ "idEntity", SH_API_ACCESS_READ, SH_API_REALM_SERVER, 0, 0, 0, NULL \},\n {4}\{ "idEntity.speed", SH_API_ACCESS_WRITE, SH_API_REALM_SERVER, 1, 0, 400, NULL \},\n {4}\{ NULL/);
  assert.match(c, /\{ "g_gravity", SH_API_ACCESS_WRITE_RESTORE, SH_API_REALM_SERVER, NULL \}/);
  const h = genFile(built(base([row({})]), { ledger }), 'script_api_table.gen.h');
  assert.match(h, /#define SH_API_EVENT_POLICY_COUNT +3\b/);
  assert.match(h, /#define SH_API_FIELD_POLICY_COUNT +2\b/);
  ledger.entity.rows.push(lrow({ id: 'entity.idEntity.zap', name: 'zap', route: Object.assign({}, lrow({}).route, { key: 'zap', policy: { call: 'none', observe: true, cancel: false, realm: 'server', teardown: 'entity' } }) }));
  refuses(base([row({})]), /gives "zap" a events policy that entity.events.many gives otherwise/, { ledger });
  ledger.entity.rows.pop();
  ledger.entity.rows.push(lrow({ id: 'entity.idEntity.zap', name: 'zap', route: Object.assign({}, lrow({}).route, { key: 'zap' }) }));
  assert.ok(built(base([row({})]), { ledger }));
});

test('a policy writes every key its table defines but a field\'s range, realm and teardown included (LEDGER.md)', () => {
  const event = (policy) => ({ ledger: { entity: { rows: [lrow({ route: Object.assign({}, lrow({}).route, { policy }) })] } } });
  const field = (policy) => ({ ledger: { entity: { rows: [lrow({ id: 'entity.idEntity.speed', kind: 'field', owner: 'idEntity', name: 'speed',
    route: { mechanism: 'reflect', exists: true, table: 'fields', key: 'idEntity.speed', policy } })] } } });
  const cvar = (policy) => ({ ledger: { entity: { rows: [lrow({ id: 'entity.cvars.g_gravity', kind: 'cvar', name: 'g_gravity',
    route: { mechanism: 'cvar', exists: true, table: 'cvars', key: 'g_gravity', policy } })] } } });
  refuses(base([row({})]), /"route.policy" needs "realm" \(LEDGER.md, Generic routes/, event({ call: 'run', observe: true, cancel: false, teardown: 'entity' }));
  refuses(base([row({})]), /"route.policy" needs "teardown"/, event({ call: 'run', observe: true, cancel: false, realm: 'server' }));
  refuses(base([row({})]), /"route.policy" needs "realm"/, field({ access: 'read' }));
  refuses(base([row({})]), /"route.policy" needs "realm"/, cvar({ access: 'read' }));
  assert.ok(built(base([row({})]), field({ access: 'read', realm: 'client' })), 'a field\'s range is optional');
  // An excluded item's denying entry needs no realm or teardown from the ledger.
  const c = genFile(built(base([row({})]), { ledger: { entity: { rows: [
    lrow({ id: 'entity.cvars.r_logFile', kind: 'cvar', name: 'r_logFile', disposition: 'exclude', route: undefined, reason: 'Writes files.' })] } } }), 'script_api_policy.gen.c');
  assert.match(c, /\{ "r_logFile", SH_API_ACCESS_NONE, SH_API_REALM_SERVER, sh_api_reason_0 \}/);
});

test('nodes and signals take an event\'s policy, each in its own table', () => {
  const policy = { call: 'none', observe: true, cancel: false, realm: 'server', teardown: 'none' };
  const ledger = { snapmap: { rows: [
    lrow({ id: 'snapmap.snapListenerEvent_t.signals', kind: 'system', name: undefined, set: { selector: 'every signal', count: 2, members: ['SNAP_EVENT_ON_DEATH', 'SNAP_EVENT_ON_USE'] },
      route: { mechanism: 'signal', exists: true, table: 'signals', policy } }),
    lrow({ id: 'snapmap.idLogicEntity.nodes', kind: 'snapmap_node', name: undefined, set: { selector: 'every node class', count: 1, members: ['idLogicTimer'] },
      route: { mechanism: 'node', exists: true, table: 'nodes', policy: Object.assign({}, policy, { call: 'run' }) } }),
    lrow({ id: 'snapmap.idLogicEntity.idLogicRelay', kind: 'snapmap_node', name: 'idLogicRelay', disposition: 'exclude', route: undefined, reason: 'A relay is wired in the editor.' }),
  ] } };
  const c = genFile(built(base([row({})]), { ledger }), 'script_api_policy.gen.c');
  assert.match(c, /SH_API_SIGNAL_POLICY\[\] = \{\n {4}\{ "SNAP_EVENT_ON_DEATH", SH_API_CALL_NONE, 1, 0, SH_API_REALM_SERVER, \(1u << SH_API_TEARDOWN_NONE\), NULL \},\n {4}\{ "SNAP_EVENT_ON_USE",/);
  assert.match(c, /SH_API_NODE_POLICY\[\] = \{\n {4}\{ "idLogicRelay", SH_API_CALL_NONE, 0, 0, SH_API_REALM_SERVER, \(1u << SH_API_TEARDOWN_ENTITY\), sh_api_reason_0 \},\n {4}\{ "idLogicTimer", SH_API_CALL_RUN, 1, 0,/);
  const h = genFile(built(base([row({})]), { ledger }), 'script_api_table.gen.h');
  assert.match(h, /#define SH_API_SIGNAL_POLICY_COUNT +2\b/);
  assert.match(h, /#define SH_API_NODE_POLICY_COUNT +2\b/);
  assert.match(h, /A node or signal with no entry is\n \* refused as an event with none is/);
  refuses(base([row({})]), /"route.policy" needs "teardown"/, { ledger: { snapmap: { rows: [lrow({ id: 'snapmap.snapListenerEvent_t.signals', kind: 'system', name: 'SNAP_EVENT_ON_USE',
    route: { mechanism: 'signal', exists: true, table: 'signals', key: 'SNAP_EVENT_ON_USE', policy: { call: 'run', observe: true, cancel: false, realm: 'server' } } })] } } });
});

test('a field key is written without element brackets, and keys that become one must agree', () => {
  const fieldRow = (id, members, access) => lrow({ id, kind: 'field', set: { selector: 's', count: members.length, members },
    route: { mechanism: 'reflect', exists: true, table: 'fields', policy: { access, realm: 'server' } } });
  const declRow = (id, members) => lrow({ id, kind: 'decl_field', set: { selector: 's', count: members.length, members },
    route: { mechanism: 'decl', exists: true, table: 'decl_fields', policy: { access: 'read', realm: 'server' } } });
  const ledger = { ai: { rows: [
    fieldRow('ai.idAI2.webs', ['idAI2.aiConstants.animation.animWebs[1].name.str', 'idAI2.aiConstants.animation.animWebs[2].name.str'], 'read'),
    declRow('ai.decl.graph', ['FKGraph.edit.subGraphs[].effectors.item[]']),
  ] } };
  const c = genFile(built(base([row({})]), { ledger }), 'script_api_policy.gen.c');
  assert.match(c, /\{ "idAI2\.aiConstants\.animation\.animWebs\.name\.str", SH_API_ACCESS_READ,/);
  assert.match(c, /\{ "FKGraph\.edit\.subGraphs\.effectors\.item", SH_API_ACCESS_READ,/);
  assert.doesNotMatch(c, /"[^"\n]*\[[^"\n]*"/);
  ledger.ai.rows.push(fieldRow('ai.idAI2.web0', ['idAI2.aiConstants.animation.animWebs[0].name.str'], 'write'));
  refuses(base([row({})]), /gives "idAI2\.aiConstants\.animation\.animWebs\.name\.str" a fields policy that ai\.idAI2\.webs gives otherwise/, { ledger });
});

test('a ratchet lists ledger ids in byte order', () => {
  refuses(base([row({})]), /"open" is in byte order/, { open: { entity: { lane: 'entity', open: ['entity.b.x', 'entity.a.x'] } } });
  refuses(base([row({})]), /is the ratchet of the lane "entity"/, { open: { entity: { lane: 'ai', open: [] } } });
});

// ---------------------------------------------------------------- G2, G3: the ratchets

const WRAP = (id, over) => Object.assign({ id, kind: 'method', name: id.split('.').pop(), disposition: 'wrap' }, over);
const RATCHET_LEDGER = { entity: { rows: [
  WRAP('entity.idEntity.a'), WRAP('entity.idEntity.b'),
  lrow({ id: 'entity.idEntity.c', route: { mechanism: 'node', exists: false, example: 'on.wire(x, fn)' } }),
  lrow({ id: 'entity.idEntity.d' }),
  WRAP('entity.idEntity.e', { disposition: 'exclude', reason: 'Not for scripts.' }),
] } };

test('a projected lane lists what it leaves open in its ratchet, and a ratchet entry that is covered is stale (G2, G3)', () => {
  const covering = base([row({ covers: ['entity.idEntity.a'] })]);
  const ratchet = (ids) => ({ ledger: RATCHET_LEDGER, open: { entity: { lane: 'entity', open: ids } } });
  // the uncovered wrap row and the generic row whose mechanism does not exist are open; the reached generic and the
  // excluded rows are not
  assert.ok(built(covering, ratchet(['entity.idEntity.b', 'entity.idEntity.c'])));
  refuses(covering, /ledger\/entity\.json: leaves 1 open that src\/sdk\/ledger\/open\/entity\.json does not list \(G2, G3\): entity\.idEntity\.c/,
    ratchet(['entity.idEntity.b']));
  refuses(covering, /lists 1 that are covered or no longer open \(G2\): entity\.idEntity\.a/, ratchet(['entity.idEntity.a', 'entity.idEntity.b', 'entity.idEntity.c']));
  refuses(covering, /leaves 2 open/, { ledger: RATCHET_LEDGER, open: { entity: { lane: 'entity', open: [] } } });
  refuses(covering, /missing ratchet/, { ledger: RATCHET_LEDGER, open: {} });
  refuses(base([row({})]), /ledger\/open\/ai\.json: is the ratchet of the lane ai, which has no projection/, { open: { ai: { lane: 'ai', open: [] } } });
});

test('--ratchet seeds and rewrites each lane\'s ratchet as what it leaves open; --against refuses a regained id (R4)', () => {
  const dir = tree(base([row({ covers: ['entity.idEntity.a'] })]), { ledger: RATCHET_LEDGER, open: { ai: { lane: 'ai', open: [] } } });
  const git = (...args) => spawnSync('git', ['-C', dir, ...args], { encoding: 'utf8' });
  try {
    assert.match(run(['--root', dir]).stderr, /ledger\/open\/ai\.json: is the ratchet of the lane ai, which has no projection/);
    let r = run(['--root', dir, '--ratchet']);
    assert.strictEqual(r.status, 0, r.stderr);
    assert.match(r.stdout, /removed ledger\/open\/ai\.json\nwrote ledger\/open\/core\.json \(0 open\)\nwrote ledger\/open\/entity\.json \(2 open\)/);
    const file = path.join(dir, 'src', 'sdk', 'ledger', 'open', 'entity.json');
    assert.deepStrictEqual(JSON.parse(fs.readFileSync(file, 'utf8')).open, ['entity.idEntity.b', 'entity.idEntity.c']);
    assert.strictEqual(run(['--root', dir]).status, 0);
    // covered at a commit, then uncovered: the ratchet regains the id, which --against that commit refuses
    const part = path.join(dir, 'src', 'sdk', 'api', 'core', 'core.json');
    const doc = JSON.parse(fs.readFileSync(part, 'utf8'));
    doc.api[0].covers = ['entity.idEntity.a', 'entity.idEntity.b'];
    fs.writeFileSync(part, JSON.stringify(doc));
    assert.match(run(['--root', dir, '--ratchet']).stdout, /rewrote ledger\/open\/entity\.json \(1 open\)/);
    git('init', '-q'); git('add', '-A');
    assert.strictEqual(git('-c', 'user.name=t', '-c', 'user.email=t@t', 'commit', '-qm', 'base').status, 0);
    doc.api[0].covers = ['entity.idEntity.a'];
    fs.writeFileSync(part, JSON.stringify(doc));
    assert.strictEqual(run(['--root', dir, '--ratchet']).status, 1);
    // Simulate editing the ratchet by hand. The comparison still rejects growth.
    fs.writeFileSync(file, JSON.stringify({ lane: 'entity', open: ['entity.idEntity.b', 'entity.idEntity.c'] }));
    r = run(['--root', dir, '--check', '--against', 'HEAD']);
    assert.strictEqual(r.status, 1);
    assert.match(r.stderr, /gained 1 id\(s\) that HEAD had covered \(G2, R4\): entity\.idEntity\.b/);
    // New census ids must be covered when added to a seeded lane.
    const lane = path.join(dir, 'src', 'sdk', 'ledger', 'entity.json');
    const proj = JSON.parse(fs.readFileSync(lane, 'utf8'));
    doc.api[0].covers = ['entity.idEntity.a', 'entity.idEntity.b'];
    fs.writeFileSync(part, JSON.stringify(doc));
    proj.rows.push(WRAP('entity.idEntity.f'));
    fs.writeFileSync(lane, JSON.stringify(proj));
    assert.strictEqual(run(['--root', dir, '--ratchet']).status, 1);
    fs.writeFileSync(file, JSON.stringify({ lane: 'entity', open: ['entity.idEntity.c', 'entity.idEntity.f'] }));
    assert.match(run(['--root', dir, '--check', '--against', 'HEAD']).stderr, /gained 1 id/);
    assert.match(run(['--root', dir, '--check', '--against', 'no-such-ref']).stderr, /"no-such-ref" is not a commit/);
    // nothing left open: the ratchet stays, empty, so the lane may not open anything again
    doc.api[0].covers = ['entity.idEntity.a', 'entity.idEntity.b', 'entity.idEntity.f'];
    fs.writeFileSync(part, JSON.stringify(doc));
    proj.rows = proj.rows.filter((x) => x.id !== 'entity.idEntity.c');
    fs.writeFileSync(lane, JSON.stringify(proj));
    assert.match(run(['--root', dir, '--ratchet']).stdout, /rewrote ledger\/open\/entity\.json \(0 open\)/);
    assert.strictEqual(fs.readFileSync(file, 'utf8'), '{\n  "lane": "entity",\n  "open": []\n}\n');
    doc.api[0].covers = ['entity.idEntity.a', 'entity.idEntity.b'];
    fs.writeFileSync(part, JSON.stringify(doc));
    assert.match(run(['--root', dir]).stderr, /leaves 1 open that src\/sdk\/ledger\/open\/entity\.json does not list \(G2, G3\): entity\.idEntity\.f/);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('--against skips a lane the ref had not seeded', () => {
  const dir = tree(base([row({ covers: ['entity.idEntity.a', 'entity.idEntity.b'] })]), { ledger: RATCHET_LEDGER, open: {} });
  const git = (...args) => spawnSync('git', ['-C', dir, ...args], { encoding: 'utf8' });
  try {
    git('init', '-q'); git('add', '-A');
    assert.strictEqual(git('-c', 'user.name=t', '-c', 'user.email=t@t', 'commit', '-qm', 'base').status, 0);
    const part = path.join(dir, 'src', 'sdk', 'api', 'core', 'core.json');
    const doc = JSON.parse(fs.readFileSync(part, 'utf8'));
    doc.api[0].covers = ['entity.idEntity.a'];
    fs.writeFileSync(part, JSON.stringify(doc));
    assert.match(run(['--root', dir, '--ratchet']).stdout, /wrote ledger\/open\/entity\.json \(2 open\)/);
    run(['--root', dir]);
    const r = run(['--root', dir, '--check', '--against', 'HEAD']);
    assert.strictEqual(r.status, 0, r.stderr);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('--coverage counts, per lane, the items wrapped, reached generically, open and excluded, and the module\'s rows', () => {
  const dir = tree(base([row({ covers: ['entity.idEntity.a'] }), row({ name: 'two', c: 'l_two' })]), { ledger: RATCHET_LEDGER });
  try {
    const r = run(['--root', dir, '--coverage']);
    assert.strictEqual(r.status, 0, r.stderr);
    const lines = r.stdout.trim().split('\n').map((l) => l.trim().split(/\s{2,}/));
    assert.deepStrictEqual(lines[0], ['lane', 'wrapped', 'generic', 'open', 'excluded', 'hand-written rows', 'bound rows']);
    assert.deepStrictEqual(lines.find((l) => l[0] === 'entity'), ['entity', '1', '1', '2', '1', '0', '0']);
    assert.deepStrictEqual(lines.find((l) => l[0] === 'core'), ['core', '1', '0', '0', '0', '2', '0']);
    assert.deepStrictEqual(lines[lines.length - 1], ['total', '2', '1', '2', '1', '2', '0']);
  } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

// ---------------------------------------------------------------- G6, G7, G8: rows and later

test('a row sits in the module of the lane it covers first, and only core adds globals (G6)', () => {
  const ledger = { core: TEST_TREE.ledger.core, ai: { rows: [WRAP('ai.idAI2.wake')] } };
  const opts = Object.assign({}, TEST_TREE, { ledger, files: { 'tests/script_api_core_test.c': 'thing(', 'tests/script_api_weapon_test.c': 'l_wake' } });
  const NS = (name, lua) => ({ name, global: true, call: '.', lua, doc: 'A namespace.' });
  const weapon = (r) => ({ module: 'weapon', namespaces: [NS('weapon', 'Weapon')], api: [r] });
  const linked = (over) => row(Object.assign({ probe: LINK.probe }, over));
  refuses([...base([row({})]), weapon(linked({ name: 'weapon.wake', form: 'field', c: 'l_wake', covers: ['ai.idAI2.wake'] }))],
    /covers ai\.idAI2\.wake first, so it belongs in the module ai, or in core when it is a generic mechanism \(G6\)/, opts);
  refuses([...base([row({})]), { module: 'ai', api: [linked({ name: 'wake', c: 'l_wake', covers: ['ai.idAI2.wake'] })] }],
    /is a global, which only core adds/, Object.assign({}, opts, { files: { 'tests/script_api_ai_test.c': 'l_wake' } }));
  // core reaches any lane, and a row of api 1 keeps its place
  assert.ok(built(base([row({}), linked({ name: 'wake', c: 'l_wake', covers: ['ai.idAI2.wake'] })]), Object.assign({}, opts, { files: { 'tests/script_api_core_test.c': 'l_thing l_wake' } })));
  refuses([...base([row({})]), weapon(row({ name: 'weapon.wake', form: 'field', c: 'l_wake', covers: ['ai.idAI2.wake'] }))], /belongs in the module ai/, opts);
});

test('a row follows the naming, argument and return conventions (G7)', () => {
  const opts = Object.assign({}, TEST_TREE, { files: { 'tests/script_api_core_test.c': 'l_old l_thing l_x l_is_x l_set_y l_hook' } });
  const linked = (over) => row(Object.assign({  }, LINK, over));
  const one = (...rows) => base([row({ name: 'old', c: 'l_old' }), ...rows]);
  const opt = (name) => ({ name, type: 'number', optional: true });
  refuses(one(linked({ name: 'get_x' })), /is named "get_x"; a getter is the noun, "x" \(G7\)/, opts);
  refuses(one(linked({ name: 'set_y', c: 'l_set_y', args: [{ name: 'v', type: 'number' }] })), /is a setter without its getter "y"/, opts);
  assert.ok(built(one(linked({ name: 'set_y', c: 'l_set_y', args: [{ name: 'v', type: 'number' }], write_only: 'The engine keeps no copy.' })), opts));
  assert.ok(built(one(linked({ name: 'set_x', c: 'l_set_y', args: [{ name: 'v', type: 'number' }] }), row({ name: 'is_x', c: 'l_is_x' })), opts));
  // a getter on an ancestor kind answers a setter on its descendant
  assert.ok(built(one(linked({ name: 'set_x', form: 'method', on: 'ai', c: 'l_set_y', args: [{ name: 'v', type: 'number' }] }),
    row({ name: 'x', form: 'method', on: 'entity', c: 'l_x' })), opts));
  refuses(one(linked({ args: [opt('a'), opt('b'), opt('c')] })), /takes 3 optional positional arguments; after two they go into one last "opts" table/, opts);
  refuses(one(linked({ teardown: 'entity', returns: [{ type: 'number' }] })), /changes the game, so its first return is a boolean, or the handle it made/, opts);
  refuses(one(linked({ teardown: 'entity' })), /changes the game/, opts);
  assert.ok(built(one(linked({ teardown: 'entity', returns: [{ type: 'entity|nil' }] })), opts));
  assert.ok(built(one(linked({ teardown: 'entity', returns: [{ type: 'any' }] })), opts));
  refuses(one(linked({ doc: 'Does a thing. Then another.' })), /"doc" is one sentence \(G7\)/, opts);
  refuses(one(linked({ name: 'damaged', form: 'hook', bus: 'none', c: 'l_hook', compose: 'filter', teardown: 'hooks', handler: { args: [], returns: [] } })),
    /is a filter, which is named before_<event> \(G7\)/, opts);
  refuses(one(linked({ name: 'before_damage', form: 'hook', bus: 'none', c: 'l_hook', compose: 'notify', teardown: 'hooks', handler: { args: [], returns: [] } })),
    /is notify, so it is named after what happened/, opts);
  refuses(one(row({ name: 'x', c: 'l_x', doc: 'Does a thing. Then another.' })), /sentence/, opts);
});

test('a hand-written row is exercised in its part\'s test file, named by its C function or its call (G8)', () => {
  const linked = row(Object.assign({  }, LINK));
  refuses(base([linked]), /is hand-written, so tests\/script_api_core_test\.c exercises it .* and names l_thing or thing\(\.\.\.\) \(G8\)/,
    Object.assign({}, TEST_TREE, { files: {} }));
  assert.ok(built(base([linked]), Object.assign({}, TEST_TREE, { files: { 'tests/script_api_core_test.c': 'CHECK(l_thing(L) == 1);' } })));
  assert.ok(built(base([linked]), TEST_TREE));
});

// ---------------------------------------------------------------- the engine's types and enums

test('enum:<Name> names an engine enum the ledger lets scripts use, and a kind\'s class descends as its kind does', () => {
  const enums = { build: '13954591', generated_by: 'test', enums: [{ name: 'idPlayer::flashlightMode_t', members: ['FLASHLIGHT_OFF', 'FLASHLIGHT_ON', 'FLASHLIGHT_DEFAULT'] }, { name: 'other_t', members: ['A'] }] };
  const allow = { entity: { rows: [lrow({ id: 'entity.enums.flash', kind: 'enum', name: 'idPlayer::flashlightMode_t',
    route: { mechanism: 'enum', exists: true, table: 'enums', key: 'idPlayer::flashlightMode_t', policy: {} } })] } };
  const flash = row({ args: [{ name: 'mode', type: 'enum:idPlayer::flashlightMode_t' }] });
  const files = (extra) => Object.assign({ 'src/sdk/ledger/enums.json': JSON.stringify(enums) }, extra);
  refuses(base([flash]), /names enum:idPlayer::flashlightMode_t, which needs src\/sdk\/ledger\/enums\.json/, { ledger: allow });
  refuses(base([row({ args: [{ name: 'mode', type: 'enum:nothing_t' }] })]), /names enum:nothing_t, which is no engine enum/, { ledger: allow, files: files() });
  refuses(base([row({ args: [{ name: 'mode', type: 'enum:other_t' }] })]), /names enum:other_t, which no ledger projection lets scripts use/, { ledger: allow, files: files() });
  const out = built(base([flash]), { ledger: allow, files: files() });
  const stubs = stubsOf(out);
  assert.match(stubs, /---@alias idPlayer\.flashlightMode_t\n---\| "FLASHLIGHT_OFF"\n---\| "FLASHLIGHT_ON"\n---\| "FLASHLIGHT_DEFAULT"/);
  assert.match(stubs, /---@param mode idPlayer\.flashlightMode_t/);
  // types.json: a kind's class is a reflected type, and its parent kind's class an ancestor of it; a parent with no
  // entry of its own ends the chain
  const types = (list) => ({ 'src/sdk/ledger/types.json': JSON.stringify({ build: '13954591', generated_by: 'test', types: list }) });
  const ai = row({ form: 'method', on: 'ai', name: 'wake', c: 'l_wake' });
  const chain = [{ name: 'idAI2', parent: 'idActor' }, { name: 'idActor', parent: 'idAnimatedEntity' }, { name: 'idAnimatedEntity', parent: 'idEntity' }, { name: 'idEntity', parent: 'idClass' }];
  assert.ok(built(base([ai]), { files: types(chain) }));
  refuses(base([ai]), /kind "ai": has the engine class "idAI2", which is no reflected type/, { files: types(chain.slice(1)) });
  refuses(base([ai]), /kind "actor": descends from "animated", but idActor does not descend from idAnimatedEntity/,
    { files: types([{ name: 'idAI2', parent: 'idActor' }, { name: 'idActor', parent: null }, { name: 'idAnimatedEntity', parent: 'idEntity' }, { name: 'idEntity', parent: null }]) });
  refuses(base([row({})]), /types\.json: "idAI2": has the unknown field "ancestry"/, { files: types([{ name: 'idAI2', parent: null, ancestry: [] }]) });
});

test('multiple sites install together and a post-call observer can use a handwritten pusher', () => {
  const modules = withAi([DHOOK({})]);
  const second = DAMAGE({ site: 'extra', target: 'AIThink', feeds: ['ai_damage'], after_call: true, push: 'push_extra_values' });
  const out = built(modules, sites([DAMAGE({}), second]));
  const code = genFile(out, 'script_api_sites.gen.c');
  assert.match(code, /install_all_ai_damage[^]*place_core_ai_damage\(kind\)[^]*place_core_extra\(kind\)/);
  assert.match(code, /tramp_core_extra[^]*orig\(f.p0, f.p1, f.p2, f.p3\);[^]*HOOK_AI_DAMAGE, push_extra_values, NULL/);
  assert.match(genFile(out, 'script_api_table.gen.h'), /typedef struct site_core_extra/);
  const filter = DHOOK({ name: 'before_hit', compose: 'filter', handler: { ...DHOOK({}).handler, returns: ret('boolean') } });
  const both = withAi([filter]);
  const custom = DAMAGE({ result: 'consume_hit' });
  assert.match(genFile(built(both, sites([custom])), 'script_api_sites.gen.c'), /HOOK_BEFORE_HIT, push_core_ai_damage, consume_hit/);
  refuses(both, /requires a notify hook/, sites([{ ...custom, after_call: true }]));
  refuses(modules, /unknown hook/, sites([DAMAGE({ feeds: 'absent' })]));
});

test('a singleton declares its accessor once and uses a known global and reflected class', () => {
  const camera = { name: 'camera', entity: false, class: 'idCamera', label: 'camera', lua: 'Camera', var: 'cam',
    doc: 'The camera.', ...LINK, singleton: { global: 'view', deref: true, root_class: 'idCamera', path: '' } };
  const modules = base([row({}), row({ form: 'method', name: 'exists', on: '*', c: 'l_exists' })],
    { namespaces: [ON, { name: 'core', global: true, call: '.', lua: 'Core', doc: 'Core tools.' }] });
  const opts = { kinds: { core: { kinds: [KINDS.get('entity'), camera] } }, files: {
    'src/backend/engine_globals_table.gen.h': '.name = "view"',
    'tests/script_api_core_test.c': 'thing() l_exists core.camera()',
    'src/sdk/ledger/types.json': JSON.stringify({ build: '13954591', generated_by: 'test', types: [
      { name: 'idEntity', parent: 'idClass' }, { name: 'idCamera', parent: 'idClass' }] }),
  } };
  const out = built(modules, opts);
  assert.match(genFile(out, 'script_api_table.gen.c'), /SH_API_SINGLETONS[^]*"view"[^]*"idCamera"/);
  assert.match(genFile(out, 'script_api_core.gen.h'), /"camera", sh_script_singleton_get/);
  camera.singleton.global = 'absent';
  refuses(modules, /unknown engine global/, opts);
});
