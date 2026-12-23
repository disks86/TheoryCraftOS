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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyClocks.hpp"

namespace hardware::amd_radeon {

namespace {
constexpr uint32_t kDontUseXtalin = 0x10;              // CLK_PIN_CNTL bit 4
constexpr uint32_t kSourceMask = 0x7;                  // SCLK_CNTL / MCLK_CNTL bits 2:0
constexpr uint32_t kSpllSleep = 0x1, kSpllReset = 0x2, kSpllGainMask = 0x7u << 11, kSpllGainShift = 11;
constexpr uint32_t kRefDivMask = 0xff, kMemFbShift = 8, kEngineFbShift = 16, kEngineFbMask = 0xffu << 16;
}  // namespace

uint32_t AmdRadeonLegacyClocks::post_divider(uint32_t source_bits) {
  switch (source_bits & kSourceMask) {
    case 2: return 2;
    case 3: return 4;
    case 4: return 8;
    default: return 1;
  }
}

bool AmdRadeonLegacyClocks::engine_dividers(uint32_t target, uint32_t reference, uint32_t reference_divider, LegacySpllDividers* out) {
  if (target == 0 || reference == 0 || reference_divider == 0) [[unlikely]] return false;
  LegacySpllDividers d;
  // Below 150, 300 and 600 MHz (10 kHz units).
  d.post = target < 15000 ? 8 : target < 30000 ? 4 : target < 60000 ? 2 : 1;
  d.source = d.post == 1 ? 1 : d.post == 2 ? 2 : d.post == 4 ? 3 : 4;
  const uint64_t numerator = uint64_t{target} * d.post * reference_divider;
  const uint64_t denominator = 2ull * reference;
  const uint64_t feedback = (numerator + denominator / 2) / denominator;   // round to nearest
  if (feedback == 0 || feedback > 0xff) [[unlikely]] return false;
  d.feedback = static_cast<uint32_t>(feedback);
  d.gain = uint64_t{target} * d.post >= 90000 ? 7 : 4;   // VCO at least 900 MHz
  *out = d;
  return true;
}

bool AmdRadeonLegacyClocks::read(uint32_t reference, LegacyClocks* out) {
  if (!access_.chip().legacy_display() || reference == 0) [[unlikely]] return false;
  const uint32_t fb_div = access_.pll_read(kMSpllRefFbDiv);
  const uint32_t ref_div = fb_div & kRefDivMask;
  if (ref_div == 0) [[unlikely]] return false;
  const uint64_t memory_fb = (fb_div >> kMemFbShift) & 0xff, engine_fb = (fb_div >> kEngineFbShift) & 0xff;
  const uint32_t engine_post = post_divider(access_.pll_read(kSclkCntl));
  const uint32_t memory_post = post_divider(access_.pll_read(kMclkCntl));
  out->engine = static_cast<uint32_t>(2 * engine_fb * reference / ref_div / engine_post);
  out->memory = static_cast<uint32_t>(2 * memory_fb * reference / ref_div / memory_post);
  return true;
}

bool AmdRadeonLegacyClocks::set_engine_clock(uint32_t target, uint32_t reference) {
  if (!access_.chip().legacy_display()) [[unlikely]] return false;
  AmdRadeonRegisterAccess& a = access_;
  const uint32_t ref_div = a.pll_read(kMSpllRefFbDiv) & kRefDivMask;
  LegacySpllDividers d;
  if (!engine_dividers(target, reference, ref_div, &d)) [[unlikely]] return false;
  // Step 2: run from the crystal.
  (void)a.pll_update(kClkPinCntl, kDontUseXtalin, 0);
  (void)a.pll_update(kSclkCntl, kSourceMask, 0);
  a.time().delay_us(10);
  // Step 3: SPLL to sleep, then reset.
  (void)a.pll_update(kSpllCntl, kSpllSleep, kSpllSleep);
  a.time().delay_us(2);
  (void)a.pll_update(kSpllCntl, kSpllReset, kSpllReset);
  a.time().delay_us(200);
  // Steps 4 and 5.
  (void)a.pll_update(kMSpllRefFbDiv, kEngineFbMask, d.feedback << kEngineFbShift);
  (void)a.pll_update(kSpllCntl, kSpllGainMask, d.gain << kSpllGainShift);
  // Step 6.
  (void)a.pll_update(kSpllCntl, kSpllSleep, 0);
  a.time().delay_us(2);
  (void)a.pll_update(kSpllCntl, kSpllReset, 0);
  a.time().delay_us(200);
  // Step 7: back to the SPLL through the post divider.
  (void)a.pll_update(kSclkCntl, kSourceMask, d.source);
  a.time().delay_us(20);
  // Step 8.
  (void)a.pll_update(kClkPinCntl, kDontUseXtalin, kDontUseXtalin);
  a.time().delay_us(10);
  return true;
}

}  // namespace hardware::amd_radeon
