#!/usr/bin/env python3
# Writes AmdNavi3xRegisters.hpp from docs/Hardware/AMD/Navi3x.KernelRegisters.md and AmdNavi3xTables.hpp from
# docs/Hardware/AMD/Navi3x.GoldenRegisters.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi3x/generate_registers.py
# The two headers are generated so that they cannot drift from the documents: change a document and generate again; never edit them.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
kernel_md = open(os.path.join(repo, 'docs/Hardware/AMD/Navi3x.KernelRegisters.md')).read()
golden_md = open(os.path.join(repo, 'docs/Hardware/AMD/Navi3x.GoldenRegisters.md')).read()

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

# Section heading (start of the text after "## ") -> namespace. Every section of the companion must be named here.
SECTIONS = [
    ('Graphics core (GC 11.0.0 header', 'gc'),
    ('Graphics core, Navi 32 only', 'gc_11_0_3'),
    ('Graphics core, GFX11.5 only', 'gc_11_5_0'),
    ('MMHUB 3.0.0', 'mmhub_3_0_0'),
    ('MMHUB 3.0.1', 'mmhub_3_0_1'),
    ('MMHUB 3.0.2', 'mmhub_3_0_2'),
    ('MMHUB 3.3.0', 'mmhub_3_3_0'),
    ('ATHUB 3.0.0', 'athub_3_0_0'),
    ('OSSSYS 6.0.0', 'osssys_6_0_0'),
    ('OSSSYS 6.1.0', 'osssys_6_1_0'),
    ('NBIO 4.3.0', 'nbio_4_3_0'),
    ('NBIO 7.7.0', 'nbio_7_7_0'),
    ('NBIO 7.11.0', 'nbio_7_11_0'),
    ('HDP 6.0.0', 'hdp_6_0_0'),
    ('LSDMA 6.0.0', 'lsdma_6_0_0'),
]


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


def parse_fields(text):
    out = []
    if text.strip() == '(no named fields)':
        return out
    for part in text.split(';'):
        part = part.strip()
        m = re.match(r'`(\w+)` \[(\d+)(?::(\d+))?\]$', part)
        assert m, part
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        out.append((m.group(1), lo, hi - lo + 1))
    return out


sections = {}   # namespace -> list of (name, seg, index, fields)
order = []
current = None
for line in kernel_md.splitlines():
    if line.startswith('## '):
        title = line[3:].strip()
        current = None
        for prefix, ns in SECTIONS:
            if title.startswith(prefix):
                current = ns
        assert current, title
        sections[current] = []
        order.append(current)
        continue
    m = re.match(r'\| (\w+) \| (\d) \| (0x[0-9A-F]+) \| [^|]* \| (.*) \|$', line)
    if m and current:
        sections[current].append((m.group(1), int(m.group(2)), int(m.group(3), 16), parse_fields(m.group(4))))
assert [ns for _, ns in SECTIONS] == order, order

# Registers the main document uses but the companion does not list (GRBM_CNTL, DB_RING_CONTROL: 7.3 step 9) or that a golden table names
# without an index (CC_GC_SHADER_RATE_CONFIG, CC_GC_EDC_CONFIG: the 11.0.3 RLC RAM table). Their segment and index (the same in the
# 11.0.0, 11.0.3 and 11.5.0 headers) were taken from the Linux register headers to settle what the documents leave open; the status file
# lists them as a gap and asks for them to be added to Navi3x.KernelRegisters.md.
SUPPLEMENT = [('GRBM_CNTL', 0, 0x0DA0, [('READ_TIMEOUT', 0, 8)]), ('DB_RING_CONTROL', 0, 0x13BB, [('COUNTER_CONTROL', 0, 2)]),
              ('CC_GC_SHADER_RATE_CONFIG', 0, 0x10BC, []), ('CC_GC_EDC_CONFIG', 0, 0x1E38, [])]
for entry in SUPPLEMENT:
    assert all(entry[0] != r[0] for r in sections['gc']), entry
    sections['gc'].append(entry)

# NBIO 4.3: the doorbell aperture enable of 7.2 step 4 (the companion lists it for NBIO 7.7 and 7.11 only) and the field 15.5 step 6
# sets in PCIE_LC_RXRECOVER_RXSTANDBY_CNTL (the companion lists the register without fields). Taken from the Linux NBIO 4.3 headers,
# listed as a gap in the status file.
NBIO43_SUPPLEMENT = [('RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN', 2, 0x00C0, [('BIF_DOORBELL_APER_EN', 0, 1)])]
for entry in NBIO43_SUPPLEMENT:
    assert all(entry[0] != r[0] for r in sections['nbio_4_3_0']), entry
    sections['nbio_4_3_0'].append(entry)
NBIO43_FIELDS = {'PCIE_LC_RXRECOVER_RXSTANDBY_CNTL': [('LC_RX_L0S_STANDBY_EN', 16, 1)]}
for i, (name, seg, index, fields) in enumerate(sections['nbio_4_3_0']):
    if name in NBIO43_FIELDS:
        assert not fields, name
        sections['nbio_4_3_0'][i] = (name, seg, index, NBIO43_FIELDS.pop(name))
assert not NBIO43_FIELDS, NBIO43_FIELDS

regs_by_ns = {}
for ns in order:
    seen = {}
    for name, seg, index, fields in sections[ns]:
        # A register listed twice in one section must agree with itself.
        if name in seen:
            assert seen[name][:2] == (seg, index), (ns, name)
            continue
        seen[name] = (seg, index, fields)
    regs_by_ns[ns] = seen

out = [LICENSE, '',
       '// The registers a kernel driver programs on GC 11 / 11.5 / 11.7 parts and the system blocks around them: every register and field of',
       '// docs/Hardware/AMD/Navi3x.KernelRegisters.md. Generated by generate_registers.py beside this file from that table; do not edit.',
       '//',
       '// A register is a struct with its location (`kRegister`: segment and dword index inside the segment, as the headers give them) and',
       '// one `RegisterField` per named field. The MMIO byte address is (segment base + index) * 4, with the segment bases of the block taken',
       '// from IP discovery (GC: 0x1260 and 0xA000). Three GC headers exist (11.0.0 for 11.0.0/1/2/4, 11.0.3 for Navi 32, 11.5.0 for GFX11.5',
       '// and 11.7): a GC register struct also has `at(header)`, which gives the index of the header in hand (the 11.0.3 and 11.5.0 sections',
       '// list the registers whose index or fields differ; a register they do not list keeps its 11.0.0 index).',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/Driver/RegisterSpace.hpp"',
       '',
       'namespace hardware::amd_navi3x::reg {',
       '',
       'using Field = driver::RegisterField;',
       '',
       '// Where a register is: the segment of its block and the dword index inside it.',
       'struct Reg {',
       '  uint8_t segment;',
       '  uint32_t index;',
       '  constexpr bool operator==(const Reg& other) const { return segment == other.segment && index == other.index; }',
       '};',
       '',
       '// Which GC register header describes the chip (Navi3x.md section 5).',
       'enum class GcHeader : uint8_t { Gc1100, Gc1103, Gc1150 };',
       '',
       '// The GC segment bases (dwords) on every chip of this document (section 5), and the dword address of a GC register.',
       'inline constexpr uint32_t kGcSegmentBase[2] = {0x1260, 0xA000};',
       'constexpr uint32_t gc_dword(Reg r) { return kGcSegmentBase[r.segment & 1] + r.index; }',
       'constexpr uint32_t gc_byte(Reg r) { return gc_dword(r) * 4; }',
       '']

total_regs = 0
for ns in order:
    out.append('// ' + '-' * 70 + ' ' + ns)
    out.append('namespace %s {' % ns)
    for name, (seg, index, fields) in regs_by_ns[ns].items():
        total_regs += 1
        sname = pascal(name)
        out.append('struct %s {' % sname)
        out.append('  static constexpr Reg kRegister{%d, 0x%04X};' % (seg, index))
        if ns == 'gc':
            r1103 = regs_by_ns['gc_11_0_3'].get(name, (seg, index))
            r1150 = regs_by_ns['gc_11_5_0'].get(name, (seg, index))
            out.append('  static constexpr Reg at(GcHeader header) {')
            out.append('    return header == GcHeader::Gc1103 ? Reg{%d, 0x%04X} : header == GcHeader::Gc1150 ? Reg{%d, 0x%04X} : kRegister;' %
                       (r1103[0], r1103[1], r1150[0], r1150[1]))
            out.append('  }')
        names = set()
        for fname, lo, bits in fields:
            if fname.startswith('RESERVED'):
                continue
            fn = 'k' + pascal(fname)
            assert fn not in names and fn != 'kRegister', (name, fname)
            names.add(fn)
            out.append('  static constexpr Field %s{%d, %d};' % (fn, lo, bits))
        out.append('};')
    # Registers only in a per-chip GC section get an `at()` too, so that code can use the same form; their own index is the answer.
    out.append('}  // namespace %s' % ns)
    out.append('')

# GC registers present only in the 11.0.3 or 11.5.0 header: give them a gc-namespace struct as well, so code can always say gc::X::at().
only = []
for ns in ('gc_11_0_3', 'gc_11_5_0'):
    for name in regs_by_ns[ns]:
        if name not in regs_by_ns['gc'] and name not in only:
            only.append(name)
out.append('// GC registers that the 11.0.0 header does not list: their index under each header (0xFFFFFFFF where that header has none).')
out.append('namespace gc {')
for name in only:
    def loc(ns):
        r = regs_by_ns[ns].get(name)
        return r if r else (0, 0xFFFFFFFF)
    a, b = loc('gc_11_0_3'), loc('gc_11_5_0')
    out.append('struct %s {' % pascal(name))
    out.append('  static constexpr Reg at(GcHeader header) {')
    out.append('    return header == GcHeader::Gc1103 ? Reg{%d, 0x%X} : header == GcHeader::Gc1150 ? Reg{%d, 0x%X} : Reg{0, 0xFFFFFFFF};' %
               (a[0], a[1], b[0], b[1]))
    out.append('  }')
    out.append('};')
out.append('}  // namespace gc')
out.append('')
out.append('inline constexpr uint32_t kGeneratedRegisterCount = %d;' % total_regs)
out.append('')
out.append('}  // namespace hardware::amd_navi3x::reg')
out.append('')
open(os.path.join(root, 'AmdNavi3xRegisters.hpp'), 'w').write('\n'.join(out))

# ------------------------------------------------------------------------------------------------------------------ golden tables
# Locations the companion gives in prose (registers that are not in the 11.0.0 header).
PROSE = {'CGTT_WD_CLK_CTRL': (1, 0x5086), 'SDMA0_UCODE_SELFLOAD_CONTROL': (1, 0x5882), 'SDMA1_UCODE_SELFLOAD_CONTROL': (1, 0x58A2),
         'CPG_PSP_DEBUG': (1, 0x5C10), 'CPC_PSP_DEBUG': (1, 0x5C11)}


UNLOCATED = set()
UNKNOWN = (0, 0xFFFFFFFF)


def locate(name, header):
    for ns in ({'1100': ['gc'], '1103': ['gc_11_0_3', 'gc'], '1150': ['gc_11_5_0', 'gc']}[header]):
        if name in regs_by_ns[ns]:
            s, i, _ = regs_by_ns[ns][name]
            return s, i
    if name in PROSE:
        return PROSE[name]
    for ns in ('gc_11_0_3', 'gc_11_5_0'):
        if name in regs_by_ns[ns]:
            s, i, _ = regs_by_ns[ns][name]
            return s, i
    if name in UNLOCATED:
        return UNKNOWN
    raise AssertionError('unknown register ' + name)


golden = {}
rlc = {}
extents = []
defaults = []
cur = None
for line in golden_md.splitlines():
    if line.startswith('### '):
        cur = line[4:].split(':')[0].strip()
        continue
    if line.startswith('## Default context state'):
        cur = 'csb'
        continue
    m = re.match(r'\| (\w+) \| (0x[0-9a-fA-F]+) \| (0x[0-9a-fA-F]+) \|$', line)
    if m and cur and cur.startswith('golden_settings'):
        golden.setdefault(cur, []).append((m.group(1), int(m.group(2), 16), int(m.group(3), 16)))
        continue
    m = re.match(r'\| (\d+) \| (\w+) \| (0x[0-9a-fA-F]+)[^|]* \| (0x[0-9a-fA-F]+) \|$', line)
    if m and cur and cur.startswith('imu_rlc_ram'):
        rlc.setdefault(cur, []).append((int(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)))
        continue
    m = re.match(r'\| (\d+) \| (\w+) \| (0x[0-9A-F]+) \| (\d+) \|$', line)
    if m and cur == 'csb':
        extents.append((m.group(2), int(m.group(3), 16), int(m.group(4))))
        continue
    m = re.match(r'\| (0x[0-9A-F]+) \| (\w+) \| (0x[0-9A-F]+) \|$', line)
    if m and cur == 'csb':
        defaults.append((int(m.group(1), 16), m.group(2), int(m.group(3), 16)))

assert set(golden) == {'golden_settings_gc_11_0', 'golden_settings_gc_11_0_1'}, golden.keys()
assert {k: len(v) for k, v in rlc.items()} == {'imu_rlc_ram_golden_11': 67, 'imu_rlc_ram_golden_11_0_2': 65, 'imu_rlc_ram_golden_11_0_3': 74}
assert len(extents) == 7 and sum(e[2] for e in extents) == 934, extents
for k, v in rlc.items():
    assert [e[0] for e in v] == list(range(len(v))), k

t = [LICENSE, '',
     '// The golden register lists, the IMU RLC RAM tables and the default context state of docs/Hardware/AMD/Navi3x.GoldenRegisters.md.',
     '// Generated by generate_registers.py beside this file from that document; do not edit.',
     '#pragma once',
     '#include <stdint.h>',
     '#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"',
     '',
     'namespace hardware::amd_navi3x::tables {',
     '',
     '// A golden setting: new = (old & ~mask) | (value & mask); a mask of 0xFFFFFFFF writes the value directly (16.1). The GC location is',
     '// given per register header (11.0.0, 11.0.3, 11.5.0).',
     'struct Golden {',
     '  reg::Reg at[3];',
     '  uint32_t mask, value;',
     '  const char* name;',
     '};',
     '']
for key in ('golden_settings_gc_11_0', 'golden_settings_gc_11_0_1'):
    cname = 'kGolden' + pascal(key.replace('golden_settings_', ''))
    t.append('inline constexpr Golden %s[] = {' % cname)
    for name, mask, value in golden[key]:
        locs = [locate(name, h) for h in ('1100', '1103', '1150')]
        t.append('    {{%s}, 0x%08X, 0x%08X, "%s"},' % (', '.join('{%d, 0x%04X}' % l for l in locs), mask, value, name))
    t.append('};')
t.append('')
unknown_count = {}
t += ['// One entry of an IMU RLC RAM table (8.5): the register (11.0.0 header for 11.0.0 and 11.0.2, 11.0.3 header for 11.0.3), the value, the',
      '// address flags ORed into ADDR_LOW, and which of the four run-time values replaces the value.',
      'enum class RlcRamValue : uint8_t { Fixed, AgpBase, AgpTop, FbLocationBase, FbLocationTop };',
      'struct RlcRamEntry {',
      '  reg::Reg location;',
      '  uint32_t value, flags;',
      '  RlcRamValue runtime;',
      '  const char* name;',
      '};',
      ]
RUNTIME = {'GCMC_VM_AGP_BASE': 'AgpBase', 'GCMC_VM_AGP_TOP': 'AgpTop', 'GCMC_VM_FB_LOCATION_BASE': 'FbLocationBase',
           'GCMC_VM_FB_LOCATION_TOP': 'FbLocationTop'}
for key, header in (('imu_rlc_ram_golden_11', '1100'), ('imu_rlc_ram_golden_11_0_2', '1100'), ('imu_rlc_ram_golden_11_0_3', '1103')):
    cname = 'kRlcRam' + {'imu_rlc_ram_golden_11': 'Gc1100', 'imu_rlc_ram_golden_11_0_2': 'Gc1102', 'imu_rlc_ram_golden_11_0_3': 'Gc1103'}[key]
    t.append('inline constexpr RlcRamEntry %s[] = {' % cname)
    runtime_seen = 0
    for _, name, value, flags in rlc[key]:
        s, i = locate(name, header)
        rt = RUNTIME.get(name, 'Fixed')
        runtime_seen += rt != 'Fixed'
        t.append('    {{%d, 0x%04X}, 0x%08X, 0x%08X, RlcRamValue::%s, "%s"},' % (s, i, value, flags, rt, name))
        unknown_count[key] = unknown_count.get(key, 0) + ((s, i) == UNKNOWN)
    assert runtime_seen == 4, (key, runtime_seen)
    t.append('};')
assert unknown_count == {'imu_rlc_ram_golden_11': 0, 'imu_rlc_ram_golden_11_0_2': 0, 'imu_rlc_ram_golden_11_0_3': 0}, unknown_count
t.append('')
t += ['// The clear-state extents (11.2): first context register byte address and count; every register is 0 except the defaults below.',
      'struct ContextExtent {',
      '  uint32_t first_byte;',
      '  uint16_t count;',
      '};',
      'inline constexpr ContextExtent kContextExtents[] = {']
for name, addr, count in extents:
    t.append('    {0x%05X, %d},   // %s' % (addr, count, name))
t += ['};', 'struct ContextDefault {', '  uint32_t byte;', '  uint32_t value;', '};', 'inline constexpr ContextDefault kContextDefaults[] = {']
for addr, name, value in defaults:
    assert any(a <= addr < a + 4 * c for _, a, c in extents), name
    t.append('    {0x%05X, 0x%08X},   // %s' % (addr, value, name))
t += ['};', 'inline constexpr uint32_t kContextRegisterCount = %d;' % sum(e[2] for e in extents), '',
      '}  // namespace hardware::amd_navi3x::tables', '']
open(os.path.join(root, 'AmdNavi3xTables.hpp'), 'w').write('\n'.join(t))
print('registers: %d, golden: %d + %d, rlc ram: %s, extents: %d, defaults: %d' % (
    total_regs, len(golden['golden_settings_gc_11_0']), len(golden['golden_settings_gc_11_0_1']),
    {k: len(v) for k, v in rlc.items()}, len(extents), len(defaults)))
