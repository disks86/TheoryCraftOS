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

// Frequency scaling of the Sandy Bridge unit (Gen6SandyBridge.md 15.2, registers 5.6 and 5.8) against the GT, interrupt-bank and
// mailbox models: the unit conversion with its rounding, the mode table and transition rules, PMINTRMSK (bit 2 never masked), the
// capabilities with and without overclocking, the exact enable sequence, the step algorithm event by event with the mode registers
// rewritten only on a change, boosting, the interactive override, the user limits, parking, disable, RPSTAT1, and threads.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "FakeIntelGen6Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::FakeIntelGen6Pcode;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kCap = 0x145998, kRpstat1 = 0xA01C;
constexpr uint32_t kSwReq = 0xA008, kDownTimeout = 0xA010, kLimits = 0xA014, kControl = 0xA024, kUpThr = 0xA02C, kDownThr = 0xA030;
constexpr uint32_t kUpEi = 0xA068, kDownEi = 0xA06C, kIdleHyst = 0xA070, kPmintrmsk = 0xA168;
constexpr uint32_t kPmImr = 0x44024, kPmIir = 0x44028, kPmIer = 0x4402C;
constexpr uint32_t kEvents = pm_irq::kUpThreshold | pm_irq::kDownThreshold | pm_irq::kDownTimeout;
constexpr uint32_t kRpn = 6, kRp1 = 11, kRp0 = 22;

IntelMemDevice snb() { return identify(0x8086, 0x0116, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

struct Rig {
  explicit Rig(uint32_t overclock = 0, uint32_t cap = kRp0 | (kRp1 << 8) | (kRpn << 16))
      : irq(gt), mailbox(gt.regs), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()), pcode(gt.regs, time, snb()),
        commands(pcode), interrupts(uncore, InterruptOptions{}), rps(uncore, &commands, interrupts) {
    mailbox.with([&](FakeIntelGen6Pcode::State& s) { s.overclock = overclock; });
    gt.regs.poke(kCap, cap);
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start() && interrupts.reset() == MemStatus::Ok && interrupts.enable() == MemStatus::Ok;
    gt.regs.clear_log();
  }
  std::vector<RegisterModel::Write> writes() {
    std::vector<RegisterModel::Write> out;
    for (const auto& w : gt.regs.writes())
      if (w.offset != FakeIntelGen6Gt::kForcewake && w.offset < 0x138000) out.push_back(w);
    return out;
  }
  uint32_t peek(uint32_t offset) { return static_cast<uint32_t>(gt.regs.peek(offset)); }
  bool ready() { return started && rps.read_capabilities() == MemStatus::Ok && rps.enable() == MemStatus::Ok; }
  // The interrupt routine took `events`; the thread reacts.
  MemStatus event(uint32_t events) {
    irq.raise(FakeIntelGen6Irq::kPm, events);
    InterruptSnapshot s;
    (void)interrupts.fast_routine(&s);
    return rps.on_events(s.pm);
  }
  FakeIntelGen6Gt gt;
  FakeIntelGen6Irq irq;
  FakeIntelGen6Pcode mailbox;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  IntelMemPcode pcode;
  IntelGen6Pcode commands;
  IntelGen6Interrupts interrupts;
  IntelGen6Rps rps;
  bool started = false;
};

bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    printf("  got:\n");
    for (const auto& w : got) printf("    0x%llx = 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
    printf("  wanted:\n");
    for (const auto& w : want) printf("    0x%llx = 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
  }
  return ok;
}

uint32_t m32(uint32_t v) { return v; }

void test_units_and_modes() {
  // us / 1.28, rounded up to a multiple of 25.
  CHECK(rp_units(16000) == 12500 && rp_units(15200) == 11875 && rp_units(32000) == 25000 && rp_units(27200) == 21250);
  CHECK(rp_units(13000) == 10175 && rp_units(12350) == 9650 && rp_units(10000) == 7825 && rp_units(9500) == 7425);
  CHECK(rp_units(0) == 0 && rp_units(1) == 25 && rp_units(32) == 25 && rp_units(33) == 50);
  const RpsModeValues low = rps_mode_values(RpsMode::Low), mid = rps_mode_values(RpsMode::Between), high = rps_mode_values(RpsMode::High);
  CHECK(low.up_ei_us == 16000 && mid.up_ei_us == 13000 && high.up_ei_us == 10000);
  CHECK(low.down_ei_us == 32000 && mid.down_ei_us == 32000 && high.down_ei_us == 32000);
  CHECK(low.up_ei == 12500 && low.up_threshold == 11875 && low.down_ei == 25000 && low.down_threshold == 21250);
  CHECK(mid.up_ei == 10175 && mid.up_threshold == 9650 && high.up_ei == 7825 && high.up_threshold == 7425);
  CHECK(IntelGen6Rps::kControl == 0xD92u);
  // PMINTRMSK: bit 2 always open.
  CHECK(rps_pmintrmsk(6, 6, 22) == ~m32(pm_irq::kUpEiExpired | pm_irq::kUpThreshold));
  CHECK(rps_pmintrmsk(22, 6, 22) == ~m32(pm_irq::kUpEiExpired | pm_irq::kDownThreshold | pm_irq::kDownTimeout));
  CHECK(rps_pmintrmsk(10, 6, 22) == ~m32(pm_irq::kUpEiExpired | kEvents));
  for (uint32_t f = 0; f < 40; ++f) CHECK((rps_pmintrmsk(f, 6, 22) & pm_irq::kUpEiExpired) == 0);
}

void test_mode_rules() {
  // From LOW: to BETWEEN only above RP1 + 1 and going up.
  CHECK(choose_rps_mode(RpsMode::Low, 8, 12, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Low);
  CHECK(choose_rps_mode(RpsMode::Low, 8, 13, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Between);
  CHECK(choose_rps_mode(RpsMode::Low, 14, 13, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Low);
  // From BETWEEN.
  CHECK(choose_rps_mode(RpsMode::Between, 14, 11, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Low);
  CHECK(choose_rps_mode(RpsMode::Between, 10, 11, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Between);
  CHECK(choose_rps_mode(RpsMode::Between, 14, 12, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Between);
  CHECK(choose_rps_mode(RpsMode::Between, 14, 22, kRp1, kRp0, kRpn, 26, false) == RpsMode::High);
  CHECK(choose_rps_mode(RpsMode::Between, 23, 22, kRp1, kRp0, kRpn, 26, false) == RpsMode::Between);
  // From HIGH: to BETWEEN below (RP1 + RP0) / 2 = 16 going down.
  CHECK(choose_rps_mode(RpsMode::High, 20, 16, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::High);
  CHECK(choose_rps_mode(RpsMode::High, 20, 15, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Between);
  CHECK(choose_rps_mode(RpsMode::High, 10, 15, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::High);
  // The overrides.
  CHECK(choose_rps_mode(RpsMode::High, 20, kRpn, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::Low);
  CHECK(choose_rps_mode(RpsMode::Low, 20, kRp0, kRp1, kRp0, kRpn, kRp0, false) == RpsMode::High);
  CHECK(choose_rps_mode(RpsMode::Low, 6, 6, kRp1, kRp0, kRpn, kRp0, true) == RpsMode::High);
}

void test_capabilities() {
  {
    Rig r;
    CHECK(r.started && r.rps.read_capabilities() == MemStatus::Ok);
    const RpsCapabilities& c = r.rps.capabilities();
    CHECK(c.rp0 == kRp0 && c.rp1 == kRp1 && c.rpn == kRpn && !c.overclock && c.hardware_max == kRp0);
    CHECK(r.rps.min_limit() == kRpn && r.rps.max_limit() == kRp0 && r.rps.current() == kRpn);
    // Mailbox 0x0C was asked once.
    const auto st = r.mailbox.snapshot();
    CHECK(st.commands.size() == 1 && (st.commands[0] & 0xFF) == 0x0C);
  }
  {
    Rig r(0x80000000u | 26);
    CHECK(r.rps.read_capabilities() == MemStatus::Ok);
    CHECK(r.rps.capabilities().overclock && r.rps.capabilities().hardware_max == 26 && r.rps.max_limit() == 26);
  }
  {
    Rig r(26);   // bit 31 clear: not allowed
    CHECK(r.rps.read_capabilities() == MemStatus::Ok && r.rps.capabilities().hardware_max == kRp0);
  }
  {
    Rig r(0x80000000u | 20);   // below RP0: ignored
    CHECK(r.rps.read_capabilities() == MemStatus::Ok && r.rps.capabilities().hardware_max == kRp0 && r.rps.ignored_overclock() == 1);
  }
  {
    Rig r(0x80000000u | 0xC8);   // above what RPNSWREQ can carry
    CHECK(r.rps.read_capabilities() == MemStatus::Ok && r.rps.capabilities().hardware_max == kRp0 && r.rps.ignored_overclock() == 1);
  }
  {
    Rig r;
    r.mailbox.with([](FakeIntelGen6Pcode::State& s) { s.fail_code = 0xFF; });
    CHECK(r.rps.read_capabilities() == MemStatus::Ok && r.rps.capabilities().hardware_max == kRp0 && r.rps.ignored_overclock() == 1);
  }
  {
    Rig r(0, 10 | (11u << 8) | (6u << 16));   // RP1 above RP0
    CHECK(r.rps.read_capabilities() == MemStatus::Invalid);
    CHECK(r.rps.enable() == MemStatus::NotReady);
  }
  {
    Rig r(0, 0);
    CHECK(r.rps.read_capabilities() == MemStatus::Invalid);
  }
  {
    Rig r;
    r.gt.regs.poke(kCap, 0xFFFFFFFFu);
    CHECK(r.rps.read_capabilities() == MemStatus::Dead);
  }
}

void test_enable() {
  Rig r;
  CHECK(r.started && r.rps.read_capabilities() == MemStatus::Ok);
  r.gt.regs.clear_log();
  CHECK(r.rps.enable() == MemStatus::Ok);
  const std::vector<RegisterModel::Write> want = {
      {kDownTimeout, 50000}, {kIdleHyst, 10},
      {kUpEi, 12500}, {kUpThr, 11875}, {kDownEi, 25000}, {kDownThr, 21250}, {kControl, 0xD92},
      {kSwReq, kRpn << 25}, {kLimits, (kRp0 << 24) | (kRpn << 16)}, {kPmintrmsk, ~m32(pm_irq::kUpEiExpired | pm_irq::kUpThreshold)},
      {kPmIir, kEvents}, {kPmIir, kEvents}, {kPmImr, ~kEvents}, {kPmIer, kEvents},
  };
  CHECK(same(r.writes(), want));
  CHECK(r.rps.enabled() && r.rps.mode() == RpsMode::Low && r.rps.current() == kRpn);
  CHECK(r.fw.users(Domain::Render) == 0);
}

void test_steps() {
  Rig r;
  CHECK(r.ready());
  const size_t mode_writes0 = r.gt.regs.writes_to(kUpEi).size();
  // Up threshold: 1, 2, 4, 8 ...
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 7 && r.rps.last_step() == 1);
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 9 && r.rps.last_step() == 2);
  CHECK(r.rps.mode() == RpsMode::Low && r.gt.regs.writes_to(kUpEi).size() == mode_writes0);   // no change: not rewritten
  CHECK(r.peek(kSwReq) == (9u << 25) && r.peek(kLimits) == (kRp0 << 24));
  CHECK(r.peek(kPmintrmsk) == ~m32(pm_irq::kUpEiExpired | kEvents));
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 13 && r.rps.mode() == RpsMode::Between);
  CHECK(r.peek(kUpEi) == 10175 && r.peek(kUpThr) == 9650 && r.peek(kControl) == 0xD92);
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 21 && r.rps.last_step() == 8);
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == kRp0 && r.rps.mode() == RpsMode::High);
  CHECK(r.peek(kUpEi) == 7825 && r.peek(kPmintrmsk) == ~m32(pm_irq::kUpEiExpired | pm_irq::kDownThreshold | pm_irq::kDownTimeout));
  // At the maximum the step is 0.
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == kRp0 && r.rps.last_step() == 0);
  // Down threshold: -1, -2, -4.
  CHECK(r.event(pm_irq::kDownThreshold) == MemStatus::Ok && r.rps.current() == 21 && r.rps.last_step() == -1);
  CHECK(r.event(pm_irq::kDownThreshold) == MemStatus::Ok && r.rps.current() == 19 && r.rps.mode() == RpsMode::High);
  CHECK(r.event(pm_irq::kDownThreshold) == MemStatus::Ok && r.rps.current() == 15 && r.rps.mode() == RpsMode::Between);
  // An up event after down steps restarts at +1.
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 16 && r.rps.last_step() == 1);
  // Down timeout: to RP1 from above it, then to the minimum.
  CHECK(r.event(pm_irq::kDownTimeout) == MemStatus::Ok && r.rps.current() == kRp1 && r.rps.last_step() == 0);
  CHECK(r.rps.mode() == RpsMode::Low);
  CHECK(r.event(pm_irq::kDownTimeout) == MemStatus::Ok && r.rps.current() == kRpn);
  CHECK(r.peek(kLimits) == ((kRp0 << 24) | (kRpn << 16)));
  // Down threshold at the minimum: 0.
  CHECK(r.event(pm_irq::kDownThreshold) == MemStatus::Ok && r.rps.current() == kRpn && r.rps.last_step() == 0);
  // Up threshold wins over the down events of the same interrupt; anything else is step 0.
  CHECK(r.event(pm_irq::kUpThreshold | pm_irq::kDownTimeout) == MemStatus::Ok && r.rps.current() == kRpn + 1);
  CHECK(r.rps.on_events(pm_irq::kDownEiExpired) == MemStatus::Ok && r.rps.current() == kRpn + 1 && r.rps.last_step() == 0);
  // The events masked by the routine are open again after each reaction.
  CHECK(r.irq.imr(FakeIntelGen6Irq::kPm) == ~kEvents);
  CHECK(r.fw.users(Domain::Render) == 0);
}

void test_boost() {
  Rig r(0x80000000u | 26);
  CHECK(r.ready());
  CHECK(r.rps.set_limits(kRpn, kRp0) == MemStatus::Ok);   // the user's maximum below the overclocked one
  CHECK(r.rps.add_boost() == MemStatus::Ok && r.rps.current() == 26 && r.rps.mode() == RpsMode::High);
  // A second waiter changes nothing; down events while boosting keep the frequency.
  CHECK(r.rps.add_boost() == MemStatus::Ok);
  CHECK(r.event(pm_irq::kDownThreshold) == MemStatus::Ok && r.rps.current() == 26 && r.rps.last_step() == 0);
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 26 && r.rps.last_step() == 0);
  CHECK(r.rps.remove_boost() == MemStatus::Ok && r.rps.current() == 26);
  CHECK(r.rps.remove_boost() == MemStatus::Ok && r.rps.current() == kRp0);   // back inside the user's limit
  CHECK(r.rps.remove_boost() == MemStatus::BadArgument);
  // Boost below the boost frequency from an event (case 1).
  CHECK(r.event(pm_irq::kDownTimeout) == MemStatus::Ok && r.rps.current() == kRp1);
  CHECK(r.rps.add_boost() == MemStatus::Ok && r.rps.current() == 26);
  CHECK(r.rps.remove_boost() == MemStatus::Ok);
}

void test_interactive_and_limits() {
  Rig r;
  CHECK(r.ready());
  CHECK(r.rps.set_interactive(true) == MemStatus::Ok && r.rps.mode() == RpsMode::High && r.peek(kUpEi) == 7825);
  CHECK(r.rps.current() == kRpn);
  CHECK(r.rps.set_interactive(false) == MemStatus::Ok && r.rps.mode() == RpsMode::Low && r.peek(kUpEi) == 12500);
  CHECK(r.rps.set_limits(5, 20) == MemStatus::BadArgument && r.rps.set_limits(8, 23) == MemStatus::BadArgument);
  CHECK(r.rps.set_limits(12, 10) == MemStatus::BadArgument);
  CHECK(r.rps.set_limits(8, 20) == MemStatus::Ok && r.rps.current() == 8);
  CHECK(r.peek(kLimits) == ((20u << 24) | (8u << 16)));
  CHECK(r.rps.request(7) == MemStatus::BadArgument && r.rps.request(21) == MemStatus::BadArgument);
  CHECK(r.rps.request(20) == MemStatus::Ok && r.rps.current() == 20 && r.rps.mode() == RpsMode::High);
  CHECK(r.event(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == 20);
}

void test_park() {
  Rig r;
  CHECK(r.ready());
  CHECK(r.rps.request(18) == MemStatus::Ok);
  r.gt.regs.clear_log();
  CHECK(r.rps.park() == MemStatus::Ok && r.rps.parked() && r.rps.current() == kRpn);
  const auto w = r.writes();
  // The events off first (PMIMR |=, PMIER &=~, PMIIR twice), then the minimum, then RP_CONTROL rewritten.
  CHECK(w.size() >= 6 && w[0].offset == kPmImr && w[0].value == 0xFFFFFFFFu && w[1].offset == kPmIer && w[1].value == 0);
  CHECK(w[2].offset == kPmIir && w[3].offset == kPmIir);
  CHECK(w.back().offset == kControl && w.back().value == 0xD92);
  CHECK(r.peek(kSwReq) == (kRpn << 25));
  // Events while parked are ignored.
  CHECK(r.rps.on_events(pm_irq::kUpThreshold) == MemStatus::Ok && r.rps.current() == kRpn);
  CHECK(r.rps.park() == MemStatus::Ok);
  CHECK(r.rps.unpark() == MemStatus::Ok && !r.rps.parked() && r.rps.current() == 18);
  CHECK(r.irq.ier(FakeIntelGen6Irq::kPm) == kEvents && r.irq.imr(FakeIntelGen6Irq::kPm) == ~kEvents);
  // Unparking after a low frequency goes to at least the efficient one.
  CHECK(r.rps.request(kRpn + 1) == MemStatus::Ok && r.rps.park() == MemStatus::Ok && r.rps.unpark() == MemStatus::Ok);
  CHECK(r.rps.current() == kRp1);
}

void test_disable() {
  Rig r;
  CHECK(r.ready() && r.rps.request(15) == MemStatus::Ok);
  r.gt.regs.clear_log();
  CHECK(r.rps.disable() == MemStatus::Ok && !r.rps.enabled());
  CHECK(same(r.writes(), {{kControl, 0}, {kPmintrmsk, 0xFFFFFFFBu}, {kPmImr, 0xFFFFFFFFu}, {kPmIer, 0}, {kPmIir, kEvents}, {kPmIir, kEvents}}));
  CHECK(r.rps.request(10) == MemStatus::NotReady && r.rps.park() == MemStatus::NotReady);
  CHECK(r.rps.on_events(pm_irq::kUpThreshold) == MemStatus::Ok);
  // Enable again starts over at the minimum, every register written.
  CHECK(r.rps.enable() == MemStatus::Ok && r.rps.current() == kRpn && r.peek(kControl) == 0xD92);
}

void test_actual() {
  Rig r;
  r.gt.regs.poke(kRpstat1, (15u << 8) | 0x80u | 0x3u);
  uint32_t ratio = 0;
  CHECK(r.rps.actual(&ratio) == MemStatus::Ok && ratio == 15);
  r.gt.regs.poke(kRpstat1, 0xFFFFFFFFu);
  CHECK(r.rps.actual(&ratio) == MemStatus::Dead);
}

void test_threads() {
  Rig r(0x80000000u | 26);
  CHECK(r.ready());
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      static constexpr uint32_t kSeq[] = {pm_irq::kUpThreshold, pm_irq::kDownThreshold, pm_irq::kDownTimeout, pm_irq::kUpThreshold, 0};
      for (int i = 0; i < 200; ++i) {
        if (r.rps.on_events(kSeq[(i + t) % 5]) != MemStatus::Ok) bad.fetch_add(1);
        if (t == 0 && (i % 10) == 0) {
          if (r.rps.add_boost() != MemStatus::Ok || r.rps.remove_boost() != MemStatus::Ok) bad.fetch_add(1);
        }
        if (t == 1 && (i % 25) == 0) {
          if (r.rps.park() != MemStatus::Ok || r.rps.unpark() != MemStatus::Ok) bad.fetch_add(1);
        }
        const uint32_t f = r.rps.current();
        if (f < kRpn || f > 26) bad.fetch_add(1);
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(bad.load() == 0);
  CHECK(r.peek(kSwReq) == (r.rps.current() << 25));
  CHECK(r.fw.users(Domain::Render) == 0);
}

}  // namespace

int main() {
  test_units_and_modes();
  test_mode_rules();
  test_capabilities();
  test_enable();
  test_steps();
  test_boost();
  test_interactive_and_limits();
  test_park();
  test_disable();
  test_actual();
  test_threads();
  if (g_failed) {
    printf("IntelGen6RpsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6RpsTest: all passed\n");
  return 0;
}
