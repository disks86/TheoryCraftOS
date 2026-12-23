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

// The board harness of the NvTuring instance tests: the PCI function (FakeNvTuringPci), a BAR0 register model of the Turing-or-later
// host side built from docs/Hardware/Nvidia/TuringAndLater.md (BOOT_0 / BOOT_1 / BOOT_42 of 1.2, the GFW progress registers of 7.1 or the
// FSP boot status of Hopper and Blackwell, WPR2 of GspRm.md 7.2, the VRAM registers of 5.5, the display fuse of 5.6, the device
// information table of 4.4, the vector tree of 14.1), the services a DriverHost lends (BAR0 lent through register_spaces at its bus
// address), and the test clock.
//
// Assumptions of this model:
//   - After a function level reset the GFW progress register reads 0 and comes back to 0xff `gfw_after_flr_us` later; WPR2 is cleared by
//     the reset unless `wpr2_survives_flr`.
//   - The vector tree: leaf pending bits are write-one-to-clear; the enable set/clear registers set and clear bits of a per-leaf enable
//     word the model keeps; the top register shows bit n for leaves 2n and 2n + 1 that have a pending, enabled bit; disarm and re-arm
//     are recorded only (the model does not gate the line on them).
#pragma once
#include <stdint.h>
#include <atomic>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTuringPci.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"

namespace nvturingtest {

inline uint32_t boot0_of(uint16_t chipset) {
  const uint32_t arch = chipset >> 4;
  return ((arch & 0x1f) << 24) | (((arch >> 5) & 1) << 8) | ((chipset & 0xf) << 20) | 0xa1;
}
inline uint32_t boot42_of(uint16_t chipset) { return (uint32_t{chipset} << 20) | (0xa << 16) | (0x1 << 12); }

class FakeNvTuringBoard final : public hardware::driver::IRegisterSpaceSource {
 public:
  explicit FakeNvTuringBoard(uint16_t chipset) : pci(&time), bar0("bar0", 0x1000000), chipset_(chipset) {
    pci.on_flr = [this] { flr(); };
    define_bar0();
  }

  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == pci.bars_[0].base && bytes <= 0x1000000) return &bar0;
    return nullptr;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = this;
    s.time = &time;
    s.interrupts = &lines;
    s.pci = &pci;
    return s;
  }

  // ---- model switches ----
  bool hopper_or_later() const { return (chipset_ >= 0x180 && chipset_ < 0x190) || chipset_ >= 0x1a0; }   // GH100, GB10x, GB20x
  bool usable_fb_size() const { return chipset_ >= 0x172; }
  uint64_t gfw_after_flr_us = 20'000;
  bool wpr2_survives_flr = false;

  void set_wpr2(uint32_t high) { bar0.poke(0x1fa828, high); }
  void set_gfw_done(bool done) {
    if (hopper_or_later()) {
      bar0.poke(chipset_ >= 0x1b0 ? 0xad00bc : 0x0200bc, done ? 0xff : 0x3);
    } else {
      bar0.poke(0x118128, 1);
      bar0.poke(0x118234, done ? 0xff : 0x10);
    }
  }
  // Raises vector `v` in the model (its leaf pending bit) and, when it is enabled, the message line.
  void raise_vector(uint32_t v) {
    const uint64_t leaf = 0xb81000 + 4 * (v / 32);
    bar0.poke(leaf, bar0.peek(leaf) | (1u << (v % 32)));
    update_top();
  }
  uint32_t enabled(uint32_t leaf) const { return enables_[leaf].load(); }

  drivertest::EventLog log;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  drivertest::FakeInterruptLines lines{&log};
  FakeNvTuringPci pci;
  drivertest::RegisterModel bar0;

 private:
  void update_top() {
    uint32_t top = 0;
    for (uint32_t leaf = 0; leaf < 8; ++leaf) {
      if ((bar0.peek(0xb81000 + 4 * leaf) & enables_[leaf].load()) != 0) top |= 1u << (leaf / 2);
    }
    bar0.poke(0xb81600, top);
  }

  void define_bar0() {
    bar0.define(0x000000).reset_value(boot0_of(chipset_)).read_only();
    bar0.define(0x000004).reset_value(0).read_only();
    bar0.define(0x000a00).reset_value(boot42_of(chipset_)).read_only();
    // 7.1
    bar0.define(0x118128).reset_value(1);
    bar0.define(0x118234).reset_value(0xff);
    bar0.define(0x0200bc).reset_value(0xff);
    bar0.define(0xad00bc).reset_value(0xff);
    // GspRm.md 7.2: WPR2
    bar0.define(0x1fa824).reset_value(0);
    bar0.define(0x1fa828).reset_value(0);
    // 5.5: 8 GiB
    bar0.define(0x100ce0).reset_value((8u << 4) | 10u);
    bar0.define(0x1183a4).reset_value(8 * 1024);
    // 5.6: display fuses (Turing, GA100 and later)
    bar0.define(0x021c04).reset_value(0);
    bar0.define(0x820c04).reset_value(0);
    // 4.4: one GR entry (Turing: ENGINE_TYPE word, type 0), Ampere and later: one word of type 0 instance 0 (an empty table otherwise).
    for (uint32_t i = 0; i < 64; ++i) bar0.define(0x022700 + 4 * i).reset_value(i == 0 ? 0x3u : 0u);
    bar0.define(0x0224fc).reset_value(1u << 20);
    bar0.define(0x022800).reset_value(0x00000001u);
    // 14.1: the vector tree
    for (uint32_t leaf = 0; leaf < 8; ++leaf) {
      bar0.define(0xb81000 + 4 * leaf).write_one_to_clear().on_write([this](uint64_t) { update_top(); });
      bar0.define(0xb81200 + 4 * leaf).on_write([this, leaf](uint64_t value) {
        enables_[leaf].fetch_or(static_cast<uint32_t>(value));
        update_top();
      });
      bar0.define(0xb81400 + 4 * leaf).on_write([this, leaf](uint64_t value) {
        enables_[leaf].fetch_and(~static_cast<uint32_t>(value));
        update_top();
      });
    }
    bar0.define(0xb81600).reset_value(0);
    bar0.define(0xb81608);
    bar0.define(0xb81610);
  }

  void flr() {
    // 15: the GPU's own boot runs again after the reset (7.1).
    if (hopper_or_later()) {
      const uint32_t reg = chipset_ >= 0x1b0 ? 0xad00bc : 0x0200bc;
      bar0.poke(reg, 0);
      time.at(gfw_after_flr_us, [this, reg] { bar0.poke(reg, 0xff); });
    } else {
      bar0.poke(0x118234, 0);
      time.at(gfw_after_flr_us, [this] { bar0.poke(0x118234, 0xff); });
    }
    if (!wpr2_survives_flr) bar0.poke(0x1fa828, 0);
    for (std::atomic<uint32_t>& e : enables_) e.store(0);
  }

  uint16_t chipset_;
  std::atomic<uint32_t> enables_[8] = {};
};

}  // namespace nvturingtest
