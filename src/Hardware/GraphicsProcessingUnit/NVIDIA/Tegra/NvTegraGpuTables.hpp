/*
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

// The GK20A, GM20B and GP10B clock and voltage tables, generated from docs/Hardware/Nvidia/Tegra.md 5.9 and 15.2-15.5 by generate_gpu_tables.py
// beside this file. Do not edit: change the document and generate again.
#pragma once
#include <stdint.h>

namespace hardware::nv_tegra::gpu_tables {

// --- GPCPLL registers (5.9): BAR0 offsets and fields (shift and mask).
inline constexpr uint32_t kGpcpllBase = 0x137000;
inline constexpr uint32_t GPCPLL_CFG = 0x137000;
inline constexpr uint32_t GPCPLL_CFG_ENABLE_SHIFT = 0, GPCPLL_CFG_ENABLE_MASK = 0x00000001u;
inline constexpr uint32_t GPCPLL_CFG_IDDQ_SHIFT = 1, GPCPLL_CFG_IDDQ_MASK = 0x00000002u;
inline constexpr uint32_t GPCPLL_CFG_SYNC_MODE_SHIFT = 2, GPCPLL_CFG_SYNC_MODE_MASK = 0x00000004u;
inline constexpr uint32_t GPCPLL_CFG_LOCK_DET_OFF_SHIFT = 4, GPCPLL_CFG_LOCK_DET_OFF_MASK = 0x00000010u;
inline constexpr uint32_t GPCPLL_CFG_LOCK_SHIFT = 17, GPCPLL_CFG_LOCK_MASK = 0x00020000u;
inline constexpr uint32_t GPCPLL_COEFF = 0x137004;
inline constexpr uint32_t GPCPLL_COEFF_M_SHIFT = 0, GPCPLL_COEFF_M_MASK = 0x000000ffu;
inline constexpr uint32_t GPCPLL_COEFF_N_SHIFT = 8, GPCPLL_COEFF_N_MASK = 0x0000ff00u;
inline constexpr uint32_t GPCPLL_COEFF_PL_SHIFT = 16, GPCPLL_COEFF_PL_MASK = 0x003f0000u;
inline constexpr uint32_t GPCPLL_CFG2 = 0x13700c;
inline constexpr uint32_t GPCPLL_CFG2_SDM_DIN_SHIFT = 0, GPCPLL_CFG2_SDM_DIN_MASK = 0x000000ffu;
inline constexpr uint32_t GPCPLL_CFG2_SDM_DIN_NEW_SHIFT = 8, GPCPLL_CFG2_SDM_DIN_NEW_MASK = 0x007fff00u;
inline constexpr uint32_t GPCPLL_CFG2_PLL_STEPA_SHIFT = 24, GPCPLL_CFG2_PLL_STEPA_MASK = 0xff000000u;
inline constexpr uint32_t GPCPLL_DVFS0 = 0x137010;
inline constexpr uint32_t GPCPLL_DVFS0_DFS_COEFF_SHIFT = 0, GPCPLL_DVFS0_DFS_COEFF_MASK = 0x0000007fu;
inline constexpr uint32_t GPCPLL_DVFS0_DFS_DET_MAX_SHIFT = 8, GPCPLL_DVFS0_DFS_DET_MAX_MASK = 0x00007f00u;
inline constexpr uint32_t GPCPLL_DVFS1 = 0x137014;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_EXT_DET_SHIFT = 0, GPCPLL_DVFS1_DFS_EXT_DET_MASK = 0x0000007fu;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_EXT_STRB_SHIFT = 7, GPCPLL_DVFS1_DFS_EXT_STRB_MASK = 0x00000080u;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_EXT_CAL_SHIFT = 8, GPCPLL_DVFS1_DFS_EXT_CAL_MASK = 0x00007f00u;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_EXT_SEL_SHIFT = 15, GPCPLL_DVFS1_DFS_EXT_SEL_MASK = 0x00008000u;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_CTRL_SHIFT = 16, GPCPLL_DVFS1_DFS_CTRL_MASK = 0x0fff0000u;
inline constexpr uint32_t GPCPLL_DVFS1_EN_SDM_SHIFT = 28, GPCPLL_DVFS1_EN_SDM_MASK = 0x10000000u;
inline constexpr uint32_t GPCPLL_DVFS1_EN_DFS_SHIFT = 29, GPCPLL_DVFS1_EN_DFS_MASK = 0x20000000u;
inline constexpr uint32_t GPCPLL_DVFS1_EN_DFS_CAL_SHIFT = 30, GPCPLL_DVFS1_EN_DFS_CAL_MASK = 0x40000000u;
inline constexpr uint32_t GPCPLL_DVFS1_DFS_CAL_DONE_SHIFT = 31, GPCPLL_DVFS1_DFS_CAL_DONE_MASK = 0x80000000u;
inline constexpr uint32_t GPCPLL_CFG3 = 0x137018;
inline constexpr uint32_t GPCPLL_CFG3_VCO_CTRL_SHIFT = 0, GPCPLL_CFG3_VCO_CTRL_MASK = 0x000001ffu;
inline constexpr uint32_t GPCPLL_CFG3_PLL_STEPB_SHIFT = 16, GPCPLL_CFG3_PLL_STEPB_MASK = 0x00ff0000u;
inline constexpr uint32_t GPCPLL_CFG3_DFS_TESTOUT_SHIFT = 24, GPCPLL_CFG3_DFS_TESTOUT_MASK = 0x7f000000u;
inline constexpr uint32_t GPCPLL_NDIV_SLOWDOWN = 0x13701c;
inline constexpr uint32_t GPCPLL_NDIV_SLOWDOWN_NDIV_LO_SHIFT = 0, GPCPLL_NDIV_SLOWDOWN_NDIV_LO_MASK = 0x000000ffu;
inline constexpr uint32_t GPCPLL_NDIV_SLOWDOWN_NDIV_MID_SHIFT = 8, GPCPLL_NDIV_SLOWDOWN_NDIV_MID_MASK = 0x0000ff00u;
inline constexpr uint32_t GPCPLL_NDIV_SLOWDOWN_SLOWDOWN_USING_PLL_SHIFT = 22, GPCPLL_NDIV_SLOWDOWN_SLOWDOWN_USING_PLL_MASK = 0x00400000u;
inline constexpr uint32_t GPCPLL_NDIV_SLOWDOWN_EN_DYNRAMP_SHIFT = 31, GPCPLL_NDIV_SLOWDOWN_EN_DYNRAMP_MASK = 0x80000000u;
inline constexpr uint32_t SEL_VCO = 0x137100;
inline constexpr uint32_t SEL_VCO_GPC2CLK_OUT_SHIFT = 0, SEL_VCO_GPC2CLK_OUT_MASK = 0x00000001u;
inline constexpr uint32_t GPC2CLK_OUT = 0x137250;
inline constexpr uint32_t GPC2CLK_OUT_SDIV14_SHIFT = 31, GPC2CLK_OUT_SDIV14_MASK = 0x80000000u;
inline constexpr uint32_t GPC2CLK_OUT_VCODIV_SHIFT = 8, GPC2CLK_OUT_VCODIV_MASK = 0x00003f00u;
inline constexpr uint32_t GPC2CLK_OUT_BYPDIV_SHIFT = 0, GPC2CLK_OUT_BYPDIV_MASK = 0x0000003fu;
inline constexpr uint32_t BYPASSCTRL_SYS = 0x137340;
inline constexpr uint32_t BYPASSCTRL_SYS_BYPASS_SELECT_SHIFT = 0, BYPASSCTRL_SYS_BYPASS_SELECT_MASK = 0x00000001u;
inline constexpr uint32_t kGpcBcastBase = 0x132800;
inline constexpr uint32_t GPC_BCAST_NDIV_SLOWDOWN_DEBUG = 0x1328a0;
inline constexpr uint32_t GPC_BCAST_NDIV_SLOWDOWN_DEBUG_DYNRAMP_DONE_SYNCED = 1u << 24;
inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2 = 0x132820;
inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE = 1u << 16;
inline constexpr uint32_t GPC_BCAST_GPCPLL_DVFS2_EXT_CAL_MASK = 0x7fu;
inline constexpr uint32_t kGpc2clkOutInit = 0x8000003cu;

// --- PMU idle counters (15.5): base and stride per counter.
constexpr uint32_t PWR_PMU_IDLE_MASK(uint32_t i) { return 0x10a504 + 16 * i; }
constexpr uint32_t PWR_PMU_IDLE_COUNT(uint32_t i) { return 0x10a508 + 16 * i; }
constexpr uint32_t PWR_PMU_IDLE_CTRL(uint32_t i) { return 0x10a50c + 16 * i; }
constexpr uint32_t PWR_PMU_IDLE_THRESHOLD(uint32_t i) { return 0x10a8a0 + 4 * i; }
inline constexpr uint32_t PWR_PMU_IDLE_INTR = 0x10a9e8;
inline constexpr uint32_t PWR_PMU_IDLE_INTR_STATUS = 0x10a9ec;
constexpr uint32_t PWR_PMU_IDLE_MASK_1(uint32_t i) { return 0x10aa34 + 8 * i; }

// --- PLL (15.2, 15.3).
// GK20A PL index to divider.
inline constexpr uint8_t kGk20aPlToDiv[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32};
struct PllLimits {
  uint32_t min_vco_khz, max_vco_khz, min_u_khz, max_u_khz, min_m, max_m, min_n, max_n, min_pl, max_pl;
};
// The M and N ranges of GM20B are not given separately; the GK20A ones apply.
inline constexpr PllLimits kGk20aPll = {1000000, 2064000, 12000, 38000, 1, 255, 8, 255, 1, 32};
inline constexpr PllLimits kGm20bPll = {1300000, 2600000, 12000, 38400, 1, 255, 8, 255, 1, 31};
// CFG2 PLL_STEPA and CFG3 PLL_STEPB by parent rate.
struct RampSteps { uint32_t parent_khz; uint8_t step_a, step_b; };
inline constexpr RampSteps kRampSteps[] = {
    {12000, 0x2b, 0x0b}, {12800, 0x2b, 0x0b}, {13000, 0x2b, 0x0b}, {19200, 0x12, 0x08}, {38400, 0x04, 0x05},
};
inline constexpr uint32_t kDfsDetRange = 6, kSdmDinRange = 12;
inline constexpr int32_t kDetCoeffSlope = -165230, kDetCoeffOffset = 214007;
inline constexpr uint32_t kVcoCtrl = 0x7u << 3;

// --- performance states (kHz).
inline constexpr uint32_t kGk20aPstates[] = {72000, 108000, 180000, 252000, 324000, 396000, 468000, 540000, 612000, 648000, 684000, 708000, 756000, 804000, 852000};
inline constexpr uint32_t kGm20bPstates[] = {76800, 153600, 230400, 307200, 384000, 460800, 537600, 614400, 691200, 768000, 844800, 921600, 998400};
inline constexpr uint32_t kGp10bPstates[] = {114750, 216750, 318750, 420750, 522750, 624750, 726750, 828750, 930750, 1032750, 1134750, 1236750, 1300500};

// --- voltage model (15.4): c0..c5 per performance state.
struct CvbCoefficients { int32_t c0, c1, c2, c3, c4, c5; };
inline constexpr CvbCoefficients kGk20aCvb[] = {
    {1209886, -36468, 515, 417, -13123, 203},
    {1130804, -27659, 296, 298, -10834, 221},
    {1162871, -27110, 247, 238, -10681, 268},
    {1220458, -28654, 247, 179, -10376, 298},
    {1280953, -30204, 247, 119, -9766, 304},
    {1344547, -31777, 247, 119, -8545, 292},
    {1420168, -34227, 269, 60, -7172, 256},
    {1490757, -35955, 274, 60, -5188, 197},
    {1599112, -42583, 398, 0, -1831, 119},
    {1366986, -16459, -274, 0, -3204, 72},
    {1391884, -17078, -274, -60, -1526, 30},
    {1415522, -17497, -274, -60, -458, 0},
    {1464061, -18331, -274, -119, 1831, -72},
    {1524225, -20064, -254, -119, 4272, -155},
    {1608418, -21643, -269, 0, 763, -48},
};
inline constexpr CvbCoefficients kGm20bCvbSpeedo0[] = {
    {1786666, -85625, 1632, 0, 0, 0},
    {1846729, -87525, 1632, 0, 0, 0},
    {1910480, -89425, 1632, 0, 0, 0},
    {1977920, -91325, 1632, 0, 0, 0},
    {2049049, -93215, 1632, 0, 0, 0},
    {2122872, -95095, 1632, 0, 0, 0},
    {2201331, -96985, 1632, 0, 0, 0},
    {2283479, -98885, 1632, 0, 0, 0},
    {2369315, -100785, 1632, 0, 0, 0},
    {2458841, -102685, 1632, 0, 0, 0},
    {2550821, -104555, 1632, 0, 0, 0},
    {2647676, -106455, 1632, 0, 0, 0},
};
inline constexpr CvbCoefficients kGm20bCvbNoiseAware[] = {
    {814294, 8144, -940, 808, -21583, 226},
    {856185, 8144, -940, 808, -21583, 226},
    {898077, 8144, -940, 808, -21583, 226},
    {939968, 8144, -940, 808, -21583, 226},
    {981860, 8144, -940, 808, -21583, 226},
    {1023751, 8144, -940, 808, -21583, 226},
    {1065642, 8144, -940, 808, -21583, 226},
    {1107534, 8144, -940, 808, -21583, 226},
    {1149425, 8144, -940, 808, -21583, 226},
    {1191317, 8144, -940, 808, -21583, 226},
    {1233208, 8144, -940, 808, -21583, 226},
    {1275100, 8144, -940, 808, -21583, 226},
    {1316991, 8144, -940, 808, -21583, 226},
};
inline constexpr uint32_t kGm20bVminBySpeedoId[] = {950000, 840000, 818750, 840000, 810000};
inline constexpr uint32_t kMaxMicrovolts = 1200000;
inline constexpr int32_t kModelTemperature = -10;

static_assert(sizeof(kGk20aCvb) / sizeof(kGk20aCvb[0]) == sizeof(kGk20aPstates) / sizeof(kGk20aPstates[0]));
static_assert(sizeof(kGm20bCvbNoiseAware) / sizeof(kGm20bCvbNoiseAware[0]) == sizeof(kGm20bPstates) / sizeof(kGm20bPstates[0]));
static_assert(sizeof(kGm20bCvbSpeedo0) / sizeof(kGm20bCvbSpeedo0[0]) + 1 == sizeof(kGm20bPstates) / sizeof(kGm20bPstates[0]));

}  // namespace hardware::nv_tegra::gpu_tables
