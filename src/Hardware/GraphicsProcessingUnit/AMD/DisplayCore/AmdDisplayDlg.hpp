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

// The per-pipe DLG, TTU and request-size registers of docs/Hardware/AMD/DisplayCore.md 11.6 (HUBPREQ BLANK_OFFSET_0/1, DST_DIMENSIONS,
// DST_AFTER_SCALER, PREFETCH_SETTINGS(_C), VBLANK_PARAMETERS_0..6, FLIP_PARAMETERS_0..6, NOM_PARAMETERS_0..7, PER_LINE_DELIVERY(_PRE),
// REF_FREQ_TO_PIX_FREQ, DST_Y_DELTA_DRQ_LIMIT, DCN_TTU_QOS_WM, DCN_GLOBAL_TTU_CNTL, DCN_SURF0/1 and CUR0/1 TTU_CNTL0/1, and HUBP
// DCHUBP_REQ_SIZE_CONFIG(_C)), programmed from register values (time values in DCHUB reference cycles, line values with 2 fraction bits).
// DisplayCore.Dml.md does not give the prefetch, swath and request-sizing formulas that produce most of these values (its section 12,
// "the rest of the model"): the caller supplies them. The values this unit can derive are the MIN_TTU_VBLANK of a watermark (amd_dml_refcycles)
// and the DML2.1 global-sync keep-out (AmdDisplayDml.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// One requestor's TTU controls (surface 0/1 = luma/chroma, cursor 0/1).
struct AmdDisplayTtuRequestor {
  uint32_t refcyc_per_req_delivery = 0, refcyc_per_req_delivery_pre = 0;
  uint32_t qos_level_fixed = 0;        // DCN 1.0 to 4.x
  bool qos_ramp_disable = false;       // DCN 1.0 to 4.x
  bool urgent_force_enable = false, urgent_force_value = false;   // DCN 6.0
};
// DCHUBP_REQ_SIZE_CONFIG / _C codes.
struct AmdDisplayRequestSize {
  uint32_t swath_height = 0, pte_row_height_linear = 0, chunk_size = 0, min_chunk_size = 0, meta_chunk_size = 0, min_meta_chunk_size = 0;
  uint32_t dpte_group_size = 0, mpte_group_size = 0;
  uint32_t vm_group_size = 0;   // luma only
};
struct AmdDisplayDlgTtu {
  // DLG
  uint32_t refcyc_h_blank_end = 0, dlg_v_blank_end = 0, min_dst_y_next_start = 0, refcyc_per_htotal = 0;
  uint32_t refcyc_x_after_scaler = 0, dst_y_after_scaler = 0;
  uint32_t dst_y_prefetch = 0, vratio_prefetch = 0, vratio_prefetch_c = 0;
  bool force_disp_pref_to_vblank = false;   // DCN 4+
  uint32_t dst_y_per_vm_vblank = 0, dst_y_per_row_vblank = 0;
  uint32_t refcyc_per_pte_group_vblank_l = 0, refcyc_per_pte_group_vblank_c = 0;
  uint32_t refcyc_per_meta_chunk_vblank_l = 0, refcyc_per_meta_chunk_vblank_c = 0;
  uint32_t refcyc_per_vm_group_vblank = 0, refcyc_per_vm_req_vblank = 0;
  uint32_t dst_y_per_vm_flip = 0, dst_y_per_row_flip = 0;
  uint32_t refcyc_per_pte_group_flip_l = 0, refcyc_per_pte_group_flip_c = 0;
  uint32_t refcyc_per_meta_chunk_flip_l = 0, refcyc_per_meta_chunk_flip_c = 0;
  uint32_t refcyc_per_vm_group_flip = 0, refcyc_per_vm_req_flip = 0;
  uint32_t dst_y_per_pte_row_nom_l = 0, dst_y_per_pte_row_nom_c = 0;
  uint32_t refcyc_per_pte_group_nom_l = 0, refcyc_per_pte_group_nom_c = 0;
  uint32_t dst_y_per_meta_row_nom_l = 0, dst_y_per_meta_row_nom_c = 0;
  uint32_t refcyc_per_meta_chunk_nom_l = 0, refcyc_per_meta_chunk_nom_c = 0;
  uint32_t refcyc_per_line_delivery_pre_l = 0, refcyc_per_line_delivery_pre_c = 0;
  uint32_t refcyc_per_line_delivery_l = 0, refcyc_per_line_delivery_c = 0;
  uint32_t ref_freq_to_pix_freq = 0, dst_y_delta_drq_limit = 0;
  // TTU
  uint32_t qos_level_low_wm = 0, qos_level_high_wm = 0;
  uint32_t min_ttu_vblank = 0, qos_level_flip = 0;   // QoS_LEVEL_FLIP: DCN 1.0 to 4.x
  bool row_ttu_mode = false;
  bool pipe_in_flush_urgent = false, prq_mrq_flush_urgent = false;   // DCN 4.0.1+
  // DCN 6.0
  bool include_global_prefetch = false, sel_ttu_frac_urg_bw_prog_strategy = false, force_urgent_flip = false, force_urgent_vm_prefetch = false;
  AmdDisplayTtuRequestor surface[2], cursor[2];
  // Request sizes
  AmdDisplayRequestSize luma, chroma;
};

// Writes every field of `values` that the version has; a non-zero value for a field the version lacks is NotSupported, a value wider than
// its field BadArgument (both checked before anything is written); BadArgument for a pipe the version does not have.
[[nodiscard]] AmdDisplayStatus amd_display_program_dlg_ttu(AmdDisplayRegisterMap& registers, uint32_t pipe, const AmdDisplayDlgTtu& values);

}  // namespace hardware::amd_display
