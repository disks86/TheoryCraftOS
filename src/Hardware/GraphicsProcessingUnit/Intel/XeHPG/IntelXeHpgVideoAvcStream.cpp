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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvcStream.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr int kMaxLog2 = 16;              // log2_max_frame_num and log2_max_pic_order_cnt_lsb: 4 to 16 (7.4.2.1.1)
constexpr int kStructureTop = 1, kStructureBottom = 2, kStructureFrame = 3;
constexpr int kParityFrame = 0, kParityBottom = 2;

bool in_range(int v, int low, int high) { return v >= low && v <= high; }

}  // namespace

XeHpgStatus avc_picture_from_stream(const h264::ParameterSets& sets, const h264::Sps& sps, const h264::Pps& pps,
                                    const h264::SliceHeader& first, int structure, int top_poc, int bottom_poc,
                                    AvcPictureParams* out) {
  if (!sps.valid || !pps.valid) [[unlikely]] return XeHpgStatus::BadArgument;
  // MFX decodes 4:2:0 and monochrome only, one slice group (the parser refuses FMO), and has no transform-bypass mode.
  if ((sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1) || pps.num_slice_groups != 1 || sps.qpprime_bypass) [[unlikely]]
    return XeHpgStatus::Unsupported;
  if (sps.mb_w < 1 || sps.mb_h < 1 || sps.mb_w > 0xffff || sps.mb_h > 0xffff) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(sps.log2_max_frame_num, 4, kMaxLog2) || !in_range(sps.log2_max_poc_lsb, 4, kMaxLog2) || !in_range(sps.poc_type, 0, 2))
    [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (!in_range(pps.num_ref_idx_default[0], 1, 32) || !in_range(pps.num_ref_idx_default[1], 1, 32) ||
      !in_range(pps.weighted_bipred_idc, 0, 2) || !in_range(pps.pic_init_qp, 0, 51) || !in_range(pps.chroma_qp_offset[0], -12, 12) ||
      !in_range(pps.chroma_qp_offset[1], -12, 12)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (structure != kStructureTop && structure != kStructureBottom && structure != kStructureFrame) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((structure == kStructureFrame) == first.field_pic || (structure == kStructureBottom) != (first.field_pic && first.bottom_field))
    [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (first.frame_num < 0 || first.frame_num >= (1 << sps.log2_max_frame_num)) [[unlikely]] return XeHpgStatus::BadArgument;

  AvcPictureParams p;
  p.width_mbs = static_cast<uint16_t>(sps.mb_w);
  p.height_mbs = static_cast<uint16_t>(sps.mb_h);
  p.chroma_format_idc = static_cast<uint8_t>(sps.chroma_format_idc);
  p.frame_mbs_only = sps.frame_mbs_only;
  p.mb_adaptive_frame_field = sps.mbaff;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.log2_max_frame_num_minus4 = static_cast<uint8_t>(sps.log2_max_frame_num - 4);
  p.pic_order_cnt_type = static_cast<uint8_t>(sps.poc_type);
  p.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint8_t>(sps.log2_max_poc_lsb - 4);
  p.delta_pic_order_always_zero = sps.delta_pic_order_always_zero;

  p.entropy_coding_mode = pps.cabac;
  p.bottom_field_pic_order_in_frame_present = pps.bottom_field_pic_order;
  p.num_slice_groups_minus1 = 0;
  p.slice_group_map_type = 0;
  p.slice_group_change_rate_minus1 = 0;
  p.num_ref_idx_l0_default_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[0] - 1);
  p.num_ref_idx_l1_default_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[1] - 1);
  p.weighted_pred = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint8_t>(pps.weighted_bipred_idc);
  p.pic_init_qp_minus26 = static_cast<int8_t>(pps.pic_init_qp - 26);
  p.chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[0]);
  p.second_chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[1]);
  p.deblocking_filter_control_present = pps.deblocking_control;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.redundant_pic_cnt_present = pps.redundant_pic_cnt_present;
  p.transform_8x8_mode = pps.transform_8x8;

  // 8.5.6: the lists in force (the PPS's, else the SPS's, with the fall-back rules), then in the order the bitstream codes them, which
  // is what MFX_QM_STATE's encoder takes (it turns them to raster order itself).
  uint8_t raster4[6][16], raster8[2][64];
  sets.effective_scaling(sps, pps, raster4, raster8);
  h264::ParameterSets::scaling_to_bitstream_order(raster4, raster8, p.scaling.list4x4, p.scaling.list8x8);

  p.structure = structure == kStructureFrame ? AvcPictureStructure::Frame
                : structure == kStructureTop ? AvcPictureStructure::TopField
                                             : AvcPictureStructure::BottomField;
  p.reference = first.nal_ref_idc != 0;
  p.frame_num = static_cast<uint16_t>(first.frame_num);
  p.top_poc = top_poc;
  p.bottom_poc = bottom_poc;
  p.deblocking = true;
  *out = p;
  return XeHpgStatus::Ok;
}

XeHpgStatus avc_frame_stores(ArrayView<const h264::PictureInfo* const> slots, const h264::PictureInfo& current, bool second_field,
                             ArrayView<const AvcSlotMemory> memory, ArrayView<AvcReference> frame_stores, AvcFrameStoreMap* map) {
  if (slots.size() > static_cast<uint64_t>(h264::kMaxPictures) || memory.size() != slots.size() || frame_stores.size() != kAvcFrameStores)
    [[unlikely]]
    return XeHpgStatus::BadArgument;
  AvcFrameStoreMap m;
  for (int8_t& s : m.store) s = kAvcNoFrameStore;
  AvcReference stores[kAvcFrameStores] = {};
  uint32_t used = 0;
  for (uint64_t i = 0; i < slots.size(); ++i) {
    const h264::PictureInfo* p = slots[i];
    if (p == nullptr || !p->in_use) continue;
    // The current picture is a reference to itself only as the second field of a frame whose first field is one (8.2.4.2.5).
    const bool is_current = p == &current;
    const bool referenced = p->field_ref[0] != 0 || p->field_ref[1] != 0;
    if (!referenced || (is_current && !second_field)) continue;
    if (used >= kAvcFrameStores) [[unlikely]] return XeHpgStatus::NoSpace;
    const AvcSlotMemory& mem = memory[i];
    if (mem.surface == 0 || mem.mv_buffer == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    AvcReference& r = stores[used];
    r.present = true;
    r.surface = mem.surface;
    r.mv_buffer = mem.mv_buffer;
    r.long_term = p->field_ref[0] == 2 || p->field_ref[1] == 2;
    r.top_used = p->field_ref[0] != 0;
    r.bottom_used = p->field_ref[1] != 0;
    r.top_poc = p->top_poc;
    r.bottom_poc = p->bottom_poc;
    m.store[i] = static_cast<int8_t>(used);
    ++used;
  }
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) frame_stores[i] = stores[i];
  *map = m;
  return XeHpgStatus::Ok;
}

XeHpgStatus avc_slice_from_stream(const h264::Pps& pps, const H264Slice& slice, const h264::Dpb& dpb, const AvcFrameStoreMap& map,
                                  uint64_t nal_base, AvcSliceParams* out) {
  const h264::SliceHeader& h = slice.header;
  if (h.type != h264::kSliceP && h.type != h264::kSliceB && h.type != h264::kSliceI) [[unlikely]] return XeHpgStatus::BadArgument;
  if (h.first_mb < 0 || !in_range(h.slice_qp, 0, 51) || !in_range(h.cabac_init_idc, 0, 2) || !in_range(h.disable_deblocking, 0, 2) ||
      !in_range(h.alpha_off, -12, 12) || !in_range(h.beta_off, -12, 12) || (h.alpha_off & 1) != 0 || (h.beta_off & 1) != 0 ||
      !in_range(h.luma_log2_denom, 0, 7) || !in_range(h.chroma_log2_denom, 0, 7)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // The slice NAL unit inside the bitstream buffer, and its first macroblock counted in the bytes as stored.
  uint64_t offset = 0;
  if (__builtin_add_overflow(nal_base, slice.nal_offset, &offset) || offset > UINT32_MAX || slice.nal_size == 0 ||
      slice.nal_size > UINT32_MAX) [[unlikely]]
    return XeHpgStatus::BadArgument;
  uint64_t bits = slice.data_bit_offset;
  if (pps.cabac) bits = (bits + 7) & ~uint64_t{7};   // cabac_alignment_one_bit: slice_data() starts on a byte (7.3.4)
  if (bits >= slice.nal_size * 8) [[unlikely]] return XeHpgStatus::BadArgument;

  AvcSliceParams s;
  s.slice_type = static_cast<uint8_t>(h.type);   // the parser keeps P, B, I (0 to 2): SP / SI streams are refused before
  s.first_mb_in_slice = static_cast<uint32_t>(h.first_mb);
  s.data_offset = static_cast<uint32_t>(offset);
  s.data_bytes = static_cast<uint32_t>(slice.nal_size);
  s.header_bits = static_cast<uint32_t>(bits);
  s.slice_qp_delta = static_cast<int8_t>(h.slice_qp - pps.pic_init_qp);
  s.cabac_init_idc = static_cast<uint8_t>(h.cabac_init_idc);
  s.disable_deblocking_filter_idc = static_cast<uint8_t>(h.disable_deblocking);
  s.slice_alpha_c0_offset_div2 = static_cast<int8_t>(h.alpha_off / 2);
  s.slice_beta_offset_div2 = static_cast<int8_t>(h.beta_off / 2);
  s.direct_spatial_mv_pred = h.direct_spatial_mv_pred;
  const int lists = h.type == h264::kSliceB ? 2 : h.type == h264::kSliceP ? 1 : 0;
  for (int l = 0; l < lists; ++l) {
    const int count = h.num_ref_idx[l];
    if (!in_range(count, 1, static_cast<int>(kAvcListEntries)) || dpb.ref_count(l) < count) [[unlikely]] return XeHpgStatus::BadArgument;
    for (int k = 0; k < count; ++k) {
      const h264::PictureInfo* r = dpb.ref(l, k);
      if (r == nullptr || r->slot < 0 || r->slot >= h264::kMaxPictures) [[unlikely]] return XeHpgStatus::BadArgument;
      const int8_t store = map.store[r->slot];
      if (store == kAvcNoFrameStore) [[unlikely]] return XeHpgStatus::BadArgument;
      const int parity = dpb.ref_parity(l, k);
      AvcRefPic& e = s.ref_list[l][k];
      e.slot = static_cast<uint8_t>(store);
      e.field = parity != kParityFrame;
      e.bottom = parity == kParityBottom;
    }
  }
  s.num_ref_idx_l0_active_minus1 = static_cast<uint8_t>(lists > 0 ? h.num_ref_idx[0] - 1 : 0);
  s.num_ref_idx_l1_active_minus1 = static_cast<uint8_t>(lists > 1 ? h.num_ref_idx[1] - 1 : 0);
  // Explicit weights (7.4.3.2): the parser keeps the inferred 2^denom / 0 of an entry whose flag is off, which is what the command wants.
  const bool explicit_weights = (pps.weighted_pred && h.type == h264::kSliceP) || (pps.weighted_bipred_idc == 1 && h.type == h264::kSliceB);
  if (explicit_weights) {
    s.luma_log2_weight_denom = static_cast<uint8_t>(h.luma_log2_denom);
    s.chroma_log2_weight_denom = static_cast<uint8_t>(h.chroma_log2_denom);
    for (int l = 0; l < lists; ++l) {
      for (int k = 0; k < h.num_ref_idx[l]; ++k) {
        const int values[3][2] = {{h.luma_weight[l][k], h.luma_offset[l][k]},
                                  {h.chroma_weight[l][k][0], h.chroma_offset[l][k][0]},
                                  {h.chroma_weight[l][k][1], h.chroma_offset[l][k][1]}};
        const bool coded[3] = {h.luma_weight_flag[l][k], h.chroma_weight_flag[l][k], h.chroma_weight_flag[l][k]};
        for (int c = 0; c < 3; ++c) {
          // 7.4.3.2: coded weights and offsets -128 to 127 (8-bit video); an entry without them has the inferred weight
          // 2^denom (up to 128) and offset 0.
          const int top = coded[c] ? 127 : 128;
          if (!in_range(values[c][0], -128, top) || !in_range(values[c][1], -128, 127)) [[unlikely]] return XeHpgStatus::BadArgument;
          s.weights[l][k][c][0] = static_cast<int16_t>(values[c][0]);
          s.weights[l][k][c][1] = static_cast<int16_t>(values[c][1]);
        }
      }
    }
  }
  *out = s;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
