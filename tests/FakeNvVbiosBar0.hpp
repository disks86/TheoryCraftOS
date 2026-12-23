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

// A BAR0 for the NvVbios tests: a RegisterModel (every register the tests define or poke) with three device models on top of it, built
// from docs/Hardware/Nvidia/VideoBios.md sections 4 and 5 and VideoBios.InitOpcodes.md "VGA port and indexed register access":
//   - the PROM window at 0x300000 - 0x3fffff (32-bit reads of `flash`; bytes past it read as 0xff),
//   - the PRAMIN window at 0x700000 - 0x7fffff, mapping `vram` at (0x001700 << 16),
//   - the VGA index/data pairs (CRTC 0x3d4/0x3b4, sequencer 0x3c4, graphics 0x3ce) of every port block, each block its own register
//     file, and the misc output register read at 0x3cc.
// Assumptions: the windows ignore the ROM shadow bit (the tests check that the unit clears and restores it); no real board was available.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "RegisterModel.hpp"

namespace nvvbiostest {

class FakeBar0 : public drivertest::RegisterModel {
 public:
  FakeBar0() : RegisterModel("bar0", 0x1000000) {}

  std::vector<uint8_t> flash;
  std::vector<uint8_t> vram;
  uint8_t misc = 0x01;   // colour mode
  uint32_t prom_reads = 0, pramin_reads = 0;
  struct VgaWrite {
    uint32_t block;      // BAR0 address of the index port
    uint8_t index, value;
  };
  std::vector<VgaWrite> vga_writes;
  struct VgaAccess {
    uint32_t block;
    uint8_t index;
    bool write;
  };
  std::vector<VgaAccess> vga_log;   // every data-port access, reads and writes, in order

  // Register `index` of the indexed port at BAR0 `port_address` (e.g. 0x6013d4 for CRTC head 0, 0x6033d4 head 1, 0x0c03c4 sequencer).
  uint8_t& reg(uint32_t port_address, uint8_t index) { return files_[port_address][index]; }
  uint8_t crtc(uint8_t index, int head = 0) { return reg(0x6013d4 + 0x2000u * head, index); }
  void set_crtc(uint8_t index, uint8_t value, int head = 0) { reg(0x6013d4 + 0x2000u * head, index) = value; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset >= 0x300000 && offset < 0x400000) {
      ++prom_reads;
      return window(flash, offset - 0x300000, bytes);
    }
    if (offset >= 0x700000 && offset < 0x800000) {
      ++pramin_reads;
      return window(vram, (peek(0x001700) << 16) + (offset - 0x700000), bytes);
    }
    if (bytes == 1 && is_data_port(offset)) {
      const uint32_t block = static_cast<uint32_t>(offset - 1);
      vga_log.push_back({block, indexes_[block], false});
      return files_[block][indexes_[block]];
    }
    if (bytes == 1 && (offset & 0xfff) == 0x3cc) return misc;
    return RegisterModel::read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 1 && is_index_port(offset)) {
      indexes_[static_cast<uint32_t>(offset)] = static_cast<uint8_t>(value);
      return;
    }
    if (bytes == 1 && is_data_port(offset)) {
      const uint32_t block = static_cast<uint32_t>(offset - 1);
      files_[block][indexes_[block]] = static_cast<uint8_t>(value);
      vga_writes.push_back({block, indexes_[block], static_cast<uint8_t>(value)});
      vga_log.push_back({block, indexes_[block], true});
      return;
    }
    RegisterModel::write(offset, bytes, value);
  }

  // The CR writes to one block, in order, as (index, value) pairs.
  std::vector<std::pair<uint8_t, uint8_t>> writes_to_block(uint32_t block) const {
    std::vector<std::pair<uint8_t, uint8_t>> out;
    for (const VgaWrite& w : vga_writes)
      if (w.block == block) out.push_back({w.index, w.value});
    return out;
  }

 private:
  static bool is_index_port(uint64_t offset) {
    const uint64_t low = offset & 0xfff;
    return (offset >= 0x601000 || offset < 0x0d0000) && (low == 0x3d4 || low == 0x3b4 || low == 0x3c4 || low == 0x3ce);
  }
  static bool is_data_port(uint64_t offset) { return is_index_port(offset - 1); }
  static uint64_t window(const std::vector<uint8_t>& bytes, uint64_t at, uint8_t width) {
    uint64_t value = 0;
    for (uint8_t i = 0; i < width; ++i) value |= uint64_t{at + i < bytes.size() ? bytes[at + i] : uint8_t{0xff}} << (8 * i);
    return value;
  }

  std::map<uint32_t, std::map<uint8_t, uint8_t>> files_;
  std::map<uint32_t, uint8_t> indexes_;
};

}  // namespace nvvbiostest
