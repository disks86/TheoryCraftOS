#!/usr/bin/env python3
# Writes NvTegraGpuTables.hpp from docs/Hardware/Nvidia/Tegra.md sections 5.9 and 15.2-15.5 (the GK20A/GM20B/GP10B GPCPLL registers, the PMU idle
# counters, the PL dividers, the performance states, the ramp step constants and the voltage coefficients). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_gpu_tables.py
# The header is generated so that the tables and the document cannot drift: change the document and generate again; do not edit the header.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.md'), encoding='utf-8').read()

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


def subsection(title):
    """The text of the '### title' subsection, up to the next heading of level 2 or 3."""
    start = md.index('\n### ' + title)
    end = re.compile(r'\n##?#? ').search(md, start + 1)
    return md[start:end.start() if end else len(md)]


def ints(text):
    return [int(v) for v in re.findall(r'-?\d+', text)]


def after(text, marker, stop='\n\n'):
    """The text after `marker` up to `stop`."""
    i = text.index(marker) + len(marker)
    j = text.find(stop, i)
    return text[i:j if j >= 0 else len(text)]


s59 = subsection('5.9 Integrated GPU registers')
s152 = subsection('15.2 GPCPLL (GK20A)')
s153 = subsection('15.3 GPCPLL in noise-aware mode (GM20B)')
s154 = subsection('15.4 Voltage (GK20A, GM20B)')
s155 = subsection('15.5 GPU frequency scaling (GK20A)')

# --- GPCPLL registers (5.9): "| +0x000 | GPCPLL_CFG | ENABLE bit 0, IDDQ bit 1, ... |"
gpcpll = []
for line in after(s59, 'GPCPLL (base 0x137000):', '\n\nBroadcast').splitlines():
    m = re.match(r'\| \+(0x[0-9a-f]+) \| (\w+)(?: \(GM20B\))? \| (.*) \|$', line)
    if not m:
        continue
    fields = []
    for part in re.split(r',(?![^(]*\))', m.group(3)):
        part = re.sub(r'^\s*GPCPLL bypass select', 'BYPASS_SELECT', part)
        f = re.match(r'\s*(\w+) bits? (\d+)(?::(\d+))?(?: \([^)]*\))?\s*$', part)
        if f:
            hi = int(f.group(2))
            lo = int(f.group(3)) if f.group(3) else hi
            fields.append((f.group(1), hi, lo))
    gpcpll.append((m.group(2), int(m.group(1), 16), fields))
names = [g[0] for g in gpcpll]
expected_fields = {'GPC2CLK_OUT': ['SDIV14', 'VCODIV', 'BYPDIV'], 'SEL_VCO': ['GPC2CLK_OUT'], 'BYPASSCTRL_SYS': ['BYPASS_SELECT'],
                   'GPCPLL_COEFF': ['M', 'N', 'PL']}
for name, _, fields in gpcpll:
    if name in expected_fields:
        assert [f[0] for f in fields] == expected_fields[name], (name, fields)
assert names == ['GPCPLL_CFG', 'GPCPLL_COEFF', 'GPCPLL_CFG2', 'GPCPLL_DVFS0', 'GPCPLL_DVFS1', 'GPCPLL_CFG3', 'GPCPLL_NDIV_SLOWDOWN', 'SEL_VCO',
                 'GPC2CLK_OUT', 'BYPASSCTRL_SYS'], names
assert re.search(r'GPCPLL \(base 0x137000\)', s59)
bcast = re.search(r'Broadcast GPC PLL registers \(base (0x[0-9a-f]+)\): GPC_BCAST_NDIV_SLOWDOWN_DEBUG at \+(0x[0-9a-f]+) \(DYNRAMP_DONE_SYNCED bit (\d+)\); '
                  r'GPC_BCAST_GPCPLL_DVFS2\s+at \+(0x[0-9a-f]+) \(DFS_EXT_STROBE bit (\d+), low (\d+) bits = DFS_EXT_CAL\)', s59)
assert bcast, 'broadcast registers'
init = re.search(r'GPC2CLK_OUT init value: .*?: (0x[0-9a-f]+)\.', s59)
assert init and int(init.group(1), 16) == 0x8000003c

# --- PMU idle counters (15.5 table)
idle = []
for line in s155.splitlines():
    m = re.match(r'\| (PWR_PMU_IDLE_\w+?)(\(i\))? \| (0x[0-9a-f]+)(?: \+ (\d+)i)? \|', line)
    if m:
        idle.append((m.group(1), int(m.group(3), 16), int(m.group(4)) if m.group(4) else 0))
assert [i[0] for i in idle] == ['PWR_PMU_IDLE_MASK', 'PWR_PMU_IDLE_COUNT', 'PWR_PMU_IDLE_CTRL', 'PWR_PMU_IDLE_THRESHOLD', 'PWR_PMU_IDLE_INTR',
                                'PWR_PMU_IDLE_INTR_STATUS', 'PWR_PMU_IDLE_MASK_1'], idle

# --- PL dividers, limits, step constants and performance states (15.2, 15.3)
pl = ints(after(s152, 'PL 0..14 -> ', '.'))
assert pl == [1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32], pl
lim = re.search(r'GK20A VCO (\d+)-(\d+) MHz, U \(reference / M\) (\d+)-(\d+) MHz, M (\d+)-(\d+), N (\d+)-(\d+), PL (\d+)-(\d+)\. '
                r'GM20B VCO (\d+)-(\d+) MHz, U (\d+)-([\d.]+) MHz, PL (\d+)-(\d+)', s152.replace('\n', ' '))
assert lim, 'limits'
steps = re.search(r'12, 12\.8 or 13 MHz: (0x[0-9a-f]+) / (0x[0-9a-f]+); 19\.2 MHz: (0x[0-9a-f]+) / (0x[0-9a-f]+); 38\.4 MHz:\s+(0x[0-9a-f]+) / (0x[0-9a-f]+)', s152)
assert steps, 'step constants'
gk20a_pstates = ints(after(s152, 'Performance states, GK20A (kHz, voltage index 0..14): ', '. The'))
gm20b_pstates = ints(after(s153, 'Performance states, GM20B (kHz): ', '.\n'))
gp10b_pstates = ints(after(s153, 'GP10B: the GPU clock is a Tegra clock ("gpu"); rates are set by rounding and setting that clock. Performance states (kHz): ', ';'))
assert len(gk20a_pstates) == 15 and len(gm20b_pstates) == 13 and len(gp10b_pstates) == 13, (gk20a_pstates, gm20b_pstates, gp10b_pstates)
na = re.search(r'Constants: DFS_DET_RANGE (\d+), SDM_DIN_RANGE (\d+); detection coefficient slope (-?\d+) and offset (-?\d+); VCO_CTRL = (0x[0-9a-f]+) << (\d+)\.', s153)
assert na, 'noise-aware constants'

# --- voltage coefficients (15.4)
gk20a_cvb = []
for line in s154.splitlines():
    m = re.match(r'\| (\d+) \| (-?\d+) \| (-?\d+) \| (-?\d+) \| (-?\d+) \| (-?\d+) \| (-?\d+) \|$', line)
    if m:
        gk20a_cvb.append([int(v) for v in m.groups()])
assert [r[0] for r in gk20a_cvb] == gk20a_pstates, 'GK20A coefficient rows follow the performance states'
t = s154.replace('\n', ' ')
m = re.search(r'GM20B, speedo id 0 \((\d+) states; c3\.\.c5 = 0; c2 = (-?\d+) for every row\), \(c0, c1\): (.*?)\. ', t)
assert m
pairs = re.findall(r'\((-?\d+), (-?\d+)\)', m.group(3))
gm20b_cvb0 = [[int(c0), int(c1), int(m.group(2)), 0, 0, 0] for c0, c1 in pairs]
assert len(gm20b_cvb0) == int(m.group(1)) == 12
m = re.search(r'GM20B noise-aware \(speedo id >= 1, (\d+) states\): c0 = (.*?); c1\.\.c5 = (.*?) for every row', t)
assert m
rest = ints(m.group(3))
gm20b_cvb_na = [[c0] + rest for c0 in ints(m.group(2))]
assert len(gm20b_cvb_na) == int(m.group(1)) == 13 and len(rest) == 5
vmin = ints(after(t, 'GM20B minimum voltage by speedo id 0..4: ', ' µV'))
assert len(vmin) == 5, vmin
maxv = re.search(r'\(maximum ([\d.]+) V\)', t)
assert maxv
temp = re.search(r'T = (-?\d+) \(temperature', t)
assert temp

out = [LICENSE, '',
       '// The GK20A, GM20B and GP10B clock and voltage tables, generated from docs/Hardware/Nvidia/Tegra.md 5.9 and 15.2-15.5 by generate_gpu_tables.py',
       '// beside this file. Do not edit: change the document and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::nv_tegra::gpu_tables {',
       '',
       '// --- GPCPLL registers (5.9): BAR0 offsets and fields (shift and mask).',
       'inline constexpr uint32_t kGpcpllBase = 0x137000;']
for name, offset, fields in gpcpll:
    out.append('inline constexpr uint32_t %s = 0x%06x;' % (name, 0x137000 + offset))
    for field, hi, lo in fields:
        width = hi - lo + 1
        mask = ((1 << width) - 1) << lo
        out.append('inline constexpr uint32_t %s_%s_SHIFT = %d, %s_%s_MASK = 0x%08xu;' % (name, field, lo, name, field, mask))
out += ['inline constexpr uint32_t kGpcBcastBase = %s;' % bcast.group(1),
        'inline constexpr uint32_t GPC_BCAST_NDIV_SLOWDOWN_DEBUG = 0x%06x;' % (int(bcast.group(1), 16) + int(bcast.group(2), 16)),
        'inline constexpr uint32_t GPC_BCAST_NDIV_SLOWDOWN_DEBUG_DYNRAMP_DONE_SYNCED = 1u << %s;' % bcast.group(3),
        'inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2 = 0x%06x;' % (int(bcast.group(1), 16) + int(bcast.group(4), 16)),
        'inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE = 1u << %s;' % bcast.group(5),
        'inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2_EXT_CAL_MASK = 0x%xu;' % ((1 << int(bcast.group(6))) - 1),
        'inline constexpr uint32_t kGpc2clkOutInit = %su;' % init.group(1),
        '',
        '// --- PMU idle counters (15.5): base and stride per counter.']
for name, base, stride in idle:
    if stride:
        out.append('constexpr uint32_t %s(uint32_t i) { return 0x%06x + %d * i; }' % (name, base, stride))
    else:
        out.append('inline constexpr uint32_t %s = 0x%06x;' % (name, base))
out += ['',
        '// --- PLL (15.2, 15.3).',
        '// GK20A PL index to divider.',
        'inline constexpr uint8_t kGk20aPlToDiv[] = {%s};' % ', '.join(str(v) for v in pl),
        'struct PllLimits {',
        '  uint32_t min_vco_khz, max_vco_khz, min_u_khz, max_u_khz, min_m, max_m, min_n, max_n, min_pl, max_pl;',
        '};',
        '// The M and N ranges of GM20B are not given separately; the GK20A ones apply.',
        'inline constexpr PllLimits kGk20aPll = {%d, %d, %d, %d, %s, %s, %s, %s, %s, %s};' % (
            int(lim.group(1)) * 1000, int(lim.group(2)) * 1000, int(lim.group(3)) * 1000, int(lim.group(4)) * 1000,
            lim.group(5), lim.group(6), lim.group(7), lim.group(8), lim.group(9), lim.group(10)),
        'inline constexpr PllLimits kGm20bPll = {%d, %d, %d, %d, %s, %s, %s, %s, %s, %s};' % (
            int(lim.group(11)) * 1000, int(lim.group(12)) * 1000, int(lim.group(13)) * 1000, int(round(float(lim.group(14)) * 1000)),
            lim.group(5), lim.group(6), lim.group(7), lim.group(8), lim.group(15), lim.group(16)),
        '// CFG2 PLL_STEPA and CFG3 PLL_STEPB by parent rate.',
        'struct RampSteps { uint32_t parent_khz; uint8_t step_a, step_b; };',
        'inline constexpr RampSteps kRampSteps[] = {',
        '    {12000, %s, %s}, {12800, %s, %s}, {13000, %s, %s}, {19200, %s, %s}, {38400, %s, %s},' % (
            steps.group(1), steps.group(2), steps.group(1), steps.group(2), steps.group(1), steps.group(2), steps.group(3), steps.group(4),
            steps.group(5), steps.group(6)),
        '};',
        'inline constexpr uint32_t kDfsDetRange = %s, kSdmDinRange = %s;' % (na.group(1), na.group(2)),
        'inline constexpr int32_t kDetCoeffSlope = %s, kDetCoeffOffset = %s;' % (na.group(3), na.group(4)),
        'inline constexpr uint32_t kVcoCtrl = %su << %s;' % (na.group(5), na.group(6)),
        '',
        '// --- performance states (kHz).',
        'inline constexpr uint32_t kGk20aPstates[] = {%s};' % ', '.join(str(v) for v in gk20a_pstates),
        'inline constexpr uint32_t kGm20bPstates[] = {%s};' % ', '.join(str(v) for v in gm20b_pstates),
        'inline constexpr uint32_t kGp10bPstates[] = {%s};' % ', '.join(str(v) for v in gp10b_pstates),
        '',
        '// --- voltage model (15.4): c0..c5 per performance state.',
        'struct CvbCoefficients { int32_t c0, c1, c2, c3, c4, c5; };']
for ident, rows in (('kGk20aCvb', [r[1:] for r in gk20a_cvb]), ('kGm20bCvbSpeedo0', gm20b_cvb0), ('kGm20bCvbNoiseAware', gm20b_cvb_na)):
    out.append('inline constexpr CvbCoefficients %s[] = {' % ident)
    for r in rows:
        out.append('    {%s},' % ', '.join(str(v) for v in r))
    out.append('};')
out += ['inline constexpr uint32_t kGm20bVminBySpeedoId[] = {%s};' % ', '.join(str(v) for v in vmin),
        'inline constexpr uint32_t kMaxMicrovolts = %d;' % int(round(float(maxv.group(1)) * 1000000)),
        'inline constexpr int32_t kModelTemperature = %s;' % temp.group(1),
        '',
        'static_assert(sizeof(kGk20aCvb) / sizeof(kGk20aCvb[0]) == sizeof(kGk20aPstates) / sizeof(kGk20aPstates[0]));',
        'static_assert(sizeof(kGm20bCvbNoiseAware) / sizeof(kGm20bCvbNoiseAware[0]) == sizeof(kGm20bPstates) / sizeof(kGm20bPstates[0]));',
        'static_assert(sizeof(kGm20bCvbSpeedo0) / sizeof(kGm20bCvbSpeedo0[0]) + 1 == sizeof(kGm20bPstates) / sizeof(kGm20bPstates[0]));',
        '',
        '}  // namespace hardware::nv_tegra::gpu_tables',
        '']
with open(os.path.join(root, 'NvTegraGpuTables.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
