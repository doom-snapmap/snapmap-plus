/* mods_workshop.js -- the Mods tab's Workshop window: the mods this computer subscribes to (one row each, with its
   state's one sentence and the player's choices), browsing and subscribing, Link this PC, Publish to the Workshop and
   Publish update, the list a breaking release affects, and the published maps that use an older release. Backend:
   backend/modworkshop.c sh_ws_ui through the Mods slot's three actions (workshop, workshopRead, workshopMap). All text
   goes through textContent. Browser global plus CommonJS test export, pure ASCII. */
var modsWorkshop = (function () {
  var PAGES = {subscribed: 'Subscribed', browse: 'Workshop', account: 'This PC'};
  /* The verbs each action carries (backend/modworkshop.h SH_WS_UI_*). */
  var READ_VERBS = ['list', 'browse', 'linkStart', 'linkPoll', 'impact', 'unsubscribePreview'];
  var CHANGE_VERBS = ['subscribe', 'unsubscribe', 'update', 'rollback', 'ask', 'copy', 'edit', 'publish'];
  var MAP_VERBS = ['keep'];
  var BUSY_TEXT = {subscribe: 'Subscribing...', unsubscribe: 'Unsubscribing...', update: 'Updating...',
                   rollback: 'Rolling back...', copy: 'Copying it into your mods...', edit: 'Copying it into your mods...',
                   publish: 'Publishing to the Workshop...', keep: 'Keeping the map on its release...',
                   browse: 'Reading the Workshop...', linkStart: 'Starting the link...'};
  var EMPTY_SUBSCRIBED = 'You are not subscribed to any Workshop mod. Find one under Workshop.';
  var LINK_TEXT = 'Link this PC to your Workshop account so your subscriptions follow you to every computer you use.';
  var LINKED_TEXT = 'This PC is linked to your Workshop account. Your subscriptions follow you to every computer you link.';
  var REPUBLISH_TEXT = 'Open the map in the SnapMap editor and publish it again: the published copy then uses the release ' +
                       'you have now.';
  var IMPACT_HEAD = 'What this release changes in your maps';
  var IMPACT_LINE = 'Update moves every map to the new release: a changed object uses its new version, and a removed one ' +
                    'shows a stand-in. Keep the open map on its release to have it play exactly as before.';
  var UNSUBSCRIBE_LINE = 'These maps place objects of this mod. After you unsubscribe they show stand-ins until you ' +
                         'subscribe again.';

  function str(v) { return typeof v === 'string' ? v : (v === null || v === undefined ? '' : String(v)); }
  function num(v) { var n = Number(v); return isFinite(n) ? n : 0; }
  function arr(v) { return Array.isArray(v) ? v : []; }
  function obj(v) { return v && typeof v === 'object' && !Array.isArray(v) ? v : null; }
  function plural(n, one, many) { return n + ' ' + (n === 1 ? one : (many || one + 's')); }
  function formatSize(bytes) {
    var b = num(bytes);
    if (b <= 0) return '';
    if (b < 1024 * 1024) return Math.max(1, Math.round(b / 1024)) + ' KB';
    return (b / (1024 * 1024)).toFixed(b < 10 * 1024 * 1024 ? 1 : 0) + ' MB';
  }

  /* A Mods slot request for a Workshop verb: {cmd:'modsAction', action, arg:"<verb>\t<field>..."}; null for a verb
     the backend does not know. A field never holds a tab or a newline. */
  function request(verb, fields) {
    var action = READ_VERBS.indexOf(verb) >= 0 ? 'workshopRead' : CHANGE_VERBS.indexOf(verb) >= 0 ? 'workshop'
               : MAP_VERBS.indexOf(verb) >= 0 ? 'workshopMap' : '';
    if (!action) return null;
    var parts = [verb].concat(arr(fields).map(function (f) { return str(f).replace(/[\t\r\n]+/g, ' '); }));
    return {cmd: 'modsAction', action: action, arg: parts.join('\t')};
  }
  function isWorkshopAction(action) { return action === 'workshop' || action === 'workshopRead' || action === 'workshopMap'; }
  function verbOf(arg) { var s = str(arg); var t = s.indexOf('\t'); return t < 0 ? s : s.slice(0, t); }

  function normSub(s) {
    s = obj(s) || {};
    return {id: str(s.id), name: str(s.name) || str(s.id), release: num(s.release), staged: num(s.staged),
            previous: num(s.previous), size: num(s.size), state: str(s.state), sentence: str(s.sentence),
            ask: s.ask === true, owned: s.owned === true, breaking: s.breaking === true, paused: s.paused === true,
            canUpdate: s.canUpdate === true, canRollBack: s.canRollBack === true};
  }
  function normPublished(p) {
    p = obj(p) || {};
    return {map: str(p.map), mod: str(p.mod), uses: num(p.uses), latest: num(p.latest)};
  }
  /* The backend's list answer: linked, notices, subscriptions, published maps behind, and the mods this computer
     published (id and its newest release). */
  function normList(d) {
    d = obj(d) || {};
    var owned = {};
    arr(d.owned).forEach(function (o) { o = obj(o); if (o && str(o.id)) owned[str(o.id).toLowerCase()] = num(o.release); });
    return {linked: d.linked === true, notices: arr(d.notices).map(str).filter(function (s) { return !!s; }),
            subs: arr(d.subs).map(normSub).filter(function (s) { return !!s.id; }),
            published: arr(d.published).map(normPublished).filter(function (p) { return p.uses > 0 && p.latest > p.uses; }),
            owned: owned};
  }
  function normBrowse(d) {
    var b = obj(d && d.browse) || {};
    return {mods: arr(b.mods).map(function (m) {
              m = obj(m) || {};
              return {id: str(m.id), name: str(m.name) || str(m.id), summary: str(m.summary), release: num(m.head_seq),
                      subscribers: num(m.subscribers)};
            }).filter(function (m) { return /^[a-z][a-z0-9]{7}$/.test(m.id); }),
            cursor: str(b.cursor)};
  }
  function normImpact(d) {
    d = obj(d) || {};
    return {id: str(d.id), name: str(d.name), release: num(d.release), staged: num(d.staged),
            maps: arr(d.maps).map(function (m) {
              m = obj(m) || {};
              return {map: str(m.map) || 'A map without a name', removed: m.removed === true, objects: arr(m.objects).map(str)};
            })};
  }
  /* "Hell Arena uses release 6 of Eternal Demons; release 8 is available." */
  function publishedText(p) {
    return p.map + ' uses release ' + p.uses + ' of ' + p.mod + '; release ' + p.latest + ' is available.';
  }
  function releaseText(s) {
    var parts = [];
    if (s.release) parts.push('Release ' + s.release);
    var size = formatSize(s.size);
    if (size) parts.push(size);
    return parts.join(', ');
  }

  function create(env) {
    var doc = env.document, byId = env.byId;
    var st = {open: false, page: 'subscribed', list: normList(null), known: false, busy: '', browse: null, query: '',
              link: null, impact: null, impactId: '', confirm: null, publishMod: null, opener: null, closeBtn: null,
              status: '', tone: ''};
    var pollTimer = null;
    /* One request at a time: each answers once, in order, so the answer is the outstanding request's. */
    var pending = null, queue = [];

    function el(tag, cls, text) {
      var n = doc.createElement(tag);
      if (cls) n.className = cls;
      if (text !== undefined && text !== null) n.textContent = str(text);
      return n;
    }
    function clear(n) { while (n && n.firstChild) n.removeChild(n.firstChild); }
    function button(text, cls, fn, label) {
      var b = el('button', 'btn' + (cls ? ' ' + cls : ''), text);
      b.type = 'button';
      if (label) { b.title = label; b.setAttribute('aria-label', label); }
      b.disabled = !!st.busy;
      b.addEventListener('click', fn);
      return b;
    }
    function post(r) { pending = r; env.post(r.m); }
    function send(verb, fields, quietly) {
      var m = request(verb, fields);
      if (!m) return false;
      if (!quietly) {
        if (st.busy) { env.toast('Another Workshop request is still running.', 'warn'); return false; }
        st.busy = verb;
        st.status = BUSY_TEXT[verb] || '';
        st.tone = '';
        render();
      }
      var r = {verb: verb, quiet: !!quietly, m: m};
      if (pending) {
        /* a quiet read already waiting is asked once */
        if (quietly && (pending.m.arg === m.arg || queue.some(function (q) { return q.m.arg === m.arg; }))) return true;
        queue.push(r);
      } else post(r);
      return true;
    }
    function refreshList() { return send('list', [], true); }

    /* ---- the window */
    function overlay(on) {
      var ov = byId('modsWorkshopModal');
      if (!ov) return;
      ov.style.display = on ? 'flex' : 'none';
      ov.setAttribute('aria-hidden', on ? 'false' : 'true');
    }
    function open(page, opener) {
      st.open = true;
      st.status = '';
      st.tone = '';
      if (page && (PAGES[page] || page === 'impact' || page === 'unsubscribe' || page === 'publish')) st.page = page;
      if (opener !== undefined) st.opener = opener;
      overlay(true);
      render();
      refreshList();
      if (st.page === 'browse' && !st.browse) send('browse', [st.query], true);
      if (st.closeBtn && st.closeBtn.focus) st.closeBtn.focus();
    }
    function close() {
      if (!st.open) return;
      st.open = false;
      stopPoll();
      overlay(false);
      clear(byId('modsWorkshopHost'));
      if (st.opener && st.opener.focus) st.opener.focus();
      st.opener = null;
    }
    function go(page) {
      st.page = page;
      if (page === 'browse' && !st.browse) send('browse', [st.query], true);
      render();
    }
    function head(host, text) {
      var h = el('div', 'mods-map-head');
      var t = el('div', 'modal-title', text);
      t.id = 'modsWorkshopTitle';
      h.appendChild(t);
      var x = el('button', 'btn mods-map-close', 'Close');
      x.type = 'button';
      x.title = 'Close (Esc)';
      x.addEventListener('click', close);
      h.appendChild(x);
      st.closeBtn = x;
      host.appendChild(h);
    }
    function tabs(host) {
      var bar = el('div', 'mods-ws-tabs');
      bar.setAttribute('role', 'tablist');
      Object.keys(PAGES).forEach(function (p) {
        var b = el('button', 'btn' + (st.page === p ? ' primary' : ''), PAGES[p]);
        b.type = 'button';
        b.setAttribute('role', 'tab');
        b.setAttribute('aria-selected', st.page === p ? 'true' : 'false');
        b.setAttribute('data-page', p);
        b.addEventListener('click', function () { go(p); });
        bar.appendChild(b);
      });
      host.appendChild(bar);
    }
    function statusLine(host) {
      var s = el('div', 'mods-status' + (st.tone ? ' ' + st.tone : ''), st.status);
      s.setAttribute('role', 'status');
      s.id = 'modsWorkshopStatus';
      host.appendChild(s);
    }
    function render() {
      var host = byId('modsWorkshopHost');
      if (!host || !st.open) return;
      clear(host);
      var titles = {impact: IMPACT_HEAD, unsubscribe: 'Unsubscribe', publish: 'Publish to the Workshop'};
      head(host, titles[st.page] || 'Workshop');
      if (PAGES[st.page]) tabs(host);
      var body = el('div', 'mods-map-body');
      host.appendChild(body);
      if (st.page === 'subscribed') renderSubscribed(body);
      else if (st.page === 'browse') renderBrowse(body);
      else if (st.page === 'account') renderAccount(body);
      else if (st.page === 'impact') renderImpact(body);
      else if (st.page === 'unsubscribe') renderUnsubscribe(body);
      else if (st.page === 'publish') renderPublish(body);
      statusLine(host);
    }

    /* ---- Subscribed: one row per subscription, its sentence and its choices */
    function subRow(s) {
      var row = el('div', 'mods-map-row mods-ws-row');
      row.setAttribute('data-id', s.id);
      row.setAttribute('data-state', s.state);
      var text = el('div', 'mods-row-text');
      text.appendChild(el('div', 'mods-row-name', s.name));
      var rel = releaseText(s);
      if (rel) text.appendChild(el('div', 'mods-row-sub', rel));
      text.appendChild(el('div', 'mods-map-uses mods-ws-sentence', s.sentence));
      var acts = el('div', 'mods-ws-actions');
      if (s.breaking) acts.appendChild(button('See the list', '', function () { showImpact(s); },
        'The maps and objects release ' + s.staged + ' of ' + s.name + ' changes'));
      if (s.canUpdate) acts.appendChild(button('Update now', 'primary', function () { send('update', [s.id]); },
        'Use release ' + s.staged + ' of ' + s.name + ' now'));
      if (s.canRollBack) acts.appendChild(button('Roll back', '', function () { send('rollback', [s.id]); },
        'Go back to release ' + s.previous + '; automatic updates of ' + s.name + ' wait for a newer release'));
      var ask = el('label', 'mods-ws-ask');
      var box = el('input');
      box.type = 'checkbox';
      box.checked = s.ask;
      box.disabled = !!st.busy;
      box.addEventListener('change', function () { send('ask', [s.id, box.checked ? '1' : '0']); });
      ask.appendChild(box);
      ask.appendChild(el('span', '', 'Ask before updating'));
      acts.appendChild(ask);
      acts.appendChild(button('Make my own copy', '', function () { send('copy', [s.id]); },
        'Copy ' + s.name + ' into your mods as a mod of your own, to change as you like'));
      if (s.owned) acts.appendChild(button('Edit this mod here', '', function () { send('edit', [s.id]); },
        'Copy your mod into your mods folder to edit it; your folder then serves instead of the Workshop release'));
      acts.appendChild(button('Unsubscribe', 'danger', function () { send('unsubscribePreview', [s.id]); },
        'See the maps that place ' + s.name + ' before you unsubscribe'));
      text.appendChild(acts);
      row.appendChild(text);
      return row;
    }
    function renderSubscribed(body) {
      st.list.notices.forEach(function (n) { body.appendChild(el('div', 'mods-note mods-ws-notice', n)); });
      if (!st.known) { body.appendChild(el('div', 'list-empty', 'Reading your subscriptions...')); return; }
      if (!st.list.subs.length) body.appendChild(el('div', 'list-empty', EMPTY_SUBSCRIBED));
      var list = el('div', 'mods-ws-subs');
      list.setAttribute('role', 'list');
      st.list.subs.forEach(function (s) { list.appendChild(subRow(s)); });
      body.appendChild(list);
      if (st.list.published.length) {
        body.appendChild(el('div', 'mods-section-head', 'Your published maps'));
        st.list.published.forEach(function (p) {
          var row = el('div', 'mods-map-row mods-ws-published');
          row.appendChild(el('div', 'mods-row-text', publishedText(p)));
          row.appendChild(button('Republish', '', function () {
            st.status = REPUBLISH_TEXT;
            st.tone = 'ok';
            render();
          }, 'How to have ' + p.map + ' use release ' + p.latest));
          body.appendChild(row);
        });
      }
    }

    /* ---- Workshop: search and subscribe */
    function renderBrowse(body) {
      var form = el('div', 'search-field mods-ws-search');
      var input = el('input');
      input.type = 'text';
      input.id = 'modsWorkshopQuery';
      input.placeholder = 'Search the Workshop...';
      input.setAttribute('aria-label', 'Search the Workshop');
      input.value = st.query;
      input.addEventListener('keydown', function (e) {
        if (e.key === 'Enter') { st.query = str(input.value).trim(); st.browse = null; send('browse', [st.query]); }
      });
      form.appendChild(input);
      body.appendChild(form);
      if (!st.browse) { body.appendChild(el('div', 'list-empty', 'Reading the Workshop...')); return; }
      if (!st.browse.mods.length) {
        body.appendChild(el('div', 'list-empty', st.query ? 'No Workshop mod matches the search.' : 'The Workshop has no mods yet.'));
        return;
      }
      var subscribed = {};
      st.list.subs.forEach(function (s) { subscribed[s.id] = true; });
      st.browse.mods.forEach(function (m) {
        var row = el('div', 'mods-map-row mods-ws-mod');
        row.setAttribute('data-id', m.id);
        var text = el('div', 'mods-row-text');
        text.appendChild(el('div', 'mods-row-name', m.name));
        if (m.summary) text.appendChild(el('div', 'mods-map-uses', m.summary));
        text.appendChild(el('div', 'mods-row-sub', 'Release ' + m.release + ', ' + plural(m.subscribers, 'subscriber')));
        row.appendChild(text);
        if (subscribed[m.id]) row.appendChild(el('span', 'mods-ws-badge', 'Subscribed'));
        else row.appendChild(button('Subscribe', 'primary', function () { send('subscribe', [m.id, m.name]); },
          'Subscribe to ' + m.name + '; it downloads in the background'));
        body.appendChild(row);
      });
      if (st.browse.cursor) body.appendChild(button('More', '', function () {
        send('browse', [st.query, st.browse.cursor]);
      }, 'The next page of the Workshop'));
    }

    /* ---- This PC: Link this PC */
    function stopPoll() { if (pollTimer !== null && env.cancel) env.cancel(pollTimer); pollTimer = null; }
    function startPoll(seconds) {
      stopPoll();
      var deadline = Date.now() + 600000;   /* 10 minutes max per product connector contract */
      if (env.every) pollTimer = env.every(function () {
        if (Date.now() > deadline) {
          stopPoll();
          st.link = null;
          st.status = 'The code expired. Press Link this PC to get a new one.';
          st.tone = 'err';
          render();
          return;
        }
        send('linkPoll', [], true);
      }, Math.max(2, seconds) * 1000);
    }
    function renderAccount(body) {
      if (st.list.linked) { body.appendChild(el('div', 'mods-note', LINKED_TEXT)); return; }
      body.appendChild(el('div', 'mods-note', LINK_TEXT));
      if (st.link && st.link.code) {
        body.appendChild(el('div', 'mods-section-head', st.link.opened
          ? 'Confirm this code on the Workshop page your browser opened'
          : 'Enter this code at ' + (st.link.url || 'https://www.snapmapplus.com/link')));
        var code = el('div', 'mods-ws-code', st.link.code);
        code.id = 'modsWorkshopCode';
        body.appendChild(code);
        if (st.link.url) {
          body.appendChild(el('div', 'mods-note', 'Link page: ' + st.link.url));
        }
      }
      body.appendChild(button('Link this PC', 'primary', function () { send('linkStart', []); },
        'Open the Workshop in your browser to link this computer to your account'));
    }

    /* ---- a breaking release: the maps and objects it changes, and the three choices */
    function showImpact(s) { st.impactId = s.id; st.impact = null; st.page = 'impact'; render(); send('impact', [s.id], true); }
    function renderImpact(body) {
      var s = subById(st.impactId);
      if (!st.impact) { body.appendChild(el('div', 'list-empty', 'Reading your maps...')); return; }
      var im = st.impact;
      body.appendChild(el('div', 'mods-note', s ? s.sentence : ''));
      im.maps.forEach(function (m) {
        var row = el('div', 'mods-map-row mods-ws-impact');
        var text = el('div', 'mods-row-text');
        text.appendChild(el('div', 'mods-row-name', m.map));
        text.appendChild(el('div', 'mods-map-uses', m.objects.join(', ')));
        if (m.removed) text.appendChild(el('div', 'mods-map-uses', 'Something it places is removed and shows a stand-in after Update.'));
        row.appendChild(text);
        body.appendChild(row);
      });
      body.appendChild(el('div', 'mods-note', IMPACT_LINE));
      var foot = el('div', 'modal-actions mods-map-foot');
      foot.appendChild(button('Update', 'primary', function () { send('update', [st.impactId]); },
        'Move every map to release ' + im.staged));
      if (im.release) foot.appendChild(button('Keep the open map on release ' + im.release, '', function () {
        send('keep', [st.impactId]);
      }, 'The map open in the editor keeps release ' + im.release + ' of this mod, whatever you update'));
      if (s && s.canRollBack) foot.appendChild(button('Roll back', '', function () { send('rollback', [st.impactId]); },
        'Go back to release ' + s.previous + ' and pause automatic updates of this mod'));
      foot.appendChild(button('Back', '', function () { go('subscribed'); }));
      body.appendChild(foot);
    }

    /* ---- Unsubscribe: the maps it affects first */
    function renderUnsubscribe(body) {
      var c = st.confirm;
      if (!c) return;
      if (c.maps.length) {
        body.appendChild(el('div', 'mods-note', UNSUBSCRIBE_LINE));
        c.maps.forEach(function (m) {
          var row = el('div', 'mods-map-row');
          var text = el('div', 'mods-row-text');
          text.appendChild(el('div', 'mods-row-name', m.map));
          text.appendChild(el('div', 'mods-map-uses', m.objects.join(', ')));
          row.appendChild(text);
          body.appendChild(row);
        });
      } else body.appendChild(el('div', 'mods-note', 'None of your maps place objects of ' + c.name + '.'));
      var foot = el('div', 'modal-actions mods-map-foot');
      foot.appendChild(button('Unsubscribe', 'danger', function () { send('unsubscribe', [c.id]); },
        'Unsubscribe from ' + c.name + ' on every computer linked to your account'));
      foot.appendChild(button('Cancel', '', function () { st.confirm = null; go('subscribed'); }));
      body.appendChild(foot);
    }

    /* ---- Publish to the Workshop / Publish update: an optional label and notes */
    function renderPublish(body) {
      var m = st.publishMod;
      if (!m) return;
      var release = ownedRelease(m.salt);
      body.appendChild(el('div', 'mods-note', release
        ? 'Publish ' + m.name + ' as its next release. Only the files that changed are sent.'
        : 'Publish ' + m.name + ' to the Workshop so anyone can subscribe to it.'));
      var label = el('input');
      label.type = 'text';
      label.id = 'modsWorkshopLabel';
      label.placeholder = 'Release name (optional)';
      label.setAttribute('aria-label', 'Release name');
      body.appendChild(label);
      var notes = el('textarea');
      notes.id = 'modsWorkshopNotes';
      notes.placeholder = 'What changed (optional)';
      notes.setAttribute('aria-label', 'What changed');
      body.appendChild(notes);
      var foot = el('div', 'modal-actions mods-map-foot');
      foot.appendChild(button(release ? 'Publish update' : 'Publish to the Workshop', 'primary', function () {
        send('publish', [m.key, str(label.value).trim(), str(notes.value).trim()]);
      }));
      foot.appendChild(button('Cancel', '', close));
      body.appendChild(foot);
    }

    function subById(id) {
      for (var i = 0; i < st.list.subs.length; i++) if (st.list.subs[i].id === id) return st.list.subs[i];
      return null;
    }
    function ownedRelease(salt) { var k = str(salt).toLowerCase(); return st.list.owned[k] || 0; }

    /* ---- answers */
    function onResult(d) {
      if (!d || !isWorkshopAction(str(d.action))) return false;
      var data = obj(d.data) || {}, ok = d.ok === true || data.ok === true;
      var message = str(d.message || data.message), r = pending, verb = '';
      pending = null;
      if (queue.length) post(queue.shift());
      if (!r) return true;
      if (!r.quiet) { verb = r.verb; st.busy = ''; }
      if (r.quiet) {
        /* a quiet read: the list, a page of the Workshop, the impact, a link poll */
        if (has(data, 'subs')) {
          st.list = normList(data);
          st.known = true;
          if (st.tone === 'err') { st.status = ''; st.tone = ''; }
          if (env.changed) env.changed();
        }
        else if (has(data, 'browse')) {
          st.browse = normBrowse(data);
          if (st.tone === 'err') { st.status = ''; st.tone = ''; }
        }
        else if (has(data, 'maps') && st.page === 'impact') st.impact = normImpact(data);
        else if (data.linked === true) { stopPoll(); st.link = null; st.status = message; st.tone = 'ok'; refreshList(); }
        else if (!ok && pollTimer !== null) { stopPoll(); st.link = null; st.status = message; st.tone = 'err'; }
        else if (!ok && message && st.open) { st.status = message; st.tone = 'err'; }
        render();
        return true;
      }
      if (verb === 'browse') {
        if (ok) {
          var page = normBrowse(data);
          var parts = str(r.m.arg).split('\t');
          if (parts[2] && st.browse) {
            var seen = {};
            var merged = [];
            st.browse.mods.concat(page.mods).forEach(function (m) {
              if (!seen[m.id]) { seen[m.id] = true; merged.push(m); }
            });
            st.browse = {mods: merged, cursor: page.cursor};
          } else st.browse = page;
        }
      }
      else if (verb === 'linkStart') {
        if (ok) {
          st.link = {code: str(data.code), url: str(data.url), opened: data.opened !== false};
          startPoll(num(data.interval) || 5);
        }
      } else if (verb === 'unsubscribePreview') {
        if (ok) {
          var imp = normImpact(data);
          st.confirm = {id: imp.id, name: imp.name, maps: imp.maps};
          st.page = 'unsubscribe';
          if (!st.open) open('unsubscribe');
        }
      } else if (verb === 'publish') {
        if (ok) { st.publishMod = null; st.page = 'subscribed'; }
      } else if (verb === 'unsubscribe' || verb === 'update' || verb === 'rollback' || verb === 'keep') {
        if (ok && (st.page === 'unsubscribe' || st.page === 'impact')) { st.page = 'subscribed'; st.confirm = null; }
      }
      st.status = message;
      st.tone = ok ? (message ? 'ok' : '') : 'err';
      if (message && verb !== 'browse') env.toast(message, ok ? 'ok' : 'err');
      if (d.applyPending) env.toast('The game has not taken the change yet; press Refresh to bring it in.', 'warn');
      /* a change: the list again (its sentences and buttons follow it) */
      if (CHANGE_VERBS.concat(MAP_VERBS).indexOf(verb) >= 0) refreshList();
      render();
      return true;
    }
    function has(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }

    function onKey(e) {
      if (!st.open) return;
      if (e.key === 'Escape') { if (e.preventDefault) e.preventDefault(); close(); }
    }
    function bind() {
      var b = byId('modsWorkshopBtn');
      if (b) b.addEventListener('click', function () { open('subscribed', b); });
      var ov = byId('modsWorkshopModal');
      if (ov) {
        ov.addEventListener('keydown', onKey);
        ov.addEventListener('mousedown', function (e) { if (e.target === ov) close(); });
      }
      refreshList();
    }

    return {
      bind: bind,
      open: open,
      close: close,
      onResult: onResult,
      refresh: refreshList,
      /* Publish to the Workshop or Publish update for one of Your mods ({key, salt, name}). */
      publish: function (mod, opener) { st.publishMod = mod; open('publish', opener); },
      /* Get <name> from the Workshop: a missing mod of the open map, by its id. */
      subscribe: function (id, name) { return send('subscribe', [id, name]); },
      ownedRelease: ownedRelease,
      publishedLines: function () { return st.list.published.map(publishedText); },
      subscribed: function (id) { return !!subById(str(id).toLowerCase()); },
      republishText: REPUBLISH_TEXT,
      state: function () { return {open: st.open, page: st.page, list: st.list, known: st.known, busy: st.busy,
                                   browse: st.browse, link: st.link, impact: st.impact, confirm: st.confirm,
                                   status: st.status, tone: st.tone, pending: pending ? pending.verb : '',
                                   queued: queue.length}; }
    };
  }

  return {create: create, request: request, normList: normList, normBrowse: normBrowse, normImpact: normImpact,
          publishedText: publishedText, releaseText: releaseText, isWorkshopAction: isWorkshopAction, verbOf: verbOf,
          REPUBLISH_TEXT: REPUBLISH_TEXT};
})();
if (typeof module !== 'undefined' && module.exports) module.exports = modsWorkshop;
