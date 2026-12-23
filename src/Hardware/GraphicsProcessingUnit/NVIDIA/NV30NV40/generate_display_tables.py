#!/usr/bin/env python3
# Writes Nv30DisplayTables.generated.hpp from the tables of docs/Hardware/Nvidia/NV30NV40.TvEncoder.md (the integrated TV encoder's
# standard-definition register images, the component standards with their CTV words, the CRTC modes offered on SD outputs and the
# flicker-filter model parameters) and NV30NV40.I2cDevices.md (the CH7006 register defaults, modes and subcarrier increments, and the
# SiI 164 register resets), so that the driver's tables cannot drift from the documents. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/generate_display_tables.py
# Change the documents and generate again; never edit the generated header.
#
# The filter parameters are real numbers in the document; the kernel has no floating point, so each is converted here to the integer
# the document's model uses: value x 2^48 for the k1 terms, 2^32 for kr, 2^24 for kf and 2^8 for krf, truncated toward zero (exact
# decimal arithmetic, no binary rounding).
import decimal
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')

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
    raise SystemExit('generate_display_tables.py: ' + message)


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as f:
        return f.read()


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def section(text, start, end=None):
    a = text.index(start)
    b = text.index(end, a) if end else len(text)
    return text[a:b]


def table_rows(text, first_cell_re):
    rows = []
    for line in text.splitlines():
        if line.startswith('|') and re.match(first_cell_re, cells(line)[0]):
            rows.append(cells(line))
    return rows


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def ident(text):
    return re.sub(r'[^A-Za-z0-9]', '', text.title())


# ---- TvEncoder.md ----

def sd_standards(tv):
    part = section(tv, '## Standard-definition standards', '## High-definition standards')
    info = table_rows(part, r'^(PAL|NTSC|hd)')
    names = [r[0] for r in info]
    frames = []
    for r in info:
        m = re.match(r'^(\d+)x(\d+)$', r[1])
        if not m:
            fail('SD frame %r' % r[1])
        frames.append((int(m.group(1)), int(m.group(2)), int(r[2])))
    header = [l for l in part.splitlines() if l.startswith('| Index |')]
    if not header or cells(header[0])[1:] != names:
        fail('SD register table columns do not match the standards')
    images = [[None] * 64 for _ in names]
    differ = [False] * 64
    for r in table_rows(part, r'^0x[0-9a-f]{2}( \*)?$'):
        star = r[0].endswith('*')
        index = int(r[0].split()[0], 16)
        values = [int(v, 16) for v in r[1:]]
        if len(values) != len(names):
            fail('SD register 0x%02x has %d values' % (index, len(values)))
        for s, v in enumerate(values):
            if v > 0xff:
                fail('SD register 0x%02x value 0x%x' % (index, v))
            images[s][index] = v
        if star != (len(set(values)) > 1):
            fail('SD register 0x%02x: the "*" mark does not match the values' % index)
        differ[index] = star
    for s, image in enumerate(images):
        if None in image:
            fail('SD standard %s misses register 0x%02x' % (names[s], image.index(None)))
    return names, frames, images, differ


def hd_standards(tv):
    part = section(tv, '## High-definition standards', '## CRTC modes offered')
    info = []
    for r in table_rows(part, r'^hd\d+[pi]$'):
        h = [int(x) for x in r[2].split(', ')]
        v = [int(x) for x in r[3].split(', ')]
        if len(h) != 4 or len(v) != 4 or r[4] not in ('yes', 'no'):
            fail('HD standard %s' % r[0])
        info.append((r[0], int(r[1]), h, v, r[4] == 'yes'))
    names = [i[0] for i in info]
    header = [l for l in part.splitlines() if l.startswith('| Word (offset) |')]
    if not header or cells(header[0])[1:] != names:
        fail('CTV word table columns do not match the HD standards')
    words = [[None] * 38 for _ in names]
    for r in table_rows(part, r'^\d+ \(0x[0-9a-f]+\)$'):
        m = re.match(r'^(\d+) \(0x([0-9a-f]+)\)$', r[0])
        i, off = int(m.group(1)), int(m.group(2), 16)
        if off != 0xc00 + 4 * i or i >= 38:
            fail('CTV word %d at offset 0x%x' % (i, off))
        for s, v in enumerate(r[1:]):
            words[s][i] = int(v, 16)
    for s, w in enumerate(words):
        if None in w:
            fail('HD standard %s misses CTV word %d' % (names[s], w.index(None)))
    return info, words


def sd_modes(tv):
    part = section(tv, '## CRTC modes offered on standard-definition outputs', '## Flicker-filter')
    modes = []
    for r in table_rows(part, r'^\d+x\d+$'):
        h = [int(x) for x in r[1].split(', ')]
        v = [int(x) for x in r[2].split(', ')]
        flags = r[3]
        hpos = 'hsync +' in flags
        vpos = 'vsync +' in flags
        if ('hsync -' in flags) == hpos or ('vsync -' in flags) == vpos:
            fail('SD mode %s sync flags %r' % (r[0], flags))
        dbl = 'double scan' in flags
        half = 'clock/2' in flags
        if dbl != half:
            fail('SD mode %s: double scan and clock/2 go together in the document' % r[0])
        modes.append((r[0], h, v, hpos, vpos, dbl))
    if len(modes) != 8:
        fail('expected 8 SD modes, found %d' % len(modes))
    return modes


SCALES = {'k1': 48, 'kr': 32, 'kf': 24, 'krf': 8}


def to_fixed(text, shift):
    d = decimal.Decimal(text) * (decimal.Decimal(2) ** shift)
    return int(d.to_integral_value(rounding=decimal.ROUND_DOWN))


def filter_params(tv):
    part = section(tv, '## Flicker-filter and rescaler coefficient model')
    header = [l for l in part.splitlines() if l.startswith('| Bank | Group |')]
    expect = ['Bank', 'Group', 'k1', 'ki', 'ki2', 'ki3', 'kr', 'kir', 'ki2r', 'ki3r', 'kf', 'kif', 'ki2f', 'ki3f', 'krf', 'kirf', 'ki2rf', 'ki3rf']
    if not header or cells(header[0]) != expect:
        fail('filter parameter header')
    rows = {}
    for r in table_rows(part, r'^[HV]$'):
        bank, group = r[0], int(r[1])
        values = r[2:]
        if len(values) != 16:
            fail('filter %s %d has %d values' % (bank, group, len(values)))
        fixed = []
        for k, v in enumerate(values):
            term = ['k1', 'kr', 'kf', 'krf'][k // 4]
            fixed.append(to_fixed(v, SCALES[term]))
        rows[(bank, group)] = fixed
    if sorted(rows) != [(b, g) for b in 'HV' for g in range(4)]:
        fail('filter parameter rows %r' % sorted(rows))
    return rows


# ---- I2cDevices.md ----

def ch7006_registers(i2c):
    part = section(i2c, '## 2. CH7006 registers', '## 3. CH7006 modes')
    regs = []
    for r in table_rows(part, r'^0x[0-9a-f]{2}$'):
        if r[3]:
            m = re.match(r'^0x([0-9a-f]{2})$', r[3])
            if not m:
                fail('CH7006 register %s default %r' % (r[0], r[3]))
            regs.append((int(r[0], 16), r[2], int(m.group(1), 16)))
    return regs


IR = {'512x384': 0, '720x400': 1, '640x400': 2, '640x480': 3, '800x600': 4}
SR = {'5/4': 0, '1/1': 1, '7/8': 2, '5/6': 3, '3/4': 4, '7/10': 5}


def ch7006_modes(i2c):
    part = section(i2c, '## 3. CH7006 modes', '### Subcarrier increment')
    modes = []
    for r in table_rows(part, r'^\d{5}$'):
        if len(r) != 11:
            fail('CH7006 mode row %r' % r)
        clock = int(r[0])
        w, h = (int(x) for x in r[1].split('x'))
        ht, vt = (int(x) for x in r[2].split('x'))
        if r[3] not in '+-' or r[4] not in IR or r[5] not in SR or r[6] not in ('PAL', 'NTSC'):
            fail('CH7006 mode %s %s' % (r[0], r[1]))
        mask = int(r[7], 16)
        m = re.match(r'^(\d+), (\d+) \((\d+)\)$', r[8])
        if not m:
            fail('CH7006 Linux N, M %r' % r[8])
        n, mm, khz = int(m.group(1)), int(m.group(2)), int(m.group(3))
        if 14318 * (n + 2) // (mm + 2) != khz:
            fail('CH7006 mode %s: N %d M %d do not give %d kHz' % (r[1], n, mm, khz))
        cap = int(r[9])
        if cap != (1 if n < 108 else 0):
            fail('CH7006 mode %s: PLLCAP %d against the N < 108 rule' % (r[1], cap))
        d = re.match(r'^(\d+): (\d+), (\d+), (\d)$', r[10])
        if not d:
            fail('CH7006 datasheet column %r' % r[10])
        modes.append({'clock': clock, 'w': w, 'h': h, 'ht': ht, 'vt': vt, 'positive': r[3] == '+', 'ir': IR[r[4]], 'sr': SR[r[5]],
                      'pal': r[6] == 'PAL', 'mask': mask, 'n': n, 'm': mm, 'khz': khz, 'cap': cap,
                      'ds_mode': int(d.group(1)), 'ds_n': int(d.group(2)), 'ds_m': int(d.group(3)), 'ds_cap': int(d.group(4))})
    if len(modes) != 25:
        fail('expected 25 CH7006 modes, found %d' % len(modes))
    return modes


def num(text):
    return int(text.replace(',', ''))


def ch7006_fsci(i2c, modes):
    part = section(i2c, '### Subcarrier increment', '## 4. Silicon Image SiI 164')
    rows = []
    for line in part.splitlines():
        if not re.match(r'^\| \d+x\d+ \d+x\d+ \|', line):
            continue
        r = cells(line)
        m = re.match(r'^(\d+)x(\d+) (\d+)x(\d+)$', r[0])
        key = tuple(int(x) for x in m.groups())
        ntsc = num(r[2]) if r[2] else 0
        palm = num(r[3]) if r[3] else 0
        pal_text = r[5].replace(' (PAL-60)', '')
        pal = num(pal_text) if pal_text else 0
        palnc = num(r[6]) if r[6] else 0
        rows.append((key, r[1] == 'PAL', ntsc, palm, pal, palnc))
    if len(rows) != len(modes):
        fail('FSCI rows %d, modes %d' % (len(rows), len(modes)))
    for k, (key, pal, ntsc, palm, palv, palnc) in enumerate(rows):
        mode = modes[k]
        if key != (mode['w'], mode['h'], mode['ht'], mode['vt']) or pal != mode['pal']:
            fail('FSCI row %d (%r) does not follow the mode table' % (k, key))
        if pal and (ntsc or palm or not palv or not palnc):
            fail('FSCI row %r: a PAL-family mode has the PAL and PAL-Nc values only' % (key,))
        if not pal and (not ntsc or not palm or not palv or palnc):
            fail('FSCI row %r: an NTSC-family mode has NTSC, PAL-M and PAL-60 values' % (key,))
        for v in (ntsc, palm, palv, palnc):
            if v >= 1 << 32:
                fail('FSCI %d does not fit 32 bits' % v)
        mode['fsci_ntsc'], mode['fsci_palm'], mode['fsci_pal'], mode['fsci_palnc'] = ntsc, palm, palv, palnc
    return modes


def sil164_registers(i2c):
    part = section(i2c, '## 4. Silicon Image SiI 164 TMDS transmitter', '## 5. Thermal')
    regs = []
    for r in table_rows(part, r'^0x[0-9a-f]{2}(, 0x[0-9a-f]{2})?$'):
        offsets = [int(x, 16) for x in r[0].split(', ')]
        resets = re.findall(r'0x[0-9a-f]{2}', r[3])
        if len(resets) == len(offsets):
            # A register pair has a name like VENDOR_LO/HI: the low register is VENDOR_LO, the high one VENDOR_HI.
            name = r[2] if r[2] else r[1]
            parts = name.split('/')
            names = [parts[0]] if len(parts) == 1 else [parts[0], parts[0].rsplit('_', 1)[0] + '_' + parts[1]]
            if len(names) != len(offsets):
                fail('SiI 164 register %s: %d names for %d registers' % (r[0], len(names), len(offsets)))
            for o, n, v in zip(offsets, names, resets):
                regs.append((o, n, int(v, 16)))
    return regs


def main():
    tv = read('NV30NV40.TvEncoder.md')
    i2c = read('NV30NV40.I2cDevices.md')
    names, frames, images, differ = sd_standards(tv)
    hd, ctv = hd_standards(tv)
    modes = sd_modes(tv)
    params = filter_params(tv)
    ch_regs = ch7006_registers(i2c)
    ch_modes = ch7006_fsci(i2c, ch7006_modes(i2c))
    sil = sil164_registers(i2c)

    o = [LICENSE, '',
         '// The tables of docs/Hardware/Nvidia/NV30NV40.TvEncoder.md and NV30NV40.I2cDevices.md (CH7006, SiI 164). Generated by',
         '// generate_display_tables.py beside this file; do not edit: change the documents and generate again.',
         '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_nv30 {', '',
         '// ---- Integrated TV encoder: standard-definition standards (encoder registers 0x00 - 0x3f) ----',
         'enum class Nv30TvSdStandard : uint8_t { %s };' % ', '.join(ident(n) for n in names),
         'inline constexpr uint32_t kNv30TvSdStandards = %d;' % len(names),
         'struct Nv30TvSdStandardRow {', '  const char* name;', '  uint16_t width, height;      // the native frame',
         '  uint32_t field_rate_mhz;', '  uint8_t image[64];           // registers 0x00 - 0x3f in index order', '};',
         'inline constexpr Nv30TvSdStandardRow kNv30TvSd[kNv30TvSdStandards] = {']
    for s, n in enumerate(names):
        w, h, rate = frames[s]
        o.append('    {%s, %d, %d, %d, {%s}},' % (c_string(n), w, h, rate, ', '.join('0x%02x' % b for b in images[s])))
    o.append('};')
    o.append('// Registers whose value differs between the standards (the rows marked "*").')
    mask = 0
    for i, d in enumerate(differ):
        if d:
            mask |= 1 << i
    o.append('inline constexpr uint64_t kNv30TvSdDifferMask = 0x%016xull;' % mask)
    o.append('')
    o.append('// ---- Component (HD) standards: output timings and the 38 CTV words (0x680c00 + 4 i) ----')
    o.append('enum class Nv30TvHdStandard : uint8_t { %s };' % ', '.join(ident(h[0]) for h in hd))
    o.append('inline constexpr uint32_t kNv30TvHdStandards = %d, kNv30CtvWords = 38;' % len(hd))
    o.append('struct Nv30TvHdStandardRow {')
    o.append('  const char* name;')
    o.append('  uint32_t clock_khz;')
    o.append('  uint16_t h[4], v[4];          // display, sync start, sync end, total')
    o.append('  bool interlaced;')
    o.append('  uint32_t ctv[kNv30CtvWords];')
    o.append('};')
    o.append('inline constexpr Nv30TvHdStandardRow kNv30TvHd[kNv30TvHdStandards] = {')
    for s, (n, clock, h, v, il) in enumerate(hd):
        o.append('    {%s, %d, {%s}, {%s}, %s,' % (c_string(n), clock, ', '.join(map(str, h)), ', '.join(map(str, v)), 'true' if il else 'false'))
        o.append('     {%s}},' % ', '.join('0x%08x' % w for w in ctv[s]))
    o.append('};')
    o.append('')
    o.append('// ---- CRTC modes offered on standard-definition outputs ----')
    o.append('struct Nv30TvSdModeRow {')
    o.append('  const char* name;')
    o.append('  uint16_t h[4], v[4];          // display, sync start, sync end, total')
    o.append('  bool hsync_positive, vsync_positive;')
    o.append('  bool double_scan;             // double scan, listed at half the clock')
    o.append('};')
    o.append('inline constexpr uint32_t kNv30TvSdModes = %d;' % len(modes))
    o.append('inline constexpr Nv30TvSdModeRow kNv30TvSdModeList[kNv30TvSdModes] = {')
    for n, h, v, hp, vp, dbl in modes:
        o.append('    {%s, {%s}, {%s}, %s, %s, %s},' % (c_string(n), ', '.join(map(str, h)), ', '.join(map(str, v)), str(hp).lower(),
                                                    str(vp).lower(), str(dbl).lower()))
    o.append('};')
    o.append('')
    o.append('// ---- Flicker-filter model parameters, as the model\'s integers (k1 x 2^48, kr x 2^32, kf x 2^24, krf x 2^8) ----')
    o.append('// Order of each row: k1, ki, ki2, ki3, kr, kir, ki2r, ki3r, kf, kif, ki2f, ki3f, krf, kirf, ki2rf, ki3rf.')
    o.append('inline constexpr int64_t kNv30TvFilterParams[2][4][16] = {')
    for b in 'HV':
        o.append('    {  // %s bank' % ('horizontal (PTV 0xd310)' if b == 'H' else 'vertical (PTV 0xd510)'))
        for g in range(4):
            o.append('        {%s},' % ', '.join('%dll' % v for v in params[(b, g)]))
        o.append('    },')
    o.append('};')
    o.append('')
    o.append('// ---- Chrontel CH7006: register reset values (I2cDevices section 2) ----')
    o.append('struct Nv30Ch7006RegisterRow {')
    o.append('  uint8_t reg;')
    o.append('  const char* name;')
    o.append('  uint8_t reset;')
    o.append('};')
    o.append('inline constexpr Nv30Ch7006RegisterRow kNv30Ch7006Registers[] = {')
    for reg_, name, default in ch_regs:
        o.append('    {0x%02x, %s, 0x%02x},' % (reg_, c_string(name), default))
    o.append('};')
    o.append('')
    o.append('// ---- CH7006 modes (I2cDevices section 3) with the subcarrier increments of each norm ----')
    o.append('struct Nv30Ch7006ModeRow {')
    o.append('  uint32_t clock_khz;')
    o.append('  uint16_t width, height, htotal, vtotal;')
    o.append('  bool positive_sync;')
    o.append('  uint8_t input_resolution;     // DISPMODE bits 7:5')
    o.append('  uint8_t scaling;              // DISPMODE bits 2:0')
    o.append('  bool pal_family;              // PAL, PAL-N, PAL-Nc; else NTSC-M, NTSC-J, PAL-M, PAL-60')
    o.append('  uint8_t scale_mask;           // "scale" property values under which Linux lists the mode')
    o.append('  uint16_t n, m;                // the Linux PLL search\'s pair, and its frequency')
    o.append('  uint32_t pll_khz;')
    o.append('  uint8_t pllcap;')
    o.append('  uint8_t datasheet_mode;')
    o.append('  uint16_t datasheet_n, datasheet_m;')
    o.append('  uint8_t datasheet_pllcap;')
    o.append('  uint32_t fsci_ntsc, fsci_pal_m;   // NTSC-family modes (0 otherwise)')
    o.append('  uint32_t fsci_pal;            // PAL, PAL-N; PAL-60 on NTSC-family modes')
    o.append('  uint32_t fsci_pal_nc;         // PAL-family modes (0 otherwise)')
    o.append('};')
    o.append('inline constexpr uint32_t kNv30Ch7006Modes = %d;' % len(ch_modes))
    o.append('inline constexpr Nv30Ch7006ModeRow kNv30Ch7006ModeList[kNv30Ch7006Modes] = {')
    for m in ch_modes:
        o.append('    {%d, %d, %d, %d, %d, %s, %d, %d, %s, 0x%x, %d, %d, %d, %d, %d, %d, %d, %d, %du, %du, %du, %du},' % (
            m['clock'], m['w'], m['h'], m['ht'], m['vt'], str(m['positive']).lower(), m['ir'], m['sr'], str(m['pal']).lower(), m['mask'],
            m['n'], m['m'], m['khz'], m['cap'], m['ds_mode'], m['ds_n'], m['ds_m'], m['ds_cap'], m['fsci_ntsc'], m['fsci_palm'],
            m['fsci_pal'], m['fsci_palnc']))
    o.append('};')
    o.append('')
    o.append('// ---- Silicon Image SiI 164: register reset values (I2cDevices section 4; registers whose reset is fully defined) ----')
    o.append('struct Nv30Sil164RegisterRow {')
    o.append('  uint8_t reg;')
    o.append('  const char* name;')
    o.append('  uint8_t reset;')
    o.append('};')
    o.append('inline constexpr Nv30Sil164RegisterRow kNv30Sil164Registers[] = {')
    for reg_, name, default in sil:
        o.append('    {0x%02x, %s, 0x%02x},' % (reg_, c_string(name), default))
    o.append('};')
    o.append('')
    o.append('}  // namespace hardware::nv_nv30')
    path = os.path.join(HERE, 'Nv30DisplayTables.generated.hpp')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(o) + '\n')
    print('wrote %s: %d SD, %d HD standards, %d SD modes, %d CH7006 registers, %d CH7006 modes, %d SiI 164 registers'
          % (path, len(names), len(hd), len(modes), len(ch_regs), len(ch_modes), len(sil)))


if __name__ == '__main__':
    sys.exit(main())
