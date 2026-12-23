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

// The DSI host (DisplayMdpDpu.md 7.6, 12.4, 13.1, 13.2) against a register model and the DSI panel model: PHY and software reset,
// the timing and DSC registers, the host enable sequence per version, command DMA transfers and their completion (polled and by
// interrupt), the video-mode rules, reads with chunking, the error interrupt and the recovery, and the failure paths (no buffer,
// timeouts, a host that reads all ones) with nothing left enabled.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeQcomDisplayDsiPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeQcomDisplayDsiPanel;
using drivertest::RegisterModel;
namespace d = dsi_reg::dsi;
namespace irq = dsi_reg::dsi_irq;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static DsiVersion six_g(uint32_t value) { return DsiVersion{DsiGeneration::SixG, value, 4}; }
static constexpr uint32_t kClkAll = 0x23f;

struct Rig {
  drivertest::EventLog log;
  RegisterModel regs{"dsi", 0x400, &log};
  FakeDriverTime time{&log};
  DmaArena arena;
  hardware::driver::DmaBuffer buffer;
  FakeQcomDisplayDsiPanel panel;
  DsiHost host;
  uint32_t shift;

  explicit Rig(DsiVersion v = six_g(0x20040001), bool delivered = false)
      : panel(regs, v.register_shift), host(regs, time, v, delivered), shift(v.register_shift) {
    for (const uint32_t w1c : {d::kAckErrStatus, d::kTimeoutStatus, d::kClkStatus, d::kFifoStatus, d::kStatus0, d::kDln0PhyErr})
      regs.define(at(w1c)).write_one_to_clear();
    if (!buffer.allocate(arena, 4096, 4096, hardware::driver::DmaZone::Below4G)) printf("no buffer\n");
    host.set_dma_buffer(&buffer, buffer.bus());
  }
  uint32_t at(uint32_t v2_offset) const { return v2_offset + shift; }
  uint32_t enables() const { return static_cast<uint32_t>(regs.peek(at(d::kIntrCtrl))) & 0x02220202u; }
};

static DsiMode panel_mode() { return DsiMode{164'256'000, 1080, 1100, 1120, 1160, 2340, 2350, 2352, 2360}; }

static void test_resets() {
  Rig rig;
  rig.host.phy_reset();
  CHECK(rig.regs.wrote_exactly({{0x12c, 1}, {0x12c, 0}}));
  CHECK(rig.time.total_delay_us() == 1'100);
  CHECK(rig.log.in_order({"dsi w 0x12c 0x1", "delay 1000", "dsi w 0x12c 0x0", "delay 100"}));

  // A running host: ENABLE off, clocks forced, RESET pulse of 20 ms, CTRL back.
  rig.regs.clear_log();
  rig.regs.poke(0x4, 0x1f1);
  rig.host.software_reset();
  CHECK(rig.regs.wrote_exactly({{0x4, 0x1f0}, {0x11c, kClkAll}, {0x118, 1}, {0x118, 0}, {0x4, 0x1f1}}));
  CHECK(rig.log.in_order({"dsi w 0x118 0x1", "delay 20000", "dsi w 0x118 0x0"}));
  // A stopped host: no CTRL writes.
  rig.regs.clear_log();
  rig.regs.poke(0x4, 0);
  rig.host.software_reset();
  CHECK(rig.regs.wrote_exactly({{0x11c, kClkAll}, {0x118, 1}, {0x118, 0}}));
  // The v2 host: unshifted.
  Rig old(DsiVersion{DsiGeneration::V2, 0x02000000, 0});
  old.host.phy_reset();
  CHECK(old.regs.wrote_exactly({{0x128, 1}, {0x128, 0}}));
}

static void test_timing() {
  {  // Video, 6G.
    Rig rig;
    DsiTimingInput in;
    in.mode = panel_mode();
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    CHECK(rig.regs.wrote_exactly({{0x24, 1140u << 16 | 60u}, {0x28, 2350u << 16 | 10u}, {0x2c, 2359u << 16 | 1159u}, {0x30, 20u << 16}, {0x34, 0},
                                  {0x38, 2u << 16}}));
    // Bonded: the horizontal values halved.
    rig.regs.clear_log();
    in.bonded = true;
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    CHECK(rig.regs.wrote_exactly({{0x24, 570u << 16 | 30u}, {0x28, 2350u << 16 | 10u}, {0x2c, 2359u << 16 | 579u}, {0x30, 10u << 16}, {0x34, 0},
                                  {0x38, 2u << 16}}));
  }
  {  // Command mode: word count hdisplay * 3 + 1, DCS long write on the virtual channel.
    Rig rig;
    DsiTimingInput in;
    in.mode = panel_mode();
    in.video = false;
    in.virtual_channel = 2;
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    CHECK(rig.regs.wrote_exactly({{0x58, 3241u << 16 | 2u << 8 | 0x39u}, {0x5c, 2340u << 16 | 1080u}}));
    // DSC: two 540-byte slices per line, one per packet: line of ceil(1080 * 8 / 24) = 360 pixel clocks, word count 541.
    rig.regs.clear_log();
    rig.regs.poke(0x2a8, 0x12340000);   // stream 1 is left alone
    in.virtual_channel = 0;
    in.dsc = true, in.slice_chunk_size = 540, in.slices_per_line = 2;
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    CHECK(rig.regs.peek(0x2a8) == 0x12343941u && rig.regs.peek(0x2ac) == 540);
    CHECK(rig.regs.peek(0x58) == (541u << 16 | 0x39u) && rig.regs.peek(0x5c) == (2340u << 16 | 360u));
    // Widebus needs a 2.5.0 host.
    in.widebus = true;
    CHECK(rig.host.set_timing(in) == DsiHostError::Unsupported);
  }
  {  // DSC video with widebus on 2.5.0: bits per pixel clock = bpc * 3.
    Rig rig(six_g(0x20050000));
    DsiTimingInput in;
    in.mode = panel_mode();
    in.dsc = true, in.dsc_bpc = 10, in.slice_chunk_size = 540, in.slices_per_line = 2, in.widebus = true;
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    CHECK(rig.regs.peek(0x2a0) == (540u << 16 | 0x0bu << 8 | 0x40u | 1u));
    CHECK(rig.regs.peek(0x24) == (348u << 16 | 60u) && rig.regs.peek(0x2c) == (2359u << 16 | 367u));
    // Command mode with widebus: 48 bits per pixel clock.
    in.video = false;
    CHECK(rig.host.set_timing(in) == DsiHostError::None && rig.regs.peek(0x5c) == (2340u << 16 | 180u));
    // One slice per line, end-of-line bytes 541 % 3 = 1.
    in.slice_chunk_size = 541, in.slices_per_line = 1;
    CHECK(rig.host.set_timing(in) == DsiHostError::None && (rig.regs.peek(0x2a8) & 0xffff) == (0x39u << 8 | 1u << 4 | 1u));
  }
  {  // Refusals write nothing.
    Rig rig;
    DsiTimingInput in;
    in.mode = panel_mode();
    in.mode.hsync_start = 1000;   // before the active end
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    in.mode = panel_mode();
    in.mode.htotal = 70000;       // does not fit 16 bits
    in.mode.hsync_end = 69000, in.mode.hsync_start = 68000;
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    in.mode = panel_mode();
    in.dsc = true, in.slice_chunk_size = 540, in.slices_per_line = 3;   // 3 packets per line cannot be encoded
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    in.slices_per_line = 0;
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    in.slices_per_line = 2, in.dsc_bpc = 9;
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    in.dsc = false, in.virtual_channel = 4;
    CHECK(rig.host.set_timing(in) == DsiHostError::BadArgument);
    CHECK(rig.regs.writes().empty());
    Rig old(DsiVersion{DsiGeneration::V2, 0x02000000, 0});
    in.virtual_channel = 0, in.dsc = true, in.dsc_bpc = 8;
    CHECK(old.host.set_timing(in) == DsiHostError::Unsupported && old.regs.writes().empty());
  }
}

static DsiHostSettings video_settings() {
  DsiHostSettings s;
  s.traffic_mode = 2;
  s.dst_format = 3;
  s.clk_pre = 0x0a, s.clk_post = 0x0b, s.clk_pre_inc_by_2 = true;
  s.continuous_clock = true, s.phy_clear_hs_req_sel = true;
  return s;
}

static void test_enable() {
  {  // Video on a 2.4.1 host: the order of 12.4 steps 1 to 9.
    Rig rig;
    rig.regs.poke(0xac, 0x01000000);   // HS_REQ_SEL_PHY set before
    CHECK(rig.host.enable_host(video_settings()) == DsiHostError::None);
    CHECK(rig.regs.wrote_in_order({{0x10, 0x9230}, {0x20, 0}, {0x3c, 0x14000000}, {0x90 - 0xc, 0x80001004}, {0xc4, 0x0b0a}, {0x180, 1}, {0xcc, 1},
                                   {0x10c, 0x13ff3fe0}, {0x110, irq::kMaskError}, {0x11c, kClkAll}, {0x4, 0x1f1}, {0xb0, 0}, {0xac, 0x10000000}}));
    CHECK(rig.regs.writes_to(0x2d8).empty() && rig.regs.writes_to(0x1b8).empty());
    rig.host.set_operating_mode(true);
    CHECK(rig.regs.peek(0x4) == 0x1f3);
    rig.host.set_operating_mode(false);
    CHECK(rig.regs.peek(0x4) == 0x1f1);
    rig.host.power_off();
    CHECK(rig.regs.peek(0x4) == 0 && rig.enables() == 0);
  }
  {  // Command mode: CMD_CFG0/1 and burst mode; CMD_MDP_DONE with the mode.
    Rig rig;
    DsiHostSettings s = video_settings();
    s.video = false, s.dst_format = 8, s.rgb_swap = 2, s.r_sel = true, s.lanes = 2, s.lane_swap = 3, s.eot_forbidden = true;
    s.continuous_clock = false;
    CHECK(rig.host.enable_host(s) == DsiHostError::None);
    CHECK(rig.regs.wrote_in_order({{0x40, 2u << 16 | 1u << 4 | 8u}, {0x44, 0x13c2c}, {0x1b8, 0x10000}, {0x3c, 0x14000000}, {0xcc, 0}, {0x4, 0x131},
                                   {0xb0, 3}}));
    CHECK(rig.regs.writes_to(0x10).empty() && rig.regs.writes_to(0xac).empty());
    rig.host.set_operating_mode(true);
    CHECK(rig.regs.peek(0x4) == 0x135 && rig.enables() == (irq::kMaskError | irq::kMaskCmdMdpDone));
    rig.host.set_operating_mode(false);
    CHECK(rig.regs.peek(0x4) == 0x131 && rig.enables() == irq::kMaskError);
  }
  {  // A 1.0 host: no BLOCK_DMA_WITHIN_FRAME, no T_CLK_PRE_EXTEND, no burst mode.
    Rig rig(six_g(0x10000000));
    DsiHostSettings s = video_settings();
    s.video = false, s.dst_format = 8;
    CHECK(rig.host.enable_host(s) == DsiHostError::None);
    CHECK(rig.regs.peek(0x84) == 0x80000004u && rig.regs.writes_to(0x180).empty() && rig.regs.writes_to(0x1b8).empty());
  }
  {  // 2.5.0: DSC video widens the data bus; command widebus in MDP_CTRL2; C-PHY mode.
    Rig rig(six_g(0x20050000));
    DsiHostSettings s = video_settings();
    s.dsc = true, s.cphy = true, s.lanes = 3;
    CHECK(rig.host.enable_host(s) == DsiHostError::None);
    CHECK(rig.regs.peek(0x10) == (0x9230u | 1u << 25) && rig.regs.peek(0x2d8) == 1 && rig.regs.peek(0x4) == 0x171);
    s.video = false, s.dst_format = 8, s.widebus = true, s.cphy = false;
    CHECK(rig.host.enable_host(s) == DsiHostError::None && rig.regs.peek(0x1b8) == 0x110000u);
  }
  {  // Refusals write nothing.
    Rig rig;
    DsiHostSettings s = video_settings();
    s.dst_format = 5;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.video = false, s.dst_format = 5;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.lanes = 5;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.cphy = true, s.lanes = 4;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.clk_pre = 64;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.traffic_mode = 3;
    CHECK(rig.host.enable_host(s) == DsiHostError::BadArgument);
    s = video_settings(), s.widebus = true;
    CHECK(rig.host.enable_host(s) == DsiHostError::Unsupported);
    CHECK(rig.regs.writes().empty());
  }
}

static DsiHostSettings command_settings() {
  DsiHostSettings s = video_settings();
  s.video = false, s.dst_format = 8, s.continuous_clock = false;
  return s;
}

static void test_transfer() {
  const uint8_t params[2] = {0x29, 0};
  const DsiPacket display_on{0, dsi_type::kDcsShortWrite0, ConstByteView(params).first(1)};
  {  // Polled completion; CTRL gets command mode for the transfer and back afterwards; HS (low power cleared).
    Rig rig;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    rig.regs.clear_log();
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::None);
    CHECK(rig.panel.sent.size() == 1 && rig.panel.sent[0].type == 0x05 && rig.panel.sent[0].payload[0] == 0x29 && rig.panel.violations.empty());
    CHECK(rig.regs.wrote_in_order({{0x4, 0x1f5}, {0x3c, 0x10000000}, {0x48, rig.buffer.bus()}, {0x4c, 4}, {0x110, irq::kMaskError | irq::kMaskCmdDmaDone},
                                   {0x90, 1}, {0x110, irq::kCmdDmaDone | irq::kMaskError | irq::kMaskCmdDmaDone}, {0x110, irq::kMaskError}, {0x4, 0x1f1}}));
    CHECK(rig.host.dma_done_count() == 1 && rig.enables() == irq::kMaskError && rig.regs.peek(0x4) == 0x1f1);
    // Low power keeps the bit.
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), true) == DsiHostError::None && (rig.regs.peek(0x3c) & d::kCmdDmaCtrlLowPower) != 0);
  }
  {  // Completion by interrupt: the routine runs 300 us after the trigger.
    Rig rig(six_g(0x20040001), true);
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    rig.regs.define(0x90).on_write([&rig](uint64_t) {
      rig.panel.sent.push_back({});
      rig.regs.poke_bits(0x110, irq::kCmdDmaDone);
      rig.time.at(300, [&rig] { (void)rig.host.handle_interrupt(); });
    });
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::None);
    CHECK(rig.time.total_delay_us() >= 300 && rig.host.dma_done_count() == 1);
  }
  {  // No completion: 200 ms, then the state of before.
    Rig rig;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    rig.panel.complete_dma = false;
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::Timeout);
    CHECK(rig.time.total_delay_us() - before >= 200'000 && rig.enables() == irq::kMaskError && rig.regs.peek(0x4) == 0x1f1);
  }
  {  // Video running: packets no longer than a line, and the DMA waits for VIDEO_DONE.
    Rig rig;
    CHECK(rig.host.enable_host(video_settings()) == DsiHostError::None);
    DsiTimingInput in;
    in.mode = panel_mode();
    CHECK(rig.host.set_timing(in) == DsiHostError::None);
    rig.host.set_operating_mode(true);
    std::vector<uint8_t> payload(3237, 0x11);
    const DsiPacket too_long{0, dsi_type::kDcsLongWrite, ConstByteView(payload.data(), payload.size())};
    rig.regs.clear_log();
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&too_long, 1), false) == DsiHostError::TooLong && rig.regs.writes().empty());
    const DsiPacket line{0, dsi_type::kDcsLongWrite, ConstByteView(payload.data(), 3236)};
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&line, 1), false) == DsiHostError::None);
    CHECK(rig.regs.wrote_in_order({{0x110, irq::kMaskError | irq::kMaskVideoDone}, {0x110, irq::kMaskError}, {0x90, 1}}));
    CHECK(rig.panel.sent.size() == 1 && rig.panel.sent[0].payload.size() == 3236 && rig.panel.violations.empty());
    CHECK(rig.regs.peek(0x4) == 0x1f3);   // video mode stays, command mode off again
    // No VIDEO_DONE: 70 ms, no trigger.
    rig.panel.video_done_arrives = false;
    rig.regs.clear_log();
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::Timeout);
    CHECK(rig.regs.writes_to(0x90).empty() && rig.enables() == irq::kMaskError && rig.regs.peek(0x4) == 0x1f3);
  }
  {  // Buffer problems.
    Rig rig;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    std::vector<uint8_t> payload(5000, 1);
    const DsiPacket big{0, dsi_type::kDcsLongWrite, ConstByteView(payload.data(), payload.size())};
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&big, 1), false) == DsiHostError::TooLong);
    const DsiPacket bad{5, dsi_type::kDcsShortWrite0, ConstByteView()};
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&bad, 1), false) == DsiHostError::BadArgument);
    rig.host.set_dma_buffer(&rig.buffer, 0x100000000ull);
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::NoBuffer);
    rig.host.set_dma_buffer(&rig.buffer, rig.buffer.bus() + 2);
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::NoBuffer);
    rig.host.set_dma_buffer(nullptr, 0);
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::NoBuffer);
    CHECK(rig.panel.sent.empty());
    // A host that lost power.
    rig.host.set_dma_buffer(&rig.buffer, rig.buffer.bus());
    rig.regs.set_dead(true);
    CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&display_on, 1), false) == DsiHostError::DeviceGone);
  }
}

static void test_read() {
  std::vector<uint8_t> memory(64);
  for (uint32_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<uint8_t>(0x40 + i);
  const uint8_t command[1] = {0xda};
  for (const uint32_t version : {0x20040001u, 0x10000000u}) {   // with and without RDBK_DATA_CTRL
    Rig rig(six_g(version));
    rig.panel.memory = memory;
    rig.panel.report_count = version >= 0x10010000;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    uint8_t one[1];
    uint32_t received = 0;
    CHECK(rig.host.read(0, dsi_type::kDcsRead, ConstByteView(command), false, ByteView(one), &received) == DsiHostError::None);
    CHECK(received == 1 && one[0] == 0x40);
    CHECK(rig.panel.sent.size() == 2 && rig.panel.sent[0].type == 0x37 && rig.panel.sent[0].payload[0] == 1 && rig.panel.sent[1].type == 0x06);
    CHECK(rig.panel.sent[1].payload[0] == 0xda && (rig.panel.sent[1].flags & 0x20) != 0);
    if (version >= 0x10010000) CHECK(rig.regs.wrote_in_order({{0x1d4, 1}, {0x1d4, 0}, {0x90, 1}}));
    else CHECK(rig.regs.writes_to(0x1d4).empty());
    std::vector<uint8_t> rx(30);
    CHECK(rig.host.read(1, dsi_type::kDcsRead, ConstByteView(command), true, ByteView(rx.data(), rx.size()), &received) == DsiHostError::None);
    CHECK(received == 30 && std::vector<uint8_t>(memory.begin(), memory.begin() + 30) == rx && rig.panel.reads == 4);
    CHECK(rig.panel.max_return == 30 && rig.panel.violations.empty());
  }
  {  // Generic read with two parameters; a panel with fewer bytes.
    Rig rig;
    rig.panel.memory.assign(memory.begin(), memory.begin() + 6);
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    const uint8_t two[2] = {1, 2};
    std::vector<uint8_t> rx(20);
    uint32_t received = 0;
    CHECK(rig.host.read(0, dsi_type::kGenericRead2, ConstByteView(two), false, ByteView(rx.data(), rx.size()), &received) == DsiHostError::None);
    CHECK(received == 6 && rx[5] == 0x45 && rig.panel.sent.back().type == 0x24);
  }
  {  // Acknowledge-and-error answer; an appended report on a good answer.
    Rig rig;
    rig.panel.memory = memory;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    rig.panel.answer_ack_error = true, rig.panel.ack_error = 0x0420;
    uint8_t rx[4];
    uint32_t received = 0;
    CHECK(rig.host.read(0, dsi_type::kDcsRead, ConstByteView(command), false, ByteView(rx), &received) == DsiHostError::AckError);
    CHECK(rig.host.last_error_report() == 0x0420 && received == 0);
    rig.panel.answer_ack_error = false, rig.panel.append_report = true, rig.panel.ack_error = 0x0001;
    std::vector<uint8_t> big(40);
    CHECK(rig.host.read(0, dsi_type::kDcsRead, ConstByteView(command), false, ByteView(big.data(), big.size()), &received) == DsiHostError::None);
    CHECK(received == 40 && std::vector<uint8_t>(memory.begin(), memory.begin() + 40) == big && rig.host.last_error_report() == 0x0001);
  }
  {  // Refusals and a read whose DMA never completes.
    Rig rig;
    CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
    uint8_t rx[2];
    uint32_t received = 0;
    const uint8_t three[3] = {1, 2, 3};
    CHECK(rig.host.read(0, dsi_type::kDcsRead, ConstByteView(command), false, ByteView(), &received) == DsiHostError::BadArgument);
    CHECK(rig.host.read(0, dsi_type::kDcsShortWrite0, ConstByteView(command), false, ByteView(rx), &received) == DsiHostError::BadArgument);
    CHECK(rig.host.read(0, dsi_type::kGenericRead2, ConstByteView(three), false, ByteView(rx), &received) == DsiHostError::BadArgument);
    CHECK(rig.panel.sent.empty());
    rig.panel.complete_dma = false;
    CHECK(rig.host.read(0, dsi_type::kDcsRead, ConstByteView(command), false, ByteView(rx), &received) == DsiHostError::Timeout);
    CHECK(rig.enables() == irq::kMaskError && rig.regs.peek(0x4) == 0x1f1);
  }
}

static void test_interrupts() {
  Rig rig;
  CHECK(rig.host.enable_host(command_settings()) == DsiHostError::None);
  rig.host.set_operating_mode(true);
  // Not ours.
  CHECK(rig.host.handle_interrupt() == 0);
  // MDP done and an error with every error register set.
  rig.regs.poke_bits(0x110, irq::kCmdMdpDone | irq::kError);
  rig.regs.poke(0x68, 0x00001000);   // ACK_ERR_STATUS
  rig.regs.poke(0xc0, 0x00000011);   // TIMEOUT_STATUS
  rig.regs.poke(0x120, d::kClkStatusPllUnlocked | d::kClkStatusDsiAonPclkActive);
  rig.regs.poke(0xc, d::kFifoStatusVideoMdpFifoUnderflow | d::kFifoStatusDln0HsFifoEmpty);
  rig.regs.poke(0x8, d::kStatus0InterleaveOpContention | d::kStatus0DsiBusy);
  rig.regs.poke(0xb4, d::kDln0PhyErrDln0ErrEsc);
  rig.regs.clear_log();
  CHECK(rig.host.handle_interrupt() == (irq::kCmdMdpDone | irq::kError));
  CHECK(rig.host.mdp_done_count() == 1);
  CHECK((rig.regs.peek(0x110) & 0x01110101u) == 0 && rig.enables() == (irq::kMaskError | irq::kMaskCmdMdpDone));   // acknowledged, enables kept
  CHECK(rig.regs.wrote_in_order({{0x68, 0x1000}, {0x68, 0}}));
  CHECK(rig.regs.peek(0xc0) == 0 && rig.regs.peek(0x120) == d::kClkStatusDsiAonPclkActive);
  CHECK(rig.regs.peek(0xc) == d::kFifoStatusDln0HsFifoEmpty && rig.regs.peek(0x8) == d::kStatus0DsiBusy && rig.regs.peek(0xb4) == 0);
  CHECK(rig.host.take_errors() == (dsi_error::kAck | dsi_error::kTimeout | dsi_error::kPllUnlocked | dsi_error::kFifo | dsi_error::kMdpFifoUnderflow |
                                   dsi_error::kInterleaveContention | dsi_error::kPhy));
  CHECK(rig.host.take_errors() == 0);
  // The underflow asks for a software reset, done once by recover().
  rig.regs.clear_log();
  CHECK(rig.host.recover());
  CHECK(rig.regs.wrote_in_order({{0x4, 0x1f4}, {0x118, 1}, {0x118, 0}, {0x4, 0x1f5}}));
  CHECK(!rig.host.recover());
  // An error interrupt with nothing set reports nothing.
  rig.regs.poke_bits(0x110, irq::kError);
  CHECK(rig.host.handle_interrupt() == irq::kError && rig.host.take_errors() == 0);
  // A host that reads all ones: nothing dispatched, waits end at once.
  rig.regs.set_dead(true);
  CHECK(rig.host.handle_interrupt() == 0);
  rig.regs.set_dead(false);
  rig.panel.complete_dma = false;
  rig.regs.define(0x110).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
  const uint8_t p[1] = {0x29};
  const DsiPacket packet{0, dsi_type::kDcsShortWrite0, ConstByteView(p)};
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.host.transfer(ArrayView<const DsiPacket>(&packet, 1), false) == DsiHostError::DeviceGone);
  CHECK(rig.time.total_delay_us() - before < 1000);
}

int main() {
  test_resets();
  test_timing();
  test_enable();
  test_transfer();
  test_read();
  test_interrupts();
  if (g_failed != 0) {
    printf("QcomDisplayDsiHostTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiHostTest: all passed\n");
  return 0;
}
