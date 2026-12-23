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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklScaler.hpp"

namespace hardware::intel_display_skl {

const char* scaler_status_name(ScalerStatus status) {
  switch (status) {
    case ScalerStatus::Ok: return "ok";
    case ScalerStatus::NoSuchScaler: return "no such scaler";
    case ScalerStatus::SourceTooSmall: return "scaler source too small";
    case ScalerStatus::SourceTooLarge: return "scaler source too large";
    case ScalerStatus::DestinationTooSmall: return "scaler destination too small";
    case ScalerStatus::DestinationTooLarge: return "scaler destination too large";
    case ScalerStatus::ScaleTooLarge: return "downscale factor too large";
    case ScalerStatus::VerticalDownscale: return "vertical downscale not possible on this scaler";
    case ScalerStatus::Ycbcr420Downscale: return "downscale too large for YCbCr 4:2:0 output";
    case ScalerStatus::NoFreeScaler: return "no free scaler";
    case ScalerStatus::NoPlanarFormats: return "planar formats not supported";
  }
  return "?";
}

uint16_t scaler_phase(uint32_t sub, uint32_t scale, bool cosited) {
  int32_t phase = -0x8000;
  if (cosited) phase += int32_t((sub - 1u) * 0x8000u / sub);
  phase += int32_t(scale / (2u * sub));
  uint32_t trip = 0;
  if (phase < 0) {
    phase += 0x10000;
  } else {
    trip = 1;
  }
  return uint16_t(((uint32_t(phase) >> 2) & 0xFFFEu) | trip);
}

namespace {
struct Limits {
  uint32_t src_w, src_h, dst_w, dst_h;
};
Limits limits_of(const DisplayInfo& info) {
  Limits l{};
  if (info.version <= 10) l = {4096, 4096, 4096, 4096};
  else if (info.version == 11) l = {5120, 4096, 5120, 4096};
  else if (info.version <= 13) l = {5120, 8192, 8192, 8192};
  else l = {4096, 8192, 8192, 8192};
  return l;
}
constexpr uint32_t kOne = 1u << 16;
bool planar_forbidden(const DisplayInfo& info) {
  // #0870: Skylake and Broxton (not the other version 9 platforms).
  return info.platform == Platform::Skylake || info.platform == Platform::Broxton;
}
}  // namespace

bool needs_scaler(const DisplayInfo& info, const ScalerUse& use) {
  if (use.src_width != use.dst_width || use.src_height != use.dst_height) return true;
  if (use.pipe) return use.ycbcr420_output;
  return use.semi_planar && (info.version < 11 || !use.hdr_plane);
}

ScalerStatus check_scaler(const DisplayInfo& info, uint8_t id, const ScalerUse& use) {
  if (id >= 2) [[unlikely]] return ScalerStatus::NoSuchScaler;
  if (use.semi_planar && planar_forbidden(info)) [[unlikely]] return ScalerStatus::NoPlanarFormats;
  const Limits l = limits_of(info);
  const uint32_t min_src = use.semi_planar ? 16u : 8u;
  if (use.src_width < min_src || use.src_height < min_src) [[unlikely]] return ScalerStatus::SourceTooSmall;
  if (use.src_width > l.src_w || use.src_height > l.src_h) [[unlikely]] return ScalerStatus::SourceTooLarge;
  if (use.dst_width < 8 || use.dst_height < 8) [[unlikely]] return ScalerStatus::DestinationTooSmall;
  if (use.dst_width > l.dst_w || use.dst_height > l.dst_h) [[unlikely]] return ScalerStatus::DestinationTooLarge;
  const uint32_t h = scale_16_16(use.src_width, use.dst_width), v = scale_16_16(use.src_height, use.dst_height);
  const uint32_t max = info.version == 9 && use.semi_planar ? 2u * kOne : 3u * kOne - 1u;   // 2.0 inclusive; 3.0 exclusive
  if (h > max || v > max) [[unlikely]] return ScalerStatus::ScaleTooLarge;
  if (info.version >= 14 && id == 1 && v > kOne) [[unlikely]] return ScalerStatus::VerticalDownscale;
  if (use.pipe && use.ycbcr420_output) {
    if (v > kOne) [[unlikely]] return ScalerStatus::VerticalDownscale;
    if (h >= kOne + kOne / 2) [[unlikely]] return ScalerStatus::Ycbcr420Downscale;
  }
  return ScalerStatus::Ok;
}

bool assign_scalers(const DisplayInfo& info, uint8_t pipe, ArrayView<const ScalerUse> uses, ScalerAssignment* out, ScalerStatus* status) {
  ScalerAssignment a;
  *status = ScalerStatus::Ok;
  const uint32_t count = info.has_pipe(pipe) ? info.scalers_per_pipe[pipe] : 0u;
  if (uses.size() > count || uses.size() > 2) [[unlikely]] {
    *status = ScalerStatus::NoFreeScaler;
    return false;
  }
  // Version 14+: a vertical downscale needs scaler 0, so such a use is placed first.
  uint8_t order[2] = {0, 1};
  if (uses.size() == 2 && info.version >= 14) {
    const bool second_down = scale_16_16(uses[1].src_height, uses[1].dst_height) > kOne;
    const bool first_down = scale_16_16(uses[0].src_height, uses[0].dst_height) > kOne;
    if (second_down && first_down) [[unlikely]] {
      *status = ScalerStatus::VerticalDownscale;
      return false;
    }
    if (second_down) order[0] = 1, order[1] = 0;
  }
  for (uint32_t k = 0; k < uses.size(); ++k) {
    const uint8_t use = order[k];
    const ScalerStatus s = check_scaler(info, uint8_t(k), uses[use]);
    if (s != ScalerStatus::Ok) [[unlikely]] {
      *status = s;
      return false;
    }
    a.id[use] = uint8_t(k);
  }
  // Version 9 with two scalers on the pipe and one in use: scaler 0 in high quality mode (not for NV12, which has its own mode).
  a.high_quality = info.version == 9 && count == 2 && uses.size() == 1 && !uses[0].semi_planar;
  *out = a;
  return true;
}

FitWindow fit_window(FitMode mode, uint32_t src_w, uint32_t src_h, uint32_t panel_w, uint32_t panel_h) {
  FitWindow w;
  if (src_w == 0 || src_h == 0 || panel_w == 0 || panel_h == 0) [[unlikely]] return w;
  switch (mode) {
    case FitMode::Full:
      w.width = panel_w, w.height = panel_h;
      break;
    case FitMode::Center:
      if (src_w > panel_w || src_h > panel_h) [[unlikely]] return w;
      w.width = src_w, w.height = src_h;
      w.x = ((panel_w - src_w) / 2) & ~1u;
      w.y = ((panel_h - src_h) / 2) & ~1u;
      break;
    case FitMode::Aspect: {
      // Compare src_w / src_h with panel_w / panel_h without division.
      const uint64_t sp = uint64_t(src_w) * panel_h, ps = uint64_t(panel_w) * src_h;
      if (sp > ps) {   // wider than the panel: letterbox
        w.width = panel_w;
        w.height = uint32_t((uint64_t(src_h) * panel_w + src_w / 2) / src_w) & ~1u;
        w.height = w.height > panel_h ? panel_h : w.height;
        w.y = ((panel_h - w.height) / 2) & ~1u;
      } else if (sp < ps) {   // narrower: pillarbox
        w.height = panel_h;
        w.width = uint32_t((uint64_t(src_w) * panel_h + src_h / 2) / src_h) & ~1u;
        w.width = w.width > panel_w ? panel_w : w.width;
        w.x = ((panel_w - w.width) / 2) & ~1u;
      } else {
        w.width = panel_w, w.height = panel_h;
      }
      break;
    }
  }
  return w;
}

uint32_t IntelDisplaySklScaler::ctrl_value(const ScalerUse& use, bool high_quality) const {
  uint32_t v = kEnable;
  const bool planar = use.semi_planar && !use.pipe && (info_.version < 11 || !use.hdr_plane);
  if (info_.version == 9) {
    v |= planar ? kModeNv12_9 : high_quality ? kModeHq9 : 0u;
  } else if (planar) {
    v |= kModePlanar;
    if (info_.version >= 11 && use.y_plane < 7) v |= uint32_t(use.y_plane + 1u) << kYPlaneShift;
  }
  if (!use.pipe) v |= uint32_t(use.plane + 1u) << kBindingShift;
  if (use.filter == ScalerFilter::NearestNeighbour && info_.version >= 10) v |= kFilterProgrammed;
  return v;
}

void IntelDisplaySklScaler::phases(const ScalerUse& use, uint32_t* vphase, uint32_t* hphase) const {
  const uint32_t h = scale_16_16(use.src_width, use.dst_width), v = scale_16_16(use.src_height, use.dst_height);
  uint32_t y_v = 0, y_h = 0, uv_v = 0, uv_h = 0;
  if (use.semi_planar && !use.pipe && !use.hdr_plane) {
    y_v = scaler_phase(1, v, false);
    y_h = scaler_phase(1, h, false);
    uv_v = scaler_phase(2, v, false);
    uv_h = scaler_phase(2, h, true);
  } else {
    uv_v = scaler_phase(1, v, false);
    uv_h = scaler_phase(1, h, false);
  }
  *vphase = y_v << 16 | uv_v;
  *hphase = y_h << 16 | uv_h;
}

void IntelDisplaySklScaler::write_nearest(uint8_t pipe, uint8_t id) {
  // Set 0, auto increment: 17 x 7 taps, two per dword (tap 3 of each phase = 0x0800, the others 0x3000), then the index back to 0.
  r_.write32(reg(kCoefIndex, pipe, id), kCoefAutoIncrement);
  auto tap = [](uint32_t i) { return i % 7u == 3u ? 0x0800u : 0x3000u; };
  for (uint32_t i = 0; i < kNearestTaps; i += 2) r_.write32(reg(kCoefData, pipe, id), tap(i) | tap(i + 1) << 16);
  r_.write32(reg(kCoefIndex, pipe, id), 0);
}

ScalerStatus IntelDisplaySklScaler::program(uint8_t pipe, uint8_t id, const ScalerUse& use, bool high_quality) {
  if (!exists(pipe, id)) [[unlikely]] return ScalerStatus::NoSuchScaler;
  const ScalerStatus s = check_scaler(info_, id, use);
  if (s != ScalerStatus::Ok) [[unlikely]] return s;
  if (use.filter == ScalerFilter::NearestNeighbour && info_.version >= 10) write_nearest(pipe, id);
  uint32_t vphase = 0, hphase = 0;
  phases(use, &vphase, &hphase);
  r_.write32(reg(kCtrl, pipe, id), ctrl_value(use, high_quality && id == 0));
  r_.write32(reg(kVPhase, pipe, id), vphase);
  r_.write32(reg(kHPhase, pipe, id), hphase);
  r_.write32(reg(kWinPos, pipe, id), (uint32_t(use.dst_x) & 0xFFFFu) << 16 | (uint32_t(use.dst_y) & 0xFFFFu));
  r_.write32(reg(kWinSize, pipe, id), (use.dst_width & 0xFFFFu) << 16 | (use.dst_height & 0xFFFFu));
  return ScalerStatus::Ok;
}

void IntelDisplaySklScaler::detach(uint8_t pipe, uint8_t id) {
  if (!exists(pipe, id)) [[unlikely]] return;
  r_.write32(reg(kCtrl, pipe, id), 0);
  r_.write32(reg(kWinPos, pipe, id), 0);
  r_.write32(reg(kWinSize, pipe, id), 0);
}

ScalerStatus IntelDisplaySklScaler::set_sharpness(uint8_t pipe, uint8_t strength, uint8_t window) {
  if (info_.version < 30 || !exists(pipe, 1)) [[unlikely]] return ScalerStatus::NoSuchScaler;
  if (window > 2) [[unlikely]] return ScalerStatus::NoSuchScaler;
  const uint32_t ctl = kSharpness + kPipeStride * pipe;
  if (strength == 0) {
    r_.write32(ctl, 0);
    r_.clear_bits32(reg(kCtrl, pipe, 1), 3u << 23);
    return ScalerStatus::Ok;
  }
  r_.write32(ctl, kSharpnessEnable | uint32_t(strength) << 8 | window);
  r_.update32(reg(kCtrl, pipe, 1), 3u << 23, kFilterProgrammed);
  return ScalerStatus::Ok;
}

ScalerStatus IntelDisplaySklScaler::pfit_enable(uint8_t pipe, uint8_t id, const ScalerUse& use, bool high_quality) {
  if (!exists(pipe, id)) [[unlikely]] return ScalerStatus::NoSuchScaler;
  ScalerUse u = use;
  u.pipe = true;
  const ScalerStatus s = check_scaler(info_, id, u);
  if (s != ScalerStatus::Ok) [[unlikely]] return s;
  const uint8_t bit = uint8_t(1u << pipe);
  // Version 10: the pipe scaler's clock gating off until the next vblank.
  if (info_.version == 10) {
    r_.set_bits32(kClkgateDisPsl + 4u * pipe, kPipeScalerGating);
    gating_ |= bit;
  }
  // ADL-P Wa_14011503117: the fatal errors masked while the scaler starts, its ECC status cleared.
  if (info_.platform == Platform::AlderLakeP) {
    r_.write32(kErrFatalMask, 0xFFFFFFFFu);
    ecc_mask_ |= bit;
  }
  const ScalerStatus p = program(pipe, id, u, high_quality);
  if (info_.platform == Platform::AlderLakeP) r_.write32(reg(kEccStat, pipe, id), 1);
  pending_ |= bit;
  return p;
}

void IntelDisplaySklScaler::pfit_after_vblank(uint8_t pipe) {
  if (pipe >= 4 || !((pending_ >> pipe) & 1u)) return;
  const uint8_t bit = uint8_t(1u << pipe);
  if (gating_ & bit) r_.clear_bits32(kClkgateDisPsl + 4u * pipe, kPipeScalerGating);
  gating_ &= uint8_t(~bit);
  if (ecc_mask_ & bit) {
    ecc_mask_ &= uint8_t(~bit);
    if (!ecc_mask_) r_.write32(kErrFatalMask, 0);   // restored once no pipe still waits for it
  }
  pending_ &= uint8_t(~bit);
}

}  // namespace hardware::intel_display_skl
