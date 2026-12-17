R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: texts to read, answers in words, blanks to fill, and what is not in the course.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
'use strict';
(function (root) {
  const W = root.Widgets, esc = root.Tex.escape, { element, lockAll, verdict, unfinished, number, line, still, NONE } = W;
  const LINE = 24;      // (the height of a line of a passage: .passage-text in the style sheet)

  // --- passage. Its marks: {{ }} around what a passage-ref speaks of, [[1]] where question 1 belongs, ((A)) a letter in a circle, [1] the number of a sentence, ^ a
  // footnote. They become characters that no text has, and after the Markdown is read those become elements.
  function marked(text, notes) {
    return String(text || '').split(/(\$(?:\\[^]|[^$\\])*\$)/).map((piece, i) => (i % 2 ? piece : piece
      .replace(/"([^"\n]*)"/g, '“$1”').replace(/\{\{/g, '').replace(/\}\}/g, '').replace(/\[\[(\w+)\]\]/g, '$1').replace(/\(\((\w+)\)\)/g, '$1').replace(/\[(\d+)\]/g, '$1')
      .replace(/\\?\^/g, () => { ++notes.count; return ''; }))).join('');
  }
  function dress(body, notes, refs) {
    const open = [];
    let note = 0;
    const visit = (node) => {
      if (node.nodeType !== 3) { Array.from(node.childNodes).forEach(visit); return; }
      const text = node.data;
      if (!/[-]/.test(text)) return;
      const out = document.createDocumentFragment();
      for (const piece of text.split(/(\w+|\w+|\d+|[])/)) {
        const c = piece.charCodeAt(0), name = piece.slice(1, -1);
        if (!piece) continue;
        if (c === 0xE000) { const e = element('span', 'ref-mark', '​'); open.push({ from: e }); refs.push(open[open.length - 1]); out.appendChild(e); }
        else if (c === 0xE001) { const e = element('span', 'ref-mark', '​'), r = open.pop(); if (r) r.to = e; out.appendChild(e); }
        else if (c === 0xE002) { const e = element('span', 'question-mark', esc(name)); e.setAttribute('aria-label', 'Marker for question ' + name); out.appendChild(e); }
        else if (c === 0xE004) { const e = element('span', 'circle-mark', esc(name)); e.setAttribute('aria-label', 'Circle marker ' + name); out.appendChild(e); }
        else if (c === 0xE006) { const e = element('span', 'sentence-mark', '[' + esc(name) + ']'); e.setAttribute('aria-label', 'Sentence ' + name); out.appendChild(e); }
        else if (c === 0xE008) { ++note; out.appendChild(element('sup', '', notes.count > 1 ? String(note) : '*')); }
        else out.appendChild(document.createTextNode(piece));
      }
      node.parentNode.replaceChild(out, node);
    };
    visit(body);
  }
  function passage(host, o, ctx) {
    const box = element('div', 'passage'), row = element('div', 'passage-row'), gutter = element('div', 'passage-lines'), body = element('div', 'passage-text'), refs = [], notes = { count: 0 };
    if (o.passageTitle) box.appendChild(element('div', 'title', line(o.passageTitle, ctx)));
    const text = marked(o.passageText, notes), numbered = o.showLineNumbers !== false;
    ctx.fill(body, { content: text });
    dress(body, notes, refs);
    gutter.setAttribute('aria-hidden', 'true');
    if (numbered) row.appendChild(gutter);
    row.appendChild(body);
    box.appendChild(row);
    if (o.footnotes) { const f = element('div', 'note footnotes'), n = { count: 0 }; ctx.fill(f, { content: marked(o.footnotes, n) }); dress(f, { count: Math.max(n.count, notes.count) }, []); box.appendChild(f); }
    host.appendChild(box);
    const all = ctx.shared.parts.passages = ctx.shared.parts.passages || [], mine = all.length;      // (the lines are counted on from one passage to the next)
    const count = () => Math.max(1, Math.round(body.offsetHeight / LINE)), before = () => all.slice(0, mine).reduce((n, p) => n + p.count(), 0);
    const self = {
      lock() {}, score: () => NONE, count,
      // The lines that the n-th marked part is on: [first, last], or null.
      lines(n) {
        const r = refs[n - 1];
        if (!r || !r.to) return null;
        const top = body.getBoundingClientRect().top, at = (e) => { const b = e.getBoundingClientRect(); return Math.min(count(), Math.max(1, Math.floor((b.top + b.height / 2 - top) / LINE) + 1)) + before(); };
        return [at(r.from), at(r.to)];
      },
    };
    all.push(self);
    const draw = () => {
      if (!numbered) return;
      const n = count(), from = before();
      let s = '';
      for (let i = 1; i <= n && i < 2000; ++i) s += '<span>' + (from + i === 4 ? 'Line' : (from + i) % 5 ? '' : from + i) + '</span>';
      gutter.innerHTML = s;
    };
    requestAnimationFrame(draw);
    window.addEventListener('resize', draw);
    return self;
  }
  function passageRef(host, o, ctx) {
    const said = element('span', 'passage-ref'), n = number(o.passageNumber, 1), summary = String(o.summaryText || '').trim();
    const draw = () => {
      const p = ctx.shared.parts['passage ' + n], at = p && p.lines ? p.lines(number(o.referenceNumber, 1)) : null;
      said.innerHTML = (!at ? 'lines ?–?' : at[0] === at[1] ? 'line ' + at[0] : 'lines ' + at[0] + '–' + at[1]) + (summary ? ' (“' + line(summary, ctx) + '”)' : '');
    };
    host.appendChild(said);
    draw();
    requestAnimationFrame(draw);      // (the passage may come after this, and has no lines before it is laid out)
    window.addEventListener('resize', draw);
    return still;
  }
  function passageRefTarget(host, o, ctx) { host.appendChild(element('span', '', line(o.content || '', ctx))); return still; }

  // --- free-response: no program can say whether it is right.
  function freeResponse(host, o, ctx) {
    const box = element('div', 'free'), area = element('textarea', 'answer-long'), left = element('div', 'note'), most = number(o.characterLimit, 500), free = o.allowUnlimitedCharacters === true || o.allowUnlimitedCharacters === undefined && o.characterLimit === undefined;
    if (o.question) { const q = element('div'); ctx.fill(q, { content: o.question }); box.appendChild(q); area.setAttribute('aria-label', q.textContent.trim()); } else area.setAttribute('aria-label', 'Your answer');
    area.rows = 6;
    area.placeholder = o.placeholder || '';
    const draw = () => { left.textContent = free ? '' : area.value.length + ' / ' + most + ' characters'; left.classList.toggle('over', !free && area.value.length > most); };
    area.addEventListener('input', () => { draw(); ctx.changed(); });
    box.append(area, left);
    host.appendChild(box);
    draw();
    return { unchecked: true, lock: lockAll(host), score: () => (!area.value.trim() ? unfinished('Write your answer first.') : !free && area.value.length > most ? unfinished('Your answer is too long: at most ' + most + ' characters.') : NONE) };
  }

  // --- fill-in-the-blank: tiles that are put into the blanks of a text. A tile goes to the blank that was chosen, or to the first empty one; or it is dragged there.
  function fillBlanks(host, o, ctx) {
    const body = element('div'), bank = element('div', 'bank'), said = element('div', 'note'), tiles = (o.tiles || []).map((t) => ({ id: t.id, html: line(t.content || '', ctx), label: t.label || '', most: t.maxUses === 'unlimited' ? Infinity : Math.max(1, number(t.maxUses, 1)) }));
    const board = { blanks: [], chosen: null, locked: false };
    tiles.forEach((t) => { if (!t.label) t.label = element('div', '', t.html).textContent; });
    said.setAttribute('role', 'status');
    const uses = (t) => board.blanks.filter((b) => b.tile === t).length;
    const draw = () => {
      board.blanks.forEach((b, i) => {
        b.button.innerHTML = b.tile ? b.tile.html : '&nbsp;';
        b.button.classList.toggle('filled', Boolean(b.tile));
        b.button.setAttribute('aria-pressed', b === board.chosen ? 'true' : 'false');
        b.button.setAttribute('aria-label', 'Blank ' + (i + 1) + ': ' + (b.tile ? b.tile.label + '. Press to take it out.' : 'empty'));
      });
      tiles.forEach((t) => { const left = t.most - uses(t); t.button.hidden = left <= 0; t.left.textContent = t.most > 1 && left !== Infinity ? '×' + left : ''; t.button.setAttribute('aria-label', t.label + (t.most > 1 && left !== Infinity ? ', ' + left + ' left' : '')); });
    };
    const put = (t, blank) => {
      if (board.locked || (t.most !== 1 && uses(t) >= t.most && blank.tile !== t)) return;
      if (t.most === 1) board.blanks.forEach((b) => { if (b.tile === t) b.tile = null; });
      blank.tile = t;
      board.chosen = null;
      said.textContent = t.label + ' moved to blank ' + (board.blanks.indexOf(blank) + 1) + '.';
      const had = document.activeElement === t.button;
      draw();
      if (had && t.button.hidden) { const next = tiles.find((x) => !x.button.hidden); (next ? next.button : blank.button).focus(); }      // (what has the focus must not vanish)
      ctx.changed();
    };
    board.press = (b) => {
      if (board.locked) return;
      if (b.tile) { said.textContent = b.tile.label + ' taken out.'; b.tile = null; board.chosen = b; ctx.changed(); } else board.chosen = board.chosen === b ? null : b;
      draw();
    };
    board.draw = draw;
    const inner = ctx.fill(body, { content: o.content, widgets: o.widgets, images: o.images }, undefined, { board });
    bank.setAttribute('role', 'group');
    bank.setAttribute('aria-label', 'Choices');
    (o.randomize ? W.shuffle(tiles, ctx) : tiles).forEach((t) => {
      const b = t.button = element('button', 'card', '<span class="card-text">' + t.html + '</span>');
      t.left = element('span', 'uses');
      b.type = 'button';
      b.appendChild(t.left);
      let held = null, dropped = false;
      b.addEventListener('click', () => { if (dropped) { dropped = false; return; } const to = board.chosen || board.blanks.find((x) => !x.tile); if (to) put(t, to); else said.textContent = 'Every blank is filled. Press one to empty it.'; });
      b.addEventListener('pointerdown', (e) => { dropped = false; if (e.button || board.locked) return; held = { x: e.clientX, y: e.clientY, far: false }; b.setPointerCapture(e.pointerId); });
      b.addEventListener('pointermove', (e) => { if (!held) return; const dx = e.clientX - held.x, dy = e.clientY - held.y; if (Math.hypot(dx, dy) > 5) held.far = true; if (held.far) b.style.transform = 'translate(' + dx + 'px,' + dy + 'px)'; });
      const drop = (e) => {
        const was = held;
        held = null;
        b.style.transform = '';
        if (!was || !was.far) return;
        dropped = true;
        const to = board.blanks.find((k) => { const r = k.button.getBoundingClientRect(); return e.clientX >= r.left - 6 && e.clientX <= r.right + 6 && e.clientY >= r.top - 6 && e.clientY <= r.bottom + 6; });
        if (to) put(t, to);
      };
      b.addEventListener('pointerup', drop);
      b.addEventListener('pointercancel', () => { held = null; b.style.transform = ''; });
      bank.appendChild(b);
    });
    host.append(body, element('div', 'note', 'Choose a word for each blank:'), bank, said);
    draw();
    return { unsupported: inner.unsupported, lock(yes) { board.locked = yes; inner.lock(yes); lockAll(bank)(yes); }, score: () => { const s = inner.score(); return s.kind === 'unfinished' && !s.message ? unfinished('Fill every blank.') : s; } };
  }
  function blank(host, o, ctx) {
    const board = ctx.shared.board, button = element('button', 'blank' + (o.displayType === 'superscript' ? ' up' : o.displayType === 'subscript' ? ' down' : '')), self = { button, tile: null };
    if (!board) throw new Error('a blank without its tiles');
    button.type = 'button';
    button.addEventListener('click', () => board.press(self));
    host.appendChild(button);
    board.blanks.push(self);
    return { lock: lockAll(host), score: () => (self.tile ? verdict(self.tile.id === o.correctId) : unfinished()) };
  }

  // --- sequence: steps, each shown when the one before is right.
  function sequence(host, o, ctx) {
    const steps = (o.json || []).filter((s) => s && s.content), made = [];
    let locked = false;
    const show = () => {
      const at = made.length, box = element('div', 'group step'), head = element('div', 'note', 'Step ' + (at + 1) + ' of ' + steps.length), body = element('div');
      box.append(head, body);
      host.appendChild(box);
      const inner = ctx.fill(body, steps[at], () => { if (!locked && made[made.length - 1] === self) go(); ctx.changed(); }), self = { inner, head };
      made.push(self);
      go();
    };
    const go = () => {      // (a step without a question is done when it is seen)
      const last = made[made.length - 1], s = last.inner.score();
      if (last.done || (s.kind !== 'right' && s.kind !== 'none')) return;
      last.done = true;
      last.inner.lock(true);
      last.head.textContent += ' ✓';
      if (made.length < steps.length) show();
    };
    if (steps.length) show();
    return {
      get unsupported() { return made.some((m) => m.inner.unsupported); },
      lock(yes) { locked = yes; made.forEach((m) => m.inner.lock(yes || Boolean(m.done))); },
      score() {
        if (!steps.length || made.every((m) => m.done) && made.length === steps.length) return made.some((m) => m.inner.score().kind === 'right') ? verdict(true) : NONE;
        const s = made[made.length - 1].inner.score();
        return s.kind === 'wrong' ? s : unfinished(s.message || 'Answer every step first.');
      },
    };
  }

  // --- What is on the Internet and not in the course. Programs report to the question whether they were solved, so a question with one cannot be checked here;
  // simulations and videos only show something, and the rest of the question counts.
  const away = (host, text) => host.appendChild(element('span', 'missing', '[' + esc(text) + ']'));
  function video(host, o, ctx) {
    const here = ctx.file(o.location);
    if (here) { const v = element('video'); v.controls = true; v.src = here; v.setAttribute('aria-label', 'Video'); host.appendChild(v); }
    else away(host, 'A video on the Internet that is not part of this course' + (o.location ? ': ' + o.location : ''));
    return still;
  }
  function phet(host, o) { away(host, 'A simulation on the Internet that is not part of this course' + (o.description ? ': ' + o.description : o.url ? ': ' + o.url : '')); return still; }
  function python(host) { away(host, 'A Python program on the Internet that is not part of this course'); return still; }
  function program(host, o, ctx) {
    away(host, 'A program on the Internet that is not part of this course' + (ctx.counts ? '. It is what checks the answer, so this question cannot be answered here' : ''));
    return { lock() {}, score: () => NONE, unsupported: true };
  }
  function standin(host) { away(host, 'A part of this question that Khan Academy no longer uses'); return still; }

  Object.assign(W.kinds, { passage, 'passage-ref': passageRef, 'passage-ref-target': passageRefTarget, 'free-response': freeResponse, 'fill-in-the-blank': fillBlanks, blank, sequence, video, 'phet-simulation': phet, 'python-program': python, 'cs-program': program, iframe: program, 'deprecated-standin': standin });
  W.inline.push('passage-ref', 'passage-ref-target', 'blank');
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
