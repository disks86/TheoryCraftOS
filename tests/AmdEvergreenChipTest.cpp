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

// Evergreen / Northern Islands identification (AmdEvergreenChip) against docs/Hardware/AMD/EvergreenNorthernIslands.md sections 1.1-1.3,
// 3.4, 7.3, 8.1 and 13.1, and the generated device table against RadeonKmsCore's table of the same IDs.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::Family;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  if (!AmdEvergreenChip::identify(device, &out)) printf("FAILED: 0x%04x not identified\n", device), ++g_failed;
  return out;
}

void device_table() {
  // 1.2: the family counts of the table headings.
  uint32_t counts[kFamilyCount] = {};
  uint32_t previous = 0;
  for (const tables::DeviceRow& row : tables::kDevices) {
    CHECK(row.device > previous);   // sorted, no duplicates (binary search depends on it)
    previous = row.device;
    CHECK(row.family < kFamilyCount);
    if (row.family < kFamilyCount) ++counts[row.family];
    // Every ID is RadeonKmsCore's too, with the same family and the same mobility/IGP flags.
    hardware::amd_radeon::DeviceEntry entry{};
    CHECK(hardware::amd_radeon::find_device(row.device, &entry));
    CHECK(entry.family == static_cast<uint8_t>(static_cast<uint32_t>(Family::Cedar) + row.family));
    CHECK(((entry.flags & hardware::amd_radeon::flag::kMobility) != 0) == (row.mobility != 0));
    CHECK(((entry.flags & hardware::amd_radeon::flag::kIgp) != 0) == (row.igp != 0));
  }
  const uint32_t expected[kFamilyCount] = {12, 9, 10, 10, 2, 9, 9, 5, 13, 26, 15, 15, 37};
  for (uint32_t i = 0; i < kFamilyCount; ++i) CHECK(counts[i] == expected[i]);
  // And the other direction: every Evergreen..Aruba row of RadeonKmsCore is here.
  hardware::amd_radeon::DeviceEntry entry{};
  uint32_t theirs = 0;
  for (uint32_t i = 0; hardware::amd_radeon::device_at(i, &entry); ++i) {
    const bool ours = entry.family >= static_cast<uint8_t>(Family::Cedar) && entry.family <= static_cast<uint8_t>(Family::Aruba);
    if (!ours) continue;
    ++theirs;
    AmdEvergreenChip found;
    CHECK(AmdEvergreenChip::identify(entry.device, &found));
  }
  CHECK(theirs == 172);
}

void identification() {
  CHECK(chip(0x68E0).is(Family::Cedar) && chip(0x68E0).mobility() && !chip(0x68E0).igp());
  CHECK(chip(0x68FE).is(Family::Cedar) && !chip(0x68FE).mobility());
  CHECK(chip(0x689C).is(Family::Hemlock));
  CHECK(chip(0x980A).is(Family::Palm) && chip(0x980A).igp() && !chip(0x980A).mobility());
  CHECK(chip(0x9641).is(Family::Sumo) && chip(0x9641).igp() && chip(0x9641).mobility());
  CHECK(chip(0x9649).is(Family::Sumo2));
  CHECK(chip(0x6743).is(Family::Turks) && chip(0x6743).mobility());   // inside the range 6740-6745 M
  CHECK(chip(0x6746).is(Family::Turks) && !chip(0x6746).mobility());
  CHECK(chip(0x6705).is(Family::Cayman));
  CHECK(chip(0x99A4).is(Family::Aruba) && chip(0x99A4).igp() && !chip(0x99A4).mobility());
  AmdEvergreenChip none;
  CHECK(!AmdEvergreenChip::identify(0x0000, &none));
  CHECK(!AmdEvergreenChip::identify(0xFFFF, &none));
  CHECK(!AmdEvergreenChip::identify(0x6798, &none));   // Tahiti: Southern Islands, another unit
  CHECK(!AmdEvergreenChip::identify(0x9400, &none));   // R600
  CHECK(strcmp(chip(0x6718).name(), "cayman") == 0);
  // RadeonKmsCore's view.
  const hardware::amd_radeon::AmdRadeonChip radeon = chip(0x9641).radeon();
  CHECK(radeon.family() == Family::Sumo && radeon.igp() && radeon.mobility() && radeon.pcie());
}

void predicates() {
  const AmdEvergreenChip cedar = chip(0x68E8), palm = chip(0x9802), sumo2 = chip(0x9642), barts = chip(0x6738),
                         caicos = chip(0x6779), cayman = chip(0x6718), aruba = chip(0x9900), cypress = chip(0x6898);
  CHECK(!cedar.dce41() && palm.dce41() && sumo2.dce41() && !aruba.dce41() && !barts.dce41());
  CHECK(!cypress.dce5() && barts.dce5() && cayman.dce5() && !palm.dce5());
  CHECK(aruba.dce6() && !cayman.dce6());
  CHECK(cayman.cayman_path() && aruba.cayman_path() && !barts.cayman_path());
  CHECK(aruba.has_vce() && !cayman.has_vce());
  CHECK(cayman.uvd_semaphore_31() && !barts.uvd_semaphore_31());
  CHECK(cayman.mc_address_bits() == 40 && barts.mc_address_bits() == 36 && aruba.mc_address_bits() == 40);
  CHECK(!cypress.writeback_always() && palm.writeback_always() && aruba.writeback_always());
  CHECK(!cedar.has_vertex_cache() && !palm.has_vertex_cache() && !sumo2.has_vertex_cache() && !caicos.has_vertex_cache());
  CHECK(cypress.has_vertex_cache() && barts.has_vertex_cache() && cayman.has_vertex_cache() && aruba.has_vertex_cache());
  CHECK(barts.has_mc_firmware() && cayman.has_mc_firmware() && !aruba.has_mc_firmware() && !cypress.has_mc_firmware());
  CHECK(cedar.crtc_count() == 4 && caicos.crtc_count() == 4 && aruba.crtc_count() == 4);
  CHECK(cypress.crtc_count() == 6 && barts.crtc_count() == 6 && cayman.crtc_count() == 6 && chip(0x68C8).crtc_count() == 6);
  CHECK(palm.crtc_count() == 2 && sumo2.crtc_count() == 2);
  CHECK(palm.afmt_block_count() == 2 && cypress.afmt_block_count() == 6);
  CHECK(barts.l0s_allowed() && cayman.l0s_allowed() && !cypress.l0s_allowed() && !palm.l0s_allowed() && !aruba.l0s_allowed());
  CHECK(cayman.has_second_dma() && aruba.has_second_dma() && !barts.has_second_dma());
}

void configuration() {
  const ChipConfig cypress = chip(0x6898).config();
  CHECK(cypress.shader_engines == 2 && cypress.max_pipes == 4 && cypress.max_tile_pipes == 8 && cypress.simds_per_se == 10);
  CHECK(cypress.backends == 8 && cypress.threads == 248 && cypress.stack_entries == 512 && cypress.sc_prim_fifo == 0x100);
  CHECK(cypress.gb_addr_config == 0x02011003 && cypress.export_colour == 256 && cypress.cf_insts == 2);
  const ChipConfig cedar = chip(0x68E8).config();
  CHECK(cedar.threads == 192 && cedar.gs_threads == 16 && cedar.export_position == 32 && cedar.hw_contexts == 4);
  CHECK(cedar.gb_addr_config == 0x02010001 && cedar.sc_prim_fifo == 0x40);
  CHECK(chip(0x6718).config().tcc_count == 8 && chip(0x6718).config().sx_sets == 8 && chip(0x6718).config().backends == 4);
  CHECK(chip(0x99A4).config().tcc_count == 2 && chip(0x99A4).config().gb_addr_config == 0x12010001);
  // 1.3: Sumo SIMDs.
  CHECK(chip(0x9648).config().simds_per_se == 3);
  CHECK(chip(0x9647).config().simds_per_se == 4 && chip(0x964A).config().simds_per_se == 4);
  CHECK(chip(0x9640).config().simds_per_se == 5 && chip(0x964F).config().simds_per_se == 5);
  // 1.3: the four Aruba configurations.
  const ChipConfig six = chip(0x9999).config();
  CHECK(six.simds_per_se == 6 && six.backends == 2 && six.hw_contexts == 8 && six.export_colour == 256 && six.export_position == 64 &&
        six.export_smx == 192);
  const ChipConfig four = chip(0x990A).config();
  CHECK(four.simds_per_se == 4 && four.backends == 2 && four.hw_contexts == 8);
  const ChipConfig three = chip(0x99A0).config();
  CHECK(three.simds_per_se == 3 && three.backends == 1 && three.hw_contexts == 4 && three.export_colour == 128 &&
        three.export_position == 32 && three.export_smx == 96);
  const ChipConfig two = chip(0x9992).config();
  CHECK(two.simds_per_se == 2 && two.backends == 1 && two.hw_contexts == 4);
  for (const tables::DeviceRow& row : tables::kDevices) {
    const ChipConfig c = chip(row.device).config();
    CHECK(c.sc_hiz_fifo == 0x30 && c.sc_earlyz_fifo == 0x130 && c.gprs == 256);
  }
}

void golden() {
  // 1.3: Devastator against Scrapper.
  CHECK(chip(0x9903).devastator() && chip(0x990F).devastator() && chip(0x9918).devastator());
  CHECK(!chip(0x9919).devastator() && !chip(0x9990).devastator() && !chip(0x6718).devastator());
  AmdEvergreenChip::GoldenTables t = chip(0x9900).golden_tables();
  CHECK(t.count == 2 && t.table[0].data() == tables::kDvstGoldenRegisters && t.table[1].data() == tables::kDvstGoldenRegisters2);
  t = chip(0x9990).golden_tables();
  CHECK(t.count == 2 && t.table[0].data() == tables::kScrapperGoldenRegisters && t.table[1].data() == tables::kDvstGoldenRegisters2);
  t = chip(0x68E8).golden_tables();
  CHECK(t.count == 3 && t.table[0].data() == tables::kCedarGoldenRegisters &&
        t.table[1].data() == tables::kEvergreenGoldenRegisters2 && t.table[2].data() == tables::kCedarMgcgInit);
  t = chip(0x689D).golden_tables();
  CHECK(t.count == 3 && t.table[0].data() == tables::kEvergreenGoldenRegisters && t.table[2].data() == tables::kCypressMgcgInit);
  t = chip(0x9642).golden_tables();
  CHECK(t.count == 2 && t.table[0].data() == tables::kSupersumoGoldenRegisters && t.table[1].data() == tables::kSumoGoldenRegisters);
  t = chip(0x9640).golden_tables();
  CHECK(t.count == 1 && t.table[0].data() == tables::kSupersumoGoldenRegisters);
  t = chip(0x9802).golden_tables();
  CHECK(t.count == 1 && t.table[0].data() == tables::kWrestlerGoldenRegisters);
  t = chip(0x6779).golden_tables();
  CHECK(t.count == 1 && t.table[0].data() == tables::kCaicosGoldenRegisters);
  t = chip(0x6718).golden_tables();
  CHECK(t.count == 2 && t.table[1].data() == tables::kCaymanGoldenRegisters2);
  for (const tables::DeviceRow& row : tables::kDevices) {
    const AmdEvergreenChip::GoldenTables g = chip(row.device).golden_tables();
    CHECK(g.count >= 1);
    for (uint32_t i = 0; i < g.count; ++i) CHECK(!g.table[i].empty());
  }
}

void firmware() {
  const AmdEvergreenChip hemlock = chip(0x689C), palm = chip(0x9802), turks = chip(0x6758), cayman = chip(0x6718),
                         aruba = chip(0x9900), cedar = chip(0x68E8);
  CHECK(strcmp(hemlock.firmware_name(FirmwareImage::Pfp), "radeon/CYPRESS_pfp.bin") == 0);
  CHECK(strcmp(palm.firmware_name(FirmwareImage::Rlc), "radeon/SUMO_rlc.bin") == 0);
  CHECK(strcmp(turks.firmware_name(FirmwareImage::Rlc), "radeon/BTC_rlc.bin") == 0);
  CHECK(strcmp(turks.firmware_name(FirmwareImage::Mc), "radeon/TURKS_mc.bin") == 0);
  CHECK(palm.firmware_name(FirmwareImage::Mc) == nullptr && palm.firmware_name(FirmwareImage::Smc) == nullptr);
  CHECK(aruba.firmware_name(FirmwareImage::Smc) == nullptr && cedar.firmware_name(FirmwareImage::Mc) == nullptr);
  CHECK(strcmp(aruba.firmware_name(FirmwareImage::Me), "radeon/ARUBA_me.bin") == 0);
  CHECK(cedar.firmware_size(FirmwareImage::Pfp) == 1120 && cedar.firmware_size(FirmwareImage::Me) == 1376);
  CHECK(cedar.firmware_size(FirmwareImage::Rlc) == 768 && turks.firmware_size(FirmwareImage::Rlc) == 768);
  CHECK(cayman.firmware_size(FirmwareImage::Pfp) == 2176 && aruba.firmware_size(FirmwareImage::Me) == 2176);
  CHECK(cayman.firmware_size(FirmwareImage::Rlc) == 1024 && aruba.firmware_size(FirmwareImage::Rlc) == 1536);
  CHECK(turks.firmware_size(FirmwareImage::Mc) == 6024 && cayman.firmware_size(FirmwareImage::Mc) == 6037);
  CHECK(cedar.firmware_size(FirmwareImage::Smc) == 0x5D50 && hemlock.firmware_size(FirmwareImage::Smc) == 0x61F7);
  CHECK(cayman.firmware_size(FirmwareImage::Smc) == 0x79EC && palm.firmware_size(FirmwareImage::Smc) == 0);
  CHECK(cayman.smc_sram_bytes() == 0xC000 && turks.smc_sram_bytes() == 0x8000);
  CHECK(cedar.smc_vectors().size() == 10 && cedar.smc_vectors()[6] == 0x0b05118b);
  CHECK(cayman.smc_vectors()[9] == 0x08720872 && turks.smc_vectors()[0] == 0x0c140c14);
  CHECK(palm.smc_vectors().empty() && aruba.smc_vectors().empty());
  // Every chip with an SMC file has its vectors, and the SMC image fits its SRAM after the load address.
  for (const tables::DeviceRow& row : tables::kDevices) {
    const AmdEvergreenChip c = chip(row.device);
    CHECK((c.firmware_name(FirmwareImage::Smc) != nullptr) == !c.smc_vectors().empty());
    CHECK(c.firmware_size(FirmwareImage::Smc) <= c.smc_sram_bytes() - 0x100);
    CHECK((c.firmware_name(FirmwareImage::Mc) != nullptr) == c.has_mc_firmware());
  }
}

void uvd() {
  CHECK(chip(0x68E8).uvd_chip_id() == 0x0100000B && chip(0x6898).uvd_chip_id() == 0x01000008);
  CHECK(chip(0x689C).uvd_chip_id() == 0x01000008 && chip(0x9802).uvd_chip_id() == 0x0100000E);
  CHECK(chip(0x9642).uvd_chip_id() == 0x0100000C && chip(0x6718).uvd_chip_id() == 0x0100000F);
  CHECK(chip(0x9900).uvd_chip_id() == 0x01000017 && chip(0x6779).uvd_chip_id() == 0x01000012);
}

}  // namespace

int main() {
  device_table();
  identification();
  predicates();
  configuration();
  golden();
  firmware();
  uvd();
  if (g_failed) {
    printf("AmdEvergreenChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenChipTest: all passed\n");
  return 0;
}
