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

// The formats of the data path (docs/Hardware/Qualcomm/CloudAi100.md 9.3, 10.4-10.7, 16.5, 16.8): the DBC queue buffer, the 64-byte request and
// 4-byte response elements, the semaphore command word, a buffer slice turned into requests, partial submission, and the queue arithmetic. Pure
// functions over values and views: no device, no lock.
//
// The queue buffer is coherent memory in the sense of the MHI rings (QcomAicMhiFormat.hpp): the device reads requests and writes responses while the
// host runs, so every element is stored and loaded as 32-bit atomic words through SharedWords. PCIe on x86-64 snoops the CPU's caches, the only image
// this unit is built for; buffer objects (the data) get cache maintenance all the same.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRegisters.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_aic::dbc {

inline constexpr uint32_t kCount = 16;
inline constexpr uint32_t kRequestBytes = reg::kDbcRequestBytes;     // 64
inline constexpr uint32_t kResponseBytes = reg::kDbcResponseBytes;   // 4
inline constexpr uint32_t kQueueGapBytes = 256;                      // 9.3: the kernel's gap between the two queues
inline constexpr uint64_t kQueueRoundBytes = 4096;
inline constexpr uint64_t kPageBytes = 4096;

// --- the request's `cmd` byte (10.4)
inline constexpr uint8_t kCmdForceMsi = 0x80;     // never set: the single-vector mode forbids it (16.4)
inline constexpr uint8_t kCmdCompletion = 0x10;   // generate a response
inline constexpr uint8_t kCmdBulk = 0x08;         // bulk transfer (the host never builds linked-list transfers)
inline constexpr uint8_t kCmdDirectionMask = 0x03;
enum class Direction : uint8_t { None = 0, ToDevice = 1, FromDevice = 2 };   // 1 "inbound" host to card, 2 "outbound" card to host
// --- `db_len` (10.4)
inline constexpr uint8_t kDoorbellEnable = 0x80;
inline constexpr uint8_t kDoorbell32 = 0x80, kDoorbell16 = 0x81, kDoorbell8 = 0x82;

// --- 9.3: one coherent buffer per DBC, the request queue at its start and the response queue at its end.
struct QueueLayout {
  uint32_t elements = 0;          // n, the same for both queues
  uint64_t bytes = 0;             // round up to 4096 of (n * 64 + n * 4 + 256)
  uint64_t response_offset = 0;   // bytes - n * 4
};
// False for n = 0 and for a buffer whose length does not fit the activate transaction's 32-bit `buf_len` (the overflow rule of 9.3).
[[nodiscard]] bool queue_layout(uint32_t elements, QueueLayout* out);

// 10.7 step 1 and step 5, with element indices (unsigned 32-bit arithmetic; one element always stays empty).
constexpr uint32_t free_space(uint32_t head, uint32_t tail, uint32_t elements) {
  const uint32_t wrap = head <= tail ? elements : 0;
  return head - tail - 1 + wrap;
}
constexpr uint32_t queue_level(uint32_t head, uint32_t tail, uint32_t elements) {
  return tail >= head ? tail - head : elements - (head - tail);
}

// --- 10.4: the request element
struct Request {
  uint16_t req_id = 0;
  uint8_t seq_id = 0;
  uint8_t cmd = 0;
  uint64_t src = 0;    // host bus address (to the card) or card address (from the card)
  uint64_t dest = 0;   // card address (to the card) or host bus address (from the card)
  uint32_t len = 0;
  uint64_t db_addr = 0;
  uint8_t db_len = 0;
  uint32_t db_data = 0;
  uint32_t sem[4] = {};
};
// Element `index` of a request queue at the start of `queue` (64 bytes each), reserved fields zero.
void store_request(ByteView queue, uint32_t index, const Request& request);
Request load_request(ByteView queue, uint32_t index);

// --- 10.5: the response element
struct Response {
  uint16_t req_id = 0;
  uint16_t status = 0;   // 0 success
};
// Element `index` of the response queue that starts at `response_offset` in `queue`.
Response load_response(ByteView queue, uint64_t response_offset, uint32_t index);
void store_response(ByteView queue, uint64_t response_offset, uint32_t index, const Response& response);   // (the device's side, for models)

// --- 10.4, 10.6, 17: semaphores
enum class SemCommand : uint8_t { Nop = 0, Init = 1, Inc = 2, Dec = 3, WaitEqual = 4, WaitGtEq = 5, WaitGt0 = 6 };
inline constexpr uint8_t kSemCommandMax = 6;
inline constexpr uint8_t kSemFenceOutbound = 1;   // the uAPI values of Linux (10.4): bit 29
inline constexpr uint8_t kSemFenceInbound = 2;    //                                 bit 30
inline constexpr uint16_t kSemValueMax = 0xfff;
inline constexpr uint8_t kSemIndexMax = 31;
struct Semaphore {   // qaic_sem (17)
  uint16_t value = 0;
  uint8_t index = 0;
  uint8_t presync = 0;
  uint8_t command = 0;
  uint8_t flags = 0;   // kSemFenceOutbound | kSemFenceInbound
  uint16_t pad = 0;
};
// The command word: enable exactly when the command is not NOP (as Linux and the runtime encode it), the fence flags in bits 30:29 whatever the
// command, presync in bit 22. The descriptor must have passed validate_slice().
uint32_t encode_semaphore(const Semaphore& semaphore);
// 16.8: a fence on semaphore 0 of the last request of a slice. If the user's command 0 is a NOP, it becomes an enabled NOP (enable 1, command 0) with
// the fence, so the device is never asked to honour a fence on a disabled command.
uint32_t add_fence(uint32_t word, Direction direction);

// --- 10.6: slices
struct Slice {   // qaic_attach_slice_entry (17)
  uint64_t size = 0;       // 0: a "no transfer" slice (semaphores and doorbell only)
  uint64_t offset = 0;     // in the buffer object
  uint64_t dev_addr = 0;   // card address of the first byte
  uint64_t db_addr = 0;
  uint32_t db_data = 0;
  uint32_t db_len = 0;     // 0, 8, 16 or 32 bits
  Semaphore sem[4];
};
struct Segment {   // one physically contiguous block of a buffer object
  uint64_t bus = 0;
  uint64_t bytes = 0;
};
enum class SliceError : uint8_t {
  None,
  BadDoorbellLength,    // db_len not 0, 8, 16 or 32
  OutOfRange,           // offset + size overflows or passes the buffer object; a no-transfer slice at or past its end; dev_addr + size wraps
  BadSemaphore,         // value above 0xfff, index above 31, presync not 0/1, pad not 0, flags outside bits 0-1, command above 6
  TwoPresync,           // more than one presync semaphore
  DoorbellMisaligned,   // db_addr not a multiple of db_len / 8
};
const char* slice_error_name(SliceError error);
// 10.6 step 1. `bo_bytes` is the buffer object's (page-rounded) size.
[[nodiscard]] SliceError validate_slice(const Slice& slice, uint64_t bo_bytes);
// How many requests the slice becomes over `segments` (step 2): one per segment its range touches, one for a no-transfer slice. The slice must be
// valid for the buffer object `segments` describe.
uint32_t slice_request_count(const Slice& slice, ArrayView<const Segment> segments);
// 10.6 steps 2-7: appends the slice's requests to `out` (req_id 0: the submission sets it). False (nothing appended) when memory runs out. A
// no-transfer slice covers the page holding `offset` (clipped to its segment) with no direction bits.
[[nodiscard]] bool build_slice(const Slice& slice, Direction direction, ArrayView<const Segment> segments, List<Request>& out);

// --- 10.7: partial submission of one slice of `requests` (its requests as build_slice made them) at `offset`, `size` in the buffer object
struct SliceSend {
  bool whole = true;        // sent as built: `elements` = requests.size()
  uint32_t elements = 0;    // queue elements this slice takes
  uint32_t n = 0;           // (partial) index of the request where the walk stopped
  uint64_t remainder = 0;   // (partial) bytes left for request n; 0: nothing moves
};
SliceSend plan_partial(ArrayView<const Request> requests, uint64_t offset, uint64_t size, uint64_t resize);
// Element `i` (0 <= i < plan.elements) of the slice as sent. Partial: requests 0 to n - 1 unchanged, then the slice's last request (completion,
// doorbell, semaphores) with len = remainder and the addresses of request n; with remainder 0 its cmd is the last request's with the direction
// cleared, keeping "generate completion" (the 16.5 fix, so that a no-data slice still completes).
Request slice_element(ArrayView<const Request> requests, const SliceSend& plan, uint32_t i);

}  // namespace hardware::qcom_aic::dbc
