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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPanelFitter.hpp"

namespace hardware::intel_display_legacy {

namespace {

bool gen2_or_gen3(Platform p) { return is_gen2(p) || is_gen3(p); }

FitCheck common_checks(const PanelFit& fit) {
  if (fit.source_width == 0 || fit.source_height == 0 || fit.panel_width == 0 || fit.panel_height == 0) [[unlikely]] return FitCheck::EmptySize;
  if (fit.source_width == fit.panel_width && fit.source_height == fit.panel_height) return FitCheck::NoScaling;
  return FitCheck::Ok;
}

// The comparison of the two aspect ratios, source w/h against panel w/h, without division: > 0 the panel is wider (pillarbox), < 0 it
// is taller (letterbox).
int64_t aspect_compare(const PanelFit& fit) {
  return static_cast<int64_t>(fit.panel_width) * fit.source_height - static_cast<int64_t>(fit.source_width) * fit.panel_height;
}

}  // namespace

Optional<uint32_t> gmch_ratio(uint32_t source, uint32_t destination) {
  if (destination == 0) [[unlikely]] return {};
  const uint64_t ratio = (static_cast<uint64_t>(source) * 4096u + destination / 2) / destination;
  if (ratio > 0xFFF) [[unlikely]] return {};
  return static_cast<uint32_t>(ratio);
}

FitWindow fit_window(const PanelFit& fit) {
  FitWindow w{0, 0, fit.panel_width, fit.panel_height};
  if (fit.mode != FitMode::Aspect || fit.source_width == 0 || fit.source_height == 0) return w;
  const int64_t compare = aspect_compare(fit);
  if (compare > 0) {
    // Pillarbox: full height, width = source_width * panel_height / source_height (rounded), centred.
    const uint32_t width = static_cast<uint32_t>((static_cast<uint64_t>(fit.source_width) * fit.panel_height + fit.source_height / 2) / fit.source_height);
    w.width = static_cast<uint16_t>(width);
    w.x = static_cast<uint16_t>((fit.panel_width - width) / 2);
  } else if (compare < 0) {
    const uint32_t height = static_cast<uint32_t>((static_cast<uint64_t>(fit.source_height) * fit.panel_width + fit.source_width / 2) / fit.source_width);
    w.height = static_cast<uint16_t>(height);
    w.y = static_cast<uint16_t>((fit.panel_height - height) / 2);
  }
  return w;
}

FitCheck compute_gmch_fit(const Chip& chip, const PanelFit& fit, GmchFitRegisters* out) {
  const Platform p = chip.platform;
  const Capabilities caps = capabilities(chip);
  if (!is_gmch(p) || (!(caps.outputs & kOutputLvds) && !is_vlv_or_chv(p))) [[unlikely]] return FitCheck::NoFitter;
  if (fit.pipe >= caps.pipes || (gen2_or_gen3(p) && fit.pipe != kPipeB)) [[unlikely]] return FitCheck::NoSuchPipe;
  const FitCheck common = common_checks(fit);
  if (common != FitCheck::Ok) return common;
  GmchFitRegisters r;
  if (gen2_or_gen3(p)) {
    if (fit.mode == FitMode::Aspect) [[unlikely]] return FitCheck::ModeUnsupported;
    uint32_t control = reg::kPfitEnable | reg::kPfitVertInterpBilinear | reg::kPfitHorizInterpBilinear;
    if (fit.mode == FitMode::Full) {
      control |= reg::kPfitVertAutoScale | reg::kPfitHorizAutoScale;
    } else {
      const Optional<uint32_t> vertical = gmch_ratio(fit.source_height, fit.panel_height);
      const Optional<uint32_t> horizontal = gmch_ratio(fit.source_width, fit.panel_width);
      if (!vertical || !horizontal) [[unlikely]] return FitCheck::RatioOutOfRange;
      r.ratios = true;
      r.pfit_pgm_ratios = reg::kPfitVertScaleMask.place(*vertical) | reg::kPfitHorizScaleMask.place(*horizontal);
    }
    if (fit.dither_18bit) control |= reg::kPfitPanel8TO6DitherEnable;
    r.pfit_control = control;
  } else {
    if (fit.mode == FitMode::Programmed) [[unlikely]] return FitCheck::ModeUnsupported;
    uint32_t scaling = reg::kPfitScalingAuto;
    if (fit.mode == FitMode::Aspect) {
      const int64_t compare = aspect_compare(fit);
      scaling = compare > 0 ? reg::kPfitScalingPillar : (compare < 0 ? reg::kPfitScalingLetter : reg::kPfitScalingAuto);
    }
    r.pfit_control = reg::kPfitEnable | reg::kPfitPipeMask.place(fit.pipe) | scaling | reg::kPfitFilterFuzzy;
  }
  if (out) *out = r;
  return FitCheck::Ok;
}

FitCheck compute_pch_fit(const Chip& chip, const PanelFit& fit, PchFitRegisters* out) {
  const Platform p = chip.platform;
  if (!is_pch_split(p)) [[unlikely]] return FitCheck::NoFitter;
  if (fit.pipe >= capabilities(chip).pipes) [[unlikely]] return FitCheck::NoSuchPipe;
  const FitCheck common = common_checks(fit);
  if (common != FitCheck::Ok) return common;
  if (fit.mode == FitMode::Programmed) [[unlikely]] return FitCheck::ModeUnsupported;
  const FitWindow w = fit_window(fit);
  PchFitRegisters r;
  r.pf_ctl = reg::kPfEnable | reg::kPfFilterMed3x3;
  if (p == Platform::IvyBridge || is_ddi(p)) r.pf_ctl |= reg::kPfPipeSelMaskIvb.place(fit.pipe);
  r.pf_win_pos = (static_cast<uint32_t>(w.x) << 16) | w.y;
  r.pf_win_sz = (static_cast<uint32_t>(w.width) << 16) | w.height;
  if (out) *out = r;
  return FitCheck::Ok;
}

DisplayStatus program_panel_fitter(const DisplayIo& io, const PanelFit& fit, FitCheck* why) {
  const Platform p = io.platform();
  if (is_pch_split(p)) {
    PchFitRegisters r;
    const FitCheck check = compute_pch_fit(io.chip(), fit, &r);
    if (why) *why = check;
    if (check == FitCheck::NoScaling) return disable_panel_fitter(io, fit.pipe);
    if (check != FitCheck::Ok) [[unlikely]] return DisplayStatus::InvalidArgument;
    io.write(reg::kPfCtl, r.pf_ctl, fit.pipe);
    io.write(reg::kPfWinPos, r.pf_win_pos, fit.pipe);
    io.write(reg::kPfWinSz, r.pf_win_sz, fit.pipe);
    return DisplayStatus::Ok;
  }
  GmchFitRegisters r;
  const FitCheck check = compute_gmch_fit(io.chip(), fit, &r);
  if (why) *why = check;
  if (check == FitCheck::NoScaling) return disable_panel_fitter(io, fit.pipe);
  if (check != FitCheck::Ok) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (io.read(reg::kTransconf, fit.pipe) & reg::kTransconfEnable) [[unlikely]] return DisplayStatus::WrongState;
  io.write(reg::kBclrpat, 0, fit.pipe);
  if (r.ratios) io.write(reg::kPfitPgmRatios, r.pfit_pgm_ratios);
  io.write(reg::kPfitControl, r.pfit_control);
  return DisplayStatus::Ok;
}

DisplayStatus disable_panel_fitter(const DisplayIo& io, uint8_t pipe) {
  const Platform p = io.platform();
  if (pipe >= capabilities(io.chip()).pipes) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (is_pch_split(p)) {
    io.write(reg::kPfCtl, 0, pipe);
    io.write(reg::kPfWinPos, 0, pipe);
    io.write(reg::kPfWinSz, 0, pipe);
    return DisplayStatus::Ok;
  }
  const uint32_t control = io.read(reg::kPfitControl);
  if (!(control & reg::kPfitEnable)) return DisplayStatus::Ok;
  // Gen4 and later name the fitter's pipe; Gen2/Gen3 have it on pipe B.
  const uint32_t owner = gen2_or_gen3(p) ? static_cast<uint32_t>(kPipeB) : reg::kPfitPipeMask.take(control);
  if (owner != pipe) return DisplayStatus::Ok;
  if (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) [[unlikely]] return DisplayStatus::WrongState;
  io.write(reg::kPfitControl, 0);
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
