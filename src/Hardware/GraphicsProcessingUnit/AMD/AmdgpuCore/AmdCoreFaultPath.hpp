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

// Demand paging (docs/Hardware/AMD/AmdgpuCore.md 9.12): the retry-fault path end to end.
//
// - AmdCoreSoftIhRing: the driver-side ring (14.1, 16 KiB = 512 IVs) that IH ring 0 delegates retry faults to, so that the handler,
//   which may sleep, runs from a worker. One producer (the ring-0 processing thread) and one consumer (the fault worker), lock-free.
// - AmdCoreRetryFaultFilter: step 3's filter: stale faults (older than the last one processed on that ring), a key seen within the last
//   5000 ticks and not expired, and a full 256-entry fault ring; expire() lets the next fault at an address through (step 7).
// - AmdCoreFaultPath: steps 1 to 5 for every VMC/UTCL2 fault interrupt: decode and hub, the retry-CAM path, the filter and the delegation
//   to the soft ring, the resolution (SVM restore for compute VMs, else the 9.5 resolution PTE), the per-process fast path of GC 9 and
//   GC 12.1, the fault status, and the report to the compute side with the KFD exception data.
// - AmdCoreSvmRestore: the SVM restore of one faulting page (steps 1 to 7 of "SVM restore"): drop rules, range lookup or creation,
//   skip-recovery and duplicate rules, the CPU mapping's permissions, the best location, migration of the aligned block with the VRAM
//   fallback, validation and mapping, SMI events and the filter expiry on -EAGAIN.
//
// The memory-manager side (the VM by PASID, the SVM ranges and CPU mappings, migration, page-table updates, events) comes in through
// IFaultPlatform and ISvmPlatform; the SVM range tree and migration themselves are the memory manager's (J5).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace fault_err {
inline constexpr int kEperm = -1, kEfault = -14, kEacces = -13, kEagain = -11, kEnomem = -12;
}  // namespace fault_err

// Where an entry came from.
enum class FaultSource : uint8_t { kRing0, kRing1, kSoftRing };

// --- the soft IH ring -------------------------------------------------------------------------------------------------------------------

class AmdCoreSoftIhRing {
 public:
  static constexpr uint32_t kEntries = kIhSoftRingBytes / kIvBytes;   // 512
  // False when full (the entry is not stored).
  [[nodiscard]] bool push(const IvEntry& iv);
  [[nodiscard]] Optional<IvEntry> pop();
  uint32_t size() const;

 private:
  IvEntry entries_[kEntries] = {};
  alignas(kCacheLineSeparation) uint32_t head_ = 0;   // written by the consumer
  alignas(kCacheLineSeparation) uint32_t tail_ = 0;   // written by the producer
};

// --- step 3's filter --------------------------------------------------------------------------------------------------------------------

class AmdCoreRetryFaultFilter {
 public:
  static constexpr uint32_t kRingEntries = 256;
  static constexpr uint32_t kBuckets = 256;
  static constexpr uint64_t kDelayTicks = 5000;

  // True: drop the fault. `ring_processed` is the timestamp of the last entry processed on the IH ring the fault came from (0: none).
  // Otherwise the fault is recorded and false returned.
  [[nodiscard]] bool filter(uint64_t address, uint16_t pasid, uint64_t timestamp, uint64_t ring_processed);
  // Step 7: the recorded fault at `address` expires at `ring_last_written` (the IH ring's last written timestamp): a later fault there
  // passes the filter. False when the fault is not (or no longer) recorded.
  bool expire(uint64_t address, uint16_t pasid, uint64_t ring_last_written);

  static constexpr uint64_t key(uint64_t address, uint16_t pasid) { return address << 4 | pasid; }

 private:
  static uint32_t bucket(uint64_t key);
  struct Entry {
    uint64_t key = 0;
    uint64_t timestamp = 0;
    uint64_t expiry = 0;     // 0: not expired
    uint16_t next = kNone;   // the previous entry of the same bucket
    bool used = false;
  };
  static constexpr uint16_t kNone = 0xFFFF;
  Entry ring_[kRingEntries] = {};
  uint16_t heads_[kBuckets] = {};   // the newest entry of each bucket (kNone: empty), set up by the first filter() call
  uint32_t last_ = kRingEntries - 1;
  bool initialized_ = false;
};

// --- steps 1 to 5 -----------------------------------------------------------------------------------------------------------------------

enum class VmKind : uint8_t { kNone, kGraphics, kCompute };

struct FaultHub {
  bool mmhub = false;
  uint8_t instance = 0;   // MMHUB 0/1, or the XCC of the GFXHUB
};
// Step 1: the hub of a fault entry. VMC = MMHUB0, VMC1 = MMHUB1, UTCL2 = the GFXHUB of the XCC given by the IV node ID; GC 12.1: the
// MMHUB instance is the node ID / 8.
FaultHub fault_hub(const IvEntry& iv, IhClients clients, bool gc12_1);
// Step 5's report: VA = the IV's page number << 12; NotPresent = ring-ID bit 3; ReadOnly = ring-ID bit 5 (write); NoExecute never.
KfdMemoryException fault_exception(const IvEntry& iv, uint32_t gpu_id);

class IFaultPlatform {
 public:
  virtual void wake_fault_worker() = 0;                       // the soft ring has work
  virtual void write_retry_cam(uint16_t cam_index) = 0;       // the retry-CAM doorbell
  virtual VmKind vm_kind(uint16_t pasid) = 0;                 // the VM of the PASID (kNone: none)
  // Compute VMs: the SVM restore (AmdCoreSvmRestore). 0: the fault is consumed.
  [[nodiscard]] virtual int svm_restore(const VmFault& fault, const IvEntry& iv, FaultSource source) = 0;
  // The single 4 KiB PTE of 9.5 ("retry-fault resolution") through the normal page-table update. False: it could not be written.
  [[nodiscard]] virtual bool write_resolution_pte(uint16_t pasid, uint64_t address, VmKind kind) = 0;
  virtual bool kfd_process(uint16_t pasid) = 0;
  // The process's "has faulted" flag: sets it and returns whether it was set before.
  virtual bool test_and_set_faulted(uint16_t pasid) = 0;
  virtual bool debugger_traps(uint16_t pasid) = 0;
  virtual void read_and_clear_fault_status(const FaultHub& hub) = 0;   // 9.9
  virtual void clean_queues(uint16_t pasid) = 0;                       // the GPR cleaner (GC 9.4.2, 9.4.3, 9.4.4, 9.5.0)
  // The compute side: evict the process's queues on this GPU and set its memory-exception events (17.2.5), or raise
  // EC_DEVICE_MEMORY_VIOLATION to an attached debugger.
  virtual void report_compute(uint16_t pasid, const KfdMemoryException& exception) = 0;
  virtual uint32_t gpu_id() = 0;

 protected:
  constexpr IFaultPlatform() = default;
  ~IFaultPlatform() = default;
};

struct FaultPathConfig {
  IhClients clients = IhClients::kSoc21;
  bool gc12_1 = false;
  bool retry_cam = false;
  bool fast_path = false;            // GC 9 and GC 12.1: later faults of a KFD process are dropped
  bool gpr_cleaner = false;          // GC 9.4.2, 9.4.3, 9.4.4, 9.5.0
  bool no_queue_eviction = false;    // the module option no_queue_eviction_on_vm_fault
};
// The configuration of a GC version (the fast path and the GPR cleaner), with the IH's client list and CAM.
FaultPathConfig fault_path_config(IpVersion gc, IhClients clients, bool retry_cam, bool no_queue_eviction);

enum class FaultOutcome : uint8_t {
  kNotAFault,   // not a VMC/UTCL2 fault entry
  kDelegated,   // copied to the soft ring for the worker
  kFiltered,    // dropped by the filter
  kResolved,    // consumed by the resolution (SVM restore)
  kDropped,     // a later fault of a process that already faulted (fast path)
  kReported,    // the fault status was read and the fault reported
};

class AmdCoreFaultPath {
 public:
  AmdCoreFaultPath(IFaultPlatform& platform, const FaultPathConfig& config) : platform_(platform), config_(config) {}
  AmdCoreFaultPath(const AmdCoreFaultPath&) = delete;
  AmdCoreFaultPath& operator=(const AmdCoreFaultPath&) = delete;

  // One entry from `source`. `ring_processed`: the timestamp of the last entry processed on that IH ring (for the filter).
  FaultOutcome handle(const IvEntry& iv, FaultSource source, uint64_t ring_processed);
  // The worker: drains the soft ring. Returns the entries handled.
  uint32_t drain();
  AmdCoreSoftIhRing& soft_ring() { return soft_; }
  AmdCoreRetryFaultFilter& filter() { return filter_; }
  // Ring-0 retry faults dropped because the soft ring was full.
  uint32_t overflows() const { return __atomic_load_n(&overflows_, __ATOMIC_RELAXED); }

 private:
  FaultOutcome delegate(const IvEntry& iv, const VmFault& fault);
  // Step 4: true when the fault was consumed.
  bool resolve(const VmFault& fault, const IvEntry& iv, FaultSource source);
  FaultOutcome report(const VmFault& fault, const IvEntry& iv, FaultSource source);

  IFaultPlatform& platform_;
  FaultPathConfig config_;
  AmdCoreSoftIhRing soft_;
  AmdCoreRetryFaultFilter filter_;
  uint32_t overflows_ = 0;
};

// --- the SVM restore --------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kSvmLocationSystem = 0;                 // KFD_IOCTL_SVM_LOCATION_SYSMEM
inline constexpr uint32_t kSvmLocationUndefined = 0xFFFFFFFFu;    // KFD_IOCTL_SVM_LOCATION_UNDEFINED
inline constexpr uint8_t kSvmDefaultGranularity = 9;              // 2^9 pages = 2 MiB
inline constexpr uint64_t kSvmDuplicateUs = 2000;                 // validated less than 2 ms ago: a duplicate

// An SVM range as the restore sees it (pages, inclusive), with its attributes for the faulting GPU.
struct SvmRangeInfo {
  uint64_t id = 0;                         // the memory manager's handle
  uint64_t first_page = 0, last_page = 0;
  bool skip_recovery = false;              // being unmapped or migrated
  uint64_t validated_us = 0;               // last validation (0: never)
  uint32_t preferred = kSvmLocationUndefined;
  uint32_t actual = kSvmLocationSystem;    // where the pages are now (gpu_id, or system)
  bool access = false;                     // ACCESS for the faulting GPU
  bool access_in_place = false;            // ACCESS_IN_PLACE for it
  uint8_t granularity = kSvmDefaultGranularity;
};
struct SvmCpuMapping {
  bool readable = false, writable = false;
};
enum class SmiEvent : uint8_t { kPageFaultStart, kPageFaultEnd, kMigrateStart, kMigrateEnd };

class ISvmPlatform {
 public:
  virtual bool process_exists(uint16_t pasid) = 0;
  virtual bool draining(uint16_t pasid) = 0;
  // The per-GPU checkpoint timestamp taken when ranges were last unmapped (0: none).
  virtual uint64_t checkpoint_timestamp(uint16_t pasid) = 0;
  virtual bool find_range(uint16_t pasid, uint64_t page, SvmRangeInfo* range) = 0;
  // A range covering the CPU mapping around `page` with default attributes, under the process's mmap write lock. 0 or an errno.
  [[nodiscard]] virtual int create_unregistered_range(uint16_t pasid, uint64_t page, SvmRangeInfo* range) = 0;
  // The CPU mapping (VMA) at `address`; false when there is none.
  virtual bool cpu_mapping(uint16_t pasid, uint64_t address, SvmCpuMapping* mapping) = 0;
  virtual bool apu_prefers_gtt() = 0;
  virtual uint32_t gpu_id() = 0;
  virtual bool same_hive(uint32_t gpu_a, uint32_t gpu_b) = 0;
  // Migration of [first, last] of the range (SDMA copies), then validation and mapping with the TLB flush (9.7). 0 or an errno.
  [[nodiscard]] virtual int migrate_to_vram(uint64_t range, uint64_t first, uint64_t last, uint32_t gpu) = 0;
  [[nodiscard]] virtual int migrate_to_system(uint64_t range, uint64_t first, uint64_t last) = 0;
  [[nodiscard]] virtual int validate_and_map(uint64_t range, uint64_t first, uint64_t last, uint32_t location) = 0;
  virtual void smi(SmiEvent event, uint16_t pasid, uint64_t address, uint32_t from, uint32_t to, bool write) = 0;
  // Step 7: the filter entry of the fault expires at the IH ring's last written timestamp.
  virtual void expire_fault(uint64_t address, uint16_t pasid) = 0;
  virtual uint64_t now_us() = 0;

 protected:
  constexpr ISvmPlatform() = default;
  ~ISvmPlatform() = default;
};

// Step 5: where the page should live, or absent when the access is refused.
[[nodiscard]] Optional<uint32_t> svm_best_location(const SvmRangeInfo& range, uint32_t gpu, bool apu_prefers_gtt, ISvmPlatform& platform);
// Step 6: the aligned block around `page` (2^granularity pages), clipped to the range.
void svm_fault_block(const SvmRangeInfo& range, uint64_t page, uint64_t* first, uint64_t* last);

class AmdCoreSvmRestore {
 public:
  explicit AmdCoreSvmRestore(ISvmPlatform& platform) : platform_(platform) {}
  // One faulting page. 0: handled (restored, or dropped as stale or duplicate); a negative errno otherwise (the caller writes the
  // resolution PTE).
  [[nodiscard]] int restore(uint16_t pasid, uint64_t address, uint64_t timestamp, bool write);

 private:
  int restore_range(uint16_t pasid, uint64_t address, bool write, SvmRangeInfo& range);
  ISvmPlatform& platform_;
};

}  // namespace hardware::amd_core
