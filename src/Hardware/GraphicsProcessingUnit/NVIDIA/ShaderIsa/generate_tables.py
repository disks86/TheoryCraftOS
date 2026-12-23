#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Writes the generated tables of the NVIDIA shader ISA unit from the companion files of docs/Hardware/Nvidia/ShaderIsa.md, so that the code
# and the document cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/generate_tables.py
#
# NvIsaSphFields.hpp: every field of the shader program header (ShaderIsa.ProgramHeader.md), version 3 and 4, type 1 (VTG) and 2 (PS).
# NvIsaSm70Rows.inc: every row of the NAK tables of ShaderIsa.Sm70Volta.md (instruction, condition, bit ranges, field text), which the SM 7.0+
#   encoder looks up at compile time (NvIsaSm70Table.hpp), so every opcode and field position it uses is the document's.
# NvIsaSm70CodegenRows.inc: the same for the codegen (GV100 emitter) tables of that file, which the encoder consults where a NAK row is cut
#   short in the document (the wide F2F / F2I / FRND opcodes) or where only codegen gives the fields (BAR's barrier and reduction fields).
# NvIsaSm50Rows.inc, NvIsaSm50CodegenRows.inc: the same for ShaderIsa.Sm50Maxwell.md (NAK and GM107 codegen tables).
# NvIsaSm32Rows.inc, NvIsaSm32CodegenRows.inc: the same for ShaderIsa.Sm32Kepler.md (NAK and GK110 codegen tables).
# NvIsaSm20Rows.inc, NvIsaSm20CodegenRows.inc: the same for ShaderIsa.Sm20Fermi.md (NAK and NVC0 codegen tables, SM 2.x and SM 3.0).
# NvIsaNv50CodegenRows.inc: the NV50 codegen tables of ShaderIsa.Nv50Tesla.md (one "###" heading per instruction or shared helper).
# NvIsaNv50EnvydisRows.inc: the envydis decoding tables of ShaderIsa.Nv50Envydis.md (value, mask, what the entry decodes as, its program
#   type and chip restrictions) and the operand field definitions, which the NV50 decoder walks.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))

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


def camel(name):
    return 'k' + ''.join(part.capitalize() for part in name.lower().split('_') if part)


# ShaderIsa.md 11.1 (prose, from NVIDIA's SPH specification): ten fixed-function texture coordinate vectors, followed by reserved bits that
# the version 4 header uses for system values D. The table gives the arrays' stride but not their length; every other array runs up to the
# next field.
FIXED_COUNTS = {'TEX_IMAP_S': 10, 'TEX_IMAP_T': 10, 'TEX_IMAP_R': 10, 'TEX_IMAP_Q': 10,
                'TEX_OMAP_S': 10, 'TEX_OMAP_T': 10, 'TEX_OMAP_R': 10, 'TEX_OMAP_Q': 10,
                'TEX_VMAP_S': 10, 'TEX_VMAP_T': 10, 'TEX_VMAP_R': 10, 'TEX_VMAP_Q': 10,
                'TEX_IMAP_S_EXT': 10, 'TEX_IMAP_T_EXT': 10, 'TEX_IMAP_R_EXT': 10, 'TEX_IMAP_Q_EXT': 10}


PIXEL_IMAP_VALUES = 'UNUSED = 0, CONSTANT = 1, PERSPECTIVE = 2, SCREEN_LINEAR = 3'


def parse_sph():
    text = open(os.path.join(repo, 'docs/Hardware/Nvidia/ShaderIsa.ProgramHeader.md')).read()
    tables = {}
    version = None
    kind = None
    for line in text.splitlines():
        m = re.match(r'## SPH version (\d)', line)
        if m:
            version = int(m.group(1))
            continue
        m = re.match(r'### Type (\d)', line)
        if m:
            kind = int(m.group(1))
            tables[(version, kind)] = []
            continue
        if not line.startswith('| ') or line.startswith('| Bits') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        bits, name, values = cells[0], cells[1], cells[2] if len(cells) > 2 else ''
        array = name.endswith('[i]')
        name = name[:-3] if array else name
        m = re.match(r'^\((\d+) \+ (\d+)\*i\):\((\d+) \+ (\d+)\*i\)$', bits)
        if m:
            hi, hs, lo, ls = (int(g) for g in m.groups())
            assert hs == ls and array, line
            field = (lo, hi - lo + 1, hs, name, values, True)
        else:
            m = re.match(r'^(\d+) \+ (\d+)\*i$', bits)
            if m:
                assert array, line
                field = (int(m.group(1)), 1, int(m.group(2)), name, values, True)
            else:
                m = re.match(r'^(\d+)(?::(\d+))?$', bits)
                assert m and not array, line
                hi = int(m.group(1))
                lo = int(m.group(2)) if m.group(2) else hi
                field = (lo, hi - lo + 1, 0, name, values, False)
        tables[(version, kind)].append(field)
    return tables


def array_count(field, fields, header_bits):
    lo, width, stride, name, _, _ = field
    if name in FIXED_COUNTS:
        return FIXED_COUNTS[name]
    # Interleaved arrays (X, Y, Z, W at the same stride) form one group; the group ends where the next field starts.
    group = [f for f in fields if f[5] and f[2] == stride and lo - stride < f[0] < lo + stride]
    group_start = min(f[0] for f in group)
    end = min([f[0] for f in fields if f[0] >= group_start + stride and f not in group and f[0] > lo] + [header_bits])
    return (end - group_start) // stride


def write_sph(tables):
    out = [LICENSE, '',
           '// Every field of the NVIDIA shader program header (SPH), versions 3 and 4, types 1 (vertex, tessellation, geometry) and 2 (pixel), from',
           '// docs/Hardware/Nvidia/ShaderIsa.ProgramHeader.md. Generated by generate_tables.py beside this file: change the document and generate again;',
           '// do not edit this file. Bit numbers count from bit 0 of header word 0. An array field i is at bit + i * stride (count elements).',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_isa::sph {', '',
           'struct SphField {',
           '  uint16_t bit;      // lowest bit of element 0',
           '  uint8_t width;     // bits per element',
           '  uint8_t count;     // elements (1: not an array)',
           '  uint8_t stride;    // bits from one element to the next (0: not an array)',
           '};', '']
    names = {(3, 1): 'v3_vtg', (3, 2): 'v3_ps', (4, 1): 'v4_vtg', (4, 2): 'v4_ps'}
    words = {3: 20, 4: 32}
    total = 0
    for key in sorted(tables):
        version, kind = key
        fields = tables[key]
        out.append('namespace %s {   // version %d, type %d (%s)' % (names[key], version, kind, 'VTG' if kind == 1 else 'PS'))
        out.append('inline constexpr uint32_t kWords = %d;' % words[version])
        seen = set()
        for field in fields:
            lo, width, stride, name, values, array = field
            count = array_count(field, fields, words[version] * 32) if array else 1
            assert count >= 1 and lo + (count - 1) * stride + width <= words[version] * 32, (key, name, count)
            cname = camel(name)
            assert cname not in seen, (key, name)
            seen.add(cname)
            out.append('inline constexpr SphField %s{%d, %d, %d, %d};' % (cname, lo, width, count, stride))
            if values:
                # The 2-bit pixel input maps share one value set (PixelImap): named once per header as kPixelImap<Value>.
                shared = values == PIXEL_IMAP_VALUES
                for value in values.split(','):
                    vname, number = (s.strip() for s in value.split('='))
                    constant = '%s%s' % ('kPixelImap' if shared else cname, ''.join(p.capitalize() for p in vname.lower().split('_')))
                    if constant in seen:
                        continue
                    seen.add(constant)
                    out.append('inline constexpr uint32_t %s = %s;' % (constant, number))
            total += 1
        out.append('}  // namespace %s' % names[key])
        out.append('')
    out.append('}  // namespace hardware::nv_isa::sph')
    out.append('')
    open(os.path.join(here, 'NvIsaSphFields.hpp'), 'w').write('\n'.join(out))
    return total


def split_cells(line):
    cells, cell, escaped = [], '', False
    for ch in line.strip()[1:-1]:
        if escaped:
            cell += ch
            escaped = False
        elif ch == '\\':
            escaped = True
        elif ch == '|':
            cells.append(cell.strip())
            cell = ''
        else:
            cell += ch
    cells.append(cell.strip())
    return cells


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def write_sm70_rows():
    # The NAK tables and their helper field encodings (set_mem_order, set_atom_type, ...): the helpers' value-selector tables are skipped, their
    # condition tables kept under the helper's heading.
    instructions, rows = write_sm70_section('## NAK encodings (SM70 to SM120)', '## Codegen encodings (GV100 emitter)', 'NvIsaSm70Rows.inc',
                                            'the NAK tables and helper field encodings', 'Condition', True)
    codegen = write_sm70_section('## Codegen encodings (GV100 emitter)', None, 'NvIsaSm70CodegenRows.inc', 'the codegen (GV100 emitter) tables',
                                 'Condition', False)
    return instructions, rows, codegen


def write_sm70_section(first, last, name, what, header, strict, doc='ShaderIsa.Sm70Volta.md', lenient=()):
    text = open(os.path.join(repo, 'docs/Hardware/Nvidia/' + doc)).read()
    lines = text.splitlines()
    start = lines.index(first)
    end = lines.index(last) if last else len(lines)
    rows = []
    instruction = None
    instructions = 0
    in_table = False
    for line in lines[start:end]:
        if line.startswith('#### '):
            instruction = line[5:].strip()
            instructions += 1
            continue
        if line.startswith('| ' + header + ' |'):
            in_table = True
            continue
        if not line.startswith('|'):
            in_table = False
            continue
        if not in_table or line.startswith('|---'):
            continue
        cells = split_cells(line)
        assert len(cells) == 3, line
        condition, bits, field = cells
        ranges = []
        for part in re.split(r',| or | \+ ', bits):
            part = part.strip()
            m = re.match(r'^(\d+)(?::(\d+))?$', part)
            if m:
                hi = int(m.group(1))
                lo = int(m.group(2)) if m.group(2) else hi
                assert lo <= hi < 128, line
                ranges.append((hi, lo))
        # A helper's rows may name their range by the caller ("range", "bit"); an instruction's rows must give bits.
        if strict and '(' not in instruction and bits not in ('-',) and not ranges and bits not in lenient:
            raise SystemExit('unreadable bit range: ' + line)
        while len(ranges) < 2:
            ranges.append((0xff, 0xff))
        rows.append('{%s, %s, %s, %d, %d, %d, %d, %s},' % (c_string(instruction), c_string(condition), c_string(bits), ranges[0][0], ranges[0][1],
                                                           ranges[1][0], ranges[1][1], c_string(field)))
    out = ['// Generated by generate_tables.py from docs/Hardware/Nvidia/%s (%s): do not edit.' % (doc, what),
           '// {instruction, condition, bits as written, hi, lo, hi2, lo2, field}: the first two bit ranges; 255 marks one the row does not have.'] + rows + ['']
    open(os.path.join(here, name), 'w').write('\n'.join(out))
    return instructions, len(rows)


# The per-lane FSWZADD operation field is written as a formula of the lane ("29+2i:28+2i"); the encoder takes it from the row's own text.
SM50_LENIENT = ('29+2i:28+2i (lane 0 at 29:28, lane 3 at 35:34)',)


def write_sm50_rows():
    nak = write_sm70_section('## NAK encodings (SM50 to SM62)', '## Codegen encodings (GM107 emitter)', 'NvIsaSm50Rows.inc',
                             'the NAK tables and helper field encodings', 'Condition', True, 'ShaderIsa.Sm50Maxwell.md', SM50_LENIENT)
    codegen = write_sm70_section('## Codegen encodings (GM107 emitter)', None, 'NvIsaSm50CodegenRows.inc', 'the codegen (GM107 emitter) tables',
                                 'Condition', False, 'ShaderIsa.Sm50Maxwell.md')
    return nak, codegen


# The same per-lane FSWZ field on SM 3.2.
SM32_LENIENT = ('32+2i:31+2i (lane 0 at 32:31, lane 3 at 38:37)',)


def write_sm32_rows():
    nak = write_sm70_section('## NAK encodings (SM32 to SM37)', '## Codegen encodings (GK110 emitter)', 'NvIsaSm32Rows.inc',
                             'the NAK tables and helper field encodings', 'Condition', True, 'ShaderIsa.Sm32Kepler.md', SM32_LENIENT)
    codegen = write_sm70_section('## Codegen encodings (GK110 emitter)', None, 'NvIsaSm32CodegenRows.inc', 'the codegen (GK110 emitter) tables',
                                 'Condition', False, 'ShaderIsa.Sm32Kepler.md')
    return nak, codegen


# The same per-lane FSWZ field on SM 2.x.
SM20_LENIENT = ('33+2i:32+2i (lane 0 at 33:32, lane 3 at 39:38)',)


def write_sm20_rows():
    nak = write_sm70_section('## NAK encodings (SM20, also used for SM30)', '## Codegen encodings (NVC0 emitter, SM20 and SM30)', 'NvIsaSm20Rows.inc',
                             'the NAK tables and helper field encodings', 'Condition', True, 'ShaderIsa.Sm20Fermi.md', SM20_LENIENT)
    codegen = write_sm70_section('## Codegen encodings (NVC0 emitter, SM20 and SM30)', None, 'NvIsaSm20CodegenRows.inc', 'the codegen (NVC0 emitter) tables',
                                 'Condition', False, 'ShaderIsa.Sm20Fermi.md')
    return nak, codegen


def write_nv50_rows():
    # The codegen tables: "### NAME" headings, "| Condition | Bits | Value |" tables.
    text = open(os.path.join(repo, 'docs/Hardware/Nvidia/ShaderIsa.Nv50Tesla.md')).read()
    rows = []
    instruction = None
    instructions = 0
    in_table = False
    for line in text.splitlines():
        if line.startswith('### '):
            instruction = line[4:].strip()
            instructions += 1
            in_table = False
            continue
        if line.startswith('| Condition |'):
            in_table = True
            continue
        if not line.startswith('|'):
            in_table = False
            continue
        if not in_table or line.startswith('|---'):
            continue
        cells = split_cells(line)
        assert len(cells) == 3, line
        condition, bits, field = cells
        ranges = []
        for part in bits.split(','):
            m = re.match(r'^(\d+)(?::(\d+))?$', part.strip())
            if m:
                hi = int(m.group(1))
                lo = int(m.group(2)) if m.group(2) else hi
                assert lo <= hi < 64, line
                ranges.append((hi, lo))
        while len(ranges) < 2:
            ranges.append((0xff, 0xff))
        rows.append('{%s, %s, %s, %d, %d, %d, %d, %s},' % (c_string(instruction), c_string(condition), c_string(bits), ranges[0][0], ranges[0][1],
                                                           ranges[1][0], ranges[1][1], c_string(field)))
    out = ['// Generated by generate_tables.py from docs/Hardware/Nvidia/ShaderIsa.Nv50Tesla.md (the NV50 codegen tables): do not edit.',
           '// {instruction, condition, bits as written, hi, lo, hi2, lo2, field}: the first two bit ranges; 255 marks one the row does not have.'] + rows + ['']
    open(os.path.join(here, 'NvIsaNv50CodegenRows.inc'), 'w').write('\n'.join(out))
    return instructions, len(rows)


PTYPES = {'VP': 1, 'GP': 2, 'FP': 4, 'CP': 8}
FMASKS = {'SM11': 1, 'SM12': 2, 'FP64': 4, 'D3D10_1': 8}


def bit_list(text):
    # "21:16 + 59:34" or "27:26 + 34" -> [(lo, width), ...] in the order given (the first range holds the low bits).
    out = []
    for part in text.split('+'):
        m = re.match(r'^\s*(\d+)(?::(\d+))?\s*$', part)
        assert m, text
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) else hi
        assert lo <= hi < 64, text
        out.append((lo, hi - lo + 1))
    return out


def parse_operand(name, meaning):
    # Returns (kind, file, bits list, scale, signed, flags, buffer bits, index bits, count bits / count, mask bits) as a C initializer.
    kind = 'Other'
    file = ''
    ranges = []
    scale = 1
    signed = False
    post_inc = False
    pair = 0
    buffer_bits = []
    index_bits = []
    count = 0
    count_bits = []
    mask_bits = []
    half = False
    m = re.match(r'^register: \$(\w+) register, bits ([\d:+ ]+?)(?:;|$)', meaning)
    if m:
        kind = 'Register'
        file = m.group(1)
        ranges = bit_list(m.group(2))
        if '64-bit pair' in meaning:
            pair = 2
        if '128-bit quad' in meaning:
            pair = 4
        half = '16-bit half' in meaning
    elif meaning.startswith('register: $c register, (implied'):
        kind = 'Implied'
        file = 'c'
    elif meaning.startswith('immediate: bits '):
        kind = 'Immediate'
        body = meaning[len('immediate: bits '):]
        signed = '(signed)' in body
        ranges = bit_list(body.replace('(signed)', ''))
    elif meaning.startswith('ignored field: bits '):
        kind = 'Ignored'
        ranges = bit_list(meaning[len('ignored field: bits '):].replace('38:38', '38'))
    elif meaning.startswith('branch target: bits ') or meaning.startswith('code target: bits '):
        kind = 'Target'
        body = meaning.split('bits ', 1)[1].split('(')[0]
        ranges = bit_list(body)
        scale = 4
    elif meaning.startswith('memory operand: '):
        kind = 'Memory'
        m = re.match(r'^memory operand: (\w)\[\] space', meaning)
        file = m.group(1)
        m = re.search(r'buffer index bits ([\d:+ ]+?),', meaning)
        if m:
            buffer_bits = bit_list(m.group(1))
        m = re.search(r'\$a index \$a register, bits ([\d:+ ]+?);', meaning)
        if m:
            index_bits = bit_list(m.group(1))
        m = re.search(r'address register \$r register, bits ([\d:+ ]+)$', meaning)
        if m:
            kind = 'GlobalMemory'
            ranges = bit_list(m.group(1))
        m = re.search(r'offset bits ([\d:+ ]+?) \((unsigned|signed), scaled by (\d)\)', meaning)
        if m:
            ranges = bit_list(m.group(1))
            signed = m.group(2) == 'signed'
            scale = int(m.group(3))
        m = re.search(r'offset bits ([\d:]+) \(shift right (\d)\)', meaning)
        if m:
            ranges = bit_list(m.group(1))
            scale = 1 << int(m.group(2))
        post_inc = 'post-increment' in meaning
        assert ranges, (name, meaning)
    elif meaning.startswith('register vector: '):
        kind = 'Vector'
        file = 'r'
        m = re.search(r'from bits ([\d:]+), count (?:fixed count (\d)|bits ([\d:]+) \(plus 1\)), mask (all|bits ([\d:+ ]+))$', meaning)
        assert m, meaning
        ranges = bit_list(m.group(1))
        if m.group(2):
            count = int(m.group(2))
        else:
            count_bits = bit_list(m.group(3))
        if m.group(5):
            mask_bits = bit_list(m.group(5))
    elif meaning.startswith('see table '):
        kind = 'Table'
    else:
        raise SystemExit('unreadable operand: %s %s' % (name, meaning))

    def ranges_c(r):
        r = r + [(0, 0)] * (2 - len(r))
        assert len(r) == 2
        return '{{%d, %d}, {%d, %d}}' % (r[0][0], r[0][1], r[1][0], r[1][1])
    flags = []
    if signed:
        flags.append('kNv50OperandSigned')
    if post_inc:
        flags.append('kNv50OperandPostIncrement')
    if half:
        flags.append('kNv50OperandHalf')
    return '{%s, Nv50OperandKind::%s, %s, %s, %d, %d, %s, %s, %s, %d, %s, %s},' % (
        c_string(name), kind, c_string(file), ranges_c(ranges), scale, pair, ' | '.join(flags) if flags else '0',
        ranges_c(buffer_bits), ranges_c(index_bits), count, ranges_c(count_bits), ranges_c(mask_bits))


def write_nv50_envydis():
    text = open(os.path.join(repo, 'docs/Hardware/Nvidia/ShaderIsa.Nv50Envydis.md')).read()
    tables = []
    rows = []
    operands = []
    section = None
    for line in text.splitlines():
        m = re.match(r'^## \[(\w+)\]$', line)
        if m:
            tables.append([m.group(1), len(rows), 0])
            section = 'table'
            continue
        if line.startswith('## Operand fields'):
            section = 'operands'
            continue
        if line.startswith('## '):
            section = None
            continue
        if not line.startswith('| ') or line.startswith('|---') or line.startswith('| Value') or line.startswith('| Name'):
            continue
        cells = split_cells(line)
        if section == 'table':
            assert len(cells) == 5, line
            value, mask, _, decodes, restriction = cells
            value = int(value.strip('`'), 16)
            mask = int(mask.strip('`'), 16)
            assert value & ~mask == 0, line
            ptype = 0
            fmask = 0
            for part in restriction.split(';'):
                part = part.strip()
                if part.startswith('ptype '):
                    for t in part[6:].split('/'):
                        ptype |= PTYPES[t]
                elif part.startswith('fmask '):
                    fmask |= FMASKS[part[6:]]
                else:
                    assert part == '', line
            rows.append('{0x%016xull, 0x%016xull, %d, %d, %s},' % (value, mask, ptype, fmask, c_string(decodes)))
            tables[-1][2] += 1
        elif section == 'operands':
            assert len(cells) == 2, line
            operands.append(parse_operand(cells[0], cells[1]))
    out = ['// Generated by generate_tables.py from docs/Hardware/Nvidia/ShaderIsa.Nv50Envydis.md (the envydis G80 decoding tables): do not edit.',
           '#ifdef NV50_ENVYDIS_TABLES',
           '// {name, first row, row count}']
    out += ['{%s, %d, %d},' % (c_string(name), first, count) for name, first, count in tables]
    out += ['#endif', '#ifdef NV50_ENVYDIS_ROWS',
            '// {value, mask, program types (1 VP, 2 GP, 4 FP, 8 CP; 0 any), chips (1 SM11, 2 SM12, 4 FP64, 8 D3D10_1; 0 any), decodes as}']
    out += rows
    out += ['#endif', '#ifdef NV50_ENVYDIS_OPERANDS',
            '// {name, kind, file, field bits (lo, width) x2, scale, register count, flags, buffer bits x2, $a index bits x2, fixed count,',
            '//  count bits x2, mask bits x2}']
    out += operands
    out += ['#endif', '']
    open(os.path.join(here, 'NvIsaNv50EnvydisRows.inc'), 'w').write('\n'.join(out))
    return len(tables), len(rows), len(operands)


if __name__ == '__main__':
    count = write_sph(parse_sph())
    print('NvIsaSphFields.hpp: %d fields' % count)
    instructions, rows, codegen = write_sm70_rows()
    print('NvIsaSm70Rows.inc: %d instructions, %d rows' % (instructions, rows))
    print('NvIsaSm70CodegenRows.inc: %d tables, %d rows' % codegen)
    nak50, codegen50 = write_sm50_rows()
    print('NvIsaSm50Rows.inc: %d instructions, %d rows' % nak50)
    print('NvIsaSm50CodegenRows.inc: %d tables, %d rows' % codegen50)
    nak32, codegen32 = write_sm32_rows()
    print('NvIsaSm32Rows.inc: %d instructions, %d rows' % nak32)
    print('NvIsaSm32CodegenRows.inc: %d tables, %d rows' % codegen32)
    nak20, codegen20 = write_sm20_rows()
    print('NvIsaSm20Rows.inc: %d instructions, %d rows' % nak20)
    print('NvIsaSm20CodegenRows.inc: %d tables, %d rows' % codegen20)
    nv50 = write_nv50_rows()
    print('NvIsaNv50CodegenRows.inc: %d tables, %d rows' % nv50)
    print('NvIsaNv50EnvydisRows.inc: %d tables, %d rows, %d operands' % write_nv50_envydis())
