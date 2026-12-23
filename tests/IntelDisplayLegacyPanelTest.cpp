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

// The panel power sequencer (DisplayLegacy.md section 12.16) and the backlight PWM (12.17) against a register model whose PP_STATUS
// follows PP_CONTROL: delay encodings and the eDP choice, the unlock key, the Ironlake reset ordering, the waits between the steps
// (T1+T3, T8, T9, T11+T12), timeouts, the LVDS firmware values; the PWM clocks and periods of every platform group, each enable order,
// polarity, combination mode through LBPC, and the disable order.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyPci.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

// PP_STATUS follows PP_CONTROL: on and idle once POWER_ON is set, off and idle once it is clear (unless `stuck`).
static void model_pps(Rig& rig, uint64_t base, const bool* stuck = nullptr) {
  rig.mmio.define(base + 4).on_write([&rig, base, stuck](uint64_t v) {
    if (stuck && *stuck) return;
    rig.mmio.poke(base, (v & 1u) ? 0x80000008u : 0u);
  });
}

static void test_pps_encoding() {
  const PpsDelays edp = kEdpSpecDelays;
  const PpsRegisters r = *encode_pps(Platform::IvyBridge, PpsPort::DpA, edp, 125000);
  CHECK(r.on_delays == 0x483401F4 && r.off_delays == 0x138801F4 && r.divisor == 0x186907);
  const PpsDelays back = decode_pps_delays(r.on_delays, r.off_delays, r.divisor);
  CHECK(back.power_up == 2100 && back.backlight_on == 500 && back.power_down == 5000 && back.backlight_off == 500 && back.power_cycle == 6000);
  CHECK(decode_pps_delays(0, 0, 0).power_cycle == 0);
  CHECK(encode_pps(Platform::IvyBridge, PpsPort::Lvds, edp, 125000)->on_delays >> 30 == 0);
  CHECK(encode_pps(Platform::IvyBridge, PpsPort::DpC, edp, 125000)->on_delays >> 30 == 2);
  CHECK(encode_pps(Platform::Haswell, PpsPort::DpD, edp, 24000)->on_delays >> 30 == 3);
  CHECK(encode_pps(Platform::Haswell, PpsPort::DpD, edp, 24000)->divisor == ((1199u << 8) | 7u));
  CHECK(!encode_pps(Platform::IvyBridge, PpsPort::DpB, edp, 125000));
  CHECK(encode_pps(Platform::Valleyview, PpsPort::DpB, edp, 200000)->on_delays >> 30 == 1);
  CHECK(encode_pps(Platform::Cherryview, PpsPort::DpC, edp, 200000)->on_delays >> 30 == 2);
  CHECK(!encode_pps(Platform::Valleyview, PpsPort::DpA, edp, 200000) && !encode_pps(Platform::Cherryview, PpsPort::Lvds, edp, 200000));
  CHECK(encode_pps(Platform::GM45, PpsPort::Lvds, kLegacyLvdsDelays, 200000)->on_delays == 0x019007D0);
  CHECK(!encode_pps(Platform::GM45, PpsPort::DpA, edp, 200000));
  PpsDelays big = edp;
  big.power_up = 0x2000;
  CHECK(!encode_pps(Platform::IvyBridge, PpsPort::DpA, big, 125000));
  big = edp;
  big.power_cycle = 40000;   // 4 s: field 41 above 31
  CHECK(!encode_pps(Platform::IvyBridge, PpsPort::DpA, big, 125000));
  CHECK(!encode_pps(Platform::IvyBridge, PpsPort::DpA, edp, 999));
  // eDP choice: the larger value, the specification limit where both are 0.
  const PpsDelays vbt{3000, 0, 100, 0, 0};
  const PpsDelays regs{2000, 700, 0, 0, 1000};
  const PpsDelays chosen = choose_edp_delays(vbt, regs);
  CHECK(chosen.power_up == 3000 && chosen.backlight_on == 700 && chosen.backlight_off == 100 && chosen.power_down == 5000 && chosen.power_cycle == 1000);
}

static void test_pps_sequences() {
  {  // Ivy Bridge eDP: program, VDD on (T1+T3 wait), VDD off, power on after T11+T12 since VDD went off, backlight after T8.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
    model_pps(rig, 0xC7200);
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.program(PpsPort::DpA, kEdpSpecDelays, 125000) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC7208, 0x483401F4}, {0xC720C, 0x138801F4}, {0xC7210, 0x186907}}));
    CHECK(pps.read_delays().power_up == 2100);
    rig.mmio.clear_log();
    pps.vdd_enable();
    CHECK(pps.vdd_on() && !pps.panel_on() && rig.time.total_delay_us() == 210000);
    pps.vdd_enable();   // already on: nothing
    CHECK(rig.mmio.writes_to(0xC7204).size() == 1 && rig.mmio.writes_to(0xC7204)[0] == 0xABCD0008);
    pps.vdd_disable();
    const uint64_t off_at = rig.time.now_us();
    rig.time.advance(100000);
    CHECK(pps.power_on() == DisplayStatus::Ok && pps.panel_on());
    CHECK(rig.time.now_us() >= off_at + 510000);   // T11+T12 counted from the VDD off
    CHECK(rig.mmio.writes_to(0xC7204).back() == 0xABCD0003);
    const uint64_t on_at = rig.time.now_us();
    pps.backlight_enable();
    CHECK(rig.time.now_us() >= on_at + 50000 && rig.mmio.peek(0xC7204) == 0xABCD0007);
    pps.backlight_disable();
    const uint64_t bl_off = rig.time.now_us();
    CHECK(pps.power_off() == DisplayStatus::Ok && rig.time.now_us() >= bl_off + 50000);
    CHECK(rig.mmio.writes_to(0xC7204).back() == 0xABCD0000 && !pps.panel_on());
  }
  {  // Ironlake: PANEL_POWER_RESET cleared around the power-on.
    Rig rig(Platform::Ironlake, Pch::IbexPeak, true);
    model_pps(rig, 0xC7200);
    rig.mmio.poke(0xC7204, 0x2);
    IntelDisplayLegacyPps pps(rig.io, 0);
    pps.use_delays(kEdpSpecDelays);
    CHECK(pps.power_on() == DisplayStatus::Ok);
    const std::vector<uint64_t> w = rig.mmio.writes_to(0xC7204);
    CHECK(w.size() == 3 && w[0] == 0xABCD0000 && w[1] == 0xABCD0001 && w[2] == 0xABCD0003);
  }
  {  // Haswell: no unlock key.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    model_pps(rig, 0xC7200);
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.power_on() == DisplayStatus::Ok && rig.mmio.writes_to(0xC7204).back() == 3);
  }
  {  // The panel never reports on: Timeout after 5 s polled every 10 ms, the request withdrawn.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.power_on() == DisplayStatus::Timeout && rig.time.now_us() >= IntelDisplayLegacyPps::kPanelOnTimeoutUs);
    CHECK(rig.mmio.writes_to(0xC7204).back() == 0xABCD0000);
  }
  {  // Power off that never completes.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    rig.mmio.poke(0xC7200, 0x80000008);
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.power_off() == DisplayStatus::Timeout);
  }
  {  // GM45 LVDS: zero firmware delays become the legacy defaults, written back before PANEL_POWER_ON alone.
    Rig rig(Platform::GM45, Pch::None, true);
    model_pps(rig, 0x61200);
    rig.mmio.poke(0x61210, 0x270F06);
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.adopt_lvds_firmware_values() == DisplayStatus::Ok);
    CHECK(pps.delays().power_up == 400 && pps.delays().backlight_on == 2000 && pps.delays().power_down == 350 && pps.delays().power_cycle == 5000);
    CHECK(pps.power_on() == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61208, 0x019007D0}, {0x6120C, 0x015E07D0}, {0x61210, 0x270F06}, {0x61204, 0xABCD0001}}));
    // Firmware values that are set are kept as they are.
    Rig set(Platform::I945GM, Pch::None, true);
    set.mmio.poke(0x61208, 0x01F40FA0);
    IntelDisplayLegacyPps kept(set.io, 0);
    CHECK(kept.adopt_lvds_firmware_values() == DisplayStatus::Ok && kept.delays().power_up == 500 && kept.delays().backlight_on == 4000);
    Rig vlv(Platform::Valleyview);
    IntelDisplayLegacyPps none(vlv.io, 0);
    CHECK(none.adopt_lvds_firmware_values() == DisplayStatus::WrongPlatform);
  }
  {  // Valleyview pipe B's sequencer at 0x1E1300.
    Rig rig(Platform::Valleyview);
    model_pps(rig, 0x1E1300);
    IntelDisplayLegacyPps pps(rig.io, 1);
    CHECK(pps.program(PpsPort::DpC, kEdpSpecDelays, 200000) == DisplayStatus::Ok && rig.mmio.peek(0x1E1308) == 0x883401F4);
    CHECK(pps.program(PpsPort::DpA, kEdpSpecDelays, 200000) == DisplayStatus::InvalidArgument);
    CHECK(pps.power_on() == DisplayStatus::Ok && rig.mmio.peek(0x1E1304) == 0xABCD0003);
  }
}

static BacklightSetup setup_of(uint8_t pipe, uint32_t cdclk, uint32_t rawclk, bool active_low = false) {
  BacklightSetup s;
  s.pipe = pipe;
  s.transcoder = pipe;
  s.clocks = {cdclk, rawclk};
  s.active_low = active_low;
  return s;
}

static void test_backlight_clocks() {
  const BacklightClocks c{400000, 125000};
  CHECK(backlight_pwm_clock(make_chip(Platform::I945GM), c, false, false).clock_khz == 400000);
  CHECK(backlight_pwm_clock(make_chip(Platform::I945GM), c, false, false).divider == 32);
  CHECK(backlight_pwm_clock(make_chip(Platform::Pineview), c, false, false).clock_khz == 125000);
  CHECK(backlight_pwm_clock(make_chip(Platform::I965GM), c, false, false).divider == 128);
  CHECK(backlight_pwm_clock(make_chip(Platform::GM45), c, false, false).clock_khz == 125000);
  CHECK(backlight_pwm_clock(make_chip(Platform::SandyBridge, Pch::CougarPoint), c, false, false).clock_khz == 125000);
  CHECK(backlight_pwm_clock(make_chip(Platform::Haswell, Pch::LynxPointH), c, false, false).clock_khz == 135000);
  CHECK(backlight_pwm_clock(make_chip(Platform::Haswell, Pch::LynxPointLp), c, true, false).clock_khz == 24000);
  CHECK(backlight_pwm_clock(make_chip(Platform::Broadwell, Pch::LynxPointLp), c, true, false).divider == 16);
  CHECK(backlight_pwm_clock(make_chip(Platform::Valleyview), c, false, false).clock_khz == 25000);
  CHECK(backlight_pwm_clock(make_chip(Platform::Cherryview), c, false, false).clock_khz == 19200);
  CHECK(backlight_pwm_clock(make_chip(Platform::Cherryview), c, false, true).divider == 128);
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  CHECK(*backlight_period(hsw, {135000, 128}, 200) == 5273 && *backlight_period(hsw, {135000, 16}, 200) == 42187);
  CHECK(!backlight_period(hsw, {135000, 16}, 100) && !backlight_period(hsw, {135000, 16}, 0));   // 84375 does not fit 16 bits
  const Chip gen3 = make_chip(Platform::I945GM);
  CHECK(*backlight_period(gen3, {200000, 32}, 200) == 31250 && !backlight_period(gen3, {400000, 32}, 200));   // 15-bit field
  CHECK(!backlight_period(gen3, {0, 32}, 200));
  const CombinedDuty half = combination_duty(500, 1000);
  CHECK(half.lbpc == 128 && half.duty == 3);
  CHECK(combination_duty(0, 1000).lbpc == 1 && combination_duty(0, 1000).duty == 0 && combination_duty(2000, 1000).lbpc == 255);
}

static void test_backlight_sequences() {
  {  // GM45 pipe B, raw clock 100 MHz, 200 Hz: period 3906; CTL, CTL2 (pipe B), CTL2 | enable, then the duty.
    Rig rig(Platform::GM45, Pch::None, true);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    CHECK(bl.enable(10) == DisplayStatus::WrongState);
    CHECK(bl.setup(setup_of(1, 320000, 100000)) == DisplayStatus::Ok && bl.period() == 3906 && bl.max_level() == 3906);
    CHECK(bl.enable(1000) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61254, 0x0F420000}, {0x61250, 0x20000000}, {0x61250, 0xA0000000}, {0x61254, 0x0F4203E8}}));
    rig.mmio.clear_log();
    CHECK(bl.set_level(99999) == DisplayStatus::Ok && rig.mmio.peek(0x61254) == 0x0F420F42);   // clamped to the maximum
    rig.mmio.clear_log();
    bl.disable();
    CHECK(same_writes(display_writes(rig.mmio), {{0x61254, 0x0F420000}, {0x61250, 0x20000000}}));
    rig.mmio.clear_log();
    CHECK(bl.enable(5) == DisplayStatus::Ok);   // already enabled before: turned off first
    rig.mmio.poke(0x61250, 0xA0000000);
    rig.mmio.clear_log();
    CHECK(bl.enable(5) == DisplayStatus::Ok && display_writes(rig.mmio)[0].offset == 0x61250 && display_writes(rig.mmio)[0].value == 0x20000000);
    CHECK(bl.setup(setup_of(2, 320000, 100000)) == DisplayStatus::InvalidArgument);
    BacklightSetup fast = setup_of(0, 320000, 100000);
    fast.pwm_hz = 10;   // period 78125 above 16 bits
    CHECK(bl.setup(fast) == DisplayStatus::InvalidArgument);
  }
  {  // i965GM active low: the polarity bit, CDCLK as the clock.
    Rig rig(Platform::I965GM, Pch::None, true);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    CHECK(bl.setup(setup_of(0, 400000, 0, true)) == DisplayStatus::Ok && bl.period() == 15625);
    CHECK(bl.enable(100) == DisplayStatus::Ok && rig.mmio.peek(0x61250) == 0x90000000 && rig.mmio.peek(0x61254) == 0x3D090064);
  }
  {  // i945GM: period in 31:17, duty in 15:1, no enable bit; active low inverted in software.
    Rig rig(Platform::I945GM, Pch::None, true);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    CHECK(bl.setup(setup_of(0, 200000, 0)) == DisplayStatus::Ok && bl.max_level() == 31250);
    CHECK(bl.enable(1000) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61254, 0xF4240000}, {0x61254, 0xF42407D0}}));
    Rig low(Platform::I945GM, Pch::None, true);
    IntelDisplayLegacyBacklight inv(low.io, nullptr, {0, 2, 0});
    CHECK(inv.setup(setup_of(0, 200000, 0, true)) == DisplayStatus::Ok && inv.enable(31250) == DisplayStatus::Ok);
    CHECK((low.mmio.peek(0x61254) & 0xFFFE) == 0);
    low.mmio.clear_log();
    inv.disable();   // off = full duty on an inverted panel
    CHECK(same_writes(display_writes(low.mmio), {{0x61254, 0xF424F424}}));
    CHECK(inv.combination_left_on() == false);
  }
  {  // Pineview: raw clock, polarity bit 0. i85x (Gen2): BLC_HIST_CTL enabled.
    Rig pnv(Platform::Pineview, Pch::None, true);
    IntelDisplayLegacyBacklight bl(pnv.io, nullptr, {0, 2, 0});
    CHECK(bl.setup(setup_of(0, 0, 133333, true)) == DisplayStatus::Ok && bl.period() == 20833);
    CHECK(bl.enable(20) == DisplayStatus::Ok && pnv.mmio.peek(0x61254) == ((20833u << 17) | 1u | 40u));
    Rig gen2(Platform::I85x, Pch::None, true);
    IntelDisplayLegacyBacklight old(gen2.io, nullptr, {0, 2, 0});
    CHECK(old.setup(setup_of(0, 133333, 0)) == DisplayStatus::Ok && old.enable(1) == DisplayStatus::Ok && gen2.mmio.peek(0x61260) == 0x80000000);
  }
  {  // Combination mode on i965GM: LBPC through configuration space, the period field holding max / 255.
    Rig rig(Platform::I965GM, Pch::None, true);
    FakePci pci;
    pci.add(0, 2, 0, 0x8086, 0x2A02, 0x03, 0x00);
    pci.set_config(0, 2, 0, 0xF4, 0x12345600);
    rig.mmio.poke(0x61250, 0x40000000);
    IntelDisplayLegacyBacklight bl(rig.io, &pci, {0, 2, 0});
    CHECK(bl.combination_left_on());
    BacklightSetup s = setup_of(0, 400000, 0);
    s.combination = true;
    CHECK(bl.setup(s) == DisplayStatus::Ok && bl.max_level() == 15625u * 255u);
    CHECK(bl.set_level(bl.max_level()) == DisplayStatus::Ok);
    CHECK(pci.writes.size() == 1 && pci.writes[0].offset == 0xF4 && pci.writes[0].value == 0x123456FF && (rig.mmio.peek(0x61254) & 0xFFFF) == 15625);
    CHECK(bl.enable(0) == DisplayStatus::Ok && rig.mmio.peek(0x61250) == 0xC0000000 && (pci.writes.back().value & 0xFF) == 1);
    IntelDisplayLegacyBacklight no_pci(rig.io, nullptr, {0, 2, 0});
    CHECK(no_pci.setup(s) == DisplayStatus::InvalidArgument);
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyBacklight pch(ivb.io, &pci, {0, 2, 0});
    CHECK(pch.setup(s) == DisplayStatus::InvalidArgument);
    Rig gen3(Platform::I915GM, Pch::None, true);
    gen3.mmio.poke(0x61254, 0x10000);
    IntelDisplayLegacyBacklight legacy(gen3.io, &pci, {0, 2, 0});
    CHECK(legacy.combination_left_on());
  }
  {  // Ivy Bridge transcoder B: PCH period, PCH polarity, CPU transcoder select, CPU enable, PCH enable, CPU duty.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    CHECK(bl.setup(setup_of(1, 0, 125000, true)) == DisplayStatus::Ok && bl.period() == 4882);
    CHECK(bl.enable(100) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC8254, 0x13120000}, {0xC8250, 0x20000000}, {0x48250, 0x20000000}, {0x48250, 0xA0000000},
                                                 {0xC8250, 0xA0000000}, {0x48254, 100}}));
    rig.mmio.clear_log();
    bl.disable();
    CHECK(same_writes(display_writes(rig.mmio), {{0x48254, 0}, {0x48250, 0x20000000}, {0xC8250, 0x20000000}}));
    CHECK(bl.setup(setup_of(3, 0, 125000)) == DisplayStatus::InvalidArgument);
  }
  {  // Haswell LPT-LP with 16-clock granularity: PCH only, override on, duty in PCH_CTL2.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    rig.mmio.poke(0xC2004, 0x20);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    BacklightSetup s = setup_of(0, 0, 24000);
    s.transcoder = kTranscoderEdp;
    CHECK(bl.setup(s) == DisplayStatus::Ok && bl.period() == 7500);
    CHECK(bl.enable(7500) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC8254, 0x1D4C0000}, {0xC8250, 0x40000000}, {0xC8250, 0xC0000000}, {0xC8254, 0x1D4C1D4C}}));
    CHECK(rig.mmio.writes_to(0x48250).empty());
    // A register loss (S3) clears the granularity bit: the next enable writes it back before the period it was computed with.
    rig.mmio.poke(0xC2004, 0x1);
    rig.mmio.poke(0xC8250, 0);
    rig.mmio.poke(0xC8254, 0);
    rig.mmio.clear_log();
    CHECK(bl.enable(7500) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio),
                      {{0xC2004, 0x21}, {0xC8254, 0x1D4C0000}, {0xC8250, 0x40000000}, {0xC8250, 0xC0000000}, {0xC8254, 0x1D4C1D4C}}));
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyBacklight no_edp(ivb.io, nullptr, {0, 2, 0});
    CHECK(no_edp.setup(s) == DisplayStatus::InvalidArgument);
  }
  {  // Cherryview pipe B: 19.2 MHz / 16; the mux to the raw clock / 128.
    Rig rig(Platform::Cherryview);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    CHECK(bl.setup(setup_of(1, 0, 200000)) == DisplayStatus::Ok && bl.period() == 6000);
    CHECK(bl.enable(3000) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E1354, 0x17700000}, {0x1E1350, 0}, {0x1E1350, 0x80000000}, {0x1E1354, 0x17700BB8}}));
    rig.mmio.poke(0x1F0400, 0x40000000);
    CHECK(bl.setup(setup_of(1, 0, 200000)) == DisplayStatus::Ok && bl.period() == 7812);
    rig.mmio.clear_log();
    bl.disable();
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E1354, 0x17700000}, {0x1E1350, 0}}));
  }
}

int main() {
  test_pps_encoding();
  test_pps_sequences();
  test_backlight_clocks();
  test_backlight_sequences();
  if (g_failed) {
    printf("IntelDisplayLegacyPanelTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPanelTest: all passed\n");
  return 0;
}
