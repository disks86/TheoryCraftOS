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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

uint32_t IntelMemQuirks::l3_lra_value(const IntelMemDevice& device) {
  switch (device.platform) {
    case Platform::Broadwell:
    case Platform::Skylake:
    case Platform::KabyLake:
    case Platform::CoffeeLake:
    case Platform::CometLake:
    case Platform::IceLake:
    case Platform::ElkhartLake:
    case Platform::JasperLake: return kL3LraBig;
    case Platform::Cherryview:
    case Platform::Broxton:
    case Platform::Geminilake: return kL3LraSmall;
    default: return 0;
  }
}

bool IntelMemQuirks::gtt_cache_value(const IntelMemDevice& device, bool uses_2m_pages, uint32_t* value) {
  const uint32_t v = device.graphics_version;
  if (v < 800 || v >= 1200) return false;
  *value = uses_2m_pages ? 0u : kGtCacheEnableValue;
  return true;
}

MemStatus IntelMemQuirks::apply_gtt_workarounds(IntelMemUncore& uncore, bool uses_64k_pages, bool uses_2m_pages) {
  const IntelMemDevice& d = uncore.device();
  const uint32_t v = d.graphics_version;
  const uint32_t lra = l3_lra_value(d);
  if (lra != 0 && !uncore.write32(kL3LraGpgpu, lra)) [[unlikely]] return MemStatus::NoWake;
  if (uses_64k_pages && v >= 800 && v < 1100) {
    uint32_t gamw = 0;
    if (!uncore.read32(kGamwEcoDevRwIa, &gamw)) [[unlikely]] return MemStatus::NoWake;
    if (gamw == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (!uncore.write32(kGamwEcoDevRwIa, gamw | kGamw64KEnable)) [[unlikely]] return MemStatus::NoWake;
  }
  uint32_t cache = 0;
  if (gtt_cache_value(d, uses_2m_pages, &cache) && !uncore.write32(kGtCacheEnable, cache)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelMemQuirks::l3_bank_fuse(IntelMemUncore& uncore, bool a_stepping, uint32_t* banks) {
  const IntelMemDevice& d = uncore.device();
  if (d.graphics_version < 1250) [[unlikely]] return MemStatus::Unsupported;
  const bool wa = a_stepping && (d.graphics_version == 1270 || d.graphics_version == 1271);
  uint32_t value = 0;
  if (!uncore.read32(wa ? kMtlGtActivityFactor : kXehpFuse4, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *banks = wa ? (value >> 3) & 0x7u : (value >> 4) & 0x7u;
  return MemStatus::Ok;
}

bool IntelMemQuirks::idle_before_unmap(const IntelMemDevice& device) {
  return device.platform == Platform::Ironlake && device.mobile && device.vtd_active;
}

bool IntelMemQuirks::stolen_for_user(const IntelMemDevice& device) {
  return !(device.platform == Platform::MeteorLake && device.revision == 0);
}

bool IntelMemQuirks::ppgtt_read_only(const IntelMemDevice& device) {
  return device.graphics_version >= 800 && device.graphics_version < 1100;
}

bool IntelMemQuirks::parser_mandatory(const IntelMemDevice& device, EngineClass engine_class) {
  return device.gen() == 9 && engine_class == EngineClass::Copy;
}

bool IntelMemQuirks::relocations_into_ggtt(const IntelMemDevice& device) { return device.platform == Platform::SandyBridge; }

}  // namespace hardware::intel_mem
