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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"

namespace hardware::amd_evergreen {
namespace {

constexpr uint32_t index_of(Family family) { return static_cast<uint32_t>(family) - static_cast<uint32_t>(Family::Cedar); }
static_assert(index_of(Family::Aruba) == kFamilyCount - 1);

// 3.4, one row per family in the order of 1.1. Sumo's SIMDs and Aruba's SIMDs, backends, contexts and export sizes depend on the
// device (1.3) and are filled in by identify().
//                      SE pipes tile simd rb  sx ctx cf tcc gprs thr  gs  stack pos smx  col  prim
constexpr ChipConfig kConfigs[kFamilyCount] = {
    {1, 2, 2, 2, 1, 4, 4, 1, 0, 256, 192, 16, 256, 32, 96, 128, 0x40, 0x30, 0x130, 0x02010001},        // Cedar
    {1, 4, 4, 5, 2, 4, 8, 2, 0, 256, 248, 32, 256, 64, 192, 256, 0x100, 0x30, 0x130, 0x02010002},      // Redwood
    {1, 4, 4, 10, 4, 4, 8, 2, 0, 256, 248, 32, 512, 64, 192, 256, 0x100, 0x30, 0x130, 0x02010002},     // Juniper
    {2, 4, 8, 10, 8, 4, 8, 2, 0, 256, 248, 32, 512, 64, 192, 256, 0x100, 0x30, 0x130, 0x02011003},     // Cypress
    {2, 4, 8, 10, 8, 4, 8, 2, 0, 256, 248, 32, 512, 64, 192, 256, 0x100, 0x30, 0x130, 0x02011003},     // Hemlock (as Cypress)
    {1, 2, 2, 2, 1, 4, 4, 1, 0, 256, 192, 16, 256, 32, 96, 128, 0x40, 0x30, 0x130, 0x02010001},        // Palm
    {1, 4, 4, 5, 2, 4, 8, 2, 0, 256, 248, 32, 256, 64, 192, 256, 0x40, 0x30, 0x130, 0x02010002},       // Sumo (SIMDs: 1.3)
    {1, 4, 4, 2, 1, 4, 4, 2, 0, 256, 248, 32, 512, 64, 192, 256, 0x40, 0x30, 0x130, 0x02010002},       // Sumo2
    {2, 4, 8, 7, 8, 4, 8, 2, 0, 256, 248, 32, 512, 64, 192, 256, 0x100, 0x30, 0x130, 0x02011003},      // Barts
    {1, 4, 4, 6, 2, 4, 8, 2, 0, 256, 248, 32, 256, 64, 192, 256, 0x100, 0x30, 0x130, 0x02010002},      // Turks
    {1, 2, 2, 2, 1, 4, 4, 1, 0, 256, 192, 16, 256, 32, 96, 128, 0x40, 0x30, 0x130, 0x02010001},        // Caicos
    {2, 4, 8, 12, 4, 8, 8, 2, 8, 256, 256, 32, 512, 64, 192, 256, 0x100, 0x30, 0x130, 0x02011003},     // Cayman
    {1, 4, 2, 2, 1, 8, 4, 2, 2, 256, 256, 32, 512, 32, 96, 128, 0x40, 0x30, 0x130, 0x12010001},        // Aruba (1.3)
};

constexpr const char* kNames[kFamilyCount] = {"cedar", "redwood", "juniper", "cypress", "hemlock", "palm", "sumo",
                                              "sumo2", "barts",   "turks",   "caicos",  "cayman",  "aruba"};

// 8.1: file names per family; Hemlock uses Cypress's, the Fusion chips share SUMO_rlc.bin, BTC shares BTC_rlc.bin.
struct FirmwareNames {
  const char* pfp;
  const char* me;
  const char* rlc;
  const char* mc;
  const char* smc;
};
constexpr FirmwareNames kFirmware[kFamilyCount] = {
    {"radeon/CEDAR_pfp.bin", "radeon/CEDAR_me.bin", "radeon/CEDAR_rlc.bin", nullptr, "radeon/CEDAR_smc.bin"},
    {"radeon/REDWOOD_pfp.bin", "radeon/REDWOOD_me.bin", "radeon/REDWOOD_rlc.bin", nullptr, "radeon/REDWOOD_smc.bin"},
    {"radeon/JUNIPER_pfp.bin", "radeon/JUNIPER_me.bin", "radeon/JUNIPER_rlc.bin", nullptr, "radeon/JUNIPER_smc.bin"},
    {"radeon/CYPRESS_pfp.bin", "radeon/CYPRESS_me.bin", "radeon/CYPRESS_rlc.bin", nullptr, "radeon/CYPRESS_smc.bin"},
    {"radeon/CYPRESS_pfp.bin", "radeon/CYPRESS_me.bin", "radeon/CYPRESS_rlc.bin", nullptr, "radeon/CYPRESS_smc.bin"},
    {"radeon/PALM_pfp.bin", "radeon/PALM_me.bin", "radeon/SUMO_rlc.bin", nullptr, nullptr},
    {"radeon/SUMO_pfp.bin", "radeon/SUMO_me.bin", "radeon/SUMO_rlc.bin", nullptr, nullptr},
    {"radeon/SUMO2_pfp.bin", "radeon/SUMO2_me.bin", "radeon/SUMO_rlc.bin", nullptr, nullptr},
    {"radeon/BARTS_pfp.bin", "radeon/BARTS_me.bin", "radeon/BTC_rlc.bin", "radeon/BARTS_mc.bin", "radeon/BARTS_smc.bin"},
    {"radeon/TURKS_pfp.bin", "radeon/TURKS_me.bin", "radeon/BTC_rlc.bin", "radeon/TURKS_mc.bin", "radeon/TURKS_smc.bin"},
    {"radeon/CAICOS_pfp.bin", "radeon/CAICOS_me.bin", "radeon/BTC_rlc.bin", "radeon/CAICOS_mc.bin", "radeon/CAICOS_smc.bin"},
    {"radeon/CAYMAN_pfp.bin", "radeon/CAYMAN_me.bin", "radeon/CAYMAN_rlc.bin", "radeon/CAYMAN_mc.bin", "radeon/CAYMAN_smc.bin"},
    {"radeon/ARUBA_pfp.bin", "radeon/ARUBA_me.bin", "radeon/ARUBA_rlc.bin", nullptr, nullptr},
};

// 8.1: SMC bytes copied to SRAM (0 for the IGPs).
constexpr uint32_t kSmcBytes[kFamilyCount] = {0x5D50, 0x5F0A, 0x5F1F, 0x61F7, 0x61F7, 0, 0, 0, 0x6107, 0x605B, 0x5FBD, 0x79EC, 0};

// 13.1.
constexpr uint32_t kUvdChipIds[kFamilyCount] = {0x0100000B, 0x0100000A, 0x01000009, 0x01000008, 0x01000008, 0x0100000E, 0x0100000C,
                                                0x0100000C, 0x01000010, 0x01000011, 0x01000012, 0x0100000F, 0x01000017};

// 1.1.
constexpr uint8_t kCrtcs[kFamilyCount] = {4, 6, 6, 6, 6, 2, 2, 2, 6, 6, 4, 6, 4};

// 1.3: the Aruba configurations by device ID.
constexpr uint16_t kAruba6[] = {0x9900, 0x9901, 0x9905, 0x9906, 0x9907, 0x9908, 0x9909, 0x990B, 0x990C,
                                0x990F, 0x9910, 0x9917, 0x9999, 0x999C};
constexpr uint16_t kAruba4[] = {0x9903, 0x9904, 0x990A, 0x990D, 0x990E, 0x9913, 0x9918, 0x999D};
constexpr uint16_t kAruba3[] = {0x9919, 0x9990, 0x9991, 0x9994, 0x9995, 0x9996, 0x999A, 0x99A0};

bool listed(ArrayView<const uint16_t> ids, uint16_t device) {
  bool found = false;
  for (const uint16_t id : ids) found |= id == device;
  return found;
}

}  // namespace

bool AmdEvergreenChip::identify(uint16_t device_id, AmdEvergreenChip* out) {
  // Binary search over the generated table (172 rows of 4 bytes: a few lines).
  ArrayView<const tables::DeviceRow> rows(tables::kDevices);
  uint64_t low = 0, high = rows.size();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (rows[middle].device < device_id) low = middle + 1;
    else high = middle;
  }
  if (low >= rows.size() || rows[low].device != device_id) return false;
  const tables::DeviceRow& row = rows[low];
  if (row.family >= kFamilyCount) [[unlikely]] return false;
  AmdEvergreenChip chip;
  chip.family_ = static_cast<Family>(static_cast<uint32_t>(Family::Cedar) + row.family);
  chip.device_ = device_id;
  chip.mobility_ = row.mobility != 0;
  chip.igp_ = row.igp != 0;
  chip.config_ = kConfigs[row.family];
  if (chip.is(Family::Sumo)) {
    if (device_id == 0x9648) chip.config_.simds_per_se = 3;
    else if (device_id == 0x9647 || device_id == 0x964A) chip.config_.simds_per_se = 4;
    else chip.config_.simds_per_se = 5;
  } else if (chip.is(Family::Aruba)) {
    const bool six = listed(kAruba6, device_id), four = listed(kAruba4, device_id), three = listed(kAruba3, device_id);
    const bool big = six || four;
    chip.config_.simds_per_se = six ? 6 : four ? 4 : three ? 3 : 2;
    chip.config_.backends = big ? 2 : 1;
    chip.config_.hw_contexts = big ? 8 : 4;
    chip.config_.export_colour = big ? 256 : 128;
    chip.config_.export_position = big ? 64 : 32;
    chip.config_.export_smx = big ? 192 : 96;
  }
  *out = chip;
  return true;
}

const char* AmdEvergreenChip::name() const { return kNames[index_of(family_)]; }

amd_radeon::AmdRadeonChip AmdEvergreenChip::radeon(bool pcie) const {
  uint32_t flags = (mobility_ ? amd_radeon::flag::kMobility : 0) | (igp_ ? amd_radeon::flag::kIgp : 0);
  amd_radeon::DeviceEntry entry;
  if (amd_radeon::find_device(device_, &entry)) flags = entry.flags & amd_radeon::flag::kTableFlags;
  flags |= pcie ? amd_radeon::flag::kPcie : amd_radeon::flag::kPci;
  return amd_radeon::AmdRadeonChip(family_, flags, device_);
}

bool AmdEvergreenChip::has_vertex_cache() const {
  return !(is(Family::Cedar) || is(Family::Palm) || is(Family::Sumo) || is(Family::Sumo2) || is(Family::Caicos));
}

uint32_t AmdEvergreenChip::crtc_count() const { return kCrtcs[index_of(family_)]; }

bool AmdEvergreenChip::devastator() const {
  if (!is(Family::Aruba)) return false;
  const uint16_t d = device_;
  return d == 0x9900 || d == 0x9901 || (d >= 0x9903 && d <= 0x990F) || d == 0x9910 || d == 0x9913 || d == 0x9917 || d == 0x9918;
}

bool AmdEvergreenChip::l0s_allowed() const {
  // 15.5: not on Cypress, Hemlock, Juniper, Redwood, Cedar, Sumo, Sumo2, Palm and Aruba; so only on BTC and Cayman.
  return btc() || is(Family::Cayman);
}

AmdEvergreenChip::GoldenTables AmdEvergreenChip::golden_tables() const {
  using namespace tables;
  GoldenTables out;
  auto add = [&out](ArrayView<const GoldenEntry> table) { out.table[out.count++] = table; };
  switch (family_) {
    case Family::Cypress:
    case Family::Hemlock: add(kEvergreenGoldenRegisters); add(kEvergreenGoldenRegisters2); add(kCypressMgcgInit); break;
    case Family::Juniper: add(kEvergreenGoldenRegisters); add(kEvergreenGoldenRegisters2); add(kJuniperMgcgInit); break;
    case Family::Redwood: add(kEvergreenGoldenRegisters); add(kEvergreenGoldenRegisters2); add(kRedwoodMgcgInit); break;
    case Family::Cedar: add(kCedarGoldenRegisters); add(kEvergreenGoldenRegisters2); add(kCedarMgcgInit); break;
    case Family::Palm: add(kWrestlerGoldenRegisters); break;
    case Family::Sumo: add(kSupersumoGoldenRegisters); break;
    case Family::Sumo2: add(kSupersumoGoldenRegisters); add(kSumoGoldenRegisters); break;
    case Family::Barts: add(kBartsGoldenRegisters); break;
    case Family::Turks: add(kTurksGoldenRegisters); break;
    case Family::Caicos: add(kCaicosGoldenRegisters); break;
    case Family::Cayman: add(kCaymanGoldenRegisters); add(kCaymanGoldenRegisters2); break;
    case Family::Aruba:
      if (devastator()) add(kDvstGoldenRegisters);
      else add(kScrapperGoldenRegisters);
      add(kDvstGoldenRegisters2);
      break;
    default: break;
  }
  return out;
}

const char* AmdEvergreenChip::firmware_name(FirmwareImage image) const {
  const FirmwareNames& names = kFirmware[index_of(family_)];
  switch (image) {
    case FirmwareImage::Pfp: return names.pfp;
    case FirmwareImage::Me: return names.me;
    case FirmwareImage::Rlc: return names.rlc;
    case FirmwareImage::Mc: return names.mc;
    case FirmwareImage::Smc: return names.smc;
  }
  return nullptr;
}

uint32_t AmdEvergreenChip::firmware_size(FirmwareImage image) const {
  const bool aruba = is(Family::Aruba), cayman = is(Family::Cayman);
  switch (image) {
    case FirmwareImage::Pfp: return cayman_path() ? 2176 : 1120;
    case FirmwareImage::Me: return cayman_path() ? 2176 : 1376;
    case FirmwareImage::Rlc: return aruba ? 1536 : cayman ? 1024 : 768;
    case FirmwareImage::Mc: return cayman ? 6037 : btc() ? 6024 : 0;
    case FirmwareImage::Smc: return kSmcBytes[index_of(family_)];
  }
  return 0;
}

ArrayView<const uint32_t> AmdEvergreenChip::smc_vectors() const {
  using namespace tables;
  switch (family_) {
    case Family::Cedar: return kCedarSmcVectors;
    case Family::Redwood: return kRedwoodSmcVectors;
    case Family::Juniper: return kJuniperSmcVectors;
    case Family::Cypress:
    case Family::Hemlock: return kCypressSmcVectors;
    case Family::Barts: return kBartsSmcVectors;
    case Family::Turks: return kTurksSmcVectors;
    case Family::Caicos: return kCaicosSmcVectors;
    case Family::Cayman: return kCaymanSmcVectors;
    default: return {};
  }
}

uint32_t AmdEvergreenChip::uvd_chip_id() const { return kUvdChipIds[index_of(family_)]; }

}  // namespace hardware::amd_evergreen
