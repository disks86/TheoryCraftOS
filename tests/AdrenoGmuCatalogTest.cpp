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

// The Adreno GMU catalog (AdrenoGmu/AdrenoGmuCatalog) and the generated register and table headers, against the values of
// docs/Hardware/Qualcomm/AdrenoGmu.md section 1, 7.4, 10.9, 15.2, 15.4 and 16 and its companions, written out here by hand.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuTables.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo* chip(uint32_t id, const char* soc = nullptr) {
  StringView machine[1] = {soc ? StringView(soc) : StringView("qcom,unknown")};
  return find_chip(id, ArrayView<const StringView>(machine));
}

bool same(const char* a, const char* b) { return (a == nullptr && b == nullptr) || (a && b && strcmp(a, b) == 0); }

void test_section_1_1_rows() {
  struct Row {
    uint32_t id;
    const char* soc;
    const char* sqe;
    const char* gmu;
    const char* zap;
    const char* aqe;
    uint32_t gmu_chip_id;
    PowerControl power;
  };
  // Section 1.1, row by row.
  const Row rows[] = {
      {0x06010000, nullptr, "a630_sqe.fw", nullptr, "a610_zap.mdt", nullptr, 0, PowerControl::Wrapper},
      {0x06010200, nullptr, "a630_sqe.fw", "a612_rgmu.bin", nullptr, nullptr, 0, PowerControl::Rgmu},
      {0x06010500, nullptr, "a630_sqe.fw", "a630_gmu.bin", "a615_zap.mdt", nullptr, 0, PowerControl::LegacyGmu},
      {0x06010800, "qcom,sm7150", "a630_sqe.fw", "a630_gmu.bin", "a615_zap.mbn", nullptr, 0, PowerControl::LegacyGmu},
      {0x06010800, nullptr, "a630_sqe.fw", "a630_gmu.bin", nullptr, nullptr, 0, PowerControl::LegacyGmu},
      {0x06010900, "qcom,sm4350", "a630_sqe.fw", "a619_gmu.bin", "a615_zap.mdt", nullptr, 0, PowerControl::LegacyGmu},
      {0x06010901, "qcom,sm6375", "a630_sqe.fw", "a619_gmu.bin", "a615_zap.mdt", nullptr, 0, PowerControl::LegacyGmu},
      {0x06020100, nullptr, "a650_sqe.fw", "a621_gmu.bin", "a620_zap.mbn", nullptr, 0, PowerControl::Gmu},
      {0x06020300, nullptr, "a650_sqe.fw", "a623_gmu.bin", nullptr, nullptr, 0, PowerControl::Gmu},
      {0x06030001, nullptr, "a630_sqe.fw", "a630_gmu.bin", "a630_zap.mdt", nullptr, 0, PowerControl::LegacyGmu},
      {0x06030002, nullptr, "a630_sqe.fw", "a630_gmu.bin", "a630_zap.mdt", nullptr, 0, PowerControl::LegacyGmu},
      {0x06030500, nullptr, "a660_sqe.fw", "a660_gmu.bin", "a660_zap.mbn", nullptr, 0, PowerControl::Gmu},
      {0x06040001, nullptr, "a630_sqe.fw", "a640_gmu.bin", "a640_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x06050002, nullptr, "a650_sqe.fw", "a650_gmu.bin", "a650_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x06060001, nullptr, "a660_sqe.fw", "a660_gmu.bin", "a660_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x06060300, nullptr, "a660_sqe.fw", "a663_gmu.bin", nullptr, nullptr, 0, PowerControl::Gmu},
      {0x06080001, nullptr, "a630_sqe.fw", "a640_gmu.bin", "a640_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x06090000, nullptr, "a660_sqe.fw", "a660_gmu.bin", "a690_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x07000200, nullptr, "a702_sqe.fw", nullptr, "a702_zap.mbn", nullptr, 0, PowerControl::Wrapper},
      {0x07000400, nullptr, "a702_sqe.fw", nullptr, "a702_zap.mbn", nullptr, 0, PowerControl::Wrapper},
      {0x07030001, nullptr, "a730_sqe.fw", "gmu_gen70000.bin", "a730_zap.mdt", nullptr, 0, PowerControl::Gmu},
      {0x43020100, nullptr, "qcom/gen71700_sqe.fw", "qcom/gen71700_gmu.bin", nullptr, nullptr, 0x07110000, PowerControl::Gmu},
      {0x43030c00, nullptr, "gen71500_sqe.fw", "gen71500_gmu.bin", nullptr, nullptr, 0x070f0000, PowerControl::Gmu},
      {0x43050a01, nullptr, "a740_sqe.fw", "gmu_gen70200.bin", "a740_zap.mdt", nullptr, 0x07020100, PowerControl::Gmu},
      {0x43050c01, nullptr, "gen70500_sqe.fw", "gen70500_gmu.bin", nullptr, nullptr, 0x07050001, PowerControl::Gmu},
      {0x43051401, nullptr, "gen70900_sqe.fw", "gmu_gen70900.bin", "gen70900_zap.mbn", nullptr, 0x07090100, PowerControl::Gmu},
      {0x44010000, nullptr, "gen80300_sqe.fw", "gen80300_gmu.bin", "gen80300_zap.mbn", nullptr, 0x08030000, PowerControl::Gmu},
      {0x44050001, nullptr, "gen80000_sqe.fw", "gen80000_gmu.bin", nullptr, "gen80000_aqe.fw", 0x08000100, PowerControl::Gmu},
      {0x44060000, nullptr, "gen80100_sqe.fw", "gen80100_gmu.bin", nullptr, "gen80100_aqe.fw", 0x080a0000, PowerControl::Gmu},
      {0x44070001, nullptr, "gen80100_sqe.fw", "gen80100_gmu.bin", nullptr, "gen80100_aqe.fw", 0x08010100, PowerControl::Gmu},
      {0x44050a01, nullptr, "gen80200_sqe.fw", "gen80200_gmu.bin", nullptr, "gen80200_aqe.fw", 0x08020100, PowerControl::Gmu},
      {0x44041400, nullptr, "gen81100_sqe.fw", "gen81400_gmu.bin", nullptr, "gen81100_aqe.fw", 0x080e0000, PowerControl::Gmu},
      {0x44051401, nullptr, "gen81100_sqe.fw", "gen81100_gmu.bin", nullptr, "gen81100_aqe.fw", 0x080b0100, PowerControl::Gmu},
  };
  for (const Row& row : rows) {
    const ChipInfo* c = chip(row.id, row.soc);
    CHECK(c != nullptr);
    if (!c) {
      printf("  chip 0x%08x missing\n", row.id);
      continue;
    }
    CHECK(c->chip_id == row.id);
    CHECK(same(c->sqe_firmware, row.sqe));
    CHECK(same(c->gmu_firmware, row.gmu));
    CHECK(same(c->zap_firmware, row.zap));
    CHECK(same(c->aqe_firmware, row.aqe));
    CHECK(c->gmu_chip_id == row.gmu_chip_id);
    CHECK(c->power == row.power);
    // Every A8xx entry carries a GMU chip id (section 1.1).
    if (generation(*c) == Generation::A8xx) CHECK(c->gmu_chip_id != 0);
  }
  CHECK(find_chip(0x05030002, {}) == nullptr);        // an A530: not this document's
  CHECK(chip(0x06010901) == nullptr);                 // the sm6375 entry matches only on that SoC
  CHECK(chip(0x06010900)->soc == nullptr);            // the generic A619 entry
  CHECK(chip(0x06010900, "qcom,sm4350")->soc != nullptr);
  // SoC-specific entries precede the generic ones of the same chip id.
  const ArrayView<const ChipInfo> all = chip_catalog();
  for (uint64_t i = 0; i < all.size(); ++i) {
    for (uint64_t j = i + 1; j < all.size(); ++j) {
      if (all[i].chip_id == all[j].chip_id) CHECK(!(all[i].soc == nullptr && all[j].soc != nullptr));
    }
  }
}

void test_slices_and_flags() {
  struct Row {
    uint32_t id;
    uint8_t slices;
    bool ifpc, soft_fuse, clx;
    uint8_t thin_memory;
  };
  const Row rows[] = {
      {0x44010000, 1, true, false, false, 0}, {0x44050001, 3, true, false, false, 0}, {0x44060000, 3, false, true, false, 0},
      {0x44070001, 4, false, true, true, 0},  {0x44050a01, 3, true, false, true, 0},  {0x44041400, 3, true, false, false, 14},
      {0x44051401, 3, true, false, false, 14}, {0x43050c01, 0, true, false, false, 0}, {0x43051401, 0, true, false, false, 0},
      {0x43050a01, 0, false, false, false, 0}, {0x06030001, 0, false, false, false, 0},
  };
  for (const Row& row : rows) {
    const ChipInfo* c = chip(row.id);
    CHECK(c && c->max_slices == row.slices && ((c->flags & kFlagIfpc) != 0) == row.ifpc && ((c->flags & kFlagSoftFuse) != 0) == row.soft_fuse &&
          (c->clx != nullptr) == row.clx && c->thin_memory_config == row.thin_memory);
  }
  // Secure init on A750 and A8xx only (section 15.9); A740 always has ray tracing.
  for (const ChipInfo& c : chip_catalog()) {
    const bool secure = c.chip == Chip::A750 || generation(c) == Generation::A8xx;
    CHECK(((c.flags & kFlagSecureInit) != 0) == secure);
    CHECK(((c.flags & kFlagRayTracingAlways) != 0) == (c.chip == Chip::A740));
  }
}

void test_chip_ids() {
  uint32_t id = 0;
  CHECK(chip_id_from_compatible("qcom,adreno-630.2", &id) && id == 0x06030002);
  CHECK(chip_id_from_compatible("qcom,adreno-618.0", &id) && id == 0x06010800);
  CHECK(chip_id_from_compatible("qcom,adreno-43050a01", &id) && id == 0x43050a01);
  CHECK(chip_id_from_compatible("qcom,adreno-44070001", &id) && id == 0x44070001);
  CHECK(chip_id_from_compatible("qcom,adreno-43050A01", &id) && id == 0x43050a01);
  CHECK(chip_id_from_compatible("qcom,adreno-690.0", &id) && id == 0x06090000);
  CHECK(chip_id_from_compatible("qcom,adreno-640.12", &id) && id == 0x0604000c);
  CHECK(!chip_id_from_compatible("qcom,adreno", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-63a.2", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-630.", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-630.256", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-4305xa01", &id));
  CHECK(!chip_id_from_compatible("qcom,adreno-gmu-630.2", &id));
  CHECK(!chip_id_from_compatible("arm,mali-bifrost", &id));
  const uint8_t property[4] = {0x06, 0x03, 0x00, 0x02};
  CHECK(chip_id_from_property(ConstByteView(property), &id) && id == 0x06030002);
  CHECK(!chip_id_from_property(ConstByteView(property, 3), &id));
}

void test_gmu_nodes() {
  CHECK(gmu_node_kind("qcom,adreno-gmu-630.2") == GmuNodeKind::Gmu);
  CHECK(gmu_node_kind("qcom,adreno-gmu-x185.1") == GmuNodeKind::Gmu);
  CHECK(gmu_node_kind("qcom,adreno-gmu-x285.0") == GmuNodeKind::Gmu);
  CHECK(gmu_node_kind("qcom,adreno-gmu-840.1") == GmuNodeKind::Gmu);
  CHECK(gmu_node_kind("qcom,adreno-gmu") == GmuNodeKind::Gmu);
  CHECK(gmu_node_kind("qcom,adreno-gmu-530.1") == GmuNodeKind::None);   // the pattern is [6-8]NN.N
  CHECK(gmu_node_kind("qcom,adreno-gmu-63.2") == GmuNodeKind::None);
  CHECK(gmu_node_kind("qcom,adreno-gmu-630.2x") == GmuNodeKind::None);
  CHECK(gmu_node_kind("qcom,adreno-gmu-wrapper") == GmuNodeKind::Wrapper);
  CHECK(gmu_node_kind("qcom,adreno-rgmu-612.0") == GmuNodeKind::Rgmu);
  CHECK(gmu_node_kind("qcom,gpu-rgmu") == GmuNodeKind::Rgmu);
  CHECK(gmu_node_kind("qcom,adreno-630.2") == GmuNodeKind::None);
  // The A619 "holi" variant: an A619 behind a wrapper node is a wrapper chip.
  const ChipInfo* a619 = chip(0x06010900);
  CHECK(power_control(*a619, GmuNodeKind::Wrapper) == PowerControl::Wrapper);
  CHECK(power_control(*a619, GmuNodeKind::Gmu) == PowerControl::LegacyGmu);
}

void test_gmu_chip_id() {
  CHECK(derive_gmu_chip_id(0x06030001) == 0x06030100);   // the example of section 7.4 step 9
  CHECK(gmu_chip_id(*chip(0x06030001)) == 0x06030100);
  CHECK(gmu_chip_id(*chip(0x06050002)) == 0x06050200);
  CHECK(gmu_chip_id(*chip(0x43050a01)) == 0x07020100);
  CHECK(gmu_chip_id(*chip(0x44051401)) == 0x080b0100);
}

void test_families_and_quirks() {
  const auto is = [](uint32_t id, bool (*predicate)(const ChipInfo&)) { return predicate(*chip(id)); };
  CHECK(is(0x06010000, is_a610_family) && is(0x06010200, is_a610_family) && is(0x07000200, is_a610_family) && !is(0x06010500, is_a610_family));
  CHECK(is(0x06010800, is_a615_family) && is(0x06010900, is_a615_family) && !is(0x06030001, is_a615_family));
  CHECK(is(0x06010500, is_a630_family) && is(0x06030002, is_a630_family) && !is(0x06010000, is_a630_family) && !is(0x06040001, is_a630_family));
  CHECK(is(0x06040001, is_a640_family) && is(0x06080001, is_a640_family) && !is(0x06050002, is_a640_family));
  for (uint32_t id : {0x06020100u, 0x06020300u, 0x06050002u, 0x06060001u, 0x06060300u, 0x06090000u, 0x06030500u}) CHECK(is(id, is_a650_family));
  CHECK(!is(0x06040001, is_a650_family) && !is(0x07030001, is_a650_family));
  CHECK(is(0x06060001, is_a660_family) && is(0x06030500, is_a660_family) && !is(0x06050002, is_a660_family));
  for (uint32_t id : {0x43050a01u, 0x43050c01u, 0x43051401u, 0x43030c00u}) CHECK(is(id, is_a740_family));
  CHECK(!is(0x07030001, is_a740_family) && !is(0x43020100, is_a740_family));
  CHECK(is(0x43051401, is_a750_family) && !is(0x43050a01, is_a750_family));
  CHECK(is(0x44041400, is_a850_family) && is(0x44051401, is_a850_family) && !is(0x44050a01, is_a850_family));

  // Generations: the A702 has an A7xx-numbered id but is an A6xx-like part.
  CHECK(generation(*chip(0x07000200)) == Generation::A6xx);
  CHECK(generation(*chip(0x43020100)) == Generation::A7xx);
  CHECK(generation(*chip(0x44010000)) == Generation::A8xx);

  // RSCC (sections 4.1, 15.6, 15.8, 16).
  CHECK(rscc_location(*chip(0x06030001)) == RsccLocation::GmuWindow && rscc_location(*chip(0x06040001)) == RsccLocation::GmuWindow);
  CHECK(rscc_location(*chip(0x06050002)) == RsccLocation::Resource && rscc_location(*chip(0x07030001)) == RsccLocation::Resource);
  CHECK(rscc_location(*chip(0x44050001)) == RsccLocation::GpuBlock);
  CHECK(has_extended_rscc_tcs(*chip(0x43050a01)) && has_extended_rscc_tcs(*chip(0x43020100)) && has_extended_rscc_tcs(*chip(0x44050001)));
  CHECK(!has_extended_rscc_tcs(*chip(0x07030001)) && !has_extended_rscc_tcs(*chip(0x06050002)));
  CHECK(has_a740_rscc_sequencer(*chip(0x43020100)) && has_a740_rscc_sequencer(*chip(0x43051401)) && !has_a740_rscc_sequencer(*chip(0x44050001)));
  CHECK(rsc_stop_status_bit(*chip(0x44050a01)) == 30 && rsc_stop_status_bit(*chip(0x44051401)) == 30 && rsc_stop_status_bit(*chip(0x44041400)) == 30);
  CHECK(rsc_stop_status_bit(*chip(0x44050001)) == 16 && rsc_stop_status_bit(*chip(0x06030001)) == 16);
  // PDC programmed by the host: A6xx before the A650 family, GMU chips only.
  CHECK(host_programs_pdc(*chip(0x06030001)) && host_programs_pdc(*chip(0x06040001)) && host_programs_pdc(*chip(0x06010800)));
  CHECK(!host_programs_pdc(*chip(0x06050002)) && !host_programs_pdc(*chip(0x07030001)) && !host_programs_pdc(*chip(0x06010000)) &&
        !host_programs_pdc(*chip(0x06010200)));
  // Clocks (section 7.2 step 2).
  CHECK(hub_clock_hz(*chip(0x43050a01)) == 200000000 && hub_clock_hz(*chip(0x07030001)) == 150000000 && hub_clock_hz(*chip(0x44050001)) == 150000000);
  // TCMs (section 8.4).
  CHECK(dtcm_gmu_address(*chip(0x06030001)) == 0x40000 && dtcm_gmu_address(*chip(0x06040001)) == 0x40000);
  CHECK(dtcm_gmu_address(*chip(0x06050002)) == 0x10004000 && dtcm_gmu_address(*chip(0x44050001)) == 0x10004000);
  // Section 16.
  CHECK(needs_gemnoc_workaround(*chip(0x07030001)) && needs_gemnoc_workaround(*chip(0x06020100)) && needs_gemnoc_workaround(*chip(0x06030500)));
  CHECK(!needs_gemnoc_workaround(*chip(0x06050002)) && !needs_gemnoc_workaround(*chip(0x07000200)) && !needs_gemnoc_workaround(*chip(0x44050001)));
  CHECK(needs_fal10_veto(*chip(0x06050002)) && needs_fal10_veto(*chip(0x43050a01)) && needs_fal10_veto(*chip(0x44050001)));
  CHECK(!needs_fal10_veto(*chip(0x06030001)) && !needs_fal10_veto(*chip(0x06040001)));
  CHECK(!has_software_reset(*chip(0x06010000)) && !has_software_reset(*chip(0x44050001)) && has_software_reset(*chip(0x06030001)));
  CHECK(!has_gbif(*chip(0x06030001)) && has_gbif(*chip(0x06010800)) && has_gbif(*chip(0x06040001)));
  CHECK(clock_control_target(*chip(0x06030001)) == 0x8aa8aa02 && clock_control_target(*chip(0x06010000)) == 0xaaa8aa82 &&
        clock_control_target(*chip(0x06010200)) == 0xaaa8aa82 && clock_control_target(*chip(0x07000200)) == 0xaaaaaa82 &&
        clock_control_target(*chip(0x06050002)) == 0x8aa8aa82);
}

void test_cgc_triples() {
  struct Row {
    uint32_t id;
    uint32_t mode, delay, hyst;
  };
  // Section 15.4: Linux's A6xx rows, KGSL's A7xx/A8xx rows (gen8_2_x for the families KGSL does not list).
  const Row rows[] = {
      {0x06010200, 0x22, 0x11, 0x55},         {0x06010500, 0x222, 0x111, 0x555},     {0x06010800, 0x222, 0x111, 0x555},
      {0x06010900, 0x222, 0x111, 0x555},      {0x06010000, 0x20202, 0x10111, 0x5555}, {0x06030001, 0x20202, 0x10111, 0x5555},
      {0x06040001, 0x20202, 0x10111, 0x5555}, {0x06050002, 0x20202, 0x10111, 0x5555}, {0x06030500, 0x20202, 0x10111, 0x5555},
      {0x06080001, 0x20202, 0x10111, 0x5555}, {0x07000200, 0x20202, 0x10111, 0x5555}, {0x06020100, 0x20200, 0x10111, 0x5555},
      {0x06020300, 0x20200, 0x10111, 0x5555}, {0x06060300, 0x20200, 0x10111, 0x5555}, {0x06090000, 0x20200, 0x10111, 0x5555},
      {0x06060001, 0x20000, 0x10111, 0x5555}, {0x07030001, 0x20000, 0x10111, 0x5555}, {0x43020100, 0x20000, 0x10111, 0x5555},
      {0x43050a01, 0x20202, 0x10111, 0x5555}, {0x43050c01, 0x20202, 0x10111, 0x5555}, {0x43030c00, 0x20222, 0x10111, 0x5555},
      {0x43051401, 0x20222, 0x10111, 0x5555}, {0x44050001, 0x20000, 0x10111, 0x5555}, {0x44010000, 0x20000, 0x10111, 0x5555},
      {0x44050a01, 0x02220000, 0x110111, 0x55555}, {0x44070001, 0x02220000, 0x110111, 0x55555},
      {0x44060000, 0x02220000, 0x110111, 0x55555}, {0x44051401, 0x02220000, 0x110111, 0x55555},
      {0x44041400, 0x02220000, 0x110111, 0x55555},
  };
  for (const Row& row : rows) {
    const ChipInfo* c = chip(row.id);
    CHECK(c->cgc.mode == row.mode && c->cgc.delay == row.delay && c->cgc.hyst == row.hyst);
  }
  CHECK((chip(0x43051401)->flags & kFlagWfiConfig) != 0);
  for (const ChipInfo& c : chip_catalog()) CHECK(((c.flags & kFlagWfiConfig) != 0) == (c.chip == Chip::A750));
}

void test_bcms() {
  struct Row {
    uint32_t id;
    uint32_t sh0_width, perfmode, threshold;
  };
  const Row rows[] = {
      {0x06020300, 16, 1u << 3, 0},       {0x43020100, 16, 1u << 3, 16500000}, {0x43050a01, 16, 1u << 3, 16500000},
      {0x43050c01, 16, 1u << 3, 16500000}, {0x43030c00, 16, 1u << 3, 16500000}, {0x43051401, 16, 1u << 2, 10687500},
      {0x44010000, 16, 1u << 2, 10687500}, {0x44050001, 16, 1u << 2, 10687500}, {0x44050a01, 16, 1u << 2, 10687500},
      {0x44070001, 16, 1u << 2, 16500000}, {0x44060000, 16, 1u << 2, 16500000}, {0x44041400, 32, 1u << 2, 16500000},
      {0x44051401, 32, 1u << 2, 16500000},
  };
  for (const Row& row : rows) {
    const BcmSet& b = chip(row.id)->bcms;
    CHECK(b.count == 3 && same(b.bcm[0].name, "SH0") && b.bcm[0].bus_width == row.sh0_width && !b.bcm[0].fixed);
    CHECK(same(b.bcm[1].name, "MC0") && b.bcm[1].bus_width == 4 && !b.bcm[1].fixed);
    CHECK(same(b.bcm[2].name, "ACV") && b.bcm[2].fixed && b.bcm[2].perfmode == row.perfmode);
    CHECK(b.perfmode_threshold == row.threshold);
  }
  CHECK(chip(0x07030001)->bcms.count == 0 && chip(0x06050002)->bcms.count == 0 && chip(0x06030001)->bcms.count == 0);
}

void test_clx() {
  const ClxTable* x285 = chip(0x44070001)->clx;
  const ClxTable* a840 = chip(0x44050a01)->clx;
  CHECK(x285 && a840);
  CHECK(x285->domains[0].data == 0x22fc0000 && x285->domains[1].data == 0x30fc0000);
  CHECK(a840->domains[0].data == 0x317c0000 && a840->domains[1].data == 0x307c0000);
  CHECK(x285->domains[0].urgent_mode == 1 && x285->domains[0].budget == 100 && x285->domains[1].budget == 100);
  CHECK(a840->domains[0].budget == 100 && a840->domains[1].budget == 50 && a840->domains[1].leakage_enable == 0);
  CHECK(x285->limit_count == 4 && a840->limit_count == 4);
  const LimitsEntry& iff_mx = x285->limits[1];
  CHECK(iff_mx.feature == 0 && iff_mx.domain == 1 && iff_mx.enable == 1 && iff_mx.sid == 18 && iff_mx.mitigation_time_us == 2000 && iff_mx.limit_ma == 6000);
  const LimitsEntry& pclx_gx = a840->limits[2];
  CHECK(pclx_gx.feature == 1 && pclx_gx.domain == 0 && pclx_gx.sid == 7 && pclx_gx.mitigation_time_us == 3 && pclx_gx.limit_ma == 30000);
  CHECK(a840->limits[3].enable == 0 && x285->limits[3].enable == 0 && x285->limits[2].limit_ma == 66000);
}

// Every list of the Tables companion is used by exactly the chips its "Used by" line names, through the catalog.
template <class List>
void check_list_users(const List* const* lists, uint64_t count, const List* ChipInfo::*member) {
  for (uint64_t i = 0; i < count; ++i) {
    const List* list = lists[i];
    for (uint32_t id : list->chips) {
      bool found = false;
      for (const ChipInfo& c : chip_catalog()) found |= c.chip_id == id && c.*member == list;
      CHECK(found);
      if (!found) printf("  %s: chip 0x%08x does not use it\n", list->name, id);
    }
  }
  for (const ChipInfo& c : chip_catalog()) {
    const List* list = c.*member;
    if (!list) continue;
    bool named = false;
    for (uint32_t id : list->chips) named |= id == c.chip_id;
    CHECK(named);
    if (!named) printf("  chip 0x%08x uses %s, which does not name it\n", c.chip_id, list->name);
  }
}

void test_generated_lists() {
  using namespace tables;
  check_list_users(kClockGatingLists, sizeof(kClockGatingLists) / sizeof(kClockGatingLists[0]), &ChipInfo::clock_gating);
  check_list_users(kGbifLists, sizeof(kGbifLists) / sizeof(kGbifLists[0]), &ChipInfo::gbif);
  check_list_users(kPowerUpLists, sizeof(kPowerUpLists) / sizeof(kPowerUpLists[0]), &ChipInfo::power_up);
  check_list_users(kIfpcLists, sizeof(kIfpcLists) / sizeof(kIfpcLists[0]), &ChipInfo::ifpc);
  check_list_users(kDynamicLists, sizeof(kDynamicLists) / sizeof(kDynamicLists[0]), &ChipInfo::dynamic);
  // The generic A618 entry has no clock-gating list (section 15.4), the sm7150 one has a615_hwcg; A750 and A8xx use the global load.
  CHECK(chip(0x06010800)->clock_gating == nullptr && chip(0x06010800, "qcom,sm7150")->clock_gating == &kA615Hwcg);
  CHECK(chip(0x43051401)->clock_gating == nullptr && chip(0x44050001)->clock_gating == nullptr);

  // Spot values, read off the companion by hand.
  CHECK(kA630Hwcg.entries.size() == 105 && kA612Hwcg.entries.size() == 46);
  CHECK(kA630Hwcg.entries[0].offset == 0x000b0 && kA630Hwcg.entries[0].value == 0x22222222);
  CHECK(kA630Hwcg.entries[104].offset == 0x0011a && kA630Hwcg.entries[104].value == 0x00000555);
  CHECK(kA612Hwcg.entries[40].offset == 0x00533 && kA612Hwcg.entries[40].value == 0x00000182);
  CHECK(kA850Gbif.entries.size() == 5 && kA850Gbif.entries[4].offset == 0x03c00 && kA850Gbif.entries[4].value == 0x20023020);
  CHECK(kA840Gbif.entries[0].value == 0x00071e20 && kA640Gbif.entries[3].offset == 0x03c06 && kA640Gbif.entries[3].value == 0x00071620);
  CHECK(kA750IfpcReglist.registers.size() == 58 && kA750IfpcReglist.registers[57] == 0x0087f && kA750IfpcReglist.registers[5] == 0x00500);
  CHECK(kA7xxPwrupReglist.registers.size() == 16 && kA7xxPwrupReglist.registers[15] == 0x0b602);
  CHECK(kA7xxDynPwrupReglist.entries.size() == 1 && kA7xxDynPwrupReglist.entries[0].offset == 0x08602 &&
        kA7xxDynPwrupReglist.entries[0].pipes == ((1u << kPipeBr) | (1u << kPipeBv)));
  CHECK(kX285DynPwrupReglist.entries.size() == 30 && kX285DynPwrupReglist.entries[23].pipes == 0x7f && kX285DynPwrupReglist.entries[25].pipes == 0x07 &&
        kX285DynPwrupReglist.entries[29].offset == 0x08e50 && kX285DynPwrupReglist.entries[29].pipes == 0x01);

  // Fixed bandwidth tables (Tables section 1).
  CHECK(kBandwidthA619.levels == 13 && kBandwidthA619.ddr_commands == 3 && kBandwidthA619.ddr_wait == 0 && kBandwidthA619.cnoc_commands == 1);
  CHECK(kBandwidthA619.ddr_data[12][0] == 0x60003fce && kBandwidthA619.ddr_data[12][1] == 0x600011ea && kBandwidthA619.ddr_data[12][2] == 0x60000008);
  CHECK(kBandwidthA619.ddr_address[2].address == 0x50080 && kBandwidthA619.cnoc_address[0].address == 0x50054);
  CHECK(kBandwidthA619.cnoc_data[0][0] == 0x40000000 && kBandwidthA619.cnoc_data[1][0] == 0);   // only CNOC level 0 is listed
  CHECK(kBandwidthA640.cnoc_commands == 3 && kBandwidthA640.cnoc_data[1][1] == 0x20000001 && kBandwidthA640.cnoc_data[0][1] == 0);
  CHECK(kBandwidthA730.levels == 12 && kBandwidthA730.ddr_address[0].command_db_name && same(kBandwidthA730.ddr_address[1].command_db_name, "MC0") &&
        same(kBandwidthA730.cnoc_address[0].command_db_name, "CN0") && kBandwidthA730.ddr_data[11][1] == 0x60003fe5);
  CHECK(kBandwidthDefault.cnoc_wait == 0x5 && kBandwidthDefault.ddr_wait == 0x7 && kBandwidthDefault.ddr_address[1].address == 0x5005c);
  CHECK(kBandwidth7c3.ddr_wait == 0x7 && kBandwidthA663.ddr_address[2].address == 0x500b4);
  // Which chip takes which fixed table (Tables section 1).
  CHECK(chip(0x06010800)->fixed_bandwidth == &kBandwidthA618 && chip(0x06010900)->fixed_bandwidth == &kBandwidthA619);
  CHECK(chip(0x06040001)->fixed_bandwidth == &kBandwidthA640 && chip(0x06080001)->fixed_bandwidth == &kBandwidthA640);
  CHECK(chip(0x43051401)->fixed_bandwidth == &kBandwidthA740 && chip(0x43050c01)->fixed_bandwidth == &kBandwidthA740);
  CHECK(chip(0x06030001)->fixed_bandwidth == &kBandwidthDefault && chip(0x06020100)->fixed_bandwidth == &kBandwidthDefault);
}

void test_generated_registers() {
  using namespace reg;
  CHECK(gmu::kGmuCm3Sysreset == 0x1f800 && gmu::kGmuCm3ItcmStart == 0x1b400 && gmu::kGmuCm3DtcmStart == 0x1c400);
  CHECK(gmu::kGmuCoreFwVersion == 0x1d3f8 && gmu::kGmuCoreFwVersion_Major.shift == 28 && gmu::kGmuCoreFwVersion_Minor.bits == 12);
  CHECK(gmu::kGmuAoHostInterruptStatus == 0x23b05 && gmu::kGmuAoHostInterruptStatus_FenceErr.shift == 3);
  CHECK(gmu::kGmuGmu2hostIntrInfo_Cm3Fault.shift == 23);
  CHECK(gmu::kGmuGeneral0 == 0x1f9c5 && gmu::kGmuGeneral0A8xx == 0x1f9c0 && gmu::kGmuGeneral10A7xx == 0x1f9cf && gmu::kGmuGeneral10A8xx == 0x1f9ca);
  CHECK(gmu::kGmuGmuPwrColKeepaliveA8xx == 0x1f7e4 && gmu::kGmuGmuPwrColKeepaliveA6xxA7xx == 0x1f8c3);
  CHECK(gmu::kGmuPwrColInterFrameCtrl_MinPassLength.shift == 14 && gmu::kGmuPwrColInterFrameCtrl_MinPassLength.bits == 18);
  CHECK(gmu::kGmuRpmhCtrl_GfxMinVoteEnable.shift == 15);
  CHECK(rscc::kRsccTcs9Drv0Status == 0x0092e && rscc::kRsccSeqMem0Drv0A740 == 0x154 && rscc::kGpuRsccRscStatus0Drv0 == 4);
  CHECK(pdc::kGpuTcs3Control == 0x015d6 && pdc::kGpuEnablePdc == 0x01140);
  CHECK(cx_misc::kCxMiscSwFuseFreqLimitStatus_Finalfreqlimit.bits == 9 && cx_misc::kCxMiscTcmRetCntl == 0x39);
  CHECK(gpu::kCpSqeInstrBaseA8xx == 0x816 && gpu::kCpSqeInstrBaseA6xxA7xx == 0x830 && gpu::kRbbmSecvidTrustCntl == 0xf400);
  CHECK(gpu::kRbbmStatus3_SmmuStalledOnFault.shift == 24 && gpu::kGbifHalt == 0x3c45);
  CHECK(kGmuOob_GpuSetMask.shift == 18 && kHfiIrq_OobMask.shift == 24 && kHfiIrq_OobMask.bits == 8);
  CHECK(kRegisterCount == 304);
}

}  // namespace

int main() {
  test_section_1_1_rows();
  test_slices_and_flags();
  test_chip_ids();
  test_gmu_nodes();
  test_gmu_chip_id();
  test_families_and_quirks();
  test_cgc_triples();
  test_bcms();
  test_clx();
  test_generated_lists();
  test_generated_registers();
  if (g_failed) {
    printf("AdrenoGmuCatalogTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuCatalogTest: all passed\n");
  return 0;
}
