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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"

namespace hardware::intel_gen7 {

namespace {

constexpr uint32_t kChipCount = static_cast<uint32_t>(Chip::Count);

// The generated tables are indexed by chip; they are checked to be complete here, once, at compile time.
constexpr bool resources_complete() {
  bool seen[kChipCount] = {};
  for (const doc::Resources& r : doc::kResources) seen[static_cast<uint32_t>(r.chip)] = true;
  for (bool s : seen)
    if (!s) return false;
  return true;
}
constexpr bool urb_complete() {
  bool seen[kChipCount] = {};
  for (const doc::UrbLimits& r : doc::kUrbLimits) seen[static_cast<uint32_t>(r.chip)] = true;
  for (bool s : seen)
    if (!s) return false;
  return true;
}
constexpr bool clear_complete() {
  bool seen[kChipCount] = {};
  for (const doc::ClearParameters& r : doc::kClearParameters) seen[static_cast<uint32_t>(r.chip)] = true;
  for (bool s : seen)
    if (!s) return false;
  return true;
}
static_assert(resources_complete() && urb_complete() && clear_complete(), "a chip is missing from a section 3/10/11 table");

Chip chip_of(Family family, uint8_t tier) {
  switch (family) {
    case Family::IvyBridge: return tier >= 2 ? Chip::IvbGt2 : Chip::IvbGt1;
    case Family::BayTrail: return Chip::BayTrail;
    case Family::Haswell: return tier >= 3 ? Chip::HswGt3 : (tier == 2 ? Chip::HswGt2 : Chip::HswGt1);
  }
  return Chip::Count;
}

}  // namespace

const char* identify_result_name(IdentifyResult result) {
  switch (result) {
    case IdentifyResult::Ok: return "ok";
    case IdentifyResult::NotIntel: return "not an Intel device";
    case IdentifyResult::NotDisplay: return "not a display controller";
    case IdentifyResult::WrongLocation: return "not at bus 0 device 2 function 0";
    case IdentifyResult::UnknownDevice: return "not a Gen7 device ID";
  }
  return "?";
}

bool variant_of_device(uint16_t device_id, Gen7Variant* out) {
  for (const doc::PciId& id : doc::kPciIds) {
    if (id.device != device_id) continue;
    Gen7Variant v;
    v.device_id = device_id;
    v.family = id.family;
    v.tier = id.tier;
    v.package = id.package;
    v.chip = chip_of(id.family, id.tier);
    *out = v;
    return true;
  }
  return false;
}

IdentifyResult identify(const PciIdentity& pci, Gen7Variant* out) {
  if (pci.vendor != kIntelVendor) [[unlikely]] return IdentifyResult::NotIntel;
  if (pci.class_code != kClassDisplay || (pci.subclass != kSubclassVga && pci.subclass != kSubclassOther)) [[unlikely]]
    return IdentifyResult::NotDisplay;
  if (pci.bus != kGpuBus || pci.slot != kGpuDevice || pci.function != kGpuFunction) [[unlikely]] return IdentifyResult::WrongLocation;
  Gen7Variant v;
  // The board-specific match comes first (section 1): the same device ID as a normal GT2, without display outputs.
  const bool quanta = pci.device == kQuantaDevice && pci.subsystem_vendor == kQuantaSubsystemVendor &&
                      pci.subsystem_device == kQuantaSubsystemDevice;
  if (!variant_of_device(pci.device, &v)) return IdentifyResult::UnknownDevice;
  v.revision = pci.revision;
  v.no_display = quanta;
  *out = v;
  return IdentifyResult::Ok;
}

Gen7Facts facts(const Gen7Variant& variant) {
  Gen7Facts f{};
  f.graphics_version = variant.hsw() ? 750 : 700;
  f.engines.render = f.engines.video = f.engines.blitter = true;
  f.engines.video_enhance = variant.hsw();
  f.llc = !variant.byt();
  f.ggtt_coherent = !variant.byt();
  f.rc6p = variant.ivb();
  f.l3_parity_slices = variant.byt() ? 0 : (variant.chip == Chip::HswGt3 ? 2 : 1);
  f.fence_count = variant.byt() ? 16 : 32;
  f.dma_address_bits = variant.hsw() ? 39 : 40;
  f.ppgtt_address_bits = 31;
  f.timestamp_hz = 12'500'000;
  f.push_constant_kib = variant.chip == Chip::HswGt3 ? 32 : 16;
  f.l3_high_priority_credits = variant.hsw() ? 4 : 3;
  f.l3_general_priority_credits = variant.hsw() ? 0xc : (variant.byt() ? 0xd : 7);
  f.gpgpu_scratch_max_kib = variant.hsw() ? 2048 : 12;
  return f;
}

const doc::Resources& resources(const Gen7Variant& variant) {
  for (const doc::Resources& r : doc::kResources)
    if (r.chip == variant.chip) return r;
  return doc::kResources[0];   // unreachable for a variant from identify(): the table is complete (static_assert above)
}

const doc::UrbLimits& urb_limits(const Gen7Variant& variant) {
  for (const doc::UrbLimits& r : doc::kUrbLimits)
    if (r.chip == variant.chip) return r;
  return doc::kUrbLimits[0];
}

const doc::ClearParameters& clear_parameters(const Gen7Variant& variant) {
  for (const doc::ClearParameters& r : doc::kClearParameters)
    if (r.chip == variant.chip) return r;
  return doc::kClearParameters[0];
}

ArrayView<const doc::L3Config> l3_configs(const Gen7Variant& variant) {
  if (variant.byt()) return ArrayView<const doc::L3Config>(doc::kL3ConfigsByt);
  return ArrayView<const doc::L3Config>(doc::kL3ConfigsIvbHsw);
}

uint32_t compute_threads(const Gen7Variant& variant) {
  const doc::Resources& r = resources(variant);
  return uint32_t{r.max_compute_threads} * r.slices * r.subslices;   // "slices x subslices": every subslice of the chip
}

intel_mem::IntelMemDevice mem_device(const Gen7Variant& variant) {
  const intel_mem::Platform platform =
      variant.ivb() ? intel_mem::Platform::IvyBridge : (variant.byt() ? intel_mem::Platform::Valleyview : intel_mem::Platform::Haswell);
  intel_mem::IntelMemDevice device = intel_mem::make_device(platform, variant.revision);
  device.has_edram = variant.hsw() && variant.edram;
  if (variant.package == Package::IvbMobile || variant.package == Package::HswUlt || variant.package == Package::HswUlx) device.mobile = true;
  return device;
}

intel_mem::EngineSet engine_set(const Gen7Variant& variant) {
  intel_mem::EngineSet set;
  set.render = 1;
  set.video = 1;
  set.copy = 1;
  set.video_enhance = variant.hsw() ? 1 : 0;
  return set;
}

}  // namespace hardware::intel_gen7
