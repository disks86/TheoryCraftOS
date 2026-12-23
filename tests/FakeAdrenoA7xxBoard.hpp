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

// Host tests only: a whole Adreno A7xx board for the device tests, written from docs/Hardware/Qualcomm/AdrenoA7xx.md sections 4, 7.3, 10.1,
// 10.3, 10.6 and 14.1:
//
// - the GMU side of tests/FakeAdrenoA7xxGmu.hpp (register files, the GMU firmware model, cmd-db, resources, secure world, LLCC, AOSS, the
//   GMU and SQE images);
// - the two context banks the system SMMU would hand over (register models whose TLB flush completes at once), DmaArena device memory and
//   FakeInterruptLines with the GPU, `gmu` and `hfi` lines;
// - a command processor that reads its ring through the GPU's kernel page table:
//
// Assumptions of this model (from the document, not from hardware):
// - A write of CP_RB_WPTR makes the CP execute the current ring from its read pointer up to that write pointer at once (switch `cp_stalled`:
//   it does nothing). The ring is 8192 dwords (CP_RB_CNTL BUFSZ 12, 10.1). The BR read pointer goes to the address of CP_RB_RPTR_ADDR, the BV
//   read pointer to CP_BV_RB_RPTR_ADDR (A7xx).
// - Of the packets it executes only CP_EVENT_WRITE / CP_EVENT_WRITE7 do something: with WRITE_ENABLED (bit 27, A7xx) or the CACHE_FLUSH_TS
//   event (4, A6xx) they store payload dword 3 at the 64-bit address of dwords 1-2; with bit 31 (IRQ) they raise CP_CACHE_FLUSH_TS on the GPU
//   line (10.3 steps 13 and 15). Switch `drop_fences`: the CP consumes the ring but never writes a fence (a hung submission).
// - A write of CP_CONTEXT_SWITCH_CNTL with STOP (bit 0) switches rings at once (10.6): the new ring's base, read-pointer and BV read-pointer
//   addresses come from the record at CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR (0x28, 0x20, 0x38), its read pointer from its shadow;
//   STOP is cleared and CP_SW raised. Switch `preempt_hangs`: STOP stays set and no interrupt comes.
// - RBBM_INT_0_STATUS holds raw bits; RBBM_INT_CLEAR_CMD clears the bits written. The mask is not modelled.
// - A raised interrupt runs the attached routines in the writing thread after the register write returned (RegisterModel hooks run unlocked).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA7xxGmu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace drivertest {

class FakeAdrenoA7xxBoard {
 public:
  static constexpr uint32_t kGpuIrq = 332, kHfiIrq = 336, kGmuIrq = 337;
  static constexpr uint32_t kRingDwords = 8192;
  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

  FakeAdrenoA7xxGmuBoard gmu;
  DmaArena arena;
  FakeInterruptLines lines{&gmu.log};
  RegisterModel gpu_bank{"gpu-cb", hardware::adreno_cs::cb::kBankBytes};
  RegisterModel gmu_bank{"gmu-cb", hardware::adreno_cs::cb::kBankBytes};
  hardware::adreno_a7xx::DeviceConfig config;
  hardware::adreno_a7xx::AdrenoA7xxDevice* device = nullptr;   // set by attach(); the CP reads memory through its kernel table

  // Switches.
  bool cp_stalled = false;
  bool drop_fences = false;
  bool preempt_hangs = false;
  // What the CP did.
  uint32_t current_ring = 0;
  uint32_t fences_written = 0, switches = 0, wptr_writes = 0;
  std::vector<uint32_t> fence_values;

  explicit FakeAdrenoA7xxBoard(uint32_t chip_id) : gmu(chip_id) {
    using namespace hardware::adreno_a7xx::reg::gpu;
    namespace cb = hardware::adreno_cs::cb;
    gpu_bank.define(cb::kTlbStatus).reset_value(0);
    gmu_bank.define(cb::kTlbStatus).reset_value(0);
    gmu.board.gpu_irq.number = kGpuIrq;
    gmu.board.hfi_irq.number = kHfiIrq;
    gmu.board.gmu_irq.number = kGmuIrq;
    gmu.gpu.define(W(kRbbmIntClearCmd)).on_write([this](uint64_t v) {
      gmu.gpu.poke(W(kRbbmInt0Status), gmu.gpu.peek(W(kRbbmInt0Status)) & ~v);
    });
    gmu.gpu.define(W(kCpRbWptr)).on_write([this](uint64_t v) { on_wptr(static_cast<uint32_t>(v)); });
    gmu.gpu.define(W(kCpContextSwitchCntl)).on_write([this](uint64_t v) { on_switch(static_cast<uint32_t>(v)); });

    const bool wrapper = gmu.board.wrapper;
    config.chip = gmu.identity.chip;
    config.gmu_chip = gmu.identity.gmu;
    config.board = gmu.board;
    config.supported_hw = 1;
    config.gpu = &gmu.gpu;
    config.gmu = &gmu.gmu;
    config.gmu_offset = FakeAdrenoA7xxGmuBoard::kGmuOffset;
    config.rscc = wrapper ? nullptr : &gmu.rscc;
    config.pdc = wrapper ? nullptr : &gmu.pdc;
    config.cx_mem = wrapper ? nullptr : &gmu.cx;
    config.gpu_bank = &gpu_bank;
    config.gmu_bank = wrapper ? nullptr : &gmu_bank;
    config.allocator = &arena;
    config.time = &gmu.time;
    config.resources = &gmu.resources;
    config.firmware = &gmu.source;
    config.interrupts = &lines;
    config.gpu_device = &gmu.gpu_device;
    config.command_db = &gmu.db;
    config.aoss = &gmu.aoss;
    config.llcc = &gmu.llcc;
    config.secure = &gmu.secure;
  }

  // After prepare(): the GMU firmware model learns where the HFI queues are, and the CP where memory is.
  void attach(hardware::adreno_a7xx::AdrenoA7xxDevice& d) {
    device = &d;
    if (!gmu.board.wrapper && d.gmu().probed()) gmu.connect_hfi(d.gmu());
  }
  // prepare(), attach(), start(): the device as the instance would bring it up.
  hardware::adreno_a7xx::DeviceError bring_up(hardware::adreno_a7xx::AdrenoA7xxDevice& d) {
    const hardware::adreno_a7xx::DeviceError prepared = d.prepare();
    if (prepared != hardware::adreno_a7xx::DeviceError::None) return prepared;
    attach(d);
    return d.start();
  }

  uint8_t* host(uint64_t gpu_address) {
    if (!device) return nullptr;
    const Optional<uint64_t> physical = device->gpu_memory().kernel_space().translate(gpu_address);
    return physical.has_value() ? hardware::driver::dma_pointer(*physical) : nullptr;
  }
  uint32_t read32(uint64_t gpu_address) {
    const uint8_t* p = host(gpu_address);
    return p ? uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24 : 0xdeadbeef;
  }
  uint64_t read64(uint64_t gpu_address) { return uint64_t{read32(gpu_address)} | uint64_t{read32(gpu_address + 4)} << 32; }
  void write32(uint64_t gpu_address, uint32_t value) {
    uint8_t* p = host(gpu_address);
    if (!p) return;
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint64_t reg64(uint32_t reg) { return gmu.gpu.peek(W(reg)) | gmu.gpu.peek(W(reg + 1)) << 32; }

  // The GPU raises `bits` of RBBM_INT_0 (and the line, if attached; else the driver polls).
  void raise_gpu(uint32_t bits) {
    using namespace hardware::adreno_a7xx::reg::gpu;
    gmu.gpu.poke(W(kRbbmInt0Status), gmu.gpu.peek(W(kRbbmInt0Status)) | bits);
    if (lines.attached(kGpuIrq)) (void)lines.raise(kGpuIrq);
  }

  // The opcodes of ring `ring` between dwords `from` and `to` (type 7 packets; type 4 as 0x10000 | register).
  std::vector<uint32_t> shape(uint64_t ring_base, uint32_t from, uint32_t to) {
    std::vector<uint32_t> out;
    const hardware::adreno_cs::Generation gen = hardware::adreno_a7xx::cs_generation(*gmu.identity.chip);
    uint32_t at = from;
    while (at != to) {
      const uint32_t header = read32(ring_base + uint64_t{at} * 4);
      const hardware::adreno_cs::PacketHeader h = hardware::adreno_cs::decode_header(gen, header);
      if (!h.ok()) break;
      out.push_back(h.is_opcode() ? h.opcode : 0x10000u | h.reg);
      at = (at + h.total_dwords()) % kRingDwords;
    }
    return out;
  }

  // No violation in any model, nothing left on.
  bool clean() const { return gmu.gpu.violations().empty() && gmu.gmu.violations().empty() && gpu_bank.violations().empty(); }

 private:
  void on_wptr(uint32_t wptr) {
    using namespace hardware::adreno_a7xx::reg::gpu;
    ++wptr_writes;
    if (cp_stalled || !device) return;
    const uint64_t base = reg64(kCpRbBase), rptr_address = reg64(kCpRbRptrAddr);
    const bool a7xx = hardware::adreno_a7xx::has_bv_pipe(*gmu.identity.chip);
    const uint64_t bv_address = a7xx ? reg64(kCpBvRbRptrAddr) : 0;
    uint32_t rptr = read32(rptr_address) % kRingDwords;
    const hardware::adreno_cs::Generation gen = hardware::adreno_a7xx::cs_generation(*gmu.identity.chip);
    bool irq = false;
    uint32_t guard = 0;
    while (rptr != wptr % kRingDwords && guard++ < kRingDwords) {
      const uint32_t header = read32(base + uint64_t{rptr} * 4);
      const hardware::adreno_cs::PacketHeader h = hardware::adreno_cs::decode_header(gen, header);
      if (!h.ok()) {
        printf("FakeAdrenoA7xxBoard: bad packet header 0x%08x at %u\n", header, rptr);
        break;
      }
      std::vector<uint32_t> payload;
      for (uint32_t i = 0; i < h.count; ++i) payload.push_back(read32(base + uint64_t{(rptr + 1 + i) % kRingDwords} * 4));
      if (h.is_opcode() && h.opcode == hardware::adreno_cs::op::kCpEventWrite7 && payload.size() >= 4) {
        const bool write = a7xx ? (payload[0] & (1u << 27)) != 0 : (payload[0] & 0xff) == 4;
        if (write && !drop_fences) {
          write32(uint64_t{payload[1]} | uint64_t{payload[2]} << 32, payload[3]);
          ++fences_written;
          fence_values.push_back(payload[3]);
          irq |= (payload[0] & 0x80000000u) != 0;
        }
      }
      rptr = (rptr + h.total_dwords()) % kRingDwords;
    }
    write32(rptr_address, rptr);
    if (bv_address) write32(bv_address, rptr);
    if (irq) raise_gpu(hardware::adreno_a7xx::kIrqCpCacheFlushTs);
  }

  void on_switch(uint32_t value) {
    using namespace hardware::adreno_a7xx::reg::gpu;
    if ((value & 1u) == 0 || !device || preempt_hangs) return;
    const uint64_t record = reg64(kCpContextSwitchPrivNonSecureRestoreAddr);
    const uint64_t base = read64(record + 0x28), rptr_address = read64(record + 0x20), bv_address = read64(record + 0x38);
    gmu.gpu.poke(W(kCpRbBase), base & 0xffffffff);
    gmu.gpu.poke(W(kCpRbBase + 1), base >> 32);
    gmu.gpu.poke(W(kCpRbRptrAddr), rptr_address & 0xffffffff);
    gmu.gpu.poke(W(kCpRbRptrAddr + 1), rptr_address >> 32);
    gmu.gpu.poke(W(kCpBvRbRptrAddr), bv_address & 0xffffffff);
    gmu.gpu.poke(W(kCpBvRbRptrAddr + 1), bv_address >> 32);
    for (uint32_t r = 0; r < device->kernel_buffers().rings(); ++r)
      if (device->kernel_buffers().ring(r).gpu_address() == base) current_ring = r;
    ++switches;
    gmu.gpu.poke(W(kCpContextSwitchCntl), value & ~1u);
    raise_gpu(hardware::adreno_a7xx::kIrqCpSw);
  }
};

}  // namespace drivertest
