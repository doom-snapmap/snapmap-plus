/* The Mods tab's Workshop window (mods_workshop.js): its requests and the host's action table, the backend's list
   answer, Subscribed with each state's sentence and the player's choices, explicit updates, Unsubscribe's list
   of maps first, browse and subscribe, Link this PC and its poll, Publish to the Workshop
   and Publish update, the published maps behind a release, one request at a time, and the Mods tab's own buttons
   (Publish in the details pane, Get <name> from the Workshop on a missing mod of the open map). A minimal DOM stands
   in for the browser. Pure ASCII. */
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const root = path.join(__dirname, '..');
const web = path.join(root, 'src', 'ui', 'webview');
const ws = require(path.join(web, 'mods_workshop.js'));
const modsTab = require(path.join(web, 'mods_tab.js'));
const source = fs.readFileSync(path.join(web, 'mods_workshop.js'), 'utf8');
const html = fs.readFileSync(path.join(web, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const iface = fs.readFileSync(path.join(root, 'src', 'common', 'snapmap_plus_iface.h'), 'utf8').replace(/\r\n/g, '\n');
const message = fs.readFileSync(path.join(web, 'mods_message.h'), 'utf8').replace(/\r\n/g, '\n');
const hostMods = fs.readFileSync(path.join(web, 'webview_mods.cpp'), 'utf8').replace(/\r\n/g, '\n');
const embed = fs.readFileSync(path.join(root, 'src', 'ui', 'embed-page.ps1'), 'utf8');
const backend = fs.readFileSync(path.join(root, 'src', 'backend', 'modworkshop.c'), 'utf8').replace(/\r\n/g, '\n');
let passed = 0;
function test(name, fn) {
  try { fn(); } catch (e) { e.message = name + ': ' + e.message; throw e; }
  passed++;
}

/* ---- a minimal DOM */
class FakeNode {
  constructor(tag) {
    this.tagName = tag; this.children = []; this.parentNode = null; this.attrs = {}; this.style = {}; this.listeners = {};
    this.text = ''; this.className = ''; this.disabled = false; this.title = ''; this.value = ''; this.type = ''; this.id = '';
    this.checked = false; this.placeholder = '';
  }
  get firstChild() { return this.children[0] || null; }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } return c; }
  set textContent(v) { this.children = []; this.text = String(v); }
  get textContent() { return [this.text].concat(this.children.map(c => c.textContent)).filter(Boolean).join(' '); }
  set innerHTML(v) { throw new Error('mods_workshop.js must not write innerHTML'); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attrs, k) ? this.attrs[k] : null; }
  addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); }
  dispatch(t, extra) {
    const e = Object.assign({type: t, target: this, preventDefault() {}}, extra || {});
    (this.listeners[t] || []).forEach(f => f.call(this, e));
    return e;
  }
  click() { if (!this.disabled) this.dispatch('click'); }
  focus() {}
  closest(sel) {
    const cls = sel.charAt(0) === '.' ? sel.slice(1) : '';
    for (let n = this; n; n = n.parentNode) {
      if (cls && (' ' + n.className + ' ').indexOf(' ' + cls + ' ') >= 0) return n;
    }
    return null;
  }
  contains(node) { for (let n = node; n; n = n.parentNode) if (n === this) return true; return false; }
  querySelectorAll(sel) {
    const parts = sel.split(',').map(s => s.trim());
    return this.all(c => parts.some(p => {
      if (p === '[data-fk]') return c.getAttribute('data-fk') !== null;
      if (p.charAt(0) === '.') return (' ' + c.className + ' ').indexOf(' ' + p.slice(1) + ' ') >= 0;
      return c.tagName === p;
    }));
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  all(pred) {
    const out = [];
    const walk = n => n.children.forEach(c => { if (pred(c)) out.push(c); walk(c); });
    walk(this);
    return out;
  }
  buttons() { return this.all(c => c.tagName === 'button'); }
  /* A button by its label: its own text, or the words of its children (an icon and a label). */
  label() { return this.textContent.trim(); }
  button(text) { return this.buttons().find(b => b.label() === text) || null; }
}
function page(extraIds) {
  const nodes = {};
  ['modsWorkshopBtn', 'modsWorkshopModal', 'modsWorkshopHost'].concat(extraIds || []).forEach(id => {
    nodes[id] = new FakeNode('div'); nodes[id].id = id;
  });
  return {
    nodes,
    document: { createElement: t => new FakeNode(t), createElementNS: (ns, t) => new FakeNode(t) },
    byId: id => nodes[id] || null
  };
}
function make(extra) {
  const p = page(extra && extra.ids);
  const posts = [], toasts = [], timers = [];
  const ui = ws.create(Object.assign({
    document: p.document, byId: p.byId,
    post: m => posts.push(m), toast: (t, tone) => toasts.push([t, tone]),
    every: (fn, ms) => { timers.push({fn, ms}); return timers.length; },
    cancel: t => { if (timers[t - 1]) timers[t - 1].fn = null; }
  }, extra && extra.env));
  ui.bind();
  return {ui, posts, toasts, timers, p, host: p.nodes.modsWorkshopHost};
}
/* The host's answer to the outstanding request: {kind, action, data: {action, ok, message, ...members}}. */
function answer(t, ok, msg, members) {
  const last = t.posts[t.posts.length - 1];
  return t.ui.onResult({kind: 'modsActionResult', action: last.action,
                        data: Object.assign({action: last.action, ok: ok, message: msg || '', gen: 1}, members || {})});
}
const LIST = {
  linked: false, notices: ['The Workshop update did not finish. Check for updates and try again.'],
  subs: [
    {id: 'wkshop01', name: 'Crates', release: 2, size: 3 * 1024 * 1024, state: 'available', sentence: '',
     owned: false, updateAvailable: true, headBytes: 4 * 1024 * 1024},
    {id: 'demons07', name: 'Eternal Demons', release: 7, size: 60 * 1024 * 1024,
     state: 'current', sentence: 'Eternal Demons is up to date (release 7).', owned: true, updateAvailable: false}
  ],
  published: [{map: 'Hell Arena', mod: 'Eternal Demons', uses: 6, latest: 7}, {map: 'Bad', mod: 'X', uses: 3, latest: 3}],
  owned: [{id: 'demons07', release: 7}]
};

test('requests carry a verb and its fields, on the action the backend runs them on', () => {
  assert.deepEqual(ws.request('list'), {cmd: 'modsAction', action: 'workshopRead', arg: 'list'});
  assert.deepEqual(ws.request('subscribe', ['wkshop01', 'Cra\ttes\n']), {cmd: 'modsAction', action: 'workshop', arg: 'subscribe\twkshop01\tCra tes '});
  ['rollback', 'impact', 'ask', 'keep'].forEach(v => assert.equal(ws.request(v, ['wkshop01']), null));
  assert.equal(ws.request('format', []), null);
  /* the host's table and the slot's codes agree */
  assert.ok(/#define SH_MODS_ACT_WORKSHOP\s+30\b/.test(iface) && /#define SH_MODS_ACT_WORKSHOP_READ\s+31\b/.test(iface));
  ['workshop', 'workshopRead'].forEach(n => assert.ok(message.indexOf('L"' + n + '"') >= 0, n));
  assert.ok(!message.includes('workshopMap'));
  assert.ok(/SH_MODS_ACT_WORKSHOP_READ;/.test(hostMods), 'a read is followed by no fresh list');
  assert.ok(/action == SH_MODS_ACT_WORKSHOP \|\|/.test(iface) && /action == SH_MODS_ACT_WORKSHOP_READ;/.test(iface),
            'the worker runs the network verbs');
  /* every verb the page sends is one the backend handles */
  ['list', 'browse', 'detail', 'linkStart', 'linkPoll', 'unsubscribePreview', 'subscribe', 'unsubscribe', 'update',
   'copy', 'edit', 'publish'].forEach(v => assert.ok(backend.indexOf('"' + v + '"') >= 0, v));
  assert.deepEqual(ws.request('sync'), {cmd: 'modsAction', action: 'workshopRead', arg: 'sync'});
  assert.deepEqual(ws.request('detail', ['wkshop01']), {cmd: 'modsAction', action: 'workshopRead', arg: 'detail\twkshop01'});
  /* #102 #12: multiline release notes escape \, \n, \t while leaving key & screenshot paths untouched */
  assert.deepEqual(
    ws.request('publish', ['Sub\\Crates', 'v2', 'Line 1\nLine 2\tindented\\slash', 'C:\\shots\\a.png']),
    {cmd: 'modsAction', action: 'workshop', arg: 'publish\tSub\\Crates\tv2\tLine 1\\nLine 2\\tindented\\\\slash\tC:\\shots\\a.png'}
  );
  assert.ok(/#define SH_MODS_PUBLISH_PROGRESS\s+10\b/.test(iface));
});

test('the list answer: subscriptions, notices, the published maps behind, and what this computer published', () => {
  const l = ws.normList(LIST);
  assert.equal(l.subs.length, 2);
  assert.equal(l.subs[0].sentence, LIST.subs[0].sentence);
  assert.equal(l.published.length, 1, 'a map already on the latest upload is not listed');
  assert.equal(ws.publishedText(l.published[0]), 'Hell Arena was published before the latest update to Eternal Demons.');
  assert.equal(l.owned.demons07, 7);
  assert.equal(ws.releaseText(l.subs[1]), '60 MB');
  assert.deepEqual(ws.normList(null), {linked: false, notices: [], subs: [], published: [], owned: {}});
});

test('Subscribed: bordered rows with inline updates and per-row More (...) popup menu', () => {
  const t = make();
  t.p.nodes.modsWorkshopBtn.click();
  assert.equal(t.p.nodes.modsWorkshopModal.style.display, 'flex');
  assert.equal(t.posts.length, 1, 'the list once (bind asked, opening asks again only when none is waiting)');
  answer(t, true, '', LIST);
  const rows = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0);
  assert.equal(rows.length, 2);
  assert.equal(rows[0].getAttribute('data-state'), 'available');
  assert.ok(rows[1].textContent.indexOf('is up to date') < 0, 'redundant up-to-date sentence suppressed');
  assert.ok(rows[1].textContent.indexOf('Yours') >= 0 && rows[1].textContent.indexOf('Manual updates') < 0);
  const updBtn = rows[0].button('Update');
  assert.ok(updBtn);
  assert.match(updBtn.className, /\bprimary\b/);
  assert.match(updBtn.title, /Update Crates \(4\.0 MB\)/);
  assert.equal(rows[1].button('Update'), null);
  /* Check for updates is a header action. */
  const syncBtn = t.host.buttons().find(b => /\bmods-ws-sync-btn\b/.test(b.className));
  assert.ok(syncBtn && syncBtn.title === 'Check for updates');
  /* secondary actions live inside the per-row More menu */
  const menu0 = rows[0].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-menu ') >= 0)[0];
  const menu1 = rows[1].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-menu ') >= 0)[0];
  assert.equal(menu0.hidden, true);
  assert.equal(menu1.hidden, true);
  ['Make my own copy', 'Unsubscribe...'].forEach(b =>
    assert.ok(menu0.button(b), b));
  assert.ok(!menu0.button('Edit this mod here'), 'only the author edits it here');
  assert.ok(menu1.button('Edit this mod here'));
  assert.ok(t.host.textContent.indexOf('Workshop update did not finish') >= 0, 'the notices show');
  assert.ok(t.host.textContent.indexOf('Hell Arena was published before the latest update to Eternal Demons.') >= 0);
  assert.doesNotMatch(t.host.textContent, /Release \d/);
  const maps = t.host.querySelector('.mods-ws-published');
  assert.ok(maps.textContent.includes(ws.REPUBLISH_TEXT));
  assert.equal(maps.buttons().length, 0, 'the editor instructions are visible without a button');
  assert.equal(t.host.querySelector('.st-card'), null);
  /* Open More and edit the author's mod. */
  const moreBtn1 = rows[1].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0];
  moreBtn1.click();
  assert.equal(t.ui.state().openMenuId, 'demons07');
  assert.equal(menu1.hidden, false);
  assert.equal(menu1.button('Ask before updating'), null);
  assert.equal(menu1.button('Roll back'), null);
  menu1.button('Edit this mod here').click();
  assert.equal(t.ui.state().openMenuId, '');
  assert.equal(t.posts[t.posts.length - 1].arg, 'edit\tdemons07');
  answer(t, true, '');
  /* the answer of a change asks for the list again */
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
});

test('Update asks once and follows live progress until the installed release changes', () => {
  const t = make();
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  assert.equal(t.ui.updatesReady(), true);
  t.host.button('Update').click();
  assert.deepEqual(t.posts.at(-1), {cmd: 'modsAction', action: 'workshop', arg: 'update\twkshop01'});
  answer(t, true, '');
  assert.equal(t.posts.at(-1).arg, 'list');
  answer(t, true, '', LIST);
  assert.equal(t.timers.at(-1).ms, 1500);
  t.timers.at(-1).fn();
  const fetching = {...LIST.subs[0], state: 'downloading', sentence: 'Downloading (2 of 4 MB)', updateAvailable: false};
  answer(t, true, '', {...LIST, subs: [fetching]});
  assert.match(t.host.textContent, /2 of 4 MB/);
  assert.equal(t.host.button('Update'), null);
  assert.equal(t.timers.at(-1).ms, 2000);
  t.timers.at(-1).fn();
  answer(t, true, '', {...LIST, subs: [{...fetching, state: 'applying', sentence: 'Update will load in the editor or menus.'}]});
  assert.match(t.host.textContent, /in the editor or menus/);
  assert.equal(t.host.button('Update'), null);
  t.timers.at(-1).fn();
  answer(t, true, '', {...LIST, subs: [{...fetching, state: 'current', sentence: '', release: 3}]});
  assert.equal(t.ui.updatesReady(), false);
  assert.doesNotMatch(t.host.textContent, /Release 3/);
  assert.equal(t.ui.state().page, 'subscribed');
});

test('Unsubscribe lists the maps that place the mod first', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  const row0 = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[0];
  row0.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0].click();
  row0.button('Unsubscribe...').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'unsubscribePreview\twkshop01');
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', maps: [{map: 'Warehouse', removed: false, objects: ['Crate']}]});
  assert.equal(t.ui.state().page, 'unsubscribe');
  assert.ok(t.host.textContent.indexOf('show stand-ins until you subscribe again') >= 0);
  t.host.button('Unsubscribe').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'unsubscribe\twkshop01');
});

test('browse and subscribe; one request at a time', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  t.host.buttons().find(b => b.getAttribute('data-page') === 'browse').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'browse\t');
  answer(t, true, '', {browse: {mods: [{id: 'wkshop01', name: 'Crates', author: {display: 'Jo'}, summary: 'Boxes.', head_seq: 3, subscribers: 2, cover: '/media/wkshop01/cover.jpg'},
                                       {id: 'newmod01', name: 'Doors', summary: '', head_seq: 1, subscribers: 1},
                                       {id: 'BAD', name: 'x'}], cursor: 'abc'}});
  const rows = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-mod ') >= 0);
  assert.equal(rows.length, 2);
  /* cover thumbnail renders resolved origin URL; missing cover renders calm empty placeholder */
  const img0 = rows[0].all(c => c.tagName === 'img')[0];
  assert.equal(img0.src, 'https://www.snapmapplus.com/media/wkshop01/cover.jpg');
  assert.equal(rows[1].all(c => c.tagName === 'img').length, 0);
  assert.equal(rows[1].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-thumb-empty ') >= 0).length, 1);
  assert.ok(rows[0].textContent.indexOf('Subscribed') >= 0 && !rows[0].button('Subscribe'));
  const subscribed = rows[0].button('Subscribed');
  assert.equal(subscribed.disabled, true);
  assert.equal(subscribed.querySelector('use').getAttribute('href'), '#icon-check');
  assert.doesNotMatch(subscribed.className, /st-pill/);
  assert.match(rows[0].textContent, /by Jo/);
  assert.deepEqual(rows[0].querySelector('.mods-ws-res-title').children.map(c => c.textContent),
                   ['Crates', 'by Jo', '2 subscribers']);
  assert.ok(t.host.button('Search').className.includes('primary'));
  assert.ok(rows[1].button('Subscribe').querySelector('svg'));
  rows[1].button('Subscribe').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'subscribe\tnewmod01\tDoors');
  assert.equal(t.ui.state().busy, 'subscribe');
  /* Enter in search while busy does not clobber st.browse */
  const qBusy = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  qBusy.value = 'ignored';
  qBusy.dispatch('keydown', {key: 'Enter'});
  assert.equal(t.ui.state().browse.mods.length, 2, 'busy Enter preserves existing browse list');
  /* a second change while one runs is turned away (inline status while open, toast while closed) */
  t.ui.subscribe('other001', 'Other');
  assert.equal(t.ui.state().status, 'Another Workshop request is still running.');
  answer(t, true, 'Subscribed to Doors. It downloads in the background.');
  assert.equal(t.ui.state().busy, '');
  /* the search field asks with its words */
  answer(t, true, '', LIST);
  /* Load more appends the next page rather than discarding the first */
  t.host.button('Load more').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'browse\t\tabc');
  answer(t, true, '', {browse: {mods: [{id: 'newmod01', name: 'Doors', summary: '', head_seq: 1, subscribers: 1},
                                       {id: 'page2mod', name: 'Lifts', summary: 'Up.', head_seq: 4, subscribers: 9}], cursor: ''}});
  const afterMore = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-mod ') >= 0);
  assert.equal(afterMore.length, 3, 'page 1 kept, page 2 appended and deduplicated');
  assert.ok(!t.host.button('Load more'), 'no cursor hides Load more');
  const q2 = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  q2.value = 'doors';
  q2.dispatch('keydown', {key: 'Enter'});
  assert.equal(t.posts[t.posts.length - 1].arg, 'browse\tdoors');
});

test('Link this PC: the code shows and the window asks until the browser finished', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('account');
  answer(t, true, '', LIST);
  assert.ok(t.host.textContent.indexOf('Link this PC to your Workshop account') >= 0);
  t.host.button('Link this PC').click();
  answer(t, true, 'Your browser opened the Workshop. Sign in there and enter this code.', {code: 'ABCD-EFGH', interval: 5});
  assert.ok(t.host.textContent.indexOf('ABCD-EFGH') >= 0);
  assert.equal(t.timers.length, 1);
  assert.equal(t.timers[0].ms, 5000);
  answer(t, true, '', LIST);   /* the list the change asked for */
  t.timers[0].fn();
  assert.equal(t.posts[t.posts.length - 1].arg, 'linkPoll');
  answer(t, true, '', {pending: true});
  t.timers[0].fn();
  answer(t, true, 'This computer is linked to your Workshop account.', {linked: true});
  assert.equal(t.timers[0].fn, null, 'the poll stops');
  answer(t, true, '', Object.assign({}, LIST, {linked: true}));
  const linked = t.host.querySelector('.mods-ws-linked');
  assert.equal(linked.firstChild.textContent, 'This PC is linked');
  assert.equal(linked.querySelector('.st-pill'), null);
  assert.ok(linked.querySelector('.st-note'));
});

function field(t, id, value) {
  const node = t.host.all(c => c.id === 'modsWorkshop' + id)[0];
  if (value !== undefined) { node.value = value; node.dispatch('input'); }
  return node;
}
function selectedTags(t) { return cls(t, 'mods-ws-untag').map(b => b.parentNode.textContent); }
function listing(mod) {
  const t = make(), linked = {...LIST, linked: true};
  answer(t, true, '', linked);
  t.ui.publish(mod);
  answer(t, true, '', linked);
  return t;
}

test('listing edits use the raw name, validate limits, normalize tags and preserve description escapes', () => {
  const t = listing({key: 'Props', salt: 'props001', name: 'Fallback', rawName: 'Crates', files: 3612,
                     size: 2048, tags: ['Props', 'props', 'Sound__FX'], description: 'A crate.'});
  const publish = t.host.button('Publish to the Workshop');
  assert.match(cls(t, 'mods-pub-heading')[0].textContent, /Props .*3,612 files .*2 KB/);
  assert.equal(field(t, 'Name').value, 'Crates');
  assert.equal(field(t, 'Name').maxLength, 100);
  assert.equal(field(t, 'Description').value, 'A crate.');
  assert.equal(field(t, 'Description').maxLength, 500);
  field(t, 'Name', '   ');
  assert.equal(publish.disabled, true);
  field(t, 'Name', '  Stage props  ');
  field(t, 'Description', 'x'.repeat(501));
  assert.equal(publish.disabled, true);
  const desc = 'One\nTwo\tThree\\four';
  field(t, 'Description', desc);
  assert.equal(publish.disabled, false);
  assert.equal(cls(t, 'mods-ws-count').some(n => n.textContent === desc.length + ' / 500'), true);
  assert.deepEqual(selectedTags(t), ['props', 'sound-fx']);
  assert.equal(t.host.button('props').getAttribute('aria-pressed'), 'true');
  t.host.button('props').click();
  t.host.button('gameplay').click();
  cls(t, 'mods-ws-untag')[0].click();
  field(t, 'Tags', '  Sky__  Box ').dispatch('keydown', {key: ','});
  field(t, 'Tags', 'sky-box').dispatch('keydown', {key: 'Enter'});
  assert.deepEqual(selectedTags(t), ['gameplay', 'sky-box']);
  field(t, 'Tags').dispatch('keydown', {key: 'Backspace'});
  field(t, 'Tags', '-bad');
  publish.click();
  assert.ok(cls(t, 'mods-ws-tag-error')[0].textContent);
  assert.equal(t.ui.isBusy(), false);
  field(t, 'Tags', 'Custom Tag');
  publish.click();
  assert.equal(t.posts.at(-1).arg, 'publish\tProps\t\t\t@listing\tStage props\tOne\\nTwo\\tThree\\\\four\tgameplay,custom-tag');
});
test('only the empty tag field shows its hint', () => {
  const t = listing({key: 'Props', tags: ['props']});
  assert.equal(field(t, 'Tags').placeholder, '');
  cls(t, 'mods-ws-untag')[0].click();
  assert.equal(field(t, 'Tags').placeholder, 'Type a tag and press Enter');
  t.host.button('audio').click();
  assert.equal(field(t, 'Tags').placeholder, '');
});
test('tag limit leaves removal and existing quick picks available', () => {
  const t = listing({key: 'Props', tags: ['audio', ...Array.from({length: 11}, (_, i) => 'a' + i)]});
  assert.equal(field(t, 'Tags').readOnly, true);
  assert.equal(t.host.button('props').disabled, true);
  t.host.button('audio').click();
  assert.equal(field(t, 'Tags').readOnly, false);
  t.host.button('props').click();
  assert.equal(selectedTags(t).length, 12);
  assert.equal(t.host.button('props').getAttribute('aria-pressed'), 'true');
});
test('owned listings load sorted remote slots before allowing gallery changes', () => {
  const mod = {key: 'Demons', salt: 'demons07', description: 'Local description', tags: ['props']};
  const images = ['one', 'two'].map((name, i) => ({key: 'workshop/demons07/' + name + '.png', position: i, url: '/' + name}));
  const t = listing(mod);
  assert.equal(t.posts.at(-1).arg, 'detail\tdemons07');
  assert.equal(t.host.button('Add screenshots').disabled, true);
  answer(t, true, '', {detail: {id: mod.salt, media: images.slice().reverse()}});
  assert.deepEqual(t.ui.state().pubImages.map(i => i.key), images.map(i => i.key));
  cls(t, 'mods-ws-shot-pick')[1].click();
  t.host.button('Publish update').click();
  assert.ok(t.posts.at(-1).arg.endsWith('\t@media\tremote:' + images[1].key + '\tremote:' + images[0].key));
  const empty = listing(mod);
  answer(empty, true, '', {detail: {id: mod.salt, media: [images[0]]}});
  cls(empty, 'mods-ws-shot-del')[0].click();
  empty.host.button('Publish update').click();
  assert.ok(empty.posts.at(-1).arg.endsWith('\t@media'));
  const failed = listing(mod);
  answer(failed, false, 'Offline');
  failed.host.button('Publish update').click();
  assert.ok(!failed.posts.at(-1).arg.includes('@media'));
});
test('update starts from the published listing, preserves typing and ignores replies for a closed draft', () => {
  const mod = {key: 'Demons', name: 'Local', salt: 'demons07'};
  const detail = {id: mod.salt, name: 'Server', summary: 'Published', tags: ['FX', 'editor']};
  const t = listing(mod);
  assert.equal(t.posts.at(-1).arg, 'detail\tdemons07');
  assert.equal(t.ui.isBusy(), false);
  assert.equal(t.host.button('Publish update').disabled, true, 'the quiet read must not race an empty update');
  answer(t, true, '', {detail});
  assert.equal(t.host.button('Publish update').disabled, false);
  assert.equal(field(t, 'Name').value, 'Server');
  assert.equal(field(t, 'Description').value, 'Published');
  assert.deepEqual(selectedTags(t), ['fx', 'editor']);
  const offline = listing(mod);
  answer(offline, false, 'Unavailable.');
  assert.equal(offline.host.button('Publish update').disabled, false, 'a failed read leaves the local draft available');
  const edited = listing(mod);
  field(edited, 'Name', 'Typed while waiting');
  field(edited, 'Description', 'temp');
  field(edited, 'Description', '');
  edited.host.button('props').click();
  edited.host.button('props').click();
  answer(edited, true, '', {detail});
  assert.equal(field(edited, 'Name').value, 'Typed while waiting');
  assert.equal(field(edited, 'Description').value, '');
  assert.deepEqual(selectedTags(edited), []);
  const local = listing({...mod, tags: ['props'], description: 'Local text'});
  answer(local, true, '', {detail});
  assert.equal(field(local, 'Description').value, 'Published');
  assert.deepEqual(selectedTags(local), ['fx', 'editor']);
  const cleared = listing({...mod, tags: ['props'], description: 'Local text'});
  answer(cleared, true, '', {detail: {...detail, tags: [], summary: ''}});
  assert.equal(field(cleared, 'Description').value, '');
  assert.deepEqual(selectedTags(cleared), []);
  const late = listing(mod);
  late.ui.close();
  late.ui.publish(mod);
  answer(late, true, '', {detail});
  assert.equal(field(late, 'Description').value, '');
  assert.deepEqual(selectedTags(late), []);
});

test('files-only update keeps the current Workshop text and leaves all remote images untouched', () => {
  const mod = {key: 'Bosses', name: 'Bosses', rawName: 'Bosses', salt: 'demons07', description: 'Old.', tags: ['props']};
  const media = Array.from({length: 8}, (_, position) => ({
    key: 'workshop/demons07/' + position + '.png', position, url: '/media/' + position
  }));
  const detail = {id: mod.salt, name: 'Campaign Bosses', summary: 'New.\nDescription.', tags: ['campaign', 'demons'],
                  media: media.slice().reverse()};
  const t = listing(mod);
  answer(t, true, '', {detail, filesChanged: true});
  const state = t.ui.state();
  assert.ok(state.draft.checked && state.draft.listingLoaded && state.draft.mediaLoaded);
  assert.deepEqual(state.pubImages.map(img => img.key), media.map(img => img.key));
  assert.ok(state.pubImages.every(img => img.kind === 'remote'));
  t.host.button('Publish update').click();
  assert.equal(t.posts.at(-1).arg, 'publish\tBosses\t\t\t@listing\tCampaign Bosses\tNew.\\nDescription.\tcampaign,demons');
  const same = listing(mod);
  answer(same, true, '', {detail, filesChanged: false});
  assert.equal(same.host.button('Publish update').disabled, true);
});

test('Publish to the Workshop and Publish update from the Mods tab', () => {
  const LINKED = Object.assign({}, LIST, {linked: true});
  const t = make();
  answer(t, true, '', LINKED);
  assert.equal(t.ui.ownedRelease('demons07'), 7);
  assert.equal(t.ui.ownedRelease('crates01'), 0);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  assert.ok(t.host.button('Publish to the Workshop'));
  assert.equal(t.host.button('Publish to the Workshop').disabled, false);
  t.host.button('Publish to the Workshop').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'publish\tCrates\t\t\t@listing\tCrates\t\t');
  answer(t, true, 'Published to the Workshop.', {release: 1, id: 'crates01'});
  t.ui.publish({key: 'Demons', salt: 'demons07', name: 'Eternal Demons'});
  assert.ok(t.host.button('Publish update'));
});

test('the Mods tab: Publish in the details pane, Get <name> from the Workshop on a missing mod of the map', () => {
  const tabSrc = fs.readFileSync(path.join(web, 'mods_tab.js'), 'utf8');
  assert.ok(tabSrc.indexOf("'Get ' + name + ' from the Workshop'") >= 0);
  assert.ok(tabSrc.indexOf("release ? 'Publish update' : 'Publish to the Workshop'") >= 0);
  assert.ok(tabSrc.indexOf('env.workshop.onResult(d)') >= 0, 'the Workshop answers are routed to its window');
  assert.equal(typeof modsTab.create, 'function');
});

test('the page: one window, one module tag before the Mods tab, embedded', () => {
  assert.equal(html.split('<script src="mods_workshop.js"></script>').length, 2);
  assert.ok(html.indexOf('<script src="mods_workshop.js"></script>') < html.indexOf('<script src="mods_tab.js"></script>'));
  ['modsWorkshopBtn', 'modsWorkshopModal', 'modsWorkshopHost', 'modsWorkshopTitle'].forEach(id =>
    assert.ok(html.indexOf('id="' + id + '"') >= 0 || source.indexOf("'" + id + "'") >= 0, id));
  assert.ok(embed.indexOf("'mods_workshop.js'") >= 0);
  assert.ok(!/[^\x00-\x7f]/.test(source), 'ASCII');
  assert.ok(!/innerHTML/.test(source));
  /* no player sentence names the internal words */
  const lits = source.match(/'(?:[^'\\\n]|\\.)*'/g) || [];
  lits.forEach(l => assert.ok(!/\b(salt|hash|unit|manifest|bundle|composition)s?\b/i.test(l), l));
});

test('a failed startup refresh before open does not leave a stale error banner', () => {
  const t = make();
  answer(t, false, 'Snapmap+ could not do that.', {});
  assert.equal(t.ui.state().status, '');
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  assert.equal(t.ui.state().status, '');
  assert.equal(t.ui.state().tone, '');
});

/* The tabbed frame keeps its status in the header. */
function cls(t, name) { return t.host.all(c => (' ' + c.className + ' ').indexOf(' ' + name + ' ') >= 0); }
test('the window: one stable header with sync and close, three tabs and no footer', () => {
  const t = make();
  t.ui.open('subscribed');
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Workshop');
  answer(t, true, '', LIST);
  assert.equal(cls(t, 'st-modal-sub').length, 0);
  assert.equal(cls(t, 'st-modal-head')[0].querySelector('.st-pill'), null);
  const close = cls(t, 'mods-ws-close')[0];
  assert.equal(close.getAttribute('aria-label'), 'Close Workshop');
  assert.equal(close.title, 'Close (Esc)');
  /* the tabs: a tablist, one selected, its panel named */
  const bar = cls(t, 'st-modal-tabs')[0];
  assert.equal(bar.getAttribute('role'), 'tablist');
  const tabs = bar.buttons();
  assert.deepEqual(tabs.map(b => b.getAttribute('data-page')), ['subscribed', 'browse', 'account']);
  assert.deepEqual(tabs.map(b => b.text), ['Subscribed', 'Browse', 'This PC']);
  assert.deepEqual(tabs.map(b => b.getAttribute('aria-selected')), ['true', 'false', 'false']);
  assert.deepEqual(tabs.map(b => b.getAttribute('tabindex')), ['0', '-1', '-1'], 'one tab stop');
  assert.equal(tabs[0].label(), 'Subscribed 2', 'the count of subscriptions');
  assert.equal(tabs[0].all(c => /\bst-pill\b/.test(c.className)).length, 0, 'tab count is flat tabular number, no circle pill');
  assert.equal(tabs[0].all(c => /\bmods-ws-tab-count\b/.test(c.className)).length, 1);
  assert.equal(cls(t, 'st-modal-body')[0].getAttribute('aria-labelledby'), tabs[0].id);
  /* the arrow keys walk the tabs and open each one */
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'ArrowRight', target: tabs[0]});
  assert.equal(t.ui.state().page, 'browse');
  const tabs2 = cls(t, 'st-modal-tabs')[0].buttons();
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'End', target: tabs2[1]});
  assert.equal(t.ui.state().page, 'account');
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'ArrowRight', target: cls(t, 'st-modal-tabs')[0].buttons()[2]});
  assert.equal(t.ui.state().page, 'subscribed', 'the last tab wraps to the first');
  /* The sync and close controls stay together on every tab. */
  ['subscribed', 'browse', 'account'].forEach(p => {
    t.ui.open(p);
    assert.equal(cls(t, 'st-modal-foot').length, 0, p);
    assert.deepEqual(cls(t, 'st-modal-head')[0].buttons().map(b => b.getAttribute('aria-label')), ['Check for updates', 'Close Workshop']);
    assert.equal(cls(t, 'mods-ws-tabrow')[0].buttons().length, 3);
    assert.equal(t.host.all(c => c.id === 'modsWorkshopStatus')[0].getAttribute('role'), 'status');
  });
  t.ui.open('subscribed');
  const row1 = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[1];
  row1.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0].click();
  row1.button('Make my own copy').click();
  assert.match(t.host.all(c => c.id === 'modsWorkshopStatus')[0].className, /\bbusy\b/);
  /* Escape closes an open row menu first, then closes the modal on the second press */
  answer(t, true, '', LIST);
  answer(t, true, '', {});
  answer(t, true, '', LIST);
  const row0 = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[0];
  row0.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0].click();
  assert.equal(t.ui.state().openMenuId, 'wkshop01');
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'Escape'});
  assert.equal(t.ui.state().openMenuId, '', 'first Escape closes open row menu');
  assert.equal(t.ui.state().open, true, 'modal remains open after closing menu');
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'Escape'});
  assert.equal(t.p.nodes.modsWorkshopModal.style.display, 'none');
  assert.equal(t.ui.state().open, false);
});
test('Subscribed loads missing covers for visible rows and preserves the focused row', () => {
  const t = make();
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  const body = t.host.querySelector('.mods-ws-body'), rows = body.querySelectorAll('.mods-ws-row');
  body.getBoundingClientRect = () => ({top: 0, bottom: 100});
  rows[0].getBoundingClientRect = () => ({top: 15, bottom: 80});
  rows[1].getBoundingClientRect = () => ({top: 110, bottom: 180});
  body.dispatch('scroll');
  assert.equal(t.posts.at(-1).arg, 'detail\twkshop01');
  const requests = t.posts.length;
  answer(t, true, '', {detail: {id: 'wkshop01', media: [{url: '/media/art.png', position: 0}]}});
  assert.ok(rows[0].querySelector('.mods-ws-thumb-img'));
  assert.equal(t.host.querySelector('.mods-ws-row'), rows[0]);
  assert.equal(t.posts.length, requests);
});
test('Subscribed: one update action, shadowed copy, progress and centered empty states', () => {
  const states = ['available', 'downloading', 'newer', 'unpublished', 'removed', 'shadowed', 'waiting', 'current'];
  const list = Object.assign({}, LIST, {subs: states.map((st, i) => ({
    id: 'mod' + String(i).padStart(5, '0'), name: 'Mod ' + i, state: st, release: 1,
    sentence: st === 'shadowed' ? 'Your copy in mods is used' : '', owned: st === 'current',
    updateAvailable: st === 'available'}))});
  const t = make();
  t.ui.open('subscribed');
  answer(t, true, '', list);
  const rows = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0);
  assert.equal(cls(t, 'st-pill').length, 0, 'ownership and status share one plain metadata line');
  ['Update available', 'Downloading', 'Needs newer Snapmap+', 'No longer on the Workshop', 'Removed', 'Local copy in mods',
    'Waiting', 'Yours'].forEach((text, i) => assert.ok(rows[i].querySelector('.st-dot-meta').textContent.includes(text), text));
  assert.ok(rows[0].button('Update'));
  assert.ok(rows[0].button('Update').querySelector('svg'));
  assert.deepEqual(rows[5].buttons().map(b => b.label()).filter(Boolean), ['Unsubscribe...']);
  rows[5].button('Unsubscribe...').click();
  answer(t, true, '', {id: 'mod00005', name: 'Mod 5', shadowed: true, maps: []});
  assert.match(t.host.textContent, /Your copy in mods will still be used/);
  assert.doesNotMatch(t.host.textContent, /stand-ins|None of your maps/);
  assert.ok(rows[7].textContent.indexOf('Yours') >= 0);
  assert.match(rows[1].button('Unsubscribe...').className, /\bdanger\b/);
  /* no subscription: centered empty state */
  const e = make();
  e.ui.open('subscribed');
  answer(e, true, '', Object.assign({}, LIST, {subs: [], published: []}));
  assert.ok(e.host.textContent.indexOf('No subscriptions yet') >= 0);
  assert.equal(cls(e, 'mods-ws-empty').length, 1);
  e.host.button('Browse the Workshop').click();
  assert.equal(e.ui.state().page, 'browse');
  assert.equal(e.posts[e.posts.length - 1].arg, 'browse\t');
  /* Browse empty also renders centered empty-state layout */
  answer(e, true, '', {browse: {mods: [], cursor: ''}});
  assert.equal(cls(e, 'mods-ws-empty').length, 1);
  assert.ok(e.host.textContent.indexOf('No Workshop mods yet') >= 0);
});
test('This PC: flat flow, centered code box, quiet Manage key footer row, linked tab dot', () => {
  const copied = [], settings = [];
  const t = make({env: {copy: x => copied.push(x), openSettings: s => settings.push(s)}});
  answer(t, true, '', LIST);
  t.ui.open('account');
  answer(t, true, '', LIST);
  assert.deepEqual(t.ui.linkState(), {known: true, linked: false, linking: false});
  const acct = cls(t, 'mods-ws-account')[0];
  assert.equal(acct.all(c => c.tagName === 'li').length, 2, 'what else linking does');
  assert.match(t.host.button('Link this PC').className, /\bprimary\b/);
  t.host.button('Link this PC').click();
  answer(t, true, 'Your browser opened the Workshop. Sign in there and confirm this code.',
         {code: 'K7QD-M2XP', url: 'https://www.snapmapplus.com/link', opened: true, interval: 5});
  assert.deepEqual(t.ui.linkState(), {known: true, linked: false, linking: true});
  const panel = cls(t, 'mods-ws-code-panel')[0];
  assert.equal(panel.all(c => c.id === 'modsWorkshopCode')[0].textContent, 'K7QD-M2XP');
  assert.ok(panel.textContent.indexOf('Confirm this code in your browser') >= 0);
  assert.ok(panel.textContent.indexOf('https://www.snapmapplus.com/link') >= 0, 'the link page, to open by hand');
  assert.ok(panel.textContent.indexOf('The code works for 10 minutes.') >= 0);
  t.host.button('Copy code').click();
  t.host.button('Copy link').click();
  assert.deepEqual(copied, ['K7QD-M2XP', 'https://www.snapmapplus.com/link']);
  assert.ok(t.host.button('Get a new code'), 'quiet Get a new code link when code is shown');
  assert.deepEqual(t.toasts.slice(-2).map(x => x[0]), ['Copied the code.', 'Copied the link.']);
  /* a browser that did not open: the words say where to go */
  answer(t, true, '', LIST);
  t.host.button('Get a new code').click();
  answer(t, true, '', {code: 'AAAA-BBBB', url: 'https://www.snapmapplus.com/link', opened: false, interval: 5});
  assert.ok(cls(t, 'mods-ws-code-panel')[0].textContent.indexOf('Open the link below and enter this code') >= 0);
  /* the key: single hairline footer row with Manage key... */
  const key = cls(t, 'mods-ws-key-foot')[0];
  assert.ok(key.textContent.indexOf('Back it up before reinstalling Windows or moving to another PC') >= 0);
  key.button('Manage key...').click();
  assert.deepEqual(settings, ['publishing']);
  /* without a clipboard the copy buttons are not offered */
  const bare = make();
  answer(bare, true, '', LIST);
  bare.ui.open('account');
  answer(bare, true, '', LIST);
  bare.host.button('Link this PC').click();
  answer(bare, true, '', {code: 'CCCC-DDDD', url: 'https://www.snapmapplus.com/link', opened: true, interval: 5});
  assert.ok(!bare.host.button('Copy code') && !bare.host.button('Copy link'));
  assert.ok(bare.host.textContent.indexOf('CCCC-DDDD') >= 0);
  /* Linked is a quiet status. */
  const linked = make();
  answer(linked, true, '', Object.assign({}, LIST, {linked: true}));
  linked.ui.open('account');
  assert.ok(!linked.host.button('Link this PC'));
  assert.equal(cls(linked, 'st-banner').length, 0);
  assert.match(linked.host.textContent, /Subscriptions sync automatically/);
  assert.equal(cls(linked, 'mods-ws-tab-dot').length, 1, 'subtle linked dot on This PC tab');
  assert.deepEqual(linked.ui.linkState(), {known: true, linked: true, linking: false});
  /* closing the window ends the link: the code is not shown, or reported, again */
  bare.ui.close();
  assert.equal(bare.ui.linkState().linking, false);
});
test('Publish: no release-number fields, unlinked disables Publish, screenshots strip, and update title', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Publish to the Workshop');
  assert.ok(!cls(t, 'st-modal-tabs').length, 'a sub-page has no tabs');
  assert.equal(t.host.all(c => c.id === 'modsWorkshopLabel').length, 0, 'no Release name input');
  assert.equal(t.host.all(c => c.id === 'modsWorkshopNotes').length, 0, 'no Release notes input');
  const foot = cls(t, 'st-modal-foot-actions')[0];
  assert.deepEqual(foot.buttons().map(b => b.label()), ['Cancel', 'Publish to the Workshop']);
  /* this PC is not linked: banner shows AND Publish button is disabled */
  const unlinked = cls(t, 'mods-ws-unlinked')[0];
  assert.ok(unlinked.textContent.indexOf('This PC is not linked to your Workshop account yet.') >= 0);
  assert.equal(foot.button('Publish to the Workshop').disabled, true, 'Publish disabled while unlinked');
  cls(t, 'st-modal-foot-actions')[0].button('Cancel').click();
  assert.equal(t.ui.state().open, false);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  cls(t, 'mods-ws-unlinked')[0].button('Link this PC').click();
  assert.equal(t.ui.state().page, 'account', 'Link this PC goes to This PC');
  t.ui.close();
  const ln = make();
  answer(ln, true, '', Object.assign({}, LIST, {linked: true}));
  ln.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  assert.equal(ln.host.all(c => /\bmods-ws-unlinked\b/.test(c.className)).length, 0, 'a linked PC publishes without the note');
  assert.equal(cls(ln, 'st-modal-foot-actions')[0].button('Publish to the Workshop').disabled, false);
  /* an empty foot takes no room */
  ln.ui.open('subscribed');
  assert.equal(cls(ln, 'st-modal-foot').length, 0);
  /* an update says the mod is published without version numbers */
  t.ui.publish({key: 'Demons', salt: 'demons07', name: 'Eternal Demons'});
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Publish update');
  assert.equal(t.host.all(c => c.id === 'modsWorkshopName')[0].value, 'Eternal Demons');
});
test('Unsubscribe: the maps first, Cancel and the destructive choice in the foot', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  const row0 = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[0];
  row0.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0].click();
  row0.button('Unsubscribe...').click();
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', maps: [{map: 'Warehouse', removed: false, objects: ['Crate']}]});
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Unsubscribe from Crates');
  assert.equal(cls(t, 'st-banner').filter(b => /\bwarn\b/.test(b.className)).length, 1, 'the warning');
  const foot = cls(t, 'st-modal-foot-actions')[0];
  assert.deepEqual(foot.buttons().map(b => b.label()), ['Cancel', 'Unsubscribe']);
  assert.match(foot.button('Unsubscribe').className, /\bdanger-solid\b/);
  foot.button('Cancel').click();
  assert.equal(t.ui.state().page, 'subscribed');
  /* Back from a sub-page's head */
  cls(t, 'mods-ws-row')[0].button('Unsubscribe...').click();
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', maps: []});
  assert.equal(cls(t, 'st-modal-body')[0].button('Back'), null);
  cls(t, 'st-modal-head')[0].button('Back').click();
  assert.equal(t.ui.state().page, 'subscribed');
});

test('Workshop Mod Detail: clicking browse row opens screenshot gallery with filmstrip, nav, and Subscribe', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('browse');
  answer(t, true, '', LIST);
  const tags = ['Double Doors', 'gameplay', 'props', 'FX', 'double_doors', '#bad'];
  answer(t, true, '', {browse: {mods: [{id: 'newmod01', name: 'Doors Pack', tags, summary: 'Custom doors.', head_seq: 4, subscribers: 42,
                                        cover: '/media/newmod01/1.png'}], cursor: ''}});
  const row = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-mod ') >= 0)[0];
  assert.deepEqual(row.querySelectorAll('.mods-ws-tag').map(c => c.textContent), ['double-doors', 'gameplay', 'props']);
  row.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-thumb-btn ') >= 0)[0].click();
  assert.equal(t.ui.state().page, 'detail');
  assert.equal(t.posts[t.posts.length - 1].arg, 'detail\tnewmod01');
  answer(t, true, '', {store: 'http://127.0.0.1:8787', detail: {id: 'newmod01', name: 'Doors Pack', author: {handle: 'jo_handle', display: 'Jo', avatar: ''}, summary: 'Three blast doors.', tags, head_seq: 4, subscribers: 42,
                                cover: '/media/newmod01/1.png',
                                media: [{key: 'a', url: '/media/newmod01/1.png', position: 0},
                                        {key: 'b', url: '/media/newmod01/2.png', position: 1},
                                        {key: 'c', url: '/media/newmod01/3.png', position: 2}]}});
  assert.deepEqual(cls(t, 'mods-ws-tag').map(c => c.textContent), ['double-doors', 'gameplay', 'props', 'fx']);
  assert.ok(t.host.textContent.indexOf('by Jo') >= 0, 'author object formats as display name, not [object Object]');
  assert.equal(t.host.textContent.indexOf('[object Object]'), -1);
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '1 / 3');
  assert.equal(cls(t, 'mods-ws-stage-img')[0].src, 'http://127.0.0.1:8787/media/newmod01/1.png');
  assert.equal(cls(t, 'mods-ws-film-item').length, 3);
  /* Keyboard ArrowRight / ArrowLeft cycle the gallery */
  const modal = t.p.nodes.modsWorkshopModal;
  modal.dispatch('keydown', {key: 'ArrowRight', target: modal, preventDefault() {}});
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '2 / 3');
  modal.dispatch('keydown', {key: 'ArrowLeft', target: modal, preventDefault() {}});
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '1 / 3');
  /* Next / Prev chevrons and filmstrip click update active image */
  cls(t, 'mods-ws-stage-next')[0].click();
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '2 / 3');
  assert.equal(cls(t, 'mods-ws-stage-img')[0].src, 'http://127.0.0.1:8787/media/newmod01/2.png');
  cls(t, 'mods-ws-film-item')[2].click();
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '3 / 3');
  cls(t, 'mods-ws-stage-prev')[0].click();
  assert.equal(cls(t, 'mods-ws-stage-count')[0].textContent, '2 / 3');
  /* Subscribe button is primary in footer; Back returns to Browse */
  const foot = cls(t, 'st-modal-foot-actions')[0];
  assert.match(foot.button('Subscribe').className, /\bprimary\b/);
  assert.ok(foot.button('Subscribe').querySelector('svg'));
  assert.equal(cls(t, 'mods-ws-sync-btn').length, 0);
  assert.equal(cls(t, 'st-modal-body')[0].button('Back'), null);
  cls(t, 'st-modal-head')[0].button('Back').click();
  assert.equal(t.ui.state().page, 'browse');
});

test('Publish screenshots strip: pick, promote to cover, remove, max 8 limit, and publish fields', () => {
  const LINKED = Object.assign({}, LIST, {linked: true});
  const t = make();
  answer(t, true, '', LINKED);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  t.host.button('Add screenshots').click();
  assert.deepEqual(t.posts[t.posts.length - 1], {cmd: 'modsWorkshopPickImages', maxCount: 8});
  t.ui.onImagesPicked({ok: true, images: [
    {path: 'C:\\shots\\a.png', name: 'a.png', bytes: 1200, dataUrl: 'data:image/jpeg;base64,AAA'},
    {path: 'C:\\shots\\b.png', name: 'b.png', bytes: 1500, dataUrl: 'data:image/jpeg;base64,BBB'}
  ], skipped: 1});
  assert.equal(t.ui.state().pubImages.length, 2);
  assert.ok(t.ui.state().status.indexOf('Skipped 1 file') >= 0);
  assert.equal(cls(t, 'mods-ws-shot-cap')[0].textContent, 'Cover');
  /* clicking slot 2 promotes b.png to Cover (index 0) */
  cls(t, 'mods-ws-shot-pick')[1].click();
  assert.deepEqual(t.ui.state().pubImages.map(x => x.name), ['b.png', 'a.png']);
  assert.equal(cls(t, 'mods-pub-cover')[0].src, 'data:image/jpeg;base64,BBB');
  assert.equal(cls(t, 'mods-ws-shot-pick')[0].getAttribute('aria-current'), 'true');
  /* Publish sends trailing image paths in Cover-first order */
  t.host.button('Publish to the Workshop').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'publish\tCrates\t\t\t@listing\tCrates\t\t\tC:\\shots\\b.png\tC:\\shots\\a.png');
  answer(t, true, 'Published release 1.', {release: 1, id: 'crates01', imagesUploaded: 2});
  assert.equal(t.ui.state().pubImages.length, 0, 'images cleared on publish success');
  /* max 8 hides + Add; removing brings it back */
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  const eight = [];
  for (let i = 0; i < 8; i++) eight.push({path: 'C:\\s\\' + i + '.png', name: i + '.png', bytes: 100, dataUrl: 'data:image/jpeg;base64,X'});
  t.ui.onImagesPicked({ok: true, images: eight, skipped: 0});
  assert.equal(t.host.button('Add screenshots'), null, '8 images hides + Add');
  cls(t, 'mods-ws-shot-del')[0].click();
  assert.equal(t.ui.state().pubImages.length, 7);
  assert.ok(t.host.button('Add screenshots'), 'removing an image restores + Add');
  /* close() clears pubImages and late onImagesPicked while closed is ignored */
  t.ui.close();
  assert.equal(t.ui.state().pubImages.length, 0);
  t.ui.onImagesPicked({ok: true, images: [{path: 'C:\\late.png', name: 'late.png', bytes: 100, dataUrl: ''}], skipped: 0});
  assert.equal(t.ui.state().pubImages.length, 0);
});

test('audit regressions: closed linkStart never starts poll, non-linkPoll error keeps poll running', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('account');
  answer(t, true, '', LIST);
  t.host.button('Link this PC').click();
  t.ui.close();
  answer(t, true, '', {code: 'DEAD-BEEF', interval: 5});
  assert.equal(t.timers.length, 0, 'closing before linkStart returns never starts a poll timer');
  assert.equal(t.ui.state().link, null);
});

test('#100 #1: failed Workshop action preserves error banner and does not wipe via refreshList or dlTimer', () => {
  const t = make();
  const dlList = Object.assign({}, LIST, {
    subs: [LIST.subs[0], Object.assign({}, LIST.subs[1], {state: 'downloading'})]
  });
  answer(t, true, '', dlList);
  t.ui.open('subscribed');
  answer(t, true, '', dlList);
  const countBefore = t.posts.length;
  t.host.all(c => /\bmods-ws-row\b/.test(c.className))[0].buttons().find(b => /\bmods-ws-update-btn\b/.test(b.className)).click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'update\twkshop01');
  answer(t, false, 'Disk full while updating.');
  assert.equal(t.ui.state().status, 'Disk full while updating.');
  assert.equal(t.ui.state().tone, 'err');
  assert.equal(t.posts.length, countBefore + 1, 'failed update does NOT trigger refreshList');
  /* dlTimer quiet list refresh does NOT wipe update error */
  t.timers[0].fn();
  answer(t, true, '', dlList);
  assert.equal(t.ui.state().status, 'Disk full while updating.');
  assert.equal(t.ui.state().tone, 'err');
});

test('#100 #3: Subscribed and Browse clear Reading... on failure and offer Retry', () => {
  const t = make();
  t.ui.open('subscribed');
  answer(t, false, 'Offline.');
  assert.equal(t.ui.state().listFailed, true);
  assert.ok(t.host.textContent.indexOf('Could not load subscriptions') >= 0);
  assert.ok(t.host.button('Retry'));
  t.host.button('Retry').click();
  answer(t, true, '', LIST);
  assert.equal(t.ui.state().listFailed, false);
  /* Browse failure */
  t.host.buttons().find(b => b.getAttribute('data-page') === 'browse').click();
  answer(t, false, 'Workshop unreachable.');
  assert.equal(t.ui.state().browseFailed, true);
  assert.ok(t.host.textContent.indexOf('Could not reach the Workshop') >= 0);
  t.host.button('Retry').click();
  answer(t, true, '', {browse: {mods: [], cursor: ''}});
  assert.equal(t.ui.state().browseFailed, false);
});

test('#100 #10 & Directive 8: Publish progress bar live updates and survives close/reopen mid-publish', () => {
  const LINKED = Object.assign({}, LIST, {linked: true});
  const t = make();
  answer(t, true, '', LINKED);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  t.host.button('Publish to the Workshop').click();
  assert.equal(t.ui.state().busy, 'publish');
  assert.ok(t.host.all(c => c.id === 'modsWorkshopPublishProgress')[0], 'progress block mounts on publish start');
  /* Live progress tick updates stage, bytes, and percentage */
  t.ui.onPublishProgress({data: {ok: true, progress: {active: true, stage: 'uploading', doneBytes: 412 * 1024 * 1024,
    totalBytes: Math.round(1.08 * 1024 * 1024 * 1024), doneFiles: 120, totalFiles: 724, mediaDone: 0, mediaTotal: 3, label: ''}}});
  const prog = t.host.all(c => c.id === 'modsWorkshopPublishProgress')[0];
  assert.ok(prog.textContent.indexOf('Uploading files (120 / 724)...') >= 0);
  assert.ok(prog.textContent.indexOf('412 MB / 1.08 GB') >= 0);
  assert.ok(prog.textContent.indexOf('37%') >= 0 || prog.textContent.indexOf('38%') >= 0);
  /* Close and reopen mid-publish preserves publishMod, progress, and busy status */
  t.ui.close();
  t.ui.open();
  assert.equal(t.ui.state().page, 'publish');
  assert.equal(t.ui.state().publishMod.key, 'Crates');
  assert.equal(t.ui.state().status, 'Publishing to the Workshop...');
  assert.ok(t.host.all(c => c.id === 'modsWorkshopPublishProgress')[0]);
  /* Clicking publish on another mod does not clobber active publishMod */
  t.ui.publish({key: 'Demons', salt: 'demons07', name: 'Eternal Demons'});
  assert.equal(t.ui.state().publishMod.key, 'Crates');
  /* Screenshot stage updates counters */
  t.ui.onPublishProgress({data: {ok: true, progress: {active: true, stage: 'screenshots', doneBytes: 0, totalBytes: 0,
    doneFiles: 724, totalFiles: 724, mediaDone: 2, mediaTotal: 3, label: ''}}});
  assert.ok(t.host.all(c => c.id === 'modsWorkshopPublishProgress')[0].textContent.indexOf('Uploading screenshots (2 / 3)...') >= 0);
  answer(t, true, 'Published release 1.', {release: 1, id: 'crates01'});
  assert.equal(t.ui.state().pubProgress, null);
  assert.equal(t.ui.state().page, 'subscribed');
});

test('Check for updates button sends sync and refreshes list', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  const syncBtn = t.host.buttons().find(b => /\bmods-ws-sync-btn\b/.test(b.className));
  syncBtn.click();
  assert.deepEqual(t.posts[t.posts.length - 1], {cmd: 'modsAction', action: 'workshopRead', arg: 'sync'});
  answer(t, true, 'Checking the Workshop for updates.', {syncing: true});
  assert.ok(!t.host.textContent.includes('Checking the Workshop for updates.'));
  assert.equal(cls(t, 'st-modal-foot').length, 0);
  assert.equal(t.posts[t.posts.length - 1].arg, 'list', 'sync triggers follow-up list refresh');
});

test('Subscribe starts sync polling and transitions waiting -> downloading -> current live', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('browse');
  answer(t, true, '', LIST);
  answer(t, true, '', {browse: {mods: [{id: 'waw2016p', name: 'WaW Weapons', summary: 'WW2 arsenal.', head_seq: 1, subscribers: 10}], cursor: ''}});
  const row = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-mod ') >= 0)[0];
  row.button('Subscribe').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'subscribe\twaw2016p\tWaW Weapons');
  const timersBefore = t.timers.length;
  answer(t, true, 'Subscribed to WaW Weapons. It downloads in the background.');
  /* subscribe ok starts sync poll (1500 ms) AND triggers immediate list refresh */
  assert.equal(t.timers.length, timersBefore + 1, 'subscribe starts sync poll timer');
  assert.equal(t.timers[timersBefore].ms, 1500);
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
  /* 1st list response: mod is still waiting -> sync poll stays active */
  const waitingSub = {id: 'waw2016p', name: 'WaW Weapons', release: 0, size: 0, state: 'waiting',
    sentence: 'WaW Weapons downloads the next time Snapmap+ reaches the Workshop.', owned: false, updateAvailable: false};
  answer(t, true, '', Object.assign({}, LIST, {subs: [waitingSub]}));
  assert.ok(t.timers[timersBefore].fn !== null, 'sync poll continues while newly subscribed mod is waiting');
  /* sync poll tick requests list -> transitions to downloading (hands off to 2000 ms dlTimer) */
  t.timers[timersBefore].fn();
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
  const dlSub = Object.assign({}, waitingSub, {state: 'downloading', sentence: 'Downloading release 1 (42 of 327 MB)'});
  answer(t, true, '', Object.assign({}, LIST, {subs: [dlSub]}));
  assert.equal(t.timers[timersBefore].fn, null, 'sync poll hands off once dlTimer takes over');
  const dlIdx = t.timers.length - 1;
  assert.equal(t.timers[dlIdx].ms, 2000);
  /* dlTimer tick requests list -> transitions to current and stops polling */
  t.timers[dlIdx].fn();
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
  const currentSub = Object.assign({}, waitingSub, {release: 1, size: 327 * 1024 * 1024, state: 'current',
    sentence: 'WaW Weapons is up to date (release 1).'});
  answer(t, true, '', Object.assign({}, LIST, {subs: [currentSub]}));
  assert.equal(t.timers[dlIdx].fn, null, 'dlTimer stops once mod reaches current');
  assert.equal(t.ui.state().list.subs[0].state, 'current');
  assert.equal(t.ui.state().list.subs[0].release, 1);
});

test('Publish update disables primary button when listing, tags, screenshots and files are unchanged', () => {
  const images = [
    {key: 'workshop/demons07/cover.png', position: 0, url: '/media/demons07/cover.png'},
    {key: 'workshop/demons07/alt.png', position: 1, url: '/media/demons07/alt.png'}
  ];
  const mod = {
    key: 'Demons', salt: 'demons07', name: 'Eternal Demons', rawName: 'Eternal Demons',
    description: 'Cross-game demons.', tags: ['props', 'demons'], files: 12, size: 4096
  };
  const detail = {
    id: 'demons07', name: 'Eternal Demons', summary: 'Cross-game demons.',
    /* Server stores tags sorted alphabetically; unordered equal set must still count as unchanged. */
    tags: ['demons', 'props'], media: images
  };
  const t = listing(mod);
  const btn = () => t.host.button('Publish update');
  assert.equal(btn().disabled, true, 'disabled while quiet detail read is in flight');
  answer(t, true, '', {detail, filesChanged: false});
  assert.equal(btn().disabled, true, 'disabled when build and listing have no changes');
  assert.equal(btn().title, 'No changes to publish');
  assert.match(btn().className, /\bbtn\b.*\bst-btn\b.*\bprimary\b/, 'uses Studio primary disabled token classes');

  /* Editing Name enables Publish update; reverting disables it again. */
  field(t, 'Name', 'Eternal Demons Plus');
  assert.equal(btn().disabled, false);
  assert.equal(btn().title, '');
  field(t, 'Name', 'Eternal Demons');
  assert.equal(btn().disabled, true);

  /* Editing Description enables Publish update; reverting disables it again. */
  field(t, 'Description', 'Updated description.');
  assert.equal(btn().disabled, false);
  field(t, 'Description', 'Cross-game demons.');
  assert.equal(btn().disabled, true);

  /* Toggling a tag chip or typing a pending tag enables Publish update; reverting disables it again. */
  t.host.button('fx').click();
  assert.equal(btn().disabled, false);
  t.host.button('fx').click();
  assert.equal(btn().disabled, true);
  field(t, 'Tags', 'arena');
  assert.equal(btn().disabled, false);
  field(t, 'Tags', '');
  assert.equal(btn().disabled, true);

  /* Promoting another screenshot to cover enables Publish update; restoring cover order disables it again. */
  cls(t, 'mods-ws-shot-pick')[1].click();
  assert.equal(btn().disabled, false);
  cls(t, 'mods-ws-shot-pick')[1].click();
  assert.equal(btn().disabled, true);

  /* Changed local mod files keep Publish update enabled even when listing text/tags/media match. */
  const dirty = listing(mod);
  answer(dirty, true, '', {detail, filesChanged: true});
  assert.equal(dirty.host.button('Publish update').disabled, false);
  assert.equal(dirty.host.button('Publish update').title, '');
});

test('external unsubscribe from Mods tab opens direct confirmation and closes back to opener', () => {
  const t = make();
  answer(t, true, '', LIST);
  let focused = 0;
  const opener = Object.assign(new FakeNode('button'), {id: 'modsUnsubscribeBtn', isConnected: true, focus() { focused++; }});
  assert.equal(t.ui.unsubscribe('wkshop01', opener), true);
  assert.equal(t.posts.at(-1).arg, 'unsubscribePreview\twkshop01');
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', maps: [{map: 'Warehouse', objects: ['Crate']}]});
  assert.equal(t.ui.state().open, true);
  assert.equal(t.ui.state().page, 'unsubscribe');
  assert.equal(cls(t, 'st-modal-head')[0].button('Back'), null, 'external confirmation has no Back subpage button');
  cls(t, 'st-modal-foot-actions')[0].button('Cancel').click();
  assert.equal(t.ui.state().open, false);
  assert.equal(focused, 1);

  /* Confirming Unsubscribe closes the modal and emits the toast in the Mods tab. */
  assert.equal(t.ui.unsubscribe('wkshop01', opener), true);
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', maps: []});
  cls(t, 'st-modal-foot-actions')[0].button('Unsubscribe').click();
  assert.equal(t.posts.at(-1).arg, 'unsubscribe\twkshop01');
  answer(t, true, 'Unsubscribed.');
  assert.equal(t.ui.state().open, false);
  assert.deepEqual(t.toasts.at(-1), ['Unsubscribed.', 'ok']);
});

test('Browse website parity: multi-select Filter dropdown, Sort selector, relevance page cursor, tag pills, and Clear filters', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('browse');
  answer(t, true, '', LIST);
  assert.equal(t.posts.at(-1).arg, 'browse\t');
  answer(t, true, '', {browse: {mods: [
    {id: 'newmod01', name: 'Doors Pack', tags: ['demons', 'weapons', 'props', 'fx'], summary: 'Doors.', head_seq: 1, subscribers: 5}
  ], cursor: null}});

  /* Top-level Browse toolbar uses Filter dropdown + Sort select, not a flat tag-pill row. */
  assert.equal(cls(t, 'mods-ws-choices').length, 0, 'no top-level tag pills row in Browse');
  const filterBtn = t.host.all(c => c.id === 'modsWorkshopFilterBtn')[0];
  const filterMenu = t.host.all(c => c.id === 'modsWorkshopFilterMenu')[0];
  const filterBadge = t.host.all(c => c.id === 'modsWorkshopFilterCount')[0];
  const sortSelect = t.host.all(c => c.id === 'modsWorkshopSort')[0];
  const queryInput = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  assert.ok(filterBtn && filterMenu && sortSelect && queryInput);
  assert.equal(queryInput.placeholder, 'Search mods, tags, authors');
  assert.equal(filterMenu.hidden, true);
  assert.equal(filterBadge.hidden, true);
  assert.deepEqual(sortSelect.children.map(o => o.textContent),
    ['Recently updated', 'Most rated', 'Most subscribed', 'Most discussed', 'Newest']);

  /* Overflow tag count renders as +1 without polluting .mods-ws-tag list. */
  assert.equal(cls(t, 'mods-ws-tag-more')[0].textContent, '+1');

  /* Opening Filter dropdown and checking multiple tags sends comma-joined tags while keeping menu open. */
  filterBtn.click();
  assert.equal(t.ui.state().filterOpen, true);
  assert.equal(t.host.all(c => c.id === 'modsWorkshopFilterMenu')[0].hidden, false);
  const demonsItem = t.host.all(c => c.getAttribute('data-tag') === 'demons')[0];
  demonsItem.click();
  assert.equal(t.posts.at(-1).arg, 'browse\t\t\tdemons');
  assert.equal(t.ui.state().filterOpen, true, 'Filter dropdown stays open for multi-select');
  /* Rapid second tag selection while first browse is in flight queues latest filter without error. */
  t.host.all(c => c.getAttribute('data-tag') === 'weapons')[0].click();
  assert.equal(t.ui.state().tone, '');
  answer(t, true, '', {browse: {mods: [], cursor: ''}});
  assert.equal(t.posts.at(-1).arg, 'browse\t\t\tdemons,weapons');
  answer(t, true, '', {browse: {mods: [
    {id: 'newmod01', name: 'Doors Pack', tags: ['demons', 'weapons'], summary: 'Doors.', head_seq: 1, subscribers: 5}
  ], cursor: null, total: 1}});
  assert.deepEqual(t.ui.state().tags, ['demons', 'weapons']);
  assert.equal(t.host.all(c => c.id === 'modsWorkshopFilterCount')[0].textContent, '2');
  assert.match(t.host.all(c => c.id === 'modsWorkshopFilterBtn')[0].className, /\bis-active\b/);

  /* Escape closes open Filter dropdown first without closing the Workshop modal. */
  t.p.nodes.modsWorkshopModal.dispatch('keydown', {key: 'Escape'});
  assert.equal(t.ui.state().filterOpen, false);
  assert.equal(t.ui.state().open, true);

  /* Text search switches default Sort option to Best match and supports page-based relevance pagination. */
  const q = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  q.value = 'doom 3';
  q.dispatch('keydown', {key: 'Enter'});
  assert.equal(t.posts.at(-1).arg, 'browse\tdoom 3\t\tdemons,weapons');
  answer(t, true, '', {browse: {mods: [
    {id: 'newmod01', name: 'Doors Pack', tags: ['demons', 'weapons'], summary: 'Doors.', head_seq: 1, subscribers: 5}
  ], cursor: null, total: 30, page: 1, per_page: 24, total_pages: 2}});
  const sortWithQuery = t.host.all(c => c.id === 'modsWorkshopSort')[0];
  assert.equal(sortWithQuery.children[0].textContent, 'Best match');
  assert.equal(sortWithQuery.value, '');
  assert.ok(t.host.textContent.includes('30 mods'));
  assert.ok(t.host.button('Load more'), 'page < total_pages synthesizes page:2 Load more cursor');
  t.host.button('Load more').click();
  assert.equal(t.posts.at(-1).arg, 'browse\tdoom 3\tpage:2\tdemons,weapons');
  answer(t, true, '', {browse: {mods: [
    {id: 'page2mod', name: 'Page Two', tags: ['demons'], summary: 'More.', head_seq: 1, subscribers: 2}
  ], cursor: null, total: 30, page: 2, per_page: 24, total_pages: 2}});
  assert.equal(cls(t, 'mods-ws-mod').length, 2);
  assert.equal(t.host.button('Load more'), null);

  /* Explicit Sort selection sends 4th browse field. */
  const sortSel2 = t.host.all(c => c.id === 'modsWorkshopSort')[0];
  sortSel2.value = 'rated';
  sortSel2.dispatch('change');
  assert.equal(t.posts.at(-1).arg, 'browse\tdoom 3\t\tdemons,weapons\trated');
  answer(t, true, '', {browse: {mods: [
    {id: 'newmod01', name: 'Doors Pack', tags: ['custom-tag'], summary: 'Doors.', head_seq: 1, subscribers: 5}
  ], cursor: null, total: 1}});

  /* Clicking a result row tag pill filters by that tag; Clear filters resets query and tags. */
  cls(t, 'mods-ws-tag-link')[0].click();
  assert.equal(t.posts.at(-1).arg, 'browse\tdoom 3\t\tcustom-tag\trated');
  answer(t, true, '', {browse: {mods: [], cursor: null, total: 0}});
  assert.ok(t.host.textContent.includes('No mods match these filters'));
  t.host.button('Clear filters').click();
  assert.equal(t.posts.at(-1).arg, 'browse\t\t\t\trated');
  answer(t, true, '', {browse: {mods: [], cursor: null}});
  assert.deepEqual(t.ui.state().tags, []);
  assert.equal(t.ui.state().query, '');
});

console.log('mods_workshop_test: ' + passed + ' tests passed');
