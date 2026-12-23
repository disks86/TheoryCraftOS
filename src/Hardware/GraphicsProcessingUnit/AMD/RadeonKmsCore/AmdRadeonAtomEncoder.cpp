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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScaling.hpp"

namespace hardware::amd_radeon {

namespace {
namespace d = atom::def;
namespace ps = atom::ps;
namespace cmd = atom::cmd;

constexpr uint32_t kSingleLinkMaxKhz = 165000;
constexpr uint32_t kEdpPowerPollMs = 300;
constexpr uint32_t kDpcdSetPowerAddress = 0x600;   // DPCD SET_POWER
constexpr uint8_t kDpSetPowerD3 = 0x02;
constexpr uint32_t kAppleVendor = 0x106b;

void keep_first(AtomCall* first, AtomCall result) {
  if (*first == AtomCall::Ok && result != AtomCall::Ok && result != AtomCall::NotApplicable) *first = result;
}

bool is_lcd(uint32_t devices) { return (devices & d::kAtomDeviceLcdSupport) != 0; }
bool is_dfp(uint32_t devices) { return (devices & d::kAtomDeviceDfpSupport) != 0; }
bool is_tv(uint32_t devices) { return (devices & d::kAtomDeviceTvSupport) != 0; }
bool is_cv(uint32_t devices) { return (devices & d::kAtomDeviceCvSupport) != 0; }
bool is_crt(uint32_t devices) { return (devices & d::kAtomDeviceCrtSupport) != 0; }

bool is_dac1(uint8_t id) { return id == d::kEncoderObjectIdInternalDac1 || id == d::kEncoderObjectIdInternalKldscpDac1; }
bool is_dac2(uint8_t id) { return id == d::kEncoderObjectIdInternalDac2 || id == d::kEncoderObjectIdInternalKldscpDac2; }
bool is_tmds1(uint8_t id) { return id == d::kEncoderObjectIdInternalTmds1 || id == d::kEncoderObjectIdInternalKldscpTmds1; }
bool is_avivo_dvo(uint8_t id) { return id == d::kEncoderObjectIdInternalKldscpDvo1; }
bool is_dvo(uint8_t id) {
  return id == d::kEncoderObjectIdInternalDvo1 || id == d::kEncoderObjectIdInternalDdi || id == d::kEncoderObjectIdInternalKldscpDvo1;
}
bool is_pre_dig_digital(uint8_t id) {
  return is_tmds1(id) || id == d::kEncoderObjectIdInternalLvds || id == d::kEncoderObjectIdInternalLvtm1;
}

// The DP link fields of one state: false for a rate or lane count no table can carry.
bool dp_link_valid(const AtomEncoderState& s) {
  const uint32_t r = s.dp_rate_khz, l = s.dp_lanes;
  const bool rate = r == 162000 || r == 270000 || r == 324000 || r == 540000;
  const bool lanes = l == 1 || l == 2 || l == 4;
  return rate && lanes;
}

// The lane count the encoder and transmitter tables take: the DP lanes, 8 for dual-link TMDS, else 4.
uint32_t table_lanes(const AtomEncoderState& s, bool dp) { return dp ? s.dp_lanes : (s.dual_link ? 8 : 4); }

// The transmitter's "pixel clock" in 10 kHz (v1 to v4): the DP link clock, half the pixel clock in dual link, else the pixel clock.
uint32_t transmitter_clock_10khz(const AtomEncoderState& s, bool dp) {
  if (dp) return s.dp_rate_khz / 10;
  return (s.dual_link ? s.pixel_clock_khz / 2 : s.pixel_clock_khz) / 10;
}

// UNIPHY/UNIPHY1/UNIPHY2 → transmitter 0/1/2 of the v2 to v4 configuration.
uint32_t uniphy_number(uint8_t id) {
  switch (id) {
    case d::kEncoderObjectIdInternalUniphy1: return 1;
    case d::kEncoderObjectIdInternalUniphy2: return 2;
    case d::kEncoderObjectIdInternalUniphy3: return 3;
    default: return 0;
  }
}

// The PHY of the v5 and v6 transmitter forms: UNIPHY A/B, UNIPHY1 C/D, UNIPHY2 E/F, UNIPHY3 G.
uint32_t phy_id(uint8_t id, bool link_b) {
  switch (id) {
    case d::kEncoderObjectIdInternalUniphy: return link_b ? d::kAtomPhyIdUniphyb : d::kAtomPhyIdUniphya;
    case d::kEncoderObjectIdInternalUniphy1: return link_b ? d::kAtomPhyIdUniphyd : d::kAtomPhyIdUniphyc;
    case d::kEncoderObjectIdInternalUniphy2: return link_b ? d::kAtomPhyIdUniphyf : d::kAtomPhyIdUniphye;
    default: return d::kAtomPhyIdUniphyg;
  }
}

uint32_t hpd_field(uint8_t hpd) { return hpd == kAtomNoHpd ? 0 : uint32_t{hpd} + 1; }
}  // namespace

// ---- selection and assignment

uint8_t atom_encoder_mode(const AmdRadeonChip& chip, const AtomEncoderModeInput& in) {
  if (in.dp_bridge) return static_cast<uint8_t>(d::kAtomEncoderModeDp);
  if (in.encoder_object_id == d::kEncoderObjectIdInternalDvo1 || in.encoder_object_id == d::kEncoderObjectIdInternalKldscpDvo1)
    return static_cast<uint8_t>(d::kAtomEncoderModeDvo);
  if (in.mst) return static_cast<uint8_t>(d::kAtomEncoderModeDpMst);
  const bool hdmi_auto = in.audio == AudioPolicy::Auto && in.hdmi_sink;
  const bool hdmi_on = in.audio == AudioPolicy::On;
  // DP audio is its own mode on DCE4 only; DCE5 and later carry DP audio in the DP mode.
  const uint8_t dp_mode = static_cast<uint8_t>(
      in.audio != AudioPolicy::Off && in.sink_has_audio && chip.dce4() && !chip.dce5() ? d::kAtomEncoderModeDpAudio : d::kAtomEncoderModeDp);
  switch (in.connector) {
    case AtomConnector::DviI:
    case AtomConnector::HdmiB:
      // The analog half of a DVI-I is a CRT; an HDMI monitor in "auto" still gets HDMI (as the reference does).
      if ((hdmi_on && in.digital) || hdmi_auto) return static_cast<uint8_t>(d::kAtomEncoderModeHdmi);
      return static_cast<uint8_t>(in.digital ? d::kAtomEncoderModeDvi : d::kAtomEncoderModeCrt);
    case AtomConnector::Lvds: return static_cast<uint8_t>(d::kAtomEncoderModeLvds);
    case AtomConnector::DisplayPort:
      if (in.dp_sink_type == d::kConnectorObjectIdDisplayport || in.dp_sink_type == d::kConnectorObjectIdEdp) return dp_mode;
      return static_cast<uint8_t>(hdmi_on || hdmi_auto ? d::kAtomEncoderModeHdmi : d::kAtomEncoderModeDvi);
    case AtomConnector::Edp: return dp_mode;
    case AtomConnector::DviA:
    case AtomConnector::Vga: return static_cast<uint8_t>(d::kAtomEncoderModeCrt);
    case AtomConnector::Composite:
    case AtomConnector::SVideo:
    case AtomConnector::NinePinDin:
    case AtomConnector::Component: return static_cast<uint8_t>(d::kAtomEncoderModeTv);
    case AtomConnector::DviD:
    case AtomConnector::HdmiA: break;
  }
  return static_cast<uint8_t>(hdmi_on || hdmi_auto ? d::kAtomEncoderModeHdmi : d::kAtomEncoderModeDvi);
}

bool atom_dual_link(AtomConnector connector, bool dp_sink, bool hdmi_sink, uint32_t clock_khz) {
  switch (connector) {
    case AtomConnector::DviI:
    case AtomConnector::DviD:
    case AtomConnector::HdmiB: return !hdmi_sink && clock_khz > kSingleLinkMaxKhz;
    case AtomConnector::DisplayPort:
    case AtomConnector::Edp: return !dp_sink && !hdmi_sink && clock_khz > kSingleLinkMaxKhz;
    default: return false;
  }
}

uint8_t atom_bpc_code(uint32_t bpc) {
  switch (bpc) {
    case 0: return static_cast<uint8_t>(d::kPanelBpcUndefine);
    case 6: return static_cast<uint8_t>(d::kPanel6bitPerColor);
    case 10: return static_cast<uint8_t>(d::kPanel10bitPerColor);
    case 12: return static_cast<uint8_t>(d::kPanel12bitPerColor);
    case 16: return static_cast<uint8_t>(d::kPanel16bitPerColor);
    default: return static_cast<uint8_t>(d::kPanel8bitPerColor);
  }
}

bool atom_is_dig_encoder(uint8_t id) {
  return id == d::kEncoderObjectIdInternalUniphy || id == d::kEncoderObjectIdInternalUniphy1 || id == d::kEncoderObjectIdInternalUniphy2 ||
         id == d::kEncoderObjectIdInternalUniphy3 || id == d::kEncoderObjectIdInternalKldscpLvtma;
}

bool atom_pick_dig(const AmdRadeonChip& chip, const AtomDigPick& p, uint8_t* dig) {
  const uint8_t id = p.encoder_object_id;
  const bool uniphy = id == d::kEncoderObjectIdInternalUniphy || id == d::kEncoderObjectIdInternalUniphy1 ||
                      id == d::kEncoderObjectIdInternalUniphy2 || id == d::kEncoderObjectIdInternalUniphy3;
  // The fixed mapping of DCE6, and of DCE4/DCE5 discrete: two DIGs per UNIPHY, by link; UNIPHY3 (DCE6 only) has one.
  const uint32_t fixed = id == d::kEncoderObjectIdInternalUniphy3 ? 6 : uniphy_number(id) * 2 + (p.link_b ? 1 : 0);
  if (chip.dce6()) {
    // A DVO or DAC asked for a DIG gets the first one (the reference's fallback); LVTMA does not exist there.
    *dig = static_cast<uint8_t>(uniphy ? fixed : 0);
    return true;
  }
  if (chip.dce4()) {
    if (chip.dce41() && !chip.dce61()) {
      // Ontario (Palm) follows DCE4 by link, Llano (Sumo) DCE3.2 by CRTC.
      const uint32_t v = chip.family() == Family::Palm ? (p.link_b ? 1u : 0u) : p.crtc;
      if (v >= 2) [[unlikely]] return false;
      *dig = static_cast<uint8_t>(v);
      return true;
    }
    if (id == d::kEncoderObjectIdInternalUniphy3) [[unlikely]] return false;   // no UNIPHY3 before DCE6
    *dig = static_cast<uint8_t>(uniphy ? fixed : 0);
    return true;
  }
  if (!chip.dce3()) [[unlikely]] return false;   // no DIG blocks before DCE3
  // Before DCE4: the Apple iMacs route the internal panel through link B; DCE3.2 any DIG drives any block (the CRTC's); DCE3: LVTMA
  // only on DIG 1, others DIG 0 unless another encoder holds it.
  if (p.apple != AppleBoard::None) {
    *dig = p.link_b ? 1 : 0;
    return true;
  }
  if (chip.dce32()) {
    if (p.crtc >= 2) [[unlikely]] return false;
    *dig = static_cast<uint8_t>(p.crtc);
    return true;
  }
  if (id == d::kEncoderObjectIdInternalKldscpLvtma) {
    *dig = 1;
    return true;
  }
  *dig = (p.others_in_use & 1u) == 0 ? 0 : 1;
  return true;
}

bool AmdRadeonDigBlocks::acquire(const AmdRadeonChip& chip, AtomDigPick pick, uint8_t* dig, bool* was_held) {
  kernel::ScopedMutex guard(lock_);
  pick.others_in_use = held_;
  uint8_t chosen = 0;
  if (!atom_pick_dig(chip, pick, &chosen)) [[unlikely]] return false;
  const uint32_t bit = 1u << chosen;
  *was_held = (held_ & bit) != 0;
  held_ |= bit;
  *dig = chosen;
  return true;
}

void AmdRadeonDigBlocks::release(uint8_t dig) {
  if (dig >= kAtomMaxDig) return;
  kernel::ScopedMutex guard(lock_);
  held_ &= ~(1u << dig);
}

uint32_t AmdRadeonDigBlocks::held() const {
  kernel::ScopedMutex guard(lock_);
  return held_;
}

// ---- the tables

AtomCall AmdRadeonAtomEncoder::dig_encoder(const AtomEncoderState& s, uint8_t action, uint8_t panel_mode) {
  const uint32_t dig_count = chip_.dce4() ? kAtomMaxDig : 2;
  if (s.dig >= dig_count) [[unlikely]] return AtomCall::BadArgument;
  const bool dp = atom_mode_is_dp(s.encoder_mode);
  if (dp && !dp_link_valid(s)) [[unlikely]] return AtomCall::BadArgument;
  const uint32_t index = chip_.dce4() ? cmd::kDIGxEncoderControl : (s.dig == 0 ? cmd::kDIG1EncoderControl : cmd::kDIG2EncoderControl);
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const bool panel = action == d::kAtomEncoderCmdSetupPanelMode;
  const uint32_t clock = s.pixel_clock_khz / 10;
  const uint32_t lanes = table_lanes(s, dp);
  switch (rev.crev) {
    case 1: {
      using P = ps::DigEncoderControlParameters;
      AtomArgs args(P::kSize);
      args.put16(P::kUsPixelClock, clock);
      args.put8(P::kUcAction, action);
      args.put8(P::kUcEncoderMode, panel ? panel_mode : s.encoder_mode);
      args.put8(P::kUcLaneNum, lanes);
      // The transmitter select of the v2 configuration (UNIPHY 1, UNIPHY1 or LVTMA 2, UNIPHY2 3), the link, and the 2.7 Gbit/s bit
      // after both (section 16: setting it before the select would lose it).
      uint32_t config = s.encoder_object_id == d::kEncoderObjectIdInternalUniphy2 ? d::kAtomEncoderConfigV2Transmitter3
                        : (s.encoder_object_id == d::kEncoderObjectIdInternalUniphy1 ||
                           s.encoder_object_id == d::kEncoderObjectIdInternalKldscpLvtma)
                            ? d::kAtomEncoderConfigV2Transmitter2
                            : d::kAtomEncoderConfigV2Transmitter1;
      config |= s.link_b ? d::kAtomEncoderConfigLinkb : d::kAtomEncoderConfigLinka;
      config |= dp && s.dp_rate_khz == 270000 ? d::kAtomEncoderConfigDplinkrate270ghz : 0;
      args.put8(P::kUcConfig, config);
      return runner_.run(index, args);
    }
    case 2:
    case 3: {
      using P = ps::DigEncoderControlParametersV3;
      using C = ps::AtomDigEncoderConfigV3;
      AtomArgs args(P::kSize);
      args.put16(P::kUsPixelClock, clock);
      args.put8(P::kUcAction, action);
      args.put8(P::kUcEncoderMode, panel ? panel_mode : s.encoder_mode);
      args.put8(P::kUcLaneNum, lanes);
      args.put_bits(P::kAcConfig, C::kUcDPLinkRateShift, C::kUcDPLinkRateMask, dp && s.dp_rate_khz == 270000 ? 1 : 0);
      args.put_bits(P::kAcConfig, C::kUcDigSelShift, C::kUcDigSelMask, s.dig);
      args.put8(P::kUcBitPerColor, atom_bpc_code(s.bpc));
      return runner_.run(index, args);
    }
    case 4: {
      using P = ps::DigEncoderControlParametersV4;
      using C = ps::AtomDigEncoderConfigV4;
      AtomArgs args(P::kSize);
      args.put16(P::kUsPixelClock, clock);
      args.put8(P::kUcAction, action);
      args.put8(P::kUcEncoderMode, panel ? panel_mode : s.encoder_mode);
      args.put8(P::kUcLaneNum, lanes);
      if (dp) {
        const uint32_t rate = s.dp_rate_khz == 540000   ? d::kAtomEncoderConfigV4Dplinkrate540ghz
                              : s.dp_rate_khz == 324000 ? d::kAtomEncoderConfigV4Dplinkrate324ghz
                              : s.dp_rate_khz == 270000 ? d::kAtomEncoderConfigV4Dplinkrate270ghz
                                                        : d::kAtomEncoderConfigV4Dplinkrate162ghz;
        args.put_bits(P::kAcConfig, C::kUcDPLinkRateShift, C::kUcDPLinkRateMask, rate);
      }
      args.put_bits(P::kAcConfig, C::kUcDigSelShift, C::kUcDigSelMask, s.dig);
      args.put8(P::kUcBitPerColor, atom_bpc_code(s.bpc));
      args.put8(P::kUcHPD_ID, hpd_field(s.hpd));
      return runner_.run(index, args);
    }
    case 5: {
      // Action-specific forms (AtomBios.md 12.10).
      if (panel) {
        using P = ps::DpPanelModeSetupParametersV5;
        AtomArgs args(P::kSize);
        args.put8(P::kUcDigId, s.dig);
        args.put8(P::kUcAction, action);
        args.put8(P::kUcPanelMode, panel_mode);
        return runner_.run(index, args);
      }
      if (action == d::kAtomEncoderCmdStreamSetup) {
        using P = ps::EncoderStreamSetupParametersV5;
        AtomArgs args(P::kSize);
        args.put8(P::kUcDigId, s.dig);
        args.put8(P::kUcAction, action);
        args.put8(P::kUcDigMode, s.encoder_mode);
        args.put8(P::kUcLaneNum, lanes);
        args.put32(P::kUlPixelClock, clock);
        args.put8(P::kUcBitPerColor, atom_bpc_code(s.bpc));
        args.put8(P::kUcLinkRateIn270Mhz, dp ? s.dp_rate_khz / 27000 : 0);
        return runner_.run(index, args);
      }
      const bool simple = action == d::kAtomEncoderCmdDpLinkTrainingStart || action == d::kAtomEncoderCmdDpLinkTrainingPattern1 ||
                          action == d::kAtomEncoderCmdDpLinkTrainingPattern2 || action == d::kAtomEncoderCmdDpLinkTrainingPattern3 ||
                          action == d::kAtomEncoderCmdDpLinkTrainingPattern4 || action == d::kAtomEncoderCmdDpLinkTrainingComplete ||
                          action == d::kAtomEncoderCmdDpVideoOff || action == d::kAtomEncoderCmdDpVideoOn;
      if (!simple) [[unlikely]] return AtomCall::BadArgument;   // v5 has no ENABLE/DISABLE form
      using P = ps::EncoderGenericCmdParametersV5;
      AtomArgs args(P::kSize);
      args.put8(P::kUcDigId, s.dig);
      args.put8(P::kUcAction, action);
      return runner_.run(index, args);
    }
    default: return AtomCall::UnknownRevision;
  }
}

AtomCall AmdRadeonAtomEncoder::transmitter(const AtomEncoderState& s, uint8_t action, uint8_t lane, uint8_t lane_set) {
  uint32_t index = 0;
  const uint8_t id = s.encoder_object_id;
  if (id == d::kEncoderObjectIdInternalKldscpDvo1) {
    index = cmd::kDVOOutputControl;
  } else if (id == d::kEncoderObjectIdInternalKldscpLvtma) {
    index = cmd::kLVTMATransmitterControl;
  } else if (atom_is_dig_encoder(id)) {
    index = cmd::kUNIPHYTransmitterControl;
  } else [[unlikely]] {
    return AtomCall::BadArgument;
  }
  const bool init = action == d::kAtomTransmitterActionInit;
  // INIT needs no DIG (the encoder may not have one yet); every other action does.
  const uint8_t dig = init ? 0 : s.dig;
  if (dig >= kAtomMaxDig) [[unlikely]] return AtomCall::BadArgument;
  const bool dp = atom_mode_is_dp(s.encoder_mode);
  if (dp && !init && !dp_link_valid(s)) [[unlikely]] return AtomCall::BadArgument;
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const bool vsemph = action == d::kAtomTransmitterActionSetupVsemph;
  const bool dfp = is_dfp(s.devices);
  const bool coherent = dp || (dfp && s.coherent);
  const bool dual = !dp && dfp && s.dual_link;
  const uint32_t lanes = table_lanes(s, dp);

  if (rev.crev >= 1 && rev.crev <= 4) {
    // The common first word: the connector id for INIT, the lane select and lane set for SETUP_VSEMPH, else the clock.
    using P = ps::DigTransmitterControlParameters;
    AtomArgs args(rev.crev >= 3 ? ps::DigTransmitterControlParametersV3::kSize : P::kSize);
    if (init) {
      args.put16(P::kUsInitInfo, s.connector_object_id);
    } else if (vsemph) {
      args.put8(P::kAsMode, lane);
      args.put8(P::kAsMode + 1, lane_set);
    } else {
      args.put16(P::kUsPixelClock, transmitter_clock_10khz(s, dp));
    }
    args.put8(P::kUcAction, action);
    if (rev.crev == 1) {
      uint32_t config = d::kAtomTransmitterConfigClksrcPpll;
      config |= dig != 0 ? d::kAtomTransmitterConfigDig2Encoder : d::kAtomTransmitterConfigDig1Encoder;
      if (chip_.igp() && id == d::kEncoderObjectIdInternalUniphy) {
        // The PCIe lanes the board wired to the UNIPHY: a quad for single link, an octet for dual link.
        const uint8_t l = s.igp_lane_info;
        if (dp || !s.dual_link) {
          config |= (l & 1)   ? d::kAtomTransmitterConfigLane03
                    : (l & 2) ? d::kAtomTransmitterConfigLane47
                    : (l & 4) ? d::kAtomTransmitterConfigLane811
                    : (l & 8) ? d::kAtomTransmitterConfigLane1215
                              : 0;
        } else {
          config |= (l & 3) ? d::kAtomTransmitterConfigLane07 : (l & 0xc) ? d::kAtomTransmitterConfigLane815 : 0;
        }
      }
      config |= s.link_b ? d::kAtomTransmitterConfigLinkb : d::kAtomTransmitterConfigLinka;
      config |= coherent ? d::kAtomTransmitterConfigCoherent : 0;
      config |= dual ? d::kAtomTransmitterConfig8laneLink : 0;
      args.put8(P::kUcConfig, config);
      return runner_.run(index, args);
    }
    // v2 to v4 configuration byte (the bit-fields share their positions; v3/v4 add the reference clock and the lane count).
    using C = ps::AtomDigTransmitterConfigV4;
    const uint32_t cfg = ps::DigTransmitterControlParametersV2::kAcConfig;
    args.put_bits(cfg, C::kUcEncoderSelShift, C::kUcEncoderSelMask, rev.crev == 2 ? (dig != 0 ? 1u : 0u) : (dig & 1u));
    args.put_bits(cfg, C::kUcLinkSelShift, C::kUcLinkSelMask, s.link_b ? 1 : 0);
    args.put_bits(cfg, C::kUcTransmitterSelShift, C::kUcTransmitterSelMask, id == d::kEncoderObjectIdInternalUniphy3 ? 0 : uniphy_number(id));
    args.put_bits(cfg, C::kFCoherentModeShift, C::kFCoherentModeMask, coherent ? 1 : 0);
    args.put_bits(cfg, C::kFDualLinkConnectorShift, C::kFDualLinkConnectorMask, dual ? 1 : 0);
    if (rev.crev == 2) {
      args.put_bits(cfg, ps::AtomDigTransmitterConfigV2::kFDPConnectorShift, ps::AtomDigTransmitterConfigV2::kFDPConnectorMask, dp ? 1 : 0);
      return runner_.run(index, args);
    }
    args.put8(ps::DigTransmitterControlParametersV3::kUcLaneNum, lanes);
    uint32_t refclk = s.pll_id;
    if (rev.crev == 3) {
      // DCE4: an external clock generates the DP reference clock (source 2).
      if (dp && s.dp_extclk) refclk = 2;
    } else if (dp) {
      // DCE5: the DCPLL generates it unless there is an external clock.
      refclk = s.dp_extclk ? d::kEncoderRefclkSrcExtclk : d::kEncoderRefclkSrcDcpll;
    }
    args.put_bits(cfg, C::kUcRefClkSourceShift, C::kUcRefClkSourceMask, refclk);
    return runner_.run(index, args);
  }
  if (rev.crev == 5) {
    using P = ps::DigTransmitterControlParametersV15;
    using C = ps::AtomDigTransmitterConfigV5;
    AtomArgs args(P::kSize);
    args.put8(P::kUcAction, action);
    args.put16(P::kUsSymClock, (dp ? s.dp_rate_khz : s.pixel_clock_khz) / 10);
    args.put8(P::kUcPhyId, phy_id(id, s.link_b));
    args.put8(P::kUcLaneNum, lanes);
    args.put8(P::kUcConnObjId, s.connector_object_id);
    args.put8(P::kUcDigMode, s.encoder_mode);
    args.put_bits(P::kAsConfig, C::kUcPhyClkSrcIdShift, C::kUcPhyClkSrcIdMask, dp && s.dp_extclk ? d::kEncoderRefclkSrcExtclk : s.pll_id);
    args.put_bits(P::kAsConfig, C::kUcCoherentModeShift, C::kUcCoherentModeMask, coherent ? 1 : 0);
    args.put_bits(P::kAsConfig, C::kUcHPDSelShift, C::kUcHPDSelMask, hpd_field(s.hpd));
    args.put8(P::kUcDigEncoderSel, 1u << dig);
    args.put8(P::kUcDPLaneSet, lane_set);
    return runner_.run(index, args);
  }
  if (rev.crev == 6) {
    // As v5 with a 32-bit symbol clock; byte 2 is the lane set for SETUP_VSEMPH and the DIG mode otherwise.
    using P = ps::DigTransmitterControlParametersV16;
    AtomArgs args(P::kSize);
    args.put8(P::kUcPhyId, phy_id(id, s.link_b));
    args.put8(P::kUcAction, action);
    args.put8(P::kUcDigMode, vsemph ? lane_set : s.encoder_mode);
    args.put8(P::kUcLaneNum, lanes);
    args.put32(P::kUlSymClock, (dp ? s.dp_rate_khz : s.pixel_clock_khz) / 10);
    args.put8(P::kUcHPDSel, hpd_field(s.hpd));
    args.put8(P::kUcDigEncoderSel, 1u << dig);
    args.put8(P::kUcConnObjId, s.connector_object_id);
    return runner_.run(index, args);
  }
  return AtomCall::UnknownRevision;
}

AtomCall AmdRadeonAtomEncoder::external_encoder(const AtomEncoderState& s, uint8_t action) {
  if (s.ext_encoder_enum == 0) return AtomCall::NotApplicable;
  if (s.ext_encoder_enum > 3) [[unlikely]] return AtomCall::BadArgument;
  const uint32_t index = cmd::kExternalEncoderControl;
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  const bool init = action == d::kExternalEncoderActionV3EncoderInit;
  const bool dp = atom_mode_is_dp(s.encoder_mode);
  if (dp && !init && !dp_link_valid(s)) [[unlikely]] return AtomCall::BadArgument;
  const uint32_t lanes = table_lanes(s, dp);
  if (rev.frev == 1) {
    AtomArgs args(0);   // frev 1 takes no parameters
    return runner_.run(index, args);
  }
  if (rev.frev != 2) [[unlikely]] return AtomCall::UnknownRevision;
  if (rev.crev == 1 || rev.crev == 2) {
    using P = ps::DigEncoderControlParameters;
    AtomArgs args(P::kSize);
    args.put8(P::kUcAction, action);
    args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
    args.put8(P::kUcEncoderMode, s.encoder_mode);
    args.put8(P::kUcConfig, dp && s.dp_rate_khz == 270000 ? d::kAtomEncoderConfigDplinkrate270ghz : 0);
    args.put8(P::kUcLaneNum, lanes);
    return runner_.run(index, args);
  }
  if (rev.crev != 3) [[unlikely]] return AtomCall::UnknownRevision;
  using P = ps::ExternalEncoderControlParametersV3;
  AtomArgs args(P::kSize);
  args.put8(P::kUcAction, action);
  if (init) {
    args.put16(P::kUsConnectorId, s.connector_object_id);
  } else {
    args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
  }
  args.put8(P::kUcEncoderMode, s.encoder_mode);
  uint32_t config = s.ext_encoder_enum == 1 ? d::kExternalEncoderConfigV3Encoder1
                    : s.ext_encoder_enum == 2 ? d::kExternalEncoderConfigV3Encoder2
                                              : d::kExternalEncoderConfigV3Encoder3;
  if (dp) {
    config |= s.dp_rate_khz == 270000 ? d::kExternalEncoderConfigV3Dplinkrate270ghz
              : s.dp_rate_khz == 540000 ? d::kExternalEncoderConfigV3Dplinkrate540ghz
                                        : d::kExternalEncoderConfigV3Dplinkrate162ghz;
  }
  args.put8(P::kUcConfig, config);
  args.put8(P::kUcLaneNum, lanes);
  args.put8(P::kUcBitPerColor, atom_bpc_code(s.bpc));
  return runner_.run(index, args);
}

AtomCall AmdRadeonAtomEncoder::dac(const AtomEncoderState& s, bool enable) {
  uint32_t index = 0;
  if (is_dac1(s.encoder_object_id)) {
    index = cmd::kDAC1EncoderControl;
  } else if (is_dac2(s.encoder_object_id)) {
    index = cmd::kDAC2EncoderControl;
  } else [[unlikely]] {
    return AtomCall::BadArgument;
  }
  using P = ps::DacEncoderControlParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcAction, enable ? d::kAtomEnable : d::kAtomDisable);
  uint32_t standard = d::kAtomDac1Ntsc;
  if (is_crt(s.active_device)) {
    standard = d::kAtomDac1Ps2;
  } else if (is_cv(s.active_device)) {
    standard = d::kAtomDac1Cv;
  } else {
    // PAL, PAL-M, PAL-CN and SECAM use the PAL levels; NTSC, NTSC-J, PAL-60 and anything else the NTSC ones.
    const uint8_t t = s.tv_standard;
    const bool pal = t == d::kAtomTvPal || t == d::kAtomTvPalm || t == d::kAtomTvPalcn || t == d::kAtomTvSecam;
    standard = pal ? d::kAtomDac1Pal : d::kAtomDac1Ntsc;
  }
  args.put8(P::kUcDacStandard, standard);
  args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
  return runner_.run(index, args);
}

AtomCall AmdRadeonAtomEncoder::tv(const AtomEncoderState& s, bool enable) {
  using P = ps::TvEncoderControlParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcAction, enable ? d::kAtomEnable : d::kAtomDisable);
  const uint8_t t = s.tv_standard;
  const bool known = t >= d::kAtomTvNtsc && t <= d::kAtomTvSecam;
  args.put8(P::kUcTvStandard, is_cv(s.active_device) ? d::kAtomTvCv : known ? t : d::kAtomTvNtsc);
  args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
  return runner_.run(cmd::kTVEncoderControl, args);
}

AtomCall AmdRadeonAtomEncoder::dvo(const AtomEncoderState& s, bool enable) {
  const uint32_t index = cmd::kDVOEncoderControl;
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  // Some R4xx images carry a wrong frev in this header.
  if (chip_.family() <= Family::RV410) rev.frev = 1;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const uint32_t action = enable ? d::kAtomEnable : d::kAtomDisable;
  switch (rev.crev) {
    case 1: {
      using P = ps::EnableExternalTmdsEncoderParameters;
      AtomArgs args(P::kSize);
      args.put8(P::kUcEnable, action);
      args.put8(P::kUcMisc, (s.dual_link ? d::kPanelEncoderMiscDual : 0) | d::kAtomPanelMisc888rgb);
      return runner_.run(index, args);
    }
    case 2: {
      using P = ps::DvoEncoderControlParameters;
      AtomArgs args(P::kSize);
      args.put8(P::kUcAction, action);
      args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
      args.put8(P::kUcDeviceType, d::kAtomDeviceDfp1Index);
      args.put8(P::kUsDevAttr, s.dual_link ? d::kPanelEncoderMiscDual : 0);
      return runner_.run(index, args);
    }
    case 3: {
      using P = ps::DvoEncoderControlParametersV3;
      AtomArgs args(P::kSize);
      args.put8(P::kUcAction, action);
      args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
      args.put8(P::kUcDVOConfig, 0);
      return runner_.run(index, args);
    }
    case 4: {
      using P = ps::DvoEncoderControlParametersV14;
      AtomArgs args(P::kSize);
      args.put8(P::kUcAction, action);
      args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
      args.put8(P::kUcDVOConfig, 0);
      args.put8(P::kUcBitPerColor, atom_bpc_code(s.bpc));
      return runner_.run(index, args);
    }
    default: return AtomCall::UnknownRevision;
  }
}

AtomCall AmdRadeonAtomEncoder::digital(const AtomEncoderState& s, bool enable) {
  const uint8_t id = s.encoder_object_id;
  const bool lcd = is_lcd(s.devices);
  uint32_t index = 0;
  if (id == d::kEncoderObjectIdInternalLvds) {
    index = cmd::kLVDSEncoderControl;
  } else if (is_tmds1(id)) {
    index = cmd::kTMDS1EncoderControl;
  } else if (id == d::kEncoderObjectIdInternalLvtm1) {
    index = lcd ? cmd::kLVDSEncoderControl : cmd::kTMDS2EncoderControl;
  } else [[unlikely]] {
    return AtomCall::BadArgument;
  }
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1 && rev.frev != 2) [[unlikely]] return AtomCall::UnknownRevision;
  const uint32_t action = enable ? d::kPanelEncoderActionEnable : d::kPanelEncoderActionDisable;
  const bool hdmi = s.encoder_mode == d::kAtomEncoderModeHdmi;
  const uint8_t misc = s.lcd_misc;
  if (rev.crev == 1) {
    using P = ps::LvdsEncoderControlParameters;
    AtomArgs args(P::kSize);
    uint32_t m = hdmi ? d::kPanelEncoderMiscHdmiType : 0;
    if (lcd) {
      m |= (misc & d::kAtomPanelMiscDual) ? d::kPanelEncoderMiscDual : 0;
      m |= (misc & d::kAtomPanelMisc888rgb) ? d::kAtomPanelMisc888rgb : 0;
    } else {
      m |= s.link_b ? d::kPanelEncoderMiscTmdsLinkb : 0;
      m |= s.dual_link ? d::kPanelEncoderMiscDual : 0;
      m |= d::kAtomPanelMisc888rgb;
    }
    args.put8(P::kUcMisc, m);
    args.put8(P::kUcAction, action);
    args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
    return runner_.run(index, args);
  }
  if (rev.crev != 2 && rev.crev != 3) [[unlikely]] return AtomCall::UnknownRevision;
  using P = ps::LvdsEncoderControlParametersV2;
  AtomArgs args(P::kSize);
  uint32_t m = hdmi ? d::kPanelEncoderMiscHdmiType : 0;
  m |= rev.crev == 3 && s.coherent ? d::kPanelEncoderMiscCoherent : 0;
  uint32_t spatial = 0, temporal = 0;
  if (lcd) {
    m |= (misc & d::kAtomPanelMiscDual) ? d::kPanelEncoderMiscDual : 0;
    const bool rgb888 = (misc & d::kAtomPanelMisc888rgb) != 0;
    if (misc & d::kAtomPanelMiscSpatial) {
      spatial = d::kPanelEncoderSpatialDitherEn | (rgb888 ? d::kPanelEncoderSpatialDitherDepth : 0);
    }
    if (misc & d::kAtomPanelMiscTemporal) {
      temporal = d::kPanelEncoderTemporalDitherEn | (rgb888 ? d::kPanelEncoderTemporalDitherDepth : 0);
      // A grey level of 2 asks for the 4-level temporal dither.
      temporal |= ((misc >> d::kAtomPanelMiscGreyLevelShift) & 3) == 2 ? d::kPanelEncoderTemporalLevel4 : 0;
    }
  } else {
    m |= s.link_b ? d::kPanelEncoderMiscTmdsLinkb : 0;
    m |= s.dual_link ? d::kPanelEncoderMiscDual : 0;
  }
  args.put8(P::kUcMisc, m);
  args.put8(P::kUcAction, action);
  args.put16(P::kUsPixelClock, s.pixel_clock_khz / 10);
  args.put8(P::kUcSpatial, spatial);
  args.put8(P::kUcTemporal, temporal);
  return runner_.run(index, args);
}

AtomCall AmdRadeonAtomEncoder::output_table(const AtomEncoderState& s, uint32_t* index) const {
  const uint8_t id = s.encoder_object_id;
  const bool tv_out = is_tv(s.active_device), cv_out = is_cv(s.active_device);
  if (is_tmds1(id)) {
    *index = cmd::kTMDSAOutputControl;
  } else if (is_dvo(id)) {
    *index = cmd::kDVOOutputControl;
  } else if (id == d::kEncoderObjectIdInternalLvds) {
    *index = cmd::kLCD1OutputControl;
  } else if (id == d::kEncoderObjectIdInternalLvtm1) {
    *index = is_lcd(s.devices) ? cmd::kLCD1OutputControl : cmd::kLVTMAOutputControl;
  } else if (is_dac1(id) || is_dac2(id)) {
    *index = tv_out ? cmd::kTV1OutputControl : cv_out ? cmd::kCV1OutputControl : is_dac1(id) ? cmd::kDAC1OutputControl : cmd::kDAC2OutputControl;
  } else [[unlikely]] {
    return AtomCall::BadArgument;
  }
  return AtomCall::Ok;
}

AtomCall AmdRadeonAtomEncoder::output_control(const AtomEncoderState& s, uint8_t action) {
  uint32_t index = 0;
  const AtomCall which = output_table(s, &index);
  if (which != AtomCall::Ok) [[unlikely]] return which;
  using P = ps::DisplayDeviceOutputControlParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcAction, action);
  if (s.encoder_object_id == d::kEncoderObjectIdInternalDdi && action == d::kAtomEnable) {
    // Some RS690 boards: DVOOutputControl must not see the DFP2I active bit while it enables the output.
    const uint32_t s3 = access_.read(AmdRadeonBios::scratch_register(chip_, 3));
    (void)scratch_.exchange_s3(s3 & ~d::kAtomS3Dfp2iActive);
    const AtomCall result = runner_.run(index, args);
    (void)scratch_.exchange_s3(s3);
    return result;
  }
  return runner_.run(index, args);
}

AtomCall AmdRadeonAtomEncoder::yuv(const AtomEncoderState& s, bool enable) {
  using P = ps::EnableYuvParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcEnable, enable ? d::kAtomEnable : d::kAtomDisable);
  args.put8(P::kUcCRTC, s.crtc);
  // BIOS_3 tells the table which TV device is active on which CRTC while it runs (TV1 CRTC bits from bit 18, CV from bit 24).
  uint32_t routing = 0;
  if (is_tv(s.active_device)) {
    routing = d::kAtomS3Tv1Active | (s.crtc << 18);
  } else if (is_cv(s.active_device)) {
    routing = d::kAtomS3CvActive | (s.crtc << 24);
  }
  const uint32_t saved = scratch_.exchange_s3(routing);
  const AtomCall result = runner_.run(cmd::kEnableYUV, args);
  (void)scratch_.exchange_s3(saved);
  return result;
}

AtomCall AmdRadeonAtomEncoder::select_crtc_source(const AtomEncoderState& s) {
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, cmd::kSelectCRTCSource, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  const uint8_t id = s.encoder_object_id;
  const bool tv_out = is_tv(s.active_device), cv_out = is_cv(s.active_device);
  AtomCrtcSource source;
  if (rev.crev == 0 || rev.crev > 3) [[unlikely]] return AtomCall::UnknownRevision;
  if (rev.crev == 1) {
    // v1: the device index.
    source.legacy_crtc_shift = !chip_.avivo() && id != d::kEncoderObjectIdInternalDac1;
    if (is_tmds1(id)) {
      source.device_index = d::kAtomDeviceDfp1Index;
    } else if (id == d::kEncoderObjectIdInternalLvds || id == d::kEncoderObjectIdInternalLvtm1) {
      source.device_index = (s.devices & d::kAtomDeviceLcd1Support) ? d::kAtomDeviceLcd1Index : d::kAtomDeviceDfp3Index;
    } else if (is_dvo(id)) {
      source.device_index = d::kAtomDeviceDfp2Index;
    } else if (is_dac1(id) || is_dac2(id)) {
      source.device_index = tv_out ? d::kAtomDeviceTv1Index : cv_out ? d::kAtomDeviceCvIndex : is_dac1(id) ? d::kAtomDeviceCrt1Index
                                                                                                           : d::kAtomDeviceCrt2Index;
    } else [[unlikely]] {
      return AtomCall::BadArgument;
    }
  } else {
    // v2/v3: the mode (LVDS for an LCD, and for a bridge on an LVDS connector; CRT for a bridge on VGA) and the encoder id.
    if (s.bridge_object_id != 0) {
      source.encoder_mode = static_cast<uint8_t>(s.connector == AtomConnector::Lvds  ? d::kAtomEncoderModeLvds
                                                 : s.connector == AtomConnector::Vga ? d::kAtomEncoderModeCrt
                                                                                     : s.encoder_mode);
    } else {
      source.encoder_mode = is_lcd(s.devices) ? static_cast<uint8_t>(d::kAtomEncoderModeLvds) : s.encoder_mode;
    }
    if (atom_is_dig_encoder(id)) {
      constexpr uint8_t kDigIds[kAtomMaxDig] = {d::kAsicIntDig1EncoderId, d::kAsicIntDig2EncoderId, d::kAsicIntDig3EncoderId,
                                                d::kAsicIntDig4EncoderId, d::kAsicIntDig5EncoderId, d::kAsicIntDig6EncoderId,
                                                d::kAsicIntDig7EncoderId};
      if (s.dig >= kAtomMaxDig) [[unlikely]] return AtomCall::BadArgument;
      source.encoder_id = kDigIds[s.dig];
    } else if (id == d::kEncoderObjectIdInternalKldscpDvo1) {
      source.encoder_id = d::kAsicIntDvoEncoderId;
    } else if (id == d::kEncoderObjectIdInternalKldscpDac1 || id == d::kEncoderObjectIdInternalKldscpDac2) {
      source.encoder_id = static_cast<uint8_t>(tv_out || cv_out ? d::kAsicIntTvEncoderId
                                               : id == d::kEncoderObjectIdInternalKldscpDac1 ? d::kAsicIntDac1EncoderId
                                                                                             : d::kAsicIntDac2EncoderId);
    } else [[unlikely]] {
      return AtomCall::BadArgument;
    }
    source.dst_bpc = atom_bpc_code(s.bpc);
  }
  AmdRadeonAtomCrtc crtc(runner_, access_, chip_);
  const AtomCall result = crtc.select_source(s.crtc, source);
  if (result == AtomCall::Ok) scratch_.set_crtc(s.active_device, s.crtc);
  return result;
}

AtomCall AmdRadeonAtomEncoder::dp_sink_type(uint8_t ddc_line, uint8_t* sink) {
  using P = ps::DpEncoderServiceParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcAction, dp_service::kGetSinkType);
  args.put8(P::kUcI2cId, ddc_line);
  const AtomCall result = runner_.run(cmd::kDPEncoderService, args);
  if (result != AtomCall::Ok) [[unlikely]] return result;
  *sink = static_cast<uint8_t>(args.get8(P::kUcStatus));
  return AtomCall::Ok;
}

AtomCall AmdRadeonAtomEncoder::dp_encoder_service(const AtomEncoderState& s, uint8_t action, uint8_t pattern) {
  if (s.dig >= 2 || !dp_link_valid(s)) [[unlikely]] return AtomCall::BadArgument;
  using P = ps::DpEncoderServiceParameters;
  AtomArgs args(P::kSize);
  args.put16(P::kUcLinkClock, s.dp_rate_khz / 10);
  args.put8(P::kUcConfig, (s.dig != 0 ? dp_service::kConfigDig2Encoder : 0) | (s.link_b ? dp_service::kConfigLinkB : 0));
  args.put8(P::kUcAction, action);
  args.put8(P::kUcStatus, pattern);
  args.put8(P::kUcLaneNum, s.dp_lanes);
  return runner_.run(cmd::kDPEncoderService, args);
}

AtomCall AmdRadeonAtomEncoder::edp_panel_power(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks) {
  if (s.connector != AtomConnector::Edp || !chip_.dce4()) return AtomCall::NotApplicable;
  const uint32_t index = cmd::kUNIPHYTransmitterControl;
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, index, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  // Only the action: every other field of the transmitter structure stays zero.
  AtomArgs args(rev.crev >= 6 ? ps::DigTransmitterControlParametersV16::kSize
                : rev.crev == 5 ? ps::DigTransmitterControlParametersV15::kSize
                                : ps::DigTransmitterControlParameters::kSize);
  args.put8(rev.crev >= 6 ? ps::DigTransmitterControlParametersV16::kUcAction : ps::DigTransmitterControlParameters::kUcAction,
            on ? d::kAtomTransmitterActionPowerOn : d::kAtomTransmitterActionPowerOff);
  const AtomCall result = runner_.run(index, args);
  if (result != AtomCall::Ok || !on) return result;
  for (uint32_t ms = 0; ms < kEdpPowerPollMs; ++ms) {
    if (hooks.hpd_sense(s.hpd)) return AtomCall::Ok;
    time_.delay_us(1000);
  }
  return AtomCall::Failed;   // the panel never raised its hot-plug pin
}

AtomCall AmdRadeonAtomEncoder::set_backlight(const AtomEncoderState& s, uint8_t level, bool gpu_controls) {
  if (!gpu_controls || !is_lcd(s.devices)) return AtomCall::NotApplicable;
  const uint8_t id = s.encoder_object_id;
  const bool lvds = id == d::kEncoderObjectIdInternalLvds || id == d::kEncoderObjectIdInternalLvtm1;
  if (!lvds && !atom_is_dig_encoder(id)) return AtomCall::NotApplicable;
  scratch_.set_backlight_level(level);
  AtomCall first = AtomCall::Ok;
  if (lvds) {
    using P = ps::DisplayDeviceOutputControlParameters;
    auto run = [&](uint32_t action) {
      AtomArgs args(P::kSize);
      args.put8(P::kUcAction, action);
      keep_first(&first, runner_.run(cmd::kLCD1OutputControl, args));
    };
    if (level == 0) {
      run(d::kAtomLcdBloff);
    } else {
      run(d::kAtomLcdBlBrightnessControl);
      run(d::kAtomLcdBlon);
    }
    return first;
  }
  if (level == 0) return transmitter(s, d::kAtomTransmitterActionLcdBloff);
  keep_first(&first, transmitter(s, d::kAtomTransmitterActionBlBrightnessControl));
  keep_first(&first, transmitter(s, d::kAtomTransmitterActionLcdBlon));
  return first;
}

// ---- the sequences

AtomCall AmdRadeonAtomEncoder::dp_sink_d3(const AtomEncoderState& s, IAmdRadeonEncoderHooks& hooks) {
  IDpcdAux* aux = hooks.dpcd();
  // SET_POWER exists from DPCD 1.1 (12.12 step 1 names the same rule for D0).
  if (aux == nullptr || s.dpcd_revision < 0x11) return AtomCall::NotApplicable;
  const uint8_t d3[1] = {kDpSetPowerD3};
  if (!aux->dpcd_write(kDpcdSetPowerAddress, ConstByteView(d3, 1))) [[unlikely]] return AtomCall::Failed;
  time_.delay_us(1000);
  return AtomCall::Ok;
}

AtomCall AmdRadeonAtomEncoder::dpms_dig(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks, uint8_t level, bool gpu_bl) {
  AtomCall first = AtomCall::Ok;
  const bool dp = atom_mode_is_dp(s.encoder_mode);
  const bool edp = dp && s.connector == AtomConnector::Edp;
  const bool lcd = is_lcd(s.devices);
  if (on) {
    // 1. Encoder (and before DCE4 transmitter) set-up.
    if (chip_.dce41() || chip_.dce5()) {
      keep_first(&first, dig_encoder(s, d::kAtomEncoderCmdSetup));
      keep_first(&first, dig_encoder(s, d::kAtomEncoderCmdSetupPanelMode, s.panel_mode));
      if (chip_.dce41() || chip_.dce61()) keep_first(&first, external_encoder(s, d::kExternalEncoderActionV3EncoderSetup));
    } else if (chip_.dce4()) {
      keep_first(&first, dig_encoder(s, d::kAtomEncoderCmdSetup));
    } else {
      keep_first(&first, dig_encoder(s, d::kAtomEnable));
      keep_first(&first, transmitter(s, d::kAtomTransmitterActionSetup));
    }
    // 2. eDP panel power.
    if (edp) keep_first(&first, edp_panel_power(s, true, hooks));
    // 3. Transmitter enable.
    keep_first(&first, transmitter(s, d::kAtomTransmitterActionEnable));
    // 4. DP link training and video on.
    if (dp) {
      AmdRadeonAtomDpTables tables(*this, s);
      if (!hooks.train_link(tables)) [[unlikely]] keep_first(&first, AtomCall::Failed);
      if (chip_.dce4() || s.apple == AppleBoard::IMac11_1) keep_first(&first, dig_encoder(s, d::kAtomEncoderCmdDpVideoOn));
    }
    // 5. LCD: the Apple DCE3.2 power sequencer, then the backlight.
    if (lcd) {
      if (chip_.subsystem_vendor() == kAppleVendor && chip_.dce32() && !chip_.dce4()) {
        const uint32_t pwrseq = reg::r500_reg::kR600LvtmaPwrseqCntl + 0x18;
        if ((access_.read(pwrseq) & reg::r500_reg::kAvivoLvtmaPwrseqEn) == 0)
          access_.write(pwrseq, reg::r500_reg::kAvivoLvtmaPwrseqEn | reg::r500_reg::kAvivoLvtmaSyncenOvrd | reg::r500_reg::kAvivoLvtmaDigon);
      }
      if (gpu_bl) {
        keep_first(&first, set_backlight(s, level, true));
      } else {
        keep_first(&first, transmitter(s, d::kAtomTransmitterActionLcdBlon));
      }
    }
    // 6. External encoder.
    keep_first(&first, external_encoder(s, d::kAtomEnable));
    return first;
  }
  // Off. A Travis bridge driving an LCD before DCE5 takes the sink's D3 only after the transmitter is off.
  const bool travis = s.bridge_object_id == d::kEncoderObjectIdTravis && lcd && !chip_.dce5();
  if (chip_.dce4() && dp) keep_first(&first, dig_encoder(s, d::kAtomEncoderCmdDpVideoOff));
  keep_first(&first, external_encoder(s, d::kAtomDisable));
  if (lcd) keep_first(&first, transmitter(s, d::kAtomTransmitterActionLcdBloff));
  if (dp && !travis) keep_first(&first, dp_sink_d3(s, hooks));
  keep_first(&first, transmitter(s, d::kAtomTransmitterActionDisable));
  if (!chip_.dce4()) keep_first(&first, dig_encoder(s, d::kAtomDisable));
  if (dp && travis) keep_first(&first, dp_sink_d3(s, hooks));
  if (edp) keep_first(&first, edp_panel_power(s, false, hooks));
  return first;
}

AtomCall AmdRadeonAtomEncoder::dpms_avivo(const AtomEncoderState& s, bool on, uint8_t level, bool gpu_bl) {
  AtomCall first = AtomCall::Ok;
  const bool lcd = is_lcd(s.devices);
  if (on) {
    keep_first(&first, output_control(s, d::kAtomEnable));
    if (lcd) keep_first(&first, gpu_bl ? set_backlight(s, level, true) : output_control(s, d::kAtomLcdBlon));
    return first;
  }
  keep_first(&first, output_control(s, d::kAtomDisable));
  if (lcd) keep_first(&first, output_control(s, d::kAtomLcdBloff));
  return first;
}

AtomCall AmdRadeonAtomEncoder::dpms(const AtomEncoderState& s, bool on, IAmdRadeonEncoderHooks& hooks, uint8_t level, bool gpu_bl) {
  if (s.audio && (s.encoder_mode == d::kAtomEncoderModeHdmi || atom_mode_is_dp(s.encoder_mode))) hooks.audio_dpms(on);
  const uint8_t id = s.encoder_object_id;
  AtomCall result = AtomCall::Ok;
  if (atom_is_dig_encoder(id)) {
    result = dpms_dig(s, on, hooks, level, gpu_bl);
  } else if (id == d::kEncoderObjectIdInternalKldscpDvo1) {
    result = chip_.dce5() ? dvo(s, on) : chip_.dce3() ? dpms_dig(s, on, hooks, level, gpu_bl) : dpms_avivo(s, on, level, gpu_bl);
  } else if (is_dac1(id)) {
    result = chip_.dce5() ? dac(s, on) : dpms_avivo(s, on, level, gpu_bl);
  } else if (is_pre_dig_digital(id) || is_dvo(id) || is_dac2(id)) {
    result = dpms_avivo(s, on, level, gpu_bl);
  } else [[unlikely]] {
    return AtomCall::BadArgument;
  }
  scratch_.set_dpms(s.active_device, on);
  return result;
}

AtomCall AmdRadeonAtomEncoder::prepare(AtomEncoderState& s, AmdRadeonDigBlocks& blocks, IAmdRadeonEncoderHooks& hooks) {
  AtomCall first = AtomCall::Ok;
  const bool digital = (s.active_device & (d::kAtomDeviceDfpSupport | d::kAtomDeviceLcdSupport)) != 0 || s.bridge_object_id != 0;
  if (digital && (atom_is_dig_encoder(s.encoder_object_id) || is_avivo_dvo(s.encoder_object_id)) && chip_.dce3()) {
    blocks.release(s.dig);
    s.dig = kAtomNoDig;
    AtomDigPick pick;
    pick.encoder_object_id = s.encoder_object_id;
    pick.link_b = s.link_b;
    pick.crtc = s.crtc;
    pick.apple = s.apple;
    uint8_t dig = 0;
    bool was_held = false;
    if (blocks.acquire(chip_, pick, &dig, &was_held)) {
      s.dig = dig;
    } else [[unlikely]] {
      keep_first(&first, AtomCall::BadArgument);
    }
  }
  scratch_.output_lock(true);
  if (!hooks.select_router_port()) [[unlikely]] keep_first(&first, AtomCall::Failed);
  keep_first(&first, edp_panel_power(s, true, hooks));
  keep_first(&first, select_crtc_source(s));
  hooks.program_fmt(s);
  return first;
}

AtomCall AmdRadeonAtomEncoder::mode_set(const AtomEncoderState& s, bool interlaced, IAmdRadeonEncoderHooks& hooks) {
  AtomCall first = AtomCall::Ok;
  keep_first(&first, dpms(s, false, hooks));
  const bool tv_cv = (s.active_device & (d::kAtomDeviceTvSupport | d::kAtomDeviceCvSupport)) != 0;
  if (chip_.avivo() && !chip_.dce4()) keep_first(&first, yuv(s, tv_cv));
  const uint8_t id = s.encoder_object_id;
  if (is_pre_dig_digital(id)) {
    keep_first(&first, digital(s, true));
  } else if (is_dvo(id)) {
    keep_first(&first, dvo(s, true));
  } else if (is_dac1(id) || is_dac2(id)) {
    keep_first(&first, dac(s, true));
    if ((s.devices & (d::kAtomDeviceTvSupport | d::kAtomDeviceCvSupport)) != 0) keep_first(&first, tv(s, tv_cv));
  }
  // Quirks: the 0x71c5 Apple laptop panel wants no truncation and no spatial dither on the LVTMA; the scaler set-up clears the
  // interleave bit of DATA_FORMAT on some chips, so it is written again for every non-TV output.
  if (chip_.device_id() == 0x71c5 && chip_.subsystem_vendor() == kAppleVendor && chip_.subsystem_device() == 0x0080 &&
      (s.devices & d::kAtomDeviceLcd1Support) != 0) {
    const uint32_t r = reg::r500_reg::kAvivoLvtmaBitDepthControl;
    access_.write(r, access_.read(r) & ~(reg::r500_reg::kAvivoLvtmaBitDepthControlTruncateEn |
                                         reg::r500_reg::kAvivoLvtmaBitDepthControlSpatialDitherEn));
  }
  if (chip_.avivo() && !is_tv(s.active_device)) {
    if (!write_interleave(access_, s.crtc, interlaced)) [[unlikely]] keep_first(&first, AtomCall::BadArgument);
  }
  if (s.audio && (s.encoder_mode == d::kAtomEncoderModeHdmi || atom_mode_is_dp(s.encoder_mode))) hooks.audio_mode_set();
  return first;
}

AtomCall AmdRadeonAtomEncoder::commit(const AtomEncoderState& s, IAmdRadeonEncoderHooks& hooks, uint8_t level, bool gpu_bl) {
  const AtomCall result = dpms(s, true, hooks, level, gpu_bl);
  scratch_.output_lock(false);
  return result;
}

AtomCall AmdRadeonAtomEncoder::disable(AtomEncoderState& s, AmdRadeonDigBlocks& blocks, IAmdRadeonEncoderHooks& hooks, bool shared_in_use) {
  AtomCall first = AtomCall::Ok;
  if (chip_.dce3() || !shared_in_use) {
    keep_first(&first, dpms(s, false, hooks));
    const uint8_t id = s.encoder_object_id;
    if (is_pre_dig_digital(id)) {
      keep_first(&first, digital(s, false));
    } else if (is_dvo(id)) {
      keep_first(&first, dvo(s, false));
    } else if (is_dac1(id) || is_dac2(id)) {
      keep_first(&first, dac(s, false));
      if ((s.devices & (d::kAtomDeviceTvSupport | d::kAtomDeviceCvSupport)) != 0) keep_first(&first, tv(s, false));
    }
  }
  const bool digital_encoder = atom_is_dig_encoder(s.encoder_object_id) || is_pre_dig_digital(s.encoder_object_id) ||
                               is_dvo(s.encoder_object_id);
  if (digital_encoder) {
    if (s.encoder_mode == d::kAtomEncoderModeHdmi) hooks.hdmi_disable();
    if (s.encoder_mode != d::kAtomEncoderModeDpMst) {
      blocks.release(s.dig);
      s.dig = kAtomNoDig;
      s.active_device = 0;
    }
  } else {
    s.active_device = 0;
  }
  return first;
}

AtomCall AmdRadeonAtomEncoder::init(const AtomEncoderState& s) {
  AtomCall first = AtomCall::Ok;
  if (atom_is_dig_encoder(s.encoder_object_id)) keep_first(&first, transmitter(s, d::kAtomTransmitterActionInit));
  if (chip_.dce41() || chip_.dce61()) keep_first(&first, external_encoder(s, d::kExternalEncoderActionV3EncoderInit));
  return first;
}

AtomCall AmdRadeonAtomEncoder::external_ddc_setup(const AtomEncoderState& s) {
  return external_encoder(s, d::kExternalEncoderActionV3DdcSetup);
}

uint32_t AmdRadeonAtomEncoder::scratch0() const { return access_.read(AmdRadeonBios::scratch_register(chip_, 0)); }

bool AmdRadeonAtomEncoder::load_present(uint32_t b0, uint32_t devices) {
  bool present = false;
  present |= (devices & d::kAtomDeviceCrt1Support) != 0 && (b0 & d::kAtomS0Crt1Mask) != 0;
  present |= (devices & d::kAtomDeviceCrt2Support) != 0 && (b0 & d::kAtomS0Crt2Mask) != 0;
  present |= (devices & d::kAtomDeviceCvSupport) != 0 && (b0 & (d::kAtomS0CvMask | d::kAtomS0CvMaskA)) != 0;
  present |= (devices & d::kAtomDeviceTv1Support) != 0 &&
             (b0 & (d::kAtomS0Tv1Composite | d::kAtomS0Tv1CompositeA | d::kAtomS0Tv1Svideo | d::kAtomS0Tv1SvideoA)) != 0;
  return present;
}

AtomDetect AmdRadeonAtomEncoder::dac_detect(const AtomEncoderState& s, uint32_t connector_devices) {
  if ((s.devices & (d::kAtomDeviceTvSupport | d::kAtomDeviceCvSupport | d::kAtomDeviceCrtSupport)) == 0) return AtomDetect::Unknown;
  AtomRevision rev;
  if (atom_revision(runner_, cmd::kDACLoadDetection, &rev) != AtomCall::Ok) [[unlikely]] return AtomDetect::Unknown;
  using P = ps::DacLoadDetectionParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcDacType, is_dac1(s.encoder_object_id) ? d::kAtomDacA : d::kAtomDacB);
  const bool yprpb = rev.crev >= 3;
  if (connector_devices & d::kAtomDeviceCrt1Support) {
    args.put16(P::kUsDeviceID, d::kAtomDeviceCrt1Support);
  } else if (connector_devices & d::kAtomDeviceCrt2Support) {
    args.put16(P::kUsDeviceID, d::kAtomDeviceCrt2Support);
  } else if (connector_devices & d::kAtomDeviceCvSupport) {
    args.put16(P::kUsDeviceID, d::kAtomDeviceCvSupport);
    args.put8(P::kUcMisc, yprpb ? d::kDacLoadMiscYprpb : 0);
  } else if (connector_devices & d::kAtomDeviceTv1Support) {
    args.put16(P::kUsDeviceID, d::kAtomDeviceTv1Support);
    args.put8(P::kUcMisc, yprpb ? d::kDacLoadMiscYprpb : 0);
  }
  if (runner_.run(cmd::kDACLoadDetection, args) != AtomCall::Ok) [[unlikely]] return AtomDetect::Unknown;
  return load_present(scratch0(), connector_devices) ? AtomDetect::Connected : AtomDetect::Disconnected;
}

AtomDetect AmdRadeonAtomEncoder::bridge_detect(const AtomEncoderState& s, uint32_t connector_devices) {
  if (!chip_.dce4() || s.ext_encoder_enum == 0 || (connector_devices & d::kAtomDeviceCrtSupport) == 0) return AtomDetect::Unknown;
  if (external_encoder(s, d::kExternalEncoderActionV3DacloadDetection) != AtomCall::Ok) [[unlikely]] return AtomDetect::Unknown;
  return load_present(scratch0(), connector_devices) ? AtomDetect::Connected : AtomDetect::Disconnected;
}

// ---- DP training tables

bool AmdRadeonAtomDpTables::dig_encoder_command(uint8_t command) { return encoder_.dig_encoder(state_, command) == AtomCall::Ok; }

bool AmdRadeonAtomDpTables::encoder_service(DpServiceAction action, uint32_t link_rate, uint32_t lanes, uint8_t pattern) {
  // The trainer's link is the state's; a different one is a caller error.
  if (link_rate != state_.dp_rate_khz || lanes != state_.dp_lanes) [[unlikely]] return false;
  const uint8_t code = action == DpServiceAction::TrainingStart      ? dp_service::kTrainingStart
                       : action == DpServiceAction::TrainingComplete ? dp_service::kTrainingComplete
                                                                     : dp_service::kTrainingPatternSel;
  return encoder_.dp_encoder_service(state_, code, action == DpServiceAction::PatternSelect ? pattern : 0) == AtomCall::Ok;
}

bool AmdRadeonAtomDpTables::transmitter_vsemph(uint8_t lane, uint8_t lane_set) {
  return encoder_.transmitter(state_, atom::def::kAtomTransmitterActionSetupVsemph, lane, lane_set) == AtomCall::Ok;
}

}  // namespace hardware::amd_radeon
