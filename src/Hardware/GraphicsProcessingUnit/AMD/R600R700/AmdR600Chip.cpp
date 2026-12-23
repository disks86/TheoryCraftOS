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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PciIds.inc"

// The families of this document in section 1.1 order (the order of amd_radeon::Family too).
constexpr uint32_t family_index(Family family) { return static_cast<uint32_t>(family) - static_cast<uint32_t>(Family::R600); }
constexpr uint32_t kFamilies = 12;
static_assert(family_index(Family::RV740) == kFamilies - 1);

// Section 3.4, in family order: R600, RV610, RV630, RV670, RV620, RV635, RS780, RS880, RV770, RV730, RV710, RV740.
constexpr AmdR600Capacity kCapacity[kFamilies] = {
    {4, 8, 4, 4, 256, 192, 256, 8, 16, 2},   // R600
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 1},    // RV610
    {2, 2, 3, 1, 128, 192, 128, 8, 4, 2},    // RV630
    {4, 4, 4, 4, 192, 192, 256, 8, 16, 2},   // RV670
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 1},    // RV620
    {2, 2, 3, 1, 128, 192, 128, 8, 4, 2},    // RV635
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 1},    // RS780
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 1},    // RS880
    {4, 8, 10, 4, 256, 248, 512, 8, 32, 2},  // RV770
    {2, 4, 8, 2, 128, 248, 256, 8, 32, 2},   // RV730
    {2, 2, 2, 1, 256, 192, 256, 4, 16, 1},   // RV710
    {4, 4, 8, 4, 256, 248, 512, 8, 32, 2},   // RV740
};

// Section 7.6. RV730's position and SMX sizes are the overriding values (16 and 240), not the table values 32 and 224.
constexpr AmdR600ExportSizes kExport770 = {128, 16, 112, 7, 0xF9, 0x30, 0x130};
constexpr AmdR600ExportSizes kExport730 = {256, 16, 240, 7, 0xF9, 0x30, 0x130};
constexpr AmdR600ExportSizes kExport710 = {128, 16, 112, 7, 0x40, 0x30, 0x130};
constexpr AmdR600ExportSizes kExport740 = {256, 16, 240, 7, 0x100, 0x30, 0x130};

constexpr const char* kFamilyNames[kFamilies] = {"R600",  "RV610", "RV630", "RV670", "RV620", "RV635",
                                                 "RS780", "RS880", "RV770", "RV730", "RV710", "RV740"};

// Section 8.1.
constexpr AmdR600FirmwareNames kFirmware[kFamilies] = {
    {"radeon/R600_pfp.bin", "radeon/R600_me.bin", "radeon/R600_rlc.bin", nullptr, nullptr},
    {"radeon/RV610_pfp.bin", "radeon/RV610_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/R600_uvd.bin"},
    {"radeon/RV630_pfp.bin", "radeon/RV630_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/R600_uvd.bin"},
    {"radeon/RV670_pfp.bin", "radeon/RV670_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/R600_uvd.bin"},
    {"radeon/RV620_pfp.bin", "radeon/RV620_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/R600_uvd.bin"},
    {"radeon/RV635_pfp.bin", "radeon/RV635_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/R600_uvd.bin"},
    {"radeon/RS780_pfp.bin", "radeon/RS780_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/RS780_uvd.bin"},
    {"radeon/RS780_pfp.bin", "radeon/RS780_me.bin", "radeon/R600_rlc.bin", nullptr, "radeon/RS780_uvd.bin"},
    {"radeon/RV770_pfp.bin", "radeon/RV770_me.bin", "radeon/R700_rlc.bin", "radeon/RV770_smc.bin", "radeon/RV770_uvd.bin"},
    {"radeon/RV730_pfp.bin", "radeon/RV730_me.bin", "radeon/R700_rlc.bin", "radeon/RV730_smc.bin", "radeon/RV710_uvd.bin"},
    {"radeon/RV710_pfp.bin", "radeon/RV710_me.bin", "radeon/R700_rlc.bin", "radeon/RV710_smc.bin", "radeon/RV710_uvd.bin"},
    {"radeon/RV730_pfp.bin", "radeon/RV730_me.bin", "radeon/R700_rlc.bin", "radeon/RV740_smc.bin", "radeon/RV710_uvd.bin"},
};

bool listed(const uint16_t* ids, uint32_t count, uint16_t device) {
  for (uint32_t i = 0; i < count; ++i)
    if (ids[i] == device) return true;
  return false;
}

// Section 5.2, plus MC_CITF_CNTL (7.4, 0x25C0 on R7xx) and the DMA bit of SRBM_SOFT_RESET.
constexpr uint32_t kMcCitfCntlR7xx = 0x25C0;
constexpr AmdR600GenerationRegisters kRegisters6 = {
    r6::kVmContext0ProtectionFaultDefaultAddr, r6::kVmContext0PageTableBaseAddr, r6::kVmContext0PageTableStartAddr,
    r6::kVmContext0PageTableEndAddr, r6::kMcVmFbLocation, r6::kMcVmAgpTop, r6::kMcVmAgpBot, r6::kMcVmAgpBase,
    r6::kMcVmSystemApertureLowAddr, r6::kMcVmSystemApertureHighAddr, r6::kMcVmSystemApertureDefaultAddr, r6::kRamcfg,
    rv6xx_pm::kCitfCntl, r6::kDmaTilingConfig, r6::kSrbmSoftReset_SoftResetDma.mask(), r6::kSxDebug_1, r6::kCgUpllFuncCntl,
    r6::kCgUpllFuncCntl_2, 0, r6::kCgThermalStatus, r6::kCgThermalInt,
};
constexpr AmdR600GenerationRegisters kRegisters7 = {
    r7::kVmContext0ProtectionFaultDefaultAddr, r7::kVmContext0PageTableBaseAddr, r7::kVmContext0PageTableStartAddr,
    r7::kVmContext0PageTableEndAddr, r7::kMcVmFbLocation, r7::kMcVmAgpTop, r7::kMcVmAgpBot, r7::kMcVmAgpBase,
    r7::kMcVmSystemApertureLowAddr, r7::kMcVmSystemApertureHighAddr, r7::kMcVmSystemApertureDefaultAddr, r7::kMcArbRamcfg,
    kMcCitfCntlR7xx, r7::kDmaTilingConfig, r6::kSrbmSoftReset_Rv770SoftResetDma.mask(), r7::kSxDebug_1, r7::kCgUpllFuncCntl,
    r7::kCgUpllFuncCntl_2, r7::kCgUpllFuncCntl_3, r7::kCgMultThermalStatus, r7::kCgThermalInt,
};

}  // namespace

const AmdR600GenerationRegisters& generation_registers(AmdR600Generation generation) {
  return generation == AmdR600Generation::R7xx ? kRegisters7 : kRegisters6;
}

uint32_t AmdR600Chip::row_count() { return kDeviceRowCount; }

bool AmdR600Chip::row_at(uint32_t index, AmdR600DeviceRow* out) {
  if (index >= kDeviceRowCount) return false;
  *out = kDeviceRows[index];
  return true;
}

bool AmdR600Chip::find_row(uint16_t device_id, AmdR600DeviceRow* out) {
  uint32_t low = 0, high = kDeviceRowCount;   // the rows are sorted by id
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t here = kDeviceRows[middle].device;
    if (here == device_id) {
      *out = kDeviceRows[middle];
      return true;
    }
    if (here < device_id) low = middle + 1;
    else high = middle;
  }
  return false;
}

bool AmdR600Chip::identify(const AmdR600ProbeFacts& facts, AmdR600Chip* out) {
  AmdR600DeviceRow row;
  if (!find_row(facts.device_id, &row)) return false;
  AmdR600Chip chip;
  chip.family_ = row.family;
  chip.device_ = row.device;
  chip.mobility_ = row.mobility;
  chip.igp_ = row.igp;
  chip.product_ = row.product;
  // Section 4: an AGP capability makes the board AGP, else PCI Express or plain PCI (IGPs sit on the chipset's internal bus).
  chip.agp_ = facts.agp_capability && !row.igp;
  chip.pcie_ = !chip.agp_ && facts.pcie_capability;
  uint32_t flags = amd_radeon::flag::kNewMemoryMap;
  if (row.mobility) flags |= amd_radeon::flag::kMobility;
  if (row.igp) flags |= amd_radeon::flag::kIgp;
  flags |= chip.agp_ ? amd_radeon::flag::kAgp : chip.pcie_ ? amd_radeon::flag::kPcie : amd_radeon::flag::kPci;
  chip.radeon_ = amd_radeon::AmdRadeonChip(row.family, flags, row.device, facts.subsystem_vendor, facts.subsystem_device);
  *out = chip;
  return true;
}

AmdR600Chip AmdR600Chip::for_tests(Family family, uint16_t device_id, bool igp, bool agp, bool pcie) {
  AmdR600Chip chip;
  chip.family_ = family;
  chip.device_ = device_id;
  chip.igp_ = igp;
  chip.agp_ = agp;
  chip.pcie_ = !agp && pcie;
  chip.product_ = "test board";
  uint32_t flags = amd_radeon::flag::kNewMemoryMap | (igp ? amd_radeon::flag::kIgp : 0);
  flags |= chip.agp_ ? amd_radeon::flag::kAgp : chip.pcie_ ? amd_radeon::flag::kPcie : amd_radeon::flag::kPci;
  chip.radeon_ = amd_radeon::AmdRadeonChip(family, flags, device_id);
  return chip;
}

const char* AmdR600Chip::family_name() const { return kFamilyNames[family_index(family_)]; }

AmdR600Display AmdR600Chip::display() const {
  if (family_ >= Family::RV730) return AmdR600Display::Dce32;
  if (family_ >= Family::RV620) return AmdR600Display::Dce3;
  return AmdR600Display::Dce2;
}

AmdR600Uvd AmdR600Chip::uvd() const {
  if (is(Family::R600)) return AmdR600Uvd::None;
  if (is(Family::RS780) || is(Family::RS880)) {
    static constexpr uint16_t kNoUvd[] = {0x9616, 0x9611, 0x9613, 0x9711, 0x9713};
    if (listed(kNoUvd, sizeof(kNoUvd) / sizeof(kNoUvd[0]), device_)) return AmdR600Uvd::None;
  }
  // Section 13.1: UVD 1.0 on RV610 to RS880 and RV770; UVD 2.2 on RV710, RV730, RV740.
  return family_ >= Family::RV730 ? AmdR600Uvd::V2_2 : AmdR600Uvd::V1_0;
}

bool AmdR600Chip::has_vertex_cache() const {
  return !(is(Family::RV610) || is(Family::RV620) || is(Family::RS780) || is(Family::RS880) || is(Family::RV710));
}

bool AmdR600Chip::dual_gpu_board() const {
  static constexpr uint16_t kX2[] = {0x9441, 0x9443, 0x944B, 0x9506, 0x9509, 0x950F};
  return listed(kX2, sizeof(kX2) / sizeof(kX2[0]), device_);
}

AmdR600Capacity AmdR600Chip::capacity() const { return kCapacity[family_index(family_)]; }

AmdR600ExportSizes AmdR600Chip::export_sizes() const {
  switch (family_) {
    case Family::RV770: return kExport770;
    case Family::RV730: return kExport730;
    case Family::RV710: return kExport710;
    case Family::RV740: return kExport740;
    default: return AmdR600ExportSizes{};
  }
}

uint32_t AmdR600Chip::wavefront_size() const {
  switch (family_) {
    case Family::RV610:
    case Family::RV620:
    case Family::RS780:
    case Family::RS880: return 16;
    case Family::RV630:
    case Family::RV635:
    case Family::RV730:
    case Family::RV710: return 32;
    default: return 64;   // R600, RV670, RV770, RV740
  }
}

AmdR600FirmwareNames AmdR600Chip::firmware_names() const {
  AmdR600FirmwareNames names = kFirmware[family_index(family_)];
  if (uvd() == AmdR600Uvd::None) names.uvd = nullptr;   // the IGPs without UVD
  return names;
}

AmdR600FirmwareSizes AmdR600Chip::firmware_sizes() const {
  AmdR600FirmwareSizes sizes{};
  if (r7xx()) {
    sizes.pfp_bytes = 848 * 4;
    sizes.me_bytes = 1360 * 4;
    sizes.rlc_bytes = 1024 * 4;
  } else {
    sizes.pfp_bytes = 576 * 4;
    sizes.me_bytes = 5376 * 4;
    sizes.rlc_bytes = 768 * 4;
  }
  switch (family_) {
    case Family::RV770: sizes.smc_bytes = 0x410D; break;
    case Family::RV730: sizes.smc_bytes = 0x412C; break;
    case Family::RV710: sizes.smc_bytes = 0x3F1F; break;
    case Family::RV740: sizes.smc_bytes = 0x41C5; break;
    default: break;
  }
  return sizes;
}

}  // namespace hardware::amd_r600
