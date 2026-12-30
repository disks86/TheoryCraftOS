#!/usr/bin/env python3
# Writes IntelXeHpgCommandTables.hpp from the command and structure companions of docs/Hardware/Intel/XeHPG.md:
#   XeHPG.Commands.md (MI, blitter, pipeline-control and compute commands), XeHPG.Commands3D.md (3D state commands) and the
#   "Structures" part of XeHPG.Structures.md (the embedded and indirect state structures), plus the default-context command list of
#   XeHPG.Workarounds.md section 3 (Wa_14019789679) resolved to command headers; and, into IntelXeHpgVideoCommandTables.hpp
#   (namespace vcmd), the video commands of XeHPG.CommandsVideo.md.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_commands.py
#
# For each command `NAME` the header gets a namespace `cmd::name` (lower case; a leading digit gets a `c` before it) with
#  - kDwords (0 for a variable-length command), kBias (the DWord Length bias) and kHeader: dword 0 with every fixed field ('= n') of
#    dword 0 set, the DWord Length included (a variable-length command's length is set by the encoder);
#  - one `Field` per field row: {dword, lo, width, kind}, `lo` counted from bit 0 of `dword` (so a 64-bit address field of dwords 2-3
#    is {2, 2, 62}); kind says how a value is placed (Value: shifted to lo; InPlace: an address or offset whose bits stay where they
#    are, the low bits zero);
#  - an embedded structure field as `kNameDword` (the dword the structure starts at) and its structure's name in a comment;
#  - an array's element fields in a nested namespace `element` (`element0`, `element1`, ... when there are several) with kStartBit
#    (counted from bit 0 of dword 0), kElementBits and kCount (0: variable); the element fields are relative to an element's start.
# Structures go to `st::name` the same way (no header), the registers of the "Registers" part of XeHPG.Structures.md to `rg::name`
# (kOffset from the "Offset" line, no header). The generator stops on anything it cannot read, on two fields of one
# command that would get the same C++ name, and on a default-context entry whose length differs from its command's.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs/Hardware/Intel')
target = os.path.join(here, 'IntelXeHpgCommandTables.hpp')
video_target = os.path.join(here, 'IntelXeHpgVideoCommandTables.hpp')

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

SCALAR_TYPES = {'uint', 'int', 'bool', 'address', 'offset', 'float', 'mbo', 'mbz'}


def fail(message):
    sys.stderr.write('generate_commands.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts)


def space_name(name):
    n = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    return 'c' + n if n[:1].isdigit() else n


def field_kind(type_name):
    if type_name in ('address', 'offset'):
        return 'InPlace'
    if type_name == 'int' or re.match(r'^s\d+\.\d+$', type_name):
        return 'Signed'
    if re.match(r'^u\d+\.\d+$', type_name):
        return 'Fixed'
    if type_name == 'float':
        return 'Float'
    return 'Value'


def is_structure_type(type_name, structures):
    if type_name in SCALAR_TYPES or re.match(r'^[su]\d+\.\d+$', type_name):
        return False
    return type_name in structures


class Block:
    def __init__(self, name, source):
        self.name = name
        self.source = source
        self.dwords = None      # None: variable
        self.bias = None
        self.engines = ''
        self.offset = None      # registers: the MMIO offset
        self.rows = []          # (dword_text, bits_text, field, type, default)


def read_blocks(path, start_heading=None, stop_heading=None):
    blocks = []
    current = None
    active = start_heading is None
    for line in open(path, encoding='utf-8').read().splitlines():
        if line.startswith('## '):
            heading = line[3:].strip()
            if start_heading is not None and heading == start_heading:
                active = True
                continue
            if stop_heading is not None and heading == stop_heading:
                active = False
                current = None
                continue
        if not active:
            continue
        m = re.match(r'^### (\S.*)$', line)
        if m:
            current = Block(m.group(1).strip(), os.path.basename(path))
            blocks.append(current)
            continue
        if current is None:
            continue
        m = re.match(r'^Offset (0x[0-9A-Fa-f]+), length (\d+) dword\(s\)\.$', line)
        if m and current.offset is None:
            current.offset = int(m.group(1), 16)
            current.dwords = int(m.group(2))
            continue
        m = re.match(r'^Length (\d+|variable) dwords(?:; length field bias (\d+))?(?:; engines: (.*))?[.,]', line + '.')
        if m and current.bias is None and current.dwords is None:
            current.dwords = None if m.group(1) == 'variable' else int(m.group(1))
            current.bias = int(m.group(2)) if m.group(2) else None
            current.engines = (m.group(3) or '').rstrip('.')
            continue
        if line.startswith('| ') and not line.startswith('| Dword') and not line.startswith('|---'):
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            if len(cells) != 5:
                fail('%s %s: a row of %d cells: %s' % (current.source, current.name, len(cells), line))
            current.rows.append(tuple(cells))
    return blocks


class Group:
    """The fields of a block, or of the elements of one array (arrays nest)."""
    def __init__(self, start_bit=0, element_bits=0, count=0):
        self.start_bit = start_bit          # from bit 0 of the parent element (dword 0 of the block at the top)
        self.element_bits = element_bits
        self.count = count
        self.fields = []
        self.children = []


def name_fields(block, group):
    seen = {}
    for f in group.fields:
        base = f['cname'] + ('Dword' if f['struct'] else '')
        if f.get('wide'):
            base = f['cname']
        f['cname'] = base
        if base in seen:
            # The same name twice (a field listed for two platforms at the same bits, or a split field): number the later ones by
            # dword and bit so each keeps its own constant.
            f['cname'] = '%s_D%dB%d' % (base, f['dword'], f['lo'])
            if f['cname'] in seen:
                fail('%s %s: two fields named %r at the same place' % (block.source, block.name, f['name']))
        seen[f['cname']] = True
    for child in group.children:
        name_fields(block, child)


def parse_rows(block, structures):
    """The block's fields as a tree of Groups: the top group, with one child per array (and their nested arrays)."""
    top = Group()
    stack = [top]       # stack[d]: the group rows of depth d (d leading '+') go to
    for dword_text, bits_text, field, type_name, default in block.rows:
        name = field.strip()
        m = re.match(r'^(\+*)(\d+)(\+?)(?:-\d+)?$', dword_text)
        if not m:
            fail('%s %s: cannot read dword %r' % (block.source, block.name, dword_text))
        depth, first, is_array = len(m.group(1)), int(m.group(2)), m.group(3) == '+'
        if depth >= len(stack):
            fail('%s %s: row %r below no array' % (block.source, block.name, dword_text))
        del stack[depth + 1:]
        if is_array:
            am = re.search(r'array: (variable number of|\d+) elements? of (\d+) bits starting at dword (\d+)(?: bit (\d+))?', name)
            if not am or int(am.group(3)) != first:
                fail('%s %s: cannot read the array row %r' % (block.source, block.name, name))
            count = 0 if am.group(1) == 'variable number of' else int(am.group(1))
            child = Group(first * 32 + int(am.group(4) or 0), int(am.group(2)), count)
            stack[depth].children.append(child)
            stack.append(child)
            continue
        m = re.match(r'^(\d+)(?::(\d+))?$', bits_text)
        if not m:
            fail('%s %s: cannot read bits %r' % (block.source, block.name, bits_text))
        hi = int(m.group(1))
        lo = int(m.group(2)) if m.group(2) is not None else hi
        if lo > hi:
            fail('%s %s: bits %s' % (block.source, block.name, bits_text))
        width = hi - lo + 1
        fixed = None
        dm = re.match(r'^= (\d+)(?:;.*)?$', default)
        if dm:
            fixed = int(dm.group(1))
        struct = type_name if is_structure_type(type_name, structures) else None
        wide = struct is None and width > 64 and lo % 32 == 0 and width % 32 == 0
        if struct is None and width > 64 and not wide:
            fail('%s %s: field %r of %d bits that is no known structure (%s)' % (block.source, block.name, name, width, type_name))
        stack[depth].fields.append({'name': name, 'cname': 'k' + pascal(name), 'dword': first, 'lo': lo, 'width': width,
                                    'kind': field_kind(type_name), 'struct': struct, 'fixed': fixed, 'type': type_name,
                                    'wide': wide})
    name_fields(block, top)
    return top


def normalize(f):
    """lo below 32: whole dwords move into `dword`."""
    d, lo = f['dword'], f['lo']
    d += lo // 32
    lo %= 32
    return d, lo


def emit_field(out, f, indent='    '):
    d, lo = normalize(f)
    if f['struct']:
        out.append('%sinline constexpr uint16_t %s = %d;   // %s' % (indent, f['cname'], d, f['struct']))
        return
    if f.get('wide'):
        # A plain field wider than 64 bits on whole dwords (a table of values): its first dword and its dword count.
        out.append('%sinline constexpr uint16_t %sDword = %d, %sDwords = %d;   // %d bits, %s' %
                   (indent, f['cname'], d, f['cname'], f['width'] // 32, f['width'], f['type']))
        return
    out.append('%sinline constexpr Field %s{%d, %d, %d, FieldKind::%s};' % (indent, f['cname'], d, lo, f['width'], f['kind']))
    if f['fixed'] is not None and d != 0:
        out.append('%sinline constexpr uint64_t %sDefault = %d;' % (indent, f['cname'], f['fixed']))


def header_value(block, fields):
    value = 0
    for f in fields:
        if f['fixed'] is None or f['struct']:
            continue
        d, lo = normalize(f)
        if d != 0:
            continue   # a default of a body field: emitted as the field's kNameDefault
        if f['fixed'] >= (1 << f['width']):
            fail('%s %s: fixed value of %r does not fit' % (block.source, block.name, f['name']))
        value |= f['fixed'] << lo
    return value


def check_length(block, fields):
    if block.dwords is None or block.bias is None:
        return
    for f in fields:
        if f['name'] in ('DWord Length', 'Length') and f['dword'] == 0 and f['lo'] == 0:
            if f['fixed'] is None or f['fixed'] != block.dwords - block.bias:
                fail('%s %s: DWord Length %r against %d dwords bias %d' % (block.source, block.name, f['fixed'], block.dwords, block.bias))
            return
    if block.bias != 1:
        fail('%s %s: no DWord Length field' % (block.source, block.name))


def emit_children(out, group, indent):
    for index, child in enumerate(group.children):
        out.append('%snamespace %s {' % (indent, 'element' if len(group.children) == 1 else 'element%d' % index))
        out.append('%s    inline constexpr uint32_t kStartBit = %d, kElementBits = %d, kCount = %d;' %
                   (indent, child.start_bit, child.element_bits, child.count))
        for f in child.fields:
            emit_field(out, f, indent + '    ')
        emit_children(out, child, indent + '    ')
        out.append('%s}' % indent)


def emit_block(out, block, structures, is_command):
    top = parse_rows(block, structures)
    fields = top.fields
    out.append('// %s (%s)%s' % (block.name, block.source, ('; engines: ' + block.engines) if block.engines else ''))
    out.append('namespace %s {' % space_name(block.name))
    if block.offset is not None:
        out.append('    inline constexpr uint32_t kOffset = 0x%x;' % block.offset)
    out.append('    inline constexpr uint16_t kDwords = %d;' % (block.dwords or 0))
    if is_command:
        check_length(block, fields)
        out.append('    inline constexpr uint8_t kBias = %d;' % (block.bias or 0))
        out.append('    inline constexpr uint32_t kHeader = 0x%08x;' % header_value(block, fields))
    for f in fields:
        emit_field(out, f)
    emit_children(out, top, '    ')
    out.append('}')
    return fields


def main():
    commands = read_blocks(os.path.join(docs, 'XeHPG.Commands.md')) + read_blocks(os.path.join(docs, 'XeHPG.Commands3D.md'))
    structures_blocks = read_blocks(os.path.join(docs, 'XeHPG.Structures.md'), start_heading='Structures', stop_heading='Registers')
    structures = {b.name for b in structures_blocks}
    register_blocks = read_blocks(os.path.join(docs, 'XeHPG.Structures.md'), start_heading='Registers', stop_heading='Enumerations')
    for b in register_blocks:
        if b.offset is None:
            fail('register %s: no offset line' % b.name)
    names = set()
    for b in commands:
        if b.name in names:
            fail('command %s twice' % b.name)
        names.add(b.name)
        if b.bias is None:
            fail('%s %s: no length line' % (b.source, b.name))

    out = [LICENSE, '',
           '// The commands and structures of docs/Hardware/Intel/XeHPG.Commands.md, XeHPG.Commands3D.md and XeHPG.Structures.md (graphics',
           '// 12.55 to 12.74), and the default render context commands of XeHPG.Workarounds.md section 3. Generated by generate_commands.py',
           '// beside this file; do not edit: change the documents and generate again. IntelXeHpgCommandBuilder.hpp writes commands with them.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xehpg {',
           '',
           '// How a value goes into a field: Value is shifted to `lo`; InPlace (addresses and offsets) keeps its bits where they are, with the',
           '// bits below `lo` zero; Signed is two\'s complement in `width` bits; Fixed and Float are the caller\'s encoding of the value.',
           'enum class FieldKind : uint8_t { Value, InPlace, Signed, Fixed, Float };',
           '// A field: `width` bits from bit `lo` (below 32) of dword `dword`, running on into the next dwords for wide fields.',
           'struct Field {',
           '  uint16_t dword;',
           '  uint8_t lo;',
           '  uint8_t width;',
           '  FieldKind kind;',
           '  // The same field inside a structure embedded at dword `at`.',
           '  constexpr Field at(uint16_t at_dword) const { return Field{static_cast<uint16_t>(dword + at_dword), lo, width, kind}; }',
           '};',
           '',
           'namespace cmd {', '']
    command_info = []
    for b in commands:
        fields = emit_block(out, b, structures, True)
        command_info.append((b, header_value(b, fields)))
    out += ['', '// Every command: name, header, length (0: variable) and bias.',
            'struct CommandInfo {', '  const char* name;', '  uint32_t header;', '  uint16_t dwords;', '  uint8_t bias;', '};',
            'inline constexpr CommandInfo kCommands[] = {']
    for b, h in command_info:
        out.append('    {"%s", 0x%08x, %d, %d},' % (b.name, h, b.dwords or 0, b.bias))
    out += ['};', 'inline constexpr uint32_t kCommandCount = %d;' % len(command_info), '', '}  // namespace cmd', '', 'namespace st {', '']
    for b in structures_blocks:
        emit_block(out, b, structures, False)
    out += ['', '}  // namespace st', '',
            '// The registers of the "Registers" part of XeHPG.Structures.md: kOffset (the render engine\'s instance for per-engine registers',
            '// such as CS_CHICKEN1), kDwords and the fields as above.',
            'namespace rg {', '']
    names = set()
    for b in register_blocks:
        if space_name(b.name) in names:
            fail('register %s twice' % b.name)
        names.add(space_name(b.name))
        emit_block(out, b, structures, False)
    out += ['', '}  // namespace rg', '']

    # Workarounds.md section 3: the commands of the default render context.
    wa = open(os.path.join(docs, 'XeHPG.Workarounds.md'), encoding='utf-8').read()
    m = re.search(r'^## 3\. .*?$(.*?)^## ', wa, re.M | re.S)
    if not m:
        fail('Workarounds.md has no section 3')
    by_name = {b.name: (b, h) for b, h in command_info}
    entries = []
    for line in m.group(1).splitlines():
        rm = re.match(r'^\| `([^`]+)` \| (\d+) \|$', line)
        if not rm:
            continue
        name, dwords = rm.group(1), int(rm.group(2))
        im = re.match(r'^(\S+) \(index (\d)\)$', name)
        # "3DSTATE_SO_BUFFER (index n)": the per-index commands 3DSTATE_SO_BUFFER_INDEX_n of the 3D companion (the index is the command,
        # the body stays zero).
        command = '%s_INDEX_%s' % (im.group(1), im.group(2)) if im else name
        if command not in by_name:
            fail('default context command %s (%s) not in the 3D companion' % (name, command))
        block, header = by_name[command]
        if block.dwords is None:
            # A variable-length command (3DSTATE_VERTEX_ELEMENTS): the entry's length goes into the DWord Length field.
            length = [f for f in parse_rows(block, structures).fields if f['name'] == 'DWord Length' and f['dword'] == 0 and f['lo'] == 0]
            if len(length) != 1 or dwords < block.bias or dwords - block.bias >= (1 << length[0]['width']):
                fail('default context command %s: %d dwords do not fit its length field' % (name, dwords))
            header = (header & ~((1 << length[0]['width']) - 1)) | (dwords - block.bias)
        elif block.dwords != dwords:
            fail('default context command %s: %d dwords, the companion says %r' % (name, dwords, block.dwords))
        entries.append((name, command, header, dwords))
    if not entries:
        fail('no default context commands')
    out += ['// Workarounds.md section 3 (Wa_14019789679): header and length of each 3D command the default render context records with a',
            '// zero body, in the companion\'s order.',
            'struct DefaultContextCommand {', '  const char* name;', '  uint32_t header;', '  uint16_t dwords;', '};',
            'inline constexpr DefaultContextCommand kDefaultContextCommands[] = {']
    for name, command, header, dwords in entries:
        out.append('    {"%s", 0x%08x, %d},' % (command, header, dwords))
    out += ['};', 'inline constexpr uint32_t kDefaultContextCommandCount = %d;' % len(entries),
            'inline constexpr uint32_t kDefaultContextCommandDwords = %d;' % sum(e[3] for e in entries), '',
            '}  // namespace hardware::intel_xehpg', '']
    text = '\n'.join(out)
    with open(target, 'w', encoding='utf-8') as f:
        f.write(text)
    print('generate_commands.py: %d commands, %d structures, %d registers, %d default-context commands -> %s' %
          (len(command_info), len(structures_blocks), len(register_blocks), len(entries), os.path.relpath(target, repo)))
    emit_video(structures, names_of_commands=set(b.name for b in commands))


def emit_video(structures, names_of_commands):
    """XeHPG.CommandsVideo.md (MFX, HCP, AVP, VDENC, HuC, SFC, VD_*) into IntelXeHpgVideoCommandTables.hpp, namespace vcmd."""
    video = read_blocks(os.path.join(docs, 'XeHPG.CommandsVideo.md'))
    seen = set()
    variable = []
    for b in video:
        if b.name in seen:
            fail('video command %s twice' % b.name)
        if b.name in names_of_commands:
            fail('video command %s is also in the MI / 3D companions' % b.name)
        seen.add(b.name)
        if b.bias is None:
            fail('%s %s: no length line' % (b.source, b.name))
        # A command whose DWord Length has no fixed value while its fields run past the stated length (HCP_PAK_OBJECT: "Length 2" with
        # fields to dword 4) is taken as variable length: the encoder sets the length (the status file records the document's gap).
        length = [r for r in b.rows if r[2] == 'DWord Length' and r[0] == '0']
        last = max([int(re.match(r'^\+*(\d+)', r[0]).group(1)) for r in b.rows if re.match(r'^\+*\d+', r[0])] or [0])
        if b.dwords is not None and length and not length[0][4].startswith('=') and last >= b.dwords:
            variable.append(b.name)
            b.dwords = None
    out = [LICENSE, '',
           '// The video commands of docs/Hardware/Intel/XeHPG.CommandsVideo.md (MFX, HCP, AVP, VDENC, HuC, SFC and the VD_* commands of the',
           '// video decode engines, graphics 12.55 to 12.74) in the form of IntelXeHpgCommandTables.hpp (Field, the structures in `st`).',
           '// Generated by generate_commands.py beside this file; do not edit: change the document and generate again.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"',
           '',
           'namespace hardware::intel_xehpg::vcmd {', '']
    info = []
    for b in video:
        fields = emit_block(out, b, structures, True)
        info.append((b, header_value(b, fields)))
    out += ['', '// Every video command: name, header, length (0: variable) and bias.',
            'inline constexpr cmd::CommandInfo kVideoCommands[] = {']
    for b, h in info:
        out.append('    {"%s", 0x%08x, %d, %d},' % (b.name, h, b.dwords or 0, b.bias))
    out += ['};', 'inline constexpr uint32_t kVideoCommandCount = %d;' % len(info), '',
            '}  // namespace hardware::intel_xehpg::vcmd', '']
    with open(video_target, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('generate_commands.py: %d video commands (taken as variable length: %s) -> %s' %
          (len(info), ', '.join(variable) or 'none', os.path.relpath(video_target, repo)))


if __name__ == '__main__':
    main()
