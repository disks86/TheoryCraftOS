#!/usr/bin/env python3
# Writes IntelDisplaySklPowerWellTables.hpp from the PowerWells companion of docs/Hardware/Intel/DisplaySkylakeAndLater.md
# (DisplaySkylakeAndLater.PowerWells.md, section 15.1 of the main document). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_power_wells.py
#
# Every `## <list>` section becomes a constexpr array of WellDesc in enable order; the power domain names found in all tables become the
# enum Domain (in the order they are first met), and each well's "Power domains served" a DomainSet. The always-on well serves "every
# domain not served by another well": it has no hardware to switch, so its set is left empty and IntelDisplaySklPowerWells treats a domain
# that no well of the list serves as always available.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'Intel', 'DisplaySkylakeAndLater.PowerWells.md')
OUTPUT = os.path.join(root, 'IntelDisplaySklPowerWellTables.hpp')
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

KINDS = {
    'i9xx_always_on': 'AlwaysOn', 'hsw': 'Hsw', 'icl_ddi': 'IclDdi', 'icl_aux': 'IclAux', 'gen9_dc_off': 'DcOff',
    'bxt_dpio_cmn': 'BxtDpioCommon', 'tgl_tc_cold_off': 'TcColdOff', 'xelpdp_aux': 'XelpdpAux', 'xe2lpd_pica': 'Pica',
}
FIXED = {
    '': 'None', 'SKL_DISP_PW_1': 'Pw1', 'SKL_DISP_PW_MISC_IO': 'MiscIo', 'SKL_DISP_DC_OFF': 'DcOff', 'SKL_DISP_PW_2': 'Pw2',
    'ICL_DISP_PW_3': 'Pw3', 'BXT_DISP_PW_DPIO_CMN_A': 'DpioCommonA', 'VLV_DISP_PW_DPIO_CMN_BC': 'DpioCommonBc',
    'GLK_DISP_PW_DPIO_CMN_C': 'DpioCommonC', 'TGL_DISP_PW_TC_COLD_OFF': 'TcColdOff', 'DISP_PW_ID_NONE': 'None',
    'AUX_CH_A': 'None', 'AUX_CH_B': 'None', 'AUX_CH_USBC1': 'None', 'AUX_CH_USBC2': 'None', 'AUX_CH_USBC3': 'None', 'AUX_CH_USBC4': 'None',
}
# AUX channel numbers (Tiger Lake numbering, the index of DP_AUX_CH_CTL): A 0, B 1, C 2, USBC1 3 ... USBC6 8.
AUX_CH = {'AUX_CH_A': 0, 'AUX_CH_B': 1, 'AUX_CH_C': 2, 'AUX_CH_USBC1': 3, 'AUX_CH_USBC2': 4, 'AUX_CH_USBC3': 5, 'AUX_CH_USBC4': 6}
PIPES = {'A': 0, 'B': 1, 'C': 2, 'D': 3}


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


def flags_of(text):
    flags, irq, timeout = [], 0, 0
    for item in [t.strip() for t in text.split(',') if t.strip()]:
        if item.startswith('irq_pipes='):
            for letter in item.split('=', 1)[1]:
                irq |= 1 << PIPES[letter]
        elif item.startswith('enable_timeout='):
            m = re.fullmatch(r'enable_timeout=(\d+)ms', item)
            if not m:
                raise SystemExit('bad timeout: ' + item)
            timeout = int(m.group(1))
        elif item in ('always_on', 'has_fuses', 'has_vga', 'has_bol', 'is_tc_tbt', 'fixed_enable_delay'):
            flags.append(item)
        else:
            raise SystemExit('unknown flag: ' + item)
    return flags, irq, timeout


def main():
    lists = []          # (name, [rows])
    domains = []        # first-seen order
    current = None
    with open(SOURCE, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            m = re.match(r'^## (\w+)$', line)
            if m:
                current = (m.group(1), [])
                lists.append(current)
                continue
            if current is None or not line.startswith('| ') or line.startswith('| Well') or line.startswith('|---'):
                continue
            cells = [c.strip() for c in line.strip('|').split('|')]
            if len(cells) != 6:
                raise SystemExit('bad row: ' + line)
            name, index, kind, flags, fixed, served = cells
            if served.startswith('('):
                served_list = []
            else:
                served_list = [s.strip() for s in served.split(',') if s.strip()]
            for d in served_list:
                if d not in domains:
                    domains.append(d)
            current[1].append((name, index, kind, flags, fixed, served_list))
    if len(domains) > 128:
        raise SystemExit('more than 128 domains')

    out = [LICENSE, '',
           '// The power wells of the Intel display engine, per platform list (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.1).',
           '// Generated from docs/Hardware/Intel/DisplaySkylakeAndLater.PowerWells.md by generate_power_wells.py beside this file: change the',
           '// document and generate again; do not edit this file. Wells are listed in enable order; disable in reverse.',
           '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::intel_display_skl::power {', '',
           '// Every power domain the companion names (%d).' % len(domains),
           'enum class Domain : uint8_t {']
    for d in domains:
        out.append('  %s,' % pascal(d))
    out.append('};')
    out.append('inline constexpr uint32_t kDomainCount = %d;' % len(domains))
    out.append('inline constexpr const char* kDomainNames[kDomainCount] = {')
    for i in range(0, len(domains), 6):
        out.append('    ' + ' '.join('"%s",' % d for d in domains[i:i + 6]))
    out.append('};')
    out += ['',
            '// A set of domains (two 64-bit words: the companion names more than 64).',
            'struct DomainSet {',
            '  uint64_t bits[2] = {0, 0};',
            '  constexpr bool has(Domain d) const { return (bits[uint32_t(d) >> 6] >> (uint32_t(d) & 63u)) & 1u; }',
            '  constexpr bool empty() const { return (bits[0] | bits[1]) == 0; }',
            '};',
            '',
            'enum class WellKind : uint8_t { %s };' % ', '.join(sorted(set(KINDS.values()), key=list(KINDS.values()).index)),
            'enum class WellId : uint8_t { %s };' % ', '.join(sorted(set(FIXED.values()), key=list(FIXED.values()).index)),
            '',
            'inline constexpr uint8_t kFlagAlwaysOn = 1u << 0, kFlagHasFuses = 1u << 1, kFlagHasVga = 1u << 2, kFlagHasBol = 1u << 3,',
            '                         kFlagTcTbt = 1u << 4, kFlagFixedEnableDelay = 1u << 5;',
            'inline constexpr uint8_t kNoIndex = 0xFF;',
            '',
            'struct WellDesc {',
            '  const char* name;',
            '  WellKind kind;',
            '  WellId id;',
            '  uint8_t index;              // request bit 2i+1, state bit 2i in the group of the kind; kNoIndex for none',
            '  uint8_t flags;              // kFlag*',
            '  uint8_t irq_pipes;          // bit per pipe',
            '  uint8_t instance;           // BxtDpioCommon: 0 = A, 1 = BC (Broxton) / B (Gemini Lake), 2 = C; XelpdpAux: the AUX channel',
            '  uint16_t enable_timeout_ms; // 0: the default 1 ms poll',
            '  DomainSet domains;',
            '};',
            '',
            'enum class WellList : uint8_t { %s };' % ', '.join(pascal(n) for n, _ in lists),
            '']
    flag_names = {'always_on': 'kFlagAlwaysOn', 'has_fuses': 'kFlagHasFuses', 'has_vga': 'kFlagHasVga', 'has_bol': 'kFlagHasBol',
                  'is_tc_tbt': 'kFlagTcTbt', 'fixed_enable_delay': 'kFlagFixedEnableDelay'}
    for list_name, rows in lists:
        out.append('inline constexpr WellDesc k%sWells[] = {' % pascal(list_name))
        for name, index, kind, flags, fixed, served in rows:
            if kind not in KINDS:
                raise SystemExit('unknown kind ' + kind)
            if fixed not in FIXED:
                raise SystemExit('unknown id ' + fixed)
            fl, irq, timeout = flags_of(flags)
            instance = 0
            if kind == 'bxt_dpio_cmn':
                instance = {'dpio-common-a': 0, 'dpio-common-bc': 1, 'dpio-common-b': 1, 'dpio-common-c': 2}[name]
            elif kind == 'xelpdp_aux':
                instance = AUX_CH[fixed]
            bits = [0, 0]
            for d in served:
                i = domains.index(d)
                bits[i >> 6] |= 1 << (i & 63)
            out.append('    {"%s", WellKind::%s, WellId::%s, %s, %s, 0x%X, %d, %d, {{0x%XULL, 0x%XULL}}},' % (
                name, KINDS[kind], FIXED[fixed], index if index else 'kNoIndex',
                ' | '.join(flag_names[x] for x in fl) if fl else '0', irq, instance, timeout, bits[0], bits[1]))
        out.append('};')
    out += ['',
            'constexpr ArrayView<const WellDesc> wells_of(WellList list) {',
            '  switch (list) {']
    for list_name, _ in lists:
        out.append('    case WellList::%s: return ArrayView<const WellDesc>(k%sWells);' % (pascal(list_name), pascal(list_name)))
    out += ['  }', '  return ArrayView<const WellDesc>();', '}', '', '}  // namespace hardware::intel_display_skl::power', '']
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))


main()
