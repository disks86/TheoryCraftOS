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
# Writes the generated tables of the Radeon KMS core unit from the companion files of docs/Hardware/AMD/RadeonKmsCore.md, so that the
# tables and the document cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/generate_tables.py
#
#   AmdRadeonPciIds.inc             RadeonKmsCore.PciIds.md       one {device, family, flags} per device ID, sorted by device ID
#   AmdRadeonRegisters.hpp          RadeonKmsCore.Registers.md    AVIVO, DCE4-DCE8, AUX, UVD/UPLL, VCE (one namespace per source header)
#   AmdRadeonLegacyRegisters.hpp    RadeonKmsCore.LegacyRegisters.md
#   AmdRadeonUapi.hpp               RadeonKmsCore.Uapi.md         constants and the fixed-size structure layouts
#   AmdRadeonCombiosTables.inc      RadeonKmsCore.Combios.md      the absolute table pointers (section 2) and the built-in connector
#                                                                 tables of boards without a usable ROM (section 9.1)
#   AmdRadeonAtomParams.hpp         AtomBios.CommandParams.md,    the command table indexes (master list and its aliases), the
#                                   AtomBios.DataTables.md,       byte offsets and sizes of the parameter structures the display
#                                   AtomBios.Constants.md         tables take (ATOM_PARAM_STRUCTS), and the atombios.h / ObjectID.h
#                                                                 constants (the AtomBios document is the dependency of section 12.5)
#
# Every value is evaluated here (names resolved against the entries before them) and written as a plain number; function-like entries
# become constexpr functions of x, checked by evaluating them. Nothing is typed by hand.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'AMD')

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

# The family order of RadeonKmsCore.md section 1 (the index is the enum value; the driver compares families with < and >=).
FAMILIES = ['R100', 'RV100', 'RS100', 'RV200', 'RS200', 'R200', 'RV250', 'RS300', 'RV280', 'R300', 'R350', 'RV350', 'RV380', 'R420',
            'R423', 'RV410', 'RS400', 'RS480', 'RS600', 'RS690', 'RS740', 'RV515', 'R520', 'RV530', 'RV560', 'RV570', 'R580', 'R600',
            'RV610', 'RV630', 'RV670', 'RV620', 'RV635', 'RS780', 'RS880', 'RV770', 'RV730', 'RV710', 'RV740', 'CEDAR', 'REDWOOD',
            'JUNIPER', 'CYPRESS', 'HEMLOCK', 'PALM', 'SUMO', 'SUMO2', 'BARTS', 'TURKS', 'CAICOS', 'CAYMAN', 'ARUBA', 'TAHITI',
            'PITCAIRN', 'VERDE', 'OLAND', 'HAINAN', 'BONAIRE', 'KAVERI', 'KABINI', 'HAWAII', 'MULLINS']
FLAGS = {'MOB': 0x00010000, 'IGP': 0x00020000, '1CRTC': 0x00040000, 'HIERZ': 0x00100000, 'NEWMM': 0x00400000, 'IGPGART': 0x01000000}


def read(name):
    with open(os.path.join(docs, name)) as f:
        return f.read()


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


def check_main_document_order():
    text = read('RadeonKmsCore.md')
    cells = re.findall(r'\| (\d+) \| (\w+) ', text[text.index('### Chip families'):text.index('### Flags')])
    found = {int(i): n for i, n in cells}
    assert [found[i] for i in range(len(found))] == FAMILIES, 'family order differs from RadeonKmsCore.md section 1'


def pci_ids():
    text = read('RadeonKmsCore.PciIds.md')
    rows = re.findall(r'^\| 0x([0-9A-Fa-f]{4}) \| (\w+) \| ([^|]*)\|', text, re.M)
    assert len(rows) == 699, len(rows)
    entries = []
    for device, family, flags in rows:
        value = 0
        for flag in flags.split():
            value |= FLAGS[flag]
        entries.append((int(device, 16), FAMILIES.index(family), value))
    entries.sort()
    assert len({e[0] for e in entries}) == len(entries), 'duplicate device ID'
    # Cross-check with the second table of the companion ("Device IDs by family"): the same IDs for every family.
    by_family = re.findall(r'^\| (\w+) \| (\d+) \| ([0-9A-Fa-f ]+) \|$', text[text.index('## Device IDs by family'):], re.M)
    seen = 0
    for family, count, ids in by_family:
        listed = sorted(int(i, 16) for i in ids.split())
        assert len(listed) == int(count), family
        mine = sorted(e[0] for e in entries if e[1] == FAMILIES.index(family))
        assert listed == mine, family
        seen += len(listed)
    assert seen == 699, seen
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/AMD/RadeonKmsCore.PciIds.md: do not edit. One entry per device ID of the',
           '// radeon driver table, sorted by device ID: {device, family index (AmdRadeonFamily), 0, flag bits (the high 16 bits of the data word)}.',
           '// The bus flags (AGP, PCIE, PCI) and PX are not in the table: they are added at probe time (AmdRadeonFamily.hpp).',
           '// clang-format off']
    for device, family, flags in entries:
        out.append('{0x%04X, %2d, 0, 0x%08X},   // %s' % (device, family, flags, FAMILIES[family]))
    out.append('// clang-format on')
    return '\n'.join(out) + '\n', len(entries)


# ---- constant expressions of the register and interface headers
TOKEN = re.compile(r'\s*(0[xX][0-9a-fA-F]+[uUlL]*|\d+[uUlL]*|[A-Za-z_]\w*|<<|>>|[()~|&+\-*/])')
NUMBER = re.compile(r'(0[xX][0-9a-fA-F]+|\d+)[uUlL]*')


def tokens(expr):
    position, out = 0, []
    expr = expr.strip()
    while position < len(expr):
        m = TOKEN.match(expr, position)
        if not m:
            return None
        out.append(m.group(1))
        position = m.end()
    return out


def evaluate(expr, known, x=None):
    parts = tokens(expr)
    if parts is None:
        return None
    python = []
    for t in parts:
        if NUMBER.fullmatch(t):
            python.append(str(int(NUMBER.fullmatch(t).group(1), 0)))
        elif re.fullmatch(r'[A-Za-z_]\w*', t):
            if t == 'x' and x is not None:
                python.append(str(x))
            elif t in ('U', 'UL', 'ULL', 'u'):
                return None
            elif t in known:
                python.append(str(known[t]))
            else:
                return None
        elif t == '/':
            python.append('//')
        else:
            python.append(t)
    try:
        value = eval(' '.join(python), {'__builtins__': {}})
    except Exception:
        return None
    return value


def c_expression(expr, known):
    # A function-like entry as C: numbers get the u suffix (no signed shifts), names are replaced by their values.
    out = []
    for t in tokens(expr):
        if NUMBER.fullmatch(t):
            out.append('%su' % NUMBER.fullmatch(t).group(1))
        elif t == 'x':
            out.append('x')
        elif re.fullmatch(r'[A-Za-z_]\w*', t):
            out.append('0x%Xu' % (known[t] & 0xFFFFFFFF))
        else:
            out.append(t)
    return ' '.join(out)


def register_header(source, title, namespace, guard_count=None):
    text = read(source)
    sections = re.split(r'^## ', text, flags=re.M)[1:]
    out = [LICENSE, '', '// Generated by generate_tables.py from docs/Hardware/AMD/%s: do not edit.' % source, '// ' + title,
           '// A register entry is its byte offset; a field entry (indented in the table) is its mask, shift or value. Function-like entries are',
           '// constexpr functions of x. Values are 32 bits (a ~ or a wider value is cut to 32 bits, as the 32-bit registers take it).',
           '#pragma once', '#include <stdint.h>', '', 'namespace %s {' % namespace]
    total = skipped = 0
    skipped_names = []
    for section in sections:
        heading = section.splitlines()[0].strip()
        m = re.search(r'(\w+)\.h\b', heading)
        if not m:
            continue
        space = re.sub(r'\W', '_', m.group(1)).lower()
        rows = re.findall(r'^\| (?:\.\. )?`(\w+(?:\(x\))?)` \| `([^`]*)` \|', section, re.M)
        known = {}
        emitted = set()
        out.append('')
        out.append('// ---- %s' % heading)
        out.append('namespace %s {' % space)
        for name, value in rows:
            total += 1
            base = name[:-3] if name.endswith('(x)') else name
            function = name.endswith('(x)') or 'x' in (tokens(value) or [])
            if function:
                if evaluate(value, known, 1) is None or base in emitted:
                    skipped += 1
                    skipped_names.append(name)
                    continue
                emitted.add(base)
                out.append('constexpr uint32_t %s(uint32_t x) { return static_cast<uint32_t>(%s); }' % (base.lower(), c_expression(value, known)))
                continue
            v = evaluate(value, known)
            if base in emitted and v is not None and known.get(base) == v:
                continue   # the header repeats the definition with the same value
            if v is None or base in emitted:
                skipped += 1
                skipped_names.append(name)
                continue
            known[base] = v
            emitted.add(base)
            out.append('inline constexpr uint32_t k%s = 0x%X;' % (pascal(base), v & 0xFFFFFFFF))
        out.append('}  // namespace %s' % space)
    out.append('')
    out.append('}  // namespace %s' % namespace)
    out.append('')
    return '\n'.join(out), total, skipped, skipped_names


def uapi_header():
    text = read('RadeonKmsCore.Uapi.md')
    constants = text[text.index('## Constants'):text.index('## Structure layouts')]
    rows = re.findall(r'^\| `(\w+)` \| `([^`]*)` \|', constants, re.M)
    out = [LICENSE, '', '// Generated by generate_tables.py from docs/Hardware/AMD/RadeonKmsCore.Uapi.md: do not edit.',
           '// The constants of the radeon DRM interface and the layouts of its fixed-size structures (byte offsets, natural alignment).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_radeon::uapi {', '']
    # DRM_COMMAND_BASE is the DRM core's (RadeonKmsCore.md section 17: request numbers are DRM_COMMAND_BASE (0x40) + n).
    known = {'DRM_COMMAND_BASE': 0x40}
    skipped = []
    sizes = {n: int(z) for n, z in re.findall(r'^### `struct (\w+)` \(size (\d+)\)', text, re.M)}
    directions = {'DRM_IO': 0, 'DRM_IOW': 1, 'DRM_IOR': 2, 'DRM_IOWR': 3}
    for name, value in rows:
        m = re.fullmatch(r'(DRM_IO\w*)\((.*?)(?:, struct (\w+))?\)', value)
        if m and m.group(1) in directions:
            number = evaluate(m.group(2), known)
            size = 0 if m.group(3) is None else sizes.get(m.group(3))
            if number is None or size is None:
                skipped.append(name)
                continue
            # The Linux ioctl encoding: direction in bits 31:30, size in bits 29:16, type 'd' (0x64) in bits 15:8, number in bits 7:0.
            v = directions[m.group(1)] << 30 | size << 16 | 0x64 << 8 | number
            known[name] = v
            out.append('inline constexpr uint64_t k%s = 0x%X;' % (pascal(name), v))
            continue
        v = evaluate(value, known)
        if v is None or name in known:
            skipped.append(name)
            continue
        known[name] = v
        out.append('inline constexpr uint64_t k%s = 0x%X;' % (pascal(name), v & 0xFFFFFFFFFFFFFFFF))
    structures = re.findall(r'^### `struct (\w+)` \(size (\d+|-)\)\n\n((?:\|.*\n)+)', text, re.M)
    layouts = 0
    for name, size, table in structures:
        if size == '-':
            continue
        members = re.findall(r'^\| (\d+) \| (\d+) \| `[^`]*` \| `(\w+)` \|', table, re.M)
        out.append('')
        out.append('struct %sLayout {' % pascal(name.replace('drm_radeon_', '')))
        out.append('  static constexpr uint32_t kStructBytes = %s;' % size)
        end = 0
        for offset, bytes_, member in members:
            out.append('  static constexpr uint32_t k%sOffset = %s, k%sBytes = %s;' % (pascal(member), offset, pascal(member), bytes_))
            end = max(end, int(offset) + int(bytes_))
        assert end <= int(size), name
        out.append('};')
        layouts += 1
    out += ['', '}  // namespace hardware::amd_radeon::uapi', '']
    return '\n'.join(out), len(rows), skipped, layouts


# ---- the COMBIOS companion: table pointers (section 2) and the built-in connector tables (section 9.1)
COMBIOS_TYPES = {'LVDS': 'Lvds', 'VGA': 'Vga', 'DVII': 'DviI', 'DVID': 'DviD', 'SVIDEO': 'SVideo'}
COMBIOS_DEVICES = {'LCD1': 'kLcd1', 'CRT1': 'kCrt1', 'CRT2': 'kCrt2', 'TV1': 'kTv1', 'DFP1': 'kDfp1', 'DFP2': 'kDfp2'}
COMBIOS_DDC = {'none': 'None', 'DVI': 'Dvi', 'VGA': 'Vga', 'CRT2': 'Crt2', 'MONID': 'Monid'}
COMBIOS_HPD = {'NONE': 'None', '1': 'Hpd1', '2': 'Hpd2'}
COMBIOS_OBJECTS = {'LVDS': 'Lvds', 'VGA': 'Vga', 'SVIDEO': 'SVideo', 'SINGLE_LINK_DVI_I': 'SingleLinkDviI',
                   'DUAL_LINK_DVI_I': 'DualLinkDviI', 'SINGLE_LINK_DVI_D': 'SingleLinkDviD'}
COMBIOS_BOARDS = ['IBOOK', 'POWERBOOK_EXTERNAL', 'POWERBOOK_INTERNAL', 'POWERBOOK_VGA', 'MINI_EXTERNAL', 'MINI_INTERNAL',
                  'IMAC_G5_ISIGHT', 'EMAC', 'RN50_POWER', 'MAC_X800', 'MAC_G5_9600', 'SAM440EP', 'MAC_G4_SILVER', 'SUN_XVR300']


def combios_tables():
    text = read('RadeonKmsCore.Combios.md')
    section = text[text.index('## 2. Table pointers'):text.index('Relative tables')]
    pointers = []
    for row in re.findall(r'^\|(.*)\|$', section, re.M):
        cells = [c.strip() for c in row.split('|')]
        for i in range(0, len(cells) - 1, 2):
            m = re.fullmatch(r'0x([0-9a-f]+)', cells[i])
            if m:
                name = cells[i + 1].split(' (')[0]
                pointers.append((int(m.group(1), 16), name))
    pointers.sort()
    assert len(pointers) == 34 and len({p for p, _ in pointers}) == 34, pointers
    section = text[text.index('The named tables'):text.index('## 10.')]
    rows = re.findall(r'^\| (\w+) \| (\d) \| (\w+) \| ([\w+]+) \| (\w+) \| (\w+) \| (\w+) \|$', section, re.M)
    assert len(rows) == 38, len(rows)
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/AMD/RadeonKmsCore.Combios.md: do not edit. Included by AmdRadeonCombios.cpp',
           '// inside namespace hardware::amd_radeon, after the enumerations of AmdRadeonCombios.hpp.',
           '// clang-format off',
           '// Section 2: the absolute table pointers (the word at header + p), by p.',
           'inline constexpr CombiosPointer kCombiosPointers[] = {']
    for p, name in pointers:
        out.append('    {CombiosTable::%s, 0x%02x},' % (pascal(name), p))
    out += ['};', '', '// Section 9.1: the built-in connector tables, in the order of the companion.',
            'inline constexpr BuiltinConnector kBuiltinConnectors[] = {']
    for board, cid, ctype, devices, ddc, hpd, obj in rows:
        assert board in COMBIOS_BOARDS, board
        dev = ' | '.join('device::' + COMBIOS_DEVICES[d] for d in devices.split('+'))
        out.append('    {BoardTable::%s, %s, ConnectorKind::%s, %s, DdcLine::%s, HpdPin::%s, ConnectorObject::%s},'
                   % (pascal(board), cid, COMBIOS_TYPES[ctype], dev, COMBIOS_DDC[ddc], COMBIOS_HPD[hpd], COMBIOS_OBJECTS[obj]))
    out += ['};', '// clang-format on', '']
    return '\n'.join(out), len(pointers), len(rows)


def agp_quirks():
    text = read('RadeonKmsCore.Platform.md')
    section = text[text.index('### 1.1 AGP mode quirks'):text.index('## 2. ACPI methods')]
    rows = re.findall(r'^\| 0x([0-9a-f]{4}):0x([0-9a-f]{4}) \| 0x([0-9a-f]{4}):0x([0-9a-f]{4}) \| 0x([0-9a-f]{4}):0x([0-9a-f]{4}) \| (\d)x \|$',
                      section, re.M)
    assert len(rows) == 27, len(rows)
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/AMD/RadeonKmsCore.Platform.md 1.1: do not edit. Included by',
           '// AmdRadeonAgp.cpp inside namespace hardware::amd_radeon, after AgpQuirk of AmdRadeonAgp.hpp.',
           '// clang-format off',
           '// Host bridge vendor, device; GPU vendor, device; subsystem vendor, device; the AGP rate (1, 2, 4 or 8).',
           'inline constexpr AgpQuirk kAgpQuirks[] = {']
    for hv, hd, gv, gd, sv, sd, rate in rows:
        assert rate in '1248', rate
        out.append('    {0x%s, 0x%s, 0x%s, 0x%s, 0x%s, 0x%s, %s},' % (hv, hd, gv, gd, sv, sd, rate))
    out += ['};', '// clang-format on', '']
    return '\n'.join(out), len(rows)


# The parameter structures of the command tables this unit calls (RadeonKmsCore.md 12.5, 12.8, 12.10, 12.11).
ATOM_PARAM_STRUCTS = [
    'ENABLE_CRTC_PARAMETERS', 'BLANK_CRTC_PARAMETERS', 'ENABLE_DISP_POWER_GATING_PARAMETERS_V2_1', 'SET_CRTC_OVERSCAN_PARAMETERS',
    'SELECT_CRTC_SOURCE_PARAMETERS', 'SELECT_CRTC_SOURCE_PARAMETERS_V2', 'SELECT_CRTC_SOURCE_PARAMETERS_V3', 'ENABLE_SCALER_PARAMETERS',
    'SET_CRTC_USING_DTD_TIMING_PARAMETERS', 'SET_CRTC_TIMING_PARAMETERS', 'ENABLE_YUV_PARAMETERS',
    'ADJUST_DISPLAY_PLL_PARAMETERS', 'ADJUST_DISPLAY_PLL_INPUT_PARAMETERS_V3', 'ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3',
    'PIXEL_CLOCK_PARAMETERS', 'PIXEL_CLOCK_PARAMETERS_V2', 'PIXEL_CLOCK_PARAMETERS_V3', 'PIXEL_CLOCK_PARAMETERS_V5',
    'PIXEL_CLOCK_PARAMETERS_V6', 'SET_PIXEL_CLOCK_PS_ALLOCATION',
    'ENABLE_SPREAD_SPECTRUM_ON_PPLL', 'ENABLE_SPREAD_SPECTRUM_ON_PPLL_V2', 'ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3',
    'ENABLE_LVDS_SS_PARAMETERS', 'ENABLE_LVDS_SS_PARAMETERS_V2',
    'PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS',
    'DAC_ENCODER_CONTROL_PARAMETERS', 'DAC_LOAD_DETECTION_PARAMETERS', 'TV_ENCODER_CONTROL_PARAMETERS',
    'ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS', 'DVO_ENCODER_CONTROL_PARAMETERS', 'DVO_ENCODER_CONTROL_PARAMETERS_V3', 'DVO_ENCODER_CONTROL_PARAMETERS_V1_4',
    'LVDS_ENCODER_CONTROL_PARAMETERS', 'LVDS_ENCODER_CONTROL_PARAMETERS_V2', 'DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS',
    'DIG_ENCODER_CONTROL_PARAMETERS', 'DIG_ENCODER_CONTROL_PARAMETERS_V2', 'DIG_ENCODER_CONTROL_PARAMETERS_V3',
    'DIG_ENCODER_CONTROL_PARAMETERS_V4', 'ENCODER_STREAM_SETUP_PARAMETERS_V5', 'ENCODER_LINK_SETUP_PARAMETERS_V5',
    'DP_PANEL_MODE_SETUP_PARAMETERS_V5', 'ENCODER_GENERIC_CMD_PARAMETERS_V5',
    'ATOM_DIG_ENCODER_CONFIG_V2', 'ATOM_DIG_ENCODER_CONFIG_V3', 'ATOM_DIG_ENCODER_CONFIG_V4',
    'DIG_TRANSMITTER_CONTROL_PARAMETERS', 'DIG_TRANSMITTER_CONTROL_PARAMETERS_V2', 'DIG_TRANSMITTER_CONTROL_PARAMETERS_V3',
    'DIG_TRANSMITTER_CONTROL_PARAMETERS_V4', 'DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5', 'DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6',
    'ATOM_DIG_TRANSMITTER_CONFIG_V2', 'ATOM_DIG_TRANSMITTER_CONFIG_V3', 'ATOM_DIG_TRANSMITTER_CONFIG_V4', 'ATOM_DIG_TRANSMITTER_CONFIG_V5',
    'EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3', 'DP_ENCODER_SERVICE_PARAMETERS', 'DP_ENCODER_SERVICE_PARAMETERS_V2',
]
# The parts of AtomBios.Constants.md whose constants are written: atombios.h (command tables, data tables, scratch bits, misc) and ObjectID.h.
ATOM_CONSTANT_SECTIONS = [('## atombios.h: command table portion', '## atomfirmware.h'), ('## ObjectID.h', None)]


def field_identifier(name):
    name = name.replace('.', '_').replace('[', '').replace(']', '')
    return 'k' + name[:1].upper() + name[1:]


def atom_structures():
    text = read('AtomBios.CommandParams.md') + '\n' + read('AtomBios.DataTables.md')
    out = []
    for struct in ATOM_PARAM_STRUCTS:
        m = re.search(r'^#### ' + struct + r'\n\n(struct|union), (\d+) bytes;.*?\n\n(.*?)(?=^#### |\Z)', text, re.S | re.M)
        assert m, 'no structure ' + struct
        size = int(m.group(2))
        lines = ['struct %s {' % pascal(struct), '  static constexpr uint32_t kSize = %d;' % size]
        seen = {}
        for row in re.findall(r'^\| (0x[0-9A-Fa-f]+) \| ([^|]+) \| ([^|]+) \| ([^|]+) \|$', m.group(3), re.M):
            offset, extent, field, ftype = int(row[0], 16), row[1].strip(), row[2].strip(), row[3].strip()
            if field == '(anonymous)':
                continue
            ident = field_identifier(field)
            bits = re.fullmatch(r'bits? (\d+)(?::(\d+))?', extent)
            if bits:
                high = int(bits.group(1))
                low = int(bits.group(2)) if bits.group(2) else high
                value = (offset, low, high - low + 1)
            else:
                width = int(extent)
                assert offset + width <= size, (struct, field)
                value = (offset, None, width)
            if ident in seen:
                assert seen[ident] == value, (struct, field)
                continue
            seen[ident] = value
            lines.append('  static constexpr uint32_t %s = 0x%02X;' % (ident, offset))
            if bits:
                lines.append('  static constexpr uint32_t %sShift = %d, %sMask = 0x%X;' % (ident, value[1], ident, ((1 << value[2]) - 1) << value[1]))
        lines.append('};')
        out.append('\n'.join(lines))
    return out


def atom_command_indexes(known):
    text = read('AtomBios.CommandParams.md')
    m = re.search(r'^#### ATOM_MASTER_LIST_OF_COMMAND_TABLES\n(.*?)(?=^#### )', text, re.S | re.M)
    index = {}
    for offset, name in re.findall(r'^\| (0x[0-9A-Fa-f]+) \| 2 \| (\w+) \| USHORT \|$', m.group(1), re.M):
        assert int(offset, 16) % 2 == 0
        index[name] = int(offset, 16) // 2
    assert index['ASIC_Init'] == 0 and index['ProcessAuxChannelTransaction'] == 78 and index['ProcessI2cChannelTransaction'] == 54
    # the alias #defines of atombios.h (a name defined as another table's name), followed until a table is reached
    aliases = dict(known)
    changed = True
    while changed:
        changed = False
        for name, target in list(aliases.items()):
            if name not in index and target in index:
                index[name] = index[target]
                changed = True
    return index


def atom_constants():
    text = read('AtomBios.Constants.md')
    rows = []
    for start, end in ATOM_CONSTANT_SECTIONS:
        a = text.index(start)
        b = text.index(end, a) if end else len(text)
        rows += re.findall(r'^\| (\w+) \| ([^|]*(?:\\\|[^|]*)*) \| ([^|]*) \|$', text[a:b], re.M)
    values, names_as_definition, skipped = {}, {}, []
    order = []
    for name, definition, value in rows:
        definition = definition.replace('\\|', '|').strip()
        value = value.strip()
        result = None
        if value:
            result = evaluate(value, values)
        if result is None:
            expr = re.sub(r'(0x[0-9A-Fa-f]+|\d+)L\b', r'\1', definition)
            result = evaluate(expr, values)
        if result is None:
            if re.fullmatch(r'\w+', definition):
                names_as_definition[name] = definition
            skipped.append(name)
            continue
        if name in values:
            if values[name] != result:
                skipped.append(name)
            continue
        values[name] = result
        order.append(name)
    return values, order, names_as_definition, skipped


def atom_params_header():
    values, order, _, skipped = atom_constants()
    # table aliases are #defines of one name as another anywhere in the header
    aliases = dict(re.findall(r'^\| (\w+) \| (\w+) \|  \|$', read('AtomBios.Constants.md'), re.M))
    index = atom_command_indexes(aliases)
    out = [LICENSE, '',
           '// Generated by generate_tables.py from docs/Hardware/AMD/AtomBios.CommandParams.md, AtomBios.DataTables.md and AtomBios.Constants.md:',
           '// do not edit. Command table indexes, the byte offsets of the parameter structures the Radeon display code passes to them (all',
           '// structures are byte-packed and little-endian; a bit-field gives its byte offset and its shift and mask in that byte or word), and',
           '// the atombios.h and ObjectID.h constants.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::amd_radeon::atom {', '', '// clang-format off', '// ---- command table indexes (GetIndexIntoMasterTable(COMMAND, name))',
           'namespace cmd {']
    seen = {}
    for name in sorted(index, key=lambda n: (index[n], n)):
        ident = 'k' + name.replace('_', '')
        if ident in seen:
            assert seen[ident] == index[name], name
            continue
        seen[ident] = index[name]
        out.append('inline constexpr uint32_t %s = %d;' % (ident, index[name]))
    out += ['}  // namespace cmd', '', '// ---- parameter structures', 'namespace ps {']
    out += atom_structures()
    out += ['}  // namespace ps', '', '// ---- constants', 'namespace def {']
    idents = {}
    written = 0
    for name in order:
        ident = 'k' + pascal(name)
        v = values[name]
        if v < 0 or v > 0xFFFFFFFF:
            skipped.append(name)
            continue
        if ident in idents:
            if idents[ident] != v:
                skipped.append(name)
            continue
        idents[ident] = v
        out.append('inline constexpr uint32_t %s = 0x%X;' % (ident, v))
        written += 1
    out += ['}  // namespace def', '// clang-format on', '', '}  // namespace hardware::amd_radeon::atom', '']
    return '\n'.join(out), len(seen), len(ATOM_PARAM_STRUCTS), written, skipped


def write(name, content):
    with open(os.path.join(here, name), 'w') as f:
        f.write(content)


def main():
    check_main_document_order()
    table, count = pci_ids()
    write('AmdRadeonPciIds.inc', table)
    registers, total, skipped, names = register_header('RadeonKmsCore.Registers.md', 'AVIVO, DCE4 to DCE8 display, DisplayPort AUX, UVD/UPLL and VCE registers.',
                                                       'hardware::amd_radeon::reg')
    write('AmdRadeonRegisters.hpp', registers)
    legacy, ltotal, lskipped, lnames = register_header('RadeonKmsCore.LegacyRegisters.md', 'The legacy (R100 to RS480) register header.',
                                                       'hardware::amd_radeon::legacy')
    write('AmdRadeonLegacyRegisters.hpp', legacy)
    uapi, utotal, uskipped, layouts = uapi_header()
    write('AmdRadeonUapi.hpp', uapi)
    combios, pointer_count, connector_count = combios_tables()
    write('AmdRadeonCombiosTables.inc', combios)
    agp, agp_count = agp_quirks()
    write('AmdRadeonAgpQuirks.inc', agp)
    atom, atom_tables, atom_structs, atom_written, atom_skipped = atom_params_header()
    write('AmdRadeonAtomParams.hpp', atom)
    print('atom: %d table names, %d parameter structures, %d constants (%d not representable)' % (atom_tables, atom_structs, atom_written,
                                                                                                    len(atom_skipped)))
    print('pci ids: %d; registers: %d entries, %d not representable or repeated; legacy: %d, %d; uapi: %d constants, %d skipped, %d layouts'
          % (count, total, skipped, ltotal, lskipped, utotal, len(uskipped), layouts))
    print('combios: %d table pointers, %d built-in connectors' % (pointer_count, connector_count))
    print('agp: %d mode quirks' % agp_count)
    for n in names + lnames + uskipped:
        print('  not written:', n)


main()
