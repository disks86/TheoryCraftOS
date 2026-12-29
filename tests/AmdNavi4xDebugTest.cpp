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

// Host test of the debugger wave access (docs/Hardware/AMD/Navi4x.md 15.4, SQ_IND_INDEX / SQ_IND_DATA) and of the registers user mode
// may read (15.6, READ_MMR_REG) against the register model: the exact selection, index and data accesses, the restored broadcast,
// every refusal leaving the device untouched, and several threads reading different engines at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDebug.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_index_value() {
  CHECK(sq_ind_index(0, 0, 0, false) == 0);
  CHECK(sq_ind_index(31, 63, 0xFFFF, true) == (31u | (63u << 5) | (1u << 11) | (0xFFFFu << 16)));
  CHECK(sq_ind_index(5, 2, 0x204, false) == (5u | (2u << 5) | (0x204u << 16)));
}

void test_read_wave() {
  FakeNavi4xGpu gpu;
  GfxIndex index(gpu.mmio);
  const uint64_t data = gpu.at(reg::kSqIndData);
  uint32_t next = 100;
  gpu.regs.define(data).on_read([&](uint64_t) -> uint64_t { return next++; });
  uint32_t out[4] = {};
  WaveAddress w;
  w.se = 2;
  w.sa = 1;
  w.wave = 7;
  w.workitem = 3;
  CHECK(read_wave_registers(index, w, 0x200, ArrayView<uint32_t>(out, 4)) == WaveReadStatus::kOk);
  CHECK(out[0] == 100 && out[3] == 103);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGrbmGfxIndex), GfxIndex::value(2, 1, GfxIndex::kBroadcast)},
                                {gpu.at(reg::kSqIndIndex), sq_ind_index(7, 3, 0x200, true)},
                                {gpu.at(reg::kGrbmGfxIndex), kGfxIndexBroadcast}}));
  CHECK(gpu.regs.read_count(data) == 4);

  // One register: no auto-increment.
  gpu.regs.clear_log();
  CHECK(read_wave_registers(index, w, 0xFFFF, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kOk);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kSqIndIndex)) == std::vector<uint64_t>{sq_ind_index(7, 3, 0xFFFF, false)});

  // Refusals: nothing touched.
  gpu.regs.clear_log();
  WaveAddress bad = w;
  bad.se = kDebugShaderEngines;
  CHECK(read_wave_registers(index, bad, 0, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kBadAddress);
  bad = w;
  bad.sa = kDebugArraysPerEngine;
  CHECK(read_wave_registers(index, bad, 0, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kBadAddress);
  bad = w;
  bad.wave = kWaveIds;
  CHECK(read_wave_registers(index, bad, 0, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kBadAddress);
  bad = w;
  bad.workitem = kWorkitemIds;
  CHECK(read_wave_registers(index, bad, 0, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kBadAddress);
  CHECK(read_wave_registers(index, w, 0xFFFE, ArrayView<uint32_t>(out, 4)) == WaveReadStatus::kBadRange);
  CHECK(read_wave_registers(index, w, kIndirectRegisters, ArrayView<uint32_t>(out, 1)) == WaveReadStatus::kBadRange);
  CHECK(read_wave_registers(index, w, 0, ArrayView<uint32_t>()) == WaveReadStatus::kOk);   // nothing to read: nothing touched
  CHECK(gpu.regs.accesses().empty());
  CHECK(gpu.regs.violations().empty());
}

void test_user_registers() {
  FakeNavi4xGpu gpu;
  GfxIndex index(gpu.mmio);
  AmdNavi4xUserRegisters source(gpu.mmio, index);
  for (const reg::Reg& r : kUserReadable) {
    CHECK(user_readable(gpu.mmio, gpu.word(r)));
    gpu.regs.poke(gpu.at(r), gpu.word(r) ^ 0x5A5A0000u);
  }
  CHECK(!user_readable(gpu.mmio, gpu.word(reg::kGrbmGfxIndex)) && !user_readable(gpu.mmio, gpu.word(reg::kSqIndData)));
  uint32_t value = 0;
  const uint32_t all = hardware::amd_core::kReadMmrBroadcast;
  // Broadcast at both levels: a plain read.
  CHECK(source.read(all, all, gpu.word(reg::kGbAddrConfig), &value) && value == (gpu.word(reg::kGbAddrConfig) ^ 0x5A5A0000u));
  CHECK(gpu.regs.writes().empty());
  // One engine, every array: selected, read, broadcast restored.
  CHECK(source.read(3, all, gpu.word(reg::kGrbmStatusSe3), &value));
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGrbmGfxIndex), GfxIndex::value(3, GfxIndex::kBroadcast, GfxIndex::kBroadcast)},
                                {gpu.at(reg::kGrbmGfxIndex), kGfxIndexBroadcast}}));
  gpu.regs.clear_log();
  CHECK(source.read(all, 1, gpu.word(reg::kCpStat), &value));
  CHECK(gpu.regs.writes_to(gpu.at(reg::kGrbmGfxIndex)).front() == GfxIndex::value(GfxIndex::kBroadcast, 1, GfxIndex::kBroadcast));
  // Refusals touch nothing.
  gpu.regs.clear_log();
  CHECK(!source.read(all, all, gpu.word(reg::kGrbmGfxIndex), &value));
  CHECK(!source.read(all, all, 0xFFFFFFFFu, &value));
  CHECK(!source.read(kDebugShaderEngines, all, gpu.word(reg::kGrbmStatus), &value));
  CHECK(!source.read(0, kDebugArraysPerEngine, gpu.word(reg::kGrbmStatus), &value));
  CHECK(gpu.regs.accesses().empty());
}

void test_threads() {
  FakeNavi4xGpu gpu;
  GfxIndex index(gpu.mmio);
  // SQ_IND_DATA answers with the engine selected now: a read under somebody else's selection shows up as a wrong value.
  const uint64_t select = gpu.at(reg::kGrbmGfxIndex);
  gpu.regs.define(gpu.at(reg::kSqIndData)).on_read([&](uint64_t) -> uint64_t { return (gpu.regs.peek(select) >> 16) & 0xFF; });
  int wrong = 0;
  std::vector<std::thread> threads;
  for (uint32_t se = 0; se < kDebugShaderEngines; ++se) {
    threads.emplace_back([&, se] {
      uint32_t out[8];
      WaveAddress w;
      w.se = se;
      for (int i = 0; i < 200; ++i) {
        if (read_wave_registers(index, w, 0, ArrayView<uint32_t>(out, 8)) != WaveReadStatus::kOk) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
        for (uint32_t v : out) {
          if (v != se) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(wrong == 0 && gpu.regs.peek(select) == kGfxIndexBroadcast);
}

}  // namespace

int main() {
  test_index_value();
  test_read_wave();
  test_user_registers();
  test_threads();
  if (g_failed) {
    printf("AmdNavi4xDebugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xDebugTest: all passed\n");
  return 0;
}
