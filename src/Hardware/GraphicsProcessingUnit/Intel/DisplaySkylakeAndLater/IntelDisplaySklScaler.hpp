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

// Pipe scalers and the panel fitter (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.3):
//
//   scaler_phase      the initial phase of a scaler (sub-sampling, 16.16 scale, chroma siting) as PS_VPHASE/PS_HPHASE take it
//   check_scaler      the size and scale-factor limits per version, scaler and use (semi-planar, YCbCr 4:2:0 pipe output)
//   assign_scalers    a pipe's scaler users onto its scalers: version 14+ vertical downscaling only on scaler 0, the version 9 high
//                     quality mode when one of two scalers is used
//   fit_window        the panel fitter's destination window for a source on a panel (full, centred, aspect-preserving)
//   IntelDisplaySklScaler   PS_CTRL (binding, mode, filter, the linked Y plane), phases, window position and size; the
//                     nearest-neighbour coefficients; the version 30+ sharpness filter on scaler 1; detach; and the pipe-fitter
//                     workarounds around the first vblank (ADL-P Wa_14011503117, the version 10 clock gating of CLKGATE_DIS_PSL)
//
// No waits: the "after the next vblank" halves are called by the commit after it saw the vblank. Not synchronised: a pipe's scalers
// belong to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

// 16.16 fixed point: source / destination.
[[nodiscard]] constexpr uint32_t scale_16_16(uint32_t source, uint32_t destination) {
  return destination == 0 ? 0u : uint32_t((uint64_t(source) << 16) / destination);
}
// 12.3 step 2: `sub` 1 or 2, `scale` 16.16, `cosited` chroma co-sited. ((phase >> 2) & 0xFFFE) | trip.
[[nodiscard]] uint16_t scaler_phase(uint32_t sub, uint32_t scale, bool cosited);

enum class ScalerFilter : uint8_t { Medium, NearestNeighbour };

// One user of a scaler: a plane (scaling before blending) or the pipe (panel fitter, 4:2:0 down-sampling).
struct ScalerUse {
  bool pipe = false;           // binding = pipe
  uint8_t plane = 0;           // plane index (0 = plane 1) when !pipe
  uint32_t src_width = 0, src_height = 0;
  int32_t dst_x = 0, dst_y = 0;
  uint32_t dst_width = 0, dst_height = 0;
  bool semi_planar = false;    // NV12/P01x source
  bool hdr_plane = false;      // the plane has its own chroma upsampler (11+ planes 1-3): no planar scaler mode
  uint8_t y_plane = 0xFF;      // 11+ SDR planes: the linked Y plane's index (0 = plane 1); 0xFF none
  bool ycbcr420_output = false;   // a pipe scaler down-sampling to 4:2:0
  ScalerFilter filter = ScalerFilter::Medium;
};

enum class [[nodiscard]] ScalerStatus : uint8_t {
  Ok,
  NoSuchScaler,
  SourceTooSmall, SourceTooLarge,
  DestinationTooSmall, DestinationTooLarge,
  ScaleTooLarge,      // a downscale of 3.0 or more (2.0 for version 9 semi-planar)
  VerticalDownscale,  // version 14+: only scaler 0 downscales vertically; YCbCr 4:2:0 pipe output: none at all
  Ycbcr420Downscale,  // 4:2:0 pipe output: horizontal downscale of 1.5 or more
  NoFreeScaler,
  NoPlanarFormats,    // Skylake/Broxton #0870
};
const char* scaler_status_name(ScalerStatus status);

// The limits of 12.3 for this use on scaler `id`.
[[nodiscard]] ScalerStatus check_scaler(const DisplayInfo& info, uint8_t id, const ScalerUse& use);
// Whether the use needs a scaler at all (any size change, or a semi-planar source on version 9-10 / an SDR plane on 11+).
[[nodiscard]] bool needs_scaler(const DisplayInfo& info, const ScalerUse& use);

struct ScalerAssignment {
  uint8_t id[2] = {0xFF, 0xFF};   // the scaler of each use
  bool high_quality = false;      // version 9: the one use runs scaler 0 in HQ mode
};
// Up to two uses of one pipe. False when they do not fit (too many, or a limit; *status says which).
[[nodiscard]] bool assign_scalers(const DisplayInfo& info, uint8_t pipe, ArrayView<const ScalerUse> uses, ScalerAssignment* out, ScalerStatus* status);

enum class FitMode : uint8_t { Full, Center, Aspect };
struct FitWindow {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
// The destination of a src_w x src_h source on a panel_w x panel_h pipe. Center never scales (a source larger than the panel is
// refused: width 0); Aspect keeps the source shape (pillar- or letter-boxed, even offsets).
[[nodiscard]] FitWindow fit_window(FitMode mode, uint32_t src_w, uint32_t src_h, uint32_t panel_w, uint32_t panel_h);

class IntelDisplaySklScaler {
 public:
  static constexpr uint32_t kCtrl = 0x68180, kWinPos = 0x68170, kWinSize = 0x68174, kVPhase = 0x68188, kHPhase = 0x68194,
                            kCoefIndex = 0x68198, kCoefData = 0x6819C, kEccStat = 0x681D0, kSharpness = 0x682B0;
  static constexpr uint32_t kPipeStride = 0x800, kScalerStride = 0x100;
  static constexpr uint32_t kEnable = 1u << 31;
  static constexpr uint32_t kModeHq9 = 1u << 28, kModeNv12_9 = 2u << 28, kModePlanar = 1u << 29;
  static constexpr uint32_t kBindingShift = 25, kFilterProgrammed = 1u << 23, kYPlaneShift = 5;
  static constexpr uint32_t kCoefAutoIncrement = 1u << 10;
  static constexpr uint32_t kSharpnessEnable = 1u << 31;
  static constexpr uint32_t kErrFatalMask = 0x4421C;
  static constexpr uint32_t kClkgateDisPsl = 0x46520;
  static constexpr uint32_t kPipeScalerGating = 1u << 10 | 1u << 9 | 1u << 8;   // DPF, DPF RAM, DPFR (version 10 workaround)
  static constexpr uint32_t kNearestTaps = 17 * 7;

  IntelDisplaySklScaler(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  static constexpr uint32_t reg(uint32_t base, uint8_t pipe, uint8_t id) { return base + kPipeStride * pipe + kScalerStride * id; }

  // The PS_CTRL value for a use (12.3 step 1).
  [[nodiscard]] uint32_t ctrl_value(const ScalerUse& use, bool high_quality) const;
  // The two phase registers (VPHASE, HPHASE) for a use.
  void phases(const ScalerUse& use, uint32_t* vphase, uint32_t* hphase) const;

  // Programs scaler `id` of `pipe` (the nearest-neighbour coefficients first, PS_WIN_SZ last: it arms the update).
  [[nodiscard]] ScalerStatus program(uint8_t pipe, uint8_t id, const ScalerUse& use, bool high_quality = false);
  // Detach: PS_CTRL, PS_WIN_POS and PS_WIN_SZ to 0.
  void detach(uint8_t pipe, uint8_t id);
  // Version 30+ scaler 1: the CASF sharpness filter (strength 0 disables; window 0 3x3, 1 5x5, 2 7x7). The scaler runs with the
  // programmed filter while it is on.
  [[nodiscard]] ScalerStatus set_sharpness(uint8_t pipe, uint8_t strength, uint8_t window);

  // The panel fitter: program() with a pipe binding, wrapped in the workarounds that need the first vblank: call
  // pfit_after_vblank() once the pipe has seen it.
  [[nodiscard]] ScalerStatus pfit_enable(uint8_t pipe, uint8_t id, const ScalerUse& use, bool high_quality = false);
  void pfit_after_vblank(uint8_t pipe);
  [[nodiscard]] bool pfit_vblank_pending(uint8_t pipe) const { return pipe < 4 && (pending_ >> pipe) & 1u; }

 private:
  bool exists(uint8_t pipe, uint8_t id) const { return info_.has_pipe(pipe) && id < info_.scalers_per_pipe[pipe]; }
  void write_nearest(uint8_t pipe, uint8_t id);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  uint8_t pending_ = 0;     // pipes waiting for pfit_after_vblank
  uint8_t ecc_mask_ = 0;    // of those, the ones that masked the fatal errors (ADL-P)
  uint8_t gating_ = 0;      // of those, the ones that hold the clock-gating bits (version 10)
};

}  // namespace hardware::intel_display_skl
