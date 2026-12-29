#!/usr/bin/env python3
# Writes PvrRogueUscIsa.hpp from docs/Hardware/Imagination/PowerVrRogue.UscIsa.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_usc.py
# Taken from the document:
#   - the enumerated field types (an enum class each, except the "low bits of" types, which share their parent's values),
#   - every bit set (igrp_hdr, src, iss, dst, main, backend, bitwise, ctrl): its fields, each a list of (byte, high bit, low bit) pieces with the
#     most significant piece first, the value encoding of the field's type, and its reserved value,
#   - every variant of each bit set: its length in bytes, the fields fixed in it with their encoded value, and the fields it leaves free.
# Checks while generating: the pieces of a field add up to its type's width; every piece of a variant's fields lies inside the variant's bytes;
# the free fields of a variant do not overlap each other or its fixed fields. Do not edit the output.
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Imagination/PowerVrRogue.UscIsa.md')
md = open(source).read().splitlines()

LICENSE = open(os.path.join(here, 'PvrRogueFwif.hpp')).read().split('*/', 1)[0] + '*/'
BITSETS = ['igrp_hdr', 'src', 'iss', 'dst', 'main', 'backend', 'bitwise', 'ctrl']
MAX_PIECES = 4


def pascal(name):
    return ''.join(p[:1].upper() + p[1:] for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def cname(name):
    # A trailing underscore marks a second field of the same name in the document (rsvd5 and rsvd5_): keep them apart.
    return 'k' + pascal(name) + ('Alt' if name.endswith('_') else '')


# ---- value types ------------------------------------------------------------------------------------------------------------------------------
value_types = {}   # name -> (bits, encoding)
ENCODINGS = {'pos_inc': 'PosInc', 'pos_wrap': 'PosWrap', 'offset31': 'Offset31', 'mul4': 'Mul4'}
mode = None
for line in md:
    if line.startswith('## Value field types'):
        mode = 'values'
        continue
    if line.startswith('## Enumerated field types'):
        mode = 'enums'
        continue
    if line.startswith('## Bit set'):
        break
    if mode == 'values':
        m = re.match(r'^\| ([a-z0-9_]+) \| (\d+) \| (.+) \|$', line)
        if m:
            name, bits = m.group(1), int(m.group(2))
            enc = 'Plain'
            for k, v in ENCODINGS.items():
                if k in name:
                    enc = v
            value_types[name] = (bits, enc)

# ---- enumerated types ---------------------------------------------------------------------------------------------------------------------------
enums = {}         # name -> {'bits', 'values': [(name, value)], 'parent', 'bitset'}
mode = None
for line in md:
    if line.startswith('## Enumerated field types'):
        mode = 'enums'
        continue
    if mode == 'enums' and line.startswith('## '):
        break
    if mode != 'enums':
        continue
    m = re.match(r'^\| ([a-z0-9_]+)(?: \((low bits of ([a-z0-9_]+)|bit set: values OR together)\))? \| (\d+|-) \| (.+) \|$', line)
    if not m:
        continue
    values = []
    for item in m.group(5).split(','):
        item = item.strip()
        n, v = item.split('=', 1)
        v = v.split(' ')[0]
        values.append((n.strip(), int(v, 0)))
    enums[m.group(1)] = {'bits': None if m.group(4) == '-' else int(m.group(4)), 'values': values, 'parent': m.group(3)}

# ---- bit sets -----------------------------------------------------------------------------------------------------------------------------------
bitsets = {}
current = None
mode = None
for line in md:
    m = re.match(r'^## Bit set `([a-z0-9_]+)`$', line)
    if m:
        current = {'fields': [], 'variants': []}
        bitsets[m.group(1)] = current
        mode = None
        continue
    if current is None:
        continue
    if line.startswith('Fields'):
        mode = 'fields'
        continue
    if line.startswith('Variants:'):
        mode = 'variants'
        continue
    if mode == 'fields':
        m = re.match(r'^\| ([A-Za-z0-9_]+) \| ([a-z0-9_]+)(?:\((\d+)\))? \| ([^|]+) \| ([^|]*)\|$', line)
        if m and m.group(1) != 'Field':
            pieces = []
            for p in m.group(4).split(','):
                pm = re.match(r'^\s*[A-Za-z0-9_]+=(\d+)\.(\d+)(?::(\d+))?\s*$', p)
                assert pm, line
                byte, high = int(pm.group(1)), int(pm.group(2))
                low = int(pm.group(3)) if pm.group(3) else high
                assert 7 >= high >= low >= 0
                pieces.append((byte, high, low))
            assert len(pieces) <= MAX_PIECES, line
            tname = m.group(2)
            width = sum(h - l + 1 for _, h, l in pieces)
            if tname in value_types:
                bits, enc = value_types[tname]
            else:
                assert tname in enums, (line, tname)
                bits, enc = int(m.group(3)), 'Plain'
            assert bits == width, (line, bits, width)
            reserved = m.group(5).strip()
            current['fields'].append({'name': m.group(1), 'type': tname, 'enc': enc, 'pieces': pieces, 'bits': bits,
                                      'reserved': int(reserved, 0) if reserved else None})
    elif mode == 'variants':
        m = re.match(r'^\| ([A-Za-z0-9_]+) \| (\d+) \| ([^|]+) \| ([^|]+) \|$', line)
        if m and m.group(1) != 'Variant':
            fixed = []
            if m.group(3).strip() != '-':
                for item in m.group(3).split(','):
                    item = item.strip().replace(' (reserved)', '')
                    n, v = item.split('=')
                    fixed.append((n, v))
            free = []
            if m.group(4).strip() != '-':
                for item in m.group(4).split(','):
                    item = item.strip()
                    am = re.match(r'^([A-Za-z0-9_]+)\(([A-Za-z0-9_]+)\)$', item)
                    free.append((am.group(1), am.group(2)) if am else (item, item))
            current['variants'].append({'name': m.group(1), 'bytes': int(m.group(2)), 'fixed': fixed, 'free': free})

for b in BITSETS:
    assert b in bitsets and bitsets[b]['fields'] and bitsets[b]['variants'], b


def enum_values(tname):
    e = enums[tname]
    return dict(e['values'])


def field_mask(f):
    mask = 0
    for byte, high, low in f['pieces']:
        for bit in range(low, high + 1):
            mask |= 1 << (byte * 8 + bit)
    return mask


def fixed_value(f, text):
    if re.match(r'^(0b[01]+|0x[0-9a-fA-F]+|\d+)$', text):
        value = int(text, 0)
    else:
        assert f['type'] in enums, (f['name'], text)
        value = enum_values(f['type'])[text]
    # Enumerated values are stored as they are; value types with an encoding are fixed only at their stored value in the document.
    assert value < (1 << f['bits']), (f['name'], text)
    return value


# ---- output -------------------------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// The USC instruction encoding of the PowerVR Rogue (docs/Hardware/Imagination/PowerVrRogue.UscIsa.md): the enumerated field types, and',
       '// every bit set with its fields and variants. Generated by generate_usc.py beside this file from that document; change the document and',
       '// generate again, do not edit this file.',
       '//',
       '// A field is a list of pieces (byte, high bit, low bit), the first piece holding the most significant bits of the stored value. A variant',
       '// is one concrete encoding: its length in bytes, the fields fixed in it (stored values) and the fields it leaves free. Pack with',
       '// PvrRogueUsc.hpp, which applies each field type\'s encoding (Encoding) and checks every value.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::pvr_rogue::usc_isa {', '',
       '// How a field stores its value: Plain as it is; PosInc 1..4 as 0..3; PosWrap 1..16 with 16 as 0; Offset31 an even 32-bit value >> 1;',
       '// Mul4 a multiple of 4 >> 2.',
       'enum class Encoding : uint8_t { Plain, PosInc, PosWrap, Offset31, Mul4 };',
       'struct Piece { uint8_t byte; uint8_t high; uint8_t low; };',
       f'inline constexpr uint32_t kMaxPieces = {MAX_PIECES};',
       'struct FieldDef {',
       '  uint8_t bits;          // stored width',
       '  Encoding encoding;',
       '  uint8_t piece_count;',
       '  Piece pieces[kMaxPieces];',
       '  bool reserved;         // must hold reserved_value',
       '  uint32_t reserved_value;',
       '};',
       'struct FixedValue { uint8_t field; uint32_t value; };',
       'inline constexpr uint32_t kMaxFixed = 12;',
       'struct VariantDef {',
       '  uint8_t bytes;',
       '  bool usable;             // false: the document gives this variant fields past its length',
       '  uint8_t fixed_count;',
       '  FixedValue fixed[kMaxFixed];',
       '  uint64_t free_mask[2];   // a bit per field index of the bit set',
       '};',
       'enum class BitSet : uint8_t { ' + ', '.join(cname(b) for b in BITSETS) + ' };',
       '']

for tname, e in enums.items():
    if e['parent']:
        continue
    seen = set()
    items = []
    for n, v in e['values']:
        cn = cname(n)
        if cn in seen:
            continue
        seen.add(cn)
        items.append(f'{cn} = {v}')
    out.append(f'enum class {pascal(tname)} : uint32_t {{ {", ".join(items)} }};')
out.append('')

total_variants = 0
inconsistent = []   # variants whose fields reach past their stated length: emitted with bytes = 0 (unusable), listed in the header
for bname in BITSETS:
    b = bitsets[bname]
    fields = b['fields']
    assert len(fields) <= 128, bname
    index = {f['name']: i for i, f in enumerate(fields)}
    P = pascal(bname)
    out.append(f'// ---- bit set {bname} ----')
    out.append(f'enum class {P}Field : uint8_t {{ ' + ', '.join(f'{cname(f["name"])} = {i}' for i, f in enumerate(fields)) + ' };')
    out.append(f'inline constexpr FieldDef k{P}Fields[] = {{')
    for f in fields:
        pieces = ', '.join(f'{{{byte}, {high}, {low}}}' for byte, high, low in f['pieces'])
        out.append(f'    {{{f["bits"]}, Encoding::{f["enc"]}, {len(f["pieces"])}, {{{pieces}}}, {"true" if f["reserved"] is not None else "false"}, '
                   f'{f["reserved"] or 0}}},   // {f["name"]}')
    out.append('};')
    out.append(f'enum class {P}Variant : uint8_t {{ ' + ', '.join(f'{cname(v["name"])} = {i}' for i, v in enumerate(b['variants'])) + ' };')
    out.append(f'inline constexpr VariantDef k{P}Variants[] = {{')
    for v in b['variants']:
        total_variants += 1
        limit = (1 << (v['bytes'] * 8)) - 1
        reach = 0
        for n in [n for n, _ in v['fixed']] + [n for _, n in v['free']]:
            reach |= field_mask(fields[index[n]])
        if reach & ~limit:
            inconsistent.append(f'{bname}.{v["name"]}')
            out.append(f'    {{0, false, 0, {{}}, {{0, 0}}}},   // {v["name"]}: fields past its {v["bytes"]} bytes in the document; not usable')
            continue
        used = 0
        fixed = []
        for n, text in v['fixed']:
            assert n in index, (bname, v['name'], n)
            f = fields[index[n]]
            fixed.append((index[n], fixed_value(f, text)))
            assert (field_mask(f) & ~limit) == 0, (bname, v['name'], n)
            used |= field_mask(f)
        assert len(fixed) <= 12
        free = [0, 0]
        free_used = 0
        for alias, n in v['free']:
            assert n in index, (bname, v['name'], n)
            f = fields[index[n]]
            m = field_mask(f)
            assert (m & ~limit) == 0, (bname, v['name'], n)
            assert (m & free_used) == 0, (bname, v['name'], n, 'free fields overlap')
            free_used |= m
            i = index[n]
            free[i // 64] |= 1 << (i % 64)
        # A free field may share bits with a fixed one only where the fixed one is a narrower view of the same bits (none in the document):
        assert (free_used & used) == 0, (bname, v['name'], 'free and fixed fields overlap')
        fixed_text = ', '.join(f'{{{i}, {val}}}' for i, val in fixed)
        out.append(f'    {{{v["bytes"]}, true, {len(fixed)}, {{{fixed_text}}}, {{0x{free[0]:X}ull, 0x{free[1]:X}ull}}}},   // {v["name"]}')
    out.append('};')
    out.append('')

out.append('// Variants the document lists with fields past their stated length (usable = false above): ' + (', '.join(inconsistent) or 'none') + '.')
out.append(f'inline constexpr uint32_t kUnusableVariants = {len(inconsistent)};')
out.append('')
out.append('}  // namespace hardware::pvr_rogue::usc_isa')
out.append('')
open(os.path.join(here, 'PvrRogueUscIsa.hpp'), 'w').write('\n'.join(out))
print(f'PvrRogueUscIsa.hpp: {len(enums)} enumerated types, {len(BITSETS)} bit sets, '
      f'{sum(len(bitsets[b]["fields"]) for b in BITSETS)} fields, {total_variants} variants')
