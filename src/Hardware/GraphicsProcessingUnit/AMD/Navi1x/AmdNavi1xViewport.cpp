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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xViewport.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace sf = emulation::softfloat;
constexpr sf::Format kF32 = sf::Format::F32;
constexpr uint32_t kHalf = 0x3F000000, kOne = 0x3F800000;

static_assert(st::kPaClVportXscale == 0x02843C && st::kPaScVportZmin0 == 0x0282D0 && st::kPaScVportScissor0Tl == 0x028250,
              "11.14 viewport register bases");
static_assert(st::kPaClGbVertClipAdj == 0x028BE8 && st::kPaClGbHorzDiscAdj == 0x028BF4, "11.14 guard-band registers");

// Binary32 arithmetic on bit patterns; invalid() reports a NaN, an overflow to infinity or an out-of-range conversion.
struct Fp {
  sf::Env env;
  uint32_t add(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::add(kF32, a, b, env)); }
  uint32_t sub(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::sub(kF32, a, b, env)); }
  uint32_t mul(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::mul(kF32, a, b, env)); }
  uint32_t div(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::div(kF32, a, b, env)); }
  uint32_t min(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::minimum(kF32, a, b, env)); }
  uint32_t max(uint32_t a, uint32_t b) { return static_cast<uint32_t>(sf::maximum(kF32, a, b, env)); }
  uint32_t abs(uint32_t a) { return static_cast<uint32_t>(sf::absolute(kF32, a)); }
  uint32_t from(int64_t v) { return static_cast<uint32_t>(sf::from_int(kF32, v, env)); }
  // An integral value to int32 (the value was rounded already).
  int64_t to_int(uint32_t a) { return sf::to_int(kF32, a, 32, true, env); }
  uint32_t floor(uint32_t a) { return static_cast<uint32_t>(sf::round_to_integral(kF32, a, sf::Rounding::Down, false, env)); }
  uint32_t ceil(uint32_t a) { return static_cast<uint32_t>(sf::round_to_integral(kF32, a, sf::Rounding::Up, false, env)); }
  bool invalid() const { return (env.flags & (sf::kInvalid | sf::kOverflow)) != 0; }
};

bool finite(uint32_t f) { return ((f >> 23) & 0xFFu) != 0xFFu; }

int32_t clamp(int64_t v, int64_t lo, int64_t hi) { return static_cast<int32_t>(v < lo ? lo : (v > hi ? hi : v)); }

uint32_t magnitude(int32_t v) { return v < 0 ? 0u - static_cast<uint32_t>(v) : static_cast<uint32_t>(v); }

}  // namespace

bool viewport_rect(const Viewport& v, ViewportRect* out) {
  if (out == nullptr || !finite(v.x) || !finite(v.y) || !finite(v.width) || !finite(v.height)) [[unlikely]] return false;
  Fp fp;
  const uint32_t xscale = fp.mul(v.width, kHalf), yscale = fp.mul(v.height, kHalf);
  const uint32_t xoffset = fp.add(v.x, xscale), yoffset = fp.add(v.y, yscale);
  const uint32_t ax = fp.abs(xscale), ay = fp.abs(yscale);
  ViewportRect r;
  const int64_t min_x = fp.to_int(fp.floor(fp.sub(xoffset, ax)));
  const int64_t max_x = fp.to_int(fp.ceil(fp.add(xoffset, ax)));
  const int64_t min_y = fp.to_int(fp.floor(fp.sub(yoffset, ay)));
  const int64_t max_y = fp.to_int(fp.ceil(fp.add(yoffset, ay)));
  if (fp.invalid()) [[unlikely]] return false;
  r.min_x = static_cast<int32_t>(min_x);
  r.max_x = static_cast<int32_t>(max_x);
  r.min_y = static_cast<int32_t>(min_y);
  r.max_y = static_cast<int32_t>(max_y);
  *out = r;
  return true;
}

uint32_t quant_mode_for(uint32_t m) { return m <= 1024 ? kQuant12_12 : (m <= 4096 ? kQuant14_10 : kQuant16_8); }

uint32_t guard_band_range(uint32_t quant_mode) {
  return quant_mode == kQuant12_12 ? 4096 / 2 : (quant_mode == kQuant14_10 ? 16384 / 2 : 65536 / 2);
}

GuardBand guard_band(const ViewportRect& r, uint32_t quant_mode, uint32_t max_point_line_size) {
  Fp fp;
  const uint32_t range_m1 = fp.from(static_cast<int64_t>(guard_band_range(quant_mode)) - 1);
  const auto axis = [&](int32_t lo, int32_t hi, uint32_t* clip, uint32_t* discard) {
    const uint32_t t = fp.mul(fp.from(int64_t{lo} + hi), kHalf);
    uint32_t s = fp.mul(fp.from(int64_t{hi} - lo), kHalf);
    if (hi == lo) s = kHalf;   // an empty axis
    // min(-(-range + 1 - t) / s, (range - 1 - t) / s), at least 1.0.
    const uint32_t left = fp.div(fp.add(range_m1, t), s);
    const uint32_t right = fp.div(fp.sub(range_m1, t), s);
    const uint32_t c = fp.max(fp.min(left, right), kOne);
    // 1 + d / (2 s), at most the clip value.
    const uint32_t d = fp.add(kOne, fp.div(max_point_line_size, fp.add(s, s)));
    *clip = c;
    *discard = fp.min(d, c);
  };
  GuardBand g;
  axis(r.min_x, r.max_x, &g.clip_x, &g.discard_x);
  axis(r.min_y, r.max_y, &g.clip_y, &g.discard_y);
  return g;
}

bool viewport_registers(const ViewportSetup& setup, ViewportRegisters* out) {
  const uint32_t n = static_cast<uint32_t>(setup.viewports.size());
  if (out == nullptr || n == 0 || n > kMaxViewports) [[unlikely]] return false;
  if (setup.scissors.size() != 0 && setup.scissors.size() != n) [[unlikely]] return false;
  if (!finite(setup.max_point_line_size) || (setup.max_point_line_size >> 31) != 0) [[unlikely]] return false;

  // The rectangles, their union and the largest absolute coordinate.
  ViewportRect rects[kMaxViewports];
  ViewportRect all;
  uint32_t largest = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const Viewport& v = setup.viewports[i];
    if (!finite(v.min_depth) || !finite(v.max_depth) || !viewport_rect(v, &rects[i])) [[unlikely]] return false;
    const ViewportRect& r = rects[i];
    all.min_x = i == 0 || r.min_x < all.min_x ? r.min_x : all.min_x;
    all.min_y = i == 0 || r.min_y < all.min_y ? r.min_y : all.min_y;
    all.max_x = i == 0 || r.max_x > all.max_x ? r.max_x : all.max_x;
    all.max_y = i == 0 || r.max_y > all.max_y ? r.max_y : all.max_y;
    const int32_t corners[4] = {r.min_x, r.min_y, r.max_x, r.max_y};
    for (int32_t c : corners) largest = magnitude(c) > largest ? magnitude(c) : largest;
  }
  if (setup.scissors.size() != 0) {
    for (const Scissor& s : setup.scissors) {
      if (s.enabled && (s.width < 0 || s.height < 0)) [[unlikely]] return false;
    }
  }
  const uint32_t quant = setup.window_space ? kQuant16_8 : quant_mode_for(largest);

  // Step 3: the screen offset is the centre of the union, clamped and aligned to 16.
  const int32_t offset_x = clamp((int64_t{all.min_x} + all.max_x) >> 1, 0, kMaxScreenOffset) & ~15;
  const int32_t offset_y = clamp((int64_t{all.min_y} + all.max_y) >> 1, 0, kMaxScreenOffset) & ~15;
  ViewportRect shifted{all.min_x - offset_x, all.min_y - offset_y, all.max_x - offset_x, all.max_y - offset_y};
  const GuardBand gb = guard_band(shifted, quant, setup.max_point_line_size);

  ViewportRegisters regs;
  const uint32_t vte = setup.window_space
                           ? st::kPaClVteCntl_VtxXyFmt.place(1) | st::kPaClVteCntl_VtxZFmt.place(1)
                           : st::kPaClVteCntl_VportXScaleEna.place(1) | st::kPaClVteCntl_VportXOffsetEna.place(1) |
                                 st::kPaClVteCntl_VportYScaleEna.place(1) | st::kPaClVteCntl_VportYOffsetEna.place(1) |
                                 st::kPaClVteCntl_VportZScaleEna.place(1) | st::kPaClVteCntl_VportZOffsetEna.place(1) |
                                 st::kPaClVteCntl_VtxW0Fmt.place(1);
  regs.add(st::kPaClVteCntl, vte);
  regs.add(st::kPaSuVtxCntl, st::kPaSuVtxCntl_PixCenter.place(setup.half_pixel_center) |
                                 st::kPaSuVtxCntl_RoundMode.place(st::en::PaSuVtxCntlRoundMode::kXRoundToEven) |
                                 st::kPaSuVtxCntl_QuantMode.place(quant));
  regs.add(st::kPaSuHardwareScreenOffset, st::kPaSuHardwareScreenOffset_HwScreenOffsetX.place(static_cast<uint32_t>(offset_x) / 16) |
                                              st::kPaSuHardwareScreenOffset_HwScreenOffsetY.place(static_cast<uint32_t>(offset_y) / 16));
  regs.add(st::kPaClGbVertClipAdj, gb.clip_y);
  regs.add(st::kPaClGbVertDiscAdj, gb.discard_y);
  regs.add(st::kPaClGbHorzClipAdj, gb.clip_x);
  regs.add(st::kPaClGbHorzDiscAdj, gb.discard_x);

  Fp fp;
  for (uint32_t i = 0; i < n; ++i) {
    const Viewport& v = setup.viewports[i];
    const uint32_t xscale = fp.mul(v.width, kHalf), yscale = fp.mul(v.height, kHalf);
    const uint32_t range = fp.sub(v.max_depth, v.min_depth);
    const uint32_t zscale = setup.zero_to_one_depth ? range : fp.mul(range, kHalf);
    const uint32_t zoffset = setup.zero_to_one_depth ? v.min_depth : fp.mul(fp.add(v.max_depth, v.min_depth), kHalf);
    const uint32_t base = st::kPaClVportXscale + i * kViewportStride;
    regs.add(base + 0, xscale);
    regs.add(base + 4, fp.add(v.x, xscale));
    regs.add(base + 8, yscale);
    regs.add(base + 12, fp.add(v.y, yscale));
    regs.add(base + 16, zscale);
    regs.add(base + 20, zoffset);
    regs.add(st::kPaScVportZmin0 + i * kViewportDepthStride, fp.min(v.min_depth, v.max_depth));
    regs.add(st::kPaScVportZmax0 + i * kViewportDepthStride, fp.max(v.min_depth, v.max_depth));

    // The viewport rectangle clamped to [0, 16384], intersected with the API scissor; TL inclusive, BR exclusive.
    const ViewportRect& r = rects[i];
    int32_t tl_x = clamp(r.min_x, 0, kMaxScissorCoordinate), tl_y = clamp(r.min_y, 0, kMaxScissorCoordinate);
    int32_t br_x = clamp(r.max_x, 0, kMaxScissorCoordinate), br_y = clamp(r.max_y, 0, kMaxScissorCoordinate);
    if (setup.scissors.size() != 0 && setup.scissors[i].enabled) {
      const Scissor& s = setup.scissors[i];
      const int32_t sx0 = clamp(s.x, 0, kMaxScissorCoordinate), sy0 = clamp(s.y, 0, kMaxScissorCoordinate);
      const int32_t sx1 = clamp(int64_t{s.x} + s.width, 0, kMaxScissorCoordinate);
      const int32_t sy1 = clamp(int64_t{s.y} + s.height, 0, kMaxScissorCoordinate);
      tl_x = sx0 > tl_x ? sx0 : tl_x;
      tl_y = sy0 > tl_y ? sy0 : tl_y;
      br_x = sx1 < br_x ? sx1 : br_x;
      br_y = sy1 < br_y ? sy1 : br_y;
    }
    br_x = br_x < tl_x ? tl_x : br_x;   // an empty intersection stays empty
    br_y = br_y < tl_y ? tl_y : br_y;
    // Step 3: every corner minus the screen offset within [-32768, 32767].
    const int32_t shifted_corners[4] = {tl_x - offset_x, br_x - offset_x, tl_y - offset_y, br_y - offset_y};
    for (int32_t c : shifted_corners) {
      if (c < -32768 || c > 32767) [[unlikely]] return false;
    }
    regs.add(st::kPaScVportScissor0Tl + i * kViewportScissorStride,
             st::kPaScWindowScissorTl_TlX.place(static_cast<uint32_t>(tl_x)) |
                 st::kPaScWindowScissorTl_TlY.place(static_cast<uint32_t>(tl_y)) | st::kPaScWindowScissorTl_WindowOffsetDisable.place(1));
    regs.add(st::kPaScVportScissor0Br + i * kViewportScissorStride,
             st::kPaScWindowScissorBr_BrX.place(static_cast<uint32_t>(br_x)) |
                 st::kPaScWindowScissorBr_BrY.place(static_cast<uint32_t>(br_y)));
  }
  if (!regs.ok || fp.invalid()) [[unlikely]] return false;
  *out = regs;
  return true;
}

}  // namespace hardware::amd_navi1x
