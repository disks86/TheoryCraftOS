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
# Writes the generated headers of the IntelEu unit from the companion tables of docs/Hardware/Intel/ExecutionUnitIsa.md:
#   IntelEuFieldTables.hpp       <- ExecutionUnitIsa.Encoding.md   (bit positions of every field of every encoding family)
#   IntelEuOpcodeTables.hpp      <- ExecutionUnitIsa.Opcodes.md    (opcode numbers, every enumeration, the sampler payload table)
#   IntelEuCompactionTables.hpp  <- ExecutionUnitIsa.Compaction.md (every compaction index table and the key it is built from)
#   IntelEuMediaTables.hpp       <- ExecutionUnitIsa.Media.md 2.3/2.4 (AVC loop-filter response and record), ExecutionUnitIsa.Vme.md
#   IntelEuPayloadTables.hpp     <- ExecutionUnitIsa.md 11.12.9 (the Gen4/Gen5 fragment IZ table)
# Run from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/generate_tables.py
# Change the document, run this again; never edit the generated files.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Intel')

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
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as f:
        return f.read().splitlines()


def pascal(name):
    """HW_OPCODE -> HwOpcode, 3SRC_SRC0_REG_NR -> ThreeSrcSrc0RegNr, src1_da16_swiz_w -> Src1Da16SwizW."""
    parts = [p for p in re.split(r'[_\s]+', name) if p]
    out = []
    for p in parts:
        if p.lower() == '3src':
            out.append('ThreeSrc')
        else:
            out.append(p[:1].upper() + p[1:].lower())
    text = ''.join(out)
    if not re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', text):
        fail('bad identifier from %r' % name)
    return text


def parse_ranges(text):
    """'33:31, 23:12, 10:9, 34, 8' -> [(33, 31), (23, 12), (10, 9), (34, 34), (8, 8)], most significant first."""
    ranges = []
    for token in re.findall(r'\d+(?::\d+)?', text):
        if ':' in token:
            hi, lo = (int(x) for x in token.split(':'))
        else:
            hi = lo = int(token)
        if hi < lo or hi > 127:
            fail('bad bit range %r' % token)
        ranges.append((hi, lo))
    check_disjoint(text, ranges)
    return ranges


def table_rows(lines, start):
    """The rows of the markdown table that starts at or after line `start`: lists of cell texts, header and rule skipped."""
    i = start
    while i < len(lines) and not lines[i].startswith('|'):
        i += 1
    rows = []
    header = True
    while i < len(lines) and lines[i].startswith('|'):
        cells = [c.strip() for c in lines[i].strip().strip('|').split('|')]
        if header:
            header = False
        elif not all(set(c) <= set('-') for c in cells):
            rows.append(cells)
        i += 1
    return rows, i


def check_disjoint(where, ranges):
    for i, (h1, l1) in enumerate(ranges):
        for h2, l2 in ranges[i + 1:]:
            if not (l1 > h2 or l2 > h1):
                # Xe3P names bit 39 twice in its two-source datatype key (Encoding and Compaction companions): once as the execution
                # data type, once as the top bit of the destination type, which it is. The only allowed repeat.
                if 39 in (h1, h2) and ((h1, l1) == (39, 39) or (h2, l2) == (39, 39)) and l1 <= 39 and l2 <= 39:
                    continue
                fail('%s: parts %d:%d and %d:%d overlap' % (where, h1, l1, h2, l2))


def field_literal(ranges):
    if not ranges:
        return 'Field{}'
    parts = ', '.join('{%d, %d}' % r for r in ranges)
    return 'Field{%d, {%s}}' % (len(ranges), parts)


# --- Encoding companion -------------------------------------------------------------------------------------------------------------------

def encoding():
    lines = read('ExecutionUnitIsa.Encoding.md')
    families = {
        'Gen9 to Gen11': 'gen9',
        'Gen12 and Gen12.5': 'gen12',
        'Xe2 and Xe3': 'xe2',
        'Xe3P (Gen35) encoding, SEND/SENDC': 'xe3p',
        'Xe3P (Gen35) encoding, SENDG/SENDGC': 'xe3p_sendg',
        'Gen4 to Gen8': 'legacy',
    }
    # Section prefixes inside a family: fields with the same name in two sections get the section's prefix.
    section_prefix = [
        ('Source 0 register operand', 'Src0'),
        ('Source 1 register operand', 'Src1'),
        ('Align16 three-source format, source 0', 'A16Src0'),
        ('Align16 three-source format, source 1', 'A16Src1'),
        ('Align16 three-source format, source 2', 'A16Src2'),
        ('Compacted instruction', 'Compact'),
        ('Operand sub-fields', 'Operand'),
    ]
    out = {}
    legacy = {}           # section -> list of (name, [ranges per column], condition)
    max_parts = 0
    family = None
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('## '):
            family = None
            for key, tag in families.items():
                if line[3:].startswith(key):
                    family = tag
            i += 1
            continue
        if line.startswith('### ') and family:
            section = line[4:]
            prefix = ''
            for key, tag in section_prefix:
                if section.startswith(key):
                    prefix = tag
            rows, i = table_rows(lines, i + 1)
            if family == 'legacy':
                legacy.setdefault(section, [])
                for row in rows:
                    name = row[0]
                    cols = row[1:-1]
                    cond = row[-1]
                    rs = []
                    for c in cols:
                        rs.append([] if c in ('-', '') else parse_ranges(c))
                        max_parts = max(max_parts, len(rs[-1]))
                    legacy[section].append((name, rs, cond))
                continue
            fam = out.setdefault(family, [])
            for row in rows:
                name, bits = row[0], row[1]
                ranges = [] if bits == 'not present' else parse_ranges(bits)
                if ranges:
                    width = int(row[2])
                    if width != sum(h - l + 1 for h, l in ranges):
                        fail('%s %s: width %d does not match %s' % (family, name, width, bits))
                max_parts = max(max_parts, len(ranges))
                fam.append((prefix + pascal(name), ranges))
            continue
        i += 1
    for tag in ('gen9', 'gen12', 'xe2', 'xe3p', 'xe3p_sendg'):
        if tag not in out:
            fail('family %s missing in the Encoding companion' % tag)
        names = [n for n, _ in out[tag]]
        dup = {n for n in names if names.count(n) > 1}
        if dup:
            fail('%s: duplicate field names %s' % (tag, sorted(dup)))
    if len(legacy) != 5:
        fail('expected 5 legacy sections, got %d' % len(legacy))

    o = [LICENSE, '',
         '// Bit positions of every field of every EU encoding family: every row of docs/Hardware/Intel/ExecutionUnitIsa.Encoding.md, generated by',
         '// generate_tables.py beside this file. Do not edit: change the document and generate again.',
         '//',
         '// A Field is up to kMaxParts bit ranges of the 128-bit instruction (or of the 64-bit compacted word), most significant part first; its',
         '// value is the concatenation of the parts. A field with no parts does not exist in that encoding ("not present" in the document).',
         '#pragma once',
         '#include <stdint.h>',
         '',
         'namespace hardware::intel_eu::fields {',
         '',
         'inline constexpr uint32_t kMaxParts = %d;' % max_parts,
         '',
         'struct BitRange {',
         '  uint8_t hi = 0, lo = 0;',
         '};',
         '',
         'struct Field {',
         '  uint8_t count = 0;',
         '  BitRange parts[kMaxParts] = {};',
         '  constexpr bool present() const { return count != 0; }',
         '  constexpr uint32_t width() const {',
         '    uint32_t w = 0;',
         '    for (uint32_t i = 0; i < count; ++i) w += parts[i].hi - parts[i].lo + 1u;',
         '    return w;',
         '  }',
         '};',
         '']
    titles = {
        'gen9': 'Gen9, Gen9LP and Gen11 ("pre-Xe" encoding)',
        'gen12': 'Gen12 and Gen12.5',
        'xe2': 'Xe2 and Xe3 (graphics versions 20 and 30)',
        'xe3p': 'Xe3P (graphics version 35), every instruction but SENDG/SENDGC',
        'xe3p_sendg': 'Xe3P SENDG and SENDGC',
    }
    for tag in ('gen9', 'gen12', 'xe2', 'xe3p', 'xe3p_sendg'):
        o.append('// %s.' % titles[tag])
        o.append('namespace %s {' % tag)
        for name, ranges in out[tag]:
            o.append('inline constexpr Field k%s = %s;' % (name, field_literal(ranges)))
        o.append('inline constexpr uint32_t kFieldCount = %d;' % len(out[tag]))
        o.append('}  // namespace %s' % tag)
        o.append('')
    # One structure for the four Gen12-and-later layouts, so that one encoder serves them all: every name of any of them, absent where
    # a layout does not have it.
    xe_tags = ('gen12', 'xe2', 'xe3p', 'xe3p_sendg')
    names = []
    for tag in xe_tags:
        for name, _ in out[tag]:
            if name not in names:
                names.append(name)
    o.append('// Gen12 and later: every field name of the four layouts above in one structure (absent where a layout lacks it).')
    o.append('struct XeFields {')
    for name in names:
        o.append('  Field %s;' % name)
    o.append('};')
    for tag in xe_tags:
        have = dict(out[tag])
        o.append('inline constexpr XeFields k%sFields{' % pascal(tag))
        for name in names:
            o.append('    %s,' % field_literal(have.get(name, [])))
        o.append('};')
    o.append('')
    o.append('// Gen4 to Gen8: one entry per generation column, indexed by LegacyColumn (an absent field has no parts).')
    o.append('enum class LegacyColumn : uint8_t { Gen4, G45, Gen5, Gen6, Gen7, Gen8 };')
    o.append('inline constexpr uint32_t kLegacyColumns = 6;')
    o.append('struct LegacyField {')
    o.append('  Field column[kLegacyColumns];')
    o.append('  constexpr const Field& at(LegacyColumn c) const { return column[static_cast<uint32_t>(c)]; }')
    o.append('};')
    o.append('// The compacted word of G45 to Gen8 has two columns: G45 to Gen7, and Gen8.')
    o.append('struct LegacyCompactField {')
    o.append('  Field g45_to_gen7, gen8;')
    o.append('};')
    o.append('namespace legacy {')
    count = 0
    for section, rows in legacy.items():
        o.append('// %s' % section)
        compact = section.startswith('Compacted')
        for name, rs, cond in rows:
            ident = 'k' + pascal(name) if not compact else 'kCompact' + pascal(name)
            if cond:
                o.append('// %s: valid when %s' % (name, cond))
            if compact:
                if len(rs) != 2:
                    fail('compact legacy row %s needs two columns' % name)
                o.append('inline constexpr LegacyCompactField %s{%s, %s};' % (ident, field_literal(rs[0]), field_literal(rs[1])))
            else:
                if len(rs) != 6:
                    fail('legacy row %s needs six columns' % name)
                o.append('inline constexpr LegacyField %s{{%s}};' % (ident, ', '.join(field_literal(r) for r in rs)))
            count += 1
    o.append('inline constexpr uint32_t kFieldCount = %d;' % count)
    o.append('}  // namespace legacy')
    o.append('')
    o.append('}  // namespace hardware::intel_eu::fields')
    o.append('')
    return '\n'.join(o), {t: len(v) for t, v in out.items()}, count


# --- Opcodes companion --------------------------------------------------------------------------------------------------------------------

FORMATS = {
    'one source': 'OneSource',
    'two sources': 'TwoSources',
    'three sources': 'ThreeSources',
    'dpas three src': 'Dpas',
    'branch, one source': 'BranchOneSource',
    'branch, two sources': 'BranchTwoSources',
    'send': 'Send',
    'nop': 'Nop',
    'illegal': 'Illegal',
}
PROPERTIES = {'JIP': 'kHasJip', 'UIP': 'kHasUip', 'no destination': 'kNoDestination', 'branch control': 'kBranchControl'}
LEGACY_GENS = ['Gen4', 'G45', 'Gen5', 'Gen6', 'Gen7', 'Gen7_5', 'Gen8']


def legacy_range(text):
    """'>= G45' -> (G45, Gen8), 'Gen7 or Gen7.5' -> (Gen7, Gen7_5), ..."""
    def idx(name):
        name = name.replace('.', '_')
        if name not in LEGACY_GENS:
            fail('unknown generation %r' % name)
        return LEGACY_GENS.index(name)
    text = text.strip()
    if text == 'all':
        return 0, 6
    m = re.match(r'^>= (\S+)$', text)
    if m:
        return idx(m.group(1)), 6
    m = re.match(r'^<= (\S+)$', text)
    if m:
        return 0, idx(m.group(1))
    m = re.match(r'^(\S+) or (\S+)$', text)
    if m:
        return idx(m.group(1)), idx(m.group(2))
    return idx(text), idx(text)


def opcodes():
    lines = read('ExecutionUnitIsa.Opcodes.md')
    modern = []
    legacy_rows = []
    enums = []          # (section, [(name, value)])
    sampler = []
    section = None
    part = None
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('## '):
            part = line[3:]
            section = None
            if part.startswith('Opcodes, Gen9'):
                rows, i = table_rows(lines, i + 1)
                for r in rows:
                    ops = []
                    for c in r[1:6]:
                        if c == '-':
                            ops.append(-1)
                        else:
                            m = re.match(r'^(\d+) \(0x[0-9a-f]+\)$', c)
                            if not m:
                                fail('bad opcode cell %r' % c)
                            ops.append(int(m.group(1)))
                    if r[6] not in FORMATS:
                        fail('unknown format %r' % r[6])
                    props = [p.strip() for p in r[8].split(',') if p.strip()]
                    for p in props:
                        if p not in PROPERTIES:
                            fail('unknown property %r' % p)
                    modern.append((r[0], ops, FORMATS[r[6]], int(r[7]), props))
                continue
            if part.startswith('Opcodes, Gen4'):
                rows, i = table_rows(lines, i + 1)
                for r in rows:
                    m = re.match(r'^(\d+) \(0x[0-9a-f]+\)$', r[1])
                    if not m:
                        fail('bad legacy opcode cell %r' % r[1])
                    lo, hi = legacy_range(r[4])
                    # The legacy table spells CONTINUE the way IGA does ("cont"); it is the same instruction as the modern table's "continue".
                    name = 'continue' if r[0] == 'cont' else r[0]
                    legacy_rows.append((name, int(m.group(1)), int(r[2]), int(r[3]), lo, hi))
                continue
            if part.startswith('Sampler message payloads'):
                rows, i = table_rows(lines, i + 1)
                for r in rows:
                    sampler.append(r)
                continue
            i += 1
            continue
        if line.startswith('### ') and part and part.startswith('Enumerations'):
            section = line[4:]
            rows, i = table_rows(lines, i + 1)
            values = []
            known = {}
            for name, value in ((r[0], r[1]) for r in rows):
                m = re.match(r'^(\d+)(?: \(0x[0-9a-f]+\))?$', value)
                if m:
                    v = int(m.group(1))
                elif value in known:
                    v = known[value]
                else:
                    fail('unresolved enumeration value %r for %s' % (value, name))
                known[name] = v
                values.append((name, v))
            enums.append((('Gen9' if 'Gen9' in part else 'Gen4'), section, values))
            continue
        i += 1
    if len(modern) != 78:
        fail('expected 78 opcode rows (Gen9 and later), got %d' % len(modern))
    if len(legacy_rows) != 77:
        fail('expected 77 legacy opcode rows, got %d' % len(legacy_rows))

    mnemonics = []
    for name, *_ in modern:
        if name not in mnemonics:
            mnemonics.append(name)
    for name, *_ in legacy_rows:
        if name not in mnemonics:
            mnemonics.append(name)
    mnemonics.sort()

    o = [LICENSE, '',
         '// Opcode numbers, every enumeration and the sampler payload table of docs/Hardware/Intel/ExecutionUnitIsa.Opcodes.md, generated by',
         '// generate_tables.py beside this file. Do not edit: change the document and generate again.',
         '//',
         '// The availability per platform given by IGA (section 11.4 of the main document) is applied on top of these rows in IntelEuGeneration.cpp,',
         '// not here: these tables are the companion exactly.',
         '#pragma once',
         '#include <stdint.h>',
         '',
         'namespace hardware::intel_eu {',
         '',
         '// Every mnemonic of either opcode table (Gen9 and later, Gen4 to Gen8), in alphabetical order.',
         'enum class Mnemonic : uint8_t {']
    for m in mnemonics:
        o.append('  %s,' % pascal(m))
    o.append('};')
    o.append('inline constexpr uint32_t kMnemonicCount = %d;' % len(mnemonics))
    o.append('inline constexpr const char* kMnemonicNames[kMnemonicCount] = {')
    for m in mnemonics:
        o.append('    "%s",' % m)
    o.append('};')
    o.append('')
    o.append('// The instruction format of a Gen9-and-later opcode row.')
    o.append('enum class Format : uint8_t { OneSource, TwoSources, ThreeSources, Dpas, BranchOneSource, BranchTwoSources, Send, Nop, Illegal };')
    o.append('inline constexpr uint8_t kHasJip = 1u << 0, kHasUip = 1u << 1, kNoDestination = 1u << 2, kBranchControl = 1u << 3;')
    o.append('// Columns of the Gen9-and-later opcode table.')
    o.append('enum class OpcodeColumn : uint8_t { Gen9To11, Gen12, Xe2Xe3, Xe3P, Xe3P64 };')
    o.append('inline constexpr uint32_t kOpcodeColumns = 5;')
    o.append('struct OpcodeRow {')
    o.append('  Mnemonic mnemonic;')
    o.append('  int16_t opcode[kOpcodeColumns];   // -1: not in that encoding')
    o.append('  Format format;')
    o.append('  uint8_t sources;')
    o.append('  uint8_t properties;')
    o.append('};')
    o.append('inline constexpr OpcodeRow kOpcodeRows[] = {')
    for name, ops, fmt, srcs, props in modern:
        flags = ' | '.join(PROPERTIES[p] for p in props) or '0'
        o.append('    {Mnemonic::%s, {%s}, Format::%s, %d, static_cast<uint8_t>(%s)},' % (pascal(name), ', '.join(str(x) for x in ops), fmt, srcs, flags))
    o.append('};')
    o.append('inline constexpr uint32_t kOpcodeRowCount = %d;' % len(modern))
    o.append('')
    o.append('// Gen4 to Gen8 (Mesa\'s legacy table): the generation range is first..last in LegacyGeneration order.')
    o.append('enum class LegacyGeneration : uint8_t { Gen4, G45, Gen5, Gen6, Gen7, Gen7_5, Gen8 };')
    o.append('struct LegacyOpcodeRow {')
    o.append('  Mnemonic mnemonic;')
    o.append('  uint8_t opcode;')
    o.append('  uint8_t sources, destinations;')
    o.append('  LegacyGeneration first, last;')
    o.append('};')
    o.append('inline constexpr LegacyOpcodeRow kLegacyOpcodeRows[] = {')
    for name, op, srcs, dsts, lo, hi in legacy_rows:
        o.append('    {Mnemonic::%s, %d, %d, %d, LegacyGeneration::%s, LegacyGeneration::%s},' % (pascal(name), op, srcs, dsts, LEGACY_GENS[lo], LEGACY_GENS[hi]))
    o.append('};')
    o.append('inline constexpr uint32_t kLegacyOpcodeRowCount = %d;' % len(legacy_rows))
    o.append('')
    o.append('// --- Enumerations. Names are the document\'s with a "GEN_" prefix dropped (the Gen4-to-Gen8 names keep ELK_, GFXn_, HSW_, G45_). ---')
    o.append('namespace enums {')
    seen = {}
    total = 0
    for part, section, values in enums:
        o.append('// %s: %s' % ('Gen9 and later' if part == 'Gen9' else 'Gen4 to Gen8', section))
        for name, v in values:
            short = name[4:] if name.startswith('GEN_') else name
            ident = 'k' + pascal(short)
            if ident in seen:
                if seen[ident] != v:
                    fail('enumeration name %s used twice with different values' % ident)
                continue
            seen[ident] = v
            o.append('inline constexpr uint32_t %s = %d;' % (ident, v))
            total += 1
    o.append('inline constexpr uint32_t kEnumerationCount = %d;' % total)
    o.append('}  // namespace enums')
    o.append('')

    # Sampler payloads.
    params = []
    rows = []
    for r in sampler:
        message, typ, payload, used = r
        plist = []
        if payload != '(none)':
            for p in [x.strip() for x in payload.split(',')]:
                optional = p.startswith('[') and p.endswith(']')
                p = p.strip('[]')
                if not re.match(r'^[a-z0-9_]+$', p):
                    fail('bad sampler parameter %r' % p)
                if p not in params:
                    params.append(p)
                plist.append((p, optional))
        rows.append((message, int(typ), plist, used))
    o.append('// --- Sampler message payloads, Gen9 and later (parameter order after the optional header). ---')
    o.append('enum class SamplerParam : uint8_t {')
    for p in params:
        o.append('  %s,' % pascal(p))
    o.append('};')
    o.append('inline constexpr const char* kSamplerParamNames[] = {%s};' % ', '.join('"%s"' % p for p in params))
    o.append('// When a row applies (the document\'s "Used" column).')
    o.append('enum class SamplerUse : uint8_t { All, BeforeXe2, Xe2AndLater, Xe2CubeArray, Xe2NotCubeArray, BeforeXe2OrNotCubeArray, BeforeGen125, Gen125AndLater,')
    o.append('                                  BeforeXe2OrNot2DArray, Xe2_2DArray };')
    uses = {
        'all': 'All', 'before Xe2': 'BeforeXe2', 'Xe2 and later': 'Xe2AndLater', 'Xe2 and later, cube arrays': 'Xe2CubeArray',
        'Xe2 and later, not cube arrays': 'Xe2NotCubeArray', 'before Xe2, or not a cube array': 'BeforeXe2OrNotCubeArray',
        'before Gen12.5': 'BeforeGen125', 'Gen12.5 and later': 'Gen125AndLater', 'before Xe2, or not a 2D array': 'BeforeXe2OrNot2DArray',
        'Xe2 and later, 2D arrays': 'Xe2_2DArray',
    }
    maxp = max(len(p) for _, _, p, _ in rows)
    o.append('inline constexpr uint32_t kSamplerMaxParams = %d;' % maxp)
    o.append('struct SamplerPayloadRow {')
    o.append('  const char* message;')
    o.append('  uint8_t type;')
    o.append('  SamplerUse use;')
    o.append('  uint8_t count;')
    o.append('  SamplerParam params[kSamplerMaxParams];')
    o.append('  uint32_t optional_mask;   // bit i: params[i] may be left out (with everything after it)')
    o.append('};')
    o.append('inline constexpr SamplerPayloadRow kSamplerPayloadRows[] = {')
    for message, typ, plist, used in rows:
        if used not in uses:
            fail('unknown sampler use %r' % used)
        mask = 0
        for k, (_, opt) in enumerate(plist):
            if opt:
                mask |= 1 << k
        ps = ', '.join('SamplerParam::%s' % pascal(p) for p, _ in plist)
        o.append('    {"%s", %d, SamplerUse::%s, %d, {%s}, 0x%x},' % (message, typ, uses[used], len(plist), ps, mask))
    o.append('};')
    o.append('inline constexpr uint32_t kSamplerPayloadRowCount = %d;' % len(rows))
    o.append('')
    o.append('}  // namespace hardware::intel_eu')
    o.append('')
    return '\n'.join(o), len(modern), len(legacy_rows), total, len(rows)


# --- Compaction companion -----------------------------------------------------------------------------------------------------------------

def compaction():
    lines = read('ExecutionUnitIsa.Compaction.md')
    tables = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('### '):
            title = line[4:]
            # The description paragraph: everything up to the table.
            j = i + 1
            para = []
            while j < len(lines) and not lines[j].startswith('|'):
                if lines[j].strip():
                    para.append(lines[j].strip())
                j += 1
            text = ' '.join(para)
            m = re.match(r'^Source: `(\w+)`\. Pattern = (.*?)\. (\d+) entries\.', text)
            if not m:
                fail('cannot read the description of %r: %r' % (title, text))
            source, pattern, entries = m.group(1), m.group(2), int(m.group(3))
            rows, i = table_rows(lines, j)
            values = []
            for k, r in enumerate(rows):
                if int(r[0]) != k:
                    fail('%s: index %s out of order' % (source, r[0]))
                if int(r[1], 2) != int(r[2], 16):
                    fail('%s: binary and hex disagree at %d' % (source, k))
                values.append((int(r[2], 16), len(r[1])))
            if len(values) != entries:
                fail('%s: %d rows, %d announced' % (source, len(values), entries))
            # The key: the bit list before the first "(n bits" (or before "for source 0" for the shared source tables of Gen9 and earlier).
            # A second clause names source 1's bits of a shared table, or the Cherryview key of the Gen8 three-source tables.
            main, _, rest = pattern.partition(';')
            wm = re.search(r'\((\d+) bits', main)
            if not wm:
                fail('%s: no width in pattern %r' % (source, pattern))
            width = int(wm.group(1))
            src1 = None
            if 'for source 0' in main:
                key_text = re.sub(r'\([^)]*\)', '', main.split('for source 0')[0])
                sm = re.search(r'for source 0, (.*?) for source 1', main)
                if not sm:
                    fail('%s: source 1 pattern' % source)
                src1 = parse_ranges(re.sub(r'\(\d+ bits\)', '', sm.group(1)))
            else:
                key_text = main[:main.index('(')]
            ranges = parse_ranges(key_text)
            if sum(h - l + 1 for h, l in ranges) != width:
                fail('%s: pattern width %d does not match %r' % (source, width, key_text))
            if src1 and sum(h - l + 1 for h, l in src1) != width:
                fail('%s: source 1 pattern width' % source)
            # The binary column is sometimes printed one digit short (Xe3P control index: 17 digits for the 18-bit key); the value counts.
            alt = None
            am = re.search(r'bits ([0-9:, ]+?) \((\d+) bits\) on Cherryview', rest)
            if am:
                alt = parse_ranges(am.group(1))
                if sum(h - l + 1 for h, l in alt) != int(am.group(2)):
                    fail('%s: Cherryview pattern width' % source)
            limit = max(width, sum(h - l + 1 for h, l in alt)) if alt else width
            for v, w in values:
                if w > limit or v >> limit:
                    fail('%s: entry wider than the key' % source)
            tables.append((title, source, ranges, width, values, alt, src1, text))
            continue
        i += 1
    idents = {}
    o = [LICENSE, '',
         '// Every compaction index table of docs/Hardware/Intel/ExecutionUnitIsa.Compaction.md, generated by generate_tables.py beside this file.',
         '// Do not edit: change the document and generate again.',
         '//',
         '// A table maps the index stored in a compacted instruction to a pattern: the concatenation, most significant first, of the native',
         '// instruction bit ranges in `key`. Tables shared by two generations appear once per heading of the document.',
         '#pragma once',
         '#include <stdint.h>',
         '#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFieldTables.hpp"',
         '',
         'namespace hardware::intel_eu::compaction {',
         '',
         'using fields::Field;',
         '',
         'struct Table {',
         '  const char* title;                // the document\'s heading',
         '  const char* source;               // the table\'s name in the reference',
         '  Field key;                        // the native bits an entry stands for (source 0 bits for the shared source tables)',
         '  Field key_source1;                // the shared source tables before Gen12: the source 1 bits (else absent)',
         '  Field key_cherryview;             // Gen8 three-source tables: the 26/49-bit key of Cherryview (else absent)',
         '  uint8_t width;                    // bits of `key`',
         '  uint8_t entries;',
         '  const uint64_t* values;',
         '};',
         '']
    for title, source, ranges, width, values, alt, src1, text in tables:
        base = pascal(source.replace('_table', ''))
        ident = base
        if ident in idents:
            # The Gen8 section repeats the Gen9 tables of the same name (Mesa's gfx8_* tables serve both): name the copy after Gen8.
            if not title.startswith('Gen8'):
                fail('table %s appears twice outside the Gen8 section' % source)
            ident = base + 'Gen8'
        idents[ident] = title
        o.append('// %s' % title)
        o.append('inline constexpr uint64_t k%sValues[] = {' % ident)
        row = []
        for v, _ in values:
            row.append('0x%x' % v)
            if len(row) == 8:
                o.append('    ' + ', '.join(row) + ',')
                row = []
        if row:
            o.append('    ' + ', '.join(row) + ',')
        o.append('};')
        o.append('inline constexpr Table k%s{"%s", "%s", %s, %s, %s, %d, %d, k%sValues};' % (
            ident, title, source, field_literal(ranges), field_literal(src1 or []), field_literal(alt or []), width, len(values), ident))
        o.append('')
    o.append('inline constexpr const Table* kAllTables[] = {')
    for ident in idents:
        o.append('    &k%s,' % ident)
    o.append('};')
    o.append('inline constexpr uint32_t kTableCount = %d;' % len(idents))
    o.append('')
    o.append('}  // namespace hardware::intel_eu::compaction')
    o.append('')
    return '\n'.join(o), len(tables)


# --- Media and Vme companions ------------------------------------------------------------------------------------------------------------

def ident(name):
    """A table's field name as a C++ identifier: spaces become underscores (`Blk0RefID FwdBlk0RefID` -> Blk0RefID_FwdBlk0RefID)."""
    text = re.sub(r'\s+', '_', name.strip())
    if not re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', text):
        fail('bad field name %r' % name)
    return text


def section_start(lines, heading):
    for i, line in enumerate(lines):
        if line.strip() == heading:
            return i
    fail('heading %r not found' % heading)


def avc_loop_filter(lines):
    """Section 2.3 (expanded response: byte, register.byte, size, name) and 2.4 (packed record: DW, bits, name)."""
    rows, _ = table_rows(lines, section_start(lines, '### 2.3 Response: expanded control data'))
    response = []
    used = [None] * 256
    for r in rows:
        byte, regbyte, size, name = int(r[0]), r[1], int(r[2]), r[3].strip('`')
        reg, sub = (int(x) for x in regbyte.split('.'))
        if reg * 32 + sub != byte or size not in (1, 2) or byte + size > 256:
            fail('loop-filter response row %r' % r)
        for b in range(byte, byte + size):
            if used[b] is not None:
                fail('loop-filter response byte %d used twice' % b)
            used[b] = name
        response.append((ident(name), byte, size))
    if len(response) != 176:
        fail('expected 176 loop-filter response fields, got %d' % len(response))
    rows, _ = table_rows(lines, section_start(lines, '### 2.4 Packed record in memory'))
    record = []
    per_dw = {}
    for r in rows:
        dw = int(r[0])
        m = re.match(r'^(\d+)(?::(\d+))?$', r[1])
        if not m or dw > 15:
            fail('loop-filter record row %r' % r)
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) else hi
        if hi < lo or hi > 31:
            fail('loop-filter record bits %r' % r)
        for h, l in per_dw.get(dw, []):
            if not (lo > h or l > hi):
                fail('loop-filter record DW%d bits %d:%d overlap' % (dw, hi, lo))
        per_dw.setdefault(dw, []).append((hi, lo))
        if r[2].startswith('reserved'):
            continue
        record.append((ident(r[2].strip('`')), dw, hi, lo))
    for dw in range(16):
        if sum(h - l + 1 for h, l in per_dw.get(dw, [])) != 32:
            fail('loop-filter record DW%d does not cover 32 bits' % dw)
    return response, record


VME_BLOCKS = ['UNIInput', 'IMEInput', 'SICInput', 'FBRInput', 'IDMInput', 'UNIOutput', 'IMEOutput', 'IDMOutput']
VME_BLOCK_IDENTS = ['UniInput', 'ImeInput', 'SicInput', 'FbrInput', 'IdmInput', 'UniOutput', 'ImeOutput', 'IdmOutput']


def vme_part(text, where):
    """'r1 byte 6', 'r0 byte 13 bit 3', 'r1 byte 5 bits 3:0', 'r0 bytes 8-9', 'r1 bytes 16-19 bits 15:0' ->
    (register, byte, bytes, low bit, width)."""
    m = re.match(r'^r(\d+) (?:byte (\d+)|bytes (\d+)-(\d+))(?: bits? (\d+)(?::(\d+))?)?$', text)
    if not m:
        fail('%s: cannot read position %r' % (where, text))
    reg = int(m.group(1))
    if m.group(2) is not None:
        byte, size = int(m.group(2)), 1
    else:
        byte, last = int(m.group(3)), int(m.group(4))
        size = last - byte + 1
    if size not in (1, 2, 4) or byte % size or byte + size > 32:
        fail('%s: bad byte range %r' % (where, text))
    if m.group(5) is None:
        lo, width = 0, size * 8
    else:
        hi = int(m.group(5))
        lo = int(m.group(6)) if m.group(6) is not None else hi
        width = hi - lo + 1
        if hi < lo or hi >= size * 8:
            fail('%s: bad bit range %r' % (where, text))
    return (reg, byte, size, lo, width)


def vme_location(text, where):
    """A position cell: ('parts', [(reg, byte, bytes, lo, width, value_lo)], array registers) or None for '-'."""
    if text == '-':
        return None
    m = re.match(r'^r(\d+)(?: to r(\d+))?, 16 signed words per register$', text)
    if m:
        first = int(m.group(1))
        last = int(m.group(2)) if m.group(2) else first
        return ([(first, 0, 2, 0, 16, 0)], last - first + 1)
    m = re.match(r'^bits (\d+):(\d+) in (.*?), bits (\d+):(\d+) in (.*)$', text)
    if m:
        parts = []
        for hi, lo, pos in ((m.group(1), m.group(2), m.group(3)), (m.group(4), m.group(5), m.group(6))):
            reg, byte, size, plo, width = vme_part(pos, where)
            if int(hi) - int(lo) + 1 != width:
                fail('%s: split widths disagree in %r' % (where, text))
            parts.append((reg, byte, size, plo, width, int(lo)))
        if parts[0][5] != 0 or parts[1][5] != parts[0][4]:
            fail('%s: split value bits are not contiguous in %r' % (where, text))
        return (parts, 0)
    reg, byte, size, lo, width = vme_part(text, where)
    return ([(reg, byte, size, lo, width, 0)], 0)


def vme(lines):
    blocks = []
    for block in VME_BLOCKS:
        start = section_start(lines, '## `%s`' % block)
        rows, end = table_rows(lines, start + 1)
        fields = []
        names = set()
        for r in rows:
            name = ident(r[0].strip('`'))
            if name in names:
                fail('%s: field %s twice' % (block, name))
            names.add(name)
            g9 = vme_location(r[1], block + '.' + name)
            cols = [g9]
            for c in r[2:4]:
                cols.append(g9 if c == 'same' else vme_location(c, block + '.' + name))
            if c == 'same' and g9 is None:
                fail('%s: "same" for an absent Gen9 field %s' % (block, name))
            fields.append((name, cols))
        # The count line under the table.
        k = end
        while k < len(lines) and not lines[k].strip():
            k += 1
        m = re.match(r'^(\d+) fields\.$', lines[k].strip()) if k < len(lines) else None
        if not m or int(m.group(1)) != len(fields):
            fail('%s: %d rows, count line %r' % (block, len(fields), lines[k] if k < len(lines) else ''))
        blocks.append(fields)
    return blocks


def media():
    response, record = avc_loop_filter(read('ExecutionUnitIsa.Media.md'))
    blocks = vme(read('ExecutionUnitIsa.Vme.md'))
    o = [LICENSE, '',
         '// The field tables of docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 2 (AVC loop-filter control data: the expanded response of',
         '// 2.3 and the packed record of 2.4) and of docs/Hardware/Intel/ExecutionUnitIsa.Vme.md (every VME and CRE message block of Gen7.5,',
         '// Gen8 and Gen9), generated by generate_tables.py beside this file. Do not edit: change the documents and generate again.',
         '#pragma once',
         '#include <stdint.h>',
         '',
         'namespace hardware::intel_eu::media_tables {',
         '',
         '// --- AVC loop-filter read (Media companion 2.3, 2.4) ---',
         '',
         '// One field of the 8-register (256-byte) response: its byte offset and size (1 or 2 bytes).',
         'struct LoopFilterResponseField {',
         '  const char* name;',
         '  uint8_t byte;',
         '  uint8_t size;',
         '};',
         '// One field of the 16-doubleword (64-byte) record the bitstream decoder writes: doubleword and bit range. Reserved bits are omitted.',
         'struct LoopFilterRecordField {',
         '  const char* name;',
         '  uint8_t dword;',
         '  uint8_t high, low;',
         '};',
         '',
         'enum class LoopFilterResponse : uint8_t {']
    for name, _, _ in response:
        o.append('  %s,' % name)
    o.append('};')
    o.append('inline constexpr uint32_t kLoopFilterResponseFieldCount = %d;' % len(response))
    o.append('inline constexpr LoopFilterResponseField kLoopFilterResponseFields[] = {')
    for name, byte, size in response:
        o.append('    {"%s", %d, %d},' % (name, byte, size))
    o.append('};')
    o.append('')
    o.append('enum class LoopFilterRecord : uint8_t {')
    for name, *_ in record:
        o.append('  %s,' % name)
    o.append('};')
    o.append('inline constexpr uint32_t kLoopFilterRecordFieldCount = %d;' % len(record))
    o.append('inline constexpr LoopFilterRecordField kLoopFilterRecordFields[] = {')
    for name, dw, hi, lo in record:
        o.append('    {"%s", %d, %d, %d},' % (name, dw, hi, lo))
    o.append('};')
    o += ['',
          '// --- VME and CRE messages (Vme companion) ---',
          '',
          '// One piece of a field: `width` bits from bit `low` of the `bytes`-byte little-endian element at byte `byte` of register `reg` (counted',
          '// within the block), holding the value\'s bits from `value_low` up.',
          'struct VmePart {',
          '  uint8_t reg, byte, bytes, low, width, value_low;',
          '};',
          '// A field\'s position on one generation. `parts` 0: the generation has no such field. `array_registers` nonzero: the field is that many',
          '// whole registers of signed 16-bit values from part[0].reg (16 per register).',
          'struct VmeLocation {',
          '  uint8_t parts;',
          '  uint8_t array_registers;',
          '  VmePart part[2];',
          '};',
          '// Columns: Gen9, Gen8, Gen7.5.',
          'struct VmeFieldRow {',
          '  const char* name;',
          '  VmeLocation where[3];',
          '};',
          '']

    def loc(c):
        if c is None:
            return '{0, 0, {}}'
        parts, arr = c
        return '{%d, %d, {%s}}' % (len(parts), arr, ', '.join('{%d, %d, %d, %d, %d, %d}' % p for p in parts))

    for block, bident, fields in zip(VME_BLOCKS, VME_BLOCK_IDENTS, blocks):
        o.append('// `%s`' % block)
        o.append('enum class Vme%s : uint16_t {' % bident)
        for name, _ in fields:
            o.append('  %s,' % name)
        o.append('};')
        o.append('inline constexpr VmeFieldRow kVme%s[] = {' % bident)
        for name, cols in fields:
            o.append('    {"%s", {%s}},' % (name, ', '.join(loc(c) for c in cols)))
        o.append('};')
        o.append('inline constexpr uint32_t kVme%sCount = %d;' % (bident, len(fields)))
        o.append('')
    o.append('}  // namespace hardware::intel_eu::media_tables')
    o.append('')
    return '\n'.join(o), len(response), len(record), sum(len(f) for f in blocks)


# --- Main document: the Gen4/Gen5 fragment IZ table (11.12.9) --------------------------------------------------------------------------

IZ_MODES = {'promoted': 'Promoted', 'computed': 'Computed', 'non-promoted': 'NonPromoted'}


def payload_tables():
    lines = read('ExecutionUnitIsa.md')
    start = section_start(lines, '#### 11.12.9 Fragment shader, Gen4 and Gen5')
    # The IZ table is the second table of the section (the first gives the meaning of the index bits).
    _, after_bits = table_rows(lines, start + 1)
    rows, _ = table_rows(lines, after_bits)
    if len(rows) != 64:
        fail('IZ table: %d rows, expected 64' % len(rows))
    entries = []
    for k, r in enumerate(rows):
        if int(r[0], 16) != k:
            fail('IZ table: index %s out of order' % r[0])
        if r[1] not in IZ_MODES:
            fail('IZ table: mode %r' % r[1])
        flags = []
        for c in r[2:6]:
            if c not in ('yes', 'no'):
                fail('IZ table: cell %r' % c)
            flags.append('true' if c == 'yes' else 'false')
        entries.append((IZ_MODES[r[1]], flags))
    o = [LICENSE, '',
         '// The Gen4/Gen5 fragment shader IZ table of docs/Hardware/Intel/ExecutionUnitIsa.md section 11.12.9, generated by generate_tables.py',
         '// beside this file. Do not edit: change the document and generate again.',
         '#pragma once',
         '#include <stdint.h>',
         '',
         'namespace hardware::intel_eu::payload_tables {',
         '',
         'enum class IzMode : uint8_t { Promoted, Computed, NonPromoted };',
         'struct IzEntry {',
         '  IzMode mode;',
         '  bool source_depth_in_payload, source_depth_to_rt, dest_depth_in_payload, dest_stencil_in_payload;',
         '};',
         '// Indexed by the 6-bit IZ index (bit 0 kill or alpha test, 1 computed depth, 2 depth write, 3 depth test, 4 stencil write, 5 stencil test).',
         'inline constexpr IzEntry kIzTable[64] = {']
    for k, (mode, flags) in enumerate(entries):
        o.append('    {IzMode::%s, %s},  // 0x%02x' % (mode, ', '.join(flags), k))
    o += ['};', '', '}  // namespace hardware::intel_eu::payload_tables', '']
    return '\n'.join(o)


def write(name, text):
    path = os.path.join(HERE, name)
    old = None
    if os.path.exists(path):
        with open(path, encoding='utf-8') as f:
            old = f.read()
    if old != text:
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)


def main():
    text, families, legacy_count = encoding()
    write('IntelEuFieldTables.hpp', text)
    text, modern, legacy_ops, enum_count, sampler_rows = opcodes()
    write('IntelEuOpcodeTables.hpp', text)
    text, tables = compaction()
    write('IntelEuCompactionTables.hpp', text)
    text, lf_response, lf_record, vme_fields = media()
    write('IntelEuMediaTables.hpp', text)
    write('IntelEuPayloadTables.hpp', payload_tables())
    print('fields: %s, legacy %d; opcodes %d + %d; enumerations %d; sampler rows %d; compaction tables %d; '
          'loop filter %d + %d; vme %d' % (
              ', '.join('%s %d' % kv for kv in sorted(families.items())), legacy_count, modern, legacy_ops, enum_count, sampler_rows, tables,
              lf_response, lf_record, vme_fields))


if __name__ == '__main__':
    main()
