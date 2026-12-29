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

// BAR0 of a Fermi board for the memory tests, written from NVC0Fermi.md 5.4, 5.5 and 9.2 (and MemoryAndFifo.md 6.1 for the PRAMIN
// window): every register is a RegisterModel register, except the PRAMIN window 0x700000-0x7fffff, which reads and writes a VRAM image
// at (0x001700 << 16) + offset. The frame-buffer registers describe `partitions` partitions of `mib_per_partition` MiB each.
//
// With `prom` filled, the PROM window 0x300000-0x3fffff reads that image (VideoBios.md section 6; 32-bit reads, all-ones past its end)
// and the ROM shadow enable (config mirror 0x088050 bit 0) is an ordinary register.
//
// Assumptions of this model:
//  - 0x100c80 answers with room in the invalidate queue (bits 23:16) and "invalidate done" (bit 15) unless a test clears them.
//  - The BAR flush 0x070000 and the L2 controls finish at once (bit 1 / bits 1:0 read 0) unless a test pins them.
//  - The PRAMIN window register holds VRAM address bits 39:16; the window shows 1 MiB from there (nouveau keeps it 1 MiB aligned).
#pragma once
#include <stdint.h>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace nvfermitest {

class FakeFermiBar0 final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint64_t kPramin = 0x700000;
  static constexpr uint64_t kPraminBytes = 0x100000;
  static constexpr uint64_t kWindow = 0x001700;
  static constexpr uint64_t kProm = 0x300000;
  static constexpr uint64_t kPromBytes = 0x100000;

  FakeFermiBar0(uint32_t partitions, uint32_t mib_per_partition)
      : regs("bar0", 0x1000000), vram(uint64_t{partitions} * mib_per_partition << 20, 0) {
    regs.poke(0x100c80, 0x00ff8000);
    regs.poke(0x022438, partitions);
    regs.poke(0x022554, 0);
    for (uint32_t p = 0; p < partitions; ++p) regs.poke(0x11020c + p * 0x1000, mib_per_partition);
    regs.poke(0x17e8dc, 0x10000000);   // one slice per LTC
    regs.poke(0x101000, 0);
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (!prom.empty() && offset >= kProm && offset < kProm + kPromBytes) {
      ++prom_reads;
      uint64_t value = 0;
      for (uint32_t i = 0; i < bytes; ++i) {
        const uint64_t at = offset - kProm + i;
        value |= uint64_t{at < prom.size() ? prom[at] : uint8_t{0xff}} << (8 * i);
      }
      return value;
    }
    if (offset >= kPramin && offset < kPramin + kPraminBytes) {
      ++pramin_reads;
      const uint64_t at = address(offset);
      if (bytes != 4 || at + 4 > vram.size()) return bad(offset);
      return uint64_t{vram[at]} | uint64_t{vram[at + 1]} << 8 | uint64_t{vram[at + 2]} << 16 | uint64_t{vram[at + 3]} << 24;
    }
    return regs.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset >= kPramin && offset < kPramin + kPraminBytes) {
      ++pramin_writes;
      const uint64_t at = address(offset);
      if (bytes != 4 || at + 4 > vram.size()) {
        (void)bad(offset);
        return;
      }
      for (uint32_t i = 0; i < 4; ++i) vram[at + i] = static_cast<uint8_t>(value >> (8 * i));
      return;
    }
    regs.write(offset, bytes, value);
  }
  uint64_t length() const override { return regs.length(); }

  uint32_t vram32(uint64_t at) const {
    if (at + 4 > vram.size()) return 0xdeadbeef;
    return uint32_t{vram[at]} | uint32_t{vram[at + 1]} << 8 | uint32_t{vram[at + 2]} << 16 | uint32_t{vram[at + 3]} << 24;
  }
  uint64_t vram64(uint64_t at) const { return uint64_t{vram32(at)} | uint64_t{vram32(at + 4)} << 32; }

  drivertest::RegisterModel regs;
  std::vector<uint8_t> vram;
  std::vector<uint8_t> prom;
  uint64_t prom_reads = 0;
  uint64_t pramin_reads = 0;
  uint64_t pramin_writes = 0;
  uint64_t pramin_violations = 0;

 private:
  uint64_t address(uint64_t offset) const { return (regs.peek(kWindow) << 16) + (offset - kPramin); }
  uint64_t bad(uint64_t) {
    ++pramin_violations;
    return 0xffffffff;
  }
};

}  // namespace nvfermitest
