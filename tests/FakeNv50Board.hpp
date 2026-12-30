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

// A whole NV50-family board for the device and registration tests, written from docs/Hardware/Nvidia/NV50Tesla.md (sections 1.2, 4,
// 5.1, 7, 14) and not from the unit: BAR0 as a register model that behaves like the chip where the bring-up and the interrupt service
// depend on it, the VRAM with its PRAMIN window and BAR3 aperture (FakeNv50Vram), the PCI function with its BARs, and the services a
// DriverHost lends (an IRegisterSpaceSource for BAR0, an IRegisterMapper for the two VRAM windows, interrupt lines, time, memory).
//
// Assumptions of this model:
//  - INTR_0 (0x100) is computed on every read from the units' status and enable registers (5.1): PFIFO 0x2100 & 0x2140 (bit 8),
//    PGRAPH 0x400100 & 0x40013c (bit 12), PTIMER 0x9100 & 0x9140 (bit 20), GPIO 0xe054 & 0xe050 | 0xe074 & 0xe070 (bit 21), PBUS
//    0x1100 & 0x1140 (bit 28), plus `forced` bits the test sets for inputs the model has no unit for (the display, the video engines).
//    Each unit's status register is write-one-to-clear.
//  - The PFB trap (14.4): 0x100c90 bit 31 reads 1 while a trap is latched; a write of bits 31:24 = i selects word i for 0x100c94; a
//    write with bit 31 set acknowledges. Bits 23:0 keep what was written last.
//  - The VGA CRTC is the index/data pair 0x6013d4/0x6013d5 (byte registers) over 256 values; CR00 and CR1A non-zero mean "posted".
//  - PMC.ENABLE (0x200): clearing PGRAPH's bits resets PGRAPH: its status-units words (0x400380/4/8) read idle afterwards.
//  - The PROM window (BAR0 + 0x300000, 1 MiB) reads the bytes of `install_prom`, four to a little-endian word; the PRAMIN copy of
//    the VBIOS is absent (0x619f04 reads 0, "disabled").
//  - Everything else is plain storage that reads back what was written (the flush and TLB registers self-clear, so every poll ends).
//  - PCI configuration space: vendor, device and class, the command register, and BARs 0 (32-bit, 16 MiB), 1 (64-bit prefetchable,
//    256 MiB) and 3 (32-bit, 16 MiB) that answer the all-ones write with their size mask. No capabilities.
#pragma once
#include <stdint.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNv50Vram.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"

namespace nv50test {

inline constexpr uint64_t kMiB = 0x100000;
inline constexpr uint64_t kBar0Physical = 0xf0000000ull, kBar1Physical = 0xd0000000ull, kBar3Physical = 0xf2000000ull;
inline constexpr uint64_t kBoardVram = 64 * kMiB;
inline constexpr uint64_t kBar3Bytes = 16 * kMiB, kBar1Bytes = 256 * kMiB;
inline constexpr uint64_t kStolenBase = 0x80000000ull;

// A PCI bus with one NV50-family function on it.
class FakeNv50Pci final : public hardware::IPciBus {
 public:
  explicit FakeNv50Pci(uint16_t device_id) {
    config_[0] = (uint32_t{device_id} << 16) | 0x10de;
    config_[1] = 0x00100000;                 // status: capability list... none (bit 4 set but pointer 0)
    config_[2] = 0x030000a1;
    bars_[0] = {kBar0Physical, 16 * kMiB, 0x0};
    bars_[1] = {kBar1Physical, kBar1Bytes, 0xc};   // 64-bit, prefetchable: also takes BAR register 2
    bars_[3] = {kBar3Physical, kBar3Bytes, 0x0};
    for (int i = 0; i < 6; ++i) bar_reg_[i] = initial_bar(i);
  }

  bool dead = false;
  bool decode_stuck_off = false;   // the command register drops writes of the memory bit
  bool power_management = false;   // a PCI PM capability at 0x60 (PMCSR at 0x64): find_capability(1) finds it
  bool stuck_in_d3 = false;        // PMCSR keeps D3hot whatever is written
  mutable uint32_t d3_entries = 0;
  mutable uint32_t command_writes = 0;

  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo d{};
    d.address = {1, 0, 0};
    d.vendor_id = 0x10de;
    d.device_id = static_cast<uint16_t>(config_[0] >> 16);
    d.class_code = 0x03;
    d.subclass = 0x00;
    return d;
  }
  uint16_t command() const { return static_cast<uint16_t>(config_[1]); }
  void set_command(uint16_t value) { config_[1] = (config_[1] & 0xffff0000u) | value; }

  const char* name() const override { return "fake-nv50-pci"; }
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
    if (offset >= 0x10 && offset < 0x28) return bar_reg_[(offset - 0x10) / 4];
    if (offset / 4 < 64) return config_[offset / 4];
    return 0;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    if (dead) return;
    if (offset == 0x04) {
      ++command_writes;
      uint32_t command = value & 0xffff;
      if (decode_stuck_off) command &= ~0x2u;
      config_[1] = (config_[1] & 0xffff0000u) | command;
      return;
    }
    if (offset >= 0x10 && offset < 0x28) {
      const int index = (offset - 0x10) / 4;
      bar_reg_[index] = bar_write(index, value);
      return;
    }
    if (offset == 0x64 && power_management) {
      if ((value & 3) == 3) ++d3_entries;
      if (stuck_in_d3) value |= 3;
    }
    if (offset / 4 < 64) config_[offset / 4] = value;
  }
  uint32_t power_state() const { return config_[0x64 / 4] & 3; }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    if (index > 5 || bars_[index].bytes == 0) return 0;
    return bars_[index].base;
  }
  // A board without BAR `index` (the register reads 0 and keeps no bits).
  void remove_bar(int index) {
    bars_[index] = Bar{};
    bar_reg_[index] = 0;
  }
  // The firmware left BAR `index` unassigned (its size answers, its address is 0).
  void unassign_bar(int index) { bar_reg_[index] = bars_[index].type; }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override {
    if (!power_management || id != 1) return 0;
    config_[0x60 / 4] = (config_[0x60 / 4] & 0xffff0000u) | 0x0001;   // capability id 1, no next
    return 0x60;
  }

 private:
  struct Bar {
    uint64_t base = 0, bytes = 0;
    uint32_t type = 0;
  };
  uint32_t initial_bar(int index) const {
    if (index == 2) return static_cast<uint32_t>(bars_[1].base >> 32);   // the upper half of the 64-bit BAR1
    if (bars_[index].bytes == 0) return 0;
    return static_cast<uint32_t>(bars_[index].base) | bars_[index].type;
  }
  uint32_t bar_write(int index, uint32_t value) const {
    if (index == 2) {   // upper half of BAR1: 256 MiB needs none of its bits
      return value;
    }
    if (bars_[index].bytes == 0) return 0;
    const uint32_t mask = static_cast<uint32_t>(~(bars_[index].bytes - 1));
    return (value & mask) | bars_[index].type;
  }
  mutable uint32_t config_[64] = {};
  mutable uint32_t bar_reg_[6] = {};
  Bar bars_[6];
};

// The board: BAR0, VRAM, the PCI function and the services.
class FakeNv50Board final : public hardware::driver::IRegisterSpaceSource, public hardware::IRegisterMapper {
 public:
  explicit FakeNv50Board(uint16_t chipset, uint16_t device_id = 0)
      : chipset(chipset),
        integrated(chipset == 0xaa || chipset == 0xac || chipset == 0xaf),
        bar0("bar0", 0x1000000),
        vram(bar0, kBoardVram, chipset == 0x50),
        pci(device_id != 0 ? device_id : default_device(chipset)) {
    vram.bar3_bytes = kBar3Bytes;
    if (integrated) vram.stolen_base = kStolenBase;
    identity();
    memory();
    interrupts_model();
    vga();
    bar0.define(0x100c80).self_clearing(1);   // the TLB flush trigger (9.3)
    bar0.define(0x000200).reset_value(0xffffffffu).on_write([this](uint64_t value) {
      // Clearing PGRAPH's ENABLE bits resets PGRAPH: its units read idle afterwards.
      if ((value & 0x00001000u) == 0) {
        bar0.poke(0x400380, 0);
        bar0.poke(0x400384, 0);
        bar0.poke(0x400388, 0);
        ++graph_resets;
      }
    });
  }

  static uint16_t default_device(uint16_t chipset) {
    switch (chipset) {
      case 0x50: return 0x0191;
      case 0x84: return 0x0400;
      case 0x86: return 0x0420;
      case 0x92: return 0x0410;
      case 0x94: return 0x0622;
      case 0x96: return 0x0640;
      case 0x98: return 0x06e0;
      case 0xa0: return 0x05e1;
      case 0xa3: return 0x0ca3;
      case 0xa5: return 0x0a20;
      case 0xa8: return 0x0a65;
      case 0xaa: return 0x0840;
      case 0xac: return 0x0860;
      case 0xaf: return 0x08a0;
    }
    return 0x0400;
  }

  void identity() {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x000004, 0);
    bar0.poke(0x101000, 0x00400000);   // 27 MHz crystal (1.2 step 4)
    // Two TPs, two ROPs / partitions, MPs 0 and 1, video present (bit 30).
    bar0.poke(0x001540, (1u << 30) | (0x3u << 24) | (0x3u << 16) | 0x3u);
    bar0.poke(0x00154c, (1u << 2) | (1u << 5) | (1u << 6) | (1u << 9));
  }
  void memory() {
    if (integrated) {
      bar0.poke(0x100e10, static_cast<uint32_t>(kStolenBase >> 12));
      bar0.poke(0x100e14, static_cast<uint32_t>(kBoardVram >> 12));
      return;
    }
    bar0.poke(0x10020c, static_cast<uint32_t>(kBoardVram));
    bar0.poke(0x100714, 2);   // GDDR3
    bar0.poke(0x100200, 0);
    bar0.poke(0x100204, (4u << 20) | (4u << 16) | (9u << 12));
    bar0.poke(0x100250, 1);
  }
  void interrupts_model() {
    for (uint64_t status : {0x002100ull, 0x400100ull, 0x009100ull, 0x001100ull, 0x00e054ull, 0x00e074ull, 0x400108ull}) {
      bar0.define(status).write_one_to_clear();
    }
    bar0.define(0x000100).read_only().on_read([this](uint64_t) -> uint64_t { return intr0(); });
    // PFB trap (14.4).
    bar0.define(0x100c90).on_read([this](uint64_t value) -> uint64_t { return (value & 0x00ffffffu) | (trap_latched ? 0x80000000u : 0); });
    bar0.define(0x100c90).on_write([this](uint64_t value) {
      if (value & 0x80000000u) {
        trap_latched = false;
        ++trap_acks;
      } else {
        trap_select = static_cast<uint32_t>(value >> 24) & 0x7f;
      }
    });
    bar0.define(0x100c94).on_read([this](uint64_t) -> uint64_t { return trap_select < 6 ? trap_words[trap_select] : 0; });
  }
  void vga() {
    crtc[0x00] = 0x5f;
    crtc[0x1a] = 0x02;
    bar0.define(0x6013d4).width(1).on_write([this](uint64_t value) { crtc_index = static_cast<uint8_t>(value); });
    bar0.define(0x6013d5).width(1).on_read([this](uint64_t) -> uint64_t { return crtc[crtc_index]; });
    bar0.define(0x6013d5).on_write([this](uint64_t value) { crtc[crtc_index] = static_cast<uint8_t>(value); });
  }

  // A VBIOS image in the PROM window (VideoBios section 6), and a board the x86 VBIOS did not post (CR00 = CR1A = 0).
  void install_prom(const std::vector<uint8_t>& image) {
    for (uint32_t at = 0; at < image.size(); at += 4) {
      uint32_t word = 0;
      for (uint32_t i = 0; i < 4 && at + i < image.size(); ++i) word |= uint32_t{image[at + i]} << (8 * i);
      bar0.poke(0x300000 + at, word);
    }
  }
  void set_posted(bool posted) {
    crtc[0x00] = posted ? 0x5f : 0;
    crtc[0x1a] = posted ? 0x02 : 0;
  }

  uint32_t intr0() const {
    uint32_t v = forced;
    v |= (bar0.peek(0x2100) & bar0.peek(0x2140)) ? 1u << 8 : 0;
    v |= (bar0.peek(0x400100) & bar0.peek(0x40013c)) ? 1u << 12 : 0;
    v |= (bar0.peek(0x9100) & bar0.peek(0x9140)) ? 1u << 20 : 0;
    v |= ((bar0.peek(0xe054) & bar0.peek(0xe050)) | (bar0.peek(0xe074) & bar0.peek(0xe070))) ? 1u << 21 : 0;
    v |= (bar0.peek(0x1100) & bar0.peek(0x1140)) ? 1u << 28 : 0;
    // The display (12): an EVO1 channel error or awaken in 0x610020, a vblank, supervisor or VBIOS request in 0x610024.
    v |= ((bar0.peek(0x610020) & 0x001f001fu) | (bar0.peek(0x610024) & 0x17cu)) ? 1u << 26 : 0;
    return v;
  }

  // Latches an MMU fault (14.4) of `engine`/`reason`/`client` on the channel whose instance block is at `instance`.
  void latch_trap(uint64_t instance, uint32_t engine, uint32_t reason, uint32_t client, uint64_t address) {
    const uint64_t inst = instance >> 12;
    const bool narrow = chipset < 0xa3 || chipset == 0xaa || chipset == 0xac;
    trap_words[0] = narrow ? (engine | reason << 4 | client << 8) : (engine | reason << 8 | client << 16);
    trap_words[1] = static_cast<uint32_t>(inst & 0xffff);
    trap_words[2] = static_cast<uint32_t>(inst >> 16);
    trap_words[3] = static_cast<uint32_t>(address & 0xffff);
    trap_words[4] = static_cast<uint32_t>((address >> 16) & 0xffff);
    trap_words[5] = static_cast<uint32_t>((address >> 32) & 0xff) | 0x100;
    trap_latched = true;
  }

  // IRegisterSpaceSource: BAR0 is lent as the register model.
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kBar0Physical && bytes <= bar0.length() && !refuse_bar0) return &bar0;
    return nullptr;
  }
  // IRegisterMapper: the PRAMIN window and the BAR3 aperture over the VRAM model, at the moment they are asked for.
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    ByteView view;
    if (physical == kBar0Physical + 0x700000) view = vram.pramin();
    if (physical == kBar3Physical) view = vram.bar3();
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
    return s;
  }

  uint16_t chipset;
  bool integrated;
  drivertest::RegisterModel bar0;
  FakeNv50Vram vram;
  FakeNv50Pci pci;
  drivertest::DmaArena arena{256ull << 20};
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  bool refuse_bar0 = false;
  uint32_t forced = 0;
  bool trap_latched = false;
  uint32_t trap_select = 0;
  uint32_t trap_words[6] = {};
  uint32_t trap_acks = 0;
  uint32_t graph_resets = 0;
  uint8_t crtc[256] = {};
  uint8_t crtc_index = 0;
};

}  // namespace nv50test
