R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: numbers and algebra.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// Reads what a learner types (numbers, fractions, percentages, expressions, equations) and what an exercise has as its answer (TeX), and says whether they are the
// same. Numbers follow the rules of Perseus' number answers; expressions are compared by their values at many places.
'use strict';
(function (root) {
  const tidy = (text) => String(text === undefined || text === null ? '' : text).replace(/[\u2212\u2013\u2014]/g, '-').replace(/\u2044/g, '/').replace(/[\u00a0\u2009\u202f]/g, ' ').replace(/\$/g, '').trim();
  const gcd = (a, b) => { a = Math.abs(a); b = Math.abs(b); while (b) [a, b] = [b, a % b]; return a; };

  // --- Numbers. Each reader gives [{value, exact}]: exact is false for a fraction that is not in lowest terms.
  function plainDecimal(text) {
    const t = text.trim();
    if (!/^[+-]?(?:\d{1,3}(?:[, ]?\d{3})*\.?|\d{0,3}(?:[, ]?\d{3})*\.(?:\d{3}[, ]?)*\d{1,3})$/.test(t) || /^0[0,]*,/.test(t)) return null;
    const x = Number(t.replace(/[, ]/g, ''));
    return Number.isFinite(x) ? x : null;
  }
  const FORMS = {
    decimal(text) {
      const out = [], a = plainDecimal(text);
      if (a !== null) out.push({ value: a, exact: true });
      const swapped = text.replace(/([.,])/g, (c) => (c === '.' ? ',' : '.'));      // (1.234,5 as much of the world writes it)
      const b = plainDecimal(swapped);
      if (b !== null && b !== a) out.push({ value: b, exact: true });
      return out;
    },
    integer(text) { return FORMS.decimal(text).filter((c) => Number.isInteger(c.value)); },
    fraction(text) {
      let t = text.replace(/\((-?\s*\d+)\)/g, '$1');
      const m = /^([+-]?)\s*(\d+)\s*\/\s*([+-]?)\s*(\d+)$/.exec(t.replace(/^\(\s*([^()]*)\s*\)$/, '$1'));
      if (!m || Number(m[4]) === 0) return [];
      const n = Number(m[2]), d = Number(m[4]), sign = (m[1] === '-' ? -1 : 1) * (m[3] === '-' ? -1 : 1);
      return [{ value: (sign * n) / d, exact: m[3] === '' && gcd(n, d) === 1, whole: d === 1 }];
    },
    proper(text) { return FORMS.fraction(text).filter((c) => Math.abs(c.value) < 1); },
    improper(text) { return FORMS.fraction(text).filter((c) => Math.abs(c.value) >= 1).map((c) => ({ value: c.value, exact: c.exact && !c.whole })); },
    mixed(text) {
      const m = /^([+-]?)\s*(\d+)\s+(?:and\s+)?(\d+)\s*\/\s*(\d+)$/.exec(text.replace(/^([+-]?\d+)\s*\((\d+\s*\/\s*\d+)\)$/, '$1 $2'));
      if (!m || Number(m[4]) === 0) return [];
      const whole = Number(m[2]), n = Number(m[3]), d = Number(m[4]);
      return [{ value: (m[1] === '-' ? -1 : 1) * (whole + n / d), exact: n < d && gcd(n, d) === 1 }];
    },
    percent(text) {
      if (text.indexOf('%') < 0) return [];
      return FORMS.decimal(text.replace(/\s*%\s*$/, '')).map((c) => ({ value: c.value / 100, exact: c.exact }));
    },
    pi(text) {
      const t = text.replace(/\\?pi\b|\\pi|\u03c0/gi, 'P').replace(/\*/g, ' ').replace(/\s+/g, ' ').trim();
      if (/^0+(\.0*)?$/.test(t)) return [{ value: 0, exact: true }];
      let m;
      if ((m = /^([+-]?)\s*P$/.exec(t))) return [{ value: (m[1] === '-' ? -1 : 1) * Math.PI, exact: true }];
      if ((m = /^([+-]?)\s*(\d*)\s*P\s*\/\s*(\d+)$/.exec(t)) && Number(m[3])) {
        const n = m[2] === '' ? 1 : Number(m[2]);
        return [{ value: ((m[1] === '-' ? -1 : 1) * n * Math.PI) / Number(m[3]), exact: gcd(n, Number(m[3])) === 1 }];
      }
      if ((m = /^\(?([^P()]+)\)?\s*P$/.exec(t))) {
        for (const form of ['integer', 'decimal', 'fraction', 'mixed']) { const c = FORMS[form](m[1].trim()); if (c.length) return c.map((k) => ({ value: k.value * Math.PI, exact: k.exact })); }
      }
      return [];
    },
  };
  const near = (a, b, error) => Math.abs(a - b) < (error || 0) + 1e-9 * Math.max(1, Math.abs(b));

  // What a typed number is worth against `answer` {value, forms, simplify: 'required' | 'optional' | 'enforced', error}: {kind: 'right' | 'wrong' | 'unfinished', message}.
  function judgeNumber(typed, answer) {
    const text = tidy(typed);
    if (!text) return { kind: 'unfinished', message: '' };
    let read = false;
    for (const form of answer.forms) {
      for (const c of (FORMS[form] || (() => []))(text)) {
        read = true;
        if (!near(c.value, answer.value, answer.error)) continue;
        if (c.exact || answer.simplify === 'optional') return { kind: 'right' };
        if (form === 'percent') return { kind: 'unfinished', message: 'Your answer is almost correct, but it is missing a % at the end.' };
        return answer.simplify === 'enforced' ? { kind: 'wrong' } : { kind: 'unfinished', message: 'Your answer is almost correct, but it needs to be simplified.' };
      }
    }
    if (answer.forms.indexOf('pi') >= 0) {      // (a decimal close to a multiple of pi)
      const c = FORMS.decimal(text).concat(FORMS.fraction(text))[0];
      if (c && answer.value && Math.abs(c.value - answer.value) < 0.01 * Math.abs(answer.value)) return { kind: 'unfinished', message: 'Your answer is close, but you may have approximated pi. Enter your answer as a multiple of pi, like 12 pi or 2/3 pi.' };
    }
    // (text that is no number of any kind is not a wrong answer: the learner is told)
    if (!read && !Object.keys(FORMS).some((f) => FORMS[f](text).length)) return { kind: 'unfinished', message: 'We could not understand your answer. Enter a number, like 6, 0.75, 3/4 or 1 3/4.' };
    return { kind: 'wrong' };
  }
  function readNumber(text) {
    const t = tidy(text);
    for (const form of ['percent', 'decimal', 'fraction', 'mixed', 'pi']) { const c = FORMS[form](t); if (c.length) return c[0].value; }
    return null;
  }

  // --- Expressions: a tree of {op, args} with op one of num, var, add, mul, pow, neg, div, fn, rel, call.
  const num = (value, text) => ({ op: 'num', value, text });
  const node = (op, ...args) => ({ op, args });
  const FUNCTIONS = { sin: Math.sin, cos: Math.cos, tan: Math.tan, csc: (x) => 1 / Math.sin(x), sec: (x) => 1 / Math.cos(x), cot: (x) => 1 / Math.tan(x), arcsin: Math.asin, arccos: Math.acos, arctan: Math.atan,
    asin: Math.asin, acos: Math.acos, atan: Math.atan, sinh: Math.sinh, cosh: Math.cosh, tanh: Math.tanh, ln: Math.log, log: Math.log10, exp: Math.exp, abs: Math.abs, sqrt: Math.sqrt };
  const INVERSE = { sin: 'arcsin', cos: 'arccos', tan: 'arctan' };
  const GREEK = 'alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi rho sigma tau phi chi psi omega Gamma Delta Theta Lambda Sigma Phi Psi Omega'.split(' ');
  const GREEK_LETTERS = { 'α': 'alpha', 'β': 'beta', 'γ': 'gamma', 'δ': 'delta', 'θ': 'theta', 'λ': 'lambda', 'μ': 'mu', 'ρ': 'rho', 'σ': 'sigma', 'φ': 'phi', 'ω': 'omega' };

  function tokens(source, functions) {
    let text = tidy(source).replace(/\\(?:left|right|displaystyle|limits|,|;|!|:|quad|qquad)(?![a-zA-Z])/g, ' ').replace(/\\(?:d|t|c)frac/g, '\\frac').replace(/\\ /g, ' ').replace(/\\(?:text|mathrm|operatorname)\s*\{([^}]*)\}/g, ' $1 ');
    text = text.replace(/\\cdot|\\times|\\ast|[\u00d7\u00b7\u22c5]/g, '*').replace(/\\div|\u00f7/g, '/').replace(/\\leqslant|\\leq|\\le(?![a-z])|\u2264|=<|<=/g, ' ≤ ').replace(/\\geqslant|\\geq|\\ge(?![a-z])|\u2265|=>|>=/g, ' ≥ ')
      .replace(/\\neq|\\ne(?![a-z])|\u2260|!=|\/=|<>/g, ' ≠ ').replace(/\\lt(?![a-z])/g, '<').replace(/\\gt(?![a-z])/g, '>').replace(/\*\*/g, '^').replace(/\\(?:lvert|rvert|vert|mid)(?![a-z])|\\\|/g, '|').replace(/\\lbrace|\\\{/g, '(').replace(/\\rbrace|\\\}/g, ')')
      .replace(/\u221a/g, ' sqrt ').replace(/\u03c0/g, ' pi ').replace(/\u00b2/g, '^2').replace(/\u00b3/g, '^3');
    const out = [];
    for (let i = 0; i < text.length;) {
      const c = text[i], rest = text.slice(i);
      let m;
      if (/\s/.test(c)) { ++i; continue; }
      if ((m = /^(?:\d{1,3}(?:,\d{3})+(?![\d])(?:\.\d+)?|\d+\.?\d*|\.\d+)/.exec(rest))) { out.push({ t: 'num', v: Number(m[0].replace(/,/g, '')), s: m[0] }); i += m[0].length; continue; }
      if ((m = /^\\([a-zA-Z]+)/.exec(rest))) { out.push(word(m[1], functions)); if (!out[out.length - 1]) return null; i += m[0].length; continue; }
      if (GREEK_LETTERS[c]) { out.push({ t: 'var', v: GREEK_LETTERS[c] }); ++i; continue; }
      if ((m = /^[a-zA-Z]+/.exec(rest))) {
        // the longest known word first, else one letter (so that "ab" is a times b)
        const known = Object.keys(FUNCTIONS).concat(GREEK, ['pi', 'frac']).filter((w) => m[0].startsWith(w)).sort((a, b) => b.length - a.length)[0];
        const w = known || m[0][0];
        out.push(known ? word(w, functions) : { t: 'var', v: w });
        i += w.length;
        continue;
      }
      if ('+-*/^_(){}[]|=<>≤≥≠,'.indexOf(c) >= 0) { out.push({ t: c }); ++i; continue; }
      return null;
    }
    return out;
  }
  function word(w) {
    if (w === 'frac') return { t: 'frac' };
    if (w === 'pi') return { t: 'const', v: Math.PI, s: 'pi' };
    if (w === 'sqrt') return { t: 'sqrt' };
    if (FUNCTIONS[w]) return { t: 'fn', v: w };
    if (w === 'varphi') return { t: 'var', v: 'phi' };
    if (w === 'infty') return { t: 'const', v: Infinity, s: 'infty' };
    if (GREEK.indexOf(w) >= 0) return { t: 'var', v: w };
    return null;
  }

  // Reads TeX or typed text; null if it is no expression. `functions`: the names that are functions here (f, g).
  function parse(source, functions) {
    const list = tokens(source, functions);
    if (!list || !list.length || list.length > 2000) return null;
    const names = functions || [];
    let at = 0, deep = 0, bars = 0;
    const is = (t) => at < list.length && list[at].t === t;
    const fail = () => { throw new Error('syntax'); };
    const need = (t) => { if (!is(t)) fail(); ++at; };
    const enter = (f) => { if (++deep > 200) fail(); const r = f(); --deep; return r; };
    function relation() {
      const parts = [sum()], ops = [];
      while (at < list.length && '=<>≤≥≠'.indexOf(list[at].t) >= 0) { ops.push(list[at++].t); parts.push(sum()); }
      if (!ops.length) return parts[0];
      if (ops.length > 2) fail();
      return { op: 'rel', rel: ops, args: parts };
    }
    function sum() {
      return enter(() => {
        const args = [];
        let sign = 1;
        while (is('+') || is('-')) { if (is('-')) sign = -sign; ++at; }
        args.push(sign < 0 ? node('neg', product()) : product());
        while (is('+') || is('-')) {
          sign = 1;
          while (is('+') || is('-')) { if (is('-')) sign = -sign; ++at; }
          const p = product();
          args.push(sign < 0 ? node('neg', p) : p);
        }
        return args.length === 1 ? args[0] : { op: 'add', args };
      });
    }
    const starts = () => at < list.length && (['num', 'const', 'var', 'fn', 'sqrt', 'frac', '(', '{', '['].indexOf(list[at].t) >= 0 || (is('|') && bars === 0));
    function product() {
      let left = signed();
      for (;;) {
        if (is('*')) { ++at; left = node('mul', left, signed()); }
        else if (is('/')) { ++at; left = node('div', left, signed()); }
        else if (starts()) left = node('mul', left, power());
        else return left;
      }
    }
    function signed() {
      let sign = 1;
      while (is('-') || is('+')) { if (is('-')) sign = -sign; ++at; }
      const p = power();
      return sign < 0 ? node('neg', p) : p;
    }
    function power() {
      const base = primary();
      if (!is('^')) return base;
      ++at;
      const e = enter(() => (is('{') ? group('{', '}') : signed()));
      return node('pow', base, e);
    }
    function group(open, close) { need(open); const inner = enter(sum); need(close); return inner; }
    function argument() {      // of a function: (...), {...}, or what follows as far as it is multiplied without a sign
      if (is('(')) return group('(', ')');
      if (is('{')) return group('{', '}');
      let p = power();
      while (starts() && !is('fn') && !is('(')) p = node('mul', p, power());
      return p;
    }
    function primary() {
      if (at >= list.length) fail();
      const t = list[at++];
      switch (t.t) {
        case 'num': return num(t.v, t.s);
        case 'const': return num(t.v, t.s);
        case '(': { const e = enter(sum); if (is(')')) ++at; else fail(); return e; }
        case '[': { const e = enter(sum); need(']'); return e; }
        case '{': { const e = enter(sum); need('}'); return e; }
        case '|': { ++bars; const keep = bars; bars = 1; const e = enter(sum); bars = keep - 1; need('|'); return { op: 'fn', name: 'abs', args: [e] }; }
        case 'frac': {
          const part = () => { if (is('{')) return group('{', '}'); if (is('num') && list[at].s.length > 1 && /^\d+$/.test(list[at].s)) { const s = list[at].s; list[at] = { t: 'num', v: Number(s.slice(1)), s: s.slice(1) }; return num(Number(s[0]), s[0]); } return primary(); };
          const n = part(), d = part();
          return node('div', n, d);
        }
        case 'sqrt': {
          let index = null;
          if (is('[')) index = group('[', ']');
          const body = enter(argument);
          return index ? node('pow', body, node('div', num(1, '1'), index)) : { op: 'fn', name: 'sqrt', args: [body] };
        }
        case 'fn': {
          let base = null, exponent = null;
          if (is('_')) { ++at; base = is('{') ? group('{', '}') : primary(); }
          if (is('^')) { ++at; exponent = is('{') ? group('{', '}') : signed(); }
          const body = enter(argument);
          let name = t.v;
          if (exponent && exponent.op === 'neg' && exponent.args[0].value === 1 && INVERSE[name]) { name = INVERSE[name]; exponent = null; }
          const e = base ? node('div', { op: 'fn', name: 'ln', args: [body] }, { op: 'fn', name: 'ln', args: [base] }) : { op: 'fn', name, args: [body] };
          return exponent ? node('pow', e, exponent) : e;
        }
        case 'var': {
          let name = t.v;
          if (is('_')) { ++at; if (is('{')) { let deepness = 0; let text = ''; do { if (is('{')) ++deepness; else if (is('}')) --deepness; else text += list[at].s || list[at].v || list[at].t; ++at; } while (deepness > 0 && at < list.length); name += '_' + text; } else if (at < list.length) { name += '_' + (list[at].s || list[at].v || list[at].t); ++at; } }
          if (names.indexOf(name) >= 0 && is('(')) { const body = group('(', ')'); return { op: 'call', name, args: [body] }; }
          return name === 'e' ? num(Math.E, 'e') : { op: 'var', name, args: [] };
        }
        default: return fail();
      }
    }
    try {
      const e = relation();
      return at === list.length ? e : null;
    } catch (error) {
      return null;
    }
  }
  // A number for a name, from a place in a table of made-up values.
  function evaluate(e, env) {
    switch (e.op) {
      case 'num': return e.value;
      case 'var': return env[e.name] !== undefined ? env[e.name] : NaN;
      case 'add': return e.args.reduce((s, a) => s + evaluate(a, env), 0);
      case 'neg': return -evaluate(e.args[0], env);
      case 'mul': return evaluate(e.args[0], env) * evaluate(e.args[1], env);
      case 'div': return evaluate(e.args[0], env) / evaluate(e.args[1], env);
      case 'pow': {
        const b = evaluate(e.args[0], env), x = e.args[1];
        if (b < 0) {      // an odd root of a negative number is a real number
          const p = x.op === 'div' ? evaluate(x.args[0], env) : NaN, q = x.op === 'div' ? evaluate(x.args[1], env) : NaN;
          if (Number.isInteger(p) && Number.isInteger(q) && q % 2 !== 0) return Math.pow(-b, p / q) * (p % 2 ? -1 : 1);
        }
        return Math.pow(b, evaluate(x, env));
      }
      case 'fn': return FUNCTIONS[e.name](evaluate(e.args[0], env));
      // (an unknown function: some smooth function of its argument that is different for every name)
      case 'call': { const x = evaluate(e.args[0], env), k = e.name.charCodeAt(0) % 17 + 1; return Math.sin(x * 0.7 + k) * k + x * x * 0.31 + k * 0.17; }
      default: return NaN;
    }
  }
  function variables(e, into) {
    const out = into || new Set();
    if (e.op === 'var') out.add(e.name);
    (e.args || []).forEach((a) => variables(a, out));
    return out;
  }
  // Places to try: the same ones each time, small and large, positive and negative, whole and not.
  function places(names) {
    let seed = 12345;
    const random = () => { seed = (seed * 1103515245 + 12345) % 2147483648; return seed / 2147483648; };
    const out = [];
    for (let i = 0; i < 40; ++i) {
      const env = {}, range = [2, 5, 12, 0.9][i % 4], positive = i % 2 === 0;
      for (const n of names) env[n] = positive ? random() * range + 0.01 : (random() * 2 - 1) * range;
      out.push(env);
    }
    return out;
  }
  const same = (a, b) => Math.abs(a - b) <= 1e-9 * Math.max(1, Math.abs(a), Math.abs(b)) * 100;
  function sameValue(a, b) {
    const names = new Set([...variables(a), ...variables(b)]);
    let compared = 0;
    for (const env of places(names)) {
      const x = evaluate(a, env), y = evaluate(b, env);
      if (!Number.isFinite(x) && !Number.isFinite(y)) continue;
      if (!Number.isFinite(x) || !Number.isFinite(y)) { if (Math.abs(x) > 1e12 || Math.abs(y) > 1e12) continue; return false; }
      if (!same(x, y)) return false;
      ++compared;
    }
    return compared >= 3;
  }
  const FLIP = { '=': '=', '≠': '≠', '<': '>', '>': '<', '≤': '≥', '≥': '≤' };
  const minus = (a, b) => node('add', a, node('neg', b));
  // Two relations are the same if what they compare with zero is the same but for a factor (a positive one for < and >).
  function sameRelation(a, b) {
    if (a.rel.length !== b.rel.length) return false;
    if (a.rel.length === 2) {
      const pair = (r, i) => ({ op: 'rel', rel: [r.rel[i]], args: [r.args[i], r.args[i + 1]] });
      return (sameRelation(pair(a, 0), pair(b, 0)) && sameRelation(pair(a, 1), pair(b, 1))) || (sameRelation(pair(a, 0), pair(b, 1)) && sameRelation(pair(a, 1), pair(b, 0)));
    }
    const x = minus(a.args[0], a.args[1]), y = minus(b.args[0], b.args[1]), names = new Set([...variables(x), ...variables(y)]);
    let ratio = null, compared = 0;
    for (const env of places(names)) {
      const p = evaluate(x, env), q = evaluate(y, env);
      if (!Number.isFinite(p) || !Number.isFinite(q)) continue;
      if (Math.abs(p) < 1e-9 || Math.abs(q) < 1e-9) { if (Math.abs(p) > 1e-6 || Math.abs(q) > 1e-6) return false; continue; }
      if (ratio === null) ratio = p / q;
      else if (!same(p / q / ratio, 1)) return false;
      ++compared;
    }
    if (compared < 3) return false;
    return ratio > 0 ? a.rel[0] === b.rel[0] : a.rel[0] === FLIP[b.rel[0]];
  }
  // The shape of an expression as text in which the order of sums and products does not matter: what "the same form" means.
  function shape(e) {
    const flat = (op, n, out) => { if (n.op === op) n.args.forEach((a) => flat(op, a, out)); else out.push(n); return out; };
    switch (e.op) {
      case 'num': return e.text === 'pi' || e.text === 'e' ? e.text : String(e.value);
      case 'var': return e.name;
      case 'add': return '(+ ' + flat('add', e, []).map(shape).sort().join(' ') + ')';
      case 'neg': { const s = e.args[0]; if (s.op === 'num' && !s.text.match(/[a-z]/)) return String(-s.value); const parts = flat('mul', s, []); return product([num(-1, '-1')].concat(parts)); }
      case 'mul': return product(flat('mul', e, []));
      case 'div': { const d = shape(e.args[1]); const n = flat('mul', e.args[0], []); return n.length > 1 || d !== '1' ? product(n.concat([{ op: 'inverse', args: [e.args[1]] }])) : shape(e.args[0]); }
      case 'inverse': return '(/ ' + shape(e.args[0]) + ')';
      case 'pow': return '(^ ' + shape(e.args[0]) + ' ' + shape(e.args[1]) + ')';
      case 'fn': case 'call': return '(' + e.name + ' ' + shape(e.args[0]) + ')';
      case 'rel': { const s = e.args.map(shape); return e.rel.length === 1 && (e.rel[0] === '=' || e.rel[0] === '≠') ? '(' + e.rel[0] + ' ' + s.sort().join(' ') + ')' : e.rel.length === 1 && (e.rel[0] === '>' || e.rel[0] === '≥') ? '(' + FLIP[e.rel[0]] + ' ' + s.reverse().join(' ') + ')' : '(' + e.rel.join('') + ' ' + s.join(' ') + ')'; }
      default: return '?';
    }
  }
  function product(parts) {
    let sign = 1;
    const out = [];
    for (const p of parts) {
      const s = shape(p);
      if (s === '-1') sign = -sign;
      else if (s === '1') continue;
      else if (/^-\d/.test(s)) { sign = -sign; out.push(s.slice(1)); } else out.push(s);
    }
    if (sign < 0) out.push('-1');
    return out.length === 0 ? '1' : out.length === 1 ? (out[0] === '-1' ? '-1' : out[0]) : '(* ' + out.sort().join(' ') + ')';
  }
  // Is nothing left to work out? No two numbers that could be one, no fraction that could be reduced, no like terms, no power or product of sums of 0 or 1.
  function simplified(e) {
    const number = (n) => (n.op === 'neg' ? number(n.args[0]) : n.op === 'num' && /^[\d.]/.test(n.text || String(n.value)));
    const value = (n) => (n.op === 'neg' ? -value(n.args[0]) : n.value);
    const factors = (n, out) => { if (n.op === 'mul') n.args.forEach((a) => factors(a, out)); else if (n.op === 'neg') factors(n.args[0], out); else out.push(n); return out; };
    const key = (n) => { const f = factors(n.op === 'div' ? n.args[0] : n, []).filter((x) => !number(x)); if (n.op === 'div') { const d = factors(n.args[1], []).filter((x) => !number(x)); return f.map(shape).sort().join('*') + (d.length ? '/' + d.map(shape).sort().join('*') : ''); }
      return f.map((x) => (x.op === 'div' && number(x.args[0]) && number(x.args[1]) ? '' : shape(x))).filter((x) => x).sort().join('*'); };
    if (!(e.args || []).every(simplified)) return false;
    if (e.op === 'rel') return true;
    if (e.op === 'add') {
      const terms = [];
      (function flat(n) { if (n.op === 'add') n.args.forEach(flat); else terms.push(key(n)); })(e);
      return new Set(terms).size === terms.length;
    }
    if (e.op === 'mul') {
      const f = factors(e, []);
      if (f.filter((n) => number(n) || (n.op === 'div' && number(n.args[0]) && number(n.args[1]))).length > 1 || f.some((n) => number(n) && (value(n) === 1 || value(n) === 0))) return false;
      const bases = f.filter((n) => !number(n)).map((n) => (n.op === 'pow' ? shape(n.args[0]) : shape(n)));
      return new Set(bases).size === bases.length;
    }
    if (e.op === 'div') {
      const n = factors(e.args[0], []), d = factors(e.args[1], []);
      const a = n.filter(number).reduce((p, x) => p * value(x), 1), b = d.filter(number).reduce((p, x) => p * value(x), 1);
      if (Number.isInteger(a) && Number.isInteger(b) && d.some(number) && (b === 1 || gcd(a, b) !== 1)) return false;
      const up = n.filter((x) => !number(x)).map((x) => shape(x.op === 'pow' ? x.args[0] : x));
      return !d.filter((x) => !number(x)).some((x) => up.indexOf(shape(x.op === 'pow' ? x.args[0] : x)) >= 0) && e.args[0].op !== 'div' && e.args[1].op !== 'div';
    }
    if (e.op === 'pow') return !(number(e.args[1]) && (value(e.args[1]) === 1 || value(e.args[1]) === 0)) && !(number(e.args[0]) && number(e.args[1]));
    if (e.op === 'fn' && e.name === 'sqrt' && number(e.args[0])) { const v = value(e.args[0]); for (let k = 2; k * k <= v && k < 1000; ++k) if (Number.isInteger(v) && v % (k * k) === 0) return false; return v > 1; }
    return true;
  }
  // Is the typed expression the answer? {kind, message}.
  function compare(typed, answer, o) {
    if ((typed.op === 'rel') !== (answer.op === 'rel')) return { kind: 'wrong', other: true };
    if (!(typed.op === 'rel' ? sameRelation(typed, answer) : sameValue(typed, answer))) return { kind: 'wrong' };
    if (o.form && shape(typed) !== shape(answer)) return { kind: 'form', message: 'Your answer is equal to the right one, but it is not in the form that is asked for.' };
    if (o.simplify && !simplified(typed)) return { kind: 'form', message: 'Your answer is almost correct, but it is not completely expanded and simplified.' };
    return { kind: 'right' };
  }
  // Makes a function of an expression: f({x: 1}) (NaN if it cannot be read).
  function compile(source, functions) { const e = parse(source, functions); return e ? (env) => evaluate(e, env) : () => NaN; }

  // TeX for what is typed, to show the learner how it is read.
  function toTex(e, around) {
    const wrap = (s, yes) => (yes ? '\\left(' + s + '\\right)' : s);
    const level = { rel: 0, add: 1, neg: 2, mul: 3, div: 5, pow: 4, fn: 5, call: 5, num: 6, var: 6 };
    const part = (n, min) => wrap(toTex(n), level[n.op] < min);
    switch (e.op) {
      case 'num': return e.text === 'pi' ? '\\pi' : e.text === 'infty' ? '\\infty' : e.text || String(e.value);
      case 'var': { const m = /^([^_]+)_(.*)$/.exec(e.name), name = m ? m[1] : e.name; return (name.length > 1 ? '\\' + name + ' ' : name) + (m ? '_{' + m[2] + '}' : ''); }
      case 'add': return e.args.map((a, i) => (a.op === 'neg' ? '-' + part(a.args[0], 2) : (i ? '+' : '') + part(a, 1))).join('');
      case 'neg': return '-' + part(e.args[0], 2);
      case 'mul': { const a = part(e.args[0], 3), b = part(e.args[1], 3); return /[\d.]$/.test(a) && /^(\d|\\frac)/.test(b) || /^-/.test(b) ? a + '\\cdot ' + b : a + b; }
      case 'div': return '\\frac{' + toTex(e.args[0]) + '}{' + toTex(e.args[1]) + '}';
      case 'pow': return part(e.args[0], 6) + '^{' + toTex(e.args[1]) + '}';
      case 'fn': return e.name === 'sqrt' ? '\\sqrt{' + toTex(e.args[0]) + '}' : e.name === 'abs' ? '\\left|' + toTex(e.args[0]) + '\\right|' : (/^a(sin|cos|tan)$/.test(e.name) ? '\\arc' + e.name.slice(1) : '\\' + e.name) + '\\left(' + toTex(e.args[0]) + '\\right)';
      case 'call': return e.name + '\\left(' + toTex(e.args[0]) + '\\right)';
      case 'rel': return e.args.map((a, i) => (i ? { '=': '=', '<': '<', '>': '>', '≤': '\\le ', '≥': '\\ge ', '≠': '\\ne ' }[e.rel[i - 1]] : '') + toTex(a)).join('');
      default: return '';
    }
  }
  root.Algebra = { judgeNumber, readNumber, parse, evaluate, compare, compile, toTex, shape, simplified, gcd, near, forms: Object.keys(FORMS) };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
