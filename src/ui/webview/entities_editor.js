/* entities_editor.js -- Entities tab: declaration editor (highlight, gutter, diagnostics,
 * autocomplete), virtualized entity list, selection/flyTo/delete, state editor and
 * typed Properties inspector. Loaded into the WebView page and Node sandboxes. Pure ASCII. */
if (typeof SnapmapDecl === 'undefined' && typeof require === 'function') {
  var SnapmapDecl = require('./decl_language.js');
}

  var declLanguage = SnapmapDecl.create(typeof DECL_SCHEMA !== 'undefined' ? DECL_SCHEMA : null);
  var declTokens = [];

  function renderHl(text, toks, diags) { $('declHl').innerHTML = declLanguage.highlight(text, toks, diags); }

  var declProblems = [];
  var declAssetReqSeq = 0;
  var declAssetReqCallbacks = Object.create(null);
  var declInheritCtxCache = Object.create(null);
  var declRigCache = Object.create(null);
  var declEntityPeekCache = Object.create(null);
  var pendingJumpProblem = null;
  var mapCheckInFlight = false;

  function stripEntityNoModule(id) {
    var s = String(id || '');
    return (s.length >= 12 && s.slice(-12) === ' (no module)') ? s.slice(0, -12) : s;
  }
  function shortEntityIdLabel(id, dispName) {
    var clean = stripEntityNoModule(id);
    var sl = clean.lastIndexOf('/');
    var leaf = sl >= 0 ? clean.slice(sl + 1) : clean;
    return dispName ? (leaf + ': ' + dispName) : (leaf || clean);
  }
  function declRequestAsset(stage, action, assetKind, name, cb) {
    if (typeof post !== 'function' || !name) return;
    var reqId = 'di_' + (++declAssetReqSeq);
    declAssetReqCallbacks[reqId] = cb;
    post({cmd: 'assetRequest', id: reqId, op: 'inspect', stage: stage, action: action, assetKind: assetKind, name: name});
  }
  function declIntelReceiveAsset(d) {
    if (!d || typeof d.id !== 'string' || d.id.indexOf('di_') !== 0) return false;
    var cb = declAssetReqCallbacks[d.id];
    delete declAssetReqCallbacks[d.id];
    if (typeof cb === 'function') cb(d);
    return true;
  }
  function ensureInheritContext(inheritSlug, onReady) {
    var key = String(inheritSlug || '').trim();
    if (!key) return null;
    var low = key.toLowerCase();
    var entry = declInheritCtxCache[low];
    if (entry) {
      if (entry.loading && typeof onReady === 'function') entry.waiters.push(onReady);
      else if (!entry.loading && typeof onReady === 'function') onReady(entry.data);
      return entry.data;
    }
    entry = {loading: true, data: null, waiters: typeof onReady === 'function' ? [onReady] : []};
    declInheritCtxCache[low] = entry;
    function finish(data) {
      entry.loading = false;
      entry.data = data || null;
      var ws = entry.waiters.slice();
      entry.waiters.length = 0;
      for (var i = 0; i < ws.length; i++) ws[i](entry.data);
      if (typeof loaded === 'object' && loaded && $('fInherit') && $('fInherit').value.toLowerCase() === low) {
        refreshDecl();
      }
    }
    // SH_ASSET_ENTITYDEF === 8; fallback to campaign slice (8 | 0x200) if absent in SnapMap slice.
    declRequestAsset('core', 'inherit_context', 8, key, function (res) {
      if (res && res.ok && res.data && res.data.found) {
        finish(res.data);
        return;
      }
      declRequestAsset('core', 'inherit_context', 8 | 0x200, key, function (res2) {
        finish((res2 && res2.ok && res2.data && res2.data.found) ? res2.data : null);
      });
    });
    return null;
  }
  function ensureRigJoints(modelName) {
    var key = String(modelName || '').trim();
    if (!key) return null;
    var low = key.toLowerCase();
    var entry = declRigCache[low];
    if (entry) return entry.data;
    entry = {loading: true, data: null};
    declRigCache[low] = entry;
    function finish(data) {
      entry.loading = false;
      entry.data = data || null;
      if (typeof loaded === 'object' && loaded) {
        refreshDecl();
        if (acItems.length && typeof document !== 'undefined' && document.activeElement === $('declText')) acOpen(true);
      }
    }
    // SH_ASSET_MODEL === 2; fallback to campaign slice (2 | 0x200)
    declRequestAsset('model', 'rig_joints', 2, key, function (res) {
      if (res && res.ok && res.data && res.data.type !== 'unknown') {
        finish(res.data);
        return;
      }
      declRequestAsset('model', 'rig_joints', 2 | 0x200, key, function (res2) {
        finish((res2 && res2.ok && res2.data) ? res2.data : null);
      });
    });
    return null;
  }
  function extractScalarFromEntries(entries, dottedPath) {
    var parts = dottedPath.split('.');
    function walk(list, depth) {
      if (!list) return '';
      for (var i = 0; i < list.length; i++) {
        var e = list[i], k = e.key.text.replace(/^"|"$/g, '');
        if (depth === -1) {
          if ((k === 'entity' || k === 'entityDef') && e.kind === 'block') {
            var r = walk(e.entries, -1); if (r) return r;
          } else if (k === 'edit' && e.kind === 'block') {
            var r2 = walk(e.entries, 0); if (r2) return r2;
          }
        } else if (k === parts[depth]) {
          if (depth === parts.length - 1) {
            return (e.kind === 'scalar' && e.val) ? e.val.text.replace(/^"|"$/g, '') : '';
          }
          if (e.kind === 'block') return walk(e.entries, depth + 1);
        }
      }
      return '';
    }
    return walk(entries, -1);
  }
  function ensureParentEntityRig(parentEntityId) {
    var cleanId = stripEntityNoModule(parentEntityId).trim();
    if (!cleanId || typeof allEntities === 'undefined' || !Array.isArray(allEntities)) return null;
    var targetEnt = null;
    for (var i = 0; i < allEntities.length; i++) {
      if (stripEntityNoModule(allEntities[i].id) === cleanId || allEntities[i].id === cleanId) {
        targetEnt = allEntities[i];
        break;
      }
    }
    if (!targetEnt) return null;
    var peek = declEntityPeekCache[targetEnt.eid];
    if (!peek) {
      declEntityPeekCache[targetEnt.eid] = {loading: true, model: '', inherit: ''};
      if (typeof post === 'function') post({cmd: 'peekEntity', eid: targetEnt.eid});
      return null;
    }
    if (peek.loading) return null;
    var model = peek.model;
    if (!model && peek.inherit) {
      var inhData = ensureInheritContext(peek.inherit);
      if (inhData && inhData.model) model = inhData.model;
    }
    return model ? ensureRigJoints(model) : null;
  }
  function onEntityDeclPeek(d) {
    if (!d || typeof d.eid !== 'number') return;
    if (!d.ok) {
      declEntityPeekCache[d.eid] = {loading: false, model: '', inherit: ''};
      return;
    }
    var p = declLanguage.parse(declLanguage.tokenize(d.decl || ''));
    var model = extractScalarFromEntries(p.rootEntries, 'renderModelInfo.model');
    declEntityPeekCache[d.eid] = {loading: false, model: model, inherit: d.inherit || ''};
    if (!model && d.inherit) ensureInheritContext(d.inherit);
    else if (model) ensureRigJoints(model);
    if (typeof loaded === 'object' && loaded) refreshDecl();
  }
  function buildLiveDeclContext(rootEntries, inheritSlug, text) {
    var inhData = inheritSlug ? ensureInheritContext(inheritSlug) : null;
    var mapEnts = [];
    if (typeof allEntities !== 'undefined' && Array.isArray(allEntities)) {
      for (var i = 0; i < allEntities.length; i++) {
        if (!isFilterUtilityEntity(allEntities[i]) && allEntities[i].id)
          mapEnts.push(stripEntityNoModule(allEntities[i].id));
      }
    }
    var selfRig = null;
    if (text && (text.indexOf('aimPointJoints') !== -1 || text.indexOf('radiusDamageJoints') !== -1)) {
      var selfModel = extractScalarFromEntries(rootEntries, 'renderModelInfo.model') || (inhData && inhData.model) || '';
      if (selfModel) selfRig = ensureRigJoints(selfModel);
    }
    var parentRig = null;
    if (text && text.indexOf('bindInfo') !== -1) {
      var bp = extractScalarFromEntries(rootEntries, 'bindInfo.bindParent');
      if (bp) parentRig = ensureParentEntityRig(bp);
    }
    return {
      inheritedLists: (inhData && inhData.lists) || null,
      mapEntities: mapEnts,
      selfEntityId: $('fEntityId') ? stripEntityNoModule($('fEntityId').value) : '',
      selfRig: selfRig,
      parentRig: parentRig
    };
  }
  function renderInheritedListsBar(inheritSlug, rootEntries, ctx) {
    var bar = $('declInheritedBar');
    if (!bar || typeof declLanguage.inheritedLists !== 'function') return;
    var lists = declLanguage.inheritedLists(inheritSlug, rootEntries, ctx);
    if (!lists.length) {
      bar.hidden = true;
      bar.innerHTML = '';
      return;
    }
    lists.sort(function (a, b) { return (b.overridden ? 1 : 0) - (a.overridden ? 1 : 0) || (a.path < b.path ? -1 : 1); });
    var parts = [];
    for (var i = 0; i < lists.length; i++) {
      var item = lists[i];
      var range = item.num === 1 ? '[0]' : ('[0..' + (item.num - 1) + ']');
      var preview = '';
      if (item.reset) {
        preview = ' (cleared by !)';
      } else if (item.items && item.items.length) {
        var labels = item.items.filter(Boolean).map(function (s) {
          var sl = s.lastIndexOf('/');
          return sl >= 0 && s.length > 28 ? s.slice(sl + 1) : s;
        });
        if (labels.length) {
          preview = ' (' + labels.slice(0, 3).join(', ') + (labels.length > 3 ? ', +' + (labels.length - 3) : '') + ')';
        }
      }
      parts.push('<span class="inh-slot">' + esc(item.path + ' ' + range) + '</span>' +
                 (preview ? '<span class="inh-items">' + esc(preview) + '</span>' : ''));
    }
    bar.innerHTML = '<span class="inh-lead">Inherited from ' + esc(inheritSlug || 'base') + ':</span>' +
                    parts.join('<span class="inh-lead">&middot;</span>');
    bar.hidden = false;
  }
  function applyProblemFix(fix) {
    if (!fix || typeof fix.from !== 'number' || typeof fix.to !== 'number') return;
    acClose();
    var ta = $('declText');
    ta.focus();
    acEditing = true;
    try {
      ta.setSelectionRange(fix.from, fix.to);
      if (!document.execCommand('insertText', false, fix.insert)) {
        ta.setRangeText(fix.insert, fix.from, fix.to, 'end');
        ta.dispatchEvent(new Event('input', {bubbles: true}));
      }
    } finally {
      acEditing = false;
    }
  }
  function focusProblem(d) {
    acClose();
    var ta = $('declText');
    ta.focus();
    ta.setSelectionRange(d.tok.start, d.tok.end);
    var y = d.tok.line * (lineH || 17);
    if (y < ta.scrollTop || y + (lineH || 17) > ta.scrollTop + ta.clientHeight)
      ta.scrollTop = Math.max(0, y - ta.clientHeight / 3);
    refreshDeclScroll();
  }
  function nextProblem(backwards) {
    if (!declProblems.length) return;
    var cursor = $('declText').selectionStart;
    var ordered = backwards ? declProblems.slice().reverse() : declProblems;
    focusProblem(ordered.find(function (d) {
      return backwards ? d.tok.start < cursor : d.tok.start > cursor;
    }) || ordered[0]);
  }
  function renderProblems(diags) {
    declProblems = diags;
    var bar = $('problemsBar');
    var errs = 0, crashes = 0, warns = 0;
    diags.sort(function(a, b){ return a.tok.start - b.tok.start; });
    var h = '';
    for (var i = 0; i < diags.length; i++) {
      var d = diags[i];
      if (d.sev === 'err') { errs++; if (d.crash) crashes++; } else warns++;
      var fixBtn = d.fix
        ? ('<button type="button" class="btn prob-fix-btn" data-fix-idx="' + i + '" title="' + esc(d.fix.label) + '">' + esc(d.fix.label) + '</button>')
        : '';
      h += '<div class="prob" role="button" tabindex="0" data-start="' + d.tok.start + '" data-end="' + d.tok.end + '">'
         + '<span class="sev ' + d.sev + '">' + iconSvg(d.sev === 'err' ? 'triangle-alert' : 'circle-info') + '</span>'
         + '<span class="loc">Ln ' + (d.tok.line + 1) + '</span><span class="prob-msg">' + esc(d.msg) + '</span>' + fixBtn + '</div>';
    }
    bar.innerHTML = h;
    bar.classList.toggle('has', diags.length > 0);
    var errLabel = '';
    if (errs) {
      if (crashes === errs) errLabel = crashes + ' play-crash error' + (crashes > 1 ? 's' : '');
      else if (crashes > 0) errLabel = errs + ' errors (' + crashes + ' play-crash)';
      else errLabel = errs + ' error' + (errs > 1 ? 's' : '');
    }
    $('probCount').innerHTML = diags.length
      ? (errLabel ? '<span class="n-err">' + errLabel + '</span>' : '')
        + (errLabel && warns ? ' &middot; ' : '')
        + (warns ? '<span class="n-warn">' + warns + ' warning' + (warns > 1 ? 's' : '') + '</span>' : '')
      : '';
    var rows = bar.querySelectorAll('.prob');
    Array.prototype.forEach.call(rows, function (row, index) {
      row.addEventListener('mousedown', function(e) {
        if (e.target && e.target.closest && e.target.closest('.prob-fix-btn')) return;
        e.preventDefault();
        focusProblem(diags[index]);
      });
      row.addEventListener('keydown', function(e) {
        if (e.target && e.target.closest && e.target.closest('.prob-fix-btn')) return;
        if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); focusProblem(diags[index]); }
      });
    });
    var fixBtns = bar.querySelectorAll('.prob-fix-btn');
    Array.prototype.forEach.call(fixBtns, function (btn) {
      btn.addEventListener('click', function (e) {
        e.stopPropagation();
        var idx = parseInt(btn.getAttribute('data-fix-idx'), 10);
        if (diags[idx] && diags[idx].fix) applyProblemFix(diags[idx].fix);
      });
    });
  }
  // Use exactly the same registered or built-in property schema as the Properties pane.
  function declProperties(inherit, text) {
    var schema = lookupLogicNodeSchema(inherit, text);
    return schema ? {boundTo: inherit, properties: Array.isArray(schema) ? schema : schema.properties} : null;
  }
  function refreshDecl() {
    var text = $('declText').value;
    declTokens = declLanguage.tokenize(text);
    var p = declLanguage.parse(declTokens);
    var cls = $('fClassname').value;
    /* Keep schema diagnostics for problem counts without exposing internal schema status. */
    var inherit = $('fInherit').value;
    var ctx = buildLiveDeclContext(p.rootEntries, inherit, text);
    declLanguage.checkSchema(p.rootEntries, cls, p.diags, inherit, declProperties(inherit, text), ctx);
    renderInheritedListsBar(inherit, p.rootEntries, ctx);
    renderHl(text, declTokens, p.diags);
    renderProblems(p.diags);
    updateDeclGutter(text);
    refreshDeclScroll();
  }
  // Rebuild line numbers only when their count changes. Keep gutter width available
  // to caret positioning, and translate the gutter rather than rebuilding it on scroll.
  var gutterLineCount = -1, ceGutterW = 30;
  function updateDeclGutter(text) {
    var n = text.split('\n').length;
    if (n === gutterLineCount) return;
    gutterLineCount = n;
    var buf = [];
    for (var i = 1; i <= n; i++) buf.push(i);
    $('declGutter').textContent = buf.join('\n');
    var digits = String(n).length; if (digits < 2) digits = 2;
    var w = Math.ceil(digits * (charW || 6.9)) + 12;   // digits + the column's 6px right pad + breathing room
    if (w !== ceGutterW) { ceGutterW = w; $('codeEditor').style.setProperty('--ceGutterW', w + 'px'); }
  }
  // Match the textarea's scrollbar gutters in the painted layer. Otherwise their
  // maximum scroll offsets differ and text/caret alignment drifts near the end.
  // Cache gutter sizes; only scrollbar appearance changes them.
  var preGutterH = -1, preGutterV = -1;
  function refreshDeclScroll() {
    var ta = $('declText'), ed = $('codeEditor'), pre = ed.querySelector('pre');
    var hsb = ta.offsetHeight - ta.clientHeight;   // horizontal scrollbar height (0 when absent; border:none)
    var vsb = ta.offsetWidth  - ta.clientWidth;    // vertical scrollbar width    (0 when absent)
    if (hsb !== preGutterH || vsb !== preGutterV) {
      preGutterH = hsb; preGutterV = vsb;
      ed.style.setProperty('--ce-scroll-height', hsb + 'px');
      ed.style.setProperty('--ce-scroll-width', vsb + 'px');
    }
    pre.scrollTop = ta.scrollTop; pre.scrollLeft = ta.scrollLeft;
    $('declGutter').style.transform = 'translateY(' + (-ta.scrollTop) + 'px)';
  }

  // -- autocomplete: field names scoped to the { } nesting at the cursor; true/false for bool fields --
  var acItems = [], acActive = 0, acStart = 0, acEnd = 0, acCursor = 0, acEditing = false, charW = 0, lineH = 0;
  function measureFont() {
    var pre = $('codeEditor').querySelector('pre');
    var probe = document.createElement('span');
    probe.textContent = 'XXXXXXXXXX';
    pre.appendChild(probe);
    charW = probe.getBoundingClientRect().width / 10;
    lineH = parseFloat(getComputedStyle($('declText')).lineHeight) || 17;
    pre.removeChild(probe);
  }
  var acPending = null;
  function acCatalog(type) {
    if (typeof abFetchNames !== 'function' || !abType(type)) return [];
    abFetchNames(type);
    return abNames[type];
  }
  function acCatalogReady() {
    if (!acPending || !abNames[acPending.kind]) return;
    var ta = $('declText'), pending = acPending;
    acPending = null;
    if (document.activeElement === ta && ta.selectionEnd === pending.pos && ta.value === pending.text)
      acOpen(true);
  }
  function acCollect(forced, skipCatalog) {
    var inh = $('fInherit') ? $('fInherit').value : '', ta = $('declText');
    var schema = declProperties(inh, ta.value);
    var p = declLanguage.parse(declTokens);
    var ctx = buildLiveDeclContext(p.rootEntries, inh, ta.value);
    return declLanguage.complete(declTokens, ta.selectionEnd, $('fClassname').value, forced, schema, inh, skipCatalog ? null : acCatalog, ctx);
  }
  function caretXY() {
    var ta = $('declText'), pos = ta.selectionStart, before = ta.value.slice(0, pos);
    var lineNo = (before.match(/\n/g) || []).length;
    var lineText = before.slice(before.lastIndexOf('\n') + 1);
    var vcol = 0;
    for (var i = 0; i < lineText.length; i++) vcol = lineText[i] === '\t' ? (Math.floor(vcol / 4) + 1) * 4 : vcol + 1;
    return {x: ceGutterW + 8 + vcol * charW - ta.scrollLeft, y: 6 + (lineNo + 1) * lineH - ta.scrollTop};
  }
  function acRender() {
    var pop = $('acPopup'), ta = $('declText'), ed = $('codeEditor');
    if (!acItems.length) { acClose(); return; }
    pop.innerHTML = acItems.map(function(it, i){
      return '<div class="ac-item' + (i === acActive ? ' active' : '') + '" data-i="' + i + '" role="option" id="acOption' + i
        + '" aria-selected="' + (i === acActive) + '">' + esc(it.label) + '<span class="ac-type">' + esc(it.type) + '</span></div>';
    }).join('');
    ta.setAttribute('aria-activedescendant', 'acOption' + acActive);
    var xy = caretXY(), width = ta.clientWidth, below = ta.clientHeight - xy.y;
    var above = xy.y - lineH, flip = below < 150 && above > below;
    pop.style.maxHeight = Math.min(200, Math.max(32, flip ? above : below)) + 'px';
    pop.style.minWidth = Math.min(240, width) + 'px';
    pop.style.maxWidth = Math.min(440, width) + 'px';
    pop.style.width = 'max-content';
    pop.style.display = 'block';
    pop.style.left = Math.max(0, Math.min(xy.x, ed.clientWidth - pop.offsetWidth - preGutterV)) + 'px';
    pop.style.top = Math.max(0, flip ? above - pop.offsetHeight : xy.y) + 'px';
    var rows = pop.querySelectorAll('.ac-item');
    for (var r = 0; r < rows.length; r++) rows[r].addEventListener('mousedown', function(e){
      e.preventDefault(); acActive = parseInt(this.getAttribute('data-i'), 10); acAccept();
    });
    var act = rows[acActive];
    if (act && act.offsetTop < pop.scrollTop) pop.scrollTop = act.offsetTop;
    else if (act && act.offsetTop + act.offsetHeight > pop.scrollTop + pop.clientHeight)
      pop.scrollTop = act.offsetTop + act.offsetHeight - pop.clientHeight;
  }
  function acOpen(forced, skipCatalog) {
    var ta = $('declText');
    if (!forced && ta.selectionStart !== ta.selectionEnd) { acClose(); return; }
    acPending = null;
    var got = acCollect(forced, skipCatalog);
    if (ta.selectionStart !== ta.selectionEnd && (got.from !== ta.selectionStart || got.to !== ta.selectionEnd)) { acClose(); return; }
    acCursor = ta.selectionEnd;
    acItems = got.items; acStart = got.from; acEnd = got.to; acActive = 0;
    if (!forced && acItems.length === 1 && acItems[0].label === ta.value.slice(acStart, acEnd)) acItems = [];
    acRender();
    if (got.pending) acPending = {kind:got.pending, pos:acCursor, text:ta.value};
  }
  function acClose() {
    acItems = []; acPending = null; $('acPopup').style.display = 'none';
    $('declText').removeAttribute('aria-activedescendant');
  }
  function acAccept() {
    if (!acItems.length) return;
    var ta = $('declText'), it = acItems[acActive], insert = it.insert || it.label;
    acClose();
    if (ta.selectionEnd !== acCursor || (ta.selectionStart !== acCursor && ta.selectionStart !== acStart)) return;
    // Keep the browser's undo stack and the same input path as a typed edit.
    acEditing = true;
    try {
      ta.setSelectionRange(acStart, acEnd);
      if (!document.execCommand('insertText', false, insert)) {
        ta.setRangeText(insert, acStart, acEnd, 'end');
        ta.dispatchEvent(new Event('input', {bubbles: true}));
      }
    } finally { acEditing = false; }
  }

  // Always hide built-in filter and droppable helper entities, regardless of Show Hidden.
  // Match their fixed ID prefix: the no-module suffix also appears on ordinary unassigned entities.
  function isFilterUtilityEntity(e) { return !!(e && e.id && e.id.indexOf('snapmaps/filter/') === 0); }

  var entClosedModules = {};        // moduleKey -> true when user collapsed that module container
  var visibleEntityRows = [];       // flattened visible rows: {kind:'module', ...} | {kind:'entity', e, inMod}
  var visibleEntityRowIdxByEid = {};

  function entityModuleOf(e) {
    var id = (e && e.id) ? String(e.id) : '';
    var m = /^(\d+)_(.+?\.decl)\//i.exec(id);
    if (m) {
      var path = m[2];
      var leaf = path.replace(/^.*\//, '').replace(/\.decl$/i, '');
      return {key: m[1] + '_' + path, label: m[1] + '_' + leaf, title: m[1] + '_' + path, order: parseInt(m[1], 10)};
    }
    m = /^(\d+)_([^/]+)\//.exec(id);
    if (m) {
      return {key: m[1] + '_' + m[2], label: m[1] + '_' + m[2], title: m[1] + '_' + m[2], order: parseInt(m[1], 10)};
    }
    if (id.length >= 12 && id.slice(-12) === ' (no module)') {
      return {key: '__nomod__', label: 'No Module', title: 'Entities outside any module', order: 1e9};
    }
    return null;
  }

  function uiPerfNow() {
    return window.performance && typeof window.performance.now === 'function'
      ? window.performance.now() : Date.now();
  }

  /* Mount at most 128 rows, stepping in 32-row windows with overscan. */
  function entityWindowBounds(total, scrollTop) {
    if (total <= 0) return {start:0, end:0};
    var first = Math.max(0, Math.floor(scrollTop / ENTITY_ROW_HEIGHT));
    var block = Math.floor(first / ENTITY_WINDOW_STEP) * ENTITY_WINDOW_STEP;
    var start = Math.max(0, block - ENTITY_WINDOW_STEP);
    if (start + ENTITY_WINDOW_ROWS > total) start = Math.max(0, total - ENTITY_WINDOW_ROWS);
    return {start:start, end:Math.min(total, start + ENTITY_WINDOW_ROWS)};
  }

  function entIconHtml(name) {
    return typeof iconSvg === 'function' ? '<span class="tree-icon">' + iconSvg(name) + '</span>' : '';
  }

  function entityModuleRowHtml(m) {
    var caret = typeof iconSvg === 'function' ? iconSvg('chevron-down') : '';
    return '<div class="pf-folder-head ent-mod-head' + (m.open ? ' pf-open' : '') + '" data-mod-key="' + esc(m.key) + '" title="' + esc(m.title) + '">'
         + '<span class="pf-caret">' + caret + '</span>'
         + entIconHtml('layers')
         + '<span class="pf-fname">' + esc(m.label) + '</span>'
         + '<span class="pf-fcount">' + m.count + '</span></div>';
  }

  function entityRowHtml(e, inMod) {
    var dirty = (typeof loadedEid === 'number' && e.eid === loadedEid && typeof isDirty === 'function' && isDirty());
    var cls = 'entity-item'+(inMod?' in-mod':'')+(e.hidden?' hidden-ent':'')+(selectedEids[e.eid]?' selected':'')+(dirty?' ent-dirty':'');
    var label = e.name ? (': <span class="name">'+esc(e.name)+'</span>') : '';
    var fullLabel = e.id + (e.name ? ': ' + e.name : '');
    var dot = dirty ? '<span class="ent-dirty-dot" title="Unsaved changes" aria-hidden="true"></span>' : '';
    return '<div class="'+cls+'" data-eid="'+e.eid+'" title="'+esc(fullLabel)+'">'+entIconHtml('shapes')+'<span class="ent-label">'+esc(e.id)+label+'</span>'+dot+'</div>';
  }

  function renderEntityWindow(force) {
    var listEl = document.getElementById('entityList');
    var total = visibleEntityRows.length;
    var b = entityWindowBounds(total, listEl.scrollTop);
    if (!force && b.start === entityWindowStart && b.end === entityWindowEnd)
      return {mounted:b.end-b.start};

    var html = '';
    if (b.start > 0)
      html += '<div class="entity-window-spacer" aria-hidden="true" style="height:' +
              (b.start * ENTITY_ROW_HEIGHT) + 'px"></div>';
    for (var i=b.start; i<b.end; i++) {
      var r = visibleEntityRows[i];
      html += (r.kind === 'module') ? entityModuleRowHtml(r) : entityRowHtml(r.e, r.inMod);
    }
    if (b.end < total)
      html += '<div class="entity-window-spacer" aria-hidden="true" style="height:' +
              ((total - b.end) * ENTITY_ROW_HEIGHT) + 'px"></div>';
    listEl.innerHTML = html;
    entityWindowStart = b.start; entityWindowEnd = b.end;
    updateSelCount();
    return {mounted:b.end-b.start};
  }

  function renderList() {
    var started = uiPerfNow();
    var listEl = document.getElementById('entityList');
    var showHidden = document.getElementById('showHidden').checked;
    var filter = document.getElementById('filterBox').value.toLowerCase();
    var scroll = listEl.scrollTop;

    var vis = showHidden ? allEntities : allEntities.filter(function(e){return !e.hidden;});
    vis = vis.filter(function(e){ return !isFilterUtilityEntity(e); });
    var hasModules = false;
    for (var hi = 0; hi < vis.length; hi++) {
      if (entityModuleOf(vis[hi])) { hasModules = true; break; }
    }
    var rows = vis.filter(function(e){
      if (!filter) return true;
      if (e.id.toLowerCase().indexOf(filter) !== -1) return true;
      if (e.name && e.name.toLowerCase().indexOf(filter) !== -1) return true;
      var mod = hasModules ? entityModuleOf(e) : null;
      return !!(mod && mod.label.toLowerCase().indexOf(filter) !== -1);
    });

    visibleEntities = rows;
    visibleEntityRows = [];
    visibleEids = [];
    visibleEntityRowIdxByEid = {};
    if (!hasModules) {
      for (var fi = 0; fi < rows.length; fi++) {
        visibleEntityRowIdxByEid[rows[fi].eid] = visibleEntityRows.length;
        visibleEntityRows.push({kind:'entity', e:rows[fi], inMod:false});
        visibleEids.push(rows[fi].eid);
      }
    } else {
      var byMod = {}, order = [];
      for (var mi = 0; mi < rows.length; mi++) {
        var modInfo = entityModuleOf(rows[mi]) || {key: '__nomod__', label: 'No Module', title: 'Entities outside any module', order: 1e9};
        if (!byMod[modInfo.key]) {
          byMod[modInfo.key] = {key: modInfo.key, label: modInfo.label, title: modInfo.title, order: modInfo.order, items: []};
          order.push(byMod[modInfo.key]);
        }
        byMod[modInfo.key].items.push(rows[mi]);
      }
      order.sort(function(a, b){
        if (a.order !== b.order) return a.order - b.order;
        return a.label.localeCompare(b.label);
      });
      for (var gi = 0; gi < order.length; gi++) {
        var g = order[gi];
        var open = !!filter || !entClosedModules[g.key];
        visibleEntityRows.push({kind:'module', key:g.key, label:g.label, title:g.title, count:g.items.length, open:open});
        if (open) {
          for (var ei = 0; ei < g.items.length; ei++) {
            visibleEntityRowIdxByEid[g.items[ei].eid] = visibleEntityRows.length;
            visibleEntityRows.push({kind:'entity', e:g.items[ei], inMod:true});
            visibleEids.push(g.items[ei].eid);
          }
        }
      }
    }
    document.getElementById('entBadge').textContent = rows.length;   // panel-header count: rows actually shown
    if (rows.length === 0) {
      entityWindowStart = entityWindowEnd = 0;
      listEl.innerHTML = '<div class="list-empty">'+(allEntities.length===0?'No entities (open a map in the SnapMap editor).':'No matches.')+'</div>';
      updateSelCount();
      return {matched:0, mounted:0, ms:uiPerfNow()-started};
    }
    var windowPerf = renderEntityWindow(true);
    /* Replacing the window should not move the user's logical position. If Chromium clamped the
       scroll offset while the DOM was replaced, restore it and remount the corresponding slice. */
    if (listEl.scrollTop !== scroll) {
      listEl.scrollTop = scroll;
      windowPerf = renderEntityWindow(false);
    }
    return {matched:rows.length, mounted:windowPerf.mounted, ms:uiPerfNow()-started};
  }


  function updateSelDom() {
    var items = document.querySelectorAll('#entityList .entity-item');
    for (var i=0;i<items.length;i++) {
      var eid = parseInt(items[i].getAttribute('data-eid'),10);
      if (selectedEids[eid]) items[i].classList.add('selected'); else items[i].classList.remove('selected');
    }
    updateSelCount();
  }
  function updateSelCount() {
    document.getElementById('selCount').textContent = selCount();
    var fly = document.getElementById('flyToBtn'); if (fly) fly.disabled = !(selCount() === 1 && primaryEid >= 0);
  }
  // Fly to entity: Object mode, camera placed in front of the entity, cursor on it. Releasing Lock
  // position first, because a lock would pin the eye in place.
  function flyToEntity(eid) {
    if (typeof eid !== 'number' || eid < 0) return;
    var lock = document.getElementById('camLockChk');
    if (lock && lock.checked) { lock.checked = false; post({cmd:'camLock', on:0}); }
    post({cmd:'flyTo', eid: eid});
  }

  function onRowMouseDown(ev) {
    if (ev.button !== 0 && ev.button !== 2) return;
    var eid = parseInt(this.getAttribute('data-eid'),10);
    if (ev.button === 2) {                 // right-click: if outside selection, collapse to this row
      if (!selectedEids[eid]) { selectedEids = {}; selectedEids[eid] = true; anchorEid = eid; updateSelDom(); refreshEditorForSelection(); }
      return;
    }
    if (ev.shiftKey && anchorEid !== -1 && visibleEids.indexOf(anchorEid) !== -1) {
      var a = visibleEids.indexOf(anchorEid), b = visibleEids.indexOf(eid);
      if (b !== -1) { var lo=Math.min(a,b), hi=Math.max(a,b); selectedEids = {}; for (var k=lo;k<=hi;k++) selectedEids[visibleEids[k]] = true; primaryEid = eid; }
    } else if (ev.ctrlKey || ev.metaKey) {
      selectedEids[eid] = !selectedEids[eid]; anchorEid = eid; primaryEid = eid;
    } else {
      selectedEids = {}; selectedEids[eid] = true; anchorEid = eid; primaryEid = eid;
    }
    updateSelDom();
    refreshEditorForSelection();
    document.getElementById('filterBox').focus();   // keep ArrowUp/ArrowDown live after a mouse pick, same as a typed filter
  }

  // Move to the next visible entity row. Without selection, Down starts first and Up starts last.
  function ensureEntityIndexVisible(index) {
    var listEl = document.getElementById('entityList');
    var height = Math.max(listEl.clientHeight, ENTITY_ROW_HEIGHT);
    var eid = visibleEids[index];
    var rowIdx = (eid !== undefined && visibleEntityRowIdxByEid[eid] !== undefined) ? visibleEntityRowIdxByEid[eid] : index;
    var rowTop = rowIdx * ENTITY_ROW_HEIGHT, rowBottom = rowTop + ENTITY_ROW_HEIGHT;
    if (rowTop < listEl.scrollTop) listEl.scrollTop = rowTop;
    else if (rowBottom > listEl.scrollTop + height) listEl.scrollTop = rowBottom - height;
    /* The scroll listener is animation-frame coalesced. Mount synchronously for keyboard selection so
       updateSelDom below can mark the destination row in the same input event. */
    renderEntityWindow(false);
  }

  function moveEntitySelection(delta) {
    if (!visibleEids.length) return;
    var idx = (primaryEid !== -1) ? visibleEids.indexOf(primaryEid) : -1;
    var next = (idx === -1) ? (delta > 0 ? 0 : visibleEids.length - 1)
                             : Math.min(visibleEids.length - 1, Math.max(0, idx + delta));
    var newEid = visibleEids[next];
    selectedEids = {}; selectedEids[newEid] = true; anchorEid = newEid; primaryEid = newEid;
    ensureEntityIndexVisible(next);
    updateSelDom();
    refreshEditorForSelection();
  }

  /* Delete runs DOOM's own Delete Selection. Nothing changes here until the backend
     answers: a refusal keeps the selection, and success is announced only for what the
     engine released. Codes mirror SH_DELETE_* in snapmap_plus_iface.h. */
  var DELETE_STATUS = {DISPATCHED: 1, UNAVAILABLE: 0, NOT_MAIN: -1, NOT_READY: -2, NOT_ENTITY: -3,
                       BUSY: -4, INVALID: -5, RESTRICTED: -6, PORTAL: -7, PROTECTED: -8,
                       REFERENCED: -9, FAULT: -10, INCOMPLETE: -11};
  var DELETE_BUSY_HOLDING = 5;   /* busy detail: a grab or placement owns the selection */
  var deleteInFlight = null;   /* IDs of the one request still waiting for its deleteResult */
  function requestDelete(ids) {
    /* One request at a time, held until its own reply. The host answers every
       request, including one the game never started ("timeout"), so a reply
       always arrives and can never be matched to a newer list. */
    if (!ids.length) return;
    if (deleteInFlight) { toast('A delete is still running; wait for its result', 'warn'); return; }
    deleteInFlight = ids.slice();
    post({cmd:'delete', eids: ids});
  }
  function deleteResultMessage(d) {
    var S = DELETE_STATUS;
    if (d.status === 'timeout') return {text: 'Not deleted: the game did not respond; try again', level: 'warn'};
    if (d.status === S.DISPATCHED)
      return {text: 'Deleted ' + d.released + ' entit' + (d.released === 1 ? 'y' : 'ies'), level: 'ok'};
    if (d.status === S.INCOMPLETE)
      return {text: 'Deleted ' + d.released + ' of ' + d.targets + '; the rest are still selected in the editor', level: 'err'};
    if (d.status === S.BUSY)
      return d.busy === DELETE_BUSY_HOLDING
        ? {text: 'Place or cancel what you are holding in the 3D view first, then delete', level: 'warn'}
        : {text: 'The editor is busy finishing another action; try Delete again', level: 'warn'};
    if (d.status === S.INVALID) return {text: 'Not deleted: the list was out of date; it has been refreshed', level: 'warn'};
    if (d.status === S.RESTRICTED) return {text: 'Not deleted: this map does not allow deleting objects here', level: 'warn'};
    if (d.status === S.PORTAL) return {text: 'Not deleted: room doors and caps belong to their room', level: 'warn'};
    if (d.status === S.PROTECTED) return {text: 'Not deleted: the selection includes an object the editor protects', level: 'warn'};
    if (d.status === S.REFERENCED) return {text: 'Not deleted: another object still uses this one. Remove its wires or references first', level: 'warn'};
    if (d.status === S.NOT_ENTITY || d.status === S.NOT_READY)
      return {text: 'Not deleted: switch to object editing in the 3D editor first', level: 'warn'};
    if (d.status === S.UNAVAILABLE)
      return {text: 'Delete is not available: Snapmap+ could not find the editor\'s delete in this game. Use Send feedback', level: 'err'};
    return {text: 'Not deleted: the editor answered with code ' + d.status + '. Try again; if it repeats, use Send feedback', level: 'err'};
  }
  function applyDeleteResult(d) {
    if (!deleteInFlight) return;   /* nothing outstanding: a stale or repeated reply changes nothing */
    var ids = deleteInFlight;
    deleteInFlight = null;
    var m = deleteResultMessage(d);
    if (d.status === DELETE_STATUS.DISPATCHED) {
      /* The engine already emptied its selection and is committing the undo step;
         pushing a selection now would be refused, so only the list side changes. */
      for (var i = 0; i < ids.length; i++) delete selectedEids[ids[i]];
      updateSelDom(); refreshEditorForSelection(false);
    }
    toast(m.text, m.level);
  }


  // The state editor edits ONE decl, so it only shows for a single selection. 2+ selected -> a placeholder
  // that points at the right-click menu (the multi-entity actions). Called after any selection change.
  function refreshEditorForSelection(push) {
    var n = selCount();
    if (n === 1) {
      var eid = selList()[0];
      primaryEid = eid;
      // Do not refetch the already-loaded entity on a repeated selection; that would lose
      // unsaved edits. Compare loadedEid because primaryEid has already been reassigned.
      if (eid !== loadedEid) post({cmd:'select', eid: primaryEid});
      abRefreshSelection();
    }
    else if (n === 0) { primaryEid = -1; showPlaceholder(EMPTY_ENTITIES); }
    else { primaryEid = -1; showPlaceholder('Select a single entity to edit its properties.', n + ' entities selected', 'Right-click for actions on all ' + n + '.'); }
    if (push !== false) pushSelectionToEditor();
    // The asset browser applies to ONE entity, so it follows the same single-selection rule the
    // decl editor does.
    var bab = document.getElementById('browseAssetsBtn');
    if (bab) {
      bab.disabled = (n !== 1);
      bab.title = (n === 1) ? 'Browse the asset catalog and apply to this entity'
                            : (n ? 'Select a single entity' : 'Select an entity first');
    }
  }
  function entityIdString(eid) {
    for (var i=0;i<allEntities.length;i++) if (allEntities[i].eid === eid) return allEntities[i].id;
    return '';
  }
  var activeEntitySubTab = 'declaration';
  var lastDescData = null;
  var entityDeclComments = {};
  var pendingCommentRollback = null;

  function setEntitySubTab(name) {
    if (name !== 'declaration' && name !== 'properties' && name !== 'description') name = 'declaration';
    activeEntitySubTab = name;
    var btns = document.querySelectorAll('#entSubtabsBar .tab');
    for (var i = 0; i < btns.length; i++) {
      var on = btns[i].getAttribute('data-ent-tab') === name;
      btns[i].classList.toggle('active', on);
      btns[i].tabIndex = on ? 0 : -1;
      btns[i].setAttribute('aria-selected', on ? 'true' : 'false');
    }
    var declPane = document.getElementById('entTabDecl');
    var propsPane = document.getElementById('entTabProps');
    var descPane = document.getElementById('entTabDesc');
    if (declPane) declPane.hidden = name !== 'declaration';
    if (propsPane) propsPane.hidden = name !== 'properties';
    if (descPane) descPane.hidden = name !== 'description';
    if (name === 'declaration') requestAnimationFrame(refreshDeclScroll);
  }

  function showState(d) {
    acClose();   // selection changed -- drop any completion popup from the previous entity
    if (!d.ok) {
      showPlaceholder('This entity could not be read; select it again.', 'Entity unavailable');
      return;
    }
    var entId = entityIdString(d.eid);
    var decl = declLanguage.naturalize(d.decl || '');
    var savedComments = entId && entityDeclComments[entId];
    if (Array.isArray(savedComments) && savedComments.length && typeof declLanguage.applyComments === 'function') {
      decl = declLanguage.applyComments(decl, savedComments);
    }
    document.getElementById('selInfo').style.display='none';
    document.getElementById('editor').style.display='flex';
    loadedEid = d.eid;
    document.getElementById('fEntityId').value = entId;
    document.getElementById('declText').value = decl;
    document.getElementById('fInherit').value = d.inherit || '';
    document.getElementById('fClassname').value = d.classname || '';
    document.getElementById('fDisplayname').value = d.displayname || '';
    loaded = { decl:decl, inherit:d.inherit||'', classname:d.classname||'', displayname:d.displayname||'' };
    scriptNoteRefresh();   // a Script node, or an object a mod's script drives, says so
    refreshDecl();   // programmatic .value writes fire no 'input' event -- re-tokenize/lint/paint explicitly
    refreshEntityProps(true);
    updateDirty();
    if (typeof pendingJumpProblem !== 'undefined' && pendingJumpProblem && pendingJumpProblem.eid === d.eid) {
      var pj = pendingJumpProblem;
      pendingJumpProblem = null;
      setEntitySubTab('declaration');
      var targetDiag = null;
      for (var pji = 0; pji < declProblems.length; pji++) {
        var cand = declProblems[pji];
        if (cand.tok.line === pj.line && cand.cat === pj.cat) { targetDiag = cand; break; }
      }
      if (!targetDiag && declProblems.length) targetDiag = declProblems[0];
      if (targetDiag) requestAnimationFrame(function () { focusProblem(targetDiag); });
    }
    if (!inheritsRequested) { inheritsRequested = true; post({cmd:'enumInherits'}); }  // full inherit list, once
    post({cmd:'enumClasses', inherit: d.inherit || ''});                                // classes valid for THIS inherit
    requestDesc();
    /* Re-evaluate Apply after state hydration and post-save refresh. */
    abRefreshSelection();
  }
  function requestDesc() {
    post({cmd:'lookupDesc', inherit: document.getElementById('fInherit').value, classname: document.getElementById('fClassname').value});
  }
  function descCardHtml(kind, name, summary, extraHtml) {
    if (!name && !summary) return '';
    return '<div class="ent-desc-card">'
         + '<div class="ent-desc-card-kind">' + esc(kind) + '</div>'
         + (name ? '<div class="ent-desc-card-name">' + esc(name) + '</div>' : '')
         + (summary ? '<div class="desc-summary">' + esc(summary) + '</div>' : '')
         + (extraHtml || '')
         + '</div>';
  }
  function renderDesc(d) {
    lastDescData = d || {};
    var inh = document.getElementById('fInherit').value, cls = document.getElementById('fClassname').value;
    var html = '';
    var lnSchema = typeof lookupLogicNodeSchema === 'function' ? lookupLogicNodeSchema(inh) : null;
    if (lnSchema && !Array.isArray(lnSchema) && (lnSchema.description || lnSchema.label || (lnSchema.inputs && lnSchema.inputs.length) || (lnSchema.outputs && lnSchema.outputs.length))) {
      var pinsHtml = '';
      if ((lnSchema.inputs && lnSchema.inputs.length) || (lnSchema.outputs && lnSchema.outputs.length)) {
        pinsHtml += '<div class="ent-desc-pins">';
        (lnSchema.inputs || []).forEach(function(p){ pinsHtml += '<span class="ent-desc-pin">In: ' + esc(p.label || p.name) + '</span>'; });
        (lnSchema.outputs || []).forEach(function(p){ pinsHtml += '<span class="ent-desc-pin">Out: ' + esc(p.label || p.name) + '</span>'; });
        pinsHtml += '</div>';
      }
      html += descCardHtml('Custom Logic Node', lnSchema.label || inh, lnSchema.description || '', pinsHtml);
    }
    if (inh && lastDescData.inherit && lastDescData.inherit.summary) {
      html += descCardHtml('Inherit', inh, lastDescData.inherit.summary);
    }
    if (cls && lastDescData.class && lastDescData.class.summary) {
      html += descCardHtml('Class', cls, lastDescData.class.summary);
    }
    var bodyEl = document.getElementById('descBody');
    var emptyEl = document.getElementById('descEmpty');
    if (bodyEl) bodyEl.innerHTML = html;
    if (emptyEl) emptyEl.hidden = !!html;
  }
  function curState() {
    return { decl:document.getElementById('declText').value, inherit:document.getElementById('fInherit').value,
             classname:document.getElementById('fClassname').value, displayname:document.getElementById('fDisplayname').value };
  }
  function isDirty() {
    if (!loaded) return false; var c = curState();
    return c.decl!==loaded.decl || c.inherit!==loaded.inherit || c.classname!==loaded.classname || c.displayname!==loaded.displayname;
  }
  // The native class list is scoped to a single inherit. Never present or validate
  // against the last selection's classes while the matching request is in flight.
  var classListInherit = null;
  function classesFor(inherit) { return classListInherit === inherit ? classItems : []; }
  // Validate nonempty class/inherit values against the fetched lists before a native request.
  function fieldProblems(c) {
    var inhBlank = !c.inherit.replace(/\s/g,''), clsBlank = !c.classname.replace(/\s/g,'');
    var inhUnknown = !inhBlank && inheritItems && inheritItems.length > 0 && inheritItems.indexOf(c.inherit) === -1;
    var classes = classesFor(c.inherit);
    var clsUnknown = !clsBlank && classes.length > 0 && classes.indexOf(c.classname) === -1;
    return { inherit: inhBlank ? 'blank' : (inhUnknown ? 'unknown' : null),
             classname: clsBlank ? 'blank' : (clsUnknown ? 'unknown' : null) };
  }
  function syncEntityDirtyIndicator(dirty) {
    var dot = document.getElementById('entDeclDot');
    if (dot) dot.classList.toggle('on', !!dirty);
    var listEl = document.getElementById('entityList');
    if (!listEl) return;
    var prev = listEl.querySelectorAll('.entity-item.ent-dirty');
    for (var i = 0; i < prev.length; i++) {
      prev[i].classList.remove('ent-dirty');
      var oldDot = prev[i].querySelector('.ent-dirty-dot');
      if (oldDot && oldDot.parentNode) oldDot.parentNode.removeChild(oldDot);
    }
    if (dirty && loadedEid >= 0) {
      var row = listEl.querySelector('.entity-item[data-eid="' + loadedEid + '"]');
      if (row) {
        row.classList.add('ent-dirty');
        var dEl = document.createElement('span');
        dEl.className = 'ent-dirty-dot';
        dEl.title = 'Unsaved changes';
        dEl.setAttribute('aria-hidden', 'true');
        row.appendChild(dEl);
      }
    }
  }
  function updateDirty() {
    var d = isDirty();
    var p = fieldProblems(curState());
    document.getElementById('cInherit').classList.toggle('invalid', !!p.inherit);
    document.getElementById('cClassname').classList.toggle('invalid', !!p.classname);
    document.getElementById('saveBtn').disabled = !d || !!p.inherit || !!p.classname;
    var revert = document.getElementById('revertBtn'), changed = revert.disabled !== !d;
    revert.disabled = !d;   // Revert also discards invalid edits.
    document.getElementById('dirtyNote').textContent = d ? 'unsaved changes' : '';
    syncEntityDirtyIndicator(d);
    if (changed && abMounts) abRefreshInspectors();
  }
  function doSave() {
    if (primaryEid < 0 || !isDirty()) return;
    var c = curState();
    var p = fieldProblems(c);
    if (p.inherit || p.classname) {
      // this is a LOCAL check against the enum lists we already fetched -- distinct from the native "Save
      // refused" round-trip (saveResult result:0), which is the backend's own +0x268 morph-guard verdict.
      var msg = (p.inherit === 'blank' || p.classname === 'blank')
        ? "Classname and Inherit can't be blank"
        : "Unrecognized Inherit/Classname (not in the known list) -- pick one from the dropdown";
      toast(msg, 'err');
      return;
    }
    var entId = entityIdString(primaryEid);
    if (entId && typeof declLanguage.extractComments === 'function') {
      var prevComments = Object.prototype.hasOwnProperty.call(entityDeclComments, entId) ? entityDeclComments[entId] : undefined;
      var nextComments = declLanguage.extractComments(c.decl);
      pendingCommentRollback = { entityId: entId, prev: prevComments };
      if (nextComments.length) entityDeclComments[entId] = nextComments;
      else delete entityDeclComments[entId];
      if (nextComments.length || prevComments !== undefined) {
        var patch = {};
        patch['__decl_comment:' + entId] = nextComments.length ? nextComments : null;
        post({ cmd: 'settingsApply', scope: 'declComments', changesJson: JSON.stringify(patch) });
      }
    } else {
      pendingCommentRollback = null;
    }
    post({ cmd:'save', eid:primaryEid, decl:c.decl, classname:c.classname, inherit:c.inherit, displayname:c.displayname });
    return true;
  }
  function doRevert() {
    if (!loaded) return;
    $('declText').value = loaded.decl;
    $('fInherit').value = loaded.inherit;
    $('fClassname').value = loaded.classname;
    $('fDisplayname').value = loaded.displayname;
    scriptNoteRefresh(); refreshDecl(); refreshEntityProps(true); updateDirty(); abRefreshSelection();
    if (classListInherit !== loaded.inherit) post({cmd:'enumClasses', inherit: loaded.inherit});
    requestDesc();
  }

  function clearMapDeclCheck() {
    mapCheckInFlight = false;
    var panel = document.getElementById('mapProblemsPanel');
    var btn = document.getElementById('checkMapDeclsBtn');
    if (panel) { panel.hidden = true; }
    var listEl = document.getElementById('mapProblemsList');
    if (listEl) listEl.innerHTML = '';
    if (btn) {
      var hasEnts = typeof allEntities !== 'undefined' && Array.isArray(allEntities) && allEntities.length > 0;
      btn.disabled = !hasEnts;
    }
  }
  function syncEntityListContext() {
    declEntityPeekCache = Object.create(null);
    var btn = document.getElementById('checkMapDeclsBtn');
    if (btn && !mapCheckInFlight) {
      var hasEnts = typeof allEntities !== 'undefined' && Array.isArray(allEntities) && allEntities.length > 0;
      btn.disabled = !hasEnts;
    }
    if (typeof loaded === 'object' && loaded) refreshDecl();
  }
  function jumpToMapProblem(prob) {
    if (!prob || typeof prob.eid !== 'number') return;
    setEntitySubTab('declaration');
    if (loadedEid === prob.eid) {
      var hit = null;
      for (var i = 0; i < declProblems.length; i++) {
        if (declProblems[i].tok.line === prob.line && declProblems[i].cat === prob.cat) { hit = declProblems[i]; break; }
      }
      if (!hit && declProblems.length) hit = declProblems[0];
      if (hit) focusProblem(hit);
      return;
    }
    pendingJumpProblem = prob;
    selectedEids = {};
    selectedEids[prob.eid] = true;
    anchorEid = prob.eid;
    primaryEid = prob.eid;
    var vIdx = visibleEids.indexOf(prob.eid);
    if (vIdx >= 0) ensureEntityIndexVisible(vIdx);
    updateSelDom();
    refreshEditorForSelection();
  }
  function runMapDeclAudit(items) {
    var panel = document.getElementById('mapProblemsPanel');
    var summaryEl = document.getElementById('mapProblemsSummary');
    var listEl = document.getElementById('mapProblemsList');
    if (!panel || !summaryEl || !listEl) return;
    var mapEnts = [];
    for (var m = 0; m < items.length; m++) {
      if (items[m].id && !isFilterUtilityEntity(items[m])) mapEnts.push(stripEntityNoModule(items[m].id));
    }
    var showHidden = !!(document.getElementById('showHidden') && document.getElementById('showHidden').checked);
    var rows = [], errs = 0, crashes = 0, warns = 0, checked = 0;
    for (var i = 0; i < items.length; i++) {
      var ent = items[i];
      if (isFilterUtilityEntity(ent) || (!showHidden && ent.hidden)) continue;
      checked++;
      var decl = declLanguage.naturalize(ent.decl || '');
      var toks = declLanguage.tokenize(decl);
      var parsed = declLanguage.parse(toks);
      var inhLow = String(ent.inherit || '').toLowerCase();
      var inhEntry = declInheritCtxCache[inhLow];
      var ctx = {
        inheritedLists: (inhEntry && inhEntry.data && inhEntry.data.lists) || null,
        mapEntities: mapEnts,
        selfEntityId: stripEntityNoModule(ent.id || '')
      };
      declLanguage.checkSchema(parsed.rootEntries, ent.classname || '', parsed.diags, ent.inherit || '',
                               declProperties(ent.inherit || '', decl), ctx);
      for (var j = 0; j < parsed.diags.length; j++) {
        var dg = parsed.diags[j];
        if (dg.sev === 'err') { errs++; if (dg.crash) crashes++; } else warns++;
        rows.push({
          eid: ent.eid,
          id: ent.id || '',
          name: ent.displayname || '',
          sev: dg.sev,
          crash: !!dg.crash,
          cat: dg.cat,
          line: dg.tok.line,
          msg: dg.msg
        });
      }
    }
    rows.sort(function (a, b) {
      return (b.crash ? 1 : 0) - (a.crash ? 1 : 0) ||
             (a.sev === 'err' ? 0 : 1) - (b.sev === 'err' ? 0 : 1) ||
             a.eid - b.eid || a.line - b.line;
    });
    if (!rows.length) {
      summaryEl.innerHTML = '<span class="n-ok">No problems across ' + checked + ' entit' + (checked === 1 ? 'y' : 'ies') + '</span>';
      listEl.innerHTML = '';
    } else {
      var parts = [];
      if (errs) {
        if (crashes === errs) parts.push('<span class="n-err">' + crashes + ' play-crash error' + (crashes > 1 ? 's' : '') + '</span>');
        else if (crashes > 0) parts.push('<span class="n-err">' + errs + ' errors (' + crashes + ' play-crash)</span>');
        else parts.push('<span class="n-err">' + errs + ' error' + (errs > 1 ? 's' : '') + '</span>');
      }
      if (warns) parts.push('<span class="n-warn">' + warns + ' warning' + (warns > 1 ? 's' : '') + '</span>');
      summaryEl.innerHTML = parts.join(' &middot; ') + ' across ' + checked + ' entities';
      listEl.innerHTML = rows.map(function (r, idx) {
        var entLbl = shortEntityIdLabel(r.id, r.name);
        return '<div class="map-prob-row" role="button" tabindex="0" data-mp-idx="' + idx + '" title="' +
          esc(stripEntityNoModule(r.id) + ' (Ln ' + (r.line + 1) + '): ' + r.msg) + '">' +
          '<span class="sev ' + r.sev + '">' + iconSvg(r.sev === 'err' ? 'triangle-alert' : 'circle-info') + '</span>' +
          '<span class="map-prob-ent">' + esc(entLbl) + '</span>' +
          '<span class="map-prob-msg">' + esc(r.msg) + '</span></div>';
      }).join('');
      var domRows = listEl.querySelectorAll('.map-prob-row');
      Array.prototype.forEach.call(domRows, function (el, idx) {
        el.addEventListener('click', function () { jumpToMapProblem(rows[idx]); });
        el.addEventListener('keydown', function (e) {
          if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); jumpToMapProblem(rows[idx]); }
        });
      });
    }
    panel.hidden = false;
  }
  function onMapDeclSnapshot(d) {
    mapCheckInFlight = false;
    var btn = document.getElementById('checkMapDeclsBtn');
    if (btn) {
      var hasEnts = typeof allEntities !== 'undefined' && Array.isArray(allEntities) && allEntities.length > 0;
      btn.disabled = !hasEnts;
    }
    if (!d || !d.ok) {
      if (typeof toast === 'function') toast('Could not read map declarations. Open a map in the SnapMap editor first.', 'warn');
      return;
    }
    var items = Array.isArray(d.entities) ? d.entities : [];
    var uniqueInherits = Object.create(null), pending = 0;
    for (var i = 0; i < items.length; i++) {
      var inh = String(items[i].inherit || '').trim();
      if (!inh || isFilterUtilityEntity(items[i])) continue;
      var low = inh.toLowerCase();
      if (uniqueInherits[low]) continue;
      uniqueInherits[low] = inh;
    }
    var keys = Object.keys(uniqueInherits);
    for (var k = 0; k < keys.length; k++) {
      var slug = uniqueInherits[keys[k]];
      var cached = declInheritCtxCache[keys[k]];
      if (!cached || cached.loading) {
        pending++;
        ensureInheritContext(slug, function () {
          pending--;
          if (pending === 0) runMapDeclAudit(items);
        });
      }
    }
    if (pending === 0) runMapDeclAudit(items);
  }
  var entityPropsInspector = null;
  var entityPropsSyncing = false;
  var logicNodeSchemas = {};

  var BUILTIN_ENTITY_PROP_SCHEMAS = {
    give_weapon: {
      label: 'Give Weapon',
      description: 'Configure how this action grants the weapon to the player.',
      properties: [
        {
          key: 'play_pickup_animation',
          label: 'Play Pickup Animation',
          type: 'bool',
          defaultValue: false,
          description: 'Play the weapon\'s first-time pickup intro animation when granted, if the weapon defines one.'
        },
        {
          key: 'starting_ammo',
          label: 'Starting Ammo',
          type: 'int',
          min: -1,
          max: 9999,
          defaultValue: -1,
          description: 'Override ammo granted with this weapon (-1 keeps the weapon default).'
        }
      ]
    },
    weapon_pickup: {
      label: 'Weapon Pickup',
      description: 'Shared Weapon archetype properties applied when a player collects this pickup.',
      properties: [
        {
          key: 'play_pickup_animation',
          label: 'Play Pickup Animation',
          type: 'bool',
          defaultValue: false,
          description: 'Play the weapon\'s first-time pickup intro animation when picked up, if the weapon defines one.'
        },
        {
          key: 'starting_ammo',
          label: 'Starting Ammo',
          type: 'int',
          min: -1,
          max: 9999,
          defaultValue: -1,
          description: 'Override ammo given when picked up (-1 keeps the weapon default).'
        }
      ]
    }
  };

  function lookupLogicNodeSchema(inherit, declText) {
    if (!inherit) return null;
    if (String(inherit).toLowerCase() === 'custom/player_hud' && typeof SnapmapTypedInspector !== 'undefined')
      return SnapmapTypedInspector.playerHudSchema(declText, logicNodeSchemas['custom/player_hud']);
    if (String(inherit).toLowerCase() === 'custom/player_skin' && typeof SnapmapTypedInspector !== 'undefined')
      return SnapmapTypedInspector.playerSkinSchema(declText, logicNodeSchemas['custom/player_skin']);
    if (Object.prototype.hasOwnProperty.call(logicNodeSchemas, inherit)) return logicNodeSchemas[inherit];
    var lower = String(inherit).toLowerCase();
    for (var k in logicNodeSchemas) {
      if (Object.prototype.hasOwnProperty.call(logicNodeSchemas, k) && k.toLowerCase() === lower) {
        return logicNodeSchemas[k];
      }
    }
    if (lower === 'snapmaps/action/player/give_weapon' || lower === 'snapmaps/action/player/give_inventory_item') {
      return BUILTIN_ENTITY_PROP_SCHEMAS.give_weapon;
    }
    if (lower.indexOf('snapmaps/pickups/weapons/') === 0) {
      return BUILTIN_ENTITY_PROP_SCHEMAS.weapon_pickup;
    }
    var txt = typeof declText === 'string' ? declText : '';
    if (/\bspawnerEntityPair\b/.test(txt) && /\buseableComponentDecl\b/.test(txt) &&
        (lower.indexOf('mods/') === 0 || lower.indexOf('weapon') >= 0 || /"weapon\//i.test(txt))) {
      return BUILTIN_ENTITY_PROP_SCHEMAS.weapon_pickup;
    }
    if (/\bpickupBecomesUsedEvent\s*=\s*true\b/.test(txt) && /\buseableComponentDecl\b/.test(txt)) {
      return BUILTIN_ENTITY_PROP_SCHEMAS.weapon_pickup;
    }
    return null;
  }

  function refreshEntityProps(resetBase) {
    var host = document.getElementById('entityPropsHost');
    var badge = document.getElementById('entityPropsBadge');
    var intro = document.getElementById('entityPropsIntro');
    if (!host || typeof SnapmapTypedInspector === 'undefined') return;
    var declText = document.getElementById('declText').value;
    var inherit = document.getElementById('fInherit').value;
    var schemaObj = lookupLogicNodeSchema(inherit, declText);
    var schemaFields = schemaObj ? (Array.isArray(schemaObj) ? schemaObj : schemaObj.properties) : null;
    var extracted = SnapmapTypedInspector.declProps.extractShProps(declText, schemaFields);
    if (intro) {
      if (schemaObj && !Array.isArray(schemaObj) && (schemaObj.label || schemaObj.description)) {
        intro.innerHTML = (schemaObj.label ? '<div class="ent-props-intro-title">' + esc(schemaObj.label) + '</div>' : '')
                        + (schemaObj.description ? '<div class="ent-props-intro-desc">' + esc(schemaObj.description) + '</div>' : '');
        intro.hidden = false;
      } else {
        intro.innerHTML = '';
        intro.hidden = true;
      }
    }
    if (!extracted.active) {
      host.hidden = true;
      if (badge) { badge.textContent = '0'; badge.hidden = true; }
      if (entityPropsInspector) entityPropsInspector.setState([], {}, true);
      syncEntityPropsEmptyState();
      return;
    }
    var fields = extracted.fields.map(function (f) {
      if (f.description) return f;
      return Object.assign({}, f, { description: 'Custom property stored in this entity\'s declaration.' });
    });
    host.hidden = false;
    if (badge) { badge.textContent = String(fields.length); badge.hidden = false; }
    if (!entityPropsInspector) {
      entityPropsInspector = SnapmapTypedInspector.mount(host, {
        document: document,
        fields: fields,
        values: extracted.values,
        layout: 'settings',
        showReset: false,
        showGroups: false,
        emptyText: 'No properties on this entity.',
        onChange: function (key, value, model) {
          entityPropsSyncing = true;
          try {
            var field = model.getField(key);
            var ta = document.getElementById('declText');
            ta.value = SnapmapTypedInspector.declProps.updateShPropKey(ta.value, key, value, field);
            refreshDecl();
            updateDirty();
          } finally {
            entityPropsSyncing = false;
          }
        }
      });
    } else {
      var prevFields = entityPropsInspector.getModel().getFields();
      var sameShape = !resetBase && prevFields.length === fields.length;
      if (sameShape) {
        for (var i = 0; i < prevFields.length; i++) {
          if (prevFields[i].key !== fields[i].key || prevFields[i].type !== fields[i].type || prevFields[i].description !== fields[i].description) {
            sameShape = false;
            break;
          }
        }
      }
      if (sameShape) entityPropsInspector.syncValues(extracted.values);
      else entityPropsInspector.setState(fields, extracted.values, resetBase !== false);
    }
    syncEntityPropsEmptyState();
  }


  function initEntitiesEditor() {
    if (typeof document === 'undefined') return;
  var taEl = $('declText');
  if (typeof ResizeObserver === 'function') new ResizeObserver(refreshDeclScroll).observe(taEl);
  taEl.addEventListener('input', function(e){
    refreshDecl();
    if (acEditing || e.isComposing) { acClose(); return; }
    var ch = e.data;
    if (ch === '=') acOpen(true, true);
    else if (ch && /^[A-Za-z_0-9"/.-]$/.test(ch)) acOpen(false);
    else if (acItems.length || acPending) acOpen(false);
    else acClose();
  });
  taEl.addEventListener('scroll', function(){ refreshDeclScroll(); acClose(); });
  taEl.addEventListener('mousedown', acClose);
  taEl.addEventListener('blur', function(){ setTimeout(acClose, 120); });
  taEl.addEventListener('keydown', function(e){
    if (e.isComposing) return;
    if (e.key === 'F8') { e.preventDefault(); nextProblem(e.shiftKey); return; }
    if (e.ctrlKey && e.code === 'Space') { e.preventDefault(); acOpen(true); return; }
    // Tab indents text; Shift+Tab outdents the selected lines. Use insertText to retain
    // the textarea undo stack and input events. An open completion popup owns Tab instead.
    if (e.key === 'Tab' && !acItems.length) {
      e.preventDefault();
      var v = this.value, s = this.selectionStart, en = this.selectionEnd;
      var hasNl = v.slice(s, en).indexOf('\n') !== -1;
      if (!e.shiftKey && !hasNl) {
        document.execCommand('insertText', false, '\t');
      } else {
        // block indent/outdent: expand to whole lines, rewrite the block, keep it selected
        var ls = v.lastIndexOf('\n', s - 1) + 1;
        var le = v.indexOf('\n', en === s ? en : en - 1); if (le === -1) le = v.length;
        var block = v.slice(ls, le);
        var lines = block.split('\n');
        var out = e.shiftKey ? lines.map(function(l){ return l.replace(/^(\t| {1,4})/, ''); }).join('\n')
                             : lines.map(function(l){ return '\t' + l; }).join('\n');
        if (out !== block) {
          this.setSelectionRange(ls, le);
          document.execCommand('insertText', false, out);
          this.setSelectionRange(ls, ls + out.length);
        } else {
          this.setSelectionRange(s, en);   // nothing to outdent -- restore the caret/selection untouched
        }
      }
      return;
    }
    if (e.key === 'Escape' && acPending) { e.preventDefault(); acClose(); return; }
    if (!acItems.length) return;
    if (e.key === 'ArrowDown') { e.preventDefault(); acActive = Math.min(acItems.length - 1, acActive + 1); acRender(); }
    else if (e.key === 'ArrowUp') { e.preventDefault(); acActive = Math.max(0, acActive - 1); acRender(); }
    else if (e.key === 'Enter' || e.key === 'Tab') { e.preventDefault(); acAccept(); }
    else if (e.key === 'Escape') { e.preventDefault(); acClose(); }
    else if (/^(ArrowLeft|ArrowRight|Home|End|PageUp|PageDown)$/.test(e.key) || e.ctrlKey || e.metaKey) acClose();
  });

  /* Entity rows are replaced as the virtual window moves. Delegate once from the stable scroller
     instead of allocating two listeners for every entity on every list publication. */
  var entityListEl = document.getElementById('entityList');
  entityListEl.addEventListener('mousedown', function(ev){
    var modHead = ev.target.closest ? ev.target.closest('.ent-mod-head') : null;
    if (modHead) {
      if (ev.button !== 0) return;
      var key = modHead.getAttribute('data-mod-key');
      if (key) {
        if (entClosedModules[key]) delete entClosedModules[key];
        else entClosedModules[key] = true;
        renderList();
      }
      return;
    }
    var row = ev.target.closest ? ev.target.closest('.entity-item') : null;
    if (row) onRowMouseDown.call(row, ev);
  });
  entityListEl.addEventListener('contextmenu', function(ev){
    var row = ev.target.closest ? ev.target.closest('.entity-item') : null;
    if (row) onRowContext.call(row, ev);
  });
  entityListEl.addEventListener('scroll', function(){
    hideCtx();
    if (entityScrollQueued) return;
    entityScrollQueued = true;
    requestAnimationFrame(function(){ entityScrollQueued = false; renderEntityWindow(false); });
  });

  document.getElementById('filterBox').addEventListener('input', renderList);
  // Arrow keys move the entity selection from the list's filter box or when nothing owns them;
  // a text field, list box, dialog or menu keeps its own keys.
  function entityArrows(e){
    if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp') return;
    if (document.getElementById('panel-entities').style.display === 'none') return;
    e.preventDefault();
    moveEntitySelection(e.key === 'ArrowDown' ? 1 : -1);
  }
  document.getElementById('filterBox').addEventListener('keydown', entityArrows);
  document.addEventListener('keydown', function(e){
    if (dialogs.count() || pageKeys.belongsToControl(e.target)) return;
    entityArrows(e);
  });
  document.getElementById('saveBtn').addEventListener('click', doSave);
  document.getElementById('copyIdBtn').addEventListener('click', function(){
    var v = document.getElementById('fEntityId').value;
    if (v) { copyText(v); toast('Copied ID', 'ok'); }
  });
  document.getElementById('revertBtn').addEventListener('click', doRevert);
  // Ctrl/Cmd+S saves only while focus is inside the state editor.
  document.addEventListener('keydown', function(e){
    if ((e.ctrlKey || e.metaKey) && !e.altKey && e.key.toLowerCase() === 's'
        && document.getElementById('editor').contains(document.activeElement)) {
      e.preventDefault();
      doSave();
    }
  });
  ['declText','fDisplayname'].forEach(function(id){ document.getElementById(id).addEventListener('input', updateDirty); });
  document.getElementById('declText').addEventListener('input', function(){ if (!entityPropsSyncing) refreshEntityProps(false); });
  // the decl checker's schema scope follows the Classname field -- re-lint on typing (a combo PICK sets
  // .value programmatically, no 'input' event, so the classCombo onPick below also calls refreshDecl)
  document.getElementById('fClassname').addEventListener('input', refreshDecl);
  document.getElementById('fDisplayname').addEventListener('input', abRefreshSelection);
  function inheritChanged() {
    refreshDecl(); refreshEntityProps(true); updateDirty(); abRefreshSelection();
    post({cmd:'enumClasses', inherit: $('fInherit').value});
    requestDesc();
  }
  inheritCombo = Combo('cInherit', function(){ return inheritItems; },
    function(){ refreshDecl(); updateDirty(); }, inheritChanged);
  classCombo = Combo('cClassname', function(){ return classesFor($('fInherit').value); }, function(){ updateDirty(); abRefreshSelection(); },
    function(){ updateDirty(); refreshDecl(); abRefreshSelection(); requestDesc(); });
  document.getElementById('fInherit').addEventListener('change', inheritChanged);
  document.getElementById('fClassname').addEventListener('change', requestDesc);
  // Entity state 3-tab bar (Declaration / Properties / Description), synced across inline & expanded modal.
  function bindEntitySubTabs() {
    var btns = document.querySelectorAll('#entSubtabsBar .tab');
    for (var i = 0; i < btns.length; i++) {
      (function (btn, idx) {
        btn.addEventListener('click', function () {
          setEntitySubTab(btn.getAttribute('data-ent-tab'));
        });
        btn.addEventListener('keydown', function (e) {
          if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
            e.preventDefault();
            var next = btns[(idx + (e.key === 'ArrowRight' ? 1 : -1) + btns.length) % btns.length];
            next.focus();
            setEntitySubTab(next.getAttribute('data-ent-tab'));
          }
        });
      }(btns[i], i));
    }
  }
  bindEntitySubTabs();
  var checkMapBtn = document.getElementById('checkMapDeclsBtn');
  if (checkMapBtn) {
    checkMapBtn.addEventListener('click', function () {
      if (mapCheckInFlight) return;
      mapCheckInFlight = true;
      checkMapBtn.disabled = true;
      post({cmd: 'checkMapEntities'});
    });
  }
  var mapProbsClose = document.getElementById('mapProblemsCloseBtn');
  if (mapProbsClose) {
    mapProbsClose.addEventListener('click', function () {
      var panel = document.getElementById('mapProblemsPanel');
      if (panel) panel.hidden = true;
    });
  }

  }


if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    declLanguage: declLanguage,
    isFilterUtilityEntity: isFilterUtilityEntity,
    entityModuleOf: entityModuleOf,
    DELETE_STATUS: DELETE_STATUS,
    DELETE_BUSY_HOLDING: DELETE_BUSY_HOLDING,
    deleteResultMessage: deleteResultMessage,
    BUILTIN_ENTITY_PROP_SCHEMAS: BUILTIN_ENTITY_PROP_SCHEMAS,
    lookupLogicNodeSchema: lookupLogicNodeSchema,
    fieldProblems: fieldProblems,
    descCardHtml: descCardHtml,
    initEntitiesEditor: initEntitiesEditor
  };
}
