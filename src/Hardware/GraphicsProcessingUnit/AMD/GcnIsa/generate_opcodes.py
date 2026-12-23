#!/usr/bin/env python3
# Writes AmdIsaOpcodes.inc from the opcode companions of docs/Hardware/AMD/GcnShaderIsa.md:
#   GcnShaderIsa.Opcodes.md       every instruction ACO knows, GFX6 to GFX12 (the base table)
#   GcnShaderIsa.Gfx125Gfx13.md   the GFX12.5 and GFX13 columns (joined to the base rows by format and GFX12 opcode, else by name)
#   GcnShaderIsa.LlvmOpcodes.md   instructions only LLVM encodes, and the cells ACO leaves empty that LLVM fills
#   GcnShaderIsa.CdnaMatrix.md    the CDNA VOP3P-MAI opcodes (a table of their own)
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa/generate_opcodes.py
# Do not edit the output: change the documents and generate again.
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'AMD')

def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read()

# The generation columns of the generated table, in order.
COLUMNS = ['GFX6', 'GFX7', 'GFX8', 'GFX9', 'GFX10', 'GFX11', 'GFX11.7', 'GFX12', 'GFX12.5', 'GFX13']
COL = {c: i for i, c in enumerate(COLUMNS)}
NONE = None

# Formats of the generated table: (C++ name, section heading prefix in Opcodes.md or None).
FORMATS = [
    ('Sop2', 'SOP2'), ('Sopk', 'SOPK'), ('Sop1', 'SOP1'), ('Sopc', 'SOPC'), ('Sopp', 'SOPP'), ('Smem', 'SMEM'),
    ('Vop2', 'VOP2'), ('Vop1', 'VOP1'), ('Vopc', 'VOPC'), ('Vop3', 'VOP3-only'), ('Vop3p', 'VOP3P'),
    ('VopdX', None), ('VopdY', None), ('Vopd3X', None), ('Vopd3Y', None),
    ('Vintrp', 'VINTRP'), ('Vinterp', 'VINTERP'), ('Ldsdir', 'LDSDIR'), ('Ds', 'DS'),
    ('Mubuf', 'MUBUF'), ('Mtbuf', 'MTBUF'), ('Mimg', 'MIMG'), ('Flat', 'FLAT'), ('Global', 'GLOBAL'), ('Scratch', 'SCRATCH'),
    ('Exp', 'EXP'),
]

def cell(text):
    t = text.strip().rstrip('*').strip()
    if t in ('-', ''):
        return NONE
    return int(t, 16)

def sections(md):
    """(heading, [row cells]) for every table row starting with a backquoted name or an opcode."""
    cur = ('', [])
    out = [cur]
    for line in md.splitlines():
        if line.startswith('## '):
            cur = (line[3:].strip(), [])
            out.append(cur)
            continue
        if not line.startswith('|'):
            continue
        parts = [p.strip() for p in line.strip().strip('|').split('|')]
        if parts and (parts[0].startswith('`') or parts[0].startswith('0x')):
            cur[1].append(parts)
    return out

class Row:
    def __init__(self, name):
        self.name = name
        self.op = [NONE] * len(COLUMNS)
        self.atomic = False
        self.sample = False       # MIMG: a VSAMPLE opcode on GFX12+
        self.llvm_only = False    # not in ACO's table
        self.gfx1251 = NONE       # the opcode on gfx1251 when the instruction exists only there (not on gfx1250)
        self.aliases = []

tables = {f: [] for f, _ in FORMATS}
by_name = {f: {} for f, _ in FORMATS}

def add(fmt, row):
    if row.name in by_name[fmt]:
        sys.exit('duplicate %s %s' % (fmt, row.name))
    tables[fmt].append(row)
    by_name[fmt][row.name] = row

# --- 1. the base table (ACO)
heading_to_format = {}
for fmt, prefix in FORMATS:
    if prefix:
        heading_to_format[prefix] = fmt
vopd_aco = {}
for heading, rows in sections(read('GcnShaderIsa.Opcodes.md')):
    key = heading.split(' ')[0]
    if key == 'VOPD':
        for r in rows:
            vopd_aco[r[0].strip('`')] = [cell(x) for x in r[1:9]]
        continue
    fmt = heading_to_format.get(key)
    if fmt is None:
        continue
    for r in rows:
        row = Row(r[0].strip('`'))
        for i in range(8):
            row.op[i] = cell(r[1 + i])
        row.atomic = 'A' in r[9].split()
        add(fmt, row)
# Normalise MTBUF: on GFX12 the typed opcode is the VBUFFER opcode | 0x80 (GcnShaderIsa.md 5.2.7).
for row in tables['Mtbuf']:
    if row.op[COL['GFX12']] is not NONE:
        row.op[COL['GFX12']] |= 0x80

# --- 2. LLVM-only rows and cells (LlvmOpcodes.md)
llvm_heading = {'SOP1': 'Sop1', 'SOPP': 'Sopp', 'VOP2': 'Vop2', 'VOPC': 'Vopc', 'VOP3': 'Vop3', 'DS': 'Ds', 'MUBUF': 'Mubuf',
                'MIMG': 'Mimg', 'GLOBAL': 'Global'}
for heading, rows in sections(read('GcnShaderIsa.LlvmOpcodes.md')):
    key = heading.split(' ')[0]
    if key == 'Disagreements':
        for r in rows:
            fmt = {'SOPP': 'Sopp'}[r[0]]
            name = r[1].strip('`')
            row = by_name[fmt][name]
            row.op[COL[r[2]]] = cell(r[4])       # the LLVM value: the one the assembler tests check
        continue
    fmt = llvm_heading.get(key)
    if fmt is None:
        continue
    for r in rows:
        name = r[0].strip('`')
        vals = [cell(x) for x in r[1:9]]
        if name in by_name[fmt]:
            row = by_name[fmt][name]
            for i, v in enumerate(vals):
                if v is not NONE and row.op[i] is NONE:
                    row.op[i] = v
        else:
            row = Row(name)
            row.llvm_only = True
            row.op[:8] = vals
            add(fmt, row)

# --- 3. GFX12.5 and GFX13 (Gfx125Gfx13.md)
g125 = {}
for heading, rows in sections(read('GcnShaderIsa.Gfx125Gfx13.md')):
    g125[heading.split(' (')[0]] = rows

def join(fmt, rows, gfx12_of=lambda row: row.op[COL['GFX12']], candidates=None, typed=None):
    """Join rows of the 12.5 table to rows of `fmt`: same GFX12 opcode, else same name; unmatched rows become new rows."""
    pool = candidates if candidates is not None else tables[fmt]
    by12 = {}
    for row in pool:
        v = gfx12_of(row)
        if v is not NONE:
            by12.setdefault(v, []).append(row)
    for r in rows:
        name = r[0].strip('`')
        v12, v125, v13 = cell(r[1]), cell(r[2]), cell(r[3])
        target = None
        if v12 is not NONE:
            cands = by12.get(v12, [])
            if len(cands) == 1:
                target = cands[0]
            elif len(cands) > 1:
                named = [c for c in cands if c.name == name]
                if len(named) != 1:
                    sys.exit('ambiguous %s %s 0x%x: %s' % (fmt, name, v12, [c.name for c in cands]))
                target = named[0]
        if target is None and name in by_name[fmt]:
            target = by_name[fmt][name]
            if target.op[COL['GFX12']] is not NONE and v12 is not NONE and target.op[COL['GFX12']] != v12:
                sys.exit('name clash %s %s' % (fmt, name))
        if target is None:
            target = Row(name)
            target.llvm_only = True
            target.op[COL['GFX12']] = v12
            add(fmt, target)
        elif target.name != name and name not in target.aliases:
            target.aliases.append(name)
        if target.op[COL['GFX12']] is NONE:
            target.op[COL['GFX12']] = v12
        elif v12 is not NONE and target.op[COL['GFX12']] != v12:
            sys.exit('GFX12 mismatch %s %s' % (fmt, name))
        target.op[COL['GFX12.5']] = v125
        target.op[COL['GFX13']] = v13

simple = {'SOP2': 'Sop2', 'SOPK': 'Sopk', 'SOP1': 'Sop1', 'SOPC': 'Sopc', 'SOPP': 'Sopp', 'SMEM': 'Smem', 'VOP2': 'Vop2', 'VOP1': 'Vop1',
          'VOPC': 'Vopc', 'VOP3-only': 'Vop3', 'VOP3P': 'Vop3p', 'VINTERP': 'Vinterp', 'LDSDIR': 'Ldsdir', 'DS': 'Ds'}
for heading, fmt in simple.items():
    join(fmt, g125[heading])

# VBUFFER: untyped rows join MUBUF, typed rows (tbuffer_*) join MTBUF (whose GFX12 cell already carries the 0x80).
vb = g125['VBUFFER']
join('Mubuf', [r for r in vb if not r[0].startswith('`tbuffer')])
join('Mtbuf', [r for r in vb if r[0].startswith('`tbuffer')])
# VFLAT: one opcode space; the rows are named by segment.
vf = g125['VFLAT']
for fmt, pfx in (('Flat', '`flat_'), ('Global', '`global_'), ('Scratch', '`scratch_')):
    join(fmt, [r for r in vf if r[0].startswith(pfx)])
others = [r for r in vf if not (r[0].startswith('`flat_') or r[0].startswith('`global_') or r[0].startswith('`scratch_'))]
join('Global', others)         # cluster_* and the other segment-less GFX12.5 additions use the global segment
# VIMAGE and VSAMPLE share the MIMG table; a sampling opcode is marked.
mimg = tables['Mimg']
vsample_names = set(r[0].strip('`') for r in g125['VSAMPLE'])
join('Mimg', g125['VIMAGE'], candidates=[r for r in mimg if r.name not in vsample_names])
join('Mimg', g125['VSAMPLE'], candidates=[r for r in mimg if r.name in vsample_names])
for r in g125['VSAMPLE']:
    by_name['Mimg'][r[0].strip('`')].sample = True
for row in mimg:
    if row.name in vsample_names or any(a in vsample_names for a in row.aliases):
        row.sample = True

# gfx1251 additions: the instructions of the 12.5 tables with no GFX12.5 cell that gfx1251 (not gfx1250) adds.
g1251_text = read('GcnShaderIsa.Gfx125Gfx13.md')
g1251_section = g1251_text[g1251_text.index('## Instructions added by gfx1251'):]
g1251_section = g1251_section[:g1251_section.index('2. DPP16')]
gfx1251_rows = []
fmt_of_heading = {'VOP3P': 'Vop3p'}
for m in re.finditer(r'^\| (\S+) \| `([a-z0-9_]+)` \| (0x[0-9a-f]+) \|$', g1251_section, re.M):
    fmt = fmt_of_heading[m.group(1)]
    row = by_name[fmt].get(m.group(2))
    if row is None or row.op[COL['GFX12.5']] is not NONE:
        sys.exit('gfx1251 row %s' % m.group(2))
    row.gfx1251 = int(m.group(3), 16)
    gfx1251_rows.append((fmt, row))
if len(gfx1251_rows) != 9:
    sys.exit('gfx1251 rows %d' % len(gfx1251_rows))

# VOPD (two-dword) X and Y lists, and VOPD3 X and Y: from the 12.5 file, with the GFX11 and GFX11.7 cells from ACO's VOPD table.
for fmt, heading in (('VopdX', 'VOPD X opcodes'), ('VopdY', 'VOPD Y opcodes'), ('Vopd3X', 'VOPD3 X opcodes'), ('Vopd3Y', 'VOPD3 Y opcodes')):
    for r in g125[heading]:
        name = r[0].strip('`')
        row = Row(name)
        row.op[COL['GFX12']] = cell(r[1])
        row.op[COL['GFX12.5']] = cell(r[2])
        row.op[COL['GFX13']] = cell(r[3])
        add(fmt, row)
# ACO's VOPD table (GFX11 to GFX12; ACO spells some names the GFX11 way, v_dual_max_f32 for v_dual_max_num_f32): matched by GFX12 opcode.
for name, aco in vopd_aco.items():
    found = False
    for fmt in ('VopdX', 'VopdY'):
        for row in tables[fmt]:
            if row.op[COL['GFX12']] is not NONE and row.op[COL['GFX12']] == aco[7]:
                row.op[COL['GFX11']] = aco[5]
                row.op[COL['GFX11.7']] = aco[6]
                if row.name != name and name not in row.aliases:
                    row.aliases.append(name)
                found = True
    if not found:
        sys.exit('VOPD %s in neither list' % name)

# --- 4. CDNA matrix table
cdna = []
for heading, rows in sections(read('GcnShaderIsa.CdnaMatrix.md')):
    for r in rows:
        op = int(r[0], 16)
        name = r[1].strip('`')
        other = r[2].strip('`')
        targets = [t.strip() for t in r[3].split(',')]
        variant = r[4].strip()
        kind, passes, double_rate, dgemm_shape = 'None', 0, False, False
        if variant:
            m = re.match(r'(SGEMM|XDL|DGEMM|SMFMAC)(2x)? (\d+)Pass$', variant)
            if m:
                kind, double_rate, passes = m.group(1), bool(m.group(2)), int(m.group(3))
            elif variant == 'DGEMM 16x16x4':
                kind, passes, dgemm_shape = 'DGEMM', 16, True
            else:
                sys.exit('variant %s' % variant)
        # The v_mfma_scale_* rows share their opcode with the unscaled f8f6f4 rows: they are the 128-bit VOP3PX form (5.8).
        cdna.append((op, name, other, targets, kind, passes, double_rate, name.startswith('v_mfma_scale_')))

# --- checks
expected = {'Sop2': 76, 'Sopk': 28, 'Sop1': 92, 'Sopc': 48, 'Sopp': 53, 'Smem': 101, 'Vop2': 81, 'Vop1': 101, 'Vopc': 198, 'Vop3': 176, 'Vop3p': 60,
            'Vintrp': 3, 'Vinterp': 6, 'Ldsdir': 2, 'Ds': 168, 'Mubuf': 83, 'Mtbuf': 16, 'Mimg': 109, 'Flat': 59, 'Global': 67, 'Scratch': 22, 'Exp': 1}
aco_counts = {f: len([r for r in tables[f] if not r.llvm_only]) for f in expected}
for f, n in expected.items():
    if aco_counts[f] != n:
        sys.exit('%s: %d ACO rows, the contents list says %d' % (f, aco_counts[f], n))
if len(cdna) != 87:
    sys.exit('CDNA rows %d' % len(cdna))
for f, _ in FORMATS:
    for row in tables[f]:
        if not re.match(r'^[a-z_][a-z0-9_]*$', row.name):
            sys.exit('bad identifier %s' % row.name)
        for v in row.op:
            if v is not NONE and not 0 <= v < 0xFFFF:
                sys.exit('bad opcode %s' % row.name)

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

out = [LICENSE, '',
       '// Generated by generate_opcodes.py beside this file from docs/Hardware/AMD/GcnShaderIsa.Opcodes.md, GcnShaderIsa.Gfx125Gfx13.md,',
       '// GcnShaderIsa.LlvmOpcodes.md and GcnShaderIsa.CdnaMatrix.md. Do not edit: change the documents and generate again.',
       '// Included by AmdIsaOpcodes.hpp inside namespace hardware::amd_isa; read that header for the meaning of the tables.',
       '']
total = 0
for fmt, _ in FORMATS:
    rows = tables[fmt]
    total += len(rows)
    out.append('// --- %s: %d instructions' % (fmt, len(rows)))
    out.append('enum class %s : uint16_t {' % fmt)
    line = '  '
    for row in rows:
        piece = row.name + ', '
        if len(line) + len(piece) > 140:
            out.append(line.rstrip())
            line = '  '
        line += piece
    out.append(line.rstrip())
    out.append('};')
    out.append('inline constexpr uint16_t k%sCount = %d;' % (fmt, len(rows)))
    out.append('inline constexpr const char* k%sNames[] = {' % fmt)
    line = '    '
    for row in rows:
        piece = '"%s", ' % row.name
        if len(line) + len(piece) > 140:
            out.append(line.rstrip())
            line = '    '
        line += piece
    out.append(line.rstrip())
    out.append('};')
    out.append('inline constexpr OpcodeRow k%sOpcodes[] = {' % fmt)
    for row in rows:
        ops = ', '.join('0x%x' % v if v is not NONE else 'kNo' for v in row.op)
        flags = []
        if row.atomic: flags.append('kOpAtomic')
        if row.sample: flags.append('kOpSample')
        if row.llvm_only: flags.append('kOpLlvmOnly')
        if row.gfx1251 is not NONE: flags.append('kOpGfx1251')
        out.append('    {{%s}, %s},   // %s%s' % (ops, ' | '.join(flags) if flags else '0', row.name,
                                                 (' (LLVM: ' + ', '.join(row.aliases) + ')') if row.aliases else ''))
    out.append('};')
    out.append('static_assert(sizeof(k%sNames) / sizeof(k%sNames[0]) == k%sCount && sizeof(k%sOpcodes) / sizeof(k%sOpcodes[0]) == k%sCount);'
               % (fmt, fmt, fmt, fmt, fmt, fmt))
    out.append('')

out.append('// The formats in the order of the Format enumeration (AmdIsaOpcodes.hpp).')
out.append('inline constexpr FormatTable kFormatTables[] = {')
for fmt, _ in FORMATS:
    out.append('    {"%s", k%sNames, k%sOpcodes, k%sCount},' % (fmt, fmt, fmt, fmt))
out.append('};')
out.append('inline constexpr uint32_t kOpcodeRowCount = %d;' % total)
out.append('')
out.append('// The instructions only gfx1251 has (GcnShaderIsa.Gfx125Gfx13.md, "Instructions added by gfx1251"): format index, row, opcode.')
out.append('inline constexpr Gfx1251Opcode kGfx1251Opcodes[] = {')
fmt_index = {f: i for i, (f, _) in enumerate(FORMATS)}
for fmt, row in gfx1251_rows:
    out.append('    {%d, %d, 0x%x},   // %s %s' % (fmt_index[fmt], tables[fmt].index(row), row.gfx1251, fmt, row.name))
out.append('};')
out.append('')
out.append('// The CDNA VOP3P-MAI opcodes (GcnShaderIsa.md 5.8): opcode, LLVM mnemonic, second spelling, the targets that define it, the')
out.append('// scheduling variant LLVM gives it and its pass count (0: none given), and whether it is a gfx950 double-rate form.')
out.append('inline constexpr CdnaMatrixRow kCdnaMatrix[] = {')
tbit = {'gfx908': 'kCdnaGfx908', 'gfx90a': 'kCdnaGfx90a', 'gfx942': 'kCdnaGfx942', 'gfx950': 'kCdnaGfx950'}
for op, name, other, targets, kind, passes, dr, scaled in cdna:
    out.append('    {0x%02x, "%s", "%s", %s, MatrixKind::%s, %d, %s, %s},' % (op, name, other, ' | '.join(tbit[t] for t in targets), kind, passes,
                                                                         'true' if dr else 'false', 'true' if scaled else 'false'))
out.append('};')
out.append('inline constexpr uint32_t kCdnaMatrixCount = %d;' % len(cdna))
out.append('')

with open(os.path.join(here, 'AmdIsaOpcodes.inc'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('AmdIsaOpcodes.inc: %d instructions in %d formats, %d CDNA matrix opcodes' % (total, len(FORMATS), len(cdna)))
for f, _ in FORMATS:
    n125 = len([r for r in tables[f] if r.op[COL['GFX12.5']] is not NONE])
    n13 = len([r for r in tables[f] if r.op[COL['GFX13']] is not NONE])
    print('  %-8s %4d rows, %4d LLVM-only, GFX12.5 %4d, GFX13 %4d' % (f, len(tables[f]), len([r for r in tables[f] if r.llvm_only]), n125, n13))
