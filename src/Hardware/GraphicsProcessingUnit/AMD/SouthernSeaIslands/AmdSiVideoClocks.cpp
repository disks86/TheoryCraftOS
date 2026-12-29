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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace g6 = hardware::amd_si::reg::gfx6;
namespace g7 = hardware::amd_si::reg::gfx7;

const char* video_clock_status_name(VideoClockStatus status) {
  switch (status) {
    case VideoClockStatus::Done: return "done";
    case VideoClockStatus::Bypassed: return "bypassed";
    case VideoClockStatus::NoEngine: return "no engine";
    case VideoClockStatus::BadReference: return "bad reference clock";
    case VideoClockStatus::NoDividers: return "no dividers";
    case VideoClockStatus::HandshakeTimeout: return "handshake timed out";
    case VideoClockStatus::NoClockDividers: return "no clock dividers";
    case VideoClockStatus::StatusTimeout: return "status timed out";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 13.2 divider search

uint32_t upll_post_divider(uint32_t vco, uint32_t target) {
  uint32_t div = vco / target;
  div = div < kUpllPostDivMin ? kUpllPostDivMin : div;
  // (div is at least 1 here: the search starts at a vco no lower than either target.)
  div += div != 0 && vco / div > target;
  div += div > kUpllPostDivEvenAbove && (div & 1) != 0;
  return div;
}

Optional<UpllDividers> search_upll_dividers(uint32_t first, uint32_t second, uint32_t reference) {
  if (reference == 0 || first == 0 || second == 0) [[unlikely]] return {};
  uint32_t vco_min = kUpllVcoMin;
  vco_min = first > vco_min ? first : vco_min;
  vco_min = second > vco_min ? second : vco_min;
  bool found = false;
  UpllDividers best;
  for (uint32_t vco = vco_min; vco <= kUpllVcoMax; vco += kUpllVcoStep) {
    const uint64_t fb_div = uint64_t{vco} * kUpllFbFactor / reference;
    if (fb_div > kUpllFbMask) break;   // higher vco values only make it larger
    const uint32_t first_div = upll_post_divider(vco, first);
    if (first_div > kUpllPostDivMax) break;
    const uint32_t second_div = upll_post_divider(vco, second);
    if (second_div > kUpllPostDivMax) break;
    // Both quotients are at or below their targets (the divider was raised until they were), so the shortfalls are not negative.
    const uint32_t score = (first - vco / first_div) + (second - vco / second_div);
    if (!found || score < best.score) {
      found = true;
      best.fb_div = static_cast<uint32_t>(fb_div) & kUpllFbMask;
      best.first_div = first_div;
      best.second_div = second_div;
      best.score = score;
      if (score == 0) break;
    }
  }
  if (!found) [[unlikely]] return {};
  return best;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS divider source

bool AmdSiAtomClockDividers::post_divider(uint32_t clock_10khz, uint32_t* divider) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  amd_atom::AtomPllRequest request;
  request.clock = amd_atom::AtomPllClock::Engine;
  request.clock_10khz = clock_10khz;
  request.gpu_clock_flag = 0;   // COMPUTE_GPUCLK_INPUT_FLAG_DEFAULT_GPUCLK
  amd_atom::AtomPllResult result;
  if (amd_atom::compute_pll(*interpreter_, image_, request, &result) != amd_atom::AtomError::None) [[unlikely]] return false;
  // crev 4 returns the divider in the clock dword; 6 and 7 in their own output byte (compute_pll fills post_div for both).
  *divider = result.crev == 4 ? result.clock_post_div : result.post_div;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6 PLLs

struct AmdSiVideoClocks::Pll {
  bool smc;   // the VCEPLL is in the SMC space
  bool vce;   // VCEPLL sequence: sleep on a zero clock, sleep set then cleared before the reset, no spare bit
  uint32_t func_cntl, cntl2, cntl3, cntl4, cntl5, spread;
  uint32_t bypass_source, pll_source;
};

// FUNC_CNTL fields: the same bits in both PLLs (13.2).
namespace {
constexpr uint32_t kReset = g6::kCgUpllFuncCntl_UpllResetMask;
constexpr uint32_t kSleep = g6::kCgUpllFuncCntl_UpllSleepMask;
constexpr uint32_t kBypass = g6::kCgUpllFuncCntl_UpllBypassEnMask;
constexpr uint32_t kRequest = g6::kCgUpllFuncCntl_UpllCtlreqMask;
constexpr uint32_t kVcoMode = g6::kCgUpllFuncCntl_UpllVcoModeMask;
constexpr uint32_t kRefDiv = g6::kCgUpllFuncCntl_UpllRefDivMask;
constexpr uint32_t kAcks = g6::kCgUpllFuncCntl_UpllCtlackMask | g6::kCgUpllFuncCntl_UpllCtlack2Mask;
constexpr uint32_t kPdivA = g6::kCgUpllFuncCntl2_UpllPdivAMask;
constexpr uint32_t kPdivB = g6::kCgUpllFuncCntl2_UpllPdivBMask;
constexpr uint32_t kPdivBShift = g6::kCgUpllFuncCntl2_UpllPdivBShift;
constexpr uint32_t kSourceA = g6::kCgUpllFuncCntl2_VclkSrcSelMask;
constexpr uint32_t kSourceAShift = g6::kCgUpllFuncCntl2_VclkSrcSelShift;
constexpr uint32_t kSourceB = g6::kCgUpllFuncCntl2_DclkSrcSelMask;
constexpr uint32_t kSourceBShift = g6::kCgUpllFuncCntl2_DclkSrcSelShift;
constexpr uint32_t kFbDiv = g6::kCgUpllFuncCntl3_UpllFbDivMask;
constexpr uint32_t kAntiMux = g6::kCgUpllFuncCntl5_ResetAntiMuxMask;   // RESET_ANTI_MUX bit 9 in both PLLs' FUNC_CNTL_5
constexpr uint32_t kSpread = g6::kCgUpllSpreadSpectrum_SsenMask;
static_assert(g6::kCgVcepllFuncCntl_VcepllResetMask == kReset && g6::kCgVcepllFuncCntl_VcepllSleepMask == kSleep &&
              g6::kCgVcepllFuncCntl_VcepllBypassEnMask == kBypass && g6::kCgVcepllFuncCntl_VcepllCtlreqMask == kRequest &&
              g6::kCgVcepllFuncCntl_VcepllVcoModeMask == kVcoMode && g6::kCgVcepllFuncCntl_VcepllRefDivMask == kRefDiv &&
              (g6::kCgVcepllFuncCntl_VcepllCtlackMask | g6::kCgVcepllFuncCntl_VcepllCtlack2Mask) == kAcks);
static_assert(g6::kCgVcepllFuncCntl2_VcepllPdivAMask == kPdivA && g6::kCgVcepllFuncCntl2_VcepllPdivBMask == kPdivB &&
              g6::kCgVcepllFuncCntl2_EvclkSrcSelMask == kSourceA && g6::kCgVcepllFuncCntl2_EcclkSrcSelMask == kSourceB &&
              g6::kCgVcepllFuncCntl3_VcepllFbDivMask == kFbDiv && g6::kCgVcepllSpreadSpectrum_VcepllSsenMask == kSpread);

constexpr uint32_t sources(uint32_t value) { return ((value << kSourceAShift) & kSourceA) | ((value << kSourceBShift) & kSourceB); }
}  // namespace

uint32_t AmdSiVideoClocks::pll_read(const Pll& pll, uint32_t reg) { return pll.smc ? access_.smc_read(reg) : access_.read(reg); }

void AmdSiVideoClocks::pll_update(const Pll& pll, uint32_t reg, uint32_t mask, uint32_t value) {
  if (pll.smc) {
    (void)access_.smc_update(reg, mask, value);
  } else {
    (void)access_.update(reg, mask, value);
  }
}

// 13.2 step 6: clear the request, wait 10 ms, set it, poll both acknowledge bits up to 100 times 10 ms apart, clear the request (also after a
// time-out).
bool AmdSiVideoClocks::handshake(const Pll& pll) {
  driver::ITimeSource& time = access_.time();
  pll_update(pll, pll.func_cntl, kRequest, 0);
  time.delay_us(kPllRequestSettleUs);
  pll_update(pll, pll.func_cntl, kRequest, kRequest);
  bool acknowledged = false;
  for (uint32_t i = 0; i < kPllAckPolls; ++i) {
    if ((pll_read(pll, pll.func_cntl) & kAcks) == kAcks) {
      acknowledged = true;
      break;
    }
    time.delay_us(kPllAckPollUs);
  }
  pll_update(pll, pll.func_cntl, kRequest, 0);
  return acknowledged;
}

VideoClockResult AmdSiVideoClocks::set_gfx6_pll(const Pll& pll, uint32_t first, uint32_t second) {
  VideoClockResult result;
  if (reference_10khz_ == 0) [[unlikely]] {
    result.status = VideoClockStatus::BadReference;
    return result;
  }
  driver::ITimeSource& time = access_.time();
  // Steps 1-2: both outputs on the bypass clock, bypass on.
  pll_update(pll, pll.cntl2, kSourceA | kSourceB, sources(pll.bypass_source));
  pll_update(pll, pll.func_cntl, kBypass, kBypass);
  // Step 3: a clock of 0 leaves the PLL in bypass (the VCEPLL also asleep).
  if (first == 0 || second == 0) {
    if (pll.vce) pll_update(pll, pll.func_cntl, kSleep, kSleep);
    result.status = VideoClockStatus::Bypassed;
    return result;
  }
  // Step 4.
  const Optional<UpllDividers> found = search_upll_dividers(first, second, reference_10khz_);
  if (!found.has_value()) [[unlikely]] {
    result.status = VideoClockStatus::NoDividers;
    return result;
  }
  const UpllDividers& d = *found;
  result.dividers = d;
  // Step 5.
  pll_update(pll, pll.cntl5, kAntiMux, 0);
  pll_update(pll, pll.func_cntl, kVcoMode, kVcoMode);
  if (pll.vce) pll_update(pll, pll.func_cntl, kSleep, kSleep);
  pll_update(pll, pll.func_cntl, kSleep, 0);
  pll_update(pll, pll.func_cntl, kReset, 0);
  time.delay_us(kPllResetSettleUs);
  // Step 6.
  if (!handshake(pll)) [[unlikely]] {
    result.status = VideoClockStatus::HandshakeTimeout;
    result.failed_register = pll.func_cntl;
    return result;
  }
  // Steps 7-11.
  pll_update(pll, pll.func_cntl, kReset, kReset);
  pll_update(pll, pll.spread, kSpread, 0);
  pll_update(pll, pll.cntl3, kFbDiv, d.fb_div);
  pll_update(pll, pll.func_cntl, kRefDiv, 0);
  if (!pll.vce) {
    const uint32_t spare = g6::kCgUpllFuncCntl4_UpllSpareIspare9;
    pll_update(pll, pll.cntl4, spare, d.fb_div >= kUpllSpareFbDivThreshold ? spare : 0);
  }
  pll_update(pll, pll.cntl2, kPdivA | kPdivB, (d.first_div & kPdivA) | ((d.second_div << kPdivBShift) & kPdivB));
  // Step 12.
  time.delay_us(kPllDividerSettleUs);
  pll_update(pll, pll.func_cntl, kReset, 0);
  time.delay_us(kPllDividerSettleUs);
  pll_update(pll, pll.func_cntl, kBypass, 0);
  // Step 13.
  if (!handshake(pll)) [[unlikely]] {
    result.status = VideoClockStatus::HandshakeTimeout;
    result.failed_register = pll.func_cntl;
    return result;
  }
  // Step 14.
  pll_update(pll, pll.cntl2, kSourceA | kSourceB, sources(pll.pll_source));
  time.delay_us(kPllOutputSettleUs);
  result.status = VideoClockStatus::Done;
  return result;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7 dividers

bool AmdSiVideoClocks::poll_status(uint32_t status) {
  for (uint32_t i = 0; i < kClockStatusPolls; ++i) {
    if ((access_.smc_read(status) & 1u) != 0) return true;   // the status bit is bit 0 of all three status registers
    access_.time().delay_us(kClockStatusPollUs);
  }
  return false;
}

VideoClockStatus AmdSiVideoClocks::set_gfx7_clock(uint32_t clock_10khz, uint32_t cntl, uint32_t status, bool poll_first, uint32_t* written,
                                                 uint32_t* failed_register) {
  uint32_t divider = 0;
  if (dividers_ == nullptr || !dividers_->post_divider(clock_10khz, &divider)) [[unlikely]] return VideoClockStatus::NoClockDividers;
  if (poll_first && !poll_status(status)) [[unlikely]] {
    *failed_register = status;
    return VideoClockStatus::StatusTimeout;
  }
  // The divider field and the direct-control enable (bit 8) are cleared, the divider written. CG_VCLK_CNTL has the layout of CG_DCLK_CNTL.
  const uint32_t field = g7::kCgDclkCntl_DclkDividerMask | (1u << g7::kCgDclkCntl_DclkDirCntlEn.shift);
  static_assert(g7::kCgEclkCntl_EclkDividerMask == g7::kCgDclkCntl_DclkDividerMask && g7::kCgEclkCntl_EclkDirCntlEn.shift == g7::kCgDclkCntl_DclkDirCntlEn.shift);
  (void)access_.smc_update(cntl, field, divider & g7::kCgDclkCntl_DclkDividerMask);
  *written = divider & g7::kCgDclkCntl_DclkDividerMask;
  if (!poll_status(status)) [[unlikely]] {
    *failed_register = status;
    return VideoClockStatus::StatusTimeout;
  }
  return VideoClockStatus::Done;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

VideoClockResult AmdSiVideoClocks::set_uvd_clocks(uint32_t vclk, uint32_t dclk) {
  VideoClockResult result;
  if (!has_uvd(info_)) [[unlikely]] {
    result.status = VideoClockStatus::NoEngine;
    return result;
  }
  if (info_.generation == Generation::Gfx6) {
    static constexpr Pll kUpll{false, false, g6::kCgUpllFuncCntl, g6::kCgUpllFuncCntl2, g6::kCgUpllFuncCntl3, g6::kCgUpllFuncCntl4, g6::kCgUpllFuncCntl5,
                               g6::kCgUpllSpreadSpectrum, kUpllSourceBypass, kUpllSourcePll};
    return set_gfx6_pll(kUpll, vclk, dclk);
  }
  result.status = set_gfx7_clock(vclk, g7::kCgVclkCntl, g7::kCgVclkStatus, false, &result.post_div[0], &result.failed_register);
  if (result.status != VideoClockStatus::Done) [[unlikely]] return result;
  result.status = set_gfx7_clock(dclk, g7::kCgDclkCntl, g7::kCgDclkStatus, false, &result.post_div[1], &result.failed_register);
  return result;
}

VideoClockResult AmdSiVideoClocks::set_vce_clocks(uint32_t evclk, uint32_t ecclk) {
  VideoClockResult result;
  if (!has_vce(info_)) [[unlikely]] {
    result.status = VideoClockStatus::NoEngine;
    return result;
  }
  if (info_.generation == Generation::Gfx6) {
    static constexpr Pll kVcepll{true, true, g6::kCgVcepllFuncCntl, g6::kCgVcepllFuncCntl2, g6::kCgVcepllFuncCntl3, g6::kCgVcepllFuncCntl4, g6::kCgVcepllFuncCntl5,
                                 g6::kCgVcepllSpreadSpectrum, kVcepllSourceBypass, kVcepllSourcePll};
    return set_gfx6_pll(kVcepll, evclk, ecclk);
  }
  result.status = set_gfx7_clock(ecclk, g7::kCgEclkCntl, g7::kCgEclkStatus, true, &result.post_div[0], &result.failed_register);
  return result;
}

}  // namespace hardware::amd_si
