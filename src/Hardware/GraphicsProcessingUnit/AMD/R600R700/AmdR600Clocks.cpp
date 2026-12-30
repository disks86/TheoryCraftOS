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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

uint32_t engine_reference_clock(AmdR600Mmio& mmio, uint32_t crystal) {
  if (!mmio.chip().r7xx()) return crystal;
  const uint32_t pins = mmio.read(r7::kCgClkpinCntl);
  if (pins == 0xFFFFFFFFu) [[unlikely]] return crystal;   // a device that does not answer: keep the BIOS value
  if (r7::kCgClkpinCntl_MuxTclkToXclk.take(pins) != 0) return kTclk10Khz;
  return r7::kCgClkpinCntl_XtalinDivide.take(pins) != 0 ? crystal / 4 : crystal;
}

bool uvd_clock_routine(const AmdR600Chip& chip, amd_video::UvdClockRoutine* out) {
  if (chip.uvd() == AmdR600Uvd::None) return false;
  amd_video::UvdClockRoutine routine = amd_video::UvdClockRoutine::R600;
  if (chip.is(Family::RV740)) {
    routine = amd_video::UvdClockRoutine::Evergreen;   // 15.5 / 16: RV740 uses the Evergreen routine
  } else if (chip.r7xx()) {
    routine = amd_video::UvdClockRoutine::Rv770;
  } else if (chip.is(Family::RS780) || chip.is(Family::RS880)) {
    routine = amd_video::UvdClockRoutine::Rs780;
  }
  *out = routine;
  return true;
}

bool uvd_fb_div_shift(const AmdR600Chip& chip) {
  return chip.at_least(Family::RV670) && !chip.at_least(Family::RS780);
}

AmdR600UvdClocks::AmdR600UvdClocks(AmdR600Mmio& mmio, uint32_t spll_reference)
    : mmio_(mmio), registers_(mmio.space()), clocks_(registers_, platform_, mmio.time()) {
  present_ = uvd_clock_routine(mmio.chip(), &request_.routine);
  request_.reference = spll_reference;
  request_.fb_div_shift = request_.routine == amd_video::UvdClockRoutine::R600 && uvd_fb_div_shift(mmio.chip());
}

amd_video::ClockStatus AmdR600UvdClocks::set(uint32_t vclk, uint32_t dclk) {
  if (!present_ || request_.reference == 0) [[unlikely]] return amd_video::ClockStatus::BadConfig;
  kernel::ScopedMutex guard(lock_);
  amd_video::UvdClockRequest request = request_;
  request.vclk = vclk;
  request.dclk = dclk;
  const amd_video::ClockStatus status = request.routine == amd_video::UvdClockRoutine::R600 ||
                                                request.routine == amd_video::UvdClockRoutine::Rs780
                                            ? r6xx(vclk, dclk)
                                            : clocks_.set_uvd_clocks(request);
  const bool ok = status == amd_video::ClockStatus::Ok;
  vclk_ = ok ? vclk : 0;
  dclk_ = ok ? dclk : 0;
  return status;
}

namespace {
namespace upll {
constexpr uint32_t kCntl = r6::kCgUpllFuncCntl, kCntl2 = r6::kCgUpllFuncCntl_2, kMacroBypass = r6::kGfxMacroBypassCntl;
constexpr uint32_t kReset = 1u << 0, kSleep = 1u << 1, kBypassEn = 1u << 2, kCtlReq = 1u << 3;
constexpr uint32_t kFbDivShift = 4, kFbDivMask = 0xFFFu << 4, kRefDivShift = 16, kRefDivMask = 0x3Fu << 16;
constexpr uint32_t kRefClkSrcSel = 1u << 29, kCtlAcks = (1u << 30) | (1u << 31);
constexpr uint32_t kLengthsMask = 0xFFFF, kDivEn = 1u << 16, kDivEn2 = 1u << 17;
constexpr uint32_t kSrcSelMask = (0x1Fu << 20) | (0x1Fu << 25);
constexpr uint32_t src_sel(uint32_t source) { return source << 20 | source << 25; }
constexpr uint32_t kMacroUpllBypass = r6::kGfxMacroBypassCntl_UpllBypassCntl.mask();
// 15.5 step 9: UPLL_SW_HILEN = divider >> 1, UPLL_SW_LOLEN = (divider >> 1) + (divider & 1), four bits each.
constexpr uint32_t lengths(uint32_t divider) { return ((divider >> 1) & 0xF) | ((((divider >> 1) + (divider & 1)) & 0xF) << 4); }
}  // namespace upll
}  // namespace

bool AmdR600UvdClocks::handshake() {
  // 15.5 step 7: request control, wait for both acknowledge bits, withdraw the request (also on a timeout). All-ones is a device that
  // does not answer, not an acknowledge.
  driver::ITimeSource& time = mmio_.time();
  (void)mmio_.update(upll::kCntl, upll::kCtlReq, 0);
  time.delay_us(kUpllHandshakeSettleUs);
  (void)mmio_.update(upll::kCntl, upll::kCtlReq, upll::kCtlReq);
  bool acknowledged = false;
  for (uint32_t i = 0; i < kUpllPolls && !acknowledged; ++i) {
    const uint32_t value = mmio_.read(upll::kCntl);
    acknowledged = value != 0xFFFFFFFFu && (value & upll::kCtlAcks) == upll::kCtlAcks;
    if (!acknowledged) time.delay_us(kUpllPollUs);
  }
  (void)mmio_.update(upll::kCntl, upll::kCtlReq, 0);
  return acknowledged;
}

amd_video::ClockStatus AmdR600UvdClocks::r6xx(uint32_t vclk, uint32_t dclk) {
  const AmdR600Chip& chip = mmio_.chip();
  const bool rs780 = chip.at_least(Family::RS780);
  driver::ITimeSource& time = mmio_.time();
  (void)mmio_.update(upll::kCntl2, upll::kSrcSelMask, upll::src_sel(1));                                     // 1
  (void)mmio_.update(upll::kCntl, upll::kReset | upll::kSleep | upll::kBypassEn | upll::kCtlReq, upll::kBypassEn);   // 2
  if (rs780) mmio_.set_bits(upll::kMacroBypass, upll::kMacroUpllBypass);                                    // 3
  if (vclk == 0 && dclk == 0) {                                                                              // 4
    mmio_.set_bits(upll::kCntl, upll::kSleep);
    return amd_video::ClockStatus::Ok;
  }
  amd_radeon::UpllParameters parameters;                                                                     // 5
  amd_radeon::UpllDividers dividers;
  if (!amd_radeon::upll_parameters(chip.radeon(), request_.reference, &parameters) ||
      !amd_radeon::upll_dividers(vclk, dclk, request_.reference, parameters, &dividers)) [[unlikely]] {
    return amd_video::ClockStatus::NoDividers;
  }
  const uint32_t feedback = request_.fb_div_shift ? dividers.feedback >> 1 : (dividers.feedback | 1);        // 6 (<= 0xFFF either way)
  if (!handshake()) [[unlikely]] return amd_video::ClockStatus::HandshakeTimeout;                           // 7
  mmio_.set_bits(upll::kCntl, upll::kReset);
  if (rs780) mmio_.set_bits(upll::kCntl, upll::kRefClkSrcSel);                                               // 8
  (void)mmio_.update(upll::kCntl, upll::kFbDivMask | upll::kRefDivMask,                                      // 9
                     (feedback << upll::kFbDivShift) | (parameters.reference_divider << upll::kRefDivShift));
  (void)mmio_.update(upll::kCntl2, upll::kLengthsMask | upll::kDivEn | upll::kDivEn2,
                     upll::lengths(dividers.vclk_divider) | (upll::lengths(dividers.dclk_divider) << 8) | upll::kDivEn | upll::kDivEn2);
  time.delay_us(kUpllDividerSettleUs);                                                                       // 10
  mmio_.clear_bits(upll::kCntl, upll::kReset);
  time.delay_us(kUpllDividerSettleUs);
  mmio_.clear_bits(upll::kCntl, upll::kBypassEn);
  if (rs780) mmio_.clear_bits(upll::kMacroBypass, upll::kMacroUpllBypass);
  if (!handshake()) [[unlikely]] return amd_video::ClockStatus::HandshakeTimeout;
  (void)mmio_.update(upll::kCntl2, upll::kSrcSelMask, upll::src_sel(2));
  time.delay_us(kUpllSwitchUs);
  return amd_video::ClockStatus::Ok;
}

UniquePointer<IAmdR600UvdClocks> make_uvd_clocks(AmdR600Mmio& mmio, allocators::IAllocator& allocator, uint32_t spll_reference) {
  return UniquePointer<IAmdR600UvdClocks>::make_as<AmdR600UvdClocks>(allocator, mmio, spll_reference);
}

}  // namespace hardware::amd_r600
