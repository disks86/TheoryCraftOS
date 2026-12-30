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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr amd_core::GmcGeneration kGeneration = amd_core::GmcGeneration::kGc12_0;
constexpr uint64_t kMiB = 1024 * 1024;
constexpr uint64_t kPhysicalLimit = 0x0000FFFFFFFFFFFFull;   // 9.2: page addresses are bits 47:12

constexpr uint64_t page_round_up(uint64_t value) { return (value + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }

}  // namespace

const char* memory_status_name(MemoryStatus status) {
  switch (status) {
    case MemoryStatus::kOk: return "ok";
    case MemoryStatus::kVramNotReady: return "video memory size not reported";
    case MemoryStatus::kDeviceLost: return "device lost";
    case MemoryStatus::kBadLayout: return "memory windows cannot be placed";
    case MemoryStatus::kNoRoom: return "GART table does not fit visible video memory";
    case MemoryStatus::kOutOfMemory: return "out of memory";
    case MemoryStatus::kBadRange: return "bad page range";
    case MemoryStatus::kHub: return "memory hub refused its configuration";
    case MemoryStatus::kFlush: return "TLB flush failed";
    case MemoryStatus::kNotReady: return "memory not initialised";
    case MemoryStatus::kEngine: return "page-table engine did not complete the update";
  }
  return "unknown";
}

// --- 9.1 ----------------------------------------------------------------------------------------------------------------------------------

MemoryStatus read_vram_location(AmdNavi4xMmio& mmio, VramLocation* out) {
  const uint32_t base = mmio.read(reg::kMmmcVmFbLocationBase);
  const uint32_t offset = mmio.read(reg::kMmmcVmFbOffset);
  if (base == 0xFFFFFFFFu || offset == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::kDeviceLost;
  const uint32_t mib = vram_mib(mmio);
  if (mib == 0 || mib == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::kVramNotReady;
  out->fb_base = uint64_t{reg::kMmmcVmFbLocationBase_FbBase.take(base)} << 24;
  out->fb_offset_field = reg::kMmmcVmFbOffset_FbOffset.take(offset);
  out->bytes = uint64_t{mib} * kMiB;
  return MemoryStatus::kOk;
}

MemoryStatus plan_memory(const VramLocation& vram, IpVersion gc, uint8_t pci_revision, uint64_t visible_bytes, uint64_t reserved_low,
                         MemoryPlan* out) {
  MemoryPlan p;
  p.vram = vram;
  if (!amd_core::addressing_profile(kGeneration, gc, &p.profile) ||
      !amd_core::page_table_geometry(kGeneration, gc, pci_revision, &p.geometry)) [[unlikely]] {
    return MemoryStatus::kBadLayout;
  }
  const Optional<uint64_t> gart = amd_core::default_gart_bytes(kGeneration, gc);
  if (!gart.has_value()) [[unlikely]] return MemoryStatus::kBadLayout;
  amd_core::McLayoutInput input;
  input.generation = kGeneration;
  input.gc = gc;
  input.fb_location_base = vram.fb_base;
  input.vram_bytes = vram.bytes;
  input.gart_bytes = gart.value();
  if (amd_core::place_mc_windows(input, &p.mc) != amd_core::McLayoutError::kNone) [[unlikely]] return MemoryStatus::kBadLayout;
  // The identity AGP window over [0, 4 GiB) and the GART right above it, when both fit below video memory (header comment).
  constexpr uint64_t kWindow = MemoryPlan::kAgpIdentityBytes;
  if (!p.mc.agp_enabled() && p.mc.gart_bytes <= kWindow && p.mc.vram_start >= kWindow + p.mc.gart_bytes &&
      kWindow + p.mc.gart_bytes - 1 <= p.mc.max_mc) {
    p.mc.agp_start = 0;
    p.mc.agp_end = MemoryPlan::kAgpIdentityEnd;
    p.mc.agp_bytes = kWindow;
    p.mc.gart_start = kWindow;
    p.mc.gart_end = kWindow + p.mc.gart_bytes - 1;
  }
  p.retry_faults = amd_core::retry_faults_enabled(gc, amd_core::RetryRequest::kDefault, false);
  p.visible_bytes = visible_bytes < vram.bytes ? visible_bytes : vram.bytes;
  p.reserved_low = page_round_up(reserved_low);
  p.gart_table_bytes = page_round_up(p.gart_pages() * kGartEntryBytes);
  if (p.reserved_low > p.visible_bytes || p.gart_table_bytes > p.visible_bytes - p.reserved_low) [[unlikely]] return MemoryStatus::kNoRoom;
  p.gart_table_offset = (p.visible_bytes - p.gart_table_bytes) & ~(kGpuPageBytes - 1);
  *out = p;
  return MemoryStatus::kOk;
}

// --- 9.2 ----------------------------------------------------------------------------------------------------------------------------------

uint64_t gart_entry_flags() {
  uint64_t flags = 0;
  (void)amd_core::kernel_pte_flags(kGeneration, true, true, true, &flags);   // cannot fail for GC 12.0
  return flags;
}

Optional<uint64_t> dcc_alignment_bytes(uint32_t channel_caches) {
  if (channel_caches == 0) [[unlikely]] return {};
  const uint64_t t = channel_caches;
  const bool power_of_two = (t & (t - 1)) == 0;
  const uint64_t factor = power_of_two ? t / 4 : uint64_t{1} << (64 - __builtin_clzll(t));
  uint64_t bytes = 0;
  if (__builtin_mul_overflow(factor, t * 1024, &bytes)) [[unlikely]] return {};
  return Optional<uint64_t>(bytes);
}

driver::PageTableShape AmdNavi4xPageFormat::shape() {
  driver::PageTableShape s;
  s.levels = 4;
  for (uint32_t i = 0; i < 4; ++i) s.index_bits[i] = 9;
  s.page_shift = 12;
  s.entry_bytes = 8;
  return s;
}

uint64_t AmdNavi4xPageFormat::table_entry(uint64_t table_bus_address, uint32_t) const {
  return (table_bus_address & kDirectoryAddressMask) | amd_core::pte::kValid | amd_core::pte::kSystem | amd_core::pte::kSnooped;
}

uint64_t AmdNavi4xPageFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  return (physical & kAddressMask) | (flags & ~kAddressMask) | amd_core::pte::kIsPteGc12;
}

bool AmdNavi4xPageFormat::present(uint64_t entry, uint32_t) const { return (entry & amd_core::pte::kValid) != 0; }

bool AmdNavi4xPageFormat::is_block(uint64_t entry, uint32_t) const { return (entry & amd_core::pte::kIsPteGc12) != 0; }

uint64_t AmdNavi4xPageFormat::table_address(uint64_t entry, uint32_t) const { return entry & kDirectoryAddressMask; }

uint64_t AmdNavi4xPageFormat::leaf_address(uint64_t entry, uint32_t) const { return entry & kAddressMask; }

void AmdNavi4xPageFormat::entries_written(ConstByteView entries, bool) const { driver::dma_clean(entries); }

// --- VRAM -----------------------------------------------------------------------------------------------------------------------------------

bool AmdNavi4xVram::reset(const MemoryPlan& plan) {
  kernel::ScopedMutex guard(lock_);
  usage_ = Usage();
  visible_limit_ = plan.visible_bytes;
  if (!ranges_.reset(0, plan.vram.bytes)) [[unlikely]] return false;
  if (plan.reserved_low != 0) {
    if (!ranges_.reserve(0, plan.reserved_low)) [[unlikely]] return false;
    usage_.pinned += plan.reserved_low;
    usage_.visible_pinned += visible_part(0, plan.reserved_low);
  }
  if (!ranges_.reserve(plan.gart_table_offset, plan.gart_table_bytes)) [[unlikely]] return false;
  usage_.pinned += plan.gart_table_bytes;
  usage_.visible_pinned += visible_part(plan.gart_table_offset, plan.gart_table_bytes);
  return true;
}

uint64_t AmdNavi4xVram::visible_part(uint64_t offset, uint64_t bytes) const {
  if (offset >= visible_limit_) return 0;
  const uint64_t room = visible_limit_ - offset;
  return bytes < room ? bytes : room;
}

Optional<uint64_t> AmdNavi4xVram::allocate(uint64_t bytes, uint64_t alignment) {
  kernel::ScopedMutex guard(lock_);
  const Optional<uint64_t> offset = ranges_.allocate(bytes, alignment);
  if (offset.has_value()) {
    usage_.pinned += bytes;
    usage_.visible_pinned += visible_part(offset.value(), bytes);
  }
  return offset;
}

bool AmdNavi4xVram::release(uint64_t offset) {
  kernel::ScopedMutex guard(lock_);
  uint64_t bytes = 0;
  if (!ranges_.release(offset, &bytes)) [[unlikely]] return false;
  usage_.pinned -= bytes;
  usage_.visible_pinned -= visible_part(offset, bytes);
  return true;
}

bool AmdNavi4xVram::reserve(uint64_t offset, uint64_t bytes) {
  kernel::ScopedMutex guard(lock_);
  if (!ranges_.reserve(offset, bytes)) [[unlikely]] return false;
  usage_.pinned += bytes;
  usage_.visible_pinned += visible_part(offset, bytes);
  return true;
}

AmdNavi4xVram::Usage AmdNavi4xVram::usage() {
  kernel::ScopedMutex guard(lock_);
  return usage_;
}

// --- GART -----------------------------------------------------------------------------------------------------------------------------------

MemoryStatus AmdNavi4xGart::init(const MemoryPlan& plan) {
  kernel::ScopedMutex guard(lock_);
  live_ = false;
  pages_ = 0;
  in_use_ = 0;
  const uint64_t length = aperture_.length();
  if (plan.gart_table_offset > length || plan.gart_table_bytes > length - plan.gart_table_offset ||
      plan.gart_pages() * kGartEntryBytes > plan.gart_table_bytes) [[unlikely]] {
    return MemoryStatus::kNoRoom;
  }
  if (!ranges_.reset(0, plan.gart_pages())) [[unlikely]] return MemoryStatus::kBadLayout;
  profile_ = plan.profile;
  table_offset_ = plan.gart_table_offset;
  start_ = plan.mc.gart_start;
  for (uint64_t page = 0; page < plan.gart_pages(); ++page) aperture_.write64(table_offset_ + page * kGartEntryBytes, 0);
  pages_ = plan.gart_pages();
  return MemoryStatus::kOk;
}

void AmdNavi4xGart::set_live(bool live) {
  kernel::ScopedMutex guard(lock_);
  live_ = live;
}

Optional<uint64_t> AmdNavi4xGart::allocate(uint64_t count) {
  kernel::ScopedMutex guard(lock_);
  if (pages_ == 0) [[unlikely]] return {};
  const Optional<uint64_t> first = ranges_.allocate(count, 1);
  if (first.has_value()) in_use_ += count;
  return first;
}

bool AmdNavi4xGart::release(uint64_t first_page) {
  kernel::ScopedMutex guard(lock_);
  uint64_t count = 0;
  if (!ranges_.release(first_page, &count)) [[unlikely]] return false;
  in_use_ -= count;
  return true;
}

uint64_t AmdNavi4xGart::pages_in_use() {
  kernel::ScopedMutex guard(lock_);
  return in_use_;
}

// The flush runs after the table lock is let go: once the MES routes GFXHUB flushes (9.4), a flush is a firmware round trip, and the
// engines read the table (never through this lock) meanwhile. Each caller still returns only after its own entries are flushed.
MemoryStatus AmdNavi4xGart::flush(bool live) {
  if (!live) return MemoryStatus::kOk;
  return tlb_.flush_all(0) == HubStatus::kOk ? MemoryStatus::kOk : MemoryStatus::kFlush;
}

MemoryStatus AmdNavi4xGart::map(uint64_t first_page, ArrayView<const uint64_t> bus_pages) {
  bool live = false;
  {
    kernel::ScopedMutex guard(lock_);
    if (pages_ == 0) [[unlikely]] return MemoryStatus::kNotReady;
    if (first_page > pages_ || bus_pages.size() > pages_ - first_page) [[unlikely]] return MemoryStatus::kBadRange;
    const uint64_t flags = gart_entry_flags();
    for (const uint64_t bus : bus_pages) {
      uint64_t entry = 0;
      if (!amd_core::make_pte(profile_, bus, flags, &entry)) [[unlikely]] return MemoryStatus::kBadRange;
    }
    uint64_t page = first_page;
    for (const uint64_t bus : bus_pages) {
      aperture_.write64(table_offset_ + page * kGartEntryBytes, bus | flags);
      ++page;
    }
    live = live_;
  }
  return flush(live);
}

MemoryStatus AmdNavi4xGart::unmap(uint64_t first_page, uint64_t count) {
  bool live = false;
  {
    kernel::ScopedMutex guard(lock_);
    if (pages_ == 0) [[unlikely]] return MemoryStatus::kNotReady;
    if (first_page > pages_ || count > pages_ - first_page) [[unlikely]] return MemoryStatus::kBadRange;
    for (uint64_t page = first_page; page < first_page + count; ++page) aperture_.write64(table_offset_ + page * kGartEntryBytes, 0);
    live = live_;
  }
  return flush(live);
}

uint64_t AmdNavi4xGart::entry(uint64_t page) {
  kernel::ScopedMutex guard(lock_);
  if (page >= pages_) [[unlikely]] return 0;
  return aperture_.read64(table_offset_ + page * kGartEntryBytes);
}

bool AmdNavi4xGart::save(ByteBuffer& out) {
  kernel::ScopedMutex guard(lock_);
  out.clear();
  if (pages_ == 0) [[unlikely]] return false;
  if (!out.append_unwritten(pages_ * kGartEntryBytes)) [[unlikely]] return false;
  ByteWriter writer(out.writable_view());
  for (uint64_t page = 0; page < pages_; ++page) writer.le64(aperture_.read64(table_offset_ + page * kGartEntryBytes));
  return writer.ok();
}

bool AmdNavi4xGart::restore(ConstByteView saved) {
  kernel::ScopedMutex guard(lock_);
  if (pages_ == 0 || saved.size() != pages_ * kGartEntryBytes) [[unlikely]] return false;
  ByteReader reader(saved);
  for (uint64_t page = 0; page < pages_; ++page) aperture_.write64(table_offset_ + page * kGartEntryBytes, reader.le64());
  return reader.ok();
}

// --- AmdNavi4xMemory --------------------------------------------------------------------------------------------------------------------------

MemoryStatus AmdNavi4xMemory::init(IpVersion gc, uint8_t pci_revision, uint64_t reserved_low) {
  release();
  VramLocation location;
  MemoryStatus status = read_vram_location(mmio_, &location);
  if (status != MemoryStatus::kOk) [[unlikely]] return status;
  MemoryPlan plan;
  status = plan_memory(location, gc, pci_revision, aperture_bytes_, reserved_low, &plan);
  if (status != MemoryStatus::kOk) [[unlikely]] return status;
  if (!vram_.reset(plan)) [[unlikely]] return MemoryStatus::kBadLayout;
  if (!scratch_.allocate(allocator_, kGpuPageBytes, kGpuPageBytes, driver::DmaZone::Below4G) ||
      !dummy_.allocate(allocator_, kGpuPageBytes, kGpuPageBytes, driver::DmaZone::Below4G)) [[unlikely]] {
    release();
    return MemoryStatus::kOutOfMemory;
  }
  status = gart_.init(plan);
  if (status != MemoryStatus::kOk) [[unlikely]] {
    release();
    return status;
  }
  plan_ = plan;
  ready_ = true;
  return MemoryStatus::kOk;
}

HubConfig AmdNavi4xMemory::hub_config() const {
  HubConfig c;
  c.vram_start = plan_.mc.vram_start;
  c.vram_end = plan_.mc.vram_end;
  c.gart_table = plan_.physical(plan_.gart_table_offset);
  c.gart_start = plan_.mc.gart_start;
  c.gart_end = plan_.mc.gart_end;
  c.agp_start = plan_.mc.agp_start;
  c.agp_end = plan_.mc.agp_end;
  c.scratch_page = scratch_.bus();
  c.dummy_page = dummy_.bus();
  c.max_pfn = plan_.geometry.max_pfn;
  c.page_table_depth = plan_.geometry.page_table_depth;
  c.page_table_block_size = plan_.geometry.page_table_block_size;
  c.bank_select = plan_.geometry.bank_select;
  c.bigk_fragment_size = plan_.geometry.bigk_fragment_size;
  c.retry_faults = plan_.retry_faults;
  c.stop_on_faults = true;
  return c;
}

MemoryStatus AmdNavi4xMemory::enable() {
  if (!ready_) [[unlikely]] return MemoryStatus::kNotReady;
  const HubConfig config = hub_config();
  if (gfxhub_.init(config) != HubStatus::kOk || mmhub_.init(config) != HubStatus::kOk) [[unlikely]] {
    disable();
    return MemoryStatus::kHub;
  }
  if (tlb_.flush_all(0) != HubStatus::kOk) [[unlikely]] {
    disable();
    return MemoryStatus::kFlush;
  }
  gart_.set_live(true);
  enabled_ = true;
  return MemoryStatus::kOk;
}

void AmdNavi4xMemory::disable() {
  gart_.set_live(false);
  gfxhub_.disable();
  mmhub_.disable();
  enabled_ = false;
}

void AmdNavi4xMemory::release() {
  scratch_.release();
  dummy_.release();
  ready_ = false;
}

// --- AmdNavi4xAddressSpace -------------------------------------------------------------------------------------------------------------------

bool AmdNavi4xAddressSpace::initialize() {
  if (!tables_.initialize(AmdNavi4xPageFormat::shape())) [[unlikely]] return false;
  const amd_core::ReservedVa reserved = amd_core::reserved_va(48);
  const uint64_t start = reserved.null_start + reserved.null_bytes;
  const bool ok = va_.reset(start, amd_core::va_hole_start(48) - start) && va_.reserve(reserved.trap_start, reserved.trap_bytes) &&
                  va_.reserve(reserved.seq64_start, reserved.seq64_bytes) && va_.reserve(reserved.csa_start, reserved.csa_bytes);
  if (!ok) [[unlikely]] {
    tables_.shutdown();
    return false;
  }
  return true;
}

void AmdNavi4xAddressSpace::shutdown() {
  bound_ = false;
  tables_.shutdown();
}

Optional<uint64_t> AmdNavi4xAddressSpace::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || bytes > ~uint64_t{0} - (kGpuPageBytes - 1)) [[unlikely]] return {};
  return va_.allocate(page_round_up(bytes), alignment < kGpuPageBytes ? kGpuPageBytes : alignment);
}

bool AmdNavi4xAddressSpace::release(uint64_t address) {
  uint64_t bytes = 0;
  return va_.release(address, &bytes);
}

MemoryStatus AmdNavi4xAddressSpace::flush_if_bound() {
  if (!bound_) return MemoryStatus::kOk;
  const HubStatus status = tlb_.flush(hub_, vmid_);
  return status == HubStatus::kOk || status == HubStatus::kPoweredOff ? MemoryStatus::kOk : MemoryStatus::kFlush;
}

MemoryStatus AmdNavi4xAddressSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, const amd_core::MappingFlags& request,
                                        const amd_core::BufferKind& buffer) {
  if (!tables_.ready()) [[unlikely]] return MemoryStatus::kNotReady;
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  if (!folded.has_value() || bytes == 0 || ((physical | bytes) & (kGpuPageBytes - 1)) != 0 || physical > kPhysicalLimit ||
      bytes - 1 > kPhysicalLimit - physical) [[unlikely]] {
    return MemoryStatus::kBadRange;
  }
  const Optional<uint64_t> last = amd_core::va_fold(address + (bytes - 1), 48);
  if (!last.has_value() || last.value() < folded.value()) [[unlikely]] return MemoryStatus::kBadRange;
  uint64_t flags = 0;
  if (amd_core::user_pte_flags(kGeneration, IpVersion{12, 0, 0}, request, buffer, amd_core::Gc12_1Policy{}, &flags) !=
      amd_core::PteError::kNone) [[unlikely]] {
    return MemoryStatus::kBadRange;
  }
  switch (tables_.map(folded.value(), physical, bytes, flags)) {
    case driver::PageTableBuilder::Result::Done: break;
    case driver::PageTableBuilder::Result::OutOfMemory: return MemoryStatus::kOutOfMemory;
    default: return MemoryStatus::kBadRange;
  }
  return flush_if_bound();
}

MemoryStatus AmdNavi4xAddressSpace::unmap(uint64_t address, uint64_t bytes) {
  if (!tables_.ready()) [[unlikely]] return MemoryStatus::kNotReady;
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  if (!folded.has_value() || !tables_.unmap(folded.value(), bytes)) [[unlikely]] return MemoryStatus::kBadRange;
  return flush_if_bound();
}

Optional<uint64_t> AmdNavi4xAddressSpace::translate(uint64_t address) const {
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  if (!folded.has_value()) [[unlikely]] return {};
  return tables_.translate(folded.value());
}

bool AmdNavi4xAddressSpace::entry_for(uint64_t address, uint64_t* entry) const {
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  uint32_t level = 0;
  return folded.has_value() && tables_.entry_for(folded.value(), entry, &level);
}

HubStatus AmdNavi4xAddressSpace::bind(Hub hub, uint32_t vmid) {
  if (!tables_.ready()) [[unlikely]] return HubStatus::kBadConfig;
  if (vmid == 0 || vmid >= kHubVmids) [[unlikely]] return HubStatus::kBadVmid;   // VMID 0 is the kernel's GART context
  const HubStatus status = tlb_.bind(hub, vmid, tables_.root());
  if (status != HubStatus::kOk && status != HubStatus::kPoweredOff) [[unlikely]] return status;
  hub_ = hub;
  vmid_ = vmid;
  bound_ = true;
  return status;
}

}  // namespace hardware::amd_navi4x
