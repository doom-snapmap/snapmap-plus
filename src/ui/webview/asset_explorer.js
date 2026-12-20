/* Expanded Asset Workbench. The live stage stays mounted. All camera state, input
 * listeners and native selections belong to one dialog lifetime. */
(function () {
  'use strict';

  // pm_normalViewHeight is in game units. Metres are a convenience for readouts.
  const METRE = 52.4934, EYE = 83, PACE = 180;
  const UP = [0, 0, 1], DEG = Math.PI / 180, SVG = 'http://www.w3.org/2000/svg';
  const lastFlights = new Map();
  // A chosen local mod survives closing the viewer for placement, but never a Studio restart.
  let lastDestination = {id: 'managed', name: 'Extracted Assets'};
  let nextSession = 0;

  function node(tag, cls, text) {
    const el = document.createElement(tag);
    if (cls) el.className = cls;
    if (text != null) el.textContent = text;
    return el;
  }
  function row(cls, ...children) {
    const el = node('div', cls);
    el.append(...children);
    return el;
  }
  function icon(name) {
    const el = document.createElementNS(SVG, 'svg'), use = document.createElementNS(SVG, 'use');
    el.setAttribute('class', 'ui-icon');
    el.setAttribute('aria-hidden', 'true');
    use.setAttribute('href', '#icon-' + name);
    el.append(use);
    return el;
  }
  function button(text, action, glyph, cls = '') {
    const el = node('button', 'btn st-btn ' + cls);
    el.type = 'button';
    if (glyph) el.append(icon(glyph));
    el.append(text);
    el.onclick = action;
    return el;
  }
  function tool(title, glyph, action) {
    const el = button('', action, glyph);
    el.className = 'btn icon icon-button';
    el.title = title;
    el.setAttribute('aria-label', title);
    return el;
  }
  function field(label, input) {
    const el = node('label', 'ae-field');
    el.append(node('span', '', label), input);
    return el;
  }
  function input(type, value, update) {
    const el = node('input');
    el.type = type;
    el.value = value;
    el.oninput = () => update(el.value);
    return el;
  }
  function choice(options, current, update) {
    const el = node('select');
    for (const [id, label] of options) el.append(new Option(label, id));
    el.value = current;
    el.onchange = () => update(el.value);
    return el;
  }
  function checkbox(label, value, update) {
    const el = node('label', 'ae-check'), check = node('input');
    check.type = 'checkbox';
    check.checked = value;
    check.onchange = () => update(check.checked);
    el.append(check, label);
    return el;
  }
  function setActive(el, on) { el.setAttribute('aria-pressed', String(!!on)); }
  function clamp(n, min, max) { return Math.min(Math.max(n, min), max); }
  function plus(a, b, s = 1) { return [a[0] + b[0] * s, a[1] + b[1] * s, a[2] + b[2] * s]; }
  function unit(v) {
    const d = Math.hypot(...v) || 1;
    return [v[0] / d, v[1] / d, v[2] / d];
  }
  function dot(a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
  function basis(dir) {
    const right = unit([dir[1], -dir[0], 0]);
    return {right, up: [dir[2] * right[1], -dir[2] * right[0], right[0] * dir[1] - right[1] * dir[0]]};
  }
  function sizeOf(box) { return plus(box.maxs, box.mins, -1); }
  function center(box) { return plus(box.mins, sizeOf(box), 0.5); }
  function copyPose(p) { return {eye: p.eye.slice(), dir: p.dir.slice(), distance: p.distance, fov: p.fov}; }
  function readable(path) {
    const name = (path || '').split('/').pop().replace(/_/g, ' ').trim();
    return name ? name[0].toUpperCase() + name.slice(1) : 'Extracted prop';
  }
  function outputName(data, fallback) {
    // Keep extended paths in native operations, display ordinary drive and share names.
    return (data.path || data.label || fallback).replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '');
  }
  // Keep projection and pointing in the canvas's CSS rectangle, independent of the GPU pixel ratio.
  function ray(p, rect, x, y) {
    const axes = basis(p.dir), scale = 2 * Math.tan(p.fov / 2) / Math.max(rect.height, 1);
    const dx = x - rect.left - rect.width / 2, dy = rect.top + rect.height / 2 - y;
    return unit(plus(plus(p.dir, axes.right, dx * scale), axes.up, dy * scale));
  }
  function projected(p, rect, point) {
    const delta = plus(point, p.eye, -1), depth = dot(p.dir, delta);
    if (depth <= 0.01) return null;
    const axes = basis(p.dir), scale = rect.height / (2 * depth * Math.tan(p.fov / 2));
    return [rect.width / 2 + dot(axes.right, delta) * scale, rect.height / 2 - dot(axes.up, delta) * scale];
  }
  function turn(p, dx, dy, orbit) {
    const pivot = plus(p.eye, p.dir, p.distance);
    const yaw = Math.atan2(p.dir[1], p.dir[0]) - dx;
    const tilt = clamp(Math.asin(clamp(p.dir[2], -1, 1)) - dy, -89 * DEG, 89 * DEG);
    p.dir = [Math.cos(yaw) * Math.cos(tilt), Math.sin(yaw) * Math.cos(tilt), Math.sin(tilt)];
    if (orbit) p.eye = plus(pivot, p.dir, -p.distance);
  }

  function create(adapter) {
    let current, destroyed = false;
    return {
      open(fly = false) {
        if (destroyed || current || !adapter.host.parentNode) return;
        current = dialog(adapter, ++nextSession, () => { current = null; });
        current.start(fly);
      },
      close() { if (current) current.close(); },
      destroy() { destroyed = true; if (current) current.close(); },
      refresh() { if (current) current.refresh(); },
      active: () => !!current,
      session: () => current ? current.session : 0,
      escape() { if (current) current.escape(); },
      error(text) { if (current) current.error(text); },
      progress(text) { if (current) current.progress(text); }
    };
  }

  function dialog(a, session, closed) {
    const {host, canvas, world} = a;
    const anchor = document.createComment('Model viewer');
    // Reparenting blurs an expand button inside the moved host before dialogs.open can record it.
    const invoker = host.contains(document.activeElement) ? document.activeElement : null;
    const originalLabel = canvas.getAttribute('aria-label'), originalTitle = canvas.title;
    const overlay = node('div', 'modal-overlay ae-overlay'), panel = node('div', 'modal ae-modal');
    const viewport = node('div', 'ae-viewport'), drawer = node('aside', 'ae-drawer');
    const drawerBody = node('div', 'ae-drawer-body');
    const hud = node('div', 'ae-hud'), status = node('div', 'ae-status');
    const reticle = node('div', 'ae-reticle'), message = node('div', 'ae-message');
    const options = node('section', 'ae-options'), help = tool('View settings', 'settings', toggleHelp);
    const orbit = button('Orbit', toOrbit, 'orbit'), fly = button('Fly', () => beginFlight(), 'navigation');
    const isolateButton = button('Isolate', toggleIsolation, 'focus'), inspect = button('Inspect', toggleDrawer, 'sliders');
    const heading = node('strong', 'ae-title', a.title);
    const bar = row('ae-header', heading);
    const dismiss = tool('Close expanded viewer', 'x', close);
    const stage = row('ae-body', viewport, drawer, options);
    const split = row('ab-split ab-split-btn');
    const drawerFoot = row('tl-insp-foot ae-drawer-foot', row('ab-foot-row', split));
    const shapes = document.createElementNS(SVG, 'svg');
    const abort = new AbortController();
    const keySet = new Set();
    let end = false, ready = false, busy = false, writing = false, scene, selection;
    let initial, pose, entry, saved, previous, sourceKey;
    let flying = false, seeking = false, navigating = false, locked = false, lockPending = false;
    let relative = false, readingMouse = false, moved = false, mouseSession = 0;
    let drag, time = 0, frame = 0, speed = 1, exposure = 1;
    let floorMark, guideFrame = 0, highlighted = false, scaleGuides = false, probeId = 0;
    let hoverFrame = 0, hoverReq = false, latestAim, lastAim, hoverId = 0, clickTimer = 0;
    let aimEpoch = 0, pendingPick = 0, generation = 0, noteTimer = 0, menu, pickingPivot = false;
    let pickMode = 'object', scale = 0;
    let props, destinations, outputKind = 'place', menuInvoker;
    let destination = lastDestination, newModName = '';

    function listen(element, event, fn, opts) {
      const flags = typeof opts === 'boolean' ? {capture: opts} : opts;
      element.addEventListener(event, fn, {...flags, signal: abort.signal});
    }
    function current() { return !end && dialogs.top() === overlay; }
    function request(args, callback) {
      a.request({...args, session}, (data, err) => {
        if (!end) callback(data, err);
      });
    }
    function clearNote() {
      clearTimeout(noteTimer);
      message.hidden = true;
    }
    function notice(text, warn = false, persist = false, duration = warn ? 7000 : 4000) {
      if (end) return;
      clearNote();
      if (!text) return;
      message.classList.toggle('ae-warning', warn);
      message.hidden = false;
      message.textContent = text;
      if (!persist) noteTimer = setTimeout(clearNote, duration);
    }
    function error(text) { notice(text, true); }
    function progress(text) { status.textContent = text || ''; status.hidden = !text; }
    function start(direct) {
      panel.setAttribute('role', 'dialog');
      panel.setAttribute('aria-label', a.title);
      panel.setAttribute('aria-modal', 'true');
      drawer.setAttribute('aria-label', 'Selection');
      message.setAttribute('role', 'status');
      shapes.setAttribute('class', 'ae-geometry');
      shapes.setAttribute('aria-hidden', 'true');
      panel.classList.toggle('ae-world', !!world);
      overlay.append(panel);
      panel.append(bar, stage);
      drawer.append(drawerBody);
      if (world) {
        bar.append(fly, orbit, isolateButton, inspect, help);
        drawer.append(drawerFoot);
        outputBar();
        canvas.title = '';
        canvas.setAttribute('aria-label', 'Level');
      }
      bar.append(dismiss);
      host.parentNode.insertBefore(anchor, host);
      viewport.append(host, hud);
      hud.append(shapes, reticle, status, message);
      document.body.append(overlay);
      drawer.hidden = options.hidden = message.hidden = status.hidden = reticle.hidden = true;
      dialogs.open(overlay, {focus: canvas, onEscape: escape});
      a.invalidate();
      if (!world) return;
      initial = copyPose(a.getView());
      pose = copyPose(initial);
      bind();
      update();
      progress('Reading level geometry...');
      request({op: 'open'}, (data, err) => {
        progress('');
        if (err || !data) { notice(err || 'Could not read this level. Reopen it to retry.', true, true); return; }
        scene = data;
        sourceKey = [a.name, data.source || '', data.triangles, data.mins, data.maxs].join('|');
        saved = lastFlights.get(sourceKey);
        ready = true;
        update();
        render();
        if (direct) beginFlight(true);
        else toOrbit();
      });
    }
    function remember() {
      if (!flying || !ready) return;
      saved = {pose: copyPose(pose), entry: copyPose(entry), speed};
      lastFlights.delete(sourceKey);
      if (lastFlights.size >= 16) lastFlights.delete(lastFlights.keys().next().value);
      lastFlights.set(sourceKey, saved);
    }
    function close() {
      if (end) return;
      end = true;
      abort.abort();
      if (guideFrame) cancelAnimationFrame(guideFrame);
      clearNote();
      clearTimeout(clickTimer);
      remember();
      release();
      if (world) {
        a.request({op: 'close', session}, () => {});
        canvas.title = originalTitle;
        if (originalLabel == null) canvas.removeAttribute('aria-label');
        else canvas.setAttribute('aria-label', originalLabel);
      }
      a.setView(null);
      if (anchor.parentNode) anchor.replaceWith(host);
      const restore = dialogs.top() === overlay && invoker && document.contains(invoker);
      dialogs.close(overlay);
      overlay.remove();
      if (restore) invoker.focus();
      closed();
      a.invalidate();
    }
    function render() {
      if (!ready || end) return;
      generation++;
      a.setView({...copyPose(pose), fly: flying, isolated: !!previous, exposure,
        overrides: previous && props && Object.keys(props.overrides).length ? {...props.overrides} : null});
      queueGuides();
      if (navigating) aim(pose.dir);
    }
    function update() {
      if (end) return;
      const has = !!(selection && selection.count);
      orbit.disabled = fly.disabled = !ready || writing;
      inspect.disabled = !ready || writing;
      isolateButton.disabled = !has || writing;
      dismiss.disabled = writing;
      setActive(orbit, !previous && !flying && !seeking);
      setActive(fly, !previous && flying);
      setActive(isolateButton, previous);
      inspect.setAttribute('aria-expanded', String(!drawer.hidden));
      const inspectLabel = !has ? 'Inspect' : 'Inspect (' + (selection.parts || selection.count.toLocaleString()) + ')';
      if (inspect.textContent !== inspectLabel) {
        inspect.textContent = '';
        inspect.replaceChildren(icon('sliders'), inspectLabel);
      }
      reticle.hidden = !navigating || !(locked || lockPending);
      refresh();
      panel.classList.toggle('ae-aim', seeking || pickingPivot);
      panel.classList.toggle('ae-captured', locked);
      panel.classList.toggle('ae-resume', flying && !navigating && !seeking && !pickingPivot && !previous);
    }


    // Mode, mouse ownership and isolation are independent. Leaving navigation preserves the camera.
    function release() {
      if (pendingPick) {
        pendingPick = 0;
        busy = false;
        progress('');
      }
      clearTimeout(clickTimer);
      keySet.clear();
      time = 0;
      if (frame) cancelAnimationFrame(frame);
      frame = 0;
      if (drag && canvas.hasPointerCapture(drag.id)) canvas.releasePointerCapture(drag.id);
      drag = null;
      locked = lockPending = navigating = false;
      ++mouseSession;
      relative = readingMouse = moved = false;
      if (document.pointerLockElement === canvas) document.exitPointerLock();
      clearAim();
      update();
    }
    // Consume at most one host reply at a time. Recentering generates a zero
    // delta, so a stationary mouse never starts a continuous message loop.
    function readMouse(first) {
      if (readingMouse) { moved = true; return; }
      const token = mouseSession;
      readingMouse = true;
      a.relativeLook(first, (ok, dx, dy) => {
        if (end || token !== mouseSession || !navigating) return;
        readingMouse = lockPending = false;
        if (!ok) {
          if (!first) { release(); return; }
          relative = locked = false;
          update();
          return;
        }
        if (first) {
          relative = locked = true;
          update();
        } else if (dx || dy) look(dx, dy);
        if (moved) { moved = false; readMouse(false); }
      });
    }
    function capture() {
      if (!current() || !ready || !flying || navigating || busy) return;
      options.hidden = true;
      hideMenu();
      navigating = true;
      canvas.focus();
      lockPending = !!(canvas.requestPointerLock || a.relativeLook);
      update();
      aim(pose.dir);
      if (!lockPending) return;
      function fail() {
        if (!lockPending || end) return;
        if (a.relativeLook) { readMouse(true); return; }
        lockPending = false;
        update();
      }
      if (!canvas.requestPointerLock) { fail(); return; }
      try {
        const result = canvas.requestPointerLock();
        if (result) result.then(() => {
          if (end && document.pointerLockElement === canvas) document.exitPointerLock();
        }, fail);
      } catch (e) { fail(); }
    }
    function lockChange() {
      if (document.pointerLockElement === canvas) {
        if (!navigating || !current()) { document.exitPointerLock(); return; }
        locked = true;
        lockPending = false;
        update();
      } else if (locked && !relative) release();
    }
    function frameBox(bounds) {
      const rect = canvas.getBoundingClientRect(), aspect = Math.max(0.01, rect.width / Math.max(1, rect.height));
      const radius = Math.max(0.2, Math.hypot(...sizeOf(bounds)) / 2);
      const fov = Math.PI / 4, half = Math.atan(Math.tan(fov / 2) * Math.min(1, aspect));
      const distance = radius * 1.12 / Math.sin(half);
      const dir = previous ? initial.dir : [Math.cos(0.75)*Math.cos(0.62), Math.sin(0.75)*Math.cos(0.62), -Math.sin(0.62)];
      pose = {eye: plus(center(bounds), dir, -distance), dir, distance, fov};
      if (previous && props.yaw) turn(pose, props.yaw * DEG, 0, true);
    }
    function home() {
      if (!ready || busy) return;
      if (flying && entry) {
        clearAim();
        pose = copyPose(entry);
        render();
      } else if (previous) {
        frameBox(selection);
        render();
      } else toOrbit();
    }
    function toOrbit() {
      if (busy || !ready) return;
      remember();
      release();
      previous = null;
      flying = seeking = pickingPivot = false;
      options.hidden = true;
      frameBox(scene);
      showDrawer();
      render();
      canvas.focus();
    }
    function dive(args) {
      if (previous || flying || busy || !args) return;
      clearTimeout(clickTimer);
      const at = generation;
      request({...args, op:'hit'}, (hit, err) => {
        if (!current() || at !== generation || busy) return;
        if (err || !hit?.hit) { error(err || 'Aim at visible geometry.'); return; }
        const dir = args.dir, distance = Math.min(2 * METRE, Math.max(4, hit.distance * 0.8));
        pose = {dir, distance, eye:plus(hit.point, dir, -distance), fov:72 * DEG};
        if (!entry) entry = copyPose(pose);
        startFly(true);
      });
    }
    function enter(point, gesture, facing = pose.dir) {
      if (!current()) return;
      const forward = Math.hypot(facing[0], facing[1]);
      const dir = forward < 0.001 ? [1, 0, 0] : unit([facing[0], facing[1], -0.08 * forward]);
      pose = {eye: plus(point, UP, EYE), dir, distance: 2 * METRE, fov: 72 * DEG};
      entry = copyPose(pose);
      startFly(gesture);
    }
    function startFly(gesture) {
      seeking = false;
      flying = true;
      clearNote();
      clearAim();
      update();
      render();
      canvas.focus();
      if (gesture) capture();
    }
    function beginFlight(gesture = true) {
      if (!ready || busy) return;
      if (previous) back();
      if (flying) { capture(); return; }
      if (saved && !seeking) {
        pose = copyPose(saved.pose);
        speed = saved.speed;
        if (!entry) entry = copyPose(saved.entry);
        startFly(!!gesture);
        return;
      }
      // The source reader tests a populated floor with headroom, avoiding a skybox center.
      if (scene.floor) {
        enter(scene.floor, gesture, scene.forward);
        return;
      }
      // Start near the overview focus only if two exact rays find a floor and enough headroom.
      seeking = true;
      update();
      const pivot = plus(pose.eye, pose.dir, pose.distance);
      checkFloor({origin: plus(pivot, UP, EYE), dir: [0, 0, -1], distance: 4 * EYE}, gesture);
    }
    function checkFloor(shot, gesture) {
      const check = generation, id = ++probeId;
      function valid() { return current() && seeking && generation === check && probeId === id; }
      function reject() { if (gesture && shot.dir[2] !== -1) error('Choose a flat floor with space to stand.'); }
      request({...shot, op: 'hit'}, (hit, err) => {
        if (!valid()) return;
        if (err) { error(err); return; }
        if (!isFloor(hit)) { reject(); return; }
        request({op: 'hit', origin: plus(hit.point, UP, 1), dir: UP, distance: EYE + 10}, (ceiling, why) => {
          if (!valid()) return;
          if (why || !ceiling || ceiling.hit) { reject(); return; }
          enter(hit.point, gesture);
        });
      });
    }
    function isFloor(hit) { return hit && hit.hit && hit.normal && hit.normal[2] > 0.7; }
    function toggleIsolation() { if (previous) back(); else isolate(); }
    function isolate() {
      if (busy || !selection || !selection.count || previous) return;
      release();
      remember();
      previous = {pose: copyPose(pose), flying, speed};
      flying = seeking = false;
      frameBox(selection);
      showDrawer();
      render();
      canvas.focus();
    }
    function back() {
      if (!previous || busy) return;
      release();
      ({pose, flying, speed} = previous);
      previous = null;
      pickingPivot = false;
      showDrawer();
      render();
      canvas.focus();
    }

    // Send one native ray at a time and coalesce motion while it is in flight.
    function clearAim() {
      if (hoverFrame) cancelAnimationFrame(hoverFrame);
      hoverFrame = 0;
      ++aimEpoch;
      latestAim = null;
      hoverId++;
      lastAim = null;
      reticle.classList.remove('ae-on-target');
      if (highlighted) a.highlight(null);
      highlighted = false;
      if (floorMark) {
        floorMark = null;
        queueGuides();
      }
    }
    function shot(dir) {
      return {origin: pose.eye, dir, isolate: !!previous};
    }
    function selectionArgs(args) {
      const revision = selection ? selection.revision : scene.revision;
      return {...args, revision, mode:pickMode, scale:pickMode === 'object' ? scale : 0};
    }
    function setPick(mode, step = 0) {
      if (busy || previous) return;
      const test = lastAim;
      clearTimeout(clickTimer);
      clearAim();
      pickMode = mode;
      scale = clamp(step, -8, 8);
      showDrawer();
      if (navigating) aim(pose.dir);
      else if (test) aim(test.args.dir, test.x, test.y);
    }
    function aim(dir, x, y) {
      if (!ready || busy || end || (flying && !navigating) || (previous && !pickingPivot)) return;
      lastAim = latestAim = {args: shot(dir), id: ++hoverId, epoch: aimEpoch, x, y};
      if (!hoverReq && !hoverFrame) hoverFrame = requestAnimationFrame(hover);
    }
    function hover() {
      hoverFrame = 0;
      const test = latestAim;
      if (!test || !current()) return;
      latestAim = null;
      hoverReq = true;
      const picking = !seeking && !pickingPivot && !previous;
      const cmd = picking ? {...selectionArgs(test.args), op:'preview', current:a.uploadedTarget?.() || 0} :
        {...test.args, op:'hit'};
      request(cmd, hit => {
        hoverReq = false;
        if (latestAim && !hoverFrame) hoverFrame = requestAnimationFrame(hover);
        if (!current() || busy || test.epoch !== aimEpoch) return;
        if (test.id !== hoverId) {
          // Ignore obsolete camera replies. A click verifies the exact painted set.
          if (!latestAim || dot(test.args.dir, latestAim.args.dir) < 0.9998 ||
              Math.hypot(...plus(test.args.origin, latestAim.args.origin, -1)) > 5) return;
        }
        let near = !!(hit && hit.hit);
        if (picking && near && (!hit.token || a.highlight(hit) === false)) near = false;
        if ((!near || !picking) && highlighted) a.highlight(null);
        highlighted = picking && near;
        reticle.classList.toggle('ae-on-target', near);
        if (seeking) {
          floorMark = isFloor(hit) ? hit.point : null;
          queueGuides();
        }
      });
    }

    function move(now) {
      frame = 0;
      if (!current() || !navigating) { release(); return; }
      const dt = time ? clamp((now - time) / 1000, 0, 0.05) : 0;
      time = now;
      const down = k => keySet.has(k) ? 1 : 0;
      const right = down('d') - down('a'), forward = down('w') - down('s'), up = Math.max(down('e'), down(' ')) - Math.max(down('q'), down('c'));
      if (!right && !forward && !up) { time = 0; return; }
      const dir = plus(plus([0, 0, up], pose.dir, forward), basis(pose.dir).right, right);
      const pace = speed * PACE * (down('control') || down('alt') ? 0.3 : down('shift') ? 3.5 : 1);
      if (dt) {
        pose.eye = plus(pose.eye, unit(dir), dt * pace);
        render();
      }
      frame = requestAnimationFrame(move);
    }
    function escape() {
      if (end) return;
      clearTimeout(clickTimer);
      if (menu) { hideMenu(true); return; }
      if (!options.hidden) { options.hidden = true; help.focus(); return; }
      if (drag || navigating) { release(); return; }
      if (seeking) { toOrbit(); return; }
      if (pickingPivot) { pickingPivot = false; update(); return; }
      if (!drawer.hidden) { closeDrawer(); return; }
      if (previous) { back(); return; }
      if (pickMode !== 'object' || scale) { setPick('object'); return; }
      if (selection?.count) { edit('clear'); return; }
      if (!writing) close();
    }
    function onKey(e) {
      if (!current() || e.defaultPrevented || e.isComposing) return;
      const key = e.key.toLowerCase();
      if (key === 'escape') {
        e.preventDefault();
        e.stopPropagation();
        if (!e.repeat) escape();
        return;
      }
      if (menu || !options.hidden || /^(INPUT|TEXTAREA|SELECT)$/.test(e.target.tagName) ||
          e.target.isContentEditable || !ready) return;
      const ctrl = e.ctrlKey || e.metaKey;
      if (key === 'tab' && !ctrl && !e.altKey) {
        if (!e.repeat) { if (flying || previous) toOrbit(); else beginFlight(); }
      } else if (ctrl && (key === 'y' || key === 'z')) {
        if (!e.repeat) edit(key === 'y' || e.shiftKey ? 'redo' : 'undo');
      } else if (navigating && ['w','a','s','d','e','q',' ','c','shift','control','alt'].includes(key)) {
        keySet.add(key);
        if (!frame) frame = requestAnimationFrame(move);
      } else if (ctrl || e.altKey) return;
      else if (key === 'home') home();
      else if (key === 'f') dive(lastAim?.args);
      else if (key === 'x') { if (!e.repeat) toggleDrawer(); }
      else if (key === 'i') { if (!e.repeat) toggleIsolation(); }
      else if (key === 'u' || (key === 'h' && e.shiftKey)) {
        if (selection?.hidden) edit('restore');
      } else if (key === 'h') { if (selection?.count) edit('hide'); }
      else if (key === '0' || key === '[' || key === ']')
        setPick('object', key === '0' ? 0 : scale + (key === ']' ? 1 : -1));
      else if (['1','2','3'].includes(key)) setPick(['object','connected','triangle'][+key-1]);
      else if (e.target !== canvas) return;
      else if (key === 'enter' && !e.repeat) {
        if (flying && !navigating) capture();
        else pick(shot(pose.dir), e);
      } else if (key.startsWith('arrow')) {
        clearAim();
        turn(pose, (key === 'arrowright' ? 1 : key === 'arrowleft' ? -1 : 0) * 0.08,
          (key === 'arrowdown' ? 1 : key === 'arrowup' ? -1 : 0) * 0.08, !flying);
        render();
      } else if (['+', '=', '-', '_'].includes(key)) zoom(key === '-' || key === '_' ? 1 : -1);
      else return;
      e.preventDefault();
      e.stopPropagation();
    }
    function zoom(steps) {
      if (flying) {
        speed = clamp(speed * Math.pow(1.25, -steps), 0.1, 32);
        update();
      } else {
        const d = clamp(pose.distance * Math.exp(steps * 0.16), 0.5, Math.hypot(...sizeOf(scene)) * 12);
        pose.eye = plus(pose.eye, pose.dir, pose.distance - d);
        pose.distance = d;
        render();
      }
    }
    function look(dx, dy) {
      turn(pose, dx * 0.0023, dy * 0.0023, false);
      render();
    }
    function direction(e) {
      return locked ? pose.dir : ray(pose, canvas.getBoundingClientRect(), e.clientX, e.clientY);
    }
    function pointer(e) {
      if (e.target !== canvas) return;
      e.stopPropagation();
      e.preventDefault();
      if (!ready || busy) return;
      if (e.type === 'pointerdown') {
        clearTimeout(clickTimer);
        canvas.focus();
        if (flying && !navigating && e.button === 0) { capture(); return; }
        if (locked) {
          if (e.button === 0) pick(shot(pose.dir), e);
          return;
        }
        if (drag) return;
        canvas.setPointerCapture(e.pointerId);
        drag = {id: e.pointerId, button: e.button, x: e.clientX, y: e.clientY, moved: false,
          token: a.paintedTarget?.() || 0};
      } else if (e.type === 'pointermove') {
        if (locked) return;
        if (!drag) { aim(direction(e), e.clientX, e.clientY); return; }
        if (drag.id !== e.pointerId) return;
        const dx = e.clientX - drag.x, dy = e.clientY - drag.y;
        if (!drag.moved && Math.abs(dx) + Math.abs(dy) < 4) return;
        drag.moved = true;
          drag.x = e.clientX;
        drag.y = e.clientY;
        clearAim();
        if (flying) { look(dx, dy); return; }
        if (drag.button === 0) turn(pose, dx * 0.007, dy * 0.007, true);
        else {
          const axes = basis(pose.dir);
          const scale = pose.distance * Math.tan(pose.fov / 2) * (e.shiftKey ? 5 : 2) / Math.max(1, canvas.clientHeight);
          pose.eye = plus(plus(pose.eye, axes.right, -dx * scale), axes.up, dy * scale);
        }
        render();
      } else if (drag && drag.id === e.pointerId) {
        const done = drag;
        drag = null;
        if (canvas.hasPointerCapture(e.pointerId)) canvas.releasePointerCapture(e.pointerId);
        if (done.moved || done.button !== 0 || e.type !== 'pointerup') return;
        const args = shot(direction(e));
        // Defer plain Orbit clicks, including props, until a second
        // pointerdown can cancel them. Explicit edits commit immediately.
        if (flying || seeking || previous || e.shiftKey || e.ctrlKey || e.metaKey || e.altKey) {
          pick(args, e, done.token);
          return;
        }
        const at = generation;
        clickTimer = setTimeout(() => { if (at === generation && current()) pick(args, e, done.token); }, 350);
      }
    }
    function bind() {
      listen(overlay, 'keydown', onKey, true);
      // Ordinary stage handlers are attached to the canvas itself.
      listen(viewport, 'keydown', e => { if (e.target === canvas && e.key !== 'Tab') e.stopPropagation(); }, true);
      listen(window, 'keyup', e => keySet.delete(e.key.toLowerCase()), true);
      listen(window, 'blur', release);
      listen(window, 'pagehide', close);
      listen(canvas, 'blur', release);
      listen(canvas, 'webglcontextlost', release);
      listen(document, 'visibilitychange', () => { if (document.hidden) release(); });
      listen(document, 'pointerlockchange', lockChange);
      listen(document, 'pointerlockerror', () => {
        if (lockPending && a.relativeLook) readMouse(true);
        else { lockPending = false; update(); }
      });
      listen(canvas, 'mousemove', e => {
        if (!locked || !navigating || !(e.movementX || e.movementY)) return;
        if (relative) readMouse(false);
        else look(e.movementX, e.movementY);
      });
      listen(canvas, 'pointerleave', () => { if (!navigating) clearAim(); });
      for (const event of ['pointerdown', 'pointermove', 'pointerup', 'pointercancel', 'lostpointercapture'])
        listen(viewport, event, pointer, true);
      listen(viewport, 'wheel', e => {
        if (e.target !== canvas) return;
        e.preventDefault();
        e.stopPropagation();
        if (!ready || !e.deltaY) return;
        if (e.altKey) { setPick('object', scale - Math.sign(e.deltaY)); return; }
        clearAim();
        zoom(Math.sign(e.deltaY) * clamp(Math.abs(e.deltaY) / 100, 0.12, 3));
      }, {capture: true, passive: false});
      listen(viewport, 'dblclick', e => {
        if (e.target !== canvas) return;
        e.preventDefault();
        e.stopPropagation();
        clearTimeout(clickTimer);
        if (!ready || e.ctrlKey || e.metaKey || e.altKey) return;
        if (previous) home();
        else dive(shot(direction(e)));
      }, true);
      listen(panel, 'pointerdown', e => {
        if (menu && !menu.contains(e.target) && !menuInvoker.contains(e.target)) hideMenu();
        if (!options.hidden && !options.contains(e.target) && !help.contains(e.target)) options.hidden = true;
      }, true);
      if (window.ResizeObserver) {
        const observer = new ResizeObserver(drawGuides);
        observer.observe(canvas);
        abort.signal.addEventListener('abort', () => observer.disconnect());
      }
    }


    function pick(args, e, token = a.paintedTarget?.() || 0) {
      if (!ready || end || busy) return;
      if (seeking) { checkFloor(args, true); return; }
      if (pickingPivot) {
        request({...args, op: 'hit'}, (hit, err) => {
          if (err) { error(err); return; }
          if (!pickingPivot || !hit || !hit.hit) return;
          props.pivot = 'picked';
          props.point = hit.point;
          pickingPivot = false;
          clearAim();
          showDrawer();
          drawGuides();
        });
        return;
      }
      if (previous) return;
      const multi = !!(e.shiftKey || e.ctrlKey || e.metaKey || e.altKey);
      const action = e.altKey ? 'remove' : multi && selection?.count ? 'toggle' : 'replace';
      const cmd = {...selectionArgs(args), op:'select', combine:action};
      function commit(id) { mutate({...cmd, token:id}, !multi); }
      if (token) { commit(token); return; }

      // A click before the first hover reply must resolve its own snapshot.
      // Wait for the renderer to present that exact set before committing it.
      busy = true;
      const ticket = pendingPick = ++hoverId;
      update();
      request({...cmd, op:'preview'}, (hit, err) => {
        if (ticket !== pendingPick) return;
        function finish(reason) {
          pendingPick = 0;
          busy = false;
          update();
          if (reason) { clearAim(); notice(reason, true); }
          else commit(hit.token);
        }
        if (err || !hit?.hit || !hit.token) {
          finish(err || 'Aim at visible geometry.');
          return;
        }
        if (a.highlight(hit) === false) { finish('Could not display this target. Try again.'); return; }
        highlighted = true;
        requestAnimationFrame(() => {
          if (ticket !== pendingPick || end) return;
          if (!current() || a.paintedTarget?.() !== hit.token) finish('The target changed. Aim at it again.');
          else finish();
        });
      });
    }
    function edit(cmd) {
      if (!selection || busy) return;
      if (previous) back();
      if ((cmd === 'undo' || cmd === 'redo') && !selection[cmd]) return;
      mutate({op: 'edit', cmd});
    }
    function mutate(args, openInspect = false) {
      if (!ready || busy || previous) return;
      clearAim();
      busy = true;
      clearNote();
      update();
      request({...args, revision: selection ? selection.revision : scene.revision}, (data, err) => {
        busy = false;
        update();
        if (err || !data) { error(err || 'Could not update this selection.'); return; }
        if (args.op === 'select' && !data.hit) {
          error('Aim at visible geometry.');
          return;
        }
        const reset = !props || args.combine === 'replace';
        selection = data;
        if (!selection.count) {
          props = null;
        } else if (reset) {
          const label = data.label || (data.materials.length === 1 ? readable(data.materials[0]) : a.title + ' prop');
          props = {label: label.slice(0, 80), pivot: 'bottom', yaw: 0, scale: 1,
            collision: 'box', overrides: Object.create(null)};
        } else {
          for (const source of Object.keys(props.overrides))
            if (!selection.materials.includes(source)) delete props.overrides[source];
        }
        if (openInspect && selection.count) {
          hideMenu();
          options.hidden = true;
          release();
          drawer.hidden = false;
        }
        showDrawer();
        render();
        canvas.focus();
      });
    }
    function closeDrawer() {
      pickingPivot = false;
      hideMenu();
      drawer.hidden = true;
      drawerBody.replaceChildren();
      update();
      canvas.focus();
    }
    function toggleDrawer() {
      if (writing) return;
      hideMenu();
      options.hidden = true;
      if (drawer.hidden) {
        release();
        drawer.hidden = false;
        showDrawer();
      } else {
        closeDrawer();
      }
    }
    function section(title, ...items) {
      return row('ae-section', node('strong', 'ae-section-name', title), ...items);
    }
    function showDrawer() {
      update();
      if (drawer.hidden) return;
      const scroll = drawerBody.scrollTop;
      const summary = row('ae-summary'), actions = row('ae-row');
      if (props) {
        const name = input('text', props.label, v => { props.label = v; });
        name.maxLength = 80;
        name.setAttribute('aria-label', 'Prop name');
        const parts = selection.parts ? ' / ' + selection.parts + (selection.parts === 1 ? ' part' : ' parts') : '';
        summary.append(name, node('span', 'ae-meta', selection.count.toLocaleString() +
          (selection.count === 1 ? ' triangle' : ' triangles') + parts), node('span', 'ae-meta ae-size', dimensions()));
        actions.append(button('Clear', () => edit('clear')), button('Hide', () => edit('hide')));
      } else summary.append(node('span', 'ae-meta', 'No selection'));
      if (selection?.hidden) actions.append(button('Show hidden', () => edit('restore')));
      if (selection?.undo) actions.append(tool('Undo selection', 'undo-2', () => edit('undo')));
      if (selection?.redo) {
        const redo = tool('Redo selection', 'undo-2', () => edit('redo'));
        redo.classList.add('ae-redo');
        actions.append(redo);
      }
      if (actions.firstChild) summary.append(actions);
      drawerBody.replaceChildren(summary);
      if (!previous) {
        const modes = row('ae-controls');
        for (const [id, label] of [['object','Object'], ['connected','Surface'], ['triangle','Triangle']]) {
          const item = button(label, () => setPick(id));
          setActive(item, pickMode === id);
          modes.append(item);
        }
        drawerBody.append(section('Selection', modes));
      }
      if (props) drawerBody.append(destinationPicker(), properties(), materials());
      drawerBody.scrollTop = scroll;
    }
    function queueGuides() {
      if (guideFrame || end) return;
      if (!previous && !floorMark && !shapes.firstChild) return;
      guideFrame = requestAnimationFrame(() => { guideFrame = 0; drawGuides(); });
    }
    function guidePoint(rect, point) {
      const p = projected(pose, rect, point);
      if (!p) return;
      const mark = document.createElementNS(SVG, 'circle');
      mark.setAttribute('cx', p[0]);
      mark.setAttribute('cy', p[1]);
      mark.setAttribute('r', '4');
      shapes.append(mark);
    }
    function drawGuides() {
      if (end || !ready) return;
      const rect = canvas.getBoundingClientRect();
      shapes.replaceChildren();
      if (previous) {
        if (scaleGuides) drawScale(rect);
        const pivot = props.pivot === 'picked' ? props.point : props.pivot === 'origin' ? [0, 0, 0] : center(selection);
        if (props.pivot === 'bottom') pivot[2] = selection.mins[2];
        if (pivot) guidePoint(rect, pivot);
      } else if (seeking && floorMark) {
        const foot = projected(pose, rect, floorMark), eye = projected(pose, rect, plus(floorMark, UP, EYE));
        if (foot && eye) {
          const line = document.createElementNS(SVG, 'path');
          line.setAttribute('d', 'M' + foot.join(' ') + 'L' + eye.join(' '));
          shapes.append(line);
          guidePoint(rect, floorMark);
          guidePoint(rect, plus(floorMark, UP, EYE));
        }
      }
    }
    function drawScale(rect) {
      if (!(props.scale > 0)) return;
      const origin = center(selection), dims = sizeOf(selection), limit = Math.max(dims[0], dims[1]) * 0.64;
      origin[2] = selection.mins[2];
      const step = Math.max(1, Math.ceil(limit * props.scale / (10 * METRE))) * METRE / props.scale;
      const half = clamp(Math.ceil(limit / step), 1, 10);
      let d = '';
      function line(a, b) {
        const start = projected(pose, rect, a), finish = projected(pose, rect, b);
        if (start && finish) d += 'M' + start.join(' ') + 'L' + finish.join(' ');
      }
      for (const axis of [0, 1]) {
        for (let i = -half; i <= half; i++) {
          const a = origin.slice(), b = origin.slice();
          a[axis] = b[axis] = origin[axis] + i * step;
          a[1 - axis] -= half * step;
          b[1 - axis] += half * step;
          line(a, b);
        }
      }
      const grid = document.createElementNS(SVG, 'path');
      grid.setAttribute('class', 'ae-floor');
      grid.setAttribute('d', d);
      shapes.append(grid);
      const right = basis(pose.dir).right, offset = Math.hypot(dims[0], dims[1]) * 0.58;
      const foot = plus(origin, right, offset), eye = plus(foot, UP, EYE / props.scale);
      d = '';
      line(foot, eye);
      for (const p of [foot, eye]) line(plus(p, right, -4 / props.scale), plus(p, right, 4 / props.scale));
      const ruler = document.createElementNS(SVG, 'path');
      ruler.setAttribute('d', d);
      shapes.append(ruler);
    }
    function properties() {
      const pivots = [['bottom', 'Bottom center'], ['center', 'Center'], ['origin', 'World origin']];
      if (props.point) pivots.push(['picked', 'Picked point']);
      const pivot = choice(pivots, props.pivot, value => { props.pivot = value; pickingPivot = false; update(); drawGuides(); });
      const pickPoint = tool('Pick a pivot on the prop', 'crosshair', () => {
        pickingPivot = true;
        update();
        canvas.focus();
      });
      const rotation = input('number', props.yaw, v => {
        if (!Number.isFinite(+v)) return;
        // Orbit the camera inversely so rays and pivot picks stay in source space.
        const delta = +v - props.yaw;
        props.yaw = +v;
        if (previous && delta) { turn(pose, delta * DEG, 0, true); render(); }
      });
      const scale = input('number', props.scale, v => {
        props.scale = +v;
        const size = drawer.querySelector('.ae-size');
        if (size) size.textContent = dimensions();
        if (scaleGuides) queueGuides();
      });
      const collision = choice([['box', 'Box'], ['hull', 'Convex hull'], ['mesh', 'Exact mesh'], ['none', 'None']],
        props.collision, value => { props.collision = value; });
      rotation.step = 'any';
      scale.step = 'any';
      scale.min = '0';
      const pivotRow = row('ae-row', field('Pivot', pivot));
      if (previous) pivotRow.append(pickPoint);
      const settings = section('Prop settings', pivotRow,
        row('ae-row', field('Yaw (degrees)', rotation), field('Scale', scale)),
        field('Collision', collision));
      if (previous) settings.append(checkbox('Grid and eye height', scaleGuides, on => { scaleGuides = on; queueGuides(); }));
      return settings;
    }
    function dimensions() {
      return 'One mesh \u00b7 ' + sizeOf(selection).map(v => (v * props.scale / METRE).toFixed(2)).join(' \u00d7 ') + ' m';
    }
    function materials() {
      const list = node('div', 'ae-material-list');
      const group = section('Materials');
      const search = input('text', '', fill);
      search.placeholder = 'Filter materials';
      search.setAttribute('aria-label', 'Filter materials');
      if (selection.materials.length > 6) group.append(search);
      group.append(list);
      // Bound live fields even if the author selected a level-sized surface.
      function fill(query) {
        const needle = query.toLowerCase();
        list.replaceChildren();
        let count = 0;
        for (const path of selection.materials) {
          if (needle && !path.toLowerCase().includes(needle)) continue;
          if (++count > 32) {
            list.append(node('span', 'ae-muted', 'Filter to see more matches.'));
            break;
          }
          const label = node('span', 'ae-path');
          path.split('/').forEach((part, i) => {
            if (i) label.append('/', node('wbr'));
            label.append(part);
          });
          label.title = path;
          const state = node('span', 'ae-state');
          const entry = row('ae-material', label, state);
          entry.dataset.material = path;
          {
            const replace = input('text', props.overrides[path] || '', () => {});
            replace.placeholder = 'Override material path';
            replace.setAttribute('aria-label', 'Override ' + path);
            replace.onchange = () => {
              const value = replace.value.trim();
              if (!value || value === path) delete props.overrides[path];
              else props.overrides[path] = value;
              refresh();
              render();
            };
            entry.append(replace);
          }
          list.append(entry);
          materialState(entry);
        }
        if (!count) list.append(node('span', 'ae-muted', 'No matching materials.'));
      }
      fill('');
      return group;
    }
    function materialState(entry) {
      const source = entry.dataset.material, override = props.overrides[source];
      const status = a.materialStatus && a.materialStatus(override || source);
      const state = entry.querySelector('.ae-state');
      const text = status || (override ? 'Override' : 'Original');
      if (state.textContent !== text) state.textContent = text;
      state.classList.toggle('ae-problem', status === 'Unavailable');
      state.title = status === 'Unavailable' ? 'The preview could not load. Check this material in game.' : text;
    }

    const outputs = {
      place: ['Place in map', 'plus'], save: ['Save to mod', 'save'], toybox: ['Create Toybox entry', 'package'],
      bmodel: ['Export BMODEL', 'upload'], glb: ['Export GLB', 'upload'], obj: ['Export OBJ', 'upload']
    };
    function usesMod() { return ['place', 'save', 'toybox'].includes(outputKind); }
    function blockOutput() {
      if (usesMod() && destination.id === 'new') {
        const name = newModName.trim();
        if (!name) return 'Name the new mod first.';
        if (/^(\.|\.\.|Extracted Assets)$/i.test(name) || /[\\/\x00-\x1f]/.test(name))
          return 'Use a different name without slashes. Extracted Assets is reserved.';
      }
      return outputKind === 'place' ? a.canPlace() : '';
    }
    function refresh() {
      if (end || !world) return;
      const main = split.querySelector('.ab-split-main'), more = split.querySelector('.ab-split-caret');
      const reason = props ? blockOutput() : '';
      main.disabled = !props || busy || !!reason;
      main.title = reason || outputs[outputKind][0];
      more.disabled = !props || busy;
      if (!drawer.hidden && props) for (const entry of drawer.querySelectorAll('.ae-material')) materialState(entry);
    }
    function hideMenu(focus) {
      if (!menu) return;
      const back = menuInvoker;
      menu.remove();
      menu = menuInvoker = null;
      back.setAttribute('aria-expanded', 'false');
      if (focus) back.focus();
    }
    function openMenu(owner, label) {
      if (menu) {
        const same = owner === menuInvoker;
        hideMenu(same);
        if (same) return;
      }
      menuInvoker = owner;
      menu = node('div', 'ae-menu');
      menu.setAttribute('role', 'menu');
      menu.setAttribute('aria-label', label);
      menu.onkeydown = e => {
        if (e.key === 'Tab') hideMenu(true);
        else if (pageKeys.menuKey(menu, e, document)) e.preventDefault();
      };
      owner.setAttribute('aria-expanded', 'true');
      return menu;
    }
    function outputBar() {
      const action = outputs[outputKind];
      const main = button(action[0], save, action[1], 'ab-split-main primary');
      const more = tool('Choose output', 'chevron-down', toggleMenu);
      more.className = 'btn icon ab-split-caret';
      more.setAttribute('aria-haspopup', 'menu');
      more.setAttribute('aria-expanded', 'false');
      split.replaceChildren(main, more);
      function toggleMenu() {
        if (!openMenu(more, 'Output')) return;
        for (const id of Object.keys(outputs)) {
          const [title, glyph] = outputs[id];
          const item = button(title, () => {
            outputKind = id;
            hideMenu();
            outputBar();
            showDrawer();
            split.querySelector('.ab-split-caret').focus();
          }, glyph, 'ghost');
          item.setAttribute('role', 'menuitemradio');
          item.setAttribute('aria-checked', String(id === outputKind));
          menu.append(item);
        }
        drawerFoot.append(menu);
        menu.querySelector('[aria-checked="true"]').focus();
      }
    }
    function destinationPicker() {
        const footer = row('ae-section ae-footer');
        const choose = button('', toggleDestination, null, 'ae-destination');
        choose.append(node('span', '', destination.name), icon('chevron-down'));
        choose.title = destination.name;
        choose.setAttribute('aria-label', 'Destination, ' + destination.name);
        choose.setAttribute('aria-haspopup', 'menu');
        choose.setAttribute('aria-expanded', 'false');
        const picker = row('ae-field ae-picker', node('span', '', 'Destination'), choose);
        footer.append(picker);
        if (destination.id === 'new') {
          const name = input('text', newModName, v => { newModName = v; refresh(); });
          name.maxLength = 100;
          name.placeholder = 'New mod name';
          name.setAttribute('aria-label', name.placeholder);
          name.className = 'ae-new-mod';
          footer.append(name);
        }
        if (outputKind === 'toybox') {
          const path = input('text', props.icon || '', v => { props.icon = v.trim(); });
          path.placeholder = 'Use the default crate icon';
          path.title = 'Optional installed icon path without an extension';
          path.maxLength = 255;
          footer.append(field('Toybox icon path', path));
        }
        function toggleDestination() {
          const popup = openMenu(choose, 'Destination');
          if (!popup) return;
          picker.append(popup);
          function populate() {
            if (menu !== popup || end) return;
            popup.replaceChildren();
            for (const mod of [...destinations, {id:'new', name:'Create new mod...'}]) {
              const label = mod.id === 'managed' ? mod.name + ' (default)' : mod.name;
              const item = button(label, () => {
                destination = mod;
                if (mod.id !== 'new') lastDestination = mod;
                hideMenu();
                footer.replaceWith(destinationPicker());
                refresh();
                drawer.querySelector(mod.id === 'new' ? '.ae-new-mod' : '.ae-destination').focus();
              }, mod.id === 'new' ? 'plus' : null, 'ghost');
              item.setAttribute('role', 'menuitemradio');
              item.setAttribute('aria-checked', String(mod.id === destination.id));
              popup.append(item);
            }
            (popup.querySelector('[aria-checked="true"]') || popup.firstChild).focus();
          }
          // Enumerating large mods can be expensive. No scan on hover, selection or repeat placement.
          if (destinations) populate();
          else {
            popup.append(node('span', 'ae-muted', 'Loading local mods...'));
            a.output({op:'destinations', session, revision:selection.revision}, (data, err) => {
              if (end || menu !== popup) return;
              if (err || !data) { hideMenu(true); error(err || 'Could not list local mods.'); return; }
              destinations = data.destinations;
              populate();
            });
          }
        }
      return footer;
    }
    function save() {
      if (!props || busy || !selection.count) return;
      if (blockOutput()) { refresh(); return; }
      if (!(props.scale > 0) || !Number.isFinite(props.scale) || !Number.isFinite(props.yaw)) {
        error('Enter a positive scale and a valid angle.');
        return;
      }
      const op = outputKind;
      const args = {...props, overrides: {...props.overrides}, session, op, revision: selection.revision};
      if (op !== 'toybox' || !args.icon) delete args.icon;
      if (usesMod()) {
        args.destination = destination.id;
        if (destination.id === 'new') args.newMod = newModName.trim();
      }
      hideMenu();
      release();
      busy = writing = true;
      drawer.inert = true;
      update();
      refresh();
      progress('Preparing ' + props.label + '...');
      a.output(args, (data, err) => {
        if (end) return;
        busy = writing = false;
        drawer.inert = false;
        progress('');
        // Even a cancelled editor pickup can follow a successful mod save.
        if (data?.salt && usesMod()) {
          const id = args.destination === 'managed' ? 'managed' : data.salt;
          destination = lastDestination = {id, name: data.modName || destination.name};
          newModName = '';
          if (data.createdMod) destinations = null;
          drawer.querySelector('.ae-footer')?.replaceWith(destinationPicker());
        }
        update();
        refresh();
        if (err) { destinations = null; error(err); return; }
        if (!data || data.cancelled) return;
        if (op === 'place') { close(); return; }
        const name = outputName(data, props.label);
        const created = data.createdMod ? 'Created ' + destination.name + ' in Mods. ' : '';
        if (op === 'toybox') notice(created + 'Toybox entry saved. ' + name, false, false, 8000);
        else if (op === 'save') {
          const summary = created + (data.reused ? 'Reused ' : 'Saved ') + props.label + ' in ' + destination.name + '.';
          notice(summary, false, false, 8000);
        }
        else notice((data.reused ? 'Reused ' : 'Saved ') + name);
      });
    }
    function toggleHelp() {
      if (!options.hidden) { options.hidden = true; canvas.focus(); return; }
      release();
      hideMenu();
      function slider(value, min, max, change) {
        const s = input('range', value, v => change(+v));
        s.min = min;
        s.max = max;
        s.step = '0.05';
        s.value = value;
        return s;
      }
      const pace = slider(speed, 0.1, 32, n => { speed = n; });
      options.replaceChildren(field('Fly speed', pace),
        field('Exposure', slider(exposure, 0.3, 3, n => { exposure = n; render(); })));
      if (entry) options.append(button('Return to entry', () => {
        options.hidden = true;
        previous = null;
        pose = copyPose(entry);
        startFly(true);
      }, 'rotate-ccw'));
      options.hidden = false;
      pace.focus();
    }
    return {session, start, close, escape, error, progress, refresh};
  }

  window.AssetExplorer = {create};
})();
