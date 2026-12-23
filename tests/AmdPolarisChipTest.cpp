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

// Host test of the GFX8 chip facts (docs/Hardware/AMD/VolcanicIslandsPolaris.md sections 1, 4, 7.2, 7.4.2, 9.1, 9.7, 11.6, 17) and of
// the generated tables (registers, interrupt sources, doorbells, CP structures, PCI IDs, golden, tile and clear-state tables). The
// expected values are taken from the document's text, not from the code's tables.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

using namespace hardware::amd_polaris;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t device, uint8_t revision = 0) {
  Identity id;
  if (!identify(kAmdVendorId, device, revision, 0, 0, &id)) return Chip::Count;
  return id.chip;
}

void test_identify() {
  // 1.2, one ID of every row and the first and last of each.
  CHECK(chip_of(0x6900) == Chip::Topaz);
  CHECK(chip_of(0x6907) == Chip::Topaz);
  CHECK(chip_of(0x6920) == Chip::Tonga);
  CHECK(chip_of(0x693B) == Chip::Tonga);
  CHECK(chip_of(0x7300) == Chip::Fiji);
  CHECK(chip_of(0x730F) == Chip::Fiji);
  CHECK(chip_of(0x9870) == Chip::Carrizo);
  CHECK(chip_of(0x9877) == Chip::Carrizo);
  CHECK(chip_of(0x98E4) == Chip::Stoney);
  CHECK(chip_of(0x67C0) == Chip::Polaris10);
  CHECK(chip_of(0x67DF) == Chip::Polaris10);
  CHECK(chip_of(0x6FDF) == Chip::Polaris10);
  CHECK(chip_of(0x67E0) == Chip::Polaris11);
  CHECK(chip_of(0x67EF) == Chip::Polaris11);
  CHECK(chip_of(0x6980) == Chip::Polaris12);
  CHECK(chip_of(0x699F) == Chip::Polaris12);
  CHECK(chip_of(0x694C) == Chip::VegaM);
  CHECK(chip_of(0x694F) == Chip::VegaM);
  // The 67FF override: E3, E7, F3, F7 are Polaris 10; other revisions stay Polaris 11.
  CHECK(chip_of(0x67FF, 0xE3) == Chip::Polaris10);
  CHECK(chip_of(0x67FF, 0xE7) == Chip::Polaris10);
  CHECK(chip_of(0x67FF, 0xF3) == Chip::Polaris10);
  CHECK(chip_of(0x67FF, 0xF7) == Chip::Polaris10);
  CHECK(chip_of(0x67FF, 0xCF) == Chip::Polaris11);
  CHECK(chip_of(0x67FF, 0xE4) == Chip::Polaris11);
  // The override only applies to 67FF.
  CHECK(chip_of(0x67EF, 0xE3) == Chip::Polaris11);
  // Failure paths: another vendor, IDs of other families, a neighbour of a listed ID.
  Identity id;
  CHECK(!identify(0x10DE, 0x67DF, 0, 0, 0, &id));
  CHECK(!identify(kAmdVendorId, 0x6798, 0, 0, 0, &id));   // Tahiti
  CHECK(!identify(kAmdVendorId, 0x687F, 0, 0, 0, &id));   // Vega 10
  CHECK(!identify(kAmdVendorId, 0x6908, 0, 0, 0, &id));
  CHECK(!identify(kAmdVendorId, 0x0000, 0, 0, 0, &id));
  CHECK(identify(kAmdVendorId, 0x67DF, 0xC7, 0x106B, 0x0123, &id));
  CHECK_EQ(id.device, 0x67DF);
  CHECK_EQ(id.revision, 0xC7);
  CHECK_EQ(id.subsystem_vendor, 0x106B);
  CHECK_EQ(id.subsystem_device, 0x0123);
  // Every table entry identifies as itself, and no device appears twice.
  CHECK_EQ(tables::kPciIdCount, 58);
  uint32_t per_chip[kChipCount] = {};
  for (uint32_t i = 0; i < tables::kPciIdCount; ++i) {
    const tables::PciId& entry = tables::kPciIds[i];
    for (uint32_t j = i + 1; j < tables::kPciIdCount; ++j) CHECK(tables::kPciIds[j].device != entry.device);
    if (entry.device != 0x67FF) CHECK(chip_of(entry.device) == entry.chip);
    ++per_chip[static_cast<uint32_t>(entry.chip)];
  }
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Topaz)], 5);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Tonga)], 10);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Fiji)], 2);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Carrizo)], 5);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Stoney)], 1);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Polaris10)], 14);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Polaris11)], 9);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::Polaris12)], 9);
  CHECK_EQ(per_chip[static_cast<uint32_t>(Chip::VegaM)], 3);
}

void test_block_versions() {
  const ChipInfo& topaz = chip_info(Chip::Topaz);
  CHECK_EQ(topaz.gmc.major, 7);
  CHECK_EQ(topaz.gmc.minor, 4);
  CHECK_EQ(topaz.sdma.major, 2);
  CHECK_EQ(topaz.sdma.minor, 4);
  CHECK(!topaz.uvd.present() && !topaz.vce.present());
  CHECK(topaz.display == DisplayVersion::None);
  CHECK(topaz.ih == IhKind::Iceland);
  CHECK_EQ(topaz.mec_count, 1);
  const ChipInfo& fiji = chip_info(Chip::Fiji);
  CHECK_EQ(fiji.gmc.minor, 5);
  CHECK(fiji.display == DisplayVersion::Dce10_0);
  CHECK(!fiji.mc_firmware);
  const ChipInfo& stoney = chip_info(Chip::Stoney);
  CHECK_EQ(stoney.gfx.minor, 1);
  CHECK_EQ(stoney.sdma_engines, 1);
  CHECK_EQ(stoney.mec_count, 1);
  CHECK(!stoney.mec2_image);
  CHECK(stoney.apu);
  CHECK_EQ(stoney.smu, 8);
  CHECK(stoney.ih == IhKind::Carrizo);
  CHECK_EQ(stoney.uvd.major, 6);
  CHECK_EQ(stoney.uvd.minor, 2);
  CHECK_EQ(chip_info(Chip::Carrizo).vce.minor, 1);
  CHECK(chip_info(Chip::Carrizo).display == DisplayVersion::Dce11_0);
  for (const Chip c : {Chip::Polaris10, Chip::Polaris11, Chip::Polaris12}) {
    const ChipInfo& info = chip_info(c);
    CHECK(info.display == DisplayVersion::Dce11_2);
    CHECK(info.mc_firmware);
    CHECK(info.polaris_names);
    CHECK(info.config_from_bios);
    CHECK_EQ(info.sdma.minor, 1);
    CHECK_EQ(info.uvd.minor, 3);
    CHECK(is_polaris(c));
  }
  CHECK(chip_info(Chip::VegaM).display == DisplayVersion::Dce11_22);
  CHECK(!chip_info(Chip::VegaM).mc_firmware);
  CHECK(!chip_info(Chip::VegaM).polaris_names);
  CHECK(!is_polaris(Chip::VegaM));
  CHECK(chip_info(Chip::Tonga).mc_firmware);
  // 17: family numbers.
  CHECK_EQ(family(chip_info(Chip::Carrizo)), 135);
  CHECK_EQ(family(chip_info(Chip::Stoney)), 135);
  CHECK_EQ(family(chip_info(Chip::Polaris10)), 130);
  CHECK_EQ(family(chip_info(Chip::Topaz)), 130);
  // 1.1: Mesa family order Tonga < Iceland < Carrizo < Fiji < Stoney < Polaris10 < Polaris11 < Polaris12 < VegaM.
  const Chip order[] = {Chip::Tonga, Chip::Topaz, Chip::Carrizo, Chip::Fiji, Chip::Stoney, Chip::Polaris10, Chip::Polaris11,
                        Chip::Polaris12, Chip::VegaM};
  for (uint32_t i = 0; i < 9; ++i) CHECK_EQ(chip_info(order[i]).family_order, i);
  // The firmware prefixes of 8.1.
  CHECK(strcmp(chip_info(Chip::Topaz).firmware_prefix, "topaz") == 0);
  CHECK(strcmp(chip_info(Chip::VegaM).firmware_prefix, "vegam") == 0);
  CHECK(strcmp(chip_info(Chip::Polaris12).firmware_prefix, "polaris12") == 0);
  CHECK(chip_info(Chip::Polaris11).fw_chip == hardware::amd_fw::Chip::Polaris11);
  CHECK(chip_info(Chip::Stoney).fw_chip == hardware::amd_fw::Chip::Stoney);
  // Out-of-range chip: the first row, not a read past the table.
  CHECK(&chip_info(Chip::Count) == &chip_info(Chip::Topaz));
  CHECK(strcmp(long_name(Chip::Count), "GFX8") == 0);
}

void test_revisions() {
  // STRAP_BIF_ATI_REV_ID is bits 31:28 of PCIE_EFUSE4.
  CHECK_EQ(silicon_revision_discrete(0x10000000), 1);
  CHECK_EQ(silicon_revision_discrete(0x0FFFFFFF), 0);
  CHECK_EQ(silicon_revision_discrete(0xF0000000), 15);
  CHECK_EQ(silicon_revision_apu(0x00001E00), 15);
  CHECK_EQ(silicon_revision_apu(0x00000200), 1);
  CHECK_EQ(silicon_revision_apu(0xFFFFE1FF), 0);
  CHECK_EQ(external_revision(Chip::Topaz, 7), 0x01);
  CHECK_EQ(external_revision(Chip::Carrizo, 2), 0x03);
  CHECK_EQ(external_revision(Chip::Tonga, 0), 0x14);
  CHECK_EQ(external_revision(Chip::Fiji, 1), 0x3D);
  CHECK_EQ(external_revision(Chip::Polaris10, 0), 0x50);
  CHECK_EQ(external_revision(Chip::Polaris11, 0), 0x5A);
  CHECK_EQ(external_revision(Chip::Stoney, 0), 0x61);
  CHECK_EQ(external_revision(Chip::Polaris12, 0), 0x64);
  CHECK_EQ(external_revision(Chip::VegaM, 0), 0x6E);
}

Variants variants_of(uint16_t device, uint8_t revision, uint32_t external) {
  Identity id;
  if (!identify(kAmdVendorId, device, revision, 0, 0, &id)) return Variants{};
  return variants(id, external);
}

void test_variants() {
  CHECK(variants_of(0x9874, 0xC8, 0).bristol_ridge);
  CHECK(variants_of(0x9874, 0xCE, 0).bristol_ridge);
  CHECK(variants_of(0x9874, 0xE1, 0).bristol_ridge);
  CHECK(variants_of(0x9874, 0xE6, 0).bristol_ridge);
  CHECK(!variants_of(0x9874, 0xC7, 0).bristol_ridge);
  CHECK(!variants_of(0x9874, 0xCF, 0).bristol_ridge);
  CHECK(!variants_of(0x9874, 0xE7, 0).bristol_ridge);
  CHECK(!variants_of(0x98E4, 0xC8, 0).bristol_ridge);   // Stoney is not Bristol Ridge
  for (const uint8_t r : {0xE3, 0xE4, 0xE5, 0xE7, 0xEF}) CHECK(variants_of(0x67DF, r, 0x50).p20);
  for (const uint8_t r : {0xE7, 0xEF, 0xFF}) CHECK(variants_of(0x6FDF, r, 0x50).p20);
  CHECK(!variants_of(0x67DF, 0xC7, 0x50).p20);
  CHECK(!variants_of(0x6FDF, 0xE3, 0x50).p20);
  CHECK(variants_of(0x67DF, 0xE1, 0x50).p30);
  CHECK(variants_of(0x67DF, 0xF7, 0x50).p30);
  CHECK(!variants_of(0x67DF, 0xE3, 0x50).p30);
  CHECK(variants_of(0x67EF, 0xE0, 0x5A).p21);
  CHECK(variants_of(0x67EF, 0xE5, 0x5A).p21);
  CHECK(variants_of(0x67FF, 0xCF, 0x5A).p21);
  CHECK(variants_of(0x67FF, 0xEF, 0x5A).p21);
  CHECK(variants_of(0x67FF, 0xFF, 0x5A).p21);
  CHECK(!variants_of(0x67EF, 0xE2, 0x5A).p21);
  CHECK(variants_of(0x67EF, 0xE2, 0x5A).p31);
  CHECK(!variants_of(0x67EF, 0xE0, 0x5A).p31);
  for (const uint8_t r : {0xC0, 0xC1, 0xC3, 0xC7}) CHECK(variants_of(0x6987, r, 0x64).p23);
  for (const uint8_t r : {0x00, 0x01, 0x10}) CHECK(variants_of(0x6981, r, 0x64).p23);
  CHECK(!variants_of(0x6987, 0xC2, 0x64).p23);
  CHECK(!variants_of(0x6981, 0xC0, 0x64).p23);
  // P22: Polaris with external revision >= 0x6E; never Fiji or VegaM.
  CHECK(variants_of(0x67DF, 0, 0x6E).p22);
  CHECK(variants_of(0x699F, 0, 0x70).p22);
  CHECK(!variants_of(0x67DF, 0, 0x6D).p22);
  CHECK(!variants_of(0x694C, 0, 0x6E).p22);
}

void test_config() {
  GfxConfig config;
  CHECK(gfx_config(chip_info(Chip::Topaz), nullptr, &config));
  CHECK_EQ(config.shader_engines, 1);
  CHECK_EQ(config.cu_per_sh, 6);
  CHECK_EQ(config.gb_addr_config_base, 0x22010001);
  CHECK_EQ(config.gprs, 256);
  CHECK_EQ(config.hw_contexts, 8);
  CHECK_EQ(config.sc_earlyz_tile_fifo, 0x130);
  CHECK(gfx_config(chip_info(Chip::Fiji), nullptr, &config));
  CHECK_EQ(config.shader_engines, 4);
  CHECK_EQ(config.backends_per_se, 4);
  CHECK_EQ(config.tile_pipes, 16);
  CHECK_EQ(config.cu_per_sh, 16);
  CHECK_EQ(config.texture_channel_caches, 16);
  CHECK(has_two_shader_engines(config));
  CHECK(gfx_config(chip_info(Chip::Stoney), nullptr, &config));
  CHECK_EQ(config.backends_per_se, 1);
  CHECK_EQ(config.cu_per_sh, 3);
  CHECK_EQ(config.gs_threads, 16);
  CHECK(!has_two_shader_engines(config));
  CHECK(gfx_config(chip_info(Chip::Tonga), nullptr, &config));
  CHECK_EQ(config.tile_pipes, 8);
  CHECK(gfx_config(chip_info(Chip::Carrizo), nullptr, &config));
  CHECK_EQ(config.cu_per_sh, 8);
  // Polaris needs the BIOS counts: refused without them or with a zero count.
  CHECK(!gfx_config(chip_info(Chip::Polaris10), nullptr, &config));
  BiosGfxCounts bios{4, 1, 2, 8, 9, 8};
  CHECK(gfx_config(chip_info(Chip::Polaris10), &bios, &config));
  CHECK_EQ(config.shader_engines, 4);
  CHECK_EQ(config.cu_per_sh, 9);
  CHECK_EQ(config.gb_addr_config_base, 0x22011003);
  CHECK(gfx_config(chip_info(Chip::Polaris11), &bios, &config));
  CHECK_EQ(config.gb_addr_config_base, 0x22011002);
  CHECK_EQ(chip_info(Chip::Polaris12).gb_addr_config_base, 0x22011002);
  CHECK_EQ(chip_info(Chip::VegaM).gb_addr_config_base, 0x22011003);
  BiosGfxCounts zero = bios;
  zero.tile_pipes = 0;
  CHECK(!gfx_config(chip_info(Chip::VegaM), &zero, &config));
  CHECK_EQ(config.cu_per_sh, 9);   // unchanged on failure
  // 11.6 and 16.3.
  CHECK_EQ(chip_info(Chip::Tonga).waves_per_simd, 10);
  CHECK_EQ(chip_info(Chip::Polaris11).waves_per_simd, 8);
  CHECK_EQ(chip_info(Chip::VegaM).waves_per_simd, 8);
  CHECK_EQ(chip_info(Chip::Stoney).lds_banks, 16);
  CHECK_EQ(chip_info(Chip::Fiji).lds_banks, 32);
  CHECK(chip_info(Chip::Stoney).rb_plus && chip_info(Chip::Stoney).etc2);
  CHECK(!chip_info(Chip::Polaris10).rb_plus && !chip_info(Chip::Carrizo).etc2);
  CHECK(!chip_info(Chip::Carrizo).sparse && !chip_info(Chip::Stoney).sparse && chip_info(Chip::Fiji).sparse);
  CHECK(!chip_info(Chip::Tonga).tc_compatible_htile && !chip_info(Chip::Topaz).tc_compatible_htile);
  CHECK(chip_info(Chip::Polaris12).tc_compatible_htile);
  CHECK(chip_info(Chip::Tonga).fixed_96_sgprs && chip_info(Chip::Topaz).fixed_96_sgprs && !chip_info(Chip::Fiji).fixed_96_sgprs);
  CHECK(chip_info(Chip::Fiji).streamout_vgt_hang_bug && !chip_info(Chip::Polaris10).streamout_vgt_hang_bug);
  CHECK(!chip_info(Chip::Stoney).unpacked_d16 && chip_info(Chip::Carrizo).unpacked_d16);
  CHECK(chip_info(Chip::Stoney).slow_unaligned_cp_dma && !chip_info(Chip::Fiji).slow_unaligned_cp_dma);
  CHECK_EQ(chip_info(Chip::Carrizo).offchip_wg_per_se_limit, 63);
  CHECK_EQ(chip_info(Chip::Polaris10).offchip_wg_per_se_limit, 127);
  CHECK_EQ(chip_info(Chip::Tonga).l2_per_channel_kib, 64);
  CHECK_EQ(chip_info(Chip::Polaris11).l2_per_channel_kib, 256);
  CHECK_EQ(chip_info(Chip::Polaris12).l2_per_channel_kib, 128);
  // 9.1 GART sizes, 9.7 pipe facts.
  CHECK_EQ(chip_info(Chip::Tonga).gart_mib, 1024);
  CHECK_EQ(chip_info(Chip::Stoney).gart_mib, 1024);
  CHECK_EQ(chip_info(Chip::Polaris10).gart_mib, 256);
  CHECK_EQ(chip_info(Chip::Topaz).gart_mib, 256);
  CHECK(chip_info(Chip::Polaris11).pipe_config == PipeConfig::P4_16x16);
  CHECK(chip_info(Chip::Fiji).pipe_config == PipeConfig::P16_32x32_16x16);
  CHECK_EQ(chip_info(Chip::VegaM).fallback_pipes, 16);
  CHECK_EQ(chip_info(Chip::Polaris10).fallback_pipes, 8);
}

void test_memory() {
  CHECK_EQ(vram_bytes(8192), uint64_t{8192} << 20);
  CHECK_EQ(vram_bytes(0xDEAD1000), uint64_t{0x1000} << 20);   // garbage in the upper half
  CHECK_EQ(vram_bytes(0x00010000), uint64_t{0x10000} << 20);   // low half zero: whole value kept
  CHECK(!config_memsize_valid(0xFFFFFFFF));
  CHECK(config_memsize_valid(4096));
  CHECK_EQ(vram_type_register(Chip::Fiji), 0xA71);
  CHECK_EQ(vram_type_register(Chip::VegaM), 0xA71);
  CHECK_EQ(vram_type_register(Chip::Polaris10), reg::kMcSeqMisc0);
  CHECK(vram_type(chip_info(Chip::Polaris10), 0x50000000) == VramType::Gddr5);
  CHECK(vram_type(chip_info(Chip::Fiji), 0x60000000) == VramType::Hbm);
  CHECK(vram_type(chip_info(Chip::Topaz), 0xB0000000) == VramType::Ddr3);
  CHECK(vram_type(chip_info(Chip::Tonga), 0x70000000) == VramType::Unknown);
  CHECK(vram_type(chip_info(Chip::Tonga), 0xF0000000) == VramType::Unknown);
  CHECK(vram_type(chip_info(Chip::Carrizo), 0x50000000) == VramType::Unknown);   // APU
  CHECK(strcmp(vram_type_name(VramType::Gddr5), "GDDR5") == 0);
  const uint32_t channels[9] = {1, 2, 4, 8, 3, 6, 10, 12, 16};
  for (uint32_t i = 0; i < 9; ++i) CHECK_EQ(channel_count(i), channels[i]);
  CHECK_EQ(channel_count(9), 0);
  CHECK_EQ(channel_count(15), 0);
  CHECK_EQ(vram_width_bits(1u << 8, 3u << 12), 512);   // 8 channels of 64 bits
  CHECK_EQ(vram_width_bits(0, 3u << 12), 256);
  CHECK_EQ(vram_width_bits(1u << 8, 9u << 12), 0);
  // Row size: 4 * 2^(8 + cols) / 1024 KiB clamped to 4.
  CHECK_EQ(row_size_kib_discrete(0u << 6), 1);
  CHECK_EQ(row_size_kib_discrete(1u << 6), 2);
  CHECK_EQ(row_size_kib_discrete(2u << 6), 4);
  CHECK_EQ(row_size_kib_discrete(3u << 6), 4);
  // APU: present 11 anywhere means 2 KiB; absent values (0, 3, 4, > 12) ignored.
  CHECK_EQ(row_size_kib_apu(0x00, 0x00), 1);
  CHECK_EQ(row_size_kib_apu(0xB0, 0x00), 2);
  CHECK_EQ(row_size_kib_apu(0x00, 0x0B), 2);
  CHECK_EQ(row_size_kib_apu(0x55, 0x55), 1);
  CHECK_EQ(row_size_kib_apu(0xDD, 0x34), 1);
  CHECK_EQ(gb_addr_config(0x22011003, 1), 0x02011003);
  CHECK_EQ(gb_addr_config(0x22011003, 2), 0x12011003);
  CHECK_EQ(gb_addr_config(0x22011003, 4), 0x22011003);
  CHECK_EQ(gb_addr_config(0x02010001, 4), 0x22010001);
  const FbRange range = fb_range(0x00FF00F4);
  CHECK_EQ(range.base, uint64_t{0xF4} << 24);
  CHECK_EQ(range.top, (uint64_t{0xFF} << 24) | 0xFFFFFF);
  CHECK_EQ(apu_carveout_address(0x100), uint64_t{0x100} << 22);
}

void test_bus() {
  CHECK_EQ(kRegisterBar, 5);
  CHECK_EQ(kDoorbellBar, 2);
  CHECK_EQ(kFramebufferBar, 0);
  CHECK_EQ(doorbell_offset(reg::kDoorbellIh), 0x1E8 * 4);
  CHECK_EQ(reference_clock(chip_info(Chip::Stoney), 2500, 0, 0), 10000);
  CHECK_EQ(reference_clock(chip_info(Chip::Carrizo), 2500, 0xFFFFFFFF, 0xFFFFFFFF), 2500);
  CHECK_EQ(reference_clock(chip_info(Chip::Polaris10), 2700, 0, 1u << 8), 1000);
  CHECK_EQ(reference_clock(chip_info(Chip::Polaris10), 2700, 1u << 1, 0), 675);
  CHECK_EQ(reference_clock(chip_info(Chip::Polaris10), 2700, 0, 0), 2700);
}

void test_generated() {
  // KernelRegisters companion: a few registers named in the main document's text.
  CHECK_EQ(reg::kGrbmGfxIndex, 0xC200);
  CHECK_EQ(reg::kSrbmGfxCntl, 0x391);
  CHECK_EQ(reg::kSqIndIndex, 0x2378);
  CHECK_EQ(reg::kSqIndData, 0x2379);
  CHECK_EQ(reg::kMp0pubIndIndex, 0x180);
  CHECK_EQ(reg::kMp0pubIndData, 0x181);
  CHECK_EQ(reg::kRlcSafeMode_Cmd.mask(), 1);
  CHECK_EQ(reg::kRlcSafeMode_Message.mask(), 0x1E);
  CHECK_EQ(reg::kGbAddrConfig_RowSize.mask(), 0x30000000);
  CHECK_EQ(reg::kPcieEfuse4_StrapBifAtiRevId.mask(), 0xF0000000);
  CHECK_EQ(reg::mm(reg::kGrbmGfxIndex), 0xC200 * 4);
  CHECK_EQ(reg::kDoorbellKiq, 0x000);
  CHECK_EQ(reg::kDoorbellGfxRing0, 0x020);
  CHECK_EQ(reg::kDoorbellSdmaEngine0, 0x1E0);
  // Golden tables: entry counts and spot values from the GoldenRegisters companion.
  CHECK(tables::kTilePolaris10.tile_written != 0);
  CHECK_EQ(tables::kClearStateValueCount, 885);
  uint32_t total = 0;
  for (const tables::ClearStateExtent& extent : tables::kClearStateExtents) {
    CHECK(extent.offset == total);
    total += extent.count;
  }
  CHECK_EQ(total, tables::kClearStateValueCount);
}

}  // namespace

int main() {
  test_identify();
  test_block_versions();
  test_revisions();
  test_variants();
  test_config();
  test_memory();
  test_bus();
  test_generated();
  if (g_failed) {
    printf("AmdPolarisChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisChipTest: all passed\n");
  return 0;
}
