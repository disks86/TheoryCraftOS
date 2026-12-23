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

#include "AgxCacheFlush.hpp"

namespace hardware::agx {

void AgxFwCtlMessage::encode(ByteView out) const {
  ByteView m = out.first(channel::kFwCtlMessageBytes);
  m.fill(0);
  for (uint32_t i = 0; i < 8; ++i) m[i] = static_cast<uint8_t>(address >> (8 * i));
  // 8: unk_8 = 0
  for (uint32_t i = 0; i < 4; ++i) m[0xc + i] = static_cast<uint8_t>(slot >> (8 * i));
  m[0x10] = static_cast<uint8_t>(page_count);
  m[0x11] = static_cast<uint8_t>(page_count >> 8);
  m[0x12] = static_cast<uint8_t>(kUnk12);
  m[0x13] = static_cast<uint8_t>(kUnk12 >> 8);
}

Status AgxCacheFlush::flush(uint32_t context, uint64_t vm_root, uint64_t va, uint64_t bytes) {
  if (context >= uat::kContexts || bytes == 0 || ((va | bytes) & (uat::kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  uint32_t slot = AgxHandoff::kFirmwareFlushSlot;
  if (context != 0) {
    // Step 2: only while the firmware runs this VM.
    const Status locked = handoff_.lock(time_);
    if (locked != Status::Ok) [[unlikely]] return locked;
    const bool running = handoff_.cur_slot() == context && ttbs_.ttb0(context) == uat::ttb(vm_root, context);
    handoff_.unlock();
    if (!running) {
      __atomic_fetch_add(&not_needed_, 1, __ATOMIC_RELAXED);
      return Status::Ok;
    }
    slot = context;
  }
  uint64_t pages = bytes >> uat::kPageShift;
  uint64_t at = va;
  while (pages != 0) {
    const uint64_t part = pages < kMaxPages ? pages : kMaxPages;
    const Status status = flush_part(slot, at, part);
    if (status != Status::Ok) [[unlikely]] return status;
    pages -= part;
    at += part << uat::kPageShift;
  }
  return Status::Ok;
}

Status AgxCacheFlush::flush_part(uint32_t slot, uint64_t va, uint64_t pages) {
  kernel::ScopedMutex guard(slot_locks_[slot]);
  // Step 3.
  if (handoff_.flush_state(slot) != kStateIdle) [[unlikely]] return Status::Io;
  handoff_.set_flush(slot, va, pages << uat::kPageShift, kStateRequested);
  // Step 4.
  uint8_t bytes[channel::kFwCtlMessageBytes];
  const ByteView message(bytes, sizeof(bytes));
  AgxFwCtlMessage{va, slot, static_cast<uint16_t>(pages)}.encode(message);
  uint32_t write_index = 0;
  Status status = fwctl_.send(message, &write_index);
  if (status == Status::Ok) status = firmware_.send(fwmsg::kEndpointDoorbell, fwmsg::fwctl());
  if (status == Status::Ok) status = fwctl_.wait_consumed(write_index);
  if (status != Status::Ok) [[unlikely]] return status;   // the slot stays requested: the firmware may still act on it
  __atomic_fetch_add(&flushes_, 1, __ATOMIC_RELAXED);
  // Step 5 (with m1n1's wait while the state is still 1).
  const uint64_t start = time_.now_us();
  uint64_t state = handoff_.flush_state(slot);
  while (state == kStateRequested) {
    if (time_.now_us() - start >= kDoneTimeoutUs) [[unlikely]] return Status::TimedOut;
    time_.delay_us(kDonePollUs);
    state = handoff_.flush_state(slot);
  }
  if (state != kStateDone) [[unlikely]] return Status::Io;
  handoff_.set_flush_state(slot, kStateIdle);
  return Status::Ok;
}

}  // namespace hardware::agx
