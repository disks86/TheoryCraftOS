#!/usr/bin/env python3
# Writes AgxInitValues.hpp from docs/Hardware/Apple/Agx.Firmware.md section 12 (the value of every InitData field the driver sets at
# start-up). Run from anywhere, after generate_layouts.py:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Apple/Agx/generate_initvalues.py
#
# Each row becomes an init::Value: the field (from AgxFirmwareLayouts.hpp), a mask of the combinations whose condition holds, and what
# to write: a literal (integers as they are, floats as IEEE single bits), an array literal (kArrayPool), a byte or element fill, a named
# quantity (an expression of the per-chip configuration, the identity or the power configuration, computed by AgxInitData.cpp: the
# enumerator's comment is the document's expression), the GPU address of another InitData object, or a structure the driver computes in
# code (section 8.4). Rows whose value is 0 are kept as Zero: memory is zeroed before it is written.
import os, re, struct
root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Apple/Agx.Firmware.md')).read()
section = md[md.index('## 12. Initialisation values'):md.index('## 13. Command field values')]
layouts = open(os.path.join(root, 'AgxFirmwareLayouts.hpp')).read()

GPU_OF = [13, 14, 13, 14, 15]
VERSION_OF = [0, 1, 5, 5, 5]
NAMES = {'G13': 13, 'G14': 14, 'G14X': 15, 'V12_3': 0, 'V12_4': 1, 'V13_0B4': 2, 'V13_2': 3, 'V13_3': 4, 'V13_5': 5}
def mask_of(condition):
    if not condition:
        return 0x1F
    expr = re.sub(r'\b(G14X|G13|G14|V\d+_\w+)\b', lambda m: str(NAMES[m.group(1)]), condition)
    return sum(1 << c for c in range(5) if eval(expr, {'__builtins__': {}}, {'G': GPU_OF[c], 'V': VERSION_OF[c]}))

# The fields of each initdata structure and their types (from the generated layouts).
fields = {}
for m in re.finditer(r'struct (\w+) \{\n(.*?)\n\};', layouts[layouts.index('namespace initdata {'):], re.S):
    fields[m.group(1)] = {f.group(1): f.group(2) for f in re.finditer(r'Field (\w+)\{.*?// (.+)', m.group(2))}

def f32(text):
    return struct.unpack('<I', struct.pack('<f', float(text)))[0]

def ident(expr):
    e = expr.strip().strip('()').replace('pwr .', 'pwr.')
    e = e.replace('1.0 - ', 'one_minus ').replace(' * ', ' times ').replace(' / ', ' over ').replace(' << ', ' shl ').replace(' - ', ' minus ')
    e = re.sub(r'^-', 'negative ', e)
    e = re.sub(r'\b1u64\b', 'one', e).replace(' & !', ' and_not ')
    e = re.sub(r'\b0\.95\b', 'n0_95', e)
    e = re.sub(r'\b(\d+)\b', r'n\1', e)
    e = re.sub(r'[^A-Za-z0-9_]+', '_', e).strip('_')
    return e

quantities = {}   # identifier -> expression
objects = []
pool = []
tables = []
for m in re.finditer(r'### 12\.\d+ (\w+)\n\n\| Field \| Condition \| Value \|\n\|---\|---\|---\|\n(.*?)(?=\n\n|\Z)', section, re.S):
    name = m.group(1)
    assert name in fields, name
    rows = []
    for line in m.group(2).splitlines():
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        field, condition, value = cells[0].strip('`'), cells[1], cells[2]
        cpp = 'reserved' + field[1:] if field.startswith('__') else field
        ty = fields[name].get(cpp)
        assert ty is not None, (name, field)
        is_float = ty in ('F32',) or re.match(r'Array<[^,]+, F32>$', ty) is not None
        mask = mask_of(condition)
        kind, literal, ident_id = 'Zero', 0, 0
        v = value.strip('`').strip()
        if v in ('0', '0x0') or value == '= `None`':
            kind = 'Zero'
        elif re.match(r'^-?(0x[0-9a-f]+|\d+)$', v):
            n = int(v, 16) if 'x' in v else int(v)
            if is_float:
                kind, literal = 'Float', f32(n)
            else:
                kind, literal = 'Integer', n & 0xFFFFFFFFFFFFFFFF
        elif re.match(r'^-?\d+\.\d+$', v):
            assert is_float, (name, field)
            kind, literal = 'Float', f32(v)
        elif v.startswith('['):
            items = [int(x.strip(), 16) if 'x' in x else int(x) for x in v.strip('[]').split(',')]
            kind, literal, ident_id = 'Array', len(items), len(pool)
            pool.extend(items)
        elif re.match(r'^= `Array::new\(\[(0x[0-9a-f]+|\d+); *(\d+)\]\)`$', value):
            fm = re.match(r'^= `Array::new\(\[(0x[0-9a-f]+|\d+); *(\d+)\]\)`$', value)
            kind, literal, ident_id = 'Fill', int(fm.group(1), 0), int(fm.group(2))
        elif value.startswith('GPU address of the `'):
            obj = re.match(r'GPU address of the `([\w.]+)` object', value).group(1).replace('.', '_')
            if obj not in objects:
                objects.append(obj)
            kind, ident_id = 'Object', objects.index(obj)
        elif value.startswith('structure') or value.startswith('level 0:') or 'Default::default()' in value or '.map(Array::new)' in value:
            kind = 'Computed'
        elif value.startswith('= `'):
            expr = value[3:].rstrip('`').strip()
            q = ident(expr)
            assert quantities.get(q, expr) == expr or ident(quantities[q]) == q, (q, expr)
            quantities.setdefault(q, expr)
            kind, ident_id = 'Quantity', list(quantities).index(q)
        else:
            raise SystemExit('unrecognised value: %s %s %s' % (name, field, value))
        rows.append((cpp, mask, kind, is_float, ident_id, literal, value))
    tables.append((name, rows))

assert [t[0] for t in tables] == ['HwDataShared1', 'HwDataShared2', 'HwDataA', 'HwDataA130Extra', 'HwDataB', 'Globals', 'GpuGlobalStatsFrag',
                                   'RuntimePointers', 'RuntimeScratch', 'UatLevelInfo', 'InitData'], [t[0] for t in tables]

LICENSE = open(os.path.join(root, 'generate_tables.py')).read().split("LICENSE = '''", 1)[1].split("'''", 1)[0]
out = [LICENSE, '',
'// The initial value of every InitData field the AGX driver sets: docs/Hardware/Apple/Agx.Firmware.md section 12, generated from it by',
'// generate_initvalues.py beside this file (do not edit). Fields not listed are zero. AgxInitData.cpp applies the tables and computes the',
'// quantities (Agx.md 8.5) and the structures of Agx.md 8.4 that the document gives as driver steps.',
'#pragma once', '#include <stdint.h>', '#include "AgxFirmwareLayouts.hpp"', '', 'namespace hardware::agx::init {', '',
'enum class Kind : uint8_t {',
'  Zero,       // 0: nothing to write (the structure is zeroed first)',
'  Integer,    // `literal`',
'  Float,      // `literal` is the IEEE single bit pattern',
'  Array,      // kArrayPool[id .. id + literal), one per element',
'  Fill,       // `literal` in each of the first `id` elements',
'  Quantity,   // the Quantity `id`',
'  Object,     // the GPU address of the Object `id`',
'  Computed,   // a structure or value AgxInitData.cpp builds itself',
'};', '',
'enum class Quantity : uint16_t {']
for i, (q, expr) in enumerate(quantities.items()):
    out.append('  %s,   // %s' % (q, expr.replace('\\', '')))
out += ['  Count,', '};', '', 'enum class Object : uint8_t {']
for o in objects:
    out.append('  %s,' % o)
out += ['  Count,', '};', '',
'struct Value {',
'  const fw::Field* field;',
'  uint8_t combinations;   // bit c: the row applies to fw::Combination c',
'  Kind kind;',
'  bool float_field;       // the field (or its elements) is an F32',
'  uint16_t id;',
'  uint64_t literal;',
'};', '']
out.append('inline constexpr uint64_t kArrayPool[] = {%s};' % ', '.join('0x%X' % v for v in pool))
out.append('')
for name, rows in tables:
    out.append('inline constexpr Value k%s[] = {' % name)
    for cpp, mask, kind, is_float, ident_id, literal, value in rows:
        out.append('    {&fw::initdata::%s::%s, 0x%02X, Kind::%s, %s, %d, 0x%XULL},   // %s' % (name, cpp, mask, kind, 'true' if is_float else 'false', ident_id, literal, value.replace('\\', '')))
    out.append('};')
    out.append('')
out.append('}  // namespace hardware::agx::init')
out.append('')
open(os.path.join(root, 'AgxInitValues.hpp'), 'w').write('\n'.join(out))
print('AgxInitValues.hpp: %d tables, %d rows, %d quantities, %d objects' % (len(tables), sum(len(r) for _, r in tables), len(quantities), len(objects)))
