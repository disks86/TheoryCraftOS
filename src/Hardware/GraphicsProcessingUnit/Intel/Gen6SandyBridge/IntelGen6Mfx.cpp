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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Mfx.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 32;

constexpr cmd::Field field(uint32_t dword, uint32_t shift, uint32_t bits) {
  return cmd::Field{static_cast<uint8_t>(dword), static_cast<uint8_t>(shift), static_cast<uint8_t>(bits)};
}
// A 64-byte aligned buffer address in bits 31:6 of a dword (every buffer of the MFX commands).
constexpr cmd::Field address64(uint32_t dword) { return field(dword, 6, 26); }
// A 4 KiB aligned base in bits 31:12 (MFX_IND_OBJ_BASE_ADDR_STATE).
constexpr cmd::Field address4k(uint32_t dword) { return field(dword, 12, 20); }

constexpr bool aligned(uint64_t value, uint64_t alignment) { return (value & (alignment - 1u)) == 0; }
constexpr bool buffer_ok(uint64_t address) { return address < kAddressLimit && aligned(address, 64); }
constexpr bool mbs_ok(uint32_t w, uint32_t h) {
  return (w - 1u) < mfx::kMaxWidthMbs && (h - 1u) < mfx::kMaxHeightMbs;   // 1 to 128 each (unsigned wrap rejects 0)
}

// Little-endian packing of bytes into the dwords of a packet, from dword `first`.
void put_bytes(Packet& p, uint32_t first, const uint8_t* bytes, uint32_t count) {
  for (uint32_t i = 0; i < count; i += 4) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4 && i + b < count; ++b) value |= uint32_t{bytes[i + b]} << (8u * b);
    p.set_dword(first + i / 4u, value);
  }
}

}  // namespace

// ---------------------------------------------------------------- sizes and surfaces

bool mfx_decode_scratch_sizes(MfxCodec codec, uint32_t w, uint32_t h, MfxScratchSizes* out) {
  if (!mbs_ok(w, h)) [[unlikely]] return false;
  MfxScratchSizes s;
  s.bsd_mpc_row_store = 96u * w;
  switch (codec) {
    case MfxCodec::Avc:
      s.intra_row_store = 64u * w;
      s.deblocking_row_store = 4u * 64u * w;
      s.mpr_row_store = 64u * w;
      s.direct_mv_per_field = 64u * 128u * h;     // addressed as if 128 macroblocks wide (3.2)
      s.direct_mv_per_picture = 2u * s.direct_mv_per_field;
      break;
    case MfxCodec::Vc1:
      s.deblocking_row_store = 7u * 64u * w;
      s.direct_mv_per_field = 64u * 128u * h;
      s.direct_mv_per_picture = s.direct_mv_per_field;
      s.bitplane = vc1_bitplane_bytes(w, h);
      break;
    case MfxCodec::Mpeg2:
      break;
  }
  *out = s;
  return true;
}

bool mfx_surface_layout(uint32_t width, uint32_t height, MfxSurfaceLayout* out) {
  if ((width - 1u) >= mfx::kMaxWidthMbs * 16u || (height - 1u) >= mfx::kMaxHeightMbs * 16u) [[unlikely]] return false;
  MfxSurfaceLayout l;
  l.pitch = (width + kMfxTileWidth - 1u) & ~(kMfxTileWidth - 1u);
  l.luma_rows = (height + kMfxTileRows - 1u) & ~(kMfxTileRows - 1u);
  l.chroma_rows = ((l.luma_rows / 2u) + kMfxTileRows - 1u) & ~(kMfxTileRows - 1u);
  l.bytes = l.pitch * (l.luma_rows + l.chroma_rows);   // at most 2048 * 4096: no overflow
  *out = l;
  return true;
}

bool mfx_surface_valid(const MfxSurface& s) {
  const bool size_ok = (s.width - 1u) < mfx::kMaxWidthMbs * 16u && (s.height - 1u) < mfx::kMaxHeightMbs * 16u;
  const bool pitch_ok = s.pitch != 0 && aligned(s.pitch, kMfxTileWidth) && s.pitch <= (1u << 17) && s.pitch >= s.width;
  const bool chroma_ok = s.chroma_row >= s.height && aligned(s.chroma_row, kMfxTileRows) && s.chroma_row < (1u << 13);
  return size_ok & pitch_ok & chroma_ok & (s.address != 0) & aligned(s.address, kMfxTileBytes) & (s.address < kAddressLimit);
}

// ---------------------------------------------------------------- frame stores (3.3)

bool MfxFrameStores::update(ArrayView<const uint64_t> references) {
  uint64_t next[mfx::kFrameStores] = {};
  bool wanted[mfx::kFrameStores] = {};
  // Keep the slot of every surface that stays a reference.
  for (uint64_t key : references) {
    if (key == 0) [[unlikely]] return false;
    for (uint32_t s = 0; s < mfx::kFrameStores; ++s)
      if (keys_[s] == key) wanted[s] = true;
  }
  for (uint32_t s = 0; s < mfx::kFrameStores; ++s) next[s] = wanted[s] ? keys_[s] : 0;
  // New references go to free slots, lowest first.
  for (uint64_t key : references) {
    bool present = false;
    for (uint64_t k : next) present |= k == key;
    if (present) continue;
    uint32_t s = 0;
    while (s < mfx::kFrameStores && next[s] != 0) ++s;
    if (s == mfx::kFrameStores) [[unlikely]] return false;
    next[s] = key;
  }
  for (uint32_t s = 0; s < mfx::kFrameStores; ++s) keys_[s] = next[s];
  return true;
}

Optional<uint32_t> MfxFrameStores::slot_of(uint64_t key) const {
  if (key == 0) return {};
  for (uint32_t s = 0; s < mfx::kFrameStores; ++s)
    if (keys_[s] == key) return s;
  return {};
}

uint32_t MfxFrameStores::used() const {
  uint32_t n = 0;
  for (uint64_t k : keys_) n += k != 0;
  return n;
}

void MfxFrameStores::clear() {
  for (uint64_t& k : keys_) k = 0;
}

// ---------------------------------------------------------------- common commands

MemStatus emit_mfx_flush(IntelMemCommandWriter& w) {
  if (!w.room(mfx::kFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t dwords[mfx::kFlushDwords] = {mfx::kFlushDw4 | mfx::kFlushDwVideoInvalidate, 0, 0, 0};
  return w.emit(ArrayView<const uint32_t>(dwords, mfx::kFlushDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_mfx_pipe_mode_select(IntelMemCommandWriter& w, const MfxPipeMode& m) {
  namespace s = cmd::mfx_pipe_mode_select;
  const bool one_output = m.pre_deblocking_output != m.post_deblocking_output;
  if (static_cast<uint32_t>(m.codec) > 2u || (!m.encode && (!one_output || m.stream_out)) || (m.encode && m.codec != MfxCodec::Avc))
      [[unlikely]]
    return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kPipeModeSelect, mfx::kPipeModeSelectDwords);
  p.set(s::kStandardSelect, static_cast<uint32_t>(m.codec));
  p.set(s::kCodecSelect, m.encode ? s::kCodecSelect_Encode : s::kCodecSelect_Decode);
  p.set_if(m.pre_deblocking_output, s::kPreDeblockingOutputEnable);
  p.set_if(m.post_deblocking_output, s::kPostDeblockingOutputEnable);
  p.set_if(m.stream_out, s::kStreamOutEnable);
  p.set(s::kDecoderModeSelect, s::kDecoderModeSelect_VldMode);
  p.set(s::kAvcIldbBoundaryStrengthCalculation, s::kAvcIldbBoundaryStrengthCalculation_CalculatedAllTheTime);
  p.set(s::kClockGateEnableAtSliceLevel, 1);
  return p.emit(w);
}

MemStatus emit_mfx_surface_state(IntelMemCommandWriter& w, const MfxSurface& surface) {
  namespace s = cmd::mfx_surface_state;
  if (!mfx_surface_valid(surface)) [[unlikely]] return MemStatus::BadArgument;
  // The generated table's header for this command carries pipeline 0 (Mesa's description); 2.1 gives pipeline 2, opcode 0, A 0, B 1.
  Packet p = Packet::command(mfx::kSurfaceState, mfx::kSurfaceStateDwords);
  p.set(s::kHeight, surface.height - 1u);
  p.set(s::kWidth, surface.width - 1u);
  p.set(s::kSurfaceFormat, s::kSurfaceFormat_Planar4208);
  p.set(s::kInterleaveChroma, 1);
  p.set(s::kSurfacePitch, surface.pitch - 1u);
  p.set(s::kTiledSurface, 1);
  p.set(s::kTileWalk, s::kTileWalk_Ymajor);
  p.set(s::kYOffsetForUCb, surface.chroma_row);
  return p.emit(w);
}

MemStatus emit_mfx_pipe_buf_addr_state(IntelMemCommandWriter& w, const MfxPipeBuffers& b) {
  bool ok = buffer_ok(b.pre_deblocking) & buffer_ok(b.post_deblocking) & buffer_ok(b.source) & buffer_ok(b.stream_out) &
            buffer_ok(b.intra_row_store) & buffer_ok(b.deblocking_row_store) & buffer_ok(b.mb_status);
  for (uint64_t r : b.references) ok &= buffer_ok(r);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kPipeBufAddrState, mfx::kPipeBufAddrDwords);
  p.set_offset(address64(1), b.pre_deblocking);
  p.set_offset(address64(2), b.post_deblocking);
  p.set_offset(address64(3), b.source);
  p.set_offset(address64(4), b.stream_out);
  p.set_offset(address64(5), b.intra_row_store);
  p.set_offset(address64(6), b.deblocking_row_store);
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) p.set_offset(address64(7u + i), b.references[i]);
  p.set_offset(address64(23), b.mb_status);
  return p.emit(w);
}

MemStatus emit_mfx_bsp_buf_base_addr_state(IntelMemCommandWriter& w, uint64_t bsd_mpc, uint64_t mpr, uint64_t bitplane) {
  if (!(buffer_ok(bsd_mpc) & buffer_ok(mpr) & buffer_ok(bitplane))) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kBspBufBaseAddrState, mfx::kBspBufBaseDwords);
  p.set_offset(address64(1), bsd_mpc);
  p.set_offset(address64(2), mpr);
  p.set_offset(address64(3), bitplane);
  return p.emit(w);
}

MemStatus emit_mfx_ind_obj_base_decode(IntelMemCommandWriter& w, uint64_t slice_data) {
  if (slice_data == 0 || slice_data >= kAddressLimit || !aligned(slice_data, 4096)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kIndObjBaseAddrState, mfx::kIndObjBaseDwords);
  p.set_offset(address4k(1), slice_data);
  return p.emit(w);
}

MemStatus emit_mfx_ind_obj_base_encode(IntelMemCommandWriter& w, uint64_t vme_output, uint64_t bitstream, uint64_t bitstream_end) {
  const bool ok = vme_output != 0 && vme_output < kAddressLimit && aligned(vme_output, 4096) && bitstream != 0 &&
                  aligned(bitstream, 4096) && aligned(bitstream_end, 4096) && bitstream < bitstream_end && bitstream_end < kAddressLimit;
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kIndObjBaseAddrState, mfx::kIndObjBaseDwords);
  p.set_offset(address4k(3), vme_output);
  p.set_offset(address4k(9), bitstream);
  p.set_offset(address4k(10), bitstream_end);
  return p.emit(w);
}

// ---------------------------------------------------------------- AVC

bool avc_picture_valid(const AvcPicture& p) {
  const uint32_t structure = static_cast<uint32_t>(p.structure);
  const bool structure_ok = structure == 0 || structure == 1 || structure == 3;
  const bool qp_ok = p.chroma_qp_index_offset >= -12 && p.chroma_qp_index_offset <= 12 && p.second_chroma_qp_index_offset >= -12 &&
                     p.second_chroma_qp_index_offset <= 12;
  // Field pictures and MBAFF exist only in streams without frame_mbs_only; a field picture needs an even frame height.
  const bool interlace_ok = (!p.field() || (!p.frame_mbs_only && (p.height_mbs & 1u) == 0)) && (!p.mbaff || !p.frame_mbs_only);
  return mbs_ok(p.width_mbs, p.height_mbs) & structure_ok & qp_ok & interlace_ok & (p.chroma_format_idc <= 1u);
}

MemStatus emit_mfx_avc_img_state(IntelMemCommandWriter& w, const AvcPicture& pic) {
  namespace s = cmd::mfx_avc_img_state;
  if (!avc_picture_valid(pic)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcImgState, mfx::kAvcImgDwords);
  p.set(field(1, 0, 15), (pic.width_mbs * pic.height_mbs) & 0x7FFFu);
  p.set(s::kFrameWidth, pic.width_mbs);
  p.set(s::kFrameHeight, pic.height_mbs);
  p.set(s::kCurrentDecodedImageFrameStoreId, 16);
  p.set(s::kImageStructure, static_cast<uint32_t>(pic.structure));
  p.set_if(pic.scaling_matrices, s::kQmPresent);
  p.set(s::kMonochromePwtDecodingMode, 1);   // "always 1" (3.4)
  p.set_signed(field(3, 16, 5), pic.chroma_qp_index_offset);
  p.set_signed(s::kSecondChromaQpOffset, pic.second_chroma_qp_index_offset);
  p.set_if(pic.field(), s::kFieldPicture);
  p.set_if(pic.mbaff_frame(), s::kMbaffMode);
  p.set_if(pic.frame_mbs_only, s::kFrameMbOnly);
  p.set_if(pic.transform_8x8, s::kX8x8IdctTransformMode);
  p.set_if(pic.direct_8x8_inference, s::kDirect8x8Inference);
  p.set_if(pic.constrained_intra_pred, s::kConstrainedIntraPrediction);
  p.set_if(!pic.reference, s::kNonReferencePicture);
  p.set_if(pic.cabac, s::kEntropyCoding);
  p.set(s::kChromaFormatIdc, pic.chroma_format_idc);
  return p.emit(w);
}

uint32_t avc_qm_dwords(bool with_8x8) { return mfx::kAvcQmFixedDwords + (with_8x8 ? (6u * 16u + 2u * 64u) / 4u : 6u * 16u / 4u); }

MemStatus emit_mfx_avc_qm_state(IntelMemCommandWriter& w, const AvcScalingLists& lists, bool with_8x8) {
  const uint32_t dwords = avc_qm_dwords(with_8x8);
  Packet p = Packet::command(mfx::kAvcQmState, dwords);
  p.set(field(1, 0, 8), with_8x8 ? 0xFFu : 0x3Fu);   // lists present; bits 15:8 (built-in defaults) 0
  for (uint32_t list = 0; list < 6; ++list) put_bytes(p, 2u + list * 4u, lists.list4x4[list], 16);
  if (with_8x8)
    for (uint32_t list = 0; list < 2; ++list) put_bytes(p, 26u + list * 16u, lists.list8x8[list], 64);
  return p.emit(w);
}

MemStatus emit_mfx_avc_directmode_state(IntelMemCommandWriter& w, const AvcDirectMode& d) {
  bool ok = buffer_ok(d.current_mv_top) & buffer_ok(d.current_mv_bottom);
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) ok &= buffer_ok(d.mv_top[i]) & buffer_ok(d.mv_bottom[i]);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcDirectModeState, mfx::kAvcDirectModeDwords);
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) {
    p.set_offset(address64(1u + 2u * i), d.mv_top[i]);
    p.set_offset(address64(2u + 2u * i), d.mv_bottom[i]);
    p.set_dword(35u + 2u * i, static_cast<uint32_t>(d.poc_top[i]));
    p.set_dword(36u + 2u * i, static_cast<uint32_t>(d.poc_bottom[i]));
  }
  p.set_offset(address64(33), d.current_mv_top);
  p.set_offset(address64(34), d.current_mv_bottom);
  p.set_dword(67, static_cast<uint32_t>(d.current_poc_top));
  p.set_dword(68, static_cast<uint32_t>(d.current_poc_bottom));
  return p.emit(w);
}

bool avc_ref_entry_byte(const AvcRefEntry& e, uint8_t* out) {
  if (!e.present) {
    *out = kAvcRefUnused;
    return true;
  }
  if (e.frame && e.bottom) [[unlikely]] return false;   // a whole frame has no field parity
  const uint32_t flags = (e.long_term ? 1u << 6 : 0u) | (e.frame ? 1u << 5 : 0u) | (e.bottom ? 1u : 0u);
  if (!e.slot) {
    *out = static_cast<uint8_t>(kAvcRefNotInSlot | flags);
    return true;
  }
  if (*e.slot >= mfx::kFrameStores) [[unlikely]] return false;
  *out = static_cast<uint8_t>(flags | (*e.slot << 1));
  return true;
}

MemStatus emit_mfx_avc_ref_idx_state(IntelMemCommandWriter& w, uint32_t list, const uint8_t (&entries)[mfx::kRefListEntries]) {
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcRefIdxState, mfx::kAvcRefIdxDwords);
  p.set(cmd::mfx_avc_ref_idx_state::kReferencePictureListSelect, list);
  put_bytes(p, 2, entries, mfx::kRefListEntries);
  return p.emit(w);
}

MemStatus emit_mfx_avc_weightoffset_state(IntelMemCommandWriter& w, uint32_t list, const AvcWeightTable& t) {
  if (list > 1) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcWeightOffsetState, mfx::kAvcWeightOffsetDwords);
  p.set(cmd::mfx_avc_weightoffset_state::kWeightAndOffsetSelect, list);
  for (uint32_t e = 0; e < mfx::kRefListEntries; ++e)
    for (uint32_t pair = 0; pair < 3; ++pair) {
      const uint32_t low = static_cast<uint16_t>(t.entries[e][2u * pair]);
      const uint32_t high = static_cast<uint16_t>(t.entries[e][2u * pair + 1u]);
      p.set_dword(2u + e * 3u + pair, low | (high << 16));
    }
  return p.emit(w);
}

uint32_t avc_weighted_prediction(const AvcSlice& s) {
  if (s.type == AvcSliceType::P) return s.weighted_pred_flag ? 1u : 0u;
  if (s.type == AvcSliceType::B) return s.weighted_bipred_idc;
  return 0;
}

uint32_t avc_weight_lists(const AvcSlice& s) {
  if (s.type == AvcSliceType::P && s.weighted_pred_flag) return 1;
  if (s.type == AvcSliceType::B && s.weighted_bipred_idc == 1) return 2;
  return 0;
}

uint32_t avc_ref_lists(const AvcSlice& s) {
  return s.type == AvcSliceType::P ? 1u : s.type == AvcSliceType::B ? 2u : 0u;
}

AvcMbPosition avc_mb_position(const AvcPicture& pic, uint32_t first_mb_in_slice) {
  AvcMbPosition pos;
  const uint32_t w = pic.width_mbs == 0 ? 1u : pic.width_mbs;
  pos.mb_number = first_mb_in_slice;
  pos.x = first_mb_in_slice % w;
  pos.y = (first_mb_in_slice / w) << (pic.mbaff_frame() ? 1u : 0u);   // macroblock pairs times 2 in an MBAFF frame
  return pos;
}

namespace {

bool avc_slice_valid(const AvcPicture& pic, const AvcSlice& s) {
  const uint32_t type = static_cast<uint32_t>(s.type);
  const uint32_t pic_mbs = pic.width_mbs * pic.picture_height_mbs();
  const uint32_t first_mb = s.first_mb_in_slice << (pic.mbaff_frame() ? 1u : 0u);
  const uint32_t lists = avc_ref_lists(s);
  const bool l0_ok = lists < 1 || (s.num_ref_idx_l0 - 1u) < mfx::kRefListEntries;
  const bool l1_ok = lists < 2 || (s.num_ref_idx_l1 - 1u) < mfx::kRefListEntries;
  return type <= 2u && first_mb < pic_mbs && s.luma_log2_weight_denom <= 7u && s.chroma_log2_weight_denom <= 7u && l0_ok && l1_ok &&
         s.slice_alpha_c0_offset_div2 >= -6 && s.slice_alpha_c0_offset_div2 <= 6 && s.slice_beta_offset_div2 >= -6 &&
         s.slice_beta_offset_div2 <= 6 && s.slice_qp <= 51u && s.cabac_init_idc <= 2u && s.disable_deblocking_filter_idc <= 2u &&
         s.weighted_bipred_idc <= 2u;
}

}  // namespace

MemStatus emit_mfx_avc_slice_state(IntelMemCommandWriter& w, const AvcPicture& pic, const AvcSlice& s, const AvcSlice* next,
                                   bool zero_refs) {
  namespace c = cmd::mfx_avc_slice_state;
  if (!avc_picture_valid(pic) || !avc_slice_valid(pic, s)) [[unlikely]] return MemStatus::BadArgument;
  if (next != nullptr && next->first_mb_in_slice <= s.first_mb_in_slice) [[unlikely]] return MemStatus::BadArgument;
  if (next != nullptr && !avc_slice_valid(pic, *next)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t lists = zero_refs ? 0u : avc_ref_lists(s);
  const bool implicit = s.type == AvcSliceType::B && s.weighted_bipred_idc == 2;
  const AvcMbPosition pos = avc_mb_position(pic, s.first_mb_in_slice);
  AvcMbPosition next_pos;
  if (next != nullptr) next_pos = avc_mb_position(pic, next->first_mb_in_slice);
  else next_pos.y = pic.picture_height_mbs();

  Packet p = Packet::command(mfx::kAvcSliceState, mfx::kAvcSliceDwords);
  p.set(c::kSliceType, static_cast<uint32_t>(s.type));
  p.set(c::kLog2WeightDenominatorLuma, implicit ? 5u : s.luma_log2_weight_denom);
  p.set(c::kLog2WeightDenominatorChroma, implicit ? 5u : s.chroma_log2_weight_denom);
  p.set(c::kNumberOfReferencePicturesInInterPredictionList0, lists >= 1 ? s.num_ref_idx_l0 : 0u);
  p.set(c::kNumberOfReferencePicturesInInterPredictionList1, lists >= 2 ? s.num_ref_idx_l1 : 0u);
  p.set_signed(c::kSliceAlphaC0OffsetDiv2, s.slice_alpha_c0_offset_div2);
  p.set_signed(c::kSliceBetaOffsetDiv2, s.slice_beta_offset_div2);
  p.set(c::kSliceQuantizationParameter, s.slice_qp);
  p.set(c::kCabacInitIdc, s.cabac_init_idc);
  p.set(c::kDisableDeblockingFilterIndicator, s.disable_deblocking_filter_idc);
  p.set_if(s.direct_spatial_mv_pred, c::kDirectPredictionType, c::kDirectPredictionType_Spatial);
  p.set(c::kWeightedPredictionIndicator, avc_weighted_prediction(s));
  p.set(c::kSliceStartMbNumber, pos.mb_number);
  p.set(c::kSliceHorizontalPosition, pos.x);
  p.set(c::kSliceVerticalPosition, pos.y);
  p.set(c::kNextSliceHorizontalPosition, next_pos.x);
  p.set(c::kNextSliceVerticalPosition, next_pos.y);
  p.set_if(next == nullptr, c::kLastSliceGroup);
  return p.emit(w);
}

MemStatus emit_mfd_avc_bsd_object(IntelMemCommandWriter& w, const AvcSlice& s) {
  namespace c = cmd::mfd_avc_bsd_object;
  if (s.data_offset > s.data_size || (s.first_mb_bit_offset >> 3) > 0xFFFFu) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kAvcBsdObject, mfx::kAvcBsdDwords);
  p.set(c::kIndirectBsdDataLength, s.data_size - s.data_offset);
  p.set(c::kIndirectBsdDataStartAddress, s.data_offset);
  p.set(field(4, 0, 3), 7u - (s.first_mb_bit_offset & 7u));
  p.set(field(4, 6, 1), 1);
  p.set(field(4, 7, 1), 1);
  p.set(field(4, 16, 16), s.first_mb_bit_offset >> 3);
  return p.emit(w);
}

namespace {

MemStatus emit_phantom(IntelMemCommandWriter& w, const AvcMbPosition& at, const AvcMbPosition& next) {
  namespace c = cmd::mfx_avc_slice_state;
  if (!w.room(kAvcPhantomDwords)) [[unlikely]] return MemStatus::NoSpace;
  Packet p = Packet::command(mfx::kAvcSliceState, mfx::kAvcSliceDwords);
  p.set(c::kSliceStartMbNumber, at.mb_number);
  p.set(c::kSliceHorizontalPosition, at.x);
  p.set(c::kSliceVerticalPosition, at.y);
  p.set(c::kNextSliceHorizontalPosition, next.x);
  p.set(c::kNextSliceVerticalPosition, next.y);
  const Packet bsd = Packet::command(mfx::kAvcBsdObject, mfx::kAvcBsdDwords);
  const MemStatus status = p.emit(w);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return bsd.emit(w);
}

}  // namespace

MemStatus emit_avc_phantom_slice_first(IntelMemCommandWriter& w, const AvcPicture& pic, const AvcSlice& first_real) {
  if (!avc_picture_valid(pic) || first_real.first_mb_in_slice == 0 || !avc_slice_valid(pic, first_real)) [[unlikely]]
    return MemStatus::BadArgument;
  return emit_phantom(w, AvcMbPosition{}, avc_mb_position(pic, first_real.first_mb_in_slice));
}

MemStatus emit_avc_phantom_slice_last(IntelMemCommandWriter& w, const AvcPicture& pic) {
  if (!avc_picture_valid(pic)) [[unlikely]] return MemStatus::BadArgument;
  AvcMbPosition at;
  at.y = pic.picture_height_mbs();
  at.mb_number = pic.width_mbs * pic.height_mbs / (pic.field() ? 2u : 1u);
  return emit_phantom(w, at, AvcMbPosition{});
}

// ---------------------------------------------------------------- MPEG-2

const uint8_t kMpeg2ZigZag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

bool Mpeg2Picture::top_field_first_bit() const {
  if (!field()) return top_field_first;
  const bool top = picture_structure == 1;
  // The first field is the top one when the top field comes first; the second field is the other one.
  return first_field ? top : !top;
}

MemStatus emit_mfx_mpeg2_pic_state(IntelMemCommandWriter& w, const Mpeg2Picture& pic) {
  namespace c = cmd::mfx_mpeg2_pic_state;
  bool ok = mbs_ok(pic.width_mbs, pic.height_mbs) && (pic.picture_coding_type - 1u) < 3u && (pic.picture_structure - 1u) < 3u &&
            pic.intra_dc_precision <= 3u && (!pic.field() || (pic.height_mbs & 1u) == 0);
  for (const auto& dir : pic.f_code)
    for (uint32_t f : dir) ok &= f <= 15u;
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kMpeg2PicState, mfx::kMpeg2PicDwords);
  p.set_if(pic.alternate_scan, c::kScanOrder);
  p.set_if(pic.intra_vlc_format, c::kIntraVlcFormat);
  p.set_if(pic.q_scale_type, c::kQuantizerScaleType);
  p.set_if(pic.concealment_motion_vectors, c::kConcealmentMv);
  p.set_if(pic.frame_pred_frame_dct, c::kFramePredictionFrameDct);
  p.set_if(pic.top_field_first_bit(), c::kTopFieldFirst);
  p.set(c::kPictureStructure, pic.picture_structure);
  p.set(c::kIntraDcPrecision, pic.intra_dc_precision);
  p.set(c::kFCode00, pic.f_code[0][0]);
  p.set(c::kFCode01, pic.f_code[0][1]);
  p.set(c::kFCode10, pic.f_code[1][0]);
  p.set(c::kFCode11, pic.f_code[1][1]);
  p.set(field(2, 9, 2), pic.picture_coding_type);   // the driver's placement (3.5); the table's field starts at bit 0
  p.set(c::kFrameWidthInMbs, pic.width_mbs);
  p.set(c::kFrameHeightInMbs, pic.picture_height_mbs());
  return p.emit(w);
}

MemStatus emit_mfx_mpeg2_qm_state(IntelMemCommandWriter& w, uint32_t type, const uint8_t (&zigzag_matrix)[64]) {
  if (type > 1) [[unlikely]] return MemStatus::BadArgument;
  uint8_t raster[64] = {};
  for (uint32_t i = 0; i < 64; ++i) raster[kMpeg2ZigZag[i]] = zigzag_matrix[i];
  Packet p = Packet::command(mfx::kMpeg2QmState, mfx::kMpeg2QmDwords);
  p.set(cmd::mfx_mpeg2_qm_state::kQmType, type);
  put_bytes(p, 2, raster, 64);
  return p.emit(w);
}

void mpeg2_fix_positions(const Mpeg2Picture& pic, ArrayView<Mpeg2Slice> slices) {
  if (!pic.field()) return;
  bool beyond = false;
  for (const Mpeg2Slice& s : slices) beyond |= s.vertical_position >= pic.picture_height_mbs();
  if (!beyond) return;
  for (Mpeg2Slice& s : slices) s.vertical_position /= 2u;
}

MemStatus emit_mfd_mpeg2_bsd_object(IntelMemCommandWriter& w, const Mpeg2Picture& pic, const Mpeg2Slice& s, const Mpeg2Slice* next) {
  namespace c = cmd::mfd_mpeg2_bsd_object;
  const uint32_t rows = pic.picture_height_mbs();
  const uint32_t byte_skip = s.mb_bit_offset >> 3;
  if (!mbs_ok(pic.width_mbs, pic.height_mbs) || s.vertical_position >= rows || s.horizontal_position >= pic.width_mbs ||
      byte_skip > s.data_size || (s.quantiser_scale_code - 1u) >= 31u || s.data_offset > 0x1FFFFFFFu - byte_skip) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t here = s.vertical_position * pic.width_mbs + s.horizontal_position;
  uint32_t end = rows * pic.width_mbs;
  if (next != nullptr) {
    if (next->vertical_position >= rows || next->horizontal_position >= pic.width_mbs) [[unlikely]] return MemStatus::BadArgument;
    end = next->vertical_position * pic.width_mbs + next->horizontal_position;
  }
  if (end <= here || end - here > 0xFFu) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kMpeg2BsdObject, mfx::kMpeg2BsdDwords);
  p.set(c::kIndirectDataLength, s.data_size - byte_skip);
  p.set(c::kIndirectDataStartAddress, s.data_offset + byte_skip);
  p.set(field(3, 0, 3), s.mb_bit_offset & 7u);
  p.set_if(next == nullptr, field(3, 3, 1));
  p.set_if(next == nullptr, field(3, 5, 1));
  p.set(field(3, 8, 8), end - here);
  p.set(field(3, 16, 8), s.vertical_position);
  p.set(field(3, 24, 8), s.horizontal_position);
  p.set(field(4, 24, 5), s.quantiser_scale_code);
  return p.emit(w);
}

// ---------------------------------------------------------------- VC-1

const uint8_t kVc1BFractionScale[21] = {128, 85, 170, 64, 192, 51, 102, 153, 204, 43, 215, 37, 74, 111, 148, 185, 222, 32, 96, 160, 224};

bool vc1_overlap_smoothing(const Vc1Picture& pic) {
  if (!pic.overlap_flag) return false;
  const bool high_q = pic.pquant >= 9;
  const bool intra = pic.type == Vc1PictureType::I || pic.type == Vc1PictureType::BI;
  if (pic.profile != Vc1Profile::Advanced) return high_q && pic.type != Vc1PictureType::B;
  if (intra) return high_q || pic.conditional_overlap != 0;
  return pic.type == Vc1PictureType::P && high_q;
}

uint32_t vc1_engine_picture_type(const Vc1Picture& pic) {
  return pic.type == Vc1PictureType::Skipped ? static_cast<uint32_t>(Vc1PictureType::P) : static_cast<uint32_t>(pic.type);
}

uint32_t vc1_backward_reference_distance(const Vc1Picture& pic) {
  if (pic.type != Vc1PictureType::B || pic.bfraction > 20u) return 0;
  const uint32_t scaled = (uint32_t{kVc1BFractionScale[pic.bfraction]} * pic.reference_distance) >> 8;
  const int32_t brfd = static_cast<int32_t>(pic.reference_distance) - static_cast<int32_t>(scaled) - 1;
  return brfd < 0 ? 0u : static_cast<uint32_t>(brfd);
}

namespace {

bool vc1_picture_valid(const Vc1Picture& p) {
  const uint32_t condover = p.conditional_overlap;
  return mbs_ok(p.width_mbs, p.height_mbs) && static_cast<uint32_t>(p.profile) <= 2u && static_cast<uint32_t>(p.type) <= 4u &&
         (condover == 0 || condover == 2 || condover == 3) && p.dq_profile <= 3u && p.dq_edge_mask <= 15u && (p.pquant - 1u) < 31u &&
         p.alt_pquant <= 31u && p.reference_distance <= 31u && p.mv_mode <= 3u && p.extended_mv_range <= 3u &&
         p.extended_dmv_range <= 3u && p.raw_bitplanes <= 0x7Fu && p.cbp_table <= 7u && p.intra_transform_dc_table <= 1u &&
         p.ac_coding_set_idx1 <= 3u && p.ac_coding_set_idx2 <= 3u && p.mb_mode_table <= 7u && p.frame_level_transform_type <= 3u &&
         p.two_mv_block_pattern_table <= 3u && p.four_mv_block_pattern_table <= 3u && p.mv_table <= 7u && p.bfraction <= 20u &&
         p.luma_scale <= 63u && p.luma_shift <= 63u && p.interpolation <= 2u;
}

}  // namespace

MemStatus emit_mfx_vc1_pic_state(IntelMemCommandWriter& w, const Vc1Picture& pic) {
  namespace c = cmd::mfx_vc1_pic_state;
  if (!vc1_picture_valid(pic)) [[unlikely]] return MemStatus::BadArgument;
  // Interlaced frames and field pictures: the driver rejects them and no public source programs them (Video 1, 6).
  if (pic.frame_coding_mode != 0) [[unlikely]] return MemStatus::Unsupported;
  const bool intra = pic.type == Vc1PictureType::I || pic.type == Vc1PictureType::BI;
  const bool skipped = pic.type == Vc1PictureType::Skipped;
  Packet p = Packet::command(mfx::kVc1PicState, mfx::kVc1PicDwords);
  p.set(c::kPictureWidthInMbs, pic.width_mbs);
  p.set(c::kPictureHeightInMbs, pic.height_mbs);
  p.set(c::kFrameCodingMode, c::kFrameCodingMode_ProgressiveFramePicture);
  p.set(c::kPictureType, vc1_engine_picture_type(pic));
  p.set(c::kCondover, pic.conditional_overlap);
  p.set_if(pic.pic_quantizer_type, c::kPqUniform);
  p.set_if(pic.half_qp, c::kHalfQp);
  p.set(c::kAlternativePqConfiguration, pic.dq_profile);
  p.set(c::kAlternativePqEdgeMask, pic.dq_edge_mask);
  p.set(c::kPqValue, pic.pquant);
  p.set_if(pic.implicit_quantizer, c::kImplicitQuantizer);
  p.set_if(vc1_overlap_smoothing(pic), c::kOverlapSmoothingEnable);
  p.set_if(pic.loop_filter, c::kLoopFilterEnable);
  p.set(c::kAlternativePqValue, pic.alt_pquant);
  p.set(c::kConcealmentEnable, 1);
  p.set_if(pic.sync_marker, c::kSyncMarker);
  p.set(c::kFrfdReferenceDistance, pic.reference_distance);
  p.set(c::kUnifiedMvMode, pic.mv_mode);
  p.set_if(pic.fast_uvmc, c::kFastUvMotionCompensation);
  p.set_if(pic.four_mv_switch, c::kFourMvSwitch);
  p.set(c::kExtendedMvRange, pic.extended_mv_range);
  p.set(c::kExtendedDmvRange, pic.extended_dmv_range);
  p.set(field(3, 16, 7), skipped ? 0u : pic.raw_bitplanes);
  p.set_if(skipped || pic.bitplane_present, c::kBitplaneBufferPresent);
  p.set(c::kCodedBlockPatternTable, pic.cbp_table);
  p.set(c::kIntraTransformDcTable, pic.intra_transform_dc_table);
  p.set(c::kPictureLevelTransformChromaAcCodingSetIndex, pic.ac_coding_set_idx1);
  p.set(c::kPictureLevelTransformLumaAcCodingSetIndex, intra ? pic.ac_coding_set_idx2 : pic.ac_coding_set_idx1);
  p.set(c::kMbModeTable, pic.mb_mode_table);
  p.set_if(pic.mb_level_transform_type, c::kMbTransformType);
  p.set(c::kPictureLevelTransformType, pic.frame_level_transform_type);
  p.set(c::kX2MvBlockPatternTable, pic.two_mv_block_pattern_table);
  p.set(c::kX4MvBlockPatternTable, pic.four_mv_block_pattern_table);
  p.set(c::kMvTable, pic.mv_table);
  p.set(c::kScaleFactor, pic.type == Vc1PictureType::B ? kVc1BFractionScale[pic.bfraction] : 0u);
  p.set(c::kBitplaneBufferPitch, (pic.width_mbs + 1u) / 2u - 1u);
  p.set(c::kBrfdReferenceDistance, vc1_backward_reference_distance(pic));
  p.set_if(pic.type == Vc1PictureType::B && pic.backward_reference_is_p, c::kDmvSurfaceValid);
  return p.emit(w);
}

MemStatus emit_mfx_vc1_pred_pipe_state(IntelMemCommandWriter& w, const Vc1Picture& pic) {
  namespace c = cmd::mfx_vc1_pred_pipe_state;
  if (!vc1_picture_valid(pic)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kVc1PredPipeState, mfx::kVc1PredPipeDwords);
  p.set(c::kVc1Profile, static_cast<uint32_t>(pic.profile));
  p.set_if(pic.rounding_control, c::kInterpolationRounderControl);
  if (pic.intensity_compensation) {
    p.set(field(2, 0, 6), pic.luma_scale);
    p.set(field(2, 16, 6), pic.luma_shift);
    p.set(c::kVinIntensityCompensationSingleForwardEnable, 1);
  }
  p.set_if(pic.range_reduction_frame, c::kRangeReduction);
  p.set_if(pic.fast_uvmc, c::kFastUvCompensation);
  p.set(c::kMvMode, pic.interpolation);
  return p.emit(w);
}

MemStatus emit_mfx_vc1_directmode_state(IntelMemCommandWriter& w, uint64_t write_buffer, uint64_t read_buffer) {
  if (!(buffer_ok(write_buffer) & buffer_ok(read_buffer))) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kVc1DirectModeState, mfx::kVc1DirectModeDwords);
  p.set_offset(address64(1), write_buffer);
  p.set_offset(address64(2), read_buffer);
  return p.emit(w);
}

uint32_t vc1_bitplane_bytes(uint32_t w, uint32_t h) { return (w + 1u) / 2u * h; }

bool vc1_pack_bitplane(uint32_t w, uint32_t h, ArrayView<const uint8_t> values, ArrayView<uint8_t> out) {
  if (!mbs_ok(w, h) || values.size() < uint64_t{w} * h || out.size() < vc1_bitplane_bytes(w, h)) [[unlikely]] return false;
  const uint32_t pitch = (w + 1u) / 2u;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < pitch; ++x) {
      const uint32_t even = values[y * w + 2u * x];
      const uint32_t odd = 2u * x + 1u < w ? values[y * w + 2u * x + 1u] : 0u;
      if ((even | odd) > 15u) [[unlikely]] return false;
      out[y * pitch + x] = static_cast<uint8_t>(even | (odd << 4));
    }
  return true;
}

bool vc1_skipped_bitplane(uint32_t w, uint32_t h, ArrayView<uint8_t> out) {
  if (!mbs_ok(w, h) || out.size() < vc1_bitplane_bytes(w, h)) [[unlikely]] return false;
  const uint32_t pitch = (w + 1u) / 2u;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < pitch; ++x) out[y * pitch + x] = 2u * x + 1u < w ? 0x22u : 0x02u;
  return true;
}

MemStatus emit_mfd_vc1_bsd_object(IntelMemCommandWriter& w, const Vc1Slice& s, uint32_t next_row) {
  namespace c = cmd::mfd_vc1_bsd_object;
  const uint32_t byte_skip = s.mb_bit_offset >> 3;
  if (byte_skip > s.data_size || s.data_offset > 0x1FFFFFFFu - byte_skip || s.vertical_position >= next_row ||
      next_row > mfx::kMaxHeightMbs) [[unlikely]]
    return MemStatus::BadArgument;
  Packet p = Packet::command(mfx::kVc1BsdObject, mfx::kVc1BsdDwords);
  p.set(c::kIndirectDataLength, s.data_size - byte_skip);
  p.set(c::kIndirectDataStartAddress, s.data_offset + byte_skip);
  p.set(c::kFirstMbBitOffset, s.mb_bit_offset & 7u);
  p.set(c::kNextSliceStartVerticalPosition, next_row);
  p.set(c::kSliceStartVerticalPosition, s.vertical_position);
  return p.emit(w);
}

}  // namespace hardware::intel_gen6
