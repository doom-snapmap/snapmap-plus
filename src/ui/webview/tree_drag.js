/* tree_drag.js -- dragging rows of a folder tree (Prefabs, Timelines) with pointer events. The window takes
 * no native drag: the WebView2 host refuses external drops, and that setting also withholds dragover and drop
 * from a drag the page starts itself. So a drag here is a press on a row, travel past a few pixels and a
 * release, hit-tested by the page. No page state: the tree says what a press drags (begin) and what a release
 * on a folder or the root list does (drop). Loaded into the WebView page and Node tests
 * (tests/tree_drag_test.js). Pure ASCII. */
var treeDrag = (function () {
  'use strict';

  var THRESHOLD = 4;      /* px of travel that turns a press into a drag; less is a click */
  var EDGE = 24;          /* px inside the list's top or bottom edge where a held drag scrolls it */
  var SCROLL_STEP = 12;   /* px per tick */
  var SCROLL_MS = 30;

  function passed(sx, sy, x, y) {
    var dx = x - sx, dy = y - sy;
    return dx * dx + dy * dy >= THRESHOLD * THRESHOLD;
  }

  /* Where a release over `el` lands: null outside the tree, the folder's name on a folder's head or one of
     its rows, '' (the root list) anywhere else in the tree. */
  function targetOf(tree, el) {
    if (!el || !tree.contains(el)) return null;
    var folder = el.closest ? el.closest('.pf-folder') : null;
    return folder && tree.contains(folder) ? (folder.getAttribute('data-folder-name') || '') : '';
  }

  /* What the list scrolls by while the pointer is held at height y: up near or above its top edge, down near
     or below its bottom edge, 0 between. */
  function scrollStep(top, bottom, y) {
    if (y < top + EDGE) return -SCROLL_STEP;
    if (y > bottom - EDGE) return SCROLL_STEP;
    return 0;
  }

  /* opts.rows: selector of the rows that drag. opts.ghost: the element that follows the pointer.
     opts.begin(row): called once the press has travelled; selects what the press drags and returns the
     ghost's text, or '' when there is nothing to move. opts.drop(folder): the release, '' for the root list.
     opts.doc / opts.win stand in for the page in tests. */
  function attach(tree, opts) {
    var doc = opts.doc || document, win = opts.win || window;
    var press = null;      /* {id, x, y, row} from a press on a row until its release */
    var active = false, lastX = 0, lastY = 0, timer = 0;

    function clearMarks() {
      var marked = tree.querySelectorAll('.drop-target');
      for (var i = 0; i < marked.length; i++) marked[i].classList.remove('drop-target');
      tree.classList.remove('drop-target-root');
    }
    /* Show where a release at (x, y) would land and return it. */
    function paint(x, y) {
      var el = doc.elementFromPoint(x, y), target = targetOf(tree, el);
      clearMarks();
      if (target === '') tree.classList.add('drop-target-root');
      else if (target) el.closest('.pf-folder').classList.add('drop-target');
      doc.body.classList.toggle('tree-drag-nowhere', target === null);
      opts.ghost.style.left = (x + 12) + 'px';
      opts.ghost.style.top = (y + 14) + 'px';
      return target;
    }
    function tick() {
      var box = tree.getBoundingClientRect(), step = scrollStep(box.top, box.bottom, lastY);
      if (!step) return;
      var before = tree.scrollTop;
      tree.scrollTop = before + step;
      if (tree.scrollTop !== before) paint(lastX, lastY);
    }
    function start(label) {
      active = true;
      try { tree.setPointerCapture(press.id); } catch (e) { /* the pointer is already gone; the release ends it */ }
      var sel = doc.getSelection ? doc.getSelection() : null;
      if (sel && sel.removeAllRanges) sel.removeAllRanges();
      var rows = tree.querySelectorAll('.selected');
      for (var i = 0; i < rows.length; i++) rows[i].classList.add('dragging');
      opts.ghost.textContent = label;
      opts.ghost.style.display = 'block';
      doc.body.classList.add('tree-dragging');
      doc.addEventListener('keydown', onKey, true);
      win.addEventListener('blur', abandon);
      timer = win.setInterval(tick, SCROLL_MS);
    }
    /* Ends the press. True when it was a drag. */
    function end() {
      var id = press ? press.id : null;
      doc.removeEventListener('pointermove', onMove, true);
      doc.removeEventListener('pointerup', onUp, true);
      doc.removeEventListener('pointercancel', onCancel, true);
      press = null;
      if (!active) return false;
      active = false;
      win.clearInterval(timer); timer = 0;
      doc.removeEventListener('keydown', onKey, true);
      win.removeEventListener('blur', abandon);
      try { tree.releasePointerCapture(id); } catch (e) { /* not held */ }
      var rows = tree.querySelectorAll('.dragging');
      for (var i = 0; i < rows.length; i++) rows[i].classList.remove('dragging');
      clearMarks();
      doc.body.classList.remove('tree-dragging');
      doc.body.classList.remove('tree-drag-nowhere');
      opts.ghost.style.display = 'none';
      return true;
    }
    /* The release of a drag is not also a click on whatever lies under it. */
    function swallowClick() {
      function eat(e) { e.stopPropagation(); e.preventDefault(); }
      doc.addEventListener('click', eat, true);
      win.setTimeout(function () { doc.removeEventListener('click', eat, true); }, 0);
    }
    /* A drag given up with the button still down (Escape, the window losing focus): the release that
       follows, when the page sees it, is not a click either. The next press starts clean. */
    function abandon() {
      if (!end()) return;
      function up() { off(); swallowClick(); }
      function off() { doc.removeEventListener('pointerup', up, true); doc.removeEventListener('pointerdown', off, true); }
      doc.addEventListener('pointerup', up, true);
      doc.addEventListener('pointerdown', off, true);
    }
    function onCancel(e) { if (press && e.pointerId === press.id) end(); }
    function onKey(e) {
      if (e.key !== 'Escape') return;
      e.preventDefault(); e.stopPropagation();
      abandon();
    }
    function onMove(e) {
      if (!press || e.pointerId !== press.id) return;
      /* A button let go where the page could not see it (outside the window) sends no release here: the
         next move without the button ends the press and moves nothing. */
      if (e.buttons === 0) { end(); return; }
      if (!active) {
        if (!passed(press.x, press.y, e.clientX, e.clientY)) return;
        var label = opts.begin(press.row);
        if (!label) { end(); return; }
        start(label);
      }
      lastX = e.clientX; lastY = e.clientY;
      paint(lastX, lastY);
    }
    function onUp(e) {
      if (!press || e.pointerId !== press.id) return;
      if (!active) { end(); return; }
      var target = targetOf(tree, doc.elementFromPoint(e.clientX, e.clientY));
      end();
      swallowClick();
      if (target !== null) opts.drop(target);
    }
    tree.addEventListener('pointerdown', function (e) {
      /* The primary button of a mouse or pen drags; a touch scrolls the list. */
      if (active || e.button !== 0 || e.pointerType === 'touch' || e.isPrimary === false) return;
      if (press) end();   /* a press whose release never arrived */
      var t = e.target, row = t && t.closest ? t.closest(opts.rows) : null;
      if (!row || !tree.contains(row) || t.closest('input')) return;   /* an inline rename field keeps its presses */
      press = {id: e.pointerId, x: e.clientX, y: e.clientY, row: row};
      doc.addEventListener('pointermove', onMove, true);
      doc.addEventListener('pointerup', onUp, true);
      doc.addEventListener('pointercancel', onCancel, true);
    });
    return {dragging: function () { return active; }};
  }

  return {attach: attach, passed: passed, targetOf: targetOf, scrollStep: scrollStep, THRESHOLD: THRESHOLD, EDGE: EDGE};
})();
if (typeof module !== 'undefined' && module.exports) module.exports = treeDrag;
