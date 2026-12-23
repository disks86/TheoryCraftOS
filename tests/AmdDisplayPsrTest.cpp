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

// PSR, FreeSync Replay and VESA Panel Replay through the DMCUB (DisplayCore.md 15.5, Sequences 5.1 to 5.3): the command layouts of
// DmubInterface.md, the state code lists, the PSR level per chip, the copy settings and their sink quirks, and the sequences (DPCD
// writes in order, the commands in the inbox ring, the GPINT state polling with invalid codes and timeouts) against the DMCUB register
// model and a fake sink, including the failure paths (sink gone, firmware not answering, commands out of order).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdDisplayDpSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPsr.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeDpSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t header(uint8_t type, uint8_t sub, uint8_t payload) { return uint32_t(type) | uint32_t(sub) << 8 | uint32_t(payload) << 24; }

// A started DMCUB of `identity` with a fake sink.
struct Rig {
  RegisterModel mmio{"dcn", 0x100000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayDmub fake;
  AmdDisplayDmub dmub;
  std::vector<uint8_t> file;
  AmdDisplayDmubImage image;
  AmdDisplayDmubLayout layout;
  std::vector<uint8_t> memory;
  std::vector<uint8_t> vbios = std::vector<uint8_t>(0x800, 0xAB);
  DmubStartParams params;
  FakeDpSink sink;
  uint8_t* mailbox = nullptr;
  bool started = false;
  std::vector<uint32_t> states;   // what SCRATCH7 answers, one per read (the last one repeats)
  size_t state_at = 0;

  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), fake(mmio, map),
        dmub(map, time, id.version) {
    file = fake_dmub_file({});
    if (amd_display_parse_dmub_image(ConstByteView(file.data(), file.size()), &image) != AmdDisplayDmubImageError::Ok) printf("rig: bad image\n");
    if (!amd_display_dmub_layout(image, uint32_t(vbios.size()), &layout)) printf("rig: bad layout\n");
    memory.assign(layout.total_bytes, 0xEE);
    uint64_t cc = 0;
    if (map.offset(R::CcDcPipeDis, 0, &cc)) mmio.poke(cc, map.field(Fd::CcDcPipeDis_DcDmcubEnable).mask());
    fake.install();
    mailbox = memory.data() + layout.window[uint32_t(DmubWindow::Mailbox)].offset;
    fake.mailbox = mailbox;
    params.image = &image;
    params.layout = &layout;
    params.memory = ByteView(memory.data(), memory.size());
    params.gpu_address = 0x0000008000100000ull;
    params.vbios = ConstByteView(vbios.data(), vbios.size());
    started = dmub.start(params) == DmubStatus::Ok;
  }
  // From now on SCRATCH7 reads give `answers` in turn.
  void answer(std::vector<uint32_t> answers) {
    states = std::move(answers);
    state_at = 0;
    mmio.define(fake.at(R::DmcubScratch, 7)).on_read([this](uint64_t) -> uint64_t {
      const uint32_t v = states[state_at < states.size() ? state_at : states.size() - 1];
      if (state_at < states.size()) ++state_at;
      return v;
    });
  }
  const uint8_t* slot(uint32_t n) const { return mailbox + 64 * n; }
};

AmdDisplayIdentity dcn31_yellow_carp() { return amd_display_identify_by_ip(3, 1, 2, uint16_t(AmdGpuFamily::YellowCarp), 1, 0x1681); }
AmdDisplayIdentity dcn35() { return amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900); }

void test_psr_commands() {
  uint8_t c[64];
  memset(c, 0xCC, sizeof(c));
  CHECK(dmub_build_psr_set_version(ByteView(c, 64), DmubPsrVersion::PsrSu1, 2));
  CHECK(le32(c) == header(64, 0, 8) && le32(c + 4) == 1 && c[8] == 1 && c[9] == 2 && c[10] == 0 && c[63] == 0);
  CHECK(!dmub_build_psr_set_version(ByteView(c, 63), DmubPsrVersion::Psr1, 0));

  DmubPsrCopySettings s;
  s.debug = 0x5;
  s.psr_level = 0x0910;
  s.dpp = 1; s.mpcc = 2; s.opp = 3; s.otg = 4; s.dig_fe = 5; s.dig_be = 6; s.dp_phy = 7; s.aux = 8;
  s.smu_optimizations = true; s.frame_delay = 9; s.frame_capture_indication = true; s.su_y_granularity = 4; s.line_capture_indication = false;
  s.multi_display_optimizations = true; s.init_sdp_deadline = 0x1234; s.rate_control_caps = 0x55; s.force_ffu_mode = true;
  s.line_time_us = 0xA0B0C0D0; s.fec_enabled = true; s.fec_enable_delay_100us = 3; s.panel = 1; s.dsc_enabled = true; s.use_phy_fsm = true;
  s.relock_delay_frames = 2; s.esd_recovery = true; s.dsc_slice_height = 0x0102; s.poweroff_before_vertical_line = 16;
  s.power_down_phy_before_disable_stream = true;
  CHECK(dmub_build_psr_copy_settings(ByteView(c, 64), s));
  const uint8_t* d = c + 4;
  CHECK(le32(c) == header(64, 1, 41));
  CHECK(le32(d) == 5 && le16(d + 4) == 0x0910 && d[6] == 1 && d[7] == 2 && d[8] == 3 && d[9] == 4 && d[10] == 5 && d[11] == 6);
  CHECK(d[12] == 7 && d[13] == 8 && d[14] == 1 && d[15] == 9 && d[16] == 1 && d[17] == 4 && d[18] == 0 && d[19] == 1);
  CHECK(le16(d + 0x14) == 0x1234 && d[0x16] == 0x55 && d[0x17] == 1 && le32(d + 0x18) == 0xA0B0C0D0 && d[0x1C] == 1 && d[0x1D] == 3);
  CHECK(d[0x1E] == 1 && d[0x1F] == 1 && d[0x20] == 1 && d[0x21] == 1 && d[0x22] == 2 && d[0x23] == 1 && le16(d + 0x24) == 0x0102);
  CHECK(le16(d + 0x26) == 16 && d[0x28] == 1 && d[0x29] == 0);

  CHECK(dmub_build_psr_enable(ByteView(c, 64), true, 1) && le32(c) == header(64, 2, 4) && c[4] == 1 && c[5] == 1 && c[6] == 0);
  CHECK(dmub_build_psr_enable(ByteView(c, 64), false, 0) && le32(c) == header(64, 3, 4) && c[4] == 1 && c[5] == 0);
  CHECK(dmub_build_psr_set_level(ByteView(c, 64), 0x0912, 1) && le32(c) == header(64, 4, 4) && le16(c + 4) == 0x0912 && c[6] == 1 && c[7] == 1);
  CHECK(dmub_build_psr_force_static(ByteView(c, 64), 1) && le32(c) == header(64, 5, 4) && c[4] == 1 && c[5] == 1);
  CHECK(dmub_build_psr_set_vtotal(ByteView(c, 64), 1125, 2250, 1) && le32(c) == header(64, 6, 8) && le16(c + 4) == 1125 && c[6] == 1 &&
        c[7] == 1 && le16(c + 8) == 2250);
  CHECK(dmub_build_psr_set_power_opt(ByteView(c, 64), 0x7, 1) && le32(c) == header(64, 7, 8) && c[4] == 1 && c[5] == 1 && le32(c + 8) == 7);
}

void test_replay_commands() {
  uint8_t c[64];
  DmubReplayCopySettings s;
  s.debug = 0x11;
  s.flags = 0x206;
  s.dpp = 1; s.otg = 2; s.dig_fe = 3; s.dig_be = 4; s.aux = 5; s.panel = 1; s.pixel_deviation_per_line = 7; s.max_deviation_line = 8;
  s.line_time_ns = 14815; s.dp_phy = 4; s.smu_optimizations = true; s.timing_sync_supported = true; s.use_phy_fsm = false;
  s.auxless.lfps_setup_ns = 100; s.auxless.lfps_period_ns = 200; s.auxless.lfps_silence_ns = 300; s.auxless.lfps_t1_t2_override_us = 40;
  s.auxless.lfps_t1_t2_offset_us = -5; s.auxless.lttpr_count = 2; s.hpo_stream_encoder = 1; s.hpo_link_encoder = 0;
  s.fast_resync_in_ultra_sleep = true;
  CHECK(dmub_build_replay_copy_settings(ByteView(c, 64), s));
  const uint8_t* d = c + 4;
  CHECK(le32(c) == header(83, 0, 40) && le32(d) == 0x11 && le32(d + 4) == 0x206 && d[8] == 1 && d[9] == 2 && d[10] == 3 && d[11] == 4);
  CHECK(d[12] == 5 && d[13] == 1 && d[14] == 7 && d[15] == 8 && le32(d + 16) == 14815 && d[20] == 4 && d[21] == 1 && d[22] == 1 && d[23] == 0);
  CHECK(le16(d + 24) == 100 && le16(d + 26) == 200 && le16(d + 28) == 300 && le16(d + 30) == 40 && le16(d + 32) == 0xFFFB && d[34] == 2);
  CHECK(d[36] == 1 && d[37] == 0 && d[38] == 1);
  CHECK(dmub_build_replay_enable(ByteView(c, 64), true, 1) && le32(c) == header(83, 1, 8) && c[4] == 1 && c[5] == 1);
  CHECK(dmub_build_replay_set_power_opt(ByteView(c, 64), 0x3, 1) && le32(c) == header(83, 2, 8) && c[4] == 1 && le32(c + 8) == 3);
  CHECK(dmub_build_replay_set_coasting_vtotal(ByteView(c, 64), 0x00012345, 3, 1) && le32(c) == header(83, 3, 8) &&
        le16(c + 4) == 0x2345 && c[6] == 1 && c[7] == 1 && le16(c + 8) == 1 && le16(c + 10) == 3);
  CHECK(dmub_build_replay_set_power_opt_and_coasting_vtotal(ByteView(c, 64), 0x9, 0x20000, 0, 1) && le32(c) == header(83, 4, 16) &&
        c[4] == 1 && le32(c + 8) == 9 && le16(c + 12) == 0 && c[15] == 1 && le16(c + 16) == 2);
  CHECK(dmub_build_replay_set_timing_sync(ByteView(c, 64), true, 1) && le32(c) == header(83, 5, 4) && c[4] == 1 && c[5] == 1);
  CHECK(dmub_build_replay_set_frameupdate_timer(ByteView(c, 64), true, 600, 1) && le32(c) == header(83, 6, 4) && c[5] == 1 &&
        le16(c + 6) == 600);
  CHECK(dmub_build_replay_set_pseudo_vtotal(ByteView(c, 64), 0x0456, 1) && le32(c) == header(83, 7, 4) && c[4] == 1 && c[5] == 0x56 &&
        c[6] == 0x04 && c[7] == 0);
  CHECK(dmub_build_replay_disable_adaptive_sync_sdp(ByteView(c, 64), true, 1) && le32(c) == header(83, 8, 4) && c[5] == 1);
  CHECK(dmub_build_replay_general(ByteView(c, 64), DmubReplayGeneral::SetLowRrActivate, 1, 2, 1) && le32(c) == header(83, 0x10, 12) &&
        c[4] == 1 && c[5] == 3 && le32(c + 8) == 1 && le32(c + 12) == 2);

  DmubPanelReplayCopySettings p;
  p.debug = 1; p.flags = 0x82; p.dpp = 1; p.otg = 2; p.dig_fe = 3; p.dig_be = 4; p.aux = 5; p.panel = 0; p.dp_phy = 4; p.smu_optimizations = true;
  p.line_time_ns = 7000; p.pixel_clock_100hz = 1485000; p.sink_pixel_clock_100hz = 1485001; p.dsc_slice_height = 108; p.use_phy_fsm = true;
  p.hpo_stream_encoder = 2; p.hpo_link_encoder = 1; p.su_granularity_needed = true; p.su_x_granularity = 4; p.su_y_granularity_extended = 0x10;
  p.su_y_granularity = 2; p.main_link_activity_option = 3;
  CHECK(dmub_build_panel_replay_copy_settings(ByteView(c, 64), p));
  d = c + 4;
  CHECK(le32(c) == header(94, 1, 52) && le32(d) == 1 && le32(d + 4) == 0x82 && d[8] == 1 && d[14] == 4 && d[15] == 1);
  CHECK(le32(d + 0x10) == 7000 && le32(d + 0x14) == 1485000 && le32(d + 0x18) == 1485001 && le16(d + 0x28) == 108 && d[0x2A] == 1);
  CHECK(d[0x2B] == 2 && d[0x2C] == 1 && d[0x2D] == 1 && le16(d + 0x2E) == 4 && le16(d + 0x30) == 0x10 && d[0x32] == 2 && d[0x33] == 3);
  CHECK(dmub_build_panel_replay_enable(ByteView(c, 64), true, 1, 2, 3) && le32(c) == header(94, 0, 8) && c[4] == 1 && c[5] == 1 &&
        c[8] == 2 && c[9] == 3);
  DmubPanelReplayState st;
  st.update_flags = 1u << uint32_t(DmubPanelReplayUpdate::CoastingVtotal);
  st.coasting_vtotal = 2250;
  st.runtime_flags = 2;
  CHECK(dmub_build_panel_replay_update_state(ByteView(c, 64), st, 1) && le32(c) == header(94, 2, 24) && c[4] == 1 && le32(c + 8) == 2 &&
        le32(c + 12) == 2250 && le32(c + 24) == 2);
  CHECK(dmub_build_panel_replay_general(ByteView(c, 64), 1, 0xAB, 1) && le32(c) == header(94, 3, 8) && c[5] == 1 && le32(c + 8) == 0xAB);
  CHECK(!dmub_build_panel_replay_general(ByteView(c, 32), 1, 0, 0));
}

void test_states_and_levels() {
  const uint32_t psr_ok[] = {0x00, 0x10, 0x11, 0x20, 0x22, 0x30, 0x31, 0x40, 0x44, 0x4A, 0x4F, 0x50, 0x53, 0x60, 0x62};
  const uint32_t psr_bad[] = {0x01, 0x12, 0x23, 0x32, 0x45, 0x49, 0x54, 0x63, 0xFF, 0x100};
  for (uint32_t s : psr_ok) CHECK(dmub_psr_state_valid(s));
  for (uint32_t s : psr_bad) CHECK(!dmub_psr_state_valid(s));
  CHECK(dmub_replay_state_valid(0x45) && dmub_replay_state_valid(0x5B) && !dmub_replay_state_valid(0x46) && !dmub_replay_state_valid(0xFF));
  CHECK(dmub_panel_replay_state_valid(0x01) && dmub_panel_replay_state_valid(0x36) && !dmub_panel_replay_state_valid(0x37) &&
        !dmub_panel_replay_state_valid(0x02));

  // Bits 8 and 11 always; bit 4 except on the four named chips.
  CHECK(amd_display_psr_level(dcn35(), false, false) == 0x0910);
  CHECK(amd_display_psr_level(dcn31_yellow_carp(), false, false) == 0x0900);
  CHECK(amd_display_psr_level(dcn31_yellow_carp(), true, false) == 0x0910);
  CHECK(amd_display_psr_level(dcn31_yellow_carp(), false, true) == 0x0910);
  AmdDisplayIdentity gc1101 = amd_display_identify_by_ip(3, 1, 4, uint16_t(AmdGpuFamily::Gc1101), 1, 0x15BF);
  AmdDisplayIdentity gc1036 = amd_display_identify_by_ip(3, 1, 5, uint16_t(AmdGpuFamily::Gc1036), 1, 0x164D);
  AmdDisplayIdentity gc1154 = amd_display_identify_by_ip(4, 2, 0, uint16_t(AmdGpuFamily::Gc1154), 1, 0x1114);
  CHECK(amd_display_psr_level(gc1101, false, false) == 0x0900 && amd_display_psr_level(gc1036, false, false) == 0x0900 &&
        amd_display_psr_level(gc1154, false, false) == 0x0900);

  CHECK(amd_display_replay_line_time_ns(2200, 148'500) == 14815);
  CHECK(amd_display_replay_line_time_ns(2200, 0) == 0);
  CHECK(amd_display_replay_static_frames(30) == 2 && amd_display_replay_static_frames(40) == 2 && amd_display_replay_static_frames(60) == 3 &&
        amd_display_replay_static_frames(120) == 6 && amd_display_replay_static_frames(41) == 2);
}

AmdDisplayPsrConfig edp_config() {
  AmdDisplayPsrConfig c;
  c.sink.supported = true;
  c.sink.crc_verification = true;
  c.pipe.otg = 1; c.pipe.opp = 1; c.pipe.mpcc = 1; c.pipe.dpp = 1; c.pipe.dig_fe = 2; c.pipe.transmitter = 0; c.pipe.aux = 0; c.pipe.panel = 0;
  c.h_total = 2200;
  c.pixel_clock_khz = 148'500;
  c.init_sdp_deadline = 30;
  return c;
}

void test_psr_settings_and_quirks() {
  DmubPsrCopySettings s;
  AmdDisplayPsrConfig c = edp_config();
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok);
  CHECK(s.debug == kDmubPsrDebugUseHwLockMgr && s.psr_level == 0x0910 && s.line_time_us == 14 && s.dig_be == 0 && s.dp_phy == 0 &&
        s.dig_fe == 2 && s.init_sdp_deadline == 30 && !s.force_ffu_mode && s.relock_delay_frames == 0 && s.poweroff_before_vertical_line == 0);
  // DSC on the 0x38EC11 panel with 7,1,8,7,3: full-frame update forced; with FEC too: wake-up by TPS3.
  c.sink.oui = 0x38EC11;
  const uint8_t id[6] = {7, 1, 8, 7, 3, 0};
  memcpy(c.sink.device_id, id, 6);
  c.dsc_enabled = true;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.force_ffu_mode && (s.debug & kDmubPsrDebugForceWakeupByTps3) == 0);
  c.fec_enabled = true;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.force_ffu_mode && (s.debug & kDmubPsrDebugForceWakeupByTps3) != 0);
  c.sink.device_id[4] = 5;   // 7,1,8,7,5: TPS3 only
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && !s.force_ffu_mode && (s.debug & kDmubPsrDebugForceWakeupByTps3) != 0);
  // Balsa (PSR1 only) and the relock delay.
  c = edp_config();
  c.sink.oui = 0x0022B9;
  const uint8_t balsa[6] = {'B', 'a', 'l', 's', 'a', 0};
  memcpy(c.sink.device_id, balsa, 6);
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.poweroff_before_vertical_line == 16);
  c.sink.su = true;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.poweroff_before_vertical_line == 0);
  c = edp_config();
  c.sink.oui = 0x001CF8;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.relock_delay_frames == 2);
  // SU Y granularity only when required.
  c = edp_config();
  c.sink.su = true;
  c.sink.su_y_granularity = 4;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.su_y_granularity == 0);
  c.sink.su_granularity_required = true;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::Ok && s.su_y_granularity == 4);
  // Refusals.
  c = edp_config();
  c.pixel_clock_khz = 0;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::BadArgument);
  c = edp_config();
  c.sink.supported = false;
  CHECK(amd_display_psr_settings(dcn35(), c, &s) == S::BadArgument);
}

void test_psr_sequence() {
  {
    Rig rig(dcn35());
    CHECK(rig.started);
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    CHECK(psr.enable_psr(true, false) == S::BadArgument);   // not set up
    AmdDisplayPsrConfig c = edp_config();
    c.sink.su = true;
    c.sink.early_transport = true;
    c.sink.active_vtotal_control = true;
    c.pipe.panel = 1;
    CHECK(psr.setup_psr(c) == S::Ok && psr.psr_ready());
    // DPCD: 0x170 = 0, 0x170 = enable | CRC | IRQ_HPD | PSR2 | ET, 0x116 = 1, 0x375 = 1.
    const auto& w = rig.sink.writes();
    CHECK(w.size() == 4);
    CHECK(w.size() == 4 && w[0].address == 0x170 && w[0].data[0] == 0 && w[1].address == 0x170 && w[1].data[0] == 0xE5 &&
          w[2].address == 0x116 && w[2].data[0] == 1 && w[3].address == 0x375 && w[3].data[0] == 1);
    // SET_VERSION (PSR-SU 1) then COPY_SETTINGS in the ring.
    CHECK(le32(rig.slot(0)) == header(64, 0, 8) && le32(rig.slot(0) + 4) == 1 && rig.slot(0)[9] == 1);
    CHECK(le32(rig.slot(1)) == header(64, 1, 41) && rig.slot(1)[4 + 0x1F] == 1 && rig.slot(1)[4 + 0x09] == 1);
    // A level change before enabling is refused.
    CHECK(psr.set_psr_level(0x900) == S::BadArgument);
    // Enable, waited: an invalid code and state 0 come first, then state 0x10.
    rig.answer({0x99, 0x00, 0x10});
    const uint64_t before = rig.time.total_delay_us();
    CHECK(psr.enable_psr(true, true) == S::Ok && psr.psr_enabled());
    CHECK(le32(rig.slot(2)) == header(64, 2, 4) && rig.slot(2)[5] == 1);
    CHECK(rig.time.total_delay_us() - before >= 1000);
    CHECK(!rig.fake.gpint_log.empty() && (rig.fake.gpint_log.back() & 0x0FFFFFFF) == (7u << 16 | 1u));
    CHECK(psr.set_psr_level(0x910) == S::Ok && le32(rig.slot(3)) == header(64, 4, 4));
    CHECK(psr.set_psr_vtotal(1125, 2250) == S::Ok && le32(rig.slot(4)) == header(64, 6, 8));
    CHECK(psr.set_psr_power_opt(3) == S::Ok && le32(rig.slot(5)) == header(64, 7, 8));
    CHECK(psr.force_psr_static() == S::Ok && le32(rig.slot(6)) == header(64, 5, 4));
    uint32_t residency = 0;
    rig.answer({4321});
    CHECK(psr.psr_residency(DmubPsrResidencyMode::Alpm, &residency) == S::Ok && residency == 4321);
    CHECK((rig.fake.gpint_log.back() & 0x0FFFFFFF) == (9u << 16 | 1u << 8 | 1u));
    // State query skips invalid codes.
    rig.answer({0x77, 0x41});
    uint32_t state = 0;
    CHECK(psr.psr_state(&state) == S::Ok && state == 0x41);
    // Disable, never reaching state 0: 1000 polls of 500 us, then Timeout.
    rig.answer({0x40});
    const uint64_t start = rig.time.total_delay_us();
    CHECK(psr.enable_psr(false, true) == S::Timeout);
    CHECK(rig.time.total_delay_us() - start >= 1000 * 500);
    CHECK(le32(rig.slot(7)) == header(64, 3, 4));
  }
  {
    // PSR1: no ALPM; a sink that went away fails at the first DPCD write and nothing reaches the firmware.
    Rig rig(dcn31_yellow_carp());
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    AmdDisplayPsrConfig c = edp_config();
    c.sink.frame_capture_indication = true;
    CHECK(psr.setup_psr(c) == S::Ok);
    CHECK(rig.sink.writes().size() == 2 && rig.sink.writes()[1].data[0] == 0x0D);
    CHECK(le32(rig.slot(0) + 4) == 0 && le16(rig.slot(1) + 4 + 4) == 0x0900);
    Rig gone(dcn35());
    gone.sink.set_failing(true);
    AmdDisplayPsr psr2(gone.dmub, gone.sink, gone.time, gone.identity);
    CHECK(psr2.setup_psr(c) == S::Failed && !psr2.psr_ready());
    CHECK(le32(gone.slot(0)) != header(64, 0, 8));
  }
  {
    // The firmware stops consuming the ring: the command times out and the state stays not ready.
    Rig rig(dcn35());
    rig.fake.consume = false;
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    CHECK(psr.setup_psr(edp_config()) == S::Timeout && !psr.psr_ready() && psr.dmub_status() == DmubStatus::Timeout);
  }
  {
    // DCE has no DMCUB PSR.
    Rig rig(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Cz), 0, 0x9874));
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    CHECK(psr.setup_psr(edp_config()) == S::NotSupported);
  }
}

void test_replay_sequence() {
  {
    Rig rig(dcn35());
    rig.sink.set(0x379, 6);
    rig.sink.set(0x37A, 9);
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    CHECK(psr.set_replay_power_opt(1) == S::BadArgument);
    AmdDisplayReplayConfig c;
    c.pipe.otg = 2; c.pipe.dpp = 2; c.pipe.dig_fe = 1; c.pipe.transmitter = 3; c.pipe.aux = 3; c.pipe.panel = 0;
    c.h_total = 2200; c.pixel_clock_khz = 148'500; c.dp_phy = 3;
    c.alpm_supported = true; c.auxless_alpm = true; c.auxless.lttpr_count = 1; c.fec_enabled = true;
    CHECK(psr.setup_replay(c) == S::Ok && psr.replay_ready());
    const auto& w = rig.sink.writes();
    CHECK(w.size() == 3 && w[0].address == 0x37B && w[0].data[0] == 0 && w[1].address == 0x37B && w[1].data[0] == 0x35 &&
          w[2].address == 0x116 && w[2].data[0] == 0x05);
    const uint8_t* d = rig.slot(0) + 4;
    CHECK(le32(rig.slot(0)) == header(83, 0, 40) && le32(d + 4) == (kDmubReplayHwFec | 1u << 8) && d[9] == 2 && d[11] == 3 && d[14] == 6 &&
          d[15] == 9 && le32(d + 16) == 14815 && d[20] == 3 && d[34] == 1);
    rig.answer({0x00, 0x00, 0x20});
    CHECK(psr.enable_replay(true, true) == S::Ok && le32(rig.slot(1)) == header(83, 1, 8) && rig.slot(1)[4] == 1);
    CHECK((rig.fake.gpint_log.back() & 0x0FFFFFFF) == (13u << 16));
    rig.answer({0x5B});
    uint32_t state = 0;
    CHECK(psr.replay_state(&state) == S::Ok && state == 0x5B);
    CHECK(psr.set_replay_power_opt(5) == S::Ok && le32(rig.slot(2)) == header(83, 2, 8));
    CHECK(psr.set_replay_coasting_vtotal(4500, 1) == S::Ok && le32(rig.slot(3)) == header(83, 3, 8));
    CHECK(psr.set_replay_power_opt_and_coasting_vtotal(5, 4500, 1) == S::Ok && le32(rig.slot(4)) == header(83, 4, 16));
    CHECK(psr.set_replay_timing_sync(true) == S::Ok && le32(rig.slot(5)) == header(83, 5, 4));
    CHECK(psr.set_replay_frameupdate_timer(true, 60) == S::Ok && le32(rig.slot(6)) == header(83, 6, 4));
    CHECK(psr.set_replay_pseudo_vtotal(2250) == S::Ok && le32(rig.slot(7)) == header(83, 7, 4));
    CHECK(psr.disable_replay_adaptive_sync_sdp(true) == S::Ok && le32(rig.slot(8)) == header(83, 8, 4));
    CHECK(psr.replay_general(DmubReplayGeneral::VideoConferencing, 1, 0) == S::Ok && le32(rig.slot(9)) == header(83, 0x10, 12));
    rig.answer({0x10});
    CHECK(psr.enable_replay(false, true) == S::Timeout);
  }
  {
    // No ALPM: 0x116 = 0, the hardware flags say unsupported; a sink whose deviation bytes cannot be read fails.
    Rig rig(dcn35());
    AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
    AmdDisplayReplayConfig c;
    c.h_total = 2200; c.pixel_clock_khz = 148'500;
    CHECK(psr.setup_replay(c) == S::Ok && rig.sink.writes().back().data[0] == 0);
    CHECK(le32(rig.slot(0) + 8) == uint32_t(DmubAlpmMode::Unsupported) << 8);
    c.pixel_clock_khz = 0;
    CHECK(psr.setup_replay(c) == S::BadArgument && !psr.replay_ready());
    Rig gone(dcn35());
    AmdDisplayPsr psr2(gone.dmub, gone.sink, gone.time, gone.identity);
    gone.sink.on_write = [&](uint32_t, const std::vector<uint8_t>&) { gone.sink.set_failing(true); };
    c.pixel_clock_khz = 148'500;
    CHECK(psr2.setup_replay(c) == S::Failed);
  }
}

void test_panel_replay_sequence() {
  Rig rig(dcn35());
  AmdDisplayPsr psr(rig.dmub, rig.sink, rig.time, rig.identity);
  CHECK(psr.enable_panel_replay(true) == S::BadArgument);
  AmdDisplayReplayConfig c;
  c.h_total = 2200; c.pixel_clock_khz = 148'500; c.sink_pixel_clock_khz = 148'350;
  c.alpm_supported = true; c.auxless_alpm = true; c.selective_update = true; c.su_y_granularity_extended = true; c.frame_skipping = true;
  c.hpo_stream_encoder = 1; c.hpo_link_encoder = 2;
  CHECK(psr.setup_panel_replay(c) == S::Ok);
  const auto& w = rig.sink.writes();
  CHECK(w.size() == 6 && w[0].address == 0x1B0 && w[0].data[0] == 0 && w[1].address == 0x1B1 && w[1].data[0] == 0 &&
        w[2].address == 0x1B0 && w[2].data[0] == 0x7F && w[3].address == 0x1B1 && w[3].data[0] == 0x04 && w[4].address == 0x116 &&
        w[4].data[0] == 0x0D && w[5].address == 0x37B && w[5].data[0] == 0x20);
  CHECK(le32(rig.slot(0)) == header(94, 1, 52) && le32(rig.slot(0) + 4 + 0x14) == 1'485'000 && le32(rig.slot(0) + 4 + 0x18) == 1'483'500);
  CHECK(psr.enable_panel_replay(true) == S::Ok && le32(rig.slot(1)) == header(94, 0, 8) && rig.slot(1)[8] == 1 && rig.slot(1)[9] == 2);
  DmubPanelReplayState st;
  st.update_flags = 1u << uint32_t(DmubPanelReplayUpdate::PseudoVtotal);
  st.pseudo_vtotal = 1200;
  CHECK(psr.update_panel_replay(st) == S::Ok && le32(rig.slot(2)) == header(94, 2, 24) && le32(rig.slot(2) + 20) == 1200);
  // A non-embedded link: only the enable bit.
  Rig dp(dcn35());
  AmdDisplayPsr psr2(dp.dmub, dp.sink, dp.time, dp.identity);
  c.embedded = false;
  c.frame_skipping = false;
  c.su_y_granularity_extended = false;
  c.alpm_supported = false;
  CHECK(psr2.setup_panel_replay(c) == S::Ok && dp.sink.writes()[2].data[0] == 0x01 && dp.sink.writes()[3].data[0] == 0 &&
        dp.sink.writes()[4].data[0] == 0 && dp.sink.writes().size() == 5);
}

}  // namespace

int main() {
  test_psr_commands();
  test_replay_commands();
  test_states_and_levels();
  test_psr_settings_and_quirks();
  test_psr_sequence();
  test_replay_sequence();
  test_panel_replay_sequence();
  if (g_failed == 0) printf("AmdDisplayPsrTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
