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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommandArea.hpp"

namespace hardware::viv_gc {

namespace {

// log2 of the smallest power-of-two granule count that holds `bytes` (bytes > 0, at most the area).
uint32_t order_for(uint32_t bytes) {
  const uint32_t granules = (bytes + VivGcCommandArea::kGranuleBytes - 1) / VivGcCommandArea::kGranuleBytes;
  uint32_t order = 0;   // (a loop, not __builtin_clz: RISC-V without Zbb would call into libgcc, which the kernel lacks)
  while ((1u << order) < granules) ++order;
  return order;
}

}  // namespace

bool VivGcCommandArea::initialize(allocators::IAllocator& allocator) {
  shutdown();
  if (!memory_.allocate(allocator, kBytes, kGranuleBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  return true;
}

void VivGcCommandArea::shutdown() {
  memory_.release();
  for (uint64_t& word : used_) word = 0;
  used_granules_ = 0;
  for (uint8_t& order : block_order_) order = kNoBlock;
  gpu_base_ = 0;
}

void VivGcCommandArea::set_run(uint32_t first, uint32_t count, bool used) {
  for (uint32_t g = first; g < first + count; ++g) {
    const uint64_t bit = uint64_t{1} << (g & 63);
    used_[g >> 6] = used ? (used_[g >> 6] | bit) : (used_[g >> 6] & ~bit);
  }
  used_granules_ = used ? used_granules_ + count : used_granules_ - count;
}

Optional<VivGcCommandArea::Block> VivGcCommandArea::allocate(uint32_t bytes) {
  if (!ready() || bytes == 0 || bytes > kBytes) [[unlikely]] return {};
  const uint32_t order = order_for(bytes);
  const uint32_t run = 1u << order;
  for (uint32_t first = 0; first < kGranules; first += run) {
    bool free = true;
    for (uint32_t g = first; g < first + run && free; ++g) free = !granule_used(g);
    if (!free) continue;
    set_run(first, run, true);
    block_order_[first] = static_cast<uint8_t>(order);
    return Block{first * kGranuleBytes, run * kGranuleBytes};
  }
  return {};   // full: an ordinary outcome
}

Optional<VivGcCommandArea::Block> VivGcCommandArea::allocate_waiting(uint32_t bytes, driver::ITimeSource& time, uint64_t timeout_us, Pump pump,
                                                                     void* context) {
  if (!ready() || bytes == 0 || bytes > kBytes) [[unlikely]] return {};
  const uint64_t start = time.now_us();
  for (;;) {
    Optional<Block> block = allocate(bytes);
    if (block.has_value()) return block;
    if (time.now_us() - start >= timeout_us) return {};
    if (pump) pump(context);
    time.delay_us(kWaitIntervalUs);
  }
}

bool VivGcCommandArea::release(Block block) {
  if (!ready() || block.bytes == 0 || (block.offset % kGranuleBytes) != 0 || block.offset >= kBytes) [[unlikely]] return false;
  const uint32_t first = block.offset / kGranuleBytes;
  const uint8_t order = block_order_[first];
  if (order == kNoBlock || (uint32_t{kGranuleBytes} << order) != block.bytes) [[unlikely]] return false;
  set_run(first, 1u << order, false);
  block_order_[first] = kNoBlock;
  return true;
}

void VivGcCommandArea::clean(Block block, uint32_t offset, uint32_t bytes) const {
  driver::dma_clean(view(block).subview(offset, bytes));
}

uint32_t VivGcCommandArea::free_granules() const {
  return kGranules - used_granules_;
}

uint32_t VivGcCommandArea::user_copy_bytes(uint32_t stream_bytes) {
  if (stream_bytes > UINT32_MAX - 15) [[unlikely]] return 0;
  return ((stream_bytes + 7) & ~7u) + 8;
}

}  // namespace hardware::viv_gc
