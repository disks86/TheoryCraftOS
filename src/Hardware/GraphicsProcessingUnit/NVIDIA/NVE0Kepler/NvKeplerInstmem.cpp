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


#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint32_t kBarInvalidateType = 0x5;   // 9.5: all pages of the PDB (0x1) | hub only (0x4), "when only the BAR VM changed"

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

NvKeplerStatus nvk_status_from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return S::Ok;
    case mf::NvMemFifoWait::Timeout: return S::Timeout;
    case mf::NvMemFifoWait::BadArgument: return S::BadArgument;
    case mf::NvMemFifoWait::Unsupported: return S::Unsupported;
    case mf::NvMemFifoWait::NoDevice: return S::DeviceLost;
  }
  return S::BadState;
}

NvKeplerStatus nvk_status_from_map(mf::NvMemFifoMapResult result) {
  switch (result) {
    case mf::NvMemFifoMapResult::Done: return S::Ok;
    case mf::NvMemFifoMapResult::OutOfMemory: return S::OutOfMemory;
    case mf::NvMemFifoMapResult::Unsupported: return S::Unsupported;
    case mf::NvMemFifoMapResult::NotReady: return S::BadState;
    default: return S::BadArgument;
  }
}

NvKeplerInstmem::NvKeplerInstmem(allocators::IAllocator& allocator, const NvKeplerChip& chip, driver::IRegisterSpace& bar0,
                                 driver::ITimeSource& time, INvKeplerVramWindows& windows)
    : allocator_(allocator), chip_(chip), bar0_(bar0), time_(time), windows_(windows), bar1_(allocator, *this), bar2_(allocator, *this) {}

NvKeplerStatus NvKeplerInstmem::start(const NvKeplerInstmemConfig& c) {
  if (started_) [[unlikely]] return S::BadArgument;
  const S described = nvk_memfifo_chip(chip_, &memfifo_);
  if (described != S::Ok) [[unlikely]] return described;
  // The heap: 1 MiB aligned (the PRAMIN window covers its first MiB), at least 2 MiB (the bootstrap area and room for channels), whole
  // 64 KiB units, inside the BAR2 space (BAR2 maps all of it) and below 2^40.
  const uint64_t bar2_space = c.halve_bar2 ? c.bar2_bytes / 2 : c.bar2_bytes;
  if ((c.heap_address & (kMiB - 1)) != 0 || c.heap_bytes < 2 * kMiB || (c.heap_bytes & 0xffff) != 0) [[unlikely]] return S::BadArgument;
  if (c.heap_address >= k40Bits || c.heap_bytes > k40Bits - c.heap_address || c.heap_bytes > bar2_space) [[unlikely]] return S::BadArgument;
  if (c.bar1_bytes == 0 || (c.bar1_bytes & 0xfff) != 0 || c.bar1_bytes > k40Bits) [[unlikely]] return S::BadArgument;
  if ((c.bar2_bytes & 0x1fff) != 0 || c.bar2_bytes > k40Bits) [[unlikely]] return S::BadArgument;

  config_ = c;
  started_ = true;
  // PRAMIN onto the heap; it stays there (the bootstrap objects are reached through it for as long as the driver runs).
  bar0_.write32(kNvKeplerPraminBase, static_cast<uint32_t>(c.heap_address >> 16));
  pramin_ = windows_.pramin();
  if (pramin_.size() < kBootBytes) [[unlikely]] {
    undo();
    return S::Unsupported;
  }
  if (!boot_.reset(c.heap_address, kBootBytes) || !heap_.reset(c.heap_address + kBootBytes, c.heap_bytes - kBootBytes)) [[unlikely]] {
    undo();
    return S::BadArgument;
  }
  const S status = bring_up();
  if (status != S::Ok) [[unlikely]] {
    undo();
    return status;
  }
  return S::Ok;
}

NvKeplerStatus NvKeplerInstmem::bind(uint32_t bar, const NvKeplerObject& block, mf::NvMemFifoAddressSpace& space, uint64_t bytes, bool halve) {
  const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
  if (!pdb.has_value()) [[unlikely]] return S::BadState;
  mf::NvMemFifoGf100Bar binding;
  binding.bar = bar;
  binding.block = block.view;
  binding.block_address = block.address;
  binding.space = pdb.value();
  binding.bar_bytes = bytes;
  binding.halve = halve;
  (bar == 1 ? bar1_bound_ : bar2_bound_) = true;   // from here on, undo() clears the binding again
  const S bound = nvk_bar_bind(bar0_, time_, chip_, binding);
  if (bound != S::Ok) [[unlikely]] return bound;
  return nvk_status_from_wait(mf::nvmf_tlb_invalidate(memfifo_, bar0_, time_, pdb.value().aperture, pdb.value().address,
                                                      mf::nvmf_invalidate_from_type(kBarInvalidateType)));
}

NvKeplerStatus NvKeplerInstmem::rebind(uint32_t bar) {
  if (bar != 1 && bar != 2) [[unlikely]] return S::BadArgument;
  if (!ready_ || !(bar == 1 ? bar1_bound_ : bar2_bound_)) [[unlikely]] return S::BadState;
  const S bound = bar == 1 ? bind(1, bar1_block_, bar1_, config_.bar1_bytes, false)
                           : bind(2, bar2_block_, bar2_, config_.bar2_bytes, config_.halve_bar2);
  if (bound != S::Ok) [[unlikely]] return bound;
  const S first = flush();
  if (first != S::Ok) [[unlikely]] return first;
  return flush();
}

NvKeplerStatus NvKeplerInstmem::bring_up() {
  mf::NvMemFifoSpaceConfig space;
  space.big_page_bytes = big_page_bytes();

  // BAR2: block and every table from the bootstrap area, the heap mapped linearly at offset 0.
  const Optional<NvKeplerObject> block2 = allocate(0x1000, 0x1000);
  if (!block2.has_value()) [[unlikely]] return S::OutOfMemory;
  bar2_block_ = block2.value();
  const uint64_t bar2_space = config_.halve_bar2 ? config_.bar2_bytes / 2 : config_.bar2_bytes;
  space.bytes = bar2_space;
  if (!bar2_.initialize(memfifo_, space)) [[unlikely]] return S::OutOfMemory;
  const S pre = nvk_status_from_map(bar2_.preallocate(0, config_.heap_bytes, 12));
  if (pre != S::Ok) [[unlikely]] return pre;
  mf::NvMemFifoMapRequest heap;
  heap.va = 0;
  heap.bytes = config_.heap_bytes;
  heap.aperture = mf::NvMemFifoAperture::Vram;
  heap.physical = config_.heap_address;
  heap.page_shift = 12;
  heap.kind = 0;
  const S mapped = nvk_status_from_map(bar2_.map(heap));
  if (mapped != S::Ok) [[unlikely]] return mapped;
  const S bound2 = bind(2, bar2_block_, bar2_, config_.bar2_bytes, config_.halve_bar2);
  if (bound2 != S::Ok) [[unlikely]] return bound2;
  bar2_view_ = windows_.bar2();
  if (bar2_view_.size() < config_.heap_bytes) [[unlikely]] return S::Unsupported;
  ready_ = true;

  // BAR1: block from the heap (through BAR2 now), tables on demand.
  const Optional<NvKeplerObject> block1 = allocate(0x1000, 0x1000);
  if (!block1.has_value()) [[unlikely]] return S::OutOfMemory;
  bar1_block_ = block1.value();
  space.bytes = config_.bar1_bytes;
  if (!bar1_.initialize(memfifo_, space)) [[unlikely]] return S::OutOfMemory;
  const S bound1 = bind(1, bar1_block_, bar1_, config_.bar1_bytes, false);
  if (bound1 != S::Ok) [[unlikely]] return bound1;
  if (!bar1_va_.reset(0, config_.bar1_bytes)) [[unlikely]] return S::BadArgument;
  return S::Ok;
}

void NvKeplerInstmem::undo() {
  if (bar1_bound_) (void)nvk_bar_unbind(bar0_, time_, chip_, 1);
  if (bar2_bound_) (void)nvk_bar_unbind(bar0_, time_, chip_, 2);
  bar1_bound_ = bar2_bound_ = false;
  ready_ = false;
  bar1_.shutdown();
  bar2_.shutdown();
  if (bar1_block_.valid()) (void)release(bar1_block_);
  if (bar2_block_.valid()) (void)release(bar2_block_);
  bar1_block_ = bar2_block_ = NvKeplerObject{};
  pramin_ = bar2_view_ = ByteView();
  boot_ = RangeAllocator<kRecords>();
  heap_ = RangeAllocator<kRecords>();
  bar1_va_ = RangeAllocator<256>();
  allocations_ = 0;
  drop_saved();
  started_ = false;
}

// ---- Suspend and resume (15.8 step 3) ----

template <class F>
void NvKeplerInstmem::walk_heap(F&& piece) const {
  uint64_t at = kBootBytes;
  for (uint32_t i = 0; i < discarded_count_; ++i) {
    const Discarded& d = discarded_[i];
    if (d.offset > at) piece(at, d.offset - at, true);
    piece(d.offset, d.bytes, false);
    at = d.offset + d.bytes;
  }
  if (config_.heap_bytes > at) piece(at, config_.heap_bytes - at, true);
}

void NvKeplerInstmem::drop_saved() {
  saved_boot_.reset();
  saved_heap_.reset();
  discarded_count_ = 0;
  suspended_ = false;
}

NvKeplerStatus NvKeplerInstmem::rebind_after_failed_suspend() {
  // BAR2 first (BAR1's tables are reached through it), then BAR1; the views are taken again.
  const S two = bind(2, bar2_block_, bar2_, config_.bar2_bytes, config_.halve_bar2);
  if (two != S::Ok) [[unlikely]] return two;
  bar2_view_ = windows_.bar2();
  if (bar2_view_.size() < config_.heap_bytes) [[unlikely]] return S::Unsupported;
  ready_ = true;
  if (!bar1_bound_) return bind(1, bar1_block_, bar1_, config_.bar1_bytes, false);
  return S::Ok;
}

NvKeplerStatus NvKeplerInstmem::suspend(ArrayView<const NvKeplerObject> discard) {
  if (!ready_ || suspended_) [[unlikely]] return S::BadState;
  if (discard.size() > kMaxDiscarded) [[unlikely]] return S::BadArgument;
  // The discard list as heap offsets, sorted (insertion sort of at most kMaxDiscarded entries), checked for overlaps.
  Discarded sorted[kMaxDiscarded];
  uint32_t count = 0;
  uint64_t discarded_bytes = 0;
  for (const NvKeplerObject& object : discard) {
    if (!object.valid() || object.address < config_.heap_address + kBootBytes) [[unlikely]] return S::BadArgument;
    const uint64_t offset = object.address - config_.heap_address;
    if (offset >= config_.heap_bytes || object.bytes > config_.heap_bytes - offset) [[unlikely]] return S::BadArgument;
    uint32_t pos = count;
    while (pos > 0 && sorted[pos - 1].offset > offset) {
      sorted[pos] = sorted[pos - 1];
      --pos;
    }
    sorted[pos] = Discarded{offset, object.bytes};
    ++count;
    discarded_bytes += object.bytes;
  }
  for (uint32_t i = 1; i < count; ++i) {
    if (sorted[i - 1].offset + sorted[i - 1].bytes > sorted[i].offset) [[unlikely]] return S::BadArgument;
  }
  // System memory for both copies before anything is changed.
  UniquePointer<ByteBuffer> boot = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  UniquePointer<ByteBuffer> heap = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  const uint64_t kept = config_.heap_bytes - kBootBytes - discarded_bytes;
  if (!boot || !heap || !boot->reserve_more(kBootBytes) || !heap->reserve_more(kept)) [[unlikely]] return S::OutOfMemory;
  for (uint32_t i = 0; i < count; ++i) discarded_[i] = sorted[i];
  discarded_count_ = count;
  // Every CPU write through the BARs has reached VRAM before it is read back.
  S status = flush();
  if (status != S::Ok) [[unlikely]] {
    discarded_count_ = 0;
    return status;
  }
  // The objects made after BAR2 existed, through BAR2.
  bool copied = true;
  walk_heap([&](uint64_t offset, uint64_t bytes, bool keep) {
    ByteView piece;
    if (keep) copied = copied && bar2_view_.try_subview(offset, bytes, &piece) && heap->append(ConstByteView(piece));
  });
  if (!copied) [[unlikely]] {
    discarded_count_ = 0;
    return S::BadState;
  }
  // BAR2 off, then the bootstrap area through PRAMIN.
  status = nvk_bar_unbind(bar0_, time_, chip_, 2);
  bar2_bound_ = false;
  ready_ = false;
  bar2_view_ = ByteView();
  if (status != S::Ok) [[unlikely]] {
    discarded_count_ = 0;
    (void)rebind_after_failed_suspend();
    return status;
  }
  bar0_.write32(kNvKeplerPraminBase, static_cast<uint32_t>(config_.heap_address >> 16));
  pramin_ = windows_.pramin();
  if (pramin_.size() < kBootBytes || !boot->append(ConstByteView(pramin_.first(kBootBytes)))) [[unlikely]] {
    discarded_count_ = 0;
    (void)rebind_after_failed_suspend();
    return S::Unsupported;
  }
  // BAR1 off.
  status = nvk_bar_unbind(bar0_, time_, chip_, 1);
  bar1_bound_ = false;
  if (status != S::Ok) [[unlikely]] {
    discarded_count_ = 0;
    (void)rebind_after_failed_suspend();
    return status;
  }
  saved_boot_ = static_cast<UniquePointer<ByteBuffer>&&>(boot);
  saved_heap_ = static_cast<UniquePointer<ByteBuffer>&&>(heap);
  suspended_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerInstmem::resume() {
  if (!suspended_ || !saved_boot_ || !saved_heap_) [[unlikely]] return S::BadState;
  // The bootstrap area first, through PRAMIN: it holds BAR2's instance block and page tables.
  bar0_.write32(kNvKeplerPraminBase, static_cast<uint32_t>(config_.heap_address >> 16));
  pramin_ = windows_.pramin();
  if (pramin_.size() < kBootBytes || saved_boot_->size() != kBootBytes) [[unlikely]] return S::Unsupported;
  if (!pramin_.first(kBootBytes).copy_from(saved_boot_->view())) [[unlikely]] return S::BadState;
  S status = bind(2, bar2_block_, bar2_, config_.bar2_bytes, config_.halve_bar2);
  if (status != S::Ok) [[unlikely]] return status;
  bar2_view_ = windows_.bar2();
  if (bar2_view_.size() < config_.heap_bytes) [[unlikely]] return S::Unsupported;
  ready_ = true;
  // The rest through BAR2; the objects whose contents were lost are zeroed.
  ConstByteView saved = saved_heap_->view();
  uint64_t from = 0;
  bool restored = true;
  walk_heap([&](uint64_t offset, uint64_t bytes, bool keep) {
    ByteView piece;
    ConstByteView source;
    if (!restored || !bar2_view_.try_subview(offset, bytes, &piece)) [[unlikely]] {
      restored = false;
      return;
    }
    if (!keep) {
      piece.fill(0);
      return;
    }
    restored = saved.try_subview(from, bytes, &source) && piece.copy_from(source);
    from += bytes;
  });
  if (!restored || from != saved.size()) [[unlikely]] return S::BadState;
  status = flush();
  if (status != S::Ok) [[unlikely]] return status;
  // BAR1 last: its instance block and page tables came back with the heap.
  status = bind(1, bar1_block_, bar1_, config_.bar1_bytes, false);
  if (status != S::Ok) [[unlikely]] return status;
  drop_saved();
  return S::Ok;
}

void NvKeplerInstmem::stop() {
  if (!started_) return;
  undo();
}

Optional<ByteView> NvKeplerInstmem::view_of(uint64_t address, uint64_t bytes) const {
  if (address < config_.heap_address) [[unlikely]] return {};
  const uint64_t offset = address - config_.heap_address;
  ByteView view;
  const ByteView& window = ready_ ? bar2_view_ : pramin_;
  if (!window.try_subview(offset, bytes, &view)) [[unlikely]] return {};
  return view;
}

Optional<NvKeplerObject> NvKeplerInstmem::allocate(uint64_t bytes, uint64_t align) {
  if (!started_ || suspended_ || bytes == 0 || !power_of_two(align) || align < 16 || align > 0x10000 || bytes > config_.heap_bytes)
      [[unlikely]] {
    return {};
  }
  const uint64_t rounded = (bytes + 15) & ~uint64_t{15};
  Optional<uint64_t> address;
  if (ready_) address = heap_.allocate(rounded, align);
  if (!address.has_value()) address = boot_.allocate(rounded, align);
  if (!address.has_value()) return {};
  const Optional<ByteView> view = view_of(address.value(), rounded);
  if (!view.has_value()) [[unlikely]] {
    const bool in_boot = address.value() < config_.heap_address + kBootBytes;
    (void)(in_boot ? boot_.release(address.value()) : heap_.release(address.value()));
    return {};
  }
  view.value().fill(0);
  ++allocations_;
  NvKeplerObject object;
  object.address = address.value();
  object.bytes = rounded;
  object.view = view.value();
  return object;
}

bool NvKeplerInstmem::release(const NvKeplerObject& object) {
  if (!started_ || !object.valid() || object.address < config_.heap_address) [[unlikely]] return false;
  const bool in_boot = object.address < config_.heap_address + kBootBytes;
  if (!(in_boot ? boot_.release(object.address) : heap_.release(object.address))) [[unlikely]] return false;
  --allocations_;
  return true;
}

NvKeplerStatus NvKeplerInstmem::flush() {
  if (!started_) [[unlikely]] return S::BadState;
  return nvk_status_from_wait(mf::nvmf_bar_flush(memfifo_, bar0_, time_));
}

Optional<uint64_t> NvKeplerInstmem::bar1_map(uint64_t vram, uint64_t bytes, uint8_t kind) {
  if (!ready_) [[unlikely]] return {};
  constexpr uint8_t page_shift = 12;
  const uint64_t page = uint64_t{1} << page_shift;
  if (bytes == 0 || (bytes & (page - 1)) != 0 || (vram & (page - 1)) != 0) [[unlikely]] return {};
  const Optional<uint64_t> va = bar1_va_.allocate(bytes, page);
  if (!va.has_value()) return {};
  mf::NvMemFifoMapRequest request;
  request.va = va.value();
  request.bytes = bytes;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = vram;
  request.page_shift = page_shift;
  request.kind = kind;
  if (bar1_.map(request) != mf::NvMemFifoMapResult::Done) [[unlikely]] {
    (void)bar1_va_.release(va.value());
    return {};
  }
  const Optional<mf::NvMemFifoPdb> pdb = bar1_.pdb();
  if (!pdb.has_value() || mf::nvmf_tlb_invalidate(memfifo_, bar0_, time_, pdb.value().aperture, pdb.value().address,
                                                  mf::nvmf_invalidate_from_type(kBarInvalidateType)) != mf::NvMemFifoWait::Ok) [[unlikely]] {
    (void)bar1_.unmap(va.value(), bytes);
    (void)bar1_va_.release(va.value());
    return {};
  }
  return va.value();
}

bool NvKeplerInstmem::bar1_unmap(uint64_t offset) {
  if (!ready_) [[unlikely]] return false;
  uint64_t bytes = 0;
  if (!bar1_va_.release(offset, &bytes)) [[unlikely]] return false;
  if (bar1_.unmap(offset, bytes) != mf::NvMemFifoMapResult::Done) [[unlikely]] return false;
  const Optional<mf::NvMemFifoPdb> pdb = bar1_.pdb();
  if (!pdb.has_value()) [[unlikely]] return false;
  return mf::nvmf_tlb_invalidate(memfifo_, bar0_, time_, pdb.value().aperture, pdb.value().address,
                                 mf::nvmf_invalidate_from_type(kBarInvalidateType)) == mf::NvMemFifoWait::Ok;
}

Optional<ByteView> NvKeplerInstmem::bar1_view(uint64_t offset, uint64_t bytes) {
  if (!ready_) [[unlikely]] return {};
  ByteView view;
  if (!windows_.bar1().try_subview(offset, bytes, &view)) [[unlikely]] return {};
  return view;
}

bool NvKeplerInstmem::allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) {
  if (out == nullptr) [[unlikely]] return false;
  const Optional<NvKeplerObject> object = allocate(bytes, align < 16 ? 16 : align);
  if (!object.has_value()) return false;
  out->address = object.value().address;
  out->aperture = mf::NvMemFifoAperture::Vram;
  out->view = object.value().view;
  out->handle = object.value().address;
  return true;
}

void NvKeplerInstmem::free_table(const mf::NvMemFifoTable& table) {
  NvKeplerObject object;
  object.address = table.address;
  object.bytes = table.view.size();
  (void)release(object);
}

void NvKeplerInstmem::tables_written() {
  // Tables are written through PRAMIN or BAR2; both reach VRAM through the BAR write path. A timeout here shows up again at the next
  // flush that is checked (the TLB invalidate after every map() is the caller's).
  (void)mf::nvmf_bar_flush(memfifo_, bar0_, time_);
}

}  // namespace hardware::nv_kepler
