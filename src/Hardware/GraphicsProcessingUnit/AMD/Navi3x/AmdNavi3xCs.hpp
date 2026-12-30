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

// The kernel queues of a GC 11 device as user space submits to them (M3; Navi3x.md 17.3; AmdgpuCore.md 17.1 CS and 10.4): the
// amd_core::IAmdCsDevice that AmdCore's render-node CS (AmdCoreCsFile) runs on.
//
//   - one amd_core::AmdCoreScheduler per kernel ring of AmdNavi3xKernelRings (every gfx, compute and SDMA ring the GC and SDMA blocks
//     built), over an AmdNavi3xJobRing that writes the GC 11 frame of 10.5 / 10.7; the ring's GFXHUB invalidation engine is its index in
//     the kernel ring table (9.5: one engine a ring, 17 kept for the kernel);
//   - the rings by IP type and hardware priority (AmdCsRing): GFX the gfx rings, COMPUTE the compute rings, DMA the SDMA rings. The
//     kernel's high-priority rings of 10.3 (gfx pipe 1 queue 0 with two gfx pipes; compute ring 0 with more than one compute ring) form
//     level 1, which contexts of HIGH and VERY_HIGH priority use; every other ring is level 0. Each ring's id is its kernel ring index;
//   - one VMID manager for GFXHUB (hub 0: SDMA translates through GFXHUB on GC 11, 9.5) over the graphics VMIDs of the discovery GC
//     (vmid_partition: 1 to first_kfd_vmid - 1), concurrent flushes (GC 11 is past Navi 10 / 14);
//   - the job store the CS files and the rings share;
//   - run(): every scheduler's work (retire, emit), from the instance's service loop and whenever a dependency signalled (ISchedulerWake
//     sets a flag the loop sees; it never calls in from the signalling thread);
//   - the recovery side (IRecoverySchedulers of AmdNavi3xRecovery): the job time-out is the kernel rings' (AmdNavi3xKernelRings::hung,
//     which counts these jobs as well), so the schedulers run without a time-out of their own; a recovery freezes every ring, blames
//     the guilty job when it is a CS job (ENODATA after soft recovery, ETIME after a queue reset, the context's karma in a full reset),
//     and restarts the schedulers of the queues it programmed again with their jobs emitted anew (AmdCoreScheduler::restart). A device
//     that is lost kills every scheduler with ENODEV.
//
// The render-node file that builds an AmdCoreCsFile per process over this device (with the process VM, the GEM file and the sync
// objects) is outside this unit (status file R14), as for the user queues.
//
// Locking: the schedulers and the job store lock themselves; the ring table is built once by init() and read-only afterwards. The host's
// counters are read on any thread. Not from an interrupt (run() may wait for a ring's lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xJobRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRecovery.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// What the CS device needs of its owner (the instance).
class ICsHost {
 public:
  virtual bool accel_working() = 0;           // the bring-up runs and the device is not lost
  virtual bool ras_fatal() = 0;
  virtual uint32_t gpu_reset_counter() = 0;   // goes up with every reset (15.4): every VMID flushes again
  virtual uint32_t vram_lost_counter() = 0;   // 17.1 / 15.4
  [[nodiscard]] virtual int runtime_resume() = 0;
  virtual void runtime_put() = 0;

 protected:
  constexpr ICsHost() = default;
  ~ICsHost() = default;
};

struct CsDeviceConfig {
  amd_core::IpVersion gc;            // the discovery GC version (the VMID partition)
  bool f32_firmware = false;         // F32 CP firmware (10.5 step 5)
  uint32_t total_cus = 0;            // active CUs (GDS_COMPUTE_MAX_WAVE_ID, 11.4)
  bool sriov = false;
  bool ce_submissions = false;       // the debug option that lets constant-engine IBs through (none on GC 11 by default)
  amd_core::JobTimeouts timeouts;    // only hw_submissions comes from the ring type; the time-out is the kernel rings'
};

class AmdNavi3xCs final : public amd_core::IAmdCsDevice, public IRecoverySchedulers, private IJobRingDevice, private amd_core::ISchedulerWake {
 public:
  // `gfxhub` the GC block's GFXHUB (VM switches); null refuses every job that needs a flush.
  AmdNavi3xCs(allocators::IAllocator& allocator, AmdNavi3xKernelRings& rings, AmdNavi3xGc& gc, AmdNavi3xHub* gfxhub, driver::ITimeSource& time,
              ICsHost& host, const CsDeviceConfig& config);
  ~AmdNavi3xCs();
  AmdNavi3xCs(const AmdNavi3xCs&) = delete;
  AmdNavi3xCs& operator=(const AmdNavi3xCs&) = delete;

  // A scheduler over every kernel ring. False when there is no ring, the VMID partition is empty, a ring has no invalidation engine left
  // or memory ran out (nothing is kept then).
  [[nodiscard]] bool init();
  bool ready() const { return count_ != 0; }

  // IAmdCsDevice.
  ArrayView<const amd_core::AmdCsRing> rings(uint32_t hw_ip, uint32_t hw_priority) override;
  amd_core::AmdCoreVmidManager* vmids(uint32_t hub) override { return hub == 0 && vmids_ ? vmids_.get() : nullptr; }
  bool accel_working() override { return host_.accel_working() && !__atomic_load_n(&dead_, __ATOMIC_ACQUIRE); }
  bool ras_fatal() override { return host_.ras_fatal(); }
  bool sriov_vf() override { return config_.sriov; }
  bool ce_submissions_allowed() override { return config_.ce_submissions; }
  bool concurrent_flush() override { return true; }
  [[nodiscard]] int runtime_resume() override { return host_.runtime_resume(); }
  void runtime_put() override { host_.runtime_put(); }
  driver::ITimeSource& time() override { return time_; }

  amd_core::AmdCoreCsJobs& jobs() { return jobs_; }
  // The scheduler work of every ring. Clears the wake flag first.
  void run();
  // A dependency of a queued job signalled since the last run().
  bool wake_pending() const { return __atomic_load_n(&wake_, __ATOMIC_ACQUIRE) != 0; }

  uint32_t count() const { return count_; }
  amd_core::AmdCoreScheduler* scheduler(uint32_t i) { return i < count_ ? entries_[i]->scheduler.get() : nullptr; }
  AmdNavi3xJobRing* job_ring(uint32_t i) { return i < count_ ? entries_[i]->ring.get() : nullptr; }

  // IRecoverySchedulers (AmdNavi3xRecovery).
  void freeze_all() override;
  [[nodiscard]] Optional<uint32_t> vmid_of(uint32_t ring, uint64_t sequence) override;
  void set_guilty(uint32_t ring, uint64_t sequence, int error) override;
  void blame(uint32_t ring, uint64_t sequence) override;
  void restart(uint32_t ring, bool reprogrammed, bool resubmit) override;
  void reset_vmids() override;
  void kill(int error) override;

 private:
  // IJobRingDevice.
  uint32_t gpu_reset_counter() override { return host_.gpu_reset_counter(); }
  uint32_t vram_lost_counter() override { return host_.vram_lost_counter(); }
  // ISchedulerWake: called with a fence's lock held: only the flag.
  void wake(amd_core::AmdCoreScheduler&) override { __atomic_store_n(&wake_, 1u, __ATOMIC_RELEASE); }

  struct Entry {
    UniquePointer<AmdNavi3xJobRing> ring;
    UniquePointer<amd_core::AmdCoreScheduler> scheduler;
  };
  // The entry of kernel ring `ring`, null when it has none.
  Entry* entry(uint32_t ring);
  void clear();

  static constexpr uint32_t kIpTypes = 3;   // GFX, COMPUTE, DMA
  static constexpr uint32_t kLevels = 2;    // normal, the high-priority pipes

  allocators::IAllocator& allocator_;
  AmdNavi3xKernelRings& kernel_rings_;
  AmdNavi3xGc& gc_;
  AmdNavi3xHub* gfxhub_;
  driver::ITimeSource& time_;
  ICsHost& host_;
  CsDeviceConfig config_;
  amd_core::AmdCoreCsJobs jobs_;
  UniquePointer<amd_core::AmdCoreVmidManager> vmids_;
  UniquePointer<Entry> entries_[AmdNavi3xKernelRings::kMaxRings];
  uint32_t count_ = 0;
  amd_core::AmdCsRing table_[kIpTypes][kLevels][AmdNavi3xKernelRings::kMaxRings] = {};
  uint32_t table_count_[kIpTypes][kLevels] = {};
  uint32_t wake_ = 0;
  bool dead_ = false;
};

}  // namespace hardware::amd_navi3x
