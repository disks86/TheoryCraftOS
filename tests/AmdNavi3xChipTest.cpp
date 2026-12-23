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

// Host test of the Navi 3x identification (Navi3x.md 1.1, 1.2, 3, 4.1, 15.1, 15.3, 15.4) and of the generated register and golden tables:
// every value is checked against the document's tables, picked by hand.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xTables.hpp"

using namespace hardware::amd_navi3x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision, uint8_t variant = 0) { return IpVersion{major, minor, revision, variant, 0}; }

void test_chip_table() {
  struct Row {
    IpVersion gc;
    Chip chip;
    Level level;
    bool apu;
    uint8_t family, display_family;
    uint16_t llvm;
    uint32_t kfd;
    reg::GcHeader header;
    uint16_t vgprs;
    bool mall;
  };
  using H = reg::GcHeader;
  const Row rows[] = {
      {v(11, 0, 0), Chip::kNavi31, Level::kGfx11, false, 145, 145, 1100, 110000, H::Gc1100, 768, true},
      {v(11, 0, 3), Chip::kNavi32, Level::kGfx11, false, 145, 145, 1101, 110001, H::Gc1103, 768, true},
      {v(11, 0, 2), Chip::kNavi33, Level::kGfx11, false, 145, 145, 1102, 110002, H::Gc1100, 512, false},
      {v(11, 0, 1), Chip::kPhoenix1, Level::kGfx11, true, 148, 148, 1103, 110003, H::Gc1100, 512, false},
      {v(11, 0, 4), Chip::kPhoenix2, Level::kGfx11, true, 148, 148, 1103, 110003, H::Gc1100, 512, false},
      {v(11, 5, 0), Chip::kStrixPoint, Level::kGfx11_5, true, 150, 150, 1150, 110500, H::Gc1150, 512, false},
      {v(11, 5, 1), Chip::kStrixHalo, Level::kGfx11_5, true, 150, 150, 1151, 110501, H::Gc1150, 768, true},
      {v(11, 5, 2), Chip::kKrackan, Level::kGfx11_5, true, 150, 150, 1152, 110502, H::Gc1150, 512, false},
      {v(11, 5, 3), Chip::kGfx1153, Level::kGfx11_5, true, 150, 150, 1153, 110503, H::Gc1150, 512, false},
      {v(11, 5, 6), Chip::kGfx1156, Level::kGfx11_5, true, 150, 150, 1153, 110504, H::Gc1150, 512, false},
      {v(11, 5, 4), Chip::kGc1154, Level::kGfx11_5, true, 150, 154, 1150, 110504, H::Gc1150, 512, false},
      {v(11, 7, 0), Chip::kGfx1170, Level::kGfx11_7, true, 154, 154, 1170, 110700, H::Gc1150, 512, false},
      {v(11, 7, 1), Chip::kGfx1171, Level::kGfx11_7, true, 154, 154, 1171, 110701, H::Gc1150, 512, false},
  };
  CHECK(sizeof(rows) / sizeof(rows[0]) == kChipCount);
  for (const Row& r : rows) {
    const ChipInfo* c = chip_info(r.gc);
    CHECK(c != nullptr);
    if (!c) continue;
    CHECK(c->chip == r.chip && c->level == r.level && c->apu == r.apu && c->family == r.family && c->display_family == r.display_family);
    CHECK(c->llvm_target == r.llvm && c->kfd_target == r.kfd && c->header == r.header && c->vgprs_per_simd == r.vgprs && c->mall == r.mall);
    CHECK(&chip_info(r.chip) == c);
    // Section 3: queue topology.
    CHECK(c->compute_pipes == 4 && c->mes_pipes == 2);
    CHECK(c->apu ? (c->gfx_pipes == 1 && c->gfx_queues_per_pipe == 1 && c->compute_queues_per_pipe == 8)
                 : (c->gfx_pipes == 2 && c->gfx_queues_per_pipe == 2 && c->compute_queues_per_pipe == 4));
  }
  // Variant and sub-revision are ignored; versions outside the document have no chip.
  CHECK(chip_info(v(11, 0, 0, 3)) == chip_info(v(11, 0, 0)));
  CHECK(chip_info(v(11, 5, 5)) == nullptr && chip_info(v(10, 3, 0)) == nullptr && chip_info(v(12, 0, 0)) == nullptr);
  CHECK(chip_info(v(11, 7, 2)) == nullptr);
}

void test_external_revision() {
  struct Row {
    Chip chip;
    uint32_t silicon;
    uint8_t external;
  };
  const Row rows[] = {
      {Chip::kNavi31, 0, 0x01},     {Chip::kNavi31, 0xE, 0x0F},   {Chip::kNavi33, 0, 0x10},    {Chip::kNavi32, 0, 0x20},
      {Chip::kPhoenix1, 0, 0x01},   {Chip::kPhoenix1, 0xF, 0x10}, {Chip::kPhoenix2, 0, 0x80},  {Chip::kPhoenix2, 0xF, 0x8F},
      {Chip::kStrixPoint, 0, 0x01}, {Chip::kStrixPoint, 1, 0x11}, {Chip::kStrixPoint, 5, 0x15}, {Chip::kStrixHalo, 0, 0xC1},
      {Chip::kKrackan, 0, 0x40},    {Chip::kGfx1153, 0, 0x50},    {Chip::kGfx1156, 0, 0xD0},   {Chip::kGc1154, 0, 0x01},
      {Chip::kGfx1170, 0, 0x0F},    {Chip::kGfx1171, 0, 0x40},
  };
  for (const Row& r : rows) {
    uint8_t out = 0;
    CHECK(external_revision(chip_info(r.chip), r.silicon, &out));
    CHECK(out == r.external);
  }
  uint8_t out = 0x55;
  CHECK(!external_revision(chip_info(Chip::kNavi31), 16, &out) && out == 0x55);

  // Every external revision of silicon revisions 0 to 14 falls into Mesa's range of that chip (Phoenix ranges, not Hawk Point: 1.1),
  // except GC 11.5.4, which Mesa reads as Strix 1. (Revision 15 would leave the range on Navi 31 and Strix Halo: no such part exists.)
  for (uint32_t i = 0; i < kChipCount; ++i) {
    const ChipInfo& c = chip_info(static_cast<Chip>(i));
    for (uint32_t s = 0; s < 15; ++s) {
      uint8_t e = 0;
      CHECK(external_revision(c, s, &e));
      MesaIdentity m{};
      CHECK(mesa_identify(c.family, e, &m));
      const Chip expected = c.chip == Chip::kGc1154 ? Chip::kStrixPoint : c.chip;
      CHECK(m.chip == expected && !m.hawk_point);
    }
  }
  MesaIdentity m{};
  CHECK(mesa_identify(148, 0xC5, &m) && m.chip == Chip::kPhoenix1 && m.hawk_point);
  CHECK(mesa_identify(148, 0xF0, &m) && m.chip == Chip::kPhoenix2 && m.hawk_point);
  CHECK(mesa_identify(150, 0xC0, &m) && m.chip == Chip::kStrixHalo);
  CHECK(mesa_identify(145, 0xFE, &m) && m.chip == Chip::kNavi32);
  CHECK(!mesa_identify(145, 0xFF, &m) && !mesa_identify(145, 0x00, &m) && !mesa_identify(154, 0x80, &m) && !mesa_identify(149, 0x01, &m));
}

void test_display_model() {
  CHECK(dcn_model(145, 0x01) == DcnModel::kDcn32 && dcn_model(145, 0x20) == DcnModel::kDcn32);
  CHECK(dcn_model(145, 0x10) == DcnModel::kDcn321 && dcn_model(145, 0x1F) == DcnModel::kDcn321);
  CHECK(dcn_model(148, 0x80) == DcnModel::kDcn314);
  CHECK(dcn_model(150, 0x01) == DcnModel::kDcn35 && dcn_model(150, 0x40) == DcnModel::kDcn35);
  CHECK(dcn_model(150, 0xC1) == DcnModel::kDcn351 && dcn_model(150, 0x50) == DcnModel::kDcn36 && dcn_model(150, 0xBF) == DcnModel::kDcn36);
  CHECK(dcn_model(150, 0xD0) == DcnModel::kDcn42B && dcn_model(150, 0xDF) == DcnModel::kDcn42B && dcn_model(150, 0xE0) == DcnModel::kDcn35);
  CHECK(dcn_model(154, 0x01) == DcnModel::kDcn42 && dcn_model(146, 0x01) == DcnModel::kUnknown);
  // GC 11.5.4 is reported to the display core as family 154: DCN 4.2 although its kernel family is 150.
  uint8_t e = 0;
  CHECK(external_revision(chip_info(Chip::kGc1154), 0, &e));
  CHECK(dcn_model(chip_info(Chip::kGc1154).display_family, e) == DcnModel::kDcn42);
  // Each chip's DCN from section 1.2's table.
  struct Row {
    Chip chip;
    DcnModel dcn;
  };
  const Row rows[] = {{Chip::kNavi31, DcnModel::kDcn32},    {Chip::kNavi32, DcnModel::kDcn32},   {Chip::kNavi33, DcnModel::kDcn321},
                      {Chip::kPhoenix1, DcnModel::kDcn314}, {Chip::kPhoenix2, DcnModel::kDcn314}, {Chip::kStrixPoint, DcnModel::kDcn35},
                      {Chip::kKrackan, DcnModel::kDcn35},   {Chip::kStrixHalo, DcnModel::kDcn351}, {Chip::kGfx1153, DcnModel::kDcn36},
                      {Chip::kGfx1156, DcnModel::kDcn42B},  {Chip::kGfx1170, DcnModel::kDcn42},  {Chip::kGfx1171, DcnModel::kDcn42}};
  for (const Row& r : rows) {
    const ChipInfo& c = chip_info(r.chip);
    for (uint32_t s = 0; s < 15; ++s) {
      CHECK(external_revision(c, s, &e));
      CHECK(dcn_model(c.display_family, e) == r.dcn);
    }
  }
  CHECK(dcn_model_name(DcnModel::kDcn42B)[0] == 'D');
}

void test_nbio() {
  CHECK(nbio_model(v(4, 3, 0)) == NbioModel::kNbio43 && nbio_model(v(4, 3, 1)) == NbioModel::kNbio43);
  CHECK(nbio_model(v(7, 7, 0)) == NbioModel::kNbio77 && nbio_model(v(7, 7, 1)) == NbioModel::kNbio77);
  CHECK(nbio_model(v(7, 11, 0)) == NbioModel::kNbio711 && nbio_model(v(7, 11, 3)) == NbioModel::kNbio711);
  CHECK(nbio_model(v(7, 11, 4)) == NbioModel::kNbif631 && nbio_model(v(7, 11, 5)) == NbioModel::kNbio7115);
  CHECK(nbio_model(v(7, 11, 6)) == NbioModel::kUnknown && nbio_model(v(6, 3, 1)) == NbioModel::kUnknown);
  StrapLocation s{};
  CHECK(strap_location(NbioModel::kNbio43, &s) && s.segment == 2 && s.index == 0x16);
  CHECK(strap_location(NbioModel::kNbio77, &s) && s.index == 0x15);
  CHECK(strap_location(NbioModel::kNbio711, &s) && s.index == 0x15 && s.name[9] == '1');
  CHECK(strap_location(NbioModel::kNbif631, &s) && s.index == 0x21 && s.name[9] == '0');
  CHECK(strap_location(NbioModel::kNbio7115, &s) && s.index == 0x21 && s.name[9] == '1');
  CHECK(!strap_location(NbioModel::kUnknown, &s));
  const Strap0 strap = decode_strap0(0x0A31744C);
  CHECK(strap.device_id == 0x744C && strap.major == 1 && strap.minor == 3 && strap.silicon_revision == 0xA);
  CHECK(indirect_pair(NbioModel::kNbio43) == IndirectPair::kRsmuPf0 && indirect_pair(NbioModel::kNbio77) == IndirectPair::kPcieIndex2Bx0);
  CHECK(indirect_pair(NbioModel::kNbio711) == IndirectPair::kPcieIndex2Bx1 && indirect_pair(NbioModel::kNbif631) == IndirectPair::kPcieIndexBx0);
  CHECK(indirect_pair(NbioModel::kNbio7115) == IndirectPair::kRsmuPf1);
  CHECK(uses_s2a_routing(NbioModel::kNbio43) && uses_s2a_routing(NbioModel::kNbif631) && uses_s2a_routing(NbioModel::kNbio7115));
  CHECK(!uses_s2a_routing(NbioModel::kNbio77) && !uses_s2a_routing(NbioModel::kNbio711));
  CHECK(ih_doorbell_range_size(NbioModel::kNbio43) == 8 && ih_doorbell_range_size(NbioModel::kNbif631) == 8);
  CHECK(ih_doorbell_range_size(NbioModel::kNbio77) == 2 && ih_doorbell_range_size(NbioModel::kNbio711) == 2 &&
        ih_doorbell_range_size(NbioModel::kNbio7115) == 2);
}

void test_reset_method() {
  CHECK(default_reset_method(v(13, 0, 0), true) == ResetMethod::kMode1);
  CHECK(default_reset_method(v(13, 0, 7), true) == ResetMethod::kMode1 && default_reset_method(v(13, 0, 10), true) == ResetMethod::kMode1);
  const IpVersion mode2[] = {v(13, 0, 4), v(13, 0, 11), v(14, 0, 0), v(14, 0, 1), v(14, 0, 4), v(14, 0, 5), v(15, 0, 0), v(15, 0, 5), v(15, 0, 9)};
  for (const IpVersion& m : mode2) CHECK(default_reset_method(m, true) == ResetMethod::kMode2);
  CHECK(default_reset_method(v(13, 0, 2), true) == ResetMethod::kBaco && default_reset_method(v(13, 0, 2), false) == ResetMethod::kMode1);
}

void test_doorbells_and_gating() {
  using namespace doorbell;
  CHECK(kComputeRing0 + kComputeRings - 1 == 0x00A && kMesScheduler == 0x00B && kMesKiq == 0x00C);
  CHECK(sdma_engine(1) == 0x10A && slot(kIhRing0) == 0x2F0 && bar_byte(kGfxRing0) == 0x458);
  // 7.3 step 14.3: the gfx range 0x08B..0x0FF and the compute range 0x000..0x08A.
  CHECK(cp_range_value(kGfxRing0) == 0x458 && cp_range_value(kUserGfxLast) == 0x7F8);
  CHECK(cp_range_value(kKiq) == 0 && cp_range_value(kUserComputeLast) == 0x450);
  // 15.3 spot checks.
  CHECK((chip_info(Chip::kNavi31).cg_flags & kCgGfx3dCgcg) == 0 && (chip_info(Chip::kNavi31).cg_flags & kCgMcMgcg) != 0);
  CHECK((chip_info(Chip::kNavi33).cg_flags & (kCgMcMgcg | kCgMcLs)) == 0 && (chip_info(Chip::kNavi33).cg_flags & kCgHdpSd) != 0);
  CHECK((chip_info(Chip::kNavi32).cg_flags & (kCgGfxFgcg | kCgGfxPerf | kCgIh)) == 0);
  CHECK(chip_info(Chip::kNavi32).pg_flags == (kPgVcn | kPgVcnDpg | kPgJpeg));
  CHECK((chip_info(Chip::kStrixHalo).pg_flags & kPgJpegDpg) == 0 && (chip_info(Chip::kStrixPoint).pg_flags & kPgJpegDpg) != 0);
  CHECK(chip_info(Chip::kGfx1156).pg_flags == kPgGfx && (chip_info(Chip::kGfx1156).cg_flags & (kCgVcnMgcg | kCgJpegMgcg)) == 0);
  CHECK((chip_info(Chip::kGfx1170).cg_flags & kCgGfx3dCgls) != 0 && (chip_info(Chip::kGfx1170).pg_flags & kPgJpegDpg) == 0);
  CHECK((chip_info(Chip::kPhoenix1).cg_flags & (kCgBifMgcg | kCgHdpMgcg)) == (kCgBifMgcg | kCgHdpMgcg));
  for (uint32_t i = 0; i < kChipCount; ++i) {
    const ChipInfo& c = chip_info(static_cast<Chip>(i));
    CHECK(((c.pg_flags & kPgGfx) != 0) == c.apu);   // GFX PG on the APUs only
  }
}

void test_generated_tables() {
  namespace gc = reg::gc;
  // Hand-picked from the companion: GRBM_GFX_CNTL seg 1 0x0900 = byte 0x2A400; GRBM_GFX_INDEX byte 0x30800.
  CHECK(reg::gc_byte(gc::GrbmGfxCntl::kRegister) == 0x2A400 && reg::gc_byte(gc::GrbmGfxIndex::kRegister) == 0x30800);
  CHECK(gc::GrbmGfxIndex::kSeBroadcastWrites.shift == 31 && gc::GrbmGfxCntl::kQueueid.shift == 8 && gc::GrbmGfxCntl::kQueueid.bits == 3);
  // GC 11.5.0 moves the GFXHUB: GCVM_CONTEXT0_CNTL is 0x168C there.
  CHECK(gc::GcvmContext0Cntl::at(reg::GcHeader::Gc1150) == (reg::Reg{0, 0x168C}));
  CHECK(gc::GcvmContext0Cntl::at(reg::GcHeader::Gc1100) == gc::GcvmContext0Cntl::kRegister);
  // The registers the generator supplements (status file, open gaps).
  CHECK(gc::GrbmCntl::kRegister == (reg::Reg{0, 0x0DA0}) && gc::DbRingControl::kRegister == (reg::Reg{0, 0x13BB}));
  // Golden lists (16.1) and RLC RAM tables (8.5).
  CHECK(sizeof(tables::kGoldenGc110) / sizeof(tables::kGoldenGc110[0]) == 1);
  CHECK(sizeof(tables::kGoldenGc1101) / sizeof(tables::kGoldenGc1101[0]) == 9);
  CHECK(tables::kGoldenGc110[0].mask == 0x20000000 && tables::kGoldenGc110[0].at[0] == (reg::Reg{1, 0x19A2}));
  CHECK(tables::kGoldenGc1101[1].at[0] == (reg::Reg{1, 0x5086}));   // CGTT_WD_CLK_CTRL, given in prose
  CHECK(sizeof(tables::kRlcRamGc1100) / sizeof(tables::kRlcRamGc1100[0]) == 67);
  CHECK(sizeof(tables::kRlcRamGc1102) / sizeof(tables::kRlcRamGc1102[0]) == 65);
  CHECK(sizeof(tables::kRlcRamGc1103) / sizeof(tables::kRlcRamGc1103[0]) == 74);
  CHECK(tables::kRlcRamGc1100[0].location == (reg::Reg{1, 0x2C00}) && tables::kRlcRamGc1100[0].value == 0x00055555);
  CHECK(tables::kRlcRamGc1100[66].flags == 0 && tables::kRlcRamGc1100[62].flags == 0xE0000000);
  CHECK(tables::kRlcRamGc1100[65].location == (reg::Reg{1, 0x5C11}));
  // The context extents add up to the 934 registers of 11.2.
  uint32_t total = 0;
  for (const tables::ContextExtent& e : tables::kContextExtents) total += e.count;
  CHECK(total == 934 && tables::kContextRegisterCount == 934 && tables::kContextExtents[0].first_byte == 0x28000);
}

}  // namespace

int main() {
  test_chip_table();
  test_external_revision();
  test_display_model();
  test_nbio();
  test_reset_method();
  test_doorbells_and_gating();
  test_generated_tables();
  if (g_failed) {
    printf("AmdNavi3xChipTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xChipTest: all passed\n");
  return 0;
}
