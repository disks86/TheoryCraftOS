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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonClocks.hpp"

namespace hardware::amd_video {

namespace {

// CG_UPLL_FUNC_CNTL (and CG_VCEPLL_FUNC_CNTL) bits.
constexpr uint32_t kReset = 1u << 0, kSleep = 1u << 1, kBypassEn = 1u << 2, kCtlReq = 1u << 3;
constexpr uint32_t kRefDivMask = 0x3Fu << 16, kCtlAck = 1u << 30, kCtlAck2 = 1u << 31;
constexpr uint32_t kR600FbDivMask = 0xFFFu << 4, kR600RefClkSrcSel = 1u << 29;
// _2
constexpr uint32_t kPdivAMask = 0x7F, kPdivBMask = 0x7Fu << 8;
constexpr uint32_t kSrcSelMask = (0x1Fu << 20) | (0x1Fu << 25);
constexpr uint32_t src_sel(uint32_t v) { return (v << 20) | (v << 25); }
constexpr uint32_t kLengthsMask = 0xFFFF, kDivEn = 1u << 16, kDivEn2 = 1u << 17;
// _3, _4, _5, spread spectrum
constexpr uint32_t kFbDivMask = 0x01FFFFFF;
constexpr uint32_t kSpareIspare9 = 1u << 17, kResetAntiMux = 1u << 9, kSsen = 1u << 0;
constexpr uint32_t kIspare9Threshold = 307200;
constexpr uint32_t kSrcBypass = 1, kSrcPll = 2, kSrcVcePll = 16;
// Clock control of the AtomBIOS routines.
constexpr uint32_t kDirCntlEn = 1u << 8, kPostDivMask = 0x7F, kStatusBit = 1;

constexpr uint32_t kHandshakeSettleUs = 10'000, kPollReads = 100, kPollUs = 10'000;
constexpr uint32_t kResetSettleUs = 1000, kDividerSettleUs = 15'000, kSwitchSettleUs = 100'000;

// R600 / RV770 high and low lengths of one post divider, in a 4-bit field each.
constexpr uint32_t lengths(uint32_t div) { return (div / 2) | ((div / 2 + div % 2) << 4); }

}  // namespace

struct AmdVideoRadeonClocks::Pll {
  bool smc;
  uint32_t cntl, cntl2, cntl3, cntl4, cntl5, spread;
  bool has_cntl4, has_cntl5;
  uint32_t vco_mode;        // all VCO_MODE bits
  bool sleep_on_zero;       // park the PLL (SLEEP) when a clock is 0
  bool sleep_toggle;        // SLEEP = 1 then 0 (Evergreen, SI VCE); SI UVD only clears it
  uint32_t pll_select;      // the source select value of the PLL outputs
};

namespace {
constexpr AmdVideoRadeonClocks::Pll kEvergreenUpll{false, 0x718, 0x71C, 0x720, 0x854, 0, 0x79C, true, false, 1u << 9, true, true, kSrcPll};
constexpr AmdVideoRadeonClocks::Pll kSiUpll{false, 0x634, 0x638, 0x63C, 0x644, 0x648, 0x650, true, true, 3u << 9, false, false, kSrcPll};
constexpr AmdVideoRadeonClocks::Pll kSiVcePll{true,  0xC0030600, 0xC0030601, 0xC0030602, 0xC0030603, 0xC0030604, 0xC0030606,
                                              false, true,       3u << 9,    true,       true,       kSrcVcePll};
constexpr uint32_t kR600Cntl = 0x7E0, kR600Cntl2 = 0x7E4, kGfxMacroBypassCntl = 0x30C0, kUpllBypassCntl = 1u << 1;
constexpr uint32_t kRv770Cntl = 0x718, kRv770Cntl2 = 0x71C, kRv770Cntl3 = 0x720, kRv770FbStart = 0x50000;
constexpr uint32_t kSumoVclkCntl = 0x618, kSumoVclkStatus = 0x61C, kSumoDclkCntl = 0x610, kSumoDclkStatus = 0x614, kCgScratch1 = 0x820;
constexpr uint32_t kCikVclkCntl = 0xC05000A4, kCikVclkStatus = 0xC05000A8, kCikDclkCntl = 0xC050009C, kCikDclkStatus = 0xC05000A0;
constexpr uint32_t kCikEclkCntl = 0xC05000AC, kCikEclkStatus = 0xC05000B0, kArubaEclkCntl = 0x620, kArubaEclkStatus = 0x624;
}  // namespace

const char* clock_status_name(ClockStatus status) {
  switch (status) {
    case ClockStatus::Ok: return "ok";
    case ClockStatus::BadConfig: return "bad configuration";
    case ClockStatus::NoDividers: return "no dividers";
    case ClockStatus::HandshakeTimeout: return "PLL handshake timeout";
    case ClockStatus::StatusTimeout: return "clock status timeout";
    case ClockStatus::AtomRefused: return "AtomBIOS refused the divider";
    case ClockStatus::SmuRefused: return "SMU refused the message";
    case ClockStatus::RegisterFault: return "register fault";
  }
  return "?";
}

UpllParams upll_params_r600(uint32_t reference) { return UpllParams{50000, 160000, upll_r600_ref_div(reference) + 1, 0xFFF, 2, 30, UINT32_MAX}; }

bool upll_dividers(const UpllParams& p, uint32_t reference, uint32_t vclk, uint32_t dclk, UpllDividers* out) {
  if (vclk == 0 || dclk == 0 || reference == 0 || p.fb_factor == 0 || p.vco_min > p.vco_max || p.pd_max < p.pd_min) [[unlikely]] {
    return false;
  }
  uint32_t vco = p.vco_min;
  vco = vclk > vco ? vclk : vco;
  vco = dclk > vco ? dclk : vco;
  uint64_t best = UINT64_MAX;
  UpllDividers found;
  // The VCO steps by 1 MHz (100 x 10 kHz); a 64-bit counter cannot wrap at the 32-bit maximum.
  for (uint64_t v = vco; v <= p.vco_max; v += 100) {
    const uint64_t fb = v * p.fb_factor / reference;
    if (fb > p.fb_mask) break;
    const uint64_t targets[2] = {vclk, dclk};
    uint64_t divs[2] = {};
    bool too_big = false;
    for (uint32_t i = 0; i < 2; ++i) {
      uint64_t d = v / targets[i];
      d = d < p.pd_min ? p.pd_min : d;
      d += (d == 0) | (d != 0 && v / d > targets[i]);    // (a divider of 0 is never usable: v / 0)
      d += (d > p.pd_even) & (d & 1);
      divs[i] = d;
      too_big |= d > p.pd_max;
    }
    if (too_big) break;
    const uint64_t score = (vclk - v / divs[0]) + (dclk - v / divs[1]);
    if (score < best) {
      best = score;
      found = UpllDividers{static_cast<uint32_t>(fb), static_cast<uint32_t>(divs[0]), static_cast<uint32_t>(divs[1])};
      if (score == 0) break;
    }
  }
  if (best == UINT64_MAX) [[unlikely]] return false;
  *out = found;
  return true;
}

uint32_t AmdVideoRadeonClocks::rd(bool smc, uint32_t address) { return smc ? platform_.smc_read(address) : regs_.read_dword(address / 4); }
void AmdVideoRadeonClocks::wr(bool smc, uint32_t address, uint32_t value) {
  if (smc) {
    platform_.smc_write(address, value);
  } else {
    regs_.write_dword(address / 4, value);
  }
}
void AmdVideoRadeonClocks::upd(bool smc, uint32_t address, uint32_t mask, uint32_t value) {
  wr(smc, address, (rd(smc, address) & ~mask) | (value & mask));
}
ClockStatus AmdVideoRadeonClocks::done(ClockStatus status) const {
  return regs_.fault() ? ClockStatus::RegisterFault : status;
}

ClockStatus AmdVideoRadeonClocks::handshake(bool smc, uint32_t cntl) {
  upd(smc, cntl, kCtlReq, 0);
  time_.delay_us(kHandshakeSettleUs);
  upd(smc, cntl, kCtlReq, kCtlReq);
  bool acked = false;
  for (uint32_t i = 0; i < kPollReads && !acked; ++i) {
    const uint32_t value = rd(smc, cntl);
    if (regs_.fault()) [[unlikely]] break;
    // (all-ones is a device that is not answering, not an acknowledge)
    acked = value != 0xFFFFFFFFu && (value & (kCtlAck | kCtlAck2)) == (kCtlAck | kCtlAck2);
    if (!acked) time_.delay_us(kPollUs);
  }
  upd(smc, cntl, kCtlReq, 0);
  if (regs_.fault()) [[unlikely]] return ClockStatus::RegisterFault;
  return acked ? ClockStatus::Ok : ClockStatus::HandshakeTimeout;
}

bool AmdVideoRadeonClocks::wait_status(bool smc, uint32_t address) {
  for (uint32_t i = 0; i < kPollReads; ++i) {
    const uint32_t value = rd(smc, address);
    if (regs_.fault()) [[unlikely]] return false;
    if (value != 0xFFFFFFFFu && (value & kStatusBit) != 0) return true;
    time_.delay_us(kPollUs);
  }
  return false;
}

ClockStatus AmdVideoRadeonClocks::evergreen_pll(const Pll& pll, uint32_t a, uint32_t b, uint32_t reference) {
  const bool smc = pll.smc;
  upd(smc, pll.cntl2, kSrcSelMask, src_sel(kSrcBypass));                         // 1
  upd(smc, pll.cntl, kBypassEn, kBypassEn);
  if (a == 0 || b == 0) {                                                        // 2
    if (pll.sleep_on_zero) upd(smc, pll.cntl, kSleep, kSleep);
    return done(ClockStatus::Ok);
  }
  UpllDividers d;                                                                // 3
  if (!upll_dividers(kUpllParamsEvergreen, reference, a, b, &d) || d.fb_div > kFbDivMask) [[unlikely]] {
    return done(ClockStatus::NoDividers);
  }
  if (pll.has_cntl5) upd(smc, pll.cntl5, kResetAntiMux, 0);                      // 4
  upd(smc, pll.cntl, pll.vco_mode, pll.vco_mode);                                // 5
  if (pll.sleep_toggle) upd(smc, pll.cntl, kSleep, kSleep);
  upd(smc, pll.cntl, kSleep, 0);
  upd(smc, pll.cntl, kReset, 0);
  time_.delay_us(kResetSettleUs);
  ClockStatus status = handshake(smc, pll.cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(smc, pll.cntl, kReset, kReset);                                            // 6
  upd(smc, pll.spread, kSsen, 0);
  upd(smc, pll.cntl3, kFbDivMask, d.fb_div);
  upd(smc, pll.cntl, kRefDivMask, 0);
  if (pll.has_cntl4) upd(smc, pll.cntl4, kSpareIspare9, d.fb_div >= kIspare9Threshold ? kSpareIspare9 : 0);
  upd(smc, pll.cntl2, kPdivAMask | kPdivBMask, d.vclk_div | (d.dclk_div << 8));
  time_.delay_us(kDividerSettleUs);
  upd(smc, pll.cntl, kReset, 0);                                                 // 7
  time_.delay_us(kDividerSettleUs);
  upd(smc, pll.cntl, kBypassEn, 0);
  status = handshake(smc, pll.cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(smc, pll.cntl2, kSrcSelMask, src_sel(pll.pll_select));                     // 8
  time_.delay_us(kSwitchSettleUs);
  return done(ClockStatus::Ok);
}

ClockStatus AmdVideoRadeonClocks::rv770(const UvdClockRequest& q) {
  upd(false, kRv770Cntl2, kSrcSelMask, src_sel(kSrcBypass));
  upd(false, kRv770Cntl, kBypassEn, kBypassEn);
  if (q.vclk == 0 || q.dclk == 0) {
    upd(false, kRv770Cntl, kSleep, kSleep);
    return done(ClockStatus::Ok);
  }
  UpllDividers d;
  if (!upll_dividers(kUpllParamsRv770, q.reference, q.vclk, q.dclk, &d) || (d.fb_div | 1) > kFbDivMask) [[unlikely]] {
    return done(ClockStatus::NoDividers);
  }
  d.fb_div |= 1;
  d.vclk_div -= 1;   // (the minimum is 1, so never below 0)
  d.dclk_div -= 1;
  upd(false, kRv770Cntl3, kFbDivMask, kRv770FbStart);
  upd(false, kRv770Cntl, kReset | kSleep | kBypassEn, kBypassEn);
  upd(false, kRv770Cntl3, 1, 1);
  ClockStatus status = handshake(false, kRv770Cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(false, kRv770Cntl, kReset, kReset);
  upd(false, kRv770Cntl, kRefDivMask, 1u << 16);
  upd(false, kRv770Cntl2, kLengthsMask, lengths(d.vclk_div) | (lengths(d.dclk_div) << 8));
  upd(false, kRv770Cntl3, kFbDivMask, d.fb_div);
  time_.delay_us(kDividerSettleUs);
  upd(false, kRv770Cntl, kReset, 0);
  time_.delay_us(kDividerSettleUs);
  upd(false, kRv770Cntl, kBypassEn, 0);
  upd(false, kRv770Cntl3, 1, 0);
  status = handshake(false, kRv770Cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(false, kRv770Cntl2, kSrcSelMask, src_sel(kSrcPll));
  time_.delay_us(kSwitchSettleUs);
  return done(ClockStatus::Ok);
}

ClockStatus AmdVideoRadeonClocks::r600(const UvdClockRequest& q) {
  const bool rs780 = q.routine == UvdClockRoutine::Rs780;
  upd(false, kR600Cntl2, kSrcSelMask, src_sel(kSrcBypass));
  upd(false, kR600Cntl, kReset | kSleep | kBypassEn | kCtlReq, kBypassEn);
  if (rs780) upd(false, kGfxMacroBypassCntl, kUpllBypassCntl, kUpllBypassCntl);
  if (q.vclk == 0 || q.dclk == 0) {
    upd(false, kR600Cntl, kSleep, kSleep);
    return done(ClockStatus::Ok);
  }
  UpllDividers d;
  if (!upll_dividers(upll_params_r600(q.reference), q.reference, q.vclk, q.dclk, &d)) [[unlikely]] return done(ClockStatus::NoDividers);
  d.fb_div = q.fb_div_shift ? d.fb_div >> 1 : (d.fb_div | 1);   // (fb_div <= 0xFFF: | 1 stays inside the 12-bit field)
  ClockStatus status = handshake(false, kR600Cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(false, kR600Cntl, kReset, kReset);
  if (rs780) upd(false, kR600Cntl, kR600RefClkSrcSel, kR600RefClkSrcSel);
  upd(false, kR600Cntl, kR600FbDivMask | kRefDivMask, (d.fb_div << 4) | (upll_r600_ref_div(q.reference) << 16));
  upd(false, kR600Cntl2, kLengthsMask | kDivEn | kDivEn2, lengths(d.vclk_div) | (lengths(d.dclk_div) << 8) | kDivEn | kDivEn2);
  time_.delay_us(kDividerSettleUs);
  upd(false, kR600Cntl, kReset, 0);
  time_.delay_us(kDividerSettleUs);
  upd(false, kR600Cntl, kBypassEn, 0);
  if (rs780) upd(false, kGfxMacroBypassCntl, kUpllBypassCntl, 0);
  status = handshake(false, kR600Cntl);
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  upd(false, kR600Cntl2, kSrcSelMask, src_sel(kSrcPll));
  time_.delay_us(kSwitchSettleUs);
  return done(ClockStatus::Ok);
}

ClockStatus AmdVideoRadeonClocks::atom_clock(bool smc, AtomDividerMode mode, uint32_t clock, uint32_t cntl, uint32_t status_reg,
                                             bool wait_first) {
  uint32_t divider = 0;
  if (!platform_.atom_post_divider(mode, clock, &divider) || divider > kPostDivMask) [[unlikely]] return done(ClockStatus::AtomRefused);
  if (wait_first && !wait_status(smc, status_reg)) [[unlikely]] {
    return done(ClockStatus::StatusTimeout);
  }
  upd(smc, cntl, kPostDivMask | kDirCntlEn, divider);
  if (!wait_status(smc, status_reg)) [[unlikely]] return done(ClockStatus::StatusTimeout);
  return done(ClockStatus::Ok);
}

ClockStatus AmdVideoRadeonClocks::set_uvd_clocks(const UvdClockRequest& q) {
  regs_.clear_fault();
  if (q.fb_div_shift && q.routine != UvdClockRoutine::R600) [[unlikely]] return ClockStatus::BadConfig;
  const bool pll = q.routine != UvdClockRoutine::Sumo && q.routine != UvdClockRoutine::Cik;
  if (pll && q.reference == 0) [[unlikely]] return ClockStatus::BadConfig;
  switch (q.routine) {
    case UvdClockRoutine::R600:
    case UvdClockRoutine::Rs780: return r600(q);
    case UvdClockRoutine::Rv770: return rv770(q);
    case UvdClockRoutine::Evergreen: return evergreen_pll(kEvergreenUpll, q.vclk, q.dclk, q.reference);
    case UvdClockRoutine::Si: return evergreen_pll(kSiUpll, q.vclk, q.dclk, q.reference);
    case UvdClockRoutine::Sumo: {
      ClockStatus status = atom_clock(false, AtomDividerMode::EnginePll, q.vclk, kSumoVclkCntl, kSumoVclkStatus, false);
      if (status != ClockStatus::Ok) [[unlikely]] return status;
      status = atom_clock(false, AtomDividerMode::EnginePll, q.dclk, kSumoDclkCntl, kSumoDclkStatus, false);
      if (status != ClockStatus::Ok) [[unlikely]] return status;
      wr(false, kCgScratch1, ((q.vclk / 100) & 0xFFFF) | ((q.dclk / 100) << 16));
      return done(ClockStatus::Ok);
    }
    case UvdClockRoutine::Cik: {
      const ClockStatus status = atom_clock(true, AtomDividerMode::DefaultGpuClock, q.vclk, kCikVclkCntl, kCikVclkStatus, false);
      if (status != ClockStatus::Ok) [[unlikely]] return status;
      return atom_clock(true, AtomDividerMode::DefaultGpuClock, q.dclk, kCikDclkCntl, kCikDclkStatus, false);
    }
  }
  return ClockStatus::BadConfig;
}

ClockStatus AmdVideoRadeonClocks::set_si_vce_clocks(uint32_t evclk, uint32_t ecclk, uint32_t reference) {
  regs_.clear_fault();
  if (reference == 0) [[unlikely]] return ClockStatus::BadConfig;
  return evergreen_pll(kSiVcePll, evclk, ecclk, reference);
}

ClockStatus AmdVideoRadeonClocks::set_cik_vce_clocks(uint32_t ecclk) {
  regs_.clear_fault();
  return atom_clock(true, AtomDividerMode::DefaultGpuClock, ecclk, kCikEclkCntl, kCikEclkStatus, true);
}

ClockStatus AmdVideoRadeonClocks::set_aruba_vce_clocks(uint32_t ecclk) {
  regs_.clear_fault();
  return atom_clock(false, AtomDividerMode::EnginePll, ecclk, kArubaEclkCntl, kArubaEclkStatus, true);
}

VcePowerAction VceIdlePolicy::note_usage(uint64_t now_us) {
  const bool was_idle = idle_;
  idle_ = false;
  armed_ = true;
  deadline_ = now_us + kVceIdleTimeoutUs;
  if (!was_idle) return VcePowerAction::None;
  return dpm_ ? VcePowerAction::DpmEnable : VcePowerAction::ClocksOn;
}

VcePowerAction VceIdlePolicy::timer(uint64_t now_us, uint32_t outstanding_fences) {
  if (!armed_ || now_us < deadline_) return VcePowerAction::None;
  if (outstanding_fences != 0) {
    deadline_ = now_us + kVceIdleTimeoutUs;
    return VcePowerAction::None;
  }
  armed_ = false;
  idle_ = true;
  return dpm_ ? VcePowerAction::DpmDisable : VcePowerAction::ClocksOff;
}

ClockStatus kv_vce_power_gate(AmdVideoClockPlatform& platform, bool gate) {
  if (!platform.smu_message(gate ? kSmuVcePowerOff : kSmuVcePowerOn, false, 0)) [[unlikely]] return ClockStatus::SmuRefused;
  return ClockStatus::Ok;
}

ClockStatus kv_vce_dpm(AmdVideoClockPlatform& platform, bool enable, uint32_t enabled_level_mask) {
  if (!enable) {
    return platform.smu_message(kSmuVceDpmDisable, false, 0) ? ClockStatus::Ok : ClockStatus::SmuRefused;
  }
  if (enabled_level_mask == 0) [[unlikely]] return ClockStatus::BadConfig;
  if (!platform.smu_message(kSmuVceDpmSetEnabledMask, true, enabled_level_mask)) [[unlikely]] return ClockStatus::SmuRefused;
  if (!platform.smu_message(kSmuVceDpmEnable, false, 0)) [[unlikely]] return ClockStatus::SmuRefused;
  return ClockStatus::Ok;
}

}  // namespace hardware::amd_video
