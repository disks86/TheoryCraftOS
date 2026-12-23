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

// Host test of Navi 4x identification (docs/Hardware/AMD/Navi4x.md sections 1, 3, 8.1): chip from the GC version, external revisions,
// product names, the kernel ring limits, firmware names with the kicker rule and the feature gates at every threshold.
#include <stdio.h>
#include <string.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRegisters.hpp"

using namespace hardware::amd_navi4x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

std::string name_of(const FirmwareTarget& target, Image image) {
  FirmwareName name;
  if (!firmware_name(target, image, &name)) return "<none>";
  return std::string(name.view().data(), name.view().size());
}

FirmwareTarget navi48() {
  FirmwareTarget t;
  t.chip = Chip::kNavi48;
  t.sdma = v(7, 0, 1);
  t.mp0 = v(14, 0, 3);
  t.mp1 = v(14, 0, 3);
  t.vcn = v(5, 0, 0);
  t.dcn = v(4, 0, 1);
  t.device = 0x7550;
  t.pci_revision = 0xC0;
  return t;
}

void test_chip() {
  CHECK(chip_for_gc(v(12, 0, 0)).has_value() && *chip_for_gc(v(12, 0, 0)) == Chip::kNavi44);
  CHECK(chip_for_gc(v(12, 0, 1)).has_value() && *chip_for_gc(v(12, 0, 1)) == Chip::kNavi48);
  // Variant and sub-revision do not matter; other versions are not these chips.
  CHECK(chip_for_gc(IpVersion{12, 0, 1, 3, 2}).has_value());
  CHECK(!chip_for_gc(v(12, 1, 0)).has_value());
  CHECK(!chip_for_gc(v(11, 0, 0)).has_value());
  CHECK(!chip_for_gc(v(12, 0, 2)).has_value());
  CHECK(!chip_for_gc(IpVersion{}).has_value());
  CHECK(strcmp(chip_name(Chip::kNavi44), "Navi 44") == 0 && strcmp(chip_name(Chip::kNavi48), "Navi 48") == 0);

  CHECK(external_revision(Chip::kNavi44, 0) == 0x40 && external_revision(Chip::kNavi44, 0xF) == 0x4F);
  CHECK(external_revision(Chip::kNavi48, 0) == 0x50 && external_revision(Chip::kNavi48, 0xAE) == 0xFE);
  for (uint32_t e = 0; e < 256; ++e) {
    const Optional<Chip> chip = chip_for_external_revision(static_cast<uint8_t>(e));
    if (e >= 0x40 && e <= 0x4F) CHECK(chip.has_value() && *chip == Chip::kNavi44);
    else if (e >= 0x50 && e <= 0xFE) CHECK(chip.has_value() && *chip == Chip::kNavi48);
    else CHECK(!chip.has_value());
  }
  // STRAP_ATI_REV_ID_DEV0_F0 is bits 27:24.
  CHECK(silicon_revision_from_strap(0x0A000000) == 0xA);
  CHECK(silicon_revision_from_strap(0xF0FFFFFF) == 0);
  CHECK(reg::kRccStrap0RccDev0Epf0Strap0_StrapAtiRevIdDev0F0.shift == 24 && reg::kRccStrap0RccDev0Epf0Strap0_StrapAtiRevIdDev0F0.bits == 4);
}

void test_products() {
  struct Row {
    uint16_t device;
    uint8_t revision;
    Chip chip;
    const char* name;
  } rows[] = {
      {0x7550, 0xC0, Chip::kNavi48, "Radeon RX 9070 XT"},   {0x7550, 0xC2, Chip::kNavi48, "Radeon RX 9070 GRE"},
      {0x7550, 0xC3, Chip::kNavi48, "Radeon RX 9070"},      {0x7551, 0xC0, Chip::kNavi48, "Radeon AI PRO R9700"},
      {0x7551, 0xC1, Chip::kNavi48, "Radeon AI PRO R9700S"}, {0x7551, 0xC8, Chip::kNavi48, "Radeon AI PRO R9600D"},
      {0x7590, 0xC0, Chip::kNavi44, "Radeon RX 9060 XT"},   {0x7590, 0xC1, Chip::kNavi44, "Radeon RX 9060 XT LP"},
      {0x7590, 0xC7, Chip::kNavi44, "Radeon RX 9060"},      {0x7590, 0xCF, Chip::kNavi44, "Radeon RX 9050"},
      {0x7590, 0xDF, Chip::kNavi44, "Radeon RX 9050 4GB"},
  };
  for (const Row& row : rows) {
    Chip chip = row.chip == Chip::kNavi44 ? Chip::kNavi48 : Chip::kNavi44;
    CHECK(strcmp(product_name(row.device, row.revision, &chip), row.name) == 0);
    CHECK(chip == row.chip);
  }
  Chip untouched = Chip::kNavi44;
  CHECK(strcmp(product_name(0x7550, 0xC1, &untouched), "AMD Unknown") == 0 && untouched == Chip::kNavi44);
  CHECK(strcmp(product_name(0x7591, 0xC0), "AMD Unknown") == 0);
  CHECK(strcmp(product_name(0xAB40, 0x00), "AMD Unknown") == 0);   // the HDMI/DP audio function
}

void test_limits() {
  CHECK(kernel_compute_rings(0) == 0 && kernel_compute_rings(3) == 3 && kernel_compute_rings(4) == 4 && kernel_compute_rings(8) == 4);
  CHECK(kGcLimits.hw_contexts - 1 == 7 && kGcLimits.vmids == 16 && kGcLimits.eop_bytes == 2048 && kGcLimits.va_bits == 48);
  CHECK(kGcLimits.dma_bits == 44 && kGcLimits.sc_earlyz_tile_fifo == 0x4C0 && kGcLimits.sc_prim_fifo_back == 0x100);
}

void test_firmware_names() {
  FirmwareTarget t = navi48();
  CHECK(name_of(t, Image::kPfp) == "amdgpu/gc_12_0_1_pfp.bin");
  CHECK(name_of(t, Image::kMe) == "amdgpu/gc_12_0_1_me.bin");
  CHECK(name_of(t, Image::kMec) == "amdgpu/gc_12_0_1_mec.bin");
  CHECK(name_of(t, Image::kRlc) == "amdgpu/gc_12_0_1_rlc.bin");
  CHECK(name_of(t, Image::kImu) == "amdgpu/gc_12_0_1_imu.bin");
  CHECK(name_of(t, Image::kToc) == "amdgpu/gc_12_0_1_toc.bin");
  CHECK(name_of(t, Image::kMes) == "amdgpu/gc_12_0_1_mes.bin");
  CHECK(name_of(t, Image::kMes1) == "amdgpu/gc_12_0_1_mes1.bin");
  CHECK(name_of(t, Image::kUniMes) == "amdgpu/gc_12_0_1_uni_mes.bin");
  CHECK(name_of(t, Image::kSdma) == "amdgpu/sdma_7_0_1.bin");
  CHECK(name_of(t, Image::kPspSos) == "amdgpu/psp_14_0_3_sos.bin");
  CHECK(name_of(t, Image::kPspTa) == "amdgpu/psp_14_0_3_ta.bin");
  CHECK(name_of(t, Image::kPspToc) == "<none>");
  CHECK(name_of(t, Image::kSmu) == "amdgpu/smu_14_0_3.bin");
  CHECK(name_of(t, Image::kVcn) == "amdgpu/vcn_5_0_0.bin");
  CHECK(name_of(t, Image::kDmcub) == "amdgpu/dcn_4_0_1_dmcub.bin");

  // The kicker board 0x7551 revision 0xC8: RLC, IMU, PSP SOS and TA, SMU take the _kicker images; the others do not.
  t.device = 0x7551;
  t.pci_revision = 0xC8;
  CHECK(kicker_board(0x7551, 0xC8) && kicker_board(0x744B, 0x00) && !kicker_board(0x7551, 0xC0) && !kicker_board(0x7550, 0xC8));
  CHECK(name_of(t, Image::kRlc) == "amdgpu/gc_12_0_1_rlc_kicker.bin");
  CHECK(name_of(t, Image::kImu) == "amdgpu/gc_12_0_1_imu_kicker.bin");
  CHECK(name_of(t, Image::kPspSos) == "amdgpu/psp_14_0_3_sos_kicker.bin");
  CHECK(name_of(t, Image::kPspTa) == "amdgpu/psp_14_0_3_ta_kicker.bin");
  CHECK(name_of(t, Image::kSmu) == "amdgpu/smu_14_0_3_kicker.bin");
  CHECK(name_of(t, Image::kPfp) == "amdgpu/gc_12_0_1_pfp.bin");
  CHECK(name_of(t, Image::kMes) == "amdgpu/gc_12_0_1_mes.bin");
  CHECK(name_of(t, Image::kSdma) == "amdgpu/sdma_7_0_1.bin");

  // Navi 44 with 14.0.2 and SDMA 7.0.0.
  FirmwareTarget n44 = navi48();
  n44.chip = Chip::kNavi44;
  n44.sdma = v(7, 0, 0);
  n44.mp0 = v(14, 0, 2);
  n44.mp1 = v(14, 0, 2);
  n44.device = 0x7590;
  CHECK(name_of(n44, Image::kPfp) == "amdgpu/gc_12_0_0_pfp.bin");
  CHECK(name_of(n44, Image::kRlc) == "amdgpu/gc_12_0_0_rlc.bin");
  CHECK(name_of(n44, Image::kSdma) == "amdgpu/sdma_7_0_0.bin");
  CHECK(name_of(n44, Image::kPspSos) == "amdgpu/psp_14_0_2_sos.bin");
  CHECK(name_of(n44, Image::kSmu) == "amdgpu/smu_14_0_2.bin");

  // MP0 14.0.5: a TOC and a TA image instead of an SOS image.
  FirmwareTarget v5 = navi48();
  v5.mp0 = v(14, 0, 5);
  CHECK(name_of(v5, Image::kPspToc) == "amdgpu/psp_14_0_5_toc.bin");
  CHECK(name_of(v5, Image::kPspTa) == "amdgpu/psp_14_0_5_ta.bin");
  CHECK(name_of(v5, Image::kPspSos) == "<none>");

  // Versions without files.
  FirmwareTarget bad = navi48();
  bad.sdma = v(6, 0, 0);
  bad.mp0 = v(13, 0, 0);
  bad.mp1 = v(14, 0, 0);
  bad.vcn = v(4, 0, 0);
  bad.dcn = v(3, 2, 0);
  CHECK(name_of(bad, Image::kSdma) == "<none>" && name_of(bad, Image::kPspSos) == "<none>" && name_of(bad, Image::kPspTa) == "<none>");
  CHECK(name_of(bad, Image::kSmu) == "<none>" && name_of(bad, Image::kVcn) == "<none>" && name_of(bad, Image::kDmcub) == "<none>");
  FirmwareName untouched;
  CHECK(untouched.assign("kept") && !firmware_name(bad, Image::kSmu, &untouched) && untouched.view() == StringView("kept"));

  CHECK(!image_needed(Image::kRlc, true, false, false) && image_needed(Image::kRlc, false, false, false));
  CHECK(image_needed(Image::kToc, false, true, false) && !image_needed(Image::kToc, false, false, false));
  CHECK(image_needed(Image::kMes, false, false, false) && !image_needed(Image::kMes, false, false, true));
  CHECK(image_needed(Image::kMes1, false, false, false) && !image_needed(Image::kMes1, false, false, true));
  CHECK(image_needed(Image::kUniMes, false, false, true) && !image_needed(Image::kUniMes, false, false, false));
  CHECK(image_needed(Image::kPfp, true, true, true));
}

void test_feature_gates() {
  FirmwareVersions high{4000, 4000, 4000, 0x1000 | 200, 8000000, true, false};
  FeatureGates g = feature_gates(high);
  CHECK(g.user_queues_gfx_compute && g.user_queues_sdma && g.cleaner_shader && g.kernel_queue_reset && g.mes_queue_reset);
  CHECK(g.suspend_all_gangs && g.mes_pasid_tlb_flush && g.remove_queue_after_reset && g.db_summarizer_timeout && g.set_hw_rsrc_1);
  CHECK(g.oversubscription_timer == 50);
  // Only the low 12 bits of the MES word count.
  CHECK(mes_version_low(0xFFFFF08C) == 0x08C);

  // Every threshold exactly, then one below it.
  FirmwareVersions at{3090, 3190, 3450, 147, 7966358, true, false};
  CHECK(feature_gates(at).user_queues_gfx_compute && feature_gates(at).user_queues_sdma);
  for (int which = 0; which < 4; ++which) {
    FirmwareVersions below = at;
    if (which == 0) below.me = 3089;
    if (which == 1) below.pfp = 3189;
    if (which == 2) below.mec = 3449;
    if (which == 3) below.mes = 146;
    CHECK(!feature_gates(below).user_queues_gfx_compute);
  }
  at.sdma = 7966357;
  CHECK(!feature_gates(at).user_queues_sdma);

  FirmwareVersions clean{2480, 2530, 2680, 100, 0, false, false};
  CHECK(feature_gates(clean).cleaner_shader);
  clean.mes = 99;
  CHECK(!feature_gates(clean).cleaner_shader);
  clean.mes = 100;
  clean.pfp = 2529;
  CHECK(!feature_gates(clean).cleaner_shader);

  FirmwareVersions reset{2660, 0, 2920, 0, 0, false, false};
  CHECK(feature_gates(reset).kernel_queue_reset);
  reset.virtual_function = true;
  CHECK(!feature_gates(reset).kernel_queue_reset);
  reset.virtual_function = false;
  reset.me = 2659;
  CHECK(!feature_gates(reset).kernel_queue_reset);

  FirmwareVersions mes{0, 2680, 0, 0x8D, 0, true, false};
  CHECK(feature_gates(mes).mes_queue_reset && feature_gates(mes).oversubscription_timer == 50 && feature_gates(mes).db_summarizer_timeout);
  mes.mes = 0x8C;
  CHECK(!feature_gates(mes).mes_queue_reset && feature_gates(mes).oversubscription_timer == 50);
  mes.mes = 0x8A;
  CHECK(feature_gates(mes).oversubscription_timer == 0 && feature_gates(mes).mes_pasid_tlb_flush);
  mes.mes = 0x83;
  CHECK(!feature_gates(mes).mes_pasid_tlb_flush);
  mes.mes = 0x84;
  mes.unified_mes = false;
  CHECK(!feature_gates(mes).mes_pasid_tlb_flush);
  mes.mes = 0x5A;
  CHECK(feature_gates(mes).remove_queue_after_reset);
  mes.mes = 0x59;
  CHECK(!feature_gates(mes).remove_queue_after_reset);
  mes.mes = 0x4B;
  CHECK(feature_gates(mes).set_hw_rsrc_1);
  mes.mes = 0x4A;
  CHECK(!feature_gates(mes).set_hw_rsrc_1);
  mes.pfp = 2679;
  CHECK(!feature_gates(mes).db_summarizer_timeout);
}

void test_register_table() {
  // Cross-checks of section 4 against the generated table: GB_ADDR_CONFIG is GC segment 0 index 0x13DE (byte 0x98F8 with base 0x1260),
  // GRBM_GFX_INDEX segment 1 index 0x2200 (byte 0x30800 with base 0xA000).
  CHECK(reg::kGbAddrConfig.block == reg::Block::kGc && reg::kGbAddrConfig.segment == 0 && reg::kGbAddrConfig.index == 0x13DE);
  CHECK((0x1260 + reg::kGbAddrConfig.index) * 4 == 0x98F8);
  CHECK((0xA000 + reg::kGrbmGfxIndex.index) * 4 == 0x30800 && reg::kGrbmGfxIndex.segment == 1);
  CHECK(reg::kRegisterCount == 590);
  CHECK(reg::kPcieLcCntl.block == reg::Block::kPcie && reg::kPcieLcCntl.segment == 1 && reg::kPcieLcCntl.index == 0x100A0);
  CHECK(reg::kRlcSafeMode_Cmd.shift == 0 && reg::kRlcSafeMode_Message.shift == 1 && reg::kRlcSafeMode_Message.bits == 4);
}

}  // namespace

int main() {
  test_chip();
  test_products();
  test_limits();
  test_firmware_names();
  test_feature_gates();
  test_register_table();
  if (g_failed) {
    printf("AmdNavi4xIdentifyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xIdentifyTest: all passed\n");
  return 0;
}
