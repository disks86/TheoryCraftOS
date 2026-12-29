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

// The frequency control of a GT (IntelXe2GtFrequency, Xe2Xe3.md 15.1 and 9.7) against an SLPC model and the register model of
// tests/FakeIntelXe2Device.hpp. The SLPC model behaves as UcSlpc does towards its caller: limits outside [RPn, RP0] are refused, and it
// records every limit in order and counts any moment where its minimum was above its maximum (a limit the GuC would refuse). Changing
// the maximum moves the actual frequency register (MTL_MIRROR_TARGET_WP1 of the GT) down to it after `drop_after_us`.
//
// Checks: the start-up rules (maximum and minimum clamped to RP0, the 1200 MHz floor of Battlemage and of workaround 14022085890) and
// the order of the requests; the ring-frequency table on the primary GT only; set_limits ranges, the floor, minimum above maximum,
// a refusal rolled back; the user's limits put back by the next start; workaround 22019338487's GGTT-restore caps per GT (primary
// 2133, media 800) with a set_limits during them, nesting with the flush cap; cap_max with the wait and its time-out; a dead device;
// no SLPC; several threads changing limits and caps at once.
#include <stdio.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtFrequency.hpp"
#include "Utility/Optional.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

// 50/3 MHz units.
constexpr uint32_t ratio_of(uint32_t mhz) { return (mhz * 3 + 25) / 50; }

struct SlpcModel final : IXe2Slpc {
  std::mutex mutex;
  bool run = true;
  uint32_t rpn = 400, rp0 = 2800;
  uint32_t min = 400, max = 2800;
  bool refuse_min = false, refuse_max = false;
  uint32_t inversions = 0;
  struct Request {
    char which;
    uint32_t mhz;
  };
  std::vector<Request> log;
  std::function<void(uint32_t)> on_max;

  bool running() override { return run; }
  uint32_t min_mhz() override {
    std::lock_guard<std::mutex> g(mutex);
    return min;
  }
  uint32_t max_mhz() override {
    std::lock_guard<std::mutex> g(mutex);
    return max;
  }
  bool set_min(uint32_t mhz) override {
    std::lock_guard<std::mutex> g(mutex);
    log.push_back({'n', mhz});
    if (refuse_min || mhz < rpn || mhz > rp0) return false;
    min = mhz;
    inversions += min > max;
    return true;
  }
  bool set_max(uint32_t mhz) override {
    std::function<void(uint32_t)> hook;
    {
      std::lock_guard<std::mutex> g(mutex);
      log.push_back({'x', mhz});
      if (refuse_max || mhz < rpn || mhz > rp0) return false;
      max = mhz;
      inversions += min > max;
      hook = on_max;
    }
    if (hook) hook(mhz);
    return true;
  }
  std::vector<Request> take() {
    std::lock_guard<std::mutex> g(mutex);
    std::vector<Request> out;
    out.swap(log);
    return out;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelXe2Device dev;
  Xe2Identity identity;
  IntelXe2Mmio mmio{dev.regs, false};
  Optional<IntelXe2Forcewake> forcewake;
  IntelXe2Pcode pcode{mmio, time};
  Optional<IntelXe2GtFrequency> freq;
  SlpcModel slpc;
  uint32_t ring_entries = 0;
  uint64_t drop_after_us = 50;
  bool never_drop = false;

  Rig(Xe2Identity id, Gt gt, uint32_t rp0, uint32_t rpn, uint32_t rpe) : identity(id) {
    dev.add_xe2_wells();
    forcewake.emplace(mmio, time, identity, media_ip_engines(identity.media_version()));
    const uint32_t cap_reg = gt == Gt::Media ? 0x138020 : 0x138000, rpe_reg = gt == Gt::Media ? 0x13802C : 0x13800C;
    dev.regs.poke(cap_reg, (ratio_of(rpn) << 16) | ratio_of(rp0));
    dev.regs.poke(rpe_reg, ratio_of(rpe));
    set_actual(gt, rp0);
    slpc.rpn = rpn;
    slpc.rp0 = rp0;
    dev.set_pcode_handler([this](const FakeIntelXe2Device::PcodeRequest& r) {
      ring_entries += r.command == 0x08;
      return FakeIntelXe2Device::PcodeAnswer{};
    });
    slpc.on_max = [this, gt](uint32_t mhz) {
      if (never_drop) return;
      time.at(drop_after_us, [this, gt, mhz] {
        if (actual(gt) > mhz) set_actual(gt, mhz);
      });
    };
    freq.emplace(mmio, *forcewake, time, identity, gt);
  }
  void set_actual(Gt gt, uint32_t mhz) { dev.regs.poke(gt == Gt::Media ? 0x380C60 : 0xC60, ratio_of(mhz)); }
  uint32_t actual(Gt gt) { return frequency_ratio_to_mhz(static_cast<uint32_t>(dev.regs.peek(gt == Gt::Media ? 0x380C60 : 0xC60)) & 0x1FF); }
};

const Xe2Identity kG21 = identity_of(0xE20B, 2001, 1301);    // Battlemage G21: floor 1200 on both GTs, 22019338487 on the primary
const Xe2Identity kLnl = identity_of(0x64A0, 2004, 2000);    // Lunar Lake: no floor, 22019338487 on the media GT

void test_start_rules() {
  // Battlemage primary: SLPC holds 400..3000 (above RP0 2800): the maximum is clamped first, then the minimum raised to 1200.
  Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
  rig.slpc.rp0 = 3000;   // the model accepts 3000 so that the clamp is what changes it
  rig.slpc.max = 3000;
  CHECK(rig.freq->start(&rig.slpc, &rig.pcode) == FrequencyStatus::Ok);
  std::vector<SlpcModel::Request> log = rig.slpc.take();
  CHECK(log.size() == 2 && log[0].which == 'n' && log[0].mhz == 1200 && log[1].which == 'x' && log[1].mhz == 2800);
  CHECK(rig.slpc.min == 1200 && rig.slpc.max == 2800 && rig.slpc.inversions == 0);
  GtFrequencyState s = rig.freq->state();
  CHECK(s.running && s.floor_mhz == 1200 && s.caps.rp0_mhz == 2800 && s.applied.min_mhz == 1200 && s.applied.max_mhz == 2800);
  // The ring-frequency table: 400/50 = 8 to 2800/50 = 56.
  CHECK(s.ring_table_sent && s.ring_table.status == PcodeStatus::Ok && s.ring_table.entries == 49 && rig.ring_entries == 49);
  // A start where SLPC already obeys the rules sends nothing to it.
  rig.freq->stop();
  CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok && rig.slpc.take().empty() && rig.ring_entries == 49);

  // The media GT of the same part: the floor (14022085890), no ring table (pcode is the primary GT's).
  Rig media(kG21, Gt::Media, 1350, 300, 450);
  media.slpc.min = 300;
  media.slpc.max = 1350;
  CHECK(media.freq->start(&media.slpc, &media.pcode) == FrequencyStatus::Ok);
  CHECK(media.slpc.min == 1200 && media.slpc.max == 1350 && media.ring_entries == 0 && !media.freq->state().ring_table_sent);
  // A floor above RP0 is capped at RP0.
  Rig low(kG21, Gt::Media, 1000, 300, 450);
  low.slpc.min = 300;
  low.slpc.max = 1000;
  CHECK(low.freq->start(&low.slpc, nullptr) == FrequencyStatus::Ok && low.slpc.min == 1000 && low.freq->state().floor_mhz == 1000);

  // Lunar Lake primary: no floor; a minimum above RP0 comes down with it.
  Rig lnl(kLnl, Gt::Primary, 2000, 400, 800);
  lnl.slpc.rp0 = 2500;
  lnl.slpc.min = 2200;
  lnl.slpc.max = 2500;
  CHECK(lnl.freq->start(&lnl.slpc, nullptr) == FrequencyStatus::Ok);
  CHECK(lnl.slpc.min == 2000 && lnl.slpc.max == 2000 && lnl.slpc.inversions == 0 && lnl.freq->state().floor_mhz == 0);
}

void test_failures() {
  {
    // No SLPC, or one that is not running: NotRunning; the capabilities are read all the same.
    Rig rig(kLnl, Gt::Primary, 2000, 400, 800);
    CHECK(rig.freq->start(nullptr, &rig.pcode) == FrequencyStatus::NotRunning && rig.freq->state().caps.rp0_mhz == 2000);
    CHECK(rig.ring_entries == 33);   // 400/50 = 8 to 2000/50 = 40
    rig.slpc.run = false;
    CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::NotRunning && !rig.freq->state().running);
    CHECK(rig.freq->set_limits(800, 0) == FrequencyStatus::NotRunning && !rig.freq->cap_max(1000));
    CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::Ok);   // the workaround does not apply on this GT
  }
  {
    // A dead device.
    Rig rig(kLnl, Gt::Primary, 2000, 400, 800);
    rig.dev.regs.set_dead(true);
    CHECK(rig.freq->start(&rig.slpc, &rig.pcode) == FrequencyStatus::Dead && !rig.freq->state().running && rig.ring_entries == 0);
    CHECK(rig.freq->actual_mhz() == 0);
  }
  {
    // SLPC refuses the clamp: Refused, and the object holds what SLPC holds.
    Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
    rig.slpc.refuse_min = true;
    CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Refused);
    CHECK(rig.freq->state().applied.min_mhz == 400 && rig.slpc.min == 400);
  }
  CHECK(frequency_status_name(FrequencyStatus::Deferred)[0] != '?' && frequency_status_name(FrequencyStatus::WrongState)[0] != '?');
}

void test_set_limits() {
  Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
  CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok);
  (void)rig.slpc.take();
  // Ranges: below the floor, above RP0, below RPn, minimum above maximum.
  CHECK(rig.freq->set_limits(1100, 0) == FrequencyStatus::OutOfRange);
  CHECK(rig.freq->set_limits(0, 2900) == FrequencyStatus::OutOfRange);
  CHECK(rig.freq->set_limits(0, 300) == FrequencyStatus::OutOfRange);
  CHECK(rig.freq->set_limits(2000, 1500) == FrequencyStatus::OutOfRange);
  CHECK(rig.slpc.take().empty());
  // A valid pair; then only the maximum, below the minimum the user set: refused.
  CHECK(rig.freq->set_limits(1500, 2000) == FrequencyStatus::Ok && rig.slpc.min == 1500 && rig.slpc.max == 2000);
  CHECK(rig.freq->set_limits(0, 1400) == FrequencyStatus::OutOfRange && rig.slpc.max == 2000);
  // Raising the minimum above the maximum in force: the maximum moves first.
  (void)rig.slpc.take();
  CHECK(rig.freq->set_limits(2500, 2700) == FrequencyStatus::Ok);
  std::vector<SlpcModel::Request> log = rig.slpc.take();
  CHECK(log.size() == 2 && log[0].which == 'x' && log[0].mhz == 2700 && log[1].which == 'n' && log[1].mhz == 2500);
  // Lowering both: the minimum first.
  CHECK(rig.freq->set_limits(1200, 1300) == FrequencyStatus::Ok);
  log = rig.slpc.take();
  CHECK(log.size() == 2 && log[0].which == 'n' && log[0].mhz == 1200 && log[1].which == 'x' && log[1].mhz == 1300);
  CHECK(rig.slpc.inversions == 0);
  // A refusal rolls back to the previous limits.
  rig.slpc.refuse_max = true;
  CHECK(rig.freq->set_limits(2000, 2400) == FrequencyStatus::Refused);
  rig.slpc.refuse_max = false;
  CHECK(rig.freq->state().user.min_mhz == 1200 && rig.freq->state().user.max_mhz == 1300);
  CHECK(rig.slpc.max == 1300 && rig.slpc.min <= rig.slpc.max);
  // The next GuC load: SLPC starts from its own limits again and the user's come back.
  rig.freq->stop();
  CHECK(rig.freq->set_limits(1500, 0) == FrequencyStatus::NotRunning);
  rig.slpc.min = 400;
  rig.slpc.max = 2800;
  CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok && rig.slpc.min == 1200 && rig.slpc.max == 1300);
}

void test_ggtt_restore() {
  {
    // Battlemage primary: cap 2133 -> minimum min(RPe 1000, 2133) = 1000, maximum min(2800, 2133) = 2133.
    Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
    CHECK(rig.freq->ggtt_restore_applies());
    CHECK(rig.freq->end_ggtt_restore() == FrequencyStatus::WrongState);
    CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::NotRunning);
    CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok);
    CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::Ok && rig.slpc.min == 1000 && rig.slpc.max == 2133);
    CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::WrongState);
    // A change meanwhile is kept and applied afterwards.
    CHECK(rig.freq->set_limits(1600, 2600) == FrequencyStatus::Deferred && rig.slpc.min == 1000 && rig.slpc.max == 2133);
    CHECK(rig.freq->end_ggtt_restore() == FrequencyStatus::Ok && rig.slpc.min == 1600 && rig.slpc.max == 2600);
    CHECK(rig.slpc.inversions == 0);
  }
  {
    // Lunar Lake: the media GT has the workaround (cap 800: minimum min(450, 800), maximum 800), the primary GT does not.
    Rig media(kLnl, Gt::Media, 1350, 300, 450);
    CHECK(media.freq->start(&media.slpc, nullptr) == FrequencyStatus::Ok);
    media.slpc.rp0 = 1350;
    CHECK(media.freq->begin_ggtt_restore() == FrequencyStatus::Ok && media.slpc.min == 450 && media.slpc.max == 800);
    CHECK(media.freq->end_ggtt_restore() == FrequencyStatus::Ok && media.slpc.min == 400 && media.slpc.max == 1350);
    Rig primary(kLnl, Gt::Primary, 2000, 400, 800);
    CHECK(!primary.freq->ggtt_restore_applies());
    CHECK(primary.freq->start(&primary.slpc, nullptr) == FrequencyStatus::Ok);
    (void)primary.slpc.take();
    CHECK(primary.freq->begin_ggtt_restore() == FrequencyStatus::Ok && primary.freq->end_ggtt_restore() == FrequencyStatus::Ok);
    CHECK(primary.slpc.take().empty());
  }
  {
    // A refused cap leaves the limits as they were and no restore in progress.
    Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
    CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok);
    rig.slpc.refuse_max = true;
    CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::Refused && !rig.freq->state().ggtt_restore);
    rig.slpc.refuse_max = false;
    CHECK(rig.slpc.max == 2800 && rig.slpc.min == 1200);
  }
}

void test_flush_cap() {
  Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
  CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok);
  // The cap and the wait for the actual frequency (2800 -> 2600 after 50 us).
  const uint64_t t0 = rig.time.now_us();
  CHECK(rig.freq->cap_max(kFlushFrequencyCapMhz));
  CHECK(rig.slpc.max == 2600 && rig.actual(Gt::Primary) <= 2600 && rig.time.now_us() - t0 >= 50 && rig.freq->state().flush_cap_mhz == 2600);
  CHECK(!rig.freq->cap_max(2600));   // one cap at a time
  // Nested with the GGTT restore: the lower of both, and each end restores only its own.
  CHECK(rig.freq->begin_ggtt_restore() == FrequencyStatus::Ok && rig.slpc.max == 2133);
  rig.freq->restore_max();
  CHECK(rig.slpc.max == 2133 && rig.slpc.min == 1000);
  CHECK(rig.freq->end_ggtt_restore() == FrequencyStatus::Ok && rig.slpc.max == 2800 && rig.slpc.min == 1200);
  rig.freq->restore_max();   // without a cap: nothing
  CHECK(rig.slpc.max == 2800);
  // The frequency never drops: false after 100 ms, and the cap is taken back (the caller will not call restore_max).
  rig.time.advance(1000);   // the drops scheduled by the changes above happen first
  rig.never_drop = true;
  rig.set_actual(Gt::Primary, 2800);
  const uint64_t t1 = rig.time.now_us();
  CHECK(!rig.freq->cap_max(2600));
  CHECK(rig.time.now_us() - t1 >= kFrequencyDropWaitUs && rig.slpc.max == 2800 && rig.freq->state().flush_cap_mhz == 0);
  // A cap below RPn is refused without a request.
  (void)rig.slpc.take();
  CHECK(!rig.freq->cap_max(300) && rig.slpc.take().empty());
  // stop() ends any cap.
  rig.never_drop = false;
  CHECK(rig.freq->cap_max(2600));
  rig.freq->stop();
  CHECK(rig.freq->state().flush_cap_mhz == 0 && !rig.freq->state().running);
  rig.freq->restore_max();
  CHECK(rig.slpc.inversions == 0);
}

void test_threads() {
  Rig rig(kG21, Gt::Primary, 2800, 400, 1000);
  rig.drop_after_us = 5;
  CHECK(rig.freq->start(&rig.slpc, nullptr) == FrequencyStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        const uint32_t lo = 1200 + static_cast<uint32_t>((i * 37 + t * 11) % 800), hi = lo + static_cast<uint32_t>((i * 13) % 700);
        const FrequencyStatus s = rig.freq->set_limits(lo, hi);
        if (s != FrequencyStatus::Ok && s != FrequencyStatus::Deferred) bad.fetch_add(1);
      }
    });
  }
  threads.emplace_back([&] {
    for (int i = 0; i < 200; ++i) {
      if (rig.freq->cap_max(2600)) rig.freq->restore_max();
    }
  });
  threads.emplace_back([&] {
    for (int i = 0; i < 200; ++i) {
      if (rig.freq->begin_ggtt_restore() == FrequencyStatus::Ok) {
        if (rig.freq->end_ggtt_restore() != FrequencyStatus::Ok) bad.fetch_add(1);
      }
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(bad.load() == 0 && rig.slpc.inversions == 0);
  const GtFrequencyState s = rig.freq->state();
  CHECK(!s.ggtt_restore && s.flush_cap_mhz == 0 && rig.slpc.min == s.user.min_mhz && rig.slpc.max == s.user.max_mhz);
  CHECK(rig.slpc.min <= rig.slpc.max);
}

}  // namespace

int main() {
  test_start_rules();
  test_failures();
  test_set_limits();
  test_ggtt_restore();
  test_flush_cap();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXe2GtFrequencyTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2GtFrequencyTest: all checks passed\n");
  return 0;
}
