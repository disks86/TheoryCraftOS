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

// Host test of the GFX10.3 chip facts (docs/Hardware/AMD/Navi2x.md sections 1, 3, 8, 9.1, 12, 13, 15, 16) and of the generated tables
// (registers, PCI IDs, product names, golden tables, clear state, cleaner shader).
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::IpVersion;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STR(a, b) do { const char* sa = (a); const char* sb = (b); if (!sa || !sb || strcmp(sa, sb) != 0) { printf("FAILED line %d: %s = \"%s\", expected \"%s\"\n", __LINE__, #a, sa ? sa : "(null)", sb ? sb : "(null)"); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

void test_identification() {
  CHECK(chip_from_gc(v(10, 3, 0)) == Chip::kNavi21);
  CHECK(chip_from_gc(v(10, 3, 1)) == Chip::kVanGogh);
  CHECK(chip_from_gc(v(10, 3, 2)) == Chip::kNavi22);
  CHECK(chip_from_gc(v(10, 3, 3)) == Chip::kRembrandt);
  CHECK(chip_from_gc(v(10, 3, 4)) == Chip::kNavi23);
  CHECK(chip_from_gc(v(10, 3, 5)) == Chip::kNavi24);
  CHECK(chip_from_gc(v(10, 3, 6)) == Chip::kRaphael);
  CHECK(chip_from_gc(v(10, 3, 7)) == Chip::kMendocino);
  CHECK(chip_from_gc(IpVersion{10, 3, 0, 1, 2}) == Chip::kNavi21);   // variant and sub-revision ignored
  CHECK(chip_from_gc(v(10, 1, 0)) == Chip::kUnknown);
  CHECK(chip_from_gc(v(10, 3, 8)) == Chip::kUnknown);
  CHECK(chip_from_gc(v(11, 0, 0)) == Chip::kUnknown);

  CHECK_EQ(kPciIdCount, 42);
  for (uint32_t i = 1; i < kPciIdCount; ++i) CHECK(kPciIds[i - 1].device < kPciIds[i].device);
  CHECK(chip_from_pci(0x73BF) == Chip::kNavi21);
  CHECK(chip_from_pci(0x73A0) == Chip::kNavi21);
  CHECK(chip_from_pci(0x73DF) == Chip::kNavi22);
  CHECK(chip_from_pci(0x73FF) == Chip::kNavi23);
  CHECK(chip_from_pci(0x743F) == Chip::kNavi24);
  CHECK(chip_from_pci(0x1681) == Chip::kRembrandt);
  CHECK(chip_from_pci(0x163F) == Chip::kVanGogh);   // seen in practice only
  CHECK(!pci_id_listed(0x163F));
  CHECK(pci_id_listed(0x164D));
  CHECK(pci_id_listed(0x7420));
  CHECK(!pci_id_listed(0x7310));   // Navi 10
  CHECK(chip_from_pci(0x7310) == Chip::kUnknown);
  CHECK(chip_from_pci(0x73A4) == Chip::kUnknown);   // a gap in the Navi 21 list

  // Family and APU flags (1.1).
  CHECK_EQ(chip_info(Chip::kNavi21)->family, 143);
  CHECK_EQ(chip_info(Chip::kNavi24)->family, 143);
  CHECK_EQ(chip_info(Chip::kVanGogh)->family, 144);
  CHECK_EQ(chip_info(Chip::kRembrandt)->family, 146);
  CHECK_EQ(chip_info(Chip::kRaphael)->family, 149);
  CHECK_EQ(chip_info(Chip::kMendocino)->family, 151);
  CHECK(!chip_info(Chip::kNavi23)->apu);
  CHECK(chip_info(Chip::kVanGogh)->apu && chip_info(Chip::kRembrandt)->apu && chip_info(Chip::kRaphael)->apu && chip_info(Chip::kMendocino)->apu);
  CHECK(chip_info(Chip::kUnknown) == nullptr);
  CHECK_STR(chip_name(Chip::kUnknown), "unknown");
  CHECK_STR(chip_name(Chip::kNavi22), "Navi 22");
}

void test_revisions() {
  CHECK_EQ(revision_strap_mmio(v(3, 3, 0)), 0x034C4);
  CHECK_EQ(revision_strap_mmio(v(7, 2, 0)), 0x034C4);
  CHECK_EQ(revision_strap_mmio(v(7, 2, 1)), 0x034D4);
  CHECK_EQ(revision_strap_mmio(v(7, 3, 0)), 0x034D4);
  CHECK_EQ(revision_strap_mmio(v(7, 5, 0)), 0x034D4);
  CHECK_EQ(revision_strap_mmio(v(7, 5, 1)), 0x034C4);
  CHECK_EQ(strap_revision(0x01000000), 1);
  CHECK_EQ(strap_revision(0xF5FFFFFF), 5);
  CHECK_EQ(external_revision(Chip::kNavi21, 1, 0x73BF), 0x29);   // the RX 6800 capture of 1.1
  CHECK_EQ(external_revision(Chip::kNavi22, 0, 0x73DF), 0x32);
  CHECK_EQ(external_revision(Chip::kNavi23, 2, 0x73FF), 0x3E);
  CHECK_EQ(external_revision(Chip::kNavi24, 0, 0x743F), 0x46);
  CHECK_EQ(external_revision(Chip::kVanGogh, 0, 0x163F), 0x01);
  CHECK_EQ(external_revision(Chip::kRembrandt, 2, 0x1681), 0x20);   // fixed for this device
  CHECK_EQ(external_revision(Chip::kRembrandt, 2, 0x164D), 0x03);
  CHECK_EQ(external_revision(Chip::kRaphael, 1, 0x164E), 0x02);
  CHECK_EQ(external_revision(Chip::kUnknown, 1, 0), 0);
  uint32_t low = 0, high = 0;
  CHECK(external_revision_range(Chip::kNavi23, &low, &high));
  CHECK_EQ(low, 0x3C);
  CHECK_EQ(high, 0x46);
  CHECK(!external_revision_range(Chip::kRembrandt, &low, &high));

  // 1.2: the Navi 22 VCN harvest quirk.
  CHECK(vcn1_harvest_quirk(Chip::kNavi22, 0xC1, v(3, 0, 1)));
  CHECK(vcn1_harvest_quirk(Chip::kNavi22, 0xDF, v(3, 0, 1)));
  CHECK(!vcn1_harvest_quirk(Chip::kNavi22, 0xC4, v(3, 0, 1)));
  CHECK(!vcn1_harvest_quirk(Chip::kNavi22, 0xC1, v(3, 0, 0)));
  CHECK(!vcn1_harvest_quirk(Chip::kNavi21, 0xC1, v(3, 0, 1)));
}

void test_products() {
  CHECK_STR(product_name(0x73BF, 0xC3), "AMD Radeon RX 6800");
  CHECK_STR(product_name(0x163F, 0xAE), "AMD Custom GPU 0405");
  CHECK(product_name(0x73BF, 0x00) == nullptr);
  CHECK(product_name(0x0000, 0x00) == nullptr);
  for (uint32_t i = 1; i < kProductNameCount; ++i) {
    const ProductName& a = kProductNames[i - 1];
    const ProductName& b = kProductNames[i];
    CHECK(a.device < b.device || (a.device == b.device && a.revision < b.revision));
  }
  // Every listed product of a known chip names a device that identifies as that chip.
  for (const ProductName& p : kProductNames) {
    if (p.chip == Chip::kUnknown) continue;
    CHECK(chip_from_pci(p.device) == p.chip);
  }
}

void test_selectors() {
  CHECK(hdp_sequences(v(5, 0, 0)) == HdpSequences::kHdp50);
  CHECK(hdp_sequences(v(5, 2, 0)) == HdpSequences::kHdp50);
  CHECK(hdp_sequences(v(5, 2, 1)) == HdpSequences::kHdp52);
  CHECK(hdp_sequences(v(5, 2, 2)) == HdpSequences::kUnknown);
  CHECK(hdp_sequences(v(6, 0, 0)) == HdpSequences::kUnknown);
  CHECK(mmhub_sequences(v(2, 1, 0)) == MmhubSequences::kMmhub21);
  CHECK(mmhub_sequences(v(2, 1, 2)) == MmhubSequences::kMmhub21);
  CHECK(mmhub_sequences(v(2, 3, 0)) == MmhubSequences::kMmhub23);
  CHECK(mmhub_sequences(v(2, 4, 1)) == MmhubSequences::kMmhub23);
  CHECK(mmhub_sequences(v(3, 0, 0)) == MmhubSequences::kUnknown);
  CHECK(mmhub_clients(v(2, 1, 1)) == MmhubClients::kMmhub21);
  CHECK(mmhub_clients(v(2, 1, 2)) == MmhubClients::kMmhub212);
  CHECK(mmhub_clients(v(2, 4, 0)) == MmhubClients::kMmhubApu);
  CHECK(mmhub_clients(v(2, 2, 0)) == MmhubClients::kUnknown);
  CHECK(nbio_sequences(v(2, 3, 0)) == NbioSequences::kNbio23);
  CHECK(nbio_sequences(v(3, 3, 3)) == NbioSequences::kNbio23);
  CHECK(nbio_sequences(v(3, 3, 4)) == NbioSequences::kUnknown);
  CHECK(nbio_sequences(v(7, 2, 0)) == NbioSequences::kNbio72);
  CHECK(nbio_sequences(v(7, 5, 1)) == NbioSequences::kNbio72);
  CHECK(nbio_sequences(v(7, 4, 0)) == NbioSequences::kUnknown);
  Nbio72Variant variant;
  CHECK(nbio72_variant(v(7, 3, 0), &variant));
  CHECK(variant.yc_locations && variant.clear_no_soft_reset);
  CHECK(nbio72_variant(v(7, 5, 1), &variant));
  CHECK(!variant.yc_locations && variant.clear_no_soft_reset);
  CHECK(nbio72_variant(v(7, 2, 0), &variant));
  CHECK(!variant.yc_locations && !variant.clear_no_soft_reset);
  CHECK(nbio72_variant(v(7, 2, 1), &variant));
  CHECK(variant.yc_locations && !variant.clear_no_soft_reset);
  CHECK(!nbio72_variant(v(7, 9, 0), &variant));
  CHECK(smuio_sequences(v(11, 0, 0)) == SmuioSequences::kSmuio110);
  CHECK(smuio_sequences(v(11, 0, 6)) == SmuioSequences::kSmuio1106);
  CHECK(smuio_sequences(v(13, 0, 1)) == SmuioSequences::kSmuio1106);
  CHECK(smuio_sequences(v(13, 0, 3)) == SmuioSequences::kSmuio1303);
  CHECK(smuio_sequences(v(13, 0, 9)) == SmuioSequences::kUnknown);
  CHECK(osssys_supported(v(5, 2, 1)) && osssys_supported(v(5, 0, 3)) && !osssys_supported(v(6, 0, 0)));
  CHECK(ih_needs_gpa_chicken(v(5, 2, 1)) && !ih_needs_gpa_chicken(v(5, 2, 3)));
}

void test_reset_and_clock() {
  CHECK(reset_method(v(11, 0, 7)) == ResetMethod::kMode1);
  CHECK(reset_method(v(11, 0, 13)) == ResetMethod::kMode1);
  CHECK(reset_method(v(11, 5, 0)) == ResetMethod::kMode2);
  CHECK(reset_method(v(13, 0, 8)) == ResetMethod::kMode2);
  CHECK(reset_method(v(11, 0, 0)) == ResetMethod::kBacoOrMode1);
  CHECK_STR(reset_method_name(ResetMethod::kMode2), "mode 2");

  uint32_t upper = 0, lower = 0;
  clock_counter_words(*chip_info(Chip::kNavi21), kSmuioSegment1Base, &upper, &lower);
  CHECK_EQ(upper * 4, 0x5AC08);
  CHECK_EQ(lower * 4, 0x5AC0C);
  clock_counter_words(*chip_info(Chip::kRembrandt), kSmuioSegment1Base, &upper, &lower);
  CHECK_EQ(upper * 4, 0x5A894);
  CHECK_EQ(lower * 4, 0x5A898);
  clock_counter_words(*chip_info(Chip::kRaphael), kSmuioSegment1Base, &upper, &lower);
  CHECK_EQ(upper * 4, 0x5A8B4);
  CHECK_EQ(lower * 4, 0x5A8B8);
  clock_counter_words(*chip_info(Chip::kMendocino), 0x20000, &upper, &lower);   // a discovered base
  CHECK_EQ(upper, 0x20025);
  CHECK(chip_info(Chip::kRaphael)->clock_counter_needs_discovery && chip_info(Chip::kMendocino)->bases_need_discovery);
  CHECK(!chip_info(Chip::kRembrandt)->clock_counter_needs_discovery);
  // The GOLDEN_TSC registers of the generated header agree with the discrete location.
  CHECK_EQ(chip_info(Chip::kNavi22)->gart_mib, 512);
  CHECK_EQ(chip_info(Chip::kVanGogh)->gart_mib, 1024);
}

void test_cg_pg() {
  const ChipInfo& n21 = *chip_info(Chip::kNavi21);
  CHECK(n21.cg_flags & kCgIh);
  CHECK(!(n21.cg_flags & kCgSdmaMgcg));
  CHECK(!(n21.pg_flags & kPgGfx));
  CHECK(n21.pg_flags & kPgMmhub);
  const ChipInfo& n24 = *chip_info(Chip::kNavi24);
  CHECK(!(n24.cg_flags & kCgJpegMgcg));
  CHECK(!(n24.pg_flags & kPgJpeg));
  const ChipInfo& vgh = *chip_info(Chip::kVanGogh);
  CHECK(vgh.cg_flags & kCgGfxFgcg);
  CHECK(!(vgh.cg_flags & kCgHdpMgcg));
  CHECK(vgh.pg_flags & kPgGfx);
  const ChipInfo& yc = *chip_info(Chip::kRembrandt);
  const ChipInfo& gc1036 = *chip_info(Chip::kRaphael);
  const ChipInfo& gc1037 = *chip_info(Chip::kMendocino);
  CHECK_EQ(gc1036.cg_flags, yc.cg_flags & ~uint32_t{kCgSdmaMgcg});
  CHECK_EQ(gc1037.cg_flags, yc.cg_flags);
  CHECK(yc.cg_flags & kCgAthubLs);
}

void test_firmware() {
  FixedString<64> name;
  CHECK(graphics_firmware_name(*chip_info(Chip::kNavi21), GfxImage::kMec2, &name));
  CHECK(name == "amdgpu/sienna_cichlid_mec2.bin");
  CHECK(graphics_firmware_name(*chip_info(Chip::kRaphael), GfxImage::kRlc, &name));
  CHECK(name == "amdgpu/gc_10_3_6_rlc.bin");
  CHECK(firmware_path(chip_info(Chip::kNavi24)->sdma_firmware, &name));
  CHECK(name == "amdgpu/beige_goby_sdma.bin");
  CHECK(!firmware_path(chip_info(Chip::kVanGogh)->psp_sos, &name));   // a TOC chip has no SOS
  CHECK_STR(chip_info(Chip::kVanGogh)->psp_toc, "vangogh_toc.bin");
  CHECK(chip_info(Chip::kVanGogh)->psp_ta == nullptr);
  CHECK_STR(chip_info(Chip::kRembrandt)->psp_ta, "yellow_carp_ta.bin");
  CHECK_STR(chip_info(Chip::kNavi21)->psp_cap, "sienna_cichlid_cap.bin");
  CHECK(chip_info(Chip::kRembrandt)->smu_firmware == nullptr);
  CHECK_STR(chip_info(Chip::kNavi23)->smu_firmware, "dimgrey_cavefish_smc.bin");
  CHECK_STR(vcn_firmware(Chip::kMendocino, v(3, 1, 2)), "vcn_3_1_2.bin");
  CHECK_STR(vcn_firmware(Chip::kMendocino, v(3, 1, 1)), "yellow_carp_vcn.bin");
  CHECK(vcn_firmware(Chip::kMendocino, v(3, 0, 0)) == nullptr);
  CHECK_STR(vcn_firmware(Chip::kNavi24, v(3, 0, 33)), "beige_goby_vcn.bin");
  CHECK_STR(dmcub_firmware(v(3, 0, 0), v(10, 3, 0)), "sienna_cichlid_dmcub.bin");
  CHECK_STR(dmcub_firmware(v(3, 0, 0), v(10, 3, 2)), "navy_flounder_dmcub.bin");
  CHECK_STR(dmcub_firmware(v(3, 1, 3), v(10, 3, 3)), "yellow_carp_dmcub.bin");
  CHECK(dmcub_firmware(v(3, 2, 0), v(10, 3, 0)) == nullptr);
  CHECK_EQ(display_pipes(v(3, 0, 0)), 6);
  CHECK_EQ(display_pipes(v(3, 0, 2)), 5);
  CHECK_EQ(display_pipes(v(3, 0, 3)), 2);
  CHECK_EQ(display_pipes(v(3, 1, 6)), 4);
  CHECK_EQ(display_pipes(v(2, 0, 0)), 0);

  CpFirmwareVersions fw;
  fw.me = 64; fw.pfp = 100; fw.mec = 122;
  CHECK(cleaner_shader_supported(Chip::kNavi21, fw));
  fw.mec = 121;
  CHECK(!cleaner_shader_supported(Chip::kNavi21, fw));
  fw = CpFirmwareVersions{};
  fw.me = 14; fw.pfp = 17; fw.mec = 24;
  CHECK(cleaner_shader_supported(Chip::kRaphael, fw));
  CHECK(!cleaner_shader_supported(Chip::kRembrandt, fw));
  fw.pfp = 16;
  CHECK(!cleaner_shader_supported(Chip::kRaphael, fw));
  fw.me = 4; fw.pfp = 9; fw.mec = 12;
  CHECK(cleaner_shader_supported(Chip::kMendocino, fw));
  CHECK(!cleaner_shader_supported(Chip::kUnknown, fw));
  CHECK(sdma_mgcg_allowed(v(5, 2, 1), 70) && !sdma_mgcg_allowed(v(5, 2, 1), 69));
  CHECK(sdma_mgcg_allowed(v(5, 2, 3), 47) && !sdma_mgcg_allowed(v(5, 2, 3), 46));
  CHECK(sdma_mgcg_allowed(v(5, 2, 7), 9) && !sdma_mgcg_allowed(v(5, 2, 7), 8));
  CHECK(sdma_mgcg_allowed(v(5, 2, 0), 0));
  CHECK(sdma_ls_allowed(v(5, 2, 1), 70) && !sdma_ls_allowed(v(5, 2, 1), 1) && sdma_ls_allowed(v(5, 2, 3), 0));
  fw.me_feature = 31;
  CHECK(!predication_32bit_supported(fw));
  fw.me_feature = 32;
  CHECK(predication_32bit_supported(fw));
  CHECK(taskmesh_zero_count_safe(Chip::kNavi21, 100) && !taskmesh_zero_count_safe(Chip::kNavi21, 99));
  CHECK(taskmesh_zero_count_safe(Chip::kRaphael, 18) && !taskmesh_zero_count_safe(Chip::kMendocino, 17));
}

void test_video() {
  VideoCaps caps;
  CHECK(video_caps(v(3, 0, 0), false, &caps));
  CHECK_EQ(caps.decode.size(), 8);
  CHECK(caps.decode[7].codec == VideoCodec::kAv1);
  CHECK_EQ(caps.encode.size(), 2);
  CHECK(video_caps(v(3, 0, 0), true, &caps));
  CHECK_EQ(caps.decode.size(), 7);
  for (const VideoCap& cap : caps.decode) CHECK(cap.codec != VideoCodec::kAv1);
  CHECK(video_caps(v(3, 0, 33), false, &caps));
  CHECK_EQ(caps.decode.size(), 3);
  CHECK_EQ(caps.encode.size(), 0);
  for (const VideoCap& cap : caps.decode) CHECK(cap.codec != VideoCodec::kJpeg);
  CHECK(video_caps(v(3, 1, 1), false, &caps));
  CHECK_EQ(caps.decode.size(), 5);
  CHECK(video_caps(v(3, 0, 16), false, &caps));
  CHECK_EQ(caps.decode.size(), 8);
  CHECK(!video_caps(v(4, 0, 0), false, &caps));
  CHECK(!has_jpeg(Chip::kNavi24) && has_jpeg(Chip::kNavi23));
}

void test_switches() {
  CHECK(cam_probe_needed(Chip::kNavi21) && cam_probe_needed(Chip::kNavi24));
  CHECK(!cam_probe_needed(Chip::kVanGogh) && !cam_probe_needed(Chip::kMendocino) && !cam_probe_needed(Chip::kUnknown));
  CHECK(rb_map_skips_disabled_sa(Chip::kNavi21) && rb_map_skips_disabled_sa(Chip::kRaphael) && !rb_map_skips_disabled_sa(Chip::kMendocino));
  CHECK(wgp_map_skips_disabled_sa(Chip::kMendocino) && !wgp_map_skips_disabled_sa(Chip::kNavi22));
  CHECK(utcl2_harvest_needed(Chip::kVanGogh) && !utcl2_harvest_needed(Chip::kRaphael));
  CHECK(ngg_passthrough_no_msg(Chip::kNavi23) && !ngg_passthrough_no_msg(Chip::kNavi21));
  CHECK(vrs_coarse_depth_bug(Chip::kVanGogh) && !vrs_coarse_depth_bug(Chip::kNavi23));
  CHECK(dcc_write_compress_read_bug(Chip::kRembrandt) && !dcc_write_compress_read_bug(Chip::kNavi21));
  CHECK(sqtt_idle_wait_instead_of_finish(Chip::kNavi24, false));
  CHECK(sqtt_idle_wait_instead_of_finish(Chip::kVanGogh, true) && !sqtt_idle_wait_instead_of_finish(Chip::kVanGogh, false));
  CHECK(!sqtt_idle_wait_instead_of_finish(Chip::kNavi21, true));
  CHECK(displayable_dcc_allowed(Chip::kRaphael, 5) && !displayable_dcc_allowed(Chip::kRaphael, 4));
  CHECK_EQ(binning_max_alloc_count(*chip_info(Chip::kNavi21)), 341);
  CHECK_EQ(binning_max_alloc_count(*chip_info(Chip::kNavi24)), 170);
  CHECK_EQ(binning_max_alloc_count(*chip_info(Chip::kRembrandt)), 85);
  CHECK_EQ(chip_info(Chip::kNavi22)->mall_mib, 96);
  CHECK_EQ(chip_info(Chip::kRembrandt)->l2_per_channel_kib, 512);
  CHECK_EQ(chip_info(Chip::kMendocino)->l2_per_channel_kib, 128);
  CHECK_EQ(user_mode_l3_mib_fallback(Chip::kNavi21, 16), 128);
  CHECK_EQ(user_mode_l3_mib_fallback(Chip::kNavi23, 8), 32);
  CHECK_EQ(chip_info(Chip::kNavi21)->sdma_instances, 4);
  CHECK_EQ(chip_info(Chip::kNavi23)->sdma_instances, 2);
  CHECK_EQ(chip_info(Chip::kNavi24)->sdma_instances, 1);
}

void test_generated_tables() {
  namespace gc = reg::gc;
  CHECK(reg::kGeneratedRegisterCount > 600);
  // Moved registers of 5.1 at their GFX10.3 locations.
  CHECK_EQ(gc::kCpMecCntl.mmio, 0x086D4);
  CHECK_EQ(gc::kRlcSafeMode.mmio, 0x3B280);
  CHECK_EQ(gc::kRlcCpSchedulers.mmio, 0x3B284);
  CHECK_EQ(gc::kSpiConfigCntl.mmio, 0x09130);
  CHECK_EQ(gc::kVgtEsgsRingSize.mmio, 0x08884);
  CHECK_EQ(gc::kGcThrottleCtrlSiennaCichlid.mmio, 0x0CA40);
  CHECK_EQ(gc::kGrbmGfxIndex.mmio, 0x30800);
  CHECK_EQ(gc::kGrbmGfxIndex.word(), 0xA000u + 0x2200u);
  CHECK_EQ(gc::kGbAddrConfig_NumPkrs.shift, 8);
  CHECK_EQ(gc::kGbAddrConfig_NumPkrs.bits, 3);
  CHECK_EQ(gc::kCgtsTccDisable_HiTccDisable.mask(), 0x0000FF00);
  // Golden tables (7.4): counts and the mask rule's inputs.
  CHECK_EQ(kGc1030GoldenCount, 43);
  CHECK_EQ(kGc1030Part2GoldenCount, 0);
  CHECK(chip_info(Chip::kNavi21)->golden->first == kGc1030Golden);
  CHECK(chip_info(Chip::kVanGogh)->golden->first == kGc1031Golden);
  CHECK(chip_info(Chip::kMendocino)->golden->first == kGc1037Golden);
  for (Chip chip : {Chip::kNavi21, Chip::kNavi22, Chip::kNavi23, Chip::kNavi24, Chip::kVanGogh, Chip::kRembrandt, Chip::kRaphael, Chip::kMendocino}) {
    const AmdNavi2xGoldenTable& table = *chip_info(chip)->golden;
    CHECK(table.first_count > 0);
    for (uint32_t i = 0; i < table.first_count; ++i) {
      const uint32_t word = table.first[i].mmio / 4;
      CHECK((table.first[i].mmio & 3) == 0);
      CHECK((word >= 0x1260 && word < 0xA000) || (word >= 0xA000 && word < 0x1C000));
    }
  }
  // Clear state: 8 extents, 921 values, the first nonzero one at 0xA00D.
  uint32_t total = 0;
  for (const ClearStateExtent& extent : kClearStateExtents) total += extent.count;
  CHECK_EQ(total, kClearStateValueCount);
  CHECK_EQ(kClearStateValueCount, 921);
  CHECK_EQ(kClearStateValues[0xD], 0x40004000);
  CHECK_EQ(kCleanerShaderWords, 60);
  CHECK_EQ(kCleanerShader[0], 0xB0804004);
}

}  // namespace

int main() {
  test_identification();
  test_revisions();
  test_products();
  test_selectors();
  test_reset_and_clock();
  test_cg_pg();
  test_firmware();
  test_video();
  test_switches();
  test_generated_tables();
  if (g_failed) {
    printf("AmdNavi2xChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xChipTest: all passed\n");
  return 0;
}
