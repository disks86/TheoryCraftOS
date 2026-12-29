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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kFlushDwords = 4;
constexpr uint32_t kBsdOffsetLimit = 1u << 29;   // DW2 28:0

constexpr bool address_ok(uint64_t address) { return address < kAddressLimit && (address & 63u) == 0; }
constexpr bool mocs_ok(uint8_t mocs) { return mocs < 0x80; }
constexpr bool qp_offset_ok(int8_t v) { return v >= -12 && v <= 12; }
constexpr bool deblock_offset_ok(int8_t v) { return v >= -6 && v <= 6; }

void emit_address64(IntelMemCommandWriter& w, uint64_t address) {
  (void)w.emit(static_cast<uint32_t>(address));
  (void)w.emit(static_cast<uint32_t>(address >> 32) & 0xffffu);
}

constexpr bool field_picture(const Gen8AvcPicture& p) { return p.structure != Gen8AvcStructure::Frame; }
constexpr bool mbaff_frame(const Gen8AvcPicture& p) { return p.mb_adaptive_frame_field && !field_picture(p); }

bool picture_ok(const Gen8AvcPicture& p) {
  const bool structure_ok = p.structure == Gen8AvcStructure::Frame || p.structure == Gen8AvcStructure::TopField ||
                            p.structure == Gen8AvcStructure::BottomField;
  // H.264 7.4.2.1.1: a stream with field or MBAFF coding has frames of two fields (FrameHeightInMbs = 2 x PicHeightInMapUnits), and
  // mb_adaptive_frame_field_flag exists only without frame_mbs_only.
  const bool coding_ok = p.frame_mbs_only ? (!field_picture(p) && !p.mb_adaptive_frame_field) : (p.height_mbs % 2 == 0);
  return structure_ok && coding_ok && p.width_mbs - 1 < kGen8MfxMaxMbs && p.height_mbs - 1 < kGen8MfxMaxMbs &&
         qp_offset_ok(p.chroma_qp_offset) && qp_offset_ok(p.second_chroma_qp_offset) && p.weighted_bipred_idc <= 2 &&
         p.chroma_format_idc <= 1;
}

bool encode_ok(const Gen8AvcImgEncode& e) {
  return e.trellis_rounding <= 6 && e.min_frame_size_units <= 3 && e.inter_mb_max_size < (1u << 12) && e.intra_mb_max_size < (1u << 12) &&
         e.frame_bitrate_max < (1u << 14) && e.frame_bitrate_min < (1u << 14) && e.frame_bitrate_max_delta < (1u << 15) &&
         e.frame_bitrate_min_delta < (1u << 15) && e.num_ref_frames < 32 && e.active_refs_l1 < 64 && e.active_refs_l0 < 64 &&
         e.initial_qp <= 51 && e.log2_max_poc_lsb_minus4 <= 12 && e.log2_max_frame_num_minus4 <= 12 && e.num_slice_groups_minus1 < 8 &&
         e.slice_group_map_type < 8 && e.pic_order_cnt_type <= 2 && e.max_view_idx_l1 < 16 && e.max_view_idx_l0 < 16 &&
         e.current_view_id < (1u << 10);
}

// The picture's macroblock units that first_mb_in_slice counts: macroblocks, or pairs in an MBAFF frame.
uint32_t picture_units(const Gen8AvcPicture& p) {
  return p.width_mbs * gen8_avc_picture_rows(p) / (mbaff_frame(p) ? 2u : 1u);
}

// The slice's coding parameters (what MFX_AVC_SLICE_STATE carries).
bool slice_params_ok(const Gen8AvcPicture& p, const Gen8AvcSlice& s) {
  const uint32_t type = static_cast<uint32_t>(s.type);
  if (type > 2 || s.luma_log2_weight_denom > 7 || s.chroma_log2_weight_denom > 7 || s.disable_deblocking_filter_idc > 2 ||
      s.cabac_init_idc > 2 || s.qp > 51 || !deblock_offset_ok(s.alpha_c0_offset_div2) || !deblock_offset_ok(s.beta_offset_div2) ||
      s.first_mb_in_slice >= picture_units(p)) [[unlikely]]
    return false;
  // The lists the slice uses hold 1 to 32 entries (7.4.3).
  const bool uses_l0 = s.type != Gen8AvcSliceType::I, uses_l1 = s.type == Gen8AvcSliceType::B;
  if ((uses_l0 && s.num_ref_idx_l0 - 1u >= 32u) || (uses_l1 && s.num_ref_idx_l1 - 1u >= 32u)) [[unlikely]] return false;
  for (const auto& list : s.ref_list)
    for (uint8_t e : list)
      if (e != kGen8AvcRefUnused && (e & 0x80u) != 0) [[unlikely]] return false;
  return true;
}

// The parameters and the slice's data in the bitstream (what MFD_AVC_BSD_OBJECT carries).
bool slice_ok(const Gen8AvcPicture& p, const Gen8AvcSlice& s) {
  if (!slice_params_ok(p, s)) [[unlikely]] return false;
  // The slice data in the indirect object; the first macroblock's byte inside it and in DW4's 16 bits.
  const uint32_t first_byte = (s.header_bits + (p.cabac ? 7u : 0u)) >> 3;
  if (s.size == 0 || s.offset >= kBsdOffsetLimit || first_byte > s.size || first_byte > 0xffffu) [[unlikely]] return false;
  return true;
}

bool explicit_l0(const Gen8AvcPicture& p, const Gen8AvcSlice& s) {
  return (s.type == Gen8AvcSliceType::P && p.weighted_pred) || (s.type == Gen8AvcSliceType::B && p.weighted_bipred_idc == 1);
}
bool explicit_l1(const Gen8AvcPicture& p, const Gen8AvcSlice& s) { return s.type == Gen8AvcSliceType::B && p.weighted_bipred_idc == 1; }
uint32_t lists_used(const Gen8AvcSlice& s) { return s.type == Gen8AvcSliceType::I ? 0u : s.type == Gen8AvcSliceType::P ? 1u : 2u; }

bool weights_ok(const Gen8AvcPicture& p, const Gen8AvcSlice& s) {
  return (!explicit_l0(p, s) || s.weights[0] != nullptr) && (!explicit_l1(p, s) || s.weights[1] != nullptr);
}

uint32_t slice_dwords(const Gen8AvcPicture& p, const Gen8AvcSlice& s) {
  return cmd::kMfxAvcDirectmodeStateLength + lists_used(s) * cmd::kMfxAvcRefIdxStateLength +
         ((explicit_l0(p, s) ? 1u : 0u) + (explicit_l1(p, s) ? 1u : 0u)) * cmd::kMfxAvcWeightoffsetStateLength +
         cmd::kMfxAvcSliceStateLength + cmd::kMfdAvcBsdObjectLength;
}

}  // namespace

// ---------------------------------------------------------------- picture state

MemStatus gen8_mfx_avc_img_state(IntelMemCommandWriter& w, const Gen8AvcPicture& p, const Gen8AvcImgEncode* encode) {
  if (!picture_ok(p) || (encode != nullptr && !encode_ok(*encode))) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcImgStateLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t rows = gen8_avc_picture_rows(p);
  const Gen8AvcImgEncode zero;
  const Gen8AvcImgEncode& e = encode != nullptr ? *encode : zero;
  const uint32_t dw3 = ((static_cast<uint32_t>(p.second_chroma_qp_offset) & 0x1fu) << 24) |
                       ((static_cast<uint32_t>(p.chroma_qp_offset) & 0x1fu) << 16) | (uint32_t{p.weighted_pred} << 12) |
                       (uint32_t{p.weighted_bipred_idc} << 10) | (static_cast<uint32_t>(p.structure) << 8);
  const uint32_t dw4 = (uint32_t{e.min_frame_size} << 16) | (uint32_t{e.mb_stat_enabled} << 15) | (uint32_t{e.mv_unpacked} << 12) |
                       (uint32_t{p.chroma_format_idc} << 10) | (uint32_t{e.mb_mv_format_follow} << 8) | (uint32_t{p.cabac} << 7) |
                       (uint32_t{!p.reference} << 6) | (uint32_t{p.constrained_intra_pred} << 5) | (uint32_t{p.direct_8x8_inference} << 4) |
                       (uint32_t{p.transform_8x8} << 3) | (uint32_t{p.frame_mbs_only} << 2) | (uint32_t{mbaff_frame(p)} << 1) |
                       uint32_t{field_picture(p)};
  const uint32_t dw5 = (uint32_t{e.trellis_quantization} << 31) | (uint32_t{e.trellis_rounding} << 28) |
                       (uint32_t{e.trellis_chroma_disable} << 27) | (uint32_t{e.non_first_pass} << 16) | (uint32_t{e.min_frame_size_units} << 10) |
                       (uint32_t{e.mb_rate_control} << 9) | (uint32_t{e.force_ipcm_mask} << 7) | (uint32_t{e.frame_size_under_mask} << 3) |
                       (uint32_t{e.frame_size_over_mask} << 2) | (uint32_t{e.inter_mb_max_size_mask} << 1) | uint32_t{e.intra_mb_max_size_mask};
  const auto bytes = [](const uint8_t (&v)[4]) {
    return uint32_t{v[0]} | (uint32_t{v[1]} << 8) | (uint32_t{v[2]} << 16) | (uint32_t{v[3]} << 24);
  };
  (void)w.emit(cmd::kMfxAvcImgState);
  (void)w.emit(p.width_mbs * rows - 1);
  (void)w.emit(((rows - 1) << 16) | (p.width_mbs - 1));
  (void)w.emit(dw3);
  (void)w.emit(dw4);
  (void)w.emit(dw5);
  (void)w.emit((uint32_t{e.inter_mb_max_size} << 16) | e.intra_mb_max_size);
  (void)w.emit(uint32_t{e.top_mb_trans_8x8});
  (void)w.emit(bytes(e.slice_delta_qp_max));
  (void)w.emit(bytes(e.slice_delta_qp_min));
  (void)w.emit((uint32_t{e.frame_bitrate_max_kilobytes} << 31) | (uint32_t{e.frame_bitrate_max_new_mode} << 30) |
               (uint32_t{e.frame_bitrate_max} << 16) | (uint32_t{e.frame_bitrate_min_kilobytes} << 15) |
               (uint32_t{e.frame_bitrate_min_new_mode} << 14) | e.frame_bitrate_min);
  (void)w.emit((uint32_t{e.slice_stats_stream_out} << 31) | (uint32_t{e.frame_bitrate_max_delta} << 16) | e.frame_bitrate_min_delta);
  (void)w.emit(0u);   // DW12: no field in the companion
  (void)w.emit((uint32_t{e.mmco5} << 29) | (uint32_t{e.num_ref_frames} << 24) | (uint32_t{e.active_refs_l1} << 16) |
               (uint32_t{e.active_refs_l0} << 8) | e.initial_qp);
  (void)w.emit((uint32_t{e.log2_max_poc_lsb_minus4} << 24) | (uint32_t{e.log2_max_frame_num_minus4} << 16) |
               (uint32_t{e.deblocking_filter_control_present} << 15) | (uint32_t{e.num_slice_groups_minus1} << 12) |
               (uint32_t{e.redundant_pic_cnt_present} << 11) | (uint32_t{e.slice_group_map_type} << 8) | (uint32_t{e.pic_order_cnt_type} << 2) |
               (uint32_t{e.delta_pic_order_always_zero} << 1) | uint32_t{e.pic_order_present});
  (void)w.emit((uint32_t{e.frame_num} << 16) | e.slice_group_change_rate);
  (void)w.emit((uint32_t{e.inter_view_order_disable} << 31) | (uint32_t{e.max_view_idx_l1} << 18) | (uint32_t{e.max_view_idx_l0} << 12) |
               e.current_view_id);
  return MemStatus::Ok;
}

void gen8_avc_flat_scaling_lists(Gen8AvcScalingLists* lists) {
  if (lists == nullptr) [[unlikely]] return;
  for (auto& list : lists->list4x4)
    for (uint8_t& v : list) v = 16;
  for (auto& list : lists->list8x8)
    for (uint8_t& v : list) v = 16;
}

MemStatus gen8_mfx_avc_qm(IntelMemCommandWriter& w, const Gen8AvcScalingLists& lists, bool transform_8x8) {
  if (!w.room(cmd::kMfxQmStateLength * (transform_8x8 ? 4u : 2u))) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t type = 0; type < 2; ++type) {
    uint8_t matrix[48];
    for (uint32_t c = 0; c < 3; ++c)
      for (uint32_t i = 0; i < 16; ++i) matrix[c * 16 + i] = lists.list4x4[type * 3 + c][i];
    (void)gen8_mfx_qm_state(w, type, ConstByteView(matrix, sizeof(matrix)));
  }
  if (transform_8x8)
    for (uint32_t k = 0; k < 2; ++k) (void)gen8_mfx_qm_state(w, 2 + k, ConstByteView(lists.list8x8[k], 64));
  return MemStatus::Ok;
}

MemStatus gen8_mfd_avc_picid_state(IntelMemCommandWriter& w, bool remapping, const uint16_t (&ids)[16]) {
  if (!w.room(cmd::kMfdAvcPicidStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfdAvcPicidState);
  (void)w.emit(remapping ? 0u : 1u);
  for (uint32_t i = 0; i < 16; i += 2) (void)w.emit(uint32_t{ids[i]} | (uint32_t{ids[i + 1]} << 16));
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- slice state

MemStatus gen8_mfx_avc_directmode_state(IntelMemCommandWriter& w, const Gen8AvcDirectMode& d) {
  for (uint64_t r : d.references)
    if (!address_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  if (!address_ok(d.current) || !mocs_ok(d.references_mocs) || !mocs_ok(d.current_mocs)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcDirectmodeStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxAvcDirectmodeState);
  for (uint64_t r : d.references) emit_address64(w, r);
  (void)w.emit(d.references_mocs);
  emit_address64(w, d.current);
  (void)w.emit(d.current_mocs);
  for (const auto& poc : d.poc) {
    (void)w.emit(static_cast<uint32_t>(poc[0]));
    (void)w.emit(static_cast<uint32_t>(poc[1]));
  }
  (void)w.emit(static_cast<uint32_t>(d.current_poc[0]));
  (void)w.emit(static_cast<uint32_t>(d.current_poc[1]));
  return MemStatus::Ok;
}

MemStatus gen8_mfx_avc_ref_idx_state(IntelMemCommandWriter& w, uint32_t list, const uint8_t (&entries)[32]) {
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  for (uint8_t e : entries)
    if (e != kGen8AvcRefUnused && (e & 0x80u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcRefIdxStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxAvcRefIdxState);
  (void)w.emit(list);
  for (uint32_t i = 0; i < 32; i += 4)
    (void)w.emit(uint32_t{entries[i]} | (uint32_t{entries[i + 1]} << 8) | (uint32_t{entries[i + 2]} << 16) | (uint32_t{entries[i + 3]} << 24));
  return MemStatus::Ok;
}

MemStatus gen8_mfx_avc_weightoffset_state(IntelMemCommandWriter& w, uint32_t list, const Gen8AvcWeightTable& t) {
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcWeightoffsetStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxAvcWeightoffsetState);
  (void)w.emit(list);
  for (const auto& entry : t.entries)
    for (uint32_t k = 0; k < 6; k += 2)
      (void)w.emit((static_cast<uint32_t>(static_cast<uint16_t>(entry[k]))) | (static_cast<uint32_t>(static_cast<uint16_t>(entry[k + 1])) << 16));
  return MemStatus::Ok;
}

bool gen8_avc_slice_type(uint32_t h264_slice_type, Gen8AvcSliceType* out) {
  // 7.4.3 Table 7-6: 0 P, 1 B, 2 I, 3 SP, 4 SI; 5 to 9 the same with every slice of the picture of that type.
  constexpr Gen8AvcSliceType kMap[5] = {Gen8AvcSliceType::P, Gen8AvcSliceType::B, Gen8AvcSliceType::I, Gen8AvcSliceType::P,
                                        Gen8AvcSliceType::I};
  if (out == nullptr || h264_slice_type > 9) [[unlikely]] return false;
  *out = kMap[h264_slice_type % 5];
  return true;
}

Gen8AvcPosition gen8_avc_slice_position(const Gen8AvcPicture& p, uint32_t first_mb_in_slice) {
  if (p.width_mbs == 0) [[unlikely]] return {};
  Gen8AvcPosition pos;
  pos.column = first_mb_in_slice % p.width_mbs;
  pos.row = (first_mb_in_slice / p.width_mbs) << (mbaff_frame(p) ? 1 : 0);
  return pos;
}

uint32_t gen8_avc_picture_rows(const Gen8AvcPicture& p) { return field_picture(p) ? p.height_mbs / 2 : p.height_mbs; }

namespace {
bool slice_encode_ok(const Gen8AvcSliceEncode& e) {
  bool ok = e.rc_trigger_mode <= 2 && e.rc_stable_tolerance < 16 && e.slice_id < 16 && e.stream_id < 4 && e.pak_bse_offset < (1u << 29) &&
            e.shrink_resistance < 16 && e.shrink_init < 16 && e.grow_resistance < 16 && e.grow_init < 16 && e.round_inter < 8 &&
            e.round_intra < 8;
  for (uint8_t c : e.correct) ok &= c < 16;
  for (uint8_t c : e.clamp) ok &= c < 16;
  return ok;
}
uint32_t nibbles(const uint8_t* v, uint32_t count) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < count; ++i) out |= uint32_t{v[i]} << (4 * i);
  return out;
}
}  // namespace

MemStatus gen8_mfx_avc_slice_state(IntelMemCommandWriter& w, const Gen8AvcPicture& p, const Gen8AvcSlice& s, Gen8AvcPosition next, bool last,
                                   const Gen8AvcSliceEncode* encode) {
  if (!picture_ok(p) || !slice_params_ok(p, s) || (encode != nullptr && !slice_encode_ok(*encode))) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t rows = gen8_avc_picture_rows(p);
  const Gen8AvcPosition first = gen8_avc_slice_position(p, s.first_mb_in_slice);
  // The next position is after this slice's start, at most the picture end (row = rows, column 0).
  const bool next_ok = next.column < p.width_mbs && (next.row < rows || (next.row == rows && next.column == 0)) &&
                       next.row * p.width_mbs + next.column > first.row * p.width_mbs + first.column;
  if (!next_ok) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcSliceStateLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t l0 = s.type == Gen8AvcSliceType::I ? 0u : s.num_ref_idx_l0;
  const uint32_t l1 = s.type == Gen8AvcSliceType::B ? s.num_ref_idx_l1 : 0u;
  (void)w.emit(cmd::kMfxAvcSliceState);
  (void)w.emit(static_cast<uint32_t>(s.type));
  (void)w.emit((l1 << 24) | (l0 << 16) | (uint32_t{s.chroma_log2_weight_denom} << 8) | s.luma_log2_weight_denom);
  (void)w.emit((uint32_t{s.direct_spatial_mv_pred} << 29) | (uint32_t{s.disable_deblocking_filter_idc} << 27) | (uint32_t{s.cabac_init_idc} << 24) |
               (uint32_t{s.qp} << 16) | ((static_cast<uint32_t>(s.beta_offset_div2) & 0xfu) << 8) |
               (static_cast<uint32_t>(s.alpha_c0_offset_div2) & 0xfu));
  (void)w.emit((first.row << 24) | (first.column << 16) | s.first_mb_in_slice);
  (void)w.emit((next.row << 16) | next.column);
  const Gen8AvcSliceEncode zero;
  const Gen8AvcSliceEncode& e = encode != nullptr ? *encode : zero;
  (void)w.emit((uint32_t{e.rate_control_counter} << 31) | (uint32_t{e.reset_rate_control_counter} << 30) | (uint32_t{e.rc_trigger_mode} << 28) |
               (uint32_t{e.rc_stable_tolerance} << 24) | (uint32_t{e.rc_panic} << 23) | (uint32_t{e.rc_panic_cbp} << 22) |
               (uint32_t{e.direct_conversion_disable} << 21) | (uint32_t{e.skip_conversion_disable} << 20) | (last ? 1u << 19 : 0u) |
               (uint32_t{e.header_insertion} << 17) | (uint32_t{e.slice_data_insertion} << 16) | (uint32_t{e.tail_insertion} << 15) |
               (uint32_t{e.emulation_byte_insert} << 13) | (uint32_t{e.cabac_zero_word_insert} << 12) | (uint32_t{e.slice_id} << 4) |
               e.stream_id);
  (void)w.emit(e.pak_bse_offset);
  (void)w.emit((uint32_t{e.qp_max_negative} << 24) | (uint32_t{e.qp_max_positive} << 16) | (uint32_t{e.shrink_resistance} << 12) |
               (uint32_t{e.shrink_init} << 8) | (uint32_t{e.grow_resistance} << 4) | e.grow_init);
  (void)w.emit((uint32_t{e.round_inter_enable} << 31) | (uint32_t{e.round_inter} << 28) | (uint32_t{e.round_intra_enable} << 27) |
               (uint32_t{e.round_intra} << 24) | nibbles(e.correct, 6));
  (void)w.emit(nibbles(e.clamp, 8));
  return MemStatus::Ok;
}

MemStatus gen8_mfd_avc_bsd_object(IntelMemCommandWriter& w, const Gen8AvcPicture& p, const Gen8AvcSlice& s, bool last) {
  if (!picture_ok(p) || !slice_ok(p, s)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdAvcBsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  // CABAC slice data starts on a byte (cabac_alignment_one_bit): the byte rounded up, bit offset 0.
  const uint32_t byte = (s.header_bits + (p.cabac ? 7u : 0u)) >> 3;
  const uint32_t bit = p.cabac ? 0u : s.header_bits & 7u;
  (void)w.emit(cmd::kMfdAvcBsdObject);
  (void)w.emit(s.size);
  (void)w.emit(s.offset);
  (void)w.emit(0u);
  (void)w.emit((byte << 16) | (1u << 7) | (last ? 1u << 3 : 0u) | bit);
  (void)w.emit(0u);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_avc_phantom_slice(IntelMemCommandWriter& w, const Gen8AvcPicture& p, Gen8AvcPosition first) {
  if (!picture_ok(p) || first.column >= p.width_mbs || first.row >= gen8_avc_picture_rows(p) || (first.row == 0 && first.column == 0)) [[unlikely]]
    return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxAvcSliceStateLength + cmd::kMfdAvcBsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxAvcSliceState);
  for (uint32_t i = 1; i <= 3; ++i) (void)w.emit(0u);   // a P slice of QP 0 at macroblock 0 (the hardware conceals it)
  (void)w.emit(0u);
  (void)w.emit((first.row << 16) | first.column);
  for (uint32_t i = 6; i < cmd::kMfxAvcSliceStateLength; ++i) (void)w.emit(0u);
  (void)w.emit(cmd::kMfdAvcBsdObject);
  for (uint32_t i = 1; i < cmd::kMfdAvcBsdObjectLength; ++i) (void)w.emit(0u);   // no data
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- picture

namespace {

struct AvcPlan {
  Gen8MfxPipeMode mode;
  Gen8MfxPipeBuffers buffers;
  Gen8MfxIndirect indirect;
  Gen8MfxBspBuffers bsp;
  Gen8AvcDirectMode direct;
  bool phantom = false;
  uint64_t dwords = 0;
};

MemStatus plan_avc(const Gen8AvcDecode& d, AvcPlan* plan) {
  const Gen8AvcPicture& p = d.picture;
  if (!picture_ok(p) || d.slices.empty() || d.output_address == 0 || d.direct.current == 0 || !mocs_ok(d.references_mocs)) [[unlikely]]
    return MemStatus::BadArgument;
  // The slices in order, each acceptable, with the weight tables its prediction needs.
  bool post_deblocking = false;
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const Gen8AvcSlice& s = d.slices[i];
    if (!slice_ok(p, s) || !weights_ok(p, s) || (i != 0 && s.first_mb_in_slice <= d.slices[i - 1].first_mb_in_slice)) [[unlikely]]
      return MemStatus::BadArgument;
    post_deblocking |= s.disable_deblocking_filter_idc != 1;
  }
  plan->mode.standard = Gen8MfxStandard::Avc;
  plan->mode.post_deblocking_output = post_deblocking;
  plan->mode.pre_deblocking_output = !post_deblocking;
  plan->buffers.pre_deblocking.address = d.output_address;
  plan->buffers.post_deblocking.address = d.output_address;   // 13.1 step 4: both at the picture, one enabled
  plan->buffers.intra_row.address = d.intra_row;
  plan->buffers.deblocking_row.address = d.deblocking_row;
  uint64_t fill = d.output_address;
  for (uint64_t r : d.references)
    if (r != 0) {
      fill = r;
      break;
    }
  for (uint32_t r = 0; r < 16; ++r) plan->buffers.references[r] = d.references[r] != 0 ? d.references[r] : fill;
  plan->buffers.references_mocs = d.references_mocs;
  plan->indirect.bitstream = d.bitstream;
  plan->indirect.bitstream_end = d.bitstream_end;
  plan->bsp.bsd_mpc_row.address = d.bsd_mpc_row;
  plan->bsp.mpr_row.address = d.mpr_row;
  plan->direct = d.direct;
  for (uint64_t& r : plan->direct.references) r = r != 0 ? r : d.direct.current;
  plan->phantom = d.slices[0].first_mb_in_slice != 0;

  // Everything the common commands refuse, through dry runs into a scratch writer before the real one is touched.
  const auto dry = [](auto&& emit) {
    uint32_t space[cmd::kMfxAvcDirectmodeStateLength];
    IntelMemCommandWriter probe{ArrayView<uint32_t>(space)};
    return emit(probe);
  };
  MemStatus s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_surface_state(probe, d.output); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_pipe_buf_addr_state(probe, plan->buffers); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_ind_obj_base_addr_state(probe, plan->indirect); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_bsp_buf_base_addr_state(probe, plan->bsp); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_avc_directmode_state(probe, plan->direct); });
  if (s != MemStatus::Ok) [[unlikely]] return s;

  uint64_t dwords = 2 * kFlushDwords + cmd::kMfxPipeModeSelectLength + cmd::kMfxSurfaceStateLength + cmd::kMfxPipeBufAddrStateLength +
                    cmd::kMfxIndObjBaseAddrStateLength + cmd::kMfxBspBufBaseAddrStateLength +
                    cmd::kMfxQmStateLength * (p.transform_8x8 ? 4u : 2u) + cmd::kMfdAvcPicidStateLength + cmd::kMfxAvcImgStateLength;
  if (plan->phantom) dwords += cmd::kMfxAvcSliceStateLength + cmd::kMfdAvcBsdObjectLength;
  for (const Gen8AvcSlice& slice : d.slices) dwords += slice_dwords(p, slice);
  plan->dwords = dwords;
  return MemStatus::Ok;
}

}  // namespace

uint64_t gen8_mfx_avc_picture_dwords(const Gen8AvcDecode& d) {
  AvcPlan plan;
  return plan_avc(d, &plan) == MemStatus::Ok ? plan.dwords : 0;
}

MemStatus gen8_mfx_avc_picture(IntelMemCommandWriter& w, const Gen8AvcDecode& d) {
  AvcPlan plan;
  const MemStatus planned = plan_avc(d, &plan);
  if (planned != MemStatus::Ok) [[unlikely]] return planned;
  if (!w.room(plan.dwords)) [[unlikely]] return MemStatus::NoSpace;
  const Gen8AvcPicture& p = d.picture;
  Gen8AvcScalingLists flat;
  const Gen8AvcScalingLists* lists = d.scaling;
  if (lists == nullptr) {
    gen8_avc_flat_scaling_lists(&flat);
    lists = &flat;
  }

  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, plan.mode);
  (void)gen8_mfx_surface_state(w, d.output);
  (void)gen8_mfx_pipe_buf_addr_state(w, plan.buffers);
  (void)gen8_mfx_ind_obj_base_addr_state(w, plan.indirect);
  (void)gen8_mfx_bsp_buf_base_addr_state(w, plan.bsp);
  (void)gen8_mfx_avc_qm(w, *lists, p.transform_8x8);
  (void)gen8_mfd_avc_picid_state(w, d.picture_id_remapping, d.picture_ids);
  (void)gen8_mfx_avc_img_state(w, p, nullptr);
  if (plan.phantom) (void)gen8_mfx_avc_phantom_slice(w, p, gen8_avc_slice_position(p, d.slices[0].first_mb_in_slice));
  const Gen8AvcPosition end{0, gen8_avc_picture_rows(p)};
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const Gen8AvcSlice& s = d.slices[i];
    const bool last = i + 1 == d.slices.size();
    (void)gen8_mfx_avc_directmode_state(w, plan.direct);
    for (uint32_t list = 0; list < lists_used(s); ++list) (void)gen8_mfx_avc_ref_idx_state(w, list, s.ref_list[list]);
    if (explicit_l0(p, s)) (void)gen8_mfx_avc_weightoffset_state(w, 0, *s.weights[0]);
    if (explicit_l1(p, s)) (void)gen8_mfx_avc_weightoffset_state(w, 1, *s.weights[1]);
    (void)gen8_mfx_avc_slice_state(w, p, s, last ? end : gen8_avc_slice_position(p, d.slices[i + 1].first_mb_in_slice), last);
    (void)gen8_mfd_avc_bsd_object(w, p, s, last);
  }
  (void)gen8_mfx_flush(w, false);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace hardware::intel_gen8
