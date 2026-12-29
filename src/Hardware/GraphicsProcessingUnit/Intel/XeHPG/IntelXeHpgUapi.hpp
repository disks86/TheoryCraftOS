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

// What user space is told about one Xe-HPG / Xe-LPG device (docs/Hardware/Intel/XeHPG.md 17.1): the facts that the memory-and-submission
// unit's xe DEVICE_QUERY (IntelMemXeQuery) and i915 GETPARAM / QUERY (IntelMemI915Info) answer from, filled from what the device found at
// bring-up:
//
//   PCI device ID and revision        the PCI function (CHIPSET_ID / REVISION; xe config key 0)
//   graphics / media version          GMD_ID on Meteor Lake / Arrow Lake (xe GT list ip_ver_*; 0 on DG2 / ATS-M, which have none)
//   engines                           the fused engine list of each GT (7.5) with the CCS mode applied (10.6); the GSC engine is the
//                                     kernel's and is not reported
//   memory regions                    system memory, and on DG2 / ATS-M the usable local memory below the flat-CCS store with its
//                                     CPU-visible part (9.1); stolen memory is the kernel's
//   minimum alignment, VA bits        64 KiB on parts with local memory (9.1), 48 bits (9.4)
//   topology                          geometry and compute DSS, EUs per DSS, L3 banks (7.5)
//   timestamp frequency               the reference clock of 7.4; the OA timestamp per 13 (Wa_14015568240 / Wa_18013179988)
//   flat CCS / VRAM                   from the feature summary (1.4)
//
// Not available yet, and reported as absent rather than invented: the hwconfig blob (status item E2: an empty blob, so the query gives
// ENODEV / an empty answer), GuC and HuC versions (G4: no GuC submission, HuC status ENODEV), PXP (K2: ENODEV), OA units (K3: none).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

// One GT as 17.1 reports it. `topology` and `engines` null: the GT does not exist (the media GT of DG2 / ATS-M).
struct XeHpgUapiGt {
  const XeHpgTopology* topology = nullptr;
  const XeHpgEngineList* engines = nullptr;
  ReferenceClock clock;
};

struct XeHpgUapiInputs {
  uint16_t pci_device_id = 0;
  XeHpgUapiGt primary;
  XeHpgUapiGt media;                        // Meteor Lake / Arrow Lake only
  uint64_t system_memory_bytes = 0;         // the RAM user buffers may be placed in (region 0)
  uint64_t system_free_bytes = 0;           // i915 unallocated size of region 0
  const LocalMemoryLayout* local = nullptr; // DG2 / ATS-M: the probed layout (9.1)
  uint64_t local_free_bytes = 0;            // i915 unallocated sizes of the local region
  uint64_t local_free_visible_bytes = 0;
  bool default_context_recorded = false;    // 10.2 ran at bring-up (7.1 step 18): i915 reports context isolation per class
  ConstByteView hwconfig;                   // the GuC's hwconfig table (8.4); empty until item E2. Not owned
};

// The xe engine class and the i915 engine class of an engine. False for the GSC engine (class OTHER), which neither interface reports.
[[nodiscard]] bool xe_engine_class(intel_mem::EngineClass engine_class, intel_mem::XeEngineClass* out);
[[nodiscard]] bool i915_engine_class(intel_mem::EngineClass engine_class, intel_mem::I915EngineClass* out);

// The i915 capabilities of an engine (13): HEVC on every video engine (HCP), SFC on the even video engines and on every video
// enhancement engine; 0 for the other classes.
uint64_t i915_engine_capabilities(const XeHpgEngine& engine);

// 13: the OA timestamp frequency. Wa_14015568240 (12.55 to 12.60) and Wa_18013179988 (12.55, 12.70 to 12.74) cover every part of the
// family, so it is the timestamp frequency shifted back by the CTC shift: timestamp << (3 - shift).
uint32_t oa_timestamp_hz(const XeHpgIdentity& identity, const ReferenceClock& clock);

// The topology masks of one GT in the xe form (7.5): geometry DSS (4 bytes), compute DSS (4 bytes), L3 banks (8 bytes), EUs per DSS
// (4 bytes), each little-endian as the fuse registers give them. A GT without DSS (the media GT) has no masks.
void xe_topology_masks(const XeHpgTopology& topology, intel_mem::XeGtFacts* gt);

// 17.1 for the xe interface. BadArgument for an invalid identity, a missing primary GT, a media GT on DG2 / ATS-M or none on Meteor
// Lake / Arrow Lake, local memory missing on a discrete part or given for an integrated one, a GT without a clock, or a DSS mask beyond
// 32 bits; NoSpace when an engine or region table of the facts is full.
[[nodiscard]] XeHpgStatus make_xe_facts(const XeHpgIdentity& identity, const XeHpgUapiInputs& inputs, intel_mem::XeDeviceFacts* out);

// 17.1 for the i915 interface (on top of intel_mem::make_i915_facts): one slice of 32 subslices with 16 EUs each (the DSS fuse registers
// are 32 bits, an EU fuse bit is a pair), the geometry subslices, engines of every GT in class order with their uabi instances, system
// memory and the local region (stolen memory is the kernel's and is not listed), the command-streamer and OA clocks, context isolation
// when the default context was recorded. Same errors as make_xe_facts.
[[nodiscard]] XeHpgStatus make_i915_facts(const XeHpgIdentity& identity, const XeHpgUapiInputs& inputs, intel_mem::I915DeviceFacts* out);

}  // namespace hardware::intel_xehpg
