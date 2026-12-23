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

// A PCI bus with one Cloud AI 100 function for the QcomAic tests, written from the PCI configuration-space rules and docs/Hardware/Qualcomm/CloudAi100.md
// 4.1: 64-bit memory BARs of the sizes of the family (AIC100: BAR0 4 KiB, BAR2 2 MiB, BAR4 64 KiB; AIC200 adds BAR1) that answer the all-ones sizing
// write with their size mask, a command register, and a log of every 32-bit write. While a BAR holds the sizing value with memory decoding on, the model
// counts a violation (a driver must switch decoding off first). A function that is not present reads all-ones.
//
// Assumptions of this model: BAR0 and BAR1 of the AIC200 are 32-bit BARs (both are present, so neither can be a 64-bit pair), BAR1 of 4 KiB holding the MHI registers (the document gives no size: only that it holds them);
// BAR4's size is the document's "about 64 KiB".
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"

namespace drivertest {

class FakeQcomAicPci final : public hardware::IPciBus {
 public:
  struct Write32 {
    uint16_t offset;
    uint32_t value;
  };

  hardware::PciDeviceInfo info{};
  mutable uint8_t config[256] = {};   // (the interface's writes are const; the model's state changes)
  uint64_t bar_size[6] = {};
  bool present = true;
  mutable std::vector<Write32> log;
  mutable std::vector<std::string> violations;

  // A function at 03:00.0 with the family's BARs, assigned at `base` upward (each BAR at its own size-aligned address).
  FakeQcomAicPci(uint16_t device_id, uint64_t base = 0x40'0000'0000ull) {
    info = {{3, 0, 0}, 0x17cb, device_id, 0x12, 0x00, 0x00};
    set32(0, 0x17cbu | (uint32_t{device_id} << 16));
    set32(8, 0x12000000u);
    const bool aic200 = device_id == 0xa110 || device_id == 0xa111;
    uint64_t next = base;
    if (aic200) {
      add_bar(0, 64u << 10, next, false);   // BAR0 and BAR1 are both present, so both are 32-bit BARs here; MHI is BAR1
      add_bar(1, 4096, next, false);
    } else {
      add_bar(0, 4096, next);
    }
    add_bar(2, 2u << 20, next);
    add_bar(4, 64u << 10, next);
  }
  // A memory BAR at `index`: 64-bit (taking index + 1) unless `wide` is false.
  void add_bar(uint8_t index, uint64_t size, uint64_t& next, bool wide = true) {
    next = (next + size - 1) & ~(size - 1);
    bar_size[index] = size;
    set32(static_cast<uint16_t>(0x10 + 4 * index), static_cast<uint32_t>(next) | (wide ? 4u : 0u));
    if (wide) set32(static_cast<uint16_t>(0x14 + 4 * index), static_cast<uint32_t>(next >> 32));
    next += size;
  }
  void remove_bar(uint8_t index) {
    bar_size[index] = 0;
    set32(static_cast<uint16_t>(0x10 + 4 * index), 0);
  }
  void set32(uint16_t offset, uint32_t value) const { memcpy(config + offset, &value, 4); }
  uint32_t get32(uint16_t offset) const {
    uint32_t value = 0;
    memcpy(&value, config + offset, 4);
    return value;
  }
  uint64_t bar_base(uint8_t index) const {
    const uint32_t low = get32(static_cast<uint16_t>(0x10 + 4 * index));
    uint64_t base = low & ~uint32_t{0xf};
    if ((low & 6u) == 4u) base |= uint64_t{get32(static_cast<uint16_t>(0x14 + 4 * index))} << 32;
    return base;
  }
  uint32_t command() const { return get32(4) & 0xffffu; }

  // --- IBus / IPciBus
  const char* name() const override { return "fake-qcom-aic-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    if (!present || !same(a) || offset > 252 || (offset & 3)) return 0xFFFFFFFFu;
    return get32(offset);
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    log.push_back({offset, value});
    if (!present || !same(a) || offset > 252 || (offset & 3)) return;
    if (offset == 4) {
      set32(4, (get32(4) & 0xffff0000u) | (value & 0xffffu));
      return;
    }
    if (offset >= 0x10 && offset < 0x28) {
      const uint32_t index = (offset - 0x10) / 4;
      const bool high = index > 0 && bar_size[index - 1] != 0 && (get32(static_cast<uint16_t>(offset - 4)) & 6u) == 4u;
      if (value == 0xffffffffu && (command() & 2u)) violations.push_back("BAR " + std::to_string(index) + " sized with memory decoding on");
      if (high) {
        const uint64_t mask = ~(bar_size[index - 1] - 1);
        set32(offset, value & static_cast<uint32_t>(mask >> 32));
        return;
      }
      const uint32_t old = get32(offset);
      const uint64_t size = bar_size[index];
      const uint32_t mask = size == 0 ? 0 : static_cast<uint32_t>(~(size - 1));
      set32(offset, (value & mask & ~0xFu) | (size ? (old & 0xFu) : 0u));
      return;
    }
    set32(offset, value);
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    if (!same(a) || index > 5) return 0;
    return bar_base(index);
  }
  uint16_t find_capability(hardware::PciAddress a, uint8_t id) const override {
    if (!present || !same(a)) return 0;
    if (id == 0x05 && has_msi) return kMsiCapability;
    if (id == 0x01 && has_pm) return kPmCapability;
    return 0;
  }
  // An MSI capability (64-bit, 32 vectors capable: 4.2) and a power-management capability, both off unless a test turns them on.
  void add_capabilities(bool msi, bool pm) {
    has_msi = msi;
    has_pm = pm;
    set32(kMsiCapability, 0x05u | ((uint32_t{(5u << 1) | (1u << 7)}) << 16));
    set32(kPmCapability, 0x01u | (uint32_t{kMsiCapability} << 8) | (0x0003u << 16));
    set32(kPmCapability + 4, 0);
  }
  uint32_t msi_control() const { return get32(kMsiCapability) >> 16; }
  uint64_t msi_address() const { return get32(kMsiCapability + 4) | (uint64_t{get32(kMsiCapability + 8)} << 32); }
  uint32_t msi_data() const { return get32(kMsiCapability + 12) & 0xffffu; }
  uint32_t power_state() const { return get32(kPmCapability + 4) & 3u; }
  static constexpr uint16_t kMsiCapability = 0x50, kPmCapability = 0x40;
  bool has_msi = false, has_pm = false;

 private:
  bool same(hardware::PciAddress a) const { return a.bus == info.address.bus && a.device == info.address.device && a.function == info.address.function; }
};

// Records the DMA ownership calls (claim_device_dma / release_device_dma) while it is installed.
class FakeQcomAicDmaOwnership final : public hardware::IDmaOwnership {
 public:
  FakeQcomAicDmaOwnership() { __atomic_store_n(&hardware::g_dma_ownership, this, __ATOMIC_RELEASE); }
  ~FakeQcomAicDmaOwnership() { __atomic_store_n(&hardware::g_dma_ownership, static_cast<hardware::IDmaOwnership*>(nullptr), __ATOMIC_RELEASE); }
  void claim(hardware::PciAddress) override { ++claims; }
  void release(hardware::PciAddress) override { ++releases; }
  int claims = 0, releases = 0;
};

}  // namespace drivertest
