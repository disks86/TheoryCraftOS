R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: molecules, quantities with units, lights, a simulation of samples, and moving shapes about.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
'use strict';
(function (root) {
  const W = root.Widgets, G = root.Graphs, esc = root.Tex.escape, { element, lockAll, verdict, unfinished, number, line, still, NONE } = W;
  const R = (x) => Math.round(x * 100) / 100, near = (a, b) => Math.abs(a - b) < 1e-6, show = (x) => String(Math.round(x * 1e4) / 1e4).replace('-', '−');

  // --- Molecules, from the part of the SMILES notation that Perseus reads: atoms, [atoms], branches in ( ), = and #. Returns a list of atoms or says why not.
  function readSmiles(text) {
    const atoms = [], open = [];
    let last = null, bond = 1, branch = false;
    if (!/^[A-Za-z[\]()=#+-]*$/.test(text)) return 'it has characters that are not supported';
    if (text.length > 2000) return 'it is too long';
    for (let i = 0; i < text.length;) {
      const c = text[i];
      let symbol;
      if (c === '(') { if (!last) return 'its parentheses do not match'; open.push(last); branch = true; ++i; continue; }
      if (c === ')') { if (!open.length) return 'its parentheses do not match'; last = open.pop(); branch = false; bond = 1; ++i; continue; }
      if (c === '=') { bond = 2; ++i; continue; }
      if (c === '#') { bond = 3; ++i; continue; }
      if (c === '[') { const end = text.indexOf(']', i); if (end < 0) return 'a bracket is not closed'; symbol = text.slice(i + 1, end); i = end + 1; }
      else { const m = /^(?:Cl|Br|[CONPSFBI])/.exec(text.slice(i, i + 2)); if (!m) return '“' + c + '” is not an atom here'; symbol = m[0]; i += symbol.length; }
      // (the steps are counted so that a chain goes zigzag; a branch begins with the other kind of step than its chain goes on with)
      const atom = { symbol, parent: last, bond, children: [], step: !last ? 1 : branch ? (last.step % 2 ? 0 : 1) : last.step + 1 };
      if (last) last.children.push(atom);
      atoms.push(atom);
      last = atom; bond = 1; branch = false;
    }
    return open.length ? 'its parentheses do not match' : atoms;
  }
  const BOND = 30;
  function placeAtoms(atoms, turned) {
    atoms.forEach((a) => {
      const p = a.parent;
      if (!p) { a.x = a.y = 0; a.angle = -30 + turned; return; }
      const ends = p.children.length + (p.parent ? 1 : 0), straight = a.bond === 3 || (p.parent && p.bond === 3), first = straight ? 0 : ends === 4 ? 90 : 60, each = straight ? 0 : ends === 4 ? 90 : 120;
      const by = first - each * p.children.indexOf(a);
      a.angle = p.angle + (p.step % 2 ? -by : by);
      a.x = p.x + BOND * Math.cos((a.angle * Math.PI) / 180);
      a.y = p.y - BOND * Math.sin((a.angle * Math.PI) / 180);
    });
  }
  function molecule(host, o) {
    const text = String(o.smiles || ''), atoms = readSmiles(text), box = element('span', 'molecule');
    host.appendChild(box);
    if (typeof atoms === 'string') { box.innerHTML = '<span class="missing">[A molecule that cannot be drawn, because ' + esc(atoms) + ': ' + esc(text) + ']</span>'; return still; }
    if (!atoms.length) return still;
    placeAtoms(atoms, number(o.rotationAngle, 0));
    const xs = atoms.map((a) => a.x), ys = atoms.map((a) => a.y), left = Math.min(...xs) - BOND, top = Math.min(...ys) - BOND, w = Math.ceil(Math.max(...xs) - left + BOND), h = Math.ceil(Math.max(...ys) - top + BOND);
    const named = (a) => a.symbol !== 'C' || atoms.length === 1;
    let d = '', words = '';
    atoms.forEach((a) => {
      const x = a.x - left, y = a.y - top, p = a.parent;
      if (named(a)) words += '<text x="' + R(x) + '" y="' + R(y + 4.5) + '" font-size="13" text-anchor="middle" fill="#1b1b1b">' + esc(a.symbol) + '</text>';
      if (!p) return;
      const ux = (a.x - p.x) / BOND, uy = (a.y - p.y) / BOND, s = named(p) ? BOND / 4 : 0, e = BOND - (named(a) ? BOND / 4 : 0);
      (a.bond === 3 ? [-3, 0, 3] : a.bond === 2 ? [-2, 2] : [0]).forEach((off) => { const bx = p.x - left - uy * off, by = p.y - top + ux * off; d += 'M' + R(bx + ux * s) + ' ' + R(by + uy * s) + 'L' + R(bx + ux * e) + ' ' + R(by + uy * e); });
    });
    box.setAttribute('role', 'img');
    box.setAttribute('aria-label', 'Drawing of a molecule, in SMILES notation: ' + text);
    box.innerHTML = '<svg width="' + w + '" height="' + h + '" viewBox="0 0 ' + w + ' ' + h + '"><path d="' + d + '" fill="none" stroke="#1b1b1b" stroke-width="1.3"/>' + words + '</svg>';
    return still;
  }
  function reaction(host, o) {
    const row = element('div', 'reaction'), list = Array.isArray(o.smiles) ? o.smiles : [o.smiles || ''];
    list.forEach((smiles, i) => {
      if (i) {
        const s = (o.separators || [])[i - 1] || {}, arrow = element('div', 'reaction-arrow', '<div>' + esc(s.topText || '') + '</div><svg width="100" height="20" viewBox="0 0 100 20"><path d="M5 10L95 10M90 5L95 10L90 15" fill="none" stroke="#1b1b1b" stroke-width="1.3"/></svg><div>' + esc(s.bottomText || '') + '</div>');
        arrow.setAttribute('role', 'img');
        arrow.setAttribute('aria-label', 'becomes' + (s.topText || s.bottomText ? ', with ' + [s.topText, s.bottomText].filter((t) => t).join(', ') : ''));
        row.appendChild(arrow);
      }
      molecule(row, { smiles, rotationAngle: (o.rotationAngle || [])[i] });
    });
    host.appendChild(row);
    return still;
  }

  // --- unit-input. Units by name: how much of what they are (in other units), and whether prefixes go before them.
  const BASE = ['m', 'g', 's', 'A', 'K', 'mol', 'cd', 'rad'], PREFIX = { a: -18, f: -15, p: -12, n: -9, u: -6, 'µ': -6, 'μ': -6, m: -3, c: -2, d: -1, da: 1, h: 2, k: 3, M: 6, G: 9, T: 12, P: 15, E: 18 };
  const PI = Math.PI, P = true, UNITS = {
    Da: [1.6605388628e-24, 'g', P], u: [1, 'Da'], meter: [1, 'm'], meters: [1, 'm'], in: [0.0254, 'm'], ft: [0.3048, 'm'], yd: [0.9144, 'm'], mi: [1609.344, 'm'], ly: [9.4607e15, 'm'], nmi: [1852, 'm'], 'Å': [1e-10, 'm'], 'Å': [1e-10, 'm'], pc: [3.0857e16, 'm'],
    min: [60, 's'], hr: [3600, 's'], sec: [1, 's'], day: [86400, 's'], wk: [604800, 's'], fortnight: [14, 'day'], shake: [1e-8, 's'], olympiad: [126200000, 's'],
    '°C': [1, 'K'], '°F': [5 / 9, 'K'], '°R': [5 / 9, 'K'], '℃': [1, 'K'], '℉': [5 / 9, 'K'], e: [1.6021765314e-19, 'C'], c: [299792458, 'm / s'], kn: [0.514, 'm / s'], kt: [1, 'kn'], knot: [1, 'kn'],
    J: [1, 'N m', P], BTU: [1060, 'J'], cal: [4.184, 'J', P], eV: [1.602176514e-19, 'J', P], erg: [1e-7, 'J', P], W: [1, 'J / s', P], 'H-e': [80, 'W'], N: [1000, 'g m / s^2', P], lb: [4.448221615, 'N'], dyn: [1e-5, 'N'],
    Pa: [1, 'N / m^2', P], bar: [1e5, 'Pa', P], atm: [101325, 'Pa'], Torr: [1 / 760, 'atm'], mmHg: [1, 'Torr'], ha: [1e4, 'm^2'], b: [1e-28, 'm^2', P], barn: [1, 'b', P], acre: [4046.87, 'm^2'], skilodge: [1e-31, 'm^2'], outhouse: [1e-34, 'm^2'], shed: [1e-52, 'm^2'],
    L: [1e-3, 'm^3', P], gal: [3.785, 'L'], cup: [1 / 16, 'gal'], qt: [1 / 4, 'gal'], quart: [1, 'qt'], p: [1 / 8, 'gal'], pt: [1, 'p'], pint: [1, 'p'], 'fl oz': [1 / 8, 'cup'], tbsp: [1 / 16, 'cup'], tsp: [1 / 3, 'tbsp'],
    rev: [2 * PI, 'rad'], deg: [PI / 180, 'rad'], '°': [1, 'deg'], arcminute: [1 / 60, 'deg'], arcsec: [1 / 3600, 'deg'], dozen: [12, ''], '%': [0.01, ''], percent: [0.01, ''], ppm: [1e-6, ''],
    V: [1000, 'g m^2 / s^2 C', P], C: [1, 'A s', P], ampere: [1, 'A'], 'Ω': [1, 'V / A', P], 'Ω': [1, 'V / A', P], ohm: [1, 'Ω', P], F: [1, 'C / V', P], H: [1, 'ohm s', P], T: [1000, 'g / C s', P], Wb: [1000, 'g m^2 / C s', P],
    lm: [PI * 1e4, 'cd / m^2'], lx: [1, 'lm / m^2'], nit: [1, 'cd / m^2'], sb: [1e4, 'cd / m^2'], stilb: [1, 'sb'], apostilb: [1 / (PI * 1e-4), 'sb'], blondel: [1, 'apostilb'], asb: [1, 'apostilb'], la: [1, 'lm'], Lb: [1, 'lm'], sk: [1e-7, 'lm'], skot: [1, 'sk'], bril: [1e-11, 'lm'], Hz: [1, ' / s', P],
  };
  const own = (table, key) => Object.prototype.hasOwnProperty.call(table, key), known = new Map();
  function unitOf(name) {      // {factor, dims} or null
    if (known.has(name)) return known.get(name);
    const base = BASE.indexOf(name);
    let found = null;
    if (base >= 0) found = { factor: 1, dims: BASE.map((b, i) => (i === base ? 1 : 0)) };
    else if (own(UNITS, name)) { const of = readUnits(UNITS[name][1]); if (of) found = { factor: of.factor * UNITS[name][0], dims: of.dims }; }
    else {
      for (const k of Object.keys(PREFIX)) {
        const rest = name.slice(k.length);
        if (!name.startsWith(k) || !rest || !(BASE.indexOf(rest) >= 0 || (own(UNITS, rest) && UNITS[rest][2]))) continue;
        const u = unitOf(rest);
        if (u) { found = { factor: u.factor * Math.pow(10, PREFIX[k]), dims: u.dims }; break; }
      }
    }
    if (known.size < 2000) known.set(name, found);
    return found;
  }
  function readUnits(text) {      // "kg m / s^2": one / at most, and powers above it
    const out = { factor: 1, dims: BASE.map(() => 0) }, halves = String(text).split('/');
    if (halves.length > 2) return null;
    for (let i = 0; i < halves.length; ++i) {
      let rest = halves[i].trim(), count = 0;
      while (rest) {
        const m = /^(?:(fl\.?\s*oz\.?)|(°\s*[CcFfRr](?![A-Za-z])|[A-Za-zµμΩΩÅÅ℃℉%°][A-Za-z-]*))\s*(?:\^\s*(\d+))?\s*(?:[*·⋅∙×]\s*(?=\S))?/.exec(rest);
        if (!m) return null;
        const name = m[1] ? 'fl oz' : /^°./.test(m[2]) ? '°' + m[2].slice(-1).toUpperCase() : m[2], u = unitOf(name), n = (m[3] === undefined ? 1 : Number(m[3])) * (i ? -1 : 1);
        if (!u || Math.abs(n) > 100) return null;
        out.factor *= Math.pow(u.factor, n);
        u.dims.forEach((d, k) => { out.dims[k] += d * n; });
        rest = rest.slice(m[0].length);
        ++count;
      }
      if (!count && i) return null;
    }
    return out;
  }
  function readQuantity(text) {
    const m = /^\s*(\d+(?:\.\d*)?|\.\d+)\s*(?:[*x×·⋅∙]\s*10\s*\^\s*([-−]?\s*\d+))?\s*(\D.*)$/.exec(String(text || ''));
    const units = m && readUnits(m[3]);
    return units && m[3].trim() ? { value: Number(m[1]) * Math.pow(10, m[2] ? Number(m[2].replace('−', '-').replace(/\s/g, '')) : 0) * units.factor, dims: units.dims, digits: m[1] } : null;
  }
  function significant(digits) {      // zeros at the end count only with a decimal point
    const t = digits.replace('.', '').replace(/^0+(?=\d)/, ''), k = digits.indexOf('.') < 0 ? t.replace(/0+$/, '') : t;
    return Math.max(1, k.length);
  }
  function unitInput(host, o, ctx) {
    const input = W.textBox(host, ctx, 'Your answer, a number with its unit'), hint = element('span', 'note before');
    input.classList.add('wide');
    hint.setAttribute('aria-live', 'polite');
    host.appendChild(hint);
    input.addEventListener('input', () => { hint.textContent = ''; });
    input.addEventListener('change', () => { hint.textContent = input.value.trim() && !readQuantity(input.value) ? 'Write a number and its unit, like 5.2 kg m / s^2.' : ''; });
    return {
      lock: lockAll(host),
      score() {
        if (!input.value.trim()) return unfinished();
        const mine = readQuantity(input.value), right = readQuantity(o.value);
        if (!mine) return unfinished('We could not understand those units. Write a number and its unit, like 5.2 kg m / s^2.');
        if (!right) return verdict(false);
        const digits = Math.min(21, Math.max(1, number(o.sigfigs, significant(right.digits)))), same = (dims) => Boolean(dims) && dims.every((d, i) => d === mine.dims[i]);
        const units = same(right.dims) && (o.accepting !== 'some' || (o.acceptingUnits || []).some((u) => { const r = readUnits(u); return r && same(r.dims); }));
        if (!units) return { kind: 'wrong', message: 'Check your units.' };
        if ((right.value / mine.value).toPrecision(digits) !== (1).toPrecision(digits)) return { kind: 'wrong', message: 'That answer is numerically incorrect.' };
        return significant(mine.digits) === digits ? verdict(true) : { kind: 'wrong', message: 'Check your significant figures.' };
      },
    };
  }

  // --- lights-puzzle: a press turns lights over in the form of a plus or an x.
  function lights(host, o, ctx) {
    const start = (o.startCells && o.startCells.length ? o.startCells : [[false, false, false], [false, false, false], [false, false, false]]).slice(0, 20).map((r) => r.slice(0, 20).map(Boolean)), cells = start.map((r) => r.slice()), table = element('div', 'lights'), buttons = [];
    const kinds = String(o.flipPattern || 'plus').split('/'), moves = element('span', 'note');
    let count = 0;
    moves.setAttribute('role', 'status');
    const draw = () => { buttons.forEach((b) => { const on = cells[b.r][b.c]; b.box.classList.toggle('on', on); b.box.setAttribute('aria-label', 'Row ' + (b.r + 1) + ', column ' + (b.c + 1) + ': ' + (on ? 'on' : 'off')); }); moves.textContent = 'Moves: ' + count + (kinds.length > 1 ? '. The next press turns over ' + (kinds[count % kinds.length] === 'x' ? 'an x.' : 'a plus.') : ''); };
    const press = (r, c) => {
      const x = kinds[count % kinds.length] === 'x';
      [[0, 0]].concat(x ? [[-1, -1], [-1, 1], [1, -1], [1, 1]] : [[-1, 0], [1, 0], [0, -1], [0, 1]]).forEach(([a, b]) => { if (cells[r + a] && cells[r + a][c + b] !== undefined) cells[r + a][c + b] = !cells[r + a][c + b]; });
      ++count;
      draw();
      ctx.changed();
    };
    cells.forEach((row, r) => {
      const line_ = element('div', 'lights-row');
      row.forEach((v, c) => {
        const b = element('button', 'light');
        b.type = 'button';
        b.addEventListener('click', () => press(r, c));
        b.addEventListener('keydown', (e) => { const d = { ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1] }[e.key], to = d && buttons.find((k) => k.r === r + d[0] && k.c === c + d[1]); if (to) { e.preventDefault(); to.box.focus(); } });
        buttons.push({ r, c, box: b });
        line_.appendChild(b);
      });
      table.appendChild(line_);
    });
    const again = element('button', 'small', 'Reset');
    again.type = 'button';
    again.addEventListener('click', () => { start.forEach((r, i) => r.forEach((v, k) => { cells[i][k] = v; })); count = 0; draw(); ctx.changed(); });
    const foot = element('div', 'kinds');
    foot.append(again, moves);
    host.append(table, foot);
    draw();
    return {
      lock: lockAll(host),
      score() {
        if (cells.every((r, i) => r.every((v, k) => v === start[i][k]))) return unfinished('Press the tiles to change the lights.');
        if (cells.every((r) => r.every((v) => v))) return verdict(true);
        return o.gradeIncompleteAsWrong ? verdict(false) : unfinished('You must turn on all of the lights to go on.');
      },
    };
  }

  // --- simulator: how often each share comes up in many samples. Nothing in it is graded.
  function simulator(host, o, ctx) {
    const percent = o.proportionOrPercentage === 'percentage', form = element('div', 'simulator'), chart = element('div', 'simulated'), said = element('div', 'note'), trials = Math.min(5000, Math.max(1, Math.round(number(o.numTrials, 100))));
    const field = (text, value) => { const l = element('label', '', '<span>' + esc(text) + '</span> '), i = element('input', 'answer small'); i.type = 'text'; i.autocomplete = 'off'; if (value !== null && value !== undefined) i.value = String(value); l.appendChild(i); form.appendChild(l); return i; };
    const share = field((o.proportionLabel || 'Underlying proportion') + (percent ? ' (%)' : '') + ':', number(o.userProportion, NaN) >= 0 ? (percent ? o.userProportion * 100 : o.userProportion) : null), size = field('Sample size:', o.sampleSize), run = element('button', 'small', 'Run ' + trials + ' trials'), mark = field('Count the results below (%):', 50);
    run.type = 'button';
    form.insertBefore(run, mark.parentNode);
    said.setAttribute('role', 'status');
    host.append(form, chart, said);
    let bins = null;
    const draw = () => {
      if (!bins) return;
      const w = 505, h = 200, most = Math.max(1, ...bins), at = Math.min(100, Math.max(0, number(mark.value, 50)));
      let s = '';
      bins.forEach((n, i) => { if (n) s += '<rect x="' + i * 5 + '" y="' + R(h - (n / most) * h) + '" width="4.5" height="' + R((n / most) * h) + '" fill="' + (i < at ? '#b85c00' : '#1865a8') + '"/>'; });
      const below = bins.reduce((sum, n, i) => sum + (i < at ? n : 0), 0);
      chart.innerHTML = '<div class="note">' + esc(o.yAxisLabel || 'Number of times seen') + ' (up to ' + most + ')</div><svg width="' + w + '" height="' + (h + 18) + '" viewBox="0 0 ' + w + ' ' + (h + 18) + '">' + s + '<path d="M0 ' + h + 'L' + w + ' ' + h + 'M' + at * 5 + ' 0L' + at * 5 + ' ' + h + '" stroke="#3c4043" stroke-width="1.5" fill="none"/>' + [0, 20, 40, 60, 80, 100].map((p) => '<text x="' + Math.min(495, Math.max(6, p * 5 + 2)) + '" y="' + (h + 14) + '" font-size="12" text-anchor="middle">' + p + '</text>').join('') + '</svg><div class="note">' + esc(o.xAxisLabel || 'Proportion (%)') + '</div>';
      said.textContent = below + ' of ' + trials + ' results below ' + show(at) + '%';
    };
    run.addEventListener('click', () => {
      const typed = root.Algebra.readNumber(share.value), p = typed === null ? NaN : percent && share.value.indexOf('%') < 0 ? typed / 100 : typed, n = Math.min(1000, Math.floor(Number(size.value.trim() || NaN)));
      if (!(p >= 0 && p <= 1)) { said.textContent = percent ? 'Write a percentage from 0 to 100.' : 'Write a proportion from 0 to 1.'; share.focus(); return; }
      if (!(n >= 1)) { said.textContent = 'Write a sample size from 1 to 1000.'; size.focus(); return; }
      // the chances that at most k of n are hits; each trial is then one look into that table
      const sums = [], step = Math.log(p / (1 - p));
      let l = n * Math.log(1 - p), sum = 0;
      for (let k = 0; k <= n; ++k) { sum += p === 1 ? (k === n ? 1 : 0) : p === 0 ? (k ? 0 : 1) : Math.exp(l); sums.push(sum); l += Math.log((n - k) / (k + 1)) + step; }
      bins = new Array(101).fill(0);
      for (let t = 0; t < trials; ++t) { const r = ctx.random() * sum; let a = 0, b = n; while (a < b) { const m = (a + b) >> 1; if (sums[m] > r) b = m; else a = m + 1; } ++bins[Math.min(100, Math.floor((100 * a) / n + 1e-9))]; }
      draw();
    });
    mark.addEventListener('input', draw);
    return { lock: lockAll(host), score: () => NONE };
  }

  // --- transformer: a shape is brought to a place by translations, rotations, reflections and dilations.
  const SIZES = { line: 2, lineSegment: 2, angle: 3, circle: 2, point: 1 };
  function partsOf(shape) {      // [{type, at, n, options}]: which corners belong to which of the shapes it is made of
    let at = 0;
    return [].concat((shape && shape.type) || 'polygon').map((t, i) => { const [type, n] = String(t).split('-'), size = type === 'polygon' ? Math.max(1, Math.round(number(n, 3))) : SIZES[type]; if (!size) throw new Error('shape'); const p = { type, at, n: size, reflex: Boolean(((shape.options || [])[i] || {}).reflex) }; at += size; return p; });
  }
  const full = (list) => list.every((v) => typeof v === 'number' && Number.isFinite(v)), about = (p, c, f) => { const q = f(p[0] - c[0], p[1] - c[1]); return [c[0] + q[0], c[1] + q[1]]; };
  const samePlace = (a, b) => near(a[0], b[0]) && near(a[1], b[1]), along = (a, b) => Math.atan2(b[1] - a[1], b[0] - a[0]), far = (a, b) => Math.hypot(b[0] - a[0], b[1] - a[1]);
  const offLine = (l, p) => Math.abs((l[1][0] - l[0][0]) * (p[1] - l[0][1]) - (l[1][1] - l[0][1]) * (p[0] - l[0][0])) / (far(l[0], l[1]) || 1);
  const OPS = {
    translation: { verb: 'Translate', fields: ['by x', 'by y'], read: (v) => ({ vector: [v[0], v[1]] }), write: (t) => t.vector, text: (t) => 'Translation by ⟨' + t.vector.map(show).join(', ') + '⟩', nothing: (t) => near(t.vector[0], 0) && near(t.vector[1], 0),
      apply: (t, p) => [p[0] + t.vector[0], p[1] + t.vector[1]], join: (a, b) => ({ vector: [a.vector[0] + b.vector[0], a.vector[1] + b.vector[1]] }) },
    rotation: { verb: 'Rotate', fields: ['about x', 'about y', 'by degrees'], read: (v) => ({ center: [v[0], v[1]], angleDeg: v[2] }), write: (t) => [t.center[0], t.center[1], t.angleDeg], text: (t) => 'Rotation by ' + show(t.angleDeg) + '° about (' + t.center.map(show).join(', ') + ')', nothing: (t) => near(t.angleDeg, 0),
      apply: (t, p) => { const a = (t.angleDeg * Math.PI) / 180; return about(p, t.center, (x, y) => [x * Math.cos(a) - y * Math.sin(a), x * Math.sin(a) + y * Math.cos(a)]); }, join: (a, b) => (samePlace(a.center, b.center) ? { center: a.center, angleDeg: a.angleDeg + b.angleDeg } : null) },
    reflection: { verb: 'Reflect', fields: ['over the line from x', 'y', 'to x', 'y'], read: (v) => ({ line: [[v[0], v[1]], [v[2], v[3]]] }), write: (t) => t.line[0].concat(t.line[1]), text: (t) => 'Reflection over the line from (' + t.line[0].map(show).join(', ') + ') to (' + t.line[1].map(show).join(', ') + ')', nothing: (t) => samePlace(t.line[0], t.line[1]),
      apply: (t, p) => { const a = 2 * along(t.line[0], t.line[1]); return about(p, t.line[0], (x, y) => [x * Math.cos(a) + y * Math.sin(a), x * Math.sin(a) - y * Math.cos(a)]); }, join: (a, b) => (offLine(a.line, b.line[0]) < 1e-6 && offLine(a.line, b.line[1]) < 1e-6 ? { gone: true } : null) },
    dilation: { verb: 'Dilate', fields: ['about x', 'about y', 'by scale'], read: (v) => ({ center: [v[0], v[1]], scale: v[2] }), write: (t) => [t.center[0], t.center[1], t.scale], text: (t) => 'Dilation of scale ' + show(t.scale) + ' about (' + t.center.map(show).join(', ') + ')', nothing: (t) => near(t.scale, 1),
      apply: (t, p) => about(p, t.center, (x, y) => [x * t.scale, y * t.scale]), join: (a, b) => (samePlace(a.center, b.center) ? { center: a.center, scale: a.scale * b.scale } : null) },
  };
  const valid = (t) => full(OPS[t.type].write(t)) && !(t.type === 'reflection' && samePlace(t.line[0], t.line[1]));
  const carry = (list, coords) => list.filter((t) => OPS[t.type] && valid(t)).reduce((c, t) => c.map((p) => OPS[t.type].apply(t, p)), coords);
  function sameShape(a, ac, b, bc) {
    const mine = partsOf(a), right = partsOf(b);
    const anyOrder = (p, q) => { const left = q.slice(); return p.length === q.length && p.every((x) => { const i = left.findIndex((y) => samePlace(x, y)); if (i < 0) return false; left.splice(i, 1); return true; }); };
    const ray = (v, p, q) => Math.abs(Math.sin(along(v, p) - along(v, q))) < 1e-6 && Math.cos(along(v, p) - along(v, q)) > 0;
    return mine.length === right.length && mine.every((m, i) => {
      const r = right[i], p = ac.slice(m.at, m.at + m.n), q = bc.slice(r.at, r.at + r.n);
      if (m.type !== r.type || p.length !== q.length) return false;
      switch (m.type) {
        case 'line': return offLine(q, p[0]) < 1e-6 && offLine(q, p[1]) < 1e-6;
        case 'angle': return samePlace(p[1], q[1]) && ((ray(q[1], p[0], q[0]) && ray(q[1], p[2], q[2])) || (ray(q[1], p[0], q[2]) && ray(q[1], p[2], q[0])));
        case 'circle': return samePlace(p[0], q[0]) && near(far(p[0], p[1]), far(q[0], q[1]));
        default: return anyOrder(p, q);
      }
    });
  }
  function transformer(host, o, ctx) {
    const base = { shape: { type: 'polygon-3', coords: [[2, 2], [2, 6], [7, 2]] }, transformations: [] }, starting = Object.assign({}, base, o.starting), correct = Object.assign({}, base, o.correct), first = starting.shape.coords, tools = {};
    Object.entries({ translation: {}, rotation: { coord: [1, 6] }, reflection: { coords: [[2, -4], [2, 2]] }, dilation: { coord: [6, 6] } }).forEach(([k, v]) => { tools[k] = Object.assign({ enabled: true, required: false, constraints: {} }, v, (o.tools || {})[k]); });
    const graph = Object.assign({ markings: 'grid' }, o.graph), plane = G.planeOf(host, graph, ctx, 'Graph with the shape to move'), drags = (o.graphMode || 'interactive') === 'interactive', fixedShape = o.graphMode === 'static';
    const typed = !drags || o.listMode === 'interactive', listed = typed || (o.listMode || 'dynamic') !== 'static';      // (in a list of numbers or with the shape itself)
    const wide = plane.x[1] - plane.x[0], list = (starting.transformations || []).filter((t) => OPS[t.type]).map((t) => Object.assign({}, t));
    const now = () => carry(list, first), draw_ = (shape, coords, look) => partsOf(shape).forEach((p) => {
      const c = coords.slice(p.at, p.at + p.n);
      if (c.length < p.n) return;
      if (p.type === 'polygon') plane.path(c, Object.assign({ closed: true, fill: 0.15 }, look));
      else if (p.type === 'lineSegment') plane.segment(c[0], c[1], look);
      else if (p.type === 'line') { plane.line(c[0], c[1], Object.assign({ arrow: true, ray: true }, look)); plane.line(c[1], c[0], Object.assign({ arrow: true, ray: true }, look)); }
      else if (p.type === 'angle') { plane.line(c[1], c[0], Object.assign({ arrow: true, ray: true }, look)); plane.line(c[1], c[2], Object.assign({ arrow: true, ray: true }, look)); }
      else if (p.type === 'circle') plane.circle(c[0], far(c[0], c[1]), look);
      else plane.dot(c[0], look);
    });
    const answer = Array.isArray(correct.shape.coords) ? correct.shape.coords : carry(correct.transformations || [], first);
    if (o.drawSolutionShape !== false) plane.fixed(() => draw_(correct.shape, answer, { color: 'GRAY', fill: 0.12, width: 1.5, dash: '5 4' }));
    let tool = null, handles = [], extra = () => {};
    const draw = () => { plane.begin(); draw_(starting.shape, fixedShape ? first : now(), { color: 'BLUE' }); extra(); plane.end(); };
    const put = (t) => {
      const last = list[list.length - 1], joined = last && last.type === t.type && valid(last) ? OPS[t.type].join(last, t) : null;
      if (joined) { list.pop(); if (!joined.gone) list.push(Object.assign({ type: t.type }, joined)); } else list.push(t);
      while (list.length && valid(list[list.length - 1]) && OPS[list[list.length - 1].type].nothing(list[list.length - 1])) list.pop();
      changed();
    };
    const bar = element('div', 'kinds'), act = element('div', 'kinds'), rows = element('ol', 'transformations'), buttons = {};
    const button = (box, text, f) => { const b = element('button', 'small', esc(text)); b.type = 'button'; b.addEventListener('click', f); box.appendChild(b); return b; };
    const drawList = () => {
      rows.innerHTML = '';
      rows.hidden = !listed || !list.length;
      if (!listed) return;
      list.forEach((t, n) => {
        const row = element('li'), op = OPS[t.type];
        if (!typed) { row.textContent = op.text(t); rows.appendChild(row); return; }
        row.appendChild(element('span', '', esc(t.type[0].toUpperCase() + t.type.slice(1)) + ' '));
        const values = op.write(t).slice();
        op.fields.forEach((name, i) => {
          const l = element('label', '', esc(name) + ' '), input = element('input', 'answer small');
          input.type = 'text';
          input.autocomplete = 'off';
          input.setAttribute('aria-label', 'Step ' + (n + 1) + ', ' + t.type + ' ' + name);
          if (full([values[i]])) input.value = String(R(values[i]));
          const take = () => { const v = root.Algebra.readNumber(input.value); values[i] = v; Object.assign(t, op.read(values)); begin(tool); draw(); ctx.changed(); };
          input.addEventListener('input', take);
          input.addEventListener('keydown', (e) => { const d = { ArrowUp: 1, ArrowDown: -1 }[e.key]; if (!d) return; e.preventDefault(); input.value = String(R((values[i] || 0) + d * (name === 'by degrees' ? 15 : name === 'by scale' ? 0.5 : 1))); take(); });
          l.appendChild(input);
          row.appendChild(l);
        });
        rows.appendChild(row);
      });
    };
    const changed = () => { draw(); drawList(); buttons.undo.disabled = !list.length; ctx.changed(); };
    const add = (p) => { const h = plane.point(p); handles.push(h); if (plane.locked) plane.lock(true); return h; };
    const tens = wide / 20;      // (lengths of the tools are for a plane 20 wide)
    function begin(kind) {      // puts the handles of a tool on the plane
      handles.forEach((h) => h.remove());
      handles = [];
      extra = () => {};
      act.innerHTML = '';
      tool = kind;
      Object.keys(OPS).forEach((k) => { if (buttons[k] && drags) buttons[k].setAttribute('aria-pressed', k === kind ? 'true' : 'false'); });
      if (!kind || !drags) return;
      const t = tools[kind], held = Boolean((t.constraints || {}).fixed);
      const middle = (at, name, moved) => { const c = { at: at.slice() }; if (held) return c; return add({ at: c.at, name, color: 'ORANGE', moved }); };
      if (kind === 'translation') {
        const c = now(), m = [0, 1].map((i) => c.reduce((s, p) => s + p[i], 0) / c.length);
        let was = m.slice();
        add({ at: m, name: 'The shape', color: 'ORANGE', step: [0, 0], allow: (x, y, self) => { const q = [x, y].map((v, i) => self.at[i] + Math.round((v - self.at[i]) / plane.snap[i]) * plane.snap[i]); return samePlace(q, self.at) ? null : q; },
          key: (dx, dy, self) => self.go(self.at[0] + dx * plane.snap[0], self.at[1] + dy * plane.snap[1]), moved: (self) => { const v = [self.at[0] - was[0], self.at[1] - was[1]]; was = self.at.slice(); put({ type: 'translation', vector: v }); } });
      } else if (kind === 'rotation') {
        const r = 3 * tens;
        let angle = 0, handle = null;
        const c = middle(t.coord, 'Center of the rotation', () => { t.coord = c.at.slice(); spot(); draw(); }), spot = () => handle.set(c.at[0] + r * Math.cos((angle * Math.PI) / 180), c.at[1] + r * Math.sin((angle * Math.PI) / 180));
        const turn = (by) => { angle += by; put({ type: 'rotation', center: c.at.slice(), angleDeg: by }); spot(); };
        handle = add({ at: [c.at[0] + r, c.at[1]], name: 'Turn the shape', color: 'GREEN', step: [0, 0], key: (dx, dy) => turn(15 * Math.sign(dx || dy)), allow: (x, y) => {
          let by = (Math.atan2(y - c.at[1], x - c.at[0]) * 180) / Math.PI - angle;
          by = Math.round((((by % 360) + 540) % 360 - 180) / 15) * 15;
          if (by) turn(by);
          return null;
        } });
        extra = () => { plane.circle(c.at, r, { color: 'GRAY', width: 1.5 }); if (held) plane.dot(c.at, { color: 'ORANGE' }); };
      } else if (kind === 'reflection') {
        const l = t.coords, r = 4 * tens;
        let angle = Math.round(along(l[0], l[1]) / (Math.PI / 4)) * 45, handle = null;
        const m = [0, 1].map((i) => Math.round((l[0][i] + l[1][i]) / 2 / plane.snap[i]) * plane.snap[i]), way = () => [Math.cos((angle * Math.PI) / 180), Math.sin((angle * Math.PI) / 180)];
        const ends = () => { const w = way(); return held ? l : [[c.at[0] - r * w[0], c.at[1] - r * w[1]], [c.at[0] + r * w[0], c.at[1] + r * w[1]]]; }, spot = () => { if (handle) handle.set(ends()[1][0], ends()[1][1]); t.coords = ends(); draw(); };
        const c = middle(m, 'Line of the reflection', () => spot());
        const turn = (by) => { angle += by; spot(); };
        if (!held) handle = add({ at: ends()[1], name: 'Turn the line', color: 'GREEN', step: [0, 0], key: (dx, dy) => turn(45 * Math.sign(dx || dy)), allow: (x, y) => { let by = (Math.atan2(y - c.at[1], x - c.at[0]) * 180) / Math.PI - angle; by = Math.round((((by % 360) + 540) % 360 - 180) / 45) * 45; if (by) turn(by); return null; } });
        extra = () => { const e = ends(); plane.line(e[0], e[1], { color: 'ORANGE', dash: '6 4', width: 2 }); };
        button(act, 'Reflect over the line', () => { if (!plane.locked) put({ type: 'reflection', line: ends().map((p) => p.map((v) => Math.round(v * 1e9) / 1e9)) }); });
      } else {
        let r = 2 * tens, handle = null;
        const c = middle(t.coord, 'Center of the dilation', () => { t.coord = c.at.slice(); spot(); draw(); }), spot = () => handle.set(c.at[0] + r, c.at[1]);
        const size = (n) => { const to = Math.max(tens, Math.round(n / (tens / 2)) * (tens / 2)); if (near(to, r)) return; const scale = to / r; r = to; put({ type: 'dilation', center: c.at.slice(), scale }); spot(); };
        handle = add({ at: [c.at[0] + r, c.at[1]], name: 'Make the shape larger or smaller', color: 'GREEN', step: [0, 0], key: (dx, dy) => size(r + ((dx || dy) * tens) / 2), allow: (x, y) => { size(far(c.at, [x, y])); return null; } });
        extra = () => { plane.circle(c.at, r, { color: 'GRAY', width: 1.5 }); if (held) plane.dot(c.at, { color: 'ORANGE' }); };
      }
      draw();
    }
    Object.keys(OPS).forEach((k) => {
      if (tools[k].enabled === false) return;
      const op = OPS[k];
      buttons[k] = button(bar, drags ? op.verb : '+ ' + k[0].toUpperCase() + k.slice(1), () => {
        if (drags) { begin(tool === k ? null : k); draw(); return; }
        list.push(Object.assign({ type: k }, op.read([null, null, null, null])));
        changed();
        const inputs = rows.querySelectorAll('li:last-child input');
        if (inputs.length) inputs[0].focus();
      });
    });
    buttons.undo = button(bar, 'Undo', () => { const k = tool; begin(null); list.pop(); changed(); if (k) { begin(k); draw(); } });
    if (fixedShape) host.appendChild(element('div', 'note', 'For this question, the shape will not move.'));
    host.append(bar, act, rows);
    if (graph.showProtractor) W.protractor(plane.box, plane.w, plane.h);
    draw();
    drawList();
    buttons.undo.disabled = !list.length;
    return {
      lock(yes) { plane.lock(yes); host.querySelectorAll('.kinds button,.transformations input').forEach((b) => { b.disabled = yes; }); if (!yes) buttons.undo.disabled = !list.length; },
      score() {
        for (const k of Object.keys(OPS)) if (tools[k].required && !list.some((t) => t.type === k && valid(t) && !OPS[k].nothing(t))) return unfinished('Your transformation must use a ' + k + '.');
        const mine = now();
        if (sameShape(starting.shape, mine, correct.shape, answer)) return verdict(true);
        if (!o.gradeEmpty && mine.every((p, i) => samePlace(p, first[i]))) return unfinished('Use the graph to make a transformation.');
        return verdict(false);
      },
    };
  }

  Object.assign(W.kinds, { molecule, 'molecule-renderer': molecule, 'reaction-diagram': reaction, 'unit-input': unitInput, 'lights-puzzle': lights, simulator, transformer });
  W.inline.push('unit-input');
  root.Science = { readSmiles, placeAtoms, readQuantity, significant };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
