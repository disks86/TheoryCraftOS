#!/usr/bin/env python3
# Writes NvTegraHdcpRegisters.hpp from docs/Hardware/Nvidia/Tegra.md sections 12.13 (HDCP 1.x) and 12.14 (LVDS through the SOR). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_hdcp_registers.py
# The header is generated so that the tables and the document cannot drift: change the document and generate again; do not edit the header.
#
# From 12.13: the register table (one column per transmitter: the HDMI block, the SOR in TMDS mode, the SOR in DP mode) becomes one NvTegraHdcpWords
# value per column, a register the column leaves empty is 0 (no HDCP register sits at word 0); the "CTRL bits" line and the KEY_CTRL contents become
# bit constants. From 12.14: the SOR_LVDS field table becomes masks (and a value function for multi-bit fields).
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.md'), encoding='utf-8').read()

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


def section(title):
    start = md.index('### ' + title)
    end = md.find('\n### ', start + 4)
    nxt = md.find('\n## ', start + 4)
    if end < 0 or (0 <= nxt < end):
        end = nxt
    return md[start:end]


def table_rows(text, header):
    lines = text.splitlines()
    i = next(n for n, l in enumerate(lines) if l.startswith(header))
    rows = []
    for l in lines[i + 2:]:
        if not l.startswith('|'):
            break
        rows.append([c.strip() for c in l.strip().strip('|').split('|')])
    return rows


def expand_names(cell):
    # "AN_MSB / AN_LSB", "SPRIME_MSB / LSB2 / LSB1", "KEY_DEBUG0..2", "KEY_HDCP_KEY_0..3", "CTRL"
    out = []
    parts = [p.strip() for p in cell.split('/')]
    prefix = parts[0][:parts[0].rfind('_') + 1] if '_' in parts[0] else ''
    for n, p in enumerate(parts):
        m = re.fullmatch(r'(\w*?)(\d+)\.\.(\d+)', p)
        if m:
            base, first, last = m.group(1), int(m.group(2)), int(m.group(3))
            out += ['%s%d' % (base, k) for k in range(first, last + 1)]
            continue
        out.append(p if n == 0 or p.startswith(prefix) else prefix + p)
    return out


def expand_words(cell, count):
    if cell == '':
        return [0] * count
    m = re.fullmatch(r'(0x[0-9a-f]+)-(0x[0-9a-f]+)', cell)
    if m:
        first, last = int(m.group(1), 16), int(m.group(2), 16)
        words = list(range(first, last + 1))
    else:
        words = [int(w.strip(), 16) for w in cell.split('/')]
    if len(words) != count:
        sys.exit('generate_hdcp_registers: %r does not give %d words' % (cell, count))
    return words


def bit_list(text):
    # "RUN 0, CRYPT_ENABLED 1, ..." -> [(name, bit)]
    return [(n, int(b)) for n, b in re.findall(r'([A-Z][A-Z0-9_]+) (\d+)', text)]


hdcp = section('12.13 HDCP 1.x')
rows = table_rows(hdcp, '| Register | HDMI block |')
fields = []        # (field name, [hdmi, tmds, dp])
key_ctrl = []
for name_cell, hdmi_cell, tmds_cell, dp_cell, contents in rows:
    names = expand_names(name_cell)
    cols = [expand_words(c, len(names)) for c in (hdmi_cell, tmds_cell, dp_cell)]
    for k, n in enumerate(names):
        fields.append((n.lower(), [cols[0][k], cols[1][k], cols[2][k]]))
    if name_cell == 'KEY_CTRL':
        key_ctrl = bit_list(contents)
ctrl_line = re.search(r'CTRL bits: (.*)\.', hdcp).group(1)
ctrl = bit_list(ctrl_line)
if len(fields) < 30 or not ctrl or not key_ctrl:
    sys.exit('generate_hdcp_registers: the 12.13 table did not parse')

lvds = section('12.14 LVDS through the SOR (Tegra124)')
lvds_fields = []   # (name, hi, lo)
for bits, name, meaning in table_rows(lvds, '| Bits | Field |'):
    bit_parts = [b.strip() for b in bits.split('/')]
    names = expand_names(name)
    if len(bit_parts) > 1 and len(bit_parts) == len(names):   # "9 / 8 | PD_TXCB / PD_TXCA"
        for b, n in zip(bit_parts, names):
            lvds_fields.append((n, int(b), int(b)))
        continue
    m = re.fullmatch(r'(\d+):(\d+)', bits)
    hi, lo = (int(m.group(1)), int(m.group(2))) if m else (int(bits), int(bits))
    m = re.fullmatch(r'(\w*?)(\d+)\.\.(\d+)', name)
    if m:                                       # "7:4 | PD_TXDB_3..0": one bit per lane, the highest lane at the top
        base, first, last = m.group(1), int(m.group(2)), int(m.group(3))
        lanes = range(first, last - 1, -1) if first > last else range(first, last + 1)
        for k, lane in enumerate(lanes):
            bit = hi - k if first > last else lo + k
            lvds_fields.append(('%s%d' % (base, lane), bit, bit))
        lvds_fields.append((base.rstrip('_') + '_ALL', hi, lo))
        continue
    lvds_fields.append((name, hi, lo))
if len(lvds_fields) < 15:
    sys.exit('generate_hdcp_registers: the 12.14 table did not parse')

out = [LICENSE, '',
       '// HDCP 1.x and LVDS register tables of the Tegra unit (docs/Hardware/Nvidia/Tegra.md 12.13, 12.14), generated from that document by',
       '// generate_hdcp_registers.py beside this file. Do not edit: change the document and generate again.',
       '//',
       '// Offsets are WORD offsets (byte = word * 4) in the register file of the transmitter: the HDMI block (Tegra20-124) or the SOR. A word of 0 means',
       '// the transmitter has no such register.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::nv_tegra {',
       '',
       'namespace hdcp_reg {',
       '',
       '// The HDCP registers of one transmitter (12.13).',
       'struct NvTegraHdcpWords {']
for n, _ in fields:
    out.append('  uint16_t %s;' % n)
out.append('};')
out.append('')
for k, (cname, what) in enumerate((('kHdmiWords', 'the HDMI block'), ('kSorTmdsWords', 'the SOR driving TMDS'), ('kSorDpWords', 'the SOR driving DP'))):
    out.append('// %s' % what)
    out.append('inline constexpr NvTegraHdcpWords %s = {' % cname)
    out.append(',\n'.join('    0x%03x' % w[k] for _, w in fields) + ',')
    out.append('};')
out.append('')
out.append('// CTRL bits')
for n, b in ctrl:
    out.append('inline constexpr uint32_t CTRL_%s = 1u << %d;' % (n, b))
out.append('// KEY_CTRL bits')
for n, b in key_ctrl:
    out.append('inline constexpr uint32_t KEY_CTRL_%s = 1u << %d;' % (n, b))
out.append('')
out.append('}  // namespace hdcp_reg')
out.append('')
out.append('// SOR_LVDS (word 0x1c) fields (12.14).')
out.append('namespace sor_lvds {')
for n, hi, lo in lvds_fields:
    mask = ((1 << (hi - lo + 1)) - 1) << lo
    out.append('inline constexpr uint32_t SOR_LVDS_%s = 0x%x;' % (n, mask))
    if hi != lo:
        out.append('constexpr uint32_t SOR_LVDS_%s_VALUE(uint32_t v) { return (v << %d) & 0x%xu; }' % (n, lo, mask))
out.append('}  // namespace sor_lvds')
out.append('')
out.append('}  // namespace hardware::nv_tegra')
out.append('')
open(os.path.join(root, 'NvTegraHdcpRegisters.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
