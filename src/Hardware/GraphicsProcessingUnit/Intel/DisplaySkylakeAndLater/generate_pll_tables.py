#!/usr/bin/env python3
# Writes IntelDisplaySklPllTables.hpp from the PLL companions of docs/Hardware/Intel/DisplaySkylakeAndLater.md: the PllTables companion
# (C10, C20 and LT PHY PLL states, the DG2 Synopsys MPLLB states of the Linux driver, and their rate tables) and the Dg2SnpsPhy
# companion (the DG2 MPLLB states of the Alchemist PRM: the SSC column of every 8b/10b rate and the 38.4 MHz reference tables of TC1).
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_pll_tables.py
#
# The Synopsys states are packed into register values with the field positions of the SNPS_PHY_* rows of the PhyRegisters companion,
# so a field the tables name but the register companion does not is an error here, not a silent 0.
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
DOCS = os.path.join(repo, 'docs', 'Hardware', 'Intel')
PLL_TABLES = os.path.join(DOCS, 'DisplaySkylakeAndLater.PllTables.md')
DG2_PRM = os.path.join(DOCS, 'DisplaySkylakeAndLater.Dg2SnpsPhy.md')
PHY_REGS = os.path.join(DOCS, 'DisplaySkylakeAndLater.PhyRegisters.md')
OUTPUT = os.path.join(root, 'IntelDisplaySklPllTables.hpp')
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

SNPS_REGISTERS = ['REF_CONTROL', 'MPLLB_CP', 'MPLLB_DIV', 'MPLLB_DIV2', 'MPLLB_FRACN1', 'MPLLB_FRACN2', 'MPLLB_SSCEN', 'MPLLB_SSCSTEP']
# PRM field name -> (register, SNPS field name without the register prefix).
PRM_FIELDS = {
    'ref_range': ('REF_CONTROL', 'REF_RANGE'), 'ref_ana_mpllb_div': ('MPLLB_DIV2', 'REF_CLK_DIV'),
    'mpllb_ssc_en': ('MPLLB_SSCEN', 'SSC_EN'), 'mpllb_div5_clk_en': ('MPLLB_DIV', 'DIV5_CLK_EN'),
    'mpllb_multiplier': ('MPLLB_DIV2', 'MULTIPLIER'), 'mpllb_fracn_en': ('MPLLB_FRACN1', 'FRACN_EN'),
    'mpllb_fracn_quot': ('MPLLB_FRACN2', 'FRACN_QUOT'), 'mpllb_fracn_rem': ('MPLLB_FRACN2', 'FRACN_REM'),
    'mpllb_fracn_den': ('MPLLB_FRACN1', 'FRACN_DEN'), 'mpllb_ssc_up_spread': ('MPLLB_SSCEN', 'SSC_UP_SPREAD'),
    'mpllb_ssc_peak': ('MPLLB_SSCEN', 'SSC_PEAK'), 'mpllb_ssc_stepsize': ('MPLLB_SSCSTEP', 'SSC_STEPSIZE'),
    'mpllb_div_clk_en': ('MPLLB_DIV', 'DIV_CLK_EN'), 'mpllb_div_multiplier': ('MPLLB_DIV', 'DIV_MULTIPLIER'),
    'mpllb_hdmi_div': ('MPLLB_DIV2', 'HDMI_DIV'), 'mpllb_tx_clk_div': ('MPLLB_DIV', 'TX_CLK_DIV'),
    'mpllb_pmix_en': ('MPLLB_DIV', 'PMIX_EN'), 'mpllb_word_div2_en': ('MPLLB_DIV', 'WORD_DIV2_EN'),
    'mpllb_ana_v2i': ('MPLLB_DIV', 'V2I'), 'mpllb_ana_freq_vco': ('MPLLB_DIV', 'FREQ_VCO'),
    'mpllb_ana_cp_int': ('MPLLB_CP', 'CP_INT'), 'mpllb_ana_cp_prop': ('MPLLB_CP', 'CP_PROP'),
    'mpllb_ana_cp_int_gs': ('MPLLB_CP', 'CP_INT_GS'), 'mpllb_ana_cp_prop_gs': ('MPLLB_CP', 'CP_PROP_GS'),
    'mpllb_hdmi_pixel_clk_div': ('MPLLB_DIV2', 'HDMI_PIXEL_CLK_DIV'),
}
PRM_RATES = {'RBR': 162000, 'HBR': 270000, 'HBR2': 540000, 'HBR3': 810000, 'UHBR10': 1000000, 'UHBR13.5': 1350000,
             'R216': 216000, 'R243': 243000, 'R324': 324000, 'R432': 432000}


def fail(message):
    sys.exit('generate_pll_tables.py: ' + message)


def rows(lines):
    for line in lines:
        if line.startswith('|') and not line.startswith('|---'):
            yield [c.strip() for c in line.strip().strip('|').split('|')]


def sections(path):
    out, name = {}, None
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line.startswith('#'):
                name = line.lstrip('#').strip()
                out[name] = []
            elif name is not None:
                out[name].append(line.rstrip('\n'))
    return out


def snps_fields():
    fields = {}
    with open(PHY_REGS, encoding='utf-8') as f:
        for cells in rows(f):
            if len(cells) < 3:
                continue
            m = re.fullmatch(r'`SNPS_PHY_(\w+)\(phy\)`', cells[0])
            if not m or m.group(1) not in SNPS_REGISTERS:
                continue
            register = m.group(1)
            for fm in re.finditer(r'`SNPS_PHY_(\w+)` \[(\d+)(?::(\d+))?\]', cells[2]):
                name, high = fm.group(1), int(fm.group(2))
                low = int(fm.group(3)) if fm.group(3) else high
                short = name[len(register) + 1:] if name.startswith(register + '_') else name
                if name.startswith('MPLLB_'):
                    short = name[len('MPLLB_'):]
                fields[(register, short)] = (low, high - low + 1)
    return fields


def pack(fields, values):
    regs = {r: 0 for r in SNPS_REGISTERS}
    for (register, field), value in values.items():
        if (register, field) not in fields:
            fail('no field %s.%s in the PhyRegisters companion' % (register, field))
        low, width = fields[(register, field)]
        if value >= 1 << width:
            fail('%s.%s = %d does not fit %d bits' % (register, field, value, width))
        regs[register] |= value << low
    return regs


def table_entries(text):
    return [(int(m.group(1)), m.group(2)) for m in re.finditer(r'(\d+) → `(\w+)`', text)]


def main():
    doc = sections(PLL_TABLES)
    fields = snps_fields()
    out = [LICENSE, '']
    out.append('// The PHY PLL states of the Intel display engine (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.4.5, 12.4.6, 12.6.5, 12.6.6).')
    out.append('// Generated from DisplaySkylakeAndLater.PllTables.md and DisplaySkylakeAndLater.Dg2SnpsPhy.md by generate_pll_tables.py beside')
    out.append('// this file: change the documents and generate again; do not edit this file.')
    out.append('#pragma once')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('namespace hardware::intel_display_skl::pll_tables {')
    out.append('')
    out.append('// C10: pll[0..19] at PHY 0xC00-0xC13, cmn at 0xC20, tx at 0xC30.')
    out.append('struct C10State {')
    out.append('  uint8_t tx, cmn;')
    out.append('  uint8_t pll[20];')
    out.append('};')
    out.append('// C20: the TX (3) and common (4) context words, and MPLLA (10 words) or MPLLB (11 words).')
    out.append('struct C20State {')
    out.append('  uint16_t tx[3], cmn[4];')
    out.append('  bool mpllb;')
    out.append('  uint16_t pll[11];')
    out.append('};')
    out.append('// DG2 Synopsys MPLLB: the register values of SNPS_PHY_REF_CONTROL and the seven MPLLB registers.')
    out.append('struct SnpsState {')
    out.append('  uint32_t clock;   // kHz')
    out.append('  uint32_t ref_control, cp, div, div2, fracn1, fracn2, sscen, sscstep;')
    out.append('};')
    out.append('// LT (version 35): the three configuration bytes and thirteen address/data groups.')
    out.append('struct LtGroup {')
    out.append('  uint16_t address;')
    out.append('  uint8_t data[4];')
    out.append('};')
    out.append('struct LtState {')
    out.append('  uint8_t config[3];')
    out.append('  LtGroup group[13];')
    out.append('};')
    out.append('// One rate of a rate table: the state at index `state` of its state array.')
    out.append('struct RateEntry {')
    out.append('  uint32_t clock;   // kHz')
    out.append('  uint16_t state;')
    out.append('};')
    out.append('')

    # --- C10
    c10_names, c10_lines = [], []
    for cells in rows(doc['C10 states']):
        if cells[0] == 'State':
            continue
        name = cells[0].strip('`')
        pll = cells[3].split()
        if len(pll) != 20:
            fail('C10 state %s has %d PLL bytes' % (name, len(pll)))
        c10_names.append(name)
        c10_lines.append('    {0x%s, 0x%s, {%s}},   // %s' % (cells[1], cells[2], ', '.join('0x' + b for b in pll), name))
    out.append('inline constexpr C10State kC10States[] = {')
    out.extend(c10_lines)
    out.append('};')
    tables = []
    for cells in rows(doc['C10 rate tables']):
        if cells[0] != 'Table':
            tables.append((cells[0].strip('`'), table_entries(cells[1]), c10_names))
    # --- C20
    c20_names, c20_lines = [], []
    for cells in rows(doc['C20 states']):
        if cells[0] == 'State':
            continue
        name = cells[0].strip('`')
        tx, cmn, kind, words = cells[1].split(), cells[2].split(), cells[3], cells[4].split()
        want = 11 if kind == 'MPLLB' else 10
        if len(tx) != 3 or len(cmn) != 4 or len(words) != want or kind not in ('MPLLA', 'MPLLB'):
            fail('C20 state %s is malformed' % name)
        words = words + ['0000'] * (11 - len(words))
        c20_names.append(name)
        c20_lines.append('    {{%s}, {%s}, %s, {%s}},   // %s' % (', '.join('0x' + w for w in tx), ', '.join('0x' + w for w in cmn),
                                                             'true' if kind == 'MPLLB' else 'false', ', '.join('0x' + w for w in words), name))
    out.append('inline constexpr C20State kC20States[] = {')
    out.extend(c20_lines)
    out.append('};')
    for cells in rows(doc['C20 rate tables']):
        if cells[0] != 'Table':
            tables.append((cells[0].strip('`'), table_entries(cells[1]), c20_names))
    # --- DG2 (Linux)
    snps_names, snps_lines = [], []
    columns = ['ref_control', 'mpllb_cp', 'mpllb_div', 'mpllb_div2', 'mpllb_fracn1', 'mpllb_fracn2', 'mpllb_sscen', 'mpllb_sscstep']
    for cells in rows(doc['States']):
        if cells[0] == 'State':
            continue
        name, clock = cells[0].strip('`'), int(cells[1])
        values = {}
        for column, text in zip(columns, cells[2:]):
            register = column.upper()
            for item in text.split():
                field, value = item.split('=')
                values[(register, field)] = int(value)
        regs = pack(fields, values)
        snps_names.append(name)
        snps_lines.append('    {%d, %s},   // %s' % (clock, ', '.join('0x%08X' % regs[r] for r in SNPS_REGISTERS), name))
    out.append('// The Linux states (PllTables companion), each with its clock.')
    out.append('inline constexpr SnpsState kSnpsStates[] = {')
    out.extend(snps_lines)
    out.append('};')
    snps_tables = []
    for cells in rows(doc['Rate tables']):
        if cells[0] != 'Table':
            names = re.findall(r'`(\w+)`', cells[1])
            for n in names:
                if n not in snps_names:
                    fail('DG2 table %s names unknown state %s' % (cells[0], n))
            snps_tables.append((cells[0].strip('`'), [snps_names.index(n) for n in names]))
    for table, indices in snps_tables:
        out.append('inline constexpr uint16_t k%s[] = {%s};' % (''.join(p.capitalize() for p in table.split('_')), ', '.join(str(i) for i in indices)))
    # --- DG2 (PRM)
    prm = sections(DG2_PRM)
    prm_lines = []
    for title, lines in prm.items():
        m = re.match(r'(DP 8b/10b rates|DP 128b/132b \(UHBR\) rates|eDP intermediate rates), (100|38\.4) MHz reference', title)
        if not m:
            continue
        ref38 = m.group(2) == '38.4'
        edp = m.group(1).startswith('eDP')
        table = list(rows(lines))
        header = table[0]
        if header[:2] != ['Field', 'Register']:
            fail('PRM table %s has no header' % title)
        for col, label in enumerate(header[2:], start=2):
            rate_name = label.split()[0]
            if rate_name not in PRM_RATES:
                fail('PRM column %s of %s' % (label, title))
            ssc = label.endswith('SSC') or edp
            values = {}
            for cells in table[1:]:
                prm_field = cells[0].strip('`')
                if prm_field not in PRM_FIELDS:
                    fail('PRM field %s of %s' % (prm_field, title))
                values[PRM_FIELDS[prm_field]] = int(cells[col])
            # The Linux states set FRACN_CGG_UPDATE_EN in every state; the PRM does not list the bit (companion introduction).
            values[('MPLLB_FRACN1', 'FRACN_CGG_UPDATE_EN')] = 1
            regs = pack(fields, values)
            prm_lines.append('    {%d, %s, %s, %s, {%d, %s}},   // %s %s' % (
                PRM_RATES[rate_name], 'true' if ref38 else 'false', 'true' if ssc else 'false', 'true' if edp else 'false',
                PRM_RATES[rate_name], ', '.join('0x%08X' % regs[r] for r in SNPS_REGISTERS), title.split(',')[0], label))
    if len(prm_lines) != 28:
        fail('expected 28 PRM MPLLB columns, found %d' % len(prm_lines))
    out.append('// The PRM states (Dg2SnpsPhy companion): reference, SSC column and eDP table of each.')
    out.append('struct SnpsPrmEntry {')
    out.append('  uint32_t clock;')
    out.append('  bool ref_38_4, ssc, edp;')
    out.append('  SnpsState state;')
    out.append('};')
    out.append('inline constexpr SnpsPrmEntry kSnpsPrmStates[] = {')
    out.extend(prm_lines)
    out.append('};')
    # --- LT
    lt_names, lt_lines = [], []
    for cells in rows(doc['LT states']):
        if cells[0] == 'State':
            continue
        name = cells[0].strip('`')
        config = cells[1].split()
        groups = [g.strip() for g in cells[2].split(';')]
        if len(config) != 3 or len(groups) != 13:
            fail('LT state %s is malformed' % name)
        parts = []
        for g in groups:
            address, data = g.split(':')
            data = data.split()
            if len(data) != 4:
                fail('LT state %s group %s' % (name, g))
            parts.append('{0x%s, {%s}}' % (address, ', '.join('0x' + d for d in data)))
        lt_names.append(name)
        lt_lines.append('    {{%s}, {%s}},   // %s' % (', '.join('0x' + c for c in config), ', '.join(parts), name))
    out.append('inline constexpr LtState kLtStates[] = {')
    out.extend(lt_lines)
    out.append('};')
    for cells in rows(doc['LT rate tables']):
        if cells[0] != 'Table':
            tables.append((cells[0].strip('`'), table_entries(cells[1]), lt_names))
    # --- rate tables
    for table, entries, names in tables:
        items = []
        for clock, state in entries:
            if state not in names:
                fail('table %s names unknown state %s' % (table, state))
            items.append('{%d, %d}' % (clock, names.index(state)))
        out.append('inline constexpr RateEntry k%s[] = {%s};' % (''.join(p.capitalize() for p in table.split('_')), ', '.join(items)))
    out.append('')
    out.append('}  // namespace hardware::intel_display_skl::pll_tables')
    text = '\n'.join(out) + '\n'
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write(text)


if __name__ == '__main__':
    main()
