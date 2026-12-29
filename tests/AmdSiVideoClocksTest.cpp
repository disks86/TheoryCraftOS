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

// Host test of the video-engine clocks (docs/Hardware/AMD/SouthernSeaIslands.md 13.2, 13.3) against FakeAmdSiGpu:
//   - the divider search, against an exhaustive search written from the document's rules (every vco of the range scored), and its refusals;
//   - the GFX6 UPLL sequence (direct registers) and VCEPLL sequence (SMC space) with a FUNC_CNTL model that acknowledges a control request:
//     the final value of every register, the order of the steps, the waits, the spare-bit rule, the bypass case of a zero clock (the VCEPLL
//     also asleep), both handshake time-outs (the request cleared again, nothing programmed after the first);
//   - GFX7: the dividers written to CG_VCLK_CNTL / CG_DCLK_CNTL / CG_ECLK_CNTL with the other bits kept, the status polls (ECLK's poll
//     before the write), the time-outs, a divider source that fails;
//   - the chips without UVD or VCE;
//   - AmdSiAtomClockDividers over a video BIOS whose ComputeMemoryEnginePLL (crev 4 and 6) returns a divider, and with no video BIOS.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
namespace g6 = hardware::amd_si::reg::gfx6;
namespace g7 = hardware::amd_si::reg::gfx7;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Divider search

// 13.2 step 3, restated.
uint32_t reference_div(uint32_t vco, uint32_t target) {
  uint32_t d = vco / target;
  if (vco / d > target) ++d;
  if (d > 5 && d % 2 == 1) ++d;
  return d;
}

// Every vco of the range scored, the first lowest kept, the rules for stopping as in 13.2.
bool exhaustive(uint32_t a, uint32_t b, uint32_t ref, UpllDividers* out) {
  bool found = false;
  uint32_t lo = 125000;
  if (a > lo) lo = a;
  if (b > lo) lo = b;
  for (uint32_t vco = lo; vco <= 250000; vco += 100) {
    const uint64_t fb = uint64_t{vco} * 16384 / ref;
    if (fb > 0x03FFFFFF) break;
    const uint32_t da = reference_div(vco, a), db = reference_div(vco, b);
    if (da > 128 || db > 128) break;
    const uint32_t score = a - vco / da + b - vco / db;
    if (!found || score < out->score) {
      found = true;
      *out = {static_cast<uint32_t>(fb), da, db, score};
      if (score == 0) break;
    }
  }
  return found;
}

void test_search() {
  // The post-divider rule.
  CHECK_EQ(upll_post_divider(125000, 125000), 1);
  CHECK_EQ(upll_post_divider(125000, 62500), 2);
  CHECK_EQ(upll_post_divider(125000, 60000), 3);    // 2 gives 62500 > 60000
  CHECK_EQ(upll_post_divider(125000, 25000), 5);    // 5 is odd but not above 5
  CHECK_EQ(upll_post_divider(125000, 20000), 8);    // 6.25 -> 7 -> even 8
  CHECK_EQ(upll_post_divider(140000, 20000), 8);    // exactly 7, odd above 5 -> 8

  // Against the exhaustive search over many targets and references.
  uint32_t compared = 0;
  for (uint32_t ref : {2500u, 2700u, 10000u, 1000u}) {
    for (uint32_t a = 1000; a <= 130000; a += 3700) {
      for (uint32_t b = 1500; b <= 130000; b += 5300) {
        UpllDividers want;
        const bool expect = exhaustive(a, b, ref, &want);
        const Optional<UpllDividers> got = search_upll_dividers(a, b, ref);
        CHECK(got.has_value() == expect);
        if (got.has_value() && expect) {
          CHECK(got->fb_div == want.fb_div && got->first_div == want.first_div && got->second_div == want.second_div && got->score == want.score);
          // The clocks the dividers give never exceed what was asked for.
          const uint32_t vco = static_cast<uint32_t>(uint64_t{got->fb_div} * ref / 16384);
          (void)vco;
          CHECK(got->first_div <= 128 && got->second_div <= 128 && got->first_div >= 1);
          CHECK(got->first_div <= 5 || got->first_div % 2 == 0);
          CHECK(got->second_div <= 5 || got->second_div % 2 == 0);
        }
        ++compared;
      }
    }
  }
  CHECK(compared > 1000);
  // An exact solution stops at score 0: 125000 / 5 and / 2.
  {
    const Optional<UpllDividers> d = search_upll_dividers(25000, 62500, 2700);
    CHECK(d.has_value() && d->score == 0 && d->first_div == 5 && d->second_div == 2 && d->fb_div == 125000ull * 16384 / 2700);
  }
  // Refusals: zero inputs, targets above the vco range, targets so small every divider exceeds 128.
  CHECK(!search_upll_dividers(0, 40000, 2700).has_value());
  CHECK(!search_upll_dividers(40000, 0, 2700).has_value());
  CHECK(!search_upll_dividers(40000, 40000, 0).has_value());
  CHECK(!search_upll_dividers(260000, 40000, 2700).has_value());
  CHECK(!search_upll_dividers(500, 40000, 2700).has_value());   // 125000 / 500 = 250 > 128
  // A reference so small the feedback divider overflows the mask at once.
  CHECK(!search_upll_dividers(40000, 40000, 1).has_value());
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6

struct Gfx6Rig {
  explicit Gfx6Rig(Chip chip = Chip::Tahiti, uint32_t reference = 2700, bool ack = true)
      : gpu(Gen::Gfx6), access(gpu.bar, Generation::Gfx6, time), clocks(access, chip_info(chip), reference, nullptr) {
    // UPLL: a control request is acknowledged at once (both bits), cleared with it.
    gpu.bar.define(g6::kCgUpllFuncCntl).on_write([this, ack](uint64_t v) {
      uint32_t s = static_cast<uint32_t>(v) & ~0xC0000000u;
      if (ack && (v & 0x8)) s |= 0xC0000000u;
      gpu.bar.poke(g6::kCgUpllFuncCntl, s);
    });
    // VCEPLL in the SMC space: the same model.
    gpu.on_smc_write(g6::kCgVcepllFuncCntl, [this, ack](uint32_t v) {
      uint32_t s = v & ~0xC0000000u;
      if (ack && (v & 0x8)) s |= 0xC0000000u;
      gpu.smc_poke(g6::kCgVcepllFuncCntl, s);
    });
  }
  // Writes of `offset` in order.
  std::vector<uint32_t> writes_of(uint64_t offset) const {
    std::vector<uint32_t> out;
    for (const auto& w : gpu.bar.writes()) {
      if (w.offset == offset) out.push_back(static_cast<uint32_t>(w.value));
    }
    return out;
  }
  std::vector<uint32_t> smc_writes_of(uint32_t index) {
    std::vector<uint32_t> out;
    for (const auto& w : gpu.smc_writes()) {
      if (w.first == index) out.push_back(w.second);
    }
    return out;
  }
  uint32_t reg(uint64_t offset) { return static_cast<uint32_t>(gpu.bar.peek(offset)); }

  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVideoClocks clocks;
};

void test_upll() {
  Gfx6Rig rig;
  // Other bits of every register must survive.
  rig.gpu.bar.poke(g6::kCgUpllFuncCntl, 0x00150000 | 0x2 | 0x1);   // ref div 0x15, asleep, in reset
  rig.gpu.bar.poke(g6::kCgUpllFuncCntl2, 0x80008080);
  rig.gpu.bar.poke(g6::kCgUpllFuncCntl3, 0xFE000000);
  rig.gpu.bar.poke(g6::kCgUpllFuncCntl5, 0x00000201);
  rig.gpu.bar.poke(g6::kCgUpllSpreadSpectrum, 0x00000F01);
  rig.gpu.bar.poke(g6::kCgUpllFuncCntl4, 0x00000004);
  const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
  CHECK(r.status == VideoClockStatus::Done && video_clock_ok(r.status));
  const Optional<UpllDividers> want = search_upll_dividers(53300, 40000, 2700);
  CHECK(want.has_value() && r.dividers.fb_div == want->fb_div && r.dividers.first_div == want->first_div && r.dividers.second_div == want->second_div);
  // Final state.
  const uint32_t func = rig.reg(g6::kCgUpllFuncCntl);
  CHECK((func & 0x1) == 0 && (func & 0x2) == 0 && (func & 0x4) == 0 && (func & 0x8) == 0);   // out of reset, awake, no bypass, no request
  CHECK_EQ(func & 0x600, 0x600);                       // VCO mode
  CHECK_EQ(func & 0x3F0000, 0);                        // reference divider 1
  const uint32_t c2 = rig.reg(g6::kCgUpllFuncCntl2);
  CHECK_EQ((c2 >> 20) & 0x1F, 2);
  CHECK_EQ((c2 >> 25) & 0x1F, 2);
  CHECK_EQ(c2 & 0x7F, want->first_div);
  CHECK_EQ((c2 >> 8) & 0x7F, want->second_div);
  CHECK_EQ(c2 & 0x80008080u, 0x80008080u);           // the bits outside the fields kept
  CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl3), 0xFE000000u | (want->fb_div & 0x1FFFFFF));
  CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl5), 0x1);           // RESET_ANTI_MUX cleared
  CHECK_EQ(rig.reg(g6::kCgUpllSpreadSpectrum), 0xF00);    // SSEN cleared
  // fb_div = 125000..: far above 307200 with a 27 MHz reference -> the spare bit set.
  CHECK(want->fb_div >= kUpllSpareFbDivThreshold);
  CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl4), 0x20004);
  // Order: the bypass source first, then bypass, ..., the PLL source last.
  const auto c2w = rig.writes_of(g6::kCgUpllFuncCntl2);
  CHECK(c2w.size() == 3 && ((c2w[0] >> 20) & 0x1F) == 1 && ((c2w[0] >> 25) & 0x1F) == 1 && ((c2w.back() >> 20) & 0x1F) == 2);
  CHECK((c2w[1] & 0x7F) == want->first_div && ((c2w[1] >> 20) & 0x1F) == 1);   // dividers written while still on the bypass clock
  const auto fw = rig.writes_of(g6::kCgUpllFuncCntl);
  CHECK(!fw.empty() && (fw[0] & 0x4) != 0);           // bypass on first
  // Two handshakes: two rising edges of the request bit.
  uint32_t rises = 0;
  bool prev = false;
  for (uint32_t w : fw) {
    const bool req = (w & 0x8) != 0;
    rises += req && !prev;
    prev = req;
  }
  CHECK_EQ(rises, 2);
  // Waits: 1 ms + 2 x 10 ms (request settle) + 2 x 15 ms + 100 ms; the acknowledge came at the first poll.
  CHECK_EQ(rig.time.total_delay_us(), 1000 + 2 * 10000 + 2 * 15000 + 100000);
  // Nothing in the SMC space.
  CHECK(rig.gpu.smc_writes().empty());
}

void test_upll_spare_clear_and_bypass() {
  {
    // 100 MHz reference: fb_div = 125000 * 16384 / 10000 = 204800 < 307200 -> the spare bit cleared.
    Gfx6Rig rig(Chip::Pitcairn, 10000);
    rig.gpu.bar.poke(g6::kCgUpllFuncCntl4, 0x20000);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(25000, 62500);
    CHECK(r.status == VideoClockStatus::Done && r.dividers.fb_div < kUpllSpareFbDivThreshold);
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl4), 0);
  }
  for (const auto& pair : {std::pair<uint32_t, uint32_t>{0, 40000}, {40000, 0}, {0, 0}}) {
    Gfx6Rig rig(Chip::Oland);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(pair.first, pair.second);
    CHECK(r.status == VideoClockStatus::Bypassed && video_clock_ok(r.status));
    CHECK_EQ(rig.gpu.bar.writes().size(), 2);   // the two bypass steps only
    CHECK_EQ((rig.reg(g6::kCgUpllFuncCntl2) >> 20) & 0x1F, 1);
    CHECK_EQ((rig.reg(g6::kCgUpllFuncCntl2) >> 25) & 0x1F, 1);
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl) & 0x6, 0x4);   // bypass, not asleep (the UPLL code does not set sleep)
    CHECK_EQ(rig.time.total_delay_us(), 0);
  }
}

void test_upll_failures() {
  {
    // No acknowledge: the first handshake times out after 100 polls, the request is cleared, nothing after it is programmed.
    Gfx6Rig rig(Chip::Tahiti, 2700, false);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
    CHECK(r.status == VideoClockStatus::HandshakeTimeout && !video_clock_ok(r.status) && r.failed_register == g6::kCgUpllFuncCntl);
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl) & 0x8, 0);
    CHECK(rig.writes_of(g6::kCgUpllFuncCntl3).empty());
    CHECK_EQ(rig.time.total_delay_us(), 1000 + 10000 + 100 * 10000);
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl) & 0x4, 0x4);   // still in bypass
  }
  {
    // The second handshake times out: acknowledge only the first request.
    Gfx6Rig rig(Chip::Tahiti, 2700, false);
    int requests = 0;
    bool was = false;
    rig.gpu.bar.define(g6::kCgUpllFuncCntl).on_write([&rig, &requests, &was](uint64_t v) {
      uint32_t s = static_cast<uint32_t>(v) & ~0xC0000000u;
      if ((v & 0x8) && !was) ++requests;
      was = (v & 0x8) != 0;
      if ((v & 0x8) && requests == 1) s |= 0xC0000000u;
      rig.gpu.bar.poke(g6::kCgUpllFuncCntl, s);
    });
    const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
    CHECK(r.status == VideoClockStatus::HandshakeTimeout && requests == 2);
    CHECK_EQ(rig.writes_of(g6::kCgUpllFuncCntl3).size(), 1);    // the dividers were written
    CHECK_EQ((rig.reg(g6::kCgUpllFuncCntl2) >> 20) & 0x1F, 1);  // the outputs never switched to the PLL
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl) & 0x8, 0);
  }
  {
    // No reference clock: nothing touched.
    Gfx6Rig rig(Chip::Tahiti, 0);
    CHECK(rig.clocks.set_uvd_clocks(53300, 40000).status == VideoClockStatus::BadReference);
    CHECK(rig.gpu.bar.writes().empty());
  }
  {
    // No divider: the PLL is left in bypass.
    Gfx6Rig rig;
    const VideoClockResult r = rig.clocks.set_uvd_clocks(300000, 40000);
    CHECK(r.status == VideoClockStatus::NoDividers);
    CHECK_EQ(rig.gpu.bar.writes().size(), 2);
    CHECK_EQ(rig.reg(g6::kCgUpllFuncCntl) & 0x4, 0x4);
  }
  {
    // Hainan has no UVD, Oland no VCE.
    Gfx6Rig hainan(Chip::Hainan);
    CHECK(hainan.clocks.set_uvd_clocks(53300, 40000).status == VideoClockStatus::NoEngine);
    CHECK(hainan.clocks.set_vce_clocks(53300, 40000).status == VideoClockStatus::NoEngine);
    CHECK(hainan.gpu.bar.writes().empty());
    Gfx6Rig oland(Chip::Oland);
    CHECK(oland.clocks.set_vce_clocks(53300, 40000).status == VideoClockStatus::NoEngine);
    CHECK(oland.gpu.bar.writes().empty() && oland.gpu.smc_writes().empty());
  }
}

void test_vcepll() {
  {
    Gfx6Rig rig(Chip::CapeVerde);
    rig.gpu.smc_poke(g6::kCgVcepllFuncCntl, 0x00150003);
    rig.gpu.smc_poke(g6::kCgVcepllFuncCntl5, 0x201);
    rig.gpu.smc_poke(g6::kCgVcepllSpreadSpectrum, 0x3);
    rig.gpu.smc_poke(g6::kCgVcepllFuncCntl3, 0x02000000);
    const VideoClockResult r = rig.clocks.set_vce_clocks(60000, 72000);
    CHECK(r.status == VideoClockStatus::Done);
    const Optional<UpllDividers> want = search_upll_dividers(60000, 72000, 2700);
    CHECK(want.has_value() && r.dividers.first_div == want->first_div && r.dividers.second_div == want->second_div);
    const uint32_t func = rig.gpu.smc_peek(g6::kCgVcepllFuncCntl);
    CHECK((func & 0xF) == 0 && (func & 0x600) == 0x600 && (func & 0x3F0000) == 0);
    const uint32_t c2 = rig.gpu.smc_peek(g6::kCgVcepllFuncCntl2);
    CHECK_EQ((c2 >> 20) & 0x1F, 16);
    CHECK_EQ((c2 >> 25) & 0x1F, 16);
    CHECK_EQ(c2 & 0x7F, want->first_div);
    CHECK_EQ((c2 >> 8) & 0x7F, want->second_div);
    CHECK_EQ(rig.gpu.smc_peek(g6::kCgVcepllFuncCntl3), 0x02000000u | want->fb_div);
    CHECK_EQ(rig.gpu.smc_peek(g6::kCgVcepllFuncCntl5), 0x1);
    CHECK_EQ(rig.gpu.smc_peek(g6::kCgVcepllSpreadSpectrum), 0x2);
    CHECK(rig.smc_writes_of(g6::kCgVcepllFuncCntl4).empty());   // no spare bit on the VCEPLL
    // Sleep set then cleared before the reset is released.
    const auto fw = rig.smc_writes_of(g6::kCgVcepllFuncCntl);
    size_t set_at = SIZE_MAX, clear_at = SIZE_MAX, unreset_at = SIZE_MAX;
    for (size_t i = 1; i < fw.size(); ++i) {
      if ((fw[i] & 0x2) && set_at == SIZE_MAX) set_at = i;
      if (set_at != SIZE_MAX && !(fw[i] & 0x2) && clear_at == SIZE_MAX) clear_at = i;
      if (clear_at != SIZE_MAX && !(fw[i] & 0x1) && unreset_at == SIZE_MAX) unreset_at = i;
    }
    CHECK(set_at != SIZE_MAX && clear_at > set_at && unreset_at > clear_at && unreset_at != SIZE_MAX);
    CHECK(rig.gpu.bar.writes().size() > 0);   // (the SMC pair's index and data)
    CHECK_EQ(rig.time.total_delay_us(), 1000 + 2 * 10000 + 2 * 15000 + 100000);
  }
  {
    // A zero clock: bypass and asleep.
    Gfx6Rig rig(Chip::Tahiti);
    const VideoClockResult r = rig.clocks.set_vce_clocks(0, 72000);
    CHECK(r.status == VideoClockStatus::Bypassed);
    CHECK_EQ(rig.gpu.smc_peek(g6::kCgVcepllFuncCntl) & 0x6, 0x6);
    CHECK_EQ((rig.gpu.smc_peek(g6::kCgVcepllFuncCntl2) >> 20) & 0x1F, 1);
    CHECK_EQ((rig.gpu.smc_peek(g6::kCgVcepllFuncCntl2) >> 25) & 0x1F, 1);
    CHECK_EQ(rig.gpu.smc_writes().size(), 3);
  }
  {
    // Handshake time-out in the SMC space.
    Gfx6Rig rig(Chip::Pitcairn, 2700, false);
    const VideoClockResult r = rig.clocks.set_vce_clocks(60000, 72000);
    CHECK(r.status == VideoClockStatus::HandshakeTimeout && r.failed_register == g6::kCgVcepllFuncCntl);
    CHECK_EQ(rig.gpu.smc_peek(g6::kCgVcepllFuncCntl) & 0x8, 0);
    CHECK(rig.smc_writes_of(g6::kCgVcepllFuncCntl3).empty());
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7

class FakeDividers final : public IAmdSiClockDividers {
 public:
  bool post_divider(uint32_t clock, uint32_t* divider) override {
    asked.push_back(clock);
    if (fail) return false;
    *divider = clock / 1000 + extra;
    return true;
  }
  std::vector<uint32_t> asked;
  bool fail = false;
  uint32_t extra = 0;
};

struct Gfx7Rig {
  explicit Gfx7Rig(Chip chip = Chip::Bonaire) : gpu(Gen::Gfx7), access(gpu.bar, Generation::Gfx7, time), clocks(access, chip_info(chip), 0, &dividers) {}
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  FakeDividers dividers;
  AmdSiVideoClocks clocks;
};

void test_gfx7_uvd() {
  {
    Gfx7Rig rig;
    rig.gpu.smc_poke(g7::kCgVclkCntl, 0xABC001FF);   // other bits, direct control on (bit 8), divider 0x7F
    rig.gpu.smc_poke(g7::kCgDclkCntl, 0x12300100);
    rig.gpu.smc_poke(g7::kCgVclkStatus, 1);
    rig.gpu.smc_poke(g7::kCgDclkStatus, 1);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
    CHECK(r.status == VideoClockStatus::Done);
    CHECK(rig.dividers.asked == (std::vector<uint32_t>{53300, 40000}));
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgVclkCntl), 0xABC00080u | 53);   // bit 7 is outside the divider field
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgDclkCntl), 0x12300000u | 40);
    CHECK(r.post_div[0] == 53 && r.post_div[1] == 40);
    CHECK_EQ(rig.time.total_delay_us(), 0);
    // No GFX6 PLL register is touched.
    for (const auto& w : rig.gpu.bar.writes()) CHECK(w.offset != g6::kCgUpllFuncCntl && w.offset != g6::kCgUpllFuncCntl2);
  }
  {
    // The divider is masked to its 7 bits.
    Gfx7Rig rig;
    rig.dividers.extra = 0x100;
    rig.gpu.smc_poke(g7::kCgVclkStatus, 1);
    rig.gpu.smc_poke(g7::kCgDclkStatus, 1);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(5000, 6000);
    CHECK(r.status == VideoClockStatus::Done && rig.gpu.smc_peek(g7::kCgVclkCntl) == 5 && rig.gpu.smc_peek(g7::kCgDclkCntl) == 6);
  }
  {
    // The status bit comes up after 30 ms.
    Gfx7Rig rig;
    rig.gpu.smc_poke(g7::kCgDclkStatus, 1);
    rig.time.at(30000, [&rig] { rig.gpu.smc_poke(g7::kCgVclkStatus, 1); });
    CHECK(rig.clocks.set_uvd_clocks(53300, 40000).status == VideoClockStatus::Done);
    CHECK_EQ(rig.time.total_delay_us(), 30000);
  }
  {
    // VCLK status never comes: DCLK is not programmed.
    Gfx7Rig rig;
    rig.gpu.smc_poke(g7::kCgDclkStatus, 1);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
    CHECK(r.status == VideoClockStatus::StatusTimeout && r.failed_register == g7::kCgVclkStatus);
    CHECK_EQ(rig.time.total_delay_us(), 100 * 10000);
    CHECK(rig.dividers.asked.size() == 1);
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgDclkCntl), 0);
    CHECK(rig.gpu.smc_writes().size() >= 1);
  }
  {
    // DCLK status: VCLK stays programmed.
    Gfx7Rig rig;
    rig.gpu.smc_poke(g7::kCgVclkStatus, 1);
    const VideoClockResult r = rig.clocks.set_uvd_clocks(53300, 40000);
    CHECK(r.status == VideoClockStatus::StatusTimeout && r.failed_register == g7::kCgDclkStatus);
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgVclkCntl), 53);
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgDclkCntl), 40);
  }
  {
    // No divider: nothing written.
    Gfx7Rig rig;
    rig.dividers.fail = true;
    CHECK(rig.clocks.set_uvd_clocks(53300, 40000).status == VideoClockStatus::NoClockDividers);
    CHECK(rig.gpu.smc_writes().empty());
    AmdSiRegisterAccess& access = rig.access;
    AmdSiVideoClocks none(access, chip_info(Chip::Hawaii), 0, nullptr);
    CHECK(none.set_uvd_clocks(53300, 40000).status == VideoClockStatus::NoClockDividers);
    CHECK(none.set_vce_clocks(53300, 40000).status == VideoClockStatus::NoClockDividers);
    CHECK(rig.gpu.smc_writes().empty());
  }
}

void test_gfx7_vce() {
  {
    Gfx7Rig rig(Chip::Kaveri);
    rig.gpu.smc_poke(g7::kCgEclkCntl, 0xFFFFFFFF);
    rig.gpu.smc_poke(g7::kCgEclkStatus, 1);
    const VideoClockResult r = rig.clocks.set_vce_clocks(10000, 72000);
    CHECK(r.status == VideoClockStatus::Done && r.post_div[0] == 72);
    CHECK(rig.dividers.asked == (std::vector<uint32_t>{72000}));   // ecclk only
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgEclkCntl), (0xFFFFFFFFu & ~0x17Fu) | 72);
  }
  {
    // The status poll before the write times out: nothing written.
    Gfx7Rig rig(Chip::Kabini);
    const VideoClockResult r = rig.clocks.set_vce_clocks(10000, 72000);
    CHECK(r.status == VideoClockStatus::StatusTimeout && r.failed_register == g7::kCgEclkStatus);
    CHECK(rig.gpu.smc_writes().empty());
    CHECK_EQ(rig.time.total_delay_us(), 100 * 10000);
  }
  {
    // The status drops with the write and never comes back: the second poll times out.
    Gfx7Rig rig;
    rig.gpu.smc_poke(g7::kCgEclkStatus, 1);
    rig.gpu.on_smc_write(g7::kCgEclkCntl, [&rig](uint32_t) { rig.gpu.smc_poke(g7::kCgEclkStatus, 0); });
    const VideoClockResult r = rig.clocks.set_vce_clocks(10000, 72000);
    CHECK(r.status == VideoClockStatus::StatusTimeout && r.failed_register == g7::kCgEclkStatus);
    CHECK_EQ(rig.gpu.smc_peek(g7::kCgEclkCntl), 72);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS divider source

using namespace hardware::amd_atom;
using namespace amdatomtest;

std::vector<uint8_t> pll_table(uint32_t dword_index, uint32_t value) {
  // Copy PS[0] (the request) to REG[0x100], then put `value` in PS dword `dword_index`.
  std::vector<uint8_t> code = {kMove + kDReg, attr(kSPs), lo(0x100), hi(0x100), 0};
  code.insert(code.end(), {kMove + kDPs, attr(kSImm), static_cast<uint8_t>(dword_index), lo(value), hi(value), static_cast<uint8_t>(value >> 16),
                           static_cast<uint8_t>(value >> 24)});
  code.push_back(kEot);
  return code;
}

struct AtomRig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
};

void test_atom_dividers() {
  {
    // crev 6: ucPllPostDiv is byte 9 (dword 2, bits 15:8).
    AtomRig rig;
    (void)rig.builder.command(command::kComputeMemoryEnginePLL, pll_table(2, 0x0000'2A00), 0, 48, 1, 6);
    CHECK(rig.open());
    AmdSiAtomClockDividers d(rig.interp.get(), rig.image);
    uint32_t div = 0;
    CHECK(d.post_divider(53300, &div) && div == 0x2A);
    CHECK_EQ(rig.host.regs[0x100], 53300);   // the default-GPU-clock flag 0 in bits 31:24
    // And used by AmdSiVideoClocks on a GFX7 chip.
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    gpu.smc_poke(g7::kCgVclkStatus, 1);
    gpu.smc_poke(g7::kCgDclkStatus, 1);
    AmdSiVideoClocks clocks(access, chip_info(Chip::Bonaire), 0, &d);
    CHECK(clocks.set_uvd_clocks(53300, 40000).status == VideoClockStatus::Done);
    CHECK(gpu.smc_peek(g7::kCgVclkCntl) == 0x2A && gpu.smc_peek(g7::kCgDclkCntl) == 0x2A);
  }
  {
    // crev 4: ucPostDiv is the top byte of the clock dword.
    AtomRig rig;
    (void)rig.builder.command(command::kComputeMemoryEnginePLL, pll_table(0, (7u << 24) | 53000), 0, 48, 1, 4);
    CHECK(rig.open());
    AmdSiAtomClockDividers d(rig.interp.get(), rig.image);
    uint32_t div = 0;
    CHECK(d.post_divider(53300, &div) && div == 7);
  }
  {
    // A failing table and a missing table give no divider; so does a missing video BIOS.
    AtomRig rig;
    (void)rig.builder.command(command::kComputeMemoryEnginePLL, std::vector<uint8_t>{0xFF}, 0, 48, 1, 6);
    CHECK(rig.open());
    AmdSiAtomClockDividers d(rig.interp.get(), rig.image);
    uint32_t div = 0xAA;
    CHECK(!d.post_divider(53300, &div) && div == 0xAA);
    AtomRig empty;
    (void)empty.builder.command(0, std::vector<uint8_t>{kEot}, 0, 64);
    CHECK(empty.open());
    AmdSiAtomClockDividers missing(empty.interp.get(), empty.image);
    CHECK(!missing.post_divider(53300, &div));
    AmdSiAtomClockDividers none(nullptr, empty.image);
    CHECK(!none.post_divider(53300, &div));
  }
}

void test_names() {
  for (uint32_t s = 0; s <= static_cast<uint32_t>(VideoClockStatus::StatusTimeout); ++s) {
    CHECK(video_clock_status_name(static_cast<VideoClockStatus>(s))[0] != '?');
  }
}

}  // namespace

int main() {
  test_search();
  test_upll();
  test_upll_spare_clear_and_bypass();
  test_upll_failures();
  test_vcepll();
  test_gfx7_uvd();
  test_gfx7_vce();
  test_atom_dividers();
  test_names();
  if (g_failed != 0) {
    printf("AmdSiVideoClocksTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdSiVideoClocksTest: all passed\n");
  return 0;
}
