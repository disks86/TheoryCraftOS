#!/usr/bin/env python3
# Writes AmdPolarisPackets.hpp from docs/Hardware/AMD/VolcanicIslandsPolaris.Commands.md:
#   section 1 -> the PM4 type-3 opcodes the kernel uses, with the bit and shift constants of their bodies (namespace pm4)
#   section 3 -> the SDMA 3.0 opcodes, sub-opcodes and every packet layout (namespace sdma)
# Run from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_packets.py
# The output is not to be edited by hand: change the document and generate again.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOC = os.path.join(REPO, 'docs', 'Hardware', 'AMD', 'VolcanicIslandsPolaris.Commands.md')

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
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    if out[:1].isdigit():
        out = 'N' + out
    return out


def strip(name, prefixes):
    for p in prefixes:
        if name.startswith(p):
            return name[len(p):]
    return name


def parse():
    with open(DOC, encoding='utf-8') as f:
        lines = f.read().splitlines()
    section = None
    pm4 = []            # (opcode, name, [defs])
    sdma_ops = []       # (name, value)
    packets = []        # (name, [(dw, word, [(field, hi, lo)])])
    packet = None
    for line in lines:
        if line.startswith('## '):
            section = line[3:].split('.')[0].strip()
            packet = None
            continue
        if line.startswith('#### '):
            packet = (line[5:].strip(), [])
            packets.append(packet)
            continue
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if section == '1' and len(cells) == 3 and cells[0].startswith('0x'):
            defs = [d.strip() for d in cells[2].split(';') if d.strip()]
            pm4.append((int(cells[0], 16), cells[1].strip('`'), defs))
        elif section == '3' and packet is None and len(cells) == 2 and cells[0].startswith('`SDMA_'):
            sdma_ops.append((cells[0].strip('`'), int(cells[1], 0)))
        elif section == '3' and packet is not None and len(cells) == 3 and cells[0].isdigit():
            fields = []
            for field in cells[2].split(';'):
                m = re.match(r'\s*(\w+)\s*\[(\d+)(?::(\d+))?\]', field)
                if m:
                    hi = int(m.group(2))
                    lo = int(m.group(3)) if m.group(3) is not None else hi
                    fields.append((m.group(1), hi, lo))
            packet[1].append((int(cells[0]), cells[1], fields))
    return pm4, sdma_ops, packets


def emit():
    pm4, sdma_ops, packets = parse()
    out = [LICENSE, '']
    out.append('// The PM4 and SDMA packet definitions of GFX8 (docs/Hardware/AMD/VolcanicIslandsPolaris.Commands.md sections 1 and 3), written by')
    out.append('// generate_packets.py beside this file. Do not edit.')
    out.append('#pragma once')
    out.append('#include <stdint.h>')
    out.append('#include "Hardware/Driver/RegisterSpace.hpp"')
    out.append('')
    out.append('namespace hardware::amd_polaris::pm4 {')
    out.append('')
    out.append('// Type-3 opcodes (header bits 15:8).')
    seen = set()
    for opcode, name, _ in pm4:
        cname = 'kOp' + pascal(strip(name, ['PACKET3_']))
        out.append(f'inline constexpr uint32_t {cname} = 0x{opcode:02X};')
        seen.add(cname)
    out.append('')
    out.append('// Body fields: a single bit as its mask (kBit...), a field as its lowest bit (kShift...), a constant as its value (k...).')
    for opcode, name, defs in pm4:
        for d in defs:
            m = re.match(r'(\w+)\(x\)\s*\[from (\d+)\]$', d)
            if m:
                cname = 'kShift' + pascal(strip(m.group(1), ['PACKET3_']))
                if cname not in seen:
                    out.append(f'inline constexpr uint32_t {cname} = {m.group(2)};   // {name}')
                    seen.add(cname)
                continue
            m = re.match(r'(\w+)\s*\[(\d+)\]$', d)
            if m:
                cname = 'kBit' + pascal(strip(m.group(1), ['PACKET3_']))
                if cname not in seen:
                    out.append(f'inline constexpr uint32_t {cname} = 1u << {m.group(2)};   // {name}')
                    seen.add(cname)
                continue
            m = re.match(r'(\w+)\s*=\s*\(?\s*(0x[0-9A-Fa-f]+|\d+)\s*(?:<<\s*(\d+))?\s*\)?$', d)
            if m:
                cname = 'k' + pascal(strip(m.group(1), ['PACKET3_']))
                value = int(m.group(2), 0) << (int(m.group(3)) if m.group(3) else 0)
                if cname not in seen:
                    out.append(f'inline constexpr uint32_t {cname} = 0x{value:08X}u;   // {name}')
                    seen.add(cname)
    out.append('')
    out.append('}  // namespace hardware::amd_polaris::pm4')
    out.append('')
    out.append('namespace hardware::amd_polaris::sdma {')
    out.append('')
    out.append('using Field = driver::RegisterField;')
    out.append('')
    out.append('// Opcodes (header bits 7:0) and sub-opcodes (bits 15:8).')
    for name, value in sdma_ops:
        cname = 'k' + pascal(strip(name, ['SDMA_']))
        out.append(f'inline constexpr uint32_t {cname} = {value};')
    out.append('')
    out.append('// Packet layouts: k<Packet>Dwords is the packet length (the highest DW + 1); k<Packet>_<Field> is the field within its dword, and')
    out.append('// k<Packet>_<Field>Dw that dword\'s index.')
    for name, rows in packets:
        pname = pascal(strip(name, ['SDMA_PKT_']))
        last = max(dw for dw, _, _ in rows)
        out.append(f'inline constexpr uint32_t k{pname}Dwords = {last + 1};')
        used = set()
        for dw, word, fields in rows:
            for field, hi, lo in fields:
                fname = f'k{pname}_{pascal(field)}'
                if fname in used:
                    fname = f'{fname}Dw{dw}'
                used.add(fname)
                out.append(f'inline constexpr Field {fname}{{{lo}, {hi - lo + 1}}};')
                out.append(f'inline constexpr uint32_t {fname}Dw = {dw};')
    out.append('')
    out.append('}  // namespace hardware::amd_polaris::sdma')
    out.append('')
    with open(os.path.join(HERE, 'AmdPolarisPackets.hpp'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print(f'AmdPolarisPackets.hpp: {len(pm4)} PM4 opcodes, {len(sdma_ops)} SDMA opcodes, {len(packets)} SDMA packets')


if __name__ == '__main__':
    emit()
