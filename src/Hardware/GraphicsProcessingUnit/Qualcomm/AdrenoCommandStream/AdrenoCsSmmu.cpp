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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace hardware::adreno_cs {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint64_t kBlock2M = 2ull << 20, kBlock1G = 1ull << 30;
// A [start, start + bytes) inside [range.start, range.start + range.bytes), without overflow.
bool inside(const VaRange& range, uint64_t start, uint64_t bytes) {
  return bytes != 0 && start >= range.start && bytes <= range.bytes && start - range.start <= range.bytes - bytes;
}
bool ranges_overlap(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes) { return a < b + b_bytes && b < a + a_bytes; }
}  // namespace

driver::PageTableShape lpae_shape(uint32_t ias) {
  driver::PageTableShape shape;
  shape.page_shift = 12;
  shape.entry_bytes = 8;
  const uint32_t bits = ias > 12 ? ias - 12 : 0;
  const uint32_t levels = (bits + 8) / 9;
  shape.levels = static_cast<uint8_t>(levels);
  for (uint32_t level = 0; level < levels && level < driver::PageTableShape::kMaxLevels; ++level) shape.index_bits[level] = 9;
  if (levels > 0) shape.index_bits[0] = static_cast<uint8_t>(bits - 9 * (levels - 1));
  return shape;
}

uint64_t AdrenoCsLpaeFormat::table_entry(uint64_t table_bus_address, uint32_t) const { return (table_bus_address & pte::kAddressMask) | pte::kTypeTableOrPage; }

uint64_t AdrenoCsLpaeFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const {
  const uint64_t type = architecture_level(level) == 3 ? pte::kTypeTableOrPage : pte::kTypeBlock;
  return (physical & pte::kAddressMask) | pte_attributes(static_cast<uint32_t>(flags)) | type;
}

void AdrenoCsLpaeFormat::entries_written(ConstByteView entries, bool) const {
  if (!coherent_walk_) driver::dma_clean(entries);
}

uint32_t tcr_value(uint32_t ias, bool coherent_walk, bool epd0) {
  const uint32_t size = 64 - ias;
  const uint32_t rgn = coherent_walk ? cb::kTcrRgnWbwa : cb::kTcrRgnNc;
  const uint32_t sh = coherent_walk ? 3u : 2u;
  uint32_t value = size << cb::kTcrT0szShift | rgn << cb::kTcrIrgn0Shift | rgn << cb::kTcrOrgn0Shift | sh << cb::kTcrSh0Shift |
                   cb::kTcrTg0_4k << cb::kTcrTg0Shift;
  value |= size << cb::kTcrT1szShift | rgn << cb::kTcrIrgn1Shift | rgn << cb::kTcrOrgn1Shift | sh << cb::kTcrSh1Shift | cb::kTcrTg1_4k << cb::kTcrTg1Shift;
  return value | (epd0 ? cb::kTcrEpd0 : 0u);   // EPD1 stays clear: TTBR1 always walks
}

VaRange va_range(SpaceKind kind, uint32_t ias, bool va_4gb_quirk) {
  if (!ias_supported(ias)) [[unlikely]] return {};
  const uint64_t half = uint64_t{1} << ias;
  switch (kind) {
    case SpaceKind::Process:
      if (va_4gb_quirk) return {kProcessVaStart, 4ull << 30};
      if (half <= kProcessVaStart) [[unlikely]] return {};
      return {kProcessVaStart, half - kProcessVaStart};
    case SpaceKind::Kernel: {
      const uint64_t aperture = ~uint64_t{0} << ias;   // bits 63:ias all ones
      const uint64_t start = aperture > kKernelVaFloor ? aperture : kKernelVaFloor;
      return {start, half - kPage};
    }
    case SpaceKind::Single32:
      return {kKernelVaFloor, (4ull << 30) - kPage - kKernelVaFloor};
  }
  return {};
}

const char* vm_status_name(VmStatus status) {
  static constexpr const char* kNames[] = {"ok", "out of memory", "bad argument", "no space", "already mapped", "not mapped", "TLB flush timed out",
                                           "not ready", "wrong mode", "no PRR page"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- Address space ---

AdrenoCsAddressSpace::AdrenoCsAddressSpace(allocators::IAllocator& allocator, SpaceKind kind, uint32_t ias, bool coherent_walk, bool va_4gb_quirk,
                                           bool user_managed)
    : kind_(kind),
      ias_(kind == SpaceKind::Single32 ? 32 : ias),
      user_managed_(user_managed),
      ias_ok_(ias_supported(kind == SpaceKind::Single32 ? 32 : ias)),
      range_(va_range(kind, kind == SpaceKind::Single32 ? 32 : ias, va_4gb_quirk)),
      format_(lpae_shape(kind == SpaceKind::Single32 ? 32 : ias).levels, coherent_walk),
      builder_(allocator, format_),
      pinned_(allocator) {}

bool AdrenoCsAddressSpace::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (!ias_ok_ || range_.bytes == 0) [[unlikely]] return false;
  if (!ranges_.reset(range_.start, range_.bytes)) [[unlikely]] return false;
  // The tables may lie anywhere the SMMU's output size reaches; A3xx/A4xx-era SMMUs are walked through 32-bit table pointers only in the old
  // "IOMMU v1" format, which this unit does not drive, so no zone restriction.
  return builder_.initialize(lpae_shape(ias_), false);
}

bool AdrenoCsAddressSpace::ready() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.ready();
}

uint64_t AdrenoCsAddressSpace::root() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.root();
}

void AdrenoCsAddressSpace::set_tlb(ITlbFlush* tlb) {
  kernel::ScopedMutex guard(mutex_);
  tlb_ = tlb;
}

void AdrenoCsAddressSpace::set_prr_page(uint64_t physical) {
  kernel::ScopedMutex guard(mutex_);
  prr_page_ = physical;
}

bool AdrenoCsAddressSpace::to_table(uint64_t iova, uint64_t bytes, uint64_t* out) const {
  if (!inside(range_, iova, bytes)) return false;
  const uint64_t low_mask = (uint64_t{1} << ias_) - 1;
  if (kind_ == SpaceKind::Kernel && (iova >> ias_) != (~uint64_t{0} >> ias_)) return false;
  *out = iova & low_mask;
  return true;
}

VmStatus AdrenoCsAddressSpace::map_locked(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags, bool blocks) {
  uint64_t table_address = 0;
  if ((flags & ~kMapFlagsMask) != 0 || ((iova | physical | bytes) & (kPage - 1)) != 0 || !to_table(iova, bytes, &table_address)) [[unlikely]] {
    return VmStatus::BadArgument;
  }
  if (physical > pte::kAddressMask || bytes - 1 > pte::kAddressMask - physical) [[unlikely]] return VmStatus::BadArgument;
  const uint32_t levels = builder_.shape().levels;
  const uint32_t first = 4 - levels;   // the architecture's level of the builder's root
  // The block size the position allows (9.2): 1 GiB at level 1, 2 MiB at level 2 when both addresses are aligned and enough is left; else a page.
  auto pick = [&](uint64_t va, uint64_t pa, uint64_t left) -> uint64_t {
    if (!blocks) return kPage;
    if (first <= 1 && ((va | pa) & (kBlock1G - 1)) == 0 && left >= kBlock1G) return kBlock1G;
    if (((va | pa) & (kBlock2M - 1)) == 0 && left >= kBlock2M) return kBlock2M;
    return kPage;
  };
  auto level_of = [&](uint64_t size) -> uint32_t { return (size == kBlock1G ? 1u : size == kBlock2M ? 2u : 3u) - first; };
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t size = pick(table_address + done, physical + done, bytes - done);
    uint64_t run = size;
    while (run < bytes - done && pick(table_address + done + run, physical + done + run, bytes - done - run) == size) run += size;
    const auto result = builder_.map(table_address + done, physical + done, run, flags, level_of(size));
    if (result != driver::PageTableBuilder::Result::Done) [[unlikely]] {
      // Take out the runs mapped by this call (whole runs, so no block is cut); the GPU may already have cached them, so flush the TLB as after any unmap (9.5).
      if (done != 0 && builder_.unmap(table_address, done)) (void)flush_locked();
      if (result == driver::PageTableBuilder::Result::AlreadyMapped) return VmStatus::AlreadyMapped;
      if (result == driver::PageTableBuilder::Result::OutOfMemory) return VmStatus::OutOfMemory;
      return VmStatus::BadArgument;
    }
    done += run;
  }
  return VmStatus::Ok;
}

VmStatus AdrenoCsAddressSpace::flush_locked() {
  if (tlb_ != nullptr && !tlb_->flush_tlb()) [[unlikely]] return VmStatus::TlbTimeout;
  return VmStatus::Ok;
}

VmStatus AdrenoCsAddressSpace::map(uint64_t physical, uint64_t bytes, uint32_t flags, uint64_t* iova, uint64_t alignment) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (user_managed_) [[unlikely]] return VmStatus::WrongMode;
  if (bytes == 0 || (bytes & (kPage - 1)) != 0 || alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]] return VmStatus::BadArgument;
  const Optional<uint64_t> address = ranges_.allocate(bytes, alignment);
  if (!address.has_value()) return VmStatus::NoSpace;
  const VmStatus status = map_locked(address.value(), physical, bytes, flags, true);
  if (status != VmStatus::Ok) [[unlikely]] {
    (void)ranges_.release(address.value());
    return status;
  }
  *iova = address.value();
  return VmStatus::Ok;
}

bool AdrenoCsAddressSpace::overlaps_locked(uint64_t iova, uint64_t bytes) const {
  for (const Pinned& p : pinned_) {
    if (p.in_use && ranges_overlap(p.iova, p.bytes, iova, bytes)) return true;
  }
  return false;
}

VmStatus AdrenoCsAddressSpace::map_pinned(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (user_managed_) [[unlikely]] return VmStatus::WrongMode;
  uint64_t table_address = 0;
  if (((iova | bytes) & (kPage - 1)) != 0 || !to_table(iova, bytes, &table_address)) [[unlikely]] return VmStatus::BadArgument;
  if (overlaps_locked(iova, bytes)) return VmStatus::AlreadyMapped;
  // Inside one hole left by an earlier pin: split the hole. Otherwise the range must still be free in the allocator, which then gives it up for good
  // (RangeAllocator cannot take a reservation back; the hole is kept for later pins).
  uint64_t hole = pinned_.count();
  for (uint64_t i = 0; i < pinned_.count(); ++i) {
    const Pinned& p = pinned_[i];
    if (!p.in_use && iova >= p.iova && bytes <= p.bytes && iova - p.iova <= p.bytes - bytes) {
      hole = i;
      break;
    }
  }
  if (hole == pinned_.count()) {
    if (!pinned_.reserve(pinned_.count() + 1)) [[unlikely]] return VmStatus::OutOfMemory;
    if (!ranges_.reserve(iova, bytes)) return VmStatus::AlreadyMapped;
    const VmStatus status = map_locked(iova, physical, bytes, flags, true);
    // A failed map leaves the reservation as a hole for later pins.
    (void)pinned_.push_back(Pinned{iova, bytes, status == VmStatus::Ok});
    return status;
  }
  // Split the hole into [before][pin][after]: room for up to two more records first, so that nothing fails half-way.
  if (!pinned_.reserve(pinned_.count() + 2)) [[unlikely]] return VmStatus::OutOfMemory;
  const VmStatus status = map_locked(iova, physical, bytes, flags, true);
  if (status != VmStatus::Ok) [[unlikely]] return status;
  const Pinned old = pinned_[hole];
  pinned_[hole] = Pinned{iova, bytes, true};
  if (iova > old.iova) (void)pinned_.push_back(Pinned{old.iova, iova - old.iova, false});
  const uint64_t end = iova + bytes, old_end = old.iova + old.bytes;
  if (old_end > end) (void)pinned_.push_back(Pinned{end, old_end - end, false});
  return VmStatus::Ok;
}

VmStatus AdrenoCsAddressSpace::unmap(uint64_t iova) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (user_managed_) [[unlikely]] return VmStatus::WrongMode;
  uint64_t table_address = 0;
  for (Pinned& p : pinned_) {
    if (p.in_use && p.iova == iova) {
      if (!to_table(p.iova, p.bytes, &table_address) || !builder_.unmap(table_address, p.bytes)) [[unlikely]] return VmStatus::BadArgument;
      p.in_use = false;
      return flush_locked();
    }
  }
  const auto allocation = ranges_.allocation_containing(iova);
  if (!allocation.has_value() || allocation.value().start != iova) return VmStatus::NotMapped;
  const uint64_t bytes = allocation.value().bytes;
  if (!to_table(iova, bytes, &table_address) || !builder_.unmap(table_address, bytes)) [[unlikely]] return VmStatus::BadArgument;
  // The address range is given back only after the TLB no longer holds it (9.5).
  const VmStatus flushed = flush_locked();
  if (!ranges_.release(iova)) [[unlikely]] return VmStatus::OutOfMemory;   // the free table is full: the range stays allocated, unmapped
  return flushed;
}

VmStatus AdrenoCsAddressSpace::bind(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (!user_managed_) [[unlikely]] return VmStatus::WrongMode;
  return map_locked(iova, physical, bytes, flags, false);
}

VmStatus AdrenoCsAddressSpace::bind_null(uint64_t iova, uint64_t bytes, uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (!user_managed_) [[unlikely]] return VmStatus::WrongMode;
  if (prr_page_ == 0) [[unlikely]] return VmStatus::NoPrr;
  uint64_t table_address = 0;
  if ((flags & ~kMapFlagsMask) != 0 || ((iova | bytes) & (kPage - 1)) != 0 || !to_table(iova, bytes, &table_address)) [[unlikely]] {
    return VmStatus::BadArgument;
  }
  // Nothing of the range may be mapped already: checked first, so that the loop below never stops half-way on AlreadyMapped.
  for (uint64_t offset = 0; offset < bytes; offset += kPage) {
    if (builder_.translate(table_address + offset).has_value()) return VmStatus::AlreadyMapped;
  }
  for (uint64_t offset = 0; offset < bytes; offset += kPage) {
    const auto result = builder_.map(table_address + offset, prr_page_, kPage, flags);
    if (result != driver::PageTableBuilder::Result::Done) [[unlikely]] {
      if (offset != 0 && builder_.unmap(table_address, offset)) (void)flush_locked();   // as after any unmap (9.5)
      return result == driver::PageTableBuilder::Result::OutOfMemory ? VmStatus::OutOfMemory : VmStatus::BadArgument;
    }
  }
  return VmStatus::Ok;
}

VmStatus AdrenoCsAddressSpace::unbind(uint64_t iova, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmStatus::NotReady;
  if (!user_managed_) [[unlikely]] return VmStatus::WrongMode;
  uint64_t table_address = 0;
  if (((iova | bytes) & (kPage - 1)) != 0 || !to_table(iova, bytes, &table_address)) [[unlikely]] return VmStatus::BadArgument;
  if (!builder_.unmap(table_address, bytes)) [[unlikely]] return VmStatus::BadArgument;   // cannot happen: VM_BIND maps pages only
  return flush_locked();
}

Optional<uint64_t> AdrenoCsAddressSpace::translate(uint64_t iova) const {
  kernel::ScopedMutex guard(mutex_);
  uint64_t table_address = 0;
  if (!builder_.ready() || !to_table(iova & ~(kPage - 1), kPage, &table_address)) return {};
  const Optional<uint64_t> page = builder_.translate(table_address);
  if (!page.has_value()) return {};
  return page.value() | (iova & (kPage - 1));
}

bool AdrenoCsAddressSpace::entry_for(uint64_t iova, uint64_t* entry, uint32_t* level) const {
  kernel::ScopedMutex guard(mutex_);
  uint64_t table_address = 0;
  if (!builder_.ready() || !to_table(iova & ~(kPage - 1), kPage, &table_address)) return false;
  return builder_.entry_for(table_address, entry, level);
}

uint64_t AdrenoCsAddressSpace::free_bytes() const {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.free_bytes();
}

uint32_t AdrenoCsAddressSpace::table_count() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.table_count();
}

// --- Fault decoding ---

FaultSyndrome decode_fsynr0(uint32_t v) {
  FaultSyndrome s;
  s.privilege = static_cast<uint8_t>(v & 3);
  s.write = (v >> 4) & 1;
  s.pnu = (v >> 5) & 1;
  s.instruction = (v >> 6) & 1;
  s.non_secure = (v >> 8) & 1;
  s.page_table_walk = (v >> 10) & 1;
  s.address_translation = (v >> 11) & 1;
  s.context_bank = static_cast<uint8_t>(v >> 16);
  return s;
}

const char* fsr_fault_name(uint32_t value) {
  static constexpr const char* kNames[] = {"translation", "access flag", "permission", "external", "TLB match conflict", "TLB lock",
                                           "address size", "unsupported upstream transaction"};
  const uint32_t bits = (value >> 1) & 0xFF;
  if (bits == 0) return (value & fsr::kMulti) ? "multiple" : "none";
  return kNames[__builtin_ctz(bits)];
}

const char* a6xx_uche_client_name(uint8_t client) {
  static constexpr const char* kNames[] = {"VFD", "SP", "VSC", "VPC", "HLSQ", "PC", "LRZ"};
  return client < 7 ? kNames[client] : "unknown";
}

const char* fault_unit_name(FaultUnit unit) {
  static constexpr const char* kNames[] = {"CP", "CCU", "flag cache", "CDP prefetch", "GMU", "UCHE client", "TP", "TP or VFD", "UCHE",
                                           "LPAC client", "LPAC", "BR/BV", "unknown"};
  const uint8_t index = static_cast<uint8_t>(unit);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

FaultBlock decode_fault_block(Generation generation, bool a660_family, uint32_t fsynr1, uint32_t client_pf) {
  FaultBlock block;
  block.block_id = static_cast<uint8_t>(fsynr1);
  const bool wide_client = generation >= Generation::A7xx || a660_family;
  block.client = static_cast<uint8_t>(client_pf & (wide_client ? 0x7Fu : 0x7u));
  switch (block.block_id) {
    case 0: block.unit = FaultUnit::Cp; return block;
    case 4: block.unit = FaultUnit::Ccu; return block;
    case 5: block.unit = generation >= Generation::A7xx ? FaultUnit::FlagCache : FaultUnit::Unknown; return block;
    case 6: block.unit = FaultUnit::CdpPrefetch; return block;
    case 7: block.unit = FaultUnit::Gmu; return block;
    default: break;
  }
  if (generation >= Generation::A7xx) {
    // 16 block-3 clients on A7xx, 17 on A8xx (STCHE is client 16).
    const uint8_t clients = generation >= Generation::A8xx ? 17 : 16;
    switch (block.block_id) {
      case 1: block.unit = FaultUnit::BrBvCatchAll; break;
      case 2: block.unit = FaultUnit::LpacCatchAll; break;
      case 3: block.unit = block.client < clients ? FaultUnit::UcheClient : FaultUnit::Unknown; break;
      case 8: block.unit = (block.client == 1 || block.client == 4 || block.client == 7) ? FaultUnit::LpacClient : FaultUnit::Unknown; break;
      default: block.unit = FaultUnit::Unknown; break;
    }
    return block;
  }
  if (generation == Generation::A6xx && a660_family) {
    if (block.block_id == 1) block.unit = FaultUnit::Uche;
    else if (block.block_id == 3) block.unit = block.client < 8 ? FaultUnit::UcheClient : FaultUnit::Unknown;
    return block;
  }
  if (generation == Generation::A6xx) {
    if (block.block_id == 1) block.unit = FaultUnit::Uche;
    else if (block.block_id == 2) block.unit = block.client == 0 ? FaultUnit::Tp : FaultUnit::TpOrVfd;
    else if (block.block_id == 3) block.unit = block.client < 7 ? FaultUnit::UcheClient : FaultUnit::Unknown;
  }
  return block;
}

bool AdrenoCsStallPolicy::on_fault(uint32_t fsr_value, uint64_t now_us) {
  const bool dump = (fsr_value & fsr::kSs) != 0 && !dump_pending_;
  if (dump) dump_pending_ = true;
  stall_ = false;
  off_until_ = now_us + kStallOffUs;
  return dump;
}

bool AdrenoCsStallPolicy::on_submit(uint64_t now_us) {
  if (stall_ || dump_pending_ || now_us < off_until_) return false;
  stall_ = true;
  return true;
}

// --- Context bank ---

void AdrenoCsContextBank::write_sctlr(uint32_t value) {
  __atomic_store_n(&sctlr_, value, __ATOMIC_RELAXED);
  bank_.write32(cb::kSctlr, value);
}

BankStatus AdrenoCsContextBank::attach_kernel(const AdrenoCsAddressSpace& space, uint32_t ias, bool coherent_walk, FaultMode mode) {
  if (!ias_supported(ias) || space.root() == 0) [[unlikely]] return BankStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  bank_.write32(cb::kMair0, static_cast<uint32_t>(kMairValue));
  bank_.write32(cb::kMair1, static_cast<uint32_t>(kMairValue >> 32));
  if (space.kind() == SpaceKind::Kernel) {
    bank_.write64_split(cb::kTtbr1, space.ttbr(0));
    bank_.write64_split(cb::kTtbr0, 0);
    bank_.write32(cb::kTcr, tcr_value(ias, coherent_walk, true));
  } else {
    // A3xx/A4xx: one table through TTBR0, TTBR1 walks off.
    bank_.write64_split(cb::kTtbr0, space.ttbr(0));
    bank_.write64_split(cb::kTtbr1, 0);
    bank_.write32(cb::kTcr, tcr_value(32, coherent_walk, false) | cb::kTcrEpd1);
  }
  bank_.write32(cb::kContextIdr, 0);
  bank_.write32(cb::kActlr, cb::kActlrAdreno);
  uint32_t sctlr = cb::kSctlrM | cb::kSctlrCfie;
  switch (mode) {
    case FaultMode::LinuxStall: sctlr |= cb::kSctlrCfcfg | cb::kSctlrHupcf; break;
    case FaultMode::LinuxNoStall: sctlr |= cb::kSctlrHupcf; break;
    case FaultMode::HaltOnFault: sctlr |= cb::kSctlrCfcfg; break;
    case FaultMode::TerminateOthersProceed: sctlr |= cb::kSctlrHupcf; break;
    case FaultMode::TerminateFeature: break;
  }
  write_sctlr(sctlr);
  split_ = false;
  return flush_locked() ? BankStatus::Ok : BankStatus::Timeout;
}

BankStatus AdrenoCsContextBank::enter_split_mode(const AdrenoCsAddressSpace& process, uint32_t ias, bool coherent_walk) {
  if (!ias_supported(ias) || process.kind() != SpaceKind::Process || process.root() == 0) [[unlikely]] return BankStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  bank_.write64_split(cb::kTtbr0, process.ttbr(0));
  if (!split_) bank_.write32(cb::kTcr, tcr_value(ias, coherent_walk, false));
  split_ = true;
  return flush_locked() ? BankStatus::Ok : BankStatus::Timeout;
}

bool AdrenoCsContextBank::flush_locked() {
  bank_.write32(cb::kTlbiAll, 1);
  bank_.write32(cb::kTlbSync, 0);
  return bank_.poll32(cb::kTlbStatus, cb::kTlbStatusActive, 0, time_, kTlbSyncTimeoutUs, kTlbSyncIntervalUs);
}

bool AdrenoCsContextBank::flush_tlb() {
  kernel::ScopedMutex guard(mutex_);
  return flush_locked();
}

BankStatus AdrenoCsContextBank::enable_prr(uint64_t page_physical) {
  if (base_ == nullptr || page_physical == 0 || (page_physical & (kPage - 1)) != 0) [[unlikely]] return BankStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  base_->write32(kGfxPrrCfgLaddr, static_cast<uint32_t>(page_physical));
  base_->write32(kGfxPrrCfgUaddr, static_cast<uint32_t>(page_physical >> 32));
  (void)bank_.update32(cb::kActlr, cb::kActlrPrrEnable, cb::kActlrPrrEnable);
  return BankStatus::Ok;
}

void AdrenoCsContextBank::set_stall(bool on) {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t current = __atomic_load_n(&sctlr_, __ATOMIC_RELAXED);
  write_sctlr((current & ~cb::kSctlrCfcfg) | (on ? cb::kSctlrCfcfg : 0u) | cb::kSctlrHupcf);
}

void AdrenoCsContextBank::resume(bool terminate) { bank_.write32(cb::kResume, terminate ? cb::kResumeTerminate : 0u); }

void AdrenoCsContextBank::mask_fault_interrupt() {
  // From the fault interrupt: no lock. The shadow is updated atomically; the register gets the result.
  const uint32_t value = __atomic_and_fetch(&sctlr_, ~cb::kSctlrCfie, __ATOMIC_RELAXED);
  bank_.write32(cb::kSctlr, value);
}

void AdrenoCsContextBank::terminate_stalled() {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t current = __atomic_load_n(&sctlr_, __ATOMIC_RELAXED);
  write_sctlr(current & ~(cb::kSctlrCfcfg | cb::kSctlrHupcf));
  bank_.write32(cb::kFsr, 0xFFFFFFFFu);
  bank_.write32(cb::kResume, cb::kResumeTerminate);
}

void AdrenoCsContextBank::rearm() {
  kernel::ScopedMutex guard(mutex_);
  bank_.write32(cb::kFsr, 0xFFFFFFFFu);
  write_sctlr(__atomic_load_n(&sctlr_, __ATOMIC_RELAXED) | cb::kSctlrCfie);
}

void AdrenoCsContextBank::clear_fault(uint32_t fsr_value) { bank_.write32(cb::kFsr, fsr_value); }

SmmuFault AdrenoCsContextBank::capture_fault() const {
  SmmuFault fault;
  fault.fsr = bank_.read32(cb::kFsr);
  fault.fsynr0 = bank_.read32(cb::kFsynr0);
  fault.fsynr1 = bank_.read32(cb::kFsynr1);
  fault.far = bank_.read64_split(cb::kFar);
  if (global1_ != nullptr) fault.stream_id = static_cast<uint16_t>(global1_->read32(cbfrsynra(index_)));
  fault.ttbr0 = bank_.read64_split(cb::kTtbr0);
  fault.contextidr = bank_.read32(cb::kContextIdr);
  return fault;
}

bool allocate_prr_page(allocators::IAllocator& allocator, driver::DmaBuffer& page) {
  if (!page.allocate(allocator, kPage, kPage)) [[unlikely]] return false;   // DmaBuffer zero-fills
  page.clean();
  return true;
}

}  // namespace hardware::adreno_cs
