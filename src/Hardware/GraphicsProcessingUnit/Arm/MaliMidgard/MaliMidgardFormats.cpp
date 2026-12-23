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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"

namespace hardware::mali_midgard::formats {
namespace {

bool same_name(const char* table, const char* name, uint32_t length) {
  for (uint32_t i = 0; i < length; ++i) {
    if (table[i] == '\0' || table[i] != name[i]) return false;
  }
  return table[length] == '\0';
}

constexpr uint8_t kUseBits[] = {kUseVertex, kUseTexture, kUseRenderTarget, kUseDepthStencil, kUseStorageImage, kUseTexelBuffer};

// ceil(log2(v)) for v >= 1.
constexpr uint32_t ceil_log2(uint32_t v) { return v <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(v - 1)); }

}  // namespace

const FormatInfo* find_format(const char* api, uint32_t length) {
  if (!api) [[unlikely]] return nullptr;
  for (const FormatInfo& info : kFormats) {
    if (same_name(info.api, api, length)) return &info;
  }
  return nullptr;
}

const BlendableInfo* find_blendable(const char* api, uint32_t length) {
  if (!api) [[unlikely]] return nullptr;
  for (const BlendableInfo& info : kBlendable) {
    if (same_name(info.api, api, length)) return &info;
  }
  return nullptr;
}

bool usable(const FormatInfo& format, Use use, uint8_t architecture, const Features* features) {
  const uint32_t index = static_cast<uint32_t>(use);
  if (index >= sizeof(kUseBits)) [[unlikely]] return false;
  if ((format.uses & kUseBits[index]) == 0) return false;
  if (architecture != 4 && architecture != 5) [[unlikely]] return false;
  if (format.v5_only && architecture != 5) return false;   // ASTC values are reserved on v4
  if (format.compressed) {
    // Bit N of TEXTURE_FEATURES_0, N the Format enum value (Formats companion); unknown registers refuse.
    if (!features || format.value >= 32 || ((features->texture_features[0] >> format.value) & 1) == 0) return false;
  }
  // v4 does not offer Z16 as a depth format (fails conformance on T720; the reference disables it on all v4, section 16).
  if (use == Use::kDepthStencil && architecture == 4 && same_name(format.api, "Z16_UNORM", 9)) return false;
  return true;
}

Optional<uint8_t> raw_internal_format(uint32_t bits_per_pixel) {
  if (bits_per_pixel < 8 || bits_per_pixel > 2048) [[unlikely]] return {};
  const uint32_t value = desc::enums::ColorBufferInternalFormat::kRaw8 + ceil_log2(bits_per_pixel) - 3;
  if (value > desc::enums::ColorBufferInternalFormat::kRaw128) return {};
  return static_cast<uint8_t>(value);
}

Optional<uint8_t> raw_writeback_v5(uint32_t bits_per_pixel) {
  // RAW8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048: values 0 to 15 in that order.
  static constexpr uint16_t kBits[] = {8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048};
  static_assert(desc::enums::v5::ColorFormat::kRaw2048 - desc::enums::v5::ColorFormat::kRaw8 == 15);
  for (uint32_t i = 0; i < sizeof(kBits) / sizeof(kBits[0]); ++i) {
    if (kBits[i] == bits_per_pixel) return static_cast<uint8_t>(desc::enums::v5::ColorFormat::kRaw8 + i);
  }
  return {};
}

Optional<uint8_t> raw_writeback_v4(uint32_t bits_per_pixel) {
  namespace cf = desc::enums::v4::ColorFormat;
  switch (bits_per_pixel) {
    case 16: return static_cast<uint8_t>(cf::k116bChannel);
    case 32: return static_cast<uint8_t>(cf::k132bChannel);
    case 48: return static_cast<uint8_t>(cf::k316bChannels);
    case 64: return static_cast<uint8_t>(cf::k232bChannels);
    case 96: return static_cast<uint8_t>(cf::k332bChannels);
    case 128: return static_cast<uint8_t>(cf::k432bChannels);
    default: return {};
  }
}

uint32_t inverse_swizzle(uint32_t swizzle) {
  // Start from "nothing produced": constant 0 for R, G, B and constant 1 for A (Channel enum 4 and 5).
  uint32_t result = 4u | (4u << 3) | (4u << 6) | (5u << 9);
  for (uint32_t output = 0; output < 4; ++output) {
    const uint32_t channel = swizzle_channel(swizzle, output);
    if (channel < 4) result = (result & ~(7u << (3 * channel))) | (output << (3 * channel));
  }
  return result;
}

}  // namespace hardware::mali_midgard::formats
