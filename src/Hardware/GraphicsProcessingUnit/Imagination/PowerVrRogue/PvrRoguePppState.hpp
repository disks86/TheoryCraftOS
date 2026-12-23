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

// The PPP (TA) state block of a PowerVR Rogue geometry job (docs/Hardware/Imagination/PowerVrRogue.md section 11, "PPP state block"; word
// layouts in PowerVrRogue.ControlStream.md, ppp.xml): STATE_HEADER, whose pres_* bits say which words follow, then the present words in the
// order of the document's table, at most 31 dwords in all. A VDM PPP_STATE_UPDATE block points at it.
//
// The words of the ISP, PDS, varying, output-select, PPP-control and stream-out groups are packed by the caller with the csb::set helpers and
// handed over as dwords; the header, the order, the presence rules and the derived values (viewport transform words, Mesa's W clamp) are here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueControlStream.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kPppStateMaxWords = 31;
// Mesa's WCLAMP value: 1e-13f.
inline constexpr uint32_t kPppWclampMesa = 0x29E12E13;

// A viewport as binary32 bit patterns.
struct PppViewport {
  uint32_t x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 0;
};
// The six transform words, in block order: a0, m0, a1, m1, a2, m2 (m0 = w / 2, a0 = x + w / 2, m1 = h / 2, a1 = y + h / 2,
// m2 = maxDepth - minDepth, a2 = minDepth), each rounded once as float arithmetic would.
struct PppViewportWords {
  uint32_t a0 = 0, m0 = 0, a1 = 0, m1 = 0, a2 = 0, m2 = 0;
};
PppViewportWords ppp_viewport_words(const PppViewport& viewport);

struct PppState {
  bool ispctl_present = false;        // STATE_ISPCTL; requires the front-face ISPA
  uint32_t ispctl = 0;
  bool ispa_front_present = false;
  uint32_t ispa_front = 0;
  bool ispb_front_present = false;
  uint32_t ispb_front = 0;
  bool ispa_back_present = false;
  uint32_t ispa_back = 0;
  bool ispb_back_present = false;
  uint32_t ispb_back = 0;
  bool dbsc_present = false;          // STATE_ISPDBSC
  uint16_t depth_bias_index = 0, scissor_index = 0;
  bool pds_state_ptr0_present = false;   // STATE_PDS_SHADERBASE, _TEXUNICODEBASE, _SIZEINFO1, _SIZEINFO2
  uint32_t pds_shaderbase = 0, pds_texunicodebase = 0, pds_sizeinfo1 = 0, pds_sizeinfo2 = 0;
  bool pds_varyingbase_present = false;
  uint32_t pds_varyingbase = 0;
  bool pds_texturedatabase_present = false;
  uint32_t pds_texturedatabase = 0;
  bool pds_uniformdatabase_present = false;
  uint32_t pds_uniformdatabase = 0;
  bool region_clip_present = false;
  uint32_t region_clip0 = 0, region_clip1 = 0;
  uint32_t viewport_count = 0;        // 0: no viewport words; at most 5 (1 + 5 * 6 = 31 dwords)
  PppViewportWords viewports[5];
  bool wclamp_present = false;
  uint32_t wclamp = kPppWclampMesa;
  bool output_select_present = false;
  uint32_t output_select = 0;
  bool varying_present[3] = {};
  uint32_t varying[3] = {};
  bool ppp_ctrl_present = false;
  uint32_t ppp_ctrl = 0;
  bool stream_out_size_present = false;
  uint32_t stream_out0 = 0;
  bool stream_out_program_present = false;
  uint32_t stream_out1 = 0, stream_out2 = 0;
};

// Writes the block into `out` (at least the block's size) and its length in dwords into `*words`. Invalid when a rule is broken (ISPCTL without
// the front ISPA, more viewports than fit, the block over 31 dwords, `out` too small); nothing is reported written then.
[[nodiscard]] CsStatus encode_ppp_state(const PppState& state, ArrayView<uint32_t> out, uint32_t* words);

}  // namespace hardware::pvr_rogue
