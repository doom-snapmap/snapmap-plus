/* Built-in asset export, the page side (mockup.html, studio.css, asset_stage_audio.js): the Export menu each
   asset class gets, the exportAsset and exportAssetFolder commands it posts, the folder action on explorer rows,
   the host's started / progress / result replies, the Workbench identity card without the modal's audition, the
   game preview stopping on a Workbench selection change, and the sound stage publishing its recording count.
   Same vm sandbox and mock host as asset_browser_test.js, with a small DOM for the menu. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const HTML = path.join(WEB, 'mockup.html');
const src = fs.readFileSync(HTML, 'utf8').replace(/\r\n/g, '\n');
const AB_SRC = fs.readFileSync(path.join(WEB, 'assets_browser.js'), 'utf8').replace(/\r\n/g, '\n');
const CSS = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8').replace(/\r\n/g, '\n');
const AUDIO = fs.readFileSync(path.join(WEB, 'asset_stage_audio.js'), 'utf8');

/* ---- every file this feature touches is pure ASCII and keeps no browser storage ---- */
for (const [name, text] of [['mockup.html', src], ['assets_browser.js', AB_SRC], ['studio.css', CSS], ['asset_stage_audio.js', AUDIO],
  ['asset_export_test.js', fs.readFileSync(__filename, 'utf8')]]) {
  const at = text.search(/[^\x00-\x7f]/);
  assert.equal(at, -1, name + ' is pure ASCII (first non-ASCII at ' + at + ')');
}
assert(!src.includes('localStorage') && !src.includes('sessionStorage') &&
  !AB_SRC.includes('localStorage') && !AB_SRC.includes('sessionStorage'), 'the page keeps no browser storage');

/* ---- a small DOM ---- */
let focused = null;
function parseSimple(sel) {
  const m = /^([a-zA-Z]+)?((?:\.[\w-]+)*)((?:\[[^\]]+\])*)$/.exec(sel.trim());
  if (!m) throw new Error('unsupported selector ' + sel);
  const classes = (m[2] || '').split('.').filter(Boolean);
  const attrs = [...(m[3] || '').matchAll(/\[([\w-]+)(?:="([^"]*)")?\]/g)].map(a => [a[1], a[2]]);
  return {tag: m[1] ? m[1].toUpperCase() : null, classes, attrs};
}
class El {
  constructor(tag) {
    this.tagName = String(tag || 'div').toUpperCase(); this.children = []; this.parentNode = null; this.attrs = {}; this.events = {};
    this.dataset = {}; this.hidden = false; this.disabled = false; this.value = ''; this.className = ''; this.title = ''; this.type = '';
    this._html = ''; this._text = ''; this.offsetWidth = 220; this.offsetHeight = 60; this.rect = null; this.scrollTop = 0;
    this.style = {setProperty(k, v) { this[k] = v; }};
  }
  set innerHTML(h) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._html = String(h); this._text = ''; }
  get innerHTML() { return this._html; }
  set textContent(t) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._html = ''; this._text = String(t); }
  get textContent() { return this._text + this._html.replace(/<[^>]*>/g, '') + this.children.map(c => c.textContent).join(''); }
  set tabIndex(v) { this.attrs.tabindex = String(v); }
  get tabIndex() { return Number(this.attrs.tabindex); }
  get classList() {
    const el = this, list = () => el.className.split(/\s+/).filter(Boolean);
    return {contains: c => list().includes(c), add: c => { if (!list().includes(c)) el.className = list().concat(c).join(' '); },
      remove: c => { el.className = list().filter(x => x !== c).join(' '); },
      toggle: (c, on) => { const has = list().includes(c); if (on === undefined ? !has : on) { if (!has) el.className = list().concat(c).join(' '); } else el.className = list().filter(x => x !== c).join(' '); }};
  }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  insertBefore(c, ref) { const i = this.children.indexOf(ref); if (i < 0) return this.appendChild(c); if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.splice(i, 0, c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); c.parentNode = null; return c; }
  setAttribute(k, v) { this.attrs[k] = String(v); if (k === 'class') this.className = String(v); }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  hasAttribute(k) { return k in this.attrs; }
  removeAttribute(k) { delete this.attrs[k]; }
  addEventListener(k, f) { (this.events[k] = this.events[k] || []).push(f); }
  fire(k, ev) { ev = Object.assign({target: this, preventDefault() { ev.prevented = true; }, stopPropagation() { ev.stopped = true; }}, ev || {}); (this.events[k] || []).forEach(f => f(ev)); return ev; }
  focus() { focused = this; doc.activeElement = this; }
  select() {}
  scrollIntoView() {}
  getBoundingClientRect() { return this.rect || {left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0}; }
  matches(sel) {
    return sel.split(',').some(one => {
      const s = parseSimple(one);
      if (s.tag && s.tag !== this.tagName) return false;
      if (!s.classes.every(c => this.classList.contains(c))) return false;
      return s.attrs.every(([k, v]) => k in this.attrs && (v === undefined || this.attrs[k] === v));
    });
  }
  closest(sel) { for (let e = this; e; e = e.parentNode) if (e.matches && e.matches(sel)) return e; return null; }
  all(pred, out = []) { for (const c of this.children) { if (pred(c)) out.push(c); c.all(pred, out); } return out; }
  querySelectorAll(sel) { return this.all(c => c.matches(sel)); }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  contains(x) { for (let e = x; e; e = e.parentNode) if (e === this) return true; return false; }
}
const fields = new Map(), docListeners = {}, winListeners = {};
const doc = {
  activeElement: null, body: new El('body'),
  getElementById(id) { if (!fields.has(id)) fields.set(id, new El('div')); return fields.get(id); },
  createElement: tag => new El(tag),
  createTextNode: t => { const e = new El('#text'); e.textContent = t; return e; },
  addEventListener(k, f) { (docListeners[k] = docListeners[k] || []).push(f); },
  querySelectorAll: () => []
};
function fireDoc(k, ev) { (docListeners[k] || []).forEach(f => f(ev)); }
function host() {
  const nodes = {}, root = new El('div');
  root.querySelector = selector => {
    const m = /^\[data-ab="(.+)"\]$/.exec(selector);
    if (!m) return null;
    if (!nodes[m[1]]) nodes[m[1]] = new El('div');
    return nodes[m[1]];
  };
  const tree = root.querySelector('[data-ab="tree"]');
  tree.querySelector = selector => selector === '.kb' ? null : new El('div');
  root.querySelector('[data-ab="srcMenu"]').hidden = true;
  root.nodes = nodes;
  return root;
}

/* ---- the page sandbox ---- */
const sent = [], notices = [], timers = new Map();
let clock = 0, closeMenusCalls = 0;
const sandbox = vm.createContext({
  window: {addEventListener(k, f) { (winListeners[k] = winListeners[k] || []).push(f); }, innerWidth: 1280, innerHeight: 800},
  document: doc, console, Date, EMPTY_ASSETS: 'Pick an asset', primaryEid: 1, loadedEid: 1,
  loaded: {classname: 'idProp_Physics'}, inheritItems: null, classItems: [], inheritsRequested: true, inheritCombo: null,
  dialogs: {open(el) { el.open = true; }, close(el) { el.open = false; }, isOpen(el) { return !!el.open; }},
  queueSplitConstrain() {}, entityIdString: () => '', acClose() {}, syncModsInterest() {},
  declLanguage: {naturalize: s => s}, scriptNoteRefresh() {}, refreshDecl() {}, refreshEntityProps() {}, requestDesc() {},
  iconSvg: name => '<svg class="ui-icon"><use href="#icon-' + name + '"></use></svg>',
  toast: (s, k) => notices.push([s, k]), post: m => sent.push(m), clearInterval() {},
  closeMenus() { closeMenusCalls++; },
  configSet: (key, value) => sent.push({cmd: 'configSet', key, valueJson: JSON.stringify(value)}),
  setTimeout(fn) { timers.set(++clock, fn); return clock; }, clearTimeout(id) { timers.delete(id); },
  requestAnimationFrame: fn => fn()
});
const ENT_SRC = fs.readFileSync(path.join(WEB, 'entities_editor.js'), 'utf8').replace(/\r\n/g, '\n');
vm.runInContext(fs.readFileSync(path.join(WEB, 'page_keys.js'), 'utf8'), sandbox);
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(AB_SRC, sandbox);
function include(from, until, fromSrc) {
  const text = fromSrc || src;
  const a = text.indexOf(from), b = text.indexOf(until, a);
  assert(a >= 0 && b > a, 'slice ' + from);
  vm.runInContext(text.slice(a, b), sandbox);
}
include('  function emptyStateHtml(', '  function hideEditor(');
include('  function showState(', '  function requestDesc(', ENT_SRC);
include('  function curState(', '  function doRevert(', ENT_SRC);
include('  function onMessage(d)', '  // ---- end onMessage ----');
const drain = () => JSON.parse(JSON.stringify(sent.splice(0)));   /* plain objects of this realm */
const tab = sandbox.abMount(host(), 'tab'), modal = sandbox.abMount(host(), 'modal');
sandbox.abTabMount = tab; sandbox.abModalMount = modal;
const F = 0x100, C = 0x200;
function trigger(attr, rect) {
  const b = new El('button');
  b.setAttribute(attr, '1');
  b.setAttribute('aria-expanded', 'false');
  b.rect = rect;
  return b;
}
const menu = () => sandbox.abExportMenuEl;
const items = () => menu().children.filter(c => c.getAttribute('role') === 'menuitem');
const labels = () => items().map(b => b.textContent);
function pick(label) {
  const b = items().find(i => i.textContent === label);
  assert(b, 'menu item ' + label + ' in ' + JSON.stringify(labels()));
  menu().fire('click', {target: b});
}
function footClick(t, detail) { tab.el('foot').fire('click', {target: t, detail: detail === undefined ? 1 : detail}); }
function treeClick(m, row, t, detail) {
  const target = {matches: () => false, closest: s => s === '[data-row]' ? {dataset: {row: row.index}} : s === '[data-ab-export-folder]' ? t : null};
  m.el('tree').fire('click', {target, detail: detail === undefined ? 1 : detail});
}
function clickRow(m, row) {
  m.el('tree').fire('click', {target: {matches: () => false, closest: s => s === '[data-row]' ? {dataset: {row: row.index}} : null}});
}
function receive(type, d) { sandbox.abFetchNames(type); sandbox.onAssetList(Object.assign({assetKind: sandbox.abType(type).kind}, d)); }
function rowOf(m, kind, type, p) { return m.rows.find(r => r.kind === kind && r.type === type && (p === undefined || r.path === p)); }

/* ---- 1. The menu per asset class (a pure function) ---- */
const RAW = ['raw', 'Export Raw archive file'];
const GLB = [['glb', 'Export GLB (Blender, exact names)'], ['obj', 'Export OBJ + MTL...'], RAW];
const TEX = [['png', 'Export PNG'], ['channels', 'Export All Channels + Decl...'], RAW];
const PNG = [['png', 'Export PNG'], RAW];
const DECL = [['decl', 'Export Decl (.decl)'], RAW];
/* A skeleton row is an md6skl or an articulatedFigure decl; OBJ carries no joints. */
const SKEL = [['glb', 'Export GLB (Blender, exact names)'], ['decl', 'Export Decl (.decl)'], RAW];
const expected = {model: GLB, module: GLB, bmodel: GLB, clipmodel: GLB, skeleton: SKEL, material: TEX, decal: TEX,
  image: PNG, light: PNG, icon: PNG, font: PNG, swf: PNG, video: [RAW]};
for (const t of ['animation', 'skin', 'env', 'fx', 'particle', 'ribbon', 'flare', 'ebolt']) expected[t] = DECL;
for (const t of sandbox.AB_TYPES) if (t.group === 'gameplay' && !expected[t.id]) expected[t.id] = DECL;
const plain = list => Array.from(list, it => [it.format, it.label]);
for (const t of sandbox.AB_TYPES) {
  if (t.id === 'sound') continue;
  assert(expected[t.id], 'every catalog has an Export menu: ' + t.id);
  assert.deepEqual(plain(sandbox.abExportItems(t.id)), expected[t.id], 'menu for ' + t.id);
  assert.deepEqual(plain(sandbox.abExportItems(t.id, {variants: 5})), expected[t.id], 'a variant count changes only sounds: ' + t.id);
}
assert.deepEqual(plain(sandbox.abExportItems('sound')), [['wav', 'Export WAV'], ['raw', 'Export Raw (.wem)']]);
assert.deepEqual(plain(sandbox.abExportItems('sound', {variants: 1})), [['wav', 'Export WAV'], ['raw', 'Export Raw (.wem)']]);
assert.deepEqual(plain(sandbox.abExportItems('sound', {variants: 2})),
  [['wav', 'Export WAV'], ['wav_all', 'Export All Variants (WAV)...'], ['raw', 'Export Raw (.wem)']]);
/* Labels ending in "..." are exactly the folder-picker formats. */
const allItems = sandbox.AB_TYPES.flatMap(t => plain(sandbox.abExportItems(t.id, {variants: 3})));
for (const [format, label] of allItems)
  assert.equal(/\.\.\.$/.test(label), ['obj', 'channels', 'wav_all'].includes(format), 'folder formats end in "...": ' + label);

/* ---- 2. The footer's Export control: tab mode only, next to Copy path, never a second primary ---- */
receive('model', {names: 'models/crate.lwo\nmodels/shared.lwo', campaignNames: 'models/boss.lwo'});
sandbox.abSelect(tab, 'models/crate.lwo', 'model');
let foot = tab.el('foot').innerHTML;
const exportBtn = '<button type="button" class="btn icon icon-button ab-export-btn" data-ab-export="1" title="Export..."'
  + ' aria-label="Export" aria-haspopup="menu" aria-expanded="false"><svg class="ui-icon"><use href="#icon-upload"></use></svg></button>';
assert(foot.includes(exportBtn), 'the footer carries the Export control: ' + foot);
assert(foot.indexOf('title="Copy path"') < foot.indexOf('data-ab-export') && foot.indexOf('data-ab-export') < foot.indexOf('ab-split-btn'),
  'Export sits after Copy path and before the split map action');
assert.equal((foot.match(/class="ab-split-btn"/g) || []).length, 1, 'one split primary map action group');
assert(src.includes('id="icon-upload"') && src.includes('id="icon-repeat"'), 'the sprite has the upload and repeat icons');
assert(!sandbox.abDefaultFooter(Object.assign({}, modal, {sel: 'models/crate.lwo', type: 'model'})).includes('data-ab-export'),
  'the Entities-tab modal picker has no Export');
sandbox.abSelect(modal, 'models/crate.lwo', 'model');
assert(!modal.el('insp').innerHTML.includes('data-ab-export'), 'nor does its inspector');
sandbox.abClearSelection(modal);
sandbox.abActive = tab;

/* ---- 3. Opening the menu and posting exportAsset ---- */
drain();
let fb = trigger('data-ab-export', {left: 100, top: 500, right: 128, bottom: 528});
footClick(fb);
assert.equal(menu().hidden, false, 'Export opens the menu');
assert.equal(menu().parentNode, doc.body, 'the menu sits on the page body, outside the sticky footer');
assert(menu().classList.contains('menu-popup') && menu().classList.contains('ab-export-menu'));
assert.equal(menu().getAttribute('role'), 'menu');
assert.equal(menu().getAttribute('aria-label'), 'Export');
assert.deepEqual(labels(), expected.model.map(x => x[1]));
assert(items().every(b => b.tagName === 'BUTTON' && b.type === 'button' && b.title), 'items are titled buttons');
assert.equal(fb.getAttribute('aria-expanded'), 'true');
assert.equal(menu().style.top, (500 - 60 - 4) + 'px', 'it opens upward from the footer');
assert.equal(menu().style.left, '100px');
assert(closeMenusCalls > 0, 'opening closes the page\'s other menus');
pick('Export GLB (Blender, exact names)');
assert.deepEqual(drain(), [{cmd: 'exportAsset', type: 'model', name: 'models/crate.lwo', assetKind: 2 | F, format: 'glb'}]);
assert.equal(menu().hidden, true, 'picking closes the menu');
assert.equal(fb.getAttribute('aria-expanded'), 'false');
assert.equal(focused, fb, 'focus returns to Export');
footClick(fb); pick('Export OBJ + MTL...');
footClick(fb); pick('Export Raw archive file');
assert.deepEqual(drain().map(x => x.format), ['obj', 'raw']);

/* A Campaign row carries the Campaign flag, as the Workbench reads it. */
sandbox.abSelect(tab, 'models/boss.lwo', 'model');
assert.equal(sandbox.abStageSelection(tab).assetKind, 2 | C);
drain();
footClick(fb); pick('Export GLB (Blender, exact names)');
assert.deepEqual(drain(), [{cmd: 'exportAsset', type: 'model', name: 'models/boss.lwo', assetKind: 2 | C, format: 'glb'}]);

/* Toggle, Escape, outside press, keyboard opening and arrow keys. */
footClick(fb); assert.equal(menu().hidden, false);
footClick(fb); assert.equal(menu().hidden, true, 'Export again closes it');
footClick(fb, 0);
assert.equal(focused, items()[0], 'Enter or Space opens with the first item focused');
let ev = menu().fire('keydown', {key: 'ArrowDown', target: focused});
assert(ev.prevented && focused === items()[1], 'ArrowDown moves to the next item');
menu().fire('keydown', {key: 'End', target: focused}); assert.equal(focused, items()[2]);
menu().fire('keydown', {key: 'ArrowDown', target: focused}); assert.equal(focused, items()[0], 'arrows wrap');
ev = menu().fire('keydown', {key: 'Escape', target: focused});
assert(ev.prevented && menu().hidden && focused === fb, 'Escape closes and returns focus');
tab.el('foot').fire('keydown', {key: 'ArrowDown', target: fb});
assert(!menu().hidden && focused === items()[0], 'ArrowDown on Export opens the menu');
fireDoc('pointerdown', {target: items()[1]});
assert.equal(menu().hidden, false, 'a press inside the menu keeps it open');
fireDoc('pointerdown', {target: new El('div')});
assert.equal(menu().hidden, true, 'a press outside closes it');
footClick(fb);
menu().hidden = true;                                       /* the page's closeMenus() hides every .menu-popup */
footClick(fb);
assert.equal(menu().hidden, false, 'a menu hidden by another menu reopens on the next click');
footClick(fb);
footClick(fb);
const gone = fb;
gone.isConnected = false;                                  /* the drawer re-rendered under the open menu */
const fresh = trigger('data-ab-export');
tab.el('foot').querySelector = sel => sel === '[data-ab-export]' ? fresh : null;
pick('Export Raw archive file');
assert.equal(focused, fresh, 'focus goes to the re-rendered Export button');
gone.isConnected = undefined;
drain();
footClick(fb);
sandbox.abSelect(tab, 'models/shared.lwo', 'model');
assert.equal(menu().hidden, true, 'a new selection closes a menu that named the old asset');
drain();

/* Sounds: the recording count and the recording on screen come from the stage's Apply state. */
let stageState = {variants: 3, variant: 2};
sandbox.assetsWorkbench.registerStage('snd-export-test', {types: ['sound'], priority: 50,
  mountStage(canvas, transport, ctx) { ctx.setApplyState(stageState); }});
receive('sound', {names: 'Play_One\nPlay_Two', campaignNames: 'Play_Camp'});
sandbox.abSelect(tab, 'Play_One', 'sound');
footClick(fb);
assert.deepEqual(labels(), ['Export WAV', 'Export All Variants (WAV)...', 'Export Raw (.wem)']);
pick('Export WAV');
footClick(fb); pick('Export All Variants (WAV)...');
footClick(fb); pick('Export Raw (.wem)');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAsset'), [
  {cmd: 'exportAsset', type: 'sound', name: 'Play_One', assetKind: 3 | F, format: 'wav', variant: 2},
  {cmd: 'exportAsset', type: 'sound', name: 'Play_One', assetKind: 3 | F, format: 'wav_all', variant: 2},
  {cmd: 'exportAsset', type: 'sound', name: 'Play_One', assetKind: 3 | F, format: 'raw', variant: 2}]);
stageState = {variants: 1, variant: 0};
sandbox.abSelect(tab, 'Play_Camp', 'sound');
footClick(fb);
assert.deepEqual(labels(), ['Export WAV', 'Export Raw (.wem)'], 'one recording: no All Variants');
pick('Export WAV');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAsset'),
  [{cmd: 'exportAsset', type: 'sound', name: 'Play_Camp', assetKind: 3 | C, format: 'wav', variant: 0}]);
stageState = {};
sandbox.abSelect(tab, 'Play_Two', 'sound');
footClick(fb); pick('Export WAV');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAsset'),
  [{cmd: 'exportAsset', type: 'sound', name: 'Play_Two', assetKind: 3 | F, format: 'wav', variant: 0}],
  'no stage variant: variant 0');
assert(sandbox.assetsWorkbench.unregisterStage('snd-export-test'));

/* A declaration and a material. */
sandbox.abSelect(tab, 'weapons/shotgun', 'weapon');
footClick(fb);
assert.deepEqual(labels(), ['Export Decl (.decl)', 'Export Raw archive file']);
pick('Export Decl (.decl)');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAsset'),
  [{cmd: 'exportAsset', type: 'weapon', name: 'weapons/shotgun', assetKind: 18 | F, format: 'decl'}]);
sandbox.abSelect(tab, 'textures/shop/floor', 'material');
footClick(fb); pick('Export All Channels + Decl...');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAsset'),
  [{cmd: 'exportAsset', type: 'material', name: 'textures/shop/floor', assetKind: 0 | F, format: 'channels'}]);

/* ---- 4. The explorer's folder action ---- */
receive('material', {names: 'textures/shop/floor\ntextures/shop/wall', campaignNames: 'textures/foundry/steel'});
clickRow(tab, rowOf(tab, 'category', 'material'));
clickRow(tab, rowOf(tab, 'folder', 'material', 'textures'));
const shop = rowOf(tab, 'folder', 'material', 'textures/shop'), matRoot = rowOf(tab, 'category', 'material');
assert(shop && matRoot);
const quick = '<button type="button" class="icon-button ab-quick ab-export-quick" tabindex="-1" data-ab-export-folder="1"'
  + ' aria-haspopup="menu" aria-expanded="false" aria-label="Export folder" title="Export folder...">'
  + '<svg class="ui-icon"><use href="#icon-upload"></use></svg></button>';
assert(sandbox.abRenderRow(tab, matRoot, '').includes(quick), 'a category root has the folder action');
assert(sandbox.abRenderRow(tab, shop, '').includes(quick), 'a subfolder has the folder action');
assert(!sandbox.abRenderRow(tab, rowOf(tab, 'category', 'pinned'), '').includes('data-ab-export-folder'), 'Favorites has none');
const groupRow = tab.rows.find(r => r.kind === 'group');
assert(groupRow && !sandbox.abRenderRow(tab, groupRow, '').includes('data-ab-export-folder'), 'Gameplay & Logic has none');
clickRow(tab, shop);
const fileRow = rowOf(tab, 'file', 'material', 'textures/shop/floor');
assert(fileRow && !sandbox.abRenderRow(tab, fileRow, '').includes('data-ab-export-folder'), 'asset rows keep their own actions');
assert(!modal.rows.some(r => sandbox.abRenderRow(modal, r, '').includes('data-ab-export-folder')), 'the modal has no folder action');
clickRow(tab, tab.rows.find(r => r.kind === 'group'));
const ammoRoot = rowOf(tab, 'category', 'ammo');
assert(ammoRoot && sandbox.abRenderRow(tab, ammoRoot, '').includes('data-ab-export-folder'), 'categories inside the folder have it');

/* Clicking it opens the two-item menu and never toggles, selects or re-renders the row. */
const selBefore = [tab.type, tab.sel], openBefore = [...tab.open].sort(), shopNow = rowOf(tab, 'folder', 'material', 'textures/shop'), expandedBefore = shopNow.expanded;
drain();
const qb = trigger('data-ab-export-folder', {left: 200, top: 100, right: 220, bottom: 120});
treeClick(tab, shopNow, qb);
assert.equal(menu().hidden, false);
assert.equal(menu().getAttribute('aria-label'), 'Export folder');
assert.deepEqual(labels(), ['Export folder (Converted: PNG / GLB / WAV / Decl)...', 'Export folder (Raw archive files)...']);
assert.equal(menu().style.top, '122px', 'it opens below the row');
assert.deepEqual([tab.type, tab.sel], selBefore, 'the selection is unchanged');
assert.deepEqual([...tab.open].sort(), openBefore, 'the folder did not toggle');
assert.equal(rowOf(tab, 'folder', 'material', 'textures/shop').expanded, expandedBefore);
assert.deepEqual(drain(), [], 'opening posts nothing');
pick('Export folder (Converted: PNG / GLB / WAV / Decl)...');
assert.deepEqual(drain(), [{cmd: 'exportAssetFolder', type: 'material', assetKind: 0, prefix: 'textures/shop', mode: 'converted'}]);
treeClick(tab, rowOf(tab, 'category', 'material'), qb); pick('Export folder (Raw archive files)...');
assert.deepEqual(drain(), [{cmd: 'exportAssetFolder', type: 'material', assetKind: 0, prefix: '', mode: 'raw'}], 'a category root: prefix ""');
treeClick(tab, rowOf(tab, 'category', 'ammo'), qb); pick('Export folder (Raw archive files)...');
assert.deepEqual(drain(), [{cmd: 'exportAssetFolder', type: 'ammo', assetKind: 28, prefix: '', mode: 'raw'}]);
/* The explorer's source filter picks the flag. */
function setSource(m, s) {
  const b = new El('button'); b.dataset.src = s; b.setAttribute('data-src', s);
  m.el('srcMenu').fire('click', {target: b});
}
setSource(tab, 'snapmap');
clickRow(tab, rowOf(tab, 'category', 'material'));
if (!rowOf(tab, 'category', 'material').expanded) clickRow(tab, rowOf(tab, 'category', 'material'));
if (!rowOf(tab, 'folder', 'material', 'textures').expanded) clickRow(tab, rowOf(tab, 'folder', 'material', 'textures'));
treeClick(tab, rowOf(tab, 'folder', 'material', 'textures/shop'), qb); pick('Export folder (Converted: PNG / GLB / WAV / Decl)...');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAssetFolder'),
  [{cmd: 'exportAssetFolder', type: 'material', assetKind: 0 | F, prefix: 'textures/shop', mode: 'converted'}]);
setSource(tab, 'campaign');
if (!rowOf(tab, 'folder', 'material', 'textures').expanded) clickRow(tab, rowOf(tab, 'folder', 'material', 'textures'));
treeClick(tab, rowOf(tab, 'folder', 'material', 'textures/foundry'), qb); pick('Export folder (Raw archive files)...');
assert.deepEqual(drain().filter(x => x.cmd === 'exportAssetFolder'),
  [{cmd: 'exportAssetFolder', type: 'material', assetKind: 0 | C, prefix: 'textures/foundry', mode: 'raw'}]);
setSource(tab, 'all');
/* Cross-platform textures are a list, not a folder; soundbank folders are not name prefixes. */
tab.xplat = true;
assert(!sandbox.abExportFolderOk(tab, rowOf(tab, 'category', 'material') || {kind: 'category', type: 'material'}));
tab.xplat = false;
sandbox.abSndBank = {'play_one': 'BankA'};
assert(sandbox.abExportFolderOk(tab, {kind: 'category', type: 'sound', path: ''}), 'the Sounds root exports');
assert(!sandbox.abExportFolderOk(tab, {kind: 'folder', type: 'sound', path: 'BankA'}), 'a soundbank folder does not');
sandbox.abSndBank = null;
assert(sandbox.abExportFolderOk(tab, {kind: 'folder', type: 'sound', path: 'sfx'}), 'path folders of sounds do');

/* No listener leaks: one menu, its listeners added once, whatever the tree does. */
const counts = () => [menu().events.click.length, menu().events.keydown.length, docListeners.pointerdown.length,
  docListeners.scroll.length, winListeners.resize.length];
const before = counts();
for (let i = 0; i < 5; i++) {
  sandbox.abRenderTree(tab);
  treeClick(tab, rowOf(tab, 'category', 'material'), qb);
  fireDoc('scroll', {target: tab.el('tree')});
  assert.equal(menu().hidden, true, 'scrolling closes the folder menu');
  footClick(fb); footClick(fb);
}
assert.deepEqual(counts(), before, 'no listeners accumulate');
assert.deepEqual(before.slice(0, 2), [1, 1]);
assert.equal(doc.body.children.filter(c => c.classList.contains('ab-export-menu')).length, 1, 'one menu element');
drain();

/* ---- 5. Host replies ---- */
const status = tab.el('pvstatus');
notices.length = 0;
sandbox.onMessage({kind: 'exportAssetStarted', op: 'asset', message: 'Choose where to save the file.'});
assert.deepEqual(notices, [['Choose where to save the file.', undefined]], 'started: a neutral toast');
sandbox.onMessage({kind: 'exportAssetResult', op: 'asset', ok: true, message: 'Saved crate.glb.', path: 'C:\\x\\crate.glb', exported: 1, failed: 0});
assert.deepEqual(notices.at(-1), ['Saved crate.glb.', 'ok']);
notices.length = 0;
sandbox.onMessage({kind: 'exportAssetStarted', op: 'folder', message: 'Exporting 12 assets.'});
assert.deepEqual(notices, [['Exporting 12 assets.', undefined]]);
assert.equal(status.textContent, 'Exporting...');
sandbox.onMessage({kind: 'exportAssetProgress', op: 'folder', done: 3, total: 12});
assert.equal(status.textContent, 'Exporting 3 of 12...');
sandbox.onMessage({kind: 'exportAssetProgress', op: 'folder', done: 4, total: 12});
assert.equal(status.textContent, 'Exporting 4 of 12...');
assert.equal(notices.length, 1, 'progress stays in the status line, not in toasts');
sandbox.onMessage({kind: 'exportAssetResult', op: 'folder', ok: true, message: 'Exported 10 of 12; 2 failed.', exported: 10, skipped: 0, failed: 2,
  total: 12, errors: [{name: 'a', why: 'b'}]});
assert.deepEqual(notices.at(-1), ['Exported 10 of 12; 2 failed.', 'warn']);
assert.equal(status.textContent, '', 'the result clears the status');
sandbox.onMessage({kind: 'exportAssetResult', op: 'asset', ok: false, message: 'This asset has no mesh to export.'});
assert.deepEqual(notices.at(-1), ['This asset has no mesh to export.', 'err']);
notices.length = 0;
sandbox.onMessage({kind: 'exportAssetStarted', op: 'folder', message: ''});
assert.equal(notices.length, 0, 'an empty started message is not toasted');
sandbox.onMessage({kind: 'exportAssetProgress', op: 'folder', done: 1, total: 4});
sandbox.onMessage({kind: 'exportAssetResult', op: 'folder', ok: false, cancelled: true, message: 'Cancelled.'});
assert.equal(notices.length, 0, 'a cancelled export says nothing');
assert.equal(status.textContent, '');
/* The status line is shared with the preview: a result clears only its own text. */
sandbox.onMessage({kind: 'exportAssetProgress', op: 'folder', done: 1, total: 4});
status.textContent = 'decoding...';
sandbox.onMessage({kind: 'exportAssetResult', op: 'folder', ok: true, message: 'Done.', failed: 0});
assert.equal(status.textContent, 'decoding...');
status.textContent = '';
/* Host text never becomes markup. */
const evil = '<img src=x onerror="alert(1)"> & <b>bold</b>';
notices.length = 0;
sandbox.onMessage({kind: 'exportAssetStarted', op: 'folder', message: evil});
sandbox.onMessage({kind: 'exportAssetResult', op: 'folder', ok: true, message: evil, failed: 0});
assert.deepEqual(notices, [[evil, undefined], [evil, 'ok']], 'messages reach the toast as plain text');
const toastFn = src.slice(src.indexOf('  function toast(text, kind)'), src.indexOf('  function toast(text, kind)') + 400);
assert(/msg\.textContent = text;/.test(toastFn) && !/innerHTML\s*=\s*text/.test(toastFn), 'the toast renders text, not HTML');
const htmlNodes = [tab, modal].flatMap(m => Object.values(m.host.nodes)).concat([menu(), doc.body]);
assert(htmlNodes.every(n => !n.innerHTML.includes('<img src=x')), 'no host text in any innerHTML');
/* Without the tab's status line, progress is one toast every few seconds at most. */
sandbox.abTabMount = null;
notices.length = 0;
for (let i = 1; i <= 5; i++) sandbox.onMessage({kind: 'exportAssetProgress', op: 'folder', done: i, total: 5});
assert.deepEqual(notices, [['Exporting 1 of 5...', undefined]]);
sandbox.onMessage({kind: 'exportAssetResult', op: 'folder', ok: true, message: 'Done.', failed: 0});
sandbox.abTabMount = tab;

/* ---- 6. The identity card: no audition block in the Workbench, the modal keeps it ---- */
sandbox.abSelect(tab, 'Play_One', 'sound');
assert(!tab.el('insp').innerHTML.includes('ab-audition'), 'the Workbench drawer shows no audition block');
assert(!sandbox.abIdentity(tab, sandbox.abType('sound')).includes('ab-audition'));
sandbox.abSelect(modal, 'Play_One', 'sound');
assert(modal.el('insp').innerHTML.includes('class="ab-audition') && modal.el('insp').innerHTML.includes('data-ab-audition'),
  'the modal keeps its audition block');
assert(!/\.ab-workbench \.ab-summary \.ab-audition/.test(CSS), 'the CSS workaround that hid it is gone');

/* ---- 7. A Workbench selection change stops a game-side preview; the modal's audition is untouched ---- */
drain();
sandbox.abAudition('Play_One');                         /* the modal's Play button */
assert.equal(sandbox.abSoundPlaying, 'Play_One');
sandbox.abRefreshInspectors();
sandbox.abRenderInsp(tab);
assert.equal(sandbox.abSoundPlaying, 'Play_One', 're-rendering the tab does not stop the modal\'s preview');
assert(!drain().some(x => x.cmd === 'soundPreview' && x.name === ''));
sandbox.abClearSelection(modal);
sandbox.abActive = tab;
/* The audio stage's Play in game: the host confirms, the page mirrors the one audition slot. */
sandbox.onMessage({kind: 'soundPreviewResult', playing: true, name: 'Play_One', reason: ''});
assert.equal(sandbox.abSoundPlaying, 'Play_One');
drain();
sandbox.abSelect(tab, 'Play_Two', 'sound');
assert.deepEqual(drain().filter(x => x.cmd === 'soundPreview'), [{cmd: 'soundPreview', name: ''}], 'selecting another asset stops it');
assert.equal(sandbox.abSoundPlaying, null);
sandbox.onMessage({kind: 'soundPreviewResult', playing: true, name: 'Play_Two', reason: ''});
drain();
sandbox.abSelect(tab, 'Play_Two', 'sound');            /* the same asset again */
assert(!drain().some(x => x.cmd === 'soundPreview'), 'the same selection keeps playing');
sandbox.abClearSelection(tab);
assert.deepEqual(drain().filter(x => x.cmd === 'soundPreview'), [{cmd: 'soundPreview', name: ''}], 'clearing the selection stops it');
/* While the Entities-tab picker is open, a tab re-filter never stops the picker's own preview. */
const amOverlay = doc.getElementById('assetModal');
amOverlay.open = true;
sandbox.abAudition('Play_One');
sandbox.abSelect(tab, 'Play_Two', 'sound');
assert.equal(sandbox.abSoundPlaying, 'Play_One');
amOverlay.open = false;
sandbox.abAuditionStop();
drain();

/* ---- 8. The CSS block ---- */
const head = '/* Asset Workbench: export */';
const start = CSS.indexOf(head);
assert(start > CSS.indexOf('.ab-decl-text:focus-visible') && start < CSS.indexOf('/* Asset Workbench stage:'),
  'the export block sits with the Asset Workbench rules, before the stage blocks');
assert.equal(CSS.split(head).length, 2, 'one export block');
const block = CSS.slice(start + head.length, CSS.indexOf('/* Asset Workbench stage:', start));
assert(!/#[0-9a-f]{3,8}\b|rgba?\(/i.test(block), 'tokens only, no colours');
for (const v of block.match(/var\(--[\w-]+\)/g) || [])
  assert(/var\(--(bg|chrome|panel|panel2|border|border2|text|muted|accent|accentText|sel|selText|link|field|danger|ok|warnBg|warnText|infoText|dangerText)\)/.test(v), 'unknown token ' + v);
for (const rule of block.match(/[^{}]+\{/g) || [])
  for (const sel of rule.slice(0, -1).split(','))
    assert(/\.ab-export-/.test(sel), 'export selector carries the .ab-export- prefix: ' + sel.trim());
assert(/\.menu-popup\.ab-export-menu \{[^}]*position: fixed/.test(block), 'the menu is fixed so the footer cannot clip it');

/* ---- 9. The audio stage publishes the recording count and the recording on screen ---- */
{
  class AEl extends El {}
  class ACanvas extends AEl {
    constructor() { super('canvas'); this.clientWidth = 600; this.clientHeight = 200; this.width = 0; this.height = 0; }
    getContext() {
      return {setTransform() {}, clearRect() {}, fillRect() {}, strokeRect() {}, fillText() {}, measureText: s => ({width: s.length * 6}),
        fillStyle: '', strokeStyle: '', lineWidth: 1, globalAlpha: 1, font: '', textBaseline: ''};
    }
    getBoundingClientRect() { return {left: 0, width: this.clientWidth}; }
  }
  const adoc = {createElement: tag => tag === 'canvas' ? new ACanvas() : new AEl(tag),
    createTextNode: t => { const e = new AEl('#text'); e.textContent = t; return e; }};
  const asent = [], states = [];
  const actx = vm.createContext({document: adoc, console, Uint8Array, DataView, Float32Array, atob: s => Buffer.from(s, 'base64').toString('binary'),
    getComputedStyle: () => ({getPropertyValue: () => '', fontFamily: '"Segoe UI"'}), setTimeout: () => 0, clearTimeout() {},
    window: {requestAnimationFrame: () => 0, cancelAnimationFrame() {}, performance: {now: () => 0}}});
  vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), actx);
  vm.runInContext(AUDIO, actx);
  const W = vm.runInContext('assetsWorkbench', actx);
  const hosts = {toolbar: new AEl('div'), canvas: new AEl('div'), transport: new AEl('div')};
  const wb = W.createWorkbench({hosts, helpers: {post: m => asent.push(m), setApplyState: s => states.push(s),
    iconSvg: n => '<svg class="ui-icon"><use href="#icon-' + n + '"></use></svg>', renderDefaultFooter: () => ''}});
  assert.equal(wb.show({type: 'sound', path: 'play_x', kind: 3, assetKind: 3 | F, source: 'snapmap', label: 'play_x', typeLabel: 'Sounds'}), true);
  assert.equal(wb.current().id, 'audio');
  const info = asent.find(m => m.action === 'info');
  const v = i => ({index: i, wemId: i + 1, codec: 'PCM', stream: 'bank', container: 'b.bnk', bytes: 100, volume: null, pitch: null, loop: null});
  wb.dispatch({kind: 'assetResult', id: info.id, op: 'inspect', ok: true, data: {name: 'play_x', event: 'Play_X', found: true, isDecl: false,
    pick: 'random', variantTotal: 3, variants: [v(0), v(1), v(2)], banks: ['b.bnk'], catalog: null, target: null, attenuation: null}});
  assert.deepEqual(JSON.parse(JSON.stringify(wb.getApplyState())), {variants: 3, variant: 0}, 'info publishes the count');
  assert.equal(states.length, 1, 'published once, not again for the first waveform');
  const select = hosts.toolbar.children.find(c => c.classList.contains('ab-audio-variant'));
  assert(select && select.classList.contains('combo'), 'variant picker uses the Entities combo style');
  select.value = '2'; select.fire('change');
  assert.deepEqual(JSON.parse(JSON.stringify(wb.getApplyState())), {variants: 3, variant: 2}, 'switching recordings updates the variant');
  select.value = 'auto'; select.fire('change');
  assert.equal(wb.getApplyState().variant, 0);
  wb.show(null);
  assert.deepEqual(JSON.parse(JSON.stringify(wb.getApplyState())), {}, 'unmount clears it');
  /* A sound with no recordings says so: count 0, variant 0. */
  states.length = 0;
  wb.show({type: 'sound', path: 'play_y', kind: 3, assetKind: 3 | F, source: 'snapmap', label: 'play_y', typeLabel: 'Sounds'});
  const info2 = asent.filter(m => m.action === 'info').at(-1);
  wb.dispatch({kind: 'assetResult', id: info2.id, op: 'inspect', ok: true, data: {name: 'play_y', event: 'Play_Y', found: true, isDecl: false,
    pick: 'none', variantTotal: 0, variants: [], banks: [], catalog: null, target: null, attenuation: null, actions: 1}});
  assert.deepEqual(JSON.parse(JSON.stringify(wb.getApplyState())), {variants: 0, variant: 0});
}

/* ---- 8. Split primary map-action caret menu & Copy menu ---- */
{
  sandbox.abSelect(tab, 'models/crate.lwo', 'model');
  drain();
  const mb = trigger('data-ab-map-menu', {left: 260, top: 500, right: 286, bottom: 528});
  footClick(mb);
  assert.equal(menu().hidden, false, 'map caret opens the split menu');
  assert.equal(menu().getAttribute('aria-label'), 'Map actions');
  assert.deepEqual(labels(), ['Place in map', 'Apply to entity 1']);
  assert.equal(items()[0].disabled, false);
  assert.equal(items()[1].disabled, true, 'Apply item is disabled when entity is not ready/dirty');
  footClick(mb);
  assert.equal(menu().hidden, true, 'clicking caret again closes it');
}

console.log('asset_export_test: export menu, folder export, host replies, identity card, audition stop and variant count passed');
