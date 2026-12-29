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

// A Fermi board for the registry and device tests, written from docs/Hardware/Nvidia/NVC0Fermi.md:
//  - the PCI function: configuration space with the command register, the three memory BARs of 4.1 that keep the bits their size leaves
//    writable, a PCI Express capability;
//  - BAR0 as the register model of FakeNvFermiVram.hpp (registers, the PRAMIN window over 64 MiB of VRAM, the PROM window over a VBIOS
//    image when a test gives one) in the state a POSTed board is in: BOOT0 of the chip, BOOT1 little-endian, 0x02240c bit 1, the straps
//    with a 27 MHz crystal, two partitions of 32 MiB (9.6), one LTC slice each, the calibration fuse of 15.6, the temperature, the clock
//    selects of 15.2, three PBDMAs answering the probe of 10.2 and the PFIFO / PBDMA status registers write-one-to-clear (14.3);
//  - the start of BAR1 (the USERD array of 10.4) as a register model, and the instance BAR as the CPU view of the instance range at the top
//    of VRAM (what BAR2 maps there, 9.5), lent through an IRegisterMapper;
//  - a GPU model for PFIFO (`FakeFermiHost`): when the driver writes a channel's GP_PUT, it runs the new GPFIFO entries' push segments
//    for the host semaphore methods of 10.10 (SEMAPHOREA-D with RELEASE writes the payload) and moves GP_GET to GP_PUT;
//  - a PGRAPH model for NVIDIA's context-switch firmware (`FakeFermiGraph`, installed by `FakeFermiBoard::with_pgraph`): the topology
//    registers of 7.6 and the SM fuses of 11.4, the falcon HWCFG limits, front-end power that settles (11.3 step 1), FECS that comes
//    up when started (8.2) and answers the NVIDIA commands of 8.3 (the size queries, BIND_POINTER, WFI_GOLDEN_SAVE with a "hardware"
//    save that writes a pattern into the bound channel's context buffer through its address space, HALT_PIPELINE, the ctxsw pause),
//    and the PGRAPH status 0x400100 write-one-to-clear with PMC bit 12 following it (14.1, 14.4);
//  - the PMU (`FakeFermiPmu` of FakeNvFermiPmu.hpp, installed by `FakeFermiBoard::with_pmu`): the falcon, its queues and processes of
//    15.5, with PMC bit 24 following its interrupt (14.1, 14.2).
//
// The BAR0 and BAR1 windows are lent through IRegisterSpaceSource, so the unit runs through DriverHost exactly as on the machine.
//
// Assumptions of this model:
//  - the instance BAR shows VRAM from (VRAM - 1 MiB reserved - BAR2 size) up: the instance range NvFermiMemory places at the top of the
//    lower heap (the tests check that it does);
//  - the GPU executes a segment as soon as GP_PUT is written, in the writer's thread; it understands only the incrementing SEMAPHOREA
//    header of 10.6 at subchannel 0 and ignores every other method.
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvFermiPmu.hpp"
#include "FakeNvFermiVram.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "RegisterModel.hpp"

namespace nvfermitest {

constexpr uint64_t kBar0Base = 0xf6000000, kBar0Bytes = 16u << 20;
constexpr uint64_t kBar1Base = 0xe0000000, kBar1Bytes = 256u << 20;
constexpr uint64_t kBar2Base = 0xf0000000, kBar2Bytes = 16u << 20;
constexpr uint64_t kVramBytes = 64ull << 20;
constexpr uint64_t kInstanceBase = kVramBytes - (1u << 20) - kBar2Bytes;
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

// Lends BAR0 and the start of BAR1 at their physical addresses.
class FakeFermiSpaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  FakeFermiSpaces(hardware::driver::IRegisterSpace& bar0, hardware::driver::IRegisterSpace& bar1) : bar0_(bar0), bar1_(bar1) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    if (physical == kBar0Base && bytes <= kBar0Bytes) return &bar0_;
    if (physical == kBar1Base && bytes <= bar1_.length() && lend_bar1) return &bar1_;
    return nullptr;
  }
  uint32_t opens = 0;
  bool lend_bar1 = true;

 private:
  hardware::driver::IRegisterSpace& bar0_;
  hardware::driver::IRegisterSpace& bar1_;
};

// "Maps" the instance BAR: the CPU view of the instance range of the VRAM model.
class FakeFermiMapper final : public hardware::IRegisterMapper {
 public:
  explicit FakeFermiMapper(std::vector<uint8_t>& vram) : vram_(vram) {}
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    ++maps;
    if (refuse || physical != kBar2Base || length > kBar2Bytes || vram_.size() < kInstanceBase + kBar2Bytes) return false;
    *region = hardware::MmioRegion(reinterpret_cast<uintptr_t>(vram_.data() + kInstanceBase), length);
    return true;
  }
  uint32_t maps = 0;
  bool refuse = false;

 private:
  std::vector<uint8_t>& vram_;
};

// The GPU's host (10.5, 10.6, 10.10): consumes GPFIFO entries when GP_PUT is written. `device` must be set once the device drives.
class FakeFermiHost {
 public:
  FakeFermiHost(FakeFermiBar0& bar0, drivertest::RegisterModel& bar1) : bar0_(bar0), bar1_(bar1) {}
  void install() {
    for (uint32_t c = 0; c < hardware::nv_fermi::kNvfChannels; ++c) {
      const uint64_t put = hardware::nv_fermi::kNvfUserdBar1 + uint64_t{c} * hardware::nv_fermi::kNvfUserdBytes + 0x8c;
      bar1_.define(put).on_write([this, c](uint64_t value) { execute(c, static_cast<uint32_t>(value)); });
    }
  }
  hardware::nv_fermi::NvFermiDevice* device = nullptr;
  bool halted = false;          // the host consumes nothing (a hung channel)
  uint64_t releases = 0;        // semaphore releases written

 private:
  uint32_t* pointer(hardware::nv_fermi::NvFermiVm& vm, uint64_t va) {
    const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = vm.space.translate(va & ~uint64_t{0xfff});
    if (!t.has_value() || t.value().pte.aperture == hardware::nv_memfifo::NvMemFifoAperture::Vram) return nullptr;
    return reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(t.value().physical + (va & 0xfff)));
  }
  // Runs under the device lock (the driver is inside submit()).
  void execute(uint32_t channel, uint32_t put) {
    if (halted || device == nullptr) return;
    hardware::nv_fermi::NvFermiFifo* fifo = device->fifo_under_lock();
    if (fifo == nullptr) return;
    hardware::nv_fermi::NvFermiVm* vm = fifo->channel_vm(channel);
    if (vm == nullptr) return;
    const uint64_t inst = fifo->channel_instance(channel);
    const uint64_t ring = bar0_.vram32(inst + 0x48) | (uint64_t{bar0_.vram32(inst + 0x4c) & 0xff} << 32);
    const uint32_t entries = 1u << ((bar0_.vram32(inst + 0x4c) >> 16) & 0x1f);
    const uint64_t get_offset = hardware::nv_fermi::kNvfUserdBar1 + uint64_t{channel} * hardware::nv_fermi::kNvfUserdBytes + 0x88;
    for (uint32_t e = static_cast<uint32_t>(bar1_.peek(get_offset)) % entries; e != put % entries; e = (e + 1) % entries) {
      const uint32_t* entry = pointer(*vm, ring + uint64_t{e} * 8);
      if (entry == nullptr) continue;
      const uint64_t address = (entry[0] & 0xfffffffcu) | (uint64_t{entry[1] & 0xff} << 32);
      const uint32_t words = (entry[1] >> 10) & 0x1fffff;
      const uint32_t* push = pointer(*vm, address);
      if (push == nullptr) continue;
      for (uint32_t i = 0; i + 4 < words; ++i) {
        if (push[i] != 0x20040004u) continue;   // SEMAPHOREA, incrementing, 4 words, subchannel 0
        if (push[i + 4] == 0x00000002u) {        // RELEASE
          uint32_t* slot = pointer(*vm, (uint64_t{push[i + 1] & 0xff} << 32) | push[i + 2]);
          if (slot != nullptr) {
            slot[0] = push[i + 3];
            ++releases;
          }
        }
        i += 4;
      }
    }
    bar1_.poke(get_offset, put);
  }
  FakeFermiBar0& bar0_;
  drivertest::RegisterModel& bar1_;
};

// PGRAPH and FECS under NVIDIA's firmware (see the file comment). Runs inside the device's register accesses (the device lock is held).
class FakeFermiGraph {
 public:
  static constexpr uint32_t kZcullBytes = 0x800, kPmBytes = 0x1000;
  FakeFermiGraph(FakeFermiBar0& bar0) : bar0_(bar0) {}
  // GF100-class topology: `tpcs` per GPC, `rops` ROP partitions.
  void install(std::initializer_list<uint8_t> tpcs, uint8_t rops) {
    drivertest::RegisterModel& r = bar0_.regs;
    uint32_t g = 0, max_tpc = 0;
    for (uint8_t n : tpcs) {
      r.poke(0x500000u + g * 0x8000u + 0x2608u, n);
      max_tpc = n > max_tpc ? n : max_tpc;
      ++g;
    }
    r.poke(0x409604, g | uint32_t{rops} << 16);
    r.poke(0x022430, g);          // 11.4: the SM-to-GPC fuse counts cover the shape
    r.poke(0x022434, max_tpc);
    r.poke(0x409108, 0x00010040); // 8.1: 16 KiB code, 32 KiB data
    r.poke(0x41a108, 0x00010040);
    r.define(0x404170).on_write([&r](uint64_t v) { r.poke(0x404170, v & ~uint64_t{0x10}); });
    r.define(0x409100).on_write([this, &r](uint64_t v) {
      if ((v & 2) != 0 && starts) r.poke(0x409800, r.peek(0x409800) | 1u);
    });
    r.define(0x409504).on_write([this](uint64_t v) { command(static_cast<uint32_t>(v)); });
    r.define(0x400100).write_one_to_clear();
    r.define(0x000100).on_read([&r](uint64_t v) { return (v & ~uint64_t{0x1000}) | (r.peek(0x400100) != 0 ? 0x1000u : 0u); });
  }

  hardware::nv_fermi::NvFermiDevice* device = nullptr;
  uint32_t context_bytes = 0x2000;
  bool starts = true;          // FECS comes up when started
  bool saves = true;           // WFI_GOLDEN_SAVE completes
  uint8_t pattern = 0x5a;
  std::vector<uint32_t> commands;
  uint64_t bound = 0;          // the instance BIND_POINTER made current
  uint32_t saves_done = 0;

 private:
  void command(uint32_t cmd) {
    drivertest::RegisterModel& r = bar0_.regs;
    commands.push_back(cmd);
    const uint32_t data = static_cast<uint32_t>(r.peek(0x409500));
    switch (cmd) {
      case 0x10: r.poke(0x409800, context_bytes); break;
      case 0x16: r.poke(0x409800, kZcullBytes); break;
      case 0x25: r.poke(0x409800, kPmBytes); break;
      case 0x03:
        bound = uint64_t{data & 0x0fffffffu} << 12;
        r.poke(0x409800, r.peek(0x409800) | 0x10u);
        break;
      case 0x09:
        if (!saves) return;
        save();
        r.poke(0x409800, r.peek(0x409800) | 0x1u);
        break;
      case 0x04: case 0x38: case 0x39: r.poke(0x409804, 1); break;
      default: break;
    }
  }
  // The context image of the bound channel (RAMFC 0x210/0x214) gets `pattern + offset` from byte 0x40 on (the header stays).
  void save() {
    if (device == nullptr || bound == 0) return;
    hardware::nv_fermi::NvFermiFifo* fifo = device->fifo_under_lock();
    if (fifo == nullptr) return;
    const Optional<uint32_t> channel = fifo->channel_of_instance(bound);
    if (!channel.has_value()) return;
    hardware::nv_fermi::NvFermiVm* vm = fifo->channel_vm(channel.value());
    const uint64_t va = (bar0_.vram32(bound + 0x210) & ~uint64_t{0xfff}) | uint64_t{bar0_.vram32(bound + 0x214)} << 32;
    for (uint32_t i = 0x40; i < context_bytes; ++i) {
      const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = vm->space.translate((va + i) & ~uint64_t{0xfff});
      if (!t.has_value() || t.value().pte.aperture != hardware::nv_memfifo::NvMemFifoAperture::Vram) return;
      const uint64_t at = t.value().physical + ((va + i) & 0xfff);
      if (at < bar0_.vram.size()) bar0_.vram[at] = static_cast<uint8_t>(pattern + i);
    }
    ++saves_done;
  }
  FakeFermiBar0& bar0_;
};

// A VBIOS image whose one boot script (BIT 'I' -> script table -> script) does what DEVINIT is for: ZM_REG 0x02240c = 2 (POSTed), and
// ZM_REG `marker` = `value`, then DONE (VideoBios.InitOpcodes.md: 0x7a reg u32, value u32; 0x71).
inline std::vector<uint8_t> boot_script_image(uint32_t marker, uint32_t value, bool with_init = true) {
  nvvbiostest::VbiosBuilder b(0x1000);
  b.image(0, 8, 0x00, true);
  std::vector<nvvbiostest::Token> tokens;
  if (with_init) tokens.push_back({'I', 1, 0x0e, 0x200});
  b.bit(0x100, tokens);
  b.u16(0x200, 0x300);              // script table
  b.u16(0x300, 0x400);              // script 0
  b.u16(0x302, 0);                  // end of the table
  b.u8(0x400, 0x7a);
  b.u32(0x401, 0x02240c);
  b.u32(0x405, 2);
  b.u8(0x409, 0x7a);
  b.u32(0x40a, marker);
  b.u32(0x40e, value);
  b.u8(0x412, 0x71);
  b.fix_checksum(0, 0x1000, 0xfff);
  return b.rom;
}

struct FakeFermiBoard {
  // `chipset`/`revision` go into BOOT0; `device_id` is the PCI function's.
  FakeFermiBoard(uint16_t chipset, uint16_t device_id)
      : pci(device_id), bar0(2, 32), bar1("bar1", hardware::nv_fermi::kNvfBar1Window), spaces(bar0, bar1), mapper(bar0.vram),
        host(bar0, bar1), graph(bar0), pmu(bar0.regs) {
    drivertest::RegisterModel& r = bar0.regs;
    r.poke(0x000000, uint32_t{chipset} << 20 | 0xa1);
    r.poke(0x02240c, 0x2);            // POSTed (7.2)
    // The VGA CRTC index and data ports in PRMCIO (byte-wide), which the POST test and the CRTC unlock use.
    r.define(0x6013d4).width(1);
    r.define(0x6013d5).width(1);
    r.poke(0x101000, 0x00400000);     // 27 MHz crystal (1.3)
    // 15.6: the calibration fuse (fuse word 0x1a8 at 0x0212a8) and the sensor.
    r.poke(0x0212a8, 1);
    r.poke(0x020400, 48);
    // 15.2: the GPC domain on its PLL at 27000 * 50 / 2 = 675 MHz, no final divider.
    r.poke(0x137100, 1);
    r.poke(0x137000, 0x00020001);
    r.poke(0x137004, 2 << 16 | 50 << 8 | 1);
    // 10.2: three PBDMAs answer the probe; the PFIFO and PBDMA status registers are write-one-to-clear (14.3).
    r.define(0x000204).on_write([&r](uint64_t v) { r.poke(0x000204, v & 7); });
    for (uint32_t offset : {0x002100u, 0x00259cu, 0x0025a0u, 0x040108u, 0x042108u, 0x044108u}) r.define(offset).write_one_to_clear();
    host.install();
  }
  // 0x02240c bit 1 clear and a VBIOS in the PROM window whose boot script POSTs the board.
  void unposted(bool with_image = true, bool with_init = true) {
    bar0.regs.poke(0x02240c, 0);
    if (with_image) bar0.prom = boot_script_image(kMarker, kMarkerValue, with_init);
  }
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces;
    s.registers = &mapper;
    s.time = &time;
    s.pci = &pci;
    s.interrupts = &lines;
    return s;
  }
  // PGRAPH answers as under NVIDIA's firmware (FakeFermiGraph); GF100's 4 GPCs with 4, 4, 4 and 3 TPCs and 6 ROPs by default.
  void with_pgraph(std::initializer_list<uint8_t> tpcs = {4, 4, 4, 3}, uint8_t rops = 6) { graph.install(tpcs, rops); }
  // The PMU model (after with_pgraph, when both are wanted): PMC 0x000100 carries PGRAPH's bit 12 and the PMU's bit 24.
  void with_pmu() {
    pmu.own_pmc_status = false;
    pmu.install();
    drivertest::RegisterModel& r = bar0.regs;
    r.define(0x000100).on_read([this, &r](uint64_t v) {
      return (v & ~uint64_t{0x01001000}) | (r.peek(0x400100) != 0 ? 0x1000u : 0u) | pmu.pmc_bit();
    });
  }
  // A device configuration as the registration builds it, for the tests that construct NvFermiDevice directly.
  hardware::nv_fermi::NvFermiDeviceConfig device_config() {
    hardware::nv_fermi::NvFermiDeviceConfig c;
    const hardware::nv_fermi::NvFermiBarInfo b0{kBar0Base, kBar0Bytes, false, false}, b1{kBar1Base, kBar1Bytes, true, true},
        b2{kBar2Base, kBar2Bytes, true, true};
    (void)hardware::nv_fermi::nvf_bar_layout(b0, b1, b2, &c.bars);
    c.bar1 = &bar1;
    c.instance_view = ByteView(bar0.vram.data() + kInstanceBase, kBar2Bytes);
    return c;
  }

  static constexpr uint32_t kMarker = 0x00b000, kMarkerValue = 0x5a5a1234;

  FakeFermiPci pci;
  FakeFermiBar0 bar0;
  drivertest::RegisterModel bar1;
  FakeFermiSpaces spaces;
  FakeFermiMapper mapper;
  FakeFermiHost host;
  FakeFermiGraph graph;
  FakeFermiPmu pmu;
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  drivertest::DmaArena arena;
};

}  // namespace nvfermitest
