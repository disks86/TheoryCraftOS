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

// Host tests only: a whole Gen4/G4X/Ironlake machine as the Gen4Gen5 unit sees it (docs/Hardware/Intel/Gen4Gen5.md sections 4 to 7, 10,
// 15): BAR 0 (the register model of FakeIntelGen4Rig.hpp, with the GTT entries at the group's offset), the host bridge's and the graphics
// device's PCI configuration spaces behind a fake IPciBus, the chipset flush page, device memory (DmaArena), and a command streamer per
// ring (FakeIntelGen4Gpu.hpp) that runs whenever TAIL is written, finding its ring and status page through the GTT the driver wrote.
//
// Assumptions of this board (where the document is silent):
//  - The firmware enabled the flush page (IFPADDR bit 0) unless a test clears it; GMCH_CTRL, BSM and PGTBL_CTL hold what a firmware
//    with 8 MiB of stolen memory leaves; G4X/ILK GMCH_CTRL selects a 1 MiB GTT, the 965 PGTBL_CTL a 128 KiB one (the smallest sizes, to
//    keep the GTT fill short in a test).
//  - Resets: 965 configuration byte 0xC0 bit 1 follows bit 0; G4X bit 0 drops as soon as it is written (the domain reset is done);
//    Ironlake ILK_GDSR bit 0 drops at once. A reset leaves ring registers as they were (the driver clears them itself, 7.3).
//  - BARs answer the sizing probe with their size (1 or 4 MiB for BAR 0, the aperture for BAR 2).
//  - The streamer executes instantly when TAIL is written, unless `hang` is set (then ACTHD stays where it was and nothing completes).
//  - Snooping is not modelled: CPU and "GPU" share the host's memory.
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4Gpu.hpp"
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4PciConfig.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// Configuration spaces at 00:00.0 (bridge) and 00:02.0 (graphics), 32-bit cycles, as the kernel's IPciBus offers them.
class IntelGen4FakePciBus final : public hardware::IPciBus {
 public:
  IntelGen4FakePciBus(RegisterModel& bridge, RegisterModel& gpu) : bridge_(bridge), gpu_(gpu) {}
  const char* name() const override { return "fake-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 2; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index > 1) return false;
    RegisterModel& m = index == 0 ? bridge_ : gpu_;
    const uint32_t id = static_cast<uint32_t>(m.peek(0));
    *out = hardware::PciDeviceInfo{{0, static_cast<uint8_t>(index == 0 ? 0 : 2), 0}, static_cast<uint16_t>(id), static_cast<uint16_t>(id >> 16),
                                   static_cast<uint8_t>(index == 0 ? 0x06 : 0x03), 0, 0};
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    RegisterModel* m = pick(a);
    return m ? m->read32(offset) : 0xFFFFFFFFu;
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    if (RegisterModel* m = pick(a)) m->write32(offset, value);
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    RegisterModel* m = pick(a);
    if (!m || index > 5) return 0;
    const uint64_t low = m->peek(0x10 + index * 4u);
    if (low & 1) return 0;
    const bool is64 = ((low >> 1) & 3u) == 2u;
    const uint64_t high = is64 ? m->peek(0x14 + index * 4u) : 0;
    return (high << 32) | (low & ~uint64_t{0xF});
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

 private:
  RegisterModel* pick(hardware::PciAddress a) const {
    if (a.bus != 0 || a.function != 0) return nullptr;
    if (a.device == 0) return &bridge_;
    if (a.device == 2) return &gpu_;
    return nullptr;
  }
  RegisterModel& bridge_;
  RegisterModel& gpu_;
};

struct IntelGen4Board final : hardware::intel_gen4::IIntelGen4FlushPageMapper {
  static constexpr uint64_t kStolenBase = 0x7F000000;     // BSM
  static constexpr uint32_t kStolenCode = 3;              // 8 MiB
  static constexpr uint64_t kApertureBytes = 128u << 20;
  static constexpr uint64_t kFlushPage = 0xFED98000;      // IFPADDR as the firmware left it
  static constexpr uint64_t kBar0Base = 0xF0000000, kBar2Base = 0xD0000000;
  static constexpr uint64_t kGtt965Base = 0x7E000000;     // the 965's GTT, outside stolen memory unless a test moves it

  explicit IntelGen4Board(uint16_t device_id)
      : rig(device_id), bridge("bridge-cfg", 256), gpu("gpu-cfg", 256), flush("flush-page", 4096), pci(bridge, gpu), arena(64ull << 20) {
    using namespace hardware::intel_gen4;
    group = rig.row.group;
    layout = bar0_layout(group);
    bridge.poke(0x00, 0x8086u | (uint32_t{rig.row.host_bridges[0]} << 16));
    gpu.poke(0x00, 0x8086u | (uint32_t{rig.row.device} << 16));
    gpu.poke(0x08, 0x03000000u | revision);
    // GMCH_CTRL (bridge 0x52, the upper half of the dword at 0x50): stolen size, and on G4X/ILK a 1 MiB GTT (code 1).
    const uint32_t gmch = (kStolenCode << 4) | (is_gen4(group) ? 0u : (1u << 8));
    bridge.poke(0x50, uint64_t{gmch} << 16);
    bridge.poke(0x70, kFlushPage | 1u);
    gpu.poke(0x5C, kStolenBase);
    // MSAC (0x62, upper half of 0x60): 128 MiB.
    gpu.poke(0x60, 0);
    // BARs: 64-bit memory, BAR 2 prefetchable; the sizing probe answers with the size.
    bar(0x10, kBar0Base, bar0_bytes(), false);
    bar(0x18, kBar2Base, kApertureBytes, true);
    // PGTBL_CTL: 965 a 128 KiB table at kGtt965Base, enabled; G4X/ILK as firmware left it (code 0, rewritten by the driver).
    if (is_gen4(group)) rig.regs.poke(0x2020, kGtt965Base | (2u << 1) | 1u);
    // DCC2 bit 20 set (no L-shaped memory), DCC dual interleaved with XOR disabled: X 9,10 on mobile parts.
    rig.regs.poke(0x10200, 0x2u | (1u << 10));
    rig.regs.poke(0x10204, 1u << 20);
    rig.regs.define(0x20B0).write_one_to_clear();   // EIR
    for (uint32_t iir : {0x20A4u, 0x44008u, 0x44018u}) rig.regs.define(iir).write_one_to_clear();
    model_resets();
    streamer(0x2000, is_ilk() ? 0x44018 : 0x20A4, is_ilk() ? 1u : (1u << 1));
    if (!is_gen4(group)) streamer(0x4000, is_ilk() ? 0x44018 : 0x20A4, is_ilk() ? (1u << 5) : (1u << 25));
  }

  bool is_ilk() const { return group == hardware::intel_gen4::Group::Ironlake; }
  uint64_t bar0_bytes() const { return hardware::intel_gen4::is_gen4(group) ? (1u << 20) : (4u << 20); }
  uint64_t gtt_bytes() const { return hardware::intel_gen4::is_gen4(group) ? (128u << 10) : (1u << 20); }

  void bar(uint32_t offset, uint64_t base, uint64_t bytes, bool prefetch) {
    const uint32_t flags = 0x4u | (prefetch ? 0x8u : 0u);
    gpu.poke(offset, (base & 0xFFFFFFF0u) | flags);
    gpu.poke(offset + 4, base >> 32);
    gpu.define(offset).on_write([this, offset, bytes, flags](uint64_t v) {
      gpu.poke(offset, v == 0xFFFFFFFFu ? ((~(bytes - 1)) & 0xFFFFFFF0u) | flags : v);
    });
    gpu.define(offset + 4).on_write([this, offset](uint64_t v) { gpu.poke(offset + 4, v == 0xFFFFFFFFu ? 0xFFFFFFFFu : v); });
  }

  void model_resets() {
    using hardware::intel_gen4::Group;
    if (hardware::intel_gen4::is_gen4(group)) {
      gpu.define(0xC0).on_write([this](uint64_t v) {
        ++resets;
        if (reset_clears_hang) hang = false;
        gpu.poke(0xC0, (v & 1) ? 0x3 : 0);
      });
    } else if (!is_ilk()) {
      gpu.define(0xC0).on_write([this](uint64_t v) {
        if (v & 1) {
          ++resets;
          if (reset_clears_hang) hang = false;
        }
        gpu.poke(0xC0, v & ~uint64_t{1});
      });
    } else {
      rig.regs.define(0x12CA4).on_write([this](uint64_t v) {
        if (v & 1) {
          ++resets;
          if (reset_clears_hang) hang = false;
        }
        rig.regs.poke(0x12CA4, v & ~uint64_t{1});
      });
    }
  }

  // The GTT entry for a GGTT address, and the physical address it gives.
  uint32_t gtt_entry(uint64_t ggtt) { return static_cast<uint32_t>(rig.regs.peek(layout.gtt_offset + (ggtt >> 12) * 4)); }
  uint64_t translate(uint64_t ggtt) { return hardware::intel_gen4::gtt_entry_address(gtt_entry(ggtt)) | (ggtt & 0xFFF); }

  void streamer(uint32_t base, uint32_t iir, uint32_t user_bit) {
    rig.regs.define(base + 0x30).on_write([this, base, iir, user_bit](uint64_t) {
      if (hang) return;
      const uint32_t start = static_cast<uint32_t>(rig.regs.peek(base + 0x38));
      const uint32_t ctl = static_cast<uint32_t>(rig.regs.peek(base + 0x3C));
      if ((ctl & 1) == 0) return;   // not running yet (7.3 writes TAIL before CTL)
      const uint32_t bytes = (ctl & 0x001FF000u) + 4096;
      const uint32_t hws = static_cast<uint32_t>(rig.regs.peek(base + 0x80));
      const uint64_t status = hardware::intel_gen4::is_gen4(group) ? hardware::intel_gen4::gtt_entry_address(hws) : translate(hws);
      uint32_t* ring = reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(translate(start)));
      uint32_t* page = reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(status));
      IntelGen4CommandStreamer cs(rig.regs, base, ring, bytes, page, iir, user_bit);
      cs.ring_ggtt = start;
      cs.batch_log = &batch_starts;
      cs.on_batch = &on_batch;
      cs.run();
      violations += cs.violations;
      sequence_stores += cs.sequence_stores;
      user_interrupts += cs.user_interrupts;
    });
  }

  hardware::driver::IRegisterSpace* map_flush_page(uint64_t bus) override {
    mapped_flush_page = bus;
    return refuse_flush_map ? nullptr : &flush;
  }

  hardware::intel_gen4::IntelGen4CoreConfig config() {
    hardware::intel_gen4::IntelGen4CoreConfig c;
    c.row = &rig.row;
    c.revision = revision;
    c.bar0 = bar0_window();
    c.bridge = &bridge_space;
    c.device_config = &gpu_space;
    c.aperture_bytes = kApertureBytes;
    c.flush_mapper = this;
    c.allocator = &arena;
    c.time = &rig.time;
    return c;
  }
  hardware::driver::IRegisterSpace* bar0_window() {
    if (!bar0) bar0 = std::make_unique<hardware::driver::RegisterWindow>(rig.regs, 0, bar0_bytes());
    return bar0.get();
  }

  // Firmware mappings: `pages` GTT entries from GGTT address `ggtt` pointing at stolen memory from `offset`.
  void firmware_framebuffer(uint64_t ggtt, uint32_t pages, uint64_t offset = 0) {
    for (uint32_t i = 0; i < pages; ++i)
      rig.regs.poke(layout.gtt_offset + ((ggtt >> 12) + i) * 4, (kStolenBase + offset + uint64_t{i} * 4096) | 1u);
  }

  IntelGen4Rig rig;
  RegisterModel bridge, gpu, flush;
  IntelGen4FakePciBus pci;
  DmaArena arena;
  hardware::intel_gen4::IntelGen4PciConfigSpace bridge_space{pci, {0, 0, 0}};
  hardware::intel_gen4::IntelGen4PciConfigSpace gpu_space{pci, {0, 2, 0}};
  std::unique_ptr<hardware::driver::RegisterWindow> bar0;
  hardware::intel_gen4::Group group;
  hardware::intel_gen4::Bar0Layout layout;
  uint8_t revision = 2;
  bool hang = false;
  bool reset_clears_hang = false;   // a GPU reset ends the hang (a test of the recovery path sets it)
  bool refuse_flush_map = false;
  uint64_t mapped_flush_page = 0;
  uint32_t resets = 0, violations = 0, sequence_stores = 0, user_interrupts = 0;
  std::vector<BatchStart> batch_starts;   // every batch start the streamers ran (TAIL writes are serialised by the core's mutex)
  std::function<void(const BatchStart&)> on_batch;   // runs a batch when the streamer meets it (empty: batches are not run)

  // The host bytes of the GGTT page at `ggtt` (page aligned), or null where the entry is not valid.
  uint8_t* ggtt_page(uint32_t ggtt) {
    if (uint64_t{ggtt >> 12} * 4 >= gtt_bytes()) return nullptr;
    const uint32_t entry = gtt_entry(ggtt);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer(hardware::intel_gen4::gtt_entry_address(entry));
  }
};

}  // namespace drivertest
