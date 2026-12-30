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

// The VM fault path of a GFX9 GPU (docs/Hardware/AMD/Vega.md 9.7, section 18 step 13; the order of AmdgpuCore.md 9.12): the IH's fault
// entries (client VMC 0x12, UTCL2 0x1B, Arcturus' VMC1 0x06, source 0) of rings 0, 1 and 2 go to AmdgpuCore's AmdCoreFaultPath, which
// decodes them, delegates ring-0 retry faults to the 16 KiB soft ring of 14.1 for a worker, filters duplicate retry faults (the 256-entry
// filter, chips without a retry CAM), resolves retry faults through the owner of the process VMs, and reports the rest. This class is
// the GFX9 side of it:
//   - the retry-CAM doorbell of 14.1 ((ih + 3) << 1, the Vega 20 IH variant: Vega 20, Arcturus, Aldebaran), written with the CAM index
//     (src_data[2] & 0x3FF) once a retry fault has been handled, so that the hardware raises the next fault for that address;
//   - the fault status of 9.7 (VM_L2_PROTECTION_FAULT_STATUS of the hub the client names: UTCL2 the GFXHUB, VMC MMHUB0, VMC1 MMHUB1,
//     with the GFXHUB dummy read below GC 9.4.2), read and cleared for every reported fault and kept as the last fault;
//   - the soft-ring worker (a DeferredWork the device gives, or drain() from the caller);
//   - the filter expiry of 9.12 step 7 at the last written timestamp of IH ring 1 (ring 0 where there is no ring 1: the soft ring is fed
//     from ring 0, so its newest entry is no newer than ring 0's), queued and applied on the IH thread, which alone uses the filter.
// What belongs to the memory manager (the VM of a PASID, the SVM restore, the resolution PTE through the page-table update, the KFD
// process state and its events) comes in through IAmdGfx9VmOwner. Without an owner no VM is known: retry faults are not resolved and
// every fault is reported (status read and cleared, counted) to nobody.
//
// Locking: fault_entry() runs on the IH processing thread (one at a time, AmdGfx9Ih::process_all), drain() on the worker; the soft ring
// is AmdgpuCore's single-producer single-consumer ring. The counters are atomics; the last fault and the queued expiries each sit
// behind a kernel::Mutex (thread context only: the IH processing and the soft-ring worker are deferred work, not interrupt handlers).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFaultPath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ih.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_gfx9 {

// The owner of the process VMs (AmdgpuCore.md 9.12 steps 4 and 5).
class IAmdGfx9VmOwner {
 public:
  virtual amd_core::VmKind vm_kind(uint16_t pasid) = 0;
  // Compute VMs: the SVM restore of the faulting page (AmdCoreSvmRestore). 0: consumed; a negative errno otherwise.
  [[nodiscard]] virtual int svm_restore(const amd_core::VmFault& fault, const amd_core::IvEntry& iv, amd_core::FaultSource source) = 0;
  // The single 4 KiB resolution PTE of AmdgpuCore.md 9.5 through the page-table update (with its TLB flush). False: not written.
  [[nodiscard]] virtual bool write_resolution_pte(uint16_t pasid, uint64_t address, amd_core::VmKind kind) = 0;
  virtual bool kfd_process(uint16_t pasid) = 0;
  virtual bool test_and_set_faulted(uint16_t pasid) = 0;
  virtual bool debugger_traps(uint16_t pasid) = 0;
  virtual void clean_queues(uint16_t pasid) = 0;   // the GPR cleaner (GC 9.4.2)
  virtual void report_compute(uint16_t pasid, const amd_core::KfdMemoryException& exception) = 0;

 protected:
  constexpr IAmdGfx9VmOwner() = default;
  ~IAmdGfx9VmOwner() = default;
};

struct FaultCounts {
  uint64_t delegated = 0, filtered = 0, resolved = 0, dropped = 0, reported = 0;
  uint64_t cam_writes = 0;
  uint64_t status_errors = 0;     // a fault status that could not be read (no hub layout, a lost device)
  uint64_t expiries_lost = 0;     // filter expiries dropped because the queue was full
};

struct LastFault {
  bool valid = false;
  HubId hub = HubId::kGfx;
  HubFault status;
};

struct FaultsConfig {
  uint32_t ih_doorbell_index = 0;   // 4.3 (64-bit units); the retry CAM doorbell is (ih + 3) << 1
  uint32_t gpu_id = 0;              // the KFD GPU ID of the reports
  bool no_queue_eviction = false;   // the module option no_queue_eviction_on_vm_fault
};

class AmdGfx9Faults final : public amd_core::IFaultPlatform, public IAmdGfx9FaultSink {
 public:
  static constexpr uint32_t kExpiryQueue = 64;

  // `doorbells` is the doorbell BAR (needed on the chips with a retry CAM); `owner` may be null.
  AmdGfx9Faults(Chip chip, AmdGfx9Gmc& gmc, driver::IRegisterSpace* doorbells, const FaultsConfig& config, IAmdGfx9VmOwner* owner);
  AmdGfx9Faults(const AmdGfx9Faults&) = delete;
  AmdGfx9Faults& operator=(const AmdGfx9Faults&) = delete;

  // The IH whose entries come here (registers this as its fault sink; null detaches from the previous one).
  void attach_ih(AmdGfx9Ih* ih);
  // The soft-ring worker (null: the caller runs drain()).
  void set_worker(driver::DeferredWork* work) { __atomic_store_n(&work_, work, __ATOMIC_RELEASE); }
  // The worker's routine: handles every entry of the soft ring. Returns the entries handled.
  uint32_t drain();
  // 9.12 step 7: the fault at `address` / `pasid` passes the filter again from the last timestamp written to the retry-fault ring. Any
  // thread; applied before the next fault entry is handled. Nothing on chips with a retry CAM (they do not filter).
  void expire(uint64_t address, uint16_t pasid);

  bool retry_cam() const { return retry_cam_; }
  const amd_core::FaultPathConfig& path_config() const { return config_path_; }
  FaultCounts counts() const;
  LastFault last_fault();
  uint32_t soft_ring_entries() { return path_.soft_ring().size(); }
  uint32_t soft_ring_overflows() const { return path_.overflows(); }

  // IAmdGfx9FaultSink.
  bool fault_entry(const amd_core::IvEntry& iv, uint32_t ring, uint64_t ring_processed) override;

  // amd_core::IFaultPlatform.
  void wake_fault_worker() override;
  void write_retry_cam(uint16_t cam_index) override;
  amd_core::VmKind vm_kind(uint16_t pasid) override;
  int svm_restore(const amd_core::VmFault& fault, const amd_core::IvEntry& iv, amd_core::FaultSource source) override;
  bool write_resolution_pte(uint16_t pasid, uint64_t address, amd_core::VmKind kind) override;
  bool kfd_process(uint16_t pasid) override;
  bool test_and_set_faulted(uint16_t pasid) override;
  bool debugger_traps(uint16_t pasid) override;
  void read_and_clear_fault_status(const amd_core::FaultHub& hub) override;
  void clean_queues(uint16_t pasid) override;
  void report_compute(uint16_t pasid, const amd_core::KfdMemoryException& exception) override;
  uint32_t gpu_id() override { return config_.gpu_id; }

 private:
  struct Expiry {
    uint64_t address = 0;
    uint16_t pasid = 0;
    uint64_t timestamp = 0;
  };
  struct ExpiryQueue {
    Expiry entries[kExpiryQueue];
    uint32_t count = 0;
  };
  void apply_expiries();
  void count(amd_core::FaultOutcome outcome);

  Chip chip_;
  AmdGfx9Gmc& gmc_;
  driver::IRegisterSpace* doorbells_;
  FaultsConfig config_;
  IAmdGfx9VmOwner* owner_;
  bool retry_cam_;
  amd_core::FaultPathConfig config_path_;
  amd_core::AmdCoreFaultPath path_;
  AmdGfx9Ih* ih_ = nullptr;
  driver::DeferredWork* work_ = nullptr;
  kernel::Mutex last_mutex_;
  LastFault last_;
  kernel::Mutex expiry_mutex_;
  ExpiryQueue expiries_;
  uint64_t delegated_ = 0, filtered_ = 0, resolved_ = 0, dropped_ = 0, reported_ = 0, cam_writes_ = 0, status_errors_ = 0;
  uint64_t expiries_lost_ = 0;
};

}  // namespace hardware::amd_gfx9
