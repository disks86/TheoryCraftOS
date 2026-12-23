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

// Host tests only: the PCI side of a VMware SVGA function for the registration tests. FakeSvgaPci is a bus with one function (15AD:0405 or 0406), its
// configuration space (command register, BARs, an MSI capability at 0x50 and optionally MSI-X at 0x60 with its table in BAR 3), FakeSvgaMemory is
// the register mapper over the device model's VRAM and FIFO words and the MSI-X table, and it lends the model as the BAR0 register window
// (IRegisterSpaceSource: the SVGA3 MMIO base, or the SVGA II I/O port base, which the unit asks for first).
#pragma once
#include <stdint.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace vmwsvgatest {

constexpr uint64_t kSvga3RegisterBase = 0xFE000000ull;
constexpr uint32_t kSvga2PortBase = 0x1070;
constexpr uint64_t kVramBase = 0xE8000000ull;
constexpr uint64_t kFifoBase = 0xFE800000ull;
constexpr uint64_t kMsixBase = 0xFEC00000ull;
constexpr uint16_t kMsiCap = 0x50, kMsixCap = 0x60;

class FakeSvgaPci final : public hardware::IPciBus {
 public:
  FakeSvgaPci(Personality personality, bool msix = false) : personality_(personality) {
    info.address = {0, 15, 0};
    info.vendor_id = 0x15AD;
    info.device_id = personality == Personality::Svga3 ? 0x0406 : 0x0405;
    info.class_code = 0x03;
    info.subclass = 0x00;
    info.prog_if = 0;
    config[0] = 0x15ADu | (uint32_t{info.device_id} << 16);
    config[1] = 0x00100000u;   // status: capability list; command 0
    config[0x34 / 4] = kMsiCap;
    // MSI: 64-bit capable, next = MSI-X (or none).
    config[kMsiCap / 4] = 0x05u | (uint32_t{msix ? kMsixCap : 0u} << 8) | (0x0080u << 16);
    if (msix) {
      config[kMsixCap / 4] = 0x11u | (uint32_t{3} << 16);   // 4 entries
      config[kMsixCap / 4 + 1] = 3;                            // table in BAR 3 at offset 0
    }
    if (personality == Personality::Svga3) {
      bars[0] = kSvga3RegisterBase;
      bars[2] = kVramBase;
      config[0x10 / 4] = static_cast<uint32_t>(kSvga3RegisterBase);
    } else {
      config[0x10 / 4] = kSvga2PortBase | 1u;   // I/O
      bars[1] = kVramBase;
      bars[2] = kFifoBase;
    }
    if (msix) bars[3] = kMsixBase;
  }
  const char* name() const override { return "fake-svga-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    return offset / 4 < 64 ? config[offset / 4] : 0xFFFFFFFFu;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    writes.push_back({offset, value});
    if (offset / 4 >= 64) return;
    if (offset == 0x04) {
      config[1] = (config[1] & 0xFFFF0000u) | (value & 0xFFFFu);
      return;
    }
    if (offset == kMsiCap) {   // only the enable bit of message control is writable
      config[offset / 4] = (config[offset / 4] & ~(1u << 16)) | (value & (1u << 16));
      return;
    }
    if (offset == kMsixCap) {
      config[offset / 4] = (config[offset / 4] & 0x3FFFFFFFu) | (value & 0xC0000000u);
      return;
    }
    config[offset / 4] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override { return index < 6 ? bars[index] : 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    uint16_t at = static_cast<uint16_t>(config[0x34 / 4] & 0xFC);
    for (int hops = 0; at != 0 && hops < 48; ++hops) {
      const uint32_t header = config[at / 4];
      if ((header & 0xFF) == id) return at;
      at = static_cast<uint16_t>((header >> 8) & 0xFC);
    }
    return 0;
  }

  uint32_t command() const { return read32({}, 0x04) & 0xFFFF; }
  bool msi_enabled() const { return (read32({}, kMsiCap) >> 16) & 1u; }
  bool msix_enabled() const { return (read32({}, kMsixCap) >> 31) & 1u; }

  hardware::PciDeviceInfo info{};
  mutable uint32_t config[64] = {};
  uint64_t bars[6] = {};
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;

 private:
  Personality personality_;
  mutable std::mutex mutex_;
};

// The register mapper and register-window source over the model.
class FakeSvgaMemory final : public hardware::IRegisterMapper, public hardware::driver::IRegisterSpaceSource {
 public:
  explicit FakeSvgaMemory(FakeVmwSvgaDevice& device) : device_(device), msix_table_(64, 0) {}
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    ++maps;
    if (refuse_vram && physical == kVramBase) return false;
    if (refuse_fifo && physical == kFifoBase) return false;
    if (physical == kVramBase && length <= device_.vram.size()) {
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(device_.vram.data()), length);
      return true;
    }
    if (physical == kFifoBase && length <= device_.length_fifo()) {
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(device_.fifo_words()), length);
      return true;
    }
    if (physical == kMsixBase && length <= msix_table_.size() * 4) {
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(msix_table_.data()), length);
      return true;
    }
    return false;
  }
  bool map_cached(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    ++cached_maps;
    if (physical != kFifoBase) return false;
    return map_registers(physical, length, region);
  }
  bool combine_writes(uint64_t, uint64_t) override {
    ++combines;
    return true;
  }
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (refuse_registers) return nullptr;
    if ((physical == kSvga3RegisterBase || physical == kSvga2PortBase) && bytes <= 4096) return &device_;
    return nullptr;
  }
  uint32_t msix_word(uint32_t index) const { return msix_table_.at(index); }

  bool refuse_vram = false, refuse_fifo = false, refuse_registers = false;
  int maps = 0, cached_maps = 0, combines = 0;

 private:
  FakeVmwSvgaDevice& device_;
  std::vector<uint32_t> msix_table_;
};

}  // namespace vmwsvgatest
