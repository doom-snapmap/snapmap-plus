/* mods_workshop.js -- the Mods tab's Workshop window: the mods this computer subscribes to (one hairline row each,
   with a per-row More menu), browsing with cover thumbnails and a mod detail screenshot gallery, Link this PC,
   publishing with optional screenshots, and published maps behind a release. Backend: backend/modworkshop.c
   sh_ws_ui through workshop and workshopRead. All text goes through textContent. */
var modsWorkshop = (function () {
  var PAGES = {subscribed: 'Subscribed', browse: 'Browse', account: 'This PC'};
  var MEDIA_ORIGIN = 'https://www.snapmapplus.com';
  var MAX_IMAGES = 8, MAX_TAGS = 12;
  var CATEGORIES = ['demons', 'weapons', 'props', 'modules', 'gameplay', 'fx', 'audio', 'campaign', 'editor'];
  var TAG_LABELS = [
    ['demons', 'Demons'], ['weapons', 'Weapons'], ['props', 'Props'],
    ['modules', 'Modules'], ['gameplay', 'Gameplay'], ['fx', 'FX'],
    ['audio', 'Audio'], ['campaign', 'Campaign'], ['editor', 'Editor']
  ];
  var SORTS = [
    ['updated', 'Recently updated'], ['rated', 'Most rated'],
    ['subscribers', 'Most subscribed'], ['comments', 'Most discussed'],
    ['newest', 'Newest']
  ];
  function hasQueryTokens(q) { return /[A-Za-z0-9_\u0080-\uffff]/.test(str(q)); }
  function tagSlug(value) {
    var tag = str(value).trim().toLowerCase().replace(/[\s_]+/g, '-');
    return /^[a-z0-9][a-z0-9-]{0,31}$/.test(tag) ? tag : '';
  }
  function normTags(tags) {
    var result = [];
    arr(tags).forEach(function (value) {
      var tag = typeof value === 'string' && tagSlug(value);
      if (tag && result.length < MAX_TAGS && result.indexOf(tag) < 0) result.push(tag);
    });
    return result;
  }
  function tagsSignature(tags) {
    return normTags(tags).slice().sort().join(',');
  }
  var SUB_STATUS = {
    newer: 'Needs newer Snapmap+',
    unpublished: 'No longer on the Workshop. Your installed copy stays on this PC.',
    removed: 'Removed from the Workshop and turned off on this PC.',
    waiting: 'Waiting to download', downloading: 'Downloading', applying: 'Update will load in the editor or menus.'
  };
  /* The verbs each action carries (backend/modworkshop.h SH_WS_UI_*). */
  var READ_VERBS = ['list', 'browse', 'detail', 'linkStart', 'linkPoll', 'unsubscribePreview', 'sync'];
  var CHANGE_VERBS = ['subscribe', 'unsubscribe', 'update', 'copy', 'edit', 'publish'];
  var BUSY_TEXT = {subscribe: 'Subscribing...', unsubscribe: 'Unsubscribing...', update: 'Updating...',
                   copy: 'Copying it into your mods...', edit: 'Copying it into your mods...',
                   publish: 'Publishing to the Workshop...',
                   browse: 'Reading the Workshop...', linkStart: 'Starting the link...',
                   sync: 'Checking for updates...'};
  var EMPTY_SUBSCRIBED = 'Mods you subscribe to download automatically.';
  var LINK_TEXT = 'Link this PC to your Workshop account';
  var REPUBLISH_TEXT = 'Open the map in the SnapMap editor and publish it again to update the published copy.';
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
     the backend does not know. Notes and the listing description escape \, \n, and \t; other fields strip raw
     tabs and newlines to spaces so paths keep their backslashes intact. */
  function request(verb, fields) {
    var action = READ_VERBS.indexOf(verb) >= 0 ? 'workshopRead' : CHANGE_VERBS.indexOf(verb) >= 0 ? 'workshop' : '';
    if (!action) return null;
    var parts = [verb].concat(arr(fields).map(function (f, i) {
      if (verb === 'publish' && (i === 2 || (fields[3] === '@listing' && i === 5))) return escapeNotes(f);
      return str(f).replace(/[\t\r\n]+/g, ' ');
    }));
    return {cmd: 'modsAction', action: action, arg: parts.join('\t')};
  }
  function isWorkshopAction(action) { return action === 'workshop' || action === 'workshopRead'; }
  function verbOf(arg) { var s = str(arg); var t = s.indexOf('\t'); return t < 0 ? s : s.slice(0, t); }

  function authorName(author) {
    return obj(author) ? str(author.display) || str(author.handle) : str(author);
  }
  function normSub(s) {
    s = obj(s) || {};
    return {id: str(s.id), name: str(s.name) || str(s.id), release: num(s.release), size: num(s.size),
            cover: str(s.cover), author: authorName(s.author), headBytes: num(s.headBytes), state: str(s.state), sentence: str(s.sentence),
            owned: s.owned === true, updateAvailable: s.updateAvailable === true};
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
    var nextCursor = str(b.cursor);
    if (!nextCursor && num(b.page) > 0 && num(b.page) < num(b.total_pages)) nextCursor = 'page:' + (num(b.page) + 1);
    var total = typeof b.total === 'number' && isFinite(b.total) ? Math.max(0, Math.floor(b.total)) : null;
    return {mods: arr(b.mods).map(function (m) {
              m = obj(m) || {};
              return {id: str(m.id), name: str(m.name) || str(m.id), summary: str(m.summary), release: num(m.head_seq),
                      tags: normTags(m.tags), author: authorName(m.author), subscribers: num(m.subscribers),
                      upvotes: num(m.upvotes), comments: num(m.comments), updated: num(m.updated),
                      cover: str(m.cover), mediaCount: num(m.media_count)};
            }).filter(function (m) { return /^[a-z][a-z0-9]{7}$/.test(m.id); }),
            cursor: nextCursor,
            total: total};
  }
  function normDetail(d, origin) {
    var x = obj(d && d.detail) || obj(d) || {};
    var media = arr(x.media).map(function (m, i) {
      m = obj(m) || {};
      return {key: str(m.key), url: str(m.url), position: typeof m.position === 'number' ? m.position : i};
    }).filter(function (m) { return !!mediaUrl(m.url, origin); });
    media.sort(function (a, b) { return a.position - b.position; });
    return {id: str(x.id), name: str(x.name) || str(x.id), summary: str(x.summary), author: authorName(x.author), tags: normTags(x.tags),
            release: num(x.head_seq || x.release), subscribers: num(x.subscribers), cover: str(x.cover), media: media};
  }
  function normPreview(d) {
    d = obj(d) || {};
    return {id: str(d.id), name: str(d.name), shadowed: d.shadowed === true,
            maps: arr(d.maps).map(function (m) {
              m = obj(m) || {};
              return {map: str(m.map) || 'A map without a name', objects: arr(m.objects).map(str)};
            })};
  }
  function publishedText(p) {
    return p.map + ' was published before the latest update to ' + p.mod + '.';
  }
  function releaseText(s) {
    return formatSize(s.size);
  }

  function create(env) {
    var doc = env.document, byId = env.byId;
    var st = {open: false, page: 'subscribed', list: normList(null), known: false, busy: '', browse: null,
              query: '', tags: [], sort: '', filterOpen: false, covers: {},
              link: null, confirm: null, publishMod: null, opener: null, closeBtn: null,
              status: '', tone: '', errVerb: '', focusKey: '', busyFocus: '', bodyEl: null, renderedPage: '', queryDraft: null,
              browseReturn: '', confirmFrom: '', draft: null, pubImages: [], pubProgress: null, publishTargetKey: '', pubProgEls: null,
              openMenuId: '', storeOrigin: '',
              listFailed: false, listErr: '', browseFailed: false, browseErr: '',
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
    function button(text, cls, fn, label) {
      var b = el('button', 'btn' + (cls ? ' ' + cls : ''), text);
      b.type = 'button';
      if (label) { b.title = label; b.setAttribute('aria-label', label); }
      b.disabled = !!st.busy;
      b.setAttribute('data-fk', fkCtx + '|' + text);
      var glyph = {'Update': 'download', 'Subscribe': 'plus', 'Search': 'search', 'Unsubscribe...': 'trash-2',
                   'Copy link': 'copy', 'Copy code': 'copy', 'Publish update': 'upload', 'Publish to the Workshop': 'upload'}[text];
      if (glyph) b.appendChild(icon(glyph));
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
    function banner(tone, iconName, text) {
      var b = el('div', 'st-banner ' + tone);
      b.appendChild(icon(iconName));
      b.appendChild(el('div', 'st-banner-text', text));
      return b;
    }
    function post(r) { pending = r; env.post(r.m); }
    function send(verb, fields, quietly, draft) {
      var m = request(verb, fields);
      if (!m) return false;
      if (!quietly) {
        if (st.busy && !(verb === 'browse' && st.busy === 'browse')) {
          if (st.open) { st.status = 'Another Workshop request is still running.'; st.tone = 'err'; st.errVerb = verb; render(); }
          else env.toast('Another Workshop request is still running.', 'warn');
          return false;
        }
        st.busy = verb;
        st.status = BUSY_TEXT[verb] || '';
        st.tone = '';
        st.errVerb = '';
        st.openMenuId = '';
        if (verb !== 'browse') st.filterOpen = false;
        render();
        if (env.changed) env.changed();
      }
      var r = {verb: verb, quiet: !!quietly, m: m, draft: draft};
      if (pending) {
        if (verb === 'browse' && !quietly) {
          queue = queue.filter(function (q) { return q.verb !== 'browse'; });
        } else if (quietly && !draft && ((!pending.coverId && pending.m.arg === m.arg) || queue.some(function (q) { return q.m.arg === m.arg; }))) return true;
        queue.push(r);
      } else post(r);
      return true;
    }
    function refreshList() {
      st.listFailed = false;
      st.listErr = '';
      return send('list', [], true);
    }

    /* ---- per-row More (...) and Browse Filter popup menu helpers */
    function closeFilterMenu(returnFocus) {
      if (!st.filterOpen) return false;
      st.filterOpen = false;
      var host = byId('modsWorkshopHost');
      if (host && host.querySelectorAll) {
        Array.prototype.forEach.call(host.querySelectorAll('.mods-ws-filter-menu'), function (m) {
          if (m.hidePopover && m.matches(':popover-open')) m.hidePopover();
          m.hidden = true;
        });
        Array.prototype.forEach.call(host.querySelectorAll('.mods-ws-filter-btn'), function (b) {
          b.setAttribute('aria-expanded', 'false');
        });
        if (returnFocus) {
          var trigger = findKey(host, 'browse:filter');
          if (trigger && trigger.focus) trigger.focus();
        }
      }
      return true;
    }
    function closeRowMenus(returnFocus) {
      if (!st.openMenuId) return false;
      var id = st.openMenuId;
      st.openMenuId = '';
      var host = byId('modsWorkshopHost');
      if (host && host.querySelectorAll) {
        Array.prototype.forEach.call(host.querySelectorAll('.mods-ws-more-menu'), function (m) {
          if (m.hidePopover && m.matches(':popover-open')) m.hidePopover();
          m.hidden = true;
        });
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
    function toggleRowMenu(id, btn, menu, last) {
      var opening = st.openMenuId !== id;
      closeRowMenus(false);
      if (!opening) return;
      st.openMenuId = id;
      menu.hidden = false;
      btn.setAttribute('aria-expanded', 'true');
      placeMenu(btn, menu);
      var items = menu.querySelectorAll('button');
      var item = items[last ? items.length - 1 : 0];
      if (item) item.focus();
    }
    function placeMenu(btn, menu) {
      // The top layer escapes the scrolling card while retaining modal focus and event ancestry.
      if (menu.showPopover && !menu.matches(':popover-open')) menu.showPopover();
      if (!btn.getBoundingClientRect || !menu.getBoundingClientRect) return;
      var br = btn.getBoundingClientRect(), mr = menu.getBoundingClientRect();
      var view = doc.defaultView || window, pad = 4;
      var left = Math.min(br.right - mr.width, view.innerWidth - mr.width - pad);
      var top = br.bottom + pad;
      if (top + mr.height > view.innerHeight - pad && br.top > view.innerHeight - br.bottom)
        top = br.top - pad - mr.height;
      menu.style.left = Math.max(pad, left) + 'px';
      menu.style.top = Math.max(pad, Math.min(top, view.innerHeight - mr.height - pad)) + 'px';
    }

    /* ---- the window */
    function overlay(on) {
      var ov = byId('modsWorkshopModal');
      if (!ov) return;
      ov.style.display = on ? 'flex' : 'none';
      ov.setAttribute('aria-hidden', on ? 'false' : 'true');
    }
    function open(page, opener) {
      coverAttempts.clear();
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
      st.filterOpen = false;
      if (page && (PAGES[page] || page === 'unsubscribe' || page === 'publish' || page === 'detail')) st.page = page;
      else if (st.busy === 'publish' && st.publishMod) st.page = 'publish';
      if (opener !== undefined) st.opener = opener;
      st.focusKey = '';
      st.busyFocus = '';
      st.renderedPage = '';
      overlay(true);
      render();
      if (st.page !== 'unsubscribe') refreshList();
      if (st.page === 'browse' && !st.browse) { st.browseFailed = false; st.browseErr = ''; send('browse', browseFields(), true); }
      if (st.closeBtn && st.closeBtn.focus) st.closeBtn.focus();
    }
    function close() {
      if (!st.open) return;
      st.open = false;
      st.openMenuId = '';
      st.filterOpen = false;
      stopPoll();
      stopDlPoll();
      stopSyncPoll();
      st.link = null;
      if (st.busy !== 'publish') {
        st.publishMod = null;
        st.draft = null;
        st.pubImages = [];
        st.pubProgress = null;
      }
      st.pubProgEls = null;
      overlay(false);
      clear(byId('modsWorkshopHost'));
      st.bodyEl = null;
      // The Mods inspector can replace its Publish button on a list refresh.
      var opener = st.opener;
      if (opener && opener.isConnected === false) opener = (opener.id && byId(opener.id)) || byId('modsWorkshopBtn');
      if (opener && opener.focus) opener.focus();
      st.opener = null;
    }
    function go(page, focusKey) {
      st.openMenuId = '';
      st.filterOpen = false;
      st.page = page;
      st.focusKey = focusKey || 'tab:' + page;
      if (!st.busy) { st.status = ''; st.tone = ''; st.errVerb = ''; }
      if (page === 'browse' && !st.browse) { st.browseFailed = false; st.browseErr = ''; send('browse', browseFields(), true); }
      render();
    }
    function pageTitle() {
      if (st.page === 'unsubscribe') return st.confirm && st.confirm.name ? 'Unsubscribe from ' + st.confirm.name : 'Unsubscribe';
      if (st.page === 'publish') return st.publishMod && ownedRelease(st.publishMod.salt) ? 'Publish update' : 'Publish to the Workshop';
      if (st.page === 'detail') {
        var det = st.detail || st.detailSeed;
        return det && det.name || 'Workshop mod';
      }
      return 'Workshop';
    }
    function cancelUnsubscribe() {
      var id = st.confirm ? st.confirm.id : '';
      st.confirm = null;
      if (st.confirmFrom === 'external') { close(); return; }
      if (st.confirmFrom === 'detail') go('detail', 'detail|Unsubscribe...');
      else go('subscribed', 'more:' + id);
    }
    function head(host, tabPage) {
      var h = el('div', 'st-modal-head' + (tabPage ? '' : ' mods-ws-subpage'));
      if (st.page === 'detail' || (st.page === 'unsubscribe' && st.confirmFrom !== 'external')) {
        var detail = st.page === 'detail';
        var back = button('Back', 'st-btn mods-ws-back', detail ? function () {
          go('browse', st.browseReturn);
        } : cancelUnsubscribe, 'Back to ' + (detail ? 'Browse' : PAGES[st.confirmFrom] || 'mod details'));
        back.appendChild(icon('arrow-left'));
        back.setAttribute('data-fk', 'back');
        h.appendChild(back);
      }
      var title = pageTitle();
      var t = el('div', 'st-modal-title', title);
      t.id = 'modsWorkshopTitle';
      t.title = title;
      if (st.page === 'publish' && st.publishMod) {
        var heading = el('div', 'mods-pub-heading');
        var m = st.publishMod;
        heading.appendChild(t);
        heading.appendChild(el('div', 'st-note', [m.key, num(m.files).toLocaleString('en-US') + (m.files === 1 ? ' file' : ' files'), formatSize(m.size),
          'Only changed files are uploaded'].join(' \u00b7 ')));
        h.appendChild(heading);
      } else h.appendChild(t);
      var actions = el('div', 'mods-ws-actions');
      if (tabPage) {
        statusLine(h);
        var sync = iconButton('refresh-cw', 'mods-ws-sync-btn' + (st.busy === 'sync' ? ' spinning' : ''), function () {
          if (!st.busy) send('sync', []);
        }, 'Check for updates', 'sync');
        // Keep keyboard focus on the control throughout a check.
        if (st.busy === 'sync') {
          sync.disabled = false;
          sync.setAttribute('aria-disabled', 'true');
          sync.setAttribute('aria-busy', 'true');
        }
        actions.appendChild(sync);
      }
      var x = iconButton('x', 'mods-ws-close', close, 'Close Workshop');
      x.disabled = false;
      x.title = 'Close (Esc)';
      x.setAttribute('data-fk', 'close');
      actions.appendChild(x);
      st.closeBtn = x;
      h.appendChild(actions);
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
      host.appendChild(wrap);
    }
    function statusLine(parent) {
      var tone = st.busy ? 'busy' : st.tone;
      var text = st.status;
      if (!text && st.page === 'publish' && waitingForListing()) text = 'Checking the published listing...';
      // Read failures with a Retry control and upload progress already have their own copy.
      if ((st.page === 'subscribed' && st.listFailed && st.errVerb === 'list') ||
          (st.page === 'browse' && !st.browse && (st.browseFailed || st.busy === 'browse'))) text = '';
      var s = el('div', 'st-modal-status' + (tone ? ' ' + tone : ''), text);
      s.setAttribute('role', 'status');
      s.id = 'modsWorkshopStatus';
      parent.appendChild(s);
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
      if (st.busy && key && !st.busyFocus) st.busyFocus = key;
      var want = st.focusKey || (!st.busy && st.busyFocus) || key;
      var hadFocus = inside || !!st.busyFocus || !!st.focusKey;
      st.focusKey = '';
      var scroll = st.bodyEl && st.renderedPage === st.page ? st.bodyEl.scrollTop : 0;
      st.pubProgEls = null;
      clear(host);
      var tabPage = !!PAGES[st.page];
      head(host, tabPage);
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
      else if (st.page === 'unsubscribe') renderUnsubscribe(body, acts);
      else if (st.page === 'publish') renderPublish(body, acts);
      else if (st.page === 'detail') renderDetail(body, acts);
      fkCtx = '';
      if (!tabPage) {
        var foot = el('div', 'st-modal-foot mods-ws-foot');
        if (st.page === 'publish') body.className += ' mods-ws-publish';
        if (st.page === 'publish' && st.busy === 'publish') renderPublishProgress(foot);
        else statusLine(foot);
        foot.appendChild(acts);
        host.appendChild(foot);
      }
      st.bodyEl = body;
      st.renderedPage = st.page;
      if (scroll) body.scrollTop = scroll;
      if (st.page === 'subscribed') {
        body.addEventListener('scroll', function () { closeRowMenus(false); readVisibleCover(body); }, {passive: true});
        readVisibleCover(body);
      } else if (st.page === 'browse') {
        body.addEventListener('scroll', function () { closeFilterMenu(false); }, {passive: true});
      }
      if (st.openMenuId) {
        var trigger = findKey(host, 'more:' + st.openMenuId);
        if (trigger) placeMenu(trigger, trigger.parentNode.querySelector('.mods-ws-more-menu'));
        else st.openMenuId = '';
      }
      if (st.filterOpen) {
        var fTrigger = findKey(host, 'browse:filter');
        var fMenu = host.querySelector ? host.querySelector('.mods-ws-filter-menu') : null;
        if (fTrigger && fMenu) placeMenu(fTrigger, fMenu);
        else st.filterOpen = false;
      }
      var target = want ? findKey(host, want) : null;
      if (target && target.disabled) target = null;
      if (!target && hadFocus) target = findKey(host, tabPage ? 'tab:' + st.page : 'close');
      if (!st.busy) st.busyFocus = '';
      if (target && target.focus) {
        target.focus();
        if (caret && target.setSelectionRange && target.getAttribute('data-fk') === key) {
          try { target.setSelectionRange(caret[0], caret[1]); } catch (e) { /* not a text control */ }
        }
      }
    }

    /* ---- Subscribed: single hairline-divided list with per-row More (...) popup menu */
    function menuItem(text, cls, fn) {
      var b = el('button', 'btn st-btn ' + (cls || ''), text);
      if (cls === 'danger') b.appendChild(icon('trash-2'));
      b.type = 'button';
      b.setAttribute('role', 'menuitem');
      b.disabled = !!st.busy;
      b.addEventListener('click', function () {
        closeRowMenus(false);
        fn();
      });
      return b;
    }
    function subStatus(s) {
      if (s.updateAvailable) return 'Update available';
      if (s.state === 'current') return '';
      if (s.state === 'shadowed') return 'Local copy in mods';
      if (s.state === 'waiting' || s.state === 'downloading' || s.state === 'applying') {
        // Preserve the host's progress numbers and the reason a download is waiting.
        if (s.sentence && s.sentence.indexOf(s.name + ' ') === 0) {
          var reason = s.sentence.slice(s.name.length + 1);
          return reason.charAt(0).toUpperCase() + reason.slice(1);
        }
        return s.sentence || SUB_STATUS[s.state];
      }
      return SUB_STATUS[s.state] || s.sentence;
    }
    function coverImage(host, cover) {
      var cov = mediaUrl(cover, st.storeOrigin);
      if (cov) {
        var img = el('img', 'mods-ws-thumb-img');
        img.src = cov;
        img.alt = '';
        host.appendChild(img);
      } else {
        var ph = el('span', 'mods-ws-thumb-empty');
        ph.appendChild(icon('package'));
        host.appendChild(ph);
      }
    }
    /* Heads carry release state. Read missing artwork for visible rows only,
       one detail at a time, whenever the Workshop request channel is idle. */
    var coverAttempts = new Set();
    function readVisibleCover(body) {
      if (!body || !body.getBoundingClientRect || body !== st.bodyEl || !st.open ||
          st.page !== 'subscribed' || st.busy || pending) return;
      var view = body.getBoundingClientRect(), rows = body.querySelectorAll('.mods-ws-row');
      for (var i = 0; i < rows.length; i++) {
        var row = rows[i], id = row.getAttribute('data-id');
        if (coverAttempts.has(id) || st.covers[id] || row.querySelector('.mods-ws-thumb-img')) continue;
        var bounds = row.getBoundingClientRect();
        if (bounds.bottom <= view.top || bounds.top >= view.bottom) continue;
        coverAttempts.add(id);
        post({verb: 'detail', quiet: true, coverId: id, m: request('detail', [id])});
        return;
      }
    }
    function subRow(s) {
      fkCtx = 'sub:' + s.id;
      var row = el('div', 'mods-ws-row');
      row.setAttribute('role', 'listitem');
      row.setAttribute('data-id', s.id);
      row.setAttribute('data-state', s.state);

      var plate = el('div', 'mods-ws-thumb-btn');
      coverImage(plate, s.cover || st.covers[s.id]);
      row.appendChild(plate);
      var main = el('div', 'mods-ws-sub-main');
      var name = el('span', 'mods-ws-name', s.name);
      name.title = s.name;
      main.appendChild(name);

      var meta = el('div', 'st-dot-meta mods-ws-meta-line');
      var sz = formatSize(s.size);
      if (sz) meta.appendChild(el('span', '', sz));
      if (s.owned) meta.appendChild(el('span', '', 'Yours'));
      else if (s.author) meta.appendChild(el('span', '', 'by ' + s.author));
      var status = subStatus(s);
      if (status) {
        var badge = el('span', s.updateAvailable ? 'mods-ws-update' : s.state === 'newer' ? 'mods-ws-warning' : '', status);
        if (s.sentence) badge.title = s.sentence;
        meta.appendChild(badge);
      }
      if (meta.firstChild) main.appendChild(meta);
      row.appendChild(main);

      var side = el('div', 'mods-ws-sub-side');
      if (s.updateAvailable) {
        side.appendChild(button('Update', 'primary st-btn mods-ws-update-btn', function () { send('update', [s.id]); },
          'Update ' + s.name + (s.headBytes ? ' (' + formatSize(s.headBytes) + ')' : '')));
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
      if (menu.showPopover) menu.setAttribute('popover', 'manual');
      menu.setAttribute('role', 'menu');
      menu.setAttribute('aria-label', 'Actions for ' + s.name);
      menu.hidden = st.openMenuId !== s.id;
      if (s.release && s.state !== 'shadowed') {
        if (s.owned) menu.appendChild(menuItem('Edit this mod here', '', function () { send('edit', [s.id]); }));
        menu.appendChild(menuItem('Make my own copy', '', function () { send('copy', [s.id]); }));
        var sep = el('div', 'menu-sep');
        sep.setAttribute('role', 'separator');
        menu.appendChild(sep);
      }
      menu.appendChild(menuItem('Unsubscribe...', 'danger', function () { send('unsubscribePreview', [s.id]); }));

      Array.prototype.forEach.call(menu.querySelectorAll('button'), function (item) {
        item.setAttribute('data-fk', fkCtx + '|' + item.textContent);
        item.setAttribute('tabindex', '-1');
      });
      moreBtn.addEventListener('click', function (e) {
        if (e && e.stopPropagation) e.stopPropagation();
        toggleRowMenu(s.id, moreBtn, menu, false);
      });
      moreBtn.addEventListener('keydown', function (e) {
        if (e.key === 'ArrowDown' || e.key === 'ArrowUp' || e.key === 'Enter' || e.key === ' ') {
          if (e.preventDefault) e.preventDefault();
          toggleRowMenu(s.id, moreBtn, menu, e.key === 'ArrowUp');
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
        if (e.key === 'Tab') { closeRowMenus(true); return; }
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
        if (st.list.subs.some(function (s) { return s.sentence === n; })) return;
        var b = banner('info', 'circle-info', n);
        b.className += ' mods-ws-notice';
        body.appendChild(b);
      });
      if (!st.known) {
        if (st.listFailed) {
          fkCtx = 'subsErr';
          var retrySubs = button('Retry', 'st-btn', function () { refreshList(); render(); }, 'Try reading your subscriptions again');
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
        var list = el('div', 'settings-group-card mods-ws-subs');
        list.setAttribute('role', 'list');
        st.list.subs.forEach(function (s) { list.appendChild(subRow(s)); });
        body.appendChild(list);
      }
      if (st.list.published.length) {
        var maps = el('section', 'st-section mods-ws-published');
        maps.appendChild(el('h3', 'st-section-title', 'Your published maps'));
        st.list.published.forEach(function (p) {
          maps.appendChild(el('div', 'mods-ws-published-map', publishedText(p)));
        });
        maps.appendChild(el('div', 'st-note', REPUBLISH_TEXT));
        body.appendChild(maps);
      }
    }

    /* ---- Browse: single hairline-divided list with 112x63 cover thumbnails and detail view */
    function showDetail(m, opener) {
      st.browseReturn = opener.getAttribute('data-fk');
      st.focusKey = 'back';
      st.status = '';
      st.tone = '';
      st.errVerb = '';
      st.detailId = m.id;
      st.detailSeed = m;
      st.detail = null;
      st.detailFailed = false;
      st.detailIdx = 0;
      st.page = 'detail';
      render();
      send('detail', [m.id], true);
    }
    function showTags(parent, tags, onPick, limit) {
      if (!tags || !tags.length) return;
      var max = limit && limit > 0 ? limit : tags.length;
      var shown = tags.slice(0, max);
      var group = el('div', 'mods-ws-tags');
      shown.forEach(function (tag) {
        if (onPick) {
          var pill = el('button', 'mods-ws-tag mods-ws-tag-link', tag);
          pill.type = 'button';
          pill.disabled = !!(st.busy && st.busy !== 'browse');
          pill.title = 'Filter by ' + tag;
          pill.setAttribute('data-fk', fkCtx + '|tag:' + tag);
          pill.addEventListener('click', function () { onPick(tag); });
          group.appendChild(pill);
        } else {
          group.appendChild(el('span', 'mods-ws-tag', tag));
        }
      });
      if (tags.length > max) {
        group.appendChild(el('span', 'mods-ws-tag-more', '+' + (tags.length - max)));
      }
      parent.appendChild(group);
    }
    function cacheCovers(page) {
      page.mods.forEach(function (m) { if (m.cover) st.covers[m.id] = m.cover; });
    }
    function browseFields(cursor) {
      var tagsArg = st.tags.join(',');
      if (st.sort) return [st.query, cursor || '', tagsArg, st.sort];
      if (tagsArg) return [st.query, cursor || '', tagsArg];
      return cursor ? [st.query, cursor] : [st.query];
    }
    function renderBrowse(body) {
      var bar = el('div', 'st-toolbar mods-ws-searchbar');
      var searchRow = el('div', 'mods-ws-search-row');
      var form = el('div', 'search-field mods-ws-search');
      form.appendChild(icon('search'));
      var input = el('input');
      input.type = 'text';
      input.id = 'modsWorkshopQuery';
      input.maxLength = 200;
      input.placeholder = 'Search mods, tags, authors';
      input.setAttribute('aria-label', 'Search the Workshop');
      input.setAttribute('data-fk', 'query');
      input.value = st.queryDraft !== null ? st.queryDraft : st.query;
      function runBrowse(keepFilterOpen) {
        if (st.busy && st.busy !== 'browse') {
          st.status = 'Another Workshop request is still running.';
          st.tone = 'err';
          st.errVerb = 'browse';
          render();
          return false;
        }
        var nextQ = str(input.value).trim();
        if (!hasQueryTokens(nextQ) && st.sort === 'relevance') st.sort = '';
        st.query = nextQ;
        st.queryDraft = null;
        if (!keepFilterOpen) st.filterOpen = false;
        st.browse = null;
        st.browseFailed = false;
        st.browseErr = '';
        send('browse', browseFields());
        return true;
      }
      function search() { runBrowse(false); }
      function clearFilters() {
        input.value = '';
        st.query = '';
        st.queryDraft = null;
        st.tags = [];
        if (st.sort === 'relevance') st.sort = '';
        st.filterOpen = false;
        st.browse = null;
        st.browseFailed = false;
        st.browseErr = '';
        st.focusKey = 'query';
        send('browse', browseFields());
      }
      var reset = iconButton('x', 'mods-ws-clear', function () {
        input.value = '';
        st.queryDraft = '';
        reset.hidden = true;
        input.focus();
        if (st.query) search();
      }, 'Clear search');
      reset.hidden = !input.value;
      input.addEventListener('input', function () {
        st.queryDraft = str(input.value);
        reset.hidden = !input.value;
      });
      input.addEventListener('keydown', function (e) { if (e.key === 'Enter') search(); });
      form.appendChild(input);
      form.appendChild(reset);
      searchRow.appendChild(form);

      /* Multi-select tag Filter dropdown matching the website (/workshop). */
      var filterWrap = el('div', 'mods-ws-filter');
      filterWrap.id = 'modsWorkshopFilter';
      var activeCount = st.tags.length;
      var filterTitle = activeCount ? 'Filter by tag (' + st.tags.join(', ') + ')' : 'Filter by tag';
      var filterBtn = el('button', 'btn st-btn mods-ws-filter-btn' + (activeCount ? ' is-active' : ''));
      filterBtn.type = 'button';
      filterBtn.id = 'modsWorkshopFilterBtn';
      filterBtn.disabled = !!(st.busy && st.busy !== 'browse');
      filterBtn.title = filterTitle;
      filterBtn.setAttribute('aria-label', filterTitle);
      filterBtn.setAttribute('aria-haspopup', 'true');
      filterBtn.setAttribute('aria-expanded', st.filterOpen ? 'true' : 'false');
      filterBtn.setAttribute('data-fk', 'browse:filter');
      filterBtn.appendChild(icon('funnel'));
      filterBtn.appendChild(el('span', 'mods-ws-filter-label', 'Filter'));
      var filterBadge = el('span', 'mods-ws-filter-badge', activeCount ? String(activeCount) : '');
      filterBadge.id = 'modsWorkshopFilterCount';
      filterBadge.hidden = !activeCount;
      filterBtn.appendChild(filterBadge);
      var caretWrap = el('span', 'mods-ws-filter-caret');
      caretWrap.setAttribute('aria-hidden', 'true');
      caretWrap.appendChild(icon('chevron-down'));
      filterBtn.appendChild(caretWrap);

      var filterMenu = el('div', 'menu-popup mods-ws-filter-menu');
      filterMenu.id = 'modsWorkshopFilterMenu';
      if (filterMenu.showPopover) filterMenu.setAttribute('popover', 'manual');
      filterMenu.setAttribute('role', 'group');
      filterMenu.setAttribute('aria-label', 'Filter by tag');
      filterMenu.hidden = !st.filterOpen;

      var allBtn = el('button', 'mods-ws-filter-item mods-ws-filter-all');
      allBtn.type = 'button';
      allBtn.disabled = !!(st.busy && st.busy !== 'browse');
      allBtn.setAttribute('aria-pressed', activeCount === 0 ? 'true' : 'false');
      allBtn.setAttribute('data-fk', 'filter:all');
      allBtn.appendChild(el('span', 'mods-ws-filter-name', 'All tags'));
      var allChk = el('span', 'mods-ws-filter-check');
      allChk.setAttribute('aria-hidden', 'true');
      allChk.appendChild(icon('check'));
      allBtn.appendChild(allChk);
      allBtn.addEventListener('click', function () {
        if (!st.tags.length) return;
        st.tags = [];
        st.focusKey = 'filter:all';
        runBrowse(true);
      });
      filterMenu.appendChild(allBtn);

      var sep = el('div', 'menu-sep mods-ws-filter-sep');
      sep.setAttribute('role', 'separator');
      filterMenu.appendChild(sep);

      TAG_LABELS.forEach(function (pair) {
        var tag = pair[0], label = pair[1];
        var checked = st.tags.indexOf(tag) >= 0;
        var item = el('button', 'mods-ws-filter-item');
        item.type = 'button';
        item.disabled = !!(st.busy && st.busy !== 'browse');
        item.setAttribute('role', 'checkbox');
        item.setAttribute('aria-checked', checked ? 'true' : 'false');
        item.setAttribute('data-tag', tag);
        item.setAttribute('data-fk', 'filter:' + tag);
        item.appendChild(el('span', 'mods-ws-filter-name', label));
        var chk = el('span', 'mods-ws-filter-check');
        chk.setAttribute('aria-hidden', 'true');
        chk.appendChild(icon('check'));
        item.appendChild(chk);
        item.addEventListener('click', function () {
          var idx = st.tags.indexOf(tag);
          if (idx >= 0) st.tags.splice(idx, 1);
          else if (st.tags.length < MAX_TAGS) st.tags.push(tag);
          st.focusKey = 'filter:' + tag;
          runBrowse(true);
        });
        filterMenu.appendChild(item);
      });

      function openFilterMenu(last) {
        closeRowMenus(false);
        st.filterOpen = true;
        filterMenu.hidden = false;
        filterBtn.setAttribute('aria-expanded', 'true');
        placeMenu(filterBtn, filterMenu);
        var items = filterMenu.querySelectorAll('button');
        var target = items[last ? items.length - 1 : 0];
        if (target && target.focus) target.focus();
      }
      filterBtn.addEventListener('click', function (e) {
        if (e && e.stopPropagation) e.stopPropagation();
        if (st.filterOpen) closeFilterMenu(false);
        else openFilterMenu(false);
      });
      filterBtn.addEventListener('keydown', function (e) {
        if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
          if (e.preventDefault) e.preventDefault();
          openFilterMenu(e.key === 'ArrowUp');
        }
      });
      filterMenu.addEventListener('keydown', function (e) {
        var items = filterMenu.querySelectorAll ? Array.prototype.filter.call(filterMenu.querySelectorAll('button'), function (n) { return !n.disabled; }) : [];
        if (e.key === 'Escape') {
          if (e.preventDefault) e.preventDefault();
          if (e.stopPropagation) e.stopPropagation();
          closeFilterMenu(true);
          return;
        }
        if (e.key === 'Tab') { closeFilterMenu(true); return; }
        if (!items.length) return;
        var at = items.indexOf(doc.activeElement);
        if (e.key === 'ArrowDown') { if (e.preventDefault) e.preventDefault(); items[(at + 1) % items.length].focus(); }
        else if (e.key === 'ArrowUp') { if (e.preventDefault) e.preventDefault(); items[(at - 1 + items.length) % items.length].focus(); }
        else if (e.key === 'Home') { if (e.preventDefault) e.preventDefault(); items[0].focus(); }
        else if (e.key === 'End') { if (e.preventDefault) e.preventDefault(); items[items.length - 1].focus(); }
      });

      filterWrap.appendChild(filterBtn);
      filterWrap.appendChild(filterMenu);
      searchRow.appendChild(filterWrap);
      bar.appendChild(searchRow);

      /* Sort selector matching the website (/workshop). */
      var hasTokens = hasQueryTokens(st.query);
      var sortChoices = hasTokens ? [['', 'Best match']].concat(SORTS) : [['', 'Recently updated']].concat(SORTS.slice(1));
      var selectedSort = (!hasTokens && st.sort === 'updated') || (hasTokens && st.sort === 'relevance') ? '' : st.sort;
      var sortSelect = el('select', 'mods-ws-sort');
      sortSelect.id = 'modsWorkshopSort';
      sortSelect.disabled = !!(st.busy && st.busy !== 'browse');
      sortSelect.setAttribute('aria-label', 'Sort by');
      sortSelect.setAttribute('data-fk', 'browse:sort');
      sortChoices.forEach(function (pair) {
        var opt = el('option', '', pair[1]);
        opt.value = pair[0];
        if (pair[0] === selectedSort) opt.selected = true;
        sortSelect.appendChild(opt);
      });
      sortSelect.value = selectedSort;
      sortSelect.addEventListener('change', function () {
        st.sort = str(sortSelect.value);
        st.focusKey = 'browse:sort';
        runBrowse(false);
      });
      bar.appendChild(sortSelect);

      fkCtx = 'browse';
      bar.appendChild(button('Search', 'st-btn primary', search, 'Search the Workshop'));
      fkCtx = '';
      body.appendChild(bar);

      var filtered = !!(st.query || st.tags.length);
      if (!st.browse) {
        if (st.browseFailed) {
          fkCtx = 'browseErr';
          var retryBrowse = button('Retry', 'st-btn', function () {
            st.browseFailed = false; st.browseErr = ''; render(); send('browse', browseFields(), true);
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
        var clearEmptyBtn = null;
        if (filtered) {
          fkCtx = 'browseEmpty';
          clearEmptyBtn = button('Clear filters', 'st-btn', clearFilters, 'Clear search and tag filters');
          fkCtx = '';
        }
        body.appendChild(emptyState(filtered ? 'search' : 'package',
          filtered ? 'No mods match these filters' : 'No Workshop mods yet',
          filtered ? 'Try another search or clear the filters.' : 'The Workshop has no mods yet.',
          clearEmptyBtn));
        return;
      }
      if (filtered) {
        var resultsHead = el('div', 'mods-ws-results-head');
        var totalCount = st.browse.total !== null ? st.browse.total : st.browse.mods.length;
        resultsHead.appendChild(el('span', '', plural(totalCount, 'mod')));
        var clearLink = el('button', 'st-link', 'Clear filters');
        clearLink.type = 'button';
        clearLink.disabled = !!(st.busy && st.busy !== 'browse');
        clearLink.setAttribute('data-fk', 'browse:clearFilters');
        clearLink.addEventListener('click', clearFilters);
        resultsHead.appendChild(clearLink);
        body.appendChild(resultsHead);
      }
      var subscribed = {};
      st.list.subs.forEach(function (s) { subscribed[s.id] = true; });
      var list = el('div', 'settings-group-card mods-ws-results');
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
        coverImage(thumb, m.cover);
        thumb.addEventListener('click', function () { showDetail(m, thumb); });
        row.appendChild(thumb);

        var main = el('div', 'mods-ws-res-main');
        var name = el('button', 'mods-ws-res-name', m.name);
        name.type = 'button';
        name.title = m.name;
        name.setAttribute('data-fk', fkCtx + '|name');
        name.addEventListener('click', function () { showDetail(m, name); });
        var titleRow = main.appendChild(el('div', 'mods-ws-res-title'));
        titleRow.appendChild(name);
        if (m.author) titleRow.appendChild(el('span', 'mods-ws-author', 'by ' + m.author));
        titleRow.appendChild(el('span', 'mods-ws-subscribers', plural(m.subscribers, 'subscriber')));
        if (m.summary) main.appendChild(el('div', 'mods-ws-res-summary', m.summary));
        showTags(main, m.tags, function (pickedTag) {
          st.tags = [pickedTag];
          st.focusKey = 'browse:filter';
          runBrowse(false);
        }, 3);
        row.appendChild(main);

        var side = el('div', 'mods-ws-res-side');
        if (subscribed[m.id]) side.appendChild(subscribedBadge());
        else side.appendChild(button('Subscribe', 'primary st-btn mods-ws-sub-btn', function () { send('subscribe', [m.id, m.name]); },
          'Subscribe to ' + m.name + ' and download it in the background'));
        row.appendChild(side);
        list.appendChild(row);
      });
      fkCtx = '';
      body.appendChild(list);
      if (st.browse.cursor) {
        var more = el('div', 'mods-ws-more');
        more.appendChild(button('Load more', 'st-btn', function () {
          send('browse', browseFields(st.browse.cursor));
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
          strip.setAttribute('role', 'group');
          strip.setAttribute('aria-label', 'Screenshots');
          imgs.forEach(function (u, idx) {
            var item = el('button', 'mods-ws-film-item' + (idx === st.detailIdx ? ' active' : ''));
            item.type = 'button';
            item.setAttribute('aria-label', 'Screenshot ' + (idx + 1));
            item.setAttribute('aria-pressed', String(idx === st.detailIdx));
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
      if (d.release) meta.appendChild(el('span', '', 'Release ' + d.release));
      if (d.author) meta.appendChild(el('span', '', 'by ' + d.author));
      meta.appendChild(el('span', '', plural(d.subscribers, 'subscriber')));
      wrap.appendChild(meta);

      if (d.summary) wrap.appendChild(el('p', 'settings-group-card mods-ws-detail-summary', d.summary));
      else if (!st.detail && !st.detailFailed) wrap.appendChild(el('div', 'mods-ws-muted', 'Reading mod details...'));
      showTags(wrap, d.tags);
      body.appendChild(wrap);

      fkCtx = 'detail';
      if (subById(d.id)) {
        acts.appendChild(subscribedBadge());
        acts.appendChild(button('Unsubscribe...', 'st-btn danger', function () { send('unsubscribePreview', [d.id]); }));
      }
      else if (d.id) acts.appendChild(button('Subscribe', 'st-btn primary mods-ws-sub-btn', function () {
        send('subscribe', [d.id, d.name]);
      }, 'Subscribe to ' + d.name + ' and download it in the background'));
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
      var downloading = st.open && st.list.subs.some(function (s) { return s.state === 'downloading' || s.state === 'applying'; });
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
        if (watched && watched.state !== 'waiting' && !watched.updateAvailable) stopSyncPoll();
      } else if (wasDownloading && st.open && st.list.subs.some(function (s) { return s.updateAvailable; })) {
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
      var wrap = el('div', 'settings-group-card mods-ws-account');
      wrap.appendChild(el('h3', 'mods-ws-key-title', 'Workshop account'));
      if (st.list.linked) {
        var linked = wrap.appendChild(el('div', 'mods-ws-linked'));
        linked.appendChild(el('div', 'mods-ws-account-intro', 'This PC is linked'));
        linked.appendChild(el('div', 'st-note', 'Subscriptions sync automatically across your linked computers.'));
      } else if (st.link && st.link.code) {
        wrap.appendChild(codePanel());
      } else {
        wrap.appendChild(el('p', 'mods-ws-account-intro', LINK_TEXT));
        var perks = el('ul', 'mods-ws-perks');
        ['Sync your subscriptions across computers.', 'Publish and update your mods from this PC.'].forEach(function (t) {
          perks.appendChild(el('li', '', t));
        });
        wrap.appendChild(perks);
        fkCtx = 'account';
        var row = el('div', 'st-toolbar');
        row.appendChild(button('Link this PC', 'st-btn primary', function () { send('linkStart', []); },
          'Open the Workshop in your browser to link this computer to your account'));
        wrap.appendChild(row);
        fkCtx = '';
      }

      var key = el('div', 'settings-group-card mods-ws-key-foot');
      var kc = el('div', 'mods-ws-key-copy');
      kc.appendChild(el('div', 'mods-ws-key-title', 'Publishing key'));
      kc.appendChild(el('div', 'st-note', 'Back it up before reinstalling Windows or moving to another PC so you can update your published mods.'));
      key.appendChild(kc);
      fkCtx = 'accountKey';
      key.appendChild(button('Manage key...', 'st-btn', function () {
        if (env.openSettings) env.openSettings('publishing');
      }, 'Open Settings at Workshop & Publishing'));
      fkCtx = '';
      body.appendChild(wrap);
      body.appendChild(key);
    }
    function codePanel() {
      var p = el('div', 'mods-ws-code-panel');
      var url = st.link.url || 'https://www.snapmapplus.com/link';
      p.appendChild(el('div', 'mods-ws-code-head', st.link.opened
        ? 'Confirm this code in your browser'
        : 'Open the link below and enter this code'));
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
      p.appendChild(el('div', 'st-note', 'The code works for 10 minutes.'));
      var lr = el('div', 'mods-ws-link-row');
      lr.appendChild(el('span', 'st-mono mods-ws-link-url', url));
      if (env.copy) lr.appendChild(button('Copy link', 'st-btn small', function () {
        env.copy(url);
        env.toast('Copied the link.', 'ok');
      }, 'Copy the link page to the clipboard'));
      p.appendChild(lr);
      fkCtx = '';
      return p;
    }

    /* ---- Unsubscribe: maps that use this subscription */
    function mapList(maps) {
      var list = el('div', 'mods-ws-impact-list');
      maps.forEach(function (m) {
        var row = el('div', 'mods-ws-impact-row');
        row.appendChild(el('span', 'mods-ws-map-name', m.map));
        if (m.objects.length) {
          var objects = el('div', 'st-dot-meta');
          m.objects.forEach(function (o) { objects.appendChild(el('span', '', o)); });
          row.appendChild(objects);
        }
        list.appendChild(row);
      });
      return list;
    }
    function renderUnsubscribe(body, acts) {
      var c = st.confirm;
      if (!c) return;
      if (c.shadowed) body.appendChild(el('div', 'st-note', 'Your copy in mods will still be used.'));
      else if (c.maps.length) {
        body.appendChild(banner('warn', 'triangle-alert', UNSUBSCRIBE_LINE));
        body.appendChild(mapList(c.maps));
      } else body.appendChild(el('div', 'st-note', 'None of your maps place objects of ' + c.name + '.'));
      fkCtx = 'unsub';
      acts.appendChild(button('Cancel', 'st-btn', cancelUnsubscribe));
      acts.appendChild(button('Unsubscribe', 'st-btn danger-solid', function () { send('unsubscribe', [c.id]); },
        'Unsubscribe from ' + c.name + ' on every computer linked to your account'));
      fkCtx = '';
    }

    /* ---- Publish / Publish update: flat form + optional screenshots strip (up to 8) */
    function renderScreenshotsField(host, unlinked) {
      var disabled = !!st.busy || !!unlinked || waitingForListing();
      var f = el('div', 'settings-group-card mods-ws-field mods-ws-media');
      var row = el('div', 'mods-ws-field-head');
      row.appendChild(el('span', 'mods-ws-label', 'Screenshots'));
      row.appendChild(el('span', 'mods-ws-opt', '(optional)'));
      f.appendChild(row);

      if (waitingForListing()) f.appendChild(el('div', 'st-note', 'Loading existing Workshop screenshots...'));
      else if (ownedRelease(st.publishMod.salt) && st.draft.checked && !st.draft.mediaLoaded)
        f.appendChild(el('div', 'st-note', 'Existing screenshots could not be loaded. New images will be appended.'));
      var cover = st.pubImages[0];
      var coverUrl = cover && (cover.url || cover.dataUrl);
      var layout = f.appendChild(el('div', 'mods-pub-media-layout'));
      if (coverUrl) {
        var frame = layout.appendChild(el('div', 'mods-pub-cover-frame'));
        var preview = el('img', 'mods-pub-cover');
        preview.src = coverUrl;
        preview.alt = 'Workshop cover';
        frame.appendChild(preview);
        frame.appendChild(el('span', 'st-pill solid mods-ws-shot-cap', 'Cover'));
      }
      var strip = el('div', 'mods-ws-shots');
      strip.setAttribute('role', 'group');
      strip.setAttribute('aria-label', 'Screenshots');
      st.pubImages.forEach(function (img, idx) {
        var slot = el('div', 'mods-ws-shot-slot');
        var box = el('div', 'mods-ws-shot');
        var pick = el('button', 'mods-ws-shot-pick');
        pick.type = 'button';
        pick.disabled = disabled;
        pick.title = idx === 0 ? 'Workshop cover: ' + img.name : 'Set ' + img.name + ' as Workshop cover';
        if (idx === 0) pick.setAttribute('aria-current', 'true');
        pick.setAttribute('aria-label', pick.title);
        pick.setAttribute('data-fk', 'shot:' + idx);
        if (img.url || img.dataUrl) {
          var im = el('img');
          im.src = img.url || img.dataUrl;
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
          st.focusKey = 'shot:0';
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
          st.focusKey = idx < st.pubImages.length ? 'shot:' + idx : 'shot:add';
          render();
        });
        box.appendChild(del);
        slot.appendChild(box);
        if (idx === 0 && !coverUrl) slot.appendChild(el('span', 'st-pill accent mods-ws-shot-cap', 'Cover'));
        strip.appendChild(slot);
      });

      if (st.pubImages.length < MAX_IMAGES) {
        var add = el('button', 'btn mods-ws-shot-add', 'Add screenshots');
        add.appendChild(icon('plus'));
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

      layout.appendChild(strip);
      f.appendChild(el('div', 'st-note', 'Up to 8 PNG, JPEG or WebP images, 4 MB each. Select an image to make it the cover.'));
      host.appendChild(f);
    }
    function publishStageText(p) {
      if (!p) return 'Publishing to the Workshop...';
      if (p.stage === 'packaging') return 'Packaging mod...';
      if (p.stage === 'checking') return 'Checking files...';
      if (p.stage === 'uploading') return p.totalFiles > 0 ? 'Uploading files (' + p.doneFiles + ' / ' + p.totalFiles + ')...' : 'Uploading files...';
      if (p.stage === 'screenshots') return p.mediaTotal > 0 ? 'Uploading screenshots (' + p.mediaDone + ' / ' + p.mediaTotal + ')...' : 'Uploading screenshots...';
      if (p.stage === 'finalizing') return 'Finishing publish...';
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
    /* Do not queue an update with empty fields while their published values are in flight. */
    function waitingForListing() {
      var d = st.draft;
      return !!(d && !d.checked && ownedRelease(st.publishMod.salt));
    }
    function requestListing() {
      var m = st.publishMod, draft = st.draft;
      if (!st.open || st.page !== 'publish' || !m || !draft || draft.requested || !ownedRelease(m.salt)) return;
      draft.requested = true;
      send('detail', [m.salt], true, draft);
    }
    function publishField(body, id, label, note) {
      var field = el('div', 'mods-ws-field');
      var head = el('div', 'mods-ws-field-head');
      var title = el('label', 'mods-ws-label', label);
      title.setAttribute('for', id);
      head.appendChild(title);
      if (note) head.appendChild(note);
      field.appendChild(head);
      body.appendChild(field);
      return field;
    }
    function publishTags(body, draft, disabled, onChange) {
      var count = el('span', 'mods-ws-count');
      var field = publishField(body, 'modsWorkshopTags', 'Tags', count);
      var edit = el('div', 'mods-ws-tag-edit');
      var selected = el('div', 'mods-ws-tags');
      var input = el('input');
      input.type = 'text';
      input.id = 'modsWorkshopTags';
      input.setAttribute('data-fk', 'publish:tags');
      input.value = draft.tagInput;
      input.disabled = disabled;
      var choices = el('div', 'mods-ws-tags mods-ws-choices');
      var error = el('div', 'mods-ws-tag-error');
      error.setAttribute('role', 'alert');
      function notifyChange() { if (onChange) onChange(); }
      function toggle(tag) {
        var i = draft.tags.indexOf(tag);
        if (i >= 0) draft.tags.splice(i, 1);
        else if (draft.tags.length < MAX_TAGS) draft.tags.push(tag);
        draft.editedTags = true;
        draft.tagError = '';
        paint();
        notifyChange();
      }
      function paint() {
        clear(selected);
        count.textContent = draft.tags.length + ' / ' + MAX_TAGS;
        var full = draft.tags.length >= MAX_TAGS;
        draft.tags.forEach(function (tag) {
          var chip = el('span', 'mods-ws-tag');
          chip.appendChild(el('span', '', tag));
          var remove = iconButton('x', 'mods-ws-untag', function () {
            toggle(tag);
            input.focus();
          }, 'Remove tag ' + tag, 'untag:' + tag);
          remove.disabled = disabled;
          chip.appendChild(remove);
          selected.appendChild(chip);
        });
        input.placeholder = draft.tags.length ? '' : 'Type a tag and press Enter';
        input.readOnly = full && !input.value;
        error.textContent = draft.tagError;
        Array.prototype.forEach.call(choices.children, function (choice) {
          var on = draft.tags.indexOf(choice.textContent) >= 0;
          choice.setAttribute('aria-pressed', String(on));
          choice.disabled = disabled || (!on && full);
        });
      }
      function commitTag() {
        if (!input.value.trim()) return true;
        var tag = tagSlug(input.value);
        if (!tag || (draft.tags.length >= MAX_TAGS && draft.tags.indexOf(tag) < 0)) {
          draft.tagError = !tag ? 'Use 1 to 32 letters, numbers or hyphens. Start with a letter or number.' : 'Remove a tag to add another.';
          error.textContent = draft.tagError;
          input.focus();
          return false;
        }
        draft.tagInput = input.value = '';
        draft.tagError = '';
        if (draft.tags.indexOf(tag) < 0) toggle(tag);
        else { paint(); notifyChange(); }
        return true;
      }
      input.addEventListener('input', function () {
        draft.tagInput = input.value;
        draft.editedTags = true;
        error.textContent = draft.tagError = '';
        notifyChange();
      });
      input.addEventListener('keydown', function (e) {
        if (e.isComposing) return;
        if (e.key === 'Enter' || e.key === ',') { e.preventDefault(); commitTag(); }
        else if (e.key === 'Backspace' && !input.value && draft.tags.length) {
          e.preventDefault();
          toggle(draft.tags[draft.tags.length - 1]);
        }
      });
      CATEGORIES.forEach(function (tag) {
        var pick = el('button', 'mods-ws-tag', tag);
        pick.type = 'button';
        pick.setAttribute('data-fk', 'pick:' + tag);
        pick.addEventListener('click', function () { toggle(tag); });
        choices.appendChild(pick);
      });
      edit.appendChild(selected);
      edit.appendChild(input);
      field.appendChild(edit);
      field.appendChild(choices);
      field.appendChild(error);
      paint();
      return commitTag;
    }
    function galleryChanged(draft) {
      if (!draft.mediaLoaded) return st.pubImages.length > 0;
      if (st.pubImages.length !== draft.baseMediaKeys.length) return true;
      return st.pubImages.some(function (img, i) {
        return img.kind !== 'remote' || img.key !== draft.baseMediaKeys[i];
      });
    }
    function draftHasChanges(draft, release) {
      if (!release || !draft || !draft.listingLoaded) return true;
      if (draft.filesChanged) return true;
      if (draft.name.trim() !== draft.baseName) return true;
      if (draft.description.replace(/\r\n?/g, '\n') !== draft.baseDescription) return true;
      if (draft.tagInput.trim() || tagsSignature(draft.tags) !== tagsSignature(draft.baseTags)) return true;
      return galleryChanged(draft);
    }
    function renderPublish(body, acts) {
      var m = st.publishMod, draft = st.draft;
      if (!m || !draft) return;
      var release = ownedRelease(m.salt);
      var unlinked = st.known && !st.list.linked;
      var publishing = st.busy === 'publish' || !!(st.pubProgress && st.pubProgress.active);
      var disabled = !!st.busy || publishing;
      if (unlinked) {
        var nl = banner('warn', 'triangle-alert', 'This PC is not linked to your Workshop account yet.');
        nl.className += ' mods-ws-unlinked';
        nl.appendChild(button('Link this PC', 'st-btn small', function () { go('account'); }));
        body.appendChild(nl);
      }
      var listing = el('section', 'settings-group-card mods-pub-listing');
      listing.appendChild(el('h3', 'mods-ws-key-title', 'Listing details'));
      body.appendChild(listing);
      var name = el('input');
      name.type = 'text';
      name.id = 'modsWorkshopName';
      name.setAttribute('data-fk', 'publish:name');
      name.value = draft.name;
      name.required = true;
      name.maxLength = 100;
      name.disabled = disabled;
      var nameLimit = el('span', 'mods-ws-count');
      publishField(listing, name.id, 'Name', nameLimit).appendChild(name);
      var desc = el('textarea');
      desc.id = 'modsWorkshopDescription';
      desc.setAttribute('data-fk', 'publish:description');
      desc.value = draft.description;
      desc.maxLength = 500;
      desc.rows = 3;
      desc.disabled = disabled;
      desc.placeholder = 'Describe what this mod adds to a map.';
      var counter = el('span', 'mods-ws-count');
      publishField(listing, desc.id, 'Description', counter).appendChild(desc);
      var pubBtn = null;
      function validate() {
        nameLimit.textContent = draft.name.length > 100 ? 'Shorten the name to 100 characters.' : '';
        name.setAttribute('aria-invalid', draft.name.length > 100 ? 'true' : 'false');
        counter.textContent = draft.description.length + ' / 500';
        desc.setAttribute('aria-invalid', draft.description.length > 500 ? 'true' : 'false');
        if (!pubBtn) return;
        var waiting = waitingForListing();
        var invalid = !draft.name.trim() || draft.name.length > 100 || draft.description.length > 500;
        var unchanged = !!release && !waiting && !draftHasChanges(draft, release);
        pubBtn.disabled = disabled || unlinked || waiting || invalid || unchanged;
        pubBtn.title = (!disabled && !unlinked && !waiting && !invalid && unchanged) ? 'No changes to publish' : '';
      }
      var commitTag = publishTags(listing, draft, disabled, validate);
      renderScreenshotsField(body, unlinked || disabled);
      fkCtx = 'publish';
      acts.appendChild(button('Cancel', 'st-btn', close));
      pubBtn = button(release ? 'Publish update' : 'Publish to the Workshop', 'st-btn primary', function () {
        if (!commitTag()) return;
        // A files-only update must not replay a stale gallery over a later website edit.
        var paths = [];
        if (galleryChanged(draft)) {
          paths = st.pubImages.map(function (img) { return img.kind === 'remote' ? 'remote:' + img.key : img.path; });
          if (draft.mediaLoaded) paths.unshift('@media');
        }
        st.publishTargetKey = m.key;
        st.pubProgress = {active: true, stage: 'packaging', doneBytes: 0, totalBytes: 0,
                          doneFiles: 0, totalFiles: 0, mediaDone: 0, mediaTotal: paths.length, label: ''};
        if (!send('publish', [m.key, '', '', '@listing', draft.name.trim(), draft.description, draft.tags.join(',')].concat(paths))) {
          st.pubProgress = null;
          st.publishTargetKey = '';
        }
      });
      name.addEventListener('input', function () { draft.name = name.value; draft.editedName = true; validate(); });
      desc.addEventListener('input', function () {
        draft.description = desc.value;
        draft.editedDescription = true;
        validate();
      });
      validate();
      acts.appendChild(pubBtn);
      fkCtx = '';
    }

    function subById(id) {
      for (var i = 0; i < st.list.subs.length; i++) if (st.list.subs[i].id === id) return st.list.subs[i];
      return null;
    }
    function ownedRelease(salt) { var k = str(salt).toLowerCase(); return st.list.owned[k] || 0; }
    function updatesReady() {
      return st.list.subs.some(function (s) { return s.updateAvailable; });
    }

    function onImagesPicked(d) {
      if (!d || typeof d !== 'object') return;
      if (!st.open || st.page !== 'publish') return;
      if (d.cancelled) return;
      if (!d.ok) {
        if (d.message) { st.status = str(d.message); st.tone = 'err'; st.errVerb = 'images'; render(); }
        return;
      }
      if (st.errVerb === 'images') { st.status = ''; st.tone = ''; st.errVerb = ''; }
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
        if (r.coverId) {
          var detail = ok && data.detail && normDetail(data, st.storeOrigin);
          if (detail && detail.id === r.coverId) {
            var cover = detail.cover || (detail.media[0] && detail.media[0].url);
            if (cover) {
              st.covers[r.coverId] = cover;
              if (st.bodyEl && st.page === 'subscribed') {
                var rows = st.bodyEl.querySelectorAll('.mods-ws-row');
                for (var i = 0; i < rows.length; i++) if (rows[i].getAttribute('data-id') === r.coverId) {
                  var plate = rows[i].querySelector('.mods-ws-thumb-btn');
                  clear(plate); coverImage(plate, cover);
                }
              }
            }
          }
          readVisibleCover(st.bodyEl);
          return true;
        }
        if (r.draft) {
          // Never let an old request or a new poll overwrite work in progress.
          var draft = r.draft;
          if (st.open && st.page === 'publish' && draft === st.draft && st.busy !== 'publish') {
            var listing = ok && data.detail && normDetail(data, st.storeOrigin);
            draft.checked = true;
            if (listing && listing.id === st.publishMod.salt) {
              draft.listingLoaded = true;
              // The backend omits filesChanged if it could not compare the release units.
              draft.filesChanged = data.filesChanged !== false;
              draft.baseName = str(listing.name).trim();
              draft.baseDescription = str(listing.summary).replace(/\r\n?/g, '\n');
              draft.baseTags = listing.tags.slice();
              draft.baseMediaKeys = [];
              if (Array.isArray(data.detail.media) && listing.media.length <= MAX_IMAGES &&
                  listing.media.length === data.detail.media.length && listing.media.every(function (m) { return !!m.key; })) {
                draft.mediaLoaded = true;
                draft.baseMediaKeys = listing.media.map(function (m) { return m.key; });
                st.pubImages = listing.media.map(function (m) {
                  return {kind: 'remote', key: m.key, url: mediaUrl(m.url, st.storeOrigin), name: m.key.split('/').pop()};
                }).concat(st.pubImages).slice(0, MAX_IMAGES);
              }
              // Website edits, including cleared fields, supersede the local defaults.
              // Keep anything the author already typed while the detail read was pending.
              if (!draft.editedName && data.detail.name) draft.name = draft.baseName;
              if (!draft.editedDescription && has(data.detail, 'summary')) draft.description = draft.baseDescription;
              if (!draft.editedTags && Array.isArray(data.detail.tags)) draft.tags = draft.baseTags.slice();
            }
            render();
          }
          return true;
        }
        if (has(data, 'subs')) {
          st.list = normList(data);
          st.known = true;
          requestListing();
          st.listFailed = false;
          st.listErr = '';
          syncDlPoll();
          if (st.tone === 'err' && (st.errVerb === 'list' || st.errVerb === 'sync')) { st.status = ''; st.tone = ''; st.errVerb = ''; }
          if (env.changed) env.changed();
        }
        else if (has(data, 'browse')) {
          st.browse = normBrowse(data);
          cacheCovers(st.browse);
          st.browseFailed = false;
          st.browseErr = '';
          if (st.tone === 'err' && st.errVerb === 'browse') { st.status = ''; st.tone = ''; st.errVerb = ''; }
        }
        else if (has(data, 'detail')) {
          if (st.page === 'detail') {
            var det = normDetail(data, st.storeOrigin);
            st.covers[det.id] = det.cover || (det.media[0] && det.media[0].url);
            if (!st.detailId || det.id === st.detailId) { st.detail = det; st.detailFailed = false; }
          }
        }
        else if (data.linked === true) { stopPoll(); st.link = null; st.list.linked = true; refreshList(); }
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
        else if (!ok && message && st.open) { st.status = message; st.tone = 'err'; st.errVerb = r.verb; }
        render();
        return true;
      }
      if (verb === 'browse') {
        if (ok) {
          st.browseFailed = false;
          st.browseErr = '';
          var page = normBrowse(data);
          cacheCovers(page);
          var parts = str(r.m.arg).split('\t');
          if (parts[2] && st.browse) {
            var seen = {};
            var merged = [];
            st.browse.mods.concat(page.mods).forEach(function (m) {
              if (!seen[m.id]) { seen[m.id] = true; merged.push(m); }
            });
            st.browse = {mods: merged, cursor: page.cursor, total: page.total !== null ? page.total : st.browse.total};
          } else st.browse = page;
        } else if (!st.browse) {
          st.browseFailed = true;
          st.browseErr = message || 'Could not read the Workshop.';
        }
      }
      else if (verb === 'sync') {
        if (ok) {
          /* The busy indicator already said we were checking. The refreshed
             rows show the outcome, so no stale progress line. */
          message = '';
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
          message = '';
          st.link = {code: str(data.code), url: str(data.url), opened: data.opened !== false};
          startPoll(num(data.interval) || 5);
        }
      } else if (verb === 'unsubscribePreview') {
        if (ok) {
          var wasOpen = st.open;
          st.confirmFrom = !wasOpen ? 'external' : (st.page === 'detail' ? 'detail' : 'subscribed');
          st.focusKey = 'unsub|Cancel';
          st.confirm = normPreview(data);
          st.page = 'unsubscribe';
          if (!wasOpen) open('unsubscribe');
        }
      } else if (verb === 'publish') {
        st.pubProgress = null;
        var finishedKey = st.publishTargetKey;
        st.publishTargetKey = '';
        if (ok) {
          if (!st.publishMod || !finishedKey || st.publishMod.key === finishedKey) {
            st.publishMod = null;
            st.draft = null;
            st.pubImages = [];
            if (st.page === 'publish') st.page = 'subscribed';
          }
        }
      } else if (ok && verb === 'update') {
        startSyncPoll(10, r.m.arg.split('\t')[1]);
      } else if (ok && verb === 'unsubscribe' && st.page === 'unsubscribe') {
        st.confirm = null;
        if (st.confirmFrom === 'external') close();
        else st.page = st.confirmFrom;
      }
      st.status = message;
      st.tone = ok ? (message ? 'ok' : '') : 'err';
      st.errVerb = ok ? '' : verb;
      /* The open window owns feedback. Only toast when closed. */
      if (message && verb !== 'browse' && !st.open) env.toast(message, ok ? 'ok' : 'err');
      if (d.applyPending) env.toast('The game has not taken the change yet; press Refresh to bring it in.', 'warn');
      if (ok && CHANGE_VERBS.indexOf(verb) >= 0) refreshList();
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
        if (closeFilterMenu(true)) return;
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
        if (t && byId('modsWorkshopModal').contains(t) && !t.isContentEditable &&
            tag !== 'INPUT' && tag !== 'TEXTAREA' && tag !== 'SELECT') {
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
          if (st.filterOpen && (!e.target || !e.target.closest || !e.target.closest('.mods-ws-filter'))) {
            closeFilterMenu(false);
          }
          if (e.target === ov) close();
        });
      }
      if (doc.defaultView) doc.defaultView.addEventListener('resize', function () { closeRowMenus(false); closeFilterMenu(false); });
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
        st.draft = {name: str(mod.rawName).trim() || str(mod.name) || mod.key, description: str(mod.description),
                    tags: normTags(mod.tags), tagInput: '', tagError: '', requested: false,
                    listingLoaded: false, filesChanged: false, baseName: '', baseDescription: '',
                    baseTags: [], baseMediaKeys: []};
        st.pubImages = [];
        st.pubProgress = null;
        open('publish', opener);
        requestListing();
      },
      subscribe: function (id, name) { return send('subscribe', [id, name]); },
      unsubscribe: function (id, opener) {
        if (opener !== undefined && !st.open) st.opener = opener;
        return send('unsubscribePreview', [str(id).toLowerCase()]);
      },
      subscriptions: function () { return st.list.subs.slice(); },
      ownedRelease: ownedRelease,
      updatesReady: updatesReady,
      publishedLines: function () { return st.list.published.map(publishedText); },
      subscribed: function (id) { return !!subById(str(id).toLowerCase()); },
      republishText: REPUBLISH_TEXT,
      linkState: function () { return {known: st.known, linked: st.list.linked, linking: !!(st.link && st.link.code)}; },
      state: function () { return {open: st.open, page: st.page, list: st.list, known: st.known, busy: st.busy,
                                   browse: st.browse, detail: st.detail, detailIdx: st.detailIdx,
                                   link: st.link, confirm: st.confirm, pubImages: st.pubImages.slice(),
                                   pubProgress: st.pubProgress, publishMod: st.publishMod, draft: st.draft,
                                   listFailed: st.listFailed, browseFailed: st.browseFailed,
                                   query: st.query, tags: st.tags.slice(), sort: st.sort, filterOpen: st.filterOpen,
                                   openMenuId: st.openMenuId, status: st.status, tone: st.tone,
                                   pending: pending ? pending.verb : '', queued: queue.length}; }
    };
  }

  return {create: create, request: request, normList: normList, normBrowse: normBrowse, normDetail: normDetail,
          normPreview: normPreview, publishedText: publishedText, releaseText: releaseText, mediaUrl: mediaUrl,
          isWorkshopAction: isWorkshopAction, verbOf: verbOf, REPUBLISH_TEXT: REPUBLISH_TEXT, MAX_IMAGES: MAX_IMAGES};
})();
if (typeof module !== 'undefined' && module.exports) module.exports = modsWorkshop;
