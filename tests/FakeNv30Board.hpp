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

// A whole NV30/NV40 board for the device-level tests (Nv30DeviceTest, Nv30Abi16Test): BAR0 with the registers bring-up reads, VRAM and
// instance memory, the push-buffer engine model (FakeNv30Pusher.hpp), BAR1 over the VRAM, the DMA arena and a clock.
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Pusher.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"

namespace nv30test {

using namespace hardware::nv_nv30;

inline constexpr uint64_t kVram = 64ull << 20;

// A board: BOOT0, the straps, the memory size, the write-one-to-clear interrupt registers, the NV41 GART flush, and the CRTC of head 0
// with a horizontal total (a POSTed board) unless `posted` is false.
struct Board {
  explicit Board(uint8_t chipset, bool posted = true)
      : chipset(chipset), vram(kVram, ramin_unit(chipset)), pusher(bar0, vram, arena, chipset >= 0x40), bar1(vram, kVram) {
    bar0.hook = &pusher;
    for (uint32_t offset : {0x002100u, 0x400100u, 0x00b100u, 0x009100u, 0x001100u, 0x001104u, 0x600100u, 0x602100u, 0x008100u}) {
      bar0.registers.define(offset).write_one_to_clear();
    }
    bar0.registers.define(0x100810).on_read([](uint64_t) { return uint64_t{0x20}; });
    bar0.registers.poke(0x000000, uint32_t{chipset} << 20 | 0xa1);
    bar0.registers.poke(0x101000, 0x00400000);
    bar0.registers.poke(0x10020c, kVram);
    bar0.registers.poke(0x001540, 0x0300);
    if (posted) bar0.set_cr(0, 0x06, 0x40);
    bar0.set_cr(0, 0x1f, 0x99);
    bar0.set_cr(0, 0x44, 0x03);
  }
  static uint32_t ramin_unit(uint8_t chipset) {
    const auto c = nv30_describe_chip(chipset);
    return c.has_value() ? c.value().ramin_reversal_unit : 64;
  }
  void put(const std::vector<uint8_t>& image) {
    for (uint32_t at = 0; at < image.size(); at += 4) {
      uint32_t w = 0;
      for (uint32_t i = 0; i < 4 && at + i < image.size(); ++i) w |= uint32_t{image[at + i]} << (8 * i);
      bar0.registers.poke(0x300000 + at, w);
    }
  }
  Nv30DeviceConfig config(uint16_t device_id) {
    Nv30DeviceConfig c;
    c.allocator = &arena;
    c.bar0 = &bar0;
    c.time = &time;
    c.pci_device = device_id;
    c.bar1 = &bar1;
    c.bar1_bytes = 256ull << 20;
    return c;
  }
  uint8_t chipset;
  drivertest::DmaArena arena;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram;
  nv30test::Nv30PusherModel pusher;
  nv30test::Nv30Bar1Model bar1;
  drivertest::FakeDriverTime time;
};

}  // namespace nv30test
