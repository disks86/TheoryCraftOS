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

// The parts every Run command shares (Agx.md 10.10 to 10.12, 10.16; Agx.Firmware.md 2 and 13): the event information a command completes
// with, JobMeta, EncoderParams, the timestamp pointers, the user's helper program and timestamp objects, and the G14X register list.
//
// Not thread-safe: used while one command is being built.
#pragma once
#include <stdint.h>
#include "AgxEvent.hpp"
#include "AgxFirmwareStruct.hpp"
#include "AgxStatus.hpp"

namespace hardware::agx {

struct AgxReservation;

namespace job {
// Command tags (10.10).
inline constexpr uint32_t kTagRunVertex = 0, kTagRunFragment = 1, kTagRunBlitter = 2, kTagRunCompute = 3, kTagBarrier = 4, kTagInitBuffer = 6;
inline constexpr uint32_t kUnkMask = 0xFFFFFFFFu;   // EncoderParams unk_mask
inline constexpr uint32_t kMaxRegisters = 128;      // a RegisterArray's entries (10.16)
inline constexpr uint32_t kRegisterBytes = 12;
}  // namespace job

// Where a command's completion goes (10.12, the reference's QueueEventInfo): the work queue's event slot, the value before the command (it
// completes with value + 0x100), both stamps' addresses, the command's sequence number on its work queue, and the work queue's QueueInfo.
struct AgxEventInfo {
  uint32_t slot = event::kNoSlot;
  uint32_t value = 0;
  uint64_t stamp_gpu = 0, fw_stamp_gpu = 0;
  uint64_t event_seq = 0;
  uint64_t queue_info_gpu = 0;
  uint32_t completion() const { return event::next_value(value); }
};
// The event information of command `index` of a reservation on the work queue whose QueueInfo is `queue_info_gpu`.
AgxEventInfo agx_event_info(const AgxReservation& reservation, uint32_t index, uint64_t queue_info_gpu);

// drm_asahi_helper_program (17.4): the USC address with bit 0 = present, the configuration (bit 16: the preamble uses scratch), the data.
struct AgxHelperProgram {
  uint32_t binary = 0;
  uint32_t cfg = 0;
  uint64_t data = 0;
};

// The firmware addresses of a command's user timestamp objects (17.3 GEM_BIND_OBJECT; 0 when the command names none).
struct AgxUserTimestamps {
  uint64_t start = 0, end = 0;
  bool any() const { return (start | end) != 0; }
};

// JobMeta (Agx.Firmware.md 2.1, 13.3 to 13.5): stamps, completion value and slot, flush_stamps, uuid, event_seq (low 32 bits).
void agx_write_job_meta(AgxFwView& meta, const AgxEventInfo& event, bool flush_stamps, uint32_t uuid);
// EncoderParams (2.2): the sampler heap, its count and count + 1, unk_mask 0xffff_ffff.
void agx_write_encoder_params(AgxFwView& params, uint64_t sampler_heap, uint32_t sampler_count);
// TimestampPointers (2.7).
void agx_write_timestamp_pointers(AgxFwView& pointers, uint64_t start, uint64_t end);

// The G14X register list (10.16; Agx.Firmware.md 2.6, 14): up to 128 {number u32, value u64} entries, then the list's own address, the
// entry count and the length in bytes.
class AgxRegisterList {
 public:
  // One entry. Past 128 the list fails.
  void add(uint32_t number, uint64_t value) {
    if (count_ >= job::kMaxRegisters) [[unlikely]] {
      failed_ = true;
      return;
    }
    entries_[count_++] = Entry{number, value};
  }
  bool ok() const { return !failed_; }
  uint32_t count() const { return count_; }
  uint32_t number(uint32_t i) const { return i < count_ ? entries_[i].number : 0; }
  uint64_t value(uint32_t i) const { return i < count_ ? entries_[i].value : 0; }
  // Writes the RegisterArray `array` that lies at firmware address `array_gpu`. Invalid for a failed list or a failed write.
  [[nodiscard]] Status write(AgxFwView& array, uint64_t array_gpu) const;

 private:
  struct Entry {
    uint32_t number;
    uint64_t value;
  };
  Entry entries_[job::kMaxRegisters] = {};
  uint32_t count_ = 0;
  bool failed_ = false;
};

}  // namespace hardware::agx
