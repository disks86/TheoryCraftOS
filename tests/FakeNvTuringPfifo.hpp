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

// Host tests only: the interrupt side of the Turing PFIFO without GSP-RM, from docs/Hardware/Nvidia/TuringAndLater.md 5.1, 5.3, 5.4 and
// 14.2, on a BAR0 register model (the TU104 FIFO of FakeNvTuringFifo.hpp defines the rest). Defined here:
//
//   - PMC (5.1): 0x000100 reads the pending stall bits; bit 8 (FIFO) is INTR_0 & INTR_EN_0 != 0 of PFIFO; 0x000160 / 0x000180 set and
//     clear a PMC enable word the model keeps (it does not gate 0x000100 on it: the driver must not rely on that);
//   - PFIFO INTR_0 (0x002100): write one to clear, except bit 1 CTXSW_TIMEOUT, which reads 1 while INTR_CTXSW_TIMEOUT (0x002a30) is not
//     zero (it clears at that source); INTR_EN_0 (0x002140) plain; BIND_ERROR / SCHED_ERROR codes (0x00252c / 0x00254c) read only;
//     CHSW_ERROR (0x00256c), INTR_PBDMA_ID (0x0025a0), INTR_RUNLIST (0x002a00) and INTR_CTXSW_TIMEOUT (0x002a30) write one to clear;
//     CTXSW_TIMEOUT_INFO(e) (0x003200 + 4e) read only;
//   - PBDMA i (0x040000 + 0x2000 i, four of them): INTR_0 (+0x108) and INTR_1 (+0x148) write one to clear, their enables, METHOD0
//     (+0x0c0), DATA0 (+0x0c4), CHANNEL (+0x120), TARGET (+0x0ac);
//   - PREEMPT (0x002634) and PCCSR_CHANNEL(chid) (0x800004 + 8 chid) as plain storage, recorded.
//
// Assumptions of this model (switches where the document leaves room):
//   - INTR_PBDMA_ID and INTR_0 bit 29 latch until written back (5.3 says "write the bit back after handling that PBDMA"); a raise sets
//     both. If the hardware reflects them instead, the driver's write-backs are harmless.
//   - Raising an error stores METHOD0 / DATA0 / CHANNEL as the PBDMA would have them at the faulting method.
#pragma once
#include <stdint.h>
#include <atomic>
#include "RegisterModel.hpp"

namespace nvturingtest {

class FakeNvTuringPfifo {
 public:
  static constexpr uint32_t kPbdmas = 4;
  static uint32_t pbdma(uint32_t i) { return 0x040000 + 0x2000 * i; }

  explicit FakeNvTuringPfifo(drivertest::RegisterModel& bar0) : bar0_(bar0) {
    bar0.define(0x000100).read_only().on_read([this](uint64_t) -> uint64_t { return fifo_pending() ? 0x100u : 0u; });
    bar0.define(0x000160).on_write([this](uint64_t v) { pmc_enable.fetch_or(uint32_t(v)); });
    bar0.define(0x000180).on_write([this](uint64_t v) { pmc_enable.fetch_and(~uint32_t(v)); });
    bar0.define(0x002100).write_one_to_clear().on_read([this](uint64_t v) -> uint64_t {
      return (v & ~uint64_t{2}) | (bar0_.peek(0x002a30) != 0 ? 2u : 0u);
    });
    bar0.define(0x002140);
    bar0.define(0x00252c).read_only();
    bar0.define(0x00254c).read_only();
    bar0.define(0x00256c).write_one_to_clear();
    bar0.define(0x0025a0).write_one_to_clear();
    bar0.define(0x002a00).write_one_to_clear();
    bar0.define(0x002a30).write_one_to_clear();
    for (uint32_t e = 0; e < 16; ++e) bar0.define(0x003200 + 4 * e).read_only();
    bar0.define(0x002634);
    for (uint32_t i = 0; i < kPbdmas; ++i) {
      const uint32_t b = pbdma(i);
      bar0.define(b + 0x108).write_one_to_clear();
      bar0.define(b + 0x10c);
      bar0.define(b + 0x148).write_one_to_clear();
      bar0.define(b + 0x14c);
      bar0.define(b + 0x0c0);
      bar0.define(b + 0x0c4);
      bar0.define(b + 0x120);
      bar0.define(b + 0x0ac);
    }
  }

  // For a model added after the FIFO set-up ran on plain storage: the status registers as the set-up's write-one-to-clear writes would
  // have left them (clear).
  void clear_status() {
    for (const uint32_t r : {0x002100u, 0x0025a0u, 0x00256cu, 0x002a00u, 0x002a30u}) bar0_.poke(r, 0);
    for (uint32_t i = 0; i < kPbdmas; ++i) {
      bar0_.poke(pbdma(i) + 0x108, 0);
      bar0_.poke(pbdma(i) + 0x148, 0);
    }
  }
  // INTR_0 & INTR_EN_0 of PFIFO, as PMC bit 8 shows it.
  bool fifo_pending() const {
    const uint64_t intr = (bar0_.peek(0x002100) & ~uint64_t{2}) | (bar0_.peek(0x002a30) != 0 ? 2u : 0u);
    return (intr & bar0_.peek(0x002140)) != 0;
  }
  void raise_intr(uint32_t bits) { bar0_.poke_bits(0x002100, bits); }
  // A PBDMA error: its INTR_0 / INTR_1 bits, the faulting method and channel, INTR_PBDMA_ID and INTR_0 bit 29.
  void raise_pbdma(uint32_t i, uint32_t intr0, uint32_t intr1, uint32_t channel, uint32_t method = 0x80000040u, uint32_t data = 0x1234) {
    const uint32_t b = pbdma(i);
    bar0_.poke_bits(b + 0x108, intr0);
    bar0_.poke_bits(b + 0x148, intr1);
    bar0_.poke(b + 0x120, channel);
    bar0_.poke(b + 0x0c0, method);
    bar0_.poke(b + 0x0c4, data);
    bar0_.poke_bits(0x0025a0, 1u << i);
    bar0_.poke_bits(0x002100, 1u << 29);
  }
  // A context switch timeout of engine `e` with CTXSW_TIMEOUT_INFO `info` (14.2: bits 15:14 state, 29:16 next TSG, 13:0 previous TSG,
  // 31:30 not zero for a record that is no real timeout).
  void raise_ctxsw(uint32_t e, uint32_t info) {
    bar0_.poke(0x003200 + 4 * e, info);
    bar0_.poke_bits(0x002a30, 1u << e);
  }
  bool quiet() const {
    bool any = (bar0_.peek(0x002100) & ~uint64_t{2}) != 0 || bar0_.peek(0x002a30) != 0 || bar0_.peek(0x0025a0) != 0;
    for (uint32_t i = 0; i < kPbdmas; ++i) any |= bar0_.peek(pbdma(i) + 0x108) != 0 || bar0_.peek(pbdma(i) + 0x148) != 0;
    return !any;
  }

  std::atomic<uint32_t> pmc_enable{0};

 private:
  drivertest::RegisterModel& bar0_;
};

}  // namespace nvturingtest
