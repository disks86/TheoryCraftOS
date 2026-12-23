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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVrb.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::adreno_gmu {
namespace {

// The one place the bank is seen as 32-bit words. Safe: `bytes` is a 4-byte subview at a multiple of 4 from the start of a page-aligned mapping,
// so the word is aligned; the mapping lives until destroy().
uint32_t* bank_word(ByteView bytes) { return reinterpret_cast<uint32_t*>(bytes.data()); }

}  // namespace

AdrenoGmuVrb::Status AdrenoGmuVrb::create(AdrenoGmuBuffers& buffers) {
  if (present()) [[unlikely]] return Status::AlreadyCreated;
  IAdrenoGmuMemory::Mapping mapping;
  if (buffers.map_extra(kBytes, &mapping) != AdrenoGmuBuffers::Status::Ok || mapping.host.size() < kBytes) [[unlikely]] {
    if (mapping.bytes != 0) (void)buffers.unmap_extra(mapping.gmu_address);
    return Status::MapFailed;
  }
  memory_ = mapping.host.first(kBytes);
  gmu_address_ = mapping.gmu_address;
  memory_.fill(0);
  driver::dma_clean(memory_);
  (void)write(kSupportedDwords, kDwords);
  return Status::Ok;
}

void AdrenoGmuVrb::destroy(AdrenoGmuBuffers& buffers) {
  if (!present()) return;
  (void)buffers.unmap_extra(gmu_address_);
  memory_ = ByteView();
  gmu_address_ = 0;
}

bool AdrenoGmuVrb::write(uint32_t index, uint32_t value) {
  if (!present() || index >= kDwords) [[unlikely]] return false;
  const ByteView word = memory_.subview(index * 4, 4);
  __atomic_store_n(bank_word(word), value, __ATOMIC_RELEASE);
  driver::dma_clean(word);
  return true;
}

Optional<uint32_t> AdrenoGmuVrb::read(uint32_t index) const {
  if (!present() || index >= kDwords) [[unlikely]] return {};
  const ByteView word = memory_.subview(index * 4, 4);
  driver::dma_invalidate(word);
  return __atomic_load_n(bank_word(word), __ATOMIC_ACQUIRE);
}

Optional<AdrenoGmuVrb::PreemptCounts> AdrenoGmuVrb::preempt_counts() const {
  if (!present()) [[unlikely]] return {};
  PreemptCounts counts;
  counts.total = read(kPreemptTotal).value();
  counts.level0 = read(kPreemptLevel0).value();
  counts.level1a = read(kPreemptLevel1A).value();
  counts.level1b = read(kPreemptLevel1B).value();
  return counts;
}

}  // namespace hardware::adreno_gmu
