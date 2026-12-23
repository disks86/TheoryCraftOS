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

// Multicast (steered) registers (docs/Hardware/Intel/MemoryAndSubmission.md 6.7 and the Steering companion): the selector registers per
// generation, default steering at start and resume, steered reads to a present instance chosen from the companion's tables, unicast and
// multicast writes, and the 12.70+ hardware semaphore shared with firmware (taken with the GT forcewake domain held, Wa_22018931422).
//
// One instance per GT (the media GT has its own, on an IntelMemUncore made for the media GT). Thread-safe: a mutex is the software lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSteeringTables.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

// Which table of the Steering companion a GT uses.
enum class SteerTableId : uint8_t {
  None,   // gen 8 to 10 (explicit steering only), Xe_HP SDV (no table in the companion)
  Gen11XeLp, Dg2, PonteVecchio, MtlPrimary, MtlMedia, Xe2Primary, Xe3pLpg, Xe3pXpc, MediaXe2, MediaXe3,
};

// What the steering choices depend on. The DSS and L3-bank masks come from the family unit's topology (fuse registers per generation);
// MIRROR_FUSE3 and XEHP_FUSE4 may be read with IntelMemMcr::read_fuses.
struct SteerTopology {
  uint64_t dss_mask = 0;                 // geometry | compute DSS (subslices) present
  uint32_t mirror_fuse3 = 0;             // MIRROR_FUSE3 (0x9118)
  uint32_t fuse4 = 0;                    // XEHP_FUSE4 (0x9114)
  uint32_t l3_bank_mask = 0;             // Xe2 and later: enabled L3 banks
  uint32_t dss_per_group = 0;            // 0: the document's N (8 Ponte Vecchio, 4 other 12.50+, 6 before); else the GuC table's value
  bool media_slice0_has_engine = true;   // media GT: the first media slice has a video decode or enhance engine
  bool sriov_vf = false;                 // a virtual function leaves GT-wide setup (default steering) to the physical function
};

class IntelMemMcr {
 public:
  static constexpr uint32_t kGen8Selector = 0xfdc;
  static constexpr uint32_t kMcfgSelector = 0xfd0;   // DG2
  static constexpr uint32_t kSfSelector = 0xfd8;     // DG2
  static constexpr uint32_t kGamSelector = 0xfe0;    // DG2
  static constexpr uint32_t kMtlSelector = 0xfd4;    // 12.70 and later
  static constexpr uint32_t kMtlSemaphore = 0xfd0;   // 12.70 and later
  static constexpr uint32_t kMirrorFuse3 = 0x9118, kXehpFuse4 = 0x9114;
  static constexpr uint32_t kMulticast = 1u << 31;
  static constexpr uint64_t kSemaphoreTimeoutUs = 100'000;   // the i915 driver's wait (6.7 step 1)
  static constexpr uint64_t kSemaphorePollUs = 10;

  IntelMemMcr(IntelMemUncore& uncore, const SteerTopology& topology);
  IntelMemMcr(const IntelMemMcr&) = delete;
  IntelMemMcr& operator=(const IntelMemMcr&) = delete;

  // At start and on resume: release the 12.70+ semaphore once and program the default steering (6.7). Dead if a selector reads all-ones,
  // Invalid if the topology has no present DSS where the default needs one.
  [[nodiscard]] MemStatus start();
  // Reads MIRROR_FUSE3 and XEHP_FUSE4 into the topology.
  [[nodiscard]] MemStatus read_fuses();

  // A read of any register: steered to a present instance when the offset is replicated (the companion's tables), plain otherwise.
  [[nodiscard]] MemStatus read(uint32_t offset, uint32_t* value);
  // A read of one instance.
  [[nodiscard]] MemStatus read_steered(uint32_t offset, uint32_t group, uint32_t instance, uint32_t* value);
  // A write to every instance.
  [[nodiscard]] MemStatus write_multicast(uint32_t offset, uint32_t value);
  // A write to one instance.
  [[nodiscard]] MemStatus write_unicast(uint32_t offset, uint32_t group, uint32_t instance, uint32_t value);

  // Where a read of `offset` is steered. False: the offset is not replicated, or replicated but implicitly steered (DG2 SQIDI and GAM),
  // so a plain read is right. Invalid in `*status` when the unit has no present instance.
  bool read_target(uint32_t offset, uint32_t* group, uint32_t* instance, MemStatus* status) const;
  SteerTableId table() const { return table_; }
  uint32_t dss_per_group() const;
  // The selector value of a steered access before 12.70 (gen 8 to 10 or gen 11 to 12.60 layout), or 12.70+ (MTL_MCR_SELECTOR).
  uint32_t selector_value(uint32_t old, uint32_t group, uint32_t instance, bool multicast) const;
  uint32_t semaphore_timeouts() const { return __atomic_load_n(&semaphore_timeouts_, __ATOMIC_RELAXED); }
  const SteerTopology& topology() const { return topology_; }

 private:
  enum class Access : uint8_t { Read, Unicast, Multicast };
  MemStatus access(Access kind, uint32_t offset, uint32_t group, uint32_t instance, uint32_t* value);
  uint32_t selector() const;
  bool mtl_style() const;

  IntelMemUncore& uncore_;
  SteerTopology topology_;
  SteerTableId table_;
  kernel::Mutex mutex_;
  uint32_t semaphore_timeouts_ = 0;
};

SteerTableId steer_table(const IntelMemDevice& device, bool media_gt);

}  // namespace hardware::intel_mem
