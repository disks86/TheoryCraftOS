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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

const uint8_t kAvcZigzag4x4[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
const uint8_t kAvcZigzag8x8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

namespace {

namespace mat = st::memoryaddressattributes;
constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kBsdAddressLimit = 1u << 29;       // MFD_AVC_BSD_OBJECT Indirect BSD Data Start Address: bits 28:0
constexpr uint32_t kRefIdxDwords = vcmd::mfx_avc_ref_idx_state::kDwords;
constexpr uint32_t kWeightDwords = vcmd::mfx_avc_weightoffset_state::kDwords;
constexpr uint32_t kSliceDwords = vcmd::mfx_avc_slice_state::kDwords + vcmd::mfd_avc_bsd_object::kDwords;
constexpr uint8_t kSliceP = 0, kSliceB = 1, kSliceI = 2;
// MFX_QM_STATE "AVC" matrix select (the media driver's order: intra 4x4, inter 4x4, intra 8x8, inter 8x8).
constexpr uint32_t kQmIntra4x4 = 0, kQmInter4x4 = 1, kQmIntra8x8 = 2, kQmInter8x8 = 3;
// MFX_AVC_DIRECTMODE_STATE POC list: two per frame store, then the current picture's top and bottom.
constexpr uint32_t kPocCurrentTop = 2 * kAvcFrameStores, kPocCurrentBottom = kPocCurrentTop + 1;
// Round intra / inter of MFX_AVC_SLICE_STATE dword 9, as the media driver sets them for decode.
constexpr uint32_t kRoundIntra = 5, kRoundInter = 2;

static_assert(kAvcPictureDwords == vcmd::mfx_surface_state::kDwords + vcmd::mfx_pipe_buf_addr_state::kDwords +
                                       vcmd::mfx_ind_obj_base_addr_state::kDwords + vcmd::mfx_bsp_buf_base_addr_state::kDwords +
                                       vcmd::mfd_avc_picid_state::kDwords + vcmd::mfx_avc_img_state::kDwords +
                                       4 * vcmd::mfx_qm_state::kDwords + vcmd::mfx_avc_directmode_state::kDwords,
              "the picture commands' length");
static_assert(vcmd::mfd_avc_bsd_object::kDwords == 7 && vcmd::mfx_avc_ref_idx_state::kDwords == 10 &&
              vcmd::mfx_avc_weightoffset_state::kDwords == 98, "MFX AVC slice command lengths");

constexpr uint8_t kMfxSliceType[10] = {kSliceP, kSliceB, kSliceI, kSliceP, kSliceI, kSliceP, kSliceB, kSliceI, kSliceP, kSliceI};

bool address_ok(uint64_t a) { return (a & 63) == 0 && a < kAddressLimit; }
bool buffer_ok(const VideoBuffer& b, uint64_t needed) {
  return b.address != 0 && address_ok(b.address) && b.bytes >= needed && b.bytes <= kAddressLimit - b.address;
}
bool is_field(const AvcPictureParams& p) { return p.structure != AvcPictureStructure::Frame; }
bool mbaff(const AvcPictureParams& p) { return p.mb_adaptive_frame_field && !is_field(p); }
// The units first_mb_in_slice counts (macroblocks, or macroblock pairs with MBAFF; a field has half the frame's rows).
uint32_t slice_units(const AvcPictureParams& p) {
  const uint32_t frame = uint32_t{p.width_mbs} * p.height_mbs;
  return (is_field(p) || mbaff(p)) ? frame / 2 : frame;
}
uint32_t field_height_mbs(const AvcPictureParams& p) { return is_field(p) ? p.height_mbs / 2u : p.height_mbs; }
bool in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; }

bool picture_valid(const AvcPictureParams& p) {
  if (p.width_mbs == 0 || p.height_mbs == 0 || p.width_mbs > 256 || p.height_mbs > 256) [[unlikely]] return false;
  if (uint32_t{p.width_mbs} * p.height_mbs > 0xffff) [[unlikely]] return false;   // Frame Size is 16 bits
  if (p.chroma_format_idc > 1) [[unlikely]] return false;
  if (p.log2_max_frame_num_minus4 > 12 || p.log2_max_pic_order_cnt_lsb_minus4 > 12 || p.pic_order_cnt_type > 2) [[unlikely]] return false;
  if (p.num_slice_groups_minus1 > 7 || p.slice_group_map_type > 6) [[unlikely]] return false;
  if (p.num_ref_idx_l0_default_active_minus1 > 31 || p.num_ref_idx_l1_default_active_minus1 > 31) [[unlikely]] return false;
  if (p.weighted_bipred_idc > 2 || !in_range(p.pic_init_qp_minus26, -26, 25)) [[unlikely]] return false;
  if (!in_range(p.chroma_qp_index_offset, -12, 12) || !in_range(p.second_chroma_qp_index_offset, -12, 12)) [[unlikely]] return false;
  if (p.frame_mbs_only && (p.mb_adaptive_frame_field || is_field(p))) [[unlikely]] return false;
  if (!p.frame_mbs_only && (p.height_mbs & 1) != 0) [[unlikely]] return false;   // FrameHeightInMbs = 2 * map units
  if (p.frame_num >= (1u << (p.log2_max_frame_num_minus4 + 4))) [[unlikely]] return false;
  for (const auto& list : p.scaling.list4x4)
    for (const uint8_t v : list)
      if (v == 0) [[unlikely]] return false;
  for (const auto& list : p.scaling.list8x8)
    for (const uint8_t v : list)
      if (v == 0) [[unlikely]] return false;
  return true;
}

bool surface_valid(const AvcSurface& s, const AvcPictureParams& p) {
  if (!address_ok(s.address) || s.address == 0) [[unlikely]] return false;
  if (s.width < uint32_t{p.width_mbs} * 16 || s.height < uint32_t{p.height_mbs} * 16) [[unlikely]] return false;
  if (s.width > kVideoMaxDimension || s.height > kVideoMaxDimension) [[unlikely]] return false;
  if (s.pitch < s.width || s.pitch > (1u << 17)) [[unlikely]] return false;
  if (s.uv_row < s.height || (s.uv_row % kAvcUvRowAlignment) != 0 || s.uv_row >= (1u << 15)) [[unlikely]] return false;
  // The luma and the half-height chroma plane end below 2^48.
  const uint64_t bytes = uint64_t{s.pitch} * (uint64_t{s.uv_row} + (s.height + 1) / 2);
  return bytes <= kAddressLimit - s.address;
}

bool dpb_valid(ArrayView<const AvcReference> dpb) {
  if (dpb.size() != kAvcFrameStores) [[unlikely]] return false;
  for (const AvcReference& r : dpb) {
    if (!r.present) continue;
    if (r.surface == 0 || r.mv_buffer == 0 || !address_ok(r.surface) || !address_ok(r.mv_buffer)) [[unlikely]] return false;
  }
  return true;
}

XeHpgStatus target_valid(const AvcPictureParams& p, const AvcDecodeTarget& t) {
  if (!surface_valid(t.output, p) || t.mocs > 127) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t width = uint32_t{p.width_mbs} * 16, height = uint32_t{p.height_mbs} * 16;
  uint64_t need[5] = {};
  const AvcBuffer kinds[5] = {AvcBuffer::DirectMvPerPicture, AvcBuffer::DeblockingFilterRowStore, AvcBuffer::IntraRowStore,
                              AvcBuffer::BsdMpcRowStore, AvcBuffer::MprRowStore};
  for (uint32_t i = 0; i < 5; ++i) {
    const XeHpgStatus st = avc_buffer_size(kinds[i], width, height, &need[i]);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  if (!buffer_ok(t.mv_buffer, need[0]) || !buffer_ok(t.deblocking_row_store, need[1]) || !buffer_ok(t.intra_row_store, need[2]) ||
      !buffer_ok(t.bsd_mpc_row_store, need[3]) || !buffer_ok(t.mpr_row_store, need[4])) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // The bitstream: any byte alignment, not empty, inside the 48-bit space.
  if (t.bitstream.address == 0 || t.bitstream.bytes == 0 || t.bitstream.address >= kAddressLimit ||
      t.bitstream.bytes > kAddressLimit - t.bitstream.address) [[unlikely]]
    return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

// The address a frame store holds in the commands: its own, or for an empty slot the first present one (else `fallback`), so that
// the hardware never reads address 0 (the media driver does the same).
uint64_t slot_surface(ArrayView<const AvcReference> dpb, uint32_t i, uint64_t fallback) {
  if (dpb[i].present) return dpb[i].surface;
  for (const AvcReference& r : dpb)
    if (r.present) return r.surface;
  return fallback;
}
uint64_t slot_mv(ArrayView<const AvcReference> dpb, uint32_t i, uint64_t fallback) {
  if (dpb[i].present) return dpb[i].mv_buffer;
  for (const AvcReference& r : dpb)
    if (r.present) return r.mv_buffer;
  return fallback;
}

uint32_t list_count(uint8_t type) { return type == kSliceB ? 2u : (type == kSliceP ? 1u : 0u); }
bool explicit_weights(const AvcPictureParams& p, uint8_t type) {
  return (type == kSliceP && p.weighted_pred) || (type == kSliceB && p.weighted_bipred_idc == 1);
}
uint32_t slice_lists_dwords(const AvcPictureParams& p, uint8_t type) {
  const uint32_t lists = list_count(type);
  return lists * kRefIdxDwords + (explicit_weights(p, type) ? lists : 0u) * kWeightDwords;
}

XeHpgStatus slice_valid(const AvcPictureParams& p, ArrayView<const AvcReference> dpb, const AvcDecodeTarget& t, const AvcSliceParams& s) {
  const uint8_t type = avc_mfx_slice_type(s.slice_type);
  if (type == 0xff) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.first_mb_in_slice >= slice_units(p)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.data_bytes == 0 || s.data_offset >= kBsdAddressLimit || s.data_offset > t.bitstream.bytes ||
      s.data_bytes > t.bitstream.bytes - s.data_offset) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((s.header_bits >> 3) >= s.data_bytes || (s.header_bits >> 3) > 0xffff) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(26 + p.pic_init_qp_minus26 + s.slice_qp_delta, 0, 51)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.cabac_init_idc > 2 || s.disable_deblocking_filter_idc > 2) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(s.slice_alpha_c0_offset_div2, -6, 6) || !in_range(s.slice_beta_offset_div2, -6, 6)) [[unlikely]] return XeHpgStatus::BadArgument;
  // The pre-deblocking output has no loop filter: only for pictures whose slices all turn it off.
  if (!p.deblocking && s.disable_deblocking_filter_idc != 1) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t lists = list_count(type);
  const uint32_t counts[2] = {s.num_ref_idx_l0_active_minus1 + 1u, s.num_ref_idx_l1_active_minus1 + 1u};
  for (uint32_t l = 0; l < lists; ++l) {
    if (counts[l] > kAvcListEntries) [[unlikely]] return XeHpgStatus::BadArgument;
    for (uint32_t i = 0; i < counts[l]; ++i) {
      const AvcRefPic& r = s.ref_list[l][i];
      if (r.slot >= kAvcFrameStores || !dpb[r.slot].present) [[unlikely]] return XeHpgStatus::BadArgument;
      const AvcReference& ref = dpb[r.slot];
      if (r.field != is_field(p)) [[unlikely]] return XeHpgStatus::BadArgument;
      // A field reference names a field used for reference; a frame reference needs both.
      const bool used = r.field ? (r.bottom ? ref.bottom_used : ref.top_used) : (ref.top_used && ref.bottom_used && !r.bottom);
      if (!used) [[unlikely]] return XeHpgStatus::BadArgument;
    }
  }
  if (explicit_weights(p, type)) {
    if (s.luma_log2_weight_denom > 7 || s.chroma_log2_weight_denom > 7) [[unlikely]] return XeHpgStatus::BadArgument;
    for (uint32_t l = 0; l < lists; ++l)
      for (uint32_t i = 0; i < counts[l]; ++i)
        for (const auto& component : s.weights[l][i])
          // Coded weights are -128..127 (7.4.3.2); an entry without coded weights has the inferred 2^denom, up to 128. The weight is
          // a 16-bit field of the command.
          if (!in_range(component[0], -128, 128) || !in_range(component[1], -128, 127)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

bool encode_ref_idx(const AvcSliceParams& s, ArrayView<const AvcReference> dpb, uint32_t list, XeHpgPacket<kRefIdxDwords>& cmd) {
  namespace ri = vcmd::mfx_avc_ref_idx_state;
  cmd.set(ri::kReferencePictureListSelect, list);
  const uint32_t count = (list == 0 ? s.num_ref_idx_l0_active_minus1 : s.num_ref_idx_l1_active_minus1) + 1u;
  for (uint32_t i = 0; i < kAvcListEntries; ++i) {
    const uint32_t bit = ri::element::kStartBit + i * ri::element::kElementBits;
    const Field f{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32), ri::element::kReferenceListEntry.width, FieldKind::Value};
    const AvcRefPic& r = s.ref_list[list][i];
    cmd.set(f, i < count ? avc_ref_idx_entry(r, dpb[r.slot].long_term) : kAvcRefEntryUnused);
  }
  return cmd.ok();
}

bool encode_weights(const AvcSliceParams& s, uint32_t list, XeHpgPacket<kWeightDwords>& cmd) {
  namespace wo = vcmd::mfx_avc_weightoffset_state;
  cmd.set(wo::kWeightAndOffsetSelect, list);
  for (uint32_t i = 0; i < kAvcListEntries; ++i) {
    for (uint32_t c = 0; c < 3; ++c) {
      const uint32_t bit = wo::element::kStartBit + (3 * i + c) * wo::element::kElementBits;
      const Field f{static_cast<uint16_t>(bit / 32), 0, 32, FieldKind::Value};
      const uint32_t weight = static_cast<uint16_t>(s.weights[list][i][c][0]), offset = static_cast<uint16_t>(s.weights[list][i][c][1]);
      cmd.set(f, weight | (offset << 16));
    }
  }
  return cmd.ok();
}

bool encode_bsd(const AvcSliceParams& s, bool phantom, bool last, XeHpgPacket<vcmd::mfd_avc_bsd_object::kDwords>& cmd) {
  namespace bsd = vcmd::mfd_avc_bsd_object;
  namespace in = st::inline_data_description_for_mfd_avc_bsd_object;
  const uint16_t at = bsd::kInlineDataDword;
  cmd.set(bsd::kIndirectBsdDataLength, phantom ? 0u : s.data_bytes);
  cmd.set(bsd::kIndirectBsdDataStartAddress, s.data_offset);
  // Error handling and concealment as the media driver programs decode.
  cmd.fields().set(in::kIntraPredmode4x48x8LumaErrorControl.at(at), 1);
  cmd.fields().set(in::kFirstMbBitOffset.at(at), phantom ? 0u : (s.header_bits & 7u));
  cmd.fields().set(in::kLastSlice.at(at), last ? 1u : 0u);
  cmd.fields().set(in::kFixPrevMbSkipped.at(at), 1);
  cmd.fields().set(in::kFirstMbByteOffsetOfSliceDataOrSliceHeader.at(at), phantom ? 0u : (s.header_bits >> 3));
  cmd.fields().set(in::kIntraPredictionErrorControl.at(at), 1);
  cmd.fields().set(in::kIntra8x84x4PredictionErrorConcealmentControl.at(at), 1);
  cmd.fields().set(in::kISliceConcealmentMode.at(at), 1);
  return cmd.ok();
}

void set_attributes(XeHpgFields& f, uint16_t dword, uint8_t mocs) { f.set(mat::kMocs.at(dword), mocs); }

}  // namespace

uint8_t avc_mfx_slice_type(uint8_t slice_type) { return slice_type < 10 ? kMfxSliceType[slice_type] : 0xff; }

uint8_t avc_ref_idx_entry(const AvcRefPic& ref, bool long_term) {
  return static_cast<uint8_t>((ref.bottom ? 1u : 0u) | ((ref.slot & 0xfu) << 1) | (ref.field ? 1u << 5 : 0u) | (long_term ? 1u << 6 : 0u));
}

XeHpgStatus encode_avc_pipe_mode_select(const AvcPictureParams& picture, ArrayView<uint32_t> out) {
  namespace pm = vcmd::mfx_pipe_mode_select;
  if (out.size() != pm::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<pm::kDwords> cmd(pm::kHeader);
  cmd.set(pm::kStandardSelect, 2);                 // AVC
  cmd.set(pm::kCodecSelect, 0);                    // decode
  cmd.flag(pm::kPreDeblockingOutputEnable, !picture.deblocking);
  cmd.flag(pm::kPostDeblockingOutputEnable, picture.deblocking);
  cmd.set(pm::kDecoderModeSelect, 0);              // VLD
  cmd.set(pm::kDecoderShortFormatMode, 1);         // long format driver interface
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < pm::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_avc_img_state(const AvcPictureParams& p, ArrayView<const AvcReference> dpb, ArrayView<uint32_t> out) {
  namespace im = vcmd::mfx_avc_img_state;
  if (out.size() != im::kDwords || !picture_valid(p) || !dpb_valid(dpb)) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t references = 0;
  for (const AvcReference& r : dpb) references += r.present ? 1u : 0u;
  XeHpgPacket<im::kDwords> cmd(im::kHeader);
  cmd.set(im::kFrameSize, uint32_t{p.width_mbs} * p.height_mbs);
  cmd.set(im::kFrameWidth, p.width_mbs - 1u);
  cmd.set(im::kFrameHeight, p.height_mbs - 1u);
  const uint32_t structure = p.structure == AvcPictureStructure::Frame ? 0u : (p.structure == AvcPictureStructure::TopField ? 1u : 3u);
  cmd.set(im::kImageStructure, structure);
  cmd.set(im::kWeightedBipredictionIdc, p.weighted_bipred_idc);
  cmd.flag(im::kWeightedPredictionEnable, p.weighted_pred);
  cmd.set_signed(im::kFirstChromaQpOffset, p.chroma_qp_index_offset);
  cmd.set_signed(im::kSecondChromaQpOffset, p.second_chroma_qp_index_offset);
  cmd.flag(im::kFieldPicture, is_field(p));
  cmd.flag(im::kMbaffMode, mbaff(p));
  cmd.flag(im::kFrameMbOnly, p.frame_mbs_only);
  cmd.flag(im::k8x8IdctTransformMode, p.transform_8x8_mode);
  cmd.flag(im::kDirect8x8Inference, p.direct_8x8_inference);
  cmd.flag(im::kConstrainedIntraPrediction, p.constrained_intra_pred);
  cmd.flag(im::kNonReferencePicture, !p.reference);
  cmd.flag(im::kEntropyCodingSyncEnable, p.entropy_coding_mode);
  cmd.set(im::kChromaFormatIdc, p.chroma_format_idc);
  cmd.flag(im::kTrellisQuantizationChromaDisable, true);   // as both reference implementations write it in decode
  cmd.set_signed(im::kInitialQpValue, p.pic_init_qp_minus26);
  cmd.set(im::kNumberOfActiveReferencePicturesFromL0, p.num_ref_idx_l0_default_active_minus1 + 1u);
  cmd.set(im::kNumberOfActiveReferencePicturesFromL1, p.num_ref_idx_l1_default_active_minus1 + 1u);
  cmd.set(im::kNumberOfReferenceFrames, references);
  cmd.flag(im::kPicOrderPresent, p.bottom_field_pic_order_in_frame_present);
  cmd.flag(im::kDeltaPicOrderAlwaysZero, p.delta_pic_order_always_zero);
  cmd.set(im::kPicOrderCountType, p.pic_order_cnt_type);
  cmd.set(im::kSliceGroupMapType, p.slice_group_map_type);
  cmd.flag(im::kRedundantPicCountPresent, p.redundant_pic_cnt_present);
  cmd.set(im::kNumberOfSliceGroups, p.num_slice_groups_minus1);
  cmd.flag(im::kDeblockingFilterControlPresent, p.deblocking_filter_control_present);
  cmd.set(im::kLog2MaxFrameNumber, p.log2_max_frame_num_minus4);
  cmd.set(im::kLog2MaxPicOrderCountLsb, p.log2_max_pic_order_cnt_lsb_minus4);
  cmd.set(im::kSliceGroupChangeRate, p.slice_group_change_rate_minus1);
  cmd.set(im::kCurrentPictureFrameNumber, p.frame_num);
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < im::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_avc_slice_state(const AvcPictureParams& p, const AvcSliceParams& s, uint32_t start, uint32_t next, bool last,
                                   ArrayView<uint32_t> out) {
  namespace ss = vcmd::mfx_avc_slice_state;
  const uint8_t type = avc_mfx_slice_type(s.slice_type);
  if (out.size() != ss::kDwords || type == 0xff || p.width_mbs == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t mult = mbaff(p) ? 2u : 1u;
  const uint32_t width = p.width_mbs;
  XeHpgPacket<ss::kDwords> cmd(ss::kHeader);
  cmd.set(ss::kSliceType, type);
  if (type != kSliceI) cmd.set(ss::kNumberOfReferencePicturesInInterPredictionList0, s.num_ref_idx_l0_active_minus1 + 1u);
  if (type == kSliceB) cmd.set(ss::kNumberOfReferencePicturesInInterPredictionList1, s.num_ref_idx_l1_active_minus1 + 1u);
  // The weight denominators: the slice's with explicit weights, 5 / 5 for implicit or default B weights, else 0.
  uint32_t luma = 0, chroma = 0, weighted = 0;
  if (explicit_weights(p, type)) {
    luma = s.luma_log2_weight_denom;
    chroma = s.chroma_log2_weight_denom;
  } else if (type == kSliceB) {
    luma = chroma = 5;
  }
  if (type == kSliceP) weighted = p.weighted_pred ? 1u : 0u;
  if (type == kSliceB) weighted = p.weighted_bipred_idc;
  cmd.set(ss::kLog2WeightDenominatorLuma, luma);
  cmd.set(ss::kLog2WeightDenominatorChroma, chroma);
  cmd.set(ss::kWeightedPredictionIndicator, weighted);
  if (type == kSliceB) cmd.set(ss::kDirectPredictionType, s.direct_spatial_mv_pred ? 1u : 0u);
  cmd.set_signed(ss::kSliceAlphaC0OffsetDiv2, s.slice_alpha_c0_offset_div2);
  cmd.set_signed(ss::kSliceBetaOffsetDiv2, s.slice_beta_offset_div2);
  const int32_t qp = 26 + p.pic_init_qp_minus26 + s.slice_qp_delta;
  if (!in_range(qp, 0, 51)) [[unlikely]] return XeHpgStatus::BadArgument;
  cmd.set(ss::kSliceQuantizationParameter, static_cast<uint32_t>(qp));
  cmd.set(ss::kCabacInitIdc, s.cabac_init_idc);
  cmd.set(ss::kDisableDeblockingFilterIndicator, s.disable_deblocking_filter_idc);
  cmd.set(ss::kSliceStartMbNumber, start * mult);
  cmd.set(ss::kSliceHorizontalPosition, start % width);
  cmd.set(ss::kSliceVerticalPosition, (start / width) * mult);
  if (last) {
    cmd.set(ss::kNextSliceHorizontalPosition, 0);
    cmd.set(ss::kNextSliceVerticalPosition, field_height_mbs(p));
  } else {
    if (next <= start) [[unlikely]] return XeHpgStatus::BadArgument;
    cmd.set(ss::kNextSliceHorizontalPosition, next % width);
    cmd.set(ss::kNextSliceVerticalPosition, (next / width) * mult);
  }
  cmd.flag(ss::kLastSliceGroup, last);
  cmd.set(ss::kRoundIntra, kRoundIntra);
  cmd.flag(ss::kRoundIntraEnable, true);
  cmd.set(ss::kRoundInter, kRoundInter);
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < ss::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus emit_avc_picture(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const AvcPictureParams& p, ArrayView<const AvcReference> dpb,
                             const AvcDecodeTarget& t) {
  if (!picture_valid(p) || !dpb_valid(dpb)) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgStatus st = target_valid(p, t);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  // A picture never predicts from itself, with one exception: the second field of a frame references the first field of the same frame
  // (8.2.4.2.5), whose frame store is then the destination with only that other field used for reference.
  for (const AvcReference& r : dpb) {
    if (!r.present || r.surface != t.output.address) continue;
    const bool other_field_only = p.structure == AvcPictureStructure::TopField      ? (r.bottom_used && !r.top_used)
                                  : p.structure == AvcPictureStructure::BottomField ? (r.top_used && !r.bottom_used)
                                                                                    : false;
    if (!other_field_only || r.mv_buffer != t.mv_buffer.address) [[unlikely]] return XeHpgStatus::BadArgument;
  }

  uint32_t mode[vcmd::mfx_pipe_mode_select::kDwords];
  st = encode_avc_pipe_mode_select(p, ArrayView<uint32_t>(mode, vcmd::mfx_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // 5. MFX_SURFACE_STATE: the destination, NV12 (PLANAR_420_8 with interleaved chroma), Y-major when tiled.
  namespace sf = vcmd::mfx_surface_state;
  XeHpgPacket<sf::kDwords> surface(sf::kHeader);
  surface.set(sf::kSurfaceId, 0);
  surface.set(sf::kWidth, t.output.width - 1u);
  surface.set(sf::kHeight, t.output.height - 1u);
  surface.set(sf::kTileWalk, 1);
  surface.flag(sf::kTiledSurface, t.output.tiled);
  surface.set(sf::kSurfacePitch, t.output.pitch - 1u);
  surface.flag(sf::kInterleaveChroma, true);
  surface.set(sf::kSurfaceFormat, 4);
  surface.set(sf::kYOffsetForUCb, t.output.uv_row);
  surface.set(sf::kYOffsetForVCr, t.output.uv_row);

  // 6. MFX_PIPE_BUF_ADDR_STATE: the destination at the output it is written to, the row stores, the 16 frame stores.
  namespace pb = vcmd::mfx_pipe_buf_addr_state;
  XeHpgPacket<pb::kDwords> buffers(pb::kHeader);
  if (p.deblocking) {
    buffers.set(pb::kPostDeblockingDestinationAddress, t.output.address);
    set_attributes(buffers.fields(), pb::kPostDeblockingDestinationAttributesDword, t.mocs);
  } else {
    buffers.set(pb::kPreDeblockingDestinationAddress, t.output.address);
    set_attributes(buffers.fields(), pb::kPreDeblockingDestinationAttributesDword, t.mocs);
  }
  buffers.set(pb::kIntraRowStoreScratchBufferAddress, t.intra_row_store.address);
  set_attributes(buffers.fields(), pb::kIntraRowStoreScratchBufferAttributesDword, t.mocs);
  buffers.set(pb::kDeblockingFilterRowStoreScratchAddress, t.deblocking_row_store.address);
  set_attributes(buffers.fields(), pb::kDeblockingFilterRowStoreScratchAttributesDword, t.mocs);
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) {
    const uint32_t bit = pb::element0::kStartBit + i * pb::element0::kElementBits;
    buffers.set(Field{static_cast<uint16_t>(bit / 32), 0, 64, FieldKind::InPlace}, slot_surface(dpb, i, t.output.address));
  }
  set_attributes(buffers.fields(), pb::kReferencePictureAttributesDword, t.mocs);

  // 7. MFX_IND_OBJ_BASE_ADDR_STATE: the bitstream and its upper bound.
  namespace io = vcmd::mfx_ind_obj_base_addr_state;
  XeHpgPacket<io::kDwords> indirect(io::kHeader);
  indirect.set(io::kMfxIndirectBitstreamObjectAddress, t.bitstream.address);
  set_attributes(indirect.fields(), io::kMfxIndirectBitstreamObjectAttributesDword, t.mocs);
  indirect.set(io::kMfxIndirectBitstreamObjectUpperBound, t.bitstream.address + t.bitstream.bytes);

  // 8. MFX_BSP_BUF_BASE_ADDR_STATE: the BSD/MPC and MPR row stores (no bit plane: VC-1 only).
  namespace bsp = vcmd::mfx_bsp_buf_base_addr_state;
  XeHpgPacket<bsp::kDwords> bsp_buffers(bsp::kHeader);
  bsp_buffers.set(bsp::kBsdMpcRowStoreScratchBufferAddress, t.bsd_mpc_row_store.address);
  set_attributes(bsp_buffers.fields(), bsp::kBsdMpcRowStoreScratchBufferAttributesDword, t.mocs);
  bsp_buffers.set(bsp::kMprRowStoreScratchBufferAddress, t.mpr_row_store.address);
  set_attributes(bsp_buffers.fields(), bsp::kMprRowStoreScratchBufferAttributesDword, t.mocs);

  // 10. MFD_AVC_PICID_STATE: remapping off, the frame store IDs are the DPB slots.
  namespace pid = vcmd::mfd_avc_picid_state;
  XeHpgPacket<pid::kDwords> picid(pid::kHeader);
  picid.flag(pid::kPictureidRemappingDisable, true);

  // 11. MFX_AVC_IMG_STATE.
  uint32_t img[vcmd::mfx_avc_img_state::kDwords];
  st = encode_avc_img_state(p, dpb, ArrayView<uint32_t>(img, vcmd::mfx_avc_img_state::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // 12. MFX_QM_STATE: intra 4x4 (Y, Cb, Cr), inter 4x4, intra 8x8, inter 8x8, each matrix in raster order.
  namespace qm = vcmd::mfx_qm_state;
  XeHpgPacket<qm::kDwords> qms[4] = {XeHpgPacket<qm::kDwords>(qm::kHeader), XeHpgPacket<qm::kDwords>(qm::kHeader),
                                     XeHpgPacket<qm::kDwords>(qm::kHeader), XeHpgPacket<qm::kDwords>(qm::kHeader)};
  const uint32_t selects[4] = {kQmIntra4x4, kQmInter4x4, kQmIntra8x8, kQmInter8x8};
  for (uint32_t m = 0; m < 4; ++m) {
    uint8_t matrix[64] = {};
    if (m < 2) {
      for (uint32_t l = 0; l < 3; ++l)
        for (uint32_t i = 0; i < 16; ++i) matrix[l * 16 + kAvcZigzag4x4[i]] = p.scaling.list4x4[m * 3 + l][i];
    } else {
      for (uint32_t i = 0; i < 64; ++i) matrix[kAvcZigzag8x8[i]] = p.scaling.list8x8[m - 2][i];
    }
    qms[m].set(qm::kAvc, selects[m]);
    for (uint32_t i = 0; i < 64; ++i) {
      const uint32_t bit = qm::element::kStartBit + i * qm::element::kElementBits;
      qms[m].set(Field{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32), 8, FieldKind::Value}, matrix[i]);
    }
  }

  // 13. MFX_AVC_DIRECTMODE_STATE: the MV buffers of the frame stores (empty ones on a present one's) and of this picture, the POCs.
  namespace dm = vcmd::mfx_avc_directmode_state;
  XeHpgPacket<dm::kDwords> direct(dm::kHeader);
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) {
    const uint32_t bit = dm::element0::kStartBit + i * dm::element0::kElementBits;
    direct.set(Field{static_cast<uint16_t>(bit / 32), 0, 64, FieldKind::InPlace}, slot_mv(dpb, i, t.mv_buffer.address));
  }
  set_attributes(direct.fields(), dm::kDirectMvBufferAttributesDword, t.mocs);
  direct.set(dm::kDirectMvBufferWriteAddress, t.mv_buffer.address);
  set_attributes(direct.fields(), dm::kDirectMvBufferWriteAttributesDword, t.mocs);
  auto poc = [&](uint32_t index, int32_t value) {
    const uint32_t bit = dm::element1::kStartBit + index * dm::element1::kElementBits;
    direct.set(Field{static_cast<uint16_t>(bit / 32), 0, 32, FieldKind::Value}, static_cast<uint32_t>(value));
  };
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) {
    const AvcReference& r = dpb[i];
    poc(2 * i, r.present && r.top_used ? r.top_poc : 0);
    poc(2 * i + 1, r.present && r.bottom_used ? r.bottom_poc : 0);
  }
  switch (p.structure) {
    case AvcPictureStructure::Frame: poc(kPocCurrentTop, p.top_poc); poc(kPocCurrentBottom, p.bottom_poc); break;
    case AvcPictureStructure::TopField: poc(kPocCurrentTop, p.top_poc); poc(kPocCurrentBottom, p.top_poc); break;
    case AvcPictureStructure::BottomField: poc(kPocCurrentTop, 0); poc(kPocCurrentBottom, p.bottom_poc); break;
  }

  if (!surface.ok() || !buffers.ok() || !indirect.ok() || !bsp_buffers.ok() || !picid.ok() || !direct.ok()) [[unlikely]]
    return XeHpgStatus::BadArgument;
  for (const auto& q : qms)
    if (!q.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!w.room(uint64_t{video_pipe_mode_dwords(VideoCodec::Avc)} + kAvcPictureDwords)) [[unlikely]] return XeHpgStatus::NoSpace;

  st = frame.pipe_mode_select(ArrayView<const uint32_t>(mode, vcmd::mfx_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const ArrayView<const uint32_t> parts[] = {surface.view(), buffers.view(), indirect.view(), bsp_buffers.view(), picid.view(),
                                             ArrayView<const uint32_t>(img, vcmd::mfx_avc_img_state::kDwords), qms[0].view(),
                                             qms[1].view(), qms[2].view(), qms[3].view(), direct.view()};
  for (const ArrayView<const uint32_t>& part : parts) {
    st = frame.command(part);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;   // (cannot happen: the room was checked)
  }
  return XeHpgStatus::Ok;
}

uint64_t avc_slice_dwords(const AvcPictureParams& p, ArrayView<const AvcSliceParams> slices) {
  if (slices.empty()) return 0;
  uint64_t total = 0;
  for (const AvcSliceParams& s : slices) {
    const uint8_t type = avc_mfx_slice_type(s.slice_type);
    if (type == 0xff) return 0;
    total += slice_lists_dwords(p, type) + kSliceDwords;
  }
  if (slices[0].first_mb_in_slice != 0) total += slice_lists_dwords(p, avc_mfx_slice_type(slices[0].slice_type)) + kSliceDwords;
  return total;
}

XeHpgStatus emit_avc_slices(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const AvcPictureParams& p, ArrayView<const AvcReference> dpb,
                            const AvcDecodeTarget& t, ArrayView<const AvcSliceParams> slices) {
  if (!picture_valid(p) || !dpb_valid(dpb) || slices.empty()) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgStatus st = target_valid(p, t);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < slices.size(); ++i) {
    st = slice_valid(p, dpb, t, slices[i]);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    if (i > 0 && slices[i].first_mb_in_slice <= slices[i - 1].first_mb_in_slice) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (!w.room(avc_slice_dwords(p, slices))) [[unlikely]] return XeHpgStatus::NoSpace;

  // Every command is encoded before the first is written: a failure leaves the writer as it was.
  auto lists_of = [&](const AvcSliceParams& s, auto&& sink) -> XeHpgStatus {
    const uint8_t type = avc_mfx_slice_type(s.slice_type);
    for (uint32_t l = 0; l < list_count(type); ++l) {
      XeHpgPacket<kRefIdxDwords> ref(vcmd::mfx_avc_ref_idx_state::kHeader);
      if (!encode_ref_idx(s, dpb, l, ref)) [[unlikely]] return XeHpgStatus::BadArgument;
      const XeHpgStatus r = sink(ref.view());
      if (r != XeHpgStatus::Ok) [[unlikely]] return r;
    }
    if (explicit_weights(p, type)) {
      for (uint32_t l = 0; l < list_count(type); ++l) {
        XeHpgPacket<kWeightDwords> weights(vcmd::mfx_avc_weightoffset_state::kHeader);
        if (!encode_weights(s, l, weights)) [[unlikely]] return XeHpgStatus::BadArgument;
        const XeHpgStatus r = sink(weights.view());
        if (r != XeHpgStatus::Ok) [[unlikely]] return r;
      }
    }
    return XeHpgStatus::Ok;
  };
  auto slice_of = [&](const AvcSliceParams& s, uint32_t start, uint32_t next, bool last, bool phantom, auto&& sink) -> XeHpgStatus {
    uint32_t state[vcmd::mfx_avc_slice_state::kDwords];
    XeHpgStatus r = encode_avc_slice_state(p, s, start, next, last, ArrayView<uint32_t>(state, vcmd::mfx_avc_slice_state::kDwords));
    if (r != XeHpgStatus::Ok) [[unlikely]] return r;
    XeHpgPacket<vcmd::mfd_avc_bsd_object::kDwords> bsd(vcmd::mfd_avc_bsd_object::kHeader);
    if (!encode_bsd(s, phantom, last, bsd)) [[unlikely]] return XeHpgStatus::BadArgument;
    r = sink(ArrayView<const uint32_t>(state, vcmd::mfx_avc_slice_state::kDwords));
    if (r != XeHpgStatus::Ok) [[unlikely]] return r;
    return sink(bsd.view());
  };
  auto walk = [&](auto&& sink) -> XeHpgStatus {
    XeHpgStatus r = XeHpgStatus::Ok;
    // The phantom slice covers macroblocks 0 to the first slice's start (with that slice's type, lists and filter settings).
    if (slices[0].first_mb_in_slice != 0) {
      r = lists_of(slices[0], sink);
      if (r == XeHpgStatus::Ok) r = slice_of(slices[0], 0, slices[0].first_mb_in_slice, false, true, sink);
      if (r != XeHpgStatus::Ok) [[unlikely]] return r;
    }
    for (uint32_t i = 0; i < slices.size(); ++i) {
      const bool last = i + 1 == slices.size();
      const uint32_t next = last ? 0u : slices[i + 1].first_mb_in_slice;
      r = lists_of(slices[i], sink);
      if (r == XeHpgStatus::Ok) r = slice_of(slices[i], slices[i].first_mb_in_slice, next, last, false, sink);
      if (r != XeHpgStatus::Ok) [[unlikely]] return r;
    }
    return r;
  };
  st = walk([](ArrayView<const uint32_t>) { return XeHpgStatus::Ok; });   // encode only
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  return walk([&](ArrayView<const uint32_t> dwords) { return frame.command(dwords); });
}

}  // namespace hardware::intel_xehpg
