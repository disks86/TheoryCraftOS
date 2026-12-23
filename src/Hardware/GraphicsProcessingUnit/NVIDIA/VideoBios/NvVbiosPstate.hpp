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

// Building P-states from the video BIOS (docs/Hardware/Nvidia/VideoBios.PerfTables.md section 2, "Building P-states"): a perf entry
// gives a P-state with its voltage id, fan duty, PCIe speed and clocks; on version 0x40 the clocks of the "core" domains are clamped by
// the boost table; the cstep table adds one clock state per extra entry from the P-state's highest down to 0, keeping only those whose
// vmap minimum voltage the regulator can reach; the vpstate table gives the base and boost graphics clocks.
//
// Nothing is allocated: the caller gives the storage for the clock states. The functions only read the image.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

// The "core" domains of the version 0x40 sub-entries (bit d = VBIOS domain index d). The document marks them for GK104 and later (to
// Pascal): 0x00 graphics, 0x01 hub "hubk07", 0x02 ROP, 0x04 hub "hubk06". It marks none for the GF100 and GT215 families, whose BIOSes
// have no boost or cstep tables anyway.
inline constexpr uint32_t kCoreDomainsGk104 = (1u << 0x00) | (1u << 0x01) | (1u << 0x02) | (1u << 0x04);
inline uint32_t core_domain_mask(uint32_t chipset) { return chipset >= 0xe0 ? kCoreDomainsGk104 : 0; }

struct NvVbiosPstateInputs {
  const NvVbiosPerfHeader* perf = nullptr;        // required
  uint32_t chipset = 0;                           // PMC_BOOT_0 chipset (memory clock scale of perf 0x21 - 0x24)
  uint32_t core_domains = 0;                      // core_domain_mask(chipset), or the family unit's own
  const NvVbiosBoostHeader* boost = nullptr;      // nullptr: no boost table
  const NvVbiosCstepHeader* cstep = nullptr;      // nullptr: no clock states
  const NvVbiosVmapTable* vmap = nullptr;         // nullptr: voltage id n means n x 10000 uV
  uint32_t regulator_max_uv = 0;                  // the voltage regulator's maximum; 0 = unknown (no state is dropped for its voltage)
};

struct NvVbiosPstate {
  uint32_t perf_index = 0;
  NvVbiosPerfEntry entry;                         // the perf entry as read (clocks before the boost clamp)
  // Version 0x40: the domain clocks after the boost clamp of the core domains (other versions: 0, see entry's named clocks).
  uint8_t domain_count = 0;
  uint32_t domain_khz[NvVbiosPerfEntry::kMaxDomains] = {};
  bool boost_applied = false;                     // the boost table had an entry for this P-state
  // The cstep entry of this P-state, if any.
  bool has_cstep = false;
  uint8_t cstep_highest = 0;                      // index of the highest extra entry it may use
};

// Steps 1 and 2 for perf entry `index`. Absent for an unused entry or an index past the count; a boost table that runs past the image
// is reported (Truncated); an unusable boost or cstep table (another status) leaves the clocks unclamped / the P-state without states.
[[nodiscard]] NvVbiosTableStatus build_pstate(const NvVbiosRom& rom, const NvVbiosPstateInputs& inputs, uint32_t index, NvVbiosPstate* out);

struct NvVbiosClockState {
  uint8_t cstep_index = 0;                        // the extra entry it came from
  uint8_t voltage_id = 0;
  uint32_t min_uv = 0;                            // the vmap minimum of voltage_id
  uint32_t cstep_khz = 0;                         // the extra entry's frequency, before the clamp
  uint32_t domain_khz[NvVbiosPerfEntry::kMaxDomains] = {};   // core domains: cstep_khz clamped by boost; others: the P-state's clock
};

struct NvVbiosClockStateList {
  uint32_t count = 0;                             // states written to the storage, highest cstep index first
  uint32_t dropped_unreachable = 0;               // vmap minimum above the regulator maximum
  uint32_t dropped_unknown_voltage = 0;           // the vmap could not evaluate the id (no entry, a link loop): not reachable either
};

// Step 3: the clock states of `pstate` into `storage` (at most 256 are possible: the extra index is a byte). Absent when the P-state has
// no cstep entry or is not a version 0x40 entry (the only form with clock domains); Invalid when the entry's highest index is past the
// extra entries or `storage` is too small; Truncated for an extra entry or vmap entry past the image.
[[nodiscard]] NvVbiosTableStatus build_clock_states(const NvVbiosRom& rom, const NvVbiosPstateInputs& inputs, const NvVbiosPstate& pstate,
                                                    ArrayView<NvVbiosClockState> storage, NvVbiosClockStateList* out);

// Step 4: the vpstate base clock (header +0x11, the specification's reading) and boost clock (+0x10).
struct NvVbiosGraphicsClockLimits {
  bool has_base = false, has_boost = false;
  uint32_t base_khz = 0, boost_khz = 0;
  // A driver may cap the graphics clock at the boost clock.
  uint32_t cap(uint32_t khz) const { return has_boost && khz > boost_khz ? boost_khz : khz; }
};
// Ok with whatever the header names (either may be missing); a named entry past the table is Invalid, one past the image Truncated.
[[nodiscard]] NvVbiosTableStatus graphics_clock_limits(const NvVbiosRom& rom, const NvVbiosVpstateHeader& header, NvVbiosGraphicsClockLimits* out);

}  // namespace nv_vbios
}  // namespace hardware
