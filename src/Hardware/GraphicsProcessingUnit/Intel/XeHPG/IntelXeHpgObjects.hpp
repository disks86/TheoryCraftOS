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

// The buffer objects of 17.2 and the guarantees of 17.3 (docs/Hardware/Intel/XeHPG.md 9.1, 9.7):
//
//  - storage in system memory (one zeroed, physically contiguous DmaBuffer, written back so the GPU reads the zeros) or in local
//    memory (XeHpgLocalMemory: 64 KiB pages, the CPU-visible part only when asked for);
//  - a new local-memory buffer is cleared by the copy engine before anyone sees it: its main surface with XY_FAST_COLOR_BLT and its
//    flat CCS by a control-surface copy from zeroed CCS bytes (9.7 "Clear"), in requests of at most 8 MiB; the CCS of pages handed to
//    a new owner never carries the old owner's state;
//  - eviction of a local buffer to system memory and its restore, both with the CCS (9.7 "Save", "Restore"): the main surface with
//    XY_FAST_COPY_BLT, the CCS bytes into a second system buffer of size / 256;
//  - purging of buffers marked purgeable (their pages go back; the contents are gone).
//
// The copy work runs in the kernel's migrate context on the primary GT's first copy engine (XeHpgScheduler), in the migrate address
// space: the permanent identity map of all usable local memory from 256 GiB (9.7), the migrate batch and the zeroed CCS source at fixed
// addresses, and a window into which the system pages of one copy are mapped for its duration. One copy at a time (its mutex); each one
// waits for its job (kMigrateTimeoutUs, making progress through XeHpgScheduler::process()) and invalidates the context's TLB before its
// batch. Meteor Lake / Arrow Lake have no local memory:
// every buffer is in system memory and no migrate context exists.
//
// Thread-safe: one kernel::Mutex for the objects and the migrate context, held across a copy (a copy of 8 MiB takes about 1 ms, 9.7).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgLocalMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_xehpg {

// One clear or copy job of the migrate context: longer than the scheduler's job timeout, so that a hung copy is reset (and its fence
// fails) before the waiter gives up and the batch is reused.
inline constexpr uint64_t kMigrateTimeoutUs = 2 * kJobTimeoutUs;
// The migrate address space (beside the identity map of 9.7 at kIdentityBase = 256 GiB).
inline constexpr uint64_t kMigrateBatchVa = 1ull << 30;     // the migrate batch
inline constexpr uint64_t kMigrateZeroVa = 2ull << 30;      // zeroed CCS bytes (the clear's source)
inline constexpr uint64_t kMigrateScratchVa = 3ull << 30;   // the copy engine's restore-blit page (10.5)
inline constexpr uint64_t kMigrateWindowVa = 1ull << 40;    // the system pages of the current copy
inline constexpr uint64_t kMigrateBatchBytes = 64 * 1024;

enum class XeHpgRegion : uint8_t { System, Local };

struct XeHpgObjectDesc {
  uint64_t size = 0;              // bytes, not 0 (rounded up to 4 KiB, to 64 KiB in local memory)
  bool allow_system = true;
  bool allow_local = false;       // DG2 / ATS-M only
  bool prefer_local = false;      // the first placement is local memory
  bool cpu_visible = false;       // local memory: only in the CPU-visible part of BAR 2 (9.1 step 5)
  bool defer_backing = false;     // no storage until first used (backing())
};

// Where an object's bytes are: one contiguous range.
struct XeHpgBacking {
  XeHpgRegion region = XeHpgRegion::System;
  uint64_t address = 0;           // bus address (system) or local-memory offset
  uint64_t size = 0;              // what was allocated (the object's size rounded up)
  bool cpu_visible = false;       // local memory inside BAR 2
};

struct XeHpgObjectInfo {
  uint64_t size = 0;
  bool resident = false;          // it has storage now
  XeHpgBacking backing;
  bool evicted = false;           // a local buffer kept in system memory with its CCS saved
  bool purgeable = false;
  bool purged = false;
  bool may_be_local = false;      // its placements include local memory (its mappings follow the 64 KiB rule of 9.1)
  bool prefer_local = false;      // its first placement is local memory
};

class XeHpgObjects {
 public:
  XeHpgObjects(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~XeHpgObjects();
  XeHpgObjects(const XeHpgObjects&) = delete;
  XeHpgObjects& operator=(const XeHpgObjects&) = delete;

  // The migrate address space and context (DG2 / ATS-M). NotReady unless the device and the scheduler run.
  [[nodiscard]] XeHpgStatus start();
  // Frees every object and the migrate context.
  void stop();

  // A zeroed object (17.3). BadArgument for size 0, no placement, local memory on a part without it; NoSpace when local memory is full
  // and system memory is not allowed (the caller may evict and try again); OutOfMemory; the migrate job's status (Timeout, Invalid when the
  // clear's fence failed).
  [[nodiscard]] XeHpgStatus create(const XeHpgObjectDesc& desc, uint64_t* token);
  // Its storage goes back (the caller has unmapped it everywhere and no job uses it any more). Unknown tokens are ignored.
  void destroy(uint64_t token);
  // The object's storage; a deferred object gets its (zeroed) storage now, a purged one gets none (Invalid). BadArgument for an unknown token.
  [[nodiscard]] XeHpgStatus backing(uint64_t token, XeHpgBacking* out);
  [[nodiscard]] bool info(uint64_t token, XeHpgObjectInfo* out);
  // 9.7: moves a local-memory object to system memory with its CCS. Unsupported for an object that is not in local memory or may not
  // live in system memory; OutOfMemory; the copy's status.
  [[nodiscard]] XeHpgStatus evict(uint64_t token);
  // Back into local memory with its CCS (a no-op for an object that is not evicted). NoSpace when local memory is full.
  [[nodiscard]] XeHpgStatus restore(uint64_t token);
  // Advice: may be purged (true) or must be kept (false).
  void set_purgeable(uint64_t token, bool purgeable);
  // Frees a purgeable object's storage (contents gone). False for an object that is not purgeable or has no storage.
  [[nodiscard]] bool purge(uint64_t token);
  bool purged(uint64_t token);
  // Local memory in use and free (for the eviction policy and the query's used sizes).
  uint64_t local_free_bytes() const;
  bool has_local() const { return local_ != nullptr; }
  // Migrate jobs run (clears, evictions, restores), for the tests.
  uint32_t migrate_jobs() const { return __atomic_load_n(&migrate_jobs_, __ATOMIC_RELAXED); }

 private:
  struct Object {
    uint64_t token = 0;
    uint64_t size = 0;
    XeHpgObjectDesc desc;
    bool resident = false;
    XeHpgBacking backing;
    driver::DmaBuffer system;       // the storage in system memory (or the evicted copy)
    driver::DmaBuffer saved_ccs;    // the CCS bytes of an evicted local object
    LocalAllocation local;
    bool evicted = false;
    bool purgeable = false, purged = false;
  };
  enum class CopyKind : uint8_t { Clear, Evict, Restore };

  [[nodiscard]] XeHpgStatus allocate_storage(Object& o);
  [[nodiscard]] XeHpgStatus allocate_system(Object& o);
  [[nodiscard]] XeHpgStatus run_copy(CopyKind kind, uint64_t local_offset, uint64_t bytes, const driver::DmaBuffer* system,
                                     const driver::DmaBuffer* ccs);
  [[nodiscard]] XeHpgStatus wait(const SharedPointer<intel_mem::IntelMemDmaFence>& fence);
  SharedPointer<Object> find(uint64_t token);

  IntelXeHpgDevice& device_;
  XeHpgScheduler& scheduler_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  XeHpgLocalMemory* local_ = nullptr;
  mutable kernel::Mutex mutex_;
  Dictionary<uint64_t, SharedPointer<Object>> objects_;
  uint64_t next_token_ = 0;
  // The migrate context (DG2 / ATS-M).
  [[nodiscard]] XeHpgStatus make_migrate_context();
  UniquePointer<intel_mem::IntelMemPpgtt> migrate_vm_;
  driver::DmaBuffer migrate_batch_, migrate_zero_, migrate_scratch_;
  uint32_t migrate_context_ = 0;
  uint64_t local_bytes_ = 0;
  uint32_t migrate_jobs_ = 0;
  bool started_ = false;
};

}  // namespace hardware::intel_xehpg
