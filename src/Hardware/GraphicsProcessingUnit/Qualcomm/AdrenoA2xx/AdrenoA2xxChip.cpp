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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a2xx {

namespace {

constexpr uint32_t kKiB = 1024;

// Section 1, the chip table. Indexed by Model.
constexpr ChipInfo kChips[kModelCount] = {
    {Model::A200, "A200", 200, 256 * kKiB, 512, 384, "yamato_pm4.fw", "yamato_pfp.fw", true, false},
    {Model::A201, "A201", 201, 128 * kKiB, 512, 384, "yamato_pm4.fw", "yamato_pfp.fw", true, false},
    {Model::A203, "A203", 203, 256 * kKiB, 512, 384, "yamato_pm4.fw", "yamato_pfp.fw", true, false},
    {Model::A205, "A205", 205, 256 * kKiB, 512, 384, "yamato_pm4.fw", "yamato_pfp.fw", true, false},
    {Model::A220, "A220", 220, 512 * kKiB, 512, 384, "leia_pm4_470.fw", "leia_pfp_470.fw", false, false},
    {Model::A225, "A225", 225, 512 * kKiB, 1536, 768, "a225_pm4.fw", "a225_pfp.fw", false, true},
};
static_assert(static_cast<uint32_t>(Model::A225) + 1 == kModelCount);

// Decimal digits of `text` as a number; false when it is empty, holds anything else, or exceeds `limit`.
bool parse_decimal(StringView text, uint32_t limit, uint32_t* out) {
  if (text.empty() || text.size() > 10) [[unlikely]] return false;
  uint64_t value = 0;
  for (char c : text) {
    const uint32_t digit = static_cast<uint32_t>(c - '0');
    if (digit > 9) [[unlikely]] return false;
    value = value * 10 + digit;
  }
  if (value > limit) [[unlikely]] return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

bool parse_hex8(StringView text, uint32_t* out) {
  if (text.size() != 8) return false;
  uint32_t value = 0;
  for (char c : text) {
    uint32_t digit;
    if (static_cast<uint32_t>(c - '0') < 10) digit = static_cast<uint32_t>(c - '0');
    else if (static_cast<uint32_t>(c - 'a') < 6) digit = static_cast<uint32_t>(c - 'a') + 10;
    else if (static_cast<uint32_t>(c - 'A') < 6) digit = static_cast<uint32_t>(c - 'A') + 10;
    else return false;
    value = value << 4 | digit;
  }
  *out = value;
  return true;
}

// "XYZ.W" with a three-digit rev.
Optional<uint32_t> parse_rev_patch(StringView text) {
  StringView rev_text, patch_text;
  if (!text.split_once('.', &rev_text, &patch_text) || rev_text.size() != 3) return Optional<uint32_t>();
  uint32_t rev = 0, patch = 0;
  if (!parse_decimal(rev_text, 999, &rev) || !parse_decimal(patch_text, 255, &patch)) return Optional<uint32_t>();
  return make_chip_id(rev / 100, (rev % 100) / 10, rev % 10, patch);
}

ChipIdentity identity(Model model, uint32_t chip_id, IdScheme scheme, bool patch5 = false) {
  ChipIdentity id;
  id.model = model;
  id.chip_id = chip_id;
  id.scheme = scheme;
  id.a225_patch5 = patch5;
  return id;
}

}  // namespace

const ChipInfo& chip_info(Model model) {
  const uint32_t index = static_cast<uint32_t>(model);
  return kChips[index < kModelCount ? index : 0];
}

ArrayView<const ChipInfo> all_chips() { return ArrayView<const ChipInfo>(kChips, kModelCount); }

Optional<uint32_t> chip_id_from_compatible(StringView compatible) {
  static constexpr StringView kQcom = "qcom,adreno-", kAmd = "amd,imageon-";
  if (compatible.starts_with(kAmd)) return parse_rev_patch(compatible.without_prefix(kAmd.size()));
  if (!compatible.starts_with(kQcom)) return Optional<uint32_t>();
  const StringView rest = compatible.without_prefix(kQcom.size());
  if (rest.contains('.')) return parse_rev_patch(rest);
  uint32_t literal = 0;
  if (!parse_hex8(rest, &literal)) return Optional<uint32_t>();
  return literal;
}

Optional<uint32_t> chip_id_from_property(ConstByteView property) {
  if (property.size() != 4) [[unlikely]] return Optional<uint32_t>();
  ByteReader reader(property);
  return reader.be32();
}

Optional<ChipIdentity> identify_device_tree(uint32_t chip_id) {
  // Linux's exact IDs first.
  switch (chip_id) {
    case 0x02000000u: return identity(Model::A200, chip_id, IdScheme::DeviceTree);
    case 0x02000001u: return identity(Model::A201, chip_id, IdScheme::DeviceTree);
    case 0x02020000u: return identity(Model::A220, chip_id, IdScheme::DeviceTree);
    case 0x02020506u: return identity(Model::A225, chip_id, IdScheme::DeviceTree);
    default: break;
  }
  // Mesa's any-patch entries.
  switch (chip_id & 0xFFFFFF00u) {
    case 0x02000000u: return identity(Model::A200, chip_id, IdScheme::DeviceTree);
    case 0x02000500u: return identity(Model::A205, chip_id, IdScheme::DeviceTree);
    case 0x02020000u: return identity(Model::A220, chip_id, IdScheme::DeviceTree);
    case 0x02020500u: return identity(Model::A225, chip_id, IdScheme::DeviceTree);
    default: return Optional<ChipIdentity>();
  }
}

uint32_t kgsl_chip_id(const IdRegisters& registers, Soc soc) {
  uint32_t core = registers.periphid1 & 0xF;
  const uint32_t major = (registers.periphid2 >> 4) & 0xF;
  uint32_t minor = registers.patch_release & 0xFF;
  uint32_t patch = (registers.patch_release >> 16) & 0xFF;
  switch (soc) {
    case Soc::Msm8x60: core = 2; break;
    case Soc::Qsd8x50: patch = 1; break;
    case Soc::Msm8625: minor = 1; break;
    case Soc::Msm8960v3: return make_chip_id(2, 2, 0, 6);
    case Soc::Msm8960:
    case Soc::Unknown: break;
  }
  return make_chip_id(core, major, minor, patch);
}

Optional<ChipIdentity> identify_kgsl(uint32_t chip_id) {
  const uint32_t core = chip_id >> 24, major = (chip_id >> 16) & 0xFF, minor = (chip_id >> 8) & 0xFF, patch = chip_id & 0xFF;
  if (core == 0 && major == 2) return identity(Model::A200, chip_id, IdScheme::Kgsl);
  if (core == 0 && major == 1 && minor == 1) return identity(Model::A203, chip_id, IdScheme::Kgsl);
  if (core == 0 && major == 1 && minor == 0) return identity(Model::A205, chip_id, IdScheme::Kgsl);
  if (core == 2 && major == 1) return identity(Model::A220, chip_id, IdScheme::Kgsl);
  if (core == 2 && major == 2) return identity(Model::A225, chip_id, IdScheme::Kgsl, patch == 5);
  return Optional<ChipIdentity>();
}

uint32_t shader_bases_word(const ChipInfo& chip) {
  const uint32_t encoded_size = chip.a225 ? chip.istore_instructions / 3 : chip.istore_instructions;
  const uint32_t code = static_cast<uint32_t>(31 - __builtin_clz(encoded_size)) - 5;
  return code << 29 | (chip.pixel_start & 0xFFFu);
}

uint32_t edram_info_value(const ChipInfo& chip) {
  // GMEM is a power of two of at least 16 KiB in every entry.
  return static_cast<uint32_t>(31 - __builtin_clz(chip.gmem_bytes / (16 * kKiB)));
}

uint64_t parameter(const ChipIdentity& chip, Parameter which, uint64_t max_frequency_hz) {
  switch (which) {
    case Parameter::GpuId: return chip.info().gpu_id;
    case Parameter::ChipId: return chip.chip_id;
    case Parameter::GmemSize: return chip.info().gmem_bytes;
    case Parameter::GmemBase: return kGmemBaseParameter;
    case Parameter::MaxFrequency: return max_frequency_hz;
  }
  return 0;
}

}  // namespace hardware::adreno_a2xx
