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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

void VmwSvgaFences::start(const VmwSvgaDeviceInfo& info, uint32_t device_fence, IVmwSvgaCommandSink* sink) {
  kernel::ScopedMutex emit_guard(emit_mutex_);
  sink_ = sink;
  sequence_ = device_fence;
  __atomic_store_n(&last_read_, device_fence, __ATOMIC_RELEASE);
  {
    kernel::ScopedMutex guard(ring_mutex_);
    head_ = 0;
    count_ = 0;
  }
  const uint32_t fifo_capabilities = fifo_ ? fifo_->capabilities() : 0;
  emit_commands_ = sink != nullptr && info.fences(fifo_capabilities);
  goal_flag_ = 0;
  if (emit_commands_ && irq_.supported()) {
    if (info.personality == Personality::Svga2 && fifo_ && fifo_->has_register(reg::kFifoFenceGoal)) goal_flag_ = reg::kIrqflagFenceGoal;
    if (info.personality == Personality::Svga3 && info.has2(reg::kCap2ExtraRegs)) goal_flag_ = reg::kIrqflagRegFenceGoal;
  }
  __atomic_store_n(&goal_taken_, false, __ATOMIC_RELEASE);
  started_ = true;
}

void VmwSvgaFences::stop() {
  {
    kernel::ScopedMutex emit_guard(emit_mutex_);
    started_ = false;
  }
  // Every outstanding fence fails, in order (signal() of a number marks only that one as failed).
  for (;;) {
    uint64_t number = 0;
    {
      kernel::ScopedMutex guard(ring_mutex_);
      if (count_ == 0) break;
      number = ring_[head_].number;
      head_ = (head_ + 1) % kOutstanding;
      --count_;
    }
    timeline_.signal(number, true);
  }
}

uint32_t VmwSvgaFences::outstanding() const {
  kernel::ScopedMutex guard(ring_mutex_);
  return count_;
}

uint32_t VmwSvgaFences::read_device() { return read_device_fence(registers_, fifo_); }

void VmwSvgaFences::update() {
  const uint32_t last = read_device();
  __atomic_store_n(&last_read_, last, __ATOMIC_RELEASE);
  uint64_t signal_to = 0;
  {
    kernel::ScopedMutex guard(ring_mutex_);
    while (count_ != 0 && fence_sequence_passed(last, ring_[head_].sequence)) {
      signal_to = ring_[head_].number;
      head_ = (head_ + 1) % kOutstanding;
      --count_;
    }
  }
  if (signal_to != 0) timeline_.signal(signal_to);
}

FenceEmitStatus VmwSvgaFences::emit(uint64_t* fence) {
  kernel::ScopedMutex emit_guard(emit_mutex_);
  if (!started_) [[unlikely]] return FenceEmitStatus::NotStarted;
  // Room in the ring: the oldest fence must pass first (it keeps the outstanding count far below 2^24).
  for (;;) {
    uint64_t oldest = 0;
    {
      kernel::ScopedMutex guard(ring_mutex_);
      if (count_ < kOutstanding) break;
      oldest = ring_[head_].number;
    }
    if (wait_impl(oldest, kDefaultWaitUs, true) == driver::FenceStatus::TimedOut) [[unlikely]] return FenceEmitStatus::Busy;
  }
  const uint32_t sequence = next_sequence(sequence_);
  if (emit_commands_) {
    uint8_t words[8];
    ByteWriter writer{ByteView(words, sizeof(words))};
    writer.le32(cmd::kFence);
    writer.le32(sequence);
    if (!sink_->submit_commands(ConstByteView(words, sizeof(words)))) [[unlikely]] return FenceEmitStatus::SinkFailed;
  }
  // The number is created only once the command is in the stream: a fence that was never written is never waited for.
  sequence_ = sequence;
  const uint64_t number = timeline_.create();
  {
    kernel::ScopedMutex guard(ring_mutex_);
    ring_[(head_ + count_) % kOutstanding] = Pending{number, sequence};
    ++count_;
  }
  *fence = number;
  return FenceEmitStatus::Ok;
}

bool VmwSvgaFences::try_take_goal() { return !__atomic_exchange_n(&goal_taken_, true, __ATOMIC_ACQ_REL); }

driver::FenceStatus VmwSvgaFences::wait_idle_fallback(uint64_t fence, uint64_t timeout_us, bool emit_lock_held) {
  // Svga.md 10.4: no fence command exists. Everything emitted before the snapshot is done once the device is idle; the counter is then written into
  // SVGA_FIFO_FENCE by the guest, as Linux does.
  uint32_t snapshot;
  if (emit_lock_held) {
    snapshot = sequence_;
  } else {
    kernel::ScopedMutex emit_guard(emit_mutex_);
    snapshot = sequence_;
  }
  if (!wait_device_idle(registers_, time_, timeout_us)) [[unlikely]] return timeline_.finished(fence) ? timeline_.wait(fence, 0) : driver::FenceStatus::TimedOut;
  if (fifo_ && fifo_->store_fence(snapshot)) {
    update();
  } else {
    uint64_t signal_to = 0;
    {
      kernel::ScopedMutex guard(ring_mutex_);
      while (count_ != 0 && fence_sequence_passed(snapshot, ring_[head_].sequence)) {
        signal_to = ring_[head_].number;
        head_ = (head_ + 1) % kOutstanding;
        --count_;
      }
    }
    if (signal_to != 0) timeline_.signal(signal_to);
  }
  return timeline_.finished(fence) ? timeline_.wait(fence, 0) : driver::FenceStatus::TimedOut;
}

driver::FenceStatus VmwSvgaFences::wait(uint64_t fence, uint64_t timeout_us) { return wait_impl(fence, timeout_us, false); }

driver::FenceStatus VmwSvgaFences::wait_impl(uint64_t fence, uint64_t timeout_us, bool emit_lock_held) {
  if (fence == 0 || fence > timeline_.last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
  if (!emit_commands_) return wait_idle_fallback(fence, timeout_us, emit_lock_held);

  // The sequence of this fence (for the goal); absent when it was signalled meanwhile.
  uint32_t sequence = 0;
  bool outstanding = false;
  {
    kernel::ScopedMutex guard(ring_mutex_);
    for (uint32_t i = 0; i < count_; ++i) {
      const Pending& p = ring_[(head_ + i) % kOutstanding];
      if (p.number == fence) {
        sequence = p.sequence;
        outstanding = true;
        break;
      }
    }
  }
  if (!outstanding) {
    update();
    return timeline_.finished(fence) ? timeline_.wait(fence, 0) : driver::FenceStatus::Failed;
  }

  uint32_t flag = 0;
  bool goal = false;
  if (goal_flag_ != 0 && irq_.delivered() && try_take_goal()) {
    goal = true;
    flag = goal_flag_;
    if (goal_flag_ == reg::kIrqflagFenceGoal) {
      if (!fifo_->store_fence_goal(sequence)) [[unlikely]] {
        goal = false;
        flag = reg::kIrqflagAnyFence;
        __atomic_store_n(&goal_taken_, false, __ATOMIC_RELEASE);
      }
    } else {
      registers_.write(reg::kRegFenceGoal, sequence);
    }
  } else {
    flag = reg::kIrqflagAnyFence;
  }
  irq_.enable(flag);   // (acknowledges the flag first: "clear any pending flag")
  auto passed = [&] {
    if (!emit_lock_held && __atomic_exchange_n(&lost_, false, __ATOMIC_ACQ_REL)) {
      uint64_t replacement = 0;
      if (emit(&replacement) == FenceEmitStatus::Ok) __atomic_add_fetch(&replacements_, 1u, __ATOMIC_ACQ_REL);
    }
    update();
    return timeline_.finished(fence);
  };
  bool done = passed();
  if (!done) {
    if (fifo_ && fifo_->configured()) fifo_->ping(reg::kSyncGeneric);   // the doorbell (SVGA3: submission woke the device already)
    done = irq_.wait_until(passed, timeout_us);
  }
  irq_.disable(flag);
  if (goal) __atomic_store_n(&goal_taken_, false, __ATOMIC_RELEASE);
  return done ? timeline_.wait(fence, 0) : driver::FenceStatus::TimedOut;
}

}  // namespace hardware::vmw_svga
