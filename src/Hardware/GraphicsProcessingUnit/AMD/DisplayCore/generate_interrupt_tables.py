#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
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
# Writes AmdDisplayInterruptTables.cpp from the interrupt source tables of docs/Hardware/AMD/DisplayCore.Tables.md section 3 (3.1 DCN, 3.2
# DCE 8 to 12). Run from anywhere:   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_interrupt_tables.py
#
# Every row of the two tables becomes one entry {src_id, ctx_id (0xFF where the table gives none: any context), kind, instance, name}.
# The kind and the instance (0-based block number) come from the source name through KINDS below; a name no pattern matches is kind
# Other. The rows are sorted by (src_id, ctx_id) so that the decoder can search them; a (src_id, ctx_id) pair listed twice, or a source
# id that has both context rows and a row without context, is an error (the decoder could not tell them apart).
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
TABLES = os.path.join(REPO, 'docs', 'Hardware', 'AMD', 'DisplayCore.Tables.md')
OUT = os.path.join(HERE, 'AmdDisplayInterruptTables.cpp')

# (regular expression on the source name, C++ kind, number of the first instance in the name). The instance is the number the
# expression captures (or the letter A..F) minus that base.
KINDS = [
    (r'OTG(\d)_IHC_V_UPDATE_NO_LOCK_INTERRUPT', 'VUpdateNoLock', 0),
    (r'DC_D(\d)_OTG_V_UPDATE', 'VUpdate', 1),
    (r'D(\d)_V_UPDATE_INT', 'VUpdate', 1),
    (r'DC_D(\d)_OTG_VSTARTUP', 'VStartup', 1),
    (r'OTG(\d)_VERTICAL_INTERRUPT0_CONTROL', 'VerticalInterrupt0', 1),
    (r'D(\d)_VERTICAL_INTERRUPT0', 'VerticalInterrupt0', 1),
    (r'DC_D(\d)_VBLANK', 'VBlank', 1),
    (r'HUBP(\d)_FLIP_INTERRUPT', 'Flip', 0),
    (r'D(\d)_GRPH_PFLIP', 'Flip', 1),
    (r'HUBP(\d)_FLIP_AWAY_INTERRUPT', 'FlipAway', 0),
    (r'OPTC(\d)_DATA_UNDERFLOW_INT', 'Underflow', 0),
    (r'DC_HPD(\d)_INT', 'Hpd', 1),
    (r'HOTPLUG_DETECT_([A-F])', 'Hpd', 'A'),
    (r'DC_HPD(\d)_RX_INT', 'HpdRx', 1),
    (r'HPD_RX_([A-F])', 'HpdRx', 'A'),
    (r'DC_AUX(\d)_SW_DONE', 'AuxSwDone', 1),
    (r'DC_AUX(\d)_LS_DONE', 'AuxLsDone', 1),
    (r'DC_I2C_SW_DONE', 'I2cSwDone', None),
    (r'DMCUB_OUTBOX_HIGH_PRIORITY_READY_INT', 'DmcubOutbox0', None),
    (r'DMCUB_OUTBOX_LOW_PRIORITY_READY_INT', 'DmcubOutbox1', None),
    (r'DMCU_(INTERNAL|SCP)_INT', 'Dmcu', None),
    (r'DMCU_ABM(\d)_\w+', 'Abm', 0),
    (r'AZ_ENDPOINT(\d)_AUDIO_FMT_CHANGED_INT', 'AudioFormatChanged', 0),
    (r'AZ_ENDPOINT(\d)_AUDIO_ENABLED_INT', 'AudioEnabled', 0),
    (r'AZ_ENDPOINT(\d)_AUDIO_DISABLED_INT', 'AudioDisabled', 0),
]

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


def read_section(lines, heading):
    """The rows (name, src, ctx or None) of the table under the '### <heading>...' line."""
    start = next(i for i, line in enumerate(lines) if line.startswith('### ' + heading))
    rows = []
    for line in lines[start + 1:]:
        if line.startswith('#'):
            break
        if not line.startswith('| ') or line.startswith('| Source') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) != 3:
            sys.exit('bad row: ' + line)
        name, src, ctx = cells
        rows.append((name, int(src, 0), int(ctx, 0) if ctx else None))
    return rows


def classify(name):
    for pattern, kind, base in KINDS:
        m = re.fullmatch(pattern, name)
        if not m:
            continue
        if base is None:
            return kind, 0
        captured = m.group(1)
        if base == 'A':
            return kind, ord(captured) - ord('A')
        return kind, int(captured) - base
    return 'Other', 0


def emit(name, rows):
    seen, wildcard, with_ctx = set(), set(), set()
    for _, src, ctx in rows:
        key = (src, ctx)
        if key in seen:
            sys.exit('%s: (src 0x%X, ctx %s) listed twice' % (name, src, ctx))
        seen.add(key)
        (wildcard if ctx is None else with_ctx).add(src)
    both = wildcard & with_ctx
    if both:
        sys.exit('%s: source ids with and without context rows: %s' % (name, sorted(both)))
    out = ['const AmdDisplayIrqSource %s[] = {' % name]
    for row_name, src, ctx in sorted(rows, key=lambda r: (r[1], 0xFF if r[2] is None else r[2])):
        kind, instance = classify(row_name)
        out.append('    {0x%02X, 0x%02X, AmdDisplayIrqKind::%s, %d, "%s"},' % (src, 0xFF if ctx is None else ctx, kind, instance, row_name))
    out.append('};')
    return out, len(rows)


def main():
    with open(TABLES, encoding='utf-8') as f:
        lines = f.read().splitlines()
    dcn = read_section(lines, '3.1 DCN')
    dce = read_section(lines, '3.2 DCE 8 to 12')
    body = [LICENSE, '',
            '// Generated by generate_interrupt_tables.py from docs/Hardware/AMD/DisplayCore.Tables.md section 3. Do not edit.',
            '#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"', '',
            'namespace hardware::amd_display {', '']
    dcn_out, dcn_count = emit('kAmdDisplayDcnIrqSources', dcn)
    dce_out, dce_count = emit('kAmdDisplayDceIrqSources', dce)
    body += dcn_out + [''] + dce_out + ['',
                                         'ArrayView<const AmdDisplayIrqSource> amd_display_dcn_irq_sources() { return {kAmdDisplayDcnIrqSources, %d}; }' % dcn_count,
                                         'ArrayView<const AmdDisplayIrqSource> amd_display_dce_irq_sources() { return {kAmdDisplayDceIrqSources, %d}; }' % dce_count,
                                         '', '}  // namespace hardware::amd_display', '']
    with open(OUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(body))
    kinds = {}
    for name, _, _ in dcn + dce:
        kind = classify(name)[0]
        kinds[kind] = kinds.get(kind, 0) + 1
    print('DCN sources: %d, DCE sources: %d' % (dcn_count, dce_count))
    print('kinds: ' + ', '.join('%s %d' % kv for kv in sorted(kinds.items())))


if __name__ == '__main__':
    main()
