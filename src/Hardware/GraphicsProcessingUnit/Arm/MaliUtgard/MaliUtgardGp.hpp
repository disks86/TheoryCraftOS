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

// The Mali Utgard geometry processor (docs/Hardware/Arm/MaliUtgard.md 5.1, 7.5, 10.2 and 10.5): the vertex shader front end and the polygon list
// builder (PLBU), started together by one CMD write from six job registers; completion and errors through INT_STAT.
//
//   MaliUtgardGp gp(window, time);
//   if (gp.soft_reset() != ProcessorStatus::Ok) ...                  // 7.5, at start-up
//   if (gp.start(job, heap_backed_bytes) != GpStartError::None) ...  // 10.2 (waits for a soft reset started after the last job)
//   ... the fast routine: switch (gp.handle_interrupt()) { case GpEvent::Done: ... }
//   gp.start_soft_reset();                                           // after a job that ended well; waited for before the next start
//
// Who serializes what: everything but handle_interrupt() is called by the device under its GP pipe lock. handle_interrupt() is the fast routine of the
// `gp` line: registers and atomics only; it does nothing while the GP is not armed (powered off or being reset).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

enum class ProcessorStatus : uint8_t {
  Ok,
  SoftResetTimeout,    // RESET_COMPLETED did not come (GP), or the PP did not go idle with exactly RESET_COMPLETED raw (PP)
  BusStopTimeout,      // hard reset: the bus did not stop within 100 us (the reset is abandoned there, as Linux does)
  HardResetTimeout,    // hard reset: the scratch register did not hold its value again within 100 us
};
const char* processor_status_name(ProcessorStatus status);

// The six job registers (10.2), GPU virtual addresses.
struct GpJob {
  uint32_t vs_start = 0, vs_end = 0;       // the VS command list
  uint32_t plbu_start = 0, plbu_end = 0;   // the PLBU command list
  uint32_t heap_start = 0, heap_end = 0;   // the tile heap
};

enum class GpStartError : uint8_t { None, BadJob, ResetTimeout };

// What one call of the fast routine found.
enum class GpEvent : uint8_t {
  NotMine,       // INT_STAT was zero (or the GP is not armed)
  Partial,       // one list ended, the other still runs: wait for the next interrupt
  Done,          // both lists ended, no error
  OutOfMemory,   // PLBU_OUT_OF_MEM was the only error bit: resumable if the heap can grow (10.5); interrupts are masked until resume_heap()
  Failed,        // an error bit: the job failed (recovery, 15.3); interrupts stay masked until the GP is reset
};

// Heap growth (10.5 step 2): when the range that ran out reached the end of the backed part of the heap buffer, more is backed: the backed size
// doubles (Linux's rule), from 8 pages, up to the buffer size; a fully backed heap cannot grow and the job fails. Unlike Linux, the new range ends at
// the backed part (step 4's advice: the PLBU allocates from the whole range it is given, so an end past the mapped memory would fault later).
struct HeapGrowth {
  uint32_t backed_bytes = 0;   // the backed size of the heap buffer from now on
  bool grow = false;           // pages must be added (backed_bytes is larger than before)
};
inline constexpr uint32_t kHeapInitialBytes = 8 * 4096;
// `end_offset`: the end of the range that ran out, as an offset into the heap buffer. False: the heap is fully backed and used up.
[[nodiscard]] bool plan_heap_growth(uint32_t end_offset, uint32_t backed_bytes, uint32_t buffer_bytes, HeapGrowth* out);

class MaliUtgardGp {
 public:
  static constexpr uint32_t kScratchMarker = 0xC0FFE000, kScratchProbe = 0xC01A0000;   // the hard reset's PERF_CNT_0_LIMIT values (7.5)
  static constexpr uint64_t kSoftResetTimeoutUs = 100, kBusyIntervalUs = 1;
  static constexpr uint64_t kHardResetTimeoutUs = 100, kHardResetIntervalUs = 10;

  MaliUtgardGp(driver::IRegisterSpace& gp, driver::ITimeSource& time) : gp_(gp), time_(time) {}

  uint32_t version() { return gp_.read32(reg::kGpVersion); }

  // 7.5: INT_MASK = 0, INT_CLEAR = RESET_COMPLETED, CMD = SOFT_RESET. The wait is wait_soft_reset() (Linux waits only before the next job).
  void start_soft_reset();
  // Busy-polls INT_RAWSTAT RESET_COMPLETED (100 us), then INT_CLEAR = MASK_ALL, INT_MASK = MASK_USED and arms the fast routine. Nothing when no soft
  // reset is pending.
  [[nodiscard]] ProcessorStatus wait_soft_reset();
  [[nodiscard]] ProcessorStatus soft_reset() {
    start_soft_reset();
    return wait_soft_reset();
  }
  bool soft_reset_pending() const { return soft_reset_pending_; }
  // 7.5 hard reset: the scratch marker, INT_MASK = 0, STOP_BUS and its poll, RESET, the scratch register poll, then PERF_CNT_0_LIMIT = 0, INT_CLEAR =
  // MASK_ALL, INT_MASK = MASK_USED. A timeout abandons the reset where it happened (INT_MASK stays 0). A pending soft reset counts as done.
  [[nodiscard]] ProcessorStatus hard_reset();
  // CMD = STOP_BUS alone: the vendor's fault recovery stops the bus before it releases the faulting MMU (15.3 step 1); the hard reset waits for it.
  // Disarms the fast routine (the GP is reset next).
  void request_bus_stop() {
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    gp_.write32(reg::kGpCmd, reg::kGpCmdStopBus);
  }

  // 10.2: validates (each start <= end, not both lists empty), waits for a pending soft reset, writes the six registers (heap end = heap start +
  // `heap_backed_bytes` when that is non-zero: a growable heap), CMD = UPDATE_PLBU_ALLOC, then CMD = START_VS and/or START_PLBU.
  [[nodiscard]] GpStartError start(const GpJob& job, uint32_t heap_backed_bytes = 0);
  // The fast routine (10.2).
  GpEvent handle_interrupt();
  // 10.5 steps 3-5 after an OutOfMemory: INT_MASK = MASK_USED, PLBU_ALLOC_START_ADDR = the previous end, PLBU_ALLOC_END_ADDR = `heap_va` +
  // `backed_bytes` (the end of the mapped part of the heap buffer at `heap_va`), CMD = UPDATE_PLBU_ALLOC. The caller has grown and mapped the heap,
  // flushed the GP's L2 cache and zapped the GP MMU (step 1). False, writing nothing, when that range would be empty.
  [[nodiscard]] bool resume_heap(uint32_t heap_va, uint32_t backed_bytes);
  // The heap range as last programmed.
  uint32_t heap_start() const { return heap_start_; }
  uint32_t heap_end() const { return heap_end_; }
  // PLBU_ALLOC_START_ADDR read back: the PLBU's allocation pointer, the end of the heap used (5.1).
  uint32_t heap_pointer() { return gp_.read32(reg::kGpPlbuAllocStartAddr); }
  // The PLBU list start written (PLBCL_START_ADDR_READ is wrong on Mali-200 r0p4, GX525 erratum 499714: the value written is remembered).
  uint32_t plbu_start_written() const { return plbu_start_; }
  // The register values a failure report shows: STATUS, the INT_STAT that failed, the bus error status and the two command pointers.
  uint32_t status() { return gp_.read32(reg::kGpStatus); }
  uint32_t failed_status() const { return __atomic_load_n(&failed_status_, __ATOMIC_ACQUIRE); }
  uint32_t bus_error_status() { return gp_.read32(reg::kGpContrAxiBusErrorStat); }
  uint32_t vs_pointer() { return gp_.read32(reg::kGpVsclStartAddrRead); }

  // Disarms the fast routine and masks the GP's interrupts (before its power goes off, and as recovery step 2).
  void quiesce();
  bool armed() const { return __atomic_load_n(&armed_, __ATOMIC_ACQUIRE); }

 private:
  driver::IRegisterSpace& gp_;
  driver::ITimeSource& time_;
  bool soft_reset_pending_ = false;
  bool armed_ = false;
  uint32_t heap_start_ = 0, heap_end_ = 0, plbu_start_ = 0;
  uint32_t failed_status_ = 0;
};

}  // namespace hardware::mali_utgard
