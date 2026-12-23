#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Writes the generated headers of the Gen8 unit from the companions of docs/Hardware/Intel/Gen8Broadwell.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/generate_tables.py
#
#   IntelGen8Registers.hpp     every register offset and named bit of Gen8Broadwell.Registers.md
#   IntelGen8CommandTables.hpp DW0 and length of every command of Gen8Broadwell.Commands.md, .MediaCommands.md and .VideoCommands.md
#   IntelGen8GoldenState.hpp   the golden render-state batch rebuilt dword by dword from Gen8Broadwell.GoldenState.md
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Intel')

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
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as f:
        return f.read()


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


# ---------------------------------------------------------------- registers

# CHV_FUSE_GT is written `VLV_GUNIT_BASE + 0x2168`; the main document (section 5.9) gives it as 0x182168.
SYMBOLS = {'VLV_GUNIT_BASE': 0x180000}


def parse_offset(text):
    """(offset, stride) of an offset cell; stride is 0 for a single register."""
    t = text.replace(' ', '')
    t = re.sub(r'\(steered,seeMCRselector\)$', '', t)
    engine = t.startswith('(base)') or t.startswith('((base)')
    t = t.replace('((base)+', '(').replace('(base)+', '')
    t = t.replace('(', '').replace(')', '')
    stride = 0
    m = re.search(r'\+[ni]\*(\d+)', t)
    if m:
        stride = int(m.group(1))
        t = t[:m.start()] + t[m.end():]
    total = 0
    for term in t.split('+'):
        if term in SYMBOLS:
            total += SYMBOLS[term]
        elif re.fullmatch(r'0x[0-9a-fA-F]+', term):
            total += int(term, 16)
        elif re.fullmatch(r'\d+', term):
            total += int(term)
        else:
            fail('cannot read offset %r' % text)
    return engine, total, stride


def parse_field(text):
    """A field cell as ('mask', value) or ('field', lo, width), or None for an expression the header does not carry."""
    t = text.strip()
    m = re.fullmatch(r'bit (\d+)', t)
    if m:
        return ('mask', 1 << int(m.group(1)))
    m = re.fullmatch(r'bits (\d+):(\d+)', t)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        if hi < lo or hi > 31:
            fail('bad bit range %r' % t)
        return ('field', lo, hi - lo + 1)
    m = re.fullmatch(r'value (0x[0-9a-fA-F]+) at bit (\d+) \((0x[0-9a-fA-F]+)\)', t)
    if m:
        value = int(m.group(1), 16) << int(m.group(2))
        if value != int(m.group(3), 16):
            fail('value row disagrees with itself: %r' % t)
        return ('mask', value)
    m = re.fullmatch(r'`(0x[0-9a-fA-F]+)`', t)
    if m:
        return ('mask', int(m.group(1), 16))
    m = re.fullmatch(r'`(\d+)`', t)
    if m:
        return ('mask', int(m.group(1)))
    m = re.fullmatch(r'`BIT\((\d+)\)`', t)
    if m:
        return ('mask', 1 << int(m.group(1)))
    return None


def generate_registers():
    md = read('Gen8Broadwell.Registers.md')
    section = None
    registers = []      # (section, macro name, k-name, offset, stride, steered, fields)
    skipped = []
    for line in md.splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            continue
        if not line.startswith('|') or section not in ('Per-engine registers', 'GT registers'):
            continue
        c = cells(line)
        if len(c) != 4 or c[0] == 'Register' or (c[0] and set(c[0]) <= set('-:')):
            continue
        if c[0]:
            name = c[0].strip('`')
            macro = re.sub(r'\(.*', '', name)
            engine, offset, stride = parse_offset(c[1])
            if engine != (section == 'Per-engine registers'):
                fail('register %s offset form does not match its section' % name)
            steered = 'steered' in c[1]
            registers.append([section, macro, 'k' + pascal(macro), offset, stride, steered, []])
        else:
            if not registers:
                fail('field row before any register')
            field_name = c[2].strip('`')
            field_name = re.sub(r'\(.*', '', field_name)
            parsed = parse_field(c[3])
            if parsed is None:
                skipped.append((registers[-1][1], field_name, c[3]))
                continue
            registers[-1][6].append((field_name, parsed))

    if len(registers) < 150:
        fail('only %d registers read: the companion changed shape' % len(registers))

    names = {}
    out = [LICENSE, '',
           '// Every GT register offset and named bit of docs/Hardware/Intel/Gen8Broadwell.Registers.md (generated there from the Linux register',
           '// headers, filtered to Gen8). Generated from that table by generate_tables.py beside this file: change the document and generate again;',
           '// do not edit this file.',
           '//',
           '// Engine registers are offsets from the engine base (RCS 0x2000, VCS0 0x12000, VCS1 0x1c000, VECS 0x1a000, BCS 0x22000); a register',
           '// repeated n times has its first offset and a k...Stride constant. GT registers are offsets in BAR 0. Fields: a mask (single bits and',
           '// named values, already shifted) or a driver::RegisterField {shift, bits}. Field constants are named after the register they belong',
           '// to (k<Register>_<Field>). The main document is authoritative for which fields Gen8 uses (the companion keeps a few that only later',
           '// generations implement). Masked registers (bits 31:16 enable bits 15:0) are not marked; see section 5 of the main document.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::intel_gen8::reg {', '', 'using Field = driver::RegisterField;', '']

    def claim(n, what):
        if n in names:
            fail('name %s used twice (%s, %s)' % (n, names[n], what))
        names[n] = what

    current = None
    count_fields = 0
    for section, macro, kname, offset, stride, steered, fields in registers:
        if section != current:
            out.append('// ---------------------------------------------------------------- ' + section.lower())
            current = section
        claim(kname, macro)
        note = '   // steered (GEN8_MCR_SELECTOR)' if steered else ''
        out.append('inline constexpr uint32_t %s = 0x%x;%s' % (kname, offset, note))
        if stride:
            claim(kname + 'Stride', macro)
            out.append('inline constexpr uint32_t %sStride = %d;' % (kname, stride))
        for field_name, parsed in fields:
            fname = '%s_%s' % (kname, pascal(field_name))
            claim(fname, macro + '.' + field_name)
            count_fields += 1
            if parsed[0] == 'mask':
                out.append('inline constexpr uint32_t %s = 0x%08x;' % (fname, parsed[1]))
            else:
                out.append('inline constexpr Field %s{%d, %d};' % (fname, parsed[1], parsed[2]))
    out.append('')
    out.append('// Registers read: %d; fields: %d. Fields whose definition is an expression (not carried here):' % (len(registers), count_fields))
    for reg_name, field_name, text in skipped:
        out.append('//   %s.%s = %s' % (reg_name, field_name, text.replace('`', '')))
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(registers))
    out += ['', '}  // namespace hardware::intel_gen8::reg', '']
    return '\n'.join(out), len(registers)


# ---------------------------------------------------------------- commands

def generate_commands():
    entries = []   # (source, name, dw0, length, engines)
    seen = {}

    def add(source, name, dw0, length, engines):
        key = name
        if key in seen:
            if source == 'video':
                # The Intel Media Driver's form wins over genxml's where the two describe the same MFX command (VideoCommands, "Why genxml differs").
                entries[seen[key]] = (source, name, dw0, length, engines)
                return
            fail('command %s listed twice' % name)
        seen[key] = len(entries)
        entries.append((source, name, dw0, length, engines))

    def index(md, source, require):
        in_table = False
        n = 0
        for line in md.splitlines():
            if line.startswith('| Command | DW0'):
                in_table = True
                continue
            if in_table:
                if not line.startswith('|'):
                    break
                c = cells(line)
                if set(c[0]) <= set(':-'):
                    continue
                if not re.fullmatch(r'0x[0-9a-fA-F]{8}', c[1]):
                    fail('%s: bad DW0 in %r' % (source, line))
                length = 0 if c[2] == 'variable' else int(c[2])
                add(source, c[0], int(c[1], 16), length, c[3])
                n += 1
        if n < require:
            fail('%s: only %d commands read' % (source, n))
        return n

    index(read('Gen8Broadwell.Commands.md'), 'render', 100)
    index(read('Gen8Broadwell.MediaCommands.md'), 'media', 30)
    vmd = read('Gen8Broadwell.VideoCommands.md')
    engine = None
    name = None
    nvideo = 0
    for line in vmd.splitlines():
        if line.startswith('## MFX'):
            engine = 'video'
        elif line.startswith('## VEBOX'):
            engine = 'video enhance'
        elif line.startswith('### '):
            name = line[4:].strip()
        else:
            m = re.match(r'- Length (\d+) dwords\. DW0 = (0x[0-9a-fA-F]{8})', line)
            if m and engine and name:
                add('video', name, int(m.group(2), 16), int(m.group(1)), engine)
                nvideo += 1
                name = None
    if nvideo < 30:
        fail('VideoCommands: only %d commands read' % nvideo)

    out = [LICENSE, '',
           '// The command index of docs/Hardware/Intel/Gen8Broadwell.Commands.md, .MediaCommands.md and .VideoCommands.md: every command the Gen8',
           '// command streamers accept, with its header (DW0 with the length field at its default) and its length in dwords (0: variable). Where',
           '// the Intel Media Driver (VideoCommands) and genxml (MediaCommands) describe the same MFX command, the Media Driver row is kept, as the',
           '// VideoCommands companion says to. Generated by generate_tables.py beside this file; do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_gen8::cmd {', '',
           'enum class Source : uint8_t { Render, Media, Video };', '',
           'struct CommandInfo {', '  const char* name;', '  uint32_t dw0;', '  uint16_t length;   // dwords; 0 for a variable length',
           '  Source source;', '  const char* engines;', '};', '']
    kn = {}
    for source, name, dw0, length, engines in entries:
        k = 'k' + pascal(name)
        if k in kn:
            fail('constant %s twice' % k)
        kn[k] = name
        out.append('inline constexpr uint32_t %s = 0x%08x;   // %s dwords' % (k, dw0, length if length else 'variable'))
        out.append('inline constexpr uint16_t %sLength = %d;' % (k, length))
    out += ['', 'inline constexpr CommandInfo kCommands[] = {']
    src = {'render': 'Source::Render', 'media': 'Source::Media', 'video': 'Source::Video'}
    for source, name, dw0, length, engines in entries:
        out.append('    {"%s", 0x%08x, %d, %s, "%s"},' % (name, dw0, length, src[source], engines))
    out += ['};', 'inline constexpr uint32_t kCommandCount = %d;' % len(entries), '',
            '}  // namespace hardware::intel_gen8::cmd', '']
    return '\n'.join(out), len(entries)


# ---------------------------------------------------------------- golden state

def generate_golden():
    md = read('Gen8Broadwell.GoldenState.md')
    m = re.search(r'a data table of\s+(\d+) dwords, (0x[0-9a-f]+) bytes', md)
    if not m:
        fail('GoldenState: size sentence missing')
    total = int(m.group(1))
    if total * 4 != int(m.group(2), 16):
        fail('GoldenState: dword count and byte count disagree')
    words = [0] * total
    written = [False] * total
    relocations = []
    rows = 0
    expect = 0
    end_offset = None
    for line in md.splitlines():
        if not re.match(r'\| 0x[0-9a-f]{3} \| 0x[0-9a-f]{8} \|', line):
            continue
        c = cells(line)
        offset = int(c[0], 16)
        dw0 = int(c[1], 16)
        length = int(c[3])
        if offset != expect:
            fail('GoldenState: command at 0x%x, expected 0x%x' % (offset, expect))
        if offset % 4:
            fail('GoldenState: misaligned command')
        base = offset // 4
        if base + length > total:
            fail('GoldenState: command past the end')
        for i in range(length):
            if written[base + i]:
                fail('GoldenState: overlap at 0x%x' % (offset + 4 * i))
            written[base + i] = True
        words[base] = dw0
        payload = c[4]
        if payload not in ('', 'all zero'):
            for item in payload.split(', '):
                pm = re.fullmatch(r'DW(\d+)=(0x[0-9a-f]{8})( \(\+batch address\))?', item.strip())
                if not pm:
                    fail('GoldenState: payload %r' % item)
                dw = int(pm.group(1))
                if dw < 1 or dw >= length:
                    fail('GoldenState: payload outside the command')
                words[base + dw] = int(pm.group(2), 16)
                if pm.group(3):
                    relocations.append(offset + 4 * dw)
        if c[2] == 'MI_BATCH_BUFFER_END':
            end_offset = offset
        expect = offset + 4 * length
        rows += 1
    if end_offset is None:
        fail('GoldenState: no MI_BATCH_BUFFER_END')
    # The indirect state after the commands: four blend constants of 1.0 in the COLOR_CALC_STATE (bytes 0xdc8 to 0xdd4), the rest zero.
    bm = re.search(r'four blend constants \((0x[0-9a-f]+) to (0x[0-9a-f]+)\) are 1\.0 \((0x[0-9a-f]{8})\)', md)
    if not bm:
        fail('GoldenState: blend constants sentence missing')
    first, last, value = int(bm.group(1), 16), int(bm.group(2), 16), int(bm.group(3), 16)
    for o in range(first, last + 4, 4):
        if o // 4 < expect // 4:
            fail('GoldenState: indirect state overlaps the commands')
        words[o // 4] = value
    rel = re.search(r'They are at byte offsets\s+((?:0x[0-9a-f]+,?\s+)+)and\s+(0x[0-9a-f]+):', md)
    if not rel:
        fail('GoldenState: relocation sentence missing')
    listed = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', rel.group(1) + rel.group(2))]
    if listed != relocations:
        fail('GoldenState: relocations %s from the table, %s from the text' % (relocations, listed))
    for r in relocations:
        if words[r // 4] != 1 or words[r // 4 + 1] != 0:
            fail('GoldenState: relocation slot not 1 / 0')

    out = [LICENSE, '',
           '// The golden render-state batch of docs/Hardware/Intel/Gen8Broadwell.GoldenState.md, rebuilt dword by dword from its table (every',
           '// command header at its offset, every non-zero payload dword, the blend constants of the indirect state; all other dwords are zero).',
           '// Generated by generate_tables.py beside this file, which checks that the commands follow each other without gaps or overlaps and that',
           '// the relocation offsets of the table and of the text agree; do not edit.',
           '//',
           '// Use (GoldenState, "Rules for using it"): copy the batch to a GGTT page, add the batch\'s graphics address to the four relocation',
           '// dwords (low half; the carry goes to the dword after each), pad with MI_NOOP to 64 bytes and append one MI_BATCH_BUFFER_END, and run',
           '// it privileged in the first request of the context being initialised (checklist item F7).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_gen8::golden {', '',
           'inline constexpr uint32_t kDwords = %d;' % total,
           'inline constexpr uint32_t kCommandCount = %d;' % rows,
           'inline constexpr uint32_t kBatchEndOffset = 0x%x;   // byte offset of the MI_BATCH_BUFFER_END' % end_offset,
           'inline constexpr uint32_t kRelocationOffsets[] = {%s};   // bytes; each the low half of a 64-bit base address' %
           ', '.join('0x%x' % r for r in relocations),
           '', 'inline constexpr uint32_t kBatch[kDwords] = {']
    for i in range(0, total, 8):
        out.append('    ' + ' '.join('0x%08x,' % w for w in words[i:i + 8]))
    out += ['};', '', '}  // namespace hardware::intel_gen8::golden', '']
    return '\n'.join(out), rows


def main():
    regs, nreg = generate_registers()
    cmds, ncmd = generate_commands()
    gold, ngold = generate_golden()
    for name, text in (('IntelGen8Registers.hpp', regs), ('IntelGen8CommandTables.hpp', cmds), ('IntelGen8GoldenState.hpp', gold)):
        with open(os.path.join(HERE, name), 'w', encoding='utf-8') as f:
            f.write(text)
    print('generate_tables.py: %d registers, %d commands, golden batch of %d commands' % (nreg, ncmd, ngold))


if __name__ == '__main__':
    main()
