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
  querySelectorAll() { return []; }
  all(pred) {
    const out = [];
    const walk = n => n.children.forEach(c => { if (pred(c)) out.push(c); walk(c); });
    walk(this);
    return out;
  }
  buttons() { return this.all(c => c.tagName === 'button'); }
  button(text) { return this.buttons().find(b => b.text === text) || null; }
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
  ['list', 'browse', 'linkStart', 'linkPoll', 'impact', 'unsubscribePreview', 'subscribe', 'unsubscribe', 'update', 'rollback',
   'ask', 'copy', 'edit', 'publish', 'keep'].forEach(v => assert.ok(backend.indexOf('"' + v + '"') >= 0, v));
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

test('Subscribed: one row per subscription with its sentence and choices', () => {
  const t = make();
  t.p.nodes.modsWorkshopBtn.click();
  assert.equal(t.p.nodes.modsWorkshopModal.style.display, 'flex');
  assert.equal(t.posts.length, 1, 'the list once (bind asked, opening asks again only when none is waiting)');
  answer(t, true, '', LIST);
  const rows = t.host.all(c => c.className.indexOf('mods-ws-row') >= 0);
  assert.equal(rows.length, 2);
  assert.ok(rows[0].textContent.indexOf('changes 1 object and removes 1 that your maps place') >= 0);
  assert.equal(rows[0].getAttribute('data-state'), 'affects');
  ['See the list', 'Update now', 'Roll back', 'Make my own copy', 'Unsubscribe'].forEach(b =>
    assert.ok(rows[0].buttons().some(n => n.text === b), b));
  assert.ok(!rows[0].button('Edit this mod here'), 'only the author edits it here');
  assert.ok(rows[1].button('Edit this mod here'));
  assert.ok(t.host.textContent.indexOf('renamed 1 object') >= 0, 'the notices show');
  assert.ok(t.host.textContent.indexOf('Hell Arena uses release 6 of Eternal Demons; release 7 is available.') >= 0);
  t.host.button('Republish').click();
  assert.equal(t.ui.state().status, ws.REPUBLISH_TEXT);
  /* Ask before updating */
  const box = rows[1].all(c => c.tagName === 'input')[0];
  assert.equal(box.checked, true);
  box.checked = false;
  box.dispatch('change');
  assert.equal(t.posts[t.posts.length - 1].arg, 'ask\tdemons07\t0');
  answer(t, true, '');
  /* the answer of a change asks for the list again */
  assert.equal(t.posts[t.posts.length - 1].arg, 'list');
});

test('a breaking release: the list of maps, then Update, Keep the open map on its release, or Roll back', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  t.host.all(c => c.className.indexOf('mods-ws-row') >= 0)[0].button('See the list').click();
  assert.equal(t.ui.state().page, 'impact');
  /* the list asked at open is still outstanding: the impact waits behind it */
  assert.equal(t.ui.state().queued, 1);
  answer(t, true, '', LIST);
  assert.equal(t.posts[t.posts.length - 1].arg, 'impact\twkshop01');
  answer(t, true, '', {id: 'wkshop01', name: 'Crates', release: 2, staged: 3,
                       maps: [{map: 'Warehouse', removed: true, objects: ['Barrel', 'Crate']}]});
  assert.ok(t.host.textContent.indexOf('Warehouse') >= 0 && t.host.textContent.indexOf('Barrel, Crate') >= 0);
  assert.ok(t.host.textContent.indexOf('shows a stand-in after Update') >= 0);
  assert.ok(t.host.button('Update') && t.host.button('Keep the open map on release 2') && t.host.button('Roll back'));
  t.host.button('Keep the open map on release 2').click();
  assert.deepEqual(t.posts[t.posts.length - 1], {cmd: 'modsAction', action: 'workshopMap', arg: 'keep\twkshop01'});
  answer(t, true, 'This map keeps the release it uses now, whatever you update.');
  assert.equal(t.ui.state().page, 'subscribed');
  assert.deepEqual(t.toasts[t.toasts.length - 1], ['This map keeps the release it uses now, whatever you update.', 'ok']);
});

test('Unsubscribe lists the maps that place the mod first', () => {
  const t = make();
  answer(t, true, '', LIST);
  t.ui.open('subscribed');
  answer(t, true, '', LIST);
  t.host.all(c => c.className.indexOf('mods-ws-row') >= 0)[0].button('Unsubscribe').click();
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
  answer(t, true, '', {browse: {mods: [{id: 'wkshop01', name: 'Crates', summary: 'Boxes.', head_seq: 3, subscribers: 2},
                                       {id: 'newmod01', name: 'Doors', summary: '', head_seq: 1, subscribers: 1},
                                       {id: 'BAD', name: 'x'}], cursor: 'abc'}});
  const rows = t.host.all(c => c.className.indexOf('mods-ws-mod') >= 0);
  assert.equal(rows.length, 2);
  assert.ok(rows[0].textContent.indexOf('Subscribed') >= 0 && !rows[0].button('Subscribe'));
  rows[1].button('Subscribe').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'subscribe\tnewmod01\tDoors');
  assert.equal(t.ui.state().busy, 'subscribe');
  /* a second change while one runs is turned away */
  t.ui.subscribe('other001', 'Other');
  assert.equal(t.toasts[t.toasts.length - 1][0], 'Another Workshop request is still running.');
  answer(t, true, 'Subscribed to Doors. It downloads in the background.');
  assert.equal(t.ui.state().busy, '');
  /* the search field asks with its words */
  const q = t.host.all(c => c.id === 'modsWorkshopQuery')[0];
  answer(t, true, '', LIST);
  /* More appends the next page rather than discarding the first */
  t.host.button('More').click();
  assert.equal(t.posts[t.posts.length - 1].arg, 'browse\t\tabc');
  answer(t, true, '', {browse: {mods: [{id: 'newmod01', name: 'Doors', summary: '', head_seq: 1, subscribers: 1},
                                       {id: 'page2mod', name: 'Lifts', summary: 'Up.', head_seq: 4, subscribers: 9}], cursor: ''}});
  const afterMore = t.host.all(c => c.className.indexOf('mods-ws-mod') >= 0);
  assert.equal(afterMore.length, 3, 'page 1 kept, page 2 appended and deduplicated');
  assert.ok(!t.host.button('More'), 'no cursor hides More');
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
  const t = make();
  answer(t, true, '', LIST);
  assert.equal(t.ui.ownedRelease('demons07'), 7);
  assert.equal(t.ui.ownedRelease('crates01'), 0);
  t.ui.publish({key: 'Crates', salt: 'crates01', name: 'Crates'});
  answer(t, true, '', LIST);
  assert.ok(t.host.button('Publish to the Workshop'));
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

console.log('mods_workshop_test: ' + passed + ' tests passed');
