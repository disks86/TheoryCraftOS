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

// Host tests only: the BAR0 registers of the non-GSP FIFO of a TU104 and a GA104 as docs/Hardware/Nvidia/TuringAndLater.md 4.4, 10.6
// to 10.9 describe them, and the memory one channel needs (instance block, USERD, GPFIFO ring, fence slot, runlist buffers, an address
// space). Every register access goes to one event log, so a test can check the order across BAR0 and USERD (the GPPut quirk of 16).
//
// TU104 device information table: GR (PFIFO engine 0, runlist 0, reset 12) and CE0 as GRCOPY (engine 1, runlist 0, reset 6), CE2
// (engine 2, runlist 1, reset 7), NVDEC0 (engine 3, runlist 2, reset 15); four PBDMAs, 0 and 1 on runlist 0, 2 on 1, 3 on 2; 4096
// channels. GA104: GR in the runlist block at 0x002000 (doorbell ID 0x12, 2048 channels, channel RAM 0x00a00000, PBDMA 0) and CE0 in
// the block at 0x002400 (doorbell ID 0x13, 512 channels, channel RAM 0x00a10000, PBDMA 1).
#pragma once
#include <stdint.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"

namespace nvturingtest {

namespace mf = hardware::nv_memfifo;

// Turing device information words (4.4): kind in bits 1:0, bit 31 chains.
inline uint32_t tu_type(uint32_t type) { return (type << 2) | 3u | (1u << 31); }
inline uint32_t tu_data(uint32_t instance, uint32_t base) { return 1u | (instance << 26) | (base & 0x00fff000u) | (1u << 31); }
inline uint32_t tu_enum(uint32_t engine_id, uint32_t runlist, uint32_t intr, uint32_t reset) {
  return 2u | (1u << 5) | (engine_id << 26) | (1u << 4) | (runlist << 21) | (1u << 3) | (intr << 15) | (1u << 2) | (reset << 9);
}
// Ampere device information words.
inline uint32_t ga_w0(uint32_t type, uint32_t instance, uint32_t fault) { return (1u << 31) | (type << 24) | (instance << 16) | fault; }
inline uint32_t ga_w1(uint32_t base, uint32_t reset) { return (1u << 31) | (base & 0x00fff000u) | reset; }
inline uint32_t ga_w2(uint32_t runlist, uint32_t index) { return (runlist & 0x00fffc00u) | index; }

inline void tu104_fifo(drivertest::RegisterModel& bar0, const std::vector<std::vector<uint32_t>>& extra = {}) {
  bar0.define(0x002004).reset_value(4);        // PBDMA count
  bar0.define(0x002008).reset_value(4096);     // CFG1 NUM_CHANNELS
  bar0.define(0x002390 + 0).reset_value(0x1);  // PBDMA 0: runlist 0
  bar0.define(0x002390 + 4).reset_value(0x1);  // PBDMA 1: runlist 0
  bar0.define(0x002390 + 8).reset_value(0x2);  // PBDMA 2: runlist 1
  bar0.define(0x002390 + 12).reset_value(0x4); // PBDMA 3: runlist 2
  bar0.define(0xb65000).reset_value(0xfff);    // VIRTUAL_CHANNEL_CFG(0): MASK reset 0xfff, PENDING_ENABLE 0
  bar0.define(0x000200).reset_value(0xffffffffu);
  std::vector<std::vector<uint32_t>> table = {
      {tu_type(0x00), tu_data(0, 0x400000), tu_enum(0, 0, 12, 12)},   // GR
      {tu_type(0x13), tu_data(0, 0x104000), tu_enum(1, 0, 5, 6)},     // CE0 (GRCOPY)
      {tu_type(0x13), tu_data(2, 0x104000), tu_enum(2, 1, 7, 7)},     // CE2
      {tu_type(0x10), tu_data(0, 0x848000), tu_enum(3, 2, 16, 15)},   // NVDEC0
  };
  for (const auto& e : extra) table.push_back(e);
  uint32_t i = 0;
  for (const auto& entry : table) {
    for (uint32_t w : entry) bar0.define(0x022700 + 4 * i++).reset_value(w);
  }
  while (i < 64) bar0.define(0x022700 + 4 * i++).reset_value(0);
}

inline void ga104_fifo(drivertest::RegisterModel& bar0) {
  const std::vector<uint32_t> words = {
      ga_w0(0x00, 0, 0x40), ga_w1(0x400000, 8), ga_w2(0x002000, 0),   // GR, block 0x002000 index 0
      ga_w0(0x13, 0, 0x0f), ga_w1(0x104000, 3), ga_w2(0x002400, 0),   // CE0, block 0x002400 index 0
  };
  bar0.define(0x0224fc).reset_value(uint32_t(words.size()) << 20);
  for (uint32_t i = 0; i < words.size(); ++i) bar0.define(0x022800 + 4 * i).reset_value(words[i]);
  bar0.define(0x002000 + 0x004).reset_value(0x00a00000u | 11);       // CHANNEL_CONFIG: 2048 channels
  bar0.define(0x002000 + 0x008).reset_value(0x00120000u);            // DOORBELL_CONFIG
  bar0.define(0x002000 + 0x010).reset_value(0x80000000u | 0x040000u | 0);   // PBDMA_CONFIG(0): PBDMA 0
  bar0.define(0x002000 + 0x160).reset_value(0x0a1);
  bar0.define(0x002000 + 0x300).reset_value(0x7ff);
  bar0.define(0x002400 + 0x004).reset_value(0x00a10000u | 9);        // 512 channels
  bar0.define(0x002400 + 0x008).reset_value(0x00130000u);
  bar0.define(0x002400 + 0x010).reset_value(0x80000000u | 0x040800u | 1);   // PBDMA 1
  bar0.define(0x002400 + 0x300).reset_value(0x7ff);
  bar0.define(0x000600).reset_value(0xffffffffu);
}

// Page tables in host memory at made-up VRAM addresses.
class FifoTables final : public mf::INvMemFifoTableMemory {
 public:
  bool allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) override {
    buffers_.push_back(std::make_unique<std::vector<uint8_t>>(bytes, 0));
    next_ = (next_ + align - 1) & ~uint64_t{align - 1};
    out->address = next_;
    out->aperture = mf::NvMemFifoAperture::Vram;
    out->view = ByteView(buffers_.back()->data(), bytes);
    out->handle = buffers_.size();
    next_ += bytes;
    return true;
  }
  void free_table(const mf::NvMemFifoTable&) override {}

 private:
  std::vector<std::unique_ptr<std::vector<uint8_t>>> buffers_;
  uint64_t next_ = 0x20000000;
};

// The memory of one channel, at made-up VRAM addresses distinct per `slot`.
struct FakeChannelMemory {
  explicit FakeChannelMemory(drivertest::EventLog* log, uint32_t slot, uint32_t entries = 8)
      : instance(4096, 0xa5),
        userd("userd" + std::to_string(slot), 0x200, log),
        gpfifo(2 * entries, 0),
        fence("fence" + std::to_string(slot), 16, log),
        entries(entries),
        base(0x01000000ull + 0x100000ull * slot) {
    for (uint32_t o = 0; o < 0x200; o += 4) userd.define(o).reset_value(0xdeadbeefu);
    fence.define(0).reset_value(0xdeadbeefu);
  }
  std::vector<uint8_t> instance;
  drivertest::RegisterModel userd;
  std::vector<uint32_t> gpfifo;
  drivertest::RegisterModel fence;
  uint32_t entries;
  uint64_t base;
  uint64_t instance_address() const { return base; }
  uint64_t userd_address() const { return base + 0x1000; }
  uint64_t gpfifo_va() const { return 0x100000000ull + base; }
  uint64_t fence_va() const { return 0x200000000ull + base; }
  uint32_t word(uint32_t offset) const {
    return uint32_t(instance[offset]) | uint32_t(instance[offset + 1]) << 8 | uint32_t(instance[offset + 2]) << 16 |
           uint32_t(instance[offset + 3]) << 24;
  }
};

// Two 4 KiB runlist buffers.
struct FakeRunlistMemory {
  FakeRunlistMemory() : a(4096, 0x5a), b(4096, 0x5a) {}
  std::vector<uint8_t> a, b;
  static constexpr uint64_t kA = 0x00800000, kB = 0x00801000;
  uint32_t word(uint32_t buffer, uint32_t offset) const {
    const std::vector<uint8_t>& v = buffer == 0 ? a : b;
    return uint32_t(v[offset]) | uint32_t(v[offset + 1]) << 8 | uint32_t(v[offset + 2]) << 16 | uint32_t(v[offset + 3]) << 24;
  }
};

}  // namespace nvturingtest
