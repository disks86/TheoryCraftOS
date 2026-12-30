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

// The interrupt side of a running GC 11 device (Navi3x.md 14.4 and 14.5): the AmdNavi3xIrqRouter with every kernel ring's fence timeline
// bound, the AmdCoreIrqTable it fills, and the router's sink, which takes what no kernel ring claims:
//
//   - a CP bad-opcode / privileged-register / privileged-instruction interrupt of a kernel ring marks that ring faulted
//     (AmdNavi3xKernelRings::note_fault, which the recovery ladder of 15.4 reads); one of a user queue is counted;
//   - a VM fault reads the faulting hub's PROTECTION_FAULT_STATUS and re-arms it (9.6, AmdNavi3xHub::read_fault) and keeps the last fault;
//   - the RLC fatal error and the DF ECC error (RAS) raise fatal(), which asks the recovery for a reset of the whole chip;
//   - end-of-pipe interrupts and SDMA fence interrupts of user queues go to the user-queue side (set_user_queues(): AmdNavi3xUserqDevice,
//     which signals that queue's fences) and are counted; SDMA traps of user queues (no doorbell), MES messages and self-interrupts are
//     counted.
//
// poll() processes the IH rings through the table, then every kernel timeline (the fallback of AmdgpuCore.md 10.6 when an interrupt was
// lost). attach() hooks the IH to an interrupt line: its fast routine wakes a deferred-work thread that runs poll(). Without a line the
// owner calls poll() (waiters also poll their fence slots, so a polled device still finishes its jobs).
//
// Locking: one IH processor at a time (14.1): poll() and the work thread take the processing mutex; the counters are atomic; the sink runs
// under that mutex, so the last VM fault is read under it too. init(), attach(), detach() run on the device's bring-up thread.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

struct InterruptEvents {
  uint64_t kernel_fences = 0;          // end-of-pipe interrupts and SDMA traps that signalled a kernel timeline (the router's count)
  uint64_t user_fences = 0;            // end-of-pipe interrupts of user queues
  uint64_t user_sdma_fences = 0;       // SDMA traps of user queues and SDMA fences
  uint64_t mes_messages = 0;
  uint64_t queue_faults = 0;           // every CP queue fault
  uint64_t kernel_queue_faults = 0;    // ... of them on a kernel ring (marked faulted)
  uint64_t vm_faults = 0;
  uint64_t fatal_errors = 0;
  uint64_t self_interrupts = 0;
};

struct VmFaultRecord {
  FaultHub hub = FaultHub::kGfx;
  amd_core::VmFault fault;             // from the interrupt vector
  bool has_status = false;             // the hub's status register was read (a hub was given and answered)
  FaultStatus status;
};

class AmdNavi3xInterrupts final : private IAmdNavi3xIrqSink {
 public:
  // `retry_cam`: the IH has a retry CAM (AmdNavi3xIh::plan().init.retry_cam). `gfxhub` / `mmhub`: the hubs whose fault status a VM fault
  // reads (null: the fault is recorded from the vector alone).
  AmdNavi3xInterrupts(AmdNavi3xKernelRings& rings, bool retry_cam, AmdNavi3xHub* gfxhub, AmdNavi3xHub* mmhub);
  ~AmdNavi3xInterrupts() { detach(); }
  AmdNavi3xInterrupts(const AmdNavi3xInterrupts&) = delete;
  AmdNavi3xInterrupts& operator=(const AmdNavi3xInterrupts&) = delete;

  // Binds every kernel ring of `rings`, registers the handlers of 14.4 and seals the router and the table. Once only; false when the
  // router or the table refuses (the object is then unusable).
  [[nodiscard]] bool init();
  bool ready() const { return ready_; }
  const amd_core::AmdCoreIrqTable& table() const { return table_; }

  // The IH rings of `ih` through the table, then every kernel timeline; the entries handled. 0 before init().
  uint32_t poll(AmdNavi3xIh& ih);
  // Hooks `ih` to interrupt line `line`. False: no line can be delivered (keep polling), not initialized, or already attached.
  [[nodiscard]] bool attach(AmdNavi3xIh& ih, driver::IInterruptLines& lines, uint32_t line);
  // Takes the line back and ends the work thread; safe to call when not attached.
  void detach();
  bool attached() const { return lines_ != nullptr; }

  // The user-queue side the end-of-pipe and SDMA fence interrupts of user queues go to (null: counted only). Takes the processing mutex,
  // so once it returns no interrupt reaches the old one: set it to null before destroying that object. Not from the sink itself.
  void set_user_queues(IUserQueueInterrupts* user);

  InterruptEvents events() const;
  // The last VM fault seen, if any.
  [[nodiscard]] Optional<VmFaultRecord> last_vm_fault();
  // A RAS or RLC fatal error was seen: only a reset of the chip recovers (15.4).
  bool fatal() const { return __atomic_load_n(&fatal_, __ATOMIC_ACQUIRE); }
  // The recovery handled the fatal error.
  void clear_fatal() { __atomic_store_n(&fatal_, false, __ATOMIC_RELEASE); }

 private:
  // IAmdNavi3xIrqSink (called under proc_lock_).
  void user_queue_fence(const amd_core::CpRingId& ring, uint32_t doorbell_offset) override;
  void user_sdma_fence(const SdmaRingId& ring, bool doorbell_known, uint32_t doorbell) override;
  void mes_message(uint8_t type, const amd_core::IvEntry& iv) override;
  void queue_fault(QueueFault fault, const amd_core::CpRingId& ring, const amd_core::IvEntry& iv) override;
  void vm_fault(FaultHub hub, const amd_core::VmFault& fault, const amd_core::IvEntry& iv) override;
  void fatal_error(const amd_core::IvEntry& iv) override;
  void self_interrupt(const amd_core::IvEntry& iv) override;
  static void on_work(void* context);
  static void bump(uint64_t& counter) { __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED); }

  AmdNavi3xKernelRings& rings_;
  AmdNavi3xIrqRouter router_;
  amd_core::AmdCoreIrqTable table_;
  AmdNavi3xHub* gfxhub_;
  AmdNavi3xHub* mmhub_;
  bool ready_ = false;
  bool fatal_ = false;
  IUserQueueInterrupts* user_ = nullptr;   // (under proc_lock_)
  kernel::Mutex proc_lock_;
  Optional<VmFaultRecord> last_vm_;   // (under proc_lock_)
  AmdNavi3xIh* ih_ = nullptr;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  driver::DeferredWork work_;
  uint64_t user_fences_ = 0, user_sdma_ = 0, mes_ = 0, queue_faults_ = 0, kernel_faults_ = 0, vm_faults_ = 0, fatal_errors_ = 0, self_ = 0;
};

}  // namespace hardware::amd_navi3x
