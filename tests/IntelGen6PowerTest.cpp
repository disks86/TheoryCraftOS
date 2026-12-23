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

// The power-controller commands and RC6 of the Sandy Bridge unit (Gen6SandyBridge.md 5.7, 6.6, 15.1, 15.3) against the mailbox model of
// tests/FakeIntelGen6Pcode.hpp and the GT model: every command's data layout and transaction, every completion code, the busy and timeout
// paths with their documented waits, the 450 mV rule, the RC6 programming of IntelMemRc6's Sandy Bridge column value by value against
// 15.1, park / unpark / disable, residency units, the ring frequency table of IntelMemRps against 15.3, and threads sharing the mailbox.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Pcode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

IntelMemDevice snb() { return identify(0x8086, 0x0116, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

struct Rig {
  Rig() : mailbox(gt.regs), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()), pcode(gt.regs, time, snb()), commands(pcode) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.clear_log();
  }
  FakeIntelGen6Gt gt;
  FakeIntelGen6Pcode mailbox;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  IntelMemPcode pcode;
  IntelGen6Pcode commands;
  bool started = false;
};

void test_vid_arithmetic() {
  CHECK(vid_millivolts(0) == 245 && vid_millivolts(41) == 450 && vid_millivolts(255) == 1520);
  CHECK(millivolts_vid(450).value_or(0) == 41 && millivolts_vid(245).value_or(1) == 0 && millivolts_vid(1520).value_or(0) == 255);
  CHECK(!millivolts_vid(451).has_value() && !millivolts_vid(244).has_value() && !millivolts_vid(1525).has_value());
  CHECK(Rc6Vids::from(0x00302820).rc6 == 0x20 && Rc6Vids::from(0x00302820).rc6p == 0x28 && Rc6Vids::from(0x00302820).rc6pp == 0x30);
  CHECK((Rc6Vids{1, 2, 3}).word() == 0x030201);
  CHECK(kRc6ControlValue == 0x88040000u && (kRc6ControlValue & ((1u << 17) | (1u << 16))) == 0);
  CHECK(rc6_residency_ns(1000) == 1'280'000);
}

void test_commands() {
  Rig r;
  CHECK(r.started);
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.vids = 0x00302820; });
  Rc6Vids vids;
  CHECK(r.commands.read_rc6_vids(&vids) == PcodeStatus::Ok && vids.rc6 == 0x20 && vids.rc6p == 0x28 && vids.rc6pp == 0x30);
  // 6.6: DATA, DATA1 = 0, then the command with bit 31.
  CHECK(r.gt.regs.wrote_exactly({{0x138128, 0}, {0x13812C, 0}, {0x138124, 0x80000005}}));
  r.gt.regs.clear_log();
  CHECK(r.commands.write_rc6_vids(Rc6Vids{41, 42, 43}) == PcodeStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly({{0x138128, 0x2B2A29}, {0x13812C, 0}, {0x138124, 0x80000004}}));
  CHECK(r.mailbox.snapshot().vids == 0x2B2A29);
  // Minimum-frequency table: write GPU 18 (900 MHz) -> CPU 30 (3 GHz), read it back.
  r.gt.regs.clear_log();
  CHECK(r.commands.write_min_frequency(18, 30) == PcodeStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly({{0x138128, 0x1E12}, {0x13812C, 0}, {0x138124, 0x80000008}}));
  uint8_t cpu = 0;
  CHECK(r.commands.read_min_frequency(18, &cpu) == PcodeStatus::Ok && cpu == 30);
  CHECK(r.commands.read_min_frequency(19, &cpu) == PcodeStatus::Ok && cpu == 0);
  // Overclocking: bit 31 and the maximum ratio.
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.overclock = 0x80000018; });
  Overclock oc;
  CHECK(r.commands.read_overclock(&oc) == PcodeStatus::Ok && oc.supported && oc.max_ratio == 24);
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.overclock = 0x18; });
  CHECK(r.commands.read_overclock(&oc) == PcodeStatus::Ok && !oc.supported && oc.max_ratio == 24);
  CHECK(r.mailbox.snapshot().data1_nonzero == 0);
}

void test_voltage_rule() {
  Rig r;
  // 440 mV RC6: raised to 41, the other bytes kept.
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.vids = 0x00313227; });
  bool raised = false;
  CHECK(r.commands.raise_rc6_voltage(&raised) == PcodeStatus::Ok && raised);
  CHECK(r.mailbox.snapshot().vids == 0x00313229 && r.mailbox.snapshot().vid_writes == 1);
  // 450 mV and more: untouched.
  CHECK(r.commands.raise_rc6_voltage(&raised) == PcodeStatus::Ok && !raised && r.mailbox.snapshot().vid_writes == 1);
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.vids = 0x000000FF; });
  CHECK(r.commands.raise_rc6_voltage(&raised) == PcodeStatus::Ok && !raised);
  // A failed read writes nothing.
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) {
    s.vids = 0;
    s.fail_code = 0xFF;
  });
  CHECK(r.commands.raise_rc6_voltage(&raised) == PcodeStatus::Unimplemented && !raised && r.mailbox.snapshot().vid_writes == 1);
}

void test_completion_codes_and_waits() {
  struct Case {
    uint32_t code;
    PcodeStatus status;
  };
  const Case cases[] = {{1, PcodeStatus::IllegalCommand}, {2, PcodeStatus::MinFrequencyRatioOutOfRange}, {3, PcodeStatus::FirmwareTimeout},
                        {0xFF, PcodeStatus::Unimplemented}, {0x42, PcodeStatus::UnknownError}};
  for (const Case& c : cases) {
    Rig r;
    r.mailbox.with([&](FakeIntelGen6Pcode::State& s) { s.fail_code = c.code; });
    CHECK(r.commands.write_min_frequency(40, 30) == c.status);
    Rc6Vids vids{7, 7, 7};
    CHECK(r.commands.read_rc6_vids(&vids) == c.status && vids.rc6 == 7);   // the out-parameter untouched on failure
  }
  // Busy when the command is to be issued: nothing written.
  {
    Rig r;
    r.gt.regs.poke(0x138124, 0x80000000);
    Overclock oc;
    CHECK(r.commands.read_overclock(&oc) == PcodeStatus::Busy);
    CHECK(r.gt.regs.writes_to(0x138128).empty() && r.gt.regs.writes_to(0x138124).empty());
  }
  // Never completes: a read waits 500 us spinning plus 20 ms, a write 250 us plus its timeout (1 ms by default).
  {
    Rig r;
    r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.never_completes = true; });
    uint64_t before = r.time.total_delay_us();
    Rc6Vids vids;
    CHECK(r.commands.read_rc6_vids(&vids) == PcodeStatus::Timeout);
    CHECK(r.time.total_delay_us() - before >= 20'500);
    r.gt.regs.poke(0x138124, 0);
    before = r.time.total_delay_us();
    CHECK(r.commands.write_rc6_vids(Rc6Vids{41, 41, 41}) == PcodeStatus::Timeout);
    const uint64_t waited = r.time.total_delay_us() - before;
    CHECK(waited >= 1'250 && waited < 20'000);
  }
  // A dead device.
  {
    Rig r;
    r.gt.regs.set_dead(true);
    Rc6Vids vids;
    CHECK(r.commands.read_rc6_vids(&vids) == PcodeStatus::Dead);
  }
}

// The RC6 registers of 15.1 in the order IntelMemRc6 writes them (pcode traffic and forcewake left out).
std::vector<drivertest::RegisterModel::Write> rc6_writes(Rig& r) {
  std::vector<drivertest::RegisterModel::Write> out;
  for (const auto& w : r.gt.regs.writes()) {
    const bool rc = w.offset >= 0xA090 && w.offset <= 0xA0C0;
    const bool max_idle = w.offset == 0x2054 || w.offset == 0x12054 || w.offset == 0x22054;
    if (rc || max_idle) out.push_back(w);
  }
  return out;
}

void test_rc6() {
  Rig r;
  r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.vids = 0x00303028; });   // RC6 445 mV: raised
  IntelMemRc6 rc6(r.uncore, &r.pcode, rc6_config());
  CHECK(rc6.column() == Rc6Column::SandyBridge);
  CHECK(rc6.enable() == MemStatus::Ok);
  // 15.1 steps 1 to 13 and 15, value by value (step 14, the voltage check, runs through the mailbox before step 2).
  const std::vector<drivertest::RegisterModel::Write> want = {
      {0xA090, 0},                    // 1  RC_CONTROL off
      {0xA098, 1000u << 16},          // 2  RC1 wake rate limit
      {0xA09C, (40u << 16) | 30},     // 3  RC6
      {0xA0A0, 30},                   // 4  RC6pp
      {0xA0A8, 125000},               // 5  evaluation interval (160 ms)
      {0xA0AC, 25},                   // 6  idle hysteresis
      {0x2054, 10}, {0x12054, 10}, {0x22054, 10},   // 7  RING_MAX_IDLE of the three engines
      {0xA0B0, 0},                    // 8  RC_SLEEP
      {0xA0B4, 1000},                 // 9  RC1e threshold
      {0xA0B8, 50000},                // 10 RC6 threshold (64 ms)
      {0xA0BC, 150000},               // 11 RC6p threshold
      {0xA0C0, 64000},                // 12 RC6pp threshold
      {0xA090, kRc6ControlValue},     // 15 RC6 + EI mode + hardware control; never RC6p / RC6pp
  };
  const auto got = rc6_writes(r);
  CHECK(got.size() == want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK(got[i].offset == want[i].offset && got[i].value == want[i].value);
  CHECK(r.mailbox.snapshot().vids == 0x00303029);
  const auto cmds = r.mailbox.snapshot().commands;
  CHECK(cmds.size() == 2 && cmds[0] == 0x80000005 && cmds[1] == 0x80000004);
  // Parked: RC6 alone and an immediate request. Unparked: the hardware decides again.
  r.gt.regs.clear_log();
  CHECK(rc6_park(rc6) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0xA090) == std::vector<uint64_t>{0x40000} && r.gt.regs.writes_to(0xA094) == std::vector<uint64_t>{0x40000});
  CHECK(rc6_unpark(r.uncore) == MemStatus::Ok && r.gt.regs.writes_to(0xA090).back() == kRc6ControlValue);
  // Disable: RC_CONTROL 0, RC_STATE 0.
  r.gt.regs.clear_log();
  CHECK(rc6.disable() == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_in_order({{0xA090, 0}, {0xA094, 0}}) && r.gt.regs.writes_to(0xA210).empty());
  // Residency: GEN6_GT_GFX_RC6 in 1.28 us units.
  r.gt.regs.poke(0x138108, 1000);
  uint64_t raw = 0;
  CHECK(rc6.read_counter(Rc6Counter::Rc6, &raw) == MemStatus::Ok && raw == 1000);
  CHECK(rc6.counter_ns(Rc6Counter::Rc6, 1000) == rc6_residency_ns(1000));
  // A mailbox that does not answer: IntelMemRc6 leaves RC6 off (the document would continue; see the status file).
  Rig busy;
  busy.gt.regs.poke(0x138124, 0x80000000);
  IntelMemRc6 rc6b(busy.uncore, &busy.pcode, rc6_config());
  CHECK(rc6b.enable() == MemStatus::Timeout && busy.gt.regs.writes_to(0xA090) == std::vector<uint64_t>{0});
  // The well never wakes: nothing.
  {
    FakeIntelGen6Gt gt(FakeIntelGen6Gt::Mode::Never);
    FakeDriverTime time;
    IntelMemForcewake fw(gt.regs, time, fw_config());
    IntelMemUncore uncore(gt.regs, time, fw, snb());
    (void)fw.reset();
    (void)uncore.start();
    IntelMemRc6 rc6n(uncore, nullptr, rc6_config());
    CHECK(rc6n.enable() != MemStatus::Ok && gt.regs.writes_to(0xA090).empty());
    CHECK(rc6_unpark(uncore) != MemStatus::Ok && gt.regs.writes_to(0xA090).empty());
  }
}

void test_ring_frequency_table() {
  Rig r;
  // RP0 22 (1100 MHz), RP1 11, RPn 6; no overclocking.
  r.gt.regs.poke(IntelMemRps::kRpStateCap, 22u | (11u << 8) | (6u << 16));
  RpsConfig config;
  config.clock.millihertz = 12'500'000'000ull;
  IntelMemRps rps(r.uncore, &r.pcode, nullptr, config);
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.limits().rp0 == 22 && rps.limits().rp1 == 11 && rps.limits().rpn == 6 && rps.limits().overclock_max == 22);
  CHECK(rps.program_ring_frequencies(3400) == MemStatus::Ok);
  const auto s = r.mailbox.snapshot();
  // 15.3: from the maximum down to the minimum; below 15 the CPU floor is 800 MHz, above it max_ia - diff * 90 MHz, rounded to 100 MHz.
  CHECK(s.entries.size() == 22 - 6 + 1);
  for (size_t i = 0; i < s.entries.size(); ++i) {
    const uint32_t g = 22 - static_cast<uint32_t>(i);
    const uint32_t ia = g < 15 ? 8u : (3400u - (22u - g) * 90u + 50u) / 100u;
    CHECK(s.entries[i] == ((ia << 8) | g));
    CHECK((s.entries[i] >> 16) == 0);   // no ring-frequency byte on Sandy Bridge
  }
  CHECK(s.entries.front() == ((34u << 8) | 22) && s.entries[1] == ((33u << 8) | 21));
  uint8_t cpu = 0;
  CHECK(r.commands.read_min_frequency(15, &cpu) == PcodeStatus::Ok && cpu == 28);   // 3400 - 630 = 2770 -> 28
  // With overclocking the table starts at the overclocked maximum.
  Rig o;
  o.gt.regs.poke(IntelMemRps::kRpStateCap, 22u | (11u << 8) | (6u << 16));
  o.mailbox.with([](FakeIntelGen6Pcode::State& st) { st.overclock = 0x80000018; });
  IntelMemRps rps_oc(o.uncore, &o.pcode, nullptr, config);
  CHECK(rps_oc.read_limits() == MemStatus::Ok && rps_oc.limits().overclock_max == 24);
  CHECK(rps_oc.program_ring_frequencies(3400) == MemStatus::Ok && o.mailbox.snapshot().entries.front() == ((34u << 8) | 24));
  // A failing entry stops the table.
  Rig f;
  f.gt.regs.poke(IntelMemRps::kRpStateCap, 22u | (11u << 8) | (6u << 16));
  IntelMemRps rps_f(f.uncore, &f.pcode, nullptr, config);
  CHECK(rps_f.read_limits() == MemStatus::Ok);
  f.mailbox.with([](FakeIntelGen6Pcode::State& st) { st.fail_code = 2; });
  CHECK(rps_f.program_ring_frequencies(3400) == MemStatus::Invalid && f.mailbox.snapshot().commands.size() == 2);
}

void test_threads() {
  Rig r;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&r, t] {
      for (uint32_t i = 0; i < 100; ++i) {
        const uint8_t gpu = static_cast<uint8_t>(t * 32 + i % 32);
        CHECK(r.commands.write_min_frequency(gpu, static_cast<uint8_t>(gpu + 1)) == PcodeStatus::Ok);
        uint8_t cpu = 0;
        CHECK(r.commands.read_min_frequency(gpu, &cpu) == PcodeStatus::Ok && cpu == static_cast<uint8_t>(gpu + 1));
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(r.mailbox.snapshot().commands.size() == 800 && r.mailbox.snapshot().data1_nonzero == 0);
}

}  // namespace

int main() {
  test_vid_arithmetic();
  test_commands();
  test_voltage_rule();
  test_completion_codes_and_waits();
  test_rc6();
  test_ring_frequency_table();
  test_threads();
  if (g_failed) {
    printf("IntelGen6PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6PowerTest: all passed\n");
  return 0;
}
