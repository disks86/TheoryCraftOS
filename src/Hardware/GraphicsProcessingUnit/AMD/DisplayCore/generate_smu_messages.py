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
# Writes AmdDisplaySmuMessages.hpp and AmdDisplaySmuMessages.cpp from the display clock message tables of the SMU: DisplayCore.Tables.md
# section 4 (one subsection per message set) and DisplayCore.Dcn60.md section 5.1 (the DCN 6.0 DALSMC set). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_smu_messages.py
#
# Every message name loses its VBIOSSMC_MSG_ / DALSMC_MSG_ prefix and becomes one value of the C++ enum AmdSmuMsg (the union over all
# sets); names that differ between sets for the same request are joined through ALIASES. Each set becomes an array indexed by AmdSmuMsg
# holding the message id, 0 where the set has no such message. The status and result rows are checked against the codes the mailbox
# code uses (1 OK, 0xFF failed, 0xFE unknown, 0xFD prerequisite, 0xFC busy, BUSY 0).
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'AMD')

# Tables section 4 headings (prefix match) and the C++ set name.
SETS = [
    ('DCN 1.0/1.01 (Raven)', 'Dcn10'),
    ('DCN 2.1 (Renoir)', 'Dcn21'),
    ('DCN 3.0.1 (Van Gogh)', 'Dcn301'),
    ('DCN 3.1 (Yellow Carp)', 'Dcn31'),
    ('DCN 3.1.4', 'Dcn314'),
    ('DCN 3.1.5', 'Dcn315'),
    ('DCN 3.1.6', 'Dcn316'),
    ('DCN 3.5/3.5.1/3.6', 'Dcn35'),
    ('DCN 4.2', 'Dcn42'),
    ('DCN 3.0 dGPU', 'Dcn30Dgpu'),
    ('DCN 3.2 dGPU', 'Dcn32Dgpu'),
    ('DCN 4.0.1 dGPU', 'Dcn401Dgpu'),
]
DCN60 = 'Dcn60'

# Different spellings of one request in different sets (name -> canonical name). Only spellings whose documented meaning is the same:
# the version query, the deep-sleep DCFCLK (DCEFCLK is its DCN 3.0 name), the display count, the transfer-buffer address, and the DTB
# clock switch (DCN 3.1.6 calls it SetDtbclkFreq; it takes the same on/off argument).
ALIASES = {
    'GetPmfwVersion': 'GetSmuVersion',
    'SetMinDeepSleepDcefclk': 'SetMinDeepSleepDcfclk',
    'NumOfDisplays': 'SetDisplayCount',
    'SetVbiosDramAddrHigh': 'SetDramAddrHigh',
    'SetVbiosDramAddrLow': 'SetDramAddrLow',
    'SetDalDramAddrHigh': 'SetDramAddrHigh',
    'SetDalDramAddrLow': 'SetDramAddrLow',
    'SetDtbclkFreq': 'SetDtbClk',
}
RESULTS = {'Status_BUSY': 0x00, 'Result_OK': 0x01, 'Result_Failed': 0xFF, 'Result_UnknownCmd': 0xFE, 'Result_CmdRejectedPrereq': 0xFD,
           'Result_CmdRejectedBusy': 0xFC}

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


def rows_after(lines, start):
    rows = []
    for line in lines[start + 1:]:
        if line.startswith('#'):
            break
        if line.startswith('| ') and not line.startswith('|---'):
            rows.append([c.strip() for c in line.strip().strip('|').split('|')])
    return rows


def canonical(name):
    name = re.sub(r'^(VBIOSSMC|DALSMC)_MSG_', '', name)
    return ALIASES.get(name, name)


def read_sets():
    lines = open(os.path.join(DOCS, 'DisplayCore.Tables.md'), encoding='utf-8').read().splitlines()
    sets = {}
    for heading, cpp in SETS:
        start = next(i for i, line in enumerate(lines) if line.startswith('### ' + heading))
        messages = {}
        for cells in rows_after(lines, start):
            if cells[0] == 'Name':
                continue
            name, value = cells[0], int(cells[1], 0)
            short = re.sub(r'^(VBIOSSMC|DALSMC)_', '', name)
            if short in RESULTS:
                if RESULTS[short] != value:
                    sys.exit('%s: %s is 0x%X, the mailbox code expects 0x%X' % (cpp, name, value, RESULTS[short]))
                continue
            if not re.match(r'^(VBIOSSMC|DALSMC)_MSG_\w+$', name):
                sys.exit('%s: unexpected row %s' % (cpp, name))
            key = canonical(name)
            if key in messages:
                sys.exit('%s: %s twice' % (cpp, key))
            messages[key] = value
        sets[cpp] = messages
    lines = open(os.path.join(DOCS, 'DisplayCore.Dcn60.md'), encoding='utf-8').read().splitlines()
    start = next(i for i, line in enumerate(lines) if line.startswith('### 5.1 DALSMC mailbox'))
    table = next(i for i in range(start, len(lines)) if lines[i].startswith('| ID | Message'))
    messages = {}
    for cells in rows_after(lines, table - 1):
        if cells[0] == 'ID':
            continue
        name = re.sub(r'\s*\(.*\)$', '', cells[1])   # "AllowZstatesEntry (spare 0)"
        messages[canonical(name)] = int(cells[0], 0)
    sets[DCN60] = messages
    return sets


def main():
    sets = read_sets()
    names = sorted({name for messages in sets.values() for name in messages})
    order = [cpp for _, cpp in SETS] + [DCN60]
    h = [LICENSE, '',
         '// Generated by generate_smu_messages.py from docs/Hardware/AMD/DisplayCore.Tables.md section 4 and DisplayCore.Dcn60.md section 5.1.',
         '// Do not edit.',
         '#pragma once', '#include <stdint.h>', '',
         'namespace hardware::amd_display {', '',
         '// Every display message of the SMU mailboxes, over all message sets (spellings of one request joined).',
         'enum class AmdSmuMsg : uint8_t {']
    h += ['  %s,' % name for name in names]
    h += ['  Count,', '};', '',
          '// The message sets of the documents: one per APU display mailbox version, one per dGPU DALSMC header, and DCN 6.0.',
          'enum class AmdSmuMessageSet : uint8_t {']
    h += ['  %s,' % cpp for cpp in order]
    h += ['  Count,', '};', '',
          '// The id of `message` in `set`; 0 when the set has no such message.',
          '[[nodiscard]] uint32_t amd_display_smu_message_id(AmdSmuMessageSet set, AmdSmuMsg message);',
          '// The name of a message (the documents\' spelling without the prefix).',
          '[[nodiscard]] const char* amd_display_smu_message_name(AmdSmuMsg message);', '',
          '}  // namespace hardware::amd_display', '']
    c = [LICENSE, '',
         '// Generated by generate_smu_messages.py. Do not edit.',
         '#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplaySmuMessages.hpp"', '',
         'namespace hardware::amd_display {', '',
         'namespace {', '',
         'constexpr uint32_t kMessages = uint32_t(AmdSmuMsg::Count);',
         'constexpr uint8_t kIds[uint32_t(AmdSmuMessageSet::Count)][kMessages] = {']
    for cpp in order:
        values = ['0x%02X' % sets[cpp].get(name, 0) for name in names]
        c.append('    // %s' % cpp)
        for i in range(0, len(values), 16):
            c.append('    ' + ('{' if i == 0 else ' ') + ', '.join(values[i:i + 16]) + (',' if i + 16 < len(values) else '},'))
    c += ['};', '',
          'constexpr const char* kNames[kMessages] = {']
    for i in range(0, len(names), 4):
        c.append('    ' + ' '.join('"%s",' % n for n in names[i:i + 4]))
    c += ['};', '', '}  // namespace', '',
          'uint32_t amd_display_smu_message_id(AmdSmuMessageSet set, AmdSmuMsg message) {',
          '  if (uint32_t(set) >= uint32_t(AmdSmuMessageSet::Count) || uint32_t(message) >= kMessages) [[unlikely]] return 0;',
          '  return kIds[uint32_t(set)][uint32_t(message)];',
          '}', '',
          'const char* amd_display_smu_message_name(AmdSmuMsg message) {',
          '  if (uint32_t(message) >= kMessages) [[unlikely]] return "";',
          '  return kNames[uint32_t(message)];',
          '}', '',
          '}  // namespace hardware::amd_display', '']
    for messages in sets.values():
        assert all(0 < v < 0x100 for v in messages.values())
    open(os.path.join(HERE, 'AmdDisplaySmuMessages.hpp'), 'w', encoding='utf-8').write('\n'.join(h))
    open(os.path.join(HERE, 'AmdDisplaySmuMessages.cpp'), 'w', encoding='utf-8').write('\n'.join(c))
    print('%d messages, %d sets: %s' % (len(names), len(order), ', '.join('%s %d' % (s, len(sets[s])) for s in order)))


if __name__ == '__main__':
    main()
