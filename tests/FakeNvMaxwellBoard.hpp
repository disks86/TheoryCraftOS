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

// A whole Maxwell / Pascal discrete board for the tests that drive the unit through the registry (DriverArchitecture.md 3.14): the PCI
// function, BAR0 as a register model lent through IRegisterSpaceSource, and interrupt lines. Written from docs/Hardware/Nvidia/
// MaxwellPascal.md sections 1.2, 4, 5.1, 5.4-5.6, 7.1-7.5 and 15, independently of the unit's code; the register offsets are spelled
// out from the document.
//
// The PCI function (section 4): vendor 0x10de, class 0x03, BAR0 32-bit 16 MiB, BAR1 64-bit prefetchable (registers 1-2, 256 MiB), BAR2
// 64-bit prefetchable (registers 3-4, 32 MiB), an I/O BAR at 5, the subsystem dword at 0x2c. A BAR register keeps only the bits its size
// allows; the command register keeps what is written.
//
// The board: posted by the firmware (0x02240c bit 1), 27 MHz crystal (0x101000), PMC_ENABLE as the firmware left it, four FBPs of one
// FBPA and two LTCs each with 1 GiB per FBPA on GM2xx (0x11020c + 0x1000 * i) and 2 GiB on Pascal (0x90020c + 0x4000 * i; GP102+ use
// 0x100ce0), eight LTCs on the ring (0x12006c), CBC_PARAM 2 slices, a calibrated sensor at 47 degrees (Maxwell 0x020400) or 61 degrees
// (Pascal 0x020460, valid bit 29). No VBIOS image is reachable (PROM reads zero), which a posted board does not need. The memory stage
// (7.4 steps 4-8, 9.4) runs on plain storage: BAR_BIND_STATUS (0x001710) and FLUSH (0x070000) read their written value (no pending or
// busy bit), the PRAMIN window (0x001700, 0x700000..) stores what is written. MMU_CTRL (0x100c80) always reports free invalidate slots.
//
// PFIFO (5.3, 5.8, 7.7): three PBDMAs (GM107 through the 0x000204 probe, GM200+ 0x002004), 2048 channels (0x002008), PBDMA p serving
// runlist p (0x002390 + 4p), and a PTOP table at 0x022700 of the board's generation: GR (runlist 0, PMC_INTR bit 12, reset bit 12, fault
// unit 0) and three copy engines on Maxwell (types 1-3); on Pascal GR, CE0 and CE1 (type 0x13 with an instance), SEC2 (type 0x0d, base
// 0x087000, interrupt bit 15) and NVDEC (type 0x10, base 0x084000). An MSPDEC record (type 0x08) is listed too and must be ignored. VPR
// (0x100cd0, 7.6) is not locked unless lock_vpr() is called: then bit 4 stays set whatever is written. The copy-engine status words
// (13.1) are write-one-to-clear after model_ce_status().
#pragma once
#include <stdint.h>
#include <iterator>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "RegisterModel.hpp"

namespace nvmtest {

inline constexpr uint64_t kBoardMiB = 0x100000;
inline constexpr uint64_t kBar0Physical = 0xf0000000ull;
inline constexpr uint64_t kBar1Physical = 0xd0000000ull;
inline constexpr uint64_t kBar2Physical = 0xee000000ull;
inline constexpr uint64_t kBoardBar0Bytes = 16 * kBoardMiB;
inline constexpr uint64_t kBoardBar1Bytes = 256 * kBoardMiB;
inline constexpr uint64_t kBoardBar2Bytes = 32 * kBoardMiB;
inline constexpr uint32_t kBoardPmcBefore = 0x40003120;   // what the firmware left in PMC_ENABLE

// 5.1: the stall-tree bits of the units the probe-stage device handles.
inline constexpr uint32_t kIntrPrivring = 0x40000000, kIntrLtc = 0x02000000, kIntrTherm = 0x00040000, kIntrPfifo = 0x00000100;
inline constexpr uint32_t kIntrAllowed = kIntrPrivring | kIntrLtc | kIntrTherm | kIntrPfifo;
inline constexpr uint32_t kBoardChannels = 2048;

// 5.3 word encodings. DATA: bits 29:26 instance, 23:12 base, bit 2 + 9:3 fault ID. ENUM: bit 5 + 29:26 engine ID, bit 4 + 24:21 runlist,
// bit 3 + 19:15 interrupt, bit 2 + 13:9 reset. ENGINE_TYPE: bits 30:2. Bit 31: more words follow.
inline constexpr uint32_t kPtopMore = 0x80000000u;
constexpr uint32_t ptop_data(uint32_t base, uint32_t fault, uint32_t instance = 0) {
  return 1 | (instance << 26) | (base & 0x00fff000u) | (1u << 2) | (fault << 3) | kPtopMore;
}
constexpr uint32_t ptop_enum(uint32_t id, uint32_t runlist, uint32_t intr, uint32_t reset) {
  return 2 | (1u << 5) | (id << 26) | (1u << 4) | (runlist << 21) | (1u << 3) | (intr << 15) | (1u << 2) | (reset << 9) | kPtopMore;
}
constexpr uint32_t ptop_type(uint32_t type) { return 3 | (type << 2); }

class FakeNvMaxwellPci final : public hardware::IPciBus {
 public:
  explicit FakeNvMaxwellPci(uint16_t device_id) {
    config_[0] = (uint32_t{device_id} << 16) | 0x10de;
    config_[2] = 0x030000a1;
    config_[11] = 0x85171043;   // subsystem: ASUS (0x1043), 0x8517
    bars_[0] = {kBar0Physical, kBoardBar0Bytes, 0x0};
    bars_[1] = {kBar1Physical, kBoardBar1Bytes, 0xc};   // 64-bit prefetchable: also register 2
    bars_[3] = {kBar2Physical, kBoardBar2Bytes, 0xc};   // 64-bit prefetchable: also register 4
    for (int i = 0; i < 6; ++i) reg_[i] = initial(i);
    reg_[5] = 0x0000e001;   // an I/O BAR
  }

  bool dead = false;
  bool decode_stuck_off = false;   // the command register drops the memory bit
  mutable uint32_t sizing_with_decode_on = 0;

  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo d{};
    d.address = {3, 0, 0};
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

  const char* name() const override { return "fake-nvmaxwell-pci"; }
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
  uint32_t initial(int index) const {
    if (bars_[index].bytes != 0) return static_cast<uint32_t>(bars_[index].base) | bars_[index].type;
    if (index > 0 && (bars_[index - 1].type & 0x6) == 0x4 && bars_[index - 1].bytes != 0) return static_cast<uint32_t>(bars_[index - 1].base >> 32);
    return 0;
  }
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

class FakeNvMaxwellBoard final : public hardware::driver::IRegisterSpaceSource {
 public:
  FakeNvMaxwellBoard(uint16_t chipset, uint16_t device_id) : chipset(chipset), bar0("bar0", kBoardBar0Bytes), pci(device_id) {
    const bool pascal = chipset >= 0x130;
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x000200, kBoardPmcBefore);
    bar0.poke(0x101000, 0x00400000);   // 27 MHz crystal (1.2)
    bar0.poke(0x02240c, 0x2);          // devinit done (7.2)
    bar0.define(0x6013d4).width(1);    // VGA CRTC index / data (the posted test's fall-back)
    bar0.define(0x6013d5).width(1);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    // 5.5 VRAM partitions (GM200+ layout): four FBPs, one FBPA and two LTCs each.
    bar0.poke(0x022438, 4);
    bar0.poke(0x02243c, 4);
    bar0.poke(0x022450, 2);
    bar0.poke(0x022458, 1);
    for (uint32_t i = 0; i < 4; ++i) {
      if (pascal) bar0.poke(0x90020c + 0x4000 * i, 2048);
      else bar0.poke(0x11020c + 0x1000 * i, 1024);
    }
    if (chipset >= 0x132) bar0.poke(0x100ce0, (8u << 4) | 10);   // GP102+: lmag 8, lsca 10: 8 GiB
    // 5.4 / 5.6: the ring's LTC count, CBC_PARAM (2 slices per LTC, 512 B lines, 0x20 comptags per line), TSTG_INFO_1.
    bar0.poke(0x12006c, 8);
    bar0.poke(0x17e280, (2u << 28) | (0u << 24) | 0x20);
    bar0.poke(0x17e3f4, 0x10);
    bar0.poke(0x14058c, (2u << 16) | 0x80);
    // 15: the calibrated sensor.
    bar0.poke(0x0212a8, 1);
    if (pascal) bar0.poke(0x020460, (1u << 29) | (61u << 8));
    else bar0.poke(0x020400, 47);
    bar0.define(0x088068).width(1);   // MSI re-arm byte of the configuration mirror (section 4)
    // 5.5: MMU_CTRL's invalidate queue (bits 23:16 free slots, bit 15 not full) is never full; the rest of the word is the driver's.
    bar0.define(0x100c80).read_only(0x00ff8000);
    bar0.poke(0x100c80, 0x00ff8000);
    // 5.8 / 7.7: PBDMAs, channels, the runlists each PBDMA serves.
    if (chipset != 0x117 && chipset != 0x118) bar0.poke(0x002004, 3);
    bar0.poke(0x002008, kBoardChannels);
    for (uint32_t p = 0; p < 3; ++p) bar0.poke(0x002390 + 4 * p, 1u << p);
    std::vector<uint32_t> ptop = {ptop_data(0, 0), ptop_enum(0, 0, 12, 12), ptop_type(0x00)};
    if (pascal) {
      const uint32_t pascal_engines[] = {
          ptop_data(0, 0x15, 0), ptop_enum(1, 1, 5, 6), ptop_type(0x13),            // CE0
          ptop_data(0, 0x1b, 1), ptop_enum(2, 2, 6, 7), ptop_type(0x13),            // CE1
          ptop_data(0x087000, 0x24), ptop_enum(3, 3, 15, 22), ptop_type(0x0d),      // SEC2
          ptop_data(0x084000, 0x25, 0), ptop_enum(4, 4, 17, 15), ptop_type(0x10),   // NVDEC 0
      };
      ptop.insert(ptop.end(), std::begin(pascal_engines), std::end(pascal_engines));
    } else {
      const uint32_t maxwell_engines[] = {
          ptop_data(0, 0x15), ptop_enum(1, 1, 5, 6), ptop_type(0x01),   // CE0
          ptop_data(0, 0x1b), ptop_enum(2, 2, 6, 7), ptop_type(0x02),   // CE1
          ptop_data(0, 0x1c), ptop_enum(3, 2, 7, 11), ptop_type(0x03),  // CE2
      };
      ptop.insert(ptop.end(), std::begin(maxwell_engines), std::end(maxwell_engines));
    }
    ptop.push_back(2 | (1u << 5) | (5u << 26) | (1u << 4) | (3u << 21) | kPtopMore);   // MSPDEC: an engine ID and runlist only
    ptop.push_back(ptop_type(0x08));
    for (uint32_t i = 0; i < ptop.size(); ++i) bar0.poke(0x022700 + 4 * i, ptop[i]);
  }

  // 7.6: VPR left locked by the previous boot.
  void lock_vpr() {
    bar0.poke(0x100cd0, 0x10);
    bar0.define(0x100cd0).read_only(0x10);
  }

  uint64_t vram_bytes() const {
    if (chipset >= 0x132) return 8ull << 30;
    return chipset >= 0x130 ? 8ull << 30 : 4ull << 30;
  }
  int32_t millicelsius() const { return chipset >= 0x130 ? 61000 : 47000; }
  // The PMC_INTR bits of the copy engines the device services (7 step 7, 13.1): the PTOP CEs above that the chip's CE mask of 1.3 has.
  // GM107 / GM108 have CE0 and CE2 (mask 0x5), so CE1 (bit 6) stays masked; GM20x CE0-CE2 (bits 5-7); Pascal CE0 and CE1 (bits 5-6).
  uint32_t ce_interrupts() const {
    if (chipset >= 0x130) return 0x00000060;
    return chipset == 0x117 || chipset == 0x118 ? 0x000000a0 : 0x000000e0;
  }
  // 13.1: the CE status words clear the bits written to them; the board's PMC bit of a CE follows its status.
  void model_ce_status() {
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t status = pascal() ? 0x104410 + 0x80 * i : 0x104908 + 0x1000 * i;
      bar0.define(status).write_one_to_clear(0xffffffffu);
    }
  }
  bool pascal() const { return chipset >= 0x130; }

  // Raises leaf-0 interrupt `bits` in PMC_INTR (5.1); the PRIVRING status words and the LTC/THERM leaf state are the test's.
  void pend(uint32_t bits) { bar0.poke(0x000100, bar0.peek(0x000100) | bits); }

  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (refuse_bar0 || physical != kBar0Physical || bytes > bar0.length()) return nullptr;
    return &bar0;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = this;
    s.time = &time;
    s.interrupts = &lines;
    s.pci = &pci;
    s.firmware = &firmware;
    return s;
  }
  // Nothing of the device left: PMC_ENABLE as the firmware left it, delivery off (Maxwell: 0x140/0x144 = 0; Pascal: everything cleared
  // through 0x180/0x184 after the last set), no heap memory but the `heap` allocations the test still holds.
  bool untouched(uint64_t heap = 0) const {
    const bool off = pascal() ? true : bar0.peek(0x000140) == 0 && bar0.peek(0x000144) == 0;
    return bar0.peek(0x000200) == kBoardPmcBefore && off && arena.live_heap_allocations() == heap && arena.live_device_allocations() == 0;
  }

  uint16_t chipset;
  drivertest::RegisterModel bar0;
  FakeNvMaxwellPci pci;
  drivertest::DmaArena arena{64ull << 20};
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  hardware::driver::MemoryFirmwareSource firmware{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
  bool refuse_bar0 = false;
};

}  // namespace nvmtest
