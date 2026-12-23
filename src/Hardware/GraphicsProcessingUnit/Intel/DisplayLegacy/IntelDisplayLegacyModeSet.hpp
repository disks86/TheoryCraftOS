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

// The mode-set sequence of the GMCH display, Gen2 to Gen4 (docs/Hardware/Intel/DisplayLegacy.md section 12.1), over the parts the
// rest of the unit provides: the timings (5.1), the PLL (12.5), the panel fitter (5.5), the palette (5.6), the watermarks and CxSR
// (12.19, 15.3), the primary plane (5.2), the vblank interrupts (14.1) and the outputs (12.6 to 12.14, through IModeSetEncoder).
//
//   - plan_gmch_pipe(): the pure part: every value the sequence writes, or why the hardware cannot run the request.
//   - IntelDisplayLegacyGmchModeSet: the enable and disable sequences of section 12.1 for each pipe, the i830 rule (both pipes and their
//     PLLs always run: an unused pipe runs a 640x480 dummy mode), taking over the firmware's pipe when its readout (section 7.8) matches
//     the plan ("fastboot"), switching off whatever the firmware lit when it does not, and the temporary 640x480 pipe that CRT load
//     detection needs on parts without hotplug (12.11).
//
// Concurrency: the mode-set object is used under the family unit's mode-set lock, one thread at a time. The interrupt routine of
// DisplayInterrupts may run meanwhile; the object talks to it only through DisplayInterrupts' own thread-side calls.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyColor.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPanelFitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyWatermarks.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

class ChvPhyControl;

// --- Encoders

// What the sequence tells an output about the pipe it is being lit on.
struct EncoderContext {
  uint8_t pipe = 0;
  uint8_t transcoder = 0;           // the CPU transcoder (the pipe, or the Haswell/Broadwell eDP transcoder)
  DisplayMode mode;                 // the mode on the output (the panel's fixed mode for a fitted panel)
  uint32_t bpc = 8;
  uint32_t port_clock_khz = 0;      // the PLL output: the dot clock, or the DisplayPort link rate
  ChvPhyControl* chv_phy = nullptr; // Cherryview: the display's DISPLAY_PHY_CONTROL copy for the PHY steps (section 12.21)
  uint8_t port_pll = 0;             // Haswell/Broadwell HDMI: the WRPLL (0 or 1) the mode set runs for the port (PORT_CLK_SEL)
  uint32_t fdi_lanes = 0;           // Haswell/Broadwell VGA: the FDI lanes to train (section 12.10)
};

// One output's steps in the mode-set sequences ("encoder" steps of section 12.1 to 12.4). Adapters over the port classes of the unit
// are in IntelDisplayLegacyEncoders.hpp. Every step returns a DisplayStatus; a step that fails leaves its port off.
class IModeSetEncoder {
 public:
  // The Output bits the encoder lights (what the readout of section 7.8 finds enabled on the pipe).
  [[nodiscard]] virtual uint32_t outputs() const = 0;
  // What the PLL drives (selects the limit table, p2 and the DPLL mode bits, section 12.5).
  [[nodiscard]] virtual PllOutput pll_output() const = 0;
  // The SDVO rules of section 5.1/12.1 (interlace with field indication, the SDVO TRANS_VSYNCSHIFT).
  [[nodiscard]] virtual bool sdvo_timing() const { return false; }
  // The DisplayPort link the port runs (lanes and rate); empty for every other output. The sequence then uses the fixed DP PLL
  // dividers at that rate and writes the M/N registers (section 12.7).
  [[nodiscard]] virtual Optional<DpLinkConfig> dp_link() const { return {}; }
  // The DisplayPort port number (0 A to 3 D) and whether the sink takes enhanced framing (Cougar Point TRANS_DP_CTL, section 12.6).
  [[nodiscard]] virtual Optional<uint8_t> dp_port() const { return {}; }
  [[nodiscard]] virtual bool dp_enhanced_framing() const { return false; }
  // DisplayPort MST (Haswell/Broadwell, section 12.24): the time slots the stream takes for `mode` at `bpc`; empty for SST and every
  // other output. The sequence then writes the stream's M/N with TU = the slot count (DisplaySkylakeAndLater.md 12.5.5).
  [[nodiscard]] virtual Optional<uint32_t> dp_mst_slots(const DisplayMode&, uint32_t /*bpc*/) const { return {}; }
  // Before the PLL is enabled (Valleyview/Cherryview: the port register without its enable bit and the PHY steps of section 12.21;
  // nothing on the other platforms' ports).
  [[nodiscard]] virtual DisplayStatus pre_pll_enable(const EncoderContext&) { return DisplayStatus::Ok; }
  // Section 12.1 step 3: the port register set up without its enable bit (the LVDS pins powered).
  [[nodiscard]] virtual DisplayStatus pre_enable(const EncoderContext& context) = 0;
  // Step 9: the port enable, panel power on, the backlight.
  [[nodiscard]] virtual DisplayStatus enable(const EncoderContext& context) = 0;
  // Disable step 1: the backlight off, the panel off, and the port off for most outputs.
  [[nodiscard]] virtual DisplayStatus disable(const EncoderContext& context) = 0;
  // Disable step 5: the port off where step 1 did not do it.
  [[nodiscard]] virtual DisplayStatus post_disable(const EncoderContext& context) = 0;
  // After the PLL is off (Valleyview/Cherryview PHY steps).
  [[nodiscard]] virtual DisplayStatus post_pll_disable(const EncoderContext&) { return DisplayStatus::Ok; }

 protected:
  constexpr IModeSetEncoder() = default;
  ~IModeSetEncoder() = default;
};

// --- Pipes across a loss of display state (sections 7.1, 14.1, 15.6, 15.7)

// What the display engine object (IntelDisplayLegacyEngine) needs from the platform's mode-set object when the display loses its
// registers: S3/S4 (15.7), a GT reset on Gen2 to i965GM (14.1) or a function-level reset (15.6). Every mode-set class of the unit
// implements it. The pipes lit before the loss are "kept" (their plan and encoder) and set again with their full enable sequence
// afterwards; nothing is read back from the hardware.
class IPipeLifecycle {
 public:
  // Before the state is lost (suspend): every pipe in use runs its full disable sequence and is kept. Every pipe is disabled even
  // when one fails; the first failure is returned (the pipe is kept all the same, the hardware loses it anyway).
  [[nodiscard]] virtual DisplayStatus suspend_pipes() = 0;
  // After the hardware lost its state without a disable (a reset): every pipe in use is kept and forgotten. The steps of the mode-set
  // object itself (transcoder, PLL, plane, fitter, FDI) are not run, the reset cleared them, and the PLLs are given up without a
  // write; the encoder's disable, post-disable and post-PLL-disable steps still run (where the encoder ran its enable) so that the
  // outputs' own state (panel power timing, PHY lane and clock owners, sink power) follows the loss. On Haswell/Broadwell those encoder
  // steps include the transcoder and DDI function (section 12.4 puts them there). The first encoder failure is returned; every pipe is
  // forgotten whatever it is.
  [[nodiscard]] virtual DisplayStatus forget_pipes() = 0;
  // After section 7 ran again: every kept pipe, in pipe order, gets its enable sequence with its plan and encoder; `gamma` gives a
  // pipe's palette by pipe index (missing or empty: the linear ramp). A pipe whose enable fails stays off; the others are still set,
  // the first failure is returned. The kept set is empty afterwards. Platform rules that need every pipe running (i830) are applied.
  [[nodiscard]] virtual DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) = 0;
  // The kept pipes (bit per pipe).
  [[nodiscard]] virtual uint8_t kept_pipes() const = 0;

 protected:
  constexpr IPipeLifecycle() = default;
  ~IPipeLifecycle() = default;
};

// The kept pipes of one mode-set class: the plan and the encoder of each.
template <typename Plan>
class KeptPipes {
 public:
  static constexpr uint8_t kCapacity = 4;

  void keep(uint8_t pipe, const Plan& plan, IModeSetEncoder& encoder) {
    if (pipe >= kCapacity) [[unlikely]] return;
    slots_[pipe].plan = plan;
    slots_[pipe].encoder = &encoder;
    mask_ = static_cast<uint8_t>(mask_ | (1u << pipe));
  }
  [[nodiscard]] uint8_t mask() const { return mask_; }

  // Calls `enable(plan, encoder, gamma)` for every kept pipe in pipe order and empties the set; the first failure is returned.
  template <typename Enable>
  [[nodiscard]] DisplayStatus restore(ArrayView<const ArrayView<const Rgb16>> gamma, Enable&& enable) {
    DisplayStatus first = DisplayStatus::Ok;
    const uint8_t kept = mask_;
    mask_ = 0;
    for (uint8_t pipe = 0; pipe < kCapacity; ++pipe) {
      if (!(kept & (1u << pipe))) continue;
      Slot& slot = slots_[pipe];
      IModeSetEncoder* encoder = slot.encoder;
      slot.encoder = nullptr;
      const ArrayView<const Rgb16> palette = pipe < gamma.size() ? gamma[pipe] : ArrayView<const Rgb16>{};
      const DisplayStatus status = enable(slot.plan, *encoder, palette);
      if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) [[unlikely]] first = status;
    }
    return first;
  }

 private:
  struct Slot {
    Plan plan{};
    IModeSetEncoder* encoder = nullptr;
  };
  Slot slots_[kCapacity];
  uint8_t mask_ = 0;
};

// --- The GMCH plan (section 12.1 step 1)

struct GmchPipeRequest {
  uint8_t pipe = 0;
  DisplayMode mode;                      // the mode on the output (a fitted LVDS panel: its fixed mode)
  uint16_t source_width = 0;             // PIPESRC (0: the mode's active size); differs from the mode only through the panel fitter
  uint16_t source_height = 0;
  uint32_t bpc = 8;                      // G4x: 6, 8 or 10 (TRANSCONF bpc field); 8 on the parts without the field
  bool dither = false;                   // G4x: dither to the bpc (only below 30 bpp)
  uint32_t reference_khz = 0;            // the PLL input: 0 the platform's DREF (section 3.3); the LVDS SSC clock with LvdsSsc
  PllReference reference = PllReference::Dref;
  bool lvds_dual_link = false;
  uint8_t pixel_multiplier = 1;          // SDVO/HDMI: 1 to 6 (the dot clock is clock * multiplier)
  uint32_t port_clock_khz = 0;           // the PLL target when it is not the dot clock (the TV encoder: the TV mode's clock, 12.13.4)
  uint32_t cdclk_khz = 0;                // the CDCLK, for the double-wide decision of Gen2/Gen3 (0: no check)
  GammaMode gamma = GammaMode::Legacy8;
  FitMode fit = FitMode::Full;           // when the source differs from the mode
  bool fit_dither_18bit = false;         // Gen2/Gen3 18-bit LVDS panel
  bool has_plane = false;                // light the primary plane in step 8
  PrimaryPlane plane;
};

enum class PipePlanCheck : uint8_t {
  Ok,
  WrongPlatform,     // not a platform of the sequence asked for
  NoSuchPipe,
  ModeInvalid,       // validate_mode() refused it (the ModeStatus is in the plan's mode_status)
  ClockTooHigh,      // above what one pipe (double wide where allowed) carries at this CDCLK
  BadBpc,
  GammaUnsupported,  // a palette mode the platform's gamma hardware lacks (or a PCH-only mode)
  NoPll,             // no dividers reach the dot clock (or the DP link rate)
  BadLink,           // DP link lanes or rate the port cannot run, or the mode does not fit the link
  FitterRefused,     // the panel fitter refused the scaling (the FitCheck is in the plan's fit_check)
  PlaneRefused,      // the primary plane check failed (the PlaneCheck is in the plan's plane_check)
  FdiLanes,          // the mode needs more FDI lanes than the link has (section 12.10)
  BadPort,           // an output the platform cannot drive this way (a CPU eDP port on a pipe it cannot use, ...)
};

[[nodiscard]] const char* pipe_plan_check_name(PipePlanCheck check);

struct GmchPipePlan {
  GmchPipeRequest request;
  TimingRegisters timings;
  uint32_t transconf = 0;                // without TRANSCONF_ENABLE (i830: the sequence adds it, its pipes never stop)
  bool double_wide = false;
  PllDividers dividers;
  DpllRegisters dpll;
  uint32_t port_clock_khz = 0;           // the PLL output (dot clock or DP link rate)
  bool has_mn = false;                   // G4x DisplayPort
  LinkMN mn;
  bool fitter = false;                   // the panel fitter scales this pipe
  PanelFit fit;
  GmchFitRegisters fit_registers;
  PrimaryPlaneRegisters plane_registers;
  WmPipe watermark;                      // the pipe as the watermark computation sees it
  ModeStatus mode_status = ModeStatus::Ok;
  FitCheck fit_check = FitCheck::Ok;
  PlaneCheck plane_check = PlaneCheck::Ok;
};

// Section 12.1 step 1 for `request` driven through `encoder`. Pure: nothing is written.
[[nodiscard]] Optional<GmchPipePlan> plan_gmch_pipe(const Chip& chip, const GmchPipeRequest& request, const IModeSetEncoder& encoder,
                                                    PipePlanCheck* why = nullptr);
// The TRANSCONF value of step 2 (without the enable bit).
[[nodiscard]] uint32_t gmch_transconf(Platform platform, const GmchPipeRequest& request, bool double_wide, bool sdvo);
// What read_pipe() finds on a pipe this plan runs (section 7.8), for compare_readout(): the plan's TRANSCONF with the enable bit, its
// timings, fitter, PLL, M/N, the encoder's outputs and its plane.
[[nodiscard]] PipeReadout gmch_expected_readout(const Chip& chip, const GmchPipePlan& plan, uint32_t outputs);
// The 640x480 mode (25.175 MHz, negative syncs) of the i830 dummy pipe and of the temporary load-detection pipe.
[[nodiscard]] DisplayMode gmch_dummy_mode();

// --- The sequences

struct GmchModeSetConfig {
  DisplayInterrupts* interrupts = nullptr;                 // vblank events and underrun reporting (none: not touched)
  const tables::PineviewLatency* pineview_latency = nullptr;   // Pineview CxSR (section 12.19); none: CxSR stays off there
};

// How take_over() ended.
struct TakeoverResult {
  bool adopted = false;          // the firmware's pipe runs the plan: kept running, nothing disabled
  uint32_t mismatch = 0;         // compare_readout() bits when not adopted
  bool firmware_active = false;  // the firmware had the pipe on (it was switched off before the new mode was set)
};

class IntelDisplayLegacyGmchModeSet final : public IPipeLifecycle {
 public:
  IntelDisplayLegacyGmchModeSet(const DisplayIo& io, const GmchModeSetConfig& config);
  IntelDisplayLegacyGmchModeSet(const IntelDisplayLegacyGmchModeSet&) = delete;
  IntelDisplayLegacyGmchModeSet& operator=(const IntelDisplayLegacyGmchModeSet&) = delete;

  // Section 12.1 "Enable a pipe" for a plan of plan_gmch_pipe(). The pipe must not be in use (WrongState; disable it first). `gamma`
  // is the palette (gamma_points(plan.request.gamma) entries) or empty for a linear ramp. Steps that fail undo what was turned on
  // (the PLL, the fitter, the port) and the pipe is left off (i830: back on its dummy mode).
  [[nodiscard]] DisplayStatus enable_pipe(const GmchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma = {});
  // Section 12.1 "Disable a pipe". i830 sets up the dummy mode instead of stopping the pipe and its PLL (step 8). Every step runs
  // after a failure; the first failure is returned.
  [[nodiscard]] DisplayStatus disable_pipe(uint8_t pipe);
  // Section 7.8 with 12.1: reads the pipe; if the firmware runs exactly the plan (compare_readout() 0), the pipe is adopted as it is
  // (watermarks recomputed, vblank events on, the plan's plane programmed when it has one); otherwise whatever the firmware lit on
  // the pipe is switched off and the plan is set with enable_pipe(). `clocks` are the PLL references for the readout.
  [[nodiscard]] DisplayStatus take_over(const GmchPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                        TakeoverResult* result = nullptr, ArrayView<const Rgb16> gamma = {});
  // Section 7.1 step 9 for a pipe the caller does not keep: whatever the firmware lit on `pipe` (read as section 7.8 reads it) is
  // switched off as take_over() switches off a mismatching pipe. Ok when nothing runs there; WrongState for a pipe in use by this object.
  [[nodiscard]] DisplayStatus switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks);
  // Section 12.11 load detection on a part without CRT hotplug. When a pipe of this object already drives `crt` it is used; otherwise
  // a free pipe is lit with the 640x480 mode through `crt` for the detection and switched off again afterwards. WrongState when every
  // pipe is in use by other outputs.
  [[nodiscard]] DisplayStatus detect_crt_load(IntelDisplayLegacyCrtDetect& detect, IVgaPorts& ports, IModeSetEncoder& crt, bool* connected);
  // i830 at initialization: every pipe that is not running gets the dummy mode (section 12.1 step 8, section 16). Nothing elsewhere.
  [[nodiscard]] DisplayStatus keep_pipes_running();

  // The cursor (and the G4x video sprite) as the watermarks should see them; the watermarks are recomputed and written at once.
  [[nodiscard]] DisplayStatus set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor);
  // Recomputes the watermarks for the pipes in use (section 12.19) and writes them, with CxSR off around the change (section 15.3).
  [[nodiscard]] DisplayStatus update_watermarks();

  [[nodiscard]] bool pipe_in_use(uint8_t pipe) const { return pipe < kMaxPipes && pipes_[pipe].in_use; }
  [[nodiscard]] bool dummy_running(uint8_t pipe) const { return pipe < kMaxPipes && pipes_[pipe].dummy; }
  [[nodiscard]] const GmchPipePlan* plan(uint8_t pipe) const { return pipe_in_use(pipe) ? &pipes_[pipe].plan : nullptr; }
  // The output a pipe in use drives (nullptr when the pipe is not in use).
  [[nodiscard]] IModeSetEncoder* encoder(uint8_t pipe) const { return pipe_in_use(pipe) ? pipes_[pipe].encoder : nullptr; }
  [[nodiscard]] uint8_t pipe_count() const { return pipe_count_; }
  [[nodiscard]] bool cxsr_enabled() const { return cxsr_; }

  // IPipeLifecycle. i830: suspend leaves the dummy mode on the disabled pipes as disable_pipe() does; forget and resume know that
  // the loss stopped the dummy pipes, and resume lights the dummy mode again on every pipe left unused (keep_pipes_running()).
  [[nodiscard]] DisplayStatus suspend_pipes() override;
  [[nodiscard]] DisplayStatus forget_pipes() override;
  [[nodiscard]] DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) override;
  [[nodiscard]] uint8_t kept_pipes() const override { return kept_.mask(); }

 private:
  struct PipeState {
    bool in_use = false;
    bool dummy = false;          // i830: the 640x480 dummy mode runs
    GmchPipePlan plan;
    IModeSetEncoder* encoder = nullptr;
    uint8_t plane = 0;           // the primary plane lit on the pipe (Gen2/Gen3 may swap)
    bool plane_on = false;
    WmPlane sprite;              // as set_plane_watermark_state() gave them
    WmPlane cursor;
  };

  [[nodiscard]] EncoderContext context_of(const GmchPipePlan& plan) const;
  void write_pipe_registers(const GmchPipePlan& plan, bool keep_running);
  [[nodiscard]] DisplayStatus load_palette(const GmchPipePlan& plan, ArrayView<const Rgb16> gamma);
  [[nodiscard]] DisplayStatus wait_scanline_moves(uint8_t pipe);
  [[nodiscard]] DisplayStatus wait_scanline_stops(uint8_t pipe);
  [[nodiscard]] DisplayStatus wait_vblank(uint8_t pipe, const DisplayMode& mode);
  [[nodiscard]] DisplayStatus stop_transcoder(uint8_t pipe);
  [[nodiscard]] DisplayStatus run_dummy(uint8_t pipe);
  [[nodiscard]] DisplayStatus switch_off_firmware(const PipeReadout& readout);
  void set_underruns(uint8_t pipe, bool enabled);
  [[nodiscard]] bool compute_plan(WmPlan* out) const;
  // Computes and writes the watermarks with CxSR off (a vblank waited for when it was on); remembers whether the plan allows CxSR.
  [[nodiscard]] DisplayStatus write_watermarks();
  [[nodiscard]] DisplayStatus enable_cxsr_if_allowed();

  DisplayIo io_;
  GmchModeSetConfig config_;
  uint8_t pipe_count_ = 2;
  PipeState pipes_[kMaxPipes];
  bool cxsr_ = false;
  bool cxsr_allowed_ = false;
  KeptPipes<GmchPipePlan> kept_;
};

}  // namespace hardware::intel_display_legacy
