/* The Mods tab's Workshop window (mods_workshop.js): its requests and the host's action table, the backend's list
   answer, Subscribed with each state's sentence and the player's choices, the breaking release's impact and its three
   choices, Unsubscribe's list of maps first, browse and subscribe, Link this PC and its poll, Publish to the Workshop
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
  linked: false, notices: ['Crates renamed 1 object this map places; it loads as the renamed object.'],
  subs: [
    {id: 'wkshop01', name: 'Crates', release: 2, staged: 3, previous: 1, size: 3 * 1024 * 1024, state: 'affects',
     sentence: 'Crates release 3 changes 1 object and removes 1 that your maps place. See the list.', ask: false,
     owned: false, breaking: true, paused: false, canUpdate: true, canRollBack: true},
    {id: 'demons07', name: 'Eternal Demons', release: 7, staged: 0, previous: 0, size: 60 * 1024 * 1024,
     state: 'current', sentence: 'Eternal Demons is up to date (release 7).', ask: true, owned: true, breaking: false,
     paused: false, canUpdate: false, canRollBack: false}
  ],
  published: [{map: 'Hell Arena', mod: 'Eternal Demons', uses: 6, latest: 7}, {map: 'Bad', mod: 'X', uses: 3, latest: 3}],
  owned: [{id: 'demons07', release: 7}]
};

test('requests carry a verb and its fields, on the action the backend runs them on', () => {
  assert.deepEqual(ws.request('list'), {cmd: 'modsAction', action: 'workshopRead', arg: 'list'});
  assert.deepEqual(ws.request('subscribe', ['wkshop01', 'Cra\ttes\n']), {cmd: 'modsAction', action: 'workshop', arg: 'subscribe\twkshop01\tCra tes '});
  assert.deepEqual(ws.request('keep', ['wkshop01']), {cmd: 'modsAction', action: 'workshopMap', arg: 'keep\twkshop01'});
  assert.equal(ws.request('format', []), null);
  /* the host's table and the slot's codes agree */
  assert.ok(/#define SH_MODS_ACT_WORKSHOP\s+30\b/.test(iface) && /#define SH_MODS_ACT_WORKSHOP_READ\s+31\b/.test(iface) &&
            /#define SH_MODS_ACT_WORKSHOP_MAP\s+32\b/.test(iface));
  ['workshop', 'workshopRead', 'workshopMap'].forEach(n => assert.ok(message.indexOf('L"' + n + '"') >= 0, n));
  assert.ok(/SH_MODS_ACT_WORKSHOP_READ;/.test(hostMods), 'a read is followed by no fresh list');
  assert.ok(/action == SH_MODS_ACT_WORKSHOP \|\|/.test(iface) && /action == SH_MODS_ACT_WORKSHOP_READ;/.test(iface),
            'the worker runs the network verbs; keep runs on the main thread');
  /* every verb the page sends is one the backend handles */
  ['list', 'browse', 'detail', 'linkStart', 'linkPoll', 'impact', 'unsubscribePreview', 'subscribe', 'unsubscribe', 'update', 'rollback',
   'ask', 'copy', 'edit', 'publish', 'keep'].forEach(v => assert.ok(backend.indexOf('"' + v + '"') >= 0, v));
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
  assert.equal(l.published.length, 1, 'a map already on the latest release is not listed');
  assert.equal(ws.publishedText(l.published[0]), 'Hell Arena uses release 6 of Eternal Demons; release 7 is available.');
  assert.equal(l.owned.demons07, 7);
  assert.equal(ws.releaseText(l.subs[1]), 'Release 7, 60 MB');
  assert.deepEqual(ws.normList(null), {linked: false, notices: [], subs: [], published: [], owned: {}});
});

test('Subscribed: calm hairline rows with inline updates and per-row More (...) popup menu', () => {
  const t = make();
  t.p.nodes.modsWorkshopBtn.click();
  assert.equal(t.p.nodes.modsWorkshopModal.style.display, 'flex');
  assert.equal(t.posts.length, 1, 'the list once (bind asked, opening asks again only when none is waiting)');
  answer(t, true, '', LIST);
  const rows = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0);
  assert.equal(rows.length, 2);
  assert.ok(rows[0].textContent.indexOf('changes 1 object and removes 1 that your maps place') >= 0);
  assert.equal(rows[0].getAttribute('data-state'), 'affects');
  /* current row suppresses redundant up-to-date sentence and shows quiet Yours / Manual updates metadata */
  assert.ok(rows[1].textContent.indexOf('is up to date') < 0, 'redundant up-to-date sentence suppressed');
  assert.ok(rows[1].textContent.indexOf('Yours') >= 0 && rows[1].textContent.indexOf('Manual updates') >= 0);
  /* inline buttons are icon buttons: Review changes (eye), primary blue Update (download), and More (...) */
  const revBtn = rows[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className));
  const updBtn = rows[0].buttons().find(b => /\bmods-ws-update-btn\b/.test(b.className));
  assert.ok(revBtn && updBtn);
  assert.match(revBtn.className, /\bicon\b.*\bicon-button\b/);
  assert.match(updBtn.className, /\bprimary\b/);
  assert.match(updBtn.title, /Update to v3/);
  assert.ok(!rows[1].buttons().some(b => /\bmods-ws-review-btn\b|\bmods-ws-update-btn\b/.test(b.className)));
  /* Check for updates icon button sits in tab row and sends workshopRead sync */
  const syncBtn = t.host.buttons().find(b => /\bmods-ws-sync-btn\b/.test(b.className));
  assert.ok(syncBtn && syncBtn.title === 'Check for updates');
  /* secondary actions live inside the per-row More menu */
  const menu0 = rows[0].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-menu ') >= 0)[0];
  const menu1 = rows[1].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-menu ') >= 0)[0];
  assert.equal(menu0.hidden, true);
  assert.equal(menu1.hidden, true);
  ['Ask before updating', 'Roll back', 'Make my own copy', 'Unsubscribe...'].forEach(b =>
    assert.ok(menu0.button(b), b));
  assert.ok(!menu0.button('Edit this mod here'), 'only the author edits it here');
  assert.ok(menu1.button('Edit this mod here'));
  assert.ok(t.host.textContent.indexOf('renamed 1 object') >= 0, 'the notices show');
  assert.ok(t.host.textContent.indexOf('Hell Arena uses release 6 of Eternal Demons; release 7 is available.') >= 0);
  const repBtn = t.host.buttons().find(b => /\bmods-ws-republish-btn\b/.test(b.className));
  assert.ok(repBtn && /\bicon\b.*\bicon-button\b/.test(repBtn.className), 'Republish is an icon button');
  repBtn.click();
  assert.equal(t.ui.state().status, ws.REPUBLISH_TEXT);
  /* Open More menu on row 1 and toggle Ask before updating */
  const moreBtn1 = rows[1].all(c => (' ' + c.className + ' ').indexOf(' mods-ws-more-btn ') >= 0)[0];
  moreBtn1.click();
  assert.equal(t.ui.state().openMenuId, 'demons07');
  assert.equal(menu1.hidden, false);
  const askItem = menu1.button('Ask before updating');
  assert.equal(askItem.getAttribute('role'), 'menuitemcheckbox');
  assert.equal(askItem.getAttribute('aria-checked'), 'true');
  askItem.click();
  assert.equal(t.ui.state().openMenuId, '');
  assert.equal(t.posts[t.posts.length - 1].arg, 'ask\tdemons07\t0');
  answer(t, true, '');
  /* the answer of a change asks for the list again */
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
});

test('a breaking release: the list of maps, then Update, Keep the open map on its release, or Roll back', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).click();
  assert.equal(t.ui.state().page, 'impact');
  /* the list asked at open is still outstanding: the impact waits behind it */
  assert.equal(t.ui.state().queued, 1);
  answer(t, true, '', LIST);
  assert.equal(t.posts[t.posts.length - 1].arg, 'impact\twkshop01');
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', release: 2, staged: 3,
                       maps: [{map: 'Warehouse', removed: true, objects: ['Barrel', 'Crate']}]});
  const card = t.host.all(c => /\bmods-ws-impact\b/.test(c.className))[0];
  assert.ok(card.textContent.indexOf('Warehouse') >= 0);
  assert.deepEqual(card.all(c => /\bmods-ws-chip\b/.test(c.className)).map(c => c.textContent), ['Barrel', 'Crate'], 'one chip per object');
  assert.ok(card.all(c => /\bst-pill\b/.test(c.className)).some(c => c.label() === 'Shows a stand-in'), 'a removed object is said on the map');
  /* the page's choices sit in the pinned foot, never in the scrolling body */
  const foot = t.host.all(c => /\bst-modal-foot-actions\b/.test(c.className))[0];
  assert.deepEqual(foot.buttons().map(b => b.label()), ['Update', 'Keep the open map on release 2', 'Roll back'],
                   'the release\'s choices; Back is the head\'s');
  assert.equal(t.host.all(c => /\bst-modal-body\b/.test(c.className))[0].button('Update'), null);
  assert.ok(t.host.button('Update') && t.host.button('Keep the open map on release 2') && t.host.button('Roll back'));
  t.host.button('Keep the open map on release 2').click();
  assert.deepEqual(t.posts[t.posts.length - 1], {cmd: 'modsAction', action: 'workshopMap', arg: 'keep\twkshop01'});
  answer(t, true, 'This map keeps the release it uses now, whatever you update.');
  assert.equal(t.ui.state().page, 'subscribed');
  /* while modal is open, feedback shows in footer status without firing a duplicate toast */
  assert.equal(t.ui.state().status, 'This map keeps the release it uses now, whatever you update.');
  assert.equal(t.toasts.length, 0, 'no duplicate toast while modal is open');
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
  answer(t, true, '', {browse: {mods: [{id: 'wkshop01', name: 'Crates', summary: 'Boxes.', head_seq: 3, subscribers: 2, cover: '/media/wkshop01/cover.jpg'},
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
  const subbedBtn = rows[0].button('Subscribed');
  assert.ok(subbedBtn && subbedBtn.disabled && !/\bprimary\b/.test(subbedBtn.className), 'Subscribed is calm secondary disabled button with check icon');
  /* Browse Subscribe uses primary blue + Subscribe button */
  assert.match(rows[1].button('Subscribe').className, /\bprimary\b/, 'Browse Subscribe is primary blue');
  rows[1].button('Subscribe').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'subscribe\tnewmod01\tDoors');
  assert.equal(t.ui.state().busy, 'subscribe');
  /* Enter in search while busy does not clobber st.browse */
  const qBusy = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  qBusy.value = 'ignored';
  qBusy.dispatch('keydown', {key: 'Enter'});
  assert.equal(t.ui.state().browse.mods.length, 2, 'busy Enter preserves existing browse list');
  /* a second change while one runs is turned away (footer status while open, toast while closed) */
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
  assert.ok(t.host.textContent.indexOf('This PC is linked') >= 0);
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
  t.host.all(c => c.id === 'modsWorkshopLabel')[0].value = 'Spring';
  t.host.all(c => c.id === 'modsWorkshopNotes')[0].value = 'New crates';
  t.host.button('Publish to the Workshop').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'publish\tCrates\tSpring\tNew crates');
  answer(t, true, 'Published release 1 to the Workshop.', {release: 1, id: 'crates01'});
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

/* ---- the window's frame: head, tabs, the pinned foot */
function cls(t, name) { return t.host.all(c => (' ' + c.className + ' ').indexOf(' ' + name + ' ') >= 0); }
test('the window: calm header with no persistent link pill, three tabs, and a pinned foot', () => {
  const t = make();
  t.ui.open('subscribed');
  /* no persistent Not linked pill in header */
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Workshop');
  assert.equal(cls(t, 'st-modal-titlerow')[0].all(c => /\bst-pill\b/.test(c.className)).length, 0);
  answer(t, true, '', LIST);
  assert.equal(cls(t, 'st-modal-titlerow')[0].all(c => /\bst-pill\b/.test(c.className)).length, 0, 'no Not linked pill in title');
  assert.equal(cls(t, 'st-modal-sub')[0].textContent, 'Mods you subscribe to update by themselves; you choose when a release changes your maps.');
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
  /* the foot and its status line on every page; a request in flight says so */
  ['subscribed', 'browse', 'account'].forEach(p => {
    t.ui.open(p);
    assert.equal(cls(t, 'st-modal-foot').length, 1, p);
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
test('Subscribed: update-ready blue dot, primary Update icon button, centered empty states', () => {
  const states = ['affects', 'ready', 'downloading', 'paused', 'newer', 'unpublished', 'removed', 'shadowed', 'waiting', 'current'];
  const list = Object.assign({}, LIST, {subs: states.map((st, i) => Object.assign({}, LIST.subs[1], {
    id: 'mod' + String(i).padStart(5, '0'), name: 'Mod ' + i, state: st, staged: st === 'ready' || st === 'affects' ? 8 : 0,
    owned: st === 'current', breaking: st === 'affects',
    canUpdate: st === 'ready' || st === 'affects', canRollBack: false}))});
  const t = make();
  t.ui.open('subscribed');
  answer(t, true, '', list);
  const rows = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0);
  const pillsOf = r => r.all(c => /\bst-pill\b/.test(c.className)).map(p => [p.label(), (p.className.match(/\b(ok|warn|danger|accent)\b/) || [''])[0]]);
  assert.deepEqual(rows.map(pillsOf), [
    [['Breaking update', 'danger']], [], [['Downloading', 'accent']], [['Paused', '']],
    [['Needs a newer Snapmap+', 'warn']], [['Not on the Workshop', 'warn']], [['Removed', 'warn']],
    [['Your copy is used', '']], [['Waiting', '']], []]);
  /* ready row shows ONLY a blue dot with tooltip on dot and title (no text pill) */
  const udot = rows[1].all(c => /\bmods-ws-update-dot\b/.test(c.className))[0];
  assert.ok(udot && udot.title === 'Update ready (v8)');
  assert.ok(rows[1].all(c => /\bmods-ws-name\b/.test(c.className))[0].title.indexOf('Update ready (v8)') >= 0);
  /* Update button is primary blue icon button; Review changes is icon button */
  assert.match(rows[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).className, /\bicon\b/);
  assert.match(rows[0].buttons().find(b => /\bmods-ws-update-btn\b/.test(b.className)).className, /\bprimary\b/);
  assert.match(rows[1].buttons().find(b => /\bmods-ws-update-btn\b/.test(b.className)).className, /\bprimary\b/);
  /* current row shows quiet Yours text, not a pill */
  assert.ok(rows[9].textContent.indexOf('Yours') >= 0);
  /* Unsubscribe... and Ask before updating live inside the row's More menu */
  const un = rows[1].button('Unsubscribe...');
  assert.match(un.className, /\bdanger\b/);
  const ask = rows[1].button('Ask before updating');
  assert.equal(ask.getAttribute('role'), 'menuitemcheckbox');
  assert.equal(ask.getAttribute('aria-checked'), 'true');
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
  assert.ok(panel.textContent.indexOf('Confirm this code on the Workshop page your browser opened') >= 0);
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
  assert.ok(cls(t, 'mods-ws-code-panel')[0].textContent.indexOf('Enter this code at https://www.snapmapplus.com/link') >= 0);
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
  /* linked: banner, no Link button, subtle dot on This PC tab, no header pill */
  const linked = make();
  answer(linked, true, '', Object.assign({}, LIST, {linked: true}));
  linked.ui.open('account');
  assert.ok(!linked.host.button('Link this PC'));
  assert.equal(cls(linked, 'st-modal-titlerow')[0].all(c => /\bst-pill\b/.test(c.className)).length, 0);
  assert.equal(cls(linked, 'mods-ws-tab-dot').length, 1, 'subtle linked dot on This PC tab');
  assert.deepEqual(linked.ui.linkState(), {known: true, linked: true, linking: false});
  /* closing the window ends the link: the code is not shown, or reported, again */
  bare.ui.close();
  assert.equal(bare.ui.linkState().linking, false);
});
test('Publish: flat fields, unlinked disables Publish, screenshots strip, and draft survives refresh', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Publish to the Workshop');
  assert.ok(!cls(t, 'st-modal-tabs').length, 'a sub-page has no tabs');
  const labels = t.host.all(c => c.tagName === 'label');
  assert.ok(labels.some(l => l.attrs.for === 'modsWorkshopLabel' && l.textContent.indexOf('Release name') >= 0));
  assert.ok(labels.some(l => l.attrs.for === 'modsWorkshopNotes' && l.textContent.indexOf('What changed') >= 0));
  const foot = cls(t, 'st-modal-foot-actions')[0];
  assert.deepEqual(foot.buttons().map(b => b.label()), ['Cancel', 'Publish to the Workshop']);
  /* this PC is not linked: banner shows AND Publish button is disabled */
  const unlinked = cls(t, 'mods-ws-unlinked')[0];
  assert.ok(unlinked.textContent.indexOf('This PC is not linked to your Workshop account yet.') >= 0);
  assert.equal(foot.button('Publish to the Workshop').disabled, true, 'Publish disabled while unlinked');
  const label = t.host.all(c => c.id === 'modsWorkshopLabel')[0];
  label.value = 'Spring';
  label.dispatch('input');
  answer(t, true, '', LIST);
  assert.equal(t.host.all(c => c.id === 'modsWorkshopLabel')[0].value, 'Spring', 'a quiet list answer keeps the draft');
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
  assert.match(cls(ln, 'st-modal-foot')[0].className, /\bquiet\b/);
  /* an update says the release it follows */
  t.ui.publish({key: 'Demons', salt: 'demons07', name: 'Eternal Demons'});
  assert.equal(t.host.all(c => c.id === 'modsWorkshopTitle')[0].textContent, 'Publish update');
  assert.ok(cls(t, 'st-modal-sub')[0].textContent.indexOf('release 7') >= 0);
  assert.equal(t.host.all(c => c.id === 'modsWorkshopLabel')[0].value, '', 'a new publish starts with empty fields');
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
  t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-row ') >= 0)[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).click();
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', release: 2, staged: 3, maps: []});
  cls(t, 'st-subhead')[0].button('Back').click();
  assert.equal(t.ui.state().page, 'subscribed');
});

test('Workshop Mod Detail: clicking browse row opens screenshot gallery with filmstrip, nav, and Subscribe', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('browse');
  answer(t, true, '', LIST);
  answer(t, true, '', {browse: {mods: [{id: 'newmod01', name: 'Doors Pack', summary: 'Custom doors.', head_seq: 4, subscribers: 42,
                                        cover: '/media/newmod01/1.png'}], cursor: ''}});
  const row = t.host.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-mod ') >= 0)[0];
  row.all(c => (' ' + c.className + ' ').indexOf(' mods-ws-thumb-btn ') >= 0)[0].click();
  assert.equal(t.ui.state().page, 'detail');
  assert.equal(t.posts[t.posts.length - 1].arg, 'detail\tnewmod01');
  answer(t, true, '', {store: 'http://127.0.0.1:8787', detail: {id: 'newmod01', name: 'Doors Pack', author: {handle: 'jo_handle', display: 'Jo', avatar: ''}, summary: 'Three blast doors.', head_seq: 4, subscribers: 42,
                                cover: '/media/newmod01/1.png',
                                media: [{key: 'a', url: '/media/newmod01/1.png', position: 0},
                                        {key: 'b', url: '/media/newmod01/2.png', position: 1},
                                        {key: 'c', url: '/media/newmod01/3.png', position: 2}]}});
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
  cls(t, 'st-subhead')[0].button('Back').click();
  assert.equal(t.ui.state().page, 'browse');
});

test('Publish screenshots strip: pick, promote to cover, remove, max 8 limit, and publish fields', () => {
  const LINKED = Object.assign({}, LIST, {linked: true});
  const t = make();
  answer(t, true, '', LINKED);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  t.host.button('+ Add').click();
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
  /* Publish sends trailing image paths in Cover-first order */
  t.host.all(c => c.id === 'modsWorkshopLabel')[0].value = 'v1';
  t.host.all(c => c.id === 'modsWorkshopNotes')[0].value = 'Init';
  t.host.button('Publish to the Workshop').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'publish\tCrates\tv1\tInit\tC:\\shots\\b.png\tC:\\shots\\a.png');
  answer(t, true, 'Published release 1.', {release: 1, id: 'crates01', imagesUploaded: 2});
  assert.equal(t.ui.state().pubImages.length, 0, 'images cleared on publish success');
  /* max 8 hides + Add; removing brings it back */
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LINKED);
  const eight = [];
  for (let i = 0; i < 8; i++) eight.push({path: 'C:\\s\\' + i + '.png', name: i + '.png', bytes: 100, dataUrl: 'data:image/jpeg;base64,X'});
  t.ui.onImagesPicked({ok: true, images: eight, skipped: 0});
  assert.equal(t.host.button('+ Add'), null, '8 images hides + Add');
  cls(t, 'mods-ws-shot-del')[0].click();
  assert.equal(t.ui.state().pubImages.length, 7);
  assert.ok(t.host.button('+ Add'), 'removing an image restores + Add');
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
    subs: [Object.assign({}, LIST.subs[0], {state: 'downloading'})]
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

test('#100 #3: Subscribed, Browse, and Impact clear Reading... on failure and offer Retry', () => {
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
  /* Impact failure */
  t.host.buttons().find(b => b.getAttribute('data-page') === 'subscribed').click();
  t.host.all(c => /\bmods-ws-row\b/.test(c.className))[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).click();
  answer(t, false, 'Could not scan maps.');
  assert.equal(t.ui.state().impactFailed, true);
  assert.ok(t.host.textContent.indexOf('Could not read your maps') >= 0);
  t.host.button('Retry').click();
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', release: 2, staged: 3, maps: []});
  assert.equal(t.ui.state().impactFailed, false);
});

test('#100 #9: stale impact response for mod A does not render under mod B', () => {
  const twoBreaking = Object.assign({}, LIST, {
    subs: [
      LIST.subs[0],
      Object.assign({}, LIST.subs[0], {id: 'wkshop02', name: 'Barrels'})
    ]
  });
  const t = make();
  answer(t, true, '', twoBreaking);
  t.ui.open('subscribed');
  answer(t, true, '', twoBreaking);
  t.host.all(c => /\bmods-ws-row\b/.test(c.className))[0].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).click();
  /* Back and open mod B before mod A impact returns */
  cls(t, 'st-subhead')[0].button('Back').click();
  t.host.all(c => /\bmods-ws-row\b/.test(c.className))[1].buttons().find(b => /\bmods-ws-review-btn\b/.test(b.className)).click();
  /* First response is mod A (stale) */
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', release: 2, staged: 3, maps: [{map: 'WrongMap', removed: false, objects: ['X']}]});
  assert.equal(t.ui.state().impact, null, 'stale mod A impact ignored');
  /* Second response is mod B (matching) */
  answer(t, true, '', {id: 'wkshop02', name: 'Barrels', release: 2, staged: 3, maps: [{map: 'RightMap', removed: false, objects: ['Y']}]});
  assert.equal(t.ui.state().impact.id, 'wkshop02');
  assert.ok(t.host.textContent.indexOf('RightMap') >= 0);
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
  const waitingSub = {id: 'waw2016p', name: 'WaW Weapons', release: 0, staged: 0, previous: 0, size: 0, state: 'waiting',
    sentence: 'WaW Weapons downloads the next time Snapmap+ reaches the Workshop.', ask: false, owned: false,
    breaking: false, paused: false, canUpdate: false, canRollBack: false};
  answer(t, true, '', Object.assign({}, LIST, {subs: [waitingSub]}));
  assert.ok(t.timers[timersBefore].fn !== null, 'sync poll continues while newly subscribed mod is waiting');
  /* sync poll tick requests list -> transitions to downloading (hands off to 2000 ms dlTimer) */
  t.timers[timersBefore].fn();
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
  const dlSub = Object.assign({}, waitingSub, {state: 'downloading', sentence: 'Getting WaW Weapons release 1: 42 of 327 MB.'});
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

console.log('mods_workshop_test: ' + passed + ' tests passed');
