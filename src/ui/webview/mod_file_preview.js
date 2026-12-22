/* Mod Details hosts the regular Asset Workbench stages. The extra picker is
 * only for files that contain many inspectable materials or sound events. */
var modFilePreview = (function () {
  'use strict';
  var serial = 0, replies = new Map();
  var extensions = {bimage:'image', mega2:'material', bnk:'sound', bmodel:'bmodel',
    bmd6model:'model', bcm:'clipmodel', bmd6anim:'animation', bmd6skl:'skeleton',
    dmodel:'model', pmodel:'model'};

  function receive(message) {
    if (!message || message.kind !== 'assetResult' || !replies.has(message.id)) return false;
    var cb = replies.get(message.id);
    replies.delete(message.id);
    cb(message);
    return true;
  }
  function mount(pane, file, previewId, env, reveal) {
    var ext = file.path.split('.').pop().toLowerCase();
    if (!previewId || !Object.prototype.hasOwnProperty.call(extensions, ext)) return null;
    var type = file.module ? 'module' : extensions[ext], asset = env.assetType(type);
    if (!asset) return null;
    var bank = ext === 'bnk', atlas = ext === 'mega2';
    var current = null, dead = false, pending = new Set(), wb;
    var observer, resizing, queued = [], inflight = 0, thumbs = new Map();
    var split = pane.parentNode, tree = split.querySelector('.mf-tree');
    function node(parent, tag, cls, text) {
      var n = document.createElement(tag);
      if (cls) n.className = cls;
      if (text !== undefined) n.textContent = text;
      if (parent) parent.appendChild(n);
      return n;
    }
    function button(parent, icon, title, fn) {
      var b = node(parent, 'button', 'btn icon icon-button tl-tool');
      b.type = 'button';
      b.innerHTML = env.iconSvg(icon);
      b.title = title;
      b.setAttribute('aria-label', title);
      b.addEventListener('click', fn);
      return b;
    }
    /* Asset requests share a single queue. Reserve a distinct range for these
       replies and forget them all on teardown, including pending thumbnails. */
    function send(stage, action, name, kind, args, item, done) {
      if (dead) return;
      var id = 0x40000000 + (++serial % 0x3fffffff);
      pending.add(id);
      replies.set(id, function (msg) {
        pending.delete(id);
        if (!dead) done(msg);
      });
      if (!file.module) {
        args.modPreview = previewId;
        args.modFile = file.path;
      }
      if (item) args.modItem = item.id;
      env.post({cmd:'assetRequest', id:id, op:'inspect', stage:stage, action:action,
                name:name, assetKind:kind, args:JSON.stringify(args)});
    }
    function post(msg) {
      if (msg.cmd !== 'assetRequest' || msg.op !== 'inspect') return;
      send(msg.stage, msg.action, msg.name, msg.assetKind, JSON.parse(msg.args || '{}'), current, function (reply) {
        wb.dispatch(Object.assign({}, reply, {id:msg.id}));
      });
    }
    var root = node(pane, 'div', 'mf-preview ab-workbench');
    var bar = node(root, 'div', 'tl-toolbar ab-toolbar');
    var tools = node(bar, 'div', 'ab-stage-tools');
    var actions = node(bar, 'div', 'mf-preview-actions');
    var inspector = node(null, 'aside', 'mf-inspector ab-inspector');
    inspector.hidden = true;
    split.insertBefore(inspector, pane);
    var back = node(inspector, 'button', 'btn st-btn small mf-back');
    back.type = 'button';
    back.innerHTML = env.iconSvg('chevron-left') + (file.module ? 'Preview' : 'Files');
    back.onclick = function () { inspect(false); };
    var drawer = node(inspector, 'div', 'ab-insp-scroll');
    var details = button(actions, 'sliders', 'Inspector', function () { inspect(inspector.hidden); });
    details.setAttribute('aria-pressed', 'false');
    var expand = button(actions, 'maximize-2', 'Expand preview', function () {
      var on = !split.classList.contains('mf-expanded');
      inspect(false);
      split.classList.toggle('mf-expanded', on);
      expand.innerHTML = env.iconSvg(on ? 'minimize-2' : 'maximize-2');
      expand.title = on ? 'Show file tree' : 'Expand preview';
      expand.setAttribute('aria-label', expand.title);
      expand.setAttribute('aria-pressed', String(on));
      wb.resize();
    });
    function refreshInspector() {
      if (!inspector.hidden && !dead) wb.renderInspector(drawer, null);
    }
    function inspect(on) {
      if (on && split.classList.contains('mf-expanded')) expand.click();
      if (tree) tree.hidden = on;
      inspector.hidden = !on;
      details.setAttribute('aria-pressed', String(on));
      refreshInspector();
      wb.resize();
    }
    var canvas = node(root, 'div', 'ab-stage-canvas');
    var transport = node(root, 'div', 'ab-transport');
    transport.hidden = true;
    wb = assetsWorkbench.createWorkbench({
      hosts:{toolbar:tools, canvas:canvas, transport:transport},
      helpers:{post:post, copy:env.copy, toast:env.toast, iconSvg:env.iconSvg},
      extendContext:function (ctx) { ctx.localFile = !file.module; },
      refreshInspector:refreshInspector
    });
    if (typeof ResizeObserver === 'function') {
      resizing = new ResizeObserver(function () { if (!dead) wb.resize(); });
      resizing.observe(canvas);
    }
    function show(item) {
      current = item;
      var name = item ? item.name.replace(/\.decl$/i,'') : file.path;
      wb.show({type:type, kind:asset.kind, assetKind:asset.kind, path:bank && item && item.path ? 'play_' + name : item && item.path || name,
               source:'mod', label:name, typeLabel:asset.label});
      refreshInspector();
    }
    function pump() {
      while (!dead && inflight < 2 && queued.length) {
        var tile = queued.shift();
        if (!tile.isConnected || !tile.inView || tile.done || tile.busy) continue;
        thumbnail(tile);
      }
    }
    function thumbnail(tile) {
      var item = tile.item;
      inflight++; tile.busy = true;
      send('material','channel',file.path,0,{channel:'full',max:96},item,function (msg) {
        inflight--; tile.busy = false;
        if (msg.ok && msg.data && msg.data.uri) {
          if (thumbs.size >= 80) thumbs.delete(thumbs.keys().next().value);
          thumbs.set(item.id,msg.data.uri);
          tile.firstChild.src = msg.data.uri;
          tile.done = true;
        } else tile.firstChild.hidden = true;
        pump();
      });
    }
    function picker(items) {
      var panel = node(root, 'div', 'mf-picker' + (atlas ? ' mf-atlas' : ''));
      var head = node(panel, 'div', 'mf-picker-head');
      var field = node(head,'div','search-field');
      field.innerHTML = env.iconSvg('search');
      var filter = node(field, 'input', '');
      filter.type = 'text';
      filter.placeholder = bank ? 'Filter events...' : 'Filter materials...';
      filter.setAttribute('aria-label', bank ? 'Filter events' : 'Filter materials');
      var summary = node(head,'div','mf-label');
      var label = node(summary,'span','');
      var jump = button(summary,'file-code','View declaration',function () { if (current && current.path) reveal(current.path); });
      var list = node(panel, 'div', 'mf-choices list');
      list.setAttribute('role','group');
      list.setAttribute('aria-label', bank ? 'Sound events' : 'Materials');
      var selected = null;
      function pick(row) {
        if (selected) selected.setAttribute('aria-pressed','false');
        selected = row;
        row.setAttribute('aria-pressed','true');
        label.textContent = row.item.name.replace(/\.decl$/i,'');
        label.title = row.title;
        jump.disabled = !row.item.path;
        jump.title = row.item.path ? 'View ' + row.item.path : 'No local declaration';
        if (current !== row.item) show(row.item);
      }
      if (atlas) observer = new IntersectionObserver(function (entries) {
        entries.forEach(function (e) {
          e.target.inView = e.isIntersecting;
          if (e.isIntersecting) queued.push(e.target);
        });
        pump();
      }, {root:list});
      var names = new Set(), duplicates = new Set();
      items.forEach(function (it) { if (names.has(it.name)) duplicates.add(it.name); names.add(it.name); });
      /* Use the varying part of atlas names under thumbnails. The selected
         item's full name stays visible above the grid. */
      var prefix = atlas && items.length > 1 ? items[0].name : '';
      items.forEach(function (it) {
        while (prefix && it.name.indexOf(prefix) !== 0) prefix = prefix.slice(0,-1);
      });
      prefix = prefix.slice(0,prefix.lastIndexOf('_') + 1);
      function populate() {
        var q = filter.value.trim().toLowerCase();
        if (observer) observer.disconnect();
        queued = [];
        selected = null;
        list.textContent = '';
        var fragment = document.createDocumentFragment();
        items.forEach(function (it) {
          if (q && (it.path || it.name).toLowerCase().indexOf(q) < 0) return;
          var row = node(fragment,'button','mf-choice');
          row.type = 'button';
          row.item = it;
          row.title = it.path || it.name;
          row.setAttribute('aria-pressed',String(current === it));
          if (current === it) selected = row;
          if (atlas) {
            var img = node(row,'img','');
            img.alt = '';
            if (thumbs.has(it.id)) { img.src = thumbs.get(it.id); row.done = true; }
            else observer.observe(row);
          } else row.innerHTML = env.iconSvg('volume-2');
          node(row,'span','', (duplicates.has(it.name) ? it.path : it.name.slice(prefix.length)).replace(/\.decl$/i,''));
          row.onclick = function () { pick(row); };
        });
        list.appendChild(fragment);
        list.scrollTop = 0;
        if (!list.children.length) node(list,'div','list-empty',bank ? 'No matching events.' : 'No matching materials.');
        else if (!current) pick(list.firstChild);
      }
      filter.addEventListener('input',populate);
      list.addEventListener('keydown',function (e) {
        if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp') return;
        var row = e.key === 'ArrowDown' ? e.target.nextElementSibling : e.target.previousElementSibling;
        if (row && row.item) { e.preventDefault(); row.focus(); pick(row); }
      });
      populate();
    }
    if (bank || atlas) {
      bar.hidden = true;
      canvas.setAttribute('aria-busy','true');
      send(bank?'audio':'material',bank?'info':'meta',file.path,asset.kind,{modList:1},null,function (msg) {
        canvas.setAttribute('aria-busy','false');
        var items = msg.ok && msg.data && msg.data.items;
        if (!items || !items.length) {
          node(canvas,'div','ab-stage-empty',msg.error || 'This file has no items to preview.');
          return;
        }
        var order = new Intl.Collator(undefined,{numeric:true});
        items.sort(function (a,b) { return order.compare(a.name.replace(/\.decl$/i,''), b.name.replace(/\.decl$/i,'')); });
        bar.hidden = false;
        picker(items);
      });
    } else show(null);
    if (file.modelName) {
      var name = node(root,'div','mf-alias');
      node(name,'span','st-mono',file.modelName).title = file.modelName;
      button(name,'copy','Copy model name', function () { env.copy(file.modelName); env.toast('Copied model name.', 'ok'); });
    }
    return function () {
      dead = true;
      pending.forEach(function (id) { replies.delete(id); });
      if (observer) observer.disconnect();
      if (resizing) resizing.disconnect();
      wb.unmount();
      if (tree) tree.hidden = false;
      split.classList.remove('mf-expanded');
      inspector.remove();
    };
  }
  return {mount:mount,receive:receive};
})();
