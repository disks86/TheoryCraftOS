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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"

namespace hardware::intel_gen4 {

namespace {
constexpr uint32_t kKiB = 1024, kMiB = 1024 * 1024;

// The feature table of section 1, by column: 965G, 965GM, G45, GM45, ILK (desktop and mobile; DRPS set for mobile below).
constexpr Features kFeatures[] = {
    // video  EUs thr  VS  GS  WM  URB  PLN    phys   reset  DMA DRPS   HiZ    ctx   ns
    {false, 8, 4, 16, 2, 32, 256, false, true, true, 36, false, false, true, 80},     // 965G
    {false, 8, 4, 16, 2, 32, 256, false, true, true, 36, false, false, true, 80},     // 965GM
    {true, 10, 5, 32, 2, 50, 384, true, false, false, 36, false, false, true, 80},    // G45
    {true, 10, 5, 32, 2, 50, 384, true, false, false, 36, false, false, true, 80},    // GM45
    {true, 12, 6, 72, 32, 72, 1024, true, false, false, 36, false, true, true, 80},   // Ironlake
};
static_assert(sizeof(kFeatures) / sizeof(kFeatures[0]) == 5, "one column per group");
}  // namespace

const DeviceRow* find_device(uint16_t device_id) {
  for (const DeviceRow& row : kDeviceTable)
    if (row.device == device_id) return &row;
  return nullptr;
}

bool host_bridge_matches(const DeviceRow& row, uint16_t bridge_id) {
  if (bridge_id == 0 || bridge_id == 0xFFFF) [[unlikely]] return false;
  bool found = false;
  for (uint16_t id : row.host_bridges) found |= id == bridge_id;
  return found;
}

Features features(Group group, bool mobile) {
  Features f = kFeatures[static_cast<uint32_t>(group)];
  f.drps = group == Group::Ironlake && mobile;
  return f;
}

GenIndex gen_index(Group group) {
  switch (group) {
    case Group::I965G:
    case Group::I965GM:
      return GenIndex::Gen4;
    case Group::G45:
    case Group::GM45:
      return GenIndex::G4x;
    case Group::Ironlake:
      break;
  }
  return GenIndex::Ironlake;
}

intel_mem::IntelMemDevice mem_device(const DeviceRow& row, uint8_t revision, bool vtd_active) {
  intel_mem::Platform platform = intel_mem::Platform::Ironlake;
  switch (row.group) {
    case Group::I965G:
      platform = intel_mem::Platform::I965G;
      break;
    case Group::I965GM:
      platform = intel_mem::Platform::I965GM;
      break;
    case Group::G45:
    case Group::GM45:
      platform = intel_mem::Platform::G4x;
      break;
    case Group::Ironlake:
      break;
  }
  intel_mem::IntelMemDevice device = intel_mem::make_device(platform, revision);
  device.mobile = row.mobile;
  device.vtd_active = vtd_active;
  return device;
}

Bar0Layout bar0_layout(Group group) {
  if (is_gen4(group)) return {512 * kKiB, 512 * kKiB, 1 * kMiB};
  return {2 * kMiB, 2 * kMiB, 4 * kMiB};
}

bool bar0_size_usable(Group group, uint64_t probed_bytes, uint64_t gtt_bytes) {
  const Bar0Layout layout = bar0_layout(group);
  // A PCI BAR is a power of two; it must hold the GTT entries at their offset.
  if (probed_bytes == 0 || (probed_bytes & (probed_bytes - 1)) != 0) [[unlikely]] return false;
  if (probed_bytes < layout.gtt_offset || gtt_bytes > probed_bytes - layout.gtt_offset) [[unlikely]] return false;
  return true;
}

bool aperture_from_msac(uint8_t msac, uint64_t* bytes) {
  switch ((msac >> 1) & 3u) {
    case 0:
      *bytes = uint64_t{128} * kMiB;
      return true;
    case 1:
      *bytes = uint64_t{256} * kMiB;
      return true;
    case 3:
      *bytes = uint64_t{512} * kMiB;
      return true;
    default:
      break;
  }
  return false;
}

bool engine_base(Group group, Engine engine, uint32_t* base) {
  if (engine == Engine::Render) {
    *base = 0x2000;
    return true;
  }
  if (!features(group, false).video_ring) return false;
  *base = 0x4000;
  return true;
}

const char* group_name(Group group) {
  switch (group) {
    case Group::I965G:
      return "965G";
    case Group::I965GM:
      return "965GM";
    case Group::G45:
      return "G45";
    case Group::GM45:
      return "GM45";
    case Group::Ironlake:
      break;
  }
  return "Ironlake";
}

}  // namespace hardware::intel_gen4
