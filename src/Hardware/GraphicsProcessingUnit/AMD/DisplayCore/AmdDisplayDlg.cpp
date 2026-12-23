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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDlg.hpp"

namespace hardware::amd_display {

namespace {

using Fd = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;

constexpr uint32_t kMaxEntries = 128;   // the 92 fields collect() lists, with room
constexpr uint32_t kFieldsPerUpdate = 4;   // AmdDisplayRegisterMap::update takes up to four fields

struct Entries {
  AmdFieldValue items[kMaxEntries];
  uint32_t count = 0;
  void add(Fd field, uint32_t value) {
    if (count < kMaxEntries) items[count++] = {field, value};
  }
};

// Every field in register order (fields of one register adjacent), so that a run of one register is one or a few writes.
void collect(const AmdDisplayDlgTtu& v, Entries* e) {
  e->add(Fd::DlgBlankOffset0_RefcycHBlankEnd, v.refcyc_h_blank_end);
  e->add(Fd::DlgBlankOffset0_DlgVBlankEnd, v.dlg_v_blank_end);
  e->add(Fd::DlgBlankOffset1_MinDstYNextStart, v.min_dst_y_next_start);
  e->add(Fd::DlgDstDimensions_RefcycPerHtotal, v.refcyc_per_htotal);
  e->add(Fd::DlgDstAfterScaler_RefcycXAfterScaler, v.refcyc_x_after_scaler);
  e->add(Fd::DlgDstAfterScaler_DstYAfterScaler, v.dst_y_after_scaler);
  e->add(Fd::DlgPrefetchSettings_DstYPrefetch, v.dst_y_prefetch);
  e->add(Fd::DlgPrefetchSettings_VratioPrefetch, v.vratio_prefetch);
  e->add(Fd::DlgPrefetchSettings_ForceDispPrefToVblank, v.force_disp_pref_to_vblank ? 1 : 0);
  e->add(Fd::DlgPrefetchSettingsC_VratioPrefetchC, v.vratio_prefetch_c);
  e->add(Fd::DlgVblankParameters0_DstYPerVmVblank, v.dst_y_per_vm_vblank);
  e->add(Fd::DlgVblankParameters0_DstYPerRowVblank, v.dst_y_per_row_vblank);
  e->add(Fd::DlgVblankParameters1_RefcycPerPteGroupVblankL, v.refcyc_per_pte_group_vblank_l);
  e->add(Fd::DlgVblankParameters2_RefcycPerPteGroupVblankC, v.refcyc_per_pte_group_vblank_c);
  e->add(Fd::DlgVblankParameters3_RefcycPerMetaChunkVblankL, v.refcyc_per_meta_chunk_vblank_l);
  e->add(Fd::DlgVblankParameters4_RefcycPerMetaChunkVblankC, v.refcyc_per_meta_chunk_vblank_c);
  e->add(Fd::DlgVblankParameters5_RefcycPerVmGroupVblank, v.refcyc_per_vm_group_vblank);
  e->add(Fd::DlgVblankParameters6_RefcycPerVmReqVblank, v.refcyc_per_vm_req_vblank);
  e->add(Fd::DlgFlipParameters0_DstYPerVmFlip, v.dst_y_per_vm_flip);
  e->add(Fd::DlgFlipParameters0_DstYPerRowFlip, v.dst_y_per_row_flip);
  e->add(Fd::DlgFlipParameters1_RefcycPerPteGroupFlipL, v.refcyc_per_pte_group_flip_l);
  e->add(Fd::DlgFlipParameters2_RefcycPerMetaChunkFlipL, v.refcyc_per_meta_chunk_flip_l);
  e->add(Fd::DlgFlipParameters3_RefcycPerVmGroupFlip, v.refcyc_per_vm_group_flip);
  e->add(Fd::DlgFlipParameters4_RefcycPerVmReqFlip, v.refcyc_per_vm_req_flip);
  e->add(Fd::DlgFlipParameters5_RefcycPerPteGroupFlipC, v.refcyc_per_pte_group_flip_c);
  e->add(Fd::DlgFlipParameters6_RefcycPerMetaChunkFlipC, v.refcyc_per_meta_chunk_flip_c);
  e->add(Fd::DlgNomParameters0_DstYPerPteRowNomL, v.dst_y_per_pte_row_nom_l);
  e->add(Fd::DlgNomParameters1_RefcycPerPteGroupNomL, v.refcyc_per_pte_group_nom_l);
  e->add(Fd::DlgNomParameters2_DstYPerPteRowNomC, v.dst_y_per_pte_row_nom_c);
  e->add(Fd::DlgNomParameters3_RefcycPerPteGroupNomC, v.refcyc_per_pte_group_nom_c);
  e->add(Fd::DlgNomParameters4_DstYPerMetaRowNomL, v.dst_y_per_meta_row_nom_l);
  e->add(Fd::DlgNomParameters5_RefcycPerMetaChunkNomL, v.refcyc_per_meta_chunk_nom_l);
  e->add(Fd::DlgNomParameters6_DstYPerMetaRowNomC, v.dst_y_per_meta_row_nom_c);
  e->add(Fd::DlgNomParameters7_RefcycPerMetaChunkNomC, v.refcyc_per_meta_chunk_nom_c);
  e->add(Fd::DlgPerLineDeliveryPre_RefcycPerLineDeliveryPreL, v.refcyc_per_line_delivery_pre_l);
  e->add(Fd::DlgPerLineDeliveryPre_RefcycPerLineDeliveryPreC, v.refcyc_per_line_delivery_pre_c);
  e->add(Fd::DlgPerLineDelivery_RefcycPerLineDeliveryL, v.refcyc_per_line_delivery_l);
  e->add(Fd::DlgPerLineDelivery_RefcycPerLineDeliveryC, v.refcyc_per_line_delivery_c);
  e->add(Fd::DlgRefFreqToPixFreq_RefFreqToPixFreq, v.ref_freq_to_pix_freq);
  e->add(Fd::DlgDstYDeltaDrqLimit_DstYDeltaDrqLimit, v.dst_y_delta_drq_limit);
  e->add(Fd::TtuQosWm_QosLevelLowWm, v.qos_level_low_wm);
  e->add(Fd::TtuQosWm_QosLevelHighWm, v.qos_level_high_wm);
  e->add(Fd::TtuGlobalCntl_MinTtuVblank, v.min_ttu_vblank);
  e->add(Fd::TtuGlobalCntl_QosLevelFlip, v.qos_level_flip);
  e->add(Fd::TtuGlobalCntl_RowTtuMode, v.row_ttu_mode ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_PipeInFlushUrgent, v.pipe_in_flush_urgent ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_PrqMrqFlushUrgent, v.prq_mrq_flush_urgent ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_IncludeGlobalPrefetch, v.include_global_prefetch ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_SelTtuFracUrgBwProgStrategy, v.sel_ttu_frac_urg_bw_prog_strategy ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_ForceUrgentFlip, v.force_urgent_flip ? 1 : 0);
  e->add(Fd::TtuGlobalCntl_ForceUrgentVmPrefetch, v.force_urgent_vm_prefetch ? 1 : 0);
  struct Requestor {
    Fd delivery, fixed, ramp, force_value, force_enable, pre;
    const AmdDisplayTtuRequestor& value;
  };
  const Requestor requestors[] = {
      {Fd::TtuSurf0Cntl0_RefcycPerReqDelivery, Fd::TtuSurf0Cntl0_QosLevelFixed, Fd::TtuSurf0Cntl0_QosRampDisable,
       Fd::TtuSurf0Cntl0_UrgentForceValue, Fd::TtuSurf0Cntl0_UrgentForceEn, Fd::TtuSurf0Cntl1_RefcycPerReqDeliveryPre, v.surface[0]},
      {Fd::TtuSurf1Cntl0_RefcycPerReqDelivery, Fd::TtuSurf1Cntl0_QosLevelFixed, Fd::TtuSurf1Cntl0_QosRampDisable,
       Fd::TtuSurf1Cntl0_UrgentForceValue, Fd::TtuSurf1Cntl0_UrgentForceEn, Fd::TtuSurf1Cntl1_RefcycPerReqDeliveryPre, v.surface[1]},
      {Fd::TtuCur0Cntl0_RefcycPerReqDelivery, Fd::TtuCur0Cntl0_QosLevelFixed, Fd::TtuCur0Cntl0_QosRampDisable,
       Fd::TtuCur0Cntl0_UrgentForceValue, Fd::TtuCur0Cntl0_UrgentForceEn, Fd::TtuCur0Cntl1_RefcycPerReqDeliveryPre, v.cursor[0]},
      {Fd::TtuCur1Cntl0_RefcycPerReqDelivery, Fd::TtuCur1Cntl0_QosLevelFixed, Fd::TtuCur1Cntl0_QosRampDisable,
       Fd::TtuCur1Cntl0_UrgentForceValue, Fd::TtuCur1Cntl0_UrgentForceEn, Fd::TtuCur1Cntl1_RefcycPerReqDeliveryPre, v.cursor[1]},
  };
  for (const Requestor& r : requestors) {
    e->add(r.delivery, r.value.refcyc_per_req_delivery);
    e->add(r.fixed, r.value.qos_level_fixed);
    e->add(r.ramp, r.value.qos_ramp_disable ? 1 : 0);
    e->add(r.force_value, r.value.urgent_force_value ? 1 : 0);
    e->add(r.force_enable, r.value.urgent_force_enable ? 1 : 0);
    e->add(r.pre, r.value.refcyc_per_req_delivery_pre);
  }
  const AmdDisplayRequestSize& l = v.luma;
  e->add(Fd::DchubpReqSizeConfig_SwathHeight, l.swath_height);
  e->add(Fd::DchubpReqSizeConfig_PteRowHeightLinear, l.pte_row_height_linear);
  e->add(Fd::DchubpReqSizeConfig_ChunkSize, l.chunk_size);
  e->add(Fd::DchubpReqSizeConfig_MinChunkSize, l.min_chunk_size);
  e->add(Fd::DchubpReqSizeConfig_MetaChunkSize, l.meta_chunk_size);
  e->add(Fd::DchubpReqSizeConfig_MinMetaChunkSize, l.min_meta_chunk_size);
  e->add(Fd::DchubpReqSizeConfig_DpteGroupSize, l.dpte_group_size);
  e->add(Fd::DchubpReqSizeConfig_MpteGroupSize, l.mpte_group_size);
  e->add(Fd::DchubpReqSizeConfig_VmGroupSize, l.vm_group_size);
  const AmdDisplayRequestSize& c = v.chroma;
  e->add(Fd::DchubpReqSizeConfigC_SwathHeightC, c.swath_height);
  e->add(Fd::DchubpReqSizeConfigC_PteRowHeightLinearC, c.pte_row_height_linear);
  e->add(Fd::DchubpReqSizeConfigC_ChunkSizeC, c.chunk_size);
  e->add(Fd::DchubpReqSizeConfigC_MinChunkSizeC, c.min_chunk_size);
  e->add(Fd::DchubpReqSizeConfigC_MetaChunkSizeC, c.meta_chunk_size);
  e->add(Fd::DchubpReqSizeConfigC_MinMetaChunkSizeC, c.min_meta_chunk_size);
  e->add(Fd::DchubpReqSizeConfigC_DpteGroupSizeC, c.dpte_group_size);
  e->add(Fd::DchubpReqSizeConfigC_MpteGroupSizeC, c.mpte_group_size);
}

}  // namespace

AmdDisplayStatus amd_display_program_dlg_ttu(AmdDisplayRegisterMap& registers, uint32_t pipe, const AmdDisplayDlgTtu& values) {
  if (!registers.has(R::DlgDstDimensions, pipe)) [[unlikely]] return S::BadArgument;
  if (values.chroma.vm_group_size != 0) [[unlikely]] return S::NotSupported;   // VM_GROUP_SIZE has no chroma field
  Entries all;
  collect(values, &all);
  // Validate everything first; keep the fields this version has.
  Entries present;
  for (uint32_t i = 0; i < all.count; ++i) {
    const AmdFieldValue& f = all.items[i];
    if (!registers.has_field(f.field)) {
      if (f.value != 0) [[unlikely]] return S::NotSupported;
      continue;
    }
    if (!amd_fits(registers, f.field, f.value)) [[unlikely]] return S::BadArgument;
    if (!registers.has(kAmdDisplayFieldRegister[uint32_t(f.field)], pipe)) {
      if (f.value != 0) [[unlikely]] return S::NotSupported;   // a register this pipe lacks
      continue;
    }
    present.add(f.field, f.value);
  }
  // Write runs of one register, at most four fields per update.
  uint32_t i = 0;
  while (i < present.count) {
    const AmdDisplayReg reg = kAmdDisplayFieldRegister[uint32_t(present.items[i].field)];
    uint32_t n = 1;
    while (i + n < present.count && n < kFieldsPerUpdate && kAmdDisplayFieldRegister[uint32_t(present.items[i + n].field)] == reg) ++n;
    if (!registers.update(reg, pipe, &present.items[i], n)) [[unlikely]] return S::MissingRegister;
    i += n;
  }
  return S::Ok;
}

}  // namespace hardware::amd_display
