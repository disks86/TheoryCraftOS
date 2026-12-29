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

// Host tests only: a whole Gen9 adapter with its display, for IntelSklDisplayTest. It joins the GT board of FakeIntelSklBoard.hpp and the
// display unit's display model (tests/FakeIntelDisplaySklDevice.hpp, read-only here) behind one BAR 0, the way the hardware has them
// (docs/Hardware/Intel/Gen9Skylake.md 4, 12, 14; DisplaySkylakeAndLater.md 5.1). Assumptions of this model:
//
//  1. BAR 0's register half: the display engine's ranges (0x40000-0x7FFFF display core, pipes, transcoders, DDIs, DPLLs, DMC; 0xC0000-
//     0xCFFFF the south display: hot plug, GMBUS, panel power) go to the display model, except the master (0x44200) and the GT banks
//     (0x44300-0x4433F), which are the GT model's (section 14), and the GVT-g PVINFO page (0x78000-0x78FFF, 15.8). Everything else, and the GGTT half, is the GT model's. The PCODE mailbox
//     (0x138124-0x13812F) is the GT model's until the display engine is first touched (an access in 0x45000-0x51FFF: DBUF_CTL,
//     DC_STATE_EN, DFSM), then the display model's, whose PCODE answers the CD clock handshake (each model answers its own side).
//  2. The master (section 14): bits 16-18 read 1 while pipe A-C's DE pipe IIR (0x44408 + 0x10 n) holds a bit, bit 20 for DE_PORT_IIR
//     (0x44448), bit 22 for DE_MISC_IIR (0x44468), bit 23 for SDEIIR (0xC4008), whatever the master enable; those IIRs are write-one-to-
//     clear, as are PCH_PORT_HOTPLUG's status bits (0xC4030).
//  3. Skylake DPLLs (DisplaySkylakeAndLater 12.4.1): DPLL_STATUS (0x6C060) reports DPLL n locked (bit 8n) while its enable bit (bit 31 of
//     LCPLL1_CTL 0x46010, LCPLL2_CTL 0x46014, WRPLL_CTL1 0x46040, WRPLL_CTL2 0x46060) is set.
//  4. The aperture (BAR 2) through an IRegisterMapper: a window at BAR 2 + a GGTT address is the memory the GGTT entry there points at
//     (contiguous over the window, as the unit binds its scan-out), which is what the CPU reaches through the aperture.
//  5. The OpRegion (FakeIntelDisplaySklOpRegion) lent at ASLS, the PCH's ISA bridge (Sunrise Point-LP 0x9D48) on the bus, DMC images from
//     a MemoryFirmwareSource.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "FakeIntelDisplaySklDevice.hpp"
#include "FakeIntelDisplaySklOpRegion.hpp"
#include "FakeIntelSklBoard.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace drivertest {

class FakeIntelSklBar0 final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint32_t kMaster = 0x44200, kPipeIir = 0x44408, kPortIir = 0x44448, kMiscIir = 0x44468, kSdeIir = 0xC4008;
  static constexpr uint32_t kHotplug = 0xC4030;
  FakeIntelSklBar0(RegisterModel& gt, RegisterModel& display) : gt_(gt), display_(display) {
    for (uint32_t pipe = 0; pipe < 3; ++pipe) display_.define(kPipeIir + 0x10 * pipe).write_one_to_clear();
    for (const uint32_t iir : {kPortIir, kMiscIir, kSdeIir}) display_.define(iir).write_one_to_clear();
    display_.define(kHotplug).write_one_to_clear(0x03030303u);
    // Assumption 3.
    display_.define(0x6C060).on_read([this](uint64_t) -> uint64_t {
      const uint32_t enables[4] = {0x46010, 0x46014, 0x46040, 0x46060};
      uint64_t locked = 0;
      for (uint32_t n = 0; n < 4; ++n) locked |= (display_.peek(enables[n]) >> 31) & 1u ? uint64_t{1} << (8 * n) : 0u;
      return locked;
    });
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset == kMaster) return gt_.read(offset, bytes) | display_levels();
    return route(offset).read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override { route(offset).write(offset, bytes, value); }
  uint64_t length() const override { return 16ull << 20; }

  bool display_phase() const { return display_phase_; }
  bool display_touched() const { return display_touched_; }

 private:
  uint32_t display_levels() {
    uint32_t level = 0;
    for (uint32_t pipe = 0; pipe < 3; ++pipe) level |= display_.peek(kPipeIir + 0x10 * pipe) ? 1u << (16 + pipe) : 0u;
    level |= display_.peek(kPortIir) ? 1u << 20 : 0u;
    level |= display_.peek(kMiscIir) ? 1u << 22 : 0u;
    level |= display_.peek(kSdeIir) ? 1u << 23 : 0u;
    return level;
  }
  RegisterModel& route(uint64_t offset) {
    if (offset >= 0x45000 && offset < 0x52000) display_phase_ = true;
    const bool gt_side = offset == kMaster || (offset >= 0x44300 && offset < 0x44340) || (offset >= 0x78000 && offset < 0x79000);
    const bool display = !gt_side && ((offset >= 0x40000 && offset < 0x80000) || (offset >= 0xC0000 && offset < 0xD0000) ||
                                            (display_phase_ && offset >= 0x138124 && offset < 0x138130));
    // The instance's look for a firmware framebuffer (the planes) is not "touching the display engine".
    if (display && !(offset >= 0x70000 && offset < 0x73000)) display_touched_ = true;
    return display ? display_ : gt_;
  }
  RegisterModel& gt_;
  RegisterModel& display_;
  bool display_phase_ = false;
  bool display_touched_ = false;
};

class FakeIntelSklDisplayBoard final : public hardware::driver::IRegisterSpaceSource, public hardware::IRegisterMapper {
 public:
  static constexpr uint64_t kAsls = 0x7A000000ull;
  static constexpr uint16_t kSunrisePointLp = 0x9D48;

  explicit FakeIntelSklDisplayBoard(uint16_t device_id = 0x1916, uint8_t revision = 0x07)
      : board(device_id, revision), bar0(board.bar0(), display.r),
        firmware(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()) {
    board.pci().isa_bridge = kSunrisePointLp;
  }

  // The OpRegion at ASLS with `vbt` in mailbox 4.
  void opregion_with_vbt(const std::vector<uint8_t>& vbt) {
    opregion.memory.put_bytes(0x400, vbt);
    board.pci().set32(0xFC, static_cast<uint32_t>(kAsls));
  }
  void dmc_image(const char* name, std::vector<uint8_t> image) {
    dmc = std::move(image);
    images[0] = hardware::driver::MemoryFirmwareSource::Image{name, ConstByteView(dmc.data(), dmc.size())};
    firmware = hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1));
  }

  hardware::driver::DriverServices services(bool with_interrupts = false) {
    hardware::driver::DriverServices s = board.services(with_interrupts);
    s.register_spaces = this;
    s.registers = map_aperture ? this : nullptr;
    s.firmware = &firmware;
    return s;
  }
  hardware::driver::DriverBindContext context(bool with_interrupts = false) {
    hardware::driver::DriverBindContext c;
    c.services = services(with_interrupts);
    c.pci_device = board.pci().info();
    return c;
  }

  // The memory behind a GGTT address (null: no valid entry, or outside the arena).
  uint8_t* translate(uint64_t ggtt) {
    const uint64_t entry = board.bar0().peek(0x800000 + (ggtt / 4096) * 8);
    if ((entry & 1u) == 0) return nullptr;
    const uint64_t address = (entry & 0x7FFFFFF000ull) + (ggtt & 0xFFFu);
    if (!board.arena().device_range_ok(address & ~0xFFFull, 4096)) return nullptr;
    return reinterpret_cast<uint8_t*>(address);
  }
  uint32_t* translate32(uint64_t ggtt) { return reinterpret_cast<uint32_t*>(translate(ggtt)); }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == FakeIntelSklPci::kBar0Base && bytes <= FakeIntelSklPci::kBar0Bytes) return &bar0;
    if (physical == kAsls && bytes <= 0x2000) return &opregion.memory;
    return nullptr;
  }

  // --- IRegisterMapper: the aperture.
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    std::lock_guard<std::mutex> g(m_);
    mapped.push_back({physical, length});
    if (refuse_map || physical < FakeIntelSklPci::kBar2Base || length == 0) return false;
    const uint64_t ggtt = physical - FakeIntelSklPci::kBar2Base;
    uint8_t* first = translate(ggtt);
    if (!first) return false;
    // The window must be one run of memory behind the GGTT (what the CPU sees through the aperture).
    for (uint64_t page = 4096; page < length; page += 4096) {
      if (translate(ggtt + page) != first + page) return false;
    }
    *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(first), length);
    return true;
  }
  bool combine_writes(uint64_t physical, uint64_t length) override {
    std::lock_guard<std::mutex> g(m_);
    combined.push_back({physical, length});
    return combine_ok;
  }

  FakeIntelSklBoard board;
  FakeIntelDisplaySklDevice display;
  FakeIntelSklBar0 bar0;
  FakeIntelDisplaySklOpRegion opregion;
  hardware::driver::MemoryFirmwareSource firmware;
  bool map_aperture = true, refuse_map = false, combine_ok = true;
  std::vector<std::pair<uint64_t, uint64_t>> mapped, combined;

 private:
  std::mutex m_;
  std::vector<uint8_t> dmc;
  hardware::driver::MemoryFirmwareSource::Image images[1];
};

}  // namespace drivertest
