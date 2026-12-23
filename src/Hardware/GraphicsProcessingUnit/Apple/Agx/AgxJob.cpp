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

#include "AgxJob.hpp"
#include "AgxWorkQueue.hpp"

namespace hardware::agx {

namespace J = fw::job;

AgxEventInfo agx_event_info(const AgxReservation& reservation, uint32_t index, uint64_t queue_info_gpu) {
  AgxEventInfo info;
  info.slot = reservation.slot;
  info.value = reservation.base + event::kValueStep * index;   // the value before command `index`; it completes with reservation.value(index)
  info.stamp_gpu = reservation.stamp_gpu;
  info.fw_stamp_gpu = reservation.fw_stamp_gpu;
  info.event_seq = reservation.event_seq + index;
  info.queue_info_gpu = queue_info_gpu;
  return info;
}

void agx_write_job_meta(AgxFwView& meta, const AgxEventInfo& event, bool flush_stamps, uint32_t uuid) {
  meta.set(J::JobMeta::unk_0, 0);
  meta.set(J::JobMeta::unk_2, 0);
  meta.set(J::JobMeta::no_preemption, 0);
  meta.set(J::JobMeta::stamp, event.stamp_gpu);
  meta.set(J::JobMeta::fw_stamp, event.fw_stamp_gpu);
  meta.set(J::JobMeta::stamp_value, event.completion());
  meta.set(J::JobMeta::stamp_slot, event.slot);
  meta.set(J::JobMeta::evctl_index, 0);
  meta.set(J::JobMeta::flush_stamps, flush_stamps ? 1 : 0);
  meta.set(J::JobMeta::uuid, uuid);
  meta.set(J::JobMeta::event_seq, event.event_seq & 0xFFFFFFFFull);
}

void agx_write_encoder_params(AgxFwView& params, uint64_t sampler_heap, uint32_t sampler_count) {
  params.set(J::EncoderParams::unk_8, 0);
  params.set(J::EncoderParams::sync_grow, 0);
  params.set(J::EncoderParams::unk_10, 0);
  params.set(J::EncoderParams::encoder_id, 0);
  params.set(J::EncoderParams::unk_18, 0);
  params.set(J::EncoderParams::unk_mask, job::kUnkMask);
  params.set(J::EncoderParams::sampler_array, sampler_heap);
  params.set(J::EncoderParams::sampler_count, sampler_count);
  params.set(J::EncoderParams::sampler_max, uint64_t{sampler_count} + 1);
}

void agx_write_timestamp_pointers(AgxFwView& pointers, uint64_t start, uint64_t end) {
  pointers.set(J::TimestampPointers::start_addr, start);
  pointers.set(J::TimestampPointers::end_addr, end);
}

Status AgxRegisterList::write(AgxFwView& array, uint64_t array_gpu) const {
  if (failed_) [[unlikely]] return Status::Invalid;
  for (uint32_t i = 0; i < count_; ++i) {
    AgxFwView entry = array.sub<J::Register>(J::RegisterArray::registers, i);
    entry.set(J::Register::number, entries_[i].number);
    entry.set(J::Register::value, entries_[i].value);
    array.absorb(entry);
  }
  // The list's own address: the `registers` field, at the start of the structure.
  array.set(J::RegisterArray::addr, array_gpu + array.offset_of(J::RegisterArray::registers));
  array.set(J::RegisterArray::count, count_);
  array.set(J::RegisterArray::length, job::kRegisterBytes * count_);
  array.set(J::RegisterArray::unk_pad, 0);
  return array.ok() ? Status::Ok : Status::Invalid;
}

}  // namespace hardware::agx
