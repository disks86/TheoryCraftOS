#!/usr/bin/env python3
# Writes IntelDisplaySklCtaVics.hpp: the CTA-861 video formats a monitor names by its video identification code (VIC) in the video
# data block of a CTA extension (the EDID side of the DisplayPort and HDMI standards that docs/Hardware/Intel/DisplaySkylakeAndLater.md
# 12.5.6 and 12.16.6 refer to). The document does not carry the CTA-861 format table and the standard is not available here; the
# values below are the standard's progressive formats (CTA-861-H, VICs 1-127 and 193-219, interlaced formats left out because the
# transcoders are driven progressive), checked against the reference driver's table (status file, open gaps).
#
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_cta_vics.py
#
# Each format line is checked here: totals larger than active plus front porch plus sync, and the refresh rate the timing gives within
# 0.2 % of the nominal rate of the line (59.94 Hz formats against 60), so a mistyped number is an error of this script.
import os, sys

root = os.path.dirname(os.path.abspath(__file__))
OUTPUT = os.path.join(root, 'IntelDisplaySklCtaVics.hpp')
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

# VICs (the 16:9 / 4:3 code first, then the codes of the same timing with another picture aspect) | pixel clock kHz |
# H active, front porch, sync, total | V active, front porch, sync, total | sync polarity (+ positive) H V | nominal Hz
FORMATS = '''
1           | 25175   | 640 16 96 800       | 480 10 2 525    | - - | 60
2 3         | 27000   | 720 16 62 858       | 480 9 6 525     | - - | 60
4 69        | 74250   | 1280 110 40 1650    | 720 5 5 750     | + + | 60
12 13       | 54000   | 2880 76 248 3432    | 240 4 3 262     | - - | 60
14 15       | 54000   | 1440 32 124 1716    | 480 9 6 525     | - - | 60
16 76       | 148500  | 1920 88 44 2200     | 1080 4 5 1125   | + + | 60
17 18       | 27000   | 720 12 64 864       | 576 5 5 625     | - - | 50
19 68       | 74250   | 1280 440 40 1980    | 720 5 5 750     | + + | 50
27 28       | 54000   | 2880 48 252 3456    | 288 2 3 312     | - - | 50
29 30       | 54000   | 1440 24 128 1728    | 576 5 5 625     | - - | 50
31 75       | 148500  | 1920 528 44 2640    | 1080 4 5 1125   | + + | 50
32 72       | 74250   | 1920 638 44 2750    | 1080 4 5 1125   | + + | 24
33 73       | 74250   | 1920 528 44 2640    | 1080 4 5 1125   | + + | 25
34 74       | 74250   | 1920 88 44 2200     | 1080 4 5 1125   | + + | 30
35 36       | 108000  | 2880 64 248 3432    | 480 9 6 525     | - - | 60
37 38       | 108000  | 2880 48 256 3456    | 576 5 5 625     | - - | 50
41 70       | 148500  | 1280 440 40 1980    | 720 5 5 750     | + + | 100
42 43       | 54000   | 720 12 64 864       | 576 5 5 625     | - - | 100
47 71       | 148500  | 1280 110 40 1650    | 720 5 5 750     | + + | 120
48 49       | 54000   | 720 16 62 858       | 480 9 6 525     | - - | 120
52 53       | 108000  | 720 12 64 864       | 576 5 5 625     | - - | 200
56 57       | 108000  | 720 16 62 858       | 480 9 6 525     | - - | 240
60 65       | 59400   | 1280 1760 40 3300   | 720 5 5 750     | + + | 24
61 66       | 74250   | 1280 2420 40 3960   | 720 5 5 750     | + + | 25
62 67       | 74250   | 1280 1760 40 3300   | 720 5 5 750     | + + | 30
63 78       | 297000  | 1920 88 44 2200     | 1080 4 5 1125   | + + | 120
64 77       | 297000  | 1920 528 44 2640    | 1080 4 5 1125   | + + | 100
79          | 59400   | 1680 1360 40 3300   | 720 5 5 750     | + + | 24
80          | 59400   | 1680 1228 40 3168   | 720 5 5 750     | + + | 25
81          | 59400   | 1680 700 40 2640    | 720 5 5 750     | + + | 30
82          | 82500   | 1680 260 40 2200    | 720 5 5 750     | + + | 50
83          | 99000   | 1680 260 40 2200    | 720 5 5 750     | + + | 60
84          | 165000  | 1680 60 40 2000     | 720 5 5 825     | + + | 100
85          | 198000  | 1680 60 40 2000     | 720 5 5 825     | + + | 120
86          | 99000   | 2560 998 44 3750    | 1080 4 5 1100   | + + | 24
87          | 90000   | 2560 448 44 3200    | 1080 4 5 1125   | + + | 25
88          | 118800  | 2560 768 44 3520    | 1080 4 5 1125   | + + | 30
89          | 185625  | 2560 548 44 3300    | 1080 4 5 1125   | + + | 50
90          | 198000  | 2560 248 44 3000    | 1080 4 5 1100   | + + | 60
91          | 371250  | 2560 218 44 2970    | 1080 4 5 1250   | + + | 100
92          | 495000  | 2560 548 44 3300    | 1080 4 5 1250   | + + | 120
93 103      | 297000  | 3840 1276 88 5500   | 2160 8 10 2250  | + + | 24
94 104      | 297000  | 3840 1056 88 5280   | 2160 8 10 2250  | + + | 25
95 105      | 297000  | 3840 176 88 4400    | 2160 8 10 2250  | + + | 30
96 106      | 594000  | 3840 1056 88 5280   | 2160 8 10 2250  | + + | 50
97 107      | 594000  | 3840 176 88 4400    | 2160 8 10 2250  | + + | 60
98          | 297000  | 4096 1020 88 5500   | 2160 8 10 2250  | + + | 24
99          | 297000  | 4096 968 88 5280    | 2160 8 10 2250  | + + | 25
100         | 297000  | 4096 88 88 4400     | 2160 8 10 2250  | + + | 30
101         | 594000  | 4096 968 88 5280    | 2160 8 10 2250  | + + | 50
102         | 594000  | 4096 88 88 4400     | 2160 8 10 2250  | + + | 60
108 109     | 90000   | 1280 960 40 2500    | 720 5 5 750     | + + | 48
110         | 99000   | 1680 810 40 2750    | 720 5 5 750     | + + | 48
111 112     | 148500  | 1920 638 44 2750    | 1080 4 5 1125   | + + | 48
113         | 198000  | 2560 998 44 3750    | 1080 4 5 1100   | + + | 48
114 116     | 594000  | 3840 1276 88 5500   | 2160 8 10 2250  | + + | 48
115         | 594000  | 4096 1020 88 5500   | 2160 8 10 2250  | + + | 48
117 119     | 1188000 | 3840 1056 88 5280   | 2160 8 10 2250  | + + | 100
118 120     | 1188000 | 3840 176 88 4400    | 2160 8 10 2250  | + + | 120
121         | 396000  | 5120 1996 88 7500   | 2160 8 10 2200  | + + | 24
122         | 396000  | 5120 1696 88 7200   | 2160 8 10 2200  | + + | 25
123         | 396000  | 5120 664 88 6000    | 2160 8 10 2200  | + + | 30
124         | 742500  | 5120 746 88 6250    | 2160 8 10 2475  | + + | 48
125         | 742500  | 5120 1096 88 6600   | 2160 8 10 2250  | + + | 50
126         | 742500  | 5120 164 88 5500    | 2160 8 10 2250  | + + | 60
127         | 1485000 | 5120 1096 88 6600   | 2160 8 10 2250  | + + | 100
193         | 1485000 | 5120 164 88 5500    | 2160 8 10 2250  | + + | 120
194 202     | 1188000 | 7680 2552 176 11000 | 4320 16 20 4500 | + + | 24
195 203     | 1188000 | 7680 2352 176 10800 | 4320 16 20 4400 | + + | 25
196 204     | 1188000 | 7680 552 176 9000   | 4320 16 20 4400 | + + | 30
197 205     | 2376000 | 7680 2552 176 11000 | 4320 16 20 4500 | + + | 48
198 206     | 2376000 | 7680 2352 176 10800 | 4320 16 20 4400 | + + | 50
199 207     | 2376000 | 7680 552 176 9000   | 4320 16 20 4400 | + + | 60
200 208     | 4752000 | 7680 2112 176 10560 | 4320 16 20 4500 | + + | 100
201 209     | 4752000 | 7680 352 176 8800   | 4320 16 20 4500 | + + | 120
210         | 1485000 | 10240 1492 176 12500 | 4320 16 20 4950 | + + | 24
211         | 1485000 | 10240 2492 176 13500 | 4320 16 20 4400 | + + | 25
212         | 1485000 | 10240 288 176 11000 | 4320 16 20 4500 | + + | 30
213         | 2970000 | 10240 1492 176 12500 | 4320 16 20 4950 | + + | 48
214         | 2970000 | 10240 2492 176 13500 | 4320 16 20 4400 | + + | 50
215         | 2970000 | 10240 288 176 11000 | 4320 16 20 4500 | + + | 60
216         | 5940000 | 10240 2192 176 13200 | 4320 16 20 4500 | + + | 100
217         | 5940000 | 10240 288 176 11000 | 4320 16 20 4500 | + + | 120
218         | 1188000 | 4096 800 88 5280    | 2160 8 10 2250  | + + | 100
219         | 1188000 | 4096 88 88 4400     | 2160 8 10 2250  | + + | 120
'''


def fail(message):
    sys.exit('generate_cta_vics.py: ' + message)


def parse():
    formats, vic_map = [], {}
    for number, line in enumerate(FORMATS.strip().splitlines(), 1):
        parts = [p.strip() for p in line.split('|')]
        if len(parts) != 6:
            fail('line %d: six fields expected' % number)
        vics = [int(v) for v in parts[0].split()]
        clock = int(parts[1])
        h = [int(v) for v in parts[2].split()]
        v = [int(x) for x in parts[3].split()]
        pol = parts[4].split()
        nominal = int(parts[5])
        if len(h) != 4 or len(v) != 4 or len(pol) != 2 or any(p not in '+-' for p in pol):
            fail('line %d: malformed timing' % number)
        for active, porch, sync, total in (h, v):
            if active <= 0 or porch <= 0 or sync <= 0 or active + porch + sync >= total:
                fail('line %d: totals do not leave a back porch' % number)
        hz = clock * 1000.0 / (h[3] * v[3])
        if abs(hz - nominal) > nominal * 0.002:
            fail('line %d: %.3f Hz is not %d Hz' % (number, hz, nominal))
        for vic in vics:
            if not (1 <= vic <= 127 or 193 <= vic <= 219) or vic in vic_map:
                fail('line %d: VIC %d out of range or repeated' % (number, vic))
            vic_map[vic] = len(formats)
        formats.append((clock, h, v, pol))
    return formats, vic_map


def main():
    formats, vic_map = parse()
    out = [LICENSE, '',
           '// Generated by generate_cta_vics.py (the CTA-861 progressive video formats; see the script). Do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_display_skl::cta {', '',
           '// One video format: pixel clock, then active, front porch, sync width and total per direction, and the sync polarities.',
           'struct CtaFormat {', '  uint32_t clock_khz;', '  uint16_t hactive, hfront, hsync, htotal;',
           '  uint16_t vactive, vfront, vsync, vtotal;', '  bool hsync_high, vsync_high;', '};', '',
           'inline constexpr uint32_t kFormatCount = %d;' % len(formats),
           'inline constexpr CtaFormat kFormats[kFormatCount] = {']
    for clock, h, v, pol in formats:
        out.append('    {%d, %d, %d, %d, %d, %d, %d, %d, %d, %s, %s},' % (
            clock, h[0], h[1], h[2], h[3], v[0], v[1], v[2], v[3], 'true' if pol[0] == '+' else 'false',
            'true' if pol[1] == '+' else 'false'))
    out.append('};')
    out.append('')
    out.append('// VIC -> index into kFormats; 0xFF: reserved, interlaced or not a VIC.')
    out.append('inline constexpr uint8_t kNoFormat = 0xFF;')
    out.append('inline constexpr uint8_t kVicFormat[256] = {')
    row = []
    for vic in range(256):
        row.append(str(vic_map.get(vic, 0xFF)))
        if len(row) == 16:
            out.append('    ' + ', '.join(row) + ',')
            row = []
    out.append('};')
    out.append('')
    out.append('}  // namespace hardware::intel_display_skl::cta')
    with open(OUTPUT, 'w') as f:
        f.write('\n'.join(out) + '\n')


main()
