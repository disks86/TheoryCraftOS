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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"

namespace hardware::amd_radeon {
namespace {

constexpr DeviceEntry kDevices[] = {
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPciIds.inc"
};
static_assert(sizeof(kDevices) / sizeof(kDevices[0]) == kDeviceCount);

constexpr bool sorted_and_valid() {
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    if (kDevices[i].family >= kFamilyCount || (kDevices[i].flags & ~flag::kTableFlags) != 0) return false;
    if (i > 0 && kDevices[i - 1].device >= kDevices[i].device) return false;
  }
  return true;
}
static_assert(sorted_and_valid(), "the generated table must be sorted by device ID and hold only table flags");

constexpr const char* kFamilyNames[kFamilyCount] = {
    "R100",   "RV100",  "RS100",   "RV200",   "RS200",   "R200",    "RV250",   "RS300",   "RV280",    "R300",   "R350",
    "RV350",  "RV380",  "R420",    "R423",    "RV410",   "RS400",   "RS480",   "RS600",   "RS690",    "RS740",  "RV515",
    "R520",   "RV530",  "RV560",   "RV570",   "R580",    "R600",    "RV610",   "RV630",   "RV670",    "RV620",  "RV635",
    "RS780",  "RS880",  "RV770",   "RV730",   "RV710",   "RV740",   "CEDAR",   "REDWOOD", "JUNIPER",  "CYPRESS", "HEMLOCK",
    "PALM",   "SUMO",   "SUMO2",   "BARTS",   "TURKS",   "CAICOS",  "CAYMAN",  "ARUBA",   "TAHITI",   "PITCAIRN", "VERDE",
    "OLAND",  "HAINAN", "BONAIRE", "KAVERI",  "KABINI",  "HAWAII",  "MULLINS",
};

struct SubsystemQuirk {
  uint16_t device, vendor, subsystem;
};
// Section 16: hybrid-graphics laptops that must not use ATPX runtime power-off.
constexpr SubsystemQuirk kPxQuirks[] = {
    {0x6760, 0x1025, 0x0672}, {0x6741, 0x1043, 0x108c}, {0x6840, 0x1043, 0x2122}, {0x6741, 0x1043, 0x2122}, {0x6840, 0x1043, 0x2123},
};
// Section 15.2: boards on which DPM is not chosen automatically.
constexpr SubsystemQuirk kDpmQuirks[] = {{0x6759, 0x1682, 0x3195}, {0x6840, 0x1179, 0xfb81}};
// Section 14: RS690-class device 0x791f boards that are known to work with MSI.
constexpr SubsystemQuirk kMsiQuirks[] = {{0x791f, 0x103c, 0x30c2}, {0x791f, 0x1028, 0x01fc}, {0x791f, 0x1028, 0x01fd}, {0x791f, 0x107b, 0x0185}};

template <uint64_t N>
bool listed(const SubsystemQuirk (&list)[N], uint16_t device, uint16_t vendor, uint16_t subsystem) {
  for (const SubsystemQuirk& quirk : list) {
    if (quirk.device == device && quirk.vendor == vendor && quirk.subsystem == subsystem) return true;
  }
  return false;
}

template <uint64_t N>
bool any_of(const uint16_t (&list)[N], uint16_t value) {
  for (uint16_t entry : list) {
    if (entry == value) return true;
  }
  return false;
}

}  // namespace

const char* family_name(Family family) {
  const uint32_t index = static_cast<uint32_t>(family);
  return index < kFamilyCount ? kFamilyNames[index] : "unknown";
}

bool find_device(uint16_t device_id, DeviceEntry* out) {
  uint32_t low = 0, high = kDeviceCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    const uint16_t here = kDevices[middle].device;
    if (here == device_id) {
      *out = kDevices[middle];
      return true;
    }
    low = here < device_id ? middle + 1 : low;
    high = here < device_id ? high : middle;
  }
  return false;
}

bool device_at(uint32_t index, DeviceEntry* out) {
  if (index >= kDeviceCount) return false;
  *out = kDevices[index];
  return true;
}

bool AmdRadeonChip::identify(const ProbeFacts& facts, AmdRadeonChip* out) {
  DeviceEntry entry{};
  if (!find_device(facts.device_id, &entry)) return false;
  AmdRadeonChip chip(static_cast<Family>(entry.family), entry.flags, facts.device_id, facts.subsystem_vendor, facts.subsystem_device);
  // 7.1 step 1: the bus flag. An IGP of RS400 and later is never AGP, whatever the bridge says.
  const bool agp = facts.agp_capability && !(chip.igp() && chip.at_least(Family::RS400));
  chip.flags_ |= agp ? flag::kAgp : facts.pcie_capability ? flag::kPcie : flag::kPci;
  if (facts.atpx && !px_quirk(facts.device_id, facts.subsystem_vendor, facts.subsystem_device)) chip.flags_ |= flag::kPx;
  *out = chip;
  return true;
}

void AmdRadeonChip::drop_agp(bool pcie_capability) {
  flags_ &= ~(flag::kAgp | flag::kPcie | flag::kPci);
  flags_ |= pcie_capability ? flag::kPcie : flag::kPci;
}

bool AmdRadeonChip::rv100_class() const {
  return is(Family::RV100) || is(Family::RV200) || is(Family::RS100) || is(Family::RS200) || is(Family::RV250) || is(Family::RV280) ||
         is(Family::RS300);
}

bool AmdRadeonChip::r300_class() const {
  return is(Family::R300) || is(Family::RV350) || is(Family::R350) || is(Family::RV380) || is(Family::R420) || is(Family::R423) ||
         is(Family::RV410) || is(Family::RS400) || is(Family::RS480);
}

bool AmdRadeonChip::x2_board() const {
  static constexpr uint16_t kX2[] = {0x9441, 0x9443, 0x944B, 0x9506, 0x9509, 0x950F, 0x689C, 0x689D};
  return any_of(kX2, device_);
}

bool AmdRadeonChip::lombok() const {
  static constexpr uint16_t kLombok[] = {0x6849, 0x6850, 0x6858, 0x6859, 0x6840, 0x6841, 0x6842, 0x6843};
  return any_of(kLombok, device_);
}

uint32_t AmdRadeonChip::crtc_count() const {
  // Section 1, "Number of CRTCs and engines per family".
  if (has(flag::kSingleCrtc)) return 1;
  switch (family_) {
    case Family::Cedar:
    case Family::Caicos:
    case Family::Aruba:
    case Family::Kaveri: return 4;
    case Family::Redwood:
    case Family::Juniper:
    case Family::Cypress:
    case Family::Hemlock:
    case Family::Barts:
    case Family::Turks:
    case Family::Cayman:
    case Family::Tahiti:
    case Family::Pitcairn:
    case Family::Verde:
    case Family::Bonaire:
    case Family::Hawaii: return 6;
    case Family::Hainan: return 0;
    default: return 2;   // R100 to RV740, Palm, Sumo, Sumo2, Oland, Kabini, Mullins
  }
}

bool AmdRadeonChip::has_uvd() const {
  if (before(Family::RV610) || is(Family::Hainan)) return false;
  if (is(Family::RS780) || is(Family::RS880)) {
    static constexpr uint16_t kNoUvd[] = {0x9616, 0x9611, 0x9613, 0x9711, 0x9713};
    return !any_of(kNoUvd, device_);
  }
  return true;
}

bool AmdRadeonChip::has_vce() const {
  if (is(Family::Aruba) || is(Family::Tahiti) || is(Family::Pitcairn) || is(Family::Verde)) return true;
  return at_least(Family::Bonaire);
}

uint32_t AmdRadeonChip::dma_address_bits() const {
  if (agp()) return 32;
  if (has(flag::kPci) && family_ <= Family::RS740) return 32;   // plain PCI chips up to RS740
  return 40;
}

uint32_t AmdRadeonChip::gpu_address_bits() const {
  if (at_least(Family::Cayman)) return 40;
  if (at_least(Family::Cedar)) return 36;
  return 32;
}

uint32_t AmdRadeonChip::default_gart_mib() const {
  if (at_least(Family::Tahiti)) return 2048;
  if (at_least(Family::RV770)) return 1024;
  return 512;
}

InterruptMode AmdRadeonChip::interrupt_mode() const {
  if (before(Family::RV380) || agp()) return InterruptMode::Legacy;
  if (listed(kMsiQuirks, device_, subsystem_vendor_, subsystem_device_)) return InterruptMode::Msi;
  if (is(Family::RS690)) return InterruptMode::Msi;
  if (is(Family::RV515)) return InterruptMode::Legacy;
  if (igp()) return at_least(Family::Palm) ? InterruptMode::Msi : InterruptMode::Legacy;
  return InterruptMode::Msi;
}

bool AmdRadeonChip::px_quirk(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  return listed(kPxQuirks, device_id, subsystem_vendor, subsystem_device);
}

bool AmdRadeonChip::dpm_quirk(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  return listed(kDpmQuirks, device_id, subsystem_vendor, subsystem_device);
}

PowerMethod AmdRadeonChip::power_method(DpmRequest request, bool rlc_firmware, bool smc_firmware, bool dynpm_requested) const {
  const PowerMethod without_dpm = dynpm_requested ? PowerMethod::DynamicProfile : PowerMethod::Profile;
  if (before(Family::RV610)) return without_dpm;                          // R600 and older: profile only
  if (!rlc_firmware) return without_dpm;
  if (at_least(Family::RV770) && !igp() && !smc_firmware) return without_dpm;
  const bool opt_in = before(Family::RV730);                               // RV6xx, RS780, RS880, RV770
  if (opt_in) return request == DpmRequest::On ? PowerMethod::Dpm : without_dpm;
  if (request == DpmRequest::Off) return without_dpm;
  if (request == DpmRequest::Automatic && dpm_quirk(device_, subsystem_vendor_, subsystem_device_)) return without_dpm;
  return PowerMethod::Dpm;
}

bool AmdRadeonChip::writeback_enabled() const {
  if (at_least(Family::Palm)) return true;
  return !agp() && at_least(Family::R300);
}

bool AmdRadeonChip::writeback_events() const { return writeback_enabled() && at_least(Family::R600); }

VmGeometry vm_geometry(uint32_t requested_gib, int32_t requested_block) {
  VmGeometry geometry;
  uint32_t size = requested_gib == 0 ? 8 : requested_gib;
  const bool power_of_two = size != 0 && (size & (size - 1)) == 0;
  if (!power_of_two || size > 1024) [[unlikely]] size = 4;
  geometry.size_gib = size;
  const uint32_t bits = static_cast<uint32_t>(__builtin_ctz(size)) + 18;
  uint32_t block = 0;
  if (requested_block < 0) {
    block = size <= 8 ? bits - 9 : (bits + 3) / 2;
  } else if (requested_block < 9) {
    block = 9;
  } else if (requested_block > 24 || (uint64_t{1} << requested_block) > uint64_t{size} * 1024) {
    block = 9;
  } else {
    block = static_cast<uint32_t>(requested_block);
  }
  geometry.block_size = block;
  geometry.max_pfn = uint64_t{size} << 18;
  return geometry;
}

uint32_t gart_size_mib(const AmdRadeonChip& chip, uint32_t requested_mib) {
  const bool power_of_two = requested_mib != 0 && (requested_mib & (requested_mib - 1)) == 0;
  return power_of_two && requested_mib >= 32 ? requested_mib : chip.default_gart_mib();
}

}  // namespace hardware::amd_radeon
