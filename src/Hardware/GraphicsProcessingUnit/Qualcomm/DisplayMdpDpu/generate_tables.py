#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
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
# Writes the generated tables of the Qualcomm display unit from the companions of docs/Hardware/Qualcomm/DisplayMdpDpu.md, so that the
# tables and the document cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/generate_tables.py
#
#   QcomDisplayDpuRegisters.hpp   every plain constant of DisplayMdpDpu.DpuRegisters.md (offsets, bits, masks), one namespace per section
#   QcomDisplayDpRegisters.hpp    every plain constant of DisplayMdpDpu.DpRegisters.md
#   QcomDisplayDsiRegisters.hpp   every register, field, array, bitset and enumeration of DisplayMdpDpu.DsiRegisters.md (host and PHYs)
#   QcomDisplayHdmiEdpRegisters.hpp  the same for DisplayMdpDpu.HdmiEdpRegisters.md (HDMI, HDMI PHYs/PLLs, eDP, SFPB)
#   QcomDisplayMdp4Mdp5Registers.hpp the same for DisplayMdpDpu.Mdp4Mdp5Registers.md (MDSS wrapper, MDP4, MDP5)
#   QcomDisplayCatalogData.hpp    every DPU catalog entry of DisplayMdpDpu.Catalog.md
#   QcomDisplayFormatIds.hpp      the format names of DisplayMdpDpu.Formats.md
#   QcomDisplayFormatsData.hpp    every row of DisplayMdpDpu.Formats.md (linear and UBWC)
#   QcomDisplayDpPhyData.hpp      every table of DisplayMdpDpu.DpPhy.md (QMP combo and eDP PHY configurations, init, swing, offsets)
#   QcomDisplayHdmiPllData.hpp    every table of DisplayMdpDpu.HdmiPll.md (8960 PLL rate lists, 28 nm HPM offsets and VCO lists)
#   QcomDisplayMdp5CatalogData.hpp every MDP5 configuration of DisplayMdpDpu.Mdp5Catalog.md and its revision table
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Qualcomm')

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


def fail(message):
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[_\s]+', name) if part)


# ------------------------------------------------------------------------------------------------------------------------------------
# Plain register constants (name/value tables)

def plain_value(text):
    """The integer of a companion value cell, or None when it is not a plain constant (a formula, a macro of another macro)."""
    text = text.strip()
    m = re.fullmatch(r'\(?\s*(0x[0-9a-fA-F]+|\d+)(?:UL|U|ULL)?\s*\)?', text)
    if m:
        return int(m.group(1), 0)
    m = re.fullmatch(r'BIT\((\d+)\)', text)
    if m:
        return 1 << int(m.group(1))
    m = re.fullmatch(r'GENMASK\((\d+),\s*(\d+)\)', text)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return ((1 << (hi - lo + 1)) - 1) << lo
    m = re.fullmatch(r'\(\s*(0x[0-9a-fA-F]+|\d+)\s*<<\s*(\d+)\s*\)', text)
    if m:
        return int(m.group(1), 0) << int(m.group(2))
    return None


def name_value_sections(path):
    """[(section title, [(name, value text)])] of a companion made of '| `NAME` | `VALUE` |' tables."""
    sections = []
    current = None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('## ') or line.startswith('### '):
            current = (line.lstrip('#').strip(), [])
            sections.append(current)
            continue
        m = re.match(r'^\| `([^`]+)` \| `(.*)` \|$', line)
        if m and current is not None:
            current[1].append((m.group(1), m.group(2).replace('\\|', '|')))
    return sections


def namespace_of(title):
    base = re.sub(r'\(.*?\)|`[^`]*`', '', title).strip()
    base = re.sub(r'[^A-Za-z0-9 ]+', ' ', base)
    words = [w for w in base.split() if w]
    name = '_'.join(w.lower() for w in words)
    name = {'scaler_csc_and_qos_helpers': 'util', 'top_register_map': 'top_map'}.get(name, name)
    if '(header)' in title:
        name += '_header'
    if '(DPU 13' in title:
        name += '_v13'
    return name


def generate_plain_constants(companion, header, namespace, comment, minimum):
    """Every plain constant of a name/value companion, one namespace per section."""
    sections = name_value_sections(os.path.join(DOCS, companion))
    out = [LICENSE, ''] + ['// ' + line for line in comment] + ['#pragma once', '#include <stdint.h>', '',
                                                               'namespace hardware::qcom_display::%s {' % namespace, '']
    count = 0
    used_namespaces = {}
    for title, rows in sections:
        entries = []
        seen = set()
        for name, value in rows:
            number = plain_value(value)
            if number is None or '(' in name or name in seen:
                continue
            seen.add(name)
            entries.append((name, number))
        if not entries:
            continue
        ns = namespace_of(title)
        used_namespaces[ns] = used_namespaces.get(ns, 0) + 1
        if used_namespaces[ns] > 1:
            ns = '%s_%d' % (ns, used_namespaces[ns])
        out.append('// %s' % title.replace('`', ''))
        out.append('namespace %s {' % ns)
        for name, number in entries:
            kind = 'uint64_t' if number > 0xffffffff else 'uint32_t'
            out.append('inline constexpr %s k%s = 0x%X;' % (kind, pascal(name), number))
            count += 1
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('}  // namespace hardware::qcom_display::%s' % namespace)
    out.append('')
    if count < minimum:
        fail('only %d constants found in %s: the companion changed shape' % (count, companion))
    write(header, out)
    return count


def generate_dpu_registers():
    return generate_plain_constants(
        'DisplayMdpDpu.DpuRegisters.md', 'QcomDisplayDpuRegisters.hpp', 'dpu_reg',
        ['Every plain constant of docs/Hardware/Qualcomm/DisplayMdpDpu.DpuRegisters.md: register offsets (from the block instance base',
         'given by the catalog), bits and masks. Generated by generate_tables.py beside this file; do not edit. One namespace per section of',
         'the companion. Formula entries (indexed registers) are not generated: the unit computes them where the main document gives the',
         'formula.'], 600)


def generate_dp_registers():
    return generate_plain_constants(
        'DisplayMdpDpu.DpRegisters.md', 'QcomDisplayDpRegisters.hpp', 'dp_reg',
        ['Every plain constant of docs/Hardware/Qualcomm/DisplayMdpDpu.DpRegisters.md: DisplayPort controller register offsets (from the',
         'AHB, AUX, LINK or P0 region named in the main document), bits, masks and limits. Generated by generate_tables.py beside this file;',
         'do not edit. One namespace per section of the companion. Composite entries (an OR of other names, a time in jiffies) are not',
         'generated: the unit builds them from their parts.'], 350)


# ------------------------------------------------------------------------------------------------------------------------------------
# rules-ng register companions (Offset | Register | Fields tables, arrays, bitsets, enumerations)

def cname(text):
    """A C++ identifier part from a rules-ng name: 'RDBK[i].DATA' -> 'RdbkData', '6G_HW_VERSION' -> '6gHwVersion'."""
    text = re.sub(r'\[[a-z]\]', '', text).replace('.', '_')
    return pascal(text)


def snake(text):
    return re.sub(r'[^a-z0-9]+', '_', text.lower()).strip('_')


def parse_rules_ng(path):
    """[(kind, title, entries)]: kind 'block' (entries: ('reg', offset, name, fields) and ('array', text)), 'bitset' (entries: (bits,
    name)) or 'enum' (entries: (value, name))."""
    sections = []
    current = None
    in_enums = False
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        m = re.match(r'^## (\S+) \(from [^)]*\)$', line)
        if m:
            current = ('block', m.group(1), [])
            sections.append(current)
            in_enums = False
            continue
        if line == '## Enumerations':
            in_enums = True
            current = None
            continue
        m = re.match(r'^### Bitset (\S+)$', line)
        if m:
            current = ('bitset', m.group(1), [])
            sections.append(current)
            continue
        m = re.match(r'^### (\S+)$', line)
        if m and in_enums:
            current = ('enum', m.group(1), [])
            sections.append(current)
            continue
        if current is None:
            continue
        kind = current[0]
        if kind == 'block':
            if line.startswith('Array: '):
                current[2].append(('array', line[len('Array: '):].rstrip('.')))
                continue
            m = re.match(r'^\| (0x[0-9A-Fa-f]+) \| (\S+) \| (.*)\|$', line)
            if m:
                current[2].append(('reg', int(m.group(1), 16), m.group(2), m.group(3).strip()))
        elif kind == 'bitset':
            m = re.match(r'^\| (\d+)(?:-(\d+))? \| (\S+) \| .*\|$', line)
            if m:
                lo = int(m.group(1))
                hi = int(m.group(2)) if m.group(2) else lo
                current[2].append(((min(lo, hi), max(lo, hi)), m.group(3)))
        else:
            m = re.match(r'^\| (0x[0-9A-Fa-f]+|\d+) \| (\S+) \|$', line)
            if m:
                current[2].append((int(m.group(1), 0), m.group(2)))
    return sections


class Namespace:
    """The constants of one generated namespace; a name used twice must have the same value."""
    def __init__(self, name, comment):
        self.name, self.comment, self.lines, self.values = name, comment, [], {}

    def add(self, name, value, kind='uint32_t'):
        if name in self.values:
            if self.values[name] != value:
                fail('%s::%s defined twice with different values (0x%X, 0x%X)' % (self.name, name, self.values[name], value))
            return 0
        self.values[name] = value
        self.lines.append('inline constexpr %s %s = 0x%X;' % (kind, name, value))
        return 1

    def add_list(self, name, values):
        key = tuple(values)
        if name in self.values:
            if self.values[name] != key:
                fail('%s::%s defined twice with different lists' % (self.name, name))
            return 0
        self.values[name] = key
        self.lines.append('inline constexpr uint32_t %s[] = {%s};' % (name, ', '.join('0x%X' % v for v in values)))
        return 1


def array_constants(ns, text):
    """'LN: 4 entries, stride 0x40; ...' -> kLnCount, kLnStride; 'OVLP: instances at a, b' -> kOvlpInstances; a nested array is named
    by its whole path (kOvlpCscPreLvStride)."""
    count = 0
    path = []
    for part in text.split('; '):
        m = re.match(r'^(\w+)(?::| instance base)', part)
        if not m:
            fail('array line not understood: %s' % text)
        path.append(m.group(1))
        name = 'k' + cname('_'.join(path))
        m = re.match(r'^\w+: (\d+) entries, stride (0x[0-9A-Fa-f]+|\d+)', part)
        if m:
            count += ns.add(name + 'Count', int(m.group(1)))
            count += ns.add(name + 'Stride', int(m.group(2), 0))
            continue
        m = re.match(r'^\w+: instances at ([0-9a-fA-Fx, ]+?)(?: \(.*\))?$', part)
        if m:
            count += ns.add_list(name + 'Instances', [int(v.strip(), 16) for v in m.group(1).split(',')])
            continue
        # "PIPE instance base taken from the per-SoC catalog ...": the base comes from the catalog, nothing to generate.
    return count


def field_constants(ns, register, fields):
    count = 0
    for m in re.finditer(r'`(\w+)`\[(\d+)(?::(\d+))?\]', fields):
        field = cname(m.group(1))
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        if hi == lo:
            count += ns.add('k%s%s' % (register, field), 1 << lo)
        else:
            count += ns.add('k%s%sShift' % (register, field), lo)
            count += ns.add('k%s%sMask' % (register, field), ((1 << (hi - lo + 1)) - 1) << lo)
    return count


def generate_rules_ng(companion, header, namespace, comment, minimum):
    sections = parse_rules_ng(os.path.join(DOCS, companion))
    spaces = []
    count = 0
    for kind, title, entries in sections:
        ns = Namespace(snake(title), title)
        if kind == 'block':
            for entry in entries:
                if entry[0] == 'array':
                    count += array_constants(ns, entry[1])
                    continue
                _, offset, name, fields = entry
                register = cname(name)
                count += ns.add('k%s' % register, offset)
                count += field_constants(ns, register, fields)
        elif kind == 'bitset':
            for (lo, hi), name in entries:
                if hi == lo:
                    count += ns.add('k%s' % cname(name), 1 << lo)
                else:
                    count += ns.add('k%sShift' % cname(name), lo)
                    count += ns.add('k%sMask' % cname(name), ((1 << (hi - lo + 1)) - 1) << lo)
        else:
            for value, name in entries:
                count += ns.add('k%s' % cname(name), value)
        if ns.lines:
            spaces.append((kind, ns))
    out = [LICENSE, ''] + ['// ' + line for line in comment] + ['#pragma once', '#include <stdint.h>', '',
                                                               'namespace hardware::qcom_display::%s {' % namespace, '']
    for kind, ns in spaces:
        out.append('// %s %s' % ({'block': 'Block', 'bitset': 'Bitset', 'enum': 'Enumeration'}[kind], ns.comment))
        out.append('namespace %s {' % ns.name)
        out.extend(ns.lines)
        out.append('}  // namespace %s' % ns.name)
        out.append('')
    out.append('}  // namespace hardware::qcom_display::%s' % namespace)
    out.append('')
    if count < minimum:
        fail('only %d constants found in %s: the companion changed shape' % (count, companion))
    write(header, out)
    return count


RULES_NG_COMMENT = [
    'Every register of docs/Hardware/Qualcomm/DisplayMdpDpu.%s.md: one namespace per block (offsets from the block base, the',
    'offset of instance 0 for array registers), per bitset and per enumeration. A field FIELD[hi:lo] of REGISTER gives kRegisterFieldShift',
    'and kRegisterFieldMask, a one-bit field kRegisterField; an array gives kNameCount and kNameStride, or kNameInstances. Generated by',
    'generate_tables.py beside this file; do not edit.']


def generate_dsi_registers():
    return generate_rules_ng('DisplayMdpDpu.DsiRegisters.md', 'QcomDisplayDsiRegisters.hpp', 'dsi_reg',
                             [line.replace('%s', 'DsiRegisters') for line in RULES_NG_COMMENT], 1000)


def generate_hdmi_edp_registers():
    return generate_rules_ng('DisplayMdpDpu.HdmiEdpRegisters.md', 'QcomDisplayHdmiEdpRegisters.hpp', 'hdmi_reg',
                             [line.replace('%s', 'HdmiEdpRegisters') for line in RULES_NG_COMMENT], 900)


def generate_mdp4_mdp5_registers():
    return generate_rules_ng('DisplayMdpDpu.Mdp4Mdp5Registers.md', 'QcomDisplayMdp4Mdp5Registers.hpp', 'mdp_reg',
                             [line.replace('%s', 'Mdp4Mdp5Registers') for line in RULES_NG_COMMENT], 1150)


# ------------------------------------------------------------------------------------------------------------------------------------
# The catalog

# Constants the Catalog companion uses but neither the document nor a companion defines (status file, "Open gaps"): resolved from the
# reference (Linux dpu_hw_catalog.c) and kept here by name until the document gives them.
CATALOG_CONSTANTS = {
    'DEFAULT_DPU_LINE_WIDTH': 2048,
    'DEFAULT_DPU_OUTPUT_LINE_WIDTH': 2560,
    'DEFAULT_PIXEL_RAM_SIZE': 50 * 1024,
    'MAX_HORZ_DECIMATION': 4,
    'MAX_VERT_DECIMATION': 4,
}

SSPP_FEATURES = ['DPU_SSPP_QOS', 'DPU_SSPP_CDP', 'DPU_SSPP_TS_PREFILL', 'DPU_SSPP_TS_PREFILL_REC1', 'DPU_SSPP_EXCL_RECT', 'DPU_SSPP_CSC',
                 'DPU_SSPP_CSC_10BIT', 'DPU_SSPP_SCALER_QSEED2', 'DPU_SSPP_SCALER_QSEED3_COMPATIBLE', 'DPU_SSPP_SCALER_RGB',
                 'DPU_SSPP_SMART_DMA_V2', 'DPU_SSPP_CURSOR', 'DPU_SSPP_INLINE_ROTATION']
WB_FEATURES = ['DPU_WB_LINE_MODE', 'DPU_WB_UBWC', 'DPU_WB_YUV_CONFIG', 'DPU_WB_PIPE_ALPHA', 'DPU_WB_XY_ROI_OFFSET', 'DPU_WB_QOS',
               'DPU_WB_QOS_8LVL', 'DPU_WB_CDP']
OTHER_FEATURES = {'DPU_MIXER_SOURCESPLIT': 0, 'DPU_CTL_SPLIT_DISPLAY': 0, 'DPU_DSC_NATIVE_42x_EN': 0, 'DPU_VBIF_QOS_REMAP': 0,
                  'DPU_VBIF_QOS_OTLIM': 1}

SSPP_IDS = ['VIG0', 'VIG1', 'VIG2', 'VIG3', 'RGB0', 'RGB1', 'RGB2', 'RGB3', 'DMA0', 'DMA1', 'DMA2', 'DMA3', 'DMA4', 'DMA5', 'CURSOR0',
            'CURSOR1']
CLOCK_CLIENTS = SSPP_IDS + ['WB2', 'REG_DMA']
IRQ_REGISTERS = {'MDP_SSPP_TOP0_INTR': 0, 'MDP_SSPP_TOP0_INTR2': 1, 'MDP_SSPP_TOP0_HIST_INTR': 2, 'MDP_INTF1_TEAR_INTR': 12,
                 'MDP_INTF2_TEAR_INTR': 13}
for _i in range(9):
    IRQ_REGISTERS['MDP_INTF%d_INTR' % _i] = 3 + _i


def split_top(text, sep=','):
    """Splits at `sep` outside braces and parentheses."""
    parts, depth, cur = [], 0, ''
    for ch in text:
        if ch in '{(':
            depth += 1
        elif ch in '})':
            depth -= 1
        if ch == sep and depth == 0:
            parts.append(cur.strip())
            cur = ''
        else:
            cur += ch
    if cur.strip():
        parts.append(cur.strip())
    return parts


def parse_struct(text):
    """'{a=1, b={2, 3}}' -> dict or list; scalars stay strings."""
    text = text.strip()
    if not (text.startswith('{') and text.endswith('}')):
        return text
    inner = text[1:-1].strip()
    if not inner:
        return []
    items = split_top(inner)
    if all(re.match(r'^[A-Za-z_][A-Za-z0-9_]*\s*=', item) for item in items):
        result = {}
        for item in items:
            key, value = item.split('=', 1)
            result[key.strip()] = parse_struct(value.strip())
        return result
    return [parse_struct(item) for item in items]


def number(text, what):
    text = str(text).strip()
    if text in CATALOG_CONSTANTS:
        return CATALOG_CONSTANTS[text]
    if text == 'true':
        return 1
    if text == 'false':
        return 0
    if re.fullmatch(r'[0-9x*+ ()a-fA-F]+', text) and re.search(r'\d', text):
        try:
            return int(eval(text, {'__builtins__': {}}, {}))   # products such as 40 * 1024 or 1920 * 1080 * 30
        except Exception:
            pass
    fail('%s: not a number: %r' % (what, text))


def irq(text, what):
    text = text.strip()
    if not text:
        return 0
    m = re.fullmatch(r'IRQ\(([A-Z0-9_]+),\s*(\d+)\)', text)
    if not m or m.group(1) not in IRQ_REGISTERS:
        fail('%s: unknown interrupt %r' % (what, text))
    return 1 + 32 * IRQ_REGISTERS[m.group(1)] + int(m.group(2))


def read_catalog():
    path = os.path.join(DOCS, 'DisplayMdpDpu.Catalog.md')
    lines = open(path, encoding='utf-8').read().split('\n')
    masks = {}
    structs = {}    # name -> (type, parsed value)
    tables = {}     # name -> (type, [dict])
    sections = []   # (major, minor, soc, header file)
    tops = []       # (section index, dict)
    section = None
    i = 0
    while i < len(lines):
        line = lines[i]
        m = re.match(r'^## DPU (\d+)\.(\d+): (\S+) \((\S+)\)$', line)
        if m:
            sections.append((int(m.group(1)), int(m.group(2)), m.group(3), m.group(4)))
            section = len(sections) - 1
            i += 1
            continue
        m = re.match(r'^\| ([A-Z0-9_]+_MASK[A-Z0-9_]*) \| \((.*)\) \|$', line)
        if m:
            masks[m.group(1)] = [p.strip() for p in m.group(2).split('/')]
            i += 1
            continue
        m = re.match(r'^- Top-level `([a-z0-9_]+)`: (\{.*\})$', line)
        if m:
            tops.append((section, parse_struct(m.group(2))))
            i += 1
            continue
        m = re.match(r'^- `([a-z0-9_]+)` \(([a-z_0-9 ]+)\): (.*)$', line)
        if m:
            structs[m.group(1)] = (m.group(2), m.group(3).strip())
            i += 1
            continue
        m = re.match(r'^`([a-z0-9_]+)` \(([a-z_0-9]+)(?:;[^)]*)?\):$', line)
        if m:
            name, kind = m.group(1), m.group(2)
            j = i + 1
            while j < len(lines) and not lines[j].startswith('|'):
                j += 1
            header = [c.strip() for c in lines[j].strip('|').split('|')]
            rows = []
            j += 2
            while j < len(lines) and lines[j].startswith('|'):
                row = lines[j].strip()
                cells = [c.strip() for c in row[1:-1].split('|')]
                if len(cells) != len(header):
                    fail('%s: row has %d cells, header %d: %s' % (name, len(cells), len(header), lines[j]))
                rows.append(dict(zip(header, cells)))
                j += 1
            tables[name] = (kind, rows)
            i = j
            continue
        i += 1
    if len(sections) != 34 or len(tops) != 34:
        fail('expected 34 catalog entries, found %d sections and %d top-level lines' % (len(sections), len(tops)))
    return masks, structs, tables, sections, tops


def expand_features(text, masks, allowed, what):
    text = text.strip()
    if not text:
        return 0
    names = [p.strip() for p in re.split(r'[|/]', text.strip('()')) if p.strip()]
    bits = 0
    for name in names:
        if name in masks:
            bits |= expand_features('/'.join(masks[name]), masks, allowed, what)
        elif name in allowed:
            bits |= 1 << allowed.index(name) if isinstance(allowed, list) else 1 << allowed[name]
        else:
            fail('%s: unknown feature %r' % (what, name))
    return bits


def block_id(text, prefix, what):
    text = text.strip()
    if not text or text == '0':   # empty, or DPU_NONE (0): the block has none
        return 0xff
    m = re.fullmatch(prefix + r'_(\d+)', text)
    if m:
        return int(m.group(1))
    if prefix == 'PINGPONG':
        m = re.fullmatch(r'PINGPONG_CWB_(\d+)', text)
        if m:
            return 8 + int(m.group(1))
    fail('%s: not a %s id: %r' % (what, prefix, text))


def generate_catalog():
    masks, structs, tables, sections, tops = read_catalog()

    def struct(name, kind):
        name = name.lstrip('&')
        if name not in structs or structs[name][0] != kind:
            fail('no %s named %s' % (kind, name))
        return parse_struct(structs[name][1])

    out = [LICENSE, '',
           '// The DPU hardware catalog of docs/Hardware/Qualcomm/DisplayMdpDpu.Catalog.md, one entry per DPU core version. Generated by',
           '// generate_tables.py beside this file; do not edit. Included once, by QcomDisplayCatalog.cpp.',
           '#pragma once', '#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"', '',
           'namespace hardware::qcom_display::catalog_data {', '']

    emitted = set()

    def cname(symbol):
        return 'k' + pascal(symbol)

    # --- shared QoS tables, VBIF and its parts
    def emit_qos(symbol):
        if symbol in emitted:
            return
        entries = struct(symbol, 'dpu_qos_lut_entry')
        body = ', '.join('{%d, 0x%xull}' % (number(e['fl'], symbol), number(e['lut'], symbol)) for e in entries)
        out.append('inline constexpr QosLutEntry %s[] = {%s};' % (cname(symbol), body))
        emitted.add(symbol)

    def emit_u8_array(symbol, values):
        if symbol in emitted:
            return
        out.append('inline constexpr uint8_t %s[] = {%s};' % (cname(symbol), ', '.join(str(number(v, symbol)) for v in values)))
        emitted.add(symbol)

    def emit_vbif(symbol):
        if symbol in emitted:
            return
        v = struct(symbol, 'dpu_vbif_cfg')
        parts = {}
        for key in ('dynamic_ot_rd_tbl', 'dynamic_ot_wr_tbl'):
            if key in v:
                ot = v[key]['cfg']
                if ot not in emitted:
                    rows = struct(ot, 'dpu_vbif_dynamic_ot_cfg')
                    out.append('inline constexpr DynamicOt %s[] = {%s};' % (
                        cname(ot), ', '.join('{%dull, %d}' % (number(r['pps'], ot), number(r['ot_limit'], ot)) for r in rows)))
                    emitted.add(ot)
                parts[key] = 'ArrayView<const DynamicOt>(%s)' % cname(ot)
            else:
                parts[key] = 'ArrayView<const DynamicOt>()'
        for key in ('qos_rt_tbl', 'qos_nrt_tbl'):
            lvl = v[key]['priority_lvl']
            emit_u8_array(lvl, struct(lvl, 'u32'))
            parts[key] = 'ArrayView<const uint8_t>(%s)' % cname(lvl)
        if 'memtype' in v:
            mem = symbol + '_memtype'
            if len(v['memtype']) != number(v['memtype_count'], symbol):
                fail('%s: memtype_count does not match' % symbol)
            emit_u8_array(mem, v['memtype'])
            parts['memtype'] = 'ArrayView<const uint8_t>(%s)' % cname(mem)
        else:
            parts['memtype'] = 'ArrayView<const uint8_t>()'
        features = 0
        for f in str(v.get('features', '')).split('|'):
            f = f.strip()
            if f:
                features |= 1 << OTHER_FEATURES[f]
        out.append('inline constexpr VbifConfig %s = {0x%x, %d, %d, 0x%x, %d, 0x%x, %s, %s, %s, %s, %s};' % (
            cname(symbol), number(v['len'], symbol), number(v.get('default_ot_rd_limit', 0), symbol),
            number(v.get('default_ot_wr_limit', 0), symbol), features, number(v['xin_halt_timeout'], symbol),
            number(v['qos_rp_remap_size'], symbol), parts['dynamic_ot_rd_tbl'], parts['dynamic_ot_wr_tbl'], parts['qos_rt_tbl'],
            parts['qos_nrt_tbl'], parts['memtype']))
        emitted.add(symbol)

    # --- sub-blocks
    def sspp_sblk(symbol):
        text = structs[symbol.lstrip('&')][1]
        m = re.fullmatch(r'_VIG_SBLK(?:_ROT)?\(SSPP_SCALER_VER\((\d+), (\d+)\)(?:, &\w+)?\)', text)
        if m:   # QSEED3 family: scaler at pipe + 0xa00 (length 0xa0), 10-bit CSC at + 0x1a00 (DisplayMdpDpu.md 5.6)
            return ('ScalerKind::Qseed3', (int(m.group(1)) << 16) | int(m.group(2)), 0xa00, 0xa0, 0x1a00, False)
        m = re.fullmatch(r'_VIG_SBLK_REC0_REC1\(SSPP_SCALER_VER\((\d+), (\d+)\)\)', text)
        if m:   # DPU 13: scaler at + 0x2000 (length 0xec), CSC at + 0x1800 (5.6.2)
            return ('ScalerKind::Qseed3', (int(m.group(1)) << 16) | int(m.group(2)), 0x2000, 0xec, 0x1800, True)
        if text == '_VIG_SBLK_QSEED2()':   # QSEED2 at + 0x200, its CSC at + 0x320 (5.6, 5.8)
            return ('ScalerKind::Qseed2', 0, 0x200, 0x100, 0x320, False)
        if text == '_VIG_SBLK_NOSCALE()':
            return ('ScalerKind::None', 0, 0, 0, 0x1a00, False)
        if text == '_RGB_SBLK()':          # RGB scaler at + 0x200 (5.6)
            return ('ScalerKind::Rgb', 0, 0x200, 0x100, 0, False)
        if text == '_DMA_SBLK()':
            return ('ScalerKind::None', 0, 0, 0, 0, False)
        if text == '_DMA_SBLK_V13()':
            return ('ScalerKind::None', 0, 0, 0, 0, True)
        fail('unknown SSPP sub-block %s: %s' % (symbol, text))

    def clock_lookup(mdp_controls, client, what):
        if not client:
            return '{0, 0}'
        m = re.fullmatch(r'DPU_CLK_CTRL_([A-Z0-9_]+)', client)
        if not m:
            fail('%s: clock control %r' % (what, client))
        name = m.group(1)
        for c, reg, bit in mdp_controls:
            if c == name:
                return '{0x%x, %d}' % (reg, bit)
        fail('%s: clock control %s not in the TOP clk_ctrls' % (what, client))

    def parse_clk_ctrls(text, what):
        result = []
        inner = text.strip().strip('{}').strip()
        if not inner:
            return result
        for item in inner.split(','):
            m = re.fullmatch(r'\s*([A-Z0-9_]+)@(0x[0-9a-fA-F]+):(\d+)\s*', item)
            if not m or m.group(1) not in CLOCK_CLIENTS:
                fail('%s: clock control entry %r' % (what, item))
            result.append((m.group(1), int(m.group(2), 16), int(m.group(3))))
        return result

    catalog_lines = []
    compatibles = []
    for index, (section, top) in enumerate(tops):
        major, minor, soc, header = sections[section]
        if number(struct(top['mdss_ver'], 'dpu_mdss_version')['core_major_ver'], soc) != major or \
                number(struct(top['mdss_ver'], 'dpu_mdss_version')['core_minor_ver'], soc) != minor:
            fail('%s: the version line does not match the section' % soc)
        prefix = 'v%dp%d' % (major, minor)   # V4p0, V1p14: unambiguous names
        what = 'DPU %d.%d' % (major, minor)
        compatible = re.fullmatch(r'dpu_\d+_\d+_([a-z0-9]+)\.h', header).group(1)
        compatibles.append(compatible)

        # caps
        caps = struct(top['caps'], 'dpu_caps')
        known = {'max_mixer_width', 'max_mixer_blendstages', 'max_linewidth', 'pixel_ram_size', 'max_hdeci_exp', 'max_vdeci_exp',
                 'has_src_split', 'has_dim_layer', 'has_idle_pc', 'has_3d_merge'}
        for key in caps:
            if key not in known:
                fail('%s caps: unknown key %s' % (what, key))
        caps_name = 'k%sCaps' % pascal(prefix)
        out.append('// --- %s: %s' % (what, soc))
        out.append('inline constexpr CapsConfig %s = {%d, %d, %d, %d, %d, %d, %s, %s, %s, %s};' % (
            caps_name, number(caps['max_mixer_width'], what), number(caps['max_mixer_blendstages'], what),
            number(caps['max_linewidth'], what), number(caps['pixel_ram_size'], what), number(caps.get('max_hdeci_exp', 0), what),
            number(caps.get('max_vdeci_exp', 0), what), *['true' if number(caps.get(k, 'false'), what) else 'false'
                                                            for k in ('has_src_split', 'has_dim_layer', 'has_idle_pc', 'has_3d_merge')]))

        # TOP (mdp)
        mdp_symbol = top['mdp'].lstrip('&')
        if mdp_symbol in tables:
            row = tables[mdp_symbol][1][0]
            mdp_len, mdp_controls = number(row['len'], what), parse_clk_ctrls(row['clk_ctrls'], what)
        else:
            mdp = struct(mdp_symbol, 'dpu_mdp_cfg')
            mdp_len = number(mdp['len'], what)
            raw = structs[mdp_symbol][1]
            m = re.search(r'clk_ctrls=(\{[^}]*\})', raw)
            mdp_controls = parse_clk_ctrls(m.group(1), what) if m else []
        controls_name = 'k%sClockControls' % pascal(prefix)
        if mdp_controls:
            out.append('inline constexpr ClockControlEntry %s[] = {%s};' % (controls_name, ', '.join(
                '{ClockClient::%s, {0x%x, %d}}' % (pascal(c), reg, bit) for c, reg, bit in mdp_controls)))
            controls_view = 'ArrayView<const ClockControlEntry>(%s)' % controls_name
        else:
            controls_view = 'ArrayView<const ClockControlEntry>()'
        mdp_name = 'k%sMdp' % pascal(prefix)
        out.append('inline constexpr MdpConfig %s = {0x%x, %s};' % (mdp_name, mdp_len, controls_view))

        views = {}

        def table(key, kind):
            symbol = top.get(key)
            if symbol is None:
                return None
            symbol = symbol.lstrip('&')
            if symbol not in tables or tables[symbol][0] != kind:
                fail('%s: no %s table %s' % (what, kind, symbol))
            return tables[symbol][1]

        # CTL
        rows = table('ctl', 'dpu_ctl_cfg')
        items = []
        for r in rows:
            items.append('{0x%x, 0x%x, 0x%x, %d, %d}' % (number(r['base'], what), number(r['len'], what),
                                                        expand_features(r.get('features', ''), masks, OTHER_FEATURES, what),
                                                        irq(r.get('intr_start', ''), what), block_id(r['id'], 'CTL', what)))
        views['ctl'] = ('CtlConfig', 'k%sCtl' % pascal(prefix), items)

        # SSPP
        items = []
        for r in table('sspp', 'dpu_sspp_cfg'):
            sid = re.fullmatch(r'SSPP_([A-Z0-9]+)', r['id']).group(1)
            if sid not in SSPP_IDS:
                fail('%s: SSPP id %s' % (what, r['id']))
            kind, version, scaler_base, scaler_len, csc_base, rec = sspp_sblk(r['sblk'])
            features = expand_features(r['features'], masks, SSPP_FEATURES, what)
            if not (features & (1 << SSPP_FEATURES.index('DPU_SSPP_CSC')) or features & (1 << SSPP_FEATURES.index('DPU_SSPP_CSC_10BIT'))):
                csc_base = 0
            stype = {'SSPP_TYPE_VIG': 'Vig', 'SSPP_TYPE_DMA': 'Dma', 'SSPP_TYPE_RGB': 'Rgb'}[r['type']]
            items.append('{0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, SsppId::%s, SsppType::%s, %s, %d, %s, %s}' % (
                number(r['base'], what), number(r['len'], what), features, version, scaler_base, scaler_len, csc_base, pascal(sid), stype,
                kind, number(r['xin_id'], what), 'true' if rec else 'false', clock_lookup(mdp_controls, r.get('clk_ctrl', ''), what)))
        views['sspp'] = ('SsppConfig', 'k%sSspp' % pascal(prefix), items)

        # LM
        items = []
        for r in table('mixer', 'dpu_lm_cfg'):
            sblk = struct(r['sblk'], 'dpu_lm_sub_blks')
            bases = [number(b, what) for b in sblk['blendstage_base']]
            if len(bases) != number(sblk['maxblendstages'], what) or len(bases) > 12:
                fail('%s: LM stage bases' % what)
            items.append('{0x%x, 0x%x, 0x%x, %d, %d, %d, %d, %d, {%s}}' % (
                number(r['base'], what), number(r['len'], what), expand_features(r.get('features', ''), masks, OTHER_FEATURES, what),
                block_id(r['id'], 'LM', what), block_id(r.get('lm_pair', ''), 'LM', what), block_id(r['pingpong'], 'PINGPONG', what),
                block_id(r.get('dspp', ''), 'DSPP', what), len(bases), ', '.join('0x%x' % b for b in bases)))
        views['lm'] = ('LmConfig', 'k%sLm' % pascal(prefix), items)

        # DSPP
        items = []
        for r in table('dspp', 'dpu_dspp_cfg') or []:
            sblk = struct(r['sblk'], 'dpu_dspp_sub_blks')
            pcc, gc = sblk.get('pcc', {}), sblk.get('gc', {})
            items.append('{0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, %d}' % (
                number(r['base'], what), number(r['len'], what), number(pcc.get('version', 0), what), number(gc.get('version', 0), what),
                number(pcc.get('base', 0), what), number(pcc.get('len', 0), what), number(gc.get('base', 0), what),
                number(gc.get('len', 0), what), block_id(r['id'], 'DSPP', what)))
        views['dspp'] = ('DsppConfig', 'k%sDspp' % pascal(prefix), items)

        # PINGPONG
        items = []
        for r in table('pingpong', 'dpu_pingpong_cfg'):
            sblk = struct(r['sblk'], 'dpu_pingpong_sub_blks')
            dither = sblk.get('dither', {}) if isinstance(sblk, dict) else {}
            items.append('{0x%x, 0x%x, 0x%x, 0x%x, 0x%x, %d, %d, %d, %d}' % (
                number(r['base'], what), number(r['len'], what), number(dither.get('version', 0), what), number(dither.get('base', 0), what),
                number(dither.get('len', 0), what), irq(r.get('intr_done', ''), what), irq(r.get('intr_rdptr', ''), what),
                block_id(r['id'], 'PINGPONG', what), block_id(r.get('merge_3d', ''), 'MERGE_3D', what)))
        views['pingpong'] = ('PingpongConfig', 'k%sPingpong' % pascal(prefix), items)

        # MERGE_3D
        items = ['{0x%x, 0x%x, %d}' % (number(r['base'], what), number(r['len'], what), block_id(r['id'], 'MERGE_3D', what))
                 for r in (table('merge_3d', 'dpu_merge_3d_cfg') or [])]
        views['merge_3d'] = ('Merge3dConfig', 'k%sMerge3d' % pascal(prefix), items)

        # DSC
        items = []
        for r in table('dsc', 'dpu_dsc_cfg') or []:
            enc_base = enc_len = ctl_base = ctl_len = 0
            if r.get('sblk'):
                sblk = struct(r['sblk'], 'dpu_dsc_sub_blks')
                enc_base, enc_len = number(sblk['enc']['base'], what), number(sblk['enc']['len'], what)
                ctl_base, ctl_len = number(sblk['ctl']['base'], what), number(sblk['ctl']['len'], what)
            items.append('{0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, %d}' % (
                number(r['base'], what), number(r['len'], what), expand_features(r.get('features', ''), masks, OTHER_FEATURES, what),
                enc_base, enc_len, ctl_base, ctl_len, block_id(r['id'], 'DSC', what)))
        views['dsc'] = ('DscConfig', 'k%sDsc' % pascal(prefix), items)

        # WB
        items = []
        for r in table('wb', 'dpu_wb_cfg') or []:
            items.append('{0x%x, 0x%x, 0x%x, %d, %d, %d, %d, %s}' % (
                number(r['base'], what), number(r['len'], what), expand_features(r['features'], masks, WB_FEATURES, what),
                number(r['maxlinewidth'], what), irq(r['intr_wb_done'], what), block_id(r['id'], 'WB', what), number(r['xin_id'], what),
                clock_lookup(mdp_controls, r.get('clk_ctrl', ''), what)))
        views['wb'] = ('WbConfig', 'k%sWb' % pascal(prefix), items)

        # CWB
        items = ['{0x%x, 0x%x, %d}' % (number(r['base'], what), number(r['len'], what), block_id(r['id'], 'CWB', what))
                 for r in (table('cwb', 'dpu_cwb_cfg') or [])]
        views['cwb'] = ('CwbConfig', 'k%sCwb' % pascal(prefix), items)

        # INTF
        items = []
        for r in table('intf', 'dpu_intf_cfg'):
            itype = {'INTF_DSI': 'Dsi', 'INTF_DP': 'Dp', 'INTF_HDMI': 'Hdmi', 'INTF_NONE': 'None'}[r['type']]
            controller = r['controller_id'].strip()
            m = re.fullmatch(r'MSM_(?:DSI|DP)_CONTROLLER_(\d+)', controller)
            if m:
                controller = int(m.group(1))
            elif controller == '':
                controller = 0xff
            elif re.fullmatch(r'\d+', controller):
                controller = int(controller)
                if controller > 7:   # SC8180X INTF_3: "999", a DP INTF with no controller behind it
                    controller = 0xff
            else:
                fail('%s: controller %r' % (what, controller))
            items.append('{0x%x, 0x%x, %d, %d, %d, %d, IntfType::%s, %d, %d}' % (
                number(r['base'], what), number(r['len'], what), irq(r['intr_underrun'], what), irq(r['intr_vsync'], what),
                irq(r.get('intr_tear_rd_ptr', ''), what), block_id(r['id'], 'INTF', what), itype, controller,
                number(r['prog_fetch_lines_worst_case'], what)))
        views['intf'] = ('IntfConfig', 'k%sIntf' % pascal(prefix), items)

        for key, (ctype, name, rows) in views.items():
            if rows:
                out.append('inline constexpr %s %s[] = {' % (ctype, name))
                for row in rows:
                    out.append('    %s,' % row)
                out.append('};')

        # VBIF and perf
        vbif_symbol = top['vbif'].lstrip('&')
        emit_vbif(vbif_symbol)
        perf_symbol = top['perf'].lstrip('&')
        perf = struct(perf_symbol, 'dpu_perf_cfg')
        qos_views = []
        for entry in perf['qos_lut_tbl']:
            emit_qos(entry['entries'])
            qos_views.append('ArrayView<const QosLutEntry>(%s)' % cname(entry['entries']))
        if not 1 <= len(qos_views) <= 3:
            fail('%s: one to three QoS tables expected' % what)
        while len(qos_views) < 3:   # (QCM2290 lists only the linear table: the others are empty)
            qos_views.append('ArrayView<const QosLutEntry>()')
        cdp = perf['cdp_cfg']
        perf_name = 'k%sPerf' % pascal(prefix)
        out.append('inline constexpr PerfConfig %s = {%dull, %dull, %dull, %dull, %dull, %d, {%s}, {%s}, {%s}, {%s, %s}, {%s, %s}, %d, %d};' % (
            perf_name, number(perf['max_bw_low'], what), number(perf['max_bw_high'], what), number(perf['min_core_ib'], what),
            number(perf['min_llcc_ib'], what), number(perf['min_dram_ib'], what), number(perf.get('min_prefill_lines', 0), what),
            ', '.join('0x%x' % number(x, what) for x in perf['danger_lut_tbl']),
            ', '.join('0x%x' % number(x, what) for x in perf['safe_lut_tbl']), ', '.join(qos_views),
            'true' if number(cdp[0]['rd_enable'], what) else 'false', 'true' if number(cdp[1]['rd_enable'], what) else 'false',
            'true' if number(cdp[0]['wr_enable'], what) else 'false', 'true' if number(cdp[1]['wr_enable'], what) else 'false',
            number(perf['clk_inefficiency_factor'], what), number(perf['bw_inefficiency_factor'], what)))

        cdm = '{0, 0}'
        if 'cdm' in top:
            c = struct(top['cdm'], 'dpu_cdm_cfg')
            cdm = '{0x%x, 0x%x}' % (number(c['base'], what), number(c['len'], what))

        def view(key):
            ctype, name, rows = views[key]
            return 'ArrayView<const %s>(%s)' % (ctype, name) if rows else 'ArrayView<const %s>()' % ctype

        catalog_lines.append('    {%d, %d, "%s", "%s", &%s, &%s, &%s, &%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s},' % (
            major, minor, soc, compatible, caps_name, mdp_name, cname(vbif_symbol), perf_name, cdm, view('ctl'), view('sspp'), view('lm'),
            view('dspp'), view('pingpong'), view('merge_3d'), view('dsc'), view('wb'), view('cwb'), view('intf')))
        out.append('')

    out.append('inline constexpr Catalog kCatalogs[] = {')
    out.extend(catalog_lines)
    out.append('};')
    out.append('inline constexpr uint32_t kCatalogCount = %d;' % len(catalog_lines))
    out.append('')
    out.append('}  // namespace hardware::qcom_display::catalog_data')
    out.append('')
    write('QcomDisplayCatalogData.hpp', out)
    generate_compatibles(compatibles)
    return len(catalog_lines)


def generate_compatibles(socs):
    # The device-tree compatibles of the MDSS and DPU nodes of every catalog SoC ("qcom,<soc>-mdss", "qcom,<soc>-dpu"; the SoC part is
    # the one the catalog section's header names, as 7.2 step 2 selects the entry by it). The registration matches the MDSS nodes.
    out = [LICENSE, '// The MDSS and DPU device-tree compatibles of the catalog SoCs (DisplayMdpDpu.Catalog.md section headers). Generated by',
           '// generate_tables.py beside this file; do not edit.', '#pragma once', '#include "Utility/StringView.hpp"', '',
           'namespace hardware::qcom_display::compatible_data {', '']
    seen = []
    for soc in socs:
        if soc not in seen:
            seen.append(soc)
    for kind in ('mdss', 'dpu'):
        out.append('inline constexpr StringView k%sCompatibles[] = {' % kind.capitalize())
        for soc in seen:
            out.append('    "qcom,%s-%s",' % (soc, kind))
        out.append('};')
    out.append('inline constexpr uint32_t kCompatibleCount = %d;' % len(seen))
    out.append('')
    out.append('}  // namespace hardware::qcom_display::compatible_data')
    out.append('')
    write('QcomDisplayCompatibleData.hpp', out)


# ------------------------------------------------------------------------------------------------------------------------------------
# Pixel formats (DisplayMdpDpu.Formats.md)

FORMAT_ELEMENTS = {'G/Y': 0, 'B/Cb': 1, 'R/Cr': 2, 'A': 3, '-': 0}
FORMAT_FETCH = {'INTERLEAVED': 'Interleaved', 'PLANAR': 'Planar', 'PSEUDO_PLANAR': 'PseudoPlanar'}
FORMAT_CHROMA = {'CHROMA_FULL': 'Full', 'CHROMA_H2V1': 'H2v1', 'CHROMA_H1V2': 'H1v2', 'CHROMA_420': 'Yuv420'}
FORMAT_MODE = {'LINEAR': 'Linear', 'TILE': 'Tile', 'UBWC': 'Ubwc'}
FORMAT_FLAGS = {'UNPACK_TIGHT': 'kFormatUnpackTight', 'UNPACK_ALIGN_MSB': 'kFormatUnpackAlignMsb', 'DX': 'kFormatDx', 'YUV': 'kFormatYuv',
                'COMPRESSED': 'kFormatCompressed'}
# Tile heights in lines. The companion names the class only; the values follow from section 9.2 of the main document (NV12 UBWC tiles
# are 32x8, RGB UBWC tiles 4 lines high (metadata rows = height / 4), linear fetches one line) and are recorded in the status file.
FORMAT_TILE_HEIGHT = {'DEFAULT': 1, 'UBWC': 4, 'NV12': 8}


def format_tables():
    path = os.path.join(DOCS, 'DisplayMdpDpu.Formats.md')
    tables = {}
    current = None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('## '):
            current = 'linear' if 'Linear' in line else 'ubwc' if 'UBWC' in line else None
            if current:
                tables[current] = []
            continue
        if current is None or not line.startswith('| ') or line.startswith('| Fourcc') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        if len(cells) != 15:
            fail('Formats: row %r has %d cells' % (line, len(cells)))
        tables[current].append(cells)
    if set(tables) != {'linear', 'ubwc'}:
        fail('Formats: missing the linear or the UBWC table')
    return tables


def generate_formats():
    tables = format_tables()
    names = []
    for rows in tables.values():
        for cells in rows:
            if cells[0] not in names:
                names.append(cells[0])

    def bpc(text, what):
        m = re.fullmatch(r'(?:BPC\w+ \()?(\d)\)?', text)
        if not m:
            fail('Formats: %s bpc %r' % (what, text))
        return int(m.group(1))

    def row(cells):
        what = cells[0]
        name, fetch, planes, bpp, alpha, elements, g, b, r, a, chroma, unpack, mode, flags, tile = cells
        parts = elements.split()
        if len(parts) != 4 or any(p not in FORMAT_ELEMENTS for p in parts):
            fail('Formats: %s elements %r' % (what, elements))
        flag_names = [f for f in flags.split('+') if f]
        if any(f not in FORMAT_FLAGS for f in flag_names) or fetch not in FORMAT_FETCH or chroma not in FORMAT_CHROMA or mode not in FORMAT_MODE \
                or tile not in FORMAT_TILE_HEIGHT or alpha not in ('yes', 'no'):
            fail('Formats: %s has an unknown field' % what)
        flag_expr = ' | '.join(FORMAT_FLAGS[f] for f in flag_names) or '0'
        return '    {FormatId::%s, FetchType::%s, ChromaSampling::%s, FetchMode::%s, %d, %d, %s, {%s}, %d, %d, %d, %d, %d, static_cast<uint8_t>(%s), %d},' % (
            pascal(name), FORMAT_FETCH[fetch], FORMAT_CHROMA[chroma], FORMAT_MODE[mode], int(planes), int(bpp),
            'true' if alpha == 'yes' else 'false', ', '.join(str(FORMAT_ELEMENTS[p]) for p in parts), bpc(g, what), bpc(b, what),
            bpc(r, what), bpc(a, what), int(unpack), flag_expr, FORMAT_TILE_HEIGHT[tile])

    ids = [LICENSE, '// The pixel formats of DisplayMdpDpu.Formats.md, by name. Generated by generate_tables.py beside this file; do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::qcom_display {', '',
           'enum class FormatId : uint8_t {']
    ids += ['  %s,' % pascal(n) for n in names]
    ids += ['};', 'inline constexpr uint32_t kFormatIdCount = %d;' % len(names), '', '}  // namespace hardware::qcom_display', '']
    write('QcomDisplayFormatIds.hpp', ids)

    out = [LICENSE, '// The rows of DisplayMdpDpu.Formats.md. Generated by generate_tables.py beside this file; do not edit.',
           '// Field order: id, fetch type, chroma, fetch mode, planes, bytes per pixel (plane 0), alpha, elements e0..e3, bpc G/Y, B/Cb, R/Cr, A,',
           '// unpack count, flags, tile height (lines).', '#pragma once',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"', '',
           'namespace hardware::qcom_display::format_data {', '']
    for key, title in (('linear', 'kLinearFormats'), ('ubwc', 'kUbwcFormats')):
        out.append('inline constexpr PixelFormat %s[] = {' % title)
        out += [row(cells) for cells in tables[key]]
        out.append('};')
        out.append('')
    out += ['}  // namespace hardware::qcom_display::format_data', '']
    write('QcomDisplayFormatsData.hpp', out)
    return sum(len(rows) for rows in tables.values())


# ------------------------------------------------------------------------------------------------------------------------------------
# DP and eDP PHY tables (DisplayMdpDpu.DpPhy.md): configurations, QMP register layouts, init tables, swing tables, the eDP arrays, the
# sub-block offsets, the DP_PHY register offsets per version and the eDP PHY's DP_PHY, TX and COM registers.

DP_PHY_RATES = ['rbr', 'hbr', 'hbr2', 'hbr3']
# The QMP layout entries the DP procedures use, in the order of the QmpDpLayout fields.
QMP_LAYOUT_FIELDS = [('QPHY_COM_RESETSM_CNTRL', 'resetsm_cntrl'), ('QPHY_COM_C_READY_STATUS', 'c_ready_status'),
                     ('QPHY_COM_CMN_STATUS', 'cmn_status'), ('QPHY_COM_BIAS_EN_CLKBUFLR_EN', 'bias_en_clkbuflr_en'),
                     ('QPHY_DP_PHY_STATUS', 'dp_phy_status'), ('QPHY_DP_PHY_VCO_DIV', 'dp_phy_vco_div'),
                     ('QPHY_TX_TX_POL_INV', 'tx_pol_inv'), ('QPHY_TX_TX_DRV_LVL', 'tx_drv_lvl'),
                     ('QPHY_TX_TX_EMP_POST1_LVL', 'tx_emp_post1_lvl'), ('QPHY_TX_HIGHZ_DRVR_EN', 'tx_highz_drvr_en'),
                     ('QPHY_TX_TRANSCEIVER_BIAS_EN', 'tx_transceiver_bias_en'), ('QPHY_DP_AON_TOGGLE_ENABLE', 'dp_aon_toggle_enable')]
QMP_OPTIONAL = {'QPHY_TX_TX_POL_INV', 'QPHY_DP_AON_TOGGLE_ENABLE'}
# The eDP PHY's COM registers under one name per role (V6 and V8 rename some of them).
EDP_COM_FIELDS = ['SVS_MODE_CLK_SEL', 'SYSCLK_EN_SEL', 'SYS_CLK_CTRL', 'CLK_ENABLE1', 'SYSCLK_BUF_ENABLE', 'CLK_SELECT', 'HSCLK_SEL',
                  'PLL_IVCO', 'LOCK_CMP_EN', 'PLL_CCTRL_MODE0', 'PLL_RCTRL_MODE0', 'CP_CTRL_MODE0', 'DEC_START_MODE0',
                  'DIV_FRAC_START1_MODE0', 'DIV_FRAC_START2_MODE0', 'DIV_FRAC_START3_MODE0', 'CMN_CONFIG', 'INTEGLOOP_GAIN0_MODE0',
                  'INTEGLOOP_GAIN1_MODE0', 'VCO_TUNE_MAP', 'LOCK_CMP1_MODE0', 'LOCK_CMP2_MODE0', 'BG_TIMER', 'CORECLK_DIV_MODE0',
                  'VCO_TUNE_CTRL', 'BIAS_EN_CLKBUFLR_EN', 'CORE_CLK_EN', 'VCO_TUNE1_MODE0', 'VCO_TUNE2_MODE0',
                  'BIN_VCOCAL_CMP_CODE1_MODE0', 'BIN_VCOCAL_CMP_CODE2_MODE0', 'SSC_EN_CENTER', 'SSC_ADJ_PER1', 'SSC_PER1', 'SSC_PER2',
                  'SSC_STEP_SIZE1_MODE0', 'SSC_STEP_SIZE2_MODE0', 'RESETSM_CNTRL', 'C_READY_STATUS', 'CMN_STATUS', 'CLK_FWD_CONFIG_1']
EDP_COM_ALIASES = {'CMN_CONFIG_1': 'CMN_CONFIG', 'HSCLK_SEL_1': 'HSCLK_SEL', 'PLL_CORE_CLK_DIV_MODE0': 'CORECLK_DIV_MODE0',
                   'PLL_BIAS_EN_CLK_BUFLR_EN': 'BIAS_EN_CLKBUFLR_EN'}
EDP_COM_PREFIXES = [('QSERDES_V4_COM_', 'kEdpComV4'), ('QSERDES_V6_COM_', 'kEdpComV6'), ('DP_QSERDES_V8_COM_', 'kEdpComV8')]


def dp_phy_sections():
    """{title: [table rows as cell lists]} and {title: prose lines} of DisplayMdpDpu.DpPhy.md, by ## and ### heading."""
    path = os.path.join(DOCS, 'DisplayMdpDpu.DpPhy.md')
    rows, prose = {}, {}
    title = None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('#'):
            title = line.lstrip('#').strip()
            rows.setdefault(title, [])
            prose.setdefault(title, [])
            continue
        if title is None:
            continue
        if line.startswith('|'):
            if line.startswith('|---'):
                continue
            rows[title].append([c.strip() for c in line.strip().strip('|').split('|')])
        elif line.strip():
            prose[title].append(line.strip())
    return rows, prose


def hex_cell(text, what):
    m = re.fullmatch(r'0x([0-9a-fA-F]+)|([0-9]+)', text.strip())
    if not m:
        fail('DpPhy: %s: %r is not a number' % (what, text))
    return int(m.group(1), 16) if m.group(1) else int(m.group(2))


def generate_dp_phy():
    rows, prose = dp_phy_sections()
    out = [LICENSE, '',
           '// The DP and eDP PHY tables of docs/Hardware/Qualcomm/DisplayMdpDpu.DpPhy.md (configurations, QMP register layouts, init',
           '// tables, swing and pre-emphasis tables, eDP arrays, sub-block and register offsets). Generated by generate_tables.py beside',
           '// this file; do not edit. Included by QcomDisplayDpPhy.cpp and QcomDisplayEdpPhy.cpp.',
           '#pragma once', '#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyTables.hpp"', '',
           'namespace hardware::qcom_display::dp_phy_data {', '']
    count = 0

    def table_of(title):
        if title not in rows or len(rows[title]) < 2:
            fail('DpPhy: no table %r' % title)
        return rows[title][1:]

    # --- init tables (section 3)
    init_tables = [t for t in rows if re.fullmatch(r'qmp_v\w+_dp_\w*tbl\w*', t)]
    out.append('// --- QMP DP init tables (section 3): {offset, value, lanes}')
    for t in init_tables:
        entries = []
        for cells in table_of(t):
            if len(cells) != 4:
                fail('DpPhy: %s: row %r' % (t, cells))
            lanes = 0xff if cells[3] == 'all' else hex_cell(cells[3], t)
            if lanes not in (1, 2, 0xff):
                fail('DpPhy: %s: lane mask %r' % (t, cells[3]))
            entries.append('{0x%03x, 0x%02x, 0x%02x}' % (hex_cell(cells[1], t), hex_cell(cells[2], t), lanes))
            count += 1
        out.append('inline constexpr DpPhyInitEntry k%s[] = {%s};' % (pascal(t), ', '.join(entries)))
    out.append('')

    # --- swing / pre-emphasis tables (sections 4 and 5)
    swing_tables = [t for t in rows if rows[t] and rows[t][0][:1] == ['swing \\ pre-emphasis']]
    out.append('// --- swing and pre-emphasis tables (sections 4, 5): [voltage swing level][pre-emphasis level], 0xff unsupported')
    for t in swing_tables:
        body = table_of(t)
        if len(body) != 4 or any(len(r) != 5 or r[0] != str(i) for i, r in enumerate(body)):
            fail('DpPhy: swing table %s is not 4 x 4' % t)
        levels = ['{%s}' % ', '.join('0x%02x' % hex_cell(c, t) for c in r[1:]) for r in body]
        out.append('inline constexpr DpPhySwingTable k%s = {{%s}};' % (pascal(t), ', '.join(levels)))
        count += 16
    out.append('')

    # --- QMP register layouts (section 2)
    out.append('// --- QMP register layouts (section 2), fields as QmpDpLayout')
    layouts = [t for t in rows if t.endswith('_regs_layout')]
    for t in layouts:
        found = {}
        for cells in table_of(t):
            found[cells[0]] = hex_cell(cells[2], t)
        values = []
        for index, _ in QMP_LAYOUT_FIELDS:
            if index not in found and index not in QMP_OPTIONAL:
                fail('DpPhy: %s has no %s' % (t, index))
            values.append('0x%03x' % found.get(index, 0))
        values.append('true' if 'QPHY_TX_TX_POL_INV' in found else 'false')
        values.append('true' if 'QPHY_DP_AON_TOGGLE_ENABLE' in found else 'false')
        out.append('inline constexpr QmpDpLayout k%s = {%s};' % (pascal(t), ', '.join(values)))
        count += len(found)
    out.append('')

    # --- sub-block offsets (6.1)
    out.append('// --- QMP combo PHY sub-block offsets inside the PHY region (6.1): com, USB TX A/B, DP serdes, DP TX A/B, DP_PHY')
    offsets_by_soc = {}
    offset_sets = []
    for cells in table_of('6.1 QMP combo PHY: sub-block offsets inside the PHY\'s register region'):
        name, com, usb_tx, serdes, dp_tx, dp_phy, used = cells
        com_value = hex_cell(re.match(r'0x[0-9a-f]+', com).group(0), name)
        usb = [hex_cell(v, name) for v in usb_tx.split('/')]
        has_dp_tx = not dp_tx.startswith('none')
        dp = [hex_cell(v, name) for v in dp_tx.split('/')] if has_dp_tx else usb
        symbol = 'kQmpOffsets' + pascal(name.replace(' ', '_'))
        offset_sets.append(symbol)
        out.append('inline constexpr QmpDpOffsets %s = {0x%04x, {0x%04x, 0x%04x}, 0x%04x, {0x%04x, 0x%04x}, 0x%04x, %s};' % (
            symbol, com_value, usb[0], usb[1], hex_cell(serdes, name), dp[0], dp[1], hex_cell(dp_phy, name),
            'true' if has_dp_tx else 'false'))
        for soc in re.findall(r'[a-z][a-z0-9]+', re.sub(r'\(no DP support in Linux\)', '', used.replace('also', ''))):
            offsets_by_soc[soc] = symbol
        count += 7
    out.append('')

    # --- DP_PHY registers per version (6.2)
    out.append('// --- QMP DP_PHY registers by version (6.2); "(V4)" entries take the V4 offset, absent ones are 0')
    body = table_of('6.2 QMP DP_PHY registers')
    header = rows['6.2 QMP DP_PHY registers'][0][1:]
    for column, version in enumerate(header):
        fields = []
        for cells in body:
            value = cells[column + 1]
            if value == '(V4)':
                value = cells[header.index('V4') + 1]
            fields.append((cells[0], 0 if value == '-' else hex_cell(value, '6.2 ' + cells[0])))
        out.append('namespace qmp_dp_phy_%s {' % version.lower())
        for name, value in fields:
            out.append('inline constexpr uint32_t k%s = 0x%03x;' % (pascal(name), value))
            count += 1
        out.append('}  // namespace qmp_dp_phy_%s' % version.lower())
    v8_extra = ' '.join(prose['6.2 QMP DP_PHY registers'])
    m = re.search(r'Common to every version: (.*?) \(4 bytes apart\)', v8_extra)
    if not m:
        fail('DpPhy 6.2: the common registers are missing')
    out.append('namespace qmp_dp_phy {')
    for name, value in re.findall(r'([A-Z][A-Z0-9_.]+) (0x[0-9a-f]+)', m.group(1)):
        name = {'REVISION_ID0..3': 'REVISION_ID0', 'AUX_CFG0..9': 'AUX_CFG_BASE'}.get(name, name)
        out.append('inline constexpr uint32_t k%s = %s;' % (pascal(name), value))
        count += 1
    out.append('}  // namespace qmp_dp_phy')
    m = re.search(r'V8 adds (.*?)\(one of the two', v8_extra)
    if not m:
        fail('DpPhy 6.2: the V8 additions are missing')
    out.append('namespace qmp_dp_phy_v8 {')
    pairs = re.findall(r'([A-Z][A-Z0-9_]+)(?: and ([A-Z][A-Z0-9_]+))?(?: both)? (0x[0-9a-f]+)', m.group(1))
    for first, second, value in pairs:
        for name in (first, second):
            if name:
                out.append('inline constexpr uint32_t k%s = %s;' % (pascal(name), value))
                count += 1
    m = re.search(r'LN0_DRV_LVL (0x[0-9a-f]+) and LN1_DRV_LVL (0x[0-9a-f]+)', v8_extra)
    if not m:
        fail('DpPhy 6.2: LN0/LN1_DRV_LVL missing')
    out += ['inline constexpr uint32_t kLn0DrvLvl = %s;' % m.group(1), 'inline constexpr uint32_t kLn1DrvLvl = %s;' % m.group(2),
            '}  // namespace qmp_dp_phy_v8', '']
    count += 2

    # --- DP_COM block (6.3): offsets and bit numbers
    out.append('// --- QMP DP_COM block (6.3): register offsets from COM, then each bit as k<Register><Bit> = its bit number')
    out.append('namespace qmp_dp_com {')
    for cells in table_of('6.3 QMP DP_COM block (shared USB/DP control, offsets from COM)'):
        offset, register, bits = cells
        out.append('inline constexpr uint32_t k%s = %s;' % (pascal(register), offset))
        count += 1
        for bit, number in re.findall(r'([A-Z][A-Z0-9_]+) (\d+)', bits):
            out.append('inline constexpr uint32_t k%s%s = 1u << %s;' % (pascal(register), pascal(bit), number))
            count += 1
    out += ['}  // namespace qmp_dp_com', '']

    # --- QMP combo configurations (section 1)
    out.append('// --- QMP USB/DP combo PHY configurations (section 1)')
    combo = []
    ops = {'qmp_v3_dp_aux_init': 'QmpAuxInit::V3', 'qmp_v4_dp_aux_init': 'QmpAuxInit::V4', 'qmp_v8_dp_aux_init': 'QmpAuxInit::V8',
           'qmp_v3_configure_dp_tx': 'QmpConfigureTx::V3', 'qmp_v4_configure_dp_tx': 'QmpConfigureTx::V4',
           'qmp_v3_configure_dp_phy': 'QmpConfigurePhy::V3', 'qmp_v4_configure_dp_phy': 'QmpConfigurePhy::V4',
           'qmp_v8_configure_dp_phy': 'QmpConfigurePhy::V8',
           '-': 'QmpDpClocks::V3', 'qmp_v3_configure_dp_clocks': 'QmpDpClocks::V3', 'qmp_v8_configure_dp_clocks': 'QmpDpClocks::V8'}

    def op(text, what):
        if text not in ops:
            fail('DpPhy: %s: unknown operation %r' % (what, text))
        return ops[text]

    def ref_table(name, what):
        if name not in init_tables:
            fail('DpPhy: %s: no init table %s' % (what, name))
        return 'ArrayView<const DpPhyInitEntry>(k%s)' % pascal(name)

    def ref_swing(name, what):
        if name not in swing_tables:
            fail('DpPhy: %s: no swing table %s' % (what, name))
        return '&k' + pascal(name)

    for cells in table_of('1. QMP USB/DP combo PHY: configurations'):
        if len(cells) != 13:
            fail('DpPhy section 1: row %r' % cells)
        compat, config, serdes, rate_tables, tx, swing, pre, aux, ctx, cphy, clocks, calibrate, layout = cells
        compat = compat.strip('`')
        soc = re.match(r'qcom,([a-z0-9]+)-', compat).group(1)
        if soc not in offsets_by_soc:
            fail('DpPhy: no sub-block offsets for %s' % compat)
        rates = [r.strip() for r in rate_tables.split('/')]
        swings = [s.strip() for s in swing.split('/')]
        pres = [s.strip() for s in pre.split('/')]
        if len(rates) != 4 or len(swings) != 2 or len(pres) != 2 or layout not in layouts:
            fail('DpPhy section 1: row %r' % cells)
        combo.append('{"%s", "%s", %s, {%s}, %s, {%s}, {%s}, %s, %s, %s, %s, %s, &k%s, &%s}' % (
            compat, config, ref_table(serdes, compat), ', '.join(ref_table(r, compat) for r in rates), ref_table(tx, compat),
            ', '.join(ref_swing(s, compat) for s in swings), ', '.join(ref_swing(s, compat) for s in pres), op(aux, compat),
            op(ctx, compat), op(cphy, compat), op(clocks, compat),
            {'qmp_v3_calibrate_dp_phy': 'true', '-': 'false'}[calibrate], pascal(layout), offsets_by_soc[soc]))
        count += 1
    out += ['inline constexpr QmpComboConfig kQmpComboConfigs[] = {', '    ' + ',\n    '.join(combo), '};', '']

    # --- eDP/DP PHY (section 5)
    out.append('// --- eDP/DP PHY (section 5): AUX_CFG0..12 and VCO divider arrays, swing sets, configurations')
    arrays = {}
    section5 = rows['5. eDP/DP PHY (`phy-qcom-edp.c`)']
    configs, sets = [], {}
    part = None
    for cells in section5:
        if cells[0] in ('Compatible', 'Set', 'Array'):
            part = cells[0]
            continue
        if part == 'Array':
            values = [hex_cell(v, cells[0]) for v in cells[1].split(',')]
            want = 13 if '_aux_cfg_' in cells[0] else 4
            if len(values) != want:
                fail('DpPhy: %s has %d values' % (cells[0], len(values)))
            arrays[cells[0]] = values
            out.append('inline constexpr uint8_t k%s[] = {%s};' % (pascal(cells[0]), ', '.join('0x%02x' % v for v in values)))
            count += len(values)
        elif part == 'Set':
            sets[cells[0]] = cells[1:]
        elif part == 'Compatible':
            configs.append(cells)
    for name, tables in sets.items():
        if len(tables) != 4:
            fail('DpPhy: swing set %s' % name)
        out.append('inline constexpr EdpSwingSet k%s = {{%s, %s}, {%s, %s}};' % (
            pascal(name), ref_swing(tables[0], name), ref_swing(tables[1], name), ref_swing(tables[2], name), ref_swing(tables[3], name)))
    edp = []
    for cells in configs:
        if len(cells) != 8:
            fail('DpPhy section 5: row %r' % cells)
        compat, config, mode, aux, vco, dp_set, edp_set, version = cells
        m = re.fullmatch(r'qcom_edp_phy_ops_v(\d+)', version)
        if not m or m.group(1) not in ('3', '4', '6', '8') or aux not in arrays or vco not in arrays or dp_set not in sets or edp_set not in sets:
            fail('DpPhy section 5: row %r' % cells)
        edp.append('{"%s", "%s", %s, ArrayView<const uint8_t>(k%s), ArrayView<const uint8_t>(k%s), &k%s, &k%s, EdpPhyVersion::V%s}' % (
            compat.strip('`'), config, {'true': 'true', 'false': 'false'}[mode], pascal(aux), pascal(vco), pascal(dp_set),
            pascal(edp_set), m.group(1)))
        count += 1
    out += ['inline constexpr EdpPhyConfig kEdpPhyConfigs[] = {', '    ' + ',\n    '.join(edp), '};', '']

    # --- eDP PHY registers (6.4)
    text = ' '.join(prose['6.4 eDP/DP PHY (`phy-qcom-edp.c`): regions and registers'])
    m = re.search(r'DP_PHY: (.*?)Note that', text)
    n = re.search(r'TX0 and TX1: (.*?)PLL \(COM\)', text)
    if not m or not n:
        fail('DpPhy 6.4: the DP_PHY or TX register lists are missing')
    out.append('// --- eDP PHY DP_PHY and TX registers (6.4)')
    for namespace, listing in (('edp_dp_phy', m.group(1)), ('edp_tx', n.group(1))):
        out.append('namespace %s {' % namespace)
        for name, value in re.findall(r'([A-Z][A-Z0-9_]+(?:\(n\))?) (?:`)?(0x[0-9a-f]+)', listing):
            if name.endswith('(n)'):
                name = name[:-3] + '_BASE'
            out.append('inline constexpr uint32_t k%s = %s;' % (pascal(name), value))
            count += 1
        out.append('}  // namespace %s' % namespace)
    out.append('')
    com = {}
    for cells in table_of('6.4 eDP/DP PHY (`phy-qcom-edp.c`): regions and registers'):
        com[cells[0].strip('`')] = hex_cell(cells[1], cells[0])
    if len(com) < 100:
        fail('DpPhy 6.4: only %d COM registers' % len(com))
    out.append('// --- eDP PHY COM (PLL) registers per register set (6.4); 0xffff: the set has no such register')
    for prefix, symbol in EDP_COM_PREFIXES:
        values = {}
        for name, offset in com.items():
            if name.startswith(prefix):
                role = name[len(prefix):]
                role = EDP_COM_ALIASES.get(role, role)
                if role not in EDP_COM_FIELDS:
                    fail('DpPhy 6.4: %s has no role' % name)
                if role in values:
                    fail('DpPhy 6.4: %s twice' % role)
                values[role] = offset
        out.append('inline constexpr EdpComRegs %s = {%s};' % (symbol, ', '.join('0x%03x' % values.get(f, 0xffff) for f in EDP_COM_FIELDS)))
        count += len(values)
    out += ['', '}  // namespace hardware::qcom_display::dp_phy_data', '']
    write('QcomDisplayDpPhyData.hpp', out)
    return count


# ------------------------------------------------------------------------------------------------------------------------------------
# HDMI PLL tables (DisplayMdpDpu.HdmiPll.md)

def mhz_to_hz(text, what):
    m = re.fullmatch(r'(\d+)(?:\.(\d+))?', text)
    if not m:
        fail('HdmiPll: bad rate %r in %s' % (text, what))
    frac = (m.group(2) or '').ljust(6, '0')
    if len(frac) > 6:
        fail('HdmiPll: rate %r in %s is finer than 1 Hz' % (text, what))
    return int(m.group(1)) * 1000000 + int(frac)


def generate_hdmi_pll():
    """Section 1 (8960 PLL rate lists) and section 2 (28 nm HPM offsets and fixed VCO lists)."""
    path = os.path.join(DOCS, 'DisplayMdpDpu.HdmiPll.md')
    section = None
    heading = None
    rates_8960 = []        # (rate_hz, expected count, {index: (register, value)})
    offsets_28 = {}        # register -> offset
    vcos_28 = []           # (vco_hz, [(index, block, register, value)])
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('## '):
            section = line[3:].split('.')[0].strip()
            heading = None
            continue
        if line.startswith('### '):
            heading = line[4:].strip()
            if section == '1':
                m = re.fullmatch(r'([\d.]+) MHz \((\d+) writes\)', heading)
                if not m:
                    fail('HdmiPll 1: bad heading %r' % heading)
                rates_8960.append((mhz_to_hz(m.group(1), heading), int(m.group(2)), {}))
            elif section == '2':
                m = re.fullmatch(r'VCO ([\d.]+) MHz', heading)
                if not m:
                    fail('HdmiPll 2: bad heading %r' % heading)
                vcos_28.append((mhz_to_hz(m.group(1), heading), []))
            continue
        if not line.startswith('|') or line.startswith('|---') or line.startswith('| #') or line.startswith('| Register |'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        if section == '1' and heading is not None:
            if len(cells) != 3:
                fail('HdmiPll 1: bad row %r' % line)
            index, register, value = int(cells[0]), cells[1], hex_cell(cells[2], cells[1])
            rows = rates_8960[-1][2]
            if index in rows and rows[index] != (register, value):
                fail('HdmiPll 1: %s row %d given twice with different contents' % (heading, index))
            rows[index] = (register, value)   # a row repeated with the same contents is one write
        elif section == '2' and heading is None:
            if len(cells) != 2:
                fail('HdmiPll 2: bad offset row %r' % line)
            offsets_28[cells[0]] = hex_cell(cells[1], cells[0])
        elif section == '2':
            if len(cells) != 4:
                fail('HdmiPll 2: bad row %r' % line)
            index = int(cells[0])
            steps = vcos_28[-1][1]
            if index != len(steps):
                fail('HdmiPll 2: %s row %d out of order' % (heading, index))
            if cells[2] == 'wait':
                m = re.fullmatch(r'(\d+) us', cells[3])
                if not m or cells[1]:
                    fail('HdmiPll 2: bad wait %r' % line)
                steps.append(('Wait', 0, int(m.group(1))))
            else:
                if cells[1] not in ('PHY', 'PLL') or cells[2] not in offsets_28:
                    fail('HdmiPll 2: unknown register %r' % line)
                is_pll = cells[2].startswith('HDMI_UNI_PLL_')
                if is_pll != (cells[1] == 'PLL'):
                    fail('HdmiPll 2: %s is in the wrong block' % cells[2])
                steps.append(('Pll' if is_pll else 'Phy', offsets_28[cells[2]], hex_cell(cells[3], cells[2])))
    if len(rates_8960) != 9 or len(vcos_28) != 8 or len(offsets_28) < 50:
        fail('HdmiPll: expected 9 8960 rates, 8 VCO lists and the offset table')
    out = [LICENSE, '',
           '// The tables of docs/Hardware/Qualcomm/DisplayMdpDpu.HdmiPll.md: the 8960 PLL rate lists (section 1) and the 28 nm HPM',
           '// register offsets and fixed VCO lists (section 2). Generated by generate_tables.py beside this file; do not edit.',
           '#pragma once', '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"', '',
           'namespace hardware::qcom_display::hdmi_pll_data {', '',
           'struct Pll8960Write {', '  uint8_t offset;   // in HDMI_8960_PHY_PLL', '  uint8_t value;', '};',
           'struct Pll8960Rate {', '  uint32_t rate_hz;', '  uint8_t first, count;   // into kPll8960Writes', '};', '',
           '// --- section 1, in the document\'s order (highest rate first)', 'inline constexpr Pll8960Write kPll8960Writes[] = {']
    rate_lines = []
    first = 0
    count = 0
    for rate, expected, rows in rates_8960:
        if sorted(rows) != list(range(expected)):
            fail('HdmiPll 1: %d Hz has rows %s, the heading says %d writes' % (rate, sorted(rows), expected))
        for i in range(expected):
            register, value = rows[i]
            out.append('    {hdmi_reg::hdmi_8960_phy_pll::k%s, 0x%02x},' % (pascal(register), value))
        rate_lines.append('    {%d, %d, %d},' % (rate, first, expected))
        first += expected
        count += expected
    if [r for r, _, _ in rates_8960] != sorted((r for r, _, _ in rates_8960), reverse=True):
        fail('HdmiPll 1: the rates are not in descending order')
    out += ['};', 'inline constexpr Pll8960Rate kPll8960Rates[] = {'] + rate_lines + ['};', '']
    out += ['// --- section 2: register offsets (PHY registers from the HDMI PHY base, UNI_PLL registers from the PLL base)',
            'namespace hpm28 {']
    for name, offset in offsets_28.items():
        out.append('inline constexpr uint32_t k%s = 0x%03x;' % (pascal(name), offset))
        count += 1
    out += ['}  // namespace hpm28', '',
            'enum class Hpm28Target : uint8_t { Phy, Pll, Wait };',
            'struct Hpm28Step {', '  Hpm28Target target;', '  uint8_t offset;', '  uint16_t value;   // the register value, or the wait in microseconds', '};',
            'struct Hpm28Vco {', '  uint64_t vco_hz;', '  uint16_t first;', '  uint8_t count;   // into kHpm28Steps', '};', '',
            '// --- section 2: the fixed lists per VCO rate, in the document\'s order',
            'inline constexpr Hpm28Step kHpm28Steps[] = {']
    vco_lines = []
    first = 0
    for vco, steps in vcos_28:
        for target, offset, value in steps:
            out.append('    {Hpm28Target::%s, 0x%02x, 0x%x},' % (target, offset, value))
        vco_lines.append('    {%d, %d, %d},' % (vco, first, len(steps)))
        first += len(steps)
        count += len(steps)
    out += ['};', 'inline constexpr Hpm28Vco kHpm28Vcos[] = {'] + vco_lines + ['};', '',
            '}  // namespace hardware::qcom_display::hdmi_pll_data', '']
    write('QcomDisplayHdmiPllData.hpp', out)
    return count


MDP5_PIPES = {'SSPP_VIG0': 1, 'SSPP_VIG1': 2, 'SSPP_VIG2': 3, 'SSPP_RGB0': 4, 'SSPP_RGB1': 5, 'SSPP_RGB2': 6, 'SSPP_DMA0': 7,
              'SSPP_DMA1': 8, 'SSPP_VIG3': 9, 'SSPP_RGB3': 10, 'SSPP_CURSOR0': 11, 'SSPP_CURSOR1': 12}
MDP5_CAPS = {'MDP_CAP_SMP': 'kMdp5CapSmp', 'MDP_CAP_DSC': 'kMdp5CapDsc', 'MDP_CAP_CDM': 'kMdp5CapCdm',
             'MDP_CAP_SRC_SPLIT': 'kMdp5CapSrcSplit'}
MDP5_PIPE_CAPS = {'MDP_PIPE_CAP_HFLIP': 'kMdp5PipeHflip', 'MDP_PIPE_CAP_VFLIP': 'kMdp5PipeVflip', 'MDP_PIPE_CAP_SCALE': 'kMdp5PipeScale',
                  'MDP_PIPE_CAP_CSC': 'kMdp5PipeCsc', 'MDP_PIPE_CAP_DECIMATION': 'kMdp5PipeDecimation',
                  'MDP_PIPE_CAP_SW_PIX_EXT': 'kMdp5PipeSwPixExt', 'MDP_PIPE_CAP_CURSOR': 'kMdp5PipeCursor'}
MDP5_LM_CAPS = {'MDP_LM_CAP_DISPLAY': 'kMdp5LmDisplay', 'MDP_LM_CAP_WB': 'kMdp5LmWb', 'MDP_LM_CAP_PAIR': 'kMdp5LmPair'}
MDP5_INTF_TYPES = {'INTF_DISABLED': 'kIntfDisabled', 'INTF_DSI': 'kIntfDsi', 'INTF_HDMI': 'kIntfHdmi', 'INTF_eDP': 'kIntfEdp',
                   'INTF_LCDC': 'kIntfLcdc', 'INTF_WB': 'kIntfWb', 'INTF_VIRTUAL': 'kIntfVirtual'}
# Rows of the companion whose count names more instances than it lists bases for; the bases (and instances) listed are used.
MDP5_COUNT_QUIRKS = {('msm8x53', 'lm'): (3, 2)}
MDP5_LIMITS = {'ctl': 6, 'pipe_vig': 4, 'pipe_rgb': 4, 'pipe_dma': 2, 'pipe_cursor': 2, 'lm': 6, 'dspp': 4, 'ad': 3, 'pp': 4,
               'cdm': 1, 'dsc': 2, 'intf': 5}


def mdp5_flags(text, table, what):
    names = [t.strip() for t in text.split('/')]
    out = []
    for name in names:
        if name == '0':
            continue
        if name not in table:
            fail('%s: unknown flag %r' % (what, name))
        out.append(table[name])
    return ' | '.join(out) if out else '0'


def generate_mdp5_catalog():
    """Every configuration of DisplayMdpDpu.Mdp5Catalog.md and its revision table."""
    path = os.path.join(DOCS, 'DisplayMdpDpu.Mdp5Catalog.md')
    revisions = {}      # config name -> minor
    configs = []        # (name, minor, {field: value})
    current = None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        m = re.match(r'^## (\w+)_config \(minor (\d+)\)$', line)
        if m:
            current = (m.group(1), int(m.group(2)), {})
            configs.append(current)
            continue
        if line.startswith('## '):
            current = None
            continue
        if not line.startswith('|') or line.startswith('|---') or line.startswith('| Field') or line.startswith('| MDP_HW'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        if len(cells) != 2:
            fail('Mdp5Catalog: bad row %r' % line)
        if current is None:
            m = re.fullmatch(r'(\w+)_config', cells[1])
            if not m:
                fail('Mdp5Catalog: bad revision row %r' % line)
            revisions[m.group(1)] = int(cells[0])
            continue
        if cells[0] in current[2]:
            fail('Mdp5Catalog %s: %s twice' % (current[0], cells[0]))
        current[2][cells[0]] = cells[1]
    if sorted(revisions.items()) != sorted((n, mi) for n, mi, _ in configs):
        fail('Mdp5Catalog: the revision table and the sections differ')

    def bases(fields, block, what):
        count = int(fields.get(block + '.count', '0'), 0)
        text = fields.get(block + '.base', '')
        values = [int(v, 16) for v in text.split(',')] if text else []
        if MDP5_COUNT_QUIRKS.get((what.split()[-1], block)) == (count, len(values)):
            count = len(values)
        if block != 'intf' and len(values) != count:
            fail('%s: %s.count %d but %d bases' % (what, block, count, len(values)))
        if len(values) > MDP5_LIMITS[block]:
            fail('%s: %s has %d instances, the struct holds %d' % (what, block, len(values), MDP5_LIMITS[block]))
        return values

    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/Qualcomm/DisplayMdpDpu.Mdp5Catalog.md. Do not edit.',
           '#pragma once',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Catalog.hpp"', '',
           'namespace hardware::qcom_display::mdp5_data {', '',
           'using namespace mdp5_caps;',
           'using namespace mdp_reg::mdp5_intf_type;', '']
    count = 0
    names = []
    for name, minor, f in configs:
        what = 'Mdp5Catalog %s' % name
        known = set()
        def take(key):
            known.add(key)
            return f.get(key)
        ident = 'k' + pascal(name)
        names.append(ident)
        o = ['inline constexpr Mdp5Config %s = {' % ident]
        if take('name') != '"%s"' % name:
            fail('%s: name %r' % (what, f.get('name')))
        if take('mdp.count') != '1':
            fail('%s: mdp.count must be 1' % what)
        mdp_base = int(take('mdp.base') or '0', 16)
        o.append('    .minor = %d, .name = "%s", .caps = %s, .mdp_base = 0x%x,' % (minor, name, mdp5_flags(take('mdp.caps'), MDP5_CAPS, what), mdp_base))
        # SMP
        mmb_count = int(take('smp.mmb_count') or '0')
        mmb_size = int(take('smp.mmb_size') or '0')
        if 'MDP_CAP_SMP' in f.get('mdp.caps', '') and (mmb_count == 0 or mmb_size == 0):
            fail('%s: MDP_CAP_SMP without a pool' % what)
        if mmb_count > 64:
            fail('%s: %d MMBs, the bitmap holds 64' % (what, mmb_count))
        clients = [0] * 13
        reserved = [0] * 32
        reserved_state = 0
        for key in list(f):
            m = re.fullmatch(r'smp\.clients\[(\w+)\]', key)
            if m:
                if m.group(1) not in MDP5_PIPES:
                    fail('%s: unknown pipe %s' % (what, m.group(1)))
                clients[MDP5_PIPES[m.group(1)]] = int(take(key), 0)
                continue
            m = re.fullmatch(r'smp\.reserved\[(\d+)\]', key)
            if m:
                client = int(m.group(1))
                if client >= len(reserved):
                    fail('%s: reserved client %d out of range' % (what, client))
                reserved[client] = int(take(key), 0)
                continue
            if re.fullmatch(r'smp\[\d+\]', key):
                g = re.fullmatch(r'\.reserved_state\[0\] = GENMASK\((\d+), (\d+)\)', take(key))
                if not g:
                    fail('%s: bad %s %r' % (what, key, f[key]))
                hi, lo = int(g.group(1)), int(g.group(2))
                reserved_state = ((1 << (hi + 1)) - 1) & ~((1 << lo) - 1)
        # The blocks of the reserved clients are among the reserved_state blocks (both totals are equal in the companion).
        if bin(reserved_state).count('1') > mmb_count or sum(reserved) > bin(reserved_state).count('1'):
            fail('%s: more MMBs reserved than the pool has' % what)
        o.append('    .smp = {.mmb_count = %d, .mmb_size = %d, .reserved_state = 0x%xull,' % (mmb_count, mmb_size, reserved_state))
        o.append('            .clients = {%s},' % ', '.join(str(c) for c in clients))
        o.append('            .reserved = {%s}},' % ', '.join(str(c) for c in reserved))
        # blocks
        def block(key, extra=''):
            values = bases(f, key, what)
            known.update({key + '.count', key + '.base'})
            return '{.count = %d, .base = {%s}%s}' % (len(values), ', '.join('0x%05x' % v for v in values), extra)
        mask = int(take('ctl.flush_hw_mask'), 16)
        o.append('    .ctl = %s,' % block('ctl', ', .flush_hw_mask = 0x%08x' % mask))
        for pipe in ('vig', 'rgb', 'dma', 'cursor'):
            key = 'pipe_' + pipe
            caps = take(key + '.caps')
            extra = ', .caps = %s' % (mdp5_flags(caps, MDP5_PIPE_CAPS, what) if caps else '0')
            o.append('    .pipe_%s = %s,' % (pipe, block(key, extra)))
        lm_count = len(bases(f, 'lm', what))
        instances = []
        for i in range(lm_count):
            st = parse_struct(take('lm.instances[%d]' % i) or '')
            if not isinstance(st, dict) or not 0 <= int(st['id']) < 6:
                fail('%s: lm.instances[%d] %r' % (what, i, f.get('lm.instances[%d]' % i)))
            instances.append('{%d, %d, %d, %s}' % (int(st['id']), int(st['pp']), int(st['dspp']), mdp5_flags(st['caps'], MDP5_LM_CAPS, what)))
        lm_extra = ', .instances = {%s}, .nb_stages = %d, .max_width = %d, .max_height = %d' % (
            ', '.join(instances), int(take('lm.nb_stages')), int(take('lm.max_width'), 0), int(take('lm.max_height'), 0))
        o.append('    .lm = %s,' % block('lm', lm_extra))
        for key in ('dspp', 'ad', 'pp', 'cdm', 'dsc'):
            o.append('    .%s = %s,' % (key, block(key)))
        intf_bases = bases(f, 'intf', what)
        known.add('intf.base')
        connects = []
        for i in range(len(intf_bases)):
            c = take('intf.connect[%d]' % i) or 'INTF_DISABLED'
            if c not in MDP5_INTF_TYPES:
                fail('%s: intf.connect[%d] %r' % (what, i, c))
            if intf_bases[i] == 0 and c != 'INTF_DISABLED':
                fail('%s: INTF%d base 0x%x with %s' % (what, i, intf_bases[i], c))
            connects.append(MDP5_INTF_TYPES[c])
        o.append('    .intf = {.count = %d, .base = {%s}, .connect = {%s}},' % (
            len(intf_bases), ', '.join('0x%05x' % v for v in intf_bases), ', '.join(connects)))
        perf = [take('perf.%s_inefficiency' % k) for k in ('ab', 'ib', 'clk')]
        perf = [int(v) if v else 0 for v in perf]
        o.append('    .perf = {%d, %d, %d},' % tuple(perf))
        o.append('    .max_clk = %d,' % int(take('max_clk')))
        o.append('};')
        unknown = set(f) - known
        if unknown:
            fail('%s: fields not taken: %s' % (what, sorted(unknown)))
        out += o
        count += 1
    out += ['', '// The revision table: MDP_HW_VERSION minor -> configuration.',
            'inline constexpr const Mdp5Config* kConfigs[] = {%s};' % ', '.join('&' + n for n in names), '',
            '}  // namespace hardware::qcom_display::mdp5_data', '']
    write('QcomDisplayMdp5CatalogData.hpp', out)
    return count


def write(name, lines):
    with open(os.path.join(HERE, name), 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines))


if __name__ == '__main__':
    registers = generate_dpu_registers()
    dp = generate_dp_registers()
    dsi = generate_dsi_registers()
    hdmi = generate_hdmi_edp_registers()
    mdp = generate_mdp4_mdp5_registers()
    catalogs = generate_catalog()
    formats = generate_formats()
    dp_phy = generate_dp_phy()
    hdmi_pll = generate_hdmi_pll()
    mdp5 = generate_mdp5_catalog()
    print('generate_tables.py: %d DPU register constants, %d DP, %d DSI, %d HDMI/eDP, %d MDP4/MDP5 constants, %d catalog entries, '
          '%d pixel formats, %d DP/eDP PHY values, %d HDMI PLL values, %d MDP5 configurations' % (registers, dp, dsi, hdmi, mdp, catalogs, formats, dp_phy, hdmi_pll, mdp5))
