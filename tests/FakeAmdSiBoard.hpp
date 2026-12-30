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

// A whole GFX6 / GFX7 card for the AmdSi device tests, written from docs/Hardware/AMD/SouthernSeaIslands.md independently of the driver:
//   - PCI: configuration space with the command register and an MSI capability (64-bit), the BARs (registers, video memory, GFX7 doorbells);
//   - the register BAR (FakeAmdSiGpu) with a posted card (CONFIG_MEMSIZE, MC_VM_FB_LOCATION), a running memory controller (MC_SEQ_SUP_CNTL
//     run bit, 8.3), an idle SRBM;
//   - video memory (FakeAmdSiVram) behind BAR 0, where the GART table lives (context 0 is read through VM_CONTEXT0_PAGE_TABLE_BASE_ADDR);
//   - the CP (graphics ring and, on GFX6, the two compute rings): config / uconfig register writes, INDIRECT_BUFFER, EVENT_WRITE_EOP with
//     its interrupt as an IH entry (source 181, 14.2);
//   - the GFX7 MEC: the banked HQD registers and the doorbells of 6.5, SET_UCONFIG_REG;
//   - the copy engines (FakeAmdSiDma), whose TRAP becomes an IH entry (224 / 244);
//   - the IH (14.1): entries written into the ring through the GART, the write pointer and its write-back mirror; an SRBM read error
//     (source 96) for a read of a register the SRBM range does not have, while SRBM_INT_CNTL enables it;
//   - the MSI: every IH entry raises the message (when MSI is on in the capability) on FakeInterruptLines, after every model lock is
//     released;
//   - firmware files of the amdgpu set for the chip;
//   - a legacy video BIOS behind the ROM port, and on the APUs at the start of video memory (FakeAmdSiVbios.hpp), whose ASIC_Init sets
//     CONFIG_MEMSIZE to the board's size.
// The models run in the thread that writes the register (the driver's), as the hardware would answer it; the IH is read by the driver's
// work thread. Faults (an address the GART does not map) are counted.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiDma.hpp"
#include "FakeAmdSiFirmware.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVbios.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"

namespace amdsitest {

inline constexpr uint64_t kBoardRegisterBase = 0xF0000000;
inline constexpr uint64_t kBoardVramBase = 0xC0000000;
inline constexpr uint64_t kBoardDoorbellBase = 0xE0000000;
inline constexpr uint16_t kBoardMsiCapability = 0x50;

// The function's configuration space.
class BoardPci final : public hardware::IPciBus {
 public:
  const char* name() const override { return "fake amdsi board"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(mutex_);
    return offset < 256 && (offset & 3) == 0 ? config_[offset / 4] : 0xFFFFFFFFu;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(mutex_);
    if (offset >= 256 || (offset & 3) != 0) return;
    if (offset == 0x04) {
      config_[1] = (config_[1] & 0xFFFF0000u) | (value & 0xFFFFu);   // the status half is write-one-to-clear: nothing to clear here
      ++command_writes_;
      return;
    }
    if (offset == 0x08 || offset == 0x00) return;   // read-only
    if (offset == kBoardMsiCapability) {
      const uint32_t control = (value >> 16) & (msi_refuses ? ~1u : ~0u) & 0x0071u;   // enable and multiple-message enable are writable
      config_[offset / 4] = (config_[offset / 4] & 0xFF80FFFFu) | (control << 16);
      return;
    }
    config_[offset / 4] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    const auto found = bars.find(index);
    return found == bars.end() ? 0 : found->second;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override { return id == 0x05 && msi ? kBoardMsiCapability : 0; }

  void reset(uint16_t device, uint8_t revision) {
    std::lock_guard<std::mutex> g(mutex_);
    for (uint32_t& d : config_) d = 0;
    config_[0] = 0x1002u | uint32_t{device} << 16;
    config_[1] = 0x00100000u | 0x0003u;   // capabilities list; memory and I/O decoding as the firmware left them (no bus master)
    config_[2] = 0x03000000u | revision;
    config_[0x34 / 4] = kBoardMsiCapability;
    config_[kBoardMsiCapability / 4] = 0x05u | 0x0080u << 16;   // MSI, last capability, 64-bit
  }
  uint32_t command() const { return read32({}, 0x04) & 0xFFFF; }
  bool msi_enabled() const { return (read32({}, kBoardMsiCapability) >> 16) & 1; }
  uint32_t msi_data() const { return read32({}, kBoardMsiCapability + 12) & 0xFFFF; }
  uint64_t msi_address() const { return read32({}, kBoardMsiCapability + 4) | uint64_t{read32({}, kBoardMsiCapability + 8)} << 32; }

  hardware::PciDeviceInfo info{{3, 0, 0}, 0x1002, 0, 0x03, 0x00, 0x00};
  std::map<uint8_t, uint64_t> bars;
  bool msi = true;
  bool msi_refuses = false;   // the enable bit does not stick

 private:
  mutable std::mutex mutex_;
  mutable uint32_t config_[64] = {};
  mutable uint32_t command_writes_ = 0;
};

// The windows the device maps, by physical address.
class BoardSpaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    for (const Window& w : windows) {
      if (physical == w.physical && bytes <= w.space->length()) {
        ++opened;
        return w.space;
      }
    }
    return nullptr;
  }
  struct Window {
    uint64_t physical;
    hardware::driver::IRegisterSpace* space;
  };
  std::vector<Window> windows;
  int opened = 0;
};

// 7.4 step 3, display half, for chips with a display engine.
struct BoardDisplayStop final : hardware::amd_si::IAmdSiDisplayStop {
  bool stop() override {
    ++stops;
    return !refuse;
  }
  void resume() override { ++resumes; }
  void disable_vga_renderer() override { ++vga_off; }
  void mask_interrupts() override { ++masks; }
  bool refuse = false;
  int stops = 0, resumes = 0, vga_off = 0, masks = 0;
};

class FakeAmdSiBoard {
 public:

  FakeAmdSiBoard(hardware::amd_si::Chip chip, uint16_t device, uint64_t vram_bytes = 64ull << 20)
      : chip(chip),
        info(hardware::amd_si::chip_info(chip)),
        gfx7(info.generation == hardware::amd_si::Generation::Gfx7),
        gpu(gfx7 ? Gen::Gfx7 : Gen::Gfx6),
        vram(0, vram_bytes),
        doorbells("doorbell", 0x1000),
        dma(gpu.bar, vram, gfx7, vram_bytes),
        vram_bytes(vram_bytes) {
    pci.reset(device, 0);
    pci.info.device_id = device;
    pci.bars[static_cast<uint8_t>(hardware::amd_si::register_bar(info.generation))] = kBoardRegisterBase;
    pci.bars[hardware::amd_si::kFramebufferBar] = kBoardVramBase;
    if (gfx7) pci.bars[static_cast<uint8_t>(hardware::amd_si::doorbell_bar(info.generation))] = kBoardDoorbellBase;
    spaces.windows = {{kBoardRegisterBase, &gpu.bar}, {kBoardVramBase, &vram}, {kBoardDoorbellBase, &doorbells}};
    // A posted card: video memory size in MiB, the FB range 0 .. size - 1 in 16 MiB units (7.4), the MC running (8.3), GDDR5.
    gpu.bar.poke(0x5428, vram_bytes >> 20);
    gpu.bar.poke(0x2024, ((vram_bytes >> 24) - 1) << 16);
    gpu.bar.poke(0x28C8, 1);
    gpu.bar.poke(0x2A00, 0x50000300);
    // GFX6 RLC_STAT: graphics clock and power on, RLC idle (the GUI-idle wait of 15.1 passes).
    if (!gfx7) gpu.bar.poke(0xC34C, 0x6);
    // DMA_STATUS_REG / SDMA0_STATUS_REG of both engines (5.6 +0x34): idle (bit 0), so the 15.6 hang test sees a healthy card.
    gpu.bar.poke(0xD034, 1);
    gpu.bar.poke(0xD834, 1);
    install_cp();
    install_ih();
    if (gfx7) install_mec();
    dma.on_trap = [this](uint32_t engine) {
      // 14.2: GFX6 engine 0 is 224 and engine 1 244; GFX7 both are 224 with the engine in RINGID 1:0.
      post(gfx7 || engine == 0 ? 224 : 244, 0, gfx7 ? engine : 0);
    };
    add_firmware();
    VbiosSpec bios;
    bios.memsize_mib = static_cast<uint32_t>(vram_bytes >> 20);
    gpu.rom = build_vbios(bios);
    // An APU has no ROM port (AtomBios.md 7.1.1): its video BIOS is the copy the system firmware left at the start of the carve-out.
    if (info.apu) {
      for (size_t i = 0; i < gpu.rom.size(); ++i) vram.write(i, 1, gpu.rom[i]);
    }
    context.services.allocator = &arena;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.services.interrupts = &lines;
    context.pci_device = pci.info;
  }

  // --- the IH -----------------------------------------------------------------------------------------------------------------------
  // Writes one entry and raises the message. False when the ring is off or does not translate.
  bool post(uint32_t source, uint32_t data, uint32_t ring_id) {
    bool posted = false;
    {
      std::lock_guard<std::mutex> g(ih_mutex_);
      if (!drop_interrupts) posted = ih_post_locked(source, data, ring_id);
    }
    if (posted) {
      ++entries_posted;
      deliver();
    }
    return posted;
  }
  bool ih_enabled() { return (gpu.bar.peek(0x3E00) & 1) && (gpu.bar.peek(0x3E18) & 1); }

  // --- what the tests look at
  bool bus_master() const { return (pci.command() & 0x4) != 0; }
  bool cp_halted() { return (gpu.bar.peek(0x86D8) & 0x15000000u) == 0x15000000u; }
  bool vm_enabled() { return (gpu.bar.peek(0x1410) & 1) != 0; }

  hardware::amd_si::Chip chip;
  const hardware::amd_si::ChipInfo& info;
  bool gfx7;
  FakeAmdSiGpu gpu;
  FakeAmdSiVram vram;
  drivertest::RegisterModel doorbells;
  FakeAmdSiDma dma;
  uint64_t vram_bytes;
  BoardPci pci;
  BoardSpaces spaces;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{256ull << 20};
  drivertest::FakeInterruptLines lines;
  FirmwareFiles files;
  hardware::driver::MemoryFirmwareSource firmware_source = files.source();
  hardware::driver::DriverBindContext context;
  BoardDisplayStop display;

  // Knobs.
  std::atomic<bool> drop_interrupts{false};   // the IH writes nothing (an interrupt path that does not deliver)
  std::atomic<bool> cp_stalled{false}, cp_drop_fence{false}, cp_drop_scratch{false}, mec_stalled{false};
  std::atomic<int> entries_posted{0}, messages{0}, cp_faults{0}, mec_faults{0}, eop_interrupts{0};

  void use_firmware(bool on) { context.services.firmware = on ? &firmware_source : nullptr; }

  // 11.5: what each dispatch saw. `stream` is the CP ring (0-2) or 0x100 + the MEC queue's SRBM selection.
  struct Dispatch {
    uint32_t stream = 0;
    bool indirect = false;
    bool compute_bit = false;        // the header's shader-type bit
    uint32_t groups[3] = {};         // DISPATCH_DIRECT
    uint64_t arguments = 0;          // DISPATCH_INDIRECT: the argument address (SET_BASE 1 + offset, or the packet's own on the MEC)
    uint32_t initiator = 0;
    std::map<uint32_t, uint32_t> sh;   // SET_SH_REG state of the stream at the dispatch (byte offsets)
  };
  std::vector<Dispatch> dispatches() {
    std::lock_guard<std::mutex> g(record_mutex_);
    return dispatches_;
  }
  uint32_t config_value(uint32_t offset) { return static_cast<uint32_t>(gpu.bar.peek(offset)); }

 private:
  uint8_t* translate(uint64_t gpu_address) {
    const uint64_t table = gpu.bar.peek(0x153C) << 12;
    const uint64_t start = gpu.bar.peek(0x155C) << 12;
    if (gpu_address < start || table >= vram_bytes) return nullptr;
    const uint64_t entry = vram.peek64(table + ((gpu_address - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu_address & 0xFFF));
  }
  bool load(uint64_t gpu_address, uint32_t* out) {
    uint8_t* p = translate(gpu_address);
    if (!p) return false;
    memcpy(out, p, 4);
    return true;
  }
  bool store(uint64_t gpu_address, uint32_t value) {
    uint8_t* p = translate(gpu_address);
    if (!p) return false;
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);   // the device's write, seen by the driver's acquire loads
    return true;
  }

  void deliver() {
    if (!pci.msi_enabled()) return;
    const uint32_t data = pci.msi_data();
    if (data < 0x40) return;
    ++messages;
    (void)lines.raise(1000 + (data - 0x40));   // FakeInterruptLines hands out vector 0x40 + (number - 1000)
  }

  // --- 14.1 ---
  void install_ih() {
    // The driver resets the write pointer when it sets the ring up.
    gpu.bar.define(0x3E0C).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(ih_mutex_);
      ih_wptr_ = static_cast<uint32_t>(v) & ~3u;
      ih_overflow_ = false;
    });
    gpu.bar.define(0x3E00).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(ih_mutex_);
      if ((v & (1u << 31)) && ih_overflow_) {
        ih_overflow_ = false;
        publish_locked();
      }
    });
    // 18.6: a register the SRBM range does not have.
    gpu.bar.define(0xEFC).on_read([this](uint64_t) {
      if (gpu.bar.peek(0xEA0) & 1) (void)post(96, 0, 0);
      return uint64_t{0};
    });
  }
  bool ih_post_locked(uint32_t source, uint32_t data, uint32_t ring_id) {
    if (!((gpu.bar.peek(0x3E00) & 1) && (gpu.bar.peek(0x3E18) & 1))) return false;
    const uint64_t base = gpu.bar.peek(0x3E04) << 8;
    const uint32_t size = 4u << ((gpu.bar.peek(0x3E00) >> 1) & 0x1F);
    uint8_t* slot = translate(base + ih_wptr_);
    if (!slot) return false;
    const uint32_t words[4] = {source, data, ring_id, 0};
    memcpy(slot, words, sizeof(words));
    ih_wptr_ = (ih_wptr_ + 16) & (size - 1);
    if (ih_wptr_ == static_cast<uint32_t>(gpu.bar.peek(0x3E08))) ih_overflow_ = true;
    publish_locked();
    return true;
  }
  void publish_locked() {
    const uint32_t value = ih_wptr_ | (ih_overflow_ ? 1u : 0u);
    gpu.bar.poke(0x3E0C, value);
    if (gpu.bar.peek(0x3E00) & (1u << 8)) (void)store((gpu.bar.peek(0x3E10) << 32) | gpu.bar.peek(0x3E14), value);
  }

  // --- 7.8, 10.1 - 10.4: the CP ---
  struct RingRegs {
    uint32_t cntl, base, rptr_addr, rptr_addr_hi, wptr, rptr;
  };
  static constexpr RingRegs kRings[3] = {{0xC104, 0xC100, 0xC10C, 0xC110, 0xC114, 0x8700},
                                         {0xC184, 0xC180, 0xC188, 0xC18C, 0xC190, 0x86FC},
                                         {0xC198, 0xC194, 0xC19C, 0xC1A0, 0xC1A4, 0x86F8}};
  void install_cp() {
    gpu.bar.poke(0x86D8, 0x15000000);
    for (uint32_t i = 0; i < 3; ++i) {
      gpu.bar.define(kRings[i].wptr).on_write([this](uint64_t) { cp_run(); });
      gpu.bar.define(kRings[i].cntl).on_write([this, i](uint64_t) {
        std::lock_guard<std::recursive_mutex> g(cp_mutex_);
        cp_rptr_[i] = 0;
      });
    }
    gpu.bar.define(0x86D8).on_write([this](uint64_t) { cp_run(); });
  }
  void cp_run() {
    std::vector<uint32_t> interrupts;   // IH ring ids, posted after the CP lock is released
    {
      std::lock_guard<std::recursive_mutex> g(cp_mutex_);
      if (cp_stalled || (gpu.bar.peek(0x86D8) & 0x15000000u) != 0) return;
      const uint32_t rings = gfx7 ? 1 : 3;
      for (uint32_t i = 0; i < rings; ++i) {
        const RingRegs& r = kRings[i];
        const uint32_t cntl = static_cast<uint32_t>(gpu.bar.peek(r.cntl));
        const uint32_t words = (8u << (cntl & 0x3F)) / 4;
        uint64_t base = gpu.bar.peek(r.base) << 8;
        if (gfx7 && i == 0) base |= gpu.bar.peek(0xC2C4) << 40;
        const uint32_t wptr = static_cast<uint32_t>(gpu.bar.peek(r.wptr)) & (words - 1);
        std::vector<uint32_t> stream;
        for (uint32_t at = cp_rptr_[i]; at != wptr; at = (at + 1) & (words - 1)) {
          uint32_t w = 0;
          if (!load(base + 4ull * at, &w)) {
            ++cp_faults;
            break;
          }
          stream.push_back(w);
        }
        cp_execute(i, stream, false, interrupts);
        cp_rptr_[i] = wptr;
        gpu.bar.poke(r.rptr, wptr);
        if ((cntl & (1u << 27)) == 0) (void)store(gpu.bar.peek(r.rptr_addr) | (gpu.bar.peek(r.rptr_addr_hi) << 32), wptr);
      }
    }
    for (const uint32_t ring : interrupts) (void)post(181, 0, ring);
  }
  void cp_execute(uint32_t ring, const std::vector<uint32_t>& s, bool from_ib, std::vector<uint32_t>& interrupts) {
    size_t k = 0;
    while (k < s.size()) {
      const uint32_t h = s[k];
      if (h == 0x80000000u || h == 0xFFFF1000u) {   // GFX6 type-2 / GFX7 filler (10.1)
        ++k;
        continue;
      }
      if ((h >> 30) != 3) return;
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      const uint32_t op = (h >> 8) & 0xFF;
      if (k + 1 + n > s.size()) return;
      const std::vector<uint32_t> body(s.begin() + k + 1, s.begin() + k + 1 + n);
      k += 1 + n;
      record_packet(ring, h, body);
      if (op == 0x68 && !gfx7 && !cp_drop_scratch) {
        for (size_t i = 1; i < body.size(); ++i) gpu.bar.poke(0x8000 + 4 * (body[0] + static_cast<uint32_t>(i) - 1), body[i]);
      }
      if (op == 0x79 && gfx7 && !cp_drop_scratch) {
        for (size_t i = 1; i < body.size(); ++i) gpu.bar.poke(0x30000 + 4 * (body[0] + static_cast<uint32_t>(i) - 1), body[i]);
      }
      if ((op == 0x3F || op == 0x32) && !from_ib && body.size() >= 3) {
        const uint64_t at = (body[0] & ~3u) | (uint64_t{body[1] & 0xFFFF} << 32);
        const uint32_t len = body[2] & 0xFFFFF;
        std::vector<uint32_t> ib;
        for (uint32_t i = 0; i < len; ++i) {
          uint32_t w = 0;
          if (!load(at + 4ull * i, &w)) {
            ++cp_faults;
            return;
          }
          ib.push_back(w);
        }
        cp_execute(ring, ib, true, interrupts);
      }
      if (op == 0x47 && body.size() >= 4 && !cp_drop_fence) {
        const uint64_t at = body[1] | (uint64_t{body[2] & 0xFFFF} << 32);
        if ((body[2] >> 29) == 1 && !store(at, body[3])) ++cp_faults;
        if ((body[2] >> 24) & 3) {
          ++eop_interrupts;
          interrupts.push_back(ring);   // 14.2: GFX6 RINGID is the ring; the GFX7 graphics ring is ME 0 pipe 0 queue 0
        }
      }
    }
  }

  // --- 7.9: the GFX7 MEC ---
  static constexpr uint32_t kBankFirst = 0xC904, kBankLast = 0xC99C;
  static constexpr uint32_t kActive = 0xC91C, kPqBase = 0xC934, kPqBaseHi = 0xC938, kRptrReport = 0xC940, kRptrReportHi = 0xC944;
  static constexpr uint32_t kDoorbellControl = 0xC950, kPqControl = 0xC958, kDequeue = 0xC974;
  void install_mec() {
    for (uint32_t off = kBankFirst; off <= kBankLast; off += 4) {
      gpu.bar.define(off)
          .on_read([this, off](uint64_t) {
            std::lock_guard<std::mutex> g(mec_mutex_);
            return uint64_t{bank_[selected()][off]};
          })
          .on_write([this, off](uint64_t v) {
            std::lock_guard<std::mutex> g(mec_mutex_);
            const uint32_t key = selected();
            bank_[key][off] = static_cast<uint32_t>(v);
            // A dequeued queue, or one given a new ring, starts reading at 0.
            if (off == kDequeue && (v & 1) != 0) bank_[key][kActive] = 0, mec_rptr_[key] = 0;
            if ((off == kActive && (v & 1) == 0) || off == kPqBase) mec_rptr_[key] = 0;
          });
    }
    for (uint32_t slot = 0; slot < 0x400; ++slot) {
      doorbells.define(slot * 4).on_write([this, slot](uint64_t v) { ring_doorbell_outside(slot, static_cast<uint32_t>(v)); });
    }
  }
  uint32_t selected() { return static_cast<uint32_t>(gpu.bar.peek(0xE44)) & 0x7FF; }
  void ring_doorbell(uint32_t slot, uint32_t value) {
    std::lock_guard<std::mutex> g(mec_mutex_);
    if (mec_stalled || gpu.bar.peek(0x8234) != 0) return;   // CP_MEC_CNTL: both MECs running
    for (auto& [key, regs] : bank_) {
      const uint32_t bell = regs[kDoorbellControl];
      if ((regs[kActive] & 1) == 0 || (bell & (1u << 30)) == 0 || ((bell >> 2) & 0x1FFFFF) != slot) continue;
      const uint32_t words = (8u << (regs[kPqControl] & 0x3F)) / 4;
      const uint64_t base = (uint64_t{regs[kPqBase]} | uint64_t{regs[kPqBaseHi]} << 32) << 8;
      uint32_t& rptr = mec_rptr_[key];
      std::vector<uint32_t> s;
      for (uint32_t at = rptr; at != (value & (words - 1)); at = (at + 1) & (words - 1)) {
        uint32_t w = 0;
        if (!load(base + 4ull * at, &w)) {
          ++mec_faults;
          break;
        }
        s.push_back(w);
      }
      size_t k = 0;
      while (k < s.size()) {
        const uint32_t h = s[k];
        if (h == 0xFFFF1000u) {
          ++k;
          continue;
        }
        if ((h >> 30) != 3) break;
        const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
        const uint32_t op = (h >> 8) & 0xFF;
        if (k + count >= s.size()) break;
        const std::vector<uint32_t> body(s.begin() + static_cast<long>(k) + 1, s.begin() + static_cast<long>(k) + 1 + count);
        if (op == 0x79) {
          for (size_t i = 1; i < body.size(); ++i) gpu.bar.poke(0x30000 + 4 * (body[0] + static_cast<uint32_t>(i) - 1), body[i]);
        }
        // RELEASE_MEM (10.4): the data, and the end-of-pipe interrupt with ME / pipe / queue in RINGID (14.2).
        if (op == 0x49 && body.size() == 6 && !cp_drop_fence) {
          const uint64_t at = body[2] | uint64_t{body[3] & 0xFFFF} << 32;
          if ((body[1] >> 29) == 1 && !store(at, body[4])) ++mec_faults;
          if ((body[1] >> 24) & 3) {
            ++eop_interrupts;
            mec_interrupts.push_back(((key >> 2) & 3) << 5 | (key & 3) << 3 | ((key >> 8) & 7));
          }
        }
        record_mec.push_back({0x100 + key, h, body});
        k += 1 + count;
      }
      rptr = value & (words - 1);
      (void)store(regs[kRptrReport] | uint64_t{regs[kRptrReportHi]} << 32, rptr);
    }
  }
  // After the MEC lock: the recorded packets and the interrupts.
  void ring_doorbell_outside(uint32_t slot, uint32_t value) {
    ring_doorbell(slot, value);
    std::vector<MecPacket> packets;
    std::vector<uint32_t> interrupts;
    {
      std::lock_guard<std::mutex> g(mec_mutex_);
      packets.swap(record_mec);
      interrupts.swap(mec_interrupts);
    }
    for (const MecPacket& p : packets) record_packet(p.stream, p.header, p.body);
    for (const uint32_t ring : interrupts) (void)post(181, 0, ring);
  }
  struct MecPacket {
    uint32_t stream, header;
    std::vector<uint32_t> body;
  };
  std::vector<MecPacket> record_mec;
  std::vector<uint32_t> mec_interrupts;

  void add_firmware() {
    const std::string p = std::string("amdgpu/") + info.firmware + "_";
    if (!gfx7) {
      for (const char* n : {"pfp", "me", "ce"}) files.add(p + n + ".bin", firmware_container({1, 0, 0}, 8, 1, 0x100));
      files.add(p + "rlc.bin", firmware_container({1, 0, 0, 0, 0}, 8, 1, 0x400));
      files.add(p + "mc.bin", firmware_container({0, 0}, 8, 1, 0x500));
      files.add(p + "smc.bin", firmware_container({0x10000}, 8, 1, 0x600));
    } else {
      files.add(p + "pfp.bin", firmware_container({1, 2, 3}, 8, 1, 0x01000000));
      files.add(p + "me.bin", firmware_container({1, 1, 2}, 8, 1, 0x02000000));
      files.add(p + "ce.bin", firmware_container({1, 4, 4}, 8, 1, 0x03000000));
      files.add(p + "mec.bin", firmware_container({1, 0, 5}, 8, 1, 0x05000000));
      files.add(p + "mec2.bin", firmware_container({1, 6, 1}, 8, 1, 0x06000000));
      files.add(p + "rlc.bin", firmware_container({1, 0, 0, 0, 0}, 8, 1, 0x04000000));
      files.add(p + "sdma.bin", firmware_container({9, 1, 2, 3}, 8, 1, 0x07000000));
      if (!info.apu) {
        files.add(p + "mc.bin", firmware_container({0, 0}, 8, 1, 0x500));
        files.add(p + "smc.bin", firmware_container({0x20000}, 8, 1, 0x600));
      }
    }
    firmware_source = files.source();
  }

  // The SH state and SET_BASE 1 of every stream, and the dispatches.
  void record_packet(uint32_t stream, uint32_t header, const std::vector<uint32_t>& body) {
    const uint32_t op = (header >> 8) & 0xFF;
    std::lock_guard<std::mutex> g(record_mutex_);
    if (op == 0x76 && !body.empty()) {
      for (size_t i = 1; i < body.size(); ++i) sh_[stream][0xB000 + 4 * (body[0] + static_cast<uint32_t>(i) - 1)] = body[i];
    }
    if (op == 0x11 && body.size() >= 3 && body[0] == 1) base_[stream] = body[1] | uint64_t{body[2] & 0xFFFF} << 32;
    if ((op == 0x15 && body.size() == 4) || (op == 0x16 && (body.size() == 2 || body.size() == 3))) {
      Dispatch d;
      d.stream = stream;
      d.compute_bit = (header & 2) != 0;
      d.indirect = op == 0x16;
      if (op == 0x15) {
        for (int i = 0; i < 3; ++i) d.groups[i] = body[i];
        d.initiator = body[3];
      } else if (body.size() == 2) {
        d.arguments = base_[stream] + body[0];
        d.initiator = body[1];
      } else {
        d.arguments = body[0] | uint64_t{body[1] & 0xFFFF} << 32;
        d.initiator = body[2];
      }
      d.sh = sh_[stream];
      dispatches_.push_back(d);
    }
  }
  std::mutex record_mutex_;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> sh_;
  std::map<uint32_t, uint64_t> base_;
  std::vector<Dispatch> dispatches_;

  std::mutex ih_mutex_;
  uint32_t ih_wptr_ = 0;
  bool ih_overflow_ = false;
  std::recursive_mutex cp_mutex_;
  uint32_t cp_rptr_[3] = {};
  std::mutex mec_mutex_;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> bank_;
  std::map<uint32_t, uint32_t> mec_rptr_;
};

}  // namespace amdsitest
