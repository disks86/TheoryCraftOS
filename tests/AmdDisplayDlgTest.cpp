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

// The per-pipe DLG/TTU/request-size registers of DisplayCore.md 11.6 (AmdDisplayDlg) against register models of DCN 1.0, 3.0, 4.0.1 and
// 6.0: every field lands where the companions put it, fields a version lacks are refused when set, values wider than their field are
// refused, and nothing is written when a check fails.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDlg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDml.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fd = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  AmdDisplayRegisterMap map;
  explicit Rig(AmdDisplayIdentity id) : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)) {}
  uint32_t get(Fd f, uint32_t instance) const {
    uint64_t offset = 0;
    if (!map.offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset)) return ~0u;
    return map.field(f).take(uint32_t(mmio.peek(offset)));
  }
};

AmdDisplayDlgTtu sample() {
  AmdDisplayDlgTtu v;
  v.refcyc_h_blank_end = 0x123;
  v.dlg_v_blank_end = 41;
  v.min_dst_y_next_start = 0x2345;
  v.refcyc_per_htotal = 0x1ABCD;
  v.refcyc_x_after_scaler = 0x456;
  v.dst_y_after_scaler = 3;
  v.dst_y_prefetch = 0x40;
  v.vratio_prefetch = 0x80000;
  v.vratio_prefetch_c = 0x40000;
  v.dst_y_per_vm_vblank = 5;
  v.dst_y_per_row_vblank = 6;
  v.refcyc_per_pte_group_vblank_l = 0x111;
  v.refcyc_per_meta_chunk_vblank_c = 0x222;
  v.refcyc_per_vm_req_vblank = 0x333;
  v.dst_y_per_row_flip = 7;
  v.refcyc_per_meta_chunk_flip_c = 0x444;
  v.dst_y_per_pte_row_nom_l = 0x555;
  v.refcyc_per_meta_chunk_nom_c = 0x666;
  v.refcyc_per_line_delivery_pre_l = 0x777;
  v.refcyc_per_line_delivery_c = 0x888;
  v.ref_freq_to_pix_freq = 0x12345;
  v.dst_y_delta_drq_limit = 0x7FFF;
  v.qos_level_low_wm = 0x100;
  v.qos_level_high_wm = 0x200;
  v.min_ttu_vblank = amd_dml_refcycles(13 * kAmdDmlPsPerUs, 100'000);   // a DRAM watermark of 13 us at 100 MHz
  v.qos_level_flip = 7;
  v.surface[0] = {0x1000, 0x2000, 2, true};
  v.surface[1] = {0x3000, 0x4000, 0, false};
  v.cursor[0] = {0x5000, 0x6000, 0, false};
  v.luma.swath_height = 4;
  v.luma.chunk_size = 5;
  v.luma.dpte_group_size = 2;
  v.luma.vm_group_size = 3;
  v.chroma.swath_height = 3;
  v.chroma.meta_chunk_size = 2;
  return v;
}

void test_dcn30() {
  Rig rig(amd_display_identify_by_ip(3, 0, 0, 0, 0, 0));
  const AmdDisplayDlgTtu v = sample();
  CHECK(amd_display_program_dlg_ttu(rig.map, 5, v) == S::Ok);
  CHECK(rig.get(Fd::DlgBlankOffset0_RefcycHBlankEnd, 5) == 0x123 && rig.get(Fd::DlgBlankOffset0_DlgVBlankEnd, 5) == 41);
  CHECK(rig.get(Fd::DlgBlankOffset1_MinDstYNextStart, 5) == 0x2345 && rig.get(Fd::DlgDstDimensions_RefcycPerHtotal, 5) == 0x1ABCD);
  CHECK(rig.get(Fd::DlgDstAfterScaler_RefcycXAfterScaler, 5) == 0x456 && rig.get(Fd::DlgDstAfterScaler_DstYAfterScaler, 5) == 3);
  CHECK(rig.get(Fd::DlgPrefetchSettings_DstYPrefetch, 5) == 0x40 && rig.get(Fd::DlgPrefetchSettings_VratioPrefetch, 5) == 0x80000);
  CHECK(rig.get(Fd::DlgPrefetchSettingsC_VratioPrefetchC, 5) == 0x40000);
  CHECK(rig.get(Fd::DlgVblankParameters0_DstYPerVmVblank, 5) == 5 && rig.get(Fd::DlgVblankParameters0_DstYPerRowVblank, 5) == 6);
  CHECK(rig.get(Fd::DlgVblankParameters1_RefcycPerPteGroupVblankL, 5) == 0x111);
  CHECK(rig.get(Fd::DlgVblankParameters4_RefcycPerMetaChunkVblankC, 5) == 0x222);
  CHECK(rig.get(Fd::DlgVblankParameters6_RefcycPerVmReqVblank, 5) == 0x333);
  CHECK(rig.get(Fd::DlgFlipParameters0_DstYPerRowFlip, 5) == 7 && rig.get(Fd::DlgFlipParameters6_RefcycPerMetaChunkFlipC, 5) == 0x444);
  CHECK(rig.get(Fd::DlgNomParameters0_DstYPerPteRowNomL, 5) == 0x555 && rig.get(Fd::DlgNomParameters7_RefcycPerMetaChunkNomC, 5) == 0x666);
  CHECK(rig.get(Fd::DlgPerLineDeliveryPre_RefcycPerLineDeliveryPreL, 5) == 0x777);
  CHECK(rig.get(Fd::DlgPerLineDelivery_RefcycPerLineDeliveryC, 5) == 0x888);
  CHECK(rig.get(Fd::DlgRefFreqToPixFreq_RefFreqToPixFreq, 5) == 0x12345 && rig.get(Fd::DlgDstYDeltaDrqLimit_DstYDeltaDrqLimit, 5) == 0x7FFF);
  CHECK(rig.get(Fd::TtuQosWm_QosLevelLowWm, 5) == 0x100 && rig.get(Fd::TtuQosWm_QosLevelHighWm, 5) == 0x200);
  CHECK(rig.get(Fd::TtuGlobalCntl_MinTtuVblank, 5) == 1300 && rig.get(Fd::TtuGlobalCntl_QosLevelFlip, 5) == 7);
  CHECK(rig.get(Fd::TtuSurf0Cntl0_RefcycPerReqDelivery, 5) == 0x1000 && rig.get(Fd::TtuSurf0Cntl0_QosLevelFixed, 5) == 2);
  CHECK(rig.get(Fd::TtuSurf0Cntl0_QosRampDisable, 5) == 1 && rig.get(Fd::TtuSurf0Cntl1_RefcycPerReqDeliveryPre, 5) == 0x2000);
  CHECK(rig.get(Fd::TtuSurf1Cntl0_RefcycPerReqDelivery, 5) == 0x3000 && rig.get(Fd::TtuCur0Cntl1_RefcycPerReqDeliveryPre, 5) == 0x6000);
  CHECK(rig.get(Fd::DchubpReqSizeConfig_SwathHeight, 5) == 4 && rig.get(Fd::DchubpReqSizeConfig_ChunkSize, 5) == 5);
  CHECK(rig.get(Fd::DchubpReqSizeConfig_DpteGroupSize, 5) == 2 && rig.get(Fd::DchubpReqSizeConfig_VmGroupSize, 5) == 3);
  CHECK(rig.get(Fd::DchubpReqSizeConfigC_SwathHeightC, 5) == 3 && rig.get(Fd::DchubpReqSizeConfigC_MetaChunkSizeC, 5) == 2);
  // the other pipes are untouched
  CHECK(rig.get(Fd::DlgDstDimensions_RefcycPerHtotal, 0) == 0);

  // a field DCN 3.0 lacks, set: refused before any write
  Rig clean(amd_display_identify_by_ip(3, 0, 0, 0, 0, 0));
  AmdDisplayDlgTtu v4 = v;
  v4.force_disp_pref_to_vblank = true;
  CHECK(amd_display_program_dlg_ttu(clean.map, 0, v4) == S::NotSupported);
  CHECK(clean.mmio.write_count() == 0);
  AmdDisplayDlgTtu wide = v;
  wide.refcyc_h_blank_end = 0x2000;   // 13 bits
  CHECK(amd_display_program_dlg_ttu(clean.map, 0, wide) == S::BadArgument && clean.mmio.write_count() == 0);
  wide = v;
  wide.surface[1].qos_level_fixed = 16;   // 4 bits
  CHECK(amd_display_program_dlg_ttu(clean.map, 0, wide) == S::BadArgument && clean.mmio.write_count() == 0);
  wide = v;
  wide.chroma.vm_group_size = 1;   // no chroma VM group size
  CHECK(amd_display_program_dlg_ttu(clean.map, 0, wide) == S::NotSupported && clean.mmio.write_count() == 0);
  CHECK(amd_display_program_dlg_ttu(clean.map, 6, v) == S::BadArgument);   // DCN 3.0 has pipes 0..5
}

void test_other_versions() {
  // DCN 4.0.1: four pipes, no FORCE_DISP_PREF_TO_VBLANK and no meta chunk sizes in the request configuration
  Rig dcn4(amd_display_identify_by_ip(4, 1, 0, 0, 0, 0));
  AmdDisplayDlgTtu v = sample();
  CHECK(amd_display_program_dlg_ttu(dcn4.map, 3, v) == S::NotSupported);   // chroma META_CHUNK_SIZE_C
  CHECK(dcn4.mmio.write_count() == 0);
  v.chroma.meta_chunk_size = 0;
  v.force_disp_pref_to_vblank = true;
  CHECK(amd_display_program_dlg_ttu(dcn4.map, 3, v) == S::NotSupported);
  v.force_disp_pref_to_vblank = false;
  CHECK(amd_display_program_dlg_ttu(dcn4.map, 3, v) == S::Ok);
  CHECK(dcn4.get(Fd::DlgPrefetchSettings_DstYPrefetch, 3) == 0x40 && dcn4.get(Fd::DlgDstDimensions_RefcycPerHtotal, 3) == 0x1ABCD);
  CHECK(dcn4.get(Fd::TtuQosWm_QosLevelHighWm, 3) == 0x200 && dcn4.get(Fd::DchubpReqSizeConfig_VmGroupSize, 3) == 3);
  CHECK(amd_display_program_dlg_ttu(dcn4.map, 4, v) == S::BadArgument);

  // DCN 1.0: a 5-bit DST_Y_PER_VM_VBLANK and no VM/flip registers of the later versions
  Rig dcn1(amd_display_identify_by_ip(1, 0, 0, 0, 0, 0));
  AmdDisplayDlgTtu old = sample();
  CHECK(dcn1.map.has_field(Fd::DlgDstDimensions_RefcycPerHtotal));
  if (!dcn1.map.has_field(Fd::DlgVblankParameters6_RefcycPerVmReqVblank)) {
    CHECK(amd_display_program_dlg_ttu(dcn1.map, 0, old) == S::NotSupported);
    old.refcyc_per_vm_req_vblank = 0;
  }
  if (!dcn1.map.has_field(Fd::DlgFlipParameters6_RefcycPerMetaChunkFlipC)) old.refcyc_per_meta_chunk_flip_c = 0;
  if (!dcn1.map.has_field(Fd::DlgFlipParameters0_DstYPerRowFlip)) old.dst_y_per_row_flip = 0;
  if (!dcn1.map.has_field(Fd::DlgDstYDeltaDrqLimit_DstYDeltaDrqLimit)) old.dst_y_delta_drq_limit = 0;
  if (!dcn1.map.has_field(Fd::DlgPrefetchSettingsC_VratioPrefetchC)) old.vratio_prefetch_c = 0;
  if (!dcn1.map.has_field(Fd::DchubpReqSizeConfig_VmGroupSize)) old.luma.vm_group_size = 0;
  CHECK(amd_display_program_dlg_ttu(dcn1.map, 0, old) == S::Ok);
  CHECK(dcn1.get(Fd::DlgBlankOffset0_DlgVBlankEnd, 0) == 41 && dcn1.get(Fd::DlgVblankParameters0_DstYPerVmVblank, 0) == 5);
  old.dst_y_per_vm_vblank = 0x20;   // above the DCN 1.0 field
  if (dcn1.map.field(Fd::DlgVblankParameters0_DstYPerVmVblank).bits == 5) CHECK(amd_display_program_dlg_ttu(dcn1.map, 0, old) == S::BadArgument);

  // DCN 6.0: FORCE_DISP_PREF_TO_VBLANK; no DCN_TTU_QOS_WM, no QoS_LEVEL_FIXED / QoS_RAMP_DISABLE (URGENT_FORCE instead), no meta chunks
  Rig dcn6(amd_display_identify_by_ip(6, 0, 0, 0, 0, 0));
  AmdDisplayDlgTtu v6 = sample();
  v6.chroma.meta_chunk_size = 0;
  CHECK(amd_display_program_dlg_ttu(dcn6.map, 0, v6) == S::NotSupported);   // the QoS watermarks
  v6.qos_level_low_wm = v6.qos_level_high_wm = 0;
  CHECK(amd_display_program_dlg_ttu(dcn6.map, 0, v6) == S::NotSupported);   // surface 0 QoS level and ramp
  v6.surface[0].qos_level_fixed = 0;
  v6.surface[0].qos_ramp_disable = false;
  CHECK(amd_display_program_dlg_ttu(dcn6.map, 0, v6) == S::NotSupported);   // QoS_LEVEL_FLIP
  v6.qos_level_flip = 0;
  v6.force_disp_pref_to_vblank = true;
  v6.cursor[1].urgent_force_enable = true;
  v6.cursor[1].urgent_force_value = true;
  v6.force_urgent_vm_prefetch = true;
  CHECK(amd_display_program_dlg_ttu(dcn6.map, 0, v6) == S::Ok);
  CHECK(dcn6.get(Fd::TtuCur1Cntl0_UrgentForceEn, 0) == 1 && dcn6.get(Fd::TtuCur1Cntl0_UrgentForceValue, 0) == 1);
  CHECK(dcn6.get(Fd::TtuGlobalCntl_ForceUrgentVmPrefetch, 0) == 1 && dcn6.get(Fd::TtuGlobalCntl_ForceUrgentFlip, 0) == 0);
  AmdDisplayDlgTtu urgent = sample();
  urgent.surface[0].urgent_force_enable = true;   // a DCN 6.0 field on DCN 3.0
  Rig dcn30(amd_display_identify_by_ip(3, 0, 0, 0, 0, 0));
  CHECK(amd_display_program_dlg_ttu(dcn30.map, 0, urgent) == S::NotSupported);
  CHECK(dcn6.get(Fd::DlgPrefetchSettings_ForceDispPrefToVblank, 0) == 1 && dcn6.get(Fd::DlgPrefetchSettings_VratioPrefetch, 0) == 0x80000);
  CHECK(dcn6.get(Fd::TtuSurf0Cntl0_RefcycPerReqDelivery, 0) == 0x1000 && dcn6.get(Fd::DlgNomParameters0_DstYPerPteRowNomL, 0) == 0x555);
  CHECK(dcn6.get(Fd::TtuGlobalCntl_MinTtuVblank, 0) == 1300 && dcn6.get(Fd::DlgFlipParameters6_RefcycPerMetaChunkFlipC, 0) == 0x444);
}

}  // namespace

int main() {
  test_dcn30();
  test_other_versions();
  if (g_failed != 0) {
    printf("AmdDisplayDlgTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDlgTest: passed\n");
  return 0;
}
