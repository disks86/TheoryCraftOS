#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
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
# Writes AmdDisplayColorCurveTables.cpp: the predefined transfer curves sampled at the hardware points of the PWL layouts of
# docs/Hardware/AMD/DisplayCore.md section 11.2 and DisplayCore.Sequences.md section 4.1, as unsigned 24.40 fixed point. The kernel has no
# floating point (and the AArch64 kernel no FP registers), so the curves are evaluated here. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_color_curves.py
#
# Layouts (the document's): Output32x8 = 32 regions of 8 points from 2^-25 to 2^7 (PQ, gamma 2.2 and HLG output curves); Standard12x16 =
# 12 regions of 16 points from 2^-12 to 2^0 plus one region of 2 points (2^0 to 2^1) (other output curves); Degamma9 = 9 regions below 1.0,
# one point in the darkest region and 2^(k-1) points in region k (2^-9 to 2^0). Each table holds the curve at every point and, last, at
# the layout's end x.
#
# Curves (their standards): sRGB (IEC 61966-2-1), BT.709 (ITU-R BT.709 OETF and its inverse), pure gamma 2.2 and 2.4, PQ (SMPTE ST 2084)
# and HLG (ITU-R BT.2100 OETF and its inverse). Linear light is normalised the way the document's PQ end slope (1 - y) / (125 - x) implies:
# 1.0 = 80 cd/m2, so 10000 cd/m2 (PQ 1.0) is 125.0. Encoded values are 0..1; above the encoding's range an output curve holds its value
# at 1.0 (125.0 for PQ), and HLG uses scene light 0..1.
import math
import os

HERE = os.path.dirname(os.path.abspath(__file__))
FRACTION_BITS = 40
PQ_PEAK = 125.0

# (name, first exponent, log2 points per region): DisplayCore.md 11.2, Sequences.md 4.1
LAYOUTS = [
    ('Output32x8', -25, [3] * 32),
    ('Standard12x16', -12, [4] * 12 + [1]),
    ('Degamma9', -9, [0] + [k - 1 for k in range(1, 9)]),
]


def points(first, log2s):
    xs = []
    for r, lg in enumerate(log2s):
        base = 2.0 ** (first + r)
        n = 1 << lg
        xs += [base * (1 + j / n) for j in range(n)]
    xs.append(2.0 ** (first + len(log2s)))
    return xs


M1, M2 = 2610 / 16384, 2523 / 4096 * 128
C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
HLG_A = 0.17883277
HLG_B = 1 - 4 * HLG_A
HLG_C = 0.5 - HLG_A * math.log(4 * HLG_A)


def clamp01(v):
    return min(max(v, 0.0), 1.0)


def srgb_eotf(e):
    e = clamp01(e)
    return e / 12.92 if e <= 0.04045 else ((e + 0.055) / 1.055) ** 2.4


def srgb_inverse(l):
    l = clamp01(l)
    return 12.92 * l if l <= 0.0031308 else 1.055 * l ** (1 / 2.4) - 0.055


def bt709_eotf(e):
    e = clamp01(e)
    return e / 4.5 if e < 0.081 else ((e + 0.099) / 1.099) ** (1 / 0.45)


def bt709_inverse(l):
    l = clamp01(l)
    return 4.5 * l if l < 0.018 else 1.099 * l ** 0.45 - 0.099


def pq_eotf(e):
    p = clamp01(e) ** (1 / M2)
    return (max(p - C1, 0.0) / (C2 - C3 * p)) ** (1 / M1) * PQ_PEAK


def pq_inverse(l):
    y = clamp01(l / PQ_PEAK) ** M1
    return ((C1 + C2 * y) / (1 + C3 * y)) ** M2


def hlg_eotf(e):   # the inverse OETF: scene light 0..1
    e = clamp01(e)
    return e * e / 3 if e <= 0.5 else (math.exp((e - HLG_C) / HLG_A) + HLG_B) / 12


def hlg_inverse(l):   # the OETF
    l = clamp01(l)
    return math.sqrt(3 * l) if l <= 1 / 12 else HLG_A * math.log(12 * l - HLG_B) + HLG_C


CURVES = [   # (transfer, direction, layout, function); the order of AmdDisplayTransfer and AmdDisplayCurveDirection
    ('Srgb', 'ToLinear', 'Degamma9', srgb_eotf),
    ('Bt709', 'ToLinear', 'Degamma9', bt709_eotf),
    ('Gamma22', 'ToLinear', 'Degamma9', lambda e: clamp01(e) ** 2.2),
    ('Gamma24', 'ToLinear', 'Degamma9', lambda e: clamp01(e) ** 2.4),
    ('Pq', 'ToLinear', 'Degamma9', pq_eotf),
    ('Hlg', 'ToLinear', 'Degamma9', hlg_eotf),
    ('Srgb', 'FromLinear', 'Standard12x16', srgb_inverse),
    ('Bt709', 'FromLinear', 'Standard12x16', bt709_inverse),
    ('Gamma22', 'FromLinear', 'Output32x8', lambda l: clamp01(l) ** (1 / 2.2)),
    ('Gamma24', 'FromLinear', 'Standard12x16', lambda l: clamp01(l) ** (1 / 2.4)),
    ('Pq', 'FromLinear', 'Output32x8', pq_inverse),
    ('Hlg', 'FromLinear', 'Output32x8', hlg_inverse),
]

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


def main():
    layouts = {name: (first, log2s) for name, first, log2s in LAYOUTS}
    out = [LICENSE, '',
           '// Generated by generate_color_curves.py (the curves of its header comment at the PWL layout points). Do not edit.',
           '#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColorCurve.hpp"',
           '',
           'namespace hardware::amd_display {',
           '',
           'const AmdDisplayPwlLayoutInfo kAmdDisplayPwlLayouts[uint32_t(AmdDisplayPwlLayout::Count)] = {']
    for name, first, log2s in LAYOUTS:
        count = sum(1 << lg for lg in log2s)
        out.append('    {%d, %d, %d, {%s}},   // %s' % (first, len(log2s), count, ', '.join(str(v) for v in log2s), name))
    out += ['};', '']
    entries = []
    for transfer, direction, layout, function in CURVES:
        xs = points(*layouts[layout])
        values = [int(round(function(x) * (1 << FRACTION_BITS))) for x in xs]
        assert all(0 <= v < (1 << 64) for v in values)
        assert all(a <= b for a, b in zip(values, values[1:])), (transfer, direction)   # every curve is monotonic
        array = 'k%s%s%s' % (transfer, direction, layout)
        out.append('static const uint64_t %s[%d] = {' % (array, len(values)))
        for i in range(0, len(values), 6):
            out.append('    ' + ' '.join('0x%016XULL,' % v for v in values[i:i + 6]))
        out += ['};', '']
        entries.append('    {AmdDisplayTransfer::%s, AmdDisplayCurveDirection::%s, AmdDisplayPwlLayout::%s, ArrayView<const uint64_t>(%s)},' %
                       (transfer, direction, layout, array))
    out.append('const AmdDisplayCurveTable kAmdDisplayCurveTables[kAmdDisplayCurveTableCount] = {')
    out += entries
    out += ['};', '', '}  // namespace hardware::amd_display', '']
    open(os.path.join(HERE, 'AmdDisplayColorCurveTables.cpp'), 'w').write('\n'.join(out))
    print('%d curves on %d layouts' % (len(CURVES), len(LAYOUTS)))


if __name__ == '__main__':
    main()
