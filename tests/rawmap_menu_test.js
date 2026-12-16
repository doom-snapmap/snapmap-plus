'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const page = fs.readFileSync(path.join(__dirname, '../src/ui/webview/mockup.html'), 'utf8');
const preview = fs.readFileSync(path.join(__dirname, '../src/ui/webview/preview_standin.js'), 'utf8');
const defaultPath = vm.runInNewContext(preview.match(/var PREVIEW_RAWMAP_DEFAULT = (.*);/)[1]);
assert(defaultPath.endsWith('\\snapmap-plus\\rawmaps\\rawmap.json'));
const sent = [];
let confirm;
const context = vm.createContext({
  RAWMAP_LOAD_PATH: 'C:\\maps\\opened.json', RAWMAP_SAVE_PATH: 'C:\\maps\\previous-map.json',
  post: message => sent.push(message), closeMenus() {},
  rawmapBaseName: value => value.split('\\').pop(),
  showConfirm: (message, accept) => { confirm = {message, accept}; },
});
function click(id) {
  const marker = "document.getElementById('" + id + "').addEventListener('click', function(){";
  const start = page.indexOf(marker);
  assert.ok(start >= 0);
  const body = page.slice(start + marker.length, page.indexOf('\n  });', start));
  vm.runInContext(body, context);
}
click('menuRawmapSave');
assert.equal(sent[0].cmd, 'rawmapSaveNow');
assert.equal(sent[0].path, undefined, 'Save resolves its path in the backend, not a stale page snapshot');
click('menuRawmapKeepHere');
assert.equal(sent[1].cmd, 'rawmapKeepHere');
assert.equal(sent[1].on, 0, 'Reset to Default clears custom save path');

// The Settings rawmap save-path readout names the one file to share when the last save wrote the export.
function element() {
  return {
    children: [], textContent: '', title: '', disabled: false, attributes: {},
    set innerHTML(value) { this.children = []; },
    appendChild(child) { this.children.push(child); return child; },
    setAttribute(name, value) { this.attributes[name] = value; },
    querySelector() { return element(); },
  };
}
const ids = {};
const statusContext = vm.createContext({
  document: {
    getElementById: id => (ids[id] = ids[id] || element()),
    createElement: () => element(),
    createTextNode: text => ({textContent: text}),
  },
});
const start = page.indexOf('  var RAWMAP_KEEP_HERE = false;');
const end = page.indexOf("  document.getElementById('menuRawmapLoad')");
assert.ok(start > 0 && end > start);
vm.runInContext(page.slice(start, end), statusContext);
function readout(status) {
  delete ids.menuRawmapPaths;
  vm.runInContext('renderRawmapStatus(' + JSON.stringify(status) + ')', statusContext);
  return ids.menuRawmapPaths.children.map(row => row.textContent || row.children.map(c => c.textContent).join('')).join('\n');
}
const base = {load: defaultPath, save: defaultPath, saveTarget: ''};
assert.doesNotMatch(readout(base), /Load Path:/, 'Load Path is no longer shown');
assert.match(readout(base), /Save Path:/, 'Save Path is shown in Settings');
assert.doesNotMatch(readout(base), /share/i, 'a map without a saved export says nothing about sharing');
assert.match(readout(Object.assign({}, base, {lastZip: 'C:\\maps\\rawmap.zip', lastZipBytes: 900, lastMods: 2})),
             /To share this map, send rawmap\.zip: it carries the map and its 2 mods\. The \.json alone will not load for others\./);
assert.match(readout(Object.assign({}, base, {lastZip: 'C:\\maps\\rawmap.zip', lastZipBytes: 900, lastMods: 1})),
             /its 1 mod\./);
assert.match(readout(Object.assign({}, base, {lastZip: 'C:\\maps\\rawmap.zip', lastZipBytes: 0, lastMods: 1,
                                              lastZipError: 'a mod is not installed'})),
             /This map uses 1 mod, but rawmap\.zip was not written: a mod is not installed\./);
/* Reset to Default is enabled only while a custom save target is active. */
readout(base);
assert.equal(ids.menuRawmapKeepHere.disabled, true, 'default save path disables Reset to Default');
readout(Object.assign({}, base, {saveTarget: 'C:\\maps\\custom.json'}));
assert.equal(ids.menuRawmapKeepHere.disabled, false, 'custom save path enables Reset to Default');
assert.ok(!/RAWMAP_ARMED|willFire|loadPending|menuRawmapArm|menuRawmapReload|keeps it staged/.test(page), 'legacy rawmap staging and Open Again are gone');
console.log('rawmap_menu_test: OK');
