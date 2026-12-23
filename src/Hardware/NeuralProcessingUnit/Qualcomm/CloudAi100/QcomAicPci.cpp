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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicPci.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"

namespace hardware::qcom_aic {

const char* pci_status_name(PciStatus status) {
  switch (status) {
    case PciStatus::Ok:
      return "ok";
    case PciStatus::Absent:
      return "no PCI function";
    case PciStatus::WrongBars:
      return "memory BARs do not match the family";
    case PciStatus::BarUnassigned:
      return "BAR not assigned";
    case PciStatus::BarTooSmall:
      return "BAR too small";
  }
  return "?";
}

void QcomAicPci::size_bars(uint32_t command) {
  // Decoding off while a BAR holds all-ones, so that the sizing value never decodes an address (the status half of the dword is written as 0: its
  // bits are write-one-to-clear, and 0 leaves them alone).
  bus_.write32(address_, kPciCommand, command & 0xffffu & ~(kPciCommandIo | kPciCommandMemory));
  for (uint8_t i = 0; i < 6; ++i) {
    PciBar& bar = bars_[i];
    bar = PciBar{};
    const uint16_t offset = static_cast<uint16_t>(kPciBar0 + 4 * i);
    const uint32_t low = bus_.read32(address_, offset);
    if ((low & 1u) != 0) continue;   // I/O BAR
    const bool is64 = ((low >> 1) & 3u) == 2u && i < 5;
    const uint32_t high = is64 ? bus_.read32(address_, static_cast<uint16_t>(offset + 4)) : 0;
    bus_.write32(address_, offset, 0xffffffffu);
    if (is64) bus_.write32(address_, static_cast<uint16_t>(offset + 4), 0xffffffffu);
    const uint32_t low_mask = bus_.read32(address_, offset);
    const uint32_t high_mask = is64 ? bus_.read32(address_, static_cast<uint16_t>(offset + 4)) : 0xffffffffu;
    bus_.write32(address_, offset, low);
    if (is64) bus_.write32(address_, static_cast<uint16_t>(offset + 4), high);
    const uint64_t mask = (uint64_t{high_mask} << 32) | (low_mask & ~uint32_t{0xf});
    const uint64_t size = (low_mask & ~uint32_t{0xf}) == 0 && (!is64 || high_mask == 0) ? 0 : ~mask + 1;
    bar.is64 = is64;
    bar.base = (uint64_t{high} << 32) | (low & ~uint32_t{0xf});
    bar.size = is64 ? size : size & 0xffffffffu;
    bar.memory = bar.size != 0;
    if (is64) ++i;   // the upper half
  }
  bus_.write32(address_, kPciCommand, command & 0xffffu);
}

PciStatus QcomAicPci::probe(const FamilyConfig& config) {
  mask_ = 0;
  mhi_base_ = dbc_base_ = 0;
  const uint32_t id = bus_.read32(address_, 0);
  if (id == 0xffffffffu || (id & 0xffffu) != kVendorQualcomm) [[unlikely]] return PciStatus::Absent;
  const uint32_t command = bus_.read32(address_, kPciCommand);
  if (command == 0xffffffffu) [[unlikely]] return PciStatus::Absent;
  size_bars(command);
  for (uint8_t i = 0; i < 6; ++i) mask_ |= static_cast<uint8_t>(bars_[i].memory ? 1u << i : 0u);
  if (mask_ != config.bar_mask) [[unlikely]] return PciStatus::WrongBars;
  const PciBar& mhi = bars_[config.mhi_bar];
  const PciBar& dbc = bars_[config.dbc_bar];
  if (mhi.base == 0 || dbc.base == 0) [[unlikely]] return PciStatus::BarUnassigned;
  if (mhi.size < kMhiBarMinimum || dbc.size < kDbcBarMinimum) [[unlikely]] return PciStatus::BarTooSmall;
  mhi_base_ = mhi.base;
  dbc_base_ = dbc.base;
  return PciStatus::Ok;
}

void QcomAicPci::enable() {
  if (enabled_) return;
  const uint32_t command = bus_.read32(address_, kPciCommand) & 0xffffu;
  bus_.write32(address_, kPciCommand, command | kPciCommandMemory | kPciCommandBusMaster);
  claim_device_dma(address_);
  enabled_ = true;
}

void QcomAicPci::disable() {
  if (!enabled_) return;
  const uint32_t command = bus_.read32(address_, kPciCommand) & 0xffffu;
  bus_.write32(address_, kPciCommand, command & ~(kPciCommandMemory | kPciCommandBusMaster));
  release_device_dma(address_);
  enabled_ = false;
}

}  // namespace hardware::qcom_aic
