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

// The i915 information ioctls (docs/Hardware/Intel/MemoryAndSubmission.md 17.1, IoctlSemantics 1.2, 1.13, 1.14): GETPARAM, QUERY and
// REG_READ, answered from one I915DeviceFacts.
//
// The facts are what the device has: most follow from the platform (make_i915_facts fills them), the rest is read or decided by the
// family unit and the other units (the PCI ID and revision, the fused topology, the engines it brought up, the memory regions, the
// GuC/HuC/PXP state, the command-streamer clock) and is filled in before the first ioctl. The facts are read-only while ioctls run, so
// any number of threads may call these functions at once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

// The user-visible engine classes (I915_ENGINE_CLASS_*).
enum class I915EngineClass : uint16_t { Render = 0, Copy = 1, Video = 2, VideoEnhance = 3, Compute = 4 };
inline constexpr uint32_t kI915EngineClassCount = 5;

struct I915EngineFacts {
  I915EngineClass engine_class = I915EngineClass::Render;
  uint16_t instance = 0;             // uabi instance: numbered from 0 per class, in the order the engines were brought up
  uint16_t logical_instance = 0;     // the logical instance within the class (ilog2 of the logical mask)
  uint64_t capabilities = 0;         // I915_VIDEO_CLASS_CAPABILITY_HEVC, I915_VIDEO_AND_ENHANCE_CLASS_CAPABILITY_SFC
  bool has_context_image = false;    // a default (golden) context exists: the engine isolates contexts
};

struct I915RegionFacts {
  uint16_t memory_class = 0;         // 0 system, 1 device-local
  uint16_t memory_instance = 0;
  uint64_t probed_size = 0;
  uint64_t probed_cpu_visible_size = 0;   // local memory: the CPU-visible part (the BAR); system memory: the whole size
  uint64_t unallocated_size = 0;
  uint64_t unallocated_cpu_visible_size = 0;
  bool kernel_private = false;       // a region only the kernel uses (stolen memory): not reported
};

// The slice / subslice / EU masks of the GT's fuses (the per-generation documents say where they are read).
struct I915Topology {
  static constexpr uint32_t kMaxSlices = 8;       // the slice mask is one byte
  static constexpr uint32_t kMaxSubslices = 64;   // per slice
  static constexpr uint32_t kMaxEus = 16;         // per subslice
  uint8_t max_slices = 0;            // 0: no topology known (GETPARAM ENODEV, the topology query ENODEV)
  uint8_t max_subslices = 0;
  uint8_t max_eus_per_subslice = 0;
  uint8_t slice_mask = 0;
  uint64_t subslice_mask[kMaxSlices] = {};
  uint64_t geometry_subslice_mask[kMaxSlices] = {};   // 12.55 and later: the subslices with geometry hardware
  uint16_t eu_mask[kMaxSlices * kMaxSubslices] = {};  // [slice * kMaxSubslices + subslice]
  uint8_t min_eu_in_pool = 0;        // Broxton pooled EUs

  // Sets the masks of one subslice; false outside the limits above.
  [[nodiscard]] bool set_subslice(uint32_t slice, uint32_t subslice, uint16_t eus, bool geometry = false);
  uint32_t subslice_total() const;
  uint32_t eu_total() const;
};

struct I915DeviceFacts {
  static constexpr uint32_t kMaxEngines = 64;
  static constexpr uint32_t kMaxRegions = 8;

  IntelMemDevice device;
  uint16_t pci_device_id = 0;        // CHIPSET_ID
  uint8_t pci_revision = 0;          // REVISION
  uint32_t fence_count = 0;          // NUM_FENCES_AVAIL
  bool has_llc = false;
  bool has_wt = false;               // write-through (eDRAM parts)
  bool has_coherent_ggtt = false;    // MMAP_GTT_COHERENT
  bool has_overlay = false;          // the display's legacy overlay (DisplayLegacy)
  bool has_pooled_eu = false;
  bool has_secure_batches = false;   // gen 2 to 5 (17.1, execbuffer bit 9)
  bool hangcheck = true;             // hang checking enabled
  bool has_gpu_reset = false;        // full-GPU reset (15.3)
  bool has_engine_reset = false;     // per-engine reset (15.3)
  bool guc_submission = false;
  uint32_t scheduler_caps = 0;       // I915_SCHEDULER_CAP_*: the scheduler that runs the engines (scheduler_caps_execlists below)
  int32_t cmd_parser_version = 0;    // command_parser_version()
  uint32_t cs_timestamp_hz = 0;      // CS_TIMESTAMP_FREQUENCY (15.5)
  uint32_t oa_timestamp_hz = 0;      // OA_TIMESTAMP_FREQUENCY (oa_timestamp_frequency below)
  int32_t huc_status = -err::kNoDev; // HUC_STATUS: the GuC/HuC unit's value, or a negated errno that GETPARAM returns
  int32_t pxp_status = -err::kNoDev; // PXP_STATUS: likewise
  bool media_c6_before_c0 = false;   // Meteor Lake media GT stepping A0 to below C0 with media C6 left on by the firmware: PERF_REVISION 6

  I915Topology topology;
  I915EngineFacts engines[kMaxEngines] = {};
  uint32_t engine_count = 0;
  I915RegionFacts regions[kMaxRegions] = {};
  uint32_t region_count = 0;

  ConstByteView hwconfig;            // the hardware-config blob the GuC provided (12.55 and later); empty: none. Not owned
  bool has_guc_version = false;      // GuC submission version for the query (only with GuC submission)
  uint32_t guc_major = 0, guc_minor = 0, guc_patch = 0;

  // Adds an engine; its uabi instance is the number of engines of that class added before it. False when the table is full.
  [[nodiscard]] bool add_engine(I915EngineClass engine_class, uint64_t capabilities, bool has_context_image, uint16_t logical_instance);
  [[nodiscard]] bool add_region(const I915RegionFacts& region);
  const I915EngineFacts* find_engine(uint16_t engine_class, uint16_t instance) const;
};

// The facts that follow from the platform alone: LLC, write-through, coherent GGTT, fences, secure batches, PPGTT, reset, the command
// parser and the scheduler capabilities of this unit's execlist scheduler. The rest stays empty for the family unit to fill.
I915DeviceFacts make_i915_facts(const IntelMemDevice& device, uint16_t pci_device_id);

// I915_PARAM_HAS_SCHEDULER for the execlist scheduler without the GuC: enabled, priorities, semaphores and busy statistics, and
// preemption from gen 9. 0 for ring-buffer submission (no scheduler).
uint32_t scheduler_caps_execlists(const IntelMemDevice& device);
// OA_TIMESTAMP_FREQUENCY: the command-streamer clock, shifted by RPM_CONFIG0's CTC shift (bits 2:1) on DG2 and 12.70 to 12.74.
uint32_t oa_timestamp_frequency(const IntelMemDevice& device, uint32_t cs_timestamp_hz, uint32_t rpm_config0);
// HAS_ALIASING_PPGTT: 0 none, 1 aliasing, 2 full.
int32_t i915_ppgtt_level(const IntelMemDevice& device);

// GETPARAM's value: 0 and *value, or a negated errno (ENODEV for the retired parameters and for zero topology values, EINVAL for an
// unknown parameter and for SLICE_MASK / SUBSLICE_MASK from 12.55). HAS_CONTEXT_FREQ_HINT without GuC submission succeeds with -EINVAL.
[[nodiscard]] int32_t i915_getparam_value(const I915DeviceFacts& facts, const IntelMemCaller& caller, int32_t param, int32_t* value);
// DRM_IOCTL_I915_GETPARAM: the value is written to arg.value in user memory (EFAULT when it cannot be).
[[nodiscard]] int32_t i915_getparam(const I915DeviceFacts& facts, const IntelMemCaller& caller, const uapi_i915::I915Getparam& arg,
                                    IIntelMemUserMemory& user);

// DRM_IOCTL_I915_QUERY. The call fails as a whole (EINVAL, EFAULT) only for non-zero flags, an unreadable item, an item with query id
// 0 or a length that cannot be written back; every other item error is written into that item's length, negated, and the call returns 0.
[[nodiscard]] int32_t i915_query(const I915DeviceFacts& facts, const IntelMemCaller& caller, const uapi_i915::I915Query& arg,
                                 IIntelMemUserMemory& user);
// One query item: the length to write back (the size, or bytes written) or a negated errno.
[[nodiscard]] int32_t i915_query_item(const I915DeviceFacts& facts, const IntelMemCaller& caller, const uapi_i915::I915QueryItem& item,
                                      IIntelMemUserMemory& user);
// The topology query's size for these masks (0 when no topology is known).
uint32_t i915_topology_length(const I915Topology& topology);

// DRM_IOCTL_I915_REG_READ (IoctlSemantics 1.14): the render RING_TIMESTAMP (0x2358), gen 4 to 12, through `uncore` (the primary GT).
// Offset bit 0 reads it as two halves (upper, lower, upper until stable). EINVAL for anything else; EIO when the GT cannot be woken
// (the device does not answer).
inline constexpr uint32_t kI915RegReadTimestamp = 0x2358;
[[nodiscard]] int32_t i915_reg_read(const I915DeviceFacts& facts, IntelMemUncore& uncore, uapi_i915::I915RegRead* arg);

}  // namespace hardware::intel_mem
