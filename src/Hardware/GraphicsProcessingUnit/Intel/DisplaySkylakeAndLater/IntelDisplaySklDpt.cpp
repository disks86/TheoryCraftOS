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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDpt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

const char* dpt_error_name(DptError error) {
  switch (error) {
    case DptError::None: return "none";
    case DptError::Unsupported: return "unsupported";
    case DptError::BadPlane: return "bad plane";
    case DptError::TooLarge: return "too large";
    case DptError::NoRoom: return "no room";
    case DptError::BadPage: return "bad page";
  }
  return "?";
}

uint32_t dpt_stride_tiles(const DisplayInfo& info, const DptPlaneInput& plane) {
  if (!dpt_pot_remap(info)) return plane.source_stride_tiles;
  uint32_t tiles = plane.ccs ? plane.source_stride_tiles : plane.width_tiles;
  tiles = tiles < kDptMinimumStrideTiles ? kDptMinimumStrideTiles : tiles;
  if (tiles > (1u << 31)) [[unlikely]] return 0;
  // Next power of two (tiles >= 8, so clz is defined).
  return (tiles & (tiles - 1)) == 0 ? tiles : 1u << (32 - __builtin_clz(tiles - 1));
}

DptError dpt_layout(const DisplayInfo& info, ArrayView<const DptPlaneInput> planes, DptLayout* out) {
  *out = DptLayout();
  if (!dpt_supported(info)) [[unlikely]] return DptError::Unsupported;
  if (planes.empty() || planes.size() > kDptMaxPlanes) [[unlikely]] return DptError::BadPlane;
  const bool remap = dpt_pot_remap(info);
  uint64_t next = 0;
  for (uint64_t i = 0; i < planes.size(); ++i) {
    const DptPlaneInput& p = planes[i];
    if (p.width_tiles == 0 || p.height_tiles == 0 || p.source_stride_tiles < p.width_tiles) [[unlikely]] return DptError::BadPlane;
    const uint32_t stride = dpt_stride_tiles(info, p);
    if (stride == 0) [[unlikely]] return DptError::TooLarge;
    // Remapped: rows at the power-of-two stride, the last row only as wide as the view. Not remapped: the plane's pages as they are.
    const uint64_t entries = remap ? uint64_t{stride} * (p.height_tiles - 1u) + p.width_tiles : uint64_t{p.source_stride_tiles} * p.height_tiles;
    const uint64_t start = (next + kDptPlaneBoundaryEntries - 1) / kDptPlaneBoundaryEntries * kDptPlaneBoundaryEntries;
    if (entries > UINT32_MAX || start > UINT32_MAX - entries) [[unlikely]] return DptError::TooLarge;
    DptPlaneLayout& l = out->plane[i];
    l.first_entry = static_cast<uint32_t>(start);
    l.stride_tiles = stride;
    l.entries = static_cast<uint32_t>(entries);
    l.remapped = remap;
    next = start + entries;
  }
  out->planes = static_cast<uint32_t>(planes.size());
  out->total_entries = static_cast<uint32_t>(next);
  return DptError::None;
}

uint32_t dpt_table_alignment(const DisplayInfo& info, Modifier modifier, bool async) {
  const uint32_t in_dpt_space = surface_alignment(info, modifier, async, false, true);
  const uint32_t table = in_dpt_space / 512u;
  return table < kDptPageBytes ? kDptPageBytes : table;
}

DptError dpt_fill(const DptLayout& layout, ArrayView<const DptPlaneInput> planes, const IDptPages& pages, ArrayView<uint64_t> table) {
  if (layout.planes == 0 || layout.planes != planes.size()) [[unlikely]] return DptError::BadPlane;
  if (table.size() < layout.total_entries) [[unlikely]] return DptError::NoRoom;
  const uint64_t padding = pages.padding_pte();
  uint64_t at = 0;   // next entry not yet written
  for (uint32_t i = 0; i < layout.planes; ++i) {
    const DptPlaneLayout& l = layout.plane[i];
    const DptPlaneInput& p = planes[i];
    for (; at < l.first_entry; ++at) table[at] = padding;   // up to the plane's 2 MB boundary
    if (!l.remapped) {
      for (uint64_t e = 0; e < l.entries; ++e) {
        if (p.first_page > UINT64_MAX - e || !pages.pte(p.first_page + e, &table[at])) [[unlikely]] return DptError::BadPage;
        ++at;
      }
      continue;
    }
    for (uint32_t row = 0; row < p.height_tiles; ++row) {
      const uint64_t source_row = p.first_page + uint64_t{row} * p.source_stride_tiles;
      if (source_row < p.first_page) [[unlikely]] return DptError::BadPage;
      for (uint32_t column = 0; column < p.width_tiles; ++column) {
        if (!pages.pte(source_row + column, &table[at])) [[unlikely]] return DptError::BadPage;
        ++at;
      }
      if (row + 1 == p.height_tiles) break;   // the last row ends at the view's width
      for (uint32_t column = p.width_tiles; column < l.stride_tiles; ++column) table[at++] = padding;
    }
  }
  return DptError::None;
}

bool dpt_set_enabled(driver::IRegisterSpace& registers, const DisplayInfo& info, uint8_t pipe, uint8_t plane, bool use) {
  if (!dpt_supported(info) || !info.has_pipe(pipe)) [[unlikely]] return false;
  if (info.version == 13) {
    registers.update32(reg::kChickenMisc2, reg::kChickenMiscDisableDpt.mask(), use ? 0u : reg::kChickenMiscDisableDpt.mask());
    return true;
  }
  if (plane >= info.planes_per_pipe[pipe]) [[unlikely]] return false;
  registers.update32(reg::PlaneChicken(pipe, plane), reg::kPlaneChickenDisableDpt.mask(), use ? 0u : reg::kPlaneChickenDisableDpt.mask());
  return true;
}

}  // namespace hardware::intel_display_skl
