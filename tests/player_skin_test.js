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
function diagnostics(text, schema) {
  const parsed = language.parse(language.tokenize(text));
  language.checkSchema(parsed.rootEntries, 'idSnapMapLogic_Relay', parsed.diags, 'custom/player_skin', schema);
  return parsed.diags;
}
assert.deepEqual(diagnostics(updated, withMod), []);
assert.deepEqual(diagnostics(updated, removed), []);
assert(diagnostics(updated.replace('sh_apply_on_spawn', 'sh_apply_on_spwn'), withMod).some(d => d.cat === 'unknown-field'));
assert(diagnostics(updated.replace('true', '"yes"'), withMod).some(d => d.cat === 'type'));
console.log('Player Skin inspector and Decl Assist passed');
