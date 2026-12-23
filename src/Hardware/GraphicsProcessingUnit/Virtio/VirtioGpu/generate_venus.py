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
# Writes VgpuVenusTables.hpp (namespace wire::venus) from two documents:
#   VirtioGpu.Venus.md  "Command types"       every command-type value, its name and its aliases
#                       "Command parameters"  the return type of every command (how wide the reply's return value is)
#                       "Venus structures"    the sType value of every Venus structure
#                       "Flags"               the command flags and the ring status bits
#   VirtioGpu.md        "The Venus ring"      the offsets of head, tail, status and the command buffer in Mesa's ring layout
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_venus.py
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))


def read(name):
    with open(os.path.join(repo, 'docs/Hardware/Virtual', name)) as f:
        return f.read()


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


def section(text, heading):
    start = text.index(heading)
    rest = text[start + len(heading):]
    m = re.search(r'\n#{1,4} ', rest)
    return rest[:m.start()] if m else rest


def rows(block):
    out = []
    for line in block.splitlines():
        line = line.strip()
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        out.append(cells)
    return out


def cname(vk_name):
    return 'k' + vk_name[0].upper() + vk_name[1:]


RETURNS = {
    'void': 'Void',
    'VkResult': 'Result',
    'uint32_t': 'U32',
    'uint64_t': 'U64',
    'VkDeviceAddress': 'U64',
    'VkDeviceSize': 'U64',
    'PFN_vkVoidFunction': 'NotSerializable',
}


def main():
    venus = read('VirtioGpu.Venus.md')
    main_doc = read('VirtioGpu.md')

    # Command types.
    types = {}
    aliases = {}
    for cells in rows(section(venus, '## Command types')):
        if not cells[0].isdigit():
            continue
        value = int(cells[0])
        name = cells[1]
        assert value not in types, value
        types[value] = name
        aliases[value] = [a.strip() for a in cells[3].split(',') if a.strip()] if len(cells) > 3 else []
    m = re.search(r'(\d+) command types \((\d+) names including aliases\), values 0 to (\d+)', venus)
    assert m, 'command-type summary line'
    count, names, top = int(m.group(1)), int(m.group(2)), int(m.group(3))
    assert len(types) == count, (len(types), count)
    assert len(types) + sum(len(a) for a in aliases.values()) == names
    assert max(types) == top

    # Return types.
    returns = {}
    for cells in rows(section(venus, '## Command parameters')):
        if not cells[0].isdigit():
            continue
        value = int(cells[0])
        assert types.get(value) == cells[1], (value, cells[1])
        assert cells[2] in RETURNS, cells[2]
        returns[value] = RETURNS[cells[2]]
    assert set(returns) == set(types)

    # Structure types.
    stypes = []
    for cells in rows(section(venus, '## Venus structures')):
        if len(cells) == 5 and cells[1].isdigit():
            stypes.append((cells[0], int(cells[1]), int(cells[2]), cells[3]))
    assert len(stypes) == 11, len(stypes)
    for name, value, _, _ in stypes:
        assert value == 1000384000 + (value - 1000384000), name

    # Flags.
    flags_block = section(venus, 'Flags:')
    assert 'bit 0 GENERATE_REPLY' in flags_block
    status = re.search(r'bit 0 IDLE .*?bit 1 FATAL .*?bit 2 ALIVE', flags_block)
    assert status, 'ring status bits'

    # The ring layout.
    layout = {}
    ring_block = section(main_doc, 'The Venus ring, all in one shared-memory blob')
    for cells in rows(ring_block):
        if cells[0].startswith('0x'):
            field = cells[2].split()[0].strip('`:')
            if cells[0].lower().startswith('0xc0 + '):
                continue
            layout[field] = int(cells[0], 16)
    assert layout == {'head': 0x00, 'tail': 0x40, 'status': 0x80, 'command': 0xc0}, layout

    out = [LICENSE, '']
    out.append('// The Venus tables (docs/Hardware/Virtual/VirtioGpu.Venus.md: command types, return types, Venus structure types, flags;')
    out.append('// VirtioGpu.md section 10 "The Venus ring": Mesa\'s ring layout). Generated by generate_venus.py beside this file; do not edit,')
    out.append('// generate again.')
    out.append('#pragma once')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('namespace hardware::virtio_gpu::wire::venus {')
    out.append('')
    out.append('// How wide the return value at the start of a reply is (after the command type).')
    out.append('enum class Returns : uint8_t { Void, Result, U32, U64, NotSerializable };')
    out.append('')
    out.append('struct CommandInfo {')
    out.append('  const char* name;   // nullptr: an unassigned value')
    out.append('  Returns returns;')
    out.append('};')
    out.append('')
    out.append(f'inline constexpr uint32_t kCommandTypeCount = {top + 1}u;   // values 0..{top}')
    out.append(f'inline constexpr uint32_t kAssignedCommandTypes = {count}u;')
    out.append('')
    out.append('// Command types (VkCommandTypeEXT); aliases share the value of the command they alias.')
    for value in sorted(types):
        out.append(f'inline constexpr uint32_t {cname(types[value])} = {value}u;')
        for a in aliases[value]:
            out.append(f'inline constexpr uint32_t {cname(a)} = {value}u;   // alias of {types[value]}')
    out.append('')
    out.append('inline constexpr CommandInfo kCommands[kCommandTypeCount] = {')
    for value in range(top + 1):
        if value in types:
            out.append(f'    {{"{types[value]}", Returns::{returns[value]}}},   // {value}')
        else:
            out.append(f'    {{nullptr, Returns::Void}},   // {value}: unassigned')
    out.append('};')
    out.append('')
    out.append('// Venus structure types (VK_MESA_venus_protocol, extension 385): 1000384000 + offset.')
    for name, value, version, struct in stypes:
        parts = name.lower().split('_')
        pascal = ''.join(p[:1].upper() + p[1:] for p in parts)
        out.append(f'inline constexpr int32_t kStructureType{pascal} = {value};   // {struct}, spec version {version}')
    out.append('')
    out.append('// VkCommandFlagsEXT.')
    out.append('inline constexpr uint32_t kCommandFlagGenerateReply = 1u << 0;')
    out.append('// VkRingStatusFlagsMESA (the ring\'s status word).')
    out.append('inline constexpr uint32_t kRingStatusIdle = 1u << 0;')
    out.append('inline constexpr uint32_t kRingStatusFatal = 1u << 1;')
    out.append('inline constexpr uint32_t kRingStatusAlive = 1u << 2;')
    out.append('')
    out.append('// Mesa\'s ring layout (offsets in the ring\'s shared memory).')
    out.append(f'inline constexpr uint32_t kRingHeadOffset = 0x{layout["head"]:02x}u;')
    out.append(f'inline constexpr uint32_t kRingTailOffset = 0x{layout["tail"]:02x}u;')
    out.append(f'inline constexpr uint32_t kRingStatusOffset = 0x{layout["status"]:02x}u;')
    out.append(f'inline constexpr uint32_t kRingBufferOffset = 0x{layout["command"]:02x}u;')
    out.append('')
    out.append('}  // namespace hardware::virtio_gpu::wire::venus')
    out.append('')
    with open(os.path.join(here, 'VgpuVenusTables.hpp'), 'w') as f:
        f.write('\n'.join(out))


if __name__ == '__main__':
    main()
