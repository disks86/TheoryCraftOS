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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Uc.hpp"

namespace hardware::intel_xe2 {

bool IntelXe2UcGgtt::allocate(uint64_t bytes, intel_uc::UcMemoryPlace place, intel_uc::UcGgttBlock* out) {
  if (bytes == 0 || bytes > kGgttMaxBytes || out == nullptr) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kGgttPageBytes - 1) & ~(kGgttPageBytes - 1);
  const bool want_stolen = place == intel_uc::UcMemoryPlace::Stolen;
  if (want_stolen && stolen_ == nullptr) [[unlikely]] return false;

  Block* block = nullptr;
  uint32_t slot = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint32_t i = 0; i < kBlocks; ++i) {
      if (!blocks_[i].live && !blocks_[i].busy) {
        block = &blocks_[i];
        slot = i;
        break;
      }
    }
    if (block == nullptr) [[unlikely]] return false;
    block->busy = true;   // this slot is ours until it is live or given up; the lock is not held while the GuC is asked
  }

  uint64_t physical = 0;
  bool device_memory = false;
  if (want_stolen) {
    Xe2StolenBlock s;
    bool ok = stolen_->allocate(rounded, &s);
    if (ok && (s.cpu.size() < rounded || (s.address & (kGgttPageBytes - 1)) != 0)) [[unlikely]] {
      stolen_->release(s);
      ok = false;
    }
    if (!ok) [[unlikely]] {
      give_up(*block);
      return false;
    }
    block->stolen = s;
    block->cpu = s.cpu.first(rounded);
    physical = s.address;
    device_memory = stolen_->device_memory();
  } else {
    if (!block->memory.allocate(allocator_, rounded, kGgttPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] {
      give_up(*block);
      return false;
    }
    block->cpu = block->memory.view().first(rounded);
    physical = block->memory.bus();
  }

  const Optional<uint64_t> address = ggtt_.allocate(rounded);
  bool mapped = false;
  if (address.has_value()) {
    mapped = ggtt_.map_contiguous(address.value(), physical, rounded / kGgttPageBytes, device_memory, pat_) == GgttStatus::Ok;
    if (!mapped) [[unlikely]] (void)ggtt_.release(address.value());
  }
  if (!mapped) [[unlikely]] {
    if (want_stolen) stolen_->release(block->stolen);
    block->is_stolen = false;
    give_up(*block);
    return false;
  }
  // 9.2: the GuC must not keep an old translation of the range (outside the lock: the GuC path waits for a done message).
  ggtt_.invalidate(tlb_, __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE));

  {
    kernel::ScopedMutex guard(mutex_);
    block->is_stolen = want_stolen;
    block->ggtt = address.value();
    block->live = true;
    block->busy = false;
  }
  out->cpu = block->cpu;
  out->ggtt = address.value();
  out->cookie = uint64_t{slot} + 1;
  return true;
}

void IntelXe2UcGgtt::give_up(Block& block) {
  block.memory.release();
  block.stolen = Xe2StolenBlock();
  block.cpu = ByteView();
  kernel::ScopedMutex guard(mutex_);
  block.busy = false;
}

void IntelXe2UcGgtt::release(const intel_uc::UcGgttBlock& handle) {
  if (handle.cookie == 0 || handle.cookie > kBlocks) [[unlikely]] return;
  Block& block = blocks_[handle.cookie - 1];
  {
    kernel::ScopedMutex guard(mutex_);
    if (!block.live || block.ggtt != handle.ggtt) [[unlikely]] return;
    block.live = false;
    block.busy = true;
    // The range points at the scratch page again before the memory is given back.
    (void)ggtt_.release(block.ggtt);
  }
  ggtt_.invalidate(tlb_, __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE));
  if (block.is_stolen) stolen_->release(block.stolen);
  block.is_stolen = false;
  block.ggtt = 0;
  give_up(block);
}

uint32_t IntelXe2UcGgtt::live() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const Block& b : blocks_) n += b.live ? 1u : 0u;
  return n;
}

ByteView IntelXe2UcGgtt::at(uint64_t ggtt, uint64_t bytes) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Block& b : blocks_) {
    if (!b.live || ggtt < b.ggtt) continue;
    const uint64_t offset = ggtt - b.ggtt;
    if (offset > b.cpu.size() || bytes > b.cpu.size() - offset) continue;
    return b.cpu.subview(offset, bytes);
  }
  return ByteView();
}

}  // namespace hardware::intel_xe2
