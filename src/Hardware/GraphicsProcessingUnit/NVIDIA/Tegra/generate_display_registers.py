#!/usr/bin/env python3
# Writes NvTegraDisplayRegisters.hpp from docs/Hardware/Nvidia/Tegra.DisplayRegisters.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_display_registers.py
# The header is generated so that the register tables and the document cannot drift: change the document and generate again; do not edit the header.
#
# For every section of the document (display controller, SOR, HDMI, DSI, DPAUX) the header has one namespace (dc_reg, sor_reg, hdmi_reg, dsi_reg,
# dpaux_reg). In it, every register is a constexpr WORD offset (byte = word * 4, Tegra.DisplayRegisters.md "How to read them"), an array register is a
# function of its index, and the fields of a register live in a namespace named after the register with a trailing underscore:
#   dc_reg::DC_CMD_STATE_CONTROL                           0x041
#   dc_reg::DC_COM_PIN_OUTPUT_SELECT(4)                    0x318
#   dc_reg::DC_CMD_STATE_CONTROL_::GENERAL_ACT_REQ         0x1
#   dc_reg::DC_WIN_POSITION_::V_POSITION(y)                (y & 0x1fff) << 16      (a "bits hi:lo" field)
#   dc_reg::DC_WIN_POSITION_::V_POSITION_FIELD             0x1fff0000              (its mask)
# Field macros the document quotes as C expressions become functions of their parameters; one that needs a helper the header lacks (DSI_TIMING_FIELD's
# DIV_ROUND_CLOSEST) is left out with a comment, and the code computes it where it is used.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.DisplayRegisters.md'), encoding='utf-8').read()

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

SECTIONS = [('Display controller (`dc.h`)', 'dc_reg', 232), ('sor (`sor.h`)', 'sor_reg', 136), ('hdmi (`hdmi.h`)', 'hdmi_reg', 152),
            ('dsi (`dsi.h`)', 'dsi_reg', 71), ('dpaux (`dpaux.h`)', 'dpaux_reg', 18)]
PARAMETERS = ('x', 'value', 'channel')


def section(title):
    start = md.index('\n## ' + title + '\n')
    end = md.find('\n## ', start + 1)
    return md[start:end if end >= 0 else len(md)]


def field_lines(name, text):
    """C++ lines for one field definition of the table."""
    m = re.fullmatch(r'([A-Za-z0-9_]+): (.*)', text)
    assert m, text
    field, rest = m.group(1), m.group(2)
    if rest == '0':
        return [field], ['inline constexpr uint32_t %s = 0;' % field]
    m = re.fullmatch(r'(0x[0-9a-f]+) \((?:bit \d+|\d+<<\d+)\)', rest)
    if m:
        return [field], ['inline constexpr uint32_t %s = %s;' % (field, m.group(1))]
    m = re.fullmatch(r'bits (\d+):(\d+)', rest)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        assert 31 >= hi >= lo >= 0, text
        width_mask = (1 << (hi - lo + 1)) - 1
        return [field, field + '_FIELD', field + '_SHIFT'], [
            'inline constexpr uint32_t %s_SHIFT = %d;' % (field, lo),
            'inline constexpr uint32_t %s_FIELD = 0x%xu;' % (field, width_mask << lo),
            'constexpr uint32_t %s(uint32_t v) { return (v & 0x%xu) << %d; }' % (field, width_mask, lo)]
    m = re.fullmatch(r'`(.*)`', rest)
    assert m, text
    expression = m.group(1)
    if 'DIV_ROUND_CLOSEST' in expression:
        return [], ['// %s: %s (computed where it is used)' % (field, expression)]
    call = re.fullmatch(r'([A-Za-z0-9_]+)\((\d+)\)', expression)
    if call:
        return [field], ['inline constexpr uint32_t %s = %s(%s);' % (field, call.group(1), call.group(2))]
    identifiers = set(re.findall(r'[A-Za-z_][A-Za-z0-9_]*', re.sub(r'0x[0-9a-fA-F]+', '', expression)))
    parameters = [p for p in PARAMETERS if p in identifiers]
    assert parameters and identifiers <= set(PARAMETERS), (text, identifiers)
    signature = ', '.join('uint32_t %s' % p for p in parameters)
    return [field], ['constexpr uint32_t %s(%s) { return static_cast<uint32_t>(%s); }' % (field, signature, expression)]


def register_lines(namespace, text, expected):
    out = []
    names = set()
    count = 0
    for line in text.splitlines():
        if not line.startswith('| 0x'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        assert len(cells) == 4, line
        word, byte, name, fields = cells
        assert name not in names, name
        names.add(name)
        count += 1
        m = re.fullmatch(r'(0x[0-9a-f]+)(?:\+(\d+)\*([a-z]))?', word)
        assert m, word
        base = int(m.group(1), 16)
        bm = re.fullmatch(r'(0x[0-9a-f]+)(?:\+(\d+)\*([a-z]))?', byte)
        assert bm and int(bm.group(1), 16) == base * 4, (word, byte)
        if m.group(2):
            stride, index = int(m.group(2)), m.group(3)
            assert int(bm.group(2)) == stride * 4, (word, byte)
            out.append('constexpr uint32_t %s(uint32_t %s) { return 0x%03x + %d * %s; }' % (name, index, base, stride, index))
        else:
            out.append('inline constexpr uint32_t %s = 0x%03x;' % (name, base))
        definitions = [f.strip() for f in fields.split('; ') if f.strip()]
        if definitions:
            seen = set()
            body = []
            for definition in definitions:
                idents, lines = field_lines(name, definition)
                for ident in idents:
                    assert ident not in seen, (name, ident)
                    seen.add(ident)
                body += lines
            out.append('namespace %s_ {' % name)
            out += ['  ' + b for b in body]
            out.append('}  // namespace %s_' % name)
    assert count == expected, (namespace, count)
    return out


out = [LICENSE, '',
       '// Display register tables of the Tegra unit (docs/Hardware/Nvidia/Tegra.md 5.4-5.6), generated from docs/Hardware/Nvidia/Tegra.DisplayRegisters.md',
       '// by generate_display_registers.py beside this file. Do not edit: change the document and generate again.',
       '//',
       '// Offsets are WORD offsets (byte = word * 4). The display controller table covers two layouts (Tegra.DisplayRegisters.md): registers whose names',
       '// contain CORE, COREPVT, PCALC, IHUB, WINDOWGROUP, WGRP, PRECOMP, CDE, CROPPED or PLANAR_STORAGE exist only on nvdisplay (Tegra186/194) and share',
       '// words with legacy registers. The interrupt bits of DC_CMD_INT_STATUS/MASK/ENABLE/TYPE are listed under DC_CMD_INT_POLARITY_.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::nv_tegra {',
       '']
for title, namespace, expected in SECTIONS:
    out.append('namespace %s {' % namespace)
    out += register_lines(namespace, section(title), expected)
    out.append('}  // namespace %s' % namespace)
    out.append('')
out += ['}  // namespace hardware::nv_tegra', '']
open(os.path.join(root, 'NvTegraDisplayRegisters.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
