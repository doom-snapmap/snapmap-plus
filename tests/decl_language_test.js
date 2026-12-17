/* Parser, schema, highlighting and completion work without a document or host. */
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const modulePath = path.join(__dirname, '../src/ui/webview/decl_language.js');
const languageModule = require(modulePath);
const schema = {
  structs: {
    idEntity: {f: {health: 'n:int', enabled: 'b'}},
    Actor: {p: 'idEntity', f: {mode: 'e:Mode', label: 's', nested: 'S:Position'}},
    Position: {f: {x: 'n:float'}}
  },
  enums: {Mode: ['ONE', 'TWO']}
};
const language = languageModule.create(schema);
function check(text, className) {
  const tokens = language.tokenize(text);
  const parsed = language.parse(tokens);
  const mode = language.checkSchema(parsed.rootEntries, className, parsed.diags);
  return {tokens, parsed, mode};
}
const valid = check('edit = { health = 3; enabled = true; mode = "ONE"; nested = { x = 1.5; } }', 'Actor');
assert.equal(valid.mode, 'exact');
const partial = check('edit = {\n sh\n nested = { x = 2; }\n enabled = true;\n}', 'Actor');
assert.equal(partial.parsed.diags.length, 1);
assert.deepEqual(partial.parsed.rootEntries[0].entries.map(e => e.key.text), ['nested', 'enabled']);
assert.equal(valid.parsed.diags.length, 0);
assert(check('edit = { mode = "INVALID"; }', 'Actor').parsed.diags.some(d => d.cat === 'enum-value'));
assert(check('edit = { health = "many"; }', 'Actor').parsed.diags.some(d => d.cat === 'type'));
assert.equal(check('edit = { health = 4; unknown = 1; }', 'Unlisted').mode, 'base');
assert.equal(check('edit = { health = 4; unknown = 1; }', 'Unlisted').parsed.diags.length, 0);
assert(check('edit = { health = ', 'Actor').parsed.diags.length > 0);
function complete(text, forced = false, instance = language) {
  return instance.complete(instance.tokenize(text), text.length, 'Actor', forced);
}
assert(complete('edit = { hea').items.some(item => item.label === 'health'));
assert(complete('edit = { enabled = t').items.some(item => item.label === 'true'));
assert(complete('edit = { mode = ', true).items.some(item => item.label === '"TWO"'));
assert(complete('edit = { nested = { ', true).items.some(item => item.label === 'x'));
assert.equal(complete('edit = { ', false).items.length, 0);
const other = languageModule.create({structs: {Actor: {f: {different: 'b'}}}, enums: {}});
assert.deepEqual(complete('edit = { ', true, other).items.map(item => item.label), ['different']);
assert(!complete('edit = { ', true).items.some(item => item.label === 'different'));
const structural = languageModule.create(null);
const parsed = structural.parse(structural.tokenize('edit = { health = 3; }'));
assert.equal(structural.checkSchema(parsed.rootEntries, 'Actor', parsed.diags), false);
assert.equal(parsed.diags.length, 0);
assert.equal(complete('edit = { ', true, structural).items.length, 0);
const browser = {};
vm.runInNewContext(fs.readFileSync(modulePath, 'utf8'), browser);
assert.equal(typeof browser.SnapmapDecl.create, 'function');
assert.equal(JSON.stringify(browser.SnapmapDecl.create(null).tokenize('x = 3;')),
             JSON.stringify(structural.tokenize('x = 3;')));
vm.runInNewContext(fs.readFileSync(path.join(path.dirname(modulePath), 'schema_slice.js'), 'utf8'), browser);
const editor = languageModule.create(browser.DECL_SCHEMA);
function inspect(className, text) {
  const displayed = editor.naturalize(text);
  assert.equal(displayed, text);
  const result = editor.parse(editor.tokenize(displayed));
  assert.equal(editor.checkSchema(result.rootEntries, className, result.diags), 'exact');
  return result.diags;
}
const brain = 'edit = { aiEditable = { behaviors = { decl = "mods/orbit913/behaviors/ranger/orbit"; } } }';
const encounter = 'edit = { encounterToSpawn = "mods/orbit913/encounters/ranger"; }';
assert.deepEqual(inspect('idAI2', brain), []);
assert.deepEqual(inspect('idPlaceableSnapAIEncounter', encounter), []);
assert(inspect('idPlaceableSnapAIEncounter', brain).some(d => d.cat === 'unknown-field'));
assert(inspect('idAI2', brain.replace('"mods/orbit913/behaviors/ranger/orbit"', '17')).some(d =>
  d.cat === 'type' && d.msg.includes('idDeclAIBehavior')));

// Custom logic node fields (sh_node_type, sh_pin_name, sh_pin_dir, sh_props) are accepted without warnings.
const customNodeDecl = 'edit = {\n\tsh_node_type = "mods/demo/logic/gate";\n\tsh_props = {\n\t\tspeed = 2;\n\t}\n}';
assert.deepEqual(inspect('idSnapMapLogic_Relay', customNodeDecl), []);
assert(inspect('idSnapMapLogic_Relay', 'edit = { sh_test_str = "bogus"; }').some(d => d.cat === 'unknown-field'));
// Typing "sh" offers custom logic node keys; inside sh_props, extraSchema completes property keys & enum options.
const shComp = editor.complete(editor.tokenize('edit = { sh'), 'edit = { sh'.length, 'idSnapMapLogic_Relay', false);
assert(shComp.items.some(it => it.label === 'sh_node_type'));
assert(shComp.items.some(it => it.label === 'sh_props'));
const lnSchema = {
  properties: [
    { name: 'source', type: 'enum', options: ['2d', 'node'] },
    { name: 'subtitles', type: 'bool' }
  ]
};
const nodeKeys = ['sh_node_type', 'sh_pin_dir', 'sh_pin_name', 'sh_props'];
function nodeCompletions(cls, prefix = 'edit = { sh', inherit = '') {
  return editor.complete(editor.tokenize(prefix), prefix.length, cls, false, lnSchema, inherit)
    .items.map(it => it.label).filter(k => k.startsWith('sh_'));
}
for (const cls of ['idAI2', 'idProp_Coop', 'idVolume_Blocking', 'idWeapon', 'idLight', 'idSnapMapGameEntity_Speaker']) {
  assert.deepEqual(nodeCompletions(cls), []);
  assert.deepEqual(nodeCompletions(cls, 'edit = { sh_node_type = "gate"; sh', 'logic/relay'), []);
  assert.equal(editor.complete(editor.tokenize('edit = { sh_props = { s'), 23, cls, false, lnSchema).items.length, 0);
  assert.equal(inspect(cls, 'edit = { sh_node_type = "gate"; sh_pin_name = "out"; sh_pin_dir = "in"; sh_props = {} }')
    .filter(d => d.cat === 'unknown-field').length, 4, cls);
}
assert.deepEqual(nodeCompletions('idSnapMapLogic_Relay'), nodeKeys);
assert.deepEqual(nodeCompletions('', 'edit = { sh', 'snapmaps/logic/relay_custom'), nodeKeys);
assert.deepEqual(nodeCompletions('', 'edit = { sh_node_type = "gate"; sh'), nodeKeys);
assert.deepEqual(nodeCompletions('', 'edit = { sh_props = {} sh'), nodeKeys);
assert.deepEqual(nodeCompletions('', 'class = "idAI2"; edit = { sh_props = {} sh'), []);
assert.deepEqual(nodeCompletions('', 'edit = { // sh_props = {}\n sh'), []);
assert(inspect('idSnapMapLogic_Relay', 'edit = { sh_props = 2; }').some(d => d.cat === 'type'));
const shPropKeyComp = editor.complete(editor.tokenize('edit = { sh_props = { s'), 'edit = { sh_props = { s'.length, 'idSnapMapLogic_Relay', false, lnSchema);
assert(shPropKeyComp.items.some(it => it.label === 'source'));
assert(shPropKeyComp.items.some(it => it.label === 'subtitles'));
const shPropEnumComp = editor.complete(editor.tokenize('edit = { sh_props = { source = '), 'edit = { sh_props = { source = '.length, 'idSnapMapLogic_Relay', true, lnSchema);
assert(shPropEnumComp.items.some(it => it.label === '"2d"'));
assert(shPropEnumComp.items.some(it => it.label === '"node"'));

// Door properties also serialize an interaction path on caps. The graph and
// enum use different spellings and types. Keep both nested schemas precise.
const cap = 'idSnapMapCapEntity';
const door = 'idInteractable_Obstacle_SnapDoor';
const fields = 'edit = { interaction = { initalState = "graph/state"; } props = { capDecl = "demo/cap"; doorDecl = "demo/door"; initialState = "DOOR_STATE_OPEN"; } }';
assert.deepEqual(inspect(cap, fields), []);
assert.deepEqual(inspect(door, fields), []);
assert(inspect(cap, fields.replace('initalState', 'initialState')).some(d => d.cat === 'unknown-field' && d.msg.includes("Did you mean 'initalState'")));
assert(inspect(cap, fields.replace('"graph/state"', '123')).some(d => d.cat === 'type'));
assert(inspect(cap, fields.replace('DOOR_STATE_OPEN', 'DOOR_STATE_OPNE')).some(d => d.cat === 'enum-value' && d.msg.includes('DOOR_STATE_OPEN')));
assert(inspect('idEntity', fields).some(d => d.tok.text === 'interaction'));
assert(inspect(cap, 'edit = { interaction = { localAnimWeb = {} } }').some(d => d.cat === 'unknown-field'));
assert.deepEqual(inspect(door, 'edit = { interaction = { localAnimWeb = {} } }'), []);
assert(inspect(cap, 'edit = { interaction = { bogus = true; } }').some(d => d.cat === 'unknown-field'));
function suggest(marked, cls = cap, schema, catalog) {
  const pos = marked.indexOf('|'), input = marked.replace('|', '');
  const r = editor.complete(editor.tokenize(input), pos, cls, true, schema, schema && schema.boundTo, catalog);
  return {labels:r.items.map(it => it.label), pending:r.pending, apply(i = 0) {
    return input.slice(0, r.from) + (r.items[i].insert || r.items[i].label) + input.slice(r.to);
  }};
}
assert.deepEqual(suggest('edit = { intera|').labels, ['interaction']);
assert.deepEqual(suggest('edit = { interaction = { in|').labels, ['initalState']);
assert.deepEqual(suggest('entityDef example { class = "idSnapMapCapEntity"; edit { props { ini| } } }', '').labels, ['initialState']);
assert.deepEqual(suggest('edit = { spawnOrientation = { mat = { mat[0] = { x|').labels, ['x']);
assert.deepEqual(suggest('edit = { spawnOrientation = { mat[0] = { x|').labels, ['x']);
assert.deepEqual(suggest('edit = { /* ign|ore */ }').labels, []);
assert.deepEqual(suggest('edit = { // test|').labels, []);
assert.deepEqual(suggest('edit = { props = { capDecl = "unknown|path"; } }').labels, []);
assert.equal(suggest('edit = { props = { capD|ecl = "demo"; } }').apply(), 'edit = { props = { capDecl = "demo"; } }');
assert.equal(suggest('edit = { props = { initialState = "DOOR_STATE_OP|EN"; } }').apply(), 'edit = { props = { initialState = "DOOR_STATE_OPEN"; } }');
assert.equal(suggest('edit = { props = { initialState = "DOOR_STATE_OP|').apply(), 'edit = { props = { initialState = "DOOR_STATE_OPEN"');
const flagText = 'edit = { mode = "ONE T"; }';
const flagResult = language.complete(language.tokenize(flagText), flagText.indexOf('T') + 1, 'Actor', true);
assert.deepEqual(flagResult.items.map(it => it.label), ['TWO']);
assert.equal(flagText.slice(0, flagResult.from) + flagResult.items[0].label + flagText.slice(flagResult.to), 'edit = { mode = "ONE TWO"; }');
assert.equal(check(flagText, 'Actor').parsed.diags[0].tok.text, 'T');
assert.equal(check('edit = { health = -. ; }', 'Actor').parsed.diags[0].sev, 'err');
assert.equal(check('edit = { health = }', 'Actor').parsed.diags.length, 1);
assert.equal(check('edit = { health = enabled = true; }', 'Actor').parsed.rootEntries[0].entries[0].key.text, 'enabled');
assert(check('edit = { constructor = 1; }', 'Actor').parsed.diags.some(d => d.cat === 'unknown-field'));
assert.deepEqual(suggest('edit = { constructor = { x|').labels, []);
// Catalog lookup is optional, lazy, and cannot reject a local or mod-only value.
const paths = ['demo/other', 'models/demo/door', 'door/custom'];
const model = 'edit = { renderModelInfo = { model = "door|"; } }';
assert.equal(suggest('edit = { props = { initialState = "DOOR_STATE_OPNE|"; } }').apply(), 'edit = { props = { initialState = "DOOR_STATE_OPEN"; } }');
assert.equal(suggest('edit = { interactoin| = {} }').apply(), 'edit = { interaction = {} }');
const flagsChecked = check(flagText, 'Actor');
assert(language.highlight(flagText, flagsChecked.tokens, flagsChecked.parsed.diags).includes('ONE <span class="sq-warn">T</span>'));
const found = suggest(model, cap, null, kind => { assert.equal(kind, 'model'); return paths; });
assert.deepEqual(found.labels, ['door/custom', 'models/demo/door']);
assert.equal(found.apply(1), model.replace('door|', 'models/demo/door'));
assert.equal(suggest(model, cap, null, () => undefined).pending, 'model');
const bound = {boundTo:'mods/example', properties:[{key:'pos', type:'vec3'}, {key:'speed', type:'int', min:0, max:20}, {key:'mode', type:'enum', options:['A', 'B']}]};
const typed = editor.parse(editor.tokenize('edit = { sh_props = { speed = 22; mode = "C"; bogus = 0; } }'));
editor.checkSchema(typed.rootEntries, 'idEntity', typed.diags, bound.boundTo, bound);
assert.deepEqual(typed.diags.map(d => d.cat), ['type', 'enum-value', 'unknown-field']);
assert.deepEqual(suggest('edit = { sh_props = { pos = { |', 'idEntity', bound).labels, ['x', 'y', 'z']);
assert.deepEqual(suggest('edit = { sh_props = { mo|', 'idEntity', bound).labels, ['mode']);
assert.equal(suggest('edit = { sh_props = { mode = "B|"', 'idEntity', bound).apply(), 'edit = { sh_props = { mode = "B"');

// Comment extraction & re-injection survives engine round-trip stripping.
const withComments = [
  '// Top header note',
  '{',
  '\tedit = {',
  '\t\t// Triggers boss wave',
  '\t\tonlyFireOnce = false; // fire repeatedly',
  '\t\tsh_props = {',
  '\t\t\t/* voice speed */',
  '\t\t\tspeed = 2;',
  '\t\t}',
  '\t\t// trailing note',
  '\t}',
  '}'
].join('\n');
const stripped = [
  '{',
  '\tedit = {',
  '\t\tonlyFireOnce = false;',
  '\t\tsh_props = {',
  '\t\t\tspeed = 2;',
  '\t\t}',
  '\t}',
  '}'
].join('\n');
const extracted = editor.extractComments(withComments);
assert.equal(extracted.length, 5);
const restored = editor.applyComments(stripped, extracted);
assert(restored.includes('// Top header note'));
assert(restored.includes('\t\t// Triggers boss wave\n\t\tonlyFireOnce = false; // fire repeatedly'));
assert(restored.includes('\t\t\t/* voice speed */\n\t\t\tspeed = 2;'));
assert(restored.includes('\t\t// trailing note\n\t}'));
// Deleted-key fallback keeps user notes in parent block footer instead of dropping them.
const keyRemoved = '{\n\tedit = {\n\t\tsh_props = {\n\t\t\tspeed = 2;\n\t\t}\n\t}\n}';
const restoredFallback = editor.applyComments(keyRemoved, extracted);
assert(restoredFallback.includes('// Triggers boss wave'));
assert(restoredFallback.includes('// fire repeatedly'));

console.log('decl_language_test: parser, schema isolation, completion, comments and browser export passed');
