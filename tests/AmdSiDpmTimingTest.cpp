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

// Host test of the GFX6 DPM timing registers (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 1.1, 1.2) against FakeAmdSiGpu:
//   - calculate_u_and_p against the document's loop ("count the right shifts until 0", p = ic / 4^u) over a sweep of inputs, and two
//     values worked out by hand (27 MHz and 100 MHz xclk);
//   - the exact write sequence of steps 1-8 (fields outside the ones written kept), with and without engine spread spectrum;
//   - the display gap over every CRTC mask of a six-CRTC chip (gaps, the slow-select CRTC kept or moved, HasDisplay / NoDisplay), the SMC
//     refusing the message, a mask naming a CRTC the chip lacks (nothing written), CG_FTV cleared at stop;
//   - every call refusing GFX7 and a clock of 0 with nothing written.
#include <stdio.h>
#include <random>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmTiming.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Register byte offsets of Dpm.md 1.2 (GFX6 MMIO).
constexpr uint32_t kBsp = 0x7FC, kGit = 0x804, kFfct = 0x7C0, kSclk = 0x788, kTpc = 0x784, kSsp = 0x80C, kGap = 0x828, kFtv = 0x7BC,
                   kGeneral = 0x780, kSlow = 0x4FC;

// The document's loop, written as the loop.
UAndP reference_u_and_p(uint64_t i, uint64_t r, uint32_t b) {
  uint64_t ic = i * r / 100;
  uint64_t tmp = ic >> b;
  uint32_t bc = 0;
  while (tmp) {
    ++bc;
    tmp >>= 1;
  }
  UAndP out;
  out.u = (bc + 1) / 2;
  uint64_t p = ic;
  for (uint32_t k = 0; k < out.u; ++k) p /= 4;
  out.p = static_cast<uint32_t>(p);
  return out;
}

struct Board {
  explicit Board(Chip chip)
      : info(chip_info(chip)), gpu(is_gfx7(info) ? Gen::Gfx7 : Gen::Gfx6), access(gpu.bar, info.generation, time), smc(access, chip) {}
  const ChipInfo& info;
  drivertest::FakeDriverTime time;
  FakeAmdSiGpu gpu;
  AmdSiRegisterAccess access;
  AmdSiSmc smc;
};

void test_u_and_p() {
  // 27 MHz (2700): ASI ic = 27000 (bc 0, u 0, p 27000); PASI ic = 10800000, >> 16 = 164 (8 bits): u 4, p 10800000 / 256 = 42187.
  UAndP a = calculate_u_and_p(kDpmAsi, 2700, 16);
  CHECK_EQ(a.u, 0);
  CHECK_EQ(a.p, 27000);
  a = calculate_u_and_p(kDpmPasi, 2700, 16);
  CHECK_EQ(a.u, 4);
  CHECK_EQ(a.p, 42187);
  // 100 MHz (10000): ASI ic = 100000, >> 16 = 1 (1 bit): u 1, p 25000; PASI ic = 40000000, >> 16 = 610 (10 bits): u 5, p 39062.
  a = calculate_u_and_p(kDpmAsi, 10000, 16);
  CHECK_EQ(a.u, 1);
  CHECK_EQ(a.p, 25000);
  a = calculate_u_and_p(kDpmPasi, 10000, 16);
  CHECK_EQ(a.u, 5);
  CHECK_EQ(a.p, 39062);
  std::mt19937 random(7);
  for (uint32_t n = 0; n < 200000; ++n) {
    const uint32_t i = random();
    const uint32_t r = n < 100000 ? random() % 20000 : random();
    const uint32_t b = random() % 40;
    const UAndP want = reference_u_and_p(i, r, b);
    const UAndP got = calculate_u_and_p(i, r, b);
    if (want.u != got.u || want.p != got.p) {
      printf("FAILED u_and_p(%u, %u, %u)\n", i, r, b);
      ++g_failed;
      break;
    }
  }
  // With b = 16 the p of any xclk fits the 16-bit BSP field and u the 4-bit BSU field.
  for (uint32_t xclk = 1; xclk < 200000; xclk += 7) {
    for (uint32_t i : {kDpmAsi, kDpmPasi}) {
      const UAndP v = calculate_u_and_p(i, xclk, 16);
      CHECK(v.p < 0x10000);
      CHECK(v.u < 16);
    }
  }
}

void test_program() {
  for (int spread = 0; spread < 2; ++spread) {
    Board board(Chip::Pitcairn);
    // Bits outside the written fields, which the update steps keep.
    board.gpu.bar.poke(kGit, 0xABCD0000u);
    for (uint32_t e = 0; e < 15; ++e) board.gpu.bar.poke(kFfct + 4 * e, 0xFFF00000u);
    board.gpu.bar.poke(kSclk, 0xFFFFFFFFu);
    board.gpu.bar.poke(kGap, 0xF0FFFFF0u);
    board.gpu.bar.poke(kGeneral, 0x1u);
    DpmTimingValues v;
    const size_t before = board.gpu.bar.writes().size();
    CHECK(program_dpm_timing(board.access, board.info, 2700, spread != 0, &v) == DpmTimingStatus::Ok);
    const uint32_t dsp = 27000u | (0u << 16), psp = 42187u | (4u << 16);
    CHECK_EQ(v.dsp, dsp);
    CHECK_EQ(v.psp, psp);
    // The sequence of 1.2.
    std::vector<drivertest::RegisterModel::Write> want;
    want.push_back({kBsp, dsp});
    want.push_back({kGit, 0xABCD0200u});
    for (uint32_t e = 0; e < 15; ++e) {
      const uint32_t t = e == 0 ? 0x24 : 0x22;
      want.push_back({kFfct + 4 * e, 0xFFF00000u | t | (t << 10)});
    }
    want.push_back({kSclk, 0xFFFFFFDFu});   // FIR_FORCE_TREND_SEL (bit 5) cleared
    want.push_back({kTpc, 0x200});
    want.push_back({kSsp, 0x00C8});
    want.push_back({kGap, (0xF0FFFFF0u & ~0x0F00000Fu) | 0x3u | (0x3u << 2) | (1u << 24) | (3u << 26)});
    want.push_back({kFtv, 0x00C000B3u});
    if (spread) want.push_back({kGeneral, 0x1u | (1u << 23)});
    CHECK(board.gpu.bar.wrote_exactly(want, before));
    if (!spread) CHECK_EQ(board.gpu.bar.peek(kGeneral), 0x1);
    // Stop clears CG_FTV only.
    CHECK(stop_dpm_timing(board.access, board.info) == DpmTimingStatus::Ok);
    CHECK_EQ(board.gpu.bar.peek(kFtv), 0);
  }
  // FFCT values.
  CHECK_EQ(dpm_ffct_value(0), 0x24u | (0x24u << 10));
  for (uint32_t e = 1; e < 15; ++e) CHECK_EQ(dpm_ffct_value(e), 0x22u | (0x22u << 10));
}

void test_display_gap() {
  for (uint32_t mask = 0; mask < 64; ++mask) {
    for (uint32_t slow = 0; slow < 8; ++slow) {
      Board board(Chip::Tahiti);
      board.gpu.bar.poke(kGap, 0xFFFFFFF0u);
      board.gpu.bar.poke(kSlow, 0xFFFFFF00u | (5u << 4) | slow);
      CHECK(update_display_gap(board.access, board.smc, board.info, mask) == DpmTimingStatus::Ok);
      const uint32_t active = static_cast<uint32_t>(__builtin_popcount(mask));
      const uint32_t gap1 = active >= 1 ? 0 : 3, gap2 = active >= 2 ? 0 : 3;
      CHECK_EQ(board.gpu.bar.peek(kGap), 0xFFFFFFF0u | gap1 | (gap2 << 2));
      uint32_t want_slow = slow;
      if (mask != 0 && !(slow < 6 && ((mask >> slow) & 1))) {
        want_slow = 0;
        while (!((mask >> want_slow) & 1)) ++want_slow;
      }
      CHECK_EQ(board.gpu.bar.peek(kSlow), 0xFFFFFF00u | (5u << 4) | want_slow);
      if (mask == 0 || want_slow == slow) CHECK_EQ(board.gpu.bar.writes_to(kSlow).size(), 0);
      CHECK_EQ(board.gpu.messages.size(), 1);
      if (!board.gpu.messages.empty()) CHECK_EQ(board.gpu.messages.back(), mask ? 0x5E : 0x5D);
    }
  }
  // Oland has two CRTCs: a mask naming CRTC 2 is refused, nothing written, no message.
  Board oland(Chip::Oland);
  CHECK(update_display_gap(oland.access, oland.smc, oland.info, 0x4) == DpmTimingStatus::BadCrtc);
  CHECK_EQ(oland.gpu.bar.write_count(), 0);
  CHECK(oland.gpu.messages.empty());
  // The SMC refuses (0xFF): the registers are written, the status says so.
  Board refusing(Chip::CapeVerde);
  refusing.gpu.smc_reply = 0xFF;
  CHECK(update_display_gap(refusing.access, refusing.smc, refusing.info, 0x1) == DpmTimingStatus::SmcFailed);
  CHECK_EQ(refusing.gpu.bar.peek(kGap) & 0xF, 0x0 | (3u << 2));
}

void test_refusals() {
  Board bonaire(Chip::Bonaire);
  CHECK(program_dpm_timing(bonaire.access, bonaire.info, 2700, true) == DpmTimingStatus::NotGfx6);
  CHECK(update_display_gap(bonaire.access, bonaire.smc, bonaire.info, 1) == DpmTimingStatus::NotGfx6);
  CHECK(stop_dpm_timing(bonaire.access, bonaire.info) == DpmTimingStatus::NotGfx6);
  CHECK_EQ(bonaire.gpu.bar.write_count(), 0);
  Board hainan(Chip::Hainan);
  CHECK(program_dpm_timing(hainan.access, hainan.info, 0, true) == DpmTimingStatus::BadClock);
  CHECK_EQ(hainan.gpu.bar.write_count(), 0);
  // Hainan has no CRTC: only the empty mask is accepted, and it sends NoDisplay.
  CHECK(update_display_gap(hainan.access, hainan.smc, hainan.info, 1) == DpmTimingStatus::BadCrtc);
  CHECK(update_display_gap(hainan.access, hainan.smc, hainan.info, 0) == DpmTimingStatus::Ok);
  CHECK(!hainan.gpu.messages.empty() && hainan.gpu.messages.back() == 0x5D);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(DpmTimingStatus::SmcFailed); ++s) {
    CHECK(dpm_timing_status_name(static_cast<DpmTimingStatus>(s))[0] != 0);
  }
}

}  // namespace

int main() {
  test_u_and_p();
  test_program();
  test_display_gap();
  test_refusals();
  if (g_failed) {
    printf("AmdSiDpmTimingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDpmTimingTest: all passed\n");
  return 0;
}
