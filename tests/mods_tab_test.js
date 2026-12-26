/* The Mods tab (mods_tab.js): the payload model (v4), the two row states, the list's groups, the details sections,
   each state of a mod and the open map and its one action, the vocabulary rule over every text a player reads, the map
   modal and its dry-run confirmations, the Files view, the Settings menu's scripts setting, and the page and host
   contract. tests/fixtures/mods_tab_payload_v4.json is the document the backend writes (its keys are checked by
   modui_test.c) and the browser preview's sample data. A minimal DOM stands in for the browser. Pure ASCII. */
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const root = path.join(__dirname, '..');
const web = path.join(root, 'src', 'ui', 'webview');
const modsTab = require(path.join(web, 'mods_tab.js'));
const v4 = JSON.parse(fs.readFileSync(path.join(__dirname, 'fixtures', 'mods_tab_payload_v4.json'), 'utf8'));
const html = fs.readFileSync(path.join(web, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const standin = fs.readFileSync(path.join(web, 'preview_standin.js'), 'utf8').replace(/\r\n/g, '\n');
const source = fs.readFileSync(path.join(web, 'mods_tab.js'), 'utf8');
const hostFixture = require('./host_fixture.js');
const host = hostFixture.readHostSources();
const iface = fs.readFileSync(path.join(root, 'src', 'common', 'snapmap_plus_iface.h'), 'utf8').replace(/\r\n/g, '\n');
/* The host reads a page request's route, action and argument through mods_message.h, which holds its action table. */
const hostMessage = fs.readFileSync(path.join(web, 'mods_message.h'), 'utf8').replace(/\r\n/g, '\n');
const css = fs.readFileSync(path.join(web, 'studio.css'), 'utf8').replace(/\r\n/g, '\n');
const docs = fs.readFileSync(path.join(root, 'docs', 'webview-ui.md'), 'utf8').replace(/\r\n/g, '\n');
let passed = 0;
function test(name, fn) {
  try { fn(); } catch (e) { e.message = name + ': ' + e.message; throw e; }
  passed++;
}
const clone = v => JSON.parse(JSON.stringify(v));

/* ---- a minimal DOM ---------------------------------------------------------------------------- */
let activeElement = null;
class FakeNode {
  constructor(tag) {
    this.tagName = tag; this.children = []; this.parentNode = null; this.attrs = {}; this.style = {};
    this.listeners = {}; this.text = ''; this.className = ''; this.scrollTop = 0; this.clientHeight = 0;
    this.disabled = false; this.title = ''; this.value = ''; this.scrolledIntoView = 0; this.type = ''; this.id = '';
  }
  get firstChild() { return this.children[0] || null; }
  after(node) {
    const siblings = this.parentNode.children;
    siblings.splice(siblings.indexOf(this) + 1, 0, node);
    node.parentNode = this.parentNode;
  }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } return c; }
  set textContent(v) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this.text = String(v); }
  get textContent() { return [this.text].concat(this.children.map(c => c.textContent)).filter(Boolean).join(' '); }
  set innerHTML(v) { throw new Error('mods_tab.js must not write innerHTML'); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attrs, k) ? this.attrs[k] : null; }
  addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); }
  dispatch(t, extra) {
    const e = Object.assign({type: t, target: this, defaultPrevented: false, preventDefault() { this.defaultPrevented = true; }, stopPropagation() {}}, extra || {});
    (this.listeners[t] || []).forEach(f => f.call(this, e));
    return e;
  }
  click() { if (!this.disabled) this.dispatch('click'); }
  focus() { activeElement = this; }
  scrollIntoView() { this.scrolledIntoView++; }
  querySelector(sel) { return this.all(sel.slice(1))[0] || null; }
  /* The focusable controls a modal's Tab trap asks for. */
  querySelectorAll(sel) {
    const tags = sel.split(',').map(t => t.trim()).filter(t => /^[a-z]+$/.test(t));
    const out = [];
    const walk = n => { n.children.forEach(c => { if (tags.indexOf(c.tagName) >= 0 || c.attrs.tabindex === '0') out.push(c); walk(c); }); };
    walk(this);
    return out;
  }
  all(cls) {
    const out = [];
    const walk = n => { n.children.forEach(c => { if ((' ' + c.className + ' ').indexOf(' ' + cls + ' ') >= 0) out.push(c); walk(c); }); };
    walk(this);
    return out;
  }
  tags(tag) {
    const out = [];
    const walk = n => { n.children.forEach(c => { if (c.tagName === tag) out.push(c); walk(c); }); };
    walk(this);
    return out;
  }
}
const IDS = ['modsList', 'modsStatus', 'modsBadge', 'modsAttnBtn', 'modsRoot', 'modsDetail', 'modsMissingBanner', 'modsFilter', 'modsInstallBtn',
             'modsRefreshBtn',
             'modsMapBtn', 'modsMapModal', 'modsMapHost', 'modsDetailActions',
             'menuScriptedMaps', 'menuScriptedMapsLabel', 'menuScriptedMapsNote'];
/* Ids the page no longer carries: its controls that moved (the folder button, the Use button, the scripts checkbox and
   the content box) and every control removed before them. #modsInMap and the selected mod's buttons (#modsFilesBtn,
   #modsUninstallBtn, #modsPublishBtn) are built by the tab in the details pane. */
const BUILT = ['modsTabPanel', 'modsTabFiles', 'modsTabOverview', 'modsTabConsole', 'modsUninstallBtn', 'modsPublishBtn'];
const GONE = ['modsRebuildBtn', 'modsRemoveBtn', 'modsMap', 'modsMapHead', 'modsDetailHead', 'modsRescanBtn', 'modsVerifyOneBtn', 'modsPaletteBtn',
              'modsPruneBtn', 'modsShadows', 'modsRemoved', 'modsRemovedText', 'modsEmptyBtn', 'modsMigrateBtn', 'modsVerifyBtn',
              'modsFolderBtn', 'modsUseBtn', 'modsScriptedMaps', 'modsScriptedMapsLabel', 'modsScriptedMapsNote', 'modsContent', 'modsInMap',
              'modsNewBtn', 'modsNewModal', 'modsNewName', 'modsNewNote', 'modsNewCancel', 'modsNewCreate'].concat(BUILT);
const str = v => typeof v === 'string' ? v : (v === null || v === undefined ? '' : String(v));
const num = v => { const n = Number(v); return isFinite(n) ? n : 0; };
const arr = v => Array.isArray(v) ? v : [];
const has = (o, k) => Object.prototype.hasOwnProperty.call(o, k);
const plural = (n, one, many) => n + ' ' + (n === 1 ? one : (many || one + 's'));
const READS = {modFiles: true, modFileText: true};
/* The tests' backend: it holds a copy of a document, answers each modsAction as the host does (the action's result,
   then a fresh document) and changes its copy as the backend would. handle(message) returns the messages the host would
   post. folders (optional): {key: {files, texts}}, the files of some mods; kept (optional): the content answer
   {storage, lines, rows}, one row per kept map's mod; without it the host answers content with no lines. */
function standIn(initial, folders, kept) {
  var docu = JSON.parse(JSON.stringify(initial || {}));
  var disk = JSON.parse(JSON.stringify(folders || {}));
  var held = JSON.parse(JSON.stringify(kept || {storage: '', lines: [], rows: []}));
  function fileEntry(path, size, cls, extra) {
    var f = {path: path, size: size, kind: /\.(decl|json|txt|md|cfg|entities)$/i.test(path) ? 'text' : 'binary', 'class': cls,
             game: false, container: '', inFolder: true, cause: ''};
    Object.keys(extra || {}).forEach(function (k) { f[k] = extra[k]; });
    return f;
  }
  function folderOf(b) {
    if (has(disk, b.key)) return disk[b.key];
    return {files: [fileEntry('mod.json', 400, 'descriptor')], texts: {}};
  }
  /* New mod's example, as the backend writes it (modlibrary.c ms_write_example). */
  function exampleFolder(key, name) {
    var def = 'assets/generated/decls/entitydef/mods/' + key + '/example_crate.decl';
    var row = 'assets/generated/decls/snapeditorentitydef/mods/' + key + '/example_crate.decl';
    var texts = {};
    texts['mod.json'] = '{\r\n  "name": ' + JSON.stringify(name) + ',\r\n  "description": "",\r\n  "author": "",\r\n' +
      '  "strings": {\r\n    "en": {\r\n      "' + key + '_category": ' + JSON.stringify(name) + ',\r\n' +
      '      "' + key + '_example_crate_name": "Example crate",\r\n' +
      '      "' + key + '_example_crate_desc": "A crate your new mod adds. Change it in the mod\'s files."\r\n    }\r\n  }\r\n}\r\n';
    texts[def] = '{\r\n\tclass = "idProp_Coop";\r\n\tedit = {\r\n\t\trenderModelInfo = {\r\n\t\t\tmodel = "models/snapmaps/props/new/crate01.lwo";\r\n' +
      '\t\t}\r\n\t\tclipModelInfo = {\r\n\t\t\ttype = "CLIPMODEL_AUTO";\r\n\t\t}\r\n\t\tdynamicObstacle = true;\r\n\t}\r\n}\r\n';
    texts[row] = '{\r\n\tinherit = "prop/prop_base";\r\n\tedit = {\r\n' +
      '\t\tpreviewImage = "textures/guis/snapmaps/entity_icons/prop/crate01";\r\n' +
      '\t\tmetaCategoryNameTag = "#str_snapentity_metacategory_toybox";\r\n' +
      '\t\tcategoryNameTag = "#str_' + key + '_category";\r\n' +
      '\t\tdisplayNameTag = "#str_' + key + '_example_crate_name";\r\n' +
      '\t\tdisplayDescriptionTag = "#str_' + key + '_example_crate_desc";\r\n' +
      '\t\tentityDef = "mods/' + key + '/example_crate";\r\n' +
      '\t\trenderInfo = {\r\n\t\t\trenderModelName = "models/snapmaps/props/new/crate01.lwo";\r\n\t\t\talwaysDrawBounds = false;\r\n' +
      '\t\t\tsize = {\r\n\t\t\t\tx = 54;\r\n\t\t\t\ty = 54;\r\n\t\t\t\tz = 54;\r\n\t\t\t}\r\n\t\t}\r\n' +
      '\t\tflags = {\r\n\t\t\tplaceable = true;\r\n\t\t}\r\n\t}\r\n}\r\n';
    return {row: row, folder: {files: [fileEntry('mod.json', texts['mod.json'].length, 'descriptor'),
                                        fileEntry(def, texts[def].length, 'add'), fileEntry(row, texts[row].length, 'add')], texts: texts}};
  }
  function clone() { return JSON.parse(JSON.stringify(docu)); }
  function mods() { return Array.isArray(docu.mods) ? docu.mods : (docu.mods = []); }
  function modOf(key) { return mods().filter(function (b) { return b.key === key; })[0] || null; }
  function mapMods() { return docu.map && Array.isArray(docu.map.mods) ? docu.map.mods : []; }
  function mapModOf(key) { return mapMods().filter(function (r) { return (r.key || r.salt) === key; })[0] || null; }
  function nameOf(key, name) { var b = modOf(key); return b ? (b.name || b.folder || b.key) : (name || key); }
  function recount() {
    mods().forEach(function (b) { b.state = b.cause ? 'attention' : 'ready'; });
    if (docu.map && Array.isArray(docu.map.mods)) {
      docu.map.vanilla = docu.map.mods.length === 0;
    }
  }
  function mapPart(r) {
    var left = mapMods().length - 1;
    return {name: str(docu.map && docu.map.name), entities: arr(r.placedEntities).slice(), entityCount: num(r.placedCount),
            references: arr(r.references).slice(), manifestRow: true, usesMap: !!r.usesMap,
            tagRemoved: left === 0,
            vanillaAfter: left === 0, published: !!(docu.map.published && docu.map.published.state === 'published')};
  }
  /* Uninstall moves the folder to the Recycle Bin; the saved maps are not the preview's to count. */
  function installPart(b, open) {
    return {folder: b.key, disposition: 'recycle', savedMaps: num(b.savedMaps), savedMapNames: b.savedMapNames,
            rawmaps: b.rawmaps, prefabs: b.prefabs, incomplete: b.incomplete, undoCleared: !!open};
  }
  function removeFromMap(r) {
    docu.map.mods = mapMods().filter(function (x) { return x !== r; });
    docu.map.entities = Math.max(0, num(docu.map.entities) - num(r.placedCount));
  }
  return function handle(o) {
    if (o && o.cmd === 'modsList') return [{kind: 'mods', data: clone()}];
    var a = str(o && o.action), key = str(o && o.arg), ok = true, msg = '', data = {action: a};
    if (a === 'openFolder') return [];
    if (a === 'content') {
      /* The kept maps' content: the result alone, as the host answers it (no fresh document): the storage line and
         one line per map's mod. */
      if (key === 'removePlayed') {
        held = {evictableBytes: 0, retainedBytes: 215796941, storage: 'Map content: 205.8 MB for 1 map.', lines: [], rows: []};
        msg = 'Cleared 1.1 GB of cached map content.';
      } else msg = held.storage;
      data.ok = true; data.message = msg; data.storage = held.storage;
      data.evictableBytes = held.evictableBytes;
      data.retainedBytes = held.retainedBytes;
      data.lines = held.lines.slice();
      data.rows = held.rows.slice();
      return [{kind: 'modsActionResult', action: a, ok: true, message: msg, data: data}];
    }
    if (has(READS, a)) {
      /* The Files view's reads: the result alone, as the host answers them. */
      var tab = key.indexOf('\t'), mk = tab < 0 ? key : key.slice(0, tab), fp = tab < 0 ? '' : key.slice(tab + 1);
      var mb = modOf(mk), fo = mb ? folderOf(mb) : null;
      data.key = mk;
      if (!mb) { ok = false; msg = 'That mod is no longer installed.'; }
      else if (a === 'modFiles') {
        data.name = str(mb.name);
        data.cause = str(mb.cause);
        data.files = JSON.parse(JSON.stringify(fo.files));
        data.previewId = fo.previewId || 0;
      } else {
        var ent = fo.files.filter(function (f) { return f.path === fp; })[0];
        if (!ent) { ok = false; msg = "The mod's folder does not hold this file; it is read from your install."; }
        else if (ent.kind !== 'text') { ok = false; msg = 'This file is binary; it has no text to show.'; }
        else if (!ent.inFolder) { ok = false; msg = "The mod's folder does not hold this file; it is read from your install."; }
        else {
          data.path = fp;
          data.text = has(fo.texts, fp) ? fo.texts[fp] : '// Browser preview: in the game this is the file\'s text from the mods folder.\r\n';
          data.size = data.text.length;
          data.productBlock = fp === 'mod.json';
          data.cause = str(ent.cause);
        }
      }
      data.ok = ok;
      data.message = msg;
      return [{kind: 'modsActionResult', action: a, ok: ok, message: msg, data: data}];
    }
    if (a === 'newMod') {
      var nmName = key.trim();
      if (!nmName) { ok = false; msg = 'No mod was created: a new mod needs a name.'; }
      else {
        var nk = nmName.replace(/[\\\/:*?"<>|]/g, '').trim() || 'mod', base = nk, ex, salt = 'k3x9', n = 2;
        for (; modOf(nk); n++) nk = base + ' (' + n + ')';
        salt = ('newmod' + (mods().length % 100)).slice(0, 8);
        ex = exampleFolder(salt, nmName);
        disk[nk] = ex.folder;
        mods().push({key: nk, salt: salt, name: nmName, author: '', size: 1530, files: 3,
                     state: 'ready', cause: '', editorRows: 1, modules: 0, folder: nk, group: '',
                     description: '', requirements: {cvars: {}}, editorRowNames: ['Example crate'], publishedMaps: 0,
                     facts: {adds: 2, borrows: 0, surfaces: 0, editor: 0, replaces: 0, editorOnly: false, editorTweaks: [],
                             replacements: [], edits: [], registries: {}},
                     borrows: {paths: [], count: 0}, warnings: []});
        data.key = nk;
        data.file = ex.row;
        msg = 'Created ' + nmName + ' in your mods folder, as ' + nk + '. Its Example crate is in the Toybox. After you change its files, press Refresh to see the change.';
      }
      recount();
      data.ok = ok;
      data.message = msg;
      return [{kind: 'modsActionResult', action: a, ok: ok, message: msg, data: data}, {kind: 'mods', data: clone()}];
    }
    var r = mapModOf(key), b = modOf(key);
    if (a === 'rescan') msg = '';
    else if (a === 'mapAddMod') {
      if (!docu.map || docu.map.entities === -1 || !Array.isArray(docu.map.mods)) { ok = false; msg = 'No map is open in the editor.'; }
      else if (!b) { ok = false; msg = key + ' is not installed.'; }
      else if (r && r.usesMap) msg = nameOf(key) + ' is already used by the whole of ' + docu.map.name + '.';
      else {
        if (r) r.usesMap = true;
        else docu.map.mods.push({key: key, salt: str(b.salt), name: str(b.name), state: 'installed',
                                 placedEntities: [], placedCount: 0, placedModules: 0, references: [], size: num(b.size),
                                 inManifest: true, usesMap: true, nothingPlaced: true, pinned: false, objects: [], build: ''});
        msg = nameOf(key) + ' is now used by the whole of ' + docu.map.name + '; save the map to keep it.';
      }
    } else if (a === 'chooseRegistry') {
      var tab = key.indexOf('\t'), slot = tab < 0 ? key : key.slice(0, tab), pick = tab < 0 ? '' : key.slice(tab + 1);
      var cl = docu.map && Array.isArray(docu.map.registryClashes) ? docu.map.registryClashes.filter(function (c) { return c.slot === slot; })[0] : null;
      if (!cl) { ok = false; msg = 'The open map has no choice for ' + slot + '.'; }
      else {
        var chosenName = (cl.providers.filter(function (p) { return p.id === pick; })[0] || {}).name || 'the chosen mod';
        cl.chosen = pick;
        cl.serving = pick || (cl.providers[0] && cl.providers[0].id) || '';
        msg = pick ? 'This map now uses ' + chosenName + '\'s version of ' + slot + '; it applies now and is saved with the map\'s next save.'
                   : slot + ": the map's choice is cleared; the first mod in the map's list serves it.";
      }
    } else if (a === 'mapRemoveModPreview') {
      if (!r) { ok = false; msg = 'The open map does not use ' + key + '.'; }
      else data.preview = {action: 'mapRemoveMod', key: key, name: nameOf(r.key, r.name), map: mapPart(r), install: null};
    } else if (a === 'uninstallPreview') {
      if (!b) { ok = false; msg = key + ' is not installed.'; }
      else data.preview = {action: 'uninstall', key: key, name: nameOf(key), map: r ? mapPart(r) : null,
                           install: installPart(b, !!(docu.map && docu.map.entities !== -1)),
                           editorRows: arr(b.editorRowNames).slice()};
    } else if (a === 'mapRemoveMod') {
      if (!r) { ok = false; msg = 'The open map does not use ' + key + '.'; }
      else { msg = 'Removed ' + nameOf(r.key, r.name) + ' from ' + docu.map.name + ': ' + plural(num(r.placedCount), 'object') + ' deleted.'; removeFromMap(r); }
    } else if (a === 'uninstall') {
      if (!b) { ok = false; msg = key + ' is not installed.'; }
      else {
        var open = !!(docu.map && docu.map.entities !== -1);
        msg = 'Uninstalled ' + nameOf(key) + (r ? ' and removed it from the open map' : '') + '. Its folder was moved to the Recycle Bin' +
              (open ? ' and the undo history was cleared.' : '.');
        if (r) removeFromMap(r);
        docu.mods = mods().filter(function (x) { return x !== b; });
      }
    } else { ok = false; msg = 'Browser preview: the mods store is not available here.'; }
    recount();
    data.ok = ok;
    data.message = msg;
    return [{kind: 'modsActionResult', action: a, ok: ok, message: msg, data: data}, {kind: 'mods', data: clone()}];
  };
}


/* store: the fake host above, answering every modsAction synchronously; without one the test
   answers by hand. */
function harness(opts) {
  opts = opts || {};
  const nodes = {};
  IDS.forEach(id => { nodes[id] = new FakeNode(id === 'modsAttnBtn' || id === 'menuScriptedMaps' || /Btn$/.test(id) ? 'button' : 'div'); nodes[id].id = id; });
  /* modsRoot is a role=button div in the page; the Settings menu's item is a menuitemcheckbox. */
  nodes.modsRoot.setAttribute('role', 'button');
  nodes.menuScriptedMaps.setAttribute('role', 'menuitemcheckbox');
  nodes.menuScriptedMaps.setAttribute('aria-checked', 'true');
  /* An id the tab builds itself (#modsInMap, the hero's buttons) is found by walking the details pane, as the browser's
     getElementById finds it. */
  const byId = id => {
    if (BUILT.indexOf(id) < 0 && nodes[id]) return nodes[id];
    let found = null;
    const walk = n => { n.children.forEach(c => { if (!found && c.id === id) found = c; if (!found) walk(c); }); };
    walk(nodes.modsDetail);
    walk(nodes.modsDetailActions);
    return found;
  };
  /* h.nodes.modsTabFiles and the like: the button the details pane holds now (null when nothing is selected) */
  BUILT.forEach(id => Object.defineProperty(nodes, id, {get: () => byId(id), enumerable: false}));
  nodes.modsMapModal.style.display = 'none';
  nodes.modsMapModal.appendChild(nodes.modsMapHost);
  const sent = [], toasts = [], menus = [];
  const saved = [];   /* what a page that still wrote mods.collapsed_groups would have saved */
  /* The document: the page's body, the element with focus, and its own keydown listeners. */
  const doc = new FakeNode('#document');
  doc.body = new FakeNode('body');
  doc.createElement = tag => new FakeNode(tag);
  doc.createElementNS = (ns, tag) => Object.assign(new FakeNode(tag), {ns});
  Object.defineProperty(doc, 'activeElement', {get: () => activeElement});
  let ui = null;
  ui = modsTab.create({
    document: doc, byId: id => byId(id), saveCollapsed: list => saved.push(list),
    post: m => { sent.push(m); if (opts.store && (m.cmd === 'modsAction' || m.cmd === 'modsList')) opts.store(m).forEach(r => ui.onMessage(r)); },
    toast: (t, k) => toasts.push({text: t, kind: k}),
    /* the tab uses no menu of its own any more; one that is passed in and called shows in menus */
    assetType: opts.assetType, tokens: opts.tokens, menu: (x, y, items) => menus.push({x, y, items}), copy: opts.copy,
    every: opts.every, cancel: opts.cancel, saveSetting: opts.saveSetting, changed: opts.changed,
    watch: opts.watch, workshop: opts.workshop, preview: opts.preview
  });
  ui.bind();
  return {ui, nodes, sent, toasts, saved, menus, doc};
}
/* A key pressed where focus is: the focused node's listeners, then the document's (the bubble). */
function press(h, key, extra) {
  const at = activeElement || h.doc.body;
  const e = at.dispatch('keydown', Object.assign({key}, extra || {}));
  let n = at.parentNode;
  for (; n; n = n.parentNode) (n.listeners.keydown || []).forEach(f => f.call(n, e));
  if (at !== h.doc) (h.doc.listeners.keydown || []).forEach(f => f.call(h.doc, e));
  return e;
}
/* A node removed from the page loses focus to the body, as a browser's does. */
function attached(h, n) { for (; n; n = n.parentNode) if (n === h.nodes.modsFilesModal || n === h.doc.body) return true; return false; }
function rows(h) { return h.nodes.modsList.all('mods-row'); }
function rowOf(h, key) { return rows(h).find(n => n.getAttribute('data-key') === key); }
function keys(h) { return rows(h).map(n => n.getAttribute('data-key')); }
function iconOf(n) { return n.all('mods-status-icon')[0].getAttribute('data-status'); }
function section(h, name, box) {
  const root = box || h.nodes.modsDetail;
  const all = [];
  const walk = n => { n.children.forEach(c => { if (c.getAttribute('data-section') === name) all.push(c); walk(c); }); };
  walk(root);
  return all[0];
}
function modalText(h) { return h.nodes.modsMapHost.textContent; }
function modalButtons(h) { return h.nodes.modsMapHost.tags('button').filter(b => !/mods-map-close/.test(b.className)); }
/* As the host answers a rescan: its result, then the document. */
function answer(h, data) {
  h.ui.onMessage({kind: 'modsActionResult', action: 'rescan', data: {action: 'rescan', ok: true, message: ''}});
  h.ui.onMessage({kind: 'mods', data: data});
}
function shown(h, data) { h.ui.show(); if (!h.ui.state().loaded) answer(h, data || v4); }
function live(data, kept) { const h = harness({store: standIn(data || v4, null, kept)}); h.ui.show(); return h; }
/* A saved row defaults to no placements or whole-map selection. */
function mapRow(o) {
  return Object.assign({key: '', salt: '', name: '', state: 'installed', placedEntities: [], placedCount: 0, placedModules: 0,
                        references: [], size: 1000, inManifest: true, usesMap: false, nothingPlaced: false,
                        pinned: false, objects: [], build: '', update: ''}, o);
}
/* The fixture with the open map's mods replaced. */
function withMapMods(list) { const d = clone(v4); d.map.mods = list; return d; }
/* The In this map block of the selected mod: its state, texts and buttons. */
function inMap(h) {
  const box = h.nodes.modsDetail.all('mods-inmap')[0];
  const stNode = box.all('mods-inmap-status')[0] || box.all('mods-section-head')[0];
  return {box, state: box.getAttribute('data-state'), head: stNode ? stNode.textContent : '',
          toggle: box.tags('input')[0], buttons: box.tags('button')};
}

/* ---- the model -------------------------------------------------------------------------------- */
test('normalize: the v4 fixture', () => {
  const custom = clone(v4);
  custom.mods[0].moduleRows = [{name:'maps/modules/mods/pack/arena.decl', ready:true, title:'Arena', revision:'a'},
                               {name:'maps/modules/mods/pack/bad.decl', ready:false, reason:'Check the floor collision.'}];
  const cards = modsTab.normalize(custom).mods.find(m => m.key === custom.mods[0].key).moduleRows;
  assert.equal(cards[0].title,'Arena');
  assert.equal(cards[0].revision,'a');
  assert.equal(cards[1].ready,false);
  assert.equal(cards[1].reason,'Check the floor collision.');
  const m = modsTab.normalize(v4);
  assert.equal(m.ok, true);
  assert.equal(m.v, 4);
  assert.equal(m.mods.length, 7);
  assert.deepEqual(m.mods.map(b => b.name), ['Arena Gates', 'Arena Gates (old)', 'Bare Hands', 'Broken Barrels', 'Doors', 'Editor Grid',
                                             'R2 Imp copy'], 'by name without case');
  const imp = m.mods.find(b => b.key === 'alex.r2-imp');
  assert.equal(imp.salt, 'alexrimp');
  assert.deepEqual(imp.borrows, {count: 2, paths: ['models/monsters/imp/imp.lwo', 'generated/decls/material/models/monsters/imp/imp.decl']});
  assert.equal(imp.facts.edits.length, 2);
  /* a mod row names no place, and every row counts its modules */
  assert.ok(m.mods.every(b => !('place' in b) && !('placeTitle' in b)), 'the model has no place');
  assert.ok(v4.mods.every(b => !('place' in b) && !('placeTitle' in b) && b.modules === 0), 'the document sends none, and modules 0');
  assert.ok(m.mods.every(b => b.modules === 0));
  assert.ok(!m.mods.some(b => /hell guard|lava floor/i.test(b.name)), 'a downloaded map\'s mods are not in the list');
  const bare = m.mods.find(b => b.key === 'bare-hands');
  assert.deepEqual([bare.salt, bare.editorRows, bare.modules], ['barehand', 0, 0]);
  const gates = m.mods.find(b => b.key === 'Arena Gates');
  assert.deepEqual(gates.sameFilesAs, {name: 'Arena Gates (old)', folder: 'Arena Gates (old)', count: 5});
  assert.deepEqual(gates.cvars, [{name: 'g_useImageBlackList', value: '0'}, {name: 'g_useResourceBlackList', value: '0'}]);
  assert.deepEqual(gates.commands, {activate: ['echo gates on'], deactivate: ['echo gates off']});
  assert.equal(m.mods.find(b => b.key === 'Broken Barrels').facts, null, 'a mod that is not built carries no facts');
  assert.equal(m.map.open, true);
  assert.equal(m.map.mods.length, 4);
  assert.equal(m.map.mods[2].name, 'Spiked Walls');
  /* every map entry says whether the published copy is the map's and which objects it places */
  assert.ok(v4.map.mods.every(r => typeof r.pinned === 'boolean' && Array.isArray(r.objects)));
  assert.deepEqual(m.map.mods[1].objects, ['Blast door', 'Lift door']);
  assert.equal(m.map.mods[1].usesMap, false);
  assert.deepEqual([m.map.mods[3].key, m.map.mods[3].salt, m.map.mods[3].usesMap, m.map.mods[3].nothingPlaced, m.map.mods[3].objects],
                   ['bare-hands', 'barehand', true, true, []], 'the open map uses Bare Hands as a whole');
  assert.equal(m.map.mods[0].pinned, false);
});
test('normalize: hostile and missing values', () => {
  assert.equal(modsTab.normalize(null).ok, false);
  assert.equal(modsTab.normalize([]).ok, false);
  const m = modsTab.normalize({mods: [{key: 7, state: 'weird', sameFilesAs: {name: 'x', count: 0}, borrows: 'no'}, null]});
  assert.equal(m.mods.length, 2);
  assert.ok(m.mods.every(b => b.state === 'attention'), 'an unknown state needs attention');
  assert.equal(m.mods[0].sameFilesAs, null);
  assert.deepEqual(m.mods[0].borrows, {count: 0, paths: []});
  assert.equal(modsTab.normalize({storeReadable: false}).error, 'The mods folder cannot be read.');
});
test('only the failed mod text borrows hidden entity styling, including when selected', () => {
  const h = live();
  const failed = 'Broken Barrels';
  for (const key of ['alex.r2-imp', failed]) {
    h.ui.select(key);
    const row = rowOf(h, failed);
    const dim = row.all('mods-row-dim');
    assert.equal(dim.length, 1);
    assert.equal(dim[0], row.all('mods-row-text')[0]);
    assert.equal(dim[0].all('mods-row-name').length, 1);
    assert.equal(dim[0].all('mods-row-sub').length, 1);
    assert.equal(row.all('mods-status-icon')[0].parentNode, row, 'the icon is outside the dim text');
    assert.equal(iconOf(row), 'warn');
    assert.equal(rowOf(h, 'alex.r2-imp').all('mods-row-dim').length, 0);
  }
  assert.match(css, /\.entity-item\.hidden-ent \{ color: var\(--muted\); font-style: italic;/);
  assert.match(css, /\.mods-row-name \{[^}]*font-weight: 400;/);
  assert.match(css, /\.mods-row-dim \{ font-style: italic; \}/);
  assert.match(css, /\.mods-row-dim \.mods-row-name \{ color: var\(--muted\);/);
  assert.match(css, /\.mods-row\.selected \.mods-row-name \{ color: var\(--selText\);/);
  assert.match(css, /\.mods-row\.selected \.mods-row-dim \.mods-row-sub \{ opacity: 1; \}/);
  assert.match(css, /\.mods-status-icon\.warn \{ color: var\(--sqWarn\); \}/);
  assert.doesNotMatch(css, /\.mods-row(?:\.selected)? \{[^}]*opacity:/);
});
test('the folder path has a flat surface, current-color glyph and keyboard outline', () => {
  const style = css.match(/\.mods-root \{([^}]+)\}/)[1];
  assert.match(style, /color: var\(--muted\)/);
  assert.doesNotMatch(style, /background|border|shadow/);
  assert.match(css, /\.mods-root::before \{[^}]*background: currentColor;/);
  assert.match(css, /\.mods-root:hover \{ color: var\(--link\); \}/);
  assert.match(css, /\.mods-root:focus-visible \{ outline: 1px solid var\(--accent\); outline-offset: 1px; \}/);
});
test('two states: ready or needs attention, the cause one sentence from the backend', () => {
  const m = modsTab.normalize(v4);
  const broken = m.mods.find(b => b.key === 'Broken Barrels');
  const info = modsTab.statusInfo(broken);
  assert.equal(info.tone, 'warn');
  assert.equal(info.sentence, broken.cause, 'the backend\'s sentence, verbatim');
  assert.equal(modsTab.statusInfo(m.mods.find(b => b.key === 'alex.r2-imp')).sentence, modsTab.READY_TEXT);
  assert.equal(modsTab.statusInfo(m.mods.find(b => b.name === 'Bare Hands')).sentence, modsTab.READY_TEXT);
  assert.equal(modsTab.statusInfo({state: 'attention', cause: ''}).sentence, 'This mod cannot be used right now; press Refresh.');
});
test('formatting: sizes, the row line', () => {
  assert.equal(modsTab.formatSize(0), '0 B');
  assert.equal(modsTab.formatSize(2048), '2.0 KB');
  assert.equal(modsTab.formatSize(1843230), '1.8 MB');
  assert.equal(modsTab.subText({size: 1843230}), '1.8 MB');
  assert.equal(modsTab.subText({version: '1.0.0', size: 2048}), '2.0 KB');   /* a mod has no version */
  assert.equal(modsTab.bareName('mods/alexrimp/single_imp', 'alexrimp'), 'single_imp');
  assert.equal(modsTab.bareName('ai/imp', 'alexrimp'), 'ai/imp');
});
test('action messages', () => {
  assert.deepEqual(modsTab.actionMessage('rescan'), {cmd: 'modsAction', action: 'rescan'});
  assert.deepEqual(modsTab.actionMessage('mapAddMod', 'alex.r2-imp'), {cmd: 'modsAction', action: 'mapAddMod', arg: 'alex.r2-imp'});
  for (const gone of ['migrate', 'verify', 'remove', 'pruneList', 'pruneApply', 'palette', 'rebuild'])
    assert.equal(modsTab.actionMessage(gone), null, gone + ' is not a page action');
});

/* ---- the vocabulary rule ---------------------------------------------------------------------- */
const BANNED = /\b(salt|salts|hash|hashes|bundle|bundles|key|keys|pointer|pointers|surface|surfaces|legacy|migrat\w*)\b|\bbuild \d|\b[0-9a-f]{16,}\b/i;
function readable(h) {
  /* every text a player reads in the tab: the list, the details, the status line, the modal, the toasts */
  return [h.nodes.modsList.textContent, h.nodes.modsDetail.textContent, h.nodes.modsStatus.textContent,
          h.nodes.modsMapHost.textContent].concat(h.toasts.map(t => t.text)).join('\n');
}
test('the vocabulary: no salt, hash, bundle, key, pointer, surface, legacy, migrate or build number anywhere a player reads', () => {
  const h = live();
  const salts = v4.mods.map(b => b.salt);
  const check = where => {
    const id = h.nodes.modsDetail.all('mods-hero-id')[0];
    const t = id ? readable(h).replace(id.textContent, '') : readable(h);
    assert.ok(!BANNED.test(t), where + ': ' + (t.match(BANNED) || [''])[0]);
    salts.forEach(s => assert.ok(t.indexOf(s) < 0, where + ': the salt ' + s));
  };
  check('the list');
  for (const b of modsTab.normalize(v4).mods) {
    h.ui.select(b.key);
    /* open every expandable line too: their names are read */
    check('details of ' + b.name);
  }
  h.nodes.modsMapBtn.click();
  check('the map modal');
  h.nodes.modsMapHost.all('mods-map-row')[0].tags('button').find(x => x.textContent === 'Remove from map').click();
  check('the confirmation');
  h.ui.closeMap();
  h.nodes.modsRefreshBtn.click();
  check('after Refresh');
  /* the page's own texts */
  const own = [modsTab.READY_TEXT, modsTab.REFRESH_TEXT, modsTab.EMPTY_TEXT, modsTab.BORROWS_NOTE, modsTab.NEEDS_NOTE,
               modsTab.EDITOR_ONLY_NOTE, modsTab.folderRuleText('Crate Pack'), modsTab.NOTHING_CHANGED_TEXT,
               modsTab.EDITOR_TWEAKS_TEXT, modsTab.SCRIPTED_MAPS_LABEL, modsTab.SCRIPTED_MAPS_NOTE]
    .concat(Object.values(modsTab.MAP_STATE), Object.values(modsTab.MAP_LINES),
            Object.values(modsTab.SCOPE),
            Object.values(modsTab.UNINSTALL_HEAD));
  own.forEach(t => assert.ok(!BANNED.test(t), t));
  assert.equal(modsTab.MAP_LEVEL_TEXT, undefined, 'the map-level and nothing-placed texts are gone');
  assert.equal(modsTab.NOTHING_PLACED_TEXT, undefined);
});
test('the vocabulary holds in every state of a mod and the open map, in the list, the details and the Settings menu', () => {
  const states = {}, texts = [];
  /* the fixture's map plus a row an earlier save left: out, objects, whole, listed and editorOnly all show */
  const data = clone(v4);
  data.map.mods.push(mapRow({key: 'Arena Gates', salt: 'gatesk2m', name: 'Arena Gates', size: 412000}));
  const closed = clone(v4);
  closed.map = {entities: -1, names: 0, rows: [], placed: []};
  for (const d of [data, closed]) {
    const h = live(d);
    for (const b of modsTab.normalize(d).mods) {
      h.ui.select(b.key);
      states[h.nodes.modsDetail.all('mods-inmap')[0].getAttribute('data-state')] = true;
      const id = h.nodes.modsDetail.all('mods-hero-id')[0];
      assert.equal(id.textContent, 'ID ' + b.salt);
      texts.push(h.nodes.modsDetail.textContent.replace(id.textContent, ''));
    }
    texts.push(h.nodes.modsList.textContent, h.nodes.menuScriptedMapsLabel.textContent, h.nodes.menuScriptedMapsNote.textContent);
  }
  assert.deepEqual(Object.keys(states).sort(), ['editorOnly', 'listed', 'map', 'noMap', 'objects', 'out']);
  texts.forEach(t => assert.ok(!BANNED.test(t), (t.match(BANNED) || [''])[0]));
  v4.mods.forEach(b => texts.forEach(t => assert.ok(t.indexOf(b.salt) < 0, 'the salt ' + b.salt)));
});

/* ---- the list --------------------------------------------------------------------------------- */
test('opening reads the list once; Refresh alone scans local folders', () => {
  const h = harness();
  assert.equal(h.sent.length, 0, 'nothing is requested until the tab is shown');
  h.ui.show();
  h.ui.show();
  assert.deepEqual(h.sent, [{cmd: 'modsList'}], 'a second show while waiting does not ask again');
  assert.match(h.nodes.modsList.textContent, /Reading your mods/);
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h.toasts.length, 0);
  h.ui.hide();
  h.ui.show();
  assert.equal(h.sent.filter(m => m.cmd === 'modsList').length, 1);
  assert.equal(h.sent.filter(m => m.action === 'rescan').length, 0);
  h.nodes.modsRefreshBtn.click();
  assert.equal(h.sent.filter(m => m.action === 'rescan').length, 1);
  assert.equal(h.sent.filter(m => m.action === 'content').length, 1, 'and the map content is read once the first list arrived');
  assert.equal(h.ui.onMessage({kind: 'other'}), false);
});
test('the list: Your mods with its folders, and no group per downloaded map', () => {
  const h = harness();
  shown(h);
  assert.equal(h.nodes.modsBadge.textContent, '7');
  const areas = h.nodes.modsList.children;
  assert.equal(areas.length, 1, 'Your mods alone while the content of maps is not known');
  assert.equal(areas[0].getAttribute('data-group'), 'area:own');
  assert.equal(areas[0].all('pf-fname')[0].textContent, 'Your mods');
  assert.equal(areas[0].all('pf-fcount')[0].textContent, '7');
  assert.ok(!h.nodes.modsList.textContent.includes('Hell Guard Arena'), 'a downloaded map has no group of its mods');
  assert.ok(areas.every(a => !/^map:/.test(a.getAttribute('data-group'))));
  /* inside Your mods: the organizing folder first, then the mods at the top */
  const folder = areas[0].all('mods-folder')[0];
  assert.equal(folder.getAttribute('data-group'), 'campaign-interactables');
  assert.equal(folder.all('mods-row')[0].getAttribute('data-key'), 'campaign-interactables\\doors');
  assert.deepEqual(keys(h), ['campaign-interactables\\doors', 'Arena Gates', 'Arena Gates (old)', 'bare-hands', 'Broken Barrels',
                             'Editor Grid', 'alex.r2-imp']);
  assert.deepEqual(h.ui.state().view.map(b => b.key), keys(h), 'the arrow keys walk the shown order');
  /* each row: the name and size, one glyph */
  const imp = rowOf(h, 'alex.r2-imp');
  assert.equal(imp.all('mods-row-name')[0].textContent, 'R2 Imp copy');
  assert.equal(imp.all('mods-row-sub')[0].textContent, '1.8 MB');
  assert.equal(imp.children.length, 2, 'glyph and text, nothing else');
  assert.ok(rows(h).every(n => n.all('mods-status-icon').length === 1));
  assert.equal(iconOf(imp), 'map', 'the open map uses it');
  assert.equal(iconOf(rowOf(h, 'campaign-interactables\\doors')), 'map');
  assert.equal(iconOf(rowOf(h, 'bare-hands')), 'map', 'the whole of a mod used in the whole map has the same glyph');
  assert.equal(iconOf(rowOf(h, 'Broken Barrels')), 'warn');
  assert.equal(rowOf(h, 'Broken Barrels').title, v4.mods.find(b => b.key === 'Broken Barrels').cause);
  assert.equal(iconOf(rowOf(h, 'Editor Grid')), 'ok');
  assert.equal(rowOf(h, 'Editor Grid').title, modsTab.READY_TEXT);
  assert.equal(iconOf(rowOf(h, 'Arena Gates')), 'ok', 'a mod the map does not use');
  /* the title names the state: the cause, then the state's head */
  assert.equal(rowOf(h, 'alex.r2-imp').title, 'Ready to use. In this map: 1 object placed (Imp (R2)).');
  assert.equal(rowOf(h, 'bare-hands').title, 'Ready to use. In this map: the whole map uses it.');
  assert.equal(rowOf(h, 'campaign-interactables\\doors').title, 'Ready to use. In this map: 2 objects placed (Blast door and Lift door).');
  assert.equal(rowOf(h, 'Arena Gates').title, modsTab.READY_TEXT, 'no state words for a mod outside the map');
  assert.equal(rowOf(h, 'alex.r2-imp').getAttribute('data-in-map'), 'true');
  assert.equal(rowOf(h, 'Arena Gates').getAttribute('data-in-map'), null);
  /* a group closes for the session; a closed group with a mod needing attention shows the triangle */
  areas[0].all('pf-folder-head')[0].click();
  assert.deepEqual(keys(h), []);
  assert.equal(h.nodes.modsList.children[0].all('mods-status-icon')[0].getAttribute('data-status'), 'warn');
  /* selecting a mod inside opens it again */
  h.ui.select('alex.r2-imp');
  assert.ok(rowOf(h, 'alex.r2-imp'));
  /* the list has no right-click menu */
  const e = h.nodes.modsList.dispatch('contextmenu', {pageX: 40, pageY: 90});
  assert.equal(e.defaultPrevented, false);
  assert.deepEqual(h.menus, []);
  assert.ok(!/contextmenu|env\.menu/.test(source), 'mods_tab.js has no menu code');
});
test('the filter matches name and folder; the attention filter', () => {
  const h = harness();
  shown(h);
  const f = h.nodes.modsFilter;
  f.value = 'arena';
  f.dispatch('input');
  assert.deepEqual(keys(h), ['Arena Gates', 'Arena Gates (old)']);
  f.value = 'interact';
  f.dispatch('input');
  assert.deepEqual(keys(h), ['campaign-interactables\\doors'], 'the organizing folder is matched too');
  f.value = 'zzz';
  f.dispatch('input');
  assert.match(h.nodes.modsList.textContent, /No mod matches the filter\./);
  f.value = '';
  f.dispatch('input');
  const at = h.nodes.modsAttnBtn;
  assert.equal(at.style.display, '');
  assert.equal(at.title, '1 mod needs attention: show only these');
  at.click();
  assert.deepEqual(keys(h), ['Broken Barrels']);
  assert.equal(at.getAttribute('aria-pressed'), 'true');
  at.click();
  assert.equal(keys(h).length, 7);
});
test('keyboard selection walks the shown rows', () => {
  const h = harness();
  shown(h);
  h.nodes.modsList.dispatch('keydown', {key: 'ArrowDown'});
  assert.equal(h.ui.state().selectedKey, 'campaign-interactables\\doors');
  h.nodes.modsList.dispatch('keydown', {key: 'End'});
  assert.equal(h.ui.state().selectedKey, 'alex.r2-imp');
  h.nodes.modsList.dispatch('keydown', {key: 'ArrowUp'});
  assert.equal(h.ui.state().selectedKey, 'Editor Grid');
});
test('empty: say how to start and that Refresh picks up edits; Install in the card', () => {
  const h = harness({store: standIn(Object.assign(clone(v4), {mods: []}))});
  h.ui.show();
  const card = h.nodes.modsList.all('mods-empty')[0];
  assert.ok(card.textContent.indexOf(modsTab.EMPTY_TEXT) >= 0);
  assert.ok(card.textContent.indexOf(modsTab.REFRESH_TEXT) >= 0);
  assert.equal(modsTab.REFRESH_TEXT, "After you change a mod's files, press Refresh to see the change.");
  const b = card.all('mods-install-btn')[0];
  b.click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'install'});
  /* the details pane uses the shared placeholder style when nothing is selected */
  assert.equal(h.nodes.modsDetail.className, 'panel-body placeholder');
  assert.equal(h.nodes.modsDetail.all('mods-detail-empty').length, 1);
  assert.ok(h.nodes.modsDetail.textContent.indexOf('Mods add custom objects, assets, and scripts to your maps.') >= 0);
  assert.ok(!/Came with the map|Hell Guard/.test(h.nodes.modsDetail.textContent), 'no word of the places that were retired');
});

/* ---- the details pane ------------------------------------------------------------------------- */
test('details: calm flat sections, quiet ready state, hoisted warnings, collapsed Technical details', () => {
  const h = live();
  h.ui.select('alex.r2-imp');
  const d = h.nodes.modsDetail;
  assert.equal(d.all('mods-detail-name')[0].textContent, 'R2 Imp copy');
  /* normal ready mod has NO green Ready pill and NO "Ready to use." sentence */
  assert.equal(d.all('mods-detail-pills').length, 0, 'no green Ready or duplicate In this map pill');
  assert.equal(d.all('mods-detail-sentence').length, 0, 'no Ready to use prose');
  assert.equal(d.children[0].getAttribute('data-section'), 'identity');
  assert.match(d.children[0].className, /\bst-section\b.*\bmods-hero\b/);
  assert.deepEqual(h.nodes.modsTabPanel.children.map(n => n.getAttribute('data-section')),
                   ['inmap', 'adds', 'technical'], 'Overview cards');
  assert.equal(d.all('mods-hero-id')[0].textContent, 'ID alexrimp');
  assert.equal(d.all('mods-detail-head')[0].all('mods-hero-id').length, 0);
  assert.deepEqual(d.all('mods-hero-meta')[0].children.map(n => n.textContent), ['13 files (1.8 MB)', 'ID alexrimp']);
  const desc = d.all('mods-detail-desc')[0];
  assert.equal(desc.textContent, v4.mods[0].description);
  assert.equal(desc.title, desc.textContent);
  assert.match(css, /\.mods-detail-desc \{ white-space: nowrap; overflow: hidden; text-overflow: ellipsis;/);
  const actions = h.nodes.modsDetailActions.tags('button');
  assert.deepEqual(actions.map(b => b.textContent), ['Open folder', 'Open in Doomforge', 'Uninstall']);
  assert.deepEqual(actions.map(b => b.tags('svg').length), [1, 0, 1], 'Open in Doomforge is plain text without icon clutter');
  assert.match(actions[2].className, /danger/);
  assert.equal(section(h, 'adds').all('mods-tile').length, 2);
  assert.equal(section(h, 'technical').all('mods-section-head')[0].textContent, 'Capabilities & technical details');
  const ch = section(h, 'changes');
  assert.match(ch.textContent, /^What it changes in the game Edits 2 game files; a map that uses this mod gets the game's text with these edits\./);
  assert.match(ch.textContent, /entitydef\/player\/ coop : +3 fields set/);
  assert.match(ch.textContent, /Adds 1 encounter to the encounter list of a map that uses it\. encounter +single_imp/);
  assert.match(ch.textContent, /Changes the text of 1 game string in a map that uses it\./);
  const bw = section(h, 'borrows').textContent;
  assert.match(bw, /^What it borrows from the game 2 game files, read from your install models\/monsters\/imp\/ +imp\.lwo /);
  assert.ok(bw.endsWith(modsTab.BORROWS_NOTE));
  assert.equal(section(h, 'borrows').tags('details').length, 1, 'the count opens to the list');
  /* Empty console settings omitted */
  assert.equal(section(h, 'requirements'), undefined, 'empty console settings omitted');
  assert.equal(section(h, 'sharing').textContent, 'Sharing Used by 1 of your published maps.');
  /* console settings, commands, and hoisted warnings above This map */
  h.ui.select('Arena Gates');
  assert.equal(d.children[0].getAttribute('data-section'), 'identity');
  assert.equal(d.children[1].getAttribute('role'), 'tablist', 'the tabs follow the identity even with warnings');
  assert.ok(d.children[1].className.split(' ').includes('st-tabs'));
  assert.match(css, /\.st-tabs \{[^}]*border-bottom: 1px solid var\(--border\);/);
  assert.match(css, /\.mods-detail-tabs \{[^}]*margin-inline: var\(--pane-inline\);/);
  assert.doesNotMatch(css, /\.mods-detail-tabs \{[^}]*border-bottom:/);
  assert.ok(d.children.indexOf(section(h, 'warnings')) < d.children.indexOf(h.nodes.modsTabPanel));
  assert.equal(h.nodes.modsTabPanel.children[0].getAttribute('data-section'), 'inmap');
  assert.match(section(h, 'requirements').textContent, /Needs g_useImageBlackList +0 g_useResourceBlackList +0/);
  assert.equal(section(h, 'requirements').all('settings-group-card').length, 0, 'syntax tokens contain only text');
  assert.match(section(h, 'requirements').textContent, /Commands when used echo gates on Commands when no longer used echo gates off/);
  assert.match(section(h, 'changes').textContent, /Loads the game's sfx_vega sounds, which SnapMap leaves out, for a map that uses it\. sfx_vega : loaded \(41 ms\)/);
  assert.equal(section(h, 'warnings').textContent, 'Warnings ' + v4.mods[1].warnings[0]);
  /* nothing changed, nothing borrowed, no console settings, no published maps -> empty technical sections omitted */
  h.ui.select('Arena Gates (old)');
  assert.equal(section(h, 'changes'), undefined);
  assert.equal(section(h, 'borrows'), undefined);
  assert.equal(section(h, 'technical'), undefined);
});
test('Toybox actions copy the entity ID and open the selected declaration on request', () => {
  const copied = [];
  const doc = clone(v4), h = harness({copy: text => copied.push(text)});
  const b = doc.mods[0];
  b.tiles = ['first', 'second'].map(name => ({name, entityDef: 'mods/alexrimp/' + name, category: 'demons', previewImage: 'materials/imp',
    file: 'decls/snapeditorentitydef/' + name + '.decl'}));
  shown(h, doc);
  h.ui.select(b.key);
  const tiles = h.nodes.modsDetail.all('mods-tile');
  assert.equal(tiles.length, 2);
  assert.equal(h.sent.filter(m => m.action === 'modTile').length, 1);
  h.ui.onMessage({kind: 'modsActionResult', action: 'modTile', data: {ok: true, uri: 'data:image/png;base64,AQ=='}});
  assert.ok(tiles.every(t => t.tags('img').length === 1));
  tiles[0].click();
  assert.equal(tiles[0].getAttribute('aria-expanded'), 'true');
  tiles[1].click();
  assert.equal(tiles[0].getAttribute('aria-expanded'), 'false');
  assert.equal(h.nodes.modsTabOverview.getAttribute('aria-selected'), 'true');
  const buttons = h.nodes.modsDetail.all('mods-tile-actions')[0].tags('button');
  buttons[0].click();
  assert.deepEqual(copied, ['mods/alexrimp/second']);
  buttons[1].click();
  assert.equal(h.ui.state().files.want, b.tiles[1].file);
  assert.equal(h.nodes.modsTabFiles.getAttribute('aria-selected'), 'true');
});
test('details: the same-files hint is informational', () => {
  const h = live();
  h.ui.select('Arena Gates');
  const hint = h.nodes.modsDetail.all('mods-same')[0];
  assert.equal(hint.textContent, 'Carries 5 files that Arena Gates (old) also carries. They stay two separate mods.');
  assert.equal(iconOf(rowOf(h, 'Arena Gates')), 'ok', 'a hint, not attention');
  h.ui.select('alex.r2-imp');
  assert.equal(h.nodes.modsDetail.all('mods-same').length, 0);
});
test('details: a mod that cannot be used says what is wrong and what to do, plainly', () => {
  const h = live();
  h.ui.select('Broken Barrels');
  const s = h.nodes.modsDetail.all('mods-detail-sentence')[0];
  assert.match(s.className, /warn/);
  assert.match(s.textContent, /^This mod could not be built: .*; fix that in its folder and press Refresh\.$/);
  assert.deepEqual(h.nodes.modsTabPanel.children.map(n => n.getAttribute('data-section')),
                   ['inmap'], 'no derived facts or empty sections for an unbuilt mod');
  assert.deepEqual(h.nodes.modsDetail.all('mods-detail-pills')[0].children.map(n => n.textContent), ['Needs attention']);
  assert.match(h.nodes.modsDetail.all('mods-detail-pills')[0].children[0].className, /\bwarn\b/);
  assert.ok(!h.nodes.modsPublishBtn, 'a mod that needs attention offers no Publish');
  const im = inMap(h);
  assert.equal(im.state, 'out');
  assert.deepEqual(im.buttons, [], 'broken mod shows a calm line instead of a disabled button card');
  assert.match(im.box.textContent, /Fix the issue above before using this mod in a map\./);
});
test('a folder refused before anything was built says Not built, never a count or size of zero, and can be opened or removed', () => {
  const h = live();
  const broken = v4.mods.filter(b => b.key === 'Broken Barrels')[0];
  assert.deepEqual([broken.state, broken.files, broken.size], ['attention', 0, 0], 'the fixture mod was refused before a build');
  assert.equal(rowOf(h, 'Broken Barrels').all('mods-row-sub')[0].textContent, 'Not built');
  h.ui.select('Broken Barrels');
  const d = h.nodes.modsDetail;
  const meta = d.all('mods-hero-meta')[0].textContent;
  assert.ok(meta.indexOf('Not built') >= 0, 'the details say Not built');
  assert.ok(!/0 files|0 B/.test(d.textContent + h.nodes.modsList.textContent), 'no "0 files (0 B)" and no "0 B" for a folder that is only not built');
  const btns = h.nodes.modsDetailActions.tags('button');
  assert.deepEqual(btns.map(b => b.textContent), ['Open folder', 'Open in Doomforge', 'Remove folder']);
  assert.deepEqual(btns.map(b => b.tags('svg').length), [1, 0, 1]);
  assert.match(btns[2].className, /danger/);
  btns[0].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openFolder', arg: 'Broken Barrels'});
  btns[1].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openDoomforge', arg: 'Broken Barrels'});
  assert.equal(h.ui.state().busy, '', 'Open in Doomforge does not lock busy');
  /* its progress lines speak of the folder too; a built mod's keep the uninstall wording */
  assert.equal(h.ui.busyText('uninstallPreview', 'Broken Barrels'), 'Reading what removing it changes...');
  assert.equal(h.ui.busyText('uninstall', 'Broken Barrels'), 'Removing the folder...');
  assert.equal(h.ui.busyText('uninstall', 'bare-hands'), 'Uninstalling...');
  assert.equal(h.ui.busyText('rescan', 'Broken Barrels'), 'Reading your mods and building what changed...');
  btns[2].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'uninstallPreview', arg: 'Broken Barrels'});
  assert.equal(h.nodes.modsMapHost.all('modal-title')[0].textContent, 'Remove Broken Barrels from this computer?');
  /* the confirmation speaks of a folder throughout: nothing is installed, so nothing is uninstalled */
  const notes = h.nodes.modsMapHost.all('mods-note').map(n => n.textContent);
  assert.ok([modsTab.SCOPE.folderUsed, modsTab.SCOPE.folderUnused].includes(notes[0]), notes[0]);
  assert.match(notes[1], /Recycle Bin by hand\. Removing it:$/);
  assert.ok(!notes.some(t => /[Uu]ninstall|the mod\b/.test(t)), notes.join(' / '));
  assert.match(modsTab.uninstallHead({install: {undoCleared: true}}, false), /^Undo history is cleared\. .* Uninstalling:$/);
  assert.match(modsTab.uninstallHead({}, true), /^The folder can be restored .* Removing it:$/);
  const items = h.nodes.modsMapHost.tags('li').map(n => n.textContent);
  assert.equal(items[items.length - 1], 'Moves its folder, Broken Barrels, to the Windows Recycle Bin.');
  assert.equal(modalButtons(h)[1].textContent, 'Remove folder');
  modalButtons(h)[1].click();
  assert.equal(rowOf(h, 'Broken Barrels'), undefined, 'the folder is gone from the list');
  /* the rule is the state and the two zeroes together, whatever the cause */
  const N = b => modsTab.normalize({mods: [b]}).mods[0];
  assert.equal(modsTab.unbuilt(N({key: 'a', state: 'attention', files: 0, size: 0})), true);
  assert.equal(modsTab.unbuilt(N({key: 'a', state: 'attention', files: 3, size: 900})), false, 'a built mod that needs attention keeps its count');
  assert.equal(modsTab.unbuilt(N({key: 'a', state: 'ready', files: 0, size: 0})), false);
  assert.equal(modsTab.carriedText(N({key: 'a', state: 'attention', files: 3, size: 900})), '3 files (900 B)');
  assert.equal(modsTab.subText(N({key: 'a', state: 'attention', files: 3, size: 900})), '900 B');
  assert.equal(modsTab.carriedText(N({key: 'a', state: 'ready', files: 1, size: 2100})), '1 file (2.1 KB)');
  /* a ready mod keeps Open folder, Open in Doomforge, Uninstall */
  h.ui.select('Arena Gates');
  assert.deepEqual(h.nodes.modsDetailActions.tags('button').map(b => b.textContent).slice(-3), ['Open folder', 'Open in Doomforge', 'Uninstall']);
});
test('a folder with no mod in it and no file says it is empty, and offers the local folder actions', () => {
  const doc = clone(v4);
  doc.mods.push({key: 'leftover', salt: '', name: '', folder: 'leftover', group: '', state: 'attention', cause: 'This folder is empty.',
                 size: 0, files: 0});
  const h = harness();
  shown(h);
  h.ui.onMessage({kind: 'mods', data: doc});
  h.ui.select('leftover');
  const d = h.nodes.modsDetail;
  assert.equal(d.all('mods-detail-sentence')[0].textContent, 'This folder is empty.');
  assert.ok(d.textContent.indexOf('Run the Snapmap+ installer') < 0);
  assert.ok(d.all('mods-hero-meta')[0].textContent.indexOf('Not built') >= 0);
  assert.deepEqual(d.all('mods-detail-actions').length ? [] : h.nodes.modsDetailActions.tags('button').map(b => b.textContent).slice(-3),
                   ['Open folder', 'Open in Doomforge', 'Remove folder']);
});
test('a notice is about the map it was raised on: another map, or the map closing, clears the status line', () => {
  const h = harness();
  shown(h);
  h.ui.onMessage({kind: 'mods', data: v4});
  const notice = 'Arena Gates is now used by the whole of Hell Guard Arena; save the map to keep it.';
  const say = () => h.ui.onMessage({kind: 'modsActionResult', action: 'mapAddMod', ok: true, message: notice, data: {}});
  say();
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h.nodes.modsStatus.textContent, notice, 'the same map: the notice stays');
  const edited = clone(v4);
  edited.gen++;
  edited.map.entities++;
  h.ui.onMessage({kind: 'mods', data: edited});
  assert.equal(h.nodes.modsStatus.textContent, notice, 'an edit of the same map keeps it');
  const other = clone(v4);
  other.map.session++;
  other.map.name = 'Another Map';
  h.ui.onMessage({kind: 'mods', data: other});
  assert.equal(h.nodes.modsStatus.textContent, '', 'another map is open: the notice is gone');
  assert.equal(h.nodes.modsStatus.className, 'mods-status');
  /* the same file opened again is another opening */
  say();
  const again = clone(other);
  again.map.session++;
  h.ui.onMessage({kind: 'mods', data: again});
  assert.equal(h.nodes.modsStatus.textContent, '', 'the map opened again: the notice is gone');
  /* the map closes */
  say();
  const closed = clone(again);
  closed.map = {entities: -1, session: again.map.session, names: 0, rows: [], placed: []};
  h.ui.onMessage({kind: 'mods', data: closed});
  assert.equal(h.nodes.modsStatus.textContent, '', 'the map closed: the notice is gone');
  /* a running action's own line is not a notice about a map */
  h.nodes.modsRefreshBtn.click();
  const busyLine = h.nodes.modsStatus.textContent;
  assert.equal(busyLine, 'Reading your mods and building what changed...');
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h.nodes.modsStatus.textContent, busyLine, 'a document while an action runs leaves its progress line');
});
/* ---- the In this map block: a mod and the open map, in one state, with the one action it allows ------ */
const IN_MAP = modsTab.MAP_STATE.inPrefix;
test('In this map: no map open says so for every mod, and offers nothing', () => {
  const closed = clone(v4);
  closed.map = {entities: -1, names: 0, rows: [], placed: []};
  const h = live(closed);
  for (const b of modsTab.normalize(closed).mods) {
    h.ui.select(b.key);
    const im = inMap(h);
    if (b.key === 'Editor Grid') { assert.equal(im.state, 'editorOnly', 'an editor tweak is never in a map, open or not'); continue; }
    if (b.key === 'Broken Barrels') { assert.equal(im.state, 'noMap'); assert.deepEqual(im.buttons, []); continue; }
    assert.equal(im.state, 'noMap', b.name);
    assert.equal(im.head, 'No map open');
    assert.deepEqual(im.buttons, [], b.name + ': nothing to press without a map');
  }
  h.ui.select('alex.r2-imp');
  assert.equal(inMap(h).box.all('mods-line')[0].textContent, 'Open a map in the editor, then place its objects from the Toybox.');
  h.ui.select('bare-hands');
  assert.equal(inMap(h).box.all('mods-line')[0].textContent, 'Open a map in the editor to use it in the whole map.');
  assert.ok(rows(h).every(n => iconOf(n) !== 'map' && n.getAttribute('data-in-map') === null));
  assert.equal(modsTab.mapState(null, {editorRows: 1, modules: 0, facts: null}).state, 'noMap');
  assert.equal(modsTab.mapState({open: false, mods: []}, {editorRows: 0, modules: 0, facts: null}).state, 'noMap');
});
test('In this map: out of the map, a mod with objects to place only says to place them', () => {
  const h = live();
  h.ui.select('Arena Gates');
  const im = inMap(h);
  assert.equal(im.state, 'out');
  assert.equal(im.head, 'Not in this map');
  assert.equal(im.box.all('mods-section-head')[0].textContent, 'Not in this map');
  assert.deepEqual(im.box.all('mods-line').map(n => n.textContent), ['Place its objects from the Toybox; the map then carries their pieces.']);
  assert.deepEqual(im.buttons, [], 'it has Toybox rows to place: no Use in this map');
  assert.equal(im.box.all('mods-inmap-actions').length, 0, 'no actions row at all');
  for (const [what, edit] of [['modules', b => { b.modules = 2; }],
                              ['encounters', b => { b.facts = {adds: 0, registries: {conductor: ['mods/barehand/imp']}}; }]]) {
    const d = withMapMods(v4.map.mods.filter(r => r.salt !== 'barehand'));
    edit(d.mods.find(b => b.key === 'bare-hands'));
    const g = live(d);
    g.ui.select('bare-hands');
    assert.equal(inMap(g).state, 'out', what);
    assert.deepEqual(inMap(g).buttons, [], what + ' are placed, not used as a whole');
    assert.equal(modsTab.placeable(modsTab.normalize(d).mods.find(b => b.key === 'bare-hands')), true);
  }
  assert.equal(modsTab.placeable({editorRows: 0, modules: 0, facts: null}), false);
  assert.equal(modsTab.placeable(null), false);
});
test('In this map: Apply to map adds a whole-map rule',  () => {
  const d = withMapMods(v4.map.mods.filter(r => r.salt !== 'barehand'));
  const h = live(d);
  h.ui.select('bare-hands');
  const im = inMap(h);
  assert.equal(im.state, 'out');
  assert.deepEqual(im.box.all('mods-line').map(n => n.textContent), ['It has nothing to place, so a map uses it as a whole.']);
  assert.equal(im.toggle, undefined);
  assert.equal(im.buttons[0].textContent, 'Apply to map');
  im.buttons[0].click();
  assert.deepEqual(h.sent.filter(m => m.cmd === 'modsAction').slice(-1)[0], {cmd: 'modsAction', action: 'mapAddMod', arg: 'bare-hands'});
  assert.equal(h.toasts.pop().text, 'Bare Hands is now used by the whole of Hell Guard Arena; save the map to keep it.');
  const after = inMap(h);
  assert.equal(after.state, 'map', 'the document drives it');
  assert.equal(after.head, 'The whole map uses it');
  assert.equal(after.buttons[0].textContent, 'Remove from map');
  assert.equal(iconOf(rowOf(h, 'bare-hands')), 'map');
  const busy = harness();
  shown(busy, d);
  busy.ui.select('bare-hands');
  assert.equal(inMap(busy).buttons[0].disabled, false);
  busy.nodes.modsRefreshBtn.click();
  assert.equal(busy.ui.state().busy, 'rescan');
  assert.equal(inMap(busy).buttons[0].disabled, true, 'held while another action runs');
});
test('In this map: a mod used as a whole, or whose objects the map places, can be removed from the map; the dry run drives it', () => {
  const h = live();
  h.ui.select('bare-hands');
  let im = inMap(h);
  assert.equal(im.state, 'map');
  assert.equal(im.head, 'The whole map uses it');
  assert.equal(im.buttons[0].textContent, 'Remove from map');
  im.buttons[0].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'mapRemoveModPreview', arg: 'bare-hands'});
  assert.equal(h.ui.state().modal.page, 'confirm');
  assert.equal(h.nodes.modsMapHost.all('modal-title')[0].textContent, 'Remove Bare Hands from Hell Guard Arena?');
  assert.deepEqual(modalButtons(h).map(b => b.textContent), ['Cancel', 'Remove from map']);
  modalButtons(h)[0].click();
  assert.equal(h.ui.state().modal.open, false, 'started from the details pane: Cancel closes the dialog');
  h.ui.select('bare-hands');
  inMap(h).buttons[0].click();
  modalButtons(h)[1].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'mapRemoveMod', arg: 'bare-hands'});
  assert.equal(h.ui.state().modal.open, false, 'started from the details pane: the dialog closes');
  assert.match(h.toasts.pop().text, /^Removed Bare Hands from Hell Guard Arena: 0 objects deleted\./);
  im = inMap(h);
  assert.equal(im.state, 'out');
  assert.equal(im.buttons[0].textContent, 'Apply to map');
  /* the objects the map places */
  h.ui.select('alex.r2-imp');
  im = inMap(h);
  assert.equal(im.state, 'objects');
  assert.equal(im.head, '1 object placed: Imp (R2)');
  assert.deepEqual(im.buttons.map(b => b.textContent), ['Remove from map']);
  h.ui.select('campaign-interactables\\doors');
  assert.equal(inMap(h).head, '2 objects placed: Blast door, Lift door');
  /* a mod used as a whole that also has objects placed says both */
  const both = withMapMods(v4.map.mods.map(r => r.salt === 'doorsx8q' ? Object.assign({}, r, {usesMap: true}) : r));
  const g = live(both);
  g.ui.select('campaign-interactables\\doors');
  assert.equal(inMap(g).state, 'map');
  assert.equal(inMap(g).head, 'The whole map uses it, and 2 objects placed: Blast door, Lift door');
});
test('In this map: every mod in the map can be removed, also a row an earlier save left with nothing placed', () => {
  const d = clone(v4);
  d.map.mods.push(mapRow({key: 'Arena Gates', salt: 'gatesk2m', name: 'Arena Gates', size: 412000}));
  const h = live(d);
  h.ui.select('Arena Gates');
  const im = inMap(h);
  assert.equal(im.state, 'listed');
  assert.equal(im.head, 'Listed, with nothing of it placed');
  assert.deepEqual(im.buttons.map(b => b.textContent), ['Remove from map'], 'a mod in the map is never without Remove from map');
  assert.ok(im.box.textContent.indexOf('An earlier save listed it. The next save drops it, or remove it now.') >= 0);
  assert.equal(iconOf(rowOf(h, 'Arena Gates')), 'map', 'the row shows the map glyph for it too');
  assert.equal(rowOf(h, 'Arena Gates').title, 'Ready to use. In this map: listed, with nothing of it placed.');
  /* no state of a mod in the open map is without the action, and no text says another mod needs it */
  for (const row of [mapRow({}), mapRow({placedCount: 2, objects: ['Gate', 'Lift']}), mapRow({usesMap: true, nothingPlaced: true}),
                     mapRow({placedModules: 1})]) {
    const x = live(withMapMods([Object.assign(row, {key: 'Arena Gates', salt: 'gatesk2m', name: 'Arena Gates'})]));
    x.ui.select('Arena Gates');
    assert.deepEqual(inMap(x).buttons.map(b => b.textContent), ['Remove from map'], JSON.stringify(row));
    assert.ok(!/needed by|viaNeeds/i.test(x.nodes.modsDetail.textContent + x.nodes.modsList.textContent));
  }
  /* the placed pieces only: modules count as objects */
  const mods = withMapMods([mapRow({key: 'Arena Gates', salt: 'gatesk2m', placedModules: 2})]);
  const m = live(mods);
  m.ui.select('Arena Gates');
  assert.equal(inMap(m).state, 'objects');
  assert.equal(inMap(m).head, '2 objects placed');
});
test('In this map: an editor tweak is never in a map, whatever the map lists', () => {
  const d = clone(v4);
  d.map.mods.push(mapRow({key: 'Editor Grid', salt: 'edgrid4t', name: 'Editor Grid', usesMap: true}));
  for (const data of [v4, d]) {
    const h = live(data);
    h.ui.select('Editor Grid');
    const im = inMap(h);
    assert.equal(im.state, 'editorOnly');
    assert.equal(im.head, 'Editor-only mod');
    assert.deepEqual(im.box.all('mods-line').map(n => n.textContent), ["It changes only this computer's editor; a map never carries it."]);
    assert.deepEqual(im.buttons, []);
    assert.equal(iconOf(rowOf(h, 'Editor Grid')), 'ok', 'no map glyph on its row');
  }
});
test('In this map: a mod is matched to the map by its salt without case, then by its folder; two folders of one salt both show it', () => {
  const imp = modsTab.normalize(v4).mods.find(b => b.key === 'alex.r2-imp');
  const map = modsTab.normalize(v4).map;
  assert.equal(modsTab.mapEntry(map, imp).salt, 'alexrimp');
  assert.equal(modsTab.mapEntry(map, Object.assign({}, imp, {salt: 'ALEXRIMP', key: 'another folder'})).salt, 'alexrimp', 'the salt, not the folder, and without case');
  assert.equal(modsTab.mapEntry(map, Object.assign({}, imp, {salt: 'other', key: 'alex.r2-imp'})).salt, 'alexrimp', 'the folder when no salt matches');
  assert.equal(modsTab.mapEntry(map, Object.assign({}, imp, {salt: 'other', key: 'other'})), null);
  assert.equal(modsTab.mapEntry(map, Object.assign({}, imp, {salt: '', key: ''})), null, 'an empty salt and an empty folder match nothing');
  assert.equal(modsTab.mapEntry({open: false, mods: map.mods}, imp), null, 'no entry without an open map');
  assert.equal(modsTab.mapEntry(null, imp), null);
  assert.equal(modsTab.mapEntry(map, null), null);
  /* the map's own entry for Spiked Walls has no folder: the salt finds it */
  assert.equal(modsTab.mapEntry(map, {salt: 'JOGUARDS', key: ''}).name, 'Spiked Walls');
  /* two folders of one salt: the player's own and another build of it */
  const d = clone(v4);
  const twin = Object.assign(clone(d.mods.find(b => b.key === 'alex.r2-imp')), {key: 'older\\imp copy', folder: 'older\\imp copy', group: 'older'});
  d.mods.push(twin);
  const h = live(d);
  assert.equal(h.nodes.modsBadge.textContent, '8');
  for (const key of ['alex.r2-imp', 'older\\imp copy']) {
    assert.equal(iconOf(rowOf(h, key)), 'map', key);
    h.ui.select(key);
    assert.equal(inMap(h).state, 'objects', key);
    assert.equal(inMap(h).buttons[0].textContent, 'Remove from map');
  }
  /* the folder fallback: an entry without a salt names the mod's folder */
  const byKey = withMapMods([mapRow({key: 'Arena Gates', salt: '', name: 'Arena Gates', usesMap: true})]);
  const k = live(byKey);
  k.ui.select('Arena Gates');
  assert.equal(inMap(k).state, 'map');
  /* the tab's one question for the Prefabs tab: a state by namespace, without case */
  const ui = h.ui;
  assert.equal(ui.mapStateOf('alexrimp').state, 'objects');
  assert.equal(ui.mapStateOf('ALEXRIMP').state, 'objects');
  assert.equal(ui.mapStateOf('barehand').state, 'map');
  assert.equal(ui.mapStateOf('gatesk2m').state, 'out');
  assert.equal(ui.mapStateOf('edgrid4t').state, 'editorOnly');
  assert.equal(ui.mapStateOf('joguards').state, 'objects', 'a mod the map lists and the player has not installed');
  assert.equal(harness().ui.mapStateOf('alexrimp'), null, 'nothing before the first document');
  const closed = clone(v4);
  closed.map = {entities: -1, names: 0, rows: [], placed: []};
  assert.equal(live(closed).ui.mapStateOf('alexrimp').state, 'noMap');
});
test('In this map: flat section after hero and hoisted warnings, consistent across mods', () => {
  const data = clone(v4);
  data.mods.find(b => b.key === 'campaign-interactables\\doors').restartBanks = ['doors_sfx.bnk'];
  data.map.mods.push(mapRow({key: 'Arena Gates', salt: 'gatesk2m', name: 'Arena Gates'}));
  const closed = clone(data);
  closed.map = {entities: -1, names: 0, rows: [], placed: []};
  for (const d of [data, closed]) {
    const h = live(d);
    h.ui.select('');
    assert.equal(h.nodes.modsDetail.all('mods-inmap').length, 0, 'nothing selected: no block');
    for (const b of modsTab.normalize(d).mods) {
      h.ui.select(b.key);
      const kids = h.nodes.modsDetail.children;
      const hero = kids[0];
      assert.match(hero.className, /\bst-section\b.*\bmods-hero\b/, b.name);
      assert.equal(hero.all('mods-detail-head').length, 1);
      assert.equal(hero.all('mods-detail-desc')[0].textContent, b.description);
      assert.equal(kids[1].getAttribute('role'), 'tablist');
      if (b.sameFilesAs) assert.equal(h.nodes.modsDetail.all('mods-same').length, 1);
      const box = h.nodes.modsTabPanel.children[0];
      assert.equal(box.id, 'modsInMap');
      assert.match(box.className, /settings-group-card/);
      assert.ok(box.getAttribute('data-state'), b.name);
      assert.equal(box.children[0].all('st-pill').length, 0, 'no duplicate state pill in This map head');
    }
  }
  assert.ok(!/modsUseBtn/.test(source), 'no Use button of the head any more');
});
test('In this map: a copy of the mod the map holds as published says so; another installed version offers Update', () => {
  const d = clone(v4);
  d.map.mods[0].pinned = true;
  const h = live(d);
  h.ui.select('alex.r2-imp');
  let im = inMap(h);
  assert.deepEqual(im.box.all('mods-line').map(n => n.textContent),
                   ['The map holds its own published copy of this mod.']);
  assert.deepEqual(im.buttons.map(b => b.textContent), ['Remove from map'], 'no update line, no Update button');
  d.map.mods[0].update = 'This map uses another version of R2 Imp copy than the one you have.';
  const u = live(d);
  u.ui.select('alex.r2-imp');
  im = inMap(u);
  assert.equal(im.box.all('mods-inmap-update-text').length, 0);
  assert.deepEqual(im.buttons.map(b => b.textContent), ['Remove from map']);
  /* a mod that is not used has neither line */
  u.ui.select('Arena Gates');
  assert.deepEqual(inMap(u).buttons, []);
  assert.ok(!inMap(u).box.textContent.includes('published copy'));
});
test('library controls use stable ids across local and Workshop mods, independently of map choices', () => {
  for (const workshop of [false, true]) {
    const h = harness();
    const data = withMapMods([]);
    const mod = {key: workshop ? 'workshop/skin1234' : 'My Skins', salt:'skin1234', name:'Skins',
                 state:'ready', hasFolder:true, placeable:true, editorRows:0, modules:0};
    data[workshop ? 'workshopMods' : 'mods'] = [mod];
    shown(h, data);
    h.ui.select(mod.key);
    assert.equal(inMap(h).buttons.length, 0);
    const toggle = h.nodes.modsDetail.all('ti-toggle-input')[0];
    assert.equal(toggle.getAttribute('role'), 'switch');
    assert.equal(toggle.checked, true);
    toggle.checked = false;
    toggle.dispatch('change');
    assert.deepEqual(h.sent.at(-1), {cmd:'modsAction', action:'disableMod', arg:'skin1234'});
    assert.ok(toggle.disabled);
    assert.equal(toggle.checked, false);
    assert.equal(toggle.getAttribute('aria-busy'), 'true');
    assert.equal(h.nodes.modsDetail.all('ti-toggle-text')[0].textContent, 'Disabling...');
    answer(h, data);
    assert.equal(h.nodes.modsDetail.all('ti-toggle-input')[0].checked, false);
    h.ui.onMessage({kind:'modsActionResult', action:'disableMod', ok:false, message:'Map uses mod.'});
    const retry = h.nodes.modsDetail.all('ti-toggle-input')[0];
    assert.ok(retry.checked && !retry.disabled);
    retry.checked = false;
    retry.dispatch('change');
    h.ui.onMessage({kind:'modsActionResult', action:'disableMod', ok:true, message:'Mod disabled.', data:{}});
    assert.equal(retry.checked, false);
    mod.disabled = true;
    answer(h, data);
    assert.equal(h.nodes.modsDetail.all('ti-toggle-input')[0].checked, false);
    assert.equal(rowOf(h, mod.key).all('mods-row-sub')[0].textContent, 'Disabled');
    assert.equal(inMap(h).state, 'disabled');
    const enable = h.nodes.modsDetail.all('ti-toggle-input')[0];
    enable.checked = true;
    enable.dispatch('change');
    assert.deepEqual(h.sent.at(-1), {cmd:'modsAction', action:'enableMod', arg:'skin1234'});
    assert.ok(enable.checked && enable.disabled);
    assert.equal(h.nodes.modsDetail.all('ti-toggle-text')[0].textContent, 'Enabling...');
    h.ui.onMessage({kind:'modsActionResult', action:'enableMod', ok:false, message:'Editor busy.'});
    assert.ok(!enable.checked && !enable.disabled);
    enable.checked = true;
    enable.dispatch('change');
    h.ui.onMessage({kind:'modsActionResult', action:'openFolder', ok:true});
    assert.equal(enable.getAttribute('aria-busy'), 'true');
    h.ui.onMessage({kind:'modsActionResult', action:'enableMod', ok:true, message:'Mod enabled.'});
    assert.ok(enable.checked && !enable.disabled);
    assert.equal(enable.getAttribute('aria-busy'), 'false');
    assert.equal(h.nodes.modsDetail.all('ti-toggle-text')[0].textContent, 'Enabled');
  }
});
test('only known whole-map mods offer Apply to map and disabled maps offer Enable', () => {
  const data = withMapMods([mapRow({name:'Logic', salt:'game1234', state:'disabled'})]);
  data.workshopMods = [{name:'Logic', salt:'game1234', state:'ready', disabled:true}];
  const h = harness();
  shown(h, data);
  const banner = h.nodes.modsMissingBanner;
  assert.match(banner.textContent, /Logic, currently disabled/);
  banner.tags('button')[0].click();
  assert.deepEqual(h.sent.at(-1), {cmd:'modsAction', action:'enableMod', arg:'game1234'});
  const empty = {open:true, mods:[]};
  for (const mod of [{}, {workshop:true, hasFolder:false}, {scripts:{node:true}}, {placeable:true},
                     {workshop:true, hasFolder:true, mapWide:true, placeable:true}])
    assert.equal(modsTab.mapState(empty, mod).action, '');
  assert.equal(modsTab.mapState(empty, {workshop:true, hasFolder:true, mapWide:true}).action, 'use');
});
test('placed mods expose no second switch or manual opt-in', () => {
  const d = clone(v4);
  d.mods.filter(b => b.salt === 'alexrimp').forEach(b => { b.rules = [{root: 'map'}]; });
  const h = live(d);
  h.ui.select('alex.r2-imp');
  const box = inMap(h).box;
  const sw = box.all('mods-switch');
  assert.equal(sw.length, 0);
  for (const b of [{editorRows: 1}, {modules: 1}, {facts: {conductor: ['One']}}]) {
    const state = modsTab.mapState({open: true, mods: []}, b);
    assert.equal(state.state, 'out');
    assert.equal(state.action, '');
  }
  assert.doesNotMatch(box.textContent, /Use in this map|Map rules|Changes for the whole map/);
});
test('the open map follows the document: placing, deleting and undoing move every glyph and block at once', () => {
  const h = live();
  h.ui.select('alex.r2-imp');
  assert.equal(inMap(h).state, 'objects');
  const next = clone(v4);
  next.map.mods = next.map.mods.filter(r => r.salt !== 'alexrimp');
  h.ui.onMessage({kind: 'mods', data: next});
  assert.equal(inMap(h).state, 'out', 'the last object deleted: the block, selected, follows');
  assert.equal(iconOf(rowOf(h, 'alex.r2-imp')), 'ok');
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(inMap(h).state, 'objects');
  assert.equal(iconOf(rowOf(h, 'alex.r2-imp')), 'map');
});
test('an author never needs the salt: no Copy mod id, and the folder rule said where they look', () => {
  const h = harness();
  shown(h);
  h.ui.select('alex.r2-imp');
  assert.equal(h.nodes.modsDetail.all('mods-copy-id').length, 0);
  assert.ok(!/Copy mod id|mod id/i.test(source), 'no Copy mod id and no "mod id" anywhere in the page code');
  assert.equal(modsTab.folderRuleText('Crate Pack'),
      'Put each new file in the folder for what it is (materials, images, meshes, animations, effects, entities, sounds, scripts), and in your files name it by that folder and its path, as in materials/crate.');
  h.ui.clearSelection();
  assert.equal(h.nodes.modsDetail.className, 'panel-body placeholder');
  assert.equal(h.nodes.modsDetail.all('mods-detail-empty').length, 1);
  assert.ok(h.nodes.modsDetail.textContent.indexOf('Select a mod from the list to see its details.') >= 0);
});
test('details: a folder of editor tweaks only has no map action', () => {
  const h = live();
  h.ui.select('Editor Grid');
  assert.deepEqual(inMap(h).buttons, []);
  assert.equal(section(h, 'requirements'), undefined, 'no empty Console settings section');
  assert.match(section(h, 'changes').textContent, /Tweaks 1 editor file on this computer only/);
  h.ui.select('alex.r2-imp');
  assert.equal(inMap(h).buttons[0].textContent, 'Remove from map');
  assert.equal(section(h, 'requirements'), undefined, 'no empty Console settings section');
  h.ui.select('Arena Gates');
  assert.ok(section(h, 'requirements').textContent.includes(modsTab.NEEDS_NOTE));
});
test('details colour: own paths, game files, edit counts, settings and Toybox rows', () => {
  assert.deepEqual(modsTab.pathParts('generated/decls/entitydef/mods/alexrimp/imp_copy.decl', ['alexrimp']).map(p => [p.text, p.cls]),
                   [['generated/decls/entitydef/', 'mk-dir'], ['mods/alexrimp/', 'mk-own'], ['imp_copy.decl', '']]);
  assert.deepEqual(modsTab.pathParts('models/monsters/imp/imp.lwo', ['alexrimp']).map(p => [p.text, p.cls]),
                   [['models/monsters/imp/', 'mk-dir'], ['imp.lwo', 'mk-game']]);
  assert.equal(modsTab.valueClass('0'), 'mk-num');
  assert.equal(modsTab.valueClass('on'), 'mk-str');
  const h = live();
  h.ui.select('alex.r2-imp');
  assert.equal(section(h, 'adds').all('mods-tile').length, 2, 'Toybox tiles');
  assert.equal(section(h, 'adds').all('mk-str').length, 0, 'Toybox rows use neutral text, not terracotta string hue');
  assert.ok(section(h, 'changes').all('mk-set').length >= 1, 'what an edit sets');
});

/* ---- buttons and actions ---------------------------------------------------------------------- */
test('the header and the details head: the buttons the tab has, and no others', () => {
  const h = harness();
  shown(h);
  assert.equal(h.nodes.modsInstallBtn.style.display || '', '', 'Install always shows');
  assert.equal(h.nodes.modsUninstallBtn, null, 'nothing selected: no Uninstall');
  h.ui.select('alex.r2-imp');
  assert.equal(h.nodes.modsUninstallBtn.disabled, false);
  h.nodes.modsRefreshBtn.click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'rescan'});
  assert.equal(h.ui.state().busy, 'rescan');
  assert.ok(h.nodes.modsInstallBtn.disabled && h.nodes.modsRefreshBtn.disabled, 'held while busy');
  assert.equal(h.nodes.modsStatus.textContent, 'Reading your mods and building what changed...', 'a build shows its progress');
  h.ui.onMessage({kind: 'modsProgress', action: 'rescan', phase: 'game'});
  assert.equal(h.nodes.modsStatus.textContent, 'Bringing the change into the game...');
  h.ui.onMessage({kind: 'modsActionResult', action: 'rescan', ok: true, message: '', data: {}});
  assert.equal(h.ui.state().busy, '');
  assert.equal(h.nodes.modsStatus.textContent, '', 'a Refresh with nothing left to do says nothing');
  /* Install is one plain button: the host's one Open dialog takes mod ZIPs and a folder's mod.json; no menu */
  h.nodes.modsInstallBtn.click();
  assert.deepEqual(h.menus, [], 'no menu opens');
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'install'});
  assert.equal(h.ui.state().busy, 'install');
  assert.equal(h.nodes.modsStatus.textContent, 'Installing and building...');
  h.ui.onMessage({kind: 'modsActionResult', action: 'install', ok: false, data: {cancelled: true}});
  assert.equal(h.ui.state().busy, '');
  assert.equal(h.nodes.modsStatus.textContent, '', 'a cancelled picker says nothing');
  /* the foot's path is the button for the mods folder, with the mouse and with the keys */
  assert.equal(h.nodes.modsRoot.getAttribute('role'), 'button');
  assert.equal(h.nodes.modsRoot.textContent, v4.root);
  assert.ok(h.nodes.modsRoot.title.indexOf(v4.root) >= 0, 'its hover names the folder');
  h.nodes.modsRoot.click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openFolder'});
  assert.equal(h.ui.state().busy, '', 'opening a folder never holds the page');
  h.sent.length = 0;
  for (const key of ['Enter', ' ']) {
    const e = h.nodes.modsRoot.dispatch('keydown', {key});
    assert.equal(e.defaultPrevented, true, JSON.stringify(key));
  }
  assert.equal(h.nodes.modsRoot.dispatch('keydown', {key: 'a'}).defaultPrevented, false);
  assert.deepEqual(h.sent, [{cmd: 'modsAction', action: 'openFolder'}, {cmd: 'modsAction', action: 'openFolder'}], 'Enter and Space, no other key');
  h.ui.select('campaign-interactables\\doors');
  h.nodes.modsDetailActions.all('mods-open-folder')[0].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openFolder', arg: 'campaign-interactables\\doors'});
  /* the hero's buttons are held while the tab is busy */
  h.ui.select('alex.r2-imp');
  h.nodes.modsRefreshBtn.click();
  assert.equal(h.nodes.modsUninstallBtn.disabled, true, 'Uninstall is held while busy');
  h.ui.onMessage({kind: 'modsActionResult', action: 'rescan', ok: true, message: '', data: {}});
  assert.equal(h.nodes.modsUninstallBtn.disabled, false);
});
test('Refresh shows what a change still needs, even when quiet; a game part that did not run says so', () => {
  const h = harness();
  shown(h);
  h.nodes.modsRefreshBtn.click();
  const sentence = 'Some of the changes take effect only after you restart DOOM.';
  h.ui.onMessage({kind: 'modsActionResult', action: 'rescan', ok: true, message: sentence,
                  data: {refresh: {needsRestart: 1, needsMapReload: 0}}});
  assert.equal(h.nodes.modsStatus.textContent, sentence);
  assert.deepEqual(h.toasts.pop(), {text: sentence, kind: 'ok'});
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h.nodes.modsStatus.textContent, sentence, 'the document that follows keeps the sentence');
  h.nodes.modsInstallBtn.click();
  h.ui.onMessage({kind: 'modsActionResult', action: 'install', applyPending: true, ok: true, message: 'Installed Late.',
                  data: {key: 'Late'}});
  assert.equal(h.toasts.pop().text, 'Installed Late. ' + modsTab.APPLY_PENDING_TEXT);
});
test('the map modal: the open map\'s details and mods, in plain words', () => {
  const h = live();
  const ov = h.nodes.modsMapModal;
  h.nodes.modsMapBtn.click();
  assert.equal(ov.style.display, 'flex');
  assert.equal(h.nodes.modsMapHost.all('modal-title')[0].textContent, 'Installed Mods');
  const host = h.nodes.modsMapHost;
  assert.ok(html.includes('class="modal st-modal mods-map-modal"'));
  assert.deepEqual(host.children.map(c => c.className.split(' ')[0]), ['st-modal-head', 'st-modal-body']);
  assert.deepEqual(host.all('st-section').map(s => s.getAttribute('data-section')), ['map', 'clashes', 'mapMods']);
  assert.ok(host.all('danger').every(b => b.className.includes('st-btn')));
  assert.equal(host.all('danger-solid').length, 0);
  const t = modalText(h);
  for (const s of ['Name Hell Guard Arena', 'Published Yes, 2026-', 'Mods 4 mods, 5.4 MB'])
    assert.ok(t.indexOf(s) >= 0, s);
  assert.ok(t.indexOf('Saved map') < 0, 'no saved-map id');
  assert.ok(t.indexOf('Its mods') < 0, 'a published map whose content is claimed has no Its mods line');
  assert.ok(t.indexOf('for a player to download') < 0, 'the size is a download only when every row is the map\'s own published copy');
  assert.ok(t.indexOf('Missing for players') < 0);
  const mr = h.nodes.modsMapHost.all('mods-map-row');
  assert.equal(mr.length, 4);
  assert.match(mr[0].textContent, /^R2 Imp copy 1\.8 MB 1 object placed \(Imp \(R2\)\) Also used by timeline: Wave 2: spawn the imps, wire: Relay: all imps dead Remove from map$/);
  assert.match(mr[1].textContent, /^Doors 3\.6 MB 2 objects placed \(Blast door and Lift door\) Remove from map$/);
  assert.equal(iconOf(mr[0]), 'map', 'installed rows show the map glyph');
  assert.equal(iconOf(mr[1]), 'map');
  assert.equal(iconOf(mr[2]), 'warn');
  assert.match(mr[2].textContent, /^Spiked Walls 51 KB 1 object placed \(Spiked wall\); not installed on this computer Remove from map$/);
  assert.equal(iconOf(mr[3]), 'map');
  assert.equal(mr[3].getAttribute('data-uses-map'), 'true');
  assert.match(mr[3].textContent, /^Bare Hands 4\.1 KB The whole map uses it Remove from map$/);
  assert.equal(mr[0].title, 'In this map: 1 object placed (Imp (R2)).');
  assert.equal(mr[2].title, 'not installed on this computer');
  /* a choice between mods names the mods, never their ids */
  const opts = h.nodes.modsMapHost.tags('option').map(o => o.textContent);
  assert.deepEqual(opts, ['The first mod the map lists (R2 Imp copy)', 'R2 Imp copy', 'Doors']);
  assert.ok(modalText(h).indexOf('Search tag') < 0, 'no search tag row: the product keeps it in step');
  h.nodes.modsMapHost.tags('select')[0].value = 'doorsx8q';
  h.nodes.modsMapHost.tags('select')[0].dispatch('change');
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'chooseRegistry', arg: 'entitydef/player/coop/edit/handsModelMPUseDoomHands\tdoorsx8q'});
  assert.match(h.toasts.pop().text, /^This map now uses Doors's version of /);
  /* Escape closes; focus returns to the opener */
  const e = ov.dispatch('keydown', {key: 'Escape'});
  assert.equal(e.defaultPrevented, true);
  assert.equal(ov.style.display, 'none');
  assert.equal(activeElement, h.nodes.modsMapBtn);
  /* no map open */
  const closed = clone(v4);
  closed.map = {entities: -1, names: 0, rows: [], placed: []};
  const c = live(closed);
  c.nodes.modsMapBtn.click();
  assert.match(modalText(c), /Installed Mods Open a map in the editor to see the mods it uses\./);
  assert.equal(inMap((c.ui.select('alex.r2-imp'), c)).state, 'noMap');
});
test('the map modal: what a map uses of a mod, the published copy, and the Mods and Its mods fields', () => {
  /* a row only other objects need has no Remove from map; a mod used as a whole and with objects says both */
  const d = withMapMods([
    mapRow({key: 'Arena Gates', salt: 'gatesk2m', name: 'Arena Gates', size: 412000}),
    mapRow({key: 'bare-hands', salt: 'barehand', name: 'Bare Hands', size: 4210, usesMap: true, objects: ['Gloves'], placedCount: 1}),
    mapRow({key: 'alex.r2-imp', salt: 'alexrimp', name: 'R2 Imp copy', size: 1843230, placedModules: 3, pinned: true})]);
  const h = live(d);
  h.nodes.modsMapBtn.click();
  const mr = h.nodes.modsMapHost.all('mods-map-row');
  assert.equal(mr.length, 3);
  assert.match(mr[0].textContent, /^Arena Gates 402 KB Listed, with nothing of it placed$/);
  assert.equal(mr[0].tags('button').length, 0, 'nothing of it to remove from the map by itself');
  assert.match(mr[1].textContent, /^Bare Hands 4\.1 KB The whole map uses it, and 1 object placed \(Gloves\) Remove from map$/);
  assert.match(mr[2].textContent, /^R2 Imp copy 1\.8 MB 3 objects placed The map holds its own published copy of this mod\. Remove from map$/);
  assert.ok(!/MAP_LEVEL|Used by the whole map, nothing placed/.test(modalText(h)));
  /* Mods: "for a player to download" only when every row is a published copy */
  assert.match(modalText(h), /Mods 3 mods, 2\.2 MB(?! for a player)/);
  const all = withMapMods(v4.map.mods.map(r => Object.assign({}, r, {pinned: true})));
  const p = live(all);
  p.nodes.modsMapBtn.click();
  assert.match(modalText(p), /Mods 4 mods, 5\.4 MB for a player to download/);
  /* Its mods: a published map whose content is not yet claimed; not for a claimed one or a map not published */
  const unclaimed = clone(v4);
  unclaimed.map.uploaded = {claimed: false, at: 0};
  const u = live(unclaimed);
  u.nodes.modsMapBtn.click();
  assert.match(modalText(u), /Its mods Snapmap\+ sends its mod content to the mod store the next time DOOM starts\./);
  const draft = clone(v4);
  delete draft.map.published;
  delete draft.map.uploaded;
  const dr = live(draft);
  dr.nodes.modsMapBtn.click();
  assert.ok(modalText(dr).indexOf('Its mods') < 0, 'a map that is not published sent nothing');
  assert.ok(modalText(dr).indexOf('Published') < 0);
  /* a map that uses no mods */
  const none = withMapMods([]);
  none.map.vanilla = true;
  const n = live(none);
  n.nodes.modsMapBtn.click();
  assert.match(modalText(n), /Mods 0 mods(?!,)/);
  assert.match(modalText(n), /This map uses no mods now; it plays without Snapmap\+\./);
});
test('Remove from map: the dry run drives the confirmation; the document drives the result', () => {
  const h = live();
  h.nodes.modsMapBtn.click();
  const removeBtn = () => h.nodes.modsMapHost.all('mods-map-row')[0].tags('button').find(b => b.textContent === 'Remove from map');
  removeBtn().click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'mapRemoveModPreview', arg: 'alex.r2-imp'});
  assert.equal(h.nodes.modsMapHost.all('modal-title')[0].textContent, 'Remove R2 Imp copy from Hell Guard Arena?');
  const items = h.nodes.modsMapHost.tags('li').map(n => n.textContent);
  assert.match(items[0], /^Deletes 3 placed entities from Hell Guard Arena\. Imp \(R2\) 1/);
  assert.match(items[1], /^Severs 2 wire or timeline references to those entities\./);
  assert.deepEqual(modalButtons(h).map(b => b.textContent), ['Cancel', 'Remove from map']);
  assert.equal(h.nodes.modsMapHost.all('st-modal-foot')[0].all('danger-solid')[0], modalButtons(h)[1]);
  assert.equal(activeElement, modalButtons(h)[0]);
  modalButtons(h)[0].click();
  assert.equal(activeElement, removeBtn(), 'Cancel restores the exact map row');
  removeBtn().click();
  modalButtons(h)[1].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'mapRemoveMod', arg: 'alex.r2-imp'});
  assert.equal(h.nodes.modsMapHost.all('mods-map-row').length, 3);
  assert.match(h.toasts.pop().text, /^Removed R2 Imp copy from Hell Guard Arena: 3 objects deleted\./);
  assert.equal(iconOf(rowOf(h, 'alex.r2-imp')), 'ok', 'the row loses the in-this-map glyph');
});
test('a choice between mods can be cleared; Remove from map is the one wording', () => {
  const h = live();
  h.nodes.modsMapBtn.click();
  const sel = () => h.nodes.modsMapHost.tags('select')[0];
  assert.equal(sel().value, '', 'no choice yet: the first mod the map lists decides');
  sel().value = 'doorsx8q';
  sel().dispatch('change');
  assert.equal(sel().value, 'doorsx8q');
  sel().value = '';
  sel().dispatch('change');
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'chooseRegistry', arg: 'entitydef/player/coop/edit/handsModelMPUseDoomHands\t'});
  assert.equal(sel().value, '', 'cleared');
  assert.ok(!/Delete from map/.test(source), 'every control says Remove from map');
});
test('Apply to map and back, from the block; the backend answers a mod that is used or not installed', () => {
  const h = live(withMapMods(v4.map.mods.filter(r => r.salt !== 'barehand')));
  h.ui.select('bare-hands');
  inMap(h).buttons[0].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'mapAddMod', arg: 'bare-hands'});
  assert.match(h.toasts.pop().text, /^Bare Hands is now used by the whole of Hell Guard Arena; save the map to keep it\.$/);
  assert.equal(inMap(h).buttons[0].textContent, 'Remove from map');
  inMap(h).buttons[0].click();
  assert.equal(h.ui.state().modal.page, 'confirm');
  modalButtons(h)[1].click();
  assert.equal(h.ui.state().modal.open, false, 'started from the details pane: the dialog closes');
  assert.equal(inMap(h).buttons[0].textContent, 'Apply to map');
  h.ui.act('mapAddMod', 'no such mod');
  assert.deepEqual(h.toasts.pop(), {text: 'no such mod is not installed.', kind: 'err'});
  h.ui.act('mapAddMod', 'bare-hands');
  h.ui.act('mapAddMod', 'bare-hands');
  assert.equal(h.toasts.pop().text, 'Bare Hands is already used by the whole of Hell Guard Arena.');
});
test('Uninstall shows five names inline and six behind a disclosure', () => {
  const data = JSON.parse(JSON.stringify(v4));
  const names = ['April', 'Basin', 'City', 'Docks', 'East'];
  Object.assign(data.mods[0], {savedMaps: 5, savedMapNames: names, rawmaps: ['rawmaps\\Plan.json'],
    prefabs: [...names, 'Final'], incomplete: true});
  const h = live(data);
  h.ui.select('alex.r2-imp');
  h.nodes.modsUninstallBtn.click();
  const host = h.nodes.modsMapHost;
  assert(host.all('mods-consequence-names').some(el => el.textContent.includes('April') && el.textContent.includes('East')));
  assert(host.textContent.includes('rawmaps\\Plan.json'));
  assert(host.tags('summary').some(el => el.textContent === 'Show all 6'));
  assert(host.tags('details').some(el => el.textContent.includes('Final') && !el.open));
  assert(host.textContent.includes('could not be checked'));
});
test('Uninstall: the confirmation lists what it does; the folder goes to the Recycle Bin', () => {
  const h = live();
  h.ui.select('alex.r2-imp');
  h.nodes.modsUninstallBtn.click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'uninstallPreview', arg: 'alex.r2-imp'});
  assert.equal(h.nodes.modsMapHost.all('modal-title')[0].textContent, 'Uninstall R2 Imp copy?');
  const items = h.nodes.modsMapHost.tags('li').map(n => n.textContent);
  assert.ok(items.indexOf('Removes 2 Toybox rows from the editor (Imp (R2), Imp (R2, caged)).') >= 0);
  assert.equal(items[items.length - 1], 'Moves its folder, alex.r2-imp, to the Windows Recycle Bin.');
  assert.equal(h.nodes.modsMapHost.all('mods-scope')[0].textContent, modsTab.SCOPE.uninstallUsed);
  modalButtons(h)[1].click();
  assert.equal(rowOf(h, 'alex.r2-imp'), undefined);
  assert.equal(h.ui.state().selectedKey, '');
  assert.equal(h.nodes.modsBadge.textContent, '6');
  /* the consequence lines of the dry run's fields */
  assert.deepEqual(modsTab.consequenceLines(modsTab.normPreview({action: 'uninstall',
    install: {folder: 'older\\Imp copy', savedMaps: 0, keptBuild: 'Imp copy'}})).map(c => c.text),
    ['Moves its folder, older\\Imp copy, to the Windows Recycle Bin.',
     'Another folder of this mod, Imp copy, stays installed; maps that use the mod open with it.']);
  assert.deepEqual(modsTab.consequenceLines(modsTab.normPreview({action: 'uninstall', install: {folder: 'a', savedMaps: 3}})).map(c => c.text),
    ['Moves its folder, a, to the Windows Recycle Bin.',
     '3 of your saved maps use it; they will open without its objects until you restore it from the Recycle Bin.']);
  assert.deepEqual(modsTab.consequenceLines(modsTab.normPreview({action: 'uninstall', install: {folder: 'a', savedMaps: 1}})).map(c => c.text),
    ['Moves its folder, a, to the Windows Recycle Bin.',
     '1 of your saved maps uses it; it will open without its objects until you restore it from the Recycle Bin.']);
  /* a published map: its content in the mod store changes only at the next publish, in the product's words */
  assert.deepEqual(modsTab.consequenceLines(modsTab.normPreview({action: 'mapRemoveModPreview',
    map: {name: 'Arena', entities: [], entityCount: 0, references: [], manifestRow: false, published: true}})).map(c => c.text),
    ["The map's content in the mod store is unaffected until you publish the map again."]);
});

/* ---- the Files view --------------------------------------------------------------------------- */
test('the list has no context menu', () => {
  const h = harness({store: standIn(v4)});
  h.ui.show();
  const e = h.nodes.modsList.dispatch('contextmenu', {pageX: 40, pageY: 90});
  assert.equal(e.defaultPrevented, false);
  assert.deepEqual(h.menus, []);
});
const IMP = 'assets/generated/decls/entitydef/mods/alexrimp/imp_copy.decl';
const FOLDERS = {'alex.r2-imp': {files: [
  {path: 'mod.json', size: 900, kind: 'text', class: 'descriptor', game: false, container: '', inFolder: true, cause: ''},
  {path: IMP, size: 1200, kind: 'text', class: 'add', game: false, container: '', inFolder: true, cause: ''},
  {path: 'assets/generated/decls/entitydef/mods/alexrimp/broken.decl', size: 0, kind: 'text', class: '', game: false, container: '',
   inFolder: true, cause: 'This mod could not be built: the file is empty; fix that in its folder and press Refresh.'},
  {path: 'assets/models/monsters/imp/imp.lwo', size: 2048, kind: 'binary', class: 'borrow', game: true,
   container: 'gameresources', inFolder: false, cause: ''},
  {path: 'assets/generated/decls/entitydef/player/coop.decl', size: 300, kind: 'text', class: 'edit', game: false,
   container: '', inFolder: true, cause: ''}],
  texts: {'mod.json': '{\r\n  "name": "R2 Imp copy"\r\n}\r\n', [IMP]: '{\r\n\tinherit = "ai/demon/imp";\r\n}\r\n'}}};
test('Files closes binary previews on hide and restores the selected file on return', () => {
  const folders = clone(FOLDERS), events = [];
  const mod = folders['alex.r2-imp'];
  mod.previewId = 42;
  mod.files.push({path:'test.bnk', kind:'binary', inFolder:true});
  const h = harness({store:standIn(v4, folders), preview(pane, file, id) {
    events.push([file.path, id]);
    return () => events.push('close');
  }});
  h.ui.show();
  h.ui.select('alex.r2-imp');
  h.nodes.modsTabFiles.click();
  const select = path => h.nodes.modsTabPanel.all('mf-item').find(n => n.title === path).click();
  select('test.bnk');
  assert.deepEqual(events, [['test.bnk', 42]]);
  h.ui.hide();
  assert.equal(events[1], 'close');
  h.ui.show();
  assert.deepEqual(events[2], ['test.bnk', 42]);
  select('mod.json');
  assert.equal(events[3], 'close');
  assert.ok(!h.sent.some(m => m.action === 'modFileText' && m.arg.endsWith('test.bnk')));
});
test('Files shows local paths with semantic icons and read-only text', () => {
  const h = harness({store: standIn(v4, FOLDERS)});
  h.ui.show();
  h.ui.select('alex.r2-imp');
  h.nodes.modsTabFiles.click();
  assert.equal(h.nodes.modsTabFiles.getAttribute('aria-selected'), 'true');
  assert.deepEqual(h.sent.filter(m => m.action === 'modFiles'), [{cmd: 'modsAction', action: 'modFiles', arg: 'alex.r2-imp'}]);
  const st = h.ui.state();
  assert.equal(st.busy, '', 'a read never holds the page busy');
  assert.equal(st.files.selected, 'assets/generated/decls/entitydef/mods/alexrimp/broken.decl', 'the file a problem names first');
  const host = h.nodes.modsTabPanel;
  assert.equal(host.getAttribute('role'), 'tabpanel');
  const tree = host.all('mf-list')[0];
  assert.ok(tree.all('pf-folder-head').length);
  assert.match(css, /\.mf-list \{ padding: 3px 0 8px;/, 'the rows span the filter width');
  assert.equal(tree.all('pf-open').length, 0, 'all folders start closed, including the path to a file with a warning');
  assert.equal(tree.all('mf-g')[0].getAttribute('aria-label'), 'A file in this folder has a problem');
  assert.equal(tree.all('mf-g')[0].title, '', 'folder icons inherit the path tooltip');
  const expandTo = path => {
    while (!tree.all('mf-item').some(r => r.getAttribute('data-path') === path)) {
      const folder = tree.all('pf-folder-head').find(n => path.startsWith(n.title + '/') && n.getAttribute('aria-expanded') === 'false');
      assert.ok(folder, path);
      folder.click();
    }
  };
  expandTo(IMP);
  const names = tree.all('pf-fname').map(n => n.textContent);
  assert.ok(names.indexOf('mods/alexrimp') >= 0, 'the Files view shows the salt in its paths');
  const pane = host.all('mf-file')[0];
  assert.match(tree.all('mf-item').find(n => n.getAttribute('aria-selected') === 'true').all('mf-g')[0].getAttribute('aria-label'), /the file is empty/);
  assert.deepEqual(pane.children, pane.all('mf-editor'));
  assert.equal(pane.all('mf-meta').length, 0);
  const folder = host.all('pf-folder-head')[0];
  assert.equal(folder.children.at(-1).className, 'pf-fcount');
  assert.match(css, /\.pf-fcount \{ margin-left: auto; font-variant-numeric: tabular-nums;/);
  h.ui.selectFile(IMP);
  assert.equal(host.all('pf-folder-head')[0], folder, 'switching to another visible file preserves the tree');
  assert.deepEqual(host.all('mf-item').filter(r => r.getAttribute('aria-selected') === 'true').map(r => r.getAttribute('data-path')), [IMP]);
  const ta = host.all('mf-file')[0].all('code-editor')[0].tags('textarea')[0];
  assert.equal(ta.readOnly, true);
  assert.equal(ta.value, '{\n\tinherit = "ai/demon/imp";\n}\n');
  assert.ok(!st.files.data.files.some(f => f.path.endsWith('.lwo')), 'ignore archive-only rows from older hosts');
  assert.equal(h.nodes.modsTabFiles.all('st-pill')[0].textContent, '4');
  assert.equal(h.nodes.modsDetail.all('mods-hero-meta')[0].firstChild.textContent, '4 files (2.3 KB)');
  assert.equal(host.all('mf-meta').length, 0);
  for (const row of tree.all('mf-item')) {
    assert.equal(row.title, row.getAttribute('data-path'));
    assert.ok(row.all('mf-g').every(icon => !icon.title), 'glyphs inherit the file path');
  }
  h.nodes.modsTabOverview.click();
  assert.equal(h.ui.state().files.open, false);
  assert.equal(activeElement, h.nodes.modsTabOverview);
  h.nodes.modsTabFiles.click();
  assert.equal(h.nodes.modsTabPanel.all('pf-open').length, 0, 'a new Files visit resets expansion');
  const filter = h.nodes.modsTabPanel.all('mf-filter')[0];
  filter.value = 'imp_copy';
  filter.dispatch('input');
  assert.ok(h.nodes.modsTabPanel.all('pf-open').length);
  filter.value = '';
  filter.dispatch('input');
  assert.equal(h.nodes.modsTabPanel.all('pf-open').length, 0);
});
test('Files counts disk entries, preserves empty folders and looks up icons through the Assets catalog', () => {
  const key = 'alex.r2-imp';
  const data = clone(v4);
  const mod = data.mods.find(b => b.key === key);
  Object.assign(mod, {folderFiles: 3, folderSize: 300});
  const h = harness({assetType: id => id === 'module' ? {icon: 'layers', tone: 'module'} : null});
  h.ui.show();
  h.ui.onMessage({kind:'mods', data});
  h.ui.select(key);
  const count = () => h.nodes.modsTabFiles.all('st-pill')[0].textContent;
  assert.equal(count(), '3');
  assert.equal(h.nodes.modsDetail.all('mods-hero-meta')[0].firstChild.textContent, '3 files (300 B)');
  h.nodes.modsTabFiles.click();
  h.ui.onMessage({kind:'modsActionResult', action:'modFiles', ok:true, data:{key, emptyDirs:['empty', '.build/tmp'], files:[
    {path: 'mod.json', kind:'text', size:100}, {path: 'map-modules/arena.decl', kind:'text', size:200},
    {path: 'notes.txt', kind:'text', size:10}, {path: 'on_disk.bimage', game:true, inFolder:true, size:40},
    {path: '.build/manifest.json'}, {path: 'native/stock.decl', inFolder:false}
  ]}});
  const tree = h.nodes.modsTabPanel.all('mf-list')[0];
  assert.equal(count(), '4');
  assert.equal(h.nodes.modsDetail.all('mods-hero-meta')[0].firstChild.textContent, '4 files (350 B)');
  assert.equal(rows(h).find(r => r.getAttribute('data-key') === key).all('mods-row-sub')[0].textContent, modsTab.subText({...mod,folderSize:350}));
  assert.deepEqual(tree.all('pf-folder-head').map(n => n.title), ['empty', 'map-modules']);
  assert.equal(tree.all('pf-fcount')[0].textContent,'0');
  const folder = () => tree.all('pf-folder-head')[1];
  assert.equal(folder().all('tree-icon')[0].tags('use')[0].getAttribute('href'), '#icon-folder');
  folder().click();
  assert.equal(folder().all('tree-icon')[0].tags('use')[0].getAttribute('href'), '#icon-folder-open');
  const row = tree.all('mf-item').find(n => n.title === 'map-modules/arena.decl');
  assert.equal(row.firstChild.className, 'ab-icon ab-module');
  assert.equal(row.firstChild.tags('use')[0].getAttribute('href'), '#icon-layers');
  for (const item of tree.all('mf-item')) assert.equal(item.firstChild.tags('svg').length, 1);
  const filter = h.nodes.modsTabPanel.all('mf-filter')[0];
  filter.value = 'arena'; filter.dispatch('input');
  assert.equal(count(), '4');
  assert.equal(tree.all('mf-item').length, 1);
});
test('file kinds honor module paths, resource types and unbuilt author paths', () => {
  for (const [path,expected] of [
    ['map-modules/palettes/mega_blessed/arena.bmodel','module'], ['maps/modules/hall.decl','module'],
    ['decls/snapeditorentitydef/tile.decl','snapDef'], ['entity.decl',''],
    ['native/generated/decls/entityDef/test.decl','entityDef'], ['entities/door.decl','entityDef'],
    ['meshes/door.bmodel','bmodel'], ['collision/door.bmodel','clipmodel'], ['meshes/demon.bmd6skl','skeleton'],
    ['images/icon.bimage','image'], ['effects/flash.decl','fx'], ['materials/armor.decl','material'],
    ['decls/hands_subweb/gauss.decl','animation'], ['decls/propitem/pickup.decl','inventory'],
    ['decls/weapon/chain.decl','weapon'], ['decls/aiBehavior/foo.decl','ai'], ['sounds/loop.bnk','sound']
  ]) assert.equal(modsTab.fileAssetType({path}),expected,path);
  assert.equal(modsTab.fileAssetType({path:'example.decl',assetType:'projectileImpactEffect'}),'impact');
  assert.equal(modsTab.fileAssetType({path:'example.decl',assetType:'handsSubweb'}),'animation');
});

test('a built mesh shows the model name supplied by the backend for copying', () => {
  const folders = clone(FOLDERS);
  const mesh = 'meshes/models/cabinet.bmodel';
  const modelName = 'cooked/model/mods/other123/models/cabinet.bmodel';
  folders['alex.r2-imp'].files.push({path: mesh, kind: 'binary', class: 'add', modelName});
  const h = harness({store: standIn(v4, folders)});
  h.ui.show();
  h.ui.select('alex.r2-imp');
  h.nodes.modsTabFiles.click();
  h.ui.selectFile(mesh);
  const pane = h.nodes.modsTabPanel.all('mf-file')[0];
  const label = pane.tags('label')[0], field = label.tags('input')[0];
  assert.equal(label.textContent, 'Model name');
  assert.equal(field.readOnly, true);
  assert.equal(field.value, modelName);
  let selected = false;
  field.select = () => { selected = true; };
  field.dispatch('focus');
  assert.equal(selected, true);
  h.ui.selectFile(IMP);
  assert.equal(h.nodes.modsTabPanel.all('mf-file')[0].tags('input').length, 0);
});
test('the Files view: Open in editor hands a file of the folder to the system', () => {
  const h = harness({store: standIn(v4, FOLDERS)});
  h.ui.show();
  h.ui.select('alex.r2-imp');
  h.nodes.modsTabFiles.click();
  h.ui.selectFile(IMP);
  const open = h.nodes.modsTabPanel.all('mf-open')[0];
  assert.equal(open.getAttribute('aria-label'), 'Open in editor');
  assert.equal(open.tags('svg').length, 1);
  assert.equal(open.parentNode, h.nodes.modsTabPanel.all('mf-editor')[0]);
  open.click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openFile', arg: 'alex.r2-imp\t' + IMP});
  assert.equal(h.ui.state().busy, '', 'opening a file never holds the page');
  h.ui.selectFile('assets/models/monsters/imp/imp.lwo');
  assert.equal(h.nodes.modsTabPanel.all('mf-open').length, 0, 'a game file the folder does not hold has nothing to open');
});
test('a background Explorer save refreshes the open Files tree once and keeps the inspected mesh', () => {
  const h = harness(), key = 'alex.r2-imp', path = 'meshes/clamp.bmodel';
  const doc = JSON.parse(JSON.stringify(v4));
  const mod = doc.mods.find(b => b.key === key);
  const list = () => h.ui.onMessage({kind:'mods', data:doc});
  const files = rows => h.ui.onMessage({kind:'modsActionResult', action:'modFiles', ok:true, data:{key, files:rows}});
  const reads = () => h.sent.filter(m => m.action === 'modFiles').length;
  const clamp = {path, size:4096, extracted:true};
  mod.folderFiles = 1;
  mod.folderSize = clamp.size;
  h.ui.show();
  list();
  h.ui.openFiles(key, path);
  files([clamp]);
  h.nodes.modsTabPanel.all('pf-folder-head')[0].click();
  const initial = reads();
  h.ui.hide();
  list();
  h.ui.show();
  assert.equal(reads(), initial, 'map changes alone do not walk the folder');
  h.ui.hide();
  mod.files++;
  mod.size += 1024;
  mod.folderFiles++;
  mod.folderSize += 1024;
  list();
  h.ui.show();
  assert.equal(reads(), initial + 1);
  files([clamp, {path:'meshes/cabinet.bmodel', size:1024, extracted:true}]);
  list();
  assert.equal(reads(), initial + 1);
  assert.equal(h.ui.state().files.selected, path);
  assert.ok(h.nodes.modsTabPanel.textContent.includes('cabinet.bmodel'));
});

test('Files checks an extracted mesh before archiving and restores it from the archive', () => {
  const h = harness(), key = 'alex.r2-imp';
  const path = 'meshes/panel_0123456789abcdef01234567.bmodel';
  const archived = path.replace('meshes/', '.archived-meshes/');
  const button = () => h.nodes.modsTabPanel.all('mf-mesh-action')[0];
  const reply = (action, data, ok = true) => h.ui.onMessage({kind:'modsActionResult', action, ok, data});
  h.ui.show();
  h.ui.onMessage({kind:'mods', data:v4});
  h.ui.openFiles(key, path);
  reply('modFiles', {key, files:[{path, size:4096, extracted:true}]});
  assert.equal(button().textContent, 'Check usage');
  button().click();
  assert.equal(h.sent.at(-1).arg, 'check\t' + key + '\t' + path);
  reply('modMesh', {key, path, message:'The open map uses this mesh.'}, false);
  assert.equal(button().textContent, 'Check usage');
  button().click();
  reply('modMesh', {key, path, canArchive:true, message:'No use found.'});
  assert.equal(button().textContent, 'Archive mesh');
  button().click();
  assert.equal(h.sent.at(-1).arg, 'archive\t' + key + '\t' + path);
  reply('modMesh', {key, path, target:archived});
  assert.equal(h.sent.at(-1).action, 'modFiles');
  reply('modFiles', {key, files:[{path:archived, size:4096, archived:true}]});
  assert.equal(button().textContent, 'Restore');
  button().click();
  assert.equal(h.sent.at(-1).arg, 'restore\t' + key + '\t' + archived);
});
test('Files shows only the editor for loaded text, with no action while waiting or on a failed or binary read', () => {
  const h = harness();
  h.ui.show();
  h.ui.onMessage({kind: 'mods', data: v4});
  const key = 'alex.r2-imp';
  const reply = (action, data, ok = true) => h.ui.onMessage({kind: 'modsActionResult', action, ok, data});
  const pane = () => h.nodes.modsTabPanel.all('mf-file')[0];
  const pending = () => {
    assert.equal(pane().getAttribute('aria-busy'), 'true');
    assert.equal(pane().children.length, 0);
  };
  h.ui.openFiles(key, 'mod.json', 'Old creation hint');
  pending();
  reply('modFiles', {key, files: FOLDERS[key].files.concat([{path: 'cover.png', kind: 'binary', inFolder: true}])});
  pending();
  reply('modFileText', {key, path: IMP, text: 'stale'});
  pending();
  reply('modFileText', {key, path: 'mod.json', text: '{}', productBlock: true});
  assert.equal(pane().getAttribute('aria-busy'), 'false');
  assert.equal(pane().children.length, 1);
  assert.equal(pane().firstChild, pane().all('mf-editor')[0]);
  assert.equal(pane().all('mf-open').length, 1);
  h.ui.selectFile(IMP);
  pending();
  reply('modFileText', {key, path: IMP, message: 'File unavailable.'}, false);
  assert.equal(pane().all('mods-error').length, 1);
  assert.equal(pane().all('mf-open').length, 0);
  h.ui.selectFile('cover.png');
  assert.equal(pane().all('mf-open').length, 0);
  h.ui.selectFile(IMP);
  pending();
  reply('modFileText', {key, path: IMP, text: ''});
  assert.equal(pane().all('mf-editor').length, 1);
  assert.equal(pane().all('mf-open').length, 1);
});
test('the Files view model: classes, sources and the tree', () => {
  const d = modsTab.normFiles({key: 'k', files: [{path: 'b\\x.decl', kind: 'text', class: 'mystery', container: 'mars', game: 'yes'},
                                                  {path: ''}, {path: 'a.json', kind: 'text', class: 'descriptor'}]});
  assert.deepEqual(d.files.map(f => [f.path, f.cls, f.text]), [['a.json', 'descriptor', true], ['b/x.decl', '', true]]);
  const t = modsTab.fileTree([{path: 'assets/generated/decls/entitydef/mods/k/a.decl', cause: 'x'},
                              {path: 'assets/generated/decls/material/mods/k/c.decl', cause: ''}], '');
  assert.equal(t.dirs[0].name, 'assets/generated/decls');
  assert.deepEqual(t.dirs[0].dirs.map(x => [x.name, x.count, x.attn]), [['entitydef', 1, 1], ['material', 1, 0]]);
});
test('the fake host answers as the host does', () => {
  const store = standIn(v4);
  const r = store({cmd: 'modsAction', action: 'rescan'});
  assert.deepEqual(r.map(m => m.kind), ['modsActionResult', 'mods']);
  assert.notEqual(r[1].data, v4, 'a copy, never the original');
  assert.deepEqual(store({cmd: 'modsAction', action: 'openFolder'}), []);
  assert.equal(store({cmd: 'modsAction', action: 'install'})[0].ok, false);
  assert.deepEqual(store({cmd: 'modsAction', action: 'uninstallPreview', arg: 'alex.r2-imp'})[0].data.preview.editorRows,
    ['Imp (R2)', 'Imp (R2, caged)']);
  assert.equal(v4.mods.length, 7, 'the fixture is untouched');
  /* content: the result alone, no fresh document follows */
  const kept = standIn(v4, null, {storage: 'Map content: 1.3 GB for 14 maps.', lines: ['Eternal Demons: Hell Guards'], rows: ['maps\\Eternal Demons\\Hell Guards']});
  const c = kept({cmd: 'modsAction', action: 'content'});
  assert.deepEqual(c.map(m => m.kind), ['modsActionResult'], 'no fresh document follows a read of the content');
  assert.deepEqual([c[0].data.lines, c[0].data.rows], [['Eternal Demons: Hell Guards'], ['maps\\Eternal Demons\\Hell Guards']]);
  assert.equal(modsTab.actionMessage('addToMine', 'maps\\Eternal Demons\\Hell Guards'), null, 'addToMine is retired');
});

/* ---- the page and host contract --------------------------------------------------------------- */
test('the header fits at the minimum pane width', () => {
  const panel = html.slice(html.indexOf('<div class="content" id="panel-mods"'), html.indexOf('<div class="statusbar">'));
  const head = panel.slice(panel.indexOf('<div class="panel-head">'), panel.indexOf('<div class="panel-toolbar">'));
  const rule = sel => { const at = css.indexOf('\n  ' + sel + ' {'); assert.ok(at >= 0, sel); return css.slice(at, css.indexOf('}', at)); };
  const px = (text, re) => Number(text.match(re)[1]);
  const button = px(rule('.btn.icon'), /width: (\d+)px/);
  const gap = px(rule('.panel-actions'), /gap: (\d+)px/);
  const headGap = px(rule('.panel-head'), /gap: (\d+)px/);
  const inset = px(css, /--pane-inline: (\d+)px/);
  const min = Number(panel.match(/data-min-before="(\d+)"[^>]*data-split-label="Mods"/)[1]);
  const buttons = (head.match(/<button /g) || []).length;
  assert.equal(buttons, 4, 'attention, Workshop, Refresh, Install; map mods live in the Map menu');
  const workshop = button;
  assert.match(head, /btn icon icon-button mods-ws-btn/);
  assert.ok(2 * inset + headGap + workshop + (buttons - 1) * (button + gap) <= min, 'four buttons fit in a ' + min + ' px pane');
});
/* ---- mod scripts ------------------------------------------------------------------------------ */
const DOORS = 'campaign-interactables\\doors';
const STOP_LINE = 'Script stopped: Doors, scripts\\door.lua line 5: "open_door" is nothing here. Check the name you pass.';
function timers() {
  const t = {live: [], every: (fn, ms) => { const h = {fn, ms}; t.live.push(h); return h; },
             cancel: h => { t.live = t.live.filter(x => x !== h); }, tick: () => t.live.slice().forEach(h => h.fn())};
  return t;
}
test('scripts in words: what they drive and when, the Script nodes they answer and fire, names set while running', () => {
  const m = modsTab.normalize(v4);
  const doors = m.mods.find(b => b.key === DOORS);
  assert.deepEqual(modsTab.scriptLines(doors.scripts).map(l => l.text), [
    'Drives props/door_switch when it spawns and every frame.',
    'Answers the Script node named "switch_used": a wire into one runs the script.',
    'Fires the Script node named "open_door"; wire what should happen to its On Fired.']);
  assert.deepEqual(modsTab.scriptLines({files: 3, entities: [{name: 'ai/hell_guard', events: ['death', 'think', 'damage']}], inputs: [], outputs: [], dynamic: 2}).map(l => l.text), [
    'Drives ai/hell_guard every frame, when it takes damage and when it dies.', modsTab.SCRIPT_DYNAMIC_TEXT]);
  assert.deepEqual(modsTab.scriptLines({files: 1, entities: [], inputs: ['a', 'b', 'c'], outputs: [], dynamic: 0}).map(l => l.text),
                   ['Answers the Script nodes named "a", "b" and "c": a wire into one runs the script.']);
  assert.match(modsTab.scriptLines({files: 1, entities: [], inputs: [], outputs: [], dynamic: 0})[0].text, /run when the map starts/);
  assert.equal(m.mods.find(b => b.key === 'alex.r2-imp').scripts, null, 'a mod without scripts has none');
  assert.equal(modsTab.subText(doors), '3.6 MB, runs scripts');
  assert.equal(modsTab.scriptRunText(doors.scriptRun), 'They ran in the last Play.');
  assert.equal(modsTab.scriptRunText(null), modsTab.SCRIPT_RUN_TEXT.none);
  assert.equal(modsTab.scriptRunText({status: 'stopped', stop: STOP_LINE}), STOP_LINE);
});
test('a stopped script is the row\'s state until the next Play; it is not attention', () => {
  const data = clone(v4);
  data.mods.find(b => b.key === DOORS).scriptRun = {status: 'stopped', stop: STOP_LINE, lines: 3};
  const h = live(data);
  const row = rowOf(h, DOORS);
  assert.equal(iconOf(row), 'stop');
  assert.equal(row.title, STOP_LINE + ' In this map: 2 objects placed (Blast door and Lift door).', 'the stop line, then what the map uses of it');
  assert.match(row.textContent, /runs scripts/);
  h.ui.select(DOORS);
  assert.equal(h.nodes.modsDetail.all('mods-detail-sentence')[0].textContent, STOP_LINE);
  assert.deepEqual(inMap(h).buttons.map(b => [b.textContent, b.disabled]), [['Remove from map', false]], 'a mod whose script stopped can still be removed from a map');
  assert.equal(modsTab.statusInfo(modsTab.normalize(data).mods.find(b => b.key === DOORS)).tone, 'stop');
  h.ui.setAttentionOnly(true);
  assert.ok(!keys(h).includes(DOORS), 'the attention filter keeps the mods that cannot be used');
});
test('Console shows only the script count until a Play runs, including after status changes', () => {
  const h = live();
  h.ui.select(DOORS);
  h.nodes.modsTabConsole.click();
  for (const [status, label] of [['waiting'], ['running', 'Running'], ['stopped', 'Stopped'], ['ended', 'Ended'], ['none'], [null]]) {
    const mods = status ? [{salt: 'doorsx8q', status}] : [];
    h.ui.onMessage({kind: 'modsScripts', data: {salt: 'doorsx8q', mods, total: 0, log: []}});
    const meta = section(h, 'scripts').all('mods-scripts-meta')[0];
    assert.equal(meta.firstChild.textContent, '2 files');
    assert.deepEqual(meta.all('st-pill').map(node => node.textContent), label ? [label] : []);
    if (!label) assert.equal(meta.children.length, 1);
  }
});
test('details: merged Scripts section and script log, Copy log tooltip note', () => {
  const t = timers(), copied = [];
  const h = harness({store: standIn(v4), every: t.every, cancel: t.cancel, copy: x => copied.push(x)});
  h.ui.show();
  h.ui.select(DOORS);
  const capabilities = section(h, 'technical');
  h.nodes.modsTabConsole.click();
  const sc = section(h, 'scripts');
  assert.ok(sc, 'merged Scripts section');
  assert.equal(section(h, 'scriptLog'), undefined, 'script log merged into Scripts section');
  const openScripts = sc.all('mods-scripts-open')[0];
  assert.equal(openScripts.textContent, 'View scripts');
  const copyBtn = sc.tags('button').find(b => b.textContent === 'Copy log');
  assert.ok(copyBtn, 'Copy log button in Scripts header');
  assert.equal(copyBtn.title, modsTab.SCRIPT_LOG_NOTE, 'note moved to Copy log tooltip');
  assert.ok(sc.textContent.indexOf(modsTab.SCRIPT_LOG_NOTE) < 0, 'no 3-line prose note cluttering the log');
  assert.match(sc.textContent, /2 files/);
  assert.match(sc.textContent, /Ended/);
  assert.match(capabilities.textContent, /Drives props\/door_switch when it spawns and every frame\./);
  assert.match(capabilities.textContent, /Answers the Script node named "switch_used"/);
  assert.match(sc.textContent, /Reading the log\.\.\./);
  const ask = h.sent.filter(m => m.cmd === 'modsScripts');
  assert.ok(ask.length >= 1 && ask[ask.length - 1].salt === 'doorsx8q', 'the selected mod\'s log is asked for');
  /* the answer: the log in place, and the state */
  h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'running', stop: '', lines: 2}], salt: 'doorsx8q',
                                             total: 2, full: false, log: ['door: switch 1 of 3', 'door: switch 2 of 3']}});
  const sc2 = section(h, 'scripts');
  assert.match(sc2.textContent, /door: switch 1 of 3 door: switch 2 of 3/);
  assert.match(sc2.textContent, /Running/);
  assert.doesNotMatch(sc2.textContent, /The newest/);
  /* Copy log asks the host for the whole log and copies what comes back */
  sc2.tags('button').find(b => b.textContent === 'Copy log').click();
  assert.deepEqual(h.sent[h.sent.length - 1], {cmd: 'modsScripts', salt: 'doorsx8q', full: 1});
  assert.deepEqual(copied, [], 'nothing until the whole log arrives');
  h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'running', stop: '', lines: 2}], salt: 'doorsx8q',
                                             total: 2, full: true, log: ['door: switch 1 of 3', 'door: switch 2 of 3']}});
  assert.deepEqual(copied, ['door: switch 1 of 3\ndoor: switch 2 of 3\n']);
  assert.equal(h.toasts[h.toasts.length - 1].text, 'Copied 2 lines of the script log.');
  /* a long log: the window shows the newest lines and says so; Copy log copies every one */
  {
    const tail = [], all = [];
    for (let i = 1; i <= 100000; i++) all.push('line ' + i);
    for (let i = 99001; i <= 100000; i++) tail.push('line ' + i);
    h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'running', stop: '', lines: 100000}],
                                               salt: 'doorsx8q', total: 100000, full: false, log: tail}});
    assert.match(section(h, 'scripts').textContent, /The newest 1000 lines of 100000; Copy log copies them all\./);
    section(h, 'scripts').tags('button').find(b => b.textContent === 'Copy log').click();
    h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'running', stop: '', lines: 100000}],
                                               salt: 'doorsx8q', total: 100000, full: true, log: all}});
    assert.equal(copied[copied.length - 1].split('\n').length, 100001);
    assert.equal(h.toasts[h.toasts.length - 1].text, 'Copied 100000 lines of the script log.');
  }
  /* the script stops: the row and the details show the stop line, the log its last line */
  h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'stopped', stop: STOP_LINE, lines: 3}], salt: 'doorsx8q',
                                             log: ['door: switch 1 of 3', 'door: switch 2 of 3', STOP_LINE]}});
  assert.equal(iconOf(rowOf(h, DOORS)), 'stop');
  assert.equal(h.nodes.modsDetail.all('mods-detail-sentence')[0].textContent, STOP_LINE);
  assert.equal(section(h, 'scripts').all('mods-log-stop')[0].textContent, STOP_LINE);
  /* the next Play: the runtime knows it again as running, the stop is gone */
  h.ui.onMessage({kind: 'modsScripts', data: {mods: [{salt: 'doorsx8q', status: 'running', stop: '', lines: 0}], salt: 'doorsx8q', log: []}});
  assert.equal(iconOf(rowOf(h, DOORS)), 'map', 'back to the in-this-map glyph');
  assert.match(section(h, 'scripts').textContent, new RegExp(modsTab.SCRIPT_LOG_EMPTY.replace('.', '\\.')));
  assert.equal(section(h, 'scripts').tags('button').find(b => b.textContent === 'Copy log').disabled, true);
  /* Files: the Files view opens on the mod's scripts folder */
  section(h, 'scripts').tags('button').find(b => b.textContent === 'View scripts').click();
  assert.equal(h.ui.state().files.open, true);
  assert.equal(h.ui.state().files.want, 'scripts/');
  /* a mod without scripts has no Scripts section */
  h.ui.closeFiles();
  h.ui.select('alex.r2-imp');
  assert.equal(section(h, 'scripts'), undefined);
});
test('the script log is asked for each second only while the tab shows a mod with scripts', () => {
  const t = timers();
  const h = harness({store: standIn(v4), every: t.every, cancel: t.cancel});
  assert.equal(t.live.length, 0, 'nothing before the tab shows');
  h.ui.show();
  assert.equal(t.live.length, 1);
  assert.equal(t.live[0].ms, modsTab.SCRIPT_POLL_MS);
  h.sent.length = 0;
  t.tick();
  assert.deepEqual(h.sent, [{cmd: 'modsScripts', salt: ''}], 'no mod with scripts selected: the states only');
  h.ui.select(DOORS);
  h.sent.length = 0;
  t.tick();
  assert.deepEqual(h.sent, [{cmd: 'modsScripts', salt: 'doorsx8q'}]);
  h.ui.hide();
  assert.equal(t.live.length, 0, 'leaving the tab stops it');
  h.ui.show();
  assert.equal(t.live.length, 1);
  /* no mod with scripts: nothing is asked */
  const none = clone(v4);
  none.mods.forEach(b => { delete b.scripts; delete b.scriptRun; });
  h.ui.onMessage({kind: 'mods', data: none});
  assert.equal(t.live.length, 0);
});
test('a mod with scripts says so in its row and its merged section; there is no short view and no scripts line of a place', () => {
  const h = live();
  assert.match(rowOf(h, DOORS).textContent, /runs scripts/);
  h.ui.select(DOORS);
  h.nodes.modsTabConsole.click();
  assert.ok(section(h, 'scripts'));
  assert.deepEqual(section(h, 'scripts').tags('button').map(b => b.textContent), ['View scripts', 'Copy log']);
  assert.ok(!section(h, 'about'), 'no About section: the hero says it');
  assert.ok(!/scriptsShortText|PLACE_KEEP_TEXT|placeText|Came with the map|Scripts run only inside this map/.test(source), 'the places\' words are gone');
  assert.ok(!('scriptsShortText' in modsTab) && !('PLACE_KEEP_TEXT' in modsTab) && !('placeText' in modsTab));
  assert.ok(!h.nodes.modsDetail.textContent.includes('Scripts run only inside this map'));
});
test('a sound bank the game loaded before a change: Restart DOOM to hear the new one', () => {
  const data = clone(v4);
  data.mods.find(b => b.key === DOORS).restartBanks = ['doors_sfx.bnk'];
  const h = live(data);
  h.ui.select(DOORS);
  assert.ok(h.nodes.modsDetail.textContent.indexOf('Restart DOOM to hear the new doors_sfx.bnk.') >= 0);
});
test('the Files view: a script is named as one, its text read with Lua colours', () => {
  const f = modsTab.normFiles({files: [{path: 'scripts/door.lua', kind: 'text', 'class': 'add', size: 9},
                                       {path: 'assets/generated/decls/entitydef/mods/doorsx8q/x.decl', kind: 'text', 'class': 'add', size: 9}]});
  assert.equal(f.files[1].cls, 'script');
  assert.equal(f.files[0].cls, 'add');
  const toks = modsTab.luaTokens('api = 1 -- note\nlocal s = "a\\"b" .. [[long]]\nif x then return nil end --[[ c\n]] 0x1F');
  const kinds = toks.map(t => t.type + (t.isKey ? ':key' : '') + (t.isBool ? ':bool' : ''));
  assert.deepEqual(kinds, ['ident', 'punc', 'num', 'cmt', 'ident:key', 'ident', 'punc', 'str', 'punc', 'punc', 'str', 'ident:key', 'ident',
                           'ident:key', 'ident:key', 'ident:bool', 'ident:key', 'cmt', 'num']);
  const text = 'api = 1 -- note\nlocal s = "a\\"b" .. [[long]]\nif x then return nil end --[[ c\n]] 0x1F';
  assert.equal(text.slice(toks[3].start, toks[3].end), '-- note');
  assert.equal(text.slice(toks[17].start, toks[17].end), '--[[ c\n]]');
  /* the view uses them for a .lua, the decl tokens for everything else */
  let declAsked = 0;
  const folders = {};
  folders[DOORS] = {files: [{path: 'scripts/door.lua', size: 20, kind: 'text', 'class': 'add', game: false,
                             container: '', inFolder: true, cause: ''}],
                    texts: {'scripts/door.lua': 'api = 1\n-- a comment\n'}};
  const h = harness({store: standIn(v4, folders), tokens: t => { declAsked++; return []; }});
  h.ui.show();
  h.ui.openFiles(DOORS, 'scripts/');
  assert.equal(h.ui.state().files.selected, 'scripts/door.lua');
  assert.equal(declAsked, 0, 'a script is not read as a decl');
  const code = h.nodes.modsTabPanel.all('tk-cmt');
  assert.equal(code.length, 1);
  assert.equal(code[0].textContent, '-- a comment');
  assert.ok(h.nodes.modsTabPanel.tags('button').some(b => b.getAttribute('aria-label') === 'Open in editor'), 'Open in editor on a .lua');
});
test('the Entities tab: a Script node offers its mod\'s names and says when no script uses its name', () => {
  const mods = modsTab.normalize(v4).mods;
  let i = modsTab.scriptEntityInfo(mods, 'mods/doorsx8q/script', 'switch_used');
  assert.equal(i.kind, 'node');
  assert.equal(i.text, 'Script node: runs "switch_used" in Doors.');
  assert.deepEqual(i.choices.map(c => c.name), ['switch_used', 'open_door']);
  i = modsTab.scriptEntityInfo(mods, 'mods/doorsx8q/script', 'open_door');
  assert.equal(i.text, 'Script node: the scripts of Doors fire it as "open_door"; wire its On Fired.');
  i = modsTab.scriptEntityInfo(mods, 'mods/doorsx8q/script', 'opne_door');
  assert.equal(i.used, false);
  assert.equal(i.text, 'No script in Doors uses the name "opne_door"; pick a name its scripts use.');
  i = modsTab.scriptEntityInfo(mods, 'mods/doorsx8q/script', '');
  assert.equal(i.text, 'Script node of Doors: give it the name of something its scripts handle or fire.');
  i = modsTab.scriptEntityInfo(mods, 'mods/DOORSX8Q/props/door_switch', 'Switch 1');
  assert.deepEqual([i.kind, i.text], ['driven', 'Driven by a script in Doors.']);
  assert.equal(modsTab.scriptEntityInfo(mods, 'mods/doorsx8q/props/other', ''), null, 'an entity no script binds');
  assert.equal(modsTab.scriptEntityInfo(mods, 'ai/demon/imp_coop', ''), null, 'a game entity');
  assert.equal(modsTab.scriptEntityInfo(mods, 'mods/alexrimp/script', 'x'), null, 'a mod without scripts');
  /* a name only set while running is not listed: the node says so */
  i = modsTab.scriptEntityInfo([{salt: 'dyn12345', key: 'dyn', name: 'Dyn', folder: 'dyn',
                                 scripts: {files: 1, entities: [], inputs: ['a'], outputs: [], dynamic: 2}}], 'mods/dyn12345/script', 'b');
  assert.match(i.text, /Names its scripts set while running are not listed\.$/);
  /* through the tab: the last document; asked for once when none came */
  const h = harness();
  assert.equal(h.ui.scriptInfo('mods/doorsx8q/script', 'x'), null);
  assert.equal(h.ui.ensureLoaded(), true);
  assert.deepEqual(h.sent[h.sent.length - 1], {cmd: 'modsList'});
  assert.equal(h.ui.ensureLoaded(), false, 'asked once');
  h.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h.ui.scriptInfo('mods/doorsx8q/script', 'switch_used').text, 'Script node: runs "switch_used" in Doors.');
});
test('the setting: Play Maps Whose Mods Include Scripts is a checkbox item of the Settings menu, with its one sentence', () => {
  const saved = [];
  const h = harness({saveSetting: (k, v) => saved.push([k, v])});
  const item = h.nodes.menuScriptedMaps;
  assert.equal(modsTab.SCRIPTED_MAPS_LABEL, 'Play Maps Whose Mods Include Scripts');
  assert.equal(modsTab.SCRIPTED_MAPS_KEY, 'mods.scripted_maps');
  assert.equal(h.nodes.menuScriptedMapsLabel.textContent, 'Play Maps Whose Mods Include Scripts');
  assert.equal(h.nodes.menuScriptedMapsNote.textContent, modsTab.SCRIPTED_MAPS_NOTE);
  assert.equal(item.getAttribute('role'), 'menuitemcheckbox');
  assert.equal(item.getAttribute('aria-checked'), 'true', 'on by default');
  assert.equal(item.title, modsTab.SCRIPTED_MAPS_NOTE, 'its hover says what it does');
  /* a click toggles it and saves the new value */
  item.click();
  assert.equal(item.getAttribute('aria-checked'), 'false');
  assert.deepEqual(saved, [['mods.scripted_maps', false]]);
  item.click();
  assert.equal(item.getAttribute('aria-checked'), 'true');
  assert.deepEqual(saved, [['mods.scripted_maps', false], ['mods.scripted_maps', true]]);
  /* the saved setting, read by the page at start, sets the box without saving it again */
  h.ui.setScriptedMaps(false);
  assert.equal(item.getAttribute('aria-checked'), 'false');
  h.ui.setScriptedMaps(true);
  assert.equal(item.getAttribute('aria-checked'), 'true');
  h.ui.setScriptedMaps(false);
  item.click();
  assert.equal(item.getAttribute('aria-checked'), 'true', 'the click follows the value the page set');
  assert.equal(saved.length, 3);
  assert.deepEqual(saved[2], ['mods.scripted_maps', true]);
  /* a setting that was never saved is on */
  h.ui.setScriptedMaps(undefined);
  assert.equal(item.getAttribute('aria-checked'), 'true');
  /* the tab's own code carries no setting id */
  assert.ok(!/modsScripted/.test(source), 'no modsScriptedMaps id in the tab\'s code');
});

test('the map modal ignores obsolete manual version offers', () => {
  const doc = clone(v4);
  const sentence = 'This map uses another version of R2 Imp copy than the one you have.';
  doc.map.mods[0].update = sentence;
  const h = live(doc);
  h.nodes.modsMapBtn.click();
  const mr = h.nodes.modsMapHost.all('mods-map-row');
  assert.ok(mr.length >= 2);
  assert.ok(!modalText(h).includes(sentence));
  assert.equal(h.nodes.modsMapHost.tags('button').filter(b => b.textContent === 'Update').length, 0);
  /* a map with no row that has update shows no Update button */
  const plain = live(clone(v4));
  plain.nodes.modsMapBtn.click();
  assert.equal(plain.nodes.modsMapHost.tags('button').filter(b => b.textContent === 'Update').length, 0);
  assert.ok(modalText(plain).indexOf('another version') < 0);
});
test('page contract', () => {
  assert.ok(html.includes('<button type="button" class="tab" role="tab" id="tab-mods" data-tab="mods" aria-controls="panel-mods" aria-selected="false" tabindex="-1">Mods</button>'));
  const OPTIONAL_MENU_IDS = new Set(['menuScriptedMaps', 'menuScriptedMapsLabel', 'menuScriptedMapsNote']);
  IDS.forEach(id => { if (!OPTIONAL_MENU_IDS.has(id)) assert.ok(html.includes('id="' + id + '"'), 'mockup.html has #' + id); });
  GONE.forEach(id => assert.ok(!html.includes('id="' + id + '"'), 'mockup.html no longer has #' + id));
  const panel = html.slice(html.indexOf('<div class="content" id="panel-mods"'), html.indexOf('<div class="statusbar">'));
  const head = panel.slice(panel.indexOf('<div class="panel-head">'), panel.indexOf('<div class="panel-toolbar">'));
  const actions = head.slice(head.indexOf('<div class="panel-actions">'));
  for (const id of ['modsAttnBtn', 'modsRefreshBtn'])
    assert.match(actions, new RegExp('<button type="button" class="btn icon icon-button( mods-attn)?" id="' + id + '"'), id + ' is a panel icon button');
  assert.match(actions, /class="btn icon icon-button mods-ws-btn" id="modsWorkshopBtn"[^>]*aria-label="Workshop"[^>]*>.*href="#icon-package".*id="modsWorkshopDot"/);
  assert.match(actions, /<button type="button" class="btn icon icon-button" id="modsInstallBtn"/, 'Install is a neutral toolbar action');
  assert.deepEqual((actions.match(/id="(mods\w+Btn)"/g) || []).map(s => s.slice(4, -1)), ['modsAttnBtn', 'modsWorkshopBtn', 'modsRefreshBtn', 'modsInstallBtn'],
                   'the header\'s buttons, in order: Install last, map mods moved to Map menu');
  for (const [id, ic] of [['modsInstallBtn', 'download'], ['modsRefreshBtn', 'refresh-cw']])
    assert.match(panel, new RegExp('id="' + id + '"[^>]*>(<svg class="ui-icon"[^>]*><use href="#icon-' + ic + '">)'), id + ' is the ' + ic + ' icon');
  assert.match(html, /id="modsMapBtn"[^>]*><span>Installed Mods<\/span><span class="menu-count" id="modsMapCount">\(0\)<\/span><\/button>/, 'Installed Mods row lives in the Map dropdown');
  assert.ok(!/id="modsInstallBtn"[^>]*aria-haspopup="menu"/.test(actions), 'Install opens no menu');
  /* the mods folder: the foot's path is a button */
  assert.match(panel, /<div class="mods-root" id="modsRoot" role="button" tabindex="0" aria-label="Open the mods folder in Explorer"><\/div>/);
  /* the scripts setting lives in the Settings modal under Editor Settings */
  const settingsJs = fs.readFileSync(path.join(web, 'settings_modal.js'), 'utf8').replace(/\r\n/g, '\n');
  assert.ok(settingsJs.includes('modsTab.SCRIPTED_MAPS_KEY'), 'the scripts setting is wired in the Settings modal');
  assert.ok(!/modsScripted/.test(html + standin), 'the old checkbox is gone from the page');
  assert.match(panel, /id="modsRefreshBtn" title="Refresh: after you change a mod's files, build them again and bring the change into the game"/);
  const detailHead = panel.slice(panel.indexOf('<span class="panel-title">Mod Details</span>'), panel.indexOf('id="modsDetail"'));
  assert.match(detailHead, /id="modsDetailActions"/);
  assert.ok(!/migrat|verify/i.test(panel), 'no Migrate and no Verify in the tab');
  assert.match(html, /id="modsList" role="listbox" tabindex="0"/);
  assert.equal(html.split('<script src="mods_tab.js"></script>').length, 2, 'one module tag');
  /* the browser preview's data is the v4 fixture; the release page carries no stand-in */
  const m = standin.match(/\nvar PREVIEW_MODS = (\{.*\});\r?\n/);
  assert.ok(m, 'PREVIEW_MODS is one JSON line');
  assert.deepEqual(JSON.parse(m[1]), v4, 'PREVIEW_MODS is the v4 fixture');
  assert.ok(!/standIn|stand-in/.test(source), 'mods_tab.js, which the release page carries, holds no stand-in host');
  const pf = standin.match(/\nvar PREVIEW_MOD_FILES = (\{.*\});\r?\n/);
  assert.ok(pf, 'PREVIEW_MOD_FILES is one JSON line');
  assert.ok(JSON.parse(pf[1])['alex.r2-imp'].files.every(f => f.path && f.kind && 'class' in f), 'the preview lists files as modFiles does');
  /* The one repeating request (the script log) goes through the page's timer, never the browser's. */
  assert.ok(!/(^|[^.\w])(setInterval|setTimeout|requestAnimationFrame)\s*\(/.test(source), 'the tab owns no timer of its own');
  assert.ok(html.includes('every: function(fn, ms){ return window.setInterval(fn, ms); }'), 'the page gives the tab its timer');
  assert.ok(html.includes('else modsUi.hide();'), 'leaving the tab stops the script log requests');
  for (const id of ['fScriptNote', 'fScriptNames'])
    assert.ok(html.includes('id="' + id + '"'), 'mockup.html has #' + id);
  assert.ok(html.includes('list="fScriptNames"'), 'the Displayname offers the Script node names');
  assert.ok(html.includes('configGet(modsTab.SCRIPTED_MAPS_KEY);'), 'the page reads the scripts setting');
  assert.ok(!/innerHTML/.test(source), 'all text goes through textContent');
  assert.ok(!/[^\x00-\x7f]/.test(source), 'ASCII only');
  assert.ok(!/migrat/i.test(source), 'the Migrate code is gone');
  /* the payload spec */
  /* the preview's content answer carries rows parallel to its lines, "" for the storage line */
  assert.match(standin, /if \(a === 'content'\)[\s\S]*?rows: \['', '[^']+'/, 'the preview answers content with rows');
  for (const k of ['"salt"', '"borrows"', '"sameFilesAs"', '"cause"', '"editorRowNames"', '"facts"',
                   '"requirements"', '"publishedMaps"', '"warnings"', 'mapRemoveModPreview', 'uninstallPreview', 'mapAddMod',
                   '"placedEntities"', '"references"', '"vanilla"', '"savedMaps"', '"undoCleared"', '"usesMap"', 'openFile',
                   '"scripts"', '"scriptRun"', '"restartBanks"', 'modsScripts', 'mods.scripted_maps'])
    assert.ok(docs.indexOf(k) >= 0, 'docs/webview-ui.md documents ' + k);
});
/* ---- Map content cache state for Settings -> Mods (no Maps on this computer entry in the Mods sidebar) ---------- */
const KEPT = {evictableBytes: 1181116006, retainedBytes: 215796941, storage: 'Map content: 1.3 GB for 14 maps.',
              lines: ['A map you kept: Hell Guards, 3 objects, 205.8 MB (40.1 MB of it shared with other maps).',
                      'A map you played: Door Pack, 2 objects, 12.0 MB.'],
              rows: ['maps\\Eternal Demons\\Hell Guards', 'maps\\Eternal Demons\\Door Pack']};
test('the content answer: lines and a parallel rows array of tokens; "" marks the storage line', () => {
  assert.deepEqual(modsTab.normContent(null), {storage: '', rows: [], known: true});
  assert.deepEqual(modsTab.normContent({storage: 'S', lines: ['A', 'B'], rows: ['ta', 'tb']}),
                   {storage: 'S', rows: [{text: 'A', token: 'ta'}, {text: 'B', token: 'tb'}], known: true});
  assert.deepEqual(modsTab.normContent({lines: ['Map content: 1 GB for 2 maps.', 'A', 'B'], rows: ['', 'ta', 'tb']}),
                   {storage: 'Map content: 1 GB for 2 maps.', rows: [{text: 'A', token: 'ta'}, {text: 'B', token: 'tb'}], known: true});
  const n = modsTab.normContent({storage: 'S', lines: ['Map content: x', '', 'A', 'C'], rows: ['', 'tz', 'ta']});
  assert.deepEqual(n, {storage: 'S', rows: [{text: 'A', token: 'ta'}], known: true});
  assert.deepEqual(modsTab.normContent({lines: ['only a line']}), {storage: 'only a line', rows: [], known: true}, 'an answer without rows has no rows');
  assert.deepEqual(modsTab.normContent({storage: 7, lines: 'no', rows: {}}), {storage: '7', rows: [], known: true});
});
test('Mods sidebar lists only Your mods (never Maps on this computer) while exposing storage and Clear cache for Settings', () => {
  const h = live(v4, KEPT);
  assert.equal(h.nodes.modsList.children.length, 1, 'only Your mods sits in the sidebar');
  assert.equal(h.nodes.modsList.children[0].getAttribute('data-group'), 'area:own');
  assert.equal(h.nodes.modsList.all('mods-content-entry').length, 0);
  assert.equal(typeof h.ui.showContent, 'undefined');

  /* ArrowDown at the end of Your mods stays on the last mod */
  h.ui.select('alex.r2-imp');
  h.nodes.modsList.dispatch('keydown', {key: 'ArrowDown'});
  assert.equal(h.ui.state().selectedKey, 'alex.r2-imp');

  /* storage() feeds Settings -> Mods */
  const s = h.ui.storage();
  assert.equal(s.content.known, true);
  assert.equal(s.content.storage, '1.1 GB can be cleared. 205.8 MB kept for maps, prefabs or mods.');
  assert.equal(s.content.evictableBytes, KEPT.evictableBytes);
  assert.equal(s.content.retainedBytes, KEPT.retainedBytes);
  assert.equal(modsTab.normContent({evictableBytes: 1, retainedBytes: 0}).storage, '1 B can be cleared.');
  assert.equal(modsTab.normContent({evictableBytes: 1, retainedBytes: 0, unreadable: 1}).evictableBytes, 0);
  assert.equal(s.content.maps, 2);
  assert.equal(s.content.played, 1);
  assert.equal(s.root, v4.root);

  /* sweepContent() runs Clear cache and updates storage() */
  assert.deepEqual(h.sent.filter(m => m.action === 'content'), [{cmd: 'modsAction', action: 'content'}]);
  assert.equal(h.ui.sweepContent(), true);
  assert.deepEqual(h.sent.filter(m => m.action === 'content'),
                   [{cmd: 'modsAction', action: 'content'}, {cmd: 'modsAction', action: 'content', arg: 'removePlayed'}]);
  assert.equal(h.nodes.modsStatus.textContent, 'Cleared 1.1 GB of cached map content.');
  assert.equal(h.nodes.modsStatus.className, 'mods-status ok');
  assert.equal(h.ui.storage().content.storage, '0 B can be cleared. 205.8 MB kept for maps, prefabs or mods.');
  assert.equal(h.ui.sweepContent(), false);
  assert.equal(h.ui.state().busy, '');

  /* Refresh reads storage again silently */
  const toastsBefore = h.toasts.length;
  h.nodes.modsRefreshBtn.click();
  assert.equal(h.sent.filter(m => m.action === 'content').length, 3);
  assert.equal(h.toasts.length, toastsBefore, 'a plain read of the content says nothing');
});
test('Toybox previews update Limits without requesting a mod document', () => {
  const handler = html.split("} else if (d.kind === 'budgetUsage') {")[1].split("} else if (")[0];
  const h = harness({store: standIn(v4)});
  h.ui.show();
  const before = h.sent.length;
  for (let i = 0; i < 16; i++) {
    let limits = 0;
    const context = {d: {data: {usage: {entities: 65 + (i % 2)}}}, modsUi: h.ui,
                     pfRenderLimits: () => { limits++; }};
    require('vm').runInNewContext(handler, context);
    assert.equal(limits, 1);
    assert.equal(context.pfBudgetLive.usage.entities, 65 + (i % 2));
  }
  assert.equal(h.sent.length, before);
});
test('only visible mod information subscribes to external changes', () => {
  const watched = [], t = timers();
  const h = harness({store: standIn(v4), watch: on => watched.push(on), every: t.every, cancel: t.cancel});
  h.ui.show();
  h.ui.show();
  assert.equal(h.sent.filter(m => m.action === 'rescan').length, 0);
  h.ui.hide();
  h.ui.setRelated(true);
  h.ui.setWindowVisible(false);
  assert.equal(t.live.length, 0);
  h.ui.setWindowVisible(true);
  h.ui.setRelated(false);
  h.ui.openMap();
  h.ui.closeMap();
  assert.deepEqual(watched, [true, false, true, false, true, false, true, false]);
});

test('host and interface contract', () => {
  assert.ok(hostFixture.hasRoute(host, 'modsAction'));
  assert.ok(host.includes('SH_IFACE_HAS_SLOT(g_iface, mods)'), 'an older backend is never called past its table');
  for (const a of modsTab.ACTIONS.filter((x) => x !== 'openFolder' && x !== 'openFile' && x !== 'openDoomforge'))
    assert.ok(hostMessage.includes('return L"' + a + '";'), 'every page action reaches the backend: ' + a);
  assert.ok(host.includes('sh_mods_message::parse_action(json, act, arg);') &&
            host.includes('return sh_mods_message::action_code(name);'), 'the host routes through mods_message.h');
  assert.ok(host.includes('if (act == L"openFolder") ui_mods_open_folder(arg);'), 'openFolder opens the named mod folder');
  assert.ok(host.includes('else if (act == L"openDoomforge") ui_mods_open_doomforge(arg);'), 'openDoomforge forwards local mod workspaces to Doomforge pipe');
  assert.ok(host.includes('\\\\\\\\.\\\\pipe\\\\doomforge-studio') && host.includes('openWorkspace'), 'openDoomforge uses the doomforge-studio named pipe');
  assert.ok(host.includes('else if (act == L"openFile") ui_mods_open_file(arg);'), 'openFile opens one file of a mod folder');
  assert.ok(host.includes('ui_mods_relative_file(rel)'), 'openFile takes a path below the mod folder');
  assert.ok(host.includes('ui_mods_relative_folder(folder)'), 'openFolder takes a folder under the mods folder by its relative path');
  assert.ok(host.includes('ui_mods_post_result(L"unknown", false, L"Unknown mods action.", nullptr);'));
  assert.ok(hostFixture.hasRoute(host, 'modsScripts'), 'the script log request reaches the host');
  assert.ok(host.includes('call.op = SH_MODS_SCRIPTS;') && host.includes('ui_mods_post(L"{\\"kind\\":\\"modsScripts\\",\\"data\\":", doc, L"}");'),
            'it is answered from the read-only op, as modsScripts');
  assert.ok(/#define SH_MODS_SCRIPTS 7/.test(iface), 'the interface names the op');
});

/* What two mods of a map cannot both have, of every kind the backend lists (registryClashes): a field of a game
   file, a game file, a console setting, a hook only one script answers. */
const CLASHES = [
  {slot: 'entitydef/player/coop/edit/handsModelMPUseDoomHands', kind: 'decl', what: 'entitydef/player/coop/edit/handsModelMPUseDoomHands',
   providers: [{id: 'alexrimp', name: 'R2 Imp copy'}, {id: 'doorsx8q', name: 'Doors'}], chosen: '', serving: 'alexrimp'},
  {slot: 'binary/generated/image/ui/logo.bimage', kind: 'binary', what: 'generated/image/ui/logo.bimage',
   providers: [{id: 'alexrimp', name: 'R2 Imp copy'}, {id: 'doorsx8q', name: 'Doors'}], chosen: '', serving: 'doorsx8q'},
  {slot: 'cvar/com_showFPS', kind: 'cvar', what: 'com_showFPS',
   providers: [{id: 'alexrimp', name: 'R2 Imp copy', value: '60'}, {id: 'doorsx8q', name: 'Doors', value: '30'}], chosen: 'doorsx8q', serving: 'doorsx8q'},
  {slot: 'hook/camera', kind: 'hook', what: 'camera',
   providers: [{id: 'alexrimp', name: 'R2 Imp copy'}, {id: 'doorsx8q', name: 'Doors'}], chosen: '', serving: 'alexrimp'}];
test('choices between mods: the model reads the four kinds, and a document without kinds as a field', () => {
  assert.deepEqual(Object.keys(modsTab.CLASH_KINDS), ['decl', 'binary', 'cvar', 'hook']);
  const c = CLASHES.map(modsTab.normClash);
  assert.deepEqual(c.map(x => x.kind), ['decl', 'binary', 'cvar', 'hook']);
  assert.deepEqual(c.map(modsTab.clashText), ['edit/handsModelMPUseDoomHands in entitydef/player/coop', 'generated/image/ui/logo.bimage',
                                             'com_showFPS', 'on.camera']);
  assert.equal(modsTab.clashOption(c[2], c[2].providers[1]), 'Doors (30)', 'a console setting shows what each mod asks');
  assert.equal(modsTab.clashOption(c[0], c[0].providers[1]), 'Doors');
  const old = modsTab.normClash({slot: 'entitydef/player/coop/edit/x', providers: [{id: 'a', name: 'A'}, {name: 'no id'}]});
  assert.equal(old.kind, 'decl');
  assert.equal(old.providers.length, 1);
  assert.equal(modsTab.normClash({slot: 'a/b/c', kind: 'mystery'}).kind, 'decl', 'an unknown kind reads as a field');
});
test('choices between mods: one row per conflict, its kind as a badge, the mods to pick, and what is used now', () => {
  const doc = clone(v4);
  doc.map.registryClashes = clone(CLASHES);
  const h = harness({store: standIn(doc, FOLDERS)});
  h.ui.show();
  h.nodes.modsMapBtn.click();
  const host = h.nodes.modsMapHost;
  const selects = host.all('mods-clash');
  assert.equal(selects.length, 4);
  assert.deepEqual(host.all('mods-clash-kind').map(n => n.textContent), ['Field', 'File', 'Console setting', 'Script']);
  assert.ok(host.all('mods-clash-kind').every(n => n.title && /mods/.test(n.title)), 'each badge says what the conflict is');
  assert.deepEqual(selects.map(s => s.getAttribute('data-kind')), ['decl', 'binary', 'cvar', 'hook']);
  assert.deepEqual(selects[2].tags('option').map(o => o.textContent),
                   ['The first mod the map lists (R2 Imp copy (60))', 'R2 Imp copy (60)', 'Doors (30)']);
  assert.equal(selects[2].value, 'doorsx8q', 'the map\'s choice is the selected mod');
  assert.equal(selects[3].value, '', 'no choice: the first mod the map lists');
  /* the game file is served from another mod than the first row's: said beside the list */
  assert.deepEqual(host.all('mods-clash-used').map(n => n.textContent), ['Used now: Doors']);
  /* picking sends the conflict's own slot, whatever its kind */
  selects[3].value = 'doorsx8q';
  selects[3].dispatch('change');
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'chooseRegistry', arg: 'hook/camera\tdoorsx8q'});
  assert.ok(!/\b(salt|hash|bundle|unit|cvar|decl)\b/i.test(host.all('mods-note').map(n => n.textContent).join(' ')),
            'the note is in plain words');
});
test('Files opens the code plane directly for files with existing inclusion metadata', () => {
  const folders = clone(FOLDERS);
  folders['alex.r2-imp'].files.find(f => f.path === IMP).why = {root: 'entities/imp_copy', roots: 3, via: []};
  const h = harness({store: standIn(v4, folders)});
  h.ui.show();
  h.ui.openFiles('alex.r2-imp', IMP);
  const pane = h.nodes.modsTabPanel.all('mf-file')[0];
  assert.equal(pane.all('mf-why').length, 0);
  assert.equal(pane.firstChild, pane.all('mf-editor')[0]);
});

test('Who can play it: SnapMap without a mod or a Snapmap+ feature, else Snapmap+ with the description notice', () => {
  const vanilla = modsTab.normMap({entities: 3, name: 'Plain', mods: [], vanilla: true, audience: 'snapmap', uses: []});
  assert.equal(vanilla.audience, 'snapmap');
  assert.equal(vanilla.notice, '');
  assert.equal(modsTab.audienceText(vanilla).head, 'Plays in SnapMap');
  assert.ok(modsTab.audienceText(vanilla).line.includes('leaves its description and tags as you wrote them'));
  const stock = modsTab.normMap({entities: 3, name: 'Foundry', mods: [], vanilla: false, audience: 'snapmapplus',
                                 uses: ['stock-content', 7], notice: 'Needs Snapmap+: snapmapplus.com', noticeRoom: 96});
  assert.deepEqual(stock.uses, ['stock-content', '7']);
  const t = modsTab.audienceText(stock);
  assert.equal(t.head, 'Needs Snapmap+');
  assert.ok(t.line.startsWith('It uses DOOM campaign content SnapMap does not offer and 7. '));
  assert.ok(t.line.endsWith('its description begins with this line, followed by up to 96 bytes of your description:'));
  assert.equal(stock.notice, 'Needs Snapmap+: snapmapplus.com');
  const modded = modsTab.normMap({entities: 3, mods: [{salt: 'alexrimp'}, {salt: 'eterndem'}], vanilla: false,
                                  audience: 'snapmapplus', uses: ['navigation'], notice: 'Needs Snapmap+: snapmapplus.com'});
  assert.ok(modsTab.audienceText(modded).line.startsWith('It uses 2 mods and a Blocking Box marked for AI navigation. '));
});
test('the Workshop: Publish in the details pane, Get <name> from the Workshop on a missing mod of the open map', () => {
  const calls = [];
  const workshop = {
    onResult: d => d.action === 'workshop' ? (calls.push(['result']), true) : false,
    ownedRelease: salt => salt === 'gatesk2m' ? 4 : 0,
    publish: (mod) => calls.push(['publish', mod]),
    subscribe: (id, name) => { calls.push(['subscribe', id, name]); return true; },
    subscribed: () => false,
    publishedLines: () => [],
    republishText: 'x'
  };
  const h = harness({workshop});
  const doc = JSON.parse(JSON.stringify(v4));
  const imp = doc.mods.find(m => m.key === 'alex.r2-imp');
  imp.tags = ['demons', 'campaign'];
  shown(h, doc);
  h.ui.select('alex.r2-imp');
  const pub = h.nodes.modsPublishBtn;
  assert.ok(pub, 'a ready mod of yours has Publish in its hero');
  assert.match(pub.className, /\bprimary\b/, 'Publish button is primary blue');
  assert.match(h.nodes.modsUninstallBtn.className, /\bmods-uninstall\b/, 'Uninstall uses the shared muted destructive action style');
  assert.equal(pub.textContent, 'Publish to the Workshop');
  assert.equal(h.nodes.modsDetailActions.tags('button').at(-1), pub);
  pub.click();
  assert.deepEqual(calls.pop(), ['publish', {
    key: imp.key, salt: imp.salt, name: imp.name, rawName: imp.name, description: imp.description, tags: imp.tags,
    files: imp.files, size: imp.size, editorRows: imp.editorRows, modules: imp.modules
  }]);
  h.ui.select('Arena Gates');
  const headChildren = h.nodes.modsDetail.all('mods-detail-head')[0].children;
  assert.deepEqual(
    headChildren.map(n => n.className),
    ['mods-detail-name', 'mods-workshop-status', 'ti-toggle'],
    'Title and On Workshop stay on the left; Enabled toggle sits last (right-aligned) on the same row'
  );
  assert.ok(h.nodes.modsDetail.all('mods-detail-head')[0].textContent.indexOf('On Workshop') >= 0);
  assert.equal(h.nodes.modsPublishBtn.textContent, 'Publish update');
  h.ui.select('Broken Barrels');
  assert.ok(!h.nodes.modsPublishBtn, 'a mod that needs attention is not published');
  h.ui.openMap();
  const get = modalButtons(h).find(b => b.textContent === 'Get from Workshop');
  assert.ok(get, 'the missing mod offers the Workshop');
  assert.equal(get.title, 'Get Spiked Walls from the Workshop');
  assert.ok(get.className.includes('st-btn') && get.className.includes('primary'));
  get.click();
  assert.deepEqual(calls.pop(), ['subscribe', 'joguards', 'Spiked Walls']);
  assert.equal(modalButtons(h).filter(b => b.textContent === 'Get from Workshop').length, 1, 'only the missing mod offers it');
  /* the Workshop's answers go to its window, not the tab's status */
  assert.equal(h.ui.onMessage({kind: 'modsActionResult', action: 'workshop', data: {ok: true, message: 'x'}}), true);
  assert.deepEqual(calls.pop(), ['result']);
});

test('inline missing-mod recovery banner, off-tab repaint (#100 #4), and unnamed missing mod never sends sentinel', () => {
  let subbed = false, wsBusy = false;
  const calls = [];
  const workshop = {
    onResult: () => false,
    ownedRelease: () => 0,
    publish: () => {},
    subscribe: (id, name) => { calls.push(['subscribe', id, name]); subbed = true; return true; },
    open: (page) => calls.push(['open', page]),
    subscribed: id => subbed && id === 'joguards',
    isBusy: () => wsBusy,
    publishedLines: () => [],
    republishText: 'x'
  };
  const h = harness({workshop});
  shown(h);
  /* inline banner renders right on the Mods tab for missing mods with valid 8-char salts */
  assert.equal(h.nodes.modsMissingBanner.hidden, false);
  const inlineBtn = h.nodes.modsMissingBanner.tags('button')[0];
  assert.equal(inlineBtn.textContent, 'Get Spiked Walls from the Workshop');
  assert.match(inlineBtn.className, /\bprimary\b/);
  inlineBtn.click();
  assert.deepEqual(calls, [['subscribe', 'joguards', 'Spiked Walls'], ['open', 'subscribed']]);
  /* after subscribing, repaint hides the banner */
  h.ui.repaint();
  assert.equal(h.nodes.modsMissingBanner.hidden, true);

  /* off the Mods tab (hide), open This map modal with an unnamed missing mod */
  subbed = false;
  calls.length = 0;
  const unnamedDoc = JSON.parse(JSON.stringify(v4));
  unnamedDoc.map.mods.push({key: '', salt: 'ab12cd34', name: '', state: 'missing', placedEntities: ['X'], size: 100});
  h.ui.hide();
  h.ui.onMessage({kind: 'mods', data: unnamedDoc});
  h.ui.openMap();
  const unnamedBtn = modalButtons(h).find(b => b.title === 'Get from the Workshop');
  assert.ok(unnamedBtn, 'unnamed missing mod uses clean label without sentinel text');
  unnamedBtn.click();
  assert.deepEqual(calls.pop(), ['subscribe', 'ab12cd34', ''], 'never persists sentinel name');
  /* repaint while off Mods tab still repaints open This map modal */
  wsBusy = true;
  h.ui.repaint();
  const unnamedAfter = modalButtons(h).find(b => b.title === 'Get from the Workshop');
  assert.equal(unnamedAfter.disabled, true, 'off-tab repaint updates open This map modal buttons');
});

test('Open in editor allows only safe text/asset extensions and content read failure surfaces error', () => {
  for (const ok of ['mod.json', 'a/b.DECL', 'scripts/ai.lua', 'notes.txt', 'README.md', 'a.cfg',
                    'a.png', 'a.jpg', 'a.jpeg', 'a.webp', 'a.tga', 'a.dds',
                    'a.wav', 'a.ogg', 'a.glb', 'a.gltf', 'a.lwo', 'a.bimage', 'a.wem'])
    assert.equal(modsTab.canOpenInEditor(ok), true, ok + ' should be allowed');
  for (const bad of ['tool.exe', 'run.BAT', 'x.cmd', 'p.js', 'p.vbs', 'p.ps1', 'p.hta', 'a.lnk', 'a.scr', 'a.msi',
                     'mod.json.exe', '.json', 'dir.json/noext', 'noext'])
    assert.equal(modsTab.canOpenInEditor(bad), false, bad + ' must be refused');
  assert.ok(host.includes('ui_mods_allowed_open_extension(rel)'), 'host enforces extension allowlist before ShellExecuteW');

  const folders = clone(FOLDERS);
  folders['alex.r2-imp'].files.push({path: 'tools/helper.ps1', size: 120, kind: 'text', 'class': 'add', game: false, container: '', inFolder: true, cause: ''});
  const h = harness({store: standIn(v4, folders)});
  h.ui.show();
  h.ui.select('alex.r2-imp');
  h.nodes.modsTabFiles.click();
  h.ui.selectFile('tools/helper.ps1');
  assert.equal(h.nodes.modsTabPanel.all('mf-open').length, 0, 'executable script extension hides Open in editor');

  /* A failed content read clears loading and records content.error for Settings. */
  const h2 = harness();
  h2.ui.show();
  h2.ui.onMessage({kind: 'mods', data: v4});
  assert.equal(h2.ui.storage().content.loading, true);
  h2.ui.onMessage({kind: 'modsActionResult', action: 'content', ok: false, message: 'Could not read map content.'});
  assert.equal(h2.ui.storage().content.loading, false);
  assert.equal(h2.ui.storage().content.error, 'Could not read map content.');
});

test('Workshop mods section appears after Your mods with Open folder and Unsubscribe only', () => {
  const unsubCalls = [];
  const workshop = {
    onResult: () => false,
    ownedRelease: () => 0,
    publish: () => { throw new Error('Workshop mods must never offer Publish'); },
    subscribe: () => true,
    unsubscribe: (id, opener) => { unsubCalls.push([id, opener && opener.id]); return true; },
    subscribed: id => id === 'wkcrates' || id === 'wkwait01',
    isBusy: () => false,
    publishedLines: () => [],
    republishText: 'x',
    linkState: () => ({known: false, linked: false, linking: false})
  };
  const doc = clone(v4);
  doc.workshopMods = [
    {
      key: 'workshop/wkcrates', workshop: true, hasFolder: true, workshopState: 'current',
      workshopSentence: 'Workshop Crates is up to date.', salt: 'wkcrates', name: 'Workshop Crates',
      author: 'jo', size: 524288, files: 8, folderFiles: 8, folderSize: 524288, state: 'ready', cause: '',
      editorRows: 1, folder: 'wkcrates', group: '', description: 'Subscribed crate pack.',
      requirements: {cvars: {}}, editorRowNames: ['Crate'], tiles: [{name: 'Crate', entityDef: 'mods/wkcrates/crate', category: 'props'}],
      modules: 0, warnings: []
    },
    {
      key: 'workshop/wkwait01', workshop: true, hasFolder: false, workshopState: 'waiting',
      workshopSentence: 'Pending Pack downloads the next time Snapmap+ reaches the Workshop.',
      salt: 'wkwait01', name: 'Pending Pack', author: '', size: 0, files: 0, folderFiles: 0, folderSize: 0,
      state: 'ready', cause: '', editorRows: 0, folder: 'wkwait01', group: '', description: '',
      requirements: {cvars: {}}, editorRowNames: [], tiles: [], modules: 0, warnings: []
    }
  ];
  const h = harness({workshop});
  shown(h, doc);

  assert.equal(h.nodes.modsBadge.textContent, '9');
  const areas = h.nodes.modsList.children;
  assert.equal(areas.length, 2, 'Your mods followed by Workshop mods');
  assert.equal(areas[0].getAttribute('data-group'), 'area:own');
  assert.equal(areas[0].all('pf-fname')[0].textContent, 'Your mods');
  assert.equal(areas[0].all('pf-fcount')[0].textContent, '7');
  assert.equal(areas[1].getAttribute('data-group'), 'area:workshop');
  assert.equal(areas[1].all('pf-fname')[0].textContent, 'Workshop mods');
  assert.equal(areas[1].all('pf-fcount')[0].textContent, '2');
  assert.deepEqual(areas[1].all('mods-row').map(r => r.getAttribute('data-key')), ['workshop/wkwait01', 'workshop/wkcrates']);

  /* Keyboard End walks past Your mods into Workshop mods. */
  h.nodes.modsList.dispatch('keydown', {key: 'End'});
  assert.equal(h.ui.state().selectedKey, 'workshop/wkcrates');

  /* Mod Details for a downloaded Workshop mod has ONLY Open folder and Unsubscribe (no Copy / Edit / Publish / Uninstall). */
  const btns = h.nodes.modsDetailActions.tags('button');
  assert.deepEqual(btns.map(b => b.textContent), ['Open folder', 'Unsubscribe']);
  assert.equal(btns[0].disabled, false);
  assert.equal(btns[1].disabled, false);
  assert.match(btns[1].className, /\bdanger\b/);
  assert.ok(!/copy|publish|uninstall|remove folder|edit this mod|doomforge/i.test(h.nodes.modsDetailActions.textContent + ' ' + h.nodes.modsDetail.textContent));
  btns[0].click();
  assert.deepEqual(h.sent.slice(-1)[0], {cmd: 'modsAction', action: 'openFolder', arg: 'workshop/wkcrates'});
  btns[1].click();
  assert.deepEqual(unsubCalls, [['wkcrates', 'modsUnsubscribeBtn']]);

  /* Unmaterialized waiting Workshop mod disables Open folder, shows status subtitle without 0 B / 0 files, and allows Unsubscribe. */
  h.ui.select('workshop/wkwait01');
  assert.equal(rowOf(h, 'workshop/wkwait01').all('mods-row-sub')[0].textContent, 'Waiting to download');
  assert.ok(!/0 files|0 B/.test(h.nodes.modsDetail.textContent + h.nodes.modsList.textContent));
  const waitBtns = h.nodes.modsDetailActions.tags('button');
  assert.deepEqual(waitBtns.map(b => b.textContent), ['Open folder', 'Unsubscribe']);
  assert.equal(waitBtns[0].disabled, true);
  assert.equal(waitBtns[1].disabled, false);

  /* Vocabulary rule holds across Workshop mods too. */
  for (const key of ['workshop/wkcrates', 'workshop/wkwait01']) {
    h.ui.select(key);
    const id = h.nodes.modsDetail.all('mods-hero-id')[0];
    const text = id ? readable(h).replace(id.textContent, '') : readable(h);
    assert.ok(!BANNED.test(text), key + ': ' + (text.match(BANNED) || [''])[0]);
  }

  /* When Your mods is empty and Workshop mods has subscriptions, Workshop mods renders without the empty-install card. */
  const wsOnly = Object.assign(clone(doc), {mods: []});
  const hOnly = harness({workshop});
  shown(hOnly, wsOnly);
  assert.equal(hOnly.nodes.modsList.all('mods-empty').length, 0);
  assert.equal(hOnly.nodes.modsList.children.length, 1);
  assert.equal(hOnly.nodes.modsList.children[0].getAttribute('data-group'), 'area:workshop');
  assert.equal(hOnly.nodes.modsDetail.textContent.indexOf('Select a mod') >= 0, true);

  /* Shadowed Workshop subscription (author also has the mod in Your mods) inherits full Toybox items, description, and Files instead of an empty stub. */
  const shadowedDoc = clone(v4);
  shadowedDoc.mods = [{
    key: 'dark-ages-cosmic-props', salt: 'k8csmprp', name: 'Dark Ages Cosmic Props',
    author: 'alex', size: 1048576, files: 12, folderFiles: 12, folderSize: 1048576,
    state: 'ready', cause: '', editorRows: 2, folder: 'dark-ages-cosmic-props', group: '',
    description: 'Cosmic Realm architecture and props.',
    requirements: {cvars: {}}, editorRowNames: ['Cosmic Obelisk', 'Cosmic Brazier'],
    tiles: [
      {name: 'Cosmic Obelisk', entityDef: 'mods/k8csmprp/obelisk', category: 'props'},
      {name: 'Cosmic Brazier', entityDef: 'mods/k8csmprp/brazier', category: 'props'}
    ],
    modules: 0, warnings: []
  }];
  shadowedDoc.workshopMods = [{
    key: 'workshop/k8csmprp', workshop: true, hasFolder: false, workshopState: 'shadowed',
    workshopSentence: 'Your copy in mods is used', salt: 'k8csmprp', name: 'Dark Ages Cosmic Props',
    author: '', size: 1048576, files: 0, folderFiles: 0, folderSize: 0, state: 'ready', cause: '',
    editorRows: 0, folder: 'k8csmprp', group: '', description: '',
    requirements: {cvars: {}}, editorRowNames: [], tiles: [], modules: 0, warnings: []
  }];
  const hShadow = harness({workshop});
  shown(hShadow, shadowedDoc);
  hShadow.ui.select('workshop/k8csmprp');
  assert.match(hShadow.nodes.modsDetail.textContent, /Your copy in mods is used/);
  assert.match(hShadow.nodes.modsDetail.textContent, /Cosmic Realm architecture and props\./);
  assert.match(hShadow.nodes.modsDetail.textContent, /Cosmic Obelisk/);
  assert.match(hShadow.nodes.modsDetail.textContent, /Cosmic Brazier/);
  assert.match(hShadow.nodes.modsDetail.textContent, /12 files/);
  const shadowBtns = hShadow.nodes.modsDetailActions.tags('button');
  assert.deepEqual(shadowBtns.map(b => b.textContent), ['Open folder', 'Unsubscribe']);
  assert.equal(shadowBtns[0].disabled, false, 'Open folder opens the active local copy when shadowed');
});

console.log('mods_tab_test: OK (' + passed + ' tests)');
