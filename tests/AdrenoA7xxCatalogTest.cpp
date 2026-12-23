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

// The Adreno A7xx catalog, identification and generated tables (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 1, 3.3, 7.4, 7.5, 18.1):
// every chip of section 18.1 found by chip id, by both compatible forms and by `qcom,chipid` (with every truncation and bit flip of the cell),
// the refused chips, the speed bins, the generation properties, the protect encodings recomputed from their fields, and the register constants
// the unit depends on checked against the document's offsets.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

driver::PlatformDevice node(const char* first, const char* second = nullptr) {
  driver::PlatformDevice d;
  (void)d.name.assign("gpu@3d00000");
  if (first) (void)d.compatible[d.compatible_count++].assign(first);
  if (second) (void)d.compatible[d.compatible_count++].assign(second);
  return d;
}

const ChipConfig* find(Chip chip) {
  for (const ChipConfig& c : chip_table())
    if (c.chip == chip) return &c;
  return nullptr;
}

void test_chip_ids() {
  struct Row { uint32_t id; Chip chip; uint32_t gmem; uint8_t ccus; uint32_t record_kib; };
  const Row rows[] = {
      {0x07000200, Chip::A702, 128 * 1024, 1, 0},           {0x07000400, Chip::A702, 128 * 1024, 1, 0},
      {0x07030001, Chip::A730, 2 * 1024 * 1024, 4, 2860},   {0x43020100, Chip::A722, 1024 * 1024, 2, 1536},
      {0x43050a01, Chip::A740, 3 * 1024 * 1024, 6, 4192},   {0x43050c01, Chip::X185, 3 * 1024 * 1024, 6, 4192},
      {0x43030c00, Chip::X145, 1536 * 1024, 3, 4192},       {0x43051401, Chip::A750, 3 * 1024 * 1024, 6, 3572},
  };
  CHECK(chip_table().size() == sizeof(rows) / sizeof(rows[0]));
  for (const Row& r : rows) {
    const Identity id = identify_chip_id(r.id);
    CHECK(id.status == IdentifyStatus::Supported);
    if (id.status != IdentifyStatus::Supported) continue;
    CHECK(id.chip->chip == r.chip);
    CHECK(id.chip->gmem_bytes == r.gmem);
    CHECK(id.chip->ccus == r.ccus);
    CHECK(id.chip->preempt_record_kib == r.record_kib);
    CHECK(id.gmu != nullptr && id.gmu->chip_id == r.id);
    // The two catalogs agree on the IFPC quirk (section 18.1: X1-85 and A750).
    CHECK(has_quirk(*id.chip, kQuirkIfpc) == ((id.gmu->flags & adreno_gmu::kFlagIfpc) != 0));
    CHECK(has_quirk(*id.chip, kQuirkHwApriv));
    CHECK(has_quirk(*id.chip, kQuirkPreemption) == (r.chip != Chip::A702));
    CHECK(has_gmu(*id.chip) == (r.chip != Chip::A702));
    CHECK(has_bv_pipe(*id.chip) == (r.chip != Chip::A702));
  }
  CHECK(strcmp(chip_name(Chip::X185), "X1-85") == 0);
  CHECK(is_a740_family(*find(Chip::X145)) && is_a740_family(*find(Chip::A750)) && !is_a740_family(*find(Chip::A730)) &&
        !is_a740_family(*find(Chip::A722)));
  CHECK(mesa_generation(*find(Chip::A722)) == 1 && mesa_generation(*find(Chip::X185)) == 2 && mesa_generation(*find(Chip::A750)) == 3 &&
        mesa_generation(*find(Chip::A702)) == 0);
  // Section 3.3 tiling limits.
  const ChipConfig& a722 = *find(Chip::A722);
  CHECK(a722.tile_align_w == 64 && a722.tile_align_h == 16 && a722.tile_max_w == 1024);
  const ChipConfig& a740 = *find(Chip::A740);
  CHECK(a740.tile_align_w == 96 && a740.tile_max_w == 2016 && a740.tile_max_h == 2032 && a740.highest_bank_bit_default == 16);
  CHECK(find(Chip::X145)->highest_bank_bit_default == 0 && find(Chip::A702)->cs_shared_memory_bytes == 16 * 1024);
  CHECK(find(Chip::A702)->fibers_per_sp == 2048 && find(Chip::A702)->wave_granularity == 1 && find(Chip::A702)->vsc_pipes == 16);
}

void test_refused_and_unknown() {
  for (const RefusedChip& r : refused_chips()) {
    const Identity id = identify_chip_id(r.chip_id);
    CHECK(id.status == IdentifyStatus::Refused && id.refused == &r && id.chip == nullptr);
  }
  CHECK(identify_chip_id(0x07010000).status == IdentifyStatus::Refused);   // A710
  CHECK(identify_chip_id(0x43051701).status == IdentifyStatus::Refused);   // A753
  CHECK(identify_chip_id(0x06030001).status == IdentifyStatus::Unknown);   // an A630
  CHECK(identify_chip_id(0).status == IdentifyStatus::Unknown);
  CHECK(identify_chip_id(0xffffffff).status == IdentifyStatus::Unknown);
  CHECK(strcmp(identify_status_name(IdentifyStatus::Refused), "chip not supported") == 0);
}

void test_identify_node() {
  {
    const driver::PlatformDevice d = node("qcom,adreno-43050a01", "qcom,adreno");
    const Identity id = identify_node(d, nullptr);
    CHECK(id.status == IdentifyStatus::Supported && id.chip->chip == Chip::A740);
  }
  {
    const driver::PlatformDevice d = node("qcom,adreno-730.1", "qcom,adreno");
    const Identity id = identify_node(d, nullptr);
    CHECK(id.status == IdentifyStatus::Supported && id.chip->chip == Chip::A730);
  }
  {
    const driver::PlatformDevice d = node("qcom,adreno-702.0");
    const Identity id = identify_node(d, nullptr);
    CHECK(id.status == IdentifyStatus::Supported && id.chip->chip == Chip::A702 && id.chip_id == 0x07000200);
  }
  {
    // Only the generic compatible: the `qcom,chipid` property decides (one big-endian cell).
    const driver::PlatformDevice d = node("qcom,adreno");
    const uint8_t cell[4] = {0x43, 0x05, 0x14, 0x01};
    const ConstByteView prop(cell, sizeof(cell));
    const Identity id = identify_node(d, &prop);
    CHECK(id.status == IdentifyStatus::Supported && id.chip->chip == Chip::A750);
    CHECK(identify_node(d, nullptr).status == IdentifyStatus::NoChipId);
    // Every truncation of the cell is refused as a bad chip id.
    for (uint32_t n = 0; n < sizeof(cell); ++n) {
      const ConstByteView cut(cell, n);
      CHECK(identify_node(d, &cut).status == IdentifyStatus::BadChipId);
    }
    // A cell too long is refused too.
    const uint8_t longer[8] = {0x43, 0x05, 0x14, 0x01, 0, 0, 0, 0};
    const ConstByteView too_long(longer, sizeof(longer));
    CHECK(identify_node(d, &too_long).status == IdentifyStatus::BadChipId);
    // Every single-bit flip names a chip that is not the A750; none crashes, none is mistaken for it.
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint8_t flipped[4];
      for (uint32_t i = 0; i < sizeof(cell); ++i) flipped[i] = cell[i];
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const ConstByteView fp(flipped, sizeof(flipped));
      const Identity f = identify_node(d, &fp);
      CHECK(!(f.status == IdentifyStatus::Supported && f.chip->chip == Chip::A750));
    }
  }
  {
    // A malformed chip-id compatible is skipped; the next one decides.
    const driver::PlatformDevice d = node("qcom,adreno-zz", "qcom,adreno-43030c00");
    const Identity id = identify_node(d, nullptr);
    CHECK(id.status == IdentifyStatus::Supported && id.chip->chip == Chip::X145);
  }
  {
    const driver::PlatformDevice d = node("qcom,adreno-07010000");
    CHECK(identify_node(d, nullptr).status == IdentifyStatus::Refused);
  }
}

void test_speed_bins() {
  const ChipConfig& a702 = *find(Chip::A702);
  CHECK(speed_bin_of(a702, 236).known && speed_bin_of(a702, 236).bin == 1 && speed_bin_of(a702, 236).supported_hw == 2);
  CHECK(speed_bin_of(a702, 142).bin == 3);
  CHECK(speed_bin_of(a702, 0).known && speed_bin_of(a702, 0).bin == 0);
  const SpeedBinResult unknown = speed_bin_of(a702, 99);
  CHECK(!unknown.known && unknown.bin == 0 && unknown.supported_hw == 1);
  const ChipConfig& x185 = *find(Chip::X185);
  CHECK(speed_bin_of(x185, 59).bin == 1 && speed_bin_of(x185, 7).bin == 2 && speed_bin_of(x185, 232).bin == 3 && speed_bin_of(x185, 146).bin == 4);
  const ChipConfig& x145 = *find(Chip::X145);
  CHECK(speed_bin_of(x145, 294).bin == 1 && speed_bin_of(x145, 263).bin == 2 && speed_bin_of(x145, 233).bin == 3 &&
        speed_bin_of(x145, 141).supported_hw == 16);
  CHECK(!speed_bin_of(*find(Chip::A740), 1).known);
}

void test_generation_properties() {
  GenerationProperties p;
  CHECK(!generation_properties(*find(Chip::A702), &p));
  CHECK(generation_properties(*find(Chip::A730), &p) && p.uav_ubwc && p.tp_ubwc_flag_hint && !p.ray_intersection && p.draw_states == 32);
  CHECK(generation_properties(*find(Chip::A740), &p) && p.ray_intersection && p.atomic64 && !p.uav_ubwc && !p.vertex_attribute_buffer);
  CHECK(generation_properties(*find(Chip::A750), &p) && p.ray_intersection && p.vertex_attribute_buffer && p.draw_states == 64 &&
        p.vab_sysmem_bytes_per_ccu == 0x20000 && p.vab_gmem_bytes_per_ccu == 0xc000);
  CHECK(p.sysmem_ccu_depth_bytes_per_ccu == 256 * 1024 && p.sysmem_ccu_color_bytes_per_ccu == 64 * 1024 && p.instruction_cache_entries == 127);
  CHECK(!generation_properties(*find(Chip::A730), nullptr));
  CHECK(gpu_id_parameter(*find(Chip::A730)) == 730 && gpu_id_parameter(*find(Chip::A702)) == 702 && gpu_id_parameter(*find(Chip::A740)) == 0);
}

void test_protect_tables() {
  // Every slot's value is READ[31] | count << 18 | first, and the tables are in slot order without repeats.
  for (const auto& table : {ArrayView<const tables::ProtectSlot>(tables::kA7xxProtect, tables::kA7xxProtectCount),
                            ArrayView<const tables::ProtectSlot>(tables::kA702Protect, tables::kA702ProtectCount)}) {
    int previous = -1;
    for (const tables::ProtectSlot& s : table) {
      CHECK(s.value == ((s.blocks_reads ? 1u << 31 : 0u) | (s.count & 0x3fff) << 18 | (s.first & 0x3ffff)));
      CHECK(static_cast<int>(s.slot) > previous);
      previous = s.slot;
    }
    CHECK(previous == 47);
  }
  CHECK(tables::kA7xxProtectCount == 46);
  for (const tables::ProtectSlot& s : ArrayView<const tables::ProtectSlot>(tables::kA7xxProtect, tables::kA7xxProtectCount))
    CHECK(s.slot != 45 && s.slot != 46);
  CHECK(tables::kA7xxProtect[0].value == 0x13fc0000);
  // The CP counter selects stay writable for profilers (section 7.4): 0x8d0..0x8dd and 0x8e0..0x8e6 are in no write-blocking range.
  for (uint32_t r = 0x8d0; r <= 0x8e6; ++r) {
    if (r == 0x8de || r == 0x8df) continue;
    for (const tables::ProtectSlot& s : ArrayView<const tables::ProtectSlot>(tables::kA7xxProtect, tables::kA7xxProtectCount)) {
      if (s.slot == 47) continue;
      CHECK(!(r >= s.first && r <= s.first + s.count));
    }
  }
  CHECK(tables::kStaticRegisterCount == 41 && tables::kStaticColumns == 6);
}

void test_register_constants() {
  using namespace reg::gpu;
  // Section 7.3 offsets, as the document writes them.
  CHECK(kGbifHalt == 0x3c45 && kRbbmGbifHalt == 0x16 && kRbbmSecvidTsbCntl == 0xf803 && kRbbmSecvidTsbTrustedBase == 0xf800);
  CHECK(kRbbmGbifClientQosCntl == 0x11 && kUcheGbifGxConfig == 0xe3a && kRbbmPerfctrGpuBusyMasked == 0x50b && kUcheTrapBase == 0xe09);
  CHECK(kUcheWriteThruBase == 0xe07 && kUcheGmemRangeMin == 0xe0b && kUcheGmemRangeMax == 0xe0d && kUcheCacheWays == 0xe17);
  CHECK(kCpAhbCntl == 0x98d && kRbbmPerfctrCntl == 0x500 && kCpPerfctrCpSel == 0x8d0 && kRbbmInterfaceHangIntCntl == 0x1f);
  CHECK(kUcheClientPf == 0xe19 && kTpl1BicubicWeightsTable == 0xb608 && kCpProtectCntl == 0x84f && kCpProtect == 0x850);
  CHECK(kCpChickenDbg == 0x841 && kUcheCmdqConfig == 0xe3c && kCpAprivCntl == 0x844 && kCpBvAprivCntl == 0xad0 && kCpLpacAprivCntl == 0xb31);
  CHECK(kRbCmpDbgEcoCntl == 0x8e28 && kTpl1DbgEcoCntl1 == 0xb602 && kRbbmInt0Mask == 0x38 && kRbbmInt0Status == 0x201 && kRbbmIntClearCmd == 0x37);
  CHECK(kCpApertureCntlHost == 0xa00 && kCpApertureCntlHost_Pipe.shift == 12 && kCpApertureCntlHost_Pipe.bits == 2);
  CHECK(kRbNcModeCntl == 0x8e08 && kTpl1NcModeCntl == 0xb604 && kSpNcModeCntl == 0xae02 && kGrasNcModeCntl == 0x8602 && kUcheModeCntl == 0xe01 &&
        kRbbmNcModeCntl == 0x534);
  CHECK(reg::gmu::kGmuCxGmuPowerCounterSelect1 == 0x1f842 && reg::gmu::kGpuGmuAoGpuCxBusyMask == 0x23b0e &&
        reg::gmu::kGmuCxGmuPowerCounterEnable == 0x1f840 && reg::gmu::kGmuAoAhbFenceCtrl == 0x23b10);
  CHECK(reg::a6xx::kCpRoqThresholds2 == 0x8c2 && reg::a6xx::kUcheWriteRangeMax == 0xe05 && reg::a6xx::kRbbmSecvidTsbAddrModeCntl == 0xf810);
  CHECK(reg::kParsed_gpu > 1000 && reg::kParsedEnumerations == 55);
}

}  // namespace

int main() {
  test_chip_ids();
  test_refused_and_unknown();
  test_identify_node();
  test_speed_bins();
  test_generation_properties();
  test_protect_tables();
  test_register_constants();
  if (g_failed) {
    printf("AdrenoA7xxCatalogTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxCatalogTest: all passed\n");
  return 0;
}
