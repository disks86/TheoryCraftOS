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

// The mode-set sequence of Ironlake, Sandy Bridge and Ivy Bridge (docs/Hardware/Intel/DisplayLegacy.md section 12.3): a CPU pipe
// feeding either the CPU eDP port A directly or, through the FDI link (12.10), a PCH transcoder and a PCH port (VGA, LVDS, HDMI/DVI,
// DisplayPort B to D).
//
//   - plan_pch_pipe(): the pure part: TRANSCONF, the PCH PLL dividers, the FDI lanes and M/N, the DP M/N (CPU M/N for eDP, PCH
//     transcoder M/N for a PCH DP port), the Cougar Point TRANS_DP_CTL, the panel fitter window, the primary plane, or why not.
//   - IntelDisplayLegacyPchModeSet: the enable and disable sequences with the FDI and PCH ordering of section 12.3, the PCH PLL sharing
//     of Cougar Point (PchPllPool), the Ivy Bridge FDI B/C lane bifurcation, CPU and PCH FIFO underrun reporting masked for the duration
//     (section 16), the ILK watermarks (12.19), and the fastboot takeover of the firmware's pipe (7.8).
//
// Concurrency: used under the family unit's mode-set lock, one thread at a time (as IntelDisplayLegacyGmchModeSet).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"

namespace hardware::intel_display_legacy {

struct PchPipeRequest {
  uint8_t pipe = 0;
  DisplayMode mode;                      // the mode on the output (a fitted panel: its fixed mode)
  uint16_t source_width = 0;             // PIPESRC (0: the mode's active size)
  uint16_t source_height = 0;
  uint32_t bpc = 8;                      // 6, 8, 10 or 12 (TRANSCONF bpc; also the FDI and DP stream depth)
  bool dither = false;                   // dither to the bpc (below 30 bpp)
  bool limited_range = false;            // TRANSCONF_COLOR_RANGE_SELECT (ignored for SDVO, which sets the range in the device)
  bool ycbcr_output = false;             // output colour space YUV709
  uint8_t msa_timing_delay = 0;          // TRANSCONF_MSA_TIMING_DELAY (VBT eDP), 0 to 3
  uint32_t reference_khz = 0;            // the PCH PLL input: 0 the 120 MHz reference; 100000/120000 for an LVDS SSC reference
  PllReference reference = PllReference::Dref;
  bool lvds_dual_link = false;
  uint8_t pixel_multiplier = 1;          // SDVO/HDMI 1 to 6
  uint32_t cdclk_khz = 0;                // for the pipe clock limit (0: no check)
  uint32_t fdi_link_khz = 0;             // FDI link clock: 0 the platform's (Ironlake must give it, from FDI_PLL_BIOS_0)
  uint32_t fdi_lanes_b = 0;              // Ivy Bridge: FDI lanes pipes B and C use besides this one (0: none)
  uint32_t fdi_lanes_c = 0;
  GammaMode gamma = GammaMode::Legacy8;
  FitMode fit = FitMode::Full;
  bool has_plane = false;
  PrimaryPlane plane;
};

struct PchPipePlan {
  PchPipeRequest request;
  TimingRegisters timings;
  uint32_t transconf = 0;                // without TRANSCONF_ENABLE
  bool pch = false;                      // through FDI to the PCH (every output but the CPU eDP port A)
  bool cpu_edp = false;
  uint32_t fdi_lanes = 0;
  bool has_cpu_mn = false;               // PIPE_DATA_M1 and friends: FDI M/N for PCH outputs, DP M/N for CPU eDP
  LinkMN cpu_mn;
  bool has_pch_mn = false;               // PCH transcoder M/N of a PCH DisplayPort port
  LinkMN pch_mn;
  bool has_trans_dp_ctl = false;         // Cougar Point DisplayPort
  uint32_t trans_dp_ctl = 0;
  PchTranscoderSettings pch_settings;
  PllDividers dividers;                  // the PCH PLL (not for CPU eDP, whose PLL is the port's)
  DpllRegisters dpll;
  uint32_t port_clock_khz = 0;           // the PLL output (the dot clock, or the DP link rate)
  bool fitter = false;
  PanelFit fit;
  PchFitRegisters fit_registers;
  PrimaryPlaneRegisters plane_registers;
  WmPipe watermark;
  ModeStatus mode_status = ModeStatus::Ok;
  FitCheck fit_check = FitCheck::Ok;
  PlaneCheck plane_check = PlaneCheck::Ok;
};

// Section 12.3 step 1 for `request` driven through `encoder`. Pure.
[[nodiscard]] Optional<PchPipePlan> plan_pch_pipe(const Chip& chip, const PchPipeRequest& request, const IModeSetEncoder& encoder,
                                                  PipePlanCheck* why = nullptr);
// TRANSCONF of step 1 without the enable bit.
[[nodiscard]] uint32_t pch_transconf(const PchPipeRequest& request, bool sdvo);
// What read_pipe() finds on a pipe this plan runs, with the PCH PLL `pll` driving it (ignored for CPU eDP).
[[nodiscard]] PipeReadout pch_expected_readout(const Chip& chip, const PchPipePlan& plan, uint32_t outputs, uint8_t pll);

struct PchModeSetConfig {
  DisplayInterrupts* interrupts = nullptr;   // vblank events, CPU and PCH underrun reporting (none: not touched)
  const IlkLatencies* latencies = nullptr;   // watermark latencies (none: read from MLTR/SSKPD at each update)
};

class IntelDisplayLegacyPchModeSet final : public IPipeLifecycle {
 public:
  IntelDisplayLegacyPchModeSet(const DisplayIo& io, const PchModeSetConfig& config);
  IntelDisplayLegacyPchModeSet(const IntelDisplayLegacyPchModeSet&) = delete;
  IntelDisplayLegacyPchModeSet& operator=(const IntelDisplayLegacyPchModeSet&) = delete;

  // Section 12.3 "Enable". The pipe must be off and not in use (WrongState), a PCH PLL must be free or shared with the same values
  // (WrongState), and on Ivy Bridge the FDI lanes must fit beside the pipes in use (WrongState). Failures before the CPU transcoder runs
  // undo what was turned on; later failures run the whole disable sequence. FDI training failures return LinkFailed.
  [[nodiscard]] DisplayStatus enable_pipe(const PchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma = {});
  // Section 12.3 "Disable". Every step runs; the first failure is returned.
  [[nodiscard]] DisplayStatus disable_pipe(uint8_t pipe);
  // Section 7.8: adopts the firmware's pipe when its readout matches the plan, else switches off what the firmware lit on it (ports by
  // their enable bits, transcoder, fitter, FDI, PCH transcoder, PLLs) and sets the plan.
  [[nodiscard]] DisplayStatus take_over(const PchPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                        TakeoverResult* result = nullptr, ArrayView<const Rgb16> gamma = {});
  // Section 7.1 step 9 for a pipe the caller does not keep: whatever the firmware lit on `pipe` (read as section 7.8 reads it) is
  // switched off as take_over() switches off a mismatching pipe. Ok when nothing runs there; WrongState for a pipe in use by this object.
  [[nodiscard]] DisplayStatus switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks);
  // Recomputes and writes the ILK watermarks for the pipes in use (section 12.19).
  [[nodiscard]] DisplayStatus update_watermarks();
  // The sprite and cursor as the watermarks should see them; written at once.
  [[nodiscard]] DisplayStatus set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor);

  [[nodiscard]] bool pipe_in_use(uint8_t pipe) const { return pipe < kMaxPipes && pipes_[pipe].in_use; }
  [[nodiscard]] const PchPipePlan* plan(uint8_t pipe) const { return pipe_in_use(pipe) ? &pipes_[pipe].plan : nullptr; }
  [[nodiscard]] Optional<uint8_t> pll_of(uint8_t pipe) const { return pool_.pll_of(pipe); }
  // FDI link clock of this machine (section 12.10: Ironlake from FDI_PLL_BIOS_0, else 270000), for PchPipeRequest::fdi_link_khz.
  [[nodiscard]] uint32_t fdi_link_khz() const;
  // The FDI lanes pipe `pipe` uses now (0: not in use or no FDI), for PchPipeRequest::fdi_lanes_b/c.
  [[nodiscard]] uint32_t fdi_lanes_in_use(uint8_t pipe) const;

  // IPipeLifecycle. forget_pipes() also gives up the PCH PLLs of the forgotten pipes (the reset switched them off).
  [[nodiscard]] DisplayStatus suspend_pipes() override;
  [[nodiscard]] DisplayStatus forget_pipes() override;
  [[nodiscard]] DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) override;
  [[nodiscard]] uint8_t kept_pipes() const override { return kept_.mask(); }

 private:
  // What runs on the pipe (the disable sequence undoes exactly these).
  struct PipeState {
    bool in_use = false;
    PchPipePlan plan;
    IModeSetEncoder* encoder = nullptr;
    bool encoder_prepared = false;
    bool fdi_pll = false;
    bool fitter = false;
    bool transcoder = false;
    bool fdi_link = false;
    bool pll_reserved = false;
    bool pll_selected = false;
    bool trans_dp = false;
    bool pch_transcoder = false;
    bool plane_on = false;
    bool events = false;
    WmPlane sprite, cursor;
  };

  [[nodiscard]] EncoderContext context_of(const PchPipePlan& plan) const;
  void write_cpu_registers(const PchPipePlan& plan);
  [[nodiscard]] DisplayStatus load_palette(const PchPipePlan& plan, ArrayView<const Rgb16> gamma);
  [[nodiscard]] DisplayStatus stop_transcoder(uint8_t pipe);
  [[nodiscard]] DisplayStatus teardown(uint8_t pipe);
  [[nodiscard]] DisplayStatus enable_pch_side(uint8_t pipe);
  [[nodiscard]] DisplayStatus switch_off_firmware(const PipeReadout& readout);
  void set_underruns(uint8_t pipe, bool pch, bool enabled);

  DisplayIo io_;
  PchModeSetConfig config_;
  uint8_t pipe_count_ = 2;
  PipeState pipes_[kMaxPipes];
  PchPllPool pool_;
  Rgb16 ramp_[1024];   // the linear ramp loaded when no palette is given (Precision10 and Split take 1024 entries)
  KeptPipes<PchPipePlan> kept_;
};

}  // namespace hardware::intel_display_legacy
