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
# Reader of the register companions of docs/Hardware/AMD/DisplayCore.md (DisplayCore.Registers*.md). Used by generate_registers.py;
# kept apart so that the parsing can be checked on its own:   python3 -I amd_display_tables.py   prints every register table and its size.
#
# A companion holds one section ("## ...") per register table. A section is either complete (block subsections, "### <title>: <block>",
# each with a table of registers) or a "diff" against an earlier table ("## X, compared with Y"), with the subsections "Offset or
# instance changes", "Field changes (same offset)", "Added registers" and "Removed registers" (a comma-separated list on one line).
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'AMD')
FILES = ['DisplayCore.RegistersDce.md', 'DisplayCore.RegistersDcn10Dcn20.md', 'DisplayCore.RegistersDcn30.md', 'DisplayCore.RegistersDcn31.md',
         'DisplayCore.RegistersDcn32Dcn35.md', 'DisplayCore.RegistersDcn4x.md', 'DisplayCore.RegistersDcn60.md']

# The section titles of the companions, mapped to the name of the table they hold. Every title must be here (a new one is an error).
SECTIONS = {
    'DCE 6.0, 6.1, 6.4 (Southern Islands)': 'Dce60',
    'DCE 8.0, 8.1, 8.3 (Sea Islands, Kaveri, Kabini)': 'Dce80',
    'DCE 11.2, 11.22 (Polaris, Vega M)': 'Dce112',
    'DCE 10.0 (Tonga, Fiji), compared with DCE 11.2': 'Dce100',
    'DCE 11.0 (Carrizo, Stoney), compared with DCE 11.2': 'Dce110',
    'DCE 12.0, 12.1 (Vega 10, Vega 12, Vega 20)': 'Dce120',
    'DCN 1.0, 1.01 (Raven, Picasso, Raven 2)': 'Dcn10',
    'DCN 2.0 (Navi 10, 12, 14)': 'Dcn20',
    'DCN 2.0.1 (Cyan Skillfish), compared with DCN 2.0': 'Dcn201',
    'DCN 2.1 (Renoir, Green Sardine)': 'Dcn21',
    'DCN 3.0 (Sienna Cichlid, Navy Flounder)': 'Dcn30',
    'DCN 3.0.1 (Van Gogh), compared with DCN 3.0': 'Dcn301',
    'DCN 3.0.2 (Dimgrey Cavefish), compared with DCN 3.0': 'Dcn302',
    'DCN 3.0.3 (Beige Goby), compared with DCN 3.0': 'Dcn303',
    'DCN 3.1.2, 3.1.3 (Yellow Carp)': 'Dcn31',
    'DCN 3.1.4 (GC 11.0.1 APUs), compared with DCN 3.1.2': 'Dcn314',
    'DCN 3.1.5 (GC 10.3.6), compared with DCN 3.1.2': 'Dcn315',
    'DCN 3.1.6 (GC 10.3.7), compared with DCN 3.1.2': 'Dcn316',
    'DCN 3.2 (GC 11.0.0, Navi 31)': 'Dcn32',
    'DCN 3.2.1 (Navi 32, 33), compared with DCN 3.2': 'Dcn321',
    'DCN 3.5 (APUs with GC 11.5.0)': 'Dcn35',
    'DCN 3.5.1, compared with DCN 3.5': 'Dcn351',
    'DCN 3.6, compared with DCN 3.5': 'Dcn36',
    'DCN 4.0.1 (GC 12.0.x, headers dcn_4_1_0)': 'Dcn401',
    'DCN 4.2 (GC 11.5.4)': 'Dcn42',
    'DCN 4.2.1 (4.2B), compared with DCN 4.2': 'Dcn421',
    'DCN 6.0 registers (headers `dcn/dcn_6_0_0_offset.h`, `dcn/dcn_6_0_0_sh_mask.h`)': 'Dcn60',
    'DPCS (PHY) of DCN 6.0 registers (headers `dpcs/dpcs_6_0_0_offset.h`, `dpcs/dpcs_6_0_0_sh_mask.h`)': 'Dcn60Dpcs',
}
# Which table a diff section is relative to.
REFERENCE = {'Dce100': 'Dce112', 'Dce110': 'Dce112', 'Dcn201': 'Dcn20', 'Dcn301': 'Dcn30', 'Dcn302': 'Dcn30', 'Dcn303': 'Dcn30',
             'Dcn314': 'Dcn31', 'Dcn315': 'Dcn31', 'Dcn316': 'Dcn31', 'Dcn321': 'Dcn32', 'Dcn351': 'Dcn35', 'Dcn36': 'Dcn35', 'Dcn421': 'Dcn42'}


ANOMALIES = []    # inconsistencies of the companions met while reading them (printed by the generator)
INDIRECT = 0xFF   # the segment value of an indirect register (reached through an index/data pair)


class Register:
    """One register as a table row: segment (None on DCE 6..11.2), the instances {number: (segment, dword)}, the fields {name: (lo, bits)}."""

    def __init__(self, name, seg, instances, fields):
        self.name, self.seg, self.instances, self.fields = name, seg, instances, fields


def parse_instances(text):
    text = text.strip()
    if not text:
        return None
    numbers = []
    for part in text.split(','):
        part = part.strip()
        m = re.fullmatch(r'(\d+)-(\d+)', part)
        if m:
            numbers += list(range(int(m.group(1)), int(m.group(2)) + 1))
        else:
            assert re.fullmatch(r'\d+', part), text
            numbers.append(int(part))
    return numbers


def parse_offsets(text, seg, numbers):
    """The dword offset column: '0x1B2A', '0x1B2A + n*0x80' or '0:0x.. 1:0x..(s3)'. Returns {instance: (segment, dword)}."""
    text = text.strip()
    m = re.fullmatch(r'(0x[0-9A-F]+) \+ (n|\(n-1\))\*(0x[0-9A-F]+)', text)
    if m:
        base, first, stride = int(m.group(1), 16), (0 if m.group(2) == 'n' else 1), int(m.group(3), 16)
        assert numbers is not None, text
        return {n: (seg, base + (n - first) * stride) for n in numbers}
    if re.fullmatch(r'0x[0-9A-F]+', text):
        if numbers is None:
            return {0: (seg, int(text, 16))}
        assert len(numbers) == 1, (text, numbers)
        return {numbers[0]: (seg, int(text, 16))}
    out = {}
    for item in text.split():
        m = re.fullmatch(r'(\d+):(0x[0-9A-F]+)(?:\(s(\d)\))?', item)
        assert m, text
        out[int(m.group(1))] = (int(m.group(3)) if m.group(3) else seg, int(m.group(2), 16))
    if numbers is not None:
        assert sorted(out) == sorted(numbers), (text, numbers)
    return out


def parse_fields(text):
    text = text.strip()
    if text == '(same)':
        return None
    fields = {}
    if not text:
        return fields
    for item in text.split(', '):
        m = re.fullmatch(r'(\w+)\[(\d+)(?::(\d+))?\]', item.strip())
        assert m, item
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        fields[m.group(1)] = (lo, hi - lo + 1)
    return fields


def parse_row(line, has_seg):
    cells = [c.strip() for c in line.strip().strip('|').split('|')]
    if has_seg:
        name, seg, offsets, inst, fields = cells
        seg = int(seg) if seg else INDIRECT   # indirect (ix) registers: the offset is an index
    else:
        name, offsets, inst, fields = cells
        seg = None
    numbers = parse_instances(inst)
    return name, seg, parse_offsets(offsets, seg, numbers), parse_fields(fields)


def load():
    """Every table: {table name: {register name: Register}}."""
    tables = {}
    for file in FILES:
        lines = open(os.path.join(DOCS, file), encoding='utf-8').read().splitlines()
        table = None
        mode = None
        has_seg = None
        pending_removed = False
        removed_seen = False
        for line in lines:
            if not line.strip() and removed_seen:
                pending_removed = False
            if line.startswith('## '):
                pending_removed = False
                title = line[3:].strip()
                assert title in SECTIONS, title
                table = SECTIONS[title]
                assert table not in tables, table
                if table in REFERENCE:
                    reference = tables[REFERENCE[table]]
                    tables[table] = {n: Register(r.name, r.seg, dict(r.instances), dict(r.fields)) for n, r in reference.items()}
                    mode = 'diff'
                else:
                    tables[table] = {}
                    mode = 'full'
                continue
            if table is None:
                continue
            if line.startswith('### '):
                sub = line[4:].strip()
                pending_removed = sub == 'Removed registers'
                removed_seen = False
                if mode == 'diff':
                    assert sub in ('Offset or instance changes', 'Field changes (same offset)', 'Added registers', 'Removed registers'), sub
                continue
            if pending_removed and line.strip() and not line.startswith('|'):
                # The list may wrap over several lines; it ends at the next blank line or heading.
                removed_seen = True
                for name in line.split(','):
                    name = name.strip()
                    if not name:
                        continue
                    if name not in tables[table]:
                        # A removed name the reference table does not have (the companion's own inconsistency): noted, nothing to remove.
                        ANOMALIES.append('%s: removed register %s is not in %s' % (table, name, REFERENCE[table]))
                        continue
                    del tables[table][name]
                continue
            if line.startswith('| Register |'):
                has_seg = '| Seg |' in line
                continue
            if not line.startswith('| ') or line.startswith('|---'):
                continue
            name, seg, instances, fields = parse_row(line, has_seg)
            regs = tables[table]
            if fields is None:
                assert name in regs, (table, name)
                fields = regs[name].fields
            if name in regs and mode == 'full':
                # The same register in two blocks of one table (a few appear in two header blocks): they must agree.
                old = regs[name]
                for number, place in instances.items():
                    if number in old.instances and old.instances[number] != place:
                        ANOMALIES.append('%s: %s instance %d listed at two places; the first is kept' % (table, name, number))
                        continue
                    old.instances[number] = place
                for field, bits in fields.items():
                    old.fields.setdefault(field, bits)
                continue
            regs[name] = Register(name, seg, instances, fields)
    return tables


if __name__ == '__main__':
    tables = load()
    for name, regs in tables.items():
        print('%-10s %5d registers' % (name, len(regs)))
    for line in ANOMALIES:
        print('anomaly:', line)
