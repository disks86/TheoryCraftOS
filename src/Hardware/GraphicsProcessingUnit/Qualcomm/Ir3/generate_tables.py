#!/usr/bin/env python3
# Writes the generated tables of the ir3 unit from the hardware document's companion files. Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/generate_tables.py
#
#   AdrenoIr3EncodingTable.hpp   <- docs/Hardware/Qualcomm/Ir3ShaderIsa.Encodings.md (every instruction encoding, its fields, gens, mask/value)
#   AdrenoIr3StageRegisters.hpp  <- docs/Hardware/Qualcomm/Ir3ShaderIsa.StageRegisters.md (the A6xx-A8xx shader-interface registers)
#
# Change the document and generate again; never edit the generated headers by hand.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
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


def pascal(text):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', text) if p]
    out = ''
    for p in parts:
        out += p[0].upper() + p[1:].lower() if not p[0].isdigit() else p.lower()
    if out and out[0].isdigit():
        out = 'Dim' + out.upper() if re.fullmatch(r'\dd', out) else 'N' + out
    return out


def fail(message):
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


# ----------------------------------------------------------------------------------------------------------------------------------------
# Encodings
# ----------------------------------------------------------------------------------------------------------------------------------------
GENS = {
    'all': (3, 8), 'up to a4xx': (3, 4), 'up to a5xx': (3, 5), 'a4xx only': (4, 4), 'a5xx only': (5, 5), 'a5xx+': (5, 8),
    'a5xx-a6xx': (5, 6), 'a6xx+': (6, 8), 'a6xx-a7xx': (6, 7), 'a7xx+': (7, 8), 'a8xx+': (8, 8),
}
GEN_SUFFIX = {
    'all': '', 'up to a4xx': 'UpToA4', 'up to a5xx': 'UpToA5', 'a4xx only': 'A4', 'a5xx only': 'A5', 'a5xx+': 'A5p',
    'a5xx-a6xx': 'A5A6', 'a6xx+': 'A6p', 'a6xx-a7xx': 'A6A7', 'a7xx+': 'A7p', 'a8xx+': 'A8p',
}
# Field types whose values are two's complement (sign-extended when read).
SIGNED_TYPES = {'int', 'offset', 'branch'}

md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/Ir3ShaderIsa.Encodings.md')).read()
encodings = []
section = ''
for line in md.splitlines():
    if line.startswith('## '):
        section = line[3:]
        continue
    if not section.startswith('Category') or not line.startswith('| '):
        continue
    cells = [c.strip() for c in re.split(r'(?<!\\)\|', line)[1:-1]]
    if cells[0] in ('Instruction', '---'):
        continue
    if len(cells) != 7:
        fail('bad row: ' + line[:80])
    name, gens, match, fixed, fields, unused, variants = cells
    if gens not in GENS:
        fail('unknown gens ' + gens)
    mask, value = (int(x, 16) for x in match.split('/'))
    if value & ~mask:
        fail(name + ': value outside mask')
    parsed = []
    for f in fields.split('<br>'):
        m = re.fullmatch(r'(\w+)\[(\d+)(?::(\d+))?\] (\S+)', f.strip())
        if not m:
            fail(name + ': field ' + f)
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        parsed.append((m.group(1), lo, hi - lo + 1, m.group(4)))
    bindless = []
    for v in variants.split('<br>'):
        v = v.strip()
        if not v.startswith('if `{S2EN_BINDLESS}`:'):
            continue
        for f in v.split(':', 1)[1].split(','):
            m = re.fullmatch(r'(\w+)\[(\d+)(?::(\d+))?\] (\S+)', f.strip())
            if not m:
                fail(name + ': variant field ' + f)
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) else hi
            bindless.append((m.group(1), lo, hi - lo + 1, m.group(4)))
    # Check the row against itself: fields do not overlap each other or the match bits.
    used = 0
    for fname, lo, width, _ in parsed:
        bits = ((1 << width) - 1) << lo
        if bits & used:
            fail(name + ': overlapping field ' + fname)
        if bits & mask:
            fail(name + ': field ' + fname + ' overlaps the match bits')
        used |= bits
    # The unused (write-zero) bits: the column lists bits that are neither matched nor a field (the `x` bits of the fixed column
    # are free too, but the decoder ignores them, so they are not listed).
    listed = 0
    for part in re.sub(r'\(.*?\)', '', unused).split(','):
        part = part.strip()
        if not part:
            continue
        m = re.fullmatch(r'(\d+)(?::(\d+))?', part)
        if not m:
            fail(name + ': unused bits ' + part)
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) else hi
        listed |= ((1 << (hi - lo + 1)) - 1) << lo
    if listed & (mask | used):
        fail(name + ': unused column 0x%x overlaps matched or field bits' % listed)
    # Bits the cat5 bindless layout gives a meaning are unused only in the other layout: they do not count against a match.
    for _, lo, width, _ in bindless:
        listed &= ~(((1 << width) - 1) << lo)
    cat = value >> 61
    if (mask >> 61) != 7:
        fail(name + ': category bits not matched')
    encodings.append(dict(name=name, gens=gens, mask=mask, value=value, unused=listed, fields=parsed, bindless=bindless, cat=cat))

if len(encodings) != 271:
    fail('expected 271 encodings, found %d' % len(encodings))

# Identifiers: the mnemonic in PascalCase; encodings that share a mnemonic get the generation suffix.
counts = {}
for e in encodings:
    counts[e['name']] = counts.get(e['name'], 0) + 1
ids = set()
for e in encodings:
    ident = pascal(e['name'])
    if counts[e['name']] > 1:
        ident += GEN_SUFFIX[e['gens']]
    if ident in ids:
        fail('duplicate identifier ' + ident)
    ids.add(ident)
    e['id'] = ident

# Stable order: by category, then document order (the decoder walks one category).
encodings.sort(key=lambda e: e['cat'])

field_names = []
field_types = []
for e in encodings:
    for fname, _, _, ftype in e['fields'] + e['bindless']:
        if fname not in field_names:
            field_names.append(fname)
        if ftype not in field_types:
            field_types.append(ftype)

out = [LICENSE, '',
       '// Every instruction encoding of the ir3 shader instruction set (A3xx-A8xx), generated by generate_tables.py beside this file from',
       '// docs/Hardware/Qualcomm/Ir3ShaderIsa.Encodings.md: change the document and generate again; do not edit this file.',
       '//',
       '// An instruction word w has encoding e on generation g when (w & kEncodingMask[e]) == kEncodingValue[e] and g lies in',
       '// [kEncodingGenMin[e], kEncodingGenMax[e]]. The arrays are kept apart (structure of arrays) because the decoder scans the masks and',
       '// values of one category and nothing else. Fields are bit ranges of the 64-bit word; kFieldNotBindless marks the fields that the',
       '// cat5 bindless layout (S2EN_BINDLESS set) replaces with the ones listed in the encoding\'s bindless field range.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::adreno_ir3 {', '']
out.append('enum class Encoding : uint16_t {')
for e in encodings:
    out.append('  %s,   // %s (%s)' % (e['id'], e['name'], e['gens']))
out.append('};')
out.append('inline constexpr uint32_t kEncodingCount = %d;' % len(encodings))
out.append('')
out.append('// The operand fields, by the names the encoding table gives them.')
out.append('enum class Field : uint8_t {')
for f in field_names:
    out.append('  %s,   // %s' % (pascal(f), f))
out.append('};')
out.append('inline constexpr uint32_t kFieldNameCount = %d;' % len(field_names))
out.append('inline constexpr const char* kFieldNames[kFieldNameCount] = {')
out.append('    ' + ', '.join('"%s"' % f for f in field_names) + ',')
out.append('};')
out.append('')
out.append('// The type column of a field: an enumeration, a plain number, or one of the operand sub-encodings of the companion table.')
out.append('enum class FieldType : uint8_t {')
for t in field_types:
    out.append('  %s,   // %s' % (pascal(t), t))
out.append('};')
out.append('inline constexpr uint32_t kFieldTypeCount = %d;' % len(field_types))
out.append('// True for the types whose value is a two\'s-complement number (sign-extended when read).')
out.append('inline constexpr bool kFieldTypeSigned[kFieldTypeCount] = {')
out.append('    ' + ', '.join('true' if t in SIGNED_TYPES else 'false' for t in field_types) + ',')
out.append('};')
out.append('')
out.append('inline constexpr uint8_t kFieldNotBindless = 1u << 0;   // replaced by the bindless fields when S2EN_BINDLESS is set')
out.append('struct FieldInfo {')
out.append('  Field name;')
out.append('  uint8_t low;     // lowest bit in the 64-bit word')
out.append('  uint8_t width;   // in bits, 1..32')
out.append('  FieldType type;')
out.append('  uint8_t flags;')
out.append('};')
out.append('static_assert(sizeof(FieldInfo) == 5);')
out.append('')
field_rows = []
first = []
bfirst = []
for e in encodings:
    first.append(len(field_rows))
    bmask = 0
    for _, lo, width, _ in e['bindless']:
        bmask |= ((1 << width) - 1) << lo
    for fname, lo, width, ftype in e['fields']:
        bits = ((1 << width) - 1) << lo
        flags = 1 if (bits & bmask) else 0
        if width > 32:
            fail(e['name'] + ': field wider than 32 bits')
        field_rows.append((fname, lo, width, ftype, flags))
    bfirst.append(len(field_rows))
    for fname, lo, width, ftype in e['bindless']:
        field_rows.append((fname, lo, width, ftype, 0))
out.append('inline constexpr FieldInfo kFields[] = {')
for fname, lo, width, ftype, flags in field_rows:
    out.append('    {Field::%s, %d, %d, FieldType::%s, %d},' % (pascal(fname), lo, width, pascal(ftype), flags))
out.append('};')
out.append('inline constexpr uint32_t kFieldRowCount = %d;' % len(field_rows))
out.append('')
out.append('inline constexpr uint64_t kEncodingMask[kEncodingCount] = {')
for e in encodings:
    out.append('    0x%016xull,   // %s' % (e['mask'], e['id']))
out.append('};')
out.append('inline constexpr uint64_t kEncodingValue[kEncodingCount] = {')
for e in encodings:
    out.append('    0x%016xull,   // %s' % (e['value'], e['id']))
out.append('};')
out.append('// The bits that are neither matched nor a field (written as zero). The decoder prefers a match that leaves them clear.')
out.append('inline constexpr uint64_t kEncodingUnused[kEncodingCount] = {')
for e in encodings:
    out.append('    0x%016xull,   // %s' % (e['unused'], e['id']))
out.append('};')
out.append('inline constexpr uint8_t kEncodingGenMin[kEncodingCount] = {' + ', '.join(str(GENS[e['gens']][0]) for e in encodings) + '};')
out.append('inline constexpr uint8_t kEncodingGenMax[kEncodingCount] = {' + ', '.join(str(GENS[e['gens']][1]) for e in encodings) + '};')
out.append('inline constexpr uint16_t kEncodingFirstField[kEncodingCount] = {' + ', '.join(str(x) for x in first) + '};')
out.append('inline constexpr uint8_t kEncodingFieldCount[kEncodingCount] = {' + ', '.join(str(len(e['fields'])) for e in encodings) + '};')
out.append('inline constexpr uint16_t kEncodingFirstBindlessField[kEncodingCount] = {' + ', '.join(str(x) for x in bfirst) + '};')
out.append('inline constexpr uint8_t kEncodingBindlessFieldCount[kEncodingCount] = {' + ', '.join(str(len(e['bindless'])) for e in encodings) + '};')
out.append('inline constexpr const char* kEncodingMnemonic[kEncodingCount] = {')
for e in encodings:
    out.append('    "%s",' % e['name'])
out.append('};')
cat_first = []
for c in range(9):
    idx = next((i for i, e in enumerate(encodings) if e['cat'] >= c), len(encodings))
    cat_first.append(idx)
out.append('// Encodings of category c are [kCategoryFirst[c], kCategoryFirst[c + 1]).')
out.append('inline constexpr uint16_t kCategoryFirst[9] = {' + ', '.join(str(x) for x in cat_first) + '};')
out.append('')
out.append('}  // namespace hardware::adreno_ir3')
out.append('')
open(os.path.join(root, 'AdrenoIr3EncodingTable.hpp'), 'w').write('\n'.join(out))

# ----------------------------------------------------------------------------------------------------------------------------------------
# Stage registers
# ----------------------------------------------------------------------------------------------------------------------------------------
REG_GENS = {'': ('All', 0x7), 'A6XX': ('A6', 0x1), 'A7XX': ('A7', 0x2), 'A8XX': ('A8', 0x4), 'A6XX-A7XX': ('A6A7', 0x3),
            'A7XX-': ('A7p', 0x6), 'A8XX-': ('A8p', 0x4)}
md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/Ir3ShaderIsa.StageRegisters.md')).read()
regs = []
for line in md.splitlines():
    m = re.fullmatch(r'\| (0x[0-9a-f]+) \| ([^|]+) \| (\d+) \| ([^|]*) \| ([^|]*) \| (.*) \|', line)
    if not m:
        continue
    offset = int(m.group(1), 16)
    rname = m.group(2).strip()
    count, stride = 1, 0
    am = re.fullmatch(r'(\w+)\[(\d+)\] \(stride (\d+)\)', rname)
    if am:
        rname, count, stride = am.group(1), int(am.group(2)), int(am.group(3))
    elif not re.fullmatch(r'\w+', rname):
        fail('register name ' + rname)
    gens = m.group(4).strip()
    if gens not in REG_GENS:
        fail('register gens ' + gens)
    width = int(m.group(3))
    fields = []
    for f in m.group(6).split('<br>'):
        f = f.strip()
        if not f or f.startswith('('):
            continue
        fm = re.fullmatch(r'(\w+)\[(\d+)(?::(\d+))?\]\s*(\S*)\s*(\(.*\))?\s*(\((A\dXX-?)\))?', f)
        if not fm:
            fail('register field ' + f)
        hi = int(fm.group(2))
        lo = int(fm.group(3)) if fm.group(3) else hi
        if hi >= width:
            fail(rname + ': field beyond the register')
        enum = []
        extra = fm.group(5) or ''
        for em in re.finditer(r'(0x[0-9a-fA-F]+|\d+)=(\w+)', extra):
            enum.append((int(em.group(1), 0), em.group(2)))
        shift_m = re.search(r'value >> (\d+)', extra)
        fields.append(dict(name=fm.group(1), lo=lo, width=hi - lo + 1, enum=enum, shifted=int(shift_m.group(1)) if shift_m else 0,
                           gens=fm.group(7) or ''))
    regs.append(dict(offset=offset, name=rname, count=count, stride=stride, gens=gens, width=width, fields=fields))

if len(regs) != 403:
    fail('expected 403 registers, found %d' % len(regs))
name_count = {}
for r in regs:
    name_count[r['name']] = name_count.get(r['name'], 0) + 1
idents = {}
for r in regs:
    ident = pascal(r['name'])
    if name_count[r['name']] > 1:
        ident += REG_GENS[r['gens']][0]
    if ident in idents:
        ident += '_%04X' % r['offset']
    if ident in idents:
        fail('duplicate register identifier ' + ident)
    idents[ident] = r
    r['id'] = ident

out = [LICENSE, '',
       '// The A6xx-A8xx shader-interface registers (SP, HLSQ, VFD, VPC, interpolation and fragment outputs), generated by generate_tables.py',
       '// beside this file from docs/Hardware/Qualcomm/Ir3ShaderIsa.StageRegisters.md: change the document and generate again; do not edit.',
       '//',
       '// k<Register> is the dword offset in the register aperture (byte offset / 4). A register the database lists at two offsets, one per',
       '// generation, carries the generation in its name: A6 (A6xx only), A7 (A7xx only), A8 (A8xx only), A6A7, A7p (A7xx and later), A8p',
       '// (A8xx and later), All. Arrays give element 0 and k<Register>Count / k<Register>Stride. k<Register>_<Field> is the field (bit',
       '// positions within the register, 64-bit registers counted over both dwords); k<Register>_<Field>_<Value> the named field values.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::adreno_ir3::stage_reg {', '',
       '// A field of a register value; 64-bit registers have fields above bit 31.',
       'struct RegField {',
       '  uint8_t shift = 0;',
       '  uint8_t bits = 0;',
       '  constexpr uint64_t mask() const { return (bits >= 64 ? ~uint64_t{0} : ((uint64_t{1} << bits) - 1)) << shift; }',
       '  constexpr bool fits(uint64_t value) const { return bits >= 64 || (value >> bits) == 0; }',
       '  constexpr uint64_t place(uint64_t value) const { return (value << shift) & mask(); }',
       '  constexpr uint64_t take(uint64_t reg) const { return (reg & mask()) >> shift; }',
       '};', '',
       '// Generations a register exists on (bits of RegisterInfo::gens).',
       'inline constexpr uint8_t kGenA6 = 1u << 0, kGenA7 = 1u << 1, kGenA8 = 1u << 2;', '']
for r in regs:
    rid = r['id']
    out.append('inline constexpr uint32_t k%s = 0x%04x;   // %s, %d-bit%s' % (rid, r['offset'], r['gens'] or 'A6XX-A8XX', r['width'],
                                                                         ', %d elements' % r['count'] if r['count'] > 1 else ''))
    if r['count'] > 1:
        out.append('inline constexpr uint32_t k%sCount = %d, k%sStride = %d;' % (rid, r['count'], rid, r['stride']))
    seen = set()
    for f in r['fields']:
        fid = pascal(f['name'])
        if fid in seen:
            fid += 'Alt'
        seen.add(fid)
        note = []
        if f['shifted']:
            note.append('value >> %d' % f['shifted'])
        if f['gens']:
            note.append(f['gens'])
        out.append('inline constexpr RegField k%s_%s{%d, %d};%s' % (rid, fid, f['lo'], f['width'], ('   // ' + ', '.join(note)) if note else ''))
        for value, vname in f['enum']:
            out.append('inline constexpr uint32_t k%s_%s_%s = 0x%x;' % (rid, fid, pascal(vname), value))
out.append('')
out.append('struct RegisterInfo {')
out.append('  uint32_t offset;')
out.append('  uint16_t count;    // array elements (1 for a plain register)')
out.append('  uint8_t stride;    // dwords between elements')
out.append('  uint8_t width;     // 32 or 64')
out.append('  uint8_t gens;      // kGenA6 | kGenA7 | kGenA8')
out.append('  const char* name;')
out.append('};')
out.append('// Every register of the table, in the document\'s (ascending offset) order.')
out.append('inline constexpr RegisterInfo kRegisters[] = {')
for r in regs:
    out.append('    {0x%04x, %d, %d, %d, %d, "%s"},' % (r['offset'], r['count'], r['stride'], r['width'], REG_GENS[r['gens']][1], r['name']))
out.append('};')
out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(regs))
out.append('')
out.append('}  // namespace hardware::adreno_ir3::stage_reg')
out.append('')
open(os.path.join(root, 'AdrenoIr3StageRegisters.hpp'), 'w').write('\n'.join(out))
print('wrote %d encodings (%d field rows, %d field names) and %d registers' % (len(encodings), len(field_rows), len(field_names), len(regs)))
