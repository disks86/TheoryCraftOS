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

// The HFI shared memory of the Adreno GMU (docs/Hardware/Qualcomm/AdrenoGmu.md sections 9.2, 10.1 and 10.2): the 16 KiB `hfi` buffer with the
// queue table and three queues, the message header, and reading and writing messages in the circular queues.
//
// The GMU reads and writes the same memory at any time. Every shared dword is accessed with an atomic load or store (one 32-bit access, never
// torn or merged by the compiler); the indices are published after the message words with a full barrier, as section 10.2 asks, and the
// words are cleaned to memory / invalidated around each access because the GMU does not see the CPU's caches. Indices and sizes read back from
// the shared memory are untrusted: a value the GMU (or a fault) left out of range is reported as corruption, never followed.
//
// One queue object belongs to one GMU. It is not locked: the HFI channel (the owner) serializes the command queue writers and the response
// queue reader.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

enum class HfiVersion : uint8_t { V1, V2 };

// The header dword (section 10.1).
struct HfiHeader {
  static constexpr uint32_t kTypeCommand = 0, kTypeAck = 1, kTypeAckV1 = 2;
  static constexpr uint32_t make(uint32_t id, uint32_t dwords, uint32_t type, uint32_t sequence) {
    return (id & 0xff) | ((dwords & 0xff) << 8) | ((type & 0xf) << 16) | ((sequence & 0xfff) << 20);
  }
  static constexpr uint32_t id(uint32_t header) { return header & 0xff; }
  static constexpr uint32_t dwords(uint32_t header) { return (header >> 8) & 0xff; }
  static constexpr uint32_t type(uint32_t header) { return (header >> 16) & 0xf; }
  static constexpr uint32_t sequence(uint32_t header) { return header >> 20; }
  // The sequence number of the next command: (counter + 1) % 0xfff; the counter then takes that value.
  static constexpr uint32_t next_sequence(uint32_t counter) { return (counter + 1) % 0xfff; }
};

class AdrenoGmuHfiQueues {
 public:
  static constexpr uint32_t kBufferBytes = 16 * 1024;
  static constexpr uint32_t kQueueCount = 3;
  static constexpr uint32_t kQueueDwords = 1024;
  static constexpr uint32_t kTableHeaderDwords = 6, kQueueHeaderDwords = 12;
  static constexpr uint32_t kTableSizeField = 168;   // Linux's value (bytes of the header and three queue headers); KGSL writes 210 (section 9.2)
  static constexpr uint32_t kPadding = 0xfafafafa;
  enum Queue : uint32_t { kCommand = 0, kResponse = 1, kDebug = 2 };
  // Queue-header dwords (section 9.2).
  enum HeaderField : uint32_t { kStatus = 0, kAddress = 1, kType = 2, kSize = 3, kMessageSize = 4, kDropped = 5, kRxWatermark = 6, kTxWatermark = 7,
                                kRxRequest = 8, kTxRequest = 9, kReadIndex = 10, kWriteIndex = 11 };

  enum class Status : uint8_t {
    Ok,
    Empty,      // nothing to read (read == write)
    Full,       // not enough room: the message was dropped and the queue's dropped count went up
    TooLarge,   // the message is longer than the header can say (255 dwords) or than `out`
    Corrupt,    // an index or a message size in the shared memory is impossible
    NotReady,   // init() was not called
  };

  AdrenoGmuHfiQueues() = default;

  // Lays out the table and the three queue headers in `memory` (the host view of the `hfi` buffer, at least 16 KiB, 4-byte aligned) whose GMU
  // address is `gmu_address`. Queue ids are 0, 1, 2 (HFI v2) or 0, 4, 5 (legacy).
  [[nodiscard]] bool init(ByteView memory, uint32_t gmu_address, HfiVersion version);
  bool ready() const { return !memory_.empty(); }
  HfiVersion version() const { return version_; }
  uint32_t gmu_address() const { return gmu_address_; }
  uint32_t queue_id(Queue queue) const;

  // Writes one message (the header first). HFI v2 pads with 0xfafafafa up to a multiple of 4 dwords.
  [[nodiscard]] Status write(Queue queue, ArrayView<const uint32_t> message);
  // Reads one message into `out`; `*dwords` gets its length. An empty queue sets its rx request field to 1 (section 10.2).
  [[nodiscard]] Status read(Queue queue, ArrayView<uint32_t> out, uint32_t* dwords);
  // Both indices of every queue back to 0 (GMU stop: slumber or forced off).
  void reset_indices();

  // A header field of a queue, as the shared memory holds it now (tests, diagnostics).
  uint32_t field(Queue queue, HeaderField field) const;
  uint32_t table_word(uint32_t index) const;

 private:
  uint32_t header_offset(Queue queue) const { return (kTableHeaderDwords + queue * kQueueHeaderDwords) * 4; }
  uint32_t data_offset(Queue queue) const { return 0x1000 * (queue + 1); }
  uint32_t load(uint32_t byte_offset) const;
  void store(uint32_t byte_offset, uint32_t value);
  void set_field(Queue queue, HeaderField field, uint32_t value) { store(header_offset(queue) + field * 4, value); }
  void clean(uint32_t byte_offset, uint32_t bytes) const;
  void invalidate(uint32_t byte_offset, uint32_t bytes) const;

  ByteView memory_;
  uint32_t gmu_address_ = 0;
  HfiVersion version_ = HfiVersion::V2;
};

}  // namespace hardware::adreno_gmu
