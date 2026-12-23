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

// Display page tables, version 13+ (docs/Hardware/Intel/DisplaySkylakeAndLater.md 9.3):
//
//   dpt_used / dpt_pot_remap      whether a framebuffer goes through a DPT (tiled, version 13+) and whether its views are remapped to a
//                                 power-of-two stride (Alder Lake-P and version 14+)
//   dpt_layout                    the DPT address space of a framebuffer: per colour plane the first PTE (2 MB = 512 PTE boundaries),
//                                 the remapped stride in tiles (source stride for CCS, else the visible width; at least 8; a power of
//                                 two) and the PTE count; PLANE_SURF and PLANE_STRIDE values with the DPT
//   dpt_fill                      writes the 64-bit GGTT-format PTEs, row by row of tiles, with the padding entries
//   dpt_set_enabled               CHICKEN_MISC_2 DISABLE_DPT (version 13) or PLANE_CHICKEN DISABLE_DPT (14+)
//
// The PTE values are the family unit's (the GGTT entry encoding, PAT index and local-memory bit belong to MemoryAndSubmission.md):
// it supplies them through IDptPages. A DPT holds physical addresses and must never be mapped where an untrusted client can reach it.
// DPT contents in stolen memory are lost across suspend: dpt_fill again on resume.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kDptPageBytes = 4096;
inline constexpr uint32_t kDptPlaneBoundaryEntries = 512;    // 2 MB of DPT address space
inline constexpr uint32_t kDptMinimumStrideTiles = 8;
inline constexpr uint32_t kDptMaxPlanes = 4;

[[nodiscard]] constexpr bool dpt_supported(const DisplayInfo& info) { return info.version >= 13; }
// Tiled framebuffers go through a DPT from version 13 (DG2: must); linear ones never.
[[nodiscard]] constexpr bool dpt_used(const DisplayInfo& info, Modifier modifier) { return dpt_supported(info) && modifier != Modifier::Linear; }
[[nodiscard]] constexpr bool dpt_pot_remap(const DisplayInfo& info) { return info.platform == Platform::AlderLakeP || info.version >= 14; }

// One colour plane of a framebuffer, in tiles (one tile = one 4 KB page).
struct DptPlaneInput {
  uint64_t first_page = 0;           // the plane's first page within the framebuffer object
  uint32_t source_stride_tiles = 0;  // tiles per row in the object
  uint32_t width_tiles = 0;          // visible width in tiles
  uint32_t height_tiles = 0;         // rows of tiles
  bool ccs = false;                  // a CCS framebuffer (the remapped stride keeps the source stride)
};

struct DptPlaneLayout {
  uint32_t first_entry = 0;          // PTE index in the DPT
  uint32_t stride_tiles = 0;         // the remapped stride (PLANE_STRIDE), or the source stride without the remap
  uint32_t entries = 0;              // PTEs of this plane's view
  bool remapped = false;
};

struct DptLayout {
  uint32_t planes = 0;
  DptPlaneLayout plane[kDptMaxPlanes];
  uint32_t total_entries = 0;        // the DPT size in PTEs (x 8 bytes)
  uint64_t bytes() const { return uint64_t{total_entries} * 8u; }
};

enum class DptError : uint8_t { None, Unsupported, BadPlane, TooLarge, NoRoom, BadPage };
const char* dpt_error_name(DptError error);

// The remapped stride of 9.3 for one plane (the source stride without the remap). 0 when it does not fit 32 bits.
[[nodiscard]] uint32_t dpt_stride_tiles(const DisplayInfo& info, const DptPlaneInput& plane);
[[nodiscard]] DptError dpt_layout(const DisplayInfo& info, ArrayView<const DptPlaneInput> planes, DptLayout* out);
// PLANE_SURF for colour plane `plane`: the GGTT address of its first PTE (DPT GGTT address + DPT-space offset / 512).
[[nodiscard]] constexpr uint64_t dpt_plane_surface(uint64_t dpt_ggtt, const DptPlaneLayout& plane) { return dpt_ggtt + uint64_t{plane.first_entry} * 8u; }
// The GGTT alignment of the DPT itself: the surface's alignment in DPT space / 512 (at least a page).
[[nodiscard]] uint32_t dpt_table_alignment(const DisplayInfo& info, Modifier modifier, bool async);

// The PTEs the DPT holds.
class IDptPages {
 public:
  // The GGTT-format PTE of page `page` of the framebuffer object; false when the object has no such page.
  [[nodiscard]] virtual bool pte(uint64_t page, uint64_t* out) const = 0;
  // A padding entry (the scratch page; it need not be valid, 9.3).
  virtual uint64_t padding_pte() const = 0;

 protected:
  IDptPages() = default;
  ~IDptPages() = default;
};

// Writes the whole DPT (`table` has at least layout.total_entries entries); entries between planes and past each row's width are
// padding.
[[nodiscard]] DptError dpt_fill(const DptLayout& layout, ArrayView<const DptPlaneInput> planes, const IDptPages& pages, ArrayView<uint64_t> table);

// Turns DPT use on or off for a plane: version 13 CHICKEN_MISC_2 (all planes), 14+ PLANE_CHICKEN(pipe, plane). False below 13.
[[nodiscard]] bool dpt_set_enabled(driver::IRegisterSpace& registers, const DisplayInfo& info, uint8_t pipe, uint8_t plane, bool use);

}  // namespace hardware::intel_display_skl
