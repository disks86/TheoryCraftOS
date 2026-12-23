#!/usr/bin/env python3
# Writes NvFalconRegisters.hpp and NvFalconStructures.hpp from docs/Hardware/Nvidia/Falcon.Registers.md and Falcon.Structures.md.
# Run from anywhere:   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/generate_tables.py
# The counts asserted below catch a table that changed shape: look at the document, then adjust the parser, never the output.
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
REG_MD = os.path.join(repo, 'docs/Hardware/Nvidia/Falcon.Registers.md')
STRUCT_MD = os.path.join(repo, 'docs/Hardware/Nvidia/Falcon.Structures.md')
MAIN_MD = os.path.join(repo, 'docs/Hardware/Nvidia/Falcon.md')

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
    parts = re.split(r'[^0-9A-Za-z]+', name)
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts if p)


def sections(text, level):
    """Yields (heading, lines) for every heading of exactly `level` hashes."""
    current, lines = None, []
    prefix = '#' * level + ' '
    for line in text.splitlines():
        if line.startswith('#'):
            if current is not None:
                yield current, lines
            current, lines = (line[len(prefix):].strip(), []) if line.startswith(prefix) else (None, [])
            continue
        if current is not None:
            lines.append(line)
    if current is not None:
        yield current, lines


def table_rows(lines):
    rows = []
    for line in lines:
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        rows.append(cells)
    return rows[1:] if rows else rows   # drop the column titles


def bit_range(text):
    """'3:0' -> (0, 4); '6' -> (6, 1); anything else -> None."""
    m = re.fullmatch(r'(\d+):(\d+)', text)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return lo, hi - lo + 1
    m = re.fullmatch(r'(\d+)', text)
    if m:
        return int(m.group(1)), 1
    return None


# ----------------------------------------------------------------------------------------------------------------- registers
def registers():
    text = open(REG_MD).read()
    out = []
    emitted = {}

    def emit(name, value, comment=''):
        if name in emitted:
            assert emitted[name] == value, (name, emitted[name], value)
            return
        emitted[name] = value
        out.append('inline constexpr uint32_t k%s = 0x%x;%s' % (name, value, ('   // ' + comment) if comment else ''))

    def window_name(nv, env):
        name = nv if nv != '-' else env
        name = re.sub(r'\s*\(.*?\)', '', name)            # (0), (n), (PMU only), (via PFALCON2 base), (pre-v3)
        name = name.replace('[0..1]', '').replace('[0..2]', '')
        return name.strip()

    # The falcon register window.
    count = 0
    for heading, lines in sections(text, 2):
        if heading != 'Falcon register window (offset from the falcon base)':
            continue
        out.append('// --- Falcon register window (offsets from the falcon base)')
        for cells in table_rows(lines):
            offset, nv, env = cells[0], cells[1], cells[2]
            if nv.startswith('(no name'):
                emit('BindState', 0x0dc, 'instance bind state (no name in any source)')
                count += 1
                continue
            if 'via PFALCON2' in nv:
                continue   # BCR_CTRL lies in the PFALCON2 window (kP2BcrCtrl)
            if '..' in offset and '+' not in offset:
                continue   # a range of several unnamed or envytools-only registers (method FIFO, breakpoints, scratch groups)
            m = re.fullmatch(r'(0x[0-9a-f]+) \+ 4n', offset)
            if m:
                base = int(m.group(1), 16)
                emit(pascal(window_name(nv, env)) + 'Base', base, 'n = 0..7, stride 4')
                count += 1
                continue
            offsets = [int(o, 16) for o in re.findall(r'0x[0-9a-f]+', offset)]
            raw = nv if nv != '-' else env
            names = [n.strip() for n in re.split(r' / ', re.sub(r'\s*\(.*?\)', '', raw))]
            if len(offsets) > 1 and len(names) == 1 and '[' in names[0]:
                stem = names[0][:names[0].index('[')]
                names = ['%s%d' % (stem, i) for i in range(len(offsets))]
            if len(offsets) > 1:
                assert len(names) == len(offsets), (offset, names)
                for o, n in zip(offsets, names):
                    emit(pascal(n), o)
                count += 1
                continue
            if offset.endswith('..'):
                offsets = offsets[:1]
            emit(pascal(window_name(nv, env)), offsets[0])
            count += 1
        out.append('inline constexpr uint32_t kImemPortStride = 0x10, kDmemPortStride = 0x8, kEmemPortStride = 0x8;')
        out.append('')
    assert count == 89, count

    # Bit fields of the window registers.
    fields = 0
    for heading, lines in sections(text, 4):
        m = re.match(r'(0x[0-9a-f]+) (\w+)', heading)
        if not m:
            continue
        reg = pascal(m.group(2))
        if heading.startswith('0x000 IRQSSET'):
            reg = 'Irq'
        if heading.startswith('0x01c IRQDEST'):
            reg = 'Irqdest'
        if heading.startswith('0x600 FBIF_TRANSCFG'):
            reg = 'FbifTranscfg'
        if heading.startswith('0x0dc bind'):
            reg = 'BindState'
        rows = table_rows(lines)
        if not rows:
            continue
        out.append('// %s' % heading)
        for cells in rows:
            if reg == 'Irq':                                   # | Bit | NVIDIA name | envytools | Meaning |
                rng = bit_range(cells[0])
                name = cells[1].split()[0]
                if rng is None or name == '-':
                    continue
                lo, bits = rng
                mask = ((1 << bits) - 1) << lo
                emit('Irq' + pascal(name), mask)
                fields += 1
                continue
            rng = bit_range(cells[0])
            name = cells[1]
            if rng is None or name in ('-', '') or '<' in name:
                continue
            lo, bits = rng
            fname = pascal(name)
            out.append('inline constexpr Field k%s_%s{%d, %d};' % (reg, fname, lo, bits))
            fields += 1
        out.append('')
    assert fields == 145, fields

    # The PFALCON2 window.
    p2 = 0
    for heading, lines in sections(text, 2):
        if not heading.startswith('PFALCON2 window'):
            continue
        out.append('// --- PFALCON2 window (offsets from the PFALCON2 base: falcon base + 0x1000, NVDEC on GA102 + 0x1c00)')
        for cells in table_rows(lines):
            offsets = [int(o, 16) for o in re.findall(r'0x[0-9a-f]+', cells[0])]
            raw = cells[1]
            suffix = ''
            sm = re.search(r'\((TU102/GA100|TU102|GA102\+)\)', raw)
            if sm:
                suffix = {'TU102/GA100': 'Tu102', 'TU102': 'Tu102', 'GA102+': 'Ga102'}[sm.group(1)]
            raw = re.sub(r'\s*\(.*?\)', '', raw)
            names = [n.strip() for n in re.split(r' / |, ', raw)]
            assert len(names) == len(offsets), (cells[0], names)
            prefix = names[0][:names[0].rfind('_') + 1]
            for i, (o, n) in enumerate(zip(offsets, names)):
                if i > 0 and not n.startswith('RISCV_'):
                    n = (prefix if not n.startswith('TRACE') else 'RISCV_') + n
                emit('P2' + pascal(n) + suffix, o)
                p2 += 1
        out.append('')
    assert p2 == 43, p2

    # Queue registers.
    out.append('// --- Firmware queue head/tail registers (offsets from the falcon base; the FSP row is absolute)')
    q = 0
    for heading, lines in sections(text, 2):
        if not heading.startswith('Firmware queue head/tail'):
            continue
        for cells in table_rows(lines):
            who = {'PMU (GM20B/GP10B LS RTOS)': 'Pmu', 'SEC2 GP102..GV100': 'Sec2Gp102', 'SEC2 TU102, GA102': 'Sec2Tu102',
                   'FSP (GH100+, absolute)': 'Fsp'}[cells[0]]
            for col, what in zip(cells[1:5], ('CmdHead', 'CmdTail', 'MsgHead', 'MsgTail')):
                m = re.fullmatch(r'(0x[0-9a-f]+)(?: \+ (\d)\*i)?', col)
                assert m, col
                emit('Queue%s%s' % (who, what), int(m.group(1), 16))
                if m.group(2):
                    emit('Queue%s%sStride' % (who, what), int(m.group(2)))
                q += 1
    assert q == 16, q
    out.append('')

    # PMU registers used by the fuc firmware.
    out.append('// --- PMU registers (offsets from the PMU falcon base 0x10a000)')
    pm = 0
    for heading, lines in sections(text, 2):
        if not heading.startswith('PMU registers used by'):
            continue
        for cells in table_rows(lines):
            if cells[0] == '0x488 / 0x48c':
                emit('PmuMutexId', 0x488)
                emit('PmuMutexIdRelease', 0x48c)
                pm += 1
                continue
            if cells[0] == '0x9e8 / 0x9ec':
                emit('PmuIdleIntrEn', 0x9e8)
                emit('PmuIdleIntrStatus', 0x9ec)
                pm += 1
                continue
            if cells[0] == '0xe00 + 4i':
                emit('PmuFbifTranscfgBase', 0xe00, 'PWR_FBIF_TRANSCFG(i), stride 4')
                pm += 1
                continue
            offset = int(cells[0], 16)
            name = cells[1]
            if name == '-':
                nm = re.search(r'nvgpu (\w+)', cells[2])
                name = nm.group(1) if nm else None
            elif name == 'debug-mode register':
                name = 'SCPCTL_STAT'
            elif name.startswith('DSCRATCH'):
                name = 'DSCRATCH_GK208' if 'GK208+' in name else 'DSCRATCH_PRE_GK208'
            elif name.startswith('PGOB'):
                name = 'PG_PSW_MASK'
            else:
                name = re.split(r'[ (:]', name)[0]
            if not name:
                continue
            emit('Pmu' + pascal(re.sub(r'^PMU_', '', name)), offset)
            pm += 1
    assert pm == 42, pm
    out.append('')

    # Engine falcon bases.
    out.append('// --- Engine falcon bases (BAR0)')
    eb = 0
    for heading, lines in sections(text, 2):
        if heading != 'Engine falcon bases (BAR0)':
            continue
        for cells in table_rows(lines):
            falcon, chips, base, p2base = cells[0], cells[1], cells[2], cells[3]
            m = re.match(r'(0x[0-9a-f]+)', base)
            if not m:
                continue
            name = re.sub(r'\s*\(.*?\)', '', falcon.replace('(per GPC)', 'GPC')).strip()
            name = pascal(name) + pascal(chips.split()[0])
            emit('Base' + name, int(m.group(1), 16))
            if p2base.startswith('+'):
                emit('Base' + name + 'Falcon2', int(p2base[1:], 16), 'PFALCON2 offset from the falcon base')
            elif p2base.startswith('0x'):
                emit('Base' + name + 'Falcon2', int(p2base, 16) - int(m.group(1), 16), 'PFALCON2 offset from the falcon base')
            eb += 1
    assert eb == 14, eb
    out.append('inline constexpr uint32_t kBaseCeStride = 0x1000, kBaseGpccsGpcStride = 0x8000;')
    out.append('')

    # Fuse registers.
    out.append('// --- Fuse registers for HS firmware versions (GA100+): register = base + (ucode_id - 1) * 4, 16 entries, value in bits 15:0')
    fz = 0
    for heading, lines in sections(text, 2):
        if not heading.startswith('Fuse registers'):
            continue
        for cells in table_rows(lines):
            m = re.match(r'(\w+) \(bit (\d+)\)', cells[0])
            r = re.match(r'(0x[0-9a-f]+)', cells[1])
            emit('Fuse%sBase' % pascal(m.group(1)), int(r.group(1), 16))
            emit('Fuse%sEngineBit' % pascal(m.group(1)), int(m.group(2)))
            fz += 1
    assert fz == 3, fz
    out.append('inline constexpr uint32_t kFuseEntries = 16;')
    out.append('')

    # Related system registers.
    out.append('// --- Related system registers (BAR0)')
    sr = 0
    for heading, lines in sections(text, 2):
        if heading != 'Related system registers':
            continue
        for cells in table_rows(lines):
            offs = re.findall(r'0x[0-9a-f]+', cells[0].split(' ')[0] + ' ' + cells[0])
            words = cells[0].split()
            label = [w for w in words if not w.startswith('0x') and w != '/']
            names = {
                '0x000000': 'PmcBoot0', '0x000200': 'PmcEnable', '0x000260': 'PmcUnk260', '0x020004': 'ThermCtrl1',
                '0x022210': 'Gt215PmuReset', '0x100cd4': 'WprQuery', '0x100ce4': 'FalconMmuPhysSec', '0x1fa81c': 'Wpr2Start',
                '0x1fa820': 'Wpr2End', '0x100cd0': 'Gp102VprQuery', '0x1fa80c': 'Tu102VprStatus', '0x10a040': 'Gm200DevinitStatus',
                '0x0200bc': 'Gh100FspBootStatus', '0xad00bc': 'Gb202FspBootStatus'}
            for o in dict.fromkeys(re.findall(r'0x[0-9a-f]+', cells[0])):
                emit(names[o], int(o, 16))
                sr += 1
    assert sr == 14, sr
    out.append('')

    body = '\n'.join(out)
    header = [LICENSE, '',
              '// The falcon registers of docs/Hardware/Nvidia/Falcon.Registers.md, generated from its tables by generate_tables.py beside this',
              '// file, so that the two cannot drift: change the document and generate again; do not edit this file.',
              '//',
              '// Offsets of the window registers are from the falcon base; PFALCON2 offsets (kP2*) from the PFALCON2 base; system registers and',
              '// engine bases are BAR0 offsets. Interrupt bits are masks (kIrq*); other fields are driver::RegisterField {shift, bits}.',
              '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
              'namespace hardware::nv_falcon::reg {', '', 'using Field = driver::RegisterField;', '']
    return '\n'.join(header) + '\n' + body + '\n}  // namespace hardware::nv_falcon::reg\n'


# ----------------------------------------------------------------------------------------------------------------- structures
def structures():
    text = open(STRUCT_MD).read()
    out = []
    count = 0
    for heading, lines in sections(text, 2):
        m = re.match(r'struct (\w+) \((\d+) bytes\)', heading)
        variable = re.match(r'struct (\w+) \(variable\)', heading)
        meta = heading.startswith('HS v2 metadata')
        if not (m or variable or meta):
            continue
        sname = 'HsV2Metadata' if meta else pascal((m or variable).group(1))
        out.append('namespace %s {' % sname)
        if m:
            out.append('inline constexpr uint32_t kSize = %d;' % int(m.group(2)))
        if meta:
            out.append('inline constexpr uint32_t kSize = 12;')
        seen = set()
        for cells in table_rows(lines):
            offset, size, field = cells[0], cells[1], cells[2]
            if not offset or field.startswith('('):
                continue
            fname = pascal(re.sub(r'\[[^\]]*\]', '', field))
            if fname in seen:
                continue
            seen.add(fname)
            am = re.fullmatch(r'0x([0-9a-f]+) \+ i\*0x([0-9a-f]+) \+ 0x([0-9a-f]+)', offset)
            vm = re.fullmatch(r'0x([0-9a-f]+) ?\+ ?(\d+)\*?(?:N|i\*16|i)?', offset)
            if am:
                out.append('inline constexpr uint32_t k%s = 0x%x, k%sStride = 0x%x;' % (
                    fname, int(am.group(1), 16) + int(am.group(3), 16), fname, int(am.group(2), 16)))
            elif re.fullmatch(r'0x[0-9a-f]+', offset):
                out.append('inline constexpr uint32_t k%s = 0x%x, k%sBytes = %d;' % (fname, int(offset, 16), fname, int(size.split('*')[-1]) if size.isdigit() else 4))
            elif re.fullmatch(r'0x014 \+ i\*16|0x018 \+ i\*16|0x01c \+ i\*16|0x020 \+ i\*16', offset):
                out.append('inline constexpr uint32_t k%s = 0x%x, k%sStride = 16;' % (fname, int(offset[:5], 16), fname))
            elif offset in ('0x014+4N',):
                out.append('inline constexpr uint32_t k%sAfterApps = 0x14;   // + 4 * N' % fname)
            else:
                raise SystemExit('unparsed offset %r in %s' % (offset, heading))
        out.append('}  // namespace %s' % sname)
        out.append('')
        count += 1
    assert count == 44, count
    header = [LICENSE, '',
              '// Byte layouts of the falcon firmware structures of docs/Hardware/Nvidia/Falcon.Structures.md, generated from its tables by',
              '// generate_tables.py beside this file: do not edit. One namespace per structure: kSize, and for every field its offset k<Field>',
              '// with its size k<Field>Bytes, or for a field of an array of structures the offset in element 0 and the element stride.',
              '// All fields are little-endian.',
              '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_falcon::layout {', '']
    return '\n'.join(header) + '\n' + '\n'.join(out) + '}  // namespace hardware::nv_falcon::layout\n'


# ----------------------------------------------------------------------------------------------------------------- sequences
def sequences():
    """The tables of Falcon.md that are sequences rather than layouts: the FECS methods (8.11) and the GK110/GK208 PGOB writes (15.3)."""
    text = open(MAIN_MD).read()
    out = []
    methods = 0
    for heading, lines in sections(text, 3):
        if heading != '8.11 FECS/GPCCS firmware interface':
            continue
        out.append('// --- FECS methods (8.11): the method numbers written to 0x409504')
        for cells in table_rows(lines):
            if len(cells) != 3 or not re.fullmatch(r'0x[0-9a-f]{2}', cells[0]):
                continue
            out.append('inline constexpr uint32_t kFecsMethod%s = %s;   // %s' % (pascal(cells[1]), cells[0], cells[2]))
            methods += 1
    assert methods == 12, methods
    out.append('')
    pgob = []
    for heading, lines in sections(text, 3):
        if heading != '15.3 Graphics power-gating on Kepler (PGOB)':
            continue
        for cells in table_rows(lines):
            if len(cells) == 3 and cells[0].isdigit():
                assert int(cells[0]) == len(pgob) + 1, cells
                pgob.append((int(cells[1], 16), int(cells[2], 16)))
    assert len(pgob) == 16, len(pgob)
    out.append('// --- GK110/GK208 PGOB (15.3): each register written, then polled until bit 31 is clear')
    out.append('struct PgobWrite {')
    out.append('  uint32_t reg, value;')
    out.append('};')
    out.append('inline constexpr PgobWrite kPgobGk110[%d] = {' % len(pgob))
    for r, v in pgob:
        out.append('    {0x%06x, 0x%08x},' % (r, v))
    out.append('};')
    out.append('')
    header = [LICENSE, '',
              '// The sequence tables of docs/Hardware/Nvidia/Falcon.md (8.11 FECS methods, 15.3 GK110/GK208 PGOB writes), generated from the',
              '// document by generate_tables.py beside this file: do not edit.',
              '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_falcon::seq {', '']
    return '\n'.join(header) + '\n' + '\n'.join(out) + '}  // namespace hardware::nv_falcon::seq\n'


open(os.path.join(here, 'NvFalconSequences.hpp'), 'w').write(sequences())
open(os.path.join(here, 'NvFalconRegisters.hpp'), 'w').write(registers())
open(os.path.join(here, 'NvFalconStructures.hpp'), 'w').write(structures())
