R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: the parts of a question that are answered.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// Each widget is a function (host element, options, ctx) that fills the element and returns {score(), lock(yes), unsupported}. score() gives
// {kind: 'right' | 'wrong' | 'unfinished' | 'none', message}; 'none' is a widget without an answer, and one with `unchecked` has an answer that no program can
// check. `unsupported` is a widget that counts and cannot be shown. ctx: {marks, image(url, alt), file(url), changed(), fill(host, content, changed, more), random(),
// counts (is this widget graded?), shared: {parts (what was made so far, by name), and the `more` of fill() for the widgets inside}}.
'use strict';
(function (root) {
  const esc = root.Tex.escape, G = root.Graphs, A = root.Algebra;
  const element = (tag, name, html) => { const e = document.createElement(tag); if (name) e.className = name; if (html !== undefined) e.innerHTML = html; return e; };
  const verdict = (yes) => ({ kind: yes ? 'right' : 'wrong' }), NONE = { kind: 'none' };
  const unfinished = (message) => ({ kind: 'unfinished', message: message || '' });
  const number = (x, other) => { const v = typeof x === 'number' ? x : parseFloat(x); return Number.isFinite(v) ? v : other; };
  const line = (text, ctx) => root.Markdown.inline(text, ctx.marks);
  let serial = 0;
  const shuffle = (list, ctx) => { const out = list.slice(); for (let i = out.length - 1; i > 0; --i) { const k = Math.floor(ctx.random() * (i + 1)); [out[i], out[k]] = [out[k], out[i]]; } return out; };
  const still = { lock() {}, score: () => NONE };

  function textBox(host, ctx, label, size) {
    const input = element('input', 'answer' + (size === 'small' ? ' small' : ''));
    input.type = 'text';
    input.autocomplete = 'off';
    input.spellcheck = false;
    input.setAttribute('aria-label', label || 'Your answer');
    input.addEventListener('input', ctx.changed);
    host.appendChild(input);
    return input;
  }
  const lockAll = (host) => (yes) => host.querySelectorAll('input,select,button,textarea').forEach((e) => { e.disabled = yes; });

  // --- Numbers
  const DEFAULT_FORMS = ['integer', 'decimal', 'proper', 'improper', 'mixed'];
  const TYPES = { number: DEFAULT_FORMS, decimal: ['decimal'], integer: ['integer'], rational: ['integer', 'proper', 'improper', 'mixed'], improper: ['integer', 'proper', 'improper'], mixed: ['integer', 'proper', 'mixed'], percent: DEFAULT_FORMS.concat(['percent']), pi: ['pi'] };
  function inputNumber(host, o, ctx) {
    const input = textBox(host, ctx, 'Your answer', o.size);
    const simplify = o.simplify === 'optional' || o.simplify === 'enforced' ? o.simplify : 'required';
    return { lock: lockAll(host), score: () => A.judgeNumber(input.value, { value: number(o.value, NaN), forms: TYPES[o.answerType] || DEFAULT_FORMS, simplify, error: o.inexact ? Math.abs(number(o.maxError, 0)) : 0 }) };
  }
  function numericInput(host, o, ctx) {
    const input = textBox(host, ctx, o.labelText, o.size);
    return {
      lock: lockAll(host),
      score() {
        let typed = input.value;
        if (o.coefficient) typed = typed.trim() === '' ? '1' : /^[-−]$/.test(typed.trim()) ? '-1' : typed;
        if (!typed.trim()) return unfinished();
        let first = null;
        for (const a of o.answers || []) {
          const asked = a.answerForms || [], forms = a.strict && asked.length ? asked : asked.concat(DEFAULT_FORMS.filter((f) => asked.indexOf(f) < 0));
          const simplify = a.status !== 'correct' ? 'optional' : a.simplify === 'optional' || a.simplify === 'enforced' ? a.simplify : 'required';
          const r = A.judgeNumber(typed, { value: number(a.value, NaN), forms, simplify, error: Math.abs(number(a.maxError, 0)) });
          if (r.kind === 'right') return a.status === 'correct' ? { kind: 'right', message: a.message } : a.status === 'ungraded' ? unfinished(a.message) : { kind: 'wrong', message: a.message };
          if (r.kind === 'unfinished' && !first) first = r;
        }
        return first || { kind: 'wrong' };
      },
    };
  }
  function expression(host, o, ctx) {
    const box = element('span', 'expression'), input = textBox(box, ctx, 'Your answer, an expression'), read = element('div', 'read');
    read.setAttribute('aria-live', 'polite');
    const names = o.functions || ['f', 'g', 'h'], keys = element('span', 'keys');
    const put = (before, after) => { const s = input.selectionStart === null ? input.value.length : input.selectionStart, e = input.selectionEnd === null ? s : input.selectionEnd; input.value = input.value.slice(0, s) + before + input.value.slice(s, e) + after + input.value.slice(e); input.focus(); input.setSelectionRange(s + before.length, s + before.length); draw(); ctx.changed(); };
    const sets = o.buttonSets || [], list = [['\\frac{a}{b}', '(', ')/()', 'Fraction'], ['x^n', '^', '', 'Power'], ['\\sqrt{x}', 'sqrt(', ')', 'Square root'], ['\\pi', 'pi', '', 'Pi']];
    if (sets.some((s) => /relations/.test(s))) list.push(['=', '=', '', 'Equal'], ['\\ne', '!=', '', 'Not equal'], ['<', '<', '', 'Less than'], ['>', '>', '', 'Greater than'], ['\\le', '<=', '', 'At most'], ['\\ge', '>=', '', 'At least']);
    if (sets.indexOf('trig') >= 0) ['sin', 'cos', 'tan'].forEach((f) => list.push(['\\' + f, f + '(', ')', f]));
    if (sets.indexOf('logarithms') >= 0) list.push(['\\log', 'log(', ')', 'Logarithm'], ['\\ln', 'ln(', ')', 'Natural logarithm'], ['\\log_b', 'log_(', ')()', 'Logarithm to a base']);
    list.forEach((k) => { const b = element('button', 'small key', root.Tex.html(k[0])); b.type = 'button'; b.title = k[3]; b.setAttribute('aria-label', k[3]); b.addEventListener('click', () => put(k[1], k[2])); keys.appendChild(b); });
    const draw = () => { const e = input.value.trim() ? A.parse(input.value, names) : null; read.innerHTML = e ? 'Read as ' + root.Tex.html(A.toTex(e)) : input.value.trim() ? 'This is not a complete expression yet.' : ''; };
    input.addEventListener('input', draw);
    box.append(keys, read);
    host.appendChild(box);
    return {
      lock: lockAll(host),
      score() {
        if (!input.value.trim()) return unfinished();
        const typed = A.parse(input.value, names);
        if (!typed) return unfinished('We could not understand your answer. Please check it for extra text or symbols.');
        let form = null;
        for (const a of o.answerForms || []) {
          const right = A.parse(a.value, names);
          if (!right) continue;
          const r = A.compare(typed, right, { form: a.form, simplify: a.simplify });
          if (r.kind === 'right') return a.considered === 'correct' ? verdict(true) : a.considered === 'wrong' ? verdict(false) : unfinished('Your answer is not in the form that is asked for.');
          if (r.kind === 'form' && !form) form = r;
        }
        return form ? unfinished(form.message) : verdict(false);
      },
    };
  }

  // --- Choices
  function radio(host, o, ctx) {
    const all = (o.choices || []).map((c, i) => ({ c, i })), several = Boolean(o.multipleSelect), name = 'choice' + ++serial;
    const none = all.filter((k) => k.c.isNoneOfTheAbove), rest = all.filter((k) => !k.c.isNoneOfTheAbove);
    const list = (o.randomize ? shuffle(rest, ctx) : rest).concat(none), correct = all.filter((k) => k.c.correct).length;
    const box = element('fieldset', 'choices'), say = several ? (o.countChoices ? 'Choose ' + correct + ' answers:' : 'Choose all answers that apply:') : 'Choose 1 answer:';
    box.appendChild(element('legend', '', say));
    const inputs = list.map((k, at) => {
      const row = element('label', 'choice'), input = element('input');
      input.type = several ? 'checkbox' : 'radio';
      input.name = name;
      input.addEventListener('change', () => { rows(); ctx.changed(); });
      row.append(input, element('span', 'letter', String.fromCharCode(65 + (at % 26))));
      const body = element('div', 'choice-text');
      if (k.c.isNoneOfTheAbove && !k.c.content) body.textContent = 'None of the above'; else ctx.fill(body, { content: k.c.content || '', images: o.images, widgets: k.c.widgets || o.widgets });
      row.appendChild(body);
      box.appendChild(row);
      return { input, k, row };
    });
    const rows = () => inputs.forEach((e) => e.row.classList.toggle('chosen', e.input.checked));
    host.appendChild(box);
    return {
      lock: lockAll(host),
      score() {
        const chosen = inputs.filter((e) => e.input.checked);
        if (!chosen.length) return unfinished();
        if (several && o.countChoices && chosen.length !== correct) return unfinished('Please choose the correct number of answers: ' + correct + '.');
        if (several && chosen.length > 1 && chosen.some((e) => e.k.c.isNoneOfTheAbove)) return unfinished('"None of the above" may not be chosen together with other answers.');
        return verdict(inputs.every((e) => Boolean(e.k.c.correct) === e.input.checked));
      },
      reveal() {      // (why a chosen answer is right or not, where the author says so)
        inputs.forEach((e) => { const why = e.k.c.rationale || e.k.c.clue; if (why && e.input.checked && !e.row.querySelector('.why')) { const w = element('div', 'why'); ctx.fill(w, { content: why }); e.row.querySelector('.choice-text').appendChild(w); } });
      },
    };
  }
  function dropdown(host, o, ctx) {
    const select = element('select');
    select.setAttribute('aria-label', o.ariaLabel || o.visibleLabel || 'Choose an answer');
    select.appendChild(new Option(o.placeholder || 'Choose', ''));
    (o.choices || []).forEach((c, i) => { const p = element('div', '', line(String(c.content || ''), ctx)); select.appendChild(new Option(p.textContent, String(i))); });
    select.addEventListener('change', ctx.changed);
    if (o.visibleLabel) host.appendChild(element('span', 'before', line(o.visibleLabel, ctx)));
    host.appendChild(select);
    return { lock: lockAll(host), score: () => (select.value === '' ? unfinished() : verdict(Boolean(o.choices[Number(select.value)].correct))) };
  }
  function categorizer(host, o, ctx) {
    const items = (o.items || []).map((c, i) => ({ c, i })), list = o.randomizeItems ? shuffle(items, ctx) : items, table = element('table', 'sorting');
    table.innerHTML = '<thead><tr><td></td>' + (o.categories || []).map((c) => '<th scope="col">' + line(c, ctx) + '</th>').join('') + '</tr></thead>';
    const body = element('tbody'), chosen = {}, id = ++serial;
    list.forEach((k) => {
      const row = element('tr', '', '<th scope="row">' + line(k.c, ctx) + '</th>'), head = row.firstChild.textContent;
      (o.categories || []).forEach((c, at) => { const cell = element('td'), input = element('input'); input.type = 'radio'; input.name = 'sort' + id + '-' + k.i; input.setAttribute('aria-label', head + ': ' + table.rows[0].cells[at + 1].textContent); input.addEventListener('change', () => { chosen[k.i] = at; ctx.changed(); }); cell.appendChild(input); row.appendChild(cell); });
      body.appendChild(row);
    });
    table.appendChild(body);
    host.appendChild(table);
    return { lock: lockAll(host), score: () => (items.some((k) => chosen[k.i] === undefined) ? unfinished('Choose a category for every row.') : verdict(items.every((k) => chosen[k.i] === (o.values || [])[k.i]))) };
  }
  function labelImage(host, o, ctx) {
    const w = number(o.imageWidth, 400), h = number(o.imageHeight, 300), k = Math.min(1, 560 / w), box = element('div', 'label-image', ctx.image(o.imageUrl, o.imageAlt));
    box.style.width = Math.round(w * k) + 'px';
    const im = box.querySelector('img');
    if (im) { im.width = Math.round(w * k); im.height = Math.round(h * k); }
    if (!o.hideChoicesFromInstructions && o.choices) host.appendChild(element('div', 'choices-line', 'Choices: ' + o.choices.map((c) => line(c, ctx)).join(', ')));
    host.appendChild(box);
    const list = element('div', 'markers'), answers = [];
    const plain = (o.choices || []).map((c) => element('div', '', line(c, ctx)).textContent);
    (o.markers || []).forEach((m, i) => {
      const dot = element('button', 'marker', String(i + 1)), row = element('div', 'marker-row'), chosen = new Set();
      dot.type = 'button';
      dot.style.left = number(m.x, 0) + '%';
      dot.style.top = number(m.y, 0) + '%';
      dot.title = element('div', '', line(m.label || '', ctx)).textContent;
      dot.setAttribute('aria-label', 'Place ' + (i + 1) + (dot.title ? ': ' + dot.title : ''));
      row.appendChild(element('span', 'marker-number', String(i + 1)));
      const done = () => { dot.classList.toggle('done', chosen.size > 0); ctx.changed(); };
      if (o.multipleAnswers) {
        (o.choices || []).forEach((c) => { const label = element('label', 'marker-choice'), input = element('input'); input.type = 'checkbox'; input.addEventListener('change', () => { if (input.checked) chosen.add(c); else chosen.delete(c); done(); }); label.append(input, element('span', '', line(c, ctx))); row.appendChild(label); });
      } else {
        const select = element('select');
        select.setAttribute('aria-label', dot.getAttribute('aria-label'));
        select.appendChild(new Option('Choose', ''));
        plain.forEach((c, at) => select.appendChild(new Option(c, String(at))));
        select.addEventListener('change', () => { chosen.clear(); if (select.value !== '') chosen.add(o.choices[Number(select.value)]); done(); });
        row.appendChild(select);
      }
      dot.addEventListener('click', () => { const first = row.querySelector('select,input'); if (first) first.focus(); });
      box.appendChild(dot);
      list.appendChild(row);
      answers.push({ m, chosen });
    });
    host.appendChild(list);
    return {
      lock: lockAll(host),
      score() {
        if (answers.some((a) => !a.chosen.size)) return unfinished('Choose a label for every place.');
        return verdict(answers.every((a) => { const right = new Set(a.m.answers || []); return right.size === a.chosen.size && [...right].every((r) => a.chosen.has(r)); }));
      },
    };
  }

  // --- Cards to put in order: dragged, or moved with the arrow keys.
  function cardList(host, texts, ctx, o) {
    const box = element('div', 'cards' + (o.across ? ' across' : ''));
    box.setAttribute('role', 'list');
    box.setAttribute('aria-label', o.label);
    host.appendChild(box);
    let cards = [], locked = false;
    const self = { moved: false, box, cards: () => cards.map((c) => c.text), lock(yes) { locked = yes; cards.forEach((c) => c.grip.setAttribute('aria-disabled', yes ? 'true' : 'false')); } };
    const number_ = () => cards.forEach((c, i) => c.grip.setAttribute('aria-label', c.plain + ', ' + (i + 1) + ' of ' + cards.length));
    const move = (card, to) => {
      const from = cards.indexOf(card);
      if (to < 0 || to >= cards.length || to === from) return;
      cards.splice(from, 1);
      cards.splice(to, 0, card);
      for (let i = 0; i < cards.length; ++i) if (box.children[i] !== cards[i].box && cards[i] !== card) box.insertBefore(cards[i].box, i < to ? card.box : null);      // (the card itself stays in the tree: it has the pointer and the focus)
      self.moved = true;
      number_();
      ctx.changed();
    };
    self.add = (text) => {
      const card = { text, box: element('div', 'card-slot'), grip: element('button', 'card', '<span class="card-text">' + line(text, ctx) + '</span>') };      // (a button takes the keys in every browser)
      card.plain = card.grip.textContent || 'picture';
      card.grip.type = 'button';
      card.box.setAttribute('role', 'listitem');
      card.grip.title = 'Drag it, or move it with the arrow keys';
      card.box.appendChild(card.grip);
      const remove = () => { if (locked) return; cards.splice(cards.indexOf(card), 1); card.box.remove(); number_(); self.moved = true; ctx.changed(); const next = cards[cards.length - 1]; if (next) next.grip.focus(); };
      if (o.removable) { const x = element('button', 'card-x', '×'); x.type = 'button'; x.title = 'Remove'; x.setAttribute('aria-label', 'Remove ' + card.plain); x.addEventListener('click', remove); card.box.appendChild(x); }
      card.grip.addEventListener('keydown', (e) => {
        const d = { ArrowUp: -1, ArrowLeft: -1, ArrowDown: 1, ArrowRight: 1 }[e.key];
        if (locked) return;
        if (d) { e.preventDefault(); move(card, cards.indexOf(card) + d); card.grip.focus(); }
        else if (o.removable && (e.key === 'Delete' || e.key === 'Backspace')) { e.preventDefault(); remove(); }
      });
      let held = false;
      card.grip.addEventListener('pointerdown', (e) => { if (locked || e.button) return; held = true; card.grip.setPointerCapture(e.pointerId); card.grip.classList.add('held'); card.grip.focus(); e.preventDefault(); });
      card.grip.addEventListener('pointermove', (e) => {
        if (!held) return;
        for (const other of cards) {
          if (other === card) continue;
          const r = other.box.getBoundingClientRect(), mine = card.box.getBoundingClientRect();
          if (e.clientX < r.left || e.clientX > r.right || e.clientY < r.top || e.clientY > r.bottom) continue;
          // (over another card: past its middle as seen from here, so that cards of different sizes do not flicker)
          const from = cards.indexOf(card), to = cards.indexOf(other), row = Math.abs(r.top - mine.top) < 4;
          const past = row ? (to > from ? e.clientX > r.right - Math.min(r.width, mine.width) : e.clientX < r.left + Math.min(r.width, mine.width)) : to > from ? e.clientY > r.bottom - Math.min(r.height, mine.height) : e.clientY < r.top + Math.min(r.height, mine.height);
          if (past) move(card, to);
          break;
        }
      });
      const drop = () => { held = false; card.grip.classList.remove('held'); };
      card.grip.addEventListener('pointerup', drop);
      card.grip.addEventListener('pointercancel', drop);
      cards.push(card);
      box.appendChild(card.box);
      number_();
      return card;
    };
    texts.forEach(self.add);
    return self;
  }
  const sameOrder = (a, b) => a.length === b.length && a.every((x, i) => String(x).trim() === String(b[i]).trim());
  function mixed(list, ctx) {      // in another order than the right one, where there is one
    for (let i = 0; i < 20; ++i) { const s = shuffle(list, ctx); if (!sameOrder(s, list)) return s; }
    return list.slice();
  }
  function sorter(host, o, ctx) {
    const right = o.correct || [], g = o.legend, ends = g && (g.startLabel || g.endLabel) ? element('div', 'legend', '<span>' + line(g.startLabel || '', ctx) + '</span><span>' + line(g.endLabel || '', ctx) + '</span>') : null;
    if (ends && g.position !== 'below') host.appendChild(ends);
    const list = cardList(host, mixed(right, ctx), ctx, { label: 'Cards to put in order', across: o.layout !== 'vertical' });
    if (ends && g.position === 'below') host.appendChild(ends);
    return { lock: list.lock, score: () => (list.moved ? verdict(sameOrder(list.cards(), right)) : unfinished('Move the cards into order.')) };
  }
  function matcher(host, o, ctx) {
    const table = element('table', 'matcher'), labels = o.labels || [];
    table.innerHTML = (labels.some((l) => l) ? '<thead><tr><th>' + line(labels[0] || '', ctx) + '</th><th>' + line(labels[1] || '', ctx) + '</th></tr></thead>' : '') + '<tbody><tr><td></td><td></td></tr></tbody>';
    const cells = table.querySelectorAll('tbody td'), left = o.left || [], right = o.right || [];
    let fixed = null, order = left;
    if (o.orderMatters) fixed = cardList(cells[0], mixed(left, ctx), ctx, { label: 'Left cards' });
    else { order = o.randomize ? shuffle(left, ctx) : left; left.forEach((t) => cells[0].appendChild(element('div', 'card fixed', '<span class="card-text">' + line(t, ctx) + '</span>'))); order = left; }
    const list = cardList(cells[1], mixed(right, ctx), ctx, { label: 'Cards to match with the left side' });
    host.appendChild(table);
    const level = () => {      // both columns in step: a pair has one height
      const a = cells[0].querySelectorAll('.card'), b = cells[1].querySelectorAll('.card');
      [...a, ...b].forEach((c) => { c.style.minHeight = ''; });
      let most = 0;
      [...a, ...b].forEach((c) => { most = Math.max(most, c.offsetHeight); });
      [...a, ...b].forEach((c) => { c.style.minHeight = most + 'px'; });
    };
    requestAnimationFrame(level);
    table.querySelectorAll('img').forEach((i) => i.addEventListener('load', level));
    return { lock(yes) { list.lock(yes); if (fixed) fixed.lock(yes); }, score: () => (list.moved || (fixed && fixed.moved) ? verdict(sameOrder(list.cards(), right) && (!fixed || sameOrder(fixed.cards(), left))) : unfinished('Move the cards on the right next to the ones they belong to.')) };
  }
  function orderer(host, o, ctx) {
    const text = (c) => (typeof c === 'string' ? c : c.content || ''), right = (o.correctOptions || []).map(text), bank = element('div', 'bank');
    const all = (o.options && o.options.length ? o.options : (o.correctOptions || []).concat(o.otherOptions || [])).map(text).filter((t, i, l) => l.indexOf(t) === i);
    bank.setAttribute('role', 'group');
    bank.setAttribute('aria-label', 'Cards to choose from');
    host.appendChild(bank);
    host.appendChild(element('div', 'note', 'Choose cards above to add them here, then put them in order:'));
    const list = cardList(host, [], ctx, { label: 'Your answer', across: o.layout !== 'vertical', removable: true });
    const sorted = all.slice().sort((a, b) => { const x = A.readNumber(a), y = A.readNumber(b); return x !== null && y !== null ? x - y : a < b ? -1 : a > b ? 1 : 0; });
    sorted.forEach((t) => { const b = element('button', 'card', '<span class="card-text">' + line(t, ctx) + '</span>'); b.type = 'button'; b.addEventListener('click', () => { if (list.cards().length < 60) { list.add(t); list.moved = true; ctx.changed(); } }); bank.appendChild(b); });
    return { lock(yes) { list.lock(yes); lockAll(host)(yes); }, score: () => (list.cards().length ? verdict(sameOrder(list.cards(), right)) : unfinished('Choose cards and put them in order.')) };
  }

  // --- Tables of answers
  function matrix(host, o, ctx) {
    const answers = o.answers || [[]], size = o.matrixBoardSize || [answers.length, answers[0].length], rows = Math.min(8, Math.max(1, number(size[0], 1))), columns = Math.min(8, Math.max(1, number(size[1], 1))), box = element('span', 'matrix');
    if (o.prefix) box.appendChild(element('span', '', line(o.prefix, ctx)));
    const table = element('table');
    const inputs = [];
    for (let r = 0; r < rows; ++r) { const row = table.insertRow(); inputs.push([]); for (let c = 0; c < columns; ++c) inputs[r].push(textBox(row.insertCell(), ctx, 'Row ' + (r + 1) + ', column ' + (c + 1), 'small')); }
    box.appendChild(table);
    if (o.suffix) box.appendChild(element('span', '', line(o.suffix, ctx)));
    host.appendChild(box);
    return {
      lock: lockAll(host),
      score() {
        const typed = inputs.map((r) => r.map((i) => i.value.trim()));
        while (typed.length && typed[typed.length - 1].every((t) => !t)) typed.pop();
        const width = typed.reduce((m, r) => Math.max(m, r.reduce((k, t, i) => (t ? i + 1 : k), 0)), 0);
        if (!typed.length || typed.some((r) => r.slice(0, width).some((t) => !t))) return unfinished('Fill in every cell of your matrix.');
        if (typed.length !== answers.length || width !== answers[0].length) return verdict(false);
        let worst = { kind: 'right' };
        for (let r = 0; r < typed.length; ++r) for (let c = 0; c < width; ++c) { const j = A.judgeNumber(typed[r][c], { value: number(answers[r][c], NaN), forms: DEFAULT_FORMS, simplify: 'required', error: 0 }); if (j.kind === 'unfinished') return j; if (j.kind === 'wrong') worst = j; }
        return worst;
      },
    };
  }
  function tableOf(host, o, ctx) {
    const answers = o.answers || [], rows = Math.max(1, Math.min(40, number(o.rows, answers.length))), heads = o.headers || [], columns = Math.max(1, Math.min(12, number(o.columns, heads.length))), table = element('table', 'sorting');
    table.innerHTML = '<thead><tr>' + heads.map((t) => '<th scope="col">' + line(t, ctx) + '</th>').join('') + '</tr></thead>';
    const body = element('tbody'), inputs = [];
    for (let r = 0; r < rows; ++r) { const row = body.insertRow(); inputs.push([]); for (let c = 0; c < columns; ++c) inputs[r].push(textBox(row.insertCell(), ctx, 'Row ' + (r + 1) + ', column ' + (c + 1), 'small')); }
    table.appendChild(body);
    host.appendChild(table);
    const same = (typed, right) => { const n = A.readNumber(right); return n === null ? typed.trim().toLowerCase() === String(right).trim().toLowerCase() : A.judgeNumber(typed, { value: n, forms: DEFAULT_FORMS, simplify: 'required', error: 0 }).kind === 'right'; };
    return {
      lock: lockAll(host),
      score() {
        const typed = inputs.map((r) => r.map((i) => i.value.trim())).filter((r) => r.some((t) => t)), left = answers.filter((r) => r.some((t) => String(t).trim()));
        if (!typed.length || typed.some((r) => r.some((t) => !t))) return unfinished('Fill in every cell of the rows you use.');
        if (typed.length !== left.length) return verdict(false);
        return verdict(typed.every((r) => { const i = left.findIndex((a) => a.every((x, c) => same(r[c] || '', x))); if (i < 0) return false; left.splice(i, 1); return true; }));
      },
    };
  }

  // --- Widgets that are only looked at
  function image(host, o, ctx) {
    const b = o.backgroundImage || {}, figure = element('figure', 'picture');
    if (o.title) figure.appendChild(element('div', 'title', line(o.title, ctx)));
    if (b.url) {
      const holder = element('div', 'picture-box', ctx.image(b.url, o.alt || ''));
      const im = holder.querySelector('img'), w = number((o.box || [])[0], 0) || number(b.width, 0), h = number((o.box || [])[1], 0) || number(b.height, 0);
      if (im && w && h) { const k = Math.min(1, 640 / w); im.width = Math.round(w * k); im.height = Math.round(h * k); }
      const x = (o.range || [])[0] || [0, 10], y = (o.range || [])[1] || [0, 10];
      (o.labels || []).forEach((l) => { const s = element('span', 'plane-label at-' + String(l.alignment || 'center').replace(/[^a-z]/g, '-'), line(l.content || '', ctx)), c = l.coordinates || [0, 0]; s.style.left = (100 * (number(c[0], 0) - x[0])) / (x[1] - x[0]) + '%'; s.style.top = 100 - (100 * (number(c[1], 0) - y[0])) / (y[1] - y[0]) + '%'; holder.appendChild(s); });
      figure.appendChild(holder);
    }
    if (o.caption) { const c = element('figcaption'); ctx.fill(c, { content: o.caption }); figure.appendChild(c); }
    host.appendChild(figure);
    return still;
  }
  function fold(host, open, close, content, ctx, inside) {      // a button that shows and hides a text
    const button = element('button', 'fold'), body = element('div', 'folded');
    button.type = 'button';
    const set = (yes) => { body.hidden = !yes; button.setAttribute('aria-expanded', yes ? 'true' : 'false'); button.innerHTML = line(yes ? close : open, ctx); };
    button.addEventListener('click', () => { if (!body.firstChild) ctx.fill(body, content); set(body.hidden); });
    set(false);
    host.append(button, body);
    if (inside) host.classList.add('inside');
    return still;
  }
  const explanation = (host, o, ctx) => fold(host, o.showPrompt || 'Explain', o.hidePrompt || 'Hide explanation', { content: o.explanation, widgets: o.widgets }, ctx);
  const definition = (host, o, ctx) => fold(host, o.togglePrompt || 'Definition', o.togglePrompt || 'Definition', { content: o.definition, widgets: o.widgets }, ctx, true);
  // A group is a question within the question: its answers count. A graded group has a button of its own, and counts for nothing outside.
  function group(host, o, ctx) { const box = element('div', 'group'); host.appendChild(box); return ctx.fill(box, o); }
  function gradedGroup(host, o, ctx) {
    const box = element('div', 'group graded'), body = element('div'), button = element('button', 'small', 'Check'), said = element('span', 'said');
    if (o.title) box.appendChild(element('div', 'title', line(o.title, ctx)));
    box.append(body, button, said);
    button.type = 'button';
    said.setAttribute('role', 'status');
    const inner = ctx.fill(body, o, () => { said.textContent = ''; });
    if (inner.unsupported) { button.disabled = true; said.textContent = 'This part cannot be checked here.'; }      // (the rest of the question does not depend on it)
    button.addEventListener('click', () => { const s = inner.score(); said.className = 'said ' + s.kind; said.textContent = s.kind === 'right' ? 'Correct!' : s.kind === 'wrong' ? 'Not quite. Try again.' : s.message || 'Answer this part first.'; });
    if (o.hint && o.hint.content) { const h = element('div'); box.appendChild(h); fold(h, 'Explain', 'Hide explanation', o.hint, ctx); }
    host.appendChild(box);
    return still;
  }
  function gradedGroups(host, o, ctx) { (o.gradedGroups || []).forEach((g) => gradedGroup(host, g, ctx)); return still; }
  // Something to measure with over a box of w x h: dragged and turned with the pointer, or with the arrow keys. Both its body and its round handle are buttons.
  const ink = '" stroke="#1b1b1b" stroke-width="1"/>';
  function tool(box, w, h, name, tw, th, drawing, cx, cy) {
    const t = element('div', 'measure'), body = element('button', 'measure-body', '<svg width="' + tw + '" height="' + th + '" viewBox="0 0 ' + tw + ' ' + th + '">' + drawing + '</svg>'), turn = element('button', 'measure-turn');
    let x = (w - tw) / 2, y = h - th - 10, angle = 0, held = null;
    body.type = turn.type = 'button';
    body.style.width = tw + 'px';
    body.style.height = th + 'px';
    t.style.transformOrigin = cx + 'px ' + cy + 'px';
    const place = () => {
      t.style.left = Math.round(x) + 'px'; t.style.top = Math.round(y) + 'px'; t.style.transform = 'rotate(' + angle + 'deg)';
      body.setAttribute('aria-label', name + '. Arrow keys move it.');
      turn.setAttribute('aria-label', name + ', turned by ' + Math.round(angle) + ' degrees. Arrow keys turn it.');
    };
    body.title = 'Drag to move it, or use the arrow keys.';
    turn.title = 'Drag to turn it, or use the arrow keys.';
    turn.style.left = tw - 8 + 'px';
    turn.style.top = cy - 8 + 'px';
    t.append(body, turn);
    [body, turn].forEach((part) => {
      part.addEventListener('pointerdown', (e) => { if (e.button) return; const b = box.getBoundingClientRect(); held = part === turn ? { turn: true } : { x: e.clientX - b.left - x, y: e.clientY - b.top - y }; part.setPointerCapture(e.pointerId); part.focus(); e.preventDefault(); });
      part.addEventListener('pointermove', (e) => { if (!held) return; const b = box.getBoundingClientRect(), px = e.clientX - b.left, py = e.clientY - b.top; if (held.turn) angle = (Math.atan2(py - y - cy, px - x - cx) * 180) / Math.PI; else { x = px - held.x; y = py - held.y; } place(); });
      const drop = () => { held = null; };
      part.addEventListener('pointerup', drop);
      part.addEventListener('pointercancel', drop);
      part.addEventListener('keydown', (e) => {
        const s = e.shiftKey ? 10 : 1, d = { ArrowLeft: [-s, 0], ArrowRight: [s, 0], ArrowUp: [0, -s], ArrowDown: [0, s] }[e.key];
        if (!d) return;
        e.preventDefault();
        if (part === turn) angle += d[0] + d[1]; else { x += d[0]; y += d[1]; }
        place();
      });
    });
    place();
    box.insertBefore(t, box.querySelector('.handle'));      // (under the points of a graph)
  }
  function protractor(box, w, h) {
    let d = '<path d="M10 180A170 170 0 0 1 350 180Z" fill="#bcd6f2" fill-opacity=".45" stroke="#1b1b1b"/>', words = '';
    for (let a = 0; a <= 180; a += 5) { const c = Math.cos((a * Math.PI) / 180), s = Math.sin((a * Math.PI) / 180), k = a % 10 ? 162 : 155; d += '<line x1="' + (180 + 170 * c).toFixed(1) + '" y1="' + (180 - 170 * s).toFixed(1) + '" x2="' + (180 + k * c).toFixed(1) + '" y2="' + (180 - k * s).toFixed(1) + ink; if (a % 20 === 0 && a && a < 180) words += '<text x="' + (180 + 140 * c).toFixed(1) + '" y="' + (184 - 140 * s).toFixed(1) + '" font-size="11" text-anchor="middle">' + a + '</text>'; }
    tool(box, w, h, 'Protractor', 360, 184, d + '<line x1="180" y1="180" x2="180" y2="168' + ink + words, 180, 180);
  }
  // A picture with a protractor and a ruler that are moved over it and turned.
  function measurer(host, o, ctx) {
    const size = o.box || [480, 480], w = Math.min(560, number(size[0], 480)), h = Math.min(560, number(size[1], 480)), box = element('div', 'measurer', o.image && o.image.url ? ctx.image(o.image.url, '') : '');
    box.style.width = w + 'px';
    box.style.height = h + 'px';
    if (o.showProtractor !== false) protractor(box, w, h);
    if (o.showRuler) {
      const per = number(o.rulerPixels, 40), n = Math.max(1, number(o.rulerLength, 10)), ticks = Math.max(1, number(o.rulerTicks, 10));
      let d = '<rect x=".5" y=".5" width="' + per * n + '" height="39" fill="#f5e3a8" fill-opacity=".7" stroke="#1b1b1b"/>';
      for (let i = 0; i <= n * ticks; ++i) { const x = (i * per) / ticks; d += '<line x1="' + x.toFixed(1) + '" y1="0" x2="' + x.toFixed(1) + '" y2="' + (i % ticks ? 7 : 14) + ink; if (i % ticks === 0 && i) d += '<text x="' + (x - 3).toFixed(1) + '" y="27" font-size="11" text-anchor="end">' + i / ticks + '</text>'; }
      tool(box, w, h, 'Ruler' + (o.rulerLabel ? ' in ' + o.rulerLabel : ''), per * n + 10, 40, d, 0, 0);
    }
    host.appendChild(box);
    return still;
  }

  const KINDS = {
    'input-number': inputNumber, 'numeric-input': numericInput, expression, radio, dropdown, categorizer, 'label-image': labelImage, sorter, matcher, orderer, matrix, table: tableOf, image, explanation, definition, group, 'graded-group': gradedGroup,
    'graded-group-set': gradedGroups, measurer, grapher: G.grapher, 'interactive-graph': G.interactiveGraph, plotter: G.plotter, 'number-line': G.numberLine, interaction: G.interaction,
  };
  const WIDE = ['input-number', 'numeric-input', 'dropdown', 'definition', 'matrix'];      // (those that stand within a line of text; all others are blocks)
  root.Widgets = { kinds: KINDS, inline: WIDE, element, shuffle, textBox, lockAll, verdict, unfinished, number, line, still, NONE, protractor };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
// (The rest of the widgets goes on in the same script.)
#include "Education/Player/TextWidgetScript.inc"
#include "Education/Player/ScienceWidgetScript.inc"
