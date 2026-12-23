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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Clock.hpp"

namespace hardware::vc4_display {

using namespace rp1reg;

namespace {

constexpr uint32_t kFractionMask = 0xffffff;
constexpr uint32_t kResetPwr = 0x3f, kResetFbdivInt = 20;
constexpr uint32_t kMinSecondary = 8, kMaxSecondary = 19;

const ClockChannel& channel(Clock clock) {
  const uint32_t index = static_cast<uint32_t>(clock);
  return kClocks[index < kClockCount ? index : 0];
}

uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

}  // namespace

const char* rp1_clock_status_name(Rp1ClockStatus status) {
  switch (status) {
    case Rp1ClockStatus::Ok: return "ok";
    case Rp1ClockStatus::BadRate: return "rate out of range";
    case Rp1ClockStatus::NoLock: return "PLL did not lock";
    case Rp1ClockStatus::NotASource: return "not a source of that clock";
    case Rp1ClockStatus::NoSecondary: return "no secondary output";
  }
  return "?";
}

Rp1Feedback rp1_feedback(uint64_t vco_hz) {
  // vco_hz < 2^32 (checked by the caller), so the shifted value and the rounding term stay below 2^64.
  uint64_t ratio = ((vco_hz << 32) + kXoscHz / 2) / kXoscHz;
  ratio += uint64_t{1} << 7;
  return {static_cast<uint32_t>(ratio >> 32), static_cast<uint32_t>(ratio >> 8) & kFractionMask};
}

uint64_t rp1_vco_of(uint32_t integer, uint32_t fraction) {
  const uint64_t whole = kXoscHz * integer;   // < 2^58
  return whole + ((kXoscHz * (fraction & kFractionMask) + (uint64_t{1} << 23)) >> 24);
}

Rp1PrimaryDivider rp1_primary_divider(uint64_t vco_hz, uint64_t target_hz) {
  Rp1PrimaryDivider best{1, 1, vco_hz};
  uint64_t best_distance = distance(vco_hz, target_hz);
  for (uint8_t div1 = 1; div1 <= 7; ++div1) {
    for (uint8_t div2 = 1; div2 <= div1; ++div2) {
      const uint64_t divider = uint64_t{div1} * div2;
      const uint64_t rate = (vco_hz + divider / 2) / divider;
      const uint64_t d = distance(rate, target_hz);
      if (d < best_distance) {
        best = {div1, div2, rate};
        best_distance = d;
      }
      if (best_distance == 0) return best;
    }
  }
  return best;
}

uint32_t rp1_secondary_divider(uint64_t vco_hz, uint64_t target_hz) {
  if (target_hz == 0) [[unlikely]] return kMaxSecondary;
  const uint64_t divider = vco_hz / target_hz + (vco_hz % target_hz != 0);
  return static_cast<uint32_t>(divider < kMinSecondary ? kMinSecondary : divider > kMaxSecondary ? kMaxSecondary : divider);
}

uint64_t rp1_channel_divider(uint64_t parent_hz, uint64_t rate_hz, bool has_fraction) {
  if (rate_hz == 0) [[unlikely]] return kRp1MaxDivider;
  // parent_hz is a few GHz at most: parent * 65536 stays far below 2^64.
  const uint64_t divider = has_fraction ? ((parent_hz << 16) + rate_hz / 2) / rate_hz : ((parent_hz + rate_hz / 2) / rate_hz) << 16;
  return divider < kRp1MinDivider ? kRp1MinDivider : divider > kRp1MaxDivider ? kRp1MaxDivider : divider;
}

uint64_t rp1_channel_rate(uint64_t parent_hz, uint64_t divider) {
  if (divider == 0) [[unlikely]] return 0;
  return (parent_hz << 16) / divider;
}

Rp1ClockStatus Rp1ClockGenerator::set_pll_core(Rp1Pll pll, uint64_t vco_hz) {
  if (vco_hz < kRp1MinVcoHz || vco_hz > kRp1MaxVcoHz) [[unlikely]] return Rp1ClockStatus::BadRate;
  const uint32_t b = base(pll);
  const Rp1Feedback feedback = rp1_feedback(vco_hz);
  if (!kPllCsLock.take(regs_.read32(b + kPllCs))) {
    // Power up from an unlocked state: a known starting point first.
    regs_.write32(b + kPllPwr, kResetPwr);
    regs_.write32(b + kPllFbdivInt, kResetFbdivInt);
    regs_.write32(b + kPllFbdivFrac, 0);
    regs_.write32(b + kPllCs, 1);
  }
  regs_.write32(b + kPllFbdivInt, 0);
  regs_.write32(b + kPllFbdivFrac, 0);
  regs_.write32(b + kPllPwr, feedback.fraction != 0 ? 0 : kPllPwrDsmpd.mask());
  regs_.write32(b + kPllFbdivInt, feedback.integer);
  regs_.write32(b + kPllFbdivFrac, feedback.fraction);
  regs_.set_bits32(b + kPllCs, 1);   // REFDIV = 1
  if (!regs_.poll32(b + kPllCs, kPllCsLock.mask(), kPllCsLock.mask(), time_, kRp1LockTimeoutUs, 50)) [[unlikely]]
    return Rp1ClockStatus::NoLock;
  return Rp1ClockStatus::Ok;
}

uint64_t Rp1ClockGenerator::pll_core_rate(Rp1Pll pll) {
  const uint32_t b = base(pll);
  return rp1_vco_of(regs_.read32(b + kPllFbdivInt), regs_.read32(b + kPllFbdivFrac));
}

Rp1ClockStatus Rp1ClockGenerator::set_pll_primary(Rp1Pll pll, uint64_t hz, uint64_t* actual) {
  if (hz == 0) [[unlikely]] return Rp1ClockStatus::BadRate;
  const Rp1PrimaryDivider divider = rp1_primary_divider(pll_core_rate(pll), hz);
  regs_.update32(base(pll) + kPllPrim, kPllPrimDiv1.mask() | kPllPrimDiv2.mask(), kPllPrimDiv1.place(divider.div1) | kPllPrimDiv2.place(divider.div2));
  if (actual) *actual = divider.rate;
  return Rp1ClockStatus::Ok;
}

uint64_t Rp1ClockGenerator::pll_primary_rate(Rp1Pll pll) {
  const uint32_t prim = regs_.read32(base(pll) + kPllPrim);
  const uint32_t div1 = kPllPrimDiv1.take(prim), div2 = kPllPrimDiv2.take(prim);
  if (div1 == 0 || div2 == 0) [[unlikely]] return 0;   // not a valid setting (each is 1..7)
  const uint64_t divider = uint64_t{div1} * div2;
  return (pll_core_rate(pll) + divider / 2) / divider;
}

Rp1ClockStatus Rp1ClockGenerator::set_pll_secondary(Rp1Pll pll, uint64_t hz, uint64_t* actual) {
  if (hz == 0) [[unlikely]] return Rp1ClockStatus::BadRate;
  const uint32_t sec = base(pll) + kPllSec;
  if (!kPllSecImpl.take(regs_.read32(sec))) [[unlikely]] return Rp1ClockStatus::NoSecondary;
  const uint64_t vco = pll_core_rate(pll);
  const uint32_t divider = rp1_secondary_divider(vco, hz);
  regs_.update32(sec, kPllSecDiv.mask() | kPllSecRst.mask(), kPllSecDiv.place(divider) | kPllSecRst.mask());
  time_.delay_us(1);   // about ten VCO cycles in reset
  regs_.update32(sec, kPllSecRst.mask(), 0);
  if (actual) *actual = vco / divider;
  return Rp1ClockStatus::Ok;
}

uint64_t Rp1ClockGenerator::pll_secondary_rate(Rp1Pll pll) {
  const uint32_t code = kPllSecDiv.take(regs_.read32(base(pll) + kPllSec));
  const uint32_t divider = code >= kMinSecondary && code <= kMaxSecondary ? code : kMaxSecondary;   // other codes act as 19
  return pll_core_rate(pll) / divider;
}

uint64_t Rp1ClockGenerator::source_rate(ClockSource source, uint64_t dsi_byte_clock_hz) {
  switch (source) {
    case ClockSource::PllSysPriPh: return kRp1PllSysPriPhHz;
    case ClockSource::PllSys: return kRp1PllSysHz;
    case ClockSource::PllVideoSec: return pll_secondary_rate(Rp1Pll::Video);
    case ClockSource::PllVideo: return pll_primary_rate(Rp1Pll::Video);
    case ClockSource::DsiByteClock: return dsi_byte_clock_hz;
    case ClockSource::Xosc: return kXoscHz;
  }
  return 0;
}

Rp1ClockStatus Rp1ClockGenerator::set_rate(Clock clock, ClockSource source, uint64_t parent_hz, uint64_t hz, uint64_t* actual) {
  const ClockChannel& c = channel(clock);
  const int8_t code = c.auxsrc[static_cast<uint32_t>(source)];
  if (code < 0) [[unlikely]] return Rp1ClockStatus::NotASource;
  if (hz == 0 || parent_hz == 0 || (c.max_hz != 0 && hz > c.max_hz)) [[unlikely]] return Rp1ClockStatus::BadRate;
  const bool has_fraction = c.div_frac != 0;
  const uint64_t divider = rp1_channel_divider(parent_hz, hz, has_fraction);
  regs_.update32(c.ctrl, kClkCtrlAuxsrc.mask(), kClkCtrlAuxsrc.place(static_cast<uint32_t>(code)));
  regs_.write32(c.div_int, static_cast<uint32_t>(divider >> 16));
  if (has_fraction) regs_.write32(c.div_frac, static_cast<uint32_t>(divider & 0xffff) << 16);
  if (actual) *actual = rp1_channel_rate(parent_hz, divider);
  return Rp1ClockStatus::Ok;
}

void Rp1ClockGenerator::enable(Clock clock) { regs_.set_bits32(channel(clock).ctrl, kClkCtrlEnable.mask()); }
void Rp1ClockGenerator::disable(Clock clock) { regs_.clear_bits32(channel(clock).ctrl, kClkCtrlEnable.mask()); }
bool Rp1ClockGenerator::enabled(Clock clock) { return kClkCtrlEnable.take(regs_.read32(channel(clock).ctrl)) != 0; }
uint32_t Rp1ClockGenerator::selected(Clock clock) { return regs_.read32(channel(clock).sel); }

}  // namespace hardware::vc4_display
