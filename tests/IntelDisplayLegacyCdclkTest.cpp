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

// Changing the CDCLK (DisplayLegacy.md section 7.5) against register, pcode, Punit, CCK and Bunit models: the Broadwell pcode
// handshake and FCLK switch with the exact LCPLL_CTL write order, CDCLK_FREQ and the voltage level; the Valleyview Punit guarantee,
// the CCK divider for 400 MHz, BISOC and the PFI credits; Cherryview's 5-bit level; and every failure path (pcode error, LCPLL not in
// use, FCLK switch stuck, Punit or CCK not following, sideband failures, invalid values, missing sideband, wrong platform).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCdclk.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::Rig;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

constexpr uint32_t kLcpllCtl = 0x130040;
constexpr uint32_t kCdclkFreq = 0x46200;
constexpr uint32_t kGciControl = 0x18650C;
constexpr uint32_t kFclk = 1u << 21, kFclkDone = 1u << 19, kLock = 1u << 30;
constexpr uint8_t kPunit = 0x04, kCck = 0x14, kBunit = 0x03;

// LCPLL_CTL: FCLK_DONE follows the FCLK request unless frozen.
static void model_lcpll(Rig& rig, const bool* frozen) {
  rig.mmio.define(kLcpllCtl).on_write([&rig, frozen](uint64_t v) {
    if (*frozen) return;
    rig.mmio.poke(kLcpllCtl, (v & kFclk) ? (v | kFclkDone) : (v & ~uint64_t{kFclkDone}));
  });
}

static std::vector<uint32_t> lcpll_writes(const Rig& rig) {
  std::vector<uint32_t> out;
  for (const auto& w : rig.mmio.writes()) {
    if (w.offset == kLcpllCtl) out.push_back(static_cast<uint32_t>(w.value));
  }
  return out;
}

static void test_broadwell() {
  // A change from 450000 (field 0) to 540000: pcode 0x18, FCLK on, field 1, FCLK off, CDCLK_FREQ 539, pcode 0x17 level 1.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    bool frozen = false;
    model_lcpll(rig, &frozen);
    rig.mmio.poke(kLcpllCtl, kLock);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::Ok);
    const auto pcode = rig.boxes.pcode_requests();
    CHECK(pcode.size() == 2 && pcode[0].command == 0x18 && pcode[0].data0 == 0 && pcode[1].command == 0x17 && pcode[1].data0 == 1);
    CHECK(lcpll_writes(rig) == std::vector<uint32_t>{kLock | kFclk, kLock | kFclk | kFclkDone | (1u << 26), kLock | kFclkDone | (1u << 26)});
    CHECK(rig.mmio.peek(kCdclkFreq) == 539 && (rig.mmio.peek(kLcpllCtl) & ((3u << 26) | kFclk | kFclkDone)) == (1u << 26));
  }
  // Every Broadwell value: field, CDCLK_FREQ (337500 rounds to 338 MHz) and level.
  struct Case {
    uint32_t cdclk, field, freq;
    uint8_t level;
  };
  for (const Case& c : {Case{337500, 2, 337, 2}, Case{450000, 0, 449, 0}, Case{540000, 1, 539, 1}, Case{675000, 3, 674, 3}}) {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    bool frozen = false;
    model_lcpll(rig, &frozen);
    rig.mmio.poke(kLcpllCtl, kLock | (3u << 26));
    CHECK(set_cdclk(rig.io, CdclkChoice{c.cdclk, c.level}, 0) == DisplayStatus::Ok);
    CHECK(((rig.mmio.peek(kLcpllCtl) >> 26) & 3) == c.field && rig.mmio.peek(kCdclkFreq) == c.freq);
    CHECK(rig.boxes.pcode_requests().back().data0 == c.level);
  }
  // Values Broadwell cannot run, and a level that does not match the clock.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.poke(kLcpllCtl, kLock);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 0}, 0) == DisplayStatus::InvalidArgument);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 3}, 0) == DisplayStatus::InvalidArgument);
    CHECK(rig.boxes.pcode_requests().empty() && rig.mmio.writes().empty());
  }
  // LCPLL not the CDCLK source (already on FCLK, or the PLL disabled): nothing is sent or written.
  for (uint32_t state : {kLock | kFclk, 1u << 31, 0u, kLock | (1u << 22)}) {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.poke(kLcpllCtl, state);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::WrongState);
    CHECK(rig.boxes.pcode_requests().empty() && rig.mmio.writes().empty());
  }
  // Pcode refuses the change request: the clock is not touched.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.poke(kLcpllCtl, kLock);
    rig.boxes.set_pcode_error(0x01);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::SidebandFailed);
    CHECK(lcpll_writes(rig).empty() && rig.mmio.peek(kCdclkFreq) == 0);
  }
  // Pcode never answers.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.poke(kLcpllCtl, kLock);
    rig.boxes.pcode_never_completes(true);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::SidebandFailed);
    CHECK(lcpll_writes(rig).empty());
  }
  // The FCLK switch never completes: back to the LCPLL, the frequency unchanged, pcode told the current level (450000 → 0).
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    bool frozen = true;
    model_lcpll(rig, &frozen);
    rig.mmio.poke(kLcpllCtl, kLock);
    CHECK(set_cdclk(rig.io, CdclkChoice{675000, 3}, 0) == DisplayStatus::Timeout);
    CHECK(lcpll_writes(rig) == std::vector<uint32_t>{kLock | kFclk, kLock});
    const auto pcode = rig.boxes.pcode_requests();
    CHECK(pcode.size() == 2 && pcode[1].command == 0x17 && pcode[1].data0 == 0 && rig.mmio.peek(kCdclkFreq) == 0);
  }
  // FCLK_DONE does not clear after the switch back: the sequence still finishes, Timeout is reported.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.define(kLcpllCtl).on_write([&rig](uint64_t v) {
      if (v & kFclk) rig.mmio.poke(kLcpllCtl, v | kFclkDone);
      else rig.mmio.poke(kLcpllCtl, v | kFclkDone);   // stuck done bit
    });
    rig.mmio.poke(kLcpllCtl, kLock);
    CHECK(set_cdclk(rig.io, CdclkChoice{337500, 2}, 0) == DisplayStatus::Timeout);
    CHECK(rig.mmio.peek(kCdclkFreq) == 337 && rig.boxes.pcode_requests().back().data0 == 2);
  }
  // Without a sideband.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, false, false, false);
    rig.mmio.poke(kLcpllCtl, kLock);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::NoSideband);
  }
  // The device is gone.
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    rig.mmio.poke(kLcpllCtl, 0xFFFFFFFFu);
    CHECK(set_cdclk(rig.io, CdclkChoice{540000, 1}, 0) == DisplayStatus::DeviceGone);
  }
}

// Punit DSPSSPM: the status field follows the guarantee field (Valleyview 15:14 → 31:30, Cherryview 12:8 → 28:24) unless stuck; CCK
// display clock control: the status (12:8) follows the divider (4:0) unless stuck.
struct VlvModel {
  bool punit_stuck = false;
  bool cck_stuck = false;
};

static void model_vlv(Rig& rig, bool cherryview, const VlvModel* model) {
  rig.boxes.on_iosf_write([&rig, cherryview, model](uint8_t port, uint32_t address, uint32_t value) {
    if (port == kPunit && address == 0x36 && !model->punit_stuck) {
      const uint32_t next = cherryview ? (value & ~(0x1Fu << 24)) | (((value >> 8) & 0x1F) << 24)
                                       : (value & ~(3u << 30)) | (((value >> 14) & 3) << 30);
      rig.boxes.set_iosf(kPunit, 0x36, next);
    } else if (port == kCck && address == 0x6B && !model->cck_stuck) {
      rig.boxes.set_iosf(kCck, 0x6B, (value & ~(0x1Fu << 8)) | ((value & 0x1F) << 8));
    }
  });
}

static void test_valleyview() {
  // VCO 1600000 (fuse 1): freq_320 = 320000. CZ clock 200000 (status 15).
  auto setup = [](Rig& rig) {
    rig.boxes.set_iosf(kCck, 0x08, 1);
    rig.boxes.set_iosf(kCck, 0x62, 15u << 8);
    rig.boxes.set_iosf(kCck, 0x6B, 9u << 8 | 9u);
    rig.boxes.set_iosf(kPunit, 0x36, 0x00000003u);   // a pipe power field that must survive
    rig.boxes.set_iosf(kBunit, 0x11, 0xFFFFFF80u | 12u);
  };
  // 400000: level 2, CCK divider round(3200000 / 400000) - 1 = 7, BISOC 18, PFI 15 (CDCLK >= CZ).
  {
    Rig rig(Platform::Valleyview);
    VlvModel model;
    model_vlv(rig, false, &model);
    setup(rig);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 2}, 1600000) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kPunit, 0x36) == (0x80000000u | (2u << 14) | 3u));
    CHECK((rig.boxes.iosf(kCck, 0x6B) & 0x1F) == 7);
    CHECK(rig.boxes.iosf(kBunit, 0x11) == (0xFFFFFF80u | 18u));
    std::vector<uint32_t> gci;
    for (const auto& w : rig.mmio.writes()) {
      if (w.offset == kGciControl) gci.push_back(static_cast<uint32_t>(w.value));
    }
    CHECK(gci == std::vector<uint32_t>{(1u << 14) | 0u, (1u << 14) | (7u << 28) | (1u << 27)});
  }
  // 266667: level 1, no CCK write, BISOC 12, PFI default 8 (CDCLK >= CZ 200000 still: 15).
  {
    Rig rig(Platform::Valleyview);
    VlvModel model;
    model_vlv(rig, false, &model);
    setup(rig);
    rig.boxes.set_iosf(kCck, 0x62, 7u << 8);   // CZ 400000 now: CDCLK below it, default credits
    CHECK(set_cdclk(rig.io, CdclkChoice{266667, 1}, 1600000) == DisplayStatus::Ok);
    CHECK(((rig.boxes.iosf(kPunit, 0x36) >> 14) & 3) == 1);
    bool cck_written = false;
    for (const auto& r : rig.boxes.iosf_requests()) cck_written |= r.port == kCck && r.opcode == 0x07;
    CHECK(!cck_written);
    CHECK((rig.boxes.iosf(kBunit, 0x11) & 0x7F) == 12);
    CHECK(rig.mmio.peek(kGciControl) == ((1u << 14) | (1u << 27)));
  }
  // Values not in the choice rules, a level that does not match, no VCO.
  {
    Rig rig(Platform::Valleyview);
    CHECK(set_cdclk(rig.io, CdclkChoice{333333, 2}, 1600000) == DisplayStatus::InvalidArgument);   // freq_320 is 320000 here
    CHECK(set_cdclk(rig.io, CdclkChoice{320000, 1}, 1600000) == DisplayStatus::InvalidArgument);
    CHECK(set_cdclk(rig.io, CdclkChoice{320000, 2}, 0) == DisplayStatus::InvalidArgument);
    CHECK(rig.boxes.iosf_requests().empty());
  }
  // VCO 2000000: freq_320 = 333333.
  {
    Rig rig(Platform::Valleyview);
    VlvModel model;
    model_vlv(rig, false, &model);
    setup(rig);
    CHECK(set_cdclk(rig.io, CdclkChoice{333333, 2}, 2000000) == DisplayStatus::Ok);
  }
  // The Punit does not follow: Timeout after 50 ms, nothing after the Punit step.
  {
    Rig rig(Platform::Valleyview);
    VlvModel model;
    model.punit_stuck = true;
    model_vlv(rig, false, &model);
    setup(rig);
    const uint64_t start = rig.time.now_us();
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 2}, 1600000) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 50000);
    CHECK((rig.boxes.iosf(kBunit, 0x11) & 0x7F) == 12 && rig.mmio.peek(kGciControl) == 0);
  }
  // The CCK does not follow: Timeout, BISOC untouched.
  {
    Rig rig(Platform::Valleyview);
    VlvModel model;
    model.cck_stuck = true;
    model_vlv(rig, false, &model);
    setup(rig);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 2}, 1600000) == DisplayStatus::Timeout);
    CHECK((rig.boxes.iosf(kBunit, 0x11) & 0x7F) == 12);
  }
  // The sideband stays busy.
  {
    Rig rig(Platform::Valleyview);
    setup(rig);
    rig.boxes.hold_iosf_busy(true);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 2}, 1600000) == DisplayStatus::SidebandFailed);
  }
  // No sideband.
  {
    Rig rig(Platform::Valleyview, Pch::None, false, false, false);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 2}, 1600000) == DisplayStatus::NoSideband);
    CHECK(program_pfi_credits(rig.io, 400000, 1600000) == DisplayStatus::NoSideband);
  }
}

static void test_cherryview() {
  // VCO 1600000: 320000 → level round(3200000 / 320000) - 1 = 9; 266667 → 11; 200000 → 15. CZ 320000 (status 9).
  struct Case {
    uint32_t cdclk;
    uint8_t level;
    uint32_t credits;
  };
  for (const Case& c : {Case{320000, 9, 9u << 28}, Case{266667, 11, 4u << 28}, Case{200000, 15, 4u << 28}}) {
    Rig rig(Platform::Cherryview);
    VlvModel model;
    model_vlv(rig, true, &model);
    rig.boxes.set_iosf(kCck, 0x62, 9u << 8);
    rig.boxes.set_iosf(kPunit, 0x36, 0x00030003u);
    CHECK(set_cdclk(rig.io, CdclkChoice{c.cdclk, c.level}, 1600000) == DisplayStatus::Ok);
    CHECK(((rig.boxes.iosf(kPunit, 0x36) >> 8) & 0x1F) == c.level && (rig.boxes.iosf(kPunit, 0x36) & 0x00030003u) == 0x00030003u);
    CHECK(rig.mmio.peek(kGciControl) == ((1u << 14) | c.credits | (1u << 27)));
    bool bunit = false;
    for (const auto& r : rig.boxes.iosf_requests()) bunit |= r.port == kBunit || (r.port == kCck && r.opcode == 0x07);
    CHECK(!bunit);
  }
  {
    Rig rig(Platform::Cherryview);
    CHECK(set_cdclk(rig.io, CdclkChoice{400000, 7}, 1600000) == DisplayStatus::InvalidArgument);   // 400 MHz is Valleyview only
    CHECK(set_cdclk(rig.io, CdclkChoice{320000, 2}, 1600000) == DisplayStatus::InvalidArgument);
  }
  {
    Rig rig(Platform::Cherryview);
    VlvModel model;
    model.punit_stuck = true;
    model_vlv(rig, true, &model);
    CHECK(set_cdclk(rig.io, CdclkChoice{320000, 9}, 1600000) == DisplayStatus::Timeout);
    CHECK(rig.mmio.peek(kGciControl) == 0);
  }
}

static void test_pfi_and_platforms() {
  CHECK(cdclk::pfi_credit(8) == 0 && cdclk::pfi_credit(15) == (7u << 28) && reg::kPfiCredit63 == (9u << 28));
  const Optional<cdclk::PfiWrites> vlv_low = cdclk::pfi_writes(Platform::Valleyview, 266667, 400000);
  CHECK(vlv_low.has_value() && vlv_low->first == (1u << 14) && vlv_low->second == ((1u << 14) | (1u << 27)));
  const Optional<cdclk::PfiWrites> chv_high = cdclk::pfi_writes(Platform::Cherryview, 320000, 320000);
  CHECK(chv_high.has_value() && chv_high->first == ((1u << 14) | (4u << 28)) && chv_high->second == ((1u << 14) | (9u << 28) | (1u << 27)));
  CHECK(!cdclk::pfi_writes(Platform::Broadwell, 450000, 0).has_value());
  CHECK(cdclk::cdclk_freq_value(337500) == 337 && cdclk::cdclk_freq_value(675000) == 674);
  CHECK(cdclk::bisoc_value(400000) == 18 && cdclk::bisoc_value(320000) == 12);
  for (Platform p : {Platform::Haswell, Platform::IvyBridge, Platform::G45, Platform::I830}) {
    Rig rig(p);
    CHECK(set_cdclk(rig.io, CdclkChoice{450000, 0}, 0) == DisplayStatus::WrongPlatform);
    CHECK(program_pfi_credits(rig.io, 450000, 0) == DisplayStatus::WrongPlatform);
    CHECK(rig.mmio.writes().empty());
  }
}

int main() {
  test_broadwell();
  test_valleyview();
  test_cherryview();
  test_pfi_and_platforms();
  if (g_failed) {
    printf("IntelDisplayLegacyCdclkTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyCdclkTest: all passed\n");
  return 0;
}
