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

// Host tests only: a register model of a Gen4/G4X/Ironlake device's BAR 0 (docs/Hardware/Intel/Gen4Gen5.md) with the
// MemoryAndSubmission library's forcewake and uncore objects on top, as the Gen4Gen5 unit drives them.
//
// Behaviour modelled (assumptions where the document is silent are marked):
//  - Masked registers (MI_MODE of each ring, CACHE_MODE_0, _3D_CHICKEN2, MI_ARB_STATE, ECOSKPD): bits 31:16 of a write enable bits 15:0;
//    reads return bits 15:0 only (assumption: the enable half reads 0).
//  - Ring MI_MODE: MODE_IDLE (bit 9) reads set while STOP_RING (bit 8) is set, unless the test made the ring hang (hang_ring()).
//  - The 965G does not keep MI_MODE bit 6 (7.5): modelled when `mi_mode_bit6_sticks` is false.
//  - Everything else is plain storage that reads 0 until written; set_dead() makes every read all-ones.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline hardware::intel_mem::IntelMemDevice intel_gen4_device(uint16_t device_id) {
  const hardware::intel_gen4::DeviceRow* row = hardware::intel_gen4::find_device(device_id);
  return hardware::intel_gen4::mem_device(*row, 0, false);
}

struct IntelGen4Rig {
  static constexpr uint64_t kBar0Bytes = 4u << 20;

  explicit IntelGen4Rig(uint16_t device_id)
      : row(*hardware::intel_gen4::find_device(device_id)),
        device(intel_gen4_device(device_id)),
        regs("gen4", kBar0Bytes),
        fw(regs, time, config(device)),
        uncore(regs, time, fw, device),
        mmio(uncore) {
    for (uint32_t offset : {0x2120u, 0x208Cu, 0x20E4u, 0x21D0u, 0x41D0u}) masked(offset);
    ring_mode(0x209C);
    ring_mode(0x409C);
  }

  static hardware::intel_mem::IntelMemForcewake::Config config(const hardware::intel_mem::IntelMemDevice& d) {
    hardware::intel_mem::IntelMemForcewake::Config c;
    c.device = d;
    return c;
  }

  void masked(uint32_t offset, uint16_t sticky_clear = 0) {
    regs.define(offset).on_write([this, offset, sticky_clear](uint64_t value) {
      uint16_t v;
      {
        std::lock_guard<std::mutex> g(m);
        const uint16_t mask = static_cast<uint16_t>(value >> 16);
        uint16_t& s = shadow[offset];
        s = static_cast<uint16_t>((s & ~mask) | (value & mask));
        s = static_cast<uint16_t>(s & ~sticky_clear);
        v = s;
      }
      regs.poke(offset, v);
    });
  }
  void ring_mode(uint32_t offset) {
    regs.define(offset)
        .on_write([this, offset](uint64_t value) {
          uint16_t v;
          {
            std::lock_guard<std::mutex> g(m);
            const uint16_t mask = static_cast<uint16_t>(value >> 16);
            uint16_t& s = shadow[offset];
            s = static_cast<uint16_t>((s & ~mask) | (value & mask));
            if (offset == 0x209C && !mi_mode_bit6_sticks) s = static_cast<uint16_t>(s & ~(1u << 6));
            v = s;
          }
          regs.poke(offset, v);
        })
        .on_read([this](uint64_t value) {
          std::lock_guard<std::mutex> g(m);
          const bool stopped = (value & (1u << 8)) != 0;
          value &= ~uint64_t{1u << 9};
          if (stopped && !hung) value |= 1u << 9;
          return value;
        });
  }
  void hang_ring() {
    std::lock_guard<std::mutex> g(m);
    hung = true;
  }

  const hardware::intel_gen4::DeviceRow& row;
  hardware::intel_mem::IntelMemDevice device;
  FakeDriverTime time;
  RegisterModel regs;
  hardware::intel_mem::IntelMemForcewake fw;
  hardware::intel_mem::IntelMemUncore uncore;
  hardware::intel_gen4::IntelGen4Mmio mmio;
  bool mi_mode_bit6_sticks = true;

 private:
  std::mutex m;
  std::map<uint32_t, uint16_t> shadow;
  bool hung = false;
};

}  // namespace drivertest
