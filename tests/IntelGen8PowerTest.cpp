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

// RC6 and frequency scaling of docs/Hardware/Intel/Gen8Broadwell.md 15.1 and 15.2 on the Gen8 GT model, with values worked out from
// the document by hand:
//  - 15.1 the enable sequence of each platform write by write (MAX_IDLE on every engine of GT2 and GT3, the Cherryview counter control
//    0x80038003 and PCBR at the last 32 KiB of stolen memory, Cherryview's RC_CONTROL 0x10000000, Broadwell's busy value 0 and the
//    RC6_CTX_INFO check), Broadwell's manual entry on idle (0x00040000, 4 << 16) and exit on busy, a lost power context at enable and at
//    idle, disable, the residency counters (Broadwell 1.28 us, Cherryview 40 bits behind the window in CZ periods), dead and asleep GTs;
//  - 15.2 the interval conversion ceil(ns / 1280) and the power-mode table; Broadwell limits with pcode 0x1a (clamped, RP1 on failure),
//    enable, requests (RPNSWREQ, RP_INTERRUPT_LIMITS with min only at the minimum, PMINTRMSK with bit 31 clear), the mode changes, the
//    governor (doubling steps, direction change, down timeout), idle / busy / boost, soft limits, the actual frequency, disable;
//    Cherryview's CCK clocks with their rounding, the code conversions, the Punit limits per EU count, enable with the bias and the GPLL
//    check, requests through Punit 0xd4 with the power-mode table on the first request, even-code steps, sideband failures.
#include <stdio.h>
#include <map>
#include <set>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rps.hpp"

using namespace hardware::intel_gen8;
using drivertest::IntelGen8Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::IIntelMemSideband;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Wr {
  uint32_t offset, value;
};

// The writes without the forcewake traffic and the interrupt banks.
std::vector<Wr> gt_writes(const RegisterModel& regs, size_t from_access = 0) {
  static const std::set<uint64_t> kSkip = {0xa188, 0x1300b0, 0x1300b8};
  std::vector<Wr> out;
  const auto all = regs.accesses();
  for (size_t i = from_access; i < all.size(); ++i)
    if (all[i].write && !kSkip.count(all[i].offset)) out.push_back({static_cast<uint32_t>(all[i].offset), static_cast<uint32_t>(all[i].value)});
  return out;
}

bool writes_are(const std::vector<Wr>& got, const std::vector<Wr>& want) {
  bool same = got.size() == want.size();
  for (size_t i = 0; same && i < want.size(); ++i) same = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!same) {
    printf("  got %zu writes, wanted %zu:\n", got.size(), want.size());
    for (const Wr& w : got) printf("   0x%x = 0x%x\n", w.offset, w.value);
  }
  return same;
}

// ---------------------------------------------------------------- RC6

void test_rc6_broadwell() {
  for (uint16_t id : {uint16_t{0x1616}, uint16_t{0x162b}}) {
    IntelGen8Rig rig(id);
    rig.gt.regs.poke(0x8504, 0x1);   // RC6_CTX_INFO: the context is valid
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.state() == Gen8Rc6State::Off);
    CHECK(rc6.enable() == MemStatus::Ok);
    std::vector<Wr> want = {{0xa090, 0}, {0xa09c, 0x00280000}, {0xa0a8, 125000}, {0xa0ac, 25}, {0x2054, 10}, {0x12054, 10}};
    if (rig.info.has_vcs1) want.push_back({0x1c054, 10});
    want.insert(want.end(), {{0x22054, 10}, {0x1a054, 10}, {0xa0b0, 0}, {0xa0b8, 625}});
    CHECK(writes_are(gt_writes(rig.gt.regs), want));
    CHECK(rig.gt.regs.read_count(0x8504) == 1);
    CHECK(rc6.state() == Gen8Rc6State::Busy && rig.gt.regs.peek(0xa090) == 0);
    // Idle: the context checked again, entry forced.
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_idle() == MemStatus::Ok);
    CHECK(writes_are(gt_writes(rig.gt.regs), {{0xa090, 0x00040000}, {0xa094, 0x00040000}}));
    CHECK(rig.gt.regs.read_count(0x8504) == 1);
    CHECK(rc6.state() == Gen8Rc6State::Resident);
    // Busy: the busy value (0).
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_busy() == MemStatus::Ok);
    CHECK(writes_are(gt_writes(rig.gt.regs), {{0xa090, 0}}));
    // Disable.
    rig.gt.regs.clear_log();
    CHECK(rc6.disable() == MemStatus::Ok);
    CHECK(writes_are(gt_writes(rig.gt.regs), {{0xa090, 0}, {0xa094, 0}}));
    CHECK(rc6.state() == Gen8Rc6State::Off);
    // Off: busy and idle change nothing.
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_idle() == MemStatus::Ok && rc6.gt_busy() == MemStatus::Ok);
    CHECK(gt_writes(rig.gt.regs).empty());
    CHECK(rc6.runtime_suspend_allowed());
  }
  // The power context lost at enable: RC6 stays off for good, no runtime suspend.
  {
    IntelGen8Rig rig(0x1616);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.enable() == MemStatus::NotReady);
    const auto w = gt_writes(rig.gt.regs);
    CHECK(w.size() >= 2 && w[w.size() - 2].offset == 0xa090 && w[w.size() - 2].value == 0 && w.back().offset == 0xa094 && w.back().value == 0);
    CHECK(rc6.state() == Gen8Rc6State::ContextLost && !rc6.runtime_suspend_allowed());
    rig.gt.regs.poke(0x8504, 1);
    CHECK(rc6.enable() == MemStatus::NotReady);   // not undone by a later good read
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_idle() == MemStatus::Ok);
    CHECK(gt_writes(rig.gt.regs).empty());
    CHECK(rc6.disable() == MemStatus::Ok && rc6.state() == Gen8Rc6State::ContextLost);
  }
  // Lost while running: found at the next idle.
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.regs.poke(0x8504, 1);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.enable() == MemStatus::Ok);
    rig.gt.regs.poke(0x8504, 0);
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_idle() == MemStatus::NotReady);
    CHECK(writes_are(gt_writes(rig.gt.regs), {{0xa090, 0}, {0xa094, 0}}));
    CHECK(rc6.state() == Gen8Rc6State::ContextLost);
  }
  // A dead GT and a GT that does not wake: nothing enabled.
  {
    IntelGen8Rig rig(0x1616);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    rig.gt.regs.set_dead(true);
    CHECK(rc6.enable() != MemStatus::Ok && rc6.state() == Gen8Rc6State::Off);
  }
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.wells_answer = false;
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.enable() == MemStatus::NoWake && rc6.state() == Gen8Rc6State::Off);
    CHECK(rig.gt.regs.writes_to(0xa09c).empty());
  }
}

void test_rc6_cherryview() {
  uint64_t at = 0;
  CHECK(IntelGen8Rc6::chv_power_context(0x7b000000, 64ull << 20, &at) && at == 0x7eff8000);
  CHECK(IntelGen8Rc6::chv_power_context(0x10000800, 0x10000, &at) && at == 0x10008000);   // rounded down to 4 KiB
  CHECK(!IntelGen8Rc6::chv_power_context(0x7b000000, 16 * 1024, &at));                 // smaller than 32 KiB
  CHECK(!IntelGen8Rc6::chv_power_context(0x100000000ull, 64ull << 20, &at));            // above PCBR's 32 bits
  CHECK(!IntelGen8Rc6::chv_power_context(~0ull - 0x1000, 0x10000, &at));                // wraps

  Gen8Rc6Config config;
  config.stolen_base = 0x7b000000;
  config.stolen_bytes = 64ull << 20;
  config.cz_clock_khz = 200000;
  {
    IntelGen8Rig rig(0x22b0);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, config);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(writes_are(gt_writes(rig.gt.regs),
                     {{0xa090, 0}, {0xa09c, 0x00280000}, {0xa0a8, 125000}, {0xa0ac, 25}, {0x2054, 10}, {0x12054, 10}, {0x22054, 10},
                      {0x1a054, 10}, {0xa0b0, 0}, {0xa0b8, 0x186}, {0x138104, 0x80038003}, {0x182120, 0x7eff8000}, {0xa090, 0x10000000}}));
    CHECK(rig.gt.regs.read_count(0x8504) == 0);
    // Busy and idle leave the Punit in charge.
    rig.gt.regs.clear_log();
    CHECK(rc6.gt_idle() == MemStatus::Ok && rc6.gt_busy() == MemStatus::Ok);
    CHECK(gt_writes(rig.gt.regs).empty());
    CHECK(rc6.state() == Gen8Rc6State::Busy);
  }
  // The firmware placed the power context: PCBR is left alone.
  {
    IntelGen8Rig rig(0x22b0);
    rig.gt.regs.poke(0x182120, 0x7f000000);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x182120).empty());
  }
  // PCBR empty and no stolen memory: BadArgument, RC6 left off.
  {
    IntelGen8Rig rig(0x22b0);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    CHECK(rc6.enable() == MemStatus::BadArgument);
    CHECK(rig.gt.regs.peek(0xa090) == 0 && rig.gt.regs.writes_to(0xa090).back() == 0 && rc6.state() == Gen8Rc6State::Off);
  }
}

void test_rc6_residency() {
  {
    IntelGen8Rig rig(0x1616);
    IntelGen8Rc6 rc6(rig.uncore, rig.info, Gen8Rc6Config{});
    uint64_t ns = 1;
    rig.gt.regs.poke(0x138108, 0xffffff00u);
    CHECK(rc6.residency_ns(false, &ns) == MemStatus::Ok && ns == 0);
    rig.gt.regs.poke(0x138108, 0x00000100u);   // wrapped: 0x200 ticks later
    CHECK(rc6.residency_ns(false, &ns) == MemStatus::Ok && ns == 0x200ull * 1280);
    CHECK(rc6.residency_ns(true, &ns) == MemStatus::Unsupported);
  }
  {
    // The 40-bit counter: VLV_COUNTER_CONTROL bit 15 selects the upper 32 bits.
    IntelGen8Rig rig(0x22b0);
    uint64_t counter = 0x1234567890ull;
    rig.gt.regs.define(0x138108).on_read([&](uint64_t) -> uint64_t {
      const bool high = (rig.gt.regs.peek(0x138104) & 0x8000) != 0;
      return high ? (counter >> 8) & 0xffffffffu : counter & 0xffffffffu;
    });
    Gen8Rc6Config config;
    IntelGen8Rc6 none(rig.uncore, rig.info, config);
    uint64_t ns = 0;
    CHECK(none.residency_ns(false, &ns) == MemStatus::BadArgument);   // no CZ clock
    config.cz_clock_khz = 200000;
    IntelGen8Rc6 rc6(rig.uncore, rig.info, config);
    CHECK(rc6.residency_ns(false, &ns) == MemStatus::Ok && ns == 0);
    counter += 1000;
    CHECK(rc6.residency_ns(false, &ns) == MemStatus::Ok && ns == 1000ull * 1000000 / 200000);
    CHECK((rig.gt.regs.peek(0x138104) & 0x8000) != 0);   // left with bit 15 set
  }
}

// ---------------------------------------------------------------- RPS

struct PcodeModel {
  RegisterModel& regs;
  uint32_t reply = 0;
  bool answer = true;
  explicit PcodeModel(RegisterModel& r) : regs(r) {
    regs.define(0x138124).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0 || !answer) return;
      if ((v & 0xff) == 0x1a) {
        regs.poke(0x138128, reply);
        regs.poke(0x138124, 0);
      } else {
        regs.poke(0x138124, 1);
      }
    });
  }
};

class FakeSideband final : public IIntelMemSideband {
 public:
  bool read(Unit unit, uint32_t reg, uint32_t* value) override {
    if (fail) return false;
    *value = regs[{unit, reg}];
    return true;
  }
  bool write(Unit unit, uint32_t reg, uint32_t value) override {
    if (fail) return false;
    regs[{unit, reg}] = value;
    log.push_back({unit, reg, value});
    return true;
  }
  struct Entry {
    Unit unit;
    uint32_t reg, value;
  };
  std::map<std::pair<Unit, uint32_t>, uint32_t> regs;
  std::vector<Entry> log;
  bool fail = false;
};

void test_power_modes() {
  CHECK(IntelGen8Rps::interval_units(13000ull * 1000) == 10157);   // 10156.25 rounded up (15.2: ceil)
  CHECK(IntelGen8Rps::interval_units(16000ull * 1000) == 12500);
  CHECK(IntelGen8Rps::interval_units(10000ull * 1000) == 7813);
  CHECK(IntelGen8Rps::interval_units(1280) == 1 && IntelGen8Rps::interval_units(1281) == 2 && IntelGen8Rps::interval_units(0) == 0);
  const Gen8PowerModeRegisters low = IntelGen8Rps::power_mode_registers(Gen8PowerMode::Low);
  const Gen8PowerModeRegisters mid = IntelGen8Rps::power_mode_registers(Gen8PowerMode::Mid);
  const Gen8PowerModeRegisters high = IntelGen8Rps::power_mode_registers(Gen8PowerMode::High);
  CHECK(low.up_ei == 12500 && low.up_threshold == 11875 && low.down_ei == 25000 && low.down_threshold == 21250);
  CHECK(mid.up_ei == 10157 && mid.up_threshold == 9649 && mid.down_ei == 25000 && mid.down_threshold == 21250);
  CHECK(high.up_ei == 7813 && high.up_threshold == 7422 && high.down_ei == 25000 && high.down_threshold == 21250);
}

std::vector<Wr> mode_writes(Gen8PowerMode mode) {
  const Gen8PowerModeRegisters r = IntelGen8Rps::power_mode_registers(mode);
  return {{0xa068, r.up_ei}, {0xa02c, r.up_threshold}, {0xa06c, r.down_ei}, {0xa030, r.down_threshold}, {0xa024, 0xd92}};
}

std::vector<Wr> cat(std::vector<Wr> a, const std::vector<Wr>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

constexpr uint32_t kCap = 0x16u | (0x0cu << 8) | (0x06u << 16);   // RP0 22 (1100 MHz), RP1 12, RPn 6

void test_rps_broadwell_limits() {
  struct Case {
    uint32_t reply, rpe;
  };
  for (const Case& c : {Case{0x0a00, 0x0a}, Case{0x2000, 0x16}, Case{0x0300, 0x06}}) {
    IntelGen8Rig rig(0x1616);
    PcodeModel pcode_model(rig.gt.regs);
    pcode_model.reply = c.reply;
    rig.gt.regs.poke(0x145998, kCap);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelGen8Rps rps(rig.uncore, rig.info, &pcode, nullptr, nullptr, 24);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 0x16 && rps.limits().rp1 == 0x0c && rps.limits().rpn == 0x06 && rps.limits().efficient == c.rpe);
    CHECK(!rps.pcode_failed());
    // Only command 0x1a goes to pcode (6.4).
    for (uint64_t w : rig.gt.regs.writes_to(0x138124)) CHECK((w & 0xff) == 0x1a);
  }
  {
    IntelGen8Rig rig(0x1616);
    PcodeModel pcode_model(rig.gt.regs);
    pcode_model.answer = false;
    rig.gt.regs.poke(0x145998, kCap);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelGen8Rps rps(rig.uncore, rig.info, &pcode, nullptr, nullptr, 24);
    CHECK(rps.read_limits() == MemStatus::Ok && rps.limits().efficient == 0x0c && rps.pcode_failed());
  }
  {
    IntelGen8Rig rig(0x1616);   // no pcode object: RP1
    rig.gt.regs.poke(0x145998, kCap);
    IntelGen8Rps rps(rig.uncore, rig.info, nullptr, nullptr, nullptr, 24);
    CHECK(rps.read_limits() == MemStatus::Ok && rps.limits().efficient == 0x0c && rps.pcode_failed());
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(rps.to_mhz(0x16) == 1100 && rps.from_mhz(1100) == 0x16 && rps.from_mhz(1124) == 0x16 && rps.from_mhz(1125) == 0x17);
  }
  {
    IntelGen8Rig rig(0x1616);
    IntelGen8Rps rps(rig.uncore, rig.info, nullptr, nullptr, nullptr, 24);
    CHECK(rps.enable() == MemStatus::NotReady);   // before read_limits
    CHECK(rps.read_limits() == MemStatus::Invalid);   // RP_STATE_CAP 0
    rig.gt.regs.poke(0x145998, 0x10u | (0x20u << 16));   // RPn above RP0
    CHECK(rps.read_limits() == MemStatus::Invalid);
    rig.gt.regs.set_dead(true);
    CHECK(rps.read_limits() != MemStatus::Ok);
  }
}

void test_rps_broadwell() {
  IntelGen8Rig rig(0x1616);
  PcodeModel pcode_model(rig.gt.regs);
  pcode_model.reply = 0x0a00;   // RPe 10
  rig.gt.regs.poke(0x145998, kCap);
  IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::Ok);
  IntelGen8Rps rps(rig.uncore, rig.info, &pcode, nullptr, &irq, 24);
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.request(10) == MemStatus::NotReady);
  rig.gt.regs.clear_log();
  CHECK(rps.enable() == MemStatus::Ok);
  // Step 2: RC_VIDEO_FREQ, the hysteresis, the low power mode, the minimum (with the lower limit), PMINTRMSK, then bank 2.
  CHECK(writes_are(gt_writes(rig.gt.regs),
                   cat(cat({{0xa00c, 0x0c000000}, {0xa070, 10}}, mode_writes(Gen8PowerMode::Low)),
                       {{0xa008, 0x06000000}, {0xa014, 0x16060000}, {0xa168, 0x7fffffdf}, {0x4432c, 0x30}, {0x44324, 0xffffffcf}})));
  CHECK(rps.enabled() && rps.current() == 6 && rps.mode() == Gen8PowerMode::Low);
  CHECK(irq.pm_events() == (hw::kPmUpThreshold | hw::kPmDownThreshold));

  // Between RPe and the maximum: the "between" mode, no lower limit, both events useful.
  rig.gt.regs.clear_log();
  CHECK(rps.request(14) == MemStatus::Ok);
  CHECK(writes_are(gt_writes(rig.gt.regs),
                   cat(cat({{0xa008, 14u << 24}}, mode_writes(Gen8PowerMode::Mid)), {{0xa014, 0x16000000}, {0xa168, 0x7fffffcf}})));
  // At the maximum: the high mode, only "down" useful. Above it: clamped.
  rig.gt.regs.clear_log();
  CHECK(rps.request(0xff) == MemStatus::Ok);
  CHECK(writes_are(gt_writes(rig.gt.regs),
                   cat(cat({{0xa008, 0x16000000}}, mode_writes(Gen8PowerMode::High)), {{0xa014, 0x16000000}, {0xa168, 0x7fffffef}})));
  // The same mode again: no power-mode writes.
  rig.gt.regs.clear_log();
  CHECK(rps.request(0x16) == MemStatus::Ok);
  CHECK(gt_writes(rig.gt.regs).size() == 3);

  // The governor: up steps 1, 2, 4 from the minimum; a direction change restarts at 1; a down timeout goes to RPe, then the minimum.
  CHECK(rps.request(6) == MemStatus::Ok);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 7);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 9);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 13);
  CHECK(rps.on_events(hw::kPmDownThreshold) == MemStatus::Ok && rps.current() == 12);
  CHECK(rps.on_events(hw::kPmDownThreshold) == MemStatus::Ok && rps.current() == 10);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 11);
  CHECK(rps.on_events(hw::kPmDownTimeout) == MemStatus::Ok && rps.current() == 11);   // not a Broadwell event: ignored
  CHECK(rig.gt.regs.peek(0xa008) == 11u << 24);
  // The events go back to bank 2 after each pass.
  CHECK(rig.gt.regs.peek(0x44324) == 0xffffffcfu);

  // Idle, busy, boost.
  CHECK(rps.idle() == MemStatus::Ok && rps.current() == 6 && rig.gt.regs.peek(0xa008) == 6u << 24);
  CHECK(rps.idle() == MemStatus::Ok && rps.busy() == MemStatus::Ok && rps.current() == 11);
  CHECK(rps.busy() == MemStatus::Ok && rps.current() == 11);
  CHECK(rps.boost() == MemStatus::Ok && rps.current() == 0x16);

  // Soft limits.
  CHECK(rps.set_soft_limits(8, 20) == MemStatus::Ok && rps.current() == 20 && rig.gt.regs.peek(0xa014) == 0x14000000u);
  CHECK(rps.request(1) == MemStatus::Ok && rps.current() == 8 && rig.gt.regs.peek(0xa014) == 0x14080000u);
  CHECK(rps.set_soft_limits(5, 20) == MemStatus::BadArgument && rps.set_soft_limits(10, 9) == MemStatus::BadArgument);
  CHECK(rps.set_soft_limits(6, 0x17) == MemStatus::BadArgument);

  // The actual frequency: RPSTAT1 bits 13:7.
  rig.gt.regs.poke(0xa01c, (0x0bu << 7) | 0x7f | (1u << 14));
  uint32_t f = 0;
  CHECK(rps.actual(&f) == MemStatus::Ok && f == 0x0b);

  // Disable: hardware off, everything masked.
  rig.gt.regs.clear_log();
  CHECK(rps.disable() == MemStatus::Ok && !rps.enabled());
  CHECK(writes_are(gt_writes(rig.gt.regs), {{0xa024, 0}, {0xa168, 0x7fffffff}, {0x4432c, 0}, {0x44324, 0xffffffff}}));
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::NotReady && rps.idle() == MemStatus::NotReady);

  // Enable on a dead device fails and leaves nothing enabled.
  rig.gt.regs.set_dead(true);
  CHECK(rps.enable() != MemStatus::Ok && !rps.enabled());
}

void chv_sideband(FakeSideband& sb) {
  using U = IIntelMemSideband::Unit;
  sb.regs[{U::Cck, 0x08}] = 0x1;                        // HPLL VCO 1600 MHz
  sb.regs[{U::Cck, 0x62}] = (0x0eu << 8) | 0x0eu;       // CZ = round(3200000 / 15) = 213333 kHz
  sb.regs[{U::Cck, 0x67}] = (0x02u << 8) | 0x01u;       // a change in progress: bits 4:0 (1) are used: ref = 213333 kHz
  sb.regs[{U::Punit, 0x136}] = 0x201c1810;              // RP0 by EU count: 8 -> 0x20, 12 -> 0x1c, 16 -> 0x18; RP1 0x10
  sb.regs[{U::Punit, 0xdf}] = 0x0e00;                   // RPe 0x0e
  sb.regs[{U::Punit, 0x137}] = 0x0800;                  // RPn 8
  sb.regs[{U::Punit, 0xd8}] = 0x10;                     // GPLL enabled
}

void test_rps_cherryview() {
  using U = IIntelMemSideband::Unit;
  // RP0 by EU count.
  for (const auto& [eus, rp0] : std::vector<std::pair<uint32_t, uint32_t>>{{8, 0x20}, {12, 0x1c}, {16, 0x18}, {14, 0x18}}) {
    IntelGen8Rig rig(0x22b0);
    FakeSideband sb;
    chv_sideband(sb);
    IntelGen8Rps rps(rig.uncore, rig.info, nullptr, &sb, nullptr, eus);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == rp0 && rps.limits().rp1 == 0x10 && rps.limits().efficient == 0x0e && rps.limits().rpn == 8);
    CHECK(rps.cz_khz() == 213333 && rps.ref_khz() == 213333);
  }
  // Rounding of the clocks: 2 x 2400000 / 7 = 685714.29 -> 685714; 2 x 685714 / 3 = 457142.67 -> 457143.
  {
    IntelGen8Rig rig(0x22b0);
    FakeSideband sb;
    chv_sideband(sb);
    sb.regs[{U::Cck, 0x08}] = 0x3;
    sb.regs[{U::Cck, 0x62}] = 0x06;
    sb.regs[{U::Cck, 0x67}] = 0x02;
    IntelGen8Rps rps(rig.uncore, rig.info, nullptr, &sb, nullptr, 16);
    CHECK(rps.read_limits() == MemStatus::Ok && rps.cz_khz() == 685714 && rps.ref_khz() == 457143);
  }
  IntelGen8Rig rig(0x22b0);
  FakeSideband sb;
  chv_sideband(sb);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::Ok);
  IntelGen8Rps rps(rig.uncore, rig.info, nullptr, &sb, &irq, 16);
  CHECK(rps.read_limits() == MemStatus::Ok);
  // Conversions: MHz = round(213333 x code / 4000); code = round(2000 x MHz / 213333) x 2.
  CHECK(rps.to_mhz(12) == 640 && rps.to_mhz(0x18) == 1280 && rps.from_mhz(640) == 12 && rps.from_mhz(600) == 12);
  rig.gt.regs.clear_log();
  CHECK(rps.enable() == MemStatus::Ok);
  CHECK(writes_are(gt_writes(rig.gt.regs),
                   cat(cat({{0xa010, 1000000}, {0xa02c, 59400}, {0xa030, 245000}, {0xa068, 66000}, {0xa06c, 350000}, {0xa070, 10},
                            {0xa024, 0x592}},
                           mode_writes(Gen8PowerMode::Low)),
                       {{0xa014, 0x18080000}, {0xa168, 0x7fffffdf}, {0x4432c, 0x70}, {0x44324, 0xffffff8f}})));
  CHECK(sb.log.size() == 2 && sb.log[0].unit == U::Punit && sb.log[0].reg == 0x04 && sb.log[0].value == 0x0f);
  CHECK(sb.log[1].reg == 0xd4 && sb.log[1].value == 8);
  // Above the minimum the down timeout is useful too.
  rig.gt.regs.clear_log();
  CHECK(rps.request(0x12) == MemStatus::Ok);
  CHECK(sb.log.back().reg == 0xd4 && sb.log.back().value == 0x12);
  CHECK(writes_are(gt_writes(rig.gt.regs), cat(mode_writes(Gen8PowerMode::Mid), {{0xa014, 0x18000000}, {0xa168, 0x7fffff8f}})));
  // Even steps: 2, 4, 8, clamped at RP0 (24); the down timeout to RPe; again to the minimum.
  CHECK(rps.request(8) == MemStatus::Ok);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 10);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 14);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 22);
  CHECK(rps.on_events(hw::kPmUpThreshold) == MemStatus::Ok && rps.current() == 24);
  CHECK(rps.on_events(hw::kPmDownTimeout) == MemStatus::Ok && rps.current() == 0x0e);
  CHECK(rps.on_events(hw::kPmDownTimeout) == MemStatus::Ok && rps.current() == 8);
  CHECK(sb.log.back().value == 8);
  CHECK(rps.request(13) == MemStatus::Ok && rps.current() % 2 == 0);
  CHECK(rps.set_soft_limits(9, 20) == MemStatus::BadArgument && rps.set_soft_limits(10, 20) == MemStatus::Ok);
  sb.regs[{U::Punit, 0xd8}] = 0x1410;
  uint32_t f = 0;
  CHECK(rps.actual(&f) == MemStatus::Ok && f == 0x14);
  // The sideband fails: the request fails.
  sb.fail = true;
  CHECK(rps.request(16) == MemStatus::Timeout);
  CHECK(rps.actual(&f) == MemStatus::Timeout);

  // GPLL off: NotReady, RP_CONTROL back to 0.
  {
    IntelGen8Rig r2(0x22b0);
    FakeSideband s2;
    chv_sideband(s2);
    s2.regs[{U::Punit, 0xd8}] = 0;
    IntelGen8Rps p2(r2.uncore, r2.info, nullptr, &s2, nullptr, 16);
    CHECK(p2.read_limits() == MemStatus::Ok);
    CHECK(p2.enable() == MemStatus::NotReady && !p2.enabled());
    CHECK(r2.gt.regs.peek(0xa024) == 0 && r2.gt.regs.peek(0xa168) == 0x7fffffffu);
  }
  // No sideband, or one that fails.
  {
    IntelGen8Rig r2(0x22b0);
    IntelGen8Rps p2(r2.uncore, r2.info, nullptr, nullptr, nullptr, 16);
    CHECK(p2.read_limits() == MemStatus::NotReady);
    FakeSideband s2;
    s2.fail = true;
    IntelGen8Rps p3(r2.uncore, r2.info, nullptr, &s2, nullptr, 16);
    CHECK(p3.read_limits() == MemStatus::Timeout);
    FakeSideband s3;   // everything 0: RP0 0
    IntelGen8Rps p4(r2.uncore, r2.info, nullptr, &s3, nullptr, 16);
    CHECK(p4.read_limits() == MemStatus::Invalid);
  }
}

}  // namespace

int main() {
  test_rc6_broadwell();
  test_rc6_cherryview();
  test_rc6_residency();
  test_power_modes();
  test_rps_broadwell_limits();
  test_rps_broadwell();
  test_rps_cherryview();
  if (g_failed) {
    printf("IntelGen8PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8PowerTest: all passed\n");
  return 0;
}
