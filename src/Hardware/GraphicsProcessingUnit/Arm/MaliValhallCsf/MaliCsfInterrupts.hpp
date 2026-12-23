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

// The interrupt lines of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 14), in the pattern of the document:
//
//   - the fast routine of each block (GPU_IRQ, JOB_IRQ, MMU_IRQ, and on v14 PWR_IRQ, which shares the `gpu` line): "not mine" while the block is
//     suspended or its STATUS reads 0; else MASK = 0 and the work is signalled;
//   - the thread half (one DeferredWork for every block): while RAWSTAT & the enabled bits is not 0, CLEAR those bits first (GPU, JOB, PWR; the MMU
//     clears per AS while it handles its faults, 9.5) and hand them to the block's handler; then MASK = the enabled bits again. Polling RAWSTAT in
//     the loop picks up events that arrive while MASK is 0;
//   - suspend (MASK = 0, then wait for a handler that is running) and resume (CLEAR = MASK = the enabled bits: events from before are dropped);
//   - polling: a block whose line cannot be attached (attach() answers false, or the image has no interrupt controller) has its fast routine run
//     from poll() and poll_fast().
//
// What the handlers do is the device's (10.7 for JOB, 9.5 for MMU, 14 for GPU and PWR): this file only moves the bits.
//
// Unit decision: one run of the thread half handles at most kIrqRunRounds rounds of a block, then gives MASK back (a source that never stops, such
// as a firmware that faults in AS0 again and again, raises the interrupt again instead of keeping the thread forever).
//
// Locking: the fast routines touch only registers and atomics. run(), suspend() and resume() of one block are serialized by that block's mutex. The
// handlers run in the work thread, or in the caller of poll(): poll() must not be called with a lock a handler takes (the scheduler's, for the JOB
// handler); poll_fast() never runs a handler and is safe under any lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_csf {

// Each block's IRQ registers (14): RAWSTAT +0x0, CLEAR +0x4, MASK +0x8, STATUS +0xC (STATUS = RAWSTAT & MASK).
inline constexpr uint32_t kIrqRawstat = 0x0, kIrqClear = 0x4, kIrqMask = 0x8, kIrqStatus = 0xC;
inline constexpr uint32_t kGpuIrqBlock = 0x0020, kPwrIrqBlock = 0x0800, kJobIrqBlock = 0x1000, kMmuIrqBlock = 0x2000;
inline constexpr uint32_t kIrqRunRounds = 32;

class MaliCsfIrqLine {
 public:
  using Handler = void (*)(void* context, uint32_t bits);
  using MaskSource = uint32_t (*)(void* context);

  MaliCsfIrqLine() = default;
  MaliCsfIrqLine(const MaliCsfIrqLine&) = delete;
  MaliCsfIrqLine& operator=(const MaliCsfIrqLine&) = delete;

  // The block at `base` of `gpu`; its enabled bits are `fixed_mask`, or what `source` answers (the MMU's AS mask). `clear_first`: CLEAR the bits
  // before the handler runs. Before the routine is attached.
  void configure(driver::IRegisterSpace& gpu, uint32_t base, bool clear_first, uint32_t fixed_mask, MaskSource source, Handler handler, void* context);
  bool configured() const { return gpu_ != nullptr; }
  uint32_t enabled() const { return source_ ? source_(context_) : fixed_; }

  // The fast routine (interrupt context): true when the interrupt was this block's (MASK is 0 then, and the caller signals the work).
  [[nodiscard]] bool fast();
  // The fast routine said so since the last take_pending().
  bool take_pending() { return __atomic_exchange_n(&pending_, false, __ATOMIC_ACQ_REL); }
  // The thread half.
  void run();
  // MASK = 0 and wait for a run() in progress; nothing is handled until resume().
  void suspend();
  // CLEAR = MASK = the enabled bits (older events dropped).
  void resume();
  bool suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }

  uint32_t runs() const { return __atomic_load_n(&runs_, __ATOMIC_ACQUIRE); }
  uint32_t rounds() const { return __atomic_load_n(&rounds_, __ATOMIC_ACQUIRE); }
  uint32_t cut_short() const { return __atomic_load_n(&cut_short_, __ATOMIC_ACQUIRE); }

 private:
  driver::IRegisterSpace* gpu_ = nullptr;
  uint32_t base_ = 0, fixed_ = 0;
  bool clear_first_ = true;
  MaskSource source_ = nullptr;
  Handler handler_ = nullptr;
  void* context_ = nullptr;
  bool suspended_ = false, pending_ = false;
  uint32_t runs_ = 0, rounds_ = 0, cut_short_ = 0;
  kernel::Mutex mutex_;
};

// The device's handlers for each block; `pwr` only on v14 (PWR_CONTROL), `mmu_mask` the MMU's unmasked AS bits (MaliCsfMmu::interrupt_mask()).
struct MaliCsfIrqHandlers {
  MaliCsfIrqLine::Handler gpu = nullptr, pwr = nullptr, mmu = nullptr, job = nullptr;
  MaliCsfIrqLine::MaskSource mmu_mask = nullptr;
  void* context = nullptr;
  uint32_t gpu_mask = 0, pwr_mask = 0;     // kGpuIrqEnabled, kPwrIrqEnabled
};

// The devicetree's interrupt numbers (MaliCsfPlatform).
struct MaliCsfIrqNumbers {
  uint32_t job = 0, mmu = 0, gpu = 0;
};

class MaliCsfInterrupts {
 public:
  enum Block : uint8_t { kGpu = 0, kPwr = 1, kMmu = 2, kJob = 3, kBlocks = 4 };

  MaliCsfInterrupts(driver::IRegisterSpace& gpu, const MaliCsfIrqHandlers& handlers);
  ~MaliCsfInterrupts() { stop(); }
  MaliCsfInterrupts(const MaliCsfInterrupts&) = delete;
  MaliCsfInterrupts& operator=(const MaliCsfInterrupts&) = delete;

  // Attaches every block's routine (`interrupts` may be null: everything is polled) and starts the work thread (without one, the work runs from
  // poll()). The JOB block on `job`, MMU on `mmu`, GPU and PWR both on `gpu` (a shared line, 14).
  void start(driver::IInterruptLines* interrupts, const MaliCsfIrqNumbers& numbers);
  // Detaches the routines and stops the work. Safe to call twice.
  void stop();
  bool has(Block block) const { return block < kBlocks && lines_[block].configured(); }
  bool attached(Block block) const { return block < kBlocks && attached_[block]; }
  bool polling() const;
  bool threaded() const { return work_.threaded(); }

  // From the device's waits and service loop: the fast routines of the blocks that are not attached, then the work if it was signalled. Not with
  // a lock a handler takes.
  void poll();
  // Only the fast routines of the blocks that are not attached: never runs a handler.
  void poll_fast();
  // The work (also what the thread runs): every block whose routine fired, GPU, PWR, MMU, then JOB.
  void run_work();

  MaliCsfIrqLine& line(Block block) { return lines_[block < kBlocks ? block : kGpu]; }

 private:
  static bool on_gpu(void* context);
  static bool on_pwr(void* context);
  static bool on_mmu(void* context);
  static bool on_job(void* context);
  static void work(void* context);
  bool fire(Block block);

  MaliCsfIrqLine lines_[kBlocks];
  bool attached_[kBlocks] = {};
  uint32_t numbers_[kBlocks] = {};
  driver::IInterruptLines* interrupts_ = nullptr;
  bool started_ = false;
  driver::DeferredWork work_;
};

}  // namespace hardware::mali_csf
