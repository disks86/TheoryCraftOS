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

// The ATOM encoders (RadeonKmsCore/AmdRadeonAtomEncoder) against docs/Hardware/AMD/RadeonKmsCore.md 12.5 and 12.10 and AtomBios.md
// 12.10, 12.13: the encoder mode of every connector and audio choice, dual link and the bpc codes, the DIG assignment of every
// generation (and the DIG blocks under eight threads), the argument bytes of DIGxEncoderControl v1 to v5, the transmitter v1 to v6
// (IGP lanes, reference clocks, PHY ids, INIT and SETUP_VSEMPH), ExternalEncoderControl, the DAC/TV/DVO/LVDS/TMDS tables, the
// OutputControl tables with the RS690 BIOS_3 workaround, EnableYUV's BIOS_3 routing, SelectCRTC_Source as the encoder fills it, the
// eDP panel power poll, the backlight, the DPMS orders (DCE5 eDP, DCE4 with the Travis quirk, pre-DCE4, pre-DIG, the Apple
// sequencer and iMac video-on), prepare, mode set with its quirks, disable, init, analog and bridge load detection, the DP training
// tables, a failing step that does not stop the rest, and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdRadeonAtom.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;
namespace ps = hardware::amd_radeon::atom::ps;
namespace cmd = hardware::amd_radeon::atom::cmd;
namespace d = hardware::amd_radeon::atom::def;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using F = FakeAmdRadeonAtom;

struct Hooks final : IAmdRadeonEncoderHooks, IDpcdAux {
  EventLog* log = nullptr;
  int hpd_after = 0;          // hpd_sense answers true from this call on (-1 never)
  int hpd_calls = 0;
  bool have_aux = true;
  bool train_ok = true;
  bool router_ok = true;
  int fmt = 0, router = 0, audio_on = 0, audio_off = 0, audio_modes = 0, hdmi_off = 0;
  std::vector<uint8_t> train_commands = {0x08, 0x09, 0x0a, 0x0b};

  bool hpd_sense(uint8_t) override { return hpd_after >= 0 && hpd_calls++ >= hpd_after; }
  IDpcdAux* dpcd() override { return have_aux ? this : nullptr; }
  bool train_link(IAmdRadeonDpTables& tables) override {
    if (log) log->add("train");
    bool ok = true;
    for (uint8_t c : train_commands) ok = tables.dig_encoder_command(c) && ok;
    return ok && train_ok;
  }
  void program_fmt(const AtomEncoderState&) override { ++fmt; if (log) log->add("fmt"); }
  bool select_router_port() override { ++router; return router_ok; }
  void audio_dpms(bool on) override { ++(on ? audio_on : audio_off); }
  void audio_mode_set() override { ++audio_modes; }
  void hdmi_disable() override { ++hdmi_off; }
  bool dpcd_read(uint32_t, ByteView) override { return false; }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    char b[32];
    snprintf(b, sizeof b, "dpcd %x %02x", address, data.size() ? data[0] : 0);
    if (log) log->add(b);
    return true;
  }
};

struct Card {
  EventLog log;
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonChip chip;
  AmdRadeonRegisterAccess access;
  FakeAmdRadeonAtom atom;
  AmdRadeonBiosScratch scratch;
  AmdRadeonAtomEncoder enc;
  Hooks hooks;
  explicit Card(Family family, uint32_t flags = flag::kPcie, uint16_t device = 0x1234, uint16_t sv = 0, uint16_t sd = 0)
      : mmio("mmio", 0x40000, &log), chip(family, flags, device, sv, sd), access(mmio, chip, time), scratch(access, true),
        enc(atom, access, chip, scratch, time) {
    atom.log = &log;
    hooks.log = &log;
  }
  uint32_t s(uint32_t i) const { return AmdRadeonBios::scratch_register(chip, i); }
  // (index, action byte) of every run.
  std::vector<std::pair<uint32_t, uint32_t>> actions(uint32_t action_at = 3) const {
    std::vector<std::pair<uint32_t, uint32_t>> v;
    for (const F::Run& r : atom.runs) v.push_back({r.index, F::u8(r, action_at)});
    return v;
  }
  std::string last() const { return atom.runs.empty() ? "" : F::text(atom.runs.back().args); }
  // Tables that take no revision-dependent form: present as 1.1.
  void have(std::initializer_list<uint32_t> indexes) {
    for (uint32_t i : indexes) atom.table(i, 1, 1);
  }
  // Every OutputControl table and the analog encoder tables.
  void have_outputs() {
    have({cmd::kTMDSAOutputControl, cmd::kDVOOutputControl, cmd::kLCD1OutputControl, cmd::kLVTMAOutputControl, cmd::kDAC1OutputControl,
          cmd::kDAC2OutputControl, cmd::kCV1OutputControl, cmd::kTV1OutputControl, cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl,
          cmd::kTVEncoderControl, cmd::kEnableYUV});
  }
};

using Actions = std::vector<std::pair<uint32_t, uint32_t>>;

AtomEncoderState dp_state(uint8_t id, uint32_t rate, uint32_t lanes) {
  AtomEncoderState s;
  s.encoder_object_id = id;
  s.connector = AtomConnector::DisplayPort;
  s.connector_object_id = static_cast<uint8_t>(d::kConnectorObjectIdDisplayport);
  s.devices = s.active_device = d::kAtomDeviceDfp1Support;
  s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDp);
  s.dp_rate_khz = rate, s.dp_lanes = lanes;
  s.pixel_clock_khz = 148500;
  return s;
}

AtomEncoderState dvi_state(uint8_t id, uint32_t clock) {
  AtomEncoderState s;
  s.encoder_object_id = id;
  s.connector = AtomConnector::DviI;
  s.connector_object_id = static_cast<uint8_t>(d::kConnectorObjectIdDualLinkDviI);
  s.devices = s.active_device = d::kAtomDeviceDfp1Support;
  s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDvi);
  s.pixel_clock_khz = clock;
  s.dual_link = atom_dual_link(AtomConnector::DviI, false, false, clock);
  return s;
}

void encoder_modes() {
  AmdRadeonChip barts(Family::Barts, flag::kPcie, 0x6738), cedar(Family::Cedar, flag::kPcie, 0x68e1);
  AtomEncoderModeInput in;
  // DVI-I: digital DVI, HDMI with "on", HDMI for an HDMI sink in "auto", CRT for the analog half, CRT also with audio off.
  in.connector = AtomConnector::DviI;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvi);
  in.hdmi_sink = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeHdmi);
  in.hdmi_sink = false, in.audio = AudioPolicy::On;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeHdmi);
  in.digital = false;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeCrt);
  in.audio = AudioPolicy::Off, in.hdmi_sink = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeCrt);
  in.digital = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvi);
  // HDMI-A / DVI-D.
  in = AtomEncoderModeInput();
  in.connector = AtomConnector::HdmiA;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvi);
  in.hdmi_sink = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeHdmi);
  in.connector = AtomConnector::DviD, in.audio = AudioPolicy::Off;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvi);
  // DP connectors: DP for DP and eDP sinks; a passive adapter gives HDMI or DVI; DP audio on DCE4 only.
  in = AtomEncoderModeInput();
  in.connector = AtomConnector::DisplayPort, in.dp_sink_type = static_cast<uint8_t>(d::kConnectorObjectIdDisplayport);
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDp);
  in.sink_has_audio = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDp);
  CHECK(atom_encoder_mode(cedar, in) == d::kAtomEncoderModeDpAudio);
  in.audio = AudioPolicy::Off;
  CHECK(atom_encoder_mode(cedar, in) == d::kAtomEncoderModeDp);
  in.audio = AudioPolicy::Auto, in.dp_sink_type = static_cast<uint8_t>(d::kConnectorObjectIdHdmiTypeA), in.hdmi_sink = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeHdmi);
  in.hdmi_sink = false;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvi);
  in.connector = AtomConnector::Edp;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDp);
  // Fixed ones.
  in = AtomEncoderModeInput();
  in.connector = AtomConnector::Lvds;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeLvds);
  for (AtomConnector c : {AtomConnector::Vga, AtomConnector::DviA}) {
    in.connector = c;
    CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeCrt);
  }
  for (AtomConnector c : {AtomConnector::Composite, AtomConnector::SVideo, AtomConnector::NinePinDin, AtomConnector::Component}) {
    in.connector = c;
    CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeTv);
  }
  // A DP bridge is DP on any connector, the DVO encoders DVO, an MST stream DP MST.
  in.connector = AtomConnector::Vga, in.dp_bridge = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDp);
  in.dp_bridge = false, in.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1);
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDvo);
  in.encoder_object_id = 0, in.mst = true;
  CHECK(atom_encoder_mode(barts, in) == d::kAtomEncoderModeDpMst);
  CHECK(atom_mode_is_dp(0) && atom_mode_is_dp(5) && !atom_mode_is_dp(2) && !atom_mode_is_dp(3));
}

void link_and_bpc() {
  CHECK(!atom_dual_link(AtomConnector::DviI, false, false, 165000));
  CHECK(atom_dual_link(AtomConnector::DviI, false, false, 165001));
  CHECK(atom_dual_link(AtomConnector::HdmiB, false, false, 268000) && !atom_dual_link(AtomConnector::HdmiB, false, true, 268000));
  CHECK(atom_dual_link(AtomConnector::DisplayPort, false, false, 268000) && !atom_dual_link(AtomConnector::DisplayPort, true, false, 268000));
  CHECK(!atom_dual_link(AtomConnector::HdmiA, false, false, 297000) && !atom_dual_link(AtomConnector::Lvds, false, false, 200000));
  CHECK(atom_bpc_code(0) == 0 && atom_bpc_code(6) == 1 && atom_bpc_code(8) == 2 && atom_bpc_code(10) == 3 && atom_bpc_code(12) == 4 &&
        atom_bpc_code(16) == 5 && atom_bpc_code(7) == 2);
}

void dig_assignment() {
  uint8_t dig = 0xee;
  AtomDigPick p;
  // DCE6: fixed by UNIPHY and link; UNIPHY3 → 6.
  AmdRadeonChip tahiti(Family::Tahiti, flag::kPcie, 0x6798);
  const uint8_t uni[3] = {static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1),
                          static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2)};
  for (uint32_t u = 0; u < 3; ++u)
    for (bool b : {false, true}) {
      p.encoder_object_id = uni[u], p.link_b = b;
      CHECK(atom_pick_dig(tahiti, p, &dig) && dig == u * 2 + (b ? 1 : 0));
    }
  p.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy3), p.link_b = false;
  CHECK(atom_pick_dig(tahiti, p, &dig) && dig == 6);
  // DCE4/DCE5 discrete: the same mapping, no UNIPHY3.
  AmdRadeonChip barts(Family::Barts, flag::kPcie, 0x6738);
  p.encoder_object_id = uni[1], p.link_b = true;
  CHECK(atom_pick_dig(barts, p, &dig) && dig == 3);
  p.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy3);
  CHECK(!atom_pick_dig(barts, p, &dig));
  // DCE4.1: Palm by link, Sumo by CRTC.
  AmdRadeonChip palm(Family::Palm, flag::kIgp, 0x9802), sumo(Family::Sumo, flag::kIgp, 0x9640);
  p.encoder_object_id = uni[2], p.link_b = true, p.crtc = 0;
  CHECK(atom_pick_dig(palm, p, &dig) && dig == 1);
  p.link_b = false, p.crtc = 1;
  CHECK(atom_pick_dig(palm, p, &dig) && dig == 0);
  CHECK(atom_pick_dig(sumo, p, &dig) && dig == 1);
  p.crtc = 2;
  CHECK(!atom_pick_dig(sumo, p, &dig));
  // Before DCE4: the iMacs by link; DCE3.2 by CRTC; DCE3 LVTMA on DIG 1, others DIG 0 unless held.
  AmdRadeonChip rv730(Family::RV730, flag::kPcie, 0x9490), rv620(Family::RV620, flag::kPcie, 0x95c0);
  p.crtc = 1, p.link_b = false, p.apple = AppleBoard::IMac11_2;
  CHECK(atom_pick_dig(rv730, p, &dig) && dig == 0);
  p.apple = AppleBoard::None;
  CHECK(atom_pick_dig(rv730, p, &dig) && dig == 1);
  p.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpLvtma), p.crtc = 0;
  CHECK(atom_pick_dig(rv620, p, &dig) && dig == 1);
  p.encoder_object_id = uni[0], p.others_in_use = 0;
  CHECK(atom_pick_dig(rv620, p, &dig) && dig == 0);
  p.others_in_use = 1;
  CHECK(atom_pick_dig(rv620, p, &dig) && dig == 1);
  // No DIG before DCE3.
  AmdRadeonChip rv515(Family::RV515, flag::kPcie, 0x7140);
  CHECK(!atom_pick_dig(rv515, p, &dig));
  CHECK(atom_is_dig_encoder(uni[0]) && atom_is_dig_encoder(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpLvtma)) &&
        !atom_is_dig_encoder(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1)));
}

void dig_blocks_threads() {
  // Seven threads on a DCE6 chip, each owning one DIG (UNIPHY 0-2 links A/B and UNIPHY3), and an eighth reading the mask: the held
  // mask must never lose another thread's bit or invent one.
  AmdRadeonChip tahiti(Family::Tahiti, flag::kPcie, 0x6798);
  AmdRadeonDigBlocks blocks;
  const uint8_t uni[4] = {static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1),
                          static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy3)};
  std::vector<std::thread> threads;
  std::mutex m;
  int bad = 0;
  for (uint32_t t = 0; t < 7; ++t) {
    threads.emplace_back([&, t] {
      AtomDigPick p;
      p.encoder_object_id = uni[t / 2], p.link_b = (t & 1) != 0 && t < 6;
      for (int n = 0; n < 2000; ++n) {
        uint8_t dig = 0xff;
        bool held = true;
        const bool ok = blocks.acquire(tahiti, p, &dig, &held);
        const bool right = ok && dig == t && !held && (blocks.held() & (1u << t)) != 0;
        blocks.release(dig);
        if (!right || (blocks.held() & (1u << t)) != 0) {
          std::lock_guard<std::mutex> g(m);
          ++bad;
        }
      }
    });
  }
  threads.emplace_back([&] {
    for (int n = 0; n < 2000; ++n)
      if ((blocks.held() & ~0x7fu) != 0) {
        std::lock_guard<std::mutex> g(m);
        ++bad;
      }
  });
  for (auto& th : threads) th.join();
  CHECK(bad == 0 && blocks.held() == 0);
  // Taking a held DIG reports it; releasing "no DIG" is harmless.
  AtomDigPick p;
  p.encoder_object_id = uni[0];
  uint8_t dig = 0;
  bool held = false;
  CHECK(blocks.acquire(tahiti, p, &dig, &held) && !held && blocks.acquire(tahiti, p, &dig, &held) && held && dig == 0);
  blocks.release(kAtomNoDig);
  CHECK(blocks.held() == 1);
  blocks.release(0);
  CHECK(blocks.held() == 0);
}

void dig_encoder_forms() {
  {
    // crev 4 (DCE5): UNIPHY1 link B, DIG 3, DP 2.7 x 4, 148.5 MHz, 10 bpc, HPD 2.
    Card c(Family::Barts);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 4);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 270000, 4);
    s.link_b = true, s.dig = 3, s.bpc = 10, s.hpd = 2;
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdSetup)) == AtomCall::Ok);
    CHECK(c.atom.runs.back().index == cmd::kDIGxEncoderControl && c.last() == "023a310f00040303");
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdSetupPanelMode), 0x11) == AtomCall::Ok && c.last() == "023a3110110403" "03");
    // The other rates: 1.62 → 0, 3.24 → 3, 5.4 → 2; no HPD → 0.
    s.dp_rate_khz = 540000, s.hpd = kAtomNoHpd;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "023a320f00040300");
    s.dp_rate_khz = 324000;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "023a330f00040300");
    s.dp_rate_khz = 162000;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "023a300f00040300");
    // Refusals: a rate or lane count no table carries, no DIG; nothing is run.
    const size_t runs = c.atom.runs.size();
    s.dp_rate_khz = 200000;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::BadArgument);
    s.dp_rate_khz = 270000, s.dp_lanes = 3;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::BadArgument);
    s.dp_lanes = 4, s.dig = kAtomNoDig;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::BadArgument);
    s.dig = 7;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::BadArgument);
    CHECK(c.atom.runs.size() == runs);
    // A clock that does not fit the 16-bit field (10 kHz units) is refused by the parameter block.
    s.dig = 3, s.pixel_clock_khz = 700000;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::BadArgument);
  }
  {
    // crev 1 before DCE4: DIG 1 → DIG2EncoderControl. LVTMA (transmitter 2), DVI, 25.175 MHz, link A.
    Card c(Family::RV620);
    c.atom.table(cmd::kDIG1EncoderControl, 1, 1);
    c.atom.table(cmd::kDIG2EncoderControl, 1, 1);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpLvtma), 25175);
    s.dig = 1;
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEnable)) == AtomCall::Ok);
    CHECK(c.atom.runs.back().index == cmd::kDIG2EncoderControl && c.last() == "d509080102040000");
    // UNIPHY link B DP 2.7 x 2 on DIG 0: transmitter 1, link B, the 2.7 bit kept (config 0x05).
    s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 2);
    s.dig = 0, s.link_b = true;
    CHECK(c.enc.dig_encoder(s, 1) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDIG1EncoderControl && c.last() == "023a050100020000");
    // UNIPHY2 → transmitter 3 (0x10); dual-link DVI → 8 lanes.
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 268500);
    s.dig = 0;
    CHECK(c.enc.dig_encoder(s, 1) == AtomCall::Ok && c.last() == "e268100102080000");
    // Before DCE4 only two DIGs.
    s.dig = 2;
    CHECK(c.enc.dig_encoder(s, 1) == AtomCall::BadArgument);
  }
  {
    // crev 3 (DCE4): DIG 5, HDMI 74.25 MHz, 8 bpc; crev 2 takes the same form.
    Card c(Family::Cedar);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 3);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 74250);
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), s.dig = 5;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "011d500f03040200");
    c.atom.table(cmd::kDIGxEncoderControl, 1, 2);
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "011d500f03040200");
    // DP 2.7 sets bit 0; 5.4 has no code in v3.
    s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.dig = 0;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "023a010f00040200");
    s.dp_rate_khz = 540000;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "023a000f00040200");
    // Unknown revisions and a missing table.
    c.atom.table(cmd::kDIGxEncoderControl, 1, 9);
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::UnknownRevision);
    c.atom.table(cmd::kDIGxEncoderControl, 2, 1);
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::UnknownRevision);
    c.atom.tables.clear();
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::NoTable);
  }
  {
    // crev 5: the action-specific forms.
    Card c(Family::Tahiti);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 5);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 270000, 4);
    s.dig = 2;
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdStreamSetup)) == AtomCall::Ok && c.last() == "020f0004023a0000020a0000");
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdSetupPanelMode), 0x01) == AtomCall::Ok &&
          c.last() == "021001000000000000000000");
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdDpVideoOn)) == AtomCall::Ok && c.last() == "020d00000000000000000000");
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEncoderCmdDpLinkTrainingPattern4)) == AtomCall::Ok);
    // v5 has no ENABLE form.
    CHECK(c.enc.dig_encoder(s, static_cast<uint8_t>(d::kAtomEnable)) == AtomCall::BadArgument);
    // HDMI stream: link rate 0.
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 297000);
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), s.dual_link = false, s.dig = 0, s.bpc = 12;
    CHECK(c.enc.dig_encoder(s, 0x0f) == AtomCall::Ok && c.last() == "000f030404740000" "04000000");
  }
}

void transmitter_forms() {
  {
    // crev 1 on an IGP (RS780): the UNIPHY's lanes from the BIOS, a quad for single link and an octet for dual link.
    Card c(Family::RS780, flag::kIgp);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 1);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 162000);
    s.dig = 0, s.igp_lane_info = 0x2;
    CHECK(c.enc.transmitter(s, static_cast<uint8_t>(d::kAtomTransmitterActionEnable)) == AtomCall::Ok && c.last() == "483f420100000000");
    s.igp_lane_info = 0x8;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "483fc20100000000");
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000);
    s.dig = 0, s.igp_lane_info = 0xc;
    CHECK(s.dual_link && c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "bc34830100000000");
    s.coherent = false, s.igp_lane_info = 0x1;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "bc34010100000000");
  }
  {
    // crev 1 on DCE3 (not IGP): DP on DIG 1, link B: coherent forced, DIG2 encoder, the link clock.
    Card c(Family::RV620);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 1);
    c.atom.table(cmd::kLVTMATransmitterControl, 1, 1);
    c.atom.table(cmd::kDVOOutputControl, 1, 1);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.dig = 1, s.link_b = true, s.igp_lane_info = 0xf;   // not an IGP: the lanes are ignored
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "78690e0100000000");
    // INIT: the connector object id, no DIG needed.
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 108000);
    CHECK(s.dig == kAtomNoDig && c.enc.transmitter(s, static_cast<uint8_t>(d::kAtomTransmitterActionInit)) == AtomCall::Ok &&
          c.last() == "0200020700000000");
    // SETUP_VSEMPH: lane select and lane set in the first word.
    s.dig = 0;
    CHECK(c.enc.transmitter(s, static_cast<uint8_t>(d::kAtomTransmitterActionSetupVsemph), 0, 0x0a) == AtomCall::Ok &&
          c.last() == "000a020b00000000");
    // Without a DIG only INIT works.
    s.dig = kAtomNoDig;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::BadArgument);
    // The LVTMA and the AVIVO DVO have their own tables; a DAC has none.
    s.dig = 1, s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpLvtma);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.atom.runs.back().index == cmd::kLVTMATransmitterControl);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDVOOutputControl);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::BadArgument);
    // A DVI output that is not a DFP (an LCD on the LVTMA) never gets coherent or dual link.
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000);
    s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.dig = 0;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "bc34000100000000");
  }
  {
    // crev 2: UNIPHY1 link B, DIG 1, DP connector.
    Card c(Family::RV730);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 2);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 162000, 1);
    s.dig = 1, s.link_b = true;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "483f5e0100000000");
    // Dual-link DVI on UNIPHY2: transmitter 2, coherent, dual-link connector.
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 300000);
    s.dig = 0;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "983a830100000000");
  }
  {
    // crev 3 (DCE4): the lane count, the reference clock (the CRTC's PLL; 2 for DP with an external clock).
    Card c(Family::Cedar);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 270000, 4);
    s.dig = 4, s.pll_id = 1, s.dp_extclk = true;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "7869a20104000000");
    s.dp_extclk = false;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "7869920104000000");
    // An invalid PLL id does not fit the two-bit field: refused.
    s.pll_id = 0xff;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::BadArgument);
  }
  {
    // crev 4 (DCE5): DP from the DCPLL unless there is an external clock; TMDS from the PLL.
    Card c(Family::Barts);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 270000, 2);
    s.dig = 3, s.link_b = true, s.pll_id = 0;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "78696e0102000000");
    s.dp_extclk = true;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "78697e0102000000");
    s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 148500);
    s.dig = 0, s.pll_id = 1;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "023a120104000000");
  }
  {
    // crev 5 (DCE6): symbol clock, PHY F, lanes, connector, mode, configuration (coherent, clock source, HPD), DIG select.
    Card c(Family::Tahiti);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 5);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 270000, 2);
    s.dig = 5, s.link_b = true, s.hpd = 3, s.pll_id = 0;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "786905010213004220000000");
    s.dp_extclk = true;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "7869050102130" "04e20000000");
    CHECK(c.enc.transmitter(s, static_cast<uint8_t>(d::kAtomTransmitterActionSetupVsemph), 0, 0x11) == AtomCall::Ok &&
          c.last() == "7869050b0213004e20110000");
    // UNIPHY → A/B, UNIPHY1 → C/D, UNIPHY3 → G.
    s.link_b = false;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && F::u8(c.atom.runs.back(), 2) == d::kAtomPhyIdUniphya);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), s.link_b = true;
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && F::u8(c.atom.runs.back(), 2) == d::kAtomPhyIdUniphyd);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy3);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && F::u8(c.atom.runs.back(), 2) == d::kAtomPhyIdUniphyg);
  }
  {
    // crev 6: a 32-bit symbol clock; byte 2 the lane set for SETUP_VSEMPH, else the mode.
    Card c(Family::Bonaire);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 6);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy3), 297000);
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), s.dual_link = false, s.dig = 6, s.hpd = 0;
    s.connector_object_id = static_cast<uint8_t>(d::kConnectorObjectIdHdmiTypeA);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::Ok && c.last() == "06010304047400000140" "0c0000000000");
    CHECK(c.enc.transmitter(s, static_cast<uint8_t>(d::kAtomTransmitterActionSetupVsemph), 0, 0x09) == AtomCall::Ok &&
          F::u8(c.atom.runs.back(), 2) == 0x09 && F::u8(c.atom.runs.back(), 1) == 0x0b);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 7);
    CHECK(c.enc.transmitter(s, 1) == AtomCall::UnknownRevision);
  }
}

void external_encoder_forms() {
  Card c(Family::Palm, flag::kIgp);
  AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
  s.dig = 0;
  // No external encoder: nothing to do.
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::NotApplicable && c.atom.runs.empty());
  s.ext_encoder_enum = 2;
  c.atom.table(cmd::kExternalEncoderControl, 1, 1);
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::Ok && c.atom.runs.back().args.empty());
  // 2.1: the DIG encoder form.
  c.atom.table(cmd::kExternalEncoderControl, 2, 1);
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::Ok && c.last() == "023a010100040000");
  // 2.3: INIT with the connector id, the encoder instance and rate in the config, bpc.
  c.atom.table(cmd::kExternalEncoderControl, 2, 3);
  CHECK(c.enc.external_encoder(s, static_cast<uint8_t>(d::kExternalEncoderActionV3EncoderInit)) == AtomCall::Ok &&
        c.last() == "1300110700040200");
  s.dp_rate_khz = 540000, s.ext_encoder_enum = 3;
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::Ok && c.last() == "023a220100040200");
  s.ext_encoder_enum = 4;
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::BadArgument);
  s.ext_encoder_enum = 1;
  c.atom.table(cmd::kExternalEncoderControl, 2, 4);
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::UnknownRevision);
  c.atom.table(cmd::kExternalEncoderControl, 3, 1);
  CHECK(c.enc.external_encoder(s, 1) == AtomCall::UnknownRevision);
}

void analog_and_legacy_tables() {
  Card c(Family::RV515);
  c.have({cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl});
  // DAC standards: PS2 for a CRT, CV, PAL group, NTSC group.
  AtomEncoderState s;
  s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac2);
  s.devices = d::kAtomDeviceCrt2Support | d::kAtomDeviceTv1Support | d::kAtomDeviceCvSupport;
  s.active_device = d::kAtomDeviceCrt2Support, s.pixel_clock_khz = 65000;
  CHECK(c.enc.dac(s, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDAC2EncoderControl && c.last() == "64190101");
  s.active_device = d::kAtomDeviceCvSupport;
  CHECK(c.enc.dac(s, false) == AtomCall::Ok && c.last() == "64190200");
  s.active_device = d::kAtomDeviceTv1Support;
  for (uint8_t t : {uint8_t(d::kAtomTvPal), uint8_t(d::kAtomTvPalm), uint8_t(d::kAtomTvPalcn), uint8_t(d::kAtomTvSecam)}) {
    s.tv_standard = t;
    CHECK(c.enc.dac(s, true) == AtomCall::Ok && F::u8(c.atom.runs.back(), 2) == d::kAtomDac1Pal);
  }
  for (uint8_t t : {uint8_t(d::kAtomTvNtsc), uint8_t(d::kAtomTvNtscj), uint8_t(d::kAtomTvPal60), uint8_t(d::kAtomTvPaln)}) {
    s.tv_standard = t;
    CHECK(c.enc.dac(s, true) == AtomCall::Ok && F::u8(c.atom.runs.back(), 2) == d::kAtomDac1Ntsc);
  }
  s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalDac1);
  CHECK(c.enc.dac(s, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDAC1EncoderControl);
  s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy);
  CHECK(c.enc.dac(s, true) == AtomCall::BadArgument);
  // TV: CV is ATOM_TV_CV; an unknown standard is NTSC; PAL-M passes through.
  s.active_device = d::kAtomDeviceCvSupport;
  CHECK(c.enc.tv(s, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kTVEncoderControl && c.last() == "64191001");
  s.active_device = d::kAtomDeviceTv1Support, s.tv_standard = 9;
  CHECK(c.enc.tv(s, false) == AtomCall::Ok && c.last() == "64190100");
  s.tv_standard = static_cast<uint8_t>(d::kAtomTvPalm);
  CHECK(c.enc.tv(s, true) == AtomCall::Ok && c.last() == "64190401");

  // DVO: crev 1 on R4xx (frev forced to 1), crev 2 on RS690, 3, 4 with the bpc.
  {
    Card r(Family::R420);
    r.atom.table(cmd::kDVOEncoderControl, 2, 1);
    AtomEncoderState v = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalDvo1), 200000);
    CHECK(v.dual_link && r.enc.dvo(v, true) == AtomCall::Ok && r.last() == "01030000");
  }
  c.atom.table(cmd::kDVOEncoderControl, 2, 2);
  AtomEncoderState v = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1), 200000);
  CHECK(c.enc.dvo(v, true) == AtomCall::UnknownRevision);   // frev 2 above R4xx is not a known form
  c.atom.table(cmd::kDVOEncoderControl, 1, 2);
  CHECK(c.enc.dvo(v, true) == AtomCall::Ok && c.last() == "204e000003010100");
  c.atom.table(cmd::kDVOEncoderControl, 1, 3);
  CHECK(c.enc.dvo(v, false) == AtomCall::Ok && c.last() == "204e000000000000");
  c.atom.table(cmd::kDVOEncoderControl, 1, 4);
  v.bpc = 6;
  CHECK(c.enc.dvo(v, true) == AtomCall::Ok && c.last() == "204e000101000000");
  c.atom.table(cmd::kDVOEncoderControl, 1, 5);
  CHECK(c.enc.dvo(v, true) == AtomCall::UnknownRevision);

  // Pre-DIG digital: LVDS crev 1 (panel dual + 888), TMDS1 crev 3 (HDMI, coherent, link B, dual), LVDS crev 2 dithering.
  c.atom.table(cmd::kLVDSEncoderControl, 1, 1);
  AtomEncoderState l;
  l.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvds);
  l.devices = l.active_device = d::kAtomDeviceLcd1Support;
  l.pixel_clock_khz = 71000, l.lcd_misc = static_cast<uint8_t>(d::kAtomPanelMiscDual | d::kAtomPanelMisc888rgb);
  l.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeLvds);
  CHECK(c.enc.digital(l, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kLVDSEncoderControl && c.last() == "bc1b0301");
  c.atom.table(cmd::kTMDS1EncoderControl, 1, 3);
  AtomEncoderState t = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpTmds1), 200000);
  t.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), t.link_b = true;
  CHECK(c.enc.digital(t, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kTMDS1EncoderControl && c.last() == "204e0f0100000000");
  c.atom.table(cmd::kLVDSEncoderControl, 1, 2);
  l.lcd_misc = static_cast<uint8_t>(d::kAtomPanelMiscSpatial | d::kAtomPanelMiscTemporal | d::kAtomPanelMisc888rgb | (2u << 2));
  CHECK(c.enc.digital(l, false) == AtomCall::Ok && c.last() == "bc1b000000113100");
  // crev 2 has no coherent bit; LVTM1 on a DFP is TMDS2EncoderControl.
  c.atom.table(cmd::kTMDS2EncoderControl, 1, 2);
  t.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvtm1), t.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDvi);
  CHECK(c.enc.digital(t, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kTMDS2EncoderControl && c.last() == "204e050100000000");
  c.atom.table(cmd::kTMDS2EncoderControl, 1, 4);
  CHECK(c.enc.digital(t, true) == AtomCall::UnknownRevision);
  t.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy);
  CHECK(c.enc.digital(t, true) == AtomCall::BadArgument);
}

void output_tables() {
  Card c(Family::RS690, flag::kIgp);
  c.have({cmd::kTMDSAOutputControl, cmd::kDVOOutputControl, cmd::kLCD1OutputControl, cmd::kLVTMAOutputControl, cmd::kDAC1OutputControl,
          cmd::kDAC2OutputControl, cmd::kCV1OutputControl, cmd::kTV1OutputControl});
  struct Case {
    uint8_t id;
    uint32_t devices, active;
    uint32_t table;
  };
  const Case cases[] = {
      {uint8_t(d::kEncoderObjectIdInternalKldscpTmds1), d::kAtomDeviceDfp1Support, d::kAtomDeviceDfp1Support, cmd::kTMDSAOutputControl},
      {uint8_t(d::kEncoderObjectIdInternalDvo1), d::kAtomDeviceDfp2Support, d::kAtomDeviceDfp2Support, cmd::kDVOOutputControl},
      {uint8_t(d::kEncoderObjectIdInternalLvds), d::kAtomDeviceLcd1Support, d::kAtomDeviceLcd1Support, cmd::kLCD1OutputControl},
      {uint8_t(d::kEncoderObjectIdInternalLvtm1), d::kAtomDeviceLcd1Support, d::kAtomDeviceLcd1Support, cmd::kLCD1OutputControl},
      {uint8_t(d::kEncoderObjectIdInternalLvtm1), d::kAtomDeviceDfp3Support, d::kAtomDeviceDfp3Support, cmd::kLVTMAOutputControl},
      {uint8_t(d::kEncoderObjectIdInternalKldscpDac1), d::kAtomDeviceCrt1Support, d::kAtomDeviceCrt1Support, cmd::kDAC1OutputControl},
      {uint8_t(d::kEncoderObjectIdInternalKldscpDac1), d::kAtomDeviceCvSupport, d::kAtomDeviceCvSupport, cmd::kCV1OutputControl},
      {uint8_t(d::kEncoderObjectIdInternalKldscpDac2), d::kAtomDeviceTv1Support, d::kAtomDeviceTv1Support, cmd::kTV1OutputControl},
      {uint8_t(d::kEncoderObjectIdInternalKldscpDac2), d::kAtomDeviceCrt2Support, d::kAtomDeviceCrt2Support, cmd::kDAC2OutputControl},
  };
  for (const Case& k : cases) {
    AtomEncoderState s;
    s.encoder_object_id = k.id, s.devices = k.devices, s.active_device = k.active;
    CHECK(c.enc.output_control(s, static_cast<uint8_t>(d::kAtomEnable)) == AtomCall::Ok && c.atom.runs.back().index == k.table &&
          c.last() == "01000000");
  }
  AtomEncoderState bad;
  bad.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy);
  CHECK(c.enc.output_control(bad, 1) == AtomCall::BadArgument);
  // RS690 DDI: BIOS_3 without DFP2I active while the enable runs, then back.
  const uint32_t s3 = c.s(3);
  c.mmio.poke(s3, 0x20f);
  uint64_t during = 0;
  c.atom.answer = [&](uint32_t, AtomArgs&, std::vector<uint8_t>&) { during = c.mmio.peek(s3); };
  AtomEncoderState ddi;
  ddi.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalDdi), ddi.devices = ddi.active_device = d::kAtomDeviceDfp2Support;
  CHECK(c.enc.output_control(ddi, static_cast<uint8_t>(d::kAtomEnable)) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDVOOutputControl);
  CHECK(during == 0x00f && c.mmio.peek(s3) == 0x20f);
  during = 0;
  CHECK(c.enc.output_control(ddi, static_cast<uint8_t>(d::kAtomDisable)) == AtomCall::Ok && during == 0x20f);
}

void yuv_routing() {
  Card c(Family::RV515);
  c.have({cmd::kEnableYUV});
  const uint32_t s3 = c.s(3);
  c.mmio.poke(s3, 0x12345);
  std::vector<uint64_t> during;
  c.atom.answer = [&](uint32_t, AtomArgs&, std::vector<uint8_t>&) { during.push_back(c.mmio.peek(s3)); };
  AtomEncoderState s;
  s.crtc = 1, s.active_device = d::kAtomDeviceTv1Support;
  CHECK(c.enc.yuv(s, true) == AtomCall::Ok && c.last() == "01010000");
  s.active_device = d::kAtomDeviceCvSupport;
  CHECK(c.enc.yuv(s, false) == AtomCall::Ok && c.last() == "00010000");
  s.active_device = d::kAtomDeviceCrt1Support, s.crtc = 0;
  CHECK(c.enc.yuv(s, false) == AtomCall::Ok);
  CHECK(during.size() == 3 && during[0] == (0x4u | (1u << 18)) && during[1] == (0x100u | (1u << 24)) && during[2] == 0);
  CHECK(c.mmio.peek(s3) == 0x12345);
}

void crtc_source() {
  {
    // v1 on r4xx: the CRTC shifted by 2 for everything but the DAC1.
    Card c(Family::R420);
    c.atom.table(cmd::kSelectCRTCSource, 1, 1);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalTmds1), 108000);
    s.crtc = 1;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "04030000");
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalDac1), s.active_device = d::kAtomDeviceCrt1Support;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "01000000");
  }
  {
    // v1 on AVIVO: device indexes, and the scratch CRTC bits (before DCE4).
    Card c(Family::RV515);
    c.atom.table(cmd::kSelectCRTCSource, 1, 1);
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvtm1), s.devices = s.active_device = d::kAtomDeviceLcd1Support;
    s.crtc = 1;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "01010000");
    s.devices = s.active_device = d::kAtomDeviceDfp3Support;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && F::u8(c.atom.runs.back(), 1) == d::kAtomDeviceDfp3Index);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac2);
    s.devices = d::kAtomDeviceCvSupport | d::kAtomDeviceCrt2Support, s.active_device = d::kAtomDeviceCvSupport;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "01080000");
    CHECK((c.mmio.peek(c.s(3)) & (d::kAtomDeviceCvSupport << 16)) != 0);
    s.active_device = d::kAtomDeviceCrt2Support;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && F::u8(c.atom.runs.back(), 1) == d::kAtomDeviceCrt2Index);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1);
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && F::u8(c.atom.runs.back(), 1) == d::kAtomDeviceDfp2Index);
    // A revision with no known form is refused, not guessed.
    c.atom.table(cmd::kSelectCRTCSource, 1, 4);
    const size_t runs = c.atom.runs.size();
    CHECK(c.enc.select_crtc_source(s) == AtomCall::UnknownRevision && c.atom.runs.size() == runs);
  }
  {
    // v2 and v3 (DCE5): DIG ids, the LVDS mode of an LCD, a bridge on VGA as CRT, the TV encoder id of a DAC driving TV, v3's bpc.
    Card c(Family::Barts);
    c.atom.table(cmd::kSelectCRTCSource, 1, 2);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), 148500);
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), s.dig = 4, s.crtc = 2;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "020c0300");
    s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.encoder_mode = 0;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "020c0100");
    s.bridge_object_id = static_cast<uint8_t>(d::kEncoderObjectIdNutmeg), s.connector = AtomConnector::Vga;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "020c0f00");
    s.bridge_object_id = 0;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1), s.devices = s.active_device = d::kAtomDeviceTv1Support;
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeTv);
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "02020d00");
    s.active_device = s.devices = d::kAtomDeviceCrt1Support, s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeCrt);
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "02000f00");
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1), s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDvo);
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "02071000");
    c.atom.table(cmd::kSelectCRTCSource, 1, 3);
    s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.dig = 0, s.bpc = 10;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::Ok && c.last() == "00030003");
    // A DIG encoder without a DIG, an encoder with no ASIC id.
    s.dig = kAtomNoDig;
    CHECK(c.enc.select_crtc_source(s) == AtomCall::BadArgument);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvds);
    CHECK(c.enc.select_crtc_source(s) == AtomCall::BadArgument);
  }
}

void dp_service_tables() {
  Card c(Family::RV730);
  c.atom.table(cmd::kDPEncoderService, 1, 1);
  c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
  c.atom.table(cmd::kDIG1EncoderControl, 1, 3);
  c.atom.table(cmd::kDIG2EncoderControl, 1, 3);
  // Sink type: the DDC line in ucConfig, the answer in ucStatus.
  c.atom.answer = [](uint32_t index, AtomArgs& args, std::vector<uint8_t>&) {
    if (index == cmd::kDPEncoderService && args.get8(3) == dp_service::kGetSinkType) args.put8(4, d::kConnectorObjectIdDisplayport);
  };
  uint8_t sink = 0;
  CHECK(c.enc.dp_sink_type(3, &sink) == AtomCall::Ok && sink == d::kConnectorObjectIdDisplayport && c.last() == "0000030100000000");
  c.atom.fail_run = static_cast<int>(c.atom.runs.size());
  sink = 0x77;
  CHECK(c.enc.dp_sink_type(3, &sink) == AtomCall::Failed && sink == 0x77);
  c.atom.fail_run = -1;
  // The training tables of AmdRadeonDpTrain.
  AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
  s.dig = 1, s.link_b = true;
  AmdRadeonAtomDpTables tables(c.enc, s);
  CHECK(tables.encoder_service(DpServiceAction::TrainingStart, 270000, 4, 0) && c.last() == "7869050200040000");
  CHECK(tables.encoder_service(DpServiceAction::PatternSelect, 270000, 4, 1) && c.last() == "7869050401040000");
  CHECK(tables.encoder_service(DpServiceAction::TrainingComplete, 270000, 4, 1) && c.last() == "7869050300040000");
  const size_t runs = c.atom.runs.size();
  CHECK(!tables.encoder_service(DpServiceAction::TrainingStart, 162000, 4, 0) && c.atom.runs.size() == runs);
  CHECK(tables.dig_encoder_command(0x09) && c.atom.runs.back().index == cmd::kDIG2EncoderControl && F::u8(c.atom.runs.back(), 3) == 0x09);
  CHECK(tables.transmitter_vsemph(0, 0x1a) && c.atom.runs.back().index == cmd::kUNIPHYTransmitterControl && c.last() == "001a0e0b04000000");
  // The service is for the two pre-DCE4 DIGs.
  s.dig = 2;
  CHECK(c.enc.dp_encoder_service(s, dp_service::kTrainingStart, 0) == AtomCall::BadArgument);
}

void edp_power_and_backlight() {
  {
    Card c(Family::Barts);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.connector = AtomConnector::Edp, s.hpd = 1;
    c.hooks.hpd_after = 5;
    const uint64_t start = c.time.now_us();
    CHECK(c.enc.edp_panel_power(s, true, c.hooks) == AtomCall::Ok && c.last() == "000000" "0c00000000");
    CHECK(c.hooks.hpd_calls == 6 && c.time.now_us() - start == 5000);
    CHECK(c.enc.edp_panel_power(s, false, c.hooks) == AtomCall::Ok && c.last() == "0000000d00000000" && c.hooks.hpd_calls == 6);
    // The panel never comes: 300 polls, Failed.
    c.hooks.hpd_after = -1;
    const uint64_t t0 = c.time.now_us();
    CHECK(c.enc.edp_panel_power(s, true, c.hooks) == AtomCall::Failed && c.time.now_us() - t0 == 300000);
    // Not eDP, or before DCE4: nothing.
    s.connector = AtomConnector::DisplayPort;
    const size_t runs = c.atom.runs.size();
    CHECK(c.enc.edp_panel_power(s, true, c.hooks) == AtomCall::NotApplicable && c.atom.runs.size() == runs);
    // v5 and v6 structures carry the action at their own offsets.
    s.connector = AtomConnector::Edp, c.hooks.hpd_after = 0;
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 6);
    CHECK(c.enc.edp_panel_power(s, false, c.hooks) == AtomCall::Ok && c.last() == "000d0000000000000000000000000000");
  }
  {
    Card c(Family::RV730);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.connector = AtomConnector::Edp;
    CHECK(c.enc.edp_panel_power(s, true, c.hooks) == AtomCall::NotApplicable && c.atom.runs.empty());
  }
  {
    // Backlight on a DIG LCD: BIOS_2 bits 15:8, then BL_BRIGHTNESS_CONTROL and LCD_BLON; level 0 LCD_BLOFF.
    Card c(Family::Barts);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.connector = AtomConnector::Edp, s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.dig = 0;
    c.mmio.poke(c.s(2), 0xffff00ff);
    CHECK(c.enc.set_backlight(s, 0x80, true) == AtomCall::Ok);
    CHECK(c.mmio.peek(c.s(2)) == 0xffff80ff && (Actions{{76, 4}, {76, 3}}) == c.actions());
    CHECK(c.enc.set_backlight(s, 0, true) == AtomCall::Ok && c.mmio.peek(c.s(2)) == 0xffff00ff && c.actions().back() == std::make_pair(76u, 2u));
    // The platform controls it, or no LCD: nothing.
    const size_t runs = c.atom.runs.size();
    CHECK(c.enc.set_backlight(s, 0x40, false) == AtomCall::NotApplicable && c.mmio.peek(c.s(2)) == 0xffff00ff);
    s.devices = d::kAtomDeviceDfp1Support;
    CHECK(c.enc.set_backlight(s, 0x40, true) == AtomCall::NotApplicable && c.atom.runs.size() == runs);
  }
  {
    // Pre-DIG LVDS: LCD1OutputControl.
    Card c(Family::RV515);
    c.have_outputs();
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvtm1), s.devices = s.active_device = d::kAtomDeviceLcd1Support;
    CHECK(c.enc.set_backlight(s, 0x33, true) == AtomCall::Ok && (Actions{{23, 4}, {23, 3}}) == c.actions(0));
    CHECK(c.enc.set_backlight(s, 0, true) == AtomCall::Ok && c.actions(0).back() == std::make_pair(23u, 2u));
    CHECK(((c.mmio.peek(c.s(2)) >> 8) & 0xff) == 0);
  }
}

void dpms_dig_orders() {
  {
    // DCE5 eDP: SETUP, SETUP_PANEL_MODE, panel power on, transmitter enable, training, video on, BLON; scratch DPMS untouched (DCE4+).
    Card c(Family::Barts);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 4);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.connector = AtomConnector::Edp, s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.dig = 0, s.panel_mode = 0x01;
    s.dpcd_revision = 0x12, s.audio = true;
    c.hooks.hpd_after = 0;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok);
    CHECK((Actions{{4, 0x0f}, {4, 0x10}, {76, 0x0c}, {76, 0x01}, {4, 0x08}, {4, 0x09}, {4, 0x0a}, {4, 0x0b}, {4, 0x0d}, {76, 0x03}}) == c.actions());
    CHECK(F::u8(c.atom.runs[1], 4) == 0x01);   // the panel mode
    CHECK(c.hooks.audio_on == 1);
    // With the GPU's backlight: the level instead of a bare BLON.
    c.atom.runs.clear();
    CHECK(c.enc.dpms(s, true, c.hooks, 0x90, true) == AtomCall::Ok);
    CHECK(c.actions().size() == 11 && c.actions()[9] == std::make_pair(76u, 4u) && c.actions()[10] == std::make_pair(76u, 3u));
    // Off: video off, BLOFF, sink D3, transmitter disable, panel power off.
    c.atom.runs.clear();
    c.log.clear();
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok);
    CHECK((Actions{{4, 0x0c}, {76, 0x02}, {76, 0x00}, {76, 0x0d}}) == c.actions());
    CHECK(c.log.in_order({"atom 76 " + F::text(c.atom.runs[1].args), "dpcd 600 02", "atom 76 " + F::text(c.atom.runs[2].args)}));
    CHECK(c.hooks.audio_off == 1);
    // Training that fails is reported; every other step still runs.
    c.atom.runs.clear();
    c.hooks.train_ok = false;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Failed && c.actions().size() == 10);
  }
  {
    // DCE4.1 with an external encoder: its ENCODER_SETUP after the panel mode, ENABLE at the end; DISABLE first on the way off.
    Card c(Family::Palm, flag::kIgp);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 3);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    c.atom.table(cmd::kExternalEncoderControl, 2, 3);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 2);
    s.dig = 0, s.ext_encoder_enum = 1, s.bridge_object_id = static_cast<uint8_t>(d::kEncoderObjectIdNutmeg);
    c.hooks.train_commands.clear();
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok);
    CHECK((Actions{{4, 0x0f}, {4, 0x10}, {50, 0x0f}, {76, 0x01}, {4, 0x0d}, {50, 0x01}}) == c.actions());
    c.atom.runs.clear();
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok);
    CHECK((Actions{{4, 0x0c}, {50, 0x00}, {76, 0x00}}) == c.actions());
  }
  {
    // DCE4 (Cedar) with a Travis bridge driving an LCD: the sink's D3 after the transmitter disable; without Travis, before it.
    Card c(Family::Cedar);
    c.atom.table(cmd::kDIGxEncoderControl, 1, 3);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.dig = 0, s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.dpcd_revision = 0x11;
    s.bridge_object_id = static_cast<uint8_t>(d::kEncoderObjectIdTravis), s.connector = AtomConnector::Lvds;
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok);
    const std::string disable = "atom 76 " + F::text(c.atom.runs[2].args);
    CHECK(F::u8(c.atom.runs[2], 3) == 0x00 && c.log.in_order({disable, "dpcd 600 02"}));
    c.log.clear(), c.atom.runs.clear();
    s.bridge_object_id = 0;
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok);
    CHECK(c.log.in_order({"dpcd 600 02", "atom 76 " + F::text(c.atom.runs[2].args)}));
    // A DPCD 1.0 sink, or no AUX: no SET_POWER write.
    c.log.clear(), s.dpcd_revision = 0x10;
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok && !c.log.contains("dpcd 600 02"));
    // DCE4 on: SETUP only, then the transmitter.
    c.atom.runs.clear();
    c.hooks.train_commands.clear();
    s.devices = s.active_device = d::kAtomDeviceDfp1Support;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && (Actions{{4, 0x0f}, {76, 0x01}, {4, 0x0d}}) == c.actions());
  }
  {
    // Before DCE4 (RV730): encoder ENABLE and transmitter SETUP; off: transmitter then encoder DISABLE; the scratch DPMS bit.
    Card c(Family::RV730);
    c.atom.table(cmd::kDIG1EncoderControl, 1, 3);
    c.atom.table(cmd::kDIG2EncoderControl, 1, 3);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 108000);
    s.dig = 1;
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok && (Actions{{76, 0x00}, {75, 0x00}}) == c.actions());
    CHECK((c.mmio.peek(c.s(2)) & 0x10000) != 0);
    c.atom.runs.clear();
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && (Actions{{75, 0x01}, {76, 0x0a}, {76, 0x01}}) == c.actions());
    CHECK((c.mmio.peek(c.s(2)) & 0x10000) == 0);
    // DP before DCE4: no video-on, except on the iMac11,1.
    AtomEncoderState p = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    p.dig = 0;
    c.hooks.train_commands.clear();
    c.atom.runs.clear();
    CHECK(c.enc.dpms(p, true, c.hooks) == AtomCall::Ok && c.actions().size() == 3);
    p.apple = AppleBoard::IMac11_1;
    c.atom.runs.clear();
    CHECK(c.enc.dpms(p, true, c.hooks) == AtomCall::Ok && c.actions().size() == 4 && c.actions().back() == std::make_pair(74u, 0x0du));
    // A failing first step does not stop the rest; the first failure is returned.
    c.atom.runs.clear();
    c.atom.fail_run = 0;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Failed && c.actions().size() == 3);
    c.atom.fail_run = -1;
  }
  {
    // Apple DCE3.2 LCD: the panel power sequencer (0x7b0c) re-enabled when it is off, left alone when on.
    Card c(Family::RV730, flag::kPcie | flag::kMobility, 0x9480, 0x106b, 0x00b6);
    c.atom.table(cmd::kDIG1EncoderControl, 1, 3);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 108000);
    s.devices = s.active_device = d::kAtomDeviceLcd1Support, s.dig = 0, s.connector = AtomConnector::Lvds;
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeLvds);
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && c.mmio.peek(0x7b0c) == 0x10201);
    CHECK(c.actions().back() == std::make_pair(76u, 3u));
    c.mmio.poke(0x7b0c, 0x1);
    const size_t writes = c.mmio.writes_to(0x7b0c).size();
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && c.mmio.writes_to(0x7b0c).size() == writes);
  }
}

void dpms_other_orders() {
  {
    // Pre-DIG LVDS on AVIVO: OutputControl enable then BLON; off: disable then BLOFF; the GPU's backlight on the way on.
    Card c(Family::RV515);
    c.have_outputs();
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvds), s.devices = s.active_device = d::kAtomDeviceLcd1Support;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && (Actions{{23, 1}, {23, 3}}) == c.actions(0));
    c.atom.runs.clear();
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok && (Actions{{23, 0}, {23, 2}}) == c.actions(0));
    c.atom.runs.clear();
    CHECK(c.enc.dpms(s, true, c.hooks, 0x40, true) == AtomCall::Ok && (Actions{{23, 1}, {23, 4}, {23, 3}}) == c.actions(0));
    // A TMDS output: enable only.
    AtomEncoderState t = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpTmds1), 108000);
    c.atom.runs.clear();
    CHECK(c.enc.dpms(t, true, c.hooks) == AtomCall::Ok && (Actions{{66, 1}}) == c.actions(0));
    // The KLDSCP DVO before DCE3 goes through OutputControl.
    t.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1);
    c.atom.runs.clear();
    CHECK(c.enc.dpms(t, true, c.hooks) == AtomCall::Ok && (Actions{{26, 1}}) == c.actions(0));
    AtomEncoderState bad;
    bad.encoder_object_id = 0x55;
    CHECK(c.enc.dpms(bad, true, c.hooks) == AtomCall::BadArgument);
  }
  {
    // DCE5: the DAC1 and the DVO run their encoder tables for DPMS; the DAC2 its OutputControl.
    Card c(Family::Barts);
    c.have_outputs();
    c.atom.table(cmd::kDVOEncoderControl, 1, 3);
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1), s.devices = s.active_device = d::kAtomDeviceCrt1Support;
    s.pixel_clock_khz = 106500;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDAC1EncoderControl && c.last() == "9a290101");
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac2), s.devices = s.active_device = d::kAtomDeviceCrt2Support;
    CHECK(c.enc.dpms(s, false, c.hooks) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDAC2OutputControl);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1), s.devices = s.active_device = d::kAtomDeviceDfp2Support;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && c.atom.runs.back().index == cmd::kDVOEncoderControl && F::u8(c.atom.runs.back(), 3) == 1);
  }
  {
    // DCE3/DCE4: the KLDSCP DVO follows the DIG order with DVOOutputControl as its transmitter.
    Card c(Family::RV620);
    c.atom.table(cmd::kDIG1EncoderControl, 1, 1);
    c.atom.table(cmd::kDVOOutputControl, 1, 1);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDvo1), 108000);
    s.devices = s.active_device = d::kAtomDeviceDfp2Support, s.dig = 0;
    CHECK(c.enc.dpms(s, true, c.hooks) == AtomCall::Ok && (Actions{{74, 1}, {26, 0x0a}, {26, 1}}) == c.actions());
  }
}

void prepare_mode_set_disable() {
  {
    Card c(Family::Barts);
    c.atom.table(cmd::kSelectCRTCSource, 1, 2);
    AmdRadeonDigBlocks blocks;
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy1), 148500);
    s.link_b = true, s.crtc = 1, s.dig = 5;
    uint8_t five = 0;
    bool held = false;
    AtomDigPick p;
    p.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy2), p.link_b = true;
    CHECK(blocks.acquire(c.chip, p, &five, &held) && five == 5);
    c.mmio.poke(c.s(6), atom_scratch::kS6AccMode);
    CHECK(c.enc.prepare(s, blocks, c.hooks) == AtomCall::Ok);
    // The old DIG (5) was released, 3 taken; the output lock is on; SelectCRTC_Source names DIG4; the router and the FMT block ran.
    CHECK(s.dig == 3 && blocks.held() == (1u << 3));
    CHECK((c.mmio.peek(c.s(6)) & atom_scratch::kS6CriticalState) != 0 && (c.mmio.peek(c.s(6)) & atom_scratch::kS6AccMode) == 0);
    CHECK(c.atom.runs.size() == 1 && c.last() == "010b0200" && c.hooks.router == 1 && c.hooks.fmt == 1);
    // Mode set of a DIG output: DPMS off (nothing here: no tables), no YUV on DCE4+, the interleave bit for an interlaced mode.
    c.atom.runs.clear();
    c.atom.table(cmd::kDIGxEncoderControl, 1, 4);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    CHECK(c.enc.mode_set(s, true, c.hooks) == AtomCall::Ok);
    CHECK((Actions{{76, 0}}) == c.actions());
    CHECK(c.mmio.peek(0x6b00 + 0x0c00) == 1);   // DATA_FORMAT of CRTC 1 (DCE4 offsets): interleave on
    // Commit: DPMS on, output lock off.
    c.atom.runs.clear();
    CHECK(c.enc.commit(s, c.hooks) == AtomCall::Ok && c.actions().size() == 3);
    CHECK((c.mmio.peek(c.s(6)) & atom_scratch::kS6CriticalState) == 0 && (c.mmio.peek(c.s(6)) & atom_scratch::kS6AccMode) != 0);
    // Disable: DPMS off, HDMI off for an HDMI output, the DIG released.
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi);
    c.atom.runs.clear();
    CHECK(c.enc.disable(s, blocks, c.hooks, false) == AtomCall::Ok && c.actions().size() == 1);
    CHECK(s.dig == kAtomNoDig && s.active_device == 0 && blocks.held() == 0 && c.hooks.hdmi_off == 1);
    // A failing router does not stop prepare.
    s.active_device = d::kAtomDeviceDfp1Support, s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDvi);
    c.hooks.router_ok = false;
    CHECK(c.enc.prepare(s, blocks, c.hooks) == AtomCall::Failed && s.dig == 3 && c.hooks.fmt == 2);
  }
  {
    // Mode set on AVIVO before DCE4: DAC2 driving TV: DPMS off, YUV on, DAC enable, TV enable; no interleave write for TV.
    Card c(Family::RV515);
    c.have({cmd::kTV1OutputControl, cmd::kDAC2OutputControl, cmd::kEnableYUV, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl});
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac2);
    s.devices = d::kAtomDeviceTv1Support | d::kAtomDeviceCrt2Support, s.active_device = d::kAtomDeviceTv1Support;
    s.tv_standard = static_cast<uint8_t>(d::kAtomTvPal), s.pixel_clock_khz = 13500, s.crtc = 1;
    CHECK(c.enc.mode_set(s, false, c.hooks) == AtomCall::Ok);
    std::vector<uint32_t> order;
    for (const F::Run& r : c.atom.runs) order.push_back(r.index);
    CHECK((std::vector<uint32_t>{cmd::kTV1OutputControl, cmd::kEnableYUV, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl}) == order);
    CHECK(F::u8(c.atom.runs[1], 0) == 1 && F::u8(c.atom.runs[2], 2) == d::kAtomDac1Pal && F::u8(c.atom.runs[3], 2) == d::kAtomTvPal);
    CHECK(c.mmio.writes_to(0x6528 + 0x800).empty());
    // Driving the CRT of the same DAC: YUV off, TV off; the interleave bit written (0 for progressive, 1 interlaced).
    c.atom.runs.clear();
    s.active_device = d::kAtomDeviceCrt2Support;
    CHECK(c.enc.mode_set(s, true, c.hooks) == AtomCall::Ok);
    CHECK(F::u8(c.atom.runs[1], 0) == 0 && F::u8(c.atom.runs[3], 3) == 0);
    CHECK(c.mmio.peek(0x6528 + 0x800) == 1);
    // Disable: DAC and TV tables off.
    c.atom.runs.clear();
    AmdRadeonDigBlocks blocks;
    CHECK(c.enc.disable(s, blocks, c.hooks, false) == AtomCall::Ok);
    CHECK(c.atom.runs.size() == 3 && c.atom.runs[1].index == cmd::kDAC2EncoderControl && c.atom.runs[2].index == cmd::kTVEncoderControl);
    CHECK(s.active_device == 0);
  }
  {
    // The 0x71c5 Apple laptop: LVTMA truncation and spatial dither cleared for its LCD; LVTM1's LVDS table; the audio mode set for HDMI.
    Card c(Family::RV530, flag::kPcie | flag::kMobility, 0x71c5, 0x106b, 0x0080);
    c.have_outputs();
    c.atom.table(cmd::kLVDSEncoderControl, 1, 2);
    c.mmio.poke(0x7a94, 0x111);
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalLvtm1), s.devices = s.active_device = d::kAtomDeviceLcd1Support;
    s.pixel_clock_khz = 71000;
    CHECK(c.enc.mode_set(s, false, c.hooks) == AtomCall::Ok && c.mmio.peek(0x7a94) == 0x010);
    CHECK(c.atom.runs.back().index == cmd::kLVDSEncoderControl);
    // Another board: untouched.
    Card o(Family::RV530, flag::kPcie, 0x71c5, 0x1002, 0x0080);
    o.have_outputs();
    o.atom.table(cmd::kLVDSEncoderControl, 1, 2);
    o.mmio.poke(0x7a94, 0x111);
    CHECK(o.enc.mode_set(s, false, o.hooks) == AtomCall::Ok && o.mmio.peek(0x7a94) == 0x111);
    AtomEncoderState h = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpTmds1), 74250);
    h.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeHdmi), h.audio = true;
    o.atom.table(cmd::kTMDS1EncoderControl, 1, 2);
    CHECK(o.enc.mode_set(h, false, o.hooks) == AtomCall::Ok && o.hooks.audio_modes == 1 && o.hooks.audio_off == 1);
  }
  {
    // Before DCE3 an encoder another connector still uses is left on at disable.
    Card c(Family::R420);
    c.have_outputs();
    AmdRadeonDigBlocks blocks;
    c.atom.table(cmd::kTMDS1EncoderControl, 1, 1);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalTmds1), 108000);
    CHECK(c.enc.disable(s, blocks, c.hooks, true) == AtomCall::Ok && c.atom.runs.empty() && s.active_device == 0);
    s.active_device = d::kAtomDeviceDfp1Support;
    CHECK(c.enc.disable(s, blocks, c.hooks, false) == AtomCall::Ok && c.atom.runs.size() == 2);
  }
  {
    // DP MST keeps its DIG at disable.
    Card c(Family::Tahiti);
    c.have_outputs();
    c.atom.table(cmd::kDIGxEncoderControl, 1, 5);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 6);
    AmdRadeonDigBlocks blocks;
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.encoder_mode = static_cast<uint8_t>(d::kAtomEncoderModeDpMst), s.dig = 0;
    CHECK(c.enc.disable(s, blocks, c.hooks, false) == AtomCall::Ok && s.dig == 0 && s.active_device != 0);
  }
}

void init_and_detect() {
  {
    Card c(Family::Palm, flag::kIgp);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    c.atom.table(cmd::kExternalEncoderControl, 2, 3);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 4);
    s.ext_encoder_enum = 1;
    CHECK(c.enc.init(s) == AtomCall::Ok && (Actions{{76, 7}, {50, 7}}) == c.actions());
    CHECK(F::u16(c.atom.runs[0], 0) == d::kConnectorObjectIdDisplayport && F::u16(c.atom.runs[1], 0) == d::kConnectorObjectIdDisplayport);
    c.atom.runs.clear();
    CHECK(c.enc.external_ddc_setup(s) == AtomCall::Ok && (Actions{{50, 0x14}}) == c.actions());
  }
  {
    // DCE5: only the transmitter INIT; a DAC: nothing.
    Card c(Family::Barts);
    c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 4);
    AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 108000);
    s.ext_encoder_enum = 1;
    CHECK(c.enc.init(s) == AtomCall::Ok && (Actions{{76, 7}}) == c.actions());
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1);
    c.atom.runs.clear();
    CHECK(c.enc.init(s) == AtomCall::Ok && c.atom.runs.empty());
  }
  {
    // DAC load detection: the device to probe, DAC A/B, YPrPb from crev 3, then the BIOS_0 bits.
    Card c(Family::RV515);
    c.atom.table(cmd::kDACLoadDetection, 1, 3);
    AtomEncoderState s;
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac2);
    s.devices = d::kAtomDeviceCrt2Support | d::kAtomDeviceTv1Support | d::kAtomDeviceCvSupport;
    uint32_t bios0 = 0;
    c.atom.answer = [&](uint32_t index, AtomArgs&, std::vector<uint8_t>&) {
      if (index == cmd::kDACLoadDetection) c.mmio.poke(c.s(0), bios0);
    };
    bios0 = d::kAtomS0Crt2Color;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCrt2Support) == AtomDetect::Connected && c.last() == "10000100");
    bios0 = d::kAtomS0Crt1Color;   // another DAC's bit
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCrt2Support) == AtomDetect::Disconnected);
    bios0 = d::kAtomS0Tv1SvideoA;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceTv1Support) == AtomDetect::Connected && c.last() == "04000101");
    bios0 = d::kAtomS0Tv1Composite;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceTv1Support) == AtomDetect::Connected);
    bios0 = d::kAtomS0CvA;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCvSupport) == AtomDetect::Connected && c.last() == "00010101");
    bios0 = 0;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCvSupport) == AtomDetect::Disconnected);
    // crev 2: no YPrPb; DAC A for the DAC1.
    c.atom.table(cmd::kDACLoadDetection, 1, 2);
    s.encoder_object_id = static_cast<uint8_t>(d::kEncoderObjectIdInternalKldscpDac1), s.devices = d::kAtomDeviceCrt1Support | d::kAtomDeviceCvSupport;
    bios0 = d::kAtomS0Cv;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCvSupport) == AtomDetect::Connected && c.last() == "00010000");
    bios0 = d::kAtomS0Crt1Mono;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCrt1Support | d::kAtomDeviceCvSupport) == AtomDetect::Connected && c.last() == "01000000");
    // A failing table, a missing table, an encoder without analog devices: unknown.
    c.atom.fail_run = static_cast<int>(c.atom.runs.size());
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Unknown);
    c.atom.fail_run = -1;
    s.devices = d::kAtomDeviceDfp1Support;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceDfp1Support) == AtomDetect::Unknown);
    c.atom.tables.clear();
    s.devices = d::kAtomDeviceCrt1Support;
    CHECK(c.enc.dac_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Unknown);
    CHECK(AmdRadeonAtomEncoder::load_present(0x3000, d::kAtomDeviceCvSupport) && !AmdRadeonAtomEncoder::load_present(0x3000, d::kAtomDeviceCrt1Support));
  }
  {
    // The DP-to-VGA bridge (DCE4 and later): DACLOAD_DETECTION through ExternalEncoderControl, then BIOS_0.
    Card c(Family::Cedar);
    c.atom.table(cmd::kExternalEncoderControl, 2, 3);
    AtomEncoderState s = dp_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 270000, 1);
    s.ext_encoder_enum = 1;
    c.atom.answer = [&](uint32_t, AtomArgs&, std::vector<uint8_t>&) { c.mmio.poke(c.s(0), d::kAtomS0Crt1Color); };
    CHECK(c.enc.bridge_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Connected && F::u8(c.atom.runs.back(), 3) == 0x12);
    c.atom.answer = [&](uint32_t, AtomArgs&, std::vector<uint8_t>&) { c.mmio.poke(c.s(0), 0); };
    CHECK(c.enc.bridge_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Disconnected);
    CHECK(c.enc.bridge_detect(s, d::kAtomDeviceDfp1Support) == AtomDetect::Unknown);
    s.ext_encoder_enum = 0;
    CHECK(c.enc.bridge_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Unknown);
    Card r(Family::RV730);
    s.ext_encoder_enum = 1;
    CHECK(r.enc.bridge_detect(s, d::kAtomDeviceCrt1Support) == AtomDetect::Unknown && r.atom.runs.empty());
  }
}

void dpms_threads() {
  // Four encoders of one card switching DPMS from four threads: the scratch DPMS bits and the BIOS scratch lock see every update;
  // the one interpreter sees whole runs.
  Card c(Family::RV730);
  c.atom.table(cmd::kDIG1EncoderControl, 1, 3);
  c.atom.table(cmd::kDIG2EncoderControl, 1, 3);
  c.atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
  c.atom.log = nullptr;
  c.mmio.clear_log();
  std::vector<std::thread> threads;
  std::mutex m;
  int bad = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      Hooks hooks;
      AtomEncoderState s = dvi_state(static_cast<uint8_t>(d::kEncoderObjectIdInternalUniphy), 108000);
      s.dig = static_cast<uint8_t>(t & 1);
      s.devices = s.active_device = (t & 2) ? d::kAtomDeviceDfp2Support : d::kAtomDeviceDfp1Support;
      for (int n = 0; n < 200; ++n) {
        if (c.enc.dpms(s, (n & 1) != 0, hooks) != AtomCall::Ok || c.enc.set_backlight(s, 1, true) != AtomCall::NotApplicable) {
          std::lock_guard<std::mutex> g(m);
          ++bad;
        }
      }
    });
  }
  for (auto& th : threads) th.join();
  // Per thread 100 offs (transmitter and encoder disable) and 100 ons (encoder enable, transmitter setup and enable).
  CHECK(bad == 0 && c.atom.runs.size() == 4u * (100u * 2u + 100u * 3u));
  // The last call of every thread was DPMS on: the DPMS-off bit is clear.
  CHECK((c.mmio.peek(c.s(2)) & 0x10000) == 0);
}

}  // namespace

int main() {
  encoder_modes();
  link_and_bpc();
  dig_assignment();
  dig_blocks_threads();
  dig_encoder_forms();
  transmitter_forms();
  external_encoder_forms();
  analog_and_legacy_tables();
  output_tables();
  yuv_routing();
  crtc_source();
  dp_service_tables();
  edp_power_and_backlight();
  dpms_dig_orders();
  dpms_other_orders();
  prepare_mode_set_disable();
  init_and_detect();
  dpms_threads();
  if (g_failed) {
    printf("AmdRadeonAtomEncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAtomEncoderTest: all passed\n");
  return 0;
}
