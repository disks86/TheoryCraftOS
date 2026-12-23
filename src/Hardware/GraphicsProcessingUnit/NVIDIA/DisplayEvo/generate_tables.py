#!/usr/bin/env python3
# Writes the generated tables of the DisplayEvo unit from the companions of docs/Hardware/Nvidia/DisplayEvo.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/generate_tables.py
#
#   NvEvoMethodsEvo.hpp   every EVO channel class of DisplayEvo.Methods.md (507a .. 987d)
#   NvEvoMethodsNvd.hpp   every NVDisplay channel class of DisplayEvo.MethodsNvDisplay.md (c37a .. cc7e, software spare layouts)
#   NvEvoCapClasses.hpp   the SF user area classes, the capability classes and the CRC notifier layouts of DisplayEvo.Capabilities.md
#   NvEvoRegsNvd.hpp      the NVDisplay register file of DisplayEvo.Registers.md (GV100 in full, TU102 / GA102 differences, head capability
#                         blocks, TU104 PMGR, the HDA codecs, the open-gpu-kernel-modules excerpts)
#   NvEvoDscTables.hpp    the VESA DSC 1.2 recommended rate-control parameter sets (4:4:4) and RC buffer thresholds. DisplayEvo.md 12.17.3
#                         names VESA DSC 1.2 but does not reproduce the standard's tables; they are taken from the companion that does,
#                         docs/Hardware/Intel/DisplaySkylakeAndLater.DscTables.md sections 2 and 4 (the same VESA values for every vendor).
#
# Every method or register becomes a struct named after it (PascalCase) in a namespace per class or per section:
#   offset(a, b)          the byte offset (method) or BAR0 address (register), with the document's index variables as parameters
#   kWord                 for structure rows (notifiers): the 32-bit word index
#   kName                 a RegisterField {shift, bits} for a bit field "hi:lo NAME" or "n NAME"
#   kNameValue            a named value of that field
#   name(i)               the mask of a one-bit-per-index field ("i NAME(i)", "8 + i NAME(i)", "i*4 NAME(i)", ...)
# Rows whose address or bit expression is not plain arithmetic of numbers and index variables are listed in a comment and left out.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')

LICENSE = '''/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */'''

CPP_KEYWORDS = {'and', 'or', 'not', 'xor', 'bitand', 'bitor', 'compl', 'auto', 'default', 'delete', 'new', 'this', 'true', 'false', 'class',
                'struct', 'union', 'enum', 'int', 'char', 'float', 'double', 'void', 'case', 'switch', 'if', 'else', 'for', 'while', 'do',
                'return', 'static', 'const', 'register'}

STRUCT_NAME = re.compile(r'^(NV_DISP_)?(CORE_|BASE_|OVERLAY_)?(NOTIFIER|NOTIFICATION)')
TOKEN = re.compile(r'\s*(0x[0-9a-fA-F]+|\d+|[A-Za-z_][A-Za-z_0-9]*|==|>=|<=|<<|>>|[-+*()?:<>|&])')


def pascal(name):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    if not out or out[0].isdigit():
        out = 'N' + out
    return out


def snake(name):
    out = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    if not out or out[0].isdigit():
        out = 'n_' + out
    if out in CPP_KEYWORDS:
        out += '_'
    return out


def parse_expression(text):
    """Returns (C++ expression, parameter names) or None when the text is not plain index arithmetic."""
    text = text.strip()
    if not text or text in ('-',) or '"' in text:
        return None
    pos = 0
    tokens = []
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            return None
        tokens.append(m.group(1))
        pos = m.end()
    params = []
    out = []
    for t in tokens:
        if re.match(r'0x[0-9a-fA-F]+$', t) or re.match(r'\d+$', t):
            out.append(t + 'u')
        elif re.match(r'[A-Za-z_]', t):
            if len(t) > 4:
                return None
            if t not in params:
                params.append(t)
            out.append(t)
        else:
            out.append(t)
    return ' '.join(out), params


class Struct:
    def __init__(self, name, offset_expr, params, word=None, comment=''):
        self.name = name
        self.offset_expr = offset_expr
        self.params = params
        self.word = word
        self.comment = comment
        self.members = []
        self.names = set()

    def add(self, name, line):
        if name in self.names:
            return
        self.names.add(name)
        self.members.append(line)


def parse_fields(struct, fields_text):
    if not fields_text.strip():
        return
    for field in split_fields(fields_text):
        m = re.match(r'`([^`]+)`\s+([A-Za-z0-9_]+)(\([a-z, ]+\))?\s*(?:\((.*)\))?\s*$', field.strip())
        if not m:
            continue
        bits, fname, index, values = m.group(1), m.group(2), m.group(3), m.group(4)
        hilo = re.match(r'^(\d+)(?::(\d+))?$', bits)
        if hilo and not index:
            hi = int(hilo.group(1))
            lo = int(hilo.group(2)) if hilo.group(2) is not None else hi
            if hi < lo or hi > 31:
                continue
            pn = pascal(fname)
            struct.add('k' + pn, '  static constexpr Field k%s{%d, %d};' % (pn, lo, hi - lo + 1))
            if values:
                for value in values.split(','):
                    vm = re.match(r'\s*([A-Za-z0-9_]+)=(0x[0-9a-fA-F]+|\d+)\s*$', value)
                    if not vm:
                        continue
                    vn = 'k' + pn + pascal(vm.group(1))
                    struct.add(vn, '  static constexpr uint32_t %s = %s;' % (vn, vm.group(2)))
            continue
        if index and ':' in bits:
            # A field per index ("3 + i*8:i*8 LANE(i)"): a function giving the RegisterField of index i.
            hi_text, lo_text = bits.split(':', 1)
            hi, lo = parse_expression(hi_text), parse_expression(lo_text)
            if not hi or not lo:
                continue
            params = hi[1] + [p for p in lo[1] if p not in hi[1]]
            if not params:
                continue
            fn = snake(fname)
            sig = ', '.join('uint32_t ' + p for p in params)
            struct.add(fn + '()', '  static constexpr Field %s(%s) { return Field{static_cast<uint8_t>(%s), static_cast<uint8_t>((%s) - (%s) + 1u)}; }'
                       % (fn, sig, lo[0], hi[0], lo[0]))
            continue
        if index:
            expr = parse_expression(bits)
            if not expr:
                continue
            cexpr, params = expr
            if not params:
                continue
            fn = snake(fname)
            sig = ', '.join('uint32_t ' + p for p in params)
            struct.add(fn + '()', '  static constexpr uint32_t %s(%s) { return uint32_t{1} << (%s); }' % (fn, sig, cexpr))


def split_fields(text):
    """Fields are separated by '; ' outside parentheses."""
    out, depth, cur = [], 0, ''
    for ch in text:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ';' and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += ch
    if cur.strip():
        out.append(cur)
    return out


def emit_struct(lines, s):
    lines.append('struct %s {' % s.name)
    if s.word is not None:
        lines.append('  static constexpr uint32_t kWord = %s;' % s.word)
    elif s.params:
        sig = ', '.join('uint32_t ' + p for p in s.params)
        lines.append('  static constexpr uint32_t offset(%s) { return static_cast<uint32_t>(%s); }' % (sig, s.offset_expr))
    else:
        lines.append('  static constexpr uint32_t offset() { return static_cast<uint32_t>(%s); }' % s.offset_expr)
    lines.extend(s.members)
    lines.append('};')


def parse_class_doc(path, header_re):
    """Sections '## <header>' with tables. Returns [(namespace, title, [Struct], [skipped], constants)]."""
    text = open(path, encoding='utf-8').read()
    sections = []
    cur = None
    mode = None
    for line in text.splitlines():
        if line.startswith('## ') or line.startswith('### '):
            title = line.lstrip('#').strip()
            ns = header_re(title)
            if ns is None:
                cur = None
                continue
            cur = {'ns': ns, 'title': title, 'structs': [], 'skipped': [], 'names': set(), 'constants': []}
            sections.append(cur)
            mode = None
            continue
        if cur is None:
            continue
        if line.startswith('Structures'):
            mode = 'struct'
            continue
        if line.startswith('Methods') or line.startswith('| Address') or line.startswith('| Offset'):
            if line.startswith('Methods'):
                mode = 'method'
            elif mode is None:
                mode = 'method'
            continue
        if line.startswith('Constants:'):
            for cm in re.finditer(r'([A-Z0-9_]+) = `(0x[0-9a-fA-F]+|\d+)`', line):
                cur['constants'].append((cm.group(1), cm.group(2)))
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')] if line.startswith('| `') else None
        if not cells:
            continue
        addr = cells[0].strip('`')
        name = re.sub(r'\(.*\)$', '', cells[1]).strip()
        fields = cells[-1] if len(cells) >= 3 else ''
        if name in ('DMA', 'DMA_NOP') and mode == 'method':
            continue
        sname = pascal(name)
        base = sname
        n = 2
        while sname in cur['names']:
            sname = '%s_%d' % (base, n)
            n += 1
        # Some classes list their notifier words in the method table (907d on): a row named after a notifier is a structure word.
        if mode == 'struct' or STRUCT_NAME.match(name):
            m = re.match(r'^(0x[0-9a-fA-F]+|\d+)$', addr)
            if not m:
                cur['skipped'].append(cells[1])
                continue
            s = Struct(sname, None, [], word=addr)
        else:
            expr = parse_expression(addr)
            if not expr:
                cur['skipped'].append(cells[1])
                continue
            s = Struct(sname, expr[0], expr[1])
        cur['names'].add(sname)
        parse_fields(s, fields)
        cur['structs'].append(s)
    return sections


def class_namespace(title):
    m = re.match(r'Class 0x([0-9A-Fa-f]{4})([A-Z]*)\b', title)
    if not m:
        return None
    suffix = m.group(2).lower()
    ns = 'c' + m.group(1).lower()
    if suffix:
        ns += '_' + suffix
    return ns


REG_SECTIONS = [
    (r'^GV100 display registers', 'gv100'),
    (r'^TU102: registers', 'tu102'),
    (r'^GA102: registers', 'ga102'),
    (r'^GV100 head capability block', 'gv100_head'),
    (r'^TU104 head capability block', 'tu104_head'),
    (r'^TU104 PMGR', 'tu104_pmgr'),
    (r'^TU104 HDA codec', 'tu104_hda'),
    (r'^GA102 HDA codec', 'ga102_hda'),
    (r'^v(\d\d_\d\d)$', None),
]


def register_namespace(title):
    for pattern, ns in REG_SECTIONS:
        m = re.match(pattern, title)
        if m:
            return ns if ns else 'v' + m.group(1)
    return None


def write_header(filename, intro, sections, outer):
    lines = [LICENSE, '', '// GENERATED by generate_tables.py beside this file from ' + intro[0] + ': do not edit; change the document and generate again.']
    lines += ['// ' + l for l in intro[1:]]
    lines += ['#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
              'namespace hardware::nv_evo::%s {' % outer, '', 'using Field = driver::RegisterField;', '']
    count = 0
    for sec in sections:
        lines.append('// %s' % sec['title'])
        lines.append('namespace %s {' % sec['ns'])
        for name, value in sec['constants']:
            lines.append('inline constexpr uint32_t k%s = %s;' % (pascal(name), value))
        for s in sec['structs']:
            emit_struct(lines, s)
            count += 1
        if sec['skipped']:
            lines.append('// Not plain index arithmetic, left out: ' + ', '.join(sec['skipped']))
        lines.append('}  // namespace %s' % sec['ns'])
        lines.append('')
    lines.append('}  // namespace hardware::nv_evo::%s' % outer)
    lines.append('')
    open(os.path.join(HERE, filename), 'w', encoding='utf-8').write('\n'.join(lines))
    return count


def write_dsc_tables():
    path = os.path.join(REPO, 'docs', 'Hardware', 'Intel', 'DisplaySkylakeAndLater.DscTables.md')
    text = open(path, encoding='utf-8').read()
    sec2 = text[text.index('## 2. RC buffer thresholds'):text.index('## 3.')]
    sec4 = text[text.index('## 4. DSC 1.2 4:4:4 values'):]
    bits = None
    for line in sec2.splitlines():
        if line.startswith('| Bits |'):
            bits = [int(c) for c in line.strip('|').split('|')[1:]]
    assert bits is not None and len(bits) == 14, bits
    rows = []
    for line in sec4.splitlines():
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 10 or not cells[0].isdigit():
            continue
        nums = [int(c) for c in cells[:9]]
        ranges = []
        for r in cells[9].split(','):
            mn, mx, off = r.strip().split('/')
            ranges.append((int(mn), int(mx), int(off)))
        assert len(ranges) == 15, line
        rows.append((nums, ranges))
    assert len(rows) == 25, len(rows)
    lines = [LICENSE, '', '// GENERATED by generate_tables.py beside this file from docs/Hardware/Intel/DisplaySkylakeAndLater.DscTables.md sections 2',
             '// and 4: do not edit; change the document and generate again. The VESA DSC 1.2 recommended rate-control parameters for 4:4:4',
             '// (RGB) input at 6, 8, 10, 12 and 15 bits per pixel and 8 to 16 bits per component; DisplayEvo.md 12.17.3 names the standard.',
             '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_evo {', '',
             'struct NvEvoDscRcRange {', '  uint8_t min_qp, max_qp;', '  int8_t bpg_offset;', '};', '',
             'struct NvEvoDscRcSet {', '  uint8_t bpp, bpc;   // whole bits per pixel, bits per component',
             '  uint16_t initial_xmit_delay;', '  uint8_t first_line_bpg_offset;', '  uint16_t initial_offset;',
             '  uint8_t flatness_min_qp, flatness_max_qp;', '  uint8_t rc_quant_incr_limit0, rc_quant_incr_limit1;',
             '  NvEvoDscRcRange ranges[15];', '};', '',
             '// The fourteen RC buffer thresholds in bits (the PPS carries each divided by 64).',
             'inline constexpr uint16_t kNvEvoDscRcBufThresh[14] = {%s};' % ', '.join(str(b) for b in bits), '',
             'inline constexpr NvEvoDscRcSet kNvEvoDscRcSets[%d] = {' % len(rows)]
    for nums, ranges in rows:
        rr = ', '.join('{%d, %d, %d}' % r for r in ranges)
        lines.append('  {%d, %d, %d, %d, %d, %d, %d, %d, %d, {%s}},' % (tuple(nums) + (rr,)))
    lines += ['};', '', '}  // namespace hardware::nv_evo', '']
    open(os.path.join(HERE, 'NvEvoDscTables.hpp'), 'w', encoding='utf-8').write('\n'.join(lines))
    return len(rows)


def main():
    evo = parse_class_doc(os.path.join(DOCS, 'DisplayEvo.Methods.md'), class_namespace)
    nvd = parse_class_doc(os.path.join(DOCS, 'DisplayEvo.MethodsNvDisplay.md'), class_namespace)
    caps = parse_class_doc(os.path.join(DOCS, 'DisplayEvo.Capabilities.md'), class_namespace)
    regs = parse_class_doc(os.path.join(DOCS, 'DisplayEvo.Registers.md'), register_namespace)
    assert len(evo) == 35, len(evo)
    assert len(nvd) == 35, len(nvd)
    assert len(caps) == 26, len(caps)
    assert len(regs) >= 8, len(regs)
    n1 = write_header('NvEvoMethodsEvo.hpp', ['docs/Hardware/Nvidia/DisplayEvo.Methods.md',
                      'The EVO channel classes 507a .. 987d: one namespace per class (c507d is the NV50 core channel), one struct per method.',
                      'offset() is the method byte offset in the channel (the push buffer header carries offset >> 2).'], evo, 'evo')
    n2 = write_header('NvEvoMethodsNvd.hpp', ['docs/Hardware/Nvidia/DisplayEvo.MethodsNvDisplay.md',
                      'The NVDisplay channel classes c37a .. cc7e: one namespace per class (cc37d is the GV100 core channel), one struct per method.'],
                      nvd, 'nvd')
    n3 = write_header('NvEvoCapClasses.hpp', ['docs/Hardware/Nvidia/DisplayEvo.Capabilities.md',
                      'The SF user area classes (HDMI infoframes), the capability classes and the CRC notifier layouts. For SF and capability classes',
                      'offset() is the byte offset in the mapped area; for notifiers kWord is the word index.'], caps, 'caps')
    n4 = write_header('NvEvoRegsNvd.hpp', ['docs/Hardware/Nvidia/DisplayEvo.Registers.md',
                      'The NVDisplay register file: GV100 in full, the TU102 and GA102 differences, the head capability blocks, the TU104 PMGR and',
                      'HDA codec, and the open-gpu-kernel-modules excerpts. offset() is the BAR0 address (the head capability blocks: the offset the',
                      'manual gives inside that block).'], regs, 'regs')
    n5 = write_dsc_tables()
    print('methods (EVO) %d, methods (NVDisplay) %d, capability classes %d, registers %d, DSC parameter sets %d' % (n1, n2, n3, n4, n5))


if __name__ == '__main__':
    main()
