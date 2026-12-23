#!/usr/bin/env python3
# Writes AdrenoA4xxCrashDumpTables.hpp from the crash-dump tables of the hardware document:
#   - docs/Hardware/Qualcomm/AdrenoA4xx.md section 15: the register ranges that are safe to read, for A420/A430 and for A405;
#   - docs/Hardware/Qualcomm/AdrenoA4xx.VendorKernel.md "Crash-dump register lists": the SP/TPL1 and PPD lists (and the XPU and VBIF lists, which are
#     checked to lie inside the section 15 ranges, so that the dump reads them already);
#   - the same companion's "Debug bus" block table.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/generate_crashdump.py
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
main_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoA4xx.md')).read()
kgsl_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoA4xx.VendorKernel.md')).read()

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

RANGE_RE = re.compile(r'^0x([0-9a-f]+)(?:-0x([0-9a-f]+))?$')


def parse_ranges(cell):
    out = []
    for part in cell.split(','):
        part = part.strip()
        m = RANGE_RE.match(part)
        assert m, part
        first = int(m.group(1), 16)
        last = int(m.group(2), 16) if m.group(2) else first
        assert first <= last <= 0xffff, part
        out.append((first, last))
    return out


def table_rows(text):
    rows = []
    for line in text.splitlines():
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        rows.append(cells)
    return rows[1:]   # (the header)


def between(text, start, end):
    a = text.index(start)
    b = text.index(end, a + len(start))
    return text[a + len(start):b]


# --- Section 15 ---
section15 = main_md[main_md.index('Register ranges that are safe to read for a crash dump'):main_md.index('## 16. Quirks')]
a4x0_text = between(section15, 'A420 and A430:\n', 'A405:\n')
a405_text = section15[section15.index('A405:\n') + len('A405:\n'):]
groups_a4x0 = [(r[0], parse_ranges(r[1])) for r in table_rows(a4x0_text)]
groups_a405 = [(r[0], parse_ranges(r[1])) for r in table_rows(a405_text)]
assert [g for g, _ in groups_a4x0] == ['RBBM', 'CP', 'VSC', 'GRAS', 'RB', 'PC', 'VFD', 'VPC', 'UCHE', 'VMIDMT', 'GRAS CTX 0', 'PC CTX 0',
                                      'VFD CTX 0', 'GRAS CTX 1', 'PC CTX 1', 'VFD CTX 1', 'XPU', 'VBIF'], groups_a4x0
assert len(groups_a405) == 16 and groups_a405[-1][0] == 'VBIF version 0x20050000', [g for g, _ in groups_a405]


def flatten(groups):
    out = [r for _, rs in groups for r in rs]
    for (a0, a1), (b0, b1) in zip(out, out[1:]):
        assert a1 < b0, ('ranges out of order or overlapping', hex(a0), hex(b0))
    return out


ranges_a4x0 = flatten(groups_a4x0)
ranges_a405 = flatten(groups_a405)

# --- Companion lists ---
crash = kgsl_md[kgsl_md.index('## Crash-dump register lists'):]
lists = {r[0]: parse_ranges(r[1]) for r in table_rows(crash.split('\n\nShader memory')[0])}
sp_tpl1 = lists['SP, TPL1, SP CTX 0/1, TPL1 CTX 0/1']
ppd = lists['PPD']
xpu = lists['XPU']
vbif_lists = [v for k, v in lists.items() if k.startswith('VBIF version')]
assert len(vbif_lists) == 3
flatten([('', sp_tpl1)])
flatten([('', ppd)])


def covered(ranges, by):
    words = set()
    for a, b in by:
        words.update(range(a, b + 1))
    return all(w in words for a, b in ranges for w in range(a, b + 1))


# The KGSL extras that section 15 already reads (so the dump does not read them twice), and those it does not.
assert covered(xpu, ranges_a4x0)
for v in vbif_lists[:2]:
    assert covered(v, ranges_a4x0), 'a KGSL VBIF list reaches past section 15'
assert covered(vbif_lists[2], ranges_a405)
assert not covered(sp_tpl1, ranges_a4x0) and not covered(ppd, ranges_a4x0)

# --- Debug bus blocks ---
debug_text = between(kgsl_md, '## Debug bus', '## Crash-dump register lists')
blocks = []
for ident, name in table_rows(debug_text):
    m = re.match(r'^([A-Z0-9]+?)(?:_(\d))?$', name)
    assert m, name
    blocks.append((int(ident, 16), name, m.group(1), int(m.group(2)) if m.group(2) else -1))
assert len(blocks) == 35 and blocks[0] == (1, 'CP', 'CP', -1)
assert len({b[0] for b in blocks}) == len(blocks)


def emit_ranges(name, ranges, comment):
    out = [f'// {comment} ({len(ranges)} ranges, {sum(b - a + 1 for a, b in ranges)} registers)']
    out.append(f'inline constexpr DumpRange {name}[] = {{')
    line = ' '
    for a, b in ranges:
        item = f' {{0x{a:04x}, 0x{b:04x}}},'
        if len(line) + len(item) > 150:
            out.append(line)
            line = ' '
        line += item
    out.append(line)
    out.append('};')
    return out


lines = [LICENSE, '', '// Generated by generate_crashdump.py from docs/Hardware/Qualcomm/AdrenoA4xx.md (section 15) and AdrenoA4xx.VendorKernel.md',
         '// (crash-dump lists, debug bus). Do not edit by hand.', '#pragma once', '#include <stdint.h>', '',
         'namespace hardware::adreno_a4xx::dump {', '',
         '// Dword offsets, both ends included.', 'struct DumpRange {', '  uint16_t first, last;', '};', '']
lines += emit_ranges('kRangesA4x0', ranges_a4x0, 'A420 and A430 (and A418, which KGSL treats as an A430): ' + ', '.join(g for g, _ in groups_a4x0))
lines.append('')
lines += emit_ranges('kRangesA405', ranges_a405, 'A405: ' + ', '.join(g for g, _ in groups_a405))
lines.append('')
lines += emit_ranges('kRangesSpTpl1', sp_tpl1, 'SP, TPL1 and their context copies: with the others on A430, after the CP/HLSQ block reset elsewhere')
lines.append('')
lines += emit_ranges('kRangesPpd', ppd, 'Peak-power detection, A430 patch 1')
lines += ['', '// Debug-bus blocks: the RBBM_CFG_DEBBUS_SEL block ID, the name, the instance (-1: a single block) and whether it is a CCU block.',
          'struct DebugBusBlock {', '  uint8_t id;', '  int8_t instance;', '  bool ccu;', '  bool vbif;', '  const char* name;', '};',
          'inline constexpr DebugBusBlock kDebugBusBlocks[] = {']
for ident, name, base, inst in blocks:
    lines.append(f'    {{0x{ident:02x}, {inst}, {"true" if base == "CCU" else "false"}, {"true" if base == "VBIF" else "false"}, "{name}"}},')
lines += ['};', f'inline constexpr uint32_t kDebugBusBlockCount = {len(blocks)};', '', '}  // namespace hardware::adreno_a4xx::dump', '']
open(os.path.join(root, 'AdrenoA4xxCrashDumpTables.hpp'), 'w').write('\n'.join(lines))
print(f'AdrenoA4xxCrashDumpTables.hpp: {len(ranges_a4x0)} + {len(ranges_a405)} + {len(sp_tpl1)} + {len(ppd)} ranges, {len(blocks)} debug-bus blocks')
