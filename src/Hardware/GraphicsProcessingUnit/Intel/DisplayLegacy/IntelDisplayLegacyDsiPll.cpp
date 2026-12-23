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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t div_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }
constexpr uint64_t div_round(uint64_t value, uint64_t divisor) { return (value + divisor / 2) / divisor; }

// Step 5: the LFSR codes of M = 62 to 100, generated from the document's table.
using dsi_tables::kLfsr;
using dsi_tables::kLfsrFirstM;
constexpr uint32_t kLfsrCount = sizeof(kLfsr) / sizeof(kLfsr[0]);

struct DsiPllRange {
  uint32_t reference_khz, n, m_min, m_max;
};
// Step 2.
constexpr DsiPllRange kValleyview{25000, 1, 62, 92};
constexpr DsiPllRange kCherryview{100000, 4, 70, 96};
constexpr uint32_t kPMin = 2, kPMax = 6;
constexpr uint32_t kDsiClockMinKhz = 300000, kDsiClockMaxKhz = 1150000;

Optional<DsiPllRange> range_of(Platform platform) {
  if (platform == Platform::Valleyview) return kValleyview;
  if (platform == Platform::Cherryview) return kCherryview;
  return {};
}

}  // namespace

Optional<DsiLinkClock> dsi_link_clock(const DsiLinkClockInput& input, DsiClockCheck* why) {
  auto fail = [why](DsiClockCheck check) -> Optional<DsiLinkClock> {
    if (why) *why = check;
    return {};
  };
  const uint32_t bpp = dsi_bits_per_pixel(input.format);
  if (bpp == 0) [[unlikely]] return fail(DsiClockCheck::BadFormat);
  if (input.lanes < 1 || input.lanes > 4) [[unlikely]] return fail(DsiClockCheck::BadLanes);
  if (input.mode.clock_khz == 0) [[unlikely]] return fail(DsiClockCheck::ClockZero);

  uint64_t pclk = input.mode.clock_khz;
  if (input.dual_link != DsiDualLink::None) {
    pclk /= 2;
    if (input.dual_link == DsiDualLink::FrontBack) pclk += div_up(uint64_t{input.mode.vtotal} * input.pixel_overlap * 60, 1000);
  }
  DsiLinkClock out;
  uint64_t bit_rate = pclk * bpp / input.lanes;
  if (!input.command_mode && input.video_mode == DsiVideoMode::Burst) {
    uint64_t target = input.target_burst_khz;
    if (target < bit_rate) {
      // A target just under the bit rate (within the fuzzy clock check) is taken as the bit rate; anything lower is refused.
      if (bit_rate > 0xFFFFFFFFu || !fuzzy_clock_match(static_cast<uint32_t>(target), static_cast<uint32_t>(bit_rate))) [[unlikely]] {
        return fail(DsiClockCheck::BurstBelowBitRate);
      }
      target = bit_rate;
    }
    if (bit_rate == 0) [[unlikely]] return fail(DsiClockCheck::ClockZero);
    out.burst_ratio = static_cast<uint32_t>(div_up(target * 100, bit_rate));
    pclk = div_up(pclk * out.burst_ratio, 100);
    bit_rate = pclk * bpp / input.lanes;
  }
  if (pclk == 0 || pclk > 0xFFFFFFFFu || bit_rate > 0xFFFFFFFFu) [[unlikely]] return fail(DsiClockCheck::ClockZero);
  out.pclk_khz = static_cast<uint32_t>(pclk);
  out.bit_rate_khz = static_cast<uint32_t>(bit_rate);
  if (why) *why = DsiClockCheck::Ok;
  return out;
}

uint16_t dsi_pll_lfsr(uint32_t m) {
  const uint32_t index = m - kLfsrFirstM;   // wraps for m < 62 and fails the bound below
  return index < kLfsrCount ? kLfsr[index] : 0;
}

uint32_t dsi_pll_m_from_lfsr(uint16_t code) {
  for (uint32_t i = 0; i < kLfsrCount; ++i) {
    if (kLfsr[i] == code) return kLfsrFirstM + i;
  }
  return 0;
}

uint32_t dsi_pixel_clock_from_dsi_clock(uint32_t dsi_clock_khz, DsiPixelFormat format, uint8_t lanes) {
  const uint32_t bpp = dsi_bits_per_pixel(format);
  if (bpp == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(div_round(uint64_t{dsi_clock_khz} * lanes, bpp));
}

Optional<DsiPllPlan> plan_dsi_pll(Platform platform, uint32_t pclk_khz, DsiPixelFormat format, uint8_t lanes, uint8_t ports, bool dual_link,
                                  DsiClockCheck* why) {
  auto fail = [why](DsiClockCheck check) -> Optional<DsiPllPlan> {
    if (why) *why = check;
    return {};
  };
  const Optional<DsiPllRange> range = range_of(platform);
  if (!range.has_value()) [[unlikely]] return fail(DsiClockCheck::WrongPlatform);
  const uint32_t bpp = dsi_bits_per_pixel(format);
  if (bpp == 0) [[unlikely]] return fail(DsiClockCheck::BadFormat);
  if (lanes < 1 || lanes > 4) [[unlikely]] return fail(DsiClockCheck::BadLanes);
  if ((ports & (kDsiPortA | kDsiPortC)) == 0 || (ports & ~(kDsiPortA | kDsiPortC)) != 0) [[unlikely]] return fail(DsiClockCheck::BadLanes);

  // Step 1.
  const uint64_t target = div_round(uint64_t{pclk_khz} * bpp, lanes);
  if (target < kDsiClockMinKhz || target > kDsiClockMaxKhz) [[unlikely]] return fail(DsiClockCheck::DsiClockOutOfRange);

  // Step 3: M outer, P inner, the first smallest error wins, an exact match ends the search.
  const DsiPllRange& r = range.value();
  DsiPllDividers best;
  uint64_t best_error = ~uint64_t{0};
  for (uint32_t m = r.m_min; m <= r.m_max && best_error != 0; ++m) {
    for (uint32_t p = kPMin; p <= kPMax; ++p) {
      const uint64_t clock = uint64_t{m} * r.reference_khz / (uint64_t{p} * r.n);
      const uint64_t error = clock > target ? clock - target : target - clock;
      if (error < best_error) {
        best_error = error;
        best = DsiPllDividers{m, p, r.n, r.reference_khz, static_cast<uint32_t>(clock)};
        if (error == 0) break;
      }
    }
  }
  const uint16_t code = dsi_pll_lfsr(best.m);
  if (best.m == 0 || code == 0) [[unlikely]] return fail(DsiClockCheck::NoDividers);

  DsiPllPlan plan;
  plan.dividers = best;
  // Step 4: the one-hot P1 post divider in bits 25:17, the clock gates of the ports used, the VCO enable.
  plan.control = (1u << (17 + best.p - 2)) | sb::kDsiPllVcoEn;
  if (ports & kDsiPortA) plan.control |= sb::kDsiPllClkGateDsi0Dsipll;
  if (ports & kDsiPortC) plan.control |= sb::kDsiPllClkGateDsi1Dsipll;
  // Step 5: log2(N) in bits 17:16, the LFSR code of M in bits 8:0.
  const uint32_t log2_n = static_cast<uint32_t>(__builtin_ctz(best.n));
  plan.divider = (log2_n << sb::kDsiPllN1DivShift) | code;
  // Step 6.
  plan.port_clock_khz = dsi_pixel_clock_from_dsi_clock(best.dsi_clock_khz, format, lanes);
  plan.pipe_clock_khz = dual_link ? plan.port_clock_khz * 2 : plan.port_clock_khz;
  if (why) *why = DsiClockCheck::Ok;
  return plan;
}

Optional<DsiPllDividers> decode_dsi_pll(Platform platform, uint32_t control, uint32_t divider) {
  const Optional<DsiPllRange> range = range_of(platform);
  if (!range.has_value()) [[unlikely]] return {};
  const uint32_t p_field = (control >> 17) & 0x1FFu;
  if (p_field == 0 || (p_field & (p_field - 1)) != 0) [[unlikely]] return {};
  const uint32_t p = static_cast<uint32_t>(__builtin_ctz(p_field)) + 2;
  const uint32_t n = 1u << ((divider >> sb::kDsiPllN1DivShift) & 3u);
  const uint32_t m = dsi_pll_m_from_lfsr(static_cast<uint16_t>(divider & 0x1FFu));
  if (m == 0 || p > kPMax || n != range.value().n) [[unlikely]] return {};
  const uint32_t ref = range.value().reference_khz;
  return DsiPllDividers{m, p, n, ref, static_cast<uint32_t>(uint64_t{m} * ref / (uint64_t{p} * n))};
}

// --- The sequences

DisplayStatus DsiPll::check() const {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (io_.sideband() == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  return DisplayStatus::Ok;
}

DisplayStatus DsiPll::enable(const DsiPllPlan& plan) const {
  const DisplayStatus ready = check();
  if (ready != DisplayStatus::Ok) [[unlikely]] return ready;
  Sideband& sideband = *io_.sideband();
  const uint32_t control = sb::address(sb::kCckRegDsiPllControl);
  const uint32_t divider = sb::address(sb::kCckRegDsiPllDivider);
  SidebandStatus status = sideband.iosf_write(iosf::kCck, control, 0);
  if (status == SidebandStatus::Ok) status = sideband.iosf_write(iosf::kCck, divider, plan.divider);
  if (status == SidebandStatus::Ok) status = sideband.iosf_write(iosf::kCck, control, plan.control & ~sb::kDsiPllVcoEn);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  io_.delay_us(kVcoSettleUs);
  status = sideband.iosf_write(iosf::kCck, control, plan.control | sb::kDsiPllVcoEn);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  for (uint64_t waited = 0;; waited += kLockPollUs) {
    uint32_t value = 0;
    status = sideband.iosf_read(iosf::kCck, control, &value);
    if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
    if (value & sb::kDsiPllLock) return DisplayStatus::Ok;
    if (waited >= kLockTimeoutUs) [[unlikely]] return DisplayStatus::Timeout;
    io_.delay_us(kLockPollUs);
  }
}

DisplayStatus DsiPll::disable() const {
  const DisplayStatus ready = check();
  if (ready != DisplayStatus::Ok) [[unlikely]] return ready;
  return from_sideband(io_.sideband()->iosf_update(iosf::kCck, sb::address(sb::kCckRegDsiPllControl),
                                                   sb::kDsiPllVcoEn | sb::kDsiPllLdoGate, sb::kDsiPllLdoGate));
}

DisplayStatus DsiPll::read(uint32_t* control, uint32_t* divider) const {
  const DisplayStatus ready = check();
  if (ready != DisplayStatus::Ok) [[unlikely]] return ready;
  SidebandStatus status = io_.sideband()->iosf_read(iosf::kCck, sb::address(sb::kCckRegDsiPllControl), control);
  if (status == SidebandStatus::Ok) status = io_.sideband()->iosf_read(iosf::kCck, sb::address(sb::kCckRegDsiPllDivider), divider);
  return from_sideband(status);
}

}  // namespace hardware::intel_display_legacy
