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

// The A8xx catalog (AdrenoA8xx.md sections 1, 10 and 16): every chip of the Linux table, its join with the GMU catalog and the generated lists,
// identification from compatibles (including the refusals), slices and GMEM, speed bins and the quirks.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"

using namespace hardware::adreno_a8xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(uint32_t id) { return *find_chip(id); }

IdentifyStatus identify_one(StringView compatible, Identity* out) {
  const StringView list[] = {compatible, "qcom,adreno"};
  return identify(list, out);
}

void test_catalog_joins() {
  CHECK(chip_catalog().size() == 7);
  CHECK(sizeof(tables::kChipLists) / sizeof(tables::kChipLists[0]) == 7);
  for (const ChipInfo& c : chip_catalog()) {
    // Every chip has a GMU entry of the right family.
    const hardware::adreno_gmu::ChipInfo* gmu = gmu_chip(c);
    CHECK(gmu != nullptr);
    if (gmu) {
      CHECK(gmu->chip_id == c.chip_id);
      CHECK((gmu->family == hardware::adreno_gmu::Family::A8xxGen2) == c.gen2);
      CHECK(gmu->max_slices == c.max_slices);
    }
    // And the generated lists of the Catalog companion name the same tables.
    bool listed = false;
    for (const tables::ChipLists& lists : tables::kChipLists) {
      if (lists.chip_id != c.chip_id) continue;
      listed = true;
      CHECK(lists.gen2 == c.gen2);
      CHECK(lists.protect == c.protect);
      CHECK(lists.non_context == c.non_context);
    }
    CHECK(listed);
    CHECK(c.protect->entries.size() <= 64);
    CHECK(!c.speed_bins.empty() && c.speed_bins[0].fuse == 0 && c.speed_bins[0].speed_bin == 0);
    CHECK(find_chip(c.chip_id) == &c);
  }
  // Section 1 facts.
  CHECK(chip(0x44050001).chip == Chip::A830 && chip(0x44050001).gmem_bytes == 12u * 1024 * 1024 && chip(0x44050001).kgsl_minor == 0);
  CHECK(chip(0x44070001).max_slices == 4 && chip(0x44070001).gmem_bytes == 21u * 1024 * 1024);
  CHECK(chip(0x44010000).max_slices == 1 && chip(0x44010000).gmem_bytes == 576u * 1024 && !chip(0x44010000).gen2);
  CHECK(chip(0x44060000).gmem_bytes == 16128u * 1024 && chip(0x44060000).kgsl_minor == 10);
  CHECK(chip(0x44041400).kgsl_minor == 14 && chip(0x44051401).kgsl_minor == 11);
  // The slice nibble does not matter for the lookup.
  CHECK(find_chip(0x44050a31) == &chip(0x44050a01));
  CHECK(find_chip(0x43050a01) == nullptr && find_chip(0x44050002) == nullptr);
}

void test_identify() {
  Identity id;
  CHECK(identify_one("qcom,adreno-44050001", &id) == IdentifyStatus::Ok);
  CHECK(id.chip && id.chip->chip == Chip::A830 && id.gmu && id.chip_id == 0x44050001);
  CHECK(identify_one("qcom,adreno-44070001", &id) == IdentifyStatus::Ok && id.chip->chip == Chip::X2);
  CHECK(identify_one("qcom,adreno-44060000", &id) == IdentifyStatus::Ok && id.chip->chip == Chip::X285);
  // Failure paths: no chip id compatible, another generation, an A8xx part Linux does not list, a slice count in the nibble.
  CHECK(identify_one("qcom,kgsl-3d0", &id) == IdentifyStatus::NotAdreno && id.chip == nullptr);
  const StringView none[] = {"qcom,adreno"};
  CHECK(identify(none, &id) == IdentifyStatus::NotAdreno);
  CHECK(identify(ArrayView<const StringView>(), &id) == IdentifyStatus::NotAdreno);
  CHECK(identify_one("qcom,adreno-43050a01", &id) == IdentifyStatus::NotA8xx && id.chip == nullptr && id.chip_id == 0x43050a01);
  CHECK(identify_one("qcom,adreno-44030000", &id) == IdentifyStatus::UnknownChip);   // a KGSL-only part
  CHECK(identify_one("qcom,adreno-44050031", &id) == IdentifyStatus::UnknownChip);
  CHECK(identify_one("qcom,adreno-4405000g", &id) == IdentifyStatus::NotAdreno);
  for (IdentifyStatus s : {IdentifyStatus::Ok, IdentifyStatus::NotAdreno, IdentifyStatus::NotA8xx, IdentifyStatus::UnknownChip,
                           IdentifyStatus::NoGmuEntry})
    CHECK(identify_status_name(s)[0] != '?');

  CHECK(is_a8xx_gmu_compatible("qcom,adreno-gmu-830.1") && is_a8xx_gmu_compatible("qcom,adreno-gmu-x290.1"));
  CHECK(!is_a8xx_gmu_compatible("qcom,adreno-gmu-750.1") && !is_a8xx_gmu_compatible("qcom,adreno-gmu"));
}

void test_slices() {
  const ChipInfo& a830 = chip(0x44050001);   // GEN1: always all slices
  CHECK(all_slices(a830) == 7 && enabled_slices(a830, 0x1) == 7 && enabled_slices(a830, 0) == 7);
  CHECK(chip_id_with_slices(a830, 0x44050001, 7) == 0x44050001);
  const ChipInfo& a840 = chip(0x44050a01);   // GEN2
  CHECK(enabled_slices(a840, 0xff) == 7);
  CHECK(enabled_slices(a840, 0x6) == 6 && first_slice(6) == 1 && slice_count(6) == 2);
  CHECK(!enabled_slices_valid(enabled_slices(a840, 0x8)));      // only a slice the chip does not have
  CHECK(gmem_bytes(a840, 7) == 18u * 1024 * 1024);
  CHECK(gmem_bytes(a840, 6) == 12u * 1024 * 1024);
  CHECK(chip_id_with_slices(a840, 0x44050a01, 7) == 0x44050a31);
  CHECK(chip_id_with_slices(a840, 0x44050a01, 1) == 0x44050a11);
  const ChipInfo& x2 = chip(0x44070001);
  CHECK(all_slices(x2) == 0xf && gmem_bytes(x2, 0xf) == 21u * 1024 * 1024 && chip_id_with_slices(x2, 0x44070001, 0xf) == 0x44070041);
  CHECK(gmem_bytes(chip(0x44010000), 1) == 576u * 1024);
}

void test_speed_bins() {
  SpeedBinMatch m = match_speed_bin(chip(0x44050001), 190);
  CHECK(m.known && m.bin == 4 && m.supported_hw == 0x10);
  m = match_speed_bin(chip(0x44050001), 252);
  CHECK(m.known && m.bin == 0 && m.supported_hw == 1);
  m = match_speed_bin(chip(0x44060000), 357);   // the x285 family shares the X2 list
  CHECK(m.known && m.bin == 2);
  m = match_speed_bin(chip(0x44070001), 284);
  CHECK(m.known && m.bin == 3);
  m = match_speed_bin(chip(0x44041400), 284);
  CHECK(m.known && m.bin == 1);
  m = match_speed_bin(chip(0x44051401), 216);
  CHECK(m.known && m.bin == 3);
  m = match_speed_bin(chip(0x44050a01), 0);
  CHECK(m.known && m.bin == 0 && m.supported_hw == 1);
  // An unlisted fuse value: bin 0, flagged unknown.
  m = match_speed_bin(chip(0x44050a01), 999);
  CHECK(!m.known && m.bin == 0 && m.supported_hw == 1);
}

void test_quirks() {
  CHECK(is_a850_family(chip(0x44041400)) && is_a850_family(chip(0x44051401)) && !is_a850_family(chip(0x44050a01)));
  CHECK(writes_cgc_0_pc(chip(0x44050001)) && writes_cgc_0_pc(chip(0x44060000)) && writes_cgc_0_pc(chip(0x44070001)));
  CHECK(!writes_cgc_0_pc(chip(0x44050a01)) && !writes_cgc_0_pc(chip(0x44010000)));
  CHECK(rpmh_stop_bit30(chip(0x44050a01)) && rpmh_stop_bit30(chip(0x44051401)) && !rpmh_stop_bit30(chip(0x44050001)));
  CHECK(!has_aqe(chip(0x44010000)) && has_aqe(chip(0x44050001)));
  CHECK(has_clx(chip(0x44070001)) && has_clx(chip(0x44050a01)) && !has_clx(chip(0x44060000)));
  CHECK(!has_ifpc(chip(0x44060000)) && has_ifpc(chip(0x44050001)));
  // The IFPC flag agrees with the GMU catalog.
  for (const ChipInfo& c : chip_catalog()) {
    const hardware::adreno_gmu::ChipInfo* gmu = gmu_chip(c);
    if (gmu) CHECK(has_ifpc(c) == ((gmu->flags & hardware::adreno_gmu::kFlagIfpc) != 0));
  }
  CHECK(cp_interrupt_pipe_mask(chip(0x44051401), Pipe::Bv) == 0x07683f7f);
  CHECK(cp_interrupt_pipe_mask(chip(0x44051401), Pipe::Br) == 0x07e83f7f);
  CHECK(cp_interrupt_pipe_mask(chip(0x44050a01), Pipe::Bv) == 0x07e83f7f);
  CHECK(fixed_record_bytes(chip(0x44010000)) == ((4558u * 1024 + 4095) & ~4095u));
  CHECK(fixed_record_bytes(chip(0x44050001)) == 13536u * 1024);
  CHECK(pipe_name(Pipe::DdeBv)[0] == 'D' && pipe_name(static_cast<Pipe>(9))[0] == '?');
}

}  // namespace

int main() {
  test_catalog_joins();
  test_identify();
  test_slices();
  test_speed_bins();
  test_quirks();
  if (g_failed) {
    printf("AdrenoA8xxCatalogTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxCatalogTest: all passed\n");
  return 0;
}
