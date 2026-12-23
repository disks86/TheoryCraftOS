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

// The host-to-GSP command queue and the GSP-to-host message queue (docs/Hardware/Nvidia/GspRm.md sections 6, 10.1 to 10.4): one DMA
// allocation holding a PTE array and two rings of 63 4-KiB entries, each ring with a header page written by its producer. An RPC travels as
// one or more queue elements (element header, RPC header, payload); one larger than an element continues in CONTINUATION_RECORD elements.
//
// Threading: the queue itself is not synchronized. The command side has one producer (the RPC engine serialises senders with a mutex), the
// message side one consumer (the RPC engine holds its drain lock); both may be called from different threads as long as each side keeps its
// own lock. Neither side is used from an interrupt routine: send and receive wait through ITimeSource.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLibos.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_gsp {

inline constexpr uint64_t kGspQueueBytes = 0x40000;
inline constexpr uint32_t kGspQueueEntryBytes = 4096;
inline constexpr uint32_t kGspQueueEntries = 63;                     // (size - 4096) / 4096
inline constexpr uint64_t kGspCommandQueueOffset = 0x1000;
inline constexpr uint64_t kGspStatusQueueOffset = 0x41000;
inline constexpr uint64_t kGspSharedBytes = kGspStatusQueueOffset + kGspQueueBytes;   // 129 pages
inline constexpr uint32_t kGspElementHeaderBytes = 0x30;
inline constexpr uint32_t kGspRpcHeaderBytes = 0x20;
inline constexpr uint32_t kGspMaxElementEntries = 16;
inline constexpr uint32_t kGspMaxRpcBytes = kGspMaxElementEntries * kGspQueueEntryBytes - kGspElementHeaderBytes;   // 65488: RPC header + payload
inline constexpr uint32_t kGspRpcHeaderVersion = 0x03000000;
inline constexpr uint32_t kGspRpcSignature = 0x43505256;   // "VRPC"

// Queue-header offsets in page 0 of a queue (10.1).
inline constexpr uint32_t kQueueHeaderSize = 0x04, kQueueHeaderMsgSize = 0x08, kQueueHeaderMsgCount = 0x0c, kQueueHeaderWritePtr = 0x10,
                          kQueueHeaderFlags = 0x14, kQueueHeaderRxHdrOff = 0x18, kQueueHeaderEntryOff = 0x1c, kQueueHeaderReadPtr = 0x20;

enum class NvGspQueueStatus : uint8_t {
  Ok,
  Empty,          // receive: nothing queued
  Timeout,        // send: no space in time; receive: a started message did not complete in time
  Corrupt,        // the other side broke the format (pointer out of range, bad header, bad continuation)
  OutOfMemory,
  TooLarge,       // send: more payload than the queue can ever take in one RPC
};
[[nodiscard]] const char* nv_gsp_queue_status_name(NvGspQueueStatus status);

// The fields of an RPC header (rpc_message_header_v03_00) a caller looks at.
struct NvGspRpcHeader {
  uint32_t function = 0;
  uint32_t length = 0;       // RPC header + payload
  uint32_t result = 0;       // rpc_result: transport-level status, 0 success
  uint32_t result_private = 0;
  uint32_t sequence = 0;
};
// The header at the start of a received message, false when the message is shorter than a header.
[[nodiscard]] bool nv_gsp_read_rpc_header(ConstByteView message, NvGspRpcHeader* out);

// The element checksum: the XOR of all u64 words of the element (checksum field 0), folded to 32 bits (high half XOR low half). `element`
// is a whole number of u64 words.
[[nodiscard]] uint32_t nv_gsp_element_checksum(ConstByteView element);

class NvGspQueue {
 public:
  static constexpr uint64_t kSendTimeoutUs = 1'000'000;   // nouveau: a million retries with short sleeps
  static constexpr uint64_t kPollIntervalUs = 10;

  explicit NvGspQueue(allocators::IAllocator& allocator) : allocator_(allocator), send_element_(allocator), receive_element_(allocator) {}

  // Allocates the shared memory, writes the PTE array and initialises the command-queue header (the host's side only: GSP initialises the
  // message queue). `continuation_function` is CONTINUATION_RECORD of the bound version. False when memory runs out; nothing stays allocated.
  [[nodiscard]] bool allocate(uint32_t continuation_function);
  void release();
  bool allocated() const { return shared_.valid(); }

  NvGspQueueGeometry geometry() const;
  // The whole shared memory as the CPU sees it (tests and the fake GSP use it).
  ByteView shared() const { return shared_.view(); }

  // Sends one RPC: header and `payload`, split into a first element and CONTINUATION_RECORD elements when it does not fit one element.
  // Rings the doorbell after each element.
  [[nodiscard]] NvGspQueueStatus send(uint32_t function, uint32_t sequence, ConstByteView payload, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

  // True when GSP has written an element the host has not read.
  [[nodiscard]] bool message_pending() const;
  // Takes the next complete message (RPC header, then the whole payload with continuations appended; the header's length is the full
  // length) into `out`. Empty when nothing is queued; once an element has started, waits up to `timeout_us` for its entries and for its
  // continuations.
  [[nodiscard]] NvGspQueueStatus receive(ByteBuffer& out, driver::ITimeSource& time, uint64_t timeout_us);

  // Elements whose checksum did not match (counted, not dropped: see the status file).
  uint64_t checksum_mismatches() const { return checksum_mismatches_; }
  uint32_t elements_sent() const { return element_sequence_; }

 private:
  ByteView command_queue() const { return shared_.view().subview(kGspCommandQueueOffset, kGspQueueBytes); }
  ByteView status_queue() const { return shared_.view().subview(kGspStatusQueueOffset, kGspQueueBytes); }
  NvGspQueueStatus send_element(uint32_t function, uint32_t sequence, ConstByteView chunk, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  // Reads the next element into receive_element_ (its used part), advancing the read pointer. Empty / Ok / Timeout / Corrupt.
  NvGspQueueStatus read_element(driver::ITimeSource& time, uint64_t timeout_us, bool started, uint32_t* rpc_bytes);
  bool status_header_valid() const;

  allocators::IAllocator& allocator_;
  driver::DmaBuffer shared_;
  ByteBuffer send_element_;         // one element (up to 64 KiB) being built: command side only
  ByteBuffer receive_element_;      // one element copied out of the message queue: message side only
  uint32_t continuation_function_ = 0;
  uint32_t element_sequence_ = 0;   // seqNum: the command queue's running counter
  uint64_t checksum_mismatches_ = 0;
};

}  // namespace hardware::nv_gsp
