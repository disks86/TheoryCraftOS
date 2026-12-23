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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSeq64.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint32_t kWords = AmdCoreSeq64::kSlots / 64;
constexpr uint64_t kPageMask = 0xFFF;
}  // namespace

AmdCoreSeq64::AmdCoreSeq64(ArrayView<uint64_t> cpu, uint64_t gpu_address, uint64_t physical, uint64_t va)
    : cpu_(cpu), gpu_(gpu_address), physical_(physical), va_(va) {
  valid_ = cpu.size() >= kSlots && ((gpu_address | physical | va) & kPageMask) == 0;
}

Optional<AmdCoreSeq64::Slot> AmdCoreSeq64::allocate() {
  if (!valid_) [[unlikely]] return {};
  // From the first word every time: slots are handed out at queue creation only, and a hint that another thread's free() races with
  // could skip a freed slot for good.
  for (uint32_t word = 0; word < kWords; ++word) {
    uint64_t bits = __atomic_load_n(&bitmap_[word], __ATOMIC_RELAXED);
    while (bits != ~0ull) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(~bits));
      if (__atomic_compare_exchange_n(&bitmap_[word], &bits, bits | (1ull << bit), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        const uint32_t index = word * 64 + bit;
        __atomic_store_n(&cpu_[index], 0ull, __ATOMIC_RELEASE);
        Slot slot;
        slot.index = index;
        slot.va = va_of(index);
        slot.gpu_address = gpu_address_of(index);
        return slot;
      }
    }
  }
  return {};
}

void AmdCoreSeq64::free(uint32_t index) {
  if (index >= kSlots) [[unlikely]] return;
  const uint32_t word = index / 64;
  const uint64_t bit = 1ull << (index % 64);
  const uint64_t before = __atomic_fetch_and(&bitmap_[word], ~bit, __ATOMIC_ACQ_REL);
  (void)before;   // freeing a free slot changes nothing
}

uint32_t AmdCoreSeq64::used() const {
  uint32_t n = 0;
  for (const uint64_t& word : bitmap_) n += static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&word, __ATOMIC_RELAXED)));
  return n;
}

uint64_t AmdCoreSeq64::read(uint32_t index) const {
  if (!valid_ || index >= kSlots) [[unlikely]] return 0;
  return __atomic_load_n(&cpu_[index], __ATOMIC_ACQUIRE);
}

VmError AmdCoreSeq64::map_into(AmdCoreVm& vm, uint64_t flags) const {
  if (!valid_) [[unlikely]] return VmError::kNotReady;
  if ((flags & pte::kWriteable) != 0 || (flags & pte::kValid) == 0) [[unlikely]] return VmError::kBadFlags;
  return vm.map(va_, physical_, kBytes, flags);
}

bool AmdCoreSeq64::unmap_from(AmdCoreVm& vm) const { return valid_ && vm.unmap(va_, kBytes); }

}  // namespace hardware::amd_core
