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

// Host tests only: a model of an Adreno A3xx GPU's register file, CP and interrupt, written from docs/Hardware/Qualcomm/AdrenoA3xx.md 5, 7, 10, 14
// and 15:
//   - RBBM_INT_0_STATUS collects the bits the model raises; RBBM_INT_CLEAR_CMD clears them; when (status & RBBM_INT_0_MASK) is non-zero the `irq`
//     callback runs (the test points it at FakeInterruptLines::raise);
//   - the CP runs while CP_ME_CNTL is 0: writing CP_RB_WPTR executes the ring from RPTR up to WPTR (ring base CP_RB_BASE, size from CP_RB_CNTL.BUFSZ),
//     packet by packet: type-0 register writes (into the register file; a write to a protected range while CP_PROTECT_CTRL is on raises bit 16 and
//     records CP_PROTECT_STATUS), type-2 fillers, and the type-3 packets CP_ME_INIT (recorded), CP_INDIRECT_BUFFER(_PFD) (the buffer runs, one
//     nested level; CP_IB1_BASE/BUFSZ show it), CP_EVENT_WRITE (CACHE_FLUSH_TS writes its value to its address and raises bit 20 with the IRQ bit),
//     CP_MEM_WRITE, CP_WAIT_FOR_IDLE, CP_NOP; any other opcode raises bit 9 (CP_OPCODE_ERROR) and halts the CP;
//   - `hang` stops the CP (RPTR does not move, RBBM_STATUS.GPU_BUSY reads 1); RBBM_SW_RESET_CMD = 1 resets the CP and the registers;
//   - VBIF_XIN_HALT_CTRL1 acknowledges the ports of CTRL0 unless `vbif_stuck`;
//   - RBBM_PERFCTR_RBBM_1_LO/HI read `busy_cycles`.
// GPU addresses are host addresses (DmaArena hands out memory below 4 GiB, and dma_bus_address() is the identity on the host).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoA3xxGpu {
 public:
  static constexpr uint64_t kWindowBytes = 0x10000;

  RegisterModel regs;
  std::function<void()> irq;
  // When set, an IB the ring calls is handed to this (base, dwords) instead of being run here: a render model (FakeAdrenoA3xxRender.hpp) runs it.
  // False raises the opcode error, as a packet the CP does not know would.
  std::function<bool(uint32_t, uint32_t)> run_ib;
  bool hang = false;
  bool vbif_stuck = false;
  uint64_t busy_cycles = 0;

  std::vector<std::vector<uint32_t>> me_inits;     // payloads of CP_ME_INIT
  std::vector<uint32_t> executed_opcodes;           // type-3 opcodes in execution order
  uint32_t resets = 0;
  uint32_t fences_written = 0;

  explicit FakeAdrenoA3xxGpu(EventLog* log = nullptr) : regs("gpu", kWindowBytes, log) {
    using namespace hardware::adreno_a3xx;
    define_all();
  }

  // Raises INT_0 bits from outside (a test of an interrupt the CP does not produce).
  void raise(uint32_t bits) {
    regs.poke_bits(b(hardware::adreno_a3xx::reg::kRbbmInt0Status), bits);
    deliver();
  }
  uint32_t int_status() const { return static_cast<uint32_t>(regs.peek(b(hardware::adreno_a3xx::reg::kRbbmInt0Status))); }
  bool me_running() const { return (regs.peek(b(hardware::adreno_a3xx::reg::kCpMeCntl)) & (1u << 28)) == 0 && me_released_; }
  uint32_t rptr() const { return rptr_; }

 private:
  static constexpr uint64_t b(uint32_t dword) { return uint64_t{dword} * 4; }

  // The one place the model turns a GPU address into memory (identity on the host; the test owns the buffers).
  static uint32_t* host(uint64_t address) { return reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(address)); }
  static uint32_t load(uint64_t address) {
    uint32_t value;
    memcpy(&value, host(address), 4);
    return value;
  }
  static void store(uint64_t address, uint32_t value) { memcpy(host(address), &value, 4); }

  void define_all() {
    using namespace hardware::adreno_a3xx;
    regs.define(b(reg::kRbbmIntClearCmd)).clears(b(reg::kRbbmInt0Status));
    regs.define(b(reg::kRbbmInt0Status)).read_only();
    regs.define(b(reg::kRbbmInt0Mask)).on_write([this](uint64_t) { deliver(); });
    regs.define(b(reg::kRbbmStatus)).read_only().on_read([this](uint64_t) -> uint64_t { return hang ? kRbbmStatusGpuBusy : 0; });
    regs.define(b(reg::kRbbmSwResetCmd)).on_write([this](uint64_t value) {
      if (value & 1) reset_gpu();
    });
    regs.define(b(reg::kCpMeCntl)).reset_value(1u << 28).on_write([this](uint64_t value) { me_released_ = (value & (1u << 28)) == 0; });
    regs.define(b(reg::kCpRbBase)).on_write([this](uint64_t) { set_rptr(0); });
    regs.define(b(reg::kCpRbRptr)).read_only();
    regs.define(b(reg::kCpRbWptr)).on_write([this](uint64_t value) { run(static_cast<uint32_t>(value)); });
    regs.define(b(reg::kVbifXinHaltCtrl1)).read_only().on_read([this](uint64_t) -> uint64_t {
      return vbif_stuck ? 0 : regs.peek(b(reg::kVbifXinHaltCtrl0));
    });
    regs.define(b(reg::kRbbmPerfctrRbbm1Lo)).read_only().on_read([this](uint64_t) -> uint64_t { return busy_cycles & 0xFFFFFFFFu; });
    regs.define(b(reg::kRbbmPerfctrRbbm1Hi)).read_only().on_read([this](uint64_t) -> uint64_t { return busy_cycles >> 32; });
  }

  void reset_gpu() {
    ++resets;
    hang = false;
    halted_ = false;
    me_released_ = false;
    rptr_ = 0;
    // (the register file back to reset values; the hooks stay)
    regs.reset();
  }

  void set_rptr(uint32_t value) {
    rptr_ = value;
    regs.poke(b(hardware::adreno_a3xx::reg::kCpRbRptr), value);
  }

  void deliver() {
    using namespace hardware::adreno_a3xx;
    const uint64_t pending = regs.peek(b(reg::kRbbmInt0Status)) & regs.peek(b(reg::kRbbmInt0Mask));
    if (pending && irq) irq();
  }

  uint32_t ring_dwords() const {
    const uint32_t bufsz = static_cast<uint32_t>(regs.peek(b(hardware::adreno_a3xx::reg::kCpRbCntl))) & 0x3f;
    return bufsz >= 2 && bufsz < 24 ? 2u << bufsz : 0;
  }

  bool protected_register(uint32_t reg) const {
    using namespace hardware::adreno_a3xx;
    if ((regs.peek(b(reg::kCpProtectCtrl)) & 7) == 0) return false;
    for (const ProtectRange& range : kProtectRanges)
      if (reg >= range.first && reg - range.first < range.count) return true;
    return false;
  }

  void raise_bits(uint32_t bits) { regs.poke_bits(b(hardware::adreno_a3xx::reg::kRbbmInt0Status), bits); }

  // Executes one packet stream read through `fetch`. False when the CP halted.
  bool execute(const std::function<uint32_t(uint32_t)>& fetch, uint32_t dwords, int level, uint32_t* consumed) {
    using namespace hardware::adreno_a3xx;
    using hardware::adreno_cs::PacketType;
    namespace op = hardware::adreno_cs::op;
    uint32_t at = 0;
    while (at < dwords) {
      const hardware::adreno_cs::PacketHeader h = hardware::adreno_cs::decode_header(hardware::adreno_cs::Generation::A3xx, fetch(at));
      if (!h.ok() || at + h.total_dwords() > dwords) {
        raise_bits(int0::kReservedBitError);
        *consumed = at;
        return false;
      }
      auto payload = [&](uint32_t i) { return fetch(at + 1 + i); };
      if (h.type == PacketType::Type0) {
        for (uint32_t i = 0; i < h.count; ++i) {
          const uint32_t reg = h.same_register ? h.reg : h.reg + i;
          if (protected_register(reg)) {
            regs.poke(b(reg::kCpProtectStatus), 0x80000000u | reg);
            raise_bits(int0::kRegProtectFault);
            *consumed = at;
            return false;
          }
          regs.write32(b(reg), payload(i));
        }
      } else if (h.type == PacketType::Type3) {
        executed_opcodes.push_back(h.opcode);
        switch (h.opcode) {
          case op::kCpNop:
          case op::kCpWaitForIdle: break;
          case op::kCpMeInit: {
            std::vector<uint32_t> p;
            for (uint32_t i = 0; i < h.count; ++i) p.push_back(payload(i));
            me_inits.push_back(p);
            break;
          }
          case op::kCpIndirectBufferPfd:
          case op::kCpIndirectBuffer: {
            if (level >= 2 || h.count < 2) {
              raise_bits(int0::kOpcodeError);
              *consumed = at;
              return false;
            }
            const uint32_t base = payload(0), size = payload(1);
            const uint32_t base_reg = level == 0 ? 0x458 : 0x45a;
            regs.poke(b(base_reg), base);
            regs.poke(b(base_reg + 1), size);
            if (level == 0 && run_ib) {
              if (!run_ib(base, size)) {
                raise_bits(int0::kOpcodeError);
                *consumed = at;
                return false;
              }
              regs.poke(b(base_reg + 1), 0);
              break;
            }
            uint32_t used = 0;
            if (!execute([&](uint32_t i) { return load(uint64_t{base} + uint64_t{i} * 4); }, size, level + 1, &used)) {
              *consumed = at;
              return false;
            }
            regs.poke(b(base_reg + 1), 0);
            break;
          }
          case op::kCpEventWrite: {
            const uint32_t control = payload(0);
            if ((control & 0xff) == hardware::adreno_cs::event::kCacheFlushTs && h.count >= 3) {
              store(payload(1), payload(2));
              ++fences_written;
              if (control & 0x80000000u) raise_bits(int0::kCacheFlushTs);
            }
            break;
          }
          case op::kCpMemWrite:
            for (uint32_t i = 1; i < h.count; ++i) store(uint64_t{payload(0)} + uint64_t{i - 1} * 4, payload(i));
            break;
          default:
            raise_bits(int0::kOpcodeError);
            *consumed = at;
            return false;
        }
      }
      at += h.total_dwords();
    }
    *consumed = at;
    return true;
  }

  void run(uint32_t wptr) {
    using namespace hardware::adreno_a3xx;
    if (!me_running() || hang || halted_) return;
    const uint32_t size = ring_dwords();
    if (size == 0) return;
    const uint64_t base = regs.peek(b(reg::kCpRbBase));
    const uint32_t pending = (wptr + size - rptr_) % size;
    const uint32_t start = rptr_;
    uint32_t consumed = 0;
    const bool ok = execute([&](uint32_t i) { return load(base + uint64_t{(start + i) % size} * 4); }, pending, 0, &consumed);
    set_rptr((start + consumed) % size);
    if (!ok) halted_ = true;
    deliver();
  }

  bool me_released_ = false;
  bool halted_ = false;
  uint32_t rptr_ = 0;
};

}  // namespace drivertest
