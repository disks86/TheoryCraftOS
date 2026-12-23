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

// The slices, subslices and EUs of a Gen9 GT as the fuses report them (docs/Hardware/Intel/Gen9Skylake.md 3.2), the capabilities that
// follow from them (3.2, 15.4), the static limits of the GT size (3.3), the media engines left on by FUSE2 (1.3), and the
// R_PWR_CLK_STATE value a render context carries (15.4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

inline constexpr uint32_t kFuse2 = 0x9120;
inline constexpr uint32_t kEuDisable0 = 0x9134;   // + 4 * slice
inline constexpr uint32_t kMaxSlices = 3;
inline constexpr uint32_t kMaxSubslices = 4;      // bit positions: 0 to 2 on LP, 0 to 3 on big core
inline constexpr uint32_t kEusPerSubslice = 8;

// R_PWR_CLK_STATE (render base + 0xC8) fields (15.4).
inline constexpr uint32_t kRpcsEnable = 1u << 31;
inline constexpr uint32_t kRpcsSliceCountRequest = 1u << 18;
inline constexpr uint32_t kRpcsSliceShift = 15;
inline constexpr uint32_t kRpcsSubsliceCountRequest = 1u << 11;
inline constexpr uint32_t kRpcsSubsliceShift = 8;
inline constexpr uint32_t kRpcsEuMaxShift = 4;
inline constexpr uint32_t kRpcsEuMinShift = 0;

struct IntelSklTopology {
  uint8_t slice_mask = 0;                              // bit s: slice s enabled
  uint8_t subslice_mask = 0;                           // enabled subslice positions, the same in every slice
  uint8_t eus[kMaxSlices][kMaxSubslices] = {};         // EUs of each subslice of an enabled slice (0 where absent)
  uint8_t eu_mask[kMaxSlices][kMaxSubslices] = {};     // which of its eight EUs are on (the inverse of its EU_DISABLE byte)
  uint8_t subslice_7eu[kMaxSlices] = {};               // per slice: the subslices that have exactly 7 EUs (16.2 IZ hashing)
  uint32_t slice_count = 0;
  uint32_t subslices_per_slice = 0;
  uint32_t subslice_total = 0;
  uint32_t eu_total = 0;
  uint32_t eu_per_subslice = 0;                        // rounded-up average
  bool slice_power_gating = false;
  bool subslice_power_gating = false;
  bool eu_power_gating = false;
  bool pooled_eu = false;
  uint32_t min_eu_in_pool = 0;                         // 9 when pooled (3.2), else 0
  uint32_t media_pair_fuse = 0;                        // FUSE2 bits 19:18 (1.3)
  EngineMask engines = 0;                              // the engines of the device after the media fuse

  // The value of the context's R_PWR_CLK_STATE slot (15.4); 0 when no gating capability is present (the hardware keeps all on).
  uint32_t power_clock_state() const;
  // The first enabled slice and its first enabled subslice (the MCR selector default, 6.3 and 16.1).
  uint32_t first_slice() const;
  uint32_t first_subslice() const;
};

// Decodes FUSE2 and the three EU_DISABLE registers (only those of enabled slices are looked at). Invalid when no slice or no subslice
// is enabled, the media pair field says neither pair is on, or a register reads all-ones.
[[nodiscard]] intel_mem::MemStatus decode_topology(const IntelSklIdentity& identity, uint32_t fuse2, const uint32_t (&eu_disable)[kMaxSlices],
                                                   IntelSklTopology* out);
// Reads the fuses through the uncore (FUSE2 and EU_DISABLE are in the GT well's range) and decodes them. Dead for all-ones, NoWake if
// the well could not be woken.
[[nodiscard]] intel_mem::MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, IntelSklTopology* out);

// The static limits of 3.3.
struct IntelSklLimits {
  uint32_t design_slices, design_subslices, design_eus_per_subslice;
  uint32_t l3_banks;
  uint32_t max_vs_threads;            // also HS, DS, GS
  uint32_t max_ps_threads_per_psd;
  uint32_t max_cs_threads;            // per subslice
  uint32_t urb_min[4];                // VS, HS, DS, GS entries (HS: 0 = one granule when the stage is used)
  uint32_t urb_max[4];
  uint32_t urb_limit_kib;             // 0: none; GT4: 1008
  uint32_t push_constant_kib;         // 32 on every part
};
IntelSklLimits limits_of(const IntelSklIdentity& identity);

// The thread count programmed into MEDIA_VFE_STATE (3.3, 11.7): CS threads per subslice times the enabled subslices, minus one.
uint32_t vfe_max_threads(const IntelSklLimits& limits, const IntelSklTopology& topology);

}  // namespace hardware::intel_skl
