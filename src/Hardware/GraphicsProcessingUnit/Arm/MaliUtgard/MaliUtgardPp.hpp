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

// One Mali Utgard pixel processor (docs/Hardware/Arm/MaliUtgard.md 5.2, 7.5, 10.6 and 14): 23 frame registers and three write-back units programmed
// per job, START_RENDERING, completion and errors through INT_STATUS. On Mali-450 the same registers are also reached through the PP broadcast region
// (0x16000), whose writes go to every PP selected in BCAST: the static functions below take either space.
//
// Who serializes what: everything but handle_interrupt() and poll_merged() is called by the device under its PP pipe lock. Those two are the fast
// routine (per-PP line on Mali-400, the merged `pp` line on Mali-450): registers and atomics only; nothing while the PP is not armed.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

inline constexpr uint32_t kPpFrameWords = 23;   // Mali-300 and later (Mali-200 has 20, 11.7)
inline constexpr uint32_t kPpWbUnits = 3;
inline constexpr uint32_t kPpFrameWordTileList = 0, kPpFrameWordStack = 12;

// The registers of one PP job (10.6, 11.7, 11.9): frame words 0-22 at PP 0x00-0x58, write-back unit u's twelve words at pp_wb(u).
struct PpFrame {
  uint32_t frame[kPpFrameWords] = {};
  uint32_t wb[kPpWbUnits][reg::kWbWords] = {};
};

enum class PpEvent : uint8_t {
  NotMine,   // INT_STATUS zero (or the PP is not armed)
  Running,   // Mali-450 merged line: nothing for this PP, still rendering
  Done,      // END_OF_FRAME (or, on the merged line, idle with nothing raised)
  Failed,    // an error bit: interrupts stay masked until the hard reset
};

class MaliUtgardPp {
 public:
  static constexpr uint64_t kSoftResetTimeoutUs = 100, kBusyIntervalUs = 1;
  static constexpr uint64_t kHardResetTimeoutUs = 100, kHardResetIntervalUs = 10;

  MaliUtgardPp(driver::IRegisterSpace& pp, driver::ITimeSource& time) : pp_(pp), time_(time) {}

  uint32_t version() { return pp_.read32(reg::kPpVersion); }

  // 7.5 soft-reset steps 1-3 on any PP space (one PP, or the broadcast region): INT_MASK = 0, INT_RAWSTAT = MASK_ALL, CTRL = SOFT_RESET.
  static void issue_soft_reset(driver::IRegisterSpace& space);
  // The same on this PP; the wait is wait_soft_reset().
  void start_soft_reset();
  // A soft reset was issued through the broadcast region for this PP: disarms it and makes wait_soft_reset() wait.
  void soft_reset_issued();
  // Steps 4-5: busy-poll (100 us) until STATUS RENDERING_ACTIVE is clear and INT_RAWSTAT is exactly RESET_COMPLETED, then INT_CLEAR = MASK_ALL,
  // INT_MASK = MASK_USED; arms the fast routine. Nothing when no soft reset is pending.
  [[nodiscard]] ProcessorStatus wait_soft_reset();
  [[nodiscard]] ProcessorStatus soft_reset() {
    start_soft_reset();
    return wait_soft_reset();
  }
  bool soft_reset_pending() const { return soft_reset_pending_; }
  // 7.5 hard reset with PERF_CNT_0_LIMIT as the scratch register, CTRL STOP_BUS and FORCE_RESET.
  [[nodiscard]] ProcessorStatus hard_reset();
  // CTRL = STOP_BUS alone (the vendor's fault recovery, 15.3 step 1); disarms the fast routine.
  void request_bus_stop() {
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    pp_.write32(reg::kPpCtrl, reg::kPpCtrlStopBus);
  }

  // The 23 frame words and the 36 write-back words to `space` (a PP or the broadcast region), in register order.
  static void write_frame(driver::IRegisterSpace& space, const PpFrame& frame);
  // CTRL = START_RENDERING on `space`.
  static void start_rendering(driver::IRegisterSpace& space) { space.write32(reg::kPpCtrl, reg::kPpCtrlStartRendering); }
  // 10.6 on Mali-400: FRAME = `tile_list`, STACK = `stack` in a copy of `frame`, the wait for this PP's soft reset, the registers, START_RENDERING.
  [[nodiscard]] ProcessorStatus start(const PpFrame& frame, uint32_t tile_list, uint32_t stack);
  // The per-PP words of a broadcast job (10.6 Mali-450 step 5): STACK, and FRAME when the DLBU is not used (`tile_list` non-zero).
  void write_own_words(uint32_t tile_list, uint32_t stack);
  // A job written through the broadcast region is about to start on this PP: the fast routine may look at it.
  void job_started() { __atomic_store_n(&failed_status_, 0u, __ATOMIC_RELEASE); }

  // Mali-400 fast routine (14): INT_STATUS zero = not ours; error bits: STATUS kept for the log, INT_MASK = 0, Failed; INT_CLEAR = the status. Any
  // handled interrupt ends this PP's part of the job.
  PpEvent handle_interrupt();
  // Mali-450 merged line (10.6): STATUS first, then INT_STATUS; non-zero is handled as above, zero with RENDERING_ACTIVE is Running, zero and idle Done.
  PpEvent poll_merged();
  uint32_t failed_status() const { return __atomic_load_n(&failed_status_, __ATOMIC_ACQUIRE); }
  uint32_t failed_pp_status() const { return __atomic_load_n(&failed_pp_status_, __ATOMIC_ACQUIRE); }
  uint32_t bus_error_status() { return pp_.read32(reg::kPpBusErrorStatus); }
  uint32_t tile_list_pointer() { return pp_.read32(reg::kPpCurrentRendListAddr); }

  void quiesce();
  bool armed() const { return __atomic_load_n(&armed_, __ATOMIC_ACQUIRE); }

 private:
  PpEvent take(uint32_t interrupt_status, uint32_t status);
  driver::IRegisterSpace& pp_;
  driver::ITimeSource& time_;
  bool soft_reset_pending_ = false;
  bool armed_ = false;
  uint32_t failed_status_ = 0, failed_pp_status_ = 0;
};

}  // namespace hardware::mali_utgard
