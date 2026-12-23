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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

using table::Format;

// The shape of each framebuffer format: planes, subsampling, bytes per pixel and alpha. These are the DRM fourcc definitions the format names stand for
// (the document's table gives only the HVS code and order); same order as table::kFormats, checked below.
struct FormatShape {
  Format format;
  uint8_t planes, hsub, vsub;
  uint8_t cpp[3];
  bool alpha;
};
constexpr FormatShape kShapes[table::kFormatCount] = {
    {Format::Xrgb8888, 1, 1, 1, {4, 0, 0}, false},    {Format::Argb8888, 1, 1, 1, {4, 0, 0}, true},
    {Format::Abgr8888, 1, 1, 1, {4, 0, 0}, true},     {Format::Xbgr8888, 1, 1, 1, {4, 0, 0}, false},
    {Format::Rgb565, 1, 1, 1, {2, 0, 0}, false},      {Format::Bgr565, 1, 1, 1, {2, 0, 0}, false},
    {Format::Argb1555, 1, 1, 1, {2, 0, 0}, true},     {Format::Xrgb1555, 1, 1, 1, {2, 0, 0}, false},
    {Format::Rgb888, 1, 1, 1, {3, 0, 0}, false},      {Format::Bgr888, 1, 1, 1, {3, 0, 0}, false},
    {Format::Yuv422, 3, 2, 1, {1, 1, 1}, false},      {Format::Yvu422, 3, 2, 1, {1, 1, 1}, false},
    {Format::Yuv444, 3, 1, 1, {1, 1, 1}, false},      {Format::Yvu444, 3, 1, 1, {1, 1, 1}, false},
    {Format::Yuv420, 3, 2, 2, {1, 1, 1}, false},      {Format::Yvu420, 3, 2, 2, {1, 1, 1}, false},
    {Format::Nv12, 2, 2, 2, {1, 2, 0}, false},        {Format::Nv21, 2, 2, 2, {1, 2, 0}, false},
    {Format::Nv16, 2, 2, 1, {1, 2, 0}, false},        {Format::Nv61, 2, 2, 1, {1, 2, 0}, false},
    {Format::P030, 2, 2, 2, {0, 0, 0}, false},        {Format::Xrgb2101010, 1, 1, 1, {4, 0, 0}, false},
    {Format::Argb2101010, 1, 1, 1, {4, 0, 0}, true},  {Format::Abgr2101010, 1, 1, 1, {4, 0, 0}, true},
    {Format::Xbgr2101010, 1, 1, 1, {4, 0, 0}, false}, {Format::Rgb332, 1, 1, 1, {1, 0, 0}, false},
    {Format::Bgr233, 1, 1, 1, {1, 0, 0}, false},      {Format::Xrgb4444, 1, 1, 1, {2, 0, 0}, false},
    {Format::Argb4444, 1, 1, 1, {2, 0, 0}, true},     {Format::Xbgr4444, 1, 1, 1, {2, 0, 0}, false},
    {Format::Abgr4444, 1, 1, 1, {2, 0, 0}, true},     {Format::Bgrx4444, 1, 1, 1, {2, 0, 0}, false},
    {Format::Bgra4444, 1, 1, 1, {2, 0, 0}, true},     {Format::Rgbx4444, 1, 1, 1, {2, 0, 0}, false},
    {Format::Rgba4444, 1, 1, 1, {2, 0, 0}, true},
    // GEN6 16-bit containers: P01x one Y plane and one interleaved CbCr plane, S01x separate Y, Cb and Cr planes, all 4:2:0.
    {Format::P010, 2, 2, 2, {2, 4, 0}, false},        {Format::P012, 2, 2, 2, {2, 4, 0}, false},
    {Format::P016, 2, 2, 2, {2, 4, 0}, false},        {Format::S016, 3, 2, 2, {2, 2, 2}, false},
    {Format::S012, 3, 2, 2, {2, 2, 2}, false},        {Format::S010, 3, 2, 2, {2, 2, 2}, false},
};
constexpr bool shapes_match_formats() {
  for (uint32_t i = 0; i < table::kFormatCount; ++i)
    if (kShapes[i].format != table::kFormats[i].format || static_cast<uint32_t>(kShapes[i].format) != i) return false;
  return true;
}
static_assert(shapes_match_formats(), "kShapes must follow table::kFormats");

constexpr bool fits(reg::Field field, uint64_t value) { return value <= (uint64_t{field.mask()} >> field.shift); }
constexpr uint32_t frac16(uint32_t v) { return v & 0xffff; }
constexpr uint32_t round_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b / 2) / b); }
constexpr uint32_t ceil_div32(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }
constexpr uint32_t align_up(uint32_t value, uint32_t multiple) { return (value + multiple - 1) / multiple * multiple; }
constexpr uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }

// The number of source pixels an axis fetches (Downstream section 4, "source span"): ceil(end) - floor(start), start and size 16.16.
constexpr uint32_t source_span(uint32_t start, uint32_t size) {
  const uint64_t end = uint64_t{start} + size;
  return static_cast<uint32_t>(((end + 0xffff) >> 16) - (start >> 16));
}
// Mainline's edge adjustment (section 9): integer size, plus one for each fractional edge still inside the framebuffer.
constexpr uint32_t edge_adjusted(uint32_t start, uint32_t size, uint32_t fb_size) {
  const uint64_t limit = uint64_t{fb_size} << 16;
  const uint64_t end = uint64_t{start} + size;
  uint32_t pixels = size >> 16;
  pixels += (frac16(start) != 0) & (start < limit);
  pixels += ((end & 0xffff) != 0) & (end < limit);
  return pixels;
}

// Clips [pos, pos + size) against [0, limit) and cuts the source proportionally, from the far side of the source when reflected. False: nothing left.
bool clip_axis(int32_t pos, uint32_t size, uint32_t limit, uint32_t& src_start, uint32_t& src_size, bool reflect, uint32_t& out_pos,
               uint32_t& out_size) {
  const int64_t start = pos, end = int64_t{pos} + size;
  const int64_t clipped_start = start < 0 ? 0 : start;
  const int64_t clipped_end = end > int64_t{limit} ? int64_t{limit} : end;
  if (clipped_end <= clipped_start) return false;
  const uint64_t cut_before = static_cast<uint64_t>(clipped_start - start), cut_after = static_cast<uint64_t>(end - clipped_end);
  const uint32_t src_before = static_cast<uint32_t>(cut_before * src_size / size);
  const uint32_t src_after = static_cast<uint32_t>(cut_after * src_size / size);
  if (uint64_t{src_before} + src_after >= src_size) return false;
  src_start += reflect ? src_after : src_before;
  src_size -= src_before + src_after;
  out_pos = static_cast<uint32_t>(clipped_start);
  out_size = static_cast<uint32_t>(clipped_end - clipped_start);
  return true;
}

uint32_t csc_word(uint32_t index, ColorEncoding encoding, ColorRange range) {
  static constexpr uint32_t kCsc[2][3][3] = {
      {{reg::kScalerCsc0ItrR6015, reg::kScalerCsc1ItrR6015, reg::kScalerCsc2ItrR6015},
       {reg::kScalerCsc0ItrR7093, reg::kScalerCsc1ItrR7093, reg::kScalerCsc2ItrR7093},
       {reg::kScalerCsc0ItrR2020, reg::kScalerCsc1ItrR2020, reg::kScalerCsc2ItrR2020}},
      {{reg::kScalerCsc0JpegJfif, reg::kScalerCsc1JpegJfif, reg::kScalerCsc2JpegJfif},
       {reg::kScalerCsc0ItrR7093Fr, reg::kScalerCsc1ItrR7093Fr, reg::kScalerCsc2ItrR7093Fr},
       {reg::kScalerCsc0ItrR2020Fr, reg::kScalerCsc1ItrR2020Fr, reg::kScalerCsc2ItrR2020Fr}},
  };
  return kCsc[static_cast<uint32_t>(range)][static_cast<uint32_t>(encoding)][index];
}

struct Writer {
  PlaneEntry& entry;
  bool overflow = false;
  uint8_t put(uint32_t word) {
    if (entry.count >= kMaxEntryWords) [[unlikely]] {
      overflow = true;
      return kNoWord;
    }
    entry.words[entry.count] = word;
    return entry.count++;
  }
};

// The alpha mode of 10.1: FIXED without per-pixel alpha or with blending "none"; PIPELINE | PREMULT for premultiplied; PIPELINE for coverage.
struct AlphaBits {
  uint32_t mode;
  bool premult;
  bool mix;
};
AlphaBits alpha_bits(const PlanePlan& plan) {
  const bool has_alpha = plan.format.has_alpha;
  AlphaBits bits{reg::kScalerPos2AlphaModePipeline, false, false};
  if (!has_alpha || plan.blend == BlendMode::None) bits.mode = reg::kScalerPos2AlphaModeFixed;
  else bits.premult = plan.blend == BlendMode::Premultiplied;
  bits.mix = plan.alpha != kOpaque && has_alpha;
  return bits;
}

// The scaling words of one channel in the document's order: H-PPF, V-PPF + context, H-TPZ (2), V-TPZ (2) + context.
void put_channel_scaling(Writer& w, const PlanePlan& plan, uint32_t c) {
  if (plan.x[c] == Filter::Ppf) (void)w.put(plan.ppf[c][0]);
  if (plan.y[c] == Filter::Ppf) {
    (void)w.put(plan.ppf[c][1]);
    (void)w.put(kContextWord);
  }
  if (plan.x[c] == Filter::Tpz) {
    (void)w.put(plan.tpz[c][0].scale_word);
    (void)w.put(plan.tpz[c][0].recip_word);
  }
  if (plan.y[c] == Filter::Tpz) {
    (void)w.put(plan.tpz[c][1].scale_word);
    (void)w.put(plan.tpz[c][1].recip_word);
    (void)w.put(kContextWord);
  }
}

// LBM word, scaling words and PPF kernel words, shared by all generations (GEN6 calls it only when the plane is not unity or is YUV).
void put_scaling_tail(Writer& w, PlaneEntry& entry, const PlanePlan& plan, const KernelWords& kernels) {
  if (plan_scales_vertically(plan)) entry.lbm = w.put(0);
  if (plan_scales(plan)) {
    if (plan.format.planes > 1) put_channel_scaling(w, plan, 1);
    put_channel_scaling(w, plan, 0);
  }
  if (plan_uses_ppf(plan)) {
    const uint32_t kernel = plan.nearest && kernels.nearest_kernel ? *kernels.nearest_kernel : kernels.default_kernel;
    for (uint32_t i = 0; i < 4; ++i) (void)w.put(reg::kScalerPpfKernelOffset.place(kernel));
  }
}

uint32_t scl_fields(const PlanePlan& plan, reg::Field scl0, reg::Field scl1) {
  const uint32_t luma = scl_code(plan.x[0], plan.y[0]);
  const uint32_t chroma = plan.format.planes > 1 ? scl_code(plan.x[1], plan.y[1]) : luma;
  return scl0.place(chroma) | scl1.place(luma);
}

bool build_gen45(const ChipInfo& chip, const KernelWords& kernels, const PlanePlan& plan, PlaneEntry& entry) {
  const bool gen5 = chip.generation == Generation::Gen5;
  Writer w{entry};
  (void)w.put(0);   // CTL0, filled last
  const AlphaBits alpha = alpha_bits(plan);
  if (gen5) {
    entry.pos0 = w.put((plan.reflect_y ? reg::kScaler5Pos0Vflip : 0) | reg::kScaler5Pos0StartY.place(plan.crtc_y) |
                       (plan.reflect_x ? reg::kScaler5Pos0Hflip : 0) | reg::kScaler5Pos0StartX.place(plan.crtc_x));
    (void)w.put(reg::kScaler5Ctl2AlphaMode.place(alpha.mode) | (alpha.premult ? reg::kScaler5Ctl2AlphaPremult : 0) |
                (alpha.mix ? reg::kScaler5Ctl2AlphaMix : 0) | reg::kScaler5Ctl2Alpha.place(plan.alpha >> 4));
    if (!plan.unity) (void)w.put(reg::kScaler5Pos1SclHeight.place(plan.crtc_h) | reg::kScaler5Pos1SclWidth.place(plan.crtc_w));
    entry.pos2 = w.put(reg::kScaler5Pos2Height.place(plan.height) | reg::kScaler5Pos2Width.place(plan.pos2_width));
  } else {
    entry.pos0 = w.put(reg::kScalerPos0FixedAlpha.place(plan.alpha >> 8) | reg::kScalerPos0StartY.place(plan.crtc_y) |
                       reg::kScalerPos0StartX.place(plan.crtc_x));
    if (!plan.unity) (void)w.put(reg::kScalerPos1SclHeight.place(plan.crtc_h) | reg::kScalerPos1SclWidth.place(plan.crtc_w));
    entry.pos2 = w.put(reg::kScalerPos2AlphaMode.place(alpha.mode) | (alpha.premult ? reg::kScalerPos2AlphaPremult : 0) |
                       (alpha.mix ? reg::kScalerPos2AlphaMix : 0) | reg::kScalerPos2Height.place(plan.height) |
                       reg::kScalerPos2Width.place(plan.pos2_width));
  }
  (void)w.put(kContextWord);   // POS3
  const uint32_t planes = plan.format.planes;
  for (uint32_t i = 0; i < planes; ++i) entry.pointer[i] = w.put(static_cast<uint32_t>(plan.pointer[i]));
  entry.ptr0 = entry.pointer[0];
  entry.pointers = static_cast<uint8_t>(planes);
  for (uint32_t i = 0; i < planes; ++i) (void)w.put(kContextWord);
  for (uint32_t i = 0; i < planes; ++i) (void)w.put(plan.pitch_word[i]);
  if (plan.format.yuv)
    for (uint32_t i = 0; i < 3; ++i) (void)w.put(csc_word(i, plan.encoding, plan.range));
  put_scaling_tail(w, entry, plan, kernels);
  if (w.overflow) [[unlikely]] return false;

  uint32_t ctl0 = reg::kScalerCtl0Valid | reg::kScalerCtl0Size.place(entry.count) | reg::kScalerCtl0Tiling.place(plan.tiling) |
                  reg::kScalerCtl0Order.place(plan.format.order) | scl_fields(plan, reg::kScalerCtl0Scl0, reg::kScalerCtl0Scl1);
  if (gen5) {
    ctl0 |= reg::kScaler5Ctl0AlphaExpand | reg::kScaler5Ctl0RgbExpand | (plan.unity ? reg::kScaler5Ctl0Unity : 0) |
            reg::kScaler5Ctl0PixelFormat.place(static_cast<uint32_t>(plan.format.hvs));
  } else {
    ctl0 |= (plan.reflect_x ? reg::kScalerCtl0Hflip : 0) | (plan.reflect_y ? reg::kScalerCtl0Vflip : 0) |
            reg::kScalerCtl0RgbaExpand.place(reg::kScalerCtl0RgbaExpandRound) | (plan.unity ? reg::kScalerCtl0Unity : 0) |
            reg::kScalerCtl0PixelFormat.place(static_cast<uint32_t>(plan.format.hvs));
  }
  entry.words[0] = ctl0;
  return true;
}

bool build_gen6(const ChipInfo& chip, const KernelWords& kernels, const PlanePlan& plan, PlaneEntry& entry, PlaneRules rules) {
  const bool d0 = chip.chip == Chip::Bcm2712D0;
  Writer w{entry};
  (void)w.put(0);   // CTL0, filled last
  entry.pos0 = w.put(reg::kScaler6Pos0StartY.place(plan.crtc_y) | (plan.reflect_x ? reg::kScaler6Pos0Hflip : 0) |
                     reg::kScaler6Pos0StartX.place(plan.crtc_x));
  const AlphaBits alpha = alpha_bits(plan);
  uint32_t ctl2 = (alpha.mix ? reg::kScaler6Ctl2AlphaMix : 0) | reg::kScaler6Ctl2Alpha.place(plan.alpha >> 4);
  if (d0) {
    // D0 has no ALPHA_MODE: only PREMULT, for premultiplied blending (Downstream: and only when the format has alpha).
    const bool premult = plan.blend == BlendMode::Premultiplied && (rules == PlaneRules::Mainline || plan.format.has_alpha);
    ctl2 |= premult ? reg::kScaler6Ctl2AlphaPremult : 0;
  } else {
    ctl2 |= reg::kScaler6Ctl2AlphaMode.place(alpha.mode) | (alpha.premult ? reg::kScaler6Ctl2AlphaPremult : 0);
  }
  if (plan.format.yuv) {
    const uint32_t matrix = static_cast<uint32_t>(plan.encoding) + 3 * static_cast<uint32_t>(plan.range);
    ctl2 |= d0 ? (reg::kScaler6dCtl2CscEnable | reg::kScaler6dCtl2BrcmCfcControl.place(matrix))
               : (reg::kScaler6cCtl2CscEnable | reg::kScaler6cCtl2BrcmCfcControl.place(matrix));
  }
  (void)w.put(ctl2);
  if (!plan.unity) (void)w.put(reg::kScaler6Pos1SclLines.place(plan.crtc_h - 1) | reg::kScaler6Pos1SclWidth.place(plan.crtc_w - 1));
  entry.pos2 = w.put(reg::kScaler6Pos2SrcLines.place(plan.height - 1) | reg::kScaler6Pos2SrcWidth.place(plan.pos2_width - 1));
  (void)w.put(kContextWord);   // POS3
  const uint32_t planes = plan.format.planes;
  for (uint32_t i = 0; i < planes; ++i) {
    entry.pointer[i] = w.put((plan.reflect_y ? reg::kScaler6Ptr0Vflip : 0) |
                             reg::kScaler6Ptr0UpperAddr.place(static_cast<uint32_t>(plan.pointer[i] >> 32)));
    (void)w.put(static_cast<uint32_t>(plan.pointer[i]));
    (void)w.put(plan.pitch_word[i]);
  }
  entry.ptr0 = entry.pointer[0];
  entry.pointers = static_cast<uint8_t>(planes);
  if (!plan.unity || plan.format.yuv) put_scaling_tail(w, entry, plan, kernels);
  (void)w.put(reg::kScaler6Ctl0End);   // the trailing word, counted in NEXT
  if (w.overflow) [[unlikely]] return false;

  const bool fixed_alpha = !plan.format.has_alpha || plan.blend == BlendMode::None;
  entry.words[0] = reg::kScaler6Ctl0Valid | reg::kScaler6Ctl0Next.place(entry.count) | reg::kScaler6Ctl0AddrMode.place(plan.tiling) |
                   (d0 && fixed_alpha ? reg::kScaler6Ctl0AlphaMask.place(reg::kScaler6dCtl0AlphaMaskFixed) : 0) |
                   (plan.unity ? reg::kScaler6Ctl0Unity : 0) | reg::kScaler6Ctl0Orderrgba.place(plan.format.order) |
                   scl_fields(plan, reg::kScaler6Ctl0Scl0Mode, reg::kScaler6Ctl0Scl1Mode) |
                   reg::kScaler6Ctl0PixelFormat.place(static_cast<uint32_t>(plan.format.hvs));
  return true;
}

// Source offsets and pitch words for the layout (section 9, "Source origin"). `x`, `y` are the integer source origin (y already moved to the last line
// for a vertical reflection), `width` the integer source width before the edge adjustment.
PlaneError layout_offsets(const ChipInfo& chip, PlaneRules rules, const PlaneState& state, PlanePlan& plan, uint32_t x, uint32_t y, uint32_t width) {
  const FormatInfo& f = plan.format;
  const bool gen6 = chip.generation == Generation::Gen6;
  const uint32_t vds = plan.vds;
  for (uint32_t i = 0; i < f.planes; ++i) plan.pointer[i] = state.address[i];
  switch (plan.layout) {
    case Layout::Linear: {
      for (uint32_t i = 0; i < f.planes; ++i) {
        const uint32_t sub_y = i ? f.vsub : 1, sub_x = i ? f.hsub : 1;
        plan.pointer[i] += uint64_t{y / sub_y} * state.pitch[i] + uint64_t{x / sub_x} * f.cpp[i];
        const uint64_t pitch = uint64_t{state.pitch[i]} * vds;
        if (!fits(gen6 ? reg::kScaler6Ptr2Pitch : reg::kScalerSrcPitch, pitch)) [[unlikely]] return PlaneError::BadPitch;
        plan.pitch_word[i] = static_cast<uint32_t>(pitch);
      }
      plan.tiling = gen6 ? reg::kScaler6Ctl0AddrModeLinear : reg::kScalerCtl0TilingLinear;
      return PlaneError::Ok;
    }
    case Layout::TFormat: {
      const uint32_t pitch = state.pitch[0];
      const uint32_t tile_w_shift = f.cpp[0] == 2 ? 6 : 5;
      const uint32_t tile_w_mask = (1u << tile_w_shift) - 1;
      const uint32_t tile_h_mask = 63;
      const uint32_t tiles_w = pitch >> 7;
      const uint32_t tiles_l = x >> tile_w_shift;
      if (tiles_l >= tiles_w || !fits(reg::kScalerPitch0TileWidthR, tiles_w)) [[unlikely]] return PlaneError::BadPitch;
      const uint32_t tiles_r = tiles_w - tiles_l;
      const uint32_t tiles_t = y >> 5;
      const uint32_t tile_y = (y >> 4) & 1;
      const uint32_t subtile_y = (y >> 2) & 3;
      const uint32_t utile_y = y & 3;
      const uint32_t x_off = x & tile_w_mask;
      uint32_t y_off = y & tile_h_mask;
      uint32_t pitch0 = 0;
      if (plan.reflect_y) {
        y_off = tile_h_mask - y_off;
        pitch0 = reg::kScalerPitch0TileLineDir;
      }
      pitch0 |= reg::kScalerPitch0SinkPix.place(x_off) | reg::kScalerPitch0TileYOffset.place(y_off) | reg::kScalerPitch0TileWidthL.place(tiles_l) |
                reg::kScalerPitch0TileWidthR.place(tiles_r);
      uint64_t offset = uint64_t{tiles_t} * (uint64_t{tiles_w} << 12) + (subtile_y << 8) + (utile_y << 4);
      if (tiles_t & 1) {
        pitch0 |= reg::kScalerPitch0TileInitialLineDir;
        offset += uint64_t{tiles_w - tiles_l} << 12;
        offset -= uint64_t{1 + (tile_y == 0 ? 1u : 0u)} << 10;
      } else {
        offset += (uint64_t{tiles_l} << 12) + (tile_y << 10);
      }
      plan.pointer[0] += offset;
      plan.pitch_word[0] = pitch0;
      plan.tiling = reg::kScalerCtl0Tiling256bOrT;
      return PlaneError::Ok;
    }
    case Layout::Sand64:
    case Layout::Sand128:
    case Layout::Sand256: {
      const uint32_t tile_w = plan.layout == Layout::Sand64 ? 64 : (plan.layout == Layout::Sand128 ? 128 : 256);
      const uint64_t param = state.sand_height;
      const bool p030 = f.format == Format::P030;
      uint32_t pix_per_tile = 0, x_off_luma = 0;
      if (p030) {
        const uint32_t r = x % 96;
        x_off_luma = (gen6 && rules == PlaneRules::Downstream) ? (r / 24) * 32 + r % 24 : (r / 12) * 16 + r % 12;
        pix_per_tile = 96;
      } else {
        pix_per_tile = tile_w / f.cpp[0];
      }
      for (uint32_t i = 0; i < f.planes; ++i) {
        const uint32_t x_off = p030 ? x_off_luma : (x % pix_per_tile) / (i ? f.hsub : 1) * f.cpp[i];
        uint64_t offset = param * tile_w * (x / pix_per_tile);
        offset += uint64_t{y / (i ? f.vsub : 1)} * tile_w;
        offset += x_off & ~(i ? 1u : 0u);
        plan.pointer[i] += offset;
      }
      if (gen6) {
        const uint32_t cpw = p030 ? 24 : 32;
        const uint32_t fetch_count = ceil_div32(uint64_t{width} + x % cpw, cpw);
        if (fetch_count == 0 || !fits(reg::kScaler6Ptr2FetchCount, fetch_count - 1) || !fits(reg::kScaler6Ptr2Pitch, param)) [[unlikely]]
          return PlaneError::BadPitch;
        uint32_t ptr2 = reg::kScaler6Ptr2Pitch.place(static_cast<uint32_t>(param)) | reg::kScaler6Ptr2FetchCount.place(fetch_count - 1);
        // LSKIP: Vc4Display.Downstream.md section 1 gives [31:29]; the register companion's [26:24] overlaps FETCH_COUNT (status file).
        ptr2 |= (vds - 1) << 29;
        for (uint32_t i = 0; i < f.planes; ++i) plan.pitch_word[i] = ptr2;
        plan.tiling = plan.layout == Layout::Sand128 ? reg::kScaler6Ctl0AddrMode128b : reg::kScaler6Ctl0AddrMode256b;
      } else {
        const uint32_t word = reg::kScalerTileHeight.place(static_cast<uint32_t>(param)) | reg::kScalerTileSkip0.place(vds - 1);
        for (uint32_t i = 0; i < f.planes; ++i) plan.pitch_word[i] = word;
        plan.tiling = plan.layout == Layout::Sand64 ? reg::kScalerCtl0Tiling64b
                      : plan.layout == Layout::Sand128 ? reg::kScalerCtl0Tiling128b : reg::kScalerCtl0Tiling256bOrT;
      }
      return PlaneError::Ok;
    }
    case Layout::Uif: break;
  }
  return PlaneError::BadLayout;
}

PlaneError check_layout(const ChipInfo& chip, const PlaneState& state, const FormatInfo& f) {
  const bool gen6 = chip.generation == Generation::Gen6;
  const bool nv12 = f.format == Format::Nv12 || f.format == Format::Nv21;
  const bool p030 = f.format == Format::P030;
  switch (state.layout) {
    case Layout::Linear: return p030 ? PlaneError::BadLayout : PlaneError::Ok;
    case Layout::TFormat:
      return (!gen6 && f.planes == 1 && (f.cpp[0] == 2 || f.cpp[0] == 4)) ? PlaneError::Ok : PlaneError::BadLayout;
    case Layout::Sand64:
      if (gen6 || !nv12) return PlaneError::BadLayout;
      break;
    case Layout::Sand128:
      if (!nv12 && !p030) return PlaneError::BadLayout;
      break;
    case Layout::Sand256:
      if (!nv12) return PlaneError::BadLayout;
      break;
    case Layout::Uif: return PlaneError::BadLayout;   // GEN6 has the address mode, but no source describes its use for scanout
  }
  if (state.sand_height == 0 || !fits(reg::kScalerTileHeight, state.sand_height)) [[unlikely]] return PlaneError::BadSandHeight;
  return PlaneError::Ok;
}

}  // namespace

const char* plane_error_name(PlaneError error) {
  switch (error) {
    case PlaneError::Ok: return "ok";
    case PlaneError::BadFormat: return "format not supported";
    case PlaneError::BadLayout: return "layout not supported for the format";
    case PlaneError::BadSandHeight: return "SAND column height out of range";
    case PlaneError::BadFramebuffer: return "bad framebuffer";
    case PlaneError::BadPitch: return "pitch does not fit";
    case PlaneError::BadMargins: return "TV margins leave no picture";
    case PlaneError::SourceTooSmall: return "source smaller than a chroma sample";
    case PlaneError::ScaleTooLarge: return "down-scale too strong";
    case PlaneError::BadPosition: return "position or size does not fit";
    case PlaneError::BadCrtc: return "CRTC has no size";
  }
  return "unknown";
}

Optional<FormatInfo> format_info(table::Format format, Generation generation) {
  const uint32_t index = static_cast<uint32_t>(format);
  if (index >= table::kFormatCount) [[unlikely]] return {};
  const table::FormatEntry& entry = table::kFormats[index];
  const FormatShape& shape = kShapes[index];
  if (generation == Generation::Gen4 && entry.order_gen4 < 0) return {};
  if (entry.gen6_only && generation != Generation::Gen6) return {};
  FormatInfo info{};
  info.format = format;
  info.hvs = entry.hvs;
  info.order = generation == Generation::Gen4 ? static_cast<uint8_t>(entry.order_gen4) : entry.order_gen5;
  info.planes = shape.planes;
  info.hsub = shape.hsub;
  info.vsub = shape.vsub;
  for (uint32_t i = 0; i < kMaxFbPlanes; ++i) info.cpp[i] = shape.cpp[i];
  info.has_alpha = shape.alpha;
  info.yuv = shape.planes > 1;
  return info;
}

Filter scaling_mode(uint32_t src, uint32_t dst) {
  const uint32_t whole = src >> 16;
  if (dst == whole) return Filter::None;
  if (uint64_t{3} * dst >= uint64_t{2} * whole) return Filter::Ppf;
  return Filter::Tpz;
}

uint32_t scl_code(Filter h, Filter v) {
  // Indexed [h][v] with None 0, Ppf 1, Tpz 2.
  static constexpr uint8_t kCodes[3][3] = {
      {reg::kScalerCtl0SclHPpfVPpf, reg::kScalerCtl0SclHNoneVPpf, reg::kScalerCtl0SclHNoneVTpz},
      {reg::kScalerCtl0SclHPpfVNone, reg::kScalerCtl0SclHPpfVPpf, reg::kScalerCtl0SclHPpfVTpz},
      {reg::kScalerCtl0SclHTpzVNone, reg::kScalerCtl0SclHTpzVPpf, reg::kScalerCtl0SclHTpzVTpz},
  };
  return kCodes[static_cast<uint32_t>(h)][static_cast<uint32_t>(v)];
}

uint32_t ppf_word(PlaneRules rules, uint32_t src, uint32_t dst, uint32_t xy, bool chroma, bool subsampled, uint32_t siting, bool nearest) {
  if (dst == 0) [[unlikely]] return 0;
  uint32_t scale = static_cast<uint32_t>(uint64_t{src} / dst);
  if (!chroma) scale &= ~1u;
  int32_t offset = 0;
  if (rules == PlaneRules::Mainline) {
    offset = chroma ? (static_cast<int32_t>((xy & 0x1ffff) >> 10) >> 1) - 16 : static_cast<int32_t>((xy & 0xffff) >> 10) - 32;
  } else {
    const uint32_t sub_shift = subsampled ? 1 : 0;
    const uint32_t site = subsampled ? siting : 0;
    offset = static_cast<int32_t>((xy & ((0x10000u << sub_shift) - 1)) >> 10) - static_cast<int32_t>(site >> 10) - 32;
    offset >>= sub_shift;   // arithmetic shift (C++20)
    offset += static_cast<int32_t>(scale >> 11);
  }
  const int64_t offset2 = (int64_t{src} - int64_t{dst} * scale) >> 10;
  int64_t phase = offset + (offset2 >> 1);
  phase = phase > 63 ? 63 : phase;
  const uint32_t iphase = static_cast<uint32_t>(phase) & 0x7f;
  uint32_t word = reg::kScalerPpfAgc | reg::kScalerPpfScale.place(scale) | reg::kScalerPpfIphase.place(iphase);
  if (rules == PlaneRules::Downstream && nearest) word |= reg::kScalerPpfNointerp;
  return word;
}

Optional<TpzWords> tpz_words(PlaneRules rules, uint32_t src, uint32_t dst) {
  if (dst == 0) [[unlikely]] return {};
  const uint64_t scale = uint64_t{src} / dst;
  if (rules == PlaneRules::Downstream && scale < 0x10000) return TpzWords{reg::kScalerTpz0Scale.place(0x10001), reg::kScalerTpz1Recip.place(0xffff)};
  if (scale == 0 || !fits(reg::kScalerTpz0Scale, scale)) [[unlikely]] return {};
  const uint32_t recip = static_cast<uint32_t>(0xffffffffu / scale);
  return TpzWords{reg::kScalerTpz0Scale.place(static_cast<uint32_t>(scale)) | reg::kScalerTpz0Iphase.place(0), reg::kScalerTpz1Recip.place(recip)};
}

bool plan_scales(const PlanePlan& plan) {
  const uint32_t channels = plan.format.planes > 1 ? 2 : 1;
  bool any = false;
  for (uint32_t c = 0; c < channels; ++c) any |= (plan.x[c] != Filter::None) | (plan.y[c] != Filter::None);
  return any;
}
bool plan_scales_vertically(const PlanePlan& plan) {
  const uint32_t channels = plan.format.planes > 1 ? 2 : 1;
  bool any = false;
  for (uint32_t c = 0; c < channels; ++c) any |= plan.y[c] != Filter::None;
  return any;
}
bool plan_uses_ppf(const PlanePlan& plan) {
  const uint32_t channels = plan.format.planes > 1 ? 2 : 1;
  bool any = false;
  for (uint32_t c = 0; c < channels; ++c) any |= (plan.x[c] == Filter::Ppf) | (plan.y[c] == Filter::Ppf);
  return any;
}

PlaneError plan_plane(const ChipInfo& chip, PlaneRules rules, const PlaneState& state, const CrtcGeometry& crtc, PlanePlan& out) {
  out = PlanePlan{};
  const bool gen6 = chip.generation == Generation::Gen6;
  const bool downstream = rules == PlaneRules::Downstream;
  const Optional<FormatInfo> info = format_info(state.format, chip.generation);
  if (!info) [[unlikely]] return PlaneError::BadFormat;
  const FormatInfo& f = *info;
  if (const PlaneError e = check_layout(chip, state, f); e != PlaneError::Ok) [[unlikely]] return e;
  if (crtc.hdisplay == 0 || crtc.vdisplay == 0) [[unlikely]] return PlaneError::BadCrtc;
  if (state.fb_width == 0 || state.fb_height == 0 || state.fb_width > chip.max_fb_width || state.fb_height > chip.max_fb_height) [[unlikely]]
    return PlaneError::BadFramebuffer;
  for (uint32_t i = 0; i < f.planes; ++i)
    if (state.pitch[i] == 0) [[unlikely]] return PlaneError::BadFramebuffer;
  if (uint64_t{state.src_x} + state.src_w > (uint64_t{state.fb_width} << 16) || uint64_t{state.src_y} + state.src_h > (uint64_t{state.fb_height} << 16))
    [[unlikely]] return PlaneError::BadFramebuffer;

  out.format = f;
  out.rules = rules;
  out.layout = state.layout;
  out.alpha = state.alpha;
  out.blend = state.blend;
  out.reflect_x = state.reflect_x;
  out.reflect_y = state.reflect_y;
  out.encoding = state.encoding;
  out.range = state.range;
  out.nearest = downstream && state.filter == ScalingFilter::Nearest;

  // Empty planes produce nothing (10.4).
  if (state.src_w == 0 || state.src_h == 0 || state.crtc_w == 0 || state.crtc_h == 0) return PlaneError::Ok;

  // Clip the destination to the CRTC and cut the source to match.
  uint32_t src_x = state.src_x, src_y = state.src_y, src_w = state.src_w, src_h = state.src_h;
  uint32_t crtc_x = 0, crtc_y = 0, crtc_w = 0, crtc_h = 0;
  if (!clip_axis(state.crtc_x, state.crtc_w, crtc.hdisplay, src_x, src_w, state.reflect_x, crtc_x, crtc_w) ||
      !clip_axis(state.crtc_y, state.crtc_h, crtc.vdisplay, src_y, src_h, state.reflect_y, crtc_y, crtc_h))
    return PlaneError::Ok;   // off screen

  // TV margins (10.4).
  if (crtc.margin_left | crtc.margin_right | crtc.margin_top | crtc.margin_bottom) {
    const uint64_t lr = uint64_t{crtc.margin_left} + crtc.margin_right, tb = uint64_t{crtc.margin_top} + crtc.margin_bottom;
    if (lr >= crtc.hdisplay || tb >= crtc.vdisplay) [[unlikely]] return PlaneError::BadMargins;
    const uint32_t adj_w = crtc.hdisplay - static_cast<uint32_t>(lr), adj_h = crtc.vdisplay - static_cast<uint32_t>(tb);
    crtc_x = min32(round_div(uint64_t{crtc_x} * adj_w, crtc.hdisplay) + crtc.margin_left, crtc.hdisplay - crtc.margin_right);
    crtc_y = min32(round_div(uint64_t{crtc_y} * adj_h, crtc.vdisplay) + crtc.margin_top, crtc.vdisplay - crtc.margin_bottom);
    crtc_w = round_div(uint64_t{crtc_w} * adj_w, crtc.hdisplay);
    crtc_h = round_div(uint64_t{crtc_h} * adj_h, crtc.vdisplay);
    if (crtc_w == 0 || crtc_h == 0) [[unlikely]] return PlaneError::BadMargins;
  }

  if (downstream && ((src_w >> 16) < f.hsub || (src_h >> 16) < f.vsub)) [[unlikely]] return PlaneError::SourceTooSmall;

  out.crtc_x = crtc_x;
  out.crtc_y = crtc_y;
  out.crtc_w = crtc_w;
  out.crtc_h = crtc_h;
  out.src_x = src_x;
  out.src_y = src_y;
  out.src_w[0] = src_w;
  out.src_h[0] = src_h;
  out.src_w[1] = src_w / f.hsub;
  out.src_h[1] = src_h / f.vsub;

  // Scaling modes (10.4 and Downstream section 4).
  const bool yuv = f.planes > 1;
  const bool frac_x = frac16(src_x) != 0, frac_y = frac16(src_y) != 0;
  const uint32_t channels = yuv ? 2 : 1;
  out.x[0] = scaling_mode(src_w, crtc_w);
  out.y[0] = scaling_mode(src_h, crtc_h);
  if (downstream) {
    if (frac_x && out.x[0] == Filter::None) out.x[0] = Filter::Ppf;
    if (frac_y && out.y[0] == Filter::None) out.y[0] = Filter::Ppf;
  }
  if (yuv) {
    out.x[1] = scaling_mode(out.src_w[1], crtc_w);
    out.y[1] = scaling_mode(out.src_h[1], crtc_h);
    if (out.x[1] == Filter::None) out.x[1] = Filter::Ppf;
    if (out.y[1] == Filter::None) out.y[1] = Filter::Ppf;
    if (downstream && chip.generation == Generation::Gen4) {
      // A chroma PPF down-scale of exactly 1.5 places chroma wrongly: TPZ instead.
      if (out.x[1] == Filter::Ppf && uint64_t{out.src_w[1]} * 2 == (uint64_t{crtc_w} * 3) << 16) out.x[1] = Filter::Tpz;
      if (out.y[1] == Filter::Ppf && uint64_t{out.src_h[1]} * 2 == (uint64_t{crtc_h} * 3) << 16) out.y[1] = Filter::Tpz;
    }
  }
  if (downstream) {
    // A TPZ that would up-scale, on a YUV plane or from a fractional start, becomes PPF.
    for (uint32_t c = 0; c < channels; ++c) {
      if (out.x[c] == Filter::Tpz && out.src_w[c] < (uint64_t{crtc_w} << 16) && (yuv || frac_x)) out.x[c] = Filter::Ppf;
      if (out.y[c] == Filter::Tpz && out.src_h[c] < (uint64_t{crtc_h} << 16) && (yuv || frac_y)) out.y[c] = Filter::Ppf;
    }
  }
  out.unity = out.x[0] == Filter::None && out.y[0] == Filter::None;
  if (gen6 && downstream && is_yuv444(f.format) && out.unity) {
    // GEN6 YUV444 at unity still needs channel 0's scaler: PPF with nearest-neighbour sampling.
    out.x[0] = out.y[0] = Filter::Ppf;
    out.unity = false;
    out.fixed_kernel_needed = true;
  }

  // Fetched size.
  const uint32_t int_w = src_w >> 16, int_h = src_h >> 16;
  if (downstream) {
    out.width = source_span(src_x, src_w);
    out.height = source_span(src_y, src_h);
  } else {
    out.width = edge_adjusted(src_x, src_w, state.fb_width);
    out.height = edge_adjusted(src_y, src_h, state.fb_height);
  }
  if (out.width == 0 || out.height == 0) [[unlikely]] return PlaneError::BadFramebuffer;

  // Vertical decimation (Downstream).
  if (downstream && out.y[0] == Filter::Tpz) {
    uint32_t vds = static_cast<uint32_t>(((uint64_t{src_h} / (uint64_t{crtc_h} * 3)) >> 16) + 1);
    uint32_t limit = 1;
    if (state.layout == Layout::Linear) {
      uint32_t max_pitch = 0;
      for (uint32_t i = 0; i < f.planes; ++i) max_pitch = max32(max_pitch, state.pitch[i]);
      limit = (gen6 ? 0x1ffffu : 0xffffu) / max_pitch;
    } else if (state.layout == Layout::Sand64 || state.layout == Layout::Sand128 || state.layout == Layout::Sand256) {
      limit = 8;
    }
    vds = min32(vds, limit);
    if (yuv) vds = min32(vds, static_cast<uint32_t>((uint64_t{out.src_h[1]} / crtc_h) >> 16));
    out.vds = max32(vds, 1);
    out.height /= out.vds;
    if (out.height == 0) [[unlikely]] return PlaneError::BadFramebuffer;
  }

  // POS2 width: doubled for the three-plane 4:4:4 formats.
  out.pos2_width = is_yuv444(f.format) ? out.width * 2 : out.width;

  // Field limits of the generation.
  const bool gen5 = chip.generation == Generation::Gen5;
  const reg::Field start_x = gen6 ? reg::kScaler6Pos0StartX : gen5 ? reg::kScaler5Pos0StartX : reg::kScalerPos0StartX;
  const reg::Field start_y = gen6 ? reg::kScaler6Pos0StartY : gen5 ? reg::kScaler5Pos0StartY : reg::kScalerPos0StartY;
  const reg::Field scl_w = gen6 ? reg::kScaler6Pos1SclWidth : gen5 ? reg::kScaler5Pos1SclWidth : reg::kScalerPos1SclWidth;
  const reg::Field scl_h = gen6 ? reg::kScaler6Pos1SclLines : gen5 ? reg::kScaler5Pos1SclHeight : reg::kScalerPos1SclHeight;
  const reg::Field src_wf = gen6 ? reg::kScaler6Pos2SrcWidth : gen5 ? reg::kScaler5Pos2Width : reg::kScalerPos2Width;
  const reg::Field src_hf = gen6 ? reg::kScaler6Pos2SrcLines : gen5 ? reg::kScaler5Pos2Height : reg::kScalerPos2Height;
  const uint32_t minus = gen6 ? 1 : 0;
  if (!fits(start_x, crtc_x) || !fits(start_y, crtc_y) || !fits(scl_w, crtc_w - minus) || !fits(scl_h, crtc_h - minus) ||
      !fits(src_wf, out.pos2_width - minus) || !fits(src_hf, out.height - minus)) [[unlikely]]
    return PlaneError::BadPosition;

  // Source offsets and pitch words.
  const uint32_t x = src_x >> 16;
  uint32_t y = src_y >> 16;
  if (state.reflect_y) y += int_h - 1;
  if (const PlaneError e = layout_offsets(chip, rules, state, out, x, y, int_w); e != PlaneError::Ok) [[unlikely]] return e;
  for (uint32_t i = 0; i < f.planes; ++i)
    if (out.pointer[i] > (gen6 ? 0xffffffffffull : 0xffffffffull)) [[unlikely]] return PlaneError::BadPosition;
  out.source_offset = static_cast<uint32_t>(out.pointer[0] - state.address[0]);

  // Scaling words of every channel and axis in use.
  for (uint32_t c = 0; c < channels; ++c) {
    const bool chroma = c == 1;
    const uint32_t src_v = out.src_h[c] / out.vds;
    const bool nearest = out.nearest || (c == 0 && out.fixed_kernel_needed);
    if (out.x[c] == Filter::Ppf)
      out.ppf[c][0] = ppf_word(rules, out.src_w[c], crtc_w, src_x, chroma, chroma && f.hsub > 1, state.chroma_siting_h, nearest);
    if (out.y[c] == Filter::Ppf)
      out.ppf[c][1] = ppf_word(rules, out.src_h[c], crtc_h, src_y, chroma, chroma && f.vsub > 1, state.chroma_siting_v, nearest);
    if (out.x[c] == Filter::Tpz) {
      const Optional<TpzWords> words = tpz_words(rules, out.src_w[c], crtc_w);
      if (!words) [[unlikely]] return PlaneError::ScaleTooLarge;
      out.tpz[c][0] = *words;
    }
    if (out.y[c] == Filter::Tpz) {
      const Optional<TpzWords> words = tpz_words(rules, src_v, crtc_h);
      if (!words) [[unlikely]] return PlaneError::ScaleTooLarge;
      out.tpz[c][1] = *words;
    }
  }

  // LBM (section 9, Downstream section 4).
  LbmPlane lbm;
  lbm.yuv = yuv;
  lbm.yuv444 = is_yuv444(f.format);
  lbm.format_has_alpha = f.has_alpha;
  lbm.plane_alpha_opaque = state.alpha == kOpaque;
  lbm.hsub = f.hsub;
  lbm.src_w[0] = lbm.src_w[1] = downstream ? out.width : int_w;
  lbm.crtc_w = crtc_w;
  for (uint32_t c = 0; c < 2; ++c) {
    lbm.h[c] = out.x[c];
    lbm.v[c] = out.y[c];
  }
  out.lbm_size = gen6 ? lbm_size_gen6(lbm, downstream ? LbmRule::Downstream : LbmRule::Mainline) : lbm_size_gen45(chip.generation, lbm);

  // UPM (GEN6, section 9 and Downstream section 4).
  if (gen6) {
    for (uint32_t i = 0; i < f.planes; ++i) {
      uint32_t stride = state.pitch[i];
      if (downstream && state.layout == Layout::Sand128)
        stride = f.format == Format::P030 ? align_up(state.fb_width, 96) * 4 / 3 : align_up(state.fb_width, 128);
      if (downstream && i == 0 && is_yuv444(f.format)) stride *= 2;
      const Optional<uint32_t> bytes = upm_size(stride, reg::kScaler6Ptr0UpmBuffSize2Lines);
      if (!bytes) [[unlikely]] return PlaneError::BadPitch;
      out.upm_bytes[i] = *bytes;
    }
    // Three-plane YVU on GEN6 (Downstream): the Cb and Cr pointers are swapped.
    if (downstream && f.planes == 3 && f.order == reg::kHvsPixelOrderXycrcb) {
      const uint64_t p = out.pointer[1];
      out.pointer[1] = out.pointer[2];
      out.pointer[2] = p;
      const uint32_t w = out.pitch_word[1];
      out.pitch_word[1] = out.pitch_word[2];
      out.pitch_word[2] = w;
      const uint32_t u = out.upm_bytes[1];
      out.upm_bytes[1] = out.upm_bytes[2];
      out.upm_bytes[2] = u;
    }
  }
  out.visible = true;
  return PlaneError::Ok;
}

bool build_entry(const ChipInfo& chip, const KernelWords& kernels, const PlanePlan& plan, PlaneEntry& out) {
  out = PlaneEntry{};
  if (!plan.visible) [[unlikely]] return false;
  const bool ok = chip.generation == Generation::Gen6 ? build_gen6(chip, kernels, plan, out, plan.rules) : build_gen45(chip, kernels, plan, out);
  if (!ok) [[unlikely]] return false;
  out.lbm_size = plan_scales_vertically(plan) ? plan.lbm_size : 0;
  for (uint32_t i = 0; i < kMaxFbPlanes; ++i) out.upm_bytes[i] = plan.upm_bytes[i];
  return true;
}

bool fill_lbm(PlaneEntry& entry, uint32_t start) {
  if (entry.lbm == kNoWord || entry.lbm >= entry.count) [[unlikely]] return false;
  entry.words[entry.lbm] = start;
  return true;
}

bool fill_upm(PlaneEntry& entry, uint32_t index, uint32_t base_units, uint32_t handle, uint32_t buffer_size_code) {
  if (index >= entry.pointers || entry.pointer[index] == kNoWord || handle == 0 || handle > kUpmHandles || buffer_size_code > 3 ||
      !fits(reg::kScaler6Ptr0UpmBase, base_units)) [[unlikely]]
    return false;
  uint32_t& word = entry.words[entry.pointer[index]];
  const uint32_t fields = reg::kScaler6Ptr0UpmBase.mask() | reg::kScaler6Ptr0UpmHandle.mask() | reg::kScaler6Ptr0UpmBuffSize.mask();
  word = (word & ~fields) | reg::kScaler6Ptr0UpmBase.place(base_units) | reg::kScaler6Ptr0UpmHandle.place(handle - 1) |
         reg::kScaler6Ptr0UpmBuffSize.place(buffer_size_code);
  return true;
}

PlaneLoad plane_load(const PlanePlan& plan, uint32_t vrefresh) {
  PlaneLoad load;
  if (!plan.visible) return load;
  const uint32_t shift = plan_scales(plan) ? 1 : 2;
  for (uint32_t i = 0; i < plan.format.planes; ++i) {
    const uint32_t c = i ? 1 : 0;
    const uint64_t w = plan.src_w[c] >> 16, h = plan.src_h[c] >> 16;
    const uint64_t vscale = (h + plan.crtc_h - 1) / plan.crtc_h;
    load.membus += w * h * vscale * plan.format.cpp[i];
    load.hvs += uint64_t{plan.crtc_w} * plan.crtc_h;
  }
  load.hvs = (load.hvs * vrefresh) >> shift;
  load.membus *= vrefresh;
  return load;
}

uint64_t fifo_load_hz(bool hdmi0, uint32_t clock_khz, uint32_t hdisplay, uint32_t htotal) {
  if (!hdmi0 || htotal == 0) return uint64_t{clock_khz} * 1000;
  const uint64_t active = uint64_t{clock_khz} * hdisplay / htotal + 8000;
  const uint64_t floor = uint64_t{clock_khz} * 9 / 10;
  return (active > floor ? active : floor) * 1000;
}

uint64_t required_core_clock(ArrayView<const uint64_t> fifo_loads, uint64_t planes_hvs_load) {
  uint64_t cob_rate = 0;
  uint32_t outputs = 0;
  for (const uint64_t load : fifo_loads) {
    cob_rate = load > cob_rate ? load : cob_rate;
    outputs += load != 0;
  }
  const uint64_t pixel_rate = planes_hvs_load * (outputs > 1 ? 40 : 60) / 100;
  return cob_rate > pixel_rate ? cob_rate : pixel_rate;
}

uint64_t commit_core_clock(uint64_t old_required, uint64_t new_required, uint64_t firmware_max) {
  uint64_t rate = old_required > new_required ? old_required : new_required;
  rate = rate < kCommitMinimumCoreClock ? kCommitMinimumCoreClock : rate;
  return rate > firmware_max ? firmware_max : rate;
}

uint64_t settled_core_clock(uint64_t new_required, uint64_t firmware_max) { return new_required < firmware_max ? new_required : firmware_max; }

}  // namespace hardware::vc4_display
