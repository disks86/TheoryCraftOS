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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_fermi {
namespace nvmf = hardware::nv_memfifo;
namespace {

using A = nvmf::NvMemFifoAperture;
using R = nvmf::NvMemFifoMapResult;

constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint64_t kInstanceAlign = 0x10000;     // the instance range: 64 KiB aligned, a multiple of 64 KiB
constexpr uint32_t kBindingEnable = 0x80000000u;
constexpr uint8_t kSmallShift = 12;

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

NvFermiStatus status_of_map(R result) {
  switch (result) {
    case R::Done: return NvFermiStatus::Ok;
    case R::OutOfMemory: return NvFermiStatus::NoSpace;
    case R::NotReady: return NvFermiStatus::BadArgument;
    case R::Unsupported: return NvFermiStatus::Unsupported;
    case R::BadRange: case R::BadArgument: case R::AlreadyMapped: case R::PageSizeConflict: return NvFermiStatus::BadArgument;
  }
  return NvFermiStatus::DeviceError;
}

}  // namespace

const char* nvf_memory_step_name(NvFermiMemoryStep step) {
  switch (step) {
    case NvFermiMemoryStep::None: return "none";
    case NvFermiMemoryStep::MmuControl: return "MMU control";
    case NvFermiMemoryStep::VramHeaps: return "VRAM heaps";
    case NvFermiMemoryStep::InstanceRange: return "instance memory";
    case NvFermiMemoryStep::Bar2Space: return "BAR2 address space";
    case NvFermiMemoryStep::Bar2Bind: return "BAR2 binding";
    case NvFermiMemoryStep::DebugBuffers: return "MMU debug buffers";
    case NvFermiMemoryStep::Bar1Space: return "BAR1 address space";
    case NvFermiMemoryStep::Bar1Bind: return "BAR1 binding";
    case NvFermiMemoryStep::Comptags: return "comptag RAM";
    case NvFermiMemoryStep::Ready: return "ready";
  }
  return "?";
}

// ---- NvFermiInstanceMemory ----

bool NvFermiInstanceMemory::initialize(uint64_t vram_base, uint64_t bytes, ByteView view) {
  reset();
  if (bytes == 0 || view.size() < bytes || (vram_base & 0xfff) != 0 || (bytes & 0xfff) != 0 || vram_base >= k40Bits ||
      bytes > k40Bits - vram_base) [[unlikely]] {
    return false;
  }
  if (!space_.reset(0, bytes)) [[unlikely]] return false;
  base_ = vram_base;
  bytes_ = bytes;
  view_ = view.first(bytes);
  return true;
}

void NvFermiInstanceMemory::reset() {
  base_ = 0;
  bytes_ = 0;
  view_ = ByteView();
}

Optional<NvFermiInstanceBlock> NvFermiInstanceMemory::allocate(uint64_t bytes, uint64_t align, bool zero) {
  if (bytes_ == 0 || bytes == 0 || !power_of_two(align) || align < 256 || align > (1u << 20)) [[unlikely]] return {};
  const uint64_t rounded = (bytes + 0xfff) & ~uint64_t{0xfff};
  if (rounded < bytes) [[unlikely]] return {};
  const Optional<uint64_t> offset = space_.allocate(rounded, align);
  if (!offset.has_value()) return {};
  NvFermiInstanceBlock block;
  block.vram = base_ + offset.value();
  block.view = view_.subview(offset.value(), bytes);
  if (zero) block.view.fill(0);
  return block;
}

bool NvFermiInstanceMemory::release(uint64_t vram) {
  if (bytes_ == 0 || vram < base_ || vram - base_ >= bytes_) [[unlikely]] return false;
  return space_.release(vram - base_);
}

ByteView NvFermiInstanceMemory::view_of(uint64_t vram, uint64_t bytes) const {
  if (bytes_ == 0 || vram < base_ || vram - base_ > bytes_ || bytes > bytes_ - (vram - base_)) [[unlikely]] return ByteView();
  return view_.subview(vram - base_, bytes);
}

// ---- Table memories ----

bool NvFermiInstanceTables::allocate_table(uint64_t bytes, uint32_t align, nvmf::NvMemFifoTable* out) {
  const Optional<NvFermiInstanceBlock> block = memory_.allocate(bytes, align < 256 ? 256 : align, false);
  if (!block.has_value()) [[unlikely]] return false;
  nvmf::NvMemFifoTable t;
  t.address = block.value().vram;
  t.aperture = A::Vram;
  t.view = block.value().view;
  t.handle = block.value().vram;
  *out = t;
  ++live_;
  return true;
}

void NvFermiInstanceTables::free_table(const nvmf::NvMemFifoTable& table) {
  if (memory_.release(table.handle)) --live_;
}

void NvFermiInstanceTables::tables_written() {
  if (nvf_bar_write_flush(bar0_, time_) != NvFermiStatus::Ok) [[unlikely]] failed_ = true;
}

bool NvFermiSystemTables::allocate_table(uint64_t bytes, uint32_t align, nvmf::NvMemFifoTable* out) {
  for (uint32_t i = 0; i < kSlots; ++i) {
    driver::DmaBuffer& slot = slots_[i];
    if (slot.size() != 0) continue;
    if (!slot.allocate(allocator_, bytes, align < 4096 ? 4096 : align, driver::DmaZone::Anywhere)) [[unlikely]] return false;
    if (slot.bus() >= k40Bits || slot.size() > k40Bits - slot.bus()) [[unlikely]] {
      slot.release();   // the PDE address field holds 40 bits
      return false;
    }
    nvmf::NvMemFifoTable t;
    t.address = slot.bus();
    t.aperture = A::SystemCoherent;
    t.view = slot.view().first(bytes);
    t.handle = i;
    *out = t;
    return true;
  }
  return false;
}

void NvFermiSystemTables::free_table(const nvmf::NvMemFifoTable& table) {
  if (table.handle < kSlots) slots_[table.handle].release();
}

void NvFermiSystemTables::tables_written() {
  for (const driver::DmaBuffer& slot : slots_) {
    if (slot.size() != 0) slot.clean();
  }
}

uint32_t NvFermiSystemTables::live() const {
  uint32_t n = 0;
  for (const driver::DmaBuffer& slot : slots_) n += slot.size() != 0;
  return n;
}

// ---- NvFermiMemory ----

NvFermiMemory::NvFermiMemory(allocators::IAllocator& allocator, const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
    : allocator_(allocator),
      chip_(chip),
      bar0_(bar0),
      time_(time),
      vram_(allocator),
      instance_tables_(instance_, bar0, time),
      system_tables_(allocator),
      bar2_(allocator, system_tables_),
      bar1_(allocator, instance_tables_) {
  bar1_.scope = NvFermiTlbScope::BarSpace;
  bar2_.scope = NvFermiTlbScope::BarSpace;
}

NvFermiStatus NvFermiMemory::start(const NvFermiMemoryConfig& config) {
  if (step_ != NvFermiMemoryStep::None) [[unlikely]] return NvFermiStatus::BadArgument;
  failed_step_ = NvFermiMemoryStep::None;
  const NvFermiStatus status = run(config);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    failed_step_ = step_;
    stop();
    return status;
  }
  step_ = NvFermiMemoryStep::Ready;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiMemory::run(const NvFermiMemoryConfig& config) {
  step_ = NvFermiMemoryStep::MmuControl;
  if (!nvf_memfifo_chip(chip_, &mchip_)) [[unlikely]] return NvFermiStatus::NotFermi;
  big_page_64k_ = config.big_page_64k;
  if (!flush_page_.allocate(allocator_, 0x1000, 0x1000, driver::DmaZone::Anywhere)) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiStatus status = nvf_mmu_init(chip_, bar0_, big_page_64k_, flush_page_.bus());
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  step_ = NvFermiMemoryStep::VramHeaps;
  const nvmf::NvMemFifoVram& vram = config.fb.vram;
  if (vram.heap_count == 0 || !vram_.initialize(mchip_, vram)) [[unlikely]] return NvFermiStatus::BadArgument;
  vram_ready_ = true;
  buffer_sizes_ = UniquePointer<Dictionary<uint64_t, uint64_t>>::make(allocator_, allocator_);
  // Room for the blocks of a typical run up front (USERD, runlists, contexts, the first buffers), so that allocate_vram rarely allocates
  // host memory and a rolled-back start leaves the table as it found it.
  if (!buffer_sizes_ || !buffer_sizes_->reserve(kTrackedBlocks)) [[unlikely]] return NvFermiStatus::NoSpace;

  // The instance range: the top of the lower heap, 64 KiB aligned.
  step_ = NvFermiMemoryStep::InstanceRange;
  bar2_bytes_ = config.bars.bar2.bytes;
  bar1_bytes_ = config.bars.bar1.bytes;
  uint64_t instance_bytes = config.instance_bytes;
  if (instance_bytes == 0) instance_bytes = bar2_bytes_ < kDefaultInstanceBytes ? bar2_bytes_ : kDefaultInstanceBytes;
  if (instance_bytes == 0 || instance_bytes % kInstanceAlign != 0 || instance_bytes > bar2_bytes_ || bar1_bytes_ == 0 ||
      config.instance_view.size() < instance_bytes) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  const nvmf::NvMemFifoHeap& heap = vram.heaps[0];
  if (heap.bytes < instance_bytes) [[unlikely]] return NvFermiStatus::NoSpace;
  instance_vram_ = (heap.end() - instance_bytes) & ~(kInstanceAlign - 1);
  if (instance_vram_ < heap.start) [[unlikely]] return NvFermiStatus::NoSpace;
  if (!vram_.reserve(instance_vram_, instance_bytes)) [[unlikely]] return NvFermiStatus::NoSpace;
  instance_reserved_ = instance_bytes;
  if (!instance_.initialize(instance_vram_, instance_bytes, config.instance_view)) [[unlikely]] return NvFermiStatus::BadArgument;

  status = start_bar2();
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  // The debug buffers for the GPC MMU: one big page each, 4 KiB aligned (9.6), cleared.
  step_ = NvFermiMemoryStep::DebugBuffers;
  const uint64_t debug = nvf_mmu_debug_bytes(big_page_64k_);
  const Optional<NvFermiInstanceBlock> rd = instance_.allocate(debug, 0x1000);
  if (!rd.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  mmu_rd_ = rd.value();
  const Optional<NvFermiInstanceBlock> wr = instance_.allocate(debug, 0x1000);
  if (!wr.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  mmu_wr_ = wr.value();

  status = start_bar1();
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  return start_comptags(config);
}

NvFermiStatus NvFermiMemory::start_bar2() {
  step_ = NvFermiMemoryStep::Bar2Space;
  nvmf::NvMemFifoSpaceConfig space;
  space.start = 0;
  space.bytes = bar2_bytes_;
  space.big_page_bytes = big_page_bytes();
  if (!bar2_.space.initialize(mchip_, space)) [[unlikely]] return NvFermiStatus::NoSpace;
  // Every table first (9.5), then the instance range at BAR2 offset 0 with 4 KiB pages.
  NvFermiStatus status = status_of_map(bar2_.space.preallocate(0, bar2_bytes_, kSmallShift));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  nvmf::NvMemFifoMapRequest request;
  request.va = 0;
  request.bytes = instance_.bytes();
  request.aperture = A::Vram;
  request.physical = instance_.base();
  request.page_shift = kSmallShift;
  request.kind = 0;
  status = status_of_map(bar2_.space.map(request));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  // The block: the first 4 KiB of instance memory, cleared and given the page directory through PRAMIN (BAR2 does not work yet).
  step_ = NvFermiMemoryStep::Bar2Bind;
  const Optional<NvFermiInstanceBlock> block = instance_.allocate(kBlockBytes, kBlockBytes, false);
  if (!block.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  bar2_block_ = block.value().vram;
  const Optional<nvmf::NvMemFifoPdb> pdb = bar2_.space.pdb();
  if (!pdb.has_value()) [[unlikely]] return NvFermiStatus::DeviceError;
  status = bind(2, bar2_block_, pdb.value(), bar2_bytes_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  bar2_bound_ = true;
  return invalidate(bar2_);
}

NvFermiStatus NvFermiMemory::start_bar1() {
  step_ = NvFermiMemoryStep::Bar1Space;
  nvmf::NvMemFifoSpaceConfig space;
  space.start = 0;
  space.bytes = bar1_bytes_;
  space.big_page_bytes = big_page_bytes();
  instance_tables_.clear_failure();
  if (!bar1_.space.initialize(mchip_, space)) [[unlikely]] return NvFermiStatus::NoSpace;
  if (instance_tables_.failed()) [[unlikely]] return NvFermiStatus::Timeout;
  step_ = NvFermiMemoryStep::Bar1Bind;
  const Optional<NvFermiInstanceBlock> block = instance_.allocate(kBlockBytes, kBlockBytes);
  if (!block.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  bar1_block_ = block.value();
  const Optional<nvmf::NvMemFifoPdb> pdb = bar1_.space.pdb();
  if (!pdb.has_value()) [[unlikely]] return NvFermiStatus::DeviceError;
  const NvFermiStatus status = bind(1, bar1_block_.vram, pdb.value(), bar1_bytes_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  bar1_bound_ = true;
  return invalidate(bar1_);
}

NvFermiStatus NvFermiMemory::start_comptags(const NvFermiMemoryConfig& config) {
  step_ = NvFermiMemoryStep::Comptags;
  ltc_ = config.ltc;
  if (!config.compression) {
    // No compression: every compressed kind maps with its fallback (9.3).
    if (!tags_.initialize(mchip_, bar0_, 0, big_page_bytes())) [[unlikely]] return NvFermiStatus::DeviceError;
    return NvFermiStatus::Ok;
  }
  if (ltc_.ltc_count == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  const bool narrow_lines = (bar0_.read32(reg::kMmuControl) & (1u << 12)) != 0;
  NvFermiStatus status = nvf_comptag_plan(config.fb.vram.size, narrow_lines, ltc_.ltc_count, &plan_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  nvmf::NvMemFifoVramRequest request;
  request.bytes = plan_.bytes;
  request.page_bytes = 0x1000;
  const Optional<nvmf::NvMemFifoVramBlock> ram = vram_.allocate(request);
  if (!ram.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  comptag_ram_ = ram.value().address;
  comptag_allocated_ = true;
  comptag_bytes_ = ram.value().bytes;
  status = nvf_comptag_base(plan_, comptag_ram_, &tag_base_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  status = nvf_ltc_init(bar0_, ltc_, tag_base_, !big_page_64k_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (!tags_.initialize(mchip_, bar0_, plan_.tags, big_page_bytes())) [[unlikely]] return NvFermiStatus::DeviceError;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiMemory::bind(uint32_t bar, uint64_t block, const nvmf::NvMemFifoPdb& pdb, uint64_t bar_bytes) {
  if ((block & 0xfff) != 0 || block >= k40Bits || bar_bytes == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  nvmf::NvMemFifoPdb root = pdb;
  root.limit = bar_bytes - 1;
  // The block's words 0x200-0x20f, built in a staging copy (the whole 4 KiB, so the rest is cleared too).
  ByteBuffer staging_buffer(allocator_);
  if (!staging_buffer.put_zeros(kBlockBytes)) [[unlikely]] return NvFermiStatus::NoSpace;
  const ByteView staging = staging_buffer.writable_view();
  if (!nvmf::nvmf_bind_instance_pdb(mchip_, staging, root)) [[unlikely]] return NvFermiStatus::BadArgument;
  if (bar == 2) {
    nvmf::NvMemFifoPramin pramin(mchip_, bar0_);
    for (uint32_t offset = 0; offset < kBlockBytes; offset += 4) {
      uint32_t word = 0;
      if (!nvmf::nvmf_load32(staging, offset, &word) || !pramin.write32(A::Vram, block + offset, word)) [[unlikely]] {
        return NvFermiStatus::BadArgument;
      }
    }
  } else {
    const ByteView view = instance_.view_of(block, kBlockBytes);
    if (view.size() != kBlockBytes) [[unlikely]] return NvFermiStatus::BadArgument;
    view.copy_from(staging);
  }
  // The block's writes reach VRAM before the binding names it.
  NvFermiStatus status = nvf_bar_write_flush(bar0_, time_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  bar0_.write32(bar == 1 ? reg::kBar1Binding : reg::kBar2Binding, kBindingEnable | static_cast<uint32_t>(block >> 12));
  return nvf_status_of(nvmf::nvmf_bar_bind_wait(mchip_, bar0_, time_, bar));
}

NvFermiStatus NvFermiMemory::invalidate(NvFermiVm& vm) {
  const Optional<nvmf::NvMemFifoPdb> pdb = vm.space.pdb();
  if (!pdb.has_value()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_tlb_invalidate(chip_, bar0_, time_, pdb.value().aperture, pdb.value().address, vm.scope);
}

NvFermiStatus NvFermiMemory::rebind_bar1() {
  if (!bar1_bound_) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0_.write32(reg::kBar1Binding, kBindingEnable | static_cast<uint32_t>(bar1_block_.vram >> 12));
  return nvf_status_of(nvmf::nvmf_bar_bind_wait(mchip_, bar0_, time_, 1));
}

NvFermiStatus NvFermiMemory::rebind_bar2() {
  if (!bar2_bound_) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0_.write32(reg::kBar2Binding, kBindingEnable | static_cast<uint32_t>(bar2_block_ >> 12));
  return nvf_status_of(nvmf::nvmf_bar_bind_wait(mchip_, bar0_, time_, 2));
}

void NvFermiMemory::touch_peephole() { bar0_.write32(reg::kPeepholeBinding, bar0_.read32(reg::kPeepholeBinding)); }

void NvFermiMemory::stop() {
  if (bar1_bound_) {
    (void)nvmf::nvmf_gf100_bar_unbind(mchip_, bar0_, time_, 1);
    bar1_bound_ = false;
  }
  bar1_.space.shutdown();
  if (bar1_block_.vram != 0) (void)instance_.release(bar1_block_.vram);
  bar1_block_ = NvFermiInstanceBlock{};
  if (mmu_wr_.vram != 0) (void)instance_.release(mmu_wr_.vram);
  if (mmu_rd_.vram != 0) (void)instance_.release(mmu_rd_.vram);
  mmu_wr_ = NvFermiInstanceBlock{};
  mmu_rd_ = NvFermiInstanceBlock{};
  if (bar2_bound_) {
    (void)nvmf::nvmf_gf100_bar_unbind(mchip_, bar0_, time_, 2);
    bar2_bound_ = false;
  }
  bar2_.space.shutdown();
  if (bar2_block_ != 0) (void)instance_.release(bar2_block_);
  bar2_block_ = 0;
  instance_.reset();
  if (comptag_allocated_) (void)vram_.release(comptag_ram_);
  comptag_allocated_ = false;
  comptag_ram_ = 0;
  comptag_bytes_ = 0;
  instance_reserved_ = 0;
  buffer_bytes_ = 0;
  buffer_sizes_.reset();
  tag_base_ = 0;
  plan_ = NvFermiComptagPlan{};
  if (mchip_.known()) (void)tags_.initialize(mchip_, bar0_, 0, big_page_bytes());
  if (vram_ready_) {
    nvmf::NvMemFifoVram none;
    (void)vram_.initialize(mchip_, none);   // forgets the heaps (refused for an empty description, which is the point)
  }
  vram_ready_ = false;
  instance_vram_ = 0;
  flush_page_.release();
  step_ = NvFermiMemoryStep::None;
}

Optional<nvmf::NvMemFifoVramBlock> NvFermiMemory::allocate_vram(const nvmf::NvMemFifoVramRequest& request) {
  if (step_ != NvFermiMemoryStep::Ready) [[unlikely]] return {};
  const Optional<nvmf::NvMemFifoVramBlock> block = vram_.allocate(request);
  if (!block.has_value()) return block;
  if (!buffer_sizes_->put(block.value().address, block.value().bytes)) [[unlikely]] {
    (void)vram_.release(block.value().address);
    return {};
  }
  buffer_bytes_ += block.value().bytes;
  return block;
}

bool NvFermiMemory::release_vram(uint64_t address) {
  if (step_ != NvFermiMemoryStep::Ready || (comptag_allocated_ && address == comptag_ram_)) [[unlikely]] return false;
  const uint64_t* bytes = buffer_sizes_->find(address);
  if (bytes == nullptr) [[unlikely]] return false;   // not a block of allocate_vram (the comptag RAM, a range never handed out)
  const uint64_t size = *bytes;
  if (!vram_.release(address)) [[unlikely]] return false;
  (void)buffer_sizes_->remove(address);
  buffer_bytes_ -= size;
  return true;
}

NvFermiStatus NvFermiMemory::create_vm(NvFermiVm& vm, uint64_t bytes) {
  if (step_ != NvFermiMemoryStep::Ready || bytes == 0 || bytes > k40Bits || (bytes & 0xfff) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  nvmf::NvMemFifoSpaceConfig space;
  space.start = 0;
  space.bytes = bytes;
  space.big_page_bytes = big_page_bytes();
  instance_tables_.clear_failure();
  if (!vm.space.initialize(mchip_, space)) [[unlikely]] return NvFermiStatus::NoSpace;
  if (instance_tables_.failed()) [[unlikely]] {
    vm.space.shutdown();
    return NvFermiStatus::Timeout;
  }
  vm.scope = NvFermiTlbScope::Space;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiMemory::map(NvFermiVm& vm, const NvFermiMapping& m, NvFermiMapped* out) {
  if (step_ != NvFermiMemoryStep::Ready || !vm.space.ready()) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!nvmf::nvmf_kind_valid(mchip_, m.kind)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint8_t big_shift = big_page_64k_ ? 16 : 17;
  uint8_t shift = m.page_shift;
  if (shift == 0) {
    // The largest page the alignment allows; big pages map VRAM only (9.2).
    const uint64_t big_mask = (uint64_t{1} << big_shift) - 1;
    shift = (m.aperture == A::Vram && ((m.va | m.physical | m.bytes) & big_mask) == 0) ? big_shift : kSmallShift;
  }
  if (shift != kSmallShift && shift != big_shift) [[unlikely]] return NvFermiStatus::BadArgument;

  NvFermiMapped mapped;
  // Compression needs a compressed kind, VRAM, a big page and comptag lines (9.3); otherwise the fallback kind is written.
  const bool wants_tags = nvmf::nvmf_kind_compressed(mchip_, m.kind) && m.aperture == A::Vram && shift == big_shift && tags_.tags() != 0;
  if (wants_tags) {
    const Optional<uint32_t> count = tags_.tags_for(m.bytes, 0);
    if (!count.has_value()) [[unlikely]] return NvFermiStatus::BadArgument;
    const Optional<uint32_t> first = tags_.allocate(count.value());
    if (first.has_value()) {
      const NvFermiStatus clear = nvf_ltc_clear_comptags(bar0_, time_, ltc_, plan_, first.value(), first.value() + count.value() - 1);
      if (clear != NvFermiStatus::Ok) [[unlikely]] {
        (void)tags_.release(first.value());
        return clear;
      }
      mapped.compressed = true;
      mapped.comptag_first = first.value();
      mapped.comptag_count = count.value();
    }
  }
  nvmf::NvMemFifoKindChoice choice;
  if (nvmf::nvmf_choose_kind(mchip_, m.kind, m.aperture, shift, mapped.compressed, 0, &choice) != nvmf::NvMemFifoKindStatus::Ok) [[unlikely]] {
    if (mapped.compressed) (void)tags_.release(mapped.comptag_first);
    return NvFermiStatus::BadArgument;
  }
  mapped.kind = choice.kind;

  nvmf::NvMemFifoMapRequest request;
  request.va = m.va;
  request.bytes = m.bytes;
  request.aperture = m.aperture;
  request.physical = m.physical;
  request.page_shift = shift;
  request.kind = m.kind;
  request.tags = mapped.compressed;
  request.comptag_first = mapped.comptag_first;
  request.attributes.read_only = m.read_only;
  request.attributes.privileged = m.privileged;
  request.attributes.volatile_ = m.aperture == A::SystemCoherent;   // 9.2: coherent system memory is not cached in L2
  instance_tables_.clear_failure();
  NvFermiStatus status = status_of_map(vm.space.map(request));
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    // Refused (or out of memory, already taken out again by the space): nothing of this mapping is in the tables.
    if (mapped.compressed) (void)tags_.release(mapped.comptag_first);
    return status;
  }
  status = instance_tables_.failed() ? NvFermiStatus::Timeout : invalidate(vm);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    // Mapped, but the GPU may not see it: take it out again. The comptag lines stay allocated, since a TLB may still hold the path.
    (void)vm.space.unmap(m.va, m.bytes);
    (void)invalidate(vm);
    return status;
  }
  *out = mapped;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiMemory::unmap(NvFermiVm& vm, uint64_t va, uint64_t bytes, const NvFermiMapped& mapped) {
  if (step_ != NvFermiMemoryStep::Ready || !vm.space.ready()) [[unlikely]] return NvFermiStatus::BadArgument;
  instance_tables_.clear_failure();
  NvFermiStatus status = status_of_map(vm.space.unmap(va, bytes));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  status = instance_tables_.failed() ? NvFermiStatus::Timeout : invalidate(vm);
  // Lines go back only once no TLB can hold a path to them; after a failed invalidate they stay allocated.
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (mapped.compressed && !tags_.release(mapped.comptag_first)) [[unlikely]] return NvFermiStatus::BadArgument;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
