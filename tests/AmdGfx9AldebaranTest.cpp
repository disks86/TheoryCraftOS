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

// Host test of the Aldebaran specifics of docs/Hardware/AMD/Vega.md 15.4 (and the SQ_CONFIG1 bit of 7.5 step 3.9), against
// FakeAmdGfx9Gpu: the power-brake writes under full broadcast with the CAC indirect read-modify-write, the SQ_TIMEOUT_CONFIG value rules
// and the per-SE writes, the per-CU status walk (every CU selected and cleared, the non-zero ones reported, more than the output holds),
// the driver's wave-slot rule, the wave register reads, the debug traps of the older parts, the SQ_CONFIG1 firmware gate, and every
// refusal on the wrong chip.
#include <stdio.h>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Aldebaran.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace g942 = hardware::amd_gfx9::reg::gc942;
namespace core = hardware::amd_core;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

W w(hardware::amd_gfx9::reg::Reg r, uint64_t v) { return {gc_byte(r), v}; }

struct Rig {
  explicit Rig(Chip chip = Chip::kAldebaran) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), alde(gc) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Aldebaran alde;
};

uint32_t index_value(uint32_t se, uint32_t sh, uint32_t cu) { return grbm_gfx_index_value(se, sh, cu); }

void test_values() {
  CHECK(sq_timeout_config_value(true, 5).value() == (0x40u | 5));
  CHECK(sq_timeout_config_value(true, 0).value() == (0x40u | 0x23));
  CHECK(sq_timeout_config_value(true, 0x24).value() == (0x40u | 0x23));
  CHECK(sq_timeout_config_value(true, 0x23).value() == (0x40u | 0x23));
  CHECK(sq_timeout_config_value(false, 0x30).value() == 0x30u);
  CHECK(sq_timeout_config_value(false, 0).value() == 0u);
  CHECK(!sq_timeout_config_value(false, 64));
  // Wave slots: (i << 1) & status for i = 0..31.
  WaveSlot slots[32];
  CHECK_EQ(timeout_wave_slots(0, 8, ArrayView<WaveSlot>(slots)), 0);
  CHECK_EQ(timeout_wave_slots(0x2, 8, ArrayView<WaveSlot>(slots)), 16);   // every odd i has bit 1 of i << 1 set
  CHECK(slots[0].simd == 0 && slots[0].wave == 1);
  CHECK(slots[1].simd == 0 && slots[1].wave == 3);
  CHECK(slots[4].simd == 1 && slots[4].wave == 1);
  CHECK_EQ(timeout_wave_slots(0x40, 8, ArrayView<WaveSlot>(slots)), 0);   // bit 6 of i << 1 is bit 5 of i: i = 32 and up, none
  CHECK_EQ(timeout_wave_slots(0x80000000u, 10, ArrayView<WaveSlot>(slots)), 0);   // bit 31 of i << 1 needs i >= 2^30
  CHECK_EQ(timeout_wave_slots(0xFFFFFFFFu, 8, ArrayView<WaveSlot>(slots, 4)), 31);   // counts past the output
  CHECK(slots[3].simd == 0 && slots[3].wave == 4);
  CHECK_EQ(timeout_wave_slots(0xFFFFFFFFu, 0, ArrayView<WaveSlot>(slots)), 0);
  CHECK_EQ(sq_ind_index_value(2, 5, WaveRegister::kExecHi), 5u | (2u << 4) | (1u << 13) | (0x27Fu << 16));
}

void test_power_brake() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(g942::kGcThrottleCtrl1), 0x3);
  rig.gpu.bar.poke(gc_byte(g942::kGcCacIndData), 0xFFF00007u);
  // Index then data; the data register only "means" PWRBRK_STALL_PATTERN_CTRL after the index write.
  rig.gpu.bar.clear_log();
  CHECK(rig.alde.enable_power_brake() == GcStatus::kOk);
  const std::vector<W> expected = {
      w(gcr::kGrbmGfxIndex, 0xE0000000u),
      w(g942::kGcThrottleCtrl, 0x8),
      w(g942::kGcThrottleCtrl1, 0x00100003),
      w(g942::kGcCacIndIndex, 0x143),
      w(g942::kGcCacIndData, (0xFFF00007u & ~(0x1Fu << 15)) | (0x12u << 15)),
      w(gcr::kGrbmGfxIndex, 0xE0000000u),
  };
  const bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  Rig arct(Chip::kArcturus);
  arct.gpu.bar.clear_log();
  CHECK(arct.alde.enable_power_brake() == GcStatus::kBadArgument);
  CHECK_EQ(arct.gpu.bar.write_count(), 0);
}

void test_watchdog() {
  Rig rig;
  GcConfig config{4, 1, 4, 2};
  rig.gpu.bar.clear_log();
  CHECK(rig.alde.enable_sq_watchdog(config, true, 0x10) == GcStatus::kOk);
  std::vector<W> expected;
  for (uint32_t se = 0; se < 4; ++se) {
    expected.push_back(w(gcr::kGrbmGfxIndex, index_value(se, kBroadcast, kBroadcast)));
    expected.push_back(w(g942::kSqTimeoutConfig, 0x50));
  }
  CHECK(rig.gpu.bar.wrote_in_order(expected));
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(g942::kSqTimeoutConfig)).size(), 4);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), 0xE0000000u);
  rig.gpu.bar.clear_log();
  CHECK(rig.alde.enable_sq_watchdog(config, false, 64) == GcStatus::kBadArgument);
  CHECK(rig.alde.enable_sq_watchdog(GcConfig{}, true, 1) == GcStatus::kBadArgument);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  Rig vega20(Chip::kVega20);
  CHECK(vega20.alde.enable_sq_watchdog(config, true, 1) == GcStatus::kBadArgument);
}

void test_timeout_walk() {
  Rig rig;
  // SQ_TIMEOUT_STATUS banked per (se, sh, cu); a write stores into the selected copy.
  std::mutex mutex;
  std::map<uint32_t, uint32_t> status;
  status[index_value(1, 0, 2)] = 0x6;
  status[index_value(3, 0, 0)] = 0x2;
  status[index_value(0, 0, 3)] = 0x80;
  rig.gpu.bar.define(gc_byte(g942::kSqTimeoutStatus))
      .on_read([&](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(mutex);
        return status[static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)))];
      })
      .on_write([&](uint64_t v) {
        std::lock_guard<std::mutex> guard(mutex);
        status[static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)))] = static_cast<uint32_t>(v);
      });
  GcConfig config{4, 1, 4, 2};
  rig.gpu.bar.clear_log();
  SqTimeoutReport reports[2];
  const uint32_t n = rig.alde.collect_sq_timeouts(config, ArrayView<SqTimeoutReport>(reports));
  CHECK_EQ(n, 3);   // three CUs reported, two fit
  CHECK(reports[0].se == 0 && reports[0].sh == 0 && reports[0].cu == 3 && reports[0].status == 0x80);
  CHECK(reports[1].se == 1 && reports[1].sh == 0 && reports[1].cu == 2 && reports[1].status == 0x6);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(g942::kSqTimeoutStatus)).size(), 16);   // every CU visited is cleared
  {
    std::lock_guard<std::mutex> guard(mutex);
    for (const auto& entry : status) CHECK_EQ(entry.second, 0);
  }
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), 0xE0000000u);
  Rig renoir(Chip::kRenoir);
  renoir.gpu.bar.clear_log();
  CHECK_EQ(renoir.alde.collect_sq_timeouts(config, ArrayView<SqTimeoutReport>(reports)), 0);
  CHECK_EQ(renoir.gpu.bar.write_count(), 0);
}

void test_wave_dump() {
  Rig rig;
  // SQ_IND_DATA answers with the INDEX field of the last SQ_IND_INDEX write, plus the SIMD and wave.
  rig.gpu.bar.define(gc_byte(gcr::kSqIndData)).on_read([&](uint64_t) -> uint64_t {
    const uint32_t index = static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kSqIndIndex)));
    return (index >> 16) | ((index & 0x3F) << 24);
  });
  WaveDump dump;
  CHECK(rig.alde.dump_wave(1, 0, 3, 2, 5, &dump) == GcStatus::kOk);
  const uint32_t tag = (5u | (2u << 4)) << 24;
  CHECK_EQ(dump.status, tag | 0x12);
  CHECK_EQ(dump.ib_sts, tag | 0x17);
  CHECK_EQ(dump.pc, (uint64_t{tag | 0x19} << 32) | (tag | 0x18));
  CHECK_EQ(dump.inst_dw0, tag | 0x1A);
  CHECK_EQ(dump.inst_dw1, tag | 0x1B);
  CHECK_EQ(dump.exec, (uint64_t{tag | 0x27F} << 32) | (tag | 0x27E));
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kGrbmGfxIndex, index_value(1, 0, 3)), w(gcr::kSqIndIndex, sq_ind_index_value(2, 5, WaveRegister::kStatus)),
                                    w(gcr::kGrbmGfxIndex, 0xE0000000u)}));
  CHECK(rig.alde.dump_wave(0, 0, 0, 4, 0, &dump) == GcStatus::kBadArgument);
  CHECK(rig.alde.dump_wave(0, 0, 0, 0, 16, &dump) == GcStatus::kBadArgument);
}

void test_debug_traps() {
  Rig vega10(Chip::kVega10);
  vega10.gpu.bar.clear_log();
  CHECK(vega10.alde.init_debug_traps() == GcStatus::kOk);
  CHECK(vega10.gpu.bar.wrote_exactly({w(gcr::kSpiGdbgTrapConfig, (0xFF00u << 16) | (1u << 15)), w(gcr::kSpiGdbgTrapMask, 0),
                                      w(gcr::kSpiGdbgTrapData0, 0), w(gcr::kSpiGdbgTrapData1, 0)}));
  Rig arct(Chip::kArcturus);   // KFD VMIDs from 3
  CHECK(arct.alde.init_debug_traps() == GcStatus::kOk);
  CHECK_EQ(arct.gpu.bar.peek(gc_byte(gcr::kSpiGdbgTrapConfig)), (0xFFF8u << 16) | (1u << 15));
  Rig alde;
  alde.gpu.bar.clear_log();
  CHECK(alde.alde.init_debug_traps() == GcStatus::kBadArgument);
  CHECK_EQ(alde.gpu.bar.write_count(), 0);
}

void test_sq_config1() {
  Rig old;
  old.gpu.bar.clear_log();
  old.gc.init_sq_config(true, 97);
  CHECK(old.gpu.bar.writes_to(gc_byte(g942::kSqConfig1)).empty());
  Rig rig;
  rig.gpu.bar.poke(gc_byte(g942::kSqConfig1), 0x3);
  rig.gc.init_sq_config(true, 98);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(g942::kSqConfig1)), 0x1003);
  Rig arct(Chip::kArcturus);
  arct.gc.init_sq_config(false, 200);
  CHECK(arct.gpu.bar.writes_to(gc_byte(g942::kSqConfig1)).empty());
}

}  // namespace

int main() {
  test_values();
  test_power_brake();
  test_watchdog();
  test_timeout_walk();
  test_wave_dump();
  test_debug_traps();
  test_sq_config1();
  if (g_failed) {
    printf("AmdGfx9AldebaranTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9AldebaranTest: all passed\n");
  return 0;
}
