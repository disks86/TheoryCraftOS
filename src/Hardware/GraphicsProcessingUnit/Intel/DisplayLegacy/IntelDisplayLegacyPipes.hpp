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

// The platform's mode-set object, chosen and owned (docs/Hardware/Intel/DisplayLegacy.md sections 12.1 to 12.4): one of
// IntelDisplayLegacyGmchModeSet (Gen2 to G4x), ...PchModeSet (Ironlake to Ivy Bridge), ...VlvModeSet (Valleyview, Cherryview) and
// ...HswModeSet (Haswell, Broadwell), behind one set of calls that take a platform-neutral PipeTarget:
//
//   - check():   the plan of the platform's sequence (step 1 of 12.1 to 12.4) without a write, for mode validation;
//   - enable():  plan and enable sequence; disable(): the disable sequence;
//   - take_over(): section 7.8 fastboot (the firmware's pipe kept when its readout matches the plan, else switched off and set);
//   - switch_off_firmware_pipe(): section 7.1 step 9 for a pipe nobody keeps;
//   - lifecycle(): the IPipeLifecycle the display engine object (IntelDisplayLegacyEngine) drives across suspend and resets.
//
// The PCH-specific inputs of the plan (the FDI link clock, the FDI lanes the other pipes use, Ivy Bridge) and the Haswell transcoder
// (the pipe's own, or eDP for DDI A) are filled in here, so a caller never handles a platform's request type.
//
// Concurrency: used under the display device's mode-set lock, one thread at a time (as the mode-set objects it owns).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHswModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPchModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvModeSet.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

enum class ModeSetFamily : uint8_t { Gmch, Pch, Vlv, Hsw };
[[nodiscard]] const char* mode_set_family_name(ModeSetFamily family);
// The sequence of the chip: Gen2 to G4x GMCH, Ironlake to Ivy Bridge with an Ibex Peak or Cougar/Panther Point PCH, Valleyview and
// Cherryview, Haswell and Broadwell. Empty for a combination without one (a PCH platform whose PCH was not detected).
[[nodiscard]] Optional<ModeSetFamily> mode_set_family(const Chip& chip);

// What the caller wants on a pipe, for every platform. Fields a platform does not have are ignored there.
struct PipeTarget {
  static constexpr uint8_t kOwnTranscoder = 0xFF;
  uint8_t pipe = 0;
  uint8_t transcoder = kOwnTranscoder;   // Haswell/Broadwell: kTranscoderEdp for DDI A; otherwise the pipe's own
  DisplayMode mode;                      // the mode on the output (a fitted panel: its fixed mode)
  uint16_t source_width = 0;             // PIPESRC (0: the mode's active size); the panel fitter scales a different size
  uint16_t source_height = 0;
  uint32_t bpc = 8;
  bool dither = false;
  bool limited_range = false;            // Ironlake to Ivy Bridge and Valleyview/Cherryview TRANSCONF range bit
  uint8_t pixel_multiplier = 1;
  uint32_t port_clock_khz = 0;           // GMCH: the PLL target when it is not the dot clock (the TV encoder's clock, 12.13.4)
  PllReference reference = PllReference::Dref;   // GMCH and PCH: the LVDS SSC reference
  uint32_t reference_khz = 0;
  bool lvds_dual_link = false;
  uint8_t msa_timing_delay = 0;          // Ironlake to Ivy Bridge CPU eDP (VBT)
  uint32_t cdclk_khz = 0;                // the pipe clock limit (0: no check)
  GammaMode gamma = GammaMode::Legacy8;
  FitMode fit = FitMode::Full;
  bool has_plane = false;
  PrimaryPlane plane;
};

struct PipesConfig {
  DisplayInterrupts* interrupts = nullptr;                  // vblank events and underrun reporting (none: not touched)
  ChvPhyControl* chv_phy = nullptr;                         // Cherryview (required there)
  ChvDpllMdShadow* chv_dpll_md = nullptr;                   // Cherryview (required there)
  const tables::PineviewLatency* pineview_latency = nullptr;   // Pineview CxSR (none: CxSR off there)
  const IlkLatencies* latencies = nullptr;                  // Ironlake to Broadwell (none: read at each update)
};

class IntelDisplayLegacyPipes {
 public:
  IntelDisplayLegacyPipes(const DisplayIo& io, const PipesConfig& config);
  IntelDisplayLegacyPipes(const IntelDisplayLegacyPipes&) = delete;
  IntelDisplayLegacyPipes& operator=(const IntelDisplayLegacyPipes&) = delete;

  // False when the chip has no mode-set sequence (mode_set_family() empty): every call then returns WrongPlatform.
  [[nodiscard]] bool valid() const { return family_.has_value(); }
  [[nodiscard]] Optional<ModeSetFamily> family() const { return family_; }
  [[nodiscard]] uint8_t pipe_count() const { return pipe_count_; }
  // The mode-set object as the engine's IPipeLifecycle (nullptr when not valid()).
  [[nodiscard]] IPipeLifecycle* lifecycle();

  // Step 1 of the platform's sequence for `target` through `encoder`: Ok, or why the hardware cannot run it.
  [[nodiscard]] PipePlanCheck check(const PipeTarget& target, const IModeSetEncoder& encoder) const;
  // Plans and enables. A refused plan returns InvalidArgument with the reason in `why`.
  [[nodiscard]] DisplayStatus enable(const PipeTarget& target, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma = {},
                                     PipePlanCheck* why = nullptr);
  // Section 7.8 with the platform's sequence: plans, then adopts or switches off and sets (the mode-set object's take_over()).
  [[nodiscard]] DisplayStatus take_over(const PipeTarget& target, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                        TakeoverResult* result = nullptr, PipePlanCheck* why = nullptr);
  [[nodiscard]] DisplayStatus disable(uint8_t pipe);
  [[nodiscard]] DisplayStatus switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks);
  [[nodiscard]] DisplayStatus update_watermarks();

  [[nodiscard]] bool pipe_in_use(uint8_t pipe) const;
  // The encoder a pipe in use drives (nullptr otherwise).
  [[nodiscard]] IModeSetEncoder* encoder(uint8_t pipe) const;
  // The platform objects, for the calls only one family has (GMCH CRT load detection and the i830 dummy pipes).
  [[nodiscard]] IntelDisplayLegacyGmchModeSet* gmch() { return gmch_.has_value() ? &gmch_.value() : nullptr; }
  [[nodiscard]] IntelDisplayLegacyPchModeSet* pch() { return pch_.has_value() ? &pch_.value() : nullptr; }
  [[nodiscard]] IntelDisplayLegacyVlvModeSet* vlv() { return vlv_.has_value() ? &vlv_.value() : nullptr; }
  [[nodiscard]] IntelDisplayLegacyHswModeSet* hsw() { return hsw_.has_value() ? &hsw_.value() : nullptr; }

 private:
  [[nodiscard]] GmchPipeRequest gmch_request(const PipeTarget& target) const;
  [[nodiscard]] PchPipeRequest pch_request(const PipeTarget& target) const;
  [[nodiscard]] VlvPipeRequest vlv_request(const PipeTarget& target) const;
  [[nodiscard]] HswPipeRequest hsw_request(const PipeTarget& target) const;

  DisplayIo io_;
  Optional<ModeSetFamily> family_;
  uint8_t pipe_count_ = 0;
  Optional<IntelDisplayLegacyGmchModeSet> gmch_;
  Optional<IntelDisplayLegacyPchModeSet> pch_;
  Optional<IntelDisplayLegacyVlvModeSet> vlv_;
  Optional<IntelDisplayLegacyHswModeSet> hsw_;
  IModeSetEncoder* encoders_[kMaxPipes] = {};
};

}  // namespace hardware::intel_display_legacy
