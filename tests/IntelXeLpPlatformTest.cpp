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

// Identification of docs/Hardware/Intel/Gen12XeLP.md sections 1.1 to 1.3, 8 and 13.6, and the generated tables against the document.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"

using namespace hardware::intel_xelp;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static XeLpIdentity id_of(uint16_t device, uint8_t revision = 0) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, revision, &id));
  return id;
}

static void test_tables() {
  // The device table is sorted and has no duplicate (the lookup is a binary search).
  const uint32_t n = sizeof(tables::kDevices) / sizeof(tables::kDevices[0]);
  CHECK(n == 71);
  for (uint32_t i = 1; i < n; ++i) CHECK(tables::kDevices[i - 1].device_id < tables::kDevices[i].device_id);
  // Every row identifies as itself.
  for (const tables::DeviceRow& row : tables::kDevices) {
    XeLpIdentity id;
    CHECK(identify(kIntelVendor, row.device_id, 0, &id));
    CHECK(id.subplatform == row.subplatform && id.gt == row.gt && id.tgl_uy == row.tgl_uy);
  }
  // A few registers of section 5 (generated).
  CHECK(reg::kMcrSelector == 0xfdc);
  CHECK(reg::kGtVeboxVdboxDisable == 0x9140);
  CHECK(reg::kGlobalMocs == 0x4000 && reg::kGlobalMocsCount == 64);
  CHECK(reg::kLncfcmocs == 0xb020 && reg::kLncfcmocsCount == 32);
  CHECK(reg::eng::kForceToNonpriv == 0x4d0 && reg::eng::kForceToNonprivCount == 12);
  CHECK(reg::eng::kCsbEntry0To5 == 0x370 && reg::eng::kCsbEntry6To11 == 0x3c0);
}

static void test_identify() {
  // Tiger Lake GT2 UY.
  XeLpIdentity tgl = id_of(0x9a49, 1);
  CHECK(tgl.subplatform == Subplatform::TigerLake && tgl.gt == Gt::Gt2 && tgl.tgl_uy && tgl.stepping == Stepping::B0);
  CHECK(tgl.ip_version == 1200 && !tgl.stepping_beyond_table);
  CHECK(id_of(0x9a49, 2).stepping == Stepping::B1 && id_of(0x9a49, 3).stepping == Stepping::C0);
  // Tiger Lake GT1 (not UY) uses the other table: revision 1 is B0, 2 is above every listed one.
  XeLpIdentity tgl1 = id_of(0x9a60, 2);
  CHECK(tgl1.gt == Gt::Gt1 && !tgl1.tgl_uy && tgl1.stepping == Stepping::B0 && tgl1.stepping_beyond_table);
  // Rocket Lake: 2 and 3 are not listed: the next higher listed (4) is C0.
  CHECK(id_of(0x4c8a, 2).stepping == Stepping::C0 && id_of(0x4c8a, 4).stepping == Stepping::C0);
  CHECK(id_of(0x4c8c).gt == Gt::Gt0p5);
  // DG1: IP 12.10.
  XeLpIdentity dg1 = id_of(0x4905, 1);
  CHECK(dg1.subplatform == Subplatform::Dg1 && dg1.ip_version == 1210 && dg1.stepping == Stepping::B0);
  // Alder Lake S: 0 and 1 are A0, 2 goes to 4 (B0), 8 C0, 0xc D0.
  CHECK(id_of(0x4680, 1).stepping == Stepping::A0 && id_of(0x4680, 2).stepping == Stepping::B0);
  CHECK(id_of(0x4680, 8).stepping == Stepping::C0 && id_of(0x4680, 0xc).stepping == Stepping::D0);
  // Alder Lake P and N.
  CHECK(id_of(0x46a6, 4).stepping == Stepping::B0 && id_of(0x46a6, 0xc).stepping == Stepping::C0);
  CHECK(id_of(0x46d1).subplatform == Subplatform::AlderLakeN && id_of(0x46d2).gt == Gt::Gt0p5);
  // Raptor Lake S: below 4 goes to 4 (D0); U takes the P table (status file).
  CHECK(id_of(0xa780, 0).stepping == Stepping::D0);
  XeLpIdentity rplu = id_of(0xa721, 4);
  CHECK(rplu.subplatform == Subplatform::RaptorLakeU && rplu.stepping == Stepping::C0 && !rplu.stepping_beyond_table);
  XeLpIdentity rplp = id_of(0xa7a0, 5);
  CHECK(rplp.stepping == Stepping::C0 && rplp.stepping_beyond_table);
  // Refusals: another vendor, an unknown ID, a null output; nothing written.
  XeLpIdentity untouched;
  untouched.device_id = 0x1234;
  CHECK(!identify(0x1002, 0x9a49, 0, &untouched) && untouched.device_id == 0x1234);
  CHECK(!identify(kIntelVendor, 0x9a4a, 0, &untouched) && untouched.device_id == 0x1234);
  CHECK(!identify(kIntelVendor, 0x0000, 0, &untouched) && !identify(kIntelVendor, 0xffff, 0, &untouched));
  CHECK(!identify(kIntelVendor, 0x9a49, 0, nullptr));
  CHECK(!XeLpIdentity{}.valid());
  // Names.
  CHECK(strcmp(subplatform_name(Subplatform::RaptorLakeU), "Raptor Lake U") == 0);
  CHECK(strcmp(stepping_name(Stepping::B1), "B1") == 0 && strcmp(gt_name(Gt::Gt0p5), "GT0.5") == 0);
}

static void test_features() {
  using hardware::intel_mem::Platform;
  const XeLpFeatures tgl = features_of(id_of(0x9a49));
  CHECK(tgl.mem_platform == Platform::TigerLake && tgl.possible_video == 0x5 && tgl.possible_video_enhance == 0x1);
  CHECK(tgl.ppgtt_bits == 48 && tgl.llc && !tgl.local_memory && tgl.mocs == MocsTableKind::TigerLake);
  CHECK(tgl.urb_kib == 512 && tgl.pxp && !tgl.gsc_heci && tgl.sriov && tgl.guc_policy == GucPolicy::None);
  CHECK(tgl.max_dss == 6 && tgl.l3_banks == 8 && tgl.eus_per_dss == 16 && tgl.dma_bits == 39);
  const XeLpFeatures rkl = features_of(id_of(0x4c8a));
  CHECK(rkl.mem_platform == Platform::RocketLake && rkl.possible_video == 0x1 && !rkl.sriov && rkl.guc_policy == GucPolicy::None);
  CHECK(rkl.max_dss == 2 && rkl.l3_banks == 4 && rkl.mocs == MocsTableKind::TigerLake);
  CHECK(features_of(id_of(0x4c8c)).max_dss == 1);
  const XeLpFeatures dg1 = features_of(id_of(0x4905));
  CHECK(dg1.mem_platform == Platform::Dg1 && dg1.ppgtt_bits == 47 && !dg1.llc && dg1.local_memory && dg1.discrete);
  CHECK(dg1.mocs == MocsTableKind::Dg1 && dg1.l3_full_way_only && dg1.urb_kib == 768 && !dg1.pxp && dg1.gsc_heci);
  CHECK(!dg1.sriov && dg1.guc_policy == GucPolicy::GucSubmission);
  const XeLpFeatures adls = features_of(id_of(0x4680));
  CHECK(adls.mem_platform == Platform::AlderLake && adls.mocs == MocsTableKind::Gen12 && adls.guc_policy == GucPolicy::HucAuthOnly);
  CHECK(adls.alder_lake_s_family && !adls.alder_lake_p_family && adls.sriov);
  const XeLpFeatures adlp = features_of(id_of(0x46a6));
  CHECK(adlp.alder_lake_p_family && adlp.guc_policy == GucPolicy::GucSubmission && adlp.sriov);
  CHECK(features_of(id_of(0x46d1)).alder_lake_p_family);
  const XeLpFeatures rpls = features_of(id_of(0xa780));
  CHECK(rpls.mem_platform == Platform::RaptorLake && rpls.alder_lake_s_family && rpls.guc_policy == GucPolicy::GucSubmission);
  CHECK(features_of(id_of(0xa721)).alder_lake_p_family && features_of(id_of(0xa7a0)).mem_platform == Platform::RaptorLake);
  // An invalid identity gives the defaults (no platform).
  CHECK(features_of(XeLpIdentity{}).mem_platform == Platform::Count);
  // The wave 1 device.
  const hardware::intel_mem::IntelMemDevice d = mem_device(id_of(0x4905, 1));
  CHECK(d.platform == Platform::Dg1 && d.graphics_version == 1210 && d.revision == 1);
  CHECK(mem_device(id_of(0x9a49)).graphics_version == 1200);
  CHECK(mem_device(XeLpIdentity{}).platform != Platform::Dg1);
}

static bool has(const hardware::intel_uc::UcFirmwareCandidates& list, const char* path) {
  for (const hardware::intel_uc::UcFirmwareCandidate& c : list.view())
    if (strcmp(c.path, path) == 0) return true;
  return false;
}

static void test_firmware_names() {
  using hardware::intel_uc::UcFirmwareKind;
  using hardware::intel_uc::uc_firmware_candidates;
  struct Row {
    uint16_t device;
    const char* guc;
    const char* huc;
  };
  // Section 8: the major-only (xe) names of every sub-platform.
  const Row rows[] = {
      {0x9a49, "i915/tgl_guc_70.bin", "i915/tgl_huc.bin"},   {0x4c8a, "i915/tgl_guc_70.bin", "i915/tgl_huc.bin"},
      {0x4905, "i915/dg1_guc_70.bin", "i915/dg1_huc.bin"},   {0x4680, "i915/tgl_guc_70.bin", "i915/tgl_huc.bin"},
      {0xa780, "i915/tgl_guc_70.bin", "i915/tgl_huc.bin"},   {0x46d1, "i915/tgl_guc_70.bin", "i915/tgl_huc.bin"},
      {0x46a6, "i915/adlp_guc_70.bin", "i915/tgl_huc.bin"},  {0xa7a0, "i915/adlp_guc_70.bin", "i915/tgl_huc.bin"},
      {0xa721, "i915/adlp_guc_70.bin", "i915/tgl_huc.bin"},
  };
  for (const Row& r : rows) {
    const hardware::intel_uc::UcPlatform p = uc_platform(id_of(r.device));
    const auto guc = uc_firmware_candidates(p, UcFirmwareKind::Guc);
    const auto huc = uc_firmware_candidates(p, UcFirmwareKind::Huc);
    CHECK(guc.count > 0 && strcmp(guc.entries[0].path, r.guc) == 0);
    CHECK(huc.count > 0 && strcmp(huc.entries[0].path, r.huc) == 0);
  }
  // The i915 fallbacks of section 8.
  CHECK(has(uc_firmware_candidates(uc_platform(id_of(0x9a49)), UcFirmwareKind::Guc), "i915/tgl_guc_70.1.1.bin"));
  CHECK(has(uc_firmware_candidates(uc_platform(id_of(0x9a49)), UcFirmwareKind::Huc), "i915/tgl_huc_7.9.3.bin"));
  CHECK(has(uc_firmware_candidates(uc_platform(id_of(0x4680)), UcFirmwareKind::Guc), "i915/tgl_guc_69.0.3.bin"));
  CHECK(has(uc_firmware_candidates(uc_platform(id_of(0x46a6)), UcFirmwareKind::Guc), "i915/adlp_guc_69.0.3.bin"));
  // Steppings and IP as the GuC unit counts them.
  const hardware::intel_uc::UcPlatform dg1 = uc_platform(id_of(0x4905, 1));
  CHECK(dg1.graphics_ip == 1210 && dg1.graphics_stepping == 0x10 && dg1.discrete && dg1.pci_device == 0x4905);
  CHECK(uc_platform(id_of(0x9a49, 2)).graphics_stepping == 0x11);
}

int main() {
  test_tables();
  test_identify();
  test_features();
  test_firmware_names();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpPlatformTest: all passed\n");
  return 0;
}
