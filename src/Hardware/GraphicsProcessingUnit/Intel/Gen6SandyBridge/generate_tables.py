#!/usr/bin/env python3
# Writes the generated headers of the Sandy Bridge unit from its hardware document, so that the tables and the document cannot drift.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/generate_tables.py
#
#   IntelGen6Registers.hpp      every register of docs/Hardware/Intel/Gen6SandyBridge.md section 5 (and the few named only in the text of
#                               sections 9.6, 10.6, 13.3, 14.1 and 15.8), with its access flags (read-only, in the GT power well, masked)
#   IntelGen6CommandTables.hpp  every instruction of Gen6SandyBridge.Commands.md: header dword, length, length bias, engine, every field
#   IntelGen6StateTables.hpp    every enumeration, state structure and genxml-described register of Gen6SandyBridge.State.md
#   IntelGen6FormatTables.hpp   every surface format of Gen6SandyBridge.Formats.md with its capability columns
#   IntelGen6GoldenState.hpp    the golden render state buffer of Gen6SandyBridge.GoldenState.md (batch, data, relocations)
#   IntelGen6ContextImageTables.hpp  the context image layouts of Gen6SandyBridge.ContextImage.md
#   IntelGen6BlitterTables.hpp  every 2D command of Gen6SandyBridge.Blitter.md (opcode, header, dwords, BR fields) and the fixed patterns
#
# The script checks what it reads (counts, order, overlaps of fields) and stops on anything it does not understand.
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Intel')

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


def fail(message):
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read().splitlines()


def pascal(text):
    words = re.findall(r'[A-Za-z0-9]+', text)
    out = ''
    for w in words:
        out += w[0].upper() + w[1:].lower()
    if not out:
        fail('empty name from %r' % text)
    if out[0].isdigit():
        out = 'X' + out
    return out


def write(name, lines):
    path = os.path.join(here, name)
    text = '\n'.join(lines) + '\n'
    old = None
    if os.path.exists(path):
        with open(path, encoding='utf-8') as f:
            old = f.read()
    if old != text:
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
    print('%s: %d lines' % (name, len(lines)))


# ----------------------------------------------------------------------------------------------- registers (main document)

def registers():
    lines = read('Gen6SandyBridge.md')
    rows = []          # (offset or None, engine_relative, name, ro, fw, masked, wide, section)
    section = ''
    in_register_table = False
    for line in lines:
        if line.startswith('### ') or line.startswith('## '):
            section = line.lstrip('#').strip().split(' ')[0]
            in_register_table = False
            continue
        if line.startswith('| Offset | Name |'):
            cols = [c.strip() for c in line.strip('|').split('|')]
            in_register_table = True
            has_access = len(cols) >= 3 and cols[2] == 'Access'
            continue
        if not line.startswith('|'):
            in_register_table = False
            continue
        if not in_register_table or line.startswith('|---') or line.startswith('|--'):
            continue
        cols = [c.strip() for c in line.strip('|').split('|')]
        where, name = cols[0], cols[1]
        access = cols[2] if has_access else ''
        if not has_access:
            # The statistics counters of 5.2 are 64-bit, read-only, in the GT well ("64 bits each, low dword first, read-only, FW");
            # the OA table of 15.8 lists read/write registers in the well.
            access = 'RO FW 64' if section.startswith('5.2') else 'RW FW'
        m = re.match(r'(?:(base)\+)?0x([0-9A-Fa-f]+)$', where)
        if not m:
            continue        # 0x100000 + 8*n (fences), the OA ranges: generated as functions below
        ident = re.match(r'([0-9A-Za-z_]+)', name).group(1)
        if name.startswith('RCS fault') or name.startswith('VCS fault') or name.startswith('BCS fault'):
            ident = name[:3] + '_FAULT_REG'
        flags = access.replace(',', ' ').split()
        ro = 'RO' in flags
        fw = 'FW' in flags
        rows.append((int(m.group(2), 16), m.group(1) is not None, ident, ro, fw, 'M' in flags, '64' in flags, section))
    # Registers the text names outside the section 5 tables (offset, name, read-only, forcewake, masked, section).
    extra = [
        (0x145004, 'MAD_DIMM_C0', True, False, False, '9.6'),
        (0x145008, 'MAD_DIMM_C1', True, False, False, '9.6'),
        (0x2680, 'SEMA_REG_0', False, True, False, '10.6'),
        (0x22200, 'BCS_SWCTRL', False, True, True, '13.3'),
        (0x44000, 'DEISR', True, False, False, '14.1'), (0x44004, 'DEIMR', False, False, False, '14.1'),
        (0x44008, 'DEIIR', False, False, False, '14.1'), (0x4400C, 'DEIER', False, False, False, '14.1'),
        (0x44010, 'GTISR', True, False, False, '14.1'), (0x44014, 'GTIMR', False, False, False, '14.1'),
        (0x44018, 'GTIIR', False, False, False, '14.1'), (0x4401C, 'GTIER', False, False, False, '14.1'),
        (0x44020, 'PMISR', True, False, False, '14.1'), (0x44024, 'PMIMR', False, False, False, '14.1'),
        (0x44028, 'PMIIR', False, False, False, '14.1'), (0x4402C, 'PMIER', False, False, False, '14.1'),
        (0x2360, 'OACONTROL', False, True, False, '15.8'), (0x2364, 'OASTATUS1', False, True, False, '15.8'),
        (0x2368, 'OASTATUS2', False, True, False, '15.8'), (0x23B0, 'OABUFFER', False, True, False, '15.8'),
        (0x2378, 'OAREPORTTRIG2', False, True, False, '15.8'), (0x237C, 'OAREPORTTRIG1', False, True, False, '15.8'),
        (0x2388, 'OASTARTTRIG2', False, True, False, '15.8'), (0x238C, 'OASTARTTRIG1', False, True, False, '15.8'),
        (0x2390, 'OACEC0_0', False, True, False, '15.8'),
    ]
    named = {r[2] for r in rows}
    for off, ident, ro, fw, masked, sec in extra:
        if ident not in named:
            rows.append((off, False, ident, ro, fw, masked, False, sec))
    engine = [r for r in rows if r[1]]
    absolute = [r for r in rows if not r[1]]
    if len(engine) != 31:
        fail('expected 31 per-engine registers in 5.1, found %d' % len(engine))
    if len(absolute) < 120:
        fail('expected at least 120 absolute registers, found %d' % len(absolute))
    seen = {}
    for r in absolute:
        if r[2] in seen and seen[r[2]] != r[0]:
            fail('register %s at two offsets' % r[2])
        seen[r[2]] = r[0]
    offsets = {}
    for r in absolute:
        if r[0] in offsets and offsets[r[0]] != r[2]:
            fail('offset 0x%x named %s and %s' % (r[0], offsets[r[0]], r[2]))
        offsets[r[0]] = r[2]

    out = [LICENSE, '',
           '// Register offsets of the Sandy Bridge GT: every row of docs/Hardware/Intel/Gen6SandyBridge.md section 5, plus the registers the text',
           '// names in sections 9.6 (MAD_DIMM), 10.6 (SEMA_REG), 13.3 (BCS_SWCTRL), 14.1 (the interrupt banks) and 15.8 (the OA unit). Generated by',
           '// generate_tables.py beside this file; do not edit. Offsets are bytes into BAR 0. Engine-relative offsets (section 5.1) are added to an',
           '// engine base (kRcsBase, kVcsBase, kBcsBase).',
           '//',
           '// kRegisterInfo lists every absolute register with its access column: read-only, in the GT power well ("FW": reads need forcewake,',
           '// writes the GT FIFO), masked ("M": bits 31:16 enable bits 15:0, section 6.4).',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::reg {', '',
           'inline constexpr uint32_t kRcsBase = 0x02000, kVcsBase = 0x12000, kBcsBase = 0x22000;', '',
           '// ---- per-engine block (section 5.1): add the engine base']
    for off, _, ident, ro, fw, masked, wide, sec in engine:
        out.append('inline constexpr uint32_t k%s = 0x%X;' % (pascal(ident), off))
    out.append('')
    cur = None
    for off, _, ident, ro, fw, masked, wide, sec in absolute:
        if sec != cur:
            out.append('// ---- section %s' % sec)
            cur = sec
        out.append('inline constexpr uint32_t k%s = 0x%X;' % (pascal(ident), off))
    out += ['',
            '// FENCE_REG_LO(n) / FENCE_REG_HI(n), n = 0..15 (section 5.3); SEMA_REG n = 0..31 (10.6); CEC0-0 to CEC3-1 (15.8, eight registers).',
            'inline constexpr uint32_t kFenceCount = 16;',
            'constexpr uint32_t fence_lo(uint32_t n) { return 0x100000u + 8u * n; }',
            'constexpr uint32_t fence_hi(uint32_t n) { return 0x100004u + 8u * n; }',
            'inline constexpr uint32_t kSemaRegCount = 32;',
            'constexpr uint32_t sema_reg(uint32_t n) { return 0x2680u + 4u * n; }',
            'constexpr uint32_t oa_cec(uint32_t n) { return 0x2390u + 4u * n; }   // n = 0..7', '',
            'struct RegisterInfo {', '  uint32_t offset;', '  bool read_only;', '  bool forcewake;', '  bool masked;', '  bool wide;   // 64 bits', '  const char* name;', '};',
            'inline constexpr RegisterInfo kRegisterInfo[] = {']
    for off, _, ident, ro, fw, masked, wide, sec in sorted(absolute):
        out.append('    {0x%X, %s, %s, %s, %s, "%s"},' % (off, 'true' if ro else 'false', 'true' if fw else 'false',
                                                       'true' if masked else 'false', 'true' if wide else 'false', ident))
    out.append('};')
    out += ['inline constexpr RegisterInfo kEngineRegisterInfo[] = {']
    for off, _, ident, ro, fw, masked, wide, sec in engine:
        out.append('    {0x%X, %s, %s, %s, %s, "%s"},' % (off, 'true' if ro else 'false', 'true' if fw else 'false',
                                                       'true' if masked else 'false', 'true' if wide else 'false', ident))
    out += ['};', '', '}  // namespace hardware::intel_gen6::reg']
    write('IntelGen6Registers.hpp', out)
    return len(engine) + len(absolute)


# ----------------------------------------------------------------------------------------------- field tables (Commands, State)

FIELD_ROW = re.compile(r'^\| ([+]?[0-9]+(?:-[0-9]+)?\+?) \| ([0-9:]*) \| (.*?) \| (.*?) \| (.*?) \|$')


def parse_bits(bits):
    if ':' in bits:
        hi, lo = bits.split(':')
        return int(lo), int(hi) - int(lo) + 1
    return int(bits), 1


def parse_values(text):
    values = []
    for part in re.split(r',\s*(?=-?[0-9]+=)', text):
        m = re.match(r'(-?[0-9]+)=(.*)$', part.strip())
        if m:
            values.append((int(m.group(1)), m.group(2).strip()))
    return values


def parse_blocks(lines, start_heading, stop_heading=None):
    """Blocks of '### NAME' followed by a description line and a field table, between two '## ' headings."""
    blocks = []
    active = False
    cur = None
    for line in lines:
        if line.startswith('## '):
            active = line.strip() == start_heading
            if stop_heading and line.strip() == stop_heading:
                active = False
            continue
        if not active:
            continue
        if line.startswith('### '):
            cur = {'name': line[4:].strip(), 'info': '', 'fields': [], 'group': None}
            blocks.append(cur)
            continue
        if cur is None:
            continue
        if not cur['info'] and line and not line.startswith('|'):
            cur['info'] = line.strip()
            continue
        m = FIELD_ROW.match(line)
        if not m or line.startswith('| DW |'):
            continue
        dw, bits, field, typ, values = m.groups()
        g = re.match(r'\*group: (variable count|[0-9]+ entries) of ([0-9]+) bits each, starting at dword ([0-9]+)\*', field)
        if g:
            count = 0 if g.group(1) == 'variable count' else int(g.group(1).split()[0])
            cur['group'] = (int(g.group(3)), int(g.group(2)), count)
            continue
        relative = dw.startswith('+')
        first = int(re.match(r'\+?([0-9]+)', dw).group(1))
        lo, width = parse_bits(bits)
        field = re.sub(r'^\[[^\]]*\] ', '', field)
        cur['fields'].append({'dword': first, 'relative': relative, 'shift': lo, 'bits': width, 'name': field, 'type': typ.strip(),
                              'values': parse_values(values), 'default': re.search(r'default (-?[0-9]+)', values)})
    return blocks


HEADER_FIELDS = {'Command Type', 'Command SubType', '3D Command Opcode', '3D Command Sub Opcode', 'MI Command Opcode', 'Opcode',
                 'SubOpcode', 'Sub Opcode', 'Media Command Opcode', 'Media Command Sub-Opcode', 'Media Command Pipeline',
                 'Pipeline', 'Command Opcode', 'SubOpcode A', 'SubOpcode B', 'Client'}


def emit_fields(out, block, indent='  '):
    names = {}
    for f in block['fields']:
        base = 'k' + pascal(f['name'])
        n = names.get(base, 0)
        names[base] = n + 1
        f['ident'] = base if n == 0 else '%s%d' % (base, n + 1)
    for f in block['fields']:
        if f['bits'] > 64:
            out.append('%s// %s: %d bits from dword %d (%s)' % (indent, f['name'], f['bits'], f['dword'], f['type']))
            continue
        if f['shift'] + f['bits'] > 32 and f['shift'] >= 32:
            fail('%s.%s starts above bit 31' % (block['name'], f['name']))
        kind = 'WideField' if f['shift'] + f['bits'] > 32 else 'Field'
        comment = f['type']
        if f['relative']:
            comment += ', per group entry'
        out.append('%sinline constexpr %s %s{%d, %d, %d};   // %s' % (indent, kind, f['ident'], f['dword'], f['shift'], f['bits'], comment))
        for value, label in f['values']:
            out.append('%sinline constexpr uint32_t %s_%s = %d;' % (indent, f['ident'], pascal(label), value & 0xFFFFFFFF))


def check_overlaps(block, unions=None):
    """Fields must not overlap, except alternative views of the same bits (State: "X As FLOAT32" / "X As UNORM8"), which start at the same
    bit; those are collected in `unions` when given."""
    used = {}
    starts = {}
    for f in block['fields']:
        if f['relative'] or f['bits'] > 64:
            continue
        start = (f['dword'], f['shift'])
        for b in range(f['shift'], f['shift'] + f['bits']):
            key = (f['dword'] + b // 32, b % 32)
            if key in used:
                other = used[key]
                if unions is not None and starts[other] == start:
                    unions.append('%s.%s / %s' % (block['name'], other, f['name']))
                    break
                fail('%s: %s overlaps %s' % (block['name'], f['name'], other))
            used[key] = f['name']
        starts[f['name']] = start


FIELD_TYPES = ['// A field of a command or structure: the dword it is in (relative to the start of a group entry where the table says so), its',
               '// lowest bit and its width. A WideField may run past bit 31 into the next dwords (64-bit addresses and immediates).',
               'struct Field {', '  uint8_t dword, shift, bits;',
               '  constexpr uint32_t mask() const { return (bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u)) << shift; }',
               '  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }',
               '  constexpr uint32_t take(uint32_t dword_value) const { return (dword_value & mask()) >> shift; }',
               '  // Whether `value` fits the field unchanged.',
               '  constexpr bool fits(uint64_t value) const { return bits >= 32 ? value <= 0xFFFFFFFFu : value < (uint64_t{1} << bits); }',
               '};',
               'struct WideField {', '  uint8_t dword, shift, bits;', '};']


def commands():
    lines = read('Gen6SandyBridge.Commands.md')
    index = {}
    in_index = False
    for line in lines:
        if line.startswith('## Instruction index'):
            in_index = True
            continue
        if line.startswith('## ') and in_index and 'index' not in line:
            in_index = False
        if in_index:
            m = re.match(r'^\| (\w+) \| `0x([0-9a-f]+)` \| (\w+) \| (.*?) \|$', line)
            if m:
                index[m.group(1)] = (int(m.group(2), 16), m.group(3), m.group(4))
    blocks = parse_blocks(lines, '## Instructions')
    if len(blocks) != len(index) or len(blocks) < 95:
        fail('instruction index has %d entries, sections %d' % (len(index), len(blocks)))
    out = [LICENSE, '',
           '// Every instruction of docs/Hardware/Intel/Gen6SandyBridge.Commands.md (Mesa gen60.xml): header dword with the fixed fields filled in, total',
           '// length in dwords (the default, for variable-length instructions the fixed part), the length bias, the engines that accept it, and every',
           '// field. Generated by generate_tables.py beside this file; do not edit. The opcode fields of the header are folded into kHeader and not',
           '// listed. Field values the table names are constants "<field>_<value name>".',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::cmd {', '']
    out += FIELD_TYPES + ['',
           'enum EngineMask : uint8_t { kEngineRender = 1, kEngineVideo = 2, kEngineBlitter = 4, kEngineAny = 7 };', '']
    table = []
    for b in blocks:
        name = b['name']
        m = re.match(r'(?:length ([0-9]+) dwords|variable length), length bias ([0-9]+), header dword `0x([0-9a-f]+)`(?:, engine (.*))?$', b['info'])
        if not m:
            fail('%s: cannot read %r' % (name, b['info']))
        dwords = int(m.group(1)) if m.group(1) else 0
        bias, header = int(m.group(2)), int(m.group(3), 16)
        engines = m.group(4) or 'any'
        mask = 0
        for e in re.split(r'[ ,|]+', engines):
            mask |= {'render': 1, 'video': 2, 'blitter': 4, 'any': 7, '': 0}[e]
        if name not in index or index[name][0] != header:
            fail('%s: header 0x%x does not match the index' % (name, header))
        variable = index[name][1] == 'variable'
        if dwords == 0:
            dwords = (header & 0xFF) + bias if bias else 1
        if not variable and int(index[name][1]) != dwords:
            fail('%s: length %d against index %s' % (name, dwords, index[name][1]))
        if bias and (header & 0xFF) != (dwords - bias) and name not in ('MI_NOOP',):
            # Instructions whose length field is not in bits 7:0 (MI with no length) keep their header as given.
            length_field = [f for f in b['fields'] if f['name'] == 'DWord Length']
            if length_field and length_field[0]['shift'] == 0 and length_field[0]['bits'] in (6, 8, 12, 16):
                fail('%s: header length %d, expected %d' % (name, header & 0xFF, dwords - bias))
        check_overlaps(b)
        ns = re.sub(r'[^0-9A-Za-z]', '_', name).lower()
        if ns[0].isdigit():
            ns = 'x' + ns
        out.append('// %s: %d dwords%s, engines %s' % (name, dwords, ' (variable)' if variable else '', engines))
        out.append('namespace %s {' % ns)
        out.append('  inline constexpr uint32_t kHeader = 0x%08X;' % header)
        out.append('  inline constexpr uint32_t kDwords = %d;' % dwords)
        out.append('  inline constexpr uint32_t kBias = %d;' % bias)
        out.append('  inline constexpr bool kVariable = %s;' % ('true' if variable else 'false'))
        out.append('  inline constexpr uint8_t kEngines = %d;' % mask)
        if b['group']:
            out.append('  inline constexpr uint32_t kGroupStart = %d, kGroupEntryBits = %d, kGroupCount = %d;   // count 0: variable' % b['group'])
        b['fields'] = [f for f in b['fields'] if f['name'] not in HEADER_FIELDS]
        emit_fields(out, b)
        out.append('}  // namespace %s' % ns)
        table.append((name, header, dwords, bias, variable, mask))
    out += ['', 'struct InstructionInfo {', '  const char* name;', '  uint32_t header;', '  uint8_t dwords, bias;', '  bool variable;', '  uint8_t engines;', '};',
            'inline constexpr InstructionInfo kInstructions[] = {']
    for name, header, dwords, bias, variable, mask in sorted(table, key=lambda t: t[1]):
        out.append('    {"%s", 0x%08X, %d, %d, %s, %d},' % (name, header, dwords, bias, 'true' if variable else 'false', mask))
    out += ['};', '', '}  // namespace hardware::intel_gen6::cmd']
    write('IntelGen6CommandTables.hpp', out)
    return len(table)


def state():
    lines = read('Gen6SandyBridge.State.md')
    enums = []
    in_enums = False
    for line in lines:
        if line.startswith('## Enumerations'):
            in_enums = True
            continue
        if line.startswith('## ') and in_enums:
            in_enums = False
        m = re.match(r'^\| ([^|]+?) \| (\w+) \| (.*) \|$', line) if in_enums else None
        if m and m.group(1) != 'Enum' and not m.group(1).startswith('-'):
            enums.append((m.group(1), m.group(2), parse_values(m.group(3))))
    structures = parse_blocks(lines, '## State structures')
    regs = parse_blocks(lines, '## Registers described in genxml')
    if len(enums) != 8 or len(structures) != 19 or len(regs) != 13:
        fail('State companion: %d enums, %d structures, %d registers' % (len(enums), len(structures), len(regs)))
    out = [LICENSE, '',
           '// Every enumeration, indirect state structure and genxml-described register of docs/Hardware/Intel/Gen6SandyBridge.State.md. Generated',
           '// by generate_tables.py beside this file; do not edit.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"', '',
           'namespace hardware::intel_gen6::state {', '',
           'using cmd::Field;', 'using cmd::WideField;', '']
    for name, prefix, values in enums:
        out.append('// %s' % name)
        out.append('namespace %s {' % re.sub(r'[^0-9A-Za-z]', '_', name).lower().replace('3d_', 'x3d_'))
        for value, label in values:
            out.append('  inline constexpr uint32_t k%s = %d;' % (pascal(label), value))
        out.append('}')
    out.append('')
    unions = []
    for b in structures:
        m = re.match(r'([0-9]+) dwords$', b['info'])
        size = int(m.group(1)) if m else 0
        if not m and b['info'] != 'variable length':
            fail('%s: %r' % (b['name'], b['info']))
        check_overlaps(b, unions)
        ns = re.sub(r'[^0-9A-Za-z]', '_', b['name']).lower()
        if ns[0].isdigit():
            ns = 'x' + ns
        out.append('// %s: %s' % (b['name'], b['info']))
        out.append('namespace %s {' % ns)
        out.append('  inline constexpr uint32_t kDwords = %d;   // 0: variable' % size)
        if b['group']:
            out.append('  inline constexpr uint32_t kGroupStart = %d, kGroupEntryBits = %d, kGroupCount = %d;' % b['group'])
        emit_fields(out, b)
        out.append('}  // namespace %s' % ns)
    out.append('')
    out.append('// ---- registers the description files model bit by bit')
    for b in regs:
        m = re.match(r'MMIO offset `0x([0-9a-f]+)`, ([0-9]+) dword\(s\)$', b['info'])
        if not m:
            fail('%s: %r' % (b['name'], b['info']))
        check_overlaps(b)
        ns = 'reg_' + re.sub(r'[^0-9A-Za-z]', '_', b['name']).lower()
        out.append('namespace %s {' % ns)
        out.append('  inline constexpr uint32_t kOffset = 0x%X;' % int(m.group(1), 16))
        emit_fields(out, b)
        out.append('}  // namespace %s' % ns)
    out += ['', '// Alternative views of the same bits (the structure stores one of them):']
    out += ['//   ' + u for u in unions]
    out += ['', '}  // namespace hardware::intel_gen6::state']
    write('IntelGen6StateTables.hpp', out)
    return len(enums), len(structures), len(regs)


FORMAT_COLUMNS = ['Sample', 'Filter', 'Shadow compare', 'Render target', 'Alpha blend', '4x MSAA', 'Vertex input', 'Stream output']


def formats():
    lines = read('Gen6SandyBridge.Formats.md')
    rows = []
    for line in lines:
        m = re.match(r'^\| 0x([0-9A-F]{3}) \(([0-9]+)\) \| (\w+) \| ([0-9]+) \| ([0-9]+)x([0-9]+) \| (.*) \|$', line)
        if not m:
            continue
        value = int(m.group(1), 16)
        if value != int(m.group(2)):
            fail('format %s: 0x%x and %s disagree' % (m.group(3), value, m.group(2)))
        caps = [c.strip() for c in m.group(7).split('|')]
        if len(caps) != len(FORMAT_COLUMNS) or any(c not in ('yes', '-') for c in caps):
            fail('format %s: capability columns %r' % (m.group(3), caps))
        rows.append((value, m.group(3), int(m.group(4)), int(m.group(5)), int(m.group(6)), [c == 'yes' for c in caps]))
    if len(rows) < 150:
        fail('only %d formats' % len(rows))
    values = [r[0] for r in rows]
    if values != sorted(values) or len(set(values)) != len(values):
        fail('formats not in strictly increasing order')
    out = [LICENSE, '',
           '// Every surface format of docs/Hardware/Intel/Gen6SandyBridge.Formats.md: the value of the Surface Format / Source Element Format field,',
           '// the bits per block, the block size and what Sandy Bridge can do with it. Generated by generate_tables.py beside this file; do not edit.',
           '// The table is sorted by value (format_info() searches it).',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::format {', '',
           'enum Capability : uint16_t {',
           '  kSample = 1u << 0, kFilter = 1u << 1, kShadowCompare = 1u << 2, kRenderTarget = 1u << 3, kAlphaBlend = 1u << 4,',
           '  kMsaa4x = 1u << 5, kVertexInput = 1u << 6, kStreamOutput = 1u << 7,', '};', '',
           'struct FormatInfo {', '  uint16_t value;', '  uint16_t bits_per_block;', '  uint8_t block_width, block_height;', '  uint16_t caps;',
           '  const char* name;', '};', '']
    for value, name, bits, bw, bh, caps in rows:
        out.append('inline constexpr uint16_t k%s = 0x%03X;' % (pascal(name), value))
    out += ['', 'inline constexpr FormatInfo kFormats[] = {']
    for value, name, bits, bw, bh, caps in rows:
        mask = ' | '.join(['k' + c for c, on in zip(['Sample', 'Filter', 'ShadowCompare', 'RenderTarget', 'AlphaBlend', 'Msaa4x',
                                                     'VertexInput', 'StreamOutput'], caps) if on]) or '0'
        out.append('    {0x%03X, %d, %d, %d, static_cast<uint16_t>(%s), "%s"},' % (value, bits, bw, bh, mask, name))
    out += ['};', '', '}  // namespace hardware::intel_gen6::format']
    write('IntelGen6FormatTables.hpp', out)
    return len(rows)


# ----------------------------------------------------------------------------------------------- golden render state (GoldenState companion)

def golden():
    lines = read('Gen6SandyBridge.GoldenState.md')
    total = relocs = None
    batch = []        # (offset, name, [(dword, relocated)])
    data = []         # (offset, [dwords])
    part = None
    for line in lines:
        m = re.match(r'Batch length: (\d+) dwords \((\d+) bytes\)\. Relocated dwords \(byte offsets\): (.*)\.$', line)
        if m:
            total = int(m.group(1))
            if int(m.group(2)) != 4 * total:
                fail('golden state: length in dwords and bytes disagree')
            relocs = [int(x.strip(), 16) for x in m.group(3).split(',')]
            continue
        if line.startswith('## Batch'):
            part = 'batch'
            continue
        if line.startswith('## Indirect state data'):
            part = 'data'
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')] if line.startswith('| 0x') else None
        if not cells:
            continue
        if part == 'batch' and len(cells) == 3:
            words = []
            for token in cells[2].split():
                relocated = token.endswith('**R**')
                token = token.replace('**R**', '')
                if not re.fullmatch(r'[0-9a-f]{8}', token):
                    fail('golden state: bad dword %r' % token)
                words.append((int(token, 16), relocated))
            batch.append((int(cells[0], 16), cells[1], words))
        elif part == 'data' and len(cells) == 2 and re.fullmatch(r'(?:[0-9a-f]{8} ?)+', cells[1]):
            data.append((int(cells[0], 16), [int(t, 16) for t in cells[1].split()]))
    if total is None or not batch or not data:
        fail('golden state: missing length line, batch or data table')
    image = [0] * total
    filled = [False] * total
    found_relocs = []
    at = 0
    for offset, name, words in batch:
        if offset != at:
            fail('golden state: %s at 0x%x, expected 0x%x' % (name, offset, at))
        for i, (word, relocated) in enumerate(words):
            image[at // 4 + i] = word
            filled[at // 4 + i] = True
            if relocated:
                found_relocs.append(at + 4 * i)
        at += 4 * len(words)
    if batch[-1][1] != 'MI_BATCH_BUFFER_END' or batch[-1][2] != [(0x05000000, False)]:
        fail('golden state: the batch does not end with MI_BATCH_BUFFER_END')
    batch_end = at
    if found_relocs != relocs:
        fail('golden state: the R marks %r do not match the relocation list %r' % (found_relocs, relocs))
    for offset, words in data:
        if offset % 4 or offset // 4 + len(words) > total:
            fail('golden state: data row 0x%x outside the buffer' % offset)
        for i, word in enumerate(words):
            index = offset // 4 + i
            if filled[index] and image[index] != word:
                fail('golden state: data row 0x%x disagrees with the batch at dword %d' % (offset, index))
            image[index] = word
            filled[index] = True
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/Intel/Gen6SandyBridge.GoldenState.md: do not edit.',
           '// The golden render state buffer: a batch that loads every 3D state of a fresh context (ending at kGoldenBatchBytes with',
           '// MI_BATCH_BUFFER_END), followed by the indirect state it points to. kGoldenRelocations are the byte offsets of the dwords to',
           '// which the buffer\'s GTT address is added.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::golden {', '',
           'inline constexpr uint32_t kGoldenDwords = %d;' % total,
           'inline constexpr uint32_t kGoldenBatchBytes = 0x%x;' % batch_end,
           'inline constexpr uint32_t kGoldenCommands = %d;' % len(batch),
           'inline constexpr uint32_t kGoldenRelocations[] = {%s};' % ', '.join('0x%04x' % r for r in relocs), '',
           'struct GoldenCommand {', '  uint16_t offset;', '  uint16_t dwords;', '  const char* name;', '};',
           'inline constexpr GoldenCommand kGoldenCommandList[kGoldenCommands] = {']
    for offset, name, words in batch:
        out.append('    {0x%04x, %d, "%s"},' % (offset, len(words), name))
    out += ['};', '', 'inline constexpr uint32_t kGoldenState[kGoldenDwords] = {']
    for i in range(0, total, 8):
        out.append('    ' + ' '.join('0x%08x,' % w for w in image[i:i + 8]))
    out += ['};', '', '}  // namespace hardware::intel_gen6::golden']
    write('IntelGen6GoldenState.hpp', out)
    return len(batch)


# ----------------------------------------------------------------------------------------------- context images (ContextImage companion)

def context_image():
    lines = read('Gen6SandyBridge.ContextImage.md')
    tables = {}       # (section, header) -> rows of cells
    section = ''
    header = None
    for line in lines:
        if line.startswith('## '):
            section = line[3:].split('.')[0].strip()
            header = None
            continue
        if not line.startswith('|'):
            header = None
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if header is None:
            header = tuple(cells)
            tables.setdefault((section, header), [])
            continue
        if all(re.fullmatch(r'-+', c) for c in cells):
            continue
        tables[(section, header)].append(cells)

    def span(text):
        m = re.fullmatch(r'(0x[0-9A-Fa-f]+)(?: to (0x[0-9A-Fa-f]+))?', text)
        if not m:
            fail('context image: bad dword range %r' % text)
        first = int(m.group(1), 16)
        last = int(m.group(2), 16) if m.group(2) else first
        if last < first:
            fail('context image: range %r runs backwards' % text)
        return first, last - first + 1

    def flags_of(inhibit, on, off, init):
        f = []
        if inhibit == 'R': f.append('kRestoredWhenInhibited')
        if on in ('S/R', 'R'): f.append('kRestoredPpgtt')
        if on == 'S/R': f.append('kSavedPpgtt')
        if off in ('S/R', 'R'): f.append('kRestoredNoPpgtt')
        if off == 'S/R': f.append('kSavedNoPpgtt')
        if init == 'yes': f.append('kSoftwareInit')
        return f

    def ident(name):
        name = re.sub(r'\(.*?\)', '', name)
        return pascal(name)

    entries = {'register': [], 'pipelined': [], 'video': [], 'status': []}
    for (sec, head), rows in tables.items():
        if sec == '2' and head[:2] == ('Dword', 'Content'):
            for c in rows:
                first, count = span(c[0])
                entries['register'].append((first, count, c[1], flags_of(c[2], c[3], c[4], c[5] if len(c) > 5 else '')))
        elif sec == '2' and head == ('Dwords', 'Content'):
            for c in rows:
                first, count = span(c[0])
                entries['register'].append((first, count, c[1], ['kSavedPpgtt', 'kRestoredPpgtt', 'kSavedNoPpgtt', 'kRestoredNoPpgtt']))
        elif sec == '3' and head == ('Dwords', 'Content'):
            for c in rows:
                first, count = span(c[0])
                entries['pipelined'].append((first, count, c[1], []))
        elif sec == '4' and head[:2] == ('Dword', 'Content'):
            for c in rows:
                first, count = span(c[0])
                entries['video'].append((first, count, c[1], flags_of(c[2], c[3], 'X', c[4])))
        elif sec == '5' and head == ('Dword', 'Content'):
            for c in rows:
                first, count = span(c[0])
                entries['status'].append((first, count, c[1], []))
    # The two register-context tables share the probe-valid row (0x10 to 0x2F): keep the first (with its flags).
    seen = set()
    reg = []
    for e in sorted(entries['register'], key=lambda e: (e[0], -len(e[3]))):
        if e[0] in seen:
            continue
        seen.add(e[0])
        reg.append(e)
    entries['register'] = reg

    def check_tiles(name, rows, end, gaps_ok):
        at = 0
        for first, count, text, _ in sorted(rows):
            if first < at:
                fail('context image: %s row %r overlaps the one before' % (name, text))
            if first > at and not gaps_ok:
                fail('context image: %s has a hole at 0x%x' % (name, at))
            at = first + count
        if end is not None and at != end:
            fail('context image: %s ends at 0x%x, expected 0x%x' % (name, at, end))

    check_tiles('register context', entries['register'], 0x3A0, False)
    check_tiles('pipelined state', entries['pipelined'], 0x200, False)
    check_tiles('video context', entries['video'], None, True)
    check_tiles('status page', entries['status'], 0x400, True)
    if len(entries['register']) != 82 or len(entries['pipelined']) != 21:
        fail('context image: %d register rows, %d pipelined rows' % (len(entries['register']), len(entries['pipelined'])))

    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/Intel/Gen6SandyBridge.ContextImage.md: do not edit.',
           '// The render context image (register/state context and pipelined 3D state), the video engine\'s register context and the',
           '// per-process status page, as dword ranges. Reserved ranges are kept (named "reserved") so that the tables tile their area.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::context_image {', '',
           'enum Flag : uint8_t {',
           '  kRestoredWhenInhibited = 1u << 0,   // "Inhibit" R: loaded even by a switch with restore inhibit',
           '  kSavedPpgtt = 1u << 1, kRestoredPpgtt = 1u << 2,       // with the per-process GTT',
           '  kSavedNoPpgtt = 1u << 3, kRestoredNoPpgtt = 1u << 4,   // without it',
           '  kSoftwareInit = 1u << 5,            // "Init": software sets it before the image is first used',
           '};', '',
           'struct Range {', '  uint16_t first;', '  uint16_t count;', '  uint8_t flags;', '  const char* name;', '};', '']
    for key, cname, idname in (('register', 'kRegisterContext', 'Reg'), ('pipelined', 'kPipelinedState', 'Pipe'),
                               ('video', 'kVideoContext', 'Video'), ('status', 'kStatusPage', 'Status')):
        rows = sorted(entries[key])
        names = set()
        out.append('// %d ranges' % len(rows))
        for first, count, text, flags in rows:
            if text.startswith('reserved'):
                continue
            n = 'k%s%s' % (idname, ident(text))
            if n in names:
                n = '%sAt%03X' % (n, first)   # the same content in two places (the two film-mode blocks)
            if n in names:
                fail('context image: duplicate name %s' % n)
            names.add(n)
            out.append('inline constexpr uint16_t %s = 0x%03x;   // %d dword%s' % (n, first, count, '' if count == 1 else 's'))
        out.append('inline constexpr Range %s[] = {' % cname)
        for first, count, text, flags in rows:
            out.append('    {0x%03x, %d, %s, "%s"},' % (first, count, 'static_cast<uint8_t>(%s)' % ' | '.join(flags) if flags else '0',
                                                     text.replace('"', "'")))
        out += ['};', '']
    out.append('}  // namespace hardware::intel_gen6::context_image')
    write('IntelGen6ContextImageTables.hpp', out)
    return len(entries['register']) + len(entries['pipelined'])


# ----------------------------------------------------------------------------------------------- blitter commands (Blitter companion)

def blitter():
    lines = read('Gen6SandyBridge.Blitter.md')
    commands = []
    patterns = []
    section = None
    for line in lines:
        if line.startswith('## '):
            section = line
        if not line.startswith('| '):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if section and section.startswith('## 2.') and len(cells) == 5 and re.fullmatch(r'0x[0-9A-F]{2}', cells[1]):
            name = cells[0]
            setup = name.endswith('(S)')
            name = name.replace('(S)', '').strip()
            opcode = int(cells[1], 16)
            m = re.fullmatch(r'`?(0x[0-9A-F]{8})`?( \+ n)?', cells[2])
            if not m:
                fail('blitter: bad header %r for %s' % (cells[2], name))
            header = int(m.group(1), 16)
            variable = m.group(2) is not None
            m = re.fullmatch(r'(\d+)( \+ n)?', cells[3])
            if not m or (m.group(2) is not None) != variable:
                fail('blitter: bad dword count %r for %s' % (cells[3], name))
            dwords = int(m.group(1))
            layout = cells[4]
            if layout.startswith('as XY_SRC_COPY_BLT'):
                base = [c for c in commands if c['name'] == 'XY_SRC_COPY_BLT']
                if not base:
                    fail('blitter: %s refers to XY_SRC_COPY_BLT before it' % name)
                fields = list(base[0]['fields']) + [int(x) for x in re.findall(r'BR(\d\d)', layout.split('then', 1)[1])]
            else:
                fixed = layout.split('then', 1)[0]
                fields = [int(x) for x in re.findall(r'BR(\d\d)', fixed)]
            payload = 'None'
            if variable:
                tail = layout.split('then', 1)[1] if 'then' in layout else ''
                if 'glyph' in tail:
                    payload = 'Glyphs'
                elif 'source bits' in tail:
                    payload = 'MonoSource'
                elif 'colour pattern' in tail:
                    payload = 'ColourPattern'
                else:
                    fail('blitter: %s has a variable length but no payload' % name)
            # Checks: command type 2, the opcode in bits 28:22, the length field (bits 7:0, 4:0 for the non-XY commands) = dwords - 2,
            # one dword per named field after the header.
            xy = name.startswith('XY_')
            length_mask = 0xFF if xy else 0x1F
            if header >> 29 != 2 or (header >> 22) & 0x7F != opcode:
                fail('blitter: %s header 0x%08x does not carry type 2 and opcode 0x%02x' % (name, header, opcode))
            if header & length_mask != dwords - 2:
                fail('blitter: %s length field %d, %d dwords' % (name, header & length_mask, dwords))
            if header & ~(0xFFC00000 | length_mask):
                fail('blitter: %s header 0x%08x has option bits set' % (name, header))
            if len(fields) != dwords - 1:
                fail('blitter: %s names %d fields for %d dwords' % (name, len(fields), dwords))
            if any(c['opcode'] == opcode for c in commands):
                fail('blitter: opcode 0x%02x twice' % opcode)
            commands.append({'name': name, 'opcode': opcode, 'header': header, 'dwords': dwords, 'variable': variable,
                             'fields': fields, 'payload': payload, 'setup': setup, 'xy': xy})
        elif section and section.startswith('## 3.') and len(cells) == 3 and re.fullmatch(r'\d+', cells[0]) and \
                re.fullmatch(r'(?:[0-9A-F]{2} ){7}[0-9A-F]{2}', cells[2]):
            patterns.append((int(cells[0]), cells[1], [int(b, 16) for b in cells[2].split()]))
    if len(commands) != 26:
        fail('blitter: %d commands, expected 26' % len(commands))
    if len(patterns) != 10:
        fail('blitter: %d fixed patterns, expected 10' % len(patterns))
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/Intel/Gen6SandyBridge.Blitter.md: do not edit.',
           '// Every 2D command of the blitter ring (section 2): opcode, header dword (length filled in, option bits clear), dword count',
           '// without inline data, and the BRnn register each dword after the header loads, in order; and the fixed mono patterns of 3.4.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::blt {', '',
           'enum class BltCommand : uint8_t {']
    for c in commands:
        out.append('  %s,' % pascal(c['name']))
    out += ['};', 'inline constexpr uint32_t kBltCommandCount = %d;' % len(commands), '',
            '// What follows the fixed dwords of a variable-length command.',
            'enum class BltPayload : uint8_t { None, Glyphs, MonoSource, ColourPattern };', '',
            'struct BltCommandInfo {', '  const char* name;', '  uint8_t opcode;', '  uint32_t header;',
            '  uint8_t dwords;            // without the inline data', '  bool variable;', '  BltPayload payload;',
            '  bool uses_setup;           // takes ROP, depth, pitch, destination and colours from the setup state (3.2)',
            '  bool xy;', '  uint8_t field_count;', '  uint8_t fields[11];        // BRnn of dwords 1 to field_count', '};', '',
            'inline constexpr BltCommandInfo kBltCommands[kBltCommandCount] = {']
    for c in commands:
        fields = ', '.join(str(f) for f in c['fields'])
        out.append('    {"%s", 0x%02x, 0x%08x, %d, %s, BltPayload::%s, %s, %s, %d, {%s}},' % (
            c['name'], c['opcode'], c['header'], c['dwords'], 'true' if c['variable'] else 'false', c['payload'],
            'true' if c['setup'] else 'false', 'true' if c['xy'] else 'false', len(c['fields']), fields))
    out += ['};', '', '// XY_MONO_PAT_FIXED_BLT patterns (dword 0 bits 18:15): rows 0 to 7, bit 7 = column 0. Values not listed are reserved.',
            'struct BltFixedPattern {', '  uint8_t value;', '  const char* name;', '  uint8_t rows[8];', '};',
            'inline constexpr BltFixedPattern kBltFixedPatterns[] = {']
    for value, name, rows in patterns:
        out.append('    {%d, "%s", {%s}},' % (value, name, ', '.join('0x%02x' % r for r in rows)))
    out += ['};', '', '}  // namespace hardware::intel_gen6::blt']
    write('IntelGen6BlitterTables.hpp', out)
    return len(commands)


# ----------------------------------------------------------------------------------------------- codec status registers (Video 5.5)

def video_status():
    lines = read('Gen6SandyBridge.Video.md')
    rows = []
    section = None
    for line in lines:
        if line.startswith('### '):
            section = line
        if not (section and section.startswith('### 5.5')) or not line.startswith('| '):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 3 or not re.fullmatch(r'0x[0-9A-F]{5}', cells[0]):
            continue
        rows.append((int(cells[0], 16), cells[1]))
    # Checks: eleven registers, consecutive dwords from 0x12400, names of the MFC_ family.
    if len(rows) != 11:
        fail('video status: %d registers, expected 11' % len(rows))
    for i, (offset, name) in enumerate(rows):
        if offset != 0x12400 + 4 * i:
            fail('video status: %s at 0x%x, expected 0x%x' % (name, offset, 0x12400 + 4 * i))
        if not re.fullmatch(r'MFC_[A-Z0-9_]+', name):
            fail('video status: bad name %r' % name)
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/Intel/Gen6SandyBridge.Video.md section 5.5: do not edit.',
           '// The status registers of the codec, in the order of the encoder\'s status block (dword n = register n).',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_gen6::video_status {', '']
    for offset, name in rows:
        out.append('inline constexpr uint32_t k%s = 0x%05X;' % (pascal(name), offset))
    out += ['', 'struct VideoStatusRegister {', '  uint32_t offset;', '  const char* name;', '};',
            'inline constexpr uint32_t kVideoStatusRegisterCount = %d;' % len(rows),
            'inline constexpr VideoStatusRegister kVideoStatusRegisters[kVideoStatusRegisterCount] = {']
    for offset, name in rows:
        out.append('    {0x%05X, "%s"},' % (offset, name))
    out += ['};', '', '}  // namespace hardware::intel_gen6::video_status']
    write('IntelGen6VideoStatusTables.hpp', out)
    return len(rows)


def main():
    n_status = video_status()
    n_regs = registers()
    n_cmds = commands()
    n_enums, n_structs, n_state_regs = state()
    n_formats = formats()
    n_golden = golden()
    n_image = context_image()
    n_blt = blitter()
    print('registers %d, instructions %d, enums %d, structures %d, genxml registers %d, formats %d, golden commands %d, context image ranges %d, blitter commands %d' %
          (n_regs, n_cmds, n_enums, n_structs, n_state_regs, n_formats, n_golden, n_image, n_blt))


if __name__ == '__main__':
    main()
