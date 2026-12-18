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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGpuVm.hpp"

namespace hardware {

bool AmdCarvePagePool::init(AmdCarveOut& memory, uint32_t pages) {
  if (memory_ != nullptr || pages == 0 || pages > kMostPages) [[unlikely]] return false;
  const AmdCarveOut::Block block = memory.allocate(uint64_t{pages} * kPageBytes, kPageBytes);
  if (!block.valid()) [[unlikely]] return false;
  memory_ = &memory;
  block_ = block;
  pages_ = pages;
  free_ = pages;
  return true;
}

AmdCarveOut::Block AmdCarvePagePool::take() {
  if (free_ == 0) [[unlikely]] return AmdCarveOut::Block{};
  for (uint32_t word = 0; word * 64 < pages_; ++word) {
    // The pages past the end count as taken.
    const uint32_t in_word = pages_ - word * 64;
    const uint64_t valid = in_word >= 64 ? ~uint64_t{0} : (uint64_t{1} << in_word) - 1;
    const uint64_t open = ~used_[word] & valid;
    if (open == 0) continue;
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(open));
    used_[word] |= uint64_t{1} << bit;
    --free_;
    const AmdCarveOut::Block page = block_.sub(uint64_t{word * 64 + bit} * kPageBytes, kPageBytes);
    memory_->fill(page, 0, kPageBytes, 0);
    return page;
  }
  return AmdCarveOut::Block{};
}

bool AmdCarvePagePool::give_back(const AmdCarveOut::Block& page) {
  if (!valid() || page.bytes != kPageBytes || page.physical < block_.physical) [[unlikely]] return false;
  const uint64_t at = page.physical - block_.physical;
  if (at >= block_.bytes || (at & (kPageBytes - 1)) != 0 || page.offset != block_.offset + at) [[unlikely]] return false;
  const uint64_t n = at / kPageBytes, bit = uint64_t{1} << (n & 63);
  if (!(used_[n / 64] & bit)) [[unlikely]] return false;
  used_[n / 64] &= ~bit;
  ++free_;
  return true;
}

AmdCarveOut::Block AmdCarvePagePool::page_at(uint64_t physical) const {
  if (!valid() || physical < block_.physical) [[unlikely]] return AmdCarveOut::Block{};
  const uint64_t at = physical - block_.physical;
  if (at >= block_.bytes || (at & (kPageBytes - 1)) != 0) [[unlikely]] return AmdCarveOut::Block{};
  return block_.sub(at, kPageBytes);
}

AmdGpuVm::Error AmdGpuVm::create(AmdCarvePagePool& pool) {
  if (valid() || !pool.valid()) [[unlikely]] return Error::BadState;
  const AmdCarveOut::Block root = pool.take();
  if (!root.valid()) [[unlikely]] return Error::NoMemory;
  pool_ = &pool;
  root_ = root;
  tables_ = 1;
  return Error::None;
}

void AmdGpuVm::destroy() {
  if (!valid()) return;
  free_table(root_, 0);
  root_ = AmdCarveOut::Block{};
  tables_ = 0;
}

void AmdGpuVm::free_table(const AmdCarveOut::Block& table, uint32_t level) {
  if (level + 1 < kLevels) {
    for (uint32_t i = 0; i < kEntries; ++i) {
      const uint64_t pde = entry(table, i);
      if (!(pde & kValid)) continue;
      const AmdCarveOut::Block child = pool_->page_at(pde & 0x0000FFFFFFFFF000ull);
      if (child.valid()) free_table(child, level + 1);
    }
  }
  (void)pool_->give_back(table);
}

uint64_t AmdGpuVm::entry(const AmdCarveOut::Block& table, uint32_t i) const {
  AmdCarveOut& m = pool_->memory();
  return uint64_t{m.read32(table, uint64_t{i} * 8)} | uint64_t{m.read32(table, uint64_t{i} * 8 + 4)} << 32;
}

void AmdGpuVm::set_entry(const AmdCarveOut::Block& table, uint32_t i, uint64_t value) const {
  // The GPU may walk the table meanwhile: a new entry gets its high half first and its VALID bit (in the low half) last; an entry being cleared
  // loses VALID first.
  AmdCarveOut& m = pool_->memory();
  if (value & kValid) {
    m.write32(table, uint64_t{i} * 8 + 4, static_cast<uint32_t>(value >> 32));
    m.write32(table, uint64_t{i} * 8, static_cast<uint32_t>(value));
  } else {
    m.write32(table, uint64_t{i} * 8, static_cast<uint32_t>(value));
    m.write32(table, uint64_t{i} * 8 + 4, static_cast<uint32_t>(value >> 32));
  }
}

AmdCarveOut::Block AmdGpuVm::leaf(uint64_t va, bool make) {
  AmdCarveOut::Block table = root_;
  for (uint32_t level = 0; level + 1 < kLevels; ++level) {
    const uint32_t i = index(va, level);
    const uint64_t pde = entry(table, i);
    AmdCarveOut::Block next;
    if (pde & kValid) {
      next = pool_->page_at(pde & 0x0000FFFFFFFFF000ull);
      if (!next.valid()) [[unlikely]] return AmdCarveOut::Block{};   // (not one of ours: never written by this class)
    } else {
      if (!make) return AmdCarveOut::Block{};
      next = pool_->take();
      if (!next.valid()) [[unlikely]] return AmdCarveOut::Block{};
      ++tables_;
      set_entry(table, i, next.physical | kValid);
    }
    table = next;
  }
  return table;
}

uint64_t AmdGpuVm::pte(uint64_t va) const {
  if (!valid() || va >= kVaEnd) [[unlikely]] return 0;
  AmdCarveOut::Block table = root_;
  for (uint32_t level = 0; level + 1 < kLevels; ++level) {
    const uint64_t pde = entry(table, index(va, level));
    if (!(pde & kValid)) return 0;
    table = pool_->page_at(pde & 0x0000FFFFFFFFF000ull);
    if (!table.valid()) [[unlikely]] return 0;
  }
  return entry(table, index(va, kLevels - 1));
}

AmdGpuVm::Error AmdGpuVm::map(uint64_t va, const AmdCarveOut::Block& block, uint64_t offset, uint64_t bytes, Access access) {
  if (!valid()) [[unlikely]] return Error::BadState;
  constexpr uint64_t kPage = AmdCarvePagePool::kPageBytes;
  if (bytes == 0 || ((va | offset | bytes) & (kPage - 1)) != 0 || va >= kVaEnd || bytes > kVaEnd - va) [[unlikely]] return Error::BadAddress;
  if (bytes > block.bytes || offset > block.bytes - bytes) [[unlikely]] return Error::BadAddress;
  for (uint64_t at = 0; at < bytes; at += kPage) {
    if (pte(va + at) & kValid) [[unlikely]] return Error::Overlap;
  }
  const uint64_t flags = kValid | (access.read ? kReadable : 0) | (access.write ? kWriteable : 0) | (access.execute ? kExecutable : 0) |
                         uint64_t{static_cast<uint8_t>(access.mtype)} << kMtypeShift;
  for (uint64_t at = 0; at < bytes; at += kPage) {
    const AmdCarveOut::Block table = leaf(va + at, true);
    if (!table.valid()) [[unlikely]] {
      if (at != 0) (void)unmap(va, at);
      return Error::NoMemory;
    }
    set_entry(table, index(va + at, kLevels - 1), (block.physical + offset + at) | flags);
  }
  return Error::None;
}

AmdGpuVm::Error AmdGpuVm::unmap(uint64_t va, uint64_t bytes) {
  if (!valid()) [[unlikely]] return Error::BadState;
  constexpr uint64_t kPage = AmdCarvePagePool::kPageBytes;
  if (bytes == 0 || ((va | bytes) & (kPage - 1)) != 0 || va >= kVaEnd || bytes > kVaEnd - va) [[unlikely]] return Error::BadAddress;
  bool all = true;
  for (uint64_t at = 0; at < bytes; at += kPage) {
    const AmdCarveOut::Block table = leaf(va + at, false);
    const uint32_t i = index(va + at, kLevels - 1);
    if (!table.valid() || !(entry(table, i) & kValid)) {
      all = false;
      continue;
    }
    set_entry(table, i, 0);
  }
  return all ? Error::None : Error::NotMapped;
}

}  // namespace hardware
