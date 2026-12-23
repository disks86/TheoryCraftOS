#!/usr/bin/env python3
# Writes the generated headers of the VMware SVGA unit from the companion tables of docs/Hardware/VMware/Svga.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/VMware/Svga/generate_definitions.py
#
#   VmwSvgaRegisters.hpp  <- Svga.Registers.md     index registers, FIFO registers, capability and flag bits, devcap indices, limits (namespace reg)
#   VmwSvgaCommands.hpp   <- Svga.Commands.md      2D and 3D command ids, body sizes, the 2D body-size table (namespace cmd); and every structure layout
#                            Svga.Structures.md    of Svga.Commands.md and Svga.Structures.md: size and field offsets (namespace layout)
#   VmwSvgaEnums.hpp      <- Svga.Enums.md         every enumeration and #define constant (namespace def)
#                            Svga.SurfaceFormats.md the per-format block table (namespace def, kFormats)
# Do not edit the generated headers: change the document and generate again.
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'VMware')


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read()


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

KEYWORDS = {'default', 'register', 'union', 'struct', 'int', 'float', 'char', 'new', 'delete', 'this', 'class', 'template', 'operator', 'private',
            'public', 'protected', 'switch', 'case', 'for', 'while', 'do', 'if', 'else', 'return', 'auto', 'const', 'static', 'signed', 'unsigned',
            'volatile', 'long', 'short', 'double', 'bool', 'true', 'false', 'enum', 'goto', 'break', 'continue', 'typedef', 'sizeof', 'void'}


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


def constant(name, prefixes):
    for p in prefixes:
        if name.startswith(p):
            name = name[len(p):]
            break
    return 'k' + pascal(name)


def number(text):
    text = text.strip()
    m = re.match(r'^(-?(?:0x[0-9A-Fa-f]+|\d+))(?:\s*\(0x[0-9A-Fa-f]+\))?$', text)
    if not m:
        return None
    return int(m.group(1), 0)


def cell_rows(text):
    for line in text.splitlines():
        if line.startswith('|') and not line.startswith('|---'):
            yield [c.strip() for c in line.strip().strip('|').split('|')]


class Constants:
    def __init__(self, what):
        self.what, self.values, self.lines = what, {}, []

    def add(self, name, value, comment=None, kind='uint32_t'):
        if name in self.values:
            if self.values[name] != value:
                raise SystemExit('%s: %s defined as %d and %d' % (self.what, name, self.values[name], value))
            return
        self.values[name] = value
        if value < 0:
            value &= 0xFFFFFFFF
        literal = '0x%X' % value if value > 9 else str(value)
        if kind == 'uint32_t' and value > 0xFFFFFFFF:
            kind = 'uint64_t'
        if kind == 'uint64_t':
            literal += 'ull'
        elif value > 0x7FFFFFFF:
            literal += 'u'
        self.lines.append('inline constexpr %s %s = %s;%s' % (kind, name, literal, ('   // ' + comment) if comment else ''))

    def heading(self, text):
        self.lines.append('')
        self.lines.append('// --- ' + text)


def sections(text, level):
    """(heading, body) for every heading of the given level ('## ', '### ', '#### ')."""
    parts = re.split(r'^(%s.*)$' % re.escape(level), text, flags=re.M)
    yield ('', parts[0])
    for i in range(1, len(parts), 2):
        yield (parts[i][len(level):].strip(), parts[i + 1])


# ---------------------------------------------------------------------------------------------------------------------------------------------
# Registers
registers = read('Svga.Registers.md')
reg = Constants('registers')
index_count = fifo_count = devcap_count = 0
for title, body in sections(registers, '## '):
    if title.startswith('1. Index registers'):
        reg.heading('Index registers (SVGA II: index/value ports; SVGA3: 32-bit MMIO word at 4 * index)')
        for c in cell_rows(body):
            if len(c) == 4 and re.match(r'^\d+$', c[0]) and c[2].startswith('SVGA_'):
                reg.add(constant(c[2], ['SVGA_']), int(c[0]))
                index_count += 1
        for sub, sbody in sections(body, '#### '):
            if not sub:
                continue
            reg.heading(sub)
            for c in cell_rows(sbody):
                if len(c) >= 2 and re.match(r'^SVGA\w+$', c[0]):
                    v = number(c[1])
                    if v is not None:
                        reg.add(constant(c[0], ['SVGA3D_', 'SVGA_']), v)
    elif title.startswith('2. FIFO registers'):
        reg.heading('FIFO registers (SVGA II): word index into FIFO memory')
        for c in cell_rows(body):
            if len(c) == 4 and re.match(r'^\d+$', c[0]) and c[2].startswith('SVGA_FIFO_'):
                reg.add(constant(c[2], ['SVGA_']), int(c[0]))
                fifo_count += 1
        m = re.search(r'SVGA_FIFO_3D_CAPS_SIZE = (\d+) words\. SVGA3D_FIFO_CAPS_RECORD_DEVCAPS = (0x[0-9A-F]+)', body)
        assert m, 'FIFO caps sentence'
        reg.add('kFifo3dCapsSize', int(m.group(1)))
        reg.add('kFifoCapsRecordDevcaps', int(m.group(2), 16))
    elif title.startswith('3. Video overlay registers'):
        reg.heading('Video overlay registers (escape SET_REGS ids), formats, escapes')
        for c in cell_rows(body):
            if len(c) == 2 and re.match(r'^\d+$', c[0]) and c[1].startswith('SVGA_VIDEO_'):
                reg.add(constant(c[1], ['SVGA_']), int(c[0]))
            elif len(c) == 2 and re.match(r'^SVGA\w+$', c[0]):
                v = number(c[1])
                if v is not None:
                    reg.add(constant(c[0], ['SVGA_']), v)
        m = re.search(r'SVGA_VIDEO_FLAG_COLORKEY = (0x[0-9A-F]+)\. Colour key mask SVGA_VIDEO_COLORKEY_MASK = (0x[0-9A-F]+)', body)
        assert m, 'overlay sentence'
        reg.add('kVideoFlagColorkey', int(m.group(1), 16))
        reg.add('kVideoColorkeyMask', int(m.group(2), 16))
    elif title.startswith('4.') or title.startswith('5.') or title.startswith('7.'):
        reg.heading(title)
        for c in cell_rows(body):
            if len(c) == 2 and re.match(r'^SVGA\w+$', c[0]):
                v = number(c[1])
                if v is not None:
                    reg.add(constant(c[0], ['SVGA3D_', 'SVGA_']), v)
    elif title.startswith('6. 3D device capability indices'):
        reg.heading('3D device capability indices (SVGA_REG_DEV_CAP)')
        for c in cell_rows(body):
            if len(c) == 2 and re.match(r'^\d+$', c[0]) and c[1].startswith('SVGA3D_DEVCAP_'):
                reg.add(constant(c[1], ['SVGA3D_']), int(c[0]))
                devcap_count += 1
        for sub, sbody in sections(body, '### '):
            if not sub:
                continue
            reg.heading(sub)
            for c in cell_rows(sbody):
                if len(c) == 2 and re.match(r'^SVGA\w+$', c[0]):
                    v = number(c[1])
                    if v is not None:
                        reg.add(constant(c[0], ['SVGA3D_', 'SVGA_']), v)
                elif len(c) == 4 and c[0].startswith('SVGA3D_HWVERSION_'):
                    reg.add(constant(c[0], ['SVGA3D_']), int(c[3], 16))
m = re.search(r'SVGA3D_DEVCAP_MAX = (\d+)', registers)
reg.add('kDevcapMax', int(m.group(1)))
assert index_count == 88, index_count            # 0..85 and the palette and scratch bases
assert fifo_count == 24, fifo_count   # 0..17, 32, 287..291
assert devcap_count == 262, devcap_count

out = [LICENSE, '',
       '// The registers of the VMware SVGA II / SVGA3 device: every index register, FIFO register, capability and flag bit, overlay register, devcap index and',
       '// limit of docs/Hardware/VMware/Svga.Registers.md. Generated by generate_definitions.py beside this file; do not edit.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::vmw_svga::reg {']
out += reg.lines
out += ['', 'inline constexpr uint32_t kIndexRegisterCount = kRegTop;   // 0 .. SVGA_REG_TOP - 1', '', '}  // namespace hardware::vmw_svga::reg', '']
with open(os.path.join(here, 'VmwSvgaRegisters.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------------------------------------------
# Commands and structure layouts
commands = read('Svga.Commands.md')
structures = read('Svga.Structures.md')
cmd = Constants('commands')
body2d = {}
count3d = 0
cmd.heading('2D commands: id, then a fixed body (no length word), then the variable data of the command')
for c in cell_rows(commands):
    if len(c) == 5 and re.match(r'^\d+$', c[0]) and c[1].startswith('SVGA_CMD_'):
        name = constant(c[1], ['SVGA_CMD_'])
        cmd.add(name, int(c[0]))
        body2d[int(c[0])] = int(c[3]) if c[3] else 0
cmd.heading('3D commands: SVGA3dCmdHeader {id, size}, then `size` bytes; kBytes<Name> is the fixed body (0 where the header gives none)')
ids3d = []
for c in cell_rows(commands):
    if len(c) == 6 and re.match(r'^\d+$', c[0]) and c[1].startswith('SVGA_3D_CMD_'):
        name = 'k3d' + pascal(c[1][len('SVGA_3D_CMD_'):])
        cmd.add(name, int(c[0]))
        ids3d.append((int(c[0]), name, int(c[3]) if c[3] else 0, c[1]))
        count3d += 1
for i, name, size, full in ids3d:
    cmd.add('kBytes' + name[1:], size)
assert len(body2d) == 23, len(body2d)
assert count3d == 248, count3d
m = re.search(r'SVGA_CMD_MAX \((\d+)\)', commands)
cmd.add('kMax2d', int(m.group(1)))

LAYOUT = []
seen = {}
type_sizes = {}
for text in (commands, structures):
    for title, body in sections(text, '#### ') if text is commands else sections(text, '### '):
        m = re.match(r'^(\w+) \((\d+) bytes\)$', title)
        if not m:
            continue
        sname, size = m.group(1), int(m.group(2))
        fields = []
        for c in cell_rows(body):
            if len(c) == 4 and re.match(r'^\d+$', c[0]):
                field = c[3]
                if '(' in field:
                    field = field.split(' ')[0]
                field = re.sub(r'\[.*?\]', '', field).replace('.', '_')
                if not re.match(r'^\w+$', field):
                    continue
                if field in KEYWORDS:
                    field += '_'
                fields.append((field, int(c[0])))
        if sname in seen:
            if seen[sname] != (size, fields):
                raise SystemExit('structure %s differs between companion files' % sname)
            continue
        seen[sname] = (size, fields)
        LAYOUT.append('struct %s {' % sname)
        LAYOUT.append('  static constexpr uint32_t kBytes = %d;' % size)
        used = set()
        for field, offset in fields:
            if field in used:
                continue
            used.add(field)
            LAYOUT.append('  static constexpr uint32_t %s = %d;' % (field, offset))
        LAYOUT.append('};')
assert 'SVGACBHeader' in seen and 'SVGAScreenObject' in seen

table = ['', '// The fixed body of every 2D command, by id; kNoBody2d marks an id that is not a defined command.',
         'inline constexpr uint16_t kNoBody2d = 0xFFFF;',
         'inline constexpr uint16_t kBody2dBytes[kMax2d] = {']
row = []
for i in range(47):
    row.append(str(body2d[i]) if i in body2d else 'kNoBody2d')
table.append('    ' + ', '.join(row) + ',')
table.append('};')
# The 3D ids: a fixed body size for every defined command, kNoBody3d for the retired (DEAD) and reserved ids that a driver must not send.
first3d = min(i for i, _, _, _ in ids3d)
last3d = max(i for i, _, _, _ in ids3d)
by_id = {i: (size, full) for i, _, size, full in ids3d}
table += ['', '// The 3D ids from k3dFirst to k3dLast: the fixed body of each, kNoBody3d for an id that is retired (DEAD), reserved or not defined.',
          'inline constexpr uint32_t k3dFirst = %d, k3dLast = %d;' % (first3d, last3d),
          'inline constexpr uint32_t kNoBody3d = 0xFFFFFFFFu;',
          'inline constexpr uint32_t kBody3dBytes[k3dLast - k3dFirst + 1] = {']
row = []
for i in range(first3d, last3d + 1):
    size, full = by_id.get(i, (None, ''))
    retired = size is None or 'DEAD' in full or 'RESERVED' in full
    row.append('kNoBody3d' if retired else str(size))
for k in range(0, len(row), 16):
    table.append('    ' + ', '.join(row[k:k + 16]) + ',')
table.append('};')

out = [LICENSE, '',
       '// The command language of the VMware SVGA device: every 2D and 3D command id with its fixed body size (docs/Hardware/VMware/Svga.Commands.md), and the',
       '// layout (size and field offsets) of every structure in Svga.Commands.md and Svga.Structures.md. Generated by generate_definitions.py beside this file;',
       '// do not edit.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::vmw_svga::cmd {']
out += cmd.lines + table
out += ['', '}  // namespace hardware::vmw_svga::cmd', '', '// Structure layouts: kBytes, then the byte offset of each field (nested fields joined with _, arrays by their first element).',
        'namespace hardware::vmw_svga::layout {', '']
out += LAYOUT
out += ['', '}  // namespace hardware::vmw_svga::layout', '']
with open(os.path.join(here, 'VmwSvgaCommands.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------------------------------------------
# Enumerations and surface formats
enums = read('Svga.Enums.md')
formats = read('Svga.SurfaceFormats.md')
de = Constants('enums')
for title, body in sections(enums, '### '):
    if not title:
        continue
    rows = [c for c in cell_rows(body) if len(c) == 2 and re.match(r'^SVGA\w*$', c[0])]
    if not rows:
        continue
    de.heading(title)
    for c in rows:
        v = number(c[1])
        if v is None:
            continue
        name = constant(c[0], ['SVGA3D_', 'SVGA_'])
        if name in de.values and de.values[name] != v:
            name = name + 'Alt'   # (a #define that repeats an enumerator's name with another value: kept under its own name)
        de.add(name, v, kind='uint64_t' if v > 0xFFFFFFFF else 'uint32_t')
blockdesc = {}
for c in cell_rows(formats):
    if len(c) == 2 and c[0].startswith('SVGA3DBLOCKDESC_'):
        blockdesc[c[0][len('SVGA3DBLOCKDESC_'):]] = int(c[1], 16)
fmt = []
for c in cell_rows(formats):
    if len(c) == 10 and re.match(r'^\d+$', c[0]):
        w, h, d = (int(x) for x in c[3].split('x'))
        desc = blockdesc.get(c[2], 0)
        planar = 1 if (desc & blockdesc['PLANAR_YUV']) else 0
        fmt.append('    {%d, %d, %d, %s, %s, %d},   // %s %s' % (w, h, d, c[4], c[5], planar, c[0], c[1]))
assert len(fmt) == 154, len(fmt)
out = [LICENSE, '',
       '// Every enumeration and #define constant of the VMware SVGA 3D headers (docs/Hardware/VMware/Svga.Enums.md), and the block table of every surface',
       '// format (Svga.SurfaceFormats.md). Generated by generate_definitions.py beside this file; do not edit.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::vmw_svga::def {']
out += de.lines
out += ['', '// One row per SVGA3dSurfaceFormat: block size in pixels, bytes per block, pitch bytes per block, and whether the format is planar YUV',
        '// (NV12, YV12: Svga.md 9.5 step 4).',
        'struct FormatBlock {', '  uint8_t block_width, block_height, block_depth;', '  uint8_t bytes_per_block, pitch_bytes_per_block;', '  uint8_t planar;', '};',
        'inline constexpr FormatBlock kFormats[] = {']
out += fmt
out += ['};', 'inline constexpr uint32_t kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);', 'static_assert(kFormatCount == %d);' % len(fmt), '',
        '}  // namespace hardware::vmw_svga::def', '']
with open(os.path.join(here, 'VmwSvgaEnums.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('VmwSvgaRegisters.hpp: %d constants; VmwSvgaCommands.hpp: %d constants, %d layouts; VmwSvgaEnums.hpp: %d constants, %d formats' %
      (len(reg.values), len(cmd.values), len(seen), len(de.values), len(fmt)))
