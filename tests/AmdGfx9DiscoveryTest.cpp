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

// Host test of the Renoir / Green Sardine discovery check (docs/Hardware/AMD/Vega.md 4.2, 1.3, 18 step 1): the expected-block list against
// the unit's own fixed bases, a table built from 4.2 passing for both chips, and each refusal (wrong chip, invalid table, a missing block,
// too few segments, a base off by one, the wrong GC version), the version-mismatch report, the table read through parse_discovery with
// truncations and bit flips (every one either refused by the parser or by the check, never accepted with wrong bases), and several
// threads checking at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Discovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Discovery.hpp"

using namespace hardware::amd_gfx9;
using hardware::amd_core::DiscoveryError;
using hardware::amd_core::DiscoveryTable;
using hardware::amd_core::Ip;
using amdgfx9test::build_discovery;
using amdgfx9test::renoir_entries;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The table is about 13 KiB: keep it off the stack.
DiscoveryTable& scratch_table() {
  static DiscoveryTable table;
  return table;
}

DiscoveryCheck check_bytes(const std::vector<uint8_t>& binary, Chip chip, DiscoveryError* parse_error = nullptr) {
  DiscoveryTable& table = scratch_table();
  const DiscoveryError e = hardware::amd_core::parse_discovery(ConstByteView(binary.data(), binary.size()), table);
  if (parse_error) *parse_error = e;
  return check_discovery(table, chip);
}

size_t index_of(const std::vector<amdgfx9test::DiscoveryEntry>& entries, Ip ip, uint8_t instance = 0) {
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].hw_id == amdgfx9test::hw_id_of(ip) && entries[i].instance == instance) return i;
  }
  return entries.size();
}

void test_expected_blocks_match_fixed_bases() {
  // The blocks the unit addresses through Bases must carry the same segment bases in the 4.2 list the check uses.
  const Bases b = bases(Chip::kRenoir);
  bool saw_gc = false, saw_mmhub = false, saw_nbio = false, saw_mp1 = false, saw_thm = false, saw_hdp = false, saw_osssys = false;
  for (const ExpectedBlock& block : renoir_expected_blocks()) {
    switch (block.ip) {
      case Ip::kGc:
        saw_gc = true;
        for (int s = 0; s < 3; ++s) CHECK_EQ(block.segment[s], b.gc[s]);
        break;
      case Ip::kMmhub:
        saw_mmhub = true;
        CHECK_EQ(block.segment[0], b.mmhub[0]);
        CHECK_EQ(block.segment[1], b.mmhub[1]);
        break;
      case Ip::kNbio:
        saw_nbio = true;
        for (int s = 0; s < 4; ++s) CHECK_EQ(block.segment[s], b.nbio[s]);
        break;
      case Ip::kMp1: saw_mp1 = true; CHECK_EQ(block.segment[0], b.mp1); break;
      case Ip::kThm: saw_thm = true; CHECK_EQ(block.segment[0], b.thm); break;
      case Ip::kHdp: saw_hdp = true; CHECK_EQ(block.segment[0], b.hdp); break;
      case Ip::kOsssys: saw_osssys = true; CHECK_EQ(block.segment[0], b.osssys); break;
      case Ip::kSdma0: CHECK_EQ(block.segment[0], b.sdma[0]); break;
      case Ip::kAthub: CHECK_EQ(block.segment[0], b.athub); break;
      case Ip::kMp0: CHECK_EQ(block.segment[0], b.mp0); break;
      case Ip::kSmuio: CHECK_EQ(block.segment[0], b.smuio[0]); CHECK_EQ(block.segment[1], b.smuio[1]); break;
      case Ip::kDf: CHECK_EQ(block.segment[0], b.df); break;
      default: break;
    }
    CHECK(block.segment_count >= 1 && block.segment_count <= 5);
  }
  CHECK(saw_gc && saw_mmhub && saw_nbio && saw_mp1 && saw_thm && saw_hdp && saw_osssys);
  CHECK_EQ(bases(Chip::kGreenSardine).gc[0], b.gc[0]);   // 4.2: one table for both chips
}

void test_good_table() {
  for (Chip chip : {Chip::kRenoir, Chip::kGreenSardine}) {
    DiscoveryError e = DiscoveryError::kBadLayout;
    const DiscoveryCheck c = check_bytes(build_discovery(renoir_entries(chip)), chip, &e);
    CHECK(e == DiscoveryError::kNone);
    CHECK(c.ok());
    CHECK_EQ(c.version_mismatches, 0);
    CHECK_EQ(c.sdma_instances, 1);
  }
  // Extra blocks the unit does not use (VCN JPEG, a second SDMA) do not matter.
  std::vector<amdgfx9test::DiscoveryEntry> entries = renoir_entries(Chip::kRenoir);
  amdgfx9test::DiscoveryEntry extra;
  extra.hw_id = hardware::amd_core::hwid::kSdma1;
  extra.major = 4;
  extra.minor = 1;
  extra.revision = 2;
  extra.bases = {0x1860, 0x0240AC00};
  entries.push_back(extra);
  CHECK(check_bytes(build_discovery(entries), Chip::kRenoir).ok());
}

void test_refusals() {
  const std::vector<amdgfx9test::DiscoveryEntry> good = renoir_entries(Chip::kRenoir);
  // A chip with fixed tables is never checked against discovery.
  CHECK(check_bytes(build_discovery(good), Chip::kVega10).error == DiscoveryCheckError::kNotDiscoveryChip);
  CHECK(check_bytes(build_discovery(good), Chip::kRaven).error == DiscoveryCheckError::kNotDiscoveryChip);
  // An invalid table.
  {
    std::vector<uint8_t> bad = build_discovery(good);
    bad[0] ^= 1;
    DiscoveryError e = DiscoveryError::kNone;
    CHECK(check_bytes(bad, Chip::kRenoir, &e).error == DiscoveryCheckError::kInvalidTable);
    CHECK(e == DiscoveryError::kBadSignature);
  }
  // Every expected block, removed in turn.
  for (const ExpectedBlock& block : renoir_expected_blocks()) {
    std::vector<amdgfx9test::DiscoveryEntry> entries = good;
    const size_t i = index_of(entries, block.ip, block.instance);
    CHECK(i < entries.size());
    entries.erase(entries.begin() + long(i));
    const DiscoveryCheck c = check_bytes(build_discovery(entries), Chip::kRenoir);
    CHECK(c.error == DiscoveryCheckError::kMissingBlock);
    CHECK(c.ip == block.ip);
    CHECK_EQ(c.instance, block.instance);
  }
  // Too few segments: the NBIO entry without its last base.
  {
    std::vector<amdgfx9test::DiscoveryEntry> entries = good;
    entries[index_of(entries, Ip::kNbio)].bases.pop_back();
    const DiscoveryCheck c = check_bytes(build_discovery(entries), Chip::kRenoir);
    CHECK(c.error == DiscoveryCheckError::kTooFewSegments);
    CHECK(c.ip == Ip::kNbio);
    CHECK_EQ(c.expected, 5);
    CHECK_EQ(c.found, 4);
  }
  // Every base of every block, one off in turn.
  for (const ExpectedBlock& block : renoir_expected_blocks()) {
    for (uint8_t s = 0; s < block.segment_count; ++s) {
      std::vector<amdgfx9test::DiscoveryEntry> entries = good;
      entries[index_of(entries, block.ip, block.instance)].bases[s] += 1;
      const DiscoveryCheck c = check_bytes(build_discovery(entries), Chip::kRenoir);
      CHECK(c.error == DiscoveryCheckError::kBaseMismatch);
      CHECK(c.ip == block.ip);
      CHECK_EQ(c.segment, s);
      CHECK_EQ(c.expected, block.segment[s]);
      CHECK_EQ(c.found, block.segment[s] + 1);
    }
  }
  // More bases than 4.2 lists are fine.
  {
    std::vector<amdgfx9test::DiscoveryEntry> entries = good;
    entries[index_of(entries, Ip::kThm)].bases.push_back(0x1234);
    CHECK(check_bytes(build_discovery(entries), Chip::kRenoir).ok());
  }
  // GC 9.4.0 is not a Renoir.
  {
    std::vector<amdgfx9test::DiscoveryEntry> entries = good;
    entries[index_of(entries, Ip::kGc)].minor = 4;
    const DiscoveryCheck c = check_bytes(build_discovery(entries), Chip::kRenoir);
    CHECK(c.error == DiscoveryCheckError::kWrongGc);
    CHECK_EQ(c.expected, hardware::amd_core::ip_version(9, 3, 0));
    CHECK_EQ(c.found, hardware::amd_core::ip_version(9, 4, 0));
  }
  CHECK(discovery_check_error_name(DiscoveryCheckError::kBaseMismatch)[0] != '?');
}

void test_version_report() {
  // Renoir's MP1 is 12.0.0 and Green Sardine's 12.0.1 (1.3): a Renoir table read for Green Sardine reports MP0 and MP1 but passes.
  const DiscoveryCheck c = check_bytes(build_discovery(renoir_entries(Chip::kRenoir)), Chip::kGreenSardine);
  CHECK(c.ok());
  CHECK((c.version_mismatches & version_bit(CheckedVersion::kMp1)) != 0);
  CHECK((c.version_mismatches & version_bit(CheckedVersion::kMp0)) != 0);
  CHECK((c.version_mismatches & version_bit(CheckedVersion::kSdma)) == 0);
  std::vector<amdgfx9test::DiscoveryEntry> entries = renoir_entries(Chip::kRenoir);
  entries[index_of(entries, Ip::kSdma0)].revision ^= 1;
  entries[index_of(entries, Ip::kHdp)].minor ^= 1;
  const DiscoveryCheck d = check_bytes(build_discovery(entries), Chip::kRenoir);
  CHECK(d.ok());
  CHECK_EQ(d.version_mismatches, version_bit(CheckedVersion::kSdma) | version_bit(CheckedVersion::kHdp));
}

void test_truncation_and_bit_flips() {
  const std::vector<uint8_t> good = build_discovery(renoir_entries(Chip::kRenoir));
  for (size_t n = 0; n < good.size(); ++n) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + long(n));
    CHECK(!check_bytes(cut, Chip::kRenoir).ok());
  }
  // A flipped bit is caught by a checksum; with the checksums sealed again it is caught by the check, or it lies outside what the check
  // reads (a version field, padding), in which case the table must still name the expected bases.
  uint32_t accepted_after_reseal = 0;
  for (size_t byte = 0; byte < good.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = good;
      flipped[byte] ^= uint8_t(1u << bit);
      CHECK(!check_bytes(flipped, Chip::kRenoir).ok() || byte < 10);   // bytes 0-9 lie outside the binary checksum
      amdgfx9test::reseal(flipped);
      const DiscoveryCheck c = check_bytes(flipped, Chip::kRenoir);
      if (c.ok()) {
        ++accepted_after_reseal;
        const DiscoveryTable& t = scratch_table();
        for (const ExpectedBlock& block : renoir_expected_blocks()) {
          const hardware::amd_core::IpEntry* e = t.find(block.ip, block.instance);
          CHECK(e != nullptr);
          if (e) for (uint8_t s = 0; s < block.segment_count; ++s) CHECK_EQ(e->base[s], block.segment[s]);
        }
      }
    }
  }
  CHECK(accepted_after_reseal > 0);   // e.g. a flip in a version byte the check only reports
}

void test_threads() {
  const std::vector<uint8_t> good = build_discovery(renoir_entries(Chip::kRenoir));
  std::vector<std::thread> threads;
  int failures[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      static thread_local DiscoveryTable table;
      for (int i = 0; i < 200; ++i) {
        if (hardware::amd_core::parse_discovery(ConstByteView(good.data(), good.size()), table) != DiscoveryError::kNone ||
            !check_discovery(table, Chip::kRenoir).ok()) {
          ++failures[t];
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int f : failures) CHECK_EQ(f, 0);
}

}  // namespace

int main() {
  test_expected_blocks_match_fixed_bases();
  test_good_table();
  test_refusals();
  test_version_report();
  test_truncation_and_bit_flips();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9DiscoveryTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9DiscoveryTest: all passed\n");
  return 0;
}
