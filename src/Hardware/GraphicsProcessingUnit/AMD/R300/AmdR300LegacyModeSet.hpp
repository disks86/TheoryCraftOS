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

// Mode setting of the legacy display engine of the R300 and R400 groups and RS400/RS480 (docs/Hardware/AMD/R300.md 12 and 12.5, with
// the register work in RadeonKmsCore: RadeonKmsCore.md 12.2 to 12.4 and the LegacyDisplay companion sections 1 to 9). One object per
// device; it joins RadeonKmsCore's legacy CRTC, pixel PLL, encoder and TV-out sequences into a whole mode set of one CRTC and output:
//
//   1. every input is checked first (CRTC, output on this chip, mode packing, PLL dividers, scan-out surface, TV and RMX rules), so a
//      refused mode set writes nothing;
//   2. the output lock (LegacyDisplay 8.3) and the encoder off;
//   3. CRTC off, timing and control (1), the scan-out surface (2), the pixel PLL (12.3 / LegacyDisplay 4, or the TV values of 9.7),
//      the panel scaler of CRTC 1 (3);
//   4. the encoder's mode set (5 to 8) and, for a TV, the TV encoder (9);
//   5. CRTC on, encoder on, the output lock released, the BIOS scratch CRTC and DPMS bits;
//   6. the display watermarks of R300.md 12.5 for both CRTCs (AmdR300Bandwidth), as the document asks after every mode set.
//
// A PLL whose atomic-update bit did not clear in time is not a failure (the companion goes on); it is counted in the result. Every
// call takes the object's mode-set lock: one mode set, disable or DPMS change at a time, since the watermarks cover both CRTCs.
// AVIVO parts (RS600 and later) are not driven here: their display goes through the AtomBIOS tables (refused with NotLegacy).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyTv.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r300 {

// The legacy outputs, one per encoder (RadeonKmsCore.md 12.4).
enum class LegacyOutput : uint8_t {
  PrimaryDac,     // CRT 1
  TvDacCrt,       // CRT 2 on the TV DAC
  TvDacTv,        // TV (S-video, composite) on the TV DAC and the TV encoder
  InternalTmds,   // DFP 1
  ExternalTmds,   // DFP 2 (DVO)
  Lvds,           // LCD 1
};
const char* legacy_output_name(LegacyOutput output);
// The output that drives a single ATOM/COMBIOS device bit (AmdRadeonScratch.hpp `device`); false for a bit with no legacy encoder.
[[nodiscard]] bool legacy_output_for_device(uint32_t device, LegacyOutput* out);
// The device bit an output drives (for the BIOS scratch registers).
uint32_t legacy_output_device(LegacyOutput output);

// A display mode with its pixel clock (kHz): the CRTC's timing, after any interlace or double-scan adjustment the caller makes.
struct LegacyDisplayMode {
  uint32_t clock_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_negative = false, vsync_negative = false;
  bool interlace = false, double_scan = false, composite_sync = false;
};
// The CRTC's view of a mode: blanking from the display end to the total (LegacyDisplay 1, 3).
amd_radeon::LegacyMode legacy_crtc_mode(const LegacyDisplayMode& mode);

// The scan-out buffer of a CRTC (LegacyDisplay 2).
struct LegacyScanout {
  uint64_t address = 0;            // GPU address of the frame buffer (in the first 128 MiB of VRAM)
  uint32_t pitch_pixels = 0;
  amd_radeon::LegacyFormat format = amd_radeon::LegacyFormat::Xrgb8888;
  uint32_t x = 0, y = 0;
  bool macro_tiled = false;
  bool micro_tiled = false;        // refused: micro-tiled surfaces cannot be scanned out
  // Refused as well: the 24-bit packed format (the watermarks of R300.Bandwidth.md 1 know 1, 2 and 4 bytes per pixel only).
};

// What the encoders take from the BIOS (COMBIOS 5.1 to 5.4 and 6), filled once at start-up.
struct LegacyOutputConfig {
  // Primary DAC: PS2_PDAC_ADJ from CRT info, or the register's value when the BIOS has none.
  uint32_t ps2_pdac_adj = 0;
  bool pdac_from_bios = false;
  // TV DAC and TV-out.
  amd_radeon::TvStandard tv_standard = amd_radeon::TvStandard::Ntsc;
  amd_radeon::TvDacAdjust tv_dac;
  amd_radeon::TvPosition tv_position;
  // Internal TMDS PLL table (BIOS or the family defaults).
  amd_radeon::TmdsPllTable tmds;
  // External TMDS transmitter; `scripts` runs its set-up (null: no transmitter set-up, as on a board without a COMBIOS).
  amd_radeon::ExternalTmds ext_tmds;
  amd_radeon::AmdRadeonCombiosScripts* scripts = nullptr;
  // LVDS panel (null pointer semantics through `has_panel`).
  bool has_panel = false;
  amd_radeon::CombiosPanel panel;
  bool mac_laptop = false;
  // The panel scaler choice for panels and DVI flat panels on CRTC 1.
  amd_radeon::RmxMode rmx = amd_radeon::RmxMode::Full;
  uint32_t native_width = 0, native_height = 0;   // a DFP's native size from its EDID (0: none); an LCD uses the panel record
};

enum class ModeSetStatus : uint8_t {
  Ok,
  NotLegacy,        // an AVIVO part: its display goes through the AtomBIOS tables
  BadCrtc,          // not CRTC 0 or 1
  BadOutput,        // the chip has no such encoder (TV-out before RV100 or on R200; LVDS without a panel record)
  BadMode,          // a mode the CRTC cannot pack, a zero clock, or a clock above the BIOS maximum
  BadSurface,       // micro-tiled, outside the 128 MiB scan-out window, a zero or too wide pitch, 24-bit packed, or an unknown format
  NoPll,            // no divider set reaches the clock with the legacy PLL's post dividers
  BadTvMode,        // a TV output with a mode other than 800x600, or a TV position outside -5..5
  BadScaler,        // centre scaling with blanking that ends before it starts
  TransmitterFailed,// the external TMDS set-up script failed (the CRTC and encoder are left off)
  Bandwidth,        // the watermark inputs were refused (the display runs with the previous watermarks)
};
const char* mode_set_status_name(ModeSetStatus status);

struct ModeSetResult {
  ModeSetStatus status = ModeSetStatus::Ok;
  amd_radeon::PllResult pll;             // the dividers chosen
  bool bios_dividers = false;            // an LVDS panel's own dividers were used
  amd_radeon::LegacyPllResult pll_wait;  // the atomic-update waits (not errors)
  amd_radeon::ScriptStatus transmitter = amd_radeon::ScriptStatus::Ok;
  BandwidthResult bandwidth;
  uint32_t tv_fifo_timeouts = 0;
};

// Everything the watermarks need besides the CRTCs (AmdR300Bandwidth's inputs with crtc[] filled in by the mode set).
struct LegacyBandwidthBase {
  BandwidthInputs inputs;
};

class AmdR300LegacyModeSet {
 public:
  // `pixel` the BIOS pixel PLL limits (AmdR300Bios::clocks; divider ranges are set here per PLL), `max_pixel_clock_10khz` the BIOS
  // maximum (0: none), `vram_start` the GPU address of VRAM (9.2), `atom` whether the BIOS is an AtomBIOS (scratch layout).
  AmdR300LegacyModeSet(AmdR300Access& access, const amd_radeon::PllLimits& pixel, uint32_t max_pixel_clock_10khz, uint64_t vram_start,
                       bool atom, const LegacyBandwidthBase& bandwidth);
  AmdR300LegacyModeSet(const AmdR300LegacyModeSet&) = delete;
  AmdR300LegacyModeSet& operator=(const AmdR300LegacyModeSet&) = delete;

  // Whether this chip has `output`: TV-out where RadeonKmsCore's AmdRadeonLegacyTv says the chip has it (every legacy part of this
  // unit), LVDS only with a panel record.
  bool has_output(LegacyOutput output, const LegacyOutputConfig& config) const;

  // Checks without writing anything: the status set_mode would return for these inputs before touching the hardware, and the
  // dividers it would use.
  [[nodiscard]] ModeSetStatus check(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode, const LegacyScanout& scanout,
                                    const LegacyOutputConfig& config, ModeSetResult* result) const;
  // The whole mode set (steps 1 to 6 above).
  [[nodiscard]] ModeSetResult set_mode(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode, const LegacyScanout& scanout,
                                       const LegacyOutputConfig& config);
  // DPMS of an active CRTC and its output (LegacyDisplay 1.1 and the encoders' on/off); false for a CRTC that is not set.
  [[nodiscard]] bool dpms(uint32_t crtc, bool on, const LegacyOutputConfig& config);
  // Encoder off, CRTC off, the CRTC forgotten, the watermarks recomputed for what is left.
  void disable(uint32_t crtc, const LegacyOutputConfig& config);
  // The 12.3 palette of an active CRTC.
  [[nodiscard]] bool load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue);
  // The scan-out surface alone (a pan or a new buffer of the same format), checked as in set_mode.
  [[nodiscard]] ModeSetStatus set_scanout(uint32_t crtc, const LegacyScanout& scanout);

  bool active(uint32_t crtc) const;
  bool output_of(uint32_t crtc, LegacyOutput* out) const;
  // Updates the clocks the watermarks use (after a power-state change) and recomputes them.
  [[nodiscard]] BandwidthStatus set_clocks(uint32_t sclk_10khz, uint32_t mclk_10khz, BandwidthResult* out);

  amd_radeon::AmdRadeonLegacyEncoders& encoders() { return encoders_; }

 private:
  struct CrtcState {
    bool active = false;
    bool on = false;
    LegacyOutput output = LegacyOutput::PrimaryDac;
    LegacyDisplayMode mode;
    LegacyScanout scanout;
  };

  ModeSetStatus check_locked(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode, const LegacyScanout& scanout,
                             const LegacyOutputConfig& config, ModeSetResult* result) const;
  ModeSetStatus check_surface(const LegacyScanout& scanout) const;
  amd_radeon::LegacySurface surface_of(const LegacyScanout& scanout) const;
  bool rmx_active(uint32_t crtc, LegacyOutput output, const LegacyOutputConfig& config) const;
  void panel_size(LegacyOutput output, const LegacyOutputConfig& config, uint32_t* width, uint32_t* height) const;
  void encoder_on(LegacyOutput output, const LegacyOutputConfig& config);
  void encoder_off(LegacyOutput output, const LegacyOutputConfig& config);
  BandwidthStatus update_bandwidth(BandwidthResult* out);

  AmdR300Access& access_;
  amd_radeon::PllLimits p1_, p2_;
  uint32_t max_pixel_clock_10khz_;
  uint64_t vram_start_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonLegacyCrtc crtc_;
  amd_radeon::AmdRadeonLegacyEncoders encoders_;
  amd_radeon::AmdRadeonLegacyTv tv_;
  LegacyBandwidthBase bandwidth_;
  mutable kernel::Mutex lock_;
  CrtcState state_[2];
};

}  // namespace hardware::amd_r300
