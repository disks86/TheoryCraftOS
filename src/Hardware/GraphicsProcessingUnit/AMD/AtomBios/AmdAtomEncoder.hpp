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

// Encoders and transmitters (docs/Hardware/AMD/AtomBios.md 12.10, with the DC forms of 12.17):
//   - the encoder mode of a sink, dual link and the lane count, the fixed DIG-to-PHY map of DCE6/8/10;
//   - DIGxEncoderControl crev 1-5 (the v5 action-specific sub-structures), UNIPHY/DIG1 and LVTMA TransmitterControl crev 1-6, the eDP
//     panel power-up with its HPD poll, ExternalEncoderControl 1.x/2.1/2.2/2.3, SelectCRTC_Source crev 1-3, DAC1/DAC2EncoderControl,
//     DAC_LoadDetection and its BIOS_SCRATCH_0 result, DVOOutputControl;
//   - the connection bits of BIOS_SCRATCH_0/3/6;
//   - the enable and disable sequences of a DIG output, with the DP link training, backlight and sink power behind IAtomDigOutputHooks.
// Each call looks the table's revision up in the image, fills the parameter space of that revision field by field, and returns the
// interpreter's error when the table fails. A value that the revision cannot carry (a 5.40 Gb/s link on a table that knows only 2.70, a
// fourth UNIPHY on a table with two select bits) is BadArgument, never silently truncated.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Modes, links and lanes

enum class AtomSinkKind : uint8_t {
  DisplayPort,   // a DP sink
  Edp,           // an eDP panel
  DpBridge,      // a DP bridge (NUTMEG, TRAVIS) in front of the sink
  Dvo,           // the DVO encoder
  Lvds,          // an LVDS panel
  Vga,           // VGA
  DviAnalog,     // the analog half of DVI-I
  Tv,            // a TV connector (composite, S-video, component)
  DviDigital,    // digital DVI or HDMI connector: DVI or HDMI mode by the sink and audio
};
// ATOM_ENCODER_MODE_*: DP for DP/eDP/bridges, DVO, LVDS, CRT for VGA and analog DVI-I, TV, and HDMI only when the sink is HDMI and audio is
// wanted (DVI otherwise).
uint8_t select_encoder_mode(AtomSinkKind kind, bool sink_is_hdmi, bool audio);

inline constexpr uint32_t kSingleLinkTmdsMaxKhz = 165000;   // the single-link TMDS limit (12.10, SetPixelClock crev 7)
// A DVI link is dual link when the connector can carry it and the pixel clock exceeds the single-link limit.
bool is_dual_link(uint8_t encoder_mode, uint32_t pixel_clock_khz, bool dual_link_connector);
// Lanes of a link: DP the trained count, dual link 8, other TMDS/LVDS 4.
uint8_t link_lane_count(uint8_t encoder_mode, bool dual_link, uint8_t dp_lanes);

// The HDMI deep-colour clock (12.11 step 2, 12.17): 10 bpc x 5/4, 12 bpc x 3/2, 16 bpc x 2, any other depth unchanged.
uint64_t hdmi_deep_colour_khz(uint32_t khz, uint8_t bpc);

// PANEL_*BIT_PER_COLOR for 0 (undefined), 6, 8, 10, 12 and 16 bits per colour; false for any other depth.
[[nodiscard]] bool bpc_code(uint8_t bpc, uint8_t* code);

enum class AtomPhy : uint8_t { Uniphy0, Uniphy1, Uniphy2, Uniphy3, Lvtma };
struct AtomPhyLink {
  AtomPhy phy = AtomPhy::Uniphy0;
  bool link_b = false;
};
// The fixed DIG-to-PHY map of DCE6, DCE8 and DCE10: DIG1 (0) UNIPHY0 A, DIG2 UNIPHY0 B, DIG3 UNIPHY1 A, DIG4 UNIPHY1 B, DIG5 UNIPHY2 A,
// DIG6 UNIPHY2 B, DIG7 UNIPHY3 A. False for a DIG number above 6.
[[nodiscard]] bool dce6_dig_phy(uint8_t dig, AtomPhyLink* out);
// ATOM_PHY_ID_UNIPHYA-G of TransmitterControl crev 5/6: UNIPHY0 link A/B = A/B, UNIPHY1 = C/D, UNIPHY2 = E/F, UNIPHY3 = G (link A only).
// False for LVTMA and for UNIPHY3 link B.
[[nodiscard]] bool phy_id(const AtomPhyLink& link, uint8_t* id);

inline constexpr uint8_t kNoHpd = 0xFF;   // no HPD pin (the 0-based pin otherwise: 0 = HPD1 ... 5 = HPD6)

// ---------------------------------------------------------------------------------------------------------------------------------------
// DIGxEncoderControl (command 4)

struct AtomDigEncoderArgs {
  uint8_t action = 0;               // ATOM_ENABLE, ATOM_DISABLE, ATOM_ENCODER_CMD_* (SETUP, SETUP_PANEL_MODE, DP training, VIDEO_ON/OFF)
  uint32_t pixel_clock_khz = 0;
  uint8_t encoder_mode = 0;         // ATOM_ENCODER_MODE_*
  uint8_t panel_mode = 0;           // DP_PANEL_MODE_* for ATOM_ENCODER_CMD_SETUP_PANEL_MODE
  uint8_t lanes = 0;
  uint32_t dp_link_rate_khz = 0;    // DP modes: 162000, 270000 (every crev), 324000 and 540000 (crev 4, 5)
  uint8_t dig = 0;                  // 0-based DIG number (crev 3+)
  uint8_t bpc = 8;                  // bits per colour (crev 3+): 0, 6, 8, 10, 12, 16
  AtomPhyLink phy;                  // crev 1/2: transmitter and link select
  uint8_t hpd_pin = kNoHpd;         // crev 4: 0-based HPD pin, passed as pin + 1
};
// crev 1 and 2 share the first layout (the config byte holds the transmitter and link select, then the 2.70 Gb/s bit, which is set after the
// select as section 16 asks); crev 3 adds the DIG select and bpc; crev 4 the two-bit rate code and the HPD id; crev 5 takes a sub-structure
// by action: SETUP_PANEL_MODE, STREAM_SETUP (pixel clock / 10 as u32, HDMI deep colour scaled as 12.17 says, link rate / 27000) or the
// generic command. LINK_SETUP is refused (BadArgument): the document does not describe its fields. Other revisions: BadRevision.
[[nodiscard]] AtomError dig_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigEncoderArgs& args,
                                            AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// TransmitterControl (UNIPHY / DIG1 command 76, LVTMA command 77)

struct AtomTransmitterArgs {
  uint8_t action = 0;               // ATOM_TRANSMITTER_ACTION_*
  AtomPhyLink phy;                  // the PHY and link; AtomPhy::Lvtma runs LVTMATransmitterControl
  uint8_t dig = 0;                  // 0-based DIG number driving the PHY
  uint8_t encoder_mode = 0;         // ATOM_ENCODER_MODE_*: DP makes the link coherent and picks the DP clock rules
  uint32_t pixel_clock_khz = 0;     // TMDS/LVDS clock (halved on the wire for dual link)
  uint32_t dp_link_rate_khz = 0;    // DP: the symbol clock
  uint8_t dp_lanes = 0;             // DP lane count
  bool dual_link = false;
  bool coherent = false;            // coherent mode for DVI/HDMI (always on for DP)
  uint8_t pll = 0;                  // the CRTC's PLL id (ATOM_PPLL1/2, DCPLL/PPLL0, PPLL3): the reference clock source of crev 3+
  bool dp_external_clock = false;   // the board has a DP external clock (FirmwareInfo usUniphyDPModeExtClkFreq != 0)
  uint8_t hpd_pin = kNoHpd;         // crev 5/6: 0-based HPD pin, passed as pin + 1
  uint8_t connector_id = 0;         // the connector's 8-bit object id: INIT (usInitInfo) and crev 5/6 ucConnObjId
  uint8_t lane_select = 0;          // SETUP_VSEMPH: the lane (crev 1-4)
  uint8_t lane_set = 0;             // SETUP_VSEMPH: the DPCD lane-set byte (voltage swing, pre-emphasis)
  bool dc_convention = false;       // 12.17: DC passes digfe_sel = 0 (crev 6)
};
// crev 1: clock / 10, config (PPLL clock source, DIG1/DIG2, link, coherent, 8-lane); crev 2: the V2 config bits (dual-link connector,
// coherent, link, encoder, DP connector, transmitter select); crev 3: plus lanes, encoder = DIG & 1, reference clock = the PLL or 2 for DP
// with an external clock; crev 4: DP reference = EXTCLK or DCPLL; crev 5: symbol clock / 10, PHY id, lanes, connector, DIG mode, clock
// source, coherent, HPD select, 1 << DIG, lane set; crev 6: as 5 with a u32 symbol clock and the lane set or DIG mode in one byte.
// INIT puts the connector id where the clock goes (crev 1-4); SETUP_VSEMPH the lane select and lane set (crev 1-4). Other revisions:
// BadRevision (crev 7 of 12.17 included: its structure is not in the companion tables).
[[nodiscard]] AtomError transmitter_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& args,
                                            AtomRun* run = nullptr);

// eDP panel power (12.10): transmitter POWER_ON, then the connector's HPD pin polled every 1 ms for up to 300 ms. Timeout when the panel never
// asserts HPD; the table's error when it fails.
class IAtomHpdSense {
 public:
  virtual bool hpd_asserted() = 0;

 protected:
  IAtomHpdSense() = default;
  ~IAtomHpdSense() = default;
};
inline constexpr uint32_t kEdpPowerPollMs = 300;
[[nodiscard]] AtomError edp_panel_power_on(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter,
                                           IAtomHpdSense& hpd, driver::ITimeSource& time, AtomRun* run = nullptr);
[[nodiscard]] AtomError edp_panel_power_off(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter,
                                            AtomRun* run = nullptr);
// 12.13 with the driver owning the backlight (gpu_controls_backlight): the level goes to BIOS_SCRATCH_2 bits 15:8 (store_backlight_level,
// where the table reads it), then the transmitter runs BL_BRIGHTNESS_CONTROL and LCD_BLON; level 0 runs LCD_BLOFF instead.
[[nodiscard]] AtomError set_backlight_level(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, const AmdAtomImage& image, uint32_t scratch_base,
                                            const AtomTransmitterArgs& transmitter, uint8_t level);

// ---------------------------------------------------------------------------------------------------------------------------------------
// ExternalEncoderControl (command 50)

struct AtomExternalEncoderArgs {
  uint8_t action = 0;               // ATOM_ENABLE/DISABLE, EXTERNAL_ENCODER_ACTION_V3_* (2.3)
  uint32_t pixel_clock_khz = 0;
  uint8_t encoder_mode = 0;
  uint32_t dp_link_rate_khz = 0;    // 2.1/2.2: 162000 or 270000; 2.3: also 540000
  uint8_t lanes = 0;
  uint8_t bpc = 8;                  // 2.3
  uint8_t encoder_enum = 1;         // 2.3: the external encoder's enum id (1-3) -> ENCODER1-3
  uint8_t connector_id = 0;         // 2.3 ENCODER_INIT: the connector's 8-bit object id
};
// frev 1: no parameters (a zeroed PS); 2.1/2.2: the DIG-encoder layout (action, pixel clock / 10, mode, 2.70 Gb/s bit, lanes); 2.3: the V3
// layout (connector id for ENCODER_INIT, the rate code, the encoder instance, bpc). Other revisions (2.4 included, which DC never calls):
// BadRevision.
[[nodiscard]] AtomError external_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomExternalEncoderArgs& args,
                                                 AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// SelectCRTC_Source (command 42)

// ASIC_INT_DIGn_ENCODER_ID for the 0-based DIG number n - 1 (0-6); 0xFF for any other.
uint8_t asic_dig_encoder_id(uint8_t dig);
struct AtomCrtcSourceArgs {
  uint8_t crtc = 0;
  uint8_t device_index = 0;         // crev 1: ATOM_DEVICE_*_INDEX
  uint8_t encoder_id = 0;           // crev 2/3: ASIC_INT_*_ENCODER_ID
  uint8_t encoder_mode = 0;         // crev 2/3
  uint8_t bpc = 8;                  // crev 3: the destination depth
};
[[nodiscard]] AtomError select_crtc_source(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomCrtcSourceArgs& args,
                                           AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// DACs (commands 24, 25, 21) and DVO output (26)

enum class AtomDac : uint8_t { A = 0, B = 1 };   // ATOM_DAC_A / ATOM_DAC_B
enum class AtomDacStandard : uint8_t { Ps2 = 1, Cv = 2, Ntsc = 3, Pal = 4 };   // ATOM_DAC1_* / ATOM_DAC2_*
// DAC1EncoderControl (DAC A) or DAC2EncoderControl (DAC B): action, pixel clock / 10 and the standard.
[[nodiscard]] AtomError dac_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, AtomDac dac, bool enable,
                                            uint32_t pixel_clock_khz, AtomDacStandard standard, AtomRun* run = nullptr);
// DAC_LoadDetection: probes `device` (ATOM_DEVICE_CRT1/CRT2/CV/TV1_SUPPORT) on the DAC; crev 3+ adds DAC_LOAD_MISC_YPrPb for CV and TV1.
// BadArgument for any other device. The result is in BIOS_SCRATCH_0: read it with load_detection_result().
[[nodiscard]] AtomError dac_load_detection(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, AtomDac dac, uint32_t device,
                                           AtomRun* run = nullptr);
struct AtomLoadResult {
  bool connected = false;
  bool composite = false, svideo = false;   // TV1
};
// BIOS_SCRATCH_0 after a load detection (DAC_LoadDetection or ExternalEncoderControl DACLOAD_DETECTION): CRT1/CRT2 mask, CV (both
// positions), TV1 composite and S-video (both positions).
AtomLoadResult load_detection_result(IAmdAtomHost& host, uint32_t scratch_base, uint32_t device);
[[nodiscard]] AtomError dvo_output_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool enable, AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Connection bits (12.10)

// Updates BIOS_SCRATCH_0 (connected), BIOS_SCRATCH_3 (active) and clears the device's BIOS_SCRATCH_6 ACC_REQ bit, writing each register only
// when it changes. `device_index` is ATOM_DEVICE_*_INDEX 0-11; false for any other.
[[nodiscard]] bool set_device_scratch(IAmdAtomHost& host, uint32_t scratch_base, uint8_t device_index, bool connected, bool active);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Enable and disable sequences of a DIG output (12.10)

// What the sequences do outside the command tables: the chip unit's DP link training (AmdAtomDpLink), the backlight level, the DP sink's
// power state.
class IAtomDigOutputHooks {
 public:
  virtual AtomError train_dp_link() = 0;
  virtual void restore_backlight() = 0;
  virtual void backlight_off() = 0;
  virtual AtomError dp_sink_power_down() = 0;   // DPCD SET_POWER = D3

 protected:
  IAtomDigOutputHooks() = default;
  ~IAtomDigOutputHooks() = default;
};

struct AtomDigOutput {
  AtomDigEncoderArgs encoder;       // action is set by the sequence
  AtomTransmitterArgs transmitter;  // action is set by the sequence
  bool dp = false, edp = false, lcd = false;
  bool external = false;            // an external encoder (DP bridge) sits behind the PHY
  AtomExternalEncoderArgs external_encoder;
};
// Enable: encoder SETUP; SETUP_PANEL_MODE (DP); external SETUP; eDP panel power on; transmitter ENABLE; DP: training, then VIDEO_ON; LCD:
// backlight restored; external ENABLE. Stops at the first failure and returns it.
[[nodiscard]] AtomError enable_dig_output(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigOutput& output,
                                          IAtomDigOutputHooks& hooks, IAtomHpdSense& hpd, driver::ITimeSource& time);
// Disable: DP VIDEO_OFF; external DISABLE; LCD backlight off; DP sink D3; transmitter DISABLE; eDP panel power off. Every step runs; the
// first failure is returned.
[[nodiscard]] AtomError disable_dig_output(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigOutput& output,
                                           IAtomDigOutputHooks& hooks);
// At driver load: transmitter INIT for every UNIPHY, ENCODER_INIT for every external encoder.
[[nodiscard]] AtomError init_transmitter(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter,
                                         AtomRun* run = nullptr);
[[nodiscard]] AtomError init_external_encoder(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomExternalEncoderArgs& external,
                                              AtomRun* run = nullptr);

}  // namespace hardware::amd_atom
