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

// The eDP panel power sequencer (12.16.4) and the backlight PWM (12.16.5) against a register model of PP_STATUS/PP_CONTROL that runs
// the power-up and power-down sequences in (fake) time: instances per PCH, the delay merge and its encoding, VDD with its power-cycle
// wait and deferred release, panel on with the DPLS gating of versions 13-14, the T8/T9 waits, time-outs and a dead device; the PWM
// period per platform, the firmware's period kept, the minimum, levels, polarity, the invert quirk, the enable order, the utility pin.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPps.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Pps = IntelDisplaySklPps;
using Bl = IntelDisplaySklBacklight;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  return info;
}

// A sequencer: power on runs the power-up sequence for T1+T3 (programmed), power off the power-down one for T10 and then the
// power cycle (the PP_CONTROL/PP_DIVISOR field, less one, in 100 ms) with "cycle delay active".
struct FakePps {
  RegisterModel& r;
  FakeDriverTime& time;
  uint32_t base;
  bool spt;
  bool stuck = false;   // never finishes a sequence
  uint32_t generation = 0;
  FakePps(RegisterModel& model, FakeDriverTime& t, uint32_t instance, bool sunrise) : r(model), time(t), base(Pps::kBase + Pps::kStride * instance), spt(sunrise) {
    r.define(base + Pps::kStatus).read_only();
    r.define(base + Pps::kControl).on_write([this](uint64_t v) { control(uint32_t(v)); });
    r.define(base + Pps::kOnDelays);
    r.define(base + Pps::kOffDelays);
    r.define(base + Pps::kDivisor);
  }
  bool on = false;
  void control(uint32_t v) {
    const bool want = v & Pps::kPowerOn;
    if (want == on || stuck) {
      if (stuck && want != on) r.poke(base, uint64_t(want ? 1u : 2u) << 28);
      return;
    }
    on = want;
    const uint32_t gen = ++generation;
    if (want) {
      r.poke(base, (1u << 28) | 0x9u);
      const uint64_t t1_t3 = (r.peek(base + Pps::kOnDelays) >> 16) & 0x1FFF;
      time.at(t1_t3 * 100, [this, gen] {
        if (gen == generation) r.poke(base, Pps::kOn | Pps::kStateOnIdle | (1u << 30));
      });
    } else {
      r.poke(base, (2u << 28) | 0x1u);
      const uint64_t t10 = (r.peek(base + Pps::kOffDelays) >> 16) & 0x1FFF;
      const uint32_t field = spt ? uint32_t(r.peek(base + Pps::kDivisor)) & 0x1F : (uint32_t(r.peek(base + Pps::kControl)) >> 4) & 0x1F;
      const uint64_t cycle = field ? uint64_t(field - 1) * 100'000 : 0;
      time.at(t10 * 100, [this, gen, cycle] {
        if (gen != generation) return;
        r.poke(base, Pps::kCycleActive);
        time.at(cycle, [this, gen] {
          if (gen == generation) r.poke(base, 0);
        });
      });
    }
  }
};

void test_pps_tables() {
  CHECK(Pps::instance_count(info_of(Platform::Skylake, 9), PchType::Spt) == 1);
  CHECK(Pps::instance_count(info_of(Platform::CoffeeLake, 9), PchType::Cnp) == 1);
  CHECK(Pps::instance_count(info_of(Platform::Broxton, 9), PchType::None) == 2);
  CHECK(Pps::instance_count(info_of(Platform::TigerLake, 12), PchType::Tgp) == 2);
  CHECK(Pps::instance_count(info_of(Platform::Dg2, 13), PchType::Dg2) == 1);
  CHECK(Pps::instance_count(info_of(Platform::LunarLake, 20), PchType::Lnl) == 2);
  CHECK(Pps::instance_count(info_of(Platform::Skylake, 9), PchType::None) == 0);
  CHECK(Pps::cycle_field(5100) == 7 && Pps::cycle_field(13000) == 14 && Pps::cycle_field(0) == 1 && Pps::cycle_field(1) == 2);
  CHECK(Pps::cycle_field(5000) == 6 && Pps::cycle_field(400000) == 31);
  CHECK(pps_status_name(PpsStatus::Timeout)[0] != '?');
}

void test_pps_init() {
  {
    // Sunrise Point: firmware values merged with the VBT's (the larger wins), the cycle in PP_DIVISOR with the reference divider.
    RegisterModel r("pps", 0x200000);
    FakeDriverTime time;
    FakePps fake(r, time, 0, true);
    r.poke(0xC7208, (2000u << 16) | 500u);
    r.poke(0xC720C, (5000u << 16) | 400u);
    r.poke(0xC7210, (1199u << 8) | 6u);
    Pps pps(r, time, info_of(Platform::Skylake, 9), PchType::Spt, 0);
    PpsDelays vbt;
    vbt.t1_t3 = 2100;
    vbt.t9 = 600;
    vbt.t11_t12 = 5100;
    CHECK(pps.init(vbt, false, 24000) == PpsStatus::Ok);
    CHECK(pps.firmware_delays() == PpsDelays{2000, 500, 400, 5000, 5000});
    CHECK(pps.delays() == PpsDelays{2100, 500, 600, 5000, 5100});
    CHECK(r.peek(0xC7208) == ((2100u << 16) | 1u) && r.peek(0xC720C) == ((5000u << 16) | 1u));
    CHECK(r.peek(0xC7210) == ((1199u << 8) | 7u));
    CHECK(pps.power_cycle_us() == 600'000);
    Pps second(r, time, info_of(Platform::Skylake, 9), PchType::Spt, 1);
    CHECK(second.init(vbt, false, 24000) == PpsStatus::NoInstance);
  }
  {
    // Tiger Point, instance 1, nothing from firmware or VBT: the eDP limits, the cycle in PP_CONTROL [8:4], the second IO routed.
    RegisterModel r("pps", 0x200000);
    FakeDriverTime time;
    FakePps fake(r, time, 1, false);
    r.poke(0xC7304, 0x0000F000u | (3u << 4));   // other bits kept
    r.poke(0xC7304, 0x0000F000u);
    Pps pps(r, time, info_of(Platform::TigerLake, 12), PchType::Tgp, 1);
    CHECK(pps.init(PpsDelays{}, false, 19200) == PpsStatus::Ok);
    CHECK(pps.delays() == Pps::kSpecLimits);
    CHECK(r.peek(0xC2000) & Pps::kSecondPpsIo);
    CHECK(r.peek(0xC7304) == (0x0000F000u | (7u << 4)));
    CHECK(r.writes_to(0xC7310).empty());
    // The panel quirk: T11+T12 1300 ms whatever was there.
    Pps quirky(r, time, info_of(Platform::TigerLake, 12), PchType::Tgp, 1);
    PpsDelays vbt;
    vbt.t11_t12 = 5100;
    CHECK(quirky.init(vbt, true, 19200) == PpsStatus::Ok && quirky.delays().t11_t12 == 13000);
    CHECK(((r.peek(0xC7304) >> 4) & 0x1F) == 14);
    r.set_dead(true);
    CHECK(quirky.init(vbt, true, 19200) == PpsStatus::DeviceNotAnswering);
  }
}

void test_pps_sequences() {
  RegisterModel r("pps", 0x200000);
  FakeDriverTime time;
  FakePps fake(r, time, 0, false);
  Pps pps(r, time, info_of(Platform::AlderLakeP, 13), PchType::Adp, 0);
  PpsDelays vbt{2100, 500, 500, 5000, 5100};
  CHECK(pps.init(vbt, false, 19200) == PpsStatus::Ok);
  // VDD with the panel off: the whole power cycle (600 ms, the sequencer idle), force VDD, the power-up delay.
  uint64_t t0 = time.now_us();
  CHECK(pps.vdd_get() == PpsStatus::Ok);
  CHECK(time.now_us() - t0 >= 600'000 + 210'000);
  CHECK(pps.vdd_forced());
  t0 = time.now_us();
  CHECK(pps.vdd_get() == PpsStatus::Ok && time.now_us() == t0);   // nested: nothing to do
  pps.vdd_put();
  pps.vdd_put();
  uint64_t due = 0;
  pps.run_deferred(false, &due);
  CHECK(due == 5 * 600'000 && pps.vdd_forced());
  time.advance(due);
  pps.run_deferred(false, &due);
  CHECK(due == 0 && !pps.vdd_forced());
  // VDD dropped with the panel off: a new power cycle is due before VDD or power comes back.
  t0 = time.now_us();
  CHECK(pps.vdd_get() == PpsStatus::Ok && time.now_us() - t0 >= 600'000);
  pps.vdd_put();
  pps.run_deferred(true);
  CHECK(!pps.vdd_forced());

  // Panel on (version 13: the DPLS gate held off around it), backlight after T8, off after T9.
  r.clear_log();
  t0 = time.now_us();
  CHECK(pps.panel_on() == PpsStatus::Ok);
  CHECK(pps.panel_powered());
  const auto gate = r.writes_to(Pps::kSouthDspclkGateD);
  CHECK(gate.size() == 2 && (gate[0] & Pps::kDplsGateDisable) && !(gate[1] & Pps::kDplsGateDisable));
  CHECK((r.peek(0xC7204) & (Pps::kPowerOn | Pps::kReset)) == (Pps::kPowerOn | Pps::kReset));
  CHECK(time.now_us() - t0 >= 210'000);
  const uint64_t on_at = time.now_us();
  pps.backlight_on();
  CHECK(time.now_us() - on_at >= 50'000 && (r.peek(0xC7204) & Pps::kBacklightEnable));
  pps.backlight_off();
  const uint64_t off_at = time.now_us();
  CHECK(!(r.peek(0xC7204) & Pps::kBacklightEnable));
  CHECK(pps.panel_off() == PpsStatus::Ok);
  CHECK(time.now_us() - off_at >= 50'000 + 500'000);
  CHECK((r.peek(0xC7204) & (Pps::kPowerOn | Pps::kReset | Pps::kForceVdd | Pps::kBacklightEnable)) == 0);
  CHECK(!pps.panel_powered());
  // The next power-up waits out the cycle from the recorded power-off.
  t0 = time.now_us();
  CHECK(pps.panel_on() == PpsStatus::Ok && time.now_us() - t0 >= 600'000);
  CHECK(pps.panel_on() == PpsStatus::Ok);   // already on: nothing
  CHECK(pps.panel_off() == PpsStatus::Ok);

  // A sequencer that never finishes: Timeout after 5 s; a dead one.
  fake.stuck = true;
  t0 = time.now_us();
  CHECK(pps.panel_on() == PpsStatus::Timeout && time.now_us() - t0 >= Pps::kStatusTimeoutUs);
  r.set_dead(true);
  CHECK(pps.panel_on() == PpsStatus::DeviceNotAnswering);
  CHECK(pps.vdd_get() == PpsStatus::DeviceNotAnswering);
}

void test_pps_no_gate() {
  RegisterModel r("pps", 0x200000);
  FakeDriverTime time;
  FakePps fake(r, time, 0, false);
  Pps pps(r, time, info_of(Platform::TigerLake, 12), PchType::Tgp, 0);
  CHECK(pps.init(PpsDelays{}, false, 19200) == PpsStatus::Ok);
  CHECK(pps.panel_on() == PpsStatus::Ok);
  CHECK(r.writes_to(Pps::kSouthDspclkGateD).empty());
}

// ---------------------------------------------------------------------------------------------------------------- PWM

void test_backlight_tables() {
  CHECK(Bl::kind_of(info_of(Platform::Skylake, 9), PchType::Spt) == BacklightKind::SunrisePoint);
  CHECK(Bl::kind_of(info_of(Platform::GeminiLake, 10), PchType::None) == BacklightKind::Broxton);
  CHECK(Bl::kind_of(info_of(Platform::CoffeeLake, 9), PchType::Cnp) == BacklightKind::CannonPoint);
  CHECK(Bl::kind_of(info_of(Platform::Dg2, 13), PchType::Dg2) == BacklightKind::CannonPoint);
  CHECK(Bl::kind_of(info_of(Platform::Skylake, 9), PchType::None) == BacklightKind::None);
  CHECK(Bl::controller_count(info_of(Platform::Broxton, 9), PchType::None, false) == 2);
  CHECK(Bl::controller_count(info_of(Platform::TigerLake, 12), PchType::Tgp, false) == 1);
  CHECK(Bl::controller_count(info_of(Platform::TigerLake, 12), PchType::Tgp, true) == 2);
  CHECK(Bl::controller_count(info_of(Platform::MeteorLake, 14), PchType::Mtl, false) == 2);
  CHECK(Bl::controller_count(info_of(Platform::CoffeeLake, 9), PchType::Cnp, true) == 1);
  CHECK(Bl::controller_count(info_of(Platform::Dg1, 12), PchType::Dg1, false) == 1);
}

void test_backlight_spt() {
  RegisterModel r("bl", 0x200000);
  BacklightConfig config;
  config.pwm_hz = 200;
  config.min_brightness = 128;   // clamped to 64
  Bl bl(r, info_of(Platform::Skylake, 9), PchType::Spt, config, 24000);
  CHECK(bl.setup());
  CHECK(bl.maximum() == 7500 && bl.minimum() == 1882 && !bl.alternate_increment());
  CHECK(bl.duty_for(0, 100) == 1882 && bl.duty_for(100, 100) == 7500 && bl.duty_for(250, 100) == 7500 && bl.duty_for(50, 100) == 4691);
  bl.enable(0, 100, 100);
  auto ctl1 = r.writes_to(Bl::kSptCtl1);
  CHECK(ctl1.size() == 2 && ctl1[0] == 0 && ctl1[1] == Bl::kEnable);
  CHECK(r.peek(Bl::kSptCtl2) == ((7500u << 16) | 7500u));
  bl.set_level(0, 100);
  CHECK(bl.hardware_duty() == 1882);
  bl.disable();
  CHECK(bl.hardware_duty() == 0 && !(r.peek(Bl::kSptCtl1) & Bl::kEnable));
  // The alternate increment; the firmware's period kept; a frequency too low to fit.
  RegisterModel r2("bl", 0x200000);
  r2.poke(0xC2000, 1);
  Bl alt(r2, info_of(Platform::KabyLake, 9), PchType::Spt, config, 24000);
  CHECK(alt.setup() && alt.alternate_increment() && alt.maximum() == 938);
  r2.poke(Bl::kSptCtl2, 0x1000u << 16);
  r2.poke(Bl::kSptCtl1, Bl::kEnable | Bl::kPolarity);
  Bl fw(r2, info_of(Platform::KabyLake, 9), PchType::Spt, config, 24000);
  CHECK(fw.setup() && fw.maximum() == 0x1000 && fw.enabled_by_firmware());
  // Enabled by firmware: disabled first, then polarity alone, then polarity | enable.
  r2.clear_log();
  BacklightConfig low = config;
  low.active_low = true;
  Bl inv(r2, info_of(Platform::KabyLake, 9), PchType::Spt, low, 24000);
  CHECK(inv.setup());
  inv.enable(1, 10, 10);
  ctl1 = r2.writes_to(Bl::kSptCtl1);
  CHECK(ctl1.size() == 3 && ctl1[0] == Bl::kPolarity && ctl1[1] == Bl::kPolarity && ctl1[2] == (Bl::kPolarity | Bl::kEnable));
  r2.poke(Bl::kSptCtl2, 0);
  BacklightConfig slow = config;
  slow.pwm_hz = 1;
  Bl bad(r2, info_of(Platform::KabyLake, 9), PchType::Spt, slow, 24000);
  CHECK(!bad.setup());
}

void test_backlight_broxton() {
  RegisterModel r("bl", 0x200000);
  BacklightConfig config;
  config.controller = 1;
  config.active_low = true;
  config.invert_quirk = true;
  Bl bl(r, info_of(Platform::Broxton, 9), PchType::None, config, 0);
  CHECK(bl.setup());
  CHECK(bl.maximum() == 96000 && bl.minimum() == 0);   // 19.2 MHz / 200 Hz (the default)
  CHECK(bl.duty_for(25, 100) == 72000);                  // the quirk: maximum - level
  r.poke(Bl::kUtilPinCtl, Bl::kUtilPinEnable);
  bl.enable(2, 25, 100);
  const auto util = r.writes_to(Bl::kUtilPinCtl);
  CHECK(util.size() == 2 && util[0] == 0 && util[1] == (Bl::kUtilPinEnable | (2u << 29) | Bl::kUtilPinModePwm | Bl::kUtilPinPolarity));
  CHECK(r.peek(Bl::freq(1)) == 96000 && r.peek(Bl::duty(1)) == 72000);
  const auto ctl = r.writes_to(Bl::ctl(1));
  CHECK(ctl.size() == 2 && ctl[0] == Bl::kPolarity && ctl[1] == (Bl::kPolarity | Bl::kEnable));
  // The order: utility pin, period, duty, control.
  const auto all = r.writes();
  CHECK(all.size() == 6 && all[2].offset == Bl::freq(1) && all[3].offset == Bl::duty(1) && all[4].offset == Bl::ctl(1));
  bl.disable();
  CHECK(!(r.peek(Bl::kUtilPinCtl) & Bl::kUtilPinEnable) && !(r.peek(Bl::ctl(1)) & Bl::kEnable) && r.peek(Bl::duty(1)) == 0);
  // Controller 0 does not touch the utility pin.
  r.clear_log();
  BacklightConfig zero;
  Bl c0(r, info_of(Platform::GeminiLake, 10), PchType::None, zero, 0);
  CHECK(c0.setup());
  c0.enable(0, 1, 1);
  CHECK(r.writes_to(Bl::kUtilPinCtl).empty() && r.peek(Bl::duty(0)) == 96000);
  BacklightConfig two;
  two.controller = 2;
  Bl c2(r, info_of(Platform::GeminiLake, 10), PchType::None, two, 0);
  CHECK(!c2.setup());
}

void test_backlight_cnp() {
  RegisterModel r("bl", 0x200000);
  BacklightConfig config;
  config.pwm_hz = 1000;
  config.min_brightness = 10;
  Bl bl(r, info_of(Platform::TigerLake, 12), PchType::Tgp, config, 19200);
  CHECK(bl.setup() && bl.maximum() == 19200 && bl.minimum() == 753);
  // Controller 1 only with the second PPS IO.
  BacklightConfig one = config;
  one.controller = 1;
  Bl c1(r, info_of(Platform::TigerLake, 12), PchType::Tgp, one, 19200);
  CHECK(!c1.setup());
  r.poke(0xC2000, Bl::kSecondPpsIo);
  CHECK(c1.setup());
  c1.enable(0, 0, 255);
  CHECK(r.peek(Bl::freq(1)) == 19200 && r.peek(Bl::duty(1)) == 753 && r.peek(Bl::ctl(1)) == Bl::kEnable);
  // No raw clock: no period; no south display; a dead device.
  Bl noclock(r, info_of(Platform::TigerLake, 12), PchType::Tgp, config, 0);
  CHECK(!noclock.setup());
  Bl none(r, info_of(Platform::Skylake, 9), PchType::None, config, 19200);
  CHECK(!none.setup());
  r.set_dead(true);
  CHECK(!bl.setup());
}

}  // namespace

int main() {
  test_pps_tables();
  test_pps_init();
  test_pps_sequences();
  test_pps_no_gate();
  test_backlight_tables();
  test_backlight_spt();
  test_backlight_broxton();
  test_backlight_cnp();
  if (g_failed) {
    printf("IntelDisplaySklPanelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPanelTest: all passed\n");
  return 0;
}
