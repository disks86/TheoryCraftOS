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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVp9.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kLine = 64;
constexpr uint32_t kScaleShift = 14;          // the scale factors' fraction bits (VP9's REF_SCALE_SHIFT)
constexpr uint8_t kGrey8 = 0x80;              // NV12 mid-grey
constexpr uint32_t kGreyP010 = 0x80008000u;   // two P010 mid-grey words (512 << 6)
constexpr uint32_t kSegments = 8;
constexpr int kSegReferenceFeature = 2, kSegSkipFeature = 3;   // VP9's SEG_LVL_REF_FRAME and SEG_LVL_SKIP

constexpr uint32_t align8(uint32_t v) { return (v + 7u) & ~7u; }
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

void fill_grey(const IntelSklClientBuffer& buffer, bool deep) {
  if (!buffer.valid()) return;
  if (deep) buffer.dwords().fill(kGreyP010);
  else buffer.view().fill(kGrey8);
  buffer.clean();
}

// --- The commands (Commands companion), each into the builder.

void emit_flush(PacketBuilder& b) {
  b.begin<packet::MiFlushDw>();
  b.set(packet::MiFlushDw::kVideoPipelineCacheInvalidate, 1);   // 13: invalidate the decoder's caches
}

void emit_pipe_mode_select(PacketBuilder& b, const SklHcpLayout& layout) {
  using C = packet::HcpPipeModeSelect;
  b.begin<C>(layout.pipe_mode_select);
  b.set(C::kCodecSelect, C::kCodecSelectDecode);
  b.set(C::kCodecStandardSelect, C::kCodecStandardSelectVp9);
}

// 2.4 step 2: dword 1 the id and pitch - 1, dword 2 the format and the Y-to-Cb offset in rows.
void emit_surface_state(PacketBuilder& b, uint64_t id, const intel_mfx::Nv12TiledLayout& layout, bool deep) {
  using C = packet::HcpSurfaceState;
  b.begin<C>();
  b.set(C::kSurfacePitch, layout.pitch - 1);
  b.set(C::kSurfaceId, id);
  b.set(C::kYOffsetForUCb, layout.chroma_offset_rows);
  b.set(C::kSurfaceFormat, deep ? C::kSurfaceFormatP010 : C::kSurfaceFormatPlanar4208);
}

struct FrameBuffers {
  uint64_t current = 0;
  uint64_t reference[3] = {};   // LAST, GOLDEN, ALTREF
  uint64_t scratch[8] = {};     // deblocking line, tile line, tile column; metadata line, tile line, tile column; HVD line, tile
  uint64_t motion_current = 0, motion_previous = 0, probability = 0, segment_ids = 0;
};

// HCP_PIPE_BUF_ADDR_STATE for VP9: the destination, the deblocking and metadata buffers in the places HEVC uses, no SAO buffers, the
// current frame's motion vectors, the three references in the first entries of the reference group, the previous frame's motion vectors
// in the first entry of the collocated group, then the probability, segment ID and HVD buffers of the VP9 dwords.
void emit_pipe_buf_addr_state(PacketBuilder& b, const SklHcpLayout& layout, const FrameBuffers& p, uint32_t mocs) {
  using C = packet::HcpPipeBufAddrState;
  b.begin<C>(layout.pipe_buf_addr);
  b.set_address(C::kDecodedPictureAddress, p.current);
  b.set(C::kDecodedPictureAddressAttributes, mocs);
  const packet::Field address[6] = {C::kDeblockingFilterLineBufferAddress, C::kDeblockingFilterTileLineBufferAddress,
                                    C::kDeblockingFilterTileColumnBufferAddress, C::kMetadataLineBufferAddress,
                                    C::kMetadataTileLineBufferAddress, C::kMetadataTileColumnBufferAddress};
  const packet::Field attributes[6] = {C::kDeblockingFilterLineBufferAddressAttributes, C::kDeblockingFilterTileLineBufferAddressAttributes,
                                       C::kDeblockingFilterTileColumnBufferAddressAttributes, C::kMetadataLineBufferAddressAttributes,
                                       C::kMetadataTileLineBufferAddressAttributes, C::kMetadataTileColumnBufferAddressAttributes};
  for (uint32_t i = 0; i < 6; ++i) {
    b.set_address(address[i], p.scratch[i]);
    b.set(attributes[i], mocs);
  }
  b.set_address(C::kCurrentMvTemporalBufferAddress, p.motion_current);
  b.set(C::kCurrentMvTemporalBufferAddressAttributes, mocs);
  for (uint32_t i = 0; i < 3; ++i) b.set_member(C::kGroup0, i, C::kG0ReferencePictureAddress, p.reference[i]);
  b.set(C::kReferencePictureAddressAttributes, mocs);
  b.set_member(C::kGroup1, 0, C::kG1CollocatedMvTemporalBufferAddress, p.motion_previous);
  b.set(C::kCollocatedMvTemporalBufferAddressAttributes, mocs);
  b.set_address(C::kVp9ProbabilityBufferAddress, p.probability);
  b.set(C::kVp9ProbabilityBufferAddressAttributes, mocs);
  b.set_address(C::kVp9SegmentIdBufferAddress, p.segment_ids);
  b.set(C::kVp9SegmentIdBufferAddressAttributes, mocs);
  b.set_address(C::kVp9HvdLineRowStoreBufferAddress, p.scratch[6]);
  b.set(C::kVp9HvdLineRowStoreBufferAddressAttributes, mocs);
  b.set_address(C::kVp9HvdTileRowStoreBufferAddress, p.scratch[7]);
  b.set(C::kVp9HvdTileRowStoreBufferAddressAttributes, mocs);
}

void emit_ind_obj_base_addr_state(PacketBuilder& b, uint64_t bitstream, uint64_t bytes, uint32_t mocs) {
  using C = packet::HcpIndObjBaseAddrState;
  b.begin<C>();
  b.set_address(C::kHcpIndirectBitstreamObjectBaseAddress, bitstream);
  b.set(C::kHcpIndirectBitstreamObjectAddressAttributes, mocs);
  b.set_address(C::kHcpIndirectBitstreamObjectAccessUpperBound, bitstream + align_up(bytes + SklVideoSession::kBitstreamPadding, 4096));
}

// HCP_VP9_SEGMENT_STATE of segment `id`: its reference and skip features (no reference on key and intra-only frames), the loop filter
// level of each reference and mode, and its quantizer steps.
void emit_segment_state(PacketBuilder& b, const vp9::OffloadFrame& f, uint32_t id, bool intra) {
  using C = packet::HcpVp9SegmentState;
  b.begin<C>();
  b.set(C::kSegmentId, id);
  const int s = static_cast<int>(id);
  const bool reference = f.seg.active(s, kSegReferenceFeature);
  b.set(C::kSegmentReferenceEnable, reference);
  b.set(C::kSegmentReference, reference && !intra ? static_cast<uint32_t>(f.seg.feature_data[s][kSegReferenceFeature]) & 3u : 0u);
  b.set(C::kSegmentSkipped, f.seg.active(s, kSegSkipFeature));
  if (f.filter_level != 0) {
    const packet::Field level[4][2] = {{C::kFilterLevelRef0Mode0, C::kFilterLevelRef0Mode1}, {C::kFilterLevelRef1Mode0, C::kFilterLevelRef1Mode1},
                                       {C::kFilterLevelRef2Mode0, C::kFilterLevelRef2Mode1}, {C::kFilterLevelRef3Mode0, C::kFilterLevelRef3Mode1}};
    for (uint32_t r = 0; r < 4; ++r)
      for (uint32_t m = 0; m < 2; ++m) b.set(level[r][m], f.lf_adj_level[s][r][m]);
  }
  b.set(C::kLumaDcQuantScale, static_cast<uint32_t>(f.dequant[s][0]));
  b.set(C::kLumaAcQuantScale, static_cast<uint32_t>(f.dequant[s][1]));
  b.set(C::kChromaDcQuantScale, static_cast<uint32_t>(f.dequant[s][2]));
  b.set(C::kChromaAcQuantScale, static_cast<uint32_t>(f.dequant[s][3]));
}

// The references as HCP_VP9_PIC_STATE takes them: each present one's coded size and its scale factors.
struct ReferenceSizes {
  bool present[3] = {false, false, false};
  uint32_t width[3] = {}, height[3] = {};
  uint32_t scale_x[3] = {}, scale_y[3] = {};
};

void emit_pic_state(PacketBuilder& b, const vp9::OffloadFrame& f, const SklVp9FrameFlags& flags, const ReferenceSizes& refs, bool deep) {
  using C = packet::HcpVp9PicState;
  const bool key = f.info.key_frame;
  b.begin<C>();
  // The size of whole 8 x 8 blocks, minus one (status file).
  b.set(C::kFrameWidth, align8(static_cast<uint32_t>(f.info.width)) - 1);
  b.set(C::kFrameHeight, align8(static_cast<uint32_t>(f.info.height)) - 1);
  b.set(C::kFrameType, key ? C::kFrameTypeKeyFrame : C::kFrameTypeInterFrame);
  b.set(C::kAdaptProbabilities, flags.adapt_probabilities);
  b.set(C::kIntraOnly, f.info.intra_only);
  b.set(C::kAllowHiPrecisionMv, f.hp_mv);
  b.set(C::kMotionCompensationFilterType, static_cast<uint32_t>(f.interp_filter));   // (VP9's numbering is the engine's)
  b.set(C::kReferenceFrameSignBias, uint32_t(f.sign_bias[0] != 0) | uint32_t(f.sign_bias[1] != 0) << 1 | uint32_t(f.sign_bias[2] != 0) << 2);
  b.set(C::kUsePrevInFindMvReferences, flags.use_previous_mvs);
  b.set(C::kLastFrameType, flags.last_was_key ? C::kLastFrameTypeKeyFrame : C::kLastFrameTypeNonKeyFrame);
  b.set(C::kRefreshFrameContextEnable, f.refresh_frame_context);
  b.set(C::kErrorResilientModeEnable, f.error_resilient);
  b.set(C::kFrameParallelDecodingModeEnable, f.frame_parallel);
  b.set(C::kFilterLevel, static_cast<uint32_t>(f.filter_level));
  b.set(C::kSharpnessLevel, static_cast<uint32_t>(f.sharpness_level));
  b.set(C::kSegmentationEnable, f.seg.enabled);
  b.set(C::kSegmentationUpdateMap, f.seg.enabled && f.seg.update_map);
  b.set(C::kSegmentationTemporalUpdate, flags.temporal_update);
  b.set(C::kLosslessMode, flags.lossless);
  b.set(C::kSegmentIdStreamOutEnable, flags.segment_ids_out);
  b.set(C::kSegmentIdStreamInEnable, flags.segment_ids_in);
  b.set(C::kLog2TileColumn, static_cast<uint32_t>(f.log2_tile_cols));
  b.set(C::kLog2TileRow, static_cast<uint32_t>(f.log2_tile_rows));
  b.set(C::kChromaSamplingFormat, C::kChromaSamplingFormatFormat420);
  b.set(C::kBitDepth, deep ? C::kBitDepthN10Bit : C::kBitDepthN8Bit);
  b.set(C::kProfileLevel, deep ? C::kProfileLevelProfile2 : C::kProfileLevelProfile0);
  const packet::Field scale_y[3] = {C::kVerticalScaleFactorForLast, C::kVerticalScaleFactorForGolden, C::kVerticalScaleFactorForAltref};
  const packet::Field scale_x[3] = {C::kHorizontalScaleFactorForLast, C::kHorizontalScaleFactorForGolden, C::kHorizontalScaleFactorForAltref};
  const packet::Field width[3] = {C::kLastFrameWidth, C::kGoldenFrameWidth, C::kAltrefFrameWidth};
  const packet::Field height[3] = {C::kLastFrameHeight, C::kGoldenFrameHeight, C::kAltrefFrameHeight};
  for (uint32_t i = 0; i < 3; ++i) {
    if (!refs.present[i]) continue;
    b.set(scale_x[i], refs.scale_x[i]);
    b.set(scale_y[i], refs.scale_y[i]);
    b.set(width[i], refs.width[i] - 1);
    b.set(height[i], refs.height[i] - 1);
  }
  b.set(C::kUncompressedHeaderLength, f.uncompressed_header_bytes);
  b.set(C::kFirstPartitionSize, f.compressed_header_bytes);
  b.set(C::kMotionCompScalingEnable, 1);
}

// 2.4 step 6: one object for the compressed header and the tiles, which follow the uncompressed header in the bitstream buffer.
void emit_bsd_object(PacketBuilder& b, uint32_t offset, uint32_t bytes) {
  using C = packet::HcpBsdObject;
  b.begin<C>();
  b.set(C::kIndirectBsdDataLength, bytes);
  b.set(C::kIndirectBsdDataStartAddress, offset);
}

}  // namespace

SklVp9Support vp9_support(const IntelSklIdentity& identity) {
  SklVp9Support s;
  // 13 and Media 1: profile 0 on all but Skylake, profile 2 on Kaby Lake, Coffee Lake, Comet Lake and Gemini Lake.
  s.profile0 = !identity.skylake();
  s.profile2 = identity.kaby_lake() || identity.coffee_or_comet() || identity.gemini_lake();
  return s;
}

SklVp9BufferBytes vp9_scratch_bytes(uint32_t width, uint32_t height, bool deep) {
  const uint64_t wsb = (uint64_t{width} + 63) / 64, hsb = (uint64_t{height} + 63) / 64;
  const uint64_t d = deep ? 2 : 1;
  SklVp9BufferBytes b;
  b.deblocking_line = wsb * 18 * d * kLine;
  b.deblocking_tile_line = b.deblocking_line;
  b.deblocking_tile_column = hsb * 17 * d * kLine;
  b.metadata_line = wsb * 5 * kLine;
  b.metadata_tile_line = b.metadata_line;
  b.metadata_tile_column = hsb * 5 * kLine;
  b.hvd_line = wsb * kLine;
  b.hvd_tile = b.hvd_line;
  b.probability = 32 * kLine;
  b.segment_id = wsb * hsb * kLine;
  b.motion_vector = wsb * hsb * 9 * kLine;
  return b;
}

bool vp9_scale_factor(uint32_t reference, uint32_t frame, uint32_t* factor) {
  if (reference == 0 || frame == 0 || uint64_t{reference} > uint64_t{frame} * 2 || uint64_t{frame} > uint64_t{reference} * 16) [[unlikely]] {
    return false;
  }
  *factor = static_cast<uint32_t>((uint64_t{reference} << kScaleShift) / frame);
  return true;
}

SklVp9FrameFlags vp9_frame_flags(const vp9::OffloadFrame& f, const SklVp9LastFrame& last) {
  SklVp9FrameFlags flags;
  const bool key = f.info.key_frame, intra = key || f.info.intra_only;
  const uint32_t width = static_cast<uint32_t>(f.info.width), height = static_cast<uint32_t>(f.info.height);
  const bool same_size = last.valid && last.width == width && last.height == height;
  // 2.4: the previous frame's motion vectors only for an inter frame that is not error resilient, after a frame of the same size that was
  // shown and was neither a key frame nor intra-only.
  flags.use_previous_mvs = !intra && !f.error_resilient && same_size && last.shown && !last.key && !last.intra_only;
  flags.clear_segment_ids = intra || f.error_resilient || !same_size;
  flags.segment_ids_out = f.seg.enabled && f.seg.update_map;
  flags.temporal_update = !intra && f.seg.temporal_update;
  // The map is read where it is not coded in full: key, intra-only and error-resilient frames (a cleared map), a frame that keeps the
  // map, and a temporal update (it predicts from the map).
  flags.segment_ids_in = intra || f.error_resilient || (f.seg.enabled && (!f.seg.update_map || f.seg.temporal_update));
  flags.adapt_probabilities = !f.error_resilient && !f.frame_parallel;
  flags.lossless = f.base_qindex == 0 && f.y_dc_delta_q == 0 && f.uv_dc_delta_q == 0 && f.uv_ac_delta_q == 0;
  flags.last_was_key = !last.valid || last.key;
  return flags;
}

bool vp9_detile_to_samples(ConstByteView tiled, const intel_mfx::Nv12TiledLayout& layout, bool deep, const ArrayView<uint16_t> (&plane)[3],
                           const uint32_t (&stride)[3], const int (&width)[3], const int (&height)[3]) {
  const uint32_t bytes = deep ? 2u : 1u;
  if (layout.pitch == 0 || tiled.size() < layout.size) [[unlikely]] return false;
  for (uint32_t p = 0; p < 3; ++p) {
    if (width[p] <= 0 || height[p] <= 0 || stride[p] < static_cast<uint32_t>(width[p])) [[unlikely]] return false;
    const uint64_t need = uint64_t{static_cast<uint32_t>(height[p]) - 1} * stride[p] + static_cast<uint32_t>(width[p]);
    if (plane[p].size() < need) [[unlikely]] return false;
  }
  if (width[1] != width[2] || height[1] != height[2]) [[unlikely]] return false;
  const uint32_t luma_w = static_cast<uint32_t>(width[0]), luma_h = static_cast<uint32_t>(height[0]);
  const uint32_t chroma_w = static_cast<uint32_t>(width[1]), chroma_h = static_cast<uint32_t>(height[1]);
  const uint64_t luma_bytes = uint64_t{luma_w} * bytes, chroma_bytes = uint64_t{chroma_w} * 2 * bytes;
  const uint64_t rows = layout.size / layout.pitch;
  if (luma_bytes > layout.pitch || chroma_bytes > layout.pitch || luma_h > layout.aligned_height ||
      uint64_t{layout.chroma_offset_rows} + chroma_h > rows) [[unlikely]] {
    return false;
  }
  // A 16-byte span of a Y tile row is contiguous: its samples go out together.
  for (uint32_t row = 0; row < luma_h; ++row) {
    const ArrayView<uint16_t> out = plane[0].subview(uint64_t{row} * stride[0], luma_w);
    for (uint64_t x = 0; x < luma_bytes; x += 16) {
      const uint64_t n = luma_bytes - x < 16 ? luma_bytes - x : 16;
      const ConstByteView src = tiled.subview(intel_mfx::y_tile_offset(layout.pitch, static_cast<uint32_t>(x), row), n);
      if (deep) {
        for (uint64_t k = 0; k + 1 < n; k += 2) out[(x + k) / 2] = static_cast<uint16_t>((uint32_t{src[k]} | uint32_t{src[k + 1]} << 8) >> 6);
      } else {
        for (uint64_t k = 0; k < n; ++k) out[x + k] = src[k];
      }
    }
  }
  // Chroma: Cb and Cr samples alternate, each pair to the two planes.
  const uint64_t pair = 2 * bytes;
  for (uint32_t row = 0; row < chroma_h; ++row) {
    const ArrayView<uint16_t> cb = plane[1].subview(uint64_t{row} * stride[1], chroma_w);
    const ArrayView<uint16_t> cr = plane[2].subview(uint64_t{row} * stride[2], chroma_w);
    for (uint64_t x = 0; x < chroma_bytes; x += 16) {
      const uint64_t n = chroma_bytes - x < 16 ? chroma_bytes - x : 16;
      const ConstByteView src = tiled.subview(intel_mfx::y_tile_offset(layout.pitch, static_cast<uint32_t>(x), layout.chroma_offset_rows + row), n);
      for (uint64_t k = 0; k + pair <= n; k += pair) {
        const uint64_t i = (x + k) / pair;
        if (deep) {
          cb[i] = static_cast<uint16_t>((uint32_t{src[k]} | uint32_t{src[k + 1]} << 8) >> 6);
          cr[i] = static_cast<uint16_t>((uint32_t{src[k + 2]} | uint32_t{src[k + 3]} << 8) >> 6);
        } else {
          cb[i] = src[k];
          cr[i] = src[k + 1];
        }
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------- IntelSklVp9Decoder

IntelSklVp9Decoder::IntelSklVp9Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config,
                                       const SklHcpLayout& layout, const SklVp9Support& support)
    : allocator_(allocator), shared_(shared), config_(config), layout_(layout), support_(support), session_(allocator, shared), cpu_(allocator),
      out_(allocator) {
  for (int& s : slot_) s = -1;
}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklVp9Decoder::~IntelSklVp9Decoder() { session_.detach(); }

bool IntelSklVp9Decoder::prepare() {
  if (prepared_) return true;
  if (!session_.attach(*this, SklEngineChoice::Vcs0Only)) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  return true;
}

void IntelSklVp9Decoder::forget_stream() {
  for (int& s : slot_) s = -1;
  ++generation_;
  last_ = SklVp9LastFrame{};
  probabilities_valid_ = false;
  contexts_.reset();
}

void IntelSklVp9Decoder::release_engine() {
  for (Surface& s : surfaces_) {
    s.picture.release();
    s.width = s.height = 0;
    s.generation = 0;
  }
  for (IntelSklClientBuffer& b : scratch_) b.release();
  probability_.release();
  segment_ids_.release();
  motion_[0].release();
  motion_[1].release();
  segment_width_ = segment_height_ = 0;
  forget_stream();
}

void IntelSklVp9Decoder::reset() {
  cpu_.reset();
  // The stream restarts at a key frame: nothing the engine holds is a reference of it.
  forget_stream();
}

bool IntelSklVp9Decoder::accepts(const vp9::FrameHeaderInfo& info, int ss_x, int ss_y) {
  const bool format = ss_x == 1 && ss_y == 1 &&
                      ((info.profile == 0 && info.bit_depth == 8 && support_.profile0) || (info.profile == 2 && info.bit_depth == 10 && support_.profile2));
  const bool fits = format && info.width > 0 && info.height > 0 && static_cast<uint32_t>(info.width) <= kMaxSide &&
                    static_cast<uint32_t>(info.height) <= kMaxSide;
  if (!prepared_ || !fits) {
    if (engine_stream_) forget_stream();   // the CPU decoder takes over: what the engine holds is no longer its pictures
    engine_stream_ = false;
    return false;
  }
  // A stream already on the engine stays there (its references are the engine's); a new one starts there only while the device is open.
  if (!engine_stream_ && !shared_->open()) return false;
  if (!engine_stream_) forget_stream();
  engine_stream_ = true;
  return true;
}

// A surface no reference slot holds, other than `current` and the frame's references.
int IntelSklVp9Decoder::free_surface(const int (&taken)[3], int current) const {
  for (int s = 0; s < static_cast<int>(kSurfaces); ++s) {
    bool used = s == current || s == taken[0] || s == taken[1] || s == taken[2];
    for (int held : slot_) used = used || held == s;
    if (!used) return s;
  }
  return -1;
}

bool IntelSklVp9Decoder::shape(IntelSklGt& gt, Surface& s, uint32_t width, uint32_t height, bool deep) {
  const uint32_t w8 = align8(width), h8 = align8(height);
  intel_mfx::Nv12TiledLayout layout;
  // P010 rows are twice as wide in bytes; the chroma rows follow the luma as in NV12.
  if (!intel_mfx::nv12_tiled_layout(deep ? w8 * 2 : w8, h8, &layout)) [[unlikely]] return false;
  if (!s.picture.valid() || s.picture.bytes() < layout.size) {
    s.picture.release();
    s.generation = 0;
    if (s.picture.allocate(gt, layout.size) != MemStatus::Ok) [[unlikely]] return false;
  }
  s.layout = layout;
  s.width = width;
  s.height = height;
  s.deep = deep;
  return true;
}

// The surface reference slot `slot` holds for this stream; a slot that holds none (its frame failed, or the stream started without it)
// gets a mid-grey picture of the frame's size, as the CPU decoder shows what it could not decode.
int IntelSklVp9Decoder::reference(IntelSklGt& gt, int slot, const vp9::OffloadFrame& frame, const int (&taken)[3], int current) {
  if (slot < 0 || slot >= static_cast<int>(kSlots)) [[unlikely]] return -1;
  const int held = slot_[slot];
  if (held >= 0 && surfaces_[held].generation == generation_ && surfaces_[held].picture.valid()) return held;
  const int s = free_surface(taken, current);
  if (s < 0) [[unlikely]] return -1;
  const bool deep = frame.info.bit_depth > 8;
  if (!shape(gt, surfaces_[s], static_cast<uint32_t>(frame.info.width), static_cast<uint32_t>(frame.info.height), deep)) [[unlikely]] return -1;
  fill_grey(surfaces_[s].picture, deep);
  surfaces_[s].generation = generation_;
  slot_[slot] = s;
  ++grey_references_;
  return s;
}

// The frame takes the reference slots it refreshes, whatever came of it (the CPU decoder keeps a failed frame as a grey picture, and the
// engine's slot then holds the same). `current` < 0: no surface could be had; the slots then hold none.
void IntelSklVp9Decoder::install(const vp9::OffloadFrame& frame, int current, bool decoded) {
  for (uint32_t i = 0; i < kSlots; ++i)
    if (frame.refresh_frame_flags & (1 << i)) slot_[i] = current;
  if (!decoded) {
    // What depends on this frame's engine output starts over.
    last_ = SklVp9LastFrame{};
    probabilities_valid_ = false;
  }
}

bool IntelSklVp9Decoder::engine_frame(IntelSklGt& gt, const vp9::OffloadFrame& f, int current) {
  const uint32_t width = static_cast<uint32_t>(f.info.width), height = static_cast<uint32_t>(f.info.height);
  const bool deep = f.info.bit_depth > 8;
  const bool intra = f.info.key_frame || f.info.intra_only;
  // The header fields as the picture state holds them, and the frame as the bitstream object reads it.
  const uint64_t header = f.uncompressed_header_bytes, compressed = f.compressed_header_bytes;
  if (f.info.width <= 0 || f.info.height <= 0 || width > kMaxSide || height > kMaxSide || (deep != (f.info.bit_depth == 10)) ||
      (deep ? !support_.profile2 : (f.info.bit_depth != 8 || !support_.profile0)) || header == 0 || header > kMaxHeaderBytes ||
      compressed == 0 || compressed > kMaxFirstPartition || f.data.size() <= header + compressed ||
      f.data.size() > SklVideoSession::kMaxBitstreamBytes - SklVideoSession::kBitstreamPadding || f.log2_tile_cols < 0 || f.log2_tile_cols > 6 ||
      f.log2_tile_rows < 0 || f.log2_tile_rows > 2 || f.interp_filter < 0 || f.interp_filter > 4 || f.filter_level < 0 || f.filter_level > 63 ||
      f.sharpness_level < 0 || f.sharpness_level > 7) [[unlikely]] {
    return false;
  }
  for (const auto& plane : f.plane)
    if (plane.empty()) [[unlikely]] return false;
  Surface& out = surfaces_[current];
  if (!shape(gt, out, width, height, deep)) [[unlikely]] return false;

  // The references: three for an inter frame, each scaled from its own size; none for a key or intra-only frame (the destination's
  // values stand in for them, 2.4 step 2).
  const uint32_t mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  FrameBuffers p;
  p.current = out.picture.address();
  ReferenceSizes sizes;
  int ref[3] = {-1, -1, -1};
  if (!intra) {
    bool any_valid = false;
    for (uint32_t i = 0; i < 3; ++i) {
      ref[i] = reference(gt, f.ref_slot[i], f, ref, current);
      if (ref[i] < 0) [[unlikely]] return false;
      const Surface& r = surfaces_[ref[i]];
      if (r.deep != deep) [[unlikely]] return false;   // (a reference of another bit depth: the stream is damaged)
      uint32_t sx = 0, sy = 0;
      if (vp9_scale_factor(r.width, width, &sx) && vp9_scale_factor(r.height, height, &sy)) {
        sizes.present[i] = true;
        sizes.width[i] = r.width;
        sizes.height[i] = r.height;
        sizes.scale_x[i] = sx;
        sizes.scale_y[i] = sy;
        p.reference[i] = r.picture.address();
        any_valid = true;
      } else {
        // Outside VP9's scaling range: as a missing reference (the CPU decoder marks blocks that use it corrupt; status file).
        ref[i] = -1;
        p.reference[i] = p.current;
      }
    }
    if (!any_valid) [[unlikely]] return false;   // VP9 requires one usable reference
  } else {
    for (uint64_t& r : p.reference) r = p.current;
  }

  // The scratch buffers of 2.4.
  const SklVp9BufferBytes bytes = vp9_scratch_bytes(width, height, deep);
  const uint64_t scratch_bytes[8] = {bytes.deblocking_line, bytes.deblocking_tile_line, bytes.deblocking_tile_column, bytes.metadata_line,
                                     bytes.metadata_tile_line, bytes.metadata_tile_column, bytes.hvd_line, bytes.hvd_tile};
  for (uint32_t i = 0; i < 8; ++i) {
    if (session_.ensure_buffer(gt, scratch_[i], scratch_bytes[i]) != MemStatus::Ok) [[unlikely]] return false;
    p.scratch[i] = scratch_[i].address();
  }
  const bool fresh_probabilities = !probability_.valid();
  if (session_.ensure_buffer(gt, probability_, bytes.probability) != MemStatus::Ok ||
      session_.ensure_buffer(gt, segment_ids_, bytes.segment_id) != MemStatus::Ok ||
      session_.ensure_buffer(gt, motion_[0], bytes.motion_vector) != MemStatus::Ok ||
      session_.ensure_buffer(gt, motion_[1], bytes.motion_vector) != MemStatus::Ok) [[unlikely]] {
    return false;
  }
  if (fresh_probabilities) probabilities_valid_ = false;
  p.probability = probability_.address();
  p.segment_ids = segment_ids_.address();
  p.motion_current = motion_[current_motion_].address();
  p.motion_previous = motion_[current_motion_ ^ 1u].address();

  const SklVp9FrameFlags flags = vp9_frame_flags(f, last_);
  // The segment map starts over on key, intra-only and error-resilient frames and when the size changes.
  if (flags.clear_segment_ids || segment_width_ != width || segment_height_ != height) {
    segment_ids_.view().fill(0);
    segment_ids_.clean();
    segment_width_ = width;
    segment_height_ = height;
  }

  // The probabilities the frame starts from (2.4 rules 1 to 4); the previous frame's adapted ones go back into its context first.
  intel_vp9::ProbabilityContexts::Frame pf;
  pf.key = f.info.key_frame;
  pf.intra_only = f.info.intra_only;
  pf.error_resilient = f.error_resilient;
  pf.refresh_frame_context = f.refresh_frame_context;
  pf.reset_frame_context = static_cast<uint32_t>(f.reset_frame_context);
  pf.frame_context_idx = static_cast<uint32_t>(f.frame_context_idx);
  pf.segmentation_enabled = f.seg.enabled;
  pf.segmentation_update_map = f.seg.update_map;
  for (uint32_t i = 0; i < 7; ++i) pf.segment_tree_probs[i] = f.seg.tree_probs[i];
  for (uint32_t i = 0; i < 3; ++i) pf.segment_pred_probs[i] = f.seg.pred_probs[i];
  probability_.invalidate();
  const ByteView buffer = probability_.view().first(intel_vp9::kProbabilityBufferBytes);
  // (prepare() copies the engine's output into the saved context before it writes the buffer from a context: the two may be the same memory.)
  contexts_.prepare(pf, probabilities_valid_ ? ConstByteView(buffer) : ConstByteView(), buffer);
  probabilities_valid_ = false;
  probability_.clean();

  // The frame as it is: the engine reads the compressed header and the tiles behind the uncompressed header.
  uint64_t stored = 0;
  const ConstByteView whole = f.data;
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(&whole, 1), &stored) != MemStatus::Ok) [[unlikely]] return false;

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kJobDwords, &space) != MemStatus::Ok) [[unlikely]] return false;
  intel_mem::IntelMemCommandWriter w(space);
  PacketBuilder b(w);
  // Media 2 and 2.4: the job's commands in their fixed order.
  emit_flush(b);
  emit_pipe_mode_select(b, layout_);
  emit_surface_state(b, packet::HcpSurfaceState::kSurfaceIdCurrentDecodedPicture, out.layout, deep);
  const uint64_t ids[3] = {packet::HcpSurfaceState::kSurfaceIdPrevReferencePicture, packet::HcpSurfaceState::kSurfaceIdGoldenReferencePicture,
                           packet::HcpSurfaceState::kSurfaceIdAltrefReferencePicture};
  for (uint32_t i = 0; i < 3; ++i) emit_surface_state(b, ids[i], ref[i] >= 0 ? surfaces_[ref[i]].layout : out.layout, deep);
  emit_pipe_buf_addr_state(b, layout_, p, mocs);
  emit_ind_obj_base_addr_state(b, session_.bitstream_address(), stored, mocs);
  const uint32_t segments = f.seg.enabled ? kSegments : 1;
  for (uint32_t s = 0; s < segments; ++s) emit_segment_state(b, f, s, intra);
  emit_pic_state(b, f, flags, sizes, deep);
  emit_bsd_object(b, static_cast<uint32_t>(header), static_cast<uint32_t>(f.data.size() - header));
  if (!b.ok()) [[unlikely]] return false;

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status, SklStatusSet::Hcp);
  if (st != MemStatus::Ok) [[unlikely]] return false;
  last_status_ = status;
  out.generation = generation_;
  out.picture.invalidate();
  if (!vp9_detile_to_samples(out.picture.view(), out.layout, deep, f.plane, f.stride, f.plane_width, f.plane_height)) [[unlikely]] return false;
  probabilities_valid_ = true;
  current_motion_ ^= 1u;
  last_.valid = true;
  last_.key = f.info.key_frame;
  last_.intra_only = f.info.intra_only;
  last_.shown = f.info.show_frame;
  last_.width = width;
  last_.height = height;
  return true;
}

bool IntelSklVp9Decoder::decode_frame(const vp9::OffloadFrame& frame) {
  SklVideoLease lease(*shared_, session_);
  // An earlier frame that timed out still owns the memory: nothing of it is touched (not even greyed) until the GT ended it.
  if (!lease.usable() || session_.quiescent() != MemStatus::Ok) [[unlikely]] {
    install(frame, -1, false);
    ++failed_;
    return false;
  }
  const int none[3] = {-1, -1, -1};
  const int current = free_surface(none, -1);
  if (current < 0) [[unlikely]] {
    install(frame, -1, false);
    ++failed_;
    return false;
  }
  if (!engine_frame(lease.gt(), frame, current)) [[unlikely]] {
    // A frame still on the engine (timed out) keeps its memory as it is; otherwise the slots it refreshes hold grey, as the CPU
    // decoder's picture is.
    Surface& s = surfaces_[current];
    const bool engine_owns = session_.quiescent() != MemStatus::Ok;
    if (!engine_owns && s.picture.valid() && s.width == static_cast<uint32_t>(frame.info.width) && s.height == static_cast<uint32_t>(frame.info.height)) {
      fill_grey(s.picture, s.deep);
      s.generation = generation_;
      install(frame, current, false);
    } else {
      s.generation = 0;
      install(frame, -1, false);
    }
    ++failed_;
    return false;
  }
  install(frame, current, true);
  ++decoded_;
  return true;
}

SubmitResult IntelSklVp9Decoder::submit(const VideoPacket& packet) {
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

bool IntelSklVp9Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelSklVp9Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelSklVp9Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_skl
