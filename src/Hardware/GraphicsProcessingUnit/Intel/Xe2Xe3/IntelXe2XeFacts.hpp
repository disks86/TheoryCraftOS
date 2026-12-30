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
// What the xe user interface (docs/Hardware/Intel/Xe2Xe3.md 17) tells user space about one Xe2 / Xe3 / Xe3P device, and what it
// allows: the XeDeviceFacts that IntelMem's DEVICE_QUERY answers from and the XeDeviceConfig its other ioctls check, filled from what
// this unit found at bring-up:
//
//   config (query 2)          PCI device ID and revision (1.2), local memory (1.5), the 4 KiB minimum alignment (no 64 KiB VRAM
//                             pages on these parts: 9.3 maps local memory with 4 KiB entries too), the VA width of 1.5, and the flags
//                             the kernel backend carries out: the low-latency hint (a GuC scheduling flag, so only with GuC
//                             submission), no-compression (every version here is 20 or later), the state-cache property of 10.3
//                             (only where there is a render engine), purgeable buffers. CPU-address mirroring is not reported: it
//                             needs fault-mode VMs (F9).
//   engines (query 0)         the fused engines of both GTs (7.4), compute engines only as CCS mode exposes them (7.6), numbered per
//                             class and GT in 3.1 order, the same numbering IntelXe2Submission gives logical instances; gsccs0 (class
//                             "other") is the kernel's and is never reported.
//   memory regions (query 1)  system memory as instance 0 and, on a discrete part, the usable local memory (9.1) as instance 1 with its
//                             CPU-visible part (the BAR 2 window); stolen memory is the kernel's.
//   GT list (query 3)         the primary GT (type main) and the media GT (type media), tile 0, the reference clock of 7.3, the IP
//                             version and stepping from GMD_ID (1.3).
//   topology (query 5)        per GT the geometry and compute Xe-core masks (4 bytes per fuse word), the SIMD16 EU mask (type 5, 4
//                             bytes) and, on the primary GT, the L3 bank mask of 7.4; the media GT reports its (empty) Xe-core and EU
//                             masks and no L3 mask. See the status file for the mask sizes, which the document does not give.
//   hwconfig (query 4)        the primary GT's GuC table, not owned (kept by its GuC).
//   uC versions (query 7)     the GuC submission interface version with GuC submission; HuC: not running (checklist I1).
//   OA units (query 8)        13.2.1's units with the engines attached to each (as the user interface numbers them), the GT's
//                             reference clock as the OA timestamp frequency (13.2.2), and the capabilities IntelXe2Oa carries out
//                             (base, OA buffer size, OAM units, the GT id field; not syncs or wait-for-reports). Reported only when
//                             the caller says the observation ioctl is offered.
//   EU stall (query 10)       13.3's 64-byte records, 512 KiB per Xe-core and the seven rates 251 x m cycles; also only with the
//                             observation ioctl, and only on a GT with Xe-cores.
//   PXP (query 9)             ENODEV: no protected-content session is implemented.
//
// Everything is a pure function of its inputs; nothing here touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// One GT as 17 reports it. `topology` null: the GT is not reported (it did not come up).
struct Xe2XeGtInput {
  const Xe2Topology* topology = nullptr;
  Xe2Clock clock;
  // The compute engines CCS mode gives to users (7.6, CcsModeResult::exposed); ignored on the media GT.
  EngineMask exposed_compute = 0;
};

struct Xe2XeFactsInputs {
  Xe2Identity identity;
  Xe2XeGtInput primary;
  Xe2XeGtInput media;
  uint64_t system_memory_bytes = 0;          // the RAM user buffers may be placed in (region 0)
  const Xe2LocalMemory* local = nullptr;     // a discrete part's probed local memory (9.1); null on integrated parts
  bool guc_submission = false;
  uint16_t guc_major = 0, guc_minor = 0, guc_patch = 0;   // the GuC submission interface version (8.2)
  ConstByteView hwconfig;                    // the primary GT's GuC hardware-config table; empty: none. Not owned
  bool observation = false;                  // the observation ioctl (0x0B) is offered: report OA units and EU stall
};

enum class Xe2XeFactsStatus : uint8_t {
  Ok,
  BadArgument,   // an invalid identity, no primary GT, a GT without a valid clock, local memory missing on a discrete part or given
                 // for an integrated one, a topology of the wrong GT
  NoSpace,       // a table of XeDeviceFacts is full, or a mask is longer than XeTopologyMask holds
};
const char* xe_facts_status_name(Xe2XeFactsStatus status);

// The user-interface class of an engine (3.1); false for gsccs0.
[[nodiscard]] bool xe_engine_class(EngineId engine, intel_mem::XeEngineClass* out);

// The engines users see (7.4 fuses, 7.6 for compute): a mask over EngineId.
EngineMask xe_user_engines(const Xe2XeFactsInputs& inputs);

// The user-interface instance of a reported engine (its position among the reported engines of its class on its GT, in 3.1 order).
// False for an engine that is not reported.
[[nodiscard]] bool xe_engine_instance(const Xe2XeFactsInputs& inputs, EngineId engine, uint16_t* out);

// The topology masks of one GT (query 5). NoSpace when a mask does not fit XeTopologyMask.
[[nodiscard]] Xe2XeFactsStatus xe_topology_masks(const Xe2Topology& topology, uint16_t graphics_version, intel_mem::XeGtFacts* gt);

// The OA unit capabilities this unit reports (DRM_XE_OA_CAPS_*).
uint64_t xe_oa_capabilities();

// 17 for the xe interface. `out` is filled from scratch. BadArgument leaves it as it was; after NoSpace it holds what was filled
// before the full table and must not be used.
[[nodiscard]] Xe2XeFactsStatus make_xe_facts(const Xe2XeFactsInputs& inputs, intel_mem::XeDeviceFacts* out);

// What the ioctls allow on the part: no fault-mode VMs (F9), bind-time decompression checked against flat CCS (`flat_ccs`: the
// firmware left it enabled, 7.1 step 15), multi-queue groups on the graphics versions of 1.3 that have them, parallel queues on the
// video decode and enhancement classes (3.1, 13), multi-queue groups only with GuC submission, the 1 ms default timeslice of 7.5.
intel_mem::XeDeviceConfig make_xe_config(const Xe2Identity& identity, bool flat_ccs, bool guc_submission);

}  // namespace hardware::intel_xe2
