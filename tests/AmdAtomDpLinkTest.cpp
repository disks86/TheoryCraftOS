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

// Host test of AmdAtomDpLink (docs/Hardware/AMD/AtomBios.md 12.8): the link configuration search, DPEncoderService GET_SINK_TYPE, the panel
// mode and its setup, sink power, the DPCD over ProcessAuxChannelTransaction (pieces of 16 bytes, DEFER retries, NACK, short replies, AUX
// timeouts), and link training against a model of a DP sink (clock recovery and equalization, TPS3, the same-voltage and max-swing limits,
// the equalization limit, the finishing steps on success and failure, DPCD failures).
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint8_t> le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }
std::vector<uint8_t> reg_from_ps(uint32_t reg, uint8_t dword) { return {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), dword}; }
std::vector<uint8_t> reg_from_fb(uint32_t reg, uint8_t dword) { return {kMove + kDReg, attr(kSFb), lo(reg), hi(reg), dword}; }
std::vector<uint8_t> ps_from_reg(uint8_t dword, uint32_t reg) { return {kMove + kDPs, attr(kSReg), dword, lo(reg), hi(reg)}; }
std::vector<uint8_t> ps_imm(uint8_t dword, uint32_t v) { return cat({{kMove + kDPs, attr(kSImm), dword}, le32(v)}); }
std::vector<uint8_t> fb_imm(uint8_t dword, uint32_t v) { return cat({{kMove + kDFb, attr(kSImm), dword}, le32(v)}); }

constexpr uint32_t kAuxStatusReg = 0x200;
// The AUX table: logs the PS and the request header (REG 0x100, 0x101, 0x102, 0x103 <- PS0, PS1, FB1, FB2), leaves 20 reply bytes 0x11, 0x22,
// ... in FB dwords 5-9, and takes PS1 (reply status, length) from REG 0x200 (scripted per call).
std::vector<uint8_t> aux_table() {
  return cat({reg_from_ps(0x100, 0), reg_from_ps(0x101, 1), reg_from_fb(0x102, 1), reg_from_fb(0x103, 2), fb_imm(5, 0x44332211),
              fb_imm(6, 0x88776655), fb_imm(7, 0xCCBBAA99), fb_imm(8, 0x10FFEEDD), fb_imm(9, 0x14131211), ps_from_reg(1, kAuxStatusReg), {kEot}});
}
constexpr uint32_t aux_ps1(uint8_t status, uint8_t length) { return (uint32_t{status} << 8) | (uint32_t{length} << 16); }

// Echo table: REG 0x100.. <- PS0..3, then PS1 <- `ps1`.
std::vector<uint8_t> echo_table(uint32_t ps1 = 0) {
  std::vector<uint8_t> code;
  for (uint8_t i = 0; i < 4; ++i) {
    const auto part = reg_from_ps(0x100 + i, i);
    code.insert(code.end(), part.begin(), part.end());
  }
  if (ps1) {
    const auto part = ps_imm(1, ps1);
    code.insert(code.end(), part.begin(), part.end());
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
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
  uint32_t reg(uint32_t index) { return host.regs.count(index) ? host.regs[index] : 0xDEADBEEF; }
  std::vector<uint32_t> written(uint32_t index) {
    std::vector<uint32_t> out;
    for (const auto& a : host.log)
      if (a.kind == 'w' && a.index == index) out.push_back(a.value);
    return out;
  }
};

// --- configuration -----------------------------------------------------------------------------------------------------------------------

void test_link_config() {
  AtomDpLinkConfig c;
  CHECK(dp_link_config(148500, 8, 270000, 4, false, false, &c) == AtomError::None && c.rate_khz == 162000 && c.lanes == 4);
  CHECK(dp_link_config(100000, 8, 270000, 4, false, false, &c) == AtomError::None && c.rate_khz == 162000 && c.lanes == 2);
  CHECK(dp_link_config(148500, 8, 270000, 2, false, false, &c) == AtomError::None && c.rate_khz == 270000 && c.lanes == 2);
  CHECK(dp_link_config(148500, 8, 270000, 4, true, false, &c) == AtomError::None && c.rate_khz == 270000 && c.lanes == 2);   // NUTMEG
  CHECK(dp_link_config(594000, 8, 540000, 4, false, true, &c) == AtomError::None && c.rate_khz == 540000 && c.lanes == 4);
  CHECK(dp_link_config(594000, 8, 540000, 4, false, false, &c) == AtomError::NoLinkConfig && c.rate_khz == 0);   // no DP 1.2 source
  CHECK(dp_link_config(594000, 8, 270000, 4, false, true, &c) == AtomError::NoLinkConfig);                       // sink caps at 2.70
  // bpp = 3 x bpc, 24 when unknown: 10 bpc needs more bandwidth.
  CHECK(dp_link_config(216000, 8, 270000, 4, false, false, &c) == AtomError::None && c.rate_khz == 162000 && c.lanes == 4);
  CHECK(dp_link_config(216000, 10, 270000, 4, false, false, &c) == AtomError::None && c.rate_khz == 270000 && c.lanes == 4);
  CHECK(dp_link_config(216000, 0, 270000, 4, false, false, &c) == AtomError::None && c.rate_khz == 162000);
  CHECK(dp_link_config(10000, 8, 0, 4, false, false, &c) == AtomError::NoLinkConfig);
  CHECK(dp_link_config(10000, 8, 270000, 0, false, false, &c) == AtomError::NoLinkConfig);
  CHECK(dp_link_bw_code(270000) == 0x0A && dp_link_bw_code(540000) == 0x14 && dp_link_rate_khz(0x06) == 162000);
}

void test_sink_type_and_panel_mode() {
  Rig rig;
  (void)rig.builder.command(command::kDPEncoderService, echo_table(0x13), 0, 16);
  (void)rig.builder.command(command::kDIGxEncoderControl, echo_table(), 0, 16, 1, 4);
  CHECK(rig.open());
  uint8_t type = 0;
  AtomRun run;
  CHECK(dp_sink_type(*rig.interp, rig.image, 0x91, 270000, &type, &run) == AtomError::None && run.ok() && type == 0x13);
  CHECK(rig.reg(0x100) == (27000u | (0x91u << 16) | (1u << 24)));
  CHECK(dp_sink_type(*rig.interp, rig.image, 0x91, 700000, &type) == AtomError::BadArgument && type == 0);

  CHECK(dp_panel_mode(AtomDpBridge::None, false, 1) == legacy::DP_PANEL_MODE_EXTERNAL_DP_MODE);
  CHECK(dp_panel_mode(AtomDpBridge::None, true, 1) == legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE);
  CHECK(dp_panel_mode(AtomDpBridge::None, true, 0) == legacy::DP_PANEL_MODE_EXTERNAL_DP_MODE);
  CHECK(dp_panel_mode(AtomDpBridge::Nutmeg, false, 0) == legacy::DP_PANEL_MODE_INTERNAL_DP1_MODE);
  CHECK(dp_panel_mode(AtomDpBridge::Travis, false, 0) == legacy::DP_PANEL_MODE_INTERNAL_DP1_MODE);
  CHECK(dp_panel_mode(AtomDpBridge::Travis, false, 3) == legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE);

  struct Dpcd final : IAtomDpcd {
    std::vector<std::pair<uint32_t, uint8_t>> writes;
    AtomError read(uint32_t, ByteView) override { return AtomError::None; }
    AtomError write(uint32_t address, ConstByteView data) override {
      for (uint64_t i = 0; i < data.size(); ++i) writes.push_back({address + static_cast<uint32_t>(i), data[i]});
      return AtomError::None;
    }
  } dpcd;
  AtomDigEncoderArgs enc;
  enc.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  enc.dp_link_rate_khz = 270000;
  enc.dig = 2;
  CHECK(dp_setup_panel_mode(*rig.interp, rig.image, enc, legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE, dpcd) == AtomError::None);
  CHECK(((rig.reg(0x100) >> 24) & 0xFF) == legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE && (rig.reg(0x101) & 0xFF) == 1);
  CHECK(dpcd.writes.size() == 1 && dpcd.writes[0].first == dpcd::kEdpConfigurationSet && dpcd.writes[0].second == 1);
  CHECK(dp_setup_panel_mode(*rig.interp, rig.image, enc, legacy::DP_PANEL_MODE_INTERNAL_DP1_MODE, dpcd) == AtomError::None &&
        dpcd.writes.size() == 1 && (rig.reg(0x101) & 0xFF) == 0x11);
  dpcd.writes.clear();
  CHECK(dp_sink_power(dpcd, 0x10, true) == AtomError::None && dpcd.writes.empty());
  CHECK(dp_sink_power(dpcd, 0x11, true) == AtomError::None && dpcd.writes.back().first == 0x600 && dpcd.writes.back().second == 1);
  CHECK(dp_sink_power(dpcd, 0x12, false) == AtomError::None && dpcd.writes.back().second == 2);

  Rig empty;
  CHECK(empty.open());
  CHECK(dp_sink_type(*empty.interp, empty.image, 0, 0, &type) == AtomError::TableMissing);
  CHECK(dp_setup_panel_mode(*empty.interp, empty.image, enc, 1, dpcd) == AtomError::TableMissing);
}

// --- DPCD over AUX -----------------------------------------------------------------------------------------------------------------------

void test_aux_dpcd() {
  Rig rig;
  (void)rig.builder.command(command::kProcessAuxChannelTransaction, aux_table(), 0, 8);
  CHECK(rig.open());
  AtomAuxDpcd dpcd(*rig.interp, rig.image, rig.time, 0x92, 2);
  // A 20-byte read: 16 then 4.
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0, 16), aux_ps1(0, 4)};
  uint8_t data[20] = {};
  CHECK(dpcd.read(0x00200, ByteView(data, 20)) == AtomError::None);
  CHECK(data[0] == 0x11 && data[15] == 0x10 && data[16] == 0x11 && data[19] == 0x44);
  const std::vector<uint32_t> headers = rig.written(0x102);
  // Native read (0x9) of 16 bytes at 0x200, then 4 bytes at 0x210: size - 1 and transmit size 4.
  CHECK(headers.size() == 2 && headers[0] == (0x00u | (0x02u << 8) | (0x90u << 16) | ((15u | (4u << 4)) << 24)) &&
        headers[1] == (0x10u | (0x02u << 8) | (0x90u << 16) | ((3u | (4u << 4)) << 24)));
  // Channel id and HPD id in PS1 (bytes 4 and 7).
  CHECK((rig.reg(0x101) & 0xFF) == 0x92 && (rig.reg(0x101) >> 24) == 2);
  // Two DEFERs then ACK: two 400 us waits.
  rig.host.log.clear();
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0x20, 0), aux_ps1(0x20, 0), aux_ps1(0, 1)};
  const uint64_t t0 = rig.time.now_us();
  CHECK(dpcd.read(0x00000, ByteView(data, 1)) == AtomError::None && rig.written(0x102).size() == 3 && rig.time.now_us() - t0 == 800);
  // DEFER forever: 1 + 7 tries.
  rig.host.log.clear();
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0x20, 0)};
  CHECK(dpcd.read(0x00000, ByteView(data, 1)) == AtomError::AuxFailed && rig.written(0x102).size() == 8);
  // NACK, a short reply, an AUX timeout, an AUX error.
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0x10, 0)};
  CHECK(dpcd.read(0x00000, ByteView(data, 1)) == AtomError::AuxFailed);
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0, 1)};
  CHECK(dpcd.read(0x00000, ByteView(data, 2)) == AtomError::AuxFailed);
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(1, 0)};
  CHECK(dpcd.read(0x00000, ByteView(data, 1)) == AtomError::Timeout);
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(3, 0)};
  CHECK(dpcd.write(0x00100, ConstByteView(data, 1)) == AtomError::AuxFailed);
  // A 17-byte write: 16 then 1, payload in the scratch after the header.
  rig.host.log.clear();
  rig.host.reg_values[kAuxStatusReg] = {aux_ps1(0, 0)};
  uint8_t payload[17];
  for (uint8_t i = 0; i < 17; ++i) payload[i] = static_cast<uint8_t>(0xA0 + i);
  CHECK(dpcd.write(0x00103, ConstByteView(payload, 17)) == AtomError::None);
  const std::vector<uint32_t> w = rig.written(0x102);
  const std::vector<uint32_t> first_data = rig.written(0x103);
  CHECK(w.size() == 2 && w[0] == (0x03u | (0x01u << 8) | (0x80u << 16) | ((15u | (4u << 4)) << 24)) &&
        w[1] == (0x13u | (0x01u << 8) | (0x80u << 16) | ((0u | (5u << 4)) << 24)));
  CHECK(first_data.size() == 2 && first_data[0] == 0xA3A2A1A0u && (first_data[1] & 0xFF) == 0xB0);
}

// --- training ----------------------------------------------------------------------------------------------------------------------------

// A DP sink: CR done once every lane's swing reaches `cr_swing`; channel EQ, symbol lock and alignment once a training pattern 2/3 runs with a
// pre-emphasis of at least `eq_emphasis`. It requests exactly those levels (per lane, lane 1 asks one more swing level in clock recovery when
// `uneven` is set).
struct FakeSink final : IAtomDpcd {
  uint8_t mem[0x700] = {};
  uint8_t cr_swing = 0, eq_emphasis = 0;
  bool never_cr = false, never_eq = false, uneven = false;
  uint8_t request_swing = 0xFF;   // != 0xFF: what the sink asks for during clock recovery
  uint32_t fail_read_at = 0xFFFFFFFF, fail_write_at = 0xFFFFFFFF;
  uint32_t status_reads = 0;
  std::vector<std::string> log;

  FakeSink() {
    mem[dpcd::kRevision] = 0x12;
    mem[dpcd::kMaxLinkRate] = 0x14;
    mem[dpcd::kMaxLaneCount] = 0x84;   // 4 lanes, enhanced framing
    mem[dpcd::kMaxDownspread] = 0x01;
  }
  AtomError read(uint32_t address, ByteView out) override {
    if (address == fail_read_at) return AtomError::AuxFailed;
    if (address == dpcd::kLane01Status) {
      ++status_reads;
      compute_status();
    }
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = mem[address + i];
    return AtomError::None;
  }
  AtomError write(uint32_t address, ConstByteView data) override {
    if (address == fail_write_at) return AtomError::AuxFailed;
    std::string entry = "w" + std::to_string(address) + ":";
    for (uint64_t i = 0; i < data.size(); ++i) {
      mem[address + i] = data[i];
      entry += std::to_string(data[i]) + (i + 1 < data.size() ? "," : "");
    }
    log.push_back(entry);
    return AtomError::None;
  }
  void compute_status() {
    const uint8_t lanes = mem[dpcd::kLaneCountSet] & 0x1F;
    const uint8_t pattern = mem[dpcd::kTrainingPatternSet] & 0x3;
    bool all_cr = true, all_eq = true;
    uint8_t st[2] = {}, adj[2] = {};
    for (uint8_t lane = 0; lane < 4; ++lane) {
      const uint8_t set = mem[dpcd::kTrainingLane0Set + lane];
      const uint8_t swing = set & 3, emph = (set >> 3) & 3;
      const bool active = lane < lanes;
      const bool cr = !never_cr && swing >= cr_swing;
      const bool eq = cr && !never_eq && pattern >= 2 && emph >= eq_emphasis;
      uint8_t nibble = cr ? 0x1 : 0;
      nibble |= eq ? 0x6 : 0;
      st[lane / 2] |= static_cast<uint8_t>(nibble << (4 * (lane & 1)));
      uint8_t want_swing = request_swing != 0xFF ? request_swing : cr_swing;
      if (uneven && lane == 1 && want_swing < 3 && !cr) ++want_swing;
      const uint8_t want_emph = pattern >= 2 ? eq_emphasis : 0;   // pre-emphasis is asked for in equalization
      const uint8_t want = static_cast<uint8_t>((want_swing & 3) | ((want_emph & 3) << 2));
      adj[lane / 2] |= static_cast<uint8_t>(want << (4 * (lane & 1)));
      if (active) {
        all_cr &= cr;
        all_eq &= eq;
      }
    }
    mem[0x202] = st[0];
    mem[0x203] = st[1];
    mem[0x204] = (all_cr && all_eq) ? 1 : 0;
    mem[0x206] = adj[0];
    mem[0x207] = adj[1];
  }
};

struct FakeHw final : IAtomDpTrainingHw {
  std::vector<std::string> log;
  AtomError fail_on = AtomError::None;
  uint8_t fail_action = 0xFF;
  AtomError encoder_command(uint8_t action) override {
    log.push_back("enc" + std::to_string(action));
    return action == fail_action ? fail_on : AtomError::None;
  }
  AtomError set_vs_emph(uint8_t lane_set) override {
    log.push_back("vs" + std::to_string(lane_set));
    return AtomError::None;
  }
};

void test_adjusted_lane_set() {
  uint8_t status[6] = {0, 0, 0, 0, 0x21, 0x0A};   // lanes (swing, emph): (1, 0), (2, 0), (2, 2), (0, 0)
  CHECK(dp_adjusted_lane_set(ConstByteView(status, 6), 4) == (2 | (2 << 3)));
  CHECK(dp_adjusted_lane_set(ConstByteView(status, 6), 2) == 2);
  CHECK(dp_adjusted_lane_set(ConstByteView(status, 6), 1) == 1);
  status[4] = 0xF3;   // lane 0 swing 3, lane 1 swing 3 / emph 3
  CHECK(dp_adjusted_lane_set(ConstByteView(status, 6), 2) == (3 | 0x4 | (3 << 3) | 0x20));
  CHECK(dp_adjusted_lane_set(ConstByteView(status, 4), 4) == 0);   // too short: no requests
}

void test_training_success() {
  drivertest::FakeDriverTime time;
  FakeSink sink;
  sink.cr_swing = 2;
  sink.eq_emphasis = 1;
  sink.uneven = true;
  FakeHw hw;
  AtomDpTrainingResult r;
  const AtomDpLinkConfig link{270000, 4};
  CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::None);
  CHECK(r.clock_recovered && r.equalized && r.pattern == 2 && r.lane_set == (2 | (1 << 3)));
  // Setup writes: D0, downspread 0.5 %, 4 lanes + enhanced framing, 2.70 Gb/s, pattern off; pattern 1, lane set 0.
  CHECK(sink.log.size() > 7 && sink.log[0] == "w1536:1" && sink.log[1] == "w263:16" && sink.log[2] == "w257:132" && sink.log[3] == "w256:10" &&
        sink.log[4] == "w258:0" && sink.log[5] == "w258:1" && sink.log[6] == "w259:0,0,0,0");
  // Clock recovery: the sink asks swing 2 (lane 1: 3 while it is not recovered); the lane set takes the highest, 3 with the max-swing
  // flag, and the next status recovers. Equalization then asks swing 2 / pre-emphasis 1, and the second status is equalized.
  CHECK(hw.log.size() >= 4 && hw.log[0] == "enc8" && hw.log[1] == "enc9" && hw.log[2] == "vs0");
  CHECK(r.clock_recovery_loops == 2);
  // Equalization: pattern 2, then the emphasis request, then complete.
  CHECK(sink.log.back() == "w258:0" && hw.log.back() == "enc11");
  bool saw_pattern2 = false;
  for (const auto& e : hw.log) saw_pattern2 |= e == "enc10";
  CHECK(saw_pattern2);
  CHECK(r.equalization_loops == 2);
  // Delays: 400 settle, 2 x 100 CR, 2 x 400 EQ, 400 settle.
  CHECK(time.total_delay_us() == 400 + 200 + 800 + 400);

  // TPS3, an interval of 2 (8 ms waits), a DPCD 1.0 sink without downspread or enhanced framing, one lane.
  drivertest::FakeDriverTime t2;
  FakeSink s2;
  s2.mem[dpcd::kRevision] = 0x10;
  s2.mem[dpcd::kMaxLaneCount] = 0x41;
  s2.mem[dpcd::kMaxDownspread] = 0;
  s2.mem[dpcd::kTrainingAuxReadInterval] = 2;
  FakeHw hw2;
  CHECK(dp_link_train(s2, hw2, t2, AtomDpLinkConfig{162000, 1}, &r) == AtomError::None && r.pattern == 3 && r.lane_set == 0);
  CHECK(s2.log[0] == "w263:0" && s2.log[1] == "w257:1" && s2.log[2] == "w256:6");
  bool saw_pattern3 = false;
  for (const auto& e : hw2.log) saw_pattern3 |= e == "enc19";
  CHECK(saw_pattern3 && r.clock_recovery_loops == 1 && r.equalization_loops == 1 && t2.total_delay_us() == 400 + 8000 + 8000 + 400);
}

void test_training_failures() {
  const AtomDpLinkConfig link{270000, 2};
  // The same voltage five times.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.never_cr = true;
    sink.request_swing = 1;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::LinkTrainingFailed && !r.clock_recovered && !r.equalized);
    // Loop 1 (set 0, voltage 0xFF -> 0), loop 2 (set 1, new voltage), loops 3-7 (set 1 again: tries 1..5).
    CHECK(r.clock_recovery_loops == 7);
    CHECK(sink.log.back() == "w258:0" && hw.log.back() == "enc11");   // finished anyway
    for (const auto& e : hw.log) CHECK(e != "enc10" && e != "enc19");
  }
  // Max swing reached.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.never_cr = true;
    sink.request_swing = 3;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::LinkTrainingFailed && r.clock_recovery_loops == 2 && r.lane_set == (3 | 0x4));
  }
  // A sink that keeps changing its request: this unit's loop bound.
  {
    struct Flipper final : IAtomDpcd {
      FakeSink inner;
      uint32_t n = 0;
      AtomError read(uint32_t address, ByteView out) override {
        if (address == dpcd::kLane01Status) inner.request_swing = static_cast<uint8_t>(n++ & 1);
        return inner.read(address, out);
      }
      AtomError write(uint32_t address, ConstByteView data) override { return inner.write(address, data); }
    } flip;
    flip.inner.never_cr = true;
    drivertest::FakeDriverTime time;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(flip, hw, time, link, &r) == AtomError::LinkTrainingFailed && r.clock_recovery_loops == kDpMaxClockRecoveryLoops);
  }
  // Equalization never succeeds: six adjustments, seven status reads.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.never_eq = true;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::LinkTrainingFailed && r.clock_recovered && !r.equalized &&
          r.equalization_loops == 7);
    CHECK(sink.log.back() == "w258:0" && hw.log.back() == "enc11");
  }
  // DPCD failures: the capability read ends at once; a status read failure still finishes the training.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.fail_read_at = dpcd::kRevision;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::AuxFailed && hw.log.empty() && sink.log.empty());
  }
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.fail_read_at = dpcd::kLane01Status;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::AuxFailed && hw.log.back() == "enc11" && sink.log.back() == "w258:0");
  }
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    sink.fail_write_at = dpcd::kLinkBwSet;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::AuxFailed && hw.log.empty());
  }
  {
    // The finishing pattern write fails after a successful training: reported.
    drivertest::FakeDriverTime time;
    struct LateFail final : IAtomDpcd {
      FakeSink inner;
      uint32_t pattern_writes = 0;
      AtomError read(uint32_t address, ByteView out) override { return inner.read(address, out); }
      AtomError write(uint32_t address, ConstByteView data) override {
        if (address == dpcd::kTrainingPatternSet && ++pattern_writes == 4) return AtomError::AuxFailed;
        return inner.write(address, data);
      }
    } late;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(late, hw, time, link, &r) == AtomError::AuxFailed && r.equalized && hw.log.back() == "enc11");
  }
  // The encoder fails TRAINING_START / COMPLETE.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    FakeHw hw;
    hw.fail_action = legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_START;
    hw.fail_on = AtomError::InvalidOpcode;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, link, &r) == AtomError::InvalidOpcode && hw.log.size() == 1);
    FakeHw hw2;
    hw2.fail_action = legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE;
    hw2.fail_on = AtomError::InvalidOpcode;
    FakeSink s2;
    CHECK(dp_link_train(s2, hw2, time, link, &r) == AtomError::InvalidOpcode && r.equalized);
  }
  // Bad configurations.
  {
    drivertest::FakeDriverTime time;
    FakeSink sink;
    FakeHw hw;
    AtomDpTrainingResult r;
    CHECK(dp_link_train(sink, hw, time, AtomDpLinkConfig{270000, 3}, &r) == AtomError::BadArgument);
    CHECK(dp_link_train(sink, hw, time, AtomDpLinkConfig{100000, 4}, &r) == AtomError::BadArgument);
    CHECK(dp_link_train(sink, hw, time, AtomDpLinkConfig{0, 4}, &r) == AtomError::BadArgument && sink.log.empty());
  }
}

void test_dig_training_hw() {
  Rig rig;
  (void)rig.builder.command(command::kDIGxEncoderControl, echo_table(), 0, 16, 1, 4);
  (void)rig.builder.command(command::kUNIPHYTransmitterControl, echo_table(), 0, 32, 1, 4);
  CHECK(rig.open());
  AtomDigEncoderArgs enc;
  enc.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  enc.dp_link_rate_khz = 540000;
  enc.dig = 1;
  AtomTransmitterArgs tx;
  tx.encoder_mode = legacy::ATOM_ENCODER_MODE_DP;
  tx.dp_link_rate_khz = 540000;
  tx.dp_lanes = 4;
  tx.lane_select = 3;   // replaced by 0
  AtomDigTrainingHw hw(*rig.interp, rig.image, enc, tx);
  CHECK(hw.encoder_command(legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2) == AtomError::None && (rig.reg(0x100) >> 24) == 0x0A &&
        ((rig.reg(0x100) >> 16) & 0xFF) == 0x12);
  // SETUP_VSEMPH: lane select 0, the lane set, config coherent | DCPLL (2 << 4) on UNIPHY0.
  CHECK(hw.set_vs_emph(0x0A) == AtomError::None && rig.reg(0x100) == (0u | (0x0Au << 8) | (0x22u << 16) | (0x0Bu << 24)));
  Rig empty;
  CHECK(empty.open());
  AtomDigTrainingHw none(*empty.interp, empty.image, enc, tx);
  CHECK(none.encoder_command(1) == AtomError::TableMissing && none.set_vs_emph(0) == AtomError::TableMissing);
}

}  // namespace

int main() {
  test_link_config();
  test_sink_type_and_panel_mode();
  test_aux_dpcd();
  test_adjusted_lane_set();
  test_training_success();
  test_training_failures();
  test_dig_training_hw();
  if (g_failed) {
    printf("AmdAtomDpLinkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomDpLinkTest: all passed\n");
  return 0;
}
