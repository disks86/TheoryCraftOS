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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Gart.hpp"

namespace hardware::amd_r300 {

using namespace gart_reg;
namespace gart_flag = amd_radeon::gart_flag;

namespace {

constexpr uint64_t kPage = 4096;

// The single place that stores into the table. The table is memory the chip reads at any time (a DMA block or the VRAM mapping), so
// each entry must be one aligned store of its full width: the constructor checked that the view is aligned to the entry size, and
// `offset` is a multiple of it inside the view (checked by the callers through subview()). Entries are little-endian.
template <typename T>
void store_entry(ByteView slot, T value) {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  value = sizeof(T) == 8 ? static_cast<T>(__builtin_bswap64(value)) : static_cast<T>(__builtin_bswap32(static_cast<uint32_t>(value)));
#endif
  __atomic_store_n(reinterpret_cast<T*>(slot.data()), value, __ATOMIC_RELAXED);
}

template <typename T>
T load_entry(ByteView slot) {
  T value = __atomic_load_n(reinterpret_cast<const T*>(slot.data()), __ATOMIC_RELAXED);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  value = sizeof(T) == 8 ? static_cast<T>(__builtin_bswap64(value)) : static_cast<T>(__builtin_bswap32(static_cast<uint32_t>(value)));
#endif
  return value;
}

}  // namespace

uint32_t gart_entry_bytes(GartKind kind) {
  switch (kind) {
    case GartKind::Agp: return 0;
    case GartKind::Rs600: return 8;
    default: return 4;
  }
}

uint64_t gart_table_bytes(GartKind kind, uint64_t gtt_size) { return gtt_size / kPage * gart_entry_bytes(kind); }

AmdR300Gart::AmdR300Gart(AmdR300Access& access, GartKind kind, ByteView table, uint64_t table_address, const AddressLayout& layout)
    : access_(access), kind_(kind), table_(table), table_address_(table_address), layout_(layout) {
  const uint32_t entry = gart_entry_bytes(kind);
  const uint64_t needed = gart_table_bytes(kind, layout.gtt_size);
  const uint64_t pages = layout.gtt_size / kPage;
  valid_ = entry != 0 && layout.gtt_size != 0 && layout.gtt_size % kPage == 0 && pages <= UINT32_MAX && table.size() >= needed &&
           (reinterpret_cast<uintptr_t>(table.data()) % entry) == 0 && table_address % kPage == 0;
  entries_ = valid_ ? static_cast<uint32_t>(pages) : 0;
}

uint64_t AmdR300Gart::encode(uint64_t address, uint32_t flags) {
  const bool readable = (flags & gart_flag::kReadable) != 0, writable = (flags & gart_flag::kWritable) != 0;
  const bool unsnooped = (flags & gart_flag::kSnooped) == 0;
  switch (kind_) {
    case GartKind::Pci: return address & 0xFFFFF000u;   // a 32-bit bus address, no flags
    case GartKind::Pcie:
      return (((address >> 32) & 0xFFu) << 24) | ((address >> 8) & 0x00FFFFF0u) | (uint64_t{readable} << 3) | (uint64_t{writable} << 2) |
             uint64_t{unsnooped};
    case GartKind::Chipset:
      return (address & 0xFFFFF000u) | (((address >> 32) & 0xFFu) << 4) | (uint64_t{readable} << 3) | (uint64_t{writable} << 2) |
             uint64_t{unsnooped};
    case GartKind::Rs600: {
      const uint64_t valid = (flags & gart_flag::kValid) != 0;
      const uint64_t snooped = !unsnooped;
      return (address & ~0xFFFull) | valid | (1ull << 1) | (snooped << 2) | (uint64_t{readable} << 5) | (uint64_t{writable} << 6);
    }
    case GartKind::Agp: return 0;
  }
  return 0;
}

void AmdR300Gart::write_entry(uint32_t index, uint64_t entry) {
  if (!valid_ || index >= entries_) [[unlikely]] return;
  if (kind_ == GartKind::Rs600) {
    store_entry<uint64_t>(table_.subview(uint64_t{index} * 8, 8), entry);
  } else {
    store_entry<uint32_t>(table_.subview(uint64_t{index} * 4, 4), static_cast<uint32_t>(entry));
  }
}

uint64_t AmdR300Gart::read_entry(uint32_t index) const {
  if (!valid_ || index >= entries_) [[unlikely]] return 0;
  if (kind_ == GartKind::Rs600) return load_entry<uint64_t>(table_.subview(uint64_t{index} * 8, 8));
  return load_entry<uint32_t>(table_.subview(uint64_t{index} * 4, 4));
}

void AmdR300Gart::flush_tlb() {
  switch (kind_) {
    case GartKind::Pcie: flush_pcie(); break;
    case GartKind::Chipset: flush_timed_out_ = flush_chipset() != Wait::Ok; break;
    case GartKind::Rs600: flush_rs600(); break;
    default: break;   // PCI GART and AGP: no TLB
  }
}

void AmdR300Gart::flush_pcie() {
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const uint32_t cntl = access_.pcie_read(kPcieTxGartCntl);
    access_.pcie_write(kPcieTxGartCntl, cntl | kPcieGartInvalidateTlb);
    (void)access_.pcie_read(kPcieTxGartCntl);
    access_.pcie_write(kPcieTxGartCntl, cntl);
  }
}

Wait AmdR300Gart::flush_chipset() {
  access_.mc_write(kGartCacheCntrl, 1);
  const Wait wait = access_.poll([&] { return (access_.mc_read(kGartCacheCntrl) & 1u) == 0; });
  access_.mc_write(kGartCacheCntrl, 0);
  return wait;
}

void AmdR300Gart::flush_rs600() {
  constexpr uint32_t kInvalidate = 3u << 28;
  uint32_t value = access_.mc_read(kRs600McPt0Cntl);
  value &= ~kInvalidate;
  access_.mc_write(kRs600McPt0Cntl, value);
  value |= kInvalidate;
  access_.mc_write(kRs600McPt0Cntl, value);
  value &= ~kInvalidate;
  access_.mc_write(kRs600McPt0Cntl, value);
  (void)access_.mc_read(kRs600McPt0Cntl);
}

Wait AmdR300Gart::enable() {
  if (!valid_) [[unlikely]] return Wait::Timeout;
  Wait wait = Wait::Ok;
  switch (kind_) {
    case GartKind::Pci: wait = enable_pci(); break;
    case GartKind::Pcie: wait = enable_pcie(); break;
    case GartKind::Chipset: wait = enable_chipset(); break;
    case GartKind::Rs600: wait = enable_rs600(); break;
    case GartKind::Agp: return Wait::Timeout;
  }
  enabled_ = wait == Wait::Ok;
  return wait;
}

Wait AmdR300Gart::enable_pci() {
  access_.set_bits(kAicCntl, kAicDiscardOutside);
  access_.write(kAicLoAddr, static_cast<uint32_t>(layout_.gtt_start));
  access_.write(kAicHiAddr, static_cast<uint32_t>(layout_.gtt_end));
  access_.write(kAicPtBase, static_cast<uint32_t>(table_address_));
  access_.set_bits(kAicCntl, kAicTranslateEnable);
  return Wait::Ok;
}

Wait AmdR300Gart::enable_pcie() {
  access_.pcie_write(kPcieTxGartCntl, kPcieGartDiscard);
  access_.pcie_write(kPcieTxGartStartLo, static_cast<uint32_t>(layout_.gtt_start));
  access_.pcie_write(kPcieTxGartEndLo, static_cast<uint32_t>(layout_.gtt_end & ~(kPage - 1)));
  access_.pcie_write(kPcieTxGartStartHi, 0);
  access_.pcie_write(kPcieTxGartEndHi, 0);
  access_.pcie_write(kPcieTxGartBase, static_cast<uint32_t>(table_address_));
  access_.pcie_write(kPcieTxDiscardRdAddrLo, static_cast<uint32_t>(layout_.vram_start));
  access_.pcie_write(kPcieTxDiscardRdAddrHi, 0);
  access_.pcie_write(kPcieTxGartError, 0);
  const uint32_t cntl = access_.pcie_read(kPcieTxGartCntl);
  access_.pcie_write(kPcieTxGartCntl, cntl | kPcieGartEnable | kPcieGartDiscard);
  flush_pcie();
  return Wait::Ok;
}

Wait AmdR300Gart::enable_chipset() {
  const bool rs690 = access_.chip().group() == Group::Rs690;
  (void)access_.mc_update(kAicCtrlScratch, 1u << 1, 1u << 1);
  const uint32_t window = static_cast<uint32_t>(((layout_.gtt_end >> 16) << 16) | ((layout_.gtt_start >> 16) & 0xFFFFu));
  if (rs690) {
    access_.mc_write(kRs690McAgpBase, 0xFFFFFFFFu);
    access_.mc_write(kRs690McAgpBase2, 0);
    access_.mc_write(kRs690McAgpLocation, window);
  } else {
    access_.write(kAgpBase, 0xFFFFFFFFu);
    access_.write(kRs480AgpBase2, 0);
    access_.write(kMcAgpLocation, window);
  }
  access_.clear_bits(kBusCntl, access_.chip().bus_master_disable_bit());
  access_.mc_write(kGartBase, static_cast<uint32_t>(table_address_ & 0xFFFFF000u) | static_cast<uint32_t>(((table_address_ >> 32) & 0xFFu) << 4));
  access_.mc_write(kGartFeatureId, (1u << 18) | (1u << 25) | (1u << 30));
  access_.mc_write(kAgpModeCntl, (1u << 22) | (1u << 24));
  const uint32_t misc = (1u << 12) | (rs690 ? 1u << 14 : 0u);
  (void)access_.mc_update(kMcMiscCntl, misc, misc);
  access_.mc_write(kAgpAddressSpaceSize, 1u | (chipset_gart_size_code(layout_.gtt_size) << 1));
  const Wait wait = flush_chipset();
  flush_timed_out_ = wait != Wait::Ok;
  return wait;
}

Wait AmdR300Gart::enable_rs600() {
  access_.clear_bits(kBusCntl, 1u << 14);
  access_.mc_write(kRs600McPt0Cntl, (6u << 15) | (6u << 21));
  constexpr uint32_t kClient = (1u << 0) | (3u << 8) | (3u << 11) | (1u << 14) | (3u << 15);
  for (uint32_t i = 0; i < kRs600ClientCount; ++i) access_.mc_write(kRs600McPt0ClientControl0 + i, kClient);
  access_.mc_write(kRs600McPt0Context0Cntl, 1u);
  for (uint32_t i = 1; i < 8; ++i) access_.mc_write(kRs600McPt0Context0Cntl + i, 0);
  access_.mc_write(kRs600McPt0Context0FlatBase, static_cast<uint32_t>(table_address_));
  access_.mc_write(kRs600McPt0Context0FlatStart, static_cast<uint32_t>(layout_.gtt_start));
  access_.mc_write(kRs600McPt0Context0FlatEnd, static_cast<uint32_t>(layout_.gtt_end));
  access_.mc_write(kRs600McPt0DefaultReadAddr, 0);
  access_.mc_write(kRs600McPt0SystemApertureLow, static_cast<uint32_t>(layout_.vram_start));
  access_.mc_write(kRs600McPt0SystemApertureHigh, static_cast<uint32_t>(layout_.vram_end));
  (void)access_.mc_update(kRs600McPt0Cntl, 1u, 1u);
  (void)access_.mc_update(kRs600McCntl1, 1u << 26, 1u << 26);
  flush_rs600();
  return Wait::Ok;
}

void AmdR300Gart::disable() {
  switch (kind_) {
    case GartKind::Pci: {
      const uint32_t cntl = access_.read(kAicCntl);
      access_.write(kAicCntl, (cntl & ~kAicTranslateEnable) | kAicDiscardOutside);
      access_.write(kAicLoAddr, 0);
      access_.write(kAicHiAddr, 0);
      break;
    }
    case GartKind::Pcie: {
      access_.pcie_write(kPcieTxGartStartLo, 0);
      access_.pcie_write(kPcieTxGartEndLo, 0);
      access_.pcie_write(kPcieTxGartStartHi, 0);
      access_.pcie_write(kPcieTxGartEndHi, 0);
      const uint32_t cntl = access_.pcie_read(kPcieTxGartCntl);
      access_.pcie_write(kPcieTxGartCntl, (cntl & ~kPcieGartEnable) | kPcieGartDiscard);
      break;
    }
    case GartKind::Chipset:
      (void)access_.mc_update(kAicCtrlScratch, 1u << 1, 1u << 1);
      access_.mc_write(kAgpAddressSpaceSize, 0);
      break;
    case GartKind::Rs600:
      access_.mc_write(kRs600McPt0Cntl, 0);
      (void)access_.mc_update(kRs600McCntl1, 1u << 26, 0);
      break;
    case GartKind::Agp: break;
  }
  enabled_ = false;
}

bool pcie_lanes_code(uint32_t lanes, uint32_t* code) {
  static constexpr uint8_t kLanes[7] = {0, 1, 2, 4, 8, 12, 16};
  for (uint32_t i = 0; i < 7; ++i) {
    if (kLanes[i] == lanes) {
      *code = i;
      return true;
    }
  }
  return false;
}

uint32_t pcie_lanes_from_code(uint32_t code) {
  static constexpr uint8_t kLanes[8] = {0, 1, 2, 4, 8, 12, 16, 0};
  return kLanes[code & 7u];
}

uint32_t pcie_current_lanes(AmdR300Access& access) { return pcie_lanes_from_code((access.pcie_read(kPcieLcLinkWidthCntl) >> 4) & 7u); }

bool pcie_set_lanes(AmdR300Access& access, uint32_t lanes, Wait* wait) {
  *wait = Wait::Ok;
  uint32_t code = 0;
  if (access.chip().bus_type() != BusType::Pcie || access.chip().igp()) [[unlikely]] return false;
  if (!pcie_lanes_code(lanes, &code)) [[unlikely]] return false;
  uint32_t value = access.pcie_read(kPcieLcLinkWidthCntl);
  value = (value & ~(7u | (7u << 8))) | code;
  access.pcie_write(kPcieLcLinkWidthCntl, value);
  access.pcie_write(kPcieLcLinkWidthCntl, value | (1u << 8));
  *wait = access.poll([&] { return access.pcie_read(kPcieLcLinkWidthCntl) != 0xFFFFFFFFu; });
  return *wait == Wait::Ok;
}

}  // namespace hardware::amd_r300
