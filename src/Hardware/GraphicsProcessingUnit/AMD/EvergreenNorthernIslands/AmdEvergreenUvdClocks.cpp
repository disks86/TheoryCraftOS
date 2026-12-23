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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;

constexpr uint32_t kFunc = eg::kCgUpllFuncCntl, kFunc2 = eg::kCgUpllFuncCntl2, kFunc3 = eg::kCgUpllFuncCntl3, kFunc4 = eg::kCgUpllFuncCntl4;
constexpr uint32_t kSourceMask = eg::kCgUpllFuncCntl2_VclkSrcSelMask | eg::kCgUpllFuncCntl2_DclkSrcSelMask;
constexpr uint32_t kVclkSrcShift = 20, kDclkSrcShift = 25;
constexpr uint32_t kPdivBShift = 8;

constexpr uint32_t sources(uint32_t select) { return (select << kVclkSrcShift) | (select << kDclkSrcShift); }

// Up to kStatusPolls reads of bit 0 of `status`, kStatusPollUs apart.
bool poll_status(AmdEvergreenHardware& hw, uint32_t status) {
  for (uint32_t i = 0; i < uvd_clock::kStatusPolls; ++i) {
    if ((hw.mmio.read32(status) & 1) != 0) return true;
    hw.time.delay_us(uvd_clock::kStatusPollUs);
  }
  return false;
}

// The divider field (bits 6:0) of a CG_xCLK_CNTL register with its direct-control bit (8) cleared.
void write_divider(AmdEvergreenHardware& hw, uint32_t control, uint32_t divider) {
  constexpr uint32_t kDivider = eg::kCgDclkCntl_DclkDividerMask, kDirect = eg::kCgDclkCntl_DclkDirCntlEn.mask();
  const uint32_t old = hw.mmio.read32(control);
  hw.mmio.write32(control, (old & ~(kDivider | kDirect)) | (divider & kDivider));
}

}  // namespace

bool AmdEvergreenAtomEnginePll::engine_post_divider(uint32_t clock_10khz, uint32_t* divider) {
  using amd_radeon::AtomCall;
  uint8_t frev = 0, crev = 0;
  if (clock_10khz > 0xFFFFFF) [[unlikely]] {
    last_ = AtomCall::BadArgument;
    return false;
  }
  if (!runner_.table_revision(amd_radeon::atom::cmd::kComputeMemoryEnginePLL, &frev, &crev)) [[unlikely]] {
    last_ = AtomCall::NoTable;
    return false;
  }
  uint32_t size = 0, post_offset = 0, clock = 0;
  if (crev == 2 || crev == 3 || crev == 5) {
    size = 8, post_offset = 5, clock = (uvd_clock::kComputeEnginePllParam << 24) | clock_10khz;
  } else if (crev == 4) {
    size = 4, post_offset = 3, clock = clock_10khz;
  } else [[unlikely]] {
    last_ = AtomCall::UnknownRevision;
    return false;
  }
  amd_radeon::AtomArgs args(size);
  args.put32(0, clock);
  last_ = runner_.run(amd_radeon::atom::cmd::kComputeMemoryEnginePLL, args);
  if (last_ != AtomCall::Ok) [[unlikely]] return false;
  *divider = args.get8(post_offset);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 13.1: the discrete UPLL.

bool AmdEvergreenUpll::finish(UpllResult result) {
  last_ = result;
  return result == UpllResult::Ok || result == UpllResult::Asleep;
}

bool AmdEvergreenUpll::set_uvd_clocks(uint32_t vclk, uint32_t dclk) {
  amd_radeon::AmdRadeonRegisterAccess& access = hw_.windows;
  driver::ITimeSource& time = hw_.time;
  // Step 1: both clocks from the bypass clock, the PLL bypassed.
  (void)access.update(kFunc2, kSourceMask, sources(uvd_clock::kSourceBypass));
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllBypassEnMask, eg::kCgUpllFuncCntl_UpllBypassEnMask);
  // Step 2.
  if (vclk == 0 || dclk == 0) {
    (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllSleepMask, eg::kCgUpllFuncCntl_UpllSleepMask);
    return finish(UpllResult::Asleep);
  }
  // Step 3.
  if (reference_ == 0) [[unlikely]] return finish(UpllResult::NoReference);
  amd_radeon::UpllParameters parameters;
  amd_radeon::UpllDividers dividers;
  if (!amd_radeon::upll_parameters(hw_.chip.radeon(), reference_, &parameters) ||
      !amd_radeon::upll_dividers(vclk, dclk, reference_, parameters, &dividers)) [[unlikely]] {
    return finish(UpllResult::NoDividers);
  }
  dividers_ = dividers;
  // Step 4: VCO mode, sleep toggled, reset released, the handshake.
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllVcoModeMask, eg::kCgUpllFuncCntl_UpllVcoModeMask);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllSleepMask, eg::kCgUpllFuncCntl_UpllSleepMask);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllSleepMask, 0);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllResetMask, 0);
  time.delay_us(uvd_clock::kUpllResetWaitUs);
  if (!amd_radeon::upll_control_request(access, kFunc)) [[unlikely]] return finish(UpllResult::NoAcknowledge);
  // Step 5: reset, spread spectrum off, the dividers.
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllResetMask, eg::kCgUpllFuncCntl_UpllResetMask);
  (void)access.update(eg::kCgUpllSpreadSpectrum, eg::kCgUpllSpreadSpectrum_SsenMask, 0);
  (void)access.update(kFunc3, eg::kCgUpllFuncCntl3_UpllFbDivMask, dividers.feedback & eg::kCgUpllFuncCntl3_UpllFbDivMask);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllRefDivMask, 0);
  const uint32_t spare = dividers.feedback >= uvd_clock::kIspare9Threshold ? eg::kCgUpllFuncCntl4_UpllSpareIspare9 : 0;
  (void)access.update(kFunc4, eg::kCgUpllFuncCntl4_UpllSpareIspare9, spare);
  (void)access.update(kFunc2, eg::kCgUpllFuncCntl2_UpllPdivAMask | eg::kCgUpllFuncCntl2_UpllPdivBMask,
                      (dividers.vclk_divider & eg::kCgUpllFuncCntl2_UpllPdivAMask) |
                          ((dividers.dclk_divider << kPdivBShift) & eg::kCgUpllFuncCntl2_UpllPdivBMask));
  // Step 6: settle, out of reset, settle, out of bypass, the handshake, both clocks from the PLL.
  time.delay_us(uvd_clock::kUpllSettleUs);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllResetMask, 0);
  time.delay_us(uvd_clock::kUpllSettleUs);
  (void)access.update(kFunc, eg::kCgUpllFuncCntl_UpllBypassEnMask, 0);
  if (!amd_radeon::upll_control_request(access, kFunc)) [[unlikely]] return finish(UpllResult::NoAcknowledge);
  (void)access.update(kFunc2, kSourceMask, sources(uvd_clock::kSourcePll));
  time.delay_us(uvd_clock::kUpllSwitchUs);
  return finish(UpllResult::Ok);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 13.1: the IGP clocks.

bool AmdEvergreenIgpUvdClocks::set_clock(uint32_t clock, uint32_t control, uint32_t status) {
  uint32_t divider = 0;
  if (!pll_.engine_post_divider(clock, &divider)) [[unlikely]] return false;
  write_divider(hw_, control, divider);
  return poll_status(hw_, status);
}

bool AmdEvergreenIgpUvdClocks::set_uvd_clocks(uint32_t vclk, uint32_t dclk) {
  uint32_t scratch = hw_.mmio.read32(eg::kCgScratch1);
  bool ok = set_clock(vclk, eg::kCgVclkCntl, eg::kCgVclkStatus);
  if (ok) {
    scratch = (scratch & 0xFFFF0000u) | ((vclk / 100) & 0xFFFF);   // MHz
    ok = set_clock(dclk, eg::kCgDclkCntl, eg::kCgDclkStatus);
    if (ok) scratch = (scratch & 0x0000FFFFu) | (((dclk / 100) & 0xFFFF) << 16);
  }
  hw_.mmio.write32(eg::kCgScratch1, scratch);
  return ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 13.2.

bool set_vce_clocks(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll, uint32_t evclk, uint32_t ecclk) {
  (void)evclk;   // 13.2: only ECCLK is programmed
  if (!hw.chip.has_vce()) [[unlikely]] return false;
  uint32_t divider = 0;
  if (!pll.engine_post_divider(ecclk, &divider)) [[unlikely]] return false;
  if (!poll_status(hw, ni::kCgEclkStatus)) [[unlikely]] return false;
  write_divider(hw, ni::kCgEclkCntl, divider);
  return poll_status(hw, ni::kCgEclkStatus);
}

}  // namespace hardware::amd_evergreen
