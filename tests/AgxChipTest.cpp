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

// The AGX chip table (Agx.md 1.1) and the generated per-chip configuration (Agx.Firmware.md 11): compatibles, classes, product names,
// and values of the generated tables checked by hand against the document.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxChip.hpp"

using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool name_is(uint32_t generation, char variant, uint32_t revision, const char* expected) {
  FixedString<64> name;
  return product_name(generation, variant, revision, &name) && strcmp(name.c_str(), expected) == 0;
}

void test_compatibles() {
  Soc soc;
  CHECK(chip_for_compatible("apple,agx-g13g", &soc) && soc == Soc::T8103);
  CHECK(chip_for_compatible("apple,agx-t8103", &soc) && soc == Soc::T8103);
  CHECK(chip_for_compatible("apple,agx-g14g", &soc) && soc == Soc::T8112);
  CHECK(chip_for_compatible("apple,agx-t6022", &soc) && soc == Soc::T6022);
  CHECK(chip_for_compatible("apple,agx-g13d", &soc) && soc == Soc::T6002);
  CHECK(!chip_for_compatible("apple,agx-g15g", &soc));
  CHECK(!chip_for_compatible("", &soc));
  // The Max lists its own compatible first, then the Pro's: the first match decides.
  const StringView max[] = {"apple,agx-g13c", "apple,agx-g13s"};
  CHECK(chip_for_compatibles(max, 2, &soc) && soc == Soc::T6001);
  const StringView unknown_first[] = {"vendor,something", "apple,agx-g14s"};
  CHECK(chip_for_compatibles(unknown_first, 2, &soc) && soc == Soc::T6020);
  CHECK(!chip_for_compatibles(unknown_first, 1, &soc));
  for (const ChipInfo& chip : kChips) {
    CHECK(chip_for_compatible(chip.mainline_compatible, &soc) && soc == chip.soc);
    CHECK(chip_for_compatible(chip.asahi_compatible, &soc) && soc == chip.soc);
    CHECK(&chip_info(chip.soc) == &chip);
  }
}

void test_classes_and_names() {
  CHECK(chip_class(13, 1) == ChipClass::G13G && chip_class(13, 2) == ChipClass::G13X && chip_class(14, 1) == ChipClass::G14G && chip_class(14, 8) == ChipClass::G14X);
  CHECK(!needs_g13x_coherency(13, 1, 1) && needs_g13x_coherency(13, 2, 1) && !needs_g13x_coherency(14, 4, 1) && needs_g13x_coherency(14, 8, 2));
  CHECK(name_is(13, 'G', 0x11, "Apple M1 (G13G B1)"));
  CHECK(name_is(13, 'S', 0x21, "Apple M1 Pro (G13S C1)"));
  CHECK(name_is(13, 'C', 0x00, "Apple M1 Max (G13C A0)"));
  CHECK(name_is(13, 'D', 0x01, "Apple M1 Ultra (G13D A1)"));
  CHECK(name_is(14, 'G', 0x10, "Apple M2 (G14G B0)"));
  CHECK(name_is(14, 'D', 0x20, "Apple M2 Ultra (G14D C0)"));
  FixedString<64> name;
  CHECK(!product_name(12, 'G', 0, &name) && name.empty());
}

void test_generated_config() {
  const ChipConfig& t8103 = chip_config(Soc::T8103);
  CHECK(t8103.soc == Soc::T8103 && t8103.gpu_gen == Generation::G13 && t8103.gpu_variant == 'G' && strcmp(t8103.gpu_core, "G13G") == 0);
  CHECK(t8103.uat_oas == 40 && t8103.num_dies == 1 && t8103.max_num_clusters == 1 && t8103.max_num_cores == 8 && t8103.max_num_gps == 4);
  CHECK(t8103.compute_preempt1_size == 0x7f80 && t8103.tiling_control == 0xa041 && t8103.da_unk_87c == -220 && t8103.da_unk_8cc == 9880);
  CHECK(!t8103.has_clustering && t8103.sram_base == 0 && !t8103.has_csafr && t8103.fast_die0_sensor_present == 1);
  CHECK(t8103.shared1_tab[0] == -1 && t8103.shared1_tab[1] == 0x7282 && t8103.shared1_tab[6] == 0x16fb);
  CHECK(t8103.sram_k_bits == 0x3F828F5C);   // 1.02f
  CHECK(t8103.io_mapping_count == 10 && t8103.io_mappings[9].slot == 13 && t8103.io_mappings[9].base == 0x23b738000ull);
  CHECK(!t8103.shared2_curves.present && t8103.global_tab_count == 0);

  const ChipConfig& t6002 = chip_config(Soc::T6002);
  CHECK(t6002.gpu_variant == 'D' && strcmp(t6002.gpu_core, "G13C") == 0 && t6002.num_dies == 2 && t6002.max_num_clusters == 8);
  CHECK(t6002.has_clustering && t6002.meta1_blocksize == 0x44 && t6002.max_splits == 16);
  CHECK(t6002.fast_sensor_mask[0] == 0x8080808080808080ull && t6002.fast_sensor_mask_alt[0] == 0x9090909090909090ull);
  CHECK(t6002.unk_coef_a.rows == 8 && t6002.unk_coef_a.columns == 1 && t6002.unk_coef_b.bits[0][0] == 0x41500000);   // 13.0f
  CHECK(t6002.global_tab_count == 21 && t6002.global_tab[5] == 0x5a);
  bool nia_die1 = false;
  for (uint32_t i = 0; i < t6002.io_mapping_count; ++i) nia_die1 |= t6002.io_mappings[i].slot == 15 && t6002.io_mappings[i].base == 0x22643c4000ull;
  CHECK(nia_die1);

  const ChipConfig& t6022 = chip_config(Soc::T6022);
  CHECK(strcmp(t6022.gpu_core, "G14D") == 0 && t6022.has_csafr && t6022.sram_base == 0x404d60000ull && t6022.sram_size == 0x20000);
  CHECK(t6022.fast_sensor_mask[1] == 0xd000c0005000400ull && t6022.tiling_control == 0x180340 && t6022.compute_preempt1_size == 0x4b300);
  CHECK(t6022.shared2_curves.present && t6022.shared2_curves.t1_coef == 0x2af8 && t6022.shared2_curves.count == 9 && t6022.shared2_curves.t3_scales[2] == 0x28a0);
  CHECK(t6022.has_unk_hws2_4 && t6022.unk_hws2_4_bits[6] == 0x3F000000);   // 0.5f (T6020 and T6021 have 0.7 there)
  CHECK(chip_config(Soc::T6020).unk_hws2_4_bits[6] == 0x3F333333);
  CHECK(t6022.unk_coef_a.rows == 8 && t6022.unk_coef_a.columns == 5 && t6022.unk_coef_a.bits[0][1] == 0x41033333);   // 8.2f
  CHECK(t6022.has_shared3_tab && t6022.shared3_tab[8] == 0x1d4c && t6022.global_tab_count == 27);

  const ChipConfig& t8112 = chip_config(Soc::T8112);
  CHECK(t8112.max_num_cores == 10 && t8112.uat_oas == 40 && t8112.db_unk_abc == 0x4000 && t8112.db_unk_b30 == 1);
  CHECK(t8112.unk_coef_a.rows == 1 && t8112.unk_coef_a.columns == 8 && t8112.unk_coef_a.bits[0][4] == 0x40A9999A);   // 5.3f
  CHECK(t8112.shared2_curves.present && t8112.shared2_curves.t2[8] == 0xf80);

  // Invariants every chip's table must keep.
  for (uint32_t i = 0; i < kSocCount; ++i) {
    const ChipConfig& config = kChipConfigs[i];
    CHECK(static_cast<uint32_t>(config.soc) == i);
    CHECK(config.base_clock_hz == 24000000);
    CHECK(config.max_num_frags == config.max_num_cores);
    CHECK(config.has_clustering == (config.max_num_clusters > 1));
    uint32_t last_slot = 0;
    for (uint32_t m = 0; m < config.io_mapping_count; ++m) {
      const IoMapping& mapping = config.io_mappings[m];
      CHECK(m == 0 || mapping.slot > last_slot);   // in slot order
      CHECK(mapping.slot < 0x14 + 6 && mapping.count >= 1 && mapping.size > 0);
      CHECK(mapping.count == 1 || mapping.stride >= mapping.size);
      last_slot = mapping.slot;
    }
  }
}

}  // namespace

int main() {
  test_compatibles();
  test_classes_and_names();
  test_generated_config();
  if (g_failed) {
    printf("AgxChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxChipTest: all passed\n");
  return 0;
}
