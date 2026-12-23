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

// A Gen2/Gen3 machine for the Gen3 unit's device tests, written from docs/Hardware/Intel/Gen3.md sections 1, 4, 5, 9 and 15: the host
// bridge (and its function 1 on 85x) and the graphics device on a PCI bus model, the BARs of 4.1, register models for MMADR and GTTADR
// (Gen2: the GTT inside MMADR at 0x10000) and the firmware's flush page, the command streamer model (FakeIntelGen3Ring) reading the ring
// and the status page through the GTT, a DmaArena and a FakeDriverTime. The register models are lent through IRegisterSpaceSource, so
// the unit is driven through DriverRegistry/DriverHost exactly as on the machine.
//
// Assumptions of this board (what the firmware left, as section 7 expects it):
// - Stolen memory of 8 MiB with the firmware's framebuffer (300 pages) bound at GGTT page 0 onwards (valid entries into stolen memory).
// - The MCHBAR window enabled by the firmware, the Gen3 flush page set up by the firmware (bit 0 set): this OS has no bus-space service.
// - DCC (and G33's C0DRB3/C1DRB3) read 0 / equal: single channel, no swizzle on 915/945/Pineview, bits 9/10 on G33.
// - GDRST is modelled when `model_reset` is true: the 915/945 status bit follows the enable bit, the G33/Pineview enable bit clears
//   itself; a pulse clears the fence registers and the ring registers (15.2: "PGTBL_CTL and the fences are lost").
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen3Pci.hpp"
#include "FakeIntelGen3Ring.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelGen3Board final : public hardware::driver::IRegisterSpaceSource {
 public:
  static constexpr uint64_t kMmioBase = 0xfeb00000, kMmioBytes = 512 * 1024;
  static constexpr uint64_t kGttBase = 0xfe800000;
  static constexpr uint64_t kApertureBase = 0xd0000000, kApertureBytes = 256ull * 1024 * 1024;
  static constexpr uint64_t kFlushBase = 0xfed98000;
  static constexpr uint64_t kStolenBytes = 8ull * 1024 * 1024;
  static constexpr uint32_t kFirmwarePages = 300;

  DmaArena arena;
  FakeDriverTime time;
  FakeIntelGen3Pci pci;
  hardware::intel_gen3::Chip chip;
  RegisterModel mmio{"mmio", kMmioBytes};
  RegisterModel gtt_table{"gtt", 512 * 1024};
  RegisterModel flush_page{"flush", 4096};
  FakeIntelGen3Ring streamer{mmio};
  uint64_t stolen_base = 0;
  uint32_t pgtbl_ctl = 0;
  bool model_reset = true;
  bool lend_flush_page = true;
  uint32_t resets = 0;

  explicit FakeIntelGen3Board(uint16_t device_id) {
    namespace reg = hardware::intel_gen3::reg;
    using hardware::intel_gen3::ChipClass;
    (void)hardware::intel_gen3::identify(device_id, &chip);
    const uint16_t bridge_id = chip.id.bridge_id ? chip.id.bridge_id : 0x2570;
    // 0:0.0, then 0:0.1 (85x), then 0:2.0 (references into `functions` are taken after the last add).
    pci.add(0, 0, 0x8086, bridge_id, 0x06);
    if (chip.is(ChipClass::I85x)) pci.add(0, 1, 0x8086, 0x3584, 0x08);
    pci.add(2, 0, 0x8086, device_id, 0x03);
    FakeIntelGen3Pci::Function& bridge = *pci.find({0, 0, 0});
    FakeIntelGen3Pci::Function& device = *pci.find({0, 2, 0});
    // 4.2: GMCH_CTRL (word at 0x52: the upper half of dword 0x50).
    uint16_t gmch = 0;
    if (chip.i830_class()) {
      gmch = 4u << 4;                            // 8 MiB
    } else {
      gmch = 3u << 4;                            // 8 MiB
    }
    if (chip.gen2()) gmch |= reg::kGmchGen2Aperture64;   // 64 MiB aperture
    FakeIntelGen3Pci::set32(bridge, 0x50, uint32_t{gmch} << 16);
    // 4.4: the MCHBAR window on (DEVEN bit 28 on 915G/GM, bit 0 of 0x44 elsewhere).
    FakeIntelGen3Pci::set32(bridge, reg::kBridgeMchbar, 0xfed14000u | (chip.mchbar_through_deven() ? 0u : 1u));
    if (chip.mchbar_through_deven()) FakeIntelGen3Pci::set32(bridge, reg::kBridgeDeven, 1u << 28);
    // 9.2: the flush page (Gen3).
    if (chip.g33_class()) {
      FakeIntelGen3Pci::set32(bridge, reg::kBridgeIfpAddrG33, static_cast<uint32_t>(kFlushBase) | 1u);
    } else if (chip.gen3()) {
      FakeIntelGen3Pci::set32(bridge, reg::kBridgeIfpAddr915, static_cast<uint32_t>(kFlushBase) | 1u);
    }
    // 9.1: stolen memory base.
    if (chip.gen3()) {
      stolen_base = 0x7f800000;
      FakeIntelGen3Pci::set32(device, reg::kDeviceBsm, static_cast<uint32_t>(stolen_base));
    } else if (chip.is(ChipClass::I865)) {
      stolen_base = 0x1f800000;                  // TOUD in 64 KiB units, no TSEG
      FakeIntelGen3Pci::set32(bridge, 0xc4, 0x1f80);
    } else {
      stolen_base = 0x20000000 - kStolenBytes;   // DRB3 = 16 (512 MiB), no TSEG
      if (chip.is(ChipClass::I85x)) {
        FakeIntelGen3Pci::set32(*pci.find({0, 0, 1}), 0x40, 16u << 24);   // DRB3 at 0x43
      } else {
        FakeIntelGen3Pci::set32(bridge, 0x60, 16u << 24);                 // DRB3 at 0x63
      }
    }
    // 4.1: BARs.
    if (chip.gen2()) {
      FakeIntelGen3Pci::memory_bar(device, 0, kApertureBase, 64ull * 1024 * 1024);
      FakeIntelGen3Pci::memory_bar(device, 1, kMmioBase, kMmioBytes);
    } else {
      FakeIntelGen3Pci::memory_bar(device, 0, kMmioBase, kMmioBytes);
      FakeIntelGen3Pci::io_bar(device, 1, 0x1800);
      FakeIntelGen3Pci::memory_bar(device, 2, kApertureBase, kApertureBytes);
      FakeIntelGen3Pci::memory_bar(device, 3, kGttBase, chip.g33_class() ? 512 * 1024 : 256 * 1024);
    }
    FakeIntelGen3Pci::set32(device, 0x04, 0x0003);   // the firmware left memory and I/O decoding on
    // 5.2: PGTBL_CTL as the firmware left it.
    if (chip.g33_class()) {
      pgtbl_ctl = 0;                             // bits 3:1 = 0: a 512 KiB table (128 Ki entries), bit 0 not used
    } else if (chip.gen3()) {
      pgtbl_ctl = 0x7f7c0001;                    // the table (256 KiB) just below stolen memory, enabled
    } else {
      pgtbl_ctl = static_cast<uint32_t>(stolen_base - 0x10000) | 1u;
    }
    mmio.poke(reg::kPgtblCtl, pgtbl_ctl);
    // 5.4: IIR and EIR are write-one-to-clear. Gen2 HIC bit 31 clears itself.
    mmio.define(reg::kIir).write_one_to_clear();
    mmio.define(reg::kEir).write_one_to_clear();
    if (chip.gen2()) mmio.define(reg::kHic).self_clearing(reg::kHicFlush, 1);
    if (chip.g33_class()) {
      mmio.define(reg::kC0Drb3).width(2);
      mmio.define(reg::kC1Drb3).width(2);
    }
    // The firmware's framebuffer: GGTT pages [0, 300) on stolen memory.
    for (uint32_t i = 0; i < kFirmwarePages; ++i) gtt().poke(gtt_offset() + i * 4, (stolen_base + uint64_t{i} * 4096) | 1u);
    streamer.gtt = &gtt();
    streamer.gtt_offset = gtt_offset();
    streamer.g33 = chip.g33_class();
    streamer.gen3 = chip.gen3();
    pci.after_write = [this](FakeIntelGen3Pci::Function& f, uint16_t offset, uint32_t value) { on_config_write(f, offset, value); };
  }

  RegisterModel& gtt() { return chip.gen2() ? mmio : gtt_table; }
  uint64_t gtt_offset() const { return chip.gen2() ? hardware::intel_gen3::reg::kGen2GttOffset : 0; }
  uint32_t gtt_entry(uint64_t index) { return static_cast<uint32_t>(gtt().peek(gtt_offset() + index * 4)); }

  hardware::PciDeviceInfo graphics() const { return pci.find({0, 2, 0})->info; }
  uint16_t command() const { return static_cast<uint16_t>(FakeIntelGen3Pci::get32(*pci.find({0, 2, 0}), 0x04)); }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.time = &time;
    s.pci = &pci;
    s.register_spaces = this;
    return s;
  }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kMmioBase && bytes <= mmio.length()) return &mmio;
    if (chip.gen3() && physical == kGttBase && bytes <= gtt_table.length()) return &gtt_table;
    if (lend_flush_page && physical == kFlushBase && bytes <= flush_page.length()) return &flush_page;
    return nullptr;
  }

  // A reset clears the fence registers and the ring registers (15.2).
  void reset_effects() {
    namespace reg = hardware::intel_gen3::reg;
    ++resets;
    for (uint32_t i = 0; i < 16; ++i) mmio.poke(reg::fence(i), 0);
    mmio.poke(reg::kRingCtl, 0);
    mmio.poke(reg::kRingHead, 0);
    mmio.poke(reg::kRingTail, 0);
    mmio.poke(reg::kPgtblCtl, 0);
    streamer.execute = true;
  }

 private:
  void on_config_write(FakeIntelGen3Pci::Function& f, uint16_t offset, uint32_t value) {
    namespace reg = hardware::intel_gen3::reg;
    if (!model_reset || f.info.address.device != 2 || offset != (reg::kDeviceGdrst & ~3u)) return;
    const uint32_t gdrst = value & 0xFFu;
    if (chip.gdrst_self_clearing()) {
      if (gdrst & 1u) {
        reset_effects();
        FakeIntelGen3Pci::set32(f, offset, value & ~1u);
      }
      return;
    }
    // 915/945: bit 1 reads 1 while held in reset.
    if (gdrst & 1u) {
      reset_effects();
      FakeIntelGen3Pci::set32(f, offset, value | 2u);
    } else {
      FakeIntelGen3Pci::set32(f, offset, value & ~2u);
    }
  }
};

}  // namespace drivertest
