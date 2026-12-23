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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"

namespace hardware::adreno_a7xx {
namespace {

constexpr uint32_t KiB = 1024, MiB = 1024 * 1024;
constexpr uint32_t kGmuChipQuirks = kQuirkCachedCoherent | kQuirkHwApriv | kQuirkPreemption;

// Section 18.1 speed bins (fuse value -> bin).
constexpr adreno_gmu::SpeedBinEntry kA702Bins[] = {{0, 0}, {236, 1}, {178, 2}, {142, 3}};
constexpr adreno_gmu::SpeedBinEntry kX185Bins[] = {{0, 0}, {59, 1}, {7, 2}, {232, 3}, {146, 4}};
constexpr adreno_gmu::SpeedBinEntry kX145Bins[] = {{0, 0}, {294, 1}, {263, 2}, {233, 3}, {141, 4}};

// Section 9.4: SM8450, SM8550, SM8650, X1E80100, X1P42100 UBWC 4.0 HBB 16; QCM2290 no UBWC, HBB 15; eliza UBWC 5.0, HBB 15.
constexpr UbwcSoc kUbwc40Hbb16{kUbwc40, 16, false};
constexpr UbwcSoc kUbwcNoneHbb15{kUbwcNone, 15, false};
constexpr UbwcSoc kUbwc50Hbb15{kUbwc50, 15, false};

using tables::StaticColumn;

// Sections 1.1, 3.3 and 18.1. The A702 has two chip ids (A702 and "A704").
constexpr ChipConfig kChips[] = {
    {0x07000200, Chip::A702, Family::A6xxGen1, "agatti", kQuirkHwApriv, 128 * KiB, 1, 16, 32, 16, 1024, 1024, 0, 16 * KiB, 1, 2048, 0, 0,
     kUbwcNoneHbb15, kA702Bins, false, StaticColumn::A730},
    {0x07000400, Chip::A702, Family::A6xxGen1, "agatti", kQuirkHwApriv, 128 * KiB, 1, 16, 32, 16, 1024, 1024, 0, 16 * KiB, 1, 2048, 0, 0,
     kUbwcNoneHbb15, kA702Bins, false, StaticColumn::A730},
    {0x07030001, Chip::A730, Family::A7xxGen1, "sm8450", kGmuChipQuirks, 2 * MiB, 4, 32, 64, 32, 1024, 1024, 16, 32 * KiB, 2, 4096, 0, 2860,
     kUbwc40Hbb16, {}, true, StaticColumn::A730},
    {0x43020100, Chip::A722, Family::A7xxGen1, "eliza", kGmuChipQuirks, 1 * MiB, 2, 32, 64, 16, 1024, 1024, 0, 32 * KiB, 2, 4096, 16 * MiB,
     1536, kUbwc50Hbb15, {}, true, StaticColumn::A730},
    {0x43050a01, Chip::A740, Family::A7xxGen2, "sm8550", kGmuChipQuirks, 3 * MiB, 6, 32, 96, 32, 2016, 2032, 16, 32 * KiB, 2, 4096, 16 * MiB,
     4192, kUbwc40Hbb16, {}, true, StaticColumn::A740},
    {0x43050c01, Chip::X185, Family::A7xxGen2, "x1e80100", kGmuChipQuirks | kQuirkIfpc, 3 * MiB, 6, 32, 96, 32, 2016, 2032, 16, 32 * KiB, 2,
     4096, 16 * MiB, 4192, kUbwc40Hbb16, kX185Bins, true, StaticColumn::A740},
    {0x43030c00, Chip::X145, Family::A7xxGen2, "x1p42100", kGmuChipQuirks, 1536 * KiB, 3, 32, 96, 32, 2016, 2032, 0, 32 * KiB, 2, 4096,
     16 * MiB, 4192, kUbwc40Hbb16, kX145Bins, true, StaticColumn::X145},
    {0x43051401, Chip::A750, Family::A7xxGen3, "sm8650", kGmuChipQuirks | kQuirkIfpc, 3 * MiB, 6, 32, 96, 32, 2016, 2032, 16, 32 * KiB, 2,
     4096, 16 * MiB, 3572, kUbwc40Hbb16, {}, true, StaticColumn::A750},
};

constexpr RefusedChip kRefused[] = {
    {0x07010000, "A710", "no mainline catalog row (KGSL gen7_3_0, no concurrent binning)"},
    {0x43020000, "A720", "no mainline catalog row (KGSL gen7_14_0, no concurrent binning)"},
    {0x07030002, "A725", "no mainline catalog row (KGSL gen7_4_0 inferred)"},
    {0x43050a00, "A32", "no source gives its power and firmware parameters"},
    {0x43050b00, "A740v3", "no mainline catalog row (KGSL gen7_6_0)"},
    {0x43030b00, "A735", "no mainline catalog row (KGSL gen7_11_0 inferred)"},
    {0x43030e01, "A735", "no mainline catalog row (KGSL gen7_11_0 inferred)"},
    {0x43051701, "A753", "no source gives its power and firmware parameters"},
};

}  // namespace

const char* chip_name(Chip chip) {
  switch (chip) {
    case Chip::A702: return "A702";
    case Chip::A730: return "A730";
    case Chip::A722: return "A722";
    case Chip::A740: return "A740";
    case Chip::X185: return "X1-85";
    case Chip::X145: return "X1-45";
    case Chip::A750: return "A750";
  }
  return "unknown";
}

bool has_quirk(const ChipConfig& chip, uint32_t quirk) { return (chip.quirks & quirk) == quirk; }
bool has_bv_pipe(const ChipConfig& chip) { return chip.family != Family::A6xxGen1; }
bool is_a740_family(const ChipConfig& chip) { return chip.family == Family::A7xxGen2 || chip.family == Family::A7xxGen3; }
bool is_a750(const ChipConfig& chip) { return chip.chip == Chip::A750; }
bool has_gmu(const ChipConfig& chip) { return chip.family != Family::A6xxGen1; }

uint8_t mesa_generation(const ChipConfig& chip) {
  switch (chip.family) {
    case Family::A6xxGen1: return 0;
    case Family::A7xxGen1: return 1;
    case Family::A7xxGen2: return 2;
    case Family::A7xxGen3: return 3;
  }
  return 0;
}

ArrayView<const ChipConfig> chip_table() { return ArrayView<const ChipConfig>(kChips, sizeof(kChips) / sizeof(kChips[0])); }
ArrayView<const RefusedChip> refused_chips() { return ArrayView<const RefusedChip>(kRefused, sizeof(kRefused) / sizeof(kRefused[0])); }

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Supported: return "supported";
    case IdentifyStatus::Refused: return "chip not supported";
    case IdentifyStatus::Unknown: return "unknown chip id";
    case IdentifyStatus::NoChipId: return "no chip id";
    case IdentifyStatus::BadChipId: return "bad qcom,chipid";
    case IdentifyStatus::NoGmuEntry: return "no GMU catalog entry";
  }
  return "unknown";
}

Identity identify_chip_id(uint32_t chip_id, ArrayView<const StringView> machine) {
  Identity identity;
  identity.chip_id = chip_id;
  for (const ChipConfig& chip : chip_table()) {
    if (chip.chip_id != chip_id) continue;
    const adreno_gmu::ChipInfo* gmu = adreno_gmu::find_chip(chip_id, machine);
    if (!gmu) [[unlikely]] {
      identity.status = IdentifyStatus::NoGmuEntry;
      return identity;
    }
    identity.status = IdentifyStatus::Supported;
    identity.chip = &chip;
    identity.gmu = gmu;
    return identity;
  }
  for (const RefusedChip& refused : refused_chips()) {
    if (refused.chip_id != chip_id) continue;
    identity.status = IdentifyStatus::Refused;
    identity.refused = &refused;
    return identity;
  }
  identity.status = IdentifyStatus::Unknown;
  return identity;
}

Identity identify_node(const driver::PlatformDevice& gpu, const ConstByteView* chipid_property, ArrayView<const StringView> machine) {
  for (uint32_t i = 0; i < gpu.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) {
    uint32_t chip_id = 0;
    if (adreno_gmu::chip_id_from_compatible(gpu.compatible[i].view(), &chip_id)) return identify_chip_id(chip_id, machine);
  }
  Identity identity;
  if (!chipid_property) {
    identity.status = IdentifyStatus::NoChipId;
    return identity;
  }
  uint32_t chip_id = 0;
  if (!adreno_gmu::chip_id_from_property(*chipid_property, &chip_id)) [[unlikely]] {
    identity.status = IdentifyStatus::BadChipId;
    return identity;
  }
  return identify_chip_id(chip_id, machine);
}

SpeedBinResult speed_bin_of(const ChipConfig& chip, uint32_t fuse) {
  SpeedBinResult result;
  for (const adreno_gmu::SpeedBinEntry& entry : chip.speed_bins) {
    if (entry.fuse != fuse) continue;
    result.known = true;
    result.bin = entry.speed_bin;
    break;
  }
  result.supported_hw = result.bin < 32 ? 1u << result.bin : 1u;
  return result;
}

bool generation_properties(const ChipConfig& chip, GenerationProperties* out) {
  if (!out) [[unlikely]] return false;
  GenerationProperties p;
  switch (chip.family) {
    case Family::A6xxGen1:
      return false;
    case Family::A7xxGen1:
      p.uav_ubwc = true;
      p.tp_ubwc_flag_hint = true;
      break;
    case Family::A7xxGen2:
      p.atomic64 = p.primitive_shading_rate = p.ray_intersection = p.hw_bin_scaling = p.image_processing = p.subpass_fence = true;
      break;
    case Family::A7xxGen3:
      // Gen3 is its own property set: it repeats the gen2 features it keeps (section 3.3).
      p.atomic64 = p.primitive_shading_rate = p.ray_intersection = p.hw_bin_scaling = p.image_processing = p.subpass_fence = true;
      p.vertex_attribute_buffer = p.software_fuses = p.persistent_counters = p.absolute_bin_mask = true;
      p.draw_states = 64;
      p.vab_sysmem_bytes_per_ccu = 0x20000;
      p.vab_gmem_bytes_per_ccu = 0xc000;
      break;
  }
  *out = p;
  return true;
}

uint32_t gpu_id_parameter(const ChipConfig& chip) {
  if ((chip.chip_id >> 24) == 0x43) return 0;
  switch (chip.chip) {
    case Chip::A702: return 702;
    case Chip::A730: return 730;
    default: return 0;
  }
}

}  // namespace hardware::adreno_a7xx
