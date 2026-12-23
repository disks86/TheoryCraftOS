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

// The GART forms of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 9.3-9.5): the PCI GART (AIC), the PCIE GART, the chipset
// GART of RS400/RS480/RS690/RS740 and the RS600 page tables; entry encoding, table writes, TLB flush, enable and disable; and the PCIE
// link-width change of 9.4. It is the hardware half of RadeonKmsCore's AmdRadeonGart, which keeps the shadow and the bind/unbind
// bookkeeping.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace gart_reg {
inline constexpr uint32_t kBusCntl = 0x0030;
inline constexpr uint32_t kMcAgpLocation = 0x014C, kRs480AgpBase2 = 0x0164, kAgpBase = 0x0170;
inline constexpr uint32_t kAicCntl = 0x01D0, kAicPtBase = 0x01D8, kAicLoAddr = 0x01DC, kAicHiAddr = 0x01E0;
inline constexpr uint32_t kAicTranslateEnable = 1u << 0, kAicDiscardOutside = 1u << 1;
// PCIE indirect.
inline constexpr uint32_t kPcieTxGartCntl = 0x10, kPcieTxDiscardRdAddrLo = 0x11, kPcieTxDiscardRdAddrHi = 0x12, kPcieTxGartBase = 0x13;
inline constexpr uint32_t kPcieTxGartStartLo = 0x14, kPcieTxGartStartHi = 0x15, kPcieTxGartEndLo = 0x16, kPcieTxGartEndHi = 0x17;
inline constexpr uint32_t kPcieTxGartError = 0x18, kPcieLcLinkWidthCntl = 0xA2;
inline constexpr uint32_t kPcieGartEnable = 1u << 0, kPcieGartDiscard = 3u << 1, kPcieGartInvalidateTlb = 1u << 8;
// Chipset MC (RS400/RS480/RS690/RS740).
inline constexpr uint32_t kMcMiscCntl = 0x18, kGartFeatureId = 0x2B, kGartBase = 0x2C, kGartCacheCntrl = 0x2E;
inline constexpr uint32_t kAgpAddressSpaceSize = 0x38, kAgpModeCntl = 0x39, kAicCtrlScratch = 0x3A;
inline constexpr uint32_t kRs690McAgpLocation = 0x101, kRs690McAgpBase = 0x102, kRs690McAgpBase2 = 0x103;
// RS600 MC.
inline constexpr uint32_t kRs600McCntl1 = 0x009, kRs600McPt0Cntl = 0x100, kRs600McPt0Context0Cntl = 0x102;
inline constexpr uint32_t kRs600McPt0SystemApertureLow = 0x112, kRs600McPt0SystemApertureHigh = 0x114;
inline constexpr uint32_t kRs600McPt0DefaultReadAddr = 0x11C, kRs600McPt0Context0FlatBase = 0x12C;
inline constexpr uint32_t kRs600McPt0Context0FlatStart = 0x13C, kRs600McPt0Context0FlatEnd = 0x14C;
inline constexpr uint32_t kRs600McPt0ClientControl0 = 0x16C, kRs600ClientCount = 19;
}  // namespace gart_reg

// Bytes of one table entry and of the whole table for `gtt_size` (9.3-9.5). Agp: no table.
uint32_t gart_entry_bytes(GartKind kind);
uint64_t gart_table_bytes(GartKind kind, uint64_t gtt_size);
// Whether the table lives in video memory (PCIE, RS600) or in system memory (PCI, chipset).
constexpr bool gart_table_in_vram(GartKind kind) { return kind == GartKind::Pcie || kind == GartKind::Rs600; }

class AmdR300Gart final : public amd_radeon::IAmdRadeonGartHardware {
 public:
  // `table` is the CPU view of the table (DMA memory or the VRAM mapping), at least gart_table_bytes(kind, layout.gtt_size) long and
  // aligned to its entry size; `table_address` its bus address (PCI, chipset) or GPU address (PCIE, RS600).
  AmdR300Gart(AmdR300Access& access, GartKind kind, ByteView table, uint64_t table_address, const AddressLayout& layout);

  GartKind kind() const { return kind_; }
  bool valid() const { return valid_; }
  uint32_t entry_count() const { return entries_; }

  // amd_radeon::IAmdRadeonGartHardware.
  uint64_t encode(uint64_t address, uint32_t flags) override;
  void write_entry(uint32_t index, uint64_t entry) override;
  void flush_tlb() override;
  // The last TLB flush that expired (chipset GART); cleared by the next good one.
  bool flush_timed_out() const { return flush_timed_out_; }

  [[nodiscard]] Wait enable();
  void disable();
  bool enabled() const { return enabled_; }
  // The entry as stored (tests, resume checks); 0 outside the table.
  uint64_t read_entry(uint32_t index) const;

 private:
  void flush_pcie();
  [[nodiscard]] Wait flush_chipset();
  void flush_rs600();
  [[nodiscard]] Wait enable_pci();
  [[nodiscard]] Wait enable_pcie();
  [[nodiscard]] Wait enable_chipset();
  [[nodiscard]] Wait enable_rs600();

  AmdR300Access& access_;
  GartKind kind_;
  ByteView table_;
  uint64_t table_address_;
  AddressLayout layout_;
  uint32_t entries_ = 0;
  bool valid_ = false;
  bool enabled_ = false;
  bool flush_timed_out_ = false;
};

// 9.4: PCIE link width. Lanes 0, 1, 2, 4, 8, 12 or 16 to the width code (false for any other count).
[[nodiscard]] bool pcie_lanes_code(uint32_t lanes, uint32_t* code);
uint32_t pcie_lanes_from_code(uint32_t code);
// The current width (bits 6:4) in lanes.
uint32_t pcie_current_lanes(AmdR300Access& access);
// Requests `lanes` and reconfigures now; waits while the register reads all ones. False on a chip that is not run as PCIE, for a
// bad lane count, or when the link never came back (Wait::Timeout through `wait`).
[[nodiscard]] bool pcie_set_lanes(AmdR300Access& access, uint32_t lanes, Wait* wait);

}  // namespace hardware::amd_r300
