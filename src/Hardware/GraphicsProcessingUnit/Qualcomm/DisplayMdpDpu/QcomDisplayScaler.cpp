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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScaler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace util_gen = dpu_reg::util;
static_assert(qseed3_reg::kHwVersion == util_gen::kQseed3HwVersion && qseed3_reg::kOpMode == util_gen::kQseed3OpMode &&
              qseed3_reg::kPhaseInit == util_gen::kQseed3PhaseInit && qseed3_reg::kPhaseStepYH == util_gen::kQseed3PhaseStepYH &&
              qseed3_reg::kPhaseStepYV == util_gen::kQseed3PhaseStepYV && qseed3_reg::kPhaseStepUvH == util_gen::kQseed3PhaseStepUvH &&
              qseed3_reg::kPhaseStepUvV == util_gen::kQseed3PhaseStepUvV && qseed3_reg::kPreload == util_gen::kQseed3Preload);
static_assert(qseed3_reg::kDeSharpen == util_gen::kQseed3DeSharpen && qseed3_reg::kDeSharpenCtl == util_gen::kQseed3DeSharpenCtl &&
              qseed3_reg::kDeShapeCtl == util_gen::kQseed3DeShapeCtl && qseed3_reg::kDeThreshold == util_gen::kQseed3DeThreshold &&
              qseed3_reg::kDeAdjustData0 == util_gen::kQseed3DeAdjustData0 && qseed3_reg::kSrcSizeYRgbA == util_gen::kQseed3SrcSizeYRgbA &&
              qseed3_reg::kSrcSizeUv == util_gen::kQseed3SrcSizeUv && qseed3_reg::kDstSize == util_gen::kQseed3DstSize &&
              qseed3_reg::kCoefLutCtrl == util_gen::kQseed3CoefLutCtrl && qseed3_reg::kDirFilterWeight == util_gen::kQseed3liteDirFilterWeight);
static_assert(qseed3_reg::kPhaseInitYH == util_gen::kQseed3PhaseInitYH && qseed3_reg::kPhaseInitYV == util_gen::kQseed3PhaseInitYV &&
              qseed3_reg::kPhaseInitUvH == util_gen::kQseed3PhaseInitUvH && qseed3_reg::kPhaseInitUvV == util_gen::kQseed3PhaseInitUvV &&
              qseed3_reg::kCoefLut == util_gen::kQseed3CoefLut && qseed3_reg::kLutSwap == 1u << util_gen::kQseed3CoefLutSwapBit);
static_assert(kQseed3LutWords == util_gen::kQseed3LutSize && kQseed3CircularSets == util_gen::kQseed3CircularLuts &&
              kQseed3SeparableSets == util_gen::kQseed3SeparableLuts && kQseed3LiteLutWords == util_gen::kQseed3liteLutSize &&
              kQseed3LiteSets == util_gen::kQseed3liteSeparableLuts);
namespace sspp_gen = dpu_reg::sspp;
static_assert(qseed2_reg::kVigOpMode == sspp_gen::kSsppVigOpMode && qseed2_reg::kScaleConfig == sspp_gen::kScaleConfig &&
              qseed2_reg::kComp03PhaseStepX == sspp_gen::kComp03PhaseStepX && qseed2_reg::kComp03PhaseStepY == sspp_gen::kComp03PhaseStepY &&
              qseed2_reg::kComp12PhaseStepX == sspp_gen::kComp12PhaseStepX && qseed2_reg::kComp12PhaseStepY == sspp_gen::kComp12PhaseStepY &&
              qseed2_reg::kComp03InitPhaseX == sspp_gen::kComp03InitPhaseX && qseed2_reg::kComp03InitPhaseY == sspp_gen::kComp03InitPhaseY &&
              qseed2_reg::kComp12InitPhaseX == sspp_gen::kComp12InitPhaseX && qseed2_reg::kComp12InitPhaseY == sspp_gen::kComp12InitPhaseY);
static_assert(csc_reg::kVigOpCscEnable == sspp_gen::kVigOpCscEn && csc_reg::kVigOpCscSourceYuv == sspp_gen::kVigOpCscSrcDatafmt &&
              csc_reg::kVigOpCscDestinationYuv == sspp_gen::kVigOpCscDstDatafmt && csc_reg::kCsc10Enable == sspp_gen::kVigCsc10En &&
              csc_reg::kCsc10SourceYuv == sspp_gen::kVigCsc10SrcDatafmt && csc_reg::kCsc10MatrixOffset == sspp_gen::kCsc10bitOffset);

namespace {

// The source of a request as the scaler sees it (rotation applied) and the subsampling of its chroma planes.
struct Geometry {
  uint32_t src_w, src_h, dst_w, dst_h;
  uint32_t hsub, vsub;
  bool yuv;
};

[[nodiscard]] bool geometry(const ScaleRequest& r, Geometry* g) {
  if (r.format == nullptr) [[unlikely]] return false;
  const bool sizes_ok = r.src_w != 0 && r.src_h != 0 && r.dst_w != 0 && r.dst_h != 0 && r.src_w <= 0xffff && r.src_h <= 0xffff &&
                        r.dst_w <= 0xffff && r.dst_h <= 0xffff;
  if (!sizes_ok) [[unlikely]] return false;
  const uint32_t hsub = chroma_h_sub(r.format->chroma), vsub = chroma_v_sub(r.format->chroma);
  // With inline rotation the source and its subsampling turn by 90 degrees (SRC_FORMAT swaps H2V1 and H1V2 the same way).
  g->src_w = r.rotate90 ? r.src_h : r.src_w;
  g->src_h = r.rotate90 ? r.src_w : r.src_h;
  g->hsub = r.rotate90 ? vsub : hsub;
  g->vsub = r.rotate90 ? hsub : vsub;
  g->dst_w = r.dst_w;
  g->dst_h = r.dst_h;
  g->yuv = r.format->yuv();
  if (g->src_w % g->hsub != 0 || g->src_h % g->vsub != 0) [[unlikely]] return false;
  return true;
}

constexpr uint64_t phase_step(uint32_t src, uint32_t dst) { return (uint64_t{src} << kPhaseShift) / dst; }

// 5.6.3 step 4: an edge (in 21-bit phase units) as a pixel count; >= 0 repeats, < 0 fetches.
constexpr int32_t edge_pixels(int64_t edge) {
  return edge >= 0 ? static_cast<int32_t>(-(edge >> kPhaseShift))
                   : static_cast<int32_t>((-edge + (int64_t{1} << kPhaseShift) - 1) >> kPhaseShift);
}

// 5.6.3 step 3 for one direction: the two edges as pixel counts.
void plane_edges(bool unity, bool upscale, int64_t dst, int64_t step, int64_t psrc, int64_t caf, int32_t* first, int32_t* second) {
  constexpr int64_t kHalf = int64_t{1} << 15, kOne = int64_t{1} << kPhaseShift;
  if (unity) {
    *first = 0;
    *second = 0;
    return;
  }
  int64_t edge1, edge2;
  if (upscale) {
    edge1 = kHalf - caf;
    edge2 = -(kHalf + (dst - 1) * step - (psrc - 1) * kOne + caf);
  } else {
    edge1 = 0;
    edge2 = -((dst - 1) * step - (psrc - 1) * kOne + step);
  }
  *first = edge_pixels(edge1);
  *second = edge_pixels(edge2);
}

// The repeat / fetch byte pair of one side: [7:0] repeat, [15:8] fetch (signed).
constexpr uint32_t side_bytes(int32_t count) {
  return count >= 0 ? (static_cast<uint32_t>(count) & 0xffu) : (static_cast<uint32_t>(count) & 0xffu) << 8;
}

constexpr Qseed2Filter bil_or_pcmn(uint32_t src, uint32_t dst) { return dst >= src ? Qseed2Filter::Bilinear : Qseed2Filter::Pcmn; }

}  // namespace

// --- QSEED3 family

BlockError compute_qseed3(const ScaleRequest& request, uint32_t hw_version, Qseed3Config* out) {
  Geometry g;
  if (!geometry(request, &g)) [[unlikely]] return BlockError::BadArgument;
  Qseed3Config c{};
  c.enable = g.yuv || g.src_w != g.dst_w || g.src_h != g.dst_h;
  c.y_filter = Qseed3Filter::Bilinear;
  c.uv_filter = Qseed3Filter::Bilinear;
  c.alpha_filter = Qseed3AlphaFilter::Bilinear;
  c.blend = true;
  c.preload_x = 4;
  c.preload_y = hw_version >= qseed3_reg::kVersionQseed4 ? 2 : 3;
  c.dst_width = g.dst_w;
  c.dst_height = g.dst_h;
  const uint32_t widths[2] = {g.src_w, g.src_w / g.hsub}, heights[2] = {g.src_h, g.src_h / g.vsub};
  for (uint32_t plane = 0; plane < 2; ++plane) {
    const uint64_t step_x = phase_step(widths[plane], g.dst_w), step_y = phase_step(heights[plane], g.dst_h);
    if (step_x > qseed3_reg::kPhaseStepMask || step_y > qseed3_reg::kPhaseStepMask) [[unlikely]] return BlockError::BadArgument;
    c.phase_step_x[plane] = static_cast<uint32_t>(step_x);
    c.phase_step_y[plane] = static_cast<uint32_t>(step_y);
    c.src_width[plane] = widths[plane];
    c.src_height[plane] = heights[plane];
  }
  *out = c;
  return BlockError::None;
}

uint32_t encode_qseed3_op_mode(const Qseed3Config& c, const PixelFormat& format, uint32_t hw_version, bool detail_enhancer) {
  using namespace qseed3_reg;
  uint32_t op = 0;
  if (c.enable) {
    op |= kOpEnable | (static_cast<uint32_t>(c.y_filter) & 3u) << kOpYFilterShift;
    if (format.yuv()) op |= kOpYuv | (static_cast<uint32_t>(c.uv_filter) & 3u) << kOpUvFilterShift;
    if (c.blend) op |= kOpBlend;
    if (detail_enhancer) op |= kOpDetailEnhance;
  }
  if (!format.dx()) op |= kOpNotDx;
  if (format.alpha) {
    op |= kOpAlpha;
    const uint32_t alpha = static_cast<uint32_t>(c.alpha_filter);
    op |= hw_version == kVersion12 ? (alpha & 1u) << kOpAlphaFilterShiftV12 : (alpha & 3u) << kOpAlphaFilterShift;
  }
  return op;
}

DetailEnhancerRegisters encode_detail_enhancer(const DetailEnhancer& de) {
  DetailEnhancerRegisters r{};
  r.sharpen = field(static_cast<uint16_t>(de.sharpen_level1), 0, 9) | field(static_cast<uint16_t>(de.sharpen_level2), 16, 9);
  r.sharpen_ctl = field(de.limit, 9, 4) | field(de.precision_shift, 13, 3) | field(de.clip, 16, 3) | field(de.blend, 20, 4);
  r.shape_ctl = field(de.quiet_threshold, 0, 8) | field(de.die_out, 16, 10);
  r.threshold = field(de.threshold_low, 0, 10) | field(de.threshold_high, 16, 10);
  for (uint32_t i = 0; i < 3; ++i) r.adjust[i] = field(de.adjust[i][0], 0, 10) | field(de.adjust[i][1], 10, 10) | field(de.adjust[i][2], 20, 10);
  return r;
}

ArrayView<const uint32_t> qseed3_lut_set(ArrayView<const uint32_t> table, uint32_t index, uint32_t set_words) {
  const uint64_t start = uint64_t{index} * set_words;
  if (set_words == 0 || start > table.size() || table.size() - start < set_words) [[unlikely]] return {};
  return table.subview(start, set_words);
}

uint32_t SsppScaler::hw_version() {
  if (!qseed3_family()) return 0;
  if (!version_read_) {
    const uint32_t raw = mdp_.read32(scaler(qseed3_reg::kHwVersion));
    if (raw == 0xffffffffu) [[unlikely]] return 0;   // unpowered: try again later
    version_ = raw;
    version_read_ = true;
  }
  return version_;
}

BlockError SsppScaler::setup_qseed3(const ScaleRequest& request, const DetailEnhancer* de) {
  using namespace qseed3_reg;
  if (!qseed3_family()) [[unlikely]] return BlockError::NoSuchBlock;
  if (request.rotate90 && (pipe_.features & feature::kSsppInlineRotation) == 0) [[unlikely]] return BlockError::BadArgument;
  const uint32_t version = hw_version();
  if (version == 0) [[unlikely]] return BlockError::Unsupported;
  Qseed3Config c;
  const BlockError error = compute_qseed3(request, version, &c);
  if (error != BlockError::None) [[unlikely]] return error;
  const bool use_de = c.enable && de != nullptr;
  if (c.enable) {
    if (use_de) {
      const DetailEnhancerRegisters r = encode_detail_enhancer(*de);
      mdp_.write32(scaler(kDeSharpen), r.sharpen);
      mdp_.write32(scaler(kDeSharpenCtl), r.sharpen_ctl);
      mdp_.write32(scaler(kDeShapeCtl), r.shape_ctl);
      mdp_.write32(scaler(kDeThreshold), r.threshold);
      for (uint32_t i = 0; i < 3; ++i) mdp_.write32(scaler(kDeAdjustData0 + 4 * i), r.adjust[i]);
    }
    if (version == kVersion12) {
      mdp_.write32(scaler(kPhaseInit), 0);   // four 6-bit initial phases, all zero
    } else {
      mdp_.write32(scaler(kPhaseInitYH), 0);
      mdp_.write32(scaler(kPhaseInitYV), 0);
      mdp_.write32(scaler(kPhaseInitUvH), 0);
      mdp_.write32(scaler(kPhaseInitUvV), 0);
    }
    mdp_.write32(scaler(kPhaseStepYH), c.phase_step_x[0]);
    mdp_.write32(scaler(kPhaseStepYV), c.phase_step_y[0]);
    mdp_.write32(scaler(kPhaseStepUvH), c.phase_step_x[1]);
    mdp_.write32(scaler(kPhaseStepUvV), c.phase_step_y[1]);
    const uint32_t preload = (c.preload_x & kPreloadMask) | (c.preload_y & kPreloadMask) << 8 | (c.preload_x & kPreloadMask) << 16 |
                             (c.preload_y & kPreloadMask) << 24;
    mdp_.write32(scaler(kPreload), preload);
    mdp_.write32(scaler(kSrcSizeYRgbA), (c.src_width[0] & kSizeMask) | (c.src_height[0] & kSizeMask) << 16);
    mdp_.write32(scaler(kSrcSizeUv), (c.src_width[1] & kSizeMask) | (c.src_height[1] & kSizeMask) << 16);
    mdp_.write32(scaler(kDstSize), (c.dst_width & kSizeMask) | (c.dst_height & kSizeMask) << 16);
  }
  mdp_.write32(scaler(kOpMode), encode_qseed3_op_mode(c, *request.format, version, use_de));
  return BlockError::None;
}

BlockError SsppScaler::load_qseed3_luts(const Qseed3Luts& luts) {
  using namespace qseed3_reg;
  if (!qseed3_family()) [[unlikely]] return BlockError::NoSuchBlock;
  const uint32_t version = hw_version();
  if (version == 0) [[unlikely]] return BlockError::Unsupported;
  struct Region {
    uint8_t count;     // units of four words
    uint16_t offset;   // from the LUT base
  };
  // 5.7: five filter groups of four regions (QSEED3 layout).
  static constexpr Region kRegions[5][4] = {
      {{18, 0x000}, {12, 0x120}, {12, 0x1e0}, {8, 0x2a0}},   // directional
      {{6, 0x320}, {3, 0x3e0}, {3, 0x440}, {3, 0x4a0}},      // Y circular
      {{6, 0x500}, {3, 0x5c0}, {3, 0x620}, {3, 0x680}},      // UV circular
      {{6, 0x380}, {3, 0x410}, {3, 0x470}, {3, 0x4d0}},      // Y separable
      {{6, 0x560}, {3, 0x5f0}, {3, 0x650}, {3, 0x6b0}},      // UV separable
  };
  const ArrayView<const uint32_t> qseed3_tables[5] = {luts.directional, luts.y_circular, luts.uv_circular, luts.y_separable, luts.uv_separable};
  if (version < kVersionLite) {
    bool any = false;
    for (uint32_t f = 0; f < 5; ++f) {
      const uint64_t want = f == 0 ? kQseed3DirLutWords : kQseed3LutWords;
      if (!qseed3_tables[f].empty() && qseed3_tables[f].size() != want) [[unlikely]] return BlockError::BadArgument;
      any |= !qseed3_tables[f].empty();
    }
    if (!any) [[unlikely]] return BlockError::BadArgument;
    for (uint32_t f = 0; f < 5; ++f) {
      if (qseed3_tables[f].empty()) continue;
      uint32_t word = 0;
      for (const Region& region : kRegions[f]) {
        const uint32_t base = scaler(kCoefLut + region.offset);
        for (uint32_t k = 0; k < 4u * region.count; ++k) mdp_.write32(base + 4 * k, qseed3_tables[f][word++]);
      }
    }
  } else {
    // QSEED3LITE layout: no directional or circular LUTs; Y and UV separable LUTs of 33 words.
    if (!luts.directional.empty() || !luts.y_circular.empty() || !luts.uv_circular.empty()) [[unlikely]] return BlockError::BadArgument;
    if (!luts.y_separable.empty() && luts.y_separable.size() != kQseed3LiteLutWords) [[unlikely]] return BlockError::BadArgument;
    if (!luts.uv_separable.empty() && luts.uv_separable.size() != kQseed3LiteLutWords) [[unlikely]] return BlockError::BadArgument;
    if (luts.y_separable.empty() && luts.uv_separable.empty()) [[unlikely]] return BlockError::BadArgument;
    mdp_.write32(scaler(kDirFilterWeight), luts.dir_filter_weight);
    const ArrayView<const uint32_t> lite[2] = {luts.y_separable, luts.uv_separable};
    for (uint32_t f = 0; f < 2; ++f) {
      uint32_t address = scaler(kCoefLut + 0x200 * f);
      for (const uint32_t value : lite[f]) {
        mdp_.write32(address, value);
        address += 4;
      }
    }
  }
  mdp_.write32(scaler(kCoefLutCtrl), kLutSwap);
  return BlockError::None;
}

// --- QSEED2

BlockError compute_qseed2(const ScaleRequest& request, Qseed2FilterPolicy policy, Qseed2Config* out) {
  if (request.rotate90) [[unlikely]] return BlockError::BadArgument;   // QSEED2-class pipes have no inline rotation
  Geometry g;
  if (!geometry(request, &g)) [[unlikely]] return BlockError::BadArgument;
  Qseed2Config c{};
  const uint32_t chroma_w = g.src_w / g.hsub, chroma_h = g.src_h / g.vsub;
  const uint64_t steps[4] = {phase_step(g.src_w, g.dst_w), phase_step(chroma_w, g.dst_w), phase_step(g.src_h, g.dst_h), phase_step(chroma_h, g.dst_h)};
  for (const uint64_t step : steps)
    if (step >= qseed2_reg::kPhaseStepLimit) [[unlikely]] return BlockError::BadArgument;
  c.step_x[0] = static_cast<uint32_t>(steps[0]);
  c.step_x[1] = static_cast<uint32_t>(steps[1]);
  c.step_y[0] = static_cast<uint32_t>(steps[2]);
  c.step_y[1] = static_cast<uint32_t>(steps[3]);
  c.enable_x = g.yuv || g.src_w != g.dst_w;
  c.enable_y = g.yuv || g.src_h != g.dst_h;
  const Qseed2Filter luma_x = bil_or_pcmn(g.src_w, g.dst_w), luma_y = bil_or_pcmn(g.src_h, g.dst_h);
  const Qseed2Filter chroma_x = bil_or_pcmn(chroma_w, g.dst_w), chroma_y = bil_or_pcmn(chroma_h, g.dst_h);
  if (policy == Qseed2FilterPolicy::Linux) {
    c.filter_x[0] = luma_x;
    c.filter_y[0] = luma_y;
    c.filter_x[1] = chroma_x;
    c.filter_y[1] = chroma_y;
  } else if (g.yuv) {
    c.filter_x[0] = Qseed2Filter::Ca;
    c.filter_y[0] = Qseed2Filter::Ca;
    c.filter_x[1] = chroma_x;
    c.filter_y[1] = chroma_y;
  } else {
    c.filter_x[0] = luma_x;
    c.filter_y[0] = luma_y;
    c.filter_x[1] = Qseed2Filter::Nearest;
    c.filter_y[1] = Qseed2Filter::Nearest;
  }
  // Component 3 (alpha) scales with the luma plane's sizes.
  c.filter_x[2] = c.filter_x[0];
  c.filter_y[2] = c.filter_y[0];
  *out = c;
  return BlockError::None;
}

uint32_t encode_qseed2_scale_config(const Qseed2Config& c) {
  uint32_t value = (c.enable_x ? qseed2_reg::kScaleXEnable : 0u) | (c.enable_y ? qseed2_reg::kScaleYEnable : 0u);
  for (uint32_t i = 0; i < 3; ++i) {
    value |= (static_cast<uint32_t>(c.filter_x[i]) & 3u) << qseed2_reg::kFilterXShift[i];
    value |= (static_cast<uint32_t>(c.filter_y[i]) & 3u) << qseed2_reg::kFilterYShift[i];
  }
  return value;
}

uint32_t PixelExtensionGroup::lr() const { return side_bytes(left) | side_bytes(right) << 16; }
uint32_t PixelExtensionGroup::tb() const { return side_bytes(top) | side_bytes(bottom) << 16; }
uint32_t PixelExtensionGroup::req_pixels() const {
  const uint32_t rows = static_cast<uint32_t>(static_cast<int64_t>(roi_h) + top + bottom) & 0xffffu;
  const uint32_t columns = static_cast<uint32_t>(static_cast<int64_t>(roi_w) + left + right) & 0xffffu;
  return rows << 16 | columns;
}

BlockError compute_qseed2_pixel_extension(const ScaleRequest& request, bool luma_ca, PixelExtension* out) {
  if (request.rotate90) [[unlikely]] return BlockError::BadArgument;
  Geometry g;
  if (!geometry(request, &g)) [[unlikely]] return BlockError::BadArgument;
  // Step 1 (no decimation: dsrc is the source size).
  const int64_t luma_step_x = static_cast<int64_t>(phase_step(g.src_w, g.dst_w)), luma_step_y = static_cast<int64_t>(phase_step(g.src_h, g.dst_h));
  if (luma_step_x >= qseed2_reg::kPhaseStepLimit || luma_step_y >= qseed2_reg::kPhaseStepLimit) [[unlikely]] return BlockError::BadArgument;
  const uint32_t dsrc_w = g.yuv ? (g.src_w & ~1u) : g.src_w;   // rounded down to even after the steps
  const uint32_t dsrc_h = g.src_h;
  constexpr uint32_t kPlaneOfGroup[3] = {0, 1, 3};   // C0 = plane 0, C1C2 = plane 1, C3 = plane 3
  PixelExtension result{};
  for (uint32_t group = 0; group < 3; ++group) {
    const uint32_t plane = kPlaneOfGroup[group];
    const bool chroma = plane == 1 || plane == 2;
    const uint32_t hsub = chroma ? g.hsub : 1, vsub = chroma ? g.vsub : 1;
    const int64_t step_x = luma_step_x / hsub, step_y = luma_step_y / vsub;
    const uint32_t psrc_w = dsrc_w / hsub, psrc_h = dsrc_h / vsub;
    const int64_t caf = (plane == 0 && g.yuv && luma_ca) ? int64_t{kPhaseUnity} : 0;   // step 2
    PixelExtensionGroup& e = result.group[group];
    // Step 3: horizontally the undecimated source width decides the class, vertically the plane's source height.
    const bool unity_x = !g.yuv && g.src_w == g.dst_w, up_x = g.dst_w >= g.src_w;
    const bool unity_y = !g.yuv && psrc_h == g.dst_h, up_y = g.dst_h >= psrc_h;
    plane_edges(unity_x, up_x, g.dst_w, step_x, psrc_w, caf, &e.left, &e.right);
    plane_edges(unity_y, up_y, g.dst_h, step_y, psrc_h, caf, &e.top, &e.bottom);
    e.roi_w = psrc_w;
    e.roi_h = psrc_h;
  }
  *out = result;
  return BlockError::None;
}

BlockError SsppScaler::setup_qseed2(const ScaleRequest& request, Qseed2FilterPolicy policy) {
  using namespace qseed2_reg;
  if ((pipe_.scaler != ScalerKind::Qseed2 && pipe_.scaler != ScalerKind::Rgb) || pipe_.scaler_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  if (pipe_.scaler == ScalerKind::Rgb && request.format != nullptr && request.format->yuv()) [[unlikely]] return BlockError::BadArgument;
  Qseed2Config c;
  const BlockError error = compute_qseed2(request, policy, &c);
  if (error != BlockError::None) [[unlikely]] return error;
  mdp_.write32(scaler(kComp03PhaseStepX), c.step_x[0]);
  mdp_.write32(scaler(kComp03PhaseStepY), c.step_y[0]);
  mdp_.write32(scaler(kComp12PhaseStepX), c.step_x[1]);
  mdp_.write32(scaler(kComp12PhaseStepY), c.step_y[1]);
  mdp_.write32(scaler(kComp03InitPhaseX), 0);
  mdp_.write32(scaler(kComp03InitPhaseY), 0);
  mdp_.write32(scaler(kComp12InitPhaseX), 0);
  mdp_.write32(scaler(kComp12InitPhaseY), 0);
  mdp_.write32(scaler(kScaleConfig), encode_qseed2_scale_config(c));
  return BlockError::None;
}

// --- CSC

BlockError SsppScaler::setup_csc(const PixelFormat& format) {
  const bool ten_bit = (pipe_.features & feature::kSsppCsc10Bit) != 0;
  return setup_csc(format, ten_bit ? csc_yuv_to_rgb_10bit() : csc_yuv_to_rgb_8bit());
}

BlockError SsppScaler::setup_csc(const PixelFormat& format, const CscMatrix& matrix) {
  const bool ten_bit = (pipe_.features & feature::kSsppCsc10Bit) != 0;
  const bool eight_bit = (pipe_.features & feature::kSsppCsc) != 0 && pipe_.scaler_base != 0;
  if (pipe_.csc_base == 0 || (!ten_bit && !eight_bit)) {
    if (format.yuv()) [[unlikely]] return BlockError::NoSuchBlock;
    return BlockError::None;   // an RGB pipe without a CSC: nothing to convert
  }
  const uint32_t block = pipe_.base + pipe_.csc_base;
  if (ten_bit) {
    if (format.yuv()) write_csc(mdp_, block + csc_reg::kCsc10MatrixOffset, matrix, CscPrecision::Bits10);
    const uint32_t mask = csc_reg::kCsc10Enable | csc_reg::kCsc10SourceYuv;
    mdp_.update32(block + csc_reg::kCsc10OpMode, mask, format.yuv() ? mask : 0u);
    return BlockError::None;
  }
  if (format.yuv()) write_csc(mdp_, block, matrix, CscPrecision::Bits8);
  mdp_.update32(scaler(qseed2_reg::kVigOpMode), csc_reg::kVigOpCscMask,
                format.yuv() ? csc_reg::kVigOpCscEnable | csc_reg::kVigOpCscSourceYuv : 0u);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
