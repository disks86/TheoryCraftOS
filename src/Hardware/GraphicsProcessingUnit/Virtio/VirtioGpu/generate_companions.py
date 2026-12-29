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
# Writes the tables of three companions of docs/Hardware/Virtual/VirtioGpu.md as C++ constants:
#   VirtioGpu.VirglCaps.md      -> VgpuVirglCapsTables.hpp  (namespace wire::virgl_caps: formats, bind flags, capability bits, the
#                                                           virgl_caps v1/v2 layouts)
#   VirtioGpu.VirglProtocol.md  -> VgpuVirglTables.hpp      (namespace wire::virgl: opcodes, object types, the dword index of every
#                                                           parameter, bitfield encoders, the structures the host writes)
#   VirtioGpu.NativeContext.md  -> VgpuNativeTables.hpp     (namespace wire::native: the DRM and Venus capsets, the vdrm transport, the
#                                                           msm/amdgpu/i915/asahi/panfrost requests, the gfxstream headers and capsets)
# A constant row becomes `inline constexpr`, a bitfield row `NAME(x) | bits H:L` an encoder function plus a Field {shift, width}, an
# expression row a constexpr function of its arguments, and every structure a namespace with kBytes and each member's offset and size
# (bitfield members: the word offset, shift and width). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_companions.py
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
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)


class Table:
    def __init__(self, prefixes):
        self.prefixes = prefixes
        self.values = {}      # C++ name -> (value, signed)
        self.order = []
        self.lines = []

    def cname(self, name):
        for p in self.prefixes:
            if name.startswith(p) and len(name) > len(p):
                name = name[len(p):]
                break
        return pascal(name)

    def add_value(self, name, value):
        c = 'k' + self.cname(name)
        if c in self.values:
            assert self.values[c] == value, (name, value, self.values[c])
            return
        self.values[c] = value
        if value < 0:
            self.lines.append('inline constexpr int32_t %s = %d;' % (c, value))
        elif value > 0xffffffff:
            self.lines.append('inline constexpr uint64_t %s = 0x%xull;' % (c, value))
        else:
            self.lines.append('inline constexpr uint32_t %s = %du;' % (c, value))

    def add_field(self, name, hi, lo):
        c = self.cname(name)
        width = hi - lo + 1
        mask = (1 << width) - 1
        if c in self.values:
            assert self.values[c] == ('field', hi, lo), name
            return
        self.values[c] = ('field', hi, lo)
        self.lines.append('inline constexpr Field k%s{%d, %d};' % (c, lo, width))
        self.lines.append('constexpr uint32_t %s(uint32_t x) { return (x & 0x%xu) << %d; }' % (c, mask, lo))

    def add_expression(self, name, args, expr):
        c = self.cname(name)
        if c in self.values:
            assert self.values[c] == ('expr', expr), name
            return
        self.values[c] = ('expr', expr)
        expr = expr.replace('\\|', '|')

        def sub(m):
            word = m.group(0)
            if word[:1].isdigit():
                return word + 'u'
            if word in args:
                return word
            k = 'k' + self.cname(word)
            assert k in self.values, (name, word)
            return k
        body = re.sub(r'\b0x[0-9a-fA-F]+|\b\d+|[A-Za-z_][A-Za-z0-9_]*', sub, expr)
        params = ', '.join('uint32_t %s' % a for a in args)
        self.lines.append('constexpr uint32_t %s(%s) { return %s; }' % (c, params, body))


ROW_VALUE = re.compile(r'^\| ([A-Za-z][A-Za-z0-9_]*) \| (-?\d+)(?: \(0x[0-9a-f]+\))?(?: \([^|]*\))? \|$')
ROW_FIELD = re.compile(r'^\| ([A-Z][A-Z0-9_]*)\(\w+\) \| bits? (\d+)(?::(\d+))? \|$')
ROW_EXPR = re.compile(r'^\| ([A-Z][A-Z0-9_]*)\(([\w, ]+)\) \| `(.+)` \|$')
ROW_MEMBER = re.compile(r'^\| 0x([0-9a-f]{3}) \| (?:(\d+)|bits (\d+):(\d+)) \| ([^|]+?) \| [^|]+ \|$')
ROW_STRIDE = re.compile(r'^\| \| \| \(element stride of ([\w.]+): (\d+)\) \| \|$')


def constants(text, table):
    count = 0
    for line in text.splitlines():
        m = ROW_VALUE.match(line)
        if m:
            table.add_value(m.group(1), int(m.group(2)))
            count += 1
            continue
        m = ROW_FIELD.match(line)
        if m:
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) else hi
            table.add_field(m.group(1), hi, lo)
            count += 1
            continue
        m = ROW_EXPR.match(line)
        if m:
            args = [a.strip() for a in m.group(2).split(',')]
            table.add_expression(m.group(1), args, m.group(3))
            count += 1
            continue
        assert not (line.startswith('| ') and not line.startswith('| Name') and not line.startswith('| 0x') and
                    not line.startswith('| Offset') and not line.startswith('| | |')), 'unparsed row: ' + line
    return count


def structures(text, prefixes, out):
    count = 0
    for block in re.split(r'^#### (?=struct |union )', text, flags=re.M)[1:]:
        lines = block.splitlines()
        head = re.sub(r'\s*\(libdrm\)\s*$', '', lines[0].strip())
        kind, _, name = head.partition(' ')
        size = int(re.search(r'Size (\d+) ', block).group(1))
        short = name
        for p in prefixes:
            if short.startswith(p) and len(short) > len(p):
                short = short[len(p):]
                break
        ns = pascal(short) if '_' in short or short.islower() else short[:1].upper() + short[1:]
        out.append('namespace %s {   // %s %s' % (ns, kind, name))
        out.append('inline constexpr uint32_t kBytes = %d;' % size)
        seen = set()
        for line in lines:
            m = ROW_MEMBER.match(line)
            if m:
                path = re.sub(r'\[[^\]]*\]', '', m.group(5).strip())
                c = pascal(path.replace('.', '_'))
                if c in seen:
                    continue
                seen.add(c)
                offset = int(m.group(1), 16)
                if m.group(2) is not None:
                    out.append('inline constexpr uint32_t k%s = 0x%03x, k%sBytes = %s;' % (c, offset, c, m.group(2)))
                else:
                    hi, lo = int(m.group(3)), int(m.group(4))
                    out.append('inline constexpr uint32_t k%s = 0x%03x;   // the 32-bit word holding the bitfield' % (c, offset))
                    out.append('inline constexpr Field k%sField{%d, %d};' % (c, lo, hi - lo + 1))
                continue
            s = ROW_STRIDE.match(line)
            if s:
                out.append('inline constexpr uint32_t k%sElementBytes = %s;   // array element stride' % (pascal(s.group(1).replace('.', '_')), s.group(2)))
        out.append('}  // namespace %s' % ns)
        count += 1
    return count


FIELD = '''// A bitfield of a 32-bit word: bits [shift, shift + width).
struct Field {
  uint32_t shift, width;
  constexpr uint32_t mask() const { return width >= 32 ? 0xffffffffu : ((1u << width) - 1u) << shift; }
  constexpr uint32_t get(uint32_t word) const { return (word & mask()) >> shift; }
  constexpr uint32_t put(uint32_t value) const { return (value << shift) & mask(); }
};'''


def header(path, title, namespace, body):
    text = [LICENSE, '', title,
            '// Generated by generate_companions.py beside this file; do not edit, generate again.',
            '#pragma once', '#include <stdint.h>', '', 'namespace hardware::virtio_gpu::wire::%s {' % namespace, '']
    if 'Field' in '\n'.join(body):
        text += [FIELD, '']
    text += body
    text += ['', '}  // namespace hardware::virtio_gpu::wire::%s' % namespace, '']
    open(os.path.join(here, path), 'w').write('\n'.join(text))


# ---------------------------------------------------------------- VirglCaps
caps = read('VirtioGpu.VirglCaps.md')
a, b = caps.index('## Constants and enumerations'), caps.index('## Structures')
t = Table(['VIRGL_'])
n_caps_constants = constants(caps[a:b], t)
body = list(t.lines) + ['']
n_caps_structs = structures(caps[b:], ['virgl_'], body)
assert n_caps_structs == 7, n_caps_structs
assert t.values['kFormatMax'] == 482 and t.values['kCapTransfer'] == 1 << 17 and t.values['kCapV2CopyTransferBothDirections'] == 1 << 7
header('VgpuVirglCapsTables.hpp',
       '// virgl formats, bind and resource flags, capability bits, error codes, and the layout of union virgl_caps (capsets VIRGL 1 and VIRGL2 2)\n'
       '// from docs/Hardware/Virtual/VirtioGpu.VirglCaps.md (VIRGL_ prefix dropped). Offsets are bytes in the GET_CAPSET data.',
       'virgl_caps', body)

# ---------------------------------------------------------------- VirglProtocol
proto = read('VirtioGpu.VirglProtocol.md')
a, b = proto.index('## Opcodes, object types and parameter layouts'), proto.index('## Structures written by the host')
t = Table(['VIRGL_'])
n_proto_constants = constants(proto[a:b], t)
body = list(t.lines) + ['']
n_proto_structs = structures(proto[b:], ['virgl_'], body)
assert n_proto_structs == 4, n_proto_structs
assert t.values['kCcmdQueryGbmFormatModifier'] == 64 and t.values['kMaxCommands'] == 65 and t.values['kCmd0MaxDwords'] == 65532
assert t.values['kObjectMsaaSurface'] == 11 and t.values['kTransfer3dSize'] == 13 and t.values['kCopyTransfer3dSize'] == 14
header('VgpuVirglTables.hpp',
       '// The virgl command stream (docs/Hardware/Virtual/VirtioGpu.VirglProtocol.md, VIRGL_ prefix dropped): opcodes (kCcmd*), object types\n'
       '// (kObject*), the dword index of every parameter counted from the header dword (index 0), bitfield encoders, and the structures the\n'
       '// host writes into resources.',
       'virgl', body)

# ---------------------------------------------------------------- NativeContext
native = read('VirtioGpu.NativeContext.md')
t = Table(['VIRTGPU_', 'GFXSTREAM_'])
n_native_constants = constants(native, t)
body = list(t.lines) + ['']
n_native_structs = structures(native, ['virgl_renderer_'], body)
assert n_native_structs == 94, n_native_structs
assert t.values['kDrmContextAmdgpu'] == 2 and t.values['kCapBoolFalse'] == -1
header('VgpuNativeTables.hpp',
       '// The DRM native-context, Venus and gfxstream tables (docs/Hardware/Virtual/VirtioGpu.NativeContext.md): the capsets 3, 4 and 6, the vdrm\n'
       '// request/response headers and shared page, and every per-driver request layout. Offsets are bytes; fields are in native byte order.',
       'native', body)

# ---------------------------------------------------------------- VirglVideo
video = read('VirtioGpu.VirglVideo.md')
a, b, c = video.index('## Constants'), video.index('## Codec enumerations'), video.index('## Structures')
t = Table(['VIRGL_'])
n_video_constants = constants(video[a:b], t)
body = list(t.lines) + ['']
# The three Gallium enumerations with the guest's (Mesa) and the host's (virglrenderer) number of each name; -1 where a side lacks it.
ROW_ENUM = re.compile(r'^\| ([A-Z0-9_]+) \| (\d+|-) \| (\d+|-) \| (yes|no) \|$')
n_enum_rows = 0
for block in re.split(r'^#### (?=pipe_video_)', video[b:c], flags=re.M)[1:]:
    name = block.split()[0]
    entries = []
    for line in block.splitlines():
        m = ROW_ENUM.match(line)
        if not m:
            assert not (line.startswith('| ') and not line.startswith('| Name')), 'unparsed row: ' + line
            continue
        mesa = -1 if m.group(2) == '-' else int(m.group(2))
        host = -1 if m.group(3) == '-' else int(m.group(3))
        assert (m.group(4) == 'yes') == (mesa == host and mesa >= 0), line
        entries.append((m.group(1), mesa, host))
    ns = pascal(name.replace('pipe_video_', ''))
    body.append('namespace %s {   // enum %s: Mesa (guest) and virglrenderer (host) numbering' % (ns, name))
    body.append('struct Entry {\n  const char* name;\n  int32_t mesa, host;   // -1: that side has no such value\n};')
    body.append('inline constexpr Entry kEntries[] = {')
    for e in entries:
        body.append('    {"%s", %d, %d},' % e)
    body.append('};')
    for e in entries:
        if e[1] >= 0:
            body.append('inline constexpr int32_t kMesa%s = %d;' % (pascal(e[0]) if not e[0][0].isdigit() else 'N' + e[0], e[1]))
        if e[2] >= 0:
            body.append('inline constexpr int32_t kHost%s = %d;' % (pascal(e[0]) if not e[0][0].isdigit() else 'N' + e[0], e[2]))
    body.append('}  // namespace %s' % ns)
    n_enum_rows += len(entries)
assert n_enum_rows == 31 + 6 + 6, n_enum_rows
body.append('')
n_video_structs = structures(video[c:], ['virgl_'], body)
assert n_video_structs == 29, n_video_structs
header('VgpuVirglVideoTables.hpp',
       '// virgl video (docs/Hardware/Virtual/VirtioGpu.VirglVideo.md, VIRGL_ prefix dropped): the encode status values, the profile, entrypoint\n'
       '// and chroma-format enumerations with both numberings, and the picture descriptors and encode feedback written into resources.',
       'virgl_video', body)

print('VgpuVirglCapsTables.hpp: %d constants, %d structures' % (n_caps_constants, n_caps_structs))
print('VgpuVirglVideoTables.hpp: %d constants, %d enumeration rows, %d structures' % (n_video_constants, n_enum_rows, n_video_structs))
print('VgpuVirglTables.hpp: %d constants, %d structures' % (n_proto_constants, n_proto_structs))
print('VgpuNativeTables.hpp: %d constants, %d structures' % (n_native_constants, n_native_structs))
