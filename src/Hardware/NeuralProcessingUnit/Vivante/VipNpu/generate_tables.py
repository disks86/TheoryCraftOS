#!/usr/bin/env python3
# Writes VivVipChipTable.hpp from docs/Hardware/Vivante/VipNpu.Chips.md and VivVipFields.hpp from docs/Hardware/Vivante/VipNpu.Descriptors.md
# and the register tables of sections 5.5 and 5.6 of docs/Hardware/Vivante/VipNpu.md, and VivVipVendorReference.hpp from
# docs/Hardware/Vivante/VipNpu.VendorReference.md (the stored flop-reset jobs). Run from anywhere:
#   python3 -I src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/generate_tables.py
# Do not edit the generated headers: change the document and generate again.
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Vivante')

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


def pascal(name):
    parts = re.split(r'[^A-Za-z0-9]+', name)
    return ''.join(p[:1].upper() + p[1:].lower() if p.isupper() or p.islower() else p[:1].upper() + p[1:] for p in parts if p)


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def section(text, start, end=None):
    i = text.index(start)
    j = text.index(end, i + len(start)) if end else len(text)
    return text[i:j]


# ----------------------------------------------------------------------------------------------------------------------------- chips
chips_md = open(os.path.join(docs, 'VipNpu.Chips.md')).read()
t1 = section(chips_md, '## 1. Identity', '## 2.')
t2 = section(chips_md, '## 2. Other', '## 3.')
t3 = section(chips_md, '## 3. NN, TP')


def size_bytes(text):
    m = re.match(r'(\d+) (B|KiB)', text)
    if m:
        return int(m.group(1)) * (1024 if m.group(2) == 'KiB' else 1)
    return int(text, 0)


chips = []
for line in t1.splitlines():
    if not re.match(r'\| C\d+ \|', line):
        continue
    c = cells(line)
    assert len(c) == 22, (len(c), line)
    chips.append({
        'id': c[0], 'vendor': c[1], 'model': int(c[2], 16), 'revision': int(c[3], 16), 'product': int(c[4], 16),
        'eco': int(c[5], 16), 'customer': int(c[6], 16), 'formal': c[7] == '1', 'name': '' if c[8] == '-' else c[8],
        'nn_version': int(c[9]), 'nn_cores': int(c[10]), 'mad': int(c[11]), 'tp_cores': int(c[12]),
        'vip_sram': size_bytes(c[13]), 'axi_sram': size_bytes(c[14]), 'zrl_bits': int(c[15]), 'accum': int(c[16]),
        'input': int(c[17]), 'float_post_mult': c[18] == '1', 'tp_bfloat16': c[19] == '1', 'compute_only': c[20] == '1',
        'pipe3d': c[21] == '1'})
assert len(chips) == 21, len(chips)
assert [ch['id'] for ch in chips] == ['C%d' % (i + 1) for i in range(21)]

values = []          # (name, [21 values or None])
for line in t2.splitlines():
    m = re.match(r'\| `(\w+)` \|', line)
    if not m:
        continue
    c = cells(line)[1:]
    assert len(c) == 21, line
    if c[0].startswith('{'):
        continue     # VIP_SRAM_SIZE_ARRAY: an array in the database, every entry {0x0}; nothing to carry
    values.append((m.group(1), [None if v == '?' else int(v, 0) for v in c]))
assert len(values) == 61, len(values)

features = []        # (name, [21 of 0, 1 or None])
for line in t3.splitlines():
    m = re.match(r'\| `(\w+)` \|', line)
    if not m:
        continue
    c = cells(line)[1:]
    assert len(c) == 21, line
    features.append((m.group(1), [None if v == '?' else int(v) for v in c]))
assert len(features) == 254, len(features)
WORDS = (len(features) + 63) // 64

out = [LICENSE, '',
       '// The VIP NPU entries of the Vivante feature database (docs/Hardware/Vivante/VipNpu.Chips.md): every entry with NN cores, its identity, the',
       '// values Mesa uses (table 1), the other NN, TP and memory-system values (table 2) and the NN, TP and VIP feature bits (table 3). Generated',
       '// by generate_tables.py beside this file; do not edit. A value or bit the vendor file does not have ("?" in the document) is absent: the',
       '// `*_known` masks say which are present, and an absent value reads as 0.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::viv_vip {', '']
out.append('// Table 2 values, one index per row of the document (the VIP_SRAM_SIZE_ARRAY row is not carried: every entry is {0x0}).')
out.append('enum class ChipValue : uint8_t {')
for name, _ in values:
    out.append('  %s,' % pascal(name))
out.append('};')
out.append('inline constexpr uint32_t kChipValueCount = %d;' % len(values))
out.append('')
out.append('// Table 3 feature bits, one index per row of the document.')
out.append('enum class ChipFeature : uint16_t {')
for name, _ in features:
    out.append('  %s,' % pascal(name))
out.append('};')
out.append('inline constexpr uint32_t kChipFeatureCount = %d;' % len(features))
out.append('inline constexpr uint32_t kChipFeatureWords = %d;' % WORDS)
out.append('')
out.append('''struct VivVipChipEntry {
  const char* id;            // C1 ... C21, the document's row
  const char* vendor;        // the hwdb sub-folder the entry came from
  uint32_t model, revision, product_id, eco_id, customer_id;
  bool formal_release;
  const char* name;          // product name, "" when the entry has none
  uint8_t nn_version;        // 8: NN_XYDP0, 7: VIP_V7, 6: neither (as the document derives it)
  uint8_t nn_cores, mad_per_core, tp_cores;
  uint32_t vip_sram_bytes, axi_sram_bytes;
  uint8_t zrl_bits, accum_buffer_depth, input_buffer_depth;
  bool float_post_mult, tp_bfloat16, compute_only, pipe_3d;
  uint32_t values[kChipValueCount];
  uint32_t values_known;     // (low 32 rows) and values_known_high (the rest): bit i = row i present
  uint32_t values_known_high;
  uint64_t features[kChipFeatureWords];
  uint64_t features_known[kChipFeatureWords];

  constexpr uint32_t value(ChipValue v) const { return values[static_cast<uint32_t>(v)]; }
  constexpr bool value_known(ChipValue v) const {
    const uint32_t i = static_cast<uint32_t>(v);
    return ((i < 32 ? values_known >> i : values_known_high >> (i - 32)) & 1u) != 0;
  }
  constexpr bool has(ChipFeature f) const {
    const uint32_t i = static_cast<uint32_t>(f);
    return ((features[i / 64] >> (i % 64)) & 1u) != 0;
  }
  constexpr bool feature_known(ChipFeature f) const {
    const uint32_t i = static_cast<uint32_t>(f);
    return ((features_known[i / 64] >> (i % 64)) & 1u) != 0;
  }
};
''')
assert len(values) <= 64
out.append('inline constexpr VivVipChipEntry kChipTable[] = {')
for k, ch in enumerate(chips):
    vals = [values[i][1][k] for i in range(len(values))]
    known = sum(1 << i for i, v in enumerate(vals) if v is not None)
    fw = [0] * WORDS
    fk = [0] * WORDS
    for i, (_, bits) in enumerate(features):
        b = bits[k]
        if b is not None:
            fk[i // 64] |= 1 << (i % 64)
            if b:
                fw[i // 64] |= 1 << (i % 64)
    out.append('    {"%s", "%s", 0x%X, 0x%X, 0x%X, 0x%X, 0x%X, %s, "%s", %d, %d, %d, %d, 0x%X, 0x%X, %d, %d, %d, %s, %s, %s, %s,' % (
        ch['id'], ch['vendor'], ch['model'], ch['revision'], ch['product'], ch['eco'], ch['customer'],
        'true' if ch['formal'] else 'false', ch['name'], ch['nn_version'], ch['nn_cores'], ch['mad'], ch['tp_cores'],
        ch['vip_sram'], ch['axi_sram'], ch['zrl_bits'], ch['accum'], ch['input'],
        *['true' if ch[x] else 'false' for x in ('float_post_mult', 'tp_bfloat16', 'compute_only', 'pipe3d')]))
    out.append('     {' + ', '.join('0x%Xu' % (v or 0) for v in vals) + '},')
    out.append('     0x%08Xu, 0x%08Xu,' % (known & 0xFFFFFFFF, known >> 32))
    out.append('     {' + ', '.join('0x%016XULL' % w for w in fw) + '},')
    out.append('     {' + ', '.join('0x%016XULL' % w for w in fk) + '}},')
out.append('};')
out.append('inline constexpr uint32_t kChipTableCount = sizeof(kChipTable) / sizeof(kChipTable[0]);')
out.append('static_assert(kChipTableCount == 21);')
out.append('')
out.append('// Row names, for dumps and the tests.')
out.append('inline constexpr const char* kChipValueNames[] = {' + ', '.join('"%s"' % n for n, _ in values) + '};')
out.append('inline constexpr const char* kChipFeatureNames[] = {')
for i in range(0, len(features), 4):
    out.append('    ' + ' '.join('"%s",' % n for n, _ in features[i:i + 4]))
out.append('};')
out += ['', '}  // namespace hardware::viv_vip', '']
open(os.path.join(root, 'VivVipChipTable.hpp'), 'w').write('\n'.join(out))

# ------------------------------------------------------------------------------------------------------------------- descriptor fields
desc_md = open(os.path.join(docs, 'VipNpu.Descriptors.md')).read()
nn = section(desc_md, '## 1. NN descriptor', '## 2.')
tp = section(desc_md, '## 2. TP descriptor', '## 3.')
hd = section(desc_md, '## 3. NN v8 coefficient')


def descriptor_fields(text, words):
    fields = []
    seen = {}
    for line in text.splitlines():
        m = re.match(r'\| (\d+) \| 0x[0-9A-F]+ \| (\d+)(?::(\d+))? \| `(\w+)`(?: \(([^)]*)\))? \|', line)
        if not m:
            continue
        word = int(m.group(1))
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        name = pascal(m.group(4))
        if m.group(5):
            name += pascal(m.group(5).replace('low bits', 'low').replace('high bits', 'high').replace('low bit', 'low').replace('high bit', 'high'))
        assert name not in seen, name
        seen[name] = 1
        assert word < words
        fields.append((name, word, lo, hi - lo + 1))
    # Coverage: the fields of a word never overlap and cover bits 0..31.
    for w in range(words):
        mask = 0
        for _, word, lo, bits in fields:
            if word != w:
                continue
            m = ((1 << bits) - 1) << lo
            assert mask & m == 0, (w, lo)
            mask |= m
        assert mask == 0xFFFFFFFF, (w, hex(mask))
    return fields


nn_fields = descriptor_fields(nn, 34)
tp_fields = descriptor_fields(tp, 31)
assert len(nn_fields) == 98 and len(tp_fields) == 91, (len(nn_fields), len(tp_fields))

header_fields = []   # (name, byte, shift, bits)
header_ranges = []   # (name, first byte, bytes)
for line in hd.splitlines():
    m = re.match(r'\| (0x[0-9A-F]{2})(?:-(0x[0-9A-F]{2}))? \| (\S+) \| `(\w+)(\[\d+\])?` \|', line)
    if m:
        first = int(m.group(1), 16)
        name = pascal(m.group(4))
        if m.group(2):
            header_ranges.append((name, first, int(m.group(2), 16) - first + 1))
        else:
            b = m.group(3)
            hi, lo = (int(x) for x in b.split(':')) if ':' in b else (int(b), int(b))
            header_fields.append((name, first, lo, hi - lo + 1))
        continue
    m = re.match(r'\| (0x[0-9A-F]+) \+ 4c \| 31:0 \| `(\w+)\[c\]` \|', line)
    if m:
        header_ranges.append((pascal(m.group(2)), int(m.group(1), 16), 4))
assert len(header_fields) == 6 and len(header_ranges) == 5, (header_fields, header_ranges)

# --------------------------------------------------------------------------------------------------------------- NPU stream registers
main_md = open(os.path.join(docs, 'VipNpu.md')).read()
regs = []
for part in (section(main_md, '### 5.5 NPU state', '### 5.6'), section(main_md, '### 5.6 Shared stream', '## 6.')):
    for line in part.splitlines():
        m = re.match(r'\| (0x[0-9A-F]+)(?: / (0x[0-9A-F]+))? \| `(\w+)`(?: / `(\w+)`)? \|', line)
        if not m:
            continue
        regs.append((m.group(3), int(m.group(1), 16)))
        if m.group(2):
            regs.append((m.group(4), int(m.group(2), 16)))
assert len(regs) == 21, len(regs)

out = [LICENSE, '',
       '// The bit layouts of the VIP NPU job descriptors (docs/Hardware/Vivante/VipNpu.Descriptors.md: the NN descriptor, the TP descriptor and the NN',
       '// v8 coefficient header) and the stream-only registers of VipNpu.md sections 5.5 and 5.6. Generated by generate_tables.py beside this file;',
       '// do not edit. Field names are Mesa\'s, as the document gives them; a field is {word, shift, bits}, the header fields {byte, shift, bits}.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::viv_vip {', '',
       '''struct VivVipField {
  uint8_t word, shift, bits;
  constexpr uint32_t mask() const { return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u) << shift; }
  constexpr uint32_t max() const { return bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1u; }
  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }
  constexpr uint32_t take(uint32_t word_value) const { return (word_value & mask()) >> shift; }
};
struct VivVipNamedField {
  const char* name;
  VivVipField field;
};
''']


def emit_fields(prefix, fields, words, label):
    out.append('// --- %s (%d words as Mesa writes it)' % (label, words))
    out.append('inline constexpr uint32_t k%sWords = %d;' % (prefix, words))
    for name, word, lo, bits in fields:
        out.append('inline constexpr VivVipField k%s%s{%d, %d, %d};' % (prefix, name, word, lo, bits))
    out.append('inline constexpr VivVipNamedField k%sFields[] = {' % prefix)
    for name, word, lo, bits in fields:
        out.append('    {"%s", k%s%s},' % (name, prefix, name))
    out.append('};')
    out.append('inline constexpr uint32_t k%sFieldCount = %d;' % (prefix, len(fields)))
    out.append('')


emit_fields('Nn', nn_fields, 34, 'NN descriptor')
emit_fields('Tp', tp_fields, 31, 'TP descriptor')
out.append('// --- NN v8 coefficient header (64 bytes): bit fields by byte, and the byte ranges')
out.append('inline constexpr uint32_t kV8HeaderBytes = 64;')
for name, byte, lo, bits in header_fields:
    out.append('inline constexpr VivVipField kV8Header%s{%d, %d, %d};   // byte, shift, bits' % (name, byte, lo, bits))
for name, first, size in header_ranges:
    out.append('inline constexpr uint32_t kV8Header%sOffset = 0x%02X, kV8Header%sBytes = %d;' % (name, first, name, size))
out.append('')
out.append('// --- Stream-only registers (sections 5.5 and 5.6), byte offsets in the state space')
out.append('namespace reg {')
for name, offset in regs:
    out.append('inline constexpr uint32_t k%s = 0x%04X;' % (pascal(name), offset))
out.append('}  // namespace reg')
out += ['', '}  // namespace hardware::viv_vip', '']
open(os.path.join(root, 'VivVipFields.hpp'), 'w').write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------- vendor reference (16.3)
vendor_md = open(os.path.join(docs, 'VipNpu.VendorReference.md')).read()
NUMBERS = {'one': 1, 'two': 2, 'three': 3, 'four': 4, 'five': 5, 'six': 6}


def descriptor_words(text):
    words = {}
    for line in text.splitlines():
        m = re.match(r'\| (\d+) \| (0x[0-9A-F]{8}) \|', line)
        if m:
            words[int(m.group(1))] = int(m.group(2), 16)
    assert sorted(words) == list(range(32)), 'descriptor table incomplete'
    return [words[i] for i in range(32)]


def byte_table(text, size):
    words = [0] * (size // 4)
    for line in text.splitlines():
        m = re.match(r'\| (0x[0-9A-F]{3}) \| ((?:[0-9A-F]{8} ?){8}) \|', line)
        if not m:
            continue
        at = int(m.group(1), 16)
        assert at % 32 == 0 and at + 32 <= size, 'byte table row outside the buffer'
        for i, w in enumerate(m.group(2).split()):
            words[at // 4 + i] = int(w, 16)
    return words


def io_bytes(text):
    m = re.search(r'Input: (\w+) bytes of (0x[0-9A-F]{2})\. Expected output[^:]*: (\w+) bytes of (0x[0-9A-F]{2})', text)
    count = lambda s: NUMBERS[s] if s in NUMBERS else int(s)
    return count(m.group(1)), int(m.group(2), 16), count(m.group(3)), int(m.group(4), 16)


nn_desc = descriptor_words(section(vendor_md, '## 2. NN job: descriptor', '## 3.'))
nn_ker_text = section(vendor_md, '## 3. NN job: coefficient buffer', '## 4.')
nn_ker_size = int(re.search(r'`NNKer`, (0x[0-9A-F]+) bytes', nn_ker_text).group(1), 16)
nn_ker = byte_table(nn_ker_text, nn_ker_size)
nn_io = io_bytes(nn_ker_text)
tp_desc = [descriptor_words(section(vendor_md, '### 5.%d Core %d' % (i + 1, i), '### 5.%d' % (i + 2) if i < 2 else '## 6.')) for i in range(3)]
tp_ker_text = section(vendor_md, '## 6. TP job: kernel buffer', '## 7.')
tp_ker_size = int(re.search(r'`TPKer`, (0x[0-9A-F]+) bytes', tp_ker_text).group(1), 16)
tp_ker = byte_table(tp_ker_text, tp_ker_size)
tp_io = io_bytes(tp_ker_text)


def word_array(name, words, comment):
    out.append('// %s' % comment)
    out.append('inline constexpr uint32_t %s[%d] = {' % (name, len(words)))
    for i in range(0, len(words), 8):
        out.append('    ' + ' '.join('0x%08Xu,' % w for w in words[i:i + 8]))
    out.append('};')


out = [LICENSE, '',
       '// The vendor\'s stored NN and TP flop-reset jobs of the i.MX 8M Plus NPU (docs/Hardware/Vivante/VipNpu.VendorReference.md; VipNpu.md',
       '// 16.3). Generated by generate_tables.py beside this file; do not edit. The descriptors are the stored words with the vendor\'s',
       '// placeholder addresses (the unit builds them from their parameters and the tests compare); the coefficient and TP kernel buffers are',
       '// the stored bytes, as little-endian words, because their formats (NN v8 run-length mode, the TP kernel header) have no public',
       '// description (VipNpu.md 19).',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::viv_vip::vendor {', '']
word_array('kNnDescriptor', nn_desc, 'VendorReference 2: the NN descriptor (128 bytes).')
out.append('inline constexpr uint32_t kNnCoefficientBytes = 0x%X;' % nn_ker_size)
word_array('kNnCoefficients', nn_ker, 'VendorReference 3: the NN v8 coefficient buffer.')
out.append('inline constexpr uint32_t kNnInputBytes = %d, kNnInputValue = 0x%02X, kNnOutputBytes = %d, kNnOutputValue = 0x%02X;' % nn_io)
out.append('')
out.append('inline constexpr uint32_t kTpCores = 3;')
out.append('// VendorReference 5: the three TP descriptors (128 bytes apart).')
out.append('inline constexpr uint32_t kTpDescriptors[kTpCores][32] = {')
for words in tp_desc:
    out.append('    {')
    for i in range(0, 32, 8):
        out.append('        ' + ' '.join('0x%08Xu,' % w for w in words[i:i + 8]))
    out.append('    },')
out.append('};')
out.append('inline constexpr uint32_t kTpKernelBytes = 0x%X;' % tp_ker_size)
word_array('kTpKernel', tp_ker, 'VendorReference 6: the TP kernel buffer (one 0x140-byte block per core).')
out.append('inline constexpr uint32_t kTpInputBytes = %d, kTpInputValue = 0x%02X, kTpOutputBytes = %d, kTpOutputValue = 0x%02X;' % tp_io)
out += ['', '}  // namespace hardware::viv_vip::vendor', '']
open(os.path.join(root, 'VivVipVendorReference.hpp'), 'w').write('\n'.join(out))
