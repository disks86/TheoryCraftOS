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

// Ironlake power management of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 15.3 DRPS and 15.4 the energy monitor) on the register
// model: the exact enable sequence (steps 1 to 12, with the energy samples of step 11), the level/point mapping of the reference (a
// start point fmax + fmin - fstart), the 10 ms wait of step 9 running out, a start point refused by a busy MEMSWCTL (the level read back
// from MEMSTAT), the PCU event (acknowledge twice, the four averages, one level up or down, clamped to the software limits, kept only
// when MEMSWCTL took it), the software limits, disable, invalid MEMMODECTL fields, a dead device and the chips without DRPS; the energy
// monitor's programming (weights packed four per dword), the estimates against hand-worked numbers (chipset power, graphics dynamic and
// static power, the MCH temperature), the 10 ms rule, counters that go backwards, and several threads asking for estimates while PCU
// events are handled.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Drps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Energy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kG45 = 0x2E22, kIlkM = 0x0046, kIlkD = 0x0042;

// MEMMODECTL: fstart 5, fmax field 2 (fastest point), fmin field 11 (slowest point): levels 2 (slowest) to 11 (fastest).
constexpr uint32_t kModectl = (5u << 8) | (2u << 4) | 11u;
constexpr uint16_t cmd(uint8_t point) { return static_cast<uint16_t>(0x4000u | (uint32_t{point} << 8) | 0x80u); }

std::vector<RegisterModel::Write> writes_since(const RegisterModel& regs, size_t from = 0) {
  std::vector<RegisterModel::Write> out;
  const std::vector<RegisterModel::Write> all = regs.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (!(all[i].offset == 0x209C && all[i].value == 0)) out.push_back(all[i]);
  return out;
}
bool same(const std::vector<RegisterModel::Write>& a, const std::vector<RegisterModel::Write>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].offset != b[i].offset || a[i].value != b[i].value) return false;
  return true;
}
void dump(const std::vector<RegisterModel::Write>& w) {
  for (const auto& x : w) printf("  %#llx <- %#llx\n", (unsigned long long)x.offset, (unsigned long long)x.value);
}

// The MCHBAR registers with the widths of the 15.3 table, MEMSWCTL's start bit clearing itself (the change done), MEMINTRSTS
// write-one-to-clear.
void define_drps(IntelGen4Rig& rig, uint32_t modectl = kModectl) {
  RegisterModel& r = rig.regs;
  r.define(0x11001).width(1);
  r.define(0x11170).width(2).self_clearing(0x1000);
  r.define(0x11180).width(2);
  r.define(0x11184).width(2).write_one_to_clear();
  r.define(0x111CC).width(1);
  r.define(0x111F8).width(2);
  r.define(0x11214).width(2);
  r.define(0x12C10).width(2);
  r.define(0x12C20).width(2);
  r.poke(0x11190, modectl);
  r.poke(0x11110 + 4 * 5, 0x40u << 24);   // PXVFREQ(fstart): VID 0x40
  r.poke(0x11214, 0x10);                  // PMMISC: other bits kept
  r.poke(0x11001, 0x80);                  // TSC1
}

struct Ilk {
  explicit Ilk(uint16_t id = kIlkM, uint32_t modectl = kModectl) : rig(id), irq(rig.mmio, rig.row.group, rig.row.mobile) {
    define_drps(rig, modectl);
    rig.regs.define(0x44008).write_one_to_clear();
    rig.regs.define(0x44018).write_one_to_clear();
    (void)irq.reset();
    (void)irq.enable(0, nullptr);
  }
  IntelGen4Rig rig;
  IntelGen4Interrupts irq;
};

void test_mapping() {
  const DrpsRange r = decode_memmodectl(kModectl);
  CHECK(r.fmax == 2 && r.fmin == 11 && r.fstart == 5);
  CHECK(drps_point(r, 2) == 11 && drps_point(r, 11) == 2 && drps_point(r, 5) == 8);
  CHECK(drps_point(r, drps_point(r, 7)) == 7);
  CHECK(drps_change_command(8) == 0x4880);
  CHECK(drps_change_command(0xB) == 0x4B80);
}

void test_enable() {
  Ilk ilk;
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
  CHECK(drps.supported() && !drps.enabled());
  const size_t mark = ilk.rig.regs.writes().size();
  const uint64_t delays = ilk.rig.time.total_delay_us();
  bool timeout = true;
  CHECK(drps.enable(&timeout) == MemStatus::Ok && !timeout && drps.enabled());
  const auto w = writes_since(ilk.rig.regs, mark);
  CHECK(same(w, {{0x11214, 0x11}, {0x11001, 0x81}, {0x111B0, 100000}, {0x111B4, 100000}, {0x1119C, 90000}, {0x111A0, 80000},
                 {0x1117C, 1}, {0x11180, 0x90}, {0x111CC, 0x40}, {0x11190, kModectl | (1u << 14)}, {0x11170, cmd(8)},
                 {0x11170, cmd(8) | 0x1000u}, {0x44004, ~(1u << 25)}}));
  if (g_failed) dump(w);
  CHECK(ilk.rig.time.total_delay_us() - delays == 1000);   // MEMSWCTL idle at once, then the 1 ms of step 9
  CHECK(drps.level() == 5 && drps.slowest_limit() == 2 && drps.fastest_limit() == 11);
  CHECK(ilk.irq.pcu_event_unmasked());
  CHECK(ilk.rig.regs.violations().empty());
  for (const auto& v : ilk.rig.regs.violations()) printf("  %s\n", v.c_str());
  // Every access after the wake write (section 6), including the 8- and 16-bit ones.
  bool woken = false, all = true;
  for (const RegisterModel::Access& a : ilk.rig.regs.accesses()) {
    if (a.write && a.offset == 0x209C && a.value == 0) {
      woken = true;
      continue;
    }
    if (a.offset >= 0x11000 && a.offset < 0x12000) all &= woken;
    woken = false;
  }
  CHECK(all);
  // A second enable is a no-op.
  const size_t again = ilk.rig.regs.writes().size();
  CHECK(drps.enable() == MemStatus::Ok && ilk.rig.regs.writes().size() == again);
}

void test_enable_busy() {
  Ilk ilk;
  ilk.rig.regs.poke(0x11170, 0x1000);   // a change that never ends
  ilk.rig.regs.poke(0x111F8, 6u << 3);  // MEMSTAT: the clock runs at point 6
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
  const uint64_t t0 = ilk.rig.time.now_us();
  bool timeout = false;
  CHECK(drps.enable(&timeout) == MemStatus::Ok && timeout && drps.enabled());
  CHECK(ilk.rig.time.now_us() - t0 >= 11000);   // 10 ms of polling, then 1 ms
  CHECK(drps.refused_sets() == 1);
  CHECK(drps.level() == 2 + 11 - 6);              // the level of MEMSTAT's point
  CHECK(ilk.rig.regs.writes_to(0x11170).empty());   // nothing written to the busy MEMSWCTL
}

void test_enable_failures() {
  // fmax field above fmin field, and fstart outside: Invalid, nothing past step 5.
  for (uint32_t modectl : {(5u << 8) | (11u << 4) | 2u, (1u << 8) | (2u << 4) | 11u, (12u << 8) | (2u << 4) | 11u}) {
    Ilk ilk(kIlkM, modectl);
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Invalid && !drps.enabled());
    CHECK(ilk.rig.regs.writes_to(0x11180).empty() && ilk.rig.regs.writes_to(0x11190).empty() && ilk.rig.regs.writes_to(0x11170).empty());
    CHECK(!ilk.irq.pcu_event_unmasked());
  }
  // A single-point range (fmax = fmin = fstart) is valid.
  {
    Ilk ilk(kIlkM, (4u << 8) | (4u << 4) | 4u);
    ilk.rig.regs.poke(0x11110 + 16, 0x20u << 24);
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Ok && drps.level() == 4);
    CHECK(ilk.rig.regs.writes_to(0x11170).front() == cmd(4));
  }
  // Dead device.
  {
    Ilk ilk;
    ilk.rig.regs.set_dead(true);
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Dead && !drps.enabled());
  }
  // Dead after step 6 (PXVFREQ, MEMSWCTL).
  {
    Ilk ilk;
    ilk.rig.regs.poke(0x11110 + 4 * 5, 0xFFFFFFFFu);
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Dead && !drps.enabled());
  }
  // Step 12 fails (DEIMR answers all-ones after the unmask): software mode and the evaluation interrupts are put back, the event is
  // masked again, DRPS stays off.
  {
    Ilk ilk;
    ilk.rig.regs.poke(0x11180, 0x0002);   // MEMINTREN as the firmware left it
    ilk.rig.regs.define(0x44004).on_read([](uint64_t) { return uint64_t{0xFFFFFFFFu}; });
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Dead && !drps.enabled());
    CHECK(ilk.rig.regs.writes_to(0x11190).back() == kModectl);
    CHECK(ilk.rig.regs.writes_to(0x11180).back() == 0x0002);
    CHECK(ilk.rig.regs.peek(0x11190) == kModectl);
    CHECK(!ilk.irq.pcu_event_unmasked());
  }
  // MEMSWCTL dead during step 9: the same roll-back.
  {
    Ilk ilk;
    ilk.rig.regs.define(0x11170).width(2).on_read([](uint64_t) { return uint64_t{0xFFFF}; });
    IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
    CHECK(drps.enable() == MemStatus::Dead && !drps.enabled());
    CHECK(ilk.rig.regs.peek(0x11190) == kModectl && ilk.rig.regs.peek(0x11180) == 0);
  }
  // Chips without DRPS.
  for (uint16_t id : {kIlkD, kG45, kG965}) {
    IntelGen4Rig rig(id);
    IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
    IntelGen4Drps drps(rig.mmio, irq, nullptr, rig.row.group, rig.row.mobile);
    CHECK(!drps.supported());
    CHECK(drps.enable() == MemStatus::Unsupported);
    CHECK(drps.disable() == MemStatus::Ok);
    CHECK(drps.set_limits(0, 0) == MemStatus::Unsupported);
    CHECK(rig.regs.write_count() == 0);
  }
}

void busy(IntelGen4Rig& rig, uint32_t up, uint32_t down) {
  rig.regs.poke(0x113B8, up);
  rig.regs.poke(0x113BC, down);
  rig.regs.poke(0x11184, 0x10);
}

void test_events() {
  Ilk ilk;
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
  DrpsEvent e;
  // Not enabled: acknowledged only.
  ilk.rig.regs.poke(0x11184, 0x10);
  size_t mark = ilk.rig.regs.writes().size();
  CHECK(drps.handle_event(&e) == MemStatus::NotReady);
  CHECK(same(writes_since(ilk.rig.regs, mark), {{0x11184, 0x10}, {0x11184, 0x10}}));
  CHECK(ilk.rig.regs.peek(0x11184) == 0);
  CHECK(drps.enable() == MemStatus::Ok && drps.level() == 5);
  // Busy above 90%: one level faster (point 7).
  busy(ilk.rig, 95000, 85000);
  mark = ilk.rig.regs.writes().size();
  CHECK(drps.handle_event(&e) == MemStatus::Ok);
  CHECK(e.busy_up == 95000 && e.busy_down == 85000 && e.max_threshold == 90000 && e.min_threshold == 80000);
  CHECK(e.changed && e.accepted && e.from_level == 5 && e.to_level == 6 && drps.level() == 6);
  auto w = writes_since(ilk.rig.regs, mark);
  CHECK(same(w, {{0x11184, 0x10}, {0x11184, 0x10}, {0x11170, cmd(7)}, {0x11170, cmd(7) | 0x1000u}}));
  if (g_failed) dump(w);
  // Busy below 80% in the down window: one level slower.
  busy(ilk.rig, 50000, 70000);
  CHECK(drps.handle_event(&e) == MemStatus::Ok && e.changed && e.accepted && drps.level() == 5);
  // Between the thresholds: nothing written to MEMSWCTL.
  busy(ilk.rig, 85000, 85000);
  mark = ilk.rig.regs.writes().size();
  CHECK(drps.handle_event(&e) == MemStatus::Ok && !e.changed && drps.level() == 5);
  CHECK(writes_since(ilk.rig.regs, mark).size() == 2);
  // Up wins over down when both hold.
  busy(ilk.rig, 95000, 10000);
  CHECK(drps.handle_event(&e) == MemStatus::Ok && e.to_level == 6);
  // MEMSWCTL busy: asked for, refused, the level stays. (The read first lets the model finish the last change.)
  (void)ilk.rig.regs.read(0x11170, 2);
  ilk.rig.regs.poke(0x11170, 0x1000);
  busy(ilk.rig, 95000, 85000);
  CHECK(drps.handle_event(&e) == MemStatus::Ok && e.changed && !e.accepted && drps.level() == 6);
  CHECK(drps.refused_sets() == 1);
  ilk.rig.regs.poke(0x11170, 0);
  // Software limits: the level is moved inside, and the steps stop at them.
  CHECK(drps.set_limits(7, 9) == MemStatus::Ok && drps.level() == 7);
  CHECK(ilk.rig.regs.writes_to(0x11170).back() == (cmd(2 + 11 - 7) | 0x1000u));
  for (int i = 0; i < 4; ++i) {
    busy(ilk.rig, 95000, 85000);
    CHECK(drps.handle_event(&e) == MemStatus::Ok);
  }
  CHECK(drps.level() == 9 && !e.changed);
  for (int i = 0; i < 4; ++i) {
    busy(ilk.rig, 0, 0);
    CHECK(drps.handle_event(&e) == MemStatus::Ok);
  }
  CHECK(drps.level() == 7 && !e.changed);
  CHECK(drps.set_limits(9, 7) == MemStatus::BadArgument);
  CHECK(drps.set_limits(1, 9) == MemStatus::BadArgument);
  CHECK(drps.set_limits(2, 12) == MemStatus::BadArgument);
  bool accepted = false;
  CHECK(drps.set_level(10, &accepted) == MemStatus::BadArgument && !accepted);
  CHECK(drps.set_level(8, &accepted) == MemStatus::Ok && accepted && drps.level() == 8);
  CHECK(drps.set_limits(2, 11) == MemStatus::Ok);
  // Full range at the fastest end and the slowest end.
  CHECK(drps.set_level(11, &accepted) == MemStatus::Ok && accepted);
  busy(ilk.rig, 95000, 85000);
  CHECK(drps.handle_event(&e) == MemStatus::Ok && !e.changed && drps.level() == 11);
  CHECK(drps.set_level(2, &accepted) == MemStatus::Ok && accepted);
  busy(ilk.rig, 0, 0);
  CHECK(drps.handle_event(&e) == MemStatus::Ok && !e.changed && drps.level() == 2);
  CHECK(ilk.rig.regs.violations().empty());
  // Dead: the acknowledge read answers all-ones.
  ilk.rig.regs.set_dead(true);
  CHECK(drps.handle_event(&e) == MemStatus::Dead);
}

void test_disable() {
  Ilk ilk;
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, nullptr, ilk.rig.row.group, ilk.rig.row.mobile);
  CHECK(drps.disable() == MemStatus::Ok && ilk.rig.regs.write_count() > 0);   // (not enabled: nothing)
  CHECK(drps.enable() == MemStatus::Ok);
  const size_t mark = ilk.rig.regs.writes().size();
  const uint64_t delays = ilk.rig.time.total_delay_us();
  CHECK(drps.disable() == MemStatus::Ok && !drps.enabled());
  const auto w = writes_since(ilk.rig.regs, mark);
  // DE bit 25 masked; MEMSWCTL kept (the start command with its start bit cleared by the hardware); MEMINTREN bit 4 cleared; MEMINTRSTS
  // bit 4; the slowest point (11); 1 ms; the kept value with the start bit; 1 ms.
  CHECK(same(w, {{0x44004, 0xFFFFFFFFu}, {0x11180, 0x80}, {0x11184, 0x10}, {0x11170, cmd(11)}, {0x11170, cmd(11) | 0x1000u},
                 {0x11170, cmd(8) | 0x1000u}}));
  if (g_failed) dump(w);
  CHECK(ilk.rig.time.total_delay_us() - delays == 2000);
  CHECK(drps.level() == 2 && !ilk.irq.pcu_event_unmasked());
  const size_t again = ilk.rig.regs.writes().size();
  CHECK(drps.disable() == MemStatus::Ok && ilk.rig.regs.writes().size() == again);
  bool accepted = true;
  CHECK(drps.set_level(5, &accepted) == MemStatus::NotReady && !accepted);
  CHECK(drps.set_limits(2, 11) == MemStatus::NotReady);
  // Enabled again from step 1 (resume), limits kept when they still fit.
  CHECK(drps.enable() == MemStatus::Ok && drps.level() == 5);
  CHECK(drps.set_limits(3, 6) == MemStatus::Ok);
  CHECK(drps.disable() == MemStatus::Ok);
  CHECK(drps.enable() == MemStatus::Ok && drps.slowest_limit() == 3 && drps.fastest_limit() == 6 && drps.level() == 5);
  // Limits that no longer fit a new range fall back to the whole range.
  CHECK(drps.disable() == MemStatus::Ok);
  ilk.rig.regs.poke(0x11190, (5u << 8) | (4u << 4) | 5u);
  CHECK(drps.enable() == MemStatus::Ok && drps.slowest_limit() == 4 && drps.fastest_limit() == 5);
}

// ---------------------------------------------------------------- energy monitor (15.4)

constexpr uint32_t pxv(uint32_t vid, uint32_t divider, uint32_t post, uint32_t pre) {
  return (vid << 24) | (divider << 16) | (post << 12) | pre;
}

void test_energy_formulas() {
  CHECK(pxvfreq_khz(pxv(0, 20, 0, 1)) == 2666660);
  CHECK(pxvfreq_khz(pxv(0, 6, 1, 1)) == 399999);
  CHECK(pxvfreq_khz(pxv(0, 6, 0, 0)) == 0);   // no pre divider
  CHECK(pxvfreq_vid(pxv(0x7F, 0, 0, 0)) == 0x7F && pxvfreq_vid(0xFFFFFFFFu) == 0x7F);
  // 100 * 100 * 2666 * 255 / 14516100 = 468: clamped; 40 * 40 * 399 * 255 / 14516100 = 11.
  CHECK(energy_point_weight(0, pxv(100, 20, 0, 1)) == 0xFF);
  CHECK(energy_point_weight(3, pxv(40, 6, 1, 1)) == 11);
  CHECK(energy_point_weight(14, pxv(40, 6, 1, 1)) == 0 && energy_point_weight(15, pxv(100, 20, 0, 1)) == 0);
  CHECK(energy_point_weight(0, pxv(40, 6, 1, 0)) == 0);
  CHECK(csi_bus_khz(0x010) == 4267000 && csi_bus_khz(0xFC10) == 4267000 && csi_bus_khz(0x00C) == 3200000 && csi_bus_khz(0x011) == 0);
  CHECK(ddr_khz(0x10) == 1066667 && ddr_khz(0x0C) == 800000 && ddr_khz(0x18) == 1600000 && ddr_khz(0x11) == 0);
  ChipsetCoefficients k = chipset_coefficients(4267000, 1066667);
  CHECK(k.c_m == 1 && k.t == 1067 && k.m == 294 && k.c == 24460);
  k = chipset_coefficients(3200000, 800000);
  CHECK(k.c_m == 0 && k.t == 800 && k.m == 231 && k.c == 23784);
  k = chipset_coefficients(4800000, 1333333);
  CHECK(k.c_m == 1 && k.t == 1333 && k.m == 301 && k.c == 28664);
  k = chipset_coefficients(3733000, 1066667);
  CHECK(k.c_m == 1 && k.m == 294);
  k = chipset_coefficients(6400000, 1333333);   // no row for c_m 2
  CHECK(k.c_m == 2 && k.m == 0 && k.c == 0);
  k = chipset_coefficients(3200000, 1600000);   // no row for 1600
  CHECK(k.c_m == 0 && k.t == 1600 && k.m == 0 && k.c == 0);
  k = chipset_coefficients(0, 0);
  CHECK(k.c_m == 0 && k.m == 0);
  // ((294 * 100000 / 100) + 24460) / 10.
  CHECK(chipset_power_formula(chipset_coefficients(4267000, 1066667), 100000, 100) == 31846);
  CHECK(graphics_dynamic_formula(50000, 100) == 59050);
  CHECK(mch_temperature_formula((127u << 8) | 10u, 60) == 50);
  CHECK(mch_temperature_formula((100u << 8) | 30u, 20) == -15);   // 100 * 20 / 127 = 15, minus 30
  CHECK(vid_to_voltage_code(0, false) == 0 && vid_to_voltage_code(0, true) == 0);
  CHECK(vid_to_voltage_code(8, false) == 4125 && vid_to_voltage_code(30, false) == 4125 && vid_to_voltage_code(7, false) == 1125);
  CHECK(vid_to_voltage_code(10, true) == 3000 && vid_to_voltage_code(40, false) == 5250 && vid_to_voltage_code(5, true) == 0);
  CHECK(vid_to_voltage_code(31, false) == 4125);
  // corr = 60 * 964 + 29317 = 87157; 87157 * 150142 * 3000 / 10000 - 78642 = 3925699246; corr2 = 39256 * 100; 3925600 * 3000 / 10000
  // / 100 = 11776.
  CHECK(graphics_static_formula(3000, 60, 100) == 11776);
  CHECK(graphics_static_formula(5250, 90, 200) == 287485);   // the t > 80 branch
  CHECK(graphics_static_formula(875, 20, 50) == 40);         // the t < 50 branch
  CHECK(graphics_static_formula(0, 40, 100) == 0);           // a negative corr: 0
  CHECK(graphics_static_formula(3000, 50, 0) == 0);
}

void define_energy(IntelGen4Rig& rig) {
  define_drps(rig);
  RegisterModel& r = rig.regs;
  r.poke(0x11600, 0x2);                            // ECR as firmware left it
  r.poke(0x11110 + 4 * 0, pxv(100, 20, 0, 1));     // weight 0xFF
  r.poke(0x11110 + 4 * 3, pxv(40, 6, 1, 1));       // weight 11
  r.poke(0x11110 + 4 * 14, pxv(100, 20, 0, 1));    // weight 0 (point 14)
  r.poke(0x116C0, 0xAB64);                         // LCFUSE02: factor 0x64 = 100
  r.poke(0x12C10, 0x010);                          // 4267 MHz
  r.poke(0x12C20, 0x10);                           // 1066 MHz
  r.poke(0x11020, (127u << 8) | 10u);              // TSFS
  r.define(0x11006).width(1);
  r.poke(0x11006, 60);                             // TR1: 50 degrees
}

void test_energy_init() {
  IntelGen4Rig rig(kIlkM);
  define_energy(rig);
  IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
  uint64_t mw = 1;
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::NotReady && mw == 0);
  CHECK(energy.initialize() == MemStatus::Ok && energy.initialized());
  const auto w = writes_since(rig.regs);
  std::vector<RegisterModel::Write> want = {{0x11600, 0},          {0x1124C, 0x15040D00}, {0x11250, 0x007F0000},
                                            {0x11254, 0x1E220004}, {0x11258, 0x04000004}};
  for (uint32_t i = 0; i < 5; ++i) want.push_back({0x1125C + 4 * i, 0});
  for (uint32_t i = 0; i < 3; ++i) want.push_back({0x11270 + 4 * i, 0});
  want.push_back({0x11664, 0xFF00000Bu});   // points 0..3: 0xFF, 0, 0, 11
  want.push_back({0x11668, 0});
  want.push_back({0x1166C, 0});
  want.push_back({0x11670, 0});             // points 12..15 (14 and 15 weigh 0)
  want.push_back({0x11608, 0});
  want.push_back({0x1160C, 0});
  constexpr uint32_t kEg[8] = {0x00007F00u, 0x0000000Eu, 0x000E0000u, 0x68000300u, 0x42000000u, 0x00140031u, 0u, 0u};
  for (uint32_t i = 0; i < 8; ++i) want.push_back({0x11610 + 4 * i, kEg[i]});
  for (uint32_t i = 0; i < 8; ++i) want.push_back({0x11680 + 8 * i, 0});
  want.push_back({0x11600, 0x80000019u});   // ECR read back 0 (step 1 cleared it), then ORed
  CHECK(same(w, want));
  if (g_failed) dump(w);
  CHECK(energy.fuse() == 100 && energy.weight(0) == 0xFF && energy.weight(3) == 11 && energy.weight(14) == 0 && energy.weight(16) == 0);
  const ChipsetCoefficients k = energy.coefficients();
  CHECK(k.m == 294 && k.c == 24460);
  CHECK(rig.regs.violations().empty());
  for (const auto& v : rig.regs.violations()) printf("  %s\n", v.c_str());
}

void test_energy_estimates() {
  IntelGen4Rig rig(kIlkM);
  define_energy(rig);
  rig.regs.poke(0x112E4, 1000);   // DMIEC
  rig.regs.poke(0x112E8, 2000);   // DDREC
  rig.regs.poke(0x112E0, 3000);   // CSIEC
  rig.regs.poke(0x112F4, 7000);   // GFXEC
  IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
  CHECK(energy.initialize() == MemStatus::Ok);
  // 100 ms later the sum grew by 100000 and GFXEC by 50000.
  rig.time.advance(100'000);
  rig.regs.poke(0x112E4, 1000 + 40000);
  rig.regs.poke(0x112E8, 2000 + 30000);
  rig.regs.poke(0x112E0, 3000 + 30000);
  rig.regs.poke(0x112F4, 7000 + 50000);
  uint64_t mw = 0;
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::Ok && mw == 31846);
  CHECK(energy.graphics_dynamic_mw(&mw) == MemStatus::Ok && mw == 59050);
  // Within 10 ms: the previous values, the counters not read.
  rig.time.advance(10'000);
  rig.regs.poke(0x112E4, 0xFFFF);
  const uint64_t reads = rig.regs.read_count(0x112E4);
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::Ok && mw == 31846 && rig.regs.read_count(0x112E4) == reads);
  // A counter that went backwards (wrapped at an unknown width): the previous value, the sample is the new baseline.
  rig.time.advance(20'000);
  rig.regs.poke(0x112E4, 10);
  rig.regs.poke(0x112E8, 10);
  rig.regs.poke(0x112E0, 10);
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::Ok && mw == 31846);
  rig.time.advance(50'000);
  rig.regs.poke(0x112E4, 10 + 50000);   // 50000 in 50 ms: ((294 * 1000) + 24460) / 10 = 31846
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::Ok && mw == 31846);
  rig.regs.poke(0x112F4, 100);
  CHECK(energy.graphics_dynamic_mw(&mw) == MemStatus::Ok && mw == 59050);   // backwards: previous, re-baselined
  rig.time.advance(20'000);
  rig.regs.poke(0x112F4, 100 + 2000);   // 2000 * 1181 / 200 = 11810
  CHECK(energy.graphics_dynamic_mw(&mw) == MemStatus::Ok && mw == 11810);
  // Temperature and static power: MEMSTAT point 3 has VID 40 (5250, mobile 4125), 50 degrees: corr = 50 * 964 + 29317 = 77517.
  int32_t t = 0;
  CHECK(energy.mch_temperature(&t) == MemStatus::Ok && t == 50);
  rig.regs.poke(0x111F8, 3u << 3);
  const uint64_t expected_static = graphics_static_formula(4125, 50, 100);
  CHECK(expected_static > 0);
  CHECK(energy.graphics_static_mw(&mw) == MemStatus::Ok && mw == expected_static);
  rig.time.advance(20'000);
  rig.regs.poke(0x112F4, 2100 + 1000);   // 1000 * 1181 / 200 = 5905
  CHECK(energy.graphics_power_mw(&mw) == MemStatus::Ok && mw == 5905 + expected_static);
  // MEMSTAT naming a point PXVFREQ does not have (bits 7:3 hold up to 31).
  rig.regs.poke(0x111F8, 20u << 3);
  CHECK(energy.graphics_static_mw(&mw) == MemStatus::Invalid && mw == 0);
  rig.regs.set_dead(true);
  CHECK(energy.mch_temperature(&t) == MemStatus::Dead);
  CHECK(energy.graphics_static_mw(&mw) == MemStatus::Dead);
  rig.time.advance(20'000);
  CHECK(energy.chipset_power_mw(&mw) == MemStatus::Dead);
}

void test_energy_failures() {
  for (uint16_t id : {kG45, kG965}) {
    IntelGen4Rig rig(id);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Unsupported && energy.take_samples() == MemStatus::Unsupported);
    CHECK(rig.regs.write_count() == 0);
  }
  {
    IntelGen4Rig rig(kIlkD);   // Ironlake desktop has the monitor; no mobile voltage offset
    define_energy(rig);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Ok);
    rig.regs.poke(0x111F8, 3u << 3);
    uint64_t mw = 0;
    CHECK(energy.graphics_static_mw(&mw) == MemStatus::Ok && mw == graphics_static_formula(5250, 50, 100));
  }
  {
    IntelGen4Rig rig(kIlkM);
    define_energy(rig);
    rig.regs.set_dead(true);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Dead && !energy.initialized());
  }
  {
    IntelGen4Rig rig(kIlkM);
    define_energy(rig);
    rig.regs.poke(0x11110 + 4 * 9, 0xFFFFFFFFu);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Dead && !energy.initialized());
  }
  // A failure after step 7 switches the monitor off again: LCFUSE02, then CSIPLL0 and DDRMPLL1 not answering.
  {
    IntelGen4Rig rig(kIlkM);
    define_energy(rig);
    rig.regs.poke(0x116C0, 0xFFFFFFFFu);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Dead && !energy.initialized());
    CHECK(rig.regs.peek(0x11600) == 0);
  }
  {
    IntelGen4Rig rig(kIlkM);
    define_energy(rig);
    rig.regs.poke(0x12C10, 0xFFFF);
    rig.regs.poke(0x12C20, 0xFFFF);
    IntelGen4Energy energy(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(energy.initialize() == MemStatus::Dead && !energy.initialized());
    CHECK(rig.regs.peek(0x11600) == 0);
  }
}

void test_drps_takes_energy_samples() {
  Ilk ilk;
  define_energy(ilk.rig);
  IntelGen4Energy energy(ilk.rig.mmio, ilk.rig.row.group, ilk.rig.row.mobile);
  CHECK(energy.initialize() == MemStatus::Ok);
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, &energy, ilk.rig.row.group, ilk.rig.row.mobile);
  ilk.rig.regs.clear_log();
  CHECK(drps.enable() == MemStatus::Ok);
  // Step 11 between the start point (step 10) and DEIMR (step 12).
  int64_t start = -1, sample = -1, deimr = -1, i = 0;
  for (const RegisterModel::Access& a : ilk.rig.regs.accesses()) {
    if (a.write && a.offset == 0x11170 && (a.value & 0x1000)) start = i;
    if (!a.write && a.offset == 0x112F4 && sample < 0) sample = i;
    if (a.write && a.offset == 0x44004) deimr = i;
    ++i;
  }
  CHECK(start >= 0 && sample > start && deimr > sample);
}

void test_threads() {
  Ilk ilk;
  define_energy(ilk.rig);
  IntelGen4Energy energy(ilk.rig.mmio, ilk.rig.row.group, ilk.rig.row.mobile);
  CHECK(energy.initialize() == MemStatus::Ok);
  IntelGen4Drps drps(ilk.rig.mmio, ilk.irq, &energy, ilk.rig.row.group, ilk.rig.row.mobile);
  CHECK(drps.enable() == MemStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread events([&] {
    uint32_t n = 0;
    while (!stop) {
      ilk.rig.regs.poke(0x113B8, (n & 1) ? 95000 : 0);
      ilk.rig.regs.poke(0x113BC, (n & 1) ? 95000 : 0);
      DrpsEvent e;
      if (drps.handle_event(&e) != MemStatus::Ok) ++errors;
      const uint8_t level = drps.level();
      if (level < 2 || level > 11) ++errors;   // (the limits move meanwhile: only the range is fixed)
      ++n;
    }
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t)
    readers.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        uint64_t mw = 0;
        int32_t c = 0;
        ilk.rig.time.advance(11'000);
        if (energy.chipset_power_mw(&mw) != MemStatus::Ok || energy.graphics_power_mw(&mw) != MemStatus::Ok ||
            energy.mch_temperature(&c) != MemStatus::Ok)
          ++errors;
        if (t == 0 && (i % 50) == 0) {
          if (drps.set_limits(3, 9) != MemStatus::Ok) ++errors;
          if (drps.set_limits(2, 11) != MemStatus::Ok) ++errors;
        }
      }
    });
  for (auto& r : readers) r.join();
  stop = true;
  events.join();
  CHECK(errors == 0);
  CHECK(drps.disable() == MemStatus::Ok && !drps.enabled());
}

}  // namespace

int main() {
  test_mapping();
  test_enable();
  test_enable_busy();
  test_enable_failures();
  test_events();
  test_disable();
  test_energy_formulas();
  test_energy_init();
  test_energy_estimates();
  test_energy_failures();
  test_drps_takes_energy_samples();
  test_threads();
  if (g_failed) {
    printf("IntelGen4PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4PowerTest: all passed\n");
  return 0;
}
