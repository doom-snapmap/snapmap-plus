/* Asset Workbench stage registry and controller (Assets tab, center stage + inspector drawer).
   A stage is the interactive view of one selected asset: the toolbar controls, the canvas in the
   middle, an optional transport bar under it, its own sections in the inspector drawer and, when it
   needs one, its own sticky footer. Stages register here by id; the page's controller picks the
   stage for each selection, mounts it, forwards backend messages to it and unmounts it again.
   Built in: the 'decl' fallback stage (syntax-highlighted declaration text, hex for binary rows).
   Each asset_stage_<id>.js file registers its own stage; see STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII; browser global + CommonJS test export. */
var assetsWorkbench = (function () {
  'use strict';
  var stages = [];            // {id, spec, order}
  var order = 0;
  var DECL_HIGHLIGHT_MAX = 262144;   // characters; longer text is shown plain so the page stays responsive
  var HEX_BYTES = 256;

  /* A selection can outlive focus, for example after dragging through highlighted tokens.
     Give text controls and the editable declaration editor their own native shortcuts. */
  function selectDeclaration(ev, doc) {
    if (ev.defaultPrevented || !(ev.ctrlKey || ev.metaKey) || ev.altKey || ev.shiftKey ||
        (ev.key !== 'a' && ev.key !== 'A')) return;
    var target = ev.target;
    if (target && (target.isContentEditable || (target.closest && target.closest('input, textarea, select')))) return;
    var sel = doc.getSelection();
    if (!sel) return;
    var pane = target && target.closest && target.closest('pre.ab-decl-text');
    if (!pane && sel.rangeCount && !sel.isCollapsed) {
      var node = sel.getRangeAt(0).commonAncestorContainer;
      if (node.nodeType !== 1) node = node.parentElement;
      pane = node && node.closest('pre.ab-decl-text');
    }
    if (!pane || !pane.getClientRects().length) return;
    ev.preventDefault();
    var range = doc.createRange();
    range.selectNodeContents(pane);
    sel.removeAllRanges();
    sel.addRange(range);
  }

  if (typeof document !== 'undefined' && document.addEventListener)
    document.addEventListener('keydown', function (ev) { selectDeclaration(ev, document); }, true);

  function esc(s) {
    return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  }

  /* Register (or replace) a stage. spec: types:[...] or matches(type, path, ctx); mountStage(canvas,
     transport, ctx); optional title, badge, renderToolbar, unmount, onResize, renderInspector,
     renderFooter, onBackendMessage, related, priority (default 10; built-ins use 0), transport. */
  function registerStage(id, spec) {
    if (typeof id !== 'string' || !/^[a-z][a-z0-9_-]*$/.test(id)) throw new Error('A stage id is lower-case letters, digits, - or _: ' + id);
    if (!spec || typeof spec !== 'object') throw new Error('Stage ' + id + ' needs a spec object');
    if (typeof spec.mountStage !== 'function') throw new Error('Stage ' + id + ' needs mountStage(canvasHost, transportHost, ctx)');
    if (!spec.fallback && !Array.isArray(spec.types) && typeof spec.matches !== 'function')
      throw new Error('Stage ' + id + ' needs types:[...] or matches(type, path, ctx)');
    unregisterStage(id);
    stages.push({id: id, spec: spec, order: ++order});
    return id;
  }
  function unregisterStage(id) {
    for (var i = 0; i < stages.length; i++) if (stages[i].id === id) { stages.splice(i, 1); return true; }
    return false;
  }
  // Render a referenced asset inside its owner's stage. The owner keeps
  // selection, placement and export. All requests share its lifetime.
  function embeddedStage(ctx, id, type, kind, path) {
    var stage = getStage(id);
    if (!stage) return null;
    var child = Object.create(ctx);
    child.embedded = true; child.stageId = id; child.type = type; child.path = path;
    child.kind = child.assetKind = kind;
    child.request = function (op, params, done) {
      return ctx.request(op, Object.assign({}, params, {stage:id, name:path, assetKind:kind}), done);
    };
    return {stage:stage, ctx:child};
  }
  function getStage(id) {
    for (var i = 0; i < stages.length; i++) if (stages[i].id === id) return stages[i].spec;
    return null;
  }
  function listStages() { return stages.map(function (s) { return s.id; }); }

  function priorityOf(s) { return typeof s.spec.priority === 'number' ? s.spec.priority : 10; }
  function stageMatches(s, type, path, ctx) {
    if (s.spec.fallback) return false;
    if (Array.isArray(s.spec.types) && s.spec.types.indexOf(type) < 0) return false;
    if (typeof s.spec.matches === 'function') {
      try { return !!s.spec.matches(type, path, ctx); } catch (e) { return false; }
    }
    return true;
  }
  /* The stage for a selection: the highest priority match, the latest registered among equals, else
     the fallback stage. */
  function pickStage(type, path, ctx) {
    var best = null, fallback = null;
    for (var i = 0; i < stages.length; i++) {
      var s = stages[i];
      if (s.spec.fallback) { if (!fallback || s.order > fallback.order) fallback = s; continue; }
      if (!stageMatches(s, type, path, ctx)) continue;
      if (!best || priorityOf(s) > priorityOf(best) || (priorityOf(s) === priorityOf(best) && s.order > best.order)) best = s;
    }
    var chosen = best || fallback;
    return chosen ? chosen.id : null;
  }

  function call(stage, name, args, onError) {
    var fn = stage && stage[name];
    if (typeof fn !== 'function') return undefined;
    try { return fn.apply(stage, args); }
    catch (e) { if (onError) onError(name, e); return undefined; }
  }

  /* One controller per Workbench (the Assets tab). opts.hosts: toolbar, canvas, transport, inspector,
     footer (elements); opts.helpers: the page's ctx helpers (post, copy, jumpToAsset, getTarget,
     getApplyState, setApplyState, renderIdentity, renderDefaultFooter, iconSvg, toast, highlight);
     opts.onChange(info) is told the stage title, badge and id after every mount; opts.extendContext(ctx)
     may add page-private helpers to each stage's ctx; opts.refreshInspector() re-renders the drawer.
     helpers.setApplyState(state) is told when a stage changes the Apply state (not on unmount, which
     clears it silently). */
  function createWorkbench(opts) {
    var hosts = opts.hosts, helpers = opts.helpers || {};
    var active = null;        // {id, stage, ctx, key, generation}
    var generation = 0, nextRequest = 0;
    var pending = {};         // request id -> {generation, cb}
    var applyState = {};
    var prefs = {};           // persistent per-workbench stage/family preferences

    function getPref(key, fallback) {
      return Object.prototype.hasOwnProperty.call(prefs, key) ? prefs[key] : fallback;
    }
    function setPref(key, value) {
      if (prefs[key] === value) return;
      prefs[key] = value;
      if (helpers.savePrefs) helpers.savePrefs(Object.assign({}, prefs));
    }
    function loadPrefs(obj) {
      if (!obj || typeof obj !== 'object' || Array.isArray(obj)) return;
      Object.keys(obj).forEach(function (k) {
        if (!Object.prototype.hasOwnProperty.call(prefs, k)) prefs[k] = obj[k];
      });
    }
    function getPrefs() { return Object.assign({}, prefs); }

    function report(name, e) {
      var msg = (e && e.message) ? e.message : String(e);
      if (typeof console !== 'undefined' && console.error) console.error('Workbench stage ' + (active ? active.id : '?') + ' ' + name + ': ' + msg);
      if (name === 'mountStage' && hosts.canvas)
        hosts.canvas.innerHTML = '<div class="ab-stage-empty"><strong>This view could not open.</strong><p>' + esc(msg) + '</p></div>';
    }
    function setTransport(on) {
      if (!hosts.transport) return;
      hosts.transport.hidden = !on;
      if (!on) hosts.transport.innerHTML = '';
    }
    function makeCtx(sel, id, gen) {
      var ctx = {
        stageId: id, type: sel.type, path: sel.path, kind: sel.kind, assetKind: sel.assetKind,
        source: sel.source, label: sel.label, typeLabel: sel.typeLabel,
        alive: function () { return !!active && active.generation === gen; },
        post: function (msg) { if (ctx.alive() && helpers.post) helpers.post(msg); },
        /* Ask the backend's Workbench slot: op 'declText', 'inspect' or 'stages'. params: action, args
           (an object), stage (defaults to this stage), assetKind and name (default: the selection).
           cb(result) receives {ok, data} or {ok:false, error} only while this stage is still mounted. */
        request: function (op, params, cb) {
          if (!ctx.alive() || !helpers.post) return 0;
          params = params || {};
          var id = ++nextRequest;
          pending[id] = {generation: gen, cb: cb};
          helpers.post({cmd: 'assetRequest', id: id, op: op,
            assetKind: params.assetKind !== undefined ? params.assetKind : sel.assetKind,
            name: params.name !== undefined ? params.name : sel.path,
            stage: params.stage !== undefined ? params.stage : (op === 'inspect' ? ctx.stageId : ''),
            action: params.action || '', args: params.args ? JSON.stringify(params.args) : ''});
          return id;
        },
        copy: function (text) { if (helpers.copy) helpers.copy(text); },
        jumpToAsset: function (type, path) { if (helpers.jumpToAsset) helpers.jumpToAsset(type, path); },
        getTarget: function () { return helpers.getTarget ? helpers.getTarget() : null; },
        getApplyState: function () { return Object.assign({}, applyState); },
        setApplyState: function (patch) {
          if (!ctx.alive() || !patch) return;
          Object.keys(patch).forEach(function (k) { applyState[k] = patch[k]; });
          if (helpers.setApplyState) helpers.setApplyState(Object.assign({}, applyState));
        },
        renderIdentity: function () { return helpers.renderIdentity ? helpers.renderIdentity() : ''; },
        renderDefaultFooter: function () { return helpers.renderDefaultFooter ? helpers.renderDefaultFooter() : ''; },
        renderPlaceCard: function () { return helpers.renderPlaceCard ? helpers.renderPlaceCard() : ''; },
        iconSvg: function (name) { return helpers.iconSvg ? helpers.iconSvg(name) : ''; },
        toast: function (msg, kind) { if (helpers.toast) helpers.toast(msg, kind); },
        highlight: function (text) { return helpers.highlight ? helpers.highlight(text) : esc(text); },
        esc: esc,
        showTransport: function (on) { if (ctx.alive()) setTransport(!!on); },
        refreshInspector: function () { if (ctx.alive() && opts.refreshInspector) opts.refreshInspector(); },
        /* Re-read title() and badge() after the stage learned something (a decode finished). */
        refreshHeader: function () { if (ctx.alive() && opts.onChange) opts.onChange(info()); },
        getPref: getPref,
        setPref: setPref
      };
      if (opts.extendContext) opts.extendContext(ctx);
      return ctx;
    }
    function unmount() {
      if (!active) return;
      var was = active;
      /* Release native resources while this selection can still post a request. */
      call(was.stage, 'beforeUnmount', [was.ctx], report);
      active = null;
      call(was.stage, 'unmount', [was.ctx], report);
      pending = {};
      applyState = {};
      if (hosts.toolbar) hosts.toolbar.innerHTML = '';
      if (hosts.canvas) hosts.canvas.innerHTML = '';
      setTransport(false);
    }
    function info() {
      if (!active) return {id: null, title: '', badge: ''};
      var title = active.stage.title;
      var badge = active.stage.badge;
      title = typeof title === 'function' ? call(active.stage, 'title', [active.ctx], report) : title;
      badge = typeof badge === 'function' ? call(active.stage, 'badge', [active.ctx], report) : badge;
      return {id: active.id, title: title || '', badge: badge || ''};
    }
    /* Show a selection ({type, path, kind, assetKind, source, label, typeLabel}) or nothing (null).
       The same selection on the same stage stays mounted; returns true when the stage changed. */
    function show(sel, empty) {
      var key = sel ? JSON.stringify([sel.type, sel.path, sel.assetKind]) : '';
      var id = sel ? pickStage(sel.type, sel.path, sel) : null;
      if (active && key === active.key && id === active.id) return false;
      unmount();
      if (!sel || !id) {
        if (hosts.canvas) hosts.canvas.innerHTML = empty || '';
        if (opts.onChange) opts.onChange(info());
        return true;
      }
      var gen = ++generation;
      var stage = getStage(id);
      active = {id: id, stage: stage, key: key, generation: gen, ctx: null};
      active.ctx = makeCtx(sel, id, gen);
      setTransport(stage.transport === true);
      if (hosts.toolbar) call(stage, 'renderToolbar', [hosts.toolbar, active.ctx], report);
      call(stage, 'mountStage', [hosts.canvas, hosts.transport, active.ctx], report);
      if (opts.onChange) opts.onChange(info());
      return true;
    }
    /* The stage's own inspector sections and footer; the page calls this after its own cards. */
    function renderInspector(sectionHost, footHost) {
      if (!active) return false;
      if (sectionHost) {
        sectionHost.innerHTML = '';
        call(active.stage, 'renderInspector', [sectionHost, active.ctx], report);
      }
      if (footHost && typeof active.stage.renderFooter === 'function') {
        call(active.stage, 'renderFooter', [footHost, active.ctx], report);
        return true;
      }
      return false;
    }
    function related() {
      if (!active || typeof active.stage.related !== 'function') return [];
      var list = call(active.stage, 'related', [active.ctx], report);
      return Array.isArray(list) ? list : [];
    }
    function copyItems() {
      if (!active || typeof active.stage.copyItems !== 'function') return null;
      var list = call(active.stage, 'copyItems', [active.ctx], report);
      return Array.isArray(list) && list.length ? list : null;
    }
    function placesOwnCard() {
      return !!(active && active.stage && active.stage.inlinePlaceCard);
    }
    /* Every backend message. assetResult answers this Workbench's requests; the rest go to the stage. */
    function dispatch(msg) {
      if (!msg) return;
      if (msg.kind === 'assetResult') {
        var p = pending[msg.id];
        if (!p) return;
        delete pending[msg.id];
        if (!active || p.generation !== active.generation || typeof p.cb !== 'function') return;
        if (msg.op === 'explore' && msg.encoded && msg.data) msg.data.encoded = msg.encoded;
        try { p.cb({ok: !!msg.ok, op: msg.op, data: msg.data, error: msg.error || ''}); }
        catch (e) { report('request callback', e); }
        return;
      }
      if (active) call(active.stage, 'onBackendMessage', [msg, active.ctx], report);
    }
    function resize() { if (active) call(active.stage, 'onResize', [active.ctx], report); }
    function current() { return active ? {id: active.id, type: active.ctx.type, path: active.ctx.path} : null; }
    function getApplyState() { return Object.assign({}, applyState); }
    return {show: show, renderInspector: renderInspector, related: related, copyItems: copyItems, placesOwnCard: placesOwnCard, dispatch: dispatch,
      resize: resize, current: current, info: info, unmount: unmount, getApplyState: getApplyState,
      getPref: getPref, setPref: setPref, loadPrefs: loadPrefs, getPrefs: getPrefs};
  }

  /* ---- The fallback stage: the declaration as text, or a hex view when the row is binary. ---- */
  function hexDump(hex, offset) {
    var out = '', bytes = String(hex || '').match(/../g) || [];
    for (var row = 0; row < bytes.length; row += 16) {
      var line = bytes.slice(row, row + 16), ascii = '';
      for (var i = 0; i < line.length; i++) {
        var c = parseInt(line[i], 16);
        ascii += c >= 32 && c < 127 ? String.fromCharCode(c) : '.';
      }
      var at = ('00000000' + (offset + row).toString(16)).slice(-8);
      out += at + '  ' + (line.join(' ') + new Array(16 - line.length + 1).join('   ')) + '  ' + ascii + '\n';
    }
    return out;
  }
  function formatBytes(n) {
    if (typeof n !== 'number' || !isFinite(n)) return '';
    if (n < 1024) return n + ' bytes';
    if (n < 1048576) return (n / 1024).toFixed(1) + ' KB';
    return (n / 1048576).toFixed(1) + ' MB';
  }
  function numberedDecl(text, body) {
    var lines = Math.max(1, text.split('\n').length - (/\n$/.test(text) ? 1 : 0));
    var gutter = '';
    for (var i = 1; i <= lines; i++) gutter += i + '\n';
    return '<div class="ab-decl" role="region" aria-label="Declaration text">'
      + '<div class="ce-gutter"><pre class="ab-decl-gutter" aria-hidden="true">' + gutter + '</pre></div>'
      + '<pre class="ab-decl-text" tabindex="0">' + body + '</pre></div>';
  }
  function bindDeclScroll(host) {
    var text = host.querySelector && host.querySelector('.ce-gutter + .ab-decl-text');
    if (!text) return;
    var gutter = text.previousElementSibling;
    function sync() {
      gutter.firstElementChild.style.transform = 'translateY(' + (-text.scrollTop) + 'px)';
    }
    text.addEventListener('scroll', sync);
    if (typeof ResizeObserver === 'function') new ResizeObserver(function () {
      gutter.style.setProperty('--ce-scroll-height', (text.offsetHeight - text.clientHeight) + 'px');
      sync();
    }).observe(text);
  }
  function renderDecl(canvas, ctx, data) {
    var text = String(data.text || '');
    canvas.innerHTML = numberedDecl(text, text.length <= DECL_HIGHLIGHT_MAX ? ctx.highlight(text) : esc(text));
    bindDeclScroll(canvas);
  }
  var declStage = {
    fallback: true,
    priority: 0,
    title: function () { return 'Declaration'; },
    badge: function (ctx) { return ctx.declInfo ? ctx.declInfo : ''; },
    renderToolbar: function (el, ctx) {
      el.innerHTML = '<button type="button" class="btn tl-tool" data-ab-stage="copyText" disabled title="Copy the declaration text">Copy text</button>'
        + '<span class="ab-tool-note" data-ab-stage="note"></span>';
      ctx.declUi = {copy: el.querySelector('[data-ab-stage="copyText"]'), note: el.querySelector('[data-ab-stage="note"]')};
      if (ctx.declUi.copy) ctx.declUi.copy.addEventListener('click', function () {
        if (ctx.declText !== undefined) ctx.copy(ctx.declText);
      });
    },
    mountStage: function (canvas, transport, ctx) {
      canvas.innerHTML = '<div class="ab-stage-empty"><p>Reading the declaration...</p></div>';
      ctx.request('declText', {}, function (res) {
        var ui = ctx.declUi || {}, note = ui.note, copyBtn = ui.copy;
        if (!res.ok) {
          canvas.innerHTML = '<div class="ab-stage-empty"><strong>No text view</strong><p>' + esc(res.error) + '</p></div>';
          return;
        }
        var d = res.data || {};
        ctx.declInfo = (d.source === 'campaign' ? 'Campaign' : d.source === 'loose' ? 'Game folder' : 'SnapMap')
          + (d.patched ? ', patched' : '');
        if (note) note.textContent = formatBytes(d.bytes) + (d.encoding === 'latin-1' ? ', Latin-1 text' : '');
        ctx.refreshHeader();
        if (d.binary) {
          canvas.innerHTML = '<div class="ab-stage-empty"><strong>Binary resource</strong><p>'
            + esc(formatBytes(d.bytes)) + '. Reading the first bytes...</p></div>';
          if (d.source === 'loose') {
            canvas.innerHTML = '<div class="ab-stage-empty"><strong>Binary file</strong><p>' + esc(formatBytes(d.bytes))
              + ' in the game folder.</p></div>';
            return;
          }
          ctx.request('inspect', {stage: 'core', action: 'hex', args: {offset: 0, length: HEX_BYTES}}, function (hx) {
            if (!hx.ok) { canvas.innerHTML = '<div class="ab-stage-empty"><strong>Binary resource</strong><p>' + esc(hx.error) + '</p></div>'; return; }
            canvas.innerHTML = '<div class="ab-decl ab-hex" role="region" aria-label="First bytes">'
              + '<pre class="ab-decl-text" tabindex="0">' + esc(hexDump(hx.data.hex, hx.data.offset || 0)) + '</pre></div>';
          });
          return;
        }
        ctx.declText = String(d.text || '');
        if (copyBtn) copyBtn.disabled = false;
        renderDecl(canvas, ctx, d);
      });
    },
    unmount: function (ctx) { ctx.declText = undefined; ctx.declUi = null; }
  };
  registerStage('decl', declStage);

  /* Shared tokenized Entities-style dropdown (.combo / .ab-combo / .combo-arrow / .combo-list).
     Supports keyboard navigation, disabled options, upward popups (opts.up), and .value/.disabled/.options. */
  function buildCombo(opts) {
    opts = opts || {};
    var baseCls = 'combo ab-combo' + (opts.up ? ' combo-up' : '') + (opts.cls ? ' ' + opts.cls : '');
    var wrap = document.createElement('div');
    wrap.className = baseCls;
    wrap.setAttribute('role', 'combobox');
    wrap.setAttribute('aria-haspopup', 'listbox');
    wrap.setAttribute('aria-expanded', 'false');
    wrap.setAttribute('data-ab-combo-owned', '1');
    if (opts.attrs) {
      Object.keys(opts.attrs).forEach(function (k) {
        if (opts.attrs[k] !== undefined && opts.attrs[k] !== null && opts.attrs[k] !== false)
          wrap.setAttribute(k, String(opts.attrs[k]));
      });
    }
    var input = document.createElement('input');
    input.type = 'text';
    input.className = 'ab-combo-input';
    input.readOnly = true;
    input.setAttribute('readonly', '');
    if (opts.ariaLabel) input.setAttribute('aria-label', String(opts.ariaLabel));
    var arrow = document.createElement('button');
    arrow.type = 'button';
    arrow.className = 'combo-arrow icon-button';
    arrow.tabIndex = -1;
    arrow.setAttribute('aria-label', opts.ariaLabel ? 'Show ' + opts.ariaLabel + ' options' : 'Show options');
    arrow.innerHTML = typeof opts.iconSvg === 'function' ? opts.iconSvg('chevron-down') : '';
    var list = document.createElement('div');
    list.className = 'combo-list';
    list.setAttribute('role', 'listbox');
    wrap.appendChild(input);
    wrap.appendChild(arrow);
    wrap.appendChild(list);

    var items = [], val = opts.value !== undefined && opts.value !== null ? String(opts.value) : '', active = 0;
    var isDisabled = !!opts.disabled, isOpen = false;
    var onChange = typeof opts.onChange === 'function' ? opts.onChange : null;

    function rowCls(idx, it) {
      return 'combo-opt' + (idx === active ? ' active' : '') + (it && it.disabled ? ' disabled' : '');
    }
    function syncDisplay() {
      var hit = null;
      for (var i = 0; i < items.length; i++) if (items[i].value === val) { hit = items[i]; active = i; break; }
      input.value = hit ? hit.label : (items[0] ? items[0].label : '');
      var rows = list.children || [];
      for (var j = 0; j < rows.length; j++) {
        var on = j === active;
        rows[j].className = rowCls(j, items[j]);
        rows[j].setAttribute('aria-selected', on ? 'true' : 'false');
      }
    }
    function close() {
      if (!isOpen) return;
      isOpen = false;
      list.style.display = 'none';
      wrap.setAttribute('aria-expanded', 'false');
    }
    function open() {
      if (isDisabled || !items.length) return;
      isOpen = true;
      syncDisplay();
      list.style.display = 'block';
      wrap.setAttribute('aria-expanded', 'true');
    }
    function choose(v) {
      val = String(v);
      syncDisplay();
      close();
      if (onChange) onChange(val, {target: wrap});
    }
    function setOptions(next) {
      items = (next || []).map(function (it) {
        return {value: String(it.value), label: String(it.label), title: it.title ? String(it.title) : '', disabled: !!it.disabled};
      });
      list.innerHTML = '';
      for (var i = 0; i < items.length; i++) {
        (function (it, idx) {
          var row = document.createElement('div');
          row.className = rowCls(idx, it);
          row.textContent = it.label;
          row.setAttribute('role', 'option');
          row.setAttribute('data-value', it.value);
          if (it.title) row.title = it.title;
          if (it.disabled) row.setAttribute('aria-disabled', 'true');
          row.addEventListener('mousedown', function (e) {
            if (e && e.preventDefault) e.preventDefault();
            if (e && e.stopPropagation) e.stopPropagation();
            if (it.disabled) return;
            choose(it.value);
          });
          row.addEventListener('mouseenter', function () {
            if (it.disabled) return;
            active = idx;
            var rows = list.children || [];
            for (var k = 0; k < rows.length; k++) rows[k].className = rowCls(k, items[k]);
          });
          list.appendChild(row);
        })(items[i], i);
      }
      syncDisplay();
    }
    function toggleOpen(e) {
      if (e && e.preventDefault) e.preventDefault();
      if (e && e.stopPropagation) e.stopPropagation();
      if (isDisabled) return;
      if (isOpen) close(); else { open(); if (input.focus) input.focus(); }
    }
    input.addEventListener('mousedown', toggleOpen);
    arrow.addEventListener('mousedown', toggleOpen);
    input.addEventListener('keydown', function (e) {
      if (isDisabled || !items.length) return;
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        if (e.preventDefault) e.preventDefault();
        if (e.stopPropagation) e.stopPropagation();
        if (!isOpen) { open(); return; }
        var step = e.key === 'ArrowDown' ? 1 : -1;
        for (var tries = 0; tries < items.length; tries++) {
          active = (active + step + items.length) % items.length;
          if (!items[active].disabled) break;
        }
        var rows = list.children || [];
        for (var k = 0; k < rows.length; k++) rows[k].className = rowCls(k, items[k]);
      } else if (e.key === 'Enter' || e.key === ' ') {
        if (e.preventDefault) e.preventDefault();
        if (e.stopPropagation) e.stopPropagation();
        if (!isOpen) open();
        else if (items[active] && !items[active].disabled) choose(items[active].value);
      } else if (e.key === 'Escape' && isOpen) {
        if (e.preventDefault) e.preventDefault();
        if (e.stopPropagation) e.stopPropagation();
        close();
      }
    });
    wrap.addEventListener('focusout', function (e) {
      if (wrap.contains && e && e.relatedTarget && wrap.contains(e.relatedTarget)) return;
      close();
    });
    var offDoc = null;
    if (typeof document !== 'undefined' && document.addEventListener) {
      var onDocDown = function (e) {
        if (!isOpen) return;
        if (wrap.contains && e && e.target && wrap.contains(e.target)) return;
        close();
      };
      document.addEventListener('pointerdown', onDocDown, true);
      offDoc = function () { if (document.removeEventListener) document.removeEventListener('pointerdown', onDocDown, true); };
    }
    Object.defineProperty(wrap, 'value', {
      get: function () { return val; },
      set: function (v) { val = String(v); syncDisplay(); }
    });
    Object.defineProperty(wrap, 'disabled', {
      get: function () { return isDisabled; },
      set: function (v) {
        isDisabled = !!v;
        input.disabled = isDisabled;
        arrow.disabled = isDisabled;
        wrap.className = baseCls + (isDisabled ? ' disabled' : '');
        if (isDisabled) close();
      }
    });
    Object.defineProperty(wrap, 'options', {
      get: function () { return list.children || []; }
    });
    wrap.setOptions = setOptions;
    wrap.setTitle = function (t) { wrap.title = t; input.title = t; arrow.title = t; };
    wrap.destroy = function () { close(); if (offDoc) { offDoc(); offDoc = null; } };
    wrap.addEventListener('change', function (e) { if (onChange) onChange(val, e || {target: wrap}); });
    if (opts.title) wrap.setTitle(opts.title);
    if (opts.options) setOptions(opts.options);
    if (isDisabled) wrap.disabled = true;
    return wrap;
  }

  return {embeddedStage: embeddedStage, numberedDecl: numberedDecl, bindDeclScroll: bindDeclScroll,
    selectDeclaration: selectDeclaration, registerStage: registerStage, unregisterStage: unregisterStage, getStage: getStage,
    listStages: listStages, pickStage: pickStage, createWorkbench: createWorkbench,
    buildCombo: buildCombo, hexDump: hexDump, formatBytes: formatBytes, esc: esc};
})();

if (typeof window !== 'undefined') window.assetsWorkbench = assetsWorkbench;
if (typeof module !== 'undefined' && module.exports) module.exports = assetsWorkbench;
