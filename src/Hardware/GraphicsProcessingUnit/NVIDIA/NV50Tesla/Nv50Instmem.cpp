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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"

namespace hardware::nv_nv50 {

namespace mf = nv_memfifo;
using S = Nv50InstmemStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint64_t kMaxDefaultHeap = 32 * kMiB;
constexpr uint32_t kDmaObjectStride = 0x20;   // two 24-byte objects, 16-byte aligned

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

S from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return S::Ok;
    case mf::NvMemFifoWait::Timeout: return S::Timeout;
    case mf::NvMemFifoWait::NoDevice: return S::NoDevice;
    default: return S::BadArgument;
  }
}

}  // namespace

const char* nv50_instmem_status_name(Nv50InstmemStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::BadArgument: return "bad argument";
    case S::NoWindow: return "VRAM window not mapped";
    case S::OutOfMemory: return "out of instance memory";
    case S::MapFailed: return "BAR3 mapping refused";
    case S::Timeout: return "BAR flush timed out";
    case S::NoDevice: return "device does not answer";
    case S::NotReady: return "not started";
  }
  return "unknown";
}

uint64_t nv50_instmem_default_bytes(uint64_t bar3_bytes) {
  const uint64_t bytes = bar3_bytes < kMaxDefaultHeap ? bar3_bytes : kMaxDefaultHeap;
  return bytes & ~uint64_t{0xffff};
}

Nv50Instmem::Nv50Instmem(allocators::IAllocator& allocator, const mf::NvMemFifoChip& chip, driver::IRegisterSpace& bar0,
                         driver::ITimeSource& time, INv50VramWindows& windows)
    : allocator_(allocator), chip_(chip), bar0_(bar0), time_(time), windows_(windows), bar1_(allocator, *this), bar3_(allocator, *this) {}

Nv50InstmemStatus Nv50Instmem::start(const Nv50InstmemConfig& c) {
  if (started_ || chip_.mmu != mf::NvMemFifoMmuFormat::Nv50) [[unlikely]] return S::BadArgument;
  // The heap: 1 MiB aligned (the PRAMIN window covers its first MiB), at least 2 MiB (the bootstrap area and room for channels), whole
  // 64 KiB units, inside BAR3 (BAR3 maps all of it) and below 2^40.
  if ((c.heap_address & (kMiB - 1)) != 0 || c.heap_bytes < 2 * kMiB || (c.heap_bytes & 0xffff) != 0) [[unlikely]] return S::BadArgument;
  if (c.heap_address >= k40Bits || c.heap_bytes > k40Bits - c.heap_address || c.heap_bytes > c.bar3_bytes) [[unlikely]] return S::BadArgument;
  if (c.bar1_bytes == 0 || (c.bar1_bytes & 0xfff) != 0 || c.bar1_bytes > mf::kNvmfNv50Bar2Start) [[unlikely]] return S::BadArgument;
  if ((c.bar3_bytes & 0xfff) != 0 || c.bar3_bytes > k40Bits - mf::kNvmfNv50Bar2Start) [[unlikely]] return S::BadArgument;
  if ((c.stolen_base & 0xfff) != 0 || (c.stolen_base != 0 && !chip_.stolen_memory)) [[unlikely]] return S::BadArgument;

  config_ = c;
  started_ = true;
  // 7.1 step 9: PRAMIN onto the heap; it stays there (the bootstrap objects are reached through it for as long as the driver runs).
  bar0_.write32(kPraminBase, static_cast<uint32_t>(c.heap_address >> 16));
  pramin_ = windows_.pramin();
  if (pramin_.size() < kBootBytes) [[unlikely]] {
    undo();
    return S::NoWindow;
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

Nv50InstmemStatus Nv50Instmem::bring_up() {
  // 9.4 steps 1-2: the BAR block, its page directory unused everywhere.
  const Optional<Nv50Object> block = allocate(mf::kNvmfNv50BarBlockBytes, 0x1000);
  if (!block.has_value()) [[unlikely]] return S::OutOfMemory;
  block_ = block.value();
  if (!mf::nvmf_nv50_clear_page_directory(chip_, block_.view)) [[unlikely]] return S::BadArgument;

  // Step 3: BAR3 at 0x0100000000 with every table up front, the heap mapped linearly; BAR1 at 0. Both join the one page directory.
  mf::NvMemFifoSpaceConfig space3;
  space3.start = mf::kNvmfNv50Bar2Start;
  space3.bytes = config_.bar3_bytes;
  space3.stolen_base = config_.stolen_base;
  if (!bar3_.initialize(chip_, space3)) [[unlikely]] return S::OutOfMemory;
  if (bar3_.preallocate(space3.start, space3.bytes, 12) != mf::NvMemFifoMapResult::Done) [[unlikely]] return S::OutOfMemory;
  if (!bar3_.join(block_.view)) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoMapRequest heap;
  heap.va = space3.start;
  heap.bytes = config_.heap_bytes;
  heap.aperture = mf::NvMemFifoAperture::Vram;
  heap.physical = config_.heap_address;
  heap.page_shift = 12;
  heap.kind = 0;
  if (bar3_.map(heap) != mf::NvMemFifoMapResult::Done) [[unlikely]] return S::MapFailed;

  mf::NvMemFifoSpaceConfig space1;
  space1.start = 0;
  space1.bytes = config_.bar1_bytes;
  space1.stolen_base = config_.stolen_base;
  if (!bar1_.initialize(chip_, space1)) [[unlikely]] return S::OutOfMemory;
  if (!bar1_.join(block_.view)) [[unlikely]] return S::BadArgument;

  // Steps 4-7: the DMA objects right after the page directory, then the registers (MemoryAndFifo writes the remap words first).
  const uint32_t pd_end = chip_.nv50_pd_offset + 0x4000;
  bar1_dma_ = pd_end;
  bar3_dma_ = pd_end + kDmaObjectStride;
  const S written = write_bar_registers();
  if (written != S::Ok) [[unlikely]] return written;

  bar3_view_ = windows_.bar3();
  if (bar3_view_.size() < config_.heap_bytes) [[unlikely]] return S::NoWindow;
  if (!bar1_va_.reset(0, config_.bar1_bytes)) [[unlikely]] return S::BadArgument;
  ready_ = true;
  return S::Ok;
}

Nv50InstmemStatus Nv50Instmem::write_bar_registers() {
  mf::NvMemFifoNv50Bars bars;
  bars.instance_address = block_.address;
  bars.block = block_.view;
  bars.bar1_bytes = config_.bar1_bytes;
  bars.bar2_bytes = config_.bar3_bytes;
  bars.bar1_dma_offset = bar1_dma_;
  bars.bar2_dma_offset = bar3_dma_;
  registers_written_ = true;
  const S setup = from_wait(mf::nvmf_nv50_bar_setup(chip_, bar0_, time_, bars));
  if (setup != S::Ok) [[unlikely]] return setup;
  // Step 8: the BAR TLB (client 6).
  return from_wait(mf::nvmf_nv50_tlb_flush(chip_, bar0_, time_, mf::kNvmfNv50TlbBar));
}

Nv50InstmemStatus Nv50Instmem::suspend() {
  if (!ready_ || suspended_) [[unlikely]] return S::NotReady;
  // What the CPU wrote last must be in VRAM before it is read back.
  const S flushed = from_wait(flush());
  if (flushed != S::Ok) [[unlikely]] return flushed;
  ByteView heap;
  if (!bar3_view_.try_subview(0, config_.heap_bytes, &heap)) [[unlikely]] return S::NoWindow;
  saved_.emplace(allocator_);
  if (!saved_.value().append(ConstByteView(heap))) [[unlikely]] {
    saved_.reset();
    return S::OutOfMemory;
  }
  (void)mf::nvmf_nv50_bar_disable(chip_, bar0_);
  ready_ = false;
  suspended_ = true;
  return S::Ok;
}

Nv50InstmemStatus Nv50Instmem::resume() {
  if (!suspended_ || !saved_.has_value() || saved_.value().size() != config_.heap_bytes) [[unlikely]] return S::NotReady;
  const ConstByteView saved = saved_.value().view();
  // The windows are those of the start: the BARs keep their bus addresses across the sleep (the PCI configuration is restored first).
  ByteView boot, rest;
  if (!pramin_.try_subview(0, kBootBytes, &boot) || !bar3_view_.try_subview(kBootBytes, config_.heap_bytes - kBootBytes, &rest)) [[unlikely]] {
    return S::NoWindow;
  }
  bar0_.write32(kPraminBase, static_cast<uint32_t>(config_.heap_address >> 16));
  (void)boot.copy_from(saved.first(kBootBytes));
  const S flushed = from_wait(flush());
  if (flushed != S::Ok) [[unlikely]] return flushed;
  const S written = write_bar_registers();
  if (written != S::Ok) [[unlikely]] return written;
  (void)rest.copy_from(saved.subview(kBootBytes, config_.heap_bytes - kBootBytes));
  const S last = from_wait(flush());
  if (last != S::Ok) [[unlikely]] return last;
  saved_.reset();
  ready_ = true;
  suspended_ = false;
  return S::Ok;
}

void Nv50Instmem::undo() {
  if (registers_written_) (void)mf::nvmf_nv50_bar_disable(chip_, bar0_);
  registers_written_ = false;
  ready_ = false;
  bar1_.shutdown();
  bar3_.shutdown();
  if (block_.valid()) (void)release(block_);
  block_ = Nv50Object{};
  pramin_ = ByteView();
  bar3_view_ = ByteView();
  boot_ = RangeAllocator<kRecords>();
  heap_ = RangeAllocator<kRecords>();
  bar1_va_ = RangeAllocator<256>();
  allocations_ = 0;
  bar1_dma_ = bar3_dma_ = 0;
  saved_.reset();
  suspended_ = false;
  started_ = false;
}

void Nv50Instmem::stop() {
  if (!started_) return;
  undo();
}

Optional<ByteView> Nv50Instmem::view_of(uint64_t address, uint64_t bytes) const {
  if (address < config_.heap_address) [[unlikely]] return {};
  const uint64_t offset = address - config_.heap_address;
  ByteView view;
  const ByteView& window = ready_ ? bar3_view_ : pramin_;
  if (!window.try_subview(offset, bytes, &view)) [[unlikely]] return {};
  return view;
}

Optional<Nv50Object> Nv50Instmem::allocate(uint64_t bytes, uint64_t align) {
  if (!started_ || suspended_ || bytes == 0 || !power_of_two(align) || align < 16 || align > 0x10000 || bytes > config_.heap_bytes) [[unlikely]] return {};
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
  Nv50Object object;
  object.address = address.value();
  object.bytes = rounded;
  object.view = view.value();
  return object;
}

bool Nv50Instmem::release(const Nv50Object& object) {
  if (!started_ || !object.valid() || object.address < config_.heap_address) [[unlikely]] return false;
  const bool in_boot = object.address < config_.heap_address + kBootBytes;
  if (!(in_boot ? boot_.release(object.address) : heap_.release(object.address))) [[unlikely]] return false;
  --allocations_;
  return true;
}

mf::NvMemFifoWait Nv50Instmem::flush() { return mf::nvmf_bar_flush(chip_, bar0_, time_); }

Optional<uint64_t> Nv50Instmem::bar1_map(uint64_t vram, uint64_t bytes, uint8_t kind, uint8_t page_shift) {
  if (!ready_ || (page_shift != 12 && page_shift != 16)) [[unlikely]] return {};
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
  if (mf::nvmf_nv50_tlb_flush(chip_, bar0_, time_, mf::kNvmfNv50TlbBar) != mf::NvMemFifoWait::Ok) [[unlikely]] {
    (void)bar1_.unmap(va.value(), bytes);
    (void)bar1_va_.release(va.value());
    return {};
  }
  return va.value();
}

bool Nv50Instmem::bar1_unmap(uint64_t offset) {
  if (!ready_) [[unlikely]] return false;
  uint64_t bytes = 0;
  if (!bar1_va_.release(offset, &bytes)) [[unlikely]] return false;
  if (bar1_.unmap(offset, bytes) != mf::NvMemFifoMapResult::Done) [[unlikely]] return false;
  return mf::nvmf_nv50_tlb_flush(chip_, bar0_, time_, mf::kNvmfNv50TlbBar) == mf::NvMemFifoWait::Ok;
}

bool Nv50Instmem::allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) {
  const Optional<Nv50Object> object = allocate(bytes, align < 16 ? 16 : align);
  if (!object.has_value()) return false;
  out->address = object.value().address;
  out->aperture = mf::NvMemFifoAperture::Vram;
  out->view = object.value().view;
  out->handle = object.value().address;
  return true;
}

void Nv50Instmem::free_table(const mf::NvMemFifoTable& table) {
  Nv50Object object;
  object.address = table.address;
  object.bytes = table.view.size();
  (void)release(object);
}

void Nv50Instmem::tables_written() {
  // Tables are written through PRAMIN or BAR3; both reach VRAM through the BAR write path. A timeout here shows up again at the next
  // flush that is checked (the TLB flush after every map() is the caller's).
  (void)mf::nvmf_bar_flush(chip_, bar0_, time_);
}

}  // namespace hardware::nv_nv50
