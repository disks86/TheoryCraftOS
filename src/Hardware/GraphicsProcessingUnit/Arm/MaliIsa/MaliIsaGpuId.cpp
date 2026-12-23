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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa {

namespace {

struct MidgardChip {
  uint16_t product;
  uint8_t arch;
  const char* name;
  uint32_t quirks;
};
// MaliShaderIsa.md section 1 (chips) and section 16 (quirks).
constexpr MidgardChip kMidgard[] = {
    {0x0600, 4, "Mali-T600", quirk::kBrokenBlendLoads | quirk::kNoUpperAlu | quirk::kLodIgnoresSamplerLimits | quirk::kNoLdTilebuffer},
    {0x0620, 4, "Mali-T620", quirk::kBrokenBlendLoads | quirk::kNoUpperAlu | quirk::kLodIgnoresSamplerLimits | quirk::kNoLdTilebuffer},
    {0x0720, 4, "Mali-T720", quirk::kNoUpperAlu | quirk::kInterpipeRegAliasing | quirk::kLodIgnoresSamplerLimits | quirk::kNoLdTilebuffer},
    {0x0750, 5, "Mali-T760", quirk::kNoUpperAlu},
    {0x0820, 5, "Mali-T820", quirk::kInterpipeRegAliasing},
    {0x0830, 5, "Mali-T830", quirk::kInterpipeRegAliasing},
    {0x0860, 5, "Mali-T860", 0},
    {0x0880, 5, "Mali-T880", 0},
};

struct Chip {
  uint8_t major, minor, product;
  const char* name;
};
// arch major . arch minor . product major (section 1). v15: the architecture minor (8 or 14) of each G2 product is not known; any minor matches.
constexpr Chip kChips[] = {
    {6, 0, 0, "Mali-G71"},       {6, 2, 1, "Mali-G72"},        {7, 0, 0, "Mali-G51"},        {7, 0, 3, "Mali-G31"},
    {7, 2, 1, "Mali-G76"},       {7, 2, 2, "Mali-G52"},        {7, 4, 2, "Mali-G52 r1"},     {9, 0, 1, "Mali-G57"},
    {9, 0, 3, "Mali-G57"},       {9, 2, 4, "Mali-G68"},        {10, 8, 2, "Mali-G710"},      {10, 8, 7, "Mali-G610"},
    {10, 12, 4, "Mali-G310"},    {11, 8, 2, "Mali-G715"},      {11, 8, 3, "Mali-G615"},      {12, 8, 0, "Mali-G720"},
    {13, 8, 0, "Mali-G725/G925"}, {14, 8, 0, "Mali-G1-Ultra"}, {14, 8, 1, "Mali-G1-Premium"}, {14, 8, 3, "Mali-G1-Pro"},
    {15, 0xFF, 0, "Mali-G2-Ultra"}, {15, 0xFF, 1, "Mali-G2-Premium"}, {15, 0xFF, 3, "Mali-G2-Pro"},
};

Family family_of(uint8_t major) {
  if (major == 6 || major == 7) return Family::Bifrost;
  if (major >= 9 && major <= 11) return Family::Valhall;
  if (major >= 12 && major <= 14) return Family::FifthGeneration;
  if (major == 15) return Family::MaliG2;
  return Family::Unknown;
}

uint32_t quirks_of(uint8_t major, uint8_t minor) {
  uint32_t q = 0;
  if (major == 6) q |= quirk::kLimitedClper | quirk::kNoRegisterAllocationField;
  if (major == 6 && minor < 2) q |= quirk::kNoFp32Transcendentals;
  if (major == 7 && minor < 2) q |= quirk::kLimitedClper;
  if ((major == 6 && minor >= 2) || major == 7) q |= quirk::kTemporarySwizzleLimits;
  if (major >= 9 && major <= 15) q |= quirk::kLdPkaByteLaneBug;
  if (major >= 9 && major <= 11) q |= quirk::kZeroConstantUsesFau;
  return q;
}

}  // namespace

const char* family_name(Family family) {
  static constexpr const char* kNames[] = {"unknown", "Midgard", "Bifrost", "Valhall", "5th generation", "Mali G2"};
  const uint32_t i = static_cast<uint32_t>(family);
  return i < 6 ? kNames[i] : "unknown";
}

GpuId decode_gpu_id(uint64_t raw) {
  GpuId id;
  const uint32_t low = static_cast<uint32_t>(raw);
  const uint32_t top = low >> 28;
  if (top == 0) {
    // Midgard: a product ID in bits 31:16.
    const uint16_t product = static_cast<uint16_t>(low >> 16);
    for (const MidgardChip& chip : kMidgard) {
      if (chip.product != product) continue;
      id.known_form = id.known_product = true;
      id.family = Family::Midgard;
      id.isa = Isa::Midgard;
      id.midgard_product = product;
      id.arch_major = chip.arch;
      id.version_major = static_cast<uint16_t>(bits::field(low, 12, 4));
      id.version_minor = static_cast<uint16_t>(bits::field(low, 4, 8));
      id.version_status = static_cast<uint16_t>(bits::field(low, 0, 4));
      id.product_key = product;
      id.table_arch = static_cast<uint8_t>(chip.arch << 4);
      id.warp_width = 1;
      id.quirks = chip.quirks;
      id.product = chip.name;
      return id;
    }
    return id;
  }
  if (top == 0xF) {
    id.arch_major = static_cast<uint8_t>(bits::field(raw, 56, 8));
    id.arch_minor = static_cast<uint8_t>(bits::field(raw, 48, 8));
    id.arch_revision = static_cast<uint8_t>(bits::field(raw, 40, 8));
    id.product_major = static_cast<uint8_t>(bits::field(raw, 32, 8));
    id.version_major = static_cast<uint16_t>(bits::field(raw, 16, 8));
    id.version_minor = static_cast<uint16_t>(bits::field(raw, 8, 8));
    id.version_status = static_cast<uint16_t>(bits::field(raw, 0, 8));
  } else {
    id.arch_major = static_cast<uint8_t>(top);
    id.arch_minor = static_cast<uint8_t>(bits::field(low, 24, 4));
    id.arch_revision = static_cast<uint8_t>(bits::field(low, 20, 4));
    id.product_major = static_cast<uint8_t>(bits::field(low, 16, 4));
    id.version_major = static_cast<uint16_t>(bits::field(low, 12, 4));
    id.version_minor = static_cast<uint16_t>(bits::field(low, 4, 8));
    id.version_status = static_cast<uint16_t>(bits::field(low, 0, 4));
  }
  id.family = family_of(id.arch_major);
  if (id.family == Family::Unknown) [[unlikely]] return GpuId{};
  id.known_form = true;
  id.isa = id.family == Family::Bifrost ? Isa::Bifrost : id.family == Family::MaliG2 ? Isa::V15 : Isa::Valhall;
  id.product_key = static_cast<uint32_t>(id.arch_major) << 16 | static_cast<uint32_t>(id.arch_minor) << 8 | id.product_major;
  id.table_arch = table_architecture(id.arch_major, id.arch_minor);
  id.warp_width = id.arch_major == 6 ? 4 : id.arch_major == 7 ? 8 : 16;
  id.quirks = quirks_of(id.arch_major, id.arch_minor);
  for (const Chip& chip : kChips) {
    if (chip.major != id.arch_major || chip.product != id.product_major || (chip.minor != 0xFF && chip.minor != id.arch_minor)) continue;
    id.known_product = true;
    id.product = chip.name;
    break;
  }
  return id;
}

}  // namespace hardware::mali_isa
