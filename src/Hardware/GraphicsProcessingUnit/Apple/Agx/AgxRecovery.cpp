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

#include "AgxRecovery.hpp"
#include "AgxBarriers.hpp"

namespace hardware::agx {

namespace {
namespace I = fw::initdata;
}  // namespace

Status AgxEventHandler::handle(const AgxEventMessage& message, IAgxCompletionSink& sink) {
  if (refused()) [[unlikely]] return Status::NoDevice;
  switch (message.kind) {
    case AgxEventKind::Flag:
      ++counters_.flags;
      router_.flagged(message.masks, sink);
      return Status::Ok;
    case AgxEventKind::Fault: {
      ++counters_.faults;
      last_fault_ = host_.read_fault();
      fail_pending(last_fault_.faulted ? Status::Io : Status::NoData, -1, false, sink);
      return resume();
    }
    case AgxEventKind::Timeout: {
      ++counters_.timeouts;
      last_fault_ = host_.read_fault();
      fail_pending(last_fault_.faulted ? Status::Io : Status::TimedOut, message.timeout_slot, true, sink);
      return resume();
    }
    case AgxEventKind::GrowTvb: {
      ++counters_.grows;
      last_grow_ = manager_ != nullptr ? manager_->grow(message.buffer_slot) : Status::NotFound;
      counters_.grow_failures += last_grow_ != Status::Ok;
      AgxFwView flags = host_.fw_status().sub<I::FwStatusFlags>(I::FwStatus::flags);
      const uint64_t halt_count = flags.load64(I::FwStatusFlags::halt_count);
      if (!flags.ok()) [[unlikely]] return Status::Invalid;
      uint8_t bytes[0x40];
      const ByteView ack(bytes, encoder_.message_bytes());
      Status status = encoder_.grow_tvb_ack(ack, message.buffer_slot, message.vm_slot, message.counter, halt_count);
      if (status == Status::Ok) status = host_.device_control(ack);
      return status;
    }
    case AgxEventKind::ChannelError: {
      ++counters_.channel_errors;
      // The owner is looked up first: failing its last commands releases the slot from the queue, and the channel still needs recovering.
      // The QueueInfo address is copied out under the routing lock, so the queue may be released meanwhile.
      const uint64_t queue_info = router_.queue_info_of(message.slot);
      router_.fail_slot(message.slot, message.value, Status::Io, sink);
      if (queue_info == 0) [[unlikely]] return Status::NotFound;   // no queue owns the slot: nothing to recover
      uint8_t bytes[0x40];
      const ByteView recover(bytes, encoder_.message_bytes());
      Status status = encoder_.recover_channel(recover, message.pipe_type, queue_info, message.value);
      if (status == Status::Ok) status = host_.device_control(recover);
      return status;
    }
    case AgxEventKind::Unknown:
    case AgxEventKind::Malformed:
      break;
  }
  return Status::Invalid;
}

void AgxEventHandler::fail_pending(Status error, int32_t culprit, bool timeout, IAgxCompletionSink& sink) {
  AgxFwView globals = host_.globals();
  for (uint32_t i = 0; i < recovery::kPendingStamps; ++i) {
    AgxFwView entry = globals.sub<I::PendingStamp>(I::Globals::pending_stamps, i);
    const uint32_t info = entry.load32(I::PendingStamp::info);
    if (!entry.ok()) [[unlikely]] return;
    if ((info & 1) == 0) continue;
    const uint32_t wait_value = entry.load32(I::PendingStamp::wait_value);
    const PendingStampInfo decoded = decode_pending_stamp_info(layout_, info);
    const bool culprit_slot = culprit >= 0 && decoded.slot == static_cast<uint32_t>(culprit);
    router_.fail_slot(decoded.slot, wait_value, timeout && !culprit_slot ? Status::Canceled : error, sink);
    entry.store32(I::PendingStamp::info, 0);
    entry.store32(I::PendingStamp::wait_value, 0);
    ++counters_.pending_entries;
  }
}

Status AgxEventHandler::resume() {
  AgxFwView flags = host_.fw_status().sub<I::FwStatusFlags>(I::FwStatus::flags);
  uint32_t halted = flags.load32(I::FwStatusFlags::halted);
  if (!flags.ok()) [[unlikely]] return Status::Invalid;
  const uint64_t start = time_.now_us();
  while (halted == 0 && time_.now_us() - start < recovery::kHaltPollUs) {
    halted = flags.load32(I::FwStatusFlags::halted);   // no sleep: the firmware halts within microseconds
  }
  if (halted == 0) [[unlikely]] {
    ++counters_.never_halted;
    return Status::TimedOut;
  }
  flags.store32(I::FwStatusFlags::halted, 0);
  full_barrier();   // sequentially consistent: halted is cleared before resume is seen
  flags.store32(I::FwStatusFlags::resume, 1);
  full_barrier();
  ++counters_.recovered;
  return Status::Ok;
}

void AgxEventHandler::crashed(IAgxCompletionSink& sink) {
  __atomic_store_n(&crashed_, true, __ATOMIC_RELEASE);
  router_.fail_all(Status::NoDevice, sink);
}

}  // namespace hardware::agx
