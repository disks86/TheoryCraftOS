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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPte.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kFbGranule = uint64_t{1} << 24;   // FB_BASE / FB_TOP / FB_OFFSET are in 16 MiB units (9.1)
constexpr uint64_t kResetMagicBytes = 64;

constexpr uint64_t page_round_up(uint64_t bytes) { return (bytes + kGpuPage - 1) & ~(kGpuPage - 1); }
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

uint32_t word_of(const GcBases& bases, const reg::Reg& r) { return bases.segment[r.segment] + r.index; }

}  // namespace

const char* gpu_memory_status_name(GpuMemoryStatus status) {
  switch (status) {
    case GpuMemoryStatus::kOk: return "ok";
    case GpuMemoryStatus::kNotAnswering: return "not answering";
    case GpuMemoryStatus::kNotPosted: return "video memory not placed by the firmware";
    case GpuMemoryStatus::kNoWindows: return "no room for the GART";
    case GpuMemoryStatus::kNoBusWindow: return "no room for the bus window";
    case GpuMemoryStatus::kNoVisibleVram: return "frame-buffer BAR too small";
    case GpuMemoryStatus::kOutOfMemory: return "out of memory";
    case GpuMemoryStatus::kBadArgument: return "bad argument";
  }
  return "unknown";
}

GpuMemoryStatus read_mc_location(amd_core::AmdCoreMmio& mmio, const GcBases& bases, uint64_t vram_bytes, McLocation* out) {
  if (!out || vram_bytes == 0) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  const uint32_t base = mmio.read(word_of(bases, reg::gfxhub::kGcmcVmFbLocationBase));
  const uint32_t top = mmio.read(word_of(bases, reg::gfxhub::kGcmcVmFbLocationTop));
  const uint32_t offset = mmio.read(word_of(bases, reg::gfxhub::kGcmcVmFbOffset));
  if (base == kAllOnes || top == kAllOnes || offset == kAllOnes) [[unlikely]] return GpuMemoryStatus::kNotAnswering;
  const uint64_t start = uint64_t{base & 0xFFFFFFu} * kFbGranule;
  const uint64_t end = uint64_t{top & 0xFFFFFFu} * kFbGranule + (kFbGranule - 1);
  // The window holds the whole memory: end - start + 1 >= vram_bytes, written so that it cannot wrap.
  if (end < start || end - start < vram_bytes - 1) [[unlikely]] return GpuMemoryStatus::kNotPosted;
  out->fb_start = start;
  out->fb_end = end;
  out->fb_offset = uint64_t{offset & 0xFFFFFFu} * kFbGranule;
  return GpuMemoryStatus::kOk;
}

GpuMemoryStatus place_windows(const ChipInfo& chip, const McLocation& location, uint64_t vram_bytes, uint64_t extra_gart_bytes,
                              bool virtual_function, amd_core::McLayout* out) {
  if (!out || vram_bytes == 0) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  const uint64_t gart = uint64_t{chip.gart_mib} * amd_core::kMiB;
  if (extra_gart_bytes > ~uint64_t{0} - gart || (extra_gart_bytes & (kGpuPage - 1)) != 0) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  amd_core::McLayoutInput input;
  input.gc = amd_core::IpVersion::decode(chip.gc);
  input.generation = amd_core::gmc_generation(amd_core::Family::kNv, input.gc);
  input.fb_location_base = location.fb_start;
  input.vram_bytes = vram_bytes;
  input.gart_bytes = gart + extra_gart_bytes;
  input.virtual_function = virtual_function;
  if (amd_core::place_mc_windows(input, out) != amd_core::McLayoutError::kNone) [[unlikely]] return GpuMemoryStatus::kNoWindows;
  return GpuMemoryStatus::kOk;
}

GpuMemoryStatus place_bus_window(bool virtual_function, amd_core::McLayout* layout) {
  if (!layout || layout->vram_end < layout->vram_start || layout->gart_bytes == 0) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  if (virtual_function) [[unlikely]] return GpuMemoryStatus::kNoBusWindow;
  amd_core::McLayout placed = *layout;
  if (placed.gart_start < placed.vram_start) {
    // The GART sits below VRAM (best fit): move it to the high position so that the whole gap below VRAM is free for the window.
    if (placed.max_mc < placed.gart_bytes - 1) [[unlikely]] return GpuMemoryStatus::kNoBusWindow;
    const uint64_t start = (placed.max_mc - (placed.gart_bytes - 1)) & ~(amd_core::kGiB * 4 - 1);
    if (start <= placed.vram_end) [[unlikely]] return GpuMemoryStatus::kNoBusWindow;   // no room above VRAM either
    placed.gart_start = start;
    placed.gart_end = start + placed.gart_bytes - 1;
  }
  const uint64_t top = (placed.vram_start & ~(kBusWindowGranule - 1));
  if (top < kBusWindowMinimum) [[unlikely]] return GpuMemoryStatus::kNoBusWindow;
  placed.agp_start = 0;
  placed.agp_end = top - 1;
  placed.agp_bytes = top;
  *layout = placed;
  return GpuMemoryStatus::kOk;
}

AmdNavi2xGpuMemory::AmdNavi2xGpuMemory(allocators::IAllocator& allocator, AmdNavi2xHdp& hdp)
    : allocator_(allocator), hdp_(hdp), vram_(allocator), gart_(allocator), blocks_(allocator) {}

AmdNavi2xGpuMemory::~AmdNavi2xGpuMemory() {
  kernel::ScopedMutex guard(lock_);
  forget_locked();
}

bool AmdNavi2xGpuMemory::shut_down() {
  kernel::ScopedMutex guard(lock_);
  if (blocks_.count() != 0) [[unlikely]] return false;
  forget_locked();
  return true;
}

void AmdNavi2xGpuMemory::forget_locked() {
  blocks_.clear();   // the DmaBuffers give their pages back
  dummy_.release();
  (void)vram_.reset(0, 0);
  (void)gart_.reset(0, 0);
  tlb_ = nullptr;
  ready_ = false;
  table_offset_ = table_bytes_ = scratch_offset_ = gart_pages_ = 0;
}

GpuMemoryStatus AmdNavi2xGpuMemory::init(const GpuMemorySetup& setup) {
  kernel::ScopedMutex guard(lock_);
  if (blocks_.count() != 0) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  forget_locked();
  const amd_core::McLayout& w = setup.windows;
  if (setup.vram_bytes == 0 || w.gart_bytes == 0 || (w.gart_bytes & (kGpuPage - 1)) != 0 || w.gart_end < w.gart_start ||
      w.vram_end < w.vram_start || setup.reserved_low > setup.vram_bytes || setup.reserved_high > setup.vram_bytes - setup.reserved_low) [[unlikely]] {
    return GpuMemoryStatus::kBadArgument;
  }
  setup_ = setup;
  gart_pages_ = w.gart_bytes / kGpuPage;
  table_bytes_ = page_round_up(gart_pages_ * kGartEntryBytes);

  // Usable CPU-visible VRAM: above the pre-OS frame buffer, below the discovery table and the end of the BAR.
  const uint64_t low = page_round_up(setup.reserved_low);
  uint64_t high = (setup.vram_bytes - setup.reserved_high) & ~(kGpuPage - 1);
  const uint64_t visible = setup.vram_cpu.size() & ~(kGpuPage - 1);
  high = visible < high ? visible : high;
  if (low >= high || high - low < table_bytes_ + kGpuPage) [[unlikely]] return GpuMemoryStatus::kNoVisibleVram;
  // The entries are 64-bit stores: the view of the table must be 8-byte aligned (a page-aligned offset into a mapping that is).
  ArrayView<uint64_t> entries;
  if (!setup.vram_cpu.subview(low, gart_pages_ * kGartEntryBytes).try_cast<uint64_t>(&entries)) [[unlikely]] {
    return GpuMemoryStatus::kBadArgument;
  }
  table_offset_ = low;
  scratch_offset_ = low + table_bytes_;
  const uint64_t pool = scratch_offset_ + kGpuPage;

  // Every entry invalid (VRAM holds whatever the firmware left), and a clean scratch page.
  setup_.vram_cpu.subview(table_offset_, table_bytes_ + kGpuPage).fill(0);
  if (!dummy_.allocate(allocator_, kGpuPage, kGpuPage)) [[unlikely]] {
    forget_locked();
    return GpuMemoryStatus::kOutOfMemory;
  }
  if (!vram_.reset(pool, high - pool) || !gart_.reset(0, gart_pages_)) [[unlikely]] {
    forget_locked();
    return GpuMemoryStatus::kOutOfMemory;
  }
  hdp_.flush(setup_.direct_hdp_flush);
  ready_ = true;
  return GpuMemoryStatus::kOk;
}

HubConfig AmdNavi2xGpuMemory::hub_config(bool virtual_function, uint64_t vm_pages, bool translate_further) const {
  HubConfig c;
  c.virtual_function = virtual_function;
  c.fb_start = setup_.windows.vram_start;
  c.fb_end = setup_.windows.vram_end;
  c.agp_start = setup_.windows.agp_start;
  c.agp_end = setup_.windows.agp_end;
  c.gart_start = setup_.windows.gart_start;
  c.gart_end = setup_.windows.gart_end;
  c.gart_pde = gart_table_physical() | pte::kValid;
  c.scratch_page = scratch_page_physical();
  c.dummy_page = dummy_.bus();
  c.vm_pages = vm_pages;
  c.translate_further = translate_further;
  return c;
}

void AmdNavi2xGpuMemory::set_tlb(IGartTlb* tlb) {
  kernel::ScopedMutex guard(lock_);
  tlb_ = tlb;
}

ArrayView<uint64_t> AmdNavi2xGpuMemory::table_locked() const {
  // init() checked that this subview casts (8-byte aligned, whole entries), so cast() cannot stop the OS here.
  return setup_.vram_cpu.subview(table_offset_, gart_pages_ * kGartEntryBytes).cast<uint64_t>();
}

uint64_t AmdNavi2xGpuMemory::gart_entry(uint64_t page) {
  kernel::ScopedMutex guard(lock_);
  if (!ready_ || page >= gart_pages_) [[unlikely]] return 0;
  return table_locked()[page];
}

ConstByteView AmdNavi2xGpuMemory::reset_magic() const {
  if (!ready_) [[unlikely]] return ConstByteView();
  return setup_.vram_cpu.subview(table_offset_, kResetMagicBytes);
}

GpuMemoryStatus AmdNavi2xGpuMemory::restore_gart() {
  kernel::ScopedMutex guard(lock_);
  if (!ready_) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  setup_.vram_cpu.subview(table_offset_, table_bytes_ + kGpuPage).fill(0);
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    const Block* block = blocks_.element(cursor);
    if (block->in_vram) continue;
    // The block was bound once with the same pages, so the range and the encoding were already checked.
    if (!write_entries_locked(block->start, block->bytes / kGpuPage, block->system.bus())) [[unlikely]] return GpuMemoryStatus::kBadArgument;
  }
  if (!flush_locked()) [[unlikely]] return GpuMemoryStatus::kNotAnswering;
  return GpuMemoryStatus::kOk;
}

uint64_t AmdNavi2xGpuMemory::free_vram_bytes() {
  kernel::ScopedMutex guard(lock_);
  return vram_.free_bytes();
}

uint64_t AmdNavi2xGpuMemory::free_gart_bytes() {
  kernel::ScopedMutex guard(lock_);
  return gart_.free_bytes() * kGpuPage;
}

uint32_t AmdNavi2xGpuMemory::live_buffers() {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(blocks_.count());
}

bool AmdNavi2xGpuMemory::write_entries_locked(uint64_t first_page, uint64_t pages, uint64_t bus) {
  ArrayView<uint64_t> table = table_locked();
  if (first_page > gart_pages_ || pages > gart_pages_ - first_page) [[unlikely]] return false;
  for (uint64_t i = 0; i < pages; ++i) {
    uint64_t entry = 0;
    if (bus != 0 && !pte::gart(bus + i * kGpuPage, true, &entry)) [[unlikely]] return false;
    table[first_page + i] = entry;
  }
  return true;
}

bool AmdNavi2xGpuMemory::flush_locked() {
  hdp_.flush(setup_.direct_hdp_flush);
  return tlb_ == nullptr || tlb_->flush_gart();
}

bool AmdNavi2xGpuMemory::allocate_vram_locked(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out) {
  Optional<uint64_t> at = vram_.allocate(bytes, alignment);
  if (!at.has_value()) return false;   // VramOrGtt goes on to the GTT
  Block block;
  block.start = at.value();
  block.bytes = bytes;
  block.in_vram = true;
  Block* stored = blocks_.emplace(static_cast<Block&&>(block));
  if (!stored) [[unlikely]] {
    (void)vram_.release(at.value(), bytes);
    return false;
  }
  stored->id = ++next_id_;
  const ByteView cpu = setup_.vram_cpu.subview(stored->start, bytes);
  cpu.fill(0);
  hdp_.flush(setup_.direct_hdp_flush);
  out->cpu = cpu;
  out->gpu_address = setup_.windows.vram_start + stored->start;
  out->vram_physical = stored->start;
  out->in_vram = true;
  out->cookie = stored->id;
  return true;
}

bool AmdNavi2xGpuMemory::allocate_gtt_locked(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out) {
  const uint64_t pages = bytes / kGpuPage;
  Optional<uint64_t> first = gart_.allocate(pages, alignment / kGpuPage);
  if (!first.has_value()) [[unlikely]] return false;
  Block block;
  if (!block.system.allocate(allocator_, bytes, kGpuPage)) [[unlikely]] {
    (void)gart_.release(first.value(), pages);
    return false;
  }
  block.start = first.value();
  block.bytes = bytes;
  const uint64_t bus = block.system.bus();
  Block* stored = blocks_.emplace(static_cast<Block&&>(block));
  if (!stored) [[unlikely]] {
    (void)gart_.release(first.value(), pages);
    return false;
  }
  if (!write_entries_locked(stored->start, pages, bus) || !flush_locked()) [[unlikely]] {
    (void)write_entries_locked(stored->start, pages, 0);
    (void)flush_locked();
    (void)gart_.release(stored->start, pages);
    (void)blocks_.erase(stored);
    return false;
  }
  stored->id = ++next_id_;
  out->cpu = stored->system.view();
  out->gpu_address = setup_.windows.gart_start + stored->start * kGpuPage;
  out->vram_physical = 0;
  out->in_vram = false;
  out->cookie = stored->id;
  return true;
}

bool AmdNavi2xGpuMemory::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  if (!out || bytes == 0 || bytes > ~uint64_t{0} - kGpuPage || !power_of_two(alignment == 0 ? 1 : alignment)) [[unlikely]] return false;
  *out = amd_fw::GpuBuffer();
  const uint64_t size = page_round_up(bytes);
  const uint64_t align = alignment < kGpuPage ? kGpuPage : alignment;
  kernel::ScopedMutex guard(lock_);
  if (!ready_) [[unlikely]] return false;
  switch (placement) {
    case amd_fw::Placement::Vram: return allocate_vram_locked(size, align, out);
    case amd_fw::Placement::Gtt: return allocate_gtt_locked(size, align, out);
    case amd_fw::Placement::VramOrGtt: return allocate_vram_locked(size, align, out) || allocate_gtt_locked(size, align, out);
  }
  return false;
}

void AmdNavi2xGpuMemory::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  kernel::ScopedMutex guard(lock_);
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    Block* block = blocks_.element(cursor);
    if (block->id != buffer.cookie) continue;
    if (block->in_vram) {
      (void)vram_.release(block->start, block->bytes);
    } else {
      const uint64_t pages = block->bytes / kGpuPage;
      (void)write_entries_locked(block->start, pages, 0);
      // The pages go back to the allocator below, so the hub must no longer reach them; a flush the hub did not acknowledge leaves the
      // entries invalid all the same (the TLB is flushed again by the next change).
      (void)flush_locked();
      (void)gart_.release(block->start, pages);
    }
    (void)blocks_.erase(block);
    buffer = amd_fw::GpuBuffer();
    return;
  }
}

}  // namespace hardware::amd_navi2x
