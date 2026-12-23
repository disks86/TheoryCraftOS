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

// Host test of the IP discovery parser (AmdgpuCore.md 7.2 and AmdgpuCore.IpBlocks.md): binaries built by FakeAmdCoreDiscovery.hpp with
// header versions 1 and 2 and IP table versions 2, 3 and 4 (32- and 64-bit bases), the GC table formulas of every version, the VCN
// capability bits, harvesting (table, per-entry nibble, the VCN quirk), the optional tables, the fixed tables of the older chips, register
// address calculation, and every truncated prefix and every single-bit flip of a full binary.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"

using namespace hardware::amd_core;
using amdcoretest::DiscoveryBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

DiscoveryTable g_table;   // (large: kept out of the stack)

DiscoveryError parse(const std::vector<uint8_t>& b) { return parse_discovery(ConstByteView(b.data(), b.size()), g_table); }

PciIdentity identity(uint16_t device, uint8_t revision) {
  PciIdentity id;
  id.vendor = 0x1002;
  id.device = device;
  id.revision = revision;
  id.class_code = 3;
  return id;
}

DiscoveryBuilder navi21_like() {
  DiscoveryBuilder b;
  b.ip_header_version = 3;
  DiscoveryBuilder::Die die;
  die.ips.push_back({hwid::kGc, 0, 10, 3, 0, 0x21, {0x1260, 0xA000, 0x2402C00}});
  die.ips.push_back({hwid::kSdma0, 0, 5, 2, 0, 0, {0x1260, 0xA000}});
  die.ips.push_back({hwid::kSdma0, 1, 5, 2, 0, 0, {0x1260, 0xA000}});
  die.ips.push_back({hwid::kUvd, 0, 3, 0, 0x80 | 0x02, 0, {0x7800, 0x7E00}});   // encode disabled, revision 2
  die.ips.push_back({hwid::kUvd, 1, 3, 0, 0x40 | 0x02, 0, {0x7A00}});           // decode disabled
  die.ips.push_back({999, 0, 1, 0, 0, 0, {0x10}});                              // unknown hardware ID: skipped
  die.ips.push_back({hwid::kMmhub, 16, 2, 1, 0, 0, {0x1A000}});                 // instance 16: skipped
  die.ips.push_back({hwid::kNbif, 0, 3, 3, 0, 0, {0, 0x14, 0xD20, 0x10400, 0x241B000, 0x4040000}});
  b.dies.push_back(die);
  b.gc = DiscoveryBuilder::gc_table(1, 1, 100,
                                    {{0x0C, 4}, {0x10, 5}, {0x14, 0}, {0x18, 4}, {0x1C, 16}, {0x20, 1024}, {0x38, 32}, {0x3C, 16},
                                     {0x40, 32}, {0x44, 64}, {0x48, 1}, {0x4C, 2}});
  b.harvest = true;
  b.harvest_list = {{hwid::kUvd, 1}, {hwid::kSdma0, 1}};
  b.vcn = DiscoveryBuilder::vcn_table({{0, 0x5}, {1, 0}});
  return b;
}

void test_basic() {
  const std::vector<uint8_t> bin = navi21_like().build();
  CHECK(parse(bin) == DiscoveryError::kNone);
  const DiscoveryTable& t = g_table;
  CHECK(t.valid && t.version_major == 1 && t.binary_size == bin.size() && t.ip_header_version == 3 && t.dies == 1);
  CHECK(t.entry_count == 6 && t.skipped_entries == 2);
  const IpEntry* gc = t.find(Ip::kGc);
  CHECK(gc && gc->version.base() == ip_version(10, 3, 0) && gc->version.variant == 2 && gc->version.subrevision == 1);
  CHECK(gc->base_count == 3 && gc->base[2] == 0x2402C00);
  CHECK(t.instance_count(hwid::kSdma0) == 2 && t.find(Ip::kSdma0, 1) != nullptr);
  const IpEntry* vcn0 = t.find(Ip::kVcn, 0);
  const IpEntry* uvd0 = t.find(Ip::kUvd, 0);
  CHECK(vcn0 && vcn0 == uvd0 && vcn0->vcn == VcnCapability::kEncodeDisabled && vcn0->version.revision == 2);
  CHECK(t.find(hwid::kUvd, 1)->vcn == VcnCapability::kDecodeDisabled);
  CHECK(t.find(Ip::kNbio) == t.find(Ip::kNbif) && t.find(Ip::kNbio)->base_count == 6);
  CHECK(t.find(Ip::kRsmu) == nullptr && t.find(static_cast<Ip>(kIpCount)) == nullptr);
  CHECK(t.gc.present && t.gc.num_se == 4 && t.gc.max_cu_per_sa == 10 && t.gc.num_sa_per_se == 2 && t.gc.wave_size == 32 && t.gc.lds_size == 64);
  CHECK(t.gc.num_gl2c == 16 && t.gc.num_gprs == 1024 && t.gc.max_waves_per_simd == 16 && t.gc.max_scratch_slots_per_cu == 32);
  CHECK(t.harvest_table_present && t.harvest_count == 2);
  CHECK(t.vcn.present && t.vcn.instances == 2 && t.vcn.instance[0].fuse == (kVcnFuseAv1Disabled | kVcnFuseHevcDisabled));
  CHECK(t.mall.state == OptionalTableState::kAbsent && t.nps.state == OptionalTableState::kAbsent);
  // Register addresses: 4 * (base[segment] + offset).
  uint64_t address = 0;
  CHECK(soc15_register_address(t, Ip::kGc, 0, 1, 0x1234, &address) && address == 4 * (0xA000 + 0x1234));
  CHECK(!soc15_register_address(t, Ip::kGc, 0, 3, 0, &address));
  CHECK(!soc15_register_address(t, Ip::kGc, 1, 0, 0, &address));
  // Harvest from the table (GC 10.3 is not < 10.2).
  const HarvestState h = discovery_harvest(t, identity(0x73BF, 0xC1));
  CHECK(h.vcn == 0x2 && h.sdma0 == 0x2 && !h.vcn_jpeg_disabled && h.gc == 0);
}

void test_gc_versions() {
  struct Case {
    uint16_t major, minor;
    uint32_t size;
    std::vector<std::pair<uint32_t, uint32_t>> fields;
    uint32_t cu_per_sa, sa_per_se;
  };
  const Case cases[] = {
      {1, 0, 88, {{0x10, 5}, {0x14, 1}, {0x4C, 2}}, 12, 2},
      {1, 2, 132, {{0x10, 4}, {0x14, 1}, {0x4C, 2}}, 10, 2},
      {1, 3, 164, {{0x10, 3}, {0x14, 0}, {0x4C, 1}}, 6, 1},
      {1, 4, 164, {{0x84, 2}, {0x88, 3}, {0x8C, 1}, {0x90, 1}, {0x94, 0}, {0x98, 1}, {0x9C, 0}, {0xA0, 0}, {0x4C, 2}}, 10, 2},
      {1, 5, 184, {{0x10, 3}, {0x14, 1}, {0xA4, 4}, {0xA8, 1}, {0x4C, 2}}, 5, 2},
      {2, 0, 80, {{0x0C, 4}, {0x10, 8}, {0x14, 2}}, 8, 2},
      {2, 1, 108, {{0x0C, 8}, {0x10, 6}, {0x14, 1}}, 6, 1},
  };
  for (const Case& c : cases) {
    DiscoveryBuilder b = navi21_like();
    b.gc = DiscoveryBuilder::gc_table(c.major, c.minor, c.size, c.fields);
    CHECK(parse(b.build()) == DiscoveryError::kNone);
    CHECK(g_table.gc.present && g_table.gc.max_cu_per_sa == c.cu_per_sa && g_table.gc.num_sa_per_se == c.sa_per_se);
  }
  // A table shorter than its version's structure: bad layout. An undescribed version: GC information absent, the binary still valid.
  DiscoveryBuilder b = navi21_like();
  b.gc = DiscoveryBuilder::gc_table(1, 5, 164, {});
  CHECK(parse(b.build()) == DiscoveryError::kBadLayout && !g_table.valid);
  b.gc = DiscoveryBuilder::gc_table(3, 0, 120, {});
  CHECK(parse(b.build()) == DiscoveryError::kNone && !g_table.gc.present);
  b.gc = DiscoveryBuilder::gc_table(1, 9, 200, {});
  CHECK(parse(b.build()) == DiscoveryError::kNone && !g_table.gc.present);
}

void test_versions() {
  // Header version 2, IP table version 4 with 64-bit bases: only bits 29:0 of the low word are kept.
  DiscoveryBuilder b = navi21_like();
  b.version_major = 2;
  b.ip_header_version = 4;
  b.base_addr_64 = true;
  b.dies[0].ips[0].bases = {0xFFFF'FFFF'C000'1260ull, 0xA000};
  CHECK(parse(b.build()) == DiscoveryError::kNone);
  CHECK(g_table.version_major == 2 && g_table.base_addr_64 && g_table.find(Ip::kGc)->base[0] == 0x1260);
  CHECK(g_table.gc.present && g_table.vcn.present && g_table.harvest_count == 2);
  // Header version 4 without the flag: 32-bit bases.
  b.base_addr_64 = false;
  b.dies[0].ips[0].bases = {0x1260, 0xA000};
  CHECK(parse(b.build()) == DiscoveryError::kNone && !g_table.base_addr_64 && g_table.find(Ip::kGc)->base[1] == 0xA000);
  // IP table version 2: byte 7 is the harvest nibble.
  DiscoveryBuilder old = navi21_like();
  old.ip_header_version = 2;
  old.dies[0].ips[0].major = 10, old.dies[0].ips[0].minor = 1, old.dies[0].ips[0].revision = 10, old.dies[0].ips[0].last = 0;
  old.dies[0].ips[3].last = 1;   // VCN 0 harvested by its nibble
  old.harvest = false;
  CHECK(parse(old.build()) == DiscoveryError::kNone);
  CHECK(g_table.find(Ip::kGc)->version.variant == 0 && g_table.find(hwid::kUvd, 0)->harvest == 1);
  // The nibble counts only on the listed device/revision pairs.
  CHECK(discovery_harvest(g_table, identity(0x731F, 0xC1)).vcn == 0);
  CHECK(discovery_harvest(g_table, identity(0x731E, 0xC7)).vcn == 0x1);
  CHECK(discovery_harvest(g_table, identity(0x7340, 0xC9)).vcn == 0x1);
  CHECK(discovery_harvest(g_table, identity(0x7360, 0xC7)).vcn == 0x1);
  CHECK(discovery_harvest(g_table, identity(0x7360, 0xC6)).vcn == 0);
  // Two dies.
  DiscoveryBuilder two = navi21_like();
  DiscoveryBuilder::Die second;
  second.id = 1;
  second.ips.push_back({hwid::kMp0, 0, 13, 0, 6, 0, {0x16000}});
  two.dies.push_back(second);
  CHECK(parse(two.build()) == DiscoveryError::kNone && g_table.dies == 2 && g_table.find(Ip::kMp0)->die == 1);
}

void test_vcn_quirk() {
  DiscoveryBuilder b = navi21_like();
  b.dies[0].ips[0].minor = 3, b.dies[0].ips[0].revision = 2;   // GC 10.3.2
  b.dies[0].ips[4].revision = 1;                                // VCN 3.0.1 instance 1
  b.harvest_list = {};
  CHECK(parse(b.build()) == DiscoveryError::kNone);
  for (uint8_t r : {0xC1, 0xC2, 0xC3, 0xC5, 0xC7, 0xCF, 0xDF}) CHECK(discovery_harvest(g_table, identity(0x73DF, r)).vcn == 0x2);
  CHECK(discovery_harvest(g_table, identity(0x73DF, 0xC0)).vcn == 0);
  // Every VCN instance harvested: no VCN and no JPEG.
  b.harvest_list = {{hwid::kUvd, 0}};
  CHECK(parse(b.build()) == DiscoveryError::kNone);
  const HarvestState h = discovery_harvest(g_table, identity(0x73DF, 0xC1));
  CHECK(h.vcn == 0x3 && h.vcn_jpeg_disabled);
  CHECK(!discovery_harvest(g_table, identity(0x73DF, 0xC0)).vcn_jpeg_disabled);
}

void test_optional_tables() {
  DiscoveryBuilder b = navi21_like();
  std::vector<uint8_t> mall(48, 0);
  DiscoveryBuilder::put32(mall, 0, kMallInfoTableId);
  DiscoveryBuilder::put16(mall, 4, 1);
  DiscoveryBuilder::put32(mall, 8, 48);
  DiscoveryBuilder::put32(mall, 0x0C, 4096);
  DiscoveryBuilder::put32(mall, 0x10, 0xFFFF);
  DiscoveryBuilder::put32(mall, 0x14, 1);
  b.mall = mall;
  std::vector<uint8_t> nps(212, 0);
  DiscoveryBuilder::put32(nps, 0, kNpsInfoTableId);
  DiscoveryBuilder::put16(nps, 4, 1);
  DiscoveryBuilder::put32(nps, 8, 212);
  DiscoveryBuilder::put32(nps, 0x0C, 2);
  DiscoveryBuilder::put32(nps, 0x10, 2);
  DiscoveryBuilder::put64(nps, 0x14, 0), DiscoveryBuilder::put64(nps, 0x1C, 0x3FFFFFFFF);
  DiscoveryBuilder::put64(nps, 0x24, 0x400000000), DiscoveryBuilder::put64(nps, 0x2C, 0x7FFFFFFFF);
  b.nps = nps;
  std::vector<uint8_t> rsv(0x10 + 20 * 2, 0);
  DiscoveryBuilder::put32(rsv, 0, kMemReservedSignature);
  DiscoveryBuilder::put32(rsv, 4, 1);
  DiscoveryBuilder::put32(rsv, 8, static_cast<uint32_t>(rsv.size()));
  DiscoveryBuilder::put32(rsv, 0x0C, 2);
  DiscoveryBuilder::put32(rsv, 0x10, 3), DiscoveryBuilder::put64(rsv, 0x14, 0x100000), DiscoveryBuilder::put64(rsv, 0x1C, 0x7FF00000);
  DiscoveryBuilder::put32(rsv, 0x24, 8), DiscoveryBuilder::put64(rsv, 0x28, 0x2000), DiscoveryBuilder::put64(rsv, 0x30, 0x7FFF0000);
  b.reserved = rsv;
  std::vector<uint8_t> bin = b.build();
  CHECK(parse(bin) == DiscoveryError::kNone);
  CHECK(g_table.mall.state == OptionalTableState::kValid && g_table.mall.size_per_channel_kib == 4096 && g_table.mall.channels_present == 0xFFFF);
  CHECK(g_table.nps.state == OptionalTableState::kValid && g_table.nps.nps_type == 2 && g_table.nps.count == 2 &&
        g_table.nps.range[1].limit == 0x7FFFFFFFF);
  CHECK(g_table.reserved.state == OptionalTableState::kValid && g_table.reserved.count == 2 && g_table.reserved.region[0].id == 3 &&
        g_table.reserved.region[1].start == 0x7FFF0000 && g_table.reserved.region[1].size == 0x2000);
  // A bad optional table is reported in its state and does not refuse the binary.
  b.nps[0x30] ^= 1;   // (inside the summed size: the table's checksum is computed by the builder, so break the ID instead)
  b.nps[0] ^= 1;
  b.mall[4] = 7;      // unknown MALL version
  b.reserved[0x0C] = 17;   // more than 16 entries
  CHECK(parse(b.build()) == DiscoveryError::kNone);
  CHECK(g_table.nps.state == OptionalTableState::kBadId && g_table.mall.state == OptionalTableState::kBadLayout &&
        g_table.reserved.state == OptionalTableState::kBadLayout);
  // An NPS table whose stored checksum is wrong: patch the stored checksum in the table list and fix the binary checksum.
  b = navi21_like();
  b.nps = nps;
  bin = b.build();
  const size_t list = 0x0C + 8 * 5;
  bin[list + 2] ^= 0x01;
  DiscoveryBuilder::put16(bin, 8, DiscoveryBuilder::sum(bin, 10, bin.size() - 10));
  CHECK(parse(bin) == DiscoveryError::kNone && g_table.nps.state == OptionalTableState::kBadChecksum);
}

void test_failures() {
  const std::vector<uint8_t> good = navi21_like().build();
  std::vector<uint8_t> b = good;
  b[0] ^= 1;
  CHECK(parse(b) == DiscoveryError::kBadSignature && !g_table.valid && g_table.entry_count == 0);
  b = good;
  b[8] ^= 1;
  CHECK(parse(b) == DiscoveryError::kBadChecksum);
  // binary_size larger than the data, and smaller than the header.
  b = good;
  DiscoveryBuilder::put16(b, 10, static_cast<uint16_t>(good.size() + 4));
  CHECK(parse(b) == DiscoveryError::kTruncated);
  b = good;
  DiscoveryBuilder::put16(b, 10, 4);
  CHECK(parse(b) == DiscoveryError::kBadLayout);
  // Extra bytes after binary_size are ignored.
  b = good;
  b.resize(b.size() + 100, 0xEE);
  CHECK(parse(b) == DiscoveryError::kNone);
  // No IP table.
  b = good;
  DiscoveryBuilder::put16(b, 0x0C, 0);
  DiscoveryBuilder::put16(b, 8, DiscoveryBuilder::sum(b, 10, b.size() - 10));
  CHECK(parse(b) == DiscoveryError::kNoIpTable);
  // A table checksum that does not match (binary checksum fixed up).
  b = good;
  b[0x0C + 2] ^= 0x10;
  DiscoveryBuilder::put16(b, 8, DiscoveryBuilder::sum(b, 10, b.size() - 10));
  CHECK(parse(b) == DiscoveryError::kBadTableChecksum);
  // A die count above 16.
  DiscoveryBuilder many = navi21_like();
  std::vector<uint8_t> m = many.build();
  const uint16_t ip_offset = static_cast<uint16_t>(m[0x0C] | m[0x0D] << 8);
  DiscoveryBuilder::put16(m, ip_offset + 0x0C, 17);
  DiscoveryBuilder::put16(m, 0x0C + 2, DiscoveryBuilder::sum(m, ip_offset, static_cast<uint16_t>(m[ip_offset + 6] | m[ip_offset + 7] << 8)));
  DiscoveryBuilder::put16(m, 8, DiscoveryBuilder::sum(m, 10, m.size() - 10));
  CHECK(parse(m) == DiscoveryError::kBadLayout);
  CHECK(discovery_error_name(DiscoveryError::kBadLayout)[0] == 'b');
  // An empty view.
  CHECK(parse_discovery(ConstByteView(), g_table) == DiscoveryError::kTruncated);
}

// Every truncated prefix and every single-bit flip. Flips inside the summed part [10, size) are always caught by the binary checksum (a
// single-bit change moves a 16-bit byte sum by 1 to 128). A second pass fixes the binary checksum after the flip, so the flip reaches the
// table checks and the walker: no crash, no sanitizer report, and a parse that succeeds still has a consistent table.
void test_fuzz() {
  DiscoveryBuilder b = navi21_like();
  b.version_major = 2;
  b.ip_header_version = 4;
  b.base_addr_64 = true;
  const std::vector<uint8_t> good = b.build();
  for (size_t n = 0; n < good.size(); ++n) {
    std::vector<uint8_t> prefix(good.begin(), good.begin() + static_cast<long>(n));
    CHECK(parse_discovery(ConstByteView(prefix.data(), prefix.size()), g_table) != DiscoveryError::kNone);
  }
  uint32_t deep_ok = 0;
  for (size_t byte = 0; byte < good.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = good;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const DiscoveryError e = parse(f);
      if (byte >= 10) CHECK(e != DiscoveryError::kNone);
      if (byte >= 10) DiscoveryBuilder::put16(f, 8, DiscoveryBuilder::sum(f, 10, f.size() - 10));
      if (byte == 10 || byte == 11) continue;   // (binary_size itself: the sum covers a different range)
      if (parse(f) == DiscoveryError::kNone) {
        ++deep_ok;
        CHECK(g_table.entry_count <= kMaxDiscoveryEntries && g_table.dies <= 16);
        for (uint32_t i = 0; i < g_table.entry_count; ++i) CHECK(g_table.entries[i].instance < kMaxInstances && g_table.entries[i].base_count <= kMaxSegments);
      }
    }
  }
  CHECK(deep_ok > 0);   // (flips in padding and in unchecked fields parse)
}

void test_fixed_tables() {
  CHECK(fixed_chip_for(Chip::kNavi10, identity(0x7310, 0)) == nullptr);
  const FixedChip* v10 = fixed_chip_for(Chip::kVega10, identity(0x6860, 0));
  CHECK(v10 && v10->layout == FixedLayout::kVega10);
  fill_fixed_table(*v10, g_table);
  CHECK(g_table.valid);
  const IpEntry* gc = g_table.find(Ip::kGc);
  CHECK(gc && gc->version.base() == ip_version(9, 0, 1) && gc->base_count > 0 && gc->base[0] == 0x2000);
  CHECK(g_table.find(Ip::kUvd) != nullptr && g_table.find(Ip::kUvd)->version.base() != 0);
  const FixedChip* rv2 = fixed_chip_for(Chip::kRaven, identity(0x15DD, 0x8));
  const FixedChip* rv1 = fixed_chip_for(Chip::kRaven, identity(0x15DD, 0x0));
  CHECK(rv2 && rv2->layout == FixedLayout::kRaven2 && rv1 && rv1->layout == FixedLayout::kRaven);
  fill_fixed_table(*rv2, g_table);
  CHECK(g_table.find(Ip::kGc)->version.base() == ip_version(9, 2, 2));
  CHECK(fixed_chip_for(Chip::kCyanSkillfish, identity(0x13FE, 0)) == nullptr);   // uses discovery
  const FixedChip* cs = fixed_chip_for(Chip::kCyanSkillfish, identity(0x13DB, 0));
  CHECK(cs && cs->layout == FixedLayout::kCyanSkillfish);
  fill_fixed_table(*cs, g_table);
  CHECK(g_table.find(Ip::kGc)->version.base() == ip_version(10, 1, 3));
  const FixedChip* ar = fixed_chip_for(Chip::kArcturus, identity(0x738C, 0));
  fill_fixed_table(*ar, g_table);
  CHECK(g_table.find(Ip::kSdma7) != nullptr && g_table.find(Ip::kSdma7)->base_count > 0);
  // Every fixed table fills without overflowing and gives every listed slot an entry.
  for (const FixedChip& c : kFixedChips) {
    fill_fixed_table(c, g_table);
    for (uint32_t i = 0; i < c.version_count; ++i) CHECK(g_table.find(c.versions[i].ip, c.versions[i].instance) != nullptr);
    for (uint32_t i = 0; i < c.base_count; ++i) CHECK(g_table.find(c.bases[i].ip, c.bases[i].instance) != nullptr);
  }
  CHECK(strcmp(discovery_override_file(Chip::kRaven, identity(0x15D8, 0)), "amdgpu/picasso_ip_discovery.bin") == 0);
  CHECK(strcmp(discovery_override_file(Chip::kRaven, identity(0x15DD, 0x81)), "amdgpu/raven2_ip_discovery.bin") == 0);
  CHECK(strcmp(discovery_override_file(Chip::kRaven, identity(0x15DD, 0)), "amdgpu/raven_ip_discovery.bin") == 0);
  CHECK(strcmp(discovery_override_file(Chip::kAldebaran, identity(0x7408, 0)), "amdgpu/aldebaran_ip_discovery.bin") == 0);
  CHECK(discovery_override_file(Chip::kNavi10, identity(0x7310, 0)) == nullptr);
}

}  // namespace

int main() {
  test_basic();
  test_gc_versions();
  test_versions();
  test_vcn_quirk();
  test_optional_tables();
  test_failures();
  test_fuzz();
  test_fixed_tables();
  if (g_failed) {
    printf("AmdCoreDiscoveryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreDiscoveryTest: all passed\n");
  return 0;
}
