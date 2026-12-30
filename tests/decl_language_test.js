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

// ---- Semantic idList<T>, renderParm, SuperScript, non-edit flags & relational checks ----
function inspectCtx(className, text, inherit = '', context = null) {
  const toks = editor.tokenize(text);
  const parsed = editor.parse(toks);
  assert.equal(editor.checkSchema(parsed.rootEntries, className, parsed.diags, inherit, null, context), 'exact');
  return parsed.diags;
}
function applyFix(text, fix) {
  assert(fix, 'expected diagnostic quick-fix');
  return text.slice(0, fix.from) + fix.insert + text.slice(fix.to);
}

// 1. KZ58VK7G sparse inherited renderParms holes (snapmaps/volume/blocking inherits 0..2).
const kzHoleNoItems = 'edit = {\n\trenderModelInfo = {\n\t\trenderParms = {\n\t\t\tnum = 6;\n\t\t}\n\t}\n}';
const kzHoleNoItemsDiags = inspectCtx('idVolume_Blocking', kzHoleNoItems, 'snapmaps/volume/blocking');
assert.equal(kzHoleNoItemsDiags.length, 1);
assert.equal(kzHoleNoItemsDiags[0].cat, 'list-hole');
assert.equal(kzHoleNoItemsDiags[0].crash, true);
assert.equal(inspectCtx('idVolume_Blocking', applyFix(kzHoleNoItems, kzHoleNoItemsDiags[0].fix), 'snapmaps/volume/blocking').length, 0);

const kzHoleItem6 = [
  'edit = {',
  '\trenderModelInfo = {',
  '\t\trenderParms = {',
  '\t\t\tnum = 7;',
  '\t\t\titem[6] = {',
  '\t\t\t\tparm = "virtualmapping";',
  '\t\t\t\tvalue = "{ 22.08333, 34.5599976, 0.96, 0.96 }";',
  '\t\t\t}',
  '\t\t}',
  '\t}',
  '}'
].join('\n');
const kzHoleItem6Diags = inspectCtx('idVolume_Blocking', kzHoleItem6, 'snapmaps/volume/blocking');
assert.equal(kzHoleItem6Diags.length, 1);
assert.equal(kzHoleItem6Diags[0].cat, 'list-hole');
assert.equal(kzHoleItem6Diags[0].crash, true);
const kzCompacted = applyFix(kzHoleItem6, kzHoleItem6Diags[0].fix);
assert(kzCompacted.includes('num = 4;'));
assert(kzCompacted.includes('item[3] = {'));
assert.deepEqual(inspectCtx('idVolume_Blocking', kzCompacted, 'snapmaps/volume/blocking'), []);

// 2. Inherited slot override without repeating num or parm (item[0] inherits custompatternalbedo0 Vec4).
const validInheritedOverride = 'edit = { renderModelInfo = { renderParms = { item[0] = { value = "{ 0.2, 0.4, 0.8, 1 }"; } } } }';
assert.deepEqual(inspectCtx('idVolume_Blocking', validInheritedOverride, 'snapmaps/volume/blocking'), []);
const badInheritedVec4 = 'edit = { renderModelInfo = { renderParms = { item[0] = { value = "0.2 0.4 0.8 1"; } } } }';
const badInhDiags = inspectCtx('idVolume_Blocking', badInheritedVec4, 'snapmaps/volume/blocking');
assert.equal(badInhDiags.length, 1);
assert.equal(badInhDiags[0].cat, 'renderparm-value');
assert.deepEqual(inspectCtx('idVolume_Blocking', applyFix(badInheritedVec4, badInhDiags[0].fix), 'snapmaps/volume/blocking'), []);

// 3. Reset prefix `!` clears base list slots (baseNum becomes 0).
const resetClean = 'edit = { renderModelInfo = { renderParms = ! { num = 1; item[0] = { parm = "color"; value = "{ 1, 1, 1, 1 }"; } } } }';
assert.deepEqual(inspectCtx('idVolume_Blocking', resetClean, 'snapmaps/volume/blocking'), []);
const resetHole = 'edit = { renderModelInfo = { renderParms = ! { num = 2; item[1] = { parm = "color"; value = "1"; } } } }';
assert(inspectCtx('idVolume_Blocking', resetHole, 'snapmaps/volume/blocking').some(d => d.cat === 'list-hole' && d.crash));

// 4. Orphan item[k] when num is omitted or too small, plus quick-fix.
const orphanDecl = 'edit = {\n\trenderModelInfo = {\n\t\trenderParms = {\n\t\t\titem[3] = {\n\t\t\t\tparm = "virtualmapping";\n\t\t\t\tvalue = "{ 0, 0, 1, 1 }";\n\t\t\t}\n\t\t}\n\t}\n}';
const orphanDiags = inspectCtx('idVolume_Blocking', orphanDecl, 'snapmaps/volume/blocking');
assert.equal(orphanDiags.length, 1);
assert.equal(orphanDiags[0].cat, 'list-orphan');
const orphanFixed = applyFix(orphanDecl, orphanDiags[0].fix);
assert(orphanFixed.includes('num = 4;'));
assert.deepEqual(inspectCtx('idVolume_Blocking', orphanFixed, 'snapmaps/volume/blocking'), []);

// 5. renderParm typo, missing parm on non-inherited slot, and Vec4 missing-comma quick-fixes.
const rpTypo = 'edit = { renderModelInfo = { renderParms = { num = 4; item[3] = { parm = "virtulmapping"; value = "{ 1 2 3 4 }"; } } } }';
const rpTypoDiags = inspectCtx('idVolume_Blocking', rpTypo, 'snapmaps/volume/blocking');
assert(rpTypoDiags.some(d => d.cat === 'renderparm' && d.crash && d.fix));
const afterRpNameFix = applyFix(rpTypo, rpTypoDiags.find(d => d.cat === 'renderparm').fix);
const commaDiags = inspectCtx('idVolume_Blocking', afterRpNameFix, 'snapmaps/volume/blocking');
assert.equal(commaDiags.length, 1);
assert.equal(commaDiags[0].cat, 'renderparm-value');
assert.deepEqual(inspectCtx('idVolume_Blocking', applyFix(afterRpNameFix, commaDiags[0].fix), 'snapmaps/volume/blocking'), []);

const missingParmOnNewSlot = 'edit = { renderModelInfo = { renderParms = { num = 4; item[3] = { value = "{ 1, 1, 1, 1 }"; } } } }';
assert(inspectCtx('idVolume_Blocking', missingParmOnNewSlot, 'snapmaps/volume/blocking').some(d => d.cat === 'renderparm' && d.crash));

// 6. Autocomplete inside idList<T> and idRenderParm.
const listKeyComp = editor.complete(
  editor.tokenize('edit = { renderModelInfo = { renderParms = { '),
  'edit = { renderModelInfo = { renderParms = { '.length,
  'idVolume_Blocking', true, null, 'snapmaps/volume/blocking'
);
assert(listKeyComp.items.some(it => it.label === 'num'));
assert(listKeyComp.items.some(it => it.label === 'item[3]'));

const innerRpKeys = suggest('edit = { renderModelInfo = { renderParms = { item[3] = { |', 'idVolume_Blocking');
assert.deepEqual(innerRpKeys.labels, ['parm', 'value']);
const rpNameSugg = suggest('edit = { renderModelInfo = { renderParms = { item[3] = { parm = "virtualm|"; } } } }', 'idVolume_Blocking');
assert(rpNameSugg.labels.includes('virtualmapping'));
const rpValSugg = suggest('edit = { renderModelInfo = { renderParms = { item[3] = { parm = "tiling"; value = "|"; } } } }', 'idVolume_Blocking');
assert(rpValSugg.labels.includes('{ 1, 1, 0, 0 }'));

// 7. SuperScript validation + completion & non-editable flags check.
const badSS = 'edit = { superScriptObjects = { num = 1; item[0] = { object = "horde_enemy_trackng"; } } }';
const ssDiags = inspectCtx('idAI2', badSS);
assert.equal(ssDiags.length, 1);
assert.equal(ssDiags[0].cat, 'superscript');
assert.deepEqual(inspectCtx('idAI2', applyFix(badSS, ssDiags[0].fix)), []);
assert(suggest('edit = { superScriptObjects = { item[0] = { object = "horde_enemy|"; } } }', 'idAI2').labels.includes('horde_enemy_tracking'));

const nonEditDecl = 'edit = { flags = { allowSounds = false; hide = true; } }';
const nonEditDiags = inspectCtx('idAI2', nonEditDecl);
assert.equal(nonEditDiags.length, 1);
assert.equal(nonEditDiags[0].cat, 'non-edit-field');
assert(!suggest('edit = { flags = { |', 'idAI2').labels.includes('allowSounds'));

// 8. Relational world entity & skeleton joint checks.
const relCtx = {
  mapEntities: ['0_room/snapmaps/unknown_61', '0_room/player/coop/player_start', '1_other/snapmaps/unknown_90'],
  selfEntityId: '0_room/snapmaps/volume/blocking_65',
  parentRig: {
    name: 'models/characters/doommarine/doommarine.md6',
    skinned: true,
    skeleton: 'doommarine.md6skl',
    joints: ['origin', 'pelvis', 'spine1', 'spine3', 'LeftUpLeg', 'LeftLeg', 'RightUpLeg']
  },
  selfRig: {
    name: 'models/monsters/zombie/zombie.md6',
    skinned: true,
    skeleton: 'zombie.md6skl',
    joints: ['origin', 'spine2', 'spine3', 'head', 'LeftForeArm', 'RightForeArm']
  }
};
const badBind = 'edit = { bindInfo = { bindParent = "0_room/snapmaps/unknown_62"; bindToJoint = "Lefttupleg"; } }';
const bindDiags = inspectCtx('idVolume_Blocking', badBind, 'snapmaps/volume/blocking', relCtx);
assert.equal(bindDiags.length, 2);
assert(bindDiags.some(d => d.cat === 'entity-ref' && d.fix && d.fix.insert === '"0_room/snapmaps/unknown_61"'));
assert(bindDiags.some(d => d.cat === 'unknown-joint' && d.fix && d.fix.insert === '"LeftUpLeg"'));
// Case-insensitive joint match (DOOM FindJoint uses Icmp) is valid.
assert.deepEqual(inspectCtx('idAI2', 'edit = { actorEditable = { radiusDamageJoints = { num = 1; item[0] = "leftforearm"; } } }', '', relCtx), []);
// Static .lwo parent warns on bindToJoint.
const staticCtx = Object.assign({}, relCtx, { parentRig: { name: 'box.lwo', skinned: false, joints: [] } });
assert(inspectCtx('idVolume_Blocking', 'edit = { bindInfo = { bindToJoint = "origin"; } }', '', staticCtx).some(d => d.cat === 'static-joint'));

// Inherited lists summary API for the Declaration context strip.
const inhSummary = editor.inheritedLists('snapmaps/volume/blocking', editor.parse(editor.tokenize(kzCompacted)).rootEntries);
assert(inhSummary.some(s => s.path === 'renderModelInfo.renderParms' && s.num === 3 && s.overridden));

console.log('decl_language_test: parser, schema isolation, idList solver, renderParms, relational checks, completion, comments and browser export passed');
