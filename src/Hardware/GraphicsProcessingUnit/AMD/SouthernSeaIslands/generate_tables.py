#!/usr/bin/env python3
# Writes the generated headers of the Southern Islands / Sea Islands unit from its hardware document and companions, so that the two cannot
# drift: change the document and run this again; never edit the generated files. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/generate_tables.py
#
#   AmdSiRegisters.hpp  every register, constant and field of docs/Hardware/AMD/SouthernSeaIslands.Registers.md
#                       (namespaces reg::gfx6 for sid.h + si_reg.h, reg::gfx7 for cikd.h + cik_reg.h)
#   AmdSiTables.hpp     the PCI IDs of section 1.1 of docs/Hardware/AMD/SouthernSeaIslands.md, the product names of
#                       SouthernSeaIslands.ProductNames.md, the golden-register, clock-gating, MC I/O and RLC save/restore tables of
#                       SouthernSeaIslands.GoldenRegisters.md
#   AmdSiTileModes.hpp  the tile-mode and macro-tile tables of SouthernSeaIslands.TileModes.md (amdgpu tables per chip, radeon GFX7 tables
#                       per pipe count), encoded with the field positions of section 9.8 of the main document
#   AmdSiContextState.hpp the clear-state extents and values of SouthernSeaIslands.ClearState.md and the radeon default-state packets of
#                       SouthernSeaIslands.DefaultState.md, per generation
#   AmdSiSdmaPackets.hpp  the SDMA packet fields of SouthernSeaIslands.SdmaPackets.md (SDMA 2.4 layout) with the SDMA 2.0 differences the
#                       companion lists at its top applied, since GFX7 has SDMA 2.0 engines
#   AmdSiBacoTables.hpp the BACO sequences of SouthernSeaIslands.Baco.md (Bonaire, Hawaii)
#   AmdSiMqdLayout.hpp  the GFX7 memory queue descriptor of SouthernSeaIslands.Structures.md section 1 (word, field, mirrored register)
#   AmdSiStateRegisters.hpp the graphics state registers and fields of SouthernSeaIslands.StateRegisters.md sections 1-6 per generation,
#                       and its enumerations (namespace state::gfx6 / state::gfx7 / state::enums)
#   AmdSiSmcLayouts.hpp the SMC message identifiers and flags of SouthernSeaIslands.Smc.md section 1 and the byte offsets, element counts and
#                       sizes of every table structure of its sections 2 (smc::si), 3 (smc::ci) and 4 (smc::kv)
#   AmdSiCiPowerTune.hpp the GFX7 discrete PowerTune defaults of SouthernSeaIslands.PowerTune.md section 5 (ci_pt_defaults)
#   AmdSiSiPowerTune.hpp the GFX6 CAC register lists, PowerTune data and DTE data of SouthernSeaIslands.PowerTune.md sections 2 to 4
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'AMD')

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


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read()


def fail(message):
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    parts = re.split(r'[^0-9A-Za-z]+', name)
    out = ''
    for p in parts:
        if not p:
            continue
        out += p[0].upper() + p[1:].lower() if not p.isdigit() else p
    return out


INT = r'(0[xX][0-9A-Fa-f]+|\d+)[uU]?[lL]*'


def value_of(text):
    """A plain number or (a << b); None for macros and expressions the table does not reduce."""
    t = text.strip()
    m = re.fullmatch(INT, t)
    if m:
        return int(m.group(1), 0)
    m = re.fullmatch(r'\(\s*' + INT + r'\s*<<\s*(\d+)\s*\)', t) or re.fullmatch(INT + r'\s*<<\s*(\d+)', t)
    if m:
        return int(m.group(1), 0) << int(m.group(2))
    m = re.fullmatch(r'\(\s*' + INT + r'\s*\)', t)
    if m:
        return int(m.group(1), 0)
    return None


# --- Registers ---------------------------------------------------------------------------------------------------------------------------

def registers():
    text = read('SouthernSeaIslands.Registers.md')
    namespaces = {'gfx6': [], 'gfx7': []}
    current = None
    skipped = 0
    for line in text.splitlines():
        if line.startswith('## '):
            n = int(line[3:].split('.')[0])
            current = 'gfx6' if n in (1, 2) else 'gfx7'
            continue
        if current is None or not line.startswith('| ') or line.startswith('| Value') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in re.split(r'(?<!\\)\|', line)[1:-1]]
        if len(cells) != 3:
            fail('bad row: ' + line)
        name = cells[1].strip('`')
        if '(' in name:
            skipped += 1   # a function-like macro: an encoding, implemented in code where it is used
            continue
        value = value_of(cells[0])
        if value is None:
            skipped += 1
            continue
        fields = []
        for f in [x.strip() for x in cells[2].split(';') if x.strip()]:
            m = re.fullmatch(r'(\w+) \[(\d+):(\d+)\]', f)
            if m:
                fields.append(('field', m.group(1), int(m.group(3)), int(m.group(2)) - int(m.group(3)) + 1))
                continue
            m = re.fullmatch(r'(\w+) \[(\d+)\]', f)
            if m:
                fields.append(('field', m.group(1), int(m.group(2)), 1))
                continue
            m = re.fullmatch(r'(\w+) \[(\d+)\+\]', f)
            if m:
                fields.append(('shift', m.group(1), int(m.group(2)), 0))
                continue
            m = re.fullmatch(r'(\w+) = (.+)', f)
            if m:
                v = value_of(m.group(2))
                if v is not None:
                    fields.append(('value', m.group(1), v, 0))
                continue
            # anything else is a macro form the table keeps for reference only
        namespaces[current].append((name, value, fields))
    return namespaces, skipped


def emit_registers(namespaces, skipped):
    out = [LICENSE, '',
           '// Every register, constant and field of docs/Hardware/AMD/SouthernSeaIslands.Registers.md (the radeon headers sid.h, si_reg.h for GFX6',
           '// and cikd.h, cik_reg.h for GFX7). Generated by generate_tables.py beside this file; do not edit.',
           '//',
           '// Each row becomes `kName` (a byte offset into the register BAR, an index into the indirect space the document names, or a plain',
           '// constant). A field `NAME [hi:lo]` becomes `kName_Field` (a driver::RegisterField), `NAME [n+]` a shift `kName_FieldShift`, and',
           '// `NAME = value` a constant `kName_Value`. A name the table gives twice keeps its first value (later rows are redefinitions of the',
           '// same macro in another group). Function-like macros (%d rows) are encodings and are implemented where they are used.' % skipped,
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_si::reg {', '', 'using Field = driver::RegisterField;', '']
    for ns in ('gfx6', 'gfx7'):
        out.append('namespace %s {' % ns)
        seen = {}
        for name, value, fields in namespaces[ns]:
            ident = 'k' + pascal(name)
            if ident in seen:
                continue
            seen[ident] = value
            ctype = 'uint64_t' if value > 0xFFFFFFFF else 'uint32_t'
            out.append('inline constexpr %s %s = 0x%X;   // %s' % (ctype, ident, value, name))
            for kind, fname, a, b in fields:
                fid = ident + '_' + pascal(fname)
                if fid in seen:
                    continue
                if kind == 'field':
                    if b == 32:
                        continue
                    seen[fid] = 0
                    out.append('inline constexpr Field %s{%d, %d};' % (fid, a, b))
                elif kind == 'shift':
                    fid += 'Shift'
                    if fid in seen:
                        continue
                    seen[fid] = 0
                    out.append('inline constexpr uint32_t %s = %d;' % (fid, a))
                else:
                    seen[fid] = 0
                    ctype = 'uint64_t' if a > 0xFFFFFFFF else 'uint32_t'
                    out.append('inline constexpr %s %s = 0x%X;' % (ctype, fid, a))
        out.append('}  // namespace %s' % ns)
        out.append('')
    out += ['}  // namespace hardware::amd_si::reg', '']
    return '\n'.join(out)


# --- PCI IDs -----------------------------------------------------------------------------------------------------------------------------

CHIPS = [('Tahiti', 'Tahiti'), ('Pitcairn', 'Pitcairn'), ('Cape Verde', 'CapeVerde'), ('Oland', 'Oland'), ('Hainan', 'Hainan'),
         ('Bonaire', 'Bonaire'), ('Hawaii', 'Hawaii'), ('Kaveri', 'Kaveri'), ('Kabini', 'Kabini'), ('Mullins', 'Mullins')]


def pci_ids():
    text = read('SouthernSeaIslands.md')
    section = text.split('### 1.1 PCI device IDs', 1)[1].split('### 1.2', 1)[0]
    rows = []
    for line in section.splitlines():
        m = re.match(r'\| ([A-Za-z ]+) \| (.+) \|$', line)
        if not m or m.group(1) == 'Chip':
            continue
        chip = dict(CHIPS)[m.group(1)]
        body = m.group(2)
        # "radeon only: 684C", "amdgpu only: 664D", "9850 to 985F (all M)", "(all M)"
        all_mobile = '(all M)' in body
        body = body.replace('(all M)', '')
        driver = 'Both'
        for part in body.split(';'):
            part = part.strip()
            driver = 'Both'
            if part.startswith('radeon only:'):
                driver, part = 'RadeonOnly', part[len('radeon only:'):]
            elif part.startswith('amdgpu only:'):
                driver, part = 'AmdgpuOnly', part[len('amdgpu only:'):]
            m2 = re.fullmatch(r'\s*([0-9A-F]{4}) to ([0-9A-F]{4})\s*', part)
            if m2:
                for d in range(int(m2.group(1), 16), int(m2.group(2), 16) + 1):
                    rows.append((d, chip, all_mobile, driver))
                continue
            for token in part.split():
                m3 = re.fullmatch(r'([0-9A-F]{4})(\(M\))?', token)
                if not m3:
                    fail('bad PCI ID token %r' % token)
                rows.append((int(m3.group(1), 16), chip, all_mobile or bool(m3.group(2)), driver))
    ids = [r[0] for r in rows]
    if len(ids) != len(set(ids)):
        fail('a PCI ID is listed twice')
    return sorted(rows)


def product_names():
    text = read('SouthernSeaIslands.ProductNames.md')
    rows = []
    for line in text.splitlines():
        m = re.match(r'\| ([0-9A-F]{4}) \| ([0-9A-F]{2}) \| (.+) \|$', line)
        if m:
            rows.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()))
    return sorted(rows)


# --- Golden registers --------------------------------------------------------------------------------------------------------------------

def golden():
    text = read('SouthernSeaIslands.GoldenRegisters.md')
    tables = {}   # name -> ('golden', [(off, mask, value)]) | ('io', [(index, data)]) | ('rlc', [word])
    order = []
    current = None
    for line in text.splitlines():
        m = re.match(r'### `(\w+)`', line)
        if m:
            current = m.group(1)
            if current in tables:
                fail('table %s twice' % current)
            kind = 'io' if current.endswith('_io_mc_regs') else 'rlc' if current.endswith('_save_restore_register_list') else 'golden'
            tables[current] = (kind, [])
            order.append(current)
            continue
        if current is None or not line.startswith('| 0') and not re.match(r'\| \d', line):
            continue
        cells = [c.strip() for c in line.split('|')[1:-1]]
        kind, entries = tables[current]
        if kind == 'golden':
            entries.append((int(cells[0], 16), int(cells[1], 16), int(cells[2], 16)))
        elif kind == 'io':
            entries.append((int(cells[0], 16), int(cells[1], 16)))
        else:
            if int(cells[0]) != len(entries):
                fail('%s: index %s out of order' % (current, cells[0]))
            entries.append(int(cells[1], 16))
    return tables, order


def emit_tables(ids, names, tables, order):
    out = [LICENSE, '',
           '// Tables of the Southern Islands / Sea Islands unit, generated by generate_tables.py beside this file from',
           '// docs/Hardware/AMD/SouthernSeaIslands.md section 1.1 (PCI IDs), SouthernSeaIslands.ProductNames.md (libdrm names) and',
           '// SouthernSeaIslands.GoldenRegisters.md (golden registers, clock-gating init, MC I/O pairs, RLC save/restore lists). Do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si {', '',
           '// The chips of the document (section 1), in its order.',
           'enum class Chip : uint8_t { %s, Count };' % ', '.join(c[1] for c in CHIPS),
           'inline constexpr uint32_t kChipCount = %d;' % len(CHIPS), '',
           '// Which Linux driver lists the ID (section 1.1): most IDs are in both; a few only in radeon or only in amdgpu.',
           'enum class IdSource : uint8_t { Both, RadeonOnly, AmdgpuOnly };', '',
           'struct PciId {', '  uint16_t device;', '  Chip chip;', '  bool mobile;   // flagged as a mobility part ("M")', '  IdSource source;', '};', '',
           '// Every device ID of section 1.1 (vendor 0x1002), sorted by ID.', 'inline constexpr PciId kPciIds[] = {']
    for d, chip, mobile, driver in ids:
        out.append('    {0x%04X, Chip::%s, %s, IdSource::%s},' % (d, chip, 'true' if mobile else 'false', driver))
    out += ['};', 'inline constexpr uint32_t kPciIdCount = %d;' % len(ids), 'static_assert(sizeof(kPciIds) / sizeof(kPciIds[0]) == kPciIdCount);', '',
            'struct ProductName {', '  uint16_t device;', '  uint8_t revision;', '  const char* name;', '};', '',
            '// libdrm amdgpu.ids, sorted by device then revision (SouthernSeaIslands.ProductNames.md).', 'inline constexpr ProductName kProductNames[] = {']
    for d, r, n in names:
        out.append('    {0x%04X, 0x%02X, "%s"},' % (d, r, n.replace('\\', '\\\\').replace('"', '\\"')))
    out += ['};', 'inline constexpr uint32_t kProductNameCount = %d;' % len(names), '',
            '// A golden-register or clock-gating entry: mask 0xFFFFFFFF writes the value; otherwise read, clear the mask bits, OR in value & mask.',
            'struct GoldenEntry {', '  uint32_t offset, mask, value;', '};',
            '// An (MC_SEQ_IO_DEBUG_INDEX, MC_SEQ_IO_DEBUG_DATA) pair.', 'struct McIoEntry {', '  uint32_t index, data;', '};', '',
            'namespace tables {']
    for name in order:
        kind, entries = tables[name]
        ident = 'k' + pascal(name)
        if kind == 'golden':
            out.append('inline constexpr GoldenEntry %s[] = {' % ident)
            for o, m, v in entries:
                out.append('    {0x%04X, 0x%08X, 0x%08X},' % (o, m, v))
        elif kind == 'io':
            out.append('inline constexpr McIoEntry %s[] = {' % ident)
            for i, d in entries:
                out.append('    {0x%02X, 0x%08X},' % (i, d))
        else:
            out.append('inline constexpr uint32_t %s[] = {' % ident)
            for k in range(0, len(entries), 8):
                out.append('    ' + ' '.join('0x%08X,' % w for w in entries[k:k + 8]))
        out.append('};')
        out.append('inline constexpr uint32_t %sCount = %d;' % (ident, len(entries)))
    out += ['}  // namespace tables', '', '}  // namespace hardware::amd_si', '']
    return '\n'.join(out)


# --- Tile modes --------------------------------------------------------------------------------------------------------------------------

ARRAY_MODES = {'LINEAR_GENERAL': 0, 'LINEAR_ALIGNED': 1, '1D_TILED_THIN1': 2, '1D_TILED_THICK': 3, '2D_TILED_THIN1': 4, 'PRT_TILED_THIN1': 5,
               'PRT_2D_TILED_THIN1': 6, '2D_TILED_THICK': 7, '2D_TILED_XTHICK': 8, 'PRT_TILED_THICK': 9, 'PRT_2D_TILED_THICK': 10,
               'PRT_3D_TILED_THIN1': 11, '3D_TILED_THIN1': 12, '3D_TILED_THICK': 13, '3D_TILED_XTHICK': 14, 'PRT_3D_TILED_THICK': 15}
PIPE_CONFIGS = {'P2': 0, 'P4_8x16': 4, 'P4_16x16': 5, 'P4_16x32': 6, 'P4_32x32': 7, 'P8_16x16_8x16': 8, 'P8_16x32_8x16': 9, 'P8_32x32_8x16': 10,
                'P8_16x32_16x16': 11, 'P8_32x32_16x16': 12, 'P8_32x32_16x32': 13, 'P8_32x64_32x32': 14, 'P16_32x32_8x16': 16,
                'P16_32x32_16x16': 17}
TILE_SPLITS = {'64B': 0, '128B': 1, '256B': 2, '512B': 3, '1KB': 4, '2KB': 5, '4KB': 6}
MICRO_GFX6 = {'DISPLAY': 0, 'THIN': 1, 'DEPTH': 2, 'ROTATED': 3}
MICRO_GFX7 = {'DISPLAY': 0, 'THIN': 1, 'DEPTH': 2, 'ROTATED': 3, 'THICK': 4}
POW2 = {'1': 0, '2': 1, '4': 2, '8': 3}
BANKS = {'2': 0, '4': 1, '8': 2, '16': 3}
# Section 9.8: field -> (shift, value map).
TILE_FIELDS = {
    'ARRAY_MODE': (2, ARRAY_MODES), 'PIPE_CONFIG': (6, PIPE_CONFIGS), 'TILE_SPLIT': (11, TILE_SPLITS), 'MICRO_TILE_MODE': (0, MICRO_GFX6),
    'BANK_WIDTH': (14, POW2), 'BANK_HEIGHT': (16, POW2), 'MACRO_TILE_ASPECT': (18, POW2), 'NUM_BANKS': (20, BANKS),
    'MICRO_TILE_MODE_NEW': (22, MICRO_GFX7), 'SAMPLE_SPLIT': (25, POW2)}
MACRO_FIELDS = {'BANK_WIDTH': (0, POW2), 'BANK_HEIGHT': (2, POW2), 'MACRO_TILE_ASPECT': (4, POW2), 'NUM_BANKS': (6, BANKS)}
# The section headings of the companion and the identifier each table gets.
TILE_TABLES = [('1.1 Cape Verde', 'Gfx6CapeVerde'), ('1.2 Oland', 'Gfx6Oland'), ('1.3 Hainan', 'Gfx6Hainan'),
               ('1.4 Tahiti and Pitcairn', 'Gfx6TahitiPitcairn'), ('2.1 Bonaire', 'Gfx7Bonaire'), ('2.2 Hawaii', 'Gfx7Hawaii'),
               ('2.3 Kabini, Kaveri and Mullins', 'Gfx7KabiniKaveriMullins'), ('3.1 16 pipes', 'RadeonGfx7Pipes16'),
               ('3.2 8 pipes', 'RadeonGfx7Pipes8'), ('3.3 4 pipes, 4 render backends', 'RadeonGfx7Pipes4Rb4'),
               ('3.4 4 pipes, fewer than 4 render backends', 'RadeonGfx7Pipes4'), ('3.5 2 pipes', 'RadeonGfx7Pipes2')]


def tile_modes():
    text = read('SouthernSeaIslands.TileModes.md')
    tables = {}
    current = None
    header = None
    macro = False
    for line in text.splitlines():
        m = re.match(r'### (\d\.\d [^(]+?)\s*(\(.*\))?$', line)
        if m:
            names = dict(TILE_TABLES)
            if m.group(1) not in names:
                fail('unknown tile table %r' % m.group(1))
            current = names[m.group(1)]
            tables[current] = {'modes': {}, 'row': set(), 'macro': {}, 'has_macro': False}
            header, macro = None, False
            continue
        if current is None:
            continue
        if line.startswith('Macro-tile modes'):
            macro = True
            tables[current]['has_macro'] = True
            continue
        if line.startswith('| Index'):
            header = [c.strip() for c in line.split('|')[1:-1]]
            continue
        m = re.match(r'\| (\d+) \|', line)
        if not m or header is None:
            continue
        cells = [c.strip() for c in line.split('|')[1:-1]]
        index = int(cells[0])
        fields = MACRO_FIELDS if macro else TILE_FIELDS
        if index >= (16 if macro else 32):
            fail('%s: index %d out of range' % (current, index))
        word = 0
        row = False
        for name, cell in zip(header[1:], cells[1:]):
            if cell == '':
                continue
            if name == 'TILE_SPLIT' and cell == 'ROW':
                row = True
                continue
            shift, values = fields[name]
            if cell not in values:
                fail('%s index %d: bad %s %r' % (current, index, name, cell))
            word |= values[cell] << shift
        target = tables[current]['macro' if macro else 'modes']
        if index in target:
            fail('%s: index %d twice' % (current, index))
        target[index] = word
        if row:
            tables[current]['row'].add(index)
    for _, ident in TILE_TABLES:
        if ident not in tables:
            fail('tile table %s missing' % ident)
    # 3.4 shares the macro-tile table of 3.3: the companion prints it after 3.4.
    shared = tables['RadeonGfx7Pipes4']
    if not tables['RadeonGfx7Pipes4Rb4']['has_macro'] and shared['has_macro']:
        tables['RadeonGfx7Pipes4Rb4']['macro'] = dict(shared['macro'])
        tables['RadeonGfx7Pipes4Rb4']['has_macro'] = True
    return tables


def emit_tile_modes(tables):
    out = [LICENSE, '',
           '// The tile-mode and macro-tile tables of docs/Hardware/AMD/SouthernSeaIslands.TileModes.md, encoded with the field positions of',
           '// section 9.8 of the main document. Generated by generate_tables.py beside this file; do not edit.',
           '//',
           '// `modes` are the GB_TILE_MODE0..31 words with TILE_SPLIT 0 where the companion says ROW; `row_split` has bit n set for those',
           '// entries, whose tile split is the memory row size computed at run time (7.6 step 2). `macro` are the GFX7 GB_MACROTILE_MODE0..15',
           '// words. An index the companion does not list is 0.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::tables {', '',
           'struct TileModeTable {', '  uint32_t modes[32];', '  uint32_t row_split;', '  bool has_macro;', '  uint32_t macro[16];', '};', '']
    for _, ident in TILE_TABLES:
        t = tables[ident]
        mask = 0
        for i in t['row']:
            mask |= 1 << i
        out.append('inline constexpr TileModeTable k%s = {' % ident)
        modes = [t['modes'].get(i, 0) for i in range(32)]
        out.append('    {')
        for k in range(0, 32, 8):
            out.append('        ' + ' '.join('0x%08X,' % w for w in modes[k:k + 8]))
        out.append('    },')
        out.append('    0x%08X,' % mask)
        out.append('    %s,' % ('true' if t['has_macro'] else 'false'))
        macro = [t['macro'].get(i, 0) for i in range(16)]
        out.append('    {' + ' '.join('0x%02X,' % w for w in macro) + '},')
        out.append('};')
    out += ['', '}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


# --- Clear state and default state -------------------------------------------------------------------------------------------------------

def clear_state():
    text = read('SouthernSeaIslands.ClearState.md')
    extents = {'GFX6': [], 'GFX7': []}
    values = {'GFX6': {}, 'GFX7': {}}
    for line in text.splitlines():
        m = re.match(r'\| (GFX[67]) \| 0x([0-9A-F]+) \| 0x([0-9A-F]+) \| (\d+) \|$', line)
        if m:
            index, offset = int(m.group(2), 16), int(m.group(3), 16)
            if offset != 0x28000 + 4 * (index - 0xA000):
                fail('clear state: index 0x%X does not match offset 0x%X' % (index, offset))
            extents[m.group(1)].append((offset, int(m.group(4))))
            continue
        # A value may carry "(hole)": the register does not exist in that generation, the word is still part of the packet.
        m = re.match(r'\| 0x([0-9A-F]+) \| [^|]+ \| (0x[0-9A-F]+|-)(?: \(hole\))? \| (0x[0-9A-F]+|-)(?: \(hole\))? \|$', line)
        if m:
            offset = int(m.group(1), 16)
            for gen, cell in (('GFX6', m.group(2)), ('GFX7', m.group(3))):
                if cell != '-':
                    if offset in values[gen]:
                        fail('clear state: 0x%X twice' % offset)
                    values[gen][offset] = int(cell, 16)
    out = {}
    for gen in ('GFX6', 'GFX7'):
        runs, words = [], []
        for offset, count in extents[gen]:
            runs.append((offset, count, len(words)))
            for i in range(count):
                o = offset + 4 * i
                if o not in values[gen]:
                    fail('clear state %s: no value for 0x%X' % (gen, o))
                words.append(values[gen][o])
        if sum(c for _, c in extents[gen]) != len(values[gen]):
            fail('clear state %s: values outside the extents' % gen)
        out[gen] = (runs, words)
    return out


def default_state():
    text = read('SouthernSeaIslands.DefaultState.md')
    out = {}
    gen = None
    packets = {}
    for line in text.splitlines():
        m = re.match(r'## (GFX[67]) ', line)
        if m:
            gen = m.group(1)
            packets[gen] = []
            continue
        m = re.match(r'\| (\d+) \| 0x([0-9A-F]+) \| [^|]+ \| 0x([0-9A-F]+) \|$', line)
        if not m or gen is None:
            continue
        number, offset, value = int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16)
        p = packets[gen]
        if p and p[-1][0] == number:
            if offset != p[-1][1] + 4 * len(p[-1][2]):
                fail('default state %s packet %d: registers not consecutive' % (gen, number))
            p[-1][2].append(value)
        else:
            if number != len(p) + 1:
                fail('default state %s: packet %d out of order' % (gen, number))
            p.append((number, offset, [value]))
    for g in ('GFX6', 'GFX7'):
        runs, words = [], []
        for _, offset, vals in packets[g]:
            runs.append((offset, len(vals), len(words)))
            words += vals
        out[g] = (runs, words)
    return out


def emit_context_state(clear, default):
    out = [LICENSE, '',
           '// The context-register state lists of the Southern Islands / Sea Islands unit, generated by generate_tables.py beside this file from',
           '// docs/Hardware/AMD/SouthernSeaIslands.ClearState.md (the clear-state extents and values, section 7.12 steps 3) and',
           '// SouthernSeaIslands.DefaultState.md (radeon\'s default-state SET_CONTEXT_REG packets). Do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::tables {', '',
           '// One SET_CONTEXT_REG run: `count` consecutive registers from byte offset `offset`, their values from `first` in the value array.',
           'struct ContextRun {', '  uint32_t offset;', '  uint16_t count;', '  uint16_t first;', '};', '']
    for kind, data in (('ClearState', clear), ('DefaultState', default)):
        for gen in ('GFX6', 'GFX7'):
            runs, words = data[gen]
            ident = 'k%s%s' % (kind, gen.capitalize())
            out.append('inline constexpr ContextRun %sRuns[] = {' % ident)
            for o, c, f in runs:
                out.append('    {0x%05X, %d, %d},' % (o, c, f))
            out.append('};')
            out.append('inline constexpr uint32_t %sValues[] = {' % ident)
            for k in range(0, len(words), 8):
                out.append('    ' + ' '.join('0x%08X,' % w for w in words[k:k + 8]))
            out.append('};')
            out.append('inline constexpr uint32_t %sRunCount = %d;' % (ident, len(runs)))
            out.append('inline constexpr uint32_t %sValueCount = %d;' % (ident, len(words)))
            out.append('')
    out += ['}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


# --- SDMA packet fields ------------------------------------------------------------------------------------------------------------------

# The SDMA 2.0 differences listed at the top of SouthernSeaIslands.SdmaPackets.md, applied to the SDMA 2.4 tables of that companion.
SDMA20_Z_FIELDS = {'COPY_LINEAR_SUBWIN': ('src_z', 'dst_z', 'rect_z'), 'COPY_TILED_SUBWIN': ('tiled_z', 'linear_z', 'rect_z'),
                   'COPY_T2T': ('src_z', 'dst_z', 'rect_z')}


def sdma_packets():
    text = read('SouthernSeaIslands.SdmaPackets.md')
    packets = []
    current = None
    for line in text.splitlines():
        m = re.match(r'^### ([A-Z0-9_]+)\s*$', line)
        if m:
            current = {'name': m.group(1), 'fields': []}
            packets.append(current)
            continue
        if current is None:
            continue
        m = re.match(r'^\| (\d+) \| [A-Z0-9_]+ \| `([a-z0-9_]+)` \| (\d+)(?::(\d+))? \|$', line)
        if not m:
            continue
        word, field, hi = int(m.group(1)), m.group(2), int(m.group(3))
        lo = int(m.group(4)) if m.group(4) is not None else hi
        if hi < lo or hi > 31:
            fail('SDMA field %s.%s has bits %d:%d' % (current['name'], field, hi, lo))
        current['fields'].append([word, field, lo, hi - lo + 1])
    by_name = {p['name']: p for p in packets}
    for required in ('COPY_LINEAR', 'WRITE_UNTILED', 'INDIRECT', 'FENCE', 'SRBM_WRITE', 'CONSTANT_FILL', 'POLL_REGMEM', 'TRAP', 'NOP',
                     'SEMAPHORE', 'COND_EXE', 'COPY_T2T', 'COPY_TILED_SUBWIN', 'COPY_LINEAR_SUBWIN', 'TIMESTAMP_GET'):
        if required not in by_name or not by_name[required]['fields']:
            fail('SdmaPackets companion lacks %s' % required)
    # SDMA 2.0: 12-bit z fields.
    for name, fields in SDMA20_Z_FIELDS.items():
        for f in by_name[name]['fields']:
            if f[1] in fields:
                if f[2] != 0 or f[3] != 11:
                    fail('%s.%s is not 10:0 in the companion' % (name, f[1]))
                f[3] = 12
    # SDMA 2.0: COPY_T2T word 12 has dst_element_size 2:0.
    by_name['COPY_T2T']['fields'].append([12, 'dst_element_size', 0, 3])
    # SDMA 2.0: COND_EXE has no REFERENCE word; exec_count is word 3.
    cond = by_name['COND_EXE']['fields']
    cond[:] = [f for f in cond if f[1] != 'reference']
    for f in cond:
        if f[1] == 'exec_count':
            f[0] = 3
    # SDMA 2.0: INDIRECT has no CSA words, TRAP no int_context word; PRE_EXE does not exist.
    by_name['INDIRECT']['fields'][:] = [f for f in by_name['INDIRECT']['fields'] if not f[1].startswith('csa_')]
    by_name['TRAP']['fields'][:] = [f for f in by_name['TRAP']['fields'] if f[1] != 'int_context']
    packets = [p for p in packets if p['name'] != 'PRE_EXE']
    for p in packets:
        seen = set()
        for f in p['fields']:
            if f[1] in seen:
                fail('SDMA field %s.%s given twice' % (p['name'], f[1]))
            seen.add(f[1])
    return packets


def emit_sdma_packets(packets):
    out = [LICENSE, '',
           '// The SDMA packet fields of docs/Hardware/AMD/SouthernSeaIslands.SdmaPackets.md, generated by generate_tables.py beside this file;',
           '// do not edit. The companion gives the SDMA 2.4 layout; the SDMA 2.0 differences it lists (GFX7: 12-bit z fields of the sub-window',
           '// copies, COPY_T2T dst_element_size, COND_EXE without REFERENCE, INDIRECT without CSA words, TRAP header only, no PRE_EXE) are applied.',
           '// Each packet is a namespace with kWords (the words up to its last field; WRITE_UNTILED counts its first data word) and one',
           '// PacketField per field: the word it is in, its lowest bit and its width.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::sdma {', '',
           'struct PacketField {',
           '  uint8_t word;',
           '  uint8_t shift;',
           '  uint8_t width;',
           '  constexpr uint32_t mask() const { return width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1u) << shift; }',
           '  constexpr bool fits(uint64_t value) const { return width >= 32 ? value <= 0xFFFFFFFFu : value < (uint64_t{1} << width); }',
           '  // The value in place (truncated to the field: callers check fits() first).',
           '  constexpr uint32_t place(uint64_t value) const { return (static_cast<uint32_t>(value) << shift) & mask(); }',
           '  constexpr uint32_t get(uint32_t word_value) const { return (word_value & mask()) >> shift; }',
           '};', '']
    for p in packets:
        words = max(f[0] for f in p['fields']) + 1
        out.append('namespace %s {' % p['name'].lower())
        out.append('inline constexpr uint32_t kWords = %d;' % words)
        for word, field, shift, width in p['fields']:
            out.append('inline constexpr PacketField k%s{%d, %d, %d};' % (pascal(field), word, shift, width))
        out.append('}  // namespace %s' % p['name'].lower())
        out.append('')
    out += ['}  // namespace hardware::amd_si::sdma', '']
    return '\n'.join(out)

# --- BACO sequences ----------------------------------------------------------------------------------------------------------------------

BACO_TABLES = ['gpio_tbl', 'enable_fb_req_rej_tbl', 'use_bclk_tbl', 'turn_off_plls_tbl', 'enter_baco_tbl', 'exit_baco_tbl',
               'clean_baco_tbl']


def baco():
    text = read('SouthernSeaIslands.Baco.md')
    tables = {}
    current = None
    for line in text.splitlines():
        m = re.match(r'^###\s.*\(`(\w+)`\)\s*$', line)
        if m:
            current = m.group(1)
            tables[current] = []
            continue
        if current is None or not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 7 or not cells[0].isdigit():
            continue
        step, action, _name, offset, mask, shift, value = cells
        if int(step) != len(tables[current]) + 1:
            fail('BACO table %s: step %s out of order' % (current, step))
        if action.startswith('write'):
            op, mask_v, shift_v = 'Write', 0, int(shift)
        elif action.startswith('read, clear mask'):
            op, mask_v, shift_v = 'Update', int(mask, 16), int(shift)
        elif action.startswith('poll'):
            op, mask_v, shift_v = 'Poll', int(mask, 16), 0
        elif action == 'wait':
            m = re.fullmatch(r'(\d+) ms', value)
            if not m:
                fail('BACO table %s: wait "%s"' % (current, value))
            tables[current].append(('Wait', 0, 0, 0, int(m.group(1))))
            continue
        else:
            fail('BACO table %s: action "%s"' % (current, action))
        tables[current].append((op, int(offset, 16), mask_v, shift_v, int(value, 16)))
    for name in BACO_TABLES:
        if not tables.get(name):
            fail('BACO table %s missing' % name)
    return tables


def emit_baco(tables):
    out = [LICENSE, '',
           '// The BACO sequences of docs/Hardware/AMD/SouthernSeaIslands.Baco.md (Bonaire, Hawaii). Generated by generate_tables.py beside this',
           '// file; do not edit.',
           '//',
           '// Write: register = value << shift. Update: register = (register & ~mask) | (value << shift). Poll: until (register & mask) == value.',
           '// Wait: `value` milliseconds. Offsets are bytes in the register BAR; 0x200 / 0x204 are the SMC index / data pair.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::tables {', '',
           'enum class BacoOp : uint8_t { Write, Update, Poll, Wait };',
           'struct BacoStep {', '  BacoOp op;', '  uint32_t offset;', '  uint32_t mask;', '  uint8_t shift;', '  uint32_t value;', '};', '']
    for name in BACO_TABLES:
        out.append('inline constexpr BacoStep kBaco%s[] = {' % pascal(name.replace('_tbl', '')))
        for op, offset, mask, shift, value in tables[name]:
            out.append('    {BacoOp::%s, 0x%04X, 0x%08X, %d, 0x%08X},' % (op, offset, mask, shift, value))
        out.append('};')
    out += ['', '}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


def mqd():
    text = read('SouthernSeaIslands.Structures.md')
    start = text.find('## 1. Memory queue descriptor')
    end = text.find('## 2.', start)
    if start < 0 or end < 0:
        fail('Structures companion: no MQD section')
    rows = []
    for m in re.finditer(r'^\| (\d+) \| 0x([0-9A-F]+) \| `([a-z0-9_]+)` \| (`([A-Z0-9_]+)`|-) \| (0x([0-9A-F]+)|-) \|$', text[start:end], re.M):
        word, byte, field = int(m.group(1)), int(m.group(2), 16), m.group(3)
        register = m.group(5)
        offset = int(m.group(7), 16) if m.group(7) else None
        if byte != word * 4 or word != len(rows):
            fail('MQD row %d out of order' % word)
        rows.append((word, field, register, offset))
    size = re.search(r'Total size: (\d+) words', text[start:end])
    header = re.search(r'Word 0\s+is the header (0x[0-9A-F]+)', text[start:end])
    if not size or int(size.group(1)) != len(rows) or not header:
        fail('MQD: %d rows, size or header line missing' % len(rows))
    return rows, int(header.group(1), 16)


def emit_mqd(rows, header):
    out = [LICENSE, '',
           '// The GFX7 memory queue descriptor of docs/Hardware/AMD/SouthernSeaIslands.Structures.md section 1, generated by',
           '// generate_tables.py beside this file; do not edit. One row per word: the word index, the field name and the byte offset of the',
           '// register the word mirrors (0 for the bookkeeping words without one).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::tables {', '',
           'inline constexpr uint32_t kMqdWords = %d;' % len(rows),
           'inline constexpr uint32_t kMqdHeaderValue = 0x%08X;' % header, '',
           'struct MqdWord {', '  uint16_t word;', '  uint32_t register_offset;', '  const char* field;', '};', '',
           'inline constexpr MqdWord kMqdLayout[kMqdWords] = {']
    for word, field, register, offset in rows:
        out.append('    {%d, 0x%05X, "%s"},%s' % (word, offset or 0, field, ('   // ' + register) if register else ''))
    out.append('};')
    for word, field, register, offset in rows:
        out.append('inline constexpr uint32_t kMqdWord%s = %d;' % (pascal(field), word))
    out += ['', '}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


# --- State registers ---------------------------------------------------------------------------------------------------------------------

def state_registers():
    """Sections 1-6 of the StateRegisters companion (section 7 lists packet words, not offsets) and its enumerations."""
    text = read('SouthernSeaIslands.StateRegisters.md')
    namespaces = {'gfx6': [], 'gfx7': []}
    enums = []
    section = None
    for line in text.splitlines():
        if line.startswith('### '):
            section = int(line[4:].split('.')[0])
            continue
        if line.startswith('## Enumerations'):
            section = 'enums'
            continue
        if section is None or not line.startswith('| ') or line.startswith('|---') or line.startswith('| Offset') or line.startswith('| Enum'):
            continue
        cells = [c.strip() for c in line.split('|')[1:-1]]
        if section == 'enums':
            if len(cells) != 3:
                fail('bad enum row: ' + line)
            values = []
            for item in [x.strip() for x in cells[2].split(',') if x.strip()]:
                m = re.fullmatch(r'(\d+)=(\w+)', item)
                if not m:
                    fail('bad enum value: ' + item)
                values.append((int(m.group(1)), m.group(2)))
            enums.append((cells[0].strip('`'), cells[1], values))
            continue
        if section == 7:
            continue
        if len(cells) != 4:
            fail('bad state row: ' + line)
        offset = int(cells[0], 16)
        name = cells[1].strip('`')
        fields = []
        for f in [x.strip() for x in cells[3].split(';') if x.strip()]:
            m = re.fullmatch(r'(\w+) \[(\d+)(?::(\d+))?\](?: \(enum \w+\))?', f)
            if not m:
                fail('bad field %r of %s' % (f, name))
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) is not None else hi
            fields.append((m.group(1), lo, hi - lo + 1))
        for gen in cells[2].split(','):
            namespaces['gfx' + gen.strip()].append((name, offset, fields))
    return namespaces, enums


def emit_state_registers(namespaces, enums):
    out = [LICENSE, '',
           '// The graphics state registers of docs/Hardware/AMD/SouthernSeaIslands.StateRegisters.md sections 1-6 (byte offsets and fields per',
           '// generation) and its enumerations. Generated by generate_tables.py beside this file; do not edit.',
           '//',
           '// A register becomes `kName` (byte offset), a field `NAME [hi:lo]` becomes `kName_Field` (a driver::RegisterField). The descriptor',
           '// words SQ_BUF_RSRC_WORDn, SQ_IMG_RSRC_WORDn and SQ_IMG_SAMP_WORDn carry label offsets only (11.6): use their fields, not the offset.',
           '// An enumeration value becomes `enums::kEnum_Value`.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_si::state {', '', 'using Field = driver::RegisterField;', '']
    for ns in ('gfx6', 'gfx7'):
        out.append('namespace %s {' % ns)
        seen = set()
        for name, offset, fields in namespaces[ns]:
            ident = 'k' + pascal(name)
            if ident in seen:
                continue
            seen.add(ident)
            out.append('inline constexpr uint32_t %s = 0x%05X;   // %s' % (ident, offset, name))
            for fname, lo, width in fields:
                fid = ident + '_' + pascal(fname)
                if fid in seen or width == 32:
                    continue
                seen.add(fid)
                out.append('inline constexpr Field %s{%d, %d};' % (fid, lo, width))
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('namespace enums {')
    seen = set()
    for enum, gen, values in enums:
        for value, vname in values:
            ident = 'k%s_%s' % (pascal(enum), pascal(vname))
            if ident in seen:
                continue
            seen.add(ident)
            out.append('inline constexpr uint32_t %s = %d;' % (ident, value))
    out += ['}  // namespace enums', '', '}  // namespace hardware::amd_si::state', '']
    return '\n'.join(out)


# --- SMC messages and table layouts --------------------------------------------------------------------------------------------------------

def smc_layouts():
    """Section 1 (messages and flags) and sections 2-4 (structures) of the Smc companion."""
    text = read('SouthernSeaIslands.Smc.md')
    messages = {}
    order = []
    sections = {'si': [], 'ci': [], 'kv': []}
    section = None
    struct = None
    for line in text.splitlines():
        m = re.match(r'^## (\d)\.', line)
        if m:
            section = {1: 'msg', 2: 'si', 3: 'ci', 4: 'kv'}.get(int(m.group(1)))
            struct = None
            continue
        m = re.match(r'^### `(\w+)`(?: \((\d+) bytes\))?$', line)
        if m:
            if section not in sections:
                fail('Smc companion: structure %s outside sections 2-4' % m.group(1))
            struct = [m.group(1), int(m.group(2)) if m.group(2) else None, []]
            sections[section].append(struct)
            continue
        if not line.startswith('| ') or line.startswith('| Offset') or line.startswith('| Value'):
            continue
        cells = [c.strip() for c in line.split('|')[1:-1]]
        if section == 'msg':
            if len(cells) != 3:
                fail('bad message row: ' + line)
            vm = re.fullmatch(r'\(*(?:\((?:uint8_t|uint16_t|uint32_t)\)\s*)?(0x[0-9A-Fa-f]+|\d+)\)*', cells[0])
            if not vm:
                fail('bad message value: ' + cells[0])
            name = cells[1].strip('`')
            value = int(vm.group(1), 0)
            if name in messages:
                if messages[name] != value:
                    fail('message %s given two values' % name)
                continue
            messages[name] = value
            order.append(name)
            continue
        if struct is None:
            continue
        if len(cells) != 4:
            fail('bad structure row: ' + line)
        if cells[0] == '?':
            continue   # a variable-length tail: no fixed offset
        offset = int(cells[0], 16)
        fm = re.fullmatch(r'`(\w+)((?:\[\d+\])*)`', cells[1])
        if not fm:
            fail('bad field %r of %s' % (cells[1], struct[0]))
        count = 1
        for dim in re.findall(r'\[(\d+)\]', fm.group(2)):
            count *= int(dim)   # a multi-dimensional array counts its innermost elements
        size = int(cells[3]) if cells[3] != '?' else None
        struct[2].append((fm.group(1), offset, count, size))
    for name, structs in sections.items():
        for sname, ssize, fields in structs:
            at = 0
            for fname, offset, count, size in fields:
                if offset != at:
                    fail('%s.%s at 0x%X, expected 0x%X' % (sname, fname, offset, at))
                if size is None:
                    at = None
                    break
                if size % count:
                    fail('%s.%s: %d bytes for %d elements' % (sname, fname, size, count))
                at += size
            if ssize is not None and at != ssize:
                fail('%s: fields end at %s, size %d' % (sname, at, ssize))
    return messages, order, sections


def emit_smc_layouts(messages, order, sections):
    out = [LICENSE, '',
           '// The SMC message identifiers and flags of docs/Hardware/AMD/SouthernSeaIslands.Smc.md section 1 and the table structures of its',
           '// sections 2 (smc::si, sislands_smc.h), 3 (smc::ci, smu7_discrete.h) and 4 (smc::kv, smu7_fusion.h). Generated by generate_tables.py',
           '// beside this file; do not edit.',
           '//',
           '// A message `PPSMC_MSG_Name` becomes `smc::msg::kName` (`PPSMC_MSG_SCLKDPM_SetEnabledMask`: `kSCLKDPM_SetEnabledMask`); the other',
           '// names get a k in front (`smc::msg::kPPSMC_Result_OK`).',
           '// A structure becomes a namespace with kSize (absent for the ones that end in a variable-length array) and, per field, kField (byte',
           '// offset); an array field also has kFieldElements (elements) and kFieldStride (bytes per element). Every multi-byte field is big-endian in',
           '// SMC RAM.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::smc {', '', 'namespace msg {']
    seen = set()
    for name in order:
        short = name[len('PPSMC_MSG_'):] if name.startswith('PPSMC_MSG_') else name
        ident = 'k' + short   # the spelling of the companion, so that a name can be searched for
        if ident in seen:
            fail('message identifier %s twice' % ident)
        seen.add(ident)
        out.append('inline constexpr uint32_t %s = 0x%X;   // %s' % (ident, messages[name], name))
    out += ['}  // namespace msg', '']
    for ns in ('si', 'ci', 'kv'):
        out.append('namespace %s {' % ns)
        for sname, ssize, fields in sections[ns]:
            out.append('namespace %s {' % sname)
            if ssize is not None:
                out.append('inline constexpr uint32_t kSize = %d;' % ssize)
            names = {'kSize'}
            def claim(ident):
                if ident in names:
                    fail('%s: identifier %s twice' % (sname, ident))
                names.add(ident)
            for fname, offset, count, size in fields:
                ident = 'k' + fname[0].upper() + fname[1:]
                claim(ident)
                out.append('inline constexpr uint32_t %s = 0x%03X;' % (ident, offset))
                if count > 1:
                    claim(ident + 'Elements')
                    out.append('inline constexpr uint32_t %sElements = %d;' % (ident, count))
                    if size is not None:
                        claim(ident + 'Stride')
                        out.append('inline constexpr uint32_t %sStride = %d;' % (ident, size // count))
            out.append('}  // namespace %s' % sname)
        out.append('}  // namespace %s' % ns)
        out.append('')
    out += ['}  // namespace hardware::amd_si::smc', '']
    return '\n'.join(out)


# --- GFX7 discrete PowerTune defaults ----------------------------------------------------------------------------------------------------

CI_PT_SCALARS = ['svi_load_line_en', 'svi_load_line_vddc', 'tdc_vddc_throttle_release_limit_perc', 'tdc_mawt', 'tdc_waterfall_ctl',
                 'dte_ambient_temp_base', 'display_cac', 'bapm_temp_gradient']


def ci_powertune():
    text = read('SouthernSeaIslands.PowerTune.md')
    start = text.find('## 5. GFX7 discrete PowerTune defaults')
    end = text.find('## 6.', start)
    if start < 0 or end < 0:
        fail('PowerTune companion: no section 5')
    sets = None
    values = {}
    for line in text[start:end].splitlines():
        if not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells[0] == 'Field':
            sets = [c.strip('`') for c in cells[1:]]
            values = {s: {'scalars': {}, 'bapmti_r': {}, 'bapmti_rc': {}} for s in sets}
            continue
        if sets is None or cells[0].startswith('---'):
            continue
        m = re.fullmatch(r'(bapmti_rc?) iteration (\d) \(sources 0\.\.2\)', cells[0])
        for s, cell in zip(sets, cells[1:]):
            if m:
                nums = [int(v.strip(), 16) for v in cell.split(',')]
                if len(nums) != 3:
                    fail('PowerTune %s %s: %s' % (cells[0], s, cell))
                values[s][m.group(1)][int(m.group(2))] = nums
            else:
                v = re.match(r'0x([0-9A-Fa-f]+)', cell)
                if not v:
                    fail('PowerTune %s %s: %s' % (cells[0], s, cell))
                values[s]['scalars'][cells[0]] = int(v.group(1), 16)
    if sets is None or len(sets) != 4:
        fail('PowerTune section 5: expected four default sets')
    for s in sets:
        for name in CI_PT_SCALARS:
            if name not in values[s]['scalars']:
                fail('PowerTune %s: %s missing' % (s, name))
        for table in ('bapmti_r', 'bapmti_rc'):
            if sorted(values[s][table]) != [0, 1, 2, 3, 4]:
                fail('PowerTune %s: %s iterations incomplete' % (s, table))
    return sets, values


def emit_ci_powertune(sets, values):
    out = [LICENSE, '',
           '// The GFX7 discrete PowerTune defaults (ci_pt_defaults) of docs/Hardware/AMD/SouthernSeaIslands.PowerTune.md section 5. Generated',
           '// by generate_tables.py beside this file; do not edit. bapmti_r / bapmti_rc are in table order: iteration (5) outermost, then source',
           '// (3), then sink (1).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_si::tables {', '',
           'struct CiPowerTuneDefaults {']
    out += ['  uint32_t %s;' % name for name in CI_PT_SCALARS]
    out += ['  uint16_t bapmti_r[15];', '  uint16_t bapmti_rc[15];', '};', '']
    for s in sets:
        v = values[s]
        out.append('inline constexpr CiPowerTuneDefaults kCiPt%s = {' % pascal(s))
        out.append('    ' + ', '.join('0x%X' % v['scalars'][name] for name in CI_PT_SCALARS) + ',')
        for table in ('bapmti_r', 'bapmti_rc'):
            flat = [x for i in range(5) for x in v[table][i]]
            out.append('    {' + ', '.join('0x%X' % x for x in flat) + '},')
        out.append('};')
    out += ['', '}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


# --- GFX6 PowerTune tables -----------------------------------------------------------------------------------------------------------------

SI_PT_FIELDS = [('cac_window', 'uint32_t'), ('l2_lta_window_size_default', 'uint8_t'), ('lts_truncate_default', 'uint8_t'),
                ('shift_n_default', 'uint8_t'), ('operating_temp', 'uint8_t'), ('at', 'int64_t'), ('bt', 'int64_t'), ('av', 'int64_t'),
                ('bv', 'int64_t'), ('t_slope', 'int64_t'), ('t_intercept', 'int64_t'), ('t_ref', 'uint32_t'), ('fixed_kt', 'int64_t'),
                ('lkge_lut_v0_percent', 'uint32_t')]
SI_DTE_SCALARS = [('k', 'uint32_t', 1 << 32), ('t0', 'uint32_t', 1 << 32), ('max_t', 'uint32_t', 1 << 32), ('window_size', 'uint8_t', 256),
                  ('temp_select', 'uint8_t', 256), ('dte_mode', 'uint8_t', 256), ('tdep_count', 'uint32_t', 1 << 32),
                  ('t_threshold', 'uint32_t', 1 << 32)]
SI_DTE_ARRAYS = [('tau', 'uint32_t', 5, 1 << 32), ('r', 'uint32_t', 5, 1 << 32), ('t_limits', 'uint8_t', 16, 256),
                 ('tdep_tau', 'uint32_t', 16, 1 << 32), ('tdep_r', 'uint32_t', 16, 1 << 32)]


def si_powertune():
    text = read('SouthernSeaIslands.PowerTune.md')

    def section(head, nxt):
        start = text.find(head)
        end = text.find(nxt, start)
        if start < 0 or end < 0:
            fail('PowerTune companion: no section "%s"' % head)
        return text[start:end]

    # Section 2: the CAC register lists.
    lists = []
    current = None
    for line in section('## 2. GFX6 CAC register lists', '## 3.').splitlines():
        m = re.match(r'### `(\w+)` \((\d+) entries\)', line)
        if m:
            current = {'name': m.group(1), 'count': int(m.group(2)), 'rows': []}
            lists.append(current)
            continue
        if current is None or not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells[0] in ('Register',) or cells[0].startswith('---'):
            continue
        r = re.fullmatch(r'(CGIND|MMR) (0x[0-9A-Fa-f]+)(?: \(.*\))?', cells[0])
        if not r or len(cells) != 5:
            fail('PowerTune %s: row %s' % (current['name'], line))
        kind = 1 if r.group(1) == 'CGIND' else 0
        offset, mask, shift, value = int(r.group(2), 16), int(cells[1], 16), int(cells[3]), int(cells[4], 16)
        if mask >> 32 or value >> 32 or shift > 31:
            fail('PowerTune %s: value out of range in %s' % (current['name'], line))
        current['rows'].append((offset, mask, shift, value, kind))
    for l in lists:
        if len(l['rows']) != l['count']:
            fail('PowerTune %s: %d rows, heading says %d' % (l['name'], len(l['rows']), l['count']))
    if len(lists) < 20:
        fail('PowerTune section 2 looks short: %d lists' % len(lists))

    # Section 3: the PowerTune data sets.
    sets, data = None, {}
    for line in section('## 3. GFX6 PowerTune data', '## 4.').splitlines():
        if not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells[0] == 'Field':
            sets = [c.strip('`') for c in cells[1:]]
            data = {s: {} for s in sets}
            continue
        if sets is None or cells[0].startswith('---'):
            continue
        for s, cell in zip(sets, cells[1:]):
            if cells[0] == 'dc_cac[0..7]':
                nums = [int(v.strip(), 0) for v in cell.split(',')]
                if len(nums) != 8:
                    fail('PowerTune %s dc_cac: %s' % (s, cell))
                data[s]['dc_cac'] = nums
            elif cells[0] == 'enable_powertune_by_default':
                data[s]['enable'] = {'true': True, 'false': False}[cell]
            else:
                v = re.match(r'(-?0x[0-9A-Fa-f]+|-?\d+)', cell)
                if not v:
                    fail('PowerTune %s %s: %s' % (cells[0], s, cell))
                data[s][cells[0]] = int(v.group(1), 0)
    if sets is None or len(sets) != 6:
        fail('PowerTune section 3: expected six data sets')
    for s in sets:
        for name, kind in SI_PT_FIELDS:
            if name not in data[s]:
                fail('PowerTune data %s: %s missing' % (s, name))
            if kind.startswith('uint') and not 0 <= data[s][name] < (1 << int(kind[4:-2])):
                fail('PowerTune data %s: %s out of range' % (s, name))
        if 'dc_cac' not in data[s] or 'enable' not in data[s]:
            fail('PowerTune data %s incomplete' % s)

    # Section 4: the DTE data sets.
    dte, name = {}, None
    for line in section('## 4. GFX6 DTE data', '## 5.').splitlines():
        m = re.match(r'### `dte_data_(\w+)`', line)
        if m:
            name = m.group(1)
            dte[name] = {}
            continue
        if name is None or not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells[0] in ('Field',) or cells[0].startswith('---'):
            continue
        if cells[0] == 'enable_dte_by_default':
            dte[name]['enable'] = {'true': True, 'false': False}[cells[1]]
        elif ',' in cells[1]:
            dte[name][cells[0]] = [int(v.strip(), 0) for v in cells[1].split(',')]
        else:
            dte[name][cells[0]] = int(cells[1], 0)
    if len(dte) != 16:
        fail('PowerTune section 4: expected 16 DTE sets, found %d' % len(dte))
    for s, d in dte.items():
        for field, _, limit in SI_DTE_SCALARS:
            if not isinstance(d.get(field), int) or not 0 <= d[field] < limit:
                fail('DTE %s: %s missing or out of range' % (s, field))
        for field, _, count, limit in SI_DTE_ARRAYS:
            if not isinstance(d.get(field), list) or len(d[field]) != count or any(not 0 <= v < limit for v in d[field]):
                fail('DTE %s: %s missing or out of range' % (s, field))
        if 'enable' not in d:
            fail('DTE %s: enable missing' % s)
    return lists, sets, data, dte


def emit_si_powertune(lists, sets, data, dte):
    out = [LICENSE, '',
           '// The GFX6 PowerTune tables of docs/Hardware/AMD/SouthernSeaIslands.PowerTune.md: the CAC register lists of section 2, the',
           '// PowerTune data of section 3 (si_powertune_data) and the DTE data of section 4 (si_dte_data). Generated by generate_tables.py beside',
           '// this file; do not edit. A list holds its entries without the 0xFFFFFFFF terminator; an empty list is an empty view.',
           '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '', 'namespace hardware::amd_si::tables {', '',
           '// One read-modify-write (Dpm.md 4.2): the field `mask` of the register gets (value << shift) & mask.',
           'enum class SiCacSpace : uint8_t { Mmr = 0, Cgind = 1 };',
           'struct SiCacEntry {', '  uint32_t offset;', '  uint32_t mask;', '  uint32_t shift;', '  uint32_t value;', '  SiCacSpace space;', '};', '',
           'struct SiPowerTuneData {']
    out += ['  %s %s;' % (kind, name) for name, kind in SI_PT_FIELDS]
    out += ['  uint32_t dc_cac[8];', '  bool enable_powertune_by_default;', '};', '', 'struct SiDteData {']
    out += ['  %s %s[%d];' % (kind, name, count) for name, kind, count, _ in SI_DTE_ARRAYS]
    out += ['  %s %s;' % (kind, name) for name, kind, _ in SI_DTE_SCALARS]
    out += ['  bool enable_dte_by_default;', '};', '']
    for l in lists:
        ident = 'kSi' + pascal(l['name'])
        if l['rows']:
            out.append('inline constexpr SiCacEntry %sEntries[] = {' % ident)
            for offset, mask, shift, value, kind in l['rows']:
                out.append('    {0x%X, 0x%08X, %d, 0x%X, SiCacSpace::%s},' % (offset, mask, shift, value, 'Cgind' if kind else 'Mmr'))
            out.append('};')
            out.append('inline constexpr ArrayView<const SiCacEntry> %s(%sEntries);' % (ident, ident))
        else:
            out.append('inline constexpr ArrayView<const SiCacEntry> %s{};' % ident)
    out.append('')
    for s in sets:
        d = data[s]
        out.append('inline constexpr SiPowerTuneData kSiPowerTune%s = {' % pascal(s))
        out.append('    ' + ', '.join(str(d[name]) for name, _ in SI_PT_FIELDS) + ',')
        out.append('    {' + ', '.join(str(v) for v in d['dc_cac']) + '}, %s};' % ('true' if d['enable'] else 'false'))
    out.append('')
    for s, d in dte.items():
        out.append('inline constexpr SiDteData kSiDte%s = {' % pascal(s))
        for field, _, _, _ in SI_DTE_ARRAYS:
            out.append('    {' + ', '.join(str(v) for v in d[field]) + '},')
        out.append('    ' + ', '.join(str(d[field]) for field, _, _ in SI_DTE_SCALARS) + ', %s};' % ('true' if d['enable'] else 'false'))
    out += ['', '}  // namespace hardware::amd_si::tables', '']
    return '\n'.join(out)


def write(name, text):
    path = os.path.join(here, name)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


def main():
    namespaces, skipped = registers()
    if len(namespaces['gfx6']) < 500 or len(namespaces['gfx7']) < 500:
        fail('register tables look short: %d / %d' % (len(namespaces['gfx6']), len(namespaces['gfx7'])))
    write('AmdSiRegisters.hpp', emit_registers(namespaces, skipped))
    ids = pci_ids()
    names = product_names()
    tables, order = golden()
    write('AmdSiTables.hpp', emit_tables(ids, names, tables, order))
    tiles = tile_modes()
    write('AmdSiTileModes.hpp', emit_tile_modes(tiles))
    clear = clear_state()
    default = default_state()
    write('AmdSiContextState.hpp', emit_context_state(clear, default))
    sdma = sdma_packets()
    write('AmdSiSdmaPackets.hpp', emit_sdma_packets(sdma))
    baco_tables = baco()
    write('AmdSiBacoTables.hpp', emit_baco(baco_tables))
    mqd_rows, mqd_header = mqd()
    write('AmdSiMqdLayout.hpp', emit_mqd(mqd_rows, mqd_header))
    print('AmdSiMqdLayout.hpp: %d words' % len(mqd_rows))
    state, state_enums = state_registers()
    if len(state['gfx6']) < 1000 or len(state['gfx7']) < 1000:
        fail('state register tables look short: %d / %d' % (len(state['gfx6']), len(state['gfx7'])))
    write('AmdSiStateRegisters.hpp', emit_state_registers(state, state_enums))
    smc_messages, smc_order, smc_sections = smc_layouts()
    if len(smc_order) < 100 or len(smc_sections['kv']) < 12:
        fail('SMC companion looks short: %d messages, %d KV structures' % (len(smc_order), len(smc_sections['kv'])))
    write('AmdSiSmcLayouts.hpp', emit_smc_layouts(smc_messages, smc_order, smc_sections))
    pt_sets, pt_values = ci_powertune()
    write('AmdSiCiPowerTune.hpp', emit_ci_powertune(pt_sets, pt_values))
    print('AmdSiCiPowerTune.hpp: %s' % ', '.join(pt_sets))
    si_lists, si_sets, si_data, si_dte = si_powertune()
    write('AmdSiSiPowerTune.hpp', emit_si_powertune(si_lists, si_sets, si_data, si_dte))
    print('AmdSiSiPowerTune.hpp: %d CAC lists, %d PowerTune sets, %d DTE sets' % (len(si_lists), len(si_sets), len(si_dte)))
    print('AmdSiSmcLayouts.hpp: %d messages and flags, %d / %d / %d structures' % (len(smc_order), len(smc_sections['si']), len(smc_sections['ci']), len(smc_sections['kv'])))
    print('AmdSiStateRegisters.hpp: %d GFX6 and %d GFX7 registers, %d enumerations' % (len(state['gfx6']), len(state['gfx7']), len(state_enums)))
    print('AmdSiRegisters.hpp: %d GFX6 and %d GFX7 rows (%d macros skipped); AmdSiTables.hpp: %d PCI IDs, %d names, %d tables; AmdSiTileModes.hpp: %d tables; '
          'AmdSiContextState.hpp: clear state %d / %d words, default state %d / %d words; AmdSiSdmaPackets.hpp: %d packets; '
          'AmdSiBacoTables.hpp: %d steps'
          % (len(namespaces['gfx6']), len(namespaces['gfx7']), skipped, len(ids), len(names), len(order), len(tiles),
             len(clear['GFX6'][1]), len(clear['GFX7'][1]), len(default['GFX6'][1]), len(default['GFX7'][1]), len(sdma), sum(len(t) for t in baco_tables.values())))


main()
