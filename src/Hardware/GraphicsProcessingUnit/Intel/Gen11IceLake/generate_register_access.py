#!/usr/bin/env python3
# Writes IntelIclRegisterAccess.hpp from docs/Hardware/Intel/Gen11IceLake.RegisterAccess.md. Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/generate_register_access.py
# The companion is the PRM's access types and reset values (18 item 16). This script turns each row into one entry per MMIO offset the
# Gen11 parts have, so a test can check every register the unit writes: not read-only, masked registers written with enable bits, and
# the reset values the unit relies on. Do not edit the output by hand.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md_path = os.path.join(repo, 'docs/Hardware/Intel/Gen11IceLake.RegisterAccess.md')
md = open(md_path, encoding='utf-8').read()

# 5.1: the engine MMIO bases of the engines Ice Lake, Elkhart Lake and Jasper Lake have. The PRM lists engines of the family
# (POCS, VCS1, VCS3...) that no Gen11 part has; those are left out.
ENGINE_BASES = {'RCS': 0x2000, 'BCS': 0x22000, 'VCS0': 0x1C0000, 'VCS2': 0x1D0000, 'VECS0': 0x1C8000}

ROW = re.compile(r'^\| `([^`]+)` \| (.*?) \| (.*?) \| (\d*) \| (.*?) \| (.*?) \| (.*?) \|$')
FIELD = re.compile(r'^(\d+)(?::(\d+))?\s+(.*?)(?:\s+\[([^\]]*)\])?(?:\s+=(\S+))?\s*$')

M_MASKED, M_READ_ONLY, M_WRITE_ONLY, M_LOCK, M_DOUBLE_BUFFERED, M_WRITE_CLEAR, M_PARTIAL = 1, 2, 4, 8, 16, 32, 64


def parse_default(text, width):
    t = text.strip()
    try:
        if t.endswith('h'):
            v = int(t[:-1], 16)
        elif t.endswith('b'):
            v = int(t[:-1], 2)
        else:
            v = int(t, 0) if t.startswith('0x') else int(t, 10)
    except ValueError:
        return None
    return v if v < (1 << width) else None


def parse_offsets(text):
    """(absolute offsets, partial): partial when the PRM row elides instances."""
    text = text.strip()
    m = re.match(r'^engine \+ (0x[0-9A-Fa-f]+) \((.*)\)$', text)
    if m:
        rel = int(m.group(1), 16)
        names = [n.strip() for n in m.group(2).split(',')]
        return [ENGINE_BASES[n] + rel for n in names if n in ENGINE_BASES], False
    if text in ('', '(not given)'):
        return [], False
    partial = '...' in text
    out = []
    for part in text.split(','):
        part = part.strip()
        if re.fullmatch(r'0x[0-9A-Fa-f]+', part):
            out.append(int(part, 16))
    return out, partial


def access_flags(access):
    a = access.strip()
    f = 0
    if a in ('RO', 'RO Variant'):
        f |= M_READ_ONLY
    if a in ('WO',):
        f |= M_WRITE_ONLY
    if 'Lock' in a:
        f |= M_LOCK
    if a == 'Double Buffered':
        f |= M_DOUBLE_BUFFERED
    if a == 'R/WC':
        f |= M_WRITE_CLEAR
    return f


entries = {}
rows = 0
for line in md.splitlines():
    m = ROW.match(line)
    if not m:
        continue
    short, _, offsets_text, size_text, access, fields_text, _ = m.groups()
    rows += 1
    size = int(size_text) if size_text else 32
    if size not in (8, 16, 32, 64):
        continue
    flags = access_flags(access)
    ro_mask = 0
    known = 0
    reset = 0
    fields = [f for f in fields_text.split('<br>') if f.strip()]
    field_count = 0
    ro_fields = 0
    for ftext in fields:
        fm = FIELD.match(ftext.strip())
        if not fm:
            continue
        hi = int(fm.group(1))
        lo = int(fm.group(2)) if fm.group(2) is not None else hi
        if hi < lo:
            hi, lo = lo, hi
        if hi >= size:
            continue
        name, faccess, default = fm.group(3), fm.group(4) or '', fm.group(5)
        width = hi - lo + 1
        bits = ((1 << width) - 1) << lo
        field_count += 1
        # 31:16 named Mask / Mask Bits: the write-enable half of a masked register (Message Mask is a status field, not one).
        if hi == 31 and lo == 16 and re.fullmatch(r'Mask( Bits)?', name.strip()) and size == 32:
            flags |= M_MASKED
            continue
        if faccess.startswith('RO'):
            ro_mask |= bits
            ro_fields += 1
        if 'Lock' in faccess:
            flags |= M_LOCK
        if faccess in ('R/WC', 'WC'):
            flags |= M_WRITE_CLEAR
        if default is not None:
            v = parse_default(default, width)
            if v is not None:
                reset |= v << lo
                known |= bits
    if access.strip() == 'per field' and field_count > 0 and ro_fields == field_count:
        flags |= M_READ_ONLY
    if flags & M_READ_ONLY:
        ro_mask = (1 << size) - 1
    offsets, partial = parse_offsets(offsets_text)
    if partial:
        flags |= M_PARTIAL
    for off in offsets:
        e = (short, size, flags, ro_mask, reset, known)
        if off in entries:
            prev = entries[off]
            # The PRM repeats some registers under a second name: keep the stricter reading (masked or read-only wins).
            merged_flags = prev[2] | flags
            entries[off] = (prev[0], max(prev[1], size), merged_flags, prev[3] | ro_mask, prev[4], prev[5])
        else:
            entries[off] = e

assert rows > 1000, rows
masked = sum(1 for e in entries.values() if e[2] & M_MASKED)
assert masked >= 20, masked
for must in (0x209C, 0x229C, 0x7000, 0xE18C, 0x20C0):
    assert must in entries and entries[must][2] & M_MASKED, hex(must)

out = []
out.append('// Generated by generate_register_access.py from docs/Hardware/Intel/Gen11IceLake.RegisterAccess.md. Do not edit by hand.')
out.append('//')
out.append('// One entry per MMIO offset of the Gen11 parts (engine-relative registers expanded for RCS, BCS, VCS0, VCS2 and VECS0), in offset')
out.append('// order: the PRM access type as flags, the bits a write cannot change, and the reset value of the bits the PRM gives a default for.')
out.append('#pragma once')
out.append('#include <stdint.h>')
out.append('#include "Utility/ArrayView.hpp"')
out.append('')
out.append('namespace hardware::intel_icl::access {')
out.append('')
out.append('inline constexpr uint8_t kMasked = %d;           // bits 31:16 enable bits 15:0' % M_MASKED)
out.append('inline constexpr uint8_t kReadOnly = %d;         // the whole register is read-only' % M_READ_ONLY)
out.append('inline constexpr uint8_t kWriteOnly = %d;        // reads do not return what was written' % M_WRITE_ONLY)
out.append('inline constexpr uint8_t kLock = %d;             // a lock bit: after it is set the register ignores writes' % M_LOCK)
out.append('inline constexpr uint8_t kDoubleBuffered = %d;   // latched at the next vertical blank or arm' % M_DOUBLE_BUFFERED)
out.append('inline constexpr uint8_t kWriteClear = %d;       // written 1 clears' % M_WRITE_CLEAR)
out.append('inline constexpr uint8_t kPartial = %d;          // the PRM row elides instances: not every one is listed' % M_PARTIAL)
out.append('')
out.append('struct RegisterAccess {')
out.append('  uint32_t offset;')
out.append('  uint8_t bits;            // 8, 16, 32 or 64')
out.append('  uint8_t flags;')
out.append('  uint64_t read_only;      // bits a write cannot change')
out.append('  uint64_t reset;          // reset value of the `reset_known` bits')
out.append('  uint64_t reset_known;')
out.append('  const char* name;')
out.append('};')
out.append('')
out.append('inline constexpr RegisterAccess kRegisters[] = {')
for off in sorted(entries):
    name, size, flags, ro, reset, known = entries[off]
    out.append('    {0x%X, %d, %d, 0x%XULL, 0x%XULL, 0x%XULL, "%s"},' % (off, size, flags, ro, reset, known, name))
out.append('};')
out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(entries))
out.append('inline constexpr uint32_t kMaskedCount = %d;' % masked)
out.append('')
out.append('// The entry of `offset` (binary search over the sorted table), or nullptr when the PRM does not describe it.')
out.append('inline const RegisterAccess* find(uint32_t offset) {')
out.append('  uint32_t lo = 0, hi = kRegisterCount;')
out.append('  while (lo < hi) {')
out.append('    const uint32_t mid = lo + (hi - lo) / 2;')
out.append('    const uint32_t at = kRegisters[mid].offset;')
out.append('    if (at == offset) return &kRegisters[mid];')
out.append('    lo = at < offset ? mid + 1 : lo;')
out.append('    hi = at < offset ? hi : mid;')
out.append('  }')
out.append('  return nullptr;')
out.append('}')
out.append('')
out.append('}  // namespace hardware::intel_icl::access')
out.append('')

dst = os.path.join(root, 'IntelIclRegisterAccess.hpp')
open(dst, 'w', encoding='utf-8').write('\n'.join(out))
print('%d rows, %d offsets, %d masked' % (rows, len(entries), masked), file=sys.stderr)
