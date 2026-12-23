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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraPushBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"

namespace hardware::nv_tegra {

namespace {
constexpr uint32_t kBufferBytes = 4096;   // the 511 slots, the RESTART word, one unused word
static_assert(kPushBufferDmaEnd <= kBufferBytes);
}  // namespace

bool NvTegraPushBuffer::initialize(allocators::IAllocator& allocator, bool below_4g) {
  release();
  if (!memory_.allocate(allocator, kBufferBytes, 4096, below_4g ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] return false;
  reset();
  return true;
}

void NvTegraPushBuffer::release() {
  memory_.release();
  slot_ = 0;
  used_ = 0;
}

void NvTegraPushBuffer::reset() {
  slot_ = 0;
  used_ = 0;
  if (!memory_.valid()) return;
  ArrayView<uint32_t> words = memory_.view().cast<uint32_t>();
  words.fill(0);
  words[kPushBufferBytes / 4] = op::restart(0);   // the fetcher always wraps here (10.2)
  clean();
}

void NvTegraPushBuffer::store(uint32_t slot, uint32_t first, uint32_t second) {
  ArrayView<uint32_t> words = memory_.view().cast<uint32_t>();
  words[slot * 2] = first;
  words[slot * 2 + 1] = second;
}

void NvTegraPushBuffer::push(uint32_t first, uint32_t second) {
  store(slot_, first, second);
  slot_ = slot_ + 1 == kPushBufferSlots ? 0 : slot_ + 1;
  ++used_;
}

void NvTegraPushBuffer::push_wide(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3) {
  if (slot_ == kPushBufferSlots - 1) push(op::kPadRestart, op::kPadData);   // fewer than 16 bytes left: wrap before the wide command
  push(w0, w1);
  push(w2, w3);
}

void NvTegraPushBuffer::release_slots(uint32_t count) { used_ = count < used_ ? used_ - count : 0; }

void NvTegraPushBuffer::rewrite_slot(uint32_t slot, uint32_t first, uint32_t second) {
  if (slot >= kPushBufferSlots) [[unlikely]] return;
  store(slot, first, second);
}

uint32_t NvTegraPushBuffer::word(uint32_t index) const {
  uint32_t value = 0;
  (void)memory_.view().cast<uint32_t>().try_get(index, &value);
  return value;
}

}  // namespace hardware::nv_tegra
