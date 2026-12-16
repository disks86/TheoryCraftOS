R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: graphs.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// A plane with a grid, axes and points that are moved with the pointer or with the arrow keys, and the questions made of it: grapher, interactive-graph, plotter,
// number-line and interaction. Pictures are SVG; the labels are HTML placed over it, since formulas are HTML here.
'use strict';
(function (root) {
  const esc = root.Tex.escape, near = (a, b, e) => Math.abs(a - b) < (e || 1e-4), R = (x) => Math.round(x * 100) / 100;
  const COLORS = { BLUE: '#1865a8', ORANGE: '#b85c00', PINK: '#b8326f', GREEN: '#2b6e1f', RED: '#b3241c', PURPLE: '#6b3fa0', GRAY: '#5f6368', GRAYH: '#5f6368', GOLD: '#8a6100', BLACK: '#1b1b1b', WHITE: '#ffffff' };
  const color = (name) => COLORS[String(name || '').toUpperCase()] || (/^#[0-9a-fA-F]{3,8}$/.test(name || '') ? name : COLORS.BLUE);
  const number = (x, other) => { const v = typeof x === 'number' ? x : parseFloat(x); return Number.isFinite(v) ? v : other; };
  const pair = (p, other) => (Array.isArray(p) ? [number(p[0], other[0]), number(p[1], other[1])] : other);
  const show = (x) => String(Math.round(x * 1e6) / 1e6).replace('-', '−');
  const element = (tag, name, html) => { const e = document.createElement(tag); if (name) e.className = name; if (html !== undefined) e.innerHTML = html; return e; };

  class Plane {
    // o: {range, step, gridStep, snapStep, labels, width, height, axes, picture: an element behind it all, say: what the plane is, for a reader}
    constructor(host, o) {
      this.x = pair(o.range && o.range[0], [-10, 10]);
      this.y = pair(o.range && o.range[1], [-10, 10]);
      if (!(this.x[1] > this.x[0])) this.x = [-10, 10];
      if (!(this.y[1] > this.y[0])) this.y = [-10, 10];
      this.w = o.width || 400;
      this.h = o.height || 400;
      const wide = this.x[1] - this.x[0], tall = this.y[1] - this.y[0];
      const good = (size) => { const k = Math.pow(10, Math.floor(Math.log10(size / 10))); return size / 10 / k > 5 ? 10 * k : size / 10 / k > 2 ? 5 * k : size / 10 / k > 1 ? 2 * k : k; };
      const positive = (p, other) => p.map((v, i) => (v > 0 ? v : other[i]));
      this.step = positive(pair(o.step, [good(wide), good(tall)]), [good(wide), good(tall)]);
      this.grid = positive(pair(o.gridStep, this.step), this.step);
      this.snap = positive(pair(o.snapStep, this.grid.map((g) => g / 2)), this.grid.map((g) => g / 2));
      this.points = [];
      this.box = element('div', 'plane');
      this.box.style.width = this.w + 'px';
      this.box.style.height = this.h + 'px';
      this.box.setAttribute('role', 'group');
      this.box.setAttribute('aria-label', o.say || 'Graph');
      if (o.picture) { o.picture.classList.add('plane-back'); this.box.appendChild(o.picture); }
      this.back = element('div', 'plane-layer');
      this.still = element('div', 'plane-layer');
      this.shapes = element('div', 'plane-layer');
      this.words = element('div', 'plane-layer');
      this.box.append(this.back, this.still, this.shapes, this.words);
      host.appendChild(this.box);
      this.parts = [];
      if (o.axes !== 'none') this.drawGrid(o.axes || 'graph', o.labels, o.edge);
    }
    px(x) { return ((x - this.x[0]) / (this.x[1] - this.x[0])) * this.w; }
    py(y) { return this.h - ((y - this.y[0]) / (this.y[1] - this.y[0])) * this.h; }
    svg(inner) { return '<svg width="' + this.w + '" height="' + this.h + '" viewBox="0 0 ' + this.w + ' ' + this.h + '">' + inner + '</svg>'; }
    drawGrid(kind, labels, edge) {
      let s = '';
      const line = (x1, y1, x2, y2, c, w) => { s += '<line x1="' + R(x1) + '" y1="' + R(y1) + '" x2="' + R(x2) + '" y2="' + R(y2) + '" stroke="' + c + '" stroke-width="' + w + '"/>'; };
      const along = (range, step, f) => { const n = Math.floor((range[1] + 1e-9) / step); for (let i = Math.ceil((range[0] - 1e-9) / step), k = 0; i <= n && k < 400; ++i, ++k) f(i * step); };
      if (kind !== 'axes') along(this.x, this.grid[0], (x) => line(this.px(x), 0, this.px(x), this.h, '#dcdfe3', 1));
      if (kind !== 'axes') along(this.y, this.grid[1], (y) => line(0, this.py(y), this.w, this.py(y), '#dcdfe3', 1));
      let words = '';
      if (kind === 'graph' || kind === 'axes') {
        const x0 = this.px(Math.min(Math.max(0, this.x[0]), this.x[1])), y0 = this.py(Math.min(Math.max(0, this.y[0]), this.y[1]));
        line(0, y0, this.w, y0, '#3c4043', 2);
        line(x0, 0, x0, this.h, '#3c4043', 2);
        const every = (range, step, size) => Math.max(1, Math.ceil(26 / ((step / (range[1] - range[0])) * size)));
        const ex = every(this.x, this.step[0], this.w), ey = every(this.y, this.step[1], this.h);
        along(this.x, this.step[0], (x) => { const p = this.px(x); line(p, y0 - 4, p, y0 + 4, '#3c4043', 1); if (Math.abs(x) > 1e-9 && Math.round(x / this.step[0]) % ex === 0 && p > 8 && p < this.w - 8) words += '<span class="tick tick-x" style="left:' + R(p) + 'px;top:' + R(Math.min(y0 + 4, this.h - 16)) + 'px">' + show(x) + '</span>'; });
        along(this.y, this.step[1], (y) => { const p = this.py(y); line(x0 - 4, p, x0 + 4, p, '#3c4043', 1); if (Math.abs(y) > 1e-9 && Math.round(y / this.step[1]) % ey === 0 && p > 8 && p < this.h - 8) words += '<span class="tick tick-y" style="left:' + R(Math.max(x0 - 6, 24)) + 'px;top:' + R(p) + 'px">' + show(y) + '</span>'; });
        const name = (i, other) => root.Tex.html(String(labels && labels[i] !== undefined ? labels[i] : other).replace(/^\$|\$$/g, ''));
        words += '<span class="axis" style="right:4px;top:' + R(edge ? this.h - 22 : Math.max(2, y0 - 22)) + 'px">' + name(0, 'x') + '</span><span class="axis" style="left:' + R(edge ? 4 : Math.min(x0 + 8, this.w - 40)) + 'px;top:2px">' + name(1, 'y') + '</span>';
      }
      this.back.innerHTML = this.svg(s) + words;
    }
    // --- The shapes: drawn anew as a whole with every change (begin(), the shapes, end()).
    begin() { this.parts = []; this.names = ''; }
    end() { this.shapes.innerHTML = this.svg(this.parts.join('')); this.words.innerHTML = this.names; }
    // What draw() makes stays under everything that is drawn later.
    fixed(draw) { this.begin(); draw(); this.still.innerHTML = this.svg(this.parts.join('')) + this.names; }
    path(list, o) {
      if (list.length < 2) return;
      const d = list.map((p, i) => (i ? 'L' : 'M') + R(this.px(p[0])) + ' ' + R(this.py(p[1]))).join('') + (o.closed ? 'Z' : '');
      this.parts.push('<path d="' + d + '" fill="' + (o.fill ? color(o.paint || o.color) : 'none') + '"' + (o.fill ? ' fill-opacity="' + o.fill + '"' : '') + ' stroke="' + (o.none ? 'none' : color(o.color)) + '" stroke-width="' + (o.width || 2.5) + '"' + (o.dash ? ' stroke-dasharray="' + esc(o.dash) + '"' : '') + '/>');
    }
    segment(a, b, o) {
      this.path([a, b], o);
      if (o.arrow) {
        const dx = this.px(b[0]) - this.px(a[0]), dy = this.py(b[1]) - this.py(a[1]), l = Math.hypot(dx, dy) || 1, ux = dx / l, uy = dy / l, x = this.px(b[0]), y = this.py(b[1]);
        this.parts.push('<path d="M' + R(x) + ' ' + R(y) + 'L' + R(x - 11 * ux + 5 * uy) + ' ' + R(y - 11 * uy - 5 * ux) + 'L' + R(x - 11 * ux - 5 * uy) + ' ' + R(y - 11 * uy + 5 * ux) + 'Z" fill="' + color(o.color) + '"/>');
      }
    }
    // The line through a and b as far as the plane goes (from a on only, for a ray).
    line(a, b, o) {
      const dx = b[0] - a[0], dy = b[1] - a[1];
      if (near(dx, 0, 1e-12) && near(dy, 0, 1e-12)) return;
      let low = o.ray ? 0 : -Infinity, high = Infinity;
      for (const [p, d, range] of [[a[0], dx, this.x], [a[1], dy, this.y]]) {
        if (Math.abs(d) < 1e-12) { if (p < range[0] || p > range[1]) return; continue; }
        const s = (range[0] - p) / d, t = (range[1] - p) / d;
        low = Math.max(low, Math.min(s, t));
        high = Math.min(high, Math.max(s, t));
      }
      if (low < high) this.segment([a[0] + low * dx, a[1] + low * dy], [a[0] + high * dx, a[1] + high * dy], o);
    }
    curve(f, o) {
      const from = Math.max(this.x[0], number(o.from, this.x[0])), to = Math.min(this.x[1], number(o.to, this.x[1])), n = 240, tall = this.y[1] - this.y[0];
      let run = [], last = NaN;
      const flush = () => { this.path(run, o); run = []; };
      for (let i = 0; i <= n; ++i) {
        const x = from + ((to - from) * i) / n, y = f(x);
        if (!Number.isFinite(y) || Math.abs(y - last) > tall * 3) flush();
        if (Number.isFinite(y)) { run.push([x, Math.min(Math.max(y, this.y[0] - tall), this.y[1] + tall)]); if (y < this.y[0] - tall || y > this.y[1] + tall) { flush(); } }
        last = y;
      }
      flush();
    }
    circle(c, r, o) { this.parts.push('<ellipse cx="' + R(this.px(c[0])) + '" cy="' + R(this.py(c[1])) + '" rx="' + R((r / (this.x[1] - this.x[0])) * this.w) + '" ry="' + R((r / (this.y[1] - this.y[0])) * this.h) + '" fill="' + color(o.color) + '" fill-opacity="' + (o.fill || 0) + '" stroke="' + color(o.color) + '" stroke-width="' + (o.width || 2.5) + '"/>'); }
    dot(p, o) { this.parts.push('<circle cx="' + R(this.px(p[0])) + '" cy="' + R(this.py(p[1])) + '" r="' + (o.size || 5) + '" fill="' + color(o.color) + '"/>'); }
    label(text, p, o) { this.names += '<span class="plane-label" style="left:' + R(this.px(p[0])) + 'px;top:' + R(this.py(p[1])) + 'px;color:' + color((o && o.color) || 'BLACK') + '">' + root.Tex.html(text) + '</span>'; }

    // A point to move. o: {at: [x, y], name, color, allow(x, y) -> [x, y] or null, moved(), axis: 'x' | 'y', step: [x, y]}. Returns {at, set, remove}.
    point(o) {
      const plane = this, handle = element('button', 'handle');      // (a button: what else takes the keys differs from browser to browser)
      const self = { at: o.at.slice(), handle };
      const snap = (v, step, range) => Math.min(Math.max(Math.round(v / step) * step, Math.ceil((range[0] - 1e-9) / step) * step), Math.floor((range[1] + 1e-9) / step) * step);
      handle.type = 'button';
      handle.setAttribute('role', 'slider');
      handle.style.background = color(o.color);
      const place = () => {
        handle.style.left = R(plane.px(self.at[0])) + 'px';
        handle.style.top = R(plane.py(self.at[1])) + 'px';
        const said = o.axis === 'x' ? show(self.at[0]) : o.axis === 'y' ? show(self.at[1]) : '(' + show(self.at[0]) + ', ' + show(self.at[1]) + ')';
        handle.setAttribute('aria-label', o.name || 'Point');
        handle.setAttribute('aria-valuetext', said);
        handle.setAttribute('aria-valuenow', String(R(o.axis === 'y' ? self.at[1] : self.at[0])));
        handle.title = (o.name || 'Point') + ' ' + said;
      };
      const step = o.step || plane.snap, places = (p) => Math.abs(p[0] - self.at[0]) < 1e-9 && Math.abs(p[1] - self.at[1]) < 1e-9;
      self.set = (x, y) => { self.at = [x, y]; place(); };
      self.go = (x, y) => {
        let p = [o.axis === 'y' ? self.at[0] : step[0] ? snap(x, step[0], plane.x) : Math.min(Math.max(x, plane.x[0]), plane.x[1]), o.axis === 'x' ? self.at[1] : step[1] ? snap(y, step[1], plane.y) : Math.min(Math.max(y, plane.y[0]), plane.y[1])];
        p = p.map((v) => Math.round(v * 1e9) / 1e9);
        if (o.allow) p = o.allow(p[0], p[1], self);
        if (!p || places(p)) return false;
        self.at = p;
        place();
        if (o.moved) o.moved(self);
        return true;
      };
      self.remove = () => { handle.remove(); plane.points = plane.points.filter((p) => p !== self); };
      let held = null;
      handle.addEventListener('pointerdown', (e) => {
        if (plane.locked || e.button) return;
        self.dragged = false;
        held = { x: e.clientX - plane.px(self.at[0]), y: e.clientY - plane.py(self.at[1]) };
        handle.setPointerCapture(e.pointerId);
        handle.focus();
        e.preventDefault();
      });
      handle.addEventListener('pointermove', (e) => {
        if (!held) return;
        self.dragged = true;
        self.go(plane.x[0] + ((e.clientX - held.x) / plane.w) * (plane.x[1] - plane.x[0]), plane.y[0] + ((plane.h - (e.clientY - held.y)) / plane.h) * (plane.y[1] - plane.y[0]));
      });
      const drop = () => { held = null; };
      handle.addEventListener('pointerup', drop);
      handle.addEventListener('pointercancel', drop);
      handle.addEventListener('keydown', (e) => {
        const d = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, 1], ArrowDown: [0, -1] }[e.key];
        if (!d || plane.locked) return;
        e.preventDefault();
        const k = e.shiftKey ? 5 : 1, s = step.map((v, i) => v || (i ? plane.y[1] - plane.y[0] : plane.x[1] - plane.x[0]) / 100);
        const dx = o.axis === 'y' ? 0 : d[0] || (o.axis === 'x' ? d[1] : 0), dy = o.axis === 'x' ? 0 : d[1] || (o.axis === 'y' ? d[0] : 0);
        if (o.key) { o.key(dx * k, dy * k, self); return; }
        for (let n = k; n < k + 24; ++n) if (self.go(self.at[0] + dx * s[0] * n, self.at[1] + dy * s[1] * n)) break;      // (over a place where it may not be)
      });
      place();
      this.box.appendChild(handle);
      this.points.push(self);
      return self;
    }
    lock(yes) { this.locked = yes; this.points.forEach((p) => p.handle.setAttribute('aria-disabled', yes ? 'true' : 'false')); }
  }

  // --- The kinds of functions a graph can be of: y from x, from the points (and the asymptote) that make it.
  const FUNCTIONS = {
    linear: { name: 'Linear', f: (p) => { const m = (p[1][1] - p[0][1]) / (p[1][0] - p[0][0]); return (x) => p[0][1] + m * (x - p[0][0]); } },
    quadratic: { name: 'Quadratic', f: (p) => { const a = (p[1][1] - p[0][1]) / Math.pow(p[1][0] - p[0][0], 2); return (x) => a * Math.pow(x - p[0][0], 2) + p[0][1]; } },
    absolute_value: { name: 'Absolute value', f: (p) => { const m = (p[1][1] - p[0][1]) / Math.abs(p[1][0] - p[0][0]); return (x) => m * Math.abs(x - p[0][0]) + p[0][1]; } },
    sinusoid: { name: 'Sinusoid', f: (p) => { const b = Math.PI / (2 * (p[1][0] - p[0][0])); return (x) => (p[1][1] - p[0][1]) * Math.sin(b * (x - p[0][0])) + p[0][1]; } },
    tangent: { name: 'Tangent', f: (p) => { const b = Math.PI / (4 * (p[1][0] - p[0][0])); return (x) => (Math.abs(Math.cos(b * (x - p[0][0]))) < 1e-9 ? NaN : (p[1][1] - p[0][1]) * Math.tan(b * (x - p[0][0])) + p[0][1]); } },
    exponential: { name: 'Exponential', asymptote: 'y', f: (p, q) => { const c = q[0][1], b = Math.log((p[1][1] - c) / (p[0][1] - c)) / (p[1][0] - p[0][0]); return (x) => (p[0][1] - c) * Math.exp(b * (x - p[0][0])) + c; } },
    logarithm: { name: 'Logarithm', asymptote: 'x', f: (p, q) => { const c = q[0][0], b = (p[1][1] - p[0][1]) / Math.log((p[1][0] - c) / (p[0][0] - c)); return (x) => ((x - c) / (p[0][0] - c) > 0 ? b * Math.log((x - c) / (p[0][0] - c)) + p[0][1] : NaN); } },
  };
  // May these points make such a function? (Not two over one another, not level where that makes no curve, not across the asymptote.)
  function allowed(type, p, q) {
    if (near(p[0][0], p[1][0], 1e-9)) return false;
    if (type === 'linear') return true;
    if (type === 'exponential') return !near(p[0][1], p[1][1], 1e-9) && (p[0][1] - q[0][1]) * (p[1][1] - q[0][1]) > 1e-12;
    if (type === 'logarithm') return !near(p[0][1], p[1][1], 1e-9) && (p[0][0] - q[0][0]) * (p[1][0] - q[0][0]) > 1e-12;
    return !near(p[0][1], p[1][1], 1e-9);
  }
  function sameCurve(f, g, range) {
    let seen = 0;
    for (let i = 0; i <= 60; ++i) {
      const x = range[0] + ((range[1] - range[0]) * (i + 0.137)) / 61, a = f(x), b = g(x);
      if (!Number.isFinite(a) && !Number.isFinite(b)) continue;
      if (!Number.isFinite(a) || !Number.isFinite(b) || Math.abs(a - b) > 1e-4 * Math.max(1, Math.abs(a))) return false;
      ++seen;
    }
    return seen > 2;
  }
  const at = (plane, u, v) => {      // a place of the plane on its snap grid, from 0..1
    const k = (range, t, s) => Math.round((range[0] + (range[1] - range[0]) * t) / s) * s;
    return [k(plane.x, u, plane.snap[0]), k(plane.y, v, plane.snap[1])];
  };
  function planeOf(host, o, ctx, say) {
    const g = o || {}, b = g.backgroundImage, marks = g.markings;
    const box = g.box && number(g.box[0], 0) > 100 ? [Math.min(number(g.box[0]), 480), Math.min(number(g.box[1], 400), 480)] : [400, 400];
    let picture = null;
    if (b && b.url) {
      picture = element('div', '', ctx.image(b.url, ''));
      const im = picture.querySelector('img');
      if (im && b.width) { im.width = Math.round((number(b.width, 400) * box[0]) / 400); }
    }
    return new Plane(host, { range: g.range, step: g.step, gridStep: g.gridStep, snapStep: g.snapStep, labels: g.labels, width: box[0], height: box[1], axes: marks === 'none' ? 'none' : marks === 'grid' ? 'grid' : marks === 'axes' ? 'axes' : 'graph', edge: g.labelLocation === 'alongEdge', picture, say });
  }
  const UNMOVED = { kind: 'unfinished', message: 'Move the points of the graph to answer.' };
  const verdict = (yes) => ({ kind: yes ? 'right' : 'wrong' });

  function grapher(host, o, ctx) {
    const plane = planeOf(host, o.graph, ctx, 'Graph to draw a function on');
    const types = (o.availableTypes || [o.correct && o.correct.type]).filter((t) => FUNCTIONS[t]);
    let type = types.length === 1 ? types[0] : null, points = [], line = [], moved = false;
    const draw = () => {
      plane.begin();
      if (type) {
        if (line.length) plane.line(line[0].at, line[1].at, { color: 'GRAY', dash: '6 4', width: 2 });
        plane.curve(FUNCTIONS[type].f(points.map((p) => p.at), line.map((p) => p.at)), { color: 'BLUE' });
      }
      plane.end();
    };
    const choose = (t) => {
      points.concat(line).forEach((p) => p.remove());
      type = t; points = []; line = [];
      if (!t) { draw(); return; }
      const kind = FUNCTIONS[t], start = { exponential: [[0.5, 0.55], [0.75, 0.75]], logarithm: [[0.55, 0.5], [0.75, 0.75]] }[t] || [[0.5, 0.5], [0.75, 0.75]];
      const touched = () => { moved = true; draw(); ctx.changed(); };
      const list = () => points.map((p) => p.at);
      if (kind.asymptote) {
        const y = kind.asymptote === 'y', place = y ? [[0.25, 0.5], [0.9, 0.5]] : [[0.5, 0.1], [0.5, 0.9]];
        line = place.slice(0, 1).map((p) => plane.point({ at: at(plane, p[0], p[1]), name: 'Asymptote', color: 'GRAY', axis: y ? 'y' : 'x', moved: () => { line[1].at = y ? [line[0].at[0] + 1, line[0].at[1]] : [line[0].at[0], line[0].at[1] + 1]; touched(); }, allow: (x, v) => (points.length === 2 && !allowed(t, list(), [[x, v]]) ? null : [x, v]) }));
        line.push({ at: y ? [line[0].at[0] + 1, line[0].at[1]] : [line[0].at[0], line[0].at[1] + 1], remove() {} });
        if (y) start.forEach((s) => { s[1] = Math.max(s[1], 0.55); }); else start.forEach((s) => { s[0] = Math.max(s[0], 0.55); });
      }
      start.forEach((s, i) => {
        const other = () => points[1 - i];
        points.push(plane.point({ at: at(plane, s[0], s[1]), name: 'Point ' + (i + 1), color: 'BLUE', moved: touched, allow: (x, y) => (other() && !allowed(t, i ? [other().at, [x, y]] : [[x, y], other().at], line.map((p) => p.at)) ? null : [x, y]) }));
      });
      draw();
    };
    if (types.length > 1) {
      const bar = element('div', 'kinds');
      bar.setAttribute('role', 'group');
      bar.setAttribute('aria-label', 'Kind of function');
      types.forEach((t) => {
        const b = element('button', 'small', esc(FUNCTIONS[t].name));
        b.type = 'button';
        b.setAttribute('aria-pressed', 'false');
        b.addEventListener('click', () => { bar.querySelectorAll('button').forEach((k) => k.setAttribute('aria-pressed', k === b ? 'true' : 'false')); moved = true; choose(t); ctx.changed(); });
        bar.appendChild(b);
      });
      host.insertBefore(bar, host.firstChild);
    }
    if (o.static && o.correct && FUNCTIONS[o.correct.type] && (o.correct.coords || []).length === 2) {      // (it only shows something: the answer)
      const c = o.correct;
      choose(c.type);
      if (line.length) { const q = asymptoteOf(c.type, c.asymptote); line[0].set(q[0][0], q[0][1]); line[1].at = q[1]; }
      points.forEach((p, i) => p.set(c.coords[i][0], c.coords[i][1]));
      draw();
    } else choose(type);
    return {
      lock: (yes) => { plane.lock(yes); host.querySelectorAll('.kinds button').forEach((b) => { b.disabled = yes; }); },
      score() {
        if (!type) return { kind: 'unfinished', message: 'Choose the kind of function first.' };
        if (!moved) return UNMOVED;
        const c = o.correct;
        if (!c || c.type !== type || !c.coords) return verdict(false);
        return verdict(sameCurve(FUNCTIONS[type].f(points.map((p) => p.at), line.map((p) => p.at)), FUNCTIONS[type].f(c.coords, asymptoteOf(type, c.asymptote)), plane.x));
      },
    };
  }

  // --- interactive-graph
  const through3 = (p) => {      // the parabola through three points
    const [[a, d], [b, e], [c, f]] = p, n = (a - b) * (a - c) * (b - c);
    const A = (c * (e - d) + b * (d - f) + a * (f - e)) / n, B = (c * c * (d - e) + b * b * (f - d) + a * a * (e - f)) / n, C = (b * c * (b - c) * d + c * a * (c - a) * e + a * b * (a - b) * f) / n;
    return (x) => A * x * x + B * x + C;
  };
  const asymptoteOf = (type, v) => {      // a number, or two points on it as older exercises have it: as two points
    const at = Array.isArray(v) ? number((v[0] || [])[type === 'exponential' ? 1 : 0], 0) : number(v, 0);
    return type === 'exponential' ? [[0, at], [1, at]] : [[at, 0], [at, 1]];
  };
  const around = (a, b) => { const t = Math.abs(a - b) % (2 * Math.PI); return Math.min(t, 2 * Math.PI - t); };      // between two directions
  const samePoint = (a, b) => near(a[0], b[0]) && near(a[1], b[1]);
  function sameSet(a, b, same) {      // in any order
    if (a.length !== b.length) return false;
    const left = b.slice();
    return a.every((x) => { const i = left.findIndex((y) => same(x, y)); if (i < 0) return false; left.splice(i, 1); return true; });
  }
  const sameLine = (a, b) => { const c = (p, q, r) => (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]); return near(c(a[0], a[1], b[0]), 0, 1e-3) && near(c(a[0], a[1], b[1]), 0, 1e-3); };
  const sameSegment = (a, b) => sameSet(a, b, samePoint);
  const turn = (a, v, b) => { let t = Math.atan2(b[1] - v[1], b[0] - v[0]) - Math.atan2(a[1] - v[1], a[0] - v[0]); if (t < 0) t += 2 * Math.PI; return t; };      // from a to b, against the clock
  function corners(p) { return p.map((v, i) => { const t = turn(p[(i + 1) % p.length], v, p[(i + p.length - 1) % p.length]); return t > Math.PI ? 2 * Math.PI - t : t; }); }
  const sides = (p) => p.map((v, i) => { const w = p[(i + 1) % p.length]; return Math.hypot(v[0] - w[0], v[1] - w[1]); });
  function samePolygon(mine, right, how) {
    if (mine.length !== right.length) return false;
    if (how !== 'similar' && how !== 'congruent' && how !== 'approx') return sameSet(mine, right, samePoint);
    const n = right.length, a1 = corners(mine), s1 = sides(mine), error = how === 'approx' ? 0.1 : 1e-4;      // (of the sides; the angles are exact)
    for (const r of [right, right.slice().reverse()]) {
      const a2 = corners(r), s2 = sides(r);
      for (let k = 0; k < n; ++k) {
        const ratio = how === 'similar' ? s1[0] / s2[k % n] : 1;
        if (a1.every((a, i) => near(a, a2[(i + k) % n], 1e-3)) && s1.every((s, i) => near(s, ratio * s2[(i + k) % n], error * (how === 'approx' ? 1 : Math.max(1, s))))) return true;
      }
    }
    return false;
  }
  // Where a corner may be so that the angles of the corners beside it are whole degrees, or the sides to it have whole lengths; null if nowhere near `to`.
  const back = (p, i, n) => p[(i + n + p.length) % p.length];
  function wholeAngles(p, i, to) {
    const ray = (v, far) => { const base = Math.atan2(far[1] - v[1], far[0] - v[0]); let t = Math.atan2(to[1] - v[1], to[0] - v[0]) - base; t = Math.atan2(Math.sin(t), Math.cos(t)); const d = Math.round((t * 180) / Math.PI); return Math.abs(d) < 1 || Math.abs(d) > 179 ? null : base + (d * Math.PI) / 180; };
    const a = back(p, i, -1), b = back(p, i, 1), s = ray(a, back(p, i, -2)), t = ray(b, back(p, i, 2));
    if (s === null || t === null) return null;
    const cross = Math.sin(t - s);
    if (Math.abs(cross) < 1e-6) return null;
    const k = ((b[0] - a[0]) * Math.sin(t) - (b[1] - a[1]) * Math.cos(t)) / cross, m = ((b[0] - a[0]) * Math.sin(s) - (b[1] - a[1]) * Math.cos(s)) / cross;
    return k > 0 && m > 0 ? [a[0] + k * Math.cos(s), a[1] + k * Math.sin(s)] : null;
  }
  function wholeSides(p, i, to) {
    const a = back(p, i, -1), b = back(p, i, 1), d = Math.hypot(b[0] - a[0], b[1] - a[1]), r = Math.round(Math.hypot(to[0] - a[0], to[1] - a[1])), q = Math.round(Math.hypot(to[0] - b[0], to[1] - b[1]));
    if (d < 1e-9 || r < 1 || q < 1 || r + q <= d || Math.abs(r - q) >= d) return null;
    const x = (r * r - q * q + d * d) / (2 * d), u = [(b[0] - a[0]) / d, (b[1] - a[1]) / d], y = Math.sqrt(Math.max(0, r * r - x * x)) * (u[0] * (to[1] - a[1]) - u[1] * (to[0] - a[0]) < 0 ? -1 : 1);
    return [a[0] + x * u[0] - y * u[1], a[1] + x * u[1] + y * u[0]];
  }
  // What an author has drawn on the plane and nobody can move.
  const WEIGHTS = { thin: 1, medium: 2, thick: 4 }, FILLS = { none: 0, white: 1, translucent: 0.4, solid: 1 };
  function lockedFigures(plane, list, ctx) {
    const xy = (p) => pair(p, [0, 0]), said = [];
    const words = (l) => { const p = xy(l.coord); plane.names += '<span class="plane-label locked at-below-right ' + (/^(small|large)$/.test(l.size) ? l.size : 'medium') + '" style="left:' + R(plane.px(p[0])) + 'px;top:' + R(plane.py(p[1])) + 'px;color:' + color(l.color || 'GRAYH') + '">' + root.Markdown.inline(String(l.text || ''), ctx.marks) + '</span>'; };
    const spot = (p, paint, filled) => plane.parts.push('<circle cx="' + R(plane.px(p[0])) + '" cy="' + R(plane.py(p[1])) + '" r="5" fill="' + (filled === false ? '#ffffff' : color(paint)) + '" stroke="' + color(paint) + '" stroke-width="2"/>');
    plane.fixed(() => (list || []).forEach((f) => {
      const w = WEIGHTS[f.weight] || 2, look = { color: f.color, width: w, dash: (f.lineStyle || f.strokeStyle) === 'dashed' ? 4 * w + ' ' + 3 * w : '' };
      switch (f.type) {
        case 'point': spot(xy(f.coord), f.color, f.filled); break;
        case 'line': {
          const ends = (f.points || []).map((p) => xy(p.coord));
          if (ends.length < 2) break;
          if (f.kind === 'segment') plane.segment(ends[0], ends[1], look);
          else { plane.line(ends[0], ends[1], Object.assign({ ray: f.kind === 'ray', arrow: true }, look)); if (f.kind !== 'ray') plane.line(ends[1], ends[0], Object.assign({ ray: true, arrow: true }, look)); }
          if (f.showPoint1) spot(ends[0], f.points[0].color || f.color, f.points[0].filled);
          if (f.showPoint2) spot(ends[1], f.points[1].color || f.color, f.points[1].filled);
          break;
        }
        case 'vector': { const ends = (f.points || []).map(xy); if (ends.length === 2) plane.segment(ends[0], ends[1], Object.assign({ arrow: true }, look)); break; }
        case 'ellipse': case 'polygon': {
          let run = (f.points || []).map(xy);
          if (f.type === 'ellipse') {
            const c = xy(f.center), r = pair(f.radius, [1, 1]), a = number(f.angle, 0);      // (turned against the clock, in radians)
            run = [];
            for (let i = 0; i < 72; ++i) { const t = (i * Math.PI) / 36, x = r[0] * Math.cos(t), y = r[1] * Math.sin(t); run.push([c[0] + x * Math.cos(a) - y * Math.sin(a), c[1] + x * Math.sin(a) + y * Math.cos(a)]); }
          }
          plane.path(run, Object.assign({}, look, { closed: true, fill: FILLS[f.fillStyle] || 0, paint: f.fillStyle === 'white' ? 'WHITE' : f.color, none: f.strokeStyle === 'none' }));
          if (f.showVertices) run.forEach((p) => spot(p, f.color));
          break;
        }
        case 'function': {
          const g = root.Algebra.compile(f.equation, []), d = f.domain || [], limit = (v, other) => (v === null || v === undefined ? other : number(v, other)), of = f.directionalAxis === 'y' ? plane.y : plane.x;
          let from = limit(d[0], -Infinity), to = limit(d[1], Infinity);
          if (from > to) { from = -Infinity; to = Infinity; }
          if (f.directionalAxis !== 'y') { plane.curve((x) => g({ x }), Object.assign({ from, to }, look)); break; }
          from = Math.max(from, of[0]); to = Math.min(to, of[1]);
          let run = [];
          for (let i = 0; i <= 240 && from < to; ++i) { const y = from + ((to - from) * i) / 240, x = g({ y }); if (Number.isFinite(x) && Math.abs(x - (plane.x[0] + plane.x[1]) / 2) < 2 * (plane.x[1] - plane.x[0])) run.push([x, y]); else { plane.path(run, look); run = []; } }
          plane.path(run, look);
          break;
        }
        case 'label': words(f); break;
        default: break;
      }
      (f.labels || []).forEach(words);
      if (f.ariaLabel) said.push(String(f.ariaLabel));
    }));
    return said;
  }
  function interactiveGraph(host, o, ctx) {
    const c = o.correct || {}, g = o.graph || {}, type = c.type || g.type || 'linear', plane = planeOf(host, o, ctx, o.fullGraphAriaLabel || 'Graph to draw on');
    const figures = lockedFigures(plane, o.lockedFigures, ctx).concat(o.fullGraphAriaDescription ? [String(o.fullGraphAriaDescription)] : []);
    if (figures.length) plane.box.title = figures.join('. ');
    const given = g.type && g.type !== type ? {} : g, sure = o.static && c.type ? c : given.coords || given.coord || given.center ? given : given.startCoords || {};      // (where the points stand at first; a graph that only shows something shows the answer)
    const begin = Array.isArray(sure) ? sure : sure.coords || (sure.coord ? [sure.coord] : []), flat = begin.length && Array.isArray(begin[0]) && Array.isArray(begin[0][0]) ? [].concat(...begin) : begin;
    const count = (n, other) => (n === 'unlimited' ? 0 : Math.round(number(n, 0)) > 0 ? Math.round(number(n, 0)) : other);
    let moved = false, points = [], radius = null, closed = false, tools = null, line = null;
    const pts = () => points.map((p) => p.at), touched = () => { moved = true; draw(); ctx.changed(); };
    const onSide = (q, r, i) => around(Math.atan2(q[1] - r[1][1], q[0] - r[1][0]), Math.atan2(r[i][1] - r[1][1], r[i][0] - r[1][0])) < 1e-2;
    const apart = type === 'linear-system' || type === 'segment';      // (two lines may cross in a point of both; the two points of one line may not be one)
    const free = (self, x, y) => !points.some((p, i) => p !== self && (!apart || !self || i >> 1 === points.indexOf(self) >> 1) && samePoint(p.at, [x, y]));
    const add = (p, name, paint, allow) => { const made = plane.point({ at: p, name, color: paint || 'BLUE', moved: touched, allow: (x, y, self) => (allow ? allow(x, y, self) : free(self, x, y) ? [x, y] : null) }); points.push(made); return made; };
    const first = (list, whole) => (flat.length >= list.length ? flat.slice(0, list.length).map((p) => pair(p, [0, 0])) : list.map((p) => (whole ? p : at(plane, p[0], p[1]))));
    const named = (i, other) => (Array.isArray(g.pointLabels) && g.pointLabels[i] ? String(g.pointLabels[i]) : other);
    const starts = (list) => first(list).forEach((p, i) => add(p, named(i, 'Point ' + (i + 1))));
    const pairs = () => { const p = pts(), out = []; for (let i = 0; i + 1 < p.length; i += 2) out.push([p[i], p[i + 1]]); return out; };
    function draw() {
      const p = pts();
      plane.begin();
      switch (type) {
        case 'linear': plane.line(p[0], p[1], { color: 'BLUE' }); break;
        case 'linear-system': pairs().forEach((l, i) => plane.line(l[0], l[1], { color: i ? 'ORANGE' : 'BLUE' })); break;
        case 'ray': plane.line(p[0], p[1], { color: 'BLUE', ray: true, arrow: true }); break;
        case 'segment': pairs().forEach((l) => plane.segment(l[0], l[1], { color: 'BLUE' })); break;
        case 'quadratic': plane.curve(through3(p), { color: 'BLUE' }); break;
        case 'sinusoid': case 'tangent': case 'absolute-value': plane.curve(FUNCTIONS[type.replace('-', '_')].f(p), { color: 'BLUE' }); break;
        case 'exponential': case 'logarithm': plane.line(line.at, type === 'exponential' ? [line.at[0] + 1, line.at[1]] : [line.at[0], line.at[1] + 1], { color: 'GRAY', dash: '6 4', width: 2 }); plane.curve(FUNCTIONS[type].f(p, asymptote()), { color: 'BLUE' }); break;
        case 'vector': plane.segment(p[0], p[1], { color: 'BLUE', arrow: true, width: 3 }); break;
        case 'circle': plane.circle(p[0], Math.abs(radius.at[0] - p[0][0]), { color: 'BLUE', fill: 0.08 }); break;
        case 'polygon':
          plane.path(p, { color: 'BLUE', closed, fill: closed ? 0.1 : 0 });
          if (closed && (c.showSides || g.showSides)) sides(p).forEach((s, i) => { const q = p[(i + 1) % p.length]; plane.label(String(Math.round(s * 10) / 10), [(p[i][0] + q[0]) / 2, (p[i][1] + q[1]) / 2]); });
          if (closed && (c.showAngles || g.showAngles)) { const m = [p.reduce((s, q) => s + q[0], 0) / p.length, p.reduce((s, q) => s + q[1], 0) / p.length]; corners(p).forEach((a, i) => plane.label(Math.round((a * 180) / Math.PI) + '^\\circ', [p[i][0] + (m[0] - p[i][0]) * 0.25, p[i][1] + (m[1] - p[i][1]) * 0.25])); }
          break;
        case 'angle': {
          plane.line(p[1], p[0], { color: 'BLUE', ray: true, arrow: true });
          plane.line(p[1], p[2], { color: 'BLUE', ray: true, arrow: true });
          const t = degrees(p), from = Math.atan2(p[2][1] - p[1][1], p[2][0] - p[1][0]), r = (plane.x[1] - plane.x[0]) / 14, arc = [];
          const back = turn(p[2], p[1], p[0]), way = near((back * 180) / Math.PI, t, 0.01) ? back : back - 2 * Math.PI;
          for (let i = 0; i <= 24; ++i) arc.push([p[1][0] + r * Math.cos(from + (way * i) / 24), p[1][1] + r * Math.sin(from + (way * i) / 24)]);
          plane.path(arc, { color: 'GRAY', width: 1.5 });
          if (c.showAngles || g.showAngles) plane.label(Math.round(t) + '^\\circ', [p[1][0] + 1.9 * r * Math.cos(from + way / 2), p[1][1] + 1.9 * r * Math.sin(from + way / 2)]);
          break;
        }
        default: break;
      }
      if (g.showPointLabels) p.forEach((q, i) => { if (named(i, '')) plane.label('\\text{' + named(i, '').replace(/[\\{}$]/g, '') + '}', [q[0], q[1] + (plane.y[1] - plane.y[0]) / 22]); });
      plane.end();
    }
    const asymptote = () => asymptoteOf(type, type === 'exponential' ? line.at[1] : line.at[0]);
    const degrees = (p) => { const t = (turn(p[2], p[1], p[0]) * 180) / Math.PI; return reflex || t <= 180 ? t : 360 - t; }, reflex = Boolean(c.allowReflexAngles || g.allowReflexAngles);
    // points as many as the learner likes: a click on the plane adds one
    const many = (what) => {
      tools = element('div', 'kinds');
      const button = (text, f) => { const b = element('button', 'small', text); b.type = 'button'; b.addEventListener('click', () => { f(); ctx.changed(); }); tools.appendChild(b); return b; };
      const put = (x, y) => { if (points.length < 20 && free(null, x, y) && !closed) { const made = add([x, y], named(points.length, 'Point ' + (points.length + 1))); made.handle.focus(); if (what === 'polygon' && points.length === 1) made.handle.addEventListener('click', () => { if (!made.dragged && !plane.locked) close(); }); touched(); } };
      const close = () => { if (points.length > 2 && !closed) { closed = true; touched(); } };      // (as a press on the first point does)
      button('Add a point', () => { for (let i = 0; i < 100; ++i) { const p = at(plane, 0.5 + 0.08 * (i % 5), 0.5 + 0.08 * Math.floor(i / 5)); if (free(null, p[0], p[1])) { put(p[0], p[1]); return; } } });
      button('Remove the last point', () => { if (closed) closed = false; else if (points.length) points[points.length - 1].remove(), points.pop(); touched(); });
      if (what === 'polygon') button('Close the shape', close);
      flat.forEach((p) => { const q = pair(p, [0, 0]); if (points.length < 20 && free(null, q[0], q[1])) add(q, named(points.length, 'Point ' + (points.length + 1))); });
      closed = what === 'polygon' && points.length > 2;
      plane.box.addEventListener('click', (e) => {
        if (plane.locked || (e.target.closest && e.target.closest('.handle'))) return;
        const b = plane.box.getBoundingClientRect(), s = plane.snap, x = plane.x[0] + ((e.clientX - b.left) / plane.w) * (plane.x[1] - plane.x[0]), y = plane.y[1] - ((e.clientY - b.top) / plane.h) * (plane.y[1] - plane.y[0]);
        put(Math.round(x / s[0]) * s[0], Math.round(y / s[1]) * s[1]);
      });
      host.appendChild(tools);
    };
    let supported = true;
    switch (type) {
      case 'linear': case 'ray': starts([[0.25, 0.75], [0.75, 0.75]]); break;
      case 'linear-system': starts([[0.25, 0.75], [0.75, 0.75], [0.25, 0.25], [0.75, 0.25]]); break;
      case 'segment': { const n = Math.min(10, count(g.numSegments || c.numSegments, (c.coords && Array.isArray((c.coords[0] || [])[0]) && c.coords.length) || 1)), list = []; for (let i = 0; i < n; ++i) list.push([0.25, 1 - (i + 1) / (n + 1)], [0.75, 1 - (i + 1) / (n + 1)]); starts(list); break; }
      case 'quadratic': { const f = (x, y, self) => (points.some((p) => p !== self && near(p.at[0], x)) ? null : [x, y]); first([[0.25, 0.75], [0.5, 0.25], [0.75, 0.75]]).forEach((p, i) => add(p, named(i, 'Point ' + (i + 1)), 'BLUE', f)); break; }
      case 'sinusoid': case 'tangent': case 'absolute-value': { const f = (x, y, self) => (points.some((p) => p !== self && near(p.at[0], x)) ? null : [x, y]); first([[0.5, 0.5], type === 'sinusoid' ? [0.65, 0.6] : [0.75, 0.75]]).forEach((p, i) => add(p, named(i, 'Point ' + (i + 1)), 'BLUE', f)); break; }
      case 'exponential': case 'logarithm': {
        const up = type === 'exponential', value = asymptoteOf(type, sure.asymptote)[0][up ? 1 : 0], known = flat.length > 1 && sure.asymptote !== undefined && sure.asymptote !== null;
        const base = at(plane, 0.5, 0.5), k = plane.snap, list = known ? first([[0, 0], [0, 0]]) : up ? [[0.5, 0.6], [0.75, 0.75]].map((p) => at(plane, p[0], p[1])) : [[0.6, 0.55], [0.75, 0.75]].map((p) => at(plane, p[0], p[1]));
        let place = known ? value : up ? Math.min(Math.max(0, plane.y[0]), list[0][1] - k[1]) : Math.min(Math.max(0, plane.x[0]), list[0][0] - k[0]);
        if (!known && !allowed(type, list, asymptoteOf(type, place))) place = up ? list[0][1] - k[1] : list[0][0] - k[0];
        line = plane.point({ at: up ? [plane.x[0] + (plane.x[1] - plane.x[0]) * 0.1, place] : [place, plane.y[0] + (plane.y[1] - plane.y[0]) * 0.1], name: 'Asymptote', color: 'GRAY', axis: up ? 'y' : 'x', moved: touched, allow: (x, y) => (points.length === 2 && !allowed(type, pts(), asymptoteOf(type, up ? y : x)) ? null : [x, y]) });
        list.forEach((p, i) => add(p, named(i, 'Point ' + (i + 1)), 'BLUE', (x, y) => (points[1 - i] && !allowed(type, i ? [points[0].at, [x, y]] : [[x, y], points[1].at], asymptote()) ? null : [x, y])));
        break;
      }
      case 'vector': first([[0.6, 0.6], [0.85, 0.85]]).forEach((p, i) => add(p, named(i, i ? 'Tip of the arrow' : 'Tail of the arrow'))); break;
      case 'circle': {
        const r0 = number(sure.radius, 0) > 0 ? number(sure.radius) : Math.max(plane.snap[0], at(plane, 0.6, 0)[0] - at(plane, 0.5, 0)[0]);
        add(sure.center ? pair(sure.center, [0, 0]) : at(plane, 0.5, 0.5), named(0, 'Center'), 'BLUE', (x, y) => [x, y]);
        radius = plane.point({ at: [points[0].at[0] + r0, points[0].at[1]], name: 'Radius', color: 'ORANGE', axis: 'x', moved: touched, allow: (x) => (near(x, points[0].at[0]) ? null : [x, points[0].at[1]]) });
        let last = points[0].at;
        const before = touched, center = points[0];
        center.follow = () => { radius.set(radius.at[0] + center.at[0] - last[0], center.at[1]); last = center.at; before(); };
        break;
      }
      case 'polygon': {
        const n = Math.min(20, count(g.numSides || c.numSides, (g.numSides || c.numSides) === 'unlimited' ? 0 : 3)), how = g.snapTo || c.snapTo;
        if (!n) { many('polygon'); break; }
        closed = true;
        const r = how === 'sides' ? (7 * Math.sqrt(3)) / 30 : 0.2, list = [];
        for (let i = 0; i < n; ++i) { const t = (2 * Math.PI * i) / n + (1 / n - 1 / 2) * Math.PI, p = [0.5 + r * Math.cos(t), 0.5 + r * Math.sin(t)]; list.push(how === 'angles' || how === 'sides' ? [plane.x[0] + (plane.x[1] - plane.x[0]) * p[0], plane.y[0] + (plane.y[1] - plane.y[0]) * p[1]] : at(plane, p[0], p[1])); }
        const allow = how === 'angles' || how === 'sides' ? (x, y, self) => { const q = (how === 'angles' ? wholeAngles : wholeSides)(pts(), points.indexOf(self), [x, y]); return q && free(self, q[0], q[1]) && q[0] >= plane.x[0] && q[0] <= plane.x[1] && q[1] >= plane.y[0] && q[1] <= plane.y[1] ? q : null; } : null;
        first(list, true).forEach((p, i) => { points.push(plane.point({ at: p, name: named(i, 'Corner ' + (i + 1)), color: 'BLUE', step: allow ? [0, 0] : undefined, moved: touched, allow: (x, y, self) => (allow ? allow(x, y, self) : free(self, x, y) ? [x, y] : null) })); });
        break;
      }
      case 'point': {
        const n = Math.min(20, count(g.numPoints || c.numPoints, (g.numPoints || c.numPoints) === 'unlimited' ? 0 : (c.coords || [0]).length || 1)), list = [];
        if (!n) { many('point'); break; }
        for (let i = 0; i < n; ++i) list.push([(i + 1) / (n + 1), 0.5]);
        starts(list);
        break;
      }
      case 'angle': {      // the sides turn by whole steps; with the corner the whole angle is moved
        const step = number(g.snapDegrees || c.snapDegrees, 0) > 0 ? number(g.snapDegrees || c.snapDegrees) : 1, offset = number(g.angleOffsetDeg || c.angleOffsetDeg, 0), small = (plane.x[1] - plane.x[0]) / 20;
        const list = first([[0.8, 0.7], [0.5, 0.5], [0.8, 0.5]]), inside = (p) => p[0] >= plane.x[0] && p[0] <= plane.x[1] && p[1] >= plane.y[0] && p[1] <= plane.y[1];
        const turned = (v, x, y) => { const r = Math.max(small, Math.hypot(x - v[0], y - v[1])), t = ((Math.round(((Math.atan2(y - v[1], x - v[0]) * 180) / Math.PI - offset) / step) * step + offset) * Math.PI) / 180; return [v[0] + r * Math.cos(t), v[1] + r * Math.sin(t)]; };
        if (!flat.length) { const t = Math.max(step, Math.ceil(30 / step) * step), r = Math.hypot(list[2][0] - list[1][0], list[2][1] - list[1][1]); [[0, t], [2, 0]].forEach(([i, a]) => { const d = ((a + offset) * Math.PI) / 180; list[i] = [list[1][0] + r * Math.cos(d), list[1][1] + r * Math.sin(d)]; }); }
        const side = (i, name) => points.push(plane.point({ at: list[i], name, color: 'BLUE', step: [0, 0], moved: touched,
          allow: (x, y) => { const q = turned(points[1].at, x, y); return inside(q) && around(Math.atan2(q[1] - points[1].at[1], q[0] - points[1].at[0]), Math.atan2(points[2 - i].at[1] - points[1].at[1], points[2 - i].at[0] - points[1].at[0])) > 1e-6 ? q : null; },
          key: (dx, dy, self) => {      // right and up turn it against the clock
            const v = points[1].at, by = ((dx || dy) * step * Math.PI) / 180, r = Math.hypot(self.at[0] - v[0], self.at[1] - v[1]), t = Math.atan2(self.at[1] - v[1], self.at[0] - v[0]);
            for (let n = 1; n < 360; ++n) { const a = t + by * n; let l = r; while (l > small && !inside([v[0] + l * Math.cos(a), v[1] + l * Math.sin(a)])) l *= 0.9; if (self.go(v[0] + l * Math.cos(a), v[1] + l * Math.sin(a))) return; }
          } }));
        side(0, named(0, 'Point on the first side'));
        points.push(plane.point({ at: list[1], name: named(1, 'Corner'), color: 'BLUE', moved: touched, allow: (x, y, self) => {
          const d = [x - self.at[0], y - self.at[1]], moving = [0, 2].map((i) => [points[i].at[0] + d[0], points[i].at[1] + d[1]]);
          if (!moving.every(inside)) return null;
          [0, 2].forEach((i, n) => points[i].set(moving[n][0], moving[n][1]));
          return [x, y];
        } }));
        side(2, named(2, 'Point on the second side'));
        break;
      }
      case 'none': break;
      default: supported = false;
    }
    if (radius) { const f = points[0].follow, go = points[0].go; points[0].go = (x, y) => { const was = points[0].at.slice(); const did = go(x, y); if (did && !samePoint(was, points[0].at)) f(); return did; }; }
    if (o.showProtractor && root.Widgets && root.Widgets.protractor) root.Widgets.protractor(plane.box, plane.w, plane.h);
    draw();
    return {
      unsupported: !supported,
      lock: (yes) => { plane.lock(yes); if (tools) tools.querySelectorAll('button').forEach((b) => { b.disabled = yes; }); },
      score() {
        if (type === 'none') return { kind: 'none' };
        const p = pts(), r = c.coords || [];
        if (!moved) return UNMOVED;
        switch (type) {
          case 'linear': return verdict(r.length === 2 && sameLine(p, r));
          case 'linear-system': return verdict(sameSet(pairs(), r, sameLine));
          case 'ray': return verdict(r.length === 2 && samePoint(p[0], r[0]) && around(Math.atan2(p[1][1] - p[0][1], p[1][0] - p[0][0]), Math.atan2(r[1][1] - r[0][1], r[1][0] - r[0][0])) < 1e-3);
          case 'vector': return verdict(r.length === 2 && (c.match === 'congruent' ? near(p[1][0] - p[0][0], r[1][0] - r[0][0]) && near(p[1][1] - p[0][1], r[1][1] - r[0][1]) : samePoint(p[0], r[0]) && samePoint(p[1], r[1])));
          case 'exponential': case 'logarithm': return verdict(r.length === 2 && c.asymptote !== undefined && c.asymptote !== null && sameCurve(FUNCTIONS[type].f(p, asymptote()), FUNCTIONS[type].f(r, asymptoteOf(type, c.asymptote)), plane.x));
          case 'segment': return verdict(sameSet(pairs(), r.length === 2 && typeof r[0][0] === 'number' ? [r] : r, sameSegment));
          case 'quadratic': return verdict(r.length === 3 && sameCurve(through3(p), through3(r), plane.x));
          case 'sinusoid': case 'tangent': case 'absolute-value': { const f = FUNCTIONS[type.replace('-', '_')].f; return verdict(r.length === 2 && sameCurve(f(p), f(r), plane.x)); }
          case 'circle': return verdict(c.center && samePoint(p[0], c.center) && near(Math.abs(radius.at[0] - p[0][0]), number(c.radius, NaN)));
          case 'polygon': return closed ? verdict(samePolygon(p, r, c.match)) : { kind: 'unfinished', message: 'Close the shape first.' };
          case 'point': return verdict(sameSet(p, r.length || c.coord === undefined ? r : [c.coord], samePoint));
          case 'angle': return verdict(r.length === 3 && (c.match === 'congruent' ? near(degrees(p), degrees(r), 0.5) : samePoint(p[1], r[1]) && near(degrees(p), degrees(r), 0.5) && (onSide(p[2], r, 2) && onSide(p[0], r, 0) || !reflex && onSide(p[0], r, 2) && onSide(p[2], r, 0))));
          default: return { kind: 'none' };
        }
      },
    };
  }

  // --- plotter: bars, dots, a line or pictures over categories
  function plotter(host, o, ctx) {
    const type = o.type || 'bar', categories = o.categories || [], n = type === 'histogram' ? Math.max(1, categories.length - 1) : Math.max(1, categories.length);
    const scale = number(o.scaleY, 1) || 1, most = Math.max(scale, number(o.maxY, 10)), step = scale / Math.max(1, number(o.snapsPerLine, 2)) , dots = type === 'dotplot' || type === 'pic';
    const unit = dots ? scale : step, size = o.plotDimensions || [380, 300];
    const w = Math.min(560, Math.max(number(size[0], 380), n * 34)), h = Math.min(420, Math.max(160, number(size[1], 300)));
    const text = (t) => root.Markdown.inline(t, ctx.marks);
    const frame = element('div', 'plot'), names = element('div', 'plot-names');
    if (o.labels && o.labels[1]) host.appendChild(element('div', 'plot-y', text(o.labels[1])));
    host.appendChild(frame);
    const plane = new Plane(frame, { range: [[0, n], [0, most]], step: [1, scale], gridStep: [n, scale], snapStep: [1, unit], width: w, height: h, axes: dots ? 'none' : 'grid', say: 'Chart' });
    const ticks = element('div', 'plot-ticks');
    ticks.style.height = h + 'px';
    if (!dots) for (let y = 0, k = Math.max(1, Math.ceil(16 / ((scale / most) * h))); y <= most + 1e-9 && y / scale < 500; y += scale * k) ticks.innerHTML += '<span style="top:' + R(h - (y / most) * h) + 'px">' + show(y) + '</span>';
    frame.insertBefore(ticks, frame.firstChild);
    names.style.width = w + 'px';
    names.style.height = '0px';
    const every = Math.max(1, number(o.labelInterval, 1));
    categories.forEach((c, i) => { const s = element('span', '', i % every ? '' : text(String(c))); const x = type === 'histogram' ? i / n : (i + 0.5) / n; s.style.left = R(x * w) + 'px'; s.style.width = Math.floor(w / n) * every + 'px'; names.appendChild(s); });
    host.appendChild(names);
    if (o.labels && o.labels[0]) host.appendChild(element('div', 'plot-x', text(o.labels[0])));
    const start = ((o.static && o.correct) || o.starting || []).map((v) => number(v, 0)), value = (i) => points[i].at[1];
    const points = [];
    const draw = () => {
      plane.begin();
      points.forEach((p, i) => {
        const v = value(i);
        if (type === 'bar' || type === 'histogram') { const m = type === 'bar' ? 0.18 : 0; if (v > 0) plane.path([[i + m, 0], [i + m, v], [i + 1 - m, v], [i + 1 - m, 0]], { color: 'BLUE', closed: true, fill: 0.35, width: 1.5 }); }
        else if (dots) for (let y = unit; y <= v + 1e-9; y += unit) plane.dot([i + 0.5, y - unit / 2], { color: 'BLUE', size: Math.max(2, Math.min(8, ((unit / most) * h) / 2.4)) });
      });
      if (type === 'line') plane.path(points.map((p) => p.at), { color: 'BLUE' });
      plane.end();
    };
    let moved = false;
    for (let i = 0; i < n; ++i) points.push(plane.point({ at: [i + 0.5, start[i] || 0], name: String(type === 'histogram' ? categories[i] + ' to ' + categories[i + 1] : categories[i] || 'Bar ' + (i + 1)).replace(/\$/g, ''), axis: 'y', color: 'ORANGE', step: [0, unit], moved: () => { moved = true; draw(); ctx.changed(); } }));
    if (dots) plane.box.addEventListener('click', (e) => {      // (a click in a column sets its height)
      if (plane.locked || (e.target.closest && e.target.closest('.handle'))) return;
      const b = plane.box.getBoundingClientRect(), i = Math.min(n - 1, Math.max(0, Math.floor(((e.clientX - b.left) / plane.w) * n)));
      points[i].go(0, Math.ceil(((1 - (e.clientY - b.top) / plane.h) * most) / unit - 0.2) * unit);
    });
    draw();
    requestAnimationFrame(() => { let tall = 16; names.querySelectorAll('span').forEach((s) => { tall = Math.max(tall, s.offsetHeight); }); names.style.height = tall + 4 + 'px'; });
    return {
      lock: (yes) => plane.lock(yes),
      score() {
        if (!moved || points.every((p, i) => near(value(i), start[i] || 0, 1e-9))) return { kind: 'unfinished', message: 'Set the chart to answer.' };
        const c = o.correct || [];
        return verdict(points.every((p, i) => near(value(i), number(c[i], 0), 1e-6)));
      },
    };
  }

  // --- number-line
  function numberLine(host, o, ctx) {
    const range = pair(o.range, [0, 10]), ends = (o.labelRange || []).map((v, i) => (v === null || v === undefined ? range[i] : number(v, range[i]))).concat(range).slice(0, 2), wide = range[1] - range[0];
    let divisions = Math.max(1, Math.round(number(o.tickStep, 0) > 0 ? wide / number(o.tickStep) : number(o.numDivisions, 5)));
    const snaps = Math.max(1, number(o.snapDivisions, 2)), most = pair(o.divisionRange, [1, 12]);
    const start = number(o.static ? o.correctX : o.initialX, range[0]), style = o.labelStyle || 'decimal';
    const whole = () => {      // the least number that makes every tick a whole number of parts: what 'non-reduced' counts in
      for (let d = 1; d <= 144; ++d) { let all = true; for (let i = 0; i <= divisions && all; ++i) { const x = (range[0] + (i * wide) / divisions) * d; all = near(x, Math.round(x), 1e-6); } if (all) return d; }
      return 1;
    };
    const words = (x) => {
      if (style === 'non-reduced') { const d = whole(), n = Math.round(x * d); if (d > 1 && near(n / d, x, 1e-6)) return root.Tex.html((n < 0 ? '-' : '') + '\\frac{' + Math.abs(n) + '}{' + d + '}'); return show(x); }
      if (style === 'decimal' || style === 'decimal ticks' || Number.isInteger(R(x))) return show(Math.round(x * 1000) / 1000);
      const s = x < 0 ? '-' : '', a = Math.abs(x);
      for (let d = 2; d <= 144; ++d) { const n = Math.round(a * d); if (near(n / d, a, 1e-6)) { return root.Tex.html(style === 'mixed' && n > d ? s + Math.floor(n / d) + '\\frac{' + (n % d) + '}{' + d + '}' : s + '\\frac{' + n + '}{' + d + '}'); } }
      return show(x);
    };
    const box = element('div', 'number-line');
    host.appendChild(box);
    const pad = wide * 0.04, plane = new Plane(box, { range: [[range[0] - pad, range[1] + pad], [-1, 1]], width: 440, height: 90, axes: 'none', snapStep: [wide / divisions / snaps, 1], say: 'Number line' });
    const rel0 = o.isInequality ? 'ge' : 'eq';
    let rel = o.static && o.isInequality ? o.correctRel || 'ge' : rel0, counted = true;
    const dot = plane.point({ at: [start, 0], name: 'Number', axis: 'x', color: 'BLUE', step: [0, 0], allow: (x) => { const s = wide / divisions / snaps; return [Math.min(range[1], Math.max(range[0], Math.round((range[0] + Math.round((x - range[0]) / s) * s) * 1e9) / 1e9)), 0]; }, moved: () => { draw(); ctx.changed(); },
      key: (dx, dy, self) => self.go(self.at[0] + (Math.sign(dx || dy) * wide) / divisions / snaps, 0) });      // (one snap: the plane's own idea of a step does not fit a line that begins anywhere)
    function draw() {
      plane.begin();
      plane.segment([range[0] - pad * 0.2, 0], [range[0] - pad, 0], { color: 'BLACK', width: 2, arrow: true });
      plane.segment([range[0] - pad * 0.2, 0], [range[1] + pad, 0], { color: 'BLACK', width: 2, arrow: true });
      for (let i = 0; i <= divisions; ++i) { const x = range[0] + (i * wide) / divisions, main = near(x, ends[0], 1e-9) || near(x, ends[1], 1e-9); plane.path([[x, main ? -0.24 : -0.15], [x, main ? 0.24 : 0.15]], { color: main ? 'BLUE' : 'BLACK', width: 2 }); if (main || o.labelTicks) plane.names += '<span class="tick tick-x" style="left:' + R(plane.px(x)) + 'px;top:62px">' + words(x) + '</span>'; }
      if (rel !== 'eq') plane.segment([dot.at[0], 0], [rel[0] === 'g' ? range[1] + pad : range[0] - pad, 0], { color: 'BLUE', width: 5, arrow: true });
      dot.handle.classList.toggle('open', rel === 'gt' || rel === 'lt');
      plane.end();
    }
    const bar = element('div', 'kinds');
    const button = (text, f) => { const b = element('button', 'small', text); b.type = 'button'; b.addEventListener('click', () => { f(); draw(); ctx.changed(); }); bar.appendChild(b); return b; };
    if (o.isInequality) { button('Switch direction', () => { rel = (rel[0] === 'g' ? 'l' : 'g') + rel[1]; }); button('Open or closed point', () => { rel = rel[0] + (rel[1] === 'e' ? 't' : 'e'); }); }
    if (o.isTickCtrl) {
      const label = element('label', '', 'Number of divisions: '), input = element('input');
      input.type = 'number'; input.min = most[0]; input.max = most[1]; input.value = divisions;
      input.addEventListener('input', () => { const v = Number(input.value); counted = Number.isInteger(v) && v >= most[0] && v <= most[1]; if (counted) { divisions = v; dot.set(Math.min(range[1], Math.max(range[0], range[0] + (Math.round(((dot.at[0] - range[0]) / wide) * v * snaps) * wide) / v / snaps)), 0); draw(); ctx.changed(); } });
      label.appendChild(input); bar.appendChild(label);
    }
    if (bar.firstChild) host.appendChild(bar);
    if (o.static) plane.lock(true);
    draw();
    return {
      lock: (yes) => { plane.lock(yes || Boolean(o.static)); bar.querySelectorAll('button,input').forEach((b) => { b.disabled = yes; }); },
      score() {
        if (o.static) return { kind: 'none' };
        if (o.isTickCtrl && !counted) return { kind: 'unfinished', message: 'The number of divisions must be from ' + show(most[0]) + ' to ' + show(most[1]) + '.' };
        if (near(dot.at[0], number(o.correctX, 0), 1e-6 * Math.max(1, wide)) && rel === (o.correctRel || 'eq')) return verdict(true);
        return near(dot.at[0], start, 1e-9) && rel === rel0 ? { kind: 'unfinished', message: 'Move the point on the number line to answer.' } : verdict(false);
      },
    };
  }

  // --- interaction: a drawing made of formulas of what can be moved
  function interaction(host, o, ctx) {
    const plane = planeOf(host, o.graph, ctx, 'Drawing with points to move'), env = {}, list = o.elements || [], names = [], made = new Map();
    const compiled = new Map();
    list.forEach((e) => { if (e.type === 'function' && e.options && e.options.funcName) names.push(e.options.funcName); });
    const value = (source, more) => {
      const key = String(source);
      if (!compiled.has(key)) compiled.set(key, root.Algebra.compile(key, []));
      return compiled.get(key)(more ? Object.assign({}, env, more) : env);
    };
    const keep = (e, i, p) => { const s = e.options.varSubscript !== undefined ? e.options.varSubscript : i; env['x_' + s] = p[0]; env['y_' + s] = p[1]; };
    let drawing = false;
    const lines = [];
    const draw = () => {
      if (drawing) return;
      drawing = true;
      plane.begin();
      lines.forEach((f) => f());
      list.forEach((e) => {
        const p = e.options || {}, look = { color: p.color, dash: p.strokeDasharray, width: p.strokeWidth, arrow: p.arrows === '->' };
        switch (e.type) {
          case 'point': plane.dot([value(p.coordX), value(p.coordY)], { color: p.color }); break;
          case 'line': plane.segment([value(p.startX), value(p.startY)], [value(p.endX), value(p.endY)], look); break;
          case 'label': plane.label(String(p.label || '').replace(/^\$|\$$/g, ''), [value(p.coordX), value(p.coordY)], { color: p.color }); break;
          case 'function': plane.curve((x) => value(p.value, { x }), Object.assign(look, { from: value(p.rangeMin), to: value(p.rangeMax) })); break;
          case 'parametric': { const a = value(p.rangeMin), b = value(p.rangeMax), run = []; for (let i = 0; i <= 120; ++i) { const t = a + ((b - a) * i) / 120, q = [value(p.x, { t }), value(p.y, { t })]; if (q.every(Number.isFinite)) run.push(q); } plane.path(run, look); break; }
          case 'rectangle': { const x = value(p.coordX), y = value(p.coordY), w = value(p.width), h = value(p.height); plane.path([[x, y], [x + w, y], [x + w, y + h], [x, y + h]], { color: p.color, closed: true, fill: 0.3, width: 1 }); break; }
          default: break;
        }
      });
      plane.end();
      drawing = false;
    };
    let count = 0;
    list.forEach((e, i) => {
      const p = e.options || {};
      if (e.type === 'movable-point') {
        const low = () => [value(p.constraintXMin), value(p.constraintYMin)], high = () => [value(p.constraintXMax), value(p.constraintYMax)];
        const within = (v, a, b) => Math.min(Number.isFinite(b) ? b : Infinity, Math.max(Number.isFinite(a) ? a : -Infinity, v));
        const start = [number(value(p.startX), 0), number(value(p.startY), 0)], s = number(p.snap, 0.5);
        const self = plane.point({ at: start, name: 'Point ' + ++count, color: 'BLUE', step: p.constraint === 'snap' ? [s, s] : [0, 0], axis: p.constraint === 'x' ? 'y' : undefined,
          allow: (x, y) => { const a = low(), b = high(), q = [p.constraint === 'x' ? value(p.constraintFn, { y: within(y, a[1], b[1]) }) : within(x, a[0], b[0]), p.constraint === 'y' ? value(p.constraintFn, { x: within(x, a[0], b[0]) }) : within(y, a[1], b[1])]; return q.every(Number.isFinite) ? q : null; },
          moved: (me) => { keep(e, i, me.at); draw(); } });
        made.set(i, self);
        keep(e, i, start);
      } else if (e.type === 'movable-line') {      // moved as a whole: what limits it holds for where it begins
        const s = number(p.snap, 0.5), from = [number(value(p.startX), 0), number(value(p.startY), 0)], to = [number(value(p.endX), 0), number(value(p.endY), 0)], span = [to[0] - from[0], to[1] - from[1]];
        const store = (q) => { env['x_' + p.startSubscript] = q[0]; env['y_' + p.startSubscript] = q[1]; env['x_' + p.endSubscript] = q[0] + span[0]; env['y_' + p.endSubscript] = q[1] + span[1]; };
        const within = (v, a, b) => Math.min(Number.isFinite(b) ? b : Infinity, Math.max(Number.isFinite(a) ? a : -Infinity, v));
        lines.push(() => { const a = [env['x_' + p.startSubscript], env['y_' + p.startSubscript]]; plane.segment(a, [a[0] + span[0], a[1] + span[1]], { color: 'BLUE', width: 4 }); });
        // (the handle is in the middle of the line)
        const self = plane.point({ at: [from[0] + span[0] / 2, from[1] + span[1] / 2], name: 'Line ' + ++count, color: 'BLUE', step: [0, 0], allow: (hx, hy) => {
          let x = within(hx - span[0] / 2, value(p.constraintXMin), value(p.constraintXMax)), y = within(hy - span[1] / 2, value(p.constraintYMin), value(p.constraintYMax));
          if (p.constraint === 'snap' && s > 0) { x = Math.round(x / s) * s; y = Math.round(y / s) * s; }
          if (p.constraint === 'x') x = value(p.constraintFn, { y });
          if (p.constraint === 'y') y = value(p.constraintFn, { x });
          return Number.isFinite(x) && Number.isFinite(y) ? [x + span[0] / 2, y + span[1] / 2] : null;
        }, moved: (me) => { store([me.at[0] - span[0] / 2, me.at[1] - span[1] / 2]); draw(); } });
        made.set(i, self);
        store(from);
      }
    });
    draw();
    return { lock() {}, score: () => ({ kind: 'none' }) };
  }
  root.Graphs = { Plane, grapher, interactiveGraph, plotter, numberLine, interaction, planeOf, color, FUNCTIONS, sameCurve, samePolygon, through3 };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
