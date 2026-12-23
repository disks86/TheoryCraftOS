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

// The integrated TV encoder of i915GM, i945GM, i965GM and GM45 (docs/Hardware/Intel/DisplayLegacy.md section 12.13.4; the modes, colour
// tables and the filter in DisplayLegacy.Tv.md, generated into IntelDisplayLegacyTvTables.hpp):
//
//   - the TV standards (one generated mode each), the 1 Hz refresh rule, the Gen3 refusal of the oversample-1 modes;
//   - plan_tv(): the pipe timing of a TV mode (steps 1 and 2), the margins and the vertical filter bypass (step 3), the scaling to the
//     requested source size (step 4) and the port clock (step 5); pure;
//   - tv_registers(): every value pre-enable writes (TV_CTL, the timing, subcarrier, colour, level, filter and window registers);
//   - IntelDisplayLegacyTv: presence (fuses, VBT, the TV_DAC state-change bit), pre-enable, enable, disable and load detection;
//   - IntelDisplayLegacyTvEncoder: the encoder in the GMCH mode set of section 12.1; detect_tv_connector() lights a temporary pipe
//     for the load detection when no pipe drives the TV.
//
// The TV standard cannot be detected; the user chooses it. Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTvTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// The TV standards, in the order of DisplayLegacy.Tv.md section 1 (the index into tv::kTvModes).
enum class TvStandard : uint8_t {
  NtscM,
  Ntsc443,
  NtscJ,
  PalM,
  PalN,
  Pal,
  Progressive480,
  Progressive576,
  Progressive720At60,
  Progressive720At50,
  Interlaced1080At50,
  Interlaced1080At60,
  Progressive1080At30,
  Progressive1080At50,
  Progressive1080At60,
};
inline constexpr uint8_t kTvStandardCount = 15;
static_assert(sizeof(tv::kTvModes) / sizeof(tv::kTvModes[0]) == kTvStandardCount, "one TvStandard per generated TV mode");

// The connector the encoder drives (TV_CTL bits 29:28), as load detection reports it.
enum class TvConnector : uint8_t { Composite, SVideo, Component };

[[nodiscard]] const tv::TvMode& tv_mode(TvStandard standard);
// Whether the platform offers the standard: a TV platform, and not an oversample-1 mode (1080p@50/60) on Gen3.
[[nodiscard]] bool tv_standard_supported(Platform platform, TvStandard standard);
// The active lines of the TV mode: nbr_end + 1, twice that when interlaced.
[[nodiscard]] uint32_t tv_vdisplay(const tv::TvMode& mode);
// Steps 1 and 2: the pipe timing the TV mode itself corresponds to (progressive, no sync polarities).
[[nodiscard]] DisplayMode tv_native_mode(const tv::TvMode& mode);
// The refresh rate of a pipe mode in whole hertz (rounded; doubled for an interlaced mode), 0 for a malformed one.
[[nodiscard]] uint32_t mode_refresh_hz(const DisplayMode& mode);
// Section 12.13.4: a requested mode is accepted only within 1 Hz of the TV mode's refresh.
[[nodiscard]] bool tv_refresh_accepted(const tv::TvMode& tv, const DisplayMode& requested);

// The margins of the TV picture inside the TV mode's active area (defaults of section 12.13.4 step 3).
struct TvMargins {
  uint16_t left = 54;
  uint16_t top = 36;
  uint16_t right = 46;
  uint16_t bottom = 37;
};

struct TvSettings {
  TvStandard standard = TvStandard::NtscM;
  TvConnector connector = TvConnector::Composite;
  TvMargins margins;
};

enum class TvCheck : uint8_t {
  Ok,
  WrongPlatform,       // the chip has no TV encoder
  StandardUnsupported, // tv_standard_supported() refuses it
  ConnectorMismatch,   // a component-only mode on a composite or S-video connector
  RefreshMismatch,     // the requested mode's refresh is 1 Hz or more away from the TV mode's
  BadMargins,          // the margins leave no picture
  BadSize,             // a zero source size, or a pipe timing that does not fit the timing registers
  SourceTooTall,       // the vertical filter is bypassed and the source has more lines than the TV area
};

[[nodiscard]] const char* tv_check_name(TvCheck check);

struct TvPlan {
  TvSettings settings;
  DisplayMode pipe_mode;          // what the pipe runs (GmchPipeRequest::mode)
  uint32_t port_clock_khz = 0;    // the PLL target: the TV mode's clock (108000 or 148500)
  TvMargins margins;              // the margins written (top and bottom recomputed when the vertical filter is bypassed)
  bool vfilter_bypass = false;
};

// Steps 1 to 5 for a requested mode (its active size is the source; its refresh must match the TV mode's). Pure.
[[nodiscard]] Optional<TvPlan> plan_tv(Platform platform, const TvSettings& settings, const DisplayMode& requested, TvCheck* why = nullptr);

// The values of pre-enable (steps 1 to 6).
struct TvRegisters {
  uint32_t ctl = 0;            // TV_CTL without TV_ENC_ENABLE
  uint32_t h_ctl[3] = {};      // TV_H_CTL_1..3
  uint32_t v_ctl[7] = {};      // TV_V_CTL_1..7
  uint32_t sc_ctl[3] = {};     // TV_SC_CTL_1..3
  uint32_t csc[6] = {};        // TV_CSC_Y, Y2, U, U2, V, V2
  uint32_t clr_knobs = 0;
  uint32_t clr_level = 0;
  uint32_t filter_ctl_1 = 0;
  uint32_t win_pos = 0;
  uint32_t win_size = 0;
};

// The register values for `plan` on `pipe` (0 or 1). `tv_ctl_now` is the TV_CTL value read before (its TV_CTL_SAVE bits are kept).
// Empty for a pipe other than 0 or 1 or a plan of a platform without the encoder.
[[nodiscard]] Optional<TvRegisters> tv_registers(Platform platform, uint8_t pipe, const TvPlan& plan, uint32_t tv_ctl_now);

// The VBT says an integrated TV is wired: int_tv_support, and (when the VBT lists child devices) a TV child (DEVICE_TYPE_INT_TV,
// DEVICE_TYPE_TV or DEVICE_TYPE_TV_SVIDEO_COMPOSITE).
[[nodiscard]] bool vbt_tv_present(const VbtInfo& vbt);

class IntelDisplayLegacyTv {
 public:
  static constexpr uint32_t kFilterDwords = 206;

  explicit IntelDisplayLegacyTv(const DisplayIo& io) : io_(io) {}
  IntelDisplayLegacyTv(const IntelDisplayLegacyTv&) = delete;
  IntelDisplayLegacyTv& operator=(const IntelDisplayLegacyTv&) = delete;

  // The chip has the encoder (the mobile Gen3/Gen4 parts of the section).
  [[nodiscard]] bool exists() const;
  [[nodiscard]] const Chip& chip() const { return io_.chip(); }
  [[nodiscard]] const DisplayIo& io() const { return io_; }

  // Presence (section 12.13.4): false when TV_CTL's fuse state reads disabled, when the VBT has no TV (`vbt_tv`), or when
  // TVDAC_STATE_CHG_EN does not follow a set and a clear (TV_DAC restored afterwards). WrongPlatform without the encoder.
  [[nodiscard]] DisplayStatus probe(bool vbt_tv, bool* present) const;

  // Pre-enable (steps 1 to 8) for `plan` on `pipe`, with the pipe's transcoder still off (WrongState otherwise). InvalidArgument for a
  // plan the registers cannot carry (tv_registers() refused it). The encoder is left programmed but not enabled.
  [[nodiscard]] DisplayStatus pre_enable(uint8_t pipe, const TvPlan& plan);
  // Enable (after the pipe runs `pipe_mode`): one vblank, then TV_ENC_ENABLE. WrongState before pre_enable(); Timeout when the pipe
  // shows no vblank (the encoder is not enabled then).
  [[nodiscard]] DisplayStatus enable(uint8_t pipe, const DisplayMode& pipe_mode);
  // Disable: TV_ENC_ENABLE cleared (posting read).
  [[nodiscard]] DisplayStatus disable();

  // Load detection on a running `pipe` (WrongState when its transcoder is off) that runs `pipe_mode`. With `interrupts` the TV hotplug
  // pin is taken out of detection meanwhile (and put back). `*connector` is the connector found, empty when nothing is connected.
  // Timeout when a vblank wait fails (the registers are restored anyway).
  [[nodiscard]] DisplayStatus detect(uint8_t pipe, const DisplayMode& pipe_mode, DisplayInterrupts* interrupts, Optional<TvConnector>* connector);

  [[nodiscard]] bool prepared() const { return prepared_; }

 private:
  DisplayIo io_;
  bool prepared_ = false;
};

// The TV encoder as IModeSetEncoder (section 12.1): pre-enable programs it, enable lights it after the pipe runs, disable switches it
// off. The plan comes from plan_tv(); gmch_tv_request() gives the GMCH pipe request that runs it.
class IntelDisplayLegacyTvEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyTvEncoder(IntelDisplayLegacyTv& tv, const TvPlan& plan) : tv_(tv), plan_(plan) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputTv; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Tv; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

  [[nodiscard]] const TvPlan& plan() const { return plan_; }
  void set_plan(const TvPlan& plan) { plan_ = plan; }
  [[nodiscard]] IntelDisplayLegacyTv& tv() const { return tv_; }

 private:
  IntelDisplayLegacyTv& tv_;
  TvPlan plan_;
};

// The GMCH pipe request that runs `plan` on `pipe`: the plan's pipe mode at 24 bpp, the PLL at the TV clock from the 96 MHz reference.
[[nodiscard]] GmchPipeRequest gmch_tv_request(const TvPlan& plan, uint8_t pipe);

// On i965GM the pipe's pixel counter is unusable while the TV encoder drives it: vblank timestamps come from the scan line counter.
[[nodiscard]] bool tv_needs_scanline_counter(Platform platform);

// Load detection through the mode set: on the pipe that drives `encoder` when there is one, else on a free pipe (not in use by the mode
// set and with its transcoder off) lit with the encoder's plan for the duration (switched off again). WrongState when no pipe is free;
// the plan's refusal as InvalidArgument.
[[nodiscard]] DisplayStatus detect_tv_connector(IntelDisplayLegacyGmchModeSet& mode_set, IntelDisplayLegacyTvEncoder& encoder,
                                                DisplayInterrupts* interrupts, Optional<TvConnector>* connector);

}  // namespace hardware::intel_display_legacy
