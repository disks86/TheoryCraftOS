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

// Host tests only: a whole Ice Lake adapter with its display, for IntelIclDisplayTest. It joins the GT board of FakeIntelIclBoard.hpp
// and the display unit's Ice Lake display model (tests/FakeIntelDisplaySklDevice.hpp, read-only here) behind one BAR 0, the way the
// hardware has them (docs/Hardware/Intel/Gen11IceLake.md 5.1, 12.1):
//
//  - BAR 0's register half: the display engine's ranges (0x40000-0x8FFFF display core, pipes, transcoders, DDIs, combo PHY B, DMC;
//    0xC0000-0xCFFFF the south display; 0x160000-0x16FFFF combo PHY A/C, the Type-C FIA and MG PHYs) go to the display model, the rest
//    to the GT model. The PCODE mailbox (0x138124-0x13812F) is one mailbox shared by both: it is the GT model's until the display engine
//    is first touched (an access in 0x45000-0x51FFF: DC_STATE_EN, DBUF, DFSM/DSSM), then the display model's, whose PCODE answers the
//    CD clock handshake (a reading for the test: each model answers the commands of its own side).
//  - The master register 0x190010 is the GT model's, with bit 16 (display) set while the display model's DE_MISC or south IIR holds a bit;
//    DISPLAY_INT_CTL (0x44200) reports bits 22 (DE_MISC) and 23 (PCH) from those IIRs (14.1, 12.8). Both IIRs and SHOTPLUG_CTL_DDI's
//    status nibbles are write-one-to-clear.
//  - The aperture (BAR 2) through an IRegisterMapper: a window at BAR 2 + a GGTT address is the memory the GGTT entry there points at
//    (contiguous over the window, as the unit binds its scan-out), which is what the CPU reaches through the aperture.
//  - The OpRegion (FakeIntelDisplaySklOpRegion) lent at ASLS, the PCH's ISA bridge (Ice Point LP 0x3482) on the bus, DMC images from a
//    MemoryFirmwareSource.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "FakeIntelDisplaySklDevice.hpp"
#include "FakeIntelDisplaySklOpRegion.hpp"
#include "FakeIntelIclBoard.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace drivertest {

class FakeIntelIclBar0 final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint32_t kMaster = 0x190010, kDisplayIntCtl = 0x44200, kMiscIir = 0x44468, kSdeIir = 0xC4008, kShotplugDdi = 0xC4030;
  FakeIntelIclBar0(RegisterModel& gt, RegisterModel& display) : gt_(gt), display_(display) {
    for (const uint32_t iir : {kMiscIir, kSdeIir}) display_.define(iir).write_one_to_clear();
    display_.define(kShotplugDdi).write_one_to_clear(0x33333333u);
    display_.define(kDisplayIntCtl).on_read([this](uint64_t v) -> uint64_t { return (v & 0x80000000u) | display_levels(); });
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset == kMaster) return gt_.read(offset, bytes) | (display_levels() ? 1u << 16 : 0u);
    return route(offset).read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override { route(offset).write(offset, bytes, value); }
  uint64_t length() const override { return 8ull << 20; }

  bool display_phase() const { return display_phase_; }

 private:
  uint32_t display_levels() { return (display_.peek(kMiscIir) ? 1u << 22 : 0u) | (display_.peek(kSdeIir) ? 1u << 23 : 0u); }
  RegisterModel& route(uint64_t offset) {
    if (offset >= 0x45000 && offset < 0x52000) display_phase_ = true;
    const bool display = (offset >= 0x40000 && offset < 0x90000) || (offset >= 0xC0000 && offset < 0xD0000) ||
                         (offset >= 0x160000 && offset < 0x170000) || (display_phase_ && offset >= 0x138124 && offset < 0x138130);
    return display ? display_ : gt_;
  }
  RegisterModel& gt_;
  RegisterModel& display_;
  bool display_phase_ = false;
};

class FakeIntelIclDisplayBoard final : public hardware::driver::IRegisterSpaceSource, public hardware::IRegisterMapper {
 public:
  static constexpr uint64_t kAsls = 0x7A000000ull;

  explicit FakeIntelIclDisplayBoard(uint16_t device_id = 0x8A52)
      : board(device_id, 0, 3), bar0(board.gt.regs(), display.r), firmware(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()) {
    board.pci.isa_bridge = device_id >= 0x8A00 ? 0x3482 : 0x4B00;   // Ice Point LP; Mule Creek Canyon on Elkhart/Jasper Lake
  }

  // The OpRegion at ASLS with `vbt` in mailbox 4.
  void opregion_with_vbt(const std::vector<uint8_t>& vbt) {
    opregion.memory.put_bytes(0x400, vbt);
    board.pci.set(0xFC, static_cast<uint32_t>(kAsls));
  }
  void dmc_image(std::vector<uint8_t> image) {
    dmc = std::move(image);
    images[0] = hardware::driver::MemoryFirmwareSource::Image{"i915/icl_dmc_ver1_09.bin", ConstByteView(dmc.data(), dmc.size())};
    firmware = hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1));
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s = board.services();
    s.register_spaces = this;
    s.registers = map_aperture ? this : nullptr;
    s.firmware = &firmware;
    return s;
  }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    const uint64_t bar = board.pci.memory_bar(FakeIntelIclPci::kFunction, 0);
    if (physical == bar && bytes <= 8 * FakeIntelIclBoard::kMiB) return &bar0;
    if (physical == bar + 8 * FakeIntelIclBoard::kMiB && bytes <= 8 * FakeIntelIclBoard::kMiB) return &board.gtt;
    if (physical == kAsls && bytes <= 0x2000) return &opregion.memory;
    return nullptr;
  }

  // --- IRegisterMapper: the aperture.
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    std::lock_guard<std::mutex> g(m_);
    mapped.push_back({physical, length});
    const uint64_t aperture = board.pci.memory_bar(FakeIntelIclPci::kFunction, 2);
    if (refuse_map || physical < aperture || length == 0) return false;
    const uint64_t ggtt = physical - aperture;
    uint8_t* first = board.translate(ggtt);
    if (!first) return false;
    // The window must be one run of memory behind the GGTT (what the CPU sees through the aperture).
    for (uint64_t page = 4096; page < length; page += 4096) {
      if (board.translate(ggtt + page) != first + page) return false;
    }
    *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(first), length);
    return true;
  }
  bool combine_writes(uint64_t physical, uint64_t length) override {
    std::lock_guard<std::mutex> g(m_);
    combined.push_back({physical, length});
    return combine_ok;
  }

  FakeIntelIclBoard board;
  FakeIntelDisplaySklDevice display;
  FakeIntelIclBar0 bar0;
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
