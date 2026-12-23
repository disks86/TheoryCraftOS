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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint64_t k4GiB = uint64_t{1} << 32;
constexpr uint32_t kGlFlushMmuAll = 0x1F;   // FLUSH_FEMMU | UNK1 | UNK2 | FLUSH_PEMMU | UNK4

driver::PageTableShape shape_for(MmuVersion version) {
  driver::PageTableShape shape;
  shape.page_shift = 12;
  shape.entry_bytes = 4;
  if (version == MmuVersion::V1) {
    shape.levels = 1;
    shape.index_bits[0] = 19;   // 512 Ki entries: 2 GiB of 4 KiB pages
  } else {
    shape.levels = 2;
    shape.index_bits[0] = 10;   // MTLB: GPU address bits 31:22
    shape.index_bits[1] = 10;   // STLB: bits 21:12
  }
  return shape;
}

bool aligned_range(uint64_t address, uint64_t bytes) { return bytes != 0 && (address & (kPageBytes - 1)) == 0 && (bytes & (kPageBytes - 1)) == 0; }

}  // namespace

const char* map_status_name(MapStatus status) {
  switch (status) {
    case MapStatus::Done: return "done";
    case MapStatus::OutOfMemory: return "out of memory";
    case MapStatus::NoAddressSpace: return "no address space";
    case MapStatus::BadRange: return "bad range";
    case MapStatus::AlreadyMapped: return "already mapped";
    case MapStatus::ModeConflict: return "softpin and kernel-chosen addresses mixed";
    case MapStatus::NotReady: return "not ready";
  }
  return "?";
}

// --- Bad page -----------------------------------------------------------------------------------------------------------------------------

bool VivGcBadPage::initialize(allocators::IAllocator& allocator) {
  if (!page_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  for (uint32_t& word : page_.view().cast<uint32_t>()) word = kBadPagePattern;
  page_.clean();
  return true;
}

// --- Address space ------------------------------------------------------------------------------------------------------------------------

bool VivGcAddressSpace::initialize(uint64_t bad_page_physical, uint32_t memory_base) {
  shutdown();
  if (bad_page_physical >= k4GiB || (bad_page_physical & (kPageBytes - 1)) != 0) [[unlikely]] return false;
  v1_format_.set_bad_page(static_cast<uint32_t>(bad_page_physical));
  memory_base_ = memory_base;
  if (version_ == MmuVersion::V1) {
    if (!user_.reset(kMmuv1Base, kMmuv1Bytes)) [[unlikely]] return false;
  } else {
    if (!user_.reset(kSoftpinStart, kTop - kSoftpinStart)) [[unlikely]] return false;
  }
  if (!tables_.initialize(shape_for(version_), true)) [[unlikely]] return false;   // 32-bit physical memory (section 9)
  return true;
}

void VivGcAddressSpace::shutdown() {
  tables_.shutdown();
  (void)user_.reset(1, 1);
  generation_ = 0;
  user_mappings_ = 0;
  user_mode_ = UserMode::Unset;
}

bool VivGcAddressSpace::physical_ok(uint64_t physical, uint64_t bytes) const {
  const uint64_t limit = version_ == MmuVersion::V1 ? k4GiB : mmuv2::kPhysicalLimit;   // MMUv1 entries hold 32 bits, MMUv2 40
  return physical < limit && bytes <= limit - physical;
}

MapStatus VivGcAddressSpace::map_pages(uint64_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable) {
  const driver::PageTableBuilder::Result result =
      tables_.map(table_address(gpu_address), physical, bytes, writeable ? mmuv2::kWriteable : 0u);
  switch (result) {
    case driver::PageTableBuilder::Result::Done: return MapStatus::Done;
    case driver::PageTableBuilder::Result::OutOfMemory: return MapStatus::OutOfMemory;
    case driver::PageTableBuilder::Result::AlreadyMapped: return MapStatus::AlreadyMapped;
    case driver::PageTableBuilder::Result::NotReady: return MapStatus::NotReady;
    case driver::PageTableBuilder::Result::BadRange: break;
  }
  return MapStatus::BadRange;
}

MapStatus VivGcAddressSpace::map(uint64_t physical, uint64_t bytes, bool writeable, bool force_mmu, uint32_t* gpu_address) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (!aligned_range(physical, bytes) || !physical_ok(physical, bytes) || bytes > kMmuv1Bytes) [[unlikely]] return MapStatus::BadRange;
  if (version_ == MmuVersion::V1) {
    // The linear window: GPU address = physical - memory_base, for a segment that lies entirely below 0x80000000 of it.
    if (!force_mmu && physical >= memory_base_ && (physical - memory_base_) < kMmuv1Bytes - bytes) {
      *gpu_address = static_cast<uint32_t>(physical - memory_base_);
      return MapStatus::Done;
    }
  } else if (user_mode_ == UserMode::Softpin) [[unlikely]] {
    return MapStatus::ModeConflict;
  }
  const Optional<uint64_t> address = user_.allocate(bytes, kPageBytes);
  if (!address.has_value()) return MapStatus::NoAddressSpace;
  const MapStatus status = map_pages(*address, physical, bytes, writeable);
  if (status != MapStatus::Done) [[unlikely]] {
    (void)user_.release(*address);
    return status;
  }
  *gpu_address = static_cast<uint32_t>(*address);
  ++user_mappings_;
  if (version_ == MmuVersion::V2) user_mode_ = UserMode::KernelChosen;
  return MapStatus::Done;
}

MapStatus VivGcAddressSpace::map_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (version_ != MmuVersion::V2 || !aligned_range(gpu_address, bytes) || !physical_ok(physical, bytes) || (physical & (kPageBytes - 1)) != 0 ||
      gpu_address < kSoftpinStart || bytes > kTop - gpu_address) [[unlikely]]
    return MapStatus::BadRange;
  if (user_mode_ == UserMode::KernelChosen) [[unlikely]] return MapStatus::ModeConflict;
  // Overlaps with other softpinned buffers are found by the tables themselves (AlreadyMapped, nothing changed).
  const MapStatus status = map_pages(gpu_address, physical, bytes, writeable);
  if (status != MapStatus::Done) [[unlikely]] return status;
  ++user_mappings_;
  user_mode_ = UserMode::Softpin;
  return MapStatus::Done;
}

bool VivGcAddressSpace::pages_ok(ArrayView<const uint64_t> pages) const {
  if (pages.empty() || pages.size() > kMmuv1Bytes / kPageBytes) [[unlikely]] return false;
  for (const uint64_t page : pages)
    if ((page & (kPageBytes - 1)) != 0 || !physical_ok(page, kPageBytes)) [[unlikely]] return false;
  return true;
}

MapStatus VivGcAddressSpace::map_page_list(uint64_t gpu_address, ArrayView<const uint64_t> pages, bool writeable) {
  uint64_t done = 0;   // pages mapped so far
  while (done < pages.size()) {
    // One run of physically consecutive pages per table call.
    uint64_t run = 1;
    while (done + run < pages.size() && pages[done + run] == pages[done] + run * kPageBytes) ++run;
    const MapStatus status = map_pages(gpu_address + done * kPageBytes, pages[done], run * kPageBytes, writeable);
    if (status != MapStatus::Done) [[unlikely]] {
      if (done != 0) (void)tables_.unmap(table_address(gpu_address), done * kPageBytes);
      return status;
    }
    done += run;
  }
  return MapStatus::Done;
}

MapStatus VivGcAddressSpace::map_list(ArrayView<const uint64_t> pages, bool writeable, uint32_t* gpu_address) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (!gpu_address || !pages_ok(pages)) [[unlikely]] return MapStatus::BadRange;
  if (version_ == MmuVersion::V2 && user_mode_ == UserMode::Softpin) [[unlikely]] return MapStatus::ModeConflict;
  const uint64_t bytes = pages.size() * kPageBytes;
  const Optional<uint64_t> address = user_.allocate(bytes, kPageBytes);
  if (!address.has_value()) return MapStatus::NoAddressSpace;
  const MapStatus status = map_page_list(*address, pages, writeable);
  if (status != MapStatus::Done) [[unlikely]] {
    (void)user_.release(*address);
    return status;
  }
  *gpu_address = static_cast<uint32_t>(*address);
  ++user_mappings_;
  if (version_ == MmuVersion::V2) user_mode_ = UserMode::KernelChosen;
  return MapStatus::Done;
}

MapStatus VivGcAddressSpace::map_list_at(uint32_t gpu_address, ArrayView<const uint64_t> pages, bool writeable) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (version_ != MmuVersion::V2 || !pages_ok(pages) || (gpu_address & (kPageBytes - 1)) != 0 || gpu_address < kSoftpinStart ||
      pages.size() * kPageBytes > kTop - gpu_address) [[unlikely]]
    return MapStatus::BadRange;
  if (user_mode_ == UserMode::KernelChosen) [[unlikely]] return MapStatus::ModeConflict;
  // An overlap with another softpinned buffer is AlreadyMapped from the tables; the runs mapped before it are taken out again.
  const MapStatus status = map_page_list(gpu_address, pages, writeable);
  if (status != MapStatus::Done) [[unlikely]] return status;
  ++user_mappings_;
  user_mode_ = UserMode::Softpin;
  return MapStatus::Done;
}

MapStatus VivGcAddressSpace::map_kernel_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (version_ != MmuVersion::V2 || !aligned_range(gpu_address, bytes) || !physical_ok(physical, bytes) || (physical & (kPageBytes - 1)) != 0 ||
      gpu_address < kKernelStart || gpu_address >= kSoftpinStart || bytes > kSoftpinStart - gpu_address) [[unlikely]]
    return MapStatus::BadRange;
  // The kernel range holds a few fixed-address mappings (the command area); the tables are their record, and an overlap is AlreadyMapped.
  return map_pages(gpu_address, physical, bytes, writeable);
}

bool VivGcAddressSpace::unmap(uint32_t gpu_address, uint64_t bytes) {
  if (!ready() || !aligned_range(gpu_address, bytes)) [[unlikely]] return false;
  if (is_linear(gpu_address)) return bytes <= kMmuv1Bytes - gpu_address;   // the window owns nothing
  const bool kernel_range = version_ == MmuVersion::V2 && gpu_address < kSoftpinStart;
  if (kernel_range) {
    if (bytes > kSoftpinStart - gpu_address || !tables_.translate(gpu_address).has_value()) [[unlikely]] return false;
    if (!tables_.unmap(gpu_address, bytes)) [[unlikely]] return false;
    ++generation_;
    return true;
  }
  if (user_mode_ == UserMode::Softpin) {
    if (bytes > kTop - gpu_address || !tables_.translate(gpu_address).has_value()) [[unlikely]] return false;
  } else {
    const Optional<RangeAllocator<1024>::Range> range = user_.allocation_containing(gpu_address);
    if (!range.has_value() || range->start != gpu_address || range->bytes != bytes) [[unlikely]] return false;
  }
  if (!tables_.unmap(table_address(gpu_address), bytes)) [[unlikely]] return false;
  if (user_mode_ != UserMode::Softpin) (void)user_.release(gpu_address);
  ++generation_;
  if (user_mappings_ > 0 && --user_mappings_ == 0) user_mode_ = UserMode::Unset;
  return true;
}

Optional<uint64_t> VivGcAddressSpace::translate(uint32_t gpu_address) const {
  if (!ready()) [[unlikely]] return {};
  if (is_linear(gpu_address)) return uint64_t{gpu_address} + memory_base_;
  const uint64_t page = gpu_address & ~uint64_t{kPageBytes - 1};
  const Optional<uint64_t> physical = tables_.translate(table_address(page));
  if (!physical.has_value()) return {};
  return *physical + (gpu_address & (kPageBytes - 1));
}

// --- PTA ----------------------------------------------------------------------------------------------------------------------------------

bool VivGcPta::initialize(allocators::IAllocator& allocator) {
  shutdown();
  if (!table_.allocate(allocator, kEntries * 8, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  table_.clean();
  return true;
}

void VivGcPta::shutdown() {
  table_.release();
  for (uint64_t& word : used_) word = 0;
}

Optional<uint32_t> VivGcPta::allocate_index() {
  for (uint32_t i = 0; i < kEntries; ++i) {
    const uint64_t bit = uint64_t{1} << (i & 63);
    if (used_[i >> 6] & bit) continue;
    used_[i >> 6] |= bit;
    return i;
  }
  return {};
}

void VivGcPta::release_index(uint32_t index) {
  if (index >= kEntries) [[unlikely]] return;
  used_[index >> 6] &= ~(uint64_t{1} << (index & 63));
  if (ready()) {
    ArrayView<uint64_t> entries = table_.view().cast<uint64_t>();
    entries[index] = 0;
    driver::dma_clean(table_.view().subview(index * 8, 8));
  }
}

bool VivGcPta::set(uint32_t index, uint64_t mtlb) {
  if (!ready() || index >= kEntries || (mtlb & (kPageBytes - 1)) != 0 || mtlb >= mmuv2::kPhysicalLimit) [[unlikely]] return false;
  const uint64_t low = (mtlb & 0xFFFFFFFFu) | reg::kMmuv2Configuration_Mode_Mode4K;
  const uint64_t high = (mtlb >> 32) & 0xFFu;
  ArrayView<uint64_t> entries = table_.view().cast<uint64_t>();
  entries[index] = low | (high << 32);
  driver::dma_clean(table_.view().subview(index * 8, 8));
  return true;
}

uint64_t VivGcPta::entry(uint32_t index) const {
  if (!ready() || index >= kEntries) [[unlikely]] return 0;
  return table_.view().cast<uint64_t>()[index];
}

// --- Restore ------------------------------------------------------------------------------------------------------------------------------

VivGcMmu::Status VivGcMmu::restore_v1(uint32_t memory_base, uint64_t table) {
  if (table >= k4GiB) [[unlikely]] return Status::BadAddress;
  hardware_.write_linear_window(memory_base);
  const uint32_t address = static_cast<uint32_t>(table);
  hardware_.write(reg::kMcMmuFePageTable, address);
  hardware_.write(reg::kMcMmuTxPageTable, address);
  hardware_.write(reg::kMcMmuPePageTable, address);
  hardware_.write(reg::kMcMmuPezPageTable, address);
  hardware_.write(reg::kMcMmuRaPageTable, address);
  return Status::Done;
}

VivGcMmu::Status VivGcMmu::run_bootstrap(VivGcCommandWriter& writer, uint64_t bootstrap_physical, bool secure) {
  if (!writer.ok()) [[unlikely]] return Status::NoRoom;
  driver::dma_clean(writer.written().cast<uint8_t>());   // (a cast to bytes of the words written: the FE reads them from memory)
  if (!hardware_.start_fe(static_cast<uint32_t>(bootstrap_physical), writer.bytes() / 8)) [[unlikely]] return Status::NoRoom;
  if (!hardware_.wait_idle(kIdleTimeoutUs, kIdlePollUs)) [[unlikely]] return Status::Timeout;
  if (secure) {
    hardware_.write(reg::kMmuv2SecControl, reg::kMmuv2SecControl_Enable.mask());
  } else {
    hardware_.write(reg::kMmuv2Control, reg::kMmuv2Control_Enable.mask());
  }
  return Status::Done;
}

VivGcMmu::Status VivGcMmu::restore_v2(ArrayView<uint32_t> bootstrap, uint64_t bootstrap_physical, uint64_t mtlb, uint64_t bad_page) {
  if ((hardware_.read(reg::kMmuv2Control) & reg::kMmuv2Control_Enable.mask()) != 0) return Status::AlreadyEnabled;
  if (mtlb >= k4GiB || bad_page >= k4GiB || bootstrap_physical >= k4GiB) [[unlikely]] return Status::BadAddress;
  const VivGcIdentity& id = hardware_.identity();
  VivGcCommandWriter writer(bootstrap);
  const bool pipes[2] = {id.pipe_3d(), id.pipe_2d()};
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    if (!pipes[pipe]) continue;
    writer.load_state(reg::kGlPipeSelect, reg::kGlPipeSelect_Pipe.place(pipe));
    writer.load_state(reg::kMmuv2Configuration,
                      (static_cast<uint32_t>(mtlb) & reg::kMmuv2Configuration_Address.mask()) | reg::kMmuv2Configuration_Mode_Mode4K);
    writer.load_state(reg::kMmuv2SafeAddress, static_cast<uint32_t>(bad_page));
    writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
  }
  writer.end();
  return run_bootstrap(writer, bootstrap_physical, false);
}

VivGcMmu::Status VivGcMmu::restore_v2_secure(VivGcPta& pta, uint32_t index, uint64_t mtlb, ArrayView<uint32_t> bootstrap, uint64_t bootstrap_physical,
                                             uint64_t bad_page) {
  if ((hardware_.read(reg::kMmuv2SecControl) & reg::kMmuv2SecControl_Enable.mask()) != 0) return Status::AlreadyEnabled;
  if (!pta.ready() || index >= VivGcPta::kEntries || bootstrap_physical >= k4GiB || bad_page >= mmuv2::kPhysicalLimit) [[unlikely]]
    return Status::BadAddress;
  // 4. (prepared first, so that a refused MTLB leaves the registers untouched) PTA[index] = MTLB | MODE4_K.
  if (!pta.set(index, mtlb)) [[unlikely]] return Status::BadAddress;
  // 2. The PTA.
  hardware_.write(reg::kMmuv2PtaAddressLow, static_cast<uint32_t>(pta.physical()));
  hardware_.write(reg::kMmuv2PtaAddressHigh, static_cast<uint32_t>(pta.physical() >> 32));
  hardware_.write(reg::kMmuv2PtaControl, reg::kMmuv2PtaControl_Enable.mask());
  // 3. Safe addresses.
  const uint32_t high = static_cast<uint32_t>(bad_page >> 32) & 0xFFu;
  hardware_.write(reg::kMmuv2NonsecSafeAddrLow, static_cast<uint32_t>(bad_page));
  hardware_.write(reg::kMmuv2SecSafeAddrLow, static_cast<uint32_t>(bad_page));
  hardware_.write(reg::kMmuv2SafeAddressConfig,
                  reg::kMmuv2SafeAddressConfig_NonSecSafeAddrHigh.place(high) | reg::kMmuv2SafeAddressConfig_SecSafeAddrHigh.place(high));
  // 5. Bootstrap: MMUv2_PTA_CONFIG = INDEX(index); END.
  VivGcCommandWriter writer(bootstrap);
  writer.load_state(reg::kMmuv2PtaConfig, reg::kMmuv2PtaConfig_Index.place(index));
  writer.end();
  return run_bootstrap(writer, bootstrap_physical, true);
}

void VivGcMmu::emit_v1_flush(VivGcCommandWriter& writer) { writer.load_state(reg::kGlFlushMmu, kGlFlushMmuAll); }

void VivGcMmu::emit_v2_flush(VivGcCommandWriter& writer, SecurityMode security, bool switch_context, uint32_t pta_index, uint64_t mtlb) {
  const bool secure = security == SecurityMode::KernelSecure;
  if (secure && switch_context) writer.load_state(reg::kMmuv2PtaConfig, reg::kMmuv2PtaConfig_Index.place(pta_index));
  uint32_t configuration = reg::kMmuv2Configuration_ModeMask.mask() | reg::kMmuv2Configuration_Flush.place(reg::kMmuv2Configuration_Flush_Flush);
  if (!secure) configuration |= static_cast<uint32_t>(mtlb) & reg::kMmuv2Configuration_Address.mask();
  writer.load_state(reg::kMmuv2Configuration, configuration);
  writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
}

ConstByteView VivGcAddressSpace::root_table() const {
  if (!tables_.ready()) return ConstByteView();
  // The root is a table PageTableBuilder allocated in DMA memory (identity-mapped for the CPU): 2^index_bits[0] entries of 32 bits in both
  // formats (MMUv1 512 Ki entries, the MMUv2 MTLB 1024). It stays allocated until shutdown(); the view is only read for the dump.
  const uint64_t bytes = (uint64_t{1} << tables_.shape().index_bits[0]) * 4;
  return ConstByteView(driver::dma_pointer(tables_.root()), bytes);
}

}  // namespace hardware::viv_gc
