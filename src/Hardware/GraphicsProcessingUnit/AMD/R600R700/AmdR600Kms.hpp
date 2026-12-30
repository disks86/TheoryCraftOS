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

// Mode setting of an R600/R700 (docs/Hardware/AMD/R600R700.md 12 and 18 step 5): the AVIVO/DCE CRTCs, PLLs and encoders driven through
// the ATOM command tables with the sequences of RadeonKmsCore section 12 (AmdRadeonAtomCrtc, AmdRadeonAtomPll, AmdRadeonAtomEncoder,
// AmdRadeonScanout), plus what this document adds: the FMT bit-depth block of DCE3 (12.2) and the hot-plug pins (12.1).
//
// One mode set for one CRTC follows the order of RadeonKmsCore 12.6 and 12.10: encoder prepare (DIG pick, BIOS output lock, SelectCRTC_
// Source, FMT), CRTC prepare (lock, DPMS off), PLL choice (12.7) and programming (12.8), timing (SetCRTC_UsingDTDTiming, or SetCRTC_Timing
// with it before DCE3 as AmdRadeonAtomCrtc decides), the surface (12.6), overscan and scaler (12.9), the encoder's mode set, CRTC commit
// (DPMS on, unlock), encoder commit (DPMS on, output lock released), then the LUT (an identity ramp). Disabling a CRTC runs the encoder
// disable, CRTC DPMS off and the PLL off rule of 12.6.
//
// Detection: the EDID over the connector's DDC line (bit-banged, RadeonKmsCore 12.11; the module default of the reference driver), then,
// without an EDID, DAC load detection for an analog connector and the hot-plug pin for a digital one; an LVDS panel is present when the
// BIOS describes its native mode (LCD_Info). Modes come from the EDID (AmdR600Outputs), the panel's native mode, or the DMT fallback.
//
// Not driven here (refused with Unsupported, listed in the status file): DisplayPort and eDP (the AUX channel through
// ProcessAuxChannelTransaction and link training), paths through a router or an external encoder, and HDMI mode with audio (outputs on
// HDMI connectors run in DVI mode, which every HDMI sink accepts).
//
// Locking: every call takes the mode-set lock (thread context; the ATOM interpreter may sleep). crtc_from_object() takes no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Info.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Outputs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kCrtcCount = 2;            // D1 and D2 on every AVIVO chip
inline constexpr uint32_t kEdidBytes = 512;          // the base block and three extensions (i2c_edid::kMaxExtensions)
inline constexpr uint32_t kSingleLinkKhz = 165000;   // TMDS single link (RadeonKmsCore 12.10)
inline constexpr uint32_t kScanoutPitchAlign = 64;   // pixels: the 256-byte linear-aligned pitch of a 32-bit surface (9.4)

// What the BIOS says about the display (AtomBios.md 12.11, 12.12, 15.3), read once at start.
struct AmdR600KmsConfig {
  amd_radeon::PllLimits pixel_pll;      // the pixel PLLs' limits (FirmwareInfo) with the AVIVO divider ranges
  uint32_t max_pixel_clock_khz = 400000;
  bool gpu_backlight = false;           // ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU
  bool has_panel = false;               // LCD_Info describes an LVDS panel
  AmdR600Mode panel_mode;               // its native mode
  uint8_t lcd_misc = 0;                 // ucLVDS_Misc
  bool panel_ss = false;                // the panel's spread spectrum (PPLL_SS_Info entry ucSS_Id)
  amd_radeon::RadeonSpreadSpectrum panel_spread;
};

enum class AmdR600KmsStatus : uint8_t {
  Ok,
  BadOutput,      // no such output
  BadCrtc,        // no such CRTC
  BadMode,        // the mode is not one the output can drive (check_mode)
  Unsupported,    // an output this layer does not drive (see the header)
  NoEncoder,      // the output has no encoder for the sink (an analog sink on a digital-only connector, ...)
  NoPll,          // no pixel PLL is free (12.7)
  AtomFailed,     // a command table failed or is missing
  BadSurface,     // the frame buffer does not fit the scan-out rules (12.6)
};
const char* kms_status_name(AmdR600KmsStatus status);

enum class AmdR600ModeCheck : uint8_t { Ok, Invalid, ClockHigh, TooLarge, NotPanelMode };

// The scan-out buffer: a linear 32-bit XRGB surface at a GPU (MC) address.
struct AmdR600Framebuffer {
  uint64_t address = 0;
  uint32_t width = 0, height = 0, pitch_pixels = 0;
};

// Reads the display facts of the BIOS. False when FirmwareInfo is missing or not a legacy revision (mode setting is then impossible).
[[nodiscard]] bool read_kms_config(const amd_atom::AmdAtomImage& image, AmdR600KmsConfig* out);

class AmdR600Kms final : public IAmdR600CrtcObjects {
 public:
  // KMS object ids of the CRTCs (section 17 CRTC_FROM_ID): kCrtcObjectBase + index.
  static constexpr uint32_t kCrtcObjectBase = 1;

  // Everything must outlive the object. `outputs` is copied.
  AmdR600Kms(AmdR600Mmio& mmio, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator, const AmdR600Outputs& outputs,
             const AmdR600KmsConfig& config);
  AmdR600Kms(const AmdR600Kms&) = delete;
  AmdR600Kms& operator=(const AmdR600Kms&) = delete;

  // Driver start and resume (RadeonKmsCore 7.5, 12.10): the BIOS scratch start-up values and the transmitter INIT of every DIG encoder.
  void initialize();

  uint32_t output_count() const { return outputs_.count; }
  const AmdR600Output& output(uint32_t index) const { return outputs_.outputs[index < outputs_.count ? index : 0]; }

  // Detection (see the header). Returns whether a sink is there; the EDID, if any, is kept for the mode list.
  bool detect(uint32_t output);
  bool connected(uint32_t output) const;
  bool digital_sink(uint32_t output) const;
  // The kept EDID: copies at most out.size() bytes and returns the EDID's length (0: none).
  uint32_t copy_edid(uint32_t output, ByteView out) const;
  // The modes the output can drive for its sink (EDID, panel or fallback), each passing check_mode; returns how many.
  uint32_t modes(uint32_t output, ArrayView<AmdR600Mode> out) const;
  AmdR600ModeCheck check_mode(uint32_t output, const AmdR600Mode& mode) const;

  [[nodiscard]] AmdR600KmsStatus set_mode(uint32_t output, uint32_t crtc, const AmdR600Mode& mode, const AmdR600Framebuffer& fb);
  [[nodiscard]] AmdR600KmsStatus disable(uint32_t crtc);
  // 12.2: a page flip of a running CRTC to another surface of the same size (vertical-blank synchronised).
  [[nodiscard]] AmdR600KmsStatus flip(uint32_t crtc, uint64_t address);

  bool crtc_enabled(uint32_t crtc) const;
  uint32_t crtc_output(uint32_t crtc) const;   // the output a running CRTC drives (kMaxOutputs when off)
  // The AtomCall of the step that failed last (Ok when none), for the status text.
  amd_radeon::AtomCall last_atom_error() const { return last_atom_; }

  bool crtc_from_object(uint32_t object_id, uint32_t* index) override;

 private:
  struct Sink {
    bool connected = false, digital = false, hdmi = false;
    uint32_t edid_bytes = 0;
    uint8_t edid[kEdidBytes] = {};
  };
  struct Crtc {
    bool enabled = false;
    uint32_t output = kMaxOutputs;
    amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
    AmdR600Mode mode;
    AmdR600Framebuffer fb;
    amd_radeon::AtomEncoderState encoder;
  };
  class Hooks final : public amd_radeon::IAmdRadeonEncoderHooks {
   public:
    Hooks(AmdR600Mmio& mmio, bool panel) : mmio_(mmio), panel_(panel) {}
    bool hpd_sense(uint8_t hpd) override;
    IDpcdAux* dpcd() override { return nullptr; }   // DisplayPort is refused before any encoder call
    bool train_link(amd_radeon::IAmdRadeonDpTables&) override { return false; }
    void program_fmt(const amd_radeon::AtomEncoderState& state) override;
    bool select_router_port() override { return true; }   // outputs behind a router are refused before any encoder call
    // The encoder calls these only for a state with audio on, which this layer never builds (HDMI connectors run in DVI mode).
    void audio_dpms(bool) override {}
    void audio_mode_set() override {}
    void hdmi_disable() override {}

   private:
    AmdR600Mmio& mmio_;
    bool panel_;
  };

  [[nodiscard]] bool build_encoder(uint32_t output, uint32_t crtc, const AmdR600Mode& mode, amd_radeon::RadeonPll pll,
                                   amd_radeon::AtomEncoderState* out) const;
  [[nodiscard]] AmdR600KmsStatus disable_locked(uint32_t crtc);
  [[nodiscard]] AmdR600KmsStatus atom_fail(amd_radeon::AtomCall call);
  uint32_t others(uint32_t crtc, amd_radeon::PllUser* out) const;
  AmdR600ModeCheck check_locked(uint32_t output, const AmdR600Mode& mode) const;
  void load_identity_lut(uint32_t crtc);

  AmdR600Mmio& mmio_;
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  allocators::IAllocator& allocator_;
  AmdR600Outputs outputs_;
  AmdR600KmsConfig config_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonAtomCrtc atom_crtc_;
  amd_radeon::AmdRadeonAtomEncoder encoder_;
  amd_radeon::AmdRadeonDigBlocks digs_;
  amd_radeon::AmdRadeonI2cDevice i2c_;
  amd_radeon::AmdRadeonScanoutShared scanout_shared_;
  amd_radeon::AmdRadeonScanout scanout0_, scanout1_;
  mutable kernel::Mutex lock_;
  Sink sinks_[kMaxOutputs];
  Crtc crtcs_[kCrtcCount];
  amd_radeon::AtomCall last_atom_ = amd_radeon::AtomCall::Ok;
};

}  // namespace hardware::amd_r600
