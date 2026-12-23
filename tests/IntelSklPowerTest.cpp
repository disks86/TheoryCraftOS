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

// RC6 (docs/Hardware/Intel/Gen9Skylake.md 15.2) and RPS (15.3) on the GT model: the exact register writes of the enable sequences with
// the values the document gives (typed here: Skylake GT2 and GT3, Kaby Lake, Broxton), parking and disabling, every condition of the LP
// firmware check, the residency units and wrap, the frequency limits of big core and LP with the pcode refinement and its failure, the
// power-mode register values, the governor's steps, waitboost and parking, the soft limits, the ring table, and the failure paths.
#include <stdio.h>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRps.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::GtClock;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::RpsBand;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

constexpr EngineMask kAllEngines = 0x1F;
constexpr EngineMask kGt2Engines = static_cast<EngineMask>(0x1F & ~(1u << 3));

bool forcewake_register(uint64_t offset) {
  return offset == FakeIntelSklGt::kRenderRequest || offset == FakeIntelSklGt::kGtRequest || offset == FakeIntelSklGt::kMediaRequest;
}

std::vector<RegisterModel::Write> writes_without_forcewake(const RegisterModel& bar) {
  std::vector<RegisterModel::Write> out;
  for (const auto& w : bar.writes())
    if (!forcewake_register(w.offset)) out.push_back(w);
  return out;
}

bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  if (got.size() != want.size()) {
    printf("  %zu writes, wanted %zu\n", got.size(), want.size());
    return false;
  }
  for (size_t i = 0; i < want.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) {
      printf("  write %zu: 0x%llx = 0x%llx, wanted 0x%llx = 0x%llx\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value,
             (unsigned long long)want[i].offset, (unsigned long long)want[i].value);
      return false;
    }
  }
  return true;
}

// 15.2 steps 2 to 11 typed from the document, for the engines given (in the order of 3.1).
std::vector<RegisterModel::Write> rc6_writes(uint32_t wake, std::initializer_list<uint32_t> engine_bases, uint32_t pg) {
  std::vector<RegisterModel::Write> w = {{0xA09C, wake}, {0xA0A8, 125000}, {0xA0AC, 25}};
  for (uint32_t base : engine_bases) w.push_back({base + 0x54, 10});
  const std::vector<RegisterModel::Write> tail = {{0xC3E4, 0xA},   {0xA0B0, 0},          {0xA0C4, 250}, {0xA0C8, 250},
                                                  {0xA0B8, 37500}, {0xA090, 0x88040000u}, {0xA210, pg}};
  w.insert(w.end(), tail.begin(), tail.end());
  return w;
}

void prepare(FakeIntelSklGt& gt) { CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok); }

// ---------------------------------------------------------------- RC6

void test_rc6_big_core() {
  struct Case {
    uint16_t device;
    EngineMask engines;
    uint32_t wake;
    uint32_t pg;
  };
  const Case cases[] = {
      {0x1912, kGt2Engines, 108u << 16, 3},   // Skylake GT2: the Skylake wake limit, power gating on
      {0x1926, kAllEngines, 108u << 16, 0},   // Skylake GT3: power gating off (it hangs GT3/GT4)
      {0x192A, kAllEngines, 108u << 16, 0},   // Skylake GT4
      {0x5912, kGt2Engines, 54u << 16, 3},    // Kaby Lake GT2
      {0x5926, kAllEngines, 54u << 16, 3},    // Kaby Lake GT3: the GT3 rule is Skylake's only
      {0x3E92, kGt2Engines, 54u << 16, 3},    // Coffee Lake GT2
  };
  for (const Case& c : cases) {
    const IntelSklIdentity id = skl_identity(c.device, 0x6);
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRc6Config config;
    config.engines = c.engines;
    IntelSklRc6 rc6(gt.uncore(), id, config);
    CHECK(rc6.pg_enable_value() == c.pg && rc6.wake_rate_limit() == c.wake);
    gt.bar0().clear_log();
    CHECK(rc6.enable() == MemStatus::Ok && rc6.state() == Rc6State::Enabled);
    const bool vcs1 = (c.engines & engine_bit(Engine::Vcs1)) != 0;
    const auto want = vcs1 ? rc6_writes(c.wake, {0x2000, 0x22000, 0x12000, 0x1C000, 0x1A000}, c.pg)
                           : rc6_writes(c.wake, {0x2000, 0x22000, 0x12000, 0x1A000}, c.pg);
    CHECK(same(writes_without_forcewake(gt.bar0()), want));
    CHECK(gt.bar0().read_count(0xD40) == 0);   // big core: no firmware check
    CHECK(rc6.enable() == MemStatus::Busy);
    // Parking and unparking.
    gt.bar0().clear_log();
    CHECK(rc6.unpark() == MemStatus::NotReady);
    CHECK(rc6.park() == MemStatus::Ok && rc6.state() == Rc6State::Parked);
    CHECK(same(writes_without_forcewake(gt.bar0()), {{0xA090, 1u << 18}, {0xA094, 4u << 16}}));
    CHECK(rc6.park() == MemStatus::NotReady);
    gt.bar0().clear_log();
    CHECK(rc6.unpark() == MemStatus::Ok && rc6.state() == Rc6State::Enabled);
    CHECK(same(writes_without_forcewake(gt.bar0()), {{0xA090, 0x88040000u}}));
    // Disabling.
    gt.bar0().clear_log();
    CHECK(rc6.disable() == MemStatus::Ok && rc6.state() == Rc6State::Off);
    CHECK(same(writes_without_forcewake(gt.bar0()), {{0xA210, 0}, {0xA090, 0}, {0xA094, 0}}));
    CHECK(rc6.park() == MemStatus::NotReady);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(gt.bar0().violations().empty());
  }
}

void test_rc6_failures() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  {
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRc6 rc6(gt.uncore(), id, IntelSklRc6Config{kGt2Engines, 0, 0});
    gt.bar0().set_dead(true);
    CHECK(rc6.enable() != MemStatus::Ok && rc6.state() == Rc6State::Off);
    CHECK(rc6.disable() != MemStatus::Ok);
    uint64_t ns = 1;
    CHECK(rc6.residency_ns(&ns) != MemStatus::Ok && ns == 0);
  }
  {
    // A well that never wakes: nothing is written.
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRc6 rc6(gt.uncore(), id, IntelSklRc6Config{kGt2Engines, 0, 0});
    gt.refuse_wake(true);
    gt.bar0().clear_log();
    CHECK(rc6.enable() == MemStatus::NoWake && rc6.state() == Rc6State::Off);
    CHECK(gt.bar0().writes_to(0xA090).empty() && gt.bar0().writes_to(0xA210).empty());
  }
}

void test_rc6_lp_firmware_check() {
  const IntelSklIdentity id = skl_identity(0x5A84, 0x9);   // Broxton
  CHECK(id.lp());
  constexpr uint64_t kReserved = 0x7F000000, kReservedSize = 0x100000;
  auto ready = [&](FakeIntelSklGt& gt) {
    gt.bar0().poke(0xD40, 1);
    gt.bar0().poke(0xD48, static_cast<uint32_t>(kReserved + 0x2000) | 0x7);   // low bits are not part of the base
    for (uint32_t base : {0x2000u, 0x12000u, 0x22000u, 0x1A000u}) gt.bar0().poke(base + 0x54, 0x10);
    for (uint32_t offset : {0xA248u, 0xA250u, 0xA25Cu, 0xA000u, 0xA180u}) gt.bar0().poke(offset, 1);
  };
  const IntelSklRc6Config config{kGt2Engines, kReserved, kReservedSize};
  {
    FakeIntelSklGt gt(id);
    prepare(gt);
    ready(gt);
    IntelSklRc6 rc6(gt.uncore(), id, config);
    CHECK(rc6.check_firmware() == Rc6FirmwareCheck::Passed);
    gt.bar0().clear_log();
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(writes_without_forcewake(gt.bar0()), rc6_writes(54u << 16, {0x2000, 0x22000, 0x12000, 0x1A000}, 3)));
  }
  struct Breaker {
    Rc6FirmwareCheck expected;
    uint32_t offset;
    uint32_t value;
  };
  const Breaker breakers[] = {
      {Rc6FirmwareCheck::NotInDram, 0xD40, 0},
      {Rc6FirmwareCheck::OutsideReserved, 0xD48, static_cast<uint32_t>(kReserved - 0x1000)},                    // below the start
      {Rc6FirmwareCheck::OutsideReserved, 0xD48, static_cast<uint32_t>(kReserved + kReservedSize - 0x1000)},    // the last page: not below the end
      {Rc6FirmwareCheck::OutsideReserved, 0xD48, static_cast<uint32_t>(kReserved + kReservedSize)},             // past it
      {Rc6FirmwareCheck::EngineIdleWait, 0x2054, 1},
      {Rc6FirmwareCheck::EngineIdleWait, 0x12054, 0},
      {Rc6FirmwareCheck::EngineIdleWait, 0x22054, 0xFFF00001u},   // bits 19:0 only
      {Rc6FirmwareCheck::EngineIdleWait, 0x1A054, 1},
      {Rc6FirmwareCheck::Pushbus, 0xA248, 0},
      {Rc6FirmwareCheck::Pushbus, 0xA250, 0},
      {Rc6FirmwareCheck::Pushbus, 0xA25C, 0},
      {Rc6FirmwareCheck::GfxPause, 0xA000, 0},
      {Rc6FirmwareCheck::MiscCtrl0, 0xA180, 0},
      {Rc6FirmwareCheck::Unread, 0xA180, 0xFFFFFFFFu},
  };
  for (const Breaker& b : breakers) {
    FakeIntelSklGt gt(id);
    prepare(gt);
    ready(gt);
    gt.bar0().poke(b.offset, b.value);
    IntelSklRc6 rc6(gt.uncore(), id, config);
    gt.bar0().clear_log();
    CHECK(rc6.enable() == MemStatus::NotReady && rc6.state() == Rc6State::Off);
    CHECK(rc6.firmware_check() == b.expected);
    if (rc6.firmware_check() != b.expected) printf("  breaker 0x%x: %s\n", b.offset, rc6_firmware_check_name(rc6.firmware_check()));
    CHECK(writes_without_forcewake(gt.bar0()).empty());   // RC6 left disabled: nothing programmed
    CHECK(rc6_firmware_check_name(b.expected)[0] != '?');
  }
  {
    // Without the reserved range (the stolen layout was not given) nothing can be inside it.
    FakeIntelSklGt gt(id);
    prepare(gt);
    ready(gt);
    IntelSklRc6 rc6(gt.uncore(), id, IntelSklRc6Config{kGt2Engines, 0, 0});
    CHECK(rc6.check_firmware() == Rc6FirmwareCheck::OutsideReserved);
  }
}

void test_rc6_residency() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRc6 rc6(gt.uncore(), id, IntelSklRc6Config{kGt2Engines, 0, 0});
    uint64_t ns = 1;
    gt.bar0().poke(0x138108, 1000);
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == 0);
    gt.bar0().poke(0x138108, 2000);
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == 1000u * 1280u);
    gt.bar0().poke(0x138108, 0xFFFFFFFFu);   // all-ones is a counter value while the device answers
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == (uint64_t{0xFFFFFFFFu} - 1000) * 1280u);
    gt.bar0().poke(0x138108, 0x100);         // one wrap
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == (uint64_t{0xFFFFFFFFu} - 1000 + 0x101) * 1280u);
    CHECK(rc6.counter_ns(1) == 1280 && rc6.counter_ns(UINT64_MAX / 2000) == UINT64_MAX / 2000 / 1000 * 1280000 + UINT64_MAX / 2000 % 1000 * 1280);
  }
  {
    const IntelSklIdentity id = skl_identity(0x3185, 0x0);   // Gemini Lake: 833.33 ns
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRc6 rc6(gt.uncore(), id, IntelSklRc6Config{kGt2Engines, 0, 0});
    uint64_t ns = 0;
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == 0);
    gt.bar0().poke(0x138108, 12);
    CHECK(rc6.residency_ns(&ns) == MemStatus::Ok && ns == 10000);
    CHECK(rc6.counter_ns(1) == 833 && rc6.counter_ns(24) == 20000 && rc6.counter_ns(25) == 20833);
  }
}

// ---------------------------------------------------------------- RPS

constexpr GtClock k12MHz{12'000'000'000ull};

// Big core: RP0 22, RP1 14, RPn 6 (50 MHz units): 66, 42, 18 in 16.667 MHz units. pcode 0x1A says 16 (48 units).
void big_core_caps(FakeIntelSklGt& gt, uint32_t rpe_50mhz = 16, bool fail = false) {
  gt.bar0().poke(0x145998, 22u | (14u << 8) | (6u << 16));
  gt.pcode([rpe_50mhz, fail](uint32_t mailbox, uint32_t data0, uint32_t) -> FakeIntelSklGt::PcodeReply {
    if (fail) return {1, data0};
    if ((mailbox & 0xFFu) == 0x1A) return {0, rpe_50mhz << 8};
    return {0, data0};
  });
}

std::vector<RegisterModel::Write> band_writes(uint32_t up_us) {
  const uint32_t up = up_us * 12 / 16, down = 32000 * 12 / 16;
  return {{0xA068, up}, {0xA02C, up * 95 / 100}, {0xA06C, down}, {0xA030, down * 85 / 100}};
}

void test_rps_limits() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    prepare(gt);
    big_core_caps(gt);
    IntelMemPcode pcode(gt.bar0(), gt.time(), id.mem_device());
    IntelSklRps rps(gt.uncore(), &pcode, nullptr, id, k12MHz);
    CHECK(rps.request(20) == MemStatus::NotReady && rps.enable() == MemStatus::NotReady);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 66 && rps.limits().rp1 == 42 && rps.limits().rpn == 18 && rps.limits().efficient == 48 && rps.pcode_failures() == 0);
  }
  {
    // pcode refuses (or is not given): RPe = RP1. A reply outside the range is clamped.
    const IntelSklIdentity id = skl_identity(0x5912, 0x2);
    FakeIntelSklGt gt(id);
    prepare(gt);
    big_core_caps(gt, 16, true);
    IntelMemPcode pcode(gt.bar0(), gt.time(), id.mem_device());
    IntelSklRps rps(gt.uncore(), &pcode, nullptr, id, k12MHz);
    CHECK(rps.read_limits() == MemStatus::Ok && rps.limits().efficient == 42 && rps.pcode_failures() == 1);
    IntelSklRps none(gt.uncore(), nullptr, nullptr, id, k12MHz);
    CHECK(none.read_limits() == MemStatus::Ok && none.limits().efficient == 42 && none.pcode_failures() == 1);
    big_core_caps(gt, 40);
    IntelSklRps high(gt.uncore(), &pcode, nullptr, id, k12MHz);
    CHECK(high.read_limits() == MemStatus::Ok && high.limits().efficient == 66);
  }
  {
    // LP: the other register and field order, used as read; no pcode.
    const IntelSklIdentity id = skl_identity(0x5A84, 0x9);
    FakeIntelSklGt gt(id);
    prepare(gt);
    gt.bar0().poke(0x138170, (50u << 16) | (30u << 8) | 12u);
    IntelSklRps rps(gt.uncore(), nullptr, nullptr, id, GtClock{19'200'000'000ull});
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 50 && rps.limits().rp1 == 30 && rps.limits().rpn == 12 && rps.limits().efficient == 30 && rps.pcode_failures() == 0);
    CHECK(rps.ring_frequencies() == MemStatus::Unsupported);
    // 19.2 MHz: 16000 us = 19200 units.
    const IntelSklRps::Thresholds t = rps.thresholds(RpsBand::Low);
    CHECK(t.up_ei == 19200 && t.up_threshold == 18240 && t.down_ei == 38400 && t.down_threshold == 32640);
  }
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    prepare(gt);
    IntelSklRps rps(gt.uncore(), nullptr, nullptr, id, k12MHz);
    gt.bar0().poke(0x145998, 0);
    CHECK(rps.read_limits() == MemStatus::Invalid);
    gt.bar0().poke(0x145998, 6u | (14u << 8) | (22u << 16));   // RPn above RP0
    CHECK(rps.read_limits() == MemStatus::Invalid);
    gt.bar0().set_dead(true);
    CHECK(rps.read_limits() == MemStatus::Dead);
  }
}

void test_rps_enable_and_governor() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt(id);
  prepare(gt);
  gt.interrupt_tree();
  big_core_caps(gt);
  IntelMemPcode pcode(gt.bar0(), gt.time(), id.mem_device());
  IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
  IntelSklRps rps(gt.uncore(), &pcode, &irq.core(), id, k12MHz);
  CHECK(rps.read_limits() == MemStatus::Ok);
  // The power modes at 12 MHz: 0.75 units per microsecond.
  const IntelSklRps::Thresholds low = rps.thresholds(RpsBand::Low), mid = rps.thresholds(RpsBand::Mid), high = rps.thresholds(RpsBand::High);
  CHECK(low.up_ei == 12000 && low.up_threshold == 11400 && low.down_ei == 24000 && low.down_threshold == 20400);
  CHECK(mid.up_ei == 9750 && mid.up_threshold == 9262 && high.up_ei == 7500 && high.up_threshold == 7125 && high.down_ei == 24000);
  CHECK(IntelSklRps::pmintrmsk_enabled() == 0x7FFFFFCFu && IntelSklRps::pmintrmsk_disabled() == 0x7FFFFFFFu);
  // Steps 1 to 5.
  gt.bar0().clear_log();
  CHECK(rps.enable() == MemStatus::Ok && rps.enabled());
  std::vector<RegisterModel::Write> want = {{0xA00C, 42u << 23}, {0xA070, 0xA}};
  for (const auto& w : band_writes(16000)) want.push_back(w);
  const std::vector<RegisterModel::Write> tail = {{0xA024, 0xD92},
                                                  {0xA008, 18u << 23},
                                                  {0xA014, (66u << 23) | (18u << 14)},
                                                  {0xA168, 0x7FFFFFCFu},
                                                  {irq::bank_ier(2), 0x30},
                                                  {irq::bank_imr(2), ~0x30u}};
  want.insert(want.end(), tail.begin(), tail.end());
  CHECK(same(writes_without_forcewake(gt.bar0()), want));
  CHECK(rps.enable() == MemStatus::Busy);
  CHECK(rps.current() == 18 && rps.band() == RpsBand::Low);
  // Up events: steps of 1, 2, 4, 8, 16; the power mode follows the frequency.
  const uint16_t up = 1u << 5, down = 1u << 4, timeout = 1u << 6;
  const uint32_t ups[] = {19, 21, 25, 33, 49};
  for (uint32_t f : ups) {
    gt.bar0().clear_log();
    CHECK(rps.on_events(up) == MemStatus::Ok && rps.current() == f);
    std::vector<RegisterModel::Write> w;
    if (f == 49) w = band_writes(13000);   // above RPe (48), below the maximum: between
    w.push_back({0xA008, f << 23});
    w.push_back({0xA014, 66u << 23});
    CHECK(same(writes_without_forcewake(gt.bar0()), w));
  }
  CHECK(rps.band() == RpsBand::Mid);
  // Up again: the step 32 is clamped to the maximum: high power.
  gt.bar0().clear_log();
  CHECK(rps.on_events(up) == MemStatus::Ok && rps.current() == 66 && rps.band() == RpsBand::High);
  // At the maximum another up event changes nothing.
  gt.bar0().clear_log();
  CHECK(rps.on_events(up) == MemStatus::Ok && rps.current() == 66 && writes_without_forcewake(gt.bar0()).empty());
  // The direction changes: the step starts again at -1 and doubles.
  CHECK(rps.on_events(down) == MemStatus::Ok && rps.current() == 65 && rps.band() == RpsBand::Mid);
  CHECK(rps.on_events(down) == MemStatus::Ok && rps.current() == 63);
  CHECK(rps.on_events(down) == MemStatus::Ok && rps.current() == 59);
  CHECK(rps.on_events(up) == MemStatus::Ok && rps.current() == 60);
  // The down timeout drops to RPe, then to the minimum.
  CHECK(rps.on_events(timeout) == MemStatus::Ok && rps.current() == 48 && rps.band() == RpsBand::Low);
  CHECK(rps.on_events(timeout) == MemStatus::Ok && rps.current() == 18);
  // At the floor the interrupt limits carry the minimum.
  CHECK(gt.bar0().peek(0xA014) == ((66u << 23) | (18u << 14)));
  // Work after idle: at least RPe; waitboost: the maximum; parking: the minimum.
  CHECK(rps.submitted_after_idle() == MemStatus::Ok && rps.current() == 48);
  CHECK(rps.request(55) == MemStatus::Ok && rps.current() == 55);
  gt.bar0().clear_log();
  CHECK(rps.submitted_after_idle() == MemStatus::Ok && rps.current() == 55 && writes_without_forcewake(gt.bar0()).empty());
  CHECK(rps.waitboost() == MemStatus::Ok && rps.current() == 66 && gt.bar0().peek(0xA008) == 66u << 23);
  CHECK(rps.park() == MemStatus::Ok && rps.current() == 18 && gt.bar0().peek(0xA008) == 18u << 23);
  // Soft limits.
  CHECK(rps.set_soft_limits(24, 60) == MemStatus::Ok && rps.current() == 24);
  CHECK(gt.bar0().peek(0xA014) == ((60u << 23) | (24u << 14)));
  CHECK(rps.request(100) == MemStatus::Ok && rps.current() == 60);
  CHECK(rps.waitboost() == MemStatus::Ok && rps.current() == 60);
  CHECK(rps.set_soft_limits(10, 60) == MemStatus::BadArgument);
  CHECK(rps.set_soft_limits(40, 30) == MemStatus::BadArgument);
  CHECK(rps.set_soft_limits(24, 70) == MemStatus::BadArgument);
  // The granted frequency.
  uint32_t granted = 0;
  gt.bar0().poke(0xA01C, (42u << 23) | 0x7Fu);
  CHECK(rps.actual(&granted) == MemStatus::Ok && granted == 42);
  // Disabling.
  gt.bar0().clear_log();
  CHECK(rps.disable() == MemStatus::Ok && !rps.enabled());
  CHECK(same(writes_without_forcewake(gt.bar0()), {{0xA024, 0}, {0xA168, 0x7FFFFFFFu}, {irq::bank_ier(2), 0}, {irq::bank_imr(2), 0xFFFFFFFFu}}));
  CHECK(rps.on_events(up) == MemStatus::NotReady);
  // A request while disabled writes the request alone.
  gt.bar0().clear_log();
  CHECK(rps.request(30) == MemStatus::Ok);
  CHECK(same(writes_without_forcewake(gt.bar0()), {{0xA008, 30u << 23}}));
  // Enabling again starts from the minimum soft limit in its power mode.
  CHECK(rps.enable() == MemStatus::Ok && rps.current() == 24 && rps.band() == RpsBand::Low);
  CHECK(gt.bar0().violations().empty());
}

void test_rps_failures_and_ring() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  {
    FakeIntelSklGt gt(id);
    prepare(gt);
    big_core_caps(gt);
    IntelSklRps no_clock(gt.uncore(), nullptr, nullptr, id, GtClock{});
    CHECK(no_clock.read_limits() == MemStatus::Ok && no_clock.enable() == MemStatus::BadArgument);
    CHECK(no_clock.ring_frequencies() == MemStatus::Unsupported);   // no pcode
    IntelSklRps rps(gt.uncore(), nullptr, nullptr, id, k12MHz);
    CHECK(rps.read_limits() == MemStatus::Ok);
    gt.refuse_wake(true);
    gt.bar0().clear_log();
    CHECK(rps.enable() == MemStatus::NoWake && !rps.enabled());
    CHECK(gt.bar0().writes_to(0xA024).empty());
    gt.refuse_wake(false);
    gt.bar0().set_dead(true);
    uint32_t granted = 1;
    CHECK(rps.actual(&granted) != MemStatus::Ok && granted == 0);
  }
  {
    FakeIntelSklGt gt(id);
    prepare(gt);
    std::vector<uint32_t> data;
    gt.bar0().poke(0x145998, 22u | (14u << 8) | (6u << 16));
    gt.pcode([&](uint32_t mailbox, uint32_t data0, uint32_t) -> FakeIntelSklGt::PcodeReply {
      if ((mailbox & 0xFFu) == 0x08) data.push_back(data0);
      if ((mailbox & 0xFFu) == 0x1A) return {0, 16u << 8};
      return {0, data0};
    });
    IntelMemPcode pcode(gt.bar0(), gt.time(), id.mem_device());
    IntelSklRps rps(gt.uncore(), &pcode, nullptr, id, k12MHz);
    uint32_t written = 0;
    CHECK(rps.ring_frequencies(&written) == MemStatus::NotReady);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.ring_frequencies(&written) == MemStatus::Ok && written == 17);   // 22 down to 6 in 50 MHz units
    CHECK(data.size() == 17 && data.front() == ((22u << 16) | 22u) && data.back() == ((6u << 16) | 6u));
    gt.pcode_hang(true);
    CHECK(rps.ring_frequencies(&written) == MemStatus::Timeout && written == 0);
  }
}

}  // namespace

int main() {
  test_rc6_big_core();
  test_rc6_failures();
  test_rc6_lp_firmware_check();
  test_rc6_residency();
  test_rps_limits();
  test_rps_enable_and_governor();
  test_rps_failures_and_ring();
  if (g_failed == 0) printf("IntelSklPowerTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
