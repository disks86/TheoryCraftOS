#!/usr/bin/env python3
# Writes QcomAicRegisters.hpp and QcomAicNnc.hpp from the Cloud AI 100 documents. Run from anywhere:
#   python3 -I src/Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/generate_tables.py
#
# QcomAicRegisters.hpp: the register tables of docs/Hardware/Qualcomm/CloudAi100.md section 5 (5.1 MHI, 5.2 BHI, 5.3 BHIe, 5.5 DBC) with their
# upper-case fields, the enumerations of 5.4, the MHI channel map of 8.1, the Sahara commands of 8.4 and the control transaction types of 10.2.5.
# QcomAicNnc.hpp: every constant, enumeration and structure layout of docs/Hardware/Qualcomm/CloudAi100.Nnc.md.
# QcomAicMetadataFb.hpp: the field IDs and scalar widths of every table of docs/Hardware/Qualcomm/CloudAi100.Metadata.md section 4, and the
# names of the fields reachable from the root table (the names a `requiredFields` entry may carry).
# Change a document and generate again; do not edit the headers by hand.
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
main_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/CloudAi100.md')).read().splitlines()
nnc_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/CloudAi100.Nnc.md')).read().splitlines()
metadata_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/CloudAi100.Metadata.md')).read().splitlines()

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
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)


def camel_field(name):
    # A field name of a structure (snake_case or camelCase) as a PascalCase constant name.
    parts = re.split(r'_+', name)
    out = ''
    for p in parts:
        if p:
            out += p[0].upper() + p[1:]
    return out


def section_lines(lines, heading_prefix):
    # The lines of the section whose heading starts with heading_prefix, up to the next heading of the same or a higher level.
    start = None
    level = 0
    for i, line in enumerate(lines):
        if start is None:
            if line.startswith('#') and line.lstrip('#').strip().startswith(heading_prefix):
                start = i + 1
                level = len(line) - len(line.lstrip('#'))
            continue
        if line.startswith('#'):
            this_level = len(line) - len(line.lstrip('#'))
            if this_level <= level:
                return lines[start:i]
    assert start is not None, heading_prefix
    return lines[start:]


def table_rows(lines):
    rows = []
    for line in lines:
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        rows.append(cells)
    return rows[1:] if rows else rows   # without the header row


# ----------------------------------------------------------------------------------------------------------------------------- registers
def register_block(heading, prefix):
    out = []
    for cells in table_rows(section_lines(main_md, heading)):
        offset_cell, name_cell, access, meaning = cells[0], cells[1], cells[2], cells[3]
        if not re.match(r'^0x[0-9a-f]+( / 0x[0-9a-f]+)?$', offset_cell):
            continue   # the arrays (CHDBOFF + 8*n, BHI_MSMHWID(n)) are written as functions in QcomAicMhiFormat.hpp
        offsets = [int(o, 16) for o in offset_cell.split(' / ')]
        names = [n.strip() for n in name_cell.split(' / ')]
        if len(offsets) == 2:
            base = names[0].rsplit('_', 1)[0]
            names = [names[0], base + '_' + names[1]]
        for offset, name in zip(offsets, names):
            fields = []
            if len(offsets) == 1:
                for m in re.finditer(r'(?<![\w:])(\d+):(\d+) ([A-Z][A-Z0-9_]+)\b', meaning):
                    hi, lo = int(m.group(1)), int(m.group(2))
                    fields.append((m.group(3), lo, hi - lo + 1))
                for m in re.finditer(r'\bbit (\d+) ([A-Z][A-Z0-9_]+)\b', meaning):
                    fields.append((m.group(2), int(m.group(1)), 1))
            out.append((prefix + pascal(name), offset, access, fields))
    return out


mhi = register_block('5.1 MHI register block', 'kMhi')
bhi = register_block('5.2 BHI registers', 'k')
bhie = register_block('5.3 BHIe registers', 'k')
dbc = register_block('5.5 DBC registers', 'kDbc')
assert len(mhi) == 30, len(mhi)
assert len(bhi) == 17, len(bhi)
assert len(bhie) == 11, len(bhie)
assert len(dbc) == 4, len(dbc)


def enum_table(heading):
    rows = []
    for cells in table_rows(section_lines(main_md, heading)):
        rows.append(cells)
    return rows


ee_rows = []
state_rows = []
in_ee = in_state = False
for line in section_lines(main_md, '5.4 MHI enumerations'):
    if line.startswith('Execution environments'):
        in_ee, in_state = True, False
        continue
    if line.startswith('MHI states'):
        in_ee, in_state = False, True
        continue
    if line.startswith('|') and not line.startswith('|---'):
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells[0] in ('Value',):
            continue
        if in_ee:
            ee_rows.append((int(cells[0], 0), cells[1]))
        elif in_state:
            state_rows.append((int(cells[0], 0), re.sub(r'\s*\(.*\)', '', cells[1])))
assert len(ee_rows) == 8 and len(state_rows) == 9, (len(ee_rows), len(state_rows))

channel_rows = []
for cells in table_rows(section_lines(main_md, '8.1 MHI channel map')):
    m = re.match(r'(\d+) / (\d+)', cells[0])
    if not m:
        continue
    channel_rows.append((int(m.group(1)), int(m.group(2)), cells[1], int(cells[2]), cells[3], cells[4] == 'yes', cells[5] == 'yes', cells[6] == 'yes'))
assert len(channel_rows) == 13, len(channel_rows)

sahara_rows = []
for cells in table_rows(section_lines(main_md, '8.4 Sahara protocol')):
    if re.match(r'^0x[0-9a-f]{2}$', cells[0]):
        sahara_rows.append((int(cells[0], 16), cells[1]))
assert len(sahara_rows) == 20, len(sahara_rows)

transaction_rows = []
for cells in table_rows(section_lines(main_md, '10.2.5 Transactions')):
    if re.match(r'^\d+$', cells[0]) and re.match(r'^[A-Z_]+$', cells[1]):
        transaction_rows.append((int(cells[0]), cells[1]))
assert len(transaction_rows) == 21, len(transaction_rows)

# 10.4 / 10.5: the DBC queue elements (offset, size, field) and the semaphore command word (bits, field).
def element_rows(heading):
    rows = []
    for cells in table_rows(section_lines(main_md, heading)):
        if len(cells) < 3 or not re.match(r'^\d+$', cells[0]):
            continue
        m = re.match(r'^`(\w+)`$', cells[2])
        if not m:
            continue   # reserved
        rows.append((m.group(1), int(cells[0]), int(cells[1])))
    return rows


request_rows = element_rows('10.4 DBC request queue element')
response_rows = element_rows('10.5 DBC response queue element')
assert len(request_rows) == 13, request_rows
assert len(response_rows) == 2, response_rows
sem_rows = []
for cells in table_rows(section_lines(main_md, '10.4 DBC request queue element')):
    m = re.match(r'^(\d+)(?::(\d+))?$', cells[0])
    if not m or len(cells) != 3 or cells[1] == 'reserved' or cells[1] == '':
        continue
    hi = int(m.group(1))
    lo = int(m.group(2)) if m.group(2) else hi
    sem_rows.append((cells[1], lo, hi - lo + 1))
assert [r[0] for r in sem_rows] == ['enable', 'inbound fence', 'outbound fence', 'command', 'sync', 'index', 'value'], sem_rows

out = [LICENSE, '',
       '// Registers and wire enumerations of the Qualcomm Cloud AI 100 (docs/Hardware/Qualcomm/CloudAi100.md): sections 5.1 to 5.5, the channel map',
       '// of 8.1, the Sahara commands of 8.4 and the control transaction types of 10.2.5. Generated by generate_tables.py beside this file from those',
       '// tables, so that the two cannot drift: change the document and generate again; do not edit this file.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::qcom_aic::reg {', '', 'using Field = driver::RegisterField;', '']


def emit_block(title, rows):
    out.append('// --- ' + title)
    for name, offset, access, fields in rows:
        out.append('inline constexpr uint32_t %s = 0x%03x;   // %s' % (name, offset, access))
        for fname, lo, bits in fields:
            out.append('inline constexpr Field %s_%s{%d, %d};' % (name, pascal(fname), lo, bits))
    out.append('')


emit_block('MHI register block (MHI BAR, offset 0), 5.1', mhi)
emit_block('BHI registers (at MHI BAR + BHIOFF), 5.2', bhi)
emit_block('BHIe registers (at MHI BAR + BHIEOFF), 5.3', bhie)
emit_block('DBC registers (DBC BAR + 0x20000 + i * 0x1000), 5.5', dbc)

out.append('// --- DBC queue elements, 10.4 (request, 64 bytes) and 10.5 (response, 4 bytes): {byte offset, size in bytes} of each field')
out.append('struct ElementField {')
out.append('  uint8_t offset, bytes;')
out.append('};')
for title, rows, size in (('Request', request_rows, 64), ('Response', response_rows, 4)):
    out.append('inline constexpr uint32_t kDbc%sBytes = %d;' % (title, size))
    for name, offset, bytes_ in rows:
        out.append('inline constexpr ElementField kDbc%s%s{%d, %d};' % (title, camel_field(name), offset, bytes_))
out.append('// The semaphore command word (sem_cmd0..3), 10.4')
for name, lo, bits in sem_rows:
    out.append('inline constexpr Field kSemCmd%s{%d, %d};' % (pascal(name), lo, bits))
out.append('')

out.append('// --- Execution environments (BHI_EXECENV, EE events), 5.4')
out.append('enum class ExecEnv : uint8_t {')
for value, name in ee_rows:
    out.append('  %s = %d,' % (pascal(name), value))
out.append('};')
out.append('inline constexpr uint32_t kExecEnvCount = %d;' % len(ee_rows))
out.append('inline constexpr const char* kExecEnvNames[kExecEnvCount] = {%s};' % ', '.join('"%s"' % n for v, n in ee_rows))
out.append('')
out.append('// --- MHI states (MHICTRL.MHISTATE, MHISTATUS.MHISTATE, state-change events), 5.4')
out.append('enum class MhiState : uint8_t {')
for value, name in state_rows:
    out.append('  %s = 0x%x,' % (pascal(name), value))
out.append('};')
out.append('')
out.append('// --- MHI channel map, 8.1 (the host-to-device channel of a pair; the device-to-host one is the next number)')
out.append('enum class ChannelEnv : uint8_t { Sbl, Amss };')
out.append('struct ChannelPair {')
out.append('  uint8_t uplink, downlink;')
out.append('  const char* name;')
out.append('  uint16_t elements;')
out.append('  ChannelEnv env;')
out.append('  bool aic100, aic200, aic200_vf;')
out.append('};')
out.append('inline constexpr ChannelPair kChannelPairs[] = {')
for ul, dl, name, elements, env, a100, a200, avf in channel_rows:
    out.append('    {%d, %d, "%s", %d, ChannelEnv::%s, %s, %s, %s},' % (ul, dl, name, elements, pascal(env), str(a100).lower(), str(a200).lower(), str(avf).lower()))
out.append('};')
out.append('inline constexpr uint32_t kChannelPairCount = %d;' % len(channel_rows))
for ul, dl, name, elements, env, a100, a200, avf in channel_rows:
    out.append('inline constexpr uint32_t kChannel%s = %d;   // uplink; downlink is + 1' % (pascal(name.replace('QAIC_', '')), ul))
out.append('')
out.append('// --- Sahara commands, 8.4')
out.append('enum class SaharaCmd : uint32_t {')
for value, name in sahara_rows:
    out.append('  %s = 0x%02x,' % (pascal(name), value))
out.append('};')
out.append('')
out.append('// --- Control transaction types, 10.2.5 (shared by the user interface and the wire)')
out.append('enum class Transaction : uint32_t {')
for value, name in transaction_rows:
    out.append('  %s = %d,' % (pascal(name), value))
out.append('};')
out.append('')
out.append('}  // namespace hardware::qcom_aic::reg')
out.append('')
open(os.path.join(root, 'QcomAicRegisters.hpp'), 'w').write('\n'.join(out))

# ----------------------------------------------------------------------------------------------------------------------------- NNC
symbols = {'INT_MAX': 0x7fffffff, 'INT_MIN': -0x80000000, 'UINT8_MAX': 0xff}


def evaluate(text):
    text = text.strip('`').strip()
    expr = text
    for name in sorted(symbols, key=len, reverse=True):
        expr = re.sub(r'\b%s\b' % name, '(%d)' % symbols[name], expr)
    assert re.match(r'^[\s0-9xa-fA-F()+\-*]+$', expr), text
    return int(eval(expr, {'__builtins__': {}}))


nnc_out = [LICENSE, '',
           '// The NNC message reference of the Qualcomm Cloud AI 100 (docs/Hardware/Qualcomm/CloudAi100.Nnc.md): every constant, every enumeration and',
           '// the byte layout of every structure. Generated by generate_tables.py beside this file; do not edit. A structure is a struct of constants:',
           '// kStructBytes, kStructAlign, one k<Field> offset per field and, for arrays, k<Field>Bytes.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::qcom_aic::nnc {', '']
constants = table_rows(section_lines(nnc_md, 'Constants'))
nnc_out.append('// --- Constants')
for cells in constants:
    name = cells[0].strip('`')
    value = evaluate(cells[1])
    symbols[name] = value
    # SCREAMING_CASE names become PascalCase (MANAGE_MAX_MSG_LENGTH: kManageMaxMsgLength); mixed-case names keep their capitals.
    cname = pascal(name) if name == name.upper() else camel_field(name)
    nnc_out.append('inline constexpr int64_t k%s = %d;' % (cname, value))
nnc_out.append('')
enum_count = 0
current = None
enum_lines = section_lines(nnc_md, 'Enumerations')
for line in enum_lines:
    if line.startswith('### '):
        current = line[4:].strip()
        nnc_out.append('// --- ' + current)
        enum_count += 1
        continue
    if line.startswith('| `') and current:
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        name = cells[0].strip('`')
        value = evaluate(cells[1])
        symbols[name] = value
        nnc_out.append('inline constexpr int32_t k%s = %d;' % (pascal(name), value))
nnc_out.append('')
assert enum_count == 9, enum_count

struct_count = 0
seen = set()
for i, line in enumerate(nnc_md):
    if not line.startswith('### '):
        continue
    title = line[4:].strip()
    body = section_lines(nnc_md[i:], title)
    size_line = next((l for l in body if l.startswith('Size ')), None)
    if size_line is None:
        continue
    m = re.match(r'Size (\d+) bytes, alignment (\d+)\.', size_line)
    assert m, size_line
    type_name = pascal(title.replace('union ', 'union_'))
    if type_name in seen:
        continue
    seen.add(type_name)
    struct_count += 1
    nnc_out.append('struct %s {   // %s' % (type_name, title))
    nnc_out.append('  static constexpr uint32_t kStructBytes = %s;' % m.group(1))
    nnc_out.append('  static constexpr uint32_t kStructAlign = %s;' % m.group(2))
    used = set()
    for cells in table_rows(body):
        om = re.match(r'(\d+) \(0x[0-9a-f]+\)', cells[0])
        if not om:
            continue
        field = cells[2].strip('`')
        ftype = cells[1].strip('`')
        cname = camel_field(field)
        while cname in used:
            cname += '_'
        used.add(cname)
        nnc_out.append('  static constexpr uint32_t k%s = %s;   // %s' % (cname, om.group(1), ftype))
        am = re.search(r'\[(\d+)\]$', ftype)
        if am:
            base = ftype[:am.start()]
            unit = {'char': 1, 'uint8_t': 1, 'int8_t': 1, 'uint16_t': 2, 'int16_t': 2, 'uint32_t': 4, 'int32_t': 4, 'int': 4, 'uint64_t': 8, 'int64_t': 8}.get(base)
            if unit:
                nnc_out.append('  static constexpr uint32_t k%sBytes = %d;' % (cname, unit * int(am.group(1))))
    nnc_out.append('};')
nnc_out.append('')
nnc_out.append('inline constexpr uint32_t kStructureCount = %d;' % struct_count)
nnc_out.append('')
nnc_out.append('}  // namespace hardware::qcom_aic::nnc')
nnc_out.append('')
open(os.path.join(root, 'QcomAicNnc.hpp'), 'w').write('\n'.join(nnc_out))

# ----------------------------------------------------------------------------------------------------------------------------- metadata_fb
FB_SCALAR_BYTES = {'bool': 1, 'byte': 1, 'ubyte': 1, 'int8': 1, 'uint8': 1, 'short': 2, 'ushort': 2, 'int16': 2, 'uint16': 2, 'int': 4, 'uint': 4,
                   'int32': 4, 'uint32': 4, 'float': 4, 'long': 8, 'ulong': 8, 'int64': 8, 'uint64': 8, 'double': 8}
fb_lines = section_lines(metadata_md, '4. FlatBuffers metadata')
fb_tables = {}   # table name -> [(id, field, type)]
order = []
current = None
for line in fb_lines:
    m = re.match(r'### table `(\w+)`', line)
    if m:
        current = m.group(1)
        fb_tables[current] = []
        order.append(current)
        continue
    if line.startswith('### '):
        current = None
        continue
    if current is None or not line.startswith('|') or line.startswith('|---'):
        continue
    cells = [c.strip() for c in line.strip().strip('|').split('|')]
    if not cells[0].isdigit():
        continue
    fid, slot, field, ftype = int(cells[0]), int(cells[1]), cells[2].strip('`'), cells[3].strip('`')
    assert slot == 4 + 2 * fid, (current, field)
    assert fid == len(fb_tables[current]), (current, field)
    fb_tables[current].append((fid, field, ftype))
assert 'Metadata' in fb_tables

fb_out = [LICENSE, '',
          '// The FlatBuffers metadata of a Cloud AI 100 network (docs/Hardware/Qualcomm/CloudAi100.Metadata.md section 4, namespace AicMetadataFlat).',
          '// Generated by generate_tables.py beside this file; do not edit. A table is a struct of constants: one k<Field> field ID per field (its',
          '// vtable slot is at byte 4 + 2 * ID), k<Field>Bytes for a scalar field, and kFieldCount. kKnownFields names every field reachable from the',
          '// root table in the form a `requiredFields` entry uses (`AicMetadataFlat_Metadata->dmaRequests->size`).',
          '#pragma once', '#include <stdint.h>', '', 'namespace hardware::qcom_aic::mdfb {', '']
for name in order:
    fb_out.append('struct %s {   // table %s' % (name, name))
    for fid, field, ftype in fb_tables[name]:
        cname = camel_field(field)
        fb_out.append('  static constexpr uint16_t k%s = %d;   // %s' % (cname, fid, ftype))
        if ftype in FB_SCALAR_BYTES:
            fb_out.append('  static constexpr uint8_t k%sBytes = %d;' % (cname, FB_SCALAR_BYTES[ftype]))
    fb_out.append('  static constexpr uint16_t kFieldCount = %d;' % len(fb_tables[name]))
    fb_out.append('};')
known = []


def walk(table, path):
    for fid, field, ftype in fb_tables[table]:
        here = path + '->' + field
        known.append(here)
        inner = ftype.strip('[]')
        if inner in fb_tables:
            walk(inner, here)


walk('Metadata', 'AicMetadataFlat_Metadata')
fb_out.append('')
fb_out.append('inline constexpr const char* kKnownFields[] = {')
for k in known:
    fb_out.append('    "%s",' % k)
fb_out.append('};')
fb_out.append('inline constexpr uint32_t kKnownFieldCount = %d;' % len(known))
fb_out.append('')
fb_out.append('}  // namespace hardware::qcom_aic::mdfb')
fb_out.append('')
open(os.path.join(root, 'QcomAicMetadataFb.hpp'), 'w').write('\n'.join(fb_out))
print('QcomAicRegisters.hpp: %d registers; QcomAicNnc.hpp: %d structures; QcomAicMetadataFb.hpp: %d tables, %d known fields' %
      (len(mhi) + len(bhi) + len(bhie) + len(dbc), struct_count, len(order), len(known)))
