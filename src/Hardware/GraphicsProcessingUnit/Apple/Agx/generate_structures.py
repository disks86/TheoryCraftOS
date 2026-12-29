#!/usr/bin/env python3
# Writes AgxStructures.hpp from docs/Hardware/Apple/Agx.Structures.md (the enumerations and the control-stream, state and descriptor
# structures) and AgxFormatTable.hpp from docs/Hardware/Apple/Agx.Formats.md (render formats and sampled formats). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Apple/Agx/generate_structures.py
#
# Every structure becomes a plain struct with one member per field (fixed-value fields are not members: they are always written) and a
# pack / unpack pair built on AgxPack.hpp. Fields that share bits with another field of the same structure (the alternative
# interpretations the companion mentions) become AgxOptionalField members: pack writes only the ones that are set (ORed together).
#
# The format table adds, per channel code, the block geometry (bytes, block width and height) derived from the channel code's name, and
# per API format the four descriptor swizzles derived from the API format's channel order (Agx.Formats.md: formats whose API order
# differs from the hardware order use the RGBA code and reach the API order through the swizzles).
import os, re
root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Apple/Agx.Structures.md')).read()
fmt_md = open(os.path.join(repo, 'docs/Hardware/Apple/Agx.Formats.md')).read()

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
 */
'''

def camel(name):
    words = re.findall(r'[A-Za-z0-9]+', name)
    out = ''.join(w[0].upper() + w[1:] for w in words)
    return out

def enumerator(name):
    words = re.findall(r'[A-Za-z0-9]+', name)
    return 'k' + ''.join(w if any(ch.isdigit() for ch in w) else w[0].upper() + w[1:].lower() for w in words)

def snake(name):
    words = re.findall(r'[A-Za-z0-9]+', name)
    out = '_'.join(w.lower() for w in words)
    if out[0].isdigit(): out = 'f_' + out
    return out

enum_part = md[md.index('## Enumerations'):md.index('## Structures')]
struct_part = md[md.index('## Structures'):]

# --- enumerations
enums = []   # (name, [(value, enumerator)])
for block in re.split(r'\n### ', enum_part)[1:]:
    lines = block.splitlines()
    name = lines[0].strip()
    values = []
    for line in lines[1:]:
        m = re.match(r'\| (0x[0-9A-Fa-f]+|\d+) \| (.+?) \|$', line)
        if m:
            values.append((int(m.group(1), 0), enumerator(m.group(2))))
    names = [v[1] for v in values]
    assert len(set(names)) == len(names), name
    enums.append((name, values))
enum_by_name = {e[0]: e for e in enums}
assert len(enums) == 37, len(enums)

# --- structures
structs = []  # (name, size, [field dict])
for block in re.split(r'\n### ', struct_part)[1:]:
    lines = block.splitlines()
    name = lines[0].strip()
    m = re.search(r'Size (\d+) bytes', block)
    size = int(m.group(1))
    fields = []
    for line in lines:
        m = re.match(r'\| (.+?) \| (\d+)(?:\.\.(\d+))? \| (\d+):(\d+) \| (\d+) \| (.+?) \| (.*?) \| (.*?) \|$', line)
        if not m: continue
        fname = m.group(1)
        first = int(m.group(2)); last = int(m.group(3)) if m.group(3) else first
        width = int(m.group(6))
        assert last - first + 1 == width, (name, fname)
        assert int(m.group(4)) * 32 + int(m.group(5)) == first, (name, fname)
        assert last < size * 8, (name, fname, size)
        ftype = m.group(7).strip()
        encoding = m.group(8).strip()
        fixed = m.group(9).strip()
        enc = ('none', 0)
        if encoding:
            e = re.match(r'(minus|shr|groups)\((\d+)\)', encoding)
            if e: enc = (e.group(1), int(e.group(2)))
            elif encoding.startswith('log2'): enc = ('log2', 0)
            else: raise SystemExit('unknown encoding ' + encoding)
        kind = 'uint'
        enum_name = None
        if ftype.startswith('enum '):
            kind = 'enum'; enum_name = ftype[5:].strip()
            assert enum_name in enum_by_name, enum_name
        elif ftype == 'bool': kind = 'bool'
        elif ftype.startswith('float'): kind = 'float'
        elif ftype.startswith('half'): kind = 'half'
        elif ftype.startswith('lod'): kind = 'lod'
        fixed_value = None
        if fixed:
            if kind == 'bool': fixed_value = 1 if fixed == 'true' else 0
            elif kind == 'enum':
                want = enumerator(fixed)
                hits = [v for v, n in enum_by_name[enum_name][1] if n == want]
                assert hits, (name, fixed)
                fixed_value = hits[0]
            else: fixed_value = int(fixed, 0)
        fields.append(dict(name=fname, member=snake(fname), first=first, width=width, kind=kind, enum=enum_name,
                           enc=enc, fixed=fixed_value))
    members = [f['member'] for f in fields]
    assert len(set(members)) == len(members), (name, members)
    for f in fields:
        f['overlaps'] = any(g is not f and g['first'] <= f['first'] + f['width'] - 1 and f['first'] <= g['first'] + g['width'] - 1
                            for g in fields)
    structs.append((name, size, fields))
assert len(structs) == 84, len(structs)

def ctype(f):
    if f['kind'] == 'enum': return camel(f['enum'])
    if f['kind'] == 'bool': return 'bool'
    if f['kind'] in ('float', 'lod', 'half'): return 'uint32_t'
    return 'uint64_t'

def default(f):
    kind, param = f['enc']
    if f['kind'] == 'enum':
        return '%s{}' % camel(f['enum'])
    if f['kind'] == 'bool': return 'false'
    if kind == 'minus': return str(param)
    if kind == 'log2': return '1'
    return '0'

out = [LICENSE]
out.append('''// Generated by generate_structures.py from docs/Hardware/Apple/Agx.Structures.md. Do not edit.
//
// Every control-stream block, state word, USC record and descriptor of the companion: the enumerations, then per structure a struct with
// one member per field and pack() / unpack() through AgxPack.hpp. Members hold the value before the field's encoding (minus, shr, groups,
// log2); float, half and lod members hold the raw bit pattern. Fixed-value fields (block types, record tags) are not members: pack()
// writes them and unpack() refuses a structure whose fixed fields differ. Members of type AgxOptionalField share bits with another field
// (alternative interpretations chosen by another field): pack() writes only the ones that are set, ORed together.
#pragma once
#include <stdint.h>
#include "AgxPack.hpp"

namespace hardware::agx::cs {
''')
for name, values in enums:
    width = max(v for v, _ in values).bit_length()
    base = 'uint8_t'
    out.append('// Agx.Structures.md, enumeration "%s".' % name)
    out.append('enum class %s : %s {' % (camel(name), base))
    for v, n in values:
        out.append('  %s = 0x%x,' % (n, v))
    out.append('};')
    out.append('constexpr bool is_defined(%s value) {' % camel(name))
    out.append('  switch (value) {')
    for v, n in values:
        out.append('    case %s::%s:' % (camel(name), n))
    out.append('      return true;')
    out.append('  }')
    out.append('  return false;')
    out.append('}')
    out.append('')

def enc_args(f):
    kind, param = f['enc']
    k = {'none': 'AgxEncoding::None', 'minus': 'AgxEncoding::Minus', 'shr': 'AgxEncoding::Shr', 'groups': 'AgxEncoding::Groups',
         'log2': 'AgxEncoding::Log2'}[kind]
    if f['kind'] == 'lod': k = 'AgxEncoding::Lod'
    return '%d, %d, %s, %d' % (f['first'], f['width'], k, param)

for name, size, fields in structs:
    cname = camel(name)
    out.append('// Agx.Structures.md, "%s": %d bytes.' % (name, size))
    out.append('struct %s {' % cname)
    out.append('  static constexpr uint32_t kBytes = %d;' % size)
    for f in fields:
        if f['fixed'] is not None:
            out.append('  static constexpr uint64_t k%sFixed = 0x%x;' % (camel(f['name']), f['fixed']))
    for f in fields:
        if f['fixed'] is not None: continue
        if f['overlaps']:
            out.append('  AgxOptionalField<%s> %s;' % (ctype(f), f['member']))
        else:
            out.append('  %s %s = %s;' % (ctype(f), f['member'], default(f)))
    out.append('};')
    out.append('')
    out.append('[[nodiscard]] inline bool pack(const %s& value, ByteView out) {' % cname)
    out.append('  AgxPacker packer(%s::kBytes);' % cname)
    if all(f['fixed'] is not None for f in fields):
        out.append('  (void)value;')
    for f in fields:
        args = enc_args(f)
        if f['fixed'] is not None:
            out.append('  packer.put_raw(%d, %d, 0x%x);' % (f['first'], f['width'], f['fixed']))
        elif f['overlaps']:
            out.append('  if (value.%s.present) packer.put(%s, static_cast<uint64_t>(value.%s.value));' % (f['member'], args, f['member']))
        else:
            out.append('  packer.put(%s, static_cast<uint64_t>(value.%s));' % (args, f['member']))
    out.append('  return packer.finish(out);')
    out.append('}')
    out.append('')
    out.append('[[nodiscard]] inline bool unpack(ConstByteView in, %s* out) {' % cname)
    out.append('  AgxUnpacker unpacker(in, %s::kBytes);' % cname)
    out.append('  %s value;' % cname)
    for f in fields:
        args = enc_args(f)
        if f['fixed'] is not None:
            out.append('  unpacker.expect(%d, %d, 0x%x);' % (f['first'], f['width'], f['fixed']))
            continue
        target = 'value.%s' % f['member']
        conv = {'enum': 'static_cast<%s>' % ctype(f), 'bool': 'static_cast<bool>', 'uint': '', 'float': 'static_cast<uint32_t>',
                'half': 'static_cast<uint32_t>', 'lod': 'static_cast<uint32_t>'}[f['kind']]
        if f['overlaps']:
            out.append('  %s.set(%s(unpacker.get(%s)));' % (target, conv, args))
        else:
            out.append('  %s = %s(unpacker.get(%s));' % (target, conv, args))
    out.append('  if (!unpacker.ok()) [[unlikely]] return false;')
    out.append('  *out = value;')
    out.append('  return true;')
    out.append('}')
    out.append('')
out.append('}  // namespace hardware::agx::cs')
open(os.path.join(root, 'AgxStructures.hpp'), 'w').write('\n'.join(out) + '\n')

# ------------------------------------------------------------------ formats
render = []
for m in re.finditer(r'^\| ([A-Z0-9]+) \| (\d+) \|$', fmt_md[fmt_md.index('## Render formats'):fmt_md.index('## Sampled formats')], re.M):
    render.append((m.group(1), int(m.group(2))))
assert len(render) == 12, len(render)
render_codes = {n: c for n, c in render}

channels = dict((v, n) for v, n in enum_by_name['Channels'][1])
chan_names = {}
for line in md[md.index('### Channels'):md.index('### Texture Type')].splitlines():
    m = re.match(r'\| (0x[0-9A-Fa-f]+) \| (.+?) \|$', line)
    if m: chan_names[int(m.group(1), 16)] = m.group(2)

def geometry(code):
    # Bytes per block, block width and height, components and whether the code is block-compressed, from the channel code's name.
    n = chan_names[code]
    m = re.match(r'ASTC (\d+)x(\d+)', n)
    if m: return 16, int(m.group(1)), int(m.group(2)), 4, True
    if n.startswith('PVRTC 2bpp'): return 8, 8, 4, 4, True
    if n.startswith('PVRTC 4bpp'): return 8, 4, 4, 4, True
    comp = {'ETC2 RGB8': (8, 3), 'ETC2 RGBA8': (16, 4), 'ETC2 RGB8A1': (8, 4), 'EAC R11': (8, 1), 'EAC RG11': (16, 2),
            'BC1': (8, 4), 'BC2': (16, 4), 'BC3': (16, 4), 'BC4': (8, 1), 'BC5': (16, 2), 'BC6H': (16, 3), 'BC6H Ufloat': (16, 3),
            'BC7': (16, 4)}
    if n in comp: return comp[n][0], 4, 4, comp[n][1], True
    if n in ('GBGR 422', 'BGRG 422'): return 4, 2, 1, 3, False
    if n == 'R32G32B32 (Emulated)': return 12, 1, 1, 3, False
    bits = [int(b) for b in re.findall(r'[RGBAE](\d+)', n)]
    letters = re.findall(r'([RGBAE])\d+', n)
    total = sum(bits)
    assert total % 8 == 0, n
    comps = len([l for l in letters if l != 'E'])
    return total // 8, 1, 1, comps, False

geo = {c: geometry(c) for c in chan_names}

def border_bits(code):
    # Bit width of each stored channel for the Border conversion of Agx.md 11.4; 0 where the document gives no rule (ASTC, PVRTC, 4:2:2).
    n = chan_names[code]
    rule = {'EAC R11': [11], 'EAC RG11': [11, 11], 'BC4': [14], 'BC5': [14, 14], 'BC6H': [16, 16, 16], 'BC6H Ufloat': [16, 16, 16],
            'ETC2 RGB8': [8, 8, 8], 'ETC2 RGBA8': [8, 8, 8, 8], 'ETC2 RGB8A1': [8, 8, 8, 8], 'BC1': [8, 8, 8, 8], 'BC2': [8, 8, 8, 8],
            'BC3': [8, 8, 8, 8], 'BC7': [8, 8, 8, 8], 'R32G32B32 (Emulated)': [32, 32, 32]}
    if n in rule: bits = rule[n]
    elif geo[code][4] or n in ('GBGR 422', 'BGRG 422'): bits = []
    else: bits = [int(b) for b in re.findall(r'[RGBA](\d+)', n)]
    return (bits + [0, 0, 0, 0])[:4]

rows = []
sect = fmt_md[fmt_md.index('## Sampled formats'):]
for line in sect.splitlines():
    m = re.match(r'\| ([A-Z0-9_x]+) \| (.+?) \| (0x[0-9a-f]+) \| (\w+) \| (\d) \| (.+?) \|$', line)
    if not m: continue
    api, chan, code, tname, tcode, rf = m.groups()
    code = int(code, 16)
    assert chan_names[code] == chan, (api, chan)
    rcode = None
    if rf != '-':
        rm = re.match(r'(\w+) \((\d+)\)', rf); assert render_codes[rm.group(1)] == int(rm.group(2)); rcode = int(rm.group(2))
    rows.append((api, code, int(tcode), rcode))
assert len(rows) == 211, len(rows)
apis = [r[0] for r in rows]
assert len(set(apis)) == len(apis)

def swizzle(api, code):
    # Returns the four swizzles (0 R, 1 G, 2 B, 3 A, 4 one, 5 zero): which hardware channel each API component reads.
    base = re.sub(r'_(UNORM|SNORM|UINT|SINT|FLOAT|SRGB|USCALED|SSCALED)$', '', api)
    _, _, _, comps, compressed = geo[code]
    if compressed or base.startswith(('ETC', 'ASTC', 'DXT', 'RGTC', 'BPTC')):
        if re.search(r'_S?RGB(8|_UFLOAT|_FLOAT)?$', api) or re.search(r'_S?RGB(8)?_', api + '_') and 'RGBA' not in api and 'A1' not in api:
            comps = min(comps, 3)   # an RGB-only API format reads alpha as one
        return [0 if comps > 0 else 5, 1 if comps > 1 else 5, 2 if comps > 2 else 5, 3 if comps > 3 else 4]
    if code == 0x36 or base in ('GBGR', 'BGRG'):
        return [0, 1, 2, 4]
    if base.startswith('Z') or base.startswith('X32_S8') or base == 'S8':
        return [0, 5, 5, 4]
    letters = re.findall(r'([RGBAXLIZS])\d+', base)
    if not letters: raise SystemExit('no channels in ' + api)
    pos = {}
    for i, l in enumerate(letters):
        pos.setdefault(l, i)
    if 'I' in pos: return [pos['I']] * 4
    if 'L' in pos:
        a = pos.get('A', 4)
        return [pos['L'], pos['L'], pos['L'], a]
    sw = [pos.get(c, 5) for c in 'RGB'] + [pos.get('A', 4)]
    return sw

def channel_count(api, code):
    base = re.sub(r'_(UNORM|SNORM|UINT|SINT|FLOAT|SRGB|USCALED|SSCALED)$', '', api)
    # The API format's channel count, padding channels (X) included, as the tilebuffer sizing of Agx.md 11.3 counts them.
    if geo[code][4] or base.startswith(('ETC', 'ASTC', 'DXT', 'RGTC', 'BPTC')):
        return len(set(s for s in swizzle(api, code) if s < 4))
    letters = re.findall(r'([RGBAXLIZS])\d+', base)
    return len(letters) or geo[code][3]

fo = [LICENSE]
fo.append('''// Generated by generate_structures.py from docs/Hardware/Apple/Agx.Formats.md and the Channels enumeration of
// docs/Hardware/Apple/Agx.Structures.md. Do not edit.
//
// kAgxChannelGeometry: per channel code, the bytes per block, the block size in pixels and the number of stored components (derived from
// the code's name). kAgxFormats: every sampled API format with its channel code, type, render format (kAgxNoRenderFormat when it cannot
// be rendered to), sRGB, the four swizzles that give the API channel order (0 R, 1 G, 2 B, 3 A, 4 one, 5 zero) and its API component
// count.
#pragma once
#include <stdint.h>

namespace hardware::agx {

struct AgxChannelGeometry {
  uint8_t code;
  uint8_t bytes;          // bytes per block
  uint8_t block_width;
  uint8_t block_height;
  uint8_t components;
  bool compressed;
  uint8_t border_bits[4];   // stored width of each channel for the Border conversion (11.4); 0: no rule in the document
};

inline constexpr AgxChannelGeometry kAgxChannelGeometry[] = {''')
for c in sorted(geo):
    b, w, h, comps, compressed = geo[c]
    bb = border_bits(c)
    fo.append('    {0x%02x, %d, %d, %d, %d, %s, {%d, %d, %d, %d}},  // %s' % (c, b, w, h, comps, 'true' if compressed else 'false',
              bb[0], bb[1], bb[2], bb[3], chan_names[c]))
fo.append('};')
fo.append('')
fo.append('enum class AgxRenderFormat : uint8_t {')
for n, c in render:
    fo.append('  k%s = %d,' % (camel(n.lower()), c))
fo.append('};')
fo.append('inline constexpr uint8_t kAgxNoRenderFormat = 0xff;')
fo.append('')
fo.append('struct AgxFormatInfo {')
fo.append('  const char* name;')
fo.append('  uint8_t channels;')
fo.append('  uint8_t type;')
fo.append('  uint8_t render_format;   // kAgxNoRenderFormat when not renderable')
fo.append('  bool srgb;')
fo.append('  bool srgb_two_channel;')
fo.append('  uint8_t swizzle[4];')
fo.append('  uint8_t api_components;')
fo.append('};')
fo.append('')
fo.append('inline constexpr AgxFormatInfo kAgxFormats[] = {')
for api, code, t, r in rows:
    srgb = '_SRGB' in api or api.endswith('SRGB') or 'SRGBA' in api or 'SRGB8' in api
    two = srgb and geo[code][3] == 2 and geo[code][0] == 2 and not geo[code][4]
    sw = swizzle(api, code)
    fo.append('    {"%s", 0x%02x, %d, %s, %s, %s, {%d, %d, %d, %d}, %d},' % (api, code, t, 'kAgxNoRenderFormat' if r is None else str(r),
              'true' if srgb else 'false', 'true' if two else 'false', sw[0], sw[1], sw[2], sw[3], channel_count(api, code)))
fo.append('};')
fo.append('')
fo.append('}  // namespace hardware::agx')
open(os.path.join(root, 'AgxFormatTable.hpp'), 'w').write('\n'.join(fo) + '\n')
print('AgxStructures.hpp: %d enumerations, %d structures, %d fields; AgxFormatTable.hpp: %d channel codes, %d formats' % (
    len(enums), len(structs), sum(len(s[2]) for s in structs), len(geo), len(rows)))
