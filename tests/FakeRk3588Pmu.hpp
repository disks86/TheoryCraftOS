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

// Host test models of the two RK3588 blocks Rknn/Rk3588Power drives, from docs/Hardware/Rockchip/RknnNpu.md section 4: the PMU's NPU power domains
// (FakeRk3588Pmu, with switches that hold a status back) and the NPU's gates and soft resets in the CRU (FakeRk3588Cru). Used by tests/RknnPowerTest.cpp
// (the power sequences by themselves) and tests/RknnRegistrationTest.cpp (the unit brought up through the registry on its own power).
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include "DriverEventLog.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// The PMU as section 4.4 describes it, on a RegisterModel: the status registers follow the power, memory power and idle request registers, unless a
// switch holds one of them.
struct FakeRk3588Pmu {
  RegisterModel model;
  std::mutex mutex;
  uint32_t off = 0x3A;          // the power register's bits (1 = off): NPU 1, NPUTOP 3, NPU1 4, NPU2 5
  uint32_t memory_off = 0x38;   // by power bit position
  uint32_t idle = 0x0E;         // the idle request bits 1, 2, 3
  // Switches: bits (by power bit, or request bit for the idle ones) that do not follow.
  uint32_t never_on = 0, never_off = 0, chain_stuck = 0, memory_never_off = 0, memory_never_on = 0, acknowledge_stuck = 0, idle_stuck = 0;
  bool retain_memory = false;   // a power-off leaves the memory on, so the next power-on has to cycle it
  uint32_t shown_off = 0x3A, shown_memory_off = 0x38, shown_ack = 0x0E, shown_idle = 0x0E, shown_chain = 0;
  // Called, with the model unlocked, after a write changed the power, the memory power or the idle requests (a test wires its core models to it).
  std::function<void()> changed;

  explicit FakeRk3588Pmu(EventLog* log) : model("pmu", 0x400, log) {
    model.define(0x14C).on_write([this](uint64_t v) { on_power(static_cast<uint32_t>(v)); });
    model.define(0x1A0).on_write([this](uint64_t v) { on_memory(static_cast<uint32_t>(v)); });
    model.define(0x10C).on_write([this](uint64_t v) { on_idle(static_cast<uint32_t>(v)); });
    show();
  }
  void on_power(uint32_t v) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      const uint32_t mask = v >> 16, was = off;
      off = (off & ~mask) | (v & mask);
      const uint32_t went_on = was & ~off, went_off = off & ~was;
      memory_off &= ~went_on;   // the memory comes up with the domain
      if (!retain_memory) memory_off |= went_off;
      shown_off = (shown_off & ~(went_on & ~never_on)) | (went_off & ~never_off);
      shown_chain = (shown_chain | (went_on & ~chain_stuck)) & ~went_off;
      shown_memory_off = memory_off;
      show();
    }
    if (changed) changed();
  }
  void on_memory(uint32_t v) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      const uint32_t mask = v >> 16, was = memory_off;
      memory_off = (memory_off & ~mask) | (v & mask);
      shown_memory_off = (shown_memory_off | ((memory_off & ~was) & ~memory_never_off)) & ~((was & ~memory_off) & ~memory_never_on);
      show();
    }
    if (changed) changed();
  }
  void on_idle(uint32_t v) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      const uint32_t mask = v >> 16, was = idle;
      idle = (idle & ~mask) | (v & mask);
      const uint32_t changed = was ^ idle;
      shown_ack = (shown_ack & ~(changed & ~acknowledge_stuck)) | (idle & changed & ~acknowledge_stuck);
      shown_idle = (shown_idle & ~(changed & ~idle_stuck)) | (idle & changed & ~idle_stuck);
      show();
    }
    if (changed) changed();
  }
  // Puts the derived registers where the driver reads them. (mutex held)
  void show() {
    model.poke(0x180, shown_off & 0x02);                                                              // status: NPU's bit, 1 = off
    model.poke(0x290, (shown_off & 0x08 ? 0 : 0x04) | (shown_off & 0x10 ? 0 : 0x08) | (shown_off & 0x20 ? 0 : 0x10));   // repair status: 1 = on
    model.poke(0x1F0, shown_chain);
    model.poke(0x1F8, (shown_memory_off & 0x38) << 8);                                                // memory status bits 11, 12, 13
    model.poke(0x118, shown_ack);
    model.poke(0x120, shown_idle);
  }
  void clear_switches() {
    std::lock_guard<std::mutex> guard(mutex);
    never_on = never_off = chain_stuck = memory_never_off = memory_never_on = acknowledge_stuck = idle_stuck = 0;
    shown_off = off;
    shown_memory_off = memory_off;
    shown_ack = shown_idle = idle;
    shown_chain = ~off & 0x3A;
    show();
  }
  // What a model of the cores asks: whether the domain with this power bit is on, and whether the bus with this request bit was asked to idle.
  bool on(uint32_t power_bit) {
    std::lock_guard<std::mutex> guard(mutex);
    return ((off >> power_bit) & 1) == 0;
  }
  bool idle_requested(uint32_t request_bit) {
    std::lock_guard<std::mutex> guard(mutex);
    return ((idle >> request_bit) & 1) != 0;
  }
  bool all_off() {
    std::lock_guard<std::mutex> guard(mutex);
    return off == 0x3A && idle == 0x0E;
  }
};

// The NPU's part of the CRU (section 4.2 and 4.3) on a RegisterModel: the four gate registers and the three soft reset registers with their write masks
// (bits 31:16 of a write say which of bits 15:0 it changes). Every NPU gate starts gated and every reset released, as the driver leaves them.
struct FakeRk3588Cru {
  RegisterModel model;
  std::mutex mutex;
  static constexpr uint32_t kGateRegisters[4] = {0x86C, 0x870, 0x874, 0x878};
  static constexpr uint32_t kGateBits[4] = {0x005, 0x005, 0x013, 0x142};     // ACLK/HCLK_NPU1; ACLK/HCLK_NPU2; HCLK_NPU_ROOT, CLK_NPU_DSU0, PCLK_NPU_ROOT; HCLK_NPU_CM0_ROOT, ACLK/HCLK_NPU0
  static constexpr uint32_t kResetRegisters[3] = {0xA6C, 0xA70, 0xA78};
  uint32_t gates[4] = {0x005, 0x005, 0x013, 0x142};   // 1 = gated
  uint32_t resets[3] = {0, 0, 0};                     // 1 = in reset
  uint32_t unmasked_writes = 0;                       // writes that named no bit, or set a bit their mask did not name
  // Called, with the model unlocked, after a write to one of these registers.
  std::function<void()> changed;

  explicit FakeRk3588Cru(EventLog* log) : model("cru", 0x1000, log) {
    for (uint32_t i = 0; i < 4; ++i) model.define(kGateRegisters[i]).on_write([this, i](uint64_t v) { apply(&gates[i], static_cast<uint32_t>(v)); });
    for (uint32_t i = 0; i < 3; ++i) model.define(kResetRegisters[i]).on_write([this, i](uint64_t v) { apply(&resets[i], static_cast<uint32_t>(v)); });
  }
  void apply(uint32_t* state, uint32_t v) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      const uint32_t mask = v >> 16;
      unmasked_writes += mask == 0 || ((v & 0xFFFF) & ~mask) != 0;
      *state = (*state & ~mask) | (v & mask);
    }
    if (changed) changed();
  }
  bool gate_open(uint32_t offset, uint32_t bit) {
    std::lock_guard<std::mutex> guard(mutex);
    for (uint32_t i = 0; i < 4; ++i)
      if (kGateRegisters[i] == offset) return ((gates[i] >> bit) & 1) == 0;
    return false;
  }
  bool in_reset(uint32_t offset, uint32_t bit) {
    std::lock_guard<std::mutex> guard(mutex);
    for (uint32_t i = 0; i < 3; ++i)
      if (kResetRegisters[i] == offset) return ((resets[i] >> bit) & 1) != 0;
    return false;
  }
  // Every NPU gate is gated and no NPU reset is asserted.
  bool all_gated() {
    std::lock_guard<std::mutex> guard(mutex);
    bool quiet = true;
    for (uint32_t i = 0; i < 4; ++i) quiet &= (gates[i] & kGateBits[i]) == kGateBits[i];
    for (uint32_t i = 0; i < 3; ++i) quiet &= resets[i] == 0;
    return quiet;
  }
};

}  // namespace drivertest
