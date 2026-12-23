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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"

namespace hardware::nv_tegra {

namespace {

using R = NvTegraHost1xRevision;
using S = NvTegraSoc;
using Sid = ArrayView<const tables::StreamIdOverride>;

// 4.1 "Per-SoC parameters". Tegra132 has the Tegra124 host1x (1.1); Tegra264 (HW10) takes the HW08 counts ("as HW08").
constexpr NvTegraSocInfo kSocs[] = {
    {S::Tegra20, R::Hw01, "tegra20", "nvidia,tegra20-host1x", 8, 32, 16, 8, 0x3000, 32, false, true, Sid()},
    {S::Tegra30, R::Hw01, "tegra30", "nvidia,tegra30-host1x", 8, 32, 16, 8, 0x3000, 32, false, true, Sid()},
    {S::Tegra114, R::Hw02, "tegra114", "nvidia,tegra114-host1x", 9, 32, 16, 12, 0x3000, 32, false, true, Sid()},
    {S::Tegra124, R::Hw04, "tegra124", "nvidia,tegra124-host1x", 12, 192, 16, 64, 0x2100, 34, false, false, Sid()},
    {S::Tegra132, R::Hw04, "tegra132", "nvidia,tegra132-host1x", 12, 192, 16, 64, 0x2100, 34, false, false, Sid()},
    {S::Tegra210, R::Hw05, "tegra210", "nvidia,tegra210-host1x", 14, 192, 16, 64, 0x2100, 34, false, false, Sid()},
    {S::Tegra186, R::Hw06, "tegra186", "nvidia,tegra186-host1x", 63, 576, 24, 16, 0, 40, true, false, Sid(tables::kTegra186StreamIds)},
    {S::Tegra194, R::Hw07, "tegra194", "nvidia,tegra194-host1x", 63, 704, 32, 0, 0, 40, false, false, Sid(tables::kTegra194StreamIds)},
    {S::Tegra234, R::Hw08, "tegra234", "nvidia,tegra234-host1x", 63, 1024, 24, 0, 0, 40, false, false, Sid(tables::kTegra234StreamIds)},
    {S::Tegra264, R::Hw10, "tegra264", "nvidia,tegra264-host1x", 63, 1024, 24, 0, 0, 40, false, false, Sid(tables::kTegra264StreamIds)},
};

static_assert(sizeof(kSocs) / sizeof(kSocs[0]) == 10);

constexpr bool table_fits() {
  for (const NvTegraSocInfo& soc : kSocs) {
    if (soc.channels > kMaxChannels || soc.syncpoints > kMaxSyncpoints || soc.syncpoints % 32 != 0) return false;
  }
  return true;
}
static_assert(table_fits(), "a SoC exceeds the unit's fixed limits");

}  // namespace

ArrayView<const NvTegraSocInfo> tegra_socs() { return ArrayView<const NvTegraSocInfo>(kSocs); }

const NvTegraSocInfo* soc_info(NvTegraSoc soc) {
  for (const NvTegraSocInfo& info : kSocs) {
    if (info.soc == soc) return &info;
  }
  return nullptr;
}

const NvTegraSocInfo* soc_for_host1x(const driver::PlatformDevice& device) {
  for (uint32_t i = 0; i < device.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) {
    for (const NvTegraSocInfo& info : kSocs) {
      if (device.compatible[i].view().equals(StringView(info.host1x_compatible))) return &info;
    }
  }
  return nullptr;
}

const char* host1x_revision_name(NvTegraHost1xRevision revision) {
  static constexpr const char* kNames[] = {"HW01", "HW02", "HW04", "HW05", "HW06", "HW07", "HW08", "HW10"};
  const uint32_t index = static_cast<uint32_t>(revision);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "HW??";
}

}  // namespace hardware::nv_tegra
