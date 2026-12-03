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
    value:'', style:{}, dataset:{}, attrs:{}, events:{}, classList:{add(){}, remove(){}, toggle(){}, contains(){return false;}},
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
  window:{addEventListener(){}}, document:doc, EMPTY_ASSETS:'Pick an asset', primaryEid:1, loadedEid:1,
  loaded:{classname:'idProp_Physics'}, inheritItems:null, classItems:[], inheritsRequested:true, inheritCombo:null,
  dialogs:{open(el){el.open = true;}, close(el){el.open = false;}, isOpen(el){return !!el.open;}},
  queueSplitConstrain(){}, entityIdString:() => '', acClose(){}, syncModsInterest(){},
  declLanguage:{naturalize:s => s}, scriptNoteRefresh(){}, refreshDecl(){}, refreshEntityProps(){}, requestDesc(){},
  iconSvg:name => '<svg><use href="#icon-' + name + '"></use></svg>',
  toast:s => notices.push(s), post:m => sent.push(m), clearInterval(){},
  setTimeout(fn){ timers.set(++clock, fn); return clock; }, clearTimeout(id){ timers.delete(id); }
});
const start = src.indexOf('  var AB_KIND_VTONLY ='), end = src.indexOf('  var abTabMount =', start);
assert(start >= 0 && end > start);
vm.runInContext(src.slice(start, end), sandbox);
function include(from, until) {
  const a = src.indexOf(from), b = src.indexOf(until, a);
  assert(a >= 0 && b > a);
  vm.runInContext(src.slice(a,b), sandbox);
}
include('  function emptyStateHtml(', '  function hideEditor(');
include('  function showState(', '  function requestDesc(');
include('  function curState(', '  function doRevert(');
include('  function onMessage(d)', '  // prefabs: root');
include('  function abRefreshInspectors()', "  document.getElementById('browseAssetsBtn').addEventListener");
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
function search(m, value) { m.el('q').value = value; m.el('q').events.input(); }
function cursor(m) { return m.rows.find(r => r.key === m.cursor); }
function tick() { for (const fn of timers.values()) fn(); timers.clear(); }
let failures = 0;
function check(condition, message) {
  if (condition) return;
  failures++;
  console.error('FAIL: ' + message);
}

sandbox.abPinsLoad(JSON.stringify({version: 1, pins: [
  {type: 'material', name: 'Materials/One'},
  {type: 'sound', name: 'materials/one'},
  {type: 'sound', name: 'Play_Two'},
  {type: 7, name: 'bad'},
  null
]}));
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
const all = ['pinned','material','model','module','sound','fx','particle','snapDef','entityDef','bmodel',
  'clipmodel','image','decal','light','perk','swf','projectile','weapon','animation'];
for (const m of [tab, modal]) {
  assert(m.host.innerHTML.includes('class="pane-splitter"') && m.host.innerHTML.includes('class="panel right-pane ab-insp"'));
  if (m.mode === 'tab') {
    assert(m.host.innerHTML.includes('data-split-shared="app"'));
    assert(!m.host.innerHTML.includes('assets.tab_split'));
  } else {
    assert(m.host.innerHTML.includes('assets.modal_split'));
  }
  assert.equal(m.rows.length, sandbox.AB_TYPES.length + 1);
  assert(m.rows.every(r => !r.expanded));
  assert.equal(m.rows[0].type, 'pinned');
  const markup = m.el('tree').innerHTML;
  assert.deepEqual(categories(m), all);
  assert(!/ab-section|Placeable|Reference/.test(markup));
  assert(!markup.includes('data-pin') && !markup.includes('delete') && !markup.includes('trash'));
}
sandbox.abOpenCatalog(tab); sandbox.abOpenCatalog(modal);
assert.deepEqual(drain().map(m => m.cmd), ['pinsLoad']);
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
let saved = drain().find(m => m.cmd === 'pinsSave').doc;
assert.deepEqual(JSON.parse(saved), {version:1,pins:[{type:'material',name:'textures/foundry/steel'}]});
activate(modal,'category','pinned');
assert(modal.rows.some(r => r.parent && r.parent.type === 'pinned' && r.type === 'material' && r.path.endsWith('/steel')));
clickRow(modal,modal.rows.find(r => r.parent && r.parent.type === 'pinned'),'[data-pin]');
assert.equal(JSON.parse(drain().find(m => m.cmd === 'pinsSave').doc).pins.length,0);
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
activate(tab,'file','sound','Play_One');
assert(tab.el('insp').innerHTML.includes('data-ab-audition') && !tab.el('insp').innerHTML.includes('ab-preview'));
assert.match(tab.el('insp').innerHTML, /class="ab-bank"[^>]*>BankA</);
assert.match(tab.el('insp').innerHTML, /btn primary" data-ab-new="1"/);
activate(tab,'category','image'); assert.deepEqual(listKinds(), [1]);
receive(1, 'textures/shop/floor');
search(tab,'textures/shop');
assert(tab.rows.some(r => r.type === 'material' && r.kind === 'file') && tab.rows.some(r => r.type === 'image' && r.kind === 'file'));
activate(tab,'file','image','textures/shop/floor');
assert.equal(drain().find(m => m.cmd === 'requestPreview').assetKind,1);
assert(tab.el('insp').innerHTML.includes('data-ab="img"'));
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
for (const type of ['light','swf','decal','weapon','model','entityDef']) {
  activate(tab,'category',type); receive(sandbox.abType(type).kind, 'test/' + type); activate(tab,'category',type);
}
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
}
/* An open Favorites folder also learns the source of a favorite saved from the other mount. */
sandbox.abPinToggle('perk','perks/fast');
assert.deepEqual(listKinds(),[14]);
receive(14,'','perks/fast');
source(modal,'campaign');
assert(modal.rows.some(r => r.type === 'perk' && r.path === 'perks/fast'));
const editorReply = {data:{tile:'volume/blocking',sheets:[{id:'native/displayName',properties:['blockPlayers','blockDemons']}]}};
tab.type = 'snapDef'; tab.sel = 'volume/blocking'; sandbox.abIdsPending = {mount:tab,tile:tab.sel};
sandbox.abEditorIdsResult(editorReply);
assert(tab.el('insp').innerHTML.includes('data-copy="blockPlayers"'));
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
function inspector(m) { return m.el('insp').innerHTML; }
function inspect(m, type, asset) { sandbox.abSelect(m, asset, type); return inspector(m); }
function press(m, selector) {
  m.el('insp').events.click({target:{matches:() => false, closest:s => s === selector ? element() : null}});
}
loadEntity(7,'idProp_Physics','Steel crate');
assert.equal(tab.el('matches').checked,false);
sandbox.abOpenModal();
const geometry = ['pinned','material','model','module','entityDef','bmodel','clipmodel'];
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
sandbox.abPinsLoad(JSON.stringify({pins:[
  {type:'material',name:tile},{type:'sound',name:'Play_One'},{type:'perk',name:'test/perk'}
]}));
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
assert.match(details,/btn primary" data-ab-apply="1">Apply to Hall speaker/);
assert.match(details,/class="btn" data-ab-new="1">Place in map/);
assert.match(details,/data-ab="newvariant"/);
assert.match(details,/aria-pressed="true" aria-label="Remove from Favorites"/);
tab.el('insp').querySelector = () => element();
press(tab,'[data-pin]');
assert.match(inspector(tab),/aria-pressed="false" aria-label="Add to Favorites"/);
assert.deepEqual(favoriteFiles(modal),[]);
sandbox.abPinsReady = false; sandbox.abRenderInsp(tab);
assert.match(inspector(tab),/data-pin disabled/);
sandbox.abPinsReady = true;
press(tab,'[data-ab-audition]');
assert.match(inspector(tab),/>Playing</);
assert(!/Soundbank/.test(inspect(tab,'sound','unmapped')));

matches(tab,false);
loadEntity(9,'idLight','Porch light');
assert.deepEqual(categories(modal),['pinned','entityDef','light']);
assert(!inspector(tab).includes('Hall speaker'));
assert.match(inspector(tab),/Selected: <strong>Porch light/);
assert.match(inspector(tab),/A sound goes on a Speaker/);
assert.match(inspector(tab),/btn primary" data-ab-new/);
sandbox.primaryEid = 10; // The next state has not arrived. The old snapshot cannot be used.
sandbox.abRefreshSelection();
assert(tab.el('matches').disabled && modal.el('matches').disabled);
assert.match(inspector(tab),/No entity selected/);
sandbox.primaryEid = -1;
sandbox.showPlaceholder('Select an entity');
for (const m of [tab,modal]) {
  assert(!m.el('matches').checked && m.el('matches').disabled);
  assert.equal(m.el('matchLabel').title,'Select an entity first to filter by compatibility.');
  assert.deepEqual(categories(m),all);
}
assert.match(inspector(tab),/Select an entity on the Entities tab/);
assert.match(inspector(tab),/data-ab-apply="1" disabled/);
assert.match(inspector(tab),/btn primary" data-ab-new/);
assert.equal(doc.getElementById('amFor').textContent,'No entity selected');

for (const type of ['animation','decal','image','perk','projectile','snapDef','swf','weapon']) {
  details = inspect(tab,type,'example/path');
  assert(!/data-ab-apply|data-ab-new|ab-card ab-(apply|place)/.test(details),type);
  assert(details.includes('ab-card ab-reference') && details.includes(sandbox.abType(type).guide));
  assert(details.includes(type === 'snapDef' ? 'Show property IDs' : 'title="Copy path"'));
  assert(!details.includes('native()'));
}
assert.match(inspect(tab,'module','geometry/room.bmodel'),/Geometry only\. This piece/);
assert.match(inspect(tab,'module','maps/modules/palettes/mega_blessed/hell/room.bmodel'),/Includes the room geometry and its collision shape/);
assert(!inspect(tab,'clipmodel','clip/door').includes('data-ab-new'));

const base = 'snapmaps/props/crate';
sandbox.onMessage({kind:'inherits',items:['base',base]});
loadEntity(11,'idProp_Physics','Storage crate');
assert.deepEqual(categories(modal),geometry);
details = inspect(modal,'entityDef',base);
assert.match(details,/Entity definition \(Inherit\)/);
assert.match(details,/btn primary" data-ab-apply="1">Apply to entity/);
assert(!details.includes('data-ab-new'));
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

if (failures) process.exit(1);
console.log('asset browser tests passed');
