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

// Host test of the identification of a GFX10.3 chip from its IP discovery table (docs/Hardware/AMD/Navi2x.md 1.2, 1.3, 4.2, 5.2, 15.1,
// 15.2): versions and selectors, bases, SDMA instance addressing, VCN harvest and the Navi 22 quirk, and the refusals.
#include <stdio.h>
#include <memory>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::DiscoveryTable;
using hardware::amd_core::Ip;
using hardware::amd_core::IpVersion;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

class TableBuilder {
 public:
  TableBuilder() : table_(std::make_unique<DiscoveryTable>()) { table_->valid = true; }
  TableBuilder& add(Ip ip, IpVersion version, std::initializer_list<uint32_t> bases = {}, uint8_t instance = 0) {
    auto& e = table_->entries[table_->entry_count++];
    e.hw_id = hardware::amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
    e.instance = instance;
    e.version = version;
    for (uint32_t base : bases) e.base[e.base_count++] = base;
    e.bases_listed = e.base_count;
    return *this;
  }
  TableBuilder& harvest(uint16_t hw_id, uint8_t instance) {
    table_->harvest_list[table_->harvest_count].hw_id = hw_id;
    table_->harvest_list[table_->harvest_count].instance = instance;
    ++table_->harvest_count;
    table_->harvest_table_present = true;
    return *this;
  }
  DiscoveryTable& table() { return *table_; }

 private:
  std::unique_ptr<DiscoveryTable> table_;
};

// A Navi 21: four SDMA, two VCN, DCN 3.0.0.
TableBuilder navi21() {
  TableBuilder b;
  b.add(Ip::kGc, v(10, 3, 0), {0x1260, 0xA000, 0x1C000})
      .add(Ip::kHdp, v(5, 2, 0), {0x0F20})
      .add(Ip::kMmhub, v(2, 1, 0), {0x1A000})
      .add(Ip::kNbio, v(3, 3, 0), {0x0000, 0x0014, 0x0D20, 0x10400})
      .add(Ip::kOsssys, v(5, 2, 0), {0x10A0})
      .add(Ip::kSmuio, v(11, 0, 0), {0x16800, 0x16A00})
      .add(Ip::kMp1, v(11, 0, 7), {0x16000})
      .add(Ip::kMp0, v(11, 0, 7), {0x16000})
      .add(Ip::kThm, v(11, 0, 3), {0x16600})
      .add(Ip::kSdma0, v(5, 2, 0), {0x1260})
      .add(Ip::kSdma1, v(5, 2, 0), {0x1260})
      .add(Ip::kSdma2, v(5, 2, 0), {0x1C000})
      .add(Ip::kSdma3, v(5, 2, 0), {0x1C000})
      .add(Ip::kVcn, v(3, 0, 0), {0x7800}, 0)
      .add(Ip::kVcn, v(3, 0, 0), {0x7E00}, 1)
      .add(Ip::kDce, v(3, 0, 0), {0x0012, 0x00C0, 0x34C0, 0x9000});
  return b;
}

void test_navi21() {
  TableBuilder b = navi21();
  Navi2xIdentity id;
  CHECK(identify_from_discovery(b.table(), {0x1002, 0x73BF, 0xC3, 0x03, 0x00}, &id) == IdentifyStatus::kOk);
  CHECK(id.chip == Chip::kNavi21);
  CHECK(id.mp0.encoded() == hardware::amd_core::ip_version(11, 0, 7));   // kept for the PSP (D1) and the THM layout (D2)
  CHECK(id.thm.encoded() == hardware::amd_core::ip_version(11, 0, 3));
  CHECK(id.hdp_sequences == HdpSequences::kHdp50);
  CHECK(id.mmhub_sequences == MmhubSequences::kMmhub21);
  CHECK(id.nbio_sequences == NbioSequences::kNbio23);
  CHECK(id.smuio_sequences == SmuioSequences::kSmuio110);
  CHECK(id.reset == ResetMethod::kMode1);
  CHECK_EQ(id.sdma_instances, 4);
  CHECK_EQ(id.vcn_instances, 2);
  CHECK_EQ(id.display_pipes, 6);
  CHECK_EQ(id.dcn_base_count, 3);   // segments 0-2 kept (the table lists four)
  CHECK_EQ(id.dcn_bases[0], 0x12);
  CHECK_EQ(id.dcn_bases[1], 0xC0);
  CHECK_EQ(id.dcn_bases[2], 0x34C0);
  CHECK_EQ(id.clock_upper_word * 4, 0x5AC08);
  CHECK_EQ(id.clock_lower_word * 4, 0x5AC0C);
  // 5.2: SDMA0_GFX_RB_CNTL (segment 0 index 0x80, MMIO 0x04B80) per instance.
  uint32_t word = 0;
  CHECK(sdma_register_word(id, 0, 0x80, &word));
  CHECK_EQ(word * 4, 0x04B80);
  CHECK(sdma_register_word(id, 1, 0x80, &word));
  CHECK_EQ(word, 0x1260u + 0x80 + 0x600);
  CHECK(sdma_register_word(id, 2, 0x80, &word));
  CHECK_EQ(word, 0x1C000u + 0x80);
  CHECK(sdma_register_word(id, 3, 0x80, &word));
  CHECK_EQ(word, 0x1C000u + 0x480);
  CHECK(!sdma_register_word(id, 4, 0x80, &word));
  CHECK(sdma_hyp_register_word(id, 3, 0x5880, &word));
  CHECK_EQ(word, 0xA000u + 0x5880 + 0x60);
  CHECK(!sdma_hyp_register_word(id, 0, 0x5894, &word));
  CHECK(!sdma_hyp_register_word(id, 0, 0x587F, &word));
}

void test_vcn_harvest() {
  {  // Instance 0 harvested in the table.
    TableBuilder b = navi21();
    b.harvest(hardware::amd_core::hwid::kUvd, 0);
    Navi2xIdentity id;
    CHECK(identify_from_discovery(b.table(), {0x1002, 0x73BF, 0xC3, 0x03, 0x00}, &id) == IdentifyStatus::kOk);
    CHECK_EQ(id.vcn_harvest_mask, 1);
    CHECK_EQ(id.vcn_instances, 1);
  }
  {  // Navi 22, revision C1, VCN 1 reported as 3.0.1: treated as harvested.
    TableBuilder b;
    b.add(Ip::kGc, v(10, 3, 2), {0x1260, 0xA000, 0x1C000})
        .add(Ip::kHdp, v(5, 2, 0), {0x0F20})
        .add(Ip::kMmhub, v(2, 1, 1), {0x1A000})
        .add(Ip::kNbio, v(3, 3, 1), {0, 0x14, 0xD20, 0x10400})
        .add(Ip::kOsssys, v(5, 2, 0), {0x10A0})
        .add(Ip::kSmuio, v(11, 0, 0), {0x16800, 0x16A00})
        .add(Ip::kMp1, v(11, 0, 11), {0x16000})
        .add(Ip::kSdma0, v(5, 2, 2), {0x1260})
        .add(Ip::kSdma1, v(5, 2, 2), {0x1260})
        .add(Ip::kVcn, v(3, 0, 0), {0x7800}, 0)
        .add(Ip::kVcn, v(3, 0, 1), {0x7E00}, 1);
    Navi2xIdentity id;
    CHECK(identify_from_discovery(b.table(), {0x1002, 0x73DF, 0xC1, 0x03, 0x00}, &id) == IdentifyStatus::kOk);
    CHECK(id.chip == Chip::kNavi22);
    CHECK(id.vcn1_quirk_applied);
    CHECK_EQ(id.vcn_instances, 1);
    CHECK_EQ(id.display_pipes, 0);   // no DCN listed
    CHECK(identify_from_discovery(b.table(), {0x1002, 0x73DF, 0xC0, 0x03, 0x00}, &id) == IdentifyStatus::kOk);
    CHECK(!id.vcn1_quirk_applied);
    CHECK_EQ(id.vcn_instances, 2);
  }
}

void test_apu_with_discovered_bases() {
  // A GC 10.3.6 part whose bases differ from the header ones: everything follows the table.
  TableBuilder b;
  b.add(Ip::kGc, v(10, 3, 6), {0x1300, 0xA100})
      .add(Ip::kHdp, v(5, 2, 1), {0x0F20})
      .add(Ip::kMmhub, v(2, 4, 0), {0x13200, 0x1A000})
      .add(Ip::kNbio, v(7, 5, 0), {0, 0x14, 0xD20, 0x10400})
      .add(Ip::kOsssys, v(5, 2, 1), {0x10A0})
      .add(Ip::kSmuio, v(13, 0, 3), {0x16800, 0x16B00})
      .add(Ip::kMp1, v(13, 0, 5), {0x16000})
      .add(Ip::kSdma0, v(5, 2, 6), {0x1300})
      .add(Ip::kVcn, v(3, 1, 2), {0x7800})
      .add(Ip::kDce, v(3, 1, 5), {0x12});
  Navi2xIdentity id;
  CHECK(identify_from_discovery(b.table(), {0x1002, 0x164E, 0xC1, 0x03, 0x00}, &id) == IdentifyStatus::kOk);
  CHECK(!id.mp0.present() && !id.thm.present());   // not listed in this table: left 0.0.0
  CHECK(id.chip == Chip::kRaphael);
  CHECK(id.reset == ResetMethod::kMode2);
  CHECK(id.hdp_sequences == HdpSequences::kHdp52);
  CHECK(id.mmhub_sequences == MmhubSequences::kMmhub23);
  CHECK(id.nbio_sequences == NbioSequences::kNbio72);
  CHECK(id.smuio_sequences == SmuioSequences::kSmuio1303);
  CHECK_EQ(id.gc_bases.segment[0], 0x1300);
  CHECK_EQ(id.gc_bases.segment[1], 0xA100);
  CHECK_EQ(id.clock_upper_word, 0x16B00u + 0x2D);
  CHECK_EQ(id.sdma_instances, 1);
  CHECK_EQ(id.display_pipes, 4);
  CHECK_EQ(id.dcn_base_count, 1);   // the table lists one segment only
  CHECK_EQ(id.dcn_bases[0], 0x12);
  CHECK_EQ(id.dcn_bases[1], 0);
  CHECK_EQ(id.mmhub_bases[0], 0x13200);
  CHECK_EQ(id.mmhub_bases[1], 0x1A000);
  CHECK_EQ(id.mmhub_bases[2], 0);
  CHECK_EQ(id.hdp_base, 0x0F20);
  CHECK_EQ(id.athub_base, 0);   // not listed: its gating step is skipped
  {
    // MMHUB 2.4 with only segment 0: its hub registers (segment 1) have no base.
    TableBuilder c;
    c.add(Ip::kGc, v(10, 3, 6), {0x1300, 0xA100})
        .add(Ip::kHdp, v(5, 2, 1), {0x0F20})
        .add(Ip::kMmhub, v(2, 4, 0), {0x13200})
        .add(Ip::kNbio, v(7, 5, 0), {0, 0x14, 0xD20, 0x10400})
        .add(Ip::kOsssys, v(5, 2, 1), {0x10A0})
        .add(Ip::kSmuio, v(13, 0, 3), {0x16800, 0x16B00})
        .add(Ip::kMp1, v(13, 0, 5), {0x16000})
        .add(Ip::kSdma0, v(5, 2, 6), {0x1300});
    Navi2xIdentity bad;
    CHECK(identify_from_discovery(c.table(), {0x1002, 0x164E, 0xC1, 0x03, 0x00}, &bad) == IdentifyStatus::kBadBases);
  }
  uint32_t word = 0;
  CHECK(sdma_register_word(id, 0, 0x80, &word));
  CHECK_EQ(word, 0x1380);
  CHECK(!sdma_register_word(id, 1, 0x80, &word));
}

void test_refusals() {
  Navi2xIdentity id;
  {
    TableBuilder b = navi21();
    b.table().valid = false;
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kNoTable);
  }
  {
    TableBuilder b;
    b.add(Ip::kGc, v(10, 1, 0), {0x1260, 0xA000});
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kNotGfx103);
    CHECK(id.chip == Chip::kUnknown);
  }
  {
    TableBuilder b;
    b.add(Ip::kHdp, v(5, 2, 0));
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kNotGfx103);
  }
  {  // No SMUIO.
    TableBuilder b;
    b.add(Ip::kGc, v(10, 3, 0), {0x1260, 0xA000, 0x1C000}).add(Ip::kHdp, v(5, 2, 0)).add(Ip::kMmhub, v(2, 1, 0)).add(Ip::kNbio, v(3, 3, 0))
        .add(Ip::kOsssys, v(5, 2, 0)).add(Ip::kMp1, v(11, 0, 7)).add(Ip::kSdma0, v(5, 2, 0));
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kMissingBlock);
  }
  // A block version 1.3 does not list.
  for (int which = 0; which < 6; ++which) {
    TableBuilder b;
    b.add(Ip::kGc, v(10, 3, 0), {0x1260, 0xA000, 0x1C000})
        .add(Ip::kHdp, which == 0 ? v(6, 0, 0) : v(5, 2, 0))
        .add(Ip::kMmhub, which == 1 ? v(2, 2, 0) : v(2, 1, 0))
        .add(Ip::kNbio, which == 2 ? v(4, 3, 0) : v(3, 3, 0))
        .add(Ip::kOsssys, which == 3 ? v(6, 0, 0) : v(5, 2, 0))
        .add(Ip::kSmuio, which == 4 ? v(14, 0, 0) : v(11, 0, 0), {0x16800, 0x16A00})
        .add(Ip::kMp1, v(11, 0, 7))
        .add(Ip::kSdma0, which == 5 ? v(6, 0, 0) : v(5, 2, 0));
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kUnsupportedBlock);
  }
  {  // GC with one base, SMUIO without segment 1, four SDMA without GC segment 2.
    TableBuilder b = navi21();
    b.table().entries[0].base_count = 1;
    CHECK(identify_from_discovery(b.table(), {}, &id) == IdentifyStatus::kBadBases);
    TableBuilder c = navi21();
    c.table().entries[5].base_count = 1;
    CHECK(identify_from_discovery(c.table(), {}, &id) == IdentifyStatus::kBadBases);
    TableBuilder d = navi21();
    d.table().entries[0].base_count = 2;
    CHECK(identify_from_discovery(d.table(), {}, &id) == IdentifyStatus::kBadBases);
  }
  CHECK(identify_status_name(IdentifyStatus::kBadBases) != nullptr);
}

}  // namespace

int main() {
  test_navi21();
  test_vcn_harvest();
  test_apu_with_discovered_bases();
  test_refusals();
  if (g_failed) {
    printf("AmdNavi2xIdentifyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xIdentifyTest: all passed\n");
  return 0;
}
