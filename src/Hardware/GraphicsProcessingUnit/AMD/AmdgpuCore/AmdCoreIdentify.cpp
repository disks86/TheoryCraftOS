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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"

namespace hardware::amd_core {

namespace {

// The PCI classes of 1.2 step 2 (base class, sub-class).
constexpr bool accepted_class(uint8_t class_code, uint8_t subclass) {
  return (class_code == 0x03 && (subclass == 0x00 || subclass == 0x80)) | (class_code == 0x12 && subclass == 0x00);
}

struct GcFamily {
  uint32_t first, last;   // inclusive range of ip_version() values
  Family family;
};
// 1.3, one row per contiguous range (10.1.x covers every revision of 10.1).
constexpr GcFamily kGcFamilies[] = {
    {ip_version(9, 0, 1), ip_version(9, 0, 1), Family::kAi},     {ip_version(9, 1, 0), ip_version(9, 1, 0), Family::kRv},
    {ip_version(9, 2, 1), ip_version(9, 2, 1), Family::kAi},     {ip_version(9, 2, 2), ip_version(9, 2, 2), Family::kRv},
    {ip_version(9, 3, 0), ip_version(9, 3, 0), Family::kRv},     {ip_version(9, 4, 0), ip_version(9, 4, 4), Family::kAi},
    {ip_version(9, 5, 0), ip_version(9, 5, 0), Family::kAi},     {ip_version(10, 1, 0), ip_version(10, 1, 255), Family::kNv},
    {ip_version(10, 3, 0), ip_version(10, 3, 0), Family::kNv},   {ip_version(10, 3, 1), ip_version(10, 3, 1), Family::kVgh},
    {ip_version(10, 3, 2), ip_version(10, 3, 2), Family::kNv},   {ip_version(10, 3, 3), ip_version(10, 3, 3), Family::kYc},
    {ip_version(10, 3, 4), ip_version(10, 3, 5), Family::kNv},   {ip_version(10, 3, 6), ip_version(10, 3, 6), Family::kGc10_3_6},
    {ip_version(10, 3, 7), ip_version(10, 3, 7), Family::kGc10_3_7}, {ip_version(11, 0, 0), ip_version(11, 0, 0), Family::kGc11_0_0},
    {ip_version(11, 0, 1), ip_version(11, 0, 1), Family::kGc11_0_1}, {ip_version(11, 0, 2), ip_version(11, 0, 3), Family::kGc11_0_0},
    {ip_version(11, 0, 4), ip_version(11, 0, 4), Family::kGc11_0_1}, {ip_version(11, 5, 0), ip_version(11, 5, 4), Family::kGc11_5_0},
    {ip_version(11, 5, 6), ip_version(11, 5, 6), Family::kGc11_5_0}, {ip_version(11, 7, 0), ip_version(11, 7, 1), Family::kGc11_5_4},
    {ip_version(12, 0, 0), ip_version(12, 0, 1), Family::kGc12_0_0}, {ip_version(12, 1, 0), ip_version(12, 1, 0), Family::kGc12_0_0},
};

constexpr uint32_t kApuGc[] = {
    ip_version(9, 1, 0),  ip_version(9, 2, 2),  ip_version(9, 3, 0),  ip_version(10, 1, 3), ip_version(10, 1, 4), ip_version(10, 3, 1),
    ip_version(10, 3, 3), ip_version(10, 3, 6), ip_version(10, 3, 7), ip_version(11, 0, 1), ip_version(11, 0, 4), ip_version(11, 5, 0),
    ip_version(11, 5, 1), ip_version(11, 5, 2), ip_version(11, 5, 3), ip_version(11, 5, 4), ip_version(11, 5, 6), ip_version(11, 7, 0),
    ip_version(11, 7, 1),
};

constexpr const char* kFamilyNames[] = {"unknown", "SI", "CIK", "VI", "AI", "RV", "NV", "VGH", "YC", "GC_10_3_6", "GC_10_3_7",
                                        "GC_11_0_0", "GC_11_0_1", "GC_11_5_0", "GC_11_5_4", "GC_12_0_0"};
static_assert(sizeof(kFamilyNames) / sizeof(kFamilyNames[0]) == static_cast<uint32_t>(Family::kGc12_0_0) + 1);

}  // namespace

const char* family_name(Family family) {
  const uint32_t index = static_cast<uint32_t>(family);
  return index < sizeof(kFamilyNames) / sizeof(kFamilyNames[0]) ? kFamilyNames[index] : "unknown";
}

const PciEntry* find_pci_entry(uint16_t device) {
  uint32_t low = 0, high = kPciEntryCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t here = kPciEntries[middle].device;
    if (here == device) return &kPciEntries[middle];
    // (an unpredictable branch either way: let the compiler pick the bound with a conditional move)
    const bool below = here < device;
    low = below ? middle + 1 : low;
    high = below ? high : middle;
  }
  return nullptr;
}

bool is_refused_device(uint16_t device) {
  uint32_t low = 0, high = kRefusedDeviceCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t here = kRefusedDevices[middle];
    if (here == device) return true;
    const bool below = here < device;
    low = below ? middle + 1 : low;
    high = below ? high : middle;
  }
  return false;
}

PciMatch match_pci(const PciIdentity& identity) {
  PciMatch match;
  if (identity.vendor != kAmdVendorId) {
    match.kind = MatchKind::kNotAmd;
    return match;
  }
  if (is_refused_device(identity.device)) {
    match.kind = MatchKind::kRefused;
    return match;
  }
  if (const PciEntry* entry = find_pci_entry(identity.device)) {
    match.kind = MatchKind::kTable;
    match.chip = entry->chip;
    match.flags = entry->flags;
    return match;
  }
  if (accepted_class(identity.class_code, identity.subclass)) {
    match.kind = MatchKind::kClass;
    match.chip = Chip::kIpDiscovery;
    return match;
  }
  match.kind = MatchKind::kWrongClass;
  return match;
}

Family family_of_chip(Chip chip) {
  switch (chip) {
    case Chip::kTahiti: case Chip::kPitcairn: case Chip::kOland: case Chip::kVerde: case Chip::kHainan:
      return Family::kSi;
    case Chip::kKaveri: case Chip::kBonaire: case Chip::kHawaii: case Chip::kKabini: case Chip::kMullins:
      return Family::kCik;
    case Chip::kTopaz: case Chip::kTonga: case Chip::kFiji: case Chip::kCarrizo: case Chip::kStoney: case Chip::kPolaris11:
    case Chip::kPolaris10: case Chip::kPolaris12: case Chip::kVegam:
      return Family::kVi;
    case Chip::kVega10: case Chip::kVega12: case Chip::kVega20: case Chip::kArcturus: case Chip::kAldebaran:
      return Family::kAi;
    case Chip::kRaven: case Chip::kRenoir:
      return Family::kRv;
    case Chip::kNavi10: case Chip::kNavi14: case Chip::kNavi12: case Chip::kSiennaCichlid: case Chip::kNavyFlounder:
    case Chip::kDimgreyCavefish: case Chip::kBeigeGoby: case Chip::kCyanSkillfish:
      return Family::kNv;
    case Chip::kYellowCarp:
      return Family::kYc;
    case Chip::kUnknown: case Chip::kIpDiscovery:
      return Family::kUnknown;
  }
  return Family::kUnknown;
}

Family family_of_gc(IpVersion gc) {
  const uint32_t version = gc.base();
  for (const GcFamily& row : kGcFamilies)
    if (version >= row.first && version <= row.last) return row.family;
  return Family::kUnknown;
}

bool gc_is_apu(IpVersion gc) {
  const uint32_t version = gc.base();
  bool apu = false;
  for (const uint32_t entry : kApuGc) apu |= entry == version;
  return apu;
}

bool raven_is_raven2(const PciIdentity& identity) { return identity.revision >= 0x08; }
bool raven_is_picasso(const PciIdentity& identity) { return identity.device == 0x15D8; }
bool cyan_skillfish_is_v2(const PciIdentity& identity) { return identity.device == 0x13FE || identity.device == 0x143F; }

BarLayout bar_layout(Family family) {
  BarLayout layout;
  if (family == Family::kSi) {   // before Bonaire: BAR 2 is the register BAR and there is no doorbell BAR
    layout.registers = 2;
    layout.doorbells = -1;
  }
  return layout;
}

}  // namespace hardware::amd_core
