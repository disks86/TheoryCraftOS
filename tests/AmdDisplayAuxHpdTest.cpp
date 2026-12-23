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

// The AUX channel (DisplayCore.md 12.14) against a fake sink on a register model: init per generation, the timeout encoding,
// arbitration, the transaction byte layout, native DPCD reads and writes through IDpcdAux, I2C over AUX through II2cBus (MOT, the stop,
// partial writes with write-status polls), and every retry rule (defers and their 50 ms budget, I2C defers, invalid replies, timeouts,
// a gone sink, a missing SW_DONE). Hot plug (12.15): enable with the connector's debounce, sense, interrupt ack and re-arm.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdDisplayAux.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAux.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using F = FakeAmdDisplayAux::Force;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayAux aux;
  AmdDisplayHpd hpd;
  FakeAmdDisplayAux sink;
  AmdDisplayAuxChannel channel;
  explicit Rig(AmdDisplayIdentity id, uint32_t engine = 1)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), aux(map, time, id.version), hpd(map),
        sink(mmio, map, engine), channel(aux, engine) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
};

void test_timeout_fields() {
  uint32_t len = 0, mul = 0;
  CHECK(amd_display_aux_timeout_fields(552, &len, &mul) && len == 69 && mul == 0);
  CHECK(amd_display_aux_timeout_fields(1016, &len, &mul) && len == 127 && mul == 0);
  CHECK(amd_display_aux_timeout_fields(1017, &len, &mul) && len == 63 && mul == 1);
  CHECK(amd_display_aux_timeout_fields(3200, &len, &mul) && len == 100 && mul == 2);
  CHECK(amd_display_aux_timeout_fields(8128, &len, &mul) && len == 127 && mul == 3);
  CHECK(!amd_display_aux_timeout_fields(8192, &len, &mul));
  CHECK(!amd_display_aux_timeout_fields(0, &len, &mul));
  CHECK(!amd_display_aux_timeout_fields(5, &len, &mul));
}

void test_init() {
  {
    Rig rig(navi10());
    CHECK(rig.aux.init(1, 1, 2) == S::Ok);
    const std::vector<uint64_t> rx0 = rig.mmio.writes_to(rig.at(R::AuxDphyRxControl0, 1));
    CHECK(!rx0.empty() && rx0.front() == 0x103D1110);
    CHECK(rig.mmio.writes_to(rig.at(R::AuxDphyTxControl, 1)) == std::vector<uint64_t>({0x00021C7A}));
    CHECK(rig.get(Fd::AuxDphyRxControl0_AuxRxReceiveWindow, 1) == 0);
    CHECK(rig.get(Fd::TmdsCtlBits_TmdsCtl0, 2) == 1);
    CHECK(rig.get(Fd::AuxControl_AuxHpdSel, 1) == 1 && rig.get(Fd::AuxControl_AuxLsReadEn, 1) == 0);
    const AmdDisplayAuxGolden golden{0x11, 0x22, 0x33};
    CHECK(rig.aux.init(1, 1, 2, &golden) == S::Ok);
    CHECK(rig.mmio.writes_to(rig.at(R::AuxDphyRxControl1, 1)).back() == 0x33);
    CHECK(rig.aux.set_timeout(1, kAuxLttprTimeoutUs) == S::Ok);
    CHECK(rig.get(Fd::AuxDphyRxControl1_AuxRxTimeoutLen, 1) == 100 && rig.get(Fd::AuxDphyRxControl1_AuxRxTimeoutLenMul, 1) == 2);
    CHECK(rig.aux.set_timeout(1, 9000) == S::BadArgument);
  }
  {
    // DCN 3.1.4: the DMUB programs the PHY; the golden table is DCN 2.0's.
    Rig rig(ip(3, 1, 4));
    CHECK(rig.aux.init(1, 1, 1) == S::Ok);
    CHECK(rig.mmio.writes_to(rig.at(R::AuxDphyTxControl, 1)).empty());
    const AmdDisplayAuxGolden golden{0x11, 0x22, 0x33};
    CHECK(rig.aux.init(1, 1, 1, &golden) == S::BadArgument);
  }
}

void test_arbitration() {
  Rig rig(navi10());
  CHECK(rig.aux.acquire(1) == S::Ok);
  CHECK(rig.get(Fd::AuxControl_AuxEn, 1) == 1 && rig.get(Fd::AuxControl_AuxReset, 1) == 0);
  CHECK(rig.aux.release(1) == S::Ok && rig.get(Fd::AuxArbControl_AuxSwUseAuxRegReq, 1) == 0 && rig.get(Fd::AuxArbControl_AuxSwDoneUsingAuxReg, 1) == 1);
  rig.sink.dmcu_owns = true;
  CHECK(rig.aux.acquire(1) == S::Timeout);
  CHECK(rig.get(Fd::AuxArbControl_AuxSwUseAuxRegReq, 1) == 0);   // request withdrawn
  uint8_t byte[1];
  CHECK(!rig.channel.dpcd_read(0, ByteView(byte, 1)));
}

void test_native() {
  Rig rig(navi10());
  for (uint32_t i = 0; i < 0x40; ++i) rig.sink.dpcd_[i] = uint8_t(0xA0 + i);
  rig.sink.dpcd_[0xF0000] = 0x14;
  uint8_t caps[20] = {};
  CHECK(rig.channel.dpcd_read(0, ByteView(caps, 20)));
  CHECK(caps[0] == 0xA0 && caps[19] == 0xA0 + 19);
  CHECK(rig.sink.seen.size() == 2 && rig.sink.seen[0].command == 0x9 && rig.sink.seen[0].length == 16 && rig.sink.seen[1].address == 16);
  CHECK(rig.sink.seen[1].length == 4 && rig.sink.protocol_errors == 0);
  uint8_t lttpr[1] = {};
  CHECK(rig.channel.dpcd_read(0xF0000, ByteView(lttpr, 1)) && lttpr[0] == 0x14);   // address bits 19:16 in the first byte
  // A short ACK: carry on from where it stopped.
  rig.sink.seen.clear();
  rig.sink.forced.push_back({F::Short, 5});
  CHECK(rig.channel.dpcd_read(0, ByteView(caps, 16)) && caps[15] == 0xA0 + 15);
  CHECK(rig.sink.seen.size() == 2 && rig.sink.seen[1].address == 5 && rig.sink.seen[1].length == 11);
  // Write then read back.
  const uint8_t training[4] = {0x01, 0x02, 0x03, 0x04};
  CHECK(rig.channel.dpcd_write(0x103, ConstByteView(training, 4)));
  CHECK(rig.sink.dpcd_[0x103] == 1 && rig.sink.dpcd_[0x106] == 4 && rig.sink.seen.back().command == 0x8 && rig.sink.seen.back().data.size() == 4);
  CHECK(rig.sink.protocol_errors == 0);
  CHECK(rig.aux.native_read(1, 0xFFFFF, ByteView(caps, 2)) == S::BadArgument);
}

void test_retries() {
  uint8_t b[2] = {};
  {
    Rig rig(navi10());
    for (int i = 0; i < 3; ++i) rig.sink.forced.push_back({F::Defer});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Ok && rig.sink.seen.size() == 4);
  }
  {
    // Defers forever: at least seven, and until 50 ms of defers.
    Rig rig(navi10());
    for (int i = 0; i < 1000; ++i) rig.sink.forced.push_back({F::Defer});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Timeout);
    CHECK(rig.sink.seen.size() >= 7 && rig.time.total_delay_us() >= 50'000 && rig.time.total_delay_us() < 60'000);
  }
  {
    Rig rig(navi10());
    rig.sink.forced.push_back({F::Nack});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Failed && rig.sink.seen.size() == 1);
  }
  {
    // Timeouts: three retries.
    Rig rig(navi10());
    for (int i = 0; i < 3; ++i) rig.sink.forced.push_back({F::Timeout});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Ok);
    for (int i = 0; i < 4; ++i) rig.sink.forced.push_back({F::Timeout});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Timeout);
  }
  {
    // Invalid replies: two retries with 400 us waits.
    Rig rig(navi10());
    for (int i = 0; i < 2; ++i) rig.sink.forced.push_back({F::Invalid});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Ok && rig.time.total_delay_us() >= 800);
    for (int i = 0; i < 3; ++i) rig.sink.forced.push_back({F::Invalid});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Failed);
  }
  {
    // The sink went away: no retry.
    Rig rig(navi10());
    rig.sink.forced.push_back({F::Disconnect});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Failed && rig.sink.seen.size() == 1);
  }
  {
    // SW_DONE never comes: 6 x the RX timeout per attempt, then the timeout retries.
    Rig rig(navi10());
    CHECK(rig.aux.set_timeout(1, 552) == S::Ok);
    for (int i = 0; i < 4; ++i) rig.sink.forced.push_back({F::Silent});
    CHECK(rig.aux.native_read(1, 0, ByteView(b, 2)) == S::Timeout);
    CHECK(rig.time.total_delay_us() >= 4 * 6 * 552 && rig.time.total_delay_us() < 4 * 6 * 552 + 200);
  }
}

void test_i2c() {
  Rig rig(navi10());
  for (uint32_t i = 0; i < 256; ++i) rig.sink.edid_[i] = uint8_t(i ^ 0x5A);
  // An EDID block read: the offset write, a repeated start, 128 bytes.
  uint8_t offset[1] = {0};
  uint8_t block[128] = {};
  II2cBus::Message messages[2] = {{0x50, false, ByteView(offset, 1)}, {0x50, true, ByteView(block, 128)}};
  CHECK(rig.channel.transfer(ArrayView<II2cBus::Message>(messages, 2)));
  CHECK(block[0] == 0x5A && block[127] == uint8_t(127 ^ 0x5A));
  const auto& seen = rig.sink.seen;
  CHECK(seen.size() == 1 + 8 + 1);
  CHECK(seen[0].command == (0x0 | 0x4) && seen[0].address == 0x50 && seen[0].data.size() == 1);
  CHECK(seen[1].command == (0x1 | 0x4) && seen[1].length == 16);
  CHECK(seen.back().command == 0x1 && seen.back().length == 0);   // the stop: no MOT, address only
  CHECK(rig.sink.protocol_errors == 0);
  // Segment pointer: block 2 (offset 0 of segment 1) wraps the 256-byte fake.
  rig.sink.seen.clear();
  uint8_t segment[1] = {1};
  II2cBus::Message segmented[3] = {{0x30, false, ByteView(segment, 1)}, {0x50, false, ByteView(offset, 1)}, {0x50, true, ByteView(block, 16)}};
  CHECK(rig.channel.transfer(ArrayView<II2cBus::Message>(segmented, 3)) && block[0] == 0x5A);
  // Nobody at the address: I2C NACK, and the stop is still sent.
  rig.sink.seen.clear();
  II2cBus::Message absent[1] = {{0x37, true, ByteView(block, 1)}};
  CHECK(!rig.channel.transfer(ArrayView<II2cBus::Message>(absent, 1)));
  CHECK(rig.sink.seen.size() == 2 && (rig.sink.seen.back().command & 0x4) == 0);
  // I2C defers: seven retries.
  rig.sink.seen.clear();
  for (int i = 0; i < 7; ++i) rig.sink.forced.push_back({F::I2cDefer});
  CHECK(rig.channel.transfer(ArrayView<II2cBus::Message>(messages, 2)));
  for (int i = 0; i < 8; ++i) rig.sink.forced.push_back({F::I2cDefer});
  CHECK(!rig.channel.transfer(ArrayView<II2cBus::Message>(messages, 2)));
  // A partial write: the ACK takes 1 of 3 bytes, then write-status requests 300 us apart until all are taken.
  rig.sink.seen.clear();
  const uint64_t before = rig.time.now_us();
  uint8_t write[3] = {0x10, 0xEE, 0xDD};
  II2cBus::Message partial[1] = {{0x50, false, ByteView(write, 3)}};
  rig.sink.forced.push_back({F::I2cPartial, 1});
  CHECK(rig.channel.transfer(ArrayView<II2cBus::Message>(partial, 1)));
  CHECK(rig.sink.seen.size() == 3 && rig.sink.seen[1].command == (0x2 | 0x4) && rig.time.now_us() - before >= 300);
  CHECK(rig.sink.edid_[0x10] == 0xEE && rig.sink.edid_[0x11] == 0xDD);
  II2cBus::Message bad[1] = {{0x80, false, ByteView(write, 1)}};
  CHECK(rig.aux.i2c_transfer(1, ArrayView<II2cBus::Message>(bad, 1)) == S::BadArgument);
}

void test_hpd() {
  Rig rig(navi10());
  CHECK(rig.hpd.enable(2, AmdDisplayHpdConnector::Hdmi) == S::Ok);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 2) == 1 && rig.get(Fd::DcHpdToggleFiltCntl_DcHpdConnectIntDelay, 2) == 50);
  CHECK(rig.get(Fd::DcHpdToggleFiltCntl_DcHpdDisconnectIntDelay, 2) == 10);
  CHECK(rig.hpd.enable(3, AmdDisplayHpdConnector::DisplayPortMst) == S::Ok && rig.get(Fd::DcHpdToggleFiltCntl_DcHpdConnectIntDelay, 3) == 8);
  rig.mmio.clear_log();
  CHECK(rig.hpd.enable(0, AmdDisplayHpdConnector::Edp) == S::Ok);
  CHECK(rig.mmio.writes_to(rig.at(R::DcHpdToggleFiltCntl, 0)).empty());
  CHECK(rig.hpd.enable(9, AmdDisplayHpdConnector::Hdmi) == S::MissingRegister);
  // Arm with the opposite polarity; after an interrupt acknowledge and flip.
  bool connected = true;
  CHECK(rig.hpd.set_interrupt(2, true) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 2) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 2) == 1);
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 2);
  rig.mmio.clear_log();
  CHECK(rig.hpd.handle_interrupt(2, &connected) == S::Ok && connected);
  const std::vector<uint64_t> w = rig.mmio.writes_to(rig.at(R::DcHpdIntControl, 2));
  const uint32_t ack = rig.map.field(Fd::DcHpdIntControl_DcHpdIntAck).mask();
  CHECK(w.size() == 2 && (w[0] & ack) != 0 && (w[1] & ack) == 0);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 2) == 0);
  bool sense = true;
  CHECK(rig.hpd.raw_sense(2, &sense) == S::Ok && !sense);
  CHECK(rig.hpd.set_rx_interrupt(2, true) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 2) == 1);
  CHECK(rig.hpd.acknowledge_rx_interrupt(2) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdRxIntAck, 2) == 1);
  CHECK(amd_display_hpd_filter(AmdDisplayHpdConnector::Lvds).program == false);
}

// DCE: the companions list DP_AUX{n}_* without fields next to the instance-0 spelling AUX_* that has them; the generator gives every
// instance those fields, so the same AUX engine runs (receive window 1, no PHY defaults, no TMDS_CTL0).
void test_dce_aux() {
  const AmdDisplayIdentity parts[] = {amd_display_identify_by_family(uint16_t(AmdGpuFamily::Ci), 0x14, 0), amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 80, 0),
                                      amd_display_identify_by_family(uint16_t(AmdGpuFamily::Si), 0x01, 0)};
  for (const AmdDisplayIdentity& id : parts) {
    Rig rig(id, 3);
    CHECK(rig.at(R::AuxSwData, 3) != rig.at(R::AuxSwData, 0));
    CHECK(rig.aux.init(3, 3, 3) == S::Ok);
    CHECK(rig.get(Fd::AuxDphyRxControl0_AuxRxReceiveWindow, 3) == 1 && rig.get(Fd::AuxControl_AuxHpdSel, 3) == 3);
    CHECK(rig.mmio.writes_to(rig.at(R::AuxDphyTxControl, 3)).empty());
    for (uint32_t i = 0; i < 16; ++i) rig.sink.dpcd_[i] = uint8_t(0x30 + i);
    uint8_t caps[16] = {};
    CHECK(rig.channel.dpcd_read(0, ByteView(caps, 16)) && caps[0] == 0x30 && caps[15] == 0x3F);
    CHECK(rig.sink.protocol_errors == 0);
    CHECK(rig.mmio.writes_to(rig.at(R::AuxSwControl, 0)).empty());   // only engine 3 was touched
    // The DIG registers are spelled DIG{n}_* on DCE as on DCN.
    for (const R reg : {R::DigFeCntl, R::DigBeCntl, R::DigBeEnCntl, R::DigFifoStatus}) CHECK(rig.at(reg, 5) != ~uint64_t{0} && rig.at(reg, 5) != rig.at(reg, 0));
  }
}

// DCE 6 and 8 spell the HPD registers DC_HPD1..6_INT_CONTROL/STATUS (one-based, fields with the number): pin k is instance k - 1. Their
// companions list no DC_HPD_CONTROL or TOGGLE_FILT_CNTL, so enabling the pin is refused.
void test_dce_hpd() {
  const AmdDisplayIdentity parts[] = {amd_display_identify_by_family(uint16_t(AmdGpuFamily::Ci), 0x14, 0), amd_display_identify_by_family(uint16_t(AmdGpuFamily::Si), 0x01, 0)};
  for (const AmdDisplayIdentity& id : parts) {
    Rig rig(id);
    CHECK(rig.at(R::DcHpdIntControl, 0) == 0x1808 * 4 && rig.at(R::DcHpdIntControl, 5) == (0x1808 + 15) * 4);
    CHECK(rig.at(R::DcHpdIntStatus, 2) == (0x1807 + 6) * 4);
    rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 4);
    CHECK(rig.hpd.set_interrupt(4, true) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 4) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 4) == 0);
    CHECK((rig.mmio.peek(rig.at(R::DcHpdIntControl, 4)) & 0x10100) == 0x10000);   // EN [16], polarity [8]
    bool connected = false;
    CHECK(rig.hpd.handle_interrupt(4, &connected) == S::Ok && connected);
    CHECK(rig.hpd.set_rx_interrupt(4, true) == S::Ok && (rig.mmio.peek(rig.at(R::DcHpdIntControl, 4)) & (1u << 24)) != 0);
    CHECK(rig.hpd.enable(4, AmdDisplayHpdConnector::Hdmi) == S::MissingRegister);
    CHECK(rig.hpd.set_interrupt(6, true) == S::MissingRegister);
  }
}

}  // namespace

int main() {
  test_timeout_fields();
  test_init();
  test_arbitration();
  test_native();
  test_retries();
  test_i2c();
  test_hpd();
  test_dce_aux();
  test_dce_hpd();
  if (g_failed != 0) {
    printf("AmdDisplayAuxHpdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayAuxHpdTest: all passed\n");
  return 0;
}
