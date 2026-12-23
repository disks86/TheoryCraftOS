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

// Host test of the GFX9 per-chip facts (docs/Hardware/AMD/Vega.md 1.1-1.3, 4.2, 4.3, 5.3, 6.5, 8.1, 8.3, 9.1, 9.3, 10.12, 11.8, 11.9,
// 15.1, 15.2, 15.5, 15.6): every device ID, the Raven/Picasso/Raven2 split, external revisions, GB_ADDR_CONFIG values and decode,
// doorbell layouts, firmware names, version gates and the reset method, each checked against the values the document gives.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

using namespace hardware::amd_gfx9;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

Identity id(uint16_t device, uint8_t rev_id = 0, uint8_t pci_revision = 0) {
  Identity out;
  CHECK(identify(kAmdVendorId, device, rev_id, pci_revision, &out));
  return out;
}

bool name_is(const Identity& identity, Firmware firmware, const char* expected, FirmwareOptions options = {}) {
  const Optional<FirmwareName> name = firmware_name(identity, firmware, options);
  if (!expected) return !name.has_value();
  if (!name.has_value()) {
    printf("  no firmware name, expected %s\n", expected);
    return false;
  }
  if (strcmp(name->c_str(), expected) != 0) {
    printf("  firmware name %s, expected %s\n", name->c_str(), expected);
    return false;
  }
  return true;
}

void test_identification() {
  struct Row {
    uint16_t device;
    Chip chip;
  };
  const Row rows[] = {
      {0x6860, Chip::kVega10}, {0x6864, Chip::kVega10}, {0x6867, Chip::kVega10}, {0x686F, Chip::kVega10}, {0x687F, Chip::kVega10},
      {0x69A0, Chip::kVega12}, {0x69A3, Chip::kVega12}, {0x69AF, Chip::kVega12}, {0x66A0, Chip::kVega20}, {0x66A4, Chip::kVega20},
      {0x66A7, Chip::kVega20}, {0x66AF, Chip::kVega20}, {0x15DD, Chip::kRaven},  {0x15D8, Chip::kPicasso}, {0x1636, Chip::kRenoir},
      {0x164C, Chip::kRenoir}, {0x1638, Chip::kGreenSardine}, {0x15E7, Chip::kGreenSardine}, {0x7388, Chip::kArcturus},
      {0x738C, Chip::kArcturus}, {0x738E, Chip::kArcturus}, {0x7390, Chip::kArcturus}, {0x7408, Chip::kAldebaran},
      {0x740C, Chip::kAldebaran}, {0x740F, Chip::kAldebaran}, {0x7410, Chip::kAldebaran},
  };
  for (const Row& row : rows) CHECK(id(row.device).chip == row.chip);
  CHECK_EQ(pci_device_ids().size(), 41);
  for (uint32_t i = 1; i < pci_device_ids().size(); ++i) CHECK(pci_device_ids()[i - 1] < pci_device_ids()[i]);
  // IDs inside the ranges that 1.1 leaves out, and another vendor.
  Identity out;
  CHECK(!identify(kAmdVendorId, 0x6865, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0x6866, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0x66A5, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0x69A4, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0x7389, 0, 0, &out));
  CHECK(!identify(0x10DE, 0x6860, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0x0000, 0, 0, &out));
  CHECK(!identify(kAmdVendorId, 0xFFFF, 0, 0, &out));
  // Raven2 wins over Raven and Picasso from revision 8.
  CHECK(id(0x15DD, 7).chip == Chip::kRaven);
  CHECK(id(0x15DD, 8).chip == Chip::kRaven2);
  CHECK(id(0x15D8, 7).chip == Chip::kPicasso);
  CHECK(id(0x15D8, 8).chip == Chip::kRaven2);
  CHECK(id(0x15D8, 15).chip == Chip::kRaven2);
  CHECK_EQ(rev_id_from_strap(0x0B001234), 0xB);
  CHECK_EQ(strap0_index(Chip::kVega10), 0x0F);
  CHECK_EQ(strap0_index(Chip::kVega20), 0x11);
  CHECK_EQ(strap0_index(Chip::kAldebaran), 0x15);
  CHECK_EQ(strap0_index(Chip::kRenoir), 0x0F);
}

void test_revisions_and_ips() {
  CHECK_EQ(external_revision(Chip::kVega10, 5), 0x01);
  CHECK_EQ(external_revision(Chip::kVega12, 1), 0x15);
  CHECK_EQ(external_revision(Chip::kVega20, 2), 0x2A);
  CHECK_EQ(external_revision(Chip::kArcturus, 1), 0x33);
  CHECK_EQ(external_revision(Chip::kAldebaran, 1), 0x3D);
  CHECK_EQ(external_revision(Chip::kRaven, 0), 0x01);
  CHECK_EQ(external_revision(Chip::kRaven, 1), 0x21);
  CHECK_EQ(external_revision(Chip::kRaven, 2), 0x03);
  CHECK_EQ(external_revision(Chip::kPicasso, 1), 0x42);
  CHECK_EQ(external_revision(Chip::kRaven2, 8), 0x81);
  CHECK_EQ(external_revision(Chip::kRenoir, 0), 0x91);
  CHECK_EQ(external_revision(Chip::kGreenSardine, 0), 0xA1);
  CHECK_EQ(chip_info(Chip::kVega10).family, 141);
  CHECK_EQ(chip_info(Chip::kRaven2).family, 142);
  CHECK_EQ(chip_info(Chip::kRenoir).family, 0x8E);
  CHECK_EQ(chip_info(Chip::kAldebaran).family, 0x8D);
  CHECK_EQ(chip_info(Chip::kVega10).ip.gc, ip_version(9, 0, 1));
  CHECK_EQ(chip_info(Chip::kVega12).ip.gc, ip_version(9, 2, 1));
  CHECK_EQ(chip_info(Chip::kVega20).ip.gc, ip_version(9, 4, 0));
  CHECK_EQ(chip_info(Chip::kPicasso).ip.gc, ip_version(9, 1, 0));
  CHECK_EQ(chip_info(Chip::kRaven2).ip.gc, ip_version(9, 2, 2));
  CHECK_EQ(chip_info(Chip::kGreenSardine).ip.gc, ip_version(9, 3, 0));
  CHECK_EQ(chip_info(Chip::kArcturus).ip.gc, ip_version(9, 4, 1));
  CHECK_EQ(chip_info(Chip::kAldebaran).ip.gc, ip_version(9, 4, 2));
  CHECK_EQ(chip_info(Chip::kArcturus).ip.sdma_count, 8);
  CHECK_EQ(chip_info(Chip::kAldebaran).ip.sdma_count, 5);
  CHECK_EQ(chip_info(Chip::kRaven).ip.sdma_count, 1);
  CHECK_EQ(chip_info(Chip::kVega20).ip.umc_count, 8);
  CHECK_EQ(chip_info(Chip::kRaven2).ip.thm, ip_version(10, 1, 0));
  CHECK_EQ(chip_info(Chip::kRaven2).ip.smuio, ip_version(10, 0, 1));
  CHECK_EQ(chip_info(Chip::kArcturus).ip.mp0, ip_version(11, 0, 4));
  CHECK_EQ(chip_info(Chip::kArcturus).ip.mp1, ip_version(11, 0, 2));
  CHECK_EQ(chip_info(Chip::kRenoir).ip.nbio, ip_version(2, 5, 0));
  CHECK(!chip_info(Chip::kArcturus).graphics);
  CHECK(!chip_info(Chip::kAldebaran).graphics);
  CHECK(chip_info(Chip::kRaven).apu);
  CHECK_EQ(chip_info(Chip::kAldebaran).max_hive_nodes, 16);
  CHECK_EQ(chip_info(Chip::kArcturus).max_hive_nodes, 8);
  CHECK_EQ(chip_info(Chip::kVega20).max_hive_nodes, 4);
  CHECK(chip_info(Chip::kVega12).display == Display::kDce12);
  CHECK(chip_info(Chip::kVega20).display == Display::kDce12_1);
  CHECK(chip_info(Chip::kArcturus).display == Display::kNone);
  // A Chip value out of range falls back to the first row rather than reading past the table.
  CHECK(chip_info(static_cast<Chip>(200)).chip == Chip::kVega10);
}

void test_quirk_ids() {
  CHECK(picasso_am4(id(0x15D8, 0, 0xC8)));
  CHECK(picasso_am4(id(0x15D8, 0, 0xCF)));
  CHECK(picasso_am4(id(0x15D8, 0, 0xD8)));
  CHECK(picasso_am4(id(0x15D8, 0, 0xDF)));
  CHECK(!picasso_am4(id(0x15D8, 0, 0xC7)));
  CHECK(!picasso_am4(id(0x15D8, 0, 0xD0)));
  CHECK(!picasso_am4(id(0x15D8, 0, 0xE0)));
  CHECK(!picasso_am4(id(0x15DD, 0, 0xC8)));
  CHECK(vega10_acg(id(0x687F, 0, 0xC0)));
  CHECK(vega10_acg(id(0x687F, 0, 0xC1)));
  CHECK(vega10_acg(id(0x687F, 0, 0xC3)));
  CHECK(!vega10_acg(id(0x687F, 0, 0xC2)));
  CHECK(!vega10_acg(id(0x6860, 0, 0xC0)));
}

void test_gb_addr_config() {
  CHECK_EQ(gb_addr_config(Chip::kVega10, 0xDEADBEEF), 0x2A114042);
  CHECK_EQ(gb_addr_config(Chip::kVega12, 0), 0x24104041);
  CHECK_EQ(gb_addr_config(Chip::kRaven, 0), 0x24000042);
  CHECK_EQ(gb_addr_config(Chip::kPicasso, 0), 0x24000042);
  CHECK_EQ(gb_addr_config(Chip::kRaven2, 0), 0x26013041);
  // 9.4.x / 9.3.0 keep NUM_SHADER_ENGINES and NUM_RB_PER_SE from the register.
  CHECK_EQ(gb_addr_config(Chip::kVega20, 0xFFFFFFFF), 0x0C188800u | 0x22014042u);
  CHECK_EQ(gb_addr_config(Chip::kArcturus, 0x00180000), 0x22194042u);
  CHECK_EQ(gb_addr_config(Chip::kRenoir, 0), 0x22010042u);
  CHECK_EQ(kGbAddrConfigKeepMask | 0x0C180000u | 0x00008800u, 0xFFFFFFFFu);
  const GbAddrConfigFields vega10 = decode_gb_addr_config(0x2A114042);
  CHECK_EQ(vega10.pipes, 4);
  CHECK_EQ(vega10.pipe_interleave_bytes, 256);
  CHECK_EQ(vega10.max_compressed_frags, 2);
  CHECK_EQ(vega10.banks, 16);
  CHECK_EQ(vega10.shader_engine_tile_size, 1);
  CHECK_EQ(vega10.shader_engines, 4);
  CHECK_EQ(vega10.multi_gpu_tile_size, 2);
  CHECK_EQ(vega10.rbs_per_se, 4);
  CHECK_EQ(vega10.row_size, 2);
  const GbAddrConfigFields vega12 = decode_gb_addr_config(0x24104041);
  CHECK_EQ(vega12.pipes, 2);
  CHECK_EQ(vega12.banks, 16);
  CHECK_EQ(vega12.shader_engines, 4);
  CHECK_EQ(vega12.multi_gpu_tile_size, 0);
  CHECK_EQ(vega12.rbs_per_se, 2);
  const GbAddrConfigFields raven = decode_gb_addr_config(0x24000042);
  CHECK_EQ(raven.pipes, 4);
  CHECK_EQ(raven.banks, 1);
  CHECK_EQ(raven.shader_engine_tile_size, 0);
  CHECK_EQ(raven.shader_engines, 1);
  CHECK_EQ(raven.rbs_per_se, 2);
  const GbAddrConfigFields raven2 = decode_gb_addr_config(0x26013041);
  CHECK_EQ(raven2.pipes, 2);
  CHECK_EQ(raven2.banks, 8);
  CHECK_EQ(raven2.shader_engines, 1);
  CHECK_EQ(raven2.multi_gpu_tile_size, 2);
  CHECK_EQ(raven2.rbs_per_se, 2);
  const GbAddrConfigFields top = decode_gb_addr_config(0xC0000000);
  CHECK_EQ(top.num_lower_pipes, 1);
  CHECK_EQ(top.se_enable, 1);
}

void test_golden_order() {
  GoldenOrder o = golden_order(Chip::kVega10, GoldenStep::kGc, 0, false);
  CHECK_EQ(o.count, 3);
  CHECK(strcmp(o.tables[0], "gc_9_0") == 0 && strcmp(o.tables[1], "gc_9_0_vg10") == 0 && strcmp(o.tables[2], "gc_9_x_common") == 0);
  o = golden_order(Chip::kVega10, GoldenStep::kGc, 0, true);
  CHECK_EQ(o.count, 0);
  o = golden_order(Chip::kAldebaran, GoldenStep::kGc, 1, false);
  CHECK_EQ(o.count, 2);
  CHECK(strcmp(o.tables[1], "gc_9_4_2_alde_die_1") == 0);
  o = golden_order(Chip::kAldebaran, GoldenStep::kGc, 2, false);
  CHECK(strcmp(o.tables[1], "gc_9_4_2_alde_die_0") == 0);
  o = golden_order(Chip::kRenoir, GoldenStep::kGc, 0, false);
  CHECK(o.count == 1 && strcmp(o.tables[0], "gc_9_1_rn") == 0);
  o = golden_order(Chip::kRaven2, GoldenStep::kGc, 0, false);
  CHECK(o.count == 3 && strcmp(o.tables[1], "gc_9_1_rv2") == 0);
  o = golden_order(Chip::kVega20, GoldenStep::kSdma, 0, false);
  CHECK(o.count == 3 && strcmp(o.tables[0], "sdma0_4_2_init") == 0 && strcmp(o.tables[2], "sdma1_4_2") == 0);
  o = golden_order(Chip::kVega10, GoldenStep::kMmhubAthub, 0, false);
  CHECK(o.count == 2 && strcmp(o.tables[0], "mmhub_1_0_0") == 0);
  o = golden_order(Chip::kVega10, GoldenStep::kMmhubAthub, 0, true);
  CHECK_EQ(o.count, 0);
  o = golden_order(Chip::kPicasso, GoldenStep::kMmhubAthub, 0, false);
  CHECK(o.count == 1 && strcmp(o.tables[0], "athub_1_0_0") == 0);
  o = golden_order(Chip::kArcturus, GoldenStep::kMmhubAthub, 0, false);
  CHECK_EQ(o.count, 0);
}

void test_bases_and_doorbells() {
  const Bases v10 = bases(Chip::kVega10);
  CHECK_EQ(v10.gc[0], 0x2000);
  CHECK_EQ(v10.gc[1], 0xA000);
  CHECK_EQ(v10.sdma[1], 0x1460);
  CHECK_EQ(v10.mp1, 0x16000);
  CHECK_EQ(v10.nbio[2], 0x0D20);
  CHECK_EQ(bases(Chip::kVega20).sdma[1], 0x1860);
  const Bases arct = bases(Chip::kArcturus);
  CHECK_EQ(arct.sdma[2], 0x1E000);
  CHECK_EQ(arct.sdma[7], 0x1F400);
  CHECK_EQ(arct.mmhub[1], 0x1A000);
  const Bases alde = bases(Chip::kAldebaran);
  CHECK_EQ(alde.sdma[4], 0x1E800);
  CHECK_EQ(alde.sdma[5], 0);
  CHECK_EQ(bases(Chip::kRenoir).gc[2], 0x02402C00);
  uint64_t byte = 0;
  CHECK(register_byte(ArrayView<const uint32_t>(v10.gc, 3), 1, 0x2200, &byte));
  CHECK_EQ(byte, 4 * (0xA000 + 0x2200));
  CHECK(!register_byte(ArrayView<const uint32_t>(v10.gc, 3), 2, 0, &byte));   // no third GC segment on Vega 10
  CHECK(!register_byte(ArrayView<const uint32_t>(v10.gc, 3), 3, 0, &byte));   // beyond the table

  const DoorbellIndices d10 = doorbell_indices(Chip::kVega10);
  CHECK_EQ(d10.kiq, 0);
  CHECK_EQ(d10.mec_ring0, 3);
  CHECK_EQ(d10.gfx_ring0, 0x8B);
  CHECK_EQ(d10.sdma_engine[0], 0xF0);
  CHECK_EQ(d10.sdma_engine[1], 0xF2);
  CHECK_EQ(d10.sdma_high_priority[1], 0xF3);
  CHECK_EQ(d10.ih, 0xF4);
  CHECK_EQ(d10.max_assignment, 0xFF);
  CHECK_EQ(d10.sdma_range_size, 4);
  CHECK_EQ(doorbell_dword(d10.max_assignment), 0x1FE);
  CHECK_EQ(doorbell_bar_offset(0x8B), 0x458);
  const DoorbellIndices d20 = doorbell_indices(Chip::kArcturus);
  CHECK_EQ(d20.sdma_engine[0], 0x100);
  CHECK_EQ(d20.sdma_engine[7], 0x146);
  CHECK_EQ(d20.ih, 0x178);
  CHECK_EQ(d20.vce_ring0_1, 0x18C);
  CHECK_EQ(d20.max_assignment, 0x1F7);
  CHECK_EQ(d20.sdma_range_size, 20);
  CHECK_EQ(doorbell_indices(Chip::kRenoir).sdma_engine[0], 0xF0);
  // 10.12 page-queue doorbells.
  CHECK_EQ(sdma_page_doorbell_dword(Chip::kVega10, 0), (0xF0 << 1) + 0x400);
  CHECK_EQ(sdma_page_doorbell_dword(Chip::kRaven, 0), (0xF0 << 1) + 0x400);
  CHECK_EQ(sdma_page_doorbell_dword(Chip::kVega20, 1), (0x10A + 1) << 1);
  CHECK_EQ(sdma_page_doorbell_dword(Chip::kAldebaran, 4), (0x128 + 1) << 1);
  CHECK_EQ(sdma_page_doorbell_dword(Chip::kRaven, 1), 0);   // Raven has one engine
  CHECK_EQ(ih_doorbell_range_size(Chip::kVega10), 6);
  CHECK_EQ(ih_doorbell_range_size(Chip::kVega12), 6);
  CHECK_EQ(ih_doorbell_range_size(Chip::kRaven), 2);
  CHECK_EQ(ih_doorbell_range_size(Chip::kRenoir), 2);
  CHECK_EQ(ih_doorbell_range_size(Chip::kVega20), 8);
  CHECK_EQ(ih_doorbell_range_size(Chip::kAldebaran), 8);
}

void test_memory() {
  CHECK_EQ(gart_bytes(Chip::kRaven), 1ull << 30);
  CHECK_EQ(gart_bytes(Chip::kRenoir), 1ull << 30);
  CHECK_EQ(gart_bytes(Chip::kVega10), 512ull << 20);
  CHECK_EQ(dma_mask_bits(Chip::kAldebaran), 48);
  CHECK_EQ(dma_mask_bits(Chip::kArcturus), 44);
  CHECK_EQ(first_kfd_vmid(Chip::kArcturus), 3);
  CHECK_EQ(first_kfd_vmid(Chip::kAldebaran), 3);
  CHECK_EQ(first_kfd_vmid(Chip::kVega20), 8);
  VmGeometry g = vm_geometry(Chip::kRaven, 1);
  CHECK(g.vm_bytes == (1ull << 48) && g.levels == 4 && !g.translate_further);
  g = vm_geometry(Chip::kRaven2, 8);
  CHECK(g.vm_bytes == (1ull << 47) + (1ull << 39) && g.translate_further);
  CHECK(vm_geometry(Chip::kArcturus, 0).translate_further);
  CHECK(!vm_geometry(Chip::kVega10, 0).translate_further);
  CHECK_EQ(vm_geometry(Chip::kVega10, 0).block_bits, 9);
  const GdsInfo raven = gds_info(Chip::kRaven);
  CHECK(raven.gds_bytes == 4096 && raven.compute_max_wave_id == 0x15F && raven.gws_entries == 64 && raven.oa_counters == 16);
  CHECK_EQ(gds_info(Chip::kRaven2).compute_max_wave_id, 0x77);
  CHECK_EQ(gds_info(Chip::kVega12).compute_max_wave_id, 0x27F);
  CHECK_EQ(gds_info(Chip::kArcturus).compute_max_wave_id, 0xFFF);
  CHECK_EQ(gds_info(Chip::kAldebaran).gds_bytes, 0);
  CHECK_EQ(gds_info(Chip::kVega20).gds_bytes, 65536);
  CHECK(system_aperture_last_256k_bug(Chip::kRaven2));
  CHECK(system_aperture_last_256k_bug(Chip::kGreenSardine));
  CHECK(!system_aperture_last_256k_bug(Chip::kRaven));
  CHECK(!hdp_invalidate_needed(Chip::kAldebaran));
  CHECK(hdp_invalidate_needed(Chip::kArcturus));
  CHECK(mmhub_power_gating(Chip::kRaven));
  CHECK(!mmhub_power_gating(Chip::kPicasso));
}

void test_user_mode() {
  CHECK_EQ(user_mode_limits(Chip::kVega10).parameter_cache_lines, 2048);
  CHECK_EQ(user_mode_limits(Chip::kRaven2).parameter_cache_lines, 1024);
  CHECK_EQ(user_mode_limits(Chip::kVega12).tess_workgroups_per_se, 128);
  CHECK_EQ(user_mode_limits(Chip::kRaven).tess_workgroups_per_se, 127);
  CHECK_EQ(user_mode_limits(Chip::kRenoir).hiz_tile_fifo, 0x80);
  CHECK_EQ(user_mode_limits(Chip::kVega10).hiz_tile_fifo, 0x30);
  CHECK_EQ(user_mode_limits(Chip::kVega10).earlyz_tile_fifo, 0x4C0);
  CHECK_EQ(pbb_max_alloc_count(2048, 4), 128);
  CHECK_EQ(pbb_max_alloc_count(1024, 1), 128);
  CHECK_EQ(pbb_max_alloc_count(1024, 4), 64);
  CHECK_EQ(pbb_max_alloc_count(1024, 0), 0);
  const uint32_t v10 = user_mode_flags(Chip::kVega10);
  CHECK(v10 & kLsVgprInitBug);
  CHECK(v10 & kEtc2);
  CHECK(!(v10 & kRbPlus));
  CHECK(v10 & kSmemPartialOobBug);
  const uint32_t r2 = user_mode_flags(Chip::kRaven2);
  CHECK(!(r2 & kSmemPartialOobBug));
  CHECK(r2 & kDccConstantEncode);
  CHECK(r2 & kRbPlus);
  CHECK(!(r2 & kLsVgprInitBug));
  CHECK(user_mode_flags(Chip::kArcturus) & kFmaMix);
  CHECK(user_mode_flags(Chip::kAldebaran) & kSramEcc);
  CHECK(!(user_mode_flags(Chip::kRenoir) & kEtc2));
  CHECK(out_of_order_rasterization(2));
  CHECK(!out_of_order_rasterization(1));
}

void test_firmware() {
  CHECK(name_is(id(0x6860), Firmware::kPfp, "amdgpu/vega10_pfp.bin"));
  CHECK(name_is(id(0x6860), Firmware::kSdma1, "amdgpu/vega10_sdma1.bin"));
  CHECK(name_is(id(0x6860), Firmware::kCap, "amdgpu/vega10_cap.bin"));
  CHECK(name_is(id(0x6860), Firmware::kTa, nullptr));
  CHECK(name_is(id(0x6860), Firmware::kSmc, "amdgpu/vega10_smc.bin"));
  CHECK(name_is(id(0x687F, 0, 0xC1), Firmware::kSmc, "amdgpu/vega10_acg_smc.bin"));
  CHECK(name_is(id(0x6860), Firmware::kDmcu, nullptr));
  CHECK(name_is(id(0x6860), Firmware::kGpuInfo, "amdgpu/vega10_gpu_info.bin"));
  CHECK(name_is(id(0x66A0), Firmware::kGpuInfo, nullptr));
  CHECK(name_is(id(0x66A0), Firmware::kTa, "amdgpu/vega20_ta.bin"));
  CHECK(name_is(id(0x66A0), Firmware::kUvd, "amdgpu/vega20_uvd.bin"));
  CHECK(name_is(id(0x69A0), Firmware::kTa, nullptr));
  CHECK(name_is(id(0x69A0), Firmware::kCap, nullptr));
  CHECK(name_is(id(0x15DD), Firmware::kSos, nullptr));
  CHECK(name_is(id(0x15DD), Firmware::kAsd, "amdgpu/raven_asd.bin"));
  CHECK(name_is(id(0x15DD), Firmware::kSmc, nullptr));
  CHECK(name_is(id(0x15DD), Firmware::kVcn, "amdgpu/raven_vcn.bin"));
  CHECK(name_is(id(0x15DD), Firmware::kSdma1, nullptr));
  CHECK(name_is(id(0x15DD), Firmware::kRlc, "amdgpu/raven_rlc.bin"));
  FirmwareOptions kicker;
  kicker.smu_version = 0x41E2B;
  CHECK(name_is(id(0x15DD), Firmware::kRlc, "amdgpu/raven_kicker_rlc.bin", kicker));
  kicker.smu_version = 0x41E2A;
  CHECK(name_is(id(0x15DD), Firmware::kRlc, "amdgpu/raven_rlc.bin", kicker));
  CHECK(name_is(id(0x15D8, 0, 0xC9), Firmware::kRlc, "amdgpu/picasso_rlc_am4.bin"));
  CHECK(name_is(id(0x15D8, 0, 0xC1), Firmware::kRlc, "amdgpu/picasso_rlc.bin"));
  CHECK(name_is(id(0x15D8, 9), Firmware::kRlc, "amdgpu/raven2_rlc.bin"));
  CHECK(name_is(id(0x15D8), Firmware::kDmcu, "amdgpu/raven_dmcu.bin"));
  CHECK(name_is(id(0x15DD, 8), Firmware::kDmcu, "amdgpu/raven_dmcu.bin"));
  CHECK(name_is(id(0x15DD), Firmware::kDmcu, nullptr));
  CHECK(name_is(id(0x1636), Firmware::kMec2, nullptr));
  CHECK(name_is(id(0x1636), Firmware::kDmcub, "amdgpu/renoir_dmcub.bin"));
  CHECK(name_is(id(0x1638), Firmware::kSdma0, "amdgpu/green_sardine_sdma.bin"));
  CHECK(name_is(id(0x1638), Firmware::kDmcub, "amdgpu/green_sardine_dmcub.bin"));
  CHECK(name_is(id(0x7388), Firmware::kPfp, nullptr));
  CHECK(name_is(id(0x7388), Firmware::kMec, "amdgpu/arcturus_mec.bin"));
  CHECK(name_is(id(0x7388), Firmware::kMec2, nullptr));
  CHECK(name_is(id(0x7388), Firmware::kGpuInfo, "amdgpu/arcturus_gpu_info.bin"));
  CHECK(name_is(id(0x7408), Firmware::kAsd, nullptr));
  CHECK(name_is(id(0x7408), Firmware::kCap, "amdgpu/aldebaran_cap.bin"));
  FirmwareOptions vf;
  vf.virtual_function = true;
  CHECK(name_is(id(0x7408), Firmware::kMec, "amdgpu/aldebaran_sjt_mec.bin", vf));
  CHECK(name_is(id(0x7408), Firmware::kMec, "amdgpu/aldebaran_mec.bin"));
  CHECK(name_is(id(0x7408), Firmware::kVcn, "amdgpu/aldebaran_vcn.bin"));
  CHECK_EQ(cp_jump_table_count(Chip::kVega10), 5);
  CHECK_EQ(cp_jump_table_count(Chip::kRenoir), 4);
  CHECK_EQ(cp_table_bytes(Chip::kRaven), 2048 + 65536);
}

void test_version_gates() {
  CpVersions v;
  v.mec = 0x1A5;
  v.mec_feature = 46;
  v.pfp = 0xB7;
  v.pfp_feature = 46;
  CHECK(!cp_firmware_too_old(Chip::kVega10, v));
  v.pfp = 0xB6;
  CHECK(cp_firmware_too_old(Chip::kVega10, v));
  CHECK(!cp_firmware_too_old(Chip::kArcturus, v));
  CpVersions me;
  me.me = 0x9C;
  me.me_feature = 42;
  me.pfp = 0xB1;
  me.pfp_feature = 42;
  CHECK(me_write_wait_supported(Chip::kVega10, me));
  CHECK(me_write_wait_supported(Chip::kRaven2, me));
  CHECK(!me_write_wait_supported(Chip::kVega12, me));
  me.me_feature = 44;
  me.pfp = 0xB2;
  me.pfp_feature = 44;
  CHECK(me_write_wait_supported(Chip::kVega20, me));
  CHECK(me_write_wait_supported(Chip::kRenoir, CpVersions{}));
  CpVersions mec;
  mec.mec = 0x196;
  mec.mec_feature = 44;
  CHECK(mec_write_wait_supported(Chip::kVega12, mec));
  CHECK(!mec_write_wait_supported(Chip::kVega20, mec));
  CHECK(mec_write_wait_supported(Chip::kVega10, mec));
  mec.mec = 0x191;
  CHECK(!mec_write_wait_supported(Chip::kRaven, mec));
  CpVersions clean;
  clean.me = 167;
  clean.pfp = 196;
  clean.mec = 474;
  CHECK(cleaner_shader_supported(Chip::kVega10, clean));
  clean.pfp = 195;
  CHECK(!cleaner_shader_supported(Chip::kVega10, clean));
  CHECK(!cleaner_shader_supported(Chip::kArcturus, clean));
  CpVersions alde;
  alde.mec = 88;
  CHECK(cleaner_shader_supported(Chip::kAldebaran, alde));
  alde.mec = 87;
  CHECK(!cleaner_shader_supported(Chip::kAldebaran, alde));
  CpVersions door;
  door.me = 0xA5;
  door.me_feature = 52;
  CHECK(enlarged_mec_doorbell_range(Chip::kRenoir, door));
  CHECK(!enlarged_mec_doorbell_range(Chip::kRaven, door));
  CHECK(predication32_supported(door));
  door.me_feature = 51;
  CHECK(!enlarged_mec_doorbell_range(Chip::kGreenSardine, door));
  CHECK(!predication32_supported(door));
  CHECK(sdma_page_queue_supported(Chip::kVega10, 430, false));
  CHECK(!sdma_page_queue_supported(Chip::kVega10, 430, true));
  CHECK(!sdma_page_queue_supported(Chip::kVega10, 429, false));
  CHECK(sdma_page_queue_supported(Chip::kVega20, 123, false));
  CHECK(!sdma_page_queue_supported(Chip::kVega12, 9999, false));
  CHECK(sdma_context_switch_flag(Chip::kArcturus, 14));
  CHECK(!sdma_context_switch_flag(Chip::kArcturus, 13));
  CpVersions x;
  x.mec = 98;
  CHECK(aldebaran_xnack_chaining(Chip::kAldebaran, x));
  CHECK(!aldebaran_xnack_chaining(Chip::kArcturus, x));
}

void test_power_and_reset() {
  CHECK_EQ(timestamp_clock_10khz(Chip::kRaven, 10000), 2500);
  CHECK_EQ(timestamp_clock_10khz(Chip::kRenoir, 2700), 10000);
  CHECK_EQ(timestamp_clock_10khz(Chip::kVega10, 2700), 2700);
  CHECK(gfxoff_used(Chip::kRaven2));
  CHECK(gfxoff_used(Chip::kGreenSardine));
  CHECK(!gfxoff_used(Chip::kVega12));
  Identity board = id(0x15DD, 0, 0xC8);
  board.subsystem_vendor = 0x1002;
  board.subsystem_device = 0x15DD;
  CHECK(gfxoff_board_quirk(board));
  board.pci_revision = 0xC9;
  CHECK(!gfxoff_board_quirk(board));
  Identity lenovo = id(0x15D8, 0, 0x55);
  lenovo.subsystem_vendor = 0x17AA;
  lenovo.subsystem_device = 0x318F;
  CHECK(gfxoff_board_quirk(lenovo));
  Identity mac = id(0x69AF, 0, 0xC0);
  mac.subsystem_vendor = 0x106B;
  mac.subsystem_device = 0x019A;
  CHECK(gfxoff_board_quirk(mac));
  CpVersions rlc;
  rlc.rlc = 531;
  rlc.rlc_feature = 1;
  rlc.rlc_v2_1 = true;
  CHECK(gfxoff_rlc_ok(id(0x15DD), rlc, false));
  rlc.rlc = 530;
  CHECK(!gfxoff_rlc_ok(id(0x15DD), rlc, false));
  CHECK(gfxoff_rlc_ok(id(0x15DD), rlc, true));
  CHECK(gfxoff_rlc_ok(id(0x15D8), rlc, false));   // Picasso is not checked
  rlc.rlc_v2_1 = false;
  CHECK(!gfxoff_rlc_ok(id(0x15DD), rlc, true));
  CHECK(clock_gating_flags(Chip::kVega10) & kCgDfMgcg);
  CHECK(!(clock_gating_flags(Chip::kPicasso) & kCgGfxRlcLs));
  CHECK(clock_gating_flags(Chip::kRenoir) & kCgAthubMgcg);
  CHECK(!(clock_gating_flags(Chip::kAldebaran) & kCgGfxCgcg));
  CHECK_EQ(power_gating_flags(Chip::kVega20, true), 0);
  CHECK_EQ(power_gating_flags(Chip::kRaven, false), kPgSdma | kPgVcn);
  CHECK_EQ(power_gating_flags(Chip::kRaven, true), kPgSdma | kPgVcn | kPgGfx | kPgCp | kPgRlcSmuHandshake);
  CHECK_EQ(power_gating_flags(Chip::kAldebaran, false), kPgVcnDpg);
  ResetInputs in;
  CHECK(reset_method(Chip::kRaven, in) == ResetMethod::kMode2);
  CHECK(reset_method(Chip::kRenoir, in) == ResetMethod::kMode2);
  CHECK(reset_method(Chip::kVega10, in) == ResetMethod::kMode1);
  in.smu_supports_baco = true;
  CHECK(reset_method(Chip::kVega10, in) == ResetMethod::kBaco);
  CHECK(reset_method(Chip::kArcturus, in) == ResetMethod::kBaco);
  CHECK(reset_method(Chip::kVega20, in) == ResetMethod::kMode1);   // sOS too old
  in.psp_sos_version = 0x80067;
  CHECK(reset_method(Chip::kVega20, in) == ResetMethod::kBaco);
  in.ras_enabled = true;
  in.smu_version = 0x283400;
  CHECK(reset_method(Chip::kVega20, in) == ResetMethod::kMode1);
  in.smu_version = 0x283401;
  CHECK(reset_method(Chip::kVega20, in) == ResetMethod::kBaco);
  CHECK(reset_method(Chip::kAldebaran, in) == ResetMethod::kMode1);
  in.cpu_attached_xgmi = true;
  CHECK(reset_method(Chip::kAldebaran, in) == ResetMethod::kMode2);
  CHECK(!asic_reset_performed(id(0x15DD), true));
  CHECK(!asic_reset_performed(id(0x15DD, 8), true));
  CHECK(asic_reset_performed(id(0x15D8), false));
  CHECK(!asic_reset_performed(id(0x15D8, 8), false));
  CHECK(asic_reset_performed(id(0x15D8, 8), true));
  CHECK(asic_reset_performed(id(0x6860), false));
}

}  // namespace

int main() {
  test_identification();
  test_revisions_and_ips();
  test_quirk_ids();
  test_gb_addr_config();
  test_golden_order();
  test_bases_and_doorbells();
  test_memory();
  test_user_mode();
  test_firmware();
  test_version_gates();
  test_power_and_reset();
  if (g_failed) {
    printf("AmdGfx9ChipTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9ChipTest: all passed\n");
  return 0;
}
