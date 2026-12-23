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

// Frequency tables and RPMh votes of the Adreno GMU unit (AdrenoGmu/AdrenoGmuVotes, docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.1, 10.6, 10.10,
// 15.1 and 15.2). Golden values are worked out by hand in the comments from the document's formulas.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuCommandDb.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuCommandDb;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

void test_frequency_table() {
  // Unsorted, a duplicate, a 0 Hz point and one not allowed on this speed bin.
  const OperatingPoint points[] = {
      {600'000'000, 128, 4'000'000, 0, 0x1}, {300'000'000, 48, 1'000'000, 0, 0x3}, {0, 0, 0, 0, 0},
      {450'000'000, 64, 2'000'000, 0, 0x2},  {300'000'000, 48, 1'000'000, 0, 0x3}, {800'000'000, 256, 8'000'000, 0, 0},
  };
  FrequencyTable table;
  CHECK(build_frequency_table(points, 0x1, kMaxGpuLevels, &table));
  CHECK(table.count == 4 && !table.truncated);
  CHECK(table.entry[0].hz == 0 && table.entry[1].hz == 300'000'000 && table.entry[2].hz == 600'000'000 && table.entry[3].hz == 800'000'000);
  CHECK(table.max_hz() == 800'000'000);
  // No speed-bin filter: the 450 MHz point is in.
  CHECK(build_frequency_table(points, 0, kMaxGpuLevels, &table) && table.count == 5 && table.entry[2].hz == 450'000'000);
  // The GMU table holds 6 entries: of 7 points the lowest 5 are kept.
  std::vector<OperatingPoint> many;
  for (uint32_t i = 7; i >= 1; --i) many.push_back({i * 100'000'000ull, i, 0, 0, 0});
  CHECK(build_frequency_table(ArrayView<const OperatingPoint>(many.data(), many.size()), 0, kMaxGmuLevels, &table));
  CHECK(table.count == 6 && table.truncated && table.entry[5].hz == 500'000'000 && table.entry[1].hz == 100'000'000);
  // An empty device tree gives only the "off" level.
  CHECK(build_frequency_table({}, 0, kMaxGpuLevels, &table) && table.count == 1 && table.entry[0].hz == 0);
  CHECK(!build_frequency_table(points, 0, 0, &table));
  CHECK(!build_frequency_table(points, 0, 33, &table));

  // The bandwidth table follows the GPU table (section 7.1 step 2).
  CHECK(build_frequency_table(points, 0x1, kMaxGpuLevels, &table));
  BandwidthLevels bw;
  build_bandwidth_levels(table, &bw);
  CHECK(bw.count == 4 && bw.kbps[0] == 0 && bw.kbps[1] == 1'000'000 && bw.kbps[3] == 8'000'000 && bw.max_kbps() == 8'000'000);
  CHECK(bw.index_of(4'000'000) == 2 && bw.index_of(1234) == 3);
  CHECK(gmu_scales_bandwidth(chip(0x43050a01), bw) && !gmu_scales_bandwidth(chip(0x06050002), bw));
  BandwidthLevels one;
  one.count = 1;
  CHECK(!gmu_scales_bandwidth(chip(0x43050a01), one));
}

void test_rail_parsing() {
  FakeAdrenoGmuCommandDb db;
  db.add_rail("gfx.lvl", 0x30000, {16, 48, 64, 128, 192, 256});
  RailLevels rail;
  CHECK(read_rail(db, "gfx.lvl", &rail) == VoteStatus::Ok && rail.count == 6 && rail.level[5] == 256);
  CHECK(read_rail(db, "nope.lvl", &rail) == VoteStatus::NoResource);
  // A zero inside the list is kept; only trailing zeros go.
  const uint8_t inner_zero[] = {16, 0, 0, 0, 64, 0, 0, 0};
  CHECK(parse_rail_levels(inner_zero, &rail) == VoteStatus::Ok && rail.count == 3 && rail.level[1] == 0);
  const uint8_t zeros[] = {0, 0, 0, 0};
  CHECK(parse_rail_levels(zeros, &rail) == VoteStatus::BadAuxData);
  CHECK(parse_rail_levels({}, &rail) == VoteStatus::BadAuxData);
  const uint8_t odd[] = {16, 0, 48};
  CHECK(parse_rail_levels(odd, &rail) == VoteStatus::BadAuxData);
  // 33 non-zero corners is not a corner list; 32 plus zero padding is.
  std::vector<uint8_t> big;
  for (int i = 0; i < 33; ++i) big.push_back(1), big.push_back(0);
  CHECK(parse_rail_levels(ConstByteView(big.data(), big.size()), &rail) == VoteStatus::BadAuxData);
  big[64] = 0;
  CHECK(parse_rail_levels(ConstByteView(big.data(), big.size()), &rail) == VoteStatus::Ok && rail.count == 32);

  // Every prefix and every bit flip of a valid list: no crash, and any answer is self-consistent.
  const std::vector<uint8_t> valid = db.resources["gfx.lvl"].aux;
  for (size_t n = 0; n <= valid.size(); ++n) {
    const VoteStatus s = parse_rail_levels(ConstByteView(valid.data(), n), &rail);
    CHECK((s == VoteStatus::Ok) == (n % 2 == 0 && n >= 2));
    if (s == VoteStatus::Ok) CHECK(rail.count >= 1 && rail.count <= RailLevels::kMaxLevels && rail.level[rail.count - 1] != 0);
  }
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = valid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const VoteStatus s = parse_rail_levels(ConstByteView(flipped.data(), flipped.size()), &rail);
    CHECK(s == VoteStatus::Ok);   // any 16-bit pattern is a corner; the list stays non-empty
    CHECK(rail.count >= 1 && rail.level[rail.count - 1] != 0);
  }
}

void test_arc_votes() {
  RailLevels gfx{{16, 48, 64, 128, 192, 256}, 6};
  RailLevels mx{{16, 48, 64, 128, 192, 256, 320}, 7};
  uint32_t vote = 0;
  CHECK(arc_vote(0, gfx, mx, &vote) == VoteStatus::Ok && vote == 0x00100000);   // P[0] = 16, s = 0, p = 0
  CHECK(arc_vote(100, gfx, mx, &vote) == VoteStatus::Ok && vote == 0x00800303);   // P[3] = 128, mx index of 128 = 3
  CHECK(arc_vote(256, gfx, mx, &vote) == VoteStatus::Ok && vote == 0x01000505);
  CHECK(arc_vote(300, gfx, mx, &vote) == VoteStatus::LevelTooHigh && vote == 0);
  // The secondary index follows the chosen primary corner, not the requested level, and is clamped to the last corner.
  RailLevels short_mx{{16, 48}, 2};
  CHECK(arc_vote(100, gfx, short_mx, &vote) == VoteStatus::Ok && vote == 0x00800103);
  RailLevels coarse_mx{{100, 200}, 2};
  CHECK(arc_vote(50, gfx, coarse_mx, &vote) == VoteStatus::Ok && vote == 0x00400002);   // P[2] = 64 -> first mx >= 64 is 100 at 0

  FakeAdrenoGmuCommandDb db;
  db.add_rail("gfx.lvl", 0x30000, {16, 48, 64, 128, 192, 256});
  db.add_rail("mx.lvl", 0x30010, {16, 48, 64, 128, 192, 256, 320});
  db.add_rail("cx.lvl", 0x30020, {16, 48, 64, 128});
  const OperatingPoint gpu_points[] = {{300'000'000, 48, 0, 0, 0}, {600'000'000, 128, 0, 0, 0}};
  FrequencyTable gpu, gmu;
  CHECK(build_frequency_table(gpu_points, 0, kMaxGpuLevels, &gpu));
  uint32_t votes[3] = {};
  CHECK(build_gx_votes(db, gpu, votes) == VoteStatus::Ok);
  CHECK(votes[0] == 0x00100000 && votes[1] == 0x00300101 && votes[2] == 0x00800303);
  // gmxc.lvl, when cmd-db has it, is the secondary rail instead of mx.lvl.
  db.add_rail("gmxc.lvl", 0x30030, {48, 128});
  CHECK(build_gx_votes(db, gpu, votes) == VoteStatus::Ok);
  CHECK(votes[0] == 0x00100000 && votes[1] == 0x00300001 && votes[2] == 0x00800103);
  uint32_t two[2];
  CHECK(build_gx_votes(db, gpu, two) == VoteStatus::TooManyLevels);
  const OperatingPoint gmu_points[] = {{200'000'000, 64, 0, 0, 0}};
  CHECK(build_frequency_table(gmu_points, 0, kMaxGmuLevels, &gmu));
  CHECK(build_cx_votes(db, gmu, votes) == VoteStatus::Ok && votes[0] == 0x00100000 && votes[1] == 0x00400202);
  db.resources.erase("cx.lvl");
  CHECK(build_cx_votes(db, gmu, votes) == VoteStatus::NoResource);
  db.resources.erase("gfx.lvl");
  CHECK(build_gx_votes(db, gpu, votes) == VoteStatus::NoResource);
}

void test_dependency_votes() {
  FakeAdrenoGmuCommandDb db;
  db.add_rail("gfx.lvl", 0x30000, {16, 48, 64, 128, 192, 256});
  db.add_rail("mx.lvl", 0x30010, {16, 48, 64, 128});
  const OperatingPoint points[] = {{300'000'000, 50, 0, 0, 0}, {900'000'000, 300, 0, 0, 0}};
  FrequencyTable gpu;
  CHECK(build_frequency_table(points, 0, kMaxGpuLevels, &gpu));
  uint32_t votes[3] = {};
  CHECK(build_dependency_votes(db, gpu, votes) == VoteStatus::Ok);
  // Level 50: mx index 2 -> 0x3fff << 14 | 2 << 8 | 0xff = 0x0fffc2ff. Level 300: above every mx corner, clamped to 3.
  CHECK(votes[0] == 0xffffffffu && votes[1] == 0x0fffc2ffu && votes[2] == 0x0fffc3ffu);
  // With gbx.lvl, bits 25:20 hold the gbx index of the chosen gfx corner: level 50 -> gfx 64 -> gbx index 0.
  db.add_rail("gbx.lvl", 0x30040, {64, 128});
  CHECK(build_dependency_votes(db, gpu, votes) == VoteStatus::LevelTooHigh);   // level 300 is above every gfx corner
  const OperatingPoint lower[] = {{300'000'000, 50, 0, 0, 0}, {600'000'000, 192, 0, 0, 0}};
  CHECK(build_frequency_table(lower, 0, kMaxGpuLevels, &gpu));
  CHECK(build_dependency_votes(db, gpu, votes) == VoteStatus::Ok);
  // Level 192: mx clamped to 3, gfx 192 -> gbx corner >= 192: none -> last (1).
  CHECK(votes[1] == 0x0c0fc2ffu && votes[2] == ((0x0fffc3ffu & ~0x03f00000u) | (1u << 20)));
  db.resources.erase("mx.lvl");
  CHECK(build_dependency_votes(db, gpu, votes) == VoteStatus::NoResource);
}

FakeAdrenoGmuCommandDb bcm_db() {
  FakeAdrenoGmuCommandDb db;
  db.add_bcm("SH0", 0x50000, 1'000'000, 32, 0);
  db.add_bcm("MC0", 0x50004, 1'000'000, 8, 1);
  db.add_bcm("ACV", 0x5000c, 1'000'000, 0, 1);
  db.add_raw("CN0", 0x5007c, {1, 0, 0, 0, 1, 0, 2, 0});
  return db;
}

void test_bcm_votes() {
  BcmDescription bcm;
  const uint8_t aux[] = {0x40, 0x42, 0x0f, 0x00, 0x10, 0x00, 0x05, 0x00};
  CHECK(parse_bcm(aux, &bcm) == VoteStatus::Ok && bcm.unit == 1'000'000 && bcm.width == 16 && bcm.vcd == 5);
  const uint8_t zero_unit[] = {0, 0, 0, 0, 16, 0, 1, 0};
  CHECK(parse_bcm(zero_unit, &bcm) == VoteStatus::BadAuxData);
  for (size_t n = 0; n < sizeof(aux); ++n) CHECK(parse_bcm(ConstByteView(aux, n), &bcm) == VoteStatus::BadAuxData);
  for (size_t bit = 0; bit < sizeof(aux) * 8; ++bit) {
    uint8_t flipped[sizeof(aux)];
    for (size_t i = 0; i < sizeof(aux); ++i) flipped[i] = aux[i];
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const VoteStatus s = parse_bcm(flipped, &bcm);
    CHECK(s == VoteStatus::Ok && bcm.unit != 0);   // no single flip makes the unit 0 here
  }

  const BcmDescription desc[] = {{0x50000, 1'000'000, 32, 0}, {0x50004, 1'000'000, 8, 1}, {0x5000c, 1'000'000, 0, 1}};
  const ChipInfo& a740 = chip(0x43050a01);
  // 2'000'000 kBps: SH0 2e6 * 32 / 16 * 1000 / 1e6 = 4000 (commit: MC0 has another VCD); MC0 2e6 * 8 / 4 * 1000 / 1e6 = 4000 (no commit: ACV shares
  // its VCD); ACV fixed, below the 16500000 threshold: valid, y = 0, commit (last).
  CHECK(bcm_vote(a740, desc, 0, 2'000'000) == 0x63e80fa0u);
  CHECK(bcm_vote(a740, desc, 1, 2'000'000) == 0x23e80fa0u);
  CHECK(bcm_vote(a740, desc, 2, 2'000'000) == 0x60000000u);
  CHECK(bcm_vote(a740, desc, 2, 17'000'000) == 0x60000008u);           // above the threshold: the bit 3 perfmode flag
  CHECK(bcm_vote(a740, desc, 0, 17'000'000) == 0x6fffffffu);           // 34000 clamped to 0x3fff for x and y
  CHECK(bcm_vote(a740, desc, 0, 0) == 0x40000000u && bcm_vote(a740, desc, 1, 0) == 0);   // 0 kBps: commit only
  CHECK(bcm_vote(a740, desc, 0, 1) == 0x60004001u);                    // 1 * 32 / 16 * 1000 / 1e6 = 0 -> clamped to 1
  // A6xx (A623): x = 0, and the fixed BCM always votes performance mode.
  const ChipInfo& a623 = chip(0x06020300);
  CHECK(bcm_vote(a623, desc, 0, 2'000'000) == 0x60000fa0u);
  CHECK(bcm_vote(a623, desc, 2, 1) == 0x60000008u);
  // A750: perfmode flag bit 2, threshold 10687500.
  const ChipInfo& a750 = chip(0x43051401);
  CHECK(bcm_vote(a750, desc, 2, 10'687'500) == 0x60000004u && bcm_vote(a750, desc, 2, 10'687'499) == 0x60000000u);
}

void test_generated_table() {
  FakeAdrenoGmuCommandDb db = bcm_db();
  const ChipInfo& a740 = chip(0x43050a01);
  BandwidthLevels levels;
  levels.count = 3;
  levels.kbps[1] = 2'000'000;
  levels.kbps[2] = 17'000'000;
  BandwidthTable table;
  CHECK(build_generated_bandwidth_table(db, a740, levels, &table) == VoteStatus::Ok);
  CHECK(table.levels == 3 && table.ddr_commands == 3 && table.cnoc_commands == 1 && table.cnoc_wait == 1);
  CHECK(table.ddr_address[0] == 0x50000 && table.ddr_address[1] == 0x50004 && table.ddr_address[2] == 0x5000c && table.cnoc_address[0] == 0x5007c);
  CHECK(table.ddr_wait == 0x5);   // level 0: SH0 and ACV carry the commit bit
  CHECK(table.ddr_data[0][0] == 0x40000000u && table.ddr_data[0][1] == 0 && table.ddr_data[0][2] == 0x40000000u);
  CHECK(table.ddr_data[1][0] == 0x63e80fa0u && table.ddr_data[1][1] == 0x23e80fa0u && table.ddr_data[1][2] == 0x60000000u);
  CHECK(table.ddr_data[2][2] == 0x60000008u);
  CHECK(table.cnoc_data[0][0] == 0x40000000u && table.cnoc_data[1][0] == 0x60000001u);
  levels.count = 17;
  CHECK(build_generated_bandwidth_table(db, a740, levels, &table) == VoteStatus::TooManyLevels);
  levels.count = 3;
  db.resources.erase("CN0");
  CHECK(build_generated_bandwidth_table(db, a740, levels, &table) == VoteStatus::NoResource);
  FakeAdrenoGmuCommandDb broken = bcm_db();
  broken.add_raw("MC0", 0x50004, {1, 2, 3});
  CHECK(build_generated_bandwidth_table(broken, a740, levels, &table) == VoteStatus::BadAuxData);
  CHECK(build_generated_bandwidth_table(broken, chip(0x06050002), levels, &table) == VoteStatus::NoResource);   // A650 lists no BCMs
}

void test_fixed_table() {
  FakeAdrenoGmuCommandDb db = bcm_db();
  BandwidthTable table;
  CHECK(build_fixed_bandwidth_table(db, tables::kBandwidthA740, &table) == VoteStatus::Ok);
  CHECK(table.levels == 1 && table.ddr_address[0] == 0x50000 && table.ddr_address[2] == 0x5000c && table.cnoc_address[0] == 0x5007c);
  CHECK(table.ddr_wait == 0x7 && table.cnoc_data[1][0] == 0x60000001u);
  CHECK(build_fixed_bandwidth_table(db, tables::kBandwidthA619, &table) == VoteStatus::Ok);
  CHECK(table.levels == 13 && table.ddr_address[2] == 0x50080 && table.ddr_data[12][0] == 0x60003fceu && table.ddr_data[12][2] == 0x60000008u);
  db.resources.erase("ACV");
  CHECK(build_fixed_bandwidth_table(db, tables::kBandwidthA740, &table) == VoteStatus::NoResource);
  CHECK(build_fixed_bandwidth_table(db, tables::kBandwidthA650, &table) == VoteStatus::Ok);   // fixed addresses need no cmd-db
}

void test_ab_vote() {
  const ChipInfo& a750 = chip(0x43051401);
  // 1e6 * 25 / 100 = 250000; * 65534 / 4e6 = 4095.
  CHECK(bandwidth_vote_word(a750, 3, 1'000'000, 4'000'000) == 0x0fff0103u);
  CHECK(bandwidth_vote_word(a750, 3, 0, 4'000'000) == 3);
  CHECK(bandwidth_vote_word(a750, 1, 1, 4'000'000) == ((1u << 16) | 0x101u));   // clamped up to 1
  CHECK(bandwidth_vote_word(a750, 5, 4'000'000, 4'000'000) == ((16383u << 16) | 0x105u));
  CHECK(bandwidth_vote_word(chip(0x43050a01), 3, 1'000'000, 4'000'000) == 3);   // A740: no AB vote
}

}  // namespace

int main() {
  test_frequency_table();
  test_rail_parsing();
  test_arc_votes();
  test_dependency_votes();
  test_bcm_votes();
  test_generated_table();
  test_fixed_table();
  test_ab_vote();
  if (g_failed) {
    printf("AdrenoGmuVotesTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuVotesTest: all passed\n");
  return 0;
}
