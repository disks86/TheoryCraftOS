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
# Writes the tables of two companions of docs/Hardware/Virtual/VirtioGpu.md as C++ constants:
#   VirtioGpu.HostProtocols.md -> VgpuHostProtocolTables.hpp (namespace wire::cross_domain: the capset, commands, channel and identifier
#                                 types, limits, every message layout; namespace wire::asg: the address-space-graphics blob, ring_buffer,
#                                 host states, stream configuration, stream features and the Vulkan packet; namespace wire::gfx_vk: the
#                                 386 Vulkan opcodes)
#   VirtioGpu.GfxstreamGl.md   -> VgpuGfxstreamGlTables.hpp  (namespace wire::gfx_gl: the packet and checksum layout and the 806
#                                 renderControl, GLES 1 and GLES 2/3 opcodes with their return size, parameter signature and flags)
# A parameter signature is one character per parameter in stream order: '1' '2' '4' '8' a scalar of that many bytes; 'i' an "in" pointer
# (32-bit count, then the bytes), 'I' the same with nullAllowed; 'o' / 'O' an "out" pointer (count only); 'b' / 'B' "inout"; 'D' a DMA
# "in" buffer and 'd' a DMA "out" buffer (one 64-bit address in the packet); 'p' a pointer of an unsupported command (never encoded).
# Every table row must parse, and the counts the documents state are asserted, so a changed document stops the script. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_host_protocols.py
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))


def read(name):
    return open(os.path.join(repo, 'docs/Hardware/Virtual', name)).read()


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
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s\-]+', name) if p)


def number(text):
    text = text.strip()
    return int(text, 16) if text.lower().startswith('0x') else int(text)


def section(text, start, end=None):
    a = text.index(start)
    b = text.index(end, a) if end else len(text)
    return text[a:b]


def table_after(text, label):
    """The rows (lists of cells) of the first table after `label`."""
    at = text.index(label)
    rows = []
    started = False
    for line in text[at:].splitlines()[1:]:
        if line.startswith('|'):
            started = True
            cells = [c.strip() for c in line.strip()[1:-1].split('|')]
            if set(line.replace('|', '').strip()) <= set('-'):
                continue
            rows.append(cells)
        elif started:
            break
    return rows[1:]   # without the heading row


class Out:
    def __init__(self):
        self.lines = []

    def const(self, name, value, comment=None):
        tail = '   // ' + comment if comment else ''
        if value > 0xffffffff:
            self.lines.append('inline constexpr uint64_t %s = 0x%xull;%s' % (name, value, tail))
        else:
            self.lines.append('inline constexpr uint32_t %s = %s;%s' % (name, ('0x%xu' % value) if value > 9999 else ('%du' % value), tail))

    def member(self, name, offset, size):
        self.lines.append('inline constexpr uint32_t k%s = 0x%03x, k%sBytes = %d;' % (name, offset, name, size))

    def ns(self, name, comment):
        self.lines.append('namespace %s {   // %s' % (name, comment))

    def end(self, name):
        self.lines.append('}  // namespace %s' % name)


def header(path, title, body):
    text = [LICENSE, '', title,
            '// Generated by generate_host_protocols.py beside this file; do not edit, generate again.',
            '#pragma once', '#include <stdint.h>', '', 'namespace hardware::virtio_gpu::wire {', '']
    text += body
    text += ['', '}  // namespace hardware::virtio_gpu::wire', '']
    open(os.path.join(here, path), 'w').write('\n'.join(text))


hp = read('VirtioGpu.HostProtocols.md')
body = []

# ---------------------------------------------------------------- cross-domain
cd = section(hp, '## 1. Cross-domain', '## 2. gfxstream')
o = Out()
o.lines.append('namespace cross_domain {')
o.lines.append('')
# Capset.
rows = table_after(cd, 'The capset (20 bytes)')
o.ns('Capset', 'GET_CAPSET 5 (max_version 0, max_size 20)')
o.const('kBytes', 20)
assert len(rows) == 5
for off, size, field, _ in rows:
    o.member(pascal(field), number(off), int(size))
o.end('Capset')
o.const('kCapsetVersion', int(re.search(r'\| version \| (\d+) ', cd).group(1)), 'every command up to WRITE')


def strip_name(cell):
    return re.sub(r'\s*\(.*\)\s*$', '', cell).strip()


for label, prefix, count in (('Commands (header `cmd`)', 'kCmd', 13), ('Channel types', 'kChannel', 8),
                             ('Identifier types', 'kId', 7)):
    at = cd.index('| %s | Value |' % label)
    rows = []
    for line in cd[at:].splitlines()[2:]:
        if not line.startswith('|'):
            break
        rows.append([c.strip() for c in line.strip()[1:-1].split('|')])
    assert len(rows) == count, (label, len(rows))
    for name, value in rows:
        o.const(prefix + pascal(strip_name(name)), number(value))
# The "Other" table: each row by its wording.
other = {
    'Maximum identifiers per message': ('kMaxIdentifiers', r'^(\d+)$'),
    'Fence ring index of the query ring': ('kQueryRing', r'^(\d+)$'),
    'Fence ring index of the channel ring': ('kChannelRing', r'^(\d+)$'),
    '"No ring"': ('kNoRing', r'^(0x[0-9a-f]+)$'),
    'First read-pipe identifier': ('kFirstReadPipe', r'^(0x[0-9a-f]+) '),
    'Largest message the host writes to the channel ring': ('kMaxMessageBytes', r'^(\d+) bytes'),
}
at = cd.index('| Other | Value |')
seen = 0
for line in cd[at:].splitlines()[2:]:
    if not line.startswith('|'):
        break
    name, value = [c.strip() for c in line.strip()[1:-1].split('|')]
    key = re.sub(r'\s*\(.*$', '', name).strip()
    seen += 1
    if key.startswith('Atomic-memory-sentinel identifiers'):
        m = re.match(r'^(0x[0-9a-f]+) to (0x[0-9a-f]+):', value)
        o.const('kSentinelFirst', number(m.group(1)), 'atomic-memory-sentinel identifiers, chosen by the guest')
        o.const('kSentinelLast', number(m.group(2)))
        continue
    if key.startswith('Other host item identifiers'):
        o.const('kFirstHostItem', number(re.match(r'^from (\d+) upward', value).group(1)))
        continue
    cname, pattern = other[key]
    o.const(cname, number(re.match(pattern, value).group(1)))
assert seen == 8, seen
o.const('kReceiveHeaderBytes', int(re.search(r'including the (\d+)-byte RECEIVE header', cd).group(1)))
# Allocation flags of GET_IMAGE_REQUIREMENTS.
flags = re.findall(r'bit\s+(\d+)\s+([A-Z_]+)', section(cd, 'GET_IMAGE_REQUIREMENTS (24 bytes)', 'The host answers'))
assert len(flags) == 9, flags
for bit, name in flags:
    o.const('kAlloc' + pascal(name), 1 << int(bit))
o.lines.append('')


def struct_from_rows(name, comment, size, rows):
    o.ns(name, comment)
    o.const('kBytes', size)
    for row in rows:
        off, sz, field = row[0], row[1], row[2]
        path = re.sub(r'\[[^\]]*\]', '', field.split(':')[0].split(' (')[0]).strip()
        o.member(pascal(path), number(off), 0 if sz == 'n' else int(sz))
    o.end(name)


struct_from_rows('Header', 'every command', 8, table_after(cd, 'Every command starts with an 8-byte header'))
rows = table_after(cd, 'INIT (36 bytes')
struct_from_rows('Init', 'INIT; 20-byte form without the UUID, 16-byte legacy form {hdr, query_ring_id, channel_type}', 36, rows)
o.const('kInitWithoutUuidBytes', 20)
o.const('kInitLegacyBytes', 16)
o.const('kInitLegacyChannelType', 0x0c, 'channel_type of the 16-byte legacy form')
gir = section(cd, 'GET_IMAGE_REQUIREMENTS (24 bytes)', 'the rutabaga')
o.ns('GetImageRequirements', 'GET_IMAGE_REQUIREMENTS')
o.const('kBytes', 24)
fields = re.findall(r'(0x[0-9a-f]+) (\w+)', gir)
assert [f[1] for f in fields] == ['width', 'height', 'drm_format', 'flags'], fields
for off, name in fields:
    o.member(pascal(name), number(off), 4)
o.end('GetImageRequirements')
struct_from_rows('ImageRequirements', 'the answer the host writes at offset 0 of the query ring', 64,
                 table_after(cd, 'The host answers by writing this 64-byte structure'))
o.const('kMapCachingMask', 0xf)
o.const('kMapAccessShift', 4)
struct_from_rows('SendReceive', 'SEND and RECEIVE, then opaque_data_size bytes', 352,
                 [['0x000', '8', 'hdr']] + table_after(cd, 'SEND (guest to host) and RECEIVE'))
struct_from_rows('WriteRead', 'WRITE and READ, then opaque_data_size bytes', 24,
                 [['0x000', '8', 'hdr']] + table_after(cd, 'WRITE (guest to host) and READ'))
rows = table_after(cd, 'The remaining commands:')
assert len(rows) == 6
for cmd, size, fields in rows:
    name = pascal(cmd)
    o.ns(name, cmd)
    o.const('kBytes', int(size))
    for m in re.finditer(r'(0x[0-9a-f]+) (\w+)(?:\[(\d+)\])?(?: \((u64)\))?', fields):
        sz = int(m.group(3)) if m.group(3) else (8 if m.group(4) == 'u64' else 4)
        o.member(pascal(m.group(2)), number(m.group(1)), sz)
    o.end(name)
o.lines.append('')
o.lines.append('}  // namespace cross_domain')
body += o.lines + ['']

# ---------------------------------------------------------------- address space graphics
gs = section(hp, '## 2. gfxstream', '### Vulkan opcodes')
o = Out()
o.lines.append('namespace asg {')
o.lines.append('')
rows = table_after(gs, '4. Map the blob.')
assert len(rows) == 4
o.ns('Blob', 'the shared-memory blob of one stream')
for off, size, contents in rows:
    name = pascal(contents.split(':')[0].replace(' buffer', '_buffer'))
    o.const('k' + name, number(off))
    if size.isdigit():
        o.const('k' + name + 'Bytes', int(size))
o.end('Blob')
rows = table_after(gs, '### ring_buffer (2308 bytes)')
o.ns('Ring', 'ring_buffer')
o.const('kBytes', int(re.search(r'### ring_buffer \((\d+) bytes\)', gs).group(1)))
for off, size, field in rows:
    if field.startswith('unused'):
        continue
    name = re.sub(r'\[.*', '', field.split(':')[0]).strip()
    o.member(pascal(name), number(off), int(size))
o.end('Ring')
o.const('kRingBufBytes', 2048, 'the to_host ring\'s own data area (`buf`)')
states = re.findall(r'([A-Z_]+) (\d+)', re.search(r'Host state \(to_host `state`\): ([^.]+)\.', gs).group(1))
assert len(states) == 5
for name, value in states:
    o.const('kState' + pascal(name), int(value))
rows = table_after(gs, 'Stream configuration (to_host `config`')
assert len(rows) == 7
o.ns('Config', 'the to_host ring\'s config words')
for off, field, _ in rows:
    o.member(pascal(field.split(':')[0]), number(off), 4)
o.end('Config')
o.const('kTransferModeSmall', 1)
o.const('kTransferModeLarge', 3)
cmds = re.findall(r'([A-Z_]+) (\d+)', re.search(r'Commands of the address-space device model[^:]*: ([^.]+)\.', gs).group(1))
assert len(cmds) == 5
for name, value in cmds:
    o.const('kAsg' + pascal(name), int(value))
rows = table_after(gs, 'Stream feature bits')
assert len(rows) == 4
for bit, feature in rows:
    o.const('kFeature' + pascal(feature), number(bit))
o.ns('VkPacket', 'one Vulkan call in the stream')
for off, size, field in table_after(gs, 'Each Vulkan call is one packet in the stream:'):
    if off == '0':
        o.member('Opcode', 0, int(size))
    elif off == '4':
        o.member('Size', 4, int(size))
    elif off == '8':
        o.member('Seqno', 8, int(size))
o.end('VkPacket')
o.lines.append('')
o.lines.append('}  // namespace asg')
body += o.lines + ['']

# ---------------------------------------------------------------- Vulkan opcodes
vk = section(hp, '### Vulkan opcodes', '## 3. vtest')
markers = dict((k, int(v)) for k, v in re.findall(r'(vk\w+) = (\d+)', vk))
assert markers == {'vkFirst_old': 20000, 'vkLast_old': 30000, 'vkFirst': 200000000, 'vkLast': 300000000}, markers
rows = [r for r in [[c.strip() for c in line.strip()[1:-1].split('|')] for line in vk.splitlines() if re.match(r'^\| \d+ \|', line)]]
stated = int(re.search(r'^(\d+) opcodes\.', vk, re.M).group(1))
assert len(rows) == stated == 386, (len(rows), stated)
rows.sort(key=lambda r: int(r[0]))
o = Out()
o.lines.append('namespace gfx_vk {')
o.lines.append('')
for k, v in markers.items():
    o.const('k' + pascal(k.replace('vk', '', 1)), v)
o.lines.append('struct Command {\n  uint32_t opcode;\n  const char* name;\n  bool recording;   // a vkCmd* call (command-buffer recording)\n};')
o.lines.append('inline constexpr uint32_t kCommandCount = %d;' % len(rows))
o.lines.append('// Sorted by opcode.')
o.lines.append('inline constexpr Command kCommands[kCommandCount] = {')
for op, name, _ in rows:
    o.lines.append('    {%s, "%s", %s},' % (op, name, 'true' if name.startswith('vkCmd') else 'false'))
o.lines.append('};')
o.lines.append('')
o.lines.append('}  // namespace gfx_vk')
body += o.lines

header('VgpuHostProtocolTables.hpp',
       '// The cross-domain protocol (capset 5), the gfxstream address-space-graphics transport and the gfxstream Vulkan opcodes, from\n'
       '// docs/Hardware/Virtual/VirtioGpu.HostProtocols.md. Offsets are bytes; fields are in the guest\'s native byte order.',
       body)
n_vk = len(rows)

# ---------------------------------------------------------------- GLES and renderControl
gl = read('VirtioGpu.GfxstreamGl.md')
body = []
o = Out()
o.lines.append('namespace gfx_gl {')
o.lines.append('')
for off, size, field in table_after(gl, '## Packet layout'):
    if off == '0':
        o.const('kOpcodeOffset', 0)
    elif off == '4':
        o.const('kSizeOffset', 4)
    elif off == '8':
        o.const('kHeaderBytes', 8)
rows = table_after(gl, 'Version 1 (the only one defined)')
assert [r[1] for r in rows] == ['4', '4'], rows
o.const('kChecksumV1Bytes', 8)
o.const('kChecksumVersionMax', int(re.search(r'the guest takes min\(N, (\d+)\)', gl).group(1)))
o.lines.append('inline constexpr char kChecksumExtension[] = "%s";' % re.search(r'as `(ANDROID_EMU_CHECKSUM_HELPER_v)<N>`', gl).group(1))
o.lines.append('// Flags of a command (the Flags column).')
flag_bits = {'unsupported': 1, 'not_api': 2, 'custom_decoder': 4, 'flushOnEncode': 8, 'server_add_size_param_for_buffers': 16}
for name, bit in flag_bits.items():
    o.const('kFlag' + ''.join(w[:1].upper() + w[1:] for w in name.split('_')), bit)
o.lines.append('struct Command {\n  uint16_t opcode;\n  uint8_t return_bytes;   // 0: void\n  uint8_t flags;\n'
               '  const char* name;\n  const char* signature;   // see generate_host_protocols.py\n};')
counts = {}
for api, title, expected, base in (('RenderControl', '## renderControl', 74, 10000), ('Gles1', '## GLES 1 (gles1)', 293, 1024),
                                    ('Gles2', '## GLES 2/3 (gles2)', 439, 2048)):
    part = section(gl, title, '\n## ') if title != '## GLES 2/3 (gles2)' else section(gl, title)
    lines = [line for line in part.splitlines() if re.match(r'^\| \d{4,5} \|', line)]
    stated = re.search(r'^(\d+) opcodes, (\d+) to (\d+) \(OP_last = (\d+)\); base opcode (\d+)\.', part, re.M)
    assert int(stated.group(1)) == expected == len(lines) and int(stated.group(5)) == base, (api, len(lines))
    entries = []
    for line in lines:
        op, name, ret, params, fl = [c.strip() for c in line[1:-1].split(' | ')]
        flags = 0
        for f in fl.split():
            flags |= flag_bits[f]
        m = re.match(r'^[\w* ]+ \((\d+)\)$', ret)
        if ret == 'void':
            ret_bytes = 0
        elif m:
            ret_bytes = int(m.group(1))
        else:
            assert flags & 1, line   # only unsupported commands return a bare pointer
            ret_bytes = 0
        sig = ''
        if params != 'none':
            for p in params.split('; '):
                m = re.match(r'^(\w+) \(([\w ]+), (\d+)\)$', p)
                if m:
                    assert m.group(3) in ('1', '2', '4', '8'), p
                    sig += m.group(3)
                    continue
                m = re.match(r'^(\w+): (in|out|inout), (.+?)(?: \[([\w ]+)\])?$', p)
                if m:
                    attrs = (m.group(4) or '').split()
                    if 'DMA' in attrs:
                        sig += 'D' if m.group(2) == 'in' else 'd'
                    else:
                        c = {'in': 'i', 'out': 'o', 'inout': 'b'}[m.group(2)]
                        sig += c.upper() if 'nullAllowed' in attrs else c
                    continue
                m = re.match(r'^(\w+) \(pointer\)$', p)
                assert m and flags & 1, p
                sig += 'p'
        entries.append((int(op), ret_bytes, flags, name, sig))
    assert [e[0] for e in entries] == list(range(base, base + expected)), api
    counts[api] = len(entries)
    o.const('k%sBase' % api, base)
    o.const('k%sCount' % api, expected)
    o.lines.append('// Indexed by opcode - k%sBase.' % api)
    o.lines.append('inline constexpr Command k%s[k%sCount] = {' % (api, api))
    for op, ret_bytes, flags, name, sig in entries:
        o.lines.append('    {%d, %d, %d, "%s", "%s"},' % (op, ret_bytes, flags, name, sig))
    o.lines.append('};')
o.lines.append('')
o.lines.append('}  // namespace gfx_gl')
body += o.lines
header('VgpuGfxstreamGlTables.hpp',
       '// The gfxstream GLES 1, GLES 2/3 and renderControl packets (docs/Hardware/Virtual/VirtioGpu.GfxstreamGl.md): the packet and\n'
       '// checksum layout, and every opcode with its return size, parameter signature and flags.',
       body)
print('VgpuHostProtocolTables.hpp: cross-domain, address space graphics, %d Vulkan opcodes' % n_vk)
print('VgpuGfxstreamGlTables.hpp: renderControl %d, GLES 1 %d, GLES 2/3 %d opcodes' % (counts['RenderControl'], counts['Gles1'], counts['Gles2']))
