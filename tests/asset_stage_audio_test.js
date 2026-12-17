/* The Workbench audio stage (asset_stage_audio.js) in a vm sandbox: registration, the info and waveform
   requests, the toolbar, canvas, transport, inspector and footer it renders, WebAudio playback through a fake
   AudioContext (volume, speed, loop, pause, scrub), the game audition fallback, and unmount. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const STAGE = fs.readFileSync(path.join(WEB, 'asset_stage_audio.js'), 'utf8');
assert(!/[^\x00-\x7e]/.test(STAGE.replace(/[\r\n\t]/g, ' ')), 'asset_stage_audio.js must be pure ASCII');
assert(!/<\/script/i.test(STAGE) && !STAGE.includes(')SNAPMAPPLUS'), 'the stage must embed in the page');
const CSS = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8');
const block = CSS.slice(CSS.indexOf('/* Asset Workbench stage: audio */'));
assert(block.length > 40, 'the stage CSS block exists');
const blockEnd = block.search(/\n\s*\/\* Asset Workbench stage: (?!audio)|\n\s*\.modal\.assets /);
const own = blockEnd > 0 ? block.slice(0, blockEnd) : block;
assert(!/#[0-9a-f]{3,8}\b|rgba?\(/i.test(own), 'the audio CSS uses tokens, not colours');
for (const sel of own.match(/^\s*[^{}\/][^{]*\{/gm) || [])
  assert(/\.ab-audio-|\.ab-workbench \.ab-summary \.ab-audition/.test(sel), 'audio CSS selector is prefixed: ' + sel.trim());

/* ---- a small DOM ---- */
let focused = null;
class El {
  constructor(tag) {
    this.tagName = String(tag).toUpperCase(); this.children = []; this.attrs = {}; this.events = {}; this.parentNode = null;
    this._text = ''; this._html = ''; this.className = ''; this.hidden = false; this.disabled = false; this.value = '';
    this.title = ''; this.type = ''; this.open = false; this.style = {};
  }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  insertBefore(c, ref) { const i = this.children.indexOf(ref); if (i < 0) return this.appendChild(c); c.parentNode = this; this.children.splice(i, 0, c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); c.parentNode = null; return c; }
  set innerHTML(h) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._html = String(h); this._text = ''; }
  get innerHTML() { return this._html; }
  set textContent(t) { this.children = []; this._html = ''; this._text = String(t); }
  get textContent() { return this._text + this._html.replace(/<[^>]*>/g, '') + this.children.map(c => c.textContent).join(''); }
  set tabIndex(v) { this.attrs.tabindex = String(v); }
  get tabIndex() { return Number(this.attrs.tabindex); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  addEventListener(k, f) { (this.events[k] = this.events[k] || []).push(f); }
  fire(k, ev) { ev = Object.assign({preventDefault() { ev.prevented = true; }}, ev || {}); (this.events[k] || []).forEach(f => f(ev)); return ev; }
  focus() { focused = this; }
  get classList() { const el = this; return {contains: c => el.className.split(/\s+/).includes(c)}; }
  all(pred, out = []) { for (const c of this.children) { if (pred(c)) out.push(c); c.all(pred, out); } return out; }
  find(cls) { return this.all(c => c.classList.contains(cls))[0] || null; }
  querySelector(sel) { const m = /^\.([\w-]+)$/.exec(sel); return m ? this.find(m[1]) : null; }
  get options() { return this.children.filter(c => c.tagName === 'OPTION'); }
}
class Canvas extends El {
  constructor() { super('canvas'); this.clientWidth = 600; this.clientHeight = 200; this.width = 0; this.height = 0; this.ops = 0; }
  getContext() {
    const c = this;
    return {setTransform() {}, clearRect() {}, fillRect() { c.ops++; }, strokeRect() {}, fillText(label, x) { (c.labels ||= []).push([label, x]); }, measureText: s => ({width: s.length * 6}),
      set fillStyle(v) { c.lastFill = v; }, get fillStyle() { return c.lastFill; }, strokeStyle: '', lineWidth: 1, globalAlpha: 1, font: '', textBaseline: ''};
  }
  getBoundingClientRect() { return {left: 0, width: this.clientWidth}; }
}
const document = {
  createElement: tag => tag === 'canvas' ? new Canvas() : new El(tag),
  createTextNode: t => { const e = new El('#text'); e.textContent = t; return e; }
};

/* ---- WebAudio ---- */
const sources = [], gains = [], contexts = [];
class FakeAudio {
  constructor() { this.currentTime = 0; this.state = 'running'; this.destination = {}; contexts.push(this); }
  createBuffer(ch, frames, rate) {
    const data = Array.from({length: ch}, () => new Float32Array(frames));
    return {numberOfChannels: ch, length: frames, sampleRate: rate, duration: frames / rate, getChannelData: c => data[c]};
  }
  createBufferSource() {
    const s = {playbackRate: {value: 1}, loop: false, started: null, stopped: false,
      connect() {}, disconnect() {}, start(when, off) { s.started = off; }, stop() { s.stopped = true; }};
    sources.push(s);
    return s;
  }
  createGain() { const g = {gain: {value: 1}, connect() {}, disconnect() {}}; gains.push(g); return g; }
}
let frames = new Map(), nextFrame = 0;
const sent = [], copied = [], toasts = [];
const sandbox = vm.createContext({
  document, atob: s => Buffer.from(s, 'base64').toString('binary'), Uint8Array, DataView, Float32Array, console,
  getComputedStyle: () => ({getPropertyValue: n => 'var(' + n + ')', fontFamily: '"Segoe UI"'}),
  setTimeout: fn => { frames.set(++nextFrame, fn); return nextFrame; }, clearTimeout: id => frames.delete(id),
  window: {AudioContext: FakeAudio, devicePixelRatio: 2, performance: {now: () => wall},
    requestAnimationFrame: fn => { frames.set(++nextFrame, fn); return nextFrame; }, cancelAnimationFrame: id => frames.delete(id)}
});
let wall = 0;
function runFrames() { const f = [...frames.values()]; frames.clear(); f.forEach(fn => fn()); }
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(STAGE, sandbox);
const W = vm.runInContext('assetsWorkbench', sandbox);
assert.equal(W.pickStage('sound', 'play_test_sound'), 'audio');
assert.equal(W.pickStage('ammo', 'x'), 'decl', 'other types keep their stage');
const spec = W.getStage('audio');
assert.equal(spec.priority, 10);
assert.equal(spec.transport, false);

/* ---- helpers ---- */
assert.equal(spec._luaCall('Play_A'), 'audio.post_event("Play_A")');
assert.equal(spec._luaCall('a"b\\c'), 'audio.post_event("a\\"b\\\\c")');
function wav(channels, rate, samples) {
  const data = Buffer.alloc(samples.length * 2);
  samples.forEach((s, i) => data.writeInt16LE(s, i * 2));
  const h = Buffer.alloc(44);
  h.write('RIFF', 0); h.writeUInt32LE(36 + data.length, 4); h.write('WAVEfmt ', 8); h.writeUInt32LE(16, 16);
  h.writeUInt16LE(1, 20); h.writeUInt16LE(channels, 22); h.writeUInt32LE(rate, 24); h.writeUInt32LE(rate * channels * 2, 28);
  h.writeUInt16LE(channels * 2, 32); h.writeUInt16LE(16, 34); h.write('data', 36); h.writeUInt32LE(data.length, 40);
  return Buffer.concat([h, data]);
}
{
  const p = spec._parseWav(new Uint8Array(wav(2, 22050, [1, -1, 2, -2])));
  assert.equal(p.channels, 2); assert.equal(p.rate, 22050); assert.equal(p.frames, 2);
  assert.equal(spec._parseWav(new Uint8Array(10)), null);
}

/* ---- mount ---- */
const hosts = {toolbar: new El('div'), canvas: new El('div'), transport: new El('div'), insp: new El('div'), foot: new El('div')};
hosts.transport.hidden = true;
let wb;
const DEFAULT_FOOT = '<div class="ab-foot-target">No entity selected</div><button data-copy="x">copy</button>'
  + '<span class="tl-foot-spacer"></span><button class="btn primary" data-ab-new="1">Place in map</button>';
function refresh() { wb.renderInspector(hosts.insp, hosts.foot); }
wb = W.createWorkbench({
  hosts: {toolbar: hosts.toolbar, canvas: hosts.canvas, transport: hosts.transport},
  helpers: {post: m => sent.push(m), copy: t => copied.push(t), toast: (m, k) => toasts.push([m, k]),
    iconSvg: n => '<svg class="ui-icon"><use href="#icon-' + n + '"></use></svg>', highlight: t => '<span class="tk-key">' + t + '</span>',
    renderDefaultFooter: () => DEFAULT_FOOT,
    renderPlaceCard: () => '<section class="ab-card ab-place"><h3>Place in map</h3></section>'},
  refreshInspector: refresh
});
const SEL = {type: 'sound', path: 'play_test_sound', kind: 3, assetKind: 3, source: 'snapmap', label: 'play_test_sound', typeLabel: 'Sounds'};
assert.equal(wb.show(SEL), true);
refresh();
assert.equal(wb.current().id, 'audio');
assert.equal(wb.placesOwnCard(), true);
assert.equal(hosts.transport.hidden, true, 'no redundant bottom transport bar');

const tb = hosts.toolbar.children;
const [variantSel] = tb;
const [playBtn, loopBtn, scrub, timeEl] = hosts.transport.children;
assert.equal(tb.length, 1, 'top bar holds only the variant selector');
assert.equal(playBtn.tagName, 'BUTTON');
assert(playBtn.innerHTML.includes('#icon-play') && playBtn.classList.contains('icon-button'), 'play is an icon button');
assert.equal(loopBtn.getAttribute('aria-pressed'), 'false');
assert(loopBtn.innerHTML.includes('#icon-repeat'), 'loop is an icon button');
assert.equal(timeEl.textContent, '0.00s / 0.00s');
assert(variantSel.classList.contains('combo') && variantSel.classList.contains('ab-audio-variant'), 'variant uses Entities combo style');
const getNativeBtn = () => hosts.insp.find('ab-audio-ingame-btn');
const getNoteEl = () => hosts.insp.find('ab-audio-note');
assert(getNativeBtn() && getNativeBtn().innerHTML.includes('#icon-volume-2') && getNativeBtn().textContent.includes('Play in game'), 'Play in game lives in Audition sandbox');
assert(getNoteEl() && getNoteEl().classList.contains('ab-audio-note'));
assert.equal(playBtn.disabled, true, 'nothing to play before the info arrives');

const canvas = hosts.canvas.all(c => c.tagName === 'CANVAS')[0];
assert(canvas);
assert.equal(canvas.getAttribute('role'), 'slider');
assert.equal(canvas.getAttribute('tabindex'), '0');
assert.equal(canvas.getAttribute('aria-label'), 'Audio waveform');
const msg = hosts.canvas.find('ab-audio-msg');
assert(!hosts.canvas.find('ab-audio-badge'));
assert.equal(msg.hidden, false);
assert.equal(scrub.type, 'range', 'one shared transport with a seek bar');

assert.equal(sent.length, 1);
assert.deepEqual({cmd: sent[0].cmd, op: sent[0].op, stage: sent[0].stage, action: sent[0].action, name: sent[0].name, args: sent[0].args},
  {cmd: 'assetRequest', op: 'inspect', stage: 'audio', action: 'info', name: 'play_test_sound', args: ''});
assert(hosts.insp.textContent.includes('Reading the sound banks'));

/* ---- info ---- */
const INFO = {name: 'play_test_sound', event: 'Play_Test_Sound', eventId: 123456, banks: ['test.bnk'], found: true, isDecl: true,
  pick: 'random', actions: 1, containerLoop: 1, target: {volume: -6, pitch: null, loop: 0},
  catalog: {group: 'g/', bus: 'World_SFX', attenuation: 'att', looping: false, isSfx: true, is2d: false, streaming: false,
    durationMin: 0.1, durationMax: 0.2, maxAttenuation: 1000, priority: 50, limit: 3},
  attenuation: {id: 8192, minDistance: 100, maxDistance: 1000, points: [[0, 0], [100, 0], [1000, -96]]},
  variantTotal: 2, silentSources: 0,
  variants: [{index: 0, wemId: 1, codec: 'Wwise IMA ADPCM', stream: 'bank', container: 'test.bnk', bytes: 300, partial: false, volume: -3, pitch: 100, loop: null},
    {index: 1, wemId: 2, codec: 'Wwise IMA ADPCM', stream: 'streamed', container: 'streamed.pck', bytes: 2048, partial: false, volume: null, pitch: null, loop: null}],
  decl: {text: 'sound play_test_sound { edit = { } }'}};
wb.dispatch({kind: 'assetResult', id: sent[0].id, op: 'inspect', ok: true, data: INFO});
assert.equal(variantSel.options.length, 3);
assert.equal(variantSel.options[0].textContent, 'Random');
assert.equal(variantSel.options[1].textContent, 'Variant 1 (300 bytes)');
assert.equal(variantSel.options[2].textContent, 'Variant 2 (2.0 KB, streamed)');
assert.equal(variantSel.disabled, false);
assert.equal(sent.length, 2);
assert.equal(sent[1].action, 'waveform');
assert.deepEqual(JSON.parse(sent[1].args), {variant: 0, buckets: 1024});
assert(msg.textContent.includes('Decoding'));

const text = hosts.insp.textContent;
for (const want of ['Preview', 'Preview volume', '100%', 'Pitch / speed', 'Sound details', 'Play_Test_Sound', '123456', 'test.bnk',
  '2, picked at random', 'Full volume to 100, silent at 1000', '-6 dB', 'Priority', '50', 'At most 3 at once', 'World_SFX', '0.10s to 0.20s'])
  assert(text.includes(want), 'inspector shows ' + want + ' in: ' + text);
const decl = hosts.insp.all(c => c.tagName === 'DETAILS')[0];
assert(decl && decl.open === false && decl.find('ab-decl-text').innerHTML.includes('tk-key'), 'collapsible highlighted decl');
decl.open = true; decl.fire('toggle');
refresh();
assert.equal(hosts.insp.all(c => c.tagName === 'DETAILS')[0].open, true, 'the decl stays open across re-renders');

const copyList = wb.copyItems();
assert(Array.isArray(copyList) && copyList.length === 3, 'copy menu offers path, Lua snippet, and event ID');
assert.equal(copyList[0].text, 'play_test_sound');
assert.equal(copyList[1].icon, 'braces');
assert.equal(copyList[1].disabled, false);
assert.equal(copyList[1].text, 'audio.post_event("Play_Test_Sound")');
assert.equal(copyList[2].text, '123456');

/* ---- waveform ---- */
const samples = Array.from({length: 800}, (_, i) => (i % 2 ? -1 : 1) * 8192);
const WAVE0 = {variant: 0, variantTotal: 2, event: 'Play_Test_Sound', eventId: 123456, banks: ['test.bnk'], wemId: 1, container: 'test.bnk',
  stream: 'bank', bytes: 300, codec: 'Wwise IMA ADPCM', partial: false, decoded: true, sampleRate: 8000, channels: 1, frames: 800,
  duration: 0.1, peaks: {count: 4, min: [-0.25, -0.25, -0.1, 0], max: [0.25, 0.25, 0.1, 0]},
  wavRate: 8000, wavChannels: 1, wavSeconds: 0.1, wavBytes: 1644, wav: 'data:audio/wav;base64,' + wav(1, 8000, samples).toString('base64')};
wb.dispatch({kind: 'assetResult', id: sent[1].id, op: 'inspect', ok: true, data: WAVE0});
assert.equal(msg.hidden, true);
assert(!hosts.canvas.find('ab-audio-badge'));
assert.equal(hosts.transport.hidden, false);
assert.equal(canvas.getAttribute('aria-description'), 'test.bnk  |  8 kHz  |  Mono  |  0.10s  |  Variant 1 of 2');
assert.equal(timeEl.textContent, '0.00s / 0.10s');
assert(hosts.insp.textContent.includes('Wwise IMA ADPCM, 300 bytes'), 'format and size live inside Sound details');
const inspCards = hosts.insp.children;
assert(inspCards[0].classList.contains('ab-audio-sandbox') && inspCards[1].classList.contains('ab-audio-place-slot') && inspCards[2].classList.contains('ab-audio-meta'),
  'Place in map sits directly between Audition sandbox and Sound details');
assert(canvas.ops > 600, 'the waveform is drawn');
assert.equal(canvas.width, 1200, 'the backing store follows devicePixelRatio');
assert.equal(canvas.getAttribute('aria-valuemax'), '0.10');
assert.equal(playBtn.disabled, false);
assert(hosts.insp.textContent.includes('8 kHz, mono'));
/* Pin the first recording for the playback checks (the Random choice is checked further down). */
variantSel.value = '0'; variantSel.fire('change');
assert.equal(sent.length, 2, 'a cached variant asks nothing');

/* ---- WebAudio playback ---- */
playBtn.fire('click');
assert.equal(sources.length, 1);
let src = sources[0];
assert.equal(src.started, 0);
assert.equal(src.buffer.sampleRate, 8000);
assert.equal(src.buffer.length, 800);
assert.equal(src.buffer.getChannelData(0)[0], 0.25);
assert.equal(src.buffer.getChannelData(0)[1], -0.25);
assert.equal(playBtn.getAttribute('aria-pressed'), 'true');
assert(playBtn.innerHTML.includes('#icon-pause'));
const [volIn, speedIn] = hosts.insp.all(c => c.tagName === 'INPUT');
volIn.value = '50'; volIn.fire('input');
assert.equal(gains[gains.length - 1].gain.value, 0.5);
speedIn.value = '150'; speedIn.fire('input');
assert.equal(src.playbackRate.value, 1.5);
assert.equal(hosts.insp.all(c => c.classList.contains('ab-audio-val'))[0].textContent, '50%');
/* Advance the clock: 0.02 s of context time at 1.5x is 0.03 s of sound. */
assert.equal(contexts.length, 1, 'one AudioContext for the page');
contexts[0].currentTime = 0.02;
runFrames();
assert.equal(timeEl.textContent, '0.02s / 0.07s');
loopBtn.fire('click');
assert.equal(loopBtn.getAttribute('aria-pressed'), 'true');
assert.equal(src.loop, true);
/* Space pauses where it is. */
let key = canvas.fire('keydown', {key: ' '});
assert(key.prevented);
assert.equal(src.stopped, true);
assert.equal(playBtn.getAttribute('aria-pressed'), 'false');
assert.equal(timeEl.textContent, '0.02s / 0.07s');
/* Space again resumes from there. */
canvas.fire('keydown', {key: ' '});
src = sources[sources.length - 1];
assert(Math.abs(src.started - 0.03) < 1e-9, 'resumed at ' + src.started);
assert.equal(src.loop, true);
canvas.fire('keydown', {key: ' '});
/* Click on the canvas to move the playhead; pressing Play starts from that scrubbed position. */
canvas.fire('pointerdown', {clientX: 300, button: 0});
canvas.fire('pointerup', {clientX: 300});
for (const [rate, elapsed, length, tick] of [[150, '0.03', '0.07', 90.5], [50, '0.10', '0.20', 150.5], [100, '0.05', '0.10', 120.5]]) {
  canvas.labels = [];
  canvas.fire('pointermove', {clientX: 300});
  speedIn.value = String(rate); speedIn.fire('input');
  assert.equal(timeEl.textContent, elapsed + 's / ' + length + 's');
  assert.equal(canvas.getAttribute('aria-valuenow'), elapsed);
  assert.equal(canvas.getAttribute('aria-valuemax'), length);
  assert(hosts.insp.textContent.includes('Length' + length + 's'));
  assert(canvas.getAttribute('aria-description').includes(length + 's'));
  assert(canvas.labels.some(([label,x]) => label === elapsed + 's' && x > 300), 'hover');
  assert(canvas.labels.some(([,x]) => x === tick + 3), 'ruler');
  if (rate !== 100) assert(wb.copyItems()[1].text.includes('audio.play_wav("sound/clip.wav", { pitch = ' + rate / 100));
}
assert.equal(focused, canvas);
const beforeScrubPlay = sources.length;
playBtn.fire('click');
assert.equal(sources.length, beforeScrubPlay + 1);
assert(Math.abs(sources[beforeScrubPlay].started - 0.05) < 1e-9, 'Play starts from scrubbed position');
/* Animation frames must not rewrite button innerHTML while state is unchanged (prevents click drops). */
let playHtmlWrites = 0;
const origHtmlDesc = Object.getOwnPropertyDescriptor(El.prototype, 'innerHTML');
Object.defineProperty(playBtn, 'innerHTML', {
  configurable: true,
  get() { return origHtmlDesc.get.call(this); },
  set(v) { playHtmlWrites++; origHtmlDesc.set.call(this, v); }
});
runFrames();
assert.equal(playHtmlWrites, 0, 'animation frame does not rewrite play button DOM');
delete playBtn.innerHTML;
playBtn.fire('click');
assert.equal(timeEl.textContent, '0.05s / 0.10s', 'Pause holds the playhead');
canvas.fire('keydown', {key: 'End'});
assert.equal(timeEl.textContent, '0.10s / 0.10s');
canvas.fire('keydown', {key: 'Home'});
assert.equal(timeEl.textContent, '0.00s / 0.10s');
/* Dragging while playing pauses the sound and resumes at the release point. */
playBtn.fire('click');
const before = sources.length;
canvas.fire('pointerdown', {clientX: 120, button: 0});
assert.equal(sources[before - 1].stopped, true);
canvas.fire('pointermove', {clientX: 240});
canvas.fire('pointerup', {clientX: 240});
assert.equal(sources.length, before + 1);
assert(Math.abs(sources[before].started - 0.04) < 1e-9);
playBtn.fire('click');
assert.equal(playBtn.getAttribute('aria-pressed'), 'false');
assert.equal(timeEl.textContent, '0.04s / 0.10s', 'Pause holds the seek position');

/* ---- the game's audition ---- */
const posts = () => sent.filter(m => m.cmd === 'soundPreview').map(m => JSON.parse(JSON.stringify(m)));
const paramPosts = () => sent.filter(m => m.cmd === 'soundPreviewParams').map(m => JSON.parse(JSON.stringify(m)));
volIn.value = '100'; volIn.fire('input');
speedIn.value = '100'; speedIn.fire('input');
getNativeBtn().fire('click');
assert.deepEqual(posts(), [{cmd: 'soundPreview', name: 'play_test_sound', volume: 1, speed: 1, seq: 1}]);
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'true');
assert(getNativeBtn().textContent.includes('Stop in game'));
assert.equal(getNoteEl().textContent, '', 'no warning text when playing in game');
/* Live volume and speed changes while playing in game post soundPreviewParams. */
volIn.value = '50'; volIn.fire('input');
speedIn.value = '150'; speedIn.fire('input');
assert.deepEqual(paramPosts(), [
  {cmd: 'soundPreviewParams', volume: 0.5, speed: 1},
  {cmd: 'soundPreviewParams', volume: 0.5, speed: 1.5}
]);
speedIn.value = '100'; speedIn.fire('input');
wall = 50; runFrames();
assert.equal(timeEl.textContent, '0.05s / 0.10s', 'the timer drives the playhead');
/* Stale seq refusal is ignored; matching seq refusal stops and shows reason. */
wb.dispatch({kind: 'soundPreviewResult', playing: false, name: 'play_test_sound', seq: 999, reason: 'stale'});
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'true');
wb.dispatch({kind: 'soundPreviewResult', playing: false, name: 'play_test_sound', seq: 1, reason: 'Open a map in the SnapMap editor first.'});
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'false');
assert.equal(getNoteEl().textContent, 'Open a map in the SnapMap editor first.');
wall = 100; getNativeBtn().fire('click');
getNativeBtn().fire('click');
assert.deepEqual(posts().slice(-2), [
  {cmd: 'soundPreview', name: 'play_test_sound', volume: 0.5, speed: 1, seq: 2},
  {cmd: 'soundPreview', name: '', seq: 3}
]);
assert.equal(getNoteEl().textContent, '');
/* It ends by itself after the decoded length + grace buffer. */
getNativeBtn().fire('click');
wall = 600; runFrames();
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'false');
assert.equal(posts().length, 4, 'a natural end does not post a stop');
/* Session off resets active in-game state without posting another stop. */
wall = 700; getNativeBtn().fire('click');
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'true');
wb.dispatch({kind: 'soundSessionOff'});
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'false');
assert.equal(posts().length, 5);

/* ---- variants ---- */
variantSel.value = '1'; variantSel.fire('change');
const wreq = sent[sent.length - 1];
assert.deepEqual(JSON.parse(wreq.args), {variant: 1, buckets: 1024});
wb.dispatch({kind: 'assetResult', id: wreq.id, op: 'inspect', ok: true,
  data: {variant: 1, decoded: false, codec: 'Vorbis', why: 'This recording uses a format the preview cannot read.'}});
assert.equal(msg.hidden, false);
assert(msg.textContent.includes('No waveform for this variant') && msg.textContent.includes('Play in game'));
assert(!hosts.canvas.find('ab-audio-badge'));
playBtn.fire('click');
assert.equal(posts().slice(-1)[0].name, 'play_test_sound', 'an undecodable variant plays in the game');
getNativeBtn().fire('click');
/* Back to the cached first variant: no new request. */
const n = sent.length;
variantSel.value = '0'; variantSel.fire('change');
assert.equal(sent.length, n);
assert.equal(canvas.getAttribute('aria-description'), 'test.bnk  |  8 kHz  |  Mono  |  0.10s  |  Variant 1 of 2');
assert.equal(msg.hidden, true);
/* Random: the first play is the one on screen, the next one another recording (here the undecodable one,
   which goes to the game's audition). */
vm.runInContext('Math.random = function () { return 0; };', sandbox);
variantSel.value = 'auto'; variantSel.fire('change');
playBtn.fire('click');
assert.equal(playBtn.getAttribute('aria-pressed'), 'true');
assert(canvas.getAttribute('aria-description').endsWith('Variant 1 of 2'));
playBtn.fire('click');
const before2 = posts().length;
playBtn.fire('click');
assert.equal(posts().length, before2 + 1);
assert.equal(getNativeBtn().getAttribute('aria-pressed'), 'true');
assert.equal(variantSel.value, 'auto');
assert(!hosts.canvas.find('ab-audio-badge'));
getNativeBtn().fire('click');

/* ---- unmount ---- */
playBtn.fire('click');
const live = sources[sources.length - 1];
const pendingId = sent[sent.length - 1].id;
const sentBefore = sent.length;
wb.show(null);
assert.equal(live.stopped, true, 'unmount stops the preview');
assert.equal(hosts.transport.hidden, true);
wb.dispatch({kind: 'assetResult', id: pendingId, op: 'inspect', ok: true, data: WAVE0});
runFrames();
assert.equal(sent.length, sentBefore, 'nothing is posted after unmount');

/* ---- a name that is not in the banks ---- */
wb.show(Object.assign({}, SEL, {path: 'sounds/missing'}));
refresh();
const infoReq = sent[sent.length - 1];
wb.dispatch({kind: 'assetResult', id: infoReq.id, op: 'inspect', ok: true,
  data: {name: 'sounds/missing', event: 'play_missing', eventId: 9, banks: [], found: false, isDecl: false, pick: 'none', actions: 0,
    containerLoop: null, target: null, catalog: null, attenuation: null, variantTotal: 0, silentSources: 0, variants: [], decl: null}});
const msg2 = hosts.canvas.find('ab-audio-msg');
assert(msg2.textContent.includes('Not in the sound banks'));
assert.equal(hosts.toolbar.children[0].disabled, true);
assert.equal(wb.copyItems()[1].disabled, true);
assert(hosts.insp.textContent.includes('Not in the sound banks') && !hosts.insp.textContent.includes('no sound declaration'));
assert.equal(sent[sent.length - 1], infoReq, 'no waveform is asked for');

/* ---- a generated sound, and a failed read ---- */
wb.show(Object.assign({}, SEL, {path: 'play_synth'}));
let req = sent[sent.length - 1];
wb.dispatch({kind: 'assetResult', id: req.id, op: 'inspect', ok: true,
  data: Object.assign({}, INFO, {variants: [], variantTotal: 0, silentSources: 1, decl: null})});
assert(hosts.canvas.find('ab-audio-msg').textContent.includes('generated at run time'));
wb.show(Object.assign({}, SEL, {path: 'play_other'}));
req = sent[sent.length - 1];
wb.dispatch({kind: 'assetResult', id: req.id, op: 'inspect', ok: false, error: 'The game\'s sound banks could not be found.'});
assert(hosts.canvas.find('ab-audio-msg').textContent.includes('could not be found. Use Play in game'));
assert.equal(getNativeBtn().disabled, false, 'the game audition stays available');

/* ---- plugin/impulse data and multi-locale metadata ---- */
wb.show(Object.assign({}, SEL, {path: 'play_ir'}));
req = sent[sent.length - 1];
wb.dispatch({kind: 'assetResult', id: req.id, op: 'inspect', ok: true,
  data: Object.assign({}, INFO, {
    variants: [{index: 0, wemId: 881213, codec: 'Wwise IMA ADPCM', stream: 'bank', container: 'English(US)/doom_vo.bnk',
      bytes: 58660, partial: false, volume: null, pitch: null, loop: null,
      locale: 'English(US)', locales: ['English(US)', 'French(France)']}],
    variantTotal: 1})});
const irReq = sent[sent.length - 1];
wb.dispatch({kind: 'assetResult', id: irReq.id, op: 'inspect', ok: true,
  data: {variant: 0, kind: 'plugin_data', decoded: false, codec: 'Plugin / IR data',
    pluginData: {kind: 'plugin_data', subtype: 'impulse_response', bytes: 58660, headerSummary: 'Reverb impulse response (58660 bytes, 800-8000 Hz band, 14665 floats)'},
    why: 'This bank entry holds audio plugin or reverb impulse data, not a playable sound recording.'}});
assert(hosts.canvas.find('ab-audio-msg').textContent.includes('Plugin / impulse data'));
assert(hosts.insp.textContent.includes('English(US), French(France)'));
assert(hosts.insp.textContent.includes('Reverb impulse response'));
wb.show(null);

console.log('asset_stage_audio_test.js: OK');

