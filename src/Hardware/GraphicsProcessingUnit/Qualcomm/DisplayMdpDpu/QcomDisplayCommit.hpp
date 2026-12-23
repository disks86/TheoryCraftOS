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

// Frame commit (docs/Hardware/Qualcomm/DisplayMdpDpu.md section 10): the display has no command queue; a "submission" is the flush of
// the double-buffered registers a frame changed, and for command-mode panels and writeback a start, followed by the completion
// interrupts of 10.1 (video: INTF vsync, then CTL_FLUSH reads 0), 10.2 (command: CTL start, then PINGPONG done) and 10.3 (WB done),
// each within 84 ms.
//
// Interrupts reach a commit through IrqEvents: DpuInterrupts::dispatch() (from the interrupt routine, or from the wait loop itself when
// no interrupt line could be attached) counts every interrupt in a lock-free per-index counter; a wait records the counter before it
// triggers the hardware and returns when the counter moves.
//
// Concurrency: IrqEvents::handler runs in the interrupt routine (atomics only). A CommitPath belongs to one display path; its owner
// serializes its calls (the same lock as the path's register programming). Waits sleep through ITimeSource::delay_us: never call them
// under a spin lock or from the interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCtl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"

namespace hardware::qcom_display {

// Counts of each interrupt index seen by dispatch().
class IrqEvents {
 public:
  static constexpr uint32_t kSlots = 1 + 32 * kIrqRegisterCount;

  // An IrqHandler: `context` is the IrqEvents.
  static void handler(void* context, IrqIndex irq);
  uint32_t count(IrqIndex irq) const;

 private:
  uint32_t counts_[kSlots] = {};
};

enum class CommitError : uint8_t {
  None,
  NotStarted,    // commit before start(), or after stop()
  NoInterrupt,   // the path has no interrupt for a completion it needs (catalog), or the interrupt does not exist on this DPU
  Timeout,       // a completion did not arrive within 84 ms
  FlushStuck,    // video: the vsync came but CTL_FLUSH did not read 0
  DeviceGone,    // the interrupt registers or CTL_FLUSH read all ones (the block lost power)
};

enum class CommitMode : uint8_t { Video, Command, Writeback };

inline constexpr uint32_t kFrameTimeoutUs = 84'000;   // 10.1, 10.2, 10.3
inline constexpr uint32_t kCommitPollUs = 1'000;      // the wait loop's interval (the document gives none; a frame is >= 4 ms)

struct CommitInterrupts {
  IrqIndex vsync = 0;       // video: the INTF vsync interrupt
  IrqIndex ctl_start = 0;   // command: the CTL start interrupt
  IrqIndex done = 0;        // command: the PINGPONG done interrupt; writeback: the WB done interrupt
};

class CommitPath {
 public:
  // `delivered`: an interrupt line is attached and its routine dispatches; false, the waits dispatch themselves (polling).
  CommitPath(DpuInterrupts& irqs, IrqEvents& events, driver::ITimeSource& time, bool delivered, Ctl& ctl, CommitMode mode, const CommitInterrupts& irq)
      : irqs_(irqs), events_(events), time_(time), delivered_(delivered), ctl_(ctl), mode_(mode), irq_(irq) {}

  // Enables the interrupts this mode needs (each cleared before it is enabled). NoInterrupt when one is missing; nothing is left
  // enabled then.
  [[nodiscard]] CommitError start();
  // Disables what start() enabled; a pending command-mode frame is forgotten.
  void stop();
  bool started() const { return started_; }

  // The whole commit of the mode: the CTL's pending flush is written (sub-block flush registers, a store barrier, CTL_FLUSH), then
  //  - video: wait for the vsync, then CTL_FLUSH must read 0;
  //  - command: wait for the previous frame's done if one is still pending, flush, START, wait for the CTL start, then for done;
  //  - writeback: flush, START, wait for WB done.
  [[nodiscard]] CommitError commit();
  // Video mode with a step between the flush and the wait: the first frame of a display path turns the INTF timing engine on there, so
  // that the engine starts with the flushed configuration (the vsync it then raises completes the commit). Other modes ignore the step.
  using AfterFlush = void (*)(void* context);
  [[nodiscard]] CommitError commit(AfterFlush after_flush, void* context);

  // Command mode in two halves, so that the caller can prepare the next frame while one is sent: start_frame() waits for a frame
  // still pending, flushes, writes START and waits for the CTL start interrupt; wait_frame_done() waits for its PINGPONG done.
  [[nodiscard]] CommitError start_frame();
  [[nodiscard]] CommitError wait_frame_done();
  bool frame_pending() const { return pending_; }

 private:
  // Waits until the counter of `irq` differs from `seen`.
  [[nodiscard]] CommitError wait_for(IrqIndex irq, uint32_t seen, uint32_t timeout_us);
  void poll_once();
  [[nodiscard]] CommitError commit_video(AfterFlush after_flush, void* context);
  [[nodiscard]] CommitError commit_writeback();

  DpuInterrupts& irqs_;
  IrqEvents& events_;
  driver::ITimeSource& time_;
  bool delivered_;
  Ctl& ctl_;
  CommitMode mode_;
  CommitInterrupts irq_;
  bool started_ = false;
  bool pending_ = false;     // command mode: a frame was started and its done has not been seen
  uint32_t done_seen_ = 0;   // the done counter when that frame was started
};

}  // namespace hardware::qcom_display
