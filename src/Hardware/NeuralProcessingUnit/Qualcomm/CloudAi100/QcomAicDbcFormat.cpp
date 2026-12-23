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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDbcFormat.hpp"

namespace hardware::qcom_aic::dbc {

namespace {

// The 64 bytes of one element as 16 little-endian words, filled field by field from the generated offsets (10.4).
struct ElementWords {
  uint32_t words[kRequestBytes / 4] = {};
  void put(reg::ElementField field, uint64_t value) {
    for (uint32_t i = 0; i < field.bytes; ++i) {
      const uint32_t at = uint32_t{field.offset} + i;
      words[at / 4] |= static_cast<uint32_t>((value >> (8 * i)) & 0xff) << (8 * (at % 4));
    }
  }
  uint64_t get(reg::ElementField field) const {
    uint64_t value = 0;
    for (uint32_t i = 0; i < field.bytes; ++i) {
      const uint32_t at = uint32_t{field.offset} + i;
      value |= uint64_t{(words[at / 4] >> (8 * (at % 4))) & 0xff} << (8 * i);
    }
    return value;
  }
};
static_assert(sizeof(ElementWords) == kRequestBytes);

constexpr reg::ElementField kSemFields[4] = {reg::kDbcRequestSemCmd0, reg::kDbcRequestSemCmd1, reg::kDbcRequestSemCmd2, reg::kDbcRequestSemCmd3};

bool semaphore_valid(const Semaphore& s) {
  return (s.value <= kSemValueMax) & (s.index <= kSemIndexMax) & (s.presync <= 1) & (s.pad == 0) &
         ((s.flags & ~(kSemFenceOutbound | kSemFenceInbound)) == 0) & (s.command <= kSemCommandMax);
}

// The segment that holds byte `offset` of the buffer object, and how far into it the byte lies. False past the end.
bool locate(ArrayView<const Segment> segments, uint64_t offset, uint64_t* index, uint64_t* within) {
  uint64_t start = 0;
  for (uint64_t i = 0; i < segments.size(); ++i) {
    if (offset - start < segments[i].bytes) {
      *index = i;
      *within = offset - start;
      return true;
    }
    start += segments[i].bytes;
  }
  return false;
}

uint8_t doorbell_code(uint32_t db_len) {
  // 32 -> 0x80, 16 -> 0x81, 8 -> 0x82, 0 -> 0 (validated before).
  return db_len == 32 ? kDoorbell32 : db_len == 16 ? kDoorbell16 : db_len == 8 ? kDoorbell8 : 0;
}

}  // namespace

bool queue_layout(uint32_t elements, QueueLayout* out) {
  if (elements == 0) [[unlikely]] return false;
  // n * 68 + 256 fits in 64 bits for any 32-bit n; the length must also fit buf_len (u32) after rounding.
  const uint64_t raw = uint64_t{elements} * (kRequestBytes + kResponseBytes) + kQueueGapBytes;
  const uint64_t bytes = (raw + kQueueRoundBytes - 1) & ~(kQueueRoundBytes - 1);
  if (bytes > UINT32_MAX) [[unlikely]] return false;
  out->elements = elements;
  out->bytes = bytes;
  out->response_offset = bytes - uint64_t{elements} * kResponseBytes;
  return true;
}

void store_request(ByteView queue, uint32_t index, const Request& r) {
  ElementWords e;
  e.put(reg::kDbcRequestReqId, r.req_id);
  e.put(reg::kDbcRequestSeqId, r.seq_id);
  e.put(reg::kDbcRequestCmd, r.cmd);
  e.put(reg::kDbcRequestSrcAddr, r.src);
  e.put(reg::kDbcRequestDestAddr, r.dest);
  e.put(reg::kDbcRequestLen, r.len);
  e.put(reg::kDbcRequestDbAddr, r.db_addr);
  e.put(reg::kDbcRequestDbLen, r.db_len);
  e.put(reg::kDbcRequestDbData, r.db_data);
  for (uint32_t i = 0; i < 4; ++i) e.put(kSemFields[i], r.sem[i]);
  const uint64_t base = uint64_t{index} * kRequestBytes;
  for (uint32_t w = 0; w < kRequestBytes / 4; ++w) SharedWords::store32(queue, base + 4 * w, e.words[w]);
}

Request load_request(ByteView queue, uint32_t index) {
  ElementWords e;
  const uint64_t base = uint64_t{index} * kRequestBytes;
  for (uint32_t w = 0; w < kRequestBytes / 4; ++w) e.words[w] = SharedWords::load32(queue, base + 4 * w);
  Request r;
  r.req_id = static_cast<uint16_t>(e.get(reg::kDbcRequestReqId));
  r.seq_id = static_cast<uint8_t>(e.get(reg::kDbcRequestSeqId));
  r.cmd = static_cast<uint8_t>(e.get(reg::kDbcRequestCmd));
  r.src = e.get(reg::kDbcRequestSrcAddr);
  r.dest = e.get(reg::kDbcRequestDestAddr);
  r.len = static_cast<uint32_t>(e.get(reg::kDbcRequestLen));
  r.db_addr = e.get(reg::kDbcRequestDbAddr);
  r.db_len = static_cast<uint8_t>(e.get(reg::kDbcRequestDbLen));
  r.db_data = static_cast<uint32_t>(e.get(reg::kDbcRequestDbData));
  for (uint32_t i = 0; i < 4; ++i) r.sem[i] = static_cast<uint32_t>(e.get(kSemFields[i]));
  return r;
}

Response load_response(ByteView queue, uint64_t response_offset, uint32_t index) {
  static_assert(reg::kDbcResponseReqId.offset == 0 && reg::kDbcResponseReqId.bytes == 2 && reg::kDbcResponseStatus.offset == 2 &&
                    reg::kDbcResponseStatus.bytes == 2,
                "a response is one word: req_id low, status high");
  const uint32_t word = SharedWords::load32(queue, response_offset + uint64_t{index} * kResponseBytes);
  return Response{static_cast<uint16_t>(word), static_cast<uint16_t>(word >> 16)};
}

void store_response(ByteView queue, uint64_t response_offset, uint32_t index, const Response& response) {
  SharedWords::store32(queue, response_offset + uint64_t{index} * kResponseBytes, uint32_t{response.req_id} | (uint32_t{response.status} << 16));
}

uint32_t encode_semaphore(const Semaphore& s) {
  uint32_t word = reg::kSemCmdEnable.place(s.command != 0);
  word |= static_cast<uint32_t>(s.flags & (kSemFenceOutbound | kSemFenceInbound)) << reg::kSemCmdOutboundFence.shift;   // 2 -> bit 30, 1 -> bit 29
  word |= reg::kSemCmdCommand.place(s.command);
  word |= reg::kSemCmdSync.place(s.presync);
  word |= reg::kSemCmdIndex.place(s.index);
  word |= reg::kSemCmdValue.place(s.value);
  return word;
}

uint32_t add_fence(uint32_t word, Direction direction) {
  const uint32_t fence = direction == Direction::ToDevice ? reg::kSemCmdInboundFence.mask() : reg::kSemCmdOutboundFence.mask();
  return word | fence | reg::kSemCmdEnable.mask();   // enabling a NOP keeps it a NOP (16.8); an enabled command is unchanged
}

const char* slice_error_name(SliceError error) {
  switch (error) {
    case SliceError::None: return "ok";
    case SliceError::BadDoorbellLength: return "bad doorbell length";
    case SliceError::OutOfRange: return "outside the buffer object";
    case SliceError::BadSemaphore: return "bad semaphore";
    case SliceError::TwoPresync: return "more than one presync semaphore";
    case SliceError::DoorbellMisaligned: return "doorbell address not aligned to its width";
  }
  return "?";
}

SliceError validate_slice(const Slice& slice, uint64_t bo_bytes) {
  const uint32_t db = slice.db_len;
  if ((db != 0) & (db != 8) & (db != 16) & (db != 32)) [[unlikely]] return SliceError::BadDoorbellLength;
  if (slice.offset > bo_bytes || slice.size > bo_bytes - slice.offset) [[unlikely]] return SliceError::OutOfRange;
  // A no-transfer slice still points its request at the page holding `offset` (10.6 step 2): there must be one.
  if (slice.size == 0 && slice.offset >= bo_bytes) [[unlikely]] return SliceError::OutOfRange;
  if (slice.dev_addr > UINT64_MAX - slice.size) [[unlikely]] return SliceError::OutOfRange;
  uint32_t presync = 0;
  for (const Semaphore& s : slice.sem) {
    if (!semaphore_valid(s)) [[unlikely]] return SliceError::BadSemaphore;
    presync += s.presync;
  }
  if (presync > 1) [[unlikely]] return SliceError::TwoPresync;
  if (db != 0 && (slice.db_addr & (db / 8 - 1)) != 0) [[unlikely]] return SliceError::DoorbellMisaligned;
  return SliceError::None;
}

uint32_t slice_request_count(const Slice& slice, ArrayView<const Segment> segments) {
  if (slice.size == 0) return 1;
  uint64_t index = 0, within = 0;
  if (!locate(segments, slice.offset, &index, &within)) [[unlikely]] return 0;
  uint64_t left = slice.size;
  uint32_t count = 0;
  for (; index < segments.size() && left > 0; ++index) {
    const uint64_t piece = segments[index].bytes - within;
    left -= piece < left ? piece : left;
    within = 0;
    ++count;
  }
  return count;
}

bool build_slice(const Slice& slice, Direction direction, ArrayView<const Segment> segments, List<Request>& out) {
  const uint32_t count = slice_request_count(slice, segments);
  if (count == 0 || out.count() > UINT64_MAX - count) [[unlikely]] return false;
  const uint64_t first = out.count();
  if (!out.reserve(first + count)) [[unlikely]] return false;

  int presync_slot = -1;
  for (int i = 0; i < 4; ++i) presync_slot = slice.sem[i].presync ? i : presync_slot;
  const bool transfer = slice.size != 0;
  const uint8_t cmd = static_cast<uint8_t>(kCmdBulk | (transfer ? static_cast<uint8_t>(direction) : 0));

  uint64_t index = 0, within = 0;
  (void)locate(segments, slice.offset, &index, &within);   // found by slice_request_count
  uint64_t left = transfer ? slice.size : 0;
  uint64_t card = slice.dev_addr;
  for (uint32_t k = 0; k < count; ++k, ++index) {
    const Segment& segment = segments[index];
    const uint64_t room = segment.bytes - within;
    // A transfer takes what is left of the slice in this segment; a no-transfer request covers the page holding `offset`, within its segment.
    const uint64_t page_left = kPageBytes - (within & (kPageBytes - 1));
    const uint64_t bytes = transfer ? (room < left ? room : left) : (room < page_left ? room : page_left);
    Request r;
    r.cmd = cmd;
    const uint64_t host = segment.bus + within;
    r.src = direction == Direction::FromDevice ? card : host;
    r.dest = direction == Direction::FromDevice ? host : card;
    r.len = static_cast<uint32_t>(bytes);   // a segment is at most QcomAicBufferObject::kMaxBlockBytes
    if (presync_slot >= 0) r.sem[presync_slot] = encode_semaphore(slice.sem[presync_slot]);   // step 4
    (void)out.push_back(r);   // reserved above
    card += transfer ? bytes : 0;
    left -= transfer ? bytes : 0;
    within = 0;
  }

  Request& last = out[first + count - 1];
  last.cmd |= kCmdCompletion;   // step 5
  last.db_addr = slice.db_addr;
  last.db_data = slice.db_data;
  last.db_len = doorbell_code(slice.db_len);
  for (int i = 0; i < 4; ++i) last.sem[i] = encode_semaphore(slice.sem[i]);   // step 7
  if (count > 1 && presync_slot < 0) last.sem[0] = add_fence(last.sem[0], direction);   // step 6
  return true;
}

SliceSend plan_partial(ArrayView<const Request> requests, uint64_t offset, uint64_t size, uint64_t resize) {
  SliceSend plan;
  const uint32_t count = static_cast<uint32_t>(requests.size());
  if (resize != 0 && resize > offset && resize >= offset + size) {   // sent whole (offset + size cannot wrap: the slice was validated)
    plan.elements = count;
    return plan;
  }
  plan.whole = false;
  uint64_t r = (resize == 0 || resize <= offset) ? 0 : resize - offset;
  uint32_t n = 0;
  while (n + 1 < count && r > requests[n].len) {
    r -= requests[n].len;
    ++n;
  }
  plan.n = n;
  plan.remainder = r;
  plan.elements = n + 1;
  return plan;
}

Request slice_element(ArrayView<const Request> requests, const SliceSend& plan, uint32_t i) {
  if (plan.whole || i < plan.n) return requests[i];
  Request e = requests[requests.size() - 1];
  const Request& at = requests[plan.n];
  e.len = static_cast<uint32_t>(plan.remainder);
  e.src = at.src;
  e.dest = at.dest;
  if (plan.remainder == 0) e.cmd = static_cast<uint8_t>(e.cmd & ~kCmdDirectionMask);
  return e;
}

}  // namespace hardware::qcom_aic::dbc
