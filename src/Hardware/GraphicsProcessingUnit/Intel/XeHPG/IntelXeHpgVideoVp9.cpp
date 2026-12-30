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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoVp9.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
// The VP9 default probabilities and dequantizer tables (generated from libvpx for the software decoder): the normative values of the
// VP9 specification, read here, never written.
#include "Hardware/VideoCodec/Software/Vp9Data.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

namespace {

namespace mat = st::memoryaddressattributes;
namespace v9 = ::hardware::vp9;
constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kBsdOffsetLimit = 1u << 29;   // HCP_BSD_OBJECT Indirect BSD Data Start Address: bits 28:0
constexpr uint32_t kTrModeTileF = 3;              // MEMORYADDRESSATTRIBUTES Tiled Resource Mode TRMODE_TILEF (Tile4)
constexpr uint32_t kSurfaceIdDecoded = 0, kSurfaceIdLast = 2;   // golden 3, altref 4
constexpr uint32_t kScaleShift = 14;              // the reference scale factors: (reference size << 14) / frame size
constexpr uint32_t kMaxCompressedHeader = 0xffff;
constexpr uint32_t kSurfaceDwords = vcmd::hcp_surface_state::kDwords;
constexpr uint32_t kSegmentDwords = vcmd::hcp_vp9_segment_state::kDwords;

static_assert(vcmd::hcp_surface_state::kDwords == 5 && vcmd::hcp_pipe_buf_addr_state::kDwords == 121 &&
              vcmd::hcp_ind_obj_base_addr_state::kDwords == 29 && vcmd::hcp_vp9_segment_state::kDwords == 8 &&
              vcmd::hcp_vp9_pic_state::kDwords == 42 && vcmd::hcp_bsd_object::kDwords == 3, "HCP VP9 command lengths");

// --- The probability image (2048 bytes): the tables in the order the HCP keeps them.
static_assert(kVp9ProbabilityCoefOffset + 4 * kVp9ProbabilityCoefBytes + 16 == kVp9ProbabilitySkipOffset, "coefficient tables");
static_assert(kVp9ProbabilitySkipOffset + 3 == kVp9ProbabilityInterOffset, "skip probabilities");
static_assert(kVp9ProbabilityInterOffset + kVp9ProbabilityInterBytes == kVp9ProbabilitySegmentOffset, "inter region");
static_assert(kVp9ProbabilitySegmentOffset + kVp9ProbabilitySegmentBytes + 28 == kVp9ProbabilityBytes, "segmentation probabilities");

// Writes the bytes of a context image in order, keeping those inside [lo, hi) of `out` (a whole context): one generator serves the
// full image and the inter region alone.
class ImageWriter {
 public:
  ImageWriter(ByteView out, uint32_t lo, uint32_t hi) : out_(out), lo_(lo), hi_(hi) {}
  void put(uint8_t v) {
    if (at_ >= lo_ && at_ < hi_) out_[at_] = v;
    ++at_;
  }
  void zeros(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) put(0);
  }
  template <uint64_t N>
  void row(const uint8_t (&values)[N]) {
    for (const uint8_t v : values) put(v);
  }
  template <uint64_t M, uint64_t N>
  void table(const uint8_t (&values)[M][N]) {
    for (const auto& r : values) row(r);
  }
  uint32_t at() const { return at_; }

 private:
  ByteView out_;
  uint32_t lo_, hi_;
  uint32_t at_ = 0;
};

// libvpx's [plane][ref][band][context][node] table packed as the HCP keeps it: band 0 has three contexts, bands 1 to 5 six.
void coefficients(ImageWriter& w, const uint8_t (&t)[v9::PLANE_TYPES][v9::REF_TYPES][v9::COEF_BANDS][v9::COEFF_CONTEXTS][v9::UNCONSTRAINED_NODES]) {
  for (const auto& plane : t)
    for (const auto& ref : plane)
      for (uint32_t band = 0; band < v9::COEF_BANDS; ++band) {
        const uint32_t contexts = band == 0 ? 3u : 6u;
        for (uint32_t c = 0; c < contexts; ++c) w.row(ref[band][c]);
      }
}

void nmv(ImageWriter& w, const v9::NmvContext& m) {
  w.row(m.joints);
  for (const v9::NmvComponent& c : m.comps) {
    w.put(c.sign);
    w.row(c.classes);
    w.row(c.class0);
    w.row(c.bits);
  }
  for (const v9::NmvComponent& c : m.comps) {
    w.table(c.class0_fp);
    w.row(c.fp);
  }
  for (const v9::NmvComponent& c : m.comps) {
    w.put(c.class0_hp);
    w.put(c.hp);
  }
}

void write_image(Vp9ProbabilityImage image, ByteView out, uint32_t lo, uint32_t hi) {
  ImageWriter w(out, lo, hi);
  const bool intra = image == Vp9ProbabilityImage::Intra;
  w.table(v9::default_tx_probs.p8x8);
  w.table(v9::default_tx_probs.p16x16);
  w.table(v9::default_tx_probs.p32x32);
  w.zeros(kVp9ProbabilityCoefOffset - w.at());
  coefficients(w, v9::default_coef_probs_4x4);
  coefficients(w, v9::default_coef_probs_8x8);
  coefficients(w, v9::default_coef_probs_16x16);
  coefficients(w, v9::default_coef_probs_32x32);
  w.zeros(kVp9ProbabilitySkipOffset - w.at());
  w.row(v9::default_skip_probs);
  if (intra) {
    // Inter mode, interpolation filter, intra / inter, compound, references and the luma modes are not used by an intra frame (it codes
    // luma modes with the fixed keyframe table the engine has); the partition and chroma-mode tables are the keyframe ones.
    w.zeros(7 * 3 + 4 * 2 + 4 + 5 + 5 * 2 + 5 + 4 * 9);
    w.table(v9::vp9_kf_partition_probs);
    w.zeros(69 + 47);
    w.table(v9::vp9_kf_uv_mode_prob);
  } else {
    w.table(v9::default_inter_mode_probs);
    w.table(v9::default_switchable_interp_prob);
    w.row(v9::default_intra_inter_p);
    w.row(v9::default_comp_inter_p);
    w.table(v9::default_single_ref_p);
    w.row(v9::default_comp_ref_p);
    w.table(v9::default_if_y_probs);
    w.table(v9::default_partition_probs);
    nmv(w, v9::default_nmv_context);
    w.zeros(47);
    w.table(v9::default_if_uv_probs);
  }
  w.zeros(kVp9ProbabilityBytes - w.at());   // the segmentation probabilities and the padding
}

void write_segment_probs(ByteView context, const uint8_t (&tree)[7], const uint8_t (&pred)[3]) {
  uint32_t at = kVp9ProbabilitySegmentOffset;
  for (const uint8_t v : tree) context[at++] = v;
  for (const uint8_t v : pred) context[at++] = v;
}

bool in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; }
bool address_ok(uint64_t a) { return a != 0 && (a & 63) == 0 && a < kAddressLimit; }
bool buffer_ok(const VideoBuffer& b, uint64_t needed) {
  return address_ok(b.address) && b.bytes >= needed && b.bytes <= kAddressLimit - b.address;
}
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool intra_of(const Vp9PictureParams& p) { return p.key_frame || p.intra_only; }
bool yuv444(const Vp9PictureParams& p) { return !p.subsampling_x; }
uint32_t format_of(const Vp9PictureParams& p) {
  const uint32_t band = p.bit_depth == 8 ? 0u : (p.bit_depth == 10 ? 1u : 2u);
  // HCP_SURFACE_STATE Surface Format: PLANAR_420_8, P010, P016; AYUV4444, Y410, Y416.
  constexpr uint32_t kTable[2][3] = {{4, 13, 14}, {2, 10, 12}};
  return kTable[yuv444(p) ? 1 : 0][band];
}
uint32_t pixel_bytes(const Vp9PictureParams& p) {
  if (!yuv444(p)) return p.bit_depth == 8 ? 1u : 2u;
  return p.bit_depth == 12 ? 8u : 4u;
}

bool surface_ok(const Vp9PictureParams& p, const Vp9Surface& s, uint32_t width, uint32_t height) {
  if (!address_ok(s.address)) [[unlikely]] return false;
  if (s.pitch == 0 || s.pitch > (1u << 17) || s.pitch < width * pixel_bytes(p)) [[unlikely]] return false;
  const uint32_t aligned = (height + 7u) & ~7u;
  uint64_t rows = height;
  if (!yuv444(p)) {
    if (s.uv_row < aligned || (s.uv_row & 7) != 0 || s.uv_row >= (1u << 15)) [[unlikely]] return false;
    rows = uint64_t{s.uv_row} + (height + 1u) / 2u;
  } else if (s.uv_row != 0) [[unlikely]] {
    return false;   // the packed 4:4:4 formats have one plane
  }
  return uint64_t{s.pitch} * rows <= kAddressLimit - s.address;
}

Vp9BufferParams buffer_params(uint32_t width, uint32_t height, uint8_t depth, ChromaFormat chroma) {
  Vp9BufferParams bp;
  bp.width = width;
  bp.height = height;
  bp.bit_depth = depth;
  bp.chroma = chroma;
  return bp;
}

struct BufferNeed {
  Vp9Buffer kind;
  const VideoBuffer* buffer;
};

// Every buffer of `b` against the sizes 5.1 gives for `bp`.
XeHpgStatus buffers_fit(const Vp9DecoderBuffers& b, const Vp9BufferParams& bp) {
  const BufferNeed needs[] = {
      {Vp9Buffer::DeblockingLine, &b.deblocking_line},         {Vp9Buffer::DeblockingTileLine, &b.deblocking_tile_line},
      {Vp9Buffer::DeblockingTileColumn, &b.deblocking_tile_column}, {Vp9Buffer::MetadataLine, &b.metadata_line},
      {Vp9Buffer::MetadataTileLine, &b.metadata_tile_line},    {Vp9Buffer::MetadataTileColumn, &b.metadata_tile_column},
      {Vp9Buffer::HvdLine, &b.hvd_line},                       {Vp9Buffer::HvdTile, &b.hvd_tile},
      {Vp9Buffer::SegmentId, &b.segment_id},                   {Vp9Buffer::MvTemporal, &b.mv[0]},
      {Vp9Buffer::MvTemporal, &b.mv[1]},                       {Vp9Buffer::MvTemporal, &b.mv_zero},
  };
  for (const BufferNeed& n : needs) {
    uint64_t bytes = 0;
    const XeHpgStatus st = vp9_buffer_size(n.kind, bp, &bytes);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    if (!buffer_ok(*n.buffer, bytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus refs_valid(const Vp9PictureParams& p, ArrayView<const Vp9Reference> refs) {
  if (intra_of(p)) return refs.empty() ? XeHpgStatus::Ok : XeHpgStatus::BadArgument;
  if (refs.size() != kVp9References) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const Vp9Reference& r : refs) {
    if (r.width == 0 || r.height == 0 || r.width > kVideoMaxDimension || r.height > kVideoMaxDimension) [[unlikely]]
      return XeHpgStatus::BadArgument;
    // VP9 7.2 (frame size with refs): 2 * FrameWidth >= RefFrameWidth, FrameWidth <= 16 * RefFrameWidth, the same for the heights.
    if (2u * p.width < r.width || 2u * p.height < r.height || p.width > 16u * r.width || p.height > 16u * r.height) [[unlikely]]
      return XeHpgStatus::BadArgument;
    if (!surface_ok(p, r.surface, r.width, r.height)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

void set_attributes(XeHpgFields& f, uint16_t dword, uint8_t mocs, bool tiled) {
  f.set(mat::kMocs.at(dword), mocs);
  if (tiled) f.set(mat::kTiledResourceMode.at(dword), kTrModeTileF);
}

bool plans_equal(const Vp9FramePlan& a, const Vp9FramePlan& b) {
  return a.context == b.context && a.intra == b.intra && a.key_frame == b.key_frame && a.show_frame == b.show_frame &&
         a.size_changed == b.size_changed && a.restore_inter == b.restore_inter && a.reset_inter == b.reset_inter &&
         a.use_prev_mvs == b.use_prev_mvs && a.last_frame_type == b.last_frame_type && a.mv_current == b.mv_current &&
         a.collocated_zero == b.collocated_zero && a.width == b.width && a.height == b.height;
}

uint16_t dc_q(uint32_t depth, int32_t index) {
  const int32_t i = clamp(index, 0, v9::MAXQ);
  return static_cast<uint16_t>(depth == 8 ? v9::dc_qlookup[i] : (depth == 10 ? v9::dc_qlookup_10[i] : v9::dc_qlookup_12[i]));
}
uint16_t ac_q(uint32_t depth, int32_t index) {
  const int32_t i = clamp(index, 0, v9::MAXQ);
  return static_cast<uint16_t>(depth == 8 ? v9::ac_qlookup[i] : (depth == 10 ? v9::ac_qlookup_10[i] : v9::ac_qlookup_12[i]));
}

}  // namespace

bool vp9_default_probabilities(Vp9ProbabilityImage image, ByteView out) {
  if (out.size() != kVp9ProbabilityBytes) [[unlikely]] return false;
  write_image(image, out, 0, kVp9ProbabilityBytes);
  return true;
}

void vp9_tile_column_limits(uint32_t width, uint32_t* min_log2, uint32_t* max_log2) {
  // VP9 7.2: Sb64Cols = (MiCols + 7) >> 3 with MiCols = (width + 7) >> 3; MAX_TILE_WIDTH_B64 64, MIN_TILE_WIDTH_B64 4.
  const uint32_t sb64_cols = (((width + 7u) >> 3) + 7u) >> 3;
  uint32_t lo = 0;
  while ((64u << lo) < sb64_cols) ++lo;
  uint32_t hi = 1;
  while ((sb64_cols >> hi) >= 4u) ++hi;
  *min_log2 = lo;
  *max_log2 = hi - 1u;
}

XeHpgStatus vp9_check_picture(const Vp9PictureParams& p) {
  if (p.profile > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.profile < 2 ? p.bit_depth != 8 : (p.bit_depth != 10 && p.bit_depth != 12)) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool is420 = p.subsampling_x && p.subsampling_y;
  if ((p.profile & 1) == 0 && !is420) [[unlikely]] return XeHpgStatus::BadArgument;   // profiles 0 and 2 are 4:2:0 only
  if ((p.profile & 1) == 1 && is420) [[unlikely]] return XeHpgStatus::BadArgument;    // profiles 1 and 3 reserve 4:2:0
  // 4:2:2 and 4:4:0: 5.1 rejects them (no buffer multipliers, no surface format).
  if (p.subsampling_x != p.subsampling_y) [[unlikely]] return XeHpgStatus::Unsupported;
  if (p.width == 0 || p.height == 0 || p.width > kVideoMaxDimension || p.height > kVideoMaxDimension) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.key_frame && p.intra_only) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.intra_only && p.show_frame) [[unlikely]] return XeHpgStatus::BadArgument;      // intra_only is coded only when not shown
  if (p.error_resilient && (p.refresh_frame_context || !p.frame_parallel)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.reset_frame_context > 3 || p.frame_context_idx > 3 || p.interp_filter > 4 || p.sign_bias > 7) [[unlikely]] return XeHpgStatus::BadArgument;
  const Vp9LoopFilter& lf = p.loop_filter;
  if (lf.level > 63 || lf.sharpness > 7) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const int8_t d : lf.ref_deltas)
    if (!in_range(d, -63, 63)) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const int8_t d : lf.mode_deltas)
    if (!in_range(d, -63, 63)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(p.delta_q_y_dc, -15, 15) || !in_range(p.delta_q_uv_dc, -15, 15) || !in_range(p.delta_q_uv_ac, -15, 15)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const Vp9Segmentation& s = p.segmentation;
  if (!s.enabled && (s.update_map || s.temporal_update)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.temporal_update && (!s.update_map || intra_of(p))) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.enabled) {
    constexpr int32_t kLimit[4] = {v9::MAXQ, v9::MAX_LOOP_FILTER, 3, 0};
    for (uint32_t i = 0; i < kVp9Segments; ++i) {
      for (uint32_t f = 0; f < 4; ++f) {
        const int32_t v = s.feature_data[i][f];
        const int32_t lo = f == 2 ? 0 : -kLimit[f];
        if (!in_range(v, lo, kLimit[f])) [[unlikely]] return XeHpgStatus::BadArgument;
        if (!s.feature_enabled[i][f] && v != 0) [[unlikely]] return XeHpgStatus::BadArgument;
      }
    }
  }
  uint32_t min_log2 = 0, max_log2 = 0;
  vp9_tile_column_limits(p.width, &min_log2, &max_log2);
  if (p.tile_cols_log2 < min_log2 || p.tile_cols_log2 > (max_log2 > min_log2 ? max_log2 : min_log2) || p.tile_rows_log2 > 2) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (p.uncompressed_header_bytes == 0 || p.uncompressed_header_bytes > kVp9MaxUncompressedHeader) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.compressed_header_bytes == 0 || p.compressed_header_bytes > kMaxCompressedHeader) [[unlikely]] return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

XeHpgStatus vp9_segment_values(const Vp9PictureParams& p, uint32_t segment, Vp9SegmentValues* out) {
  const XeHpgStatus st = vp9_check_picture(p);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (segment >= kVp9Segments || (!p.segmentation.enabled && segment != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  const Vp9Segmentation& s = p.segmentation;
  auto active = [&](Vp9SegmentFeature f) { return s.enabled && s.feature_enabled[segment][static_cast<uint32_t>(f)]; };
  auto data = [&](Vp9SegmentFeature f) { return static_cast<int32_t>(s.feature_data[segment][static_cast<uint32_t>(f)]); };
  Vp9SegmentValues v;
  // 8.6.1 get_qindex: the segment's index, then the four steps with the frame's deltas.
  int32_t q = p.base_q_idx;
  if (active(Vp9SegmentFeature::AltQ)) q = clamp(s.abs_or_delta_update ? data(Vp9SegmentFeature::AltQ) : q + data(Vp9SegmentFeature::AltQ), 0, v9::MAXQ);
  v.luma_dc = dc_q(p.bit_depth, q + p.delta_q_y_dc);
  v.luma_ac = ac_q(p.bit_depth, q);
  v.chroma_dc = dc_q(p.bit_depth, q + p.delta_q_uv_dc);
  v.chroma_ac = ac_q(p.bit_depth, q + p.delta_q_uv_ac);
  // 8.8.1 the filter level of each reference and mode. The delta multiplier follows the frame's level (libvpx's
  // vp9_loop_filter_frame_init, which the conformance streams are decoded with); with the frame's level 0 there is no loop filter.
  const Vp9LoopFilter& lf = p.loop_filter;
  if (lf.level != 0) {
    int32_t lvl = lf.level;
    if (active(Vp9SegmentFeature::AltLf))
      lvl = clamp(s.abs_or_delta_update ? data(Vp9SegmentFeature::AltLf) : lvl + data(Vp9SegmentFeature::AltLf), 0, v9::MAX_LOOP_FILTER);
    if (!lf.delta_enabled) {
      for (auto& ref : v.filter_level)
        for (uint8_t& m : ref) m = static_cast<uint8_t>(lvl);
    } else {
      const int32_t scale = 1 << (lf.level >> 5);
      const uint8_t intra = static_cast<uint8_t>(clamp(lvl + lf.ref_deltas[0] * scale, 0, v9::MAX_LOOP_FILTER));
      v.filter_level[0][0] = intra;
      v.filter_level[0][1] = intra;   // intra blocks have no mode delta
      for (uint32_t ref = 1; ref < 4; ++ref)
        for (uint32_t mode = 0; mode < 2; ++mode)
          v.filter_level[ref][mode] =
              static_cast<uint8_t>(clamp(lvl + lf.ref_deltas[ref] * scale + lf.mode_deltas[mode] * scale, 0, v9::MAX_LOOP_FILTER));
    }
  }
  v.skip = active(Vp9SegmentFeature::Skip);
  v.reference_enabled = active(Vp9SegmentFeature::RefFrame);
  v.reference = v.reference_enabled ? static_cast<uint8_t>(data(Vp9SegmentFeature::RefFrame)) : 0u;
  *out = v;
  return XeHpgStatus::Ok;
}

uint32_t vp9_picture_dwords(const Vp9PictureParams& p) {
  const uint32_t surfaces = intra_of(p) ? 1u : 1u + kVp9References;
  const uint32_t segments = p.segmentation.enabled ? kVp9Segments : 1u;
  return surfaces * kSurfaceDwords + vcmd::hcp_pipe_buf_addr_state::kDwords + vcmd::hcp_ind_obj_base_addr_state::kDwords +
         segments * kSegmentDwords + vcmd::hcp_vp9_pic_state::kDwords + vcmd::hcp_bsd_object::kDwords;
}

XeHpgStatus encode_vp9_pipe_mode_select(ArrayView<uint32_t> out) {
  namespace pm = vcmd::hcp_pipe_mode_select;
  if (out.size() != pm::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<pm::kDwords> cmd(pm::kHeader);
  cmd.set(pm::kCodecSelect, 0);            // decode
  cmd.set(pm::kCodecStandardSelect, 1);    // VP9
  cmd.set(pm::kPipeWorkingMode, 0);        // legacy (one VDBOX)
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < pm::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_vp9_segment_state(const Vp9PictureParams& p, uint32_t segment, ArrayView<uint32_t> out) {
  namespace ss = vcmd::hcp_vp9_segment_state;
  if (out.size() != ss::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  Vp9SegmentValues v;
  const XeHpgStatus st = vp9_segment_values(p, segment, &v);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  XeHpgPacket<ss::kDwords> cmd(ss::kHeader);
  cmd.set(ss::kSegmentId, segment);
  cmd.flag(ss::kSegmentSkipped, v.skip);
  cmd.set(ss::kSegmentReference, v.reference);
  cmd.flag(ss::kSegmentReferenceEnable, v.reference_enabled);
  const Field levels[4][2] = {{ss::kFilterLevelRef0Mode0, ss::kFilterLevelRef0Mode1}, {ss::kFilterLevelRef1Mode0, ss::kFilterLevelRef1Mode1},
                              {ss::kFilterLevelRef2Mode0, ss::kFilterLevelRef2Mode1}, {ss::kFilterLevelRef3Mode0, ss::kFilterLevelRef3Mode1}};
  for (uint32_t ref = 0; ref < 4; ++ref)
    for (uint32_t mode = 0; mode < 2; ++mode) cmd.set(levels[ref][mode], v.filter_level[ref][mode]);
  cmd.set(ss::kLumaDcQuantScale, v.luma_dc);
  cmd.set(ss::kLumaAcQuantScale, v.luma_ac);
  cmd.set(ss::kChromaDcQuantScale, v.chroma_dc);
  cmd.set(ss::kChromaAcQuantScale, v.chroma_ac);
  // Segment QIndex Delta and Segment LF Level Delta are encoder inputs: zero in decode.
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < ss::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_vp9_pic_state(const Vp9PictureParams& p, ArrayView<const Vp9Reference> refs, const Vp9FramePlan& plan,
                                 ArrayView<uint32_t> out) {
  namespace ps = vcmd::hcp_vp9_pic_state;
  if (out.size() != ps::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgStatus st = vp9_check_picture(p);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = refs_valid(p, refs);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const bool intra = intra_of(p);
  const Vp9Segmentation& s = p.segmentation;
  XeHpgPacket<ps::kDwords> cmd(ps::kHeader);
  cmd.set(ps::kFrameWidth, ((p.width + 7u) & ~7u) - 1u);
  cmd.set(ps::kFrameHeight, ((p.height + 7u) & ~7u) - 1u);
  cmd.set(ps::kFrameType, p.key_frame ? 0u : 1u);
  cmd.flag(ps::kAdaptProbabilities, !p.error_resilient && !p.frame_parallel);
  cmd.flag(ps::kIntraOnly, p.intra_only);
  cmd.flag(ps::kRefreshFrameContextEnable, p.refresh_frame_context);
  cmd.flag(ps::kErrorResilientModeEnable, p.error_resilient);
  cmd.flag(ps::kFrameParallelDecodingModeEnable, p.frame_parallel);
  cmd.set(ps::kFilterLevel, p.loop_filter.level);
  cmd.set(ps::kSharpnessLevel, p.loop_filter.sharpness);
  cmd.flag(ps::kLosslessMode, p.base_q_idx == 0 && p.delta_q_y_dc == 0 && p.delta_q_uv_dc == 0 && p.delta_q_uv_ac == 0);
  bool stream_in = intra || p.error_resilient || plan.size_changed;
  if (s.enabled) {
    cmd.flag(ps::kSegmentationEnable, true);
    cmd.flag(ps::kSegmentationUpdateMap, s.update_map);
    cmd.flag(ps::kSegmentIdStreamOutEnable, s.update_map);
    stream_in = stream_in || !s.update_map || s.temporal_update;
  }
  cmd.flag(ps::kSegmentIdStreamInEnable, stream_in);
  cmd.set(ps::kLog2TileColumn, p.tile_cols_log2);
  cmd.set(ps::kLog2TileRow, p.tile_rows_log2);
  cmd.set(ps::kChromaSamplingFormat, yuv444(p) ? 2u : 0u);
  cmd.set(ps::kBitDepth, p.bit_depth - 8u);   // 0 8-bit, 2 10-bit, 4 12-bit
  cmd.set(ps::kProfileLevel, p.profile);
  cmd.set(ps::kUncompressedHeaderLength, p.uncompressed_header_bytes);
  cmd.set(ps::kFirstPartitionSize, p.compressed_header_bytes);
  cmd.flag(ps::kMotionCompScalingEnable, true);
  if (!intra) {
    cmd.flag(ps::kAllowHiPrecisionMv, p.allow_high_precision_mv);
    cmd.set(ps::kMotionCompensationFilterType, p.interp_filter);
    cmd.flag(ps::kSegmentationTemporalUpdate, s.enabled && s.update_map && s.temporal_update);
    cmd.set(ps::kReferenceFrameSignBias, p.sign_bias);
    cmd.set(ps::kLastFrameType, plan.last_frame_type);
    cmd.flag(ps::kUsePrevInFindMvReferences, plan.use_prev_mvs);
    const Field horizontal[3] = {ps::kHorizontalScaleFactorForLast, ps::kHorizontalScaleFactorForGolden, ps::kHorizontalScaleFactorForAltref};
    const Field vertical[3] = {ps::kVerticalScaleFactorForLast, ps::kVerticalScaleFactorForGolden, ps::kVerticalScaleFactorForAltref};
    const Field widths[3] = {ps::kLastFrameWidth, ps::kGoldenFrameWidth, ps::kAltrefFrameWidth};
    const Field heights[3] = {ps::kLastFrameHeight, ps::kGoldenFrameHeight, ps::kAltrefFrameHeight};
    for (uint32_t i = 0; i < kVp9References; ++i) {
      cmd.set(horizontal[i], (uint32_t{refs[i].width} << kScaleShift) / p.width);
      cmd.set(vertical[i], (uint32_t{refs[i].height} << kScaleShift) / p.height);
      cmd.set(widths[i], refs[i].width - 1u);
      cmd.set(heights[i], refs[i].height - 1u);
    }
  }
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < ps::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

// --- The decoder.

XeHpgStatus XeHpgVp9Decoder::init(const Vp9DecoderBuffers& b) {
  if (prepared_) [[unlikely]] return XeHpgStatus::NotReady;
  if (b.max_width == 0 || b.max_height == 0 || b.max_width > kVideoMaxDimension || b.max_height > kVideoMaxDimension) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((b.max_bit_depth != 8 && b.max_bit_depth != 10 && b.max_bit_depth != 12) || b.mocs > 127) [[unlikely]] return XeHpgStatus::BadArgument;
  if (b.chroma != ChromaFormat::Yuv420 && b.chroma != ChromaFormat::Yuv444) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i)
    if (!buffer_ok(b.probability[i], kVp9ProbabilityBytes) || b.probability_cpu[i].size() != kVp9ProbabilityBytes) [[unlikely]]
      return XeHpgStatus::BadArgument;
  XeHpgStatus st = buffers_fit(b, buffer_params(b.max_width, b.max_height, b.max_bit_depth, b.chroma));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (b.segment_id_cpu.size() != b.segment_id.bytes || b.mv_zero_cpu.size() != b.mv_zero.bytes) [[unlikely]] return XeHpgStatus::BadArgument;
  // The buffers the engine reads and writes must not overlap one another (a context written back over another context, the MVs of
  // one frame over the next's).
  const VideoBuffer* all[] = {&b.probability[0], &b.probability[1], &b.probability[2], &b.probability[3], &b.segment_id, &b.mv[0], &b.mv[1],
                              &b.mv_zero, &b.deblocking_line, &b.deblocking_tile_line, &b.deblocking_tile_column, &b.metadata_line,
                              &b.metadata_tile_line, &b.metadata_tile_column, &b.hvd_line, &b.hvd_tile};
  for (uint32_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i)
    for (uint32_t j = i + 1; j < sizeof(all) / sizeof(all[0]); ++j) {
      const VideoBuffer& x = *all[i];
      const VideoBuffer& y = *all[j];
      if (x.address < y.address + y.bytes && y.address < x.address + x.bytes) [[unlikely]] return XeHpgStatus::BadArgument;
    }
  b_ = b;
  for (const ByteView& context : b_.probability_cpu) write_image(Vp9ProbabilityImage::Inter, context, 0, kVp9ProbabilityBytes);
  b_.segment_id_cpu.fill(0);
  b_.mv_zero_cpu.fill(0);
  for (bool& c : seg_copied_) c = false;
  last_width_ = last_height_ = 0;
  last_frame_type_ = 0;
  mv_current_ = 0;
  prev_mvs_valid_ = false;
  ready_ = true;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVp9Decoder::prepare(const Vp9PictureParams& p, ArrayView<const Vp9Reference> refs, Vp9FramePlan* plan) {
  if (!ready_ || prepared_) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgStatus st = vp9_check_picture(p);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = refs_valid(p, refs);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (p.width > b_.max_width || p.height > b_.max_height) [[unlikely]] return XeHpgStatus::BadArgument;
  st = buffers_fit(b_, buffer_params(p.width, p.height, p.bit_depth, yuv444(p) ? ChromaFormat::Yuv444 : ChromaFormat::Yuv420));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  Vp9FramePlan f;
  f.intra = intra_of(p);
  f.key_frame = p.key_frame;
  f.show_frame = p.show_frame;
  f.width = p.width;
  f.height = p.height;
  // Key, intra-only and error-resilient frames decode with context 0 whatever frame_context_idx says (setup_past_independence).
  f.context = (f.intra || p.error_resilient) ? 0u : p.frame_context_idx;
  f.size_changed = last_width_ != 0 && (p.width != last_width_ || p.height != last_height_);
  f.last_frame_type = last_frame_type_;
  f.use_prev_mvs = !f.intra && p.use_prev_frame_mvs && !p.error_resilient && !f.size_changed;
  f.mv_current = mv_current_;
  f.collocated_zero = f.intra || !prev_mvs_valid_;

  // The context resets of the header (VP9 setup_past_independence and save_probs): every context on a keyframe, in error resilience
  // or with reset_frame_context 3 in an intra-only frame; only the one named with reset_frame_context 2. Context 0, which an intra frame
  // decodes with, takes the intra image; its inter region gets the defaults back after the frame (complete()).
  const bool reset_all = p.key_frame || p.error_resilient || (p.intra_only && p.reset_frame_context == 3);
  const bool reset_one = !reset_all && p.intra_only && p.reset_frame_context == 2;
  const Vp9ProbabilityImage own = f.intra ? Vp9ProbabilityImage::Intra : Vp9ProbabilityImage::Inter;
  if (reset_all) {
    write_image(own, b_.probability_cpu[0], 0, kVp9ProbabilityBytes);
    for (uint32_t i = 1; i < kVp9FrameContexts; ++i) write_image(Vp9ProbabilityImage::Inter, b_.probability_cpu[i], 0, kVp9ProbabilityBytes);
    for (bool& c : seg_copied_) c = false;
    f.reset_inter = f.intra;
  } else if (reset_one && p.frame_context_idx == 0) {
    write_image(Vp9ProbabilityImage::Intra, b_.probability_cpu[0], 0, kVp9ProbabilityBytes);
    seg_copied_[0] = false;
    f.reset_inter = true;
  } else if (p.intra_only) {
    // An intra-only frame keeps context 0 but borrows its inter region for the keyframe tables: saved here, restored after the frame.
    if (reset_one) {
      write_image(Vp9ProbabilityImage::Inter, b_.probability_cpu[p.frame_context_idx], 0, kVp9ProbabilityBytes);
      seg_copied_[p.frame_context_idx] = false;
    }
    const ByteView region = b_.probability_cpu[0].subview(kVp9ProbabilityInterOffset, kVp9ProbabilityInterBytes);
    for (uint32_t i = 0; i < kVp9ProbabilityInterBytes; ++i) saved_inter_[i] = region[i];
    write_image(Vp9ProbabilityImage::Intra, b_.probability_cpu[0], kVp9ProbabilityInterOffset,
                kVp9ProbabilityInterOffset + kVp9ProbabilityInterBytes);
    f.restore_inter = true;
  }
  // The segmentation probabilities live in the context: the header's with a new map (no other context's are current then), the
  // defaults the first time a context is used with segmentation.
  const Vp9Segmentation& s = p.segmentation;
  if (s.enabled) {
    if (s.update_map) {
      for (bool& c : seg_copied_) c = false;
      write_segment_probs(b_.probability_cpu[f.context], s.tree_probs, s.pred_probs);
    } else if (!seg_copied_[f.context]) {
      constexpr uint8_t kTree[7] = {255, 255, 255, 255, 255, 255, 255};
      constexpr uint8_t kPred[3] = {255, 255, 255};
      write_segment_probs(b_.probability_cpu[f.context], kTree, kPred);
    }
    seg_copied_[f.context] = true;
  }
  // The segment map starts from zero where the previous one does not apply.
  if (f.intra || p.error_resilient || f.size_changed) b_.segment_id_cpu.fill(0);

  pending_ = f;
  prepared_ = true;
  *plan = f;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVp9Decoder::emit(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const Vp9PictureParams& p,
                                  ArrayView<const Vp9Reference> refs, const Vp9DecodeTarget& t, const Vp9FramePlan& plan) {
  if (!prepared_ || !plans_equal(plan, pending_)) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgStatus st = vp9_check_picture(p);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = refs_valid(p, refs);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (intra_of(p) != plan.intra || p.width != plan.width || p.height != plan.height || p.key_frame != plan.key_frame) [[unlikely]]
    return XeHpgStatus::BadArgument;   // not the prepared picture
  if (!surface_ok(p, t.output, p.width, p.height)) [[unlikely]] return XeHpgStatus::BadArgument;
  // The references share one attributes dword (one tiling) and none is the destination.
  for (const Vp9Reference& r : refs)
    if (r.surface.address == t.output.address || r.surface.tiled != refs[0].surface.tiled) [[unlikely]] return XeHpgStatus::BadArgument;
  // The frame: any byte alignment; the command takes its 4 KiB page and an upper bound rounded up to 4 KiB, HCP_BSD_OBJECT the
  // compressed header and the tiles.
  const uint64_t headers = uint64_t{p.uncompressed_header_bytes} + p.compressed_header_bytes;
  if (t.bitstream.address == 0 || t.bitstream.address >= kAddressLimit || t.bitstream.bytes <= headers ||
      t.bitstream.bytes > kAddressLimit - t.bitstream.address || align_up(t.bitstream.address + t.bitstream.bytes, kPage) > kAddressLimit) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((t.bitstream.address & (kPage - 1)) + t.bitstream.bytes > kBsdOffsetLimit) [[unlikely]] return XeHpgStatus::BadArgument;

  uint32_t mode[vcmd::hcp_pipe_mode_select::kDwords];
  st = encode_vp9_pipe_mode_select(ArrayView<uint32_t>(mode, vcmd::hcp_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // 3. HCP_SURFACE_STATE: the decoded picture, then in an inter frame the last, golden and altref pictures.
  namespace sf = vcmd::hcp_surface_state;
  const uint32_t surface_count = plan.intra ? 1u : 1u + kVp9References;
  uint32_t surfaces[(1 + kVp9References) * kSurfaceDwords] = {};
  const uint32_t format = format_of(p);
  for (uint32_t i = 0; i < surface_count; ++i) {
    const Vp9Surface& s = i == 0 ? t.output : refs[i - 1].surface;
    ArrayView<uint32_t> cmd = ArrayView<uint32_t>(surfaces, sizeof(surfaces) / sizeof(surfaces[0])).subview(i * kSurfaceDwords, kSurfaceDwords);
    cmd[0] = sf::kHeader;
    XeHpgFields f(cmd);
    f.set(sf::kSurfacePitch, s.pitch - 1u);
    f.set(sf::kSurfaceId, i == 0 ? kSurfaceIdDecoded : kSurfaceIdLast + (i - 1u));
    f.set(sf::kYOffsetForUCb, s.uv_row);
    f.set(sf::kSurfaceFormat, format);
    f.set(sf::kDefaultAlphaValue, p.bit_depth == 12 ? 0xfff0u : 0xffffu);
    if (!f.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  }

  // 4. HCP_PIPE_BUF_ADDR_STATE.
  namespace pb = vcmd::hcp_pipe_buf_addr_state;
  XeHpgPacket<pb::kDwords> buffers(pb::kHeader);
  XeHpgFields& bf = buffers.fields();
  auto put = [&](Field address, uint16_t attributes, uint64_t value, bool tiled) {
    bf.set(address, value);
    set_attributes(bf, attributes, b_.mocs, tiled);
  };
  put(pb::kDecodedPictureAddress, pb::kDecodedPictureAddressAttributesDword, t.output.address, t.output.tiled);
  put(pb::kDeblockingFilterLineBufferAddress, pb::kDeblockingFilterLineBufferAddressAttributesDword, b_.deblocking_line.address, false);
  put(pb::kDeblockingFilterTileLineBufferAddress, pb::kDeblockingFilterTileLineBufferAddressAttributesDword, b_.deblocking_tile_line.address,
      false);
  put(pb::kDeblockingFilterTileColumnBufferAddress, pb::kDeblockingFilterTileColumnBufferAddressAttributesDword,
      b_.deblocking_tile_column.address, false);
  put(pb::kMetadataLineBufferAddress, pb::kMetadataLineBufferAddressAttributesDword, b_.metadata_line.address, false);
  put(pb::kMetadataTileLineBufferAddress, pb::kMetadataTileLineBufferAddressAttributesDword, b_.metadata_tile_line.address, false);
  put(pb::kMetadataTileColumnBufferAddress, pb::kMetadataTileColumnBufferAddressAttributesDword, b_.metadata_tile_column.address, false);
  put(pb::kCurrentMvTemporalBufferAddress, pb::kCurrentMvTemporalBufferAddressAttributesDword, b_.mv[plan.mv_current].address, false);
  if (!plan.intra) {
    for (uint32_t i = 0; i < kVp9References; ++i) {
      const uint32_t bit = pb::element0::kStartBit + i * pb::element0::kElementBits;
      bf.set(Field{static_cast<uint16_t>(bit / 32), 0, 64, FieldKind::InPlace}, refs[i].surface.address);
    }
    set_attributes(bf, pb::kReferencePictureAddressAttributesDword, b_.mocs, refs[0].surface.tiled);
  }
  const uint64_t collocated = plan.collocated_zero ? b_.mv_zero.address : b_.mv[plan.mv_current ^ 1u].address;
  bf.set(Field{static_cast<uint16_t>(pb::element1::kStartBit / 32), 0, 64, FieldKind::InPlace}, collocated);
  set_attributes(bf, pb::kCollocatedMvTemporalBufferAddressAttributesDword, b_.mocs, false);
  put(pb::kVp9ProbabilityBufferAddress, pb::kVp9ProbabilityBufferAddressAttributesDword, b_.probability[plan.context].address, false);
  put(pb::kVp9SegmentIdBufferAddress, pb::kVp9SegmentIdBufferAddressAttributesDword, b_.segment_id.address, false);
  put(pb::kVp9HvdLineRowStoreBufferAddress, pb::kVp9HvdLineRowStoreBufferAddressAttributesDword, b_.hvd_line.address, false);
  put(pb::kVp9HvdTileRowStoreBufferAddress, pb::kVp9HvdTileRowStoreBufferAddressAttributesDword, b_.hvd_tile.address, false);

  // HCP_IND_OBJ_BASE_ADDR_STATE: the frame's page and the upper bound on 4 KiB.
  namespace io = vcmd::hcp_ind_obj_base_addr_state;
  XeHpgPacket<io::kDwords> indirect(io::kHeader);
  indirect.set(io::kHcpIndirectBitstreamObjectBaseAddress, t.bitstream.address & ~(kPage - 1));
  set_attributes(indirect.fields(), io::kHcpIndirectBitstreamObjectAddressAttributesDword, b_.mocs, false);
  indirect.set(io::kHcpIndirectBitstreamObjectAccessUpperBound, align_up(t.bitstream.address + t.bitstream.bytes, kPage));

  // 5. HCP_VP9_SEGMENT_STATE per segment, 6. HCP_VP9_PIC_STATE, 8. HCP_BSD_OBJECT.
  const uint32_t segment_count = p.segmentation.enabled ? kVp9Segments : 1u;
  uint32_t segments[kVp9Segments * kSegmentDwords] = {};
  const ArrayView<uint32_t> segment_view(segments, kVp9Segments * kSegmentDwords);
  for (uint32_t i = 0; i < segment_count; ++i) {
    st = encode_vp9_segment_state(p, i, segment_view.subview(i * kSegmentDwords, kSegmentDwords));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  uint32_t pic[vcmd::hcp_vp9_pic_state::kDwords];
  st = encode_vp9_pic_state(p, refs, plan, ArrayView<uint32_t>(pic, vcmd::hcp_vp9_pic_state::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  namespace bsd = vcmd::hcp_bsd_object;
  XeHpgPacket<bsd::kDwords> object(bsd::kHeader);
  object.set(bsd::kIndirectBsdDataLength, t.bitstream.bytes - p.uncompressed_header_bytes);
  object.set(bsd::kIndirectBsdDataStartAddress, (t.bitstream.address & (kPage - 1)) + p.uncompressed_header_bytes);
  if (!buffers.ok() || !indirect.ok() || !object.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!w.room(uint64_t{video_pipe_mode_dwords(VideoCodec::Vp9)} + vp9_picture_dwords(p))) [[unlikely]] return XeHpgStatus::NoSpace;

  st = frame.pipe_mode_select(ArrayView<const uint32_t>(mode, vcmd::hcp_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const ArrayView<const uint32_t> parts[] = {
      ArrayView<const uint32_t>(surfaces, surface_count * kSurfaceDwords), buffers.view(), indirect.view(),
      ArrayView<const uint32_t>(segments, segment_count * kSegmentDwords), ArrayView<const uint32_t>(pic, vcmd::hcp_vp9_pic_state::kDwords),
      object.view()};
  for (const ArrayView<const uint32_t>& part : parts) {
    st = frame.command(part);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;   // (cannot happen: the room was checked)
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVp9Decoder::complete(const Vp9FramePlan& plan) {
  if (!prepared_) [[unlikely]] return XeHpgStatus::NotReady;
  if (!plans_equal(plan, pending_)) [[unlikely]] return XeHpgStatus::BadArgument;
  const ByteView context0 = b_.probability_cpu[0];
  if (plan.restore_inter) {
    const ByteView region = context0.subview(kVp9ProbabilityInterOffset, kVp9ProbabilityInterBytes);
    for (uint32_t i = 0; i < kVp9ProbabilityInterBytes; ++i) region[i] = saved_inter_[i];
  }
  if (plan.reset_inter)
    write_image(Vp9ProbabilityImage::Inter, context0, kVp9ProbabilityInterOffset, kVp9ProbabilityInterOffset + kVp9ProbabilityInterBytes);
  last_width_ = plan.width;
  last_height_ = plan.height;
  last_frame_type_ = plan.key_frame ? 0u : 1u;
  if (plan.intra) {
    prev_mvs_valid_ = false;   // the next frame's collocated MVs are the zero buffer
  } else {
    prev_mvs_valid_ = true;    // this frame's MVs are the next one's collocated MVs; the other buffer takes the next frame's
    mv_current_ = static_cast<uint8_t>(plan.mv_current ^ 1u);
  }
  prepared_ = false;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
