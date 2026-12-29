#!/usr/bin/env python3
# Writes PvrRoguePdsIsa.hpp from docs/Hardware/Imagination/PowerVrRogue.PdsIsa.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_pds.py
# Taken from the document:
#   - the operand classes (the "### REGS..." tables: which register bank each encoded range names),
#   - the enumerations of the PDS compiler (opcodes, logic and compare operations, predicates, DOUT destinations, ...),
#   - the instruction packing table ("Instruction packing"), which the document calls authoritative: one struct per instruction with its fixed
#     opcode values, its flag bits, its raw fields and its register operands (bit range and operand class).
# Two rows of the packing table give two forms in one row (a field named twice): `dout` (the three-source form of cores with DOUT_EXT, then the
# two-source form) and `cmp` (immediate, then register source). Each form becomes its own struct (VARIANTS below). Do not edit the output.
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Imagination/PowerVrRogue.PdsIsa.md')
md = open(source).read().splitlines()

LICENSE = open(os.path.join(here, 'PvrRogueFwif.hpp')).read().split('*/', 1)[0] + '*/'

# Rows with two forms: (name of the form of the first occurrences, name of the form of the last occurrences).
VARIANTS = {'dout': ('DoutExt', 'Dout'), 'cmp': ('Cmpi', 'Cmp')}
CLASSES = ['REGS32', 'REGS64', 'REGS32T', 'REGS32TP', 'REGS64T', 'REGS64TP', 'REGS64C']
BANKS = {'CONST32': 'Const', 'CONST64': 'Const', 'TEMP32': 'Temp', 'TEMP64': 'Temp', 'PTEMP32': 'PTemp', 'PTEMP64': 'PTemp'}


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


# ---- operand classes --------------------------------------------------------------------------------------------------------------------------
classes = {}
current = None
for line in md:
    m = re.match(r'^### (REGS[0-9A-Z]+)$', line)
    if m:
        current = m.group(1)
        continue
    if current and line.startswith('| ' + current + ' |'):
        values = line.split('|')[3]
        ranges = {}
        for item in values.split(','):
            n, v = item.strip().split('=')
            m2 = re.match(r'^([A-Z0-9]+)_(LOWER|UPPER)$', n)
            if m2:
                ranges.setdefault(m2.group(1), {})[m2.group(2)] = int(v, 0)
        classes[current] = ranges
        current = None
for c in CLASSES:
    assert c in classes, c

# ---- enumerations of the compiler -------------------------------------------------------------------------------------------------------------
enums = {}
in_enums = False
for line in md:
    if line.startswith('## Enumerations used by the PDS compiler'):
        in_enums = True
        continue
    if in_enums and line.startswith('## '):
        break
    m = re.match(r'^\| (pdsc_[a-z0-9_]+) \| (.+) \|$', line)
    if in_enums and m:
        values = []
        for item in m.group(2).split(','):
            n, v = item.strip().split('=', 1)
            v = v.strip()
            s = re.match(r'^\(1 << (\d+)\)$', v)
            values.append((n.strip(), 1 << int(s.group(1)) if s else int(v, 0)))
        enums[m.group(1)] = values
constants = {}
for ename, values in enums.items():
    for n, v in values:
        constants[n] = v

# ---- packing table ----------------------------------------------------------------------------------------------------------------------------
rows = []
in_pack = False
for line in md:
    if line.startswith('## Instruction packing'):
        in_pack = True
        continue
    m = re.match(r'^\| ([a-z0-9_]+) \| (.+) \|$', line)
    if in_pack and m and m.group(1) != 'Instruction':
        rows.append((m.group(1), [f.strip() for f in m.group(2).split(';')]))
assert rows, 'no packing table'

field_re = re.compile(r'^(\d+)(?::(\d+))? (.+)$')


def parse_field(text):
    m = field_re.match(text)
    assert m, text
    high = int(m.group(1))
    low = int(m.group(2)) if m.group(2) else high
    what = m.group(3)
    if what in constants:
        return {'kind': 'fixed', 'high': high, 'low': low, 'value': constants[what], 'source': what}
    o = re.match(r'^(src\[(\d)\]|dst) as (regs[0-9a-z]+)$', what)
    if o:
        name = 'dst' if o.group(1) == 'dst' else 'src' + o.group(2)
        return {'kind': 'operand', 'high': high, 'low': low, 'name': name, 'cls': o.group(3).upper()}
    v = re.match(r'^src\[(\d)\]\.val$', what)
    if v:
        return {'kind': 'raw', 'high': high, 'low': low, 'name': 'src' + v.group(1)}
    p = re.match(r'^src\d->([a-z_]+)$', what)
    if p:
        return {'kind': 'raw', 'high': high, 'low': low, 'name': p.group(1)}
    assert re.match(r'^[a-z][a-z0-9_]*$', what), what
    return {'kind': 'raw', 'high': high, 'low': low, 'name': what}


def overlaps(a, b):
    return not (a['high'] < b['low'] or b['high'] < a['low'])


instructions = []   # (struct name, fields)
for name, items in rows:
    fields = [parse_field(t) for t in items]
    if name in VARIANTS:
        names = [f.get('name') for f in fields]
        twice = {n for n in names if n is not None and names.count(n) > 1}
        assert twice, name
        first, last = [], []
        for i, f in enumerate(fields):
            n = f.get('name')
            if n in twice:
                if names.index(n) == i:
                    first.append(f)
                else:
                    last.append(f)
            else:
                first.append(f)
                last.append(f)
        # A field named once that overlaps a field of the second form belongs to the first form only (DOUT_EXT's src[2]).
        last = [f for f in last if f.get('name') in twice or not any(overlaps(f, g) for g in last if g.get('name') in twice)]
        forms = [(VARIANTS[name][0], first), (VARIANTS[name][1], last)]
    else:
        forms = [(pascal(name), fields)]
    for struct, fs in forms:
        used = 0
        for f in fs:
            mask = ((1 << (f['high'] - f['low'] + 1)) - 1) << f['low']
            assert f['high'] < 32 and not (used & mask), (struct, f)
            used |= mask
        instructions.append((struct, fs))

# ---- output -----------------------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// The PDS instruction set of the PowerVR Rogue (docs/Hardware/Imagination/PowerVrRogue.PdsIsa.md): operand classes, the compiler\'s',
       '// enumerations and the instruction packing table. Generated by generate_pds.py beside this file from that document; change the document',
       '// and generate again, do not edit this file.',
       '//',
       '// Every instruction is one 32-bit word. A struct per instruction (per form for `dout` and `cmp`): Fixed fields carry the opcode values the',
       '// instruction always has, Bits fields are flags and raw values, Operand fields are registers encoded through their operand class.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::pvr_rogue::pds_isa {', '',
       '// The register banks a PDS operand names. Const: the data segment (constants); Temp: temporaries; PTemp: temporaries the hardware loads',
       '// before the program runs (vertex and instance index, workgroup and local IDs, ...).',
       'enum class Bank : uint8_t { Const, Temp, PTemp };',
       '// One encoded range of an operand class: codes lower..upper name registers 0..(upper - lower) of the bank, counted in the operand\'s own',
       '// size (64-bit operands count register pairs).',
       'struct ClassRange { Bank bank; uint8_t lower; uint8_t upper; };',
       'struct OperandClass { uint8_t bits; uint8_t count; ClassRange ranges[3]; };',
       '']
for c in CLASSES:
    width = 64 if '64' in c else 32
    ranges = classes[c]
    items = []
    for bank_name, r in ranges.items():
        items.append(f'{{Bank::{BANKS[bank_name]}, 0x{r["LOWER"]:X}, 0x{r["UPPER"]:X}}}')
    bits = max(r['UPPER'] for r in ranges.values()).bit_length()
    while len(items) < 3:
        items.append('{Bank::Const, 1, 0}')
    out.append(f'// {c}: {width}-bit operands.')
    out.append(f'inline constexpr OperandClass k{pascal(c)}{{{bits}, {len(ranges)}, {{{", ".join(items)}}}}};')
out.append('')

for ename, values in enums.items():
    tname = pascal(ename.replace('pdsc_', '', 1))
    prefix = ename.upper().replace('PDSC_', 'PDSC_', 1) + '_'
    items = []
    for n, v in values:
        short = n[len(prefix):] if n.startswith(prefix) else n.replace('PDSC_', '', 1)
        items.append(f'k{pascal(short)} = 0x{v:X}')
    out.append(f'enum class {tname} : uint32_t {{ {", ".join(items)} }};')
out.append('')

out.append('struct Bits { uint8_t high; uint8_t low; };')
out.append('struct Fixed { uint8_t high; uint8_t low; uint32_t value; };')
out.append('struct Operand { uint8_t high; uint8_t low; const OperandClass* cls; bool wide; };')
out.append('')
count = 0
for struct, fs in instructions:
    count += 1
    out.append(f'struct {struct} {{')
    fixed_names = []
    for f in fs:
        if f['kind'] == 'fixed':
            fname = 'opcode' if 'opcode' not in fixed_names else 'op'
            fixed_names.append(fname)
            out.append(f'  static constexpr Fixed {fname}{{{f["high"]}, {f["low"]}, 0x{f["value"]:X}}};   // {f["source"]}')
        elif f['kind'] == 'operand':
            wide = 'true' if '64' in f['cls'] else 'false'
            out.append(f'  static constexpr Operand {f["name"]}{{{f["high"]}, {f["low"]}, &k{pascal(f["cls"])}, {wide}}};')
        else:
            out.append(f'  static constexpr Bits {f["name"]}{{{f["high"]}, {f["low"]}}};')
    out.append('};')
out.append('')
out.append('}  // namespace hardware::pvr_rogue::pds_isa')
out.append('')
open(os.path.join(here, 'PvrRoguePdsIsa.hpp'), 'w').write('\n'.join(out))
print(f'PvrRoguePdsIsa.hpp: {len(CLASSES)} operand classes, {len(enums)} enumerations, {count} instruction forms')
