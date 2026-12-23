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

// Gen11 forcewake bring-up, clocks, PCODE and GT power (docs/Hardware/Intel/Gen11IceLake.md 6.1, 6.4, 7.2, 15.1, 15.2):
//  - the fuses read without touching a video well, the GT's forcewake reset writing only the wells of present engines, the lost
//    acknowledge fallback and a well that never answers;
//  - the timestamp frequency from the crystal and from the divide logic, the fixed CTX_TIMESTAMP clock, unlisted crystals, a dead device;
//  - the PCODE commands with their encodings, the Type-C cold retries, "request until acknowledged" with its two phases;
//  - RC6's exact write order, park, residency in 1.28 us units and its check;
//  - RPS limits, the evaluation intervals converted with the measured clock, RP_CONTROL, the interrupt limits, the PMINTRMSK policy, the
//    GPM enable and mask, the step algorithm, idle, and the ring frequency table.
#include <stdio.h>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;
using intel_mem::PcodeStatus;

namespace {

IclDevice make(uint16_t id) {
  IclDevice d;
  (void)identify(0x8086, id, id >= 0x8A00 ? 7 : 1, &d);
  return d;
}

void fuse(drivertest::FakeIntelIclGt& gt, IclPlatform platform, uint32_t vv) {
  gt.fuses(vv, 1, platform == IclPlatform::IceLake ? 0 : 0xF0, 0, 0);
}

// Request registers of the Gen11 wells (5.4).
constexpr uint32_t kGtRequest = 0xA188, kRenderRequest = 0xA278;
constexpr uint32_t vdbox_request(uint32_t n) { return 0xA540 + 4 * n; }
constexpr uint32_t vebox_request(uint32_t n) { return 0xA560 + 4 * n; }

}  // namespace

static void test_forcewake() {
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  fuse(gt, IclPlatform::IceLake, 0x4);   // VCS2 fused off
  auto& r = gt.regs();
  IclFuses f;
  IclTopology t;
  CHECK(boot_topology(r, gt.rig.time, d, &f, &t) == MemStatus::Ok);
  CHECK(t.has(IclEngine::Vcs0) && !t.has(IclEngine::Vcs2) && t.has(IclEngine::Vecs0));
  // The bootstrap object wrote the GT and render requests only (reset, then the GT well for the fuses), and let the GT well go.
  CHECK(r.writes_to(kGtRequest).size() == 3 && r.writes_to(kGtRequest)[0] == 0xFFFF0000 && r.writes_to(kGtRequest)[1] == 0x00010001 &&
        r.writes_to(kGtRequest)[2] == 0x00010000);
  CHECK(r.writes_to(kRenderRequest).size() == 1 && r.writes_to(kRenderRequest)[0] == 0xFFFF0000);
  for (uint32_t n = 0; n < 4; ++n) CHECK(r.writes_to(vdbox_request(n)).empty() && r.writes_to(vebox_request(n)).empty());
  // The GT's own object: the wells of the engines that exist.
  r.clear_log();
  intel_mem::IntelMemForcewake fw(r, gt.rig.time, forcewake_config(d, &t));
  using intel_mem::domain_bit;
  using intel_mem::Domain;
  CHECK(fw.domains() == (domain_bit(Domain::Gt) | domain_bit(Domain::Render) | domain_bit(Domain::Vdbox0) | domain_bit(Domain::Vebox0)));
  CHECK(fw.reset() == intel_mem::ForcewakeStatus::Ok);
  for (uint32_t reg : {kGtRequest, kRenderRequest, vdbox_request(0), vebox_request(0)}) {
    CHECK(r.writes_to(reg).size() == 1 && r.writes_to(reg)[0] == 0xFFFF0000);
  }
  CHECK(r.writes_to(vdbox_request(2)).empty());
  // Ice Lake loses acknowledges (6.1 step 4): the fallback pulse brings it back.
  gt.rig.gt.well(kRenderRequest).mode = drivertest::FakeIntelMemGt::Mode::LostAck;
  intel_mem::IntelMemUncore uncore(r, gt.rig.time, fw, d.mem);
  uint32_t value = 0;
  CHECK(uncore.read32(0x2358, &value));
  CHECK(fw.fallback_wakes() == 1 && fw.failed_wakes() == 0);
  CHECK(r.wrote_in_order({{kRenderRequest, 0x00010001}, {kRenderRequest, 0x80008000}, {kRenderRequest, 0x80000000}}));
  // A well that never acknowledges: the access fails after the fallback passes, nothing is held.
  gt.rig.gt.well(vdbox_request(0)).mode = drivertest::FakeIntelMemGt::Mode::Never;
  CHECK(!uncore.read32(0x1C0358, &value));
  CHECK(fw.failed_wakes() == 1 && fw.users(Domain::Vdbox0) == 0);
  // A device that answers all-ones.
  drivertest::FakeIntelIclGt dead(d.mem);
  dead.regs().set_dead(true);
  CHECK(boot_topology(dead.regs(), dead.rig.time, d, &f, &t) == MemStatus::Dead);
  // A GT well that never wakes: the fuses cannot be read.
  drivertest::FakeIntelIclGt stuck(d.mem);
  fuse(stuck, IclPlatform::IceLake, 0);
  stuck.rig.gt.well(kGtRequest).mode = drivertest::FakeIntelMemGt::Mode::Never;
  CHECK(boot_topology(stuck.regs(), stuck.rig.time, d, &f, &t) == MemStatus::NoWake);
  // Elkhart Lake: VCS0 and VECS0 wells only.
  const IclDevice e = make(0x4571);
  drivertest::FakeIntelIclGt egt(e.mem);
  fuse(egt, IclPlatform::ElkhartLake, 0);
  CHECK(boot_topology(egt.regs(), egt.rig.time, e, &f, &t) == MemStatus::Ok);
  intel_mem::IntelMemForcewake efw(egt.regs(), egt.rig.time, forcewake_config(e, &t));
  CHECK(efw.domains() == (domain_bit(Domain::Gt) | domain_bit(Domain::Render) | domain_bit(Domain::Vdbox0) | domain_bit(Domain::Vebox0)));
}

static void test_clocks() {
  const IclDevice d = make(0x8A52);
  {
    drivertest::FakeIntelIclGt gt(d.mem);
    gt.regs().poke(kCtcMode, 0);
    gt.regs().poke(kRpmConfig0, (1u << 3) | (2u << 1));   // 19.2 MHz crystal, shift 2 (the reset value): 19.2 >> 1
    IclClocks c;
    CHECK(measure_clocks(gt.rig.uncore, &c) == MemStatus::Ok);
    CHECK(c.timestamp.millihertz == 9'600'000'000ull);
    CHECK(c.context.millihertz == 13'750'000'000ull && context_tick_ns(c) == 72);
    CHECK(c.timestamp.ticks_to_ns(9'600'000) == 1'000'000'000ull);
    gt.regs().poke(kRpmConfig0, (2u << 3) | (3u << 1));   // 38.4 MHz, shift 3: no division
    CHECK(measure_clocks(gt.rig.uncore, &c) == MemStatus::Ok && c.timestamp.millihertz == 38'400'000'000ull);
    gt.regs().poke(kRpmConfig0, (0u << 3) | (0u << 1));   // 24 MHz >> 3
    CHECK(measure_clocks(gt.rig.uncore, &c) == MemStatus::Ok && c.timestamp.millihertz == 3'000'000'000ull);
    gt.regs().poke(kRpmConfig0, (4u << 3));               // not a listed crystal
    CHECK(measure_clocks(gt.rig.uncore, &c) == MemStatus::Invalid);
  }
  {
    drivertest::FakeIntelIclGt gt(d.mem);
    gt.regs().poke(kCtcMode, 1);                          // the display's divide logic
    gt.regs().poke(kTimestampOverride, 11u | (3u << 12)); // (11 + 1) MHz + 1 MHz / 4
    IclClocks c;
    CHECK(measure_clocks(gt.rig.uncore, &c) == MemStatus::Ok && c.timestamp.millihertz == 12'250'000'000ull);
  }
  {
    drivertest::FakeIntelIclGt gt(d.mem);
    gt.regs().set_dead(true);
    IclClocks c;
    CHECK(measure_clocks(gt.rig.uncore, &c) != MemStatus::Ok);
  }
}

static void test_pcode() {
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  auto& m = gt.rig.gt;
  intel_mem::IntelMemPcode mailbox(gt.regs(), gt.rig.time, d.mem);
  IntelIclPcode pcode(mailbox, gt.rig.time);
  m.pcode_result0 = 0x1234;
  uint32_t v = 0, v1 = 0;
  CHECK(pcode.read_rc6_vids(&v) == PcodeStatus::Ok && v == 0x1234 && (m.pcode_last_command & 0xFF) == 0x05);
  CHECK(pcode.write_min_frequency(22, 0, 22) == PcodeStatus::Ok && (m.pcode_last_command & 0xFF) == 0x08);
  CHECK(gt.regs().writes_to(0x138128).back() == (22u | (22u << 16)));
  CHECK(pcode.write_min_frequency(0x100, 0, 0) == PcodeStatus::IllegalData);
  m.pcode_result0 = 0x00160016;
  CHECK(pcode.read_min_frequency(22, &v) == PcodeStatus::Ok && v == 0x00160016 && (m.pcode_last_command & 0xFF) == 0x09);
  m.pcode_result0 = 0xAA;
  m.pcode_result1 = 0xBB;
  CHECK(pcode.read_memory_info(1, 3, &v, &v1) == PcodeStatus::Ok && v == 0xAA && v1 == 0xBB);
  CHECK((m.pcode_last_command & 0xFFFFFF) == (0x0Du | (1u << 8) | (3u << 16)));
  CHECK(pcode.write_sagv(3) == PcodeStatus::Ok && (m.pcode_last_command & 0xFF) == 0x0E);
  m.pcode_result0 = 0x0E00;
  CHECK(pcode.read_efficient_frequency(&v) == PcodeStatus::Ok && v == 14 && (m.pcode_last_command & 0xFF) == 0x1A);
  // Type-C cold: succeeds at once, then waits 1 ms.
  uint64_t before = gt.rig.time.total_delay_us();
  uint32_t commands = m.pcode_commands;
  CHECK(pcode.exit_tc_cold() == PcodeStatus::Ok && m.pcode_commands == commands + 1 && (m.pcode_last_command & 0xFF) == 0x12);
  CHECK(gt.regs().writes_to(0x138128).back() == 0);
  CHECK(gt.rig.time.total_delay_us() - before >= 1'000);
  // Failing every time: three tries, the error reported.
  m.pcode_error = 0x11;
  commands = m.pcode_commands;
  CHECK(pcode.exit_tc_cold() == PcodeStatus::Rejected && m.pcode_commands == commands + 3);
  m.pcode_error = 0;
  // Request until acknowledged: the reply matches only after 1 ms of retries.
  m.pcode_result0 = 0;
  const uint64_t t0 = gt.rig.time.now_us();
  gt.rig.time.at(1'000, [&m] { m.pcode_result0 = 0x1; });
  CHECK(pcode.request(0x07, 0x3, 0x1, 0x1) == PcodeStatus::Ok);
  CHECK(pcode.last_request_attempts() > 2 && gt.rig.time.now_us() - t0 >= 1'000 && gt.rig.time.now_us() - t0 < 3'000);
  CHECK(gt.regs().writes_to(0x138128).back() == 0x3);
  // Never acknowledged: both phases (3 ms, then 50 ms) run out.
  m.pcode_result0 = 0;
  const uint64_t t1 = gt.rig.time.now_us();
  CHECK(pcode.request(0x07, 0x3, 0x1, 0x1) == PcodeStatus::Timeout);
  CHECK(gt.rig.time.now_us() - t1 >= 53'000);
  // A mailbox error that persists is what is reported.
  m.pcode_error = 0x01;
  CHECK(pcode.request(0x07, 0x3, 0x1, 0x1, 100) == PcodeStatus::IllegalCommand);
  m.pcode_error = 0;
}

namespace {
struct PowerRig {
  explicit PowerRig(uint16_t id) : device(make(id)), gt(device.mem), mailbox(gt.regs(), gt.rig.time, device.mem) {
    fuse(gt, device.platform(), 0);
    IclFuses f;
    (void)read_fuses(gt.rig.uncore, &f);
    (void)decode_topology(device.platform(), f, &topology);
    clocks.timestamp.millihertz = 9'600'000'000ull;
    clocks.context.millihertz = 13'750'000'000ull;
  }
  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  intel_mem::IntelMemPcode mailbox;
  IclTopology topology;
  IclClocks clocks;
};
}  // namespace

static void test_rc6() {
  PowerRig p(0x8A52);
  auto& r = p.gt.regs();
  IntelIclPower power(p.gt.rig.uncore, &p.mailbox, nullptr, p.topology, p.clocks);
  CHECK(power.enable_rc6() == MemStatus::Ok && power.rc6_on());
  CHECK(r.wrote_in_order({{0xA090, 0}, {kGucMaxIdleCount, 10}, {0xA090, 0}, {0xA09C, (54u << 16) | 85}, {0xA0A0, 150}, {0xA0A8, 125000},
                          {0xA0AC, 25}}));
  // RING_MAX_IDLE = 10: the video engines by the unit before intel_mem's sequence (RC6 still off), the others inside it.
  for (uint32_t base : {0x1C0000u, 0x1D0000u}) CHECK(r.wrote_in_order({{kGucMaxIdleCount, 10}, {base + 0x54, 10}, {0xA090, 0}, {0xA09C, (54u << 16) | 85}}));
  for (uint32_t base : {0x2000u, 0x22000u, 0x1C8000u}) CHECK(r.wrote_in_order({{0xA0AC, 25}, {base + 0x54, 10}, {0xA0B0, 0}}));
  for (uint32_t base : {0x2000u, 0x22000u, 0x1C0000u, 0x1D0000u, 0x1C8000u}) CHECK(r.writes_to(base + 0x54).size() == 1);
  CHECK(r.wrote_in_order({{0xA0B0, 0}, {0xA0B8, 50000}, {0xA0C4, 60}, {0xA0C8, 60}, {0xA090, kRc6ControlValue}, {0xA210, kPgEnableValue}}));
  CHECK(r.writes().back().offset == 0xA210);
  // Park and unpark.
  CHECK(power.park() == MemStatus::Ok);
  CHECK(r.wrote_in_order({{0xA090, 1u << 18}, {0xA094, 4u << 16}}));
  CHECK(power.unpark() == MemStatus::Ok && r.writes_to(0xA090).back() == kRc6ControlValue);
  // Residency: the counter in 1.28 us units.
  r.poke(kRc6Residency, 1000);
  uint64_t us = 0;
  CHECK(power.rc6_residency_us(&us) == MemStatus::Ok);
  r.poke(kRc6Residency, 1000 + 100000);
  CHECK(power.rc6_residency_us(&us) == MemStatus::Ok && us == 128000);
  // The check: a counter that stands still and one that moves.
  bool advanced = true;
  CHECK(power.check_rc6_residency(1000, &advanced) == MemStatus::Ok && !advanced);
  p.gt.rig.time.at(10, [&r] { r.poke(kRc6Residency, 200000); });
  CHECK(power.check_rc6_residency(1000, &advanced) == MemStatus::Ok && advanced);
  CHECK(power.disable_rc6() == MemStatus::Ok && !power.rc6_on() && r.writes_to(0xA090).back() == 0 && r.writes_to(0xA210).back() == 0);
  // A GT well that never wakes: RC6 stays off.
  PowerRig q(0x8A52);
  q.gt.rig.time.advance(1'000'000);
  q.gt.rig.fw.release_idle();   // the GT well the fuse read held goes back to sleep
  q.gt.wedge(intel_mem::Domain::Gt);
  IntelIclPower broken(q.gt.rig.uncore, &q.mailbox, nullptr, q.topology, q.clocks);
  CHECK(broken.enable_rc6() == MemStatus::NoWake && !broken.rc6_on());
  CHECK(q.gt.regs().writes_to(0xA090).empty());
}

static void test_rps() {
  PowerRig p(0x8A52);
  auto& r = p.gt.regs();
  r.poke(0x145998, 22u | (16u << 8) | (6u << 16));   // RP0 1100 MHz, RP1 800, RPn 300 (50 MHz units)
  r.poke(0x145EF0, 14u << 8);                        // RP1 from FREQ_INFO_REC
  p.gt.rig.gt.pcode_result0 = 0x0E00;                // pcode 0x1A: efficient 14 (and no overclocking)
  IntelIclInterrupts irq(p.gt.rig.uncore, p.topology);
  CHECK(irq.reset() == MemStatus::Ok && irq.enable(false) == MemStatus::Ok);
  IntelIclPower power(p.gt.rig.uncore, &p.mailbox, &irq.gt(), p.topology, p.clocks);
  r.clear_log();
  CHECK(power.enable_rps() == MemStatus::Ok && power.rps_on());
  const intel_mem::RpsLimits& l = power.rps().limits();
  CHECK(l.rp0 == 66 && l.rpn == 18 && l.rp1 == 42 && l.efficient == 42 && l.overclock_max == 66);
  // Steps 1 to 4: hysteresis, the low-power band at 9.6 MHz (16 ticks per unit), RP_CONTROL, the limits at the minimum.
  CHECK(r.writes_to(0xA070).back() == kRpIdleHysteresisValue);
  CHECK(r.writes_to(0xA068).back() == 16000u * 96 / 160 && r.writes_to(0xA02C).back() == 15200u * 96 / 160);
  CHECK(r.writes_to(0xA06C).back() == 32000u * 96 / 160 && r.writes_to(0xA030).back() == 27200u * 96 / 160);
  CHECK(r.writes_to(0xA024).back() == kRpControlValue);
  CHECK(r.writes_to(0xA014).back() == ((66u << 23) | (18u << 14)));
  CHECK(r.writes_to(0xA008).back() == (18u << 23));
  // Step 5: up and down threshold in the GPM enable and mask; PMINTRMSK at the minimum: only up threshold unmasked.
  CHECK(r.writes_to(0x19003C).back() == (0x30u << 16));
  CHECK((r.writes_to(0x1900EC).back() >> 16) == static_cast<uint16_t>(~0x30u));
  CHECK(r.writes_to(0xA168).back() == ~uint32_t{1u << 5});
  // Step 6: up-threshold events raise the request with a doubling step; in the middle both events are unmasked.
  CHECK(power.on_pm_events(intel_mem::kPmUpThreshold) == MemStatus::Ok);
  const uint32_t first = r.writes_to(0xA008).back() >> 23;
  CHECK(first > 18);
  CHECK(power.on_pm_events(intel_mem::kPmUpThreshold) == MemStatus::Ok);
  const uint32_t second = r.writes_to(0xA008).back() >> 23;
  CHECK(second - first > first - 18 || second == 66);
  CHECK(r.writes_to(0xA168).back() == ~uint32_t{(1u << 5) | (1u << 4)} || second == 66);
  // Boost to the maximum: only down threshold unmasked.
  CHECK(power.boost() == MemStatus::Ok && r.writes_to(0xA008).back() == (66u << 23));
  CHECK(r.writes_to(0xA168).back() == ~uint32_t{1u << 4});
  // Idle: the minimum and every event masked; busy again: the policy.
  CHECK(power.idle() == MemStatus::Ok && r.writes_to(0xA008).back() == (18u << 23) && r.writes_to(0xA168).back() == 0xFFFFFFFF);
  CHECK(power.busy() == MemStatus::Ok && r.writes_to(0xA168).back() == ~uint32_t{1u << 5});
  // The ring frequency table: PCODE 0x08 from RP0 (22) down to RPn (6) in 50 MHz units, DATA0 = f | f << 16.
  std::vector<uint64_t> table;
  for (uint64_t v : r.writes_to(0x138128)) {
    if ((v & 0xFF) == ((v >> 16) & 0xFF) && v != 0) table.push_back(v);
  }
  CHECK(table.size() == 17 && table.front() == (22u | (22u << 16)) && table.back() == (6u | (6u << 16)));
  // Disable: RP_CONTROL 0, the events off.
  CHECK(power.disable_rps() == MemStatus::Ok && !power.rps_on() && r.writes_to(0xA024).back() == 0 && r.writes_to(0x19003C).back() == 0);
  CHECK(power.idle() == MemStatus::NotReady && power.on_pm_events(intel_mem::kPmUpThreshold) == MemStatus::NotReady);
  // Limits that make no sense, and a ring table PCODE refuses: RPS is left off.
  PowerRig q(0x8A52);
  q.gt.regs().poke(0x145998, 0);
  IntelIclPower bad(q.gt.rig.uncore, &q.mailbox, nullptr, q.topology, q.clocks);
  CHECK(bad.enable_rps() == MemStatus::Invalid && !bad.rps_on());
  PowerRig w(0x8A52);
  w.gt.regs().poke(0x145998, 22u | (16u << 8) | (6u << 16));
  w.gt.rig.gt.pcode_error = 0x11;
  IntelIclPower refused(w.gt.rig.uncore, &w.mailbox, nullptr, w.topology, w.clocks);
  CHECK(refused.enable_rps() != MemStatus::Ok && !refused.rps_on());
  CHECK(w.gt.regs().writes_to(0xA024).back() == 0);
}

int main() {
  test_forcewake();
  test_clocks();
  test_pcode();
  test_rc6();
  test_rps();
  if (g_failed) {
    printf("IntelIclPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclPowerTest: all passed\n");
  return 0;
}
