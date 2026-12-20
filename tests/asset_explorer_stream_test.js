/* Simulate native completions. A shared buffer is valid only during its own callback. */
'use strict';
const assert = require('node:assert/strict');
const {AssetExplorerStream} = require('../src/ui/webview/asset_explorer_stream.js');

function harness() {
  const pending = [], freed = [], errors = [], uploads = [], io = {
    request(args, cb) { pending.push({args, cb}); },
    error(e) { errors.push(e); },
    release(item) { freed.push(item); },
    invalidate() {},
    progress() {},
    decode(text) { return Uint8Array.from(Buffer.from(text, 'base64')).buffer; },
    textures() {},
    upload(m) {
      uploads.push([m.pos.length, m.uv.length, m.nrm.length, m.idx.length]);
      return {id:uploads.length};
    }
  };
  const stream = AssetExplorerStream.create(io);
  const vp = Float32Array.from({length:16}, (_, i) => Number(i % 5 === 0));
  const frame = () => stream.frame({eye:[0, 0, 80]}, vp);
  const next = op => {
    const job = pending.shift();
    assert.equal(job.args.op, op);
    return job;
  };
  return {stream, pending, next, frame, vp, uploads, freed, errors};
}
function chunk(revision, id = 0) {
  return {revision, chunks:[{id, offset:0, vertices:3, indices:3,
    surfaces:[{material:'panel', first:0, count:3}]}], buffer:new ArrayBuffer(84)};
}
const h = harness();
assert.equal(h.frame(), 0);
assert.equal(h.pending.length, 0);
h.stream.configure(4, 1, false);
h.frame();
h.frame();
assert.equal(h.pending.length, 1);
h.next('view').cb({revision:1, radius:900, chunks:[{id:0, distance:7, count:1}]});
assert.equal(h.frame(), 7);
let flight = h.next('chunk');
assert.deepEqual(flight.args.ids, [0]);
const packet = chunk(1);
flight.cb(packet);
structuredClone(packet.buffer, {transfer:[packet.buffer]});
assert.equal(packet.buffer.byteLength, 0);
assert.equal(h.frame(), 900);
assert.equal(h.stream.stats().bytes, 84);
assert.deepEqual(h.uploads, [[9, 6, 12, 3]]);
let paints = 0;
h.stream.draw((m, surfaces) => { ++paints; assert.equal(m.id, 1); assert.equal(surfaces[0].material, 'panel'); });
assert.equal(paints, 1);
for (let i = 0; i < 100; i++) h.frame();
assert.equal(h.pending.length, 0, 'no resubmission while idle');

h.stream.configure(4, 2, true);
assert.equal(h.freed.length, 1);
h.frame();
const isolated = h.next('view');
assert.equal(isolated.args.isolate, true);
isolated.cb({revision:2, chunks:[{id:5, count:1}]});
h.frame();
const late = h.next('chunk');
h.stream.configure(0, 0, false);
late.cb(chunk(2, 5));
assert.equal(h.uploads.length, 1);
assert.equal(h.stream.stats().bytes, 0);

h.stream.configure(5, 1, false);
h.frame();
h.next('view').cb({revision:1, radius:2, chunks:[{id:0, count:1}]});
h.frame();
const fallback = chunk(1);
fallback.encoded = Buffer.from(fallback.buffer).toString('base64');
delete fallback.buffer;
h.next('chunk').cb(fallback);
assert.equal(h.stream.stats().bytes, 84);
h.stream.reset();
assert.equal(h.freed.length, 2);
h.frame();
const many = Array.from({length:50}, (_, id) => ({id, count:4096}));
h.next('view').cb({revision:1, chunks:many});
h.frame();
const bounded = h.next('chunk');
assert(bounded.args.ids.length * 4096 * 84 <= 2 * 1024 * 1024);
const malformed = chunk(1);
malformed.chunks[0].offset = 1;
bounded.cb(malformed);
assert.equal(h.errors.length, 1);
assert.equal(h.stream.stats().bytes, 0);
h.stream.reset();
// Delayed deliveries on a turning camera must not erase the old view.
// Simulate time explicitly so the 75 ms view throttle is deterministic.
{
  const original = global.performance;
  let now = 1000;
  global.performance = {now:() => now};
  try {
    const f = harness(), pose = {eye:[0,0,0], fly:true};
    const draw = () => {
      const ids = [];
      f.stream.frame(pose, f.vp);
      f.stream.draw(gpu => ids.push(gpu.id));
      return ids;
    };
    function move() { now += 80; f.vp[12] += 1; return draw(); }
    function view(ids) {
      const request = f.next('view');
      assert.equal(request.args.flight, true);
      request.cb({revision:1, radius:500, chunks:ids.map((id, i) => ({id, count:1, distance:i}))});
    }
    function upload(ids) {
      const packet = chunk(1, ids[0]);
      packet.buffer = new ArrayBuffer(84 * ids.length);
      packet.chunks = ids.map((id, i) => ({...chunk(1, id).chunks[0], offset:84 * i}));
      f.next('chunk').cb(packet);
    }
    f.stream.configure(2, 1, false);
    move();
    view([3, 1]);
    draw();
    upload([3, 1]);
    assert.deepEqual(draw(), [2, 1], 'source order wins over distance');
    assert.deepEqual(move(), [2, 1], 'view request in flight');
    view([1, 3]);
    assert.deepEqual(draw(), [2, 1], 'turning cannot reorder coplanar triangles');
    move();
    view([1, 4]);
    assert.deepEqual(draw(), [2, 1], 'missing detail keeps old coverage without duplicates');
    upload([4]);
    assert.deepEqual(draw(), [2, 3], 'retire old coverage when the transfer lands');
    pose.fly = false;
    now += 80;
    draw();
    assert.equal(f.next('view').args.flight, false, 'returning to Orbit restores normal culling');
    f.stream.configure(2, 2, true);
    assert.deepEqual(draw(), [], 'no retained triangles across revisions');
    f.stream.reset();

    const levels = harness(), camera = {eye:[0,0,0], fly:true, fov:Math.PI / 2};
    const key = level => level * 16777216 + 2;
    function render(height = 1200) {
      const rendered = [];
      levels.stream.frame(camera, levels.vp, false, height);
      levels.stream.draw((gpu, surfaces, level) => rendered.push(level));
      return rendered;
    }
    function deliver(level) {
      const job = levels.next('view');
      assert.equal(job.args.focal, 600);
      job.cb({revision:1, radius:700, chunks:[{id:key(level), count:1, lod:level, leaf:2}]});
    }
    function transfer(level) {
      const packet = chunk(1, key(level));
      packet.chunks[0].bounds = [-0.5,-0.5,-0.5,0.5,0.5,0.5];
      const job = levels.next('chunk');
      assert.deepEqual(job.args.ids, [key(level)]);
      job.cb(packet);
    }
    levels.stream.configure(7, 1, false);
    render();
    deliver(3);
    render();
    transfer(3);
    assert.deepEqual(render(), [3]);
    now += 90;
    levels.vp[12] = 0.1;
    render();
    deliver(1);
    assert.deepEqual(render(), [3], 'previous LOD covers a pending transfer');
    transfer(1);
    assert.deepEqual(render(), [1], 'the new LOD replaces its predecessor exactly once');
    now += 90;
    levels.vp[12] = 0.2;
    render();
    deliver(0);
    assert.deepEqual(render(), [1]);
    transfer(0);
    assert.deepEqual(render(), [0]);
    now += 90;
    levels.vp[12] = 3;
    assert.deepEqual(render(), [], 'cached offscreen leaf skips the draw before the native reply');
    deliver(3);
    levels.vp[12] = 0;
    assert.deepEqual(render(), [3], 'a warm return uses the cached variant');
    assert.equal(levels.uploads.length, 3);
    levels.stream.reset();
    assert.equal(levels.freed.length, 3);

    // Orbit uses the same screen-space reductions and settles without polling.
    camera.fly = false;
    const refill = harness(), stationary = () => refill.stream.frame(camera, refill.vp, false, 1200);
    refill.stream.configure(8, 1, false);
    stationary();
    const estimate = () => ({revision:1, radius:600, chunks:[1, 2].map(id =>
      ({id, leaf:id, lod:2, count:4096, distance:2000}))});
    const orbit = refill.next('view');
    assert.equal(orbit.args.focal, 600);
    assert.equal(orbit.args.budget, 3000000);
    orbit.cb(estimate());
    stationary();
    const batch = chunk(1, 1);
    batch.chunks.push({...chunk(1, 2).chunks[0], offset:84});
    batch.buffer = new ArrayBuffer(168);
    refill.next('chunk').cb(batch);
    now += 100;
    stationary();
    for (let i = 0; i < 10; ++i) { now += 100; stationary(); }
    assert.equal(refill.pending.length, 0);
    refill.stream.reset();
  } finally { global.performance = original; }
}
console.log('Asset Explorer streaming passed');
