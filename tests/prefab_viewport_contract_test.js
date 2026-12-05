/* Prefab Details layout, resize, and zero-copy geometry transport contract. */
'use strict';
const fs=require('fs'), path=require('path');
const root=path.join(__dirname,'..');
const html=fs.readFileSync(path.join(root,'src','ui','webview','mockup.html'),'utf8');
const pfJs=fs.readFileSync(path.join(root,'src','ui','webview','prefabs_tab.js'),'utf8');
const pageAll=html+'\n'+pfJs;
const css=fs.readFileSync(path.join(root,'src','ui','webview','studio.css'),'utf8');
const transform=fs.readFileSync(path.join(root,'src','ui','webview','prefab_transform.js'),'utf8');
const js=fs.readFileSync(path.join(root,'src','ui','webview','prefab_viewport.js'),'utf8');
const host=require('./host_fixture.js').readHostSources();
const backend=fs.readFileSync(path.join(root,'src','backend','prefabpreview.c'),'utf8');
const iface=fs.readFileSync(path.join(root,'src','backend','iface_engine.c'),'utf8');
const common=fs.readFileSync(path.join(root,'src','common','snapmap_plus_iface.h'),'utf8');
let failures=0;
function check(value,message){if(!value){console.error('[FAIL] '+message);failures++;}}

new Function(transform); new Function(js); /* syntax checks without constructing the DOM-backed viewport */
check(html.includes('id="pcPreview"'),'Prefab Details has the 3D viewport');
check(html.indexOf('src="prefab_transform.js"') < html.indexOf('src="prefab_viewport.js"'),
      'pure transform helpers load before the viewport');
check(html.indexOf('id="pcPreview"') < html.indexOf('for="pcName"'),'viewport appears above Name');
check(!html.includes('id="pcChips"') && !html.includes('class="pc-chip"'),'per-type metadata is absent');
check(html.indexOf('id="pcEntityCount"') > html.indexOf('id="pcCanvas"') &&
      html.indexOf('id="pcEntityCount"') < html.indexOf('for="pcName"'),
      'aggregate entity count appears inside the preview above Name');
check(pageAll.includes("d.count + (d.count === 1 ? ' entity' : ' entities')"),'aggregate count uses singular/plural text');
check(/\.pc-preview-count\s*\{[^}]*right:\s*8px;[^}]*bottom:\s*7px;/s.test(css),
      'aggregate count is bottom-right preview metadata');
check(!html.includes('pc-preview-help') && !html.includes('Drag to orbit') && !css.includes('.pc-preview-help'),
      'the preview shows no orbit hints');
check(js.includes("canvas.addEventListener('dblclick'") && js.includes("canvas.addEventListener('pointerdown'"),
      'orbit, zoom and frame-on-double-click still work without the hints');
check(!css.includes('.pc-kind-pill + .pc-preview-status') &&
      /\.pc-preview-tag\s*\{[^}]*display:\s*flex;/.test(css) &&
      html.indexOf('<div class="pc-preview-tag">') < html.indexOf('id="pcKindPill"') &&
      html.indexOf('id="pcKindPill"') < html.indexOf('id="pcPreviewStatus"'),
      'the kind pill and the status share a flex row, so a hidden pill reserves no space');
check(/\.pc-preview[^}]*background:\s*var\(--field\)/s.test(css),'viewport uses the Decl Text field background');
check(html.includes('class="pc-preview-legend"') && html.includes('Logic / I/O') && html.includes('Triggers'),
      'viewport explains semantic scene roles');
check(html.includes('id="pcLegendPanel" role="group" aria-label="Legend" hidden>') &&
      html.includes('id="pcLegendBtn" aria-expanded="false" aria-controls="pcLegendPanel"') &&
      html.includes('<use href="#icon-key"></use>') && html.includes('<symbol id="icon-key"') &&
      html.indexOf('id="pcLegendPanel"') < html.indexOf('id="pcLegendBtn"'),
      'the legend is a collapsed list above a key button that names it');
check(/\.pc-legend\s*\{[^}]*left:\s*6px;[^}]*bottom:\s*6px;[^}]*flex-direction:\s*column;/.test(css) &&
      /\.pc-preview-legend\[hidden\]\s*\{\s*display:\s*none;/.test(css),
      'the legend opens upwards from the bottom-left corner');
/* The legend control, lifted from the page and run against stand-in elements. */
{
  const b = pfJs.indexOf('  // --- preview legend ---'), e = pfJs.indexOf('  // --- preview legend end ---');
  check(b > 0 && e > b, 'the legend control is marked for extraction');
  const api = {};
  new Function('api', pfJs.slice(b, e).replace(/\r\n/g, '\n') +
    '\napi.setOpen = pfLegendSetOpen; api.isOpen = pfLegendIsOpen; api.action = pfLegendAction;')(api);
  function node(parent) {
    const n = {parent, attrs: {}, hidden: false, title: '',
      setAttribute(k, v) { this.attrs[k] = String(v); }, getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; },
      contains(o) { for (let x = o; x; x = x.parent) if (x === this) return true; return false; }};
    return n;
  }
  const preview = node(null), canvas = node(preview), box = node(preview), btn = node(box), panel = node(box);
  const icon = node(btn), item = node(panel), outside = node(null);
  btn.setAttribute('aria-expanded', 'false'); panel.hidden = true;
  check(!api.isOpen(btn), 'collapsed by default');
  check(api.action({type: 'click', target: icon}, false, box, btn, preview) === 'toggle', 'a click on the key opens it');
  api.setOpen(btn, panel, true);
  check(api.isOpen(btn) && panel.hidden === false && btn.getAttribute('aria-expanded') === 'true' &&
        btn.title === 'Hide the legend', 'open: the list shows and aria-expanded follows');
  check(api.action({type: 'click', target: btn}, true, box, btn, preview) === 'toggle', 'a second click closes it');
  check(api.action({type: 'keydown', key: 'Escape', target: btn}, true, box, btn, preview) === 'close',
        'Escape with the focus on the key closes it');
  check(api.action({type: 'keydown', key: 'Escape', target: outside}, true, box, btn, preview) === '',
        'Escape elsewhere is left to the page (it clears the prefab selection)');
  check(api.action({type: 'keydown', key: 'Enter', target: btn}, true, box, btn, preview) === '', 'other keys do nothing');
  check(api.action({type: 'pointerdown', target: canvas}, true, box, btn, preview) === 'close',
        'a press elsewhere in the preview closes it');
  check(api.action({type: 'pointerdown', target: item}, true, box, btn, preview) === '' &&
        api.action({type: 'pointerdown', target: btn}, true, box, btn, preview) === '',
        'a press on the list or the key does not close it before its click');
  check(api.action({type: 'pointerdown', target: canvas}, false, box, btn, preview) === '' &&
        api.action({type: 'keydown', key: 'Escape', target: btn}, false, box, btn, preview) === '',
        'nothing to close when it is collapsed');
  api.setOpen(btn, panel, false);
  check(!api.isOpen(btn) && panel.hidden === true && btn.title === 'Show the legend', 'closed again');
}
check(!html.includes('pfLegendShow(') && html.includes('<span id="pcLegendModule" hidden><i class="pc-legend-dot module"></i>Modules</span>') &&
      /\.pc-preview-legend span\[hidden\]\s*\{\s*display:\s*none;/.test(css) && /\.pc-legend-dot\.module\s*\{\s*background:\s*#8fa8a3;/.test(css),
      'both prefab kinds keep the legend; its Modules row shows for a module prefab only');
check(html.includes('id="pcShellBtn" aria-pressed="false"') && html.includes('<use href="#icon-layers"></use></svg></button>') &&
      /\.pc-shell-btn\s*\{[^}]*left:\s*34px;[^}]*bottom:\s*6px;/.test(css) && /\.pc-shell-btn\[hidden\]\s*\{\s*display:\s*none;/.test(css),
      'the wall toggle sits beside the legend key, hidden for object prefabs');
{
  /* The page's module-only chrome and the wall toggle's state, against stand-in elements. */
  const hn = pfJs.replace(/\r\n/g, '\n');
  const b = hn.indexOf('  function pfPreviewChrome(modules) {'), e = hn.indexOf('  // --- preview legend ---', b);
  check(b > 0 && e > b, 'the preview chrome helpers are present');
  const els = {pcKindPill: {style: {}}, pcShellBtn: {attrs: {}, setAttribute(k, v) { this.attrs[k] = v; }}, pcLegendModule: {}};
  const api = {};
  new Function('api', 'document', hn.slice(b, e) + '\napi.chrome = pfPreviewChrome; api.sync = pfShellSync;')(api,
    {getElementById: id => els[id] || null});
  api.chrome(true);
  check(els.pcKindPill.style.display === 'block' && els.pcShellBtn.hidden === false && els.pcLegendModule.hidden === false,
        'a module prefab shows the pill, the wall toggle and the Modules legend row');
  api.chrome(false);
  check(els.pcKindPill.style.display === 'none' && els.pcShellBtn.hidden === true && els.pcLegendModule.hidden === true,
        'an object prefab hides them');
  api.sync(els.pcShellBtn, 'solid');
  check(els.pcShellBtn.attrs['aria-pressed'] === 'true' && /solid: show them see-through/.test(els.pcShellBtn.title), 'solid walls read as pressed');
  api.sync(els.pcShellBtn, 'xray');
  check(els.pcShellBtn.attrs['aria-pressed'] === 'false' && /see-through: show them solid/.test(els.pcShellBtn.title), 'see-through is the unpressed default');
}
check(/\.pc-name\s*\{\s*width:\s*100%;\s*\}/.test(css),'Name has no typography override over shared field rules');
check(js.includes('new ResizeObserver('),'element resize is observed directly');
check(js.includes('requestAnimationFrame('),'resize/render work is coalesced to animation frames');
check(js.includes('canvas.width !== w || canvas.height !== h'),'drawing buffer changes only when dimensions change');
check(js.includes('reach = 14') && js.includes('function fadeAt(x,y)') && js.includes('uAlpha*vFade'),
      'extended Cartesian floor grid uses a circular outward alpha mask');
check(js.includes('gl.vertexAttrib4f(1,.5,.5,1,1)'),'grid constant attribute supplies XYZW before mesh drawing');
check(js.includes('uniform mat3 uNormalMatrix') && js.includes('var normal=normalMatrixScratch') &&
      js.includes('gl.uniformMatrix3fv(loc.normalMatrix,false,normal)'),
      'non-uniform prefab scales use a reusable inverse-transpose normal matrix');
check(js.includes("setStatus('3D preview render failed')"),'draw failures become visible instead of leaving a silent blank canvas');
check(js.includes('snapedit_logic_hexagon.lwo') && js.includes('snapedit_logic_circle.lwo') &&
      js.includes('snapedit_logic_diamond.lwo'),'logic, input/output, and filter nodes use installed editor glyphs');
check(js.includes('input:[.5,.5,.5]') && js.includes('output:[.5,.5,.5]') &&
      js.includes('filter:[.5,.5,.5]') && js.includes('logic:[1,1,1]'),
      'logic hexagons remain larger than half-scale I/O circles and filter diamonds');
check(js.includes('composeBottomAnchoredBox(entity.position,entity.axes,size)'),
      'block and trigger proxies preserve the installed meshes bottom-origin dimensions');
check(js.includes('vec3(entity.scalePatch, defaultScale)') &&
      js.includes("entity.role==='blocker' || entity.role==='trigger'") &&
      js.includes('if (entities[i].inherit && entities[i].resolveModel)'),
      'direct-model entities merge sparse saved scale over installed inherited defaults');
check(js.includes("return 'decal'") && js.includes("role!=='decal'&&!MARKER_MODELS[role]"),
      'texture-only decals use flat helper geometry instead of model-resolution cubes');
check(!js.includes("edit.isVisible === false") &&
      js.indexOf("h.indexOf('snapmaps/interactibles/')") < js.indexOf("c.indexOf('volume_trigger')") &&
      js.includes("e.role !== 'trigger'"),
      'semantic triggers are excluded from framing without misclassifying normal isVisible=false entities');
check(js.includes('drawHelperOutline(e') && js.includes("e.role==='trigger'?.10:.16"),
      'trigger geometry is distinguished with translucent fill and an outline');
check(js.includes("rmi.customMaterial && listed[2]") && js.includes("return listed[1] || listed[2] || listed[0]"),
      'blocking volumes prefer their visible shell over item[0] editor trigger geometry');
check(!js.includes('setInterval('),'viewport does not run a continuous polling/render loop');
check(html.includes("addEventListener('sharedbufferreceived'"),'page receives binary geometry by shared buffer');
check(html.includes('releaseBuffer(buffer)'),'page releases WebView shared buffers after GPU upload');
check(host.includes('PostSharedBufferToScript'),'native host posts geometry without base64 encoding');
check(host.includes('resolve_prefab_defaults') && host.includes('SH_PREFAB_DEFAULT_SCALE') &&
      host.includes('m += L"\\\",\\\"scale\\\":"'),
      'native host returns installed scale defaults with model resolution');
check(backend.includes('PP_MAX_VERTICES') && backend.includes('PP_MAX_INDICES'),'native decode has hard geometry budgets');
check(backend.includes('a 32-byte metadata block') && backend.includes('pp_decode_bmodel_ex(data, len, mesh, 24u)') &&
      backend.includes('patches = pp_be32(p + 8)'),
      'multi-surface installed BMODEL geometry consumes per-surface metadata and patch strings exactly');
check(backend.includes('#define PP_MODULE_TRIANGLES   40000u') && backend.includes('pp_cluster_pass_stream') &&
      backend.includes('pp_cache_copy(req.name, req.generation, &bytes)'),
      'palette module models are clustered while read and cached by the worker');
check(js.includes('MODULE_IN_FLIGHT = 3') && js.includes('var MODULE_TRIANGLE_BUDGET = 1200000;'),
      'module models are requested a few at a time and drawn under their own triangle budget');
check(backend.includes('sh_prefabpreview_resolve_model') && backend.includes('spawnerEntityPair') &&
      backend.includes('entityStatic'),'pickup spawners resolve through installed entityStatic inheritance');
check(backend.includes('pp_decl_render_scale') && backend.includes('scale_have') &&
      backend.includes('SH_PREFAB_DEFAULT_SCALE'),
      'installed entityDef resolver composes sparse render scale through inheritance');
check(iface.indexOf('strstr(inherit_name, "spawner")') < iface.indexOf('sh_typeinfo_inherit_model(inherit_name'),
      'pickup spawners prefer their semantic entityStatic model over a generic resolved editor model');
check(iface.includes('slots.resolve_prefab_defaults = slot_resolve_prefab_defaults') &&
      common.includes('offsetof(sh_iface_vtbl, resolve_prefab_defaults) == 0x168'),
      'model-and-scale resolution is pinned in the compacted interface vtable');
check(fs.readFileSync(path.join(root,'src','ui','webview','preview_standin.js'),'utf8').includes("model:'',scale:[1,1,1]"),
      'browser preview completes model-and-scale requests');
check(js.includes('var frame = grabFrame(doc);') && js.includes('entityFromJson(list[i], frame)') &&
      js.includes('var local = vec3(edit.spawnPosition,[0,0,0]), localAxes = orientationAxes(edit.spawnOrientation);') &&
      js.includes(': applyFrame(local, localAxes, frame || [[1,0,0],[0,1,0],[0,0,1]]);'),
      'the preview places stored transforms through the prefab grabAxis, as the paste does');
check(js.includes('color:nav.marked?NAVIGATION_COLOR:roleColor(role,className)') &&
      html.includes('<i class="pc-legend-dot navigation"></i>AI Navigation') &&
      /\.pc-legend-dot\.navigation\s*\{\s*background:\s*#5cb86b;/.test(css),
      'AI Navigation boxes are tinted and explained in the legend');
check(pfJs.includes('prefabTransform.countNavigationBoxes(doc)') && pfJs.includes("' AI Navigation boxes'"),
      'Prefab Details counts AI Navigation boxes beside the entity count');
check(js.includes("if (!info.scale && entity.role === 'blocker') updateEntityTransform(entity,BLOCKING_DEFAULT_SIZE,true)"),
      'an unresolved blocking decl keeps its 16/128/64 default instead of 1-unit slabs');
check(html.includes('d.result === 3') && host.includes('sh_prefab_grab_json_check(buf'),
      'Create refuses only an unusable frame');

/* Demons and player starts: role, model source and status text, run against the real viewport code
   with no DOM (no canvas, so no GL; the pure helpers are exported as `testing`). */
{
  const posted=[];
  const viewport=new Function('prefabTransform','document','window','requestAnimationFrame',
    'MutationObserver','getComputedStyle','post',js+'\nreturn prefabViewport;')(
    require(path.join(root,'src','ui','webview','prefab_transform.js')),
    {getElementById:()=>null,documentElement:{classList:{contains:()=>false}}},
    {addEventListener:()=>{}},()=>0,function(){this.observe=()=>{};},()=>({getPropertyValue:()=>''}),
    m=>posted.push(m));
  const t=viewport.testing;
  check(t && typeof t.entityRole==='function','viewport exports its pure helpers for tests');
  check(t.entityRole('idPlaceableSnapAIEncounter','snapmaps/placeablesnapaiencounter/imp',{})==='demon',
        'an imp encounter is a demon');
  check(t.entityRole('idSnapMapGameEntity_ComboStart','player/coop/player_start',{})==='player',
        'a player start is a player, not a generic prop');
  check(t.entityRole('idSnapMapGameEntity_Light','snapmaps/lights/user_point',{})==='system' &&
        t.entityRole('idSnapMapLogic_Counter','snapmaps/logic/count',{})==='logic' &&
        t.entityRole('idDynamicStamp','snapmaps/fx/decal',{})==='decal' &&
        t.entityRole('idProp2','snapmaps/props/new/crate01',{})==='prop',
        'lights, logic, decals and props keep their roles');
  check(t.roleColor('demon','')[0]>0.7 && t.roleColor('player','')[2]>0.6,'demons are red, players pink');
  check(html.includes('pc-legend-dot demon') && html.includes('pc-legend-dot player') &&
        /\.pc-legend-dot\.demon\s*\{\s*background:\s*#c76357;/.test(css) &&
        /\.pc-legend-dot\.player\s*\{\s*background:\s*#e07ab3;/.test(css),
        'the legend explains the demon and player tints');
  const frame=[[1,0,0],[0,1,0],[0,0,1]];
  const imp=t.entityFromJson({entityDef:{className:'idPlaceableSnapAIEncounter',
    inherit:'snapmaps/placeablesnapaiencounter/imp',state:{edit:{spawnPosition:{x:10,y:0,z:0}}}}},frame);
  const start=t.entityFromJson({entityDef:{className:'idSnapMapGameEntity_ComboStart',
    inherit:'player/coop/player_start',state:{edit:{}}}},frame);
  check(imp.model==='' && imp.resolveModel && start.resolveModel,
        'demons and player starts ask the backend for their model (the def names none)');
  check(Math.abs(imp.proxyMatrix[10]-96)<1e-4 && Math.abs(imp.proxyMatrix[14]-48)<1e-4,
        'an unresolved demon proxy is a 48x48x96 feet-origin box, not a 32-unit cube');
  check(t.modelUnavailable(imp),'an entity with no model is reported unavailable');
  posted.length=0;
  t.resolve([imp,start],'player/coop/player_start',
    {model:'zion/characters/humans/mp_male/player_snapeditor.md6',scale:null,size:[32,32,96],editorModel:true});
  check(start.model==='zion/characters/humans/mp_male/player_snapeditor.md6' && imp.model==='',
        'the resolved editor model goes to the entities of that inherit only');
  check(posted.some(m=>m.cmd==='requestPrefabMesh' && m.model===start.model),'the md6 is requested as a mesh');
  check(Math.abs(start.proxyMatrix[0]-32)<1e-4 && Math.abs(start.proxyMatrix[10]-96)<1e-4,
        'the palette row size sizes the player start box');
  check(!t.modelUnavailable(start),'a requested mesh is pending, not unavailable');
  check(t.statusText(3,0,0,0)==='Interactive preview' && t.statusText(3,0,1,0)==='1 model unavailable' &&
        t.statusText(3,0,2,0)==='2 models unavailable' && t.statusText(3,1,2,0)==='Loading installed geometry...' &&
        t.statusText(0,0,0,0)==='No renderable entities' &&
        /over the triangle budget/.test(t.statusText(3,0,0,1)),
        'the status names unavailable models instead of claiming an interactive preview');
  /* Module prefabs: each module where its saved origin and orientation put it, its entities in its space. */
  {
    const tx2 = require(path.join(root,'src','ui','webview','prefab_transform.js'));
    const bud = require(path.join(root,'src','ui','webview','prefab_budget.js'));
    const near3 = (a, b) => a.length === 3 && a.every((v, i) => Math.abs(v - b[i]) < 1e-4);
    const ROOM = 'maps/modules/ind_dlc/ind_totally_blank_room_4x.decl';
    const room = t.moduleFromInstance({name: ROOM, origin: [0, 0, 0], orientation: 2,
                                       bounds: {min: [-2560, -3840, 0], max: [2560, 1280, 3392]}});
    check(room.model === 'maps/modules/palettes/mega_blessed/ind_dlc/ind_totally_blank_room_4x.bmodel' && !room.guessedBox,
          'a module draws its palette model and keeps its saved box');
    /* The room's palette model spans x -2560..2560, y -1280..3840 in module space (measured from the installed file);
       orientation 2 turns that onto the box the editor saved for it. */
    const a = tx2.transformPoint(room.matrix, -2560, -1280, 0), b = tx2.transformPoint(room.matrix, 2560, 3840, 3344);
    check(Math.min(a[0], b[0]) === -2560 && Math.max(a[0], b[0]) === 2560 && Math.min(a[1], b[1]) === -3840 &&
          Math.max(a[1], b[1]) === 1280 && b[2] === 3344, 'orientation 2 places the model on its saved world box');
    check(near3(tx2.transformPoint(room.boxMatrix, .5, .5, .5), [2560, 1280, 3392]) &&
          near3(tx2.transformPoint(room.boxMatrix, -.5, -.5, -.5), [-2560, -3840, 0]), 'the stand-in box is the saved box');
    const bare = t.moduleFromInstance({name: '0_hall', origin: [512, 0, 64], orientation: 99});
    check(bare.model === '' && bare.guessedBox && near3(bare.box.slice(0, 3), [256, -256, 64]) && near3(bare.frame[0], [1, 0, 0]),
          'a name outside maps/modules/ has no model; no saved box stands in as 512 x 512 x 256 on its origin');
    /* Two modules and a global entity: a door cap at the first room's edge, a light in the second, a relay outside both. */
    const doc = {
      instances: [{moduleName: ROOM, origin: {x: 0, y: 0, z: 0}, orientation: 2, layerMask: 1},
                  {moduleName: 'maps/modules/ind_dlc/ind_hall.decl', origin: {x: 5120, y: 0, z: 0}, orientation: 1}],
      instanceEntities: {keyValues: [0, 1, 2, 3], values: [172, 180, 61]},
      entities: [
        {uniqueId: 172, entityDef: {className: 'idSnapMapCapEntity', inherit: 'snapmaps/visblockers/industrial/cap_04',
          state: {edit: {spawnPosition: {y: 3840}, spawnOrientation: {mat: {'mat[0]': {x: 0, y: 1}, 'mat[1]': {x: -1, y: 0}}}}}}},
        {uniqueId: 180, entityDef: {className: 'idProp2', inherit: 'snapmaps/props/new/crate01', state: {edit: {spawnPosition: {x: 100}}}}},
        {uniqueId: 61, entityDef: {className: 'idProp2', inherit: 'snapmaps/props/new/crate01', state: {edit: {spawnPosition: {x: 7, y: 7, z: 7}}}}}]};
    const scene = bud.moduleScene(doc);
    check(JSON.stringify(scene.entityModule) === '[0,1,-1]' && near3(scene.modules[1].origin, [5120, 0, 0]) && scene.modules[1].orientation === 1,
          'the module scene carries each instance\'s origin and orientation');
    const placed = scene.modules.map(m => t.moduleFromInstance(m));
    const ents = t.placeEntities(doc, {modules: scene.modules, entityModule: scene.entityModule, placed});
    check(near3(ents[0].position, [0, -3840, 0]) && near3(ents[0].axes[0], [0, -1, 0]),
          'the door cap stored at y 3840 in the turned room lands on its world edge, turned with it: ' + ents[0].position);
    check(near3(ents[1].position, [5120, 100, 0]) && near3(ents[1].axes[0], [0, 1, 0]),
          'an entity of the second module is placed by that module\'s origin and quarter turn: ' + ents[1].position);
    check(near3(ents[2].position, [7, 7, 7]), 'a global-group entity is not moved');
    const objects = t.placeEntities({entities: doc.entities}, null);
    check(near3(objects[0].position, [0, 3840, 0]), 'an object prefab still places through its grab frame only');
    /* Module models: a few at a time, each name once, in instance order; every one answered leaves nothing pending. */
    const names = [];
    for (let i = 0; i < 10; i++) names.push('maps/modules/palettes/mega_blessed/gen/m' + i + '.bmodel');
    posted.length = 0;
    const r = t.moduleRequests(names.concat(names.slice(0, 4)), true);
    const sent = posted.filter(m => m.cmd === 'requestPrefabMesh' && m.model).map(m => m.model);
    check(r.peak <= t.MODULE_IN_FLIGHT && r.pending === 0 && r.queued === 0 && sent.length === 10 &&
          new Set(sent).size === 10 && sent.join() === names.join(),
          'module models are asked for at most ' + t.MODULE_IN_FLIGHT + ' at a time, once each, in order');
    posted.length = 0;
    const held = t.moduleRequests(names, false);
    check(posted.filter(m => m.cmd === 'requestPrefabMesh' && m.model).length === t.MODULE_IN_FLIGHT &&
          held.pending === 10 && held.queued === 10 - t.MODULE_IN_FLIGHT, 'the rest wait, counted as pending, until one answers');
    check(t.statusText(0, 1, 0, 0, {count: 2, boxes: 0}) === 'Loading module geometry...' &&
          t.statusText(3, 0, 0, 0, {count: 2, boxes: 0}) === 'Interactive preview' &&
          t.statusText(0, 0, 0, 0, {count: 2, boxes: 1}) === 'Interactive preview - 1 module drawn as bounds' &&
          t.statusText(3, 0, 1, 0, {count: 2, boxes: 2}) === 'Interactive preview - 2 modules drawn as bounds, 1 model unavailable',
          'the status says when modules load and which stand in as their bounds');
  }
  check(host.includes('scale, 6);') && host.includes('SH_PREFAB_DEFAULT_EDITOR') &&
        host.includes('SH_PREFAB_DEFAULT_SIZE'),'the host asks for and forwards the palette row model and size');
  check(common.includes('#define SH_PREFAB_DEFAULT_EDITOR 0x4') && common.includes('#define SH_PREFAB_DEFAULT_SIZE  0x8'),
        'the editor-model and size bits are part of the shared ABI');
  check(iface.includes('sh_budget_table_row_model(') && iface.includes('sh_prefabpreview_editor_model('),
        'the backend reads the palette row model live, with the installed sedef as fallback');
}

if(failures){console.error('prefab_viewport_contract_test: '+failures+' failure(s)');process.exit(1);}
console.log('prefab_viewport_contract_test: OK');
