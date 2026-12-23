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

// Vc4DisplayColor against a register model of the HVS: the PWL gamma tables (linear, from a LUT, the GRAD limit), GEN5's read-back-and-retry loading
// with its waits and the vblank retries, D0's gamma, the GEN5, C0 and D0 colour matrices with their exact writes, number formats and limits, the GEN5
// running-channel rule and D0's gamma-or-matrix rule (Vc4Display.Downstream.md sections 2 and 3). Values are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayColor.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kOne = uint64_t{1} << 32;
constexpr uint64_t kNeg = uint64_t{1} << 63;

struct Rig {
  const ChipInfo& chip;
  RegisterModel regs;
  FakeDriverTime time;
  Hvs hvs;
  OutputColor color;
  explicit Rig(Chip which) : chip(chip_info(which)), regs("hvs", chip.hvs_window_bytes), hvs(regs, chip), color(regs, hvs, time) {
    if (chip.generation == Generation::Gen6) regs.define(reg::kScaler6CxmSize).reset_value(8192).read_only();
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    regs.clear_log();
  }
};

std::vector<uint16_t> identity_lut(uint32_t n) {
  std::vector<uint16_t> lut(n);
  for (uint32_t i = 0; i < n; ++i) lut[i] = static_cast<uint16_t>(i * 65535u / (n - 1));
  return lut;
}

void pwl_tables() {
  PwlPoint t[kPwlPoints];
  pwl_linear(t);
  CHECK(t[0].word0 == 0 && t[0].word1 == 0x100 && t[1].word0 == 0x10001000 && t[15].word0 == 0xf000f000 && t[15].word1 == 0x100);
  // An identity LUT of 256: step 16, start 257 i, end 257 i + 240, GRAD (240 << 4) / 15 = 256.
  const std::vector<uint16_t> lut = identity_lut(256);
  CHECK(lut[16] == 4112);
  CHECK(pwl_from_lut(ArrayView<const uint16_t>(lut.data(), lut.size()), t));
  CHECK(t[0].word0 == 0 && t[0].word1 == 256 && t[1].word0 == (0x10000000u | (257u << 4)) && t[1].word1 == 256);
  CHECK(t[15].word0 == (0xf0000000u | ((257u * 15) << 4)));
  // Sizes: at least 32 and a multiple of 16.
  std::vector<uint16_t> bad(16);
  CHECK(!pwl_from_lut(ArrayView<const uint16_t>(bad.data(), bad.size()), t));
  bad.resize(40);
  CHECK(!pwl_from_lut(ArrayView<const uint16_t>(bad.data(), bad.size()), t));
  bad.resize(48);
  CHECK(pwl_from_lut(ArrayView<const uint16_t>(bad.data(), bad.size()), t));
  CHECK(!pwl_from_lut(ArrayView<const uint16_t>(lut.data(), lut.size()), ArrayView<PwlPoint>(t, 8)));
  // A steep 32-entry LUT saturates GRAD; a falling one is flattened.
  std::vector<uint16_t> steep(32, 0);
  steep[1] = 0xffff;
  steep[2] = 0x8000;
  steep[3] = 0x1000;
  CHECK(pwl_from_lut(ArrayView<const uint16_t>(steep.data(), steep.size()), t));
  CHECK(t[0].word1 == 0xfff && t[1].word1 == 0 && t[1].word0 == (0x01000000u << 4 | (0x800u << 4)));
}

void coefficients() {
  CHECK(ctm_twos_complement(kOne, 10, 9) == 0x1ff);                  // 512 saturates to +511
  CHECK(ctm_twos_complement(kNeg | (kOne / 2), 10, 9) == 0x300);     // -256
  CHECK(ctm_twos_complement(kOne, 25, 22) == 0x400000 && ctm_twos_complement(kNeg | kOne, 25, 22) == 0x1c00000);
  CHECK(ctm_twos_complement(kOne, 16, 13) == 0x2000 && ctm_twos_complement(kNeg | (2 * kOne), 16, 13) == 0xc000);
  CHECK(ctm_twos_complement(5 * kOne, 16, 13) == 0x7fff && ctm_twos_complement(kNeg | (5 * kOne), 16, 13) == 0x8001);
  CHECK(ctm_twos_complement(0, 16, 13) == 0 && ctm_twos_complement(kNeg, 16, 13) == 0);
}

void gen5_ctm() {
  Rig r(Chip::Bcm2711);
  const uint64_t m[9] = {kOne, 0, 0, 0, kOne / 2, 0, 0, 0, kNeg | (kOne / 2)};
  CHECK(r.color.set_ctm(1, m) == ColorStatus::Ok);
  // Channel 1's group at 0x90 (GEN4 layout + 0x10): COEF2 (red column) 0x9c, COEF1 0x98, COEF0 0x94, then OLEDOFFS ENB.
  CHECK(r.regs.wrote_exactly({{0x9c, 0x1ff00000}, {0x98, 0x100u << 10}, {0x94, 0x300}, {0x90, 0x10000000}}));
  uint64_t over[9] = {kOne + 1, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(r.color.set_ctm(1, over) == ColorStatus::OutOfRange);
  CHECK(r.color.set_ctm(1, ArrayView<const uint64_t>(m, 8)) == ColorStatus::BadArgument);
  CHECK(r.color.set_ctm(3, m) == ColorStatus::BadArgument);
  // Removing it from a running channel loads the identity and keeps ENB; the stop clears it.
  r.regs.poke(reg::scaler_dispctrlx(1), reg::kScalerDispctrlxEnable);
  r.regs.clear_log();
  CHECK(r.color.clear_ctm(1) == ColorStatus::Ok);
  CHECK(r.regs.wrote_exactly({{0x9c, 0x1ff00000}, {0x98, 0x1ffu << 10}, {0x94, 0x1ff}, {0x90, 0x10000000}}));
  r.regs.clear_log();
  r.color.channel_stopped(1);
  CHECK(r.regs.wrote_exactly({{0x90, 0}}));
  r.color.channel_stopped(1);   // only once
  CHECK(r.regs.writes().size() == 1);
  // A stopped channel: ENB off at once.
  CHECK(r.color.set_ctm(0, m) == ColorStatus::Ok);
  r.regs.clear_log();
  CHECK(r.color.clear_ctm(0) == ColorStatus::Ok && r.regs.wrote_exactly({{0x80, 0}}));
  CHECK(r.color.clear_ctm(0) == ColorStatus::Ok && r.regs.writes().size() == 1);   // nothing to clear
}

void gen6_ctm() {
  {
    Rig r(Chip::Bcm2712C0);
    const uint64_t m[9] = {kOne, 0, 0, 0, kOne, 0, 0, kNeg | kOne, kOne};
    CHECK(r.color.set_ctm(2, m) == ColorStatus::Ok);
    const std::vector<W> w = r.regs.writes();
    CHECK(w.size() == 15);
    CHECK(w[0].offset == 0x8404 && w[0].value == 0);                          // MA_LSHF
    CHECK(w[1].offset == 0x8408 && w[1].value == 0x400000);                   // (0, 0)
    CHECK(w[4].offset == 0x8414 && w[4].value == 0);                          // (0, 3)
    CHECK(w[6].offset == 0x841c && w[6].value == 0x400000);                   // (1, 1)
    CHECK(w[10].offset == 0x842c && w[10].value == 0x1c00000);                // (2, 1) = -1.0
    CHECK(w[12].offset == 0x8400 + 0x08 + 11 * 4 && w[12].value == 0);        // (2, 3)
    CHECK(w[13].offset == 0x8400 && w[13].value == 0x8000);                   // NL_CSC_CTRL MA_EN, then CTRL1.CSC_EN
    CHECK(r.regs.peek(reg::scaler6_dispx_ctrl1(false, 2)) & 4);              // CSC_EN
    CHECK(r.color.set_gamma(2, {}, {}, {}, 1920) == ColorStatus::Unsupported);
    r.regs.clear_log();
    CHECK(r.color.clear_ctm(2) == ColorStatus::Ok && r.regs.peek(0x8400) == 0 && (r.regs.peek(reg::scaler6_dispx_ctrl1(false, 2)) & 4) == 0);
    uint64_t big[9] = {9 * kOne, 0, 0, 0, 0, 0, 0, 0, 0};   // no limit on C0: saturated
    CHECK(r.color.set_ctm(0, big) == ColorStatus::Ok && r.regs.peek(0x8008) == 0xffffff);
  }
  {
    Rig r(Chip::Bcm2712D0);
    const uint64_t m[9] = {kOne, kNeg | (2 * kOne), 0, 0, kOne, 0, 0, 0, kOne};
    CHECK(r.color.set_ctm(0, m) == ColorStatus::Ok);
    CHECK(r.regs.wrote_in_order({{0x400, 0x2000}, {0x404, 0xc0000000}, {0x408, 0xfff00000}, {0x410, 0}, {0x414, 0x20000000}, {0x418, 0xfff00000},
                                 {0x420, 0}, {0x424, 0x2000}, {0x428, 0xfff00000}, {0x40c, 0}}));
    CHECK((r.regs.peek(0x500) & (1u << 6)) && (r.regs.peek(0x500) & (1u << 7)) == 0 && (r.regs.peek(reg::scaler6_dispx_ctrl1(true, 0)) & 4));
    // Gamma with a matrix in place is refused (gamma would apply first).
    const std::vector<uint16_t> lut = identity_lut(256);
    const ArrayView<const uint16_t> v(lut.data(), lut.size());
    CHECK(r.color.set_gamma(0, v, v, v, 1920) == ColorStatus::Conflict);
    CHECK(r.color.clear_ctm(0) == ColorStatus::Ok && (r.regs.peek(0x500) & (1u << 6)) == 0 && (r.regs.peek(reg::scaler6_dispx_ctrl1(true, 0)) & 4) == 0);
    // Gamma: plain writes at 0x8800 (B, G, R), DITHERGAMMA.GAMMA(0), CSC_EN.
    r.regs.clear_log();
    CHECK(r.color.set_gamma(0, v, v, v, 1920) == ColorStatus::Ok);
    CHECK(r.regs.writes().size() == 96 + 2);
    CHECK(r.regs.peek(0x8808) == (0x10000000u | (257u << 4)) && r.regs.peek(0x8800 + 0x100 + 15 * 8 + 4) == 256);
    CHECK((r.regs.peek(0x500) & (1u << 7)) && (r.regs.peek(reg::scaler6_dispx_ctrl1(true, 0)) & 4));
    CHECK(r.color.set_ctm(0, m) == ColorStatus::Conflict);
    CHECK(r.color.clear_gamma(0, 1920) == ColorStatus::Ok && (r.regs.peek(0x500) & (1u << 7)) == 0);
    CHECK(r.color.set_ctm(0, m) == ColorStatus::Ok);
    // Channel 2 has the alpha component too: 4 * 16 points, the last word at 0x8800 + 0x400 + 0x180 + 0x7c.
    CHECK(r.color.clear_ctm(2) == ColorStatus::Ok);
    CHECK(r.color.set_gamma(2, v, v, v, 1920) == ColorStatus::Ok && r.regs.peek(0x8800 + 0x400 + 0x180 + 0x7c) == 0x100);
    uint64_t four[9] = {4 * kOne, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(r.color.set_ctm(1, four) == ColorStatus::OutOfRange);
    // Mismatched LUT sizes.
    CHECK(r.color.set_gamma(1, v, v, ArrayView<const uint16_t>(lut.data(), 128), 1920) == ColorStatus::BadArgument);
    std::vector<uint16_t> odd(100);
    const ArrayView<const uint16_t> o(odd.data(), odd.size());
    CHECK(r.color.set_gamma(1, o, o, o, 1920) == ColorStatus::BadArgument);
  }
  Rig g4(Chip::Bcm2835);
  const uint64_t m[9] = {};
  CHECK(g4.color.set_ctm(0, m) == ColorStatus::Unsupported && g4.color.set_gamma(0, {}, {}, {}, 1920) == ColorStatus::Unsupported);
  CHECK(g4.color.clear_ctm(0) == ColorStatus::Unsupported);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(ColorStatus::GaveUp); ++s) CHECK(color_status_name(static_cast<ColorStatus>(s))[0] != 'u');
}

void gen5_gamma() {
  Rig r(Chip::Bcm2711);
  const std::vector<uint16_t> lut = identity_lut(256);
  const ArrayView<const uint16_t> v(lut.data(), lut.size());
  // Every word sticks: 96 writes, each read back, GAMMA set, no wait.
  CHECK(r.color.set_gamma(0, v, v, v, 1920) == ColorStatus::Ok);
  CHECK(r.regs.writes_to(0x2000).size() == 1 && r.regs.peek(0x2008) == (0x10000000u | (257u << 4)) && r.regs.peek(0x2000 + 0x100 + 0x7c) == 256);
  CHECK(r.regs.peek(reg::scaler_dispbkgndx(0)) & reg::kScalerDispbkgndGamma);
  CHECK(r.time.delay_count() == 0 && !r.color.gamma_retry_pending(0));
  // Linear without a LUT; channel 2 has four components at 0x2800.
  CHECK(r.color.clear_gamma(2, 1920) == ColorStatus::Ok && r.regs.peek(0x2800 + 0x180 + 15 * 8) == 0xf000f000);

  // Dropped writes with the channel parked (FULL, LINE 0 at or below COB / hdisplay): each retry sleeps 50 to 100 us.
  int drops = 5;
  r.regs.define(0x2408).on_read([&](uint64_t value) { return drops-- > 0 ? uint64_t{0} : value; });
  r.regs.poke(reg::scaler_dispstatx(1), reg::kScalerDispstatxFull);
  CHECK(r.color.set_gamma(1, v, v, v, 1920) == ColorStatus::Ok);
  CHECK(r.regs.writes_to(0x2408).size() == 6 && r.time.delay_count() == 5);
  CHECK(r.time.total_delay_us() >= 250 && r.time.total_delay_us() <= 500);
  // Scanning (not FULL): the short random wait, no sleep.
  drops = 3;
  r.regs.poke(reg::scaler_dispstatx(1), 0);
  const uint64_t delays = r.time.delay_count();
  CHECK(r.color.set_gamma(1, v, v, v, 1920) == ColorStatus::Ok && r.time.delay_count() == delays);
  // Read-back compares under the field mask: junk outside GRAD does not count as a drop.
  r.regs.define(0x240c).on_read([](uint64_t value) { return value | 0xfffff000u; });
  r.regs.clear_log();
  CHECK(r.color.set_gamma(1, v, v, v, 1920) == ColorStatus::Ok && r.regs.writes_to(0x240c).size() == 1);

  // A word that never sticks: 10 ms of tries, then one retry per vblank for ten vblanks, then give up.
  drops = 1 << 30;
  r.regs.poke(reg::scaler_dispstatx(1), reg::kScalerDispstatxFull);
  const uint64_t before = r.time.now_us();
  CHECK(r.color.set_gamma(1, v, v, v, 1920) == ColorStatus::Retrying && r.color.gamma_retry_pending(1));
  CHECK(r.time.now_us() - before >= 10'000 && r.time.now_us() - before < 10'200);
  for (int i = 0; i < 9; ++i) CHECK(r.color.retry_gamma(1, 1920) == ColorStatus::Retrying);
  CHECK(r.color.retry_gamma(1, 1920) == ColorStatus::GaveUp && !r.color.gamma_retry_pending(1));
  CHECK(r.color.retry_gamma(1, 1920) == ColorStatus::Ok);   // nothing pending
  // A retry that succeeds ends the series.
  CHECK(r.color.set_gamma(1, v, v, v, 1920) == ColorStatus::Retrying);
  drops = 0;
  CHECK(r.color.retry_gamma(1, 1920) == ColorStatus::Ok && !r.color.gamma_retry_pending(1));
  // Without a mode (hdisplay 0) the park line is 0; the bound on tries ends the loop when no time passes.
  drops = 1 << 30;
  r.regs.poke(reg::scaler_dispstatx(1), 0);
  CHECK(r.color.set_gamma(1, v, v, v, 0) == ColorStatus::Retrying);
  drops = 0;
  // The enable bit is never cleared.
  CHECK(r.regs.peek(reg::scaler_dispbkgndx(1)) & reg::kScalerDispbkgndGamma);
}

}  // namespace

int main() {
  pwl_tables();
  coefficients();
  gen5_ctm();
  gen6_ctm();
  gen5_gamma();
  if (g_failed) {
    printf("Vc4DisplayColorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayColorTest: all passed\n");
  return 0;
}
