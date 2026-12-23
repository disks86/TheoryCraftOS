#!/usr/bin/env python3
# Writes IntelIclCommands.hpp from the command companions of docs/Hardware/Intel/Gen11IceLake.md:
#   Gen11IceLake.Commands.md       MI and render (3D, GPGPU, media) commands     -> namespace command
#   Gen11IceLake.VideoCommands.md  MFX, HCP, HuC, VDEnc, VEBOX and SFC commands  -> namespace video
#   Gen11IceLake.Structures.md     state structures and enumerations             -> namespaces structure, enums
#   Gen11IceLake.Blitter.md        section 3, the XY_* command headers           -> namespace blt
# Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/generate_commands.py
# Do not edit the output by hand: change the document and generate again.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
doc = os.path.join(repo, 'docs/Hardware/Intel')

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


def words(name):
    return [p for p in re.split(r'[^0-9A-Za-z]+', name) if p]


def camel(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in words(name))


def snake(name):
    s = '_'.join(p.lower() for p in words(name))
    if not s or s[0].isdigit():
        s = 'gfx' + s
    return s


def unescape(text):
    return text.replace('&lt;', '<').replace('&gt;', '>').replace('&amp;', '&').replace('\\|', '|')


def split_row(line):
    # Cells are separated by " | "; an escaped pipe inside a cell is "\|".
    body = line.strip()[1:-1]
    cells = re.split(r'(?<!\\) \| ', ' ' + body + ' ')
    return [c.strip() for c in cells]


FIELD = re.compile(r'DW(\d+)\[(\d+):(\d+)\] (.*)')
GROUP = re.compile(r'GROUP x(\d+) from DW(\d+)(?: \+(\d+) bits)?, (\d+) bits each: \[(.*)\]')


def parse_values(text):
    # "{0=GGTT, 1=PPGTT}" -> [(0, 'GGTT'), (1, 'PPGTT')]; names may hold commas inside parentheses.
    parts = re.split(r'(?:^|, )(-?(?:0x[0-9a-fA-F]+|\d+))=', text)
    out = []
    for i in range(1, len(parts), 2):
        out.append((int(parts[i], 0), parts[i + 1].strip()))
    return out


def parse_field(text):
    m = FIELD.fullmatch(text.strip())
    assert m, text
    dw, hi, lo, rest = int(m.group(1)), int(m.group(2)), int(m.group(3)), unescape(m.group(4))
    assert hi >= lo, text
    values = []
    mv = re.search(r' \{(.*)\}$', rest)
    if mv:
        values = parse_values(mv.group(1))
        rest = rest[:mv.start()]
    fixed = None
    nonzero = False
    kind = ''
    name = rest
    mp = re.search(r' \((.*)\)$', rest)
    while mp:
        inner = mp.group(1)
        name = rest[:mp.start()]
        for part in [p.strip() for p in inner.split(',')]:
            mf = re.fullmatch(r'=(-?\d+)', part)
            if mf:
                fixed = int(mf.group(1))
            elif part == 'nonzero':
                nonzero = True
            elif part.startswith('prefix '):
                pass
            elif not kind:
                kind = part
        rest = name
        mp = re.search(r' \(([^()]*)\)$', rest)
    return dict(dword=dw, lo=lo, width=hi - lo + 1, name=name.strip(), values=values, fixed=fixed, nonzero=nonzero, kind=kind)


def parse_items(text):
    fields, groups = [], []
    for item in text.split('<br>'):
        item = item.strip()
        if not item:
            continue
        mg = GROUP.fullmatch(unescape(item))
        if mg:
            inner = [parse_field(x) for x in mg.group(5).split('; ') if x != '(nested group)']   # nested: entries only
            groups.append(dict(count=int(mg.group(1)), dword=int(mg.group(2)), bit=int(mg.group(3) or 0),
                               bits=int(mg.group(4)), fields=inner))
        else:
            fields.append(parse_field(item))
    return fields, groups


def read_table(path, want_cells):
    rows = []
    section = None
    for line in open(path, encoding='utf-8').read().splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            continue
        if not line.startswith('| `'):
            continue
        cells = split_row(line)
        rows.append((section, cells))
    return rows


def value_name(text):
    c = camel(text)
    if not c:
        return None
    return c


def emit_fields(out, prefix, fields, used):
    lines = []
    nonzero = []
    for f in fields:
        base = prefix + (camel(f['name']) or 'Field')
        key = 'k' + base
        if key in used:
            key = 'k%sDw%d' % (base, f['dword'])
            n = 2
            while key in used:
                key = 'k%sDw%d_%d' % (base, f['dword'], n)
                n += 1
        used.add(key)
        lines.append('inline constexpr CommandField %s{%d, %d, %d};' % (key, f['dword'], f['lo'], f['width']))
        if f['nonzero']:
            nonzero.append(key)
        for v, vname in f['values']:
            vn = value_name(vname)
            if vn is None:
                continue
            vkey = '%s_%s' % (key, vn)
            if vkey in used:
                continue
            used.add(vkey)
            assert -(1 << 31) <= v < (1 << 32), (key, v)
            lines.append('inline constexpr uint32_t %s = %du;' % (vkey, v & 0xFFFFFFFF))
    out += lines
    return nonzero


def emit_item(out, name, header, length, bias, engine, origin, fields_text):
    ns = snake(name)
    fields, groups = parse_items(fields_text)
    out.append('namespace %s {   // %s%s' % (ns, name, (', ' + origin) if origin else ''))
    if header is not None:
        out.append('inline constexpr uint32_t kHeader = 0x%08X;' % header)
        out.append('inline constexpr uint32_t kBias = %d;' % bias)
    out.append('inline constexpr uint32_t kLength = %d;   // dwords; 0: variable' % length)
    if engine:
        out.append('inline constexpr uint32_t kEngines = %s;' % engine)
    used = set(['kHeader', 'kBias', 'kLength', 'kEngines', 'kNonzero', 'kNonzeroCount'])
    nonzero = emit_fields(out, '', fields, used)
    for i, g in enumerate(groups):
        gk = 'kGroup%d' % i
        used.add(gk)
        out.append('inline constexpr CommandGroup %s{%d, %d, %d, %d};' % (gk, g['dword'], g['bit'], g['bits'], g['count']))
        nonzero += emit_fields(out, 'Group%d' % i, g['fields'], used)
    if nonzero:
        out.append('inline constexpr CommandField kNonzero[] = {%s};' % ', '.join(nonzero))
    out.append('}  // namespace %s' % ns)
    return ns, fields


ENGINE_BITS = {'render': 'kEngineRender', 'blitter': 'kEngineBlitter', 'video': 'kEngineVideo', 'all': 'kEngineAll',
               'video enhancement': 'kEngineVideoEnhance', 'vebox': 'kEngineVideoEnhance'}


def engines(text):
    parts = [p.strip() for p in text.split(',') if p.strip()]
    out = []
    for p in parts:
        assert p in ENGINE_BITS, p
        out.append(ENGINE_BITS[p])
    return ' | '.join(out) if out else 'kEngineAll'


OPCODE_FIELD = re.compile(r'(?i)opcode|command type|subtype|pipeline|instruction command|sub-opcode')


def command_tables(path, ns, out, index):
    out.append('namespace %s {' % ns)
    count = 0
    for section, cells in read_table(path, 7):
        assert len(cells) == 7, cells
        name = cells[0].strip('`')
        header = int(cells[1], 16)
        length = 0 if cells[2] == 'var' else int(cells[2])
        bias = int(cells[3])
        sns, fields = emit_item(out, name, header, length, bias, engines(cells[4]), cells[5], cells[6])
        # Every command's header must carry its own fixed fields in dword 0 and nothing else.
        fixed_dw0 = 0
        for f in fields:
            if f['dword'] == 0 and f['fixed'] is not None and OPCODE_FIELD.search(f['name']):
                fixed_dw0 |= (f['fixed'] & ((1 << f['width']) - 1)) << f['lo']
        assert fixed_dw0 == header, (name, hex(fixed_dw0), hex(header))
        dl = [f for f in fields if f['name'] == 'DWord Length' and f['dword'] == 0]
        dlw = dl[0]['width'] if dl else 0
        index.append((ns, sns, name, header, length, bias, dlw))
        count += 1
    out.append('}  // namespace %s' % ns)
    out.append('')
    return count


out = [LICENSE, '',
       '// The commands and structures of Gen11 (Ice Lake, Elkhart Lake, Jasper Lake), generated from the Commands, VideoCommands, Structures',
       '// and Blitter companions of docs/Hardware/Intel/Gen11IceLake.md by generate_commands.py beside this file. Do not edit: change the',
       '// document and generate again.',
       '//',
       '// command::<name>    MI and render engine commands; video::<name> the video engine commands. kHeader is dword 0 with only the',
       '//                    opcode fields set, kLength the total dwords (0 when variable), kBias what the DWord Length field leaves out,',
       '//                    kEngines the engines that run it; each field as a CommandField (dword, low bit, width in bits; a width',
       '//                    above 32 runs on into the next dwords), enumerated values as k<Field>_<Value>, groups (repeated entries)',
       '//                    as kGroup<n> with their fields kGroup<n><Field> relative to one entry, kNonzero the fields that must not',
       '//                    be left zero (MOCS).',
       '// structure::<name>  indirect state and embedded structures, laid out the same way without a header.',
       '// enums::<name>      the companion\'s enumerations.',
       '// blt::<name>        the XY_* blitter commands of the Blitter companion, section 3: opcode, header, DWord Length and total',
       '//                    dwords (kImmediate when n immediate dwords follow; both counts are then the n = 0 values).',
       '#pragma once', '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommandField.hpp"', '',
       'namespace hardware::intel_icl {', '']

index = []
n_cmd = command_tables(os.path.join(doc, 'Gen11IceLake.Commands.md'), 'command', out, index)
n_video = command_tables(os.path.join(doc, 'Gen11IceLake.VideoCommands.md'), 'video', out, index)
assert n_cmd > 130 and n_video > 80, (n_cmd, n_video)

# Structures and enumerations.
out.append('namespace structure {')
n_struct = 0
enums = []
for section, cells in read_table(os.path.join(doc, 'Gen11IceLake.Structures.md'), 4):
    if section == 'Structures':
        assert len(cells) == 4, cells
        name = cells[0].strip('`')
        length = 0 if cells[1] == 'var' else int(cells[1])
        emit_item(out, name, None, length, 0, None, cells[2], cells[3])
        n_struct += 1
    elif section == 'Enumerations':
        assert len(cells) == 4, cells
        enums.append((cells[0].strip('`'), cells[1], cells[2], cells[3]))
    else:
        sys.exit('row in an unknown section: %s' % section)
out.append('}  // namespace structure')
out.append('')
assert n_struct > 50, n_struct

out.append('namespace enums {')
for name, prefix, origin, values in enums:
    ns = snake(name)
    out.append('namespace %s {   // %s, prefix %s, %s' % (ns, name, prefix, origin))
    used = set()
    for v, vname in parse_values(unescape(values)):
        vn = value_name(vname)
        if vn is None or ('k' + vn) in used:
            continue
        used.add('k' + vn)
        out.append('inline constexpr uint32_t k%s = %du;' % (vn, v & 0xFFFFFFFF))
    out.append('}  // namespace %s' % ns)
out.append('}  // namespace enums')
out.append('')

# Blitter companion, section 3.
blt_md = open(os.path.join(doc, 'Gen11IceLake.Blitter.md'), encoding='utf-8').read()
sec = blt_md.split('## 3. Command header', 1)[1].split('\n## ', 1)[0]
blt = []
for line in sec.splitlines():
    if not line.startswith('| XY_'):
        continue
    cells = split_row(line)
    assert len(cells) == 5, cells
    name = cells[0]
    opcode = int(cells[1].strip('`'), 16)
    lf = cells[2].replace(' ', '')
    td = cells[3].replace(' ', '')
    immediate = lf.endswith('+n')
    lfv = int(lf[:-2] if immediate else lf, 0)
    tdv = int(td[:-2] if immediate else td, 0)
    assert td.endswith('+n') == immediate, cells
    assert tdv == lfv + 2, cells   # DWord Length = total dwords - 2 (section 3)
    blt.append((name, opcode, lfv, tdv, immediate))
assert len(blt) == 25, len(blt)
out.append('namespace blt {')
out.append('inline constexpr uint32_t kClient = 2;   // bits 31:29, the 2D client')
out.append('inline constexpr CommandField kOpcodeField{0, 22, 7};')
out.append('inline constexpr CommandField kDwordLength{0, 0, 8};')
for name, opcode, lfv, tdv, immediate in blt:
    ns = snake(name)
    out.append('namespace %s {' % ns)
    out.append('inline constexpr uint32_t kOpcode = 0x%02X;' % opcode)
    out.append('inline constexpr uint32_t kHeader = 0x%08X;' % ((2 << 29) | (opcode << 22)))
    out.append('inline constexpr uint32_t kDwordLength = %d;' % lfv)
    out.append('inline constexpr uint32_t kLength = %d;' % tdv)
    out.append('inline constexpr bool kImmediate = %s;' % ('true' if immediate else 'false'))
    out.append('}  // namespace %s' % ns)
out.append('struct BltInfo {')
out.append('  const char* name;')
out.append('  uint32_t opcode;')
out.append('  uint32_t dword_length;')
out.append('  uint32_t length;')
out.append('  bool immediate;')
out.append('};')
out.append('inline constexpr BltInfo kCommands[] = {')
for name, opcode, lfv, tdv, immediate in blt:
    out.append('    {"%s", 0x%02X, %d, %d, %s},' % (name, opcode, lfv, tdv, 'true' if immediate else 'false'))
out.append('};')
out.append('}  // namespace blt')
out.append('')

# An index of every command for table-driven checks (decoders, tests).
out.append('struct CommandInfo {')
out.append('  const char* name;')
out.append('  uint32_t header;')
out.append('  uint32_t length;        // dwords; 0: variable')
out.append('  uint32_t bias;')
out.append('  uint32_t length_bits;   // width of the DWord Length field (0: the command has none)')
out.append('  bool video;')
out.append('};')
out.append('inline constexpr CommandInfo kCommandTable[] = {')
for ns, sns, name, header, length, bias, dlw in index:
    out.append('    {"%s", 0x%08X, %d, %d, %d, %s},' % (name, header, length, bias, dlw, 'true' if ns == 'video' else 'false'))
out.append('};')
out.append('')
out.append('}  // namespace hardware::intel_icl')
out.append('')

dst = os.path.join(root, 'IntelIclCommands.hpp')
open(dst, 'w', encoding='utf-8').write('\n'.join(out))
print('IntelIclCommands.hpp: %d commands, %d video commands, %d structures, %d enumerations, %d blitter commands' %
      (n_cmd, n_video, n_struct, len(enums), len(blt)))
