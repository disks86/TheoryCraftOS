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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

namespace {
constexpr uint64_t kPage = mf::kNvmfGartPage;
constexpr uint32_t kPfbVramSize = 0x10020c;
constexpr uint32_t kGartControl = 0x100800;
constexpr uint32_t kNv44Size = 0x100804;
constexpr uint32_t kNv44Flush = 0x100808;
constexpr uint32_t kNv41Flush = 0x100810;
constexpr uint32_t kNv44FlushLimit = 0x100814;
constexpr uint32_t kNv44Dummy = 0x100818;
constexpr uint32_t kGartState = 0x100820;
constexpr uint32_t kNv44Unknown82c = 0x10082c;
constexpr uint32_t kNv44Unknown850 = 0x100850;
constexpr uint32_t kPbusPcie = 0x10008c;
constexpr uint64_t kFlushTimeoutUs = 2'000'000;   // section 6: every wait is bounded by 2 s
constexpr uint64_t kFlushIntervalUs = 10;

// The NV44 enable sequence of section 9, written here rather than through MemoryAndFifo, whose aperture-size word divides the page count
// by four a second time (status file, integration request R1). `table_instance` is the table's instance address: the VRAM address of its
// 512 KiB block is vram - ((instance >> 19) + 1) << 19 (the Curie reversal unit is 512 KiB).
[[nodiscard]] bool nv44_enable(driver::IRegisterSpace& bar0, uint32_t table_instance, uint64_t dummy, uint64_t aperture) {
  const uint32_t vram = bar0.read32(kPfbVramSize) & 0xff000000u;
  const uint64_t below = ((uint64_t{table_instance} >> 19) + 1) << 19;
  if (vram == 0 || below > vram || dummy >= (uint64_t{1} << 32) || aperture >= (uint64_t{1} << 32)) [[unlikely]] return false;
  bar0.write32(kNv44Unknown850, 0x80000000u);
  bar0.write32(kNv44Dummy, static_cast<uint32_t>(dummy));
  bar0.write32(kNv44Size, static_cast<uint32_t>(aperture));
  bar0.write32(kNv44Unknown850, 0x00008000u);
  bar0.set_bits32(kPbusPcie, 1u << 9);
  bar0.write32(kGartState, 0);
  bar0.write32(kNv44Unknown82c, 1);
  bar0.write32(kGartControl, static_cast<uint32_t>(vram - below) | 0x10u);
  return true;
}
}  // namespace

Nv30Status Nv30Gart::initialize(const Nv30Chip& chip, Nv30Instmem& instmem, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                bool pcie) {
  shutdown();
  if (!instmem.ready()) [[unlikely]] return Nv30Status::Unsupported;
  instmem_ = &instmem;
  bar0_ = &bar0;
  time_ = &time;
  kind_ = pcie ? chip.row.gart : Nv30GartKind::Nv04;
  if (kind_ == Nv30GartKind::Nv04) {
    aperture_ = kNv30Nv04GartBytes;
    table_bytes_ = static_cast<uint32_t>(8 + 4 * (aperture_ / kPage));
    const Optional<uint32_t> at = instmem.allocate(Nv30InstRegion::Objects, table_bytes_, 16);
    if (!at.has_value()) [[unlikely]] return Nv30Status::OutOfMemory;
    table_ = at.value();
    table_from_heap_ = true;
  } else {
    const Optional<uint32_t> block = instmem.curie_gart_block();
    if (!block.has_value()) [[unlikely]] return Nv30Status::Unsupported;
    aperture_ = kNv30PcieGartBytes;
    table_bytes_ = static_cast<uint32_t>(4 * (aperture_ / kPage));
    table_ = block.value();
  }
  table_bytes_ = (table_bytes_ + 15u) & ~15u;
  const ByteView table = instmem.shadow(table_, table_bytes_);
  if (table.empty() || !space_.reset(kPage, aperture_ - kPage)) [[unlikely]] {
    shutdown();
    return Nv30Status::BadArgument;
  }
  table.fill(0);
  bool ok = true;
  switch (kind_) {
    case Nv30GartKind::Nv04:
      ok = mf::nvmf_nv04_gart_header(table, static_cast<uint32_t>(aperture_ / kPage)) && instmem.commit(table_, table_bytes_);
      break;
    case Nv30GartKind::Nv41:
      ok = instmem.commit(table_, table_bytes_) && mf::nvmf_nv41_gart_init(bar0, table_) && flush();
      break;
    case Nv30GartKind::Nv44: {
      if (!dummy_.allocate(allocator_, mf::kNvmfNv44DummyBytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] {
        shutdown();
        return Nv30Status::OutOfMemory;
      }
      dummy_.clean();
      // The table must fill one 512 KiB-aligned block of instance memory (section 9).
      ok = (table_ & (mf::kNvmfNv44TableAlign - 1)) == 0 && table_bytes_ <= mf::kNvmfNv44TableAlign &&
           mf::nvmf_nv44_gart_fill(table, dummy_.bus()) && instmem.commit(table_, table_bytes_) &&
           nv44_enable(bar0, table_, dummy_.bus(), aperture_) && flush();
      break;
    }
  }
  if (!ok) [[unlikely]] {
    const bool timed_out = kind_ != Nv30GartKind::Nv04;
    shutdown();
    return timed_out ? Nv30Status::Timeout : Nv30Status::BadArgument;
  }
  ready_ = true;
  return Nv30Status::Ok;
}

void Nv30Gart::shutdown() {
  if (instmem_ && table_from_heap_) (void)instmem_->release(table_);
  table_from_heap_ = false;
  table_ = 0;
  table_bytes_ = 0;
  aperture_ = 0;
  ready_ = false;
  dummy_.release();
}

Optional<uint32_t> Nv30Gart::entry_offset(uint32_t index) const {
  switch (kind_) {
    case Nv30GartKind::Nv04: return 8 + 4 * index;
    case Nv30GartKind::Nv41: return 4 * index;
    case Nv30GartKind::Nv44: return 16 * (index / 4);
  }
  return {};
}

bool Nv30Gart::set_page(uint32_t index, uint64_t physical) {
  const ByteView table = instmem_->shadow(table_, table_bytes_);
  switch (kind_) {
    case Nv30GartKind::Nv04: return mf::nvmf_nv04_gart_set(table, index, physical);
    case Nv30GartKind::Nv41: return mf::nvmf_nv41_gart_set(table, index, physical);
    case Nv30GartKind::Nv44: return mf::nvmf_nv44_gart_set(table, index, physical);
  }
  return false;
}

bool Nv30Gart::clear_page(uint32_t index) {
  const ByteView table = instmem_->shadow(table_, table_bytes_);
  switch (kind_) {
    case Nv30GartKind::Nv04: return mf::nvmf_store32(table, 8 + uint64_t{4} * index, 0);
    case Nv30GartKind::Nv41: return mf::nvmf_nv41_gart_clear(table, index);
    case Nv30GartKind::Nv44: return mf::nvmf_nv44_gart_set(table, index, dummy_.bus());
  }
  return false;
}

// Writes the table words that hold pages [first, first + count) to the hardware.
bool Nv30Gart::commit_pages(uint32_t first, uint32_t count) {
  const Optional<uint32_t> begin = entry_offset(first);
  const Optional<uint32_t> end = entry_offset(first + count - 1);
  if (!begin.has_value() || !end.has_value()) [[unlikely]] return false;
  const uint32_t last_word = kind_ == Nv30GartKind::Nv44 ? end.value() + 12 : end.value();
  return instmem_->commit(table_ + begin.value(), last_word + 4 - begin.value());
}

// Section 9: the flushes wait for the done bit to SET (NV41 bit 5 of 0x100810, NV44 bit 0 of 0x100808), then write 0. MemoryAndFifo's
// flushes wait for it to clear (status file, integration request R1), so they are written here.
bool Nv30Gart::flush() {
  switch (kind_) {
    case Nv30GartKind::Nv04: return true;   // the page list is read through instance memory: the commit's read-back is the flush
    case Nv30GartKind::Nv41: {
      bar0_->write32(kNv41Flush, 0x22);
      const bool done = bar0_->poll32(kNv41Flush, 0x20, 0x20, *time_, kFlushTimeoutUs, kFlushIntervalUs);
      bar0_->write32(kNv41Flush, 0);
      return done;
    }
    case Nv30GartKind::Nv44: {
      bar0_->write32(kNv44FlushLimit, static_cast<uint32_t>(aperture_ - kPage));
      bar0_->write32(kNv44Flush, 0x20);
      const bool done = bar0_->poll32(kNv44Flush, 0x1, 0x1, *time_, kFlushTimeoutUs, kFlushIntervalUs);
      bar0_->write32(kNv44Flush, 0);
      return done;
    }
  }
  return false;
}

Optional<uint64_t> Nv30Gart::map(ArrayView<const uint64_t> pages) {
  if (!ready_ || pages.empty() || pages.size() > aperture_ / kPage) [[unlikely]] return {};
  for (const uint64_t page : pages) {
    if ((page & (kPage - 1)) != 0) [[unlikely]] return {};
  }
  const Optional<uint64_t> at = space_.allocate(pages.size() * kPage, kPage);
  if (!at.has_value()) return {};
  const uint32_t first = static_cast<uint32_t>(at.value() / kPage);
  const uint32_t count = static_cast<uint32_t>(pages.size());
  uint32_t done = 0;
  bool ok = true;
  for (const uint64_t page : pages) {
    if (!set_page(first + done, page)) [[unlikely]] {
      ok = false;
      break;
    }
    ++done;
  }
  if (ok) ok = commit_pages(first, count) && flush();
  if (!ok) [[unlikely]] {
    for (uint32_t i = 0; i < done; ++i) (void)clear_page(first + i);
    if (done != 0) (void)commit_pages(first, done);
    (void)flush();
    (void)space_.release(at.value());
    return {};
  }
  return at.value();
}

Nv30Status Nv30Gart::unmap(uint64_t offset) {
  if (!ready_) [[unlikely]] return Nv30Status::Unsupported;
  uint64_t bytes = 0;
  if (!space_.release(offset, &bytes)) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t first = static_cast<uint32_t>(offset / kPage);
  const uint32_t count = static_cast<uint32_t>(bytes / kPage);
  for (uint32_t i = 0; i < count; ++i) {
    if (!clear_page(first + i)) [[unlikely]] return Nv30Status::BadArgument;
  }
  if (!commit_pages(first, count)) [[unlikely]] return Nv30Status::BadArgument;
  return flush() ? Nv30Status::Ok : Nv30Status::Timeout;
}

Optional<uint64_t> Nv30Gart::translate(uint64_t offset) const {
  if (!ready_ || offset >= aperture_) [[unlikely]] return {};
  const uint32_t index = static_cast<uint32_t>(offset / kPage);
  const ConstByteView table = instmem_->shadow(table_, table_bytes_);
  uint32_t entry = 0;
  switch (kind_) {
    case Nv30GartKind::Nv04:
      if (!mf::nvmf_load32(table, 8 + uint64_t{4} * index, &entry) || (entry & 1) == 0) return {};
      return uint64_t{entry & 0xfffff000u} + offset % kPage;
    case Nv30GartKind::Nv41:
      if (!mf::nvmf_load32(table, uint64_t{4} * index, &entry) || (entry & 1) == 0) return {};
      return (uint64_t{entry & ~0x1fu} << 7) + offset % kPage;
    case Nv30GartKind::Nv44: {
      uint64_t physical = 0;
      if (!mf::nvmf_nv44_gart_page(table, index, &physical) || physical == dummy_.bus()) return {};
      return physical + offset % kPage;
    }
  }
  return {};
}

Optional<uint32_t> Nv30Gart::create_dma_object(Nv30Objects& objects, uint32_t cls, mf::NvMemFifoDmaAccess access, uint64_t offset,
                                               uint64_t bytes) {
  if (!ready_ || bytes == 0 || offset >= aperture_ || bytes > aperture_ - offset) [[unlikely]] return {};
  if (kind_ != Nv30GartKind::Nv04) return objects.create_dma(cls, mf::NvMemFifoDmaTarget::Pci, access, offset, bytes - 1);
  // NV04 table: the object holds one page frame, so the whole window must be one physically contiguous run of mapped pages.
  const Optional<uint64_t> base = translate(offset);
  if (!base.has_value()) [[unlikely]] return {};
  for (uint64_t at = (offset & ~(kPage - 1)) + kPage; at < offset + bytes; at += kPage) {
    const Optional<uint64_t> page = translate(at);
    if (!page.has_value() || page.value() != base.value() - offset % kPage + (at - (offset & ~(kPage - 1)))) [[unlikely]] return {};
  }
  if (access != mf::NvMemFifoDmaAccess::ReadWrite) [[unlikely]] return {};   // the page-list object form is read-write (section 9)
  return objects.create_gart_dma(cls, table_, table_bytes_, offset, bytes - 1);
}

}  // namespace hardware::nv_nv30
