R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: the text of questions.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// Markdown as Perseus exercises write it: the usual blocks and marks, formulas between $ signs, and widgets as [[☃ name 1]]. The result is HTML in which only
// what is made here is markup: whatever the text says is escaped. A widget is <span class="widget" data-widget="name 1">, filled in by the exercise script.
'use strict';
(function (root) {
  const esc = root.Tex.escape;
  const WIDGET = /^\[\[☃ ([a-z-]+ [0-9]+)\]\]/;

  // The end of a formula that begins with $ at `from` (the place after its closing $), or -1. Braces and \$ are stepped over; an empty line ends the paragraph.
  function formulaEnd(text, from) {
    let deep = 0;
    for (let i = from + 1; i < text.length; ++i) {
      const c = text[i];
      if (c === '\\') ++i;
      else if (c === '$' && deep <= 0) return i + 1;
      else if (c === '{') ++deep;
      else if (c === '}') --deep;
      else if (c === '\n' && /^\n[ \t]*\n/.test(text.slice(i, i + 40))) return -1;
    }
    return -1;
  }

  // --- Marks within a line. `o` has image(address, alternative text) and link(address).
  function inline(text, o, deep) {
    let out = '', plain = '';
    const level = deep || 0;
    const flush = () => { out += esc(plain).replace(/ {2,}\n/g, '<br>').replace(/\n/g, ' '); plain = ''; };
    if (level > 20) return esc(text);
    for (let i = 0; i < text.length;) {
      const c = text[i], rest = text.slice(i);
      let m;
      if (c === '\\' && i + 1 < text.length) {
        if (/[^0-9A-Za-z\s]/.test(text[i + 1])) { plain += text[i + 1]; i += 2; continue; }
      } else if (c === '$') {
        const end = formulaEnd(text, i);
        if (end > 0) { flush(); out += root.Tex.html(text.slice(i + 1, end - 1), false); i = end; continue; }
      } else if (c === '[') {
        if ((m = WIDGET.exec(rest))) { flush(); out += '<span class="widget" data-widget="' + esc(m[1]) + '"></span>'; i += m[0].length; continue; }
        if ((m = linkAt(rest, 0))) { flush(); out += o.link(m.address, inline(m.text, o, level + 1)); i += m.length; continue; }
      } else if (c === '!' && rest[1] === '[') {
        if ((m = linkAt(rest, 1))) { flush(); out += o.image(m.address, m.text); i += m.length; continue; }
      } else if (c === '`') {
        if ((m = /^(`+)\s*([^]*?[^`])\s*\1(?!`)/.exec(rest))) { flush(); out += '<code>' + esc(m[2]) + '</code>'; i += m[0].length; continue; }
      } else if (c === '*' || c === '_' || c === '~') {
        const end = emphasisEnd(text, i);
        if (end) { flush(); out += '<' + end.tag + '>' + inline(text.slice(i + end.mark, end.to), o, level + 1) + '</' + end.tag + '>'; i = end.to + end.mark; continue; }
        // (a mark that nothing closes is a letter: all of it, so that ** is not read as an empty *)
        const run = /^(\*+|_+|~+)/.exec(rest)[0];
        plain += run; i += run.length; continue;
      } else if (c === '<') {
        if ((m = /^<(https?:[^ >]+)>/.exec(rest))) { flush(); out += o.link(m[1], esc(m[1])); i += m[0].length; continue; }
        if ((m = /^<br\s*\/?>/i.exec(rest))) { flush(); out += '<br>'; i += m[0].length; continue; }
      } else if (c === '&' && (m = /^&(amp|lt|gt|quot|nbsp|#x?[0-9a-f]{1,6});/i.exec(rest))) {      // (an entity is the character it names)
        flush(); out += m[0]; i += m[0].length; continue;
      } else if (c === 'h' && (i === 0 || /[\s(]/.test(text[i - 1])) && (m = /^https?:\/\/[^\s<]+[^<.,:;"')\]\s]/.exec(rest))) { flush(); out += o.link(m[0], esc(m[0])); i += m[0].length; continue; }
      plain += c;
      ++i;
    }
    flush();
    return out;
  }
  // [text](address "title") whose [ is at `at`.
  function linkAt(text, at) {
    let deep = 0, i = at;
    for (; i < text.length && i < 4000; ++i) {
      const c = text[i];
      if (c === '\\') ++i;
      else if (c === '$') { const end = formulaEnd(text, i); if (end > 0) i = end - 1; }
      else if (c === '[') ++deep;
      else if (c === ']' && --deep === 0) break;
    }
    if (i >= text.length || text[i] !== ']' || text[i + 1] !== '(') return null;
    const m = /^\(\s*<?((?:\$\{[^}]*\}|\([^()]*\)|[^\s()>\\]|\\[^])*)>?(?:\s+['"]([^]*?)['"])?\s*\)/.exec(text.slice(i + 1));
    if (!m) return null;
    return { text: text.slice(at + 1, i), address: m[1].replace(/\\([^0-9A-Za-z\s])/g, '$1'), length: i + 1 + m[0].length };
  }
  // Where the emphasis that begins at `at` ends: {tag, mark (its length), to}, or null.
  function emphasisEnd(text, at) {
    const c = text[at], twice = text[at + 1] === c;
    if (c === '~' && !twice) return null;
    const mark = twice ? 2 : 1;
    if (c === '_' && !twice && at > 0 && /\w/.test(text[at - 1])) return null;
    if (!twice && /\s/.test(text[at + 1] || ' ')) return null;
    for (let i = at + mark; i < text.length; ++i) {
      const k = text[i];
      if (k === '\\') { ++i; continue; }
      if (k === '$') { const end = formulaEnd(text, i); if (end > 0) { i = end - 1; continue; } }
      if (k === '`') { const end = text.indexOf('`', i + 1); if (end > 0) { i = end; continue; } }
      if (k === '[' && WIDGET.test(text.slice(i, i + 80))) { i = text.indexOf(']]', i) + 1; continue; }
      if (k !== c) continue;
      let run = 1;
      while (text[i + run] === c) ++run;
      if (mark === 2) {
        if (run >= 2 && i > at + 2) return { tag: c === '~' ? 'del' : c === '*' ? 'strong' : 'u', mark, to: run > 2 ? i + run - 2 : i };
        i += run - 1;
      } else {
        if (run === 2) { const inner = emphasisEnd(text, i); if (inner) { i = inner.to + 1; continue; } i += 1; continue; }
        if (c === '_' && /\w/.test(text[i + run] || ' ')) continue;
        if (!/\s/.test(text[i - 1]) && i > at + 1) return { tag: 'em', mark, to: run > 1 ? i + run - 1 : i };
      }
    }
    return null;
  }

  // --- Blocks
  // A table line cut at its | signs, outside formulas, code and widgets.
  function cells(line) {
    const out = [];
    let from = 0;
    for (let i = 0; i < line.length; ++i) {
      const c = line[i];
      if (c === '\\') ++i;
      else if (c === '$') { const end = formulaEnd(line, i); if (end > 0) i = end - 1; }
      else if (c === '`') { const end = line.indexOf('`', i + 1); if (end > 0) i = end; }
      else if (c === '|') { out.push(line.slice(from, i)); from = i + 1; }
    }
    out.push(line.slice(from));
    return out;
  }
  const RULER = /^ *\|? *:?-+:? *(\| *:?-+:? *)*\|? *$/;
  function tableAt(lines, at) {
    if (at + 1 >= lines.length || lines[at].indexOf('|') < 0 || lines[at + 1].indexOf('|') < 0 && !/^ *\|?:?-+:?\|? *$/.test(lines[at + 1]) || !RULER.test(lines[at + 1])) return null;
    const piped = /^ *\|/.test(lines[at]) && /^ *\|/.test(lines[at + 1]) || /^ *\|.*\| *$/.test(lines[at]);
    const trim = (line) => {
      const list = cells(line);
      if (piped && list.length > 1 && !list[0].trim()) list.shift();
      if (piped && list.length > 1 && !list[list.length - 1].trim()) list.pop();
      return list;
    };
    const aligns = lines[at + 1].replace(/^ *\||\| *$/g, '').split('|').map((c) => { const t = c.trim(); return /^:.*:$/.test(t) ? 'center' : /:$/.test(t) ? 'right' : /^:/.test(t) ? 'left' : ''; });
    const rows = [];
    let i = at + 2;
    for (; i < lines.length && lines[i].indexOf('|') >= 0 && lines[i].trim(); ++i) rows.push(trim(lines[i]));
    return { head: trim(lines[at]), aligns, rows, end: i };
  }
  const BULLET = /^( *)([*+-]|\d+\.) +/;

  function blocks(text, o, deep) {
    const level = deep || 0;
    if (level > 20) return esc(text);
    const lines = text.split('\n');
    let out = '', paragraph = [];
    const flush = () => {
      if (!paragraph.length) return;
      const body = paragraph.join('\n').replace(/^\s+|\s+$/g, '');
      paragraph = [];
      if (!body) return;
      // a formula on its own is set as one; a widget on its own is no line of text
      const whole = body[0] === '$' && formulaEnd(body, 0) === body.length;
      if (whole) { out += '<div class="p formula">' + root.Tex.html(body.slice(1, -1), true) + '</div>'; return; }
      const alone = WIDGET.exec(body);
      out += (alone && alone[0].length === body.length ? '<div class="p alone">' : '<div class="p">') + inline(body, o) + '</div>';
    };
    let open = false;      // (within a formula that goes over lines: no line of it starts a block)
    for (let i = 0; i < lines.length; ++i) {
      const line = lines[i];
      let m;
      if (!line.trim()) { flush(); open = false; continue; }
      if (open) { paragraph.push(line); if (closes(paragraph.join('\n'))) open = false; continue; }
      const table = tableAt(lines, i);
      if (table) {
        flush();
        const cell = (tag, c, k) => '<' + tag + (table.aligns[k] ? ' style="text-align:' + table.aligns[k] + '"' : '') + '>' + inline(c.trim(), o) + '</' + tag + '>';
        out += '<div class="tables"><table>' + (table.head.some((c) => c.trim()) ? '<thead><tr>' + table.head.map((c, k) => cell('th', c, k)).join('') + '</tr></thead>' : '') + '<tbody>' +
          table.rows.map((r) => '<tr>' + r.map((c, k) => cell('td', c, k)).join('') + '</tr>').join('') + '</tbody></table></div>';
        i = table.end - 1;
        continue;
      }
      if ((m = /^ *\|\|\*\*(.*)\*\*\|\| *$/.exec(line))) { flush(); out += '<div class="p title">' + inline(m[1], o) + '</div>'; continue; }
      if ((m = /^ {0,3}(#{1,6}) *([^]+?)#* *$/.exec(line)) && !/^#+$/.test(line.trim())) { flush(); const n = Math.min(6, m[1].length + 1); out += '<h' + n + '>' + inline(m[2], o) + '</h' + n + '>'; continue; }
      if (/^ {0,3}([-*_])( *\1){2,} *$/.test(line)) { flush(); out += '<hr>'; continue; }
      if ((m = /^ {0,3}(```+|~~~+) *(\S*) *$/.exec(line))) {
        flush();
        const code = [];
        for (++i; i < lines.length && !lines[i].trim().startsWith(m[1]); ++i) code.push(lines[i]);
        out += '<pre>' + esc(code.join('\n')) + '</pre>';
        continue;
      }
      if (/^ {0,3}>/.test(line)) {
        flush();
        const quoted = [];
        for (; i < lines.length && lines[i].trim(); ++i) quoted.push(lines[i].replace(/^ {0,3}> ?/, ''));
        --i;
        out += '<blockquote>' + blocks(quoted.join('\n'), o, level + 1) + '</blockquote>';
        continue;
      }
      if ((m = BULLET.exec(line)) && m[1].length < 4) {
        flush();
        const ordered = /\d/.test(m[2]), items = [];
        let item = null, loose = false;
        for (; i < lines.length; ++i) {
          const l = lines[i], b = BULLET.exec(l);
          if (b && b[1].length <= m[1].length + 1 && /\d/.test(b[2]) === ordered) { item = [l.slice(b[0].length)]; items.push(item); continue; }
          if (!l.trim()) {      // (an empty line: the list goes on if the next text belongs to it)
            let n = i + 1;
            while (n < lines.length && !lines[n].trim()) ++n;
            const next = n < lines.length ? lines[n] : '', nb = BULLET.exec(next);
            if (nb && nb[1].length <= m[1].length + 1 ? /\d/.test(nb[2]) === ordered : /^ {2,}\S/.test(next)) { item.push(''); loose = true; continue; }
            break;
          }
          if (!b && !/^ /.test(l) && item[item.length - 1] === '') break;
          item.push(l.replace(new RegExp('^ {0,' + m[0].length + '}'), ''));
        }
        --i;
        out += '<' + (ordered ? 'ol start="' + parseInt(m[2], 10) + '"' : 'ul') + '>' + items.map((it) => {
          const body = it.join('\n').replace(/\s+$/, '');
          return '<li>' + (loose || /\n *([*+-]|\d+\.) /.test(body) || body.indexOf('\n\n') >= 0 ? blocks(body, o, level + 1) : inline(body, o)) + '</li>';
        }).join('') + '</' + (ordered ? 'ol' : 'ul') + '>';
        continue;
      }
      if (/^ {4}/.test(line) && !paragraph.length && !/^\s*(\$|\[\[|!\[|\*\*)/.test(line)) {
        flush();
        const code = [];
        for (; i < lines.length && (/^ {4}/.test(lines[i]) || !lines[i].trim()); ++i) code.push(lines[i].slice(4));
        --i;
        out += '<pre>' + esc(code.join('\n').replace(/\s+$/, '')) + '</pre>';
        continue;
      }
      paragraph.push(line);
      open = !closes(paragraph.join('\n'));
    }
    flush();
    return out;
  }
  // Is every formula of this text closed?
  function closes(text) {
    for (let i = 0; i < text.length; ++i) {
      if (text[i] === '\\') ++i;
      else if (text[i] === '$') {
        const end = formulaEnd(text, i);
        if (end < 0) {      // (a lone $ that stands for money does not hold the text open: only one whose formula has begun an environment)
          return text.indexOf('\\begin', i) < 0;
        }
        i = end - 1;
      }
    }
    return true;
  }
  // Two columns, divided by a line of five or more = signs.
  function document(text, o) {
    const source = String(text || '').replace(/\r\n?/g, '\n').replace(/\t/g, '    ');
    const columns = source.split(/\n *={5,} *\n/);
    if (columns.length === 2) return '<div class="columns"><div>' + blocks(columns[0], o) + '</div><div>' + blocks(columns[1], o) + '</div></div>';
    return blocks(source, o);
  }
  root.Markdown = { html: document, inline: (text, o) => inline(String(text || ''), o) };
})(typeof globalThis !== 'undefined' ? globalThis : window);
)PLAYER"
