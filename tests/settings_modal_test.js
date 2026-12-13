/* The Settings dialog (settings_modal.js) over the page's own #settingsModal markup: its five categories and their
   order, the search over every category (keywords included), the Mods category's scripts permission (a third typed
   inspector that applies, reverts and follows the config like the editor's), and the rows that mirror the Mods tab and
   the Workshop window (the mods folder, the map content, the link of this PC). A small DOM parsed from mockup.html
   stands in for the browser. Pure ASCII. */
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const root = path.join(__dirname, '..');
const web = path.join(root, 'src', 'ui', 'webview');
const html = fs.readFileSync(path.join(web, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const settingsSrc = fs.readFileSync(path.join(web, 'settings_modal.js'), 'utf8');
const inspectorSrc = fs.readFileSync(path.join(web, 'typed_inspector.js'), 'utf8');
const modsTab = require(path.join(web, 'mods_tab.js'));
let passed = 0;
function test(name, fn) {
  try { fn(); } catch (e) { e.message = name + ': ' + e.message; throw e; }
  passed++;
}
/* A value from the page's realm, compared as plain data. */
const plain = v => JSON.parse(JSON.stringify(v));

/* ---- a small DOM: elements parsed from the page's markup, the selectors settings_modal.js uses */
class Node {
  constructor(tag, doc) {
    this.tagName = tag.toUpperCase(); this.ownerDocument = doc; this.children = []; this.parentNode = null;
    this.attrs = {}; this.listeners = {}; this.style = {}; this._text = ''; this.className = '';
    this.hidden = false; this.disabled = false; this.value = ''; this.checked = false; this.type = ''; this.title = '';
    const self = this;
    this.classList = {
      add(c) { if (!this.contains(c)) self.className = (self.className + ' ' + c).trim(); },
      remove(c) { self.className = self.className.split(/\s+/).filter(x => x && x !== c).join(' '); },
      contains(c) { return self.className.split(/\s+/).indexOf(c) >= 0; },
      toggle(c, force) { const on = force === undefined ? !this.contains(c) : !!force; if (on) this.add(c); else this.remove(c); return on; }
    };
  }
  get id() { return this.attrs.id || ''; }
  set id(v) { this.attrs.id = String(v); }
  get firstChild() { return this.children[0] || null; }
  setAttribute(k, v) { if (k === 'class') this.className = String(v); else this.attrs[k] = String(v); }
  getAttribute(k) { if (k === 'class') return this.className; return Object.prototype.hasOwnProperty.call(this.attrs, k) ? this.attrs[k] : null; }
  hasAttribute(k) { return this.getAttribute(k) !== null; }
  removeAttribute(k) { delete this.attrs[k]; }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  insertBefore(c, ref) {
    if (!ref) return this.appendChild(c);
    if (c.parentNode) c.parentNode.removeChild(c);
    c.parentNode = this; this.children.splice(this.children.indexOf(ref), 0, c); return c;
  }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } return c; }
  set textContent(v) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._text = String(v); }
  get textContent() { return this._text + this.children.map(c => c.textContent).join(''); }
  set innerHTML(v) { this.textContent = ''; }
  addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); }
  removeEventListener(t, f) { this.listeners[t] = (this.listeners[t] || []).filter(x => x !== f); }
  dispatch(t, extra) {
    const e = Object.assign({type: t, target: this, preventDefault() {}, stopPropagation() {}}, extra || {});
    (this.listeners[t] || []).forEach(f => f.call(this, e));
    return e;
  }
  click() { if (!this.disabled) this.dispatch('click'); }
  focus() { this.ownerDocument.activeElement = this; }
  walk(fn) { this.children.forEach(c => { fn(c); c.walk(fn); }); }
  querySelectorAll(sel) {
    const parts = sel.split(',').map(s => s.trim().split(/\s+/));
    const out = [];
    this.walk(n => { if (parts.some(p => matchesChain(n, p, this))) out.push(n); });
    out.forEach = Array.prototype.forEach;
    return out;
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  /* Shown to the player: neither it nor an ancestor is hidden. */
  shown() { for (let n = this; n; n = n.parentNode) if (n.hidden) return false; return true; }
}
function matchesOne(n, s) {
  const re = /([#.]?[\w-]+)|\[([\w-]+)(?:="([^"]*)")?\]/g;
  let m, any = false;
  while ((m = re.exec(s))) {
    any = true;
    if (m[1]) {
      const t = m[1];
      if (t[0] === '#') { if (n.id !== t.slice(1)) return false; }
      else if (t[0] === '.') { if (!n.classList.contains(t.slice(1))) return false; }
      else if (n.tagName !== t.toUpperCase()) return false;
    } else {
      const v = n.getAttribute(m[2]);
      if (v === null || (m[3] !== undefined && v !== m[3])) return false;
    }
  }
  return any;
}
function matchesChain(n, parts, scope) {
  if (!matchesOne(n, parts[parts.length - 1])) return false;
  let i = parts.length - 2, a = n.parentNode;
  for (; i >= 0 && a; a = a.parentNode) if (matchesOne(a, parts[i])) i--;
  return i < 0;
}
const VOID = {input: 1, br: 1, img: 1, use: 1, path: 1, hr: 1, meta: 1, link: 1};
function decode(t) { return t.replace(/&amp;/g, '&').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&#39;/g, "'"); }
/* The markup of one element of the page, parsed into the small DOM. */
function parse(doc, markup) {
  const top = new Node('div', doc);
  let cur = top;
  const re = /<!--[\s\S]*?-->|<\/(\w+)\s*>|<(\w+)((?:\s+[\w:-]+(?:="[^"]*")?)*)\s*(\/?)>|([^<]+)/g;
  let m;
  while ((m = re.exec(markup))) {
    if (m[1]) {
      /* a closing tag closes the nearest open element of its name; a stray one (</use>) closes nothing */
      let n = cur;
      while (n && n !== top && n.tagName !== m[1].toUpperCase()) n = n.parentNode;
      if (n && n !== top) cur = n.parentNode;
      continue;
    }
    if (m[2]) {
      const n = new Node(m[2], doc);
      (m[3].match(/[\w:-]+(?:="[^"]*")?/g) || []).forEach(a => {
        const eq = a.indexOf('=');
        const k = eq < 0 ? a : a.slice(0, eq), v = eq < 0 ? '' : decode(a.slice(eq + 2, -1));
        if (k === 'hidden') n.hidden = true;
        else if (k === 'disabled') n.disabled = true;
        else if (k === 'value') n.value = v;
        else if (k === 'type') { n.type = v; n.attrs.type = v; }
        else n.setAttribute(k, v);
      });
      cur.appendChild(n);
      if (!m[4] && !VOID[m[2].toLowerCase()]) cur = n;
      continue;
    }
    if (m[5] && m[5].trim()) { const t = new Node('#text', doc); t._text = decode(m[5].replace(/\s+/g, ' ')); cur.appendChild(t); }
  }
  return top.children[0];
}
/* The #settingsModal element as the page writes it. */
function modalMarkup() {
  const at = html.indexOf('<div class="modal-overlay" id="settingsModal"');
  assert.ok(at >= 0, 'the page has #settingsModal');
  let depth = 0, i = at;
  const re = /<div\b|<\/div>/g;
  re.lastIndex = at;
  let m;
  while ((m = re.exec(html))) {
    depth += m[0] === '</div>' ? -1 : 1;
    if (!depth) { i = m.index + 6; break; }
  }
  return html.slice(at, i);
}

/* The page around the dialog: the Mods tab's and the Workshop window's state, and what the dialog asks of them. */
function page(opts) {
  opts = opts || {};
  const doc = {activeElement: null, documentElement: new Node('html', null)};
  doc.documentElement.ownerDocument = doc;
  doc.createElement = t => new Node(t, doc);
  doc.createElementNS = (ns, t) => new Node(t, doc);
  const modal = parse(doc, modalMarkup());
  doc.body = new Node('body', doc);
  doc.body.appendChild(modal);
  doc.getElementById = id => { let f = null; doc.body.walk(n => { if (!f && n.id === id) f = n; }); return f; };
  doc.querySelectorAll = sel => doc.body.querySelectorAll(sel);
  doc.querySelector = sel => doc.body.querySelector(sel);
  const log = {posts: [], applied: [], configs: [], gets: [], toasts: [], calls: [], dialogs: []};
  const storage = Object.assign({loaded: true, root: 'C:\\Users\\player\\AppData\\Local\\snapmap-plus\\mods', busy: '', sweeping: false,
                                 content: {known: true, loading: false, storage: '1.1 GB can be cleared. 205.8 MB kept for maps, prefabs or mods.', evictableBytes: 1181116006, maps: 14, played: 3}},
                                opts.storage || {});
  const link = Object.assign({known: true, linked: false, linking: false}, opts.link || {});
  const ctx = {
    document: doc, console, JSON, Object, Array, Math, String, Number, Boolean, setInterval: () => 1, clearInterval() {},
    modsTab,
    post: m => log.posts.push(m), toast: (t, k) => log.toasts.push([t, k]),
    configGet: k => log.gets.push(k), configSet: (k, v) => log.configs.push([k, v]),
    applyBuiltinEditorSetting: (k, v) => log.applied.push([k, v]),
    dialogs: {open: (ov) => { ov.hidden = false; log.dialogs.push('open'); }, close: (ov) => { ov.hidden = true; log.dialogs.push('close'); }},
    showModsContent: () => log.calls.push('showModsContent'),
    openWorkshopAccount: () => log.calls.push('openWorkshopAccount')
  };
  if (!opts.noMods) ctx.modsUi = {storage: () => storage, refreshStorage: () => log.calls.push('refreshStorage'),
                                  sweepContent: () => log.calls.push('sweepContent'), openFolder: () => log.calls.push('openFolder')};
  if (!opts.noWorkshop) ctx.wsUi = {linkState: () => link, refresh: () => log.calls.push('wsRefresh')};
  vm.createContext(ctx);
  vm.runInContext(inspectorSrc, ctx, {filename: 'typed_inspector.js'});
  vm.runInContext(settingsSrc, ctx, {filename: 'settings_modal.js'});
  ctx.initSettingsModal();
  const byId = id => doc.getElementById(id);
  const S = name => ctx[name];
  return {ctx, doc, modal, byId, log, storage, link, S,
          search(q) { const f = byId('settingsFilter'); f.value = q; f.dispatch('input'); },
          pane(key) { return modal.querySelector('[data-settings-pane="' + key + '"]'); },
          shownRows(key) { return this.pane(key).querySelectorAll('.settings-row, .ti-row').filter(r => r.shown()); }};
}
function rowOf(p, fieldKey) { return p.modal.querySelector('[data-ti-key="' + fieldKey + '"]'); }
function toggleOf(row) { return row.querySelectorAll('input').filter(i => i.type === 'checkbox')[0]; }

test('five categories in order, each with its pane; the arrows walk them', () => {
  const p = page();
  const nav = p.modal.querySelectorAll('.settings-nav-item');
  assert.deepEqual(nav.map(n => n.getAttribute('data-settings-section')), ['editor', 'map', 'mods', 'publishing', 'rawmaps']);
  assert.deepEqual(nav.map(n => n.textContent.trim()), ['Editor', 'Map', 'Mods', 'Workshop & Publishing', 'Rawmaps']);
  assert.deepEqual(nav.map(n => n.id), ['settingsNavEditor', 'settingsNavMap', 'settingsNavMods', 'settingsNavPublishing', 'settingsNavRawmaps']);
  ['editor', 'map', 'mods', 'publishing', 'rawmaps'].forEach(k => {
    assert.ok(p.pane(k), k + ' has a pane');
    assert.ok(p.S('SETTINGS_SECTIONS')[k], k + ' has a title');
  });
  assert.equal(p.S('SETTINGS_SECTIONS').publishing.title, 'Workshop & Publishing');
  /* a click shows one pane and names it */
  nav[2].click();
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Mods');
  assert.deepEqual(p.modal.querySelectorAll('.settings-section').filter(s => !s.hidden).map(s => s.getAttribute('data-settings-pane')), ['mods']);
  assert.equal(nav[2].getAttribute('aria-selected'), 'true');
  assert.equal(nav[0].getAttribute('aria-selected'), 'false');
  /* ArrowDown and ArrowUp move through all five and wrap */
  nav[2].dispatch('keydown', {key: 'ArrowDown'});
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Workshop & Publishing');
  nav[3].dispatch('keydown', {key: 'ArrowDown'});
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Rawmaps');
  nav[4].dispatch('keydown', {key: 'ArrowDown'});
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Editor');
  nav[0].dispatch('keydown', {key: 'ArrowUp'});
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Rawmaps');
  /* openSettingsModal(section) opens at that category */
  p.ctx.openSettingsModal('publishing');
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Workshop & Publishing');
  assert.ok(!p.pane('publishing').hidden);
});

test('the scripts permission moved from Editor to Mods, where it is one typed setting on the same config key', () => {
  const p = page();
  const key = modsTab.SCRIPTED_MAPS_KEY;
  assert.equal(key, 'mods.scripted_maps');
  assert.ok(!p.S('BUILTIN_EDITOR_SETTINGS').some(f => f.key === key), 'not an Editor setting any more');
  assert.deepEqual(plain(p.S('BUILTIN_MODS_SETTINGS').map(f => [f.key, f.label, f.group, f.type, f.defaultValue])),
                   [[key, 'Play maps whose mods include scripts', 'Playing', 'bool', true]]);
  assert.equal(p.S('BUILTIN_MODS_SETTINGS')[0].description, modsTab.SCRIPTED_MAPS_NOTE);
  const row = rowOf(p, key);
  assert.ok(row, 'the Mods pane shows it');
  assert.ok(p.byId('modsSettingsHost').querySelector('[data-ti-key="' + key + '"]'), 'in its own inspector');
  assert.ok(!p.byId('editorSettingsHost').querySelector('[data-ti-key="' + key + '"]'), 'not in the Editor inspector');
  const box = toggleOf(row);
  assert.equal(box.checked, true, 'on by default');
  /* turning it off makes the dialog dirty; Apply routes it through the page's own handler (modsUi and the config) */
  assert.equal(p.byId('settingsApplyBtn').disabled, true);
  box.checked = false;
  box.dispatch('change');
  assert.equal(p.byId('settingsApplyBtn').disabled, false, 'Apply is live');
  assert.equal(p.byId('settingsRevertBtn').disabled, false);
  assert.equal(p.byId('settingsDirtyNote').textContent, 'Unsaved changes');
  p.byId('settingsApplyBtn').click();
  assert.deepEqual(p.log.applied, [[key, false]]);
  assert.equal(p.S('settingsBuiltinValues')[key], false);
  assert.ok(!p.log.posts.some(m => m.cmd === 'settingsApply'), 'a built-in key is not a mod setting');
  assert.deepEqual(p.log.toasts.pop(), ['Settings saved.', 'ok']);
  assert.equal(p.byId('settingsApplyBtn').disabled, true, 'clean after Apply');
  assert.equal(p.byId('settingsResetBtn').disabled, false, 'off is not the default');
  /* Revert puts back the applied value; Reset to defaults turns it on again */
  box.checked = true; box.dispatch('change');
  p.byId('settingsRevertBtn').click();
  assert.equal(toggleOf(rowOf(p, key)).checked, false);
  p.byId('settingsResetBtn').click();
  assert.equal(toggleOf(rowOf(p, key)).checked, true);
  assert.equal(p.byId('settingsApplyBtn').disabled, false);
  p.byId('settingsApplyBtn').click();
  assert.deepEqual(p.log.applied.pop(), [key, true]);
});

test('the scripts permission follows the config the page reads, unless the player is changing it', () => {
  const p = page();
  const key = modsTab.SCRIPTED_MAPS_KEY;
  p.ctx.settingsOnConfigValue({result: 1, key, valueJson: 'false'});
  assert.equal(toggleOf(rowOf(p, key)).checked, false, 'the stored value shows');
  assert.equal(p.byId('settingsApplyBtn').disabled, true, 'a value read is not a change');
  const box = toggleOf(rowOf(p, key));
  box.checked = true; box.dispatch('change');
  p.ctx.settingsOnConfigValue({result: 1, key, valueJson: 'false'});
  assert.equal(toggleOf(rowOf(p, key)).checked, true, 'what the player is changing is kept');
  /* a fresh state from the host keeps the unsaved change too */
  p.ctx.settingsReceiveState({mapOpen: true, mapSettings: [], editorSettings: []});
  assert.equal(toggleOf(rowOf(p, key)).checked, true);
  assert.equal(p.byId('settingsApplyBtn').disabled, false);
  /* a key the dialog does not own is ignored */
  p.ctx.settingsOnConfigValue({result: 1, key: 'other.key', valueJson: 'true'});
  /* the Editor category keeps its own settings */
  assert.deepEqual(plain(p.S('BUILTIN_EDITOR_SETTINGS').map(f => f.key)), ['theme', 'navmesh.enabled', 'navmesh.preview', 'navmesh.embed_in_saved_maps']);
});

test('Mods > Storage: the mods folder and the map content cache, with one Clear cache control', () => {
  const p = page();
  p.ctx.openSettingsModal('mods');
  assert.ok(p.log.calls.indexOf('refreshStorage') >= 0, 'opening asks for the map content');
  assert.ok(p.log.calls.indexOf('wsRefresh') >= 0, 'and for the link state');
  assert.equal(p.byId('settingsModsRoot').textContent, p.storage.root);
  assert.equal(p.byId('settingsContentNote').textContent, '1.1 GB can be cleared. 205.8 MB kept for maps, prefabs or mods.');
  assert.equal(p.byId('settingsContentView'), null, 'View maps button is gone');
  const sweep = p.byId('settingsContentSweep');
  assert.equal(sweep.textContent.trim(), 'Clear cache');
  assert.equal(sweep.disabled, false);
  p.byId('settingsModsOpenFolder').click();
  sweep.click();
  assert.deepEqual(p.log.calls.filter(c => c === 'openFolder' || c === 'sweepContent'), ['openFolder', 'sweepContent']);
  /* the rows follow the Mods tab: a removal in progress, then the new total */
  p.storage.busy = 'content'; p.storage.sweeping = true;
  p.ctx.settingsSyncExternalRows();
  assert.equal(sweep.textContent, 'Clearing...');
  assert.equal(sweep.disabled, true);
  p.storage.busy = ''; p.storage.sweeping = false; p.storage.content.evictableBytes = 0;
  p.storage.content.storage = '0 B can be cleared. 205.8 MB kept for maps, prefabs or mods.';
  p.ctx.settingsSyncExternalRows();
  assert.equal(sweep.textContent, 'Clear cache');
  assert.equal(p.byId('settingsContentNote').textContent, '0 B can be cleared. 205.8 MB kept for maps, prefabs or mods.');
  assert.equal(sweep.disabled, true);
  /* Orphan bytes can be cleared even when played is 0. */
  p.storage.content.evictableBytes = 1;
  p.storage.content.played = 0;
  p.ctx.settingsSyncExternalRows();
  assert.equal(sweep.disabled, false);
  p.storage.content.played = 3;
  /* before the Mods tab read anything */
  p.storage.root = ''; p.storage.content = {known: false, loading: true, storage: '', maps: 0, played: 0};
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsModsRoot').textContent, 'Open the Mods tab once to read it.');
  assert.equal(p.byId('settingsContentNote').textContent, 'Reading the map content...');
  assert.equal(sweep.disabled, true);
  /* a page without the Mods tab: the rows say nothing wrong and their buttons are off */
  const bare = page({noMods: true, noWorkshop: true});
  bare.ctx.openSettingsModal('mods');
  assert.equal(bare.byId('settingsModsOpenFolder').disabled, true);
  assert.equal(bare.byId('settingsContentSweep').disabled, true);
  assert.equal(bare.byId('settingsWsLink').disabled, true);
  assert.equal(bare.byId('settingsWsStatusText').textContent, 'Checking...');
});

test('Workshop & Publishing: this PC\'s link, and the publishing key with when to back it up', () => {
  const p = page();
  p.ctx.openSettingsModal('publishing');
  const pane = p.pane('publishing');
  assert.deepEqual(pane.querySelectorAll('.settings-group-head').map(h => h.textContent.trim()), ['Workshop account', 'Publishing key']);
  assert.equal(p.byId('settingsWsStatusText').textContent, 'Not linked');
  assert.ok(!/\bok\b/.test(p.byId('settingsWsStatus').className));
  assert.equal(p.byId('settingsWsLink').textContent, 'Link this PC...');
  p.byId('settingsWsLink').click();
  assert.equal(p.log.dialogs.slice(-1)[0], 'close');
  assert.equal(p.log.calls.slice(-1)[0], 'openWorkshopAccount', 'the button opens the Workshop at This PC');
  p.link.linking = true;
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsWsStatusText').textContent, 'Linking...');
  p.link.linking = false; p.link.linked = true;
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsWsStatusText').textContent, 'Linked');
  assert.match(p.byId('settingsWsStatus').className, /\bsettings-ws-status\b.*\bok\b/);
  assert.equal(p.byId('settingsWsLink').textContent, 'Open Workshop');
  p.link.known = false;
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsWsStatusText').textContent, 'Checking...');
  /* the publishing key: the backup and restore buttons publishing_key.js drives, with folded advice (no blue callout) */
  ['menuKeyNote', 'menuKeyBackup', 'menuKeyRestore'].forEach(id => assert.ok(pane.querySelector('#' + id), id));
  assert.equal(pane.querySelectorAll('.st-banner').length, 0, 'no blue callout box in Publishing');
  const text = pane.textContent;
  assert.ok(text.indexOf('Save a backup before you reinstall Windows or move to another PC') >= 0);
  assert.ok(text.indexOf('Snapmap+ cannot recover a lost key or its passphrase.') >= 0);
  assert.ok(!/\b(ECDSA|seed|signature|salt|hash|manifest)\b/i.test(text), 'plain words: ' + text);
});

test('search: every category at once, keywords included; categories with no match hide; the empty state', () => {
  const p = page();
  p.ctx.openSettingsModal('editor');
  p.search('scripts');
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Search results');
  assert.ok(!p.pane('mods').hidden, 'the Mods category answers "scripts"');
  assert.ok(p.shownRows('mods').some(r => r.getAttribute('data-ti-key') === modsTab.SCRIPTED_MAPS_KEY));
  assert.ok(p.pane('editor').hidden, 'Editor has no scripts setting any more');
  /* hidden keywords find the rows whose words differ */
  p.search('backup');
  assert.ok(!p.pane('publishing').hidden);
  assert.ok(p.shownRows('publishing').length >= 1);
  p.search('disk space');
  assert.ok(!p.pane('mods').hidden, 'storage words find the map content');
  assert.ok(p.shownRows('mods').some(r => r.textContent.indexOf('Clear cache') >= 0));
  assert.equal(p.shownRows('mods').filter(r => r.getAttribute('data-ti-key') === modsTab.SCRIPTED_MAPS_KEY).length, 0);
  p.search('link');
  assert.ok(p.shownRows('publishing').some(r => r.querySelector('#settingsWsLink')), 'the Workshop account row');
  /* every category's title is searchable: "workshop" finds the whole category */
  p.search('workshop');
  assert.ok(!p.pane('publishing').hidden);
  /* no match: the empty state, and the count in the subtitle otherwise */
  p.search('zzzz-nothing');
  assert.equal(p.byId('settingsSearchEmpty').hidden, false);
  assert.equal(p.byId('settingsSectionSub').textContent, 'No settings match your filter.');
  assert.ok(p.modal.querySelectorAll('.settings-section').every(s => s.hidden));
  p.search('navigation');
  assert.match(p.byId('settingsSectionSub').textContent, /^\d+ matching settings?$/);
  /* clearing the search goes back to the category that was open */
  p.search('');
  assert.equal(p.byId('settingsSectionTitle').textContent, 'Editor');
  assert.deepEqual(p.modal.querySelectorAll('.settings-section').filter(s => !s.hidden).map(s => s.getAttribute('data-settings-pane')), ['editor']);
  assert.ok(p.pane('mods').querySelectorAll('.settings-row, .ti-row, .settings-group, .ti-group-section').every(r => !r.hidden),
            'rows and groups hidden by a search come back');
  assert.equal(p.byId('settingsSearchEmpty').hidden, true);
});

test('the page wires the dialog to the Mods tab and the Workshop window', () => {
  assert.ok(html.indexOf("if (typeof settingsSyncExternalRows === 'function') settingsSyncExternalRows();") >= 0,
            'the Mods tab and the Workshop window tell the dialog when their state changes');
  assert.ok(/openSettings: function\s*\(section\)\s*\{\s*wsUi\.close\(\);\s*openSettingsModal\(section \|\| 'publishing'\);/.test(html),
            "the Workshop window's Publishing key settings opens this dialog");
  assert.ok(!/function showModsContent\(\)/.test(html) && /function openWorkshopAccount\(opener\)/.test(html));
  assert.ok(html.indexOf('<script src="mods_tab.js"></script>') < html.indexOf('<script src="settings_modal.js"></script>'),
            'modsTab is loaded before the dialog reads its key');
  assert.ok(!/[^\x00-\x7f]/.test(settingsSrc), 'ASCII');
  assert.ok(!/innerHTML/.test(settingsSrc));
});

test('Apply disables immediately on invalid setting input and re-enables when fixed back to original value', () => {
  const p = page();
  p.ctx.settingsReceiveState({
    mapOpen: true,
    mapSettings: [],
    editorSettings: [
      { key: 'mod/limit', label: 'Wave Limit', group: 'Mod Settings', type: 'int', min: 1, max: 10, defaultValue: 5, value: 5 }
    ]
  });
  /* Make a valid change so Apply becomes enabled. */
  const navBox = toggleOf(rowOf(p, 'navmesh.enabled'));
  navBox.checked = false;
  navBox.dispatch('change');
  assert.equal(p.byId('settingsApplyBtn').disabled, false);

  /* Type an out-of-range integer into mod/limit: Apply must disable immediately. */
  const limitRow = rowOf(p, 'mod/limit');
  const numInput = limitRow.querySelectorAll('input').filter(i => i.classList.contains('ti-num'))[0];
  numInput.value = '999';
  numInput.dispatch('input');
  assert.equal(p.byId('settingsApplyBtn').disabled, true, 'Apply disables on invalid input');
  assert.equal(p.byId('settingsDirtyNote').textContent, 'Fix invalid values');

  /* Restore original value (5): res.changed is false, but error clears so Apply must re-enable. */
  numInput.value = '5';
  numInput.dispatch('input');
  assert.equal(p.byId('settingsApplyBtn').disabled, false, 'Apply re-enables once invalid input is fixed');
  assert.equal(p.byId('settingsDirtyNote').textContent, 'Unsaved changes');
});

test('Mods > Storage note shows reading only while loading, error on failure, and settled fallback otherwise', () => {
  const p = page();
  p.storage.content = {known: false, loading: false, storage: '', error: 'Could not read the map content.', maps: 0, played: 0};
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsContentNote').textContent, 'Could not read the map content.');

  p.storage.content = {known: true, loading: false, storage: '', error: '', maps: 0, played: 0};
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsContentNote').textContent, 'No map content stored on this computer.');

  p.storage.content = {known: false, loading: false, storage: '', error: '', maps: 0, played: 0};
  p.ctx.settingsSyncExternalRows();
  assert.equal(p.byId('settingsContentNote').textContent, 'Open the Mods tab once to read it.');
});

console.log('settings_modal_test: ' + passed + ' tests passed');
