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

// The PGRAPH topology of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 7.8 and 7.9 step 8): the GPC / TPC / PPC counts
// read once at start-up, the SM list, the screen tile map, and the floorsweeping and ZCULL register values that the golden-context
// generation writes. The values are computed here as plain lists of register writes (NvMaxwellRegWrites), so that they can be checked
// on their own and written by the PGRAPH init at the point the document gives.
//
//   NvMaxwellGrTopology topo;
//   if (s = nvmaxwell_gr_read_topology(chip, bar0, &topo); s != Ok) ...   // 7.8 "Read once"
//   NvMaxwellRegWrites writes;
//   if (s = nvmaxwell_gr_floorsweep(chip, topo, &writes); s != Ok) ...     // 7.8 program steps 1-10
//   writes.apply(bar0);
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

// Limits of the register layouts of 7.8: eight GPCs (the alpha/beta masks place a GPC per byte of 64 bits), eight TPCs per GPC (TPC
// windows of 0x800 in a GPC's 0x8000), three PPCs (1.3), and at most 31 TPCs in all (the ROP mapping shifts the count until bit 4 is set,
// which never happens from 32 on; the largest chip has 30).
inline constexpr uint32_t kMaxGpcs = 8, kMaxTpcsPerGpc = 8, kMaxPpcs = 3, kMaxTpcTotal = 31;

struct NvMaxwellSm {
  uint8_t gpc = 0, tpc = 0;
};

struct NvMaxwellGrTopology {
  uint8_t gpc_nr = 0;
  uint8_t rop_nr = 0;
  uint8_t ppc_nr = 0;          // PPCs per GPC of the chip (1.3)
  uint8_t tpc_max = 0;         // largest tpc_nr
  uint8_t tpc_total = 0;
  uint8_t ppc_tpc_min = 0, ppc_tpc_max = 0;   // over present PPCs
  uint8_t tpc_nr[kMaxGpcs] = {};
  uint8_t ppc_tpc_mask[kMaxGpcs][kMaxPpcs] = {};
  uint8_t ppc_tpc_nr[kMaxGpcs][kMaxPpcs] = {};
  uint8_t pes_mask[kMaxGpcs] = {};   // GP102..GP108: 0x500c50 bits 3:0
  // The SM list (7.8 step 3): one entry per TPC, in TPC-major order; the position is the SM ID the floorsweep writes.
  NvMaxwellSm sm[kMaxTpcTotal] = {};
  uint8_t sm_nr = 0;
  // The screen tile map (7.8 step 4): tile[i] = the GPC of screen tile i, for i < tpc_total.
  uint8_t tile[kMaxTpcTotal] = {};
  uint8_t row_offset = 0;

  bool ppc_present(uint32_t gpc, uint32_t ppc) const { return ppc_tpc_mask[gpc][ppc] != 0; }
};

// 7.8 "Read once" steps 1-4. BadTopology when a count is 0 where a unit must exist, larger than the chip's maximum (1.3) or the limits
// above, or when a PPC's TPC mask names a TPC the GPC does not have; DeviceLost / PrivError for dead reads.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_read_topology(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellGrTopology* out);
// Steps 3 and 4 on counts already in `topo` (gpc_nr, tpc_nr, tpc_max, tpc_total): the SM list, the tile map and the row offset.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_build_maps(const NvMaxwellChip& chip, NvMaxwellGrTopology* topo);
// The row offset rule of step 4 for chips without a fixed table.
uint8_t nvmaxwell_screen_tile_row_offset(uint32_t tpc_total);

// A list of register writes, in order. A write with mask 0xffffffff replaces the register; any other mask is a read-modify-write.
struct NvMaxwellRegWrite {
  uint32_t offset = 0, value = 0, mask = 0xffffffffu;
};
// About 6 KiB: keep it in the device object or another long-lived place, not on a kernel stack.
struct NvMaxwellRegWrites {
  static constexpr uint32_t kCapacity = 512;
  NvMaxwellRegWrite items[kCapacity];
  uint32_t count = 0;
  bool overflow = false;
  void add(uint32_t offset, uint32_t value, uint32_t mask = 0xffffffffu) {
    if (count == kCapacity) [[unlikely]] {
      overflow = true;
      return;
    }
    items[count++] = NvMaxwellRegWrite{offset, value, mask};
  }
  ArrayView<const NvMaxwellRegWrite> view() const { return ArrayView<const NvMaxwellRegWrite>(items, count); }
  void apply(driver::IRegisterSpace& bar0) const;
};

// 7.8 program steps 1-10 (step 11, the SWDX PES mask, is part of the PGRAPH init: nvmaxwell_gr_swdx_pes_mask).
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_floorsweep(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo, NvMaxwellRegWrites* out);
// The ROP mapping words of step 3: data[0..5], d0, d1.
struct NvMaxwellRopMapping {
  uint32_t data[6] = {};
  uint32_t d0 = 0, d1 = 0;
};
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_rop_mapping(const NvMaxwellGrTopology& topo, NvMaxwellRopMapping* out);
// 7.8 step 11 / 7.9 step 12 (GP102..GP108): OR over g of (pes_mask[g] & 0xf) << 4g. Unsupported on other chips.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_swdx_pes_mask(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo, uint32_t* value);
// 7.9 step 8: the ZCULL bank words and the per-GPC words.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_zcull(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo, NvMaxwellRegWrites* out);

}  // namespace hardware::nv_maxwell
