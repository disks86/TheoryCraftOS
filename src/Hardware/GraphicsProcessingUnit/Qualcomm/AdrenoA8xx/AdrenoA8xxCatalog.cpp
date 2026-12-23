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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"

namespace hardware::adreno_a8xx {
namespace {

using adreno_gmu::SpeedBinEntry;

constexpr uint32_t kKiB = 1024, kMiB = 1024 * 1024;

// Section 1 "Speed bins": fuse value -> bin. Every list also maps fuse 0 to bin 0.
constexpr SpeedBinEntry kBinsA830[] = {{0, 0}, {252, 0}, {242, 1}, {232, 2}, {221, 3}, {190, 4}};
constexpr SpeedBinEntry kBinsX2[] = {{0, 0}, {388, 1}, {357, 2}, {284, 3}};
constexpr SpeedBinEntry kBinsA840[] = {{0, 0}, {273, 1}, {252, 2}, {221, 3}};
constexpr SpeedBinEntry kBinsA810[] = {{0, 0}, {242, 1}, {221, 2}};
constexpr SpeedBinEntry kBinsA845[] = {{0, 0}, {0xd8, 0}, {0x11c, 1}};
constexpr SpeedBinEntry kBinsA850[] = {{0, 0}, {284, 2}, {216, 3}};

// Sections 1 (chips, KGSL revisions, GMEM, slices) and 10 (record sizes). The x285 family shares the X2's speed-bin list ("both IDs").
constexpr ChipInfo kChips[] = {
    {0x44050001, Chip::A830, "A830", false, 3, 12 * kMiB, 0, 13536, kBinsA830, &tables::kA830Protect, &tables::kA830NonctxtRegs},
    {0x44070001, Chip::X2, "X2-85/X2-90", true, 4, 21 * kMiB, 1, 23088, kBinsX2, &tables::kX285Protect, &tables::kX285NonctxtRegs},
    {0x44050a01, Chip::A840, "A840", true, 3, 18 * kMiB, 2, 19708, kBinsA840, &tables::kA840Protect, &tables::kA840NonctxtRegs},
    {0x44010000, Chip::A810, "A810", false, 1, 576 * kKiB, 3, 4558, kBinsA810, &tables::kA810Protect, &tables::kA810NonctxtRegs},
    {0x44060000, Chip::X285, "X2-85 (x285)", true, 3, 16128 * kKiB, 10, 17712, kBinsX2, &tables::kX285Protect, &tables::kX285NonctxtRegs},
    {0x44041400, Chip::A845, "A845", true, 3, 12 * kMiB, 14, 13564, kBinsA845, &tables::kA850Protect, &tables::kA845NonctxtRegs},
    {0x44051401, Chip::A850, "A850", true, 3, 18 * kMiB, 11, 19708, kBinsA850, &tables::kA850Protect, &tables::kA850NonctxtRegs},
};

constexpr StringView kGmuCompatibles[] = {"qcom,adreno-gmu-830.1", "qcom,adreno-gmu-840.1", "qcom,adreno-gmu-810.0",
                                          "qcom,adreno-gmu-x285.0", "qcom,adreno-gmu-x285.1", "qcom,adreno-gmu-x290.1"};

}  // namespace

const char* pipe_name(Pipe pipe) {
  static constexpr const char* kNames[kPipeCount] = {"NONE", "BR", "BV", "LPAC", "AQE0", "AQE1", "DDE_BR", "DDE_BV"};
  const uint32_t index = static_cast<uint32_t>(pipe);
  return index < kPipeCount ? kNames[index] : "?";
}

ArrayView<const ChipInfo> chip_catalog() { return kChips; }

const ChipInfo* find_chip(uint32_t chip_id) {
  const uint32_t key = chip_id & ~0xf0u;
  for (const ChipInfo& chip : kChips) {
    if (chip.chip_id == key) return &chip;
  }
  return nullptr;
}

const adreno_gmu::ChipInfo* gmu_chip(const ChipInfo& chip) {
  return adreno_gmu::find_chip(chip.chip_id, ArrayView<const StringView>());
}

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Ok: return "ok";
    case IdentifyStatus::NotAdreno: return "no qcom,adreno-<chip id> compatible";
    case IdentifyStatus::NotA8xx: return "not an A8xx chip id";
    case IdentifyStatus::UnknownChip: return "A8xx chip without a Linux catalog entry";
    case IdentifyStatus::NoGmuEntry: return "no GMU catalog entry";
  }
  return "?";
}

IdentifyStatus identify(ArrayView<const StringView> compatibles, Identity* out) {
  *out = Identity{};
  uint32_t chip_id = 0;
  bool found = false;
  for (const StringView compatible : compatibles) {
    if (adreno_gmu::chip_id_from_compatible(compatible, &chip_id)) {
      found = true;
      break;
    }
  }
  if (!found) [[unlikely]] return IdentifyStatus::NotAdreno;
  out->chip_id = chip_id;
  if ((chip_id >> 24) != 0x44) [[unlikely]] return IdentifyStatus::NotA8xx;
  // The device tree carries 0 in the slice nibble; an id with a slice count there (Mesa's form) is not what any binding writes.
  if ((chip_id & 0xf0u) != 0) [[unlikely]] return IdentifyStatus::UnknownChip;
  const ChipInfo* chip = find_chip(chip_id);
  if (!chip) [[unlikely]] return IdentifyStatus::UnknownChip;
  const adreno_gmu::ChipInfo* gmu = gmu_chip(*chip);
  if (!gmu) [[unlikely]] return IdentifyStatus::NoGmuEntry;
  out->chip = chip;
  out->gmu = gmu;
  return IdentifyStatus::Ok;
}

bool is_a8xx_gmu_compatible(StringView compatible) {
  for (const StringView known : kGmuCompatibles) {
    if (compatible == known) return true;
  }
  return false;
}

SpeedBinMatch match_speed_bin(const ChipInfo& chip, uint32_t fuse) {
  for (const adreno_gmu::SpeedBinEntry& entry : chip.speed_bins) {
    if (entry.fuse == fuse) return {true, entry.speed_bin, 1u << entry.speed_bin};
  }
  return {false, 0, 1u << 0};
}

bool is_a850_family(const ChipInfo& chip) { return chip.chip == Chip::A845 || chip.chip == Chip::A850; }
bool writes_cgc_0_pc(const ChipInfo& chip) { return chip.chip == Chip::A830 || chip.chip == Chip::X285 || chip.chip == Chip::X2; }
bool rpmh_stop_bit30(const ChipInfo& chip) { return chip.chip == Chip::A840 || is_a850_family(chip); }
bool has_ifpc(const ChipInfo& chip) { return chip.chip != Chip::X285 && chip.chip != Chip::X2; }
bool has_aqe(const ChipInfo& chip) { return chip.chip != Chip::A810; }
bool has_clx(const ChipInfo& chip) { return chip.chip == Chip::X2 || chip.chip == Chip::A840; }

uint32_t cp_interrupt_pipe_mask(const ChipInfo& chip, Pipe pipe) {
  return (pipe == Pipe::Bv && is_a850_family(chip)) ? kCpInterruptPipeMaskNoRtwrovf : kCpInterruptPipeMask;
}

}  // namespace hardware::adreno_a8xx
