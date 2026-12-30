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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"

namespace hardware::intel_xehpg {

const char* xehpg_status_name(XeHpgStatus status) {
  switch (status) {
    case XeHpgStatus::Ok: return "ok";
    case XeHpgStatus::Dead: return "device does not answer";
    case XeHpgStatus::Invalid: return "invalid value from hardware";
    case XeHpgStatus::Unsupported: return "not supported on this platform";
    case XeHpgStatus::BadArgument: return "bad argument";
    case XeHpgStatus::Timeout: return "timeout";
    case XeHpgStatus::OutOfMemory: return "out of memory";
    case XeHpgStatus::NoSpace: return "no space";
    case XeHpgStatus::Busy: return "busy";
    case XeHpgStatus::NotReady: return "not ready";
    case XeHpgStatus::NoWake: return "forcewake failed";
    case XeHpgStatus::NoDevice: return "not an Xe-HPG / Xe-LPG device";
    case XeHpgStatus::WrongVersion: return "unexpected IP version";
    case XeHpgStatus::LocalMemoryNotReady: return "local memory not initialized";
    case XeHpgStatus::PcodeError: return "pcode error";
    case XeHpgStatus::FirmwareFailed: return "card firmware failed";
    case XeHpgStatus::Fault: return "user memory not mapped";
  }
  return "?";
}

XeHpgStatus from_mem_status(intel_mem::MemStatus status) {
  using intel_mem::MemStatus;
  switch (status) {
    case MemStatus::Ok: return XeHpgStatus::Ok;
    case MemStatus::Dead: return XeHpgStatus::Dead;
    case MemStatus::Invalid: return XeHpgStatus::Invalid;
    case MemStatus::Unsupported: return XeHpgStatus::Unsupported;
    case MemStatus::BadArgument: return XeHpgStatus::BadArgument;
    case MemStatus::Timeout: return XeHpgStatus::Timeout;
    case MemStatus::OutOfMemory: return XeHpgStatus::OutOfMemory;
    case MemStatus::NoSpace: return XeHpgStatus::NoSpace;
    case MemStatus::Busy: return XeHpgStatus::Busy;
    case MemStatus::NotReady: return XeHpgStatus::NotReady;
    case MemStatus::NoWake: return XeHpgStatus::NoWake;
  }
  return XeHpgStatus::Invalid;
}

const DeviceEntry* find_device(uint16_t device_id) {
  for (const DeviceEntry& entry : kDevices) {
    if (entry.id == device_id) return &entry;
  }
  return nullptr;
}

const char* family_name(Family family) {
  switch (family) {
    case Family::Dg2: return "DG2";
    case Family::AtsM: return "ATS-M";
    case Family::MeteorLake: return "Meteor Lake";
    case Family::ArrowLake: return "Arrow Lake";
  }
  return "?";
}

const char* die_name(Die die) {
  switch (die) {
    case Die::None: return "";
    case Die::G10: return "G10";
    case Die::G11: return "G11";
    case Die::G12: return "G12";
  }
  return "?";
}

const char* Stepping::name(char (&out)[8]) const {
  if (future()) {
    constexpr char kText[] = "future";
    for (uint32_t i = 0; i < sizeof(kText); ++i) out[i] = kText[i];
    return out;
  }
  out[0] = static_cast<char>('A' + major());
  out[1] = static_cast<char>('0' + minor());
  out[2] = 0;
  return out;
}

namespace {

struct RevisionStep {
  uint8_t revision;
  uint8_t stepping;
};

// 1.3 and 12.
constexpr RevisionStep kG10Graphics[] = {{0, Stepping::kA0}, {1, Stepping::kA1}, {4, Stepping::kB0}, {8, Stepping::kC0}};
constexpr RevisionStep kG11Graphics[] = {{0, Stepping::kA0}, {4, Stepping::kB0}, {5, Stepping::kB1}};
constexpr RevisionStep kG12Graphics[] = {{0, Stepping::kA0}, {1, Stepping::kA1}};
constexpr RevisionStep kG10Display[] = {{0, Stepping::kA0}, {1, Stepping::kA0}, {4, Stepping::kB0}, {8, Stepping::kC0}};
constexpr RevisionStep kG11Display[] = {{0, Stepping::kB0}, {4, Stepping::kC0}, {5, Stepping::kC0}};
constexpr RevisionStep kG12Display[] = {{0, Stepping::kC0}, {1, Stepping::kC0}};

template <uint32_t N>
Stepping lookup(const RevisionStep (&table)[N], uint8_t revision) {
  for (const RevisionStep& row : table) {   // sorted by revision: the first row at or above it
    if (row.revision >= revision) return Stepping{row.stepping};
  }
  return Stepping{Stepping::kFuture};
}

}  // namespace

Stepping dg2_graphics_stepping(Die die, uint8_t revision) {
  switch (die) {
    case Die::G10: return lookup(kG10Graphics, revision);
    case Die::G11: return lookup(kG11Graphics, revision);
    case Die::G12: return lookup(kG12Graphics, revision);
    case Die::None: break;
  }
  return Stepping{Stepping::kFuture};
}

Stepping dg2_display_stepping(Die die, uint8_t revision) {
  switch (die) {
    case Die::G10: return lookup(kG10Display, revision);
    case Die::G11: return lookup(kG11Display, revision);
    case Die::G12: return lookup(kG12Display, revision);
    case Die::None: break;
  }
  return Stepping{Stepping::kFuture};
}

intel_mem::IntelMemDevice XeHpgIdentity::mem() const {
  intel_mem::Platform platform = intel_mem::Platform::Dg2;
  switch (entry->family) {
    case Family::Dg2: platform = intel_mem::Platform::Dg2; break;
    case Family::AtsM: platform = intel_mem::Platform::AtsM; break;
    case Family::MeteorLake: platform = intel_mem::Platform::MeteorLake; break;
    case Family::ArrowLake: platform = intel_mem::Platform::ArrowLake; break;
  }
  intel_mem::IntelMemDevice device = intel_mem::make_device(platform, revision);
  device.graphics_version = graphics_version;
  device.media_version = mtl_class() ? media_version : 0;
  device.mobile = false;
  return device;
}

namespace {

// GMD_ID: architecture 31:22, release 21:14, revision 5:0 (1.3). The sub-IP bits 13:6 are reserved.
struct Gmd {
  uint16_t architecture, release;
  uint8_t revision;
};
constexpr Gmd decode_gmd(uint32_t value) {
  return Gmd{static_cast<uint16_t>(reg::kGmdId_GmdIdArchMask.take(value)), static_cast<uint16_t>(reg::kGmdId_GmdIdReleaseMask.take(value)),
             static_cast<uint8_t>(reg::kGmdId_GmdIdRevid.take(value))};
}

}  // namespace

XeHpgStatus identify(uint16_t device_id, uint8_t revision, driver::IRegisterSpace* bar0, XeHpgIdentity* out) {
  *out = XeHpgIdentity{};
  const DeviceEntry* entry = find_device(device_id);
  if (!entry) [[unlikely]] return XeHpgStatus::NoDevice;
  XeHpgIdentity id;
  id.entry = entry;
  id.revision = revision;
  if (entry->family == Family::Dg2 || entry->family == Family::AtsM) {
    id.graphics_version = 1255;
    id.media_version = 1255;
    id.graphics_stepping = dg2_graphics_stepping(entry->die, revision);
    id.media_stepping = id.graphics_stepping;   // one GT: the media engines share the die's stepping
    id.has_display = entry->family == Family::Dg2;
    if (id.has_display) {
      id.display_version = 1300;
      id.display_stepping = dg2_display_stepping(entry->die, revision);
    }
    *out = id;
    return XeHpgStatus::Ok;
  }
  if (!bar0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t graphics = bar0->read32(reg::kGmdId);
  const uint32_t media = bar0->read32(intel_mem::kMediaGtOffset + reg::kGmdId);
  const uint32_t display = bar0->read32(kDisplayGmdId);
  if (graphics == 0xFFFFFFFFu || media == 0xFFFFFFFFu || display == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  const Gmd g = decode_gmd(graphics), m = decode_gmd(media);
  const bool mtl = entry->family == Family::MeteorLake;
  const bool release_ok = g.architecture == 12 && (mtl ? (g.release == 70 || g.release == 71) : (g.release == 71 || g.release == 74));
  if (!release_ok || m.architecture != 13 || m.release != 0) [[unlikely]] return XeHpgStatus::WrongVersion;
  id.graphics_version = static_cast<uint16_t>(g.architecture * 100u + g.release);
  id.media_version = static_cast<uint16_t>(m.architecture * 100u + m.release);
  id.graphics_stepping = Stepping{g.revision};
  id.media_stepping = Stepping{m.revision};
  // 12: a display GMD_ID of 0 means there is no display. Version 14.0 is Xe_LPD+ (14.1 belongs to the successor discrete family).
  if (display != 0) {
    const Gmd d = decode_gmd(display);
    if (d.architecture != 14 || d.release != 0) [[unlikely]] return XeHpgStatus::WrongVersion;
    id.has_display = true;
    id.display_version = 1400;
    id.display_stepping = Stepping{d.revision};
  }
  *out = id;
  return XeHpgStatus::Ok;
}

namespace {

constexpr XeHpgFacts kDiscreteFacts = {
    /*discrete*/ true, /*local_memory*/ true, /*flat_ccs*/ true, /*aux_map_ccs*/ false, /*media_gt*/ false,
    /*gsc_firmware_loaded*/ false, /*huc_through_heci*/ true, /*sriov*/ false, /*pxp*/ false, /*hwmon*/ true,
    /*hardware_errors*/ true, /*fp64*/ false,
    /*compute_engines*/ 4, /*pat_entries*/ 4, /*mocs_entries*/ 63, /*uncached_mocs*/ 1, /*display_mocs*/ 0xFF, /*display_pat*/ 1,
    /*guc_count*/ 1, /*dma_address_bits*/ 46, /*prefetch_render*/ 1024, /*prefetch_compute*/ 1024, /*prefetch_other*/ 1024,
    /*local_memory_page*/ 64 * 1024,
};
constexpr XeHpgFacts kAtsMFacts = {
    true, true, true, false, false, false, true, /*sriov*/ true, false, true, true, false,
    4, 4, 63, 1, 0xFF, 1, 1, 46, 1024, 1024, 1024, 64 * 1024,
};
constexpr XeHpgFacts kIntegratedFacts = {
    /*discrete*/ false, /*local_memory*/ false, /*flat_ccs*/ false, /*aux_map_ccs*/ true, /*media_gt*/ true,
    /*gsc_firmware_loaded*/ true, /*huc_through_heci*/ false, /*sriov*/ false, /*pxp*/ true, /*hwmon*/ false,
    /*hardware_errors*/ false, /*fp64*/ true,
    /*compute_engines*/ 1, /*pat_entries*/ 5, /*mocs_entries*/ 16, /*uncached_mocs*/ 9, /*display_mocs*/ 14, /*display_pat*/ 1,
    /*guc_count*/ 2, /*dma_address_bits*/ 46, /*prefetch_render*/ 2048, /*prefetch_compute*/ 1024, /*prefetch_other*/ 512,
    /*local_memory_page*/ 0,
};

constexpr FirmwareNames kDg2Firmware = {"i915/dg2_guc_70.bin", "i915/dg2_huc_gsc.bin", nullptr, 70, 53};
constexpr FirmwareNames kMtlFirmware = {"i915/mtl_guc_70.bin", "i915/mtl_huc_gsc.bin", "i915/mtl_gsc_1.bin", 70, 53};

}  // namespace

const XeHpgFacts& facts(Family family) {
  switch (family) {
    case Family::Dg2: return kDiscreteFacts;
    case Family::AtsM: return kAtsMFacts;
    case Family::MeteorLake:
    case Family::ArrowLake: return kIntegratedFacts;
  }
  return kDiscreteFacts;
}

const FirmwareNames& firmware_names(Family family) {
  // 8.1: Arrow Lake has no rows of its own; it loads the Meteor Lake files.
  return family == Family::Dg2 || family == Family::AtsM ? kDg2Firmware : kMtlFirmware;
}

}  // namespace hardware::intel_xehpg
