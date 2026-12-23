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

// The Qualcomm DP controller bring-up, HPD and interrupts (DisplayMdpDpu.md 12.7.1, 14.4) and the AUX channel (13.4) against the
// controller-and-sink model tests/FakeQcomDisplayDpSink.hpp: the controller table, the software reset, HPD enable/disable/state,
// the interrupt triplets and INTR_STATUS4, the interrupt routine's acknowledges and events, AUX init, the command FIFO words, the
// TRANS_CTRL flags of native and I2C requests, the PHY AUX interrupt clear, every interrupt decode in priority order, short replies,
// the 250 ms time-out with the AUX reset and the recalibration after every fifth native failure, DPCD access in pieces with retries,
// and the EDID read with the segment pointer, a size limit and failures.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeQcomDisplayDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::FakeQcomDisplayDpSink;
using drivertest::RegisterModel;
namespace r = dp_reg::dp_controller;
using Mis = FakeQcomDisplayDpSink::Misbehave;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

struct Calibration final : IDpAuxPhyCalibration {
  int calls = 0;
  void calibrate_aux() override { ++calls; }
};

struct Rig {
  drivertest::EventLog log;
  FakeQcomDisplayDpSink sink{&log};
  FakeDriverTime time{&log};
  Calibration calibration;
  DpController ctrl;
  DpAux aux;
  explicit Rig(bool edp = false) : ctrl(sink.ahb, sink.aux, time, edp), aux(ctrl, time, false, &calibration) {}
  void up() {
    ctrl.enable_interrupts(false);
    aux.init();
    aux.set_transfers_enabled(true);
    sink.aux.clear_log();
  }
};

static void test_configs() {
  const DpControllerConfig* c = find_dp_controller_config("SC8180X");
  CHECK(c != nullptr && c->io_count == 3 && dp_controller_index(*c, 0xae9a000) == 2 && (c->edp_mask & 4) && c->wide_bus);
  c = find_dp_controller_config("sdm845");
  CHECK(c != nullptr && !c->wide_bus && dp_controller_index(*c, 0xae90000) == 0 && dp_controller_index(*c, 0xae98000) == -1);
  c = find_dp_controller_config("sc8280xp-mdss1");
  CHECK(c != nullptr && dp_controller_index(*c, 0x220a0000) == 3);
  c = find_dp_controller_config("sc7280");
  CHECK(c != nullptr && c->edp_mask == 0b10);
  CHECK(find_dp_controller_config("glymur") != nullptr && find_dp_controller_config("sm8250") == nullptr && find_dp_controller_config("") == nullptr);
}

static void test_regions() {
  DpRegions d{};
  const DpRegion one[1] = {{0xae90000, 0x1400}};
  CHECK(split_dp_regions(ArrayView<const DpRegion>(one), &d) && d.streams == 1);
  CHECK(d.ahb.base == 0xae90000 && d.ahb.size == 0x200 && d.aux.base == 0xae90200 && d.aux.size == 0x200);
  CHECK(d.link.base == 0xae90400 && d.link.size == 0xc00 && d.stream[0].base == 0xae91000 && d.stream[0].size == 0x400);
  const DpRegion small[1] = {{0xae90000, 0x13fc}};
  CHECK(!split_dp_regions(ArrayView<const DpRegion>(small), &d));
  const DpRegion five[5] = {{0xae90000, 0x200}, {0xae90200, 0x200}, {0xae90400, 0xc00}, {0xae91000, 0x400}, {0xae91400, 0x400}};
  CHECK(split_dp_regions(ArrayView<const DpRegion>(five), &d) && d.streams == 2 && d.stream[1].base == 0xae91400 && d.link.size == 0xc00);
  CHECK(!split_dp_regions(ArrayView<const DpRegion>(five, 3), &d) && !split_dp_regions(ArrayView<const DpRegion>(five, 2), &d));
  CHECK(split_dp_regions(ArrayView<const DpRegion>(five, 4), &d) && d.streams == 1);
  const DpRegion bad[4] = {{0x1000, 0x200}, {0x1200, 0}, {0x1400, 0xc00}, {0x2000, 0x400}};
  CHECK(!split_dp_regions(ArrayView<const DpRegion>(bad), &d) && !split_dp_regions(ArrayView<const DpRegion>(), &d));
  const DpRegion wrap[1] = {{~uint64_t{0} - 0x100, 0x2000}};
  CHECK(!split_dp_regions(ArrayView<const DpRegion>(wrap), &d) && !split_dp_regions(ArrayView<const DpRegion>(one), nullptr));
}

static void test_reset_and_hpd() {
  Rig g;
  CHECK(g.ctrl.reset() == r::kDpHwVersion12 && g.ctrl.hw_version() == r::kDpHwVersion12);
  CHECK(g.sink.ahb.wrote_exactly({{r::kRegDpSwReset, 1}, {r::kRegDpSwReset, 0}}));
  CHECK(g.log.in_order({"ahb w 0x10 0x1", "delay 1000", "ahb w 0x10 0x0", "ahb r 0x0 0x10020000"}));
  g.sink.aux.poke(r::kRegDpDpHpdReftimer, 0x13);
  g.ctrl.enable_hpd();
  CHECK(g.sink.aux.wrote_exactly({{r::kRegDpDpHpdReftimer, 0x10013}, {r::kRegDpDpHpdCtrl, 1}, {r::kRegDpDpHpdIntMask, 0xf}}));
  g.sink.hpd_state = 2;
  CHECK(g.ctrl.hpd_state() == DpHpdState::Connected);
  g.sink.hpd_state = 1;
  CHECK(g.ctrl.hpd_state() == DpHpdState::Pending);
  g.sink.hpd_state = 0;
  CHECK(g.ctrl.hpd_state() == DpHpdState::Disconnected);
  g.sink.hpd_state = 5;
  CHECK(g.ctrl.hpd_state() == DpHpdState::Other);
  g.sink.aux.clear_log();
  g.ctrl.disable_hpd();
  CHECK(g.sink.aux.wrote_exactly({{r::kRegDpDpHpdIntMask, 0}, {r::kRegDpDpHpdReftimer, 0x13}, {r::kRegDpDpHpdCtrl, 0}}));
  // A dead controller: HW_VERSION 0.
  g.sink.ahb.set_dead(true);
  CHECK(g.ctrl.reset() == 0);
  // eDP: no HPD programming, always connected.
  Rig e(true);
  e.ctrl.enable_hpd();
  e.ctrl.disable_hpd();
  e.sink.hpd_state = 0;
  CHECK(e.sink.aux.write_count() == 0 && e.ctrl.hpd_state() == DpHpdState::Connected);
}

static void test_interrupts() {
  Rig g;
  g.ctrl.enable_interrupts(true);
  CHECK(g.sink.ahb.wrote_exactly({{r::kRegDpIntrStatus, 0x09249248u << 2}, {r::kRegDpIntrStatus2, 0x249u << 2}, {r::kRegDpIntrMask4, 0x1f}}));
  CHECK(g.sink.mask1 == (0x09249248u << 2) && g.sink.mask2 == (0x249u << 2));
  // Nothing pending: not ours.
  CHECK(!g.ctrl.handle_interrupt());
  // Everything at once.
  g.sink.status1 = dp_aux_status::kDone | dp_aux_status::kPllUnlocked | 1;   // HPD bit 0 too (not acknowledged here)
  g.sink.status2 = dp_ctrl_status::kReadyForVideo | dp_ctrl_status::kFrameEnd;
  g.sink.status4 = dp_psr_status::kExit | dp_psr_status::kWakeError;
  g.sink.raise_hpd(dp_hpd_event::kPlug | dp_hpd_event::kIrqHpd);
  g.sink.aux.poke(r::kRegDpDpHpdIntMask, 0xf);
  g.sink.ahb.clear_log();
  CHECK(g.ctrl.handle_interrupt());
  CHECK(g.sink.ahb.writes_to(r::kRegDpIntrStatus) == std::vector<uint64_t>{((dp_aux_status::kDone | dp_aux_status::kPllUnlocked) << 1) | g.sink.mask1});
  CHECK(g.sink.ahb.writes_to(r::kRegDpIntrStatus2) ==
        std::vector<uint64_t>{((dp_ctrl_status::kReadyForVideo | dp_ctrl_status::kFrameEnd) << 1) | g.sink.mask2});
  CHECK(g.sink.ahb.writes_to(r::kRegDpIntrStatus4) == std::vector<uint64_t>{(dp_psr_status::kExit | dp_psr_status::kWakeError) << 1});
  CHECK(g.sink.status1 == 1 && g.sink.status2 == 0 && g.sink.status4 == 0 && g.sink.hpd_events == 0);
  CHECK(g.sink.aux.writes_to(r::kRegDpDpHpdIntAck) == std::vector<uint64_t>{3});
  CHECK(g.ctrl.take_hpd_events() == 3 && g.ctrl.take_hpd_events() == 0);
  CHECK(g.ctrl.take_aux_status() == dp_aux_status::kDone && g.ctrl.aux_interrupts() == 1);
  CHECK(g.ctrl.pll_unlocked_count() == 1 && g.ctrl.ready_for_video_count() == 1 && g.ctrl.frame_end_count() == 1);
  CHECK(g.ctrl.idle_pattern_count() == 0 && g.ctrl.crc_updated_count() == 0);
  CHECK(g.ctrl.take_psr_events() == (dp_psr_status::kExit | dp_psr_status::kWakeError));
  // Masked HPD events are acknowledged but not reported.
  g.sink.aux.poke(r::kRegDpDpHpdIntMask, dp_hpd_event::kUnplug);
  g.sink.raise_hpd(dp_hpd_event::kReplug | dp_hpd_event::kUnplug);
  CHECK(g.ctrl.handle_interrupt() && g.ctrl.take_hpd_events() == dp_hpd_event::kUnplug && g.sink.hpd_events == 0);
  // Disable.
  g.sink.ahb.clear_log();
  g.ctrl.disable_interrupts();
  CHECK(g.sink.ahb.wrote_exactly({{r::kRegDpIntrStatus, 0}, {r::kRegDpIntrStatus2, 0}, {r::kRegDpIntrMask4, 0}}));
  g.ctrl.enable_interrupts(false);
  CHECK(g.sink.ahb.writes_to(r::kRegDpIntrMask4).back() == 0);
  // Gone.
  g.sink.aux.set_dead(true);
  CHECK(!g.ctrl.handle_interrupt() && g.ctrl.gone());
}

static void test_aux_init_and_write() {
  Rig g;
  uint8_t buf[2] = {1, 2};
  CHECK(g.aux.native_write(0x100, ConstByteView(buf)).result == DpAuxResult::NotReady);   // not initialized
  g.sink.aux.poke(r::kRegDpAuxCtrl, 0x4);
  g.aux.init();
  CHECK(g.sink.aux.wrote_exactly({{r::kRegDpAuxCtrl, 0x6}, {r::kRegDpAuxCtrl, 0x4}, {r::kRegDpTimeoutCount, 0xffff}, {r::kRegDpAuxLimits, 0xffff},
                                  {r::kRegDpAuxCtrl, 0x5}}));
  CHECK(g.log.in_order({"aux w 0x30 0x6", "delay 1000", "aux w 0x30 0x4"}));
  CHECK(g.aux.native_write(0x100, ConstByteView(buf)).result == DpAuxResult::NotReady);   // DP: transfers off until connected
  g.ctrl.enable_interrupts(false);
  g.aux.set_transfers_enabled(true);
  g.sink.aux.clear_log();
  const DpAuxReply w = g.aux.native_write(0x10203, ConstByteView(buf));
  CHECK(w.result == DpAuxResult::Ack && w.bytes == 2);
  CHECK(g.sink.dpcd[0x10203] == 1 && g.sink.dpcd[0x10204] == 2);
  CHECK(g.sink.aux.writes_to(r::kRegDpAuxData) == (std::vector<uint64_t>{0x80000100u, 0x0200, 0x0300, 0x0100, 0x0100, 0x0200}));
  CHECK(g.sink.aux.writes_to(r::kRegDpAuxTransCtrl) == (std::vector<uint64_t>{0, r::kDpAuxTransCtrlGo}));
  CHECK(g.sink.phy_clears == 1 && g.sink.phy_cleared_sequence_ok);
  CHECK(g.log.in_order({"aux w 0x38 0x0", "aux r 0xbc 0x0", "aux w 0x4c 0x1f", "aux w 0x4c 0x9f", "aux w 0x4c 0x0", "aux w 0x38 0x200"}));
  // Deinit.
  g.sink.aux.clear_log();
  g.aux.deinit();
  CHECK(g.sink.aux.writes_to(r::kRegDpAuxCtrl) == std::vector<uint64_t>{0x4} && !g.aux.initialized());
  CHECK(g.aux.native_write(0x100, ConstByteView(buf)).result == DpAuxResult::NotReady);
}

static void test_aux_read_and_limits() {
  Rig g;
  g.up();
  for (uint32_t i = 0; i < 16; ++i) g.sink.dpcd[i] = static_cast<uint8_t>(0x10 + i);
  uint8_t out[16] = {};
  const DpAuxReply rd = g.aux.native_read(0, ByteView(out));
  CHECK(rd.result == DpAuxResult::Ack && rd.bytes == 16 && out[0] == 0x10 && out[15] == 0x1f);
  CHECK(g.sink.requests.back().read && g.sink.requests.back().length == 16 && g.sink.requests.back().address == 0);
  CHECK(g.sink.aux.writes_to(r::kRegDpAuxData) == (std::vector<uint64_t>{0x80001000u, 0, 0, 0x0f00, 0x80000001u}));
  CHECK(g.log.in_order({"aux w 0x38 0x0", "aux w 0x34 0x80000001"}));   // GO cleared before the reply is read
  // Short reply: 5 of 16 bytes.
  g.sink.script.push_back({Mis::Short, 5});
  const DpAuxReply sh = g.aux.native_read(0, ByteView(out));
  CHECK(sh.result == DpAuxResult::Ack && sh.bytes == 5);
  // Limits: native 16, I2C 128, write data 124; zero length needs no hardware.
  uint8_t big[129] = {};
  const size_t before = g.sink.requests.size();
  CHECK(g.aux.native_read(0, ByteView(big, 17)).result == DpAuxResult::BadArgument);
  CHECK(g.aux.native_write(0, ConstByteView(big, 17)).result == DpAuxResult::BadArgument);
  CHECK(g.aux.i2c_read(0x50, ByteView(big, 129)).result == DpAuxResult::BadArgument);
  CHECK(g.aux.i2c_write(0x50, ConstByteView(big, 125)).result == DpAuxResult::BadArgument);
  CHECK(g.aux.native_read(0x100000, ByteView(out, 1)).result == DpAuxResult::BadArgument);
  const DpAuxReply zero = g.aux.native_read(0, ByteView(out, 0));
  CHECK(zero.result == DpAuxResult::Ack && zero.bytes == 0 && g.sink.requests.size() == before);
  // I2C flags: read = I2C | NO_SEND_ADDR; write also NO_SEND_STOP; 124 data bytes fit.
  g.sink.edid.assign(256, 0x5a);
  CHECK(g.aux.i2c_read(0x50, ByteView(big, 128)).result == DpAuxResult::Ack);
  CHECK(g.sink.requests.back().trans_ctrl == (r::kDpAuxTransCtrlGo | r::kDpAuxTransCtrlI2c | r::kDpAuxTransCtrlNoSendAddr));
  CHECK(g.aux.i2c_write(0x50, ConstByteView(big, 124)).result == DpAuxResult::Ack);
  CHECK(g.sink.requests.back().trans_ctrl ==
        (r::kDpAuxTransCtrlGo | r::kDpAuxTransCtrlI2c | r::kDpAuxTransCtrlNoSendAddr | r::kDpAuxTransCtrlNoSendStop));
  CHECK(g.sink.requests.back().data.size() == 124);
}

static void test_decode() {
  Rig g;
  g.up();
  uint8_t out[4] = {};
  const struct {
    Mis what;
    bool native;
    DpAuxResult want;
  } cases[] = {
      {Mis::Nack, true, DpAuxResult::Nack},          {Mis::NackDefer, true, DpAuxResult::Nack},    {Mis::WrongAddr, true, DpAuxResult::Nack},
      {Mis::HwTimeout, true, DpAuxResult::Timeout},  {Mis::AuxError, true, DpAuxResult::Nack},     {Mis::I2cNack, false, DpAuxResult::Nack},
      {Mis::I2cDefer, false, DpAuxResult::Defer},    {Mis::I2cDeferDone, false, DpAuxResult::Nack}, {Mis::HwTimeout, false, DpAuxResult::Timeout},
  };
  g.sink.edid.assign(128, 1);
  for (const auto& c : cases) {
    g.sink.script.push_back({c.what, 0});
    const DpAuxReply rep = c.native ? g.aux.native_read(0, ByteView(out)) : g.aux.i2c_read(0x50, ByteView(out));
    CHECK(rep.result == c.want && rep.bytes == 0);
  }
  // A PHY AUX error clears the PHY interrupts once more.
  const uint32_t clears = g.sink.phy_clears;
  g.sink.script.push_back({Mis::AuxError, 0});
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Nack && g.sink.phy_clears == clears + 2 && g.sink.phy_cleared_sequence_ok);
  // A hardware-reported time-out is an answer: no failure counted.
  CHECK(g.aux.consecutive_failures() == 0 && g.calibration.calls == 0);
}

static void test_no_interrupt() {
  Rig g;
  g.up();
  uint8_t out[1] = {};
  const uint64_t t0 = g.time.now_us();
  g.sink.script.push_back({Mis::NoInterrupt, 0});
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Timeout);
  CHECK(g.time.now_us() - t0 >= DpAux::kWaitUs && g.aux.consecutive_failures() == 1);
  // Connected: the AUX block is reset afterwards.
  CHECK(g.sink.aux.writes_to(r::kRegDpAuxCtrl) == (std::vector<uint64_t>{0x3, 0x1}));
  for (int i = 0; i < 3; ++i) g.sink.script.push_back({Mis::NoInterrupt, 0});
  for (int i = 0; i < 3; ++i) CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Timeout);
  CHECK(g.calibration.calls == 0 && g.aux.consecutive_failures() == 4);
  g.sink.script.push_back({Mis::NoInterrupt, 0});
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Timeout && g.calibration.calls == 1);   // the fifth
  // I2C failures do not count; a success clears the count.
  g.sink.edid.assign(128, 1);
  g.sink.script.push_back({Mis::NoInterrupt, 0});
  CHECK(g.aux.i2c_read(0x50, ByteView(out)).result == DpAuxResult::Timeout && g.aux.consecutive_failures() == 5);
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Ack && g.aux.consecutive_failures() == 0);
  // Disconnected: no reset.
  g.sink.hpd_state = 0;
  g.sink.aux.clear_log();
  g.sink.script.push_back({Mis::NoInterrupt, 0});
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::Timeout && g.sink.aux.writes_to(r::kRegDpAuxCtrl).empty());
  // Gone while waiting.
  g.sink.hpd_state = 2;
  g.sink.script.push_back({Mis::NoInterrupt, 0});
  g.time.at(1000, [&] { g.sink.ahb.set_dead(true); });
  CHECK(g.aux.native_read(0, ByteView(out)).result == DpAuxResult::DeviceGone);
}

static void test_dpcd() {
  Rig g;
  g.up();
  for (uint32_t i = 0; i < 40; ++i) g.sink.dpcd[0x200 + i] = static_cast<uint8_t>(i * 3);
  uint8_t out[40] = {};
  CHECK(g.aux.dpcd_read(0x200, ByteView(out)));
  bool same = true;
  for (uint32_t i = 0; i < 40; ++i) same &= out[i] == static_cast<uint8_t>(i * 3);
  CHECK(same && g.sink.requests.size() == 3 && g.sink.requests[2].address == 0x220 && g.sink.requests[2].length == 8);
  // A short reply continues where it stopped; a time-out is retried.
  g.sink.requests.clear();
  g.sink.script.push_back({Mis::Short, 10});
  g.sink.script.push_back({Mis::HwTimeout, 0});
  CHECK(g.aux.dpcd_read(0x200, ByteView(out, 20)));
  CHECK(g.sink.requests.size() == 3 && g.sink.requests[1].address == 0x20a && g.sink.requests[2].address == 0x20a);
  CHECK(g.sink.requests[1].length == 10);
  // NACK ends it; so does the end of the address space.
  g.sink.script.push_back({Mis::Nack, 0});
  CHECK(!g.aux.dpcd_read(0x200, ByteView(out, 4)));
  CHECK(!g.aux.dpcd_read(0xffffe, ByteView(out, 4)) && g.aux.dpcd_read(0xffffc, ByteView(out, 4)));
  // Retries run out after 32.
  for (uint32_t i = 0; i < 32; ++i) g.sink.script.push_back({Mis::HwTimeout, 0});
  CHECK(!g.aux.dpcd_read(0x200, ByteView(out, 4)));
  g.sink.script.clear();
  // Write in pieces.
  uint8_t data[20];
  for (uint32_t i = 0; i < 20; ++i) data[i] = static_cast<uint8_t>(0xa0 + i);
  g.sink.requests.clear();
  CHECK(g.aux.dpcd_write(0x100, ConstByteView(data)));
  CHECK(g.sink.requests.size() == 2 && g.sink.dpcd[0x113] == 0xb3 && g.sink.requests[1].data.size() == 4);
  g.sink.script.push_back({Mis::WrongAddr, 0});
  CHECK(!g.aux.dpcd_write(0x100, ConstByteView(data)));
}

static std::vector<uint8_t> make_edid(uint32_t blocks) {
  std::vector<uint8_t> e(blocks * 128);
  for (uint32_t i = 0; i < e.size(); ++i) e[i] = static_cast<uint8_t>(i * 7 + i / 128);
  e[126] = static_cast<uint8_t>(blocks - 1);
  return e;
}

static void test_edid() {
  {
    Rig g;
    g.up();
    g.sink.edid = make_edid(3);
    uint8_t out[512] = {};
    uint32_t bytes = 0;
    CHECK(g.aux.read_edid(ByteView(out), &bytes) && bytes == 384);
    CHECK(ConstByteView(out, 384).equals(ConstByteView(g.sink.edid.data(), 384)));
    // Block 2 sends the segment pointer 1 before each step; blocks 0 and 1 never do.
    uint32_t segment_writes = 0, offsets = 0;
    for (const auto& q : g.sink.requests) {
      if (q.i2c && !q.read && q.address == 0x30) {
        ++segment_writes;
        CHECK(q.data == std::vector<uint8_t>{1});
      }
      offsets += q.i2c && !q.read && q.address == 0x50;
    }
    CHECK(segment_writes == 8 && offsets == 24);
  }
  {
    // Room for one block only.
    Rig g;
    g.up();
    g.sink.edid = make_edid(2);
    uint8_t out[200] = {};
    uint32_t bytes = 0;
    CHECK(g.aux.read_edid(ByteView(out), &bytes) && bytes == 128);
    // An I2C DEFER inside a step is retried.
    g.sink.script.push_back({Mis::I2cDefer, 0});
    uint8_t two[256] = {};
    CHECK(g.aux.read_edid(ByteView(two), &bytes) && bytes == 256 && ConstByteView(two).equals(ConstByteView(g.sink.edid.data(), 256)));
  }
  {
    // No EDID device (I2C NACK): false. A failure in block 1 keeps block 0.
    Rig g;
    g.up();
    uint8_t out[256] = {};
    uint32_t bytes = 7;
    CHECK(!g.aux.read_edid(ByteView(out), &bytes) && bytes == 0);
    g.sink.edid = make_edid(2);
    for (int i = 0; i < 16; ++i) g.sink.script.push_back({Mis::None, 0});   // block 0: 8 steps of offset write + read
    g.sink.script.push_back({Mis::I2cNack, 0});
    CHECK(g.aux.read_edid(ByteView(out), &bytes) && bytes == 128);
    CHECK(!g.aux.read_edid(ByteView(out, 100), &bytes) && !g.aux.read_edid(ByteView(out), nullptr));
  }
}

int main() {
  test_configs();
  test_regions();
  test_reset_and_hpd();
  test_interrupts();
  test_aux_init_and_write();
  test_aux_read_and_limits();
  test_decode();
  test_no_interrupt();
  test_dpcd();
  test_edid();
  if (g_failed) {
    printf("QcomDisplayDpAuxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDpAuxTest: all passed\n");
  return 0;
}
