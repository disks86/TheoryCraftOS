#!/usr/bin/env python3
# Writes NvTegraTables.hpp from docs/Hardware/Nvidia/Tegra.Tables.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_tables.py
# The header is generated so that the tables and the document cannot drift: change the document and generate again; do not edit the header.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.Tables.md'), encoding='utf-8').read()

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


def section(title):
    """The text of the '## title' section, up to the next '## '."""
    start = md.index('\n## ' + title)
    end = md.find('\n## ', start + 1)
    return md[start:end if end >= 0 else len(md)]


def subsections(text):
    """(name, body) for every '### name' inside a section."""
    parts = re.split(r'\n### ', text)
    for part in parts[1:]:
        name, _, body = part.partition('\n')
        yield name.strip(), body


# --- host1x stream-ID override tables
sid = section('host1x stream-ID (SID) override tables')
tables = {}
for name, body in subsections(sid):
    rows = []
    for line in body.splitlines():
        m = re.match(r'\| ([^|]+?) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \|$', line)
        if m:
            rows.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)))
    tables[name] = rows
assert sorted(tables) == ['tegra186', 'tegra194', 'tegra234', 'tegra264'], sorted(tables)
assert [len(tables[k]) for k in ('tegra186', 'tegra194', 'tegra234', 'tegra264')] == [23, 20, 29, 17], [len(v) for v in tables.values()]

out = [LICENSE, '',
       '// Per-chip constant tables of the Tegra unit, generated from docs/Hardware/Nvidia/Tegra.Tables.md by generate_tables.py beside this file.',
       '// Do not edit: change the document and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::nv_tegra::tables {',
       '',
       '// One row of a host1x stream-ID override table (Tegra.md 4.1): write `offset` to hypervisor register `base`, `limit` to `base + 4`.',
       'struct StreamIdOverride {',
       '  uint32_t base;',
       '  uint32_t offset;',
       '  uint32_t limit;',
       '  const char* engine;',
       '};',
       '']
for name in ('tegra186', 'tegra194', 'tegra234', 'tegra264'):
    ident = 'k' + name.capitalize() + 'StreamIds'
    out.append('inline constexpr StreamIdOverride %s[] = {' % ident)
    for engine, base, offset, limit in tables[name]:
        out.append('    {0x%04x, 0x%05x, 0x%05x, "%s"},' % (base, offset, limit, engine))
    out.append('};')
    out.append('static_assert(sizeof(%s) / sizeof(%s[0]) == %d);' % (ident, ident, len(tables[name])))
    out.append('')

# --- display: per-chip features, window groups, plane formats and modifiers, scaler coefficients, the default output LUT
# DRM fourcc codes (include/uapi/drm/drm_fourcc.h: the four characters, little endian).
FOURCC = {
    'ARGB4444': 'AR12', 'ABGR4444': 'AB12', 'ARGB1555': 'AR15', 'ABGR1555': 'AB15', 'RGBA5551': 'RA15', 'BGRA5551': 'BA15', 'XRGB1555': 'XR15',
    'XBGR1555': 'XB15', 'RGBX5551': 'RX15', 'BGRX5551': 'BX15', 'RGB565': 'RG16', 'BGR565': 'BG16', 'ARGB8888': 'AR24', 'ABGR8888': 'AB24',
    'RGBA8888': 'RA24', 'BGRA8888': 'BA24', 'XRGB8888': 'XR24', 'XBGR8888': 'XB24', 'RGBX8888': 'RX24', 'BGRX8888': 'BX24', 'UYVY': 'UYVY',
    'YUYV': 'YUYV', 'YVYU': 'YVYU', 'VYUY': 'VYUY', 'YUV420': 'YU12', 'YUV422': 'YU16', 'YUV444': 'YU24', 'NV12': 'NV12', 'NV21': 'NV21',
    'NV16': 'NV16', 'NV61': 'NV61', 'NV24': 'NV24', 'NV42': 'NV42',
}


def fourcc(name):
    c = FOURCC[name]
    return ord(c[0]) | ord(c[1]) << 8 | ord(c[2]) << 16 | ord(c[3]) << 24


def ident(name):
    return 'k' + ''.join(part.capitalize() for part in name.split('_'))


display = section('Display controller per-chip features')
chips = ['tegra20', 'tegra30', 'tegra114', 'tegra124', 'tegra210', 'tegra186', 'tegra194']
features = {}
for line in display.splitlines():
    cells = [c.strip() for c in line.strip().strip('|').split('|')]
    if len(cells) == 8 and cells[0] not in ('field', '---'):
        features[cells[0]] = dict(zip(chips, cells[1:]))
BOOL_FIELDS = ['supports_background_color', 'supports_interlacing', 'supports_cursor', 'supports_block_linear', 'supports_sector_layout',
               'has_legacy_blending', 'has_powergate', 'coupled_pm', 'has_nvdisplay', 'has_win_a_without_filters', 'has_win_b_vfilter_mem_client',
               'has_win_c_without_vert_filter', 'plane_tiled_memory_bandwidth_x2', 'has_pll_d2_out0']
LIST_FIELDS = ['primary_formats', 'overlay_formats', 'modifiers']
assert sorted(features) == sorted(BOOL_FIELDS + LIST_FIELDS + ['pitch_align']), sorted(features)

groups = {}
for name, body in subsections(display):
    m = re.fullmatch(r'(tegra\d+) window groups', name)
    assert m, name
    rows = []
    for line in body.splitlines():
        r = re.match(r'\| (\d) \| (\d) \| (\d) \|$', line)
        if r:
            rows.append(tuple(int(g) for g in r.groups()))
    assert len(rows) == 6, (name, rows)
    groups[m.group(1)] = rows
assert sorted(groups) == ['tegra186', 'tegra194'] and groups['tegra186'] == groups['tegra194']

lists = {}
text = section('Plane format lists')
for m in re.finditer(r'^- `([a-z0-9_]+)`(?: \([^)]*\))?: (.*?)(?=^- |\Z)', text, re.S | re.M):
    lists[m.group(1)] = [item.strip() for item in m.group(2).replace('\n', ' ').split(',') if item.strip()]
for field in LIST_FIELDS:
    for chip in chips:
        assert features[field][chip] == '-' or features[field][chip] in lists, (field, chip)


def modifier(name):
    nvidia = 0x03 << 56
    if name == 'LINEAR':
        return 0
    if name == 'NVIDIA_TEGRA_TILED':
        return nvidia | 1
    m = re.fullmatch(r'BLOCK\(([0-5])\)(\+SECTOR_LAYOUT)?', name)
    assert m, name
    return nvidia | 0x10 | int(m.group(1)) | (1 << 22 if m.group(2) else 0)


coefficients = []
for line in section('Window scaler coefficients (Tegra186/194)').splitlines():
    m = re.match(r'\| (\d) \| (\d+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \|$', line)
    if m:
        ratio, row = int(m.group(1)), int(m.group(2))
        assert len(coefficients) == ratio * 64 + row * 4, (ratio, row)
        coefficients += [int(m.group(i), 16) for i in range(3, 7)]
assert len(coefficients) == 192

lut = []
for line in section('Default sRGB output LUT (Tegra186/194 CMU)').splitlines():
    m = re.match(r'\| (\d+) \| (.*) \|$', line)
    if m and m.group(1).isdigit():
        assert int(m.group(1)) == len(lut), m.group(1)
        lut += [int(v.strip(), 16) for v in m.group(2).split('|')]
assert len(lut) == 1025

out += ['// The fourcc codes of the formats the display lists name (drm_fourcc.h).',
        'namespace fourcc {']
for name in FOURCC:
    out.append('inline constexpr uint32_t k%s = 0x%08x;' % (name.capitalize(), fourcc(name)))
out += ['}  // namespace fourcc', '']
for name, items in lists.items():
    if name.endswith('_modifiers'):
        assert items[-1] == 'INVALID'
        out.append('inline constexpr uint64_t %s[] = {%s};' % (ident(name), ', '.join('0x%016xull' % modifier(i) for i in items[:-1])))
    else:
        out.append('inline constexpr uint32_t %s[] = {%s};' % (ident(name), ', '.join('fourcc::k%s' % i.capitalize() for i in items)))
out += ['',
        '// The display controller of one chip (Tegra.Tables.md "Display controller per-chip features"). A list the table gives as "-" is empty; a flag',
        '// given as "-" is false. Tegra186/194 windows use kTegraSharedPlaneFormats and kTegraSharedPlaneModifiers.',
        'struct DcFeatures {',
        '  const char* chip;']
for field in BOOL_FIELDS:
    out.append('  bool %s;' % field)
out += ['  uint8_t pitch_align;',
        '  const uint32_t* primary_formats;',
        '  uint8_t primary_format_count;',
        '  const uint32_t* overlay_formats;',
        '  uint8_t overlay_format_count;',
        '  const uint64_t* modifiers;',
        '  uint8_t modifier_count;',
        '};',
        '',
        'inline constexpr DcFeatures kDcFeatures[] = {']
for chip in chips:
    values = ['"%s"' % chip]
    for field in BOOL_FIELDS:
        v = features[field][chip]
        assert v in ('true', 'false', '-'), (field, chip, v)
        values.append('true' if v == 'true' else 'false')
    values.append(str(int(features['pitch_align'][chip])))
    for field in LIST_FIELDS:
        v = features[field][chip]
        if v == '-':
            values += ['nullptr', '0']
        else:
            values += [ident(v), str(len(lists[v]) - (1 if field == 'modifiers' else 0))]
    out.append('    {%s},' % ', '.join(values))
out += ['};',
        'static_assert(sizeof(kDcFeatures) / sizeof(kDcFeatures[0]) == %d);' % len(chips),
        '',
        '// Tegra186/194: window group n -> the head that powers it (7.3); window n is in group n.',
        'inline constexpr uint8_t kWindowGroupHead[] = {%s};' % ', '.join(str(r[1]) for r in groups['tegra186']),
        '',
        '// DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF data, index = ratio * 64 + row * 4 + column (7.3 step 8).',
        'inline constexpr uint32_t kScalerCoefficients[] = {']
for i in range(0, 192, 8):
    out.append('    ' + ', '.join('0x%08x' % v for v in coefficients[i:i + 8]) + ',')
out += ['};',
        'static_assert(sizeof(kScalerCoefficients) / sizeof(kScalerCoefficients[0]) == 192);',
        '',
        '// The default sRGB output LUT of the nvdisplay CMU (12.4): 1025 16-bit values; in memory each entry is (v << 32) | (v << 16) | v.',
        'inline constexpr uint16_t kDefaultOutputLut[] = {']
for i in range(0, 1025, 16):
    out.append('    ' + ', '.join('0x%04x' % v for v in lut[i:i + 16]) + ',')
out += ['};',
        'static_assert(sizeof(kDefaultOutputLut) / sizeof(kDefaultOutputLut[0]) == 1025);',
        '']
# --- HDMI block TMDS tables (Tegra20-124)
tmds = {}
for name, body in subsections(section('HDMI block TMDS tables (Tegra20, Tegra30, Tegra114, Tegra124)')):
    rows = []
    for line in body.splitlines():
        m = re.match(r'\| (\d+ Hz|no limit) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \|$', line)
        if m:
            limit = 0xffffffffffffffff if m.group(1) == 'no limit' else int(m.group(1).split()[0])
            rows.append((limit,) + tuple(int(m.group(i), 16) for i in range(2, 7)))
    assert rows and rows[-1][0] == 0xffffffffffffffff, name
    tmds[name] = rows
assert sorted(tmds) == ['tegra114', 'tegra124', 'tegra20', 'tegra30'], sorted(tmds)
assert [len(tmds[k]) for k in ('tegra20', 'tegra30', 'tegra114', 'tegra124')] == [2, 3, 4, 4]
out += ['// One row of an HDMI block TMDS table (Tegra.md 12.8, Tegra.Tables.md): the first row whose max_pixel_hz >= the pixel clock applies; the last row has',
        '// no limit (UINT64_MAX). The values are whole register words.',
        'struct HdmiTmds {',
        '  uint64_t max_pixel_hz;',
        '  uint32_t pll0, pll1, pe_current, drive_current, peak_current;',
        '};',
        '']
for name in ('tegra20', 'tegra30', 'tegra114', 'tegra124'):
    ident_ = 'k' + name.capitalize() + 'HdmiTmds'
    out.append('inline constexpr HdmiTmds %s[] = {' % ident_)
    for r in tmds[name]:
        limit = 'UINT64_MAX' if r[0] == 0xffffffffffffffff else '%du' % r[0]
        out.append('    {%s, 0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x},' % ((limit,) + r[1:]))
    out.append('};')
    out.append('static_assert(sizeof(%s) / sizeof(%s[0]) == %d);' % (ident_, ident_, len(tmds[name])))
    out.append('')
# --- SOR HDMI/TMDS production settings (Tegra210, Tegra186, Tegra194)
sor_hdmi = {}
for name, body in subsections(section('SOR HDMI/TMDS production settings (Tegra210, Tegra186, Tegra194)')):
    rows = []
    for line in body.splitlines():
        m = re.match(r'\| (\d+) Hz((?: \| 0x[0-9a-f]{2}){11}) \| ((?:0x[0-9a-f]{2} ?){4}) \| ((?:0x[0-9a-f]{2} ?){4}) \|$', line)
        if m:
            fields = [int(v, 16) for v in m.group(2).replace('|', ' ').split()]
            drive = [int(v, 16) for v in m.group(3).split()]
            pre = [int(v, 16) for v in m.group(4).split()]
            rows.append((int(m.group(1)), fields, drive, pre))
    assert len(rows) == 5, name
    sor_hdmi[name] = rows
assert sorted(sor_hdmi) == ['tegra186', 'tegra194', 'tegra210'], sorted(sor_hdmi)
out += ['// One row of the SOR HDMI production settings (Tegra.md 12.11 HDMI step 24, Tegra.Tables.md): the first row whose max_pixel_hz >= the pixel',
        '// clock applies; no row: the mode is refused. drive_current and preemphasis are the bytes 0..3 of their registers (no lane map).',
        'struct SorHdmiSettings {',
        '  uint64_t max_pixel_hz;',
        '  uint8_t vcocap, filter, ichpmp, loadadj, tmds_termadj, tx_pu, bg_temp_coef, bg_vref_level, avdd10_level, avdd14_level, sparepll;',
        '  uint8_t drive_current[4], preemphasis[4];',
        '};',
        '']
for name in ('tegra210', 'tegra186', 'tegra194'):
    ident_ = 'k' + name.capitalize() + 'SorHdmiSettings'
    out.append('inline constexpr SorHdmiSettings %s[] = {' % ident_)
    for limit, fields, drive, pre in sor_hdmi[name]:
        out.append('    {%du, %s, {%s}, {%s}},' % (limit, ', '.join('0x%02x' % v for v in fields), ', '.join('0x%02x' % v for v in drive),
                                                   ', '.join('0x%02x' % v for v in pre)))
    out.append('};')
    out.append('static_assert(sizeof(%s) / sizeof(%s[0]) == 5);' % (ident_, ident_))
    out.append('')

# --- SOR DisplayPort drive tables, [post_cursor][voltage_swing][pre_emphasis]
drive_section = section('SOR DisplayPort drive tables')
drive = {}
for title, body in subsections(drive_section):
    m = re.match(r'`(\w+)`', title)
    assert m, title
    table = [[[None] * 4 for _ in range(4)] for _ in range(4)]
    count = 0
    for line in body.splitlines():
        r = re.match(r'\| ([0-3]) \| ([0-3]) \| (0x[0-9a-f]{2}) \| (0x[0-9a-f]{2}) \| (0x[0-9a-f]{2}) \| (0x[0-9a-f]{2}) \|$', line)
        if r:
            pc, vs = int(r.group(1)), int(r.group(2))
            assert table[pc][vs][0] is None, (title, pc, vs)
            table[pc][vs] = [int(r.group(i), 16) for i in range(3, 7)]
            count += 1
    assert count == 16, (title, count)
    drive[m.group(1)] = table
assert sorted(drive) == sorted(['tegra124_sor_voltage_swing', 'tegra124_sor_pre_emphasis', 'tegra132_sor_pre_emphasis', 'tegra124_sor_post_cursor',
                                'tegra124_sor_tx_pu', 'tegra186_sor_voltage_swing', 'tegra186_sor_pre_emphasis']), sorted(drive)
out += ['// The SOR DisplayPort drive tables (Tegra.md 12.11 link training, Tegra.Tables.md), indexed [post cursor][voltage swing][pre-emphasis] by the',
        '// DPCD request levels; combinations DisplayPort does not allow (swing + pre-emphasis > 3) are 0.',
        'using SorDriveTable = uint8_t[4][4][4];',
        '']
for name in ('tegra124_sor_voltage_swing', 'tegra124_sor_pre_emphasis', 'tegra132_sor_pre_emphasis', 'tegra124_sor_post_cursor', 'tegra124_sor_tx_pu',
             'tegra186_sor_voltage_swing', 'tegra186_sor_pre_emphasis'):
    ident_ = 'k' + ''.join(part.capitalize() for part in name.split('_'))
    out.append('inline constexpr SorDriveTable %s = {' % ident_)
    for pc in range(4):
        out.append('    {%s},' % ', '.join('{%s}' % ', '.join('0x%02x' % v for v in drive[name][pc][vs]) for vs in range(4)))
    out.append('};')
    out.append('')

out += ['}  // namespace hardware::nv_tegra::tables', '']
open(os.path.join(root, 'NvTegraTables.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
