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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAv1.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

namespace {

namespace mat = st::memoryaddressattributes;
namespace vt = video_tables;
namespace pb = vcmd::avp_pipe_buf_addr_state;
namespace ps = vcmd::avp_pic_state;
namespace ip = vcmd::avp_inter_pred_state;
namespace sg = vcmd::avp_segment_state;
namespace lf = vcmd::avp_inloop_filter_state;
namespace tc = vcmd::avp_tile_coding;
namespace sf = vcmd::avp_surface_state;

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kTrModeTileF = 3;              // MEMORYADDRESSATTRIBUTES Tiled Resource Mode TRMODE_TILEF (Tile4)
constexpr uint32_t kFormat420 = 4, kFormatP010 = 13;   // AVP_SURFACE_STATE Surface Format: PLANAR_420_8, P010
constexpr uint32_t kSurfaceIdDestination = 0, kSurfaceIdIntra = 6, kSurfaceIdIntraBc = 14;
constexpr uint32_t kScaleShift = 14;              // REF_SCALE_SHIFT: the reference scale factors
constexpr uint32_t kSuperresBits = 14;            // RS_SCALE_SUBPEL_BITS
constexpr uint32_t kSuperresExtra = 1u << (kSuperresBits - 6 - 1);   // RS_SCALE_EXTRA_OFF (RS_SUBPEL_BITS 6)
constexpr uint32_t kSuperresMask = (1u << kSuperresBits) - 1;
constexpr uint32_t kSuperresNumerator = 8;        // SUPERRES_NUM
constexpr uint32_t kQmLevelNone = 15;             // NUM_QM_LEVELS - 1: no quantizer matrix
constexpr uint32_t kMaxTileWidth = 4096;          // MAX_TILE_WIDTH
constexpr uint8_t kAllSlots = 0xff;
constexpr uint32_t kLast = 1, kLast2 = 2, kGolden = 4, kBwdref = 5, kAltref2 = 6, kAltref = 7;
constexpr uint32_t kMfmvStackSize = 3;            // MFMV_STACK_SIZE
// Segmentation_Feature_Max of 5.9.14 (and whether the feature is signed).
constexpr int16_t kFeatureMax[kAv1SegmentFeatures] = {255, 63, 63, 63, 63, 7, 0, 0};
constexpr bool kFeatureSigned[kAv1SegmentFeatures] = {true, true, true, true, true, false, false, false};

constexpr uint32_t kSurfaceDwords = sf::kDwords;
constexpr uint32_t kSegmentDwords = sg::kDwords;
constexpr uint32_t kPipeModeDwords = vcmd::avp_pipe_mode_select::kDwords;

static_assert(sf::kDwords == 5 && pb::kDwords == 212 && vcmd::avp_ind_obj_base_addr_state::kDwords == 9 && ps::kDwords == 76 &&
              ip::kDwords == 15 && sg::kDwords == 4 && lf::kDwords == 15 && tc::kDwords == 7 && vcmd::avp_bsd_object::kDwords == 3 &&
              kPipeModeDwords == 7, "AVP command lengths");
// The arrays of AVP_PIC_STATE and AVP_PIPE_BUF_ADDR_STATE this file indexes, and the per-reference fields it writes by position.
static_assert(ps::element0::kStartBit == 9 * 32 && ps::element0::kCount == 42 && ps::element1::kStartBit == 47 * 32, "warp, order hints");
static_assert(ps::kIntraFrameWidthInPixelMinus1.dword == 31 && ps::kAltrefFrameWidthInPixelMinus1.dword == 38 &&
              ps::kVerticalScaleFactorForIntra.dword == 39 && ps::kHorizontalScaleFactorForAltref.dword == 46 &&
              ps::kHorizontalScaleFactorForIntra.lo == 16 && ps::kAltrefFrameHeightInPixelMinus1.lo == 16, "reference sizes");
static_assert(ps::kGlobalMotionType1.lo == 3 && ps::kGlobalMotionType7.lo == 21, "global motion types: 3 bits apart from bit 3");
static_assert(ps::kReferenceFrameIdx1.lo == 4 && ps::kReferenceFrameIdx7.lo == 28, "reference frame indices: 4 bits apart");
static_assert(pb::element0::kStartBit == 32 && pb::element1::kStartBit == 39 * 32 && pb::element0::kCount == 8, "references, MVs");
static_assert(ip::element0::kStartBit == 32 && ip::element6::kStartBit == 32 + 6 * 64 && ip::element0::kCount == 7, "saved order hints");
static_assert(lf::kCdefYStrength4.dword == 6 && lf::kCdefUvStrength4.dword == 8, "CDEF strengths: four per dword");

// The internal buffers of 6.1 and their AVP_PIPE_BUF_ADDR_STATE fields (the table's index order; the field order differs for the
// deblocker tile-line U and V buffers).
struct InternalField {
  uint8_t buffer;
  Field address;
  uint16_t attributes;
};
constexpr InternalField kInternal[] = {
    {2, pb::kBitstreamLineRowstoreBufferAddress, pb::kBitstreamLineRowstoreBufferAddressAttributesDword},
    {3, pb::kBitstreamTileLineRowstoreBufferAddress, pb::kBitstreamTileLineRowstoreBufferAddressAttributesDword},
    {4, pb::kIntraPredictionLineRowstoreBufferAddress, pb::kIntraPredictionLineRowstoreBufferAddressAttributesDword},
    {5, pb::kIntraPredictionTileLineRowstoreBufferAddress, pb::kIntraPredictionTileLineRowstoreBufferAddressAttributesDword},
    {6, pb::kSpatialMotionVectorLineBufferAddress, pb::kSpatialMotionVectorLineBufferAddressAttributesDword},
    {7, pb::kSpatialMotionVectorTileLineBufferAddress, pb::kSpatialMotionVectorTileLineBufferAddressAttributesDword},
    {8, pb::kLoopRestorationMetaTileColumnBufferAddress, pb::kLoopRestorationMetaTileColumnBufferAddressAttributesDword},
    {9, pb::kLoopRestorationFilterTileLineYBufferAddress, pb::kLoopRestorationFilterTileLineYBufferAddressAttributesDword},
    {10, pb::kLoopRestorationFilterTileLineUBufferAddress, pb::kLoopRestorationFilterTileLineUBufferAddressAttributesDword},
    {11, pb::kLoopRestorationFilterTileLineVBufferAddress, pb::kLoopRestorationFilterTileLineVBufferAddressAttributesDword},
    {12, pb::kDeblockerFilterLineYBufferAddress, pb::kDeblockerFilterLineYBufferAddressAttributesDword},
    {13, pb::kDeblockerFilterLineUBufferAddress, pb::kDeblockerFilterLineUBufferAddressAttributesDword},
    {14, pb::kDeblockerFilterLineVBufferAddress, pb::kDeblockerFilterLineVBufferAddressAttributesDword},
    {15, pb::kDeblockerFilterTileLineYBufferAddress, pb::kDeblockerFilterTileLineYBufferAddressAttributesDword},
    {16, pb::kDeblockerFilterTileLineVBufferAddress, pb::kDeblockerFilterTileLineVBufferAddressAttributesDword},
    {17, pb::kDeblockerFilterTileLineUBufferAddress, pb::kDeblockerFilterTileLineUBufferAddressAttributesDword},
    {18, pb::kDeblockerFilterTileColumnYBufferAddress, pb::kDeblockerFilterTileColumnYBufferAddressAttributesDword},
    {19, pb::kDeblockerFilterTileColumnUBufferAddress, pb::kDeblockerFilterTileColumnUBufferAddressAttributesDword},
    {20, pb::kDeblockerFilterTileColumnVBufferAddress, pb::kDeblockerFilterTileColumnVBufferAddressAttributesDword},
    {21, pb::kCdefFilterLineBufferAddress, pb::kCdefFilterLineBufferAddressAttributesDword},
    {22, pb::kCdefFilterTileLineBufferAddress, pb::kCdefFilterTileLineBufferAddressAttributesDword},
    {23, pb::kCdefFilterTileColumnBufferAddress, pb::kCdefFilterTileColumnBufferAddressAttributesDword},
    {24, pb::kCdefFilterMetaTileLineBufferAddress, pb::kCdefFilterMetaTileLineBufferAddressAttributesDword},
    {25, pb::kCdefFilterMetaTileColumnBufferAddress, pb::kCdefFilterMetaTileColumnBufferAddressAttributesDword},
    {26, pb::kCdefFilterTopLeftCornerBufferAddress, pb::kCdefFilterTopLeftCornerBufferAddressAttributesDword},
    {27, pb::kSuperResTileColumnYBufferAddress, pb::kSuperResTileColumnYBufferAddressAttributesDword},
    {28, pb::kSuperResTileColumnUBufferAddress, pb::kSuperResTileColumnUBufferAddressAttributesDword},
    {29, pb::kSuperResTileColumnVBufferAddress, pb::kSuperResTileColumnVBufferAddressAttributesDword},
    {30, pb::kLoopRestorationFilterTileColumnYBufferAddress, pb::kLoopRestorationFilterTileColumnYBufferAddressAttributesDword},
    {31, pb::kLoopRestorationFilterTileColumnUBufferAddress, pb::kLoopRestorationFilterTileColumnUBufferAddressAttributesDword},
    {32, pb::kLoopRestorationFilterTileColumnVBufferAddress, pb::kLoopRestorationFilterTileColumnVBufferAddressAttributesDword},
    {33, pb::kDecodedFrameStatusErrorBufferAddress, pb::kDecodedFrameStatusErrorBufferAddressAttributesDword},
    {34, pb::kDecodedBlockDataStreamoutBufferAddress, pb::kDecodedBlockDataStreamoutBufferAddressAttributesDword},
};
constexpr uint32_t kInternalFirst = 2, kInternalLast = 34;
static_assert(sizeof(kInternal) / sizeof(kInternal[0]) == kInternalLast - kInternalFirst + 1, "one field per internal buffer");

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
bool address_ok(uint64_t a) { return a != 0 && (a & 63) == 0 && a < kAddressLimit; }
bool buffer_ok(const VideoBuffer& b, uint64_t needed) {
  return address_ok(b.address) && b.bytes >= needed && b.bytes <= kAddressLimit - b.address;
}
bool is_intra(Av1FrameType t) { return t == Av1FrameType::Key || t == Av1FrameType::IntraOnly; }
uint32_t superres_denom(const Av1FrameParams& f) { return f.use_superres ? f.coded_denom + 9u : kSuperresNumerator; }
uint32_t mib_log2(const Av1SequenceParams& s) { return s.use_128x128_superblock ? 5u : 4u; }   // MI units per superblock, log2
uint32_t mi_cols(uint32_t frame_width) { return 2u * ((frame_width + 7u) >> 3); }
uint32_t sb_count(uint32_t mi, uint32_t log2) { return (mi + (1u << log2) - 1u) >> log2; }

uint32_t segment_qindex(const Av1FrameParams& f, uint32_t segment) {
  const Av1Segmentation& s = f.segmentation;
  if (!s.enabled || !s.feature_enabled[segment][0]) return f.quantization.base_q_idx;
  const int32_t q = int32_t{f.quantization.base_q_idx} + s.feature_data[segment][0];
  return static_cast<uint32_t>(q < 0 ? 0 : (q > 255 ? 255 : q));
}
bool segment_lossless(const Av1FrameParams& f, uint32_t segment) {
  const Av1Quantization& q = f.quantization;
  return segment_qindex(f, segment) == 0 && q.delta_q_y_dc == 0 && q.delta_q_u_ac == 0 && q.delta_q_u_dc == 0 && q.delta_q_v_ac == 0 &&
         q.delta_q_v_dc == 0;
}
bool coded_lossless(const Av1FrameParams& f) {
  bool all = true;
  for (uint32_t i = 0; i < kAv1Segments; ++i) all &= segment_lossless(f, i);
  return all;
}

// The warp parameters of one reference as AVP_PIC_STATE takes them (6 values, 16 bits each). False for one that does not fit.
bool warp_params(const Av1FrameParams& f, uint32_t ref, int32_t out[6]) {
  const Av1GlobalMotion type = f.global_motion.type[ref];
  const int32_t* p = f.global_motion.params[ref];
  int64_t w[6];   // 64-bit: any int32 input shifts and negates without overflow
  for (uint32_t i = 0; i < 6; ++i) w[i] = p[i];
  constexpr int64_t kOne = 1 << 16;   // WARPEDMODEL_PREC_BITS
  constexpr int64_t kAlphaDiff = 1;   // WARPEDMODEL_PREC_BITS - GM_ALPHA_PREC_BITS
  if (type >= Av1GlobalMotion::RotZoom) {
    w[2] = (w[2] - kOne) >> kAlphaDiff;
    w[3] >>= kAlphaDiff;
  }
  if (type == Av1GlobalMotion::Affine) {
    w[4] >>= kAlphaDiff;
    w[5] = (w[5] - kOne) >> kAlphaDiff;
  } else {
    w[4] = -w[3];
    w[5] = w[2];
  }
  if (type >= Av1GlobalMotion::Translation) {
    // GM_TRANS_ONLY_PREC_DIFF (13) less one without high-precision MVs, else GM_TRANS_PREC_DIFF (10).
    const int64_t shift = type == Av1GlobalMotion::Translation ? 13 + (f.allow_high_precision_mv ? 0 : 1) : 10;
    w[0] >>= shift;
    w[1] >>= shift;
  }
  for (uint32_t i = 0; i < 6; ++i) {
    // The identity keeps its default values (1 << 16 on the diagonal), which the field takes modulo 2^16.
    if (type != Av1GlobalMotion::Identity && (w[i] < -32768 || w[i] > 32767)) [[unlikely]] return false;
    if (type == Av1GlobalMotion::Identity && (w[i] < INT32_MIN || w[i] > INT32_MAX)) [[unlikely]] return false;
    out[i] = static_cast<int32_t>(w[i]);
  }
  return true;
}

bool surface_ok(const Av1Surface& s, uint32_t width, uint32_t height, uint8_t bit_depth) {
  const uint64_t row = uint64_t{width} * (bit_depth > 8 ? 2u : 1u);
  const uint32_t rows = (height + 7u) & ~7u;
  if (!address_ok(s.address) || s.pitch == 0 || s.pitch > (1u << 16) || s.pitch < row) [[unlikely]] return false;
  if ((s.uv_row & 7u) != 0 || s.uv_row < rows || s.uv_row >= (1u << 15)) [[unlikely]] return false;
  // Both planes inside the address space: the luma rows and half as many chroma rows.
  const uint64_t bytes = uint64_t{s.pitch} * (s.uv_row + rows / 2u);
  return bytes <= kAddressLimit - s.address;
}

void set_attributes(XeHpgFields& f, uint16_t dword, uint8_t mocs, bool tiled) {
  f.set(mat::kMocs.at(dword), mocs);
  if (tiled) f.set(mat::kTiledResourceMode.at(dword), kTrModeTileF);
}

XeHpgStatus check_tiles(const Av1SequenceParams& s, const Av1FrameParams& f) {
  const Av1TileInfo& t = f.tiles;
  if (t.columns == 0 || t.columns > kAv1MaxTileColumns || t.rows == 0 || t.rows > kAv1MaxTileRows) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint32_t log2 = mib_log2(s);
  const uint32_t sb_cols = sb_count(mi_cols(av1_frame_width(f)), log2), sb_rows = sb_count(mi_cols(f.height), log2);
  const uint32_t max_width_sb = kMaxTileWidth >> (log2 + 2);
  if (t.col_start_sb[0] != 0 || t.row_start_sb[0] != 0 || t.col_start_sb[t.columns] != sb_cols || t.row_start_sb[t.rows] != sb_rows)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < t.columns; ++i) {
    const uint32_t w = uint32_t{t.col_start_sb[i + 1]} - t.col_start_sb[i];
    if (t.col_start_sb[i + 1] <= t.col_start_sb[i] || w > max_width_sb) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  for (uint32_t i = 0; i < t.rows; ++i)
    if (t.row_start_sb[i + 1] <= t.row_start_sb[i]) [[unlikely]] return XeHpgStatus::BadArgument;
  if (t.context_update_tile_id >= uint32_t{t.columns} * t.rows) [[unlikely]] return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

XeHpgStatus check_segmentation(const Av1FrameParams& f) {
  const Av1Segmentation& s = f.segmentation;
  const bool no_primary = f.primary_ref_frame == kAv1PrimaryRefNone;
  if (!s.enabled && (s.update_map || s.temporal_update)) [[unlikely]] return XeHpgStatus::BadArgument;
  // 5.9.14: without a primary reference the map is always coded and never predicted.
  if (s.enabled && no_primary && (!s.update_map || s.temporal_update)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.temporal_update && !s.update_map) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < kAv1Segments; ++i) {
    for (uint32_t j = 0; j < kAv1SegmentFeatures; ++j) {
      const int16_t v = s.feature_data[i][j];
      const bool on = s.enabled && s.feature_enabled[i][j];
      if (!s.enabled && s.feature_enabled[i][j]) [[unlikely]] return XeHpgStatus::BadArgument;
      if (!on && v != 0) [[unlikely]] return XeHpgStatus::BadArgument;
      const int16_t lo = kFeatureSigned[j] ? static_cast<int16_t>(-kFeatureMax[j]) : 0;
      if (v < lo || v > kFeatureMax[j]) [[unlikely]] return XeHpgStatus::BadArgument;
    }
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus check_filters(const Av1SequenceParams& s, const Av1FrameParams& f, bool lossless) {
  const Av1LoopFilter& l = f.loop_filter;
  for (uint8_t v : l.level)
    if (v > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  if (l.sharpness > 7 || l.delta_lf_res > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  for (int8_t d : l.ref_deltas)
    if (d < -63 || d > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  for (int8_t d : l.mode_deltas)
    if (d < -63 || d > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  // 5.9.11 and 5.9.18: delta_lf_present only with delta_q_present and without intra BC (delta_lf_multi only with it).
  if (l.delta_lf_present && (!f.quantization.delta_q_present || f.allow_intrabc)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!l.delta_lf_present && (l.delta_lf_multi || l.delta_lf_res != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  // 5.9.11: no loop filter in a coded-lossless frame or with intra BC.
  if ((lossless || f.allow_intrabc) && (l.level[0] != 0 || l.level[1] != 0)) [[unlikely]] return XeHpgStatus::BadArgument;

  const Av1Cdef& c = f.cdef;
  if (c.bits > 3 || c.damping_minus_3 > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < 8; ++i) {
    const bool used = i < (1u << c.bits);
    if (c.y_pri[i] > 15 || c.uv_pri[i] > 15 || c.y_sec[i] > 3 || c.uv_sec[i] > 3) [[unlikely]] return XeHpgStatus::BadArgument;
    if (!used && (c.y_pri[i] | c.uv_pri[i] | c.y_sec[i] | c.uv_sec[i]) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  // 5.9.19: no CDEF in a coded-lossless frame, with intra BC or without enable_cdef (damping 3, one zero strength).
  if ((lossless || f.allow_intrabc || !s.enable_cdef) && (c.bits != 0 || c.damping_minus_3 != 0 || c.y_pri[0] != 0 || c.y_sec[0] != 0 ||
                                                         c.uv_pri[0] != 0 || c.uv_sec[0] != 0)) [[unlikely]]
    return XeHpgStatus::BadArgument;

  const Av1LoopRestoration& r = f.restoration;
  bool any = false, chroma = false;
  for (uint32_t i = 0; i < 3; ++i) {
    if (static_cast<uint8_t>(r.type[i]) > 3) [[unlikely]] return XeHpgStatus::BadArgument;
    any |= r.type[i] != Av1Restoration::None;
    chroma |= i > 0 && r.type[i] != Av1Restoration::None;
  }
  // 5.9.20: none when every block is lossless (coded lossless at the upscaled width), with intra BC or without enable_restoration.
  const bool all_lossless = lossless && av1_frame_width(f) == f.width;
  if (any && (all_lossless || f.allow_intrabc || !s.enable_restoration)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (r.unit_shift > 2 || r.uv_shift > 1) [[unlikely]] return XeHpgStatus::BadArgument;
  if (any && s.use_128x128_superblock && r.unit_shift == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (r.uv_shift != 0 && !chroma) [[unlikely]] return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

XeHpgStatus check_motion(const Av1SequenceParams& s, const Av1FrameParams& f) {
  const bool intra = is_intra(f.frame_type);
  const Av1GlobalMotionParams& g = f.global_motion;
  for (uint32_t r = kLast; r <= kAltref; ++r) {
    if (static_cast<uint8_t>(g.type[r]) > 3) [[unlikely]] return XeHpgStatus::BadArgument;
    if (intra && g.type[r] != Av1GlobalMotion::Identity) [[unlikely]] return XeHpgStatus::BadArgument;
    if (g.type[r] == Av1GlobalMotion::Identity) {
      // 5.9.24: the identity has the default parameters.
      for (uint32_t i = 0; i < 6; ++i)
        if (g.params[r][i] != (i % 3 == 2 ? (1 << 16) : 0)) [[unlikely]] return XeHpgStatus::BadArgument;
    }
    int32_t w[6];
    if (!warp_params(f, r, w)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (intra) {
    // An intra frame has no references: nothing derived from them.
    if (f.use_ref_frame_mvs || f.skip_mode_present || f.reference_select || f.allow_warped_motion) [[unlikely]]
      return XeHpgStatus::BadArgument;
    return XeHpgStatus::Ok;
  }
  if (f.interpolation_filter > 4) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.force_integer_mv && f.allow_high_precision_mv) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint8_t idx : f.ref_frame_idx)
    if (idx >= kAv1Slots) [[unlikely]] return XeHpgStatus::BadArgument;
  // 5.9.2: use_ref_frame_mvs only with order hints and without error resilience.
  if (f.use_ref_frame_mvs && (!s.enable_order_hint || f.error_resilient_mode)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.skip_mode_present) {
    if (!f.reference_select || !s.enable_order_hint || f.skip_mode_frame[0] < kLast || f.skip_mode_frame[1] > kAltref ||
        f.skip_mode_frame[0] >= f.skip_mode_frame[1]) [[unlikely]]
      return XeHpgStatus::BadArgument;
  } else if (f.skip_mode_frame[0] != 0 || f.skip_mode_frame[1] != 0) [[unlikely]] {
    return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

uint32_t surface_count(const Av1FrameParams& f) {
  return 1u + (is_intra(f.frame_type) ? 0u : kAv1Slots) + (f.allow_intrabc ? 1u : 0u);
}
uint32_t segment_count(const Av1FrameParams& f) { return f.segmentation.enabled ? kAv1Segments : 1u; }

}  // namespace

uint32_t av1_frame_width(const Av1FrameParams& f) {
  if (!f.use_superres) return f.width;
  const uint32_t denom = superres_denom(f);
  return (uint32_t{f.width} * kSuperresNumerator + denom / 2u) / denom;
}

uint32_t av1_default_cdf_set(uint8_t q) { return q <= 20 ? 0u : (q <= 60 ? 1u : (q <= 120 ? 2u : 3u)); }

int32_t av1_relative_dist(const Av1SequenceParams& s, uint32_t a, uint32_t b) {
  if (!s.enable_order_hint || s.order_hint_bits == 0) return 0;
  const int32_t diff = static_cast<int32_t>(a) - static_cast<int32_t>(b);
  const int32_t m = 1 << (s.order_hint_bits - 1);
  return (diff & (m - 1)) - (diff & m);
}

XeHpgStatus av1_check_frame(const Av1SequenceParams& s, const Av1FrameParams& f) {
  if (s.seq_profile > 2) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.seq_profile != 0 || s.mono_chrome) [[unlikely]] return XeHpgStatus::Unsupported;   // 4:4:4, 4:2:2, 12-bit, monochrome
  if (s.bit_depth != 8 && s.bit_depth != 10) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.enable_order_hint ? (s.order_hint_bits == 0 || s.order_hint_bits > 8) : s.order_hint_bits != 0) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (f.apply_grain) [[unlikely]] return XeHpgStatus::Unsupported;
  if (f.width == 0 || f.height == 0 || f.width > kVideoMaxDimension || f.height > kVideoMaxDimension) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((f.use_superres && !s.enable_superres) || f.coded_denom > 7 || (!f.use_superres && f.coded_denom != 0)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (static_cast<uint8_t>(f.frame_type) > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.enable_order_hint && f.order_hint >= (1u << s.order_hint_bits)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!s.enable_order_hint && f.order_hint != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool intra = is_intra(f.frame_type);
  // 5.9.2: a shown key frame and a switch frame refresh every slot and are error resilient; an intra-only frame does not refresh all.
  if (f.frame_type == Av1FrameType::Key && f.show_frame && (f.refresh_frame_flags != kAllSlots || !f.error_resilient_mode)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (f.frame_type == Av1FrameType::Switch && (f.refresh_frame_flags != kAllSlots || !f.error_resilient_mode)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (f.frame_type == Av1FrameType::IntraOnly && f.refresh_frame_flags == kAllSlots) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.primary_ref_frame > kAv1PrimaryRefNone || ((intra || f.error_resilient_mode) && f.primary_ref_frame != kAv1PrimaryRefNone))
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  // 5.9.2: intra BC in intra frames with screen content tools and without superres.
  if (f.allow_intrabc && (!intra || !f.allow_screen_content_tools || f.use_superres)) [[unlikely]] return XeHpgStatus::BadArgument;
  const Av1Quantization& q = f.quantization;
  const int8_t deltas[5] = {q.delta_q_y_dc, q.delta_q_u_dc, q.delta_q_u_ac, q.delta_q_v_dc, q.delta_q_v_ac};
  for (int8_t d : deltas)
    if (d < -64 || d > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  if (q.qm_y > 15 || q.qm_u > 15 || q.qm_v > 15 || q.delta_q_res > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((q.delta_q_present && q.base_q_idx == 0) || (!q.delta_q_present && q.delta_q_res != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgStatus st = check_segmentation(f);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const bool lossless = coded_lossless(f);
  // 5.9.21: a coded-lossless frame uses only 4x4 transforms.
  if (f.tx_mode > 2 || (lossless && f.tx_mode != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  st = check_filters(s, f, lossless);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = check_motion(s, f);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  return check_tiles(s, f);
}

uint32_t av1_tile_dwords(const Av1FrameParams& f) {
  return video_pipe_mode_dwords(VideoCodec::Av1) + surface_count(f) * kSurfaceDwords + pb::kDwords +
         vcmd::avp_ind_obj_base_addr_state::kDwords + ps::kDwords + ip::kDwords + segment_count(f) * kSegmentDwords + lf::kDwords +
         tc::kDwords + vcmd::avp_bsd_object::kDwords;
}

uint64_t av1_frame_dwords(const Av1FrameParams& f) {
  return uint64_t{av1_tile_dwords(f)} * (uint64_t{f.tiles.columns} * f.tiles.rows);
}

XeHpgStatus av1_superres_step(const Av1SequenceParams& s, const Av1FrameParams& f, bool chroma, uint32_t column, Av1SuperresStep* out) {
  if (column >= f.tiles.columns || column >= kAv1MaxTileColumns) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = Av1SuperresStep{};
  if (!f.use_superres) return XeHpgStatus::Ok;
  // 7.16: the plane widths before and after upscaling (Round2 by the subsampling), the step and the first position.
  const uint32_t ss = chroma ? 1u : 0u;   // 4:2:0
  const int32_t down = static_cast<int32_t>((av1_frame_width(f) + ss) >> ss);
  const int32_t up = static_cast<int32_t>((uint32_t{f.width} + ss) >> ss);
  const int32_t step = ((down << kSuperresBits) + up / 2) / up;
  const int32_t err = up * step - (down << kSuperresBits);
  int32_t x0 = (-((up - down) << (kSuperresBits - 1)) + up / 2) / up + static_cast<int32_t>(kSuperresExtra) - err / 2;
  x0 = static_cast<int32_t>(static_cast<uint32_t>(x0) & kSuperresMask);
  // Each earlier tile column moves the position by what its upscaled width overshoots (the columns' edges in the downscaled frame,
  // in pixels of the plane: superblocks << MI log2 << (MI_SIZE_LOG2 2 - subsampling)).
  const uint32_t log2 = mib_log2(s);
  const int32_t denom = static_cast<int32_t>(superres_denom(f));
  for (uint32_t c = 0; c < column; ++c) {
    const int32_t dx0 = static_cast<int32_t>(uint32_t{f.tiles.col_start_sb[c]} << log2 << (2u - ss));
    const int32_t dx1 = static_cast<int32_t>(uint32_t{f.tiles.col_start_sb[c + 1]} << log2 << (2u - ss));
    const int32_t ux0 = dx0 * denom / static_cast<int32_t>(kSuperresNumerator);
    const int32_t ux1 = dx1 * denom / static_cast<int32_t>(kSuperresNumerator);
    x0 += (ux1 - ux0) * step - ((dx1 - dx0) << kSuperresBits);
  }
  out->step = static_cast<uint32_t>(step);
  out->x0 = static_cast<uint32_t>(x0);
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_av1_pipe_mode_select(ArrayView<uint32_t> out) {
  namespace pm = vcmd::avp_pipe_mode_select;
  if (out.size() != pm::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<pm::kDwords> cmd(pm::kHeader);
  cmd.set(pm::kCodecSelect, 0);                                    // decode
  cmd.set(pm::kCodecStandardSelect, pm::kCodecStandardSelectDefault);   // AV1
  cmd.set(pm::kMultiEngineMode, 0);                                // single engine
  cmd.set(pm::kPipeWorkingMode, 0);                                // legacy (one pipe)
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < pm::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_av1_segment_state(const Av1FrameParams& f, uint32_t segment, ArrayView<uint32_t> out) {
  if (out.size() != sg::kDwords || segment >= segment_count(f)) [[unlikely]] return XeHpgStatus::BadArgument;
  const Av1Segmentation& s = f.segmentation;
  XeHpgPacket<sg::kDwords> cmd(sg::kHeader);
  uint32_t mask = 0;
  for (uint32_t j = 0; j < kAv1SegmentFeatures; ++j) mask |= (s.enabled && s.feature_enabled[segment][j] ? 1u : 0u) << j;
  const int16_t* d = s.feature_data[segment];
  const bool lossless = segment_lossless(f, segment);
  const bool qm = f.quantization.using_qmatrix && !lossless;
  cmd.set(sg::kSegmentId, segment);
  cmd.set(sg::kSegmentFeatureMask, mask);
  cmd.set_signed(sg::kSegmentDeltaQindex, d[0]);
  // Skip and global MV carry no data (Segmentation_Feature_Bits 0): both references write the data, so always 0; the mask has the bit.
  cmd.set(sg::kSegmentBlockSkipFlag, static_cast<uint32_t>(d[6]));
  cmd.set(sg::kSegmentBlockGlobalMvFlag, static_cast<uint32_t>(d[7]));
  cmd.flag(sg::kSegmentLosslessFlag, lossless);
  cmd.set(sg::kSegmentLumaYQmLevel, qm ? f.quantization.qm_y : kQmLevelNone);
  cmd.set(sg::kSegmentChromaUQmLevel, qm ? f.quantization.qm_u : kQmLevelNone);
  cmd.set(sg::kSegmentChromaVQmLevel, qm ? f.quantization.qm_v : kQmLevelNone);
  // The loop filter deltas in 7-bit two's complement.
  cmd.set(sg::kSegmentDeltaLoopFilterLevelLumaVertical, static_cast<uint32_t>(d[1]) & 0x7fu);
  cmd.set(sg::kSegmentDeltaLoopFilterLevelLumaHorizontal, static_cast<uint32_t>(d[2]) & 0x7fu);
  cmd.set(sg::kSegmentDeltaLoopFilterLevelChromaU, static_cast<uint32_t>(d[3]) & 0x7fu);
  cmd.set(sg::kSegmentDeltaLoopFilterLevelChromaV, static_cast<uint32_t>(d[4]) & 0x7fu);
  cmd.set(sg::kSegmentReferenceFrame, static_cast<uint32_t>(d[5]));
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < sg::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_av1_inloop_filter_state(const Av1SequenceParams& s, const Av1FrameParams& f, uint32_t column, ArrayView<uint32_t> out) {
  if (out.size() != lf::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  Av1SuperresStep luma, chroma;
  if (av1_superres_step(s, f, false, column, &luma) != XeHpgStatus::Ok || av1_superres_step(s, f, true, column, &chroma) != XeHpgStatus::Ok)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  const Av1LoopFilter& l = f.loop_filter;
  XeHpgPacket<lf::kDwords> cmd(lf::kHeader);
  cmd.set(lf::kLumaYDeblockerFilterLevelVertical, l.level[0]);
  cmd.set(lf::kLumaYDeblockerFilterLevelHorizontal, l.level[1]);
  cmd.set(lf::kChromaUDeblockerFilterLevel, l.level[2]);
  cmd.set(lf::kChromaVDeblockerFilterLevel, l.level[3]);
  cmd.set(lf::kDeblockerFilterSharpnessLevel, l.sharpness);
  cmd.flag(lf::kDeblockerFilterModeRefDeltaEnableFlag, l.delta_enabled);
  cmd.set(lf::kDeblockerDeltaLfResolution, l.delta_lf_res);
  cmd.flag(lf::kDeblockerFilterDeltaLfMultiFlag, l.delta_lf_multi);
  cmd.flag(lf::kDeblockerFilterDeltaLfPresentFlag, l.delta_lf_present);
  const Field ref_deltas[kAv1Slots] = {lf::kDeblockerFilterRefDeltas0, lf::kDeblockerFilterRefDeltas1, lf::kDeblockerFilterRefDeltas2,
                                       lf::kDeblockerFilterRefDeltas3, lf::kDeblockerFilterRefDeltas4, lf::kDeblockerFilterRefDeltas5,
                                       lf::kDeblockerFilterRefDeltas6, lf::kDeblockerFilterRefDeltas7};
  for (uint32_t i = 0; i < kAv1Slots; ++i) cmd.set_signed(ref_deltas[i], l.ref_deltas[i]);
  cmd.set_signed(lf::kDeblockerFilterModeDeltas0, l.mode_deltas[0]);
  cmd.set_signed(lf::kDeblockerFilterModeDeltas1, l.mode_deltas[1]);
  // CDEF strengths: (primary << 2) + the coded secondary, four 6-bit values per dword from bit 0 (Y in dwords 5 and 6, UV in 7 and 8).
  const Av1Cdef& c = f.cdef;
  for (uint32_t i = 0; i < 8; ++i) {
    const uint8_t lo = static_cast<uint8_t>((i % 4) * 6);
    cmd.set(Field{static_cast<uint16_t>(5 + i / 4), lo, 6, FieldKind::Value}, (uint32_t{c.y_pri[i]} << 2) + c.y_sec[i]);
    cmd.set(Field{static_cast<uint16_t>(7 + i / 4), lo, 6, FieldKind::Value}, (uint32_t{c.uv_pri[i]} << 2) + c.uv_sec[i]);
  }
  cmd.set(lf::kCdefBits, c.bits);
  cmd.set(lf::kCdefFilterDmpaingFactorMinus3, c.damping_minus_3);
  cmd.set(lf::kSuperResUpscaledFrameWidthMinus1, f.width - 1u);
  cmd.set(lf::kSuperResDenom, superres_denom(f));
  const Av1LoopRestoration& r = f.restoration;
  const bool any = r.type[0] != Av1Restoration::None || r.type[1] != Av1Restoration::None || r.type[2] != Av1Restoration::None;
  const bool chroma_lr = r.type[1] != Av1Restoration::None || r.type[2] != Av1Restoration::None;
  cmd.set(lf::kFrameLoopRestorationFilterLumaY, static_cast<uint32_t>(r.type[0]));
  cmd.set(lf::kFrameLoopRestorationFilterChromaU, static_cast<uint32_t>(r.type[1]));
  cmd.set(lf::kFrameLoopRestorationFilterChromaV, static_cast<uint32_t>(r.type[2]));
  // The luma unit size as log2(size) - 5 (64, 128, 256: 1 to 3); the chroma units are the same size unless lr_uv_shift halves them.
  cmd.set(lf::kLoopRestorationUnitSizeLumaY, any ? r.unit_shift + 1u : 0u);
  cmd.flag(lf::kUseSameLoopRestorationUnitSizeChromasUvFlag, chroma_lr && r.uv_shift == 0);
  cmd.set(lf::kLumaPlaneXStepQn, luma.step);
  cmd.set(lf::kLumaPlaneX0Qn, luma.x0);
  cmd.set(lf::kChromaPlaneXStepQn, chroma.step);
  cmd.set(lf::kChromaPlaneX0Qn, chroma.x0);
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < lf::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_av1_tile_coding(const Av1FrameParams& f, ArrayView<const Av1Tile> tiles, uint32_t tile, ArrayView<uint32_t> out) {
  const Av1TileInfo& t = f.tiles;
  const uint32_t count = uint32_t{t.columns} * t.rows;
  if (out.size() != tc::kDwords || t.columns == 0 || t.columns > kAv1MaxTileColumns || t.rows > kAv1MaxTileRows || tiles.size() != count ||
      tile >= count) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // Tile groups: the first tile is in group 0, and each group is the previous one or the next.
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t prev = i == 0 ? 0u : tiles[i - 1].group;
    if (tiles[i].group != prev && tiles[i].group != prev + 1u) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  uint32_t first = tile;
  while (first > 0 && tiles[first - 1].group == tiles[tile].group) --first;
  const bool group_end = tile + 1 == count || tiles[tile + 1].group != tiles[tile].group;
  const uint32_t col = tile % t.columns, row = tile / t.columns;
  XeHpgPacket<tc::kDwords> cmd(tc::kHeader);
  cmd.set(tc::kFrameTileId, tile);
  cmd.set(tc::kTgTileNum, tile - first);
  cmd.set(tc::kTileGroupId, tiles[tile].group);
  cmd.set(tc::kTileColumnPositionInSbUnit, t.col_start_sb[col]);
  cmd.set(tc::kTileRowPositionInSbUnit, t.row_start_sb[row]);
  cmd.set(tc::kTileWidthInSbMinus1, uint32_t{t.col_start_sb[col + 1]} - t.col_start_sb[col] - 1u);
  cmd.set(tc::kTileHeightInSbMinus1, uint32_t{t.row_start_sb[row + 1]} - t.row_start_sb[row] - 1u);
  cmd.flag(tc::kIsLastTileOfColumnFlag, row + 1 == t.rows);
  cmd.flag(tc::kIsLastTileOfRowFlag, col + 1 == t.columns);
  cmd.flag(tc::kIsStartTileOfTileGroupFlag, first == tile);
  cmd.flag(tc::kIsEndTileOfTileGroupFlag, group_end);
  cmd.flag(tc::kIsLastTileOfFrameFlag, tile + 1 == count);
  cmd.flag(tc::kDisableCdfUpdateFlag, f.disable_cdf_update);
  cmd.flag(tc::kDisableFrameContextUpdateFlag, f.disable_frame_end_update_cdf || tile != t.context_update_tile_id);
  cmd.set(tc::kNumberOfActiveBePipes, 1);
  cmd.set(tc::kNumOfTileColumnsInFrameMinus1, t.columns - 1u);
  cmd.set(tc::kNumOfTileRowsInFrameMinus1, t.rows - 1u);
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < tc::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAv1Decoder::init(const Av1DecoderBuffers& b) {
  if (b.max_width == 0 || b.max_height == 0 || b.max_width > kVideoMaxDimension || b.max_height > kVideoMaxDimension || b.mocs > 127)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint32_t sb = b.sb128 ? 128u : 64u;
  const uint32_t f = (b.max_width + sb - 1) / sb, h = (b.max_height + sb - 1) / sb;
  const uint32_t widest = (kMaxTileWidth / sb) < f ? (kMaxTileWidth / sb) : f;
  if (b.max_tile_columns == 0 || b.max_tile_columns > kAv1MaxTileColumns || b.max_tile_columns > f || b.max_tiles < b.max_tile_columns ||
      b.max_tiles > uint64_t{b.max_tile_columns} * (h < kAv1MaxTileRows ? h : kAv1MaxTileRows)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  Av1BufferParams p;
  p.width = b.max_width;
  p.height = b.max_height;
  p.sb128 = b.sb128;
  p.bit_depth = b.max_bit_depth;
  p.tile_width_sb = widest;
  p.tile_columns = b.max_tile_columns;
  p.tiles = b.max_tiles;
  for (uint32_t i = kInternalFirst; i <= kInternalLast; ++i) {
    uint64_t bytes = 0;
    if (av1_buffer_size(i, p, &bytes) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::BadArgument;
    if (!buffer_ok(b.internal[i], bytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  for (const VideoBuffer& c : b.default_cdf)
    if (!buffer_ok(c, kAv1CdfBytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  b_ = b;
  for (Av1Slot& s : slots_) s = Av1Slot{};
  ready_ = true;
  pending_ = false;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAv1Decoder::emit(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const Av1SequenceParams& s, const Av1FrameParams& f,
                                  const Av1DecodeTarget& t, ArrayView<const Av1Tile> tiles, Av1FramePlan* out) {
  if (!ready_ || pending_) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgStatus st = av1_check_frame(s, f);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  // The frame against the decoder's buffers.
  if (f.width > b_.max_width || f.height > b_.max_height || s.use_128x128_superblock != b_.sb128 || s.bit_depth > b_.max_bit_depth ||
      f.tiles.columns > b_.max_tile_columns || uint32_t{f.tiles.columns} * f.tiles.rows > b_.max_tiles) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint32_t tile_count = uint32_t{f.tiles.columns} * f.tiles.rows;
  if (tiles.size() != tile_count) [[unlikely]] return XeHpgStatus::BadArgument;

  const bool intra = is_intra(f.frame_type);
  const uint32_t frame_width = av1_frame_width(f);
  const uint32_t cur_mi_cols = mi_cols(frame_width), cur_mi_rows = mi_cols(f.height);
  // The references: valid slots of this sequence's format whose sizes AV1 allows (7.9 / 5.9.7: 2 * FrameWidth >= RefUpscaledWidth,
  // FrameWidth <= 16 * RefUpscaledWidth, the same for the heights), and one tiling for the attributes dword they share with the
  // destination.
  const Av1Slot* refs[kAv1Slots] = {};
  if (!intra) {
    for (uint32_t i = 0; i < kAv1References; ++i) {
      const Av1Slot& r = slots_[f.ref_frame_idx[i]];
      if (!r.valid || r.bit_depth != s.bit_depth || r.surface.tiled != t.output.tiled) [[unlikely]] return XeHpgStatus::BadArgument;
      if (2u * frame_width < r.upscaled_width || 2u * f.height < r.height || frame_width > 16u * r.upscaled_width ||
          f.height > 16u * r.height) [[unlikely]]
        return XeHpgStatus::BadArgument;
      refs[kLast + i] = &r;
    }
  }
  const Av1Slot* primary = f.primary_ref_frame == kAv1PrimaryRefNone ? nullptr : refs[kLast + f.primary_ref_frame];

  // The target's buffers.
  Av1BufferParams bp;
  bp.width = f.width;
  bp.height = f.height;
  bp.sb128 = s.use_128x128_superblock;
  bp.bit_depth = s.bit_depth;
  bp.tile_width_sb = 1;
  uint64_t seg_bytes = 0, mv_bytes = 0;
  if (av1_buffer_size(0, bp, &seg_bytes) != XeHpgStatus::Ok || av1_buffer_size(1, bp, &mv_bytes) != XeHpgStatus::Ok) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (!surface_ok(t.output, f.width, f.height, s.bit_depth) || !buffer_ok(t.mv, mv_bytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool update_cdf = !f.disable_frame_end_update_cdf;
  if (update_cdf && !buffer_ok(t.cdf, kAv1CdfBytes)) [[unlikely]] return XeHpgStatus::BadArgument;

  Av1FramePlan plan;
  plan.sequence = sequence_ + 1u;
  plan.refresh_frame_flags = f.refresh_frame_flags;
  plan.coded_lossless = coded_lossless(f);
  // CDFs: the defaults for base_q_idx without a primary reference, else what the primary reference's slot saved.
  plan.cdf_init = primary == nullptr ? b_.default_cdf[av1_default_cdf_set(f.quantization.base_q_idx)].address : primary->cdf;
  if (update_cdf && t.cdf.address == plan.cdf_init) [[unlikely]] return XeHpgStatus::BadArgument;
  // Segment IDs (5.9.14, 7.20 load_previous_segment_ids): read when the map is predicted or kept, from the primary reference's map
  // if it has one of this frame's size, else all zero; written when the map is coded.
  const Av1Segmentation& seg = f.segmentation;
  if (seg.enabled && (seg.temporal_update || !seg.update_map)) {
    const bool have = primary != nullptr && primary->segment_map != 0 && primary->mi_cols == cur_mi_cols && primary->mi_rows == cur_mi_rows;
    plan.segment_stream_in = have;
    plan.segment_map_zero = !have;
    plan.segment_read = have ? primary->segment_map : 0;
  }
  plan.segment_stream_out = seg.enabled && seg.update_map;
  if (plan.segment_stream_out && (!buffer_ok(t.segment_map, seg_bytes) || t.segment_map.address == plan.segment_read)) [[unlikely]]
    return XeHpgStatus::BadArgument;

  // Nothing the frame writes may be what a reference or a slot that outlives the frame still holds.
  for (uint32_t i = 0; i < kAv1Slots; ++i) {
    const Av1Slot& r = slots_[i];
    bool referenced = false;
    for (uint32_t k = kLast; k <= kAltref; ++k) referenced |= refs[k] == &r;
    const bool kept = (f.refresh_frame_flags & (1u << i)) == 0;
    if (!r.valid || !(referenced || kept)) continue;
    if (r.surface.address == t.output.address || r.mv == t.mv.address || (update_cdf && r.cdf == t.cdf.address) ||
        (plan.segment_stream_out && r.segment_map == t.segment_map.address)) [[unlikely]]
      return XeHpgStatus::BadArgument;
  }
  for (const VideoBuffer& c : b_.default_cdf)
    if (update_cdf && c.address == t.cdf.address) [[unlikely]] return XeHpgStatus::BadArgument;

  // The bitstream: any byte alignment; the command takes its 4 KiB page and an upper bound rounded up to 4 KiB; each tile inside.
  if (t.bitstream.address == 0 || t.bitstream.address >= kAddressLimit || t.bitstream.bytes == 0 ||
      t.bitstream.bytes > kAddressLimit - t.bitstream.address || align_up(t.bitstream.address + t.bitstream.bytes, kPage) > kAddressLimit)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint64_t page_offset = t.bitstream.address & (kPage - 1);
  for (const Av1Tile& tile : tiles)
    if (tile.bytes == 0 || tile.offset > t.bitstream.bytes || tile.bytes > t.bitstream.bytes - tile.offset ||
        page_offset + tile.offset > 0xffffffffu) [[unlikely]]
      return XeHpgStatus::BadArgument;

  // Sign bias and reference side (7.8 / 5.9.2) and the motion-field projection of 7.9.1 (libaom's order: LAST unless it is an
  // overlay of GOLDEN, BWDREF, ALTREF2, ALTREF while the stack has room, LAST2 last; a projection needs an inter frame of this size).
  if (!intra && s.enable_order_hint) {
    for (uint32_t r = kLast; r <= kAltref; ++r) {
      const int32_t dist = av1_relative_dist(s, refs[r]->order_hint, f.order_hint);
      plan.sign_bias |= static_cast<uint8_t>((dist > 0 ? 1u : 0u) << r);
      plan.frame_side |= static_cast<uint8_t>((dist > 0 || refs[r]->order_hint == f.order_hint ? 1u : 0u) << r);
    }
  }
  if (!intra && f.use_ref_frame_mvs) {
    auto projects = [&](uint32_t r) {
      return !is_intra(refs[r]->frame_type) && refs[r]->mi_rows == cur_mi_rows && refs[r]->mi_cols == cur_mi_cols;
    };
    int32_t stamp = static_cast<int32_t>(kMfmvStackSize) - 1;
    if (refs[kLast]->saved_order_hints[kAltref] != refs[kGolden]->order_hint && projects(kLast))
      plan.active_references |= 1u << (kLast - kLast);
    --stamp;
    const uint32_t forward[3] = {kBwdref, kAltref2, kAltref};
    for (uint32_t r : forward) {
      if (av1_relative_dist(s, refs[r]->order_hint, f.order_hint) <= 0 || (r == kAltref && stamp < 0)) continue;
      if (projects(r)) {
        plan.active_references |= static_cast<uint8_t>(1u << (r - kLast));
        --stamp;
      }
    }
    if (stamp >= 0 && projects(kLast2)) plan.active_references |= 1u << (kLast2 - kLast);
  }

  // --- The commands, all built before anything is written.
  uint32_t mode[kPipeModeDwords];
  st = encode_av1_pipe_mode_select(ArrayView<uint32_t>(mode, kPipeModeDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // AVP_SURFACE_STATE: the destination; in an inter frame the eight slots (the destination as the intra frame, then the references);
  // the intra-BC picture (the destination: intra BC reads the unfiltered frame it writes, as the loop filters are off with it).
  const uint32_t surfaces_n = surface_count(f);
  uint32_t surfaces[(2 + kAv1Slots) * kSurfaceDwords] = {};
  const ArrayView<uint32_t> surface_view(surfaces, (2 + kAv1Slots) * kSurfaceDwords);
  const uint32_t format = s.bit_depth > 8 ? kFormatP010 : kFormat420;
  for (uint32_t i = 0; i < surfaces_n; ++i) {
    const bool bc = f.allow_intrabc && i + 1 == surfaces_n;
    const Av1Surface& sfc = (i == 0 || bc || i == 1) ? t.output : refs[i - 1]->surface;
    const uint32_t id = bc ? kSurfaceIdIntraBc : (i == 0 ? kSurfaceIdDestination : kSurfaceIdIntra + (i - 1u));
    ArrayView<uint32_t> cmd = surface_view.subview(i * kSurfaceDwords, kSurfaceDwords);
    cmd[0] = sf::kHeader;
    XeHpgFields fl(cmd);
    fl.set(sf::kSurfacePitchMinus1, sfc.pitch - 1u);
    fl.set(sf::kSurfaceId, id);
    fl.set(sf::kYOffsetForUcb, sfc.uv_row);
    fl.set(sf::kSurfaceFormat, format);
    if (!fl.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  }

  // AVP_PIPE_BUF_ADDR_STATE.
  XeHpgPacket<pb::kDwords> buffers(pb::kHeader);
  XeHpgFields& bf = buffers.fields();
  const uint8_t mocs = b_.mocs;
  auto put = [&](Field address, uint16_t attributes, uint64_t value, bool tiled) {
    bf.set(address, value);
    set_attributes(bf, attributes, mocs, tiled);
  };
  if (f.frame_type != Av1FrameType::Key) {
    // Slot 0 is the frame itself; the references of an intra-only frame (none) point at it as well.
    for (uint32_t r = 0; r < kAv1Slots; ++r) {
      const bool have = r != 0 && refs[r] != nullptr;
      const uint64_t picture = have ? refs[r]->surface.address : t.output.address;
      const uint64_t mv = have ? refs[r]->mv : t.mv.address;
      bf.set(Field{static_cast<uint16_t>((pb::element0::kStartBit + r * 64) / 32), 0, 64, FieldKind::InPlace}, picture);
      bf.set(Field{static_cast<uint16_t>((pb::element1::kStartBit + r * 64) / 32), 0, 64, FieldKind::InPlace}, mv);
    }
    set_attributes(bf, pb::kReferencePictureAttributesDword, mocs, t.output.tiled);
    set_attributes(bf, pb::kCollocatedMvTemporalBufferAttributesDword, mocs, false);
  }
  put(pb::kDecodedOutputFrameBufferAddress, pb::kDecodedOutputFrameBufferAddressAttributesDword, t.output.address, t.output.tiled);
  if (f.allow_intrabc)
    put(pb::kIntrabcDecodedOutputFrameBufferAddress, pb::kIntrabcDecodedOutputFrameBufferAddressAttributesDword, t.output.address,
        t.output.tiled);
  put(pb::kCdfTablesInitializationBufferAddress, pb::kCdfTablesInitializationBufferAddressAttributesDword, plan.cdf_init, false);
  if (update_cdf)
    put(pb::kCdfTablesBackwardAdaptationBufferAddress, pb::kCdfTablesBackwardAdaptationBufferAddressAttributesDword, t.cdf.address, false);
  if (plan.segment_stream_in)
    put(pb::kAv1SegmentIdReadBufferAddress, pb::kAv1SegmentIdReadBufferAddressAttributesDword, plan.segment_read, false);
  if (plan.segment_stream_out)
    put(pb::kAv1SegmentIdWriteBufferAddress, pb::kAv1SegmentIdWriteBufferAddressAttributesDword, t.segment_map.address, false);
  put(pb::kCurrentFrameMvWriteBufferAddress, pb::kCurrentFrameMvWriteBufferAddressAttributesDword, t.mv.address, false);
  for (const InternalField& in : kInternal) put(in.address, in.attributes, b_.internal[in.buffer].address, false);

  // AVP_IND_OBJ_BASE_ADDR_STATE: the frame's page and the upper bound on 4 KiB.
  namespace io = vcmd::avp_ind_obj_base_addr_state;
  XeHpgPacket<io::kDwords> indirect(io::kHeader);
  indirect.set(io::kAvpIndirectBitstreamObjectBaseAddress, t.bitstream.address & ~(kPage - 1));
  set_attributes(indirect.fields(), io::kAvpIndirectBitstreamObjectAddressAttributesDword, mocs, false);
  indirect.set(io::kAvpIndirectBitstreamObjectAccessUpperBound, align_up(t.bitstream.address + t.bitstream.bytes, kPage));

  // AVP_PIC_STATE.
  XeHpgPacket<ps::kDwords> pic(ps::kHeader);
  const Av1Quantization& q = f.quantization;
  pic.set(ps::kFrameWidth, frame_width - 1u);
  pic.set(ps::kFrameHeight, f.height - 1u);
  pic.set(ps::kSequenceChromaSubsamplingFormat, 1);   // 4:2:0
  pic.set(ps::kSequencePixelBitDepthIdc, s.bit_depth > 8 ? 1u : 0u);
  pic.set(ps::kSequenceSuperblockSizeUsed, s.use_128x128_superblock ? 1u : 0u);
  pic.flag(ps::kSequenceEnableOrderHintFlag, s.enable_order_hint);
  pic.set(ps::kSequenceOrderHintBitsMinus1, s.enable_order_hint ? s.order_hint_bits - 1u : 0u);
  pic.flag(ps::kSequenceEnableFilterIntraFlag, s.enable_filter_intra);
  pic.flag(ps::kSequenceEnableIntraEdgeFilterFlag, s.enable_intra_edge_filter);
  pic.flag(ps::kSequenceEnableDualFilterFlag, s.enable_dual_filter);
  pic.flag(ps::kSequenceEnableInterIntraCompoundFlag, s.enable_interintra_compound);
  pic.flag(ps::kSequenceEnableMaskedCompoundFlag, s.enable_masked_compound);
  pic.flag(ps::kSequenceEnableJointCompoundFlag, s.enable_jnt_comp);
  pic.flag(ps::kAllowScreenContentToolsFlag, f.allow_screen_content_tools);
  pic.flag(ps::kForceIntegerMvFlag, f.force_integer_mv);
  pic.flag(ps::kAllowWarpedMotionFlag, f.allow_warped_motion);
  pic.flag(ps::kUseCdefFilterFlag, !plan.coded_lossless && s.enable_cdef && !f.allow_intrabc);
  pic.flag(ps::kUseSuperResFlag, f.use_superres);
  pic.flag(ps::kFrameLevelLoopRestorationFilterEnable, f.restoration.type[0] != Av1Restoration::None ||
                                                           f.restoration.type[1] != Av1Restoration::None ||
                                                           f.restoration.type[2] != Av1Restoration::None);
  pic.set(ps::kFrameType, static_cast<uint32_t>(f.frame_type));
  pic.flag(ps::kIntraOnlyFlag, intra);
  pic.flag(ps::kErrorResilientModeFlag, f.error_resilient_mode);
  pic.flag(ps::kAllowIntrabcFlag, f.allow_intrabc);
  pic.set(ps::kPrimaryReferenceFrameIdx, f.primary_ref_frame);
  // Segmentation: the last segment with a feature, and whether a feature from REF_FRAME on makes the ID come before the skip flag.
  uint32_t last_active = 0;
  bool preskip = false;
  for (uint32_t i = 0; i < kAv1Segments; ++i)
    for (uint32_t j = 0; j < kAv1SegmentFeatures; ++j)
      if (seg.enabled && seg.feature_enabled[i][j]) {
        last_active = i;
        preskip |= j >= 5;
      }
  pic.flag(ps::kSegmentationEnableFlag, seg.enabled);
  pic.flag(ps::kSegmentationUpdateMapFlag, seg.update_map);
  pic.flag(ps::kSegmentationTemporalUpdateFlag, !intra && seg.temporal_update);
  pic.flag(ps::kPreSkipSegmentIdFlag, preskip);
  pic.set(ps::kLastActiveSegmentSegmentId, last_active);
  pic.flag(ps::kDeltaQPresentFlag, q.delta_q_present);
  pic.set(ps::kDeltaQRes, q.delta_q_res);
  pic.flag(ps::kFrameCodedLosslessMode, plan.coded_lossless);
  pic.flag(ps::kSegmentMapIsZeroFlag, plan.segment_map_zero);
  pic.flag(ps::kSegmentIdBufferStreamInEnableFlag, plan.segment_stream_in);
  pic.flag(ps::kSegmentIdBufferStreamOutEnableFlag, plan.segment_stream_out);
  pic.set(ps::kBaseQindex, q.base_q_idx);
  pic.set_signed(ps::kYDcDeltaQ, q.delta_q_y_dc);
  pic.set_signed(ps::kUDcDeltaQ, q.delta_q_u_dc);
  pic.set_signed(ps::kUAcDeltaQ, q.delta_q_u_ac);
  pic.set_signed(ps::kVDcDeltaQ, q.delta_q_v_dc);
  pic.set_signed(ps::kVAcDeltaQ, q.delta_q_v_ac);
  pic.flag(ps::kAllowHighPrecisionMv, f.allow_high_precision_mv);
  pic.flag(ps::kFrameLevelReferenceModeSelect, f.reference_select);
  pic.set(ps::kMcompFilterType, f.interpolation_filter);
  pic.flag(ps::kMotionModeSwitchableFlag, f.is_motion_mode_switchable);
  pic.flag(ps::kUseReferenceFrameMvSetFlag, f.use_ref_frame_mvs);
  pic.set(ps::kReferenceFrameSignBias, plan.sign_bias);
  pic.set(ps::kCurrentFrameOrderHint, f.order_hint);
  pic.flag(ps::kReducedTxSetUsed, f.reduced_tx_set);
  pic.set(ps::kFrameTransformMode, f.tx_mode);
  pic.flag(ps::kSkipModePresentFlag, f.skip_mode_present);
  pic.set(ps::kSkipModeFrame0, f.skip_mode_frame[0]);
  pic.set(ps::kSkipModeFrame1, f.skip_mode_frame[1]);
  pic.set(ps::kReferenceFrameSide, plan.frame_side);
  uint32_t invalid = 0;
  for (uint32_t r = kLast; r <= kAltref; ++r) {
    pic.set(Field{8, static_cast<uint8_t>(3 * r), 2, FieldKind::Value}, static_cast<uint32_t>(f.global_motion.type[r]));
    invalid |= (f.global_motion.invalid[r] ? 1u : 0u) << r;
    int32_t warp[6];
    if (!warp_params(f, r, warp)) [[unlikely]] return XeHpgStatus::BadArgument;
    for (uint32_t i = 0; i < 6; ++i) {
      const uint32_t bit = ps::element0::kStartBit + ((r - kLast) * 6 + i) * ps::element0::kElementBits;
      pic.set(Field{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32), 16, FieldKind::Value},
              static_cast<uint32_t>(warp[i]) & 0xffffu);
    }
  }
  pic.set(ps::kFrameLevelGlobalMotionInvalidFlags, invalid);
  for (uint32_t r = kLast; r <= kAltref; ++r) pic.set(Field{30, static_cast<uint8_t>(4 * r), 3, FieldKind::Value}, r);   // identity
  if (!intra) {
    for (uint32_t r = 0; r < kAv1Slots; ++r) {
      const uint32_t w = r == 0 ? frame_width : refs[r]->upscaled_width, h = r == 0 ? f.height : refs[r]->height;
      const uint32_t hs = ((w << kScaleShift) + frame_width / 2u) / frame_width;
      const uint32_t vs = ((h << kScaleShift) + f.height / 2u) / f.height;
      pic.set(Field{static_cast<uint16_t>(31 + r), 0, 16, FieldKind::Value}, w - 1u);
      pic.set(Field{static_cast<uint16_t>(31 + r), 16, 16, FieldKind::Value}, h - 1u);
      pic.set(Field{static_cast<uint16_t>(39 + r), 0, 16, FieldKind::Value}, vs);
      pic.set(Field{static_cast<uint16_t>(39 + r), 16, 16, FieldKind::Value}, hs);
    }
  }
  for (uint32_t r = 0; r < kAv1Slots; ++r) {
    const uint32_t hint = r == 0 ? f.order_hint : (intra || !s.enable_order_hint ? 0u : refs[r]->order_hint);
    const uint32_t bit = ps::element1::kStartBit + r * 8;
    pic.set(Field{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32), 8, FieldKind::Value}, hint);
  }

  // AVP_INTER_PRED_STATE: each reference's saved order hints (of its LAST .. ALTREF) and the projection mask.
  XeHpgPacket<ip::kDwords> inter(ip::kHeader);
  if (!intra && s.enable_order_hint) {
    for (uint32_t r = kLast; r <= kAltref; ++r)
      for (uint32_t j = 0; j < kAv1References; ++j) {
        const uint32_t bit = ip::element0::kStartBit + (r - kLast) * 64 + j * 8;
        inter.set(Field{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32), 8, FieldKind::Value},
                  refs[r]->saved_order_hints[j + 1]);
      }
    inter.set(ip::kActiveReferenceBitmask, plan.active_references);
  }

  // AVP_SEGMENT_STATE per segment.
  const uint32_t segments_n = segment_count(f);
  uint32_t segments[kAv1Segments * kSegmentDwords] = {};
  const ArrayView<uint32_t> segment_view(segments, kAv1Segments * kSegmentDwords);
  for (uint32_t i = 0; i < segments_n; ++i) {
    st = encode_av1_segment_state(f, i, segment_view.subview(i * kSegmentDwords, kSegmentDwords));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  if (!buffers.ok() || !indirect.ok() || !pic.ok() || !inter.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  // The tile commands are built per tile below; check them all first.
  for (uint32_t i = 0; i < tile_count; ++i) {
    uint32_t scratch[lf::kDwords];
    if (encode_av1_inloop_filter_state(s, f, i % f.tiles.columns, ArrayView<uint32_t>(scratch, lf::kDwords)) != XeHpgStatus::Ok ||
        encode_av1_tile_coding(f, tiles, i, ArrayView<uint32_t>(scratch, tc::kDwords)) != XeHpgStatus::Ok) [[unlikely]]
      return XeHpgStatus::BadArgument;
  }
  if (!w.room(av1_frame_dwords(f))) [[unlikely]] return XeHpgStatus::NoSpace;

  // --- Written: the picture state again before every tile.
  namespace bsd = vcmd::avp_bsd_object;
  for (uint32_t i = 0; i < tile_count; ++i) {
    st = frame.pipe_mode_select(ArrayView<const uint32_t>(mode, kPipeModeDwords), i != 0);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    uint32_t filter[lf::kDwords], coding[tc::kDwords];
    st = encode_av1_inloop_filter_state(s, f, i % f.tiles.columns, ArrayView<uint32_t>(filter, lf::kDwords));
    if (st == XeHpgStatus::Ok) st = encode_av1_tile_coding(f, tiles, i, ArrayView<uint32_t>(coding, tc::kDwords));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;   // (cannot happen: checked above)
    XeHpgPacket<bsd::kDwords> object(bsd::kHeader);
    object.set(bsd::kTileIndirectBsdDataLength, tiles[i].bytes);
    object.set(bsd::kTileIndirectDataStartAddress, page_offset + tiles[i].offset);
    const ArrayView<const uint32_t> parts[] = {
        ArrayView<const uint32_t>(surfaces, surfaces_n * kSurfaceDwords), buffers.view(), indirect.view(), pic.view(), inter.view(),
        ArrayView<const uint32_t>(segments, segments_n * kSegmentDwords), ArrayView<const uint32_t>(filter, lf::kDwords),
        ArrayView<const uint32_t>(coding, tc::kDwords), object.view()};
    for (const ArrayView<const uint32_t>& part : parts) {
      st = frame.command(part);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;   // (cannot happen: the room was checked)
    }
  }

  // What the refreshed slots receive (7.20).
  Av1Slot& n = plan.slot;
  n.valid = true;
  n.surface = t.output;
  n.mv = t.mv.address;
  n.cdf = update_cdf ? t.cdf.address : plan.cdf_init;
  n.segment_map = plan.segment_stream_out ? t.segment_map.address : plan.segment_read;
  n.upscaled_width = f.width;
  n.frame_width = static_cast<uint16_t>(frame_width);
  n.height = f.height;
  n.mi_cols = static_cast<uint16_t>(cur_mi_cols);
  n.mi_rows = static_cast<uint16_t>(cur_mi_rows);
  n.order_hint = f.order_hint;
  if (!intra)
    for (uint32_t r = kLast; r <= kAltref; ++r) n.saved_order_hints[r] = refs[r]->order_hint;
  n.frame_type = f.frame_type;
  n.bit_depth = s.bit_depth;
  plan_ = plan;
  pending_ = true;
  sequence_ = plan.sequence;
  if (out != nullptr) *out = plan;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAv1Decoder::complete(const Av1FramePlan& plan) {
  if (!pending_) [[unlikely]] return XeHpgStatus::NotReady;
  if (plan.sequence != plan_.sequence || plan.refresh_frame_flags != plan_.refresh_frame_flags) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < kAv1Slots; ++i)
    if ((plan_.refresh_frame_flags >> i) & 1u) slots_[i] = plan_.slot;
  pending_ = false;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAv1Decoder::cancel() {
  if (!pending_) [[unlikely]] return XeHpgStatus::NotReady;
  pending_ = false;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAv1Decoder::show_existing_key_frame(uint8_t slot) {
  if (!ready_ || pending_) [[unlikely]] return XeHpgStatus::NotReady;
  if (slot >= kAv1Slots || !slots_[slot].valid || slots_[slot].frame_type != Av1FrameType::Key) [[unlikely]] return XeHpgStatus::BadArgument;
  const Av1Slot shown = slots_[slot];
  for (Av1Slot& s : slots_) s = shown;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
