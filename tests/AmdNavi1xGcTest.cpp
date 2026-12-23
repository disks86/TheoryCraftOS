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

// Host test of the Navi 1x access patterns (Navi1x.md 6.3, 6.4, 6.5, 6.7, 6.8 and 15.2) against a register model: the exact writes of
// the queue and instance selects, RLC safe mode (skipped, acknowledged, timed out after 100 ms), the GRBM CAM check in both outcomes
// and on a virtual function, the RLC-guarded write, the clock counter with and without a carry, a dead device, and several threads
// using the selects at once (no thread may see another's selection).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_values() {
  CHECK(gfx_cntl_value(1, 2, 3, 0) == (2u | 1u << 2 | 3u << 8));
  CHECK(gfx_cntl_value(0, 0, 0, 15) == 0xF0u);
  CHECK(gfx_index_value(kAll, kAll, kAll) == kGfxIndexBroadcast);
  CHECK(gfx_index_value(1, 0, kAll) == (1u << 16 | 1u << 30));
  CHECK(gfx_index_value(0, 1, 3) == (1u << 8 | 3u));
}

void test_queue_select() {
  FakeAmdNavi1xDevice d;
  d.gc.with_queue(1, 2, 3, 0, [&] { d.gc.write(reg::gc::kCpStat, 0x55); });
  CHECK(d.bar.wrote_exactly({{reg::gc::kGrbmGfxCntl, 0x306u}, {reg::gc::kCpStat, 0x55}, {reg::gc::kGrbmGfxCntl, 0}}));
}

void test_instance_select() {
  FakeAmdNavi1xDevice d;
  d.gc.with_instances([&](auto select) {
    select(1, 0, kAll);
    d.gc.write(reg::gc::kCpStat, 1);
  });
  CHECK(d.bar.wrote_exactly({{reg::gc::kGrbmGfxIndex, 1u << 16 | 1u << 30}, {reg::gc::kCpStat, 1}, {reg::gc::kGrbmGfxIndex, kGfxIndexBroadcast}}));
}

void test_safe_mode() {
  {  // No gating: nothing written, the writes still run.
    FakeAmdNavi1xDevice d;
    bool ran = false;
    CHECK(d.gc.in_safe_mode([&] { ran = true; }) == SafeModeStatus::kNotNeeded);
    CHECK(ran && d.safe_mode_writes == 0);
  }
  {  // RLC stopped.
    FakeAmdNavi1xDevice d;
    d.gc.set_gating_enabled(true);
    d.bar.poke(reg::gc::kRlcCntl, 0);
    CHECK(d.gc.in_safe_mode([] {}) == SafeModeStatus::kNotNeeded && d.safe_mode_writes == 0);
  }
  {  // Acknowledged: enter, the writes, exit.
    FakeAmdNavi1xDevice d;
    d.gc.set_gating_enabled(true);
    CHECK(d.gc.in_safe_mode([&] { d.gc.write(reg::gc::kCpStat, 7); }) == SafeModeStatus::kEntered);
    CHECK(d.bar.wrote_exactly({{reg::gc::kRlcSafeMode, 3}, {reg::gc::kCpStat, 7}, {reg::gc::kRlcSafeMode, 1}}));
    CHECK(d.time.total_delay_us() < 10);
  }
  {  // The RLC never answers: 100 ms, then exit anyway.
    FakeAmdNavi1xDevice d;
    d.gc.set_gating_enabled(true);
    d.rlc_hangs = true;
    bool ran = false;
    CHECK(d.gc.in_safe_mode([&] { ran = true; }) == SafeModeStatus::kTimeout);
    CHECK(ran && d.time.total_delay_us() >= AmdNavi1xGc::kSafeModeTimeoutUs && d.time.total_delay_us() < AmdNavi1xGc::kSafeModeTimeoutUs + 10);
    CHECK(d.bar.writes_to(reg::gc::kRlcSafeMode) == std::vector<uint64_t>({3, 1}));
  }
  {  // A dead device reads all-ones: CMD never clears.
    FakeAmdNavi1xDevice d;
    d.gc.set_gating_enabled(true);
    d.bar.set_dead(true);
    CHECK(d.gc.in_safe_mode([] {}) == SafeModeStatus::kTimeout);
  }
}

void test_cam() {
  {  // Not programmed by firmware: restore directly, then the seven pairs.
    FakeAmdNavi1xDevice d;
    d.bar.poke(reg::gc::kVgtEsgsRingSize, 0x1234);
    CHECK(d.gc.program_grbm_cam() == CamStatus::kProgrammed);
    CHECK(d.bar.peek(reg::gc::kVgtEsgsRingSize) == 0x1234);
    std::vector<drivertest::RegisterModel::Write> wanted = {
        {reg::gc::kVgtEsgsRingSize, 0}, {reg::gc::kVgtEsgsRingSizeUmd, AmdNavi1xGc::kCamProbe}, {reg::gc::kVgtEsgsRingSize, 0x1234},
        {reg::gc::kGrbmCamIndex, 0}};
    for (const CamPair& pair : kCamPairs) {
      wanted.push_back({reg::gc::kGrbmCamDataUpper, 0});
      wanted.push_back({reg::gc::kGrbmCamData, ((pair.alias / 4) & 0xFFFF) | ((pair.real / 4) & 0xFFFF) << 16});
    }
    CHECK(d.bar.wrote_exactly(wanted));
    // The first pair is TF_RING_SIZE (alias word 0xC24E, real word 0x2262).
    CHECK(d.cam_data.size() == 7 && d.cam_data[0] == (0xC24Eu | 0x2262u << 16));
    CHECK(d.cam_data[6] == (0xC440u | 0x2440u << 16));   // SPI_CONFIG_CNTL last
  }
  {  // Already active: restore through the alias, nothing programmed.
    FakeAmdNavi1xDevice d;
    d.cam_active = true;
    d.bar.poke(reg::gc::kVgtEsgsRingSize, 0x77);
    CHECK(d.gc.program_grbm_cam() == CamStatus::kAlreadyActive);
    CHECK(d.bar.peek(reg::gc::kVgtEsgsRingSize) == 0x77);
    CHECK(d.bar.writes_to(reg::gc::kGrbmCamIndex).empty() && d.cam_data.empty());
    CHECK(d.bar.writes_to(reg::gc::kVgtEsgsRingSizeUmd) == std::vector<uint64_t>({AmdNavi1xGc::kCamProbe, 0x77}));
  }
}

void test_virtual_function() {
  FakeAmdNavi1xDevice d;
  // An RLCG exchange whose RLC answers at once (SCRATCH_REG1 cleared on write).
  hardware::amd_core::RlcgRegisters regs;
  regs.scratch0 = 0x100, regs.scratch1 = 0x101, regs.scratch2 = 0x102, regs.scratch3 = 0x103;
  regs.grbm_gfx_index = reg::gc::kGrbmGfxIndex / 4, regs.grbm_gfx_cntl = reg::gc::kGrbmGfxCntl / 4, regs.spare_int = 0x104;
  d.bar.define(0x101 * 4).on_write([&](uint64_t) { d.bar.poke(0x101 * 4, 0); });
  hardware::amd_core::AmdCoreRlcg rlcg(d.mmio, regs);
  AmdNavi1xGc vf(d.mmio, &rlcg);
  CHECK(vf.virtual_function());
  CHECK(vf.program_grbm_cam() == CamStatus::kSkipped);
  CHECK(d.bar.write_count() == 0);
  CHECK(vf.write_guarded(reg::gc::kShMemConfig, 0xC00C));
  CHECK(d.bar.peek(0x100 * 4) == 0xC00C);                       // the value goes through SCRATCH_REG0
  CHECK(d.bar.writes_to(reg::gc::kShMemConfig).empty());        // not written directly
  // The RLC refuses (gating disabled): the guarded write fails.
  FakeAmdNavi1xDevice refusing;
  hardware::amd_core::AmdCoreRlcg refused(refusing.mmio, regs);
  AmdNavi1xGc vf2(refusing.mmio, &refused);
  refusing.bar.define(0x101 * 4).on_write([&](uint64_t) { refusing.bar.poke(0x101 * 4, 0x04000000u); });
  CHECK(!vf2.write_guarded(reg::gc::kShMemConfig, 1));
  // The RLC never answers: the guarded write fails after the exchange's time-out.
  FakeAmdNavi1xDevice silent;
  hardware::amd_core::AmdCoreRlcg hung(silent.mmio, regs);
  AmdNavi1xGc vf3(silent.mmio, &hung);
  CHECK(!vf3.write_guarded(reg::gc::kShMemConfig, 1));
  // Bare metal writes directly.
  FakeAmdNavi1xDevice bare;
  CHECK(bare.gc.write_guarded(reg::gc::kShMemConfig, 0xC00C) && bare.bar.peek(reg::gc::kShMemConfig) == 0xC00C);
}

void test_clock_counter() {
  {
    FakeAmdNavi1xDevice d;
    d.bar.define(reg::smuio::kGoldenTscCountUpper).script({0xAB000012u, 0xAB000012u});
    d.bar.define(reg::smuio::kGoldenTscCountLower).script({0x89ABCDEFu});
    CHECK(d.gc.gpu_clock_counter(false) == (uint64_t{0x12} << 32 | 0x89ABCDEFu));   // upper bits 31:24 dropped
    CHECK(d.bar.read_count(reg::smuio::kGoldenTscCountLower) == 1);
  }
  {  // The low half wrapped between the reads: read it again, use the second upper.
    FakeAmdNavi1xDevice d;
    d.bar.define(reg::smuio::kGoldenTscCountUpper).script({0x5, 0x6});
    d.bar.define(reg::smuio::kGoldenTscCountLower).script({0xFFFFFFF0u, 0x10});
    CHECK(d.gc.gpu_clock_counter(false) == (uint64_t{6} << 32 | 0x10));
  }
  {  // Cyan Skillfish reads SMUIO segment 1 offsets 0x105/0x106.
    FakeAmdNavi1xDevice d;
    CHECK(AmdNavi1xGc::kCyanSkillfishTscUpper == 0x5AC14 && AmdNavi1xGc::kCyanSkillfishTscLower == 0x5AC18);
    d.bar.poke(0x5AC14, 1);
    d.bar.poke(0x5AC18, 2);
    CHECK(d.gc.gpu_clock_counter(true) == (uint64_t{1} << 32 | 2));
    CHECK(d.bar.read_count(reg::smuio::kGoldenTscCountUpper) == 0);
  }
}

void test_update_if_changed() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcCgcgCglsCtrl, 0x3);
  CHECK(d.gc.update_if_changed(reg::gc::kRlcCgcgCglsCtrl, 0x3, 0x3) == 0x3);
  CHECK(d.bar.write_count() == 0);
  CHECK(d.gc.update_if_changed(reg::gc::kRlcCgcgCglsCtrl, 0x1, 0x0) == 0x2);
  CHECK(d.bar.writes_to(reg::gc::kRlcCgcgCglsCtrl) == std::vector<uint64_t>({0x2}));
  CHECK(d.gc.update(reg::gc::kRlcCgcgCglsCtrl, 0xF0, 0x150) == 0x2);   // old value; bits outside the mask ignored
  CHECK(d.bar.peek(reg::gc::kRlcCgcgCglsCtrl) == 0x52);
}

void test_threads() {
  // Each thread selects its own queue and writes a register while selected; a thread that sees another's selection inside its own
  // window fails. A register model hook checks the selection at the moment of the write.
  FakeAmdNavi1xDevice d;
  std::atomic<int> wrong{0};
  d.bar.define(reg::gc::kCpStat).on_write([&](uint64_t value) {
    if (d.bar.peek(reg::gc::kGrbmGfxCntl) != value) ++wrong;
  });
  d.bar.define(reg::gc::kGrbmStatus).on_write([&](uint64_t value) {
    if (d.bar.peek(reg::gc::kGrbmGfxIndex) != value) ++wrong;
  });
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        const uint32_t cntl = gfx_cntl_value(1, t & 3, (t + i) & 7, 0);
        d.gc.with_queue(1, t & 3, (t + i) & 7, 0, [&] { d.gc.write(reg::gc::kCpStat, cntl); });
        const uint32_t index = gfx_index_value(static_cast<int32_t>(t & 1), static_cast<int32_t>(i & 1), kAll);
        d.gc.with_instances([&](auto select) {
          select(static_cast<int32_t>(t & 1), static_cast<int32_t>(i & 1), kAll);
          d.gc.write(reg::gc::kGrbmStatus, index);
        });
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(wrong.load() == 0);
  CHECK(d.bar.peek(reg::gc::kGrbmGfxCntl) == 0 && d.bar.peek(reg::gc::kGrbmGfxIndex) == kGfxIndexBroadcast);
  CHECK(d.bar.violations().empty());
}

}  // namespace

int main() {
  test_values();
  test_queue_select();
  test_instance_select();
  test_safe_mode();
  test_cam();
  test_virtual_function();
  test_clock_counter();
  test_update_if_changed();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xGcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGcTest: all passed\n");
  return 0;
}
