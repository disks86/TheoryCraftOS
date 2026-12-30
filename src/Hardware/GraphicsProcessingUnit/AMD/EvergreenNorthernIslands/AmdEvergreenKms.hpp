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

// Mode setting of an Evergreen, Northern Islands or Trinity GPU (docs/Hardware/AMD/EvergreenNorthernIslands.md 12, 18 step 15; H5): the
// DCE4/4.1/5/6.1 CRTCs, pixel PLLs and DIG/DAC encoders driven through the ATOM command tables with the sequences of RadeonKmsCore
// section 12 (AmdRadeonAtomCrtc, AmdRadeonAtomPll, AmdRadeonAtomEncoder, AmdRadeonScanout, the DisplayPort training of AmdRadeonDpTrain),
// plus what this document adds: the FMT block (12.2), the hot-plug pins (12.3), the line buffer, DMIF and watermarks after every change
// (12.5) and HDMI/DP audio (12.6).
//
// One mode set of one CRTC follows RadeonKmsCore 12.6 and 12.10: the encoder prepare (DIG pick, the BIOS output lock, the eDP panel
// power, SelectCRTC_Source, FMT), the CRTC prepare (lock, DPMS off), the PLL choice (12.7) and programming with spread spectrum (12.8),
// SetCRTC_UsingDTDTiming, the surface (12.6), overscan and scaler (12.9), the encoder mode set (with the audio mode set of 12.6), the CRTC
// commit (DPMS on, unlock), the encoder commit (DPMS on with the DisplayPort link training, the output lock released), the LUT (an identity
// ramp), then the bandwidth update of 12.5 over every CRTC. Disabling a CRTC runs the encoder disable, the CRTC DPMS off and the PLL-off
// rule of 12.6, then the bandwidth update.
//
// Detection follows RadeonKmsCore.Platform.md 5: VGA by the EDID or, on a forced probe, DAC load detection; DVI/HDMI by the hot-plug pin
// and the EDID (DVI-I falls back to load detection on its DAC); LVDS by the BIOS panel; eDP by the panel with its power on and the DPCD;
// DisplayPort by the pin, then the DPCD and the EDID over AUX for a DisplayPort sink or the DDC line for a passive DVI/HDMI adapter. The
// hot-plug pin answers alone (no DDC traffic) when it agrees with the cached state of a probe that is not forced. A digital EDID on a DDC
// line shared with a digital connector leaves the analog connector empty, and the reverse.
//
// Outputs behind a DDC/data router (RadeonKmsCore 12.11): the router's DDC path is selected before every DDC read of the probe, its
// clock/data path in the mode set's prepare (the hook RadeonKmsCore calls). Not driven (refused with Unsupported): a router whose I2C
// line is unknown, and an external encoder ExternalEncoderControl cannot address (instance not 1 to 3, no encoder on the chip).
//
// Outputs behind a DisplayPort bridge (a Nutmeg DP-to-VGA or a Travis DP-to-LVDS chip; RadeonKmsCore 12.10, 12.12, Platform 5,
// AtomBios.md 12.8 and 12.10): the digital encoder sends DisplayPort to the bridge (encoder mode DP whatever the connector), the bridge's
// DPCD gives the link (a Nutmeg runs at 2.7 Gbit/s only, the lane count searched) and the panel mode (internal DP2 when the bridge sets
// DPCD 0x00D bit 0, else internal DP1), and the bridge's AUX channel carries the monitor's EDID after the bridge's DDC_SETUP action
// (ExternalEncoderControl 2.3). A VGA monitor behind the bridge is found by its EDID or, on a forced probe, by the bridge's
// DACLOAD_DETECTION; a panel behind a Travis by the BIOS panel or its EDID. The external encoder's INIT, ENCODER_SETUP, ENABLE and
// DISABLE run in RadeonKmsCore's sequences, the bridge goes to AdjustDisplayPll and SelectCRTC_Source, and a Travis driving a panel
// before DCE5 takes the sink's D3 after the transmitter is off. Another external encoder (no DP bridge) gets its INIT, ENCODER_SETUP,
// ENABLE and DISABLE the same way and is detected by its connector's rules.
// Deep colour is off as in the reference driver's default (an HDMI sink gets 8 bits per colour).
//
// Locking: every call takes the mode-set lock (thread context; the ATOM tables may sleep). The display-state queries the device's power
// management makes (active_crtcs, watermark_modes) take it too and must not be called with it held.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenModes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWatermark.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_evergreen {

inline constexpr uint32_t kMaxCrtcs = 6;
inline constexpr uint32_t kEdidBytes = 512;            // the base block and three extensions
inline constexpr uint32_t kSingleLinkKhz = 165000;     // TMDS single link (RadeonKmsCore 12.10)
inline constexpr uint32_t kScanoutPitchAlign = 64;     // pixels: DCE4 surfaces are 256-byte aligned (12.6) and the pitch keeps 64 pixels
inline constexpr uint32_t kMinPanelWidth = 320, kMinPanelHeight = 240;   // Platform 5: a smaller native mode is no panel

// The links a sink is reached through. The registration builds them over RadeonKmsCore's I2C and AUX code; tests use models.
class IAmdEvergreenDisplayLinks {
 public:
  // The connector's DDC line (null: none).
  virtual II2cBus* ddc(uint32_t output) = 0;
  // The DisplayPort AUX channel of a DP or eDP connector, as DPCD access and as I2C over AUX (null: none).
  virtual IDpcdAux* aux(uint32_t output) = 0;
  virtual II2cBus* aux_i2c(uint32_t output) = 0;
  // The I2C line of the DDC/data router in front of the connector (null: none, or the router is not usable).
  virtual II2cBus* router(uint32_t output) = 0;

 protected:
  ~IAmdEvergreenDisplayLinks() = default;
};

// The engine and memory clocks the display's watermarks are computed for (the device's power management).
class IAmdEvergreenDisplayClocks {
 public:
  virtual void display_clocks(WatermarkClocks* high, WatermarkClocks* low) = 0;

 protected:
  ~IAmdEvergreenDisplayClocks() = default;
};

// What the BIOS says about the display (AtomBios.md 12.11, 12.12, 15.3), read once at start.
struct AmdEvergreenKmsConfig {
  amd_radeon::PllLimits pixel_pll;         // FirmwareInfo's pixel PLL limits with the AVIVO divider ranges
  uint32_t max_pixel_clock_khz = 400000;
  uint32_t default_dispclk_10khz = 0;      // FirmwareInfo 2.1+ (with the DP adjustment of AtomBios 12.11); 0: none
  uint32_t dp_external_clock = 0;          // the board's DP reference clock (10 kHz); 0 none
  uint32_t dp_vco_10khz = 0;               // DCE6 (Aruba): the display clock DP audio's DTO runs from (`dp_vco_of`); 0 before DCE6
  uint32_t firmware_capability = 0;        // usFirmwareCapability (the engine/memory SS bits)
  bool gpu_backlight = false;              // ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU
  bool has_panel = false;                  // LCD_Info describes a panel of at least 320x240
  DisplayTiming panel_mode;                // its native mode
  uint8_t lcd_misc = 0;                    // ucLCD_Misc
  uint8_t lcd_ss_id = 0;                   // its spread-spectrum id
  bool dcpll_ss = false;                   // ASIC_InternalSS_Info has a DCPLL entry
  amd_radeon::RadeonSpreadSpectrum dcpll_spread;
  bool deep_colour = false;                // the reference driver's deep_color option (off by default)
};

// The DP VCO frequency the DCE6 audio DTO takes (RadeonKmsCore.Platform 3.4, "the DP VCO frequency"; 10 kHz): on DCE5 and later the
// current display clock, which is FirmwareInfo 2.1's raw default display clock, raised to 600 MHz on DCE6 below 539 MHz (0 included)
// as the radeon driver does for DisplayPort. `raw_default_dispclk` is ulDefaultDispEngineClkFreq before AtomBios 12.11's adjustment.
// 0 before DCE6 (the DCE4 set's DP DTO runs from the link clock instead).
uint32_t dp_vco_of(const AmdEvergreenChip& chip, uint32_t raw_default_dispclk);

enum class KmsStatus : uint8_t {
  Ok,
  BadOutput,      // no such output
  BadCrtc,        // no such CRTC
  BadMode,        // the mode is not one the output can drive (check_mode)
  Unsupported,    // an output this layer does not drive (see the header)
  NotConnected,   // nothing was detected on the output
  NoEncoder,      // the output has no encoder for the sink
  NoPll,          // no pixel PLL is free (12.7)
  NoLink,         // DisplayPort: no lane count and rate carry the mode, or the link did not train
  AtomFailed,     // a command table failed or is missing
  BadSurface,     // the frame buffer does not fit the scan-out rules (12.6)
};
const char* kms_status_name(KmsStatus status);

enum class ModeCheck : uint8_t { Ok, Invalid, ClockHigh, TooLarge, NotPanelMode, NoLink };

// The scan-out buffer: a linear 32-bit XRGB surface at a GPU (MC) address.
struct ScanoutBuffer {
  uint64_t address = 0;
  uint32_t width = 0, height = 0, pitch_pixels = 0;
};

// Reads the display facts of the BIOS. False when FirmwareInfo is missing or not a legacy revision (mode setting is then impossible).
[[nodiscard]] bool read_kms_config(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, AmdEvergreenKmsConfig* out);
// Platform 5: the bits per colour a sink is sent at a mode clock (`deep_colour` the option).
struct SinkDepth {
  amd_radeon::AtomConnector connector = amd_radeon::AtomConnector::Vga;
  bool digital = false, hdmi = false, dp_sink = false;
  uint32_t edid_bpc = 0, max_tmds_khz = 0;
  bool deep_colour_30 = false;
  uint8_t lcd_misc = 0;
};
uint32_t sink_bpc(const AmdEvergreenChip& chip, const SinkDepth& sink, uint32_t mode_clock_khz, bool deep_colour);

class AmdEvergreenKms {
 public:
  // Everything must outlive the object. `outputs` and `config` are copied; `image` is the BIOS (its spread-spectrum tables are read at
  // mode sets); `audio` may be null (no HDMI/DP audio).
  // `allocator` holds the EDID while it is read.
  AmdEvergreenKms(AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator,
                  const amd_atom::AmdAtomImage& image, IAmdEvergreenDisplayLinks& links, AmdEvergreenAudio* audio,
                  const AmdEvergreenOutputs& outputs, const AmdEvergreenKmsConfig& config);
  AmdEvergreenKms(const AmdEvergreenKms&) = delete;
  AmdEvergreenKms& operator=(const AmdEvergreenKms&) = delete;

  // Start and resume (RadeonKmsCore 7.5, 12.8 step 8, 12.10; 12.3): the BIOS scratch start-up values, the display-engine clock, the
  // transmitter INIT of every DIG encoder and the hot-plug pins (left off for panels) with their polarity. The sinks are forgotten.
  void initialize();
  // Driver stop: every CRTC off, the hot-plug pins off.
  void shutdown();

  uint32_t output_count() const { return outputs_.count; }
  const AmdEvergreenOutput& output(uint32_t index) const { return outputs_.outputs[index < outputs_.count ? index : 0]; }
  uint32_t crtc_count() const { return crtcs_; }

  // Detection (see the header). Returns whether a sink is there.
  bool detect(uint32_t output, bool force);
  bool connected(uint32_t output) const;
  bool digital_sink(uint32_t output) const;
  // The kept EDID: copies at most out.size() bytes and returns the EDID's length (0: none).
  uint32_t copy_edid(uint32_t output, ByteView out) const;
  // The modes the output can drive for its sink (EDID, panel or fallback), each passing check_mode; returns how many.
  uint32_t modes(uint32_t output, ArrayView<DisplayTiming> out) const;
  ModeCheck check_mode(uint32_t output, const DisplayTiming& mode) const;

  [[nodiscard]] KmsStatus set_mode(uint32_t output, uint32_t crtc, const DisplayTiming& mode, const ScanoutBuffer& fb);
  [[nodiscard]] KmsStatus disable(uint32_t crtc);
  // 12.2: a page flip of a running CRTC to another surface of the same size (vertical-blank synchronised).
  [[nodiscard]] KmsStatus flip(uint32_t crtc, uint64_t address);
  // After the first mode set: every CRTC this object does not drive is switched off (DPMS off: the firmware's boot-console heads), so
  // that no CRTC scans out with watermarks this driver did not compute and the power management may change clocks.
  void release_firmware_crtcs();
  // Suspend: every running CRTC off with its state kept; resume: initialize(), then the kept modes set again.
  void suspend();
  [[nodiscard]] KmsStatus resume();

  bool crtc_enabled(uint32_t crtc) const;
  uint32_t crtc_output(uint32_t crtc) const;   // the output a running CRTC drives (kMaxOutputs when off)
  // The CRTCs with a mode (bit per CRTC), and their modes as the watermark code sees them (one entry per CRTC of the chip).
  uint32_t active_crtcs() const;
  // The shortest vertical blank of the running CRTCs in microseconds ((vtotal - vdisplay) x htotal / pixel clock, rounded down);
  // 0xFFFFFFFF when none runs.
  uint32_t min_vblank_us() const;
  void watermark_modes(ArrayView<WatermarkMode> out) const;
  // 12.5 with the clocks the power management runs at (the high and low states; equal without DPM).
  void set_clocks(const WatermarkClocks& high, const WatermarkClocks& low);
  // The AtomCall of the step that failed last (Ok when none), and whether the last bandwidth update had every DMIF allocation done.
  amd_radeon::AtomCall last_atom_error() const { return last_atom_; }
  bool last_dmif_done() const { return dmif_done_; }
  // DisplayPort link training outcome of the last DP mode set.
  bool last_link_trained() const { return link_trained_; }
  // Audio calls of the mode sets that the audio block refused (the picture is up; the sound is not).
  uint32_t audio_errors() const { return audio_errors_; }
  // DDC router switches that failed (the DDC read of that probe was skipped).
  uint32_t router_errors() const { return router_errors_; }
  // External-encoder DDC_SETUP calls that failed (the EDID read of that probe was skipped).
  uint32_t bridge_errors() const { return bridge_errors_; }

 private:
  struct Sink {
    bool connected = false, digital = false, hdmi = false, audio = false, dp = false, deep_colour_30 = false;
    uint32_t bpc = 0, max_tmds_khz = 0;
    Dpcd::Capabilities caps;
    uint8_t edp_config = 0;
    uint32_t edid_bytes = 0;
    uint8_t edid[kEdidBytes] = {};
    EdidAudio::Info audio_info;
  };
  struct Crtc {
    bool enabled = false;
    bool suspended = false;   // off for a suspend, set again at resume
    uint32_t output = kMaxOutputs;
    amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
    DisplayTiming mode;
    ScanoutBuffer fb;
    amd_radeon::AtomEncoderState encoder;
    uint32_t bpc = 8;
  };
  class Hooks final : public amd_radeon::IAmdRadeonEncoderHooks {
   public:
    Hooks(AmdEvergreenKms& kms, uint32_t output) : kms_(kms), output_(output) {}
    bool hpd_sense(uint8_t hpd) override;
    IDpcdAux* dpcd() override;
    bool train_link(amd_radeon::IAmdRadeonDpTables& tables) override;
    void program_fmt(const amd_radeon::AtomEncoderState& state) override;
    // The router's clock/data path for this connector (true without a router or without a clock/data record).
    bool select_router_port() override;
    void audio_dpms(bool on) override;
    void audio_mode_set() override;
    void hdmi_disable() override;
    // The state the audio calls work on (the mode set fills it before the encoder runs).
    const amd_radeon::AtomEncoderState* state = nullptr;
    bool trained = false;
    bool training_tried = false;

   private:
    AmdEvergreenKms& kms_;
    uint32_t output_;
  };

  bool detect_locked(uint32_t output, bool force);
  // Detection through a DP bridge into `fresh` (see the header).
  void detect_bridge(uint32_t output, bool force, Sink& fresh);
  // The output's digital encoder with its external encoder, as the bridge's DDC_SETUP and DACLOAD_DETECTION take it: encoder mode DP
  // for a DP bridge with the link of `caps` (the bridge's most lanes at its highest rate; 1.62 Gbit/s on one lane without a DPCD).
  amd_radeon::AtomEncoderState bridge_state(uint32_t output, const Dpcd::Capabilities& caps) const;
  // ExternalEncoderControl DDC_SETUP before a DDC read through the external encoder: run when the table is revision 2.3 (the first
  // with the action); false when that table call failed (the read is then skipped).
  [[nodiscard]] bool bridge_ddc_setup(uint32_t output, const Dpcd::Capabilities& caps);
  // The connector's DDC line with its router switched to it (null when the switch failed or there is no line).
  II2cBus* routed_ddc(uint32_t output);
  // The EDID on `bus` into the sink with its facts; false (the sink's EDID cleared) when none checks.
  [[nodiscard]] bool read_edid(II2cBus* bus, Sink& sink);
  amd_radeon::AtomEncoderState panel_state(uint32_t output) const;
  [[nodiscard]] bool build_encoder(uint32_t output, uint32_t crtc, const DisplayTiming& mode, amd_radeon::RadeonPll pll,
                                   amd_radeon::AtomEncoderState* out) const;
  [[nodiscard]] KmsStatus set_mode_locked(uint32_t output, uint32_t crtc, const DisplayTiming& mode, const ScanoutBuffer& fb);
  [[nodiscard]] KmsStatus disable_locked(uint32_t crtc, bool keep);
  [[nodiscard]] KmsStatus atom_fail(amd_radeon::AtomCall call);
  uint32_t others(uint32_t crtc, amd_radeon::PllUser* out) const;
  ModeCheck check_locked(uint32_t output, const DisplayTiming& mode) const;
  uint32_t bpc_locked(uint32_t output, uint32_t clock_khz) const;
  [[nodiscard]] bool spread_for(const amd_radeon::AtomEncoderState& state, uint32_t clock_khz, amd_radeon::RadeonSpreadSpectrum* out) const;
  void load_identity_lut(uint32_t crtc);
  void update_bandwidth();
  void watermark_modes_locked(ArrayView<WatermarkMode> out) const;

  AmdEvergreenHardware& hw_;
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  allocators::IAllocator& allocator_;
  const amd_atom::AmdAtomImage& image_;
  IAmdEvergreenDisplayLinks& links_;
  AmdEvergreenAudio* audio_;
  AmdEvergreenOutputs outputs_;
  AmdEvergreenKmsConfig config_;
  amd_radeon::AmdRadeonChip radeon_;   // the encoder classes keep a reference
  uint32_t crtcs_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonAtomCrtc atom_crtc_;
  amd_radeon::AmdRadeonAtomEncoder encoder_;
  amd_radeon::AmdRadeonDigBlocks digs_;
  amd_radeon::AmdRadeonScanoutShared scanout_shared_;
  mutable kernel::Mutex lock_;
  Sink sinks_[kMaxOutputs];
  Crtc crtc_state_[kMaxCrtcs];
  WatermarkClocks high_, low_;
  amd_radeon::AtomCall last_atom_ = amd_radeon::AtomCall::Ok;
  bool dmif_done_ = true;
  bool link_trained_ = false;
  uint32_t audio_errors_ = 0;
  uint32_t router_errors_ = 0;
  uint32_t bridge_errors_ = 0;
};

}  // namespace hardware::amd_evergreen
