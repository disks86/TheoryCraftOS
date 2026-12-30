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

// A whole Kepler board for the tests that drive the unit through the registry (DriverArchitecture.md 3.14): the PCI function, BAR0 as
// a register model lent through IRegisterSpaceSource, the PRAMIN window and the BAR1/BAR2 apertures handed out through IRegisterMapper
// over the VRAM model, FECS/GPCCS with NVIDIA's firmware, and interrupt lines. Written from docs/Hardware/Nvidia/NVE0Kepler.md
// sections 4, 5.1 and 7, independently of the unit's code.
//
// The PCI function (section 4): vendor 0x10de, class 0x03, BAR0 32-bit 16 MiB, BAR1 64-bit prefetchable (registers 1-2), BAR2 64-bit
// prefetchable (registers 3-4, "BAR3" in the PCI numbering), an I/O BAR at 5, the subsystem dword at 0x2c. A BAR register keeps only
// the bits its size allows; the command register keeps what is written (status bits read as zero).
//
// On request the board also carries the three video falcons (MSVLD 0x084000, MSPDEC 0x085000, MSPPP 0x086000, FakeNvKeplerFalcon.hpp)
// with NVIDIA's (stand-in) video firmware files of 8.1, and a VRAM size other than 128 MiB (64 MiB per FBPA by default, 0x11020c).
#pragma once
#include <stdint.h>
#include <optional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"

namespace nvktest {

inline constexpr uint64_t kBoardMiB = 0x100000;
inline constexpr uint64_t kBar0Physical = 0xf0000000ull;
inline constexpr uint64_t kBar1Physical = 0xe0000000ull;
inline constexpr uint64_t kBar2Physical = 0xee000000ull;
inline constexpr uint64_t kBoardBar1Bytes = 64 * kBoardMiB;
inline constexpr uint64_t kBoardBar2Bytes = 16 * kBoardMiB;
inline constexpr uint32_t kBoardPmcBefore = 0x0000110f;   // what the firmware left in PMC_ENABLE

class FakeNvKeplerPci final : public hardware::IPciBus {
 public:
  explicit FakeNvKeplerPci(uint16_t device_id) {
    config_[0] = (uint32_t{device_id} << 16) | 0x10de;
    config_[2] = 0x030000a1;
    config_[11] = 0x84f01043;   // subsystem: ASUS (0x1043), 0x84f0
    bars_[0] = {kBar0Physical, 16 * kBoardMiB, 0x0};
    bars_[1] = {kBar1Physical, kBoardBar1Bytes, 0xc};   // 64-bit prefetchable: also register 2
    bars_[3] = {kBar2Physical, kBoardBar2Bytes, 0xc};   // 64-bit prefetchable: also register 4
    for (int i = 0; i < 6; ++i) reg_[i] = initial(i);
    reg_[5] = 0x0000e001;   // an I/O BAR
  }

  bool dead = false;
  bool decode_stuck_off = false;   // the command register drops the memory bit

  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo d{};
    d.address = {2, 0, 0};
    d.vendor_id = static_cast<uint16_t>(config_[0]);
    d.device_id = static_cast<uint16_t>(config_[0] >> 16);
    d.class_code = 0x03;
    return d;
  }
  uint16_t command() const { return static_cast<uint16_t>(config_[1]); }
  void set_command(uint16_t value) { config_[1] = value; }
  void set_vendor(uint16_t vendor) { config_[0] = (config_[0] & 0xffff0000u) | vendor; }
  void remove_bar(int index) {
    bars_[index] = Bar{};
    reg_[index] = 0;
    if (index < 5) reg_[index + 1] = 0;
  }
  void unassign_bar(int index) {
    reg_[index] = bars_[index].type;
    if ((bars_[index].type & 0x6) == 0x4) reg_[index + 1] = 0;
  }
  void shrink_bar0() { bars_[0].bytes = 8 * kBoardMiB; }
  // Decoding-off rule: every BAR sizing write must happen with the memory bit clear.
  mutable uint32_t sizing_with_decode_on = 0;

  const char* name() const override { return "fake-nvkepler-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info();
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    if (dead) return 0xffffffffu;
    if (offset >= 0x10 && offset < 0x28) return reg_[(offset - 0x10) / 4];
    if (offset == 0x04) return config_[1] & 0xffff;
    return offset / 4 < 64 ? config_[offset / 4] : 0;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    if (dead) return;
    if (offset == 0x04) {
      uint32_t command = value & 0xffff;
      if (decode_stuck_off) command &= ~0x2u;
      config_[1] = command;
      return;
    }
    if (offset >= 0x10 && offset < 0x28) {
      const int index = (offset - 0x10) / 4;
      if (value == 0xffffffffu && (config_[1] & 0x2) != 0) ++sizing_with_decode_on;
      reg_[index] = written(index, value);
      return;
    }
    if (offset / 4 < 64) config_[offset / 4] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    return index < 6 && bars_[index].bytes != 0 ? bars_[index].base : 0;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

 private:
  struct Bar {
    uint64_t base = 0, bytes = 0;
    uint32_t type = 0;
  };
  // Register `index` as the firmware left it.
  uint32_t initial(int index) const {
    if (bars_[index].bytes != 0) return static_cast<uint32_t>(bars_[index].base) | bars_[index].type;
    if (index > 0 && (bars_[index - 1].type & 0x6) == 0x4 && bars_[index - 1].bytes != 0) return static_cast<uint32_t>(bars_[index - 1].base >> 32);
    return 0;
  }
  // What a write leaves: the address bits the size allows, the type bits fixed.
  uint32_t written(int index, uint32_t value) const {
    if (bars_[index].bytes != 0) {
      const uint64_t mask = ~(bars_[index].bytes - 1);
      return (value & static_cast<uint32_t>(mask) & ~0xfu) | bars_[index].type;
    }
    if (index > 0 && (bars_[index - 1].type & 0x6) == 0x4 && bars_[index - 1].bytes != 0) {
      return value & static_cast<uint32_t>(~(bars_[index - 1].bytes - 1) >> 32);
    }
    if (index == 5) return 0x0000e001;
    return 0;
  }
  mutable uint32_t config_[64] = {};
  mutable uint32_t reg_[6] = {};
  Bar bars_[6];
};

inline std::vector<uint8_t> board_image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 5 + seed);
  return out;
}

class FakeNvKeplerBoard final : public hardware::driver::IRegisterSpaceSource, public hardware::IRegisterMapper {
 public:
  FakeNvKeplerBoard(uint16_t chipset, uint16_t device_id, bool video_firmware = false, uint32_t vram_mib = 128)
      : chip(nvktest::chip(chipset)), bar0("bar0", kBar0Bytes), vram(bar0, uint64_t{vram_mib} * kBoardMiB, kBoardBar1Bytes),
        fecs(bar0, vram, chip.mc_unk260), pci(device_id), code(board_image(0x800, 1)), data(board_image(0x200, 2)),
        video_code(board_image(0x400, 3)), video_data(board_image(0x100, 4)), image_count(video_firmware ? 10 : 4) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000);   // 27 MHz crystal
    bar0.poke(0x02240c, 0x2);          // posted
    bar0.define(0x6013d4).width(1);    // VGA CRTC index and data: the posted test's fall-back (7.2), read when bit 1 is clear
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x000200, kBoardPmcBefore);
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0);
    bar0.poke(0x11020c, vram_mib / 2);   // MiB per FBPA, two FBPAs
    bar0.poke(0x11120c, vram_mib / 2);
    bar0.poke(0x17e8dc, 0x20000000);
    const bool two = chip.ppc_per_gpc == 2;
    bar0.poke(0x409604, (2u << 16) | 2u);
    for (uint32_t g = 0; g < 2; ++g) {
      bar0.poke(0x500000 + g * 0x8000 + 0x2608, 2);
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, two ? 0x1 : 0x3);
      if (two) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, 0x2);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    bar0.poke(0x021100 + 0x1a8, 1);   // the sensor is calibrated
    bar0.poke(0x020400, 47);          // 47 degrees
    bar0.define(0x088068).width(1);   // the MSI re-arm byte of the configuration mirror (14.1)
    vram.bar2_bytes = kBoardBar2Bytes;
    prefixed = std::string("nouveau/") + chip.firmware_prefix + "_fuc409c";
    images[0] = {::StringView(prefixed.c_str()), ConstByteView(code.data(), code.size())};
    images[1] = {"nouveau/fuc409d", ConstByteView(data.data(), data.size())};
    images[2] = {"nouveau/fuc41ac", ConstByteView(code.data(), code.size())};
    images[3] = {"nouveau/fuc41ad", ConstByteView(data.data(), data.size())};
    if (video_firmware) {
      msvld.emplace(bar0, 0x084000, 0x4000, 0x1000, 4, 0, 0);
      mspdec.emplace(bar0, 0x085000, 0x4000, 0x1000, 4, 0, 0);
      msppp.emplace(bar0, 0x086000, 0x4000, 0x1000, 4, 0, 0);
      const std::string nv = std::string("nouveau/") + chip.firmware_prefix;
      const char* suffixes[6] = {"_fuc084c", "_fuc084d", "_fuc085c", "_fuc085d", "_fuc086c", "_fuc086d"};
      for (uint32_t i = 0; i < 6; ++i) {
        video_names[i] = nv + suffixes[i];
        const std::vector<uint8_t>& v = (i & 1) ? video_data : video_code;
        images[4 + i] = {::StringView(video_names[i].c_str()), ConstByteView(v.data(), v.size())};
      }
    }
  }

  // IRegisterSpaceSource: BAR0 lent as the register model.
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (refuse_bar0 || physical != kBar0Physical || bytes > bar0.length()) return nullptr;
    return &bar0;
  }
  // IRegisterMapper: the PRAMIN window and the apertures over the VRAM model, as they are at the moment they are asked for.
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    ByteView view;
    if (physical == kBar0Physical + 0x700000) view = vram.pramin();
    if (physical == kBar1Physical) view = vram.bar1();
    if (physical == kBar2Physical) view = vram.bar2();
    ++maps;
    if (view.empty() || view.size() < length) return false;
    *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(view.data()), length);
    return true;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.registers = this;
    s.register_spaces = this;
    s.time = &time;
    s.interrupts = &lines;
    s.pci = &pci;
    s.firmware = &firmware;
    return s;
  }
  // Nothing of the device left: PMC as the firmware left it, both leaves disarmed, no device memory and no heap memory but the
  // `heap` allocations the test still holds (an instance made through the factory is one).
  bool untouched(uint64_t heap = 0) const {
    return bar0.peek(0x000200) == kBoardPmcBefore && bar0.peek(0x000140) == 0 && bar0.peek(0x000144) == 0 &&
           arena.live_heap_allocations() == heap && arena.live_device_allocations() == 0;
  }

  hardware::nv_kepler::NvKeplerChip chip;
  drivertest::RegisterModel bar0;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  FakeNvKeplerPci pci;
  drivertest::DmaArena arena{256ull << 20};
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  std::vector<uint8_t> code, data, video_code, video_data;
  std::string prefixed;
  std::string video_names[6];
  std::optional<FakeNvKeplerFalcon> msvld, mspdec, msppp;   // with video_firmware only
  uint32_t image_count;
  hardware::driver::MemoryFirmwareSource::Image images[10];
  hardware::driver::MemoryFirmwareSource firmware{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, image_count)};
  bool refuse_bar0 = false;
  uint32_t maps = 0;
};

}  // namespace nvktest
