#!/usr/bin/env python3
# Writes MaliBifrostDescriptors.hpp from docs/Hardware/Arm/MaliBifrost.Descriptors.md: every enumeration (values per architecture), every structure
# (size, alignment and each field's bit position, width, storage encoding and default, in the v6 and the v7 layout where they differ) and every
# aggregate (the byte offset of each section). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_descriptors.py           (writes the header)
#   python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_descriptors.py --check   (exit 1 if the header is out of date)
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Arm/MaliBifrost.Descriptors.md'), encoding='utf-8').read().splitlines()

# --- Split by level-2 part (Enumerations, Structures, Aggregates) and level-3 item.
parts = {}
part = None
item = None
for line in md:
    m2 = re.match(r'## (.*)$', line)
    m3 = re.match(r'### (.*)$', line)
    if m2:
        part = m2.group(1).strip()
        parts[part] = []
        item = None
        continue
    if m3 and part is not None:
        item = [m3.group(1).strip(), []]
        parts[part].append(item)
        continue
    if item is not None:
        item[1].append(line)

def snake(name):
    s = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    return s

def constant(name):
    words = [w for w in re.split(r'[^A-Za-z0-9]+', name) if w]
    text = ''.join(w[:1].upper() + w[1:] for w in words)
    return 'k' + text

def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]

def tables(lines):
    # Each table as its rows (without header and rule), together with the text line that came before it.
    out = []
    current = None
    label = ''
    for line in lines:
        if line.startswith('|'):
            if line.startswith('|---') or line.startswith('|-'):
                continue
            if current is None:
                current = [label, [], True]   # the first row is the header
                out.append(current)
                continue
            current[1].append(cells(line))
        else:
            current = None
            if line.strip():
                label = line.strip()
    return out

def availability(lines):
    for line in lines:
        t = line.strip()
        if t.startswith('Same in v6 and v7'):
            return 'both'
        if t.startswith('Differs between v6 and v7'):
            return 'differs'
        if t.startswith('v6 only'):
            return 'v6'
        if t.startswith('v7 only'):
            return 'v7'
    raise SystemExit('no availability line')

# --- Enumerations.
enums = []   # (name, {'v6': [(value, name)], 'v7': [...]})
for name, lines in parts['Enumerations']:
    avail = availability(lines)
    t = tables(lines)
    assert len(t) == 1, name
    per = {'v6': [], 'v7': []}
    for row in t[0][1]:
        value = int(row[0], 0)
        if avail == 'differs':
            for arch, text in (('v6', row[1]), ('v7', row[2])):
                if text != '(none)':
                    per[arch].append((value, text))
        else:
            for arch in ('v6', 'v7'):
                if avail in ('both', arch):
                    per[arch].append((value, row[1]))
    enums.append((name, avail, per))
assert len(enums) == 53, len(enums)
enum_by_name = {name: per for name, _, per in enums}

# --- Structures.
def parse_bits(text):
    m = re.match(r'(\d+):(\d+)(?:\.\.(?:(\d+):)?(\d+))?$', text)
    assert m, text
    w0, b0 = int(m.group(1)), int(m.group(2))
    if m.group(4) is None:
        return w0 * 32 + b0, 1
    w1 = int(m.group(3)) if m.group(3) is not None else w0
    b1 = int(m.group(4))
    start, end = w0 * 32 + b0, w1 * 32 + b1
    return start, end - start + 1

def encoding(text):
    m = re.search(r'stored as value >> (\d+)', text)
    if m:
        return 'Shifted', int(m.group(1))
    if 'stored as value - 1' in text:
        return 'MinusOne', 0
    if 'stored as log2(value)' in text:
        return 'Log2', 0
    if text.startswith('value = (2*odd+1) << shift'):
        return 'Padded', 0
    return 'Plain', 0

def resolve_default(default, typ, arch):
    if default == '':
        return None
    if default == 'true':
        return 1
    if default == 'false':
        return 0
    if re.match(r'^-?\d+$', default):
        return int(default)
    if re.match(r'^0x[0-9A-Fa-f]+$', default):
        return int(default, 16)
    if default in ('0.0', '0'):
        return 0
    m = re.match(r'\[(.*)\]\(#.*\)$', typ)
    if m and m.group(1) in enum_by_name:
        for value, text in enum_by_name[m.group(1)][arch]:
            if text == default:
                return value
    return None   # a symbolic default the document defines only in words (left to the code that fills the field)

def parse_layout(rows, arch):
    fields = []
    seen = {}
    for row in rows:
        bits, byte, width, fname, typ, default, enc = row[:7]
        start, w = parse_bits(bits)
        assert w == int(width), (fname, bits, width)
        kind, shift = encoding(enc)
        ident = constant(fname)
        if ident in seen:
            seen[ident] += 1
            ident = '%s%d' % (ident, seen[ident])
        else:
            seen[ident] = 1
        fields.append((ident, start, w, kind, shift, resolve_default(default, typ, arch), fname))
    return fields

def size_align(lines):
    size = align = None
    for line in lines:
        m = re.search(r'Size (\d+) bytes', line)
        if m:
            size = int(m.group(1))
        m = re.search(r'alignment (\d+) bytes', line)
        if m:
            align = int(m.group(1))
    return size, align

structs = []   # (name, avail, {'v6': (size, align, fields), 'v7': ...})
for name, lines in parts['Structures']:
    avail = availability(lines)
    if avail == 'differs':
        # Two layouts, introduced by "v6 (...) layout:" and "v7 (...) layout:".
        idx6 = next(i for i, l in enumerate(lines) if l.startswith('v6 (') and l.rstrip().endswith('layout:'))
        idx7 = next(i for i, l in enumerate(lines) if l.startswith('v7 (') and l.rstrip().endswith('layout:'))
        per = {}
        for arch, a, b in (('v6', idx6, idx7), ('v7', idx7, len(lines))):
            part_lines = lines[a:b]
            t = tables(part_lines)
            size, align = size_align(part_lines)
            per[arch] = (size, align, parse_layout(t[0][1], arch) if t else [])
    else:
        t = tables(lines)
        size, align = size_align(lines)
        per = {}
        for arch in ('v6', 'v7'):
            if avail in ('both', arch):
                per[arch] = (size, align, parse_layout(t[0][1], arch) if t else [])
    structs.append((name, avail, per))
assert len(structs) == 61, len(structs)
struct_size = {}
for name, avail, per in structs:
    for arch, (size, _, _) in per.items():
        struct_size[(name, arch)] = size

aggregates = []
for name, lines in parts['Aggregates']:
    if not any(l.startswith('|') for l in lines):
        continue
    size, align = size_align(lines)
    m = None
    for line in lines:
        m = re.search(r'Aggregate, (?:size (\d+) bytes, )?alignment (\d+) bytes', line) or m
    t = tables(lines)
    sections = []
    for row in t[0][1]:
        target = re.match(r'\[(.*)\]\(#.*\)$', row[2]).group(1)
        sections.append((constant(row[1]), int(row[0]), target))
    aggregates.append((name, size, align, sections))
assert len(aggregates) == 7, len(aggregates)

# --- Emit.
out = []
out.append('''// The in-memory descriptors of an Arm Mali Bifrost GPU (job manager): every enumeration, structure and aggregate of
// docs/Hardware/Arm/MaliBifrost.Descriptors.md, in the v6 layout (Mali-G71, G72) and the v7 layout (G31, G51, G52, G76).
// Generated from that document by generate_descriptors.py beside this file, so that the two cannot drift: change the document and generate
// again; do not edit this file.
//
// A field is its first bit counted from the start of the structure (word * 32 + bit), its width, how a value is stored in it, and the default the
// document gives (has_default false: none, or one the document defines only in words). Packing and unpacking: MaliBifrostDescriptorPack.hpp.
// Items the two architectures share are in desc::common and visible as desc::v6::... and desc::v7::...; items that differ or exist in one only
// are in desc::v6 or desc::v7 alone.
#pragma once
#include <stdint.h>

namespace hardware::mali_bifrost::desc {

// How a field stores its value (the "Encoding" column of the document).
enum class Encoding : uint8_t {
  Plain,      // the value itself
  MinusOne,   // value - 1
  Shifted,    // value >> shift, the low `shift` bits of the value must be zero (an aligned address or size)
  Log2,       // log2(value), the value a power of two
  Padded,     // (2 * odd + 1) << shift: bits [4:0] shift, bits [7:5] odd
};

struct DescField {
  uint16_t bit;        // first bit, from the start of the structure
  uint8_t width;       // in bits (at most 64)
  Encoding encoding;
  uint8_t shift;       // for Encoding::Shifted
  bool has_default;
  uint64_t default_value;   // the logical value (before the encoding)
};

struct AggregateSection {
  uint32_t offset;   // bytes from the start of the aggregate
};
''')

def emit_enum(name, values, indent=''):
    lines = ['%s// %s' % (indent, name), '%snamespace %s {' % (indent, snake(name))]
    seen = {}
    for value, text in values:
        ident = constant(text)
        if ident == 'k':
            ident = 'kValue'
        if ident in seen:
            ident = '%s_%d' % (ident, value)
        seen[ident] = 1
        lines.append('%sinline constexpr uint32_t %s = %d;' % (indent, ident, value))
    lines.append('%s}  // namespace %s' % (indent, snake(name)))
    return lines

def emit_struct(name, size, align, fields, indent=''):
    lines = ['%s// %s' % (indent, name), '%snamespace %s {' % (indent, snake(name))]
    if size is not None:
        lines.append('%sinline constexpr uint32_t kSize = %d;' % (indent, size))
    lines.append('%sinline constexpr uint32_t kAlign = %d;' % (indent, align if align is not None else 4))
    for ident, start, w, kind, shift, default, fname in fields:
        if ident in ('kSize', 'kAlign'):
            ident += 'Field'   # (a field called Size or Align: the structure's own constants keep the name)
        if w > 64:
            # A nested structure larger than a value: its byte offset and size (pack it through a subview).
            assert start % 8 == 0 and w % 8 == 0, (name, fname)
            lines.append('%sinline constexpr uint32_t %sByte = %d, %sBytes = %d;   // %s (nested structure)' % (indent, ident, start // 8, ident, w // 8, fname))
            continue
        lines.append('%sinline constexpr DescField %s{%d, %d, Encoding::%s, %d, %s, %s};   // %s' % (
            indent, ident, start, w, kind, shift, 'true' if default is not None else 'false',
            ('0x%X' % default) if default is not None and default >= 0 else ('%d' % default if default is not None else '0'), fname))
        if size is not None:
            assert start + w <= size * 8, (name, fname)
        assert w <= 64, (name, fname)
    lines.append('%s}  // namespace %s' % (indent, snake(name)))
    return lines

common, only = {'v6': [], 'v7': []}, None
out.append('// ---------------------------------------------------------------- shared by v6 and v7')
out.append('namespace common {')
for name, avail, per in enums:
    if avail == 'both':
        out += emit_enum(name, per['v6'])
for name, avail, per in structs:
    if avail == 'both':
        size, align, fields = per['v6']
        out += emit_struct(name, size, align, fields)
for name, size, align, sections in aggregates:
    total = size
    if total is None:
        off, target = sections[-1][1], sections[-1][2]
        total = off + struct_size[(target, 'v6')]
    out.append('// %s (aggregate)' % name)
    out.append('namespace %s {' % snake(name))
    out.append('inline constexpr uint32_t kSize = %d;' % total)
    out.append('inline constexpr uint32_t kAlign = %d;' % align)
    for ident, off, target in sections:
        out.append('inline constexpr uint32_t %s = %d;   // %s' % (ident, off, target))
    out.append('}  // namespace %s' % snake(name))
out.append('}  // namespace common')

for arch, title in (('v6', 'v6 (Mali-G71, G72)'), ('v7', 'v7 (Mali-G31, G51, G52, G76)')):
    out.append('')
    out.append('// ---------------------------------------------------------------- %s' % title)
    out.append('namespace %s {' % arch)
    out.append('using namespace common;')
    for name, avail, per in enums:
        if avail in ('differs', arch):
            out += emit_enum(name, per[arch])
    for name, avail, per in structs:
        if avail in ('differs', arch):
            size, align, fields = per[arch]
            out += emit_struct(name, size, align, fields)
    out.append('}  // namespace %s' % arch)

out.append('')
out.append('inline constexpr uint32_t kEnumerationCount = %d, kStructureCount = %d, kAggregateCount = %d;' % (len(enums), len(structs), len(aggregates)))
out.append('')
out.append('}  // namespace hardware::mali_bifrost::desc')
out.append('')

license = open(os.path.join(here, 'MaliBifrostRegisters.hpp'), encoding='utf-8').read().split('*/', 1)[0] + '*/\n\n'
text = license + '\n'.join(out)
target = os.path.join(here, 'MaliBifrostDescriptors.hpp')
if len(sys.argv) > 1 and sys.argv[1] == '--check':
    sys.exit(0 if open(target, encoding='utf-8').read() == text else 1)
open(target, 'w', encoding='utf-8').write(text)
