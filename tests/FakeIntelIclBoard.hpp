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

// Host tests only: a whole Gen11 adapter for the GT and instance tests, written from docs/Hardware/Intel/Gen11IceLake.md (not from the
// unit's code), on the GT register model of tests/FakeIntelIclGt.hpp and the engine model of tests/FakeIntelIclEngine.hpp.
//
//  - FakeIntelIclPci: one PCI function (00:02.0) with a 256-byte configuration space. BAR 0 is a 64-bit memory BAR of 16 MiB, BAR 2 a
//    64-bit prefetchable BAR of `aperture` bytes; a BAR keeps only the address bits its size allows (the sizing protocol), the high
//    dword of a 64-bit BAR below 4 GiB keeps every bit; BARs 4 and 5 read 0. The status half of dword 0x04 is read-only (capability list bit set). The
//    capability list holds one MSI capability (64-bit, no per-vector masking) at 0x90. GMCH control at 0x50, BDSM at 0xC0/0xC4 (4).
//  - FakeIntelIclBoard: the GT (fuses, clocks, CXT_SIZE, stolen reserved), the GTT window (FakeIntelMemGtt: 8-byte entries, bits 38:12
//    the page, bit 0 present), the engines of the topology with a command streamer, and the register windows a DriverHost borrows.
//
// The command streamer (a reading of 10.2, 10.4, 10.6 and the Commands companion): on an execlist load, element 0's LRCA (descriptor
// bits 31:12) is looked up through the GGTT; the register state page (the image's second page) names RING_START, RING_HEAD and
// RING_TAIL as (offset, value) pairs; the ring is walked from HEAD to TAIL, executing the post-sync writes of PIPE_CONTROL (DW1 bits
// 15:14 = 1, DW2/DW3 the address, DW4 the value) and MI_FLUSH_DW (DW0 bits 15:14 = 1, DW1/DW2 the address, DW3 the value) and
// MI_STORE_DATA_IMM, and counting MI_USER_INTERRUPT (with "store data index", bit 21, the address is an offset into the context's own
// status page, the image's first page); every other command is skipped by its length (MI opcodes below 0x10 one dword,
// others bits 7:0 + 2, MI_FLUSH_DW bits 5:0 + 2; 2D and 3D bits 7:0 + 2). HEAD is then written back as TAIL, and the CSB reports the load running and element
// 0 complete (idle when element 1 is empty). An engine in `hung` takes the load and never reports anything. The engine's status page
// is the HWS_PGA (base + 0x80) page.
#pragma once
#include <stdint.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelIclEngine.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"

namespace drivertest {

class FakeIntelIclPci final : public hardware::IPciBus {
 public:
  static constexpr hardware::PciAddress kFunction{0, 2, 0};
  static constexpr hardware::PciAddress kIsaBridge{0, 31, 0};   // the PCH's LPC/eSPI bridge (only with `isa_bridge`)
  static constexpr uint16_t kMsi = 0x90;

  FakeIntelIclPci(uint16_t device_id, uint8_t revision, uint64_t bar0, uint64_t aperture, uint16_t gmch, uint64_t bdsm)
      : aperture_(aperture) {
    set(0x00, 0x8086u | (uint32_t{device_id} << 16));
    set(0x04, 0x00100000u);                                  // status: capability list; command: decoding off
    set(0x08, 0x03000000u | revision);                       // VGA-compatible display controller
    set(0x10, static_cast<uint32_t>(bar0) | 0x4u);           // 64-bit memory
    set(0x14, static_cast<uint32_t>(bar0 >> 32));
    set(0x18, 0xC000000Cu);                                  // 64-bit prefetchable
    set(0x1C, 0);
    set(0x34, kMsi);
    set(0x50, gmch);
    set(0xC0, static_cast<uint32_t>(bdsm));
    set(0xC4, static_cast<uint32_t>(bdsm >> 32));
    set(kMsi, 0x00800005u);                                  // MSI, 64-bit, last capability
  }

  const char* name() const override { return "fake-intel-icl-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return isa_bridge != 0 ? 2 : 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index == 1 && isa_bridge != 0) {
      *out = hardware::PciDeviceInfo{kIsaBridge, 0x8086, isa_bridge, 0x06, 0x01, 0x00};
      return true;
    }
    if (index != 0) return false;
    *out = info();
    return true;
  }
  hardware::PciDeviceInfo info() const {
    const uint32_t ids = get(0);
    return hardware::PciDeviceInfo{kFunction, static_cast<uint16_t>(ids), static_cast<uint16_t>(ids >> 16), 0x03, 0x00, 0x00};
  }
  uint32_t read32(hardware::PciAddress address, uint16_t offset) const override {
    if (isa_bridge != 0 && address.bus == kIsaBridge.bus && address.device == kIsaBridge.device && address.function == kIsaBridge.function) {
      if (offset == 0x00) return 0x8086u | (uint32_t{isa_bridge} << 16);
      if (offset == 0x08) return 0x06010000u;
      if (offset == 0x2C) return isa_subsystem;
      return 0;
    }
    if (!same(address) || offset > 252 || (offset & 3)) return 0xFFFFFFFFu;
    std::lock_guard<std::mutex> g(m_);
    ++reads;
    return dead ? 0xFFFFFFFFu : space_[offset / 4];
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    if (!same(address) || offset > 252 || (offset & 3)) return;
    std::lock_guard<std::mutex> g(m_);
    writes.push_back({offset, value});
    uint32_t& slot = space_[offset / 4];
    switch (offset) {
      case 0x00: case 0x08: case 0x34: case 0x20: case 0x24: return;   // read-only (BARs 4 and 5 are not implemented)
      case 0x04: slot = (slot & 0xFFFF0000u) | (value & (command_mask & 0xFFFFu)); return;
      case 0x10: slot = (value & ~uint32_t{kBar0Bytes - 1}) | 0x4u; return;
      case 0x18: slot = (value & ~static_cast<uint32_t>(aperture_ - 1)) | 0xCu; return;
      case 0x14: case 0x1C: slot = value; return;
      default: slot = value; return;
    }
  }
  uint64_t memory_bar(hardware::PciAddress address, uint8_t index) const override {
    if (!same(address) || (index != 0 && index != 2)) return 0;
    std::lock_guard<std::mutex> g(m_);
    const uint32_t low = space_[(0x10 + 4 * index) / 4], high = space_[(0x14 + 4 * index) / 4];
    return (uint64_t{high} << 32) | (low & ~0xFu);
  }
  uint16_t find_capability(hardware::PciAddress address, uint8_t id) const override {
    if (!same(address)) return 0;
    std::lock_guard<std::mutex> g(m_);
    if (no_msi) return 0;
    return id == 5 ? kMsi : 0;
  }

  uint32_t get(uint16_t offset) const {
    std::lock_guard<std::mutex> g(m_);
    return space_[offset / 4];
  }
  void set(uint16_t offset, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    space_[offset / 4] = value;
  }
  uint16_t command() const { return static_cast<uint16_t>(get(0x04)); }
  uint32_t msi_control() const { return get(kMsi) >> 16; }

  static constexpr uint64_t kBar0Bytes = 16ull << 20;
  uint32_t command_mask = 0x0000FFFFu;   // command bits that stick (0: decoding never switches on)
  bool no_msi = false;
  bool dead = false;
  uint16_t isa_bridge = 0;          // the PCH's ISA bridge device ID at 00:1f.0 (0: none on the bus)
  uint32_t isa_subsystem = 0;
  mutable uint64_t reads = 0;
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;

 private:
  static bool same(hardware::PciAddress a) { return a.bus == kFunction.bus && a.device == kFunction.device && a.function == kFunction.function; }
  uint64_t aperture_;
  mutable std::mutex m_;
  mutable uint32_t space_[64] = {};
};

class FakeIntelIclBoard final : public hardware::driver::IRegisterSpaceSource {
 public:
  static constexpr uint64_t kBar0 = 0xA0000000ull;
  static constexpr uint64_t kMiB = 1ull << 20;
  static constexpr uint64_t kStolenBase = 0x7B800000ull;

  // `ggms` 1: a 2 MiB GTT (256 Ki entries, 1 GiB of GGTT); 3: 8 MiB (the whole window).
  explicit FakeIntelIclBoard(uint16_t device_id = 0x8A52, uint32_t vv = 0, uint32_t ggms = 1, uint64_t arena_bytes = 256ull << 20)
      : device(make(device_id)), gt(device.mem), engines(gt), gtt((ggms == 3 ? 8 : 2) * kMiB / 8, 8), arena(arena_bytes),
        pci(device_id, device_id >= 0x8A00 ? 7 : 1, kBar0, 256 * kMiB, static_cast<uint16_t>((2u << 8) | (ggms << 6)), kStolenBase | 1),
        config(pci, FakeIntelIclPci::kFunction) {
    using namespace hardware::intel_icl;
    const bool icl = device.platform() == IclPlatform::IceLake;
    gt.fuses(vv, 1, icl ? 0 : 0xF0, 0, 0);
    // Masked and multicast registers the workarounds write (16.1 to 16.3; as tests/IntelIclEngineTest.cpp).
    for (uint32_t offset : {0x2090u, 0x20D4u, 0x20ECu, 0x20E0u, 0x2580u, 0x7000u}) gt.masked(offset);
    for (uint32_t offset : {0xE18Cu, 0xE5F4u, 0xE420u, 0xE48Cu}) {
      gt.masked(offset);
      gt.multicast(offset);
    }
    for (uint32_t offset : {0xB118u, 0xB140u}) gt.multicast(offset, true);
    auto& r = gt.regs();
    r.poke(0xA26C, 0);                          // CTC_MODE: the crystal
    r.poke(0xD00, (1u << 3) | (2u << 1));       // RPM_CONFIG0: 19.2 MHz, shift 2
    r.poke(0x21A8, 200u << 16);                 // CXT_SIZE: 200 lines of render state
    const uint64_t reserved = (kStolenBase + 60 * kMiB) | (2u << 7) | 1;   // STOLEN_RESERVED: the top 4 MiB
    r.poke(0x1082C0, static_cast<uint32_t>(reserved));
    r.poke(0x1082C4, static_cast<uint32_t>(reserved >> 32));
    IclFuses fuses;
    fuses.vebox_vdbox_disable = vv;
    fuses.subslice_disable = icl ? 0 : 0xF0;
    (void)decode_topology(device.platform(), fuses, &topology);
    for (uint32_t i = 0; i < kIclEngineCount; ++i) {
      const IclEngine e = static_cast<IclEngine>(i);
      if (!topology.has(e)) continue;
      const IclEngineInfo& info = engine_info(e);
      auto& engine = engines.add(info.base, nullptr, info.engine_class == hardware::intel_mem::EngineClass::VideoEnhance);
      engine.on_load = [this](FakeIntelIclEngines::Engine& en, const FakeIntelIclEngines::Load& load) { run(en, load); };
    }
  }

  static hardware::intel_icl::IclDevice make(uint16_t id) {
    hardware::intel_icl::IclDevice d;
    (void)hardware::intel_icl::identify(0x8086, id, id >= 0x8A00 ? 7 : 1, &d);
    return d;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.time = &gt.rig.time;
    s.pci = &pci;
    s.register_spaces = this;
    return s;
  }

  // --- IRegisterSpaceSource: BAR 0's two halves.
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    const uint64_t bar = pci.memory_bar(FakeIntelIclPci::kFunction, 0);
    if (refuse_windows) return nullptr;
    if (physical == bar && bytes <= 8 * kMiB) return &gt.regs();
    if (physical == bar + 8 * kMiB && bytes <= 8 * kMiB) return &gtt;
    return nullptr;
  }

  // The interrupt tree (as tests/IntelIclInterruptsTest.cpp, readings of 5.3 and 14.3): GT_INTR_DW0/1 and INTR_IDENTITY are
  // write-one-to-clear, a selector write makes that bit's identity valid at once, the master register shows the pending GT banks and
  // its enable bit as last written. With it on, a run on RCS0 or BCS0 raises their user interrupt (bank 0 bits 0 and 15).
  void enable_interrupt_model() {
    auto& r = gt.regs();
    interrupt_model_ = true;
    for (uint32_t bank = 0; bank < 2; ++bank) {
      r.define(0x190018 + 4 * bank).write_one_to_clear();
      r.define(0x190060 + 4 * bank).write_one_to_clear();
      r.define(0x190070 + 4 * bank).on_write([this, bank](uint64_t v) {
        if (v == 0) return;
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(static_cast<uint32_t>(v)));
        std::lock_guard<std::mutex> g(irq_mutex_);
        gt.regs().poke(0x190060 + 4 * bank, (1u << 31) | identities_[bank * 32 + bit]);
      });
    }
    r.define(0x190010).on_write([this](uint64_t v) { master_enable_ = (v & (1u << 31)) != 0; }).on_read([this](uint64_t) -> uint64_t {
      uint32_t v = master_enable_ ? (1u << 31) : 0;
      if (gt.regs().peek(0x190018)) v |= 1u;
      if (gt.regs().peek(0x19001C)) v |= 2u;
      return v;
    });
  }
  // An engine event: the bank bit plus the identity the selector will show (instance from bit 20, class from bit 16, events 15:0).
  void raise(uint32_t bank, uint32_t bit, uint32_t engine_class, uint32_t instance, uint32_t events) {
    std::lock_guard<std::mutex> g(irq_mutex_);
    identities_[bank * 32 + bit] = (instance << 20) | (engine_class << 16) | events;
    gt.regs().poke(0x190018 + 4 * bank, gt.regs().peek(0x190018 + 4 * bank) | (1u << bit));
  }

  // The host pointer behind a GGTT address (null when it is not mapped).
  uint8_t* translate(uint64_t ggtt) {
    const uint64_t index = ggtt >> 12;
    if (index >= gtt.length() / 8) return nullptr;
    const uint64_t entry = gtt.entry(index);
    if ((entry & 1) == 0) return nullptr;
    return reinterpret_cast<uint8_t*>((entry & 0x7FFFFFF000ull) + (ggtt & 0xFFF));
  }
  uint32_t* translate32(uint64_t ggtt) { return reinterpret_cast<uint32_t*>(translate(ggtt)); }

  // The engine (by MMIO base) that a load ran on, how many loads ran to completion, user interrupts seen.
  std::set<uint32_t> hung;
  std::atomic<uint32_t> runs{0}, user_interrupts{0}, post_writes{0}, bad_commands{0};
  bool refuse_windows = false;

  hardware::intel_icl::IclDevice device;
  FakeIntelIclGt gt;
  FakeIntelIclEngines engines;
  FakeIntelMemGtt gtt;
  DmaArena arena;
  FakeIntelIclPci pci;
  hardware::intel_icl::IntelIclPciConfig config;   // the unit's view of the configuration space
  hardware::intel_icl::IclTopology topology;

 private:
  static constexpr uint32_t kStoreIndex = 1u << 21;   // MI_FLUSH_DW DW0, PIPE_CONTROL DW1: the address is an offset in the status page

  void write_post(uint64_t address, uint32_t value) {
    if (uint32_t* p = translate32(address & 0xFFFFFFFCull)) {
      __atomic_store_n(p, value, __ATOMIC_RELEASE);
      ++post_writes;
    } else {
      ++bad_commands;
    }
  }

  void run(FakeIntelIclEngines::Engine& engine, const FakeIntelIclEngines::Load& load) {
    std::lock_guard<std::mutex> g(run_mutex_);
    auto& r = gt.regs();
    engine.page = translate32(r.peek(engine.base + 0x80) & 0xFFFFF000u);
    if (!engine.page || hung.count(engine.base)) return;
    const uint64_t context = load.element0 & 0xFFFFF000u;   // the per-process status page: the image's first page
    uint32_t* state = translate32(context + 4096);
    if (!state) {
      ++bad_commands;
      return;
    }
    uint32_t* head = nullptr;
    uint32_t tail = 0, start = 0;
    for (uint32_t i = 1; i + 1 < 0x60; ++i) {
      if (state[i] == engine.base + 0x34) head = &state[i + 1];
      if (state[i] == engine.base + 0x30) tail = state[i + 1];
      if (state[i] == engine.base + 0x38) start = state[i + 1];
    }
    uint32_t* ring = translate32(start);
    const uint32_t ring_bytes = ring_size;
    if (!head || !ring) {
      ++bad_commands;
      return;
    }
    uint32_t at = (*head & 0x1FFFFC) % ring_bytes;
    tail %= ring_bytes;
    auto word = [&](uint32_t n) { return ring[((at + 4 * n) % ring_bytes) / 4]; };
    uint32_t guard = 0;
    while (at != tail && guard++ < 100000) {
      const uint32_t h = word(0);
      const uint32_t type = h >> 29;
      uint32_t length = 1;
      if (type == 0) {
        const uint32_t opcode = (h >> 23) & 0x3F;
        if (opcode >= 0x10) length = (h & (opcode == 0x26 ? 0x3F : 0xFF)) + 2;   // MI_FLUSH_DW's bits 7:6 are flags
        if (opcode == 0x02) ++user_interrupts;
        if (opcode == 0x20) write_post(word(1) | (uint64_t{word(2)} << 32), word(3));          // MI_STORE_DATA_IMM
        if (opcode == 0x26 && ((h >> 14) & 3) == 1) {                                          // MI_FLUSH_DW
          const uint64_t address = (word(1) & ~7u) | (uint64_t{word(2)} << 32);
          write_post((h & kStoreIndex) ? context + (address & 0xFFC) : address, word(3));
        }
      } else if (type == 2 || type == 3) {
        length = (h & 0xFF) + 2;
        if ((h & 0xFFFF0000u) == 0x7A000000u && ((word(1) >> 14) & 3) == 1) {
          const uint64_t address = (word(2) & ~3u) | (uint64_t{word(3)} << 32);
          write_post((word(1) & kStoreIndex) ? context + (address & 0xFFC) : address, word(4));
        }
      } else {
        ++bad_commands;
        break;
      }
      at = (at + 4 * length) % ring_bytes;
    }
    *head = tail;
    ++runs;
    engines.promote_load(engine.base, load);
    engines.complete(engine.base, load.element0, load.element1 == 0);
    if (interrupt_model_ && engine.base == 0x2000) raise(0, 0, 0, 0, 0x0001);
    if (interrupt_model_ && engine.base == 0x22000) raise(0, 15, 3, 0, 0x0001);
  }

 public:
  uint32_t ring_size = 16 * 1024;

 private:
  std::mutex run_mutex_;
  std::mutex irq_mutex_;
  uint32_t identities_[64] = {};
  std::atomic<bool> master_enable_{false};
  bool interrupt_model_ = false;
};

}  // namespace drivertest
