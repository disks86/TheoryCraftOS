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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBrightness.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kEdidBlock = 128;
constexpr uint8_t kCtaExtension = 0x02;
constexpr uint8_t kTagExtended = 7;
constexpr uint8_t kExtendedHdrStaticMetadata = 6;
// 2^(1/32) in Q30 (1.021897148654...), the step of the luminance code.
constexpr uint64_t kTwoToOneThirtySecondQ30 = 1097253708;
constexpr uint32_t kQ30 = 30;

}  // namespace

BrightnessRange pwm_brightness_range(uint32_t max_level, uint8_t vbt_min_255) {
  BrightnessRange r;
  r.max = max_level;
  r.min = static_cast<uint32_t>((uint64_t{max_level} * vbt_min_255 + 127) / 255);
  // A minimum at the maximum would leave nothing to adjust: the full range is then offered.
  r.min = r.min < r.max ? r.min : 0;
  return r;
}

uint32_t brightness_level(const BrightnessRange& range, uint8_t percent) {
  const uint32_t p = percent > 100 ? 100 : percent;
  if (!range.adjustable()) return range.max;
  const uint64_t span = range.max - range.min;
  return range.min + static_cast<uint32_t>((span * p + 50) / 100);
}

uint8_t brightness_percent(const BrightnessRange& range, uint32_t level) {
  if (!range.adjustable()) return 100;
  const uint32_t l = level < range.min ? range.min : (level > range.max ? range.max : level);
  const uint64_t span = range.max - range.min;
  return static_cast<uint8_t>((uint64_t{l - range.min} * 100 + span / 2) / span);
}

uint32_t cta_max_luminance_nits(uint8_t code) {
  // 50 * 2^(code >> 5) * 2^((code & 31) / 32): the fraction by repeated multiplication in Q30 (31 steps at most, the rounding error stays
  // below one part in 10^8).
  uint64_t fraction = uint64_t{1} << kQ30;
  for (uint32_t i = 0; i < (code & 31u); ++i) fraction = (fraction * kTwoToOneThirtySecondQ30 + (uint64_t{1} << (kQ30 - 1))) >> kQ30;
  const uint64_t nits = (uint64_t{50} << (code >> 5)) * fraction;
  return static_cast<uint32_t>(nits >> kQ30);
}

Optional<LuminanceRange> edid_luminance_range(ConstByteView edid) {
  for (uint64_t block = 1; edid.size() / kEdidBlock > block; ++block) {
    const ConstByteView ext = edid.subview(block * kEdidBlock, kEdidBlock);
    if (ext[0] != kCtaExtension) continue;
    // The data block collection runs from byte 4 to the DTD offset of byte 2 (0 or 4: none).
    const uint32_t end = ext[2];
    if (end <= 4 || end > kEdidBlock - 1) continue;
    for (uint32_t at = 4; at < end;) {
      const uint8_t header = ext[at];
      const uint32_t length = header & 31u;
      if (length > end - at - 1) [[unlikely]] break;   // a block that runs past the collection: the rest is not trusted
      const uint8_t tag = static_cast<uint8_t>(header >> 5);
      // Payload: extended tag, EOTFs, metadata descriptors, then the optional maximum, maximum frame-average and minimum codes.
      if (tag == kTagExtended && length >= 4 && ext[at + 1] == kExtendedHdrStaticMetadata) {
        const uint8_t max_code = ext[at + 4];
        if (max_code != 0) {
          LuminanceRange r;
          r.max_nits = cta_max_luminance_nits(max_code);
          if (length >= 6) {
            const uint64_t min_code = ext[at + 6];
            r.min_nits = static_cast<uint32_t>(uint64_t{r.max_nits} * min_code * min_code / (255u * 255u * 100u));
          }
          if (r.min_nits >= r.max_nits) [[unlikely]] return {};
          return r;
        }
      }
      at += length + 1;
    }
  }
  return {};
}

}  // namespace hardware::intel_display_legacy
