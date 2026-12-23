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
# Writes NvIsaLatencyTables.inc from docs/Hardware/Nvidia/ShaderIsa.Latencies.md: for Turing (SM 7.5), Ampere/Ada (SM 8.x) and Blackwell
# (SM 10.0 tables), per register file (GPR, predicate, uniform GPR, uniform predicate), the category of every operation (the op_category
# tables, with their uniform / bindless / reader-writer / matrix-shape conditions), the RAW, WAR and WAW distances between categories (the
# case tables of Turing and Ampere, the matrices of Blackwell), the stand-in reader category for an unknown reader, the categories that need
# scoreboards and Blackwell's latency_adjust categories. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/generate_latencies.py
# Every operation name becomes `SchedOp::Name` (NvIsaSchedIr.hpp), so a name the document adds that the unit does not know stops the build.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'Nvidia', 'ShaderIsa.Latencies.md')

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

SHAPES = ['M8N8K4', 'M8N8K16', 'M8N8K32', 'M16N8K8', 'M16N8K16', 'M16N8K32', 'M16N8K64']   # MmaShape order (None is 0)
TYPES = ['F16', 'F32', 'BF16', 'TF32', 'F64', 'I8', 'U8', 'I4', 'U4', 'I32']               # MmaType order (None is 0)


def fail(message):
    sys.exit('generate_latencies.py: ' + message)


def norm(name):
    # One spelling per category: the matrices write "disp alu" / "disp_alu", the category tables "DispAlu"; parameters are dropped.
    name = re.sub(r'\(.*\)$', '', name.strip())
    return re.sub(r'[ _]', '', name).lower()


def read_sections():
    sections = {}
    current = None
    with open(SOURCE, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            m = re.match(r'^### (\S+)', line)
            if m:
                current = m.group(1)
                sections[current] = []
                continue
            if line.startswith('## '):
                current = None
                continue
            if current and line.startswith('|') and not line.startswith('|---'):
                cells = [c.strip().replace('\\|', '|') for c in re.split(r'(?<!\\)\|', line)[1:-1]]
                sections[current].append(cells)
    return sections


class Model:
    """The categories of one model and register-file group (for example RegLatencySM75: GPRs and predicates of Turing)."""

    def __init__(self, ident):
        self.ident = ident
        self.names = []          # display names, first spelling seen
        self.index = {}          # normalized -> index
        self.rules = []          # C++ initialisers of CatRule

    def cat(self, name):
        key = norm(name)
        if key not in self.index:
            self.index[key] = len(self.names)
            self.names.append(re.sub(r'\(.*\)$', '', name.strip()))
        return self.index[key]


def category_value(model, text):
    """A category or a placeholder; returns the C++ expression."""
    text = text.strip()
    text = re.sub(r'\s*\(not allowed as [^)]*\)$', '', text)
    if text == 'not allowed':
        return 'kNotAllowed'
    if text in ('vcoupled', 'coupled'):
        return 'kPlaceCoupled'
    if text in ('vdecoupled', 'decoupled'):
        return 'kPlaceDecoupled'
    if not re.match(r'^[A-Z][A-Za-z0-9_]*(\([a-z_]*\))?$', text):
        fail('%s: unexpected category value %r' % (model.ident, text))
    return str(model.cat(text))


def mask(values, names):
    if values.strip() == '_':
        return '0xffff'
    bits = 0
    for v in values.split('|'):
        v = v.strip()
        if v not in names:
            fail('unknown matrix value %r' % v)
        bits |= 1 << (names.index(v) + 1)
    return '0x%x' % bits


def parse_categories(model, rows):
    for key, value in rows:
        if key in ('Case',):
            continue
        m = re.match(r'^op = (.*)$', key)
        if not m:
            fail('%s: unexpected key %r' % (model.ident, key))
        rest = m.group(1)
        if rest in ('x', '_'):
            continue   # the default: not allowed (a lookup that finds no rule)
        cond = 'Any'
        shapes = dsts = srcs = '0xffff'
        cm = re.match(r'^(.*), as (reader of source 0 or 1|reader of source 2|reader of any other source|reader|writer)$', rest)
        if cm:
            rest = cm.group(1)
            cond = {'reader of source 0 or 1': 'ReaderSrc01', 'reader of source 2': 'ReaderSrc2',
                    'reader of any other source': 'ReaderOther', 'reader': 'Reader', 'writer': 'Writer'}[cm.group(2)]
        rest = rest.replace(' (S2UR)', '')
        tm = re.match(r'^(Hmma|Imma)\((\w)\); \(([^)]*)\) = (.*)$', rest)
        bm = re.match(r'^BMov\(bmov\); bmov\.dst = (.*)$', rest)
        ops = []
        if tm:
            ops = [tm.group(1)]
            fields = [f.strip().split('.', 1)[1] for f in tm.group(3).split(',')]
            pattern = tm.group(4).strip()
            if pattern != '_':
                pm = re.match(r'^\((.*)\)$', pattern)
                if not pm:
                    fail('%s: bad tuple %r' % (model.ident, pattern))
                values = [v.strip() for v in pm.group(1).split(',')]
                if len(values) != len(fields):
                    fail('%s: tuple size %r' % (model.ident, rest))
                for field, v in zip(fields, values):
                    if field == 'mat_size':
                        shapes = mask(v, SHAPES)
                    elif field == 'dst_type':
                        dsts = mask(v, TYPES)
                    elif field in ('src_type', 'src_types[0]'):
                        srcs = mask(v, TYPES)
                    else:
                        fail('%s: tuple field %r' % (model.ident, field))
            cond = 'Mma'
        elif bm:
            ops = ['BMov']
            target = bm.group(1).strip()
            if target == 'Reg(reg)':
                im = re.match(r'^if reg\.is_gpr\(\) \{ (\w+) \} else \{ (\w+) \}$', value)
                if not im:
                    fail('%s: BMov value %r' % (model.ident, value))
                model.rules.append(('BMov', 'DstGpr', shapes, dsts, srcs, category_value(model, im.group(1))))
                model.rules.append(('BMov', 'DstNotGpr', shapes, dsts, srcs, category_value(model, im.group(2))))
                continue
            elif target == 'Reg(_)':
                cond = 'DstGpr'
            elif target != '_':
                fail('%s: BMov key %r' % (model.ident, key))
        else:
            for part in rest.split('|'):
                om = re.match(r'^(\w+)\((_|\w+)\)$', part.strip())
                if not om:
                    fail('%s: unexpected operation %r' % (model.ident, part))
                ops.append(om.group(1))
        # Conditional values.
        um = re.match(r'^if uniform_op \{ (\w+) \} else \{ (\w+) \}$', value)
        vm = re.match(r'^(\w+) if the instruction is uniform, otherwise not allowed$', value)
        pm2 = re.match(r'^if cs2r\.dst\.comps\(\) == 2 \{ (\w+) \} else \{ (\w+) \}$', value)
        fm = re.match(r'^if hadd2\.f32 \{ (\w+) \} else \{ (\w+) \}$', value)
        for op in ops:
            if um:
                model.rules.append((op, 'Uniform', shapes, dsts, srcs, category_value(model, um.group(1))))
                model.rules.append((op, 'NotUniform', shapes, dsts, srcs, category_value(model, um.group(2))))
            elif vm:
                model.rules.append((op, 'Uniform', shapes, dsts, srcs, category_value(model, vm.group(1))))
                model.rules.append((op, 'NotUniform', shapes, dsts, srcs, 'kNotAllowed'))
            elif pm2:
                model.rules.append((op, 'Pair', shapes, dsts, srcs, category_value(model, pm2.group(1))))
                model.rules.append((op, 'NotPair', shapes, dsts, srcs, category_value(model, pm2.group(2))))
            elif fm:
                model.rules.append((op, 'F32', shapes, dsts, srcs, category_value(model, fm.group(1))))
                model.rules.append((op, 'NotF32', shapes, dsts, srcs, category_value(model, fm.group(2))))
            else:
                model.rules.append((op, cond, shapes, dsts, srcs, category_value(model, value)))


ROLES = {'raw': {'writer': 'first', 'reader': 'second'},
         'waw': {'writer1': 'first', 'writer2': 'second'},
         'war': {'reader': 'first', 'writer': 'second'}}


def cell_value(text, where):
    text = text.strip()
    if text in ('not allowed', 'none'):
        return ('None', 0, 0)
    if re.match(r'^\d+$', text):
        return ('Value', 0, int(text))
    m = re.match(r'^pred\(has_pred, (\d+), (\d+)\)$', text)
    if m:
        return ('Pred', int(m.group(1)), int(m.group(2)))
    m = re.match(r'^(\d+)\+(\d+)$', text)
    if m:
        return ('Pred', int(m.group(1)), int(m.group(2)))
    m = re.match(r'^(\d+), sb$', text)
    if m:
        return ('Scoreboard', 0, int(m.group(1)))
    fail('%s: unexpected value %r' % (where, text))


def parse_pair_rules(model, kind, rows, where):
    out = []
    for key, value in rows:
        if key == 'Case':
            continue
        read_idx = 255
        cm = re.search(r' if read_idx == (\d+)', key)
        if cm:
            # Turing's IMMA (and HMMA.884) rows that also depend on which source of the reader is read.
            if kind != 'raw':
                fail('%s: source-index condition outside a RAW table: %r' % (where, key))
            read_idx = int(cm.group(1))
            key = key.replace(cm.group(0), '')
        first = second = '~0ull'
        if key != 'any reader, any writer':
            for cond in key.split(';'):
                cm = re.match(r'^\s*(\w+) = (.*)$', cond)
                if not cm or cm.group(1) not in ROLES[kind]:
                    fail('%s: unexpected condition %r' % (where, cond))
                alts = cm.group(2).strip()
                if alts == '_':
                    continue
                bits = 0
                for alt in alts.split('|'):
                    bits |= 1 << model.cat(alt.strip())
                if ROLES[kind][cm.group(1)] == 'first':
                    first = '0x%xull' % bits
                else:
                    second = '0x%xull' % bits
        out.append((first, second) + cell_value(value, where) + (read_idx,))
    return out


def parse_matrix(model, rows, where):
    header = rows[0]
    columns = [model.cat(c) for c in header[1:]]
    cells = {}
    for row in rows[1:]:
        second = model.cat(row[0])
        if len(row) != len(header):
            fail('%s: row %r has %d cells' % (where, row[0], len(row)))
        for first, text in zip(columns, row[1:]):
            cells[(second, first)] = cell_value(text, where)
    return cells


def stand_ins(rows, where):
    found = {}
    for key, value in rows:
        m = re.match(r'^dst_file = (\w+); read = None$', key)
        if m:
            found[m.group(1)] = value
    if set(found) != {'GPR', 'UGPR', 'Pred', 'UPred'}:
        fail('%s: stand-in readers %r' % (where, found))
    return found


def scoreboard_sets(rows, where):
    sets = {}
    for key, value in rows:
        m = re.match(r'^(instruction is uniform|not uniform); \S+\(op, as writer\) = (.*)$', key)
        if m and value == 'true':
            sets['uniform' if m.group(1) == 'instruction is uniform' else 'vector'] = [v.strip() for v in m.group(2).split('|')]
    if set(sets) != {'uniform', 'vector'}:
        fail('%s: needs_scoreboards rows' % where)
    return sets


def main():
    s = read_sections()

    def need(name):
        if name not in s:
            fail('missing section ' + name)
        return [r[:2] if len(r) >= 2 else r for r in s[name]]

    files = []   # (ident, model, raw, war, waw, matrix?, stand_in)
    models = {}

    def model(ident):
        if ident not in models:
            models[ident] = Model(ident)
        return models[ident]

    # Turing: RegLatencySM75 for GPRs and predicates, URegLatencySM75 for uniform GPRs and uniform predicates.
    sm75_reg, sm75_ureg = model('Sm75Reg'), model('Sm75UReg')
    parse_categories(sm75_reg, need('RegLatencySM75::op_category'))
    parse_categories(sm75_ureg, need('URegLatencySM75::op_category'))
    sm75_stand = stand_ins(need('SM75Latency::raw'), 'SM75Latency::raw')
    sm75_sb = scoreboard_sets(need('SM75Latency::needs_scoreboards'), 'SM75')
    for ident, m, prefix, cls, file_key in (('Sm75Gpr', sm75_reg, '', 'RegLatencySM75', 'GPR'), ('Sm75Pred', sm75_reg, 'pred_', 'RegLatencySM75', 'Pred'),
                                           ('Sm75UGpr', sm75_ureg, '', 'URegLatencySM75', 'UGPR'),
                                           ('Sm75UPred', sm75_ureg, 'pred_', 'URegLatencySM75', 'UPred')):
        files.append((ident, m,
                      parse_pair_rules(m, 'raw', need('%s::%sread_after_write' % (cls, prefix)), ident),
                      parse_pair_rules(m, 'war', need('%s::%swrite_after_read' % (cls, prefix)), ident),
                      parse_pair_rules(m, 'waw', need('%s::%swrite_after_write' % (cls, prefix)), ident),
                      False, m.cat(sm75_stand[file_key]),
                      sm75_sb['uniform'] if m is sm75_ureg else sm75_sb['vector']))

    # Ampere and Ada: one model per register file.
    sm80_stand = stand_ins(need('SM80Latency::raw'), 'SM80Latency::raw')
    sm80_sb = scoreboard_sets(need('SM80Latency::needs_scoreboards'), 'SM80')
    for ident, cls, prefix, file_key in (('Sm80Gpr', 'RegLatencySM80', '', 'GPR'), ('Sm80Pred', 'PredLatencySM80', 'pred_', 'Pred'),
                                         ('Sm80UGpr', 'URegLatencySM80', '', 'UGPR'), ('Sm80UPred', 'UPredLatencySM80', 'pred_', 'UPred')):
        m = model(ident)
        parse_categories(m, need(cls + '::op_category'))
        files.append((ident, m,
                      parse_pair_rules(m, 'raw', need('%s::%sread_after_write' % (cls, prefix)), ident),
                      parse_pair_rules(m, 'war', need('%s::%swrite_after_read' % (cls, prefix)), ident),
                      parse_pair_rules(m, 'waw', need('%s::%swrite_after_write' % (cls, prefix)), ident),
                      False, m.cat(sm80_stand[file_key]),
                      sm80_sb['uniform'] if ident == 'Sm80UGpr' else sm80_sb['vector'] if ident == 'Sm80Gpr' else []))

    # Blackwell: category tables and the SM 10.0 matrices.
    sm120_stand = stand_ins(need('SM120Latency::raw'), 'SM120Latency::raw')
    sm120_sb = scoreboard_sets(need('SM120Latency::needs_scoreboards'), 'SM120')
    adjust = {}
    for key, value in need('SM120Latency::latency_adjust'):
        m = re.match(r'^first_latency = (\w+)$', key)
        if m and m.group(1) != '_':
            adjust[m.group(1)] = int(value)
    if adjust != {'Hmma': 9, 'Imma': 7}:
        fail('latency_adjust %r' % adjust)
    for ident, table, prefix, file_key in (('Sm120Gpr', 'op_reg_latency', 'reg_', 'GPR'), ('Sm120Pred', 'op_pred_latency', 'pred_', 'Pred'),
                                           ('Sm120UGpr', 'op_ureg_latency', 'ureg_', 'UGPR'), ('Sm120UPred', 'op_upred_latency', 'upred_', 'UPred')):
        m = model(ident)
        parse_categories(m, need(table))
        mats = [parse_matrix(m, s[prefix + h], ident + ' ' + h) for h in ('raw', 'war', 'waw')]
        files.append((ident, m, mats[0], mats[1], mats[2], True, m.cat(sm120_stand[file_key]),
                      sm120_sb['uniform'] if ident == 'Sm120UGpr' else sm120_sb['vector'] if ident == 'Sm120Gpr' else []))

    # Resolve the scoreboard category names now, so that every category exists before the name arrays are written.
    files = [f[:7] + (sum(1 << f[1].cat(n) for n in f[7]),) for f in files]

    out = [LICENSE, '',
           '// Generated by generate_latencies.py from docs/Hardware/Nvidia/ShaderIsa.Latencies.md: do not edit.',
           '// Included by NvIsaLatency.cpp inside namespace hardware::nv_isa::latency_data.', '']
    for ident, m in models.items():
        if len(m.names) > 64:
            fail('%s: %d categories do not fit a 64-bit mask' % (ident, len(m.names)))
        out.append('// %s: %d categories.' % (ident, len(m.names)))
        out.append('constexpr const char* k%sNames[] = {%s};' % (ident, ', '.join('"%s"' % n for n in m.names)))
        out.append('constexpr CatRule k%sRules[] = {' % ident)
        for op, cond, shapes, dsts, srcs, cat in m.rules:
            out.append('    {SchedOp::%s, CatCond::%s, %s, %s, %s, %s},' % (op, cond, shapes, dsts, srcs, cat))
        out.append('};')
        out.append('')

    def placeholder(m, names):
        for n in names:
            if norm(n) in m.index:
                return m.index[norm(n)]
        return 255

    for ident, m, raw, war, waw, matrix, stand, sb in files:
        n = len(m.names)
        if matrix:
            for kind, cells in (('Raw', raw), ('War', war), ('Waw', waw)):
                out.append('constexpr Cell k%s%sMatrix[] = {' % (ident, kind))
                for second in range(n):
                    row = []
                    for first in range(n):
                        k, a, b = cells.get((second, first), ('None', 0, 0))
                        row.append('{CellKind::%s, %d, %d}' % (k, a, b))
                    out.append('    ' + ', '.join(row) + ',')
                out.append('};')
        else:
            for kind, rules in (('Raw', raw), ('War', war), ('Waw', waw)):
                out.append('constexpr PairRule k%s%s[] = {' % (ident, kind))
                for first, second, k, a, b, read_idx in rules:
                    out.append('    {%s, %s, CellKind::%s, %d, %d, %d},' % (first, second, k, a, b, read_idx))
                out.append('};')
        coupled = placeholder(m, ['VectorCoupled', 'Coupled'])
        decoupled = placeholder(m, ['VectorDecoupled', 'Decoupled'])
        fields = [
            'ArrayView<const char* const>(k%sNames)' % m.ident,
            'ArrayView<const CatRule>(k%sRules)' % m.ident,
        ]
        if matrix:
            fields += ['{}', '{}', '{}', 'ArrayView<const Cell>(k%sRawMatrix)' % ident, 'ArrayView<const Cell>(k%sWarMatrix)' % ident,
                       'ArrayView<const Cell>(k%sWawMatrix)' % ident]
        else:
            fields += ['ArrayView<const PairRule>(k%sRaw)' % ident, 'ArrayView<const PairRule>(k%sWar)' % ident,
                       'ArrayView<const PairRule>(k%sWaw)' % ident, '{}', '{}', '{}']
        fields += [str(stand), '0x%xull' % sb, str(placeholder(m, ['Udp'])), str(coupled),
                   str(placeholder(m, [m.names[coupled] + 'Bindless'] if coupled != 255 else [])), str(decoupled),
                   str(placeholder(m, [m.names[decoupled] + 'Bindless'] if decoupled != 255 else [])),
                   str(placeholder(m, ['Hmma'])) if ident == 'Sm120Gpr' else '255',
                   str(placeholder(m, ['Imma'])) if ident == 'Sm120Gpr' else '255']
        out.append('constexpr FileModel k%s{%s};' % (ident, ', '.join(fields)))
        out.append('')

    with open(os.path.join(here, 'NvIsaLatencyTables.inc'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    total = sum(len(m.rules) for m in models.values())
    print('NvIsaLatencyTables.inc: %d models, %d category rules, %d register-file tables' % (len(models), total, len(files)))


main()
