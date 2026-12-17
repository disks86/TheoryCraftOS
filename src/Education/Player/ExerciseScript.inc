R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: the page.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// The page has its state as JSON in <script id="state">: {title, items: [names], randomize, goal, needed, progress (0..1), complete, recent: [true, false, ...], seed}.
// Questions are files/<name>.json; the first answer to each is sent to /attempt as {item, correct, hinted}, and the answer is the new {progress, complete, recent}:
// what counts as mastered is decided by the program, not here.
'use strict';
(function () {
  const state = JSON.parse(document.getElementById('state').textContent), $ = (id) => document.getElementById(id), Tex = window.Tex;
  const element = (tag, name, html) => { const e = document.createElement(tag); if (name) e.className = name; if (html !== undefined) e.innerHTML = html; return e; };
  let seed = (Number(state.seed) || 1) >>> 0;
  const random = () => { seed = (seed * 1664525 + 1013904223) >>> 0; seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed / 4294967296; };

  // --- Pictures. The files of an exercise are under files/; a drawing of Khan Academy's is an SVG and a file with its labels.
  let files = 'files/';
  function local(url) {
    const m = /images\/([^?#]+)$/.exec(String(url || '').replace(/\\/g, '/'));
    return m ? files + 'images/' + m[1].split('/').map((p) => encodeURIComponent(decode(p))).join('/') : null;
  }
  const decode = (t) => { try { return decodeURIComponent(t); } catch (e) { return t; } };
  function picture(url, alt, sizes) {
    const graphie = /^web\+graphie:/.test(url || ''), path = local(String(url || '').replace(/^web\+graphie:/, ''));
    if (!path) return '<span class="missing">[A picture that is not part of the exercise' + (alt ? ': ' + Tex.escape(alt) : '') + ']</span>';
    const size = (sizes || {})[url], wide = size && size.width > 0 && size.height > 0 ? Math.min(1, 640 / size.width) : 0;
    const img = (src) => '<img src="' + Tex.escape(src) + '" alt="' + Tex.escape(alt || '') + '"' + (wide ? ' width="' + Math.round(size.width * wide) + '" height="' + Math.round(size.height * wide) + '"' : '') + '>';
    return graphie ? '<span class="graphie" data-labels="' + Tex.escape(path + '-data.json') + '">' + img(path + '.svg') + '</span>' : img(path);
  }
  function label(box) {
    const address = box.getAttribute('data-labels');
    box.removeAttribute('data-labels');
    fetch(address).then((r) => (r.ok ? r.text() : Promise.reject(new Error('none')))).then((text) => {
      const m = /^\s*svgData[^(]*\(([^]*)\)\s*;?\s*$/.exec(text), data = JSON.parse(m ? m[1] : text), x = (data.range || [])[0] || [0, 10], y = (data.range || [])[1] || [0, 10];
      (data.labels || []).forEach((l) => {
        const c = l.coordinates || [0, 0], s = element('span', 'plane-label at-' + String(l.alignment || 'center').replace(/[^a-z]/g, '-'), l.typesetAsMath ? Tex.html(String(l.content)) : Tex.escape(String(l.content)));
        s.style.left = (100 * (c[0] - x[0])) / (x[1] - x[0]) + '%';
        s.style.top = 100 - (100 * (c[1] - y[0])) / (y[1] - y[0]) + '%';
        const look = l.style || {};
        if (look.color) s.style.color = look.color;
        if (look['font-size']) s.style.fontSize = look['font-size'];
        box.appendChild(s);
      });
    }).catch(() => {});      // (a drawing without labels)
  }

  // --- A text with its widgets. Returns the widget that stands for them all: {score, lock, unsupported, reveal}.
  const packed = (url) => { const m = /^\$\{☣ LOCALPATH\}\/(.+)$/.exec(String(url || '')); return local(url) || (m ? files + m[1].split('/').map((p) => encodeURIComponent(decode(p))).join('/') : null); };
  function fill(host, part, changed, around) {
    const source = part || {}, widgets = [], missing = [], shared = around || { parts: {} };
    const marks = { image: (url, alt) => picture(url, alt, source.images), link: (url, html) => '<span class="link" title="' + Tex.escape(url) + '">' + html + '</span>' };      // (a link leads out of the library: its address can be read, not opened)
    const ctx = { marks, image: (url, alt) => picture(url, alt, source.images), changed: changed || (() => answered()), file: packed, random, shared, fill: (h, p, c, more) => fill(h, p, c || changed, more ? Object.assign({}, shared, more) : shared) };
    host.innerHTML = window.Markdown.html(source.content, marks);
    host.querySelectorAll('.widget').forEach((slot) => {
      const name = slot.getAttribute('data-widget'), widget = (source.widgets || {})[name], kind = widget && (widget.type || name.split(' ')[0]);
      slot.removeAttribute('data-widget');
      if (!widget) return;
      const make = window.Widgets.kinds[kind];
      let box = slot;
      if (make && window.Widgets.inline.indexOf(kind) < 0) { box = element('div', 'widget block w-' + kind); slot.replaceWith(box); } else slot.classList.add('w-' + kind);
      const counts = widget.graded !== false && !widget.static;
      if (!make) { if (counts) missing.push(kind); slot.innerHTML = '<span class="missing">[A part of this question that cannot be shown: ' + Tex.escape(kind) + ']</span>'; return; }
      try {
        const made = make(box, Object.assign({}, widget.options, { static: Boolean(widget.static || (widget.options || {}).static) }), Object.assign({}, ctx, { counts }));
        if (made.unsupported && counts) missing.push(kind);
        shared.parts[name] = made;
        widgets.push({ made, count: counts });
        if (widget.static) made.lock(true);
      } catch (error) {
        if (counts) missing.push(kind);
        box.innerHTML = '<span class="missing">[A part of this question that could not be read: ' + Tex.escape(kind) + ']</span>';
      }
    });
    host.querySelectorAll('.graphie[data-labels]').forEach(label);
    return {
      get unsupported() { return missing.length > 0; },
      // Is there an answer that can be checked? One that cannot?
      get checkable() { return widgets.some((w) => w.count && !w.made.unchecked && (w.made.checkable === undefined ? w.made.score().kind !== 'none' : w.made.checkable)); },
      get unchecked() { return widgets.some((w) => w.count && w.made.unchecked); },
      lock: (yes) => widgets.forEach((w) => w.made.lock(yes)),
      reveal: () => widgets.forEach((w) => w.made.reveal && w.made.reveal()),
      score() {
        const all = widgets.filter((w) => w.count).map((w) => w.made.score()).filter((s) => s.kind !== 'none');
        if (!all.length) return { kind: 'none' };
        return all.find((s) => s.kind === 'unfinished') || all.find((s) => s.kind === 'wrong') || { kind: 'right', message: (all.find((s) => s.message) || {}).message };
      },
    };
  }

  // A quiz is another page with the same questions (QuizScript.inc).
  window.Exercise = { fill, files: (path) => { files = path; } };
  if (state.quiz) return;

  // --- The run through the questions
  let order = [], item = null, question = null, hints = [], shown = 0, sent = false, done = false, busy = false;
  const dots = () => {
    $('goal').textContent = state.goal || '';
    const recent = (state.recent || []).slice(-Math.max(5, Math.min(12, state.needed || 5)));
    $('dots').innerHTML = recent.map((r) => '<span class="dot ' + (r ? 'yes' : 'no') + '">' + (r ? '✓' : '✗') + '</span>').join('') + '<span class="dot next"></span>';
    $('dots').setAttribute('aria-label', recent.length ? 'Your last answers: ' + recent.map((r) => (r ? 'right' : 'wrong')).join(', ') : 'No answers yet');
    const part = Math.round(Math.min(1, Math.max(0, state.progress || 0)) * 100);
    $('bar').style.width = part + '%';
    $('part').textContent = state.complete ? 'Mastered' : part + '%';
    document.body.classList.toggle('mastered', Boolean(state.complete));
  };
  const say = (kind, html) => { $('said').className = kind; $('said').innerHTML = html; };
  const sayText = (kind, text) => { $('said').className = kind; $('said').textContent = text; };
  function answered() { if (!done && $('said').className !== 'problem') say('', ''); $('check').disabled = busy || done; }
  function buttons() {
    const left = hints.length - shown;
    $('hint').hidden = !hints.length;
    $('hint').disabled = left <= 0;
    $('hint').textContent = left > 0 ? (shown ? 'Next hint' : 'Get a hint') + ' (' + left + ' left)' : 'No more hints';
    $('check').hidden = done;
    $('next').hidden = !(done || sent);
    $('next').className = done ? 'main' : '';
  }
  function send(correct) {
    if (sent) return;
    sent = true;
    const body = JSON.stringify({ item, correct: correct && !shown, hinted: shown > 0 });
    fetch('attempt', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body }).then((r) => (r.ok ? r.json() : Promise.reject(new Error('refused')))).then((answer) => {
      const was = state.complete;
      Object.assign(state, answer);
      dots();
      if (state.complete && !was) sayText('right', 'Correct! You have mastered this exercise.');
    }).catch(() => sayText('problem', 'This answer could not be saved. Your progress does not include it.'));
  }
  function next() {
    if (!order.length) {
      order = state.items.slice();
      if (state.randomize !== false) for (let i = order.length - 1; i > 0; --i) { const k = Math.floor(random() * (i + 1)); [order[i], order[k]] = [order[k], order[i]]; }
      if (order.length > 1 && order[0] === item) order.push(order.shift());
    }
    item = order.shift();
    open(item);
  }
  function open(name) {
    question = null; hints = []; shown = 0; sent = false; done = false; busy = true;
    say('', '');
    $('hints').innerHTML = '';
    buttons();
    $('check').disabled = true;
    fetch('files/' + encodeURIComponent(name) + '.json').then((r) => (r.ok ? r.json() : Promise.reject(new Error('missing')))).then((data) => {
      busy = false;
      hints = (data.hints || []).filter((h) => h && (h.content || '').trim());
      question = fill($('question'), data.question);
      const gradable = question.checkable;
      if (question.unsupported || !gradable) {
        sent = true;
        sayText('problem', question.unsupported ? 'This question has a part that cannot be shown here. It does not count: go on with the next one.' : question.unchecked ? 'No program can check this answer, so it does not count. Write it for yourself, then go on with the next question.' : 'This question has nothing to answer. Go on with the next one.');
      }
      buttons();
      $('check').hidden = !gradable || question.unsupported;
      $('check').disabled = false;
      window.scrollTo(0, 0);
      const first = $('question').querySelector('input.answer');
      if (first && gradable) first.focus({ preventScroll: true });
    }).catch(() => { busy = false; sent = true; $('question').innerHTML = ''; sayText('problem', 'This question could not be read. Go on with the next one.'); buttons(); $('check').hidden = true; });
  }
  function check() {
    if (!question || done || busy) return;
    const s = question.score();
    if (s.kind === 'unfinished') { sayText('wait', s.message || 'Answer every part of the question first.'); return; }
    if (s.kind === 'none') return;
    const right = s.kind === 'right', first = !sent;
    send(right);
    if (right) {
      done = true;
      question.lock(true);
      question.reveal();
      say('right', (first && !shown ? 'Correct!' : 'Correct! Only a first try without hints counts for the goal.') + (s.message ? ' ' + window.Markdown.inline(s.message, { image: () => '', link: (u, h) => h }) : ''));
      $('next').hidden = false;
      buttons();
      $('next').focus({ preventScroll: true });
    } else {
      say('wrong', 'Not quite. Try again' + (shown < hints.length ? ', or get a hint' : '') + '.' + (s.message ? ' ' + window.Markdown.inline(s.message, { image: () => '', link: (u, h) => h }) : ''));
      question.reveal();
      buttons();
    }
  }
  function hint() {
    if (shown >= hints.length) return;
    const h = hints[shown++], box = element('div', 'hint'), body = element('div', 'hint-text');
    if (h.replace) $('hints').innerHTML = '';
    box.append(element('div', 'hint-number', shown + ' / ' + hints.length), body);
    $('hints').appendChild(box);
    fill(body, h, () => {}).lock(true);
    if (!sent && !done) send(false);      // (help was asked for before an answer: this question does not count as right)
    buttons();
    if (box.scrollIntoView) box.scrollIntoView({ block: 'nearest' });
  }
  $('check').addEventListener('click', check);
  $('next').addEventListener('click', next);
  $('hint').addEventListener('click', hint);
  document.addEventListener('keydown', (e) => {
    const t = e.target, tag = t && t.tagName;
    if (e.key === 'Enter' && !e.defaultPrevented && tag === 'INPUT') { e.preventDefault(); check(); }
  });
  $('title').textContent = state.title || '';
  dots();
  if (state.items && state.items.length) next(); else { sayText('problem', 'This exercise has no questions.'); $('hint').hidden = $('check').hidden = $('next').hidden = true; }
})();
)PLAYER"
