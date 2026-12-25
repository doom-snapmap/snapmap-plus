/* Exercise both production mounts with a small DOM and a controllable host message queue. */
'use strict';
const fs = require('fs');
const path = require('path');

const HTML = path.join(__dirname, '..', 'src', 'ui', 'webview', 'mockup.html');
const src = fs.readFileSync(HTML, 'utf8').replace(/\r\n/g, '\n');

const vm = require('vm');
const assert = require('node:assert/strict');
const sent = [], timers = new Map();
let clock = 0;
const fields = new Map(), notices = [];
const doc = {activeElement:null, getElementById(id) {
  if (!fields.has(id)) fields.set(id, element());
  return fields.get(id);
}};
function element() {
  const el = {
    value:'', style:{setProperty(k,v){ this[k] = v; }}, dataset:{}, attrs:{}, events:{}, classList:{add(){}, remove(){}, toggle(){}, contains(){return false;}},
    querySelectorAll:() => [], querySelector:() => null, contains:() => false, closest:() => null,
    setAttribute(k,v){ this.attrs[k] = v; }, removeAttribute(k){ delete this.attrs[k]; },
    addEventListener(k,f){ this.events[k] = f.bind(this); }, focus(){ doc.activeElement = this; }, scrollIntoView(){}
  };
  return el;
}
function host() {
  const nodes = {}, root = element();
  root.querySelector = selector => {
    const name = selector.match(/^\[data-ab="(.+)"\]$/)[1];
    if (!nodes[name]) nodes[name] = element();
    return nodes[name];
  };
  const tree = root.querySelector('[data-ab="tree"]');
  tree.querySelector = selector => selector === '.kb' ? null : element();
  const srcMenu = root.querySelector('[data-ab="srcMenu"]');
  srcMenu.hidden = true;
  const buttons = ['all','snapmap','campaign'].map(src => {
    const b = element(); b.dataset.src = src; b.closest = s => s === '[data-src]' ? b : null; return b;
  });
  srcMenu.querySelectorAll = () => buttons;
  return root;
}
const sandbox = vm.createContext({
  window:{addEventListener(){}}, document:doc, EMPTY_ASSETS:'Pick an asset',
  EDITOR_NOT_ANSWERED:'The editor did not answer. Open a map in the SnapMap editor and try again.',
  primaryEid:1, loadedEid:1,
  loaded:{classname:'idProp_Physics'}, inheritItems:null, classItems:[], inheritsRequested:true, inheritCombo:null,
  dialogs:{open(el){el.open = true;}, close(el){el.open = false;}, isOpen(el){return !!el.open;}},
  queueSplitConstrain(){}, entityIdString:() => '', acClose(){}, syncModsInterest(){},
  declLanguage:{naturalize:s => s}, scriptNoteRefresh(){}, refreshDecl(){}, refreshEntityProps(){}, requestDesc(){},
  iconSvg:name => '<svg><use href="#icon-' + name + '"></use></svg>',
  toast:s => notices.push(s), post:m => sent.push(m), clearInterval(){},
  configSet:(key, value) => sent.push({cmd:'configSet', key, valueJson:JSON.stringify(value)}),
  setTimeout(fn){ timers.set(++clock, fn); return clock; }, clearTimeout(id){ timers.delete(id); }
});
const WORKBENCH = path.join(path.dirname(HTML), 'assets_workbench.js');
const BROWSER = path.join(path.dirname(HTML), 'assets_browser.js');
const ENT_JS = fs.readFileSync(path.join(path.dirname(HTML), 'entities_editor.js'), 'utf8').replace(/\r\n/g, '\n');
vm.runInContext(fs.readFileSync(WORKBENCH, 'utf8'), sandbox);
vm.runInContext(fs.readFileSync(BROWSER, 'utf8'), sandbox);
function include(from, until, fromSrc) {
  const text = fromSrc || src;
  const a = text.indexOf(from), b = text.indexOf(until, a);
  assert(a >= 0 && b > a);
  vm.runInContext(text.slice(a,b), sandbox);
}
include('  function emptyStateHtml(', '  function hideEditor(');
include('  function showState(', '  function requestDesc(', ENT_JS);
include('  function curState(', '  function doRevert(', ENT_JS);
include('  function onMessage(d)', '  // ---- end onMessage ----');
const drain = () => sent.splice(0);
function listKinds() { return drain().filter(m => m.cmd === 'listAssets').map(m => m.assetKind); }
const receive = (kind, names, campaignNames) => sandbox.onAssetList({assetKind:kind, names, campaignNames});
function clickRow(m, row, action) {
  const target = {closest:s => s === '[data-row]' ? {dataset:{row:row.index}} : s === action ? {} : null};
  m.el('tree').events.click({target});
}
function activate(m, kind, type, path) {
  const r = m.rows.find(r => r.kind === kind && r.type === type && (path === undefined || r.path === path));
  assert(r, 'expected visible ' + [kind, type, path].join(' '));
  clickRow(m, r);
}
function key(m, k) {
  m.el('tree').focus();
  m.el('tree').events.keydown({key:k, target:m.el('tree'), preventDefault(){}, stopPropagation(){}});
}
function source(m, src) {
  const menu = m.el('srcMenu');
  menu.events.click({target:menu.querySelectorAll().find(b => b.dataset.src === src)});
}
function xplat(m, on) {
  if (!!m.xplat === !!on) return;
  const menu = m.el('srcMenu');
  const xp = m.el('xplat');
  xp.closest = s => s === '[data-ab="xplat"]' ? xp : null;
  menu.events.click({target: xp});
}
function matches(m, on) { m.el('matches').checked = on; m.el('matches').events.change(); }
function categories(m) { return Array.from(m.rows.filter(r => r.kind === 'category'), r => r.type); }
function groupRow(m) { return m.rows.find(r => r.kind === 'group'); }
function setGroup(m, open) { const g = groupRow(m); assert(g, 'Gameplay & Logic folder is listed'); if (!!g.expanded !== open) clickRow(m, g); }
function search(m, value) { m.el('q').value = value; m.el('q').events.input(); }
function cursor(m) { return m.rows.find(r => r.key === m.cursor); }
function tick() { for (const fn of timers.values()) fn(); timers.clear(); }
let failures = 0;
function check(condition, message) {
  if (condition) return;
  failures++;
  console.error('FAIL: ' + message);
}

assert(src.includes('configGet(AB_PINS_KEY)'));
assert(src.includes('d.key === AB_PINS_KEY'));
assert.equal(sandbox.AB_PINS_KEY, 'assets.pins');
const previewSource = fs.readFileSync(path.join(path.dirname(HTML), 'preview_standin.js'), 'utf8');
const previewStorage = new Map();
function previewHost() {
  const host = vm.createContext({
    window:{chrome:{webview:{}}},
    localStorage:{getItem:key => previewStorage.get(key), setItem:(key, value) => previewStorage.set(key, value)},
    onMessage:d => { if (d.kind === 'configValue') sandbox.abPinsLoad(d.valueJson); }
  });
  vm.runInContext(previewSource.slice(0, previewSource.indexOf('var PREVIEW_RAWMAP_DEFAULT')), host);
  return host;
}
const preview = previewHost();
preview.previewConfigHandle({cmd:'configGet',key:'assets.pins'});
assert(sandbox.abPinsReady && sandbox.abNames.pinned.length === 0);
sandbox.abPinsLoad(JSON.stringify([
  {type: 'material', name: 'Materials/One'},
  {type: 'sound', name: 'materials/one'},
  {type: 'sound', name: 'Play_Two'},
  {type: 7, name: 'bad'}, {type: '', name:'bad'},
  null
]));
let pins = {pins:sandbox.abPins, names:sandbox.abNames.pinned, index:sandbox.abPinIx};
check(pins.pins.length === 2, 'loaded pins were not deduplicated case-insensitively');
check(pins.names.length === 2, 'pinned pseudo-type did not mirror the clean list');
check(pins.index['materials/one'] === 'material', 'the first pin did not keep its asset type');
check(pins.index['play_two'] === 'sound', 'cross-type pin identity was lost');

sandbox.abPinsLoad('{broken');
pins = {pins:sandbox.abPins, names:sandbox.abNames.pinned};
check(pins.pins.length === 0 && pins.names.length === 0, 'malformed pin JSON did not degrade to empty');

const flat = sandbox.abBuildFlat(['z/path', 'a/path']);
check(flat.n === 2 && flat.dirKeys.length === 0, 'Pinned was not built as a flat list');
check(flat.files[0].name === 'a/path' && flat.files[0].path === 'a/path',
  'Pinned rows did not retain and sort their full names');

sandbox.abSndBank = {'play_one':'doom_snapmaps'};
const tree = sandbox.abBuildTree(['Play_One', 'folder/raw'], sandbox.abBankPlace);
check(tree.n === 2, 'sound tree count was wrong');
check(tree.dirs.doom_snapmaps.files[0].path === 'Play_One',
  'soundbank placement leaked into the real asset name');
check(tree.dirs['(no bank)'].dirs.folder.files[0].path === 'folder/raw',
  'unmapped path-form sound was not filed under the no-bank group');

check(sandbox.abRenderTargetOk('idProp_Physics'), 'prop was not accepted as a render target');
check(sandbox.abRenderTargetOk('idVolume_Trigger_Editable'), 'trigger volume was not accepted');
check(sandbox.abRenderTargetOk('idMover_Platform'), 'mover was not accepted');
check(!sandbox.abRenderTargetOk('idSnapMapAction_Mover_Start'), 'logic action matched the mover rule');
check(!sandbox.abRenderTargetOk('idSnapMapGameEntity_Speaker'), 'speaker was accepted as geometry');
check(sandbox.abNoApplyEver('idSnapMapGameEntity_ComboStart_Coop'), 'player spawn was not globally denied');

check(sandbox.abModelTargetOk('idInteractable_LootCrate'), 'normal interactable could not wear a model');
check(!sandbox.abModelTargetOk('idInteractable_WorldCache'), 'world cache model exception was ignored');
check(sandbox.abModelTargetOk('idInteractable_WorldCache_Child'), 'model exception was not exact-match');
check(sandbox.abIsSpeaker('idSpeaker_Local'), 'speaker subclass was not recognized');
check(sandbox.abIsLight('idSnapMapGameEntity_Light_Point'), 'light subclass was not recognized');
check(sandbox.abIsEmitter('idParticleEmitter_Local'), 'particle emitter was not recognized');
check(sandbox.abIsFxEntity('idLaserHazard'), 'laser FX entity was not recognized');
check(!sandbox.abIsFxEntity('idProp_LaserDecoration'), 'unrelated laser prop was recognized as FX');

check(sandbox.abApplyDenied('m', 'idProp_Physics') === null, 'model was denied on a prop');
check(sandbox.abApplyDenied('cm', 'idProp_Physics') === null, 'material was denied on a prop');
check(sandbox.abApplyDenied('s', 'idSnapMapGameEntity_Speaker') === null, 'sound was denied on a speaker');
check(sandbox.abApplyDenied('s', 'idProp_Physics') !== null, 'sound was accepted on a prop');
check(sandbox.abApplyDenied('li', 'idLight') === null, 'light material was denied on a light');
check(sandbox.abApplyDenied('p', 'idParticleEmitter') === null, 'particle was denied on an emitter');
check(sandbox.abApplyDenied('f', 'idDynamicStampEntity') === null, 'FX was denied on an FX entity');
check(sandbox.abApplyDenied('unknown', 'idSnapMapGameEntity_ComboStart') !== null,
  'global player-spawn denial was bypassed by an unknown carrier');

const tab = sandbox.abMount(host(), 'tab'), modal = sandbox.abMount(host(), 'modal');
sandbox.abTabMount = tab; sandbox.abModalMount = modal;
const all = ['pinned','material','model','module','sound','fx','particle','bmodel','clipmodel','image','decal',
  'light','swf','animation','env','skin','ribbon','flare','ebolt','icon','font','video'];
const gameplay = ['snapDef','entityDef','weapon','projectile','perk','ammo','upgrade','damage','explosion',
  'statusEffect','throwable','inventory','lootDrop','encounter','callout','screenShake','rumble','table','impact',
  'breakable','sync','gore','ai','skeleton'];
assert.deepEqual(Array.from(sandbox.AB_TYPES.filter(t => t.group === 'gameplay'), t => t.id), gameplay);
assert.deepEqual(Array.from(sandbox.AB_TYPES.filter(t => !t.group), t => t.id), all.slice(1));
/* Existing backend ids are kept; new catalogs take SH_ASSET_ENV (20) .. SH_ASSET_SKELETON (46). */
assert.deepEqual(Object.fromEntries(Array.from(sandbox.AB_TYPES, t => [t.id, t.kind])), {
  material:0, model:2, module:9, sound:3, fx:4, particle:5, bmodel:10, clipmodel:11, image:1, decal:6, light:16,
  swf:15, animation:19, env:20, skin:21, ribbon:22, flare:23, ebolt:24, icon:25, font:26, video:27, snapDef:7,
  entityDef:8, weapon:18, projectile:17, perk:14, ammo:28, upgrade:29, damage:30, explosion:31, statusEffect:32,
  throwable:33, inventory:34, lootDrop:35, encounter:36, callout:37, screenShake:38, rumble:39, table:40,
  impact:41, breakable:42, sync:43, gore:44, ai:45, skeleton:46});
for (const m of [tab, modal]) {
  assert(m.host.innerHTML.includes('class="pane-splitter"'));
  if (m.mode === 'tab') {
    /* Timelines' grammar: explorer | toolbar + stage + transport | drawer splitter | inspector + sticky footer. */
    const html = m.host.innerHTML;
    assert(html.includes('data-split-shared="app"'));
    assert(!html.includes('assets.tab_split'));
    assert(html.includes('class="panel right-pane ab-workbench"') && !html.includes('right-pane ab-insp"'));
    const order = ['class="panel-body placeholder" data-ab="wbEmpty"', 'class="panel-body ab-wb-body" data-ab="wbBody" hidden',
      'class="tl-toolbar ab-toolbar"', 'data-ab="tools"', 'class="spacer"', 'data-ab="inspBtn" aria-pressed="true"',
      'class="tl-stage"', 'class="ab-stage-col"', 'class="ab-stage-canvas"', 'class="ab-transport" data-ab="transport" hidden',
      'class="tl-insp-splitter"', '<aside class="tl-inspector ab-inspector"', 'class="ab-insp-scroll" data-ab="insp"',
      'class="tl-insp-foot" data-ab="foot"'];
    let at = -1;
    for (const part of order) { const next = html.indexOf(part); assert(next > at, 'workbench order: ' + part); at = next; }
    assert(html.includes('Select an asset'), 'workbench empty state invites a selection');
    assert.equal(m.el('wbEmpty').hidden, false, 'empty state shows before any selection');
    assert.equal(m.el('wbBody').hidden, true, 'toolbar and stage stay hidden before any selection');
    assert(/aria-valuemin="220" aria-valuemax="640" aria-valuenow="300"/.test(html));
    assert(m.wb && typeof m.wb.show === 'function');
  } else {
    /* The modal stays the fast two-pane picker: no stage, no drawer. */
    assert(m.host.innerHTML.includes('assets.modal_split'));
    assert(m.host.innerHTML.includes('class="panel right-pane ab-insp"'));
    assert(!/ab-workbench|tl-insp-splitter|tl-inspector|tl-toolbar/.test(m.host.innerHTML));
    assert(!m.wb);
  }
  const tree = m.el('tree');
  tree.events.pointerdown();
  assert.equal(tree.attrs['data-pointer'], '');
  key(m,'ArrowDown');
  assert.equal(tree.attrs['data-pointer'], undefined);
  tree.events.pointerdown();
  tree.events.blur();
  assert.equal(tree.attrs['data-pointer'], undefined);
  assert.equal(m.rows.length, all.length + 1);
  assert.equal(m.rows.at(-1).kind, 'group');
  assert.equal(m.rows.at(-1).label, 'Gameplay & Logic');
  assert(m.rows.every(r => !r.expanded));
  assert.equal(m.rows[0].type, 'pinned');
  const markup = m.el('tree').innerHTML;
  assert.deepEqual(categories(m), all);
  assert(!/ab-section|Placeable|Reference/.test(markup));
  assert(!markup.includes('data-pin') && !markup.includes('delete') && !markup.includes('trash'));
}
assert.deepEqual(drain(), [], 'opening Assets needs no sidecar requests');
activate(tab, 'category', 'pinned');
assert(tab.el('tree').innerHTML.includes('No favorites yet. Click the star on any asset to save it here.'));
activate(tab, 'category', 'pinned');
assert.deepEqual(listKinds(), []);
search(tab, 'floor');
assert(tab.el('notice').textContent.includes('Open a category'));
search(tab, '');
activate(tab, 'category', 'material');
assert.deepEqual(listKinds(), [0, 12]);
assert(tab.el('tree').innerHTML.includes('Loading assets...'));
activate(modal, 'category', 'material');
assert.deepEqual(listKinds(), []);
receive(0, 'textures/shop/floor\ntextures/shop/wall', 'textures/foundry/steel');
receive(12, 'textures/shop/floor');
activate(tab, 'folder', 'material', 'textures');
assert(modal.rows.every(r => r.path !== 'textures/shop'));
key(tab, 'ArrowRight'); assert.equal(cursor(tab).path, 'textures/foundry');
key(tab, 'ArrowRight'); key(tab, 'ArrowRight');
assert.equal(cursor(tab).path, 'textures/foundry/steel');
assert.equal(tab.sel, null);
tick();
assert.equal(tab.sel, 'textures/foundry/steel');
assert.equal(drain().find(m => m.cmd === 'requestPreview').assetKind, 0);
assert(tab.el('tree').innerHTML.includes('ab-campaign'));
key(tab,'ArrowLeft'); assert.equal(cursor(tab).path, 'textures/foundry');
key(tab,'ArrowLeft'); assert.equal(cursor(tab).expanded, false);
key(tab,' '); assert.equal(cursor(tab).expanded, true);
key(tab,'Enter'); assert.equal(cursor(tab).expanded, false);
key(tab,'ArrowUp'); assert.equal(cursor(tab).path, 'textures');
key(tab,'ArrowDown'); assert.equal(cursor(tab).path, 'textures/foundry');
source(tab,'snapmap'); assert(!tab.rows.some(r => r.path === 'textures/foundry'));
source(tab,'campaign'); assert(!tab.rows.some(r => r.path === 'textures/shop'));
source(tab,'all'); assert(tab.rows.some(r => r.path === 'textures/shop'));
activate(tab,'folder','material','textures/foundry');
clickRow(tab,tab.rows.find(r => r.path === 'textures/foundry/steel'),'[data-pin]');
function savedPins() {
  const messages = drain();
  assert(!messages.some(m => m.cmd === 'pinsLoad' || m.cmd === 'pinsSave'));
  return JSON.parse(messages.find(m => m.cmd === 'configSet' && m.key === 'assets.pins').valueJson);
}
const addedPins = savedPins();
assert.deepEqual(addedPins, [{type:'material',name:'textures/foundry/steel'}]);
preview.previewConfigHandle({cmd:'configSet',key:'assets.pins',valueJson:JSON.stringify(addedPins)});
sandbox.abPinsLoad('[]');
previewHost().previewConfigHandle({cmd:'configGet',key:'assets.pins'});
assert(sandbox.abIsPinned('textures/foundry/steel'));
activate(modal,'category','pinned');
assert(modal.rows.some(r => r.parent && r.parent.type === 'pinned' && r.type === 'material' && r.path.endsWith('/steel')));
clickRow(modal,modal.rows.find(r => r.parent && r.parent.type === 'pinned'),'[data-pin]');
assert.deepEqual(savedPins(), []);
assert(modal.el('tree').innerHTML.includes('No favorites yet.'));
xplat(tab,true);
assert(!tab.el('srcBtn').disabled && tab.el('srcMenu').querySelectorAll().every(b => b.disabled));
assert.equal(tab.el('xplat').attrs['aria-checked'], 'true');
assert.equal(tab.rows.filter(r => r.kind === 'category').length, 2);
assert(tab.el('tree').innerHTML.includes('>' + sandbox.AB_XPLAT_NAMES.length + '</span>'));
assert.equal(sandbox.AB_XPLAT_NAMES.length, 224);
search(tab,'textures/templar');
assert(tab.rows.some(r => r.kind === 'file') && tab.rows.every(r => r.kind !== 'file' || r.type === 'material'));
xplat(tab,false); search(tab,''); assert(!tab.el('srcBtn').disabled && tab.el('srcMenu').querySelectorAll().every(b => !b.disabled));
assert.equal(tab.el('xplat').attrs['aria-checked'], 'false');
tab.el('srcBtn').events.click();
assert.equal(tab.el('srcMenu').hidden, false);
source(tab,'campaign');
assert.equal(tab.el('srcMenu').hidden, true);
assert.equal(tab.el('srcMenu').querySelectorAll().find(b => b.dataset.src === 'campaign').attrs['aria-checked'], 'true');
source(tab,'all');

sandbox.abSndBank = null;
activate(tab, 'category', 'sound');
assert.deepEqual(listKinds(), [3,13]);
receive(3,'Play_One\nPlay_Two'); receive(13,'Play_One|BankA');
activate(tab,'folder','sound','BankA');
/* A jump can select a catalog row before the virtual window has mounted it. */
{
  const tree = tab.el('tree'), query = tree.querySelector;
  tree.querySelector = () => null;
  sandbox.abJumpToAsset(tab, 'sound', 'Play_One');
  assert.equal(tab.sel, 'Play_One');
  tree.querySelector = query;
}
activate(tab,'file','sound','Play_One');
/* The Workbench's audio stage carries the audition controls; the drawer's identity card does not repeat
   them. The modal, which has no stage, keeps its audition block and soundbank label. */
assert(!tab.el('insp').innerHTML.includes('data-ab-audition') && !tab.el('insp').innerHTML.includes('ab-preview'));
sandbox.abSelect(modal, 'Play_One', 'sound');
assert(modal.el('insp').innerHTML.includes('data-ab-audition'));
assert.match(modal.el('insp').innerHTML, /class="ab-bank"[^>]*>BankA</);
sandbox.abClearSelection(modal);
assert.match(inspector(tab), /btn primary ab-split-main" data-ab-new="1"/);
assert(tab.el('foot').innerHTML.includes('data-ab-new="1"') && !tab.el('insp').innerHTML.includes('data-ab-new'),
  'the tab keeps Place in map in the sticky footer');
activate(tab,'category','image'); assert.deepEqual(listKinds(), [1]);
receive(1, 'textures/shop/floor');
search(tab,'textures/shop');
assert(tab.rows.some(r => r.type === 'material' && r.kind === 'file') && tab.rows.some(r => r.type === 'image' && r.kind === 'file'));
activate(tab,'file','image','textures/shop/floor');
assert.equal(drain().find(m => m.cmd === 'requestPreview').assetKind,1);
assert(tab.el('canvas').innerHTML.includes('data-ab="img"') && !tab.el('insp').innerHTML.includes('data-ab="img"'),
  'the tab previews pixels on the stage, not in the inspector');
search(tab,'');

activate(tab,'category','animation'); listKinds();
const names = Array.from({length:15000}, (_,i) => 'poses/move' + String(i).padStart(5, '0'));
receive(19, names.join('\n'));
activate(tab,'folder','animation','poses');
assert.equal(tab.rows.filter(r => r.type === 'animation' && r.kind === 'file').length, 15000);
assert(!tab.el('tree').innerHTML.includes('Show more') && !tab.el('tree').innerHTML.includes('Show previous'));
assert(tab.el('tree').innerHTML.includes('ab-window-spacer'));
assert(tab.winEnd - tab.winStart <= sandbox.AB_WINDOW_ROWS);
tab.el('tree').scrollTop = 1000 * sandbox.AB_ROW_HEIGHT;
tab.el('tree').events.scroll();
assert(tab.el('tree').innerHTML.includes('poses/move01000'));
tab.el('tree').scrollTop = 0;
tab.el('tree').events.scroll();
assert(tab.el('tree').innerHTML.includes(names[0]));
search(tab,'poses/move');
assert.equal(tab.rows.filter(r => r.kind === 'file').length,400);
assert.equal(tab.el('notice').textContent,'Showing first 400 matches');
assert.equal(tab.el('cnt').textContent,(15000).toLocaleString());
activate(tab,'category','animation');
assert.equal(tab.rows.filter(r => r.kind === 'file').length,0);
assert.equal(tab.el('cnt').textContent,(15000).toLocaleString());
activate(tab,'category','animation');
assert(tab.el('tree').innerHTML.includes('<mark>'));
receive(19,names.slice(0,400).join('\n'));
assert.equal(tab.el('notice').textContent, '400 matches');
tab.el('q').events.keydown({key:'ArrowDown',target:tab.el('q'),preventDefault(){},stopPropagation(){}});
assert.equal(cursor(tab).path,names[0]);
search(tab,'');
assert(tab.q === '');
activate(tab,'category','animation');
activate(tab,'category','image'); activate(tab,'category','sound'); activate(tab,'category','material');
search(tab,'textures/shop');
assert(tab.rows.some(r => r.kind === 'file'), 'with no open category, search resident catalogs');
search(tab,'');
setGroup(tab, true);
for (const type of ['light','swf','decal','weapon','model','entityDef']) {
  activate(tab,'category',type); receive(sandbox.abType(type).kind, 'test/' + type); activate(tab,'category',type);
}
setGroup(tab, false);
assert(sandbox.abNames.material, 'the other mount still owns its expanded material catalog');
assert(sandbox.abCatalogLru.length <= sandbox.AB_CATALOG_CACHE_LIMIT);
assert(!sandbox.abNames.sound && sandbox.abCounts.sound === 2);
activate(tab,'category','sound');
assert.deepEqual(listKinds().slice(-1), [3]);
activate(tab,'category','image');
drain();
sandbox.abForgetPreview(tab);
assert.equal(tab.sel,null); assert.equal(tab.pvUri,null); assert.equal(tab.pvNote,null);
assert(drain().some(m => m.cmd === 'cancelPreview'));

tab.type = 'material'; tab.sel = 'textures/current'; tab.carrier = 'vm';
sandbox.abPendingVM = {m:tab,name:tab.sel,eid:sandbox.primaryEid};
sandbox.onMaterialRect({name:'textures/previous',ok:true,w:10,h:20,x:0,y:0});
assert.equal(sandbox.abPendingVM.name,tab.sel);
sandbox.primaryEid++;
sandbox.onMaterialRect({name:tab.sel,ok:true,w:20,h:20,x:0,y:0});
assert.equal(sandbox.abPendingVM,null);
sandbox.abPendingVM = {m:tab,name:tab.sel,eid:sandbox.primaryEid};
sandbox.abForgetPreview(tab);
assert.equal(sandbox.abPendingVM,null);
sandbox.onMaterialRect({name:'textures/current',ok:true,w:20,h:20,x:0,y:0});
assert(!drain().some(m => m.cmd === 'save' || m.cmd === 'newEntity'));

for (const t of sandbox.AB_TYPES.concat([sandbox.AB_FAVORITES])) {
  assert(src.includes('id="icon-' + t.icon + '"'), 'sprite contains ' + t.icon);
  assert(sandbox.abTypeIcon(t).includes('ab-' + t.tone));
}
/* Check icon colors on the normal, hovered and selected backgrounds in both Studio themes. */
const css = fs.readFileSync(path.join(path.dirname(HTML),'studio.css'),'ascii');
assert.match(css, /\.ab-tree:focus-visible:not\(\[data-pointer\]\) \.kb \{ outline: 1px solid var\(--accent\)/);
assert.doesNotMatch(css, /\.ab-tree:focus-within \.kb/, 'mouse clicks must not leave a keyboard outline or quick actions');
function luminance(hex) {
  const rgb = hex.match(/\w\w/g).map(pair => parseInt(pair,16) / 255)
    .map(x => x <= .04045 ? x / 12.92 : ((x + .055) / 1.055) ** 2.4);
  return rgb[0] * .2126 + rgb[1] * .7152 + rgb[2] * .0722;
}
for (const theme of [':root',':root.dark']) {
  const tokens = {};
  for (const block of css.matchAll(/(:root(?:\.dark)?)\s*\{([^}]+)\}/g)) {
    if (block[1] === theme) for (const token of block[2].matchAll(/--([\w-]+):\s*#(\w{6})/g)) tokens[token[1]] = token[2];
  }
  for (const t of sandbox.AB_TYPES.concat([sandbox.AB_FAVORITES])) {
    for (const surface of ['panel','panel2','sel']) {
      const a = luminance(tokens['asset-' + t.tone]), b = luminance(tokens[surface]);
      assert((Math.max(a,b) + .05) / (Math.min(a,b) + .05) >= 4.5, theme + ' ' + t.label + ' on ' + surface);
    }
  }
  /* Every --asset-* tone, used by a catalog or not, reads as text on the three surfaces. */
  const tones = Object.keys(tokens).filter(k => k.startsWith('asset-'));
  assert(tones.length >= 7, theme + ' defines the asset tones');
  for (const tone of tones) {
    for (const surface of ['panel','panel2','sel']) {
      const a = luminance(tokens[tone]), b = luminance(tokens[surface]);
      assert((Math.max(a,b) + .05) / (Math.min(a,b) + .05) >= 4.5, theme + ' --' + tone + ' on ' + surface);
    }
  }
}
/* An open Favorites folder also learns the source of a favorite saved from the other mount. */
sandbox.abPinToggle('perk','perks/fast');
assert.deepEqual(listKinds(),[14]);
receive(14,'','perks/fast');
source(modal,'campaign');
assert(modal.rows.some(r => r.type === 'perk' && r.path === 'perks/fast'));
const editorReply = {data:{tile:'volume/blocking',sheets:[{id:'native/displayName',properties:['blockPlayers','blockDemons']}]}};
tab.type = 'snapDef'; tab.sel = 'volume/blocking'; let activeSheets; sandbox.abIdsPending = {mount:tab,tile:tab.sel,done:result=>{ activeSheets = result.pages; }};
sandbox.abEditorIdsResult(editorReply);
assert.equal(activeSheets[0].properties[0], 'blockPlayers');
tab.sel = 'another/tile'; sandbox.abIdsPending = {mount:tab,tile:'volume/blocking'};
sandbox.abEditorIdsResult(editorReply);
assert(!sandbox.abEditorBindings(tab,tab.sel).includes('blockDemons'));

/* Multi-source (SnapMap + Campaign) indexing, deduplication, and filtering. */
check(sandbox.abType('animation') && sandbox.abType('animation').kind === 19,
  'Animations catalog (SH_ASSET_ANIMATION = 19) is not registered in AB_TYPES');

const merged = sandbox.abMergeAssetSources(
  'models/snap/crate.lwo\nmodels/shared/Door.lwo\nmodels/snap/crate.lwo\n',
  'models/shared/door.lwo\nmodels/campaign/boss_altar.lwo\nmodels/campaign/Boss_Altar.lwo\n'
);
check(merged.names.length === 3, 'multi-source merge did not deduplicate across and within sources');
check(merged.snapCount === 2 && merged.campaignCount === 1,
  'multi-source merge did not count SnapMap vs Campaign-exclusive entries accurately');
check(merged.sources['models/shared/door.lwo'] === 'snapmap',
  'SnapMap did not win case-insensitive overlap with Campaign');
check(merged.sources['models/campaign/boss_altar.lwo'] === 'campaign',
  'Campaign-exclusive entry did not receive source "campaign"');

activate(tab,'category','model');
drain();
sandbox.onAssetList({
  assetKind: 2,
  names: 'models/snap/barrel.lwo\nmodels/shared/pillar.lwo\n',
  campaignNames: 'MODELS/SHARED/PILLAR.LWO\nmodels/campaign/titan_skull.lwo\n'
});
const cache = {names:sandbox.abNames,counts:sandbox.abCounts};
check(cache.counts.model === 3 && cache.names.model.length === 3,
  'onAssetList did not merge SnapMap and Campaign model catalogs');
check(sandbox.abSourceOf('model', 'models/snap/barrel.lwo') === 'snapmap',
  'SnapMap model was not tagged "snapmap"');
check(sandbox.abSourceOf('model', 'models/shared/pillar.lwo') === 'snapmap',
  'overlapping model did not keep "snapmap" priority');
check(sandbox.abSourceOf('model', 'models/campaign/titan_skull.lwo') === 'campaign',
  'Campaign-only model was not tagged "campaign"');
check(sandbox.abFilterBySource('model', cache.names.model, 'all').length === 3,
  'source filter "all" did not return all models');
check(sandbox.abFilterBySource('model', cache.names.model, 'snapmap').length === 2,
  'source filter "snapmap" did not return only SnapMap models');
const campOnly = sandbox.abFilterBySource('model', cache.names.model, 'campaign');
check(campOnly.length === 1 && campOnly[0] === 'models/campaign/titan_skull.lwo',
  'source filter "campaign" did not return only Campaign models');

/* Graceful degradation when campaignNames is absent (no campaign .index present). */
activate(tab,'category','fx');
drain();
sandbox.onAssetList({assetKind: 4, names: 'fx/snap/explosion\n'});
check(cache.counts.fx === 1 && sandbox.abFilterBySource('fx', cache.names.fx, 'campaign').length === 0,
  'missing campaignNames did not degrade gracefully to empty campaign filter');

function loadEntity(eid, classname, displayname) {
  sandbox.primaryEid = eid;
  sandbox.onMessage({kind:'state',ok:true,eid,classname,displayname,inherit:'base',decl:'edit = {}'});
}
function inspector(m) { return m.el('insp').innerHTML + (m.wb ? m.el('wbTitle').innerHTML + m.el('headActions').innerHTML + m.el('foot').innerHTML : ''); }
function inspect(m, type, asset) { sandbox.abSelect(m, asset, type); return inspector(m); }
function press(m, selector) {
  m.el('insp').events.click({target:{matches:() => false, closest:s => s === selector ? element() : null}});
}
loadEntity(7,'idProp_Physics','Steel crate');
assert.equal(tab.el('matches').checked,false);
sandbox.abOpenModal();
const geometry = ['pinned','material','model','module','bmodel','clipmodel','entityDef'];
assert.deepEqual(categories(modal),geometry);
assert(modal.el('matches').checked);
matches(modal,false);
assert.deepEqual(categories(modal),all);
sandbox.abCloseModal(); sandbox.abOpenModal();
assert.deepEqual(categories(modal),geometry, 'each open restores Matches selection');
assert.deepEqual(categories(tab),all);
matches(tab,true);
assert.deepEqual(categories(tab),geometry);

const tile = sandbox.AB_XPLAT_NAMES[0];
sandbox.abPinsLoad(JSON.stringify([
  {type:'material',name:tile},{type:'sound',name:'Play_One'},{type:'perk',name:'test/perk'}
]));
source(modal,'all');
const favoriteFiles = m => Array.from(m.rows.filter(r => r.kind === 'file' && r.parent.type === 'pinned'), r => r.path);
assert.deepEqual(favoriteFiles(modal),[tile]);
xplat(modal,true); search(modal,tile);
assert.deepEqual(categories(modal),['pinned','material']);
assert.deepEqual(favoriteFiles(modal),[tile]);
assert(modal.rows.some(r => r.kind === 'file' && r.parent.type === 'material' && r.path === tile));
search(modal,'no matching path'); assert.deepEqual(favoriteFiles(modal),[]);
search(modal,tile);
loadEntity(8,'idSpeaker_Local','Hall speaker');
assert.deepEqual(categories(modal),['pinned']);
assert.deepEqual(favoriteFiles(modal),[]);
assert.match(modal.el('tree').innerHTML,/selected entity cannot take a material/);
assert.deepEqual(categories(tab),['pinned','sound','entityDef']);
assert.equal(doc.getElementById('amFor').textContent,'for Hall speaker');
xplat(modal,false); search(modal,'');
assert.deepEqual(favoriteFiles(modal),['Play_One']);
let details = inspect(tab,'sound','Play_One');
assert.match(details,/btn primary ab-split-main" data-ab-apply="1"[^>]*><span>Apply to Hall speaker/);
assert.match(details,/data-ab-map-menu="1"/);
assert.match(details,/data-ab="newvariant"/);
assert.match(details,/aria-pressed="true" aria-label="Remove from Favorites"/);
tab.el('insp').querySelector = () => element();
press(tab,'[data-pin]');
assert.match(inspector(tab),/aria-pressed="false" aria-label="Add to Favorites"/);
assert.deepEqual(favoriteFiles(modal),[]);
sandbox.abPinsReady = false; sandbox.abRenderInsp(tab);
assert.match(inspector(tab),/data-pin disabled/);
sandbox.abPinsReady = true;
inspect(modal,'sound','Play_One');
press(modal,'[data-ab-audition]');
assert.match(inspector(modal),/>Playing</);
assert(!/Soundbank/.test(inspect(modal,'sound','unmapped')));

matches(tab,false);
loadEntity(9,'idLight','Porch light');
assert.deepEqual(categories(modal),['pinned','light','entityDef']);
assert(!inspector(tab).includes('Hall speaker'));
assert.doesNotMatch(inspector(tab),/Selected: <strong>Porch light/);
assert.match(sandbox.abApplyReason(tab),/A sound goes on a Speaker/);
assert.match(inspector(tab),/btn primary ab-split-main" data-ab-new/);
sandbox.primaryEid = 10; // The next state has not arrived. The old snapshot cannot be used.
sandbox.abRefreshSelection();
assert(tab.el('matches').disabled && modal.el('matches').disabled);
assert.doesNotMatch(inspector(tab),/No entity selected/);
sandbox.primaryEid = -1;
sandbox.showPlaceholder('Select an entity');
for (const m of [tab,modal]) {
  assert(!m.el('matches').checked && m.el('matches').disabled);
  assert.equal(m.el('matchLabel').title,'Select an entity first to filter by compatibility.');
  assert.deepEqual(categories(m),all);
}
assert.match(sandbox.abApplyReason(tab),/Select an entity on the Entities tab/);
assert.match(inspector(tab),/data-ab-map-menu="1"/);
assert.match(inspector(tab),/btn primary ab-split-main" data-ab-new/);
assert.equal(doc.getElementById('amFor').textContent,'No entity selected');

for (const type of ['animation','decal','image','perk','projectile','snapDef','swf','weapon']) {
  details = inspect(tab,type,'example/path');
  assert(!/data-ab-apply|data-ab-new|ab-card ab-(apply|place)/.test(details),type);
  assert(!details.includes('Reference only: copy its name into your mod.'));
  assert(details.includes('title="Copy path"') && !details.includes('Show property IDs'));
  assert(!details.includes('native()'));
}
assert.doesNotMatch(inspect(tab,'module','geometry/room.bmodel'),/Geometry only\. This piece/);
assert(!/Includes the room geometry and its collision shape/.test(inspect(tab,'module','maps/modules/palettes/mega_blessed/hell/room.bmodel')));
assert(!inspect(tab,'clipmodel','clip/door').includes('data-ab-new'));

const base = 'snapmaps/props/crate';
sandbox.onMessage({kind:'inherits',items:['base',base]});
loadEntity(11,'idProp_Physics','Storage crate');
assert.deepEqual(categories(modal),geometry);
details = inspect(modal,'entityDef',base);
assert.match(details,/Entity definition \(Inherit\)/);
assert.match(details,/btn primary" data-ab-apply="1">Apply to entity/);
assert(details.includes('data-ab-new'));
drain(); press(modal,'[data-ab-apply]');
assert.deepEqual({...drain().find(m => m.cmd === 'save')},
  {cmd:'save',eid:11,decl:'edit = {}',classname:'idProp_Physics',inherit:base,displayname:'Storage crate'});
assert.equal(sandbox.assetModalOpen(),false);
sandbox.onMessage({kind:'saveResult',result:0});
assert.match(notices.at(-1), /editor refused this class and inherit pair/);
assert(sandbox.isDirty(), 'a refused native save must leave the edit available to correct');
assert.equal(doc.getElementById('revertBtn').disabled,false);
loadEntity(12,'idProp_Physics','Crate');
sandbox.abOpenModal();
assert.match(inspect(modal,'entityDef','unknown'),/unavailable in the Inherit list/);
drain(); sandbox.abApply(modal);
assert.equal(doc.getElementById('fInherit').value,'base');
assert(!drain().some(m => m.cmd === 'save') && sandbox.assetModalOpen());
inspect(modal,'entityDef',base);
doc.getElementById('declText').value = 'work in progress';
sandbox.updateDirty();
assert.match(inspector(modal),/Save or revert/);
assert.match(inspector(modal),/data-ab-apply="1" disabled/);
sandbox.abApply(modal);
assert.match(notices.at(-1),/Save or revert/);
assert.equal(doc.getElementById('fInherit').value,'base');
assert(!drain().some(m => m.cmd === 'save') && sandbox.assetModalOpen());
loadEntity(13,'idSnapMapGameEntity_ComboStart_Coop','Player start');
assert.deepEqual(categories(modal),['pinned']);
matches(modal,false); inspect(modal,'entityDef',base);
sandbox.abApply(modal);
assert.match(notices.at(-1),/Nothing can be applied/);
assert.equal(doc.getElementById('fInherit').value,'base');
assert(!drain().some(m => m.cmd === 'save') && sandbox.assetModalOpen());
loadEntity(14,'idProp_Physics','Another crate');
sandbox.onMessage({kind:'inherits',items:[]});
inspect(tab,'entityDef',base); sandbox.abApply(tab);
assert(!drain().some(m => m.cmd === 'save'), 'an empty list from the host offers no definitions');
sandbox.inheritItems = null; // Entity State permits a name before the list arrives.
inspect(tab,'entityDef','  '); sandbox.abApply(tab);
assert(!drain().some(m => m.cmd === 'save'));
assert.equal(doc.getElementById('fInherit').value,'base');
inspect(tab,'entityDef',base); press(tab,'[data-ab-apply]');
assert(drain().some(m => m.cmd === 'save' && m.eid === 14 && m.inherit === base));
assert(sandbox.assetModalOpen(), 'applying from the tab must not close the modal');
sandbox.abCloseModal();

/* ---- Gameplay & Logic: a collapsible folder of categories that keeps the tree guides. ---- */
sandbox.primaryEid = -1; sandbox.abRefreshSelection();
search(tab, '');
let group = groupRow(tab);
assert(group && group.depth === 1 && !group.expanded);
assert.equal(group.parent, null);
let rowHtml = sandbox.abRenderRow(tab, group, '');
assert(rowHtml.includes('ab-group-head') && rowHtml.includes('aria-expanded="false"') && !rowHtml.includes('ab-nested'));
assert(rowHtml.includes('#icon-folder"') && rowHtml.includes('>Gameplay &amp; Logic<'));
setGroup(tab, true);
group = groupRow(tab);
const nested = tab.rows.filter(r => r.kind === 'category' && r.parent === group);
assert.deepEqual(Array.from(nested, r => r.type), gameplay);
assert(nested.every(r => r.depth === 2));
assert(sandbox.abRenderRow(tab, group, '').includes('#icon-folder-open"'));
assert.match(sandbox.abRenderRow(tab, nested.find(r => r.type === 'ammo'), ''), /ab-nested( kb)?" style="--ab-d:1"/);
drain();
activate(tab, 'category', 'ammo');
assert.deepEqual(listKinds(), [28]);
receive(28, 'ammo/shells\nammo/cells', 'ammo/campaign/rockets');
activate(tab, 'folder', 'ammo', 'ammo');
const ammoFolder = tab.rows.find(r => r.kind === 'folder' && r.type === 'ammo' && r.path === 'ammo');
const shells = tab.rows.find(r => r.kind === 'file' && r.path === 'ammo/shells');
assert.equal(ammoFolder.depth, 3);
assert.equal(shells.depth, 4);
assert.match(sandbox.abRenderRow(tab, ammoFolder, ''), /style="--ab-d:2"/);
assert.match(sandbox.abRenderRow(tab, shells, ''), /style="--ab-d:3"/);
assert(groupRow(tab).count >= 3, 'the folder counts the catalogs inside it');
sandbox.abCursor(tab, groupRow(tab));
key(tab, 'ArrowLeft'); assert.equal(groupRow(tab).expanded, false);
assert(!tab.rows.some(r => r.type === 'ammo'), 'a folded folder lists none of its categories');
key(tab, 'ArrowRight'); assert.equal(groupRow(tab).expanded, true);
search(tab, 'shells');
assert(tab.rows.some(r => r.kind === 'file' && r.path === 'ammo/shells'), 'search reaches catalogs inside the folder');
search(tab, '');

/* ---- The tab's inspector drawer: toggle, resize, persisted state. ---- */
drain();
const configSets = () => drain().filter(m => m.cmd === 'configSet').map(m => m.key + '=' + m.valueJson);
tab.el('inspBtn').events.click();
assert.equal(tab.el('inspBtn').attrs['aria-pressed'], 'false');
assert.deepEqual(configSets(), ['assets.inspector_open=false']);
tab.el('inspBtn').events.click();
assert.equal(tab.el('inspBtn').attrs['aria-pressed'], 'true');
assert.deepEqual(configSets(), ['assets.inspector_open=true']);
const splitter = tab.el('inspSplit');
const splitKey = k => splitter.events.keydown({key:k, preventDefault(){}});
splitKey('ArrowLeft');
assert.equal(tab.inspW, 316); assert.equal(tab.el('wb').style['--tl-insp-w'], '316px');
assert.equal(splitter.attrs['aria-valuenow'], '316');
splitKey('Home'); assert.equal(tab.inspW, 640);
splitKey('End'); assert.equal(tab.inspW, 220);
splitter.events.dblclick({preventDefault(){}}); assert.equal(tab.inspW, 300);
assert.deepEqual(configSets(), ['assets.inspector_width=316', 'assets.inspector_width=640',
  'assets.inspector_width=220', 'assets.inspector_width=300']);
sandbox.abWorkbenchConfig({key:'assets.inspector_width', valueJson:'1000', result:1});
assert.equal(tab.inspW, 640, 'a stored width is clamped to 220..640');
sandbox.abWorkbenchConfig({key:'assets.inspector_width', valueJson:'', result:0});
assert.equal(tab.inspW, 640);
sandbox.abWorkbenchConfig({key:'assets.inspector_open', valueJson:'false', result:1});
assert.equal(tab.el('inspBtn').attrs['aria-pressed'], 'false');
sandbox.abWorkbenchConfig({key:'assets.inspector_open', valueJson:'true', result:1});
assert.equal(tab.el('inspBtn').attrs['aria-pressed'], 'true');
assert.deepEqual(configSets(), [], 'restoring the stored state does not write it back');
sandbox.abWorkbenchConfig({key:'assets.stage_prefs', valueJson:'{"material.material.surface":"sphere"}', result:1});
assert.equal(tab.wb.getPref('material.material.surface', 'tile'), 'sphere', 'restored stage preferences load into the workbench');
tab.wb.setPref('material.material.surface', 'box');
tick();
assert.deepEqual(configSets(), ['assets.stage_prefs={"material.material.surface":"box"}'], 'stage preference updates save through configSet');
assert.equal(src.includes("if (which === 'assets') {\n        abActive = abTabMount;"), true, 'returning to Assets keeps its mounted context');
assert.equal(src.includes('abForgetPreview(abTabMount)'), false, 'switching away from Assets no longer clears the selection');

/* ---- Sticky footer: target status and Bring Into Game buttons; settings stay in the drawer. ---- */
loadEntity(20, 'idProp_Physics', 'Crate A');
details = inspect(tab, 'model', 'models/crate.lwo');
let foot = tab.el('foot').innerHTML;
assert.doesNotMatch(foot, /class="ab-foot-target-text">Selected: <strong>Crate A<\/strong>/);
assert(!foot.includes('ab-foot-dot'), 'no dot beside the target status');
assert.match(tab.el('headActions').innerHTML, /data-copy="models\/crate\.lwo" title="Copy path"/);
assert.match(foot, /class="ab-split-btn">.*data-ab-apply="1"[^>]*><span>Apply to Crate A<\/span><\/button>.*data-ab-map-menu="1"/);
assert(!tab.el('insp').innerHTML.includes('ab-card ab-apply') && !tab.el('insp').innerHTML.includes('ab-card ab-reference'),
  'single-carrier models omit redundant Apply and Copy & reference cards');
details = inspect(tab, 'ammo', 'ammo/shells');
assert.equal(tab.el('foot').innerHTML, '');
assert(!/data-ab-apply|data-ab-new/.test(tab.el('foot').innerHTML));
assert.equal(tab.el('wbEmpty').hidden, true, 'selecting an asset hides the empty state');
assert.equal(tab.el('wbBody').hidden, false, 'selecting an asset shows the workbench toolbar and stage');
sandbox.abClearSelection(tab);
assert.equal(tab.el('foot').innerHTML, '');
assert.equal(tab.el('wbEmpty').hidden, false, 'clearing the selection restores the empty state');
assert.equal(tab.el('wbBody').hidden, true, 'clearing the selection hides the toolbar and stage');

/* ---- Stage plugins: registerStage lifecycle, requests, messages, footer override. ---- */
const wb = sandbox.assetsWorkbench, calls = [];
let stageCtx = null;
assert.throws(() => wb.registerStage('Bad Id', {types:['ammo'], mountStage(){}}));
assert.throws(() => wb.registerStage('nomount', {types:['ammo']}));
assert.throws(() => wb.registerStage('nomatch', {mountStage(){}}));
wb.registerStage('ammo-test', {
  types: ['ammo'],
  title: () => 'Ammo stage',
  badge: () => 'Test',
  renderToolbar(el, ctx) { calls.push('toolbar'); el.innerHTML = '<button class="btn tl-tool">Tool</button>'; },
  mountStage(canvas, transport, ctx) {
    stageCtx = ctx;
    calls.push('mount:' + ctx.path + ':' + ctx.assetKind + ':' + ctx.source);
    canvas.innerHTML = '<div class="ammo-stage"></div>';
    ctx.showTransport(true);
    ctx.request('inspect', {action:'info', args:{depth:1}}, res => calls.push('result:' + res.ok + ':' + res.data.n));
    ctx.setApplyState({count:3});
  },
  renderInspector(host, ctx) { calls.push('inspector'); host.innerHTML = '<section class="ab-card">Ammo params</section>'; },
  renderFooter(footHost, ctx) { calls.push('footer'); footHost.innerHTML = '<span>custom</span>' + ctx.renderDefaultFooter(); },
  onBackendMessage(msg) { calls.push('msg:' + msg.kind); },
  onResize() { calls.push('resize'); },
  unmount() { calls.push('unmount'); },
  related: () => [{type:'weapon', path:'weapons/shotgun', label:'Shotgun'}]
});
wb.registerStage('ammo-low', {types:['ammo'], priority:-1, mountStage(){ calls.push('wrong stage'); }});
assert.equal(wb.pickStage('ammo', 'x'), 'ammo-test');
assert.equal(wb.pickStage('material', 'x'), 'image');
assert.equal(wb.pickStage('table', 'x'), 'decl');
drain();
inspect(tab, 'ammo', 'ammo/shells');
assert.deepEqual(calls.slice(0, 2), ['toolbar', 'mount:ammo/shells:' + (28 | 0x100) + ':snapmap']);
assert(calls.includes('inspector') && calls.includes('footer') && !calls.includes('wrong stage'));
assert.equal(tab.wb.info().title, 'Ammo stage');
assert.equal(tab.wb.info().badge, 'Test');
assert(!tab.host.innerHTML.includes('data-ab="wbBadge"'), 'header has no source/stage pill badge');
assert(tab.el('wbTitle').innerHTML.includes('ammo/shells'), 'header follows the selection');
assert.equal(tab.el('transport').hidden, false);
assert(tab.el('canvas').innerHTML.includes('ammo-stage'));
assert(tab.el('stageInsp').innerHTML.includes('Ammo params'));
assert(tab.el('foot').innerHTML.startsWith('<span>custom</span>'));
assert(tab.el('insp').innerHTML.includes('data-ab-jump="weapon" data-ab-path="weapons/shotgun"'));
assert.equal(JSON.stringify(tab.applyState), '{"count":3}');
const req = drain().find(m => m.cmd === 'assetRequest');
assert.deepEqual({...req}, {cmd:'assetRequest', id:req.id, op:'inspect', assetKind:28 | 0x100, name:'ammo/shells',
  stage:'ammo-test', action:'info', args:'{"depth":1}'});
const mounts = () => calls.filter(c => c.startsWith('mount:')).length;
sandbox.abRenderInsp(tab);
assert.equal(mounts(), 1, 're-rendering the drawer keeps the stage mounted');
sandbox.onMessage({kind:'assetResult', id:req.id, op:'inspect', ok:true, data:{n:5}});
assert(calls.includes('result:true:5') && !calls.includes('msg:assetResult'));
tab.wb.dispatch({kind:'previewImage'});
assert(calls.includes('msg:previewImage'));
tab.el('inspBtn').events.click(); tab.el('inspBtn').events.click(); drain();
assert(calls.includes('resize'));
tab.el('insp').events.click({target:{matches:() => false, closest:s => s === '[data-ab-jump]'
  ? {getAttribute:a => a === 'data-ab-jump' ? 'weapon' : 'weapons/shotgun'} : null}});
assert(calls.includes('unmount'));
assert.equal(tab.sel, 'weapons/shotgun'); assert.equal(tab.type, 'weapon');
assert(tab.groups['group:gameplay'] && tab.open.has('weapon'));
assert.equal(stageCtx.alive(), false);
assert.equal(stageCtx.request('inspect', {}, () => calls.push('stale request')), 0);
sandbox.onMessage({kind:'assetResult', id:req.id, op:'inspect', ok:true, data:{n:6}});
assert(!calls.includes('result:true:6') && !calls.includes('stale request'), 'an unmounted stage hears nothing');
assert.equal(JSON.stringify(tab.wb.getApplyState()), '{}', 'unmount clears the Apply state');

/* The fallback stage: highlighted declaration text, hex for a binary row, the reason for a miss. */
let dreq = drain().find(m => m.cmd === 'assetRequest' && m.op === 'declText');
assert.equal(dreq.name, 'weapons/shotgun'); assert.equal(dreq.assetKind, 18 | 0x100);
assert.equal(tab.wb.info().title, 'Declaration');
sandbox.onMessage({kind:'assetResult', id:dreq.id, op:'declText', ok:true, data:{name:'weapons/shotgun',
  source:'campaign', patched:true, bytes:28, binary:false, encoding:'utf-8', text:'edit = {\n\tdamage = 5;\n}\n'}});
assert(tab.el('canvas').innerHTML.includes('<pre class="ab-decl-gutter" aria-hidden="true">1\n2\n3\n</pre>'));
assert(tab.el('canvas').innerHTML.includes('damage = 5;'));
assert(tab.el('canvas').innerHTML.includes('<div class="ce-gutter"><pre class="ab-decl-gutter"'));
{
  const original = sandbox.ResizeObserver;
  let resize, scroll, mask;
  const numbers = {style: {}};
  const gutter = {firstElementChild: numbers, style: {setProperty(name, val) {
    assert.equal(name, '--ce-scroll-height');
    mask = val;
  }}};
  const text = {offsetHeight: 160, clientHeight: 144, scrollTop: 36, previousElementSibling: gutter,
    addEventListener(event, fn) { assert.equal(event, 'scroll'); scroll = fn; }};
  sandbox.ResizeObserver = class {
    constructor(fn) { resize = fn; }
    observe(node) { assert.equal(node, text); }
  };
  wb.bindDeclScroll({querySelector: () => text});
  resize();
  assert.equal(mask, '16px');
  assert.equal(numbers.style.transform, 'translateY(-36px)');
  text.scrollTop = 123;
  scroll();
  assert.equal(numbers.style.transform, 'translateY(-123px)');
  text.clientHeight = 160;
  resize();
  assert.equal(mask, '0px');
  sandbox.ResizeObserver = original;
}
assert.equal(tab.wb.info().badge, 'Campaign, patched');
inspect(tab, 'table', 'tables/<odd>');
dreq = drain().find(m => m.cmd === 'assetRequest' && m.op === 'declText');
sandbox.onMessage({kind:'assetResult', id:dreq.id, op:'declText', ok:true, data:{name:'tables/<odd>',
  source:'snapmap', patched:false, bytes:2, binary:true}});
const hreq = drain().find(m => m.cmd === 'assetRequest' && m.op === 'inspect');
assert.deepEqual([hreq.stage, hreq.action, hreq.args], ['core', 'hex', '{"offset":0,"length":256}']);
sandbox.onMessage({kind:'assetResult', id:hreq.id, op:'inspect', ok:true, data:{offset:0, length:2, hex:'413c'}});
assert(tab.el('canvas').innerHTML.includes('00000000  41 3c') && tab.el('canvas').innerHTML.includes('A&lt;'));
inspect(tab, 'damage', 'damage/none');
dreq = drain().find(m => m.cmd === 'assetRequest' && m.op === 'declText');
sandbox.onMessage({kind:'assetResult', id:dreq.id, op:'declText', ok:false, error:'This asset is not in the game\'s files.'});
assert(tab.el('canvas').innerHTML.includes('not in the game\'s files'));
wb.registerStage('boom', {types:['gore'], mountStage() { throw new Error('decoder missing'); }});
inspect(tab, 'gore', 'gore/x');
assert(tab.el('canvas').innerHTML.includes('This view could not open.') && tab.el('canvas').innerHTML.includes('decoder missing'));
for (const id of ['ammo-test', 'ammo-low', 'boom']) assert(wb.unregisterStage(id));
assert.equal(wb.pickStage('ammo', 'x'), 'decl');

/* Materials and images preview on the stage with the same asynchronous decode. */
drain();
inspect(tab, 'material', 'textures/shop/floor');
assert.equal(tab.wb.info().title, 'Texture preview');
assert(tab.el('canvas').innerHTML.includes('class="ab-stage-preview"'));
assert(drain().some(m => m.cmd === 'requestPreview' && m.name === 'textures/shop/floor'));
sandbox.onPreviewImage({name:'textures/shop/floor', ok:true, uri:'data:image/png;base64,AA'});
assert.equal(tab.el('img').src, 'data:image/png;base64,AA');
assert.equal(tab.el('img').hidden, false);

/* ---- Lights and Models: lightatlas-only lights and particle meshes have nothing to apply. ---- */
sandbox.abQualifiers = {}; sandbox.abPendingKinds = {};   // the earlier qualifier requests were never answered
drain();
sandbox.abFetch('light'); sandbox.abFetch('model');
const kinds = listKinds();
assert(kinds.includes(47) && kinds.includes(48));
receive(47, 'lights/atlas_only'); receive(48, 'models/particles/spark.lwo');
loadEntity(21, 'idLight', 'Lamp');
details = inspect(tab, 'light', 'lights/atlas_only');
assert(!/data-ab-apply|data-ab-new/.test(details) && !details.includes('baked light atlas'));
assert(/data-ab-apply/.test(inspect(tab, 'light', 'lights/round')));
details = inspect(tab, 'model', 'models/particles/spark.lwo');
assert(!/data-ab-apply|data-ab-new/.test(details) && !details.includes('particles draw'));
assert(/data-ab-new/.test(inspect(tab, 'model', 'models/crate.lwo')));

/* ---- Modules: Use in map card (Solid object / Geometry only / Module in Blueprint) + edMode gating ---- */
const customRoom = 'maps/modules/palettes/mega_blessed/mods/abc12345/arena/annex.bmodel';
assert(sandbox.abCustomModule(customRoom));
assert.equal(sandbox.abModuleDecl(customRoom),'maps/modules/mods/abc12345/arena/annex.decl');
assert.equal(sandbox.abModuleClip(customRoom),'maps/modules/mods/abc12345/arena/annex/_combo/world.bcm');
const modPath = 'maps/modules/palettes/mega_blessed/hell/room.bmodel';
assert.equal(sandbox.abModuleDecl(modPath), 'maps/modules/hell/room.decl');
assert.equal(sandbox.abModuleDecl('geometry/room.bmodel'), null);
sandbox.edMode = {known: true, entityMode: 1, blueprint: 0, modules: 0, mapOpen: 1};
tab.moduleCarrierPinned = false;
details = inspect(tab, 'module', modPath);
assert.equal(tab.carrier, 'mod');
assert(details.includes('<h3>Use in map</h3>'), 'module inspector shows Use in map');
assert(details.includes('Solid object') && details.includes('Geometry only') && details.includes('Module (Blueprint)'));
assert(!details.includes('<h3>Apply to selection</h3>'), 'module workbench suppresses redundant Apply card');
assert(details.includes('data-ab-new="1"') && !/data-ab-new="1"[^>]*disabled/.test(details), 'Place in map active in Object mode');
/* Switch to Blueprint mode: default shifts to Blueprint room module and enables Place in Blueprint. */
sandbox.edMode = {known: true, entityMode: 0, blueprint: 1, modules: 0, mapOpen: 1};
details = inspect(tab, 'module', modPath);
assert.equal(tab.carrier, 'bp');
assert(details.includes('Place in Blueprint') && !/data-ab-new="1"[^>]*disabled/.test(details));
drain(); sandbox.abNewEntity(tab);
assert(drain().some(m => m.cmd === 'placeModuleAsset' && m.moduleName === 'maps/modules/hell/room.decl'),
  'Place in Blueprint posts placeModuleAsset');
/* Pin Solid object while in Blueprint mode -> primary button disables and explains Object mode is required. */
tab.carrier = 'mod'; tab.moduleCarrierPinned = true;
details = inspect(tab, 'module', modPath);
assert(/data-ab-new="1"[^>]*disabled/.test(details) && details.includes('Switch to Object mode'));
/* Pin Blueprint while in Object mode -> Place in Blueprint disables and explains Blueprint mode is required. */
tab.carrier = 'bp'; tab.moduleCarrierPinned = true;
sandbox.edMode = {known: true, entityMode: 1, blueprint: 0, modules: 0, mapOpen: 1};
details = inspect(tab, 'module', modPath);
assert(details.includes('Place in Blueprint') && /data-ab-new="1"[^>]*disabled/.test(details) && details.includes('Switch to Blueprint mode'));
/* Reset edMode and test generalized Material Picker modal (abOpenMaterialPicker). */
sandbox.edMode = {known: false, entityMode: 0, blueprint: 0, modules: -1, mapOpen: -1};
let pickedMat = null;
sandbox.abOpenMaterialPicker({targetLabel: 'room.bmodel', onPick: (p) => { pickedMat = p; }});
assert.equal(sandbox.assetModalOpen(), true);
assert.equal(doc.getElementById('amTitle').textContent, 'Try Material / VT');
assert.equal(doc.getElementById('amFor').textContent, 'on room.bmodel');
assert.deepEqual(categories(modal), ['pinned', 'material']);
inspect(modal, 'material', 'textures/shop/floor');
assert(inspector(modal).includes('data-ab-pick="1"') && inspector(modal).includes('Try on model'));
press(modal, '[data-ab-pick]');
assert.equal(pickedMat, 'textures/shop/floor');
assert.equal(sandbox.assetModalOpen(), false);

{
  const atlas = 'textures/snapmaps/hotspots/ind_panels_dark';
  const plain = 'textures/guis/snapmaps/render_model_icons/stone_wall_01_hotspot';
  const block = {blocking:true};
  const grey = 'textures/snapmaps/hotspots/ind_panels_02_grey_hotspot';
  assert.equal(sandbox.abXplatOf(grey).d, false);
  assert(sandbox.abCarriers('material',grey).find(o => o.id === 'cm').ok);
  const rect = {x:0,y:0,w:32,h:64};
  const placed = (name, mode, extra) => JSON.parse('{' + sandbox.neEditBody('material', mode, name,
    rect, {x:0,y:0,z:0}, extra) + '}').renderModelInfo;
  const hot = 'industrial/metal_panels_darkgrey.hotspot';
  assert.equal(placed(atlas,'cm').model, hot);
  assert.equal(placed(atlas,'cm').customMaterial, atlas);
  assert.equal(placed(plain,'cm').model, undefined);
  assert.equal(placed(plain,'cm',{hotspot:true}).model, hot);
  assert.equal(placed(atlas,'vm').model, undefined);
  const base = 'edit = { renderModelInfo = { scale = { x = 12; } } }';
  const tiled = sandbox.dpApply(base,'material','cm',atlas,null,block);
  assert(tiled.includes(hot) && tiled.includes(atlas) && tiled.includes('x = 12;'));
  assert(!sandbox.dpApply(base,'material','cm',atlas,null,{}).includes(hot));
  for (const mode of ['cm','vm']) {
    const changed = sandbox.dpApply(tiled.replace(hot, 'hell/stone.HOTSPOT'),'material',mode,plain,rect,block);
    assert(changed.includes('box_trigger.lwo') && !changed.includes('stone.HOTSPOT'));
    assert(changed.includes(mode === 'vm' ? 'dynamic_block_textured' : plain));
    assert(changed.includes('x = 12;') && !changed.includes(atlas));
  }
  assert(sandbox.dpApply(base,'material','cm',plain,null,{blocking:true,hotspot:true}).includes(hot));
  const other = base.replace('scale =', 'model = "custom.lwo"; scale =');
  assert(sandbox.dpApply(other,'material','cm',plain,null,block).includes('custom.lwo'));
}

/* ---- Virtual Mapping dpApply: injects dynamic_block_textured when absent, preserves custom triplanar material. ---- */
{
  const rect = {w: 4096, h: 2048, x: 0, y: 0};
  const onWorld = sandbox.dpApply('edit = {\n\trenderModelInfo = {\n\t\tmodel = "maps/game/sp/b2/_world.bmodel";\n\t}\n}\n',
    'material', 'vm', 'textures/hell/rock', rect, null);
  assert.match(onWorld, /customMaterial = "material\/snapmap\/dynamic_block_textured";/);
  assert.match(onWorld, /parm = "virtualmapping";/);

  const onCustom = sandbox.dpApply('edit = {\n\trenderModelInfo = {\n\t\tcustomMaterial = "mods/custom/triplanar";\n\t}\n}\n',
    'material', 'vm', 'textures/hell/rock', rect, null);
  assert.match(onCustom, /customMaterial = "mods\/custom\/triplanar";/);
  assert(!/dynamic_block_textured/.test(onCustom));
}

/* ---- Placement: aspect-matched Blocking Volume, Projected Decal, accurate Prop/BModel/Module/Particle clipModelInfo. ---- */
{
  sandbox.editorSelCount = 0;
  sandbox.abVtOnly = {'textures/vt_only/panel': 1};

  /* Material with 2:1 dimensions via materialDimsResult -> Blocking volume 16 x 256 x 128 + Projected decal 256 x 128 x 16. */
  drain();
  inspect(tab, 'material', 'textures/banners/wide_2x1');
  assert(drain().some(m => m.cmd === 'materialDims' && m.name === 'textures/banners/wide_2x1'));
  sandbox.onMessage({kind:'materialDimsResult', name:'textures/banners/wide_2x1', ok:true, data:{width:512, height:256, projectable:true}});

  tab.carrier = 'cm';
  tab.variant = 'blocking';
  drain();
  sandbox.abNewEntity(tab);
  let ne = drain().find(m => m.cmd === 'newEntity');
  assert(ne, 'Blocking volume emitted newEntity');
  sandbox.onNewEntityResult({result:3});
  sandbox.onNewEntityResult({result:-5});
  sandbox.abNewEntity(tab);
  assert(!drain().some(m => m.cmd === 'newEntity'), 'second click cannot replace the asset being prepared');
  sandbox.abCancelPlacement({key:'Escape'});
  assert(drain().some(m => m.cmd === 'newEntity' && m.cancel === 1));
  sandbox.onNewEntityResult({result:-6});
  assert.match(notices.at(-1), /cancelled/);
  sandbox.abCancelPlacement({key:'Escape'});
  assert(!drain().some(m => m.cancel), 'Escape after cancellation leaves the editor alone');
  sandbox.onNewEntityResult({result:3});
  sandbox.onNewEntityResult({result:-7});
  assert.match(notices.at(-1), /map changed/);
  sandbox.onNewEntityResult({result:0, placed:'unknown'});
  assert.match(notices.at(-1), /has not confirmed/);
  sandbox.onNewEntityResult({result:3});
  sandbox.onNewEntityResult({result:-8, reason:'Finish placing the held prefab first.'});
  assert.match(notices.at(-1), /held prefab/);
  let pf = JSON.parse(ne.json);
  assert.equal(pf.entities[0].entityDef.className, 'idVolume_Blocking');
  assert.deepEqual(pf.entities[0].entityDef.state.edit.renderModelInfo.scale, {x: 16, y: 256, z: 128});
  assert.deepEqual(pf.entities[0].entityDef.state.edit.clipModelInfo.size, {x: 16, y: 256, z: 128});

  tab.variant = 'decal';
  drain();
  sandbox.abNewEntity(tab);
  ne = drain().find(m => m.cmd === 'newEntity');
  assert(ne, 'Projected decal emitted newEntity');
  pf = JSON.parse(ne.json);
  assert.equal(pf.entities[0].entityDef.className, 'idDynamicStampEntity_Coop');
  assert.equal(pf.entities[0].entityDef.inherit, 'snapmaps/fx/decal_coop');
  assert.equal(pf.entities[0].entityDef.state.edit.material, 'textures/banners/wide_2x1');
  assert(!('decalMaterial' in pf.entities[0].entityDef.state.edit));
  assert.equal(pf.entities[0].entityDef.state.edit.depth, 16);
  assert.deepEqual(pf.entities[0].entityDef.state.edit.size, {x: 256, y: 128});

  /* VT-only material disables Projected decal and falls back to Blocking volume. */
  const vtOpts = sandbox.abNewOptions('material', 'textures/vt_only/panel');
  assert.equal(vtOpts.find(o => o.id === 'decal').disabled, true);
  assert.equal(vtOpts.find(o => o.id === 'decal').why, 'A decal names its material. SnapMap cannot load this texture by name.');
  assert.equal(vtOpts.find(o => o.id === 'blocking').why, 'Solid resizable box textured with this material.');

  for (const cls of ['idDynamicStampEntity', 'idDynamicStampEntity_Coop']) {
    loadEntity(20, cls, 'Floor marking');
    inspect(tab, 'material', 'textures/banners/wide_2x1');
    assert.equal(tab.carrier, 'stamp');
    drain(); sandbox.abApply(tab);
    const save = drain().find(m => m.cmd === 'save');
    assert(save && save.eid === 20);
    assert.match(save.decl, /\bmaterial = "textures\/banners\/wide_2x1";/);
    assert(!save.decl.includes('renderModelInfo'));
  }
  loadEntity(20, 'idDynamicStampEntity_Coop', 'Floor marking');
  const ordinary = 'decals/example/ordinary_surface';
  inspect(tab, 'material', ordinary);
  assert(sandbox.abNewOptions('material', ordinary)[1].disabled);
  sandbox.onMessage({kind:'materialDimsResult', name:ordinary, ok:true, data:{width:128,height:128,projectable:false}});
  assert.match(sandbox.abApplyReason(tab), /no decal atlas/);
  assert(sandbox.abNewOptions('material', ordinary)[1].disabled);
  drain(); sandbox.abApply(tab);
  assert(!drain().some(m => m.cmd === 'save'));
  sandbox.onMessage({kind:'materialDimsResult', name:ordinary, ok:true, data:{width:0,height:0,projectable:true}});
  assert.equal(sandbox.abApplyReason(tab), null);
  assert(!sandbox.abNewOptions('material', ordinary)[1].disabled);
  loadEntity(14, 'idProp_Physics', 'Another crate');

  /* Create as lists each material option as a title with one helper line, and shows the chosen option's
   * line under the closed field; the field itself keeps the title alone. */
  {
    const byName = sandbox.abNewOptions('material', 'textures/banners/wide_2x1');
    assert.deepEqual(Array.from(byName, o => [o.label, o.why, !!o.disabled]), [
      ['Blocking volume', 'Solid resizable box textured with this material.', false],
      ['Projected decal', "Stamps this material onto walls, floors, and props inside its box (like SnapMap's Decal object).", false]]);
    tab.variant = 'decal';
    const card = inspect(tab, 'material', 'textures/banners/wide_2x1');
    assert.match(card, /data-value="blocking" data-label="Blocking volume"><span class="combo-opt-title">Blocking volume<\/span><span class="why">Solid resizable box textured with this material\.<\/span><\/div>/);
    assert.match(card, /data-value="decal" data-label="Projected decal"><span class="combo-opt-title">Projected decal<\/span><span class="why">Stamps this material onto walls, floors, and props inside its box \(like SnapMap's Decal object\)\.<\/span>/);
    assert.match(card, /class="ab-combo-input" readonly aria-label="Create as" value="Projected decal"/);
    assert.match(card, /<\/div><\/div><\/div><p class="ab-description">Stamps this material onto walls, floors, and props inside its box/);
    assert.doesNotMatch(card, /combo-opt[^>]*>[^<]*<svg/, 'a captioned option carries no icon');
    tab.variant = null;
  }
  {
    /* An opened list is brought whole into the inspector's view (Create as is the pane's last control, and its
       captioned options are taller than the room under it); closing it scrolls nothing. By mouse and by keyboard. */
    const scrolls = [];
    const list = element(); list.scrollIntoView = o => scrolls.push(o);
    const combo = element(); combo.querySelector = sel => sel === '.combo-list' ? list : element();
    combo.querySelectorAll = () => [element(), element()];
    const hit = element(); hit.closest = sel => sel === '.ab-combo' ? combo : null;
    const click = {preventDefault(){}, target:{matches:() => false,
      closest:sel => sel === '.ab-combo .ab-combo-input, .ab-combo .combo-arrow' ? hit : null}};
    tab.el('insp').events.mousedown(click);
    assert.equal(list.style.display, 'block');
    assert.equal(combo.attrs['aria-expanded'], 'true');
    assert.deepEqual(JSON.parse(JSON.stringify(scrolls)), [{block:'nearest'}]);
    tab.el('insp').events.mousedown(click);
    assert.equal(list.style.display, 'none');
    assert.equal(combo.attrs['aria-expanded'], 'false');
    assert.equal(scrolls.length, 1, 'closing scrolls nothing');
    tab.el('insp').events.keydown({key:'ArrowDown', preventDefault(){}, target:{closest:sel => sel === '.ab-combo' ? combo : null}});
    assert.equal(list.style.display, 'block');
    assert.equal(scrolls.length, 2, 'the keyboard opens it the same way');
    list.style.display = 'none';
  }

  /* Model: paired .bcm with different name writes clipModelName; sameNameClip omits it; nocollision writes CLIPMODEL_NONE. */
  drain();
  inspect(tab, 'model', 'models/props/statue.md6');
  assert(drain().some(m => m.cmd === 'modelPlacementInfo' && m.name === 'models/props/statue.md6'));
  sandbox.onMessage({kind:'modelPlacementInfoResult', name:'models/props/statue.md6', ok:true,
    data:{hasClip:true, clipModel:'models/props/statue.bcm', sameNameClip:false, hasBounds:true, bounds:[-16,-16,0,16,16,64]}});

  tab.variant = 'prop';
  drain();
  sandbox.abNewEntity(tab);
  pf = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
  assert.deepEqual(pf.entities[0].entityDef.state.edit.clipModelInfo, {clipModelName: 'models/props/statue.bcm'});

  tab.variant = 'nocollision';
  drain();
  sandbox.abNewEntity(tab);
  pf = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
  assert.deepEqual(pf.entities[0].entityDef.state.edit.clipModelInfo, {type: 'CLIPMODEL_NONE'});

  inspect(tab, 'model', 'models/props/crate_same.lwo');
  sandbox.onMessage({kind:'modelPlacementInfoResult', name:'models/props/crate_same.lwo', ok:true,
    data:{hasClip:true, clipModel:'models/props/crate_same.lwo', sameNameClip:true, hasBounds:true, bounds:[-16,-16,0,16,16,32]}});
  tab.variant = 'prop';
  drain();
  sandbox.abNewEntity(tab);
  pf = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
  assert.equal(pf.entities[0].entityDef.state.edit.clipModelInfo, undefined, 'sameNameClip keeps inherited CLIPMODEL_AUTO without clipModelName');

  /* Brush model: geometry-only writes CLIPMODEL_NONE; Prop (solid) pairs .bcm or keeps CLIPMODEL_AUTO. */
  for (const type of ['model','bmodel']) {
    const name = 'custom/remote.' + type;
    inspect(tab, type, name);
    assert.match(sandbox.abPlaceReason(tab), /bounds/);
    sandbox.onMessage({kind:'modelPlacementInfoResult', name, ok:true,
      data:{hasBounds:true, bounds:[1200, -2010, 10, 1400, -2000, 140]}});
    assert.match(sandbox.abPlaceCard(tab, sandbox.abNewOptions(type,name), false,false), /Center on cursor/);
    for (const original of [true,false]) {
      tab.originalOrigin = original;
      drain();
      sandbox.abNewEntity(tab);
      const obj = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
      assert.equal(obj.grabDistance, 200);
      assert.deepEqual(obj.entities[0].entityDef.state.edit.spawnPosition, original ?
        {x:0,y:0,z:0} : {x:-1300,y:2005,z:-75});
    }
  }
  for (const bounds of [[-1,-2,0,1,2,5],[0,0,0,1,2,3],[1,2,3,0,0,0],[NaN,0,0,2,3,4],[]])
    assert.equal(sandbox.abModelCenter({hasBounds:true,bounds}), null);
  inspect(tab, 'bmodel', 'maps/game/sp/b2/_world.bmodel');
  sandbox.onMessage({kind:'modelPlacementInfoResult', name:tab.sel, ok:true, data:{hasBounds:false}});
  tab.variant = 'prop';
  drain();
  sandbox.abNewEntity(tab);
  pf = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
  assert.deepEqual(pf.entities[0].entityDef.state.edit.clipModelInfo, {type: 'CLIPMODEL_NONE'});

  // Extraction feedback travels with one pickup request and never changes the entity name.
  for (const [flags, expected] of [[{createdMod:true}, /Created Machinery in Mods/],
                                  [{reused:true}, /Reused the prop in Machinery/], [{}, /Saved the prop to Machinery/]]) {
    const data = {label:'Claw', model:'mods/gear1234/claw.bmodel', min:[0,0,0], max:[4,3,2], modName:'Machinery', ...flags};
    const before = notices.length;
    let result;
    sandbox.abPlaceExtracted(data, {collision:'none'}, 5, value => { result = value; });
    const msg = drain().find(m => m.cmd === 'newEntity');
    assert.equal(JSON.parse(msg.json).entities[0].displayName, 'Claw');
    sandbox.onNewEntityResult({result:1, label:msg.label});
    assert.equal(result, '');
    assert.equal(notices.length, before + 1);
    assert.match(notices.at(-1), expected);
    assert.match(notices.at(-1), /Ready to place/);
    sandbox.abPlaceExtracted(data, {collision:'none'}, 5, value => { result = value; });
    drain();
    sandbox.onNewEntityResult({result:-2, label:msg.label});
    assert.match(result, expected);
    assert.match(result, /Aim at empty space in SnapMap/);
    assert.ok(result.endsWith(notices.at(-1)));
  }
  sandbox.onMessage({kind:'modelPlacementInfoResult', name:'maps/game/sp/b2/_world.bmodel', ok:true,
    data:{hasClip:true, clipModel:'maps/game/sp/b2/_world.bcm', sameNameClip:false, hasBounds:true, bounds:[-512,-512,0,512,512,256]}});
  tab.variant = 'solid';
  drain();
  sandbox.abNewEntity(tab);
  pf = JSON.parse(drain().find(m => m.cmd === 'newEntity').json);
  assert.deepEqual(pf.entities[0].entityDef.state.edit.clipModelInfo, {clipModelName: 'maps/game/sp/b2/_world.bcm'});

  /* Module geometry-only writes CLIPMODEL_NONE; solid module writes _combo/world.bcm. */
  const modBodyGeom = JSON.parse('{' + sandbox.neEditBody('module', 'm', modPath, null, {x:0, y:0, z:0}, null) + '}');
  assert.deepEqual(modBodyGeom.clipModelInfo, {type: 'CLIPMODEL_NONE'});
  const modBodySolid = JSON.parse('{' + sandbox.neEditBody('module', 'mod', modPath, null, {x:0, y:0, z:0}, null) + '}');
  assert.deepEqual(modBodySolid.clipModelInfo, {clipModelName: 'maps/modules/hell/room/_combo/world.bcm'});

  /* Particle emitter writes CLIPMODEL_NONE with 32x32x32 size. */
  const prtBody = JSON.parse('{' + sandbox.neEditBody('particle', 'p', 'particles/fire/embers', null, {x:0, y:0, z:0}, null) + '}');
  assert.deepEqual(prtBody.clipModelInfo, {type: 'CLIPMODEL_NONE', size: {x: 32, y: 32, z: 32}});

  /* Direct entityDef placement: requests placement info when uncached, places with resolved C++ class,
   * disables non-placeable world/player classes, and updates fClassname on Apply when cached. */
  inspect(tab, 'entityDef', 'prop/pickup/arcade_score_bonus');
  drain();
  sandbox.abNewEntity(tab);
  let epReq = drain().find(m => m.cmd === 'assetRequest' && m.stage === 'gameplay' && m.action === 'placement');
  assert(epReq && epReq.id < 0 && epReq.name === 'prop/pickup/arcade_score_bonus', 'requests entityDef placement info');
  tab.wb.dispatch({kind: 'assetResult', id: epReq.id, op: 'inspect', ok: true,
    data: {name: 'prop/pickup/arcade_score_bonus', className: 'idProp2',
           model: 'zion/objects/equipment/pickups/score_pickup.md6', placeable: true}});
  ne = drain().find(m => m.cmd === 'newEntity');
  assert(ne, 'entityDef placement resumed after placement result');
  pf = JSON.parse(ne.json);
  assert.equal(pf.entities[0].entityDef.className, 'idProp2');
  assert.equal(pf.entities[0].entityDef.inherit, 'prop/pickup/arcade_score_bonus');
  assert.deepEqual(pf.entities[0].entityDef.state.edit, {spawnPosition: {x: 0, y: 0, z: 0}});

  /* Cached entityPlacement also aligns fClassname when applying a Campaign entityDef onto a prop. */
  sandbox.onMessage({kind: 'inherits', items: ['base', 'prop/pickup/arcade_score_bonus']});
  loadEntity(21, 'idProp_Coop', 'Target barrel');
  inspect(tab, 'entityDef', 'prop/pickup/arcade_score_bonus');
  drain();
  sandbox.abApply(tab);
  assert.deepEqual({...drain().find(m => m.cmd === 'save')},
    {cmd: 'save', eid: 21, decl: 'edit = {}', classname: 'idProp2',
     inherit: 'prop/pickup/arcade_score_bonus', displayname: 'Target barrel'});
  sandbox.primaryEid = -1; sandbox.abRefreshSelection();

  /* Non-placeable worldspawn/player entityDef disables Place in map. */
  tab.wb.dispatch({kind: 'assetResult', id: 9999, op: 'inspect', ok: true,
    data: {name: 'worldspawn', entityPlacement: {className: 'idWorldspawn', model: '', placeable: false}}});
  details = inspect(tab, 'entityDef', 'worldspawn');
  assert(/data-ab-new="1"[^>]*disabled/.test(details), 'worldspawn disables Place in map');
}

/* One catalog invalidation for a new provider, including a late reply
 * belonging to the previous index. Map edits alone keep the cache. */
{
  drain();
  sandbox.modsUi = {onMessage:d => d.kind === 'mods'};
  const publish = (gen, catalogRevision) => sandbox.onMessage({kind:'mods',data:{gen,catalogRevision}});
  sandbox.abPendingKinds = {};
  sandbox.abCatalogLru = [];
  publish(1,'11');
  publish(2,'11');
  assert.equal(drain().length,0);
  publish(3,'12');
  assert.deepEqual(drain().map(m => m.cmd),['settingsLoad'], 'an unopened catalog stays lazy');
  sandbox.abFetch('module');
  assert.deepEqual(listKinds(),[9]);
  const custom = 'maps/modules/palettes/mega_blessed/mods/test/room.bmodel';
  receive(9,custom + '\n');
  assert(sandbox.abNames.module.includes(custom));
  sandbox.abPins = [{type:'module',name:custom}];
  sandbox.abPinsRebuild();
  assert(sandbox.abNames.pinned.includes(custom));
  tab.type = 'module';
  tab.sel = custom;
  publish(4,'13');
  assert.equal(tab.sel,null);
  assert(!sandbox.abNames.module);
  assert.deepEqual(listKinds(),[9]);
  publish(5,'14');
  assert.deepEqual(listKinds(),[]);
  receive(9,custom + '\n');
  assert(!sandbox.abNames.module, 'the old reply cannot resurrect the disabled module');
  assert.deepEqual(listKinds(),[9]);
  receive(9,'maps/modules/palettes/mega_blessed/stock/room.bmodel\n');
  assert(!sandbox.abNames.module.includes(custom));
  assert(!sandbox.abNames.pinned.includes(custom) && sandbox.abIsPinned(custom));
  publish(6,'15');
  receive(9,custom + '\n');
  assert(sandbox.abNames.pinned.includes(custom));
}

/* Asset preparation errors surface their backend reason rather than blaming an unresponsive editor. */
{
  notices.length = 0;
  sandbox.onNewEntityResult({
    kind: 'newEntityResult',
    result: -1,
    label: 'gpu_snow2',
    reason: 'The DOOM campaign content for this map could not be prepared.'
  });
  assert.equal(notices[notices.length - 1],
    'Could not place the asset. The DOOM campaign content for this map could not be prepared.');

  notices.length = 0;
  sandbox.onNewEntityResult({
    kind: 'newEntityResult',
    result: -1,
    label: 'gpu_snow2'
  });
  assert.match(notices[notices.length - 1], /The editor did not answer/);
}

if (failures) process.exit(1);
console.log('asset browser tests passed');
