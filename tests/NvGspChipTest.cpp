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

// Chip identification, version binding and firmware names (GspRm.md 1.1, 1.2, 8.1, 17.3) and spot checks of the generated tables against
// the companion documents (GspRm.Functions.md, R535Structures.md, R570Structures.md, Constants.md).
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

using namespace hardware::nv_gsp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

bool same(StringView a, const char* b) { return a.equals(StringView(b)); }

void test_identification() {
  // BOOT_42 bits 29:20 hold the chip ID; other bits do not matter.
  const NvGspChip* chip = nv_gsp_find_chip((0x174u << 20) | 0xa1u);
  CHECK(chip && strcmp(chip->name, "ga104") == 0 && chip->family == NvGspFamily::Ga10x);
  chip = nv_gsp_find_chip((0x162u << 20) | (3u << 30));
  CHECK(chip && strcmp(chip->name, "tu102") == 0);
  CHECK(nv_gsp_find_chip(0xffffffffu) == nullptr);   // a device that does not answer
  CHECK(nv_gsp_find_chip(0) == nullptr);
  CHECK(nv_gsp_find_chip(0x140u << 20) == nullptr);   // GV100: no GSP
  CHECK(nv_gsp_find_chip(0x175u << 20) == nullptr);   // a hole in the GA10x range
  CHECK_EQ(nv_gsp_chips().size(), 24);
  for (const NvGspChip& c : nv_gsp_chips()) {
    CHECK(nv_gsp_chip_by_id(c.chip_id) == &c);
    CHECK(nv_gsp_find_chip(uint32_t{c.chip_id} << 20) == &c);
  }

  // Boot paths and properties per family (1.1).
  CHECK(nv_gsp_chip_by_id(0x166)->boot_path() == NvGspBootPath::FwsecBootloader);
  CHECK(nv_gsp_chip_by_id(0x168)->boot_path() == NvGspBootPath::FwsecBootloader);
  CHECK(nv_gsp_chip_by_id(0x170)->boot_path() == NvGspBootPath::BooterOnly);
  CHECK(nv_gsp_chip_by_id(0x172)->boot_path() == NvGspBootPath::FwsecBrom);
  CHECK(nv_gsp_chip_by_id(0x194)->boot_path() == NvGspBootPath::FwsecBrom);
  CHECK(nv_gsp_chip_by_id(0x180)->boot_path() == NvGspBootPath::Fsp);
  CHECK(nv_gsp_chip_by_id(0x1a0)->boot_path() == NvGspBootPath::Fsp);
  CHECK(nv_gsp_chip_by_id(0x1b2)->boot_path() == NvGspBootPath::Fsp);
  CHECK(!nv_gsp_chip_by_id(0x170)->has_frts() && nv_gsp_chip_by_id(0x172)->has_frts());
  CHECK(!nv_gsp_chip_by_id(0x170)->riscv_ga102() && !nv_gsp_chip_by_id(0x164)->riscv_ga102() && nv_gsp_chip_by_id(0x172)->riscv_ga102());
  CHECK(nv_gsp_chip_by_id(0x164)->libos == 2 && nv_gsp_chip_by_id(0x170)->libos == 2 && nv_gsp_chip_by_id(0x172)->libos == 3);
  CHECK(nv_gsp_chip_by_id(0x197)->pre_scrub_limited() && !nv_gsp_chip_by_id(0x170)->pre_scrub_limited() && !nv_gsp_chip_by_id(0x180)->pre_scrub_limited());
  CHECK(strcmp(nv_gsp_chip_by_id(0x167)->signature_section(), ".fwsignature_tu11x") == 0);
  CHECK(strcmp(nv_gsp_chip_by_id(0x193)->signature_section(), ".fwsignature_ad10x") == 0);
  CHECK(strcmp(nv_gsp_chip_by_id(0x1b7)->signature_section(), ".fwsignature_gb20x") == 0);
  CHECK(nv_gsp_chip_by_id(0x172)->cc_signature_section() == nullptr);
  CHECK(strcmp(nv_gsp_chip_by_id(0x180)->cc_signature_section(), ".fwsignature_cc_gh100") == 0);
}

void test_versions() {
  CHECK(same(nv_gsp_version_text(NvGspVersion::R535), "535.113.01"));
  CHECK(same(nv_gsp_version_text(NvGspVersion::R570), "570.144"));
  NvGspVersion v[2];
  CHECK_EQ(nv_gsp_versions_for(*nv_gsp_chip_by_id(0x174), v), 2);
  CHECK(v[0] == NvGspVersion::R570 && v[1] == NvGspVersion::R535);
  CHECK_EQ(nv_gsp_versions_for(*nv_gsp_chip_by_id(0x180), v), 1);
  CHECK(v[0] == NvGspVersion::R570);

  // RPC and event numbers (GspRm.Functions.md).
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R535, Rpc::ContinuationRecord), 71);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R570, Rpc::GspSetSystemInfo), 72);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R570, Rpc::GspRmAlloc), 103);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R535, Rpc::Reserved201), 201);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R570, Rpc::Reserved201), kNoNumber);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R535, Rpc::CtrlGpuQueryEccStatus), kNoNumber);
  CHECK_EQ(nv_gsp_rpc_number(NvGspVersion::R570, Rpc::CtrlGpuQueryEccStatus), 201);
  CHECK_EQ(nv_gsp_event_number(NvGspVersion::R535, Event::GspInitDone), 0x1001);
  CHECK_EQ(nv_gsp_event_number(NvGspVersion::R535, Event::NvlinkFaultUp), 0x101c);
  CHECK_EQ(nv_gsp_event_number(NvGspVersion::R570, Event::NvlinkFaultUp), 0x101b);

  Optional<Event> e = nv_gsp_event_from_number(NvGspVersion::R570, 0x101b);
  CHECK(e.has_value() && *e == Event::NvlinkFaultUp);
  e = nv_gsp_event_from_number(NvGspVersion::R535, 0x1002);
  CHECK(e.has_value() && *e == Event::GspRunCpuSequencer);
  CHECK(!nv_gsp_event_from_number(NvGspVersion::R535, 0x1000).has_value());   // FIRST_EVENT is not an event
  CHECK(!nv_gsp_event_from_number(NvGspVersion::R535, 0x101f).has_value());   // NUM_EVENTS neither
  CHECK(!nv_gsp_event_from_number(NvGspVersion::R535, 0x5000).has_value());
  Optional<Rpc> r = nv_gsp_rpc_from_number(NvGspVersion::R570, 201);
  CHECK(r.has_value() && *r == Rpc::CtrlGpuQueryEccStatus);
  r = nv_gsp_rpc_from_number(NvGspVersion::R535, 201);
  CHECK(r.has_value() && *r == Rpc::Reserved201);
  CHECK(!nv_gsp_rpc_from_number(NvGspVersion::R535, 0xffff).has_value());   // the absent marker
  CHECK(!nv_gsp_event_from_number(NvGspVersion::R570, 0xffff).has_value());
  CHECK(!nv_gsp_rpc_from_number(NvGspVersion::R535, 203).has_value());      // NUM_FUNCTIONS of 535
  r = nv_gsp_rpc_from_number(NvGspVersion::R570, 203);
  CHECK(r.has_value() && *r == Rpc::CtrlDbgGetModeMmuDebug);
  CHECK(!nv_gsp_rpc_from_number(NvGspVersion::R535, 0x1001).has_value());
  // Every number maps back to itself.
  for (uint32_t i = 0; i < static_cast<uint32_t>(Rpc::Count); ++i) {
    for (NvGspVersion ver : {NvGspVersion::R535, NvGspVersion::R570}) {
      const uint16_t n = nv_gsp_rpc_number(ver, static_cast<Rpc>(i));
      if (n == kNoNumber || static_cast<Rpc>(i) == Rpc::NumFunctions) continue;
      const Optional<Rpc> back = nv_gsp_rpc_from_number(ver, n);
      CHECK(back.has_value() && nv_gsp_rpc_number(ver, *back) == n);
    }
  }
}

void test_firmware_names() {
  NvGspFirmwareName name;
  const NvGspChip& ga104 = *nv_gsp_chip_by_id(0x174);
  CHECK(nv_gsp_firmware_name(ga104, NvGspVersion::R570, NvGspImage::BooterLoad, &name) && same(name.view(), "nvidia/ga104/gsp/booter_load-570.144.bin"));
  CHECK(nv_gsp_firmware_name(ga104, NvGspVersion::R535, NvGspImage::Gsp, &name) && same(name.view(), "nvidia/ga104/gsp/gsp-535.113.01.bin"));
  CHECK(nv_gsp_firmware_name(ga104, NvGspVersion::R570, NvGspImage::Bootloader, &name) && same(name.view(), "nvidia/ga104/gsp/bootloader-570.144.bin"));
  CHECK(!nv_gsp_firmware_name(ga104, NvGspVersion::R570, NvGspImage::Fmc, &name));
  CHECK(!nv_gsp_firmware_name(ga104, NvGspVersion::R570, NvGspImage::Scrubber, &name));
  CHECK(!nv_gsp_firmware_name(ga104, NvGspVersion::R570, NvGspImage::GenericBootloader570, &name));
  CHECK_EQ(name.length, 0);
  const NvGspChip& tu102 = *nv_gsp_chip_by_id(0x162);
  CHECK(nv_gsp_firmware_name(tu102, NvGspVersion::R535, NvGspImage::GenericBootloaderAcr, &name) && same(name.view(), "nvidia/tu102/acr/bl.bin"));
  CHECK(nv_gsp_firmware_name(tu102, NvGspVersion::R570, NvGspImage::GenericBootloader570, &name) && same(name.view(), "nvidia/tu102/gsp/gen_bootloader-570.144.bin"));
  CHECK(!nv_gsp_firmware_name(tu102, NvGspVersion::R535, NvGspImage::GenericBootloader570, &name));
  const NvGspChip& ga100 = *nv_gsp_chip_by_id(0x170);
  CHECK(!nv_gsp_firmware_name(ga100, NvGspVersion::R570, NvGspImage::GenericBootloaderAcr, &name));
  CHECK(nv_gsp_firmware_name(ga100, NvGspVersion::R570, NvGspImage::GenericBootloader570, &name));
  const NvGspChip& ad107 = *nv_gsp_chip_by_id(0x197);
  CHECK(nv_gsp_firmware_name(ad107, NvGspVersion::R570, NvGspImage::Scrubber, &name) && same(name.view(), "nvidia/ad107/gsp/scrubber-570.144.bin"));
  CHECK(!nv_gsp_firmware_name(ad107, NvGspVersion::R535, NvGspImage::Scrubber, &name));
  const NvGspChip& gh100 = *nv_gsp_chip_by_id(0x180);
  CHECK(nv_gsp_firmware_name(gh100, NvGspVersion::R570, NvGspImage::Fmc, &name) && same(name.view(), "nvidia/gh100/gsp/fmc-570.144.bin"));
  CHECK(!nv_gsp_firmware_name(gh100, NvGspVersion::R570, NvGspImage::BooterLoad, &name));
  CHECK(!nv_gsp_firmware_name(gh100, NvGspVersion::R535, NvGspImage::Gsp, &name));   // no 535 for Hopper
}

void test_generated_tables() {
  // Structure sizes and offsets from R535Structures.md / R570Structures.md.
  CHECK_EQ(r535::GspFwWprMeta::kBytes, 256);
  CHECK_EQ(r535::GspFwWprMeta::kMagic, 0);
  CHECK_EQ(r535::GspFwWprMeta::kRevision, 8);
  CHECK_EQ(r570::GspFwWprMeta::kBytes, 256);
  CHECK_EQ(r535::LibosMemoryRegionInitArgument::kBytes, 32);
  CHECK_EQ(r535::GSP_MSG_QUEUE_ELEMENT::kRpc, 0x30);
  CHECK_EQ(r535::rpc_message_header_v03_00::kBytes, 0x20);
  CHECK_EQ(r535::GSP_ARGUMENTS_CACHED::kSrInitArguments, 0x30);
  CHECK_EQ(r570::GSP_ARGUMENTS_CACHED::kSrInitArguments, 0x20);
  CHECK_EQ(r570::GSP_ARGUMENTS_CACHED::kBDmemStack, 0x30);
  // Control numbers that moved between the versions (Constants.md / ControlCalls.md).
  CHECK_EQ(r535::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED, 0x730120);
  CHECK_EQ(r570::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED, 0x730107);
  CHECK_EQ(r535::RM_ENGINE_TYPE_NVJPEG0, 0x35);
  CHECK_EQ(r570::RM_ENGINE_TYPE_NVJPEG0, 0x36);
  CHECK_EQ(r570::NV2080_CTRL_CMD_INTERNAL_INTR_GET_KERNEL_TABLE, 0x20800a5c);   // a 535 value 570 shares
}

}  // namespace

int main() {
  test_identification();
  test_versions();
  test_firmware_names();
  test_generated_tables();
  if (g_failed) {
    printf("NvGspChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspChipTest: all passed\n");
  return 0;
}
