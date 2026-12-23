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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCommit.hpp"

namespace hardware::qcom_display {

void IrqEvents::handler(void* context, IrqIndex irq) {
  IrqEvents* events = static_cast<IrqEvents*>(context);
  if (irq >= kSlots) [[unlikely]] return;
  __atomic_fetch_add(&events->counts_[irq], 1u, __ATOMIC_RELEASE);
}

uint32_t IrqEvents::count(IrqIndex irq) const {
  if (irq >= kSlots) [[unlikely]] return 0;
  return __atomic_load_n(&counts_[irq], __ATOMIC_ACQUIRE);
}

CommitError CommitPath::start() {
  if (started_) return CommitError::None;
  IrqIndex wanted[2] = {0, 0};
  uint32_t count = 0;
  switch (mode_) {
    case CommitMode::Video:
      wanted[count++] = irq_.vsync;
      break;
    case CommitMode::Command:
      wanted[count++] = irq_.ctl_start;
      wanted[count++] = irq_.done;
      break;
    case CommitMode::Writeback:
      wanted[count++] = irq_.done;
      break;
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (wanted[i] == 0 || irqs_.enable(wanted[i]) != IrqStatus::Ok) [[unlikely]] {
      for (uint32_t j = 0; j < i; ++j) (void)irqs_.disable(wanted[j]);
      return CommitError::NoInterrupt;
    }
  }
  started_ = true;
  pending_ = false;
  return CommitError::None;
}

void CommitPath::stop() {
  if (!started_) return;
  const IrqIndex all[3] = {irq_.vsync, irq_.ctl_start, irq_.done};
  const bool used[3] = {mode_ == CommitMode::Video, mode_ == CommitMode::Command, mode_ != CommitMode::Video};
  for (uint32_t i = 0; i < 3; ++i)
    if (used[i]) (void)irqs_.disable(all[i]);
  started_ = false;
  pending_ = false;
}

void CommitPath::poll_once() {
  if (!delivered_) (void)irqs_.dispatch(&IrqEvents::handler, &events_);
}

CommitError CommitPath::wait_for(IrqIndex irq, uint32_t seen, uint32_t timeout_us) {
  const uint64_t begin = time_.now_us();
  for (;;) {
    poll_once();
    if (events_.count(irq) != seen) return CommitError::None;
    if (irqs_.device_gone()) [[unlikely]] return CommitError::DeviceGone;
    if (time_.now_us() - begin >= timeout_us) break;
    time_.delay_us(kCommitPollUs);
  }
  // One last look: the event may have come during the final interval.
  poll_once();
  if (events_.count(irq) != seen) return CommitError::None;
  return CommitError::Timeout;
}

CommitError CommitPath::commit() { return commit(nullptr, nullptr); }

CommitError CommitPath::commit(AfterFlush after_flush, void* context) {
  if (!started_) [[unlikely]] return CommitError::NotStarted;
  switch (mode_) {
    case CommitMode::Video:
      return commit_video(after_flush, context);
    case CommitMode::Writeback:
      return commit_writeback();
    case CommitMode::Command:
      break;
  }
  const CommitError error = start_frame();
  if (error != CommitError::None) [[unlikely]] return error;
  return wait_frame_done();
}

CommitError CommitPath::commit_video(AfterFlush after_flush, void* context) {
  const uint32_t seen = events_.count(irq_.vsync);
  ctl_.trigger_flush();
  if (after_flush) after_flush(context);
  const CommitError error = wait_for(irq_.vsync, seen, kFrameTimeoutUs);
  if (error != CommitError::None) [[unlikely]] return error;
  const uint32_t flush = ctl_.read_flush();
  if (flush == 0xffffffffu) [[unlikely]] return CommitError::DeviceGone;
  if (flush != 0) [[unlikely]] return CommitError::FlushStuck;
  return CommitError::None;
}

CommitError CommitPath::commit_writeback() {
  const uint32_t seen = events_.count(irq_.done);
  ctl_.trigger_flush();
  ctl_.trigger_start();
  return wait_for(irq_.done, seen, kFrameTimeoutUs);
}

CommitError CommitPath::start_frame() {
  if (!started_ || mode_ != CommitMode::Command) [[unlikely]] return CommitError::NotStarted;
  if (pending_) {
    // 10.2 step 5: the previous frame must have been sent before the next start.
    const CommitError previous = wait_frame_done();
    if (previous != CommitError::None) [[unlikely]] return previous;
  }
  const uint32_t start_seen = events_.count(irq_.ctl_start);
  done_seen_ = events_.count(irq_.done);
  ctl_.trigger_flush();
  ctl_.trigger_start();
  pending_ = true;
  const CommitError error = wait_for(irq_.ctl_start, start_seen, kFrameTimeoutUs);
  if (error != CommitError::None) [[unlikely]] {
    pending_ = false;
    return error;
  }
  return CommitError::None;
}

CommitError CommitPath::wait_frame_done() {
  if (!started_ || mode_ != CommitMode::Command) [[unlikely]] return CommitError::NotStarted;
  if (!pending_) return CommitError::None;
  const CommitError error = wait_for(irq_.done, done_seen_, kFrameTimeoutUs);
  pending_ = false;   // done, or given up: a timed-out frame is not waited for again
  return error;
}

}  // namespace hardware::qcom_display
