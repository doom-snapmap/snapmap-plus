'use strict';
const assert = require('node:assert/strict');
const inspector = require('../src/ui/webview/typed_inspector.js');
const language = require('../src/ui/webview/decl_language.js').create({
  structs: {idEntity: {f: {}}, idSnapMapLogic_Relay: {p: 'idEntity', f: {}}}, enums: {}
});
const props = inspector.declProps;
const initial = 'edit = {\n\tsh_props = {\n\t\tsh_apply_on_spawn = false;\n\t}\n}';
const stock = inspector.playerSkinSchema(initial);
assert.deepEqual(stock.properties[0].options.map(o => o.value), ['default', 'bare_hands', 'praetor']);
const key = 'mods/skins123/player_skins/doom3_marine';
const withMod = inspector.playerSkinSchema(initial);
withMod.properties[0].options.push({value: key, label: 'Marine'});
const [skin, spawn] = withMod.properties;
const updated = props.updateShPropKey(props.updateShPropKey(initial, skin.key, key, skin), spawn.key, true, spawn);
assert.equal(props.extractShProps(updated, withMod.properties).values.sh_player_skin, key);
assert.equal(props.extractShProps(updated, withMod.properties).values.sh_apply_on_spawn, true);
const removed = inspector.playerSkinSchema(updated, stock);
assert.equal(removed.properties[0].options[3].value, key);
assert.equal(stock.properties[0].options.length, 3);
assert.equal(props.extractShProps(updated, removed.properties).values.sh_player_skin, key);
function diagnostics(text, schema, tile = 'custom/player_skin') {
  const parsed = language.parse(language.tokenize(text));
  language.checkSchema(parsed.rootEntries, 'idSnapMapLogic_Relay', parsed.diags, tile, schema);
  return parsed.diags;
}
assert.deepEqual(diagnostics(updated, withMod), []);
assert.deepEqual(diagnostics(updated, removed), []);
assert(diagnostics(updated.replace('sh_apply_on_spawn', 'sh_apply_on_spwn'), withMod).some(d => d.cat === 'unknown-field'));
assert(diagnostics(updated.replace('true', '"yes"'), withMod).some(d => d.cat === 'type'));
const hud = inspector.playerHudSchema(initial);
const keys = ['sh_player_hud', 'sh_player_crosshair', 'sh_player_font', 'sh_apply_on_spawn'];
assert.deepEqual(hud.properties.map(field => field.key), keys);
const values = ['mods/visor123/player_huds/visor', 'mods/aiming00/crosshairs/ring', 'mods/glyphs01/fonts/micro', true];
let edit = initial;
for (const [i, field] of hud.properties.entries()) {
  if (field.options) field.options.push({value: values[i], label: field.label});
  edit = props.updateShPropKey(edit, field.key, values[i], field);
}
const missing = inspector.playerHudSchema(edit, inspector.playerHudSchema(initial));
for (const schema of [hud, missing]) {
  const saved = props.extractShProps(edit, schema.properties).values;
  assert.deepEqual(keys.map(k => saved[k]), values);
  assert.deepEqual(diagnostics(edit, schema, 'custom/player_hud'), []);
}
assert(missing.properties.slice(0, 3).every(f => f.options.at(-1).label.endsWith('(unavailable)')));
assert(diagnostics(edit.replace('true', '"yes"'), hud, 'custom/player_hud').some(d => d.cat === 'type'));
console.log('Player Skin and Player HUD inspector and Decl Assist passed');
