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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspQueueStatus;
namespace El = r535::GSP_MSG_QUEUE_ELEMENT;
namespace Rh = r535::rpc_message_header_v03_00;
static_assert(El::kRpc == kGspElementHeaderBytes && Rh::kBytes == kGspRpcHeaderBytes);

constexpr uint64_t kElementBytes = uint64_t{kGspMaxElementEntries} * kGspQueueEntryBytes;
constexpr uint32_t kMaxChunk = kGspMaxRpcBytes - kGspRpcHeaderBytes;   // payload bytes one element carries

// Entries an element of `rpc_bytes` (RPC header + payload) occupies.
uint32_t entries_for(uint32_t rpc_bytes) { return static_cast<uint32_t>(align_up(uint64_t{kGspElementHeaderBytes} + rpc_bytes, kGspQueueEntryBytes) / kGspQueueEntryBytes); }

// Copies `bytes` (whole entries) into a ring starting at entry `first`, wrapping from entry 62 to entry 0; entry n is at offset 4096 (n + 1).
void copy_into_ring(ByteView queue, uint32_t first, ConstByteView bytes) {
  const uint32_t entries = static_cast<uint32_t>(bytes.size() / kGspQueueEntryBytes);
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t entry = (first + i) % kGspQueueEntries;
    const ByteView target = queue.subview(uint64_t{entry + 1} * kGspQueueEntryBytes, kGspQueueEntryBytes);
    (void)target.copy_from(bytes.subview(uint64_t{i} * kGspQueueEntryBytes, kGspQueueEntryBytes));
    driver::dma_clean(target);
  }
}

void copy_from_ring(ByteView queue, uint32_t first, uint32_t entries, ByteView out) {
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t entry = (first + i) % kGspQueueEntries;
    const ByteView source = queue.subview(uint64_t{entry + 1} * kGspQueueEntryBytes, kGspQueueEntryBytes);
    driver::dma_invalidate(source);
    (void)out.subview(uint64_t{i} * kGspQueueEntryBytes, kGspQueueEntryBytes).copy_from(ConstByteView(source));
  }
}

}  // namespace

const char* nv_gsp_queue_status_name(NvGspQueueStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Empty: return "empty";
    case S::Timeout: return "timeout";
    case S::Corrupt: return "corrupt";
    case S::OutOfMemory: return "out of memory";
    case S::TooLarge: return "too large";
  }
  return "unknown";
}

bool nv_gsp_read_rpc_header(ConstByteView message, NvGspRpcHeader* out) {
  if (message.size() < kGspRpcHeaderBytes) [[unlikely]] return false;
  out->length = get32(message, Rh::kLength);
  out->function = get32(message, Rh::kFunction);
  out->result = get32(message, Rh::kRpcResult);
  out->result_private = get32(message, Rh::kRpcResultPrivate);
  out->sequence = get32(message, Rh::kSequence);
  return true;
}

uint32_t nv_gsp_element_checksum(ConstByteView element) {
  uint64_t sum = 0;
  for (uint64_t offset = 0; offset + 8 <= element.size(); offset += 8) sum ^= get64(element, offset);
  return static_cast<uint32_t>(sum >> 32) ^ static_cast<uint32_t>(sum);
}

bool NvGspQueue::allocate(uint32_t continuation_function) {
  release();
  if (!shared_.allocate(allocator_, kGspSharedBytes, kGspQueueEntryBytes) || !send_element_.put_zeros(kElementBytes) ||
      !receive_element_.put_zeros(kElementBytes)) [[unlikely]] {
    release();
    return false;
  }
  continuation_function_ = continuation_function;
  const ByteView memory = shared_.view();
  // The PTE array: the bus address of every page of the allocation, its own page included.
  for (uint64_t page = 0; page < kGspSharedBytes / 4096; ++page) put64(memory, page * 8, shared_.bus() + page * 4096);
  // The host's transmit header in command-queue page 0, followed by its receive header (the host's read pointer of the message queue).
  const ByteView command = command_queue();
  put32(command, 0x00, 0);   // version
  put32(command, kQueueHeaderSize, static_cast<uint32_t>(kGspQueueBytes));
  put32(command, kQueueHeaderMsgSize, kGspQueueEntryBytes);
  put32(command, kQueueHeaderMsgCount, kGspQueueEntries);
  put32(command, kQueueHeaderWritePtr, 0);
  put32(command, kQueueHeaderFlags, 1);
  put32(command, kQueueHeaderRxHdrOff, kQueueHeaderReadPtr);
  put32(command, kQueueHeaderEntryOff, kGspQueueEntryBytes);
  put32(command, kQueueHeaderReadPtr, 0);
  shared_.clean();
  element_sequence_ = 0;
  checksum_mismatches_ = 0;
  return true;
}

void NvGspQueue::release() {
  shared_.release();
  send_element_.clear();
  receive_element_.clear();
  element_sequence_ = 0;
}

NvGspQueueGeometry NvGspQueue::geometry() const {
  NvGspQueueGeometry geometry;
  geometry.shared_address = shared_.bus();
  geometry.page_count = static_cast<uint32_t>(kGspSharedBytes / 4096);
  geometry.command_offset = kGspCommandQueueOffset;
  geometry.status_offset = kGspStatusQueueOffset;
  return geometry;
}

NvGspQueueStatus NvGspQueue::send(uint32_t function, uint32_t sequence, ConstByteView payload, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!allocated()) [[unlikely]] return S::Corrupt;
  if (payload.size() > UINT32_MAX - kGspRpcHeaderBytes) [[unlikely]] return S::TooLarge;
  uint64_t done = payload.size() < kMaxChunk ? payload.size() : kMaxChunk;
  NvGspQueueStatus status = send_element(function, sequence, payload.first(done), bar0, time);
  while (status == S::Ok && done < payload.size()) {
    const uint64_t chunk = payload.size() - done < kMaxChunk ? payload.size() - done : kMaxChunk;
    status = send_element(continuation_function_, sequence, payload.subview(done, chunk), bar0, time);
    done += chunk;
  }
  return status;
}

NvGspQueueStatus NvGspQueue::send_element(uint32_t function, uint32_t sequence, ConstByteView chunk, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  const uint32_t rpc_bytes = static_cast<uint32_t>(kGspRpcHeaderBytes + chunk.size());
  const uint32_t entries = entries_for(rpc_bytes);
  const ByteView element = send_element_.writable_view().first(uint64_t{entries} * kGspQueueEntryBytes);
  element.fill(0);
  put32(element, El::kSeqNum, element_sequence_);
  put32(element, El::kElemCount, entries);
  const ByteView rpc = element.subview(kGspElementHeaderBytes);
  put32(rpc, Rh::kHeaderVersion, kGspRpcHeaderVersion);
  put32(rpc, Rh::kSignature, kGspRpcSignature);
  put32(rpc, Rh::kLength, rpc_bytes);
  put32(rpc, Rh::kFunction, function);
  put32(rpc, Rh::kRpcResult, 0xffffffffu);
  put32(rpc, Rh::kRpcResultPrivate, 0xffffffffu);
  put32(rpc, Rh::kSequence, sequence);
  (void)rpc.subview(kGspRpcHeaderBytes, chunk.size()).copy_from(chunk);
  put32(element, El::kCheckSum, nv_gsp_element_checksum(element));

  // Wait for space: free = (GSP read pointer + 63 - write pointer - 1) mod 63. GSP's read pointer of the command queue is in the message
  // queue's page 0 (its receive header).
  const ByteView command = command_queue();
  const uint32_t write = shared_load32(command, kQueueHeaderWritePtr);
  if (write >= kGspQueueEntries) [[unlikely]] return S::Corrupt;
  bool corrupt = false;
  const bool room = driver::IRegisterSpace::poll(time, kSendTimeoutUs, kPollIntervalUs, [&] {
    const uint32_t read = shared_load32(status_queue(), kQueueHeaderReadPtr);
    if (read >= kGspQueueEntries) [[unlikely]] {
      corrupt = true;
      return true;
    }
    return (read + kGspQueueEntries - write - 1) % kGspQueueEntries >= entries;
  });
  if (corrupt) [[unlikely]] return S::Corrupt;
  if (!room) [[unlikely]] return S::Timeout;

  copy_into_ring(command, write, element);
  // Data, write barrier, pointer, full barrier, doorbell (6).
  __atomic_thread_fence(__ATOMIC_RELEASE);
  shared_store32(command, kQueueHeaderWritePtr, (write + entries) % kGspQueueEntries);
  driver::dma_clean(command.subview(kQueueHeaderWritePtr, 4));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  bar0.write32(reg::kGspQueueHead, 0);
  ++element_sequence_;
  return S::Ok;
}

bool NvGspQueue::status_header_valid() const {
  const ByteView status = status_queue();
  driver::dma_invalidate(status.first(64));
  return shared_load32(status, kQueueHeaderSize) == kGspQueueBytes && shared_load32(status, kQueueHeaderMsgSize) == kGspQueueEntryBytes &&
         shared_load32(status, kQueueHeaderMsgCount) == kGspQueueEntries && shared_load32(status, kQueueHeaderEntryOff) == kGspQueueEntryBytes;
}

bool NvGspQueue::message_pending() const {
  if (!allocated()) return false;
  const ByteView status = status_queue();
  driver::dma_invalidate(status.subview(kQueueHeaderWritePtr, 4));
  return shared_load32(status, kQueueHeaderWritePtr) != shared_load32(command_queue(), kQueueHeaderReadPtr);
}

NvGspQueueStatus NvGspQueue::read_element(driver::ITimeSource& time, uint64_t timeout_us, bool started, uint32_t* rpc_bytes) {
  const ByteView status = status_queue();
  const ByteView command = command_queue();
  const uint32_t read = shared_load32(command, kQueueHeaderReadPtr);
  uint32_t write = 0;
  auto used = [&] {
    driver::dma_invalidate(status.subview(kQueueHeaderWritePtr, 4));
    write = shared_load32(status, kQueueHeaderWritePtr);
    return write < kGspQueueEntries ? (write + kGspQueueEntries - read) % kGspQueueEntries : 0;
  };
  uint32_t available = used();
  if (write >= kGspQueueEntries) [[unlikely]] return S::Corrupt;
  if (available == 0) {
    if (!started) return S::Empty;
    if (!driver::IRegisterSpace::poll(time, timeout_us, kPollIntervalUs, [&] { return used() != 0 || write >= kGspQueueEntries; })) [[unlikely]] return S::Timeout;
    if (write >= kGspQueueEntries) [[unlikely]] return S::Corrupt;
    available = used();
  }
  if (!status_header_valid()) [[unlikely]] return S::Corrupt;

  // The first entry holds the element header and the RPC header.
  const ByteView element = receive_element_.writable_view();
  copy_from_ring(status, read, 1, element);
  const uint32_t count = get32(element, El::kElemCount);
  const ByteView rpc = element.subview(kGspElementHeaderBytes);
  const uint32_t length = get32(rpc, Rh::kLength);
  if (get32(rpc, Rh::kSignature) != kGspRpcSignature || length < kGspRpcHeaderBytes) [[unlikely]] return S::Corrupt;
  const uint32_t carried = length < kGspMaxRpcBytes ? length : kGspMaxRpcBytes;
  if (count != entries_for(carried)) [[unlikely]] return S::Corrupt;
  if (available < count) {
    if (!driver::IRegisterSpace::poll(time, timeout_us, kPollIntervalUs, [&] { return used() >= count || write >= kGspQueueEntries; })) [[unlikely]] return S::Timeout;
    if (write >= kGspQueueEntries) [[unlikely]] return S::Corrupt;
  }
  if (count > 1) copy_from_ring(status, read + 1, count - 1, element.subview(kGspQueueEntryBytes));
  // The copy is complete before the read pointer gives the entries back.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  shared_store32(command, kQueueHeaderReadPtr, (read + count) % kGspQueueEntries);
  driver::dma_clean(command.subview(kQueueHeaderReadPtr, 4));

  const ByteView whole = element.first(uint64_t{count} * kGspQueueEntryBytes);
  const uint32_t stored = get32(whole, El::kCheckSum);
  put32(whole, El::kCheckSum, 0);
  if (nv_gsp_element_checksum(whole) != stored) ++checksum_mismatches_;
  put32(whole, El::kCheckSum, stored);
  *rpc_bytes = length;
  return S::Ok;
}

NvGspQueueStatus NvGspQueue::receive(ByteBuffer& out, driver::ITimeSource& time, uint64_t timeout_us) {
  out.clear();
  if (!allocated()) [[unlikely]] return S::Corrupt;
  uint32_t length = 0;
  NvGspQueueStatus status = read_element(time, timeout_us, false, &length);
  if (status != S::Ok) return status;
  const uint32_t carried = length < kGspMaxRpcBytes ? length : kGspMaxRpcBytes;
  if (!out.append(receive_element_.view().subview(kGspElementHeaderBytes, carried))) [[unlikely]] return S::OutOfMemory;
  // A message longer than one element continues in CONTINUATION_RECORD elements until the expected size is reached (10.4 step 4).
  while (out.size() < length) {
    uint32_t piece = 0;
    status = read_element(time, timeout_us, true, &piece);
    if (status != S::Ok) [[unlikely]] return status == S::Empty ? S::Timeout : status;
    const ConstByteView rpc = receive_element_.view().subview(kGspElementHeaderBytes);
    if (get32(rpc, Rh::kFunction) != continuation_function_ || piece > kGspMaxRpcBytes) [[unlikely]] return S::Corrupt;
    const uint32_t chunk = piece - kGspRpcHeaderBytes;
    if (chunk > length - out.size()) [[unlikely]] return S::Corrupt;
    if (!out.append(rpc.subview(kGspRpcHeaderBytes, chunk))) [[unlikely]] return S::OutOfMemory;
  }
  return S::Ok;
}

}  // namespace hardware::nv_gsp
