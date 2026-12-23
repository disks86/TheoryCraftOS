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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

namespace {

using intel_mem::EngineClass;
using intel_mem::Platform;

struct SteppingRow {
  uint8_t revision;
  Stepping stepping;
};

// Section 1.2, in revision order.
constexpr SteppingRow kSkylakeSteppings[] = {{0x6, Stepping::G0}, {0x7, Stepping::H0}, {0x9, Stepping::J0}, {0xA, Stepping::I1}};
constexpr SteppingRow kKabyLakeSteppings[] = {{0x1, Stepping::B0}, {0x2, Stepping::C0}, {0x3, Stepping::D0}, {0x4, Stepping::F0},
                                              {0x5, Stepping::C0}, {0x6, Stepping::D1}, {0x7, Stepping::G0}};
constexpr SteppingRow kBroxtonSteppings[] = {{0xA, Stepping::C0}, {0xB, Stepping::C0}, {0xC, Stepping::D0}, {0xD, Stepping::E0}};
constexpr SteppingRow kGeminiLakeSteppings[] = {{0x3, Stepping::B0}};

Stepping lookup(ArrayView<const SteppingRow> table, uint8_t revision) {
  // The first listed revision at or above this one: the exact entry, or the "next higher listed one" (which also covers Skylake's
  // pre-production revisions below 0x6, the first entry).
  for (const SteppingRow& row : table)
    if (row.revision >= revision) return row.stepping;
  return Stepping::Future;
}

constexpr EngineInfo kEngines[kEngineCount] = {
    {Engine::Rcs0, EngineClass::Render, 0, 0x02000, 1u << 1, 0, 0, 0xC800, "rcs0"},
    {Engine::Bcs0, EngineClass::Copy, 0, 0x22000, 1u << 3, 0, 16, 0xCC00, "bcs0"},
    {Engine::Vcs0, EngineClass::Video, 0, 0x12000, 1u << 2, 1, 0, 0xC900, "vcs0"},
    {Engine::Vcs1, EngineClass::Video, 1, 0x1C000, 1u << 7, 1, 16, 0xCA00, "vcs1"},
    {Engine::Vecs0, EngineClass::VideoEnhance, 0, 0x1A000, 1u << 4, 3, 0, 0xCB00, "vecs0"},
};

}  // namespace

const char* stepping_name(Stepping stepping) {
  static constexpr const char* kNames[] = {"none", "A0", "B0", "C0", "D0", "D1", "E0", "F0", "G0", "H0", "I1", "J0", "future"};
  const uint32_t index = static_cast<uint32_t>(stepping);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

Stepping stepping_for(Platform platform, uint8_t revision) {
  switch (platform) {
    case Platform::Skylake: return lookup(ArrayView<const SteppingRow>(kSkylakeSteppings), revision);
    case Platform::KabyLake: return lookup(ArrayView<const SteppingRow>(kKabyLakeSteppings), revision);
    case Platform::Broxton: return lookup(ArrayView<const SteppingRow>(kBroxtonSteppings), revision);
    case Platform::Geminilake: return lookup(ArrayView<const SteppingRow>(kGeminiLakeSteppings), revision);
    default: return Stepping::None;   // Coffee Lake, Comet Lake: no table, no stepping-dependent behaviour
  }
}

const EngineInfo& engine_info(Engine engine) {
  const uint32_t index = static_cast<uint32_t>(engine);
  return kEngines[index < kEngineCount ? index : 0];
}

const DeviceEntry* find_device(uint16_t device_id) {
  uint32_t low = 0, high = kDeviceCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t id = kDeviceTable[middle].device_id;
    if (id == device_id) return &kDeviceTable[middle];
    if (id < device_id) low = middle + 1;
    else high = middle;
  }
  return nullptr;
}

bool identify(uint16_t device_id, uint8_t revision, IntelSklIdentity* out) {
  const DeviceEntry* entry = find_device(device_id);
  if (!entry || !out) [[unlikely]] return false;
  out->device_id = device_id;
  out->revision = revision;
  out->platform = entry->platform;
  out->gt = entry->gt;
  out->stepping = stepping_for(entry->platform, revision);
  out->label = entry->label;
  out->name = entry->name;
  return true;
}

intel_mem::IntelMemDevice IntelSklIdentity::mem_device() const { return intel_mem::make_device(platform, revision); }

IntelSklFeatures features_of(const IntelSklIdentity& identity) {
  IntelSklFeatures f;
  f.engines = engine_bit(Engine::Rcs0) | engine_bit(Engine::Bcs0) | engine_bit(Engine::Vcs0) | engine_bit(Engine::Vecs0);
  // GT3 and GT4 (big core only) add VCS1 and a second VEBox slice behind the same VECS0 ring (1.3).
  if (identity.gt3_or_gt4()) {
    f.engines |= engine_bit(Engine::Vcs1);
    f.second_vebox = true;
  }
  const bool lp = identity.lp();
  f.has_llc = !lp;
  f.coherent_ggtt = !lp;
  f.crystal_khz = lp ? 19200 : 24000;
  f.expected_timestamp_khz = lp ? 19200 : 12000;
  f.dma_address_bits = 39;
  f.astc_hdr = lp;
  f.threads_per_eu = lp ? 6 : 7;
  f.render_context_pages = 22;
  f.other_context_pages = 2;
  return f;
}

}  // namespace hardware::intel_skl
