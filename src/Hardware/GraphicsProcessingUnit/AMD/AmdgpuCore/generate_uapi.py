#!/usr/bin/env python3
# Writes AmdCoreUapiTables.hpp from docs/Hardware/AMD/AmdgpuCore.Uapi.md (the render-node interface, 17.1) and
# docs/Hardware/AMD/AmdgpuCore.Kfd.md (the compute interface, 17.2): every constant (expressions evaluated), every enumeration, every
# ioctl request code (computed from direction, size, type character and number; the KFD table's own codes are checked against the
# computed ones), and every structure and union with its size and the byte offset, size, element count and signedness of each field.
# Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/generate_uapi.py
# The output is checked in; change the documents and generate again, never edit the header by hand.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
uapi_md = open(os.path.join(repo, 'docs', 'Hardware', 'AMD', 'AmdgpuCore.Uapi.md')).read()
kfd_md = open(os.path.join(repo, 'docs', 'Hardware', 'AMD', 'AmdgpuCore.Kfd.md')).read()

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

# Linux ioctl encoding (include/uapi/asm-generic/ioctl.h): dir << 30 | size << 16 | type << 8 | nr. DRM uses type 'd' and puts the
# driver ioctls at DRM_COMMAND_BASE (0x40) and up (Uapi.md, "Constants").
DIR_NONE, DIR_WRITE, DIR_READ = 0, 1, 2
DRM_TYPE = ord('d')
KFD_TYPE = ord('K')
DRM_COMMAND_BASE = 0x40

CPP_KEYWORDS = {'and', 'or', 'not', 'xor', 'int', 'long', 'short', 'char', 'class', 'struct', 'union', 'private', 'public',
                'protected', 'operator', 'new', 'delete', 'default', 'register', 'template', 'this', 'typename', 'switch',
                'case', 'do', 'for', 'if', 'else', 'while', 'return', 'signed', 'unsigned', 'const', 'volatile', 'static',
                'auto', 'bool', 'true', 'false', 'void', 'enum', 'goto', 'continue', 'break', 'friend', 'virtual', 'export',
                'module', 'import', 'concept', 'requires', 'inline', 'extern', 'float', 'double', 'size'}


def fail(message):
    sys.stderr.write('generate_uapi.py: ' + message + '\n')
    sys.exit(1)


def camel(name):
    return 'k' + ''.join(part[:1].upper() + part[1:].lower() for part in name.split('_') if part)


def field_name(path):
    s = re.sub(r'[^A-Za-z0-9]+', '_', path).strip('_')
    if s.lower() != s:
        s = s.lower()
    if s in CPP_KEYWORDS:
        s += '_'
    if s[:1].isdigit():
        s = 'f_' + s
    return s


def table_rows(lines):
    """Yields the cells of every data row of the markdown tables in `lines`."""
    for line in lines:
        if not line.startswith('|') or line.startswith('|--') or line.startswith('|-'):
            continue
        cells = [c.strip() for c in re.split(r'(?<!\\)\|', line.strip().strip('|'))]
        if cells and cells[0] in ('Name', 'Offset'):
            continue
        yield cells


def split_sections(md):
    """Splits a document into (heading, lines) by ##/### headings."""
    out = []
    heading = None
    lines = []
    for line in md.splitlines():
        if line.startswith('#'):
            if heading is not None:
                out.append((heading, lines))
            heading, lines = line, []
        else:
            lines.append(line)
    if heading is not None:
        out.append((heading, lines))
    return out


def unescape(cell):
    return cell.replace('\\|', '|')


# --- expressions ---------------------------------------------------------------------------------------------------------------------
TOKEN = re.compile(r'\s*(0[xX][0-9a-fA-F]+|\d+|[A-Za-z_]\w*|<<|>>|[()|&~+\-*])')


def evaluate(text, names):
    """Evaluates a C constant expression over integers and known names (no other code: a fixed grammar)."""
    text = unescape(text).strip()
    tokens = []
    pos = 0
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            raise ValueError('cannot read %r at %d' % (text, pos))
        tokens.append(m.group(1))
        pos = m.end()
    out = []
    i = 0
    while i < len(tokens):
        t = tokens[i]
        if t == 'KFD_EC_MASK':
            # KFD_EC_MASK(code) = 1 << (code - 1) (AmdgpuCore.md 17.2.7: "mask bit code - 1").
            if i + 3 >= len(tokens) or tokens[i + 1] != '(' or tokens[i + 3] != ')':
                raise ValueError('bad KFD_EC_MASK in %r' % text)
            out.append('(1 << (%d - 1))' % names[tokens[i + 2]])
            i += 4
            continue
        if re.match(r'^0[xX]', t):
            out.append(str(int(t, 16)))
        elif t.isdigit():
            out.append(str(int(t, 10)))
        elif re.match(r'^[A-Za-z_]', t):
            if t.lower() in ('u', 'ul', 'ull', 'l', 'll'):
                pass
            elif t in names:
                out.append('(%d)' % names[t])
            else:
                raise KeyError(t)
        else:
            out.append(t)
        i += 1
    # Integer suffixes come out as separate name tokens directly after a number: dropped above.
    expr = ' '.join(out)
    if not re.match(r'^[\d\s()|&~+\-*<>]*$', expr):
        raise ValueError('unexpected text in %r' % text)
    return eval(expr, {'__builtins__': {}}, {})


def split_suffix(text):
    # "0xFFFFFFFFu" / "0xfffffffffffff000ull": the tokenizer reads the digits, then the suffix as a name.
    return re.sub(r'(0[xX][0-9a-fA-F]+|\b\d+)([uUlL]+)\b', r'\1 \2', text)


# --- structures ----------------------------------------------------------------------------------------------------------------------
def parse_structs(sections):
    structs = {}
    order = []
    for heading, lines in sections:
        m = re.match(r'### (struct|union) `(\w+)` \((\d+) bytes\)', heading)
        if not m:
            continue
        kind, name, size = m.group(1), m.group(2), int(m.group(3))
        fields = []
        flexible = []
        for cells in table_rows(lines):
            if len(cells) < 4 or not cells[0].startswith('0x'):
                continue
            offset = int(cells[0], 16)
            fsize = int(cells[1])
            ftype = cells[2]
            path = cells[3].strip('`')
            if any(path.startswith(f + '.') for f in flexible):
                continue   # the members of a flexible array's element: the element structure has its own entry
            count = 1
            am = re.search(r'\[(\d*)\]$', ftype)
            if am:
                count = int(am.group(1)) if am.group(1) else 0
            base = re.sub(r'\[\d*\]$', '', ftype).strip()
            scalar = base in ('__u8', '__u16', '__u32', '__u64', '__s8', '__s16', '__s32', '__s64')
            element = fsize // count if count else 0
            if scalar:
                expect = int(re.search(r'(\d+)$', base).group(1)) // 8
                if count and element != expect:
                    fail('%s.%s: %d bytes for %s' % (name, path, fsize, ftype))
                element = expect
            if count == 0:
                flexible.append(path)
            if offset + fsize > size:
                fail('%s.%s ends past the structure' % (name, path))
            fields.append(dict(path=path, offset=offset, size=fsize, element=element, count=count,
                               signed=base.startswith('__s'), scalar=scalar))
        if name in structs:
            fail('structure %s defined twice' % name)
        structs[name] = dict(kind=kind, size=size, fields=fields)
        order.append(name)
    return structs, order


def emit_structs(out, structs, order):
    for name in order:
        s = structs[name]
        out.append('// %s `%s`' % (s['kind'], name))
        out.append('namespace %s {' % name)
        out.append('inline constexpr uint32_t kSize = %d;' % s['size'])
        seen = set()
        for f in s['fields']:
            ident = field_name(f['path'])
            if ident in seen:
                fail('%s: two fields named %s' % (name, ident))
            seen.add(ident)
            out.append('inline constexpr UapiField %s{0x%03X, %d, %d, %d, %s, %s};' % (
                ident, f['offset'], f['size'], f['element'], f['count'], 'true' if f['signed'] else 'false',
                'true' if f['scalar'] else 'false'))
        out.append('}  // namespace %s' % name)
        out.append('')


# --- the render node -----------------------------------------------------------------------------------------------------------------
def build_drm():
    sections = split_sections(uapi_md)
    structs, order = parse_structs(sections)
    names = {}
    constants = []    # (name, value)
    ioctls = []       # (name, nr, dir, argument, size)
    macros = []
    for heading, lines in sections:
        if not heading.startswith('### `'):
            continue
        for cells in table_rows(lines):
            if len(cells) < 2 or not cells[0].startswith('`'):
                continue
            cname = cells[0].strip('`')
            raw = '|'.join(cells[1:]).strip().strip('`')
            if '(' in cname:
                # A function-like macro (AMDGPU_TILING_SET/GET): written by hand as uapi::drm::tiling_set/tiling_get.
                macros.append(cname)
                continue
            m = re.match(r'^DRM_IO(W|R|WR)\(DRM_COMMAND_BASE \+ (\w+), (?:struct|union) (\w+)\)$', unescape(raw))
            if m:
                direction = {'W': DIR_WRITE, 'R': DIR_READ, 'WR': DIR_WRITE | DIR_READ}[m.group(1)]
                arg = m.group(3)
                if arg not in structs:
                    fail('%s: unknown argument %s' % (cname, arg))
                ioctls.append((cname, DRM_COMMAND_BASE + names[m.group(2)], direction, arg, structs[arg]['size']))
                continue
            try:
                value = evaluate(split_suffix(raw), names)
            except (KeyError, ValueError) as e:
                fail('%s: %s' % (cname, e))
            if cname in names:
                fail('constant %s defined twice' % cname)
            names[cname] = value
            constants.append((cname, value))
    if len(ioctls) != 22:
        fail('expected 22 render-node ioctls, found %d' % len(ioctls))
    if sorted(macros) != ['AMDGPU_TILING_GET(value, field)', 'AMDGPU_TILING_SET(field, value)']:
        fail('unexpected function-like macros %s' % macros)
    return constants, ioctls, structs, order


# --- KFD -----------------------------------------------------------------------------------------------------------------------------
def build_kfd():
    sections = split_sections(kfd_md)
    structs, order = parse_structs(sections)
    names = {}
    constants = []
    enums = []        # (enum name, [(name, value)])
    ioctls = []
    # Enumerations first: constants (KFD_EC_MASK_*) refer to them.
    for heading, lines in sections:
        m = re.match(r'### enum `(\w+)`', heading)
        if not m:
            continue
        members = []
        for cells in table_rows(lines):
            if len(cells) < 2 or not cells[0].startswith('`'):
                continue
            mname = cells[0].strip('`')
            value = int(re.match(r'^(-?\d+)', cells[1]).group(1))
            if mname in names:
                fail('enumerator %s defined twice' % mname)
            names[mname] = value
            members.append((mname, value))
        enums.append((m.group(1), members))
    for heading, lines in sections:
        if heading.startswith('## Ioctl request codes'):
            for cells in table_rows(lines):
                if len(cells) < 6 or not cells[0].startswith('`'):
                    continue
                cname = cells[0].strip('`')
                nr = int(cells[1], 16)
                direction = {'none': DIR_NONE, 'in': DIR_WRITE, 'out': DIR_READ, 'in/out': DIR_WRITE | DIR_READ}[cells[2]]
                arg = cells[3].strip('`')
                size = int(cells[4])
                listed = int(cells[5], 16)
                if arg != '-':
                    if arg not in structs:
                        fail('%s: unknown argument %s' % (cname, arg))
                    if structs[arg]['size'] != size:
                        fail('%s: size %d, structure %d' % (cname, size, structs[arg]['size']))
                code = direction << 30 | size << 16 | KFD_TYPE << 8 | nr
                if code != listed:
                    fail('%s: computed 0x%08X, document 0x%08X' % (cname, code, listed))
                ioctls.append((cname, nr, direction, arg if arg != '-' else None, size))
        elif heading.startswith('## Constants') or heading.startswith('## Topology property bits'):
            for cells in table_rows(lines):
                if len(cells) < 2 or not cells[0].startswith('`'):
                    continue
                cname = cells[0].strip('`')
                try:
                    value = evaluate(split_suffix('|'.join(cells[1:]).strip().strip('`')), names)   # an unescaped | splits the cell
                except (KeyError, ValueError) as e:
                    fail('%s: %s' % (cname, e))
                if cname in names:
                    fail('constant %s defined twice' % cname)
                names[cname] = value
                constants.append((cname, value))
    if len(ioctls) != 40:
        fail('expected 40 KFD ioctls, found %d' % len(ioctls))
    return constants, enums, ioctls, structs, order


def ctype(value):
    if value < 0:
        return 'int64_t', str(value)
    if value > 0xFFFFFFFF:
        return 'uint64_t', '0x%Xull' % value
    return 'uint32_t', ('0x%X' % value if value > 9 else str(value))


def emit_constants(out, constants):
    seen = set()
    for name, value in constants:
        ident = camel(name)
        if ident in seen:
            fail('two constants map to %s' % ident)
        seen.add(ident)
        t, v = ctype(value)
        out.append('inline constexpr %s %s = %s;   // %s' % (t, ident, v, name))


def emit_ioctls(out, ioctls, type_char):
    out.append('inline constexpr UapiIoctl kIoctls[] = {')
    for name, nr, direction, arg, size in ioctls:
        code = direction << 30 | size << 16 | type_char << 8 | nr
        out.append('    {"%s", 0x%02X, %d, %d, 0x%08Xu},' % (name, nr, direction, size, code))
    out.append('};')
    for name, nr, direction, arg, size in ioctls:
        code = direction << 30 | size << 16 | type_char << 8 | nr
        out.append('inline constexpr uint32_t %s = 0x%08Xu;   // %s' % (camel(name), code, arg or 'no argument'))


def main():
    drm_constants, drm_ioctls, drm_structs, drm_order = build_drm()
    kfd_constants, kfd_enums, kfd_ioctls, kfd_structs, kfd_order = build_kfd()
    out = [LICENSE, '']
    out.append('// Generated by generate_uapi.py from docs/Hardware/AMD/AmdgpuCore.Uapi.md and AmdgpuCore.Kfd.md. Do not edit: change the')
    out.append('// documents and run the script. The render-node (amdgpu DRM) and compute (/dev/kfd) interfaces: constants, enumerations,')
    out.append('// ioctl request codes and the layout of every argument structure (little-endian, LP64 natural alignment).')
    out.append('#pragma once')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('namespace hardware::amd_core::uapi {')
    out.append('')
    out.append('// One member of an argument structure: byte offset, total size, element size, element count (1 for a scalar; 0 for a')
    out.append('// flexible array), signedness, and whether it is a plain integer (false: a nested structure or union).')
    out.append('struct UapiField {')
    out.append('  uint16_t offset;')
    out.append('  uint16_t size;')
    out.append('  uint16_t element;')
    out.append('  uint16_t count;')
    out.append('  bool is_signed;')
    out.append('  bool scalar;')
    out.append('};')
    out.append('// One ioctl: its name, number, direction (bit 0 user to kernel, bit 1 kernel to user), argument size and request code.')
    out.append('struct UapiIoctl {')
    out.append('  const char* name;')
    out.append('  uint8_t nr;')
    out.append('  uint8_t direction;')
    out.append('  uint16_t size;')
    out.append('  uint32_t request;')
    out.append('};')
    out.append('inline constexpr uint32_t kIocDirWrite = %d, kIocDirRead = %d;' % (DIR_WRITE, DIR_READ))
    out.append('')
    out.append('namespace drm {')
    out.append('inline constexpr uint32_t kIoctlType = 0x%02X;   // \'d\'' % DRM_TYPE)
    out.append('inline constexpr uint32_t kCommandBase = 0x%02X;' % DRM_COMMAND_BASE)
    emit_constants(out, drm_constants)
    out.append('')
    emit_ioctls(out, drm_ioctls, DRM_TYPE)
    out.append('')
    emit_structs(out, drm_structs, drm_order)
    out.append('}  // namespace drm')
    out.append('')
    out.append('namespace kfd {')
    out.append('inline constexpr uint32_t kIoctlType = 0x%02X;   // \'K\'' % KFD_TYPE)
    emit_constants(out, kfd_constants)
    out.append('')
    for ename, members in kfd_enums:
        out.append('namespace %s {' % ename.lower())
        for mname, value in members:
            t, v = ctype(value)
            out.append('inline constexpr %s %s = %s;   // %s' % (t, camel(mname), v, mname))
        out.append('}  // namespace %s' % ename.lower())
    out.append('')
    emit_ioctls(out, kfd_ioctls, KFD_TYPE)
    out.append('')
    emit_structs(out, kfd_structs, kfd_order)
    out.append('}  // namespace kfd')
    out.append('')
    out.append('}  // namespace hardware::amd_core::uapi')
    out.append('')
    path = os.path.join(here, 'AmdCoreUapiTables.hpp')
    with open(path, 'w') as f:
        f.write('\n'.join(out))
    print('wrote %s (%d render-node and %d KFD ioctls, %d + %d structures)' % (
        os.path.relpath(path, repo), len(drm_ioctls), len(kfd_ioctls), len(drm_order), len(kfd_order)))


main()
