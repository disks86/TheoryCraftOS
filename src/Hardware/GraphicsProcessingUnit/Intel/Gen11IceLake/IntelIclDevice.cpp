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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"

namespace hardware::intel_icl {
namespace {

constexpr uint16_t kIntelVendor = 0x8086;

using P = IclPlatform;
using G = GtLevel;

// Section 1. Elkhart and Jasper Lake: one slice of the listed subslices; their L3 has 4 banks.
constexpr IclDeviceId kDevices[] = {
    {0x8A50, P::IceLake, G::Gt2, 8, 8, 8, true, "HD Graphics"},
    {0x8A51, P::IceLake, G::Gt2, 8, 8, 8, false, "Iris Plus Graphics"},
    {0x8A52, P::IceLake, G::Gt2, 8, 8, 8, true, "Iris Plus Graphics"},
    {0x8A53, P::IceLake, G::Gt2, 8, 8, 8, true, "Iris Plus Graphics"},
    {0x8A54, P::IceLake, G::Gt1_5, 6, 8, 6, true, "Iris Plus Graphics"},
    {0x8A56, P::IceLake, G::Gt1, 4, 8, 6, true, "UHD Graphics"},
    {0x8A57, P::IceLake, G::Gt1_5, 6, 8, 6, true, "HD Graphics"},
    {0x8A58, P::IceLake, G::Gt1, 4, 8, 6, true, "UHD Graphics"},
    {0x8A59, P::IceLake, G::Gt1_5, 6, 8, 6, true, "HD Graphics"},
    {0x8A5A, P::IceLake, G::Gt1_5, 6, 8, 6, true, "Iris Plus Graphics"},
    {0x8A5B, P::IceLake, G::Gt1, 4, 8, 6, true, "HD Graphics"},
    {0x8A5C, P::IceLake, G::Gt1_5, 6, 8, 6, true, "Iris Plus Graphics"},
    {0x8A5D, P::IceLake, G::Gt1, 4, 8, 6, false, "HD Graphics"},
    // Topology unknown (document 19): the Ice Lake maximum, corrected by the fuses.
    {0x8A70, P::IceLake, G::Unknown, 8, 8, 0, true, "HD Graphics"},
    {0x8A71, P::IceLake, G::Gt0_5, 1, 8, 6, true, "HD Graphics"},
    {0x4541, P::ElkhartLake, G::Unknown, 2, 4, 4, false, ""},
    {0x4551, P::ElkhartLake, G::Unknown, 4, 4, 4, false, ""},
    {0x4555, P::ElkhartLake, G::Unknown, 2, 8, 4, false, ""},
    {0x4557, P::ElkhartLake, G::Unknown, 4, 5, 4, false, ""},
    {0x4570, P::ElkhartLake, G::Unknown, 4, 8, 4, false, ""},
    {0x4571, P::ElkhartLake, G::Unknown, 4, 8, 4, false, ""},
    {0x4E51, P::JasperLake, G::Unknown, 4, 4, 4, false, ""},
    {0x4E55, P::JasperLake, G::Unknown, 2, 8, 4, false, ""},
    {0x4E57, P::JasperLake, G::Unknown, 4, 5, 4, false, ""},
    {0x4E61, P::JasperLake, G::Unknown, 4, 6, 4, false, ""},
    {0x4E71, P::JasperLake, G::Unknown, 4, 8, 4, false, ""},
};
constexpr uint32_t kDeviceCount = sizeof(kDevices) / sizeof(kDevices[0]);
static_assert(kDeviceCount == 26, "section 1 lists 15 + 6 + 5 IDs");

// Section 1: display controllers, class 0x03, subclass 0x00 (boot display) or 0x80; matched with any subclass.
consteval auto make_matches() {
  struct Table {
    driver::PciMatch entries[kDeviceCount];
  } table{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) table.entries[i] = driver::PciMatch{kIntelVendor, kDevices[i].device_id, 0xFFFF, 0x03, 0xFF};
  return table;
}
constexpr auto kMatchTable = make_matches();

constexpr uint32_t kAllEngines = engine_bit(IclEngine::Rcs0) | engine_bit(IclEngine::Bcs0) | engine_bit(IclEngine::Vcs0) |
                                 engine_bit(IclEngine::Vcs2) | engine_bit(IclEngine::Vecs0);
constexpr uint32_t kSmallEngines = engine_bit(IclEngine::Rcs0) | engine_bit(IclEngine::Bcs0) | engine_bit(IclEngine::Vcs0) |
                                   engine_bit(IclEngine::Vecs0);
constexpr uint32_t kIclPorts = port_bit(IclPort::A) | port_bit(IclPort::B) | port_bit(IclPort::C) | port_bit(IclPort::D) |
                               port_bit(IclPort::E) | port_bit(IclPort::F);
constexpr uint32_t kEhlPorts = port_bit(IclPort::A) | port_bit(IclPort::B) | port_bit(IclPort::C) | port_bit(IclPort::D);

constexpr IclPlatformFacts kFacts[] = {
    {"Ice Lake", intel_mem::Platform::IceLake, kAllEngines, 48, 8, kIclPorts, port_bit(IclPort::A) | port_bit(IclPort::B), 652800,
     648000, false, "i915/icl_guc_70.1.1.bin", "i915/icl_huc_9.0.0.bin", "i915/icl_dmc_ver1_09.bin", 0x6000},
    {"Elkhart Lake", intel_mem::Platform::ElkhartLake, kSmallEngines, 36, 4, kEhlPorts, kEhlPorts, 556800, 552000, true,
     "i915/ehl_guc_70.1.1.bin", "i915/ehl_huc_9.0.0.bin", "i915/icl_dmc_ver1_09.bin", 0x6000},
    {"Jasper Lake", intel_mem::Platform::JasperLake, kSmallEngines, 36, 4, kEhlPorts, kEhlPorts, 556800, 552000, true,
     "i915/ehl_guc_70.1.1.bin", "i915/ehl_huc_9.0.0.bin", "i915/icl_dmc_ver1_09.bin", 0x6000},
};

}  // namespace

ArrayView<const IclDeviceId> device_table() { return ArrayView<const IclDeviceId>(kDevices, kDeviceCount); }

const IclDeviceId* find_device(uint16_t device_id) {
  for (const IclDeviceId& entry : kDevices) {
    if (entry.device_id == device_id) return &entry;
  }
  return nullptr;
}

ArrayView<const driver::PciMatch> pci_matches() { return ArrayView<const driver::PciMatch>(kMatchTable.entries, kDeviceCount); }

MediaSysInfo media_sysinfo(const IclDeviceId& id) {
  if (id.platform != IclPlatform::IceLake) {
    const bool small = id.device_id == 0x4555 || id.device_id == 0x4E55;
    return MediaSysInfo{1280, 4, static_cast<uint8_t>(small ? 16 : 32)};
  }
  switch (id.gt) {
    case GtLevel::Gt2: return MediaSysInfo{3072, 8, 64};
    case GtLevel::Gt1:
    case GtLevel::Gt1_5: return MediaSysInfo{2304, 6, 48};   // the media driver's GT1 entry serves both
    case GtLevel::Gt0_5: return MediaSysInfo{0, 6, 8};       // no L3 size given
    case GtLevel::Unknown: break;
  }
  return MediaSysInfo{0, 0, 0};
}

const char* stepping_name(Stepping stepping) {
  switch (stepping) {
    case Stepping::PreProduction: return "pre-production";
    case Stepping::A0: return "A0";
    case Stepping::B0: return "B0";
    case Stepping::D0: return "D0";
    case Stepping::Unknown: break;
  }
  return "unknown";
}

Stepping stepping_of(IclPlatform platform, uint8_t revision) {
  if (platform == IclPlatform::IceLake) {
    if (revision < 7) return Stepping::PreProduction;
    return revision == 7 ? Stepping::D0 : Stepping::Unknown;
  }
  if (revision == 0) return Stepping::A0;
  if (revision == 1) return Stepping::B0;
  return Stepping::Unknown;
}

bool revision_supported(IclPlatform platform, uint8_t revision) { return stepping_of(platform, revision) != Stepping::PreProduction; }

const IclPlatformFacts& platform_facts(IclPlatform platform) { return kFacts[static_cast<uint32_t>(platform)]; }

const char* platform_name(IclPlatform platform) { return platform_facts(platform).name; }

bool needs_wa_1607087056(IclPlatform platform, Stepping stepping) {
  return platform == IclPlatform::IceLake || stepping == Stepping::A0;
}

bool needs_wa_22010492432(IclPlatform platform, Stepping stepping) {
  // B0 and later: an unknown (later) stepping counts as later.
  return platform == IclPlatform::ElkhartLake && (stepping == Stepping::B0 || stepping == Stepping::Unknown);
}

uint32_t IclDevice::ports() const {
  uint32_t ports = facts().ports;
  if (id->platform == IclPlatform::IceLake && !id->port_f) ports &= ~port_bit(IclPort::F);
  return ports;
}

IdentifyResult identify(uint16_t vendor, uint16_t device_id, uint8_t revision, IclDevice* out) {
  const IclDeviceId* id = vendor == kIntelVendor ? find_device(device_id) : nullptr;
  if (id == nullptr) return IdentifyResult::NotGen11;
  if (!revision_supported(id->platform, revision)) [[unlikely]] return IdentifyResult::PreProduction;
  IclDevice device;
  device.id = id;
  device.revision = revision;
  device.stepping = stepping_of(id->platform, revision);
  device.mem = intel_mem::make_device(platform_facts(id->platform).mem_platform, revision);
  *out = device;
  return IdentifyResult::Ok;
}

}  // namespace hardware::intel_icl
