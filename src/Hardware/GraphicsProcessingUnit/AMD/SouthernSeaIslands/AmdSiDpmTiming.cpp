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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;

UAndP calculate_u_and_p(uint32_t i, uint32_t r, uint32_t b) {
  // 64-bit: PASI (400000) times an xclk above 107 MHz does not fit 32 bits.
  const uint64_t ic = uint64_t{i} * r / 100;
  const uint64_t high = b < 64 ? ic >> b : 0;
  const uint32_t bc = high == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(high));   // shifts until 0 = bit length
  UAndP out;
  out.u = (bc + 1) / 2;
  out.p = static_cast<uint32_t>(ic >> (2 * out.u));   // ic / 4^u
  return out;
}

DpmTimingValues dpm_timing_values(uint32_t xclk_10khz) {
  DpmTimingValues v;
  const UAndP bs = calculate_u_and_p(kDpmAsi, xclk_10khz, kDpmBspShift);
  const UAndP pbs = calculate_u_and_p(kDpmPasi, xclk_10khz, kDpmBspShift);
  v.dsp = g6::kCgBsp_Bsp.place(bs.p) | g6::kCgBsp_Bsu.place(bs.u);
  v.psp = g6::kCgBsp_Bsp.place(pbs.p) | g6::kCgBsp_Bsu.place(pbs.u);
  v.cg_git = g6::kCgGit_CgGicst.place(kDpmGicst);
  v.cg_tpc = kDpmTpc;
  v.cg_ssp = g6::kCgSsp_Sst.place(kDpmSst) | g6::kCgSsp_Sstu.place(kDpmSstu);
  v.cg_ftv = kDpmVrc;
  v.display_gap = g6::kCgDisplayGapCntl_Disp1Gap.place(kDisplayGapIgnore) | g6::kCgDisplayGapCntl_Disp2Gap.place(kDisplayGapIgnore) |
                  g6::kCgDisplayGapCntl_Disp1GapMchg.place(kDisplayGapMchgVblank) |
                  g6::kCgDisplayGapCntl_Disp2GapMchg.place(kDisplayGapIgnore);
  return v;
}

uint32_t dpm_ffct_value(uint32_t entry) {
  const uint32_t value = entry == 0 ? kDpmFfctFirst : kDpmFfctOthers;
  return g6::kCgFfct0_Utc0.place(value) | g6::kCgFfct0_Dtc0.place(value);
}

const char* dpm_timing_status_name(DpmTimingStatus status) {
  switch (status) {
    case DpmTimingStatus::Ok: return "ok";
    case DpmTimingStatus::NotGfx6: return "not a GFX6 chip";
    case DpmTimingStatus::BadClock: return "reference clock of 0";
    case DpmTimingStatus::BadCrtc: return "no such CRTC";
    case DpmTimingStatus::SmcFailed: return "display message refused";
  }
  return "unknown";
}

DpmTimingStatus program_dpm_timing(AmdSiRegisterAccess& access, const ChipInfo& info, uint32_t xclk_10khz, bool engine_spread_spectrum,
                                   DpmTimingValues* out) {
  if (is_gfx7(info)) [[unlikely]] return DpmTimingStatus::NotGfx6;
  if (xclk_10khz == 0) [[unlikely]] return DpmTimingStatus::BadClock;
  const DpmTimingValues v = dpm_timing_values(xclk_10khz);
  // 1. BSP.
  access.write(g6::kCgBsp, v.dsp);
  // 2. GIT: CG_GICST only (CG_GIPOT kept).
  access.update(g6::kCgGit, g6::kCgGit_CgGicst.mask(), v.cg_git);
  // 3. TP: the 15 filter entries, then trend detection "auto".
  constexpr uint32_t ffct_mask = g6::kCgFfct0_Utc0.mask() | g6::kCgFfct0_Dtc0.mask();
  for (uint32_t entry = 0; entry < kDpmFfctCount; ++entry) access.update(g6::kCgFfct0 + 4 * entry, ffct_mask, dpm_ffct_value(entry));
  access.update(g6::kSclkPwrmgtCntl, g6::kSclkPwrmgtCntl_FirForceTrendSel.mask(), 0);
  // 4. TPP.
  access.write(g6::kCgTpc, v.cg_tpc);
  // 5. SSTP.
  access.write(g6::kCgSsp, v.cg_ssp);
  // 6. Display gap defaults (the VBI timer fields kept).
  constexpr uint32_t gap_mask = g6::kCgDisplayGapCntl_Disp1Gap.mask() | g6::kCgDisplayGapCntl_Disp2Gap.mask() |
                                g6::kCgDisplayGapCntl_Disp1GapMchg.mask() | g6::kCgDisplayGapCntl_Disp2GapMchg.mask();
  access.update(g6::kCgDisplayGapCntl, gap_mask, v.display_gap);
  // 7. Voltage change control.
  access.write(g6::kCgFtv, v.cg_ftv);
  // 8. Spread spectrum.
  if (engine_spread_spectrum) {
    access.update(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), g6::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
  }
  if (out) *out = v;
  return DpmTimingStatus::Ok;
}

DpmTimingStatus update_display_gap(AmdSiRegisterAccess& access, AmdSiSmc& smc, const ChipInfo& info, uint32_t active_crtcs) {
  if (is_gfx7(info)) [[unlikely]] return DpmTimingStatus::NotGfx6;
  const uint32_t crtcs = info.crtcs;
  const uint32_t all = crtcs >= 32 ? 0xFFFFFFFFu : (1u << crtcs) - 1;
  if ((active_crtcs & ~all) != 0) [[unlikely]] return DpmTimingStatus::BadCrtc;
  const uint32_t active = static_cast<uint32_t>(__builtin_popcount(active_crtcs));
  const uint32_t disp1 = active >= 1 ? kDisplayGapVblankOrWatermark : kDisplayGapIgnore;
  const uint32_t disp2 = active >= 2 ? kDisplayGapVblankOrWatermark : kDisplayGapIgnore;
  access.update(g6::kCgDisplayGapCntl, g6::kCgDisplayGapCntl_Disp1Gap.mask() | g6::kCgDisplayGapCntl_Disp2Gap.mask(),
                g6::kCgDisplayGapCntl_Disp1Gap.place(disp1) | g6::kCgDisplayGapCntl_Disp2Gap.place(disp2));
  if (active_crtcs != 0) {
    constexpr driver::RegisterField slow = g6::kDccgDispSlowSelectReg_DccgDisp1SlowSelect;
    const uint32_t current = slow.take(access.read(g6::kDccgDispSlowSelectReg));
    const bool current_active = current < 32 && ((active_crtcs >> current) & 1) != 0;
    if (!current_active) {
      const uint32_t first = static_cast<uint32_t>(__builtin_ctz(active_crtcs));   // active_crtcs != 0
      access.update(g6::kDccgDispSlowSelectReg, slow.mask(), slow.place(first));
    }
  }
  const SmcStatus sent = smc.send(active_crtcs != 0 ? kSmcMsgHasDisplay : kSmcMsgNoDisplay);
  if (sent != SmcStatus::Ok) [[unlikely]] return DpmTimingStatus::SmcFailed;
  return DpmTimingStatus::Ok;
}

DpmTimingStatus stop_dpm_timing(AmdSiRegisterAccess& access, const ChipInfo& info) {
  if (is_gfx7(info)) [[unlikely]] return DpmTimingStatus::NotGfx6;
  access.write(g6::kCgFtv, 0);
  return DpmTimingStatus::Ok;
}

}  // namespace hardware::amd_si
