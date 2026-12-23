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

// Host test of AmdAtomEncoder (docs/Hardware/AMD/AtomBios.md 12.10): the parameter space of DIGxEncoderControl crev 1-5, TransmitterControl
// crev 1-6 (UNIPHY and LVTMA), ExternalEncoderControl 1.x/2.1/2.3, SelectCRTC_Source 1-3, the DAC tables and DVOOutputControl as the tables
// see it (each fake table writes its index to a marker register, then copies its first four PS dwords to registers 0x100..), every value a
// revision cannot carry, missing, failing and unknown-revision tables, the eDP HPD poll, the connection bits, and the order of the enable
// and disable sequences.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEcho = 0x100;
constexpr uint32_t kMarker = 0x300;
constexpr uint32_t kHookMarker = 0x301;
const std::vector<uint8_t> kFailing = {0xFF};

std::vector<uint8_t> echo_table(uint8_t index) {
  std::vector<uint8_t> code = {kMove + kDReg, attr(kSImm), lo(kMarker), hi(kMarker), index, 0, 0, 0};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  code.push_back(kEot);
  return code;
}

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  void table(uint8_t index, uint8_t frev, uint8_t crev) { (void)builder.command(index, echo_table(index), 0, 32, frev, crev); }
  void failing(uint8_t index, uint8_t frev, uint8_t crev) { (void)builder.command(index, kFailing, 0, 32, frev, crev); }
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
  uint32_t in(uint32_t dword) { return host.regs.count(kEcho + dword) ? host.regs[kEcho + dword] : 0xDEADBEEF; }
  uint32_t ran() { return host.regs.count(kMarker) ? host.regs[kMarker] : 0xDEADBEEF; }
  void reset() {
    host.regs.clear();
    host.log.clear();
  }
};

// --- helpers ---------------------------------------------------------------------------------------------------------------------------

void test_modes() {
  CHECK(select_encoder_mode(AtomSinkKind::DisplayPort, false, false) == 0);
  CHECK(select_encoder_mode(AtomSinkKind::Edp, true, true) == 0);
  CHECK(select_encoder_mode(AtomSinkKind::DpBridge, false, false) == 0);
  CHECK(select_encoder_mode(AtomSinkKind::Dvo, false, false) == 0x10);
  CHECK(select_encoder_mode(AtomSinkKind::Lvds, false, false) == 1);
  CHECK(select_encoder_mode(AtomSinkKind::Vga, false, false) == 0xF);
  CHECK(select_encoder_mode(AtomSinkKind::DviAnalog, false, false) == 0xF);
  CHECK(select_encoder_mode(AtomSinkKind::Tv, false, false) == 0xD);
  CHECK(select_encoder_mode(AtomSinkKind::DviDigital, true, true) == 3);
  CHECK(select_encoder_mode(AtomSinkKind::DviDigital, true, false) == 2);   // HDMI sink without audio: DVI
  CHECK(select_encoder_mode(AtomSinkKind::DviDigital, false, true) == 2);

  CHECK(is_dual_link(2, 165001, true) && !is_dual_link(2, 165000, true) && !is_dual_link(2, 300000, false) && !is_dual_link(3, 300000, true));
  CHECK(link_lane_count(0, false, 2) == 2 && link_lane_count(5, true, 1) == 1 && link_lane_count(2, true, 0) == 8 && link_lane_count(1, false, 0) == 4);

  uint8_t code = 0xEE;
  CHECK(bpc_code(0, &code) && code == 0);
  CHECK(bpc_code(6, &code) && code == 1);
  CHECK(bpc_code(8, &code) && code == 2);
  CHECK(bpc_code(10, &code) && code == 3);
  CHECK(bpc_code(12, &code) && code == 4);
  CHECK(bpc_code(16, &code) && code == 5);
  CHECK(!bpc_code(7, &code) && !bpc_code(14, &code));
  CHECK(hdmi_deep_colour_khz(148500, 8) == 148500 && hdmi_deep_colour_khz(148500, 10) == 185625 && hdmi_deep_colour_khz(148500, 12) == 222750 &&
        hdmi_deep_colour_khz(148500, 16) == 297000);

  AtomPhyLink link;
  const AtomPhy expect_phy[7] = {AtomPhy::Uniphy0, AtomPhy::Uniphy0, AtomPhy::Uniphy1, AtomPhy::Uniphy1, AtomPhy::Uniphy2, AtomPhy::Uniphy2, AtomPhy::Uniphy3};
  for (uint8_t dig = 0; dig < 7; ++dig) {
    CHECK(dce6_dig_phy(dig, &link) && link.phy == expect_phy[dig] && link.link_b == ((dig & 1) != 0));
  }
  CHECK(!dce6_dig_phy(7, &link));
  uint8_t id = 0xEE;
  CHECK(phy_id({AtomPhy::Uniphy0, false}, &id) && id == 0);
  CHECK(phy_id({AtomPhy::Uniphy0, true}, &id) && id == 1);
  CHECK(phy_id({AtomPhy::Uniphy1, false}, &id) && id == 2);
  CHECK(phy_id({AtomPhy::Uniphy1, true}, &id) && id == 3);
  CHECK(phy_id({AtomPhy::Uniphy2, false}, &id) && id == 4);
  CHECK(phy_id({AtomPhy::Uniphy2, true}, &id) && id == 5);
  CHECK(phy_id({AtomPhy::Uniphy3, false}, &id) && id == 6);
  CHECK(!phy_id({AtomPhy::Uniphy3, true}, &id) && !phy_id({AtomPhy::Lvtma, false}, &id));

  CHECK(asic_dig_encoder_id(0) == 3 && asic_dig_encoder_id(1) == 9 && asic_dig_encoder_id(2) == 0xA && asic_dig_encoder_id(6) == 0xE &&
        asic_dig_encoder_id(7) == 0xFF);
}

// --- DIGxEncoderControl ----------------------------------------------------------------------------------------------------------------

AtomDigEncoderArgs dp_encoder() {
  AtomDigEncoderArgs a;
  a.action = legacy::ATOM_ENCODER_CMD_SETUP;
  a.pixel_clock_khz = 148500;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  a.lanes = 4;
  a.dp_link_rate_khz = 270000;
  a.dig = 3;
  a.bpc = 10;
  return a;
}

void test_dig_encoder_v1_v2() {
  for (uint8_t crev : {1, 2}) {
    Rig rig;
    rig.table(command::kDIGxEncoderControl, 1, crev);
    CHECK(rig.open());
    AtomDigEncoderArgs a = dp_encoder();
    a.phy = {AtomPhy::Uniphy2, true};
    AtomRun run;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a, &run) == AtomError::None && run.ok());
    // config = TRANSMITTER3 (0x10) | LINKB (0x4) | 2.70 Gb/s (0x1): the rate bit survives the transmitter select (section 16).
    CHECK(rig.in(0) == (14850u | (0x15u << 16) | (0x0Fu << 24)) && rig.in(1) == (0u | (4u << 8)));
    a.phy = {AtomPhy::Uniphy0, false};
    a.dp_link_rate_khz = 162000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (14850u | (0x00u << 16) | (0x0Fu << 24)));
    a.phy = {AtomPhy::Uniphy1, false};
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && ((rig.in(0) >> 16) & 0xFF) == 0x08);
    a.phy = {AtomPhy::Lvtma, true};
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && ((rig.in(0) >> 16) & 0xFF) == 0x0C);
    // SETUP_PANEL_MODE puts the panel mode where the encoder mode goes.
    a.action = legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE;
    a.panel_mode = legacy::DP_PANEL_MODE_INTERNAL_DP1_MODE;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && (rig.in(1) & 0xFF) == 0x11);
    // TMDS ignores the link rate.
    a = dp_encoder();
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_DVI;
    a.dp_link_rate_khz = 540000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && ((rig.in(0) >> 16) & 1) == 0);
    // What the layout cannot carry.
    rig.reset();
    a = dp_encoder();
    a.dp_link_rate_khz = 540000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = dp_encoder();
    a.phy = {AtomPhy::Uniphy3, false};
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = dp_encoder();
    a.pixel_clock_khz = 655360;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument && rig.host.log.empty());
  }
}

void test_dig_encoder_v3_v4() {
  {
    Rig rig;
    rig.table(command::kDIGxEncoderControl, 1, 3);
    CHECK(rig.open());
    AtomDigEncoderArgs a = dp_encoder();
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None);
    // config = rate bit | DIG 3 << 4; mode DP, 4 lanes, PANEL_10BIT_PER_COLOR.
    CHECK(rig.in(0) == (14850u | (0x31u << 16) | (0x0Fu << 24)) && rig.in(1) == (0u | (4u << 8) | (3u << 16)));
    a.bpc = 9;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = dp_encoder();
    a.dp_link_rate_khz = 324000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kDIGxEncoderControl, 1, 4);
    CHECK(rig.open());
    AtomDigEncoderArgs a = dp_encoder();
    a.hpd_pin = 2;
    const uint32_t rates[4] = {162000, 270000, 540000, 324000};
    for (uint32_t code = 0; code < 4; ++code) {
      a.dp_link_rate_khz = rates[code];
      CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None);
      CHECK(rig.in(0) == (14850u | ((0x30u | code) << 16) | (0x0Fu << 24)));
      CHECK(rig.in(1) == (0u | (4u << 8) | (3u << 16) | (3u << 24)));   // HPD pin 2 -> 3
    }
    a.hpd_pin = kNoHpd;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && (rig.in(1) >> 24) == 0);
    a.hpd_pin = 6;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = dp_encoder();
    a.dp_link_rate_khz = 810000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a.dig = 8;
    a.dp_link_rate_khz = 270000;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
}

void test_dig_encoder_v5() {
  Rig rig;
  rig.table(command::kDIGxEncoderControl, 1, 5);
  CHECK(rig.open());
  AtomDigEncoderArgs a = dp_encoder();
  a.action = legacy::ATOM_ENCODER_CMD_STREAM_SETUP;
  a.dp_link_rate_khz = 540000;
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None);
  // DIG 3, STREAM_SETUP, DP, 4 lanes; pixel clock / 10; bpc 3, 540000 / 27000 = 20.
  CHECK(rig.in(0) == (3u | (0x0Fu << 8) | (0u << 16) | (4u << 24)) && rig.in(1) == 14850u && rig.in(2) == (3u | (20u << 8)));
  // HDMI 12 bpc: the clock x 3/2; no link rate.
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
  a.bpc = 12;
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(1) == 22275u && rig.in(2) == 4u);
  // Panel mode.
  a.action = legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE;
  a.panel_mode = legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE;
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (3u | (0x10u << 8) | (1u << 16)) && rig.in(1) == 0);
  // Generic commands carry only the DIG and the action.
  const uint8_t actions[] = {legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_START, legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN4,
                             legacy::ATOM_ENCODER_CMD_DP_VIDEO_ON, legacy::ATOM_ENABLE};
  for (const uint8_t action : actions) {
    a.action = action;
    CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (3u | (uint32_t{action} << 8)) && rig.in(1) == 0);
  }
  a.action = legacy::ATOM_ENCODER_CMD_LINK_SETUP;
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  a = dp_encoder();
  a.action = legacy::ATOM_ENCODER_CMD_STREAM_SETUP;
  a.dp_link_rate_khz = 100000;   // not a multiple of 27000
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  a.dp_link_rate_khz = 0;
  CHECK(dig_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
}

void test_dig_encoder_failures() {
  {
    Rig rig;
    rig.table(command::kDIGxEncoderControl, 1, 6);
    CHECK(rig.open());
    CHECK(dig_encoder_control(*rig.interp, rig.image, dp_encoder()) == AtomError::BadRevision && rig.host.log.empty());
  }
  {
    Rig rig;
    rig.table(command::kDIGxEncoderControl, 2, 1);
    CHECK(rig.open());
    CHECK(dig_encoder_control(*rig.interp, rig.image, dp_encoder()) == AtomError::BadRevision);
  }
  {
    Rig rig;
    rig.failing(command::kDIGxEncoderControl, 1, 4);
    CHECK(rig.open());
    AtomRun run;
    CHECK(dig_encoder_control(*rig.interp, rig.image, dp_encoder(), &run) == AtomError::InvalidOpcode && run.error == AtomError::InvalidOpcode);
  }
  {
    Rig rig;
    CHECK(rig.open());
    CHECK(dig_encoder_control(*rig.interp, rig.image, dp_encoder()) == AtomError::TableMissing);
    AmdAtomInterpreter cold(rig.image, rig.host, rig.time, rig.arena);
    CHECK(dig_encoder_control(cold, rig.image, dp_encoder()) == AtomError::NotOpen);
  }
}

// --- TransmitterControl ----------------------------------------------------------------------------------------------------------------

AtomTransmitterArgs tmds_transmitter() {
  AtomTransmitterArgs a;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_ENABLE;
  a.phy = {AtomPhy::Uniphy1, true};
  a.dig = 1;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DVI;
  a.pixel_clock_khz = 268500;
  a.dual_link = true;
  a.coherent = true;
  a.pll = 1;
  a.connector_id = 0x0C;
  a.hpd_pin = 0;
  return a;
}

AtomTransmitterArgs dp_transmitter() {
  AtomTransmitterArgs a = tmds_transmitter();
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  a.dp_link_rate_khz = 270000;
  a.dp_lanes = 2;
  a.dual_link = false;
  a.coherent = false;
  return a;
}

void test_transmitter_v1() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 1);
  CHECK(rig.open());
  AtomTransmitterArgs a = tmds_transmitter();
  CHECK(dig_encoder_control(*rig.interp, rig.image, dp_encoder()) == AtomError::TableMissing);
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.ran() == command::kUNIPHYTransmitterControl);
  // Half the pixel clock / 10; config = PPLL | DIG2 (0x8) | LINKB (0x4) | COHERENT (0x2) | 8LANE (0x1).
  CHECK(rig.in(0) == (13425u | (0x0Fu << 16) | (1u << 24)));
  a = dp_transmitter();
  a.phy.link_b = false;
  a.dig = 0;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (27000u | (0x02u << 16) | (1u << 24)));
  a.action = legacy::ATOM_TRANSMITTER_ACTION_INIT;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (0x0Cu | (0x02u << 16) | (7u << 24)));
  a.action = legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
  a.lane_select = 2;
  a.lane_set = 0x1A;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (2u | (0x1Au << 8) | (0x02u << 16) | (0x0Bu << 24)));
  a = tmds_transmitter();
  a.dig = 2;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  // LVTMA has its own table, missing here.
  a = tmds_transmitter();
  a.phy = {AtomPhy::Lvtma, false};
  a.dig = 0;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::TableMissing);
}

void test_transmitter_v2() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 2);
  rig.table(command::kLVTMATransmitterControl, 1, 2);
  CHECK(rig.open());
  AtomTransmitterArgs a = tmds_transmitter();
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
  // dual (0x1) | coherent (0x2) | link B (0x4) | DIG2 (0x8) | UNIPHY1 (1 << 6).
  CHECK(rig.in(0) == (13425u | (0x4Fu << 16) | (1u << 24)) && rig.ran() == command::kUNIPHYTransmitterControl);
  a = dp_transmitter();
  a.phy = {AtomPhy::Uniphy2, false};
  a.dig = 0;
  // coherent | DP connector (0x10) | UNIPHY2 (2 << 6).
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (27000u | (0x92u << 16) | (1u << 24)));
  a.phy = {AtomPhy::Lvtma, false};
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.ran() == command::kLVTMATransmitterControl &&
        rig.in(0) == (27000u | (0x12u << 16) | (1u << 24)));
  a.phy = {AtomPhy::Uniphy3, false};
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
}

void test_transmitter_v3_v4() {
  for (uint8_t crev : {3, 4}) {
    Rig rig;
    rig.table(command::kUNIPHYTransmitterControl, 1, crev);
    CHECK(rig.open());
    AtomTransmitterArgs a = tmds_transmitter();
    a.dig = 3;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
    // dual | coherent | link B | DIG 3 & 1 (0x8) | PLL 1 << 4 | UNIPHY1 << 6; 8 lanes.
    CHECK(rig.in(0) == (13425u | (0x5Fu << 16) | (1u << 24)) && (rig.in(1) & 0xFF) == 8);
    a = dp_transmitter();
    a.phy.link_b = false;
    a.dig = 0;
    a.pll = 0;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
    // crev 3: the PLL (0) without an external clock; crev 4: DCPLL (2).
    const uint32_t ref = crev == 3 ? 0 : 2;
    CHECK(rig.in(0) == (27000u | ((0x42u | (ref << 4)) << 16) | (1u << 24)) && (rig.in(1) & 0xFF) == 2);
    a.dp_external_clock = true;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
    const uint32_t ext = crev == 3 ? 2 : 3;
    CHECK(((rig.in(0) >> 20) & 3) == ext);
    // TMDS with an external DP clock still uses the PLL.
    a = tmds_transmitter();
    a.dp_external_clock = true;
    a.pll = 2;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && ((rig.in(0) >> 20) & 3) == 2);
    a.pll = 4;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    // A clock that does not fit u16 x 10 kHz.
    a = tmds_transmitter();
    a.dual_link = false;
    a.pixel_clock_khz = 700000;
    CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
}

void test_transmitter_v5() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 5);
  CHECK(rig.open());
  AtomTransmitterArgs a = dp_transmitter();
  a.dig = 4;
  a.hpd_pin = 3;
  a.dp_external_clock = true;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
  // sym clock 27000, PHY D (3), ENABLE; lanes 2, connector 0x0C, DIG mode DP, config coherent | ext (3 << 2) | HPD 4 << 4.
  CHECK(rig.in(0) == (27000u | (3u << 16) | (1u << 24)) && rig.in(1) == (2u | (0x0Cu << 8) | (0u << 16) | ((0x2u | 0xCu | 0x40u) << 24)));
  CHECK(rig.in(2) == (0x10u | (0u << 8)));
  a.action = legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
  a.lane_set = 0x09;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(2) == (0x10u | (0x09u << 8)) && (rig.in(0) >> 24) == 0x0B);
  a = tmds_transmitter();
  a.hpd_pin = kNoHpd;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
  // half clock, PHY D, 8 lanes, DVI, coherent | PLL 1 << 2, no HPD; 1 << DIG 1.
  CHECK(rig.in(0) == (13425u | (3u << 16) | (1u << 24)) && rig.in(1) == (8u | (0x0Cu << 8) | (2u << 16) | ((0x2u | 0x4u) << 24)) && rig.in(2) == 2u);
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_LVDS;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && ((rig.in(1) >> 16) & 0xFF) == 1);
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_CRT;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  a = tmds_transmitter();
  a.phy = {AtomPhy::Lvtma, false};
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::TableMissing);   // LVTMA: the other table
  a = tmds_transmitter();
  a.phy = {AtomPhy::Uniphy3, true};
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  a = tmds_transmitter();
  a.hpd_pin = 6;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
}

void test_transmitter_v6() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 6);
  CHECK(rig.open());
  AtomTransmitterArgs a = tmds_transmitter();
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
  a.dual_link = false;
  a.pixel_clock_khz = 594000;
  a.dig = 5;
  a.hpd_pin = 5;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None);
  // PHY D, ENABLE, HDMI, 4 lanes; u32 symbol clock 59400; HPD 6, 1 << 5, connector.
  CHECK(rig.in(0) == (3u | (1u << 8) | (3u << 16) | (4u << 24)) && rig.in(1) == 59400u && rig.in(2) == (6u | (0x20u << 8) | (0x0Cu << 16)));
  a.dc_convention = true;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(2) == (6u | (0x0Cu << 16)));
  a.action = legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
  a.lane_set = 0x12;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  a.dp_lanes = 4;
  a.dp_link_rate_khz = 810000;
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (3u | (0x0Bu << 8) | (0x12u << 16) | (4u << 24)) &&
        rig.in(1) == 81000u);
  a.action = legacy::ATOM_TRANSMITTER_ACTION_ENABLE;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_LVDS;   // not a V6 DIG mode
  CHECK(transmitter_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
}

void test_transmitter_revisions() {
  for (uint8_t crev : {0, 7}) {
    Rig rig;
    rig.table(command::kUNIPHYTransmitterControl, 1, crev);
    CHECK(rig.open());
    CHECK(transmitter_control(*rig.interp, rig.image, tmds_transmitter()) == AtomError::BadRevision && rig.host.log.empty());
  }
  Rig rig;
  rig.failing(command::kUNIPHYTransmitterControl, 1, 5);
  CHECK(rig.open());
  CHECK(transmitter_control(*rig.interp, rig.image, tmds_transmitter()) == AtomError::InvalidOpcode);
  CHECK(init_transmitter(*rig.interp, rig.image, tmds_transmitter()) == AtomError::InvalidOpcode);
}

// --- eDP power ---------------------------------------------------------------------------------------------------------------------------

struct FakeHpd final : IAtomHpdSense {
  uint32_t polls = 0, assert_after = 0;
  bool never = false;
  bool hpd_asserted() override { return !never && polls++ >= assert_after; }
};

void test_edp_power() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 4);
  CHECK(rig.open());
  AtomTransmitterArgs a = dp_transmitter();
  a.lane_set = 0x33;
  FakeHpd hpd;
  hpd.assert_after = 25;
  const uint64_t start = rig.time.now_us();
  CHECK(edp_panel_power_on(*rig.interp, rig.image, a, hpd, rig.time) == AtomError::None);
  CHECK((rig.in(0) >> 24) == legacy::ATOM_TRANSMITTER_ACTION_POWER_ON && rig.time.now_us() - start == 25000);
  FakeHpd dead;
  dead.never = true;
  const uint64_t t0 = rig.time.now_us();
  CHECK(edp_panel_power_on(*rig.interp, rig.image, a, dead, rig.time) == AtomError::Timeout && rig.time.now_us() - t0 == 300000);
  CHECK(edp_panel_power_off(*rig.interp, rig.image, a) == AtomError::None && (rig.in(0) >> 24) == legacy::ATOM_TRANSMITTER_ACTION_POWER_OFF);
  // A failing table: no poll.
  Rig bad;
  bad.failing(command::kUNIPHYTransmitterControl, 1, 4);
  CHECK(bad.open());
  FakeHpd never_polled;
  CHECK(edp_panel_power_on(*bad.interp, bad.image, a, never_polled, bad.time) == AtomError::InvalidOpcode && never_polled.polls == 0);
}

void test_backlight() {
  Rig rig;
  rig.table(command::kUNIPHYTransmitterControl, 1, 3);
  CHECK(rig.open());
  constexpr uint32_t kScratch = 0x20;
  rig.host.regs[kScratch + 2] = 0x00FF00FFu;
  AtomTransmitterArgs a = tmds_transmitter();
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_LVDS;
  a.dual_link = false;
  a.lane_set = 0x55;
  CHECK(set_backlight_level(*rig.interp, rig.host, rig.image, kScratch, a, 0x80) == AtomError::None);
  // The level in BIOS_SCRATCH_2 bits 15:8 first, then BL_BRIGHTNESS_CONTROL, then LCD_BLON.
  std::vector<uint32_t> order;
  for (const auto& access : rig.host.log) {
    if (access.kind != 'w') continue;
    if (access.index == kScratch + 2) order.push_back(0xB000u | ((access.value >> 8) & 0xFF));
    if (access.index == kEcho) order.push_back(access.value >> 24);
  }
  CHECK(order == (std::vector<uint32_t>{0xB080, legacy::ATOM_TRANSMITTER_ACTION_BL_BRIGHTNESS_CONTROL, legacy::ATOM_TRANSMITTER_ACTION_LCD_BLON}));
  CHECK(rig.host.regs[kScratch + 2] == 0x00FF80FFu);
  rig.reset();
  rig.host.regs[kScratch + 2] = 0x00FF80FFu;
  CHECK(set_backlight_level(*rig.interp, rig.host, rig.image, kScratch, a, 0) == AtomError::None && rig.host.regs[kScratch + 2] == 0x00FF00FFu);
  CHECK((rig.in(0) >> 24) == legacy::ATOM_TRANSMITTER_ACTION_LCD_BLOFF && rig.in(0) != 0xDEADBEEF);
  // A failing table: no LCD_BLON after the brightness control.
  Rig bad;
  bad.failing(command::kUNIPHYTransmitterControl, 1, 3);
  CHECK(bad.open());
  CHECK(set_backlight_level(*bad.interp, bad.host, bad.image, kScratch, a, 0x40) == AtomError::InvalidOpcode);
  AmdAtomInterpreter cold(rig.image, rig.host, rig.time, rig.arena);
  CHECK(set_backlight_level(cold, rig.host, rig.image, kScratch, a, 0x40) == AtomError::NotOpen);
}

// --- ExternalEncoderControl ------------------------------------------------------------------------------------------------------------

AtomExternalEncoderArgs bridge() {
  AtomExternalEncoderArgs a;
  a.action = legacy::EXTERNAL_ENCODER_ACTION_V3_ENCODER_SETUP;
  a.pixel_clock_khz = 108000;
  a.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  a.dp_link_rate_khz = 270000;
  a.lanes = 2;
  a.bpc = 8;
  a.encoder_enum = 2;
  a.connector_id = 0x13;
  return a;
}

void test_external_encoder() {
  {
    Rig rig;
    rig.table(command::kExternalEncoderControl, 1, 1);
    CHECK(rig.open());
    CHECK(external_encoder_control(*rig.interp, rig.image, bridge()) == AtomError::None && rig.in(0) == 0 && rig.in(1) == 0);
  }
  for (uint8_t crev : {1, 2}) {
    Rig rig;
    rig.table(command::kExternalEncoderControl, 2, crev);
    CHECK(rig.open());
    AtomExternalEncoderArgs a = bridge();
    a.action = legacy::ATOM_ENABLE;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::None);
    CHECK(rig.in(0) == (10800u | (1u << 16) | (1u << 24)) && rig.in(1) == (0u | (2u << 8)));
    a.dp_link_rate_khz = 540000;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  {
    Rig rig;
    rig.table(command::kExternalEncoderControl, 2, 3);
    CHECK(rig.open());
    AtomExternalEncoderArgs a = bridge();
    a.dp_link_rate_khz = 540000;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::None);
    // config = 5.40 (2) | ENCODER2 (0x10); mode DP, 2 lanes, 8 bpc code 2.
    CHECK(rig.in(0) == (10800u | (0x12u << 16) | (0x0Fu << 24)) && rig.in(1) == (0u | (2u << 8) | (2u << 16)));
    CHECK(init_external_encoder(*rig.interp, rig.image, a) == AtomError::None && rig.in(0) == (0x13u | (0x12u << 16) | (0x07u << 24)));
    a.encoder_enum = 4;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a.encoder_enum = 0;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = bridge();
    a.dp_link_rate_khz = 324000;   // 2.3 has no 3.24 code
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
    a = bridge();
    a.bpc = 11;
    CHECK(external_encoder_control(*rig.interp, rig.image, a) == AtomError::BadArgument);
  }
  for (uint8_t crev : {0, 4}) {
    Rig rig;
    rig.table(command::kExternalEncoderControl, 2, crev);
    CHECK(rig.open());
    CHECK(external_encoder_control(*rig.interp, rig.image, bridge()) == AtomError::BadRevision);
  }
  Rig rig;
  rig.table(command::kExternalEncoderControl, 3, 1);
  CHECK(rig.open());
  CHECK(external_encoder_control(*rig.interp, rig.image, bridge()) == AtomError::BadRevision);
}

// --- SelectCRTC_Source, DACs, DVO --------------------------------------------------------------------------------------------------------

void test_crtc_source() {
  for (uint8_t crev : {1, 2, 3}) {
    Rig rig;
    rig.table(command::kSelectCRTC_Source, 1, crev);
    CHECK(rig.open());
    AtomCrtcSourceArgs a;
    a.crtc = 1;
    a.device_index = legacy::ATOM_DEVICE_DFP2_INDEX;
    a.encoder_id = asic_dig_encoder_id(2);
    a.encoder_mode = legacy::ATOM_ENCODER_MODE_HDMI;
    a.bpc = 12;
    CHECK(select_crtc_source(*rig.interp, rig.image, a) == AtomError::None);
    if (crev == 1) CHECK(rig.in(0) == (1u | (7u << 8)));
    if (crev == 2) CHECK(rig.in(0) == (1u | (0xAu << 8) | (3u << 16)));
    if (crev == 3) CHECK(rig.in(0) == (1u | (0xAu << 8) | (3u << 16) | (4u << 24)));
    a.device_index = 16;
    a.bpc = 5;
    CHECK(select_crtc_source(*rig.interp, rig.image, a) == (crev == 2 ? AtomError::None : AtomError::BadArgument));
  }
  Rig rig;
  rig.table(command::kSelectCRTC_Source, 1, 4);
  CHECK(rig.open());
  CHECK(select_crtc_source(*rig.interp, rig.image, AtomCrtcSourceArgs()) == AtomError::BadRevision);
}

void test_dacs() {
  Rig rig;
  rig.table(command::kDAC1EncoderControl, 1, 1);
  rig.table(command::kDAC2EncoderControl, 1, 1);
  rig.table(command::kDAC_LoadDetection, 1, 3);
  rig.table(command::kDVOOutputControl, 1, 1);
  CHECK(rig.open());
  CHECK(dac_encoder_control(*rig.interp, rig.image, AtomDac::A, true, 25175, AtomDacStandard::Ps2) == AtomError::None &&
        rig.ran() == command::kDAC1EncoderControl && rig.in(0) == (2517u | (1u << 16) | (1u << 24)));
  CHECK(dac_encoder_control(*rig.interp, rig.image, AtomDac::B, false, 13500, AtomDacStandard::Ntsc) == AtomError::None &&
        rig.ran() == command::kDAC2EncoderControl && rig.in(0) == (1350u | (3u << 16)));
  CHECK(dac_encoder_control(*rig.interp, rig.image, AtomDac::A, true, 700000, AtomDacStandard::Ps2) == AtomError::BadArgument);
  CHECK(dac_load_detection(*rig.interp, rig.image, AtomDac::B, legacy::ATOM_DEVICE_TV1_SUPPORT) == AtomError::None &&
        rig.in(0) == (4u | (1u << 16) | (1u << 24)));
  CHECK(dac_load_detection(*rig.interp, rig.image, AtomDac::A, legacy::ATOM_DEVICE_CV_SUPPORT) == AtomError::None &&
        rig.in(0) == (0x100u | (0u << 16) | (1u << 24)));
  CHECK(dac_load_detection(*rig.interp, rig.image, AtomDac::A, legacy::ATOM_DEVICE_CRT1_SUPPORT) == AtomError::None && rig.in(0) == 1u);
  CHECK(dac_load_detection(*rig.interp, rig.image, AtomDac::A, legacy::ATOM_DEVICE_DFP1_SUPPORT) == AtomError::BadArgument);
  CHECK(dvo_output_control(*rig.interp, rig.image, true) == AtomError::None && rig.in(0) == 1u && rig.ran() == command::kDVOOutputControl);
  CHECK(dvo_output_control(*rig.interp, rig.image, false) == AtomError::None && rig.in(0) == 0u);
  // crev 2 of the load detection: no YPrPb flag.
  Rig old;
  old.table(command::kDAC_LoadDetection, 1, 2);
  CHECK(old.open());
  CHECK(dac_load_detection(*old.interp, old.image, AtomDac::B, legacy::ATOM_DEVICE_TV1_SUPPORT) == AtomError::None && old.in(0) == (4u | (1u << 16)));
  CHECK(dvo_output_control(*old.interp, old.image, true) == AtomError::TableMissing);

  // The BIOS_SCRATCH_0 result.
  FakeAtomHost host;
  constexpr uint32_t kBase = 0x5C9;
  host.regs[kBase] = legacy::ATOM_S0_CRT1_COLOR | legacy::ATOM_S0_TV1_SVIDEO_A | legacy::ATOM_S0_CV_DIN;
  CHECK(load_detection_result(host, kBase, legacy::ATOM_DEVICE_CRT1_SUPPORT).connected);
  CHECK(!load_detection_result(host, kBase, legacy::ATOM_DEVICE_CRT2_SUPPORT).connected);
  CHECK(load_detection_result(host, kBase, legacy::ATOM_DEVICE_CV_SUPPORT).connected);
  const AtomLoadResult tv = load_detection_result(host, kBase, legacy::ATOM_DEVICE_TV1_SUPPORT);
  CHECK(tv.connected && tv.svideo && !tv.composite);
  host.regs[kBase] = legacy::ATOM_S0_TV1_COMPOSITE | legacy::ATOM_S0_CRT2_MONO;
  const AtomLoadResult tv2 = load_detection_result(host, kBase, legacy::ATOM_DEVICE_TV1_SUPPORT);
  CHECK(tv2.connected && tv2.composite && !tv2.svideo && load_detection_result(host, kBase, legacy::ATOM_DEVICE_CRT2_SUPPORT).connected);
  CHECK(!load_detection_result(host, kBase, legacy::ATOM_DEVICE_CV_SUPPORT).connected);
  CHECK(!load_detection_result(host, kBase, legacy::ATOM_DEVICE_DFP1_SUPPORT).connected);
}

void test_device_scratch() {
  FakeAtomHost host;
  constexpr uint32_t kBase = 0x10;
  host.regs[kBase + 6] = 0xFFFF0000u;
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_DFP3_INDEX, true, true));
  CHECK(host.regs[kBase] == legacy::ATOM_S0_DFP3 && host.regs[kBase + 3] == legacy::ATOM_S3_DFP3_ACTIVE &&
        host.regs[kBase + 6] == (0xFFFF0000u & ~legacy::ATOM_S6_ACC_REQ_DFP3));
  // Again: nothing changes, nothing is written.
  host.log.clear();
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_DFP3_INDEX, true, true));
  for (const auto& access : host.log) CHECK(access.kind == 'r');
  // CRT1 connected sets the colour bit; disconnecting clears both CRT1 bits; inactive clears the S3 bit.
  host.regs[kBase] |= legacy::ATOM_S0_CRT1_MONO;
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_CRT1_INDEX, true, false));
  CHECK((host.regs[kBase] & legacy::ATOM_S0_CRT1_MASK) == legacy::ATOM_S0_CRT1_COLOR && (host.regs[kBase + 3] & 1) == 0);
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_CRT1_INDEX, false, false) && (host.regs[kBase] & legacy::ATOM_S0_CRT1_MASK) == 0);
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_DFP3_INDEX, false, false) && host.regs[kBase] == 0 && host.regs[kBase + 3] == 0);
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_TV1_INDEX, true, true) && host.regs[kBase] == legacy::ATOM_S0_TV1_COMPOSITE &&
        host.regs[kBase + 3] == legacy::ATOM_S3_TV1_ACTIVE && (host.regs[kBase + 6] & legacy::ATOM_S6_ACC_REQ_TV1) == 0);
  host.regs[kBase] |= legacy::ATOM_S0_TV1_SVIDEO_A;
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_TV1_INDEX, false, false) && host.regs[kBase] == 0);
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_CV_INDEX, true, true) && host.regs[kBase] == legacy::ATOM_S0_CV &&
        host.regs[kBase + 3] == legacy::ATOM_S3_CV_ACTIVE);
  CHECK(set_device_scratch(host, kBase, legacy::ATOM_DEVICE_LCD2_INDEX, true, false) && (host.regs[kBase] & legacy::ATOM_S0_LCD2) != 0);
  CHECK(!set_device_scratch(host, kBase, 12, true, true));
}

// --- Sequences ---------------------------------------------------------------------------------------------------------------------------

struct Hooks final : IAtomDigOutputHooks {
  FakeAtomHost* host = nullptr;
  AtomError train = AtomError::None, power_down = AtomError::None;
  AtomError train_dp_link() override {
    host->write_register(kHookMarker, 1);
    return train;
  }
  void restore_backlight() override { host->write_register(kHookMarker, 2); }
  void backlight_off() override { host->write_register(kHookMarker, 3); }
  AtomError dp_sink_power_down() override {
    host->write_register(kHookMarker, 4);
    return power_down;
  }
};

// The table runs and hooks in order: table index << 8 | action byte (byte 3 of dword 0), or 0xF000 | hook.
std::vector<uint32_t> steps(const FakeAtomHost& host) {
  std::vector<uint32_t> out;
  uint32_t table = 0;
  for (const auto& a : host.log) {
    if (a.kind != 'w') continue;
    if (a.index == kMarker) table = a.value;
    if (a.index == kEcho) out.push_back((table << 8) | (a.value >> 24));
    if (a.index == kHookMarker) out.push_back(0xF000u | a.value);
  }
  return out;
}

void test_sequences() {
  Rig rig;
  rig.table(command::kDIGxEncoderControl, 1, 4);
  rig.table(command::kUNIPHYTransmitterControl, 1, 5);
  rig.table(command::kExternalEncoderControl, 2, 3);
  CHECK(rig.open());
  AtomDigOutput out;
  out.encoder = dp_encoder();
  out.transmitter = dp_transmitter();
  out.dp = out.edp = out.lcd = out.external = true;
  out.external_encoder = bridge();
  Hooks hooks;
  hooks.host = &rig.host;
  FakeHpd hpd;
  hpd.assert_after = 3;
  CHECK(enable_dig_output(*rig.interp, rig.image, out, hooks, hpd, rig.time) == AtomError::None);
  const uint32_t enc = command::kDIGxEncoderControl << 8, tx = command::kUNIPHYTransmitterControl << 8, ext = command::kExternalEncoderControl << 8;
  const std::vector<uint32_t> enable = {enc | 0x0F, enc | 0x10, ext | 0x0F, tx | 0x0C, tx | 0x01, 0xF001, enc | 0x0D, 0xF002, ext | 0x01};
  CHECK(steps(rig.host) == enable);
  rig.reset();
  CHECK(disable_dig_output(*rig.interp, rig.image, out, hooks) == AtomError::None);
  const std::vector<uint32_t> disable = {enc | 0x0C, ext | 0x00, 0xF003, 0xF004, tx | 0x00, tx | 0x0D};
  CHECK(steps(rig.host) == disable);

  // A TMDS output: no panel mode, no training, no backlight, no external encoder.
  rig.reset();
  AtomDigOutput dvi;
  dvi.encoder = dp_encoder();
  dvi.encoder.encoder_mode = legacy::ATOM_ENCODER_MODE_DVI;
  dvi.transmitter = tmds_transmitter();
  CHECK(enable_dig_output(*rig.interp, rig.image, dvi, hooks, hpd, rig.time) == AtomError::None);
  CHECK(steps(rig.host) == (std::vector<uint32_t>{enc | 0x0F, tx | 0x01}));
  rig.reset();
  CHECK(disable_dig_output(*rig.interp, rig.image, dvi, hooks) == AtomError::None);
  CHECK(steps(rig.host) == (std::vector<uint32_t>{tx | 0x00}));

  // Training fails: no VIDEO_ON, no external enable.
  rig.reset();
  hooks.train = AtomError::LinkTrainingFailed;
  hpd.polls = 0;
  CHECK(enable_dig_output(*rig.interp, rig.image, out, hooks, hpd, rig.time) == AtomError::LinkTrainingFailed);
  CHECK(steps(rig.host) == (std::vector<uint32_t>{enc | 0x0F, enc | 0x10, ext | 0x0F, tx | 0x0C, tx | 0x01, 0xF001}));
  // The panel never comes up: the transmitter is not enabled.
  rig.reset();
  hooks.train = AtomError::None;
  FakeHpd dead;
  dead.never = true;
  CHECK(enable_dig_output(*rig.interp, rig.image, out, hooks, dead, rig.time) == AtomError::Timeout);
  CHECK(steps(rig.host) == (std::vector<uint32_t>{enc | 0x0F, enc | 0x10, ext | 0x0F, tx | 0x0C}));
  // Disable keeps going after a failure and reports the first one.
  rig.reset();
  hooks.power_down = AtomError::AuxFailed;
  CHECK(disable_dig_output(*rig.interp, rig.image, out, hooks) == AtomError::AuxFailed);
  CHECK(steps(rig.host) == disable);

  // A failing encoder table stops the enable at once.
  Rig bad;
  bad.failing(command::kDIGxEncoderControl, 1, 4);
  bad.table(command::kUNIPHYTransmitterControl, 1, 5);
  CHECK(bad.open());
  hooks.host = &bad.host;
  CHECK(enable_dig_output(*bad.interp, bad.image, dvi, hooks, hpd, bad.time) == AtomError::InvalidOpcode && steps(bad.host).empty());
  // ... and disable still disables the transmitter.
  CHECK(disable_dig_output(*bad.interp, bad.image, out, hooks) == AtomError::InvalidOpcode);
}

}  // namespace

int main() {
  test_modes();
  test_dig_encoder_v1_v2();
  test_dig_encoder_v3_v4();
  test_dig_encoder_v5();
  test_dig_encoder_failures();
  test_transmitter_v1();
  test_transmitter_v2();
  test_transmitter_v3_v4();
  test_transmitter_v5();
  test_transmitter_v6();
  test_transmitter_revisions();
  test_edp_power();
  test_backlight();
  test_external_encoder();
  test_crtc_source();
  test_dacs();
  test_device_scratch();
  test_sequences();
  if (g_failed) {
    printf("AmdAtomEncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomEncoderTest: all passed\n");
  return 0;
}
