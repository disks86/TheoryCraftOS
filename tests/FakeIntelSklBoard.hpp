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

// Host tests only: a whole Gen9 GPU for the driver instance, written from docs/Hardware/Intel/Gen9Skylake.md (sections 4, 7, 10, 15) and
// the PCI rules, not from the driver: the configuration space of 0:2.0 behind a hardware::IPciBus, the GT register model of
// FakeIntelSklGt as BAR 0 (lent through register_spaces at the BAR's address), a command streamer per engine that answers an ELSP
// submission through the status buffer, the DMA arena, the virtual clock and the interrupt lines; services() for a DriverHost.
//
// Assumptions of this model (in addition to those of FakeIntelSklGt):
//  1. Configuration space: 256 bytes of dwords. BAR 0 is a 64-bit 16 MiB BAR at 0xF0000000, BAR 2 a 64-bit prefetchable 256 MiB BAR at
//     0xE0000000; a BAR keeps what is written ANDed with its size mask, its type bits read-only. The status word (dword 0x04 bits 31:16)
//     is write-one-to-clear. GMCH control (0x50) says a 2 MiB GGTT and 64 MiB of stolen memory, BSM (0x5C) 0x7B800000. One MSI capability
//     (64-bit, id 5) at 0x90 whose enable bit sticks.
//  2. A command streamer (10.2, 10.3): the fourth ELSP dword (base + 0x230) submits; the model then finds the engine's status page from
//     HWS_PGA (base + 0x80) and the GGTT entry of that address (bits 38:12 the page, the arena's memory at that bus address), writes
//     two status-buffer entries (idle to active, then context complete | active to idle, both with the context ID = the element's upper
//     dword) after the current write pointer, stores the new pointer in status-page dword 0x1F, and raises the context-switch event (bit 8
//     of the engine's half of its bank). `hang(base)` makes it run forever (no entries). Every submission is recorded.
//  3. The timestamp clock: CTC_MODE (0xA26C) reads 2 << 1 (the crystal shifted by 1: 12 MHz on big core); LP parts read 3 << 1 (the 19.2 MHz crystal itself).
//  4. RP_STATE_CAP (0x145998) reads RP0 22, RP1 14, RPn 6 (50 MHz units, big core); LP's (0x138170) RP0 0x40 (bits 23:16), RP1 0x30, RPn 0x10. The pcode mailbox
//     answers every command with status 0 and DATA0 0x0E00 (an efficient frequency of 14 x 50 MHz).
//  5. `isa_bridge` (0: none): a PCH ISA bridge at 0:1F.0 (class 06, subclass 01) with that device ID, listed after the GPU; its
//     configuration space answers the IDs, the class and a zero subsystem, nothing else. Every other address reads the GPU's space.
//  6. `set_executor()`: a test's model of the command streamer runs each element first (FakeIntelSklRing.hpp); without one nothing in the
//     ring is executed.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelSklGt.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"

namespace drivertest {

class FakeIntelSklPci final : public hardware::IPciBus {
 public:
  static constexpr uint16_t kMsiCapability = 0x90;
  static constexpr uint64_t kBar0Base = 0xF0000000ull, kBar2Base = 0xE0000000ull;
  static constexpr uint64_t kBar0Bytes = 16ull << 20, kBar2Bytes = 256ull << 20;

  FakeIntelSklPci(uint16_t device_id, uint8_t revision) : device_id_(device_id) {
    space_[0x00] = (uint32_t{device_id} << 16) | 0x8086u;
    space_[0x08] = 0x03000000u | revision;
    space_[0x34] = kMsiCapability;
    space_[kMsiCapability] = (uint32_t{1u << 7} << 16) | 0x05;
    space_[0x50] = (0x02u << 8) | (1u << 6);   // 64 MiB stolen (code 2 x 32 MiB), GGTT code 1 (2 MiB)
    space_[0x5C] = 0x7B800001u;
    set_bar(0x10, 0x4, kBar0Bytes, kBar0Base);
    set_bar(0x18, 0xC, kBar2Bytes, kBar2Base);
  }

  void set_bar(uint32_t offset, uint32_t type_bits, uint64_t size, uint64_t base) {
    std::lock_guard<std::mutex> g(m_);
    bars_[offset] = Bar{type_bits, size, false};
    const uint64_t mask = size ? ~(size - 1) : 0;
    space_[offset] = (static_cast<uint32_t>(base & mask) & ~0xFu) | type_bits;
    if ((type_bits & 0x6) == 0x4) {
      bars_[offset + 4] = Bar{0, size, true};
      space_[offset + 4] = static_cast<uint32_t>(base >> 32);
    }
  }
  void set32(uint32_t offset, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    space_[offset] = value;
  }
  uint32_t get32(uint32_t offset) const {
    std::lock_guard<std::mutex> g(m_);
    const auto found = space_.find(offset);
    return found == space_.end() ? 0 : found->second;
  }
  uint16_t command() const { return static_cast<uint16_t>(get32(0x04)); }
  bool msi_enabled() const { return (get32(kMsiCapability) >> 16) & 1u; }
  hardware::PciDeviceInfo info() const { return hardware::PciDeviceInfo{{0, 2, 0}, 0x8086, device_id_, 0x03, 0x00, 0x00}; }

  static constexpr hardware::PciAddress kIsaBridge{0, 0x1F, 0};
  uint16_t isa_bridge = 0;
  bool dead = false;
  bool stuck_command = false;
  mutable uint32_t status = 0x0010;   // capabilities list (read-only in practice; written ones would clear it)
  mutable uint32_t status_clears = 0;

  const char* name() const override { return "fake-skl-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return isa_bridge ? 2 : 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index == 1 && isa_bridge) {
      *out = hardware::PciDeviceInfo{kIsaBridge, 0x8086, isa_bridge, 0x06, 0x01, 0x00};
      return true;
    }
    if (index != 0) return false;
    *out = info();
    return true;
  }
  static bool is_isa_bridge(hardware::PciAddress a) { return a.bus == kIsaBridge.bus && a.device == kIsaBridge.device && a.function == 0; }
  uint32_t read32(hardware::PciAddress address, uint16_t offset) const override {
    if (isa_bridge && is_isa_bridge(address)) {
      if (offset == 0x00) return (uint32_t{isa_bridge} << 16) | 0x8086u;
      if (offset == 0x08) return 0x06010000u;
      return 0;
    }
    std::lock_guard<std::mutex> g(m_);
    if (dead) return 0xFFFFFFFFu;
    const auto found = space_.find(offset);
    uint32_t value = found == space_.end() ? 0 : found->second;
    if (offset == 0x04) value = (value & 0xFFFFu) | (status << 16);
    return value;
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    if (isa_bridge && is_isa_bridge(address)) return;
    std::lock_guard<std::mutex> g(m_);
    if (dead) return;
    if (offset == 0x04) {
      status_clears |= (value >> 16) & status;
      status &= ~(value >> 16);
      if (!stuck_command) space_[0x04] = value & 0xFFFFu;
      return;
    }
    if (offset == kMsiCapability) {
      uint32_t control = ((value >> 16) & 1u) | (1u << 7);
      space_[offset] = (control << 16) | 0x05;
      return;
    }
    const auto bar = bars_.find(offset);
    if (bar != bars_.end()) {
      const uint64_t mask = ~(bar->second.size - 1);
      if (bar->second.upper) space_[offset] = value & static_cast<uint32_t>(mask >> 32);
      else space_[offset] = (value & static_cast<uint32_t>(mask) & ~0xFu) | bar->second.type_bits;
      return;
    }
    if (offset == 0x00 || offset == 0x08) return;   // read-only
    space_[offset] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    const uint32_t offset = 0x10 + 4u * index;
    const uint32_t low = get32(offset);
    if (low & 1u) return 0;
    uint64_t base = low & ~0xFu;
    if ((low & 6u) == 4u) base |= uint64_t{get32(offset + 4)} << 32;
    return base;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override { return id == 0x05 ? kMsiCapability : 0; }

 private:
  struct Bar {
    uint32_t type_bits;
    uint64_t size;
    bool upper;
  };
  uint16_t device_id_;
  mutable std::mutex m_;
  mutable std::map<uint32_t, uint32_t> space_;
  std::map<uint32_t, Bar> bars_;
};

class FakeIntelSklBoard final : public hardware::driver::IRegisterSpaceSource {
 public:
  struct Submission {
    uint32_t base;
    uint64_t descriptor;
  };

  FakeIntelSklBoard(uint16_t device_id, uint8_t revision)
      : identity_(skl_identity(device_id, revision)), pci_(device_id, revision), gt_(identity_), lines_(nullptr) {
    RegisterModel& bar0 = gt_.bar0();
    gt_.gtt_entries(1u << 18);
    gt_.interrupt_tree();
    gt_.reset_model();
    namespace wa = hardware::intel_skl::wa;
    for (uint32_t offset : {wa::kFfSliceCsChicken1, wa::kFfSliceCsChicken2, wa::kCsfeChicken1, wa::kCommonSliceChicken2, wa::kHalfSliceChicken7,
                            wa::kRowChicken, wa::kCacheMode1, wa::kHalfSliceChicken5, wa::kHdcChicken0, wa::kHalfSliceChicken3,
                            wa::kHalfSliceChicken2, wa::kCsChicken1, wa::kWmChicken3, wa::kGtMode, wa::kHalfSliceChicken1}) {
      gt_.masked(offset);
    }
    if (identity_.big_core()) {
      bar0.poke(0xA26C, 2u << 1);
      bar0.poke(0x145998, 22u | (14u << 8) | (6u << 16));
    } else {
      bar0.poke(0xA26C, 3u << 1);   // the crystal unshifted: 19.2 MHz
      bar0.poke(0x138170, (0x40u << 16) | (0x30u << 8) | 0x10u);
    }
    bar0.poke(0x1082C0, (0x7B800000u + 60u * (1u << 20)) | 1u);   // STOLEN_RESERVED: the top 4 MiB
    gt_.pcode([](uint32_t, uint32_t, uint32_t) { return FakeIntelSklGt::PcodeReply{0, 0x0E00}; });
    for (uint32_t base : {0x2000u, 0x22000u, 0x12000u, 0x1C000u, 0x1A000u}) wire_streamer(base);
  }

  // IRegisterSpaceSource: BAR 0 at its address.
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == FakeIntelSklPci::kBar0Base && bytes <= FakeIntelSklPci::kBar0Bytes) return &gt_.bar0();
    return nullptr;
  }

  hardware::driver::DriverServices services(bool with_interrupts = false) {
    hardware::driver::DriverServices s;
    s.allocator = &arena_;
    s.register_spaces = this;
    s.time = &gt_.time();
    s.pci = &pci_;
    s.interrupts = with_interrupts ? &lines_ : nullptr;
    return s;
  }
  hardware::driver::DriverBindContext context(bool with_interrupts = false) {
    hardware::driver::DriverBindContext c;
    c.services = services(with_interrupts);
    c.pci_device = pci_.info();
    return c;
  }

  void hang(uint32_t base) {
    std::lock_guard<std::mutex> g(m_);
    hung_.push_back(base);
  }
  void unhang(uint32_t base) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<uint32_t> kept;
    for (uint32_t h : hung_) {
      if (h != base) kept.push_back(h);
    }
    hung_ = kept;
  }
  // Assumption 6: what runs a submitted element before its status entries are written (the engine base, the element's descriptor).
  using Executor = std::function<void(uint32_t base, uint64_t descriptor)>;
  void set_executor(Executor executor) {
    std::lock_guard<std::mutex> g(m_);
    executor_ = std::move(executor);
  }
  // The CPU address behind a GGTT address (through the entries in BAR 0), or null when it is not mapped to arena memory.
  uint8_t* gtt_pointer(uint64_t ggtt, uint64_t bytes = 4) {
    const uint64_t entry = gt_.bar0().peek(0x800000 + (ggtt / 4096) * 8);
    if ((entry & 1u) == 0) return nullptr;
    const uint64_t address = (entry & 0x7FFFFFF000ull) + (ggtt & 0xFFF);
    if (!arena_.device_range_ok(address, bytes)) return nullptr;
    return reinterpret_cast<uint8_t*>(address);
  }
  std::vector<Submission> submissions() const {
    std::lock_guard<std::mutex> g(m_);
    return submissions_;
  }
  // A firmware framebuffer on pipe A: linear, `stride_bytes` per row, `height` rows, at GGTT `surface`, and its entries as the firmware
  // wrote them (pointing at stolen memory).
  void firmware_plane(uint32_t stride_bytes, uint32_t height, uint32_t surface) {
    RegisterModel& bar0 = gt_.bar0();
    bar0.poke(0x70180, 1u << 31);
    bar0.poke(0x70188, stride_bytes / 64);
    bar0.poke(0x70190, ((height - 1) << 16) | 1919u);
    bar0.poke(0x7019C, surface);
    const uint64_t pages = (uint64_t{stride_bytes} * height + 4095) / 4096;
    for (uint64_t i = 0; i < pages; ++i) bar0.poke(0x800000 + (surface / 4096 + i) * 8, (0x7B800000ull + i * 4096) | 1u);
  }

  const hardware::intel_skl::IntelSklIdentity& identity() const { return identity_; }
  FakeIntelSklPci& pci() { return pci_; }
  FakeIntelSklGt& gt() { return gt_; }
  RegisterModel& bar0() { return gt_.bar0(); }
  DmaArena& arena() { return arena_; }
  FakeInterruptLines& lines() { return lines_; }
  FakeDriverTime& time() { return gt_.time(); }

 private:
  void wire_streamer(uint32_t base) {
    gt_.bar0().define(base + 0x230).on_write([this, base](uint64_t v) {
      std::vector<uint32_t> words;
      bool hung = false;
      {
        std::lock_guard<std::mutex> g(m_);
        std::vector<uint32_t>& pending = elsp_[base];
        pending.push_back(static_cast<uint32_t>(v));
        if (pending.size() < 4) return;
        words = pending;
        pending.clear();
        for (uint32_t h : hung_) hung |= h == base;
        submissions_.push_back(Submission{base, (uint64_t{words[2]} << 32) | words[3]});
      }
      if (hung) return;
      run(base, words[2], (uint64_t{words[2]} << 32) | words[3]);
    });
  }
  // Assumption 2: the element runs to completion at once.
  void run(uint32_t base, uint32_t context_id, uint64_t descriptor) {
    Executor executor;
    {
      std::lock_guard<std::mutex> g(m_);
      executor = executor_;
    }
    if (executor) executor(base, descriptor);
    RegisterModel& bar0 = gt_.bar0();
    const uint64_t hws = bar0.peek(base + 0x80) & 0xFFFFF000u;
    const uint64_t entry = bar0.peek(0x800000 + (hws / 4096) * 8);
    if ((entry & 1u) == 0) return;   // the status page is not mapped: nothing written
    uint32_t* page = reinterpret_cast<uint32_t*>(entry & 0x7FFFFFF000ull);
    if (!arena_.device_range_ok(reinterpret_cast<uint64_t>(page), 4096)) return;
    uint32_t write = page[0x1F] % 6;
    const uint32_t events[2] = {1u << 0, (1u << 4) | (1u << 3)};
    for (uint32_t low : events) {
      write = (write + 1) % 6;
      page[0x10 + 2 * write] = low;
      page[0x11 + 2 * write] = context_id;
    }
    page[0x1F] = write;
    // The context-switch event of this engine (bank and half of section 14).
    struct Where {
      uint32_t base, bank, shift;
    };
    static constexpr Where kWhere[] = {{0x2000, 0, 0}, {0x22000, 0, 16}, {0x12000, 1, 0}, {0x1C000, 1, 16}, {0x1A000, 3, 0}};
    for (const Where& w : kWhere) {
      if (w.base == base) gt_.raise_gt(w.bank, (1u << 8) << w.shift);
    }
  }

  hardware::intel_skl::IntelSklIdentity identity_;
  FakeIntelSklPci pci_;
  FakeIntelSklGt gt_;
  DmaArena arena_;
  FakeInterruptLines lines_;
  mutable std::mutex m_;
  std::map<uint32_t, std::vector<uint32_t>> elsp_;
  std::vector<uint32_t> hung_;
  Executor executor_;
  std::vector<Submission> submissions_;
};

}  // namespace drivertest
