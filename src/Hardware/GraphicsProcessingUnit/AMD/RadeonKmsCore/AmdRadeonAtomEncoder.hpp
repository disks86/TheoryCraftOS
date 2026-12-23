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

// The encoders of the ATOM display path (docs/Hardware/AMD/RadeonKmsCore.md 12.5 and 12.10, AtomBios.md 12.10, 12.13 and 12.14): the
// encoder mode, the DIG encoder assignment, the argument forms of DIGxEncoderControl (v1 to v5), the transmitter tables (v1 to v6),
// ExternalEncoderControl (frev 1, 2.1/2.2, 2.3), the DAC, TV, DVO and pre-DIG LVDS/TMDS encoder tables, the OutputControl tables,
// EnableYUV, SelectCRTC_Source as an encoder sees it, DPEncoderService, the eDP panel power, the backlight, the DPMS orders of DIG and
// pre-DIG outputs, prepare, mode set, commit, disable, encoder init and analog detection (DAC_LoadDetection and the bridge's
// DACLOAD_DETECTION with the BIOS_0 scratch bits). AmdRadeonAtomDpTables is IAmdRadeonDpTables (AmdRadeonDpTrain) over these tables.
//
// What belongs to the family or the connector layer is behind IAmdRadeonEncoderHooks: the hot-plug pin, the sink's AUX channel, link
// training with these tables, the FMT/dither block, the DDC router and the HDMI/DP audio block.
//
// Clocks are kHz unless a name says 10 kHz.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDpTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

// The connector an encoder drives (the DRM connector types the radeon driver tells apart).
enum class AtomConnector : uint8_t {
  Vga, DviI, DviD, DviA, HdmiA, HdmiB, Lvds, DisplayPort, Edp, Composite, SVideo, NinePinDin, Component,
};
// The user's audio choice combined with the driver's switch: Off (no audio anywhere, or this connector's audio disabled), Auto (HDMI
// when the monitor is an HDMI sink), On (HDMI forced on the digital output).
enum class AudioPolicy : uint8_t { Off, Auto, On };
// The Apple machines with their own rules (DMI product name; the caller matches it).
enum class AppleBoard : uint8_t { None, IMac10_1, IMac11_1, IMac11_2 };
enum class AtomDetect : uint8_t { Unknown, Connected, Disconnected };

inline constexpr uint8_t kAtomNoHpd = 0xff;
inline constexpr uint8_t kAtomNoDig = 0xff;
inline constexpr uint32_t kAtomMaxDig = 7;

// What decides the encoder mode (12.10, "Selection").
struct AtomEncoderModeInput {
  AtomConnector connector = AtomConnector::Vga;
  uint8_t encoder_object_id = 0;   // ENCODER_OBJECT_ID_*
  bool dp_bridge = false;          // an external DP bridge encoder (Nutmeg, Travis, ...) sits behind the connector
  bool mst = false;                // a DP MST stream
  bool digital = true;             // DVI-I and HDMI-B: the digital half is in use (else the analog device)
  AudioPolicy audio = AudioPolicy::Auto;
  bool hdmi_sink = false;          // the monitor's EDID says HDMI
  bool sink_has_audio = false;     // the monitor's EDID lists audio
  uint8_t dp_sink_type = 0;        // DP connectors: CONNECTOR_OBJECT_ID_* of the sink (DisplayPort, eDP, or a passive adapter's)
};
// ATOM_ENCODER_MODE_*. A DP bridge is DP and the DVO encoders DVO whatever the connector; TV connectors give TV; DP audio only on DCE4
// (not DCE5 and later) with an audio sink.
uint8_t atom_encoder_mode(const AmdRadeonChip& chip, const AtomEncoderModeInput& input);
inline bool atom_mode_is_dp(uint8_t mode) { return mode == 0x00 || mode == 0x05; }   // DP, DP audio / DP MST

// Single-link TMDS ends at 165 MHz. A DVI connector (DVI-I, DVI-D, HDMI-B, or a DP connector without a DP sink) runs dual link above
// it, except for an HDMI sink (HDMI 1.3 single link carries up to 340 MHz).
bool atom_dual_link(AtomConnector connector, bool dp_sink, bool hdmi_sink, uint32_t clock_khz);
// The PANEL_*BIT_PER_COLOR code of a depth: 0 unknown, 6 → 1, 8 → 2, 10 → 3, 12 → 4, 16 → 5; any other depth is taken as 8.
uint8_t atom_bpc_code(uint32_t bpc);
bool atom_is_dig_encoder(uint8_t encoder_object_id);

// 12.10 "DIG encoder assignment". `others_in_use`: the DIGs other encoders hold (DCE3 only). False for an encoder without a DIG.
struct AtomDigPick {
  uint8_t encoder_object_id = 0;
  bool link_b = false;
  uint32_t crtc = 0;
  AppleBoard apple = AppleBoard::None;
  uint32_t others_in_use = 0;
};
[[nodiscard]] bool atom_pick_dig(const AmdRadeonChip& chip, const AtomDigPick& pick, uint8_t* dig);

// The DIG blocks held by encoders (one per device; mode sets of two connectors may run at once).
class AmdRadeonDigBlocks {
 public:
  // Picks the DIG for `pick` (with the others' blocks) and marks it held; `*was_held` reports a block another encoder already held
  // (the reference logs it and goes on; so does this).
  [[nodiscard]] bool acquire(const AmdRadeonChip& chip, AtomDigPick pick, uint8_t* dig, bool* was_held);
  void release(uint8_t dig);
  uint32_t held() const;

 private:
  mutable kernel::Mutex lock_;
  uint32_t held_ = 0;
};

// One encoder and what it drives, as the mode set has it.
struct AtomEncoderState {
  uint8_t encoder_object_id = 0;     // ENCODER_OBJECT_ID_*
  uint8_t connector_object_id = 0;   // CONNECTOR_OBJECT_ID_* of the connector (transmitter and external encoder INIT)
  AtomConnector connector = AtomConnector::Vga;
  uint32_t devices = 0;              // ATOM_DEVICE_*_SUPPORT bits the encoder can drive
  uint32_t active_device = 0;        // the one it drives now
  uint8_t encoder_mode = 0;          // atom_encoder_mode()
  uint8_t dig = kAtomNoDig;          // the DIG block (atom_pick_dig)
  bool link_b = false;
  bool coherent = true;              // TMDS coherent mode (the connector's choice)
  bool dual_link = false;            // atom_dual_link()
  uint32_t pixel_clock_khz = 0;      // the adjusted mode's clock
  uint32_t bpc = 8;                  // the CRTC's bits per colour (0 unknown)
  uint32_t dp_rate_khz = 0;          // DP: 162000, 270000, 324000 or 540000
  uint32_t dp_lanes = 0;             // DP: 1, 2 or 4
  uint8_t panel_mode = 0;            // DP_PANEL_MODE_* (dp_panel_mode())
  uint8_t hpd = kAtomNoHpd;          // the connector's hot-plug pin, 0 to 5
  uint32_t crtc = 0;
  uint8_t pll_id = 0;                // the CRTC's ATOM PLL id (ATOM_PPLL1, ATOM_PPLL2, ATOM_PPLL0/DCPLL)
  bool dp_extclk = false;            // the board feeds the DP reference clock from outside
  uint8_t igp_lane_info = 0;         // IGP boards: the PCIe lanes of the UNIPHY (bit 0 lanes 0-3 ... bit 3 lanes 12-15)
  uint8_t lcd_misc = 0;              // LCD: ATOM_PANEL_MISC_* of the panel
  uint8_t tv_standard = 1;           // TV: ATOM_TV_* (NTSC 1 ... SECAM 8)
  uint8_t ext_encoder_enum = 0;      // the external encoder's GRAPH_OBJECT_ENUM_ID (1 to 3), 0 none
  uint8_t bridge_object_id = 0;      // the external DP bridge's ENCODER_OBJECT_ID (Nutmeg, Travis), 0 none
  uint8_t dpcd_revision = 0;         // the sink's DPCD 0x000 (DP: the D3 write needs 1.1)
  bool audio = false;                // audio is not switched off (12.10 HDMI step; Platform 3)
  AppleBoard apple = AppleBoard::None;
};

// What the family and the connector layer do for an encoder sequence.
class IAmdRadeonEncoderHooks {
 public:
  // The connector's hot-plug pin is asserted (eDP power-up).
  [[nodiscard]] virtual bool hpd_sense(uint8_t hpd) = 0;
  // The sink's AUX channel; null when there is none.
  virtual IDpcdAux* dpcd() = 0;
  // 12.12 link training through `tables` (dp_train_link with the connector's capabilities and link).
  [[nodiscard]] virtual bool train_link(IAmdRadeonDpTables& tables) = 0;
  // Prepare: the family's FMT (dither and truncation) block for the encoder's CRTC.
  virtual void program_fmt(const AtomEncoderState& state) = 0;
  // Prepare: select the connector's clock/data router port (true when there is no router).
  [[nodiscard]] virtual bool select_router_port() = 0;
  // HDMI and DP outputs with audio: the audio block's DPMS, its mode set, and HDMI off at disable (Platform 3).
  virtual void audio_dpms(bool on) = 0;
  virtual void audio_mode_set() = 0;
  virtual void hdmi_disable() = 0;

 protected:
  IAmdRadeonEncoderHooks() = default;
  ~IAmdRadeonEncoderHooks() = default;
};

// DPEncoderService actions (radeon atombios.h ATOM_DP_ACTION_*) and its configuration bits.
namespace dp_service {
inline constexpr uint8_t kGetSinkType = 0x01, kTrainingStart = 0x02, kTrainingComplete = 0x03, kTrainingPatternSel = 0x04;
inline constexpr uint8_t kConfigDig2Encoder = 0x01, kConfigLinkB = 0x04;
}  // namespace dp_service

class AmdRadeonAtomEncoder {
 public:
  AmdRadeonAtomEncoder(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip,
                       AmdRadeonBiosScratch& scratch, driver::ITimeSource& time)
      : runner_(runner), access_(access), chip_(chip), scratch_(scratch), time_(time) {}

  // ---- the tables
  // DIGxEncoderControl on DCE4 and later, DIG1/DIG2EncoderControl before (by the DIG number). `panel_mode` goes with
  // ATOM_ENCODER_CMD_SETUP_PANEL_MODE. An encoder without a DIG, a DIG beyond the chip's, or a DP link that is not 1.62, 2.7, 3.24 or
  // 5.4 Gbit/s on 1, 2 or 4 lanes is BadArgument.
  [[nodiscard]] AtomCall dig_encoder(const AtomEncoderState& s, uint8_t action, uint8_t panel_mode = 0);
  // UNIPHYTransmitterControl (UNIPHY to UNIPHY3), LVTMATransmitterControl (LVTMA), DVOOutputControl (the AVIVO DVO). `lane` and
  // `lane_set` go with SETUP_VSEMPH.
  [[nodiscard]] AtomCall transmitter(const AtomEncoderState& s, uint8_t action, uint8_t lane = 0, uint8_t lane_set = 0);
  // ExternalEncoderControl for the encoder's external encoder (NotApplicable without one).
  [[nodiscard]] AtomCall external_encoder(const AtomEncoderState& s, uint8_t action);
  // DAC1/DAC2EncoderControl: PS2 for a CRT, CV for component video, NTSC or PAL for TV.
  [[nodiscard]] AtomCall dac(const AtomEncoderState& s, bool enable);
  [[nodiscard]] AtomCall tv(const AtomEncoderState& s, bool enable);
  // DVOEncoderControl (crev 1 on R4xx/R5xx: the external TMDS form; 2 RS600/RS690/RS740; 3 R6xx; 4 with the bits per colour).
  [[nodiscard]] AtomCall dvo(const AtomEncoderState& s, bool enable);
  // The pre-DIG digital encoders: LVDSEncoderControl, TMDS1EncoderControl, TMDS2EncoderControl (LVTM1 driving a DFP).
  [[nodiscard]] AtomCall digital(const AtomEncoderState& s, bool enable);
  // The OutputControl table of a pre-DIG output with `action` (ATOM_ENABLE, ATOM_DISABLE, ATOM_LCD_BLON, ...).
  [[nodiscard]] AtomCall output_control(const AtomEncoderState& s, uint8_t action);
  // EnableYUV for the TV or CV output of the encoder's CRTC, with BIOS_3 telling the table which device is active meanwhile.
  [[nodiscard]] AtomCall yuv(const AtomEncoderState& s, bool enable);
  // SelectCRTC_Source for this encoder (v1: the device index, v2/v3: the encoder id and mode), then the scratch routing bits.
  [[nodiscard]] AtomCall select_crtc_source(const AtomEncoderState& s);
  // DPEncoderService "get sink type" on DDC line `ddc_line`: the sink's CONNECTOR_OBJECT_ID in `*sink`.
  [[nodiscard]] AtomCall dp_sink_type(uint8_t ddc_line, uint8_t* sink);
  // DPEncoderService training actions (the pre-DCE4 training path of AmdRadeonDpTrain).
  [[nodiscard]] AtomCall dp_encoder_service(const AtomEncoderState& s, uint8_t action, uint8_t pattern);

  // eDP panel power (DCE4 and later, eDP connectors; NotApplicable otherwise): POWER_ON, then the hot-plug pin polled for up to 300 ms
  // in 1 ms steps (Failed when it never comes); POWER_OFF.
  [[nodiscard]] AtomCall edp_panel_power(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks);
  // AtomBios.md 12.13: with the GPU in charge of the backlight (`gpu_controls`, ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU) the level goes to
  // BIOS_2 bits 15:8 and is applied with BL_BRIGHTNESS_CONTROL then LCD_BLON (level 0: LCD_BLOFF), on the transmitter of a DIG or
  // LCD1OutputControl of a pre-DIG LVDS. NotApplicable when the platform controls it or the encoder drives no LCD.
  [[nodiscard]] AtomCall set_backlight(const AtomEncoderState& s, uint8_t level, bool gpu_controls);

  // ---- the sequences (each step runs even when an earlier one failed; the first failure is returned)
  // 12.10 DPMS: the audio block, the DIG or pre-DIG order by encoder and generation, then the scratch DPMS bits.
  // `backlight_level` and `gpu_backlight`: the LCD's restored level when the GPU drives the backlight.
  [[nodiscard]] AtomCall dpms(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks, uint8_t backlight_level = 0,
                              bool gpu_backlight = false);
  // Prepare: the DIG of a digital output is picked (`blocks`, the previous one released), the BIOS scratch output lock taken, the
  // router port selected, the eDP panel powered, SelectCRTC_Source run, the FMT block programmed.
  [[nodiscard]] AtomCall prepare(AtomEncoderState& s, AmdRadeonDigBlocks& blocks, IAmdRadeonEncoderHooks& hooks);
  // Mode set: DPMS off, EnableYUV on AVIVO before DCE4, the encoder's table (DIG outputs: nothing, they are programmed at DPMS on),
  // the quirks (the 0x71c5 LVTMA bit depth, the interleave bit of DATA_FORMAT), the audio mode set.
  [[nodiscard]] AtomCall mode_set(const AtomEncoderState& s, bool interlaced, IAmdRadeonEncoderHooks& hooks);
  // Commit: DPMS on, then the output lock released.
  [[nodiscard]] AtomCall commit(const AtomEncoderState& s, IAmdRadeonEncoderHooks& hooks, uint8_t backlight_level = 0,
                                bool gpu_backlight = false);
  // Disable: DPMS off and the encoder's table off (skipped before DCE3 while `shared_in_use`: another connector uses the same encoder),
  // HDMI off, the DIG released (not for a DP MST stream).
  [[nodiscard]] AtomCall disable(AtomEncoderState& s, AmdRadeonDigBlocks& blocks, IAmdRadeonEncoderHooks& hooks, bool shared_in_use);
  // Start and resume: the transmitter INIT of a DIG encoder; the external encoder's ENCODER_INIT on DCE4.1 and DCE6.1.
  [[nodiscard]] AtomCall init(const AtomEncoderState& s);
  // DCE4.1 and DCE6.1 external encoders: DDC_SETUP before a DDC read through the bridge.
  [[nodiscard]] AtomCall external_ddc_setup(const AtomEncoderState& s);

  // Analog detection of the connector with `connector_devices`: DAC_LoadDetection on the encoder's DAC (CRT1, CRT2, CV, TV1 in that
  // order; YPrPb for CV and TV from crev 3), then BIOS_0. Unknown when no analog device or no table.
  [[nodiscard]] AtomDetect dac_detect(const AtomEncoderState& s, uint32_t connector_devices);
  // DCE4 and later, a DP-to-VGA bridge: the bridge's DACLOAD_DETECTION, then BIOS_0.
  [[nodiscard]] AtomDetect bridge_detect(const AtomEncoderState& s, uint32_t connector_devices);
  // The BIOS_0 bits of `connector_devices` (12.10 "Analog detection").
  static bool load_present(uint32_t bios0, uint32_t connector_devices);

 private:
  [[nodiscard]] AtomCall dpms_dig(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks, uint8_t level, bool gpu_bl);
  [[nodiscard]] AtomCall dpms_avivo(const AtomEncoderState& s, bool on, uint8_t level, bool gpu_bl);
  [[nodiscard]] AtomCall dp_sink_d3(const AtomEncoderState& s, IAmdRadeonEncoderHooks& hooks);
  [[nodiscard]] AtomCall output_table(const AtomEncoderState& s, uint32_t* index) const;
  uint32_t scratch0() const;

  IAmdRadeonAtomRunner& runner_;
  AmdRadeonRegisterAccess& access_;
  const AmdRadeonChip& chip_;
  AmdRadeonBiosScratch& scratch_;
  driver::ITimeSource& time_;
};

// The DP training tables of one encoder (IAmdRadeonDpTables of AmdRadeonDpTrain) over AmdRadeonAtomEncoder.
class AmdRadeonAtomDpTables final : public IAmdRadeonDpTables {
 public:
  AmdRadeonAtomDpTables(AmdRadeonAtomEncoder& encoder, const AtomEncoderState& state) : encoder_(encoder), state_(state) {}
  bool dig_encoder_command(uint8_t command) override;
  bool encoder_service(DpServiceAction action, uint32_t link_rate, uint32_t lanes, uint8_t pattern) override;
  bool transmitter_vsemph(uint8_t lane, uint8_t lane_set) override;

 private:
  AmdRadeonAtomEncoder& encoder_;
  const AtomEncoderState& state_;
};

}  // namespace hardware::amd_radeon
