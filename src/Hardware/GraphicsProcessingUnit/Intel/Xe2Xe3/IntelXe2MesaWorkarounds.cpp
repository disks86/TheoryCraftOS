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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2MesaWorkarounds.hpp"

namespace hardware::intel_xe2 {

namespace {
constexpr uint32_t kRows = sizeof(kMesaWorkarounds) / sizeof(kMesaWorkarounds[0]);

constexpr bool sorted() {
  for (uint32_t i = 1; i < kRows; ++i) {
    if (kMesaWorkarounds[i - 1].id >= kMesaWorkarounds[i].id) return false;
  }
  return true;
}
static_assert(sorted(), "the generator sorts the identifiers, which the binary search relies on");
}  // namespace

ArrayView<const MesaWorkaroundRow> mesa_workarounds() { return ArrayView<const MesaWorkaroundRow>(kMesaWorkarounds, kRows); }

const MesaWorkaroundRow* find_mesa_workaround(uint64_t id) {
  uint32_t low = 0, high = kRows;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint64_t at = kMesaWorkarounds[middle].id;
    if (at == id) return &kMesaWorkarounds[middle];
    low = at < id ? middle + 1 : low;
    high = at < id ? high : middle;
  }
  return nullptr;
}

bool mesa_column(Xe2Platform platform, MesaColumn* out) {
  MesaColumn column;
  switch (platform) {
    case Xe2Platform::LunarLake: column = MesaColumn::Lnl; break;
    case Xe2Platform::Battlemage: column = MesaColumn::Bmg; break;
    case Xe2Platform::PantherLake: column = MesaColumn::Ptl; break;
    case Xe2Platform::WildcatLake: column = MesaColumn::Wcl; break;
    case Xe2Platform::NovaLakeS: column = MesaColumn::NvlU; break;   // the table's NVL_U covers Nova Lake S, U and H
    case Xe2Platform::NovaLakeP: column = MesaColumn::NvlP; break;
    default: return false;                                          // Crescent Island has no column
  }
  *out = column;
  return true;
}

bool mesa_workaround_applies(uint64_t id, Xe2Platform platform, uint8_t pci_revision) {
  const MesaWorkaroundRow* row = find_mesa_workaround(id);
  MesaColumn column;
  if (row == nullptr || !mesa_column(platform, &column)) return false;
  const MesaSteppings& s = row->columns[static_cast<uint32_t>(column)];
  if (!s.affected) return false;
  const ShaderStepping step = shader_stepping(platform, pci_revision);
  if (step.release) return s.fixed == kAllSteppings.fixed;
  return step.stepping >= s.first && step.stepping < s.fixed;
}

}  // namespace hardware::intel_xe2
