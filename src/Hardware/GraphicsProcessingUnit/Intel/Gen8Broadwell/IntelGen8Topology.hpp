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

// Slices, subslices and EUs from the fuses (docs/Hardware/Intel/Gen8Broadwell.md 5.9), the eDRAM capability, the power-gating abilities
// that follow, the R_PWR_CLK_STATE request of one context, and the thread-count values the state packets take (1.3, 11.5, 11.6).
//
// Decoding is split from reading: decode_broadwell() and decode_cherryview() take the register values, read_topology() reads them through
// the uncore (the fuse registers lie in the render well).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

inline constexpr uint32_t kMaxSlices = 3;             // GEN8_FUSE2 has three slice-enable bits
inline constexpr uint32_t kMaxSubslicesPerSlice = 3;  // and three subslice-disable bits
inline constexpr uint32_t kMaxEusPerSubslice = 8;

struct Gen8Topology {
  uint8_t slice_mask = 0;                                         // bit s: slice s present
  uint8_t subslice_mask[kMaxSlices] = {};                         // bit n: subslice n of the slice present
  uint8_t eu_mask[kMaxSlices][kMaxSubslicesPerSlice] = {};        // bit e: EU e of the subslice present
  uint32_t slices = 0;
  uint32_t subslices = 0;                                         // in all slices
  uint32_t eus = 0;                                               // in all subslices
  uint32_t max_subslices_per_slice = 0;
  uint32_t max_eus_per_subslice = 0;                              // the largest subslice
  bool uniform = true;                                            // every present subslice has the same EU count (5.9: expected on CHV)
  // Power gating (5.9): Broadwell gates slices when it has more than one; Cherryview gates subslices when it has two and EUs when a
  // subslice has more than two.
  bool slice_power_gating = false;
  bool subslice_power_gating = false;
  bool eu_power_gating = false;
  bool has_edram = false;                                         // HSW_EDRAM_CAP bit 0 (Broadwell); 128 MiB when set
};

// GEN8_FUSE2 (0x9120), EU_DISABLE0..2 (0x9134, 0x9138, 0x913c). Dead if any reads all-ones, Invalid if no slice, subslice or EU is left.
[[nodiscard]] MemStatus decode_broadwell(uint32_t fuse2, uint32_t eu_disable0, uint32_t eu_disable1, uint32_t eu_disable2, Gen8Topology* out);
// CHV_FUSE_GT (0x182168). Dead for all-ones, Invalid if no subslice or EU is left.
[[nodiscard]] MemStatus decode_cherryview(uint32_t fuse, Gen8Topology* out);

// Reads the fuses (and on Broadwell HSW_EDRAM_CAP) through the uncore and decodes them. NoWake if the render well could not be woken.
[[nodiscard]] MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, Gen8Topology* out);

// R_PWR_CLK_STATE (RCS + 0xc8, 5.9) for a context that asks for a smaller configuration. All zero (`slices` 0) is "no request", the value
// Linux leaves on Gen8. BadArgument for a request the topology cannot meet (more slices or subslices than present, min > max, EUs above
// the largest subslice, a field that does not fit).
struct Gen8PowerClockRequest {
  uint32_t slices = 0;              // 0: not requested
  uint32_t subslices = 0;           // per slice; 0: not requested
  uint32_t min_eus = 0, max_eus = 0;   // per subslice; both 0: not requested
};
[[nodiscard]] MemStatus encode_power_clock_state(const Gen8Topology& topology, const Gen8PowerClockRequest& request, uint32_t* value);

// Compute threads per subslice (1.3). Mainline: the platform limit (42 on Cherryview whatever the part). Topology: Cherryview raised to
// (EUs per subslice) x 7 when that is larger (mesa-amber), never lowered; Broadwell unchanged.
enum class Gen8ComputeThreadPolicy : uint8_t { Mainline, Topology };
uint32_t compute_threads_per_subslice(const Gen8DeviceInfo& device, const Gen8Topology& topology, Gen8ComputeThreadPolicy policy);
// Thread IDs a subslice numbers for scratch sizing: 8 EUs x 7 threads on every part (a 6-EU subslice still numbers as 8).
inline constexpr uint32_t kScratchThreadIdsPerSubslice = 8 * 7;

// The "maximum number of threads" fields (11.5): VS, HS, DS = limit - 1; GS = limit / 2 - 1; PS per dispatcher = 64 - 2 = 62.
struct Gen8ThreadFields {
  uint32_t vs, hs, ds, gs, ps_per_psd;
};
Gen8ThreadFields thread_fields(const Gen8Limits& limits);
// MEDIA_VFE_STATE maximum threads (11.6): threads per subslice x subslices - 1. 0 if the topology has no subslice.
uint32_t vfe_max_threads(uint32_t threads_per_subslice, const Gen8Topology& topology);

}  // namespace hardware::intel_gen8
