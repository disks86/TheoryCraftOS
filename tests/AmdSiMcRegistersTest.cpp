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

// Host test of the MC register table of dynamic AC timing (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.10 and 5.6):
//   - the shadows of step 1 on both generations (GFX7's six more pairs), every value copied, nothing else written;
//   - steps 3 to 6 worked out by hand: the (s0, s1) pairs, the special registers of MC_SEQ_MISC1 (GDDR5 and DDR3) and MC_SEQ_RESERVE_M with
//     the live upper halves, the valid mask; every bound (16 registers, 16 ranges, no ranges, no room for a special register);
//   - the Hawaii sequencer patch on the 125000 and 137500 ranges only, on the boards it applies to only, seen by the special registers;
//   - the range choice; 20000 random tables against a reference written here, encoded on both layouts and decoded back;
//   - the uploads into SMC RAM (GFX6 with seq_index, GFX7), the per-level rewrites leaving the other slots alone, the refusals;
//   - the whole preparation from a VRAM_Info 2.1 table in a video BIOS (module from BIOS_SCRATCH_4), the MC_SEQ_IO_DEBUG write on Hawaii,
//     every truncation and bit flip of the BIOS table, an allocator that fails; several threads at once.
#include <stdio.h>
#include <atomic>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The registers of 4.10 / 5.6, written out again (byte addresses).
constexpr uint32_t kRas = 0x28A0, kCas = 0x28A4, kMiscTiming = 0x28A8, kWrD0 = 0x28BC, kWrD1 = 0x28C0, kAutoCmd = 0x28D0;
constexpr uint32_t kMisc0 = 0x2A00, kMisc1 = 0x2A04, kReserveM = 0x2A08, kEmrs = 0x2A0C, kMrs = 0x2AAC, kMrs1 = 0x2B44, kWr2 = 0x2B54;
constexpr uint32_t kScratch4 = 0x1734;
constexpr uint32_t kEmrsLp = 0x2A84, kMrsLp = 0x2A88, kMrs1Lp = 0x2B48, kRasLp = 0x2A6C;
constexpr uint32_t kDllStby = 0x3638, kDllStbyLp = 0x363C;
constexpr uint32_t kPlain = 0x2900;   // a sequencer register without a shadow

struct Pair {
  uint32_t live, shadow;
};
const Pair kPairs6[] = {{0x28A0, 0x2A6C}, {0x28A4, 0x2A70}, {0x28A8, 0x2A74}, {0x28AC, 0x2A78}, {0x2A0C, 0x2A84}, {0x2AAC, 0x2A88},
                        {0x2B44, 0x2B48}, {0x28BC, 0x2A7C}, {0x28C0, 0x2A80}, {0x28B4, 0x2B1C}, {0x28B8, 0x2B20}, {0x28B0, 0x2B4C},
                        {0x2B5C, 0x2B60}, {0x2B54, 0x2B58}};
const Pair kPairs7[] = {{0x3638, 0x363C}, {0x360C, 0x3610}, {0x3614, 0x3618}, {0x3604, 0x3608}, {0x3630, 0x3634}, {0x3628, 0x362C}};

constexpr uint16_t dw(uint32_t byte) { return static_cast<uint16_t>(byte >> 2); }

amd_atom::AtomMcRegisterTable bios_table(std::initializer_list<uint32_t> registers, std::initializer_list<std::vector<uint32_t>> ranges) {
  amd_atom::AtomMcRegisterTable t{};
  for (uint32_t r : registers) {
    t.registers[t.register_count].index = dw(r);
    t.registers[t.register_count].pre_reg_data = 4;
    ++t.register_count;
  }
  for (const std::vector<uint32_t>& r : ranges) {
    t.ranges[t.range_count].max_mclk_10khz = r[0];
    for (uint32_t i = 1; i < r.size(); ++i) t.ranges[t.range_count].values[i - 1] = r[i];
    ++t.range_count;
  }
  return t;
}

constexpr McBoard kTahiti{Generation::Gfx6, 0x6798, 0};
constexpr McBoard kBonaire{Generation::Gfx7, 0x6649, 0};
constexpr McBoard kHawaii{Generation::Gfx7, 0x67B0, 0};

constexpr uint32_t kGddr5 = 0x50000000u, kDdr3 = 0x20000000u;

void test_build_by_hand() {
  McLiveRegisters live{kGddr5, 0xAAAA1111u, 0xBBBB2222u, 0xCCCC3333u};
  const amd_atom::AtomMcRegisterTable bios =
      bios_table({kRas, kMisc1, kPlain, kReserveM}, {{1000, 1, 0x12345678, 7, 0xABCD0001}, {2000, 2, 0x12345678, 7, 0xABCD0002},
                                                     {3000, 2, 0x87654321, 7, 0xABCD0002}});
  McRegisterTable t;
  CHECK(mc_build_register_table(kTahiti, bios, live, &t) == McRegisterStatus::Ok);
  // BIOS list, then EMRS and MRS for MISC1 (GDDR5: no AUTO_CMD), then MRS1 for RESERVE_M.
  CHECK_EQ(t.count, 7);
  CHECK(t.address[0].s0 == dw(kRasLp) && t.address[0].s1 == dw(kRas));
  CHECK(t.address[1].s0 == dw(kMisc1) && t.address[1].s1 == dw(kMisc1));
  CHECK(t.address[2].s0 == dw(kPlain) && t.address[2].s1 == dw(kPlain));
  CHECK(t.address[3].s0 == dw(kReserveM) && t.address[3].s1 == dw(kReserveM));
  CHECK(t.address[4].s0 == dw(kEmrsLp) && t.address[4].s1 == dw(kEmrs));
  CHECK(t.address[5].s0 == dw(kMrsLp) && t.address[5].s1 == dw(kMrs));
  CHECK(t.address[6].s0 == dw(kMrs1Lp) && t.address[6].s1 == dw(kMrs1));
  CHECK_EQ(t.range_count, 3);
  CHECK_EQ(t.ranges[0].values[4], 0xAAAA1234u);
  CHECK_EQ(t.ranges[0].values[5], 0xBBBB5678u);
  CHECK_EQ(t.ranges[2].values[4], 0xAAAA8765u);
  CHECK_EQ(t.ranges[2].values[5], 0xBBBB4321u);
  CHECK_EQ(t.ranges[0].values[6], 0xCCCC0001u);
  CHECK_EQ(t.ranges[1].values[6], 0xCCCC0002u);
  // Changes: RAS (0 -> 1), MISC1 (1 -> 2), RESERVE_M (0 -> 1), EMRS and MRS (1 -> 2), MRS1 (0 -> 1); the plain register never.
  CHECK_EQ(t.valid_mask, 0x7Bu);
  CHECK_EQ(t.valid_count(), 6);

  // DDR3: AUTO_CMD added after MRS, MRS gets bit 8.
  live.mc_seq_misc0 = kDdr3;
  CHECK(mc_build_register_table(kTahiti, bios, live, &t) == McRegisterStatus::Ok);
  CHECK_EQ(t.count, 8);
  CHECK(t.address[6].s0 == dw(kAutoCmd) && t.address[6].s1 == dw(kAutoCmd));
  CHECK(t.address[7].s1 == dw(kMrs1));
  CHECK_EQ(t.ranges[0].values[5], 0xBBBB5778u);
  CHECK_EQ(t.ranges[0].values[6], 0x1234u);
  CHECK_EQ(t.ranges[2].values[6], 0x8765u);

  // GFX7 shadows: MC_SEQ_DLL_STBY has one there, not on GFX6.
  const amd_atom::AtomMcRegisterTable dll = bios_table({kDllStby}, {{1000, 1}, {2000, 2}});
  CHECK(mc_build_register_table(kBonaire, dll, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(kDllStbyLp) && t.valid_mask == 1);
  CHECK(mc_build_register_table(kTahiti, dll, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(kDllStby));
  // Every pair of both tables.
  for (const Pair& p : kPairs6) {
    const amd_atom::AtomMcRegisterTable one = bios_table({p.live}, {{1000, 0}});
    CHECK(mc_build_register_table(kTahiti, one, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(p.shadow) && t.address[0].s1 == dw(p.live));
    CHECK(mc_build_register_table(kBonaire, one, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(p.shadow));
  }
  for (const Pair& p : kPairs7) {
    const amd_atom::AtomMcRegisterTable one = bios_table({p.live}, {{1000, 0}});
    CHECK(mc_build_register_table(kBonaire, one, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(p.shadow));
    CHECK(mc_build_register_table(kTahiti, one, live, &t) == McRegisterStatus::Ok && t.address[0].s0 == dw(p.live));
  }
  // A single range: nothing changes, nothing valid.
  CHECK(mc_build_register_table(kTahiti, bios_table({kRas}, {{1000, 5}}), live, &t) == McRegisterStatus::Ok && t.valid_mask == 0);
}

amd_atom::AtomMcRegisterTable with_counts(uint32_t registers, uint32_t ranges, uint32_t special_at = ~0u, uint32_t special = 0) {
  amd_atom::AtomMcRegisterTable t{};
  t.register_count = static_cast<uint8_t>(registers);
  for (uint32_t i = 0; i < registers; ++i) t.registers[i].index = dw(0x2900 + 4 * i);
  if (special_at < registers) t.registers[special_at].index = dw(special);
  t.range_count = static_cast<uint8_t>(ranges);
  for (uint32_t r = 0; r < ranges; ++r) {
    t.ranges[r].max_mclk_10khz = 1000 * (r + 1);
    for (uint32_t i = 0; i < registers; ++i) t.ranges[r].values[i] = r * 100 + i;
  }
  return t;
}

void test_bounds() {
  const McLiveRegisters gddr5{kGddr5, 0, 0, 0}, ddr3{kDdr3, 0, 0, 0};
  McRegisterTable t;
  CHECK(mc_build_register_table(kTahiti, with_counts(16, 16), gddr5, &t) == McRegisterStatus::Ok && t.count == 16 && t.range_count == 16);
  CHECK(mc_build_register_table(kTahiti, with_counts(17, 2), gddr5, &t) == McRegisterStatus::TooManyRegisters && t.count == 0);
  CHECK(mc_build_register_table(kTahiti, with_counts(3, 17), gddr5, &t) == McRegisterStatus::TooManyRanges && t.range_count == 0);
  CHECK(mc_build_register_table(kTahiti, with_counts(3, 0), gddr5, &t) == McRegisterStatus::NoRanges);
  // Room for the special registers: MISC1 needs 2 (GDDR5) or 3, RESERVE_M 1.
  CHECK(mc_build_register_table(kTahiti, with_counts(14, 2, 0, kMisc1), gddr5, &t) == McRegisterStatus::Ok && t.count == 16);
  CHECK(mc_build_register_table(kTahiti, with_counts(15, 2, 0, kMisc1), gddr5, &t) == McRegisterStatus::TooManyRegisters);
  CHECK(mc_build_register_table(kTahiti, with_counts(13, 2, 0, kMisc1), ddr3, &t) == McRegisterStatus::Ok && t.count == 16);
  CHECK(mc_build_register_table(kTahiti, with_counts(14, 2, 0, kMisc1), ddr3, &t) == McRegisterStatus::TooManyRegisters);
  CHECK(mc_build_register_table(kTahiti, with_counts(15, 2, 3, kReserveM), ddr3, &t) == McRegisterStatus::Ok && t.count == 16);
  CHECK(mc_build_register_table(kTahiti, with_counts(16, 2, 3, kReserveM), ddr3, &t) == McRegisterStatus::TooManyRegisters);
  CHECK(mc_build_register_table(kBonaire, with_counts(16, 2, 15, kReserveM), ddr3, &t) == McRegisterStatus::TooManyRegisters);
}

void test_hawaii_patch() {
  const McLiveRegisters live{kGddr5 | (3u << 8), 0x11110000u, 0x22220000u, 0};
  const amd_atom::AtomMcRegisterTable bios =
      bios_table({kMisc1, kWrD0, kWrD1, kWr2, kCas, kMiscTiming, kRas},
                 {{100000, 0xFFFF0000, 0xFFFFFFFF, 0, 5, 0xFFFFFFFF, 0xFFFFFFFF, 9},
                  {125000, 0xFFFF0000, 0xFFFFFFFF, 0, 5, 0xFFFFFFFF, 0xFFFFFFFF, 9},
                  {137500, 0xFFFF0000, 0x00000000, 0, 5, 0x00000000, 0x00000000, 9}});
  McRegisterTable t;
  CHECK(mc_build_register_table(kHawaii, bios, live, &t) == McRegisterStatus::Ok);
  // 100000: untouched.
  CHECK(t.ranges[0].values[0] == 0xFFFF0000u && t.ranges[0].values[1] == 0xFFFFFFFFu && t.ranges[0].values[3] == 5u);
  // 125000.
  CHECK_EQ(t.ranges[1].values[0], 0xFFFF0007u);
  CHECK_EQ(t.ranges[1].values[1], 0xFFFFDFDDu);
  CHECK_EQ(t.ranges[1].values[2], 0x0000D0DDu);
  CHECK_EQ(t.ranges[1].values[3], 0u);
  CHECK_EQ(t.ranges[1].values[4], 0xFFECFF4Fu);
  CHECK_EQ(t.ranges[1].values[5], 0xFFFFFFF0u);
  CHECK_EQ(t.ranges[1].values[6], 9u);
  // 137500.
  CHECK_EQ(t.ranges[2].values[1], 0x0000D0DDu);
  CHECK_EQ(t.ranges[2].values[4], 0x000C0150u);
  CHECK_EQ(t.ranges[2].values[5], 0x35u);
  // The special registers see the patched MISC1.
  CHECK_EQ(t.address[7].s1, dw(kEmrs));
  CHECK_EQ(t.ranges[1].values[7], 0x1111FFFFu);
  CHECK_EQ(t.ranges[1].values[8], 0x22220007u);
  CHECK_EQ(t.ranges[0].values[8], 0x22220000u);
  CHECK(ci_mc_sequencer_patch_applies(kHawaii, live.mc_seq_misc0));
  CHECK(ci_mc_sequencer_patch_applies(McBoard{Generation::Gfx7, 0x67B1, 0}, live.mc_seq_misc0));
  // Not on another revision, device, memory vendor or generation.
  for (const McBoard b : {McBoard{Generation::Gfx7, 0x67B0, 1}, McBoard{Generation::Gfx7, 0x67B8, 0}, kBonaire, McBoard{Generation::Gfx6, 0x67B0, 0}}) {
    CHECK(!ci_mc_sequencer_patch_applies(b, live.mc_seq_misc0));
    CHECK(mc_build_register_table(b, bios, live, &t) == McRegisterStatus::Ok && t.ranges[1].values[0] == 0xFFFF0000u &&
          t.ranges[1].values[3] == 5u);
  }
  CHECK(!ci_mc_sequencer_patch_applies(kHawaii, kGddr5 | (2u << 8)));
}

void test_range_for() {
  McRegisterTable t;
  CHECK_EQ(t.range_for(5), 0);
  t.range_count = 3;
  t.ranges[0].max_mclk_10khz = 100;
  t.ranges[1].max_mclk_10khz = 200;
  t.ranges[2].max_mclk_10khz = 300;
  CHECK_EQ(t.range_for(0), 0);
  CHECK_EQ(t.range_for(100), 0);
  CHECK_EQ(t.range_for(101), 1);
  CHECK_EQ(t.range_for(200), 1);
  CHECK_EQ(t.range_for(300), 2);
  CHECK_EQ(t.range_for(301), 2);
  CHECK_EQ(t.range_for(0xFFFFFFFF), 2);
}

uint32_t be32(const Bytes& b, uint32_t at) {
  return uint32_t{b[at]} << 24 | uint32_t{b[at + 1]} << 16 | uint32_t{b[at + 2]} << 8 | b[at + 3];
}
uint32_t be16(const Bytes& b, uint32_t at) { return uint32_t{b[at]} << 8 | b[at + 1]; }

// Checks an encoded layout against the table: `last`, the pairs of the valid registers, and each set against the range `ranges[i]`
// (-1 for a set of zeros).
void check_layout(const McRegisterTable& t, const Bytes& b, const std::vector<int>& ranges) {
  std::vector<uint32_t> valid;
  for (uint32_t i = 0; i < t.count; ++i) {
    if (t.valid_mask >> i & 1) valid.push_back(i);
  }
  CHECK_EQ(b[0], valid.size());
  CHECK(b[1] == 0 && b[2] == 0 && b[3] == 0);
  for (uint32_t n = 0; n < 16; ++n) {
    const uint32_t at = 4 + 4 * n;
    if (n < valid.size()) {
      CHECK_EQ(be16(b, at), t.address[valid[n]].s0);
      CHECK_EQ(be16(b, at + 2), t.address[valid[n]].s1);
    } else {
      CHECK_EQ(be32(b, at), 0);
    }
  }
  for (uint32_t s = 0; s < ranges.size(); ++s) {
    for (uint32_t n = 0; n < 16; ++n) {
      const uint32_t at = 0x44 + 64 * s + 4 * n;
      const uint32_t want = ranges[s] >= 0 && n < valid.size() ? t.ranges[ranges[s]].values[valid[n]] : 0;
      CHECK_EQ(be32(b, at), want);
    }
  }
}

// The reference of steps 4 to 6 for tables without special registers.
void test_random() {
  std::mt19937 rng(77);
  McRegisterTable t;
  for (int iter = 0; iter < 20000; ++iter) {
    const uint32_t regs = rng() % 17, ranges = 1 + rng() % 16;
    amd_atom::AtomMcRegisterTable bios{};
    bios.register_count = static_cast<uint8_t>(regs);
    for (uint32_t i = 0; i < regs; ++i) {
      static const uint32_t pool[] = {kRas, kCas, kMiscTiming, kWrD0, kWrD1, kWr2, kDllStby, 0x2900, 0x2904, 0x2908, 0x290C, 0x2910, 0x2914, 0x2918};
      bios.registers[i].index = dw(pool[rng() % (sizeof(pool) / sizeof(pool[0]))]);
    }
    bios.range_count = static_cast<uint8_t>(ranges);
    uint32_t clock = 0;
    for (uint32_t r = 0; r < ranges; ++r) {
      clock += 1 + rng() % 5000;
      bios.ranges[r].max_mclk_10khz = clock;
      for (uint32_t i = 0; i < regs; ++i) bios.ranges[r].values[i] = rng() % 3 == 0 ? rng() : (r == 0 ? i : bios.ranges[r - 1].values[i]);
    }
    const McBoard board = rng() & 1 ? kTahiti : kBonaire;
    if (mc_build_register_table(board, bios, McLiveRegisters{kGddr5, 0, 0, 0}, &t) != McRegisterStatus::Ok) {
      CHECK(false);
      continue;
    }
    uint32_t mask = 0;
    for (uint32_t i = 0; i < regs; ++i) {
      for (uint32_t r = 0; r + 1 < ranges; ++r) {
        if (bios.ranges[r].values[i] != bios.ranges[r + 1].values[i]) mask |= 1u << i;
      }
      CHECK_EQ(t.address[i].s1, bios.registers[i].index);
    }
    CHECK_EQ(t.valid_mask, mask);
    // Encode both layouts and decode them back.
    if (board.generation == Generation::Gfx6) {
      SiMcSlotClocks c;
      c.initial_mclk_10khz = rng() % (clock + 100);
      c.ulv = rng() & 1;
      c.ulv_mclk_10khz = rng() % (clock + 100);
      c.level_count = rng() % 18;
      for (uint32_t i = 0; i < c.level_count; ++i) c.level_mclk_10khz[i] = rng() % (clock + 100);
      Bytes b(kSiMcTableBytes, 0xEE);
      CHECK(si_mc_encode(t, c, ByteView(b.data(), b.size())) == McRegisterStatus::Ok);
      std::vector<int> want = {static_cast<int>(t.range_for(c.initial_mclk_10khz)), 0, c.ulv ? static_cast<int>(t.range_for(c.ulv_mclk_10khz)) : 0};
      for (uint32_t i = 0; i < kSiMcLevelSlots; ++i) want.push_back(i < c.level_count ? static_cast<int>(t.range_for(c.level_mclk_10khz[i])) : -1);
      check_layout(t, b, want);
    } else {
      CiMcLevelClocks c;
      c.count = rng() % 7;
      for (uint32_t i = 0; i < c.count; ++i) c.mclk_10khz[i] = rng() % (clock + 100);
      Bytes b(kCiMcTableBytes, 0xEE);
      CHECK(ci_mc_encode(t, c, ByteView(b.data(), b.size())) == McRegisterStatus::Ok);
      std::vector<int> want;
      for (uint32_t i = 0; i < kCiMcSets; ++i) want.push_back(i < c.count ? static_cast<int>(t.range_for(c.mclk_10khz[i])) : -1);
      check_layout(t, b, want);
    }
  }
}

void test_encode_refusals() {
  McRegisterTable t;
  CHECK(mc_build_register_table(kTahiti, bios_table({kRas}, {{100, 1}, {200, 2}}), McLiveRegisters{}, &t) == McRegisterStatus::Ok);
  Bytes b(kSiMcTableBytes + 1, 0x5A);
  SiMcSlotClocks c;
  CHECK(si_mc_encode(t, c, ByteView(b.data(), kSiMcTableBytes + 1)) == McRegisterStatus::BadOutput);
  CHECK(si_mc_encode(t, c, ByteView(b.data(), kSiMcTableBytes - 1)) == McRegisterStatus::BadOutput);
  c.level_count = kSiMcLevelSlots + 1;
  CHECK(si_mc_encode(t, c, ByteView(b.data(), kSiMcTableBytes)) == McRegisterStatus::TooManyLevels);
  for (uint8_t v : b) CHECK(v == 0x5A);   // refusals write nothing
  CiMcLevelClocks l;
  CHECK(ci_mc_encode(t, l, ByteView(b.data(), kCiMcTableBytes - 4)) == McRegisterStatus::BadOutput);
  l.count = kCiMcSets + 1;
  CHECK(ci_mc_encode(t, l, ByteView(b.data(), kCiMcTableBytes)) == McRegisterStatus::TooManyLevels);
  for (uint8_t v : b) CHECK(v == 0x5A);
  // The slots of a hand-made GFX6 table: initial at 150 (range 1), ULV off (range 0), levels 50 and 999 (ranges 0 and 1).
  c = SiMcSlotClocks{};
  c.initial_mclk_10khz = 150;
  c.ulv_mclk_10khz = 150;
  c.level_count = 2;
  c.level_mclk_10khz[0] = 50;
  c.level_mclk_10khz[1] = 999;
  Bytes s(kSiMcTableBytes, 0);
  CHECK(si_mc_encode(t, c, ByteView(s.data(), s.size())) == McRegisterStatus::Ok);
  CHECK(s[0] == 1 && be16(s, 4) == dw(kRasLp) && be16(s, 6) == dw(kRas));
  CHECK(be32(s, 0x44) == 2 && be32(s, 0x44 + 64) == 1 && be32(s, 0x44 + 128) == 1 && be32(s, 0x44 + 192) == 1 && be32(s, 0x44 + 256) == 2);
  CHECK(be32(s, 0x44 + 320) == 0);
  c.ulv = true;
  CHECK(si_mc_encode(t, c, ByteView(s.data(), s.size())) == McRegisterStatus::Ok && be32(s, 0x44 + 128) == 2);
}

// A discrete board with the SMC image loaded: GFX6 header fields SoftRegisters (0x0C) and McRegisterTable (0x24) at 0x10000; GFX7's
// McRegisterTable (0x44) in the SMU7 header at 0x20000.
constexpr uint32_t kSmcReset = 0x80000000, kSmcClock = 0x80000004, kSmcPc = 0x80000370, kRcu = 0xC0000004;

void put_be(Bytes& b, uint32_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v >> 24);
  b[at + 1] = static_cast<uint8_t>(v >> 16);
  b[at + 2] = static_cast<uint8_t>(v >> 8);
  b[at + 3] = static_cast<uint8_t>(v);
}

struct Board {
  Gen gen;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access;
  AmdSiSmc smc;
  AmdSiFirmwareImage image{allocator};
  Bytes file;

  Board(Gen g, uint32_t table, uint32_t soft = 0x1E000)
      : gen(g), gpu(g), access(gpu.bar, g == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), smc(access, g == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire) {
    const Chip chip = g == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire;
    file.assign(g == Gen::Gfx6 ? 0xF458 : 0x1FDEC, 0);
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 7 + 1);
    if (g == Gen::Gfx6) {
      put_be(file, 0x0C, soft);
      put_be(file, 0x24, table);
    } else {
      put_be(file, 0x44, table);
    }
    if (image.parse(chip, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) != FirmwareError::None) {
      printf("image refused\n");
      ++g_failed;
    }
    if (g == Gen::Gfx7) gpu.smc_poke(kRcu, 1u << 7);
    if (smc.load(image) != SmcStatus::Ok) {
      printf("load refused\n");
      ++g_failed;
    }
    gpu.smc_poke(kSmcReset, 0);
    gpu.smc_poke(kSmcClock, 0);
    if (g == Gen::Gfx7) gpu.smc_poke(kSmcPc, 0x20100);
  }
  Bytes ram(uint32_t at, uint32_t bytes) {
    Bytes b;
    for (uint32_t i = 0; i < bytes; i += 4) {
      const uint32_t w = gpu.smc_peek(at + i);
      for (int k = 3; k >= 0; --k) b.push_back(static_cast<uint8_t>(w >> (8 * k)));
    }
    return b;
  }
};

McRegisterTable sample_table(const McBoard& board) {
  McRegisterTable t;
  const amd_atom::AtomMcRegisterTable bios =
      bios_table({kRas, kMisc1, kPlain}, {{100, 1, 0x10001, 3}, {200, 2, 0x20002, 3}, {300, 3, 0x30003, 3}, {400, 4, 0x40004, 3}});
  if (mc_build_register_table(board, bios, McLiveRegisters{kGddr5, 0xE0000000u, 0xF0000000u, 0}, &t) != McRegisterStatus::Ok) CHECK(false);
  return t;
}

void test_upload_gfx6() {
  constexpr uint32_t kTable = 0x1D000, kSoft = 0x1E000;
  Board b(Gen::Gfx6, kTable, kSoft);
  const McRegisterTable t = sample_table(kTahiti);
  SiMcSlotClocks c;
  c.initial_mclk_10khz = 250;
  c.ulv = true;
  c.ulv_mclk_10khz = 120;
  c.level_count = 3;
  c.level_mclk_10khz[0] = 100;
  c.level_mclk_10khz[1] = 300;
  c.level_mclk_10khz[2] = 500;
  CHECK(si_mc_upload(b.smc, t, c) == McRegisterStatus::Ok);
  CHECK_EQ(b.gpu.smc_peek(kSoft + kSiSoftRegisterSeqIndex), 1);
  Bytes want(kSiMcTableBytes, 0);
  CHECK(si_mc_encode(t, c, ByteView(want.data(), want.size())) == McRegisterStatus::Ok);
  CHECK(b.ram(kTable, kSiMcTableBytes) == want);
  check_layout(t, want, {2, 0, 1, 0, 2, 3, -1});
  // Step 8: a new state with two levels rewrites slots 3 and 4 only; slot 5 and slots 0..2 keep what they had.
  SiMcSlotClocks n;
  n.level_count = 2;
  n.level_mclk_10khz[0] = 400;
  n.level_mclk_10khz[1] = 150;
  CHECK(si_mc_update_levels(b.smc, t, n) == McRegisterStatus::Ok);
  const Bytes after = b.ram(kTable, kSiMcTableBytes);
  check_layout(t, after, {2, 0, 1, 3, 1, 3, -1});
  // Nothing to write for no levels; too many levels refused.
  CHECK(si_mc_update_levels(b.smc, t, SiMcSlotClocks{}) == McRegisterStatus::Ok);
  n.level_count = kSiMcLevelSlots + 1;
  CHECK(si_mc_update_levels(b.smc, t, n) == McRegisterStatus::TooManyLevels);
  CHECK(b.ram(kTable, kSiMcTableBytes) == after);
  // Refusals: no table address, a table past the image, no soft registers. Nothing written.
  for (const auto& [table, soft] : std::vector<std::pair<uint32_t, uint32_t>>{{0, kSoft}, {0x10000 + 0xF458 - 1344, kSoft}, {kTable + 2, kSoft},
                                                                              {kTable, 0}, {kTable, 0x10000 + 0xF458 - 0x5C}}) {
    Board r(Gen::Gfx6, table, soft);
    const uint32_t before_seq = soft != 0 ? r.gpu.smc_peek(soft + 0x5C) : 0;
    CHECK(si_mc_upload(r.smc, t, c) == McRegisterStatus::NoFirmwareTable);
    if (soft != 0 && soft + 0x60 <= 0x10000 + 0xF458) CHECK_EQ(r.gpu.smc_peek(soft + 0x5C), before_seq);
  }
  Board r(Gen::Gfx6, 0);
  n.level_count = 1;
  CHECK(si_mc_update_levels(r.smc, t, n) == McRegisterStatus::NoFirmwareTable);
}

void test_upload_gfx7() {
  constexpr uint32_t kTable = 0x3F000;
  Board b(Gen::Gfx7, kTable);
  const McRegisterTable t = sample_table(kBonaire);
  CiMcLevelClocks l;
  l.count = 4;
  l.mclk_10khz[0] = 50;
  l.mclk_10khz[1] = 200;
  l.mclk_10khz[2] = 201;
  l.mclk_10khz[3] = 9999;
  CHECK(ci_mc_upload(b.smc, t, l) == McRegisterStatus::Ok);
  Bytes got = b.ram(kTable, kCiMcTableBytes);
  check_layout(t, got, {0, 1, 2, 3, -1, -1});
  // Overdrive: two levels rewritten, the rest kept (sets 2 and 3 keep ranges 2 and 3).
  CiMcLevelClocks o;
  o.count = 2;
  o.mclk_10khz[0] = 400;
  o.mclk_10khz[1] = 400;
  CHECK(ci_mc_update_sets(b.smc, t, o) == McRegisterStatus::Ok);
  check_layout(t, b.ram(kTable, kCiMcTableBytes), {3, 3, 2, 3, -1, -1});
  CHECK(ci_mc_update_sets(b.smc, t, CiMcLevelClocks{}) == McRegisterStatus::Ok);
  o.count = 7;
  CHECK(ci_mc_update_sets(b.smc, t, o) == McRegisterStatus::TooManyLevels);
  for (uint32_t table : {0u, 0x20000u + 0x1FDECu - 448u, kTable + 1}) {
    Board r(Gen::Gfx7, table);
    CHECK(ci_mc_upload(r.smc, t, l) == McRegisterStatus::NoFirmwareTable);
    CHECK(ci_mc_update_sets(r.smc, t, l) == McRegisterStatus::NoFirmwareTable);
  }
  // The GFX6 functions on a GFX7 SMC: the GFX6 header is not there.
  CHECK(si_mc_upload(b.smc, t, SiMcSlotClocks{}) == McRegisterStatus::SmcFailed);
}

// VRAM_Info 2.1 (AtomBios.DataTables.md): usMemClkPatchTblOffset at 0x06, ucNumOfVRAMModule at 0x10, the register block at 0x20 with
// usRegIndexTblSize / usRegDataBlkSize, the 3-byte index entries (one placeholder and the dropped last one), data blocks, end marker.
struct McBlock {
  uint32_t module, clock;
  std::vector<uint32_t> values;
};
Bytes vram_info(uint8_t modules, const std::vector<uint32_t>& registers, const std::vector<McBlock>& blocks) {
  Bytes b(0x20 - 4, 0);
  auto u8 = [&b](uint32_t at, uint32_t v) {
    if (b.size() < at - 3) b.resize(at - 3, 0);
    b[at - 4] = static_cast<uint8_t>(v);
  };
  auto u16 = [&](uint32_t at, uint32_t v) { u8(at, v); u8(at + 1, v >> 8); };
  auto u32 = [&](uint32_t at, uint32_t v) { u16(at, v); u16(at + 2, v >> 16); };
  u16(0x06, 0x20);
  u8(0x10, modules);
  const uint32_t index_bytes = static_cast<uint32_t>(registers.size() + 2) * 3;
  const uint32_t data_bytes = 4 + 4 * static_cast<uint32_t>(registers.size());
  u16(0x20, index_bytes);
  u16(0x22, data_bytes);
  uint32_t at = 0x24;
  for (uint32_t r : registers) {
    u16(at, r >> 2);
    u8(at + 2, 4);
    at += 3;
  }
  u16(at, 0xFFFF);
  u8(at + 2, 0x80);
  at += 6;
  for (const McBlock& blk : blocks) {
    u32(at, blk.module << 24 | blk.clock);
    for (uint32_t i = 0; i < blk.values.size(); ++i) u32(at + 4 + 4 * i, blk.values[i]);
    at += data_bytes;
  }
  u32(at, 0);
  return b;
}

struct Image {
  Bytes bytes;
  amd_atom::AmdAtomImage image;
  bool open(const Bytes& vram) {
    amdatomtest::ImageBuilder b;
    (void)b.data(amd_atom::data::kVRAM_Info, vram, 2, 1);
    bytes = b.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None;
  }
};

void test_prepare() {
  const Bytes vram = vram_info(2, {kRas, kMisc1, kDllStby},
                               {{0, 1000, {1, 0x00010002, 7}}, {1, 125000, {5, 0x00030004, 8}}, {1, 200000, {6, 0x00050006, 9}}, {0, 3000, {2, 2, 7}}});
  Image img;
  CHECK(img.open(vram));
  for (const McBoard board : {kTahiti, kBonaire, kHawaii}) {
    Board b(board.generation == Generation::Gfx6 ? Gen::Gfx6 : Gen::Gfx7, 0x1D000);
    // Live values: each register's shadow gets them.
    for (const Pair& p : kPairs6) b.gpu.bar.poke(p.live, p.live * 3 + 1);
    for (const Pair& p : kPairs7) b.gpu.bar.poke(p.live, p.live * 5 + 2);
    b.gpu.bar.poke(kMisc0, kGddr5 | (3u << 8));
    b.gpu.bar.poke(kScratch4, 1u << 16);
    b.gpu.mc_io.values[3] = 0xFFF8FFFFu;
    McRegisterTable t;
    CHECK(mc_prepare_register_table(b.access, img.image, board, b.allocator, &t) == McRegisterStatus::Ok);
    for (const Pair& p : kPairs6) CHECK_EQ(b.gpu.bar.peek(p.shadow), p.live * 3 + 1);
    for (const Pair& p : kPairs7) CHECK_EQ(b.gpu.bar.peek(p.shadow), board.generation == Generation::Gfx7 ? p.live * 5 + 2 : 0);
    CHECK(t.range_count == 2 && t.ranges[0].max_mclk_10khz == 125000 && t.ranges[1].max_mclk_10khz == 200000);
    CHECK_EQ(t.count, 5);
    // EMRS from the live (now patched on Hawaii) MISC1: live EMRS upper half = (0x2A0C * 3 + 1) & 0xFFFF0000 = 0.
    CHECK_EQ(t.ranges[0].values[3], 0x0003u);
    CHECK_EQ(t.ranges[0].values[4], board.device_id == 0x67B0 ? 0x0007u : 0x0004u);
    CHECK_EQ(t.address[2].s0, board.generation == Generation::Gfx7 ? dw(kDllStbyLp) : dw(kDllStby));
    // Through the MC_SEQ_IO_DEBUG pair: index 3, bits 18:16 = 1, the others kept; nothing on the other boards.
    const auto io = b.gpu.space_writes(b.gpu.mc_io);
    if (board.device_id == 0x67B0) {
      CHECK(io.size() == 1 && io[0].first == 3 && io[0].second == 0xFFF9FFFFu);
      CHECK_EQ(b.gpu.space_peek(b.gpu.mc_io, 3), 0xFFF9FFFFu);
    } else {
      CHECK(io.empty());
    }
    // Module 0 instead.
    b.gpu.bar.poke(kScratch4, 0);
    CHECK(mc_prepare_register_table(b.access, img.image, board, b.allocator, &t) == McRegisterStatus::Ok && t.ranges[0].max_mclk_10khz == 1000);
    // A module the table does not have.
    b.gpu.bar.poke(kScratch4, 2u << 16);
    CHECK(mc_prepare_register_table(b.access, img.image, board, b.allocator, &t) == McRegisterStatus::NoBiosTable && t.count == 0);
    // A module with no range of its own.
    Image none;
    CHECK(none.open(vram_info(3, {kRas}, {{0, 1000, {1}}})));
    CHECK(mc_prepare_register_table(b.access, none.image, board, b.allocator, &t) == McRegisterStatus::NoRanges);
    // The allocator refuses.
    b.allocator.fail_at = b.allocator.count;
    CHECK(mc_prepare_register_table(b.access, img.image, board, b.allocator, &t) == McRegisterStatus::NoMemory);
    b.allocator.fail_at = -1;
  }
  // A video BIOS without VRAM_Info, or with another revision.
  {
    Board b(Gen::Gfx6, 0x1D000);
    amdatomtest::ImageBuilder ib;
    Bytes bytes = ib.build();
    amd_atom::AmdAtomImage image;
    CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None);
    McRegisterTable t;
    CHECK(mc_prepare_register_table(b.access, image, kTahiti, b.allocator, &t) == McRegisterStatus::NoBiosTable);
    amdatomtest::ImageBuilder ib2;
    (void)ib2.data(amd_atom::data::kVRAM_Info, vram, 2, 2);
    bytes = ib2.build();
    CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None);
    CHECK(mc_prepare_register_table(b.access, image, kTahiti, b.allocator, &t) == McRegisterStatus::NoBiosTable);
  }
  // Every truncation and every bit flip of the BIOS table: a result or a refusal, never a table beyond its bounds.
  Board b(Gen::Gfx7, 0x1D000);
  b.gpu.bar.poke(kScratch4, 1u << 16);
  uint32_t ok = 0;
  for (uint32_t cut = 0; cut < vram.size(); ++cut) {
    Image cutimg;
    if (!cutimg.open(Bytes(vram.begin(), vram.begin() + cut))) continue;
    McRegisterTable t;
    const McRegisterStatus s = mc_prepare_register_table(b.access, cutimg.image, kBonaire, b.allocator, &t);
    CHECK(s == McRegisterStatus::NoBiosTable || s == McRegisterStatus::NoRanges || s == McRegisterStatus::Ok);
    CHECK(t.count <= kMcRegisterArray && t.range_count <= kMcAcTimingEntries);
  }
  for (uint32_t bit = 0; bit < vram.size() * 8; ++bit) {
    Bytes flipped = vram;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Image f;
    if (!f.open(flipped)) continue;
    McRegisterTable t;
    const McRegisterStatus s = mc_prepare_register_table(b.access, f.image, kBonaire, b.allocator, &t);
    ok += s == McRegisterStatus::Ok;
    CHECK(s == McRegisterStatus::Ok || s == McRegisterStatus::NoBiosTable || s == McRegisterStatus::NoRanges ||
          s == McRegisterStatus::TooManyRegisters || s == McRegisterStatus::TooManyRanges);
    CHECK(t.count <= kMcRegisterArray && t.range_count <= kMcAcTimingEntries);
    if (s == McRegisterStatus::Ok) CHECK((t.valid_mask >> t.count) == 0);
  }
  CHECK(ok > 0);
}

void test_threads() {
  const McRegisterTable t = sample_table(kBonaire);
  std::vector<std::thread> threads;
  std::atomic<int> bad{0};
  for (int k = 0; k < 4; ++k) {
    threads.emplace_back([&, k] {
      Bytes first(kCiMcTableBytes, 0), b(kCiMcTableBytes, 0);
      CiMcLevelClocks l;
      l.count = 1 + k;
      for (uint32_t i = 0; i < l.count; ++i) l.mclk_10khz[i] = 100 * (i + 1);
      if (ci_mc_encode(t, l, ByteView(first.data(), first.size())) != McRegisterStatus::Ok) ++bad;
      for (int i = 0; i < 2000; ++i) {
        if (ci_mc_encode(t, l, ByteView(b.data(), b.size())) != McRegisterStatus::Ok || b != first) ++bad;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK_EQ(bad.load(), 0);
}

}  // namespace

int main() {
  test_build_by_hand();
  test_bounds();
  test_hawaii_patch();
  test_range_for();
  test_random();
  test_encode_refusals();
  test_upload_gfx6();
  test_upload_gfx7();
  test_prepare();
  test_threads();
  CHECK(mc_register_status_name(McRegisterStatus::NoRanges) != nullptr);
  if (g_failed == 0) printf("AmdSiMcRegistersTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
