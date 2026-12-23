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

// Starting, stopping and kicking the three Sandy Bridge engines (docs/Hardware/Intel/Gen6SandyBridge.md sections 7.4, 10.3, 10.7, 15.5
// step 2):
//
//  start (7.4): stop the ring (HEAD = TAIL, CTL, HEAD, TAIL = 0; HEAD must read 0), the status page (base + 0x2080 on every engine) read
//    back, HWSTAM (RCS 0xFFFFFFFE, others 0xFFFFFFFF), the idle check of MI_MODE (logged), the TLB invalidate and sync flush through
//    INSTPM (a flush that never finishes is logged), a posting read of HEAD, RING_START, the page directory (DCLV then DIR_BASE), HEAD
//    retried for up to 50 ms, TAIL with HEAD == TAIL checked, RING_CTL, the 5 ms wait for the valid bit, MI_MODE stop bit cleared, and
//    the queued tail;
//  stop (10.7): MI_MODE stop bit, the idle wait (1 ms spinning, then polling to 100 ms), HEAD == TAIL accepted in place of idle, then the
//    ring registers cleared, retried for up to 20 ms until HEAD reads 0 (15.5 step 2);
//  write_tail (10.3): RCS and BCS write RING_TAIL; VCS wakes the video engine first (intel_mem::IntelMemRingEngine::write_tail, whose
//    sequence is the one of 10.3: PSMI_CTL bit 0, BSD_RNCID = 0, the 1 ms sleep-indicator wait, TAIL read back, PSMI_CTL bit 0 cleared).
//
// Every call holds the render forcewake domain (the only one) for its whole sequence. What the document only logs is reported in
// EngineReport, so a caller can log it; what the document makes fatal returns a status and names the step.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen6 {

// Engine, engine_base() and engine_name() are those of IntelGen6Commands.hpp.

// 7.4's inputs.
struct EngineStart {
  uint32_t ring_size = 16 * 1024;   // a multiple of 4 KiB, 4 KiB to 2 MiB (Linux: 16 KiB)
  uint64_t ring_ggtt = 0;           // GGTT address, page aligned, below 4 GiB
  uint64_t status_page = 0;         // GGTT address of the 4 KiB status page
  uint32_t head = 0;                // the offset to resume from (0 for a new ring), qword aligned
  uint32_t queued_tail = 0;         // step 14: the tail of requests already queued (equal to head when there are none)
  bool ppgtt = false;               // step 8
  uint32_t directory_base = 0;      // RING_PP_DIR_BASE (9.2)
};

// Which step failed (for start and stop), and what the document asks to log.
enum class EngineStep : uint8_t {
  None, Wake, StopRing, StatusPage, SyncFlush, Head, TailCheck, Valid, Idle, ClearRegisters,
};
const char* engine_step_name(EngineStep step);

struct EngineReport {
  EngineStep failed = EngineStep::None;
  bool was_not_idle = false;         // 7.4 step 4: MI_MODE bit 9 was clear
  bool sync_flush_timeout = false;   // 7.4 step 5: INSTPM bit 5 did not clear within 2 ms
  bool stop_timeout = false;         // 10.7 step 3: never idle and HEAD != TAIL
  // 7.4 step 12 on failure (and the last values read otherwise): CTL, HEAD, TAIL, START.
  uint32_t ctl = 0, head = 0, tail = 0, start = 0;
};

class IntelGen6Engines {
 public:
  static constexpr uint32_t kHeadMask = 0x001FFFFC, kTailMask = 0x001FFFF8;
  static constexpr uint32_t kCtlValid = 1u << 0, kCtlSemaphoreWait = 1u << 10, kCtlEventWait = 1u << 11;
  static constexpr uint16_t kMiModeStopRing = 1u << 8, kMiModeIdle = 1u << 9;
  static constexpr uint16_t kInstpmSyncFlush = 1u << 5, kInstpmTlbInvalidate = 1u << 9;
  static constexpr uint32_t kHwstamRender = 0xFFFFFFFEu, kHwstamOther = 0xFFFFFFFFu;
  static constexpr uint64_t kSyncFlushUs = 2'000, kHeadRetryUs = 50'000, kValidUs = 5'000;
  static constexpr uint64_t kIdleSpinUs = 1'000, kIdlePollUs = 100'000, kClearRetryUs = 20'000;
  static constexpr uint64_t kSpinStepUs = 10, kPollStepUs = 1'000;

  explicit IntelGen6Engines(intel_mem::IntelMemUncore& uncore) : uncore_(uncore) {}

  // 7.4. BadArgument for a ring or page the section does not allow (nothing written). On failure `report->failed` names the step:
  // StopRing (HEAD not 0 after the stop, Timeout), Head (HEAD did not take its value in 50 ms, Timeout), TailCheck (HEAD != TAIL, Invalid),
  // Valid (RING_CTL bit 0 never set in 5 ms, Timeout; CTL, HEAD, TAIL and START are in the report). Dead on all-ones, NoWake if forcewake
  // or a FIFO wait failed. The ring is left disabled (CTL = 0) after any failure past step 1.
  [[nodiscard]] intel_mem::MemStatus start(Engine engine, const EngineStart& start, EngineReport* report);
  // 10.7 (with the 15.5 retry). Timeout when the engine never went idle with HEAD != TAIL (the registers are cleared all the same, as the
  // document goes on to the reset) or when HEAD never read 0 after clearing.
  [[nodiscard]] intel_mem::MemStatus stop(Engine engine, EngineReport* report);
  // 10.3: the tail write (masked to bits 20:3). BadArgument for an unaligned or out-of-range tail. On VCS Timeout means the sleep indicator
  // never cleared (the tail was written all the same).
  [[nodiscard]] intel_mem::MemStatus write_tail(Engine engine, uint32_t tail);
  // RING_HEAD bits 20:2.
  [[nodiscard]] intel_mem::MemStatus read_head(Engine engine, uint32_t* head);
  // RING_CTL bits 10 and 11 (15.6): the streamer is parked in a semaphore or event wait.
  [[nodiscard]] intel_mem::MemStatus waiting(Engine engine, bool* semaphore, bool* event);
  // 15.6: ends a semaphore or event wait by writing 1 to the bit (RING_CTL read-modify-write, keeping the ring's size and valid bit).
  // BadArgument unless exactly one of the two bits is asked for.
  [[nodiscard]] intel_mem::MemStatus release_wait(Engine engine, uint32_t bit);

 private:
  [[nodiscard]] intel_mem::MemStatus rd(uint32_t offset, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus wr(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus clear_ring(uint32_t base, uint64_t retry_us, EngineReport* report);

  intel_mem::IntelMemUncore& uncore_;
};

}  // namespace hardware::intel_gen6
