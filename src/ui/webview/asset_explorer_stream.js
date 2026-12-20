/* Visible part of one installed world. Native owns the source, the stage owns GPU objects.
   No decoded arrays survive a shared-buffer callback. Only requested chunks reach WebGL. */
(function (root) {
  'use strict';
  var MAX_BYTES = 96 * 1024 * 1024, MAX_UPLOAD = 2 * 1024 * 1024;
  var MAX_DETAIL = 3000000;
  function leaf(c) { return c.leaf === undefined ? c.id : c.leaf; }

  // Prefetched geometry stays resident through a turn, but only submit
  // chunks intersecting the current camera, even while native replies lag.
  function inView(bounds, planes) {
    if (!bounds) return true;
    for (var i = 0; i < 24; i += 4) {
      var d = planes[i + 3];
      for (var k = 0; k < 3; ++k) {
        var normal = planes[i + k];
        d += normal * bounds[normal < 0 ? k : k + 3];
      }
      if (d < -0.001) return false;
    }
    return true;
  }

  function unpack(d, buffer) {
    var offset = d.offset, n = d.vertices, k = d.indices, end = offset + n * 24 + k * 4;
    if (!Number.isInteger(n) || !Number.isInteger(k) || n <= 0 || k <= 0 || k % 3 ||
        !Number.isInteger(offset) || offset < 0 || offset % 4 || end > buffer.byteLength ||
        !Array.isArray(d.surfaces)) throw new Error('Invalid level geometry.');
    d.surfaces.forEach(function (s) {
      if (!Number.isInteger(s.first) || !Number.isInteger(s.count) || s.first < 0 || s.count < 0 ||
          s.first + s.count > k || s.count % 3) throw new Error('Invalid level surface.');
    });
    return {pos: new Float32Array(buffer, offset, n * 3),
      uv: new Float32Array(buffer, offset + n * 12, n * 2),
      nrm: new Uint8Array(buffer, offset + n * 20, n * 4),
      idx: new Uint32Array(buffer, offset + n * 24, k), bytes: end - offset};
  }

  function create(io) {
    var resident = new Map(), bytes = 0, visible = [], needed = new Set(), coverage = 0;
    var session = 0, revision = 0, isolated = false, epoch = 0, failed = false;
    var viewPending = false, uploadPending = false, latest = null, lastView = null, timer = 0;
    var lastRequest = 0;
    var texturesDirty = false, progress = '', lastProgress = 0;
    var drawing = [], redraw = false;
    var planes = new Float64Array(24);

    function evict(id) {
      var item = resident.get(id);
      io.release(item.gpu);
      bytes -= item.bytes;
      resident.delete(id);
    }
    function reset() {
      ++epoch;
      clearTimeout(timer);
      timer = 0;
      resident.forEach(function (_, id) { evict(id); });
      visible = [];
      drawing = [];
      redraw = false;
      needed.clear();
      viewPending = uploadPending = failed = false;
      latest = lastView = null;
      coverage = lastRequest = 0;
      texturesDirty = true;
      if (progress) io.progress('');
      progress = '';
    }
    function configure(s, rev, iso) {
      if (session === s && revision === rev && isolated === iso) return;
      // Ordinary edits affect only the old and new selection and hidden
      // leaves. Keep the rest of the level resident through repeated clicks.
      if (session === s && !isolated && !iso) {
        ++epoch;
        clearTimeout(timer);
        timer = 0;
        viewPending = uploadPending = failed = false;
        latest = lastView = null;
        lastRequest = 0;
        visible = [];
        needed.clear();
        resident.forEach(function (item, id) { if (item.dynamic) evict(id); });
      } else reset();
      session = s;
      revision = rev;
      isolated = iso;
    }
    function fail(reason) {
      if (failed) return;
      failed = true;
      io.progress('');
      io.error(reason || 'Could not load level detail.');
    }
    function requestView() {
      timer = 0;
      if (viewPending || !latest || !session || failed) return;
      var v = latest, token = epoch;
      latest = null;
      lastView = v;
      viewPending = true;
      lastRequest = performance.now();
      io.request({op:'view', session:session, revision:revision, isolate:isolated,
        vp:v.vp, origin:v.eye, flight:v.flight, focal:v.focal, budget:v.budget}, function (data, error) {
        if (token !== epoch) return;
        viewPending = false;
        if (!data || data.revision !== revision || !Array.isArray(data.chunks)) {
          fail(error);
          return;
        }
        visible = data.chunks;
        coverage = Math.max(0, data.radius || 0);
        needed.clear();
        visible.forEach(function (c) {
          needed.add(c.id);
          var entry = resident.get(c.id);
          if (entry && c.dynamic && entry.revision !== revision) { evict(c.id); return; }
          if (entry) {
            resident.delete(c.id);
            resident.set(c.id, entry);
          }
        });
        redraw = true;
        io.invalidate();
        schedule();
      });
    }
    function schedule() {
      if (!latest || timer || viewPending || failed) return;
      var wait = lastRequest + 75 - performance.now();
      if (wait <= 0 || !lastRequest) requestView();
      else timer = setTimeout(requestView, wait);
    }
    function upload() {
      if (uploadPending || failed || !visible.length) return;
      var ids = [], size = 0, token = epoch;
      for (var i = 0; i < visible.length && ids.length < 24; ++i) {
        var next = visible[i];
        if (resident.has(next.id)) continue;
        // Three independent vertices and three 32-bit indices per triangle is the worst case.
        if (ids.length && size + next.count * 84 > MAX_UPLOAD) break;
        size += next.count * 84;
        ids.push(next.id);
      }
      if (!ids.length) return;
      uploadPending = true;
      io.request({op:'chunk', session:session, revision:revision, isolate:isolated, ids:ids}, function (data, error) {
        if (token !== epoch) return;
        uploadPending = false;
        if (!data || data.revision !== revision || !data.chunks || !data.chunks.length) {
          fail(error);
          return;
        }
        try {
          var buffer = data.buffer || io.decode(data.encoded);
          if (!buffer || buffer.byteLength > 4 * 1024 * 1024) throw new Error('Invalid level transfer.');
          for (var j = 0; j < data.chunks.length; ++j) {
            var c = data.chunks[j];
            if (!needed.has(c.id) || resident.has(c.id)) continue;
            if (ids.indexOf(c.id) === -1) throw new Error('Unexpected level geometry.');
            var m = unpack(c, buffer);
            if (bytes + m.bytes > MAX_BYTES) {
              for (var id of resident.keys()) {
                if (!needed.has(id)) evict(id);
                if (bytes + m.bytes <= MAX_BYTES) break;
              }
              // Visible geometry takes precedence over spare cache space,
              // including an arbitrarily large full-resolution isolate.
            }
            resident.set(c.id, {revision:revision, dynamic:c.dynamic, gpu:io.upload(m), bytes:m.bytes, bounds:c.bounds,
              surfaces:c.surfaces, count:c.indices / 3});
            bytes += m.bytes;
          }
        } catch (e) { fail(e.message); return; }
        redraw = true;
        io.invalidate();
      });
    }
    function updateDrawing(waiting) {
      var next = [], covered = new Set();
      for (var i = 0; i < visible.length; ++i) {
        var c = visible[i], item = resident.get(c.id);
        if (!item) continue;
        c.count = item.count;
        covered.add(leaf(c));
        next.push(c);
      }
      // Keep a resident level until its replacement arrives. The same source
      // leaf can never draw twice, even if both levels are still cached.
      if (waiting) {
        for (var j = 0; j < drawing.length; ++j) {
          var old = drawing[j];
          if (!covered.has(leaf(old)) && resident.has(old.id)) {
            next.push(old);
          }
        }
      }
      // Distance orders uploads, never the depth tie between coplanar surfaces.
      drawing = next.sort(function (a, b) { return leaf(a) - leaf(b); });
      redraw = false;
      texturesDirty = true;
    }
    function frame(pose, vp, hidden, height) {
      if (!session || failed) return 0;
      var now = performance.now(), v = latest || lastView;
      var flight = !!pose.fly && !isolated;
      var focal = !isolated && height && pose.fov ? Math.round(height / (2 * Math.tan(pose.fov / 2))) : 0;
      if (!v || v.flight !== flight || v.focal !== focal || !v.vp.every(function (x, i) { return x === vp[i]; })) {
        for (var p = 0; p < 6; ++p) {
          for (var k = 0; k < 4; ++k)
            planes[p * 4 + k] = vp[k * 4 + 3] + (p % 2 ? -1 : 1) * vp[k * 4 + (p >> 1)];
        }
        latest = {vp:Array.from(vp), eye:pose.eye.slice(), flight:flight, focal:focal, budget:MAX_DETAIL};
        schedule();
      }
      upload();
      var radius = coverage, waiting = 0;
      for (var i = 0; i < visible.length; ++i) {
        var c = visible[i];
        if (!resident.has(c.id)) {
          radius = Math.min(radius, c.distance || 0);
          waiting++;
        }
      }
      if (redraw) updateDrawing(waiting);
      if (texturesDirty) {
        io.textures(drawing, resident);
        texturesDirty = false;
      }
      var msg = waiting || (!drawing.length && (viewPending || latest)) ? 'Loading detail' : '';
      if (msg !== progress && (!waiting || now - lastProgress > 350)) {
        io.progress(msg);
        progress = msg;
        lastProgress = now;
      }
      return latest || viewPending ? 0 : radius;
    }
    function draw(render) {
      for (var i = 0; i < drawing.length; ++i) {
        var item = resident.get(drawing[i].id);
        if (item && inView(item.bounds, planes)) render(item.gpu, item.surfaces, drawing[i].lod || 0);
      }
    }
    return {configure:configure, frame:frame, draw:draw, reset:reset,
      texturesChanged:function () { texturesDirty = true; },
      stats:function () { return {bytes:bytes, chunks:resident.size, budget:MAX_DETAIL}; }};
  }
  root.AssetExplorerStream = {create:create};
})(typeof window === 'undefined' ? module.exports : window);
