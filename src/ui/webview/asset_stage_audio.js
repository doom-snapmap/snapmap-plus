/* Asset Workbench stage: Audio waveform (Wave 2 Track 3).
   Owns the Workbench view for: sound. The backend half is src/backend/asset_stage_audio.c (stage id
   "audio"): action "info" resolves the row to its Wwise event, banks, media variants and metadata;
   action "waveform" decodes one variant to peaks and a bounded WAV data URI. The stage draws the
   peaks on a canvas, plays the WAV through WebAudio (volume, speed and loop are preview-only), and
   falls back to the game's own audition (soundPreview) for anything it cannot decode.
   Contract: STAGE_CONTRACT.md of the assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  var BUCKETS = 1024;          // peak buckets asked of the backend (min/max each)
  var CACHE_MAX = 4;           // decoded variants kept per mount (each holds up to a 4 MiB WAV)
  var RULER = 18;              // px under the wave for the time ruler
  var sharedAudio = null;      // one AudioContext for the page; WebView2 limits how many may exist

  function win() { return typeof window !== 'undefined' ? window : {}; }
  function node(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined && text !== null) e.textContent = String(text);
    return e;
  }
  function button(cls, title, text, icon, ctx) {
    var b = node('button', cls);
    b.type = 'button';
    b.title = title;
    if (icon) {
      b.innerHTML = ctx.iconSvg(icon) + (text ? '<span>' + ctx.esc(text) + '</span>' : '');
      if (!text) b.setAttribute('aria-label', title);
    } else b.textContent = text;
    return b;
  }
  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  function secs(s) { return (isFinite(s) && s > 0 ? s : 0).toFixed(2) + 's'; }
  function rateWord(hz) { return !hz ? '' : hz % 1000 === 0 ? (hz / 1000) + ' kHz' : (hz / 1000).toFixed(1) + ' kHz'; }
  function channelWord(n) { return n === 1 ? 'Mono' : n === 2 ? 'Stereo' : n + ' channels'; }
  function now() { var p = win().performance; return p && p.now ? p.now() : Date.now(); }
  function luaCall(event, speed) {
    // Event IDs are not PCM voice IDs. Keep the stock event playable
    // and give the matching rate only as an alternative for a mod WAV.
    var hint = speed && speed !== 1
      ? '\n-- To play a WAV from your mod at this speed, use\n-- audio.play_wav("sound/clip.wav", { pitch = ' + speed + ' })'
      : '';
    return 'audio.post_event("' + String(event).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '")' + hint;
  }
  function frame(fn) {
    var w = win();
    if (typeof w.requestAnimationFrame === 'function') return {raf: w.requestAnimationFrame(fn)};
    return {timer: setTimeout(fn, 33)};
  }
  function cancelFrame(h) {
    if (!h) return;
    var w = win();
    if (h.raf !== undefined && typeof w.cancelAnimationFrame === 'function') w.cancelAnimationFrame(h.raf);
    if (h.timer !== undefined) clearTimeout(h.timer);
  }

  /* ---- The WAV the backend sends: 16-bit PCM, any rate, 1 or 2 channels. ---- */
  function wavBytes(uri) {
    var comma = String(uri || '').indexOf(',');
    if (comma < 0 || typeof atob !== 'function') return null;
    var bin = atob(uri.slice(comma + 1)), out = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  function parseWav(bytes) {
    if (!bytes || bytes.length < 44) return null;
    var dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength), fmt = null, at = 12;
    function tag(o) { return String.fromCharCode(bytes[o], bytes[o + 1], bytes[o + 2], bytes[o + 3]); }
    if (tag(0) !== 'RIFF' || tag(8) !== 'WAVE') return null;
    while (at + 8 <= bytes.length) {
      var id = tag(at), size = dv.getUint32(at + 4, true), body = at + 8;
      if (id === 'fmt ' && size >= 16) fmt = {format: dv.getUint16(body, true), channels: dv.getUint16(body + 2, true),
        rate: dv.getUint32(body + 4, true), bits: dv.getUint16(body + 14, true)};
      else if (id === 'data' && fmt) {
        if (fmt.format !== 1 || fmt.bits !== 16 || !fmt.channels) return null;
        var len = Math.min(size, bytes.length - body), frames = Math.floor(len / (2 * fmt.channels));
        return {rate: fmt.rate, channels: fmt.channels, frames: frames, view: dv, offset: body};
      }
      at = body + size + (size & 1);
    }
    return null;
  }
  function audioContext() {
    var w = win(), AC = w.AudioContext || w.webkitAudioContext;
    if (!AC) return null;
    if (!sharedAudio || sharedAudio.state === 'closed') {
      try { sharedAudio = new AC(); } catch (e) { sharedAudio = null; }
    }
    return sharedAudio;
  }
  function makeBuffer(ac, entry) {
    var pcm = entry.pcm || (entry.pcm = parseWav(wavBytes(entry.data.wav)));
    if (!pcm || !pcm.frames) return null;
    var buf = ac.createBuffer(pcm.channels, pcm.frames, pcm.rate);
    for (var c = 0; c < pcm.channels; c++) {
      var out = buf.getChannelData(c), at = pcm.offset + 2 * c, step = 2 * pcm.channels;
      for (var i = 0; i < pcm.frames; i++, at += step) out[i] = pcm.view.getInt16(at, true) / 32768;
    }
    entry.data.wav = '';           // the samples now live in the AudioBuffer; drop the string
    entry.pcm = null;
    return buf;
  }

  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }
  function numPref(ctx, key, def, lo, hi) {
    var v = Number(pref(ctx, key, def));
    return isFinite(v) ? clamp(v, lo, hi) : def;
  }

  /* ---- Per-mount state ---- */
  function st(ctx) {
    if (!ctx.au) ctx.au = {info: null, infoError: '', pick: 'auto', current: -1, cache: {}, order: [], seq: 0,
      playSeq: 0, nativeSeq: 0,
      mode: null, pos: 0, loop: !!pref(ctx, 'audio.loop', false), volume: numPref(ctx, 'audio.volume', 1, 0, 1.5),
      speed: numPref(ctx, 'audio.speed', 1, 0.5, 1.5), hover: null, drag: false, resume: false,
      src: null, gain: null, startCtx: 0, startWall: 0, startPos: 0, frame: null, nativeName: '', nextSeq: 0,
      declOpen: !!pref(ctx, 'audio.declOpen', false), note: '', baseNote: '', played: 0, ui: {}};
    return ctx.au;
  }
  function entry(a) { return a.current >= 0 ? a.cache[a.current] || null : null; }
  function decoded(a) { var e = entry(a); return e && e.data && e.data.decoded ? e : null; }
  function duration(a) {
    var e = entry(a);
    if (e && e.data && e.data.decoded) return e.data.duration || 0;
    var cat = a.info && a.info.catalog;
    return cat && cat.durationMax > 0 ? cat.durationMax : 0;
  }
  function playable(a) { var e = decoded(a); return e ? Math.min(e.data.wavSeconds || 0, e.data.duration || 0) : 0; }
  function variants(a) { return a.info && a.info.variants ? a.info.variants : []; }

  function position(ctx) {
    var a = st(ctx), d = duration(a);
    if (a.mode === 'web' && a.src && sharedAudio) {
      var p = a.startPos + (sharedAudio.currentTime - a.startCtx) * a.speed, len = playable(a);
      return a.loop && len > 0 ? p % len : Math.min(p, len);
    }
    if (a.mode === 'native') {
      var q = a.startPos + (now() - a.startWall) / 1000 * (a.speed || 1);
      if (d > 0) return a.info && a.info.catalog && a.info.catalog.looping ? q % d : Math.min(q, d);
      return 0;
    }
    return a.pos;
  }

  /* ---- Playback ---- */
  function stopWeb(a) {
    if (a.src) {
      a.src.onended = null;
      try { a.src.stop(); } catch (e) { /* already stopped */ }
      try { a.src.disconnect(); } catch (e2) { /* detached */ }
    }
    if (a.gain) { try { a.gain.disconnect(); } catch (e3) { /* detached */ } }
    a.src = null; a.gain = null;
    if (a.mode === 'web') a.mode = null;
  }
  function stopNative(ctx, tell) {
    var a = st(ctx);
    if (a.mode !== 'native') return;
    a.mode = null;
    a.nativeName = '';
    if (tell) ctx.post({cmd: 'soundPreview', name: '', seq: ++a.nativeSeq});
    note(ctx, '');
  }
  function stopAll(ctx, keep) {
    var a = st(ctx);
    ++a.playSeq;
    if (a.mode === 'web') a.pos = keep ? position(ctx) : 0;
    stopWeb(a);
    stopNative(ctx, true);
    if (!keep) a.pos = 0;
    cancelFrame(a.frame); a.frame = null;
    sync(ctx);
  }
  function startWeb(ctx, from) {
    var a = st(ctx), e = decoded(a), ac;
    if (!e) return false;
    ac = audioContext();
    if (!ac) { note(ctx, 'This window cannot play audio itself. Use Play in game.'); return false; }
    if (!e.buffer) e.buffer = makeBuffer(ac, e);
    if (!e.buffer) { note(ctx, 'The preview could not be read. Use Play in game.'); return false; }
    stopWeb(a); stopNative(ctx, true);
    if (ac.state === 'suspended' && ac.resume) ac.resume();
    var len = e.buffer.duration, at = clamp(from || 0, 0, len);
    if (at >= len - 0.005) at = 0;
    var src = ac.createBufferSource(), gain = ac.createGain();
    src.buffer = e.buffer;
    src.loop = a.loop;
    src.playbackRate.value = a.speed;
    gain.gain.value = a.volume;
    src.connect(gain); gain.connect(ac.destination);
    src.onended = function () {
      if (a.src !== src || !ctx.alive()) return;
      stopWeb(a);
      a.pos = 0;
      sync(ctx);
    };
    src.start(0, at);
    a.src = src; a.gain = gain; a.mode = 'web';
    a.startCtx = ac.currentTime; a.startPos = at;
    animate(ctx);
    return true;
  }
  /* Rebase the running clock (speed or loop changed mid-play) so the playhead does not jump. */
  function rebase(ctx) {
    var a = st(ctx);
    if (a.mode === 'web' && a.src && sharedAudio) {
      a.startPos = position(ctx);
      a.startCtx = sharedAudio.currentTime;
    } else if (a.mode === 'native') {
      a.startPos = position(ctx);
      a.startWall = now();
    }
  }
  /* In the "auto" choice a play follows the container: random, in order, or the one variant. */
  function nextVariant(a) {
    var list = variants(a), n = list.length;
    if (a.pick !== 'auto' || n < 2 || !a.played++) return a.current >= 0 ? a.current : 0;   // the first play is the one on screen
    if (a.info.pick === 'sequence') { a.nextSeq = (a.nextSeq + 1) % n; return a.nextSeq; }
    if (a.info.pick === 'random') {
      var r = Math.floor(Math.random() * (n - 1));
      return r >= a.current ? r + 1 : r;
    }
    return a.current >= 0 ? a.current : 0;
  }
  function play(ctx, fromStart) {
    var a = st(ctx);
    if (!variants(a).length) { native(ctx); return; }
    var want = fromStart ? nextVariant(a) : (a.current >= 0 ? a.current : 0);
    var startAt = fromStart ? 0 : a.pos;
    var pseq = ++a.playSeq;
    if (want !== a.current || !entry(a)) {
      a.pos = startAt;
      load(ctx, want, function (e) {
        if (a.playSeq !== pseq) return;
        if (e.data.decoded) startWeb(ctx, startAt); else native(ctx);
      });
      return;
    }
    if (!decoded(a)) { native(ctx); return; }
    startWeb(ctx, startAt);
    sync(ctx);
  }
  function toggle(ctx, keep) {
    var a = st(ctx);
    if (a.mode) { stopAll(ctx, keep); return; }
    var len = playable(a) || duration(a);
    var fromStart = !(a.pos > 0 && (!len || a.pos < len - 0.005));
    play(ctx, fromStart);
  }
  function native(ctx) {
    if (ctx.localFile) { message(ctx, 'No recording', 'This event has no playable preview.'); return; }
    var a = st(ctx);
    if (a.mode === 'native') { stopAll(ctx, false); return; }
    ++a.playSeq;
    stopWeb(a);
    a.mode = 'native'; a.nativeName = ctx.path; a.startWall = now(); a.startPos = 0; a.pos = 0;
    ctx.post({cmd: 'soundPreview', name: ctx.path, volume: a.volume, speed: a.speed, seq: ++a.nativeSeq});
    note(ctx, '');
    animate(ctx);
    sync(ctx);
  }
  function seek(ctx, t) {
    var a = st(ctx), d = duration(a);
    a.pos = clamp(t, 0, d > 0 ? d : 0);
    if (a.mode === 'web') startWeb(ctx, Math.min(a.pos, playable(a)));
    sync(ctx);
  }

  function animate(ctx) {
    var a = st(ctx);
    cancelFrame(a.frame);
    function step() {
      a.frame = null;
      if (!ctx.alive()) return;
      if (a.mode === 'native') {
        var d = duration(a), looping = a.info && a.info.catalog && a.info.catalog.looping;
        var spd = a.speed || 1;
        var elapsed = a.startPos + (now() - a.startWall) / 1000 * spd;
        if (d > 0 && !looping && elapsed >= d + 0.35 * spd) { stopNative(ctx, false); a.pos = 0; sync(ctx); return; }
      }
      sync(ctx);
      if (a.mode) a.frame = frame(step);
    }
    a.frame = frame(step);
  }

  /* The page's Export menu reads the recording count and the recording on screen from the Apply state. */
  function publishVariants(ctx) {
    var a = st(ctx), total = a.info ? a.info.variantTotal || variants(a).length : 0, cur = a.current >= 0 ? a.current : 0;
    var was = ctx.getApplyState();
    if (was.variants !== total || was.variant !== cur) ctx.setApplyState({variants: total, variant: cur});
  }

  /* ---- Loading ---- */
  function load(ctx, index, then) {
    var a = st(ctx), seq = ++a.seq;
    a.current = index;
    publishVariants(ctx);
    if (a.cache[index]) { show(ctx); if (then) then(a.cache[index]); return; }
    message(ctx, '', 'Decoding the sound...');
    ctx.request('inspect', {action: 'waveform', args: {variant: index, buckets: BUCKETS}}, function (res) {
      var e = res.ok ? {data: res.data || {}} : {data: {decoded: false, why: res.error}};
      a.cache[index] = e;
      a.order.push(index);
      for (var o = 0; a.order.length > CACHE_MAX && o < a.order.length; ) {
        if (a.order[o] === index) { o++; continue; }     // never drop the one just asked for
        delete a.cache[a.order[o]];
        a.order.splice(o, 1);
      }
      if (seq !== a.seq) return;     // a newer choice took the stage
      show(ctx);
      if (then) then(e);
    });
  }
  function show(ctx) {
    var a = st(ctx), e = entry(a), ui = a.ui;
    if (!e) return;
    if (e.data.decoded) {
      message(ctx, null);
      var v = variants(a)[a.current] || {};
      a.baseNote = (e.data.codec || v.codec || '') + (e.data.bytes ? ', ' + assetsWorkbench.formatBytes(e.data.bytes) : '')
        + (e.data.wavSeconds + 0.01 < e.data.duration ? '; the preview holds the first ' + secs(e.data.wavSeconds) : '');
    } else {
      if (e.data.kind === 'plugin_data' && e.data.pluginData) {
        message(ctx, 'Plugin / impulse data', e.data.why || 'This bank entry holds plugin data, not a playable sound recording.');
        a.baseNote = e.data.pluginData.headerSummary || '';
      } else {
        message(ctx, 'No waveform for this variant', (e.data.why || 'It could not be decoded.') + (ctx.localFile ? '' : ' Use Play in game to hear it.'));
        if (e.data.sampleRate && e.data.channels) {
          a.baseNote = (e.data.codec || '') + ', ' + rateWord(e.data.sampleRate) + ', ' + channelWord(e.data.channels).toLowerCase()
            + (e.data.duration ? ', ' + secs(e.data.duration) : '');
        } else {
          a.baseNote = '';
        }
      }
    }
    if (a.mode !== 'native') note(ctx, '');
    if (ui.canvas) ui.canvas.setAttribute('aria-description', recordingSummary(a));
    if (ui.select && ui.select.value !== String(a.pick === 'auto' ? 'auto' : a.current)) ui.select.value = a.pick === 'auto' ? 'auto' : String(a.current);
    sync(ctx);
    ctx.refreshInspector();
  }
  function recordingSummary(a) {
    var e = decoded(a), parts = [];
    if (!e) return '';
    var d = e.data, banks = a.info && a.info.banks && a.info.banks.length ? a.info.banks.join(', ') : d.container;
    if (banks) parts.push(banks);
    parts.push(rateWord(d.sampleRate), channelWord(d.channels), secs(d.duration / a.speed));
    var total = a.info ? a.info.variantTotal || variants(a).length : 1;
    if (total > 1) parts.push('Variant ' + (a.current + 1) + ' of ' + total);
    return parts.join('  |  ');
  }

  /* ---- Canvas, transport and toolbar state ---- */
  function message(ctx, title, text) {
    var ui = st(ctx).ui;
    if (!ui.msg) return;
    ui.msg.hidden = text === null || text === undefined;
    if (ui.msg.hidden) return;
    ui.msgTitle.textContent = title || '';
    ui.msgTitle.hidden = !title;
    ui.msgText.textContent = text;
  }
  function note(ctx, text) { var a = st(ctx); a.note = text; if (a.ui.note) a.ui.note.textContent = text; }
  function syncNative(ctx) {
    var a = st(ctx), ui = a.ui, nat = a.mode === 'native';
    if (ui.native) {
      ui.native.disabled = !a.info && !a.infoError;
      ui.native.setAttribute('aria-pressed', nat ? 'true' : 'false');
      ui.native.title = nat ? 'Stop the sound in the game' : 'Play it through the game\'s sound engine, with its own mix and effects';
      var key = nat ? 'stop' : 'play';
      if (ui.native._shIconKey !== key) {
        ui.native._shIconKey = key;
        ui.native.innerHTML = ctx.iconSvg(nat ? 'square' : 'volume-2') + '<span>' + (nat ? 'Stop in game' : 'Play in game') + '</span>';
      }
    }
    if (ui.note) ui.note.textContent = a.note || '';
  }
  function lengthText(a) {
    var cat = a.info && a.info.catalog;
    if (!decoded(a) && cat && cat.durationMax > 0 && cat.durationMin !== cat.durationMax)
      return secs(cat.durationMin / a.speed) + ' to ' + secs(cat.durationMax / a.speed);
    return duration(a) > 0 ? secs(duration(a) / a.speed) : '';
  }
  function sync(ctx) {
    var a = st(ctx), ui = a.ui, d = duration(a), p = position(ctx), web = a.mode === 'web';
    var canPlay = variants(a).length > 0;
    if (ui.transport) ui.transport.hidden = !canPlay;
    if (ui.scrub && !(ui.scrub.matches && ui.scrub.matches(':active'))) ui.scrub.value = String(Math.round(d ? p * 1000 / d : 0));
    function setPlay(b, label) {
      if (!b) return;
      var on = web;
      b.disabled = !canPlay;
      b.setAttribute('aria-pressed', on ? 'true' : 'false');
      b.title = on ? 'Pause' : 'Play';
      var key = (on ? 'stop:' : 'play:') + (label ? '1' : '0');
      if (b._shIconKey !== key) {
        b._shIconKey = key;
        b.innerHTML = ctx.iconSvg(on ? 'pause' : 'play') + (label ? '<span>' + (on ? 'Pause' : 'Play') + '</span>' : '');
      }
      if (!label) b.setAttribute('aria-label', b.title);
    }
    setPlay(ui.play, false);
    if (ui.loop) { ui.loop.setAttribute('aria-pressed', a.loop ? 'true' : 'false'); ui.loop.disabled = !canPlay; }
    syncNative(ctx);
    // Keep all seeking and playback positions in source seconds. Only
    // the readouts and tick spacing use time at the selected speed.
    var elapsed = p / a.speed, length = d / a.speed;
    if (ui.time) {
      ui.time.textContent = secs(elapsed) + ' / ' + secs(length);
      ui.time.disabled = !(d > 0);
    }
    if (ui.canvas) {
      ui.canvas.setAttribute('aria-valuemax', length.toFixed(2));
      ui.canvas.setAttribute('aria-valuenow', elapsed.toFixed(2));
      ui.canvas.setAttribute('aria-valuetext', secs(elapsed) + ' of ' + secs(length));
    }
    draw(ctx, p);
  }
  function tokens(c) {
    var cs = typeof getComputedStyle === 'function' ? getComputedStyle(c) : null;
    function t(name) { return cs ? String(cs.getPropertyValue(name) || '').trim() : ''; }
    return {teal: t('--asset-teal'), accent: t('--accent'), border: t('--border2'), panel: t('--panel'),
      text: t('--text'), muted: t('--muted'), font: cs && cs.fontFamily ? cs.fontFamily : ''};
  }
  function draw(ctx, p) {
    var a = st(ctx), c = a.ui.canvas, e = decoded(a);
    if (!c || !c.getContext) return;
    var w = c.clientWidth || 0, h = c.clientHeight || 0;
    if (!w || !h) return;
    var dpr = win().devicePixelRatio || 1, bw = Math.round(w * dpr), bh = Math.round(h * dpr);
    if (c.width !== bw) c.width = bw;
    if (c.height !== bh) c.height = bh;
    var g = c.getContext('2d');
    if (!g) return;
    var k = tokens(c), d = duration(a), top = 26, bottom = h - RULER, mid = (top + bottom) / 2, half = (bottom - top) / 2 - 2;
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);
    g.font = '10.5px ' + (k.font || 'sans-serif');
    g.textBaseline = 'middle';
    /* Ruler: a tick every "nice" step that leaves room for its label. */
    var length = d / a.speed;
    if (length > 0) {
      var steps = [0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300], step = steps[steps.length - 1];
      for (var s = 0; s < steps.length; s++) if (steps[s] / length * w >= 64) { step = steps[s]; break; }
      g.fillStyle = k.border; g.fillRect(0, bottom, w, 1);
      for (var t = 0; t <= length + 1e-9; t += step) {
        var x = Math.round(t / length * w) + 0.5;
        g.fillStyle = k.border; g.fillRect(x, bottom, 1, 5);
        g.fillStyle = k.muted;
        if (x < w - 30) g.fillText(t.toFixed(step < 0.1 || step === 0.25 ? 2 : step < 1 ? 1 : 0) + 's', x + 3, bottom + RULER / 2 + 2);
      }
    }
    g.fillStyle = k.border; g.fillRect(0, Math.round(mid), w, 1);
    if (!e || !e.data.peaks) return;
    var mins = e.data.peaks.min || [], maxs = e.data.peaks.max || [], n = Math.min(mins.length, maxs.length);
    var playX = d > 0 ? p / d * w : 0, cut = e.data.wavSeconds && d > 0 ? e.data.wavSeconds / d * w : w;
    for (var col = 0; col < w && n; col++) {
      var b0 = Math.floor(col * n / w), b1 = Math.max(b0 + 1, Math.floor((col + 1) * n / w)), lo = 1, hi = -1;
      for (var b = b0; b < b1 && b < n; b++) { if (mins[b] < lo) lo = mins[b]; if (maxs[b] > hi) hi = maxs[b]; }
      if (hi < lo) continue;
      var y0 = mid - hi * half, y1 = mid - lo * half;
      g.fillStyle = col < playX ? k.teal : k.muted;
      g.globalAlpha = col < cut ? (col < playX ? 1 : 0.6) : 0.3;
      g.fillRect(col, y0, 1, Math.max(1, y1 - y0));
    }
    g.globalAlpha = 1;
    if (d > 0 && (a.mode || p > 0)) { g.fillStyle = k.accent; g.fillRect(Math.round(playX) - 1, top - 6, 2, bottom - top + 6); }
    if (a.hover !== null && d > 0) {
      var hx = clamp(a.hover, 0, w), label = secs(hx / w * length), tw = g.measureText ? g.measureText(label).width : 40;
      g.globalAlpha = 0.6; g.fillStyle = k.text; g.fillRect(Math.round(hx), top - 6, 1, bottom - top + 6); g.globalAlpha = 1;
      var lx = clamp(hx + 6, 2, w - tw - 10);
      g.fillStyle = k.panel; g.fillRect(lx, bottom - 20, tw + 8, 16);
      g.strokeStyle = k.border; g.lineWidth = 1; g.strokeRect(lx + 0.5, bottom - 19.5, tw + 7, 15);
      g.fillStyle = k.text; g.fillText(label, lx + 4, bottom - 12);
    }
  }
  function canvasTime(ctx, ev) {
    var c = st(ctx).ui.canvas, r = c.getBoundingClientRect ? c.getBoundingClientRect() : {left: 0, width: c.clientWidth};
    var w = r.width || c.clientWidth || 1;
    return {x: clamp(ev.clientX - r.left, 0, w), t: clamp((ev.clientX - r.left) / w, 0, 1) * duration(st(ctx))};
  }
  function wireCanvas(ctx, c) {
    var a = st(ctx);
    c.addEventListener('pointerdown', function (ev) {
      if (!(duration(a) > 0) || (ev.button !== undefined && ev.button !== 0)) return;
      if (c.focus) c.focus();
      a.drag = true;
      a.resume = a.mode === 'web';
      if (a.resume) { a.pos = position(ctx); stopWeb(a); }
      if (c.setPointerCapture && ev.pointerId !== undefined) { try { c.setPointerCapture(ev.pointerId); } catch (e) { /* gone */ } }
      var hit = canvasTime(ctx, ev);
      a.hover = hit.x; a.pos = hit.t; sync(ctx);
      if (ev.preventDefault) ev.preventDefault();
    });
    c.addEventListener('pointermove', function (ev) {
      if (!(duration(a) > 0)) return;
      var hit = canvasTime(ctx, ev);
      a.hover = hit.x;
      if (a.drag) a.pos = hit.t;
      if (!a.mode || a.drag) sync(ctx);
    });
    function release() {
      if (!a.drag) return;
      a.drag = false;
      if (a.resume) { a.resume = false; startWeb(ctx, Math.min(a.pos, playable(a))); }
      sync(ctx);
    }
    c.addEventListener('pointerup', release);
    c.addEventListener('pointercancel', release);
    c.addEventListener('pointerleave', function () { a.hover = null; if (!a.mode) sync(ctx); });
    c.addEventListener('keydown', function (ev) {
      var d = duration(a), k = ev.key, handled = true;
      if (k === ' ' || k === 'Spacebar') toggle(ctx, true);
      else if (k === 'ArrowLeft' || k === 'ArrowRight') seek(ctx, position(ctx) + (k === 'ArrowLeft' ? -1 : 1) * (ev.shiftKey ? 1 : 0.1));
      else if (k === 'Home') seek(ctx, 0);
      else if (k === 'End') seek(ctx, d);
      else handled = false;
      if (handled && ev.preventDefault) ev.preventDefault();
    });
  }

  /* Entities-style tokenized combo (.combo / .combo-arrow / .combo-list / .combo-opt) for the variant picker. */
  function buildVariantCombo(ctx, onChange) {
    var a = st(ctx);
    var wrap = node('div', 'combo ab-audio-variant');
    wrap.setAttribute('role', 'combobox');
    wrap.setAttribute('aria-haspopup', 'listbox');
    wrap.setAttribute('aria-expanded', 'false');
    var input = node('input', 'ab-audio-variant-input');
    input.type = 'text';
    input.readOnly = true;
    input.setAttribute('readonly', '');
    input.setAttribute('aria-label', 'Recording to preview');
    var arrow = node('button', 'combo-arrow icon-button');
    arrow.type = 'button';
    arrow.tabIndex = -1;
    arrow.setAttribute('aria-label', 'Show recording options');
    arrow.innerHTML = ctx.iconSvg('chevron-down');
    var list = node('div', 'combo-list');
    list.setAttribute('role', 'listbox');
    wrap.appendChild(input);
    wrap.appendChild(arrow);
    wrap.appendChild(list);

    var opts = [], val = 'auto', active = 0, isDisabled = true, isOpen = false;
    function syncDisplay() {
      var hit = null;
      for (var i = 0; i < opts.length; i++) if (opts[i].value === val) { hit = opts[i]; active = i; break; }
      input.value = hit ? hit.label : (opts[0] ? opts[0].label : '');
      var rows = list.children || [];
      for (var j = 0; j < rows.length; j++) {
        var on = j === active;
        rows[j].className = 'combo-opt' + (on ? ' active' : '');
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
      if (isDisabled || opts.length < 2) return;
      isOpen = true;
      syncDisplay();
      list.style.display = 'block';
      wrap.setAttribute('aria-expanded', 'true');
    }
    function choose(v) {
      val = String(v);
      syncDisplay();
      close();
      onChange(val);
    }
    function setOptions(items) {
      opts = items.slice();
      list.innerHTML = '';
      for (var i = 0; i < opts.length; i++) {
        (function (it, idx) {
          var row = node('div', 'combo-opt', it.label);
          row.setAttribute('role', 'option');
          row.setAttribute('data-value', it.value);
          row.addEventListener('mousedown', function (e) {
            if (e && e.preventDefault) e.preventDefault();
            choose(it.value);
          });
          row.addEventListener('mouseenter', function () {
            active = idx;
            var rows = list.children || [];
            for (var k = 0; k < rows.length; k++) rows[k].className = 'combo-opt' + (k === active ? ' active' : '');
          });
          list.appendChild(row);
        })(opts[i], i);
      }
      syncDisplay();
    }
    function toggleOpen(e) {
      if (e && e.preventDefault) e.preventDefault();
      if (isDisabled) return;
      if (isOpen) close(); else { open(); if (input.focus) input.focus(); }
    }
    input.addEventListener('mousedown', toggleOpen);
    arrow.addEventListener('mousedown', toggleOpen);
    input.addEventListener('keydown', function (e) {
      if (isDisabled || !opts.length) return;
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        if (e.preventDefault) e.preventDefault();
        if (!isOpen) { open(); return; }
        active = (active + (e.key === 'ArrowDown' ? 1 : -1) + opts.length) % opts.length;
        var rows = list.children || [];
        for (var k = 0; k < rows.length; k++) rows[k].className = 'combo-opt' + (k === active ? ' active' : '');
      } else if (e.key === 'Enter' || e.key === ' ') {
        if (e.preventDefault) e.preventDefault();
        if (!isOpen) open();
        else if (opts[active]) choose(opts[active].value);
      } else if (e.key === 'Escape' && isOpen) {
        if (e.preventDefault) e.preventDefault();
        close();
      }
    });
    wrap.addEventListener('focusout', function (e) {
      if (wrap.contains && e && e.relatedTarget && wrap.contains(e.relatedTarget)) return;
      close();
    });
    if (typeof document !== 'undefined' && document.addEventListener) {
      var onDocDown = function (e) {
        if (!isOpen) return;
        if (wrap.contains && e && e.target && wrap.contains(e.target)) return;
        close();
      };
      document.addEventListener('pointerdown', onDocDown, true);
      a.offDoc = function () { if (document.removeEventListener) document.removeEventListener('pointerdown', onDocDown, true); };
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
        wrap.className = 'combo ab-audio-variant' + (isDisabled ? ' disabled' : '');
        if (isDisabled) close();
      }
    });
    Object.defineProperty(wrap, 'options', {
      get: function () { return list.children || []; }
    });
    wrap.setOptions = setOptions;
    wrap.setTitle = function (t) { wrap.title = t; input.title = t; arrow.title = t; };
    wrap.addEventListener('change', function () { onChange(val); });
    return wrap;
  }

  function variantLabel(v) {
    var tail = [];
    if (v.bytes) tail.push(assetsWorkbench.formatBytes(v.bytes));
    if (v.stream && v.stream !== 'bank') tail.push(v.stream);
    return 'Variant ' + (v.index + 1) + (tail.length ? ' (' + tail.join(', ') + ')' : '');
  }
  function fillVariants(ctx) {
    var a = st(ctx), sel = a.ui.select, list = variants(a);
    if (!sel) return;
    var items = [{value: 'auto', label: a.info && a.info.pick === 'random' ? 'Random' : a.info && a.info.pick === 'sequence' ? 'In order' : 'Default'}];
    for (var i = 0; i < list.length; i++) items.push({value: String(i), label: variantLabel(list[i])});
    sel.setOptions(items);
    sel.value = 'auto';
    sel.disabled = list.length < 2;
    sel.hidden = list.length < 2;
    sel.setTitle(list.length < 2 ? 'This sound has one recording' : 'Which recording to preview; the first choice follows the game');
  }

  function onInfo(ctx, res) {
    var a = st(ctx);
    if (!res.ok) {
      a.infoError = res.error || 'This sound could not be read.';
      message(ctx, 'No waveform', a.infoError + (ctx.localFile ? '' : ' Use Play in game to hear it.'));
      note(ctx, '');
      sync(ctx);
      ctx.refreshInspector();
      return;
    }
    a.info = res.data || {};
    publishVariants(ctx);
    fillVariants(ctx);
    ctx.refreshHeader();
    if (variants(a).length) { load(ctx, 0); ctx.refreshInspector(); return; }
    if (ctx.localFile) message(ctx, 'No recording', a.info.actions === 0 ? 'This event stops or changes other sounds.' : 'This event has no recorded clip.');
    else if (!a.info.found) message(ctx, 'Not in the sound banks', 'This sound names no event in the game\'s sound banks, so there is nothing to draw.');
    else if (a.info.silentSources) message(ctx, 'Made by the game as it plays', 'This sound is generated at run time, so there is no recording to draw. Use Play in game to hear it.');
    else message(ctx, 'No recording', 'This event plays no recorded audio' + (a.info.actions === 0 ? ' (it stops or changes other sounds).' : '.'));
    sync(ctx);
    ctx.refreshInspector();
  }

  /* ---- Inspector ---- */
  function field(caption, value, why, min, max, step, onInput) {
    var lab = node('label', 'ab-field ab-audio-field'), cap = node('span', 'ab-audio-cap'), val = node('b', 'ab-audio-val', value + '%');
    var input = node('input', 'ab-audio-range');
    cap.appendChild(document.createTextNode(caption));
    cap.appendChild(val);
    input.type = 'range'; input.min = String(min); input.max = String(max); input.step = String(step);
    input.value = String(value);
    input.title = caption;
    input.addEventListener('input', function () { val.textContent = input.value + '%'; onInput(Number(input.value) / 100); });
    lab.appendChild(cap); lab.appendChild(input);
    if (why) lab.appendChild(node('span', 'why', why));
    return lab;
  }
  function row(dl, term, value, mono) {
    if (value === undefined || value === null || value === '') return;
    dl.appendChild(node('dt', '', term));
    var valueNode = node('dd', mono ? 'ab-audio-mono' : '', value);
    dl.appendChild(valueNode);
    return valueNode;
  }
  function db(v) { return v === null || v === undefined ? '' : (v > 0 ? '+' : '') + v + ' dB'; }
  function loopWord(info) {
    if (info.catalog) return info.catalog.looping ? 'Yes' : 'No';
    var l = info.target && info.target.loop !== null && info.target.loop !== undefined ? info.target.loop : info.containerLoop;
    if (l === null || l === undefined) return '';
    return l === 0 ? 'Yes (until stopped)' : l > 1 ? l + ' times' : 'No';
  }
  function renderInspector(el, ctx) {
    var a = st(ctx), info = a.info, ui = a.ui;
    var sandbox = node('section', 'ab-card ab-audio-sandbox');
    sandbox.appendChild(node('h3', '', 'Preview'));
    sandbox.appendChild(field('Preview volume ', Math.round(a.volume * 100), '', 0, 150, 5, function (v) {
      a.volume = v;
      savePref(ctx, 'audio.volume', v);
      if (a.gain) a.gain.gain.value = v;
      if (a.mode === 'native') ctx.post({cmd: 'soundPreviewParams', volume: a.volume, speed: a.speed});
    }));
    sandbox.appendChild(field('Pitch / speed ', Math.round(a.speed * 100), '', 50, 150, 5, function (v) {
      rebase(ctx);
      a.speed = v;
      savePref(ctx, 'audio.speed', v);
      if (a.src) a.src.playbackRate.value = v;
      if (ui.length) ui.length.textContent = lengthText(a);
      if (ui.canvas) ui.canvas.setAttribute('aria-description', recordingSummary(a));
      sync(ctx);
      if (a.mode === 'native') ctx.post({cmd: 'soundPreviewParams', volume: a.volume, speed: a.speed});
    }));
    var ingame = node('div', 'ab-audio-ingame');
    ui.native = button('btn ab-audio-ingame-btn', 'Play it through the game\'s sound engine', 'Play in game', 'volume-2', ctx);
    ui.native._shIconKey = 'play';
    ui.native.addEventListener('click', function () { native(ctx); });
    ui.note = node('p', 'ab-audio-note', a.note || '');
    if (!ctx.localFile) ingame.appendChild(ui.native);
    ingame.appendChild(ui.note);
    sandbox.appendChild(ingame);
    el.appendChild(sandbox);
    syncNative(ctx);

    var placeHtml = ctx.renderPlaceCard ? ctx.renderPlaceCard() : '';
    if (placeHtml) {
      var placeSlot = node('div', 'ab-audio-place-slot');
      placeSlot.innerHTML = placeHtml;
      el.appendChild(placeSlot);
    }

    var meta = node('section', 'ab-card ab-audio-meta');
    meta.appendChild(node('h3', '', 'Sound details'));
    if (!info) {
      meta.appendChild(node('p', 'ab-description', a.infoError || 'Reading the sound banks...'));
      el.appendChild(meta);
      return;
    }
    var dl = node('dl', 'ab-audio-dl'), cat = info.catalog || null, att = info.attenuation || null, v = variants(a)[a.current >= 0 ? a.current : 0];
    var e = entry(a);
    row(dl, 'Event', info.event, true);
    row(dl, 'Event ID', info.found ? String(info.eventId) : 'Not in the sound banks', !!info.found);
    row(dl, info.banks && info.banks.length > 1 ? 'Banks' : 'Bank', info.banks && info.banks.length ? info.banks.join(', ') : '', true);
    var fmtText = a.baseNote || (v ? (v.codec || '') + (v.bytes ? ', ' + assetsWorkbench.formatBytes(v.bytes) : '') : '');
    row(dl, 'Format', fmtText);
    var total = info.variantTotal || 0;
    row(dl, 'Recordings', total ? total + (total > 1 ? (info.pick === 'random' ? ', picked at random' : info.pick === 'sequence' ? ', played in order' : '') : '') : '');
    if (att) row(dl, 'Distance', 'Full volume to ' + att.minDistance + ', silent at ' + att.maxDistance);
    else if (cat && cat.is2d) row(dl, 'Distance', 'Not positioned (heard everywhere)');
    row(dl, 'Volume', db(info.target && info.target.volume !== null ? info.target.volume : v ? v.volume : null) || (info.found ? '0 dB' : ''));
    var pitch = info.target && info.target.pitch !== null ? info.target.pitch : v ? v.pitch : null;
    if (pitch) row(dl, 'Pitch', (pitch > 0 ? '+' : '') + pitch + ' cents');
    row(dl, 'Looping', loopWord(info));
    if (cat) {
      row(dl, 'Priority', String(cat.priority));
      if (cat.limit) row(dl, 'Limit', 'At most ' + cat.limit + ' at once');
      row(dl, 'Bus', cat.bus, true);
    }
    ui.length = row(dl, 'Length', lengthText(a));
    if (v) {
      var media = [v.codec, v.stream === 'bank' ? 'in the bank' : v.stream, v.container].filter(Boolean).join(', ');
      if (e && (e.data.decoded || (e.data.sampleRate && e.data.channels)))
        media += '; ' + rateWord(e.data.sampleRate) + ', ' + channelWord(e.data.channels).toLowerCase();
      row(dl, 'Media', media);
      if (v.locales && v.locales.length > 1) row(dl, 'Locales', v.locales.join(', '));
      else if (v.locale) row(dl, 'Locale', v.locale);
    }
    if (e && e.data && e.data.pluginData && e.data.pluginData.headerSummary) {
      row(dl, 'Plugin data', e.data.pluginData.headerSummary);
    }
    meta.appendChild(dl);
    if (!ctx.embedded && info.decl && info.decl.text) {
      var det = node('details', 'ab-audio-decl'), sum = node('summary', '', 'Declaration');
      var box = node('div', 'ab-decl'), pre = node('pre', 'ab-decl-text');
      det.open = !!a.declOpen;
      det.addEventListener('toggle', function () { a.declOpen = det.open; savePref(ctx, 'audio.declOpen', a.declOpen); });
      pre.tabIndex = 0;
      pre.innerHTML = ctx.highlight(info.decl.text);
      box.appendChild(pre);
      det.appendChild(sum); det.appendChild(box);
      meta.appendChild(det);

    }
    el.appendChild(meta);
  }

  function copyItems(ctx) {
    var a = st(ctx), info = a.info, event = info && info.found ? info.event : '';
    var out = [{label: 'Copy path', text: ctx.path, title: 'Copy ' + ctx.path, icon: 'copy'}];
    out.push({label: 'Copy Lua snippet', text: event ? luaCall(event, a.speed) : '',
      title: event ? 'Copy ' + luaCall(event) + ' for a script' : 'This sound names no event in the game\'s sound banks',
      icon: 'braces', disabled: !event});
    if (info && info.found && info.eventId)
      out.push({label: 'Copy event ID (' + info.eventId + ')', text: String(info.eventId), title: 'Copy ' + info.eventId, icon: 'copy'});
    return out;
  }

  assetsWorkbench.registerStage('audio', {
    types: ['sound'],
    priority: 10,
    transport: false,
    inlinePlaceCard: true,
    title: function () { return 'Sound'; },
    badge: function () { return ''; },
    renderToolbar: function (el, ctx) {
      var a = st(ctx), ui = a.ui;
      ui.play = button('btn icon icon-button tl-tool ab-audio-play', 'Play the preview', '', 'play', ctx);
      ui.play._shIconKey = 'play:0';
      ui.loop = button('btn icon icon-button tl-tool ab-audio-loop', 'Loop the preview', '', 'repeat', ctx);
      ui.time = node('button', 'ab-audio-time', '0.00s / 0.00s');
      ui.time.type = 'button';
      ui.time.title = 'Click to jump to 0.00s';
      ui.time.setAttribute('aria-live', 'off');
      ui.select = buildVariantCombo(ctx, function (val) {
        var was = a.mode === 'web';
        stopAll(ctx, false);
        a.pick = val === 'auto' ? 'auto' : 'one';
        a.played = 0; a.nextSeq = 0;
        var idx = a.pick === 'auto' ? 0 : Number(val);
        var pseq = ++a.playSeq;
        load(ctx, idx, was ? function (e) { if (a.playSeq === pseq && e.data.decoded) startWeb(ctx, 0); } : null);
      });
      ui.play.addEventListener('click', function () { toggle(ctx, true); });
      ui.loop.addEventListener('click', function () {
        rebase(ctx);
        a.loop = !a.loop;
        savePref(ctx, 'audio.loop', a.loop);
        if (a.src) a.src.loop = a.loop;
        sync(ctx);
      });
      ui.time.addEventListener('click', function () { seek(ctx, 0); });
      el.appendChild(ui.select);
      fillVariants(ctx);
    },
    mountStage: function (canvasHost, transportHost, ctx) {
      var a = st(ctx), ui = a.ui;
      if (transportHost) {
        ui.transport = transportHost;
        ui.scrub = node('input', 'ab-audio-scrub');
        ui.scrub.type = 'range'; ui.scrub.min = '0'; ui.scrub.max = '1000'; ui.scrub.value = '0';
        ui.scrub.setAttribute('aria-label', 'Playback position');
        ui.scrub.addEventListener('input', function () { seek(ctx, duration(a) * Number(ui.scrub.value) / 1000); });
        [ui.play, ui.loop, ui.scrub, ui.time].forEach(function (n) { transportHost.appendChild(n); });
      }
      var stage = node('div', 'ab-audio-stage'), wave = node('div', 'ab-audio-wave');
      ui.canvas = node('canvas', 'ab-audio-canvas');
      ui.canvas.tabIndex = 0;
      ui.canvas.setAttribute('role', 'slider');
      ui.canvas.setAttribute('aria-label', 'Audio waveform');
      ui.canvas.setAttribute('aria-valuemin', '0');
      ui.canvas.title = 'Click or drag to move the playhead; Space plays or pauses';
      ui.msg = node('div', 'ab-stage-empty ab-audio-msg');
      ui.msgTitle = node('strong');
      ui.msgText = node('p', '', 'Reading the sound banks...');
      ui.msgTitle.hidden = true;
      ui.msg.appendChild(ui.msgTitle); ui.msg.appendChild(ui.msgText);
      wave.appendChild(ui.canvas); wave.appendChild(ui.msg);
      stage.appendChild(wave);
      canvasHost.appendChild(stage);
      wireCanvas(ctx, ui.canvas);
      sync(ctx);
      ctx.request('inspect', {action: 'info'}, function (res) { onInfo(ctx, res); });
      frame(function () { if (ctx.alive()) sync(ctx); });   // first paint after layout gives the canvas a size
    },
    unmount: function (ctx) {
      var a = st(ctx);
      ++a.playSeq;
      stopWeb(a);
      if (a.offDoc) { a.offDoc(); a.offDoc = null; }
      /* ctx.post is closed by now; a game audition keeps going until the page replaces or stops it. */
      a.mode = null;
      cancelFrame(a.frame); a.frame = null;
      a.cache = {}; a.order = []; a.ui = {};
    },
    onResize: function (ctx) { sync(ctx); },
    renderInspector: renderInspector,
    copyItems: copyItems,
    onBackendMessage: function (msg, ctx) {
      var a = st(ctx);
      if (msg.kind === 'abTabHidden') { if (a.mode) stopAll(ctx, true); return; }
      if (msg.kind === 'soundSessionOff') { if (a.mode === 'native') { stopNative(ctx, false); sync(ctx); } return; }
      if (msg.kind !== 'soundPreviewResult' || a.mode !== 'native') return;
      if (msg.seq !== undefined && msg.seq !== 0 && msg.seq !== a.nativeSeq) return;
      if (msg.name === a.nativeName && !msg.playing) {
        stopNative(ctx, false);
        note(ctx, msg.reason || 'The game could not play it. Open a map in the SnapMap editor and try again.');
        sync(ctx);
      } else if (msg.playing && msg.name && msg.name !== a.nativeName) {
        stopNative(ctx, false);                // another sound took the game's audition slot
        sync(ctx);
      }
    },
    /* For tests: the pure helpers. */
    _parseWav: parseWav, _luaCall: luaCall
  });
})();
