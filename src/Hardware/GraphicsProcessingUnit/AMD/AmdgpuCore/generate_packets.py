#!/usr/bin/env python3
# Writes AmdCorePacketTables.hpp from docs/Hardware/AMD/AmdgpuCore.Packets.md: the PM4 type-3 opcodes and control fields of GFX9 and of
# GFX10 and later, the opcodes user mode knows, and for every SDMA version its opcodes, sub-opcodes, GCR control bits, every field of every
# packet, and one SdmaLayout: the fields the kernel's own SDMA packets (AmdgpuCore.md 10.8) use, so that one encoder serves every version.
# Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/generate_packets.py
# The output is checked in; change the document and generate again, never edit the header by hand.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs', 'Hardware', 'AMD', 'AmdgpuCore.Packets.md')).read()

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
    sys.stderr.write('generate_packets.py: ' + message + '\n')
    sys.exit(1)


def pascal(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[_ ]+', name) if part)


def snake(name):
    s = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    if s[:1].isdigit():
        s = 'p_' + s
    return s


# --- split into sections --------------------------------------------------------------------------------------------------------------
sections = []
cur = None
for line in md.splitlines():
    m = re.match(r'## (.+)$', line)
    if m:
        cur = [m.group(1).strip(), []]
        sections.append(cur)
        continue
    if cur is not None:
        cur[1].append(line)


def section(prefix):
    for heading, lines in sections:
        if heading.startswith(prefix):
            return heading, lines
    fail('no section "%s"' % prefix)


# --- PM4 ----------------------------------------------------------------------------------------------------------------------------
def parse_pm4_fields(text):
    """Control fields of one packet: (kind, name, a, b) with kind 'field' (shift, bits), 'shift' (shift, None), 'value' (value, None)."""
    items = []
    for raw in text.split(';'):
        item = raw.strip()
        if not item:
            continue
        m = re.match(r'^(\w+) \[(\d+)(?::(\d+))?\]$', item)
        if m:
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) is not None else hi
            items.append(('field', m.group(1), lo, hi - lo + 1))
            continue
        m = re.match(r'^(\w+) bit (\d+)$', item)
        if m:
            items.append(('field', m.group(1), int(m.group(2)), 1))
            continue
        m = re.match(r'^(\w+) from bit (\d+)$', item)
        if m:
            items.append(('shift', m.group(1), int(m.group(2)), None))
            continue
        m = re.match(r'^(\w+) = (0x[0-9A-Fa-f]+|\d+)$', item)
        if m:
            items.append(('value', m.group(1), int(m.group(2), 0), None))
            continue
        m = re.match(r'^(\w+) value (0x[0-9A-Fa-f]+) \(', item)
        if m:
            items.append(('value', m.group(1), int(m.group(2), 0), None))
            continue
        m = re.match(r'^(\w+) `\(+\(unsigned\)\(x\)\)+(?: & 0X([0-9A-Fa-f]+)\))? << (\d+)\)`$', item)
        if m:
            mask = int(m.group(2), 16) if m.group(2) else 0xFFFFFFFF
            bits = mask.bit_length()
            if mask != (1 << bits) - 1:
                fail('mask that is not a field: ' + item)
            items.append(('field', m.group(1), int(m.group(3)), min(bits, 32 - int(m.group(3)))))
            continue
        fail('PM4 field not understood: "%s"' % item)
    return items


def parse_pm4_table(lines, with_fields):
    rows = []
    for line in lines:
        if with_fields:
            m = re.match(r'^\| (0x[0-9A-F]{2}) \| (\w+) \| (.*) \|$', line)
        else:
            m = re.match(r'^\| (0x[0-9A-F]{2}) \| (\w+) \|$', line)
        if not m:
            continue
        fields = parse_pm4_fields(m.group(3)) if with_fields else []
        rows.append((int(m.group(1), 16), m.group(2), fields))
    if not rows:
        fail('empty PM4 table')
    return rows


pm4_gfx10 = parse_pm4_table(section('PM4 type-3 packets, GFX10')[1], True)
pm4_gfx9 = parse_pm4_table(section('PM4 type-3 packets, GFX9')[1], True)
pm4_user = parse_pm4_table(section('PM4 type-3 opcodes known to user mode')[1], False)


def emit_pm4(ns, heading, rows, out):
    out.append('// --- %s' % heading)
    out.append('namespace %s {' % ns)
    out.append('inline constexpr Pm4Opcode kOpcodes[] = {')
    for opcode, name, _ in rows:
        out.append('    {0x%02X, "%s"},' % (opcode, name))
    out.append('};')
    seen_packets = set()
    for opcode, name, fields in rows:
        if name in seen_packets:
            fail('%s: packet %s twice' % (ns, name))
        seen_packets.add(name)
        out.append('namespace %s {' % snake(name))
        out.append('inline constexpr uint8_t kOpcode = 0x%02X;' % opcode)
        emitted = {}
        for kind, fname, a, b in fields:
            if kind == 'field':
                ident, text = 'k' + pascal(fname), 'inline constexpr Field k%s{%d, %d};' % (pascal(fname), a, b)
            elif kind == 'shift':
                ident, text = 'k' + pascal(fname) + 'Shift', 'inline constexpr uint32_t k%sShift = %d;' % (pascal(fname), a)
            else:
                ident, text = 'k' + pascal(fname), 'inline constexpr uint32_t k%s = 0x%X;' % (pascal(fname), a)
            if ident in emitted:
                if emitted[ident] != text:
                    # The same name with another meaning (a value and a field): keep both, the second with its kind spelled out.
                    ident2 = ident + ('Value' if kind == 'value' else 'Field')
                    text2 = text.replace(ident + '{', ident2 + '{').replace(ident + ' =', ident2 + ' =')
                    if ident2 in emitted:
                        fail('%s.%s: %s defined three ways' % (ns, name, ident))
                    emitted[ident2] = text2
                    out.append(text2)
                continue
            emitted[ident] = text
            out.append(text)
        out.append('}  // namespace %s' % snake(name))
    out.append('}  // namespace %s' % ns)
    out.append('')


# --- SDMA ---------------------------------------------------------------------------------------------------------------------------
def sdma_slug(heading):
    m = re.match(r'SDMA packets, SDMA (\d+)\.(\w+)', heading)
    if not m:
        fail('SDMA heading ' + heading)
    minor = m.group(2)
    return 'sdma_%s' % m.group(1) if minor == 'x' else 'sdma_%s_%s' % (m.group(1), minor)


def parse_pairs(text):
    pairs = []
    for item in text.split(','):
        item = item.strip().rstrip('.')
        if not item:
            continue
        m = re.match(r'^(\w+) (\d+)$', item)
        if not m:
            fail('opcode pair not understood: "%s"' % item)
        pairs.append((m.group(1), int(m.group(2))))
    return pairs


sdma = []   # (heading, slug, opcodes, subops, gcr, packets[(name, [(dword, word, [(field, lo, bits)])])])
for heading, lines in sections:
    if not heading.startswith('SDMA packets'):
        continue
    opcodes, subops, gcr, packets = [], [], [], []
    for line in lines:
        m = re.match(r'^Opcodes \(header bits 7:0\): (.*)$', line)
        if m:
            opcodes = parse_pairs(m.group(1))
            continue
        m = re.match(r'^Sub-opcodes \(header bits 15:8\): (.*)$', line)
        if m:
            subops = parse_pairs(m.group(1))
            continue
        m = re.match(r'^GCR control bits: (.*)$', line)
        if m:
            for item in m.group(1).rstrip('.').split(','):
                item = item.strip()
                fm = re.match(r'^(\w+) bit (\d+)$', item)
                if fm:
                    gcr.append((fm.group(1), int(fm.group(2)), 1))
                    continue
                fm = re.match(r'^(\w+) \[(\d+):(\d+)\]$', item)
                if fm:
                    gcr.append((fm.group(1), int(fm.group(3)), int(fm.group(2)) - int(fm.group(3)) + 1))
                    continue
                fail('GCR bit not understood: ' + item)
            continue
        m = re.match(r'^\| ([A-Z][A-Z0-9_ ]*?)? *\| (\d+) \| (\w+) \| (.*) \|$', line)
        if not m:
            continue
        if m.group(1):
            packets.append((m.group(1).strip(), []))
        if not packets:
            fail('dword before any packet in ' + heading)
        fields = []
        for fm in re.finditer(r'(\w+)\[(\d+)(?::(\d+))?\]', m.group(4)):
            hi = int(fm.group(2))
            lo = int(fm.group(3)) if fm.group(3) is not None else hi
            if hi < lo or hi > 31:
                fail('bad SDMA field ' + fm.group(0))
            fields.append((fm.group(1), lo, hi - lo + 1))
        packets[-1][1].append((int(m.group(2)), m.group(3), fields))
    if not opcodes or not packets:
        fail('incomplete SDMA section ' + heading)
    sdma.append((heading, sdma_slug(heading), opcodes, subops, gcr, packets))

# The fields the kernel's SDMA packets use (role -> packet, field). A field a version does not have stays {0, 0, 0} (absent).
LAYOUT = [
    ('nop_count', 'NOP', 'count'),
    ('copy_count', 'COPY_LINEAR', 'count'),
    ('copy_tmz', 'COPY_LINEAR', 'tmz'),
    ('copy_src_lo', 'COPY_LINEAR', 'src_addr_31_0'),
    ('copy_dst_lo', 'COPY_LINEAR', 'dst_addr_31_0'),
    ('write_tmz', 'WRITE_UNTILED', 'tmz'),
    ('write_dst_lo', 'WRITE_UNTILED', 'dst_addr_31_0'),
    ('write_count', 'WRITE_UNTILED', 'count'),
    ('write_data0', 'WRITE_UNTILED', 'data0'),
    ('indirect_vmid', 'INDIRECT', 'vmid'),
    ('indirect_priv', 'INDIRECT', 'priv'),
    ('indirect_base_lo', 'INDIRECT', 'ib_base_31_0'),
    ('indirect_size', 'INDIRECT', 'ib_size'),
    ('indirect_csa_lo', 'INDIRECT', 'csa_addr_31_0'),
    ('fence_mtype', 'FENCE', 'mtype'),
    ('fence_addr_lo', 'FENCE', 'addr_31_0'),
    ('fence_data', 'FENCE', 'data'),
    ('trap_int_context', 'TRAP', 'int_context'),
    ('poll_hdp_flush', 'POLL_REGMEM', 'hdp_flush'),
    ('poll_func', 'POLL_REGMEM', 'func'),
    ('poll_mem_poll', 'POLL_REGMEM', 'mem_poll'),
    ('poll_addr_lo', 'POLL_REGMEM', 'addr_31_0'),
    ('poll_value', 'POLL_REGMEM', 'value'),
    ('poll_mask', 'POLL_REGMEM', 'mask'),
    ('poll_interval', 'POLL_REGMEM', 'interval'),
    ('poll_retry_count', 'POLL_REGMEM', 'retry_count'),
    ('srbm_byte_en', 'SRBM_WRITE', 'byte_en'),
    ('srbm_addr', 'SRBM_WRITE', 'addr'),
    ('srbm_data', 'SRBM_WRITE', 'data'),
    ('fill_size', 'CONSTANT_FILL', 'fillsize'),
    ('fill_dst_lo', 'CONSTANT_FILL', 'dst_addr_31_0'),
    ('fill_data', 'CONSTANT_FILL', 'src_data_31_0'),
    ('fill_count', 'CONSTANT_FILL', 'count'),
    ('timestamp_addr_lo', 'TIMESTAMP_GET_GLOBAL', 'write_addr_31_3'),
    ('vm_inv_gfx_eng', 'VM_INVALIDATION', 'gfx_eng_id'),
    ('vm_inv_mm_eng', 'VM_INVALIDATION', 'mm_eng_id'),
    ('vm_inv_req', 'VM_INVALIDATION', 'invalidatereq'),
    ('vm_inv_range_lo', 'VM_INVALIDATION', 'addressrangelo'),
    ('vm_inv_ack', 'VM_INVALIDATION', 'invalidateack'),
    ('vm_inv_range_hi', 'VM_INVALIDATION', 'addressrangehi'),
]
# Every version must have these (the ring, fence and test packets of 10.8 and 10.10).
LAYOUT_REQUIRED = ['nop_count', 'copy_count', 'write_dst_lo', 'write_count', 'write_data0', 'indirect_vmid', 'indirect_base_lo',
                   'indirect_size', 'fence_addr_lo', 'fence_data', 'trap_int_context', 'poll_hdp_flush', 'poll_func', 'poll_mem_poll',
                   'poll_addr_lo', 'poll_value', 'poll_mask', 'poll_interval', 'poll_retry_count', 'srbm_byte_en', 'srbm_addr',
                   'srbm_data', 'fill_count', 'fill_data']
OPCODES_USED = ['NOP', 'COPY', 'WRITE', 'INDIRECT', 'FENCE', 'TRAP', 'POLL_REGMEM', 'CONST_FILL', 'TIMESTAMP', 'SRBM_WRITE']
SUBOPS_USED = ['COPY_LINEAR', 'WRITE_LINEAR', 'TIMESTAMP_GET_GLOBAL', 'VM_INVALIDATION']

# --- emit ---------------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// The PM4 and SDMA packet tables of docs/Hardware/AMD/AmdgpuCore.Packets.md: PM4 type-3 opcodes and control fields of GFX9 and of',
       '// GFX10 and later, the opcodes user mode knows, and for each SDMA version its opcodes, sub-opcodes, GCR bits and every packet field,',
       '// with one SdmaLayout per version for the packets the kernel itself emits. Generated by generate_packets.py beside this file: change',
       '// the document and generate again; do not edit this file.',
       '//',
       '// PM4: a Field is {shift, bits} inside the control dword it belongs to (the dword is given by AmdgpuCore.md section 10); a "Shift"',
       '// constant is a field the document gives only by its first bit; other constants are values. SDMA: an SdmaField is {dword, shift, bits}',
       '// inside the packet; bits == 0 means the version does not have the field.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/Driver/RegisterSpace.hpp"',
       '',
       'namespace hardware::amd_core::packet {',
       '',
       'using Field = driver::RegisterField;',
       'struct Pm4Opcode {',
       '  uint8_t opcode;',
       '  const char* name;',
       '};',
       'struct SdmaField {',
       '  uint8_t dword = 0;',
       '  uint8_t shift = 0;',
       '  uint8_t bits = 0;',
       '  constexpr bool present() const { return bits != 0; }',
       '  constexpr uint32_t mask() const { return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u) << shift; }',
       '  constexpr uint32_t place(uint32_t value) const { return bits >= 32 ? value : (value & ((1u << bits) - 1u)) << shift; }',
       '  constexpr bool fits(uint64_t value) const { return bits != 0 && (bits >= 32 ? value <= 0xFFFFFFFFull : value < (1ull << bits)); }',
       '};',
       '']
emit_pm4('pm4_gfx10', 'PM4 type-3 packets, GFX10 and later (GC 10.x, 11.x, 12.x)', pm4_gfx10, out)
emit_pm4('pm4_gfx9', 'PM4 type-3 packets, GFX9 (GC 9.x)', pm4_gfx9, out)
out.append('// --- PM4 type-3 opcodes known to user mode')
out.append('namespace pm4_user {')
out.append('inline constexpr Pm4Opcode kOpcodes[] = {')
for opcode, name, _ in pm4_user:
    out.append('    {0x%02X, "%s"},' % (opcode, name))
out.append('};')
out.append('}  // namespace pm4_user')
out.append('')

out.append('// The SDMA fields the kernel\'s own packets use (AmdgpuCore.md 10.8, 10.10), and the opcodes and sub-opcodes they are sent with.')
out.append('struct SdmaLayout {')
out.append('  const char* name;')
for o in OPCODES_USED:
    out.append('  uint8_t op_%s;' % o.lower())
out.append('  uint8_t op_gpuvm_inv;   // 0xFF: no GPUVM_INV opcode')
for s in SUBOPS_USED:
    out.append('  uint8_t sub_%s;   // 0xFF: absent' % s.lower())
for role, _, _ in LAYOUT:
    out.append('  SdmaField %s;' % role)
out.append('};')
out.append('')

field_total = 0
for heading, slug, opcodes, subops, gcr, packets in sdma:
    out.append('// --- %s' % heading)
    out.append('namespace %s {' % slug)
    seen = set()
    for name, value in opcodes:
        ident = 'kOp' + pascal(name)
        if ident in seen:
            fail('%s: opcode %s twice' % (slug, name))
        seen.add(ident)
        out.append('inline constexpr uint8_t %s = %d;' % (ident, value))
    for name, value in subops:
        ident = 'kSub' + pascal(name)
        if ident in seen:
            fail('%s: sub-opcode %s twice' % (slug, name))
        seen.add(ident)
        out.append('inline constexpr uint8_t %s = %d;' % (ident, value))
    for name, shift, bits in gcr:
        out.append('inline constexpr Field kGcr%s{%d, %d};' % (pascal(name), shift, bits))
    packet_names = set()
    for pname, dwords in packets:
        ns = snake(pname)
        if ns in packet_names:
            fail('%s: packet %s twice' % (slug, pname))
        packet_names.add(ns)
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kDwords = %d;' % (max(d for d, _, _ in dwords) + 1))
        idents = set()
        for dword, word, fields in dwords:
            for fname, lo, bits in fields:
                ident = 'k' + pascal(fname)
                if ident in idents:
                    ident = ident + 'Dw%d' % dword
                if ident in idents:
                    fail('%s.%s: field %s twice in dword %d' % (slug, pname, fname, dword))
                idents.add(ident)
                out.append('inline constexpr SdmaField %s{%d, %d, %d};' % (ident, dword, lo, bits))
                field_total += 1
        out.append('}  // namespace %s' % ns)
    # The layout.
    op = dict(opcodes)
    sub = dict(subops)
    by_packet = {}
    for pname, dwords in packets:
        by_packet[pname] = {}
        for dword, word, fields in dwords:
            for fname, lo, bits in fields:
                by_packet[pname].setdefault(fname, (dword, lo, bits))
    out.append('inline constexpr SdmaLayout kLayout = {')
    out.append('    "%s",' % slug)
    for o in OPCODES_USED:
        if o not in op:
            fail('%s has no opcode %s' % (slug, o))
        out.append('    %d,' % op[o])
    out.append('    %s,' % (op['GPUVM_INV'] if 'GPUVM_INV' in op else '0xFF'))
    for s in SUBOPS_USED:
        out.append('    %s,' % (sub[s] if s in sub else '0xFF'))
    for role, pname, fname in LAYOUT:
        found = by_packet.get(pname, {}).get(fname)
        if found is None and role in LAYOUT_REQUIRED:
            fail('%s has no %s.%s' % (slug, pname, fname))
        out.append('    %s,' % ('SdmaField{%d, %d, %d}' % found if found else 'SdmaField{}'))
    out.append('};')
    out.append('}  // namespace %s' % slug)
    out.append('')

out.append('inline constexpr uint32_t kSdmaFieldCount = %d;' % field_total)
out.append('')
out.append('}  // namespace hardware::amd_core::packet')
out.append('')
open(os.path.join(here, 'AmdCorePacketTables.hpp'), 'w').write('\n'.join(out))
print('AmdCorePacketTables.hpp: %d GFX10 / %d GFX9 / %d user PM4 opcodes, %d SDMA versions, %d SDMA fields' %
      (len(pm4_gfx10), len(pm4_gfx9), len(pm4_user), len(sdma), field_total))
