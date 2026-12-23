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

// RC6 and power gating (Xe2Xe3.md 15.2), the full GT reset (15.4 step 3) and the driver's function-level reset (15.5): exact register
// writes on both GTs, the POWERGATE_ENABLE value for every engine mask with and without workaround 14020316580, the status decodes,
// every time-out of the resets against the FLR model of FakeIntelXe2Device, and dead devices.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Power.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct FakeGucRc final : IXe2GucRc {
  bool answer = true;
  std::vector<bool> calls;
  bool setup_gucrc(bool firmware) override {
    calls.push_back(firmware);
    return answer;
  }
};

void test_rc6() {
  for (const Gt gt : {Gt::Primary, Gt::Media}) {
    const uint32_t base = gt == Gt::Media ? 0x380000 : 0;
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeGucRc guc;
    CHECK(rc6_to_guc(guc) == Rc6Status::Ok && guc.calls.size() == 1 && guc.calls[0]);
    dev.regs.poke(base + 0xA090, 0x12345678);
    CHECK(rc6_take_back(mmio, gt, &guc) == Rc6Status::Ok && guc.calls.size() == 2 && !guc.calls[1]);
    CHECK(dev.regs.wrote_exactly({{base + 0xA090, 0}, {base + 0xA094, 0}}));
    // The GuC refuses: the registers are written anyway.
    dev.regs.clear_log();
    guc.answer = false;
    CHECK(rc6_take_back(mmio, gt, &guc) == Rc6Status::GucRefused && dev.regs.wrote_exactly({{base + 0xA090, 0}, {base + 0xA094, 0}}));
    CHECK(rc6_to_guc(guc) == Rc6Status::GucRefused);
    // No GuC running: registers only.
    dev.regs.clear_log();
    CHECK(rc6_take_back(mmio, gt, nullptr) == Rc6Status::Ok && dev.regs.write_count() == 2);
    // Manual: hysteresis, then bits 31, 28, 18.
    dev.regs.clear_log();
    rc6_enable_manual(mmio, gt);
    CHECK(dev.regs.wrote_exactly({{base + 0xA0AC, 0x3B9ACA}, {base + 0xA090, 0x90040000u}}));
  }
  // C-states and residency.
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x138060, 0xF8 | 3);
  CHECK(read_c_state(mmio, Gt::Primary) == CState::C6);
  dev.regs.poke(0x138060, 0xF8);
  CHECK(read_c_state(mmio, Gt::Primary) == CState::C0);
  dev.regs.poke(0x138060, 2);
  CHECK(read_c_state(mmio, Gt::Primary) == CState::Other);
  dev.regs.poke(0x380C60, (3u << 9) | 0x1FF);
  CHECK(read_c_state(mmio, Gt::Media) == CState::C6);
  dev.regs.poke(0x380C60, 0x1FF);
  CHECK(read_c_state(mmio, Gt::Media) == CState::C0);
  dev.regs.poke(0x138108, 1000);
  dev.regs.poke(0x138048, 0xFFFFFFFFu);
  CHECK(read_residency_ns(mmio, Gt::Primary) == 1'280'000);
  CHECK(read_residency_ns(mmio, Gt::Media) == uint64_t{0xFFFFFFFFu} * 1280);   // no overflow at the largest count
}

void test_powergate() {
  const EngineMask vcs0 = engine_bit(EngineId::Vcs0), vcs1 = engine_bit(EngineId::Vcs1), vcs2 = engine_bit(EngineId::Vcs2),
                   vcs7 = engine_bit(EngineId::Vcs7), vecs0 = engine_bit(EngineId::Vecs0), rcs0 = engine_bit(EngineId::Rcs0),
                   gsc = engine_bit(EngineId::Gsccs0);
  CHECK(powergate_enable_value(Gt::Primary, rcs0 | engine_bit(EngineId::Ccs0), false) == 1u);
  CHECK(powergate_enable_value(Gt::Media, 0, false) == 0u);
  CHECK(powergate_enable_value(Gt::Media, gsc, false) == 0u);
  CHECK(powergate_enable_value(Gt::Media, vecs0, false) == 2u);   // media gate only: no vcs
  CHECK(powergate_enable_value(Gt::Media, vcs0 | vecs0, false) == (2u | (1u << 3) | (1u << 4)));
  CHECK(powergate_enable_value(Gt::Media, vcs7, false) == (2u | (1u << 17) | (1u << 18)));
  // 14020316580: vcs0 and vcs2 keep their HCP and MFX gates off; vcs1 does not.
  CHECK(powergate_enable_value(Gt::Media, vcs0 | vcs1 | vcs2, true) == (2u | (1u << 5) | (1u << 6)));
  CHECK(powergate_enable_value(Gt::Media, vcs0 | vcs1 | vcs2, false) == (2u | 0x1F8u));
  // Every mask: the bits are exactly those of the engines present.
  for (uint32_t mask = 0; mask < 256; ++mask) {
    EngineMask engines = 0;
    for (uint32_t n = 0; n < 8; ++n) {
      if (mask & (1u << n)) engines |= engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vcs0) + n));
    }
    for (const bool wa : {false, true}) {
      uint32_t want = mask ? 2u : 0u;
      for (uint32_t n = 0; n < 8; ++n) {
        if ((mask & (1u << n)) && !(wa && (n == 0 || n == 2))) want |= 3u << (3 + 2 * n);
      }
      CHECK(powergate_enable_value(Gt::Media, engines, wa) == want);
    }
  }
  for (const Gt gt : {Gt::Primary, Gt::Media}) {
    const uint32_t base = gt == Gt::Media ? 0x380000 : 0;
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    const EngineMask engines = gt == Gt::Primary ? rcs0 : (vcs0 | vecs0);
    const uint32_t value = powergate_enable_value(gt, engines, false);
    powergate_enable(mmio, gt, engines, false, true);
    CHECK(dev.regs.wrote_exactly({{base + 0xA210, value}}));
    dev.regs.clear_log();
    powergate_enable(mmio, gt, engines, false, false);
    CHECK(dev.regs.wrote_exactly({{base + 0xA0C4, 25}, {base + 0xA0C8, 25}, {base + 0xA210, value}}));
    dev.regs.clear_log();
    powergate_disable(mmio, gt);
    CHECK(dev.regs.wrote_exactly({{base + 0xA210, 0}}));
    dev.regs.poke(base + 0xA2A0, (1u << 1) | (1u << 0) | (1u << 4) | (1u << 8));
    const PowergateStatus s = read_powergate_status(mmio, gt);
    CHECK(s.render && s.media_slice[0] && !s.media_slice[1] && !s.media_slice[2] && s.media_slice[3] && s.gsc);
  }
  const PowergateStatus none = decode_powergate_status(0xFFFFFEE0u);   // only unnamed bits
  CHECK(!none.render && !none.gsc && !none.media_slice[0] && !none.media_slice[1] && !none.media_slice[2] && !none.media_slice[3]);
}

void test_gt_reset() {
  for (const Gt gt : {Gt::Primary, Gt::Media}) {
    const uint32_t base = gt == Gt::Media ? 0x380000 : 0;
    {
      FakeIntelXe2Device dev;
      FakeDriverTime time;
      IntelXe2Mmio mmio(dev.regs, false);
      dev.regs.define(base + 0x941C).self_clearing(1u, 3);
      CHECK(gt_full_reset(mmio, time, gt) == GtResetStatus::Ok);
      CHECK(dev.regs.wrote_exactly({{base + 0x941C, 1}}));
    }
    {
      FakeIntelXe2Device dev;
      FakeDriverTime time;
      IntelXe2Mmio mmio(dev.regs, false);
      const uint64_t t0 = time.now_us();
      dev.regs.define(base + 0x941C).read_only(1u).reset_value(1u);   // never clears
      CHECK(gt_full_reset(mmio, time, gt) == GtResetStatus::Timeout);
      CHECK(time.now_us() - t0 >= 5'000 && time.now_us() - t0 < 6'000);
    }
  }
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.set_dead(true);
  CHECK(gt_full_reset(mmio, time, Gt::Primary) == GtResetStatus::Dead);
}

constexpr uint32_t kCntl = 0x101010, kDebug = 0x101018, kProtected = 0x10100C;

void test_flr() {
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeIntelXe2Device::FlrBehaviour b;
    b.busy_reads = 4;
    dev.add_flr(b);
    dev.regs.poke(kDebug, 0x80000000u);   // a stale completion from an earlier reset
    CHECK(function_level_reset(mmio, time) == FlrStatus::Ok);
    CHECK(dev.flr_count() == 1);
    // Steps 3, 4, 7: clear the status, set bit 31 keeping the other bits, clear the status again.
    CHECK(dev.regs.wrote_exactly({{kDebug, 0x80000000u}, {kCntl, 0x80000080u}, {kDebug, 0x80000000u}}));
    CHECK(dev.regs.peek(kDebug) == 0 && (dev.regs.peek(kCntl) & 0x80000000u) == 0);
    const auto log = dev.regs.accesses();
    CHECK(!log.empty() && log[0].offset == kProtected && !log[0].write);
  }
  {
    // Forbidden: nothing is written.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeIntelXe2Device::FlrBehaviour b;
    b.forbidden = true;
    dev.add_flr(b);
    CHECK(function_level_reset(mmio, time) == FlrStatus::Forbidden && dev.regs.write_count() == 0);
  }
  {
    // A previous reset still running: waited for, then ours.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeIntelXe2Device::FlrBehaviour b;
    b.running_reads = 3;
    dev.add_flr(b);
    CHECK(function_level_reset(mmio, time) == FlrStatus::Ok && dev.flr_count() == 1);
    // One that never ends: 3 s, nothing written.
    FakeIntelXe2Device dev2;
    FakeDriverTime time2;
    IntelXe2Mmio mmio2(dev2.regs, false);
    b.running_reads = FakeIntelXe2Device::kNever;
    dev2.add_flr(b);
    const uint64_t t0 = time2.now_us();
    CHECK(function_level_reset(mmio2, time2) == FlrStatus::StillRunning && dev2.regs.write_count() == 0);
    CHECK(time2.now_us() - t0 >= 3'000'000 && time2.now_us() - t0 < 3'100'000);
  }
  {
    // The reset bit never clears.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeIntelXe2Device::FlrBehaviour b;
    b.busy_reads = FakeIntelXe2Device::kNever;
    dev.add_flr(b);
    CHECK(function_level_reset(mmio, time) == FlrStatus::Timeout);
  }
  {
    // No completion status.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    FakeIntelXe2Device::FlrBehaviour b;
    b.completes = false;
    dev.add_flr(b);
    const uint64_t t0 = time.now_us();
    CHECK(function_level_reset(mmio, time) == FlrStatus::NoCompletion);
    CHECK(time.now_us() - t0 >= 3'000'000);
    CHECK(dev.regs.writes_to(kDebug).size() == 1);   // step 7 is not reached
  }
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.regs.set_dead(true);
    CHECK(function_level_reset(mmio, time) == FlrStatus::Dead);
  }
  for (const FlrStatus s : {FlrStatus::Ok, FlrStatus::Forbidden, FlrStatus::StillRunning, FlrStatus::Timeout, FlrStatus::NoCompletion,
                            FlrStatus::Dead}) {
    CHECK(flr_status_name(s)[0] != '?');
  }
}

}  // namespace

int main() {
  test_rc6();
  test_powergate();
  test_gt_reset();
  test_flr();
  if (g_failed) {
    printf("IntelXe2PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2PowerTest: all passed\n");
  return 0;
}
