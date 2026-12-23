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

// A Fermi board for the registry tests, written from docs/Hardware/Nvidia/NVC0Fermi.md: the PCI function (configuration space with the
// command register, the three memory BARs of 4.1 that keep the bits their size leaves writable, a PCI Express capability) and BAR0 as a
// register model in the state a POSTed board is in (BOOT0 of the chip, BOOT1 little-endian, 0x02240c bit 1, the straps with a 27 MHz
// crystal, the partitions and their sizes of 9.6, the calibration fuse of 15.6 behind the fuse gate of 5.2, the temperature, the clock
// selects of 15.2). The BAR0 window is lent through IRegisterSpaceSource, so the unit runs through DriverHost exactly as on the machine.
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "RegisterModel.hpp"

namespace nvfermitest {

constexpr uint64_t kBar0Base = 0xf6000000, kBar0Bytes = 16u << 20;
constexpr uint64_t kBar1Base = 0xe0000000, kBar1Bytes = 256u << 20;
constexpr uint64_t kBar2Base = 0xf0000000, kBar2Bytes = 32u << 20;
constexpr uint16_t kPcieCapability = 0x68;

class FakeFermiPci final : public hardware::IPciBus {
 public:
  FakeFermiPci(uint16_t device_id) : device_id_(device_id) {
    config_[0] = 0x10deu | uint32_t{device_id} << 16;
    config_[1] = 0x00100000;   // status: capability list; command 0 (the unit turns memory decoding on)
    config_[2] = 0x03000000;   // VGA controller
    set_bar(4, kBar0Base, kBar0Bytes, false, false);
    set_bar(5, kBar1Base, kBar1Bytes, true, true);
    set_bar(7, kBar2Base, kBar2Bytes, true, true);
  }
  const char* name() const override { return "fake fermi pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info();
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override { return dead ? 0xffffffffu : config_[(offset / 4) & 63]; }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    const uint32_t i = (offset / 4) & 63;
    if (i >= 4 && i < 10) {
      config_[i] = (value & masks_[i]) | types_[i];
    } else if (i == 1) {
      config_[1] = (config_[1] & 0xffff0000u) | (value & 0xffffu);
    }
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override { return id == 0x10 && pcie ? kPcieCapability : 0; }

  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo d{};
    d.address = {1, 0, 0};
    d.vendor_id = 0x10de;
    d.device_id = device_id_;
    d.class_code = 0x03;
    d.subclass = 0x00;
    return d;
  }
  uint32_t command() const { return config_[1] & 0xffffu; }
  void set_command(uint32_t value) { config_[1] = (config_[1] & 0xffff0000u) | value; }
  void set_bar_raw(uint32_t slot, uint32_t value, uint32_t mask) {
    config_[slot] = value;
    masks_[slot] = mask;
  }

  bool dead = false;
  bool pcie = true;

 private:
  void set_bar(uint32_t slot, uint64_t base, uint64_t bytes, bool is64, bool prefetch) {
    const uint32_t type = (is64 ? 4u : 0u) | (prefetch ? 8u : 0u);
    config_[slot] = static_cast<uint32_t>(base) | type;
    masks_[slot] = ~static_cast<uint32_t>(bytes - 1) & ~0xfu;
    types_[slot] = type;
    if (is64) {
      config_[slot + 1] = static_cast<uint32_t>(base >> 32);
      masks_[slot + 1] = static_cast<uint32_t>(~(bytes - 1) >> 32);
    }
  }
  uint16_t device_id_;
  mutable uint32_t config_[64] = {};
  uint32_t masks_[64] = {};
  uint32_t types_[64] = {};
};

// Lends BAR0 to the unit at its physical address.
class FakeFermiSpaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  explicit FakeFermiSpaces(drivertest::RegisterModel& bar0) : bar0_(bar0) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    return physical == kBar0Base && bytes <= kBar0Bytes ? &bar0_ : nullptr;
  }
  uint32_t opens = 0;

 private:
  drivertest::RegisterModel& bar0_;
};

struct FakeFermiBoard {
  // `chipset`/`revision` go into BOOT0; `device_id` is the PCI function's.
  FakeFermiBoard(uint16_t chipset, uint16_t device_id) : pci(device_id), bar0("bar0", kBar0Bytes), spaces(bar0) {
    bar0.poke(0x000000, uint32_t{chipset} << 20 | 0xa1);
    bar0.poke(0x02240c, 0x2);            // POSTed (7.2)
    // The VGA CRTC index and data ports in PRMCIO (byte-wide), which the POST test reads.
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x101000, 0x00400000);     // 27 MHz crystal (1.3)
    // 9.6: four partitions of 256 MiB.
    bar0.poke(0x022438, 4);
    for (uint32_t p = 0; p < 4; ++p) bar0.poke(0x11020c + p * 0x1000, 256);
    // 15.6: the calibration fuse (fuse word 0x1a8 at 0x0212a8) and the sensor.
    bar0.poke(0x0212a8, 1);
    bar0.poke(0x020400, 48);
    // 15.2: the GPC domain on its PLL at 27000 * 50 / 2 = 675 MHz, no final divider.
    bar0.poke(0x137100, 1);
    bar0.poke(0x137000, 0x00020001);
    bar0.poke(0x137004, 2 << 16 | 50 << 8 | 1);
  }
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces;
    s.time = &time;
    s.pci = &pci;
    return s;
  }

  FakeFermiPci pci;
  drivertest::RegisterModel bar0;
  FakeFermiSpaces spaces;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
};

}  // namespace nvfermitest
