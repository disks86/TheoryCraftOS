#!/usr/bin/env python3
# Writes AgxOpcodeTable.hpp from docs/Hardware/Apple/Agx.Opcodes.md (the shader instruction encodings): every operand encoding with its
# cases, every enumeration, every instruction with its match/mask and fields. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Apple/Agx/generate_opcodes.py
import os, re
root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Apple/Agx.Opcodes.md')).read()

def section(start, end):
    a = md.index(start)
    b = md.index(end, a) if end else len(md)
    return md[a:b]

def pascal(name):
    name = name.replace('`', '').strip()
    parts = re.split(r'[^0-9A-Za-z]+', name)
    out = ''.join(p[:1].upper() + p[1:] for p in parts if p)
    if out[:1].isdigit():
        out = 'V' + out
    return out

def ranges(text):
    out = []
    for part in text.split(','):
        part = part.strip()
        if '..' in part:
            lo, hi = part.split('..')
            lo, hi = int(lo), int(hi)
        else:
            lo = hi = int(part)
        assert 0 <= lo <= hi < 96, text
        out.append((lo, hi))
    return out

def width(rs):
    return sum(hi - lo + 1 for lo, hi in rs)

# ---------------------------------------------------------------- enumerations
enums = []            # (cname, docname, [(value, ident)], default)
for block in re.split(r'\n### ', section('## Enumerations', '## Instructions'))[1:]:
    title = block.splitlines()[0]
    m = re.search(r'\(`(\w+)`\)', title)
    assert m, title
    doc = m.group(1)
    values, default, seen = [], None, set()
    for line in block.splitlines():
        r = re.match(r'\| (\d+) \| ([^|]+?) \| ([^|]*?) \| ([^|]*?) \|$', line)
        if not r: continue
        v = int(r.group(1)); ident = pascal(r.group(2))
        if ident in seen: ident = ident + str(v)
        seen.add(ident)
        values.append((v, ident))
        if r.group(4).strip() == 'yes': default = v
    assert values, doc
    enums.append((pascal(doc), doc, values, default))
enum_index = {e[1]: i for i, e in enumerate(enums)}
assert len(enums) == 19, len(enums)

# ---------------------------------------------------------------- operand encodings
VALUE_KINDS = ['reg', 'uniform', 'imm', 'fimm', 'cf', 'ts', 'ss']
MODIFIERS = ['size32', 'size64', 'hint', 'cache', 'abs', 'neg', 'sx', 'zx', 'lu', 'count', 'mask']
encodings = []        # (name, common items, [case: (items, size, count)])
for block in re.split(r'\n### ', section('## Operand encodings', '## Enumerations'))[1:]:
    lines = block.splitlines()
    name = lines[0].strip()
    common, cases, cur = [], [], None
    common_props = {'items': common, 'size': 0, 'count': 0}
    for line in lines[1:]:
        line = line.strip()
        if line.startswith('Common to all cases'):
            cur = common_props; continue
        if re.match(r'Case \d+:', line):
            cur = {'items': [], 'size': 0, 'count': 0}; cases.append(cur); continue
        if not line.startswith('- '): continue
        item = line[2:]
        m = re.match(r'modifier (\w+)(?: \((\w+)\))?: bits ([0-9., ]+)$', item)
        if m:
            assert m.group(1) in MODIFIERS, item
            cur['items'].append(('mod', m.group(1), ranges(m.group(3)), 0, False, 0)); continue
        m = re.match(r'(\w+): bits ([0-9., ]+) \(low bits first(?:, value << (\d+))?(, signed)?\)$', item)
        if m:
            assert m.group(1) in VALUE_KINDS, item
            cur['items'].append(('value', m.group(1), ranges(m.group(2)), int(m.group(3) or 0), bool(m.group(4)), 0)); continue
        m = re.match(r'bits ([0-9., ]+) = ([01]+)(?: \(binary, most significant first\))?$', item)
        if m:
            rs = ranges(m.group(1)); bits = m.group(2)
            value = int(bits, 2)
            assert value < (1 << width(rs)), item
            cur['items'].append(('fixed', '', rs, 0, False, value)); continue
        m = re.match(r'property size(\d+)$', item)
        if m:
            cur['size'] = int(m.group(1)); continue
        m = re.match(r'property count = (\d+)$', item)
        if m:
            cur['count'] = int(m.group(1)); continue
        raise SystemExit('unparsed operand item: ' + item)
    # properties of the "Common to all cases" block (exreg32's size, pbesource's count) hold in every case; without cases, one
    # implicit case carries them
    if not cases:
        cases.append({'items': [], 'size': 0, 'count': 0})
    for c in cases:
        c['size'] = c['size'] or common_props['size']
        c['count'] = c['count'] or common_props['count']
    encodings.append((name, common, cases))
encoding_index = {e[0]: i for i, e in enumerate(encodings)}
assert len(encodings) == 42, len(encodings)

# ---------------------------------------------------------------- instructions
FIELD_NAMES = []
def field_name(n):
    if n not in FIELD_NAMES: FIELD_NAMES.append(n)
    return FIELD_NAMES.index(n)

groups = []
for block in re.split(r'\n### ', section('## Instructions', None))[1:]:
    lines = block.splitlines()
    title = lines[0].strip()
    m = re.search(r'Length (\d+)(?:/(\d+))? bytes', block)
    assert m, title
    short = int(m.group(1)); long_ = int(m.group(2) or m.group(1))
    alias = 'marked as an alias' in block
    am = re.search(r'assembler mnemonic `(\w+)`', block)
    asm = am.group(1) if am else None
    members, fields = [], []
    for line in lines:
        r = re.match(r'\| ([^|]+?) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \|$', line)
        if r:
            text = r.group(1)
            mm = re.match(r'(\w+)(?: \(`(\w+)`\))?(?:: (.*))?$', text)
            assert mm, text
            members.append((mm.group(1), mm.group(2) or asm or mm.group(1), int(r.group(2), 16), int(r.group(3), 16)))
            continue
        r = re.match(r'\| ([^|]+?) \| ([^|]+?) \| ([0-9., ]+) \| (\d+) \|$', line)
        if r and r.group(1) != 'Field':
            role_text, kind, bits, w = r.group(1).strip(), r.group(2).strip(), ranges(r.group(3)), int(r.group(4))
            assert width(bits) == w, line
            rm = re.match(r'(dest|src)(?: \((\w+)\))?$', role_text)
            if rm:
                assert kind in encoding_index, line
                fields.append((rm.group(1), 'operand', encoding_index[kind], 0, bits))
                continue
            rm = re.match(r'(immediate|modifier) (\w+)$', role_text)
            assert rm, line
            name = rm.group(2)
            if name == 'length':
                assert w == 1, line
                fields.append(('length', 'length', 0, 0, bits)); continue
            if kind == 'int': fields.append(('value', 'int', 0, field_name(name), bits))
            elif kind == 'signed': fields.append(('value', 'signed', 0, field_name(name), bits))
            elif kind in enum_index: fields.append(('value', 'enum', enum_index[kind], field_name(name), bits))
            else: raise SystemExit('unknown field kind: ' + line)
    assert members, title
    lengths = [f for f in fields if f[0] == 'length']
    assert (short != long_) == bool(lengths), title
    for f in lengths:
        assert f[4][0][0] < short * 8, title             # the length bit lies in the short form
        for mem in members:
            assert not (mem[3] >> f[4][0][0]) & 1, title  # and is not a fixed bit
    groups.append((title, short, long_, alias, members, fields))

ops = []
for g in groups:
    for mem in g[4]:
        ops.append((mem, g))
names = [pascal(m[0]) for m, g in ops]
assert len(set(names)) == len(names), 'duplicate mnemonics'
assert len(ops) == 136, len(ops)

# ---------------------------------------------------------------- output
LICENSE = open(os.path.join(root, 'AgxChipConfig.hpp')).read().split('*/', 1)[0] + '*/\n'
out = [LICENSE]
out.append('''
// The shader instruction set of the AGX GPUs (G13, G14): every operand encoding, enumeration and instruction of
// docs/Hardware/Apple/Agx.Opcodes.md. Generated from that document by generate_opcodes.py beside this file, so that the two cannot drift:
// change the document and generate again; do not edit this file. AgxShaderEncoder.hpp packs and unpacks instructions with these tables.
#pragma once
#include <stdint.h>

namespace hardware::agx {
''')
for cname, doc, values, default in enums:
    out.append(f'// `{doc}`\nenum class Agx{cname} : uint8_t {{ ' + ', '.join(f'{i} = {v}' for v, i in values) + ' };')
out.append('')
out.append(f'inline constexpr uint32_t kAgxEnumerationCount = {len(enums)};')
out.append('enum class AgxEnumeration : uint8_t { ' + ', '.join(e[0] for e in enums) + ' };')
out.append('// The value a field of each enumeration takes when the instruction does not name it (the document\'s Default column; 0 where it gives none).')
out.append('inline constexpr uint8_t kAgxEnumerationDefault[kAgxEnumerationCount] = {' + ', '.join(str(e[3] or 0) for e in enums) + '};')
def valid_words(values):
    w = [0, 0, 0, 0]
    for v, _ in values: w[v >> 6] |= 1 << (v & 63)
    return '{' + ', '.join(f'0x{x:x}ull' for x in w) + '}'
out.append('// The values each enumeration lists (bit v of the 256-bit set): a field of the enumeration takes no other.')
out.append('inline constexpr uint64_t kAgxEnumerationValid[kAgxEnumerationCount][4] = {' + ', '.join(valid_words(e[2]) for e in enums) + '};')
out.append('')
out.append('// The named immediate and modifier fields of the instructions.')
out.append('enum class AgxField : uint8_t { ' + ', '.join(pascal(n) for n in FIELD_NAMES) + ' };')
out.append(f'inline constexpr uint32_t kAgxFieldNameCount = {len(FIELD_NAMES)};')
out.append('inline constexpr const char* kAgxFieldNames[kAgxFieldNameCount] = {' + ', '.join(f'"{n}"' for n in FIELD_NAMES) + '};')
out.append('')
out.append('// What an operand holds (the value item of an operand case): a general register, a uniform register, an integer immediate, a float')
out.append('// immediate (8-bit minifloat), a coefficient register, a texture-state or a sampler-state register. None: a case with no value item.')
out.append('enum class AgxValueKind : uint8_t { None, ' + ', '.join(pascal(k) for k in VALUE_KINDS) + ' };')
out.append('enum class AgxOperandModifier : uint8_t { ' + ', '.join(pascal(k) for k in MODIFIERS) + ' };')
out.append(f'inline constexpr uint32_t kAgxOperandModifierCount = {len(MODIFIERS)};')
out.append('''
struct AgxBitRange {
  uint8_t low, high;   // inclusive
};

enum class AgxItemType : uint8_t { Fixed, Value, Modifier };

// One item of an operand encoding: a fixed bit string, the operand's value (stored >> shift, signed or unsigned), or a modifier.
struct AgxOperandItem {
  AgxItemType type;
  uint8_t which;          // AgxValueKind for a value, AgxOperandModifier for a modifier
  uint8_t shift;
  bool is_signed;
  uint16_t range_first;
  uint8_t range_count;
  uint32_t fixed;         // Fixed: the bits, low range first
};

struct AgxOperandCase {
  uint16_t item_first;
  uint8_t item_count;
  uint8_t size;           // property size16/32/64 (0: none)
  uint8_t count;          // property count (0: none)
};

struct AgxOperandEncodingInfo {
  const char* name;
  uint16_t common_first;
  uint8_t common_count;
  uint16_t case_first;
  uint8_t case_count;
};

enum class AgxFieldKind : uint8_t { Operand, Int, Signed, Enum, Length };
enum class AgxFieldRole : uint8_t { Dest, Src, Value, Length };

struct AgxInstructionField {
  AgxFieldRole role;
  AgxFieldKind kind;
  uint8_t detail;          // Operand: the encoding (AgxOperandEncoding); Enum: the AgxEnumeration
  uint8_t name;            // Value: the AgxField
  uint16_t range_first;
  uint8_t range_count;
  uint8_t width;
};

// An instruction. match/mask are 96-bit little-endian integers in two words (bits 0..63, bits 64..95), in the long form.
struct AgxOpcodeInfo {
  const char* mnemonic;
  const char* assembler;
  uint8_t short_bytes, long_bytes;
  bool alias;              // a special case (fixed operand values) of another instruction
  uint16_t field_first;
  uint8_t field_count;
  uint64_t match[2];
  uint64_t mask[2];
};
''')
bit_ranges = []
def add_ranges(rs):
    first = len(bit_ranges); bit_ranges.extend(rs); return first

items, cases_out, enc_out = [], [], []
for name, common, cases in encodings:
    def emit(lst):
        first = len(items)
        for t, which, rs, shift, signed, fixed in lst:
            rf = add_ranges(rs)
            if t == 'mod': items.append(('Modifier', f'static_cast<uint8_t>(AgxOperandModifier::{pascal(which)})', shift, signed, rf, len(rs), fixed))
            elif t == 'value': items.append(('Value', f'static_cast<uint8_t>(AgxValueKind::{pascal(which)})', shift, signed, rf, len(rs), fixed))
            else: items.append(('Fixed', '0', 0, False, rf, len(rs), fixed))
        return first, len(lst)
    cf, cc = emit(common)
    case_first = len(cases_out)
    for c in cases:
        f, n = emit(c['items'])
        cases_out.append((f, n, c['size'], c['count']))
    enc_out.append((name, cf, cc, case_first, len(cases)))

fields_out, ops_out = [], []
for (mn, asm, match, mask), (title, short, long_, alias, members, fields) in ops:
    ff = len(fields_out)
    for role, kind, detail, nm, bits in fields:
        rf = add_ranges(bits)
        r = {'dest': 'Dest', 'src': 'Src', 'value': 'Value', 'length': 'Length'}[role]
        k = {'operand': 'Operand', 'int': 'Int', 'signed': 'Signed', 'enum': 'Enum', 'length': 'Length'}[kind]
        fields_out.append((r, k, detail, nm, rf, len(bits), width(bits)))
    assert match < (1 << (long_ * 8)) and mask < (1 << (long_ * 8)), mn
    assert match & ~mask == 0, mn
    ops_out.append((mn, asm, short, long_, alias, ff, len(fields), match, mask))

out.append('enum class AgxOperandEncoding : uint8_t { ' + ', '.join(pascal(e[0]) for e in enc_out) + ' };')
out.append(f'inline constexpr uint32_t kAgxOperandEncodingCount = {len(enc_out)};')
out.append(f'inline constexpr AgxBitRange kAgxBitRanges[{len(bit_ranges)}] = {{' + ', '.join(f'{{{lo}, {hi}}}' for lo, hi in bit_ranges) + '};')
out.append(f'inline constexpr AgxOperandItem kAgxOperandItems[{len(items)}] = {{')
for t, which, shift, signed, rf, rc, fixed in items:
    out.append(f'    {{AgxItemType::{t}, {which}, {shift}, {"true" if signed else "false"}, {rf}, {rc}, 0x{fixed:x}}},')
out.append('};')
out.append(f'inline constexpr AgxOperandCase kAgxOperandCases[{len(cases_out)}] = {{' + ', '.join(f'{{{a}, {b}, {c}, {d}}}' for a, b, c, d in cases_out) + '};')
out.append('inline constexpr AgxOperandEncodingInfo kAgxOperandEncodings[kAgxOperandEncodingCount] = {')
for name, cf, cc, csf, csc in enc_out:
    out.append(f'    {{"{name}", {cf}, {cc}, {csf}, {csc}}},')
out.append('};')
out.append(f'inline constexpr AgxInstructionField kAgxInstructionFields[{len(fields_out)}] = {{')
for r, k, d, nm, rf, rc, w in fields_out:
    out.append(f'    {{AgxFieldRole::{r}, AgxFieldKind::{k}, {d}, {nm}, {rf}, {rc}, {w}}},')
out.append('};')
out.append('')
out.append('enum class AgxOp : uint8_t { ' + ', '.join(names) + ' };')
out.append(f'inline constexpr uint32_t kAgxOpCount = {len(ops_out)};')
out.append('inline constexpr AgxOpcodeInfo kAgxOpcodes[kAgxOpCount] = {')
for mn, asm, short, long_, alias, ff, fc, match, mask in ops_out:
    out.append(f'    {{"{mn}", "{asm}", {short}, {long_}, {"true" if alias else "false"}, {ff}, {fc}, '
               f'{{0x{match & (2**64 - 1):x}ull, 0x{match >> 64:x}ull}}, {{0x{mask & (2**64 - 1):x}ull, 0x{mask >> 64:x}ull}}}},')
out.append('};')
out.append('')
out.append('}  // namespace hardware::agx')
open(os.path.join(root, 'AgxOpcodeTable.hpp'), 'w').write('\n'.join(out) + '\n')
print(f'AgxOpcodeTable.hpp: {len(ops_out)} instructions, {len(enc_out)} operand encodings, {len(enums)} enumerations')
