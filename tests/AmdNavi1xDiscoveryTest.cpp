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

// Host test of the Navi 1x IP layout (Navi1x.md 1.3, 5.1, 5.2, 7.1 step 1). Discovery binaries built from AmdgpuCore.IpBlocks.md by
// amd_core's test builder (tests/FakeAmdCoreDiscovery.hpp, used read-only) are placed at the top of the VRAM of amd_core's device model and
// read through load_discovery; the unit then checks them against 1.3 and the generated 5.1 bases. Covered: every chip with the bases and
// versions of the document, Cyan Skillfish "2" with GC 10.1.3 and 10.1.4, the fixed layout of Cyan Skillfish non-"2" (no device access),
// each required block missing, a GC of another chip, a major/minor mismatch, an accepted revision difference, a base mismatch in each used
// segment of every block and an ignored one in an unused segment, SDMA without the GC bases, VCN and DCN absent, a VF, a device that is not
// Navi 1x, a load failure (PSP never ready, no binary), and every bit flip and truncation of a valid binary in VRAM.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCoreDevice.hpp"
#include "FakeAmdCoreDiscovery.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using amdcoretest::DiscoveryBuilder;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarWords = 0x20000;   // 512 KiB
constexpr uint32_t kVramMib = 8192;
constexpr uint32_t kPspBootDone = 0x80000000u;

ac::PciIdentity identity(uint16_t device, uint8_t revision = 0) {
  ac::PciIdentity id;
  id.vendor = 0x1002;
  id.device = device;
  id.revision = revision;
  id.class_code = 3;
  return id;
}

std::vector<uint64_t> bases(const uint32_t* list, size_t count) { return std::vector<uint64_t>(list, list + count); }
template <size_t N>
std::vector<uint64_t> bases(const uint32_t (&list)[N]) { return bases(list, N); }

// The entries a Navi 1x table lists, with 1.3's versions and 5.1's bases.
struct Chip13 {
  uint8_t gc[3], sdma[3], mmhub[3], athub[3], osssys[3], hdp[3], nbio[3], mp[3], thm[3], smuio[3], vcn[3], dcn[3];
};
constexpr Chip13 kNavi10{{10, 1, 10}, {5, 0, 0}, {2, 0, 0}, {2, 0, 0}, {5, 0, 0}, {5, 0, 0}, {2, 3, 0}, {11, 0, 0}, {11, 0, 0}, {11, 0, 0},
                         {2, 0, 0}, {2, 0, 0}};
constexpr Chip13 kNavi14{{10, 1, 1}, {5, 0, 2}, {2, 0, 2}, {2, 0, 2}, {5, 0, 2}, {5, 0, 2}, {2, 3, 0}, {11, 0, 5}, {11, 0, 0}, {11, 0, 0},
                         {2, 0, 2}, {2, 0, 0}};
constexpr Chip13 kNavi12{{10, 1, 2}, {5, 0, 5}, {2, 0, 0}, {2, 0, 0}, {5, 0, 0}, {5, 0, 0}, {2, 3, 0}, {11, 0, 9}, {11, 0, 0}, {11, 0, 0},
                         {2, 0, 2}, {2, 0, 0}};
constexpr Chip13 kCyan2{{10, 1, 3}, {5, 0, 1}, {2, 0, 3}, {2, 0, 3}, {5, 0, 1}, {5, 0, 1}, {2, 1, 1}, {11, 0, 8}, {11, 0, 1}, {11, 0, 8},
                        {2, 0, 3}, {2, 0, 3}};

DiscoveryBuilder::Ip entry(uint16_t hw_id, const uint8_t (&v)[3], std::vector<uint64_t> b, uint8_t instance = 0) {
  DiscoveryBuilder::Ip ip;
  ip.hw_id = hw_id;
  ip.instance = instance;
  ip.major = v[0], ip.minor = v[1], ip.revision = v[2];
  ip.bases = std::move(b);
  return ip;
}

DiscoveryBuilder table_of(const Chip13& c) {
  namespace r = reg;
  DiscoveryBuilder b;
  b.ip_header_version = 3;
  DiscoveryBuilder::Die die;
  die.ips.push_back(entry(ac::hwid::kGc, c.gc, bases(r::gc::kSegmentBases)));
  die.ips.push_back(entry(ac::hwid::kSdma0, c.sdma, bases(r::gc::kSegmentBases, 2)));
  die.ips.push_back(entry(ac::hwid::kSdma1, c.sdma, bases(r::gc::kSegmentBases, 2)));
  die.ips.push_back(entry(ac::hwid::kMmhub, c.mmhub, bases(r::mmhub::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kAthub, c.athub, bases(r::athub::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kOsssys, c.osssys, bases(r::osssys::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kHdp, c.hdp, bases(r::hdp::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kNbif, c.nbio, bases(r::nbio::kSegmentBases, 4)));
  die.ips.push_back(entry(ac::hwid::kMp0, c.mp, bases(r::mp::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kMp1, c.mp, bases(r::mp::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kThm, c.thm, bases(r::thm::kSegmentBases, 1)));
  die.ips.push_back(entry(ac::hwid::kSmuio, c.smuio, bases(r::smuio::kSegmentBases, 2)));
  die.ips.push_back(entry(ac::hwid::kUvd, c.vcn, {0x7800, 0x7E00}));
  die.ips.push_back(entry(ac::hwid::kDmu, c.dcn, {0x12, 0xC0, 0x34C0, 0x9000}));
  b.dies.push_back(die);
  return b;
}

DiscoveryBuilder::Ip* find(DiscoveryBuilder& b, uint16_t hw_id) {
  for (DiscoveryBuilder::Ip& ip : b.dies[0].ips) {
    if (ip.hw_id == hw_id) return &ip;
  }
  return nullptr;
}
void remove(DiscoveryBuilder& b, uint16_t hw_id) {
  auto& ips = b.dies[0].ips;
  for (size_t i = 0; i < ips.size(); ++i) {
    if (ips[i].hw_id == hw_id) {
      ips.erase(ips.begin() + static_cast<long>(i));
      return;
    }
  }
}

struct Bench {
  FakeAmdCoreDevice dev{kBarWords};
  drivertest::FakeDriverTime time;
  ac::AmdCoreMmio mmio{dev.bar, time};
  drivertest::DmaArena arena{1ull << 20};
  ByteBuffer binary{arena};
  ac::DiscoveryTable table;
  IpLayout layout;
  Bench() {
    dev.bar.poke(ac::fixed_reg::kMp0SmnC2pmsg33 * 4, kPspBootDone);
    dev.bar.poke(ac::fixed_reg::kRccConfigMemsize * 4, kVramMib);
  }
  void place(const DiscoveryBuilder& b) {
    dev.vram.clear();
    dev.put_vram((uint64_t{kVramMib} << 20) - ac::kDiscoveryTailBytes, b.build());
  }
  DiscoveryReport run(uint16_t device, bool vf = false) {
    DiscoverInputs in;
    in.identity = identity(device);
    in.virtual_function = vf;
    return discover(mmio, in, binary, table, &layout);
  }
};

void expect_layout_of(const IpLayout& l, const Chip13& c) {
  auto same = [](const BlockLayout& b, const uint8_t (&v)[3]) {
    return b.present && b.version.major == v[0] && b.version.minor == v[1] && b.version.revision == v[2];
  };
  CHECK(l.source == LayoutSource::kDiscoveryTable);
  CHECK(same(l[Block::kGc], c.gc) && same(l[Block::kSdma0], c.sdma) && same(l[Block::kSdma1], c.sdma));
  CHECK(same(l[Block::kMmhub], c.mmhub) && same(l[Block::kAthub], c.athub) && same(l[Block::kOsssys], c.osssys));
  CHECK(same(l[Block::kHdp], c.hdp) && same(l[Block::kNbio], c.nbio) && same(l[Block::kMp0], c.mp) && same(l[Block::kMp1], c.mp));
  CHECK(same(l[Block::kThm], c.thm) && same(l[Block::kSmuio], c.smuio) && same(l[Block::kVcn], c.vcn) && same(l[Block::kDcn], c.dcn));
  CHECK(l.sdma_instances() == 2);
  uint32_t base = 0;
  CHECK(l.segment_base(Block::kGc, 1, &base) && base == 0xA000);
  CHECK(l.segment_base(Block::kNbio, 2, &base) && base == 0xD20);
  CHECK(l.segment_base(Block::kNbio, 3, &base) && base == 0x10400);
  CHECK(l.segment_base(Block::kMp1, 0, &base) && base == 0x16000);
  CHECK(!l.segment_base(Block::kMmhub, 1, &base));
}

void test_every_chip() {
  struct Case {
    uint16_t device;
    const Chip13* chip;
  } cases[] = {{0x731F, &kNavi10}, {0x7340, &kNavi14}, {0x7360, &kNavi12}, {0x13FE, &kCyan2}, {0x143F, &kCyan2}};
  for (const Case& c : cases) {
    Bench b;
    b.place(table_of(*c.chip));
    const DiscoveryReport r = b.run(c.device);
    CHECK(r.status == DiscoveryStatus::kOk && r.load.source == ac::DiscoverySource::kVram);
    expect_layout_of(b.layout, *c.chip);
    CHECK(b.layout.revision_differs == 0);
  }
  // Cyan Skillfish "2" also comes with GC 10.1.4 (1.3).
  Bench b;
  DiscoveryBuilder t = table_of(kCyan2);
  find(t, ac::hwid::kGc)->revision = 4;
  b.place(t);
  CHECK(b.run(0x13FE).status == DiscoveryStatus::kOk && b.layout[Block::kGc].version.revision == 4 && b.layout.revision_differs == 0);
  // ... but a discrete chip's GC must be its own.
  find(t, ac::hwid::kGc)->revision = 5;
  b.place(t);
  const DiscoveryReport bad = b.run(0x13FE);
  CHECK(bad.status == DiscoveryStatus::kVersionMismatch && bad.block == Block::kGc && bad.expected == ac::ip_version(10, 1, 3) &&
        bad.found == ac::ip_version(10, 1, 5));
  CHECK(b.layout.source == LayoutSource::kNone && !b.layout[Block::kGc].present);
}

void test_fixed_layout() {
  // Cyan Skillfish non-"2": no table, the device is not touched.
  for (uint16_t device : {uint16_t{0x13DB}, uint16_t{0x13F9}, uint16_t{0x13FA}, uint16_t{0x13FB}, uint16_t{0x13FC}}) {
    Bench b;
    b.dev.bar.poke(ac::fixed_reg::kMp0SmnC2pmsg33 * 4, 0);   // a PSP poll would time out
    const DiscoveryReport r = b.run(device);
    CHECK(r.status == DiscoveryStatus::kOk && r.load.source == ac::DiscoverySource::kNone);
    CHECK(b.dev.bar.writes().empty() && b.time.total_delay_us() == 0 && b.binary.size() == 0);
    const IpLayout& l = b.layout;
    CHECK(l.source == LayoutSource::kFixed && l.sdma_instances() == 2 && !l[Block::kDcn].present && l[Block::kVcn].present);
    CHECK(l[Block::kGc].version.encoded() == ac::ip_version(10, 1, 3) && l[Block::kNbio].version.encoded() == ac::ip_version(2, 1, 1));
    CHECK(l[Block::kSdma1].version.encoded() == ac::ip_version(5, 0, 1) && l[Block::kMp1].version.encoded() == ac::ip_version(11, 0, 8));
    // 5.1's bases, with 5.1's counts.
    CHECK(l[Block::kGc].base_count == 2 && l[Block::kGc].base[0] == 0x1260 && l[Block::kGc].base[1] == 0xA000);
    CHECK(l[Block::kSdma0].base_count == 2 && l[Block::kSdma0].base[1] == 0xA000);
    CHECK(l[Block::kNbio].base_count == 4 && l[Block::kNbio].base[0] == 0 && l[Block::kNbio].base[1] == 0x14 &&
          l[Block::kNbio].base[2] == 0xD20 && l[Block::kNbio].base[3] == 0x10400);
    CHECK(l[Block::kSmuio].base_count == 2 && l[Block::kSmuio].base[1] == 0x16A00);
    CHECK(l[Block::kMmhub].base[0] == 0x1A000 && l[Block::kAthub].base[0] == 0xC00 && l[Block::kHdp].base[0] == 0xF20 &&
          l[Block::kOsssys].base[0] == 0x10A0 && l[Block::kMp0].base[0] == 0x16000 && l[Block::kThm].base[0] == 0x16600);
    CHECK(l[Block::kVcn].base_count == 2 && l[Block::kVcn].base[0] == 0x7800 && l[Block::kVcn].base[1] == 0x7E00);
    CHECK(!l.gc_info.present && l.revision_differs == 0);
  }
}

void test_missing_and_versions() {
  const uint16_t required[] = {ac::hwid::kGc,     ac::hwid::kSdma0, ac::hwid::kSdma1, ac::hwid::kMmhub, ac::hwid::kAthub, ac::hwid::kOsssys,
                               ac::hwid::kHdp,    ac::hwid::kNbif,  ac::hwid::kMp0,   ac::hwid::kMp1,   ac::hwid::kThm,   ac::hwid::kSmuio};
  const Block blocks[] = {Block::kGc,  Block::kSdma0, Block::kSdma1, Block::kMmhub, Block::kAthub, Block::kOsssys,
                          Block::kHdp, Block::kNbio,  Block::kMp0,   Block::kMp1,   Block::kThm,   Block::kSmuio};
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
    Bench b;
    DiscoveryBuilder t = table_of(kNavi10);
    remove(t, required[i]);
    b.place(t);
    const DiscoveryReport r = b.run(0x731F);
    CHECK(r.status == DiscoveryStatus::kBlockMissing && r.block == blocks[i]);
    CHECK(b.layout.source == LayoutSource::kNone);
    // A major/minor version that is not 1.3's.
    t = table_of(kNavi10);
    find(t, required[i])->minor += 1;
    b.place(t);
    const DiscoveryReport m = b.run(0x731F);
    CHECK(m.status == DiscoveryStatus::kVersionMismatch && m.block == blocks[i]);
    // Another revision: accepted, except for GC.
    t = table_of(kNavi10);
    find(t, required[i])->revision += 1;
    b.place(t);
    const DiscoveryReport rev = b.run(0x731F);
    if (blocks[i] == Block::kGc) {
      CHECK(rev.status == DiscoveryStatus::kVersionMismatch);
    } else {
      CHECK(rev.status == DiscoveryStatus::kOk && b.layout.revision_differs == (1u << static_cast<uint32_t>(blocks[i])));
    }
  }
  // VCN and DCN are optional.
  Bench b;
  DiscoveryBuilder t = table_of(kNavi14);
  remove(t, ac::hwid::kUvd);
  remove(t, ac::hwid::kDmu);
  b.place(t);
  CHECK(b.run(0x7340).status == DiscoveryStatus::kOk && !b.layout[Block::kVcn].present && !b.layout[Block::kDcn].present);
  // A Navi 14 table on a Navi 10 device: GC tells the chips apart.
  b.place(table_of(kNavi14));
  const DiscoveryReport wrong = b.run(0x7310);
  CHECK(wrong.status == DiscoveryStatus::kVersionMismatch && wrong.block == Block::kGc && wrong.expected == ac::ip_version(10, 1, 10));
}

void test_bases() {
  struct Case {
    uint16_t hw_id;
    Block block;
    uint32_t used;
    uint8_t listed;
  } cases[] = {
      {ac::hwid::kGc, Block::kGc, reg::gc::kUsedSegments, 3},          {ac::hwid::kSdma0, Block::kSdma0, reg::gc::kUsedSegments, 2},
      {ac::hwid::kSdma1, Block::kSdma1, reg::gc::kUsedSegments, 2},    {ac::hwid::kMmhub, Block::kMmhub, reg::mmhub::kUsedSegments, 1},
      {ac::hwid::kAthub, Block::kAthub, reg::athub::kUsedSegments, 1}, {ac::hwid::kOsssys, Block::kOsssys, reg::osssys::kUsedSegments, 1},
      {ac::hwid::kHdp, Block::kHdp, reg::hdp::kUsedSegments, 1},       {ac::hwid::kNbif, Block::kNbio, reg::nbio::kUsedSegments, 4},
      {ac::hwid::kMp0, Block::kMp0, reg::mp::kUsedSegments, 1},        {ac::hwid::kMp1, Block::kMp1, reg::mp::kUsedSegments, 1},
      {ac::hwid::kThm, Block::kThm, reg::thm::kUsedSegments, 1},       {ac::hwid::kSmuio, Block::kSmuio, reg::smuio::kUsedSegments, 2},
  };
  CHECK(reg::gc::kUsedSegments == 0x3 && reg::nbio::kUsedSegments == 0x5 && reg::smuio::kUsedSegments == 0x3 && reg::mp::kUsedSegments == 1);
  for (const Case& c : cases) {
    for (uint32_t s = 0; s < c.listed; ++s) {
      Bench b;
      DiscoveryBuilder t = table_of(kNavi12);
      DiscoveryBuilder::Ip* ip = find(t, c.hw_id);
      const uint64_t original = ip->bases[s];
      ip->bases[s] += 0x40;
      b.place(t);
      const DiscoveryReport r = b.run(0x7362);
      if ((c.used >> s) & 1u) {
        CHECK(r.status == DiscoveryStatus::kBaseMismatch && r.block == c.block && r.segment == s && r.expected == original &&
              r.found == original + 0x40);
      } else {
        // A segment no generated register lies in (NBIO 1 and 3, the third GC base) is not checked.
        CHECK(r.status == DiscoveryStatus::kOk && b.layout[c.block].base[s] == original + 0x40);
      }
    }
    // Too few bases for a used segment.
    Bench b;
    DiscoveryBuilder t = table_of(kNavi12);
    find(t, c.hw_id)->bases.resize(0);
    b.place(t);
    const DiscoveryReport r = b.run(0x7362);
    CHECK(r.status == DiscoveryStatus::kBaseMismatch && r.block == c.block && r.segment == 0 && r.found == 0);
  }
}

void test_vf_and_failures() {
  // A Navi 12 VF: the PSP is not polled.
  {
    Bench b;
    b.dev.bar.poke(ac::fixed_reg::kMp0SmnC2pmsg33 * 4, 0);
    b.place(table_of(kNavi12));
    CHECK(b.run(0x7362, true).status == DiscoveryStatus::kOk && b.layout[Block::kGc].version.revision == 2);
  }
  // Bare metal with a PSP that never comes up.
  {
    Bench b;
    b.dev.bar.poke(ac::fixed_reg::kMp0SmnC2pmsg33 * 4, 0);
    b.place(table_of(kNavi10));
    const DiscoveryReport r = b.run(0x731F);
    CHECK(r.status == DiscoveryStatus::kLoadFailed && r.load.error == ac::DiscoveryLoadError::kLocate &&
          r.load.locate == ac::LocateError::kPspNotReady && b.layout.source == LayoutSource::kNone);
  }
  // No binary in VRAM.
  {
    Bench b;
    const DiscoveryReport r = b.run(0x731F);
    CHECK(r.status == DiscoveryStatus::kLoadFailed && r.load.error != ac::DiscoveryLoadError::kNone);
  }
  // Not a Navi 1x device; another vendor.
  {
    Bench b;
    CHECK(b.run(0x73BF).status == DiscoveryStatus::kNotNavi1x && b.dev.bar.writes().empty());
    DiscoverInputs in;
    in.identity = identity(0x731F);
    in.identity.vendor = 0x10DE;
    CHECK(discover(b.mmio, in, b.binary, b.table, &b.layout).status == DiscoveryStatus::kNotNavi1x);
  }
  // A table that is not valid, given to the pure check.
  {
    ac::DiscoveryTable table;
    IpLayout layout;
    CHECK(check_discovery_table(chip_info(Chip::kNavi10), table, identity(0x731F), &layout).status == DiscoveryStatus::kLoadFailed);
  }
  CHECK(discovery_status_name(DiscoveryStatus::kBaseMismatch) != nullptr);
}

void test_bit_flips_and_truncation() {
  const std::vector<uint8_t> good = table_of(kNavi10).build();
  Bench b;
  uint32_t accepted = 0;
  for (size_t byte = 0; byte < good.size(); ++byte) {
    for (int bitn = 0; bitn < 8; ++bitn) {
      std::vector<uint8_t> flipped = good;
      flipped[byte] ^= static_cast<uint8_t>(1u << bitn);
      b.dev.vram.clear();
      b.dev.put_vram((uint64_t{kVramMib} << 20) - ac::kDiscoveryTailBytes, flipped);
      const DiscoveryReport r = b.run(0x731F);
      if (r.status == DiscoveryStatus::kOk) {
        ++accepted;
        expect_layout_of(b.layout, kNavi10);
      } else {
        CHECK(b.layout.source == LayoutSource::kNone);
      }
    }
  }
  // The checksum covers every byte from 10 on; only the header version (bytes 4 to 7) is outside it, and a flip there that amd_core
  // accepts must still give the same layout (checked above).
  CHECK(accepted <= 32);
  // VRAM past the copy reads 0, so a cut inside the trailing zero padding gives the same bytes: cut only up to the last non-zero byte.
  size_t last = good.size();
  while (last > 0 && good[last - 1] == 0) --last;
  for (size_t n = 0; n < last; ++n) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<long>(n));
    b.dev.vram.clear();
    b.dev.put_vram((uint64_t{kVramMib} << 20) - ac::kDiscoveryTailBytes, cut);
    CHECK(b.run(0x731F).status == DiscoveryStatus::kLoadFailed);
  }
}

}  // namespace

int main() {
  test_every_chip();
  test_fixed_layout();
  test_missing_and_versions();
  test_bases();
  test_vf_and_failures();
  test_bit_flips_and_truncation();
  if (g_failed != 0) {
    printf("AmdNavi1xDiscoveryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDiscoveryTest: all passed\n");
  return 0;
}
