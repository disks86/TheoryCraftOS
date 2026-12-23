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

// The GPU memory that user space allocates for a PowerVR Rogue HWRT data set, and the values it passes to CREATE_HWRT_DATASET
// (docs/Hardware/Imagination/PowerVrRogue.md section 11, "Render target data", and section 10, "HWRT data sets"):
//
//   macrotiles     samples in x / y (1: 1x1, 2: 1x2, 4: 2x2, 8: 2x4); macrotiles per axis 4, or 1 with the simple internal parameter format at a
//                  version other than 2; mtile_x1 as section 10 gives it; tiles per macrotile = mtile_x1 * samples in x (likewise y).
//   vheap + RTC    PM_VHEAP_TABLE_SIZE dwords (alignment 16); for layers > 1 the render-target caches follow at a 64-byte boundary:
//                  (TEAC + TE + VCE, one more TE with BRN48545) * 256 bytes.
//   tail pointers  max(nextpow2(mtiles_x * tiles_per_mtile_x), nextpow2(likewise y))^2 entries (/4 at parameter format 2) * 8 bytes; for
//                  layers > 1 a 4 KiB-aligned stride (tpc_stride in 4 KiB pages) times the layers; the buffer rounded to 64 bytes.
//   MMU list       (PC + PD + PT pages) * 2 address spaces * 4 bytes, rounded to 4 KiB, per RT data, from the free lists' total pages.
//   macrotile array  mtiles_x * mtiles_y * 8 bytes per RT data (none with the simple internal parameter format).
//   region headers (mtiles_x * tiles_per_mtile_x / g) * (likewise y / g) * header size, g = 2 at parameter format 2; header 6 bytes at the simple
//                  format v2, else 5; 64-aligned with the simple format, 4 KiB-aligned for layers > 1; per RT data the stride times the layers.
//   rgn_header_size  the CREATE_HWRT_DATASET value: region headers per macrotile (times the macrotiles with the simple format, /4 at format 2),
//                  or, without the simple format, the dwords of one macrotile's headers.
//   ISP merge      on cores with ERN42307 (not ROGUEXE cores with 16-pixel tiles): lower = 0.267949f / width, upper = 1.732051f / width,
//                  scale = width * 16 / (1.732051f - 0.267949f), as float bit patterns; the same for the height.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"

namespace hardware::pvr_rogue {

struct RtSizingArgs {
  uint32_t width = 0, height = 0, samples = 0, layers = 0;
  uint64_t free_list_pages = 0;   // the local and the global free list's maximum pages together
  // ERN42307 is a user-space enhancement: the firmware's device-information block does not list it (Mesa's core table, PowerVrRogue.DeviceInfo.md).
  bool ern42307 = false;
};

struct RtSizing {
  uint32_t samples_x = 0, samples_y = 0;
  uint32_t mtiles_x = 0, mtiles_y = 0;
  uint32_t tiles_per_mtile_x = 0, tiles_per_mtile_y = 0;
  // One buffer: the virtual heap table, then (layers > 1) the render-target caches at rtc_offset.
  uint32_t vheap_table_bytes = 0, rtc_offset = 0, rtc_bytes = 0, vheap_rtc_bytes = 0;
  static constexpr uint32_t kVheapAlignment = 16;
  // Tail-pointer cache: the CREATE_HWRT_DATASET tpc_size and tpc_stride, and the buffer's size.
  uint64_t tpc_size = 0;
  uint32_t tpc_stride = 0;
  uint64_t tpc_buffer_bytes = 0;
  // Per RT data (two of each).
  uint32_t mlist_bytes = 0;
  uint32_t macrotile_array_bytes = 0;
  uint64_t region_header_stride = 0, region_header_bytes = 0;
  uint32_t rgn_header_size = 0;
  bool isp_merge = false;
  uint32_t isp_merge_lower_x = 0, isp_merge_lower_y = 0, isp_merge_upper_x = 0, isp_merge_upper_y = 0, isp_merge_scale_x = 0, isp_merge_scale_y = 0;
};

// False for a size, sample count (1, 2, 4, 8) or layer count that is zero or not supported, for a core whose tile size or parameter format
// version is missing or not one the document lists, and for free-list totals over the 2 GiB parameter-buffer space of each list.
[[nodiscard]] bool rt_sizing(const PvrRogueDeviceInfo& info, const RtSizingArgs& args, RtSizing* out);

}  // namespace hardware::pvr_rogue
