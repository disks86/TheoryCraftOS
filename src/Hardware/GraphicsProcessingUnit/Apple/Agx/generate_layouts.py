#!/usr/bin/env python3
# Writes AgxFirmwareLayouts.hpp from docs/Hardware/Apple/Agx.Firmware.md sections 1 to 10 (the firmware structure layouts of the five
# accepted firmware/GPU combinations). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Apple/Agx/generate_layouts.py
#
# Every structure becomes a C++ struct of static constexpr fw::Field members in the namespace of its source file (`fw/vertex.rs` ->
# fw::vertex). A field's offset and extent are given per combination (kAbsent where its condition does not hold); the extent is the
# Size column of a fixed table, or the distance to the next present field (or the end of the structure) in a per-combination table.
# `element` is the width of one scalar (1, 2, 4 or 8 bytes; 0 for a composite) and `count` the number of such elements.
# The generator checks each scalar width and each nested structure's size against the extent it was given.
import os, re
root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Apple/Agx.Firmware.md')).read()
start = md.index('## 1. Event and notifier structures'); end = md.index('## 11. Per-chip configuration')
section = md[start:end]
COMBOS = ['G13 12.3', 'G14 12.4', 'G13 13.5', 'G14 13.5', 'G14X 13.5']
ABSENT = 0xFFFFFFFF
CPP_KEYWORDS = {'register', 'default', 'int', 'long', 'short', 'float', 'double', 'char', 'class', 'struct', 'union', 'switch', 'case',
                'new', 'delete', 'this', 'template', 'typename', 'private', 'public', 'protected', 'operator', 'auto', 'signed', 'unsigned'}

SCALAR = {'u8': 1, 'i8': 1, 'bool': 1, 'u16': 2, 'i16': 2, 'u32': 4, 'i32': 4, 'U32': 4, 'F32': 4, 'AtomicU32': 4, 'AtomicI32': 4,
          'EventValue': 4, 'CommandType': 4, 'Priority': 4, 'PipeType': 4, 'u64': 8, 'U64': 8, 'AtomicU64': 8}

def num(text):
    text = text.strip()
    return int(text, 16) if text.lower().startswith('0x') else int(text)

# --- parse
structs = []          # (namespace, name, sizes[5], fields)
namespace = None
current = None
for line in section.splitlines():
    m = re.match(r'Source file: `fw/(\w+)\.rs`', line)
    if m:
        namespace = m.group(1)
        continue
    m = re.match(r'### [\d.]+ (\w+)$', line)
    if m:
        current = {'ns': namespace, 'name': m.group(1), 'sizes': None, 'fields': [], 'fixed': None}
        structs.append(current)
        continue
    if current is None:
        continue
    m = re.match(r'Size (0x[0-9a-f]+) bytes, alignment (\d+)\.', line)
    if m:
        current['sizes'] = [int(m.group(1), 16)] * 5
        continue
    m = re.match(r'Size per combination: (.+)\.$', line)
    if m:
        sizes = re.findall(r'(G1[34]X? 1[23]\.\d) (0x[0-9a-f]+)', m.group(1))
        assert [s[0] for s in sizes] == COMBOS, line
        current['sizes'] = [int(s[1], 16) for s in sizes]
        continue
    if line.startswith('| Offset |'):
        current['fixed'] = True
        continue
    if line.startswith('| Field | Type | Condition'):
        current['fixed'] = False
        continue
    if not line.startswith('| ') or line.startswith('|---'):
        continue
    cells = [c.strip() for c in line.strip().strip('|').split('|')]
    if current['fixed']:
        offset, size, name, ty = num(cells[0]), num(cells[1]), cells[2].strip('`'), cells[3].strip('`')
        current['fields'].append({'name': name, 'type': ty, 'offsets': [offset] * 5, 'extent': [size] * 5})
    else:
        assert len(cells) == 8, line
        name, ty = cells[0].strip('`'), cells[1].strip('`')
        offsets = [ABSENT if c == '-' else num(c) for c in cells[3:8]]
        current['fields'].append({'name': name, 'type': ty, 'offsets': offsets, 'extent': None, 'condition': cells[2]})

# Conditions (G13 < G14 < G14X, V12_3 < ... < V13_5) per combination.
GPU_OF = [13, 14, 13, 14, 15]
VERSION_OF = [0, 1, 5, 5, 5]
NAMES = {'G13': 13, 'G14': 14, 'G14X': 15, 'V12_3': 0, 'V12_4': 1, 'V13_0B4': 2, 'V13_2': 3, 'V13_3': 4, 'V13_5': 5}
def holds(condition, c):
    if not condition:
        return True
    expr = re.sub(r'\b(G14X|G13|G14|V\d+_\w+)\b', lambda m: str(NAMES[m.group(1)]), condition)
    return bool(eval(expr, {'__builtins__': {}}, {'G': GPU_OF[c], 'V': VERSION_OF[c]}))

# A name listed twice with exclusive conditions (RunWorkQueueMsg's two paddings, which the document's table shows present everywhere)
# becomes one field: each combination takes the entry whose condition holds there.
for s in structs:
    if s['fixed']:
        continue
    merged, seen = [], {}
    for f in s['fields']:
        if f['name'] not in seen:
            seen[f['name']] = f
            merged.append(f)
            f['choices'] = [f]
        else:
            seen[f['name']]['choices'].append(f)
    for f in merged:
        if len(f['choices']) == 1:
            continue
        offsets, types = [], []
        for c in range(5):
            chosen = [g for g in f['choices'] if holds(g['condition'], c)]
            assert len(chosen) == 1, (s['name'], f['name'], c)
            offsets.append(chosen[0]['offsets'][c])
            types.append(chosen[0]['type'])
        f['offsets'] = offsets
        f['types'] = types
    s['fields'] = merged

for s in structs:
    for f in s['fields']:
        if s['fixed'] or 'types' in f:
            continue
        for c in range(5):
            assert holds(f['condition'], c) == (f['offsets'][c] != ABSENT), (s['name'], f['name'], c)

assert len(structs) == 85, len(structs)
for s in structs:
    assert s['sizes'] is not None and s['fields'], s['name']

# Extents of the per-combination tables: the distance to the next present field.
for s in structs:
    if s['fixed']:
        continue
    for c in range(5):
        present = sorted((f['offsets'][c], i) for i, f in enumerate(s['fields']) if f['offsets'][c] != ABSENT)
        for k, (offset, i) in enumerate(present):
            nxt = present[k + 1][0] if k + 1 < len(present) else s['sizes'][c]
            assert nxt >= offset, (s['name'], s['fields'][i]['name'])
            s['fields'][i].setdefault('extents', [0] * 5)[c] = nxt - offset
    for f in s['fields']:
        f['extent'] = f.get('extents', [0] * 5)

by_name = {}
for s in structs:
    by_name.setdefault(s['name'], []).append(s)

def struct_of(ty, ns):
    name = ty.split('<')[0].split('::')[-1]
    candidates = by_name.get(name, [])
    for s in candidates:
        if s['ns'] == ns:
            return s
    return candidates[0] if len(candidates) == 1 else None

def split_array(ty):
    inner = ty[len('Array<'):-1]
    count, elem = inner.split(',', 1)
    return count.strip(), elem.strip()

def shape(ty, ns, c, extent):
    """(element width, count, nested struct or None) for type `ty` in combination c filling `extent` bytes. An array whose length is a
    named constant (MAX_ATTACHMENTS, IO_MAPPING_COUNT, MAX_CORES_PER_CLUSTER) takes the length that fills the extent."""
    e, k, nested = shape_open(ty, ns, c)
    if k is None:
        each = nested['sizes'][c] if nested is not None else e
        k = extent // each if each else 0
    return e, k, nested

def shape_open(ty, ns, c):
    """Like shape(), with count None for a length given by a named constant (then a multiple of the returned unit)."""
    if ty in SCALAR:
        return SCALAR[ty], 1, None
    if ty.startswith(('GpuPointer<', 'GpuWeakPointer<', 'Option<GpuPointer<', 'Option<GpuWeakPointer<', 'op::')):
        return (4 if ty.startswith('op::') else 8), 1, None
    if ty.startswith('PhantomData<'):
        return 0, 0, None
    if ty.startswith('Pad<'):
        inner = ty[4:-1].strip('{} ')
        n = eval(inner, {'__builtins__': {}}) if not inner.startswith('0x') else int(inner, 16)
        return 1, int(n), None
    m = re.match(r'\[(.+); *(\w+)\]$', ty)
    if m:
        return shape_open('Array<%s, %s>' % (m.group(2), m.group(1)), ns, c)
    if ty.startswith('Array<'):
        count, elem = split_array(ty)
        e, k, nested = shape_open(elem, ns, c)
        n = num(count) if re.match(r'(0x)?[0-9a-f]+$', count) else None
        if n is None or k is None:
            return e, None, nested
        return e, n * k, nested
    if ty.startswith('ChannelRing<'):
        return 0, 1, struct_of('ChannelRing', ns)
    nested = struct_of(ty, ns)
    assert nested is not None, ty
    return 0, 1, nested

# Fixed tables of structures whose size varies (Notifier holds a NotifierState): the Size column is one combination's; a nested
# structure's field takes that structure's size in each combination.
for s in structs:
    if not s['fixed'] or len(set(s['sizes'])) == 1:
        continue
    for f in s['fields']:
        e, k, nested = shape(f['type'], s['ns'], 0, f['extent'][0])
        if nested is not None and len(set(nested['sizes'])) > 1 and k:
            f['extent'] = [nested['sizes'][c] * k for c in range(5)]
    for c in range(5):
        last = max(f['offsets'][c] + f['extent'][c] for f in s['fields'])
        assert last <= s['sizes'][c], (s['name'], c)

# No two fields overlap and every field lies inside its structure, in every combination.
for s in structs:
    for c in range(5):
        present = sorted((f['offsets'][c], f['extent'][c], f['name']) for f in s['fields'] if f['offsets'][c] != ABSENT)
        for k, (offset, extent, name) in enumerate(present):
            limit = present[k + 1][0] if k + 1 < len(present) else s['sizes'][c]
            assert offset + extent <= limit, (s['name'], name, c)

def cpp_name(name):
    if name.startswith('__'):
        return 'reserved' + name[1:]   # `__pad0` -> `reserved_pad0`: names with two leading underscores are the compiler's
    return name + '_' if name in CPP_KEYWORDS else name

LICENSE = open(os.path.join(root, 'generate_tables.py')).read().split("LICENSE = '''", 1)[1].split("'''", 1)[0]
out = [LICENSE, '',
'// The firmware structure layouts of the AGX GPU: every structure of docs/Hardware/Apple/Agx.Firmware.md sections 1 to 10, with its',
'// size and the offset of each field for the five accepted firmware/GPU combinations (Agx.md 8.1). Generated from that document by',
'// generate_layouts.py beside this file, so that the two cannot drift: change the document and generate again; do not edit this file.',
'// Fields are written through AgxFirmwareWriter (AgxFirmwareStruct.hpp), which checks every access against these tables.',
'#pragma once', '#include <stdint.h>', '', 'namespace hardware::agx::fw {', '',
'inline constexpr uint32_t kCombinations = 5;',
'// The column order of the document: G13 12.3, G14 12.4, G13 13.5, G14 13.5, G14X 13.5.',
'enum class Combination : uint8_t { G13_V12_3, G14_V12_4, G13_V13_5, G14_V13_5, G14X_V13_5 };',
'inline constexpr uint32_t kAbsent = 0xFFFFFFFFu;', '',
'struct Field {',
'  uint32_t offset[kCombinations];   // kAbsent where the field\'s condition does not hold',
'  uint32_t extent[kCombinations];   // bytes the field covers (0 where absent)',
'  uint32_t count[kCombinations];    // elements: 1 for a scalar or one nested structure, 0 where absent',
'  uint8_t element;                  // width of one scalar element: 1, 2, 4 or 8; 0 for a nested structure',
'  constexpr bool present(Combination c) const { return offset[static_cast<uint8_t>(c)] != kAbsent; }',
'  constexpr uint32_t at(Combination c) const { return offset[static_cast<uint8_t>(c)]; }',
'  constexpr uint32_t bytes(Combination c) const { return extent[static_cast<uint8_t>(c)]; }',
'  constexpr uint32_t elements(Combination c) const { return count[static_cast<uint8_t>(c)]; }',
'};', '',
'struct Layout {',
'  uint32_t size[kCombinations];',
'  constexpr uint32_t bytes(Combination c) const { return size[static_cast<uint8_t>(c)]; }',
'};', '']

def arr(vals):
    return '{' + ', '.join('0x%X' % v if v != ABSENT else 'kAbsent' for v in vals) + '}'

current_ns = None
count_fields = 0
for s in structs:
    if s['ns'] != current_ns:
        if current_ns is not None:
            out.append('}  // namespace %s' % current_ns)
            out.append('')
        current_ns = s['ns']
        out.append('namespace %s {' % current_ns)
        out.append('')
    out.append('struct %s {' % s['name'])
    out.append('  static constexpr Layout kLayout{%s};' % arr(s['sizes']))
    names = set()
    for f in s['fields']:
        n = cpp_name(f['name'])
        assert n not in names, (s['name'], n)
        names.add(n)
        element, counts = None, [0] * 5
        for c in range(5):
            if f['offsets'][c] == ABSENT:
                continue
            e, k, nest = shape(f.get('types', [f['type']] * 5)[c], s['ns'], c, f['extent'][c])
            if nest is not None:
                assert nest['sizes'][c] * k <= f['extent'][c], (s['name'], f['name'], c, nest['sizes'][c], k, f['extent'][c])
            else:
                assert e * k <= f['extent'][c], (s['name'], f['name'], c, e, k, f['extent'][c])
            if element is None:
                element = e
            assert e == element, (s['name'], f['name'])
            counts[c] = k
        extent = [0 if f['offsets'][c] == ABSENT else f['extent'][c] for c in range(5)]
        out.append('  static constexpr Field %s{%s, %s, %s, %d};   // %s' % (n, arr(f['offsets']), arr(extent), arr(counts), element, f['type']))
        count_fields += 1
    out.append('};')
    out.append('')
out.append('}  // namespace %s' % current_ns)
out.append('')
out.append('inline constexpr uint32_t kStructureCount = %d, kFieldCount = %d;' % (len(structs), count_fields))
out.append('')
out.append('}  // namespace hardware::agx::fw')
out.append('')
open(os.path.join(root, 'AgxFirmwareLayouts.hpp'), 'w').write('\n'.join(out))
print('AgxFirmwareLayouts.hpp: %d structures, %d fields' % (len(structs), count_fields))
