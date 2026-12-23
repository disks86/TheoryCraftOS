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

// The panel fitter (docs/Hardware/Intel/DisplayLegacy.md section 5.5): the one GMCH scaler (PFIT_*, for LVDS and, on Valleyview and
// Cherryview, eDP and DSI) and the per-pipe Ironlake-and-later scaler (PF_*). Scales the pipe source size (PIPESRC) to the active size
// of the mode on the panel.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

enum class FitMode : uint8_t {
  Full,        // stretch the source over the whole panel
  Aspect,      // the largest centred window with the source's aspect ratio
  Programmed,  // Gen2/Gen3 only: the fixed ratios source / destination of each axis (PFIT_PGM_RATIOS)
};

struct PanelFit {
  uint8_t pipe = 0;
  uint16_t source_width = 0, source_height = 0;     // PIPESRC
  uint16_t panel_width = 0, panel_height = 0;       // the mode's active size
  FitMode mode = FitMode::Full;
  bool dither_18bit = false;                        // Gen2/Gen3 18-bit panel: PFIT_PANEL_8TO6_DITHER_ENABLE
};

enum class FitCheck : uint8_t {
  Ok,
  NoScaling,        // source equals panel: the fitter stays off
  NoFitter,         // a GMCH part without LVDS (and not Valleyview/Cherryview) has no fitter
  NoSuchPipe,       // a pipe the platform does not have; Gen2/Gen3: any pipe but B (LVDS is on pipe B there, section 12.14)
  EmptySize,
  RatioOutOfRange,  // Gen2/Gen3 programmed ratio above the 12-bit field (a downscale)
  ModeUnsupported,  // Programmed outside Gen2/Gen3, Aspect on Gen2/Gen3 (needs adjusted timings the document does not give)
};

struct GmchFitRegisters {
  uint32_t pfit_control = 0;
  bool ratios = false;
  uint32_t pfit_pgm_ratios = 0;
};

struct PchFitRegisters {
  uint32_t pf_ctl = 0;
  uint32_t pf_win_pos = 0;
  uint32_t pf_win_sz = 0;
};

// The Gen2/Gen3 12-bit ratio source * 4096 / destination, rounded (section 5.5). Empty if it does not fit in 12 bits.
[[nodiscard]] Optional<uint32_t> gmch_ratio(uint32_t source, uint32_t destination);
// The Ironlake-and-later destination window for `mode` (Full: the whole panel; Aspect: centred, the source's aspect ratio).
struct FitWindow {
  uint16_t x = 0, y = 0, width = 0, height = 0;
};
[[nodiscard]] FitWindow fit_window(const PanelFit& fit);

[[nodiscard]] FitCheck compute_gmch_fit(const Chip& chip, const PanelFit& fit, GmchFitRegisters* out);
[[nodiscard]] FitCheck compute_pch_fit(const Chip& chip, const PanelFit& fit, PchFitRegisters* out);

// Programs the fitter for `fit`. GMCH: the pipe must be off (WrongState otherwise, since the fitter may only change then); BCLRPAT,
// the ratios, then PFIT_CONTROL. Ironlake and later: PF_CTL, PF_WIN_POS, then PF_WIN_SZ (which arms them); enable before the pipe
// starts. NoScaling leaves (and turns) the fitter off and returns Ok. InvalidArgument for the other checks.
[[nodiscard]] DisplayStatus program_panel_fitter(const DisplayIo& io, const PanelFit& fit, FitCheck* why = nullptr);
// GMCH: PFIT_CONTROL 0 (pipe off, else WrongState; a fitter driving another pipe is left alone). Ironlake and later: PF_CTL,
// PF_WIN_POS, PF_WIN_SZ 0.
[[nodiscard]] DisplayStatus disable_panel_fitter(const DisplayIo& io, uint8_t pipe);

}  // namespace hardware::intel_display_legacy
