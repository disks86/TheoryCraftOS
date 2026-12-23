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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPageFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t bits(uint32_t value, uint32_t high, uint32_t low) { return (value >> low) & ((uint32_t{2} << (high - low)) - 1); }
}  // namespace

bool uc_decode_page_fault(ArrayView<const uint32_t> d, UcPageFault* out) {
  if (d.size() != kUcPageFaultDescDwords) [[unlikely]] return false;
  UcPageFault f;
  f.level = static_cast<uint8_t>(bits(d[0], 2, 0));
  f.source_id = static_cast<uint8_t>(bits(d[0], 10, 3));
  f.trva = bits(d[0], 18, 18) != 0;
  f.engine_instance = static_cast<uint8_t>(bits(d[0], 24, 19));
  f.engine_class = static_cast<uint8_t>(bits(d[0], 27, 25));
  f.pdata = static_cast<uint16_t>(bits(d[0], 31, 28) | bits(d[1], 11, 0) << 4);
  f.asid = bits(d[1], 31, 12);
  f.access = static_cast<UcFaultAccess>(bits(d[2], 1, 0));
  f.fault_type = static_cast<uint8_t>(bits(d[2], 3, 2));
  f.vf_id = static_cast<uint8_t>(bits(d[2], 9, 4));
  f.prefetch = bits(d[2], 11, 11) != 0;
  f.address = uint64_t{d[3]} << 32 | (d[2] & 0xFFFFF000u);
  *out = f;
  return true;
}

void uc_encode_page_fault_reply(const UcPageFault& f, bool failed, uint32_t out[1 + kUcPageFaultReplyDwords]) {
  out[0] = hxg_request(HxgType::FastRequest, abi::kActionPageFaultResDesc);
  out[1] = 1u | (failed ? 1u << 1 : 0u) | (0u << 2) | (1u << 10) | ((f.asid & 0xFFFFF) << 12);   // valid, "success", access reply, fault response
  out[2] = (f.vf_id & 0x3Fu) | ((failed && f.prefetch) ? 1u << 6 : 0u) | ((f.engine_instance & 0x3Fu) << 7) | ((f.engine_class & 0x7u) << 13) |
           (uint32_t{f.pdata} << 16);
}

UcCtStatus UcPageFaultReplier::add(const UcPageFault& fault, bool failed) {
  kernel::ScopedMutex guard(mutex_);
  uc_encode_page_fault_reply(fault, failed, &messages_[count_ * (1 + kUcPageFaultReplyDwords)]);
  ++count_;
  return count_ == kBatch ? flush_locked() : UcCtStatus::Ok;
}

UcCtStatus UcPageFaultReplier::flush() {
  kernel::ScopedMutex guard(mutex_);
  return flush_locked();
}

UcCtStatus UcPageFaultReplier::flush_locked() {
  if (count_ == 0) return UcCtStatus::Ok;
  uint8_t lengths[kBatch];
  for (uint32_t i = 0; i < count_; ++i) lengths[i] = 1 + kUcPageFaultReplyDwords;
  const UcCtStatus status = ct_.send_fast_batch(ArrayView<const uint32_t>(messages_, count_ * (1 + kUcPageFaultReplyDwords)),
                                                ArrayView<const uint8_t>(lengths, count_));
  // Sent or not, the batch is done with: a failure means the channel is broken and the GT will be reset (the faults are replayed then).
  count_ = 0;
  return status;
}

uint32_t UcPageFaultReplier::waiting() const {
  kernel::ScopedMutex guard(mutex_);
  return count_;
}

bool uc_decode_access_counter(ArrayView<const uint32_t> d, UcAccessCounter* out) {
  if (d.size() != kUcAccessCounterDescDwords) [[unlikely]] return false;
  UcAccessCounter c;
  c.type = static_cast<UcAccessCounterType>(d[0] & 1);
  c.sub_granularity = (d[0] >> 1) | (bits(d[1], 0, 0) << 31);
  c.engine_instance = static_cast<uint8_t>(bits(d[1], 8, 3));
  c.engine_class = static_cast<uint8_t>(bits(d[1], 11, 9));
  c.asid = bits(d[1], 31, 12);
  c.vf_id = static_cast<uint8_t>(bits(d[2], 5, 0));
  c.granularity_code = static_cast<uint8_t>(bits(d[2], 10, 8));
  constexpr uint64_t kGranules[4] = {128ull << 10, 2ull << 20, 16ull << 20, 64ull << 20};
  if (c.granularity_code > 3) [[unlikely]] return false;
  c.granule_bytes = kGranules[c.granularity_code];
  c.base = uint64_t{d[3]} << 32 | (d[2] & 0xFFFE0000u);
  *out = c;
  return true;
}

bool uc_access_counter_address(const UcAccessCounter& c, uint64_t* address) {
  if (c.type != UcAccessCounterType::Trigger || c.sub_granularity == 0) return false;
  const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(c.sub_granularity));
  *address = c.base + bit * (c.granule_bytes / 32);
  return true;
}

}  // namespace hardware::intel_uc
