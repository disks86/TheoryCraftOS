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

// Host tests only: an Adreno A7xx with its GMU register window and a fake command processor, written from docs/Hardware/Qualcomm/AdrenoA7xx.md
// sections 6.2, 10.1 and 10.6:
//
// - the GPU and GMU register files (RegisterModel), the fake clock, the GPU memory of the GMU unit's fake, the kernel buffers;
// - the CP: a write to CP_RB_WPTR makes the CP consume the ring it is on up to that write pointer at once (the BR read pointer goes to the
//   ring's shadow dword, the BV read pointer to memptrs.bv_rptr) unless `cp_stalled` is set; `cp_ring` is the ring the CP runs (tests move it
//   when a preemption completes);
// - ring readers: the packets on a ring as (header, payload) for comparisons with the document's sequences.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// A heap allocator whose allocation number `fail_at` (from 0) and every later one fails (-1: none).
class FakeA7xxAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  int64_t fail_at = -1;
  int64_t count = 0;

 private:
  bool take() { return fail_at < 0 || count++ < fail_at; }
};

struct FakeA7xxPacket {
  uint32_t header = 0;
  hardware::adreno_cs::PacketHeader decoded;
  std::vector<uint32_t> payload;
};

class FakeAdrenoA7xx {
 public:
  static constexpr uint64_t kGmuOffset = 0x1a000 * 4;
  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  FakeDriverTime time;
  FakeAdrenoGmuGpuMemory memory;
  FakeA7xxAllocator heap;
  hardware::adreno_a7xx::Identity identity;
  hardware::adreno_gmu::AdrenoGmuRegisterMap map;
  hardware::adreno_a7xx::AdrenoA7xxKernelBuffers buffers;
  bool cp_stalled = false;
  uint32_t cp_ring = 0;
  uint32_t wptr_writes = 0;

  explicit FakeAdrenoA7xx(uint32_t chip_id) : identity(hardware::adreno_a7xx::identify_chip_id(chip_id)) {
    hardware::adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    if (map.bind(*identity.gmu, identity.gmu->power, spaces) != hardware::adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    gpu.define(W(hardware::adreno_a7xx::reg::gpu::kCpRbWptr)).on_write([this](uint64_t value) {
      ++wptr_writes;
      if (!cp_stalled) consume(cp_ring, static_cast<uint32_t>(value));
    });
  }
  ~FakeAdrenoA7xx() { buffers.release(memory); }

  bool has_gmu() const { return hardware::adreno_a7xx::has_gmu(*identity.chip); }
  const hardware::adreno_a7xx::ChipConfig& chip() const { return *identity.chip; }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }

  // The host bytes behind a GPU address the fake memory handed out (the buffer that starts at or below it).
  uint8_t* host(uint64_t address) {
    auto it = memory.buffers.upper_bound(address);
    if (it == memory.buffers.begin()) return nullptr;
    --it;
    if (address - it->first >= it->second.size()) return nullptr;
    return it->second.data() + (address - it->first);
  }
  uint32_t dword(uint64_t address) {
    const uint8_t* p = host(address);
    return p ? uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24 : 0xdeadbeef;
  }
  uint64_t qword(uint64_t address) { return uint64_t{dword(address)} | uint64_t{dword(address + 4)} << 32; }
  void set_dword(uint64_t address, uint32_t value) {
    uint8_t* p = host(address);
    if (!p) return;
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
  }

  // The CP reads ring `ring` up to `wptr` (both pipes).
  void consume(uint32_t ring, uint32_t wptr) {
    if (!buffers.allocated() || ring >= buffers.rings()) return;
    set_dword(buffers.shadow_address(ring), wptr);
    set_dword(buffers.memptrs(ring).address_of(hardware::adreno_cs::kMemptrsBvRptr), wptr);
  }
  // The CP's fence write at the end of a submit.
  void complete(uint32_t ring, uint32_t seqno) {
    set_dword(buffers.memptrs(ring).address_of(hardware::adreno_cs::kMemptrsFence), seqno);
  }

  // The packets of ring `ring` from dword `from` to its committed write pointer.
  std::vector<FakeA7xxPacket> packets(uint32_t ring, uint32_t from = 0) {
    std::vector<FakeA7xxPacket> out;
    const uint64_t base = buffers.ring(ring).gpu_address();
    const uint32_t end = buffers.ring(ring).committed();
    const hardware::adreno_cs::Generation gen = hardware::adreno_a7xx::cs_generation(chip());
    uint32_t at = from;
    while (at < end) {
      FakeA7xxPacket p;
      p.header = dword(base + uint64_t{at} * 4);
      p.decoded = hardware::adreno_cs::decode_header(gen, p.header);
      if (!p.decoded.ok()) {
        printf("bad header 0x%08x at %u\n", p.header, at);
        break;
      }
      for (uint32_t i = 0; i < p.decoded.count; ++i) p.payload.push_back(dword(base + uint64_t{at + 1 + i} * 4));
      at += p.decoded.total_dwords();
      out.push_back(p);
    }
    return out;
  }
  // The opcodes (type 7) and register writes (type 4, as 0x10000 | register) of those packets.
  std::vector<uint32_t> shape(uint32_t ring, uint32_t from = 0) {
    std::vector<uint32_t> out;
    for (const FakeA7xxPacket& p : packets(ring, from)) out.push_back(p.decoded.is_opcode() ? p.decoded.opcode : 0x10000u | p.decoded.reg);
    return out;
  }
};

}  // namespace drivertest
