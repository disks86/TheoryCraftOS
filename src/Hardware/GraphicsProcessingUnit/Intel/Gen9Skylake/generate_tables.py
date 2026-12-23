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
# Writes the generated headers of the Intel Gen9 (Skylake family) unit from docs/Hardware/Intel/Gen9Skylake.md and its companions, so
# that the tables and the code cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/generate_tables.py
# Outputs (do not edit them by hand):
#   IntelSklDeviceTable.hpp   the device IDs of Gen9Skylake.md section 1.1, with platform, GT size and name
#   IntelSklRegisters.hpp     Part A of Gen9Skylake.Registers.md (offsets and bit fields of the registers that have Gen9 evidence) and
#                             Part B (the genxml registers with their field layouts)
#   IntelSklPackets.hpp       every command packet of Gen9Skylake.Commands.md (header, length rule, engines, fields, groups, field
#                             values) with the lookup table the command-stream walker uses, plus MEDIA_POOL_STATE of section 7.4
#   IntelSklStructures.hpp    the state structures and enumerations of Gen9Skylake.Structures.md
#   IntelSklFormats.hpp       the surface formats of Gen9Skylake.Formats.md (value, layout, channels, capabilities)
#   IntelSklTileTables.hpp    the Yf/Ys swizzle and mip tail tables of Gen9Skylake.md 11.2
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOC = os.path.join(REPO, 'docs', 'Hardware', 'Intel')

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


def pascal(text):
    words = re.findall(r'[A-Za-z0-9]+', text)
    out = ''.join(w[:1].upper() + w[1:].lower() if not w.isdigit() else w for w in words)
    if not out or out[0].isdigit():
        out = 'N' + out
    return out


def write(name, lines):
    with open(os.path.join(HERE, name), 'w') as f:
        f.write('\n'.join(lines) + '\n')


# ----------------------------------------------------------------------------------------------------------- device table (1.1)

PLATFORMS = {'SKL': 'Skylake', 'BXT': 'Broxton', 'APL': 'Broxton', 'GLK': 'Geminilake', 'KBL': 'KabyLake', 'AML-KBL': 'KabyLake',
             'CFL': 'CoffeeLake', 'WHL': 'CoffeeLake', 'AML-CFL': 'CoffeeLake', 'CML': 'CometLake'}
INFO_GT = {'skl_gt1': 'Gt1', 'skl_gt2': 'Gt2', 'skl_gt3': 'Gt3', 'skl_gt4': 'Gt4', 'kbl_gt1': 'Gt1', 'kbl_gt1_5': 'Gt1_5',
           'kbl_gt2': 'Gt2', 'kbl_gt3': 'Gt3', 'kbl_gt4': 'Gt4', 'cfl_gt1': 'Gt1', 'cfl_gt2': 'Gt2', 'cfl_gt3': 'Gt3',
           'bxt': 'Lp3x6', 'bxt_2x6': 'Lp2x6', 'glk': 'Lp3x6', 'glk_2x6': 'Lp2x6'}
# Section 1.1, "Differences between the two reference trees": 0x1913, 0x1915 and 0x1917 are GT1.5 parts (Mesa's GT2 description is
# overridden); 0x192A stays GT4 as Mesa has it.
GT_OVERRIDE = {0x1913: 'Gt1_5', 0x1915: 'Gt1_5', 0x1917: 'Gt1_5'}


def device_table():
    text = open(os.path.join(DOC, 'Gen9Skylake.md')).read()
    start = text.index('### 1.1 Device IDs')
    end = text.index('### 1.2', start)
    rows = []
    for line in text[start:end].splitlines():
        m = re.match(r'^\| (0x[0-9a-f]{4}) \| (\w+) \| ([A-Z-]+) [^|]*\| (.*) \|$', line)
        if not m:
            continue
        device = int(m.group(1), 16)
        info, platform, name = m.group(2), m.group(3), m.group(4).strip()
        if info not in INFO_GT:
            fail('unknown info %s' % info)
        if platform not in PLATFORMS:
            fail('unknown platform %s' % platform)
        rows.append((device, PLATFORMS[platform], GT_OVERRIDE.get(device, INFO_GT[info]), info, line.split('|')[3].strip(), name))
    if len(rows) != 97:
        fail('expected 97 device IDs in section 1.1, found %d' % len(rows))
    ids = [r[0] for r in rows]
    if len(set(ids)) != len(ids):
        fail('duplicate device ID')
    rows.sort()
    out = [LICENSE, '',
           '// The Gen9 and Gen9.5 device IDs of docs/Hardware/Intel/Gen9Skylake.md section 1.1, generated from that table by generate_tables.py',
           '// beside this file (do not edit). Sorted by ID for a binary search. The GT size follows the section\'s resolution of the reference',
           '// trees\' differences: 0x1913, 0x1915 and 0x1917 are GT1.5, 0x192A is GT4; Whiskey Lake and Amber Lake 0x87CA are Coffee Lake, Amber Lake',
           '// 0x591C/0x87C0 Kaby Lake.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"',
           '',
           'namespace hardware::intel_skl {',
           '',
           '// The GT configurations of section 3.3 (slices x subslices x EUs per subslice as designed; the fuses give the real counts).',
           'enum class GtSize : uint8_t { Gt1, Gt1_5, Gt2, Gt3, Gt4, Lp3x6, Lp2x6 };',
           '',
           'struct DeviceEntry {',
           '  uint16_t device_id;',
           '  intel_mem::Platform platform;',
           '  GtSize gt;',
           '  const char* label;   // the platform column of 1.1 ("SKL GT2", "APL 3", "WHL GT1", ...)',
           '  const char* name;    // the marketing name',
           '};',
           '',
           'inline constexpr DeviceEntry kDeviceTable[] = {']
    for device, platform, gt, info, label, name in rows:
        out.append('    {0x%04X, intel_mem::Platform::%s, GtSize::%s, "%s", "%s"},' % (device, platform, gt, label, name.replace('"', '\\"')))
    out += ['};',
            'inline constexpr uint32_t kDeviceCount = sizeof(kDeviceTable) / sizeof(kDeviceTable[0]);',
            'static_assert(kDeviceCount == %d);' % len(rows),
            '',
            '}  // namespace hardware::intel_skl']
    write('IntelSklDeviceTable.hpp', out)
    return len(rows)


# ----------------------------------------------------------------------------------------------------------- registers

def registers():
    text = open(os.path.join(DOC, 'Gen9Skylake.Registers.md')).read()
    part_b = text.index('## Part B')
    part_a = text[:part_b]
    names = set()
    out = [LICENSE, '',
           '// The GT registers of docs/Hardware/Intel/Gen9Skylake.Registers.md, generated by generate_tables.py beside this file (do not edit).',
           '//',
           '// Part A (namespace reg): the registers known to the kernel driver that the companion places on Gen9 (its "Gen9 evidence" column is',
           '// PRM, GVT or main doc; rows marked "none" or "pre-Gen9 only" are left out, as the companion says to treat them as absent). Names are',
           '// the i915 names in PascalCase with a k prefix. Single bits are masks; multi-bit fields are driver::RegisterField. kSteered lists the',
           '// registers marked "(steered)": a read returns the copy MCR_SELECTOR picks.',
           '//',
           '// Part B (namespace genxml): the registers user mode programs from batches, with every field of the genxml layout.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::intel_skl::reg {',
           '',
           'using Field = driver::RegisterField;',
           '']
    steered = []
    current = None
    count = 0
    fields = 0
    for line in part_a.splitlines():
        m = re.match(r'^\| `([A-Za-z0-9_()]+)` \| ([^|]*) \|[^|]*\|[^|]*\| ([^|]*) \|$', line)
        if m:
            current = None
            raw_name, offset, evidence = m.group(1), m.group(2).strip(), m.group(3).strip()
            if evidence.startswith('none') or evidence.startswith('pre-Gen9') or not evidence:
                continue
            is_steered = '(steered)' in offset
            offset = offset.replace('(steered)', '').strip()
            base_name = re.sub(r'\(.*\)', '', raw_name)
            name = 'k' + pascal(base_name)
            if name in names:
                continue
            m1 = re.match(r'^(0x[0-9a-f]+)$', offset)
            m2 = re.match(r'^(0x[0-9a-f]+) \+ 4$', offset)
            m3 = re.match(r'^(0x[0-9a-f]+) \+ \((\w+)\) \* (\d+|0x[0-9a-f]+)( \+ 4)?$', offset)
            if m1 or m2:
                value = int((m1 or m2).group(1), 16) + (4 if m2 else 0)
                out.append('inline constexpr uint32_t %s = 0x%x;   // %s' % (name, value, evidence))
                if is_steered:
                    steered.append(name)
            elif m3:
                base = int(m3.group(1), 16)
                stride = int(m3.group(3), 0)
                extra = 4 if m3.group(4) else 0
                out.append('constexpr uint32_t %s(uint32_t %s) { return 0x%x + %s * 0x%x%s; }   // %s'
                           % (name, m3.group(2), base, m3.group(2), stride, ' + 4' if extra else '', evidence))
            else:
                continue
            names.add(name)
            current = name
            count += 1
            continue
        f = re.match(r'^\| \| \| `([A-Za-z0-9_]+)` \| ([^|]*) \|', line)
        if f and current:
            fname = 'k' + pascal(f.group(1))
            spec = f.group(2).strip()
            if fname in names:
                continue
            b1 = re.match(r'^bit (\d+)$', spec)
            b2 = re.match(r'^bits (\d+):(\d+)$', spec)
            if b1:
                out.append('inline constexpr uint32_t %s = 1u << %s;' % (fname, b1.group(1)))
            elif b2:
                hi, lo = int(b2.group(1)), int(b2.group(2))
                if hi < lo:
                    fail('field %s: bits %d:%d' % (fname, hi, lo))
                out.append('inline constexpr Field %s{%d, %d};' % (fname, lo, hi - lo + 1))
            else:
                continue
            names.add(fname)
            fields += 1
    if count < 200:
        fail('Part A: only %d registers parsed' % count)
    out += ['', '// The registers of Part A marked "(steered)".', 'inline constexpr uint32_t kSteered[] = {']
    out += ['    %s,' % s for s in steered]
    out += ['};', '', '}  // namespace hardware::intel_skl::reg', '', 'namespace hardware::intel_skl::genxml {', '',
            'struct GenxmlField {', '  uint8_t dword;', '  uint8_t shift;', '  uint8_t bits;', '};', '']
    # Part B
    blocks = re.split(r'\n### ', text[part_b:])[1:]
    gcount = 0
    gnames = set()
    for block in blocks:
        lines = block.splitlines()
        rname = pascal(lines[0].strip())
        if rname in gnames:
            continue
        mo = re.search(r'MMIO offset `(0x[0-9a-fA-F]+)`; (\d+) dword', block)
        if not mo:
            fail('Part B register %s without an offset' % lines[0])
        gnames.add(rname)
        out.append('namespace %s {' % rname)
        out.append('inline constexpr uint32_t kOffset = 0x%x;' % int(mo.group(1), 16))
        out.append('inline constexpr uint32_t kDwords = %s;' % mo.group(2))
        seen = set()
        for row in lines:
            r = re.match(r'^\| (\d+) \| (\d+):(\d+) \| ([^|]+) \|', row)
            if not r:
                continue
            dw, hi, lo = int(r.group(1)), int(r.group(2)), int(r.group(3))
            if hi < lo or hi > 31:
                fail('Part B %s: bits %d:%d' % (rname, hi, lo))
            fname = 'k' + pascal(r.group(4))
            base = fname
            n = 2
            while fname in seen:
                fname = '%s%d' % (base, n)
                n += 1
            seen.add(fname)
            out.append('inline constexpr GenxmlField %s{%d, %d, %d};' % (fname, dw, lo, hi - lo + 1))
        out.append('}  // namespace %s' % rname)
        gcount += 1
    if gcount < 30:
        fail('Part B: only %d registers parsed' % gcount)
    out += ['', '}  // namespace hardware::intel_skl::genxml']
    write('IntelSklRegisters.hpp', out)
    return count, fields, gcount


# ----------------------------------------------------------------------------------------------------------- packets (Commands, Structures)

# Commands whose companion row gives "bias 2" without a DWord Length field. The field's width is taken from the genxml definition the
# companion says it was generated from (inherited from gen60/gen70 for the two 3D commands); the status file lists this as a gap.
LENGTH_OVERRIDE = {'3DSTATE_SO_DECL_LIST': 9, '3DSTATE_SAMPLER_PALETTE_LOAD0': 8, 'HCP_PAK_OBJECT': 12}
ENGINES = {'render': 1, 'video': 2, 'blitter': 4}


def ident(name):
    """A C++ identifier for a genxml name: 3DSTATE_PS -> State3dPs, 3DPRIMITIVE -> Primitive3d, 3D_Prim_Topo_Type -> PrimTopoType3d."""
    m = re.match(r'^3D(STATE|PRIMITIVE)?_?(.*)$', name)
    if m:
        head = {'STATE': 'State3d', 'PRIMITIVE': 'Primitive3d', None: ''}[m.group(1)]
        rest = pascal(m.group(2)) if m.group(2) else ''
        return head + rest + ('3d' if m.group(1) is None else '')
    return pascal(name)


def parse_values(notes):
    """'0=No Write; 1=Write Immediate Data' (optionally after 'prefix X / ') -> [(value, name)]."""
    notes = re.sub(r'^prefix [A-Za-z0-9_]+ / ', '', notes.strip())
    out = []
    for part in notes.split(';'):
        m = re.match(r'^\s*(0x[0-9a-fA-F]+|\d+)=(.+?)\s*$', part)
        if not m:
            return []
        out.append((int(m.group(1), 0), m.group(2)))
    return out


def parse_fields(lines, what):
    """The field rows of one packet or structure: (kind, data) with kind 'field' (dword, shift, bits, name, type, notes, group index or
    None) or 'group' (dword, element bits, count or 0 for variable)."""
    out = []
    group = None
    for row in lines:
        g = re.match(r'^\| (\d+) \|  \| \*\*group\*\* x(N \(variable\)|\d+), (\d+) bits each \|', row)
        if g:
            count = 0 if g.group(2).startswith('N') else int(g.group(2))
            group = len([o for o in out if o[0] == 'group'])
            out.append(('group', (int(g.group(1)), int(g.group(3)), count)))
            continue
        r = re.match(r'^\| (\+?)(\d+)(?:\.\.(\d+))? \| (\d+):(\d+) \| ([^|]+?) \| ([^|]*?) \| ([^|]*?) \|$', row)
        if not r:
            continue
        relative, dw, hi, lo = r.group(1) == '+', int(r.group(2)), int(r.group(4)), int(r.group(5))
        if not relative:
            group = None
        if relative and group is None:
            fail('%s: relative row outside a group: %s' % (what, row))
        if hi < lo:
            fail('%s: bits %d:%d' % (what, hi, lo))
        bits = hi - lo + 1
        start = dw + lo // 32
        out.append(('field', (start, lo % 32, bits, r.group(6).strip(), r.group(7).strip(), r.group(8).strip(),
                              group if relative else None)))
    return out


def emit_fields(out, parsed, known=None):
    """Field and group constants of one packet or structure."""
    seen = set(known or ())
    groups = 0
    for kind, data in parsed:
        if kind == 'group':
            dword, bits, count = data
            out.append('  static constexpr Group kGroup%d{%d, %d, %d};   // %s' % (groups, dword, bits, count,
                       'variable count' if count == 0 else '%d elements' % count))
            groups += 1
            continue
        dword, shift, bits, name, ftype, notes, group = data
        if bits > 64:
            out.append('  // %s: %d bits at dword %d (%s), see its structure' % (name, bits, dword, ftype))
            continue
        fname = 'k' + ('G%d' % group if group is not None else '') + pascal(name)
        base = fname
        n = 2
        while fname in seen:
            fname = '%s%d' % (base, n)
            n += 1
        seen.add(fname)
        comment = ftype + ('; ' + notes if notes and not parse_values(notes) else '')
        out.append('  static constexpr Field %s{%d, %d, %d};   // %s' % (fname, dword, shift, bits, comment))
        for value, vname in parse_values(notes):
            vid = fname + pascal(vname)
            if vid in seen or (bits < 64 and value >= (1 << bits)):
                continue
            seen.add(vid)
            out.append('  static constexpr uint64_t %s = 0x%x;' % (vid, value))


PACKET_TYPES = [
    'struct Field {',
    '  uint8_t dword;   // dword index of the field\'s lowest bit inside the packet (or group element)',
    '  uint8_t shift;   // bit position inside that dword',
    '  uint8_t bits;    // width, 1 to 64; a field wider than 32 - shift continues in the next dword(s)',
    '};',
    'struct Group {',
    '  uint8_t dword;         // first dword of element 0',
    '  uint8_t element_bits;  // size of one element',
    '  uint8_t count;         // number of elements; 0: as many as the packet length gives',
    '};',
]


def commands():
    text = open(os.path.join(DOC, 'Gen9Skylake.Commands.md')).read()
    main = open(os.path.join(DOC, 'Gen9Skylake.md')).read()
    blocks = re.split(r'\n### ', text)[1:]
    out = [LICENSE, '',
           '// The command packets of docs/Hardware/Intel/Gen9Skylake.Commands.md (Mesa genxml gen90 as the companion resolves it), generated by',
           '// generate_tables.py beside this file (do not edit). One struct per command (a type, so that templates can take it) with:',
           '//   kHeader      the DW0 opcode bits (type, pipeline, opcode, sub-opcode) without the length;',
           '//   kDwords      the documented total length (0: variable, the length field decides);',
           '//   kLengthBits  width of the DWord Length field at DW0 bit 0 (0: the packet has no length field and is kDwords long);',
           '//   kBias        total length = length field + kBias;',
           '//   kEngines     the engines the companion names (packet::kRender, kVideo, kBlitter; 0 = every engine);',
           '//   one Field per field (dword, shift, width; a 64-bit address field spans two dwords), Group for repeated elements (members',
           '//   kG<n>...: their dword is relative to the element), and the documented values of enumerated fields.',
           '// kCommands is the same information sorted by header for the walker (IntelSklPacket.hpp); one header can name two commands of',
           '// different engines (MFX_PIPE_MODE_SELECT and MEDIA_VFE_STATE). MEDIA_POOL_STATE is not in the companion;',
           '// it is added from Gen9Skylake.md section 7.4.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_skl::packet {',
           ''] + PACKET_TYPES + [
           '',
           'inline constexpr uint8_t kRender = 1, kVideo = 2, kBlitter = 4;',
           '',
           'struct CommandInfo {',
           '  uint32_t header;       // DW0 opcode bits',
           '  uint32_t mask;         // the DW0 bits that identify the command (by command type)',
           '  uint16_t dwords;       // documented total length, 0 = variable',
           '  uint8_t length_bits;   // DWord Length field width, 0 = none',
           '  uint8_t bias;',
           '  uint8_t engines;',
           '  const char* name;',
           '};',
           '']
    table = []
    names = set()
    for block in blocks:
        lines = block.splitlines()
        name = lines[0].strip()
        head = re.search(r'DW0 opcode bits `(0x[0-9a-f]+)`; (?:length (\d+) dwords|variable length); '
                         r'(?:DWord Length field \[(\d+):0\] default \d+ \(= total - (\d+)\)|bias (\d+))(?:; engine ([a-z, _]+))?', block)
        if not head:
            fail('command %s: no header line' % name)
        header = int(head.group(1), 16)
        dwords = int(head.group(2)) if head.group(2) else 0
        if head.group(3):
            length_bits, bias = int(head.group(3)) + 1, int(head.group(4))
        else:
            bias = int(head.group(5))
            length_bits = LENGTH_OVERRIDE.get(name, 0)
            if bias != 1 and length_bits == 0:
                fail('command %s: bias %d without a length field' % (name, bias))
            if bias == 1 and dwords != 1:
                fail('command %s: no length field but %d dwords' % (name, dwords))
        engines = 0
        if head.group(6):
            for e in head.group(6).split(','):
                engines |= ENGINES[e.strip()]
        ctype = header >> 29
        mask = {0: 0xFF800000, 2: 0xFFC00000, 3: 0xFFFF0000}.get(ctype)
        if mask is None:
            fail('command %s: command type %d' % (name, ctype))
        if length_bits and (mask & ((1 << length_bits) - 1)):
            fail('command %s: identifying bits overlap the length field' % name)
        nid = ident(name)
        if nid in names:
            fail('duplicate command name %s' % nid)
        names.add(nid)
        out.append('struct %s {' % nid)
        out.append('  static constexpr uint32_t kHeader = 0x%08x;' % (header & mask))
        out.append('  static constexpr uint32_t kDwords = %d;' % dwords)
        out.append('  static constexpr uint32_t kLengthBits = %d;' % length_bits)
        out.append('  static constexpr uint32_t kBias = %d;' % bias)
        out.append('  static constexpr uint8_t kEngines = %d;' % engines)
        emit_fields(out, parse_fields(lines, name), known={'kHeader', 'kDwords', 'kLengthBits', 'kBias', 'kEngines'})
        out.append('};  // %s' % name)
        table.append((header & mask, mask, dwords, length_bits, bias, engines, name))
    # MEDIA_POOL_STATE (section 7.4): "0x70050004 (command type 3, subtype 2, sub-opcode 5, length field 4)", six dwords. Its length field
    # is that of the other pipeline-2 opcode-0 commands (MEDIA_VFE_STATE: [15:0]).
    if '`0x70050004` (command type 3, subtype 2, sub-opcode 5, length field 4)' not in main or 'the 6-dword `MEDIA_POOL_STATE`' not in main:
        fail('section 7.4: MEDIA_POOL_STATE not found')
    out += ['struct MediaPoolState {   // Gen9Skylake.md section 7.4; the field layout of dword 2 is not published',
            '  static constexpr uint32_t kHeader = 0x70050000;', '  static constexpr uint32_t kDwords = 6;',
            '  static constexpr uint32_t kLengthBits = 16;', '  static constexpr uint32_t kBias = 2;', '  static constexpr uint8_t kEngines = 1;',
            '  static constexpr Field kPoolEnable{1, 31, 1};', '};  // MEDIA_POOL_STATE', '']
    table.append((0x70050000, 0xFFFF0000, 6, 16, 2, 1, 'MEDIA_POOL_STATE'))
    table.sort()
    for a, b in zip(table, table[1:]):
        # The same opcode bits mean different commands on different engines (MFX_PIPE_MODE_SELECT on video, MEDIA_VFE_STATE on render):
        # allowed only when both name their engines and these do not overlap.
        if a[0] == b[0] and (a[5] == 0 or b[5] == 0 or (a[5] & b[5]) != 0):
            fail('commands %s and %s share a header on one engine' % (a[6], b[6]))
    out.append('inline constexpr CommandInfo kCommands[] = {')
    for header, mask, dwords, length_bits, bias, engines, name in table:
        out.append('    {0x%08x, 0x%08x, %d, %d, %d, %d, "%s"},' % (header, mask, dwords, length_bits, bias, engines, name))
    out += ['};', 'inline constexpr uint32_t kCommandCount = sizeof(kCommands) / sizeof(kCommands[0]);',
            'static_assert(kCommandCount == %d);' % len(table), '', '}  // namespace hardware::intel_skl::packet']
    if len(table) < 200:
        fail('only %d commands parsed' % len(table))
    write('IntelSklPackets.hpp', out)
    return len(table)


def structures():
    text = open(os.path.join(DOC, 'Gen9Skylake.Structures.md')).read()
    blocks = re.split(r'\n### ', text)[1:]
    out = [LICENSE, '',
           '// The state structures and enumerations of docs/Hardware/Intel/Gen9Skylake.Structures.md, generated by generate_tables.py beside this',
           '// file (do not edit). Namespace state: one struct per structure with kDwords and its fields (packet::Field, packet::Group).',
           '// Namespace enums: one namespace per enumeration with its values.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"',
           '',
           'namespace hardware::intel_skl::enums {',
           '']
    nenum = 0
    names = set()
    structs = []
    for block in blocks:
        lines = block.splitlines()
        m = re.match(r'^(enum|struct) (.+?)(?: \(prefix [A-Za-z0-9_]+\))?$', lines[0].strip())
        if not m:
            fail('structures: heading %s' % lines[0])
        kind, name = m.group(1), m.group(2)
        nid = ident(name.replace(' ', '_'))
        if nid in names:
            fail('duplicate structure or enumeration %s' % nid)
        names.add(nid)
        if kind == 'enum':
            body = ' '.join(l for l in lines[1:] if l.strip())
            seen = set()
            out.append('namespace %s {' % nid)
            for part in body.split(', '):
                v = re.match(r'^\s*(0x[0-9a-fA-F]+|\d+)=(.+?)\s*$', part)
                if not v:
                    fail('enum %s: %s' % (name, part))
                vid = 'k' + pascal(v.group(2))
                if vid in seen:
                    continue
                seen.add(vid)
                out.append('inline constexpr uint32_t %s = 0x%x;' % (vid, int(v.group(1), 0)))
            out.append('}  // namespace %s' % nid)
            nenum += 1
        else:
            d = re.search(r'^(\d+) dwords$', block, re.M)
            if not d:
                fail('struct %s: no size' % name)
            structs.append((nid, int(d.group(1)), parse_fields(lines, name)))
    out += ['', '}  // namespace hardware::intel_skl::enums', '', 'namespace hardware::intel_skl::state {', '',
            'using packet::Field;', 'using packet::Group;', '']
    for nid, dwords, parsed in structs:
        out.append('struct %s {' % nid)
        out.append('  static constexpr uint32_t kDwords = %d;' % dwords)
        emit_fields(out, parsed, known={'kDwords'})
        out.append('};')
    out += ['', '}  // namespace hardware::intel_skl::state']
    if len(structs) < 40 or nenum < 10:
        fail('structures: %d structures, %d enumerations' % (len(structs), nenum))
    write('IntelSklStructures.hpp', out)
    return len(structs), nenum


# ----------------------------------------------------------------------------------------------------------- surface formats (J9)

CHANNEL_TYPES = {'un': 'Unorm', 'sn': 'Snorm', 'uf': 'Ufloat', 'sf': 'Sfloat', 'ux': 'Ufixed', 'sx': 'Sfixed', 'ui': 'Uint',
                 'si': 'Sint', 'us': 'Uscaled', 'ss': 'Sscaled', 'r': 'Raw', 'x': 'Void'}
COLORSPACES = {'linear': 'Linear', 'srgb': 'Srgb', 'yuv': 'Yuv', '': 'None'}
# The capability columns of the companion, in order, with the flag each sets.
FORMAT_CAPS = ['Sample', 'Filter', 'Shadow', 'RenderTarget', 'AlphaBlend', 'VertexBuffer', 'StreamOut', 'TypedWrite', 'TypedRead', 'CcsE']


def formats():
    text = open(os.path.join(DOC, 'Gen9Skylake.Formats.md')).read()
    rows = []
    for line in text.splitlines():
        if not line.startswith('| 0x'):
            continue
        cells = [c.strip() for c in line.split('|')[1:-1]]
        if len(cells) != 16:
            fail('formats: %d cells in %s' % (len(cells), line))
        value = int(cells[0], 16)
        name = cells[1]
        if not re.match(r'^[A-Z0-9_]+$', name):
            fail('formats: name %s' % name)
        bpb = int(cells[2])
        block = re.match(r'^(\d+)x(\d+)x(\d+)$', cells[3])
        if not block:
            fail('formats: block %s' % cells[3])
        channels = cells[4].split(',')
        if len(channels) != 7:
            fail('formats: %s has %d channels' % (name, len(channels)))
        parsed = []
        for ch in channels:
            if ch == '-':
                parsed.append(('None', 0))
                continue
            m = re.match(r'^(un|sn|uf|sf|ux|sx|ui|si|us|ss|r|x)(\d+)$', ch)
            if not m:
                fail('formats: channel %s of %s' % (ch, name))
            parsed.append((CHANNEL_TYPES[m.group(1)], int(m.group(2))))
        space = cells[5].split()
        space = space[-1] if space and space[-1] in COLORSPACES else ''
        caps = []
        for i, flag in enumerate(FORMAT_CAPS):
            c = cells[6 + i]
            if c not in ('Y', '-'):
                fail('formats: capability %s of %s' % (c, name))
            if c == 'Y':
                caps.append(flag)
        rows.append((value, name, bpb, int(block.group(1)), int(block.group(2)), int(block.group(3)), parsed, COLORSPACES[space], caps))
    values = [r[0] for r in rows]
    if values != sorted(values) or len(set(values)) != len(values):
        fail('formats: values not sorted and unique')
    if len(rows) < 200:
        fail('formats: only %d rows' % len(rows))
    out = [LICENSE, '',
           '// The Gen9 surface formats of docs/Hardware/Intel/Gen9Skylake.Formats.md, generated by generate_tables.py beside this file (do not',
           '// edit). Sorted by value for a binary search (IntelSklFormat.hpp has the lookups). Value is the Surface Format field of',
           '// RENDER_SURFACE_STATE and of VERTEX_ELEMENT_STATE. Channels are R, G, B, A, L, I, P.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_skl::format {',
           '',
           'enum class ChannelType : uint8_t { None, Unorm, Snorm, Ufloat, Sfloat, Ufixed, Sfixed, Uint, Sint, Uscaled, Sscaled, Raw, Void };',
           'enum class Colorspace : uint8_t { None, Linear, Srgb, Yuv };',
           '',
           '// Capabilities (the Smp to CCS_E columns).']
    for i, flag in enumerate(FORMAT_CAPS):
        out.append('inline constexpr uint16_t k%s = 1u << %d;' % (flag, i))
    out += ['',
            'struct Channel {',
            '  ChannelType type;',
            '  uint8_t bits;',
            '};',
            '',
            'enum ChannelIndex : uint8_t { kR, kG, kB, kA, kL, kI, kP, kChannelCount };',
            '',
            'struct FormatInfo {',
            '  const char* name;',
            '  uint16_t value;',
            '  uint16_t caps;',
            '  uint16_t bpb;           // bits per block (up to 256 for the vertex-only 64-bit four-channel formats)',
            '  uint8_t block_width, block_height, block_depth;',
            '  Colorspace colorspace;',
            '  Channel channels[kChannelCount];',
            '};',
            '',
            'inline constexpr FormatInfo kFormats[] = {']
    for value, name, bpb, bw, bh, bd, parsed, space, caps in rows:
        ch = ', '.join('{ChannelType::%s, %d}' % p for p in parsed)
        capexpr = ' | '.join('k' + c for c in caps) if caps else '0'
        out.append('    {"%s", 0x%03x, %s, %d, %d, %d, %d, Colorspace::%s, {%s}},' % (name, value, capexpr, bpb, bw, bh, bd, space, ch))
    out += ['};',
            'inline constexpr uint32_t kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);',
            'static_assert(kFormatCount == %d);' % len(rows),
            '']
    # Named values of the formats other code of the unit refers to.
    for value, name, *_ in rows:
        out.append('inline constexpr uint16_t k%s = 0x%03x;' % (pascal(name), value))
    out += ['', '}  // namespace hardware::intel_skl::format']
    write('IntelSklFormats.hpp', out)
    return len(rows)


# ----------------------------------------------------------------------------------------------------------- Yf/Ys tiles (11.2)

BPE_CLASSES = {'8, 16': (8, 16), '2, 4': (2, 4), '1': (1,)}
TAIL_BPE = [16, 8, 4, 2, 1]


def tile_tables():
    text = open(os.path.join(DOC, 'Gen9Skylake.md')).read()
    start = text.index('### 11.2 Surface layout')
    end = text.index('### 11.3', start)
    section = text[start:end].splitlines()
    swizzle = {}
    tail = []
    for line in section:
        m = re.match(r'^\| (1|2|4|8|16) \| (8, 16|2, 4|1) \| ((?:[xys]\d+ ?){12}) \|$', line)
        if m:
            bits = m.group(3).split()
            codes = []
            for b in bits:
                kind = {'x': 0, 'y': 1, 's': 2}[b[0]]
                codes.append((kind << 4) | int(b[1:]))
            for bpe in BPE_CLASSES[m.group(2)]:
                swizzle[(int(m.group(1)), bpe)] = codes
            continue
        m = re.match(r'^\| (\d+) \| [^|]+ \| [^|]+ \|((?: \(\d+, \d+\) \|){5})$', line)
        if m:
            pairs = re.findall(r'\((\d+), (\d+)\)', m.group(2))
            if int(m.group(1)) != len(tail):
                fail('tile tables: mip tail slot %s out of order' % m.group(1))
            tail.append([(int(a), int(b)) for a, b in pairs])
    if len(swizzle) != 25:
        fail('tile tables: %d swizzle rows (want 5 sample counts x 5 element sizes)' % len(swizzle))
    if len(tail) != 15:
        fail('tile tables: %d mip tail slots' % len(tail))
    out = [LICENSE, '',
           '// The Yf/Ys tables of docs/Hardware/Intel/Gen9Skylake.md 11.2, generated by generate_tables.py beside this file (do not edit):',
           '//  - kYsSwizzle[samples index][element size index]: the source of tile offset bits 15 down to 4 (bits 3:0 are x3:x0), one code per',
           '//    bit: kind << 4 | index, kind 0 = x (byte column), 1 = y (row), 2 = s (sample). A Yf tile is the low 12 bits of the 1x row.',
           '//  - kMipTailOffset[slot][element size index]: the element offset (MU, MV) of each mip tail slot.',
           '// Sample index: 1, 2, 4, 8, 16 -> 0..4. Element size index: 16, 8, 4, 2, 1 bytes -> 0..4.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_skl::tile {',
           '',
           'inline constexpr uint8_t kSwizzleX = 0, kSwizzleY = 1, kSwizzleS = 2;',
           'inline constexpr uint32_t kSwizzleBits = 12;',
           'inline constexpr uint32_t kTailSlots = 15;',
           '',
           'inline constexpr uint8_t kYsSwizzle[5][5][kSwizzleBits] = {']
    for samples in (1, 2, 4, 8, 16):
        out.append('    {')
        for bpe in TAIL_BPE:
            out.append('        {%s},   // %dx, %d bytes' % (', '.join('0x%02x' % c for c in swizzle[(samples, bpe)]), samples, bpe))
        out.append('    },')
    out += ['};', '', 'struct TailOffset {', '  uint16_t u, v;', '};', '', 'inline constexpr TailOffset kMipTailOffset[kTailSlots][5] = {']
    for i, row in enumerate(tail):
        out.append('    {%s},   // slot %d' % (', '.join('{%d, %d}' % p for p in row), i))
    out += ['};', '', '}  // namespace hardware::intel_skl::tile']
    write('IntelSklTileTables.hpp', out)
    return len(swizzle), len(tail)


if __name__ == '__main__':
    nswz, ntail = tile_tables()
    print('IntelSklTileTables.hpp: %d swizzle rows, %d mip tail slots' % (nswz, ntail))
    nformat = formats()
    print('IntelSklFormats.hpp: %d formats' % nformat)
    devices = device_table()
    a, f, b = registers()
    ncmd = commands()
    nstruct, nenum = structures()
    print('IntelSklPackets.hpp: %d commands; IntelSklStructures.hpp: %d structures, %d enumerations' % (ncmd, nstruct, nenum))
    print('IntelSklDeviceTable.hpp: %d devices; IntelSklRegisters.hpp: %d registers, %d fields (Part A), %d genxml registers (Part B)'
          % (devices, a, f, b))
