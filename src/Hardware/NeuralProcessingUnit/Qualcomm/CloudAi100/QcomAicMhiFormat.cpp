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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"

namespace hardware::qcom_aic {

void write_context(ByteView memory, uint64_t offset, const ContextFields& fields) {
  ByteView context = memory.subview(offset, kContextBytes);
  SharedWords::store32(context, kContextChcfg, fields.word0);
  SharedWords::store32(context, kContextType, fields.word1);
  SharedWords::store32(context, kContextIndex, fields.word2);
  SharedWords::store64(context, kContextRbase, fields.rbase);
  SharedWords::store64(context, kContextRlen, fields.rlen);
  SharedWords::store64(context, kContextRp, fields.rp);
  SharedWords::store64(context, kContextWp, fields.wp);
}

ContextFields read_context(ByteView memory, uint64_t offset) {
  ByteView context = memory.subview(offset, kContextBytes);
  ContextFields fields;
  fields.word0 = SharedWords::load32(context, kContextChcfg);
  fields.word1 = SharedWords::load32(context, kContextType);
  fields.word2 = SharedWords::load32(context, kContextIndex);
  fields.rbase = SharedWords::load64(context, kContextRbase);
  fields.rlen = SharedWords::load64(context, kContextRlen);
  fields.rp = SharedWords::load64(context, kContextRp);
  fields.wp = SharedWords::load64(context, kContextWp);
  return fields;
}

bool MhiRing::allocate(allocators::IAllocator& allocator, uint32_t elements) {
  release();
  if (elements < 2 || (elements & (elements - 1)) != 0) [[unlikely]] return false;
  const uint64_t bytes = uint64_t{elements} * kElementBytes;
  // Aligned to its own length (a power of two): the same result as the kernel's "twice the length minus one, rounded up".
  if (!memory_.allocate(allocator, bytes, bytes, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  if ((memory_.bus() & (bytes - 1)) != 0) [[unlikely]] {
    memory_.release();
    return false;
  }
  elements_ = elements;
  reset_pointers();
  return true;
}

void MhiRing::release() {
  memory_.release();
  elements_ = 0;
  wp_ = rp_ = 0;
}

uint32_t MhiRing::free_elements() const {
  if (elements_ == 0) return 0;
  const uint32_t w = static_cast<uint32_t>((wp_ - base()) / kElementBytes);
  const uint32_t r = static_cast<uint32_t>((rp_ - base()) / kElementBytes);
  // Used = (w - r) mod n; free = n - 1 - used (one element always stays empty). n is a power of two.
  const uint32_t used = (w - r) & (elements_ - 1);
  return elements_ - 1 - used;
}

bool MhiRing::push(const RingElement& e) {
  if (elements_ == 0 || full()) [[unlikely]] return false;
  SharedWords::store_element(memory(), wp_ - base(), e);
  wp_ = next(wp_);
  return true;
}

}  // namespace hardware::qcom_aic
