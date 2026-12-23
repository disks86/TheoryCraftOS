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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClockGating.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;
namespace sdma = reg::sdma;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kGfxFlags = kCgGfxMgcg | kCgGfxMgls | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxCpLs | kCgGfxRlcLs |
                               kCgGfxFgcg;
}  // namespace

uint32_t clock_gating_flags(const ChipInfo& chip, bool virtual_function) {
  return virtual_function && chip.chip == Chip::kNavi21 ? 0 : chip.cg_flags;
}
uint32_t power_gating_flags(const ChipInfo& chip, bool virtual_function) {
  return virtual_function && chip.chip == Chip::kNavi21 ? 0 : chip.pg_flags;
}

uint32_t mgcg_override_bits(uint32_t cg_flags) {
  uint32_t bits = gc::kRlcCgttMgcgOverride_GrbmCgttSclkOverride.mask() | gc::kRlcCgttMgcgOverride_RlcCgttSclkOverride.mask() |
                  gc::kRlcCgttMgcgOverride_GfxipMgcgOverride.mask() | gc::kRlcCgttMgcgOverride_GfxipMglsOverride.mask() |
                  gc::kRlcCgttMgcgOverride_EnableCgtsLegacy.mask();
  // The fine-grain override goes with the medium-grain bits only on a chip that has the FGCG feature (15.4).
  bits |= (cg_flags & kCgGfxFgcg) ? gc::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask() : 0;
  return bits;
}

uint32_t idle_interrupt_bits() {
  return gc::kCpIntCntlRing0_CntxBusyIntEnable.mask() | gc::kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
         gc::kCpIntCntlRing0_CmpBusyIntEnable.mask() | gc::kCpIntCntlRing0_GfxIdleIntEnable.mask();
}

bool AmdNavi2xClockGating::any_gfx() const { return (flags_ & kGfxFlags) != 0; }

void AmdNavi2xClockGating::change(const reg::Reg& r, uint32_t clear, uint32_t set) {
  const uint32_t old = gfx_.read(r);
  const uint32_t value = (old & ~clear) | set;
  if (value != old) gfx_.write(r, value);
}

void AmdNavi2xClockGating::fine_grain(bool enable) {
  if (!(flags_ & kCgGfxFgcg)) return;
  const uint32_t override_bit = gc::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask();
  const uint32_t gater_bit = gc::kRlcClkCntl_RlcSramClkGaterOverride.mask();
  change(gc::kRlcCgttMgcgOverride, override_bit, enable ? 0 : override_bit);
  change(gc::kRlcClkCntl, gater_bit, enable ? 0 : gater_bit);
}

void AmdNavi2xClockGating::medium_grain(bool enable) {
  if (!(flags_ & kCgGfxMgcg)) return;
  const uint32_t overrides = mgcg_override_bits(flags_);
  const uint32_t rlc_ls = gc::kRlcMemSlpCntl_RlcMemLsEn.mask();
  const uint32_t cp_ls = gc::kCpMemSlpCntl_CpMemLsEn.mask();
  if (enable) {
    {
      // Step 1: gating kept off in WD, VGT and IA, written with every instance selected.
      AmdNavi2xGfx::IndexSelection all(gfx_, AmdNavi2xGfx::kAll, AmdNavi2xGfx::kAll);
      gfx_.write(gc::kCgttWdClkCtrl, kCgttBlockGatingOff);
      gfx_.write(gc::kCgttVgtClkCtrl, kCgttBlockGatingOff);
      gfx_.write(gc::kCgttIaClkCtrl, kCgttBlockGatingOff);
    }
    change(gc::kRlcCgttMgcgOverride, overrides, 0);
    if (flags_ & kCgGfxMgls) {
      if (flags_ & kCgGfxRlcLs) change(gc::kRlcMemSlpCntl, 0, rlc_ls);
      if (flags_ & kCgGfxCpLs) change(gc::kCpMemSlpCntl, 0, cp_ls);
    }
    return;
  }
  change(gc::kRlcCgttMgcgOverride, 0, overrides);
  change(gc::kCpMemSlpCntl, cp_ls, 0);
  change(gc::kRlcMemSlpCntl, rlc_ls, 0);
}

void AmdNavi2xClockGating::coarse_grain_3d(bool enable) {
  if (!(flags_ & kCgGfx3dCgcg)) return;
  const bool ls = (flags_ & kCgGfx3dCgls) != 0;
  const uint32_t cgcg = gc::kRlcCgcgCglsCtrl3d_CgcgEn.mask(), cgls = gc::kRlcCgcgCglsCtrl3d_CglsEn.mask();
  if (!enable) {
    change(gc::kRlcCgcgCglsCtrl3d, cgcg | cgls, 0);
    return;
  }
  change(gc::kRlcCgttMgcgOverride, gc::kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask(), 0);
  uint32_t clear = gc::kRlcCgcgCglsCtrl3d_CgcgGfxIdleThreshold.mask() | cgls;
  uint32_t set = gc::kRlcCgcgCglsCtrl3d_CgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | cgcg;
  if (ls) {
    clear |= gc::kRlcCgcgCglsCtrl3d_CglsRepCompansatDelay.mask();
    set |= gc::kRlcCgcgCglsCtrl3d_CglsRepCompansatDelay.place(kCglsRepCompansatDelay) | cgls;
  }
  change(gc::kRlcCgcgCglsCtrl3d, clear, set);
}

void AmdNavi2xClockGating::coarse_grain(bool enable) {
  if (!(flags_ & kCgGfxCgcg)) return;
  const bool ls = (flags_ & kCgGfxCgls) != 0;
  const uint32_t cgcg = gc::kRlcCgcgCglsCtrl_CgcgEn.mask(), cgls = gc::kRlcCgcgCglsCtrl_CglsEn.mask();
  if (!enable) {
    change(gc::kRlcCgcgCglsCtrl, cgcg | cgls, 0);
    return;
  }
  // Step 1: the coarse-grain override, and the light-sleep override with light sleep.
  uint32_t override_bits = gc::kRlcCgttMgcgOverride_GfxipCgcgOverride.mask();
  override_bits |= ls ? gc::kRlcCgttMgcgOverride_GfxipCglsOverride.mask() : 0;
  change(gc::kRlcCgttMgcgOverride, override_bits, 0);
  // Step 2: the idle threshold and CGCG_EN; with light sleep the delay and CGLS_EN (without it CGLS_EN stays clear).
  uint32_t clear = gc::kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.mask() | cgls;
  uint32_t set = gc::kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | cgcg;
  if (ls) {
    clear |= gc::kRlcCgcgCglsCtrl_CglsRepCompansatDelay.mask();
    set |= gc::kRlcCgcgCglsCtrl_CglsRepCompansatDelay.place(kCglsRepCompansatDelay) | cgls;
  }
  change(gc::kRlcCgcgCglsCtrl, clear, set);
  // Step 3: the write-pointer poll of the graphics ring.
  change(gc::kCpRbWptrPollCntl, gc::kCpRbWptrPollCntl_PollFrequency.mask() | gc::kCpRbWptrPollCntl_IdlePollCount.mask(),
         gc::kCpRbWptrPollCntl_PollFrequency.place(kWptrPollFrequency) | gc::kCpRbWptrPollCntl_IdlePollCount.place(kWptrIdlePollCount));
}

void AmdNavi2xClockGating::idle_interrupts(bool enable) {
  const uint32_t bits = idle_interrupt_bits();
  change(gc::kCpIntCntlRing0, bits, enable ? bits : 0);
}

GfxStatus AmdNavi2xClockGating::set_gfx(bool enable) {
  if (!any_gfx()) return GfxStatus::kOk;
  AmdNavi2xGfx::SafeMode safe(gfx_, true);
  if (safe.status() != GfxStatus::kOk) [[unlikely]] return safe.status();
  if (enable) {
    fine_grain(true);
    medium_grain(true);
    coarse_grain_3d(true);
    coarse_grain(true);
  } else {
    coarse_grain(false);
    coarse_grain_3d(false);
    medium_grain(false);
    fine_grain(false);
  }
  idle_interrupts(enable);
  gfx_enabled_ = enable;
  return GfxStatus::kOk;
}

// --- SDMA ------------------------------------------------------------------------------------------------------------------------------

uint32_t sdma_clock_override_bits() {
  return sdma::kSdma0ClkCtrl_SoftOverride0.mask() | sdma::kSdma0ClkCtrl_SoftOverride1.mask() | sdma::kSdma0ClkCtrl_SoftOverride2.mask() |
         sdma::kSdma0ClkCtrl_SoftOverride3.mask() | sdma::kSdma0ClkCtrl_SoftOverride4.mask() | sdma::kSdma0ClkCtrl_SoftOverriderReg.mask();
}

SdmaGatingStatus AmdNavi2xSdmaGating::change_all(const reg::Reg& r, uint32_t clear, uint32_t set) {
  for (uint32_t instance = 0; instance < id_.sdma_instances; ++instance) {
    uint32_t word = 0;
    if (!sdma_register_word(id_, instance, r.index, &word)) [[unlikely]] return SdmaGatingStatus::kBadInstance;
    const uint32_t old = mmio_.read(word);
    if (old == kAllOnes) [[unlikely]] return SdmaGatingStatus::kDeviceLost;
    const uint32_t value = (old & ~clear) | set;
    if (value != old) mmio_.write(word, value);
  }
  return SdmaGatingStatus::kOk;
}

SdmaGatingStatus AmdNavi2xSdmaGating::set_clock_gating(bool enable) {
  const uint32_t bits = sdma_clock_override_bits();
  if (!enable) return change_all(sdma::kSdma0ClkCtrl, 0, bits);
  if (!(flags_ & kCgSdmaMgcg) || !sdma_mgcg_allowed(id_.sdma, firmware_)) return SdmaGatingStatus::kNotSupported;
  return change_all(sdma::kSdma0ClkCtrl, bits, 0);
}

SdmaGatingStatus AmdNavi2xSdmaGating::set_light_sleep(bool enable) {
  const uint32_t bit = sdma::kSdma0PowerCntl_MemPowerOverride.mask();
  if (!enable) return change_all(sdma::kSdma0PowerCntl, bit, 0);
  if (!(flags_ & kCgSdmaLs) || !sdma_ls_allowed(id_.sdma, firmware_)) return SdmaGatingStatus::kNotSupported;
  return change_all(sdma::kSdma0PowerCntl, 0, bit);
}

}  // namespace hardware::amd_navi2x
