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
console.log('Asset Explorer streaming passed');
