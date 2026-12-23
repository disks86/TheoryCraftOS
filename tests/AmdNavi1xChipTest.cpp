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

// Host test of the Navi 1x identification tables (Navi1x.md 1.1 to 1.3, 3, 7.5, 8, 12, 15.3, 15.6, 17.1): every PCI ID, the strap and
// external revisions with their range edges, the GFXOFF and "wks" rules, every firmware name, the peak clocks by PCI revision, and
// the failure paths (unknown devices, images a chip does not have, revisions outside every range).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool name_is(Chip chip, Image image, uint16_t device, uint8_t revision, const char* wanted) {
  FirmwareName name;
  if (!firmware_name(chip_info(chip), image, device, revision, &name)) return false;
  return name.length == strlen(wanted) && strcmp(name.text, wanted) == 0;
}

void test_devices() {
  const struct { uint16_t device; Chip chip; } rows[] = {
      {0x7310, Chip::kNavi10}, {0x7312, Chip::kNavi10}, {0x7318, Chip::kNavi10}, {0x7319, Chip::kNavi10}, {0x731A, Chip::kNavi10},
      {0x731B, Chip::kNavi10}, {0x731E, Chip::kNavi10}, {0x731F, Chip::kNavi10}, {0x7340, Chip::kNavi14}, {0x7341, Chip::kNavi14},
      {0x7347, Chip::kNavi14}, {0x734F, Chip::kNavi14}, {0x7360, Chip::kNavi12}, {0x7362, Chip::kNavi12},
      {0x13DB, Chip::kCyanSkillfish}, {0x13F9, Chip::kCyanSkillfish}, {0x13FA, Chip::kCyanSkillfish}, {0x13FB, Chip::kCyanSkillfish},
      {0x13FC, Chip::kCyanSkillfish}, {0x13FE, Chip::kCyanSkillfish}, {0x143F, Chip::kCyanSkillfish},
  };
  for (const auto& row : rows) {
    const ChipInfo* chip = chip_for_device(row.device);
    CHECK(chip != nullptr && chip->chip == row.chip);
  }
  // Neighbours of listed IDs are not Navi 1x.
  CHECK(chip_for_device(0x7311) == nullptr);
  CHECK(chip_for_device(0x7361) == nullptr);
  CHECK(chip_for_device(0x73BF) == nullptr);   // Navi 21
  CHECK(chip_for_device(0x0000) == nullptr);
  CHECK(chip_for_device(0xFFFF) == nullptr);
  // Discovery and PSP: discrete always, Cyan Skillfish only the "2" IDs.
  CHECK(has_discovery_table(0x7310) && firmware_through_psp(0x7362));
  CHECK(has_discovery_table(0x13FE) && has_discovery_table(0x143F));
  CHECK(!has_discovery_table(0x13DB) && !firmware_through_psp(0x13FC));
  CHECK(!has_discovery_table(0x1234));
}

void test_ip_versions_and_limits() {
  const ChipInfo& n10 = chip_info(Chip::kNavi10);
  CHECK(n10.gc.major == 10 && n10.gc.minor == 1 && n10.gc.revision == 10);
  CHECK(n10.sdma.major == 5 && n10.sdma.revision == 0 && n10.mp.minor == 0 && n10.vcn.revision == 0);
  CHECK(n10.pc_lines == 1024 && !n10.bvh_intersect && !n10.dot_instructions && !n10.sdma_compressed_copies);
  CHECK(n10.kfd_target_version == 100100 && strcmp(n10.gfx_target_name, "gfx1010") == 0);
  const ChipInfo& n14 = chip_info(Chip::kNavi14);
  CHECK(n14.gc.revision == 1 && n14.sdma.revision == 2 && n14.mp.revision == 5 && n14.pc_lines == 512);
  CHECK(n14.dot_instructions && n14.sdma_compressed_copies && n14.kfd_target_version == 100102);
  const ChipInfo& n12 = chip_info(Chip::kNavi12);
  CHECK(n12.gc.revision == 2 && n12.sdma.revision == 5 && n12.mp.revision == 9 && n12.kfd_target_version == 100101);
  const ChipInfo& cs = chip_info(Chip::kCyanSkillfish);
  CHECK(cs.apu && cs.gc.revision == 3 && cs.nbio.minor == 1 && cs.bvh_intersect && cs.kfd_target_version == 100103);
  CHECK(cs.cg_flags == 0 && cs.pg_flags == 0 && !cs.gc_info.known);
  // Section 12.
  CHECK(n10.display.pipes == 6 && n10.display.audio_endpoints == 7 && n10.display.dsc_encoders == 6 && n10.display.display_vmids == 16);
  CHECK(n14.display.pipes == 5 && n14.display.audio_endpoints == 6);
  CHECK(cs.display.pipes == 4 && cs.display.timing_generators == 2 && cs.display.dsc_encoders == 0 && cs.display.writeback == 0);
  // 7.5.
  CHECK(n10.gc_info.known && n10.gc_info.shader_engines == 2 && n10.gc_info.cu_per_sh == 10 && n10.gc_info.parameter_cache_depth == 1024);
  CHECK(n14.gc_info.shader_engines == 1 && n14.gc_info.cu_per_sh == 12 && n14.gc_info.tccs == 8 && n14.gc_info.parameter_cache_depth == 512);
  // 15.3: Navi 12 has the light-sleep set, Navi 14 has no ATHUB power gating.
  CHECK((n12.cg_flags & cg::kGfxMgls) != 0 && (n10.cg_flags & cg::kGfxMgls) == 0);
  CHECK((n14.pg_flags & pg::kAthub) == 0 && (n10.pg_flags & pg::kAthub) != 0);
}

void test_revisions() {
  CHECK(strap_revision(0x0A000000u, false) == 0xA);
  CHECK(strap_revision(0xF3FFFFFFu, false) == 0x3);   // only bits 27:24
  CHECK(strap_revision(0x0A000000u, true) == 0);      // SR-IOV
  CHECK(external_revision(chip_info(Chip::kNavi10), 0) == 0x01);
  CHECK(external_revision(chip_info(Chip::kNavi12), 2) == 0x0C);
  CHECK(external_revision(chip_info(Chip::kNavi14), 1) == 0x15);
  CHECK(external_revision(chip_info(Chip::kCyanSkillfish), 1) == 0x83);
  // Range edges.
  CHECK(chip_for_external_revision(0x00) == nullptr);
  CHECK(chip_for_external_revision(0x01)->chip == Chip::kNavi10);
  CHECK(chip_for_external_revision(0x09)->chip == Chip::kNavi10);
  CHECK(chip_for_external_revision(0x0A)->chip == Chip::kNavi12);
  CHECK(chip_for_external_revision(0x13)->chip == Chip::kNavi12);
  CHECK(chip_for_external_revision(0x14)->chip == Chip::kNavi14);
  CHECK(chip_for_external_revision(0x27)->chip == Chip::kNavi14);
  CHECK(chip_for_external_revision(0x28) == nullptr);
  CHECK(chip_for_external_revision(0x82)->chip == Chip::kCyanSkillfish);
  CHECK(chip_for_external_revision(0x86) == nullptr);
}

void test_rules() {
  const ChipInfo& n10 = chip_info(Chip::kNavi10);
  CHECK(!gfxoff_allowed(n10, 0xC1) && gfxoff_allowed(n10, 0xC2) && gfxoff_allowed(n10, 0xC3) && !gfxoff_allowed(n10, 0xC4));
  CHECK(gfxoff_allowed(chip_info(Chip::kNavi14), 0) && gfxoff_allowed(chip_info(Chip::kNavi12), 0));
  CHECK(!gfxoff_allowed(chip_info(Chip::kCyanSkillfish), 0xC2));
  const ChipInfo& n14 = chip_info(Chip::kNavi14);
  CHECK(uses_wks_firmware(n14, 0x7341, 0xC7) && uses_wks_firmware(n14, 0x7340, 0x00));
  CHECK(!uses_wks_firmware(n14, 0x7340, 0xC5));
  CHECK(!uses_wks_firmware(n10, 0x7310, 0));
  CHECK(needs_gpu_info(chip_info(Chip::kNavi12), 0x7360));
  CHECK(needs_gpu_info(chip_info(Chip::kCyanSkillfish), 0x13DB) && !needs_gpu_info(chip_info(Chip::kCyanSkillfish), 0x13FE));
  CHECK(!needs_gpu_info(n10, 0x7310));
  CHECK(image_optional(Image::kMec2) && !image_optional(Image::kRlc));
}

void test_firmware_names() {
  CHECK(name_is(Chip::kNavi10, Image::kSos, 0x731F, 0xC1, "amdgpu/navi10_sos.bin"));
  CHECK(name_is(Chip::kNavi10, Image::kPfp, 0x731F, 0xC1, "amdgpu/navi10_pfp.bin"));
  CHECK(name_is(Chip::kNavi10, Image::kSdma1, 0x731F, 0xC1, "amdgpu/navi10_sdma1.bin"));
  CHECK(name_is(Chip::kNavi10, Image::kVcn, 0x731F, 0xC1, "amdgpu/navi10_vcn.bin"));
  CHECK(name_is(Chip::kNavi14, Image::kMec2, 0x7341, 0, "amdgpu/navi14_mec2_wks.bin"));
  CHECK(name_is(Chip::kNavi14, Image::kCe, 0x7340, 0x00, "amdgpu/navi14_ce_wks.bin"));
  CHECK(name_is(Chip::kNavi14, Image::kCe, 0x7340, 0xC5, "amdgpu/navi14_ce.bin"));
  CHECK(name_is(Chip::kNavi14, Image::kRlc, 0x7341, 0, "amdgpu/navi14_rlc.bin"));   // no wks RLC
  CHECK(name_is(Chip::kNavi14, Image::kSdma, 0x7341, 0, "amdgpu/navi14_sdma.bin"));
  CHECK(name_is(Chip::kNavi12, Image::kCap, 0x7360, 0, "amdgpu/navi12_cap.bin"));
  CHECK(name_is(Chip::kNavi12, Image::kDmcu, 0x7360, 0, "amdgpu/navi12_dmcu.bin"));
  CHECK(name_is(Chip::kNavi12, Image::kGpuInfo, 0x7360, 0, "amdgpu/navi12_gpu_info.bin"));
  CHECK(name_is(Chip::kCyanSkillfish, Image::kMe, 0x13FE, 0, "amdgpu/cyan_skillfish2_me.bin"));
  CHECK(name_is(Chip::kCyanSkillfish, Image::kSdma1, 0x13DB, 0, "amdgpu/cyan_skillfish2_sdma1.bin"));
  CHECK(name_is(Chip::kCyanSkillfish, Image::kGpuInfo, 0x13DB, 0, "amdgpu/cyan_skillfish_gpu_info.bin"));
  // Images a chip does not have.
  FirmwareName name;
  CHECK(!firmware_name(chip_info(Chip::kNavi10), Image::kCap, 0x7310, 0, &name) && name.length == 0);
  CHECK(!firmware_name(chip_info(Chip::kNavi14), Image::kDmcu, 0x7340, 0, &name));
  CHECK(!firmware_name(chip_info(Chip::kCyanSkillfish), Image::kSos, 0x13FE, 0, &name));
  CHECK(!firmware_name(chip_info(Chip::kCyanSkillfish), Image::kSmc, 0x13FE, 0, &name));
  CHECK(!firmware_name(chip_info(Chip::kCyanSkillfish), Image::kVcn, 0x13FE, 0, &name));
  // The view matches the text.
  CHECK(firmware_name(chip_info(Chip::kNavi12), Image::kTa, 0x7362, 0, &name) && name.view().size() == strlen("amdgpu/navi12_ta.bin"));
}

void test_clocks() {
  const ChipInfo& n10 = chip_info(Chip::kNavi10);
  CHECK(peak_gfx_clock_mhz(n10, 0xF0) == 1830 && peak_gfx_clock_mhz(n10, 0xC0) == 1830);
  CHECK(peak_gfx_clock_mhz(n10, 0xF1) == 1755 && peak_gfx_clock_mhz(n10, 0xC1) == 1755);
  CHECK(peak_gfx_clock_mhz(n10, 0xC5) == 1625);
  const ChipInfo& n14 = chip_info(Chip::kNavi14);
  CHECK(peak_gfx_clock_mhz(n14, 0xC7) == 1670 && peak_gfx_clock_mhz(n14, 0xF4) == 1670);
  CHECK(peak_gfx_clock_mhz(n14, 0xC1) == 1448 && peak_gfx_clock_mhz(n14, 0xF2) == 1448);
  CHECK(peak_gfx_clock_mhz(n14, 0xC3) == 1181 && peak_gfx_clock_mhz(n14, 0xF6) == 1181 && peak_gfx_clock_mhz(n14, 0xC5) == 1181);
  CHECK(peak_gfx_clock_mhz(n14, 0x00) == 1448);
  CHECK(peak_gfx_clock_mhz(chip_info(Chip::kNavi12), 0) == 1100);
  CHECK(peak_gfx_clock_mhz(chip_info(Chip::kCyanSkillfish), 0) == 0);
  CHECK(expected_driver_if_version(n10) == 0x37 && expected_driver_if_version(n14) == 0x38);
  CHECK(expected_driver_if_version(chip_info(Chip::kNavi12)) == 0x38 && expected_driver_if_version(chip_info(Chip::kCyanSkillfish)) == 0);
}

}  // namespace

int main() {
  test_devices();
  test_ip_versions_and_limits();
  test_revisions();
  test_rules();
  test_firmware_names();
  test_clocks();
  if (g_failed != 0) {
    printf("AmdNavi1xChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xChipTest: all passed\n");
  return 0;
}
