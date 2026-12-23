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

// The PCI side of the card (docs/Hardware/Qualcomm/CloudAi100.md 4.1, 7.1 steps 1-2): its memory BARs, decoded and sized from configuration space,
// checked against the family's BAR mask; memory decoding and bus mastering; and the DMA ownership of the function (docs/Iommu.md), which the driver
// claims before it gives the device its first address and releases when it lets go.
//
// The card can reach any 64-bit address and has no segment limit, so every DMA buffer may come from DmaZone::Anywhere.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"

namespace hardware::qcom_aic {

inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint32_t kPciCommandIo = 1u << 0, kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
inline constexpr uint16_t kPciBar0 = 0x10;
inline constexpr uint64_t kMhiBarMinimum = 4096;                          // the MHI block (5.1)
inline constexpr uint64_t kDbcWindowBase = 0x20000, kDbcWindowStride = 0x1000;
inline constexpr uint32_t kDbcCount = 16;
inline constexpr uint64_t kDbcBarMinimum = kDbcWindowBase + kDbcCount * kDbcWindowStride;   // the 16 DBC windows (5.5)

enum class PciStatus : uint8_t {
  Ok,
  Absent,          // configuration space reads all-ones: no function there (or the link is down)
  WrongBars,       // the memory-BAR mask is not the family's (4.1): refuse the device
  BarUnassigned,   // a BAR the driver needs has no address
  BarTooSmall,     // the MHI or DBC BAR cannot hold the registers
};
const char* pci_status_name(PciStatus status);

struct PciBar {
  bool memory = false;   // a memory BAR that is implemented (its size is not 0)
  bool is64 = false;
  uint64_t base = 0;
  uint64_t size = 0;
};

class QcomAicPci {
 public:
  QcomAicPci(const IPciBus& bus, PciAddress address) : bus_(bus), address_(address) {}
  QcomAicPci(const QcomAicPci&) = delete;
  QcomAicPci& operator=(const QcomAicPci&) = delete;
  ~QcomAicPci() { disable(); }

  // Decodes and sizes BARs 0-5 and checks them for the family (4.1, 7.1 step 2). Sizing switches the function's decoding off for the moment it
  // writes all-ones into a BAR (PCI rules), and puts every BAR and the command register back as they were.
  [[nodiscard]] PciStatus probe(const FamilyConfig& config);
  // The memory BARs found (bit i: BAR i is a memory BAR; the upper half of a 64-bit BAR is not a BAR of its own).
  uint8_t memory_bar_mask() const { return mask_; }
  const PciBar& bar(uint8_t index) const { return bars_[index < 6 ? index : 0]; }
  uint64_t mhi_base() const { return mhi_base_; }
  uint64_t dbc_base() const { return dbc_base_; }

  // Memory decoding and bus mastering on (7.1 step 2), and the function's DMA claimed. disable() undoes both; safe when not enabled.
  void enable();
  void disable();
  bool enabled() const { return enabled_; }

  const IPciBus& bus() const { return bus_; }
  PciAddress address() const { return address_; }

 private:
  void size_bars(uint32_t command);

  const IPciBus& bus_;
  PciAddress address_;
  PciBar bars_[6];
  uint8_t mask_ = 0;
  uint64_t mhi_base_ = 0, dbc_base_ = 0;
  bool enabled_ = false;
};

}  // namespace hardware::qcom_aic
