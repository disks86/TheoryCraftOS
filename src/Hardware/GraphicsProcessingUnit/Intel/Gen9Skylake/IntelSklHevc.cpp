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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kLine = 64;
constexpr uint8_t kGrey8 = 0x80;          // NV12 mid-grey
constexpr uint32_t kGreyP010 = 0x80008000u;   // two P010 mid-grey words (512 << 6)
constexpr uint32_t kMaxTileColumns = 20, kMaxTileRows = 22;   // HCP_TILE_STATE: 20 column and 24 row position bytes

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

// A Y-tiled surface's grey: 8-bit NV12 bytes or P010 words, written as dwords (both patterns repeat every four bytes).
void fill_surface_grey(const IntelSklClientBuffer& buffer, bool deep) {
  if (!buffer.valid()) return;
  if (deep) buffer.dwords().fill(kGreyP010);
  else buffer.view().fill(kGrey8);
  buffer.clean();
}

// The engine's scaling lists (raster order, as the CPU decoder keeps them): the sequence's or the picture's, flat 16 when the sequence
// has none.
struct Scaling {
  uint8_t list[4][6][64];
  uint8_t dc[4][6];
};
void scaling_for(const h265::Sps& sps, const h265::Pps& pps, Scaling* out) {
  if (!sps.scaling_list_enabled) {
    for (auto& size : out->list)
      for (auto& matrix : size) ArrayView<uint8_t>(matrix, 64).fill(16);
    for (auto& size : out->dc) ArrayView<uint8_t>(size, 6).fill(16);
    return;
  }
  const h265::ScalingList& s = pps.scaling_list_present ? pps.scaling : sps.scaling;
  for (uint32_t size = 0; size < 4; ++size) {
    for (uint32_t m = 0; m < 6; ++m) ArrayView<uint8_t>(out->list[size][m], 64).copy_from(ConstByteView(s.list[size][m], 64));
    ArrayView<uint8_t>(out->dc[size], 6).copy_from(ConstByteView(s.dc[size], 6));
  }
}

// The tile start positions of HCP_TILE_STATE, in coding tree blocks: position 0 is the first tile's (0), position i the start of
// tile i, as bytes four to a dword.
void tile_starts(bool uniform, uint32_t count, uint32_t total, const int* minus1, uint8_t* out, uint32_t out_count) {
  uint32_t used = 0;
  for (uint32_t i = 0; i < count && i < out_count; ++i) {
    out[i] = static_cast<uint8_t>(used);
    uint32_t size = 0;
    if (uniform) size = static_cast<uint32_t>((uint64_t{i + 1} * total) / count - (uint64_t{i} * total) / count);
    else if (i + 1 < count) size = static_cast<uint32_t>(minus1[i] + 1);
    else size = used < total ? total - used : 0;
    used += size;
  }
}

uint32_t pack4(const uint8_t* bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

// A signed value in a two's complement field of `bits`.
constexpr uint64_t twos(int32_t v, uint32_t bits) { return static_cast<uint64_t>(static_cast<uint32_t>(v) & ((1u << bits) - 1u)); }

bool weighted(const h265::Pps& pps, int type) {
  return (type == h265::kSliceP && pps.weighted_pred) || (type == h265::kSliceB && pps.weighted_bipred);
}
int lists_of(int type) { return type == h265::kSliceB ? 2 : type == h265::kSliceP ? 1 : 0; }

// --- The commands (Commands companion), each into the builder.

void emit_flush(PacketBuilder& b) {
  b.begin<packet::MiFlushDw>();
  b.set(packet::MiFlushDw::kVideoPipelineCacheInvalidate, 1);   // 13: invalidate the decoder's caches
}

void emit_pipe_mode_select(PacketBuilder& b, const SklHcpLayout& layout) {
  using C = packet::HcpPipeModeSelect;
  b.begin<C>(layout.pipe_mode_select);
  b.set(C::kCodecSelect, C::kCodecSelectDecode);
  b.set(C::kCodecStandardSelect, C::kCodecStandardSelectHevc);
}

void emit_surface_state(PacketBuilder& b, const intel_mfx::Nv12TiledLayout& layout, bool deep) {
  using C = packet::HcpSurfaceState;
  b.begin<C>();
  b.set(C::kSurfacePitch, layout.pitch - 1);
  b.set(C::kSurfaceId, C::kSurfaceIdCurrentDecodedPicture);
  b.set(C::kYOffsetForUCb, layout.chroma_offset_rows);
  b.set(C::kSurfaceFormat, deep ? C::kSurfaceFormatP010 : C::kSurfaceFormatPlanar4208);
}

struct PictureBuffers {
  uint64_t current = 0, motion = 0;
  uint64_t scratch[9] = {};
  uint64_t reference[SklHevcFrameStore::kEntries] = {};
  uint64_t collocated[SklHevcFrameStore::kEntries] = {};
};

void emit_pipe_buf_addr_state(PacketBuilder& b, const SklHcpLayout& layout, const PictureBuffers& p, uint32_t mocs) {
  using C = packet::HcpPipeBufAddrState;
  b.begin<C>(layout.pipe_buf_addr);
  b.set_address(C::kDecodedPictureAddress, p.current);
  b.set(C::kDecodedPictureAddressAttributes, mocs);
  const packet::Field address[9] = {C::kDeblockingFilterLineBufferAddress, C::kDeblockingFilterTileLineBufferAddress,
                                    C::kDeblockingFilterTileColumnBufferAddress, C::kMetadataLineBufferAddress,
                                    C::kMetadataTileLineBufferAddress, C::kMetadataTileColumnBufferAddress, C::kSaoLineBufferAddress,
                                    C::kSaoTileLineBufferAddress, C::kSaoTileColumnBufferAddress};
  const packet::Field attributes[9] = {C::kDeblockingFilterLineBufferAddressAttributes, C::kDeblockingFilterTileLineBufferAddressAttributes,
                                       C::kDeblockingFilterTileColumnBufferAddressAttributes, C::kMetadataLineBufferAddressAttributes,
                                       C::kMetadataTileLineBufferAddressAttributes, C::kMetadataTileColumnBufferAddressAttributes,
                                       C::kSaoLineBufferAddressAttributes, C::kSaoTileLineBufferAddressAttributes,
                                       C::kSaoTileColumnBufferAddressAttributes};
  for (uint32_t i = 0; i < 9; ++i) {
    b.set_address(address[i], p.scratch[i]);
    b.set(attributes[i], mocs);
  }
  b.set_address(C::kCurrentMvTemporalBufferAddress, p.motion);
  b.set(C::kCurrentMvTemporalBufferAddressAttributes, mocs);
  for (uint32_t i = 0; i < SklHevcFrameStore::kEntries; ++i) {
    b.set_member(C::kGroup0, i, C::kG0ReferencePictureAddress, p.reference[i]);
    b.set_member(C::kGroup1, i, C::kG1CollocatedMvTemporalBufferAddress, p.collocated[i]);
  }
  b.set(C::kReferencePictureAddressAttributes, mocs);
  b.set(C::kCollocatedMvTemporalBufferAddressAttributes, mocs);
}

void emit_ind_obj_base_addr_state(PacketBuilder& b, uint64_t bitstream, uint64_t bytes, uint32_t mocs) {
  using C = packet::HcpIndObjBaseAddrState;
  b.begin<C>();
  b.set_address(C::kHcpIndirectBitstreamObjectBaseAddress, bitstream);
  b.set(C::kHcpIndirectBitstreamObjectAddressAttributes, mocs);
  // The upper bound: the end of the data and its padding, rounded up to the page (within the session's bitstream buffer).
  b.set_address(C::kHcpIndirectBitstreamObjectAccessUpperBound, bitstream + align_up(bytes + SklVideoSession::kBitstreamPadding, 4096));
}

// HCP_QM_STATE for every size and kind: 4x4, 8x8 and 16x16 for the three components of intra and inter prediction, 32x32 for luma
// (the CPU decoder's matrices 0 and 3 of that size), the DC values of 16x16 and 32x32.
void emit_qm_states(PacketBuilder& b, const Scaling& s) {
  using C = packet::HcpQmState;
  for (uint32_t size = 0; size < 4; ++size) {
    const uint32_t matrices = size == 3 ? 2 : 6;
    const uint32_t coefficients = size == 0 ? 16 : 64;
    for (uint32_t k = 0; k < matrices; ++k) {
      const uint32_t m = size == 3 ? k * 3 : k;   // (32x32: intra luma, inter luma)
      b.begin<C>();
      b.set(C::kPredictionType, size == 3 ? k : k / 3);
      b.set(C::kSizeid, size);
      b.set(C::kColorComponent, size == 3 ? 0 : k % 3);
      b.set(C::kDcCoefficient, size >= 2 ? s.dc[size][m] : 0u);
      for (uint32_t i = 0; i < coefficients; ++i) b.set_member(C::kGroup0, i, C::kG0QuantizerMatrix8x8, s.list[size][m][i]);
    }
  }
}

void emit_pic_state(PacketBuilder& b, const SklHcpLayout& layout, const h265::Sps& sps, const h265::Pps& pps) {
  using C = packet::HcpPicState;
  b.begin<C>(layout.pic_state);
  const uint32_t min_cb = 1u << sps.log2_min_cb;
  b.set(C::kFrameWidthInMinimumCodingBlockSize, static_cast<uint32_t>(sps.width) / min_cb - 1);
  b.set(C::kFrameHeightInMinimumCodingBlockSize, static_cast<uint32_t>(sps.height) / min_cb - 1);
  b.set(C::kMinCuSize, static_cast<uint32_t>(sps.log2_min_cb - 3));
  b.set(C::kLcuSize, static_cast<uint32_t>(sps.log2_ctb - 3));
  b.set(C::kMinTuSize, static_cast<uint32_t>(sps.log2_min_tb - 2));
  b.set(C::kMaxTuSize, static_cast<uint32_t>(sps.log2_max_tb - 2));
  // Without PCM the sizes are not used; the largest that the coding tree block allows is given, as the reference driver does.
  const uint32_t ctb_pcm = static_cast<uint32_t>(sps.log2_ctb - 3) < 2 ? static_cast<uint32_t>(sps.log2_ctb - 3) : 2u;
  b.set(C::kMinPcmSize, sps.pcm ? static_cast<uint32_t>(sps.log2_min_pcm - 3) : 0u);
  b.set(C::kMaxPcmSize, sps.pcm ? static_cast<uint32_t>(sps.log2_max_pcm - 3) : ctb_pcm);
  b.set(C::kSampleAdaptiveOffsetEnable, sps.sao);
  b.set(C::kPcmEnable, sps.pcm);
  b.set(C::kCuQpDeltaEnable, pps.cu_qp_delta_enabled);
  b.set(C::kMaxDqpDepth, static_cast<uint32_t>(pps.diff_cu_qp_delta_depth) & 3u);
  b.set(C::kPcmLoopFilterDisable, sps.pcm_loop_filter_disabled);
  b.set(C::kConstrainedIntraPrediction, pps.constrained_intra_pred);
  b.set(C::kLog2ParallelMergeLevel, static_cast<uint32_t>(pps.log2_parallel_merge_level - 2));
  b.set(C::kSignDataHiding, pps.sign_data_hiding);
  // Bit 15 carries loop_filter_across_tiles_enabled_flag (on without tiles), as the reference driver programs it.
  b.set(C::kLoopFilterEnable, pps.tiles_enabled ? pps.loop_filter_across_tiles : true);
  b.set(C::kEntropyCodingSyncEnable, pps.entropy_coding_sync);
  b.set(C::kTilingEnable, pps.tiles_enabled);
  b.set(C::kWeightedBipredicationEnable, pps.weighted_bipred);
  b.set(C::kWeightedPredicationEnable, pps.weighted_pred);
  b.set(C::kFieldPic, 0);
  b.set(C::kTopField, 1);   // a frame: not the bottom field
  b.set(C::kTransformSkipEnable, pps.transform_skip);
  b.set(C::kAmpEnable, sps.amp);
  b.set(C::kTransquantBypassEnable, pps.transquant_bypass);
  b.set(C::kStrongIntraSmoothingEnable, sps.strong_intra_smoothing);
  b.set(C::kPictureCbQpOffset, twos(pps.cb_qp_offset, 5));
  b.set(C::kPictureCrQpOffset, twos(pps.cr_qp_offset, 5));
  b.set(C::kIntraMaxTransformHierarchyDepth, static_cast<uint32_t>(sps.max_th_depth_intra));
  b.set(C::kInterMaxTransformHierarchyDepth, static_cast<uint32_t>(sps.max_th_depth_inter));
  b.set(C::kChromaPcmSampleBitDepth, sps.pcm ? static_cast<uint32_t>(sps.pcm_bit_depth_chroma - 1) & 0xFu : 7u);
  b.set(C::kLumaPcmSampleBitDepth, sps.pcm ? static_cast<uint32_t>(sps.pcm_bit_depth_luma - 1) & 0xFu : 7u);
  b.set(C::kChromaBitDepth, static_cast<uint32_t>(sps.bit_depth_chroma - 8));
  b.set(C::kLumaBitDepth, static_cast<uint32_t>(sps.bit_depth_luma - 8));
}

void emit_tile_state(PacketBuilder& b, const h265::Sps& sps, const h265::Pps& pps) {
  using C = packet::HcpTileState;
  uint8_t columns[20] = {}, rows[24] = {};
  const uint32_t ncols = static_cast<uint32_t>(pps.num_tile_cols), nrows = static_cast<uint32_t>(pps.num_tile_rows);
  tile_starts(pps.uniform_spacing, ncols, static_cast<uint32_t>(sps.pic_w_ctb), pps.col_width_minus1, columns, 20);
  tile_starts(pps.uniform_spacing, nrows, static_cast<uint32_t>(sps.pic_h_ctb), pps.row_height_minus1, rows, 24);
  b.begin<C>();
  b.set(C::kNumberOfTileRows, nrows - 1);
  b.set(C::kNumberOfTileColumns, ncols - 1);
  for (uint32_t i = 0; i < 5; ++i) b.set_member(C::kGroup0, i, C::kG0ColumnPosition, pack4(columns + 4 * i));
  for (uint32_t i = 0; i < 6; ++i) b.set_member(C::kGroup1, i, C::kG1RowPosition, pack4(rows + 4 * i));
}

void emit_slice_state(PacketBuilder& b, const SklHcpLayout& layout, const h265::SliceHeader& sh, const SklHevcSlice& j) {
  using C = packet::HcpSliceState;
  b.begin<C>(layout.slice_state);
  b.set(C::kSliceHorizontalPosition, j.hor);
  b.set(C::kSliceVerticalPosition, j.ver);
  b.set(C::kNextSliceHorizontalPosition, j.next_hor);
  b.set(C::kNextSliceVerticalPosition, j.next_ver);
  b.set(C::kSliceType, static_cast<uint32_t>(sh.type));
  b.set(C::kLastSlice, j.last);
  // The quantisation parameter as sign and magnitude (it is negative only with 10-bit content, down to -QpBdOffsetY).
  b.set(C::kSliceQpSign, sh.slice_qp < 0);
  b.set(C::kSliceQp, static_cast<uint32_t>(sh.slice_qp < 0 ? -sh.slice_qp : sh.slice_qp));
  b.set(C::kDependentSlice, sh.dependent_slice_segment);
  b.set(C::kSliceTemporalMvpEnable, sh.temporal_mvp);
  b.set(C::kSliceCbQpOffset, twos(sh.cb_qp_offset, 5));
  b.set(C::kSliceCrQpOffset, twos(sh.cr_qp_offset, 5));
  b.set(C::kSliceHeaderDisableDeblockingFilter, sh.deblocking_disabled);
  b.set(C::kSliceTcOffsetDiv2, twos(sh.tc_offset_div2, 4));
  b.set(C::kSliceBetaOffsetDiv2, twos(sh.beta_offset_div2, 4));
  b.set(C::kSliceLoopFilterEnable, sh.loop_filter_across_slices);
  b.set(C::kSliceSaoChroma, sh.sao_chroma);
  b.set(C::kSliceSaoLuma, sh.sao_luma);
  b.set(C::kMvdL1Zero, sh.mvd_l1_zero);
  b.set(C::kLowDelay, j.low_delay);
  b.set(C::kCollocatedFromL0, j.collocated_from_l0);
  if (sh.type != h265::kSliceI) {
    b.set(C::kLog2WeightDenominatorChroma, static_cast<uint32_t>(sh.chroma_log2_denom) & 7u);
    b.set(C::kLog2WeightDenominatorLuma, static_cast<uint32_t>(sh.luma_log2_denom) & 7u);
  }
  b.set(C::kCabacInit, sh.cabac_init_flag);
  b.set(C::kMaxMergeIndex, sh.type == h265::kSliceI ? 4u : static_cast<uint32_t>(sh.max_num_merge_cand - 1));
  b.set(C::kCollocatedMvTemporalBufferIndex, j.collocated_frame_store);
  b.set(C::kSliceHeaderLength, j.header_bytes);
}

void emit_ref_idx_state(PacketBuilder& b, uint32_t list, const h265::OffloadPicture& picture, const h265::OffloadSlice& info,
                        const SklHevcFrameStore& store) {
  using C = packet::HcpRefIdxState;
  const int count = info.header->num_ref_idx[list];
  b.begin<C>();
  b.set(C::kReferencePictureListSelect, list);
  b.set(C::kNumberOfReferenceIndexesActive, static_cast<uint32_t>(count - 1));
  for (int i = 0; i < count; ++i) {
    const uint8_t r = info.list[list][i];   // (checked in build_slices)
    const h265::OffloadReference& ref = picture.refs[r];
    b.set_member(C::kGroup0, static_cast<uint32_t>(i), C::kG0ReferenceListEntry,
                 hevc_ref_list_entry(static_cast<uint32_t>(store.of[r]), ref.is_long, picture.poc - ref.poc));
  }
}

// HCP_WEIGHTOFFSET_STATE: the weights as the slice header codes them (the weight minus 1 << denominator) and the offsets (the chroma
// ones as derived, 7-56), a byte each.
void emit_weightoffset_state(PacketBuilder& b, uint32_t list, const h265::SliceHeader& sh) {
  using C = packet::HcpWeightoffsetState;
  b.begin<C>();
  b.set(C::kReferencePictureListSelect, list);
  for (int i = 0; i < sh.num_ref_idx[list]; ++i) {
    const uint32_t luma = static_cast<uint32_t>(twos(sh.luma_weight[list][i] - (1 << sh.luma_log2_denom), 8)) |
                          static_cast<uint32_t>(twos(sh.luma_offset[list][i], 8)) << 8;
    uint32_t chroma = 0;
    for (int c = 0; c < 2; ++c) {
      const uint32_t w = static_cast<uint32_t>(twos(sh.chroma_weight[list][i][c] - (1 << sh.chroma_log2_denom), 8));
      const uint32_t o = static_cast<uint32_t>(twos(sh.chroma_offset[list][i][c], 8));
      chroma |= (w | o << 8) << (16 * c);
    }
    b.set_member(C::kGroup0, static_cast<uint32_t>(i), C::kG0LumaOffsets, luma);
    b.set_member(C::kGroup1, static_cast<uint32_t>(i), C::kG1ChromaOffsets, chroma);
  }
}

void emit_bsd_object(PacketBuilder& b, const SklHevcSlice& j) {
  using C = packet::HcpBsdObject;
  b.begin<C>();
  b.set(C::kIndirectBsdDataLength, j.data_size);
  b.set(C::kIndirectBsdDataStartAddress, j.data_offset);
}

}  // namespace

SklHcpLayout hcp_layout(const IntelSklIdentity& identity) {
  SklHcpLayout l;
  // 13: 10-bit decoding on every part but Skylake.
  l.main10 = !identity.skylake();
  if (identity.kaby_lake() || identity.coffee_or_comet()) {
    // The Commands companion's layouts.
    l.pipe_mode_select = packet::HcpPipeModeSelect::kDwords;
    l.pipe_buf_addr = packet::HcpPipeBufAddrState::kDwords;
    l.pic_state = packet::HcpPicState::kDwords;
    l.slice_state = packet::HcpSliceState::kDwords;
  } else if (identity.gemini_lake()) {
    l.pipe_mode_select = 6;
    l.slice_state = 11;
  }
  return l;
}

SklHevcBufferBytes hevc_buffer_bytes(uint32_t width, uint32_t height, uint32_t log2_ctb, bool deep) {
  const uint64_t w = width, h = height;
  const uint64_t ctb = uint64_t{1} << log2_ctb;
  const uint64_t wctb = (w + ctb - 1) / ctb, hctb = (h + ctb - 1) / ctb;
  const uint32_t shift = deep ? 2 : 3;
  SklHevcBufferBytes b;
  b.deblocking_line = (align_up(w, 32) >> shift) * kLine;
  b.deblocking_tile_line = b.deblocking_line;
  b.deblocking_tile_column = (align_up(h + 6 * hctb, 32) >> shift) * kLine;
  b.metadata_line = ((((w + 15) >> 4) * 188 + 9 * wctb + 1023) >> 9) * kLine;
  b.metadata_tile_line = ((((w + 15) >> 4) * 172 + 9 * wctb + 1023) >> 9) * kLine;
  b.metadata_tile_column = (log2_ctb == 4 ? ((((h + 15) >> 4) * 256 + 9 * hctb + 1023) >> 9) : ((((h + 15) >> 4) * 176 + 89 * hctb + 1023) >> 9)) * kLine;
  b.sao_line = (align_up(w / 2 + 3 * wctb, 16) >> shift) * kLine;
  b.sao_tile_line = (align_up(w / 2 + 6 * wctb, 16) >> shift) * kLine;
  b.sao_tile_column = (align_up(h / 2 + 6 * hctb, 16) >> shift) * kLine;
  b.motion_vector = (log2_ctb == 4 ? ((w + 63) >> 6) * ((h + 15) >> 4) : ((w + 31) >> 5) * ((h + 31) >> 5)) * kLine;
  return b;
}

bool hevc_stored_offset(ConstByteView nal, uint64_t unescaped, uint32_t* stored) {
  uint64_t count = 0;
  uint32_t zeros = 0;
  for (uint64_t i = 0; i < nal.size(); ++i) {
    const uint8_t v = nal[i];
    if (zeros >= 2 && v == 3) {   // an emulation prevention byte: not part of the payload
      zeros = 0;
      continue;
    }
    if (count == unescaped) {
      if (i > UINT32_MAX) [[unlikely]] return false;
      *stored = static_cast<uint32_t>(i);
      return true;
    }
    ++count;
    zeros = v == 0 ? zeros + 1 : 0;
  }
  return false;
}

bool hevc_frame_store(const h265::OffloadPicture& picture, SklHevcFrameStore* store) {
  for (int8_t& e : store->of) e = -1;
  store->count = 0;
  auto add = [&](const uint8_t* set, uint32_t n) {
    if (n > static_cast<uint32_t>(h265::kMaxRefs)) [[unlikely]] return false;
    for (uint32_t i = 0; i < n; ++i) {
      const uint8_t r = set[i];
      if (r >= picture.ref_count) [[unlikely]] return false;
      if (store->of[r] >= 0) continue;
      if (store->count == SklHevcFrameStore::kEntries) [[unlikely]] return false;
      store->of[r] = static_cast<int8_t>(store->count);
      store->ref[store->count++] = r;
    }
    return true;
  };
  if (picture.ref_count > static_cast<uint32_t>(h265::kMaxRefs)) [[unlikely]] return false;
  return add(picture.st_before, picture.st_before_count) && add(picture.st_after, picture.st_after_count) &&
         add(picture.lt_curr, picture.lt_count);
}

bool detile_p010_to_planes(ConstByteView tiled, const intel_mfx::Nv12TiledLayout& layout, uint32_t width, uint32_t height, ByteView y,
                           uint32_t y_stride, ByteView u, uint32_t u_stride, ByteView v, uint32_t v_stride) {
  if (width == 0 || height == 0 || (width & 1) || (height & 1) || tiled.size() < layout.size || layout.pitch == 0) [[unlikely]] return false;
  const uint64_t row_bytes = uint64_t{width} * 2;
  if (row_bytes > layout.pitch || height > layout.aligned_height || y_stride < row_bytes || u_stride < width || v_stride < width) [[unlikely]] {
    return false;
  }
  const uint32_t chroma_h = height / 2;
  if (uint64_t{layout.chroma_offset_rows} + chroma_h > layout.size / layout.pitch) [[unlikely]] return false;
  if (y.size() < uint64_t{height - 1} * y_stride + row_bytes || u.size() < uint64_t{chroma_h - 1} * u_stride + width ||
      v.size() < uint64_t{chroma_h - 1} * v_stride + width) [[unlikely]] {
    return false;
  }
  // A 16-byte span of a Y tile row holds eight words; each goes down by six bits (P010 to the value in the low bits).
  for (uint32_t row = 0; row < height; ++row) {
    for (uint64_t x = 0; x < row_bytes; x += 16) {
      const uint64_t n = row_bytes - x < 16 ? row_bytes - x : 16;
      const ConstByteView src = tiled.subview(intel_mfx::y_tile_offset(layout.pitch, static_cast<uint32_t>(x), row), n);
      const ByteView dst = y.subview(uint64_t{row} * y_stride + x, n);
      for (uint64_t k = 0; k < n; k += 2) {
        const uint32_t word = (uint32_t{src[k]} | uint32_t{src[k + 1]} << 8) >> 6;
        dst[k] = static_cast<uint8_t>(word);
        dst[k + 1] = static_cast<uint8_t>(word >> 8);
      }
    }
  }
  // Chroma: Cb and Cr words alternate; each pair (four bytes) goes to the two planes.
  for (uint32_t row = 0; row < chroma_h; ++row) {
    for (uint64_t x = 0; x < row_bytes; x += 16) {
      const uint64_t n = row_bytes - x < 16 ? row_bytes - x : 16;
      const ConstByteView src = tiled.subview(intel_mfx::y_tile_offset(layout.pitch, static_cast<uint32_t>(x), layout.chroma_offset_rows + row), n);
      const ByteView ud = u.subview(uint64_t{row} * u_stride + x / 2, n / 2), vd = v.subview(uint64_t{row} * v_stride + x / 2, n / 2);
      for (uint64_t k = 0; k + 3 < n; k += 4) {
        const uint32_t cb = (uint32_t{src[k]} | uint32_t{src[k + 1]} << 8) >> 6;
        const uint32_t cr = (uint32_t{src[k + 2]} | uint32_t{src[k + 3]} << 8) >> 6;
        ud[k / 2] = static_cast<uint8_t>(cb);
        ud[k / 2 + 1] = static_cast<uint8_t>(cb >> 8);
        vd[k / 2] = static_cast<uint8_t>(cr);
        vd[k / 2 + 1] = static_cast<uint8_t>(cr >> 8);
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------- IntelSklHevcDecoder

IntelSklHevcDecoder::IntelSklHevcDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                         const DecoderConfig& config, const SklHcpLayout& layout)
    : allocator_(allocator), shared_(shared), config_(config), layout_(layout), session_(allocator, shared), cpu_(allocator), bits_(allocator),
      jobs_(allocator), out_(allocator) {}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklHevcDecoder::~IntelSklHevcDecoder() { session_.detach(); }

bool IntelSklHevcDecoder::prepare() {
  if (prepared_) return true;
  if (!session_.attach(*this, SklEngineChoice::Vcs0Only)) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config)) [[unlikely]] {
    prepared_ = false;
    engine_stream_ = false;
    cpu_.set_offload(nullptr);
    session_.detach();
    return false;
  }
  return true;
}

void IntelSklHevcDecoder::release_engine() {
  for (Surface& s : surfaces_) {
    s.picture.release();
    s.motion.release();
    s.valid = false;
  }
  for (IntelSklClientBuffer& b : scratch_) b.release();
  width_ = height_ = log2_ctb_ = 0;
  invalidate_surfaces();
}

void IntelSklHevcDecoder::reset() {
  cpu_.reset();
  // The stream restarts at an IRAP picture: nothing the engine holds is a reference of it.
  invalidate_surfaces();
}

bool IntelSklHevcDecoder::accepts(const h265::Sps& sps, const h265::Pps& pps) {
  const bool depth = (sps.bit_depth_luma == 8 && sps.bit_depth_chroma == 8) ||
                     (layout_.main10 && sps.bit_depth_luma == 10 && sps.bit_depth_chroma == 10);
  const bool fits = depth && sps.chroma_format_idc == 1 && !sps.range_extension_tools() && !pps.range_extension_tools() && sps.width > 0 &&
                    sps.height > 0 && static_cast<uint32_t>(sps.width) <= IntelSklVideoDevice::kMaxHevcSide &&
                    static_cast<uint32_t>(sps.height) <= IntelSklVideoDevice::kMaxHevcSide && sps.log2_ctb >= 4 && sps.log2_ctb <= 6 &&
                    sps.log2_min_cb >= 3 && sps.log2_min_cb <= sps.log2_ctb && (!sps.pcm || sps.log2_max_pcm <= 5) &&
                    pps.num_tile_cols >= 1 && static_cast<uint32_t>(pps.num_tile_cols) <= kMaxTileColumns && pps.num_tile_rows >= 1 &&
                    static_cast<uint32_t>(pps.num_tile_rows) <= kMaxTileRows && pps.log2_parallel_merge_level >= 2 &&
                    pps.log2_parallel_merge_level <= 9;
  if (!prepared_ || !fits) {
    if (engine_stream_) invalidate_surfaces();   // the CPU decoder takes over: what the engine holds is no longer its pictures
    engine_stream_ = false;
    return false;
  }
  // A stream already on the engine stays there (its references are the engine's); a new one starts there only while the device is open.
  if (!engine_stream_ && !shared_->open()) return false;
  if (!engine_stream_) invalidate_surfaces();
  engine_stream_ = true;
  return true;
}

bool IntelSklHevcDecoder::decode_picture(const h265::OffloadPicture& picture) {
  SklVideoLease lease(*shared_, session_);
  if (!lease.usable() || !engine_picture(lease.gt(), picture)) [[unlikely]] {
    ++failed_;
    return false;
  }
  ++decoded_;
  return true;
}

bool IntelSklHevcDecoder::open_surfaces(uint32_t width, uint32_t height, uint32_t log2_ctb, bool deep) {
  if (width_ == width && height_ == height && log2_ctb_ == log2_ctb && deep_ == deep) return true;
  release_engine();
  intel_mfx::Nv12TiledLayout layout;
  // P010 rows are twice as wide in bytes; the chroma rows follow the luma as in NV12.
  if (!intel_mfx::nv12_tiled_layout(deep ? width * 2 : width, height, &layout)) [[unlikely]] return false;
  surface_layout_ = layout;
  sizes_ = hevc_buffer_bytes(width, height, log2_ctb, deep);
  width_ = width;
  height_ = height;
  log2_ctb_ = log2_ctb;
  deep_ = deep;
  return true;
}

void IntelSklHevcDecoder::fill_grey(Surface& s) const {
  fill_surface_grey(s.picture, deep_);
  if (s.motion.valid()) {
    s.motion.view().fill(0);
    s.motion.clean();
  }
}

// The surface and motion vector buffer of `slot`, allocated (grey, no motion) when missing.
bool IntelSklHevcDecoder::surface(IntelSklGt& gt, int slot) {
  if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) [[unlikely]] return false;
  Surface& s = surfaces_[slot];
  if (s.picture.valid() && s.motion.valid()) return true;
  if (!s.picture.valid() && s.picture.allocate(gt, surface_layout_.size) != MemStatus::Ok) [[unlikely]] return false;
  if (session_.ensure_buffer(gt, s.motion, sizes_.motion_vector) != MemStatus::Ok) [[unlikely]] return false;
  fill_grey(s);
  s.valid = false;
  return true;
}

void IntelSklHevcDecoder::grey(int slot) {
  if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) return;
  Surface& s = surfaces_[slot];
  s.valid = false;
  fill_grey(s);
}

// The slice segments as the engine takes them: where each starts and where the next one does, the NAL units one after the other in the
// bitstream buffer (as stored) with where the slice segment data begins in each, the collocated picture and low delay.
bool IntelSklHevcDecoder::build_slices(const h265::OffloadPicture& picture, const SklHevcFrameStore& store) {
  const h265::Sps& sps = *picture.sps;
  const uint64_t n = picture.slices.size();
  if (n == 0 || n > kMaxSlices || picture.slice_info.size() != n) [[unlikely]] return false;
  const uint32_t width_ctbs = static_cast<uint32_t>(sps.pic_w_ctb);
  const uint64_t total_ctbs = uint64_t{width_ctbs} * static_cast<uint32_t>(sps.pic_h_ctb);
  if (width_ctbs == 0 || total_ctbs == 0) [[unlikely]] return false;
  jobs_.clear();
  bits_.clear();
  bool first_inter = false, first_from_l0 = true;
  uint32_t first_collocated = 0;
  int previous_address = -1;
  for (uint64_t k = 0; k < n; ++k) {
    const ConstByteView nal = picture.slices[k];
    const h265::OffloadSlice& info = picture.slice_info[k];
    if (!info.header || nal.size() < 3 || nal.size() > SklVideoSession::kMaxBitstreamBytes - bits_.size()) [[unlikely]] return false;
    const h265::SliceHeader& sh = *info.header;
    // Segments in decoding order, each inside the picture (the engine walks from one to the next).
    if (sh.segment_address <= previous_address || static_cast<uint64_t>(sh.segment_address) >= total_ctbs || sh.data_bit_offset % 8 != 0)
      [[unlikely]] return false;
    previous_address = sh.segment_address;
    const int lists = lists_of(sh.type);
    if (sh.type < h265::kSliceB || sh.type > h265::kSliceI) [[unlikely]] return false;
    for (int l = 0; l < lists; ++l) {
      if (sh.num_ref_idx[l] < 1 || sh.num_ref_idx[l] > 15) [[unlikely]] return false;
      for (int i = 0; i < sh.num_ref_idx[l]; ++i) {
        const uint8_t r = info.list[l][i];
        if (r >= picture.ref_count || store.of[r] < 0) [[unlikely]] return false;   // every picture predicted from is in the frame store
      }
    }
    if (sh.type != h265::kSliceI && (sh.max_num_merge_cand < 1 || sh.max_num_merge_cand > 5)) [[unlikely]] return false;
    SklHevcSlice j;
    j.hor = static_cast<uint32_t>(sh.segment_address) % width_ctbs;
    j.ver = static_cast<uint32_t>(sh.segment_address) / width_ctbs;
    // Low delay: no picture of either list follows this one in output order.
    bool low_delay = sh.type != h265::kSliceI;
    for (int l = 0; l < lists; ++l)
      for (int i = 0; i < sh.num_ref_idx[l]; ++i) low_delay = low_delay && picture.refs[info.list[l][i]].poc <= picture.poc;
    j.low_delay = low_delay;
    // The collocated picture, as a frame store. The engine keeps the first inter slice's (with the temporal predictor on) for the
    // segments after it that have none, as the reference driver programs it.
    uint32_t collocated = 0;
    bool from_l0 = sh.type == h265::kSliceP || sh.collocated_from_l0;
    if (sh.temporal_mvp && sh.type != h265::kSliceI) {
      const int l = from_l0 ? 0 : 1;
      if (sh.collocated_ref_idx < 0 || sh.collocated_ref_idx >= sh.num_ref_idx[l]) [[unlikely]] return false;
      collocated = static_cast<uint32_t>(store.of[info.list[l][sh.collocated_ref_idx]]);
      if (!first_inter) {
        first_inter = true;
        first_collocated = collocated;
        first_from_l0 = from_l0;
      }
    } else if (first_inter) {
      collocated = first_collocated;
      from_l0 = first_from_l0;
    }
    j.collocated_frame_store = collocated;
    j.collocated_from_l0 = from_l0;
    uint32_t header_bytes = 0;
    if (!hevc_stored_offset(nal, 2 + sh.data_bit_offset / 8, &header_bytes) || header_bytes > 0xFFFF) [[unlikely]] return false;
    j.header_bytes = header_bytes;
    j.data_offset = static_cast<uint32_t>(bits_.size());
    j.data_size = static_cast<uint32_t>(nal.size());
    if (!bits_.append(nal) || !jobs_.push_back(j)) [[unlikely]] return false;
  }
  for (uint64_t k = 0; k < n; ++k) {
    SklHevcSlice& j = jobs_[k];
    j.last = k + 1 == n;
    if (!j.last) {
      const uint32_t next = static_cast<uint32_t>(picture.slice_info[k + 1].header->segment_address);
      j.next_hor = next % width_ctbs;
      j.next_ver = next / width_ctbs;
    }
  }
  return true;
}

bool IntelSklHevcDecoder::read_back(int slot, const h265::OffloadPicture& picture) {
  const IntelSklClientBuffer& buffer = surfaces_[slot].picture;
  buffer.invalidate();
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return false;
  const uint32_t s0 = static_cast<uint32_t>(picture.stride[0]), s1 = static_cast<uint32_t>(picture.stride[1]), s2 = static_cast<uint32_t>(picture.stride[2]);
  if (deep_) {
    return detile_p010_to_planes(buffer.view(), surface_layout_, width_, height_, picture.plane[0], s0, picture.plane[1], s1, picture.plane[2], s2);
  }
  return intel_mfx::detile_nv12_to_planes(buffer.view(), surface_layout_, width_, height_, picture.plane[0], s0, picture.plane[1], s1,
                                          picture.plane[2], s2, 0, 1);
}

bool IntelSklHevcDecoder::engine_picture(IntelSklGt& gt, const h265::OffloadPicture& picture) {
  if (!picture.sps || !picture.pps || picture.slot < 0 || static_cast<uint32_t>(picture.slot) >= kSurfaces) [[unlikely]] return false;
  // An earlier picture that timed out still owns the memory: nothing of it is touched (not even greyed) until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  const h265::Sps& sps = *picture.sps;
  const h265::Pps& pps = *picture.pps;
  const bool deep = sps.bit_depth_luma > 8;
  if (!open_surfaces(static_cast<uint32_t>(sps.width), static_cast<uint32_t>(sps.height), static_cast<uint32_t>(sps.log2_ctb), deep)) [[unlikely]] {
    return false;
  }
  const int slot = picture.slot;
  auto fail = [&]() {
    grey(slot);
    return false;
  };
  if (!surface(gt, slot)) [[unlikely]] return fail();
  SklHevcFrameStore store;
  if (!hevc_frame_store(picture, &store)) [[unlikely]] return fail();

  const uint32_t mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  PictureBuffers p;
  p.current = surfaces_[slot].picture.address();
  p.motion = surfaces_[slot].motion.address();
  // The frame store. A reference the engine does not hold (the CPU decoder made it up for a missing picture, 8.3.3) is given as it is
  // there: mid-grey, without motion.
  for (uint32_t f = 0; f < store.count; ++f) {
    const h265::OffloadReference& ref = picture.refs[store.ref[f]];
    if (ref.slot == slot || !surface(gt, ref.slot)) [[unlikely]] return fail();
    Surface& s = surfaces_[ref.slot];
    if (!s.valid || s.generation != generation_ || s.poc != ref.poc) {
      fill_grey(s);
      s.valid = true;
      s.generation = generation_;
      s.poc = ref.poc;
      ++grey_references_;
    }
    p.reference[f] = s.picture.address();
    p.collocated[f] = s.motion.address();
  }
  const uint64_t scratch_bytes[9] = {sizes_.deblocking_line, sizes_.deblocking_tile_line, sizes_.deblocking_tile_column,
                                     sizes_.metadata_line,   sizes_.metadata_tile_line,   sizes_.metadata_tile_column,
                                     sizes_.sao_line,        sizes_.sao_tile_line,        sizes_.sao_tile_column};
  for (uint32_t i = 0; i < 9; ++i) {
    if (session_.ensure_buffer(gt, scratch_[i], scratch_bytes[i]) != MemStatus::Ok) [[unlikely]] return fail();
    p.scratch[i] = scratch_[i].address();
  }

  if (!build_slices(picture, store)) [[unlikely]] return fail();
  const ConstByteView whole = bits_.view();
  uint64_t bytes = 0;
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(&whole, 1), &bytes) != MemStatus::Ok) [[unlikely]] return fail();
  Scaling scaling;
  scaling_for(sps, pps, &scaling);

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kFixedJobDwords + jobs_.count() * kSliceDwords, &space) != MemStatus::Ok) [[unlikely]] return fail();
  // Media 2 and 2.3: the job's commands in their fixed order.
  intel_mem::IntelMemCommandWriter w(space);
  PacketBuilder b(w);
  emit_flush(b);
  emit_pipe_mode_select(b, layout_);
  emit_surface_state(b, surface_layout_, deep);
  emit_pipe_buf_addr_state(b, layout_, p, mocs);
  emit_ind_obj_base_addr_state(b, session_.bitstream_address(), bytes, mocs);
  emit_qm_states(b, scaling);
  emit_pic_state(b, layout_, sps, pps);
  if (pps.tiles_enabled) emit_tile_state(b, sps, pps);
  for (uint64_t k = 0; k < jobs_.count(); ++k) {
    const SklHevcSlice& j = jobs_[k];
    const h265::OffloadSlice& info = picture.slice_info[k];
    const h265::SliceHeader& sh = *info.header;
    emit_slice_state(b, layout_, sh, j);
    const uint32_t lists = static_cast<uint32_t>(lists_of(sh.type));
    for (uint32_t l = 0; l < lists; ++l) emit_ref_idx_state(b, l, picture, info, store);
    if (weighted(pps, sh.type))
      for (uint32_t l = 0; l < lists; ++l) emit_weightoffset_state(b, l, sh);
    emit_bsd_object(b, j);
  }
  if (!b.ok()) [[unlikely]] return fail();

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status, SklStatusSet::Hcp);
  if (st == MemStatus::Timeout) [[unlikely]] return false;   // the engine may still write the surfaces: left alone (see quiescent())
  if (st != MemStatus::Ok) [[unlikely]] return fail();
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  Surface& here = surfaces_[slot];
  here.valid = true;
  here.generation = generation_;
  here.poc = picture.poc;
  if (!read_back(slot, picture)) [[unlikely]] return fail();
  return true;
}

SubmitResult IntelSklHevcDecoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool IntelSklHevcDecoder::receive(VideoFrame* frame) {
  VideoFrame in;
  if (!cpu_.receive(&in)) return false;
  if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(in.pts_us, in.keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

VideoFormat IntelSklHevcDecoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelSklHevcDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + flagged_;
  return s;
}

}  // namespace hardware::intel_skl
