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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"

namespace hardware::intel_gen6 {

namespace {

// Section 1, "Per-tier limits", GT1 then GT2.
constexpr TierLimits kTierLimits[2] = {
    {6, 4, 24, 21, 24, 40, 32 * 1024, 24, 256, 2, 256},
    {12, 5, 60, 60, 60, 80, 64 * 1024, 24, 256, 2, 256},
};

}  // namespace

const TierLimits& tier_limits(Tier tier) { return kTierLimits[tier == Tier::Gt2 ? 1 : 0]; }

intel_mem::IntelMemDevice Identity::device() const {
  intel_mem::IntelMemDevice d = intel_mem::make_device(intel_mem::Platform::SandyBridge, revision);
  d.mobile = form == FormFactor::Mobile;
  return d;
}

Optional<Identity> identify(uint16_t vendor, uint16_t device_id, uint8_t class_code, uint8_t subclass, uint8_t revision) {
  if (vendor != kIntelVendor || class_code != 0x03 || (subclass != 0x00 && subclass != 0x80)) return {};
  for (const DeviceEntry& entry : kDevices) {
    if (entry.device_id != device_id) continue;
    Identity identity;
    identity.device_id = device_id;
    identity.revision = revision;
    identity.form = entry.form;
    identity.tier = entry.tier;
    identity.name = entry.name;
    return identity;
  }
  return {};
}

intel_mem::MemStatus decode_probe_sizes(const Identity& identity, uint16_t gmch_control, uint32_t bsm, uint64_t aperture_bytes, ProbeSizes* out) {
  using intel_mem::MemStatus;
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  const intel_mem::IntelMemDevice device = identity.device();
  ProbeSizes sizes;
  MemStatus status = intel_mem::decode_gtt_size(device, gmch_control, 0, aperture_bytes, &sizes.gtt_bytes);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = intel_mem::decode_stolen_size(device, gmch_control, &sizes.stolen_bytes);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  sizes.ggtt_entries = intel_mem::ggtt_entries(device, sizes.gtt_bytes);
  sizes.address_space = sizes.ggtt_entries * 4096u;
  sizes.stolen_base = bsm & kBsmBaseMask;
  sizes.aperture_bytes = aperture_bytes;
  // 18 item 1: the aperture is a power of two no larger than the address space (sized from BAR 2, never assumed).
  const bool power_of_two = aperture_bytes != 0 && (aperture_bytes & (aperture_bytes - 1)) == 0;
  if (!power_of_two || aperture_bytes < 4096 || aperture_bytes > sizes.address_space) [[unlikely]] return MemStatus::Invalid;
  // Stolen memory needs a base below 4 GiB that is not 0 (BSM bits 31:20).
  if (sizes.stolen_bytes != 0 && sizes.stolen_base == 0) [[unlikely]] return MemStatus::Invalid;
  if (sizes.stolen_bytes > (uint64_t{1} << 32) - sizes.stolen_base) [[unlikely]] return MemStatus::Invalid;
  *out = sizes;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen6
