#!/usr/bin/env python3
# Writes IntelDisplaySklBxtDsiRegisters.hpp from the `vlv_dsi_regs.h` table of docs/Hardware/Intel/DisplaySkylakeAndLater.DsiRegisters.md
# (the MIPI DSI controller of Broxton and Gemini Lake, document 12.15.2). Run from anywhere:
#   python3 src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_dsi_registers.py
#
# What a table row becomes (names: the Linux macro name in PascalCase, in namespace bxtdsi):
#   `NAME(display,port)` | 0xA (port A), 0xC (port C) ...  -> constexpr uint32_t Name(uint32_t port)   port 0 = A, 1 = C
#   `NAME(tc)` | the same                                  -> the same
#   `NAME(display,port,n)` | 0xA + 4*n (port A), ...       -> constexpr uint32_t Name(uint32_t port, uint32_t n)
#   `NAME` | 0xOFFSET [on ...]                             -> inline constexpr uint32_t kName = 0xOFFSET;
#   `NAME` | not MMIO: 0xVALUE                             -> inline constexpr uint32_t kName = 0xVALUE;
#   fields: `F` [h:l] or [b] -> Field kF{l, bits}; `F` = v<<n -> uint32_t kF (the placed value).
#   `F_SHIFT` = n values are not emitted (the Field carries the shift); functional forms (`F(n)`: ...) are listed at the end.
# A name already taken keeps its first definition and is listed at the end, so nothing is dropped silently.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'Intel', 'DisplaySkylakeAndLater.DsiRegisters.md')
OUTPUT = os.path.join(root, 'IntelDisplaySklBxtDsiRegisters.hpp')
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
    parts = [p for p in name.split('_') if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    return out if out[:1].isalpha() else 'R' + out


def section_rows(text, heading):
    start = text.index(heading)
    rest = text[start + len(heading):]
    end = rest.find('\n## ')
    body = rest if end < 0 else rest[:end]
    rows = []
    for line in body.splitlines():
        if not line.startswith('| `'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) < 3:
            continue
        rows.append(cells[:3])
    return rows


def main():
    with open(SOURCE, encoding='utf-8') as f:
        text = f.read()
    rows = section_rows(text, '## `vlv_dsi_regs.h`')
    out = []
    names = set()
    skipped = []

    def take(name, what):
        if name in names:
            skipped.append(f'{what} (name {name} already defined)')
            return False
        names.add(name)
        return True

    for name_cell, offset_cell, fields_cell in rows:
        m = re.fullmatch(r'`(\w+)(?:\(([\w,]*)\))?`', name_cell)
        if not m:
            skipped.append(f'row {name_cell}')
            continue
        macro, args = m.group(1), (m.group(2) or '')
        args = [a for a in args.split(',') if a and a != 'display']
        ident = pascal(macro)
        emitted = False
        notmmio = re.fullmatch(r'not MMIO: (0x[0-9A-Fa-f]+).*', offset_cell)
        two = re.fullmatch(r'(0x[0-9A-Fa-f]+)( \+ 4\*n)? \(port A\), (0x[0-9A-Fa-f]+)(?: \+ 4\*n)? \(port C\)(?: on Broxton/Gemini Lake)?', offset_cell)
        one = re.fullmatch(r'(0x[0-9A-Fa-f]+)(?: on Broxton/Gemini Lake)?', offset_cell)
        if notmmio and not args:
            if take('k' + ident, macro):
                out.append(f'inline constexpr uint32_t k{ident} = {notmmio.group(1)};')
            emitted = True
        elif two and args:
            a, c = int(two.group(1), 16), int(two.group(3), 16)
            if c - a != 0x800:
                skipped.append(f'row {macro} (port C is not port A + 0x800)')
            elif take(ident, macro):
                if two.group(2):
                    out.append(f'constexpr uint32_t {ident}(uint32_t port, uint32_t n) {{ return 0x{a:X}u + port * 0x800u + n * 4u; }}')
                else:
                    out.append(f'constexpr uint32_t {ident}(uint32_t port) {{ return 0x{a:X}u + port * 0x800u; }}')
            emitted = True
        elif one and not two:
            if take('k' + ident, macro):
                out.append(f'inline constexpr uint32_t k{ident} = {one.group(1)};')
            emitted = True
        if not emitted:
            skipped.append(f'row {macro} ({offset_cell})')
            continue
        if not fields_cell:
            continue
        for field in [x.strip() for x in fields_cell.split('; ') if x.strip()]:
            fm = re.fullmatch(r'`(\w+)` \[(\d+)(?::(\d+))?\]', field)
            vm = re.fullmatch(r'`(\w+)` = (0x[0-9A-Fa-f]+|\d+)<<(\d+)', field)
            sm = re.fullmatch(r'`(\w+)` = (0x[0-9A-Fa-f]+|\d+)', field)
            if fm:
                hi = int(fm.group(2))
                lo = int(fm.group(3)) if fm.group(3) is not None else hi
                if lo > hi:
                    hi, lo = lo, hi
                fname = 'k' + pascal(fm.group(1))
                if take(fname, f'{macro}.{fm.group(1)}'):
                    out.append(f'inline constexpr Field {fname}{{{lo}, {hi - lo + 1}}};')
            elif vm:
                fname = 'k' + pascal(vm.group(1))
                if take(fname, f'{macro}.{vm.group(1)}'):
                    out.append(f'inline constexpr uint32_t {fname} = {vm.group(2)}u << {vm.group(3)};')
            elif sm and sm.group(1).endswith('_SHIFT'):
                continue
            else:
                skipped.append(f'{macro}: {field}')

    lines = [LICENSE, '',
             '// The MIPI DSI controller of Broxton and Gemini Lake (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.15.2).',
             '// Generated from the `vlv_dsi_regs.h` table of docs/Hardware/Intel/DisplaySkylakeAndLater.DsiRegisters.md by generate_dsi_registers.py beside',
             '// this file: change the document and generate again; do not edit this file. Name(port) is the offset for port 0 = A (0x6B000 block) or',
             '// 1 = C (0x6B800 block); k<Field> is a driver::RegisterField or a placed value.',
             '#pragma once',
             '#include <stdint.h>',
             '#include "Hardware/Driver/RegisterSpace.hpp"',
             '',
             'namespace hardware::intel_display_skl::bxtdsi {',
             '',
             'using Field = driver::RegisterField;',
             '']
    lines += out
    lines.append('')
    lines.append('// Not turned into code (functional forms the table writes out per index, and repeated names):')
    for s in skipped:
        lines.append(f'//   {s}')
    lines.append('')
    lines.append('}  // namespace hardware::intel_display_skl::bxtdsi')
    lines.append('')
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines))
    print(f'{OUTPUT}: {len(out)} definitions, {len(skipped)} items listed')


if __name__ == '__main__':
    main()
