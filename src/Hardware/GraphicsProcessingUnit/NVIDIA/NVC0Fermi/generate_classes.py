#!/usr/bin/env python3
# Writes NvFermiClasses.hpp from the class companions of docs/Hardware/Nvidia/NVC0Fermi.md:
#   NVC0Fermi.Methods3D.md        FERMI_A (0x9097), FERMI_B (0x9197), FERMI_C (0x9297)
#   NVC0Fermi.MethodsOther.md     GF100_CHANNEL_GPFIFO, FERMI_COMPUTE_A/B, FERMI_TWOD_A, FERMI_MEMORY_TO_MEMORY_FORMAT_A, FERMI_DMA
#   NVC0Fermi.TextureHeaders.md   the TIC words (both header versions) and the TSC words (section 11.6)
# Run from anywhere: python3 src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/generate_classes.py
#
# Checked, the script stops otherwise: the method count each class section states (for a "differences" section the total after the
# merge and the added/changed counts), ascending offsets inside a table, field bits inside 31:0, no two fields of a method with one name,
# unique identifiers after the name conversion, that a changed method keeps every field of its base class at the same shift and at
# least as wide (a field may widen, as SET_ZCULL_REGION_FORMAT TYPE does on FERMI_C; it may not disappear, so
# that the using-directive of a derived class cannot leak a field that the new definition dropped), and that TIC words 0-6 are the same in
# both header versions, as the companion says.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')

CLASS_HEAD = re.compile(r'^## ([A-Z0-9_]+)(?: copy engine)? \((0x[0-9a-f]{4})\)(.*)$')
METHOD_ROW = re.compile(r'^\| (0x[0-9a-f]{4})(?: \+ ([ij])\*(0x[0-9a-f]+))? \| ([A-Z][A-Z0-9_]*) \| (.*) \|$')
FIELD = re.compile(r'^([A-Z_][A-Z0-9_]*)\[(\d+)(?::(\d+))?\](?: \{(.*)\})?$')
VALUE = re.compile(r'^([A-Za-z0-9_]+)=(0x[0-9a-f]+|\d+)$')
MORE = re.compile(r'^\.\.\. (\d+) more$')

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
    sys.stderr.write('generate_classes.py: %s\n' % message)
    sys.exit(1)


def read(name):
    with open(os.path.join(DOCS, name)) as f:
        return f.read().splitlines()


def camel(name):
    parts = [p for p in name.split('_') if p]
    return ''.join(p[0].upper() + p[1:].lower() for p in parts)


def value_ident(name):
    # Values keep their spelling (A8R8G8B8, ZF32_X24S8); a double underscore is reserved in C++ and becomes one.
    out = re.sub(r'_+', '_', name).strip('_')
    if not out:
        fail('empty value name %s' % name)
    return out


def split_fields(text):
    """'A[3:0] {X=1, Y=2}; B[4]' -> ['A[3:0] {X=1, Y=2}', 'B[4]'] (semicolons inside braces are not separators)."""
    out, depth, cur = [], 0, ''
    for ch in text:
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
        if ch == ';' and depth == 0:
            out.append(cur.strip())
            cur = ''
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def parse_fields(text, where):
    fields = []
    names = set()
    for part in split_fields(text):
        m = FIELD.match(part)
        if not m:
            fail('%s: bad field %r' % (where, part))
        name, hi = m.group(1), int(m.group(2))
        lo = int(m.group(3)) if m.group(3) is not None else hi
        if hi > 31 or lo > hi:
            fail('%s: field %s bits %d:%d' % (where, name, hi, lo))
        if name in names:
            fail('%s: field %s twice' % (where, name))
        names.add(name)
        values, omitted = [], 0
        if m.group(4):
            for v in m.group(4).split(', '):
                mm = MORE.match(v)
                if mm:
                    omitted = int(mm.group(1))
                    continue
                mv = VALUE.match(v)
                if not mv:
                    fail('%s: bad value %r' % (where, v))
                number = int(mv.group(2), 0)
                if number >= (1 << (hi - lo + 1)):
                    fail('%s: value %s does not fit %s' % (where, v, name))
                values.append((mv.group(1), number))
        fields.append({'name': name, 'shift': lo, 'bits': hi - lo + 1, 'values': values, 'omitted': omitted})
    return fields


def parse_class_file(lines):
    """Returns the class sections in order: dict(name, id, base, methods {offset: m}, added, changed, stated counts)."""
    classes = []
    cur = None
    part = None
    for line in lines:
        m = CLASS_HEAD.match(line)
        if m:
            base = None
            mb = re.search(r'differences from ([A-Z0-9_]+)', m.group(3))
            if mb:
                base = mb.group(1)
            cur = {'name': m.group(1), 'id': int(m.group(2), 16), 'base': base, 'methods': [], 'stated': None,
                   'stated_added': None, 'stated_changed': None, 'firmware_dependent': False}
            classes.append(cur)
            part = 'all' if base is None else None
            continue
        if cur is None:
            continue
        if line.startswith('**Firmware-dependent.**'):
            cur['firmware_dependent'] = True
        m = re.match(r'^(\d+) methods\.$', line)
        if m:
            cur['stated'] = int(m.group(1))
        m = re.match(r'^(\d+) methods in all: (\d+) added, (\d+) changed.*, (\d+) removed\.$', line)
        if m:
            cur['stated'] = int(m.group(1))
            cur['stated_added'] = int(m.group(2))
            cur['stated_changed'] = int(m.group(3))
            if int(m.group(4)) != 0:
                fail('%s: removed methods are not modelled' % cur['name'])
        if line == '### Added':
            part = 'added'
        elif line.startswith('### Changed'):
            part = 'changed'
        m = METHOD_ROW.match(line)
        if m:
            if part is None:
                fail('%s: method outside Added/Changed: %s' % (cur['name'], line))
            where = '%s %s' % (cur['name'], m.group(4))
            cur['methods'].append({'offset': int(m.group(1), 16), 'stride': int(m.group(3), 16) if m.group(3) else 0,
                                   'name': m.group(4), 'fields': parse_fields(m.group(5), where), 'part': part})
    return classes


def check_ascending(cls):
    for part in ('all', 'added', 'changed'):
        offs = [m['offset'] for m in cls['methods'] if m['part'] == part]
        if offs != sorted(offs) or len(set(offs)) != len(offs):
            fail('%s: %s offsets not ascending or repeated' % (cls['name'], part))


out = [LICENSE, '',
       '// The Fermi class methods and the texture header/sampler words: generated by generate_classes.py beside this file from',
       '// NVC0Fermi.Methods3D.md, NVC0Fermi.MethodsOther.md and NVC0Fermi.TextureHeaders.md (docs/Hardware/Nvidia), so that the two cannot',
       '// drift. Do not edit: change the document and generate again.',
       '//',
       '// Per class a namespace: k<Method> is the byte method address (the push-buffer header carries it >> 2); an array method has',
       '// k<Method> = element 0 and k<Method>Stride; k<Method>_<Field> is a driver::RegisterField; k<Method>_<Field>_<VALUE> a named value.',
       '// A class the companion gives as differences from another (FERMI_B, FERMI_C, FERMI_COMPUTE_B) declares only what is added or',
       '// changed and takes the rest from its base through a using-directive: a name declared in the namespace itself hides the base one.',
       '// Where the companion shortens a value list ("... N more") the omitted values are absent here; the comment beside the field says so.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::nv_fermi::cls {', '',
       'using Field = driver::RegisterField;', '',
       '// The element of an array method.',
       'constexpr uint32_t method_at(uint32_t base, uint32_t stride, uint32_t index) { return base + stride * index; }', '']

idents_by_ns = {}


def emit(ns, ident, text):
    seen = idents_by_ns.setdefault(ns, set())
    if ident in seen:
        fail('%s: identifier %s twice' % (ns, ident))
    seen.add(ident)
    out.append(text)


def emit_method(ns, m):
    base = 'k' + camel(m['name'])
    emit(ns, base, 'inline constexpr uint32_t %s = 0x%04x;' % (base, m['offset']))
    if m['stride']:
        emit(ns, base + 'Stride', 'inline constexpr uint32_t %sStride = 0x%x;' % (base, m['stride']))
    for f in m['fields']:
        fid = '%s_%s' % (base, camel(f['name']))
        note = '  // %d further values not in the companion' % f['omitted'] if f['omitted'] else ''
        emit(ns, fid, 'inline constexpr Field %s{%d, %d};%s' % (fid, f['shift'], f['bits'], note))
        for vname, number in f['values']:
            vid = '%s_%s' % (fid, value_ident(vname))
            emit(ns, vid, 'inline constexpr uint32_t %s = 0x%x;' % (vid, number))


summary = []
all_classes = {}
for doc in ('NVC0Fermi.Methods3D.md', 'NVC0Fermi.MethodsOther.md'):
    for cls in parse_class_file(read(doc)):
        check_ascending(cls)
        if cls['stated'] is None:
            fail('%s: no method count' % cls['name'])
        ns = cls['name'].lower()
        if cls['firmware_dependent']:
            ns += '_nvidia_firmware'
        if cls['base'] is None:
            count = len(cls['methods'])
            merged = {m['offset']: m for m in cls['methods']}
        else:
            base = all_classes.get(cls['base'])
            if base is None:
                fail('%s: base %s not defined before it' % (cls['name'], cls['base']))
            added = [m for m in cls['methods'] if m['part'] == 'added']
            changed = [m for m in cls['methods'] if m['part'] == 'changed']
            if len(added) != cls['stated_added'] or len(changed) != cls['stated_changed']:
                fail('%s: %d added / %d changed, companion says %s / %s' % (cls['name'], len(added), len(changed),
                                                                            cls['stated_added'], cls['stated_changed']))
            merged = dict(base['merged'])
            for m in added:
                if m['offset'] in merged:
                    fail('%s: added %s at an offset the base has' % (cls['name'], m['name']))
                merged[m['offset']] = m
            for m in changed:
                old = merged.get(m['offset'])
                if old is None or old['name'] != m['name'] or old['stride'] != m['stride']:
                    fail('%s: changed %s is not a method of the base' % (cls['name'], m['name']))
                new_fields = {f['name']: f for f in m['fields']}
                for f in old['fields']:
                    nf = new_fields.get(f['name'])
                    if nf is None or nf['shift'] != f['shift'] or nf['bits'] < f['bits']:
                        fail('%s: changed %s drops, moves or narrows field %s' % (cls['name'], m['name'], f['name']))
                    new_values = dict(nf['values'])
                    for vname, number in f['values']:
                        if vname in new_values and new_values[vname] != number:
                            fail('%s: changed %s renumbers %s' % (cls['name'], m['name'], vname))
                merged[m['offset']] = m
            count = len(merged)
        if count != cls['stated']:
            fail('%s: %d methods, companion says %d' % (cls['name'], count, cls['stated']))
        cls['merged'] = merged
        all_classes[cls['name']] = cls
        out.append('// %s (0x%04x): %d methods%s.' % (cls['name'], cls['id'], count,
                                                       ', differences from %s' % cls['base'] if cls['base'] else ''))
        if cls['firmware_dependent']:
            out.append('// Valid only with NVIDIA\'s copy-engine firmware, which the sources do not provide; the built-in firmware has the')
            out.append('// different layout of NVC0Fermi.md section 13.1.')
        out.append('namespace %s {' % ns)
        if cls['base']:
            out.append('using namespace %s;' % cls['base'].lower())
        emit(ns, 'kClass', 'inline constexpr uint32_t kClass = 0x%04x;' % cls['id'])
        for m in cls['methods']:
            emit_method(ns, m)
        out.append('}  // namespace %s' % ns)
        out.append('')
        summary.append('%s %d' % (cls['name'], count))

for name in ('FERMI_A', 'FERMI_B', 'FERMI_C', 'GF100_CHANNEL_GPFIFO', 'FERMI_COMPUTE_A', 'FERMI_COMPUTE_B', 'FERMI_TWOD_A',
             'FERMI_MEMORY_TO_MEMORY_FORMAT_A', 'FERMI_DMA'):
    if name not in all_classes:
        fail('class %s missing' % name)

# ---- Texture headers and samplers ----
lines = read('NVC0Fermi.TextureHeaders.md')
words = {}
cur = None
BITS_ROW = re.compile(r'^\| (\d+)(?::(\d+))? \| ([A-Z_][A-Z0-9_]*) \| (.*?) ?\|$')
for line in lines:
    m = re.match(r'^## (TEXHEAD|TEXHEADV2_|TEXSAMP)(\d)$', line)
    if m:
        cur = (m.group(1), int(m.group(2)))
        if cur in words:
            fail('TextureHeaders: %s%d twice' % cur)
        words[cur] = []
        continue
    if line.startswith('## '):
        cur = None
        continue
    m = BITS_ROW.match(line)
    if m and cur:
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) is not None else hi
        values = []
        if m.group(4).strip():
            for v in m.group(4).split(', '):
                mv = VALUE.match(v)
                if not mv:
                    fail('TextureHeaders: bad value %r' % v)
                values.append((mv.group(1), int(mv.group(2), 0)))
        words[cur].append({'name': m.group(3), 'shift': lo, 'bits': hi - lo + 1, 'values': values, 'omitted': 0})
for kind in ('TEXHEAD', 'TEXHEADV2_', 'TEXSAMP'):
    for w in range(8):
        if (kind, w) not in words or not words[(kind, w)]:
            fail('TextureHeaders: %s%d missing' % (kind, w))
for w in range(7):
    if words[('TEXHEAD', w)] != words[('TEXHEADV2_', w)]:
        fail('TextureHeaders: word %d differs between the header versions' % w)
for key, fields in words.items():
    used = 0
    for f in fields:
        mask = ((1 << f['bits']) - 1) << f['shift']
        if f['shift'] + f['bits'] > 32 or used & mask:
            fail('TextureHeaders %s%d: field %s overlaps or leaves the word' % (key[0], key[1], f['name']))
        used |= mask
        for _, number in f['values']:
            if number >= 1 << f['bits']:
                fail('TextureHeaders %s%d: value too wide for %s' % (key[0], key[1], f['name']))

out += ['// Texture headers (TIC, NVC0Fermi.TextureHeaders.md): word n of the header is k<n>_<Field>. tic holds version 1, whose word 7',
        '// is COLOR_KEY_VALUE; tic_v2 declares only its word 7 and takes words 0-6 from tic (the companion gives them identical, which the',
        '// script checked). A header is version 2 when word 4 bit 31 (USE_TEXTURE_HEADER_VERSION2) is set.']
for kind, ns in (('TEXHEAD', 'tic'), ('TEXHEADV2_', 'tic_v2'), ('TEXSAMP', 'tsc')):
    out.append('namespace %s {' % ns)
    if ns == 'tic_v2':
        out.append('using namespace tic;')
    out.append('inline constexpr uint32_t kWords = 8;')
    for w in range(8):
        if ns == 'tic_v2' and w < 7:
            continue
        for f in words[(kind, w)]:
            fid = 'k%d_%s' % (w, camel(f['name']))
            emit(ns, fid, 'inline constexpr Field %s{%d, %d};' % (fid, f['shift'], f['bits']))
            for vname, number in f['values']:
                vid = '%s_%s' % (fid, value_ident(vname))
                emit(ns, vid, 'inline constexpr uint32_t %s = 0x%x;' % (vid, number))
            # The values a field may hold, for validators. The *BIT_FIELD_SIZE names mark the width of the field in NVIDIA's header and
            # are not values.
            legal = [n for v, n in f['values'] if 'BIT_FIELD_SIZE' not in v and 'BITFIELD_SIZE' not in v]
            if legal:
                emit(ns, fid + '_Values', 'inline constexpr uint8_t %s_Values[] = {%s};' % (fid, ', '.join('0x%x' % n for n in legal)))
    out.append('}  // namespace %s' % ns)
    out.append('')

out += ['}  // namespace hardware::nv_fermi::cls', '']
with open(os.path.join(HERE, 'NvFermiClasses.hpp'), 'w') as f:
    f.write('\n'.join(out))
print('NvFermiClasses.hpp: %s; TIC/TSC words' % ', '.join(summary))
