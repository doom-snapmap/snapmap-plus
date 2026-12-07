/* mods_workshop.js -- the Mods tab's Workshop window: the mods this computer subscribes to (one hairline row each,
   with a per-row More menu), browsing with cover thumbnails and a mod detail screenshot gallery, Link this PC,
   Publish to the Workshop / Publish update with optional screenshots (up to 8), breaking release impact, and
   published maps behind a release. Backend: backend/modworkshop.c sh_ws_ui through the Mods slot's three actions
   (workshop, workshopRead, workshopMap). All text goes through textContent. Browser global plus CommonJS test
   export, pure ASCII. */
var modsWorkshop = (function () {
  var PAGES = {subscribed: 'Subscribed', browse: 'Browse', account: 'This PC'};
  var PAGE_SUB = {subscribed: 'Mods you subscribe to update by themselves; you choose when a release changes your maps.',
                  browse: 'Find mods other players published and subscribe to them.',
                  account: 'Link this PC to your Workshop account.'};
  var MEDIA_ORIGIN = 'https://www.snapmapplus.com';
  var MAX_IMAGES = 8;
  /* A subscription's state as a pill ONLY for non-current, non-ready states: [tone, text, icon].
     Up-to-date is quiet; Update ready uses a subtle blue dot with tooltip. */
  var STATE_PILL = {affects: ['danger', 'Breaking update', ''],
                    downloading: ['accent', 'Downloading', ''], paused: ['', 'Paused', 'pause'],
                    newer: ['warn', 'Needs a newer Snapmap+', ''], unpublished: ['warn', 'Not on the Workshop', ''],
                    removed: ['warn', 'Removed', ''], shadowed: ['', 'Your copy is used', ''],
                    waiting: ['', 'Waiting', '']};
  /* The verbs each action carries (backend/modworkshop.h SH_WS_UI_*). */
  var READ_VERBS = ['list', 'browse', 'detail', 'linkStart', 'linkPoll', 'impact', 'unsubscribePreview', 'sync'];
  var CHANGE_VERBS = ['subscribe', 'unsubscribe', 'update', 'rollback', 'ask', 'copy', 'edit', 'publish'];
  var MAP_VERBS = ['keep'];
  var BUSY_TEXT = {subscribe: 'Subscribing...', unsubscribe: 'Unsubscribing...', update: 'Updating...',
                   rollback: 'Rolling back...', copy: 'Copying it into your mods...', edit: 'Copying it into your mods...',
                   publish: 'Publishing to the Workshop...', keep: 'Keeping the map on its release...',
                   browse: 'Reading the Workshop...', linkStart: 'Starting the link...',
                   sync: 'Checking for updates...'};
  var EMPTY_SUBSCRIBED = 'You are not subscribed to any Workshop mod. Find one under Browse.';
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
    if (b < 1024 * 1024 * 1024) return (b / (1024 * 1024)).toFixed(b < 10 * 1024 * 1024 ? 1 : 0) + ' MB';
    return (b / (1024 * 1024 * 1024)).toFixed(2) + ' GB';
  }
  function formatProgressBytes(bytes) {
    var b = num(bytes);
    if (b <= 0) return '0 B';
    if (b < 1024) return Math.round(b) + ' B';
    return formatSize(b);
  }
  function escapeNotes(s) {
    return str(s).replace(/\r\n?/g, '\n').replace(/\\/g, '\\\\').replace(/\n/g, '\\n').replace(/\t/g, '\\t');
  }
  function mediaUrl(u, origin) {
    var s = str(u).trim();
    if (!s) return '';
    if (/^(https?:\/\/|data:image\/)/i.test(s)) return s;
    if (s.charAt(0) === '/') return (str(origin).replace(/\/+$/, '') || MEDIA_ORIGIN) + s;
    return '';
  }

  /* A Mods slot request for a Workshop verb: {cmd:'modsAction', action, arg:"<verb>\t<field>..."}; null for a verb
     the backend does not know. Release notes (publish field index 2) escape \, \n, and \t; other fields strip raw
     tabs and newlines to spaces so paths keep their backslashes intact. */
  function request(verb, fields) {
    var action = READ_VERBS.indexOf(verb) >= 0 ? 'workshopRead' : CHANGE_VERBS.indexOf(verb) >= 0 ? 'workshop'
               : MAP_VERBS.indexOf(verb) >= 0 ? 'workshopMap' : '';
    if (!action) return null;
    var parts = [verb].concat(arr(fields).map(function (f, i) {
      if (verb === 'publish' && i === 2) return escapeNotes(f);
      return str(f).replace(/[\t\r\n]+/g, ' ');
    }));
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
                      subscribers: num(m.subscribers), cover: str(m.cover), mediaCount: num(m.media_count)};
            }).filter(function (m) { return /^[a-z][a-z0-9]{7}$/.test(m.id); }),
            cursor: str(b.cursor)};
  }
  function normDetail(d, origin) {
    var x = obj(d && d.detail) || obj(d) || {};
    var ao = obj(x.author);
    var author = ao ? (str(ao.display) || str(ao.handle)) : str(x.author);
    var media = arr(x.media).map(function (m, i) {
      m = obj(m) || {};
      return {key: str(m.key), url: str(m.url), position: typeof m.position === 'number' ? m.position : i};
    }).filter(function (m) { return !!mediaUrl(m.url, origin); });
    media.sort(function (a, b) { return a.position - b.position; });
    return {id: str(x.id), name: str(x.name) || str(x.id), summary: str(x.summary), author: author,
            release: num(x.head_seq || x.release), subscribers: num(x.subscribers), cover: str(x.cover), media: media};
  }
  function normImpact(d) {
    d = obj(d) || {};
    return {id: str(d.id), name: str(d.name), release: num(d.release), staged: num(d.staged),
            maps: arr(d.maps).map(function (m) {
              m = obj(m) || {};
              return {map: str(m.map) || 'A map without a name', removed: m.removed === true, objects: arr(m.objects).map(str)};
            })};
  }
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
              status: '', tone: '', errVerb: '', focusKey: '', busyFocus: '', bodyEl: null, renderedPage: '', queryDraft: null,
              pubLabel: '', pubNotes: '', pubImages: [], pubProgress: null, publishTargetKey: '', pubProgEls: null,
              openMenuId: '', storeOrigin: '',
              listFailed: false, listErr: '', browseFailed: false, browseErr: '', impactFailed: false, impactErr: '',
              detailId: '', detailSeed: null, detail: null, detailFailed: false, detailIdx: 0};
    var pollTimer = null;
    var dlTimer = null;
    var syncTimer = null;
    var syncTicks = 0;
    var syncWatchId = '';
    var fkCtx = '';
    var pending = null, queue = [];

    function el(tag, cls, text) {
      var n = doc.createElement(tag);
      if (cls) n.className = cls;
      if (text !== undefined && text !== null) n.textContent = str(text);
      return n;
    }
    function clear(n) { while (n && n.firstChild) n.removeChild(n.firstChild); }
    function icon(name) {
      var ns = 'http://www.w3.org/2000/svg';
      var svg = doc.createElementNS ? doc.createElementNS(ns, 'svg') : doc.createElement('svg');
      var use = doc.createElementNS ? doc.createElementNS(ns, 'use') : doc.createElement('use');
      svg.setAttribute('class', 'ui-icon');
      svg.setAttribute('aria-hidden', 'true');
      svg.setAttribute('focusable', 'false');
      use.setAttribute('href', '#icon-' + name);
      svg.appendChild(use);
      return svg;
    }
    function button(text, cls, fn, label, iconName) {
      var b = el('button', 'btn' + (cls ? ' ' + cls : ''), text);
      b.type = 'button';
      if (label) { b.title = label; b.setAttribute('aria-label', label); }
      if (iconName) b.appendChild(icon(iconName));
      b.disabled = !!st.busy;
      b.setAttribute('data-fk', fkCtx + '|' + text);
      b.addEventListener('click', fn);
      return b;
    }
    function iconButton(iconName, cls, fn, label, fkKey) {
      var b = el('button', 'btn icon icon-button' + (cls ? ' ' + cls : ''));
      b.type = 'button';
      if (label) { b.title = label; b.setAttribute('aria-label', label); }
      b.disabled = !!st.busy;
      b.setAttribute('data-fk', fkCtx + '|' + (fkKey || iconName));
      b.appendChild(icon(iconName));
      b.addEventListener('click', fn);
      return b;
    }
    function subscribedBadge() {
      var b = el('button', 'btn st-btn mods-ws-subbed');
      b.type = 'button';
      b.disabled = true;
      b.title = 'Subscribed';
      b.setAttribute('aria-label', 'Subscribed');
      b.appendChild(icon('check'));
      b.appendChild(el('span', '', 'Subscribed'));
      return b;
    }
    function emptyState(iconName, heading, copyText, actionBtn) {
      var wrap = el('div', 'mods-ws-empty');
      var es = el('div', 'empty-state');
      if (iconName) {
        var ic = el('span', 'empty-state-icon');
        ic.appendChild(icon(iconName));
        es.appendChild(ic);
      }
      if (heading) es.appendChild(el('strong', '', heading));
      if (copyText) es.appendChild(el('p', '', copyText));
      if (actionBtn) {
        actionBtn.className += ' mods-ws-empty-btn';
        es.appendChild(actionBtn);
      }
      wrap.appendChild(es);
      return wrap;
    }
    function pill(text, tone, iconName) {
      var p = el('span', 'st-pill' + (tone ? ' ' + tone : ''));
      if (iconName) p.appendChild(icon(iconName));
      p.appendChild(el('span', '', text));
      return p;
    }
    function banner(tone, iconName, text) {
      var b = el('div', 'st-banner ' + tone);
      b.appendChild(icon(iconName));
      b.appendChild(el('div', 'st-banner-text', text));
      return b;
    }
    function post(r) { pending = r; env.post(r.m); }
    function send(verb, fields, quietly) {
      var m = request(verb, fields);
      if (!m) return false;
      if (!quietly) {
        if (st.busy) {
          if (st.open) { st.status = 'Another Workshop request is still running.'; st.tone = 'err'; st.errVerb = verb; render(); }
          else env.toast('Another Workshop request is still running.', 'warn');
          return false;
        }
        st.busy = verb;
        st.status = BUSY_TEXT[verb] || '';
        st.tone = '';
        st.errVerb = '';
        st.openMenuId = '';
        render();
        if (env.changed) env.changed();
      }
      var r = {verb: verb, quiet: !!quietly, m: m};
      if (pending) {
        if (quietly && (pending.m.arg === m.arg || queue.some(function (q) { return q.m.arg === m.arg; }))) return true;
        queue.push(r);
      } else post(r);
      return true;
    }
    function refreshList() {
      st.listFailed = false;
      st.listErr = '';
      return send('list', [], true);
    }

    /* ---- per-row More (...) popup menu helpers */
    function closeRowMenus(returnFocus) {
      if (!st.openMenuId) return false;
      var id = st.openMenuId;
      st.openMenuId = '';
      var host = byId('modsWorkshopHost');
      if (host && host.querySelectorAll) {
        Array.prototype.forEach.call(host.querySelectorAll('.mods-ws-more-menu'), function (m) { m.hidden = true; });
        Array.prototype.forEach.call(host.querySelectorAll('.mods-ws-more-btn'), function (b) {
          b.setAttribute('aria-expanded', 'false');
        });
        if (returnFocus) {
          var trigger = findKey(host, 'more:' + id);
          if (trigger && trigger.focus) trigger.focus();
        }
      }
      return true;
    }
    function toggleRowMenu(id, btn, menu, focusFirst) {
      var opening = st.openMenuId !== id;
      closeRowMenus(false);
      if (!opening) return;
      st.openMenuId = id;
      menu.hidden = false;
      if (menu.classList) menu.classList.remove('mods-ws-more-up');
      if (st.bodyEl && btn.getBoundingClientRect && menu.getBoundingClientRect && st.bodyEl.getBoundingClientRect) {
        var br = btn.getBoundingClientRect(), mr = menu.getBoundingClientRect(), sr = st.bodyEl.getBoundingClientRect();
        if (mr.height > 0 && br.bottom + mr.height + 6 > sr.bottom && br.top - mr.height - 6 >= sr.top) {
          if (menu.classList) menu.classList.add('mods-ws-more-up');
        }
      }
      btn.setAttribute('aria-expanded', 'true');
      if (focusFirst && menu.querySelector) {
        var first = menu.querySelector('button:not(:disabled)');
        if (first && first.focus) first.focus();
      }
    }

    /* ---- the window */
    function overlay(on) {
      var ov = byId('modsWorkshopModal');
      if (!ov) return;
      ov.style.display = on ? 'flex' : 'none';
      ov.setAttribute('aria-hidden', on ? 'false' : 'true');
    }
    function open(page, opener) {
      st.open = true;
      if (st.busy) {
        st.status = BUSY_TEXT[st.busy] || '';
        st.tone = '';
      } else {
        st.status = '';
        st.tone = '';
        st.errVerb = '';
      }
      st.openMenuId = '';
      if (page && (PAGES[page] || page === 'impact' || page === 'unsubscribe' || page === 'publish' || page === 'detail')) st.page = page;
      else if (st.busy === 'publish' && st.publishMod) st.page = 'publish';
      if (opener !== undefined) st.opener = opener;
      st.focusKey = '';
      st.busyFocus = '';
      st.renderedPage = '';
      overlay(true);
      render();
      refreshList();
      if (st.page === 'browse' && !st.browse) { st.browseFailed = false; st.browseErr = ''; send('browse', [st.query], true); }
      if (st.closeBtn && st.closeBtn.focus) st.closeBtn.focus();
    }
    function close() {
      if (!st.open) return;
      st.open = false;
      st.openMenuId = '';
      stopPoll();
      stopDlPoll();
      stopSyncPoll();
      st.link = null;
      if (st.busy !== 'publish') {
        st.publishMod = null;
        st.pubImages = [];
        st.pubProgress = null;
      }
      st.pubProgEls = null;
      overlay(false);
      clear(byId('modsWorkshopHost'));
      st.bodyEl = null;
      if (st.opener && st.opener.focus) st.opener.focus();
      st.opener = null;
    }
    function go(page, focusKey) {
      st.openMenuId = '';
      st.page = page;
      if (focusKey) st.focusKey = focusKey;
      if (page === 'browse' && !st.browse) { st.browseFailed = false; st.browseErr = ''; send('browse', [st.query], true); }
      render();
    }
    function pageHeading() {
      var s, name;
      if (st.page === 'impact') {
        s = subById(st.impactId);
        return {title: IMPACT_HEAD, sub: (s ? s.name : 'This mod') + ': the maps and objects its new release changes.'};
      }
      if (st.page === 'unsubscribe') {
        name = st.confirm ? st.confirm.name : '';
        return {title: name ? 'Unsubscribe from ' + name : 'Unsubscribe',
                sub: st.confirm && st.confirm.maps.length ? 'Some of your maps place objects of this mod.'
                                                          : 'You can subscribe again at any time.'};
      }
      if (st.page === 'publish') {
        var m = st.publishMod, release = m ? ownedRelease(m.salt) : 0;
        return {title: release ? 'Publish update' : 'Publish to the Workshop',
                sub: !m ? '' : release ? m.name + ' is on the Workshop at release ' + release + '.'
                                       : m.name + ' is not on the Workshop yet.'};
      }
      if (st.page === 'detail') {
        var det = st.detail || st.detailSeed;
        return {title: det && det.name ? det.name : 'Workshop mod', sub: ''};
      }
      if (st.page === 'account' && st.list.linked) {
        return {title: 'Workshop', sub: 'This PC is linked to your Workshop account.'};
      }
      return {title: 'Workshop', sub: PAGE_SUB[st.page] || ''};
    }
    function head(host, title, sub) {
      var h = el('div', 'st-modal-head');
      var heading = el('div', 'st-modal-heading');
      var row = el('div', 'st-modal-titlerow');
      var t = el('div', 'st-modal-title', title);
      t.id = 'modsWorkshopTitle';
      t.title = title;
      row.appendChild(t);
      heading.appendChild(row);
      if (sub) heading.appendChild(el('div', 'st-modal-sub', sub));
      h.appendChild(heading);
      var x = el('button', 'btn icon icon-button mods-ws-close');
      x.type = 'button';
      x.title = 'Close (Esc)';
      x.setAttribute('aria-label', 'Close Workshop');
      x.setAttribute('data-fk', 'close');
      x.appendChild(icon('x'));
      x.addEventListener('click', close);
      h.appendChild(x);
      st.closeBtn = x;
      host.appendChild(h);
    }
    function tabs(host) {
      var wrap = el('div', 'mods-ws-tabrow');
      var bar = el('div', 'st-tabs st-modal-tabs');
      bar.setAttribute('role', 'tablist');
      bar.setAttribute('aria-label', 'Workshop pages');
      Object.keys(PAGES).forEach(function (p) {
        var on = st.page === p;
        var b = el('button', 'tab' + (on ? ' active' : ''), PAGES[p]);
        b.type = 'button';
        b.id = 'modsWorkshopTab-' + p;
        b.setAttribute('role', 'tab');
        b.setAttribute('aria-selected', on ? 'true' : 'false');
        b.setAttribute('aria-controls', 'modsWorkshopPanel');
        b.setAttribute('tabindex', on ? '0' : '-1');
        b.setAttribute('data-page', p);
        b.setAttribute('data-fk', 'tab:' + p);
        if (p === 'subscribed' && st.known) b.appendChild(el('span', 'mods-ws-tab-count', String(st.list.subs.length)));
        if (p === 'account' && st.known && st.list.linked) {
          var dot = el('span', 'mods-ws-tab-dot');
          dot.setAttribute('aria-hidden', 'true');
          dot.title = 'This PC is linked';
          b.appendChild(dot);
        }
        b.addEventListener('click', function () { go(p); });
        bar.appendChild(b);
      });
      wrap.appendChild(bar);
      if (st.page === 'subscribed') {
        fkCtx = 'tabs';
        var syncBtn = iconButton('refresh-cw', 'mods-ws-sync-btn' + (st.busy === 'sync' ? ' spinning' : ''), function () {
          send('sync', []);
        }, 'Check for updates', 'sync');
        fkCtx = '';
        wrap.appendChild(syncBtn);
      }
      host.appendChild(wrap);
    }
    function statusLine(foot) {
      var tone = st.busy ? 'busy' : st.tone;
      var s = el('div', 'st-modal-status' + (tone ? ' ' + tone : ''), st.status);
      s.setAttribute('role', 'status');
      s.id = 'modsWorkshopStatus';
      foot.appendChild(s);
    }
    function findKey(host, key) {
      var nodes = host.querySelectorAll ? host.querySelectorAll('[data-fk]') : [];
      for (var i = 0; i < nodes.length; i++) if (nodes[i].getAttribute('data-fk') === key) return nodes[i];
      return null;
    }
    function render() {
      var host = byId('modsWorkshopHost');
      if (!host || !st.open) return;
      var a = doc.activeElement;
      var inside = !!(a && host.contains && host.contains(a));
      var key = inside && a.getAttribute ? str(a.getAttribute('data-fk')) : '';
      var caret = inside && key && a.selectionStart !== undefined ? [a.selectionStart, a.selectionEnd] : null;
      if (st.busy && key) st.busyFocus = key;
      var want = st.focusKey || key || st.busyFocus;
      var hadFocus = inside || !!st.busyFocus || !!st.focusKey;
      st.focusKey = '';
      var scroll = st.bodyEl && st.renderedPage === st.page ? st.bodyEl.scrollTop : 0;
      st.pubProgEls = null;
      clear(host);
      var h = pageHeading();
      head(host, h.title, h.sub);
      var tabPage = !!PAGES[st.page];
      if (tabPage) tabs(host);
      var body = el('div', 'st-modal-body mods-ws-body');
      body.id = 'modsWorkshopPanel';
      if (tabPage) {
        body.setAttribute('role', 'tabpanel');
        body.setAttribute('aria-labelledby', 'modsWorkshopTab-' + st.page);
      }
      host.appendChild(body);
      var acts = el('div', 'st-modal-foot-actions');
      fkCtx = '';
      if (st.page === 'subscribed') renderSubscribed(body);
      else if (st.page === 'browse') renderBrowse(body);
      else if (st.page === 'account') renderAccount(body);
      else if (st.page === 'impact') renderImpact(body, acts);
      else if (st.page === 'unsubscribe') renderUnsubscribe(body, acts);
      else if (st.page === 'publish') renderPublish(body, acts);
      else if (st.page === 'detail') renderDetail(body, acts);
      fkCtx = '';
      var foot = el('div', 'st-modal-foot mods-ws-foot' + (!st.status && !st.busy && !acts.firstChild ? ' quiet' : ''));
      statusLine(foot);
      if (acts.firstChild) foot.appendChild(acts);
      host.appendChild(foot);
      st.bodyEl = body;
      st.renderedPage = st.page;
      if (scroll) body.scrollTop = scroll;
      var target = want ? findKey(host, want) : null;
      var waiting = false;
      if (target && target.disabled) { target = null; waiting = true; }
      if (!target && !waiting && hadFocus) target = findKey(host, tabPage ? 'tab:' + st.page : 'close');
      if (!st.busy) st.busyFocus = '';
      if (target && target.focus) {
        target.focus();
        if (caret && target.setSelectionRange && target.getAttribute('data-fk') === key) {
          try { target.setSelectionRange(caret[0], caret[1]); } catch (e) { /* not a text control */ }
        }
      }
    }

    /* ---- Subscribed: single hairline-divided list with per-row More (...) popup menu */
    function menuItem(text, cls, fn, role, checked) {
      var b = el('button', cls || '', text);
      b.type = 'button';
      b.setAttribute('role', role || 'menuitem');
      if (role === 'menuitemcheckbox') b.setAttribute('aria-checked', checked ? 'true' : 'false');
      b.disabled = !!st.busy;
      b.addEventListener('click', function () {
        closeRowMenus(false);
        fn();
      });
      return b;
    }
    function subRow(s) {
      fkCtx = 'sub:' + s.id;
      var row = el('div', 'mods-ws-row');
      row.setAttribute('role', 'listitem');
      row.setAttribute('data-id', s.id);
      row.setAttribute('data-state', s.state);

      var main = el('div', 'mods-ws-sub-main');
      var top = el('div', 'mods-ws-head');
      var name = el('span', 'mods-ws-name', s.name);
      if (s.state === 'ready') {
        var utip = s.staged ? 'Update ready (v' + s.staged + ')' : 'Update ready';
        name.title = s.name + ' -- ' + utip;
        top.appendChild(name);
        var udot = el('span', 'mods-ws-update-dot');
        udot.setAttribute('role', 'img');
        udot.title = utip;
        udot.setAttribute('aria-label', utip);
        top.appendChild(udot);
      } else {
        name.title = s.name;
        top.appendChild(name);
        var sp = STATE_PILL[s.state];
        if (sp) top.appendChild(pill(sp[1], sp[0], sp[2]));
      }
      main.appendChild(top);

      var meta = el('div', 'st-dot-meta mods-ws-meta-line');
      if (s.release) meta.appendChild(el('span', '', 'Release ' + s.release));
      var sz = formatSize(s.size);
      if (sz) meta.appendChild(el('span', '', sz));
      if (s.owned) meta.appendChild(el('span', 'mods-ws-yours', 'Yours'));
      if (s.ask) meta.appendChild(el('span', 'mods-ws-manual', 'Manual updates'));
      if (meta.firstChild) main.appendChild(meta);

      if (s.state !== 'current' && s.sentence) {
        main.appendChild(el('div', 'mods-ws-sentence', s.sentence));
      }
      row.appendChild(main);

      var side = el('div', 'mods-ws-sub-side');
      if (s.breaking) {
        side.appendChild(iconButton('eye', 'mods-ws-act-btn mods-ws-review-btn', function () { showImpact(s); },
          s.staged ? 'Review changes (v' + s.staged + ')' : 'Review changes', 'review'));
      }
      if (s.canUpdate) {
        side.appendChild(iconButton('download', 'primary mods-ws-act-btn mods-ws-update-btn', function () { send('update', [s.id]); },
          s.staged ? 'Update to v' + s.staged : 'Update', 'update'));
      }

      var wrap = el('div', 'mods-ws-more-wrap');
      var moreBtn = el('button', 'btn icon icon-button mods-ws-more-btn');
      moreBtn.type = 'button';
      moreBtn.title = 'More actions for ' + s.name;
      moreBtn.setAttribute('aria-label', 'More actions for ' + s.name);
      moreBtn.setAttribute('aria-haspopup', 'menu');
      moreBtn.setAttribute('aria-expanded', st.openMenuId === s.id ? 'true' : 'false');
      moreBtn.setAttribute('data-fk', 'more:' + s.id);
      moreBtn.disabled = !!st.busy;
      moreBtn.appendChild(icon('ellipsis'));

      var menu = el('div', 'menu-popup mods-ws-more-menu');
      menu.setAttribute('role', 'menu');
      menu.setAttribute('aria-label', 'Actions for ' + s.name);
      menu.hidden = st.openMenuId !== s.id;
      menu.appendChild(menuItem('Ask before updating', '', function () {
        send('ask', [s.id, s.ask ? '0' : '1']);
      }, 'menuitemcheckbox', s.ask));
      if (s.canRollBack) {
        menu.appendChild(menuItem('Roll back', '', function () { send('rollback', [s.id]); }));
      }
      if (s.owned) {
        menu.appendChild(menuItem('Edit this mod here', '', function () { send('edit', [s.id]); }));
      }
      menu.appendChild(menuItem('Make my own copy', '', function () { send('copy', [s.id]); }));
      var sep = el('div', 'menu-sep');
      sep.setAttribute('role', 'separator');
      menu.appendChild(sep);
      menu.appendChild(menuItem('Unsubscribe...', 'danger', function () { send('unsubscribePreview', [s.id]); }));

      moreBtn.addEventListener('click', function (e) {
        if (e && e.stopPropagation) e.stopPropagation();
        toggleRowMenu(s.id, moreBtn, menu, false);
      });
      moreBtn.addEventListener('keydown', function (e) {
        if (e.key === 'ArrowDown' || e.key === 'Enter' || e.key === ' ') {
          if (e.preventDefault) e.preventDefault();
          toggleRowMenu(s.id, moreBtn, menu, true);
        }
      });
      menu.addEventListener('keydown', function (e) {
        var items = menu.querySelectorAll ? Array.prototype.filter.call(menu.querySelectorAll('button'), function (n) { return !n.disabled; }) : [];
        if (e.key === 'Escape') {
          if (e.preventDefault) e.preventDefault();
          if (e.stopPropagation) e.stopPropagation();
          closeRowMenus(true);
          return;
        }
        if (e.key === 'Tab') { closeRowMenus(false); return; }
        if (!items.length) return;
        var at = items.indexOf(doc.activeElement);
        if (e.key === 'ArrowDown') { if (e.preventDefault) e.preventDefault(); items[(at + 1) % items.length].focus(); }
        else if (e.key === 'ArrowUp') { if (e.preventDefault) e.preventDefault(); items[(at - 1 + items.length) % items.length].focus(); }
        else if (e.key === 'Home') { if (e.preventDefault) e.preventDefault(); items[0].focus(); }
        else if (e.key === 'End') { if (e.preventDefault) e.preventDefault(); items[items.length - 1].focus(); }
      });

      wrap.appendChild(moreBtn);
      wrap.appendChild(menu);
      side.appendChild(wrap);
      row.appendChild(side);
      fkCtx = '';
      return row;
    }
    function renderSubscribed(body) {
      st.list.notices.forEach(function (n) {
        var b = banner('info', 'circle-info', n);
        b.className += ' mods-ws-notice';
        body.appendChild(b);
      });
      if (!st.known) {
        if (st.listFailed) {
          fkCtx = 'subsErr';
          var retrySubs = button('Retry', 'st-btn', function () { render(); refreshList(); }, 'Try reading your subscriptions again');
          fkCtx = '';
          body.appendChild(emptyState('triangle-alert', 'Could not load subscriptions',
            st.listErr || 'Could not read your subscriptions.', retrySubs));
        } else {
          body.appendChild(emptyState('', '', 'Reading your subscriptions...'));
        }
        return;
      }
      if (!st.list.subs.length) {
        fkCtx = 'subsEmpty';
        var goBrowse = button('Browse the Workshop', 'st-btn primary', function () { go('browse', 'tab:browse'); });
        fkCtx = '';
        body.appendChild(emptyState('package', 'No subscriptions yet', EMPTY_SUBSCRIBED, goBrowse));
      }
      if (st.list.subs.length) {
        var card = el('div', 'st-card st-plain mods-ws-subs-card');
        var list = el('div', 'mods-ws-subs');
        list.setAttribute('role', 'list');
        st.list.subs.forEach(function (s) { list.appendChild(subRow(s)); });
        card.appendChild(list);
        body.appendChild(card);
      }
      if (st.list.published.length) {
        var pcard = el('div', 'st-card st-plain mods-ws-published-card');
        var ph = el('div', 'st-card-head');
        ph.appendChild(el('span', 'st-card-title', 'Your published maps'));
        pcard.appendChild(ph);
        var pb = el('div', 'st-card-body');
        pb.appendChild(el('div', 'st-note', 'These maps use an older release of a mod than the one you have now.'));
        pcard.appendChild(pb);
        st.list.published.forEach(function (p) {
          fkCtx = 'pub:' + p.map + ':' + p.mod;
          var row = el('div', 'st-row mods-ws-published');
          row.appendChild(el('div', 'st-row-copy', publishedText(p)));
          var ctl = el('div', 'st-row-control');
          ctl.appendChild(iconButton('upload', 'mods-ws-act-btn mods-ws-republish-btn', function () {
            st.status = REPUBLISH_TEXT;
            st.tone = 'ok';
            st.errVerb = '';
            render();
          }, 'Republish: how to have ' + p.map + ' use release ' + p.latest, 'republish'));
          row.appendChild(ctl);
          pcard.appendChild(row);
        });
        fkCtx = '';
        body.appendChild(pcard);
      }
    }

    /* ---- Browse: single hairline-divided list with 112x63 cover thumbnails and detail view */
    function showDetail(m) {
      st.detailId = m.id;
      st.detailSeed = m;
      st.detail = null;
      st.detailFailed = false;
      st.detailIdx = 0;
      st.page = 'detail';
      render();
      send('detail', [m.id], true);
    }
    function renderBrowse(body) {
      var bar = el('div', 'st-toolbar mods-ws-searchbar');
      var form = el('div', 'search-field mods-ws-search');
      form.appendChild(icon('search'));
      var input = el('input');
      input.type = 'text';
      input.id = 'modsWorkshopQuery';
      input.placeholder = 'Search the Workshop...';
      input.setAttribute('aria-label', 'Search the Workshop');
      input.setAttribute('data-fk', 'query');
      input.value = st.queryDraft !== null ? st.queryDraft : st.query;
      function search() {
        if (st.busy) {
          st.status = 'Another Workshop request is still running.';
          st.tone = 'err';
          st.errVerb = 'browse';
          render();
          return;
        }
        st.query = str(input.value).trim(); st.queryDraft = null; st.browse = null; st.browseFailed = false; st.browseErr = '';
        send('browse', [st.query]);
      }
      input.addEventListener('input', function () { st.queryDraft = str(input.value); });
      input.addEventListener('keydown', function (e) { if (e.key === 'Enter') search(); });
      form.appendChild(input);
      bar.appendChild(form);
      fkCtx = 'browse';
      bar.appendChild(button('Search', 'st-btn', search, 'Search the Workshop'));
      fkCtx = '';
      body.appendChild(bar);
      if (!st.browse) {
        if (st.browseFailed) {
          fkCtx = 'browseErr';
          var retryBrowse = button('Retry', 'st-btn', function () {
            st.browseFailed = false; st.browseErr = ''; render(); send('browse', [st.query], true);
          }, 'Try reading the Workshop again');
          fkCtx = '';
          body.appendChild(emptyState('triangle-alert', 'Could not reach the Workshop',
            st.browseErr || 'Could not read the Workshop.', retryBrowse));
        } else {
          body.appendChild(emptyState('', '', 'Reading the Workshop...'));
        }
        return;
      }
      if (!st.browse.mods.length) {
        body.appendChild(emptyState(st.query ? 'search' : 'package',
          st.query ? 'No matching mods' : 'No Workshop mods yet',
          st.query ? 'No Workshop mod matches the search.' : 'The Workshop has no mods yet.'));
        return;
      }
      var subscribed = {};
      st.list.subs.forEach(function (s) { subscribed[s.id] = true; });
      var card = el('div', 'st-card st-plain');
      var list = el('div', 'mods-ws-results');
      list.setAttribute('role', 'list');
      st.browse.mods.forEach(function (m) {
        fkCtx = 'res:' + m.id;
        var row = el('div', 'mods-ws-mod');
        row.setAttribute('role', 'listitem');
        row.setAttribute('data-id', m.id);

        var thumb = el('button', 'mods-ws-thumb-btn');
        thumb.type = 'button';
        thumb.title = 'View details for ' + m.name;
        thumb.setAttribute('aria-label', 'View details for ' + m.name);
        thumb.setAttribute('data-fk', fkCtx + '|thumb');
        var cov = mediaUrl(m.cover, st.storeOrigin);
        if (cov) {
          var img = el('img', 'mods-ws-thumb-img');
          img.src = cov;
          img.alt = '';
          thumb.appendChild(img);
        } else {
          var ph = el('span', 'mods-ws-thumb-empty');
          ph.appendChild(icon('package'));
          thumb.appendChild(ph);
        }
        thumb.addEventListener('click', function () { showDetail(m); });
        row.appendChild(thumb);

        var main = el('div', 'mods-ws-res-main');
        var name = el('button', 'mods-ws-res-name', m.name);
        name.type = 'button';
        name.title = m.name;
        name.setAttribute('data-fk', fkCtx + '|name');
        name.addEventListener('click', function () { showDetail(m); });
        main.appendChild(name);
        if (m.summary) main.appendChild(el('div', 'mods-ws-res-summary', m.summary));
        var meta = el('div', 'st-dot-meta mods-ws-res-meta');
        meta.appendChild(el('span', '', 'Release ' + m.release));
        meta.appendChild(el('span', '', plural(m.subscribers, 'subscriber')));
        main.appendChild(meta);
        row.appendChild(main);

        var side = el('div', 'mods-ws-res-side');
        if (subscribed[m.id]) side.appendChild(subscribedBadge());
        else side.appendChild(button('Subscribe', 'st-btn primary mods-ws-sub-btn', function () { send('subscribe', [m.id, m.name]); },
          'Subscribe to ' + m.name + '; it downloads in the background', 'plus'));
        row.appendChild(side);
        list.appendChild(row);
      });
      fkCtx = '';
      card.appendChild(list);
      body.appendChild(card);
      if (st.browse.cursor) {
        var more = el('div', 'mods-ws-more');
        more.appendChild(button('Load more', 'st-btn', function () {
          send('browse', [st.query, st.browse.cursor]);
        }, 'The next page of the Workshop'));
        body.appendChild(more);
      }
    }

    /* ---- Workshop Mod Detail sub-page: screenshot gallery + filmstrip + summary + Subscribe */
    function detailImages() {
      var list = [];
      if (st.detail && st.detail.media && st.detail.media.length) {
        st.detail.media.forEach(function (m) { var u = mediaUrl(m.url, st.storeOrigin); if (u) list.push(u); });
      }
      if (!list.length && st.detail && mediaUrl(st.detail.cover, st.storeOrigin)) list.push(mediaUrl(st.detail.cover, st.storeOrigin));
      if (!list.length && st.detailSeed && mediaUrl(st.detailSeed.cover, st.storeOrigin)) list.push(mediaUrl(st.detailSeed.cover, st.storeOrigin));
      return list;
    }
    function renderDetail(body, acts) {
      var d = st.detail || st.detailSeed || {id: st.detailId, name: '', summary: '', release: 0, subscribers: 0};
      var row = el('div', 'st-subhead');
      fkCtx = 'detailhead';
      row.appendChild(button('Back', 'st-btn small ghost', function () { go('browse'); }, 'Back to Browse', 'arrow-left'));
      fkCtx = '';
      body.appendChild(row);

      var wrap = el('div', 'mods-ws-detail');
      var imgs = detailImages();
      if (imgs.length) {
        if (st.detailIdx >= imgs.length) st.detailIdx = 0;
        if (st.detailIdx < 0) st.detailIdx = imgs.length - 1;
        var stage = el('div', 'mods-ws-stage');
        var simg = el('img', 'mods-ws-stage-img');
        simg.src = imgs[st.detailIdx];
        simg.alt = (d.name || 'Mod') + ' screenshot ' + (st.detailIdx + 1) + ' of ' + imgs.length;
        stage.appendChild(simg);
        if (imgs.length > 1) {
          var prev = el('button', 'btn icon icon-button mods-ws-stage-nav mods-ws-stage-prev');
          prev.type = 'button';
          prev.title = 'Previous screenshot';
          prev.setAttribute('aria-label', 'Previous screenshot');
          prev.setAttribute('data-fk', 'detail:prev');
          prev.appendChild(icon('chevron-left'));
          prev.addEventListener('click', function () {
            st.detailIdx = (st.detailIdx - 1 + imgs.length) % imgs.length;
            render();
          });
          stage.appendChild(prev);

          var next = el('button', 'btn icon icon-button mods-ws-stage-nav mods-ws-stage-next');
          next.type = 'button';
          next.title = 'Next screenshot';
          next.setAttribute('aria-label', 'Next screenshot');
          next.setAttribute('data-fk', 'detail:next');
          next.appendChild(icon('chevron-right'));
          next.addEventListener('click', function () {
            st.detailIdx = (st.detailIdx + 1) % imgs.length;
            render();
          });
          stage.appendChild(next);
          stage.appendChild(el('span', 'mods-ws-stage-count', (st.detailIdx + 1) + ' / ' + imgs.length));
        }
        wrap.appendChild(stage);

        if (imgs.length > 1) {
          var strip = el('div', 'mods-ws-filmstrip');
          strip.setAttribute('role', 'list');
          imgs.forEach(function (u, idx) {
            var item = el('button', 'mods-ws-film-item' + (idx === st.detailIdx ? ' active' : ''));
            item.type = 'button';
            item.setAttribute('aria-label', 'Screenshot ' + (idx + 1));
            item.setAttribute('data-fk', 'detail:thumb:' + idx);
            var ti = el('img');
            ti.src = u;
            ti.alt = '';
            item.appendChild(ti);
            item.addEventListener('click', function () { st.detailIdx = idx; render(); });
            strip.appendChild(item);
          });
          wrap.appendChild(strip);
        }
      }

      var meta = el('div', 'st-dot-meta');
      if (d.author) meta.appendChild(el('span', '', 'by ' + d.author));
      if (d.release) meta.appendChild(el('span', '', 'Release ' + d.release));
      meta.appendChild(el('span', '', plural(d.subscribers, 'subscriber')));
      wrap.appendChild(meta);

      if (d.summary) wrap.appendChild(el('p', 'mods-ws-detail-summary', d.summary));
      else if (!st.detail && !st.detailFailed) wrap.appendChild(el('div', 'mods-ws-muted', 'Reading mod details...'));
      body.appendChild(wrap);

      fkCtx = 'detail';
      if (subById(d.id)) acts.appendChild(subscribedBadge());
      else if (d.id) acts.appendChild(button('Subscribe', 'st-btn primary mods-ws-sub-btn', function () {
        send('subscribe', [d.id, d.name]);
      }, 'Subscribe to ' + d.name + '; it downloads in the background', 'plus'));
      fkCtx = '';
    }

    /* ---- This PC: flat body flow + centered code box + single hairline publishing key row */
    function stopPoll() { if (pollTimer !== null && env.cancel) env.cancel(pollTimer); pollTimer = null; }
    function stopDlPoll() { if (dlTimer !== null && env.cancel) env.cancel(dlTimer); dlTimer = null; }
    function stopSyncPoll() { if (syncTimer !== null && env.cancel) env.cancel(syncTimer); syncTimer = null; syncTicks = 0; syncWatchId = ''; }
    function startSyncPoll(maxTicks, watchId) {
      stopSyncPoll();
      if (!st.open || !env.every) return;
      syncTicks = 0;
      syncWatchId = str(watchId);
      var limit = maxTicks || 4;
      syncTimer = env.every(function () {
        if (!st.open || ++syncTicks > limit) { stopSyncPoll(); return; }
        if (!pending) send('list', [], true);
      }, 1500);
    }
    function syncDlPoll() {
      var downloading = st.open && st.list.subs.some(function (s) { return s.state === 'downloading'; });
      var wasDownloading = dlTimer !== null;
      if (downloading) {
        stopSyncPoll();
        if (dlTimer === null && env.every) {
          dlTimer = env.every(function () {
            if (!st.open) { stopDlPoll(); return; }
            if (!pending) send('list', [], true);
          }, 2000);
        }
        return;
      }
      stopDlPoll();
      if (syncWatchId) {
        var watched = subById(syncWatchId);
        if (watched && watched.state !== 'waiting' && !(watched.state === 'ready' && !watched.release)) {
          stopSyncPoll();
        }
      } else if (wasDownloading && st.open &&
                 st.list.subs.some(function (s) { return s.state === 'ready' && !s.release && !s.ask; })) {
        startSyncPoll(3);
      }
    }
    function startPoll(seconds) {
      stopPoll();
      var deadline = Date.now() + 600000;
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
      var wrap = el('div', 'mods-ws-account');
      if (st.list.linked) {
        wrap.appendChild(banner('ok', 'circle-check', LINKED_TEXT));
      } else {
        wrap.appendChild(el('p', 'mods-ws-account-intro', LINK_TEXT));
        var perks = el('ul', 'mods-ws-perks');
        ['Publish and update your mods from this PC.',
         "Uses this PC's publishing key to prove the requests are yours."].forEach(function (t) { perks.appendChild(el('li', '', t)); });
        wrap.appendChild(perks);
        if (st.link && st.link.code) {
          wrap.appendChild(codePanel());
        } else {
          fkCtx = 'account';
          var row = el('div', 'st-toolbar');
          row.appendChild(button('Link this PC', 'st-btn primary', function () { send('linkStart', []); },
            'Open the Workshop in your browser to link this computer to your account'));
          wrap.appendChild(row);
          fkCtx = '';
        }
      }

      var key = el('div', 'mods-ws-key-foot');
      var kc = el('div', 'mods-ws-key-copy');
      kc.appendChild(el('div', 'mods-ws-key-title', 'Publishing key'));
      kc.appendChild(el('div', 'st-note', 'Back it up before reinstalling Windows or moving to another PC, or you cannot update what you published.'));
      key.appendChild(kc);
      fkCtx = 'accountKey';
      key.appendChild(button('Manage key...', 'st-btn', function () {
        if (env.openSettings) env.openSettings('publishing');
      }, 'Open Settings at Workshop & Publishing'));
      fkCtx = '';
      wrap.appendChild(key);
      body.appendChild(wrap);
    }
    function codePanel() {
      var p = el('div', 'mods-ws-code-panel');
      var url = st.link.url || 'https://www.snapmapplus.com/link';
      p.appendChild(el('div', 'mods-ws-code-head', st.link.opened
        ? 'Confirm this code on the Workshop page your browser opened'
        : 'Enter this code at ' + url));
      var code = el('div', 'mods-ws-code', st.link.code);
      code.id = 'modsWorkshopCode';
      p.appendChild(code);
      fkCtx = 'link';
      var ca = el('div', 'mods-ws-code-actions');
      if (env.copy) {
        ca.appendChild(button('Copy code', 'st-btn', function () {
          env.copy(st.link.code);
          env.toast('Copied the code.', 'ok');
        }, 'Copy the code to the clipboard'));
      }
      var again = el('button', 'st-link', 'Get a new code');
      again.type = 'button';
      again.disabled = !!st.busy;
      again.setAttribute('data-fk', 'link|again');
      again.addEventListener('click', function () { send('linkStart', []); });
      ca.appendChild(again);
      p.appendChild(ca);
      if (st.link.url) {
        var lr = el('div', 'mods-ws-link-row');
        lr.appendChild(el('span', 'st-mono mods-ws-link-url', st.link.url));
        if (env.copy) lr.appendChild(button('Copy link', 'st-btn small', function () {
          env.copy(st.link.url);
          env.toast('Copied the link.', 'ok');
        }, 'Copy the link page to the clipboard'));
        p.appendChild(lr);
      }
      fkCtx = '';
      p.appendChild(el('div', 'st-note', 'The code works for 10 minutes.'));
      return p;
    }

    /* ---- Impact & Unsubscribe: single hairline-divided card */
    function showImpact(s) {
      st.impactId = s.id; st.impact = null; st.impactFailed = false; st.impactErr = ''; st.page = 'impact';
      render();
      send('impact', [s.id], true);
    }
    function subhead(body, text) {
      var row = el('div', 'st-subhead');
      fkCtx = 'subhead';
      row.appendChild(button('Back', 'st-btn small ghost', function () { go('subscribed'); }, 'Back to your subscriptions', 'arrow-left'));
      fkCtx = '';
      if (text) row.appendChild(el('div', 'mods-ws-subtext', text));
      body.appendChild(row);
    }
    function mapListCard(maps) {
      var card = el('div', 'st-card st-plain');
      var list = el('div', 'mods-ws-impact-list');
      maps.forEach(function (m) {
        var row = el('div', 'mods-ws-impact-row mods-ws-impact');
        var top = el('div', 'mods-ws-map-head');
        top.appendChild(el('span', 'mods-ws-map-name', m.map));
        if (m.removed) top.appendChild(pill('Shows a stand-in', 'warn'));
        row.appendChild(top);
        if (m.objects.length) {
          var chips = el('div', 'mods-ws-chips');
          chips.setAttribute('role', 'list');
          m.objects.forEach(function (o) {
            var chip = el('span', 'mods-ws-chip', o);
            chip.setAttribute('role', 'listitem');
            chips.appendChild(chip);
          });
          row.appendChild(chips);
        }
        list.appendChild(row);
      });
      card.appendChild(list);
      return card;
    }
    function renderImpact(body, acts) {
      var s = subById(st.impactId);
      subhead(body, s ? s.sentence : '');
      fkCtx = 'impact';
      if (!st.impact) {
        if (st.impactFailed) {
          var retryImp = button('Retry', 'st-btn', function () {
            st.impactFailed = false; st.impactErr = ''; render(); send('impact', [st.impactId], true);
          }, 'Try reading your maps again');
          body.appendChild(emptyState('triangle-alert', 'Could not read your maps',
            st.impactErr || 'Could not read your maps.', retryImp));
        } else {
          body.appendChild(emptyState('', '', 'Reading your maps...'));
        }
        fkCtx = '';
        return;
      }
      var im = st.impact;
      if (im.maps.length) body.appendChild(mapListCard(im.maps));
      body.appendChild(el('div', 'st-note', IMPACT_LINE));
      acts.appendChild(button('Update', 'st-btn primary', function () { send('update', [st.impactId]); },
        'Move every map to release ' + im.staged));
      if (im.release) acts.appendChild(button('Keep the open map on release ' + im.release, 'st-btn', function () {
        send('keep', [st.impactId]);
      }, 'The map open in the editor keeps release ' + im.release + ' of this mod, whatever you update'));
      if (s && s.canRollBack) acts.appendChild(button('Roll back', 'st-btn', function () { send('rollback', [st.impactId]); },
        'Go back to release ' + s.previous + ' and pause automatic updates of this mod'));
      fkCtx = '';
    }
    function renderUnsubscribe(body, acts) {
      var c = st.confirm;
      if (!c) return;
      subhead(body, '');
      if (c.maps.length) {
        body.appendChild(banner('warn', 'triangle-alert', UNSUBSCRIBE_LINE));
        body.appendChild(mapListCard(c.maps));
      } else body.appendChild(el('div', 'st-note', 'None of your maps place objects of ' + c.name + '.'));
      fkCtx = 'unsub';
      acts.appendChild(button('Cancel', 'st-btn', function () { st.confirm = null; go('subscribed'); }));
      acts.appendChild(button('Unsubscribe', 'st-btn danger-solid', function () { send('unsubscribe', [c.id]); },
        'Unsubscribe from ' + c.name + ' on every computer linked to your account'));
      fkCtx = '';
    }

    /* ---- Publish / Publish update: flat form + optional screenshots strip (up to 8) */
    function field(host, id, text, hint, ctl) {
      var f = el('div', 'mods-ws-field');
      var row = el('div', 'mods-ws-field-head');
      var lab = el('label', 'mods-ws-label', text);
      if (id) lab.setAttribute('for', id);
      row.appendChild(lab);
      row.appendChild(el('span', 'mods-ws-opt', '(optional)'));
      f.appendChild(row);
      if (id) ctl.id = id;
      f.appendChild(ctl);
      if (hint) f.appendChild(el('div', 'st-note', hint));
      host.appendChild(f);
    }
    function renderScreenshotsField(host, unlinked) {
      var disabled = !!st.busy || !!unlinked;
      var f = el('div', 'mods-ws-field');
      var row = el('div', 'mods-ws-field-head');
      row.appendChild(el('span', 'mods-ws-label', 'Screenshots'));
      row.appendChild(el('span', 'mods-ws-opt', '(optional)'));
      f.appendChild(row);

      var strip = el('div', 'mods-ws-shots');
      strip.setAttribute('role', 'list');
      st.pubImages.forEach(function (img, idx) {
        var slot = el('div', 'mods-ws-shot-slot');
        slot.setAttribute('role', 'listitem');
        var box = el('div', 'mods-ws-shot');
        var pick = el('button', 'mods-ws-shot-pick');
        pick.type = 'button';
        pick.disabled = disabled;
        pick.title = idx === 0 ? 'Workshop cover: ' + img.name : 'Set ' + img.name + ' as Workshop cover';
        pick.setAttribute('aria-label', pick.title);
        pick.setAttribute('data-fk', 'shot:' + idx);
        if (img.dataUrl) {
          var im = el('img');
          im.src = img.dataUrl;
          im.alt = img.name || ('Screenshot ' + (idx + 1));
          pick.appendChild(im);
        } else {
          var ph = el('span', 'mods-ws-shot-fallback', img.name || ('Image ' + (idx + 1)));
          pick.appendChild(ph);
        }
        pick.addEventListener('click', function () {
          if (idx === 0 || disabled) return;
          var moved = st.pubImages.splice(idx, 1)[0];
          st.pubImages.unshift(moved);
          render();
        });
        box.appendChild(pick);

        var del = el('button', 'mods-ws-shot-del');
        del.type = 'button';
        del.disabled = disabled;
        del.title = 'Remove ' + (img.name || 'screenshot');
        del.setAttribute('aria-label', del.title);
        del.setAttribute('data-fk', 'shotdel:' + idx);
        del.appendChild(icon('x'));
        del.addEventListener('click', function () {
          if (disabled) return;
          st.pubImages.splice(idx, 1);
          render();
        });
        box.appendChild(del);
        slot.appendChild(box);
        if (idx === 0) slot.appendChild(el('span', 'mods-ws-shot-cap', 'Cover'));
        strip.appendChild(slot);
      });

      if (st.pubImages.length < MAX_IMAGES) {
        var add = el('button', 'mods-ws-shot-add', '+ Add');
        add.type = 'button';
        add.disabled = disabled;
        add.title = 'Add PNG, JPEG, or WebP screenshots';
        add.setAttribute('data-fk', 'shot:add');
        add.addEventListener('click', function () {
          if (disabled) return;
          env.post({cmd: 'modsWorkshopPickImages', maxCount: MAX_IMAGES - st.pubImages.length});
        });
        strip.appendChild(add);
      }

      f.appendChild(strip);
      f.appendChild(el('div', 'st-note', 'Up to 8 images (PNG, JPEG or WebP, max 4 MB each). The first image is the Workshop cover.'));
      host.appendChild(f);
    }
    function publishStageText(p) {
      if (!p) return 'Publishing to the Workshop...';
      if (p.stage === 'packaging') return 'Packaging mod...';
      if (p.stage === 'checking') return 'Checking files...';
      if (p.stage === 'uploading') return p.totalFiles > 0 ? 'Uploading files (' + p.doneFiles + ' / ' + p.totalFiles + ')...' : 'Uploading files...';
      if (p.stage === 'screenshots') return p.mediaTotal > 0 ? 'Uploading screenshots (' + p.mediaDone + ' / ' + p.mediaTotal + ')...' : 'Uploading screenshots...';
      if (p.stage === 'finalizing') return 'Publishing release...';
      return p.label || 'Publishing to the Workshop...';
    }
    function applyPublishProgress(els, p) {
      if (!els || !p) return;
      els.stage.textContent = publishStageText(p);
      var pct = -1;
      if (p.totalBytes > 0) pct = Math.max(0, Math.min(100, Math.round((p.doneBytes / p.totalBytes) * 100)));
      else if (p.stage === 'screenshots' && p.mediaTotal > 0) pct = Math.max(0, Math.min(100, Math.round((p.mediaDone / p.mediaTotal) * 100)));
      if (pct >= 0) {
        els.fill.className = 'mods-ws-prog-fill';
        els.fill.style.width = pct + '%';
        els.bar.setAttribute('aria-valuenow', String(pct));
      } else {
        els.fill.className = 'mods-ws-prog-fill indeterminate';
        els.fill.style.width = '';
        if (els.bar.removeAttribute) els.bar.removeAttribute('aria-valuenow');
      }
      clear(els.meta);
      if (p.totalBytes > 0) {
        els.meta.appendChild(el('span', '', formatProgressBytes(p.doneBytes) + ' / ' + formatProgressBytes(p.totalBytes)));
        els.meta.appendChild(el('span', '', pct + '%'));
      }
      if (p.stage === 'screenshots' && p.mediaTotal > 0) {
        els.meta.appendChild(el('span', '', p.mediaDone + ' / ' + p.mediaTotal + ' screenshots'));
      }
    }
    function renderPublishProgress(body) {
      var p = st.pubProgress || {active: true, stage: 'packaging', doneBytes: 0, totalBytes: 0, doneFiles: 0, totalFiles: 0, mediaDone: 0, mediaTotal: 0, label: ''};
      var wrap = el('div', 'mods-ws-progress');
      wrap.id = 'modsWorkshopPublishProgress';
      var top = el('div', 'mods-ws-prog-head');
      var stage = el('span', 'mods-ws-prog-stage', '');
      var meta = el('span', 'st-dot-meta mods-ws-prog-meta');
      top.appendChild(stage);
      top.appendChild(meta);
      wrap.appendChild(top);
      var bar = el('div', 'mods-ws-prog-track');
      bar.setAttribute('role', 'progressbar');
      bar.setAttribute('aria-valuemin', '0');
      bar.setAttribute('aria-valuemax', '100');
      bar.setAttribute('aria-label', 'Publish upload progress');
      var fill = el('div', 'mods-ws-prog-fill');
      bar.appendChild(fill);
      wrap.appendChild(bar);
      st.pubProgEls = {stage: stage, meta: meta, bar: bar, fill: fill};
      applyPublishProgress(st.pubProgEls, p);
      body.appendChild(wrap);
    }
    function onPublishProgress(d) {
      var data = obj(d && d.data) || obj(d) || {};
      var p = obj(data.progress);
      if (!p) return;
      if (p.active === true) {
        st.pubProgress = {
          active: true,
          stage: str(p.stage),
          doneBytes: num(p.doneBytes),
          totalBytes: num(p.totalBytes),
          doneFiles: num(p.doneFiles),
          totalFiles: num(p.totalFiles),
          mediaDone: num(p.mediaDone),
          mediaTotal: num(p.mediaTotal),
          label: str(p.label)
        };
        if (st.open && st.page === 'publish') {
          if (st.pubProgEls) applyPublishProgress(st.pubProgEls, st.pubProgress);
          else render();
        }
      } else if (st.busy !== 'publish') {
        st.pubProgress = null;
        if (st.open && st.page === 'publish') render();
      }
    }
    function renderPublish(body, acts) {
      var m = st.publishMod;
      if (!m) return;
      var release = ownedRelease(m.salt);
      var unlinked = st.known && !st.list.linked;
      var publishing = st.busy === 'publish' || !!(st.pubProgress && st.pubProgress.active);
      body.appendChild(el('div', 'mods-ws-intro', release
        ? 'Publish ' + m.name + ' as its next release.'
        : 'Publish ' + m.name + ' to the Workshop so anyone can subscribe to it.'));
      if (unlinked) {
        var nl = banner('warn', 'triangle-alert', 'This PC is not linked to your Workshop account yet. Link it first, then publish.');
        nl.className += ' mods-ws-unlinked';
        fkCtx = 'publish';
        nl.appendChild(button('Link this PC', 'st-btn small', function () { go('account', 'tab:account'); },
          'Open This PC to link this computer to your Workshop account'));
        fkCtx = '';
        body.appendChild(nl);
      }
      if (publishing) renderPublishProgress(body);
      var form = el('div', 'mods-ws-form-flat');
      var label = el('input');
      label.type = 'text';
      label.placeholder = 'Spring update';
      label.value = st.pubLabel;
      label.disabled = !!st.busy;
      label.setAttribute('data-fk', 'pubLabel');
      label.addEventListener('input', function () { st.pubLabel = str(label.value); });
      field(form, 'modsWorkshopLabel', 'Release name', "Players see this name in the Workshop's release list.", label);
      var notes = el('textarea');
      notes.placeholder = 'Fixed the door that would not open';
      notes.value = st.pubNotes;
      notes.disabled = !!st.busy;
      notes.setAttribute('data-fk', 'pubNotes');
      notes.addEventListener('input', function () { st.pubNotes = str(notes.value); });
      field(form, 'modsWorkshopNotes', 'What changed', 'A few words on what is new or fixed.', notes);
      renderScreenshotsField(form, unlinked);
      body.appendChild(form);
      body.appendChild(el('div', 'st-note', release
        ? 'Only the files that changed are sent.'
        : 'Anyone can subscribe once it is published. You can publish updates later.'));
      fkCtx = 'publish';
      acts.appendChild(button('Cancel', 'st-btn', close));
      var pubBtn = button(release ? 'Publish update' : 'Publish to the Workshop', 'st-btn primary', function () {
        var paths = st.pubImages.map(function (img) { return img.path; });
        st.publishTargetKey = m.key;
        st.pubProgress = {active: true, stage: 'packaging', doneBytes: 0, totalBytes: 0,
                          doneFiles: 0, totalFiles: 0, mediaDone: 0, mediaTotal: paths.length, label: ''};
        if (!send('publish', [m.key, str(label.value).trim(), str(notes.value).trim()].concat(paths))) {
          st.pubProgress = null;
          st.publishTargetKey = '';
        }
      });
      if (unlinked) pubBtn.disabled = true;
      acts.appendChild(pubBtn);
      fkCtx = '';
    }

    function subById(id) {
      for (var i = 0; i < st.list.subs.length; i++) if (st.list.subs[i].id === id) return st.list.subs[i];
      return null;
    }
    function ownedRelease(salt) { var k = str(salt).toLowerCase(); return st.list.owned[k] || 0; }
    function updatesReady() {
      return st.list.subs.some(function (s) { return s.breaking || s.canUpdate; });
    }

    function onImagesPicked(d) {
      if (!d || typeof d !== 'object') return;
      if (!st.open || st.page !== 'publish') return;
      if (d.cancelled) return;
      if (!d.ok) {
        if (d.message) { st.status = str(d.message); st.tone = 'err'; st.errVerb = 'images'; render(); }
        return;
      }
      var existing = {};
      st.pubImages.forEach(function (i) { existing[i.path] = true; });
      arr(d.images).forEach(function (item) {
        item = obj(item);
        if (!item || !str(item.path) || existing[str(item.path)] || st.pubImages.length >= MAX_IMAGES) return;
        existing[str(item.path)] = true;
        st.pubImages.push({path: str(item.path), name: str(item.name) || 'screenshot', bytes: num(item.bytes), dataUrl: str(item.dataUrl)});
      });
      var skipped = num(d.skipped);
      if (skipped > 0) {
        st.status = 'Skipped ' + plural(skipped, 'file') + ' (use PNG, JPEG or WebP up to 4 MB, max 8 images).';
        st.tone = 'err';
        st.errVerb = 'images';
      }
      render();
    }

    /* ---- answers */
    function onResult(d) {
      if (!d || !isWorkshopAction(str(d.action))) return false;
      var data = obj(d.data) || {}, ok = d.ok === true || data.ok === true;
      var message = str(d.message || data.message), r = pending, verb = '';
      pending = null;
      if (queue.length) post(queue.shift());
      if (!r) return true;
      if (!r.quiet) { verb = r.verb; st.busy = ''; }
      if (str(data.store)) st.storeOrigin = str(data.store).replace(/\/+$/, '');
      if (r.quiet) {
        if (has(data, 'subs')) {
          st.list = normList(data);
          st.known = true;
          st.listFailed = false;
          st.listErr = '';
          syncDlPoll();
          if (st.tone === 'err' && (st.errVerb === 'list' || st.errVerb === 'sync')) { st.status = ''; st.tone = ''; st.errVerb = ''; }
          if (env.changed) env.changed();
        }
        else if (has(data, 'browse')) {
          st.browse = normBrowse(data);
          st.browseFailed = false;
          st.browseErr = '';
          if (st.tone === 'err' && st.errVerb === 'browse') { st.status = ''; st.tone = ''; st.errVerb = ''; }
        }
        else if (has(data, 'detail')) {
          if (st.page === 'detail') {
            var det = normDetail(data, st.storeOrigin);
            if (!st.detailId || det.id === st.detailId) { st.detail = det; st.detailFailed = false; }
          }
        }
        else if (has(data, 'maps') && st.page === 'impact') {
          var impData = normImpact(data);
          if (!st.impactId || (impData.id ? impData.id === st.impactId : r.m.arg === 'impact\t' + st.impactId)) {
            st.impact = impData;
            st.impactFailed = false;
            st.impactErr = '';
          }
        }
        else if (data.linked === true) { stopPoll(); st.link = null; st.status = message; st.tone = 'ok'; st.errVerb = ''; refreshList(); }
        else if (!ok && r.verb === 'linkPoll' && pollTimer !== null && d.data) { stopPoll(); st.link = null; st.status = message; st.tone = 'err'; st.errVerb = 'linkPoll'; }
        else if (!ok && r.verb === 'detail') {
          if (st.page === 'detail' && r.m.arg === 'detail\t' + st.detailId) {
            st.detailFailed = true;
            if (message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = 'detail'; }
          }
        }
        else if (!ok && r.verb === 'list') {
          if (!st.known) { st.listFailed = true; st.listErr = message || 'Could not read your subscriptions.'; }
          if (message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = 'list'; }
        }
        else if (!ok && r.verb === 'browse') {
          if (!st.browse) { st.browseFailed = true; st.browseErr = message || 'Could not read the Workshop.'; }
          if (message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = 'browse'; }
        }
        else if (!ok && r.verb === 'impact') {
          if (st.page === 'impact' && r.m.arg === 'impact\t' + st.impactId) {
            st.impactFailed = true;
            st.impactErr = message || 'Could not read your maps.';
            if (message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = 'impact'; }
          }
        }
        else if (!ok && message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = r.verb; }
        render();
        return true;
      }
      if (verb === 'browse') {
        if (ok) {
          st.browseFailed = false;
          st.browseErr = '';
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
        } else if (!st.browse) {
          st.browseFailed = true;
          st.browseErr = message || 'Could not read the Workshop.';
        }
      }
      else if (verb === 'sync') {
        if (ok) {
          refreshList();
          startSyncPoll();
        }
      }
      else if (verb === 'subscribe') {
        if (ok) {
          var subId = str(r.m.arg).split('\t')[1] || '';
          startSyncPoll(10, subId);
        }
      }
      else if (verb === 'linkStart') {
        if (ok && st.open) {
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
        st.pubProgress = null;
        var finishedKey = st.publishTargetKey;
        st.publishTargetKey = '';
        if (ok) {
          if (!st.publishMod || !finishedKey || st.publishMod.key === finishedKey) {
            st.publishMod = null;
            st.pubImages = [];
            st.pubLabel = '';
            st.pubNotes = '';
            if (st.page === 'publish') st.page = 'subscribed';
          }
        }
      } else if (verb === 'unsubscribe' || verb === 'update' || verb === 'rollback' || verb === 'keep') {
        if (ok && (st.page === 'unsubscribe' || st.page === 'impact')) { st.page = 'subscribed'; st.confirm = null; }
      }
      st.status = message;
      st.tone = ok ? (message ? 'ok' : '') : 'err';
      st.errVerb = ok ? '' : verb;
      /* Avoid duplicate feedback: when the modal is open its footer shows st.status; toast only when closed. */
      if (message && verb !== 'browse' && !st.open) env.toast(message, ok ? 'ok' : 'err');
      if (d.applyPending) env.toast('The game has not taken the change yet; press Refresh to bring it in.', 'warn');
      if (ok && CHANGE_VERBS.concat(MAP_VERBS).indexOf(verb) >= 0) refreshList();
      if (env.changed) env.changed();
      render();
      return true;
    }
    function has(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }

    function focusables() {
      var ov = byId('modsWorkshopModal');
      if (!ov || !ov.querySelectorAll) return [];
      return Array.prototype.filter.call(ov.querySelectorAll('button, input, textarea, select, a[href], [tabindex]'), function (n) {
        if (n.disabled || n.getAttribute('tabindex') === '-1') return false;
        return !n.getClientRects || n.getClientRects().length > 0;
      });
    }
    function onKey(e) {
      if (!st.open) return;
      if (e.key === 'Escape') {
        if (e.preventDefault) e.preventDefault();
        if (closeRowMenus(true)) return;
        close();
        return;
      }
      if (e.key === 'Tab') {
        var f = focusables();
        if (!f.length) { if (e.preventDefault) e.preventDefault(); return; }
        var cur = doc.activeElement, i = f.indexOf(cur);
        if (e.shiftKey ? (i <= 0) : (i < 0 || i === f.length - 1)) {
          if (e.preventDefault) e.preventDefault();
          f[e.shiftKey ? f.length - 1 : 0].focus();
        }
        return;
      }
      var t = e.target;
      if (st.page === 'detail' && (e.key === 'ArrowLeft' || e.key === 'ArrowRight')) {
        var tag = t && t.tagName ? String(t.tagName).toUpperCase() : '';
        if (tag !== 'INPUT' && tag !== 'TEXTAREA' && tag !== 'SELECT') {
          var imgs = detailImages();
          if (imgs.length > 1) {
            if (e.preventDefault) e.preventDefault();
            st.detailIdx = (st.detailIdx + (e.key === 'ArrowRight' ? 1 : -1) + imgs.length) % imgs.length;
            render();
            return;
          }
        }
      }
      if (PAGES[st.page] && t && t.getAttribute && t.getAttribute('role') === 'tab') {
        var keys = Object.keys(PAGES), at = keys.indexOf(t.getAttribute('data-page')), to = -1;
        if (e.key === 'ArrowRight') to = (at + 1) % keys.length;
        else if (e.key === 'ArrowLeft') to = (at + keys.length - 1) % keys.length;
        else if (e.key === 'Home') to = 0;
        else if (e.key === 'End') to = keys.length - 1;
        if (to >= 0 && at >= 0) { if (e.preventDefault) e.preventDefault(); go(keys[to], 'tab:' + keys[to]); }
      }
    }
    function bind() {
      var b = byId('modsWorkshopBtn');
      if (b) b.addEventListener('click', function () { open('subscribed', b); });
      var ov = byId('modsWorkshopModal');
      if (ov) {
        ov.addEventListener('keydown', onKey);
        ov.addEventListener('mousedown', function (e) {
          if (st.openMenuId && (!e.target || !e.target.closest || !e.target.closest('.mods-ws-more-wrap'))) {
            closeRowMenus(false);
          }
          if (e.target === ov) close();
        });
      }
      if (doc.addEventListener) {
        doc.addEventListener('keydown', function (e) {
          if (!st.open || e.defaultPrevented) return;
          var modalEl = byId('modsWorkshopModal');
          if (modalEl && modalEl.contains && modalEl.contains(e.target)) return;
          onKey(e);
        });
      }
      refreshList();
    }

    return {
      bind: bind,
      open: open,
      close: close,
      onResult: onResult,
      onImagesPicked: onImagesPicked,
      onPublishProgress: onPublishProgress,
      refresh: refreshList,
      isBusy: function () { return !!st.busy; },
      publish: function (mod, opener) {
        if (st.busy === 'publish') {
          open('publish', opener);
          if (st.publishMod && mod && st.publishMod.key !== mod.key) {
            st.status = 'Another Workshop request is still running.';
            st.tone = 'err';
            st.errVerb = 'publish';
            render();
          }
          return;
        }
        st.publishMod = mod;
        st.pubLabel = '';
        st.pubNotes = '';
        st.pubImages = [];
        st.pubProgress = null;
        open('publish', opener);
      },
      subscribe: function (id, name) { return send('subscribe', [id, name]); },
      ownedRelease: ownedRelease,
      updatesReady: updatesReady,
      publishedLines: function () { return st.list.published.map(publishedText); },
      subscribed: function (id) { return !!subById(str(id).toLowerCase()); },
      republishText: REPUBLISH_TEXT,
      linkState: function () { return {known: st.known, linked: st.list.linked, linking: !!(st.link && st.link.code)}; },
      state: function () { return {open: st.open, page: st.page, list: st.list, known: st.known, busy: st.busy,
                                   browse: st.browse, detail: st.detail, detailIdx: st.detailIdx,
                                   link: st.link, impact: st.impact, confirm: st.confirm, pubImages: st.pubImages.slice(),
                                   pubProgress: st.pubProgress, publishMod: st.publishMod,
                                   listFailed: st.listFailed, browseFailed: st.browseFailed, impactFailed: st.impactFailed,
                                   openMenuId: st.openMenuId, status: st.status, tone: st.tone,
                                   pending: pending ? pending.verb : '', queued: queue.length}; }
    };
  }

  return {create: create, request: request, normList: normList, normBrowse: normBrowse, normDetail: normDetail,
          normImpact: normImpact, publishedText: publishedText, releaseText: releaseText, mediaUrl: mediaUrl,
          isWorkshopAction: isWorkshopAction, verbOf: verbOf, REPUBLISH_TEXT: REPUBLISH_TEXT, MAX_IMAGES: MAX_IMAGES};
})();
if (typeof module !== 'undefined' && module.exports) module.exports = modsWorkshop;
