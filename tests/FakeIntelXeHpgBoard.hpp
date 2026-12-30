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

// Host tests only: a whole Xe-HPG / Xe-LPG card for the device and registration tests (DriverArchitecture.md 7.2): the configuration
// space (FakeIntelXeHpgPci.hpp), BAR 0 (FakeIntelXeHpgGt.hpp) with the interrupt tree (FakeIntelXeHpgIrq.hpp) and the reset registers
// (FakeIntelXeHpgReset.hpp) and the execlist port (FakeIntelXeHpgExeclist.hpp) of every engine, the GGTT half of BAR 0, the BAR 2 window the scratch page is cleared through, the DMA arena,
// the interrupt lines and the clock. services() lends the models through IRegisterSpaceSource, so that the unit finds its windows as in
// the kernel (DriverArchitecture.md 3.14).
//
// Assumptions of this harness (besides those of the models it wires):
//  - BAR 0 is 16 MiB at kBar0 and BAR 2 at kBar2 with the size the test gives (DG2: local memory, the small-BAR case with 256 MiB;
//    Meteor Lake: the stolen window);
//  - a window is lent only for exactly the ranges the unit asks for: the 4 MiB register half, the 8 MiB GGTT half, and 64 KiB pages of
//    BAR 2 (any other request is refused and counted in `refused_windows`);
//  - the package temperature reads 55 degrees and the power units are the reset values of a DG2 card (15.6).
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelXeHpgExeclist.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "FakeIntelXeHpgIrq.hpp"
#include "FakeIntelXeHpgPci.hpp"
#include "FakeIntelXeHpgReset.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "RegisterModel.hpp"

namespace xehpgtest {

class FakeXeHpgBoard {
 public:
  static constexpr uint64_t kBar0 = 0x2000000000ull, kBar0Bytes = 16ull << 20;
  static constexpr uint64_t kBar2 = 0x4000000000ull;

  // `device_id` 0x56A0 (DG2-G10) or a Meteor Lake ID; `bar2_bytes` the size of BAR 2.
  FakeXeHpgBoard(uint16_t device_id, uint64_t bar2_bytes)
      : bar0(time), irq(bar0.regs), pci(device_id, kBar0, kBar0Bytes, kBar2, bar2_bytes), gtt("gtt", 8ull << 20), spaces_(*this),
        primary_reset(bar0.regs, 0), media_reset(bar0.regs, kMedia), execlists(bar0.regs, gtt) {
    const bool mtl = device_id >= 0x7D00;
    if (mtl) {
      bar0.configure_mtl();
      // The media GT's engines: VCS0, VCS2, VECS0 (configure_mtl); the primary GT's RCS0, BCS0, CCS0.
      for (auto [base, bit] : {std::pair<uint32_t, uint32_t>{0x2000, 1u << 1}, {0x22000, 1u << 2}, {0x1a000, 1u << 1}}) {
        primary_reset.add_engine(base, bit);
        execlists.install(base, base);
      }
      for (auto [base, bit] : {std::pair<uint32_t, uint32_t>{kMedia + 0x1c0000, 1u << 5}, {kMedia + 0x1d0000, 1u << 7},
                               {kMedia + 0x1c8000, 1u << 13}}) {
        media_reset.add_engine(base, bit);
        // The media GT's engine registers are not moved by 0x380000 (only its GT registers below 0x40000 are, 3.3).
        execlists.install(base - kMedia, base - kMedia);
      }
    } else {
      bar0.configure_dg2_g10();
      for (auto [base, bit] : {std::pair<uint32_t, uint32_t>{0x2000, 1u << 1}, {0x22000, 1u << 2}, {0x1a000, 1u << 1},
                               {0x1c0000, 1u << 5}, {0x1d0000, 1u << 7}, {0x1c8000, 1u << 13}, {0x1d8000, 1u << 14}}) {
        primary_reset.add_engine(base, bit);
        execlists.install(base, base);
      }
      bar0.regs.poke(0x145978, 55);   // PACKAGE_TEMPERATURE
    }
    pci.has_msi = true;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.pci = &pci;
    return s;
  }
  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo out{};
    (void)pci.pci_device(0, &out);
    return out;
  }
  // The scratch window the unit cleared (null before it asked for one).
  drivertest::RegisterModel* bar2_page(uint64_t offset) {
    auto found = pages_.find(offset);
    return found == pages_.end() ? nullptr : found->second.get();
  }
  uint32_t refused_windows = 0;
  bool refuse_bar2 = false;

  drivertest::FakeDriverTime time;
  FakeXeHpgBar0 bar0;
  FakeXeHpgIrq irq;
  FakeXeHpgPci pci;
  drivertest::RegisterModel gtt;
  drivertest::DmaArena arena{256ull << 20};
  drivertest::FakeInterruptLines lines;

 private:
  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeXeHpgBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical == kBar0 && bytes == (4ull << 20)) return &board_.bar0.regs;
      if (physical == kBar0 + (8ull << 20) && bytes == (8ull << 20)) return &board_.gtt;
      if (!board_.refuse_bar2 && physical >= kBar2 && bytes == 64 * 1024) {
        std::unique_ptr<drivertest::RegisterModel>& page = board_.pages_[physical - kBar2];
        if (!page) {
          page = std::make_unique<drivertest::RegisterModel>("bar2 page", bytes);
          for (uint64_t o = 0; o < bytes; o += 8) page->poke(o, 0xA5A5A5A5A5A5A5A5ull);   // what the memory held before
        }
        return page.get();
      }
      ++board_.refused_windows;
      return nullptr;
    }

   private:
    FakeXeHpgBoard& board_;
  };
  Spaces spaces_;
  std::map<uint64_t, std::unique_ptr<drivertest::RegisterModel>> pages_;

 public:
  FakeXeHpgReset primary_reset;
  FakeXeHpgReset media_reset;
  FakeXeHpgExeclists execlists;
  // The command streamer of FakeIntelXeHpgGpu.hpp: off until execute_commands() (the bring-up tests see the LRI-only model).
  FakeXeHpgGpu gpu{gtt};
  void execute_commands() { execlists.gpu = &gpu; }
};

}  // namespace xehpgtest
