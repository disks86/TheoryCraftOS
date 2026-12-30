#!/usr/bin/env python3
# Writes the generated tables of the NVE0Kepler unit from the companion files of docs/Hardware/Nvidia/NVE0Kepler.md, so that the tables
# and the document cannot drift. Run from anywhere:
#   python3 src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/generate_tables.py
#
#   NvKeplerGrTables.hpp   from NVE0Kepler.GrInit.md (PGRAPH mmio init packs, PGRAPH and FB BLCG lists) and NVE0Kepler.GrContext.md (the
#                          golden-context register lists, icmd bundles and method defaults), with the per-chip pack orders
#   NvKeplerPciIds.hpp     from NVE0Kepler.PciIds.md (device IDs, product names, die ranges, subsystem names)
#   NvKeplerMethods.hpp    from NVE0Kepler.Methods3D.md and NVE0Kepler.MethodsOther.md (every method, field and named value of the
#                          Kepler 3D, compute, inline-to-memory, copy and GPFIFO classes, the B classes with their differences
#                          applied, the 2D class 0x902d from NVC0Fermi.MethodsOther.md, and the QMD 00_06 fields of both
#                          compute classes)
#
# Every table row of the companions becomes one row here; the script checks the counts it finds against the numbers below, so that a
# change of the document that the parser does not understand stops the generation instead of dropping rows.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Nvidia')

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

CHIPS = ['GK104', 'GK110', 'GK110B', 'GK208']   # the chip sections of the two companions (GK208 covers GK208B)


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read().splitlines()


def ident(prefix, block):
    # `gk104/main_0` -> kInitGk104Main0; `gk110_clkgate_slcg_main_0` -> kBlcgGk110ClkgateSlcgMain0
    # The FB BLCG lists are the only names with two slashes (`gk104/blcg/unk_0`); they would collide with the PGRAPH BLCG list of
    # the same unit (`gk104_blcg/unk_0`), so they get `Fb` in front of the unit: kInitGk104FbBlcgUnk0.
    if block.count('/') == 2:
        chip, rest = block.split('/', 1)
        block = chip + '/fb_' + rest
    parts = re.split(r'[/_]', block)
    return 'k' + prefix + ''.join(p[:1].upper() + p[1:] for p in parts)


def parse(lines):
    """Returns (blocks, chips): blocks maps a name to (kind, rows); chips maps a chip to {list name: [items]}."""
    blocks = {}
    chips = {}
    chip = None
    block = None
    kind = None
    in_list = None
    for line in lines:
        m = re.match(r'^## (GK\w+)', line)
        if m:
            chip = m.group(1)
            if chip == 'GK208':
                chip = 'GK208'
            chips[chip] = {}
            block = None
            in_list = None
            continue
        if line.startswith('## Blocks'):
            chip = None
            in_list = None
            continue
        m = re.match(r'^### `([^`]+)`', line)
        if m:
            block = m.group(1)
            assert block not in blocks, block
            blocks[block] = (None, [])
            kind = None
            continue
        if chip is not None:
            m = re.match(r'^- ([^,]+), in this order: (.*)$', line)
            if m:
                in_list = m.group(1).strip()
                chips[chip][in_list] = re.findall(r'`([^`]+)`', m.group(2))
                continue
            if in_list and line.startswith('  '):
                chips[chip][in_list] += re.findall(r'`([^`]+)`', line)
                continue
            in_list = None
            continue
        if block is None:
            continue
        if line.startswith('| Address | Count | Pitch | Value |'):
            kind = 'mmio'
        elif line.startswith('| Address | Count | Value (written to Address + i*8) |'):
            kind = 'blcg'
        elif line.startswith('| Method | Count | Step | Data |'):
            kind = 'icmd'
        m = re.match(r'^\| (0x[0-9a-f]+) \| (\d+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \|$', line)
        if m and kind in ('mmio', 'icmd'):
            blocks[block] = (kind, blocks[block][1] + [(int(m.group(1), 16), int(m.group(2)), int(m.group(3), 16), int(m.group(4), 16))])
            continue
        m = re.match(r'^\| (0x[0-9a-f]+) \| (\d+) \| (0x[0-9a-f]+) \|$', line)
        if m and kind == 'blcg':
            blocks[block] = (kind, blocks[block][1] + [(int(m.group(1), 16), int(m.group(2)), 8, int(m.group(3), 16))])
            continue
        assert not line.startswith('| 0x'), 'unparsed row: ' + line
    for name, (k, rows) in blocks.items():
        assert k is not None and rows, 'empty block ' + name
    return blocks, chips


def emit_rows(out, prefix, blocks, struct):
    for name, (kind, rows) in blocks.items():
        out.append('inline constexpr %s %s[] = {' % (struct[kind], ident(prefix, name)))
        for a, c, p, v in rows:
            out.append('    {0x%06x, %d, 0x%02x, 0x%08x},' % (a, c, p, v))
        out.append('};')


def gr_tables():
    init_blocks, init_chips = parse(read('NVE0Kepler.GrInit.md'))
    ctx_blocks, ctx_chips = parse(read('NVE0Kepler.GrContext.md'))
    init_rows = sum(len(r) for _, r in init_blocks.values())
    ctx_rows = sum(len(r) for _, r in ctx_blocks.values())
    assert init_rows == 310, init_rows
    assert ctx_rows == 1796, ctx_rows
    assert sorted(init_chips) == sorted(CHIPS) and sorted(ctx_chips) == sorted(CHIPS), (init_chips.keys(), ctx_chips.keys())

    out = [LICENSE, '',
           '// The PGRAPH tables of the Kepler chips: every block of docs/Hardware/Nvidia/NVE0Kepler.GrInit.md (PGRAPH mmio init, PGRAPH and FB',
           '// BLCG clock gating) and of NVE0Kepler.GrContext.md (golden-context register lists, icmd bundles, method defaults), and the order in',
           '// which each chip applies them. Generated from those files by generate_tables.py beside this file; do not edit, generate again.',
           '//',
           '// An mmio row writes `value` to address + i * pitch for i = 0 .. count - 1. A BLCG row is the same with the pitch 8. An icmd row',
           '// sends the bundle `method + i * pitch` with `value` through the PGRAPH init-command interface (NvKeplerGrInit.hpp). A method row',
           '// is a byte offset of the class given beside its pack, sent through the method injector.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Utility/ArrayView.hpp"',
           '',
           'namespace hardware::nv_kepler {',
           '',
           'struct NvKeplerMmioRow {',
           '  uint32_t address;',
           '  uint32_t count;',
           '  uint32_t pitch;',
           '  uint32_t value;',
           '};',
           '',
           'struct NvKeplerMmioPack {',
           '  const char* name;',
           '  ArrayView<const NvKeplerMmioRow> rows;',
           '};',
           '',
           'struct NvKeplerMethodPack {',
           '  const char* name;',
           '  uint32_t class_id;',
           '  ArrayView<const NvKeplerMmioRow> rows;',
           '};',
           '',
           '// ---- NVE0Kepler.GrInit.md: PGRAPH mmio init blocks and BLCG lists',
           '']
    struct = {'mmio': 'NvKeplerMmioRow', 'blcg': 'NvKeplerMmioRow', 'icmd': 'NvKeplerMmioRow'}
    emit_rows(out, 'Init', init_blocks, struct)
    out += ['', '// ---- NVE0Kepler.GrContext.md: golden-context lists, icmd bundles and method defaults', '']
    emit_rows(out, 'Ctx', ctx_blocks, struct)
    out.append('')

    def chip_id(chip):
        return chip[:1] + chip[1:].lower()   # GK110B -> Gk110b

    def packs(prefix, blocks, chip_lists, list_name, array_name):
        items = chip_lists.get(list_name)
        if items is None:
            return False
        out.append('inline constexpr NvKeplerMmioPack %s[] = {' % array_name)
        for item in items:
            assert item in blocks, (list_name, item)
            out.append('    {"%s", %s},' % (item, ident(prefix, item)))
        out.append('};')
        return True

    counts = {}
    for chip in CHIPS:
        c = chip_id(chip)
        out.append('// ---- %s%s' % (chip, ' (and GK208B)' if chip == 'GK208' else ''))
        assert packs('Init', init_blocks, init_chips[chip], 'PGRAPH mmio init', 'k%sGrInit' % c)
        counts[(chip, 'init')] = len(init_chips[chip]['PGRAPH mmio init'])
        if packs('Init', init_blocks, init_chips[chip], 'PGRAPH BLCG clock gating', 'k%sGrBlcg' % c):
            counts[(chip, 'blcg')] = len(init_chips[chip]['PGRAPH BLCG clock gating'])
        if packs('Init', init_blocks, init_chips[chip], 'FB BLCG clock gating', 'k%sFbBlcg' % c):
            counts[(chip, 'fb')] = len(init_chips[chip]['FB BLCG clock gating'])
        for lst in ('hub', 'gpc_0', 'zcull', 'gpc_1', 'tpc', 'ppc', 'icmd'):
            name = 'k%sCtx%s' % (c, ''.join(p.capitalize() for p in lst.split('_')))
            assert packs('Ctx', ctx_blocks, ctx_chips[chip], lst, name), (chip, lst)
        out.append('inline constexpr NvKeplerMethodPack k%sCtxMthd[] = {' % c)
        for item in ctx_chips[chip]['mthd']:
            m = re.match(r'^(\S+) \(class (0x[0-9a-f]+)\)$', item)
            assert m and m.group(1) in ctx_blocks, item
            out.append('    {"%s", %s, %s},' % (m.group(1), m.group(2), ident('Ctx', m.group(1))))
        out.append('};')
        out.append('')
    # The FB BLCG list of GK110B and GK208: NVE0Kepler.md 15.5 says GK110, GK110B and GK208 all use the GK110 list (the companion lists it
    # under GK110 only).
    assert ('GK110', 'fb') in counts and ('GK110B', 'fb') not in counts and ('GK208', 'fb') not in counts
    out += ['}  // namespace hardware::nv_kepler', '']
    return '\n'.join(out), init_rows, ctx_rows


def pci_tables():
    lines = read('NVE0Kepler.PciIds.md')
    devices = []
    subsystems = []
    current = None
    for line in lines:
        m = re.match(r'^\| (0x[0-9a-f]{4}) \| ([^|]+) \| ([^|]+) \| ([^|]+) \|$', line)
        if m:
            devices.append((int(m.group(1), 16), m.group(2).strip(), m.group(3).strip(), m.group(4).strip().startswith('yes')))
            continue
        m = re.match(r'^### (0x[0-9a-f]{4}) ', line)
        if m:
            current = int(m.group(1), 16)
            continue
        m = re.match(r'^\| (0x[0-9a-f]{4}) \| (0x[0-9a-f]{4}) \| ([^|]+) \|$', line)
        if m:
            assert current is not None
            subsystems.append((current, int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()))
            continue
        assert not line.startswith('| 0x'), 'unparsed row: ' + line
    assert len(devices) + len(subsystems) == 138, (len(devices), len(subsystems))
    dies = {'GK107': 'Gk107', 'GK104': 'Gk104', 'GK106': 'Gk106', 'GK110/GK110B': 'Gk110', 'GK208 or GK208B': 'Gk208'}
    out = [LICENSE, '',
           '// The PCI device IDs of the Kepler GPUs (vendor 0x10de) and their product names: every row of',
           '// docs/Hardware/Nvidia/NVE0Kepler.PciIds.md. Generated by generate_tables.py beside this file; do not edit, generate again.',
           '// The chip is identified from PMC_BOOT_0, never from these IDs (NVE0Kepler.md 1.2); the ID only picks the name.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::nv_kepler {',
           '',
           '// The die whose envytools device-ID range holds an ID (GK110 also stands for GK110B, GK208 for GK208B: the ranges do not separate them).',
           'enum class NvKeplerIdRange : uint8_t { Gk104, Gk106, Gk107, Gk110, Gk208 };',
           '',
           'struct NvKeplerPciId {',
           '  uint16_t device;',
           '  const char* name;',
           '  NvKeplerIdRange range;',
           '  bool listed_by_envytools;',
           '};',
           '',
           'struct NvKeplerPciSubsystem {',
           '  uint16_t device;',
           '  uint16_t subsystem_vendor;',
           '  uint16_t subsystem_device;',
           '  const char* name;',
           '};',
           '',
           'inline constexpr NvKeplerPciId kNvKeplerPciIds[] = {']
    for dev, name, die, listed in devices:
        assert die in dies, die
        out.append('    {0x%04x, "%s", NvKeplerIdRange::%s, %s},' % (dev, name, dies[die], 'true' if listed else 'false'))
    out += ['};', '', 'inline constexpr NvKeplerPciSubsystem kNvKeplerPciSubsystems[] = {']
    for dev, sv, sd, name in subsystems:
        out.append('    {0x%04x, 0x%04x, 0x%04x, "%s"},' % (dev, sv, sd, name))
    out += ['};', '', '// The HDMI audio functions of these GPUs (separate PCI functions, NVE0Kepler.PciIds.md).',
            'inline constexpr uint16_t kNvKeplerHdmiAudioIds[] = {0x0e0a, 0x0e0b, 0x0e1b, 0x0e1a, 0x0e0f};', '',
            '}  // namespace hardware::nv_kepler', '']
    return '\n'.join(out), len(devices), len(subsystems)


# ---- NvKeplerMethods.hpp ----------------------------------------------------------------------------------------------------------

# (heading start, namespace, class number, base namespace or None). A class whose heading says "differences" is its base with the
# Added / Removed / Changed tables applied.
CLASSES = [
    ('NVE0Kepler.Methods3D.md', '## KEPLER_A (0xa097)', 'a097', 0xa097, None),
    ('NVE0Kepler.Methods3D.md', '## KEPLER_B (0xa197)', 'a197', 0xa197, 'a097'),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_CHANNEL_GPFIFO_A (0xa06f)', 'a06f', 0xa06f, None),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_CHANNEL_GPFIFO_B (0xa16f)', 'a16f', 0xa16f, 'a06f'),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_COMPUTE_A (0xa0c0)', 'a0c0', 0xa0c0, None),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_COMPUTE_B (0xa1c0)', 'a1c0', 0xa1c0, 'a0c0'),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_INLINE_TO_MEMORY_A (0xa040)', 'a040', 0xa040, None),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_INLINE_TO_MEMORY_B (0xa140)', 'a140', 0xa140, 'a040'),
    ('NVE0Kepler.MethodsOther.md', '## KEPLER_DMA_COPY_A (0xa0b5)', 'a0b5', 0xa0b5, None),
    # Kepler keeps Fermi's 2D class (NVE0Kepler.md 11.1); its methods are documented in the Fermi companion.
    ('NVC0Fermi.MethodsOther.md', '## FERMI_TWOD_A (0x902d)', '902d', 0x902d, None),
]
QMDS = [
    ('## Compute queue meta data (QMD) version 00_06, KEPLER_COMPUTE_A', 'qmd0006a'),
    ('## Compute queue meta data (QMD) version 00_06 as defined for KEPLER_COMPUTE_B', 'qmd0006b'),
]


def camel(name):
    # SET_OBJECT -> SetObject, CLASS_ID -> ClassId, 16BYTE -> 16byte
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def section(lines, heading):
    """The lines of the section starting with `heading` up to the next heading of the same or higher level."""
    for i, line in enumerate(lines):
        if line.startswith(heading):
            level = len(line) - len(line.lstrip('#'))
            j = i + 1
            while j < len(lines):
                l = lines[j]
                if l.startswith('#') and len(l) - len(l.lstrip('#')) <= level:
                    break
                j += 1
            return lines[i + 1:j]
    sys.exit('generate_tables.py: no section %r' % heading)


def method_rows(lines, where):
    rows = []
    for line in lines:
        if not line.startswith('| 0x'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 3:
            sys.exit('generate_tables.py: %s: bad method row: %s' % (where, line))
        offset, name, fields = cells
        m = re.fullmatch(r'(0x[0-9a-f]+)((?: \+ [ij]\*0x[0-9a-f]+)*)', offset)
        if not m or not re.fullmatch(r'[A-Z0-9_]+', name):
            sys.exit('generate_tables.py: %s: bad offset or name: %s' % (where, line))
        base = int(m.group(1), 16)
        strides = [(v, int(st, 16)) for v, st in re.findall(r'([ij])\*(0x[0-9a-f]+)', m.group(2))]
        fields = re.sub(r' \(i = .*\)$', '', fields)   # the one explanatory note (SET_STREAM_OUT_LAYOUT_SELECT)
        parsed = []
        for f in fields.split('; '):
            # NAME[hi:lo], or NAME[bit] for one bit (the Fermi companion's form)
            fm = re.fullmatch(r'([A-Z0-9_]+)\[(\d+)(?::(\d+))?\](?: \{([^}]*)\})?', f)
            if not fm:
                sys.exit('generate_tables.py: %s: bad field %r in %s' % (where, f, name))
            hi = int(fm.group(2))
            lo = int(fm.group(3)) if fm.group(3) is not None else hi
            if hi < lo or hi > 31:
                sys.exit('generate_tables.py: %s: bad bit range in %s.%s' % (where, name, fm.group(1)))
            values = []
            if fm.group(4):
                for v in fm.group(4).split(', '):
                    vm = re.fullmatch(r'([A-Za-z0-9_]+)=(0x[0-9a-f]+|\d+)', v)
                    if not vm:
                        sys.exit('generate_tables.py: %s: bad value %r in %s' % (where, v, name))
                    values.append((vm.group(1), int(vm.group(2), 0)))
            parsed.append((fm.group(1), lo, hi - lo + 1, values))
        rows.append((name, base, strides, parsed))
    return rows


def method_count(lines, where):
    for line in lines:
        m = re.fullmatch(r'(\d+) methods\..*', line)
        if m:
            return int(m.group(1))
    sys.exit('generate_tables.py: %s: no method count' % where)


# Where the document's own count disagrees with its tables. KEPLER_B: "563 methods", but KEPLER_A has 562 rows and section 11.1 and
# the Added table give two added methods and none removed, so 564 (listed as an open gap in the status file).
COUNT_CORRECTIONS = {'a197': (563, 564)}


def class_methods(lines, where, base_methods):
    count = method_count(lines, where)
    if where in COUNT_CORRECTIONS:
        stated, corrected = COUNT_CORRECTIONS[where]
        if count != stated:
            sys.exit('generate_tables.py: %s: the document now says %d methods; check COUNT_CORRECTIONS' % (where, count))
        count = corrected
    if base_methods is None:
        methods = method_rows(lines, where)
    else:
        methods = list(base_methods)
        index = {m[0]: i for i, m in enumerate(methods)}
        added = method_rows(section(lines, '### Added'), where + ' added')
        removed = method_rows(section(lines, '### Removed'), where + ' removed')
        changed = method_rows(section(lines, '### Changed'), where + ' changed')
        for m in removed:
            if m[0] not in index:
                sys.exit('generate_tables.py: %s: removes unknown %s' % (where, m[0]))
        methods = [m for m in methods if m[0] not in {r[0] for r in removed}]
        index = {m[0]: i for i, m in enumerate(methods)}
        for m in changed:
            if m[0] not in index:
                sys.exit('generate_tables.py: %s: changes unknown %s' % (where, m[0]))
            methods[index[m[0]]] = m
        for m in added:
            if m[0] in index:
                sys.exit('generate_tables.py: %s: adds existing %s' % (where, m[0]))
            methods.append(m)
        methods.sort(key=lambda m: m[1])
    if len(methods) != count:
        sys.exit('generate_tables.py: %s: %d methods, the document says %d' % (where, len(methods), count))
    return methods


def emit_class(out, ns, number, methods):
    names = set()

    def define(name):
        if name in names:
            sys.exit('generate_tables.py: %s: two constants named %s' % (ns, name))
        names.add(name)
        return name

    out.append('namespace %s {' % ns)
    out.append('inline constexpr uint32_t kClass = 0x%04x;' % number)
    for name, base, strides, fields in methods:
        m = 'k' + camel(name)
        if not strides:
            out.append('inline constexpr uint32_t %s = 0x%04x;' % (define(m), base))
        else:
            params = ', '.join('uint32_t %s' % v for v, _ in strides)
            expr = ' + '.join(['0x%04xu' % base] + ['%s * 0x%xu' % (v, st) for v, st in strides])
            out.append('constexpr uint32_t %s(%s) { return %s; }' % (define(m), params, expr))
        for field, lo, bits, values in fields:
            f = m + '_' + camel(field)
            out.append('inline constexpr NvKeplerField %s{%d, %d};' % (define(f), lo, bits))
            for vname, value in values:
                out.append('inline constexpr uint32_t %s = 0x%x;' % (define(f + '_' + camel(vname)), value))
    out.append('}  // namespace %s' % ns)
    out.append('')


def qmd_fields(lines, where):
    fields = []
    for line in lines:
        if not re.match(r'\| \d', line):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 4:
            sys.exit('generate_tables.py: %s: bad QMD row: %s' % (where, line))
        bits, word, name, values = cells
        m = re.fullmatch(r'(\d+)(?:\+i\*(\d+))?:(\d+)(?:\+i\*(\d+))?', bits)
        if not m or not re.fullmatch(r'[A-Z0-9_]+', name) or (m.group(2) != m.group(4)):
            sys.exit('generate_tables.py: %s: bad QMD bits: %s' % (where, line))
        hi, lo = int(m.group(1)), int(m.group(3))
        stride = int(m.group(2)) if m.group(2) else 0
        if hi < lo or hi >= 2048 or hi - lo >= 32:
            sys.exit('generate_tables.py: %s: bad QMD range: %s' % (where, line))
        vals = []
        if values:
            for v in values.split(', '):
                vm = re.fullmatch(r'([A-Za-z0-9_]+)=(0x[0-9a-f]+|\d+)', v)
                if not vm:
                    sys.exit('generate_tables.py: %s: bad QMD value %r' % (where, v))
                vals.append((vm.group(1), int(vm.group(2), 0)))
        fields.append((name, lo, hi, stride, vals))
    return fields


def emit_qmd(out, ns, fields):
    names = set()
    out.append('namespace %s {' % ns)
    for name, lo, hi, stride, values in fields:
        n = 'k' + camel(name)
        if n in names:
            sys.exit('generate_tables.py: %s: two fields named %s' % (ns, n))
        names.add(n)
        if stride:
            out.append('constexpr NvKeplerQmdField %s(uint32_t i) { return {static_cast<uint16_t>(%d + i * %d), static_cast<uint16_t>(%d + i * %d)}; }'
                       % (n, lo, stride, hi, stride))
        else:
            out.append('inline constexpr NvKeplerQmdField %s{%d, %d};' % (n, lo, hi))
        for vname, value in values:
            v = n + '_' + camel(vname)
            if v in names:
                sys.exit('generate_tables.py: %s: two values named %s' % (ns, v))
            names.add(v)
            out.append('inline constexpr uint32_t %s = 0x%x;' % (v, value))
    out.append('}  // namespace %s' % ns)
    out.append('')


def method_tables():
    out = [LICENSE, '',
           '// The method constants of the Kepler classes: every method, field and named value of NVE0Kepler.Methods3D.md (KEPLER_A 0xa097,',
           '// KEPLER_B 0xa197) and NVE0Kepler.MethodsOther.md (GPFIFO 0xa06f/0xa16f, KEPLER_COMPUTE_A/B 0xa0c0/0xa1c0, inline-to-memory',
           '// 0xa040/0xa140, KEPLER_DMA_COPY_A 0xa0b5), FERMI_TWOD_A 0x902d (namespace c902d) from NVC0Fermi.MethodsOther.md, with the B',
           '// classes as their base plus the documented differences, and the QMD 00_06 fields of both compute classes.',
           '// Generated by generate_tables.py beside this file; do not edit, generate again.',
           '//',
           '// Method offsets are byte addresses inside the subchannel (the push-buffer header carries offset >> 2); an array method is a',
           '// function of its index. kMethod_Field is the field {lo, bits}; kMethod_Field_Value a named value of it. A QMD field is',
           '// {lo, hi} in bits of the whole 256-byte descriptor (bit 32 * w + b is bit b of word w).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_kepler {', '',
           'struct NvKeplerField {',
           '  uint8_t lo;',
           '  uint8_t bits;',
           '  constexpr uint32_t mask() const { return (bits >= 32 ? 0xffffffffu : ((1u << bits) - 1u)) << lo; }',
           '  constexpr uint32_t place(uint32_t value) const { return (value << lo) & mask(); }',
           '  constexpr uint32_t take(uint32_t word) const { return (word & mask()) >> lo; }',
           '};', '',
           'struct NvKeplerQmdField {',
           '  uint16_t lo;',
           '  uint16_t hi;',
           '};', '',
           'namespace mthd {', '']
    loaded = {}
    total = 0
    for doc, heading, ns, number, base in CLASSES:
        lines = section(read(doc), heading)
        methods = class_methods(lines, ns, loaded[base] if base else None)
        loaded[ns] = methods
        total += len(methods)
        emit_class(out, 'c' + ns if ns[0].isdigit() else ns, number, methods)
    out += ['}  // namespace mthd', '']
    other = read('NVE0Kepler.MethodsOther.md')
    qmd_count = 0
    for heading, ns in QMDS:
        fields = qmd_fields(section(other, heading), ns)
        if not fields or fields[-1][2] < 1000:
            sys.exit('generate_tables.py: %s: QMD table too short' % ns)
        qmd_count += len(fields)
        emit_qmd(out, ns, fields)
    out += ['}  // namespace hardware::nv_kepler', '']
    return '\n'.join(out), total, qmd_count


# NVC0Fermi.TextureHeaders.md: the TIC (TEXHEAD, TEXHEADV2) and TSC (TEXSAMP) words. Kepler uses the Fermi layouts except that word 3 bits
# 30 and 31 (ANISO_CLAMP_AT_MAX_LOD, ANISO_POW2) are reserved (NVE0Kepler.md 11.4), so they are left out of the generated fields.
KEPLER_RESERVED = {('TEXHEAD3', 'ANISO_CLAMP_AT_MAX_LOD'), ('TEXHEAD3', 'ANISO_POW2'),
                   ('TEXHEADV2_3', 'ANISO_CLAMP_AT_MAX_LOD'), ('TEXHEADV2_3', 'ANISO_POW2')}
TEXTURE_WORDS = ['TEXHEAD%d' % i for i in range(8)] + ['TEXHEADV2_%d' % i for i in range(8)] + ['TEXSAMP%d' % i for i in range(8)]


def texture_tables():
    lines = read('NVC0Fermi.TextureHeaders.md')
    out = [LICENSE, '',
           '// The texture header (TIC) and sampler (TSC) words of NVC0Fermi.TextureHeaders.md, which Kepler keeps (NVE0Kepler.md 11.4) except',
           '// for word 3 bits 30 and 31 (ANISO_CLAMP_AT_MAX_LOD, ANISO_POW2), reserved on Kepler and so not generated. kTexhead<n>_<Field>',
           '// is {lo, bits} inside word n; kTexhead<n>_<Field>_<Value> a named value. Generated by generate_tables.py; do not edit.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"', '',
           'namespace hardware::nv_kepler::texhead {', '']
    names = set()
    count = 0
    for word in TEXTURE_WORDS:
        rows = section(lines, '## ' + word)
        fields = 0
        covered = 0
        for line in rows:
            if not re.match(r'\| \d', line):
                continue
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            if len(cells) != 3:
                sys.exit('generate_tables.py: %s: bad texture row: %s' % (word, line))
            bits, name, values = cells
            m = re.fullmatch(r'(\d+)(?::(\d+))?', bits)
            if not m or not re.fullmatch(r'[A-Z0-9_]+', name):
                sys.exit('generate_tables.py: %s: bad texture field: %s' % (word, line))
            hi = int(m.group(1))
            lo = int(m.group(2)) if m.group(2) is not None else hi
            if hi < lo or hi > 31:
                sys.exit('generate_tables.py: %s: bad bit range %s' % (word, name))
            mask = ((1 << (hi - lo + 1)) - 1) << lo
            if covered & mask:
                sys.exit('generate_tables.py: %s: %s overlaps another field' % (word, name))
            covered |= mask
            if (word, name) in KEPLER_RESERVED:
                continue
            n = 'k' + camel(word) + '_' + camel(name)
            if n in names:
                sys.exit('generate_tables.py: two texture fields named %s' % n)
            names.add(n)
            out.append('inline constexpr NvKeplerField %s{%d, %d};' % (n, lo, hi - lo + 1))
            fields += 1
            if values:
                for v in values.split(', '):
                    vm = re.fullmatch(r'([A-Za-z0-9_]+)=(0x[0-9a-f]+|\d+)', v)
                    if not vm:
                        sys.exit('generate_tables.py: %s: bad texture value %r' % (word, v))
                    vn = n + '_' + camel(vm.group(1))
                    if vn in names:
                        sys.exit('generate_tables.py: two texture values named %s' % vn)
                    names.add(vn)
                    out.append('inline constexpr uint32_t %s = 0x%x;' % (vn, int(vm.group(2), 0)))
        if fields == 0:
            sys.exit('generate_tables.py: %s: no fields' % word)
        count += fields
    out += ['', '}  // namespace hardware::nv_kepler::texhead', '']
    return '\n'.join(out), count


def write(name, text):
    path = os.path.join(here, name)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


def main():
    gr, init_rows, ctx_rows = gr_tables()
    write('NvKeplerGrTables.hpp', gr)
    pci, devices, subsystems = pci_tables()
    write('NvKeplerPciIds.hpp', pci)
    print('NvKeplerGrTables.hpp: %d init/BLCG rows, %d context rows' % (init_rows, ctx_rows))
    print('NvKeplerPciIds.hpp: %d device IDs, %d subsystem names' % (devices, subsystems))
    methods, methods_total, qmd_total = method_tables()
    write('NvKeplerMethods.hpp', methods)
    print('NvKeplerMethods.hpp: %d class methods, %d QMD fields' % (methods_total, qmd_total))
    texture, texture_fields = texture_tables()
    write('NvKeplerTextureHeaders.hpp', texture)
    print('NvKeplerTextureHeaders.hpp: %d texture header and sampler fields' % texture_fields)
    return 0


if __name__ == '__main__':
    sys.exit(main())
