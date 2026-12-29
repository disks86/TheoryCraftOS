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

// Mode setting of the AVIVO display engine of the R500 group (RV515, R520 groups), RS600 and RS690/RS740 (docs/Hardware/AMD/R300.md
// 12, 12.4, 12.5 and 13, with the table work in RadeonKmsCore: RadeonKmsCore.md 12.5 to 12.10). One object per device; it joins
// RadeonKmsCore's ATOM CRTC, PLL, encoder and scan-out code into a whole mode set of one CRTC and output, in the order of the
// display helper (encoder prepare, CRTC prepare, CRTC mode set, encoder mode set, CRTC commit, encoder commit):
//
//   1. every input is checked first (CRTC, encoder on this chip, the mode, the scaler borders, the PLL dividers, the scan-out surface),
//      so a refused mode set runs no table and writes nothing;
//   2. encoder prepare: the BIOS scratch output lock, SelectCRTC_Source, the 12.4 bit-depth control of the encoder (the FMT hook);
//   3. CRTC prepare (12.6 step 1): lock, DPMS off;
//   4. the pixel PLL of the CRTC (12.7: PLL = CRTC id before DCE4; 12.8 steps 1 to 7);
//   5. the timing (12.6 step 3: SetCRTC_Timing for TV and component, else SetCRTC_UsingDTDTiming), the surface base (12.6 AVIVO), the
//      overscan and scaler (12.9);
//   6. encoder mode set (EnableYUV, the encoder's table, the interleave bit, and for HDMI sinks AmdR300Audio::mode_set through the
//      audio hook: R300.md 13);
//   7. CRTC commit (DPMS on, unlock), the CRTC's LUT reloaded, encoder commit (DPMS on, the output lock released);
//   8. the display watermarks of R300.md 12.5 for both CRTCs (AmdR300Bandwidth), as the document asks after every mode set.
//
// A table that fails after step 2 turns the output and the CRTC off again and leaves the CRTC inactive (TableFailed with the step and
// the table's result). Every call takes the object's mode-set lock: one mode set, disable or DPMS change at a time, since the
// watermarks and the audio block cover both CRTCs. Legacy parts (R300, R400, RS400/RS480) are refused with NotAvivo: their display is
// AmdR300LegacyModeSet's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScaling.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

// The CRTC timing the output runs (for a panel with the scaler: the panel's native timing), pixel clock in kHz.
struct AvivoDisplayMode {
  uint32_t clock_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_negative = false, vsync_negative = false;
  bool interlace = false, double_scan = false, composite_sync = false;
};
// The ATOM view of the timing: blanking from the display end to the total.
amd_radeon::AtomCrtcTiming avivo_crtc_timing(const AvivoDisplayMode& mode);

// One output as the connector layer describes it.
struct AvivoOutputConfig {
  // The encoder and its connector (object ids, devices, the active device, hot-plug pin, TV standard, panel bits, coherent mode, the
  // CRTC's bits per colour). encoder_mode, dual_link, pixel_clock_khz, crtc and pll_id are filled in by the mode set.
  amd_radeon::AtomEncoderState encoder;
  // What decides the encoder mode (12.10): the connector, the digital half, the audio policy and what the sink's EDID says.
  amd_radeon::AtomEncoderModeInput mode_input;
  // The source picture (the mode the user chose); 0 means the timing's own size (no panel scaling).
  uint32_t source_width = 0, source_height = 0;
  // Scaling and underscan (12.9).
  amd_radeon::RmxType rmx = amd_radeon::RmxType::Off;
  amd_radeon::UnderscanType underscan = amd_radeon::UnderscanType::Off;
  uint32_t user_hborder = 0, user_vborder = 0;
  // Spread spectrum from the BIOS for this output (the family's lookup of 12.8 step 7), with the LCD's SS id.
  bool ss_enabled = false;
  amd_radeon::RadeonSpreadSpectrum ss;
  // The sink's bits per component for the 12.4 bit-depth control, and whether 6/8-bit sinks get spatial dithering instead of
  // truncation.
  uint32_t sink_bpc = 8;
  bool dither = false;
};

// The scan-out buffer of a CRTC (12.6 "Surface base, AVIVO"). mode_width/mode_height and interlaced are filled in by the mode set.
using AvivoScanout = amd_radeon::ScanoutSurface;

enum class AvivoModeSetStatus : uint8_t {
  Ok,
  NotAvivo,      // a legacy part: its display is AmdR300LegacyModeSet's
  NoBios,        // no AtomBIOS interpreter (every AVIVO table call needs one)
  BadCrtc,       // not CRTC 0 or 1
  BadOutput,     // an encoder these chips do not have (UNIPHY, a DP bridge, DDIA off RS690/RS740), no or several active devices, a
                 // device the encoder cannot drive, a DisplayPort encoder mode
  BadMode,       // a zero clock, one above the BIOS maximum, sync or blanking out of order, values that do not fit the tables
  BadScaler,     // borders that leave no picture, or a source larger than the timing
  BadSurface,    // the scan-out words were refused (format, address, size, tiling), or the viewport leaves the frame buffer
  NoPll,         // no divider set reaches the clock
  TableFailed,   // a command table failed during the sequence (the output and the CRTC are left off)
  Bandwidth,     // the watermark inputs were refused (the display runs with the previous watermarks)
};
const char* avivo_mode_set_status_name(AvivoModeSetStatus status);

struct AvivoModeSetResult {
  AvivoModeSetStatus status = AvivoModeSetStatus::Ok;
  const char* step = "";                                    // the sequence step that failed (TableFailed)
  amd_radeon::AtomCall call = amd_radeon::AtomCall::Ok;     // its result
  uint8_t encoder_mode = 0;                                 // ATOM_ENCODER_MODE_* chosen
  amd_radeon::AtomPllOutcome pll;                           // the clock and dividers programmed
  amd_radeon::ScalingResult scaling;
  amd_radeon::AtomOverscan overscan;
  AudioStatus audio = AudioStatus::Ok;                      // the last audio block call of the sequence
  bool audio_programmed = false;
  BandwidthResult bandwidth;
};

class AmdR300AvivoModeSet {
 public:
  // `runner` the BIOS's interpreter (AmdR300Bios::atom_runner, may be null: every mode set is then NoBios); `pixel` the BIOS pixel PLL
  // limits (AmdR300Bios::clocks; the AVIVO divider ranges are applied here); `max_pixel_clock_10khz` the BIOS maximum (0: none);
  // `audio` the HDMI audio block (null, or one that is not present(), on chips without it); `bandwidth` the watermark inputs besides
  // the CRTCs.
  AmdR300AvivoModeSet(AmdR300Access& access, amd_radeon::IAmdRadeonAtomRunner* runner, const amd_radeon::PllLimits& pixel,
                      uint32_t max_pixel_clock_10khz, AmdR300Audio* audio, const BandwidthInputs& bandwidth);
  AmdR300AvivoModeSet(const AmdR300AvivoModeSet&) = delete;
  AmdR300AvivoModeSet& operator=(const AmdR300AvivoModeSet&) = delete;

  // Checks without running a table or writing a register: the status set_mode would return before touching the hardware, the
  // encoder mode, the scaler and the dividers it would use.
  [[nodiscard]] AvivoModeSetStatus check(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                         const AvivoScanout& scanout, AvivoModeSetResult* result) const;
  // The whole mode set (steps 1 to 8 above).
  [[nodiscard]] AvivoModeSetResult set_mode(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                            const AvivoScanout& scanout);
  // DPMS of an active CRTC and its output (12.6 DPMS with the LUT reload, 12.10 DPMS). False for a CRTC that is not set, or when a
  // table failed (every step still runs).
  [[nodiscard]] bool dpms(uint32_t crtc, bool on);
  // The output disabled (DPMS off and its table off, HDMI off), the CRTC off, its PLL turned off when no other CRTC uses it, the CRTC
  // forgotten, the watermarks recomputed for what is left. False when a table failed (every step still runs).
  [[nodiscard]] bool disable(uint32_t crtc);
  // The 12.6 LUT of a CRTC, kept for the reloads after DPMS on. False for a bad CRTC or views that are not 256 entries.
  [[nodiscard]] bool load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green,
                              ArrayView<const uint16_t> blue);
  // A new surface of the same size and format on an active CRTC (a pan or a new buffer), checked as in set_mode.
  [[nodiscard]] AvivoModeSetStatus set_scanout(uint32_t crtc, const AvivoScanout& scanout);
  // Updates the clocks the watermarks use (after a power-state change) and recomputes them.
  [[nodiscard]] BandwidthStatus set_clocks(uint32_t sclk_10khz, uint32_t mclk_10khz, BandwidthResult* out);
  // Start and resume (12.10 "Encoder init"): the transmitter INIT of every DIG encoder in `encoders` (none on these chips run one, so
  // only an LVTMA driven as a DIG takes it). False when a table failed.
  [[nodiscard]] bool init_encoders(ArrayView<const amd_radeon::AtomEncoderState> encoders);

  bool active(uint32_t crtc) const;
  bool on(uint32_t crtc) const;
  // The output an active CRTC drives.
  [[nodiscard]] bool output_of(uint32_t crtc, AvivoOutputConfig* out) const;

  // The HDMI audio encoder (12.4 / 13) of an encoder object id; false for an encoder without an AVIVO bit-depth/HDMI register.
  [[nodiscard]] static bool avivo_encoder_of(uint8_t encoder_object_id, AvivoEncoder* out);

 private:
  static constexpr uint32_t kCrtcs = 2;
  static constexpr uint32_t kLutEntries = amd_radeon::AmdRadeonScanout::kLutEntries;

  struct CrtcState {
    bool active = false;
    bool on = false;
    AvivoOutputConfig output;
    AvivoDisplayMode mode;
    AvivoScanout scanout;
    amd_radeon::ScalingResult scaling;
    amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
  };
  struct Lut {
    uint16_t red[kLutEntries], green[kLutEntries], blue[kLutEntries];
  };

  // The family's side of the encoder sequences for one output.
  class Hooks final : public amd_radeon::IAmdRadeonEncoderHooks {
   public:
    Hooks(AmdR300AvivoModeSet& owner, const AvivoOutputConfig& output, const AvivoDisplayMode& mode, uint32_t crtc)
        : owner_(owner), output_(output), mode_(mode), crtc_(crtc) {}
    bool hpd_sense(uint8_t hpd) override;
    hardware::IDpcdAux* dpcd() override { return nullptr; }   // no DisplayPort on these chips (refused in check)
    bool train_link(amd_radeon::IAmdRadeonDpTables&) override { return false; }
    void program_fmt(const amd_radeon::AtomEncoderState& state) override;
    bool select_router_port() override { return true; }   // these boards have no DDC/clock router (R300.md 12)
    void audio_dpms(bool on) override;
    void audio_mode_set() override;
    void hdmi_disable() override;
    AudioStatus audio = AudioStatus::Ok;
    bool programmed = false;

   private:
    bool hdmi() const;
    AmdR300AvivoModeSet& owner_;
    const AvivoOutputConfig& output_;
    const AvivoDisplayMode& mode_;
    uint32_t crtc_;
  };

  AvivoModeSetStatus check_locked(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                  const AvivoScanout& scanout, AvivoModeSetResult* result, amd_radeon::AtomEncoderState* encoder,
                                  AvivoScanout* surface) const;
  AvivoModeSetStatus check_output(const AvivoOutputConfig& output) const;
  AvivoModeSetStatus check_mode(const AvivoDisplayMode& mode) const;
  AvivoModeSetStatus check_surface(const AvivoScanout& scanout) const;
  amd_radeon::AtomPllRequest pll_request(uint32_t crtc, const amd_radeon::AtomEncoderState& encoder, const AvivoOutputConfig& output,
                                         const AvivoDisplayMode& mode) const;
  uint32_t others(uint32_t crtc, amd_radeon::PllUser* users) const;
  bool off_locked(uint32_t crtc);
  bool reload_lut_locked(uint32_t crtc);
  BandwidthStatus update_bandwidth(BandwidthResult* out);

  AmdR300Access& access_;
  amd_radeon::IAmdRadeonAtomRunner* runner_;
  amd_radeon::PllLimits pixel_;
  uint32_t max_pixel_clock_10khz_;
  AmdR300Audio* audio_;
  BandwidthInputs bandwidth_;
  amd_radeon::AmdRadeonInfoFacts facts_;   // AVIVO before R600 uses none of its tiling facts
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonDigBlocks digs_;
  mutable amd_radeon::AmdRadeonScanoutShared scanout_shared_;   // the LUT lock; compute() in check needs a scan-out object
  int32_t audio_crtc_ = -1;   // the CRTC the HDMI block is programmed for, -1 none
  mutable kernel::Mutex lock_;
  CrtcState state_[kCrtcs];
  Lut lut_[kCrtcs];
};

}  // namespace hardware::amd_r300
