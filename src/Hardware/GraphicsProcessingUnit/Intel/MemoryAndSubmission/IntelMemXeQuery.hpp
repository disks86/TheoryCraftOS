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

// The xe DEVICE_QUERY ioctl (docs/Hardware/Intel/MemoryAndSubmission.md 17.2, IoctlSemantics 2.3, the UapiXe companion), answered
// from one XeDeviceFacts: engines, memory regions, config, GT list, hardware-config blob, GT topology, engine cycles, uC firmware
// versions, OA units, PXP status and EU stall.
//
// The facts are what the device has; the family unit (and the GuC/HuC, PXP and OA units) fill them before the first ioctl and do not
// change them while ioctls run, except for the memory regions' used sizes, which the caller passes in fresh for each call through
// XeQueryRuntime. Any number of threads may query at once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

// The xe engine classes (DRM_XE_ENGINE_CLASS_*); VmBind is the pseudo-class of the bind queues, not a hardware engine.
enum class XeEngineClass : uint16_t { Render = 0, Copy = 1, VideoDecode = 2, VideoEnhance = 3, Compute = 4, VmBind = 5 };
inline constexpr uint32_t kXeEngineClassCount = 5;   // hardware classes

struct XeEngineFacts {
  XeEngineClass engine_class = XeEngineClass::Render;
  uint16_t instance = 0;         // the user-visible instance (numbered per class and GT)
  uint16_t gt_id = 0;
  uint16_t logical_instance = 0; // the scheduler's logical instance in the class (the bit in the logical mask)
  uint32_t mmio_base = 0;        // the engine's register base, as the GT's IntelMemUncore names it (RING_TIMESTAMP is base + 0x358)
};

struct XeRegionFacts {
  uint16_t mem_class = 0;        // 0 system memory, 1 VRAM
  uint16_t instance = 0;         // the bit number in GEM_CREATE's placement
  uint32_t min_page_size = 4096;
  uint64_t total_size = 0;
  uint64_t cpu_visible_size = 0; // VRAM: the part of it the CPU reaches through the BAR (system memory: 0)
  uint16_t tile_id = 0;          // VRAM: the tile it belongs to
};

// One topology mask of a GT (DRM_XE_TOPO_*), its bytes as the fuse registers give them (bit n of byte b is unit 8b+n).
struct XeTopologyMask {
  static constexpr uint32_t kMaxBytes = 32;
  uint16_t type = 0;
  uint16_t num_bytes = 0;        // 0: the GT does not report this mask
  uint8_t bytes[kMaxBytes] = {};
};

struct XeGtFacts {
  static constexpr uint32_t kMaxMasks = 4;   // geometry DSS, compute DSS, L3 banks, EUs per DSS
  uint16_t type = 0;             // DRM_XE_QUERY_GT_TYPE_MAIN / MEDIA
  uint16_t tile_id = 0;
  uint16_t gt_id = 0;
  uint32_t reference_clock = 0;  // the command-streamer timestamp frequency in Hz (15.5)
  uint16_t ip_ver_major = 0, ip_ver_minor = 0, ip_ver_rev = 0;   // from GMD_ID (0 before Meteor Lake)
  XeTopologyMask masks[kMaxMasks] = {};
  uint32_t mask_count = 0;
};

struct XeOaUnitFacts {
  static constexpr uint32_t kMaxEngines = 16;
  uint32_t oa_unit_id = 0;
  uint32_t oa_unit_type = 0;     // DRM_XE_OA_UNIT_TYPE_*
  uint64_t capabilities = 0;     // DRM_XE_OA_CAPS_*
  uint64_t oa_timestamp_freq = 0;
  uint16_t gt_id = 0;
  uapi_xe::XeEngineClassInstance engines[kMaxEngines] = {};
  uint32_t engine_count = 0;
};

struct XeEuStallFacts {
  static constexpr uint32_t kMaxRates = 16;
  bool supported = false;        // false: the query is ENODEV
  uint64_t record_size = 0;
  uint64_t per_xecore_buf_size = 0;
  uint64_t sampling_rates[kMaxRates] = {};
  uint32_t rate_count = 0;
};

struct XeDeviceFacts {
  static constexpr uint32_t kMaxEngines = 64;
  static constexpr uint32_t kMaxRegions = 8;
  static constexpr uint32_t kMaxGts = 8;
  static constexpr uint32_t kMaxOaUnits = 8;

  IntelMemDevice device;
  uint16_t pci_device_id = 0;
  uint8_t pci_revision = 0;
  bool discrete = false;              // local memory (DRM_XE_QUERY_CONFIG_FLAG_HAS_VRAM)
  bool needs_64k_vram_pages = false;  // DG2-class local memory: 64 KiB minimum alignment and VRAM pages
  bool sriov_vf = false;              // an SR-IOV virtual function (no engine cycles)
  bool low_latency_hint = false;      // the exec-queue low-latency flag is honoured
  bool cpu_addr_mirror = false;       // shared virtual memory (CPU-address-mirror binds)
  bool no_compression_hint = false;   // Xe2 and later: GEM_CREATE's no-compression flag
  bool disable_state_cache_fix = false;   // the queue property 6 exists
  bool purging = false;               // purgeable-memory advice
  uint32_t va_bits = 48;
  bool guc_submission = false;
  uint32_t guc_branch = 0, guc_major = 0, guc_minor = 0, guc_patch = 0;   // the GuC submission interface version
  bool huc_running = false;
  uint32_t huc_branch = 0, huc_major = 0, huc_minor = 0, huc_patch = 0;
  int32_t pxp_status = -err::kNoDev;  // PXP: 0 starting, 1 ready, or a negated errno the query returns (ENODEV: no PXP)

  XeEngineFacts engines[kMaxEngines] = {};
  uint32_t engine_count = 0;
  XeRegionFacts regions[kMaxRegions] = {};   // regions[0] is system memory (instance 0)
  uint32_t region_count = 0;
  XeGtFacts gts[kMaxGts] = {};
  uint32_t gt_count = 0;
  ConstByteView hwconfig;             // the GuC's hardware-config blob; empty: none. Not owned
  XeOaUnitFacts oa_units[kMaxOaUnits] = {};
  uint32_t oa_unit_count = 0;
  XeEuStallFacts eu_stall;

  [[nodiscard]] bool add_engine(const XeEngineFacts& engine);
  [[nodiscard]] bool add_region(const XeRegionFacts& region);
  [[nodiscard]] bool add_gt(const XeGtFacts& gt);
  const XeEngineFacts* find_engine(uint16_t engine_class, uint16_t instance, uint16_t gt_id) const;
  const XeGtFacts* find_gt(uint16_t gt_id) const;
  // The bit mask of every memory region (bit = instance).
  uint64_t region_mask() const;
  // The regions near a GT: system memory (0x1) on integrated parts, the GT's tile's VRAM on discrete ones.
  uint64_t near_regions(const XeGtFacts& gt) const;
  uint32_t min_alignment() const { return needs_64k_vram_pages ? 65536u : 4096u; }
  // The number of engines of a class on a GT.
  uint32_t class_instances(uint16_t engine_class, uint16_t gt_id) const;
};

// What changes between calls: the used sizes of the memory regions (indexed as XeDeviceFacts::regions), the CPU clocks for the
// engine-cycles query, and the uncore of each GT (indexed by gt_id) to read RING_TIMESTAMP.
class IIntelMemXeClock {
 public:
  // The CPU clock `clockid` (CLOCK_REALTIME 0, MONOTONIC 1, MONOTONIC_RAW 4, BOOTTIME 7, TAI 11) in nanoseconds.
  virtual uint64_t clock_ns(int32_t clockid) = 0;
  // The kernel's local clock in nanoseconds (cpu_delta's measure).
  virtual uint64_t local_ns() = 0;

 protected:
  ~IIntelMemXeClock() = default;
};

struct XeQueryRuntime {
  uint64_t region_used[XeDeviceFacts::kMaxRegions] = {};
  uint64_t region_cpu_visible_used[XeDeviceFacts::kMaxRegions] = {};
  IntelMemUncore* uncore[XeDeviceFacts::kMaxGts] = {};
  IIntelMemXeClock* clock = nullptr;
};

// The Linux clock ids the engine-cycles query accepts.
namespace xe_clock {
inline constexpr int32_t kRealtime = 0, kMonotonic = 1, kMonotonicRaw = 4, kBoottime = 7, kTai = 11;
}

// DRM_IOCTL_XE_DEVICE_QUERY. `arg` is the structure the DRM layer copied in and copies back (size is written when it was 0).
[[nodiscard]] int32_t xe_device_query(const XeDeviceFacts& facts, XeQueryRuntime& runtime, const IntelMemCaller& caller,
                                      uapi_xe::XeDeviceQuery* arg, IIntelMemUserMemory& user);
// The size each query answers with (0 for an unknown query; the PXP, uC and engine-cycles queries have fixed sizes).
uint32_t xe_query_size(const XeDeviceFacts& facts, uint32_t query);
// The engine-cycles read sequence of IoctlSemantics 2.3 on one engine: 0, or EIO when the GT cannot be woken.
[[nodiscard]] int32_t xe_engine_cycles(const XeDeviceFacts& facts, IntelMemUncore& uncore, IIntelMemXeClock& clock, const XeEngineFacts& engine,
                                       int32_t clockid, uapi_xe::XeQueryEngineCycles* out);

}  // namespace hardware::intel_mem
