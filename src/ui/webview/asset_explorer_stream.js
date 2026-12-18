/* Visible part of one installed world. Native owns the source, the stage owns GPU objects.
   No decoded arrays survive a shared-buffer callback. Only requested chunks reach WebGL. */
(function (root) {
  'use strict';
  var MAX_BYTES = 48 * 1024 * 1024, MAX_UPLOAD = 2 * 1024 * 1024;
  var MAX_DETAIL = 400000, MIN_DETAIL = 100000;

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
    var lastRequest = 0, lastMove = 0, budget = MAX_DETAIL, slow = 0, fast = 0;
    var texturesDirty = false, progress = '', lastProgress = 0;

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
      reset();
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
        vp:v.vp, origin:v.eye, budget:budget}, function (data, error) {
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
          if (entry) {
            resident.delete(c.id);
            resident.set(c.id, entry);
          }
        });
        texturesDirty = true;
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
              if (bytes + m.bytes > MAX_BYTES) throw new Error('Level detail exceeded the graphics budget.');
            }
            resident.set(c.id, {gpu:io.upload(m), bytes:m.bytes, surfaces:c.surfaces});
            bytes += m.bytes;
          }
        } catch (e) { fail(e.message); return; }
        texturesDirty = true;
        io.invalidate();
      });
    }
    function frame(pose, vp, hidden) {
      if (!session || failed) return 0;
      var now = performance.now(), v = latest || lastView;
      if (!v || !v.vp.every(function (x, i) { return x === vp[i]; })) {
        // Adapt only while moving. A long pause between two user actions is not a missed frame.
        var delta = now - lastMove;
        lastMove = now;
        if (delta > 0 && delta < 100) {
          slow = delta > 25 ? slow + 1 : 0;
          fast = delta < 19 ? fast + 1 : 0;
          if (slow >= 8) { budget = Math.max(MIN_DETAIL, budget - 50000); slow = 0; }
          if (fast >= 45) { budget = Math.min(MAX_DETAIL, budget + 50000); fast = 0; }
        }
        latest = {vp:Array.from(vp), eye:pose.eye.slice()};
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
      if (texturesDirty) {
        io.textures(visible, resident);
        texturesDirty = false;
      }
      var clipped = (isolated || hidden) && lastView && coverage < 1e8;
      var msg = waiting ? 'Loading detail' : clipped ? 'Showing nearby detail. Output includes the entire selection.' : '';
      if (msg !== progress && (!waiting || now - lastProgress > 350)) {
        io.progress(msg);
        progress = msg;
        lastProgress = now;
      }
      // Keep the overview until the current frustum has complete near-field coverage.
      return latest || viewPending ? 0 : radius;
    }
    function draw(render) {
      for (var i = 0; i < visible.length; ++i) {
        var item = resident.get(visible[i].id);
        if (item) render(item.gpu, item.surfaces);
      }
    }
    return {configure:configure, frame:frame, draw:draw, reset:reset,
      texturesChanged:function () { texturesDirty = true; },
      stats:function () { return {bytes:bytes, chunks:resident.size, budget:budget}; }};
  }
  root.AssetExplorerStream = {create:create};
})(typeof window === 'undefined' ? module.exports : window);
