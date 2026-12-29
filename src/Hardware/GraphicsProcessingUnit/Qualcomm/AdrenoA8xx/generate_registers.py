#!/usr/bin/env python3
# Writes AdrenoA8xxRegisters.hpp and AdrenoA8xxTables.hpp from the companions of docs/Hardware/Qualcomm/AdrenoA8xx.md:
#   AdrenoA8xx.Registers.md, AdrenoA8xx.StateRegisters.md (offsets, arrays, fields) and AdrenoA8xx.Catalog.md (CP protection tables, non-context
#   register lists and which list each chip uses). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/generate_registers.py
# The script checks the row counts it finds and every encoded protect value against the encoding of the main document (section 7, "CP
# protection"), so a document edit it does not understand fails here instead of silently dropping rows.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Qualcomm')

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


def pascal(name):
    name = name.replace('[i]', '').replace('.', '_')
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


ROW = re.compile(r'^\| (0x[0-9a-f]+)(?: \+ i\*(0x[0-9a-f]+), i<(\d+))? \| ([A-Za-z0-9_\[\].]+) \| (\d+) \| [^|]* \| (.*) \|$')
FIELD = re.compile(r'`(\d+)(?::(\d+))?` (\w+)')

# Registers the database lists twice (two variants of one name). The main document (section 5, "GMU and GMU always-on") names the A8xx
# offset; the other row is an older layout's.
RESOLVE = {
    'GMU_CX_GMU_POWER_COUNTER_ENABLE': 0x1fc10,
    'GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L': 0x1fca0,
    'GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H': 0x1fca1,
    'GMU_GENERAL_0': 0x1f9c0,
    'GMU_GENERAL_1': 0x1f9c1,
    'GMU_GENERAL_6': 0x1f9c6,
    'GMU_GENERAL_7': 0x1f9c7,
}


def parse_registers(path, region_of_heading):
    rows = []
    region = None
    for line in open(path).read().splitlines():
        if line.startswith('### '):
            region = region_of_heading(line[4:].strip())
            continue
        if line.startswith('#### '):
            region = None
            continue
        m = ROW.match(line)
        if not m or region is None:
            continue
        offset = int(m.group(1), 16)
        stride = int(m.group(2), 16) if m.group(2) else 0
        count = int(m.group(3)) if m.group(3) else 0
        name = m.group(4)
        fields = []
        for f in FIELD.finditer(m.group(6)):
            hi = int(f.group(1))
            lo = int(f.group(2)) if f.group(2) else hi
            fields.append((f.group(3), lo, hi - lo + 1))
        rows.append(dict(region=region, offset=offset, stride=stride, count=count, name=name, bits=int(m.group(5)), fields=fields))
    return rows


def gpu_regions(heading):
    if heading.startswith('0x'):
        return 'gpu'
    if heading.startswith('CX_MISC'):
        return 'cx_misc'
    if heading.startswith('CX_DBGC (A6xx'):
        return 'cx_dbgc'
    if heading.startswith('CX_DBGC (`cx_dbgc` region, A8xx'):
        return 'cx_dbgc_a8xx'
    if heading.startswith('RSCC'):
        return 'rscc'
    if heading.startswith('Shared'):
        return None
    raise SystemExit('unknown heading: ' + heading)


def state_regions(heading):
    if heading.startswith('0x'):
        return 'gpu'
    if heading.startswith('Shared'):
        return None
    raise SystemExit('unknown heading: ' + heading)


def shared_layouts(path):
    layouts = {}
    current = None
    for line in open(path).read().splitlines():
        if line.startswith('#### '):
            current = line[5:].strip()
            layouts[current] = []
            continue
        if line.startswith('### ') or line.startswith('## '):
            current = None
            continue
        m = re.match(r'^\| (\d+)(?::(\d+))? \| (\w+)', line)
        if m and current:
            hi = int(m.group(1))
            lo = int(m.group(2)) if m.group(2) else hi
            layouts[current].append((m.group(3), lo, hi - lo + 1))
    return layouts


regs = parse_registers(os.path.join(docs, 'AdrenoA8xx.Registers.md'), gpu_regions)
state = parse_registers(os.path.join(docs, 'AdrenoA8xx.StateRegisters.md'), state_regions)
assert len(regs) == 680, len(regs)
assert len(state) == 632, len(state)
layouts = shared_layouts(os.path.join(docs, 'AdrenoA8xx.Registers.md'))
state_layouts = shared_layouts(os.path.join(docs, 'AdrenoA8xx.StateRegisters.md'))
assert set(state_layouts) == {'a6xx_a2d_blt_cntl', 'a6xx_gs_param_0', 'a6xx_pc_cntl', 'a6xx_pc_xs_cntl', 'a6xx_programmable_msaa_pos',
                              'a6xx_sp_xs_cntl_0', 'a6xx_sp_xs_config', 'a6xx_vpc_xs_cntl', 'a8xx_bin_cntl'}, state_layouts.keys()
assert len(state_layouts['a8xx_bin_cntl']) == 5 and len(state_layouts['a6xx_vpc_xs_cntl']) == 4 and len(state_layouts['a6xx_pc_xs_cntl']) == 7
assert set(layouts) == {'A6XX_RBBM_INT_0_MASK', 'A8XX_CP_GLOBAL_INT_MASK', 'a8xx_aperture_cntl'}, layouts.keys()
assert len(layouts['A6XX_RBBM_INT_0_MASK']) == 29 and len(layouts['A8XX_CP_GLOBAL_INT_MASK']) == 14 and len(layouts['a8xx_aperture_cntl']) == 5

# Resolve the duplicated GMU rows and drop the A6xx-layout CX_DBGC row that the A8xx layout replaces.
gpu = []
seen = {}
for r in regs + state:
    if r['region'] == 'cx_dbgc_a8xx':
        continue
    key = (r['region'], r['name'])
    if r['name'] in RESOLVE and r['region'] == 'gpu':
        if r['offset'] != RESOLVE[r['name']]:
            continue
    if key in seen:
        raise SystemExit('duplicate register %s at 0x%x and 0x%x' % (r['name'], seen[key], r['offset']))
    seen[key] = r['offset']
    gpu.append(r)
for name, offset in RESOLVE.items():
    assert seen.get(('gpu', name)) == offset, name
cx_dbgc_a8xx = [r for r in regs if r['region'] == 'cx_dbgc_a8xx']
assert len(cx_dbgc_a8xx) == 1 and cx_dbgc_a8xx[0]['name'] == 'CFG_DBGBUS_SEL_A'

PREFIX = {'gpu': '', 'cx_misc': 'CxMisc_', 'cx_dbgc': 'CxDbgc', 'rscc': 'Rscc_'}
NAMESPACE = {'gpu': 'gpu', 'cx_misc': 'cx_misc', 'cx_dbgc': 'cx_dbgc', 'rscc': 'rscc'}


def emit_register(out, r, names):
    pn = pascal(r['name'])
    if pn in names:
        raise SystemExit('name clash after conversion: %s' % r['name'])
    names.add(pn)
    if r['count']:
        out.append('inline constexpr RegArray k%s{0x%05x, 0x%x, %d};   // %s' % (pn, r['offset'], r['stride'], r['count'], r['name']))
    else:
        width = '' if r['bits'] == 32 else '   // %d-bit, low word first' % r['bits']
        out.append('inline constexpr uint32_t k%s = 0x%05x;%s' % (pn, r['offset'], width))
    fnames = set()
    for fname, shift, bits in r['fields']:
        if bits >= 32 and shift == 0:
            continue
        fn = pascal(fname)
        if fn in fnames:
            # The database gives some fields per descriptor flavour; the first one wins (the others share the bits).
            continue
        fnames.add(fn)
        out.append('inline constexpr Field k%s_%s{%d, %d};' % (pn, fn, shift, bits))


out = [LICENSE, '',
       '// The registers of the Adreno A8xx: every register of docs/Hardware/Qualcomm/AdrenoA8xx.Registers.md and AdrenoA8xx.StateRegisters.md, with',
       '// the fields of the non-context registers and the shared bit layouts. Generated by generate_registers.py beside this file: change the',
       '// documents and generate again; do not edit this file.',
       '//',
       '// Offsets are 32-bit words from the GPU register base (the GMU registers too: AdrenoA8xx.md section 4 gives the arithmetic for the GMU window),',
       '// except CX_MISC (from `cx_mem`), CX_DBGC (from its own region) and RSCC (from GPU base + 0x50000 bytes). A 64-bit register is two words, low',
       '// first. Arrays are RegArray{first, stride, count}.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::adreno_a8xx::reg {', '',
       'using Field = driver::RegisterField;', '',
       'struct RegArray {', '  uint32_t first, stride, count;',
       '  // The offset of element i; callers keep i below count (the bounds are checked where an index comes from input).',
       '  constexpr uint32_t at(uint32_t i) const { return first + i * stride; }', '};', '']
counts = {}
for region in ('gpu', 'cx_misc', 'cx_dbgc', 'rscc'):
    rows = [r for r in gpu if r['region'] == region]
    counts[region] = len(rows)
    out.append('namespace %s {' % NAMESPACE[region])
    names = set()
    if region == 'cx_dbgc':
        out.append('// CFG_DBGBUS_SEL_A has the A8xx layout (PING_BLK_SEL in bits 27:16); the other CX_DBGC registers keep the A6xx layout.')
        r = dict(cx_dbgc_a8xx[0])
        r['region'] = 'cx_dbgc'
        rows = [r] + [x for x in rows if x['name'] != 'CFG_DBGBUS_SEL_A']
    for r in rows:
        emit_register(out, r, names)
    out.append('}  // namespace %s' % NAMESPACE[region])
    out.append('')
assert counts == {'gpu': 1251, 'cx_misc': 7, 'cx_dbgc': 22, 'rscc': 24}, counts

LAYOUT_NAME = {'A6XX_RBBM_INT_0_MASK': 'RbbmInt', 'A8XX_CP_GLOBAL_INT_MASK': 'CpGlobalInt', 'a8xx_aperture_cntl': 'Aperture'}
out.append('// The shared bit layouts: RBBM_INT_0_MASK / _STATUS / INT_CLEAR_CMD, CP_INTERRUPT_STATUS_GLOBAL / _MASK_GLOBAL, CP_APERTURE_CNTL_*.')
for layout, fields in layouts.items():
    for fname, shift, bits in fields:
        if bits == 1:
            out.append('inline constexpr uint32_t k%s%s = 1u << %d;' % (LAYOUT_NAME[layout], pascal(fname), shift))
        else:
            out.append('inline constexpr Field k%s%s{%d, %d};' % (LAYOUT_NAME[layout], pascal(fname), shift, bits))
out.append('')

# The shared bit layouts of the state registers (StateRegisters companion, "Shared bit layouts"): the registers that use one name it in their
# row ("layout `a8xx_bin_cntl`"), and their own fields above are only the extra ones.
STATE_LAYOUT_NAME = {'a6xx_a2d_blt_cntl': 'A2dBltCntl', 'a6xx_gs_param_0': 'GsParam0', 'a6xx_pc_cntl': 'PcCntlLayout',
                     'a6xx_pc_xs_cntl': 'PcXsCntl', 'a6xx_programmable_msaa_pos': 'MsaaPos', 'a6xx_sp_xs_cntl_0': 'SpXsCntl0',
                     'a6xx_sp_xs_config': 'SpXsConfig', 'a6xx_vpc_xs_cntl': 'VpcXsCntl', 'a8xx_bin_cntl': 'BinCntl'}
out.append('// The shared bit layouts of the state registers: BinCntl (GRAS_SC_BIN_CNTL, RB_CNTL), VpcXsCntl (VPC_VS_CNTL, ...), PcXsCntl (PC_VS_CNTL,')
out.append('// ...), PcCntlLayout (PC_CNTL, VPC_PC_CNTL), SpXsCntl0, SpXsConfig, A2dBltCntl, GsParam0, MsaaPos.')
for layout, fields in state_layouts.items():
    for fname, shift, bits in fields:
        out.append('inline constexpr Field k%s_%s{%d, %d};' % (STATE_LAYOUT_NAME[layout], pascal(fname), shift, bits))
out.append('')

# A name table of the GPU registers (not arrays) for dumps and for the register model of the tests.
plain = sorted((r['offset'], r['name'], r['bits']) for r in gpu if r['region'] == 'gpu' and not r['count'])
out.append('struct RegisterName {')
out.append('  uint32_t offset;')
out.append('  uint8_t bits;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr RegisterName kRegisterNames[] = {')
for offset, name, bits in plain:
    out.append('    {0x%05x, %d, "%s"},' % (offset, bits, name))
out.append('};')
out.append('inline constexpr uint32_t kRegisterNameCount = sizeof(kRegisterNames) / sizeof(kRegisterNames[0]);')
out.append('static_assert(kRegisterNameCount == %d);' % len(plain))
out.append('')
out.append('}  // namespace hardware::adreno_a8xx::reg')
out.append('')
open(os.path.join(here, 'AdrenoA8xxRegisters.hpp'), 'w').write('\n'.join(out))

# ---------------------------------------------------------------- Catalog companion
catalog = open(os.path.join(docs, 'AdrenoA8xx.Catalog.md')).read().splitlines()
sections = {}
current = None
for line in catalog:
    if line.startswith('## '):
        current = line[3:].strip()
        sections[current] = []
        continue
    if current and line.startswith('| ') and not line.startswith('|---'):
        sections[current].append([c.strip() for c in line.strip('|').split('|')])

PIPES = {'NONE': 0, 'BR': 1, 'BV': 2, 'LPAC': 3, 'AQE0': 4, 'AQE1': 5, 'DDE_BR': 6, 'DDE_BV': 7}
protect = {}
nonctxt = {}
for name, rows in sections.items():
    if name.endswith('_protect'):
        body = rows[1:]
        entries = []
        for i, row in enumerate(body):
            index, mode, first, last, count, value = row
            assert int(index) == i, (name, row)
            first, last, count, value = int(first, 16), int(last, 16), int(count), int(value, 16)
            assert last - first + 1 == count, (name, row)
            reads = mode.startswith('read+write')
            assert reads or mode.startswith('write-protect'), (name, row)
            encoded = (first & 0x3ffff) | (((count - 1) & 0x3fff) << 18) | (0x80000000 if reads else 0)
            assert encoded == value, (name, row, hex(encoded))
            entries.append(value)
        protect[name] = entries
    elif name.endswith('_nonctxt_regs'):
        body = rows[1:]
        entries = []
        for row in body:
            offset, reg_name, value, pipes = row
            mask = 0
            for p in pipes.split('+'):
                mask |= 1 << PIPES[p]
            entries.append((int(offset, 16), reg_name, int(value, 16), mask))
        nonctxt[name] = entries
assert {k: len(v) for k, v in protect.items()} == {'a830_protect': 48, 'x285_protect': 52, 'a840_protect': 54, 'a810_protect': 47,
                                                   'a850_protect': 57}, {k: len(v) for k, v in protect.items()}
assert {k: len(v) for k, v in nonctxt.items()} == {'a830_nonctxt_regs': 40, 'x285_nonctxt_regs': 39, 'a840_nonctxt_regs': 50,
                                                   'a810_nonctxt_regs': 39, 'a845_nonctxt_regs': 55, 'a850_nonctxt_regs': 55}, \
    {k: len(v) for k, v in nonctxt.items()}

chips = []
for row in sections['Which list each chip uses'][1:]:
    chip_id, family, prot, nc, pwrup, ifpc, dyn, gbif = row
    assert prot in protect and nc in nonctxt, row
    chips.append((int(chip_id, 16), family, prot, nc, pwrup, ifpc, dyn, gbif))
assert len(chips) == 7, len(chips)

t = [LICENSE, '',
     '// The per-chip lists of docs/Hardware/Qualcomm/AdrenoA8xx.Catalog.md that this unit programs itself: the CP protection tables (encoded) and the',
     '// non-context register lists with the pipe apertures each value goes through. The power-up, IFPC, dynamic and GBIF lists of the same companion',
     '// are the AdrenoGmu unit\'s (AdrenoGmuTables.hpp) and are not repeated here. Generated by generate_registers.py beside this file: do not edit.',
     '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '',
     'namespace hardware::adreno_a8xx::tables {', '',
     '// Pipe bits of NonContextEntry::pipes: bit (1 << pipe id) with the pipe ids of AdrenoA8xx.md section 3 (NONE 0, BR 1, BV 2, LPAC 3, AQE0 4,',
     '// AQE1 5, DDE_BR 6, DDE_BV 7). NONE means "with the aperture cleared".',
     'struct NonContextEntry {', '  uint32_t offset;', '  uint32_t value;', '  uint8_t pipes;', '  const char* name;', '};',
     'struct ProtectTable {', '  const char* name;', '  ArrayView<const uint32_t> entries;', '};',
     'struct NonContextList {', '  const char* name;', '  ArrayView<const NonContextEntry> entries;', '};', '']
for name, entries in protect.items():
    ident = pascal(name)
    t.append('inline constexpr uint32_t k%sEntries[] = {' % ident)
    for i in range(0, len(entries), 8):
        t.append('    ' + ' '.join('0x%08x,' % v for v in entries[i:i + 8]))
    t.append('};')
    t.append('inline constexpr ProtectTable k%s = {"%s", k%sEntries};' % (ident, name, ident))
t.append('')
for name, entries in nonctxt.items():
    ident = pascal(name)
    t.append('inline constexpr NonContextEntry k%sEntries[] = {' % ident)
    for offset, reg_name, value, mask in entries:
        t.append('    {0x%05x, 0x%08x, 0x%02x, "%s"},' % (offset, value, mask, reg_name))
    t.append('};')
    t.append('inline constexpr NonContextList k%s = {"%s", k%sEntries};' % (ident, name, ident))
t.append('')
t.append('// Which lists each chip of the Linux catalog uses ("Which list each chip uses"); the last four columns name AdrenoGmu lists.')
t.append('struct ChipLists {')
t.append('  uint32_t chip_id;')
t.append('  bool gen2;')
t.append('  const ProtectTable* protect;')
t.append('  const NonContextList* non_context;')
t.append('  const char* power_up;')
t.append('  const char* ifpc;')
t.append('  const char* dynamic;')
t.append('  const char* gbif;')
t.append('};')
t.append('inline constexpr ChipLists kChipLists[] = {')
for chip_id, family, prot, nc, pwrup, ifpc, dyn, gbif in chips:
    t.append('    {0x%08x, %s, &k%s, &k%s, "%s", "%s", "%s", "%s"},' % (chip_id, 'true' if family.endswith('GEN2') else 'false', pascal(prot),
                                                                       pascal(nc), pwrup, ifpc, dyn, gbif))
t.append('};')
t.append('')
t.append('}  // namespace hardware::adreno_a8xx::tables')
t.append('')
open(os.path.join(here, 'AdrenoA8xxTables.hpp'), 'w').write('\n'.join(t))
print('AdrenoA8xxRegisters.hpp: %d GPU, %d CX_MISC, %d CX_DBGC, %d RSCC registers; AdrenoA8xxTables.hpp: %d protect tables, %d non-context lists'
      % (counts['gpu'], counts['cx_misc'], counts['cx_dbgc'], counts['rscc'], len(protect), len(nonctxt)))
