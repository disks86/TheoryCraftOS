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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kEntryValid = 1u << 0;
constexpr uint32_t kEntryCached = 0x6;   // bits 2:1 = 3

void store_fence() {
#if defined(__x86_64__)
  __builtin_ia32_sfence();
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

}  // namespace

bool gtt_encode(const Chip& chip, uint64_t bus_address, GttCache cache, uint32_t* entry) {
  *entry = 0;
  const uint64_t limit = uint64_t{1} << chip.dma_address_bits();
  if ((bus_address & 0xFFFu) != 0 || bus_address >= limit) [[unlikely]] return false;
  uint32_t value = static_cast<uint32_t>(bus_address & 0xFFFFF000u) | kEntryValid;
  value |= cache == GttCache::Cached ? kEntryCached : 0u;
  if (chip.g33_class()) value |= static_cast<uint32_t>((bus_address >> 28) & 0xF0u);
  *entry = value;
  return true;
}

uint64_t gtt_decode(const Chip& chip, uint32_t entry) {
  uint64_t address = entry & 0xFFFFF000u;
  if (chip.g33_class()) address |= uint64_t{entry & 0xF0u} << 28;
  return address;
}

// ---------------------------------------------------------------- chipset flush

Status IntelGen3ChipsetFlush::setup(driver::IRegisterSpace& bridge, IIntelGen3BusSpace* space, uint64_t* page) {
  *page = 0;
  if (chip_.gen2()) return Status::Ok;
  const bool wide = chip_.g33_class();
  uint64_t value = 0;
  if (wide) {
    const uint32_t low = bridge.read32(reg::kBridgeIfpAddrG33), high = bridge.read32(reg::kBridgeIfpAddrG33 + 4);
    if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
    value = (uint64_t{high} << 32) | low;
  } else {
    const uint32_t low = bridge.read32(reg::kBridgeIfpAddr915);
    if (low == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
    value = low;
  }
  if ((value & 1u) == 0) {
    if (!space) [[unlikely]] return Status::Unsupported;
    const uint64_t limit = uint64_t{1} << (wide ? 36 : 32);
    uint64_t address = 0;
    if (!space->allocate(4096, 4096, limit, &address)) [[unlikely]] return Status::NoSpace;
    if ((address & 0xFFFu) != 0 || address >= limit || address == 0) [[unlikely]] {
      space->release(address, 4096);
      return Status::Invalid;
    }
    space_ = space;
    allocated_page_ = address;
    value = address | 1u;
    if (wide) {
      bridge.write32(reg::kBridgeIfpAddrG33 + 4, static_cast<uint32_t>(value >> 32));   // the address first, the enable with the low dword
      bridge.write32(reg::kBridgeIfpAddrG33, static_cast<uint32_t>(value));
    } else {
      bridge.write32(reg::kBridgeIfpAddr915, static_cast<uint32_t>(value));
    }
  }
  *page = value & ~uint64_t{0xFFF};
  return Status::Ok;
}

void IntelGen3ChipsetFlush::release(driver::IRegisterSpace& bridge) {
  page_ = nullptr;
  if (!allocated_page_ || !space_) return;
  if (chip_.g33_class()) {
    bridge.write32(reg::kBridgeIfpAddrG33, 0);
    bridge.write32(reg::kBridgeIfpAddrG33 + 4, 0);
  } else {
    bridge.write32(reg::kBridgeIfpAddr915, 0);
  }
  space_->release(allocated_page_, 4096);
  allocated_page_ = 0;
  space_ = nullptr;
}

Status IntelGen3ChipsetFlush::flush(ConstByteView written) {
  if (chip_.gen2()) {
    driver::dma_clean(written);
    const uint32_t hic = mmio_.read32(reg::kHic);
    if (hic == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
    mmio_.write32(reg::kHic, hic | reg::kHicFlush);
    uint32_t last = 0;
    if (!mmio_.poll32(reg::kHic, reg::kHicFlush, 0, time_, kHicTimeoutUs, kHicPollUs, &last)) [[unlikely]] {
      return last == 0xFFFFFFFFu ? Status::Dead : Status::Timeout;
    }
    return Status::Ok;
  }
  if (!page_) [[unlikely]] return Status::NotReady;
  driver::dma_clean(written);
  store_fence();
  page_->write32(0, 1);
  return Status::Ok;
}

// ---------------------------------------------------------------- GTT

Status IntelGen3Gtt::initialize(allocators::IAllocator& allocator, const MemoryLayout& layout, uint64_t keep_first, uint64_t keep_count) {
  total_entries_ = mappable_entries_ = 0;
  const uint64_t entries = layout.total_entries;
  if (entries == 0 || layout.mappable_entries > entries) [[unlikely]] return Status::BadArgument;
  if (table_offset_ > table_.length() || entries > (table_.length() - table_offset_) / 4) [[unlikely]] return Status::BadArgument;
  if (keep_first > entries || keep_count > entries - keep_first) [[unlikely]] return Status::BadArgument;
  release();
  if (!scratch_.allocate(allocator, 4096, 4096, driver::DmaZone::Below4G)) [[unlikely]] return Status::OutOfMemory;
  scratch_.clean();   // zeroed in RAM, not only in the CPU's cache
  if (!gtt_encode(chip_, scratch_.bus(), GttCache::Uncached, &scratch_entry_)) [[unlikely]] {
    scratch_.release();
    return Status::OutOfMemory;   // the allocator gave memory the device cannot reach
  }
  shadow_ = allocate_view<uint32_t>(allocator, entries);
  if (shadow_.empty()) [[unlikely]] {
    scratch_.release();
    return Status::OutOfMemory;
  }
  allocator_ = &allocator;
  for (uint64_t i = keep_first; i < keep_first + keep_count; ++i) shadow_[i] = table_.read32(table_offset_ + i * 4);
  total_entries_ = entries;
  mappable_entries_ = layout.mappable_entries;
  for (uint64_t i = 0; i < keep_first; ++i) write_entry(i, scratch_entry_);
  for (uint64_t i = keep_first + keep_count; i < entries; ++i) write_entry(i, scratch_entry_);
  return finish(keep_first + keep_count < entries ? entries - 1 : keep_first > 0 ? keep_first - 1 : 0);
}

Status IntelGen3Gtt::enable(driver::IRegisterSpace& bridge, uint32_t saved_pgtbl_ctl) {
  if (chip_.gen2()) {
    const uint16_t control = bridge.read16(reg::kBridgeGmchControl);
    if (control == 0xFFFF) [[unlikely]] return Status::Dead;
    bridge.write16(reg::kBridgeGmchControl, static_cast<uint16_t>(control | reg::kGmchEnable));
    const uint16_t back = bridge.read16(reg::kBridgeGmchControl);
    if (back == 0xFFFF) [[unlikely]] return Status::Dead;
    if ((back & reg::kGmchEnable) == 0) [[unlikely]] return Status::Invalid;
  } else {
    mmio_.write32(reg::kGfxFlushControl, 0);
  }
  uint32_t value = saved_pgtbl_ctl & ~reg::kPgtblEnable;
  if (chip_.pgtbl_enable_bit()) value |= reg::kPgtblEnable;
  mmio_.write32(reg::kPgtblCtl, value);
  if (chip_.pgtbl_enable_bit()) {
    const uint32_t back = mmio_.read32(reg::kPgtblCtl);
    if (back == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
    if ((back & reg::kPgtblEnable) == 0) [[unlikely]] return Status::Invalid;
  }
  if (chip_.gen3()) mmio_.write32(reg::kGfxFlushControl, 0);
  return Status::Ok;
}

Status IntelGen3Gtt::bind(uint64_t first, ArrayView<const uint64_t> pages, GttCache cache) {
  if (total_entries_ == 0) [[unlikely]] return Status::NotReady;
  const uint64_t count = pages.size();
  if (count == 0) return Status::Ok;
  if (first > total_entries_ || count > total_entries_ - first) [[unlikely]] return Status::BadArgument;
  uint32_t entry = 0;
  for (const uint64_t page : pages) {   // checked before anything is written
    if (!gtt_encode(chip_, page, cache, &entry)) [[unlikely]] return Status::BadArgument;
  }
  uint64_t index = first;
  for (const uint64_t page : pages) {
    (void)gtt_encode(chip_, page, cache, &entry);
    write_entry(index++, entry);
  }
  return finish(first + count - 1);
}

Status IntelGen3Gtt::clear(uint64_t first, uint64_t count) {
  if (total_entries_ == 0) [[unlikely]] return Status::NotReady;
  if (count == 0) return Status::Ok;
  if (first > total_entries_ || count > total_entries_ - first) [[unlikely]] return Status::BadArgument;
  for (uint64_t i = first; i < first + count; ++i) write_entry(i, scratch_entry_);
  return finish(first + count - 1);
}

Status IntelGen3Gtt::restore() {
  if (total_entries_ == 0) [[unlikely]] return Status::NotReady;
  for (uint64_t i = 0; i < total_entries_; ++i) table_.write32(table_offset_ + i * 4, shadow_[i]);
  return finish(total_entries_ - 1);
}

void IntelGen3Gtt::release() {
  if (allocator_) release_view(*allocator_, shadow_);
  allocator_ = nullptr;
  scratch_.release();
  total_entries_ = mappable_entries_ = 0;
}

Status IntelGen3Gtt::restore(ArrayView<const uint32_t> entries) {
  if (total_entries_ == 0) [[unlikely]] return Status::NotReady;
  if (entries.size() != total_entries_) [[unlikely]] return Status::BadArgument;
  uint64_t index = 0;
  for (const uint32_t entry : entries) write_entry(index++, entry);
  return finish(total_entries_ - 1);
}

uint32_t IntelGen3Gtt::read_entry(uint64_t index) const {
  if (index >= total_entries_) [[unlikely]] return 0;
  return table_.read32(table_offset_ + index * 4);
}

Status IntelGen3Gtt::finish(uint64_t last) {
  // 9.2: read back the last entry written (the writes have reached the table), then the chipset flush.
  const uint32_t back = table_.read32(table_offset_ + last * 4);
  if (back == 0xFFFFFFFFu && mmio_.read32(reg::kPgtblCtl) == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
  return flush_.flush();
}

Status IntelGen3Gtt::aperture_writes_done() {
  store_fence();
  if (!chip_.ggtt_not_coherent()) return Status::Ok;
  const Status flushed = flush_.flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  (void)mmio_.read32(reg::kRingTail);
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
