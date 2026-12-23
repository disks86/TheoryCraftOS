#!/usr/bin/env python3
# Writes AdrenoCsTables.hpp from docs/Hardware/Qualcomm/AdrenoCommandStream.Opcodes.md and AdrenoCommandStream.Packets.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/generate_tables.py
# The output is checked in; change the documents and generate again, never edit the header by hand.
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
opcodes_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoCommandStream.Opcodes.md')).read()
packets_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoCommandStream.Packets.md')).read()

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
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    parts = re.split(r'[^A-Za-z0-9]+', name)
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts if p)


def generations(text):
    # "all", "A5XX-", "A2XX-A4XX", "A6XX" -> (first, last) generation numbers 2..8.
    text = text.strip()
    if text == 'all':
        return 2, 8
    m = re.match(r'^A(\d)XX(-)?(?:A(\d)XX)?$', text)
    if not m:
        fail('bad generation range %r' % text)
    first = int(m.group(1))
    if m.group(2) is None:
        return first, first
    return first, int(m.group(3)) if m.group(3) else 8


# --- Opcodes ---------------------------------------------------------------------------------------------------------------------------------------
opcodes = []
for m in re.finditer(r'^\| (0x[0-9a-f]{2}) \| (\w+) \| ([\w-]+) \| [^|]* \| ([^|]*) \|$', opcodes_md, re.M):
    first, last = generations(m.group(3))
    opcodes.append((int(m.group(1), 16), m.group(2), first, last, m.group(4).strip()))
if len(opcodes) != 144:
    fail('expected 144 opcodes, found %d' % len(opcodes))
names = [o[1] for o in opcodes]
if len(set(names)) != len(names):
    fail('opcode names are not unique')

# --- Events and enums (both companions: "### Enum `x`" and "### PACKET: enum `x`") ------------------------------------------------------------------
events = []
section = opcodes_md.split('## Events', 1)[1].split('## Other enums', 1)[0]
for m in re.finditer(r'^\| (0x[0-9a-f]{2}) \| (\w+) \| ([\w-]+) \|$', section, re.M):
    first, last = generations(m.group(3))
    events.append((int(m.group(1), 16), m.group(2), first, last))
if len(events) != 72:
    fail('expected 72 events, found %d' % len(events))
if len(set(e[1] for e in events)) != len(events):
    fail('event names are not unique')

enums = {}
for md in (opcodes_md, packets_md):
    for block in re.split(r'^### ', md, flags=re.M)[1:]:
        title = block.splitlines()[0]
        m = re.search(r'[Ee]num `(\w+)`$', title)
        if not m:
            continue
        values = []
        for row in re.finditer(r'^\| (0x[0-9a-f]+|\d+|\(none\)) \| (\w+) \| [\w-]+ \|$', block, re.M):
            if row.group(1) == '(none)':
                continue
            values.append((int(row.group(1), 0), row.group(2)))
        if not values:
            fail('enum %s has no values' % m.group(1))
        if m.group(1) in enums and enums[m.group(1)] != values:
            fail('enum %s is given twice with different values' % m.group(1))
        enums[m.group(1)] = values

# --- Packet payload fields -------------------------------------------------------------------------------------------------------------------------
# One row: | Dword | Field | Bits | Type / enum | Valid for |. Dword is "n", "n-m" (a 64-bit value, low dword first) or "0+S*n+k" (entry n of a repeated
# group of S dwords). Bits are "hi:lo", "b" or "63:0 (lo dword first)".
packets = []   # (packet name, section title, [fields], stride, repeats)
for block in re.split(r'^### ', packets_md, flags=re.M)[1:]:
    title = block.splitlines()[0].strip()
    if ':' in title or title.startswith('Bitset'):
        continue
    fields = []
    scope = 'all'   # the generation range of the last row limited to one: the rows selected by a field value below it belong to it
    stride = 0
    repeats = 0
    for row in re.finditer(r'^\| ([^|]+) \| ([^|]+) \| ([^|]*) \| ([^|]*) \| ([^|]+) \|$', block, re.M):
        dword, field, bits, kind, valid = [c.strip() for c in row.groups()]
        if dword in ('Dword', '---') or dword.startswith('---'):
            continue
        m = re.match(r'^0\+(\d+)\*n$', dword)
        if m:
            stride = int(m.group(1))
            r = re.search(r'repeated up to (\d+) times', field)
            repeats = int(r.group(1)) if r else 0
            continue
        m = re.match(r'^0\+(\d+)\*n\+(\d+)(?:-(\d+))?$', dword)
        if m:
            index = int(m.group(2))
        else:
            m = re.match(r'^(\d+)(?:-(\d+))?$', dword)
            if not m:
                fail('%s: bad dword %r' % (title, dword))
            index = int(m.group(1))
        m = re.match(r'^(\d+)(?::(\d+))?', bits)
        if not m:
            fail('%s: bad bits %r' % (title, bits))
        high = int(m.group(1))
        low = int(m.group(2)) if m.group(2) is not None else high
        width = high - low + 1
        name = re.sub(r'^\d+\.', '', field)
        if re.match(r'^\d+$', name):
            name = 'DWORD%s' % name
        if valid != 'all' and '=' not in valid:
            scope = valid
        fields.append([name, index, low, width, valid, kind, scope])
    if not fields:
        continue
    # Names must be unique within a packet: qualify the ones that collide by what they are valid for, then by dword.
    def qualifier(valid):
        if '=' in valid:
            return pascal(valid.split('=', 1)[1])
        if valid == 'all':
            return ''
        first, last = generations(valid)
        return 'A%dxx' % first if last == 8 or first == last else 'A%dxxA%dxx' % (first, last)
    counts = {}
    for f in fields:
        counts[f[0]] = counts.get(f[0], 0) + 1
    out = []
    for f in fields:
        name = pascal(f[0])
        if counts[f[0]] > 1:
            name += qualifier(f[4])
        out.append([name] + f[1:])
    seen = {}
    for f in out:
        seen[f[0]] = seen.get(f[0], 0) + 1
    for f in out:
        if seen[f[0]] > 1:
            f[0] = '%s64' % f[0] if f[3] == 64 else '%sDw%d' % (f[0], f[1])
    seen = {}
    for f in out:
        seen[f[0]] = seen.get(f[0], 0) + 1
    for f in out:
        if seen[f[0]] > 1 and f[6] != 'all':
            f[0] += qualifier(f[6])
    final = [f[0] for f in out]
    if len(set(final)) != len(final):
        fail('%s: field names still collide: %s' % (title, final))
    packets.append((title, out, stride, repeats))

field_count = sum(len(p[1]) for p in packets)

# --- Inline bitsets ("### Bitset `x`": | Bits | Field | Type / enum | Valid for |) -----------------------------------------------------------------
bitsets = []   # (name, [(field, low, width)])
for block in re.split(r'^### ', packets_md, flags=re.M)[1:]:
    m = re.match(r'^Bitset `(\w+)`', block.splitlines()[0].strip())
    if not m:
        continue
    fields = []
    for row in re.finditer(r'^\| (\d+)(?::(\d+))? \| (\w+) \| [^|]* \| [^|]+ \|$', block, re.M):
        high = int(row.group(1))
        low = int(row.group(2)) if row.group(2) is not None else high
        fields.append((pascal(row.group(3)), low, high - low + 1))
    if not fields:
        fail('bitset %s has no fields' % m.group(1))
    bitsets.append((m.group(1), fields))
if len(bitsets) != 2:
    fail('expected 2 bitsets, found %d' % len(bitsets))

# --- Output ----------------------------------------------------------------------------------------------------------------------------------------
o = [LICENSE, '',
     '// The CP opcodes, pipeline events, enums and packet payload fields of the Adreno command processor, all generations: every entry of',
     '// docs/Hardware/Qualcomm/AdrenoCommandStream.Opcodes.md and .Packets.md. Generated from those tables by generate_tables.py beside this file, so',
     '// that the two cannot drift: change the documents and generate again; do not edit this file.',
     '//',
     '// Generation ranges are generation numbers (2 = A2xx ... 8 = A8xx, 8 also standing for "and later"). The same number names different packets',
     '// and events in different generations: look a number up with the generation in hand (AdrenoCsPm4.hpp, opcode_name() and event_name()).',
     '#pragma once', '#include <stdint.h>', '',
     'namespace hardware::adreno_cs {', '',
     'struct OpcodeInfo {', '  uint8_t opcode;', '  uint8_t first, last;   // generations', '  const char* name;', '};',
     'struct EventInfo {', '  uint8_t value;', '  uint8_t first, last;', '  const char* name;', '};',
     '// One field of a packet payload: the payload dword it is in (0 = the dword after the header), its lowest bit and its width. A 64-bit address has',
     '// width 64 and spans `dword` (low half) and `dword + 1`.',
     'struct PacketField {', '  uint8_t dword, shift, bits;',
     '  constexpr uint32_t mask() const { return bits >= 32 ? ~uint32_t{0} : ((uint32_t{1} << bits) - 1) << shift; }',
     '  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }',
     '  constexpr uint32_t take(uint32_t word) const { return (word & mask()) >> shift; }', '};', '',
     'namespace op {']
for code, name, first, last, meaning in opcodes:
    o.append('inline constexpr uint8_t k%s = 0x%02x;   // %s' % (pascal(name), code, 'A%dxx%s' % (first, '' if first == last else ('-' if last == 8 else '-A%dxx' % last)) if (first, last) != (2, 8) else 'all'))
o += ['}  // namespace op', '',
      '// Every opcode, sorted by number, then by first generation.',
      'inline constexpr OpcodeInfo kOpcodes[] = {']
for code, name, first, last, meaning in sorted(opcodes, key=lambda x: (x[0], x[2], x[1])):
    o.append('    {0x%02x, %d, %d, "%s"},' % (code, first, last, name))
o += ['};', 'inline constexpr uint32_t kOpcodeCount = sizeof(kOpcodes) / sizeof(kOpcodes[0]);', 'static_assert(kOpcodeCount == 144);', '',
      'namespace event {']
for value, name, first, last in events:
    o.append('inline constexpr uint8_t k%s = 0x%02x;' % (pascal(name), value))
o += ['}  // namespace event', '', 'inline constexpr EventInfo kEvents[] = {']
for value, name, first, last in sorted(events, key=lambda x: (x[0], x[2], x[1])):
    o.append('    {0x%02x, %d, %d, "%s"},' % (value, first, last, name))
o += ['};', 'inline constexpr uint32_t kEventCount = sizeof(kEvents) / sizeof(kEvents[0]);', 'static_assert(kEventCount == %d);' % len(events), '',
      '// Enum values, one namespace per enum of the database.', 'namespace enums {']
for enum in sorted(enums):
    o.append('namespace %s {' % enum)
    for value, name in enums[enum]:
        o.append('inline constexpr uint32_t k%s = %s;' % (pascal(name), hex(value) if value > 9 else str(value)))
    o.append('}  // namespace %s' % enum)
o += ['}  // namespace enums', '',
      '// Payload fields, one namespace per packet (lower snake case of the packet name). Fields valid only for some generations or some value of a',
      '// selector field carry it in their name when another field has the same name. kEntryStride / kEntryRepeats: a group of dwords that repeats.',
      'namespace pkt {']
for title, fields, stride, repeats in packets:
    o.append('namespace %s {' % title.lower())
    if stride:
        o.append('inline constexpr uint32_t kEntryStride = %d, kEntryRepeats = %d;' % (stride, repeats))
    for name, index, low, width, valid, kind, scope in fields:
        o.append('inline constexpr PacketField k%s{%d, %d, %d};' % (name, index, low, width))
    o.append('}  // namespace %s' % title.lower())
o += ['}  // namespace pkt', '',
      '// The inline bitsets (one dword, so every field is in dword 0).', 'namespace bitset {']
for name, fields in bitsets:
    o.append('namespace %s {' % name)
    for fname, low, width in fields:
        o.append('inline constexpr PacketField k%s{0, %d, %d};' % (fname, low, width))
    o.append('}  // namespace %s' % name)
o += ['}  // namespace bitset', '',
      'inline constexpr uint32_t kPacketLayoutCount = %d, kPacketFieldCount = %d;' % (len(packets), field_count), '',
      '}  // namespace hardware::adreno_cs', '']
open(os.path.join(here, 'AdrenoCsTables.hpp'), 'w').write('\n'.join(o))
print('AdrenoCsTables.hpp: %d opcodes, %d events, %d enums, %d packet layouts, %d fields' % (len(opcodes), len(events), len(enums), len(packets), field_count))
