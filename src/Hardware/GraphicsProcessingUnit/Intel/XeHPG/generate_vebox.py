#!/usr/bin/env python3
# Writes IntelXeHpgVeboxTables.hpp from docs/Hardware/Intel/XeHPG.CommandsVebox.md (namespace vbx):
#  - every command and state structure with a field table: its length, a Field per row (Field / FieldKind of
#    IntelXeHpgCommandTables.hpp; qword rows "(of the qword)" as one wide field; address fields that start at bit 12 InPlace), the
#    named values of enumerated fields, and for the four commands the header worked out from the fixed fields with DWord Length =
#    length - 2;
#  - for every state structure its default image (kDefaults: the non-zero fields): the value the document lists when it lists one,
#    and for every field that lists several values (or none but needs one) the value of RESOLVED below, each with its reason. The
#    generator stops when a state field lists several values and RESOLVED does not settle it, so no default is guessed silently;
#  - the block layout of VEBOX_IECP_STATE (each block's start, checked against the block's own length) and of VEBOX_HDR_STATE, the
#    vertex table and the gamma table sizes and the gamma table's entry layout.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_vebox.py
# The generator stops on anything it cannot read.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Intel/XeHPG.CommandsVebox.md')
target = os.path.join(here, 'IntelXeHpgVeboxTables.hpp')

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

# Defaults the document leaves open. The document lists the values of the media driver's enumerations; where a state field lists
# more than one (or none, but the structure's constructor writes a non-zero value), the value below is the one the DG2 constructor
# writes (mhw_vebox_hwcmd_xe_hpm.cpp, its raw DWn.Value words decoded field by field; read as facts, not copied). Recorded under
# "Open gaps" in docs/Hardware/Status/Intel/XeHPG.md. A multi-valued field of an enumeration whose first value is 0 and whose
# constructor writes 0 is listed as 0 so that every multi-valued state field is settled here explicitly.
RESOLVED = {
    ('VEBOX_STD_STE_STATE', 'OutputControl'): 0,
    ('VEBOX_STD_STE_STATE', 'InvSkinTypesMargin'): 20,      # "20 skintypemargin" (the constructor), not 1638
    ('VEBOX_STD_STE_STATE', 'B3U'): 200,
    ('VEBOX_STD_STE_STATE', 'Hueb1'): 8,
    ('VEBOX_STD_STE_STATE', 'Hues0Dark'): 299,
    ('VEBOX_TCC_STATE', 'Satfactor1'): 220,
    ('VEBOX_TCC_STATE', 'Satfactor2'): 220,
    ('VEBOX_TCC_STATE', 'Satfactor3'): 220,
    ('VEBOX_TCC_STATE', 'Satfactor4'): 220,
    ('VEBOX_TCC_STATE', 'Satfactor5'): 220,
    ('VEBOX_TCC_STATE', 'Satfactor6'): 220,
    ('VEBOX_ACE_LACE_STATE', 'LaceHistogramSize'): 0,
    ('VEBOX_ACE_LACE_STATE', 'LaceSingleHistogramSet'): 0,
    ('VEBOX_ALPHA_AOI_STATE', 'AlphaFromStateSelect'): 0,
    ('VEBOX_CAPTURE_PIPE_STATE', 'VignetteCorrectionFormat'): 0,
    ('VEBOX_DNDI_STATE', 'DenoiseHistoryIncrease'): 8,
    ('VEBOX_DNDI_STATE', 'ProgressiveDn'): 0,
    ('VEBOX_DNDI_STATE', 'ChromaDenoiseEnable'): 0,
    ('VEBOX_DNDI_STATE', 'StmmBlendingConstantSelect'): 0,
    ('VEBOX_DNDI_STATE', 'StmmShiftUp'): 0,
    ('VEBOX_DNDI_STATE', 'StmmShiftDown'): 0,
    ('VEBOX_DNDI_STATE', 'DnDiTopFirst'): 0,
    ('VEBOX_DNDI_STATE', 'ProgressiveCadenceReconstructionFor1StFieldOfCurrentFrame'): 0,
    ('VEBOX_DNDI_STATE', 'SadWt1'): 0,                      # the constructor writes 0; synthetic / natural values are the caller's
    ('VEBOX_DNDI_STATE', 'SadWt2'): 0,
    ('VEBOX_DNDI_STATE', 'SadWt3'): 0,
    ('VEBOX_DNDI_STATE', 'SadWt4'): 0,
    ('VEBOX_DNDI_STATE', 'SadWt6'): 0,
    ('VEBOX_DNDI_STATE', 'MaximumValue'): 0x3ffffff,        # no value in the document; the constructor writes 2^26 - 1
    ('VEBOX_GAMUT_CONTROL_STATE', 'GlobalModeEnable'): 0,
    ('VEBOX_GAMUT_CONTROL_STATE', 'Fullrangemappingenable'): 0,
    ('VEBOX_GAMUT_CONTROL_STATE', 'Compressionlineshift'): 3,
    ('VEBOX_GAMUT_CONTROL_STATE', 'Xvyccdecencenable'): 1,
    ('VEBOX_GAMUT_CONTROL_STATE', 'CpiOverride'): 0,
    ('VEBOX_GAMUT_CONTROL_STATE', 'Lumachormaonlycorrection'): 0,
    ('VEBOX_GAMUT_CONTROL_STATE', 'GccBasicmodeselection'): 0,
    ('VEB_DI_IECP_COMMAND_SURFACE_CONTROL_BITS', 'CompressionType'): 0,
    ('VEB_DI_IECP_COMMAND_SURFACE_CONTROL_BITS', 'TiledResourceModeForOutputFrameSurfaceBaseAddress'): 0,
}

HEADER_FIELDS = ('DwordLength', 'SubopcodeB', 'SubopcodeA', 'Subopb', 'Subopa', 'CommandOpcode', 'MediaCommandOpcode', 'Opcode',
                 'Pipeline', 'MediaCommandPipeline', 'CommandType')
LENGTH_BIAS = 2


def fail(message):
    sys.stderr.write('generate_vebox.py: %s\n' % message)
    sys.exit(1)


def ident(name):
    name = re.sub(r'[^0-9A-Za-z]', '', name)
    if not name:
        fail('empty identifier')
    return name[0].upper() + name[1:]


def namespace(name):
    return re.sub(r'_+', '_', name.lower())


ROW = re.compile(r'^\| (\d+)(?:-(\d+))? \| (\d+)(?::(\d+))?( \(of the qword\))? \| (\w+) \| (.*?) \|$')


def parse(text):
    sections = []
    for m in re.finditer(r'^### (\S+)\n(.*?)(?=^### |\Z)', text, re.M | re.S):
        sections.append((m.group(1), m.group(2)))
    if not sections:
        fail('no sections')
    return sections


def fields_of(name, body):
    out = []
    for line in body.splitlines():
        if not line.startswith('| ') or line.startswith('| Dword'):
            continue
        m = ROW.match(line.strip())
        if not m:
            continue
        d0 = int(m.group(1))
        d1 = int(m.group(2)) if m.group(2) else d0
        hi = int(m.group(3))
        lo = int(m.group(4)) if m.group(4) else hi
        qword = bool(m.group(5))
        if qword:
            if d1 != d0 + 1 or hi > 63:
                fail('%s: bad qword row %r' % (name, line))
        elif d1 != d0 or hi > 31:
            fail('%s: bad row %r' % (name, line))
        if lo > hi:
            fail('%s: bit range %r' % (name, line))
        width = hi - lo + 1
        values = []
        for v in [v.strip() for v in m.group(7).split(',') if v.strip()]:
            vm = re.match(r'^(\d+) (\S+)$', v)
            if not vm:
                fail('%s.%s: value %r' % (name, m.group(6), v))
            value = int(vm.group(1))
            if value >> width:
                fail('%s.%s: value %d does not fit %d bits' % (name, m.group(6), value, width))
            values.append((value, vm.group(2)))
        out.append({'name': m.group(6), 'dword': d0, 'lo': lo, 'width': width, 'values': values})
    return out


def check_overlap(name, fields, dwords):
    used = {}
    for f in fields:
        for bit in range(f['width']):
            pos = f['dword'] * 32 + f['lo'] + bit
            if pos >= dwords * 32:
                fail('%s.%s runs past the structure' % (name, f['name']))
            if pos in used:
                fail('%s: %s overlaps %s' % (name, f['name'], used[pos]))
            used[pos] = f['name']


def kind(f):
    if f['lo'] == 12 and re.search(r'(PointerLow|Address)$', f['name']):
        return 'InPlace'
    return 'Value'


def default_of(struct, f):
    key = (struct, f['name'])
    if key in RESOLVED:
        return RESOLVED[key], True
    if len(f['values']) > 1:
        fail('%s.%s lists %d values and RESOLVED has none' % (struct, f['name'], len(f['values'])))
    if len(f['values']) == 1:
        return f['values'][0][0], False
    return 0, False


def main():
    text = open(source, encoding='utf-8').read()
    sections = parse(text)
    structs = []
    iecp_layout = None
    hdr = None
    gamma = None
    vertex = None
    used_resolved = set()
    for name, body in sections:
        lm = re.search(r'^Length (\d+) dwords', body, re.M)
        if name == 'VEBOX_IECP_STATE':
            iecp_layout = []
            for line in body.splitlines():
                m = re.match(r'^\| (\d+)-(\d+) \| (\w+) \|$', line.strip())
                if m:
                    iecp_layout.append((int(m.group(1)), int(m.group(2)), m.group(3)))
            continue
        if name == 'VEBOX_VERTEX_TABLE':
            m = re.search(r'^(\d+) dwords: (\d+) VEBOX_VERTEX_TABLE_ENTRY entries, one dword each', body, re.M)
            if not m or m.group(1) != m.group(2):
                fail('vertex table size')
            vertex = int(m.group(1))
            continue
        if name == 'Gamut_Expansion_Gamma_Correction':
            m = re.search(r'^(\d+) dwords: (\d+) entries of (\d+) dwords', body, re.M)
            if not m or int(m.group(1)) != int(m.group(2)) * int(m.group(3)):
                fail('gamma table size')
            entry = []
            for line in body.splitlines():
                em = re.match(r'^\| (\d+) \| (\d+):(\d+) \| (\w+) \|$', line.strip())
                if em:
                    entry.append({'name': em.group(4), 'dword': int(em.group(1)), 'lo': int(em.group(3)),
                                  'width': int(em.group(2)) - int(em.group(3)) + 1, 'values': []})
            if len(entry) != 8:
                fail('gamma entry has %d fields' % len(entry))
            check_overlap(name, entry, int(m.group(3)))
            gamma = (int(m.group(2)), int(m.group(3)), entry)
            continue
        if not lm:
            fail('%s: no length' % name)
        dwords = int(lm.group(1))
        fields = fields_of(name, body)
        if not fields:
            fail('%s: no fields' % name)
        if name == 'VEBOX_HDR_STATE':
            blocks = []
            for line in body.splitlines():
                m = re.match(r'^\| (\d+)-(\d+) \| (\d+) (\w+) entries', line.strip())
                if m:
                    blocks.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)))
            if len(blocks) != 3:
                fail('HDR state: %d blocks' % len(blocks))
            hdr = (dwords, blocks)
        check_overlap(name, fields, dwords)
        is_command = any(f['name'] == 'DwordLength' for f in fields)
        defaults = []
        for f in fields:
            if is_command:
                continue
            value, resolved = default_of(name, f)
            if resolved:
                used_resolved.add((name, f['name']))
            if value:
                defaults.append((f, value))
        header = None
        if is_command:
            header = 0
            for f in fields:
                if f['name'] == 'DwordLength':
                    if f['dword'] != 0 or f['lo'] != 0:
                        fail('%s: DwordLength not at dword 0 bit 0' % name)
                    header |= dwords - LENGTH_BIAS
                elif f['name'] in HEADER_FIELDS:
                    if f['dword'] != 0 or len(f['values']) != 1:
                        fail('%s: header field %s without one value' % (name, f['name']))
                    header |= f['values'][0][0] << f['lo']
        structs.append({'name': name, 'dwords': dwords, 'fields': fields, 'defaults': defaults, 'header': header})
    unused = set(RESOLVED) - used_resolved
    if unused:
        fail('RESOLVED entries for no field: %r' % sorted(unused))
    if iecp_layout is None or hdr is None or gamma is None or vertex is None:
        fail('missing IECP layout, HDR state, gamma table or vertex table')
    by_name = {s['name']: s for s in structs}
    at = 0
    for first, last, block in iecp_layout:
        if first != at or block not in by_name or by_name[block]['dwords'] != last - first + 1:
            fail('IECP block %s at %d-%d does not follow on or does not match its length' % (block, first, last))
        at = last + 1
    iecp_dwords = at
    hdr_dwords, hdr_blocks = hdr
    at = 0
    for first, last, count, block in hdr_blocks:
        if first != at or block not in by_name or by_name[block]['dwords'] * count != last - first + 1:
            fail('HDR block %s at %d-%d' % (block, first, last))
        at = last + 1

    out = [LICENSE, '',
           '// The VEBOX commands and state structures of docs/Hardware/Intel/XeHPG.CommandsVebox.md in the form of',
           '// IntelXeHpgCommandTables.hpp (Field), each with its documented default image (kDefaults: the non-zero fields) and the',
           '// named values of its enumerated fields. Generated by generate_vebox.py beside this file; do not edit: change the',
           '// document and generate again.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"',
           '',
           'namespace hardware::intel_xehpg::vbx {',
           '',
           '// A field and the value of a default image.',
           'struct FieldValue {',
           '  Field field;',
           '  uint32_t value;',
           '};',
           '']
    for s in structs:
        ns = namespace(s['name'])
        out.append('// %s (XeHPG.CommandsVebox.md)%s' % (s['name'], '; a command on the VECS engines' if s['header'] is not None else ''))
        out.append('namespace %s {' % ns)
        out.append('    inline constexpr uint16_t kDwords = %d;' % s['dwords'])
        if s['header'] is not None:
            out.append('    inline constexpr uint8_t kBias = %d;' % LENGTH_BIAS)
            out.append('    inline constexpr uint32_t kHeader = 0x%08x;' % s['header'])
        for f in s['fields']:
            out.append('    inline constexpr Field k%s{%d, %d, %d, FieldKind::%s};' % (ident(f['name']), f['dword'], f['lo'], f['width'],
                                                                                    kind(f)))
        for f in s['fields']:
            if f['name'] in HEADER_FIELDS:
                continue
            seen = set()
            for value, vname in f['values']:
                if vname.startswith('unnamed') or re.match(r'^\d', vname) or vname.startswith('or'):
                    continue
                cname = 'k%s%s' % (ident(f['name']), ident(vname.replace('_', ' ').title().replace(' ', '')))
                if cname in seen:
                    continue
                seen.add(cname)
                out.append('    inline constexpr uint32_t %s = %d;' % (cname, value))
        if s['header'] is None:
            if s['defaults']:
                out.append('    inline constexpr FieldValue kDefaults[] = {')
                for f, value in s['defaults']:
                    out.append('        {k%s, %du},' % (ident(f['name']), value))
                out.append('    };')
            out.append('    inline constexpr uint32_t kDefaultCount = %d;' % len(s['defaults']))
        out.append('}')
    out += ['',
            '// VEBOX_IECP_STATE: the blocks in this order, each at its first dword.',
            'namespace vebox_iecp_state {',
            '    inline constexpr uint16_t kDwords = %d;' % iecp_dwords]
    for first, last, block in iecp_layout:
        out.append('    inline constexpr uint16_t k%sAt = %d;   // %s, %d dwords' % (ident(block.lower().replace('vebox_', '').replace('_state', '').title().replace('_', '')),
                                                                         first, block, last - first + 1))
    out += ['}',
            '',
            '// VEBOX_VERTEX_TABLE: entries of one VEBOX_VERTEX_TABLE_ENTRY dword.',
            'namespace vebox_vertex_table {',
            '    inline constexpr uint16_t kDwords = %d;' % vertex,
            '}',
            '',
            '// Gamut_Expansion_Gamma_Correction: entries of the same layout; the fields below are relative to an entry.',
            'namespace gamut_expansion_gamma_correction {',
            '    inline constexpr uint16_t kEntries = %d;' % gamma[0],
            '    inline constexpr uint16_t kEntryDwords = %d;' % gamma[1],
            '    inline constexpr uint16_t kDwords = %d;' % (gamma[0] * gamma[1])]
    for f in gamma[2]:
        out.append('    inline constexpr Field k%s{%d, %d, %d, FieldKind::Value};' % (ident(f['name']), f['dword'], f['lo'], f['width']))
    out += ['}',
            '',
            '// VEBOX_HDR_STATE: the three tables, then the fields of the vebox_hdr_state namespace above.',
            'namespace vebox_hdr_layout {']
    for first, last, count, block in hdr_blocks:
        short = ident(block.lower().replace('vebox_hdr_', '').replace('_state', '').title().replace('_', ''))
        out.append('    inline constexpr uint32_t k%sAt = %d;' % (short, first))
        out.append('    inline constexpr uint32_t k%sEntries = %d;' % (short, count))
    out += ['    inline constexpr uint32_t kTrailerAt = %d;' % at,
            '}',
            '',
            '}  // namespace hardware::intel_xehpg::vbx',
            '']
    with open(target, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('generate_vebox.py: %d structures, %d fields, %d resolved defaults -> %s' %
          (len(structs), sum(len(s['fields']) for s in structs), len(used_resolved), os.path.relpath(target, repo)))


if __name__ == '__main__':
    main()
