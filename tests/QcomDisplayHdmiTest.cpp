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

// The HDMI transmitter core (DisplayMdpDpu.md 7.8 step 4, 12.5, 13.5) against a register model of the HDMI block: the timing
// registers for 1080p60, 720p60, 1080i (second field), the polarities and the field limits (a 4K timing whose ACTIVE_H end needs 13
// bits is refused); the AVI infoframe words (checksum low in AVI_INFO0, version in AVI_INFO3 [31:24]) for a hand-built frame and for
// hardware::Hdmi's frame of a CEA mode; the audio infoframe built and written; INFOFRAME_CTRL0/1 bits kept for other packets; HDMI_CTRL
// for HDMI and DVI sinks and power off with the 20 ms wait and the `extp` clock; the N/CTS of the public HDMI table for 25.2, 74.25
// and 148.5 MHz and every sample rate with its multiplier; the audio enable and disable read-modify-writes; and the refusals.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
namespace r = hardware::qcom_display::hdmi_reg::hdmi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static HdmiTiming t1080p() {
  HdmiTiming t{};
  t.hdisplay = 1920; t.hsync_start = 2008; t.hsync_end = 2052; t.htotal = 2200;
  t.vdisplay = 1080; t.vsync_start = 1084; t.vsync_end = 1089; t.vtotal = 1125;
  return t;
}

static void test_timing() {
  HdmiTimingRegisters regs{};
  CHECK(hdmi_timing_registers(t1080p(), &regs));
  CHECK(regs.total == (1124u << 16 | 2199u));
  CHECK(regs.active_h == (2112u << 16 | 192u));        // start 2200 - 2008, end start + 1920
  CHECK(regs.active_v == (1120u << 16 | 40u));         // start 1125 - 1084 - 1, end start + 1080
  CHECK(regs.vsync_total_f2 == 0 && regs.active_v_f2 == 0 && regs.frame_ctrl == 0);
  // 720p60 with negative syncs (as a test of the polarity bits).
  HdmiTiming t{};
  t.hdisplay = 1280; t.hsync_start = 1390; t.hsync_end = 1430; t.htotal = 1650;
  t.vdisplay = 720; t.vsync_start = 725; t.vsync_end = 730; t.vtotal = 750; t.hsync_low = true; t.vsync_low = true;
  CHECK(hdmi_timing_registers(t, &regs));
  CHECK(regs.total == (749u << 16 | 1649u) && regs.active_h == (1540u << 16 | 260u) && regs.active_v == (744u << 16 | 24u));
  CHECK(regs.frame_ctrl == (r::kFrameCtrlHsyncLow | r::kFrameCtrlVsyncLow));
  // 1080i: the second field registers.
  t = t1080p();
  t.vsync_end = 1094; t.interlaced = true;
  CHECK(hdmi_timing_registers(t, &regs));
  CHECK(regs.vsync_total_f2 == 1125 && regs.active_v_f2 == (1121u << 16 | 41u) && regs.frame_ctrl == r::kFrameCtrlInterlacedEn);
  // Refused.
  HdmiTiming k{};
  k.hdisplay = 3840; k.hsync_start = 4016; k.hsync_end = 4104; k.htotal = 4400;
  k.vdisplay = 2160; k.vsync_start = 2168; k.vsync_end = 2178; k.vtotal = 2250;
  CHECK(!hdmi_timing_registers(k, &regs));   // ACTIVE_H end 4224 does not fit 12 bits
  HdmiTiming bad = t1080p(); bad.hdisplay = 0; CHECK(!hdmi_timing_registers(bad, &regs));
  bad = t1080p(); bad.hsync_start = 1900; CHECK(!hdmi_timing_registers(bad, &regs));
  bad = t1080p(); bad.htotal = 2052; CHECK(!hdmi_timing_registers(bad, &regs));
  bad = t1080p(); bad.vsync_end = 1083; CHECK(!hdmi_timing_registers(bad, &regs));
  bad = t1080p(); bad.vtotal = 9000; CHECK(!hdmi_timing_registers(bad, &regs));
  CHECK(!hdmi_timing_registers(t1080p(), nullptr));
}

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  RegisterModel regs{"hdmi", 0x400, &log};
  PlatformDevice device;
  HdmiTx tx;
  explicit Rig(bool extp = true) : device(make(extp)), tx(regs, time, resources, device) {}
  static PlatformDevice make(bool extp) {
    PlatformDevice d = FakePlatformBus::make("hdmi-tx@fd922100", "qcom,hdmi-tx-8974");
    for (const char* c : {"mdp_core", "iface", "core", "alt_iface"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
    if (extp) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "extp", 2);
    return d;
  }
};

static void test_tx_registers() {
  Rig t;
  CHECK(t.tx.set_timing(t1080p()) == HdmiError::None);
  CHECK(t.regs.peek(r::kTotal) == (1124u << 16 | 2199u) && t.regs.peek(r::kActiveHsync) == (2112u << 16 | 192u));
  CHECK(t.regs.peek(r::kActiveVsync) == (1120u << 16 | 40u) && t.regs.peek(r::kFrameCtrl) == 0);
  CHECK(t.regs.writes_to(r::kVsyncTotalF2) == std::vector<uint64_t>({0}) && t.regs.writes_to(r::kVsyncActiveF2) == std::vector<uint64_t>({0}));
  HdmiTiming bad = t1080p(); bad.vdisplay = 0;
  const uint64_t before = t.regs.write_count();
  CHECK(t.tx.set_timing(bad) == HdmiError::BadArgument && t.regs.write_count() == before);

  // A hand-built AVI frame: header 82 02 0d, checksum, data 0x10 .. 0x1c.
  uint8_t avi[17] = {0x82, 0x02, 0x0d, 0};
  for (uint32_t i = 0; i < 13; ++i) avi[4 + i] = static_cast<uint8_t>(0x10 + i);
  uint32_t sum = 0;
  for (uint8_t b : avi) sum += b;
  avi[3] = static_cast<uint8_t>(0x100 - (sum & 0xff));
  t.regs.poke(r::kInfoframeCtrl0, r::kInfoframeCtrl0AudioInfoSend);          // another packet stays
  t.regs.poke(r::kInfoframeCtrl1, 0x3f | 5u << 8);                            // a stale AVI line, an audio line
  CHECK(t.tx.write_avi_infoframe(ArrayView<const uint8_t>(avi, 17)) == HdmiError::None);
  CHECK(t.regs.peek(r::kAviInfo) == (uint32_t{avi[3]} | 0x10u << 8 | 0x11u << 16 | 0x12u << 24));
  CHECK(t.regs.peek(r::kAviInfo + 4) == 0x16151413u && t.regs.peek(r::kAviInfo + 8) == 0x1a191817u);
  CHECK(t.regs.peek(r::kAviInfo + 12) == (0x1cu << 8 | 0x1bu | 0x02u << 24));
  CHECK(t.regs.peek(r::kInfoframeCtrl0) == (r::kInfoframeCtrl0AudioInfoSend | r::kInfoframeCtrl0AviSend | r::kInfoframeCtrl0AviCont));
  CHECK(t.regs.peek(r::kInfoframeCtrl1) == (1u | 5u << 8));
  // The clear happens before the words are written.
  {
    int64_t cleared = -1, first_word = -1;
    const auto& w = t.regs.writes();
    for (uint64_t i = 0; i < w.size(); ++i) {
      if (cleared < 0 && w[i].offset == r::kInfoframeCtrl0 && w[i].value == r::kInfoframeCtrl0AudioInfoSend) cleared = static_cast<int64_t>(i);
      if (first_word < 0 && w[i].offset == r::kAviInfo) first_word = static_cast<int64_t>(i);
    }
    CHECK(cleared >= 0 && first_word > cleared);
  }
  // Wrong checksum, type or size: nothing written.
  const uint64_t n = t.regs.write_count();
  avi[3] ^= 1;
  CHECK(t.tx.write_avi_infoframe(ArrayView<const uint8_t>(avi, 17)) == HdmiError::BadArgument);
  avi[3] ^= 1; avi[0] = 0x84;
  CHECK(t.tx.write_avi_infoframe(ArrayView<const uint8_t>(avi, 17)) == HdmiError::BadArgument);
  avi[0] = 0x82;
  CHECK(t.tx.write_avi_infoframe(ArrayView<const uint8_t>(avi, 16)) == HdmiError::BadArgument && t.regs.write_count() == n);
  // hardware::Hdmi's frame for 1080p60 (VIC 16).
  hardware::HdmiMode mode{};
  mode.clock_khz = 148'500; mode.hdisplay = 1920; mode.vdisplay = 1080; mode.htotal = 2200; mode.vtotal = 1125;
  CHECK(t.tx.write_avi_for_mode(mode) == HdmiError::None);
  uint8_t ref[17] = {};
  hardware::Hdmi::avi_infoframe(mode, ByteView(ref, 17));
  CHECK(((t.regs.peek(r::kAviInfo + 12) >> 24) & 0xff) == ref[1] && (t.regs.peek(r::kAviInfo) & 0xff) == ref[3]);
  CHECK(((t.regs.peek(r::kAviInfo + 4) >> 24) & 0xff) == ref[10]);   // byte 7 of the data (PB7 = VIC position 4 + 3)
  t.tx.clear_avi_infoframe();
  CHECK((t.regs.peek(r::kInfoframeCtrl0) & 3) == 0 && (t.regs.peek(r::kInfoframeCtrl1) & 0x3f) == 0);

  // The audio infoframe: 6 channels, CA 0x0b, 5 dB, down-mix inhibited.
  uint8_t audio[14] = {};
  HdmiAudioInfo info{};
  info.channels = 6; info.speaker_allocation = 0x0b; info.level_shift_db = 5; info.downmix_inhibit = true;
  CHECK(build_hdmi_audio_infoframe(info, ByteView(audio, 14)));
  CHECK(audio[0] == 0x84 && audio[1] == 1 && audio[2] == 10 && audio[4] == 5 && audio[7] == 0x0b && audio[8] == (5u << 3 | 0x80));
  sum = 0;
  for (uint8_t b : audio) sum += b;
  CHECK((sum & 0xff) == 0);
  CHECK(t.tx.write_audio_infoframe(ArrayView<const uint8_t>(audio, 14)) == HdmiError::None);
  CHECK(t.regs.peek(r::kAudioInfo0) == (uint32_t{audio[3]} | 5u << 8));
  CHECK(t.regs.peek(r::kAudioInfo1) == (0x0bu | (5u << 3 | 0x80u) << 8));
  CHECK(((t.regs.peek(r::kAudioInfo0) & r::kAudioInfo0CcMask) >> r::kAudioInfo0CcShift) == 5);
  CHECK(((t.regs.peek(r::kAudioInfo1) & r::kAudioInfo1LsvMask) >> r::kAudioInfo1LsvShift) == 5 && (t.regs.peek(r::kAudioInfo1) & r::kAudioInfo1DmInh));
  CHECK((t.regs.peek(r::kInfoframeCtrl0) & 0xf0) == 0xf0 && (t.regs.peek(r::kInfoframeCtrl1) & 0x3f00) == 0);
  t.tx.clear_audio_infoframe();
  CHECK((t.regs.peek(r::kInfoframeCtrl0) & 0xf0) == 0);
  info.channels = 9; CHECK(!build_hdmi_audio_infoframe(info, ByteView(audio, 14)));
  info.channels = 2; info.level_shift_db = 16; CHECK(!build_hdmi_audio_infoframe(info, ByteView(audio, 14)));
  info.level_shift_db = 0; CHECK(!build_hdmi_audio_infoframe(info, ByteView(audio, 13)));
  audio[3] ^= 0x40;
  CHECK(t.tx.write_audio_infoframe(ArrayView<const uint8_t>(audio, 14)) == HdmiError::BadArgument);
}

static void test_power() {
  Rig t;
  CHECK(t.tx.power_on(148'500) == HdmiError::None && t.tx.powered());
  CHECK(t.resources.enable_count(t.device, "extp") == 1 && t.resources.rate(t.device, "extp") == 148'500'000);
  t.regs.clear_log();
  t.tx.set_mode(true, true);
  CHECK(t.regs.writes_to(r::kCtrl) == std::vector<uint64_t>({r::kCtrlEnable | r::kCtrlHdmi}));
  t.regs.clear_log();
  t.tx.set_mode(true, false);   // DVI
  CHECK(t.regs.writes_to(r::kCtrl) == std::vector<uint64_t>({r::kCtrlEnable | r::kCtrlHdmi, r::kCtrlEnable}));
  t.regs.clear_log();
  const uint64_t start = t.time.total_delay_us();
  t.tx.power_off();
  CHECK(t.regs.writes_to(r::kCtrl) == std::vector<uint64_t>({r::kCtrlHdmi}) && t.time.total_delay_us() - start == 20'000);
  CHECK(t.resources.enable_count(t.device, "extp") == 0 && !t.tx.powered() && t.resources.unbalanced == 0);
  CHECK(t.log.in_order({"hdmi w 0x0 0x2", "delay 20000"}));
  CHECK(t.tx.power_on(0) == HdmiError::BadArgument);
  // No extp clock: nothing to turn on.
  Rig none(false);
  CHECK(none.tx.power_on(74'250) == HdmiError::None && none.resources.all_off());
  none.tx.power_off();
  // A fixed clock that cannot take the rate is used as it is; a clock that does not enable is an error.
  Rig fixed;
  fixed.resources.fail("clock_set_rate", "extp", FakeResourceControl::Status::Unsupported);
  CHECK(fixed.tx.power_on(74'250) == HdmiError::None && fixed.resources.enable_count(fixed.device, "extp") == 1);
  Rig broken;
  broken.resources.fail("clock_enable", "extp", FakeResourceControl::Status::Failed);
  CHECK(broken.tx.power_on(74'250) == HdmiError::Resource && !broken.tx.powered() && broken.resources.all_off());
  Rig refused;
  refused.resources.fail("clock_set_rate", "extp", FakeResourceControl::Status::Failed);
  CHECK(refused.tx.power_on(74'250) == HdmiError::Resource && refused.resources.all_off());
}

static void test_acr_values() {
  struct Row { uint32_t khz, n32, cts32, n44, cts44, n48, cts48; };
  // The recommended values of the HDMI specification (N and CTS for 32, 44.1 and 48 kHz).
  const Row rows[] = {{25'200, 4096, 25'200, 6272, 28'000, 6144, 25'200},
                      {74'250, 4096, 74'250, 6272, 82'500, 6144, 74'250},
                      {148'500, 4096, 148'500, 6272, 165'000, 6144, 148'500}};
  for (const Row& row : rows) {
    HdmiAcr a{};
    CHECK(hdmi_acr_values(32'000, row.khz, &a) && a.select == 1 && a.n == row.n32 && a.cts == row.cts32 && a.multiplier == 1);
    CHECK(hdmi_acr_values(44'100, row.khz, &a) && a.select == 2 && a.n == row.n44 && a.cts == row.cts44 && a.multiplier == 1);
    CHECK(hdmi_acr_values(48'000, row.khz, &a) && a.select == 3 && a.n == row.n48 && a.cts == row.cts48 && a.multiplier == 1);
    CHECK(hdmi_acr_values(88'200, row.khz, &a) && a.select == 2 && a.n == row.n44 && a.multiplier == 2);
    CHECK(hdmi_acr_values(96'000, row.khz, &a) && a.select == 3 && a.n == row.n48 && a.multiplier == 2);
    CHECK(hdmi_acr_values(176'400, row.khz, &a) && a.select == 2 && a.cts == row.cts44 && a.multiplier == 4);
    CHECK(hdmi_acr_values(192'000, row.khz, &a) && a.select == 3 && a.cts == row.cts48 && a.multiplier == 4);
    // 128 * fs * CTS == f * N for every base row (the HDMI relation).
    CHECK(hdmi_acr_values(48'000, row.khz, &a) && uint64_t{128} * 48'000 * a.cts == uint64_t{row.khz} * 1000 * a.n);
  }
  HdmiAcr a{};
  CHECK(!hdmi_acr_values(64'000, 74'250, &a) && !hdmi_acr_values(22'050, 74'250, &a) && !hdmi_acr_values(48'000, 0, &a));
  CHECK(!hdmi_acr_values(48'000, 74'250, nullptr));
}

static void test_audio() {
  RegisterModel regs("hdmi", 0x400);
  regs.poke(r::kAcrPktCtrl, r::kAcrPktCtrlSelectMask | 7u << 16 | 1u << 12);   // stale select and multiplier, an unrelated bit
  regs.poke(r::kVbiPktCtrl, r::kVbiPktCtrlIsrcSend);
  regs.poke(r::kAudioCfg, 0xf0 | 1u << 8);
  HdmiAudio audio(regs);
  CHECK(audio.enable(96'000, 6, 148'500, true) == HdmiError::None && audio.enabled());
  CHECK(regs.peek(r::kAcrPktCtrl) == (1u << 12 | r::kAcrPktCtrlSource | r::kAcrPktCtrlAudioPriority | 2u << 16 | 3u << 4 |
                                      r::kAcrPktCtrlCont | r::kAcrPktCtrlSend));
  CHECK(regs.peek(r::kAcr0 + 16) == (148'500u << 12) && regs.peek(r::kAcr1 + 16) == 6144);
  CHECK(regs.peek(r::kAudioPktCtrl2) == (r::kAudioPktCtrl2Layout | r::kAudioPktCtrl2Override));
  CHECK(regs.writes_to(r::kGc) == std::vector<uint64_t>({0}));
  CHECK(regs.peek(r::kVbiPktCtrl) == (r::kVbiPktCtrlIsrcSend | r::kVbiPktCtrlGcEnable | r::kVbiPktCtrlGcEveryFrame));
  CHECK(regs.peek(r::kAudioPktCtrl1) == r::kAudioPktCtrl1AudioSampleSend);
  CHECK(regs.peek(r::kAudioCfg) == (1u << 8 | 4u << 4 | 1u));
  CHECK(regs.peek(r::kAudInt) == (r::kAudIntAudFifoUrunInt | r::kAudIntAudSamDropInt));
  CHECK(audio.acr().multiplier == 2 && audio.acr().select == 3);
  // Two channels: no layout bit; 44.1 kHz at 74.25 MHz in the ACR_44 row.
  CHECK(audio.enable(44'100, 2, 74'250, true) == HdmiError::None);
  CHECK(regs.peek(r::kAudioPktCtrl2) == r::kAudioPktCtrl2Override && regs.peek(r::kAcr0 + 8) == (82'500u << 12) && regs.peek(r::kAcr1 + 8) == 6272);
  CHECK(((regs.peek(r::kAcrPktCtrl) & r::kAcrPktCtrlSelectMask) >> 4) == 2 && ((regs.peek(r::kAcrPktCtrl) >> 16) & 7) == 1);
  audio.disable();
  CHECK(!audio.enabled() && (regs.peek(r::kAcrPktCtrl) & (r::kAcrPktCtrlSelectMask | 3u)) == 0 && (regs.peek(r::kAcrPktCtrl) & (1u << 12)));
  CHECK(regs.peek(r::kVbiPktCtrl) == r::kVbiPktCtrlIsrcSend && regs.peek(r::kAudioPktCtrl1) == 0 && regs.peek(r::kAudInt) == 0);
  CHECK(regs.peek(r::kAudioCfg) == (1u << 8 | 4u << 4));
  // Refusals write nothing.
  RegisterModel quiet("quiet", 0x400);
  HdmiAudio q(quiet);
  CHECK(q.enable(48'000, 2, 74'250, false) == HdmiError::BadArgument);   // DVI
  CHECK(q.enable(48'000, 0, 74'250, true) == HdmiError::BadArgument && q.enable(48'000, 9, 74'250, true) == HdmiError::BadArgument);
  CHECK(q.enable(11'025, 2, 74'250, true) == HdmiError::BadArgument && q.enable(48'000, 2, 0, true) == HdmiError::BadArgument);
  CHECK(quiet.writes().empty() && !q.enabled());
}

int main() {
  test_timing();
  test_tx_registers();
  test_power();
  test_acr_values();
  test_audio();
  if (g_failed) { printf("QcomDisplayHdmiTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayHdmiTest: all passed\n");
  return 0;
}
