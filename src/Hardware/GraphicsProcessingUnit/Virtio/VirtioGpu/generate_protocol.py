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
# Writes VgpuProtocol.hpp (device protocol and uAPI constants, the offset and size of every structure member) from
# docs/Hardware/Virtual/VirtioGpu.Structures.md, and VgpuTransport.hpp's constants (VgpuTransportRegisters.hpp: the virtio-mmio
# registers, the PCI capability layout, the common configuration, the status and transport feature bits, the split-ring flags) from
# docs/Hardware/Virtual/VirtioGpu.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_protocol.py
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
structures = open(os.path.join(repo, 'docs/Hardware/Virtual/VirtioGpu.Structures.md')).read()
main = open(os.path.join(repo, 'docs/Hardware/Virtual/VirtioGpu.md')).read()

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


def section(text, start, end):
    a = text.index(start)
    b = text.index(end, a) if end else len(text)
    return text[a:b]


def constants(text, strip_prefixes):
    """Every `| NAME | value |` row of the constant tables, as (C++ name, value)."""
    out = []
    for m in re.finditer(r'^\| ([A-Z][A-Za-z0-9_]+) \| (\d+)(?: \(0x[0-9a-f]+\))? \|$', text, re.M):
        name, value = m.group(1), int(m.group(2))
        for prefix in strip_prefixes:
            if name.startswith(prefix):
                name = name[len(prefix):]
                break
        out.append((name, value))
    return out


def structs(text):
    """Every `#### struct name` with its size and members: (struct name, size, [(member path, offset, size)], [(array, stride)])."""
    result = []
    for block in re.split(r'^#### struct ', text, flags=re.M)[1:]:
        lines = block.splitlines()
        name = lines[0].strip()
        size = int(re.search(r'Size (\d+) ', block).group(1))
        members, strides = [], []
        for line in lines:
            m = re.match(r'^\| 0x([0-9a-f]{3}) \| (\d+) \| ([^|]+?) \| [^|]+ \|$', line)
            if m:
                members.append((m.group(3).strip(), int(m.group(1), 16), int(m.group(2))))
                continue
            s = re.match(r'^\| \| \| \(element stride of (\w+): (\d+)\) \| \|$', line)
            if s:
                strides.append((s.group(1), int(s.group(2))))
        result.append((name, size, members, strides))
    return result


def member_name(path):
    path = re.sub(r'\[[^\]]*\]', '', path)   # arrays: the first element's offset
    return pascal(path.replace('.', '_'))


def struct_block(prefixes, name, size, members, strides, out):
    short = name
    for p in prefixes:
        if short.startswith(p):
            short = short[len(p):]
            break
    if short[:1].isdigit():   # 3d_box -> Box3d: an identifier cannot start with a digit
        head, _, rest = short.partition('_')
        short = rest + '_' + head
    ns = pascal(short)
    out.append('namespace %s {' % ns)
    out.append('inline constexpr uint32_t kBytes = %d;   // the whole structure' % size)
    seen = set()
    for path, offset, msize in members:
        cname = member_name(path)
        if cname in seen:
            continue
        seen.add(cname)
        out.append('inline constexpr uint32_t k%s = 0x%03x, k%sBytes = %d;' % (cname, offset, cname, msize))
    for array, stride in strides:
        out.append('inline constexpr uint32_t k%sStride = %d;' % (pascal(array), stride))
    out.append('}  // namespace %s' % ns)


# ---------------------------------------------------------------- VgpuProtocol.hpp
device_constants = constants(section(structures, '## Device protocol constants', '## Device protocol structures'), ['VIRTIO_GPU_'])
device_structs = structs(section(structures, '## Device protocol structures', '## Linux uAPI constants'))
uapi_constants = constants(section(structures, '## Linux uAPI constants', '## Linux uAPI structures'), ['DRM_VIRTGPU_', 'VIRTGPU_'])
uapi_structs = structs(section(structures, '## Linux uAPI structures', None))
assert len(device_structs) == 34, len(device_structs)
assert len(uapi_structs) == 14, len(uapi_structs)

out = [LICENSE, '',
       '// The virtio-gpu device protocol and the Linux virtio-gpu DRM uAPI: every constant, and the byte offset and size of every structure member, of',
       '// docs/Hardware/Virtual/VirtioGpu.Structures.md. Generated by generate_protocol.py beside this file; do not edit, generate again.',
       '//',
       '// Structures are not declared as C++ types: commands are built with ByteWriter and responses read with ByteReader at these offsets (all device',
       '// fields little-endian), so no structure is ever overlaid on memory the device writes. Arrays give the offset of their first element.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::virtio_gpu::wire {', '',
       '// --- Device protocol constants (VIRTIO_GPU_ prefix dropped)']
for name, value in device_constants:
    out.append('inline constexpr uint32_t k%s = %du;' % (pascal(name), value))
out += ['', '// --- Device protocol structures (virtio_gpu_ prefix dropped)']
for s in device_structs:
    struct_block(['virtio_gpu_'], *s, out)
out += ['', '// --- Linux uAPI constants (DRM_VIRTGPU_ / VIRTGPU_ prefix dropped)', 'namespace uapi {']
for name, value in uapi_constants:
    out.append('inline constexpr uint32_t k%s = %du;' % (pascal(name), value))
out.append('')
for s in uapi_structs:
    struct_block(['drm_virtgpu_'], *s, out)
out += ['}  // namespace uapi', '', '}  // namespace hardware::virtio_gpu::wire', '']
open(os.path.join(here, 'VgpuProtocol.hpp'), 'w').write('\n'.join(out))

# ---------------------------------------------------------------- VgpuTransportRegisters.hpp
mmio = section(main, '### virtio-mmio', '## 5. Register reference')
mmio_rows = []
for m in re.finditer(r'^\| (0x[0-9a-f]{3})(?: / (0x[0-9a-f]{3}))? \| (\w+)(?:/(\w+))? \|', mmio, re.M):
    if m.group(2):
        base = m.group(3)
        assert base.endswith('Low') and m.group(4) == 'High', m.group(0)
        mmio_rows.append((base, int(m.group(1), 16)))
        mmio_rows.append((base[:-3] + 'High', int(m.group(2), 16)))
    else:
        mmio_rows.append((m.group(3), int(m.group(1), 16)))
assert len(mmio_rows) == 29, len(mmio_rows)
magic = int(re.search(r'must read (0x[0-9a-f]+)', mmio).group(1), 16)

common = section(main, '### Common configuration (cfg_type 1)', 'device_status bits')
common_rows = [(m.group(3), int(m.group(1), 16), int(m.group(2)))
               for m in re.finditer(r'^\| (0x[0-9a-f]{2}) \| (\d) \| (\w+)', common, re.M)]
assert len(common_rows) == 18, len(common_rows)

status = re.search(r'device_status bits: (.*?)\. Writing 0', main).group(1)
status_bits = [(pascal(m.group(1)), int(m.group(2), 16)) for m in re.finditer(r'([A-Z_]+) (0x[0-9a-f]{2})', status)]
assert len(status_bits) == 6, status_bits

cap = section(main, 'Each capability is 16 bytes:', 'The shared memory region with ID 1')
cap_rows = [(m.group(3), int(m.group(1)), int(m.group(2))) for m in re.finditer(r'^\| (\d+) \| (\d) \| (\w+)', cap, re.M)]
assert [r[0] for r in cap_rows] == ['cap_vndr', 'cap_next', 'cap_len', 'cfg_type', 'bar', 'id', 'padding', 'offset', 'length'], cap_rows
cfg_names = {1: 'Common', 2: 'Notify', 3: 'Isr', 4: 'Device', 5: 'PciConfig', 8: 'SharedMemory', 9: 'Vendor'}
cfg_rows = [(int(m.group(1)), m.group(2)) for m in re.finditer(r'^\| (\d) \| ([A-Z][^|]+?) \|', cap, re.M)]
assert [r[0] for r in cfg_rows] == sorted(cfg_names), cfg_rows
notify_mult = int(re.search(r'`notify_off_multiplier` at offset (\d+)', cap).group(1))
shm_hi = re.search(r'`offset_hi` at (\d+) and `length_hi` at (\d+)', cap)

transport = re.search(r'Transport features the Linux driver uses: (.*?)through the generic', main, re.S).group(1)
transport_bits = [(pascal(m.group(1)), int(m.group(2))) for m in re.finditer(r'([A-Z_0-9]+) \((\d+)', transport)]
assert [n for n, _ in transport_bits] == ['Version1', 'AccessPlatform', 'RingIndirectDesc'], transport_bits
event_idx = int(re.search(r'event-index feature \((\d+)\)', main).group(1))

ring = section(main, '### Virtqueues', 'A control command is one descriptor chain')
assert 'flags (16: NEXT 1, WRITE 2 (device writes), INDIRECT 4)' in ring
assert 'Alignments: descriptor table 16, available ring 2, used\nring 4.' in ring
assert '(16; bit 0 NO_INTERRUPT)' in ring and '(16; bit\n0 NO_NOTIFY)' in ring
isr = re.search(r'ISR status \(one byte, read to acknowledge; bit 0 queue interrupt, bit 1 configuration change\)', main)
assert isr

out = [LICENSE, '',
       '// The virtio transport registers virtio-gpu is reached through (docs/Hardware/Virtual/VirtioGpu.md sections 4-6): the virtio-mmio window, the',
       '// PCI vendor capabilities, the common configuration, the status bits, the transport feature bits and the split-ring constants. Generated by',
       '// generate_protocol.py beside this file from the document\'s tables; do not edit, generate again.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::virtio_gpu::wire {', '',
       '// --- virtio-mmio registers (offsets in the window)']
for name, offset in mmio_rows:
    out.append('inline constexpr uint32_t kMmio%s = 0x%03x;' % (name, offset))
out.append('inline constexpr uint32_t kMmioMagic = 0x%08xu;   // "virt"' % magic)
out += ['', '// --- PCI vendor-specific capability (ID 0x09): field offsets and sizes']
for name, offset, size in cap_rows:
    out.append('inline constexpr uint32_t kCap%s = %d, kCap%sBytes = %d;' % (pascal(name), offset, pascal(name), size))
out.append('inline constexpr uint32_t kCapNotifyOffMultiplier = %d;' % notify_mult)
out.append('inline constexpr uint32_t kCapOffsetHi = %s, kCapLengthHi = %s;' % (shm_hi.group(1), shm_hi.group(2)))
out.append('inline constexpr uint8_t kCapVendorId = 0x09;')
for number, _ in cfg_rows:
    out.append('inline constexpr uint8_t kCfgType%s = %d;' % (cfg_names[number], number))
out += ['', '// --- Common configuration (cfg_type 1): offset and width of each field']
for name, offset, size in common_rows:
    out.append('inline constexpr uint32_t kCommon%s = 0x%02x, kCommon%sBytes = %d;' % (pascal(name), offset, pascal(name), size))
out += ['', '// --- device_status bits']
for name, value in status_bits:
    out.append('inline constexpr uint8_t kStatus%s = 0x%02x;' % (name, value))
out += ['', '// --- Transport feature bits (bit numbers in the 64-bit feature word)']
for name, bit in transport_bits:
    out.append('inline constexpr uint32_t kTransport%s = %d;' % (name, bit))
out.append('inline constexpr uint32_t kTransportEventIdx = %d;' % event_idx)
out += ['', '// --- ISR status (PCI) and InterruptStatus (MMIO) bits',
        'inline constexpr uint32_t kInterruptQueue = 1u << 0;', 'inline constexpr uint32_t kInterruptConfig = 1u << 1;',
        '', '// --- Split virtqueue',
        'inline constexpr uint16_t kDescNext = 1, kDescWrite = 2, kDescIndirect = 4;',
        'inline constexpr uint32_t kDescBytes = 16;',
        'inline constexpr uint16_t kAvailNoInterrupt = 1, kUsedNoNotify = 1;',
        'inline constexpr uint32_t kDescAlign = 16, kAvailAlign = 2, kUsedAlign = 4;',
        'inline constexpr uint16_t kNoMsixVector = 0xffff;',
        '', '}  // namespace hardware::virtio_gpu::wire', '']
open(os.path.join(here, 'VgpuTransportRegisters.hpp'), 'w').write('\n'.join(out))
print('VgpuProtocol.hpp: %d device constants, %d device structures, %d uAPI constants, %d uAPI structures' %
      (len(device_constants), len(device_structs), len(uapi_constants), len(uapi_structs)))
print('VgpuTransportRegisters.hpp: %d MMIO registers, %d common-configuration fields' % (len(mmio_rows), len(common_rows)))
