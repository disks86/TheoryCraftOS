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

// The recovery of a hung GC 11 device (K7 / N1b-2; Navi3x.md 15.4, AmdgpuCore.md 15.2 and 15.4): the amd_core::IRecoveryPlatform that
// AmdCoreRecovery walks, over the kernel ring schedulers (AmdNavi3xKernelRings) and the hardware side (IRecoveryEngines):
//
//   - check(): the 500 ms fallback of AmdgpuCore.md 10.6 (and the poll after an interrupt): the timelines are read; a kernel ring whose
//     oldest job is older than the job time-out, or that a bad-opcode / privileged interrupt marked faulted, walks the ladder of 15.2.
//     Its oldest unfinished job is the guilty one: it is marked failed before anything else, whatever level recovers;
//   - level 1, soft recovery (GFX and compute rings, not on a VF): the guilty VMID's waves killed (SQ_CMD) until its fence signals or 10 ms
//     pass. Kernel jobs run at VMID 0;
//   - level 2, per-queue reset: every ring stopped, the hung queue reset and programmed again (with a pipe reset, the other queues of the
//     pipe too), the guilty job left out and the other unfinished jobs of each queue programmed again written into it once more
//     (AmdNavi3xKernelRings::resubmit), every ring restarted;
//   - level 3, IP soft reset: the same around the GFX soft reset (a CP ring: every CP ring is programmed again) or the SDMA engine reset;
//   - level 4, the full reset of 15.4 through AmdCoreRecovery and AmdCore's sequencer: every ring stopped, the blocks suspended,
//     PrepareMp1ForReset and the chip reset by the method of 15.4 (mode 1 / mode 2 / BACO through the SMU), the POST, resume phase 1, the
//     VRAM-lost check against the reset magic, the rest of the blocks, a new magic after lost VRAM, late init, the IB tests of 10.10 on
//     every ring, then the rings restarted: the innocent jobs written again, or, when VRAM was lost, every unfinished job failed (the memory
//     its IBs and buffers lived in is gone);
//   - recover(): the other triggers of 15.2 (a fatal RAS or RLC error, a user request): straight to the full reset.
// When the full reset fails the device is lost: every ring stays stopped, every unfinished job fails, lost() answers true.
//
// Locking: one recovery at a time (the object's mutex); it runs on the thread that calls check() or recover(), which may sleep. Submitters
// see kStopped while it runs. Not from an interrupt.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// The hardware side of the ladder, by the index of a kernel ring in AmdNavi3xKernelRings. `*affected` gets a bit per kernel ring (that
// index) whose queue was programmed again (from an empty ring).
class IRecoveryEngines {
 public:
  // The waves of a VMID can be killed (not on a VF).
  virtual bool soft_recovery_supported() = 0;
  virtual void kill_waves(uint32_t vmid) = 0;
  [[nodiscard]] virtual bool reset_queue(uint32_t ring, uint32_t* affected) = 0;
  [[nodiscard]] virtual bool soft_reset(uint32_t ring, uint32_t* affected) = 0;
  // 15.9 PrepareMp1ForReset, then the chip reset (15.4 "Choosing a method").
  [[nodiscard]] virtual bool reset_chip(amd_core::ResetMethod method) = 0;
  [[nodiscard]] virtual bool post() = 0;
  virtual ConstByteView gart_table() = 0;
  virtual void vram_lost() = 0;
  // The memory of the IB tests (AmdNavi3xKernelRings::kIbTestWords words, 256-byte aligned); empty when there is none.
  virtual ArrayView<uint32_t> ib_test_memory(uint64_t* gpu) = 0;

 protected:
  constexpr IRecoveryEngines() = default;
  ~IRecoveryEngines() = default;
};

// The schedulers of command submission on the kernel rings (AmdNavi3xCs, M3), as the recovery drives them. Their jobs share the kernel
// rings' timelines (AmdNavi3xKernelRings::submit_frame), so the kernel rings name the hung ring and the guilty sequence; these calls carry
// the outcome to the scheduler that owns the job. `ring` is a kernel ring index.
class IRecoverySchedulers {
 public:
  // Before queues are reset: every scheduler's ring keeps answering the fence value it read last (a reset may complete old sequences
  // without their jobs having run).
  virtual void freeze_all() = 0;
  // The VMID of CS job `sequence` of `ring` (soft recovery kills its waves); absent when it is not a CS job.
  [[nodiscard]] virtual Optional<uint32_t> vmid_of(uint32_t ring, uint64_t sequence) = 0;
  // The CS job `sequence` (when it is still its scheduler's oldest job on the ring) finishes with `error` whatever its fence says:
  // ENODATA after soft recovery, ETIME after a queue reset (it is not emitted again).
  virtual void set_guilty(uint32_t ring, uint64_t sequence, int error) = 0;
  // The full reset: its context is blamed (karma; past the hang limit the context is guilty and its jobs are cancelled).
  virtual void blame(uint32_t ring, uint64_t sequence) = 0;
  // After kernel ring `ring` restarted. `reprogrammed`: its queue was programmed again from an empty ring, so the scheduler emits its
  // jobs anew (`resubmit`) or fails them with ECANCELED; otherwise its ring reads the fences again and nothing else changes.
  virtual void restart(uint32_t ring, bool reprogrammed, bool resubmit) = 0;
  // A full reset: every VMID forgets its owner, so the next job of each VM flushes again.
  virtual void reset_vmids() = 0;
  // The device is lost: every queued and running job finishes with `error`.
  virtual void kill(int error) = 0;

 protected:
  constexpr IRecoverySchedulers() = default;
  ~IRecoverySchedulers() = default;
};

struct RecoveryReport {
  amd_core::RecoveryTrigger trigger = amd_core::RecoveryTrigger::kJobTimeout;
  amd_core::RecoveryResult result;
  uint32_t ring = 0xFFFFFFFFu;   // the hung ring (none for a trigger without one)
  uint64_t guilty = 0;           // its guilty job (0: none)
  uint32_t ib_test_failures = 0;
};

class AmdNavi3xRecovery final : private amd_core::IRecoveryPlatform {
 public:
  AmdNavi3xRecovery(AmdNavi3xKernelRings& rings, IRecoveryEngines& engines, amd_core::AmdCoreBringUp& blocks, amd_core::ResetMagic& magic,
                    driver::ITimeSource& time, amd_core::ResetMethod method)
      : rings_(rings), engines_(engines), method_(method), core_(*this, blocks, magic, time) {}
  AmdNavi3xRecovery(const AmdNavi3xRecovery&) = delete;
  AmdNavi3xRecovery& operator=(const AmdNavi3xRecovery&) = delete;

  // A hung or faulted kernel ring walks the ladder; absent when none is (or the device is lost).
  [[nodiscard]] Optional<RecoveryReport> check();
  // A trigger other than a job time-out: the full reset (a hung ring, if there is one, gives the guilty job).
  [[nodiscard]] RecoveryReport recover(amd_core::RecoveryTrigger trigger);
  // The CS schedulers on the kernel rings (null: none); set before the first recovery, cleared before they go.
  void set_schedulers(IRecoverySchedulers* schedulers) {
    kernel::ScopedMutex guard(lock_);
    schedulers_ = schedulers;
  }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  uint32_t recoveries() const { return __atomic_load_n(&recoveries_, __ATOMIC_RELAXED); }
  uint32_t vram_lost_count() const { return __atomic_load_n(&vram_lost_count_, __ATOMIC_RELAXED); }
  amd_core::ResetMethod method() const { return method_; }

 private:
  // --- IRecoveryPlatform
  bool soft_recovery_possible() override;
  // Kernel jobs run at VMID 0; a CS job at the VMID its frame switched to.
  void kill_guilty_waves() override { engines_.kill_waves(guilty_vmid_.value_or(0)); }
  bool guilty_fence_signaled() override;
  [[nodiscard]] bool reset_queue() override;
  [[nodiscard]] bool soft_reset_ip() override;
  void stop_schedulers() override;
  // A kernel job was marked failed when the ladder started (restart_schedulers leaves it out); a CS job's context is blamed.
  void mark_guilty_job() override;
  // There is no coredump sink in the driver services: the dump of 15.4 step 2 is skipped.
  bool skip_coredump() override { return true; }
  void dump_ip_state() override {}
  [[nodiscard]] bool reset(amd_core::ResetMethod method) override { return engines_.reset_chip(method); }
  [[nodiscard]] bool post() override { return engines_.post(); }
  ConstByteView gart_table() override { return engines_.gart_table(); }
  void vram_lost() override;
  // The user queues cannot be added back yet: AmdCoreUserqManager has no call that takes its queues as lost without REMOVE_QUEUE to the
  // new MES (status file R15, open gap "User queues after a full reset"). RAS is off in this unit: nothing to resume.
  void restore_user_queues() override {}
  void resume_ras() override {}
  [[nodiscard]] bool run_ib_tests() override;
  void restart_schedulers(bool resubmit_innocent) override;

  [[nodiscard]] RecoveryReport run(amd_core::RecoveryTrigger trigger, Optional<uint32_t> ring);
  [[nodiscard]] bool reset_level(bool soft);
  void restart_after(uint32_t affected);
  void device_lost();

  AmdNavi3xKernelRings& rings_;
  IRecoveryEngines& engines_;
  amd_core::ResetMethod method_;
  amd_core::AmdCoreRecovery core_;
  kernel::Mutex lock_;
  // The recovery in progress (under lock_).
  uint32_t hung_ = 0xFFFFFFFFu;
  uint64_t guilty_ = 0;
  Optional<uint32_t> guilty_vmid_;   // the guilty job is a CS job at this VMID
  IRecoverySchedulers* schedulers_ = nullptr;
  bool vram_lost_now_ = false;
  uint32_t ib_failures_ = 0;
  bool lost_ = false;
  uint32_t recoveries_ = 0, vram_lost_count_ = 0;
};

// What the device's engines need beside the bring-up.
struct RecoveryDeviceConfig {
  const ChipInfo* chip = nullptr;
  bool sriov = false;
  IResetHost* reset_host = nullptr;   // the PCI and ATOM steps of the chip reset (the instance's AmdNavi3xResetHost)
  IAsicPost* post = nullptr;          // the POST after it (AmdNavi3xPost)
  uint32_t* vram_lost = nullptr;      // the VRAM-lost counter user space reads (17.1); may be null
};

// IRecoveryEngines over a running AmdNavi3xBringUp: the GC block's queue reset and GFX soft reset (with the MES RESUME of 15.4 step 10),
// the SDMA block's queue reset and engine soft reset, the SMU's PrepareMp1ForReset and reset, the POST, the GART table, an IB-test page of
// kernel GTT memory. Threads: the recovery's (AmdNavi3xRecovery's lock).
class AmdNavi3xRecoveryEngines final : public IRecoveryEngines {
 public:
  AmdNavi3xRecoveryEngines(AmdNavi3xBringUp& device, AmdNavi3xKernelRings& rings, amd_core::AmdCoreMmio& mmio, driver::ITimeSource& time,
                           const RecoveryDeviceConfig& config)
      : device_(device), rings_(rings), mmio_(mmio), time_(time), config_(config) {}
  ~AmdNavi3xRecoveryEngines();
  AmdNavi3xRecoveryEngines(const AmdNavi3xRecoveryEngines&) = delete;
  AmdNavi3xRecoveryEngines& operator=(const AmdNavi3xRecoveryEngines&) = delete;

  // Takes the IB-test page. False without a chip, a reset host or the memory.
  [[nodiscard]] bool init();

  bool soft_recovery_supported() override { return !config_.sriov; }
  void kill_waves(uint32_t vmid) override;
  [[nodiscard]] bool reset_queue(uint32_t ring, uint32_t* affected) override;
  [[nodiscard]] bool soft_reset(uint32_t ring, uint32_t* affected) override;
  [[nodiscard]] bool reset_chip(amd_core::ResetMethod method) override;
  [[nodiscard]] bool post() override { return config_.post != nullptr && config_.post->post_after_reset(); }
  ConstByteView gart_table() override { return device_.gart_table(); }
  void vram_lost() override {
    if (config_.vram_lost) ++*config_.vram_lost;
  }
  ArrayView<uint32_t> ib_test_memory(uint64_t* gpu) override;
  ResetStatus reset_status() const { return reset_status_; }

 private:
  // The GC block's ring index of kernel ring `ring`, absent for an SDMA ring or a ring the block does not have.
  [[nodiscard]] Optional<uint32_t> gc_ring(uint32_t ring);
  // GC block ring bits to kernel ring bits.
  uint32_t to_kernel_bits(uint32_t gc_bits);

  AmdNavi3xBringUp& device_;
  AmdNavi3xKernelRings& rings_;
  amd_core::AmdCoreMmio& mmio_;
  driver::ITimeSource& time_;
  RecoveryDeviceConfig config_;
  GttBuffer page_;
  ResetStatus reset_status_ = ResetStatus::kOk;
};

}  // namespace hardware::amd_navi3x
