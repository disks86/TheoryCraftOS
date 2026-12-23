#!/usr/bin/env python3
# Writes the generated tables of the NvTuring unit from the companion files of docs/Hardware/Nvidia/TuringAndLater.md, so that the
# tables and the document cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/generate_tables.py
#
#   NvTuringMethods.hpp  every method of TuringAndLater.Commands.md: host, 3D, compute, inline-to-memory, copy and NVDEC classes,
#                        with offsets, strides of indexed methods, the classes that define each method, fields and enumerated values
#                        (the long enumerations included)
#   NvTuringKinds.hpp    the PTE kinds of TuringAndLater.Mmu.md: every TU102 kind name (243, aliases included) and the 16 Hopper kinds
#   NvTuringQmd.hpp      the four QMD layouts of TuringAndLater.Qmd.md (2.2, 3.0, 4.0, 5.0): every field with its absolute bit position,
#                        the stride of indexed fields and the enumerated values
#   NvTuringDescriptors.hpp  the texture header layouts (version 1 and 2, colour-key and structured-buffer ones included), the sampler
#                        words and the two shader program header types of TuringAndLater.Descriptors.md, in the same form
#   NvTuringFormats.hpp  the 228 rows of TuringAndLater.Formats.md: render-target and depth formats, texture header components and
#                        data types for both header versions, the swizzle resolved to X/Y/Z/W_SOURCE values, capabilities, minimum class
#   NvTuringRegisters.hpp  the registers, register arrays, device ranges, memory-structure fields and fault identifiers of
#                        TuringAndLater.Registers.md and TuringAndLater.HostRegisters.md (offsets and array formulas evaluated, every
#                        field with its values, the referenced value tables resolved)
#   NvTuringVideo.hpp    the NVDEC, NVENC and NVJPG methods of TuringAndLater.VideoMethods.md and the constants, enumerations and
#                        structure layouts of TuringAndLater.VideoStructures.md (sizes checked against the member types)
#
# The output is deterministic; running the script on an unchanged document gives byte-identical files.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')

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

KEYWORDS = set('''alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class compl concept
const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype default delete do double dynamic_cast else
enum explicit export extern false float for friend goto if inline int long mutable namespace new noexcept not not_eq nullptr operator or
or_eq private protected public register reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch
template this thread_local throw true try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor xor_eq
main'''.split())


def fail(message):
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts)


def snake(name):
    s = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    if not s:
        fail('empty identifier from %r' % name)
    if s[0].isdigit():
        s = 'n' + s
    if s in KEYWORDS:
        s += '_'
    return s


def read(name):
    with open(os.path.join(DOCS, name)) as f:
        return f.read().splitlines()


# --- TuringAndLater.Commands.md ----------------------------------------------------------------------------------------------------

SECTIONS = [  # heading prefix, namespace, long-enumeration prefix
    ('Host (channel GPFIFO class', 'host', None),
    ('3D (subchannel 0)', 'threed', '3d'),
    ('Compute (subchannel 1)', 'compute', 'compute'),
    ('Inline to memory (subchannel 2)', 'i2m', None),
    ('Copy engine (subchannel 4', 'copy', 'copy'),
    ('NVDEC video decoder (subchannel 4', 'nvdec', 'nvdec'),
]
EXPECTED_METHODS = {'host': 24, 'threed': 350, 'compute': 44, 'i2m': 71, 'copy': 50, 'nvdec': 167}

FIELD_RE = re.compile(r'`(\d+)(?::(\d+))?` ([A-Za-z0-9_]+)(?: \((.*)\))?$')
VALUE_RE = re.compile(r'([A-Za-z0-9_]+)=(0x[0-9a-fA-F]+|\d+)')


def parse_commands():
    lines = read('TuringAndLater.Commands.md')
    sections = []
    long_enums = {}
    cur = None
    mode = None
    enum_key = None
    for line in lines:
        if line.startswith('## '):
            title = line[3:].strip()
            cur = None
            mode = None
            for prefix, ns, eprefix in SECTIONS:
                if title.startswith(prefix):
                    cur = {'ns': ns, 'title': title, 'classes': [], 'methods': [], 'eprefix': eprefix, 'count': None}
                    sections.append(cur)
            continue
        if line.startswith('### '):
            mode = 'long' if 'long enumerations' in line else None
            continue
        if line.startswith('#### '):
            parts = line[5:].split()
            if len(parts) != 3:
                fail('bad long enumeration heading %r' % line)
            enum_key = tuple(parts)
            if enum_key in long_enums:
                fail('duplicate long enumeration %r' % line)
            long_enums[enum_key] = []
            continue
        if mode == 'long' and enum_key:
            m = re.match(r'\| (0x[0-9a-f]+) \| ([A-Za-z0-9_]+) \|$', line)
            if m:
                long_enums[enum_key].append((m.group(2), int(m.group(1), 16)))
            continue
        if cur is None:
            continue
        m = re.match(r'^(\d+) methods\.$', line)
        if m:
            cur['count'] = int(m.group(1))
            continue
        m = re.match(r'\| 0x([0-9a-f]{4}) \| ([A-Za-z0-9_]+) \|$', line)
        if m and not cur['methods']:
            cur['classes'].append((int(m.group(1), 16), m.group(2)))
            continue
        cols = [c.strip() for c in line.strip().strip('|').split('|')] if line.startswith('| 0x') else None
        if cols and len(cols) == 4:
            om = re.match(r'^0x([0-9a-f]+)(?: \+ (\d+)\*([a-z]))?$', cols[0])
            if not om:
                fail('bad offset %r' % cols[0])
            offset = int(om.group(1), 16)
            stride = int(om.group(2)) if om.group(2) else 0
            fields = []
            if cols[3]:
                for item in cols[3].split('<br>'):
                    fm = FIELD_RE.match(item.strip())
                    if not fm:
                        fail('bad field %r of %s' % (item, cols[1]))
                    hi = int(fm.group(1))
                    lo = int(fm.group(2)) if fm.group(2) else hi
                    if hi < lo or hi > 31:
                        fail('bad bit range %r of %s' % (item, cols[1]))
                    values = []
                    long_ref = False
                    if fm.group(4):
                        if fm.group(4).startswith('['):
                            long_ref = True
                        else:
                            values = [(n, int(v, 0)) for n, v in VALUE_RE.findall(fm.group(4))]
                    fields.append({'name': fm.group(3), 'lo': lo, 'bits': hi - lo + 1, 'values': values, 'long': long_ref})
            cur['methods'].append({'offset': offset, 'stride': stride, 'name': cols[1], 'classes': cols[2], 'fields': fields})
    for s in sections:
        if not s['classes']:
            fail('section %s has no class table' % s['title'])
        if s['count'] is not None and s['count'] != len(s['methods']):
            fail('section %s: %d methods, the document says %d' % (s['title'], len(s['methods']), s['count']))
        if s['ns'] in EXPECTED_METHODS and EXPECTED_METHODS[s['ns']] != len(s['methods']):
            fail('section %s: %d methods, expected %d' % (s['title'], len(s['methods']), EXPECTED_METHODS[s['ns']]))
    if len(sections) != len(SECTIONS):
        fail('found %d sections, expected %d' % (len(sections), len(SECTIONS)))
    return sections, long_enums


def class_mask(section, text):
    classes = section['classes']
    if text == 'all':
        return (1 << len(classes)) - 1
    mask = 0
    for item in text.split(','):
        low = int(item.strip(), 16)
        for i, (c, _) in enumerate(classes):
            if c == low:
                mask |= 1 << i
                break
        else:
            fail('class %s of section %s is not in its class table' % (item, section['title']))
    return mask


def emit_methods(sections, long_enums):
    used_long = set()
    out = [LICENSE, '',
           '// Every method of the Turing and later host, 3D, compute, inline-to-memory, copy and NVDEC classes that',
           '// docs/Hardware/Nvidia/TuringAndLater.Commands.md lists: byte offset (the push-buffer header carries offset >> 2), the stride of',
           '// indexed methods, the classes that define the method, and the fields and enumerated values of its data word. Generated by',
           '// generate_tables.py beside this file from that table: change the document and generate again; do not edit this file.',
           '//',
           '// Layout: namespace mthd::<class family> holds kClasses (the classes of the family, oldest first), and per method k<Method> (the',
           '// offset), k<Method>Stride (indexed methods only), k<Method>Classes (bit i set: kClasses[i] defines it) and a namespace',
           '// <method> with one RegisterField per field and, per enumerated field, a namespace <field> with its values.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::nv_turing::mthd {',
           '',
           'using Field = driver::RegisterField;',
           '',
           '// The offset of element `index` of an indexed method.',
           'constexpr uint32_t at(uint32_t base, uint32_t stride, uint32_t index) { return base + stride * index; }',
           '',
           '// Whether the class `class_id` of a family defines a method: `classes` is the family\'s kClasses, `mask` the method\'s k<Method>Classes.',
           'template <uint64_t N>',
           'constexpr bool defined_in(const uint16_t (&classes)[N], uint32_t mask, uint32_t class_id) {',
           '  for (uint64_t i = 0; i < N; ++i) {',
           '    if (classes[i] == class_id) return (mask >> i) & 1u;',
           '  }',
           '  return false;',
           '}',
           '']
    for s in sections:
        out.append('// ' + s['title'])
        out.append('namespace %s {' % s['ns'])
        out.append('inline constexpr uint16_t kClasses[] = {%s};' % ', '.join('0x%04x' % c for c, _ in s['classes']))
        out.append('// ' + ', '.join('0x%04x %s' % (c, n) for c, n in s['classes']))
        seen = {}
        for mth in s['methods']:
            base = pascal(mth['name'])
            if base in seen:
                fail('method %s twice in %s' % (mth['name'], s['title']))
            seen[base] = True
            mask = class_mask(s, mth['classes'])
            out.append('inline constexpr uint32_t k%s = 0x%04x;' % (base, mth['offset']))
            if mth['stride']:
                out.append('inline constexpr uint32_t k%sStride = %d;' % (base, mth['stride']))
            out.append('inline constexpr uint32_t k%sClasses = 0x%x;' % (base, mask))
            if not mth['fields']:
                continue
            out.append('namespace %s {' % snake(mth['name']))
            fseen = set()
            for f in mth['fields']:
                fname = pascal(f['name'])
                if fname in fseen:
                    continue
                fseen.add(fname)
                out.append('inline constexpr Field k%s{%d, %d};' % (fname, f['lo'], f['bits']))
                values = f['values']
                if f['long']:
                    key = (s['eprefix'], mth['name'], f['name'])
                    if key not in long_enums:
                        fail('long enumeration %r missing' % (key,))
                    used_long.add(key)
                    values = long_enums[key]
                if values:
                    vseen = set()
                    out.append('namespace %s {' % snake(f['name']))
                    for vn, vv in values:
                        p = pascal(vn)
                        if not p or p in vseen:
                            continue
                        vseen.add(p)
                        if vv >> f['bits']:
                            fail('value %s=%d does not fit %s.%s' % (vn, vv, mth['name'], f['name']))
                        out.append('inline constexpr uint32_t k%s = 0x%x;' % (p, vv))
                    out.append('}  // namespace %s' % snake(f['name']))
            out.append('}  // namespace %s' % snake(mth['name']))
        out.append('}  // namespace %s' % s['ns'])
        out.append('')
    unused = set(long_enums) - used_long
    if unused:
        fail('long enumerations not referenced: %r' % sorted(unused))
    out.append('}  // namespace hardware::nv_turing::mthd')
    return '\n'.join(out) + '\n'


# --- TuringAndLater.Mmu.md: PTE kinds ----------------------------------------------------------------------------------------------

def parse_kinds():
    lines = read('TuringAndLater.Mmu.md')
    tables = {}
    cur = None
    for line in lines:
        if line.startswith('## '):
            title = line[3:].strip()
            cur = None
            if title.startswith('PTE kinds (TU102'):
                cur = 'tu102'
            elif title.startswith('Hopper PTE kinds'):
                cur = 'gh100'
            if cur:
                tables[cur] = {'rows': [], 'count': None}
            continue
        if cur is None:
            continue
        m = re.match(r'^(\d+) kinds\.', line)
        if m:
            tables[cur]['count'] = int(m.group(1))
        m = re.match(r'\| (0x[0-9a-f]+) \| ([A-Z0-9_]+) \|$', line)
        if m:
            tables[cur]['rows'].append((int(m.group(1), 16), m.group(2)))
    for k, t in tables.items():
        if t['count'] != len(t['rows']):
            fail('kind table %s: %d rows, the document says %s' % (k, len(t['rows']), t['count']))
    if set(tables) != {'tu102', 'gh100'}:
        fail('kind tables found: %r' % sorted(tables))
    return tables


def emit_kinds(tables):
    out = [LICENSE, '',
           '// The PTE kinds of docs/Hardware/Nvidia/TuringAndLater.Mmu.md: the 243 TU102 kind names (aliases included; the ones above 0xf',
           '// are legacy names that the TU102 header still defines) and the 16 Hopper kinds. Generated by generate_tables.py beside this',
           '// file: change the document and generate again; do not edit this file.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::nv_turing::kinds {',
           '',
           'struct KindName {',
           '  uint8_t value;',
           '  const char* name;',
           '};',
           '']
    for key, label in (('tu102', 'Tu102'), ('gh100', 'Gh100')):
        rows = tables[key]['rows']
        out.append('// %s kinds (%d names).' % (key.upper(), len(rows)))
        out.append('inline constexpr KindName k%sNames[] = {' % label)
        for v, n in rows:
            if v > 0xff:
                fail('kind value 0x%x does not fit 8 bits' % v)
            out.append('    {0x%02x, "%s"},' % (v, n))
        out.append('};')
        out.append('')
    # The 16 values that both tables define identically are the kinds a Turing and later driver uses (9.4).
    tu = {}
    for v, n in tables['tu102']['rows']:
        tu.setdefault(n, v)
    out.append('// The kinds of TuringAndLater.md 9.4 (values 0x0 to 0xf, identical in the TU102 and GH100 headers).')
    for v, n in tables['gh100']['rows']:
        if n in tu and tu[n] != v:
            fail('kind %s differs between TU102 (0x%x) and GH100 (0x%x)' % (n, tu[n], v))
        out.append('inline constexpr uint8_t k%s = 0x%x;' % (pascal(n), v))
    out.append('')
    out.append('}  // namespace hardware::nv_turing::kinds')
    return '\n'.join(out) + '\n'


# --- Structure layouts: TuringAndLater.Qmd.md and TuringAndLater.Descriptors.md ------------------------------------------------------

STRUCT_ROW = re.compile(r'^\| (\d+)(?::(\d+))?(?: \+ (\d+)\*i)? \| [^|]* \| [^|]* \| ([A-Z0-9_]+?)(\(i\))? \| (.*?) ?\|$')
SAMPLER_ROW = re.compile(r'^\| (\d+)(?::(\d+))? \| ([A-Z0-9_]+) \| (.*?) ?\|$')
VALUE_ROW = re.compile(r'^\| (0x[0-9a-f]+) \| ([A-Za-z0-9_]+) \|$')
REF_RE = re.compile(r'^(\d+) values, (?:see|the same as) \[([A-Z0-9_]+)\.([A-Z0-9_]+)\]')
SAME_RE = re.compile(r'^(\d+) values, the same list as the field of that name in the layout without colour key$')
COLOR_KEY_BASE = {'TEXHEAD_BLCK': 'TEXHEAD_BL', 'TEXHEAD_PITCHCK': 'TEXHEAD_PITCH', 'TEXHEAD_V2_BLCK': 'TEXHEAD_V2_BL',
                  'TEXHEAD_V2_PITCHCK': 'TEXHEAD_V2_PITCH'}


def parse_structs(name, key_of):
    lines = read(name)
    structs = []
    by_key = {}
    value_tables = {}
    cur = None
    vt = None
    sampler = None
    for line in lines:
        if line.startswith('##### '):
            vt = line[6:].strip()
            if vt in value_tables:
                fail('value table %s twice' % vt)
            value_tables[vt] = []
            continue
        if line.startswith('## ') or line.startswith('### ') or line.startswith('#### '):
            vt = None
            cur = None
            sampler = None
            if line.startswith('### '):
                title = line[4:].strip()
                m = re.match(r'^TEXSAMP(\d) \(word (\d)\)$', title)
                if m and m.group(1) == m.group(2):
                    sampler = int(m.group(1))
                    continue
                key = key_of(title)
                if key:
                    if key in by_key:
                        fail('structure %s twice' % key)
                    cur = {'key': key, 'title': title, 'fields': [], 'count': None}
                    structs.append(cur)
                    by_key[key] = cur
            continue
        if vt is not None:
            m = VALUE_ROW.match(line)
            if m:
                value_tables[vt].append((m.group(2), int(m.group(1), 16)))
            continue
        if sampler is not None:
            m = SAMPLER_ROW.match(line)
            if m:
                hi = int(m.group(1))
                lo = int(m.group(2)) if m.group(2) else hi
                if hi < lo or hi > 31:
                    fail('bad sampler bits %r' % line)
                if 'TEXSAMP' not in by_key:
                    cur_s = {'key': 'TEXSAMP', 'title': 'TEXSAMP', 'fields': [], 'count': None}
                    structs.append(cur_s)
                    by_key['TEXSAMP'] = cur_s
                values = [(n, int(v, 0)) for n, v in VALUE_RE.findall(m.group(4))]
                by_key['TEXSAMP']['fields'].append({'name': m.group(3), 'lo': sampler * 32 + lo, 'bits': hi - lo + 1, 'stride': 0,
                                                    'values': values, 'ref': None})
            continue
        if cur is None:
            continue
        m = re.search(r'(\d+) fields\.', line)
        if m and cur['count'] is None:
            cur['count'] = int(m.group(1))
        m = STRUCT_ROW.match(line)
        if not m:
            continue
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) else hi
        stride = int(m.group(3)) if m.group(3) else 0
        indexed = m.group(5) is not None
        if hi < lo or hi - lo >= 64:
            fail('bad bit range in %s: %r' % (cur['key'], line))
        if indexed != (stride != 0):
            fail('indexed field without stride (or the reverse) in %s: %r' % (cur['key'], line))
        text = m.group(6).strip()
        ref = None
        values = []
        rm = REF_RE.match(text)
        sm = SAME_RE.match(text)
        if rm:
            ref = (rm.group(2) + '.' + rm.group(3), int(rm.group(1)))
        elif sm:
            base = COLOR_KEY_BASE.get(cur['key'])
            if not base:
                fail('%s refers to a layout without colour key it does not have' % cur['key'])
            ref = (base + '.' + m.group(4), int(sm.group(1)))
        elif text:
            values = [(n, int(v, 0)) for n, v in VALUE_RE.findall(text)]
            if not values:
                fail('unparsed values %r of %s.%s' % (text, cur['key'], m.group(4)))
        cur['fields'].append({'name': m.group(4), 'lo': lo, 'bits': hi - lo + 1, 'stride': stride, 'values': values, 'ref': ref})
    for st in structs:
        if st['count'] is not None and st['count'] != len(st['fields']):
            fail('%s: %d fields, the document says %d' % (st['key'], len(st['fields']), st['count']))
        names = set()
        for f in st['fields']:
            if f['name'] in names:
                fail('%s: field %s twice' % (st['key'], f['name']))
            names.add(f['name'])
            if f['ref']:
                table, count = f['ref']
                if table not in value_tables:
                    fail('%s.%s refers to missing table %s' % (st['key'], f['name'], table))
                if len(value_tables[table]) != count:
                    fail('%s.%s: table %s has %d values, the document says %d' % (st['key'], f['name'], table,
                                                                                   len(value_tables[table]), count))
                f['values'] = value_tables[table]
            for vn, vv in f['values']:
                if vv >> f['bits']:
                    fail('value %s=%d does not fit %s.%s' % (vn, vv, st['key'], f['name']))
    return structs


def emit_struct(out, st, ns, words):
    out.append('// %s' % st['title'])
    out.append('namespace %s {' % ns)
    out.append('inline constexpr uint32_t kWords = %d;' % words)
    for f in st['fields']:
        if not f['stride'] and f['lo'] + f['bits'] > words * 32:
            fail('%s.%s lies outside %d words' % (st['key'], f['name'], words))
        out.append('inline constexpr StructField k%s{%d, %d, %d};' % (pascal(f['name']), f['lo'], f['bits'], f['stride']))
        if f['values']:
            seen = set()
            out.append('namespace %s {' % snake(f['name']))
            for vn, vv in f['values']:
                p = pascal(vn)
                if not p or p in seen:
                    continue
                seen.add(p)
                out.append('inline constexpr uint32_t k%s = 0x%x;' % (p, vv))
            out.append('}  // namespace %s' % snake(f['name']))
    out.append('}  // namespace %s' % ns)
    out.append('')


def struct_header(comment, namespace):
    return [LICENSE, ''] + ['// ' + c for c in comment] + [
        '#pragma once',
        '#include <stdint.h>',
        '#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"',
        '',
        'namespace %s {' % namespace,
        '']


QMD_WORDS = {'QMDV02_02': 64, 'QMDV03_00': 64, 'QMDV04_00': 96, 'QMDV05_00': 96}


def emit_qmd():
    structs = parse_structs('TuringAndLater.Qmd.md', lambda t: t.split()[0] if re.match(r'^QMDV0\d_0\d ', t) else None)
    if [s['key'] for s in structs] != list(QMD_WORDS):
        fail('QMD layouts found: %r' % [s['key'] for s in structs])
    out = struct_header(['The QMD (compute launch descriptor) layouts of docs/Hardware/Nvidia/TuringAndLater.Qmd.md: per layout kWords (64 or 96',
                         '32-bit words) and one StructField {absolute low bit, width, stride per index} per field, with the enumerated values',
                         'in a namespace named after the field. Generated by generate_tables.py beside this file: change the document and',
                         'generate again; do not edit this file.'], 'hardware::nv_turing::qmd')
    for st in structs:
        emit_struct(out, st, 'v' + st['key'][4:].lower(), QMD_WORDS[st['key']])
    out.append('}  // namespace hardware::nv_turing::qmd')
    return '\n'.join(out) + '\n'


def descriptor_key(title):
    if re.match(r'^TEXHEAD_[A-Z0-9_]+$', title):
        return title
    m = re.match(r'^SPHV4 type (\d) ', title)
    if m:
        return 'SPHV4T' + m.group(1)
    return None


DESCRIPTOR_WORDS = {'SPHV4T1': 32, 'SPHV4T2': 32}
DESCRIPTOR_ORDER = ['TEXHEAD_BL', 'TEXHEAD_PITCH', 'TEXHEAD_1D', 'TEXHEAD_V2_BL', 'TEXHEAD_V2_PITCH', 'TEXHEAD_V2_1DRT', 'TEXHEAD_BLCK',
                    'TEXHEAD_PITCHCK', 'TEXHEAD_V2_BLCK', 'TEXHEAD_V2_PITCHCK', 'TEXHEAD_V2_1DSB', 'TEXSAMP', 'SPHV4T1', 'SPHV4T2']


def emit_descriptors():
    structs = parse_structs('TuringAndLater.Descriptors.md', descriptor_key)
    if [s['key'] for s in structs] != DESCRIPTOR_ORDER:
        fail('descriptor layouts found: %r' % [s['key'] for s in structs])
    out = struct_header(['The texture header layouts (version 1: TEXHEAD_BL, _PITCH, _1D; version 2: TEXHEAD_V2_BL, _V2_PITCH, _V2_1DRT; the',
                         'colour-key and structured-buffer layouts), the sampler (TEXSAMP0-7 as one 8-word layout) and the two shader program',
                         'header types (SPHV4T1 vertex/tessellation/geometry, SPHV4T2 pixel) of docs/Hardware/Nvidia/TuringAndLater.Descriptors.md:',
                         'kWords and one StructField {absolute low bit, width, stride per index} per field, with the enumerated values in a',
                         'namespace named after the field. Generated by generate_tables.py beside this file: change the document and generate',
                         'again; do not edit this file.'], 'hardware::nv_turing::desc')
    for st in structs:
        emit_struct(out, st, st['key'].lower(), DESCRIPTOR_WORDS.get(st['key'], 8))
    out.append('}  // namespace hardware::nv_turing::desc')
    return '\n'.join(out) + '\n'


# --- TuringAndLater.Formats.md ------------------------------------------------------------------------------------------------------

FORMAT_ROW = re.compile(r'^\| ([A-Za-z0-9_]+) \| (-|CT [A-Z0-9_]+=0x[0-9a-f]+|ZT [A-Z0-9_]+=0x[0-9a-f]+) \| ([A-Z0-9_]+) \((0x[0-9a-f]+) / '
                        r'(0x[0-9a-f]+)\) \| ((?:[SNIUF]=\d ?)+) \| ([A-Z]+=\d+) \| ([RGBA01]{4}) \| ([CTZBASD]+) \| (-|maxwella|maxwellb|tk1) \|$')
TYPE_V1 = {'S': 1, 'N': 2, 'I': 3, 'U': 4, 'F': 7}
CAPS = 'CTZBASD'
MIN_HW = {'-': 0, 'maxwella': 1, 'maxwellb': 2, 'tk1': 3}


def parse_formats():
    rows = []
    count = None
    for line in read('TuringAndLater.Formats.md'):
        m = re.match(r'^(\d+) formats\.$', line)
        if m:
            count = int(m.group(1))
        if not line.startswith('| ') or line.startswith('| Format') or line.startswith('|---'):
            continue
        m = FORMAT_ROW.match(line)
        if not m:
            fail('bad format row %r' % line)
        types = m.group(6).split()
        v1 = []
        for t in types:
            letter, value = t.split('=')
            if TYPE_V1[letter] != int(value):
                fail('type %s of %s does not match the legend' % (t, m.group(1)))
            v1.append(int(value))
        if len(v1) > 4:
            fail('more than four types for %s' % m.group(1))
        v2 = int(m.group(7).split('=')[1])
        swizzle = []
        float_one = types[0][0] in 'SNF'
        for c in m.group(8):
            swizzle.append({'0': 0, 'R': 2, 'G': 3, 'B': 4, 'A': 5, '1': 7 if float_one else 6}[c])
        ct = zt = 0
        if m.group(2).startswith('CT '):
            ct = int(m.group(2).split('=')[1], 16)
            if ct == 0:
                fail('colour target value 0 for %s' % m.group(1))
        elif m.group(2).startswith('ZT '):
            zt = int(m.group(2).split('=')[1], 16)
            if zt == 0:
                fail('depth target value 0 for %s' % m.group(1))
        caps = 0
        for c in m.group(9):
            caps |= 1 << CAPS.index(c)
        rows.append({'name': m.group(1), 'ct': ct, 'zt': zt, 'components': m.group(3), 'tic1': int(m.group(4), 16),
                     'tic2': int(m.group(5), 16), 'types': v1, 'type2': v2, 'swizzle': swizzle, 'caps': caps,
                     'min_hw': MIN_HW[m.group(10)]})
    if count is None or count != len(rows):
        fail('%d format rows, the document says %s' % (len(rows), count))
    return rows


def one_d_raw_typed_components():
    for st in parse_structs('TuringAndLater.Descriptors.md', descriptor_key):
        if st['key'] == 'TEXHEAD_V2_1DRT':
            for f in st['fields']:
                if f['name'] == 'COMPONENTS':
                    return dict(f['values'])
    fail('TEXHEAD_V2_1DRT.COMPONENTS not found')


def emit_formats(rows):
    raw = one_d_raw_typed_components()
    for r in rows:
        # 11.5: buffer views on Hopper and later take the 1D raw typed COMPONENTS, with the sRGB variant for sRGB colour formats.
        name = 'SIZES_1D_' + r['components']
        srgb = name + '_SRGB'
        if '_SRGB' in r['name'] and srgb in raw:
            r['raw'] = raw[srgb]
        else:
            r['raw'] = raw.get(name, 0)
        if (r['caps'] & (1 << CAPS.index('B'))) and r['raw'] == 0:
            fail('buffer format %s has no 1D raw typed components' % r['name'])
    out = [LICENSE, '',
           '// The format table of docs/Hardware/Nvidia/TuringAndLater.Formats.md (NVK\'s format list with the class-header values): one',
           '// NvTuringFormat per row, in the document\'s order, and its NvTuringFormatInfo. Generated by generate_tables.py beside this file:',
           '// change the document and generate again; do not edit this file.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::nv_turing {',
           '',
           '// Capability bits (the Caps column).',
           'inline constexpr uint8_t kNvTuringFormatColor = 1u << 0;      // C: colour target',
           'inline constexpr uint8_t kNvTuringFormatTexture = 1u << 1;    // T: texture',
           'inline constexpr uint8_t kNvTuringFormatDepth = 1u << 2;      // Z: depth/stencil target',
           'inline constexpr uint8_t kNvTuringFormatBuffer = 1u << 3;     // B: texel buffer',
           'inline constexpr uint8_t kNvTuringFormatBlend = 1u << 4;      // A: alpha blending',
           'inline constexpr uint8_t kNvTuringFormatStorage = 1u << 5;    // S: storage image',
           'inline constexpr uint8_t kNvTuringFormatScanout = 1u << 6;    // D: scanout',
           '',
           '// The Min hw column: every chip of the family has the first three; Tegra-only formats (ETC2, EAC, ASTC) are TegraOnly.',
           'enum class NvTuringFormatMinHw : uint8_t { Any = 0, MaxwellA = 1, MaxwellB = 2, TegraOnly = 3 };',
           '',
           'struct NvTuringFormatInfo {',
           '  const char* name;              // the format name of the table (R8G8B8A8_UNORM, ...)',
           '  const char* components_name;   // the COMPONENTS name, without the SIZES_ prefix',
           '  uint8_t color_target;          // SET_COLOR_TARGET_FORMAT value; 0: none',
           '  uint8_t depth_target;          // SET_ZT_FORMAT value; 0: none',
           '  uint8_t components_v1;         // COMPONENTS of the version-1 texture header',
           '  uint8_t components_v2;         // COMPONENTS of the version-2 texture header',
           '  uint8_t components_1d_raw;     // COMPONENTS of the version-2 1D raw typed (buffer) header; 0 (SIZES_1D_INVALID): none',
           '  uint8_t type_count;            // R/G/B/A_DATA_TYPE values given; fewer than four: the first applies to every channel',
           '  uint8_t types_v1[4];',
           '  uint8_t type_v2;               // DATA_TYPE of the version-2 header',
           '  uint8_t swizzle[4];            // X/Y/Z/W_SOURCE values (IN_ZERO 0, IN_R..IN_A 2..5, IN_ONE_INT 6, IN_ONE_FLOAT 7)',
           '  uint8_t caps;                  // kNvTuringFormat* bits',
           '  NvTuringFormatMinHw min_hw;',
           '};',
           '',
           'enum class NvTuringFormat : uint16_t {']
    seen = set()
    for r in rows:
        p = pascal(r['name'])
        if p in seen:
            fail('format %s twice' % r['name'])
        seen.add(p)
        out.append('  k%s,' % p)
    out.append('};')
    out.append('inline constexpr uint32_t kNvTuringFormatCount = %d;' % len(rows))
    out.append('')
    out.append('inline constexpr NvTuringFormatInfo kNvTuringFormats[kNvTuringFormatCount] = {')
    hw = ['Any', 'MaxwellA', 'MaxwellB', 'TegraOnly']
    for r in rows:
        types = r['types'] + [0] * (4 - len(r['types']))
        out.append('    {"%s", "%s", 0x%02x, 0x%02x, 0x%02x, 0x%02x, 0x%02x, %d, {%s}, %d, {%s}, 0x%02x, NvTuringFormatMinHw::%s},' % (
            r['name'], r['components'], r['ct'], r['zt'], r['tic1'], r['tic2'], r['raw'], len(r['types']), ', '.join(str(t) for t in types),
            r['type2'], ', '.join(str(s) for s in r['swizzle']), r['caps'], hw[r['min_hw']]))
    out.append('};')
    out.append('')
    out.append('}  // namespace hardware::nv_turing')
    return '\n'.join(out) + '\n'


# --- TuringAndLater.Registers.md and TuringAndLater.HostRegisters.md -----------------------------------------------------------------

REG_SECTIONS = {  # heading prefix -> namespace
    'GA100 and later: per-runlist registers': 'ga100_runlist',
    'TU102 fault identifiers': 'tu102_fault',
    'GA100 fault identifiers': 'ga100_fault',
    'GH100 fault identifiers': 'gh100_fault',
    'TU104 PFIFO': 'tu104_fifo',
    'TU104 PBDMA': 'tu104_pbdma',
    'GA100 PBDMA': 'ga100_pbdma',
    'TU104 memory structures': 'tu104_ram',
    'GA100 memory structures': 'ga100_ram',
    'TU104 interrupt and doorbell control': 'tu104_ctrl',
    'TU104 usermode region': 'tu104_usermode',
    'TU104 virtual function region': 'tu104_virtual_function',
    'TU104 MMU fault buffer entry': 'tu104_fault_buffer',
    'TU104 HUB MMU': 'tu104_hub_mmu',
    'TU104 high-speed hub MMU': 'tu104_hsmmu',
    'TU104 device information': 'tu104_top',
}
# Number of registers, arrays, ranges, groups and constants (rows with a name in the second column) each section must yield.
REG_EXPECTED_ROWS = {}
EXPR_OK = re.compile(r'^[0-9a-fA-Fx()+*\- ij]+$')
REG_ROW = re.compile(r'^\| ([^|]*?) ?\| ([^|]*?) ?\| ([^|]*?) ?\| ([^|]*?) ?\| ([^|]*?) ?\| ([^|]*?) ?\| ([^|]*?) ?\|$')
VALUE_TABLE_ROW = re.compile(r'^\| (0x[0-9a-fA-F]+|\d+) \| ([A-Za-z0-9_]+) \|$')
NAME_VALUE_ROW = re.compile(r'^\| (NV_[A-Z0-9_]+) \| (0x[0-9a-fA-F]+) \((\d+)\) \|$')
REG_REF_RE = re.compile(r'^\[(\d+) values\]\(#([a-z0-9_\-]+)\)$')


def ev(expr, i=0, j=0):
    if not EXPR_OK.match(expr):
        fail('expression %r has characters other than numbers, i, j, + - * and parentheses' % expr)
    return eval(expr, {'__builtins__': {}}, {'i': i, 'j': j})  # only numbers, i, j and arithmetic reach here


def affine(expr):
    base = ev(expr)
    si = ev(expr, 1, 0) - base
    sj = ev(expr, 0, 1) - base
    if ev(expr, 3, 5) != base + 3 * si + 5 * sj or base < 0 or si < 0 or sj < 0:
        fail('expression %r is not base + i*stride + j*stride' % expr)
    return base, si, sj


def slug(heading):
    return re.sub(r'[^a-z0-9_\-]', '', heading.strip().lower().replace(' ', '-'))


def reg_bits(text):
    # -> (lo, bits, stride_i, stride_j, plain) where plain means an in-register `h:l` or `n` without index.
    t = text.strip()
    m = re.match(r'^(\d+)(?::(\d+))?$', t)
    if m:
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) else hi
        return lo, hi - lo + 1, 0, 0, True
    m = re.match(r'^(\d+):(\d+):(\d+)$', t)
    if m:
        w, hi, lo = int(m.group(1)), int(m.group(2)), int(m.group(3))
        return w * 32 + lo, hi - lo + 1, 0, 0, False
    m = re.match(r'^bits (\d+):(\d+)$', t)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return lo, hi - lo + 1, 0, 0, False
    t = re.sub(r'^\(i,j\)\s*', '', t)
    depth = 0
    for k, ch in enumerate(t):
        depth += ch == '('
        depth -= ch == ')'
        if ch == ':' and depth == 0:
            hi_b, hi_i, hi_j = affine(t[:k])
            lo_b, lo_i, lo_j = affine(t[k + 1:])
            if (hi_i, hi_j) != (lo_i, lo_j) or hi_b < lo_b:
                fail('bit range %r has a width that depends on the index' % text)
            return lo_b, hi_b - lo_b + 1, lo_i, lo_j, False
    fail('unparsed bit range %r' % text)


def strip_owner(name, owner):
    n = re.sub(r'\((?:i|j|i,j)\)$', '', name)
    if owner:
        for prefix in (owner + '_', 'NV_' + owner + '_'):
            if n.startswith(prefix) and len(n) > len(prefix):
                return n[len(prefix):]
    if n.startswith('NV_'):
        n = n[3:]
    return n.lstrip('_')


def parse_value_list(text):
    # -> (values, constant, reference, aliases)
    values, constant, ref, aliases = [], None, None, []
    t = text.strip()
    if not t:
        return values, constant, ref, aliases
    m = REG_REF_RE.match(t)
    if m:
        return values, constant, (int(m.group(1)), m.group(2)), aliases
    m = re.match(r'^(?:constant )?(0x[0-9a-fA-F]+|\d+)$', t)
    if m:
        return values, int(m.group(1), 0), ref, aliases
    if re.match(r'^NV_[A-Z0-9_]+\([0-9a-z,+*() ]+\)$', t):
        return values, constant, ref, [t]
    for item in t.split(','):
        item = item.strip()
        m = re.match(r'^([A-Za-z0-9_]+)=(0x[0-9a-fA-F]+|\d+)$', item)
        if m:
            values.append((m.group(1), int(m.group(2), 0)))
            continue
        if re.match(r'^_?[A-Z0-9_]+="[a-z0-9_]+"$', item):
            continue  # a fuse signal name: documentation of where the reset value comes from, no value
        if re.match(r'^NV_[A-Z0-9_]+(?:\([0-9a-z,+*() ]+\))?$', item):
            aliases.append(item)
            continue
        fail('unparsed value %r in %r' % (item, text))
    return values, constant, ref, aliases


def parse_registers():
    sections = []
    for doc in ('TuringAndLater.Registers.md', 'TuringAndLater.HostRegisters.md'):
        lines = read(doc)
        tables = {}
        cur = None
        table = None
        for line in lines:
            if line.startswith('## '):
                title = line[3:].strip()
                ns = None
                for prefix, n in REG_SECTIONS.items():
                    if title.startswith(prefix):
                        ns = n
                if not ns:
                    fail('%s: section %r has no namespace in REG_SECTIONS' % (doc, title))
                cur = {'title': title, 'ns': ns, 'doc': doc, 'items': [], 'constants': []}
                sections.append(cur)
                table = None
                owner = None
                continue
            if line.startswith('#### '):
                table = slug(line[5:])
                if table in tables:
                    fail('value table %s twice' % table)
                tables[table] = {'name': line[5:].strip(), 'values': [], 'used': False, 'section': cur}
                continue
            if cur is None:
                continue
            if table is not None:
                m = VALUE_TABLE_ROW.match(line)
                if m:
                    tables[table]['values'].append((m.group(2), int(m.group(1), 0)))
                    continue
                if line.startswith('| Value') or line.startswith('|---') or not line.strip():
                    continue
                table = None
            m = NAME_VALUE_ROW.match(line)
            if m:
                if int(m.group(2), 16) != int(m.group(3)):
                    fail('%s: %s hex and decimal differ' % (doc, m.group(1)))
                cur['constants'].append((m.group(1)[3:], int(m.group(2), 16)))
                continue
            m = REG_ROW.match(line)
            if not m or m.group(1) in ('Offset', '---', 'Position') or line.startswith('|---'):
                continue
            offset, name, access, bits, field, faccess, values = [g.strip() for g in m.groups()]
            access = access.strip('`')
            if name:
                kind = access[4] if len(access) == 5 else ''
                item = {'name': name, 'offset': offset, 'access': access, 'fields': [], 'count': 0, 'count_j': 0}
                if offset in ('(field)', '(structure)') or kind == 'G' or offset == '':
                    item['type'] = 'group'
                elif re.match(r'^0x[0-9a-fA-F]+:0x[0-9a-fA-F]+$', offset) or kind in ('D', 'M'):
                    hi, lo = offset.split(':')
                    item['type'] = 'range'
                    item['first'], item['last'] = int(lo, 16), int(hi, 16)
                    if item['first'] > item['last']:
                        fail('%s: range %s is reversed' % (doc, name))
                elif ':' in offset:
                    lo, nbits, si, sj, _ = reg_bits(offset)
                    item['type'] = 'bitfield'
                    item.update({'lo': lo, 'bits': nbits, 'si': si, 'sj': sj})
                elif re.search(r'[ij]', offset.replace('0x', '')):
                    base, si, sj = affine(re.sub(r'^\(i,j\)\s*', '', offset))
                    item['type'] = 'array'
                    item.update({'base': base, 'si': si, 'sj': sj})
                elif kind == 'R':
                    item['type'] = 'register'
                    item['base'] = ev(offset)
                else:
                    item['type'] = 'constant'
                    item['value'] = ev(offset)
                if item['type'] == 'bitfield' or item['type'] == 'constant':
                    # A value or bit range given at section level keeps the register or group before it open for the field
                    # rows that follow.
                    cur['items'].append(item)
                    continue
                cur['items'].append(item)
                owner = item
                continue
            if owner is None:
                fail('%s: field row before any register: %r' % (doc, line))
            fname = field
            if not fname and not bits:
                continue
            m = re.match(r'^([0-9+\-()]+):([0-9+\-()]+)$', values)
            if not bits and m:
                # A field whose bit range is written in the values column ("11-1:0").
                bits = '%d:%d' % (ev(m.group(1)), ev(m.group(2)))
                values = ''
            elif not bits and 'i' in values and re.match(r'^[0-9+\-()* i]+$', values):
                # An indexed one-bit field whose bit is written in the values column ("(i)": bit i).
                bits = '(%s):(%s)' % (values, values)
                values = ''
            vals, constant, ref, aliases = parse_value_list(values)
            f = {'name': fname, 'values': vals, 'constant': constant, 'ref': ref, 'aliases': aliases, 'bits': None}
            if bits:
                f['bits'] = reg_bits(bits)
            owner['fields'].append(f)
        cur = None
        for key, t in tables.items():
            t['doc'] = doc
        for s in sections:
            if s['doc'] != doc:
                continue
            for item in s['items']:
                for f in item['fields']:
                    if f['ref']:
                        count, anchor = f['ref']
                        if anchor not in tables:
                            fail('%s: %s.%s refers to missing table #%s' % (doc, item['name'], f['name'], anchor))
                        t = tables[anchor]
                        if len(t['values']) != count:
                            fail('%s: table #%s has %d values, the reference says %d' % (doc, anchor, len(t['values']), count))
                        t['used'] = True
                        f['values'] = t['values']
        for key, t in sorted(tables.items()):
            if not t['used']:
                t['section']['items'].append({'type': 'table', 'name': t['name'].split()[-1].rstrip('_'), 'values': t['values']})
    return sections


def emit_value_namespace(out, ns_name, values, bits, where):
    seen = {}
    lines = []
    for vn, vv in values:
        if vn.startswith('_SIZE_'):
            continue
        p = pascal(vn)
        if not p:
            fail('empty value name in %s' % where)
        if p in seen:
            if seen[p] != vv:
                p = p + 'Value%x' % vv
                if p in seen:
                    continue
            else:
                continue
        if bits is not None and bits < 64 and vv >> bits:
            fail('value %s=%d does not fit the %d-bit field %s' % (vn, vv, bits, where))
        seen[p] = vv
        lines.append('inline constexpr uint32_t k%s = 0x%x;' % (p, vv))
    if lines:
        out.append('namespace %s {' % ns_name)
        out.extend(lines)
        out.append('}  // namespace %s' % ns_name)


def emit_fields(out, item, where):
    seen = {}
    for f in item['fields']:
        raw = f['name']
        owner = item['name']
        short = strip_owner(raw, owner) if raw else 'BITS'
        p = pascal(short) or 'Bits'
        if f['bits'] is None:
            if short in ('SIZE_1', 'SIZE_2'):
                continue  # consumed as the array count
            if f['constant'] is not None:
                key = 'k' + p
                if key in seen:
                    if seen[key] != ('c', f['constant']):
                        fail('%s: constant %s twice with different values' % (where, raw))
                    continue
                seen[key] = ('c', f['constant'])
                out.append('inline constexpr uint32_t k%s = 0x%x;' % (p, f['constant']))
            elif f['aliases']:
                out.append('// %s: virtual-function alias of %s' % (short, ', '.join(f['aliases'])))
            elif f['values']:
                emit_value_namespace(out, snake(short), f['values'], None, '%s.%s' % (where, raw))
            continue
        lo, nbits, si, sj, plain = f['bits']
        key = 'k' + p
        sig = ('f', lo, nbits, si, sj)
        if key in seen:
            if seen[key] == sig:
                continue
            fail('%s: field %s twice with different bits' % (where, raw))
        seen[key] = sig
        if plain:
            if lo + nbits > 32:
                fail('%s: field %s leaves the 32-bit register' % (where, raw))
            out.append('inline constexpr Field k%s{%d, %d};' % (p, lo, nbits))
        elif nbits > 64 or lo > 0xffff or si > 0xffff:
            out.append('inline constexpr BitRange k%s{%d, %d};' % (p, lo, nbits))
        else:
            out.append('inline constexpr StructField k%s{%d, %d, %d};' % (p, lo, nbits, si))
            if sj:
                out.append('inline constexpr uint32_t k%sStrideJ = %d;' % (p, sj))
        for vn, vv in f['values']:
            if vn == '_SIZE_1':
                out.append('inline constexpr uint32_t k%sCount = %d;' % (p, vv))
            elif vn == '_SIZE_2':
                out.append('inline constexpr uint32_t k%sCountJ = %d;' % (p, vv))
        emit_value_namespace(out, snake(short), f['values'], nbits, '%s.%s' % (where, raw))


def emit_registers(sections):
    out = [LICENSE, '',
           '// The register, memory-structure and fault-identifier tables of docs/Hardware/Nvidia/TuringAndLater.Registers.md and',
           '// TuringAndLater.HostRegisters.md. Generated by generate_tables.py beside this file: change the document and generate again;',
           '// do not edit this file.',
           '//',
           '// Layout: namespace reg::<section> per section of the companions (the chip in its name is the one whose manual the section was',
           '// taken from). Per row of the companion with a name:',
           '//   register         inline constexpr uint32_t k<Name>             byte offset in BAR0 (or in the block the section names)',
           '//   register array   inline constexpr RegArray k<Name>             base, stride (per i), count, stride and count per j',
           '//   device range     inline constexpr RegRange k<Name>             first and last byte',
           '//   constant         inline constexpr uint32_t k<Name>             value rows, sizes and shifts',
           '//   bit range        StructField / BitRange k<Name>                 a field given at section level (memory structures)',
           '// and namespace <name> with its fields: Field {shift, bits} for a field of a 32-bit register, StructField {absolute low bit,',
           '// bits, stride per index} for fields of memory structures (bit n is bit n % 32 of word n / 32) and indexed fields, BitRange for',
           '// ranges wider than 64 bits; then per field with named values a namespace <field> with them, and k<Field>Count where the',
           '// companion gives the number of indices. A name has its leading "NV_" and its register\'s name removed.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"',
           '',
           'namespace hardware::nv_turing::reg {',
           '',
           'using Field = driver::RegisterField;',
           '',
           '// A range of bits wider than StructField can describe (whole sub-structures of a memory structure).',
           'struct BitRange {',
           '  uint32_t lo;',
           '  uint32_t bits;',
           '};',
           '',
           '// A register array: element (i, j) is at base + i * stride + j * stride_j. A count of 0 means the companion does not give it.',
           'struct RegArray {',
           '  uint32_t base;',
           '  uint32_t stride;',
           '  uint32_t count;',
           '  uint32_t stride_j;',
           '  uint32_t count_j;',
           '  // The offset of element (i, j); false when an index is outside the counts the companion gives, or j is used on a',
           '  // one-dimensional array.',
           '  [[nodiscard]] constexpr bool at(uint32_t i, uint32_t* offset, uint32_t j = 0) const {',
           '    if (count != 0 && i >= count) [[unlikely]] return false;',
           '    if (j != 0 && (stride_j == 0 || (count_j != 0 && j >= count_j))) [[unlikely]] return false;',
           '    const uint64_t at = uint64_t{base} + uint64_t{stride} * i + uint64_t{stride_j} * j;',
           '    if (at > 0xffffffffu) [[unlikely]] return false;',
           '    *offset = static_cast<uint32_t>(at);',
           '    return true;',
           '  }',
           '};',
           '',
           '// A device range or memory window: bytes first to last inclusive.',
           'struct RegRange {',
           '  uint32_t first;',
           '  uint32_t last;',
           '  [[nodiscard]] constexpr bool contains(uint32_t offset) const { return offset >= first && offset <= last; }',
           '  [[nodiscard]] constexpr uint64_t bytes() const { return uint64_t{last} - first + 1; }',
           '};',
           '']
    count = 0
    for s in sections:
        out.append('// %s (%s)' % (s['title'], s['doc']))
        out.append('namespace %s {' % s['ns'])
        names = {}
        owners = {}
        for item in s['items']:
            if item['type'] == 'table':
                emit_value_namespace(out, snake(strip_owner(item['name'], None)) + '_values', item['values'], None, item['name'])
                continue
            short = strip_owner(item['name'], None)
            p = pascal(short)
            sig = None
            if item['type'] == 'register':
                sig = 'inline constexpr uint32_t k%s = 0x%x;' % (p, item['base'])
            elif item['type'] == 'array':
                ci = cj = 0
                for f in item['fields']:
                    if f['bits'] is None and f['name'].lstrip('_') == 'SIZE_1' and f['constant'] is not None:
                        ci = f['constant']
                    if f['bits'] is None and f['name'].lstrip('_') == 'SIZE_2' and f['constant'] is not None:
                        cj = f['constant']
                sig = 'inline constexpr RegArray k%s{0x%x, 0x%x, %d, 0x%x, %d};' % (p, item['base'], item['si'], ci, item['sj'], cj)
            elif item['type'] == 'range':
                sig = 'inline constexpr RegRange k%s{0x%x, 0x%x};' % (p, item['first'], item['last'])
            elif item['type'] == 'constant':
                sig = 'inline constexpr uint32_t k%s = 0x%x;' % (p, item['value'])
            elif item['type'] == 'bitfield':
                if item['bits'] > 64 or item['si'] > 0xffff:
                    sig = 'inline constexpr BitRange k%s{%d, %d};' % (p, item['lo'], item['bits'])
                else:
                    sig = 'inline constexpr StructField k%s{%d, %d, %d};' % (p, item['lo'], item['bits'], item['si'])
            if sig is not None:
                if p in names:
                    if names[p] != sig:
                        fail('%s: %s twice with different definitions' % (s['title'], item['name']))
                else:
                    names[p] = sig
                    out.append(sig)
                    count += 1
            if item['fields']:
                ns = snake(short)
                body = []
                emit_fields(body, item, '%s %s' % (s['ns'], item['name']))
                if body:
                    if ns in owners:
                        fail('%s: two registers give namespace %s' % (s['title'], ns))
                    owners[ns] = True
                    out.append('namespace %s {' % ns)
                    out.extend(body)
                    out.append('}  // namespace %s' % ns)
        seen_c = set()
        for cname, cvalue in s['constants']:
            p = pascal(cname)
            if p in names or p in seen_c:
                fail('%s: constant %s twice' % (s['title'], cname))
            seen_c.add(p)
            out.append('inline constexpr uint32_t k%s = 0x%x;' % (p, cvalue))
        out.append('}  // namespace %s' % s['ns'])
        out.append('')
    out.append('}  // namespace hardware::nv_turing::reg')
    return '\n'.join(out) + '\n'


# --- TuringAndLater.VideoMethods.md and TuringAndLater.VideoStructures.md ----------------------------------------------------------

VIDEO_SECTIONS = {'NVDEC (video decoder)': 'nvdec', 'NVENC (video encoder)': 'nvenc', 'NVJPG (JPEG engine)': 'nvjpg'}
VMETHOD_ROW = re.compile(r'^\| (0x[0-9a-f]+)(?: \(stride (0x[0-9a-f]+)\))? \| ([A-Z0-9_]+) \| (.*?) \| ([A-Z0-9, ]+|all) \|$')
VCLASS_ROW = re.compile(r'^\| ([A-F0-9]{4}) \| (0x[0-9a-f]{4}) \| (\d+) \|$')
VCODE_ROW = re.compile(r'^\| ([A-Za-z0-9_]+) \| (0x[0-9a-f]+|\d+) \| ([A-Z0-9, ]+|all) \|$')
VFIELD_RE = re.compile(r'^(\d+):(\d+) ([A-Z0-9_]+)(?: \((.*)\))?$')


def parse_video_methods():
    sections = []
    cur = None
    for line in read('TuringAndLater.VideoMethods.md'):
        if line.startswith('## '):
            title = line[3:].strip()
            if title not in VIDEO_SECTIONS:
                fail('video section %r has no namespace' % title)
            cur = {'title': title, 'ns': VIDEO_SECTIONS[title], 'classes': [], 'codes': [], 'methods': []}
            sections.append(cur)
            continue
        if cur is None:
            continue
        m = VCLASS_ROW.match(line)
        if m:
            if int(m.group(1), 16) != int(m.group(2), 16):
                fail('class %s and id %s differ' % (m.group(1), m.group(2)))
            cur['classes'].append((int(m.group(2), 16), int(m.group(3))))
            continue
        m = VMETHOD_ROW.match(line)
        if m:
            fields = []
            for part in m.group(4).split('; '):
                fm = VFIELD_RE.match(part.strip())
                if not fm:
                    fail('unparsed video method field %r' % part)
                hi, lo = int(fm.group(1)), int(fm.group(2))
                if hi < lo or hi > 31:
                    fail('bad bits in %r' % part)
                values = []
                if fm.group(4):
                    for item in fm.group(4).split(', '):
                        vm = re.match(r'^([A-Z0-9_]+) = (0x[0-9a-f]+|\d+)$', item)
                        if not vm:
                            fail('unparsed value %r of %s' % (item, m.group(3)))
                        values.append((vm.group(1), int(vm.group(2), 0)))
                fields.append({'name': fm.group(3), 'lo': lo, 'bits': hi - lo + 1, 'values': values})
            cur['methods'].append({'offset': int(m.group(1), 16), 'stride': int(m.group(2), 16) if m.group(2) else 0,
                                   'name': m.group(3), 'fields': fields, 'classes': m.group(5)})
            continue
        m = VCODE_ROW.match(line)
        if m and m.group(1) not in ('Name',):
            cur['codes'].append((m.group(1), int(m.group(2), 0), m.group(3)))
    for sec in sections:
        for k, (cid, count) in enumerate(sec['classes']):
            n = sum(1 for mth in sec['methods'] if class_mask(sec_for_mask(sec), mth['classes']) >> k & 1)
            if n != count:
                fail('%s: class 0x%04x has %d methods, the document says %d' % (sec['title'], cid, n, count))
    return sections


def sec_for_mask(sec):
    return {'classes': [(c, '') for c, _ in sec['classes']], 'title': sec['title']}


def emit_video_methods(out, sections):
    out.append('namespace vmthd {')
    out.append('')
    for sec in sections:
        out.append('// %s (TuringAndLater.VideoMethods.md)' % sec['title'])
        out.append('namespace %s {' % sec['ns'])
        out.append('inline constexpr uint16_t kClasses[] = {%s};' % ', '.join('0x%04x' % c for c, _ in sec['classes']))
        seen = {}
        for mth in sec['methods']:
            base = pascal(mth['name'])
            mask = class_mask(sec_for_mask(sec), mth['classes'])
            ns_name = mth['name']
            if base in seen:
                # A method the classes define at different offsets: the later row is named after its oldest class.
                if seen[base] & mask:
                    fail('video method %s twice in the same class' % mth['name'])
                first = sec['classes'][(mask & -mask).bit_length() - 1][0]
                base += '%04X' % first
                ns_name += '_%04x' % first
                if base in seen:
                    fail('video method %s three times' % mth['name'])
            seen[base] = mask
            out.append('inline constexpr uint32_t k%s = 0x%04x;' % (base, mth['offset']))
            if mth['stride']:
                out.append('inline constexpr uint32_t k%sStride = %d;' % (base, mth['stride']))
            out.append('inline constexpr uint32_t k%sClasses = 0x%x;' % (base, mask))
            out.append('namespace %s {' % snake(ns_name))
            fseen = set()
            for f in mth['fields']:
                fp = pascal(f['name'])
                if fp in fseen:
                    fail('%s.%s twice' % (mth['name'], f['name']))
                fseen.add(fp)
                out.append('inline constexpr Field k%s{%d, %d};' % (fp, f['lo'], f['bits']))
                # HIGH_FIELD/LOW_FIELD are the class headers' bit-position macros, not values of the field.
                values = [(n, v) for n, v in f['values'] if n not in ('HIGH_FIELD', 'LOW_FIELD')]
                if values:
                    out.append('namespace %s {' % snake(f['name']))
                    vseen = set()
                    for vn, vv in values:
                        vp = pascal(vn)
                        if vp in vseen:
                            fail('%s.%s value %s twice' % (mth['name'], f['name'], vn))
                        vseen.add(vp)
                        if vv >> f['bits']:
                            fail('%s.%s value %s does not fit' % (mth['name'], f['name'], vn))
                        out.append('inline constexpr uint32_t k%s = 0x%x;' % (vp, vv))
                    out.append('}  // namespace %s' % snake(f['name']))
            out.append('}  // namespace %s' % snake(ns_name))
        out.append('// Status and interrupt codes of the class headers.')
        out.append('namespace code {')
        cseen = set()
        for name, value, classes in sec['codes']:
            cp = pascal(name)
            if cp in cseen:
                fail('code %s twice' % name)
            cseen.add(cp)
            out.append('inline constexpr uint32_t k%s = 0x%x;' % (cp, value))
        out.append('}  // namespace code')
        out.append('}  // namespace %s' % sec['ns'])
        out.append('')
    out.append('}  // namespace vmthd')
    out.append('')


VTYPE_BYTES = {'u8': 1, 's8': 1, 'u16': 2, 's16': 2, 'u32': 4, 's32': 4, 'u64': 8, 'unsigned long long int': 8}
VMEMBER_ROW = re.compile(r'^\| (0x[0-9a-f]+) \| (?:(\d+):(\d+))? ?\| ([A-Za-z0-9_]+) \| ([A-Za-z0-9_ ]+?) \| ((?:\[\d+\])*) ?\| (\d*) ?\|$')
VSIZE_RE = re.compile(r'^Size (\d+) \((0x[0-9a-f]+)\) bytes, alignment (\d+)(?: \(also named (.*)\))?\.$')
VCONST_ROW = re.compile(r'^\| (nv[a-z]+_drv\.h) \| ([A-Za-z0-9_x]+) \| (0x[0-9a-f]+|\d+) \|$')
VENUM_RE = re.compile(r'^\*\*([A-Za-z0-9_]+)\*\* \(([A-Z]+)\): (.*)\.$')


def parse_video_structures():
    structs = []
    by_name = {}
    constants = []
    enums = []
    cur = None
    for line in read('TuringAndLater.VideoStructures.md'):
        if line.startswith('### '):
            name = line[4:].strip()
            if name in by_name:
                fail('video structure %s twice' % name)
            cur = {'name': name, 'bytes': None, 'align': None, 'members': [], 'aliases': []}
            structs.append(cur)
            by_name[name] = cur
            continue
        if line.startswith('## '):
            cur = None
            continue
        m = VCONST_ROW.match(line)
        if m:
            constants.append((m.group(2), int(m.group(3), 0)))
            continue
        m = VENUM_RE.match(line)
        if m:
            values = []
            for item in m.group(3).split(', '):
                vm = re.match(r'^([A-Za-z0-9_]+) = (\d+)$', item)
                if not vm:
                    fail('unparsed enumerator %r' % item)
                values.append((vm.group(1), int(vm.group(2))))
            enums.append((m.group(1), m.group(2), values))
            continue
        if cur is None:
            continue
        m = VSIZE_RE.match(line)
        if m:
            if int(m.group(1)) != int(m.group(2), 16):
                fail('%s: size %s and %s differ' % (cur['name'], m.group(1), m.group(2)))
            cur['bytes'], cur['align'] = int(m.group(1)), int(m.group(3))
            cur['aliases'] = re.findall(r'`([A-Za-z0-9_]+)`', m.group(4) or '')
            continue
        m = VMEMBER_ROW.match(line)
        if m:
            dims = [int(d) for d in re.findall(r'\[(\d+)\]', m.group(6))]
            cur['members'].append({'offset': int(m.group(1), 16), 'hi': m.group(2), 'lo': m.group(3), 'name': m.group(4),
                                   'type': m.group(5), 'dims': dims, 'size': int(m.group(7)) if m.group(7) else None})
            continue
        if line.startswith('| 0x'):
            fail('unparsed member row %r' % line)
    enum_names = set(name for name, _, _ in enums)
    for st in list(structs):
        for alias in st['aliases']:
            if alias in by_name:
                fail('alias %s of %s is also a structure' % (alias, st['name']))
            by_name[alias] = st
    for st in structs:
        if st['bytes'] is None:
            fail('%s has no size line' % st['name'])
        for mem in st['members']:
            if mem['hi'] is not None:
                unit = VTYPE_BYTES.get(mem['type'], 0)
                if unit not in (1, 2, 4) or mem['dims'] or mem['offset'] % unit:
                    fail('%s.%s: bit field outside an aligned 8-, 16- or 32-bit unit' % (st['name'], mem['name']))
                hi, lo = int(mem['hi']), int(mem['lo'])
                if hi < lo or hi >= unit * 8 or mem['offset'] + unit > st['bytes']:
                    fail('%s.%s: bad bit field' % (st['name'], mem['name']))
                continue
            elements = 1
            for d in mem['dims']:
                elements *= d
            if mem['type'] in VTYPE_BYTES:
                one = VTYPE_BYTES[mem['type']]
            elif mem['type'] in enum_names:
                one = 4  # a C enumeration: an int on the engine's ABI
            elif mem['type'] in by_name:
                one = by_name[mem['type']]['bytes']
            else:
                fail('%s.%s: unknown type %s' % (st['name'], mem['name'], mem['type']))
            if mem['size'] != one * elements:
                fail('%s.%s: size %r, type and dimensions give %d' % (st['name'], mem['name'], mem['size'], one * elements))
            if mem['offset'] + mem['size'] > st['bytes']:
                fail('%s.%s ends past the structure' % (st['name'], mem['name']))
            mem['elements'] = elements
    return structs, constants, enums


def emit_video_structures(out, structs, constants, enums):
    out.append('// Constants of the driver-interface headers (TuringAndLater.VideoStructures.md, "Constants").')
    out.append('namespace vconst {')
    seen = set()
    for name, value in constants:
        p = pascal(name)
        if p in seen:
            fail('video constant %s twice' % name)
        seen.add(p)
        out.append('inline constexpr uint32_t k%s = 0x%x;' % (p, value))
    out.append('}  // namespace vconst')
    out.append('')
    out.append('// Enumerations of the driver-interface headers.')
    out.append('namespace venum {')
    for name, engine, values in enums:
        out.append('namespace %s {  // %s' % (snake(name), engine))
        vs = set()
        for vn, vv in values:
            p = pascal(vn)
            if p in vs:
                fail('enumerator %s twice' % vn)
            vs.add(p)
            out.append('inline constexpr uint32_t k%s = %d;' % (p, vv))
        out.append('}  // namespace %s' % snake(name))
    out.append('}  // namespace venum')
    out.append('')
    out.append('// The in-memory structures: per structure kBytes, kAlign and per member a Member {byte offset, bytes, elements} (the')
    out.append('// element type is in the comment), per bit field a StructField over the structure as 32-bit words.')
    out.append('namespace vstruct {')
    for st in structs:
        out.append('namespace %s {' % snake(st['name']))
        out.append('inline constexpr uint32_t kBytes = %d;' % st['bytes'])
        out.append('inline constexpr uint32_t kAlign = %d;' % st['align'])
        ms = set()
        for mem in st['members']:
            p = pascal(mem['name'])
            if p in ms:
                fail('%s.%s twice' % (st['name'], mem['name']))
            ms.add(p)
            if mem['hi'] is not None:
                hi, lo = int(mem['hi']), int(mem['lo'])
                out.append('inline constexpr StructField k%s{%d, %d, 0};' % (p, mem['offset'] * 8 + lo, hi - lo + 1))
            else:
                dims = ''.join('[%d]' % d for d in mem['dims'])
                out.append('inline constexpr Member k%s{0x%x, %d, %d};  // %s%s' % (p, mem['offset'], mem['size'], mem['elements'],
                                                                                   mem['type'], dims))
        out.append('}  // namespace %s' % snake(st['name']))
        for alias in st['aliases']:
            out.append('namespace %s = %s;' % (snake(alias), snake(st['name'])))
    out.append('}  // namespace vstruct')
    out.append('')


def emit_video():
    methods = parse_video_methods()
    structs, constants, enums = parse_video_structures()
    out = [LICENSE, '',
           '// The video engine tables of docs/Hardware/Nvidia/TuringAndLater.VideoMethods.md (NVDEC, NVENC and NVJPG methods: offset,',
           '// stride, classes, fields and values, the status codes of the class headers) and TuringAndLater.VideoStructures.md (the',
           '// constants, enumerations and in-memory structures of nvdec_drv.h, nvenc_drv.h and nvjpg_drv.h with their offsets and sizes).',
           '// Generated by generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"',
           '',
           'namespace hardware::nv_turing {',
           '',
           'namespace vmthd {',
           'using Field = driver::RegisterField;',
           '}  // namespace vmthd',
           '',
           '// A member of a video structure: byte offset, total bytes, number of elements (1 for a scalar).',
           'struct Member {',
           '  uint32_t offset;',
           '  uint32_t bytes;',
           '  uint32_t elements;',
           '};',
           '']
    emit_video_methods(out, methods)
    emit_video_structures(out, structs, constants, enums)
    out.append('}  // namespace hardware::nv_turing')
    return '\n'.join(out) + '\n'


def write(name, text):
    path = os.path.join(HERE, name)
    old = None
    if os.path.exists(path):
        with open(path) as f:
            old = f.read()
    if old != text:
        with open(path, 'w') as f:
            f.write(text)
        print('wrote %s' % name)
    else:
        print('unchanged %s' % name)


def main():
    sections, long_enums = parse_commands()
    write('NvTuringMethods.hpp', emit_methods(sections, long_enums))
    write('NvTuringKinds.hpp', emit_kinds(parse_kinds()))
    write('NvTuringQmd.hpp', emit_qmd())
    write('NvTuringDescriptors.hpp', emit_descriptors())
    write('NvTuringFormats.hpp', emit_formats(parse_formats()))
    write('NvTuringRegisters.hpp', emit_registers(parse_registers()))
    write('NvTuringVideo.hpp', emit_video())


if __name__ == '__main__':
    main()
