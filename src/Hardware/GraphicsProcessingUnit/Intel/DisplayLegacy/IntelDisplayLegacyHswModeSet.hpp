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

// The mode-set sequence of Haswell and Broadwell (docs/Hardware/Intel/DisplayLegacy.md section 12.4): a pipe feeding its own CPU
// transcoder (or, from any pipe, the eDP transcoder) and a DDI port (12.8): DisplayPort and eDP from an LCPLL tap, HDMI/DVI from a
// WRPLL (12.9), or the VGA DAC of the Lynx Point PCH through FDI on DDI E from the SPLL (12.10).
//
//   - plan_hsw_pipe(): the pure part: TRANSCONF, Broadwell PIPE_MISC, TRANS_MULT, the CHICKEN_TRANS frame start delay, the port PLL
//     (LCPLL tap, WRPLL dividers, SPLL), the DP or FDI M/N, the FDI lanes, the panel fitter, the primary plane, WM_LINETIME, the pipe as
//     the watermarks see it, or why not.
//   - IntelDisplayLegacyHswModeSet: enable and disable in the order of section 12.4, the two WRPLLs shared between ports that need the
//     same clock and the SPLL kept while VGA uses it, CPU (and for VGA, PCH) underrun reporting off for the duration, the ILK-style
//     watermarks (12.19), the Haswell "workaround pipe" wait (step 7), and the fastboot takeover (7.8). On these parts the encoder's
//     enable() turns the transcoder on (TRANS_DDI_FUNC_CTL then TRANSCONF_ENABLE, section 12.8) and its disable() turns it off.
//
// Concurrency: used under the family unit's mode-set lock, one thread at a time (as the other mode-set objects).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"

namespace hardware::intel_display_legacy {

// CHICKEN_TRANS HSW_FRAME_START_DELAY (bits 28:27, value = delay - 1). The document names the field but not its bits; they were
// settled from the reference driver and match the TRANSCONF frame start delay field (see the status file).
inline constexpr driver::RegisterField kHswFrameStartDelayField{27, 2};

struct HswPipeRequest {
  uint8_t pipe = 0;
  uint8_t transcoder = 0;                // the pipe's own transcoder, or kTranscoderEdp (DDI A only)
  DisplayMode mode;                      // the mode on the output (a fitted panel: its fixed mode)
  uint16_t source_width = 0;             // PIPESRC (0: the mode's active size)
  uint16_t source_height = 0;
  uint32_t bpc = 8;                      // 6, 8, 10 or 12 (TRANS_DDI_FUNC_CTL; VGA through FDI 6 or 8)
  bool dither = false;                   // dither to the bpc (below 30 bpp)
  bool ycbcr_output = false;             // TRANSCONF output colour space YUV (bit 11)
  uint8_t pixel_multiplier = 1;          // HDMI 1 to 6 (TRANS_MULT; not on the eDP transcoder)
  uint8_t frame_start_delay = 1;         // 1 to 4 (CHICKEN_TRANS)
  uint32_t cdclk_khz = 0;                // the CDCLK: the pipe clock limit and the IPS line time of WM_LINETIME (0: no check, IPS 0)
  GammaMode gamma = GammaMode::Legacy8;
  FitMode fit = FitMode::Full;
  bool has_plane = false;
  PrimaryPlane plane;
};

enum class HswPortPll : uint8_t { Lcpll, Wrpll, Spll };

struct HswPipePlan {
  HswPipeRequest request;
  TimingRegisters timings;
  uint32_t transconf = 0;                // without TRANSCONF_ENABLE
  bool has_pipe_misc = false;            // Broadwell
  uint32_t pipe_misc = 0;
  uint32_t trans_mult = 0;               // pixel multiplier - 1 (not written for the eDP transcoder)
  HswPortPll pll = HswPortPll::Lcpll;
  WrpllDividers wrpll;                   // HswPortPll::Wrpll
  uint32_t wrpll_value = 0;              // encode_wrpll() of it (the sharing key)
  uint32_t port_clock_khz = 0;           // DP link rate, HDMI TMDS clock, FDI link clock (270000)
  uint32_t fdi_lanes = 0;                // VGA: the FDI lanes (1 or 2)
  bool has_mn = false;                   // DP M/N, or the FDI M/N for VGA
  bool dp = false;
  LinkMN mn;
  bool fitter = false;
  PanelFit fit;
  PchFitRegisters fit_registers;
  PrimaryPlaneRegisters plane_registers;
  WmPipe watermark;
  uint32_t linetime = 0;                 // WM_LINETIME
  ModeStatus mode_status = ModeStatus::Ok;
  FitCheck fit_check = FitCheck::Ok;
  PlaneCheck plane_check = PlaneCheck::Ok;
};

// Section 12.4 for `request` driven through `encoder`. Pure.
[[nodiscard]] Optional<HswPipePlan> plan_hsw_pipe(const Chip& chip, const HswPipeRequest& request, const IModeSetEncoder& encoder,
                                                  PipePlanCheck* why = nullptr);
// TRANSCONF of step 4 without the enable bit: interlace (TRANSCONF_INTERLACE_IF_ID_ILK in bits 22:21), the YUV colour space bit, the
// dithering bits below 30 bpp.
[[nodiscard]] uint32_t hsw_transconf(const HswPipeRequest& request);
// Broadwell PIPE_MISC of step 3: the bpc code (6, 8, 10; 12 bpc takes the 8 bpc code, as dithering never applies there) and dithering.
[[nodiscard]] uint32_t bdw_pipe_misc(const HswPipeRequest& request);
// What read_pipe() finds on a pipe this plan runs with WRPLL `wrpll` (ignored for the other PLLs).
[[nodiscard]] PipeReadout hsw_expected_readout(const Chip& chip, const HswPipePlan& plan, uint32_t outputs, uint8_t wrpll);

struct HswModeSetConfig {
  DisplayInterrupts* interrupts = nullptr;   // vblank events, CPU and PCH underrun reporting (none: not touched)
  const IlkLatencies* latencies = nullptr;   // watermark latencies (none: read from SSKPD at each update)
};

class IntelDisplayLegacyHswModeSet final : public IPipeLifecycle {
 public:
  IntelDisplayLegacyHswModeSet(const DisplayIo& io, const HswModeSetConfig& config);
  IntelDisplayLegacyHswModeSet(const IntelDisplayLegacyHswModeSet&) = delete;
  IntelDisplayLegacyHswModeSet& operator=(const IntelDisplayLegacyHswModeSet&) = delete;

  // Section 12.4 enable. The pipe must be free, its transcoder off (WrongState), and for HDMI a WRPLL free or running the same
  // dividers (WrongState); the eDP transcoder can be used by one pipe at a time. A failure before the encoder's enable undoes what was
  // turned on; a failure in it or after it runs the disable sequence.
  [[nodiscard]] DisplayStatus enable_pipe(const HswPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma = {});
  // Section 12.4 disable: the plane and vblank events off, the encoder's disable (transcoder, DDI function, fitter, port) and
  // post-disable, the port PLL off when its last user goes, the watermarks. Every step runs; the first failure is returned. A pipe
  // adopted from the firmware is switched off from its registers as take_over() switches off a mismatching one (its encoder object
  // never ran its steps); an eDP panel's power and backlight stay with the caller's PPS and backlight objects then.
  [[nodiscard]] DisplayStatus disable_pipe(uint8_t pipe);
  // Section 7.8: adopts the firmware's pipe when its readout matches the plan (the WRPLL it runs is taken over as in use); otherwise
  // switches off what the firmware lit (plane, transcoder, DDI function, fitter, the port's buffer and clock, the VGA path, the PLL
  // when nothing else uses it) and sets the plan.
  [[nodiscard]] DisplayStatus take_over(const HswPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                        TakeoverResult* result = nullptr, ArrayView<const Rgb16> gamma = {});
  // Section 7.1 step 9 for a pipe the caller does not keep: whatever the firmware lit on `pipe` (read as section 7.8 reads it) is
  // switched off as take_over() switches off a mismatching pipe. Ok when nothing runs there; WrongState for a pipe in use by this object.
  [[nodiscard]] DisplayStatus switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks);
  [[nodiscard]] DisplayStatus update_watermarks();
  [[nodiscard]] DisplayStatus set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor);

  [[nodiscard]] bool pipe_in_use(uint8_t pipe) const { return pipe < kMaxPipes && pipes_[pipe].in_use; }
  [[nodiscard]] const HswPipePlan* plan(uint8_t pipe) const { return pipe_in_use(pipe) ? &pipes_[pipe].plan : nullptr; }
  // The pipes using WRPLL `pll` (0 or 1), and whether the SPLL is in use.
  [[nodiscard]] uint32_t wrpll_users(uint8_t pll) const { return pll < 2 ? wrpll_[pll].users : 0; }
  [[nodiscard]] bool spll_in_use() const { return spll_users_ != 0; }

  // IPipeLifecycle. forget_pipes() drops the WRPLL and SPLL users of the forgotten pipes without writing (the reset switched the PLLs
  // off); a pipe adopted from the firmware has no encoder steps to run (its encoder never ran them) and is kept like the others.
  [[nodiscard]] DisplayStatus suspend_pipes() override;
  [[nodiscard]] DisplayStatus forget_pipes() override;
  [[nodiscard]] DisplayStatus resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) override;
  [[nodiscard]] uint8_t kept_pipes() const override { return kept_.mask(); }

 private:
  struct PipeState {
    bool in_use = false;
    HswPipePlan plan;
    IModeSetEncoder* encoder = nullptr;
    uint8_t wrpll = 0;
    bool plane_on = false;
    bool events = false;
    bool adopted = false;   // taken over from the firmware: the encoder never ran its steps, so the pipe is switched off by its registers
    WmPlane sprite, cursor;
  };
  struct WrpllState {
    uint32_t users = 0;
    uint32_t value = 0;
  };

  [[nodiscard]] EncoderContext context_of(const HswPipePlan& plan, uint8_t wrpll) const;
  [[nodiscard]] Optional<uint8_t> pick_wrpll(const HswPipePlan& plan) const;
  [[nodiscard]] DisplayStatus acquire_pll(const HswPipePlan& plan, uint8_t wrpll);
  [[nodiscard]] DisplayStatus release_pll(const HswPipePlan& plan, uint8_t wrpll);
  void write_transcoder(const HswPipePlan& plan);
  [[nodiscard]] DisplayStatus load_palette(const HswPipePlan& plan, ArrayView<const Rgb16> gamma);
  [[nodiscard]] DisplayStatus switch_off_firmware(const PipeReadout& readout);
  void set_underruns(const HswPipePlan& plan, bool enabled);
  [[nodiscard]] bool transcoder_taken(uint8_t transcoder, uint8_t except_pipe) const;

  DisplayIo io_;
  HswModeSetConfig config_;
  uint8_t pipe_count_ = 3;
  PipeState pipes_[kMaxPipes];
  WrpllState wrpll_[2];
  uint32_t spll_users_ = 0;
  Rgb16 ramp_[1024];   // the linear ramp loaded when no palette is given
  KeptPipes<HswPipePlan> kept_;
};

}  // namespace hardware::intel_display_legacy
