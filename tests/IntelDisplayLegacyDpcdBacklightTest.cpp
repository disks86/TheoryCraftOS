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

// The eDP DPCD backlight (DisplayLegacy.md section 12.17.1) against an in-memory DPCD: method choice, capability decoding and the
// usability rule, the frequency pre-divider search worked by hand, bit-count adjustment, reading the current level (8-bit, 16-bit,
// luminance, pin), the enable/level/disable writes for 8-bit, 16-bit and luminance panels, the GPU PWM fallback for a panel without
// AUX enable, and AUX failures at every step.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpcdBacklight.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

namespace {

struct FakeDpcd final : IDpcdAux {
  std::vector<uint8_t> mem = std::vector<uint8_t>(0x1000, 0);
  struct Op {
    bool write;
    uint32_t address;
    std::vector<uint8_t> data;
  };
  std::vector<Op> ops;
  int fail_after = -1;   // the access with this index (counting from 0) fails, and every later one
  int accesses = 0;

  bool fail() { return fail_after >= 0 && accesses++ >= fail_after; }
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (fail()) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = mem.at(address + i);
    ops.push_back({false, address, {}});
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail()) return false;
    std::vector<uint8_t> bytes;
    for (uint64_t i = 0; i < data.size(); ++i) {
      mem.at(address + i) = data[i];
      bytes.push_back(data[i]);
    }
    ops.push_back({true, address, bytes});
    return true;
  }
  std::vector<Op> writes() const {
    std::vector<Op> w;
    for (const Op& o : ops) {
      if (o.write) w.push_back(o);
    }
    return w;
  }
};

}  // namespace

static void test_helpers() {
  CHECK(try_vesa_backlight(VbtBacklightType::VesaEdpAux, 3, false));
  CHECK(!try_vesa_backlight(VbtBacklightType::DdiPwm, 5, false));
  CHECK(try_vesa_backlight(VbtBacklightType::DdiPwm, 6, false));
  CHECK(try_vesa_backlight(VbtBacklightType::Pmic, 2, true));

  const uint8_t caps[4] = {0x05, 0x05, 0x26, 0x50};
  const EdpBacklightCaps c = decode_edp_backlight_caps(caps);
  CHECK(c.aux_enable && c.aux_set && c.lsb_reg_used && c.frequency_set && !c.luminance_set);
  const uint8_t lum[4] = {0x06, 0x00, 0x00, 0x50};
  CHECK(decode_edp_backlight_caps(lum).luminance_set);
  CHECK(vesa_backlight_usable(decode_edp_backlight_caps(lum), 0, 0));   // luminance and smooth
  const uint8_t tcon[4] = {0x05, 0x05, 0x26, 0x00};
  const EdpBacklightCaps t = decode_edp_backlight_caps(tcon);
  CHECK(vesa_backlight_usable(t, 1, 16));
  CHECK(!vesa_backlight_usable(t, 0, 16));
  CHECK(!vesa_backlight_usable(t, 9, 8));
  CHECK(vesa_backlight_usable(c, 0, 0));   // luminance and smooth bits, whatever the revision
  const uint8_t no_tcon[4] = {0x04, 0x04, 0x02, 0x00};
  CHECK(!vesa_backlight_usable(decode_edp_backlight_caps(no_tcon), 1, 16));

  // 200 Hz: fxp = 135000, window 101250..168750. pn 16: F = round(135000 / 65536) = 2 -> 131072, inside.
  Optional<EdpPwmFrequency> f = edp_pwm_frequency(200, 1, 16);
  CHECK(f.has_value() && f->pn == 16 && f->divider == 2);
  // pn_max 8: 255 * 256 = 65280 < 168750: the panel's count is kept.
  CHECK(!edp_pwm_frequency(200, 1, 8).has_value());
  // 20 kHz: fxp = 1350, window 1013..1688; pn 10: F = 1 -> 1024 inside.
  f = edp_pwm_frequency(20000, 4, 10);
  CHECK(f.has_value() && f->pn == 10 && f->divider == 1);
  // fxp_min below 2^pn_min.
  CHECK(!edp_pwm_frequency(20000, 11, 12).has_value());
  CHECK(!edp_pwm_frequency(0, 1, 8).has_value());
}

static void test_16bit_panel() {
  FakeDpcd d;
  d.mem[0x700] = 0x03;
  d.mem[0x701] = 0x05;   // TCON adjust, AUX enable
  d.mem[0x702] = 0x26;   // AUX set, 16-bit, frequency
  d.mem[0x724] = 0x08;
  d.mem[0x725] = 0x01;
  d.mem[0x726] = 0x10;
  d.mem[0x721] = 0x02;   // DPCD mode
  d.mem[0x722] = 0x12;
  d.mem[0x723] = 0x34;
  IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
  EdpBacklightSetup s;
  s.pwm_hz = 200;
  CHECK(bl.init(s) == DisplayStatus::Ok);
  CHECK(bl.bit_count() == 16 && bl.max_level() == 0xFFFF && bl.pre_divider() && bl.divider() == 2);
  CHECK(bl.current_level() == 0x1234 && !bl.driven_by_pin());
  CHECK(d.mem[0x724] == 16);
  d.ops.clear();
  CHECK(bl.enable(0x8000) == DisplayStatus::Ok);
  const auto w = d.writes();
  CHECK(w.size() == 5);
  CHECK(w[0].address == 0x724 && w[0].data[0] == 16);
  CHECK(w[1].address == 0x728 && w[1].data[0] == 2);
  CHECK(w[2].address == 0x721 && w[2].data[0] == (0x02 | 0x08));
  CHECK(w[3].address == 0x722 && w[3].data.size() == 2 && w[3].data[0] == 0x80 && w[3].data[1] == 0x00);
  CHECK(w[4].address == 0x720 && (w[4].data[0] & 1) == 1);
  CHECK(bl.set_level(0x1FFFF) == DisplayStatus::Ok && d.mem[0x722] == 0xFF && d.mem[0x723] == 0xFF);   // clamped
  d.mem[0x720] = 0x81;
  CHECK(bl.disable() == DisplayStatus::Ok && d.mem[0x720] == 0x80);
}

static void test_8bit_panel_and_pn() {
  FakeDpcd d;
  d.mem[0x700] = 0x02;
  d.mem[0x701] = 0x05;
  d.mem[0x702] = 0x02;   // AUX set, 8-bit, no frequency
  d.mem[0x724] = 0x00;   // below the minimum: raised
  d.mem[0x725] = 0x04;
  d.mem[0x726] = 0x08;
  d.mem[0x721] = 0x02;
  d.mem[0x722] = 0x40;
  IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
  CHECK(bl.init(EdpBacklightSetup{}) == DisplayStatus::Ok);
  CHECK(bl.bit_count() == 4 && bl.max_level() == 15 && !bl.pre_divider() && d.mem[0x724] == 4 && bl.current_level() == 0x40);
  d.ops.clear();
  CHECK(bl.enable(9) == DisplayStatus::Ok);
  const auto w = d.writes();
  CHECK(w.size() == 4 && w[0].address == 0x724 && w[1].address == 0x721 && w[1].data[0] == 0x02);
  CHECK(w[2].address == 0x722 && w[2].data[0] == 9 && w[2].data[1] == 0);
  // A frequency the panel cannot meet: the panel's count is kept, no pre-divider.
  FakeDpcd e;
  e.mem = d.mem;
  e.mem[0x724] = 6;
  e.mem[0x702] = 0x22;
  IntelDisplayLegacyDpcdBacklight b2(e, nullptr);
  EdpBacklightSetup s;
  s.pwm_hz = 200;
  CHECK(b2.init(s) == DisplayStatus::Ok && b2.bit_count() == 6 && !b2.pre_divider() && e.writes().empty());
  // Inverted bit-count range: not usable.
  FakeDpcd f;
  f.mem = d.mem;
  f.mem[0x725] = 9;
  IntelDisplayLegacyDpcdBacklight b3(f, nullptr);
  CHECK(b3.init(EdpBacklightSetup{}) == DisplayStatus::Refused);
  // Pin mode at init.
  d.mem[0x721] = 0x00;
  IntelDisplayLegacyDpcdBacklight b4(d, nullptr);
  CHECK(b4.init(EdpBacklightSetup{}) == DisplayStatus::Ok && b4.driven_by_pin() && b4.current_level() == 0);
}

static void test_luminance_panel() {
  FakeDpcd d;
  d.mem[0x700] = 0x06;   // eDP 1.5
  d.mem[0x701] = 0x00;
  d.mem[0x702] = 0x00;
  d.mem[0x703] = 0x50;   // luminance, smooth
  d.mem[0x721] = 0x80;
  const uint32_t mn = 250000;   // 250 nits
  d.mem[0x734] = static_cast<uint8_t>(mn);
  d.mem[0x735] = static_cast<uint8_t>(mn >> 8);
  d.mem[0x736] = static_cast<uint8_t>(mn >> 16);
  IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
  EdpBacklightSetup s;
  s.has_luminance_range = true;
  s.min_nits = 5;
  s.max_nits = 400;
  CHECK(bl.init(s) == DisplayStatus::Ok && bl.min_level() == 5 && bl.max_level() == 400 && bl.current_level() == 250);
  d.ops.clear();
  CHECK(bl.enable(300) == DisplayStatus::Ok);
  const auto w = d.writes();
  CHECK(w.size() == 2 && w[0].address == 0x721 && w[0].data[0] == 0x80);
  CHECK(w[1].address == 0x734 && w[1].data.size() == 3 && (w[1].data[0] | w[1].data[1] << 8 | w[1].data[2] << 16) == 300000);
  CHECK(bl.set_level(1) == DisplayStatus::Ok && (d.mem[0x734] | d.mem[0x735] << 8 | d.mem[0x736] << 16) == 5000);
  // Without EDID data: 0 to 512.
  IntelDisplayLegacyDpcdBacklight b2(d, nullptr);
  CHECK(b2.init(EdpBacklightSetup{}) == DisplayStatus::Ok && b2.max_level() == 512);
  CHECK(b2.disable() == DisplayStatus::Ok);
}

static void test_pwm_fallback() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
  IntelDisplayLegacyBacklight pwm(rig.io, nullptr, {0, 2, 0});
  BacklightSetup bs;
  bs.clocks.cdclk_khz = 400000;
  bs.clocks.rawclk_khz = 125000;
  CHECK(pwm.setup(bs) == DisplayStatus::Ok && pwm.max_level() > 0);
  FakeDpcd d;
  d.mem[0x700] = 0x03;
  d.mem[0x701] = 0x01;   // TCON adjust, no AUX enable
  d.mem[0x702] = 0x02;   // AUX set
  d.mem[0x724] = 8;
  d.mem[0x725] = 1;
  d.mem[0x726] = 8;
  {
    IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
    CHECK(bl.init(EdpBacklightSetup{}) == DisplayStatus::Ok);
    CHECK(bl.enable(100) == DisplayStatus::WrongState);   // needs the GPU PWM
  }
  IntelDisplayLegacyDpcdBacklight bl(d, &pwm);
  CHECK(bl.init(EdpBacklightSetup{}) == DisplayStatus::Ok);
  rig.mmio.clear_log();
  CHECK(bl.enable(100) == DisplayStatus::Ok);
  CHECK(!rig.mmio.writes().empty());   // the PWM was enabled (at full duty: the DPCD sets the level)
  CHECK(d.mem[0x722] == 100 && d.mem[0x721] == 0x02);
  rig.mmio.clear_log();
  CHECK(bl.disable() == DisplayStatus::Ok && !rig.mmio.writes().empty());
  // Not started.
  IntelDisplayLegacyDpcdBacklight idle(d, &pwm);
  CHECK(idle.enable(1) == DisplayStatus::WrongState && idle.set_level(1) == DisplayStatus::WrongState &&
        idle.disable() == DisplayStatus::WrongState);
}

static void test_aux_failures() {
  FakeDpcd base;
  base.mem[0x700] = 0x03;
  base.mem[0x701] = 0x05;
  base.mem[0x702] = 0x26;
  base.mem[0x724] = 0x08;
  base.mem[0x725] = 0x01;
  base.mem[0x726] = 0x10;
  base.mem[0x721] = 0x02;
  EdpBacklightSetup s;
  s.pwm_hz = 200;
  // init does 4 accesses here (caps, counts, bit-count write, mode, level = 5): fail each one in turn.
  for (int i = 0; i < 5; ++i) {
    FakeDpcd d;
    d.mem = base.mem;
    d.fail_after = i;
    IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
    CHECK(bl.init(s) == DisplayStatus::LinkFailed);
  }
  // enable: bit count, divider (optional), mode, level, control read, control write.
  for (int i = 0; i < 6; ++i) {
    FakeDpcd d;
    d.mem = base.mem;
    IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
    CHECK(bl.init(s) == DisplayStatus::Ok);
    d.accesses = 0;
    d.fail_after = i;
    const DisplayStatus st = bl.enable(5);
    CHECK(st == DisplayStatus::LinkFailed);
  }
  {  // only the divider write fails: still enabled, without the frequency bit
    struct DividerFails final : IDpcdAux {
      FakeDpcd inner;
      bool dpcd_read(uint32_t a, ByteView o) override { return inner.dpcd_read(a, o); }
      bool dpcd_write(uint32_t a, ConstByteView v) override { return a == 0x728 ? false : inner.dpcd_write(a, v); }
    } d;
    d.inner.mem = base.mem;
    IntelDisplayLegacyDpcdBacklight bl(d, nullptr);
    CHECK(bl.init(s) == DisplayStatus::Ok && bl.enable(5) == DisplayStatus::Ok && d.inner.mem[0x721] == 0x02);
  }
}

int main() {
  test_helpers();
  test_16bit_panel();
  test_8bit_panel_and_pn();
  test_luminance_panel();
  test_pwm_fallback();
  test_aux_failures();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyDpcdBacklightTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDpcdBacklightTest: all passed\n");
  return 0;
}
