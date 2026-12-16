R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: formulas.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// tex(source) makes HTML out of a TeX formula. Everything is laid out with inline-blocks whose vertical-align is worked out here: each piece knows how far its
// lines reach above and below the baseline (in em of its own size), so fractions, roots and tables meet the right height without measuring the page.
'use strict';
(function (root) {
  // A line of text with line-height 1.2 reaches this far above and below its baseline; the middle of + and = is AXIS above it.
  const ABOVE = 0.95, BELOW = 0.25, AXIS = 0.27, RULE = 0.05;
  const esc = (s) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  const em = (v) => (Math.round(v * 1000) / 1000) + 'em';

  // A piece: html, a and b (how far its lines reach above and below the baseline), h and d (the same for what is drawn), w (about how wide), and its kind, which
  // says how much room goes around it: 'ord', 'bin', 'rel', 'open', 'close', 'punct', 'op', 'inner', 'space'.
  const piece = (html, kind, w, more) => Object.assign({ html, kind, w, a: ABOVE, b: BELOW, h: 0.72, d: 0.02 }, more);
  const EMPTY = piece('', 'ord', 0, { h: 0, d: 0 });

  // --- What the symbols are. [text, kind]; text that begins with '@' is drawn (see DRAWN).
  const SYMBOLS = {};
  const symbols = (kind, list) => { for (const pair of list.split(' ')) { const at = pair.indexOf(':'); SYMBOLS[pair.slice(0, at)] = [pair.slice(at + 1), kind]; } };
  symbols('ord', 'alpha:α beta:β gamma:γ delta:δ epsilon:ϵ varepsilon:ε zeta:ζ eta:η theta:θ vartheta:ϑ iota:ι kappa:κ lambda:λ mu:μ nu:ν xi:ξ omicron:ο pi:π varpi:π rho:ρ varrho:ρ ' +
    'sigma:σ varsigma:ς tau:τ upsilon:υ phi:ϕ varphi:φ chi:χ psi:ψ omega:ω Gamma:Γ Delta:Δ Theta:Θ Lambda:Λ Xi:Ξ Pi:Π Sigma:Σ Upsilon:Υ Phi:Φ Psi:Ψ Omega:Ω ' +
    'partial:∂ nabla:@nabla ell:ℓ hbar:ħ infty:∞ angle:@angle measuredangle:@measured degree:° prime:′ triangle:@triangle bigtriangleup:@triangle vartriangle:@triangle square:□ Box:□ ' +
    'lozenge:◊ diamond:◊ bigcirc:○ bigstar:★ blacklozenge:♦ diamondsuit:♦ heartsuit:♥ clubsuit:♣ spadesuit:♠ checkmark:✓ emptyset:@empty varnothing:@empty forall:@forall exists:@exists ' +
    'neg:¬ lnot:¬ top:@top bot:@perp backslash:\\ ldots:… dots:… dotsc:… cdots:@cdots dotsb:@cdots dotsm:@cdots vdots:@vdots ddots:@ddots therefore:@therefore because:@because ' +
    'imath:ı jmath:j Re:ℜ Im:ℑ aleph:@aleph $:$ %:% &:& #:# _:_ {:{ }:} pounds:£ euro:€ yen:¥ cent:¢ copyright:© S:§ P:¶ dagger:† ddagger:‡ bullet:• maltese:✠ surd:√ ' +
    'llcorner:⌞ lrcorner:⌟ ulcorner:⌜ urcorner:⌝ blacksquare:■ blacktriangle:▲ blacktriangledown:▼');
  symbols('bin', 'times:× div:÷ cdot:· pm:± mp:@mp ast:* star:@star circ:@circ oplus:@oplus otimes:@otimes ominus:@ominus cup:@cup cap:∩ setminus:\\ wedge:@wedge land:@wedge vee:@vee lor:@vee diagdown:\\ diagup:/ ' +
    'centerdot:·');
  symbols('rel', 'leq:≤ le:≤ geq:≥ ge:≥ neq:≠ ne:≠ approx:≈ cong:@cong sim:@sim simeq:@simeq equiv:≡ propto:@propto lt:< gt:> ll:≪ gg:≫ in:@in notin:@notin ni:@ni subset:@subset supset:@supset subseteq:@subseteq ' +
    'supseteq:@supseteq perp:@perp parallel:@parallel nparallel:@nparallel mid:| to:→ rightarrow:→ longrightarrow:@longright leftarrow:← gets:← longleftarrow:@longleft leftrightarrow:↔ longleftrightarrow:@longboth ' +
    'Rightarrow:@Right Longrightarrow:@Right implies:@Right Leftarrow:@Left impliedby:@Left Leftrightarrow:@Both iff:@Both Longleftrightarrow:@Both uparrow:↑ downarrow:↓ updownarrow:↕ ' +
    'mapsto:@mapsto rightleftharpoons:@equilibrium leftrightharpoons:@equilibrium rightleftarrows:@equilibrium doteq:@doteq models:@models vdash:@vdash nearrow:@nearrow searrow:@searrow ' +
    'leqslant:≤ geqslant:≥ nless:@nless ngtr:@ngtr colon::');
  symbols('open', 'lbrace:{ lbrack:[ langle:@langle lfloor:@lfloor lceil:@lceil lvert:| lVert:@dbar');
  symbols('close', 'rbrace:} rbrack:] rangle:@rangle rfloor:@rfloor rceil:@rceil rvert:| rVert:@dbar');
  symbols('op', 'sum:∑ prod:∏ int:∫ iint:∫∫ iiint:∫∫∫ oint:@oint bigcup:@cup bigcap:∩ coprod:@coprod');
  SYMBOLS['|'] = ['@dbar', 'ord']; SYMBOLS.Vert = ['@dbar', 'ord']; SYMBOLS.vert = ['|', 'ord'];
  const BIG = new Set(['sum', 'prod', 'bigcup', 'bigcap', 'coprod']);
  const NAMES = new Set('sin cos tan csc sec cot arcsin arccos arctan sinh cosh tanh coth log ln lg exp lim max min sup inf det dim ker deg gcd lcm arg hom Pr mod sgn'.split(' '));
  const UNDER = new Set(['lim', 'max', 'min', 'sup', 'inf', 'det', 'gcd', 'Pr']);      // (limits go below them in a display)
  // Symbols the fonts may not have: width, and a path in a box 100 high per em whose y = 73 is the axis and y = 100 the baseline. A path that starts with '+' is filled.
  const DRAWN = {
    angle: [70, 'M62 98H8L54 40'], measured: [70, 'M62 98H8L54 40M34 66Q48 78 46 98'], triangle: [80, 'M8 98L40 38L72 98Z'], nabla: [72, 'M8 34H64L36 98Z'],
    empty: [70, 'M35 42A24 28 0 1 0 35 98A24 28 0 1 0 35 42M10 104L60 36'], forall: [62, 'M6 32L31 99L56 32M16 58H46'], exists: [56, 'M8 33H46V99H8M14 66H46'],
    top: [74, 'M8 34H66M37 34V99'], perp: [74, 'M8 98H66M37 98V34'], cdots: [100, '+M16 73A5 5 0 1 0 26 73A5 5 0 1 0 16 73M45 73A5 5 0 1 0 55 73A5 5 0 1 0 45 73M74 73A5 5 0 1 0 84 73A5 5 0 1 0 74 73'],
    vdots: [28, '+M9 44A5 5 0 1 0 19 44A5 5 0 1 0 9 44M9 70A5 5 0 1 0 19 70A5 5 0 1 0 9 70M9 96A5 5 0 1 0 19 96A5 5 0 1 0 9 96'],
    ddots: [80, '+M8 44A5 5 0 1 0 18 44A5 5 0 1 0 8 44M35 70A5 5 0 1 0 45 70A5 5 0 1 0 35 70M62 96A5 5 0 1 0 72 96A5 5 0 1 0 62 96'],
    therefore: [72, '+M31 52A5 5 0 1 0 41 52A5 5 0 1 0 31 52M9 92A5 5 0 1 0 19 92A5 5 0 1 0 9 92M53 92A5 5 0 1 0 63 92A5 5 0 1 0 53 92'],
    because: [72, '+M31 92A5 5 0 1 0 41 92A5 5 0 1 0 31 92M9 52A5 5 0 1 0 19 52A5 5 0 1 0 9 52M53 52A5 5 0 1 0 63 52A5 5 0 1 0 53 52'],
    aleph: [66, 'M8 34L56 98M50 34Q56 56 40 66M22 54Q6 70 12 98'], mp: [62, 'M8 46H54M31 60V98M10 79H52'], star: [50, 'M25 56V90M10 64L40 82M40 64L10 82'], circ: [44, 'M22 61A12 12 0 1 0 22 85A12 12 0 1 0 22 61'],
    oplus: [80, 'M40 43A30 30 0 1 0 40 103A30 30 0 1 0 40 43M40 43V103M10 73H70'], otimes: [80, 'M40 43A30 30 0 1 0 40 103A30 30 0 1 0 40 43M19 52L61 94M61 52L19 94'],
    ominus: [80, 'M40 43A30 30 0 1 0 40 103A30 30 0 1 0 40 43M10 73H70'], cup: [68, 'M10 46V76Q10 99 34 99Q58 99 58 76V46'], wedge: [64, 'M8 99L32 46L56 99'], vee: [64, 'M8 46L32 99L56 46'],
    cong: [72, 'M10 60Q22 44 36 54T62 48M10 76H62M10 92H62'], sim: [72, 'M10 78Q22 60 36 72T62 66'], simeq: [72, 'M10 70Q22 52 36 64T62 58M10 86H62'], propto: [80, 'M72 56Q56 56 44 73Q34 90 22 90Q8 90 8 73Q8 56 22 56Q34 56 44 73Q56 92 72 90'],
    in: [64, 'M56 46H34Q8 48 8 73Q8 98 34 99H56M8 73H52'], notin: [64, 'M56 46H34Q8 48 8 73Q8 98 34 99H56M8 73H52M46 36L20 110'], ni: [64, 'M8 46H30Q56 48 56 73Q56 98 30 99H8M12 73H56'],
    subset: [72, 'M64 48H36Q10 50 10 73Q10 96 36 98H64'], supset: [72, 'M8 48H36Q62 50 62 73Q62 96 36 98H8'], subseteq: [72, 'M64 38H36Q10 40 10 62Q10 84 36 86H64M10 102H64'],
    supseteq: [72, 'M8 38H36Q62 40 62 62Q62 84 36 86H8M8 102H62'], parallel: [44, 'M14 30V106M30 30V106'], nparallel: [44, 'M14 30V106M30 30V106M4 82L40 54'], dbar: [34, 'M11 26V110M23 26V110'],
    longright: [140, 'M8 73H130M110 58Q118 70 132 73Q118 76 110 88'], longleft: [140, 'M10 73H132M30 58Q22 70 8 73Q22 76 30 88'], longboth: [150, 'M10 73H140M30 58Q22 70 8 73Q22 76 30 88M120 58Q128 70 142 73Q128 76 120 88'],
    Right: [104, 'M8 65H84M8 81H84M72 50Q82 70 98 73Q82 76 72 96'], Left: [104, 'M20 65H96M20 81H96M32 50Q22 70 6 73Q22 76 32 96'], Both: [120, 'M22 65H98M22 81H98M34 50Q24 70 8 73Q24 76 34 96M86 50Q96 70 112 73Q96 76 86 96'],
    mapsto: [104, 'M10 58V88M10 73H94M76 58Q84 70 98 73Q84 76 76 88'], equilibrium: [104, 'M8 66H94L78 52M96 82H10L26 96'], doteq: [72, 'M10 67H62M10 81H62M35 50H37'], models: [70, 'M10 34V99M10 60H62M10 78H62'],
    vdash: [70, 'M10 34V99M10 67H62'], nearrow: [80, 'M8 99L70 37M42 37H70V65'], searrow: [80, 'M8 37L70 99M42 99H70V71'], nless: [72, 'M60 50L12 73L60 96M50 36L22 110'], ngtr: [72, 'M12 50L60 73L12 96M50 36L22 110'],
    langle: [36, 'M28 26L8 68L28 110'], rangle: [36, 'M8 26L28 68L8 110'], lfloor: [40, 'M14 26V110H34'], rfloor: [40, 'M26 26V110H6'], lceil: [40, 'M34 26H14V110'], rceil: [40, 'M6 26H26V110'],
    oint: [56, 'M46 22Q34 16 31 34L25 102Q22 120 10 114M28 56A14 14 0 1 0 28 84A14 14 0 1 0 28 56'], coprod: [80, 'M6 34H30M50 34H74M18 34V99M62 34V99M6 99H74'],
  };
  const COLORS = {
    blue: '#6495ed', orange: '#ffa500', pink: '#ff00af', green: '#28ae7b', red: '#df0030', purple: '#9d38bd', gray: '#808080', grey: '#808080', black: '#000', white: '#fff', brown: '#8b4513',
    kaBlue: '#314453', kaGreen: '#639b24', blueA: '#ccfaff', blueB: '#80f6ff', blueC: '#63d9ea', blueD: '#11accd', blueE: '#0c7f99', tealA: '#94fff5', tealB: '#26edd5', tealC: '#01d1c1', tealD: '#01a995',
    tealE: '#208170', greenA: '#b6ffb0', greenB: '#8af281', greenC: '#74cf70', greenD: '#1fab54', greenE: '#0d923f', goldA: '#ffd0a9', goldB: '#ffbb71', goldC: '#ff9c39', goldD: '#e07d10', goldE: '#a75a05',
    redA: '#fca9a9', redB: '#ff8482', redC: '#f9685d', redD: '#e84d39', redE: '#bc2612', maroonA: '#ffbde0', maroonB: '#ff92c6', maroonC: '#ed5fa6', maroonD: '#ca337c', maroonE: '#9e034e', purpleA: '#ddd7ff',
    purpleB: '#c6b9fc', purpleC: '#aa87ff', purpleD: '#7854ab', purpleE: '#543b78', mintA: '#f5f9e8', mintB: '#edf2df', mintC: '#e0e5cc', grayA: '#f6f7f7', grayB: '#f0f1f2', grayC: '#e3e5e6', grayD: '#d6d8da',
    grayE: '#babec2', grayF: '#888d93', grayG: '#626569', grayH: '#3b3e40', grayI: '#21242c',
  };
  const ACCENTS = { hat: 'M2 8L10 2L18 8', widehat: 'M0 9L10 2L20 9', check: 'M2 2L10 8L18 2', bar: 'M1 6H19', overline: 'M0 6H20', tilde: 'M1 7Q6 0 10 5T19 3', widetilde: 'M0 7Q5 0 10 5T20 3', acute: 'M8 9L14 1', grave: 'M12 9L6 1',
    vec: 'M0 6H18M13 2L19 6L13 10', dot: 'M10 4V7', ddot: 'M6 4V7M14 4V7', breve: 'M3 2Q10 11 17 2' };
  const SIZES = { tiny: 0.5, scriptsize: 0.7, footnotesize: 0.8, small: 0.9, normalsize: 1, normal: 1, large: 1.2, Large: 1.44, LARGE: 1.73, huge: 2.07, Huge: 2.49 };
  const SPACES = { ',': 0.17, ':': 0.22, '>': 0.22, ';': 0.28, '!': -0.17, ' ': 0.3, '~': 0.3, quad: 1, qquad: 2, enspace: 0.5, thinspace: 0.17, medspace: 0.22, thickspace: 0.28, negthinspace: -0.17, nobreakspace: 0.3, space: 0.3 };

  // (how the drawings are drawn is said on them: no style sheet reaches into a drawing in every browser)
  const pen = (width) => ' fill="none" stroke="currentColor" stroke-width="' + width + '" stroke-linecap="round" stroke-linejoin="round"';
  const PEN = pen(6), THIN = pen(2) + ' vector-effect="non-scaling-stroke"', LINE = pen(4);
  function drawn(name, scale) {
    const s = scale || 1, [w, path] = DRAWN[name];
    const filled = path[0] === '+';
    const html = '<svg class="tx-s" style="width:' + em(w * s / 100) + ';height:' + em(s) + ';vertical-align:' + em(-0.2 * s) + '" viewBox="0 20 ' + w + ' 100"><path' + (filled ? ' fill="currentColor"' : PEN) + ' d="' + (filled ? path.slice(1) : path) + '"/></svg>';
    return piece(html, 'ord', w * s / 100, { a: Math.max(ABOVE, 0.8 * s), b: Math.max(BELOW, 0.2 * s) });
  }
  function letter(text, kind, style) {
    let w = 0;
    for (const c of text) w += 'il.,;:|!\'ı'.indexOf(c) >= 0 ? 0.28 : 'fjrt()[]{} I/\\'.indexOf(c) >= 0 ? 0.36 : 'mwMW'.indexOf(c) >= 0 ? 0.85 : c >= 'A' && c <= 'Z' ? 0.68 : 0.56;
    const tall = /[A-Zbdfhklt0-9()[\]{}|/]/.test(text), deep = /[gjpqy()[\]{}|]/.test(text);
    return piece(style ? '<' + style + '>' + esc(text) + '</' + style.split(' ')[0] + '>' : esc(text), kind, w, { h: tall ? 0.72 : 0.53, d: deep ? 0.2 : 0.02 });
  }
  const spacer = (v) => piece('<span class="tx-sp" style="' + (v < 0 ? 'margin-left:' + em(v) : 'width:' + em(v)) + '"></span>', 'space', v, { h: 0, d: 0 });

  // Pieces in a row, with the room TeX puts between their kinds. A row that may be broken has places to break after its outer relations and operators.
  function row(list, tight, breakable) {
    if (list.length === 0) return EMPTY;
    let html = '', w = 0, a = ABOVE, b = BELOW, h = 0, d = 0, before = null, open = false;
    const begin = () => { if (breakable && !open) { html += '<span class="tx-n">'; open = true; } };
    for (let i = 0; i < list.length; ++i) {
      const p = list[i];
      let kind = p.kind;
      const last = before ? before.kind : 'none';
      if (kind === 'bin' && (last === 'none' || last === 'bin' || last === 'rel' || last === 'open' || last === 'punct' || last === 'op')) kind = 'ord';      // (a sign, not an operation)
      if (kind === 'bin') { let n = i + 1; while (n < list.length && list[n].kind === 'space') ++n; if (n === list.length || list[n].kind === 'close' || list[n].kind === 'rel') kind = 'ord'; }
      let left = 0, right = 0;
      if (!tight) {
        if (kind === 'bin') left = right = 0.2;
        else if (kind === 'rel') left = last === 'rel' || last === 'none' ? 0 : 0.26, right = 0.26;
        else if (kind === 'punct') right = 0.17;
      }
      if (kind === 'op') left = last === 'ord' || last === 'close' || last === 'inner' ? 0.15 : 0, right = 0.15;
      if (kind === 'op' && i + 1 < list.length && (list[i + 1].kind === 'open' || list[i + 1].kind === 'space')) right = 0;
      if (kind === 'inner') left = last === 'ord' ? 0.05 : 0;
      begin();
      html += left || right ? '<span style="margin:0 ' + em(right) + ' 0 ' + em(left) + '">' + p.html + '</span>' : p.html;
      w += p.w + left + right;
      a = Math.max(a, p.a); b = Math.max(b, p.b); h = Math.max(h, p.h); d = Math.max(d, p.d);
      if (breakable && (kind === 'rel' || kind === 'bin' || p.mayBreak) && i + 1 < list.length) { html += '</span><wbr>'; open = false; }
      if (kind !== 'space') before = { kind };
    }
    if (open) html += '</span>';
    return piece(html, list.length === 1 ? list[0].kind : 'ord', w, { a, b, h, d });
  }

  // Rows on top of each other, centred (or as `align` says), the one numbered `base` on the baseline. A row is {p: a piece, s: its size, up, down: room above and below it} or
  // {bar: thickness} or {draw: html, tall}. `shift` lifts the whole.
  function stack(rows, base, align, shift, kind) {
    let html = '', w = 0, total = 0, baseAt = 0, lastAt = 0;
    rows.forEach((r, i) => {
      const s = r.s || 1;
      if (r.bar) {
        html += '' + (r.bar < 0.01 ? '' : '<span class="tx-b"></span>') + '';
        total += r.bar;
        return;
      }
      if (r.draw) {
        html += '<span class="tx-d" style="height:' + em(r.tall) + '">' + r.draw + '</span>';
        total += r.tall;
        return;
      }
      const up = r.up || 0, down = r.down || 0;
      html += '<span class="tx-r" style="' + (s !== 1 ? 'font-size:' + Math.round(s * 100) + '%;' : '') + (up > 0 || down ? 'padding:' + em(Math.max(0, up) / s) + ' 0 ' + em(down / s) + ';' : '') + (up < 0 ? 'margin-top:' + em(up / s) + ';' : '') + (r.align ? 'text-align:' + r.align : '') + '">' + (r.p.html || '&#8203;') + '</span>';
      const at = total + up + r.p.a * s;
      if (i === base) baseAt = at;
      lastAt = at;
      total += up + down + (r.p.a + r.p.b) * s;
      w = Math.max(w, r.p.w * s);
    });
    const lift = shift || 0;
    // (an inline-block sits on the baseline of its last line; drawings and bars after it hang below)
    const move = baseAt - lastAt + lift;
    return piece('<span class="tx-v' + (align ? ' tx-' + align : '') + '"' + (Math.abs(move) > 0.0005 ? ' style="vertical-align:' + em(move) + '"' : '') + '>' + html + '</span>', kind || 'ord', w,
      { a: baseAt + lift, b: total - baseAt - lift, h: baseAt + lift - 0.2, d: total - baseAt - lift - 0.15 });
  }

  function fraction(n, d, size, bar) {
    const s = size || 1, up = 0.03;
    // the bar sits on the axis: what is below it is the denominator's line
    const below = up + d.a * s;      // from the bar to the denominator's baseline
    const p = stack([{ p: n, s, down: 0.02 }, { bar: bar === false ? 0.001 : RULE }, { p: d, s, up }], 2, '', AXIS - below, 'inner');
    p.w += 0.2;
    p.html = p.html.replace('class="tx-v"', 'class="tx-v tx-fr"');
    return p;
  }

  // A bracket as tall as `a` + `b` around the axis (0: none).
  function delimiter(text, a, b, kind) {
    if (!text || text === '.') return Object.assign({}, EMPTY, { kind });
    const reach = Math.max(a - AXIS, b + AXIS), tall = 2 * reach;
    if (tall <= 1.25) {
      const known = SYMBOLS[text.replace(/^\\/, '')];
      const p = known && known[0][0] === '@' ? drawn(known[0].slice(1)) : letter(known ? known[0] : text.replace(/^\\/, ''), kind);
      p.kind = kind;
      return p;
    }
    const t = Math.round(tall * 100), name = text.replace(/^\\/, '');
    const m = t / 2;
    let w = 40, path = '';
    switch (name) {
      case '(': path = 'M34 4Q8 ' + m * 0.5 + ' 8 ' + m + 'T34 ' + (t - 4); break;
      case ')': path = 'M6 4Q32 ' + m * 0.5 + ' 32 ' + m + 'T6 ' + (t - 4); break;
      case '[': case 'lbrack': path = 'M34 4H12V' + (t - 4) + 'H34'; break;
      case ']': case 'rbrack': path = 'M6 4H28V' + (t - 4) + 'H6'; break;
      case 'lfloor': path = 'M12 4V' + (t - 4) + 'H34'; break;
      case 'rfloor': path = 'M28 4V' + (t - 4) + 'H6'; break;
      case 'lceil': path = 'M34 4H12V' + (t - 4); break;
      case 'rceil': path = 'M6 4H28V' + (t - 4); break;
      case '{': case 'lbrace': w = 52; path = 'M46 4Q26 4 26 26V' + (m - 22) + 'Q26 ' + m + ' 6 ' + m + 'Q26 ' + m + ' 26 ' + (m + 22) + 'V' + (t - 26) + 'Q26 ' + (t - 4) + ' 46 ' + (t - 4); break;
      case '}': case 'rbrace': w = 52; path = 'M6 4Q26 4 26 26V' + (m - 22) + 'Q26 ' + m + ' 46 ' + m + 'Q26 ' + m + ' 26 ' + (m + 22) + 'V' + (t - 26) + 'Q26 ' + (t - 4) + ' 6 ' + (t - 4); break;
      case 'langle': case '<': path = 'M32 4L8 ' + m + 'L32 ' + (t - 4); break;
      case 'rangle': case '>': path = 'M8 4L32 ' + m + 'L8 ' + (t - 4); break;
      case '|': case 'vert': case 'lvert': case 'rvert': case 'mid': w = 24; path = 'M12 4V' + (t - 4); break;
      case '\\|': case 'Vert': case 'lVert': case 'rVert': case 'dbar': w = 34; path = 'M11 4V' + (t - 4) + 'M23 4V' + (t - 4); break;
      case '/': w = 60; path = 'M54 4L6 ' + (t - 4); break;
      case 'backslash': w = 60; path = 'M6 4L54 ' + (t - 4); break;
      case 'uparrow': path = 'M20 4V' + (t - 4) + 'M8 20L20 4L32 20'; break;
      case 'downarrow': path = 'M20 4V' + (t - 4) + 'M8 ' + (t - 20) + 'L20 ' + (t - 4) + 'L32 ' + (t - 20); break;
      default: { const p = letter(name, kind); p.kind = kind; return p; }
    }
    return piece('<svg class="tx-s" style="width:' + em(w / 100) + ';height:' + em(t / 100) + ';vertical-align:' + em(AXIS - t / 200) + '" viewBox="0 0 ' + w + ' ' + t + '"><path' + PEN + ' d="' + path + '"/></svg>', kind, w / 100,
      { a: t / 200 + AXIS, b: t / 200 - AXIS, h: t / 200 + AXIS, d: t / 200 - AXIS });
  }

  // A table: columns side by side, each a stack of lines that are as high in every column.
  function table(rows, aligns, gap, padding) {
    const columns = Math.max(0, ...rows.map((r) => r.cells.length));
    if (columns === 0) return EMPTY;
    const a = rows.map((r) => Math.max(ABOVE, ...r.cells.map((c) => c.a))), b = rows.map((r) => Math.max(BELOW, ...r.cells.map((c) => c.b)));
    let total = 0;
    const tops = rows.map((r, i) => { const t = total; total += a[i] + b[i] + gap + (r.extra || 0); return t; });
    const lastBase = tops[rows.length - 1] + gap / 2 + a[rows.length - 1];
    const top = total / 2 + AXIS;      // (the middle of the table is on the axis)
    let html = '', w = 0;
    for (let c = 0; c < columns; ++c) {
      const align = aligns[c] || (aligns.length ? aligns[aligns.length - 1] : 'c');
      let wide = 0, cells = '';
      rows.forEach((r, i) => {
        const p = r.cells[c] || EMPTY;
        wide = Math.max(wide, p.w);
        cells += '<span class="tx-r" style="padding:' + em(gap / 2 + a[i] - p.a) + ' 0 ' + em(gap / 2 + b[i] - p.b + (r.extra || 0)) + (r.line ? ';border-top:' + em(RULE) + ' solid' : '') + '">' + (p.html || '&#8203;') + '</span>';
      });
      const pad = typeof padding === 'function' ? padding(c, columns) : [c === 0 ? 0 : padding / 2, c === columns - 1 ? 0 : padding / 2];
      const bars = (aligns.bars && aligns.bars[c] ? 'border-left:' + em(RULE) + ' solid;' : '') + (aligns.bars && c === columns - 1 && aligns.bars[columns] ? 'border-right:' + em(RULE) + ' solid;' : '');
      html += '<span class="tx-v tx-' + (align === 'l' ? 'left' : align === 'r' ? 'right' : 'center') + '" style="' + bars + 'padding:0 ' + em(pad[1]) + ' 0 ' + em(pad[0]) + ';vertical-align:' + em(top - lastBase) + '">' + cells + '</span>';
      w += wide + pad[0] + pad[1];
    }
    return piece(html, 'ord', w, { a: top, b: total - top, h: top - 0.1, d: total - top - 0.1 });
  }

  function rootSign(body, index) {
    const up = 0.1, t = body.a + body.b + up + RULE, h = Math.round(t * 100);
    let html = '', w = 0.55;
    if (index) {
      const lift = Math.max(0.3, (body.a - body.b) / 2 - 0.05);
      html += '<span style="font-size:60%;margin-right:-.45em;vertical-align:' + em(lift / 0.6) + '">' + index.html + '</span>';
      w += Math.max(0, index.w * 0.6 - 0.27);
    }
    html += '<svg class="tx-s" style="width:.55em;height:' + em(h / 100) + ';vertical-align:' + em(-body.b) + '" viewBox="0 0 55 ' + h + '"><path' + PEN + ' d="M4 ' + h * 0.62 + 'L15 ' + h * 0.55 + 'L29 ' + (h - 5) + 'L50 2.5H56"/></svg>' +
      '<span class="tx-i" style="border-top:' + em(RULE) + ' solid;padding-top:' + em(up) + '">' + (body.html || '&#8203;') + '</span>';
    return piece(html, 'ord', w + body.w, { a: body.a + up + RULE, b: body.b, h: body.a + up, d: body.d });
  }
  const colored = (p, color) => Object.assign({}, p, { html: '<span style="color:' + esc(color) + '">' + p.html + '</span>' });
  const tagged = (p, cls) => Object.assign({}, p, { html: '<span class="' + cls + '">' + p.html + '</span>' });
  // a piece at another size, as one of the surrounding size
  const sized = (p, s) => (s === 1 ? p : Object.assign({}, p, { html: '<span style="font-size:' + Math.round(s * 100) + '%">' + p.html + '</span>', w: p.w * s, a: Math.max(ABOVE, p.a * s), b: Math.max(BELOW, p.b * s), h: p.h * s, d: p.d * s }));

  // A base with something above and below it to the right.
  function scripts(base, sup, sub, primes) {
    const s = 0.7;
    if (primes) sup = sup ? row([primes, sup], true) : primes;
    if (!sup && !sub) return base;
    const upBy = Math.max(0.38, base.h - 0.38), downBy = Math.max(0.16, base.d + 0.02);
    const out = { kind: base.kind === 'inner' ? 'ord' : base.kind, h: base.h, d: base.d, a: base.a, b: base.b };
    let html = base.html, w = base.w;
    if (sup && sub) {
      // two lines: the lower one is the last, so the stack sits on its baseline
      const apart = Math.max(upBy + downBy, (sup.b + sub.a) * s);
      const p = stack([{ p: sup, s, down: apart - (sup.b + sub.a) * s }, { p: sub, s }], 1, 'left', -downBy);
      html += p.html; w += p.w;
      out.a = Math.max(out.a, p.a); out.b = Math.max(out.b, p.b); out.h = Math.max(out.h, apart - downBy + sup.h * s); out.d = Math.max(out.d, downBy + sub.d * s);
    } else if (sup) {
      html += '<span class="tx-x" style="vertical-align:' + em(upBy / s) + '">' + sup.html + '</span>'; w += sup.w * s;
      out.a = Math.max(out.a, upBy + sup.a * s); out.h = Math.max(out.h, upBy + sup.h * s);
    } else {
      html += '<span class="tx-x" style="vertical-align:' + em(-downBy / s) + '">' + sub.html + '</span>'; w += sub.w * s;
      out.b = Math.max(out.b, downBy + sub.b * s); out.d = Math.max(out.d, downBy + sub.d * s);
    }
    return piece(html, out.kind, w, out);
  }
  // Limits above and below.
  function limits(base, sup, sub) {
    const rows = [];
    if (sup) rows.push({ p: sup, s: 0.7 });
    rows.push({ p: base });
    if (sub) rows.push({ p: sub, s: 0.7 });
    return stack(rows, sup ? 1 : 0, '', 0, 'op');
  }

  // --- Reading TeX
  class Reader {
    constructor(text) { this.text = text; this.at = 0; this.deep = 0; this.macros = {}; }
    peek() {      // the next token without the space before it: '' at the end
      while (this.at < this.text.length) {
        const c = this.text[this.at];
        if (c === '%') { while (this.at < this.text.length && this.text[this.at] !== '\n') ++this.at; continue; }
        if (c !== ' ' && c !== '\n' && c !== '\t' && c !== '\r') break;
        ++this.at;
      }
      if (this.at >= this.text.length) return '';
      const c = this.text[this.at];
      if (c !== '\\') return String.fromCodePoint(this.text.codePointAt(this.at));
      const m = /^\\([a-zA-Z]+|[^])/.exec(this.text.slice(this.at, this.at + 40));
      return m ? m[0] : '\\';
    }
    next() { const t = this.peek(); this.at += t.length; return t; }
    take(token) { if (this.peek() !== token) return false; this.next(); return true; }
    // The raw text of a {...} (or one token).
    raw() {
      if (this.peek() !== '{') return this.next();
      const from = ++this.at;
      let deep = 1;
      while (this.at < this.text.length) {
        const c = this.text[this.at++];
        if (c === '\\') ++this.at;
        else if (c === '{') ++deep;
        else if (c === '}' && --deep === 0) return this.text.slice(from, this.at - 1);
      }
      return this.text.slice(from);
    }
    optional() {      // [...], or null
      if (this.peek() !== '[') return null;
      const from = this.at + 1;
      let deep = 0;
      for (let i = from; i < this.text.length; ++i) {
        const c = this.text[i];
        if (c === '\\') ++i;
        else if (c === '{') ++deep;
        else if (c === '}') --deep;
        else if (c === ']' && deep <= 0) { this.at = i + 1; return this.text.slice(from, i); }
      }
      return null;
    }
    // Like the surroundings, but for another piece of text.
    sub(text, state) { const r = new Reader(text); r.deep = this.deep + 1; r.macros = this.macros; if (r.deep > 60) return []; return r.list(state, () => false); }
    group(state) {      // an argument, as one piece
      const t = this.peek();
      if (t === '{') return row(this.sub(this.raw(), Object.assign({}, state)), state.tight);
      if (t === '' || t === '}') return EMPTY;
      if (/[0-9]/.test(t)) return letter(this.next(), 'ord');      // (\frac12: one digit each)
      const p = this.atom(state);
      return p || EMPTY;
    }
    // Pieces up to what `stop` says (which is not taken) or the end.
    list(state, stop) {
      const out = [];
      let guard = 0;
      for (;;) {
        const t = this.peek();
        if (t === '' || stop(t) || ++guard > 20000) return out;
        // what holds for the rest of the group
        const name = t[0] === '\\' ? t.slice(1) : '';
        if (t === '}') { this.next(); continue; }      // (one too many)
        if (SIZES[name]) { this.next(); out.push(sized(row(this.list(state, stop), state.tight), SIZES[name] / (state.size || 1))); return out; }
        if (name === 'displaystyle' || name === 'textstyle') { this.next(); state = Object.assign({}, state, { display: name === 'displaystyle' }); continue; }
        if (name === 'scriptstyle' || name === 'scriptscriptstyle') { this.next(); out.push(sized(row(this.list(Object.assign({}, state, { tight: true }), stop), true), 0.7)); return out; }
        if (name === 'bf' || name === 'it' || name === 'rm' || name === 'sf' || name === 'tt' || name === 'cal') { this.next(); state = Object.assign({}, state, { font: name }); continue; }
        if (name === 'color') { this.next(); const c = this.raw(); if (this.peek() === '{') { out.push(colored(this.group(state), COLORS[c] || c)); continue; } out.push(colored(row(this.list(state, stop), state.tight), COLORS[c] || c)); return out; }
        if (name === 'over' || name === 'atop' || name === 'choose') {      // {a \over b}
          this.next();
          const n = row(out.splice(0), state.tight), d = row(this.list(state, stop), state.tight);
          const f = fraction(n, d, 0.7, name === 'over');
          out.push(name === 'choose' ? row([delimiter('(', f.a, f.b, 'open'), f, delimiter(')', f.a, f.b, 'close')]) : f);
          return out;
        }
        if (name === 'limits' || name === 'nolimits') { this.next(); if (out.length) out[out.length - 1] = Object.assign({}, out[out.length - 1], { limits: name === 'limits' }); continue; }
        const p = t === '^' || t === '_' || t === "'" ? (out.length && !out[out.length - 1].scripted ? out.pop() : EMPTY) : this.atom(state);
        if (!p) continue;
        out.push(this.scripted(p, state));
      }
    }
    scripted(base, state) {
      let sup = null, sub = null, primes = 0;
      const small = Object.assign({}, state, { tight: true, display: false });
      for (;;) {
        const t = this.peek();
        if (t === "'") { this.next(); ++primes; }
        else if (t === '^' && !sup) { this.next(); if (this.peek() === '\\prime') { this.next(); ++primes; } else sup = this.group(small); }
        else if (t === '_' && !sub) { this.next(); sub = this.group(small); }
        else if (t === '\\limits' || t === '\\nolimits') { this.next(); base = Object.assign({}, base, { limits: t === '\\limits' }); }
        else break;
      }
      if (!sup && !sub && !primes) return base;
      const marks = primes ? letter('′'.repeat(primes), 'ord') : null;
      if (base.limits) return Object.assign(limits(base, marks && sup ? row([marks, sup], true) : sup || marks, sub), { scripted: true });
      return Object.assign(scripts(base, sup, sub, marks), { scripted: true });
    }
    delimiterToken() { const t = this.next(); return t === '\\{' ? '{' : t === '\\}' ? '}' : t === '\\|' ? '\\|' : t.replace(/^\\/, ''); }

    // The next thing of the formula.
    atom(state) {
      const t = this.next();
      const c = t[0];
      if (t === '{') { --this.at; const p = row(this.sub(this.raw(), Object.assign({}, state)), state.tight); return Object.assign({}, p, { kind: 'ord', limits: undefined }); }
      if (t === '&') return null;
      if (c !== '\\' || t === '\\') return this.character(t, state);
      const name = t.slice(1);
      if (Object.prototype.hasOwnProperty.call(this.macros, name)) return Object.assign({}, row(this.sub(this.macros[name], Object.assign({}, state)), state.tight), { kind: 'ord', limits: undefined });
      if (SPACES[name] !== undefined) return spacer(SPACES[name]);
      const symbol = SYMBOLS[name];
      if (symbol) {
        let p;
        if (symbol[0][0] === '@') p = drawn(symbol[0].slice(1), BIG.has(name) ? 1.4 : 1);
        else if (BIG.has(name)) p = piece('<span class="tx-o">' + symbol[0] + '</span>', 'op', 1, { a: 1.28, b: 0.5, h: 1, d: 0.3 });
        else if (symbol[1] === 'op') p = piece('<span class="tx-o tx-g">' + symbol[0] + '</span>', 'op', 0.45 * symbol[0].length, { a: 1.28, b: 0.5, h: 1.05, d: 0.35 });
        else p = letter(symbol[0], symbol[1]);
        p.kind = symbol[1];
        if (BIG.has(name)) p.limits = !!state.display;
        return p;
      }
      if (NAMES.has(name)) {
        const p = letter(name, 'op');
        p.html = '<span class="tx-t">' + p.html + '</span>';
        if (UNDER.has(name)) p.limits = !!state.display;
        return p;
      }
      if (COLORS[name]) return colored(this.group(state), COLORS[name]);
      if (ACCENTS[name]) {
        const body = this.group(state);
        const wide = name === 'overline' || name === 'widehat' || name === 'widetilde' || (name === 'vec' && body.w > 0.9);
        return stack([{ draw: '<svg class="tx-a' + (wide ? ' tx-w' : '') + '" preserveAspectRatio="none" viewBox="0 0 20 11"><path' + THIN + ' d="' + ACCENTS[name] + '"/></svg>', tall: 0.22 }, { p: body, up: -Math.max(0, body.a - body.h - 0.12) }], 1);
      }
      switch (name) {
        case 'frac': case 'cfrac': case 'dfrac': case 'tfrac': {
          const inner = Object.assign({}, state, { display: false });
          const n = this.group(inner), d = this.group(inner);
          return fraction(n, d, name === 'dfrac' || name === 'cfrac' || (name === 'frac' && state.display) ? 1 : 0.7);
        }
        case 'binom': case 'dbinom': case 'tbinom': {
          const f = fraction(this.group(state), this.group(state), name === 'dbinom' || state.display ? 1 : 0.7, false);
          return row([delimiter('(', f.a, f.b, 'open'), f, delimiter(')', f.a, f.b, 'close')]);
        }
        case 'sqrt': { const index = this.optional(); const i = index === null ? null : row(this.sub(index, Object.assign({}, state, { tight: true })), true); return rootSign(this.group(state), i); }
        case 'text': case 'textrm': case 'textnormal': case 'mbox': case 'hbox': case 'textup': return this.words(state, '');
        case 'textbf': return this.words(state, 'tx-bf');
        case 'textit': case 'emph': return this.words(state, 'tx-it');
        case 'texttt': return this.words(state, 'tx-tt');
        case 'textsf': return this.words(state, '');
        case 'operatorname': { const star = this.take('*'); const p = letter(this.raw().replace(/\\[,;: ]/g, ' '), 'op'); p.html = '<span class="tx-t">' + p.html + '</span>'; p.limits = star && !!state.display; return p; }
        case 'mathbf': case 'bold': case 'boldsymbol': case 'bm': case 'pmb': return tagged(this.group(Object.assign({}, state, { font: name === 'mathbf' || name === 'bold' ? 'bf' : state.font })), 'tx-bf');
        case 'mathrm': case 'rm': case 'mathsf': case 'mathnormal': return this.group(Object.assign({}, state, { font: 'rm' }));
        case 'mathit': return this.group(Object.assign({}, state, { font: 'it' }));
        case 'mathtt': return tagged(this.group(Object.assign({}, state, { font: 'tt' })), 'tx-tt');
        case 'mathcal': case 'mathscr': case 'mathfrak': case 'cal': return tagged(this.group(Object.assign({}, state, { font: 'it' })), 'tx-ca');
        case 'mathbb': case 'Bbb': { const map = { R: 'ℝ', Z: 'ℤ', N: 'ℕ', Q: 'ℚ', C: 'ℂ' }, s = this.raw(); return map[s] ? letter(map[s], 'ord') : tagged(letter(s, 'ord'), 'tx-bf'); }
        case 'textcolor': { const color = this.raw(); return colored(this.group(state), COLORS[color] || color); }
        case 'left': return this.fenced(state);
        case 'right': this.delimiterToken(); return null;      // (one without a \left)
        case 'middle': return delimiter(this.delimiterToken(), ABOVE, BELOW, 'rel');
        case 'big': case 'bigl': case 'bigr': case 'bigm': return delimiter(this.delimiterToken(), 0.9, 0.36, name === 'bigl' ? 'open' : name === 'bigr' ? 'close' : 'ord');
        case 'Big': case 'Bigl': case 'Bigr': case 'Bigm': return delimiter(this.delimiterToken(), 1.17, 0.63, name === 'Bigl' ? 'open' : name === 'Bigr' ? 'close' : 'ord');
        case 'bigg': case 'biggl': case 'biggr': case 'biggm': return delimiter(this.delimiterToken(), 1.47, 0.93, name === 'biggl' ? 'open' : name === 'biggr' ? 'close' : 'ord');
        case 'Bigg': case 'Biggl': case 'Biggr': case 'Biggm': return delimiter(this.delimiterToken(), 1.77, 1.23, name === 'Biggl' ? 'open' : name === 'Biggr' ? 'close' : 'ord');
        case 'begin': return this.environment(this.raw(), state);
        case 'end': this.raw(); return null;
        case 'stackrel': case 'overset': { const top = this.group(Object.assign({}, state, { tight: true })), base = this.group(state); return stack([{ p: top, s: 0.7 }, { p: base }], 1, '', 0, name === 'stackrel' ? 'rel' : base.kind); }
        case 'underset': { const low = this.group(Object.assign({}, state, { tight: true })), base = this.group(state); return stack([{ p: base }, { p: low, s: 0.7 }], 0, '', 0, base.kind); }
        case 'overbrace': case 'underbrace': return this.braced(name === 'overbrace', state);
        case 'underline': case 'underbar': { const p = this.group(state); return Object.assign({}, p, { html: '<span class="tx-i" style="border-bottom:' + em(RULE) + ' solid">' + p.html + '</span>', b: p.b + RULE }); }
        case 'overrightarrow': case 'overleftarrow': case 'overleftrightarrow': {
          const path = name === 'overrightarrow' ? 'M0 5H99M93 1L100 5L93 9' : name === 'overleftarrow' ? 'M1 5H100M7 1L0 5L7 9' : 'M1 5H99M7 1L0 5L7 9M93 1L100 5L93 9';
          return stack([{ draw: '<svg class="tx-a tx-w" preserveAspectRatio="none" viewBox="0 0 100 10"><path' + THIN + ' d="' + path + '"/></svg>', tall: 0.26 }, { p: this.group(state) }], 1);
        }
        case 'cancel': case 'bcancel': case 'xcancel': {
          const p = this.group(state), line = (name !== 'bcancel' ? 'M2 98L98 2' : '') + (name !== 'cancel' ? 'M2 2L98 98' : '');
          return Object.assign({}, p, { html: '<span class="tx-c">' + p.html + '<svg preserveAspectRatio="none" viewBox="0 0 100 100"><path' + LINE + ' d="' + line + '"/></svg></span>' });
        }
        case 'boxed': case 'fbox': { const p = name === 'fbox' ? this.words(state, '') : this.group(state); return Object.assign({}, p, { html: '<span class="tx-i tx-box">' + p.html + '</span>', a: p.a + 0.25, b: p.b + 0.25, w: p.w + 0.5 }); }
        case 'phantom': case 'hphantom': case 'vphantom': { const p = this.group(state); return name === 'vphantom' ? Object.assign({}, EMPTY, { a: p.a, b: p.b, h: p.h, d: p.d }) : Object.assign({}, p, { html: '<span class="tx-h">' + p.html + '</span>' }); }
        case 'llap': case 'mathllap': { const p = this.group(state); return Object.assign({}, p, { html: '<span style="margin-left:' + em(-p.w) + '">' + p.html + '</span>', w: 0 }); }
        case 'rlap': case 'mathrlap': { const p = this.group(state); return Object.assign({}, p, { html: '<span class="tx-z">' + p.html + '</span>', w: 0 }); }
        case 'mathclap': case 'clap': { const p = this.group(state); return Object.assign({}, p, { html: '<span class="tx-z" style="margin-left:' + em(-p.w / 2) + ';margin-right:' + em(p.w / 2) + '">' + p.html + '</span>', w: 0 }); }
        case 'hspace': case 'mspace': case 'kern': case 'hskip': case 'mkern': case 'mskip': {
          let text = this.peek() === '{' || this.peek() === '*' ? (this.take('*'), this.raw()) : '';
          if (!text) { const m = /^\s*(-?[\d.]+\s*[a-z]{2})/.exec(this.text.slice(this.at)); if (m) { text = m[1]; this.at += m[0].length; } }
          const m = /(-?[\d.]+)\s*([a-z]{2})/.exec(text);
          if (!m) return null;
          return spacer(Math.max(-5, Math.min(20, Number(m[1]) * ({ em: 1, ex: 0.45, mu: 1 / 18, px: 1 / 16, pt: 1 / 12, cm: 2.4, mm: 0.24, in: 6 }[m[2]] || 0))));
        }
        case 'pmod': return row([spacer(0.5), letter('(mod ', 'ord'), this.group(state), letter(')', 'ord')]);
        case 'bmod': return Object.assign(tagged(letter('mod', 'bin'), 'tx-t'), { kind: 'bin' });
        case 'not': { const p = this.atom(state) || EMPTY; return Object.assign({}, p, { kind: 'rel', html: '<span class="tx-c">' + p.html + '<svg preserveAspectRatio="none" viewBox="0 0 100 100"><path' + LINE + ' d="M30 85L70 15"/></svg></span>' }); }
        case 'substack': { const lines = splitRows(this.raw()).map((l) => ({ p: row(this.sub(l, Object.assign({}, state)), state.tight) })); return stack(lines, lines.length - 1); }
        case 'mathop': return Object.assign({}, this.group(state), { kind: 'op', limits: !!state.display });
        case 'mathrel': return Object.assign({}, this.group(state), { kind: 'rel' });
        case 'mathbin': return Object.assign({}, this.group(state), { kind: 'bin' });
        case 'mathord': case 'mathstrut': case 'ensuremath': case 'smash': case 'hfill': return name === 'mathstrut' || name === 'hfill' ? null : this.group(state);
        case 'raisebox': { this.raw(); return this.group(state); }
        case 'rule': { this.optional(); this.raw(); this.raw(); return null; }
        case 'label': case 'tag': this.raw(); return null;
        case 'def': case 'newcommand': case 'renewcommand': {      // (a short name for something; ones with arguments are read over)
          const called = (this.peek() === '{' ? this.raw() : this.next()).trim(), given = this.optional();
          while (/^[^{\\]$/.test(this.peek())) this.next();
          const body = this.raw();
          if (given === null && /^\\[a-zA-Z]+$/.test(called)) this.macros = Object.assign({}, this.macros, { [called.slice(1)]: body });
          return null;
        }
        case 'strut': case 'nonumber': case 'notag': case 'allowbreak': case 'nobreak': case 'relax': case 'hline': case 'left.': return null;
        case '\\': case 'newline': case 'cr': return piece('<br>', 'space', 0);
        case 'ce': return this.words(state, '');
        default: return Object.assign(letter('\\' + name, 'ord'), { unknown: true });      // (shown as it is written)
      }
    }
    character(t, state) {
      const c = t;
      if (/[0-9.]/.test(c)) {      // a number is one piece
        let text = c;
        while (this.at < this.text.length && /[0-9.]/.test(this.text[this.at])) text += this.text[this.at++];
        return letter(text, 'ord');
      }
      if (/[a-zA-Z]/.test(c)) return letter(c, 'ord', state.font === 'bf' ? 'b' : state.font === 'rm' || state.font === 'tt' || state.font === 'sf' ? '' : 'i');
      if (c === '-' || c === '−') return letter('−', 'bin');
      if (c === '+') return letter('+', 'bin');
      if (c === '*') return letter('∗' === c ? '*' : '*', 'bin');
      if (c === '=' || c === '<' || c === '>') return letter(c, 'rel');
      if (c === ':') return letter(':', 'rel');
      if (c === '(' || c === '[') return letter(c, 'open');
      if (c === ')' || c === ']' || c === '!' || c === '?') return letter(c, 'close');
      if (c === ',' || c === ';') return letter(c, 'punct');
      if (c === '~') return spacer(0.3);
      for (const name in SYMBOLS) if (SYMBOLS[name][0] === c && c.charCodeAt(0) > 127) return letter(c, SYMBOLS[name][1]);
      return letter(c, 'ord');
    }
    // \text{...}: words, with formulas between $ signs in it.
    words(state, cls) {
      const raw = this.raw();
      const parts = [];
      let text = '';
      const flush = () => { if (text) { const t = text.replace(/\s+/g, ' '); const p = letter(t, 'ord'); p.html = esc(t).replace(/ /g, '&nbsp;'); p.mayBreak = / $/.test(t); parts.push(p); text = ''; } };
      for (let i = 0; i < raw.length; ++i) {
        const c = raw[i];
        if (c === '$') {
          const end = raw.indexOf('$', i + 1);
          if (end < 0) { text += c; continue; }
          flush(); parts.push(row(this.sub(raw.slice(i + 1, end), Object.assign({}, state)), state.tight)); i = end;
        } else if (c === '\\') {
          const m = /^\\([a-zA-Z]+|[^])/.exec(raw.slice(i));
          if (!m) { continue; }
          if (/^\\[ ,;:]$/.test(m[0])) { text += ' '; i += m[0].length - 1; continue; }
          if (/^\\[%$#&_{}]$/.test(m[0])) { text += m[0][1]; i += 1; continue; }
          if (SIZES[m[1]]) { i += m[0].length - 1; continue; }
          flush();
          const r = new Reader(raw.slice(i)); r.deep = this.deep + 1;
          if (r.deep > 60) return EMPTY;
          const p = r.atom(Object.assign({}, state, { font: 'rm' }));
          if (p) parts.push(p);
          i += Math.max(1, r.at) - 1;
          if (/[a-zA-Z]$/.test(m[0]) && r.at === m[0].length && raw[i + 1] === ' ') ++i;
        } else if (c === '{' || c === '}') { continue; } else if (c === '~') text += ' ';
        else text += c;
      }
      flush();
      const p = row(parts, true);
      const out = cls ? tagged(p, cls) : p;
      return Object.assign({}, out, { kind: 'ord', mayBreak: parts.length > 0 && parts[parts.length - 1].mayBreak });
    }
    fenced(state) {
      const open = this.delimiterToken(), parts = [], bars = [];
      for (;;) {
        const inside = this.list(Object.assign({}, state), (t) => t === '\\right' || t === '\\middle');
        parts.push(row(inside, state.tight));
        if (this.peek() === '\\middle') { this.next(); bars.push(this.delimiterToken()); continue; }
        break;
      }
      let close = '.';
      if (this.take('\\right')) close = this.delimiterToken();
      const a = Math.max(...parts.map((p) => Math.max(p.h + 0.05, p.a - 0.22))), b = Math.max(...parts.map((p) => Math.max(p.d + 0.05, p.b - 0.12)));
      const all = [delimiter(open, a, b, 'open')];
      parts.forEach((p, i) => { all.push(p); if (i < bars.length) all.push(delimiter(bars[i], a, b, 'ord')); });
      all.push(delimiter(close, a, b, 'close'));
      return Object.assign({}, row(all, true), { kind: 'inner' });
    }
    braced(over, state) {
      const body = this.group(state);
      const brace = over ? 'M1 9Q1 5 8 5H42Q50 5 50 1Q50 5 58 5H92Q99 5 99 9' : 'M1 1Q1 5 8 5H42Q50 5 50 9Q50 5 58 5H92Q99 5 99 1';
      const draw = { draw: '<svg class="tx-a tx-w" preserveAspectRatio="none" viewBox="0 0 100 10"><path' + THIN + ' d="' + brace + '"/></svg>', tall: 0.3 };
      let label = null;
      if (this.take(over ? '^' : '_')) label = this.group(Object.assign({}, state, { tight: true }));
      if (over) return Object.assign(stack(label ? [{ p: label, s: 0.7 }, draw, { p: body }] : [draw, { p: body }], label ? 2 : 1), { scripted: true });
      if (label) return Object.assign(stack([{ p: body }, draw, { p: label, s: 0.7 }], 0), { scripted: true });
      return stack([{ p: body }, draw], 0);
    }
    environment(name, state) {
      let spec = '';
      if (name === 'array' || name === 'tabular') { this.optional(); spec = this.raw(); } else if (/^alignat/.test(name) || name === 'alignedat') this.raw();
      else if (/matrix\*$/.test(name)) spec = this.optional() || '';
      // the raw text up to its \end
      const from = this.at;
      let deep = 1, to = this.text.length, after = this.text.length;
      const marks = /\\(begin|end)\s*\{([^}]*)\}/g;
      marks.lastIndex = from;
      for (let m; (m = marks.exec(this.text));) {
        deep += m[1] === 'begin' ? 1 : -1;
        if (deep === 0) { to = m.index; after = marks.lastIndex; break; }
      }
      const body = this.text.slice(from, to);
      this.at = after;
      const base = name.replace(/\*$/, '');
      const inner = Object.assign({}, state, { display: /^(align|gather|equation|split|dcases)/.test(base) });
      const rows = splitRows(body).map((line) => {
        const r = { cells: [], extra: 0, line: false };
        let text = line.text !== undefined ? line.text : line;
        text = text.replace(/^\s*(\\hline\s*)+/, () => { r.line = true; return ''; });
        r.extra = line.extra || 0;
        splitCells(text).forEach((cell) => r.cells.push(row(this.sub(cell, Object.assign({}, inner)), state.tight)));
        return r;
      });
      while (rows.length && rows[rows.length - 1].cells.every((c) => c === EMPTY || !c.html)) { const gone = rows.pop(); if (gone.line && rows.length) rows[rows.length - 1].under = true; }
      if (!rows.length) return EMPTY;
      const aligns = [];
      if (base === 'array' || base === 'tabular') {
        aligns.bars = [];
        for (const c of spec.replace(/[@p!]\{[^}]*\}/g, '')) { if (c === '|') aligns.bars[aligns.length] = true; else if (c === 'l' || c === 'r' || c === 'c') aligns.push(c); }
        return table(rows, aligns, 0.06, 0.9);
      }
      if (/^(align|split|eqnarray)/.test(base)) {
        // r l r l ...: no room between a right and its left column, a lot between the pairs
        for (let i = 0; i < 20; ++i) aligns.push(i % 2 ? 'l' : 'r');
        return table(rows, aligns, 0.18, (c, n) => [c > 0 && c % 2 === 0 ? 1 : 0, 0]);
      }
      if (/^(gather|equation|multline)/.test(base)) return table(rows, ['c'], 0.18, 0);
      if (base === 'cases' || base === 'dcases' || base === 'rcases') {
        const t = table(rows, ['l'], 0.1, 0.9);
        return Object.assign({}, row(base === 'rcases' ? [t, delimiter('}', t.a, t.b, 'close')] : [delimiter('{', t.a, t.b, 'open'), t], true), { kind: 'inner' });
      }
      const t = table(rows, spec ? [spec.replace(/[^lcr]/g, '') || 'c'] : ['c'], base === 'smallmatrix' ? 0 : 0.06, base === 'smallmatrix' ? 0.5 : 0.9);
      const fences = { pmatrix: '()', bmatrix: '[]', Bmatrix: '{}', vmatrix: '||' }[base];
      const open = fences ? fences[0] : base === 'Vmatrix' ? '\\|' : '', close = fences ? fences[1] : open;
      const p = open ? row([delimiter(open, t.a, t.b, 'open'), t, delimiter(close, t.a, t.b, 'close')], true) : t;
      return Object.assign({}, p, { kind: 'inner' });
    }
  }
  // The rows of a table: cut at \\ (with its [1em]) outside braces and inner environments.
  function splitRows(text) {
    const out = [];
    let deep = 0, from = 0;
    for (let i = 0; i < text.length; ++i) {
      const c = text[i];
      if (c === '{') ++deep;
      else if (c === '}') --deep;
      else if (c === '\\') {
        if (text.startsWith('\\begin', i)) { ++deep; i += 5; } else if (text.startsWith('\\end', i)) { --deep; i += 3; } else if (text[i + 1] === '\\' && deep <= 0) {
          let end = i + 2, extra = 0;
          const m = /^\s*\[\s*(-?[\d.]+)\s*(em|ex|pt|px|mm|cm)\s*\]/.exec(text.slice(end));
          if (m) { end += m[0].length; extra = Number(m[1]) * { em: 1, ex: 0.45, pt: 1 / 12, px: 1 / 16, mm: 0.24, cm: 2.4 }[m[2]]; }
          out.push(Object.assign(new String(text.slice(from, i)), { text: text.slice(from, i), extra: Math.max(0, Math.min(5, extra)) }));
          i = end - 1; from = end;
        } else ++i;
      }
    }
    out.push(text.slice(from));
    return out;
  }
  function splitCells(text) {
    const out = [];
    let deep = 0, from = 0;
    for (let i = 0; i < text.length; ++i) {
      const c = text[i];
      if (c === '{') ++deep;
      else if (c === '}') --deep;
      else if (c === '\\') { if (text.startsWith('\\begin', i)) { ++deep; i += 5; } else if (text.startsWith('\\end', i)) { --deep; i += 3; } else ++i; }
      else if (c === '&' && deep <= 0) { out.push(text.slice(from, i)); from = i + 1; }
    }
    out.push(text.slice(from));
    return out;
  }

  // The HTML of a formula. display: on a line of its own (bigger fractions, limits above and below).
  function tex(source, display) {
    const text = String(source);
    let html;
    try {
      const r = new Reader(text);
      html = row(r.list({ display: !!display, tight: false }, () => false), false, true).html;
    } catch (e) {
      html = esc(text);      // (too deep or broken: shown as it is written)
    }
    return '<span class="tx" role="math" aria-label="' + esc(text) + '">' + html + '</span>';
  }
  root.Tex = { html: tex, escape: esc, colors: COLORS, knows: (name) => !!(SYMBOLS[name] || COLORS[name] || ACCENTS[name] || SIZES[name] || NAMES.has(name)) };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
