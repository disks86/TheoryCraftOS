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

// The mode-set sequence of Valleyview and Cherryview (docs/Hardware/Intel/DisplayLegacy.md section 12.2): a GMCH-style pipe whose PLL
// is in the DPIO PHY (12.5), whose HDMI and DisplayPort lanes are programmed over the IOSF sideband around the PLL (12.21), and whose
// watermarks are the Valleyview/Cherryview FIFO split with its power levels (12.19).
//
//   - plan_vlv_pipe(): the pure part: TRANSCONF, the DPIO dividers (searched, or the fixed DisplayPort dividers), DPLL and DPLL_MD,
//     the DisplayPort M/N (PIPE_DATA_M1 of the pipe's transcoder), the panel fitter, the primary plane, the pipe as the watermarks see
//     it, or why the hardware cannot run the request.
//   - IntelDisplayLegacyVlvModeSet: enable and disable in the order of section 12.2, the PHY steps through the encoder's pre-PLL-enable
//     and post-PLL-disable, the watermark transition of 12.19 (CxSR, PM5 and DDR DVFS off around a change, on again when the plan
//     allows), underrun reporting off for the duration (section 16), and the fastboot takeover of the firmware's pipe (7.8).
//
// Concurrency: used under the family unit's mode-set lock, one thread at a time (as IntelDisplayLegacyGmchModeSet).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvWatermarks.hpp"

namespace hardware::intel_display_legacy {

struct VlvPipeRequest {
  uint8_t pipe = 0;
  DisplayMode mode;                      // the mode on the output (a fitted eDP panel: its fixed mode)
  uint16_t source_width = 0;             // PIPESRC (0: the mode's active size); differs from the mode only through the panel fitter
  uint16_t source_height = 0;
  uint32_t bpc = 8;                      // 6, 8 or 10 (TRANSCONF bpc field, as G4x)
  bool dither = false;                   // dither to the bpc (below 30 bpp)
  bool limited_range = false;            // TRANSCONF_COLOR_RANGE_SELECT
  uint8_t pixel_multiplier = 1;          // HDMI 1 to 6 (DPLL_MD)
  uint32_t cdclk_khz = 0;                // for the pipe clock limit (0: no check)
  GammaMode gamma = GammaMode::Legacy8;
  FitMode fit = FitMode::Full;
  bool has_plane = false;
  PrimaryPlane plane;
};

struct VlvPipePlan {
  VlvPipeRequest request;
  TimingRegisters timings;
  uint32_t transconf = 0;                // without TRANSCONF_ENABLE
  PllOutput output = PllOutput::Hdmi;
  PllDividers dividers;
  DpllRegisters dpll;                    // DPLL (vlv_chv_dpll) and DPLL_MD (the pixel multiplier)
  uint32_t port_clock_khz = 0;           // the PLL output: the TMDS/dot clock, or the DisplayPort link rate
  uint32_t lanes = 4;                    // the PHY lanes the port uses (HDMI and VGA 4, DisplayPort its link width)
  bool has_mn = false;                   // DisplayPort
  LinkMN mn;
  bool fitter = false;
  PanelFit fit;
  GmchFitRegisters fit_registers;
  PrimaryPlaneRegisters plane_registers;
  VlvPipe watermark;                     // the pipe as the watermark computation sees it
  ModeStatus mode_status = ModeStatus::Ok;
  FitCheck fit_check = FitCheck::Ok;
  PlaneCheck plane_check = PlaneCheck::Ok;
};

// Section 12.2 step 1 for `request` driven through `encoder`. Pure: nothing is written. A DSI output (PllOutput::Dsi) gets no DPLL: its
// pipe is clocked by the DSI PLL of section 12.22, which the encoder (IntelDisplayLegacyDsi) runs in its pre-enable; the request's mode
// is then plan_dsi's pipe mode and the pixel multiplier 1.
[[nodiscard]] Optional<VlvPipePlan> plan_vlv_pipe(const Chip& chip, const VlvPipeRequest& request, const IModeSetEncoder& encoder,
                                                  PipePlanCheck* why = nullptr);
// TRANSCONF of step 1 without the enable bit: the G4x bits (bpc 6/8/10, dithering below 30 bpp, interlace with sync shift, the 10-bit
// gamma bit) plus TRANSCONF_COLOR_RANGE_SELECT for a limited-range output.
[[nodiscard]] uint32_t vlv_transconf(const VlvPipeRequest& request);
// What read_pipe() finds on a pipe this plan runs (section 7.8), for compare_readout().
[[nodiscard]] PipeReadout vlv_expected_readout(const Chip& chip, const VlvPipePlan& plan, uint32_t outputs);

struct VlvModeSetConfig {
  DisplayInterrupts* interrupts = nullptr;   // vblank events and underrun reporting (none: not touched)
  ChvPhyControl* chv_phy = nullptr;          // Cherryview: the display's DISPLAY_PHY_CONTROL copy (required there)
  ChvDpllMdShadow* chv_dpll_md = nullptr;    // Cherryview: the display's DPLL_MD copy (required there)
};

class IntelDisplayLegacyVlvModeSet final : public IPipeLifecycle, private IVblankWaiter {
 public:
  IntelDisplayLegacyVlvModeSet(const DisplayIo& io, const VlvModeSetConfig& config);
  IntelDisplayLegacyVlvModeSet(const IntelDisplayLegacyVlvModeSet&) = delete;
  IntelDisplayLegacyVlvModeSet& operator=(const IntelDisplayLegacyVlvModeSet&) = delete;

  // Section 12.2 enable for a plan of plan_vlv_pipe(). The pipe must not be in use and its transcoder off (WrongState); Cherryview
  // needs the PHY control and DPLL_MD copies of the config (InvalidArgument). A failure before the transcoder runs undoes what was
  // turned on (port, PLL, PHY clocks); a later failure runs the whole disable sequence.
  [[nodiscard]] DisplayStatus enable_pipe(const VlvPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma = {});
  // Section 12.2 disable (the reverse, the PLL after the encoder's post-disable, then the PHY's post-PLL-disable). Every step runs; the
  // first failure is returned.
  [[nodiscard]] DisplayStatus disable_pipe(uint8_t pipe);
  // Section 7.8: adopts the firmware's pipe when its readout matches the plan, else switches off what the firmware lit on it (plane,
  // ports by their enable bits with their PHY lanes reset, transcoder, fitter, PLL) and sets the plan.
  [[nodiscard]] DisplayStatus take_over(const VlvPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                        TakeoverResult* result = nullptr, ArrayView<const Rgb16> gamma = {});
  // Section 7.1 step 9 for a pipe the caller does not keep: whatever the firmware lit on `pipe` (read as section 7.8 reads it) is
  // switched off as take_over() switches off a mismatching pipe. Ok when nothing runs there; WrongState for a pipe in use by this object.
  [[nodiscard]] DisplayStatus switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks);
  // The sprites and the cursor as the watermarks should see them; the watermarks are recomputed and applied at once.
  [[nodiscard]] DisplayStatus set_plane_watermark_state(uint8_t pipe, const VlvPlane& sprite0, const VlvPlane& sprite1, const VlvPlane& cursor);
  // Recomputes the watermarks for the pipes in use and runs the transition of section 12.19.
  [[nodiscard]] DisplayStatus update_watermarks();

  [[nodiscard]] bool pipe_in_use(uint8_t pipe) const { return pipe < kMaxPipes && pipes_[pipe].in_use; }
  [[nodiscard]] const VlvPipePlan* plan(uint8_t pipe) const { return pipe_in_use(pipe) ? &pipes_[pipe].plan : nullptr; }
  // The power levels the last watermark transition left in force.
  [[nodiscard]] const VlvPowerState& power_state() const { return power_; }

  // IPipeLifecycle. resume_pipes() reads the CxSR, PM5 and DDR DVFS state again first (read_vlv_power_state), since the watermark
  // transitions start from it and the loss may have changed it.
  [[nodiscard]] DisplayStatus suspend_pipes() override;
  [[nodiscard]] DisplayStatus forget_pipes() override;
  [[nodiscard]] DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) override;
  [[nodiscard]] uint8_t kept_pipes() const override { return kept_.mask(); }

 private:
  struct PipeState {
    bool in_use = false;
    VlvPipePlan plan;
    IModeSetEncoder* encoder = nullptr;
    bool plane_on = false;
    VlvPlane sprite0, sprite1, cursor;
  };

  void wait_vblank() override;
  [[nodiscard]] EncoderContext context_of(const VlvPipePlan& plan) const;
  void write_pipe_registers(const VlvPipePlan& plan);
  [[nodiscard]] DisplayStatus pll_enable(const VlvPipePlan& plan);
  [[nodiscard]] DisplayStatus pll_disable(uint8_t pipe, PllOutput output);
  [[nodiscard]] DisplayStatus load_palette(const VlvPipePlan& plan, ArrayView<const Rgb16> gamma);
  [[nodiscard]] DisplayStatus stop_transcoder(uint8_t pipe);
  [[nodiscard]] DisplayStatus switch_off_firmware(const PipeReadout& readout);
  [[nodiscard]] DisplayStatus write_watermarks();
  void set_underruns(uint8_t pipe, bool enabled);

  DisplayIo io_;
  VlvModeSetConfig config_;
  uint8_t pipe_count_ = 2;
  PipeState pipes_[kMaxPipes];
  VlvPowerState power_;
  DisplayStatus vblank_status_ = DisplayStatus::Ok;   // the last wait_vblank() the watermark transition asked for
  KeptPipes<VlvPipePlan> kept_;
};

}  // namespace hardware::intel_display_legacy
