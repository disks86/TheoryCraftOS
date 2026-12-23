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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

// The largest structure here is DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6 (16 bytes) inside its 32-byte PS allocation; every other
// _PS_ALLOCATION of these tables is 16 bytes or less, and extra zeroed dwords are harmless (8.7).
using Params = AtomParams<32>;

static_assert(legacy::ATOM_ENCODER_MODE_DP == 0 && legacy::ATOM_ENCODER_MODE_LVDS == 1 && legacy::ATOM_ENCODER_MODE_DVI == 2 &&
              legacy::ATOM_ENCODER_MODE_HDMI == 3 && legacy::ATOM_ENCODER_MODE_SDVO == 4 && legacy::ATOM_ENCODER_MODE_DP_MST == 5);
static_assert(legacy::ATOM_TRANSMITTER_DIGMODE_V5_DP == legacy::ATOM_ENCODER_MODE_DP &&
              legacy::ATOM_TRANSMITTER_DIGMODE_V5_DP_MST == legacy::ATOM_ENCODER_MODE_DP_MST);

AtomError table_of(const AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  *table = image.command_table(index);
  return table->error;
}

AtomError execute(AmdAtomInterpreter& interpreter, uint32_t index, Params& ps, AtomRun* out) {
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(index, ps.view());
  if (out) *out = result;
  return result.error;
}

// A bit field of a config byte (generated at offset 0 of its own structure) placed where the config byte sits in the parameters.
constexpr AtomBits at(AtomField config, AtomBits bits) { return AtomBits{config.offset + bits.offset, bits.shift, bits.bits}; }

bool is_dp_mode(uint8_t mode) { return mode == legacy::ATOM_ENCODER_MODE_DP || mode == legacy::ATOM_ENCODER_MODE_DP_MST; }

// A clock in kHz as a u16 field in 10 kHz units.
bool clock_u16(uint32_t khz, uint32_t* out) {
  if (khz / 10 > 0xFFFF) [[unlikely]] return false;
  *out = khz / 10;
  return true;
}

// The 2.70 Gb/s config bit of the tables that know only 1.62 and 2.70 Gb/s (DIG encoder crev 1-3, external encoder 2.1/2.2).
bool rate_bit_270(uint8_t mode, uint32_t rate_khz, uint32_t* bit) {
  *bit = 0;
  if (!is_dp_mode(mode)) return true;
  if (rate_khz == 270000) {
    *bit = 1;
    return true;
  }
  return rate_khz == 162000;
}

// The two-bit rate codes: DIG encoder crev 4 (1.62/2.70/5.40/3.24) and external encoder 2.3 (no 3.24).
bool rate_code_v4(uint32_t rate_khz, bool allow_324, uint32_t* code) {
  switch (rate_khz) {
    case 162000: *code = legacy::ATOM_ENCODER_CONFIG_V4_DPLINKRATE_1_62GHZ; return true;
    case 270000: *code = legacy::ATOM_ENCODER_CONFIG_V4_DPLINKRATE_2_70GHZ; return true;
    case 540000: *code = legacy::ATOM_ENCODER_CONFIG_V4_DPLINKRATE_5_40GHZ; return true;
    case 324000:
      *code = legacy::ATOM_ENCODER_CONFIG_V4_DPLINKRATE_3_24GHZ;
      return allow_324;
    default: return false;
  }
}

// The HPD field of DIG encoder crev 4 and transmitter crev 5/6: HPD pin + 1, 0 = none.
bool hpd_plus_one(uint8_t pin, uint32_t* out) {
  if (pin == kNoHpd) {
    *out = 0;
    return true;
  }
  if (pin > 5) [[unlikely]] return false;
  *out = pin + 1u;
  return true;
}

// --- DIG encoder -------------------------------------------------------------------------------------------------------------------------

AtomError dig_encoder_v1(const AtomDigEncoderArgs& a, Params& ps) {
  namespace p = legacy::DIG_ENCODER_CONTROL_PARAMETERS;
  uint32_t clock = 0, rate = 0;
  if (!clock_u16(a.pixel_clock_khz, &clock) || !rate_bit_270(a.encoder_mode, a.dp_link_rate_khz, &rate)) [[unlikely]] {
    return AtomError::BadArgument;
  }
  uint32_t config = 0;
  switch (a.phy.phy) {
    case AtomPhy::Uniphy0: config = legacy::ATOM_ENCODER_CONFIG_V2_TRANSMITTER1; break;
    case AtomPhy::Uniphy1:
    case AtomPhy::Lvtma: config = legacy::ATOM_ENCODER_CONFIG_V2_TRANSMITTER2; break;
    case AtomPhy::Uniphy2: config = legacy::ATOM_ENCODER_CONFIG_V2_TRANSMITTER3; break;
    case AtomPhy::Uniphy3: return AtomError::BadArgument;
  }
  config |= a.phy.link_b ? legacy::ATOM_ENCODER_CONFIG_V2_LINKB : legacy::ATOM_ENCODER_CONFIG_V2_LINKA;
  // Section 16: the rate bit goes in after the transmitter select, so that it reaches the table.
  config |= rate ? legacy::ATOM_ENCODER_CONFIG_V2_DPLINKRATE_2_70GHZ : 0;
  ps.set(p::usPixelClock, clock);
  ps.set(p::ucConfig, config);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucEncoderMode, a.action == legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE ? a.panel_mode : a.encoder_mode);
  ps.set(p::ucLaneNum, a.lanes);
  return AtomError::None;
}

AtomError dig_encoder_v3(const AtomDigEncoderArgs& a, Params& ps) {
  namespace p = legacy::DIG_ENCODER_CONTROL_PARAMETERS_V3;
  namespace c = legacy::ATOM_DIG_ENCODER_CONFIG_V3;
  uint32_t clock = 0, rate = 0;
  uint8_t bpc = 0;
  if (!clock_u16(a.pixel_clock_khz, &clock) || !rate_bit_270(a.encoder_mode, a.dp_link_rate_khz, &rate) || !bpc_code(a.bpc, &bpc) ||
      a.dig > 7) [[unlikely]] {
    return AtomError::BadArgument;
  }
  ps.set(p::usPixelClock, clock);
  ps.set(at(p::acConfig, c::ucDPLinkRate), rate);
  ps.set(at(p::acConfig, c::ucDigSel), a.dig);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucEncoderMode, a.action == legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE ? a.panel_mode : a.encoder_mode);
  ps.set(p::ucLaneNum, a.lanes);
  ps.set(p::ucBitPerColor, bpc);
  return AtomError::None;
}

AtomError dig_encoder_v4(const AtomDigEncoderArgs& a, Params& ps) {
  namespace p = legacy::DIG_ENCODER_CONTROL_PARAMETERS_V4;
  namespace c = legacy::ATOM_DIG_ENCODER_CONFIG_V4;
  uint32_t clock = 0, rate = 0, hpd = 0;
  uint8_t bpc = 0;
  if (!clock_u16(a.pixel_clock_khz, &clock) || !bpc_code(a.bpc, &bpc) || !hpd_plus_one(a.hpd_pin, &hpd) || a.dig > 7) [[unlikely]] {
    return AtomError::BadArgument;
  }
  if (is_dp_mode(a.encoder_mode) && !rate_code_v4(a.dp_link_rate_khz, true, &rate)) [[unlikely]] return AtomError::BadArgument;
  ps.set(p::usPixelClock, clock);
  ps.set(at(p::acConfig, c::ucDPLinkRate), rate);
  ps.set(at(p::acConfig, c::ucDigSel), a.dig);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucEncoderMode, a.action == legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE ? a.panel_mode : a.encoder_mode);
  ps.set(p::ucLaneNum, a.lanes);
  ps.set(p::ucBitPerColor, bpc);
  ps.set(p::ucHPD_ID, hpd);
  return AtomError::None;
}

AtomError dig_encoder_v5(const AtomDigEncoderArgs& a, Params& ps) {
  if (a.action == legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE) {
    namespace p = legacy::DP_PANEL_MODE_SETUP_PARAMETERS_V5;
    ps.set(p::ucDigId, a.dig);
    ps.set(p::ucAction, a.action);
    ps.set(p::ucPanelMode, a.panel_mode);
    return AtomError::None;
  }
  if (a.action == legacy::ATOM_ENCODER_CMD_STREAM_SETUP) {
    namespace p = legacy::ENCODER_STREAM_SETUP_PARAMETERS_V5;
    uint8_t bpc = 0;
    if (!bpc_code(a.bpc, &bpc)) [[unlikely]] return AtomError::BadArgument;
    const uint64_t khz = a.encoder_mode == legacy::ATOM_ENCODER_MODE_HDMI ? hdmi_deep_colour_khz(a.pixel_clock_khz, a.bpc) : a.pixel_clock_khz;
    uint32_t rate = 0;
    if (is_dp_mode(a.encoder_mode)) {
      if (a.dp_link_rate_khz % 27000 != 0 || a.dp_link_rate_khz / 27000 > 0xFF || a.dp_link_rate_khz == 0) [[unlikely]] {
        return AtomError::BadArgument;
      }
      rate = a.dp_link_rate_khz / 27000;
    }
    ps.set(p::ucDigId, a.dig);
    ps.set(p::ucAction, a.action);
    ps.set(p::ucDigMode, a.encoder_mode);
    ps.set(p::ucLaneNum, a.lanes);
    ps.set(p::ulPixelClock, static_cast<uint32_t>(khz / 10));
    ps.set(p::ucBitPerColor, bpc);
    ps.set(p::ucLinkRateIn270Mhz, rate);
    return AtomError::None;
  }
  // LINK_SETUP's fields (symbol clock, HPD and front-end select) are not described by the document.
  if (a.action == legacy::ATOM_ENCODER_CMD_LINK_SETUP) [[unlikely]] return AtomError::BadArgument;
  namespace p = legacy::ENCODER_GENERIC_CMD_PARAMETERS_V5;
  ps.set(p::ucDigId, a.dig);
  ps.set(p::ucAction, a.action);
  return AtomError::None;
}

// --- transmitter -------------------------------------------------------------------------------------------------------------------------

// The clock of crev 1-5 in 10 kHz units: DP the link rate, dual link half the pixel clock, otherwise the pixel clock.
uint64_t transmitter_khz(const AtomTransmitterArgs& a) {
  if (is_dp_mode(a.encoder_mode)) return a.dp_link_rate_khz;
  return a.dual_link ? a.pixel_clock_khz / 2 : a.pixel_clock_khz;
}

// UNIPHY 0/1/2 as the two-bit transmitter select of crev 2-4; LVTMA has its own table (0); UNIPHY3 does not fit.
bool transmitter_select(AtomPhy phy, uint32_t* out) {
  switch (phy) {
    case AtomPhy::Uniphy0:
    case AtomPhy::Lvtma: *out = 0; return true;
    case AtomPhy::Uniphy1: *out = 1; return true;
    case AtomPhy::Uniphy2: *out = 2; return true;
    case AtomPhy::Uniphy3: return false;
  }
  return false;
}

// The first u16 of crev 1-4: the connector id for INIT, the lane select and lane set for SETUP_VSEMPH, the clock otherwise.
AtomError transmitter_word(const AtomTransmitterArgs& a, Params& ps, AtomField word, AtomField lane_sel, AtomField lane_set) {
  if (a.action == legacy::ATOM_TRANSMITTER_ACTION_INIT) {
    ps.set(word, a.connector_id);
    return AtomError::None;
  }
  if (a.action == legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH) {
    ps.set(lane_sel, a.lane_select);
    ps.set(lane_set, a.lane_set);
    return AtomError::None;
  }
  const uint64_t khz = transmitter_khz(a);
  if (khz / 10 > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
  ps.set(word, static_cast<uint32_t>(khz / 10));
  return AtomError::None;
}

uint8_t transmitter_lanes(const AtomTransmitterArgs& a) { return link_lane_count(a.encoder_mode, a.dual_link, a.dp_lanes); }

AtomError transmitter_v1(const AtomTransmitterArgs& a, Params& ps) {
  namespace p = legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS;
  if (a.dig > 1) [[unlikely]] return AtomError::BadArgument;
  if (const AtomError e = transmitter_word(a, ps, p::usPixelClock, legacy::ATOM_DP_VS_MODE::ucLaneSel, legacy::ATOM_DP_VS_MODE::ucLaneSet);
      e != AtomError::None) [[unlikely]] {
    return e;
  }
  uint32_t config = legacy::ATOM_TRANSMITTER_CONFIG_CLKSRC_PPLL;
  config |= a.dig ? legacy::ATOM_TRANSMITTER_CONFIG_DIG2_ENCODER : legacy::ATOM_TRANSMITTER_CONFIG_DIG1_ENCODER;
  config |= a.phy.link_b ? legacy::ATOM_TRANSMITTER_CONFIG_LINKB : legacy::ATOM_TRANSMITTER_CONFIG_LINKA;
  config |= (is_dp_mode(a.encoder_mode) || a.coherent) ? legacy::ATOM_TRANSMITTER_CONFIG_COHERENT : 0;
  config |= a.dual_link ? legacy::ATOM_TRANSMITTER_CONFIG_8LANE_LINK : 0;
  ps.set(p::ucConfig, config);
  ps.set(p::ucAction, a.action);
  return AtomError::None;
}

AtomError transmitter_v2(const AtomTransmitterArgs& a, Params& ps) {
  namespace p = legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS_V2;
  namespace c = legacy::ATOM_DIG_TRANSMITTER_CONFIG_V2;
  uint32_t select = 0;
  if (a.dig > 1 || !transmitter_select(a.phy.phy, &select)) [[unlikely]] return AtomError::BadArgument;
  if (const AtomError e = transmitter_word(a, ps, p::usPixelClock, legacy::ATOM_DP_VS_MODE::ucLaneSel, legacy::ATOM_DP_VS_MODE::ucLaneSet);
      e != AtomError::None) [[unlikely]] {
    return e;
  }
  const bool dp = is_dp_mode(a.encoder_mode);
  ps.set(at(p::acConfig, c::fDualLinkConnector), a.dual_link ? 1 : 0);
  ps.set(at(p::acConfig, c::fCoherentMode), (dp || a.coherent) ? 1 : 0);
  ps.set(at(p::acConfig, c::ucLinkSel), a.phy.link_b ? 1 : 0);
  ps.set(at(p::acConfig, c::ucEncoderSel), a.dig);
  ps.set(at(p::acConfig, c::fDPConnector), dp ? 1 : 0);
  ps.set(at(p::acConfig, c::ucTransmitterSel), select);
  ps.set(p::ucAction, a.action);
  return AtomError::None;
}

// crev 3 and 4 share the layout; they differ in the DP reference clock.
AtomError transmitter_v3_v4(const AtomTransmitterArgs& a, Params& ps, bool v4) {
  namespace p = legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS_V3;
  namespace c = legacy::ATOM_DIG_TRANSMITTER_CONFIG_V3;
  static_assert(p::ucLaneNum.offset == legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS_V4::ucLaneNum.offset);
  static_assert(c::ucRefClkSource.shift == legacy::ATOM_DIG_TRANSMITTER_CONFIG_V4::ucRefClkSource.shift);
  uint32_t select = 0;
  if (!transmitter_select(a.phy.phy, &select) || a.pll > 3) [[unlikely]] return AtomError::BadArgument;
  if (const AtomError e = transmitter_word(a, ps, p::usPixelClock, legacy::ATOM_DP_VS_MODE::ucLaneSel, legacy::ATOM_DP_VS_MODE::ucLaneSet);
      e != AtomError::None) [[unlikely]] {
    return e;
  }
  const bool dp = is_dp_mode(a.encoder_mode);
  uint32_t ref = a.pll;
  if (dp && !v4 && a.dp_external_clock) ref = 2;   // crev 3: 2 = the external source
  if (dp && v4) ref = a.dp_external_clock ? 3u : 2u;   // crev 4: EXTCLK, else DCPLL
  ps.set(at(p::acConfig, c::fDualLinkConnector), a.dual_link ? 1 : 0);
  ps.set(at(p::acConfig, c::fCoherentMode), (dp || a.coherent) ? 1 : 0);
  ps.set(at(p::acConfig, c::ucLinkSel), a.phy.link_b ? 1 : 0);
  ps.set(at(p::acConfig, c::ucEncoderSel), a.dig & 1u);
  ps.set(at(p::acConfig, c::ucRefClkSource), ref);
  ps.set(at(p::acConfig, c::ucTransmitterSel), select);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucLaneNum, transmitter_lanes(a));
  return AtomError::None;
}

// The PHY clock source of crev 5/6: the external clock for DP when the board has one, otherwise the CRTC's PLL.
bool phy_clock_source(const AtomTransmitterArgs& a, uint32_t* out) {
  if (is_dp_mode(a.encoder_mode) && a.dp_external_clock) {
    *out = 3;
    return true;
  }
  if (a.pll > 3) [[unlikely]] return false;
  *out = a.pll;
  return true;
}

// The DIG mode of crev 5/6 from the encoder mode: DP, LVDS (crev 5 only), DVI, HDMI, SDVO (crev 5 only), DP MST.
bool dig_mode(uint8_t encoder_mode, bool v6, uint32_t* out) {
  switch (encoder_mode) {
    case legacy::ATOM_ENCODER_MODE_DP:
    case legacy::ATOM_ENCODER_MODE_DVI:
    case legacy::ATOM_ENCODER_MODE_HDMI:
    case legacy::ATOM_ENCODER_MODE_DP_MST: *out = encoder_mode; return true;
    case legacy::ATOM_ENCODER_MODE_LVDS:
    case legacy::ATOM_ENCODER_MODE_SDVO:
      *out = encoder_mode;
      return !v6;
    default: return false;
  }
}

AtomError transmitter_v5(const AtomTransmitterArgs& a, Params& ps) {
  namespace p = legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5;
  namespace c = legacy::ATOM_DIG_TRANSMITTER_CONFIG_V5;
  uint8_t phy = 0;
  uint32_t source = 0, hpd = 0, mode = 0;
  const uint64_t khz = transmitter_khz(a);
  if (!phy_id(a.phy, &phy) || !phy_clock_source(a, &source) || !hpd_plus_one(a.hpd_pin, &hpd) || a.dig > 7 || khz / 10 > 0xFFFF) [[unlikely]] {
    return AtomError::BadArgument;
  }
  if (!dig_mode(a.encoder_mode, false, &mode)) [[unlikely]] return AtomError::BadArgument;
  ps.set(p::usSymClock, static_cast<uint32_t>(khz / 10));
  ps.set(p::ucPhyId, phy);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucLaneNum, transmitter_lanes(a));
  ps.set(p::ucConnObjId, a.connector_id);
  ps.set(p::ucDigMode, mode);
  ps.set(at(p::ucConfig, c::ucCoherentMode),
         (is_dp_mode(a.encoder_mode) || a.coherent) ? 1 : 0);
  ps.set(at(p::ucConfig, c::ucPhyClkSrcId), source);
  ps.set(at(p::ucConfig, c::ucHPDSel), hpd);
  ps.set(p::ucDigEncoderSel, 1u << a.dig);
  ps.set(p::ucDPLaneSet, a.action == legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH ? a.lane_set : 0);
  return AtomError::None;
}

AtomError transmitter_v6(const AtomTransmitterArgs& a, Params& ps) {
  namespace p = legacy::DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6;
  uint8_t phy = 0;
  uint32_t hpd = 0, mode = 0;
  if (!phy_id(a.phy, &phy) || !hpd_plus_one(a.hpd_pin, &hpd) || a.dig > 7) [[unlikely]] return AtomError::BadArgument;
  const bool vsemph = a.action == legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
  if (!vsemph && !dig_mode(a.encoder_mode, true, &mode)) [[unlikely]] return AtomError::BadArgument;
  ps.set(p::ucPhyId, phy);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucDigMode, vsemph ? a.lane_set : mode);
  ps.set(p::ucLaneNum, transmitter_lanes(a));
  ps.set(p::ulSymClock, static_cast<uint32_t>(transmitter_khz(a) / 10));
  ps.set(p::ucHPDSel, hpd);
  ps.set(p::ucDigEncoderSel, a.dc_convention ? 0 : (1u << a.dig));
  ps.set(p::ucConnObjId, a.connector_id);
  return AtomError::None;
}

// --- scratch -----------------------------------------------------------------------------------------------------------------------------

// The BIOS_SCRATCH_0 bits of a device: the bit set when it is connected, and every bit that reports it.
struct S0Bits {
  uint32_t connected;
  uint32_t mask;
};
constexpr S0Bits kS0[12] = {
    {legacy::ATOM_S0_CRT1_COLOR, legacy::ATOM_S0_CRT1_MASK},   // CRT1
    {legacy::ATOM_S0_LCD1, legacy::ATOM_S0_LCD1},              // LCD1
    {legacy::ATOM_S0_TV1_COMPOSITE, legacy::ATOM_S0_TV1_MASK | legacy::ATOM_S0_TV1_MASK_A},   // TV1
    {legacy::ATOM_S0_DFP1, legacy::ATOM_S0_DFP1},              // DFP1
    {legacy::ATOM_S0_CRT2_COLOR, legacy::ATOM_S0_CRT2_MASK},   // CRT2
    {legacy::ATOM_S0_LCD2, legacy::ATOM_S0_LCD2},              // LCD2
    {legacy::ATOM_S0_DFP6, legacy::ATOM_S0_DFP6},              // DFP6
    {legacy::ATOM_S0_DFP2, legacy::ATOM_S0_DFP2},              // DFP2
    {legacy::ATOM_S0_CV, legacy::ATOM_S0_CV_MASK | legacy::ATOM_S0_CV_MASK_A},   // CV
    {legacy::ATOM_S0_DFP3, legacy::ATOM_S0_DFP3},              // DFP3
    {legacy::ATOM_S0_DFP4, legacy::ATOM_S0_DFP4},              // DFP4
    {legacy::ATOM_S0_DFP5, legacy::ATOM_S0_DFP5},              // DFP5
};
static_assert(legacy::ATOM_S3_DFP5_ACTIVE == 1u << legacy::ATOM_DEVICE_DFP5_INDEX && legacy::ATOM_S3_CV_ACTIVE == 1u << legacy::ATOM_DEVICE_CV_INDEX);
static_assert(legacy::ATOM_S6_ACC_REQ_DFP5 == 0x10000u << legacy::ATOM_DEVICE_DFP5_INDEX &&
              legacy::ATOM_S6_ACC_REQ_CRT1 == 0x10000u << legacy::ATOM_DEVICE_CRT1_INDEX);

void update(IAmdAtomHost& host, uint32_t index, uint32_t clear, uint32_t set) {
  const uint32_t old = host.read_register(index);
  const uint32_t value = (old & ~clear) | set;
  if (value != old) host.write_register(index, value);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------

uint8_t select_encoder_mode(AtomSinkKind kind, bool sink_is_hdmi, bool audio) {
  switch (kind) {
    case AtomSinkKind::DisplayPort:
    case AtomSinkKind::Edp:
    case AtomSinkKind::DpBridge: return legacy::ATOM_ENCODER_MODE_DP;
    case AtomSinkKind::Dvo: return legacy::ATOM_ENCODER_MODE_DVO;
    case AtomSinkKind::Lvds: return legacy::ATOM_ENCODER_MODE_LVDS;
    case AtomSinkKind::Vga:
    case AtomSinkKind::DviAnalog: return legacy::ATOM_ENCODER_MODE_CRT;
    case AtomSinkKind::Tv: return legacy::ATOM_ENCODER_MODE_TV;
    case AtomSinkKind::DviDigital: return (sink_is_hdmi && audio) ? legacy::ATOM_ENCODER_MODE_HDMI : legacy::ATOM_ENCODER_MODE_DVI;
  }
  return legacy::ATOM_ENCODER_MODE_DVI;
}

bool is_dual_link(uint8_t encoder_mode, uint32_t pixel_clock_khz, bool dual_link_connector) {
  return encoder_mode == legacy::ATOM_ENCODER_MODE_DVI && dual_link_connector && pixel_clock_khz > kSingleLinkTmdsMaxKhz;
}

uint8_t link_lane_count(uint8_t encoder_mode, bool dual_link, uint8_t dp_lanes) {
  if (is_dp_mode(encoder_mode)) return dp_lanes;
  return dual_link ? 8 : 4;
}

uint64_t hdmi_deep_colour_khz(uint32_t khz, uint8_t bpc) {
  switch (bpc) {
    case 10: return uint64_t{khz} * 5 / 4;
    case 12: return uint64_t{khz} * 3 / 2;
    case 16: return uint64_t{khz} * 2;
    default: return khz;
  }
}

bool bpc_code(uint8_t bpc, uint8_t* code) {
  switch (bpc) {
    case 0: *code = legacy::PANEL_BPC_UNDEFINE; return true;
    case 6: *code = legacy::PANEL_6BIT_PER_COLOR; return true;
    case 8: *code = legacy::PANEL_8BIT_PER_COLOR; return true;
    case 10: *code = legacy::PANEL_10BIT_PER_COLOR; return true;
    case 12: *code = legacy::PANEL_12BIT_PER_COLOR; return true;
    case 16: *code = legacy::PANEL_16BIT_PER_COLOR; return true;
    default: return false;
  }
}

bool dce6_dig_phy(uint8_t dig, AtomPhyLink* out) {
  if (dig > 6) [[unlikely]] return false;
  constexpr AtomPhy kPhy[4] = {AtomPhy::Uniphy0, AtomPhy::Uniphy1, AtomPhy::Uniphy2, AtomPhy::Uniphy3};
  out->phy = kPhy[dig / 2];
  out->link_b = (dig & 1) != 0;
  return true;
}

bool phy_id(const AtomPhyLink& link, uint8_t* id) {
  switch (link.phy) {
    case AtomPhy::Uniphy0: *id = static_cast<uint8_t>(link.link_b ? legacy::ATOM_PHY_ID_UNIPHYB : legacy::ATOM_PHY_ID_UNIPHYA); return true;
    case AtomPhy::Uniphy1: *id = static_cast<uint8_t>(link.link_b ? legacy::ATOM_PHY_ID_UNIPHYD : legacy::ATOM_PHY_ID_UNIPHYC); return true;
    case AtomPhy::Uniphy2: *id = static_cast<uint8_t>(link.link_b ? legacy::ATOM_PHY_ID_UNIPHYF : legacy::ATOM_PHY_ID_UNIPHYE); return true;
    case AtomPhy::Uniphy3:
      *id = static_cast<uint8_t>(legacy::ATOM_PHY_ID_UNIPHYG);
      return !link.link_b;
    case AtomPhy::Lvtma: return false;
  }
  return false;
}

AtomError dig_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigEncoderArgs& args, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kDIGxEncoderControl, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  AtomError e = AtomError::BadRevision;
  if (table.frev == 1) {
    switch (table.crev) {
      case 1:
      case 2: e = dig_encoder_v1(args, ps); break;
      case 3: e = dig_encoder_v3(args, ps); break;
      case 4: e = dig_encoder_v4(args, ps); break;
      case 5: e = dig_encoder_v5(args, ps); break;
      default: break;
    }
  }
  if (e != AtomError::None) [[unlikely]] return e;
  return execute(interpreter, command::kDIGxEncoderControl, ps, run);
}

AtomError transmitter_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& args, AtomRun* run) {
  const uint32_t index = args.phy.phy == AtomPhy::Lvtma ? command::kLVTMATransmitterControl : command::kUNIPHYTransmitterControl;
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, index, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  AtomError e = AtomError::BadRevision;
  if (table.frev == 1) {
    switch (table.crev) {
      case 1: e = transmitter_v1(args, ps); break;
      case 2: e = transmitter_v2(args, ps); break;
      case 3: e = transmitter_v3_v4(args, ps, false); break;
      case 4: e = transmitter_v3_v4(args, ps, true); break;
      case 5: e = transmitter_v5(args, ps); break;
      case 6: e = transmitter_v6(args, ps); break;
      default: break;
    }
  }
  if (e != AtomError::None) [[unlikely]] return e;
  return execute(interpreter, index, ps, run);
}

AtomError edp_panel_power_on(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter, IAtomHpdSense& hpd,
                             driver::ITimeSource& time, AtomRun* run) {
  AtomTransmitterArgs a = transmitter;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_POWER_ON;
  a.lane_select = 0;
  a.lane_set = 0;
  if (const AtomError e = transmitter_control(interpreter, image, a, run); e != AtomError::None) [[unlikely]] return e;
  for (uint32_t ms = 0; ms < kEdpPowerPollMs; ++ms) {
    if (hpd.hpd_asserted()) return AtomError::None;
    time.delay_us(1000);
  }
  return hpd.hpd_asserted() ? AtomError::None : AtomError::Timeout;
}

AtomError edp_panel_power_off(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter, AtomRun* run) {
  AtomTransmitterArgs a = transmitter;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_POWER_OFF;
  a.lane_select = 0;
  a.lane_set = 0;
  return transmitter_control(interpreter, image, a, run);
}

AtomError set_backlight_level(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, const AmdAtomImage& image, uint32_t scratch_base,
                              const AtomTransmitterArgs& transmitter, uint8_t level) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  store_backlight_level(host, scratch_base, level);
  AtomTransmitterArgs a = transmitter;
  a.lane_select = 0;
  a.lane_set = 0;
  if (level == 0) {
    a.action = legacy::ATOM_TRANSMITTER_ACTION_LCD_BLOFF;
    return transmitter_control(interpreter, image, a);
  }
  a.action = legacy::ATOM_TRANSMITTER_ACTION_BL_BRIGHTNESS_CONTROL;
  if (const AtomError e = transmitter_control(interpreter, image, a); e != AtomError::None) [[unlikely]] return e;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_LCD_BLON;
  return transmitter_control(interpreter, image, a);
}

AtomError external_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomExternalEncoderArgs& a, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kExternalEncoderControl, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  if (table.frev == 1) return execute(interpreter, command::kExternalEncoderControl, ps, run);   // no parameters
  if (table.frev != 2 || table.crev < 1 || table.crev > 3) [[unlikely]] return AtomError::BadRevision;
  uint32_t clock = 0;
  if (!clock_u16(a.pixel_clock_khz, &clock)) [[unlikely]] return AtomError::BadArgument;
  if (table.crev <= 2) {
    namespace p = legacy::DIG_ENCODER_CONTROL_PARAMETERS;
    uint32_t rate = 0;
    if (!rate_bit_270(a.encoder_mode, a.dp_link_rate_khz, &rate)) [[unlikely]] return AtomError::BadArgument;
    ps.set(p::usPixelClock, clock);
    ps.set(p::ucConfig, rate ? legacy::ATOM_ENCODER_CONFIG_DPLINKRATE_2_70GHZ : 0);
    ps.set(p::ucAction, a.action);
    ps.set(p::ucEncoderMode, a.encoder_mode);
    ps.set(p::ucLaneNum, a.lanes);
    return execute(interpreter, command::kExternalEncoderControl, ps, run);
  }
  namespace p = legacy::EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3;
  uint8_t bpc = 0;
  uint32_t rate = 0;
  if (!bpc_code(a.bpc, &bpc) || a.encoder_enum < 1 || a.encoder_enum > 3) [[unlikely]] return AtomError::BadArgument;
  if (is_dp_mode(a.encoder_mode) && !rate_code_v4(a.dp_link_rate_khz, false, &rate)) [[unlikely]] return AtomError::BadArgument;
  constexpr uint32_t kInstance[3] = {legacy::EXTERNAL_ENCODER_CONFIG_V3_ENCODER1, legacy::EXTERNAL_ENCODER_CONFIG_V3_ENCODER2,
                                     legacy::EXTERNAL_ENCODER_CONFIG_V3_ENCODER3};
  static_assert(legacy::EXTERNAL_ENCODER_CONFIG_V3_DPLINKRATE_5_40GHZ == legacy::ATOM_ENCODER_CONFIG_V4_DPLINKRATE_5_40GHZ);
  ps.set(p::usPixelClock, a.action == legacy::EXTERNAL_ENCODER_ACTION_V3_ENCODER_INIT ? a.connector_id : clock);
  ps.set(p::ucConfig, rate | kInstance[a.encoder_enum - 1]);
  ps.set(p::ucAction, a.action);
  ps.set(p::ucEncoderMode, a.encoder_mode);
  ps.set(p::ucLaneNum, a.lanes);
  ps.set(p::ucBitPerColor, bpc);
  return execute(interpreter, command::kExternalEncoderControl, ps, run);
}

uint8_t asic_dig_encoder_id(uint8_t dig) {
  constexpr uint8_t kIds[7] = {legacy::ASIC_INT_DIG1_ENCODER_ID, legacy::ASIC_INT_DIG2_ENCODER_ID, legacy::ASIC_INT_DIG3_ENCODER_ID,
                               legacy::ASIC_INT_DIG4_ENCODER_ID, legacy::ASIC_INT_DIG5_ENCODER_ID, legacy::ASIC_INT_DIG6_ENCODER_ID,
                               legacy::ASIC_INT_DIG7_ENCODER_ID};
  return dig < 7 ? kIds[dig] : 0xFF;
}

AtomError select_crtc_source(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomCrtcSourceArgs& a, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kSelectCRTC_Source, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || table.crev < 1 || table.crev > 3) [[unlikely]] return AtomError::BadRevision;
  Params ps;
  if (table.crev == 1) {
    namespace p = legacy::SELECT_CRTC_SOURCE_PARAMETERS;
    if (a.device_index > legacy::ATOM_DEVICE_RESERVEDF_INDEX) [[unlikely]] return AtomError::BadArgument;
    ps.set(p::ucCRTC, a.crtc);
    ps.set(p::ucDevice, a.device_index);
    return execute(interpreter, command::kSelectCRTC_Source, ps, run);
  }
  namespace p = legacy::SELECT_CRTC_SOURCE_PARAMETERS_V3;
  static_assert(p::ucEncoderID.offset == legacy::SELECT_CRTC_SOURCE_PARAMETERS_V2::ucEncoderID.offset &&
                p::ucEncodeMode.offset == legacy::SELECT_CRTC_SOURCE_PARAMETERS_V2::ucEncodeMode.offset);
  ps.set(p::ucCRTC, a.crtc);
  ps.set(p::ucEncoderID, a.encoder_id);
  ps.set(p::ucEncodeMode, a.encoder_mode);
  if (table.crev == 3) {
    uint8_t bpc = 0;
    if (!bpc_code(a.bpc, &bpc)) [[unlikely]] return AtomError::BadArgument;
    ps.set(p::ucDstBpc, bpc);
  }
  return execute(interpreter, command::kSelectCRTC_Source, ps, run);
}

AtomError dac_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, AtomDac dac, bool enable, uint32_t pixel_clock_khz,
                              AtomDacStandard standard, AtomRun* run) {
  const uint32_t index = dac == AtomDac::A ? command::kDAC1EncoderControl : command::kDAC2EncoderControl;
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, index, &table); e != AtomError::None) [[unlikely]] return e;
  namespace p = legacy::DAC_ENCODER_CONTROL_PARAMETERS;
  uint32_t clock = 0;
  if (!clock_u16(pixel_clock_khz, &clock)) [[unlikely]] return AtomError::BadArgument;
  Params ps;
  ps.set(p::usPixelClock, clock);
  ps.set(p::ucDacStandard, static_cast<uint8_t>(standard));
  ps.set(p::ucAction, enable ? legacy::ATOM_ENABLE : legacy::ATOM_DISABLE);
  return execute(interpreter, index, ps, run);
}

AtomError dac_load_detection(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, AtomDac dac, uint32_t device, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kDAC_LoadDetection, &table); e != AtomError::None) [[unlikely]] return e;
  const bool tv_like = device == legacy::ATOM_DEVICE_CV_SUPPORT || device == legacy::ATOM_DEVICE_TV1_SUPPORT;
  if (device != legacy::ATOM_DEVICE_CRT1_SUPPORT && device != legacy::ATOM_DEVICE_CRT2_SUPPORT && !tv_like) [[unlikely]] {
    return AtomError::BadArgument;
  }
  namespace p = legacy::DAC_LOAD_DETECTION_PARAMETERS;
  Params ps;
  ps.set(p::usDeviceID, device);
  ps.set(p::ucDacType, dac == AtomDac::A ? legacy::ATOM_DAC_A : legacy::ATOM_DAC_B);
  ps.set(p::ucMisc, (tv_like && table.crev >= 3) ? legacy::DAC_LOAD_MISC_YPrPb : 0);
  return execute(interpreter, command::kDAC_LoadDetection, ps, run);
}

AtomLoadResult load_detection_result(IAmdAtomHost& host, uint32_t scratch_base, uint32_t device) {
  const uint32_t s0 = host.read_register(scratch_base);
  AtomLoadResult r;
  switch (device) {
    case legacy::ATOM_DEVICE_CRT1_SUPPORT: r.connected = (s0 & legacy::ATOM_S0_CRT1_MASK) != 0; break;
    case legacy::ATOM_DEVICE_CRT2_SUPPORT: r.connected = (s0 & legacy::ATOM_S0_CRT2_MASK) != 0; break;
    case legacy::ATOM_DEVICE_CV_SUPPORT: r.connected = (s0 & (legacy::ATOM_S0_CV_MASK | legacy::ATOM_S0_CV_MASK_A)) != 0; break;
    case legacy::ATOM_DEVICE_TV1_SUPPORT:
      r.composite = (s0 & (legacy::ATOM_S0_TV1_COMPOSITE | legacy::ATOM_S0_TV1_COMPOSITE_A)) != 0;
      r.svideo = (s0 & (legacy::ATOM_S0_TV1_SVIDEO | legacy::ATOM_S0_TV1_SVIDEO_A)) != 0;
      r.connected = r.composite || r.svideo;
      break;
    default: break;
  }
  return r;
}

AtomError dvo_output_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool enable, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = table_of(interpreter, image, command::kDVOOutputControl, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  ps.set(legacy::DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS::ucAction, enable ? legacy::ATOM_ENABLE : legacy::ATOM_DISABLE);
  return execute(interpreter, command::kDVOOutputControl, ps, run);
}

bool set_device_scratch(IAmdAtomHost& host, uint32_t scratch_base, uint8_t device_index, bool connected, bool active) {
  if (device_index >= 12) [[unlikely]] return false;
  const S0Bits s0 = kS0[device_index];
  update(host, scratch_base + 0, s0.mask, connected ? s0.connected : 0);
  const uint32_t s3 = 1u << device_index;
  update(host, scratch_base + 3, s3, active ? s3 : 0);
  update(host, scratch_base + 6, 0x10000u << device_index, 0);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AtomError init_transmitter(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomTransmitterArgs& transmitter, AtomRun* run) {
  AtomTransmitterArgs a = transmitter;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_INIT;
  return transmitter_control(interpreter, image, a, run);
}

AtomError init_external_encoder(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomExternalEncoderArgs& external, AtomRun* run) {
  AtomExternalEncoderArgs a = external;
  a.action = legacy::EXTERNAL_ENCODER_ACTION_V3_ENCODER_INIT;
  return external_encoder_control(interpreter, image, a, run);
}

AtomError enable_dig_output(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigOutput& out, IAtomDigOutputHooks& hooks,
                            IAtomHpdSense& hpd, driver::ITimeSource& time) {
  AtomDigEncoderArgs enc = out.encoder;
  enc.action = legacy::ATOM_ENCODER_CMD_SETUP;
  if (const AtomError e = dig_encoder_control(interpreter, image, enc); e != AtomError::None) [[unlikely]] return e;
  if (out.dp || out.external) {
    enc.action = legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE;
    if (const AtomError e = dig_encoder_control(interpreter, image, enc); e != AtomError::None) [[unlikely]] return e;
  }
  if (out.external) {
    AtomExternalEncoderArgs ext = out.external_encoder;
    ext.action = legacy::EXTERNAL_ENCODER_ACTION_V3_ENCODER_SETUP;
    if (const AtomError e = external_encoder_control(interpreter, image, ext); e != AtomError::None) [[unlikely]] return e;
  }
  if (out.edp) {
    if (const AtomError e = edp_panel_power_on(interpreter, image, out.transmitter, hpd, time); e != AtomError::None) [[unlikely]] return e;
  }
  AtomTransmitterArgs tx = out.transmitter;
  tx.action = legacy::ATOM_TRANSMITTER_ACTION_ENABLE;
  if (const AtomError e = transmitter_control(interpreter, image, tx); e != AtomError::None) [[unlikely]] return e;
  if (out.dp) {
    if (const AtomError e = hooks.train_dp_link(); e != AtomError::None) [[unlikely]] return e;
    enc.action = legacy::ATOM_ENCODER_CMD_DP_VIDEO_ON;
    if (const AtomError e = dig_encoder_control(interpreter, image, enc); e != AtomError::None) [[unlikely]] return e;
  }
  if (out.lcd) hooks.restore_backlight();
  if (out.external) {
    AtomExternalEncoderArgs ext = out.external_encoder;
    ext.action = legacy::ATOM_ENABLE;
    if (const AtomError e = external_encoder_control(interpreter, image, ext); e != AtomError::None) [[unlikely]] return e;
  }
  return AtomError::None;
}

AtomError disable_dig_output(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigOutput& out, IAtomDigOutputHooks& hooks) {
  AtomError first = AtomError::None;
  const auto keep = [&first](AtomError e) {
    if (first == AtomError::None) first = e;
  };
  if (out.dp) {
    AtomDigEncoderArgs enc = out.encoder;
    enc.action = legacy::ATOM_ENCODER_CMD_DP_VIDEO_OFF;
    keep(dig_encoder_control(interpreter, image, enc));
  }
  if (out.external) {
    AtomExternalEncoderArgs ext = out.external_encoder;
    ext.action = legacy::ATOM_DISABLE;
    keep(external_encoder_control(interpreter, image, ext));
  }
  if (out.lcd) hooks.backlight_off();
  if (out.dp) keep(hooks.dp_sink_power_down());
  AtomTransmitterArgs tx = out.transmitter;
  tx.action = legacy::ATOM_TRANSMITTER_ACTION_DISABLE;
  keep(transmitter_control(interpreter, image, tx));
  if (out.edp) keep(edp_panel_power_off(interpreter, image, out.transmitter));
  return first;
}

}  // namespace hardware::amd_atom
