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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"

namespace hardware::intel_xe2 {

using intel_uc::UcPlatform;
using intel_uc::UcPlatformId;
using intel_uc::UcVersion;

UcPlatformId uc_platform_id(Xe2Platform platform) {
  switch (platform) {
    case Xe2Platform::LunarLake: return UcPlatformId::LunarLake;
    case Xe2Platform::Battlemage: return UcPlatformId::Battlemage;
    case Xe2Platform::PantherLake:
    case Xe2Platform::WildcatLake: return UcPlatformId::PantherLake;   // 1.1: handled as Panther Lake
    case Xe2Platform::NovaLakeS: return UcPlatformId::NovaLakeS;
    case Xe2Platform::NovaLakeP: return UcPlatformId::NovaLakeP;
    case Xe2Platform::CrescentIsland: return UcPlatformId::CrescentIsland;
    case Xe2Platform::Count: break;
  }
  return UcPlatformId::LunarLake;   // (not reached for a valid identity)
}

UcPlatform uc_platform(const Xe2Identity& identity, Gt gt, const Xe2UcOptions& options) {
  UcPlatform p;
  if (!identity.valid()) [[unlikely]] return p;
  const bool media = gt == Gt::Media;
  p.platform = uc_platform_id(identity.platform);
  p.graphics_ip = identity.graphics_version();
  p.media_ip = identity.media_version();
  p.graphics_stepping = uc_stepping(identity.graphics_step);
  p.media_stepping = uc_stepping(identity.media_step);
  p.pci_device = identity.device_id;
  p.pci_revision = identity.pci_revision;
  p.media_gt = media;
  p.discrete = identity.properties().discrete;
  p.virtual_function = false;   // the unit drives the physical function only
  p.has_render = !media && identity.graphics->has_render;
  p.compute_engines = media ? 0 : options.compute_engines;
  p.dg2_g11 = false;
  p.bmg_g21 = identity.subplatform == Xe2Subplatform::BattlemageG21;
  p.psmi_enabled = options.psmi_enabled;
  p.gmd_sub_ip_flag = media && identity.media_version() >= 3500 ? static_cast<uint8_t>(options.media_gmd_id >> 6) : 0;
  p.uc_mocs_index = mocs_indices(identity.platform).uncached;
  return p;
}

// --- 8.1

namespace {

constexpr Xe2FirmwareFiles kLunarLake{"xe/lnl_guc_70.bin", UcVersion{70, 53, 0, 0}, "xe/lnl_huc.bin", "xe/lnl_gsc_1.bin", 104, 1};
constexpr Xe2FirmwareFiles kBattlemage{"xe/bmg_guc_70.bin", UcVersion{70, 54, 0, 0}, "xe/bmg_huc.bin", nullptr, 0, 0};
constexpr Xe2FirmwareFiles kPantherLake{"xe/ptl_guc_70.bin", UcVersion{70, 54, 0, 0}, "xe/ptl_huc.bin", "xe/ptl_gsc_1.bin", 105, 1};
constexpr Xe2FirmwareFiles kNovaLakeS{"xe/nvl_guc_70.bin", UcVersion{70, 71, 0, 0}, nullptr, "xe/nvl_gsc_1.bin", 108, 1};
constexpr Xe2FirmwareFiles kNone{};

}  // namespace

const Xe2FirmwareFiles& firmware_files(Xe2Platform platform) {
  switch (platform) {
    case Xe2Platform::LunarLake: return kLunarLake;
    case Xe2Platform::Battlemage: return kBattlemage;
    case Xe2Platform::PantherLake:
    case Xe2Platform::WildcatLake: return kPantherLake;
    case Xe2Platform::NovaLakeS: return kNovaLakeS;
    case Xe2Platform::NovaLakeP:
    case Xe2Platform::CrescentIsland:
    case Xe2Platform::Count: break;   // none listed in the kernel version the document follows
  }
  return kNone;
}

const char* firmware_verdict_name(FirmwareVerdict verdict) {
  switch (verdict) {
    case FirmwareVerdict::Accepted: return "accepted";
    case FirmwareVerdict::NotListed: return "no file listed";
    case FirmwareVerdict::WrongGt: return "wrong GT";
    case FirmwareVerdict::WrongFile: return "wrong file";
    case FirmwareVerdict::WrongMajor: return "wrong major version";
    case FirmwareVerdict::BelowMinimum: return "below the minimum version";
  }
  return "?";
}

FirmwareVerdict check_guc_release(const Xe2Identity& identity, Gt gt, StringView file, const UcVersion& release) {
  (void)gt;   // the same image on both GTs (8.1)
  if (!identity.valid()) [[unlikely]] return FirmwareVerdict::NotListed;
  const Xe2FirmwareFiles& files = firmware_files(identity.platform);
  if (files.guc == nullptr) [[unlikely]] return FirmwareVerdict::NotListed;
  if (!file.equals(StringView(files.guc))) [[unlikely]] return FirmwareVerdict::WrongFile;
  if (release.major != files.guc_minimum.major) [[unlikely]] return FirmwareVerdict::WrongMajor;
  // The minimum has no build number: compare major.minor.patch.
  const UcVersion found{release.major, release.minor, release.patch, 0};
  if (intel_uc::uc_version_compare(found, files.guc_minimum) < 0) [[unlikely]] return FirmwareVerdict::BelowMinimum;
  return FirmwareVerdict::Accepted;
}

bool gt_loads_huc(const Xe2Identity& identity, Gt gt) {
  return identity.valid() && gt == Gt::Media && firmware_files(identity.platform).huc != nullptr;
}

bool gt_loads_gsc(const Xe2Identity& identity, Gt gt) {
  return identity.valid() && gt == Gt::Media && firmware_files(identity.platform).gsc != nullptr;
}

// --- 8.2

intel_uc::UcWaKlvOptions guc_klv_options(bool multi_queue_disabled) {
  intel_uc::UcWaKlvOptions options;
  options.multi_queue_disabled = multi_queue_disabled;
  return options;
}

// --- 8.4

IntelXe2GscLoadHold::IntelXe2GscLoadHold(IntelXe2Forcewake& forcewake, const Xe2Identity& identity)
    : forcewake_(forcewake), all_primary_(gt_workarounds(identity, Gt::Primary).gsc_load_all_wells_14018094691) {}

ForcewakeStatus IntelXe2GscLoadHold::acquire() {
  if (held_) return ForcewakeStatus::Ok;
  if (all_primary_) {
    const ForcewakeStatus primary = forcewake_.get_all(Gt::Primary);
    if (primary != ForcewakeStatus::Ok) [[unlikely]] return primary;
  }
  const ForcewakeStatus gsc = forcewake_.gt(Gt::Media).get(intel_mem::domain_bit(Domain::Gsc));
  if (gsc != ForcewakeStatus::Ok) [[unlikely]] {
    if (all_primary_) forcewake_.put_all(Gt::Primary);
    return gsc;
  }
  held_ = true;
  return ForcewakeStatus::Ok;
}

void IntelXe2GscLoadHold::release() {
  if (!held_) return;
  forcewake_.gt(Gt::Media).put(intel_mem::domain_bit(Domain::Gsc));
  if (all_primary_) forcewake_.put_all(Gt::Primary);
  held_ = false;
}

// --- 8.5

LateBindCapabilities decode_late_bind_capabilities(uint32_t word) {
  LateBindCapabilities c;
  c.read = true;
  c.raw = word;
  c.fan_supported = (word & (1u << 0)) != 0;
  c.vr_supported = (word & (1u << 3)) != 0;
  c.fan_provisioned = (word & (1u << 16)) != 0;
  c.vr_provisioned = (word & (1u << 19)) != 0;
  return c;
}

bool IntelXe2LateBind::read(uint32_t command, uint32_t param1, uint32_t param2, uint32_t* value) {
  // The mailbox fields are 8 bits wide (6.5).
  if ((command | param1 | param2) > 0xFF) [[unlikely]] return false;
  PcodeReply reply;
  const PcodeCommand request{static_cast<uint8_t>(command), static_cast<uint8_t>(param1), static_cast<uint8_t>(param2), 0, 0};
  if (pcode_.run(request, &reply) != PcodeStatus::Ok) [[unlikely]] return false;
  *value = reply.data0;
  return true;
}

intel_uc::UcLateBindStatus IntelXe2LateBind::load(const Xe2Identity& identity, driver::IFirmwareSource& source, uint16_t subsystem_vendor,
                                                  uint16_t subsystem_device) {
  if (!identity.valid() || !identity.properties().late_binding) return intel_uc::UcLateBindStatus::NotApplicable;
  kernel::ScopedMutex guard(mutex_);
  uint32_t word = 0;
  capabilities_ = read(pcode::kLateBinding, 0, 0, &word) ? decode_late_bind_capabilities(word) : LateBindCapabilities{};
  return late_bind_.load_fan_control(source, *this, identity.device_id, subsystem_vendor, subsystem_device);
}

intel_uc::UcLateBindStatus IntelXe2LateBind::push_locked(intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time) {
  if (!late_bind_.loaded()) return intel_uc::UcLateBindStatus::NotLoaded;
  return late_bind_.push(mei, time);
}

intel_uc::UcLateBindStatus IntelXe2LateBind::push(intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time) {
  kernel::ScopedMutex guard(mutex_);
  if (suspended_) [[unlikely]] return intel_uc::UcLateBindStatus::Busy;
  return push_locked(mei, time);
}

void IntelXe2LateBind::suspend() {
  kernel::ScopedMutex guard(mutex_);   // a push in progress holds the mutex until its reply
  suspended_ = true;
}

intel_uc::UcLateBindStatus IntelXe2LateBind::resume(bool from_d3cold, intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time) {
  kernel::ScopedMutex guard(mutex_);
  suspended_ = false;
  if (!from_d3cold) return intel_uc::UcLateBindStatus::Ok;   // the CSC kept its power and the table
  return push_locked(mei, time);
}

}  // namespace hardware::intel_xe2
