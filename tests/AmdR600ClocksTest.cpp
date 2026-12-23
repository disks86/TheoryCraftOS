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

// The R600/R700 clocks (R600R700/AmdR600Clocks, docs/Hardware/AMD/R600R700.md 15.5) against a register model whose UPLL acknowledges
// a control request: the engine reference of both generations, the routine and feedback rule of every family, and the final PLL
// programming worked out by hand from 15.5 for RV610 (feedback | 1), RV670 (feedback >> 1), RS780 (macro bypass, REFCLK_SRC_SEL),
// RV770 (fractional feedback, post dividers - 1) and RV740 (the Evergreen routine); clocks 0 (sleep), a PLL that never acknowledges, a
// chip without UVD and a dead device; and several threads changing the clocks at once.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Clocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kR6Cntl = 0x7E0, kR6Cntl2 = 0x7E4, kMacro = 0x30C0;
constexpr uint32_t kR7Cntl = 0x718, kR7Cntl2 = 0x71C, kR7Cntl3 = 0x720;
constexpr uint32_t kReset = 1u << 0, kSleep = 1u << 1, kBypass = 1u << 2, kCtlReq = 1u << 3, kAcks = 3u << 30;
constexpr uint32_t kSrcSel = (0x1Fu << 20) | (0x1Fu << 25);
constexpr uint32_t kSrcPll = (2u << 20) | (2u << 25), kSrcBypass = (1u << 20) | (1u << 25);
constexpr uint32_t kCrystal = 2700;   // 27 MHz in 10 kHz

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  explicit Board(const AmdR600Chip& c, bool acks = true) : chip(c), mmio(bar, chip, time) {
    for (uint32_t cntl : {kR6Cntl, kR7Cntl}) {
      bar.define(cntl).on_read([acks](uint64_t v) {
        return acks && (v & kCtlReq) ? v | kAcks : v & ~uint64_t{kAcks};
      });
    }
  }
  uint32_t reg(uint32_t offset) { return static_cast<uint32_t>(bar.peek(offset)); }
};

void test_reference() {
  Board r6(AmdR600Chip::for_tests(Family::RV670, 0x9501));
  r6.bar.poke(0x660, 1u << 8);
  CHECK(engine_reference_clock(r6.mmio, kCrystal) == kCrystal);   // R6xx: always the crystal
  Board r7(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  CHECK(engine_reference_clock(r7.mmio, kCrystal) == kCrystal);
  r7.bar.poke(0x660, 1u << 9);
  CHECK(engine_reference_clock(r7.mmio, kCrystal) == kCrystal / 4);
  r7.bar.poke(0x660, (1u << 8) | (1u << 9));
  CHECK(engine_reference_clock(r7.mmio, kCrystal) == kTclk10Khz);   // TCLK wins over the divider
  r7.bar.set_dead(true);
  CHECK(engine_reference_clock(r7.mmio, kCrystal) == kCrystal);
}

void test_routines() {
  amd_video::UvdClockRoutine r;
  CHECK(!uvd_clock_routine(AmdR600Chip::for_tests(Family::R600, 0x9400), &r));
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV610, 0x94C1), &r) && r == amd_video::UvdClockRoutine::R600);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV635, 0x9591), &r) && r == amd_video::UvdClockRoutine::R600);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RS780, 0x9610, true, false, false), &r) && r == amd_video::UvdClockRoutine::Rs780);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RS880, 0x9710, true, false, false), &r) && r == amd_video::UvdClockRoutine::Rs780);
  CHECK(!uvd_clock_routine(AmdR600Chip::for_tests(Family::RS780, 0x9616, true, false, false), &r));   // 1.2: no UVD on this id
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV770, 0x9440), &r) && r == amd_video::UvdClockRoutine::Rv770);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV730, 0x9490), &r) && r == amd_video::UvdClockRoutine::Rv770);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV710, 0x9540), &r) && r == amd_video::UvdClockRoutine::Rv770);
  CHECK(uvd_clock_routine(AmdR600Chip::for_tests(Family::RV740, 0x94B3), &r) && r == amd_video::UvdClockRoutine::Evergreen);
  // 15.5 step 6: RV670 up to (not including) RS780 shift.
  CHECK(!uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RV610, 0x94C1)));
  CHECK(!uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RV630, 0x9589)));
  CHECK(uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RV670, 0x9501)));
  CHECK(uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RV620, 0x95C0)));
  CHECK(uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RV635, 0x9591)));
  CHECK(!uvd_fb_div_shift(AmdR600Chip::for_tests(Family::RS780, 0x9610, true, false, false)));
}

// VCLK = DCLK = 100 MHz from 27 MHz on R6xx: reference divider 4 (factor 5), the lowest VCO 500 MHz divides exactly by 5, feedback
// 50000 x 5 / 2700 = 92; the length fields of 5 are HILEN 2, LOLEN 3.
void test_rv610() {
  Board b(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  AmdR600UvdClocks clocks(b.mmio, kCrystal);
  CHECK(clocks.present());
  CHECK(clocks.set(10000, 10000) == amd_video::ClockStatus::Ok);
  const uint32_t cntl = b.reg(kR6Cntl), cntl2 = b.reg(kR6Cntl2);
  CHECK(((cntl >> 4) & 0xFFF) == 93);                      // 92 | 1
  CHECK(((cntl >> 16) & 0x3F) == 4);
  CHECK((cntl & (kReset | kSleep | kBypass | kCtlReq)) == 0);
  CHECK((cntl & (1u << 29)) == 0);                          // REFCLK_SRC_SEL only from RS780
  CHECK((cntl2 & 0xFFFF) == 0x3232);
  CHECK((cntl2 & (3u << 16)) == (3u << 16));                // DIVEN, DIVEN2
  CHECK((cntl2 & kSrcSel) == kSrcPll);
  CHECK(b.bar.writes_to(kMacro).empty());
  // The bypass sources came first, the PLL sources last.
  const std::vector<uint64_t> sel = b.bar.writes_to(kR6Cntl2);
  CHECK(!sel.empty() && (sel.front() & kSrcSel) == kSrcBypass && (sel.back() & kSrcSel) == kSrcPll);
  CHECK(b.time.total_delay_us() >= 15'000 + 15'000 + 100'000);
  CHECK(clocks.vclk() == 10000 && clocks.dclk() == 10000);
  CHECK(clocks.set_uvd_clocks(0, 0));
  CHECK((b.reg(kR6Cntl) & kSleep) != 0);
  CHECK(clocks.vclk() == 0);
}

void test_rv670_and_rs780() {
  Board b(AmdR600Chip::for_tests(Family::RV670, 0x9501));
  AmdR600UvdClocks clocks(b.mmio, kCrystal);
  CHECK(clocks.set(10000, 10000) == amd_video::ClockStatus::Ok);
  CHECK(((b.reg(kR6Cntl) >> 4) & 0xFFF) == 46);           // 92 >> 1
  Board igp(AmdR600Chip::for_tests(Family::RS780, 0x9610, true, false, false));
  AmdR600UvdClocks rs(igp.mmio, kCrystal);
  CHECK(rs.set(10000, 10000) == amd_video::ClockStatus::Ok);
  CHECK(((igp.reg(kR6Cntl) >> 4) & 0xFFF) == 93);
  CHECK((igp.reg(kR6Cntl) & (1u << 29)) != 0);
  const std::vector<uint64_t> macro = igp.bar.writes_to(kMacro);
  CHECK(macro.size() == 2 && (macro[0] & 2) != 0 && (macro[1] & 2) == 0);   // bypass on, then off again
  // A 100 MHz reference selects divider 34 (factor 35): 50000 x 35 / 10000 = 175.
  Board fast(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  AmdR600UvdClocks f(fast.mmio, 10000);
  CHECK(f.set(10000, 10000) == amd_video::ClockStatus::Ok);
  CHECK(((fast.reg(kR6Cntl) >> 16) & 0x3F) == 34 && ((fast.reg(kR6Cntl) >> 4) & 0xFFF) == 175);
}

// RV770: factor 43663 / 2700 at 500 MHz = 808574, | 1; post dividers 5 - 1 = 4 (HILEN 2, LOLEN 2); bit 0 of _3 cleared at the end.
void test_rv770() {
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  AmdR600UvdClocks clocks(b.mmio, kCrystal);
  CHECK(clocks.set(10000, 10000) == amd_video::ClockStatus::Ok);
  const std::vector<uint64_t> fb = b.bar.writes_to(kR7Cntl3);
  bool saw_start = false, saw_divider = false;
  for (uint64_t v : fb) {
    saw_start |= (v & 0x1FFFFFF) == 0x50000;
    saw_divider |= (v & 0x1FFFFFF) == 808575;
  }
  CHECK(saw_start && saw_divider);
  CHECK((b.reg(kR7Cntl3) & 1) == 0);
  CHECK(((b.reg(kR7Cntl) >> 16) & 0x3F) == 1);
  CHECK((b.reg(kR7Cntl2) & 0xFFFF) == 0x2222);
  CHECK((b.reg(kR7Cntl2) & kSrcSel) == kSrcPll);
  CHECK((b.reg(kR7Cntl) & (kReset | kBypass)) == 0);
  CHECK(b.bar.writes_to(kR6Cntl).empty());
}

// RV740 through the Evergreen routine: VCO 1250 MHz divides 125 MHz exactly by 10; feedback 125000 x 16384 / 2700 = 758518.
void test_rv740() {
  Board b(AmdR600Chip::for_tests(Family::RV740, 0x94B3));
  AmdR600UvdClocks clocks(b.mmio, kCrystal);
  CHECK(clocks.set(12500, 12500) == amd_video::ClockStatus::Ok);
  CHECK((b.reg(kR7Cntl3) & 0x1FFFFFF) == 758518);
  CHECK((b.reg(kR7Cntl2) & 0x7F) == 10 && ((b.reg(kR7Cntl2) >> 8) & 0x7F) == 10);
  CHECK((b.reg(kR7Cntl2) & kSrcSel) == kSrcPll);
  CHECK(((b.reg(kR7Cntl) >> 16) & 0x3F) == 0);
}

void test_failures() {
  Board deaf(AmdR600Chip::for_tests(Family::RV610, 0x94C1), false);
  AmdR600UvdClocks clocks(deaf.mmio, kCrystal);
  CHECK(clocks.set(10000, 10000) == amd_video::ClockStatus::HandshakeTimeout);
  CHECK(!clocks.set_uvd_clocks(10000, 10000));
  CHECK(clocks.vclk() == 0 && clocks.dclk() == 0);
  CHECK((deaf.reg(kR6Cntl) & kCtlReq) == 0);              // the request is withdrawn on the timeout
  CHECK((deaf.reg(kR6Cntl2) & kSrcSel) == kSrcBypass);     // left on the bypass clock

  Board none(AmdR600Chip::for_tests(Family::R600, 0x9400));
  AmdR600UvdClocks no(none.mmio, kCrystal);
  CHECK(!no.present());
  CHECK(no.set(10000, 10000) == amd_video::ClockStatus::BadConfig);
  CHECK(none.bar.writes().empty());

  Board noref(AmdR600Chip::for_tests(Family::RV710, 0x9540));
  AmdR600UvdClocks z(noref.mmio, 0);
  CHECK(z.set(10000, 10000) == amd_video::ClockStatus::BadConfig);
  CHECK(noref.bar.writes().empty());

  Board dead(AmdR600Chip::for_tests(Family::RV730, 0x9490));
  dead.bar.set_dead(true);
  AmdR600UvdClocks d(dead.mmio, kCrystal);
  CHECK(d.set(10000, 10000) != amd_video::ClockStatus::Ok);   // all-ones is never an acknowledge

  Board wide(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  AmdR600UvdClocks w(wide.mmio, kCrystal);
  CHECK(w.set(1, 10000) == amd_video::ClockStatus::NoDividers);   // 10 kHz needs a post divider far above 30
}

void test_threads() {
  Board b(AmdR600Chip::for_tests(Family::RV710, 0x9540));
  AmdR600UvdClocks clocks(b.mmio, kCrystal);
  std::vector<std::thread> threads;
  int failures = 0;
  std::mutex m;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 5; ++i) {
        const uint32_t v = (i + t) % 2 ? 10000 : 0;
        if (clocks.set(v, v) != amd_video::ClockStatus::Ok) {
          std::lock_guard<std::mutex> g(m);
          ++failures;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0);
  CHECK(clocks.vclk() == clocks.dclk());
}

}  // namespace

int main() {
  test_reference();
  test_routines();
  test_rv610();
  test_rv670_and_rs780();
  test_rv770();
  test_rv740();
  test_failures();
  test_threads();
  if (g_failed) {
    printf("AmdR600ClocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600ClocksTest: all passed\n");
  return 0;
}
