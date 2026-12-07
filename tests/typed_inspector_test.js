/* Unit tests for the shared typed-property inspector (typed_inspector.js),
 * decl sh_props parsing & surgical patching, and page wiring contracts. Pure ASCII. */
'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');

const webDir = path.join(__dirname, '..', 'src', 'ui', 'webview');
const inspector = require(path.join(webDir, 'typed_inspector.js'));
const SnapmapDecl = require(path.join(webDir, 'decl_language.js'));
const mockupHtml = fs.readFileSync(path.join(webDir, 'mockup.html'), 'utf8');
const entitiesJs = fs.readFileSync(path.join(webDir, 'entities_editor.js'), 'utf8');
const settingsJs = fs.readFileSync(path.join(webDir, 'settings_modal.js'), 'utf8');
const prefabsJs = fs.readFileSync(path.join(webDir, 'prefabs_tab.js'), 'utf8');

let passed = 0;
function test(name, fn) {
  try {
    fn();
    passed++;
  } catch (err) {
    console.error('[FAIL] ' + name + ': ' + (err && err.stack ? err.stack : err));
    process.exit(1);
  }
}

/* Lightweight stand-in DOM for exercising SnapmapTypedInspector.mount(). */
function createFakeDom() {
  function makeClassList(el) {
    return {
      add: function (c) {
        const list = (el.className || '').split(/\s+/).filter(Boolean);
        if (list.indexOf(c) < 0) list.push(c);
        el.className = list.join(' ');
      },
      remove: function (c) {
        el.className = (el.className || '').split(/\s+/).filter(x => x && x !== c).join(' ');
      },
      contains: function (c) {
        return (el.className || '').split(/\s+/).indexOf(c) >= 0;
      },
      toggle: function (c, force) {
        const on = force === undefined ? !this.contains(c) : !!force;
        if (on) this.add(c); else this.remove(c);
        return on;
      }
    };
  }
  function makeNode(tag) {
    const el = {
      tagName: tag.toUpperCase(),
      className: '',
      textContent: '',
      value: '',
      type: '',
      checked: false,
      disabled: false,
      placeholder: '',
      title: '',
      style: {},
      attrs: {},
      children: [],
      listeners: {},
      ownerDocument: null,
      setAttribute: function (k, v) { this.attrs[k] = String(v); },
      getAttribute: function (k) { return k in this.attrs ? this.attrs[k] : null; },
      appendChild: function (child) { this.children.push(child); return child; },
      addEventListener: function (ev, fn) { (this.listeners[ev] = this.listeners[ev] || []).push(fn); },
      dispatch: function (ev) { (this.listeners[ev] || []).forEach(fn => fn({ target: this })); },
      findAll: function (pred) {
        const out = [];
        (function walk(n) {
          for (const c of n.children) {
            if (pred(c)) out.push(c);
            walk(c);
          }
        }(this));
        return out;
      }
    };
    el.classList = makeClassList(el);
    Object.defineProperty(el, 'innerHTML', {
      get: function () { return ''; },
      set: function () { el.children = []; }
    });
    return el;
  }
  const doc = {
    createElement: function (tag) {
      const n = makeNode(tag);
      n.ownerDocument = doc;
      return n;
    }
  };
  return doc;
}

/* ---- 1. Decl sh_props parsing & surgical patching ---- */

const SAMPLE_DECL = [
  'edit = {',
  '\t// Keep this comment and sibling fields untouched',
  '\tonlyFireOnce = true;',
  '\tsh_props = {',
  '\t\tenabled = true;',
  '\t\tcount = 7;',
  '\t\tdamage = 42.5;',
  '\t\tlabel = "boss_wave \\"A\\"";',
  '\t\tmode = "hard";',
  '\t\toffset = {',
  '\t\t\tx = 1.5;',
  '\t\t\ty = -2;',
  '\t\t\tz = 64;',
  '\t\t}',
  '\t\ttint = {',
  '\t\t\tr = 0.25;',
  '\t\t\tg = 0.5;',
  '\t\t\tb = 1;',
  '\t\t\ta = 0.75;',
  '\t\t}',
  '\t\tassetPath = "sound/ui/click";',
  '\t}',
  '\t/* Trailing sibling must survive verbatim */',
  '\tspawnPosition = {',
  '\t\tx = 64;',
  '\t\ty = 256;',
  '\t\tz = 64;',
  '\t}',
  '}'
].join('\n');

test('extractShProps parses all 8 types and infers fields cleanly', () => {
  const res = inspector.declProps.extractShProps(SAMPLE_DECL, null);
  assert.strictEqual(res.active, true);
  assert.strictEqual(res.hasBlock, true);
  assert.strictEqual(res.fields.length, 8);
  assert.strictEqual(res.values.enabled, true);
  assert.strictEqual(res.values.count, 7);
  assert.strictEqual(res.values.damage, 42.5);
  assert.strictEqual(res.values.label, 'boss_wave "A"');
  assert.strictEqual(res.values.mode, 'hard');
  assert.deepStrictEqual(res.values.offset, { x: 1.5, y: -2, z: 64 });
  assert.deepStrictEqual(res.values.tint, { r: 0.25, g: 0.5, b: 1, a: 0.75 });
  assert.strictEqual(res.values.assetPath, 'sound/ui/click');
});

test('updateShPropKey updates every type while preserving all sibling keys and comments', () => {
  const schema = [
    { key: 'enabled', type: 'bool' },
    { key: 'count', type: 'int', min: 0, max: 50 },
    { key: 'damage', type: 'float', min: 0, max: 100 },
    { key: 'label', type: 'string' },
    { key: 'mode', type: 'enum', options: ['normal', 'hard', 'nightmare'] },
    { key: 'offset', type: 'vec3' },
    { key: 'tint', type: 'color' },
    { key: 'assetPath', type: 'decl', assetKind: 'sound' }
  ];
  let text = SAMPLE_DECL;
  text = inspector.declProps.updateShPropKey(text, 'enabled', false, schema[0]);
  text = inspector.declProps.updateShPropKey(text, 'count', 19, schema[1]);
  text = inspector.declProps.updateShPropKey(text, 'damage', 88.25, schema[2]);
  text = inspector.declProps.updateShPropKey(text, 'label', 'final\\wave', schema[3]);
  text = inspector.declProps.updateShPropKey(text, 'mode', 'nightmare', schema[4]);
  text = inspector.declProps.updateShPropKey(text, 'offset', { x: 10, y: 20, z: -5 }, schema[5]);
  text = inspector.declProps.updateShPropKey(text, 'tint', { r: 1, g: 0.1, b: 0.2, a: 0.5 }, schema[6]);
  text = inspector.declProps.updateShPropKey(text, 'assetPath', 'sound/doors/heavy', schema[7]);

  /* Sibling keys & comments preserved verbatim. */
  assert.ok(text.includes('// Keep this comment and sibling fields untouched'));
  assert.ok(text.includes('onlyFireOnce = true;'));
  assert.ok(text.includes('/* Trailing sibling must survive verbatim */'));
  assert.ok(text.includes('spawnPosition = {\n\t\tx = 64;\n\t\ty = 256;\n\t\tz = 64;\n\t}'));

  const reparsed = inspector.declProps.extractShProps(text, schema);
  assert.strictEqual(reparsed.values.enabled, false);
  assert.strictEqual(reparsed.values.count, 19);
  assert.strictEqual(reparsed.values.damage, 88.25);
  assert.strictEqual(reparsed.values.label, 'final\\wave');
  assert.strictEqual(reparsed.values.mode, 'nightmare');
  assert.deepStrictEqual(reparsed.values.offset, { x: 10, y: 20, z: -5 });
  assert.deepStrictEqual(reparsed.values.tint, { r: 1, g: 0.1, b: 0.2, a: 0.5 });
  assert.strictEqual(reparsed.values.assetPath, 'sound/doors/heavy');
});

test('sh_props insertion into existing edit block preserves onlyFireOnce and spawnPosition', () => {
  const bareRelay = 'edit = {\n\tonlyFireOnce = false;\n\tspawnPosition = { x = 1; y = 2; z = 3; }\n}';
  const schema = [
    { key: 'speed', type: 'float', defaultValue: 2.5 },
    { key: 'armed', type: 'bool', defaultValue: true }
  ];
  const initial = inspector.declProps.extractShProps(bareRelay, schema);
  assert.strictEqual(initial.active, true);
  assert.strictEqual(initial.hasBlock, false);
  assert.strictEqual(initial.values.speed, 2.5);
  assert.strictEqual(initial.values.armed, true);

  const patched = inspector.declProps.patchShProps(bareRelay, { speed: 4.25, armed: false }, schema);
  assert.ok(patched.includes('onlyFireOnce = false;'));
  assert.ok(patched.includes('spawnPosition = { x = 1; y = 2; z = 3; }'));
  const after = inspector.declProps.extractShProps(patched, schema);
  assert.strictEqual(after.hasBlock, true);
  assert.strictEqual(after.values.speed, 4.25);
  assert.strictEqual(after.values.armed, false);
});

test('sh_props without equals sign, entityDef wrapper, and tuple vec3/RGB color parse cleanly', () => {
  const altDecl = 'entityDef my_node {\n\tedit {\n\t\tsh_props {\n\t\t\tpos = (3, 4, 5);\n\t\t\tcol = { r = 0.5; g = 0.25; b = 0.75; }\n\t\t}\n\t}\n}';
  const ex = inspector.declProps.extractShProps(altDecl, null);
  assert.strictEqual(ex.active, true);
  assert.deepStrictEqual(ex.values.pos, { x: 3, y: 4, z: 5 });
  assert.deepStrictEqual(ex.values.col, { r: 0.5, g: 0.25, b: 0.75, a: 1 });
});

test('decl_language does not warn on sh_props inside edit', () => {
  const lang = SnapmapDecl.create({
    structs: {
      idSnapMapLogic_Relay: { p: null, f: { onlyFireOnce: 'b', spawnPosition: 'S:idVec3' } },
      idVec3: { p: null, f: { x: 'n:float', y: 'n:float', z: 'n:float' } }
    },
    enums: {},
    aliases: []
  });
  const toks = lang.tokenize(SAMPLE_DECL);
  const parsed = lang.parse(toks);
  lang.checkSchema(parsed.rootEntries, 'idSnapMapLogic_Relay', parsed.diags);
  const bad = parsed.diags.filter(d => d.msg.indexOf('sh_props') >= 0);
  assert.strictEqual(bad.length, 0, 'sh_props must not trigger unknown-field warnings');
});

/* ---- 2. Shared inspector model: validation, clamping, reset, dirty tracking ---- */

const ALL_EIGHT_FIELDS = [
  { key: 'flag', label: 'Enabled', type: 'bool', defaultValue: false },
  { key: 'count', label: 'Count', type: 'int', min: 1, max: 10, step: 1, defaultValue: 5 },
  { key: 'scale', label: 'Scale', type: 'float', min: 0.5, max: 4.0, step: 0.25, defaultValue: 1.0 },
  { key: 'title', label: 'Title', type: 'string', defaultValue: 'Default' },
  { key: 'mode', label: 'Mode', type: 'enum', options: [{ value: 'a', label: 'Alpha' }, { value: 'b', label: 'Beta' }], defaultValue: 'a' },
  { key: 'offset', label: 'Offset', type: 'vec3', defaultValue: { x: 0, y: 0, z: 0 } },
  { key: 'tint', label: 'Tint', type: 'color', defaultValue: { r: 1, g: 1, b: 1, a: 1 } },
  { key: 'mat', label: 'Material', type: 'decl', assetKind: 'material', defaultValue: '' }
];

test('model validates, clamps, tracks dirty, resets, reverts, and commits all 8 types', () => {
  const model = inspector.createModel(ALL_EIGHT_FIELDS, { count: 5, scale: 1.0 });
  assert.strictEqual(model.isDirty(), false);
  assert.strictEqual(model.isFieldAtDefault('count'), true);

  /* Rejection when clamp:false */
  assert.strictEqual(model.setValue('count', '3.5', { clamp: false }).ok, false);
  assert.strictEqual(model.setValue('count', '99', { clamp: false }).ok, false);
  assert.strictEqual(model.hasErrors(), true);
  assert.strictEqual(model.setValue('mode', 'invalid').ok, false);
  assert.strictEqual(model.setValue('tint', { r: 2, g: 0, b: 0, a: 1 }, { clamp: false }).ok, false);
  assert.strictEqual(model.setValue('offset', { x: 'abc', y: 0, z: 0 }).ok, false);

  /* Clamping when clamp:true */
  const clampedInt = model.setValue('count', 99, { clamp: true });
  assert.strictEqual(clampedInt.ok, true);
  assert.strictEqual(clampedInt.clamped, true);
  assert.strictEqual(clampedInt.value, 10);
  const clampedFloat = model.setValue('scale', 0.1, { clamp: true });
  assert.strictEqual(clampedFloat.ok, true);
  assert.strictEqual(clampedFloat.value, 0.5);
  const clampedCol = model.setValue('tint', { r: 1.5, g: -0.2, b: 0.5, a: 0.8 }, { clamp: true });
  assert.strictEqual(clampedCol.ok, true);
  assert.deepStrictEqual(clampedCol.value, { r: 1, g: 0, b: 0.5, a: 0.8 });

  assert.strictEqual(model.setValue('flag', true).ok, true);
  assert.strictEqual(model.setValue('title', 'Boss Arena').ok, true);
  assert.strictEqual(model.setValue('mode', 'b').ok, true);
  assert.strictEqual(model.setValue('offset', { x: 1, y: 2, z: 3 }).ok, true);
  assert.strictEqual(model.setValue('mat', 'textures/sky/mars').ok, true);

  assert.strictEqual(model.isDirty(), true);
  assert.strictEqual(model.getDirtyKeys().length, 8);

  /* Single-field reset */
  model.resetField('count');
  assert.strictEqual(model.getValue('count'), 5);
  assert.strictEqual(model.isFieldAtDefault('count'), true);
  assert.strictEqual(model.isFieldDirty('count'), false);

  /* Commit clears dirty without changing values */
  model.commit();
  assert.strictEqual(model.isDirty(), false);
  assert.strictEqual(model.getValue('mode'), 'b');

  /* Reset all marks dirty vs committed base, then revert restores committed base */
  const resetCount = model.resetAll();
  assert.ok(resetCount >= 7);
  assert.strictEqual(model.isDirty(), true);
  assert.strictEqual(model.getValue('mode'), 'a');
  model.revert();
  assert.strictEqual(model.isDirty(), false);
  assert.strictEqual(model.getValue('mode'), 'b');
});

test('DOM mount renders all 8 controls, handles edits, sliders, color swatch, and Reset button', () => {
  const doc = createFakeDom();
  const host = doc.createElement('div');
  const changes = [];
  const dirtyEvents = [];
  const view = inspector.mount(host, {
    document: doc,
    fields: ALL_EIGHT_FIELDS,
    values: { flag: false, count: 5, scale: 1.0, title: 'Default', mode: 'a', offset: { x: 0, y: 0, z: 0 }, tint: { r: 1, g: 1, b: 1, a: 1 }, mat: '' },
    onChange: (k, v) => changes.push([k, v]),
    onDirtyChange: d => dirtyEvents.push(d)
  });

  const rows = host.findAll(n => n.classList.contains('ti-row'));
  assert.strictEqual(rows.length, 8);
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-toggle-input')).length, 1);
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-slider')).length, 2);
  assert.strictEqual(host.findAll(n => n.tagName === 'SELECT').length, 1);
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-color-swatch')).length, 1);
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-kind-badge')).length, 1);

  /* Toggle bool */
  const toggle = host.findAll(n => n.classList.contains('ti-toggle-input'))[0];
  toggle.checked = true;
  toggle.dispatch('change');
  assert.strictEqual(view.getModel().getValue('flag'), true);
  assert.strictEqual(view.getModel().isDirty(), true);

  /* Move int slider */
  const intSlider = host.findAll(n => n.classList.contains('ti-slider'))[0];
  intSlider.value = '8';
  intSlider.dispatch('input');
  assert.strictEqual(view.getModel().getValue('count'), 8);

  /* Click Reset button on count row */
  const countRow = rows.find(r => r.getAttribute('data-ti-key') === 'count');
  const resetBtn = countRow.findAll(n => n.classList.contains('ti-reset-btn'))[0];
  assert.strictEqual(resetBtn.disabled, false);
  resetBtn.dispatch('click');
  assert.strictEqual(view.getModel().getValue('count'), 5);
  assert.strictEqual(resetBtn.disabled, true);

  /* Change color swatch */
  const swatch = host.findAll(n => n.classList.contains('ti-color-swatch'))[0];
  swatch.value = '#336699';
  swatch.dispatch('input');
  const col = view.getModel().getValue('tint');
  assert.ok(Math.abs(col.r - 0.2) < 0.01 && Math.abs(col.g - 0.4) < 0.01 && Math.abs(col.b - 0.6) < 0.01 && col.a === 1);

  assert.ok(changes.length >= 4);
  assert.strictEqual(dirtyEvents[0], true);
});

/* ---- 3. Backward compatibility with legacy boolean map/editor settings ---- */

test('legacy boolean settings without explicit type work seamlessly', () => {
  const legacy = [
    { key: 'mod/night', label: 'Night Mode', default: true },
    { key: 'mod/guides', label: 'Guides' }
  ];
  const model = inspector.createModel(legacy, { 'mod/night': false });
  assert.strictEqual(model.getField('mod/night').type, 'bool');
  assert.strictEqual(model.getField('mod/night').defaultValue, true);
  assert.strictEqual(model.getValue('mod/night'), false);
  assert.strictEqual(model.isFieldAtDefault('mod/night'), false);
  assert.strictEqual(model.getField('mod/guides').type, 'bool');
  assert.strictEqual(model.getValue('mod/guides'), false);
  assert.strictEqual(model.isFieldAtDefault('mod/guides'), true);
});

/* ---- 4. Page wiring contract ---- */

test('mockup.html wires the ONE shared inspector into Entities tab and Settings modal', () => {
  assert.ok(mockupHtml.includes('<script src="typed_inspector.js"></script>'));
  assert.ok(mockupHtml.includes('id="entityPropsSection"'));
  assert.ok(mockupHtml.includes('id="entityPropsHost"'));
  assert.ok(!mockupHtml.includes('id="tab-settings"'), 'Settings opens as a modal from the menubar, not a workspace tab');
  assert.ok(mockupHtml.includes('id="menuSettingsBtn"'));
  assert.ok(mockupHtml.includes('id="settingsModal"'));
  assert.ok(mockupHtml.includes('id="mapSettingsHost"'));
  assert.ok(mockupHtml.includes('id="editorSettingsHost"'));
  const pageWiring = mockupHtml + '\n' + entitiesJs + '\n' + settingsJs + '\n' + prefabsJs;
  assert.ok(pageWiring.includes('SnapmapTypedInspector.declProps.updateShPropKey'));
  assert.ok(pageWiring.includes('SnapmapTypedInspector.declProps.extractShProps'));
  assert.strictEqual((pageWiring.match(/SnapmapTypedInspector\.mount\(/g) || []).length, 4,
    'Entities sh_props, Map Settings, Editor Settings, and Mods Settings all mount the shared inspector');
  assert.ok(mockupHtml.includes('id="modsSettingsHost"'), 'the Mods category has its own inspector host');
  const settingsModal = mockupHtml.slice(mockupHtml.indexOf('id="settingsModal"'), mockupHtml.indexOf('id="pubKeyModal"'));
  assert.ok(!settingsModal.includes('pane-splitter'), 'Settings modal preserves the 4-splitter contract');
  assert.ok(settingsModal.includes('data-settings-section="editor"'));
  assert.ok(settingsModal.includes('data-settings-section="map"'));
  assert.ok(settingsModal.includes('data-settings-section="rawmaps"'));
  assert.ok(settingsModal.includes('data-settings-section="publishing"'));
  assert.ok(settingsModal.includes('data-settings-section="mods"'));
  /* the nav order: Editor, Map, Mods, Workshop & Publishing, Rawmaps */
  const navOrder = (settingsModal.match(/class="settings-nav-item[^"]*"[^>]*data-settings-section="(\w+)"/g) || [])
    .map(t => t.match(/data-settings-section="(\w+)"/)[1]);
  assert.deepStrictEqual(navOrder, ['editor', 'map', 'mods', 'publishing', 'rawmaps']);
  assert.ok(!settingsModal.includes('id="editorSettingsBadge"'), 'no category count badge on Editor settings');
  assert.ok(!settingsModal.includes('id="mapSettingsBadge"'), 'no category count badge on Map settings');
  assert.ok(pageWiring.includes("'__map.render_unlocked'"), 'Map settings include Unlock View Distance');
  assert.ok(pageWiring.includes("'__map.bounds_unlocked'"), 'Map settings include Unlock Map Bounds');
  assert.ok(mockupHtml.includes('id="entSubtabsBar"'), 'Entity State renders 3-way subtab bar');
  assert.ok(mockupHtml.includes('id="entTabBtnDecl"') && mockupHtml.includes('id="entTabBtnProps"') && mockupHtml.includes('id="entTabBtnDesc"'),
    'Entity State includes Declaration, Properties, and Description tabs');
  assert.ok(mockupHtml.includes('id="entityPropsEmpty"'), 'Properties tab has a clean empty state');
  assert.ok(mockupHtml.includes('id="descEmpty"'), 'Description tab has a clean empty state');
  assert.ok(mockupHtml.includes('Discard unsaved changes to this entity'), 'Entities Revert button carries a tooltip');
  assert.ok(pageWiring.includes('Export this prefab and its mod content as a ZIP'), 'Prefabs Export button carries a tooltip');
  // normalizeField accepts sdk_logic_node's `name` + `description` schema shape directly.
  const norm = inspector.normalizeField({ name: 'speed', label: 'Speed', description: 'Voice speed', type: 'int', default: 0, min: -10, max: 10 });
  assert.strictEqual(norm.key, 'speed');
  assert.strictEqual(norm.description, 'Voice speed');
});

test('settings layout hides per-row Reset buttons, groups cards, and renders 2-option enums as segmented controls', () => {
  const doc = createFakeDom();
  const host = doc.createElement('div');
  const fields = [
    {
      key: 'theme',
      label: 'Appearance',
      description: 'Color theme.',
      group: 'Window',
      type: 'enum',
      options: [{ value: 'light', label: 'Light' }, { value: 'dark', label: 'Dark' }],
      defaultValue: 'light'
    },
    {
      key: 'navmesh.enabled',
      label: 'Custom navigation',
      group: 'Navigation',
      type: 'bool',
      defaultValue: true
    }
  ];
  const view = inspector.mount(host, {
    document: doc,
    fields,
    values: { theme: 'light', 'navmesh.enabled': true },
    layout: 'settings',
    showReset: false
  });
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-reset-btn')).length, 0, 'no per-row Reset buttons');
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-group-card')).length, 2, 'one grouped card per section');
  assert.strictEqual(host.findAll(n => n.classList.contains('ti-toggle-text')).length, 0, 'clean pill switch without On/Off text');
  const segBtns = host.findAll(n => n.classList.contains('ti-seg-btn'));
  assert.strictEqual(segBtns.length, 2, '2-option enum renders segmented pill buttons');
  segBtns[1].dispatch('click');
  assert.strictEqual(view.getModel().getValue('theme'), 'dark');
  assert.strictEqual(segBtns[1].getAttribute('aria-pressed'), 'true');
  assert.strictEqual(segBtns[0].getAttribute('aria-pressed'), 'false');
});

test('onErrorChange and onStateChange fire on invalid input and when fixed back to original value', () => {
  const doc = createFakeDom();
  const host = doc.createElement('div');
  const errEvents = [];
  const stateEvents = [];
  const view = inspector.mount(host, {
    document: doc,
    fields: [
      { key: 'flag', label: 'Flag', type: 'bool', defaultValue: false },
      { key: 'count', label: 'Count', type: 'int', min: 1, max: 10, defaultValue: 5 }
    ],
    values: { flag: false, count: 5 },
    onErrorChange: (hasErr) => errEvents.push(hasErr),
    onStateChange: (st) => stateEvents.push(st)
  });

  /* Dirty one field first so model.isDirty() stays true throughout. */
  const toggle = host.findAll(n => n.classList.contains('ti-toggle-input'))[0];
  toggle.checked = true;
  toggle.dispatch('change');
  assert.strictEqual(view.getModel().isDirty(), true);
  assert.strictEqual(view.getModel().hasErrors(), false);

  /* Enter an invalid number in count: res.ok === false, error transitions false -> true. */
  const numInput = host.findAll(n => n.classList.contains('ti-num'))[0];
  numInput.value = '999';
  numInput.dispatch('input');
  assert.strictEqual(view.getModel().hasErrors(), true);
  assert.deepStrictEqual(errEvents, [true]);

  /* Fix count back to its original value (5): res.changed === false, error transitions true -> false. */
  numInput.value = '5';
  numInput.dispatch('input');
  assert.strictEqual(view.getModel().hasErrors(), false);
  assert.deepStrictEqual(errEvents, [true, false]);
  assert.deepStrictEqual(stateEvents.slice(-2), [
    { dirty: true, hasErrors: true },
    { dirty: true, hasErrors: false }
  ]);
});

console.log('typed_inspector_test: ' + passed + ' test(s) passed');
