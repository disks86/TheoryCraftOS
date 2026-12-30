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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7MediaLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7MfxCommand.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

namespace m7 = media::gen7;
namespace m75 = media::gen75;
using Command = mfx_detail::MfxCommand;

bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1u)) == 0; }
bool buffer_ok(uint32_t address) { return aligned(address, mfx::kBufferAlign); }   // 0 (none) passes

uint32_t pipe_buf_dwords(MfxForm f) { return mfx_long(f) ? mfx::kPipeBufLongDwords : mfx::kPipeBufShortDwords; }
uint32_t ind_obj_dwords(MfxForm f) { return mfx_long(f) ? mfx::kIndObjLongDwords : mfx::kIndObjShortDwords; }
uint32_t bsp_dwords(MfxForm f) { return mfx_long(f) ? mfx::kBspLongDwords : mfx::kBspShortDwords; }
uint32_t img_dwords(MfxForm f) { return mfx_gen75(f) ? mfx::kAvcImgStateGen75Dwords : mfx::kAvcImgStateGen7Dwords; }
uint32_t direct_dwords(MfxForm f) { return mfx_long(f) ? mfx::kAvcDirectModeLongDwords : mfx::kAvcDirectModeShortDwords; }
uint32_t pak_dwords(MfxForm f) { return mfx_gen75(f) ? mfc::kPakObjectGen75Dwords : mfc::kPakObjectGen7Dwords; }

// The engine's slice types (AVC_SLICE_STATE DW1).
constexpr uint32_t kSliceP = 0, kSliceB = 1, kSliceI = 2;

bool pak_macroblock_ok(const AvcPakMacroblock& mb, uint32_t slice_type) {
  if (mb.x > 0xFFu || mb.y > 0xFFu || mb.qp > 51 || mb.target_size > 0xFFu || mb.max_size > 0xFFu) [[unlikely]] return false;
  if (!mb.intra) {
    // An inter macroblock exists only in P and B slices, and its vectors are in the indirect MV object.
    if (slice_type == kSliceI || mb.mv_count == 0 || mb.mv_count > 0x3FFu || mb.mv_offset >= (1u << 29)) [[unlikely]] return false;
  }
  return true;
}

bool slice_ok(const AvcEncodePicture& p, const AvcEncodeSlice& s) {
  if (s.type > kSliceI || s.qp > 51 || s.cabac_init_idc > 2 || s.disable_deblocking_filter_idc > 2) [[unlikely]] return false;
  if (s.slice_alpha_c0_offset_div2 < -6 || s.slice_alpha_c0_offset_div2 > 6 || s.slice_beta_offset_div2 < -6 ||
      s.slice_beta_offset_div2 > 6) [[unlikely]]
    return false;
  // Rule 8 from the other side: a slice names exactly the references its type reads.
  const bool l0 = s.type != kSliceI, l1 = s.type == kSliceB;
  if (l0 ? (s.num_ref_idx_l0 == 0 || s.num_ref_idx_l0 > mfx::kRefIdxEntries) : s.num_ref_idx_l0 != 0) [[unlikely]] return false;
  if (l1 ? (s.num_ref_idx_l1 == 0 || s.num_ref_idx_l1 > mfx::kRefIdxEntries) : s.num_ref_idx_l1 != 0) [[unlikely]] return false;
  const uint32_t mbs = p.width_mbs * p.height_mbs;
  if (s.mb_count == 0 || s.first_mb >= mbs || s.mb_count > mbs - s.first_mb || s.macroblocks.size() != s.mb_count) [[unlikely]]
    return false;
  if (s.headers.size() == 0) [[unlikely]] return false;
  for (const MfcInsert& h : s.headers)
    if (mfc_insert_dwords(h) == 0) [[unlikely]] return false;
  uint32_t n = s.first_mb;
  for (const AvcPakMacroblock& mb : s.macroblocks) {
    if (mb.x != n % p.width_mbs || mb.y != n / p.width_mbs || !pak_macroblock_ok(mb, s.type)) [[unlikely]] return false;
    ++n;
  }
  return true;
}

uint64_t slice_dwords(MfxForm form, const AvcEncodeSlice& s) {
  uint64_t n = mfx::kAvcSliceStateDwords;
  for (const MfcInsert& h : s.headers) n += mfc_insert_dwords(h);
  n += uint64_t(s.mb_count) * pak_dwords(form);
  return n;
}

bool any_inter(const AvcEncodeJob& job) {
  for (const AvcEncodeSlice& s : job.slices)
    for (const AvcPakMacroblock& mb : s.macroblocks)
      if (!mb.intra) return true;
  return false;
}
bool any_type(const AvcEncodeJob& job, uint32_t type) {
  for (const AvcEncodeSlice& s : job.slices)
    if (s.type == type) return true;
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------- common commands

MemStatus mfc_pipe_mode_select(IntelMemCommandWriter& w, uint32_t standard) {
  namespace c = m7::mfx_pipe_mode_select;
  if (standard != mfx::kStandardAvc && standard != mfx::kStandardMpeg2) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kPipeModeSelectDwords);
  cmd.put(c::kStandardSelect, standard);
  cmd.put(c::kCodecSelect, c::kCodecSelect_Encode);
  cmd.put(c::kPostDeblockingOutputEnable, 1);
  cmd.put(c::kStreamOutEnable, 1);
  return cmd.emit(w);
}

MemStatus mfc_pipe_buf_addr_state(IntelMemCommandWriter& w, MfxForm form, const MfcPipeBuffers& b) {
  if (b.reconstructed == 0 || b.source == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!buffer_ok(b.reconstructed) || !buffer_ok(b.source) || !buffer_ok(b.stream_out) || !buffer_ok(b.intra_row) ||
      !buffer_ok(b.deblocking_row) || !buffer_ok(b.mb_status)) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint32_t r : b.reference)
    if (!buffer_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  if (mfx_long(form)) {
    namespace c = m75::mfx_pipe_buf_addr_state;
    Command cmd(c::kHeader, mfx::kPipeBufLongDwords);
    cmd.set(c::kPostDeblockingDestinationAddress.dword, b.reconstructed);
    cmd.set(c::kOriginalUncompressedPictureSourceAddress.dword, b.source);
    cmd.set(c::kStreamOutDataDestinationAddress.dword, b.stream_out);
    cmd.set(c::kIntraRowStoreScratchBufferAddress.dword, b.intra_row);
    cmd.set(c::kDeblockingFilterRowStoreScratchAddress.dword, b.deblocking_row);
    for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) cmd.set(c::kGroup0.first_dword + 2u * i, b.reference[i]);
    cmd.set(c::kMbStatusBufferAddress.dword, b.mb_status);
    return cmd.emit(w);
  }
  namespace c = m7::mfx_pipe_buf_addr_state;
  Command cmd(c::kHeader, mfx::kPipeBufShortDwords);
  cmd.set(c::kPostDeblockingDestinationAddress.dword, b.reconstructed);
  cmd.set(c::kOriginalUncompressedPictureSourceAddress.dword, b.source);
  cmd.set(c::kStreamOutDataDestinationAddress.dword, b.stream_out);
  cmd.set(c::kIntraRowStoreScratchBufferAddress.dword, b.intra_row);
  cmd.set(c::kDeblockingFilterRowStoreScratchBufferAddress.dword, b.deblocking_row);
  for (uint32_t i = 0; i < mfx::kReferenceSlots; ++i) cmd.set(c::kGroup0.first_dword + i, b.reference[i]);
  cmd.set(c::kMbStatusBufferAddress.dword, b.mb_status);
  return cmd.emit(w);
}

MemStatus mfc_ind_obj_base_addr_state(IntelMemCommandWriter& w, MfxForm form, uint32_t mv, uint32_t pak_start, uint32_t pak_end) {
  if (!aligned(mv, mfx::kTileBytes) || pak_start == 0 || !aligned(pak_start, mfx::kTileBytes) || !aligned(pak_end, mfx::kTileBytes) ||
      pak_end <= pak_start) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t mv_bound = mv != 0 ? mfx::kBitstreamBound : 0u;
  if (mfx_long(form)) {
    namespace c = m75::mfx_ind_obj_base_addr_state;
    Command cmd(c::kHeader, mfx::kIndObjLongDwords);
    cmd.set(c::kMfxIndirectMvObjectAddress.dword, mv);
    cmd.set(c::kMfxIndirectMvObjectAccessUpperBound.dword, mv_bound);
    cmd.set(c::kMfcIndirectPakBseObjectAddress.dword, pak_start);
    // The companion stops at the PAK-BSE address; every other object's bound is three dwords after its address.
    static_assert(c::kMfxIndirectMvObjectAccessUpperBound.dword == c::kMfxIndirectMvObjectAddress.dword + 3u &&
                      c::kMfdIndirectItDblkObjectAccessUpperBound.dword == c::kMfdIndirectItDblkObjectAddress.dword + 3u,
                  "the long form keeps each bound three dwords after its address");
    cmd.set(c::kMfcIndirectPakBseObjectAddress.dword + 3u, pak_end);
    return cmd.emit(w);
  }
  namespace c = m7::mfx_ind_obj_base_addr_state;
  Command cmd(c::kHeader, mfx::kIndObjShortDwords);
  cmd.set(c::kMfxIndirectMvObjectAddress.dword, mv);
  cmd.set(c::kMfxIndirectMvObjectAccessUpperBound.dword, mv_bound);
  cmd.set(c::kMfcIndirectPakBseObjectAddress.dword, pak_start);
  cmd.set(c::kMfcIndirectPakBseObjectAccessUpperBound.dword, pak_end);
  return cmd.emit(w);
}

MemStatus mfc_fqm_flat(IntelMemCommandWriter& w, uint32_t type) {
  namespace c = media::common::mfx_fqm_state;
  if (type > mfx::kQmAvc8x8Inter) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfc::kFqmStateDwords);
  cmd.put(c::kAvc, type);
  const uint32_t payload = type >= mfx::kQmAvc8x8Intra ? mfc::kFqm8x8PayloadDwords : mfc::kFqm4x4PayloadDwords;
  for (uint32_t i = 0; i < payload; ++i) cmd.set(c::kForwardQuantizerMatrix.first_dword + i, mfc::kFqmFlatEntry * 0x10001u);
  return cmd.emit(w);
}

MemStatus mfc_qm_flat(IntelMemCommandWriter& w, uint32_t type) {
  if (type > mfx::kQmAvc8x8Inter) [[unlikely]] return MemStatus::BadArgument;
  uint8_t flat[64];
  for (uint8_t& e : flat) e = 16;
  const uint32_t n = type >= mfx::kQmAvc8x8Intra ? 64u : 48u;
  return mfx_qm_state(w, type, ArrayView<const uint8_t>(flat, n));
}

// ---------------------------------------------------------------------------------------------------------- AVC picture

bool avc_encode_picture_ok(const AvcEncodePicture& p) {
  if (p.width_mbs == 0 || p.width_mbs > mfx::kMaxMbs || p.height_mbs == 0 || p.height_mbs > mfx::kMaxMbs) [[unlikely]] return false;
  if (p.chroma_qp_index_offset < -12 || p.chroma_qp_index_offset > 12) [[unlikely]] return false;
  if (p.minimum_frame_size > 0xFFFFu || p.intra_mb_max_bits > 0xFFFu || p.inter_mb_max_bits > 0xFFFu) [[unlikely]] return false;
  // A slice's next position (row H for the last) and the macroblock positions are 8-bit fields.
  if (p.height_mbs > 0xFFu) [[unlikely]] return false;
  return true;
}

MemStatus avc_encode_img_state(IntelMemCommandWriter& w, MfxForm form, const AvcEncodePicture& p) {
  namespace c = m7::mfx_avc_img_state;
  static_assert(c::kMinimumFrameSize.dword == m75::mfx_avc_img_state::kMinimumFrameSize.dword &&
                    c::kNonFirstPass.shift == m75::mfx_avc_img_state::kNonFirstPass.shift &&
                    c::kFrameBitrateMaxDelta.dword == m75::mfx_avc_img_state::kFrameBitrateMaxDelta.dword &&
                    c::kSliceDeltaQpMin3.shift == m75::mfx_avc_img_state::kSliceDeltaQpMin3.shift,
                "the Gen7 and Gen7.5 AVC_IMG_STATE place the encode fields of DW4 to DW11 alike");
  if (!avc_encode_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, img_dwords(form));
  cmd.put(c::kFrameSize, p.width_mbs * p.height_mbs - 1u);
  cmd.put(c::kFrameWidth, p.width_mbs - 1u);
  cmd.put(c::kFrameHeight, p.height_mbs - 1u);
  cmd.put(c::kImageStructure, c::kImageStructure_FramePicture);
  cmd.put_signed(c::kFirstChromaQpOffset, p.chroma_qp_index_offset);
  cmd.put_signed(c::kSecondChromaQpOffset, p.chroma_qp_index_offset);
  cmd.put(c::kFrameMbOnly, 1);
  cmd.put(c::kF8x8IdctTransformMode, p.transform_8x8 ? 1u : 0u);
  cmd.put(c::kDirect8x8Inference, p.direct_8x8_inference ? 1u : 0u);
  cmd.put(c::kConstrainedIntraPrediction, p.constrained_intra_pred ? 1u : 0u);
  cmd.put(c::kNonReferencePicture, p.reference ? 0u : 1u);
  cmd.put(c::kEntropyCodingSyncEnable, p.cabac ? 1u : 0u);   // the CABAC flag (see avc_img_state)
  cmd.put(c::kChromaFormatIdc, c::kChromaFormatIdc_420Picture);
  cmd.put(c::kMvUnpackedEnable, 1);
  cmd.put(c::kMinimumFrameSize, p.minimum_frame_size);
  cmd.put(c::kIntraMbMaxBitControl, 1);
  cmd.put(c::kInterMbMaxBitControl, 1);
  cmd.put(c::kFrameBitrateMaxReport, 1);
  cmd.put(c::kFrameBitrateMinReport, 1);
  cmd.put(c::kMbLevelRateControl, p.mb_rate_control ? 1u : 0u);
  cmd.put(c::kNonFirstPass, p.non_first_pass ? 1u : 0u);
  cmd.put(c::kIntraMbConformanceMaxSize, p.intra_mb_max_bits);
  cmd.put(c::kInterMbConformanceMaxSize, p.inter_mb_max_bits);
  // The source's slice QP delta limits (+4, +3, +2, +1 and -5 .. -2) and frame bit-rate words.
  cmd.put(c::kSliceDeltaQpMax0, 4);
  cmd.put(c::kSliceDeltaQpMax1, 3);
  cmd.put(c::kSliceDeltaQpMax2, 2);
  cmd.put(c::kSliceDeltaQpMax3, 1);
  cmd.put(c::kSliceDeltaQpMin0, 0xFB);
  cmd.put(c::kSliceDeltaQpMin1, 0xFC);
  cmd.put(c::kSliceDeltaQpMin2, 0xFD);
  cmd.put(c::kSliceDeltaQpMin3, 0xFE);
  cmd.put(c::kFrameBitrateMin, 0x1004);
  cmd.put(c::kFrameBitrateMax, 0x060);
  cmd.put(c::kFrameBitrateMaxUnit, 1);
  cmd.put(c::kFrameBitrateMinDelta, 0x0001);
  cmd.put(c::kFrameBitrateMaxDelta, 0x0080);
  return cmd.emit(w);
}

// ---------------------------------------------------------------------------------------------------------- PAK object

MemStatus avc_pak_object(IntelMemCommandWriter& w, MfxForm form, const AvcPakMacroblock& mb, bool last) {
  namespace c = m7::mfc_avc_pak_object;
  static_assert(c::kGroup0.first_dword == m75::mfc_avc_pak_object::kGroup0.first_dword &&
                    c::kIndirectPakMvDataLength.bits == m75::mfc_avc_pak_object::kIndirectPakMvDataLength.bits,
                "both generations place DW1 to DW10 alike");
  if (!pak_macroblock_ok(mb, mb.intra ? kSliceI : kSliceP)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, pak_dwords(form));
  const uint32_t d = c::kGroup0.first_dword;   // DW3, the first inline dword
  if (mb.intra) {
    cmd.set(d + 0u, mfc::kPakIntraCodedDc | (mb.mode & 0xFFFFu));
    cmd.set(d + 4u, mb.intra_modes[0]);
    cmd.set(d + 5u, mb.intra_modes[1]);
    cmd.set(d + 6u, mb.intra_modes[2] & 0xFCu);
  } else {
    cmd.put(c::kIndirectPakMvDataLength, mb.mv_count);
    cmd.put(c::kIndirectPakMvDataStartAddressOffset, mb.mv_offset);
    cmd.set(d + 0u, mb.mode);
    cmd.set(d + 4u, mb.inter_modes);
    cmd.set(d + 5u, mb.ref_idx[0]);
    cmd.set(d + 6u, mb.ref_idx[1]);
  }
  cmd.set(d + 1u, mfc::kPakCbp << 16 | mb.y << 8 | mb.x);
  cmd.set(d + 2u, mfc::kPakDw5);
  cmd.set(d + 3u, (last ? 1u << 26 : 0u) | mb.qp);
  cmd.set(d + 7u, mb.max_size << 24 | mb.target_size << 16);
  return cmd.emit(w);
}

// ---------------------------------------------------------------------------------------------------------- insert objects

uint32_t mfc_insert_dwords(const MfcInsert& in) {
  if (in.bits == 0 || in.bits > in.bytes.size() * 8u || in.skip_bytes > 15) [[unlikely]] return 0;
  const uint64_t payload = (in.bits + 31u) / 32u;
  if (payload > mfc::kMaxInsertPayloadDwords) [[unlikely]] return 0;
  return uint32_t(mfc::kInsertHeaderDwords + payload);
}

MemStatus mfc_insert_object(IntelMemCommandWriter& w, uint32_t header, const MfcInsert& in) {
  namespace c = media::common::mfx_pak_insert_object;
  if (header != mfc::kAvcInsertObjectHeader && header != mfc::kMfxInsertObjectHeader) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = mfc_insert_dwords(in);
  if (total == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(total)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t payload = total - mfc::kInsertHeaderDwords;
  const uint32_t last_bits = uint32_t(in.bits - uint64_t(payload - 1u) * 32u);
  const uint32_t dw1 = c::kEndOfSlice.place(in.end_of_slice ? 1u : 0u) | c::kLastHeader.place(in.last_header ? 1u : 0u) |
                       c::kEmulationByteBitsInsertEnable.place(in.emulation ? 1u : 0u) | c::kSkipEmulationByteCount.place(in.skip_bytes) |
                       c::kDataBitsInLastDw.place(last_bits);
  bool ok = w.emit(header | (total - 2u)) && w.emit(dw1);
  // The valid bytes in stream order, as they sit in memory: byte k of the stream is byte k % 4 of payload dword k / 4.
  const uint64_t valid_bytes = (in.bits + 7u) / 8u;
  for (uint32_t d = 0; d < payload && ok; ++d) {
    uint32_t word = 0;
    for (uint32_t k = 0; k < 4; ++k) {
      const uint64_t index = uint64_t(d) * 4u + k;
      const uint32_t byte = index < valid_bytes ? in.bytes[index] : 0u;
      word |= byte << (8u * k);
    }
    ok = w.emit(word);
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus avc_slice_tail(IntelMemCommandWriter& w, bool last_slice) {
  static constexpr uint8_t kZeroes[8] = {};
  MfcInsert tail;
  tail.bytes = ConstByteView(kZeroes, last_slice ? 8u : 4u);
  tail.bits = last_slice ? 40u : 8u;
  tail.last_header = true;
  tail.end_of_slice = true;
  return mfc_insert_object(w, mfc::kAvcInsertObjectHeader, tail);
}

// ---------------------------------------------------------------------------------------------------------- slice state

MemStatus avc_encode_slice_state(IntelMemCommandWriter& w, const AvcEncodePicture& p, const AvcEncodeSlice& s, uint32_t slice_id,
                                 bool last) {
  namespace c = media::common::mfx_avc_slice_state;
  if (!avc_encode_picture_ok(p) || !slice_ok(p, s)) [[unlikely]] return MemStatus::BadArgument;
  if (last != (s.first_mb + s.mb_count == p.width_mbs * p.height_mbs)) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfx::kAvcSliceStateDwords);
  cmd.put(c::kSliceType, s.type);
  cmd.put(c::kNumberOfReferencePicturesInInterPredictionList0, s.num_ref_idx_l0);
  cmd.put(c::kNumberOfReferencePicturesInInterPredictionList1, s.num_ref_idx_l1);
  cmd.put_signed(c::kSliceAlphaC0OffsetDiv2, s.slice_alpha_c0_offset_div2);
  cmd.put_signed(c::kSliceBetaOffsetDiv2, s.slice_beta_offset_div2);
  cmd.put(c::kSliceQuantizationParameter, s.qp);
  cmd.put(c::kCabacInitIdc, s.cabac_init_idc);
  cmd.put(c::kDisableDeblockingFilterIndicator, s.disable_deblocking_filter_idc);
  if (s.type == kSliceB)
    cmd.put(c::kDirectPredictionType, s.direct_spatial_mv_pred ? c::kDirectPredictionType_Spatial : c::kDirectPredictionType_Temporal);
  cmd.put(c::kSliceStartMbNumber, s.first_mb);
  cmd.put(c::kSliceHorizontalPosition, s.first_mb % p.width_mbs);
  cmd.put(c::kSliceVerticalPosition, s.first_mb / p.width_mbs);
  const uint32_t next = s.first_mb + s.mb_count;
  cmd.put(c::kNextSliceHorizontalPosition, last ? 0u : next % p.width_mbs);
  cmd.put(c::kNextSliceVerticalPosition, last ? p.height_mbs : next / p.width_mbs);
  cmd.put(c::kSliceId, slice_id & 0xFu);
  cmd.put(c::kEmulationByteSliceInsertEnable, 1);
  cmd.put(c::kTailInsertionPresent, 1);
  cmd.put(c::kSliceDataInsertionPresent, 1);
  cmd.put(c::kHeaderInsertionPresent, 1);
  cmd.put(c::kLastSliceGroup, last ? 1u : 0u);
  cmd.put(c::kRateControlStableTolerance, mfc::kRateControlStableTolerance);
  cmd.put(c::kResetRateControlCounter, 1);
  return cmd.emit(w);
}

// ---------------------------------------------------------------------------------------------------------- the two batches

bool avc_encode_job_ok(const AvcEncodeJob& job) {
  const AvcEncodePicture& p = job.picture;
  if (!avc_encode_picture_ok(p)) [[unlikely]] return false;
  if (check_mfx_surface(job.source) != MemStatus::Ok || job.source.format != mfx::kFormatPlanar420 || !job.source.interleave_chroma)
      [[unlikely]]
    return false;
  if ((job.source.width + 15u) / 16u != p.width_mbs || (job.source.height + 15u) / 16u != p.height_mbs) [[unlikely]] return false;
  const MfcPipeBuffers& b = job.buffers;
  if (b.source != job.source.address || b.reconstructed == 0 || !aligned(b.reconstructed, mfx::kTileBytes)) [[unlikely]] return false;
  if (!buffer_ok(b.stream_out) || !buffer_ok(b.intra_row) || !buffer_ok(b.deblocking_row) || !buffer_ok(b.mb_status) ||
      !buffer_ok(job.bsd_mpc_row)) [[unlikely]]
    return false;
  for (uint32_t r : b.reference)
    if (!buffer_ok(r)) [[unlikely]] return false;
  if (!aligned(job.mv_object, mfx::kTileBytes) || job.pak_start == 0 || !aligned(job.pak_start, mfx::kTileBytes) ||
      !aligned(job.pak_end, mfx::kTileBytes) || job.pak_end <= job.pak_start) [[unlikely]]
    return false;
  if (job.slice_batch == 0 || !aligned(job.slice_batch, 4)) [[unlikely]] return false;
  for (const AvcFrameStore& s : job.direct.slots)
    if (!buffer_ok(s.direct_mv_top) || !buffer_ok(s.direct_mv_bottom) || (s.used && s.direct_mv_top == 0)) [[unlikely]] return false;
  if (!buffer_ok(job.direct.current_top) || !buffer_ok(job.direct.current_bottom)) [[unlikely]] return false;
  // The slices cover the picture in order, each valid.
  if (job.slices.size() == 0) [[unlikely]] return false;
  uint32_t next = 0;
  for (const AvcEncodeSlice& s : job.slices) {
    if (s.first_mb != next || !slice_ok(p, s)) [[unlikely]] return false;
    next += s.mb_count;
  }
  if (next != p.width_mbs * p.height_mbs) [[unlikely]] return false;
  if (any_inter(job) && job.mv_object == 0) [[unlikely]] return false;
  return true;
}

uint64_t avc_encode_picture_dwords(const AvcEncodeJob& job) {
  if (!avc_encode_job_ok(job)) [[unlikely]] return 0;
  const MfxForm f = job.form;
  const uint32_t matrices = job.picture.transform_8x8 ? 4u : 2u;
  const uint32_t lists = any_type(job, kSliceB) ? 2u : any_type(job, kSliceP) ? 1u : 0u;
  return uint64_t(mfx::kFlushDwords) + mfx::kPipeModeSelectDwords + mfx::kSurfaceStateDwords + pipe_buf_dwords(f) + ind_obj_dwords(f) +
         bsp_dwords(f) + img_dwords(f) + matrices * (mfx::kQmStateDwords + mfc::kFqmStateDwords) + direct_dwords(f) +
         lists * mfx::kAvcRefIdxDwords + mfc::kBatchStartDwords;
}

uint64_t avc_encode_slice_dwords(const AvcEncodeJob& job) {
  if (!avc_encode_job_ok(job)) [[unlikely]] return 0;
  uint64_t n = 0;
  uint32_t index = 0;
  for (const AvcEncodeSlice& s : job.slices) {
    const bool last = ++index == job.slices.size();
    n += slice_dwords(job.form, s) + mfc::kInsertHeaderDwords + (last ? 2u : 1u);
  }
  return n + mfc::kSliceBatchEndDwords;
}

MemStatus build_avc_encode(IntelMemCommandWriter& picture, IntelMemCommandWriter& slices, const AvcEncodeJob& job) {
  const uint64_t picture_dwords = avc_encode_picture_dwords(job);
  const uint64_t slice_dwords_total = avc_encode_slice_dwords(job);
  if (picture_dwords == 0 || slice_dwords_total == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!picture.room(picture_dwords) || !slices.room(slice_dwords_total)) [[unlikely]] return MemStatus::NoSpace;
  const AvcEncodePicture& p = job.picture;

  // Step 2: the picture batch.
  MemStatus st = mfx_flush(picture);
  const auto step = [&](MemStatus next) {
    if (st == MemStatus::Ok) st = next;
  };
  step(mfc_pipe_mode_select(picture, mfx::kStandardAvc));
  step(mfx_surface_state(picture, job.source));
  step(mfc_pipe_buf_addr_state(picture, job.form, job.buffers));
  step(mfc_ind_obj_base_addr_state(picture, job.form, job.mv_object, job.pak_start, job.pak_end));
  step(mfx_bsp_buf_base_addr_state(picture, job.form, job.bsd_mpc_row, 0, 0));
  step(avc_encode_img_state(picture, job.form, p));
  step(mfc_qm_flat(picture, mfx::kQmAvc4x4Intra));
  step(mfc_qm_flat(picture, mfx::kQmAvc4x4Inter));
  if (p.transform_8x8) {
    step(mfc_qm_flat(picture, mfx::kQmAvc8x8Intra));
    step(mfc_qm_flat(picture, mfx::kQmAvc8x8Inter));
  }
  step(mfc_fqm_flat(picture, mfx::kQmAvc4x4Intra));
  step(mfc_fqm_flat(picture, mfx::kQmAvc4x4Inter));
  if (p.transform_8x8) {
    step(mfc_fqm_flat(picture, mfx::kQmAvc8x8Intra));
    step(mfc_fqm_flat(picture, mfx::kQmAvc8x8Inter));
  }
  step(avc_directmode_state(picture, job.form, job.direct));
  const uint32_t lists = any_type(job, kSliceB) ? 2u : any_type(job, kSliceP) ? 1u : 0u;
  for (uint32_t l = 0; l < lists; ++l) step(avc_ref_idx_state(picture, l, job.ref_list[l]));
  // The jump into the slice batch: a user batch in the per-process space (bit 8; Haswell also bit 13), whose end ends the batch.
  const uint32_t start = mi::kBatchBufferStart | mi::kBatchPpgtt | (mfx_gen75(job.form) ? mi::kBatchNonSecureHsw : 0u);
  if (st == MemStatus::Ok && !(picture.emit(start) && picture.emit(job.slice_batch))) [[unlikely]] st = MemStatus::NoSpace;

  // Step 3: the slice batch.
  uint32_t index = 0;
  for (const AvcEncodeSlice& s : job.slices) {
    const bool last = index + 1u == job.slices.size();
    step(avc_encode_slice_state(slices, p, s, index, last));
    for (const MfcInsert& h : s.headers) step(mfc_insert_object(slices, mfc::kAvcInsertObjectHeader, h));
    uint32_t n = 0;
    for (const AvcPakMacroblock& mb : s.macroblocks) step(avc_pak_object(slices, job.form, mb, ++n == s.mb_count));
    step(avc_slice_tail(slices, last));
    ++index;
  }
  if (st == MemStatus::Ok && !(slices.emit(mi::kNoop) && slices.emit(mi::kBatchBufferEnd))) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

// ---------------------------------------------------------------------------------------------------------- coded size

MfcCodedStatus mfc_coded_size(MfxCodec codec, ConstByteView coded, uint32_t* size) {
  const uint8_t* marker = nullptr;
  if (codec == MfxCodec::Avc) marker = mfc::kAvcEndMarker;
  else if (codec == MfxCodec::Mpeg2) marker = mfc::kMpeg2EndMarker;
  else [[unlikely]] return MfcCodedStatus::BadArgument;
  constexpr uint32_t kMarker = sizeof(mfc::kAvcEndMarker);
  if (coded.size() > 0xFFFFFFFFu) [[unlikely]] return MfcCodedStatus::BadArgument;
  // The first place the marker's bytes all appear (a stream never holds them: emulation prevention keeps AVC below three zero
  // bytes, and an MPEG-2 start code is 00 00 01).
  for (uint64_t i = 0; i + kMarker <= coded.size(); ++i) {
    uint32_t match = 0;
    for (uint32_t k = 0; k < kMarker; ++k) match += coded[i + k] == marker[k];
    if (match == kMarker) {
      *size = uint32_t(i);
      return MfcCodedStatus::Ok;
    }
  }
  return MfcCodedStatus::Overflow;
}

// ---------------------------------------------------------------------------------------------------------- MPEG-2

MemStatus mpeg2_slicegroup_state(IntelMemCommandWriter& w, const Mpeg2SliceGroup& g) {
  namespace c = media::common::mfc_mpeg2_slicegroup_state;
  if (g.qp == 0 || g.qp > 31) [[unlikely]] return MemStatus::BadArgument;
  Command cmd(c::kHeader, mfc::kSliceGroupStateDwords);
  cmd.put(c::kSliceId, g.slice_id);
  cmd.put(c::kIntraSliceFlag, g.intra ? 1u : 0u);
  cmd.put(c::kIntraSlice, g.intra ? 1u : 0u);
  cmd.put(c::kFirstSliceHeaderDisable, g.first_header_disable ? 1u : 0u);
  cmd.put(c::kTailInsertionPresent, g.tail_insertion ? 1u : 0u);
  cmd.put(c::kSliceDataInsertionPresent, g.data_insertion ? 1u : 0u);
  cmd.put(c::kHeaderInsertionPresent, g.header_insertion ? 1u : 0u);
  cmd.put(c::kLastSlice, g.last ? 1u : 0u);
  cmd.put(c::kFirstMbXCount, g.first_x);
  cmd.put(c::kFirstMbYCount, g.first_y);
  cmd.put(c::kNextSliceGroupMbXCount, g.next_x);
  cmd.put(c::kNextSliceGroupMbYCount, g.next_y);
  cmd.put(c::kSliceGroupQp, g.qp);
  cmd.put(c::kSliceGroupSkip, g.skip ? 1u : 0u);
  cmd.put(c::kIndirectPakBseDataStartAddress, g.pak_bse_offset);
  return cmd.emit(w);
}

}  // namespace hardware::intel_gen7
