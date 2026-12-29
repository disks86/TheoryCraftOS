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

// A synthetic Kepler VBIOS for the NVE0Kepler tests, laid out from docs/Hardware/Nvidia/VideoBios.md (image, BIT) and its PerfTables and
// InitOpcodes companions (BIT 'I', 'M' v2, 'P' v2, M0203, M0205, M0209, rammap 0x11) and NVE0Kepler.md 7.2 / 7.4 step 3.1:
//
//   - one PC-AT image of 8 KiB with a correct checksum, BIT at 0x100;
//   - an init table whose script table names two boot scripts, each a ZM_REG (0x7a) to a scratch register and DONE (0x71);
//   - BIT 'P' v2 with the rammap at +4: version 0x11, a 0x15-byte header with three scripts (each a ZM_REG of its own value to
//     kRammapScratch), one entry, one sub-entry;
//   - BIT 'M' v2 with M0203 (strap 0 -> `memory_type`, group 0), M0205 (seven training slots of types 0, 1, 4, 6, 7, 8, 9, each naming
//     the M0209 entry of the same index for ramcfg 0) and M0209 (seven direct entries of 4-bit values, modulo 16).
//
// Training value i of slot type t is training_value(t, i). Not checked against a real board (none was available).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"

namespace nvktest {

struct KeplerVbios {
  static constexpr uint32_t kSize = 0x2000;
  static constexpr uint32_t kBit = 0x100, kInitToken = 0x200, kMemoryToken = 0x220, kPerfToken = 0x240;
  static constexpr uint32_t kScriptTable = 0x300, kBootScript0 = 0x320, kBootScript1 = 0x340;
  static constexpr uint32_t kRammap = 0x400, kRammapScripts = 0x480, kRammapScript0 = 0x4a0;
  static constexpr uint32_t kM0203 = 0x500, kM0205 = 0x540, kM0209 = 0x600;
  static constexpr uint32_t kBootScratch0 = 0x00c040, kBootScratch1 = 0x00c044, kRammapScratch = 0x00c048;
  static constexpr uint8_t kSlotTypes[7] = {0, 1, 4, 6, 7, 8, 9};

  static uint32_t training_value(uint32_t type, uint32_t i) { return ((i % 16) * 7 + type) & 0xf; }

  explicit KeplerVbios(uint8_t memory_type = 0x3 /* GDDR5 */, uint8_t rammap_scripts = 3) : b(kSize) {
    b.image(0, kSize / 512, 0x00, true);
    b.bit(kBit, {{'I', 1, 14, kInitToken}, {'M', 2, 13, kMemoryToken}, {'P', 2, 8, kPerfToken}});
    // BIT 'I': the script table at +0, nothing else (14 bytes: no private boot script).
    b.u16(kInitToken, kScriptTable);
    b.u16(kScriptTable, kBootScript0);
    b.u16(kScriptTable + 2, kBootScript1);
    b.u16(kScriptTable + 4, 0);
    zm_reg(kBootScript0, kBootScratch0, 0x11111111);
    zm_reg(kBootScript1, kBootScratch1, 0x22222222);
    // BIT 'P' v2: perf at +0 (none), rammap at +4.
    b.u32(kPerfToken, 0);
    b.u32(kPerfToken + 4, kRammap);
    // Rammap 0x11: header 0x15, entries of 0x14 bytes, one sub-entry of 0x1a bytes, one entry; scripts at +0x10, count at +0x14.
    b.bytes(kRammap, {0x11, 0x15, 0x14, 0x1a, 1, 1});
    b.u32(kRammap + 0x10, kRammapScripts);
    b.u8(kRammap + 0x14, rammap_scripts);
    b.u16(kRammap + 0x15, 100);
    b.u16(kRammap + 0x17, 3000);
    for (uint32_t i = 0; i < rammap_scripts; ++i) {
      b.u32(kRammapScripts + 4 * i, kRammapScript0 + 0x10 * i);
      zm_reg(kRammapScript0 + 0x10 * i, kRammapScratch, 0xa0 + i);
    }
    // BIT 'M' v2: count, strap translation (none), M0203, M0205, M0209.
    b.u8(kMemoryToken, 1);
    b.u16(kMemoryToken + 1, 0);
    b.u16(kMemoryToken + 3, kM0203);
    b.u32(kMemoryToken + 5, kM0205);
    b.u32(kMemoryToken + 9, kM0209);
    // M0203: one entry, strap 0 -> the memory type, group 0.
    b.bytes(kM0203, {0x10, 7, 2, 1, 0, 0, 0});
    b.bytes(kM0203 + 7, {memory_type, 0x00});
    // M0205: seven entries of 1 byte, one 1-byte sub-entry (ramcfg 0) naming M0209 entry i.
    b.bytes(kM0205, {0x10, 6, 1, 1, 1, 7});
    for (uint32_t i = 0; i < 7; ++i) b.bytes(kM0205 + 6 + i * 2, {kSlotTypes[i], static_cast<uint8_t>(i)});
    // M0209: seven entries of 4 header bytes and 8 bytes of packed 4-bit values (direct, modulo 16).
    b.bytes(kM0209, {0x10, 5, 4, 8, 7});
    for (uint32_t i = 0; i < 7; ++i) {
      const uint32_t at = kM0209 + 5 + i * 12;
      b.bytes(at, {4, 16, 1, 0});
      for (uint32_t n = 0; n < 8; ++n) {
        const uint32_t lo = training_value(kSlotTypes[i], 2 * n), hi = training_value(kSlotTypes[i], 2 * n + 1);
        b.u8(at + 4 + n, static_cast<uint8_t>(lo | hi << 4));
      }
    }
    seal();
  }

  void zm_reg(uint32_t at, uint32_t reg, uint32_t value) {
    b.u8(at, 0x7a);
    b.u32(at + 1, reg);
    b.u32(at + 5, value);
    b.u8(at + 9, 0x71);
  }
  // Recomputes the PC-AT checksum after a change (the last byte of the image).
  void seal() { b.fix_checksum(0, kSize, kSize - 1); }
  ConstByteView view() const { return b.view(); }

  // A version 0x40 performance table at kPerf (BIT 'P' +0): `entry_length` 2 gives entries without a voltage id or PCIe speed, 3 or
  // more adds the voltage id `voltage_id` at +2. Each entry has eight 2-byte domain sub-entries (MHz, positions of 15.1) from `mhz`;
  // entry `unused` (if below the count) has P-state 0xff.
  static constexpr uint32_t kPerf = 0x700;
  void perf_v40(uint8_t entry_length, std::initializer_list<std::initializer_list<uint16_t>> levels, uint8_t voltage_id = 0,
                uint32_t unused = 0xff) {
    const uint8_t count = static_cast<uint8_t>(levels.size());
    b.u32(kPerfToken, kPerf);
    b.bytes(kPerf, {0x40, 6, entry_length, 2, 8, count});
    uint32_t at = kPerf + 6, index = 0;
    for (const auto& level : levels) {
      b.u8(at, index == unused ? 0xff : static_cast<uint8_t>(0x0f - index));
      if (entry_length > 2) b.u8(at + 2, voltage_id);
      uint32_t d = 0;
      for (const uint16_t mhz : level) b.u16(at + entry_length + 2 * d++, mhz);
      at += entry_length + 16;
      ++index;
    }
    seal();
  }

  nvvbiostest::VbiosBuilder b;
};

}  // namespace nvktest
