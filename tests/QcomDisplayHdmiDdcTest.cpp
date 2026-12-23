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

// The HDMI hot-plug block and DDC engine (DisplayMdpDpu.md 7.8 steps 1 to 3, 13.3) against a register model with a small DDC bus
// model: HPD enable (resources per family, USEC_REFTIMER, the PHY reset with each polarity, HPD_INT_CTRL, HPD_CTRL twice), the
// interrupt acknowledge and re-arm for the opposite transition, disable; the DDC set-up, the pending-interrupt clear and its
// time-out, the FIFO and transaction writes of one to four transactions, the SW_DONE wait polled and delivered, NACKs, argument
// limits, the EDID read with the segment pointer and its extension count, and a failure after block 0.
#include <stdio.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiDdc.hpp"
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
namespace r = hdmi_reg::hdmi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

// The DDC side of the HDMI block, written from 13.3 and the index bookkeeping of the reference driver: the bytes written through
// DDC_DATA (address bytes and write data, in order) feed the transactions; GO lays the FIFO out as address byte, write data or read
// data per transaction (so the read data of transaction i starts one entry after its address byte) against an EDID-like device at
// 0x50 with a segment pointer at 0x30, then raises SW_DONE_INT (when SW_DONE_MASK is set) and NACKn for an absent address. A read
// after an index write with RW gives one dummy word first.
struct DdcBus {
  RegisterModel& regs;
  std::vector<uint8_t> edid;          // 128 * blocks bytes
  uint8_t fifo[256] = {};
  std::vector<uint8_t> stream;        // what the driver wrote since the last index write
  uint32_t index = 0;
  uint32_t int_ctrl = 0;
  bool respond = true;                // raise SW_DONE after GO
  bool stuck = false;                 // SW_DONE_INT that an acknowledge does not clear
  bool dummy = false;                 // the next DDC_DATA read is the pipeline's dummy
  uint32_t gos = 0;
  std::vector<uint32_t> nack_addresses;

  explicit DdcBus(RegisterModel& m) : regs(m) {
    regs.define(r::kDdcData).on_write([this](uint64_t v) {
      if (v & r::kDdcDataIndexWrite) index = (v & r::kDdcDataIndexMask) >> r::kDdcDataIndexShift;
      if (v & r::kDdcDataDataRw) {
        dummy = true;
      } else {
        if ((v & r::kDdcDataIndexWrite) && index == 0) stream.clear();
        stream.push_back(static_cast<uint8_t>((v & r::kDdcDataDataMask) >> r::kDdcDataDataShift));
        ++index;
      }
    }).on_read([this](uint64_t) -> uint64_t {
      if (dummy) {
        dummy = false;
        return 0x5a00;
      }
      const uint32_t i = index++ & 0xff;
      return (uint64_t{fifo[i]} << r::kDdcDataDataShift) | (uint64_t{i} << r::kDdcDataIndexShift);
    });
    regs.define(r::kDdcIntCtrl).on_write([this](uint64_t v) {
      if (v & r::kDdcIntCtrlSwDoneAck) int_ctrl &= ~r::kDdcIntCtrlSwDoneInt;
      int_ctrl = (int_ctrl & r::kDdcIntCtrlSwDoneInt) | (v & r::kDdcIntCtrlSwDoneMask);
    }).on_read([this](uint64_t) -> uint64_t { return int_ctrl | (stuck ? r::kDdcIntCtrlSwDoneInt : 0u); });
    regs.define(r::kDdcCtrl).on_write([this](uint64_t v) {
      if (v & r::kDdcCtrlGo) go((v & r::kDdcCtrlTransactionCntMask) >> r::kDdcCtrlTransactionCntShift);
    });
  }

  void go(uint32_t last) {
    ++gos;
    uint32_t status = 0, at = 0, in = 0, segment = 0, offset = 0;
    auto next = [&]() -> uint8_t { return in < stream.size() ? stream[in++] : 0; };
    for (uint32_t t = 0; t <= last; ++t) {
      const uint32_t tr = static_cast<uint32_t>(regs.peek(r::kI2cTransactionReg + 4 * t));
      const uint32_t count = (tr & r::kI2cTransactionRegCntMask) >> r::kI2cTransactionRegCntShift;
      const bool read = (tr & r::kI2cTransactionRegRw) != 0;
      const uint8_t address_byte = next();
      fifo[at++ & 0xff] = address_byte;
      const uint32_t address = address_byte >> 1;
      bool present = address == 0x50 || address == 0x30;
      for (uint32_t a : nack_addresses) present &= a != address;
      if (!present) {
        status |= r::kDdcSwStatusNack0 << t;
        break;
      }
      if (read) {
        for (uint32_t i = 0; i < count; ++i) {
          const uint64_t byte = uint64_t{segment} * 256 + offset + i;
          fifo[at++ & 0xff] = byte < edid.size() ? edid[byte] : 0xff;
        }
        offset += count;
      } else {
        for (uint32_t i = 0; i < count; ++i) {
          const uint8_t byte = next();
          if (i == 0 && address == 0x30) segment = byte;
          if (i == 0 && address == 0x50) offset = byte;
          fifo[at++ & 0xff] = byte;
        }
      }
    }
    regs.poke(r::kDdcSwStatus, status);
    if (respond && (int_ctrl & r::kDdcIntCtrlSwDoneMask)) int_ctrl |= r::kDdcIntCtrlSwDoneInt;
  }
};

static PlatformDevice make_hdmi(bool family_8960) {
  PlatformDevice d = FakePlatformBus::make("hdmi-tx@fd922100", family_8960 ? "qcom,hdmi-tx-8960" : "qcom,hdmi-tx-8974");
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "hpd-gdsc", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "hpd-5v", 4);
  if (family_8960) {
    for (const char* c : {"core", "master_iface", "slave_iface"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  } else {
    for (const char* c : {"mdp_core", "iface", "core", "alt_iface", "extp"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  }
  return d;
}

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  RegisterModel regs{"hdmi", 0x400, &log};
  PlatformDevice device;
  HdmiHpd hpd;
  explicit Rig(bool family_8960 = false)
      : device(make_hdmi(family_8960)), hpd(regs, time, resources, device, family_8960 ? HdmiFamily::Msm8960 : HdmiFamily::Msm8x74) {}
};

static void test_hpd_enable() {
  Rig t;
  t.regs.poke(r::kHpdCtrl, 0x10000123);   // firmware left it enabled with another timeout
  CHECK(t.hpd.enable() == HdmiError::None && t.hpd.enabled());
  CHECK(t.resources.supply_count(t.device, "hpd-gdsc") == 1 && t.resources.supply_count(t.device, "hpd-5v") == 1);
  for (const char* c : {"iface", "core", "mdp_core", "alt_iface"}) CHECK(t.resources.enable_count(t.device, c) == 1);
  CHECK(t.resources.enable_count(t.device, "extp") == 0);   // the TMDS clock is not an HPD clock
  CHECK(t.regs.writes_to(r::kUsecReftimer) == std::vector<uint64_t>({0x0001001b}));
  // Active-high resets (no *_LOW bits): set both, 100 ms, clear both.
  CHECK(t.regs.writes_to(r::kPhyCtrl) == std::vector<uint64_t>({0x4, 0x5, 0x1, 0x0}));
  CHECK(t.log.in_order({"hdmi w 0x2d4 0x5", "delay 100000", "hdmi w 0x2d4 0x1"}));
  CHECK(t.regs.writes_to(r::kHpdIntCtrl) == std::vector<uint64_t>({0x6}));
  CHECK(t.regs.writes_to(r::kHpdCtrl) == std::vector<uint64_t>({0x1fff, 0x10001fff}));
  CHECK(!t.hpd.connected());
  t.regs.poke(r::kHpdIntStatus, 0x2);
  CHECK(t.hpd.connected());
  t.hpd.disable();
  CHECK(!t.hpd.enabled() && t.resources.all_off() && t.resources.unbalanced == 0 && t.regs.writes_to(r::kHpdCtrl).back() == 0);

  // Active-low resets (both *_LOW bits): clear both, then set both. The 8960 clock set.
  Rig low(true);
  low.regs.poke(r::kPhyCtrl, r::kPhyCtrlSwResetLow | r::kPhyCtrlSwResetPllLow | r::kPhyCtrlSwReset | r::kPhyCtrlSwResetPll);
  CHECK(low.hpd.enable() == HdmiError::None);
  CHECK(low.regs.writes_to(r::kPhyCtrl) == std::vector<uint64_t>({0xb, 0xa, 0xe, 0xf}));
  for (const char* c : {"core", "master_iface", "slave_iface"}) CHECK(low.resources.enable_count(low.device, c) == 1);
  CHECK(low.regs.violations().empty() && t.regs.violations().empty());

  // A clock that fails: nothing is left on, no register written.
  Rig bad;
  bad.resources.fail("clock_enable", "mdp_core", FakeResourceControl::Status::Failed);
  CHECK(bad.hpd.enable() == HdmiError::Resource && !bad.hpd.enabled() && bad.resources.all_off() && bad.regs.write_count() == 0);
  // A fixed supply answers Unsupported: it is skipped, and not turned off later.
  Rig fixed;
  fixed.resources.fail("supply_enable", "hpd-5v", FakeResourceControl::Status::Unsupported);
  CHECK(fixed.hpd.enable() == HdmiError::None);
  fixed.hpd.disable();
  CHECK(fixed.resources.unbalanced == 0 && fixed.resources.all_off());
}

static void test_hpd_interrupt() {
  Rig t;
  CHECK(t.hpd.enable() == HdmiError::None);
  t.regs.clear_log();
  CHECK(!t.hpd.handle_interrupt());   // nothing pending
  // Plug in: INT and CABLE_DETECTED. Acknowledge, then arm for the disconnect (INT_EN only).
  t.regs.poke(r::kHpdIntStatus, 0x3);
  CHECK(t.hpd.handle_interrupt());
  CHECK(t.regs.writes_to(r::kHpdIntCtrl) == std::vector<uint64_t>({0x6 | 0x1, 0x4}));
  CHECK(t.hpd.take_events() == HdmiHpd::kEventConnect && t.hpd.take_events() == 0 && t.hpd.interrupt_count() == 1);
  // Unplug: INT without CABLE_DETECTED; arm for the next connect.
  t.regs.poke(r::kHpdIntStatus, 0x1);
  CHECK(t.hpd.handle_interrupt());
  CHECK(t.regs.writes_to(r::kHpdIntCtrl).back() == 0x6 && t.hpd.take_events() == HdmiHpd::kEventDisconnect);
  // Disabled interrupt: ignored even when INT is set.
  t.regs.poke(r::kHpdIntCtrl, 0);
  CHECK(!t.hpd.handle_interrupt());
}

static void test_ddc_init_and_write() {
  RegisterModel regs{"hdmi", 0x400};
  DdcBus bus(regs);
  FakeDriverTime time;
  HdmiDdc ddc(regs, time, false);
  uint8_t data[2] = {0x10, 0x20};
  const DdcMessage message{0x50, false, ArrayView<uint8_t>(data)};
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(&message, 1)).error == HdmiError::None);
  CHECK(regs.writes_to(r::kDdcCtrl) == std::vector<uint64_t>({0x8, 0x2, 0x0, 0x1}));   // reset, soft reset pulse, GO with count 0
  CHECK(regs.writes_to(r::kDdcSpeed) == std::vector<uint64_t>({(10u << 16) | 2u}) && regs.writes_to(r::kDdcSetup) == std::vector<uint64_t>({0xff000000}));
  CHECK(regs.writes_to(r::kDdcRef) == std::vector<uint64_t>({0x1001b}));
  CHECK(regs.writes_to(r::kDdcData) == std::vector<uint64_t>({0x80000000 | (0xa0 << 8), 0x10 << 8, 0x20 << 8}));
  CHECK(regs.writes_to(r::kI2cTransactionReg) == std::vector<uint64_t>({(2u << 16) | 0x1000 | 0x2000}));
  CHECK(regs.writes_to(r::kDdcIntCtrl) == std::vector<uint64_t>({0x6, 0x2}));   // clear with the mask set, then the SW_DONE acknowledge
  CHECK(bus.stream == std::vector<uint8_t>({0xa0, 0x10, 0x20}) && bus.fifo[0] == 0xa0 && bus.fifo[2] == 0x20);
  CHECK(regs.violations().empty());
}

static void test_ddc_reads_and_errors() {
  RegisterModel regs{"hdmi", 0x400};
  DdcBus bus(regs);
  FakeDriverTime time;
  HdmiDdc ddc(regs, time, false);
  for (uint32_t i = 0; i < 384; ++i) bus.edid.push_back(static_cast<uint8_t>(i * 7 + 1));
  // Offset write then a 16-byte read: the read data starts after the read's address byte (index 3).
  uint8_t offset = 0x20, out[16] = {};
  const DdcMessage two[2] = {{0x50, false, ArrayView<uint8_t>(&offset, 1)}, {0x50, true, ArrayView<uint8_t>(out)}};
  regs.clear_log();
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(two)).error == HdmiError::None);
  for (uint32_t i = 0; i < 16; ++i) CHECK(out[i] == bus.edid[0x20 + i]);
  CHECK(regs.writes_to(r::kI2cTransactionReg) == std::vector<uint64_t>({(1u << 16) | 0x1000}));
  CHECK(regs.writes_to(r::kI2cTransactionReg + 4) == std::vector<uint64_t>({(16u << 16) | 0x1 | 0x2000}));
  CHECK(regs.writes_to(r::kDdcCtrl).back() == ((1u << 20) | 1u));
  CHECK(regs.writes_to(r::kDdcData).back() == (0x80000000u | (3u << 16) | 1u));

  // NACK of the second transaction: Nack with its number, the buffer untouched.
  bus.nack_addresses = {0x50};
  uint8_t seg = 1;
  const DdcMessage nacked[2] = {{0x30, false, ArrayView<uint8_t>(&seg, 1)}, {0x50, true, ArrayView<uint8_t>(out)}};
  out[0] = 0xee;
  const DdcResult n = ddc.transfer(ArrayView<const DdcMessage>(nacked));
  CHECK(n.error == HdmiError::Nack && n.nacked == 1 && out[0] == 0xee);
  bus.nack_addresses.clear();

  // SW_DONE never comes: 250 ms, Timeout.
  bus.respond = false;
  const uint64_t start = time.now_us();
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(two)).error == HdmiError::Timeout && time.now_us() - start >= HdmiDdc::kDoneTimeoutUs);
  bus.respond = true;

  // A pending SW_DONE that cannot be cleared.
  bus.stuck = true;
  const uint64_t gos = bus.gos;
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(two)).error == HdmiError::Timeout && bus.gos == gos);
  bus.stuck = false;

  // Arguments.
  CHECK(ddc.transfer(ArrayView<const DdcMessage>()).error == HdmiError::BadArgument);
  const DdcMessage five[5] = {two[0], two[0], two[0], two[0], two[0]};
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(five)).error == HdmiError::BadArgument);
  const DdcMessage empty{0x50, true, ArrayView<uint8_t>()};
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(&empty, 1)).error == HdmiError::BadArgument);
  std::vector<uint8_t> big(200);
  const DdcMessage too_much[2] = {{0x50, true, ArrayView<uint8_t>(big.data(), 128)}, {0x50, true, ArrayView<uint8_t>(big.data(), 127)}};
  CHECK(ddc.transfer(ArrayView<const DdcMessage>(too_much)).error == HdmiError::BadArgument);   // 1 + 128 + 1 + 127 = 257 FIFO entries
  const DdcMessage just_fits[2] = {{0x50, true, ArrayView<uint8_t>(big.data(), 128)}, {0x50, true, ArrayView<uint8_t>(big.data(), 126)}};
  const DdcResult fits = ddc.transfer(ArrayView<const DdcMessage>(just_fits));
  CHECK(fits.error == HdmiError::None);
  for (uint32_t i = 0; i < 126; ++i) CHECK(big[i] == bus.edid[128 + i]);   // the second read continues where the first stopped
}

static void test_edid_and_delivered() {
  RegisterModel regs{"hdmi", 0x400};
  DdcBus bus(regs);
  FakeDriverTime time;
  for (uint32_t b = 0; b < 3; ++b)
    for (uint32_t i = 0; i < 128; ++i) bus.edid.push_back(static_cast<uint8_t>(b * 0x40 + i));
  bus.edid[126] = 2;   // two extensions
  // Delivered: the interrupt routine acknowledges SW_DONE; the wait sees the flag.
  HdmiDdc ddc(regs, time, true);
  std::vector<uint8_t> out(4 * 128, 0);
  uint32_t blocks = 0;
  // The interrupt routine, run every 0.5 ms of fake time.
  bool stop = false;
  std::function<void()> tick = [&] {
    (void)ddc.handle_interrupt();
    if (!stop) time.at(500, tick);
  };
  time.at(500, tick);
  CHECK(ddc.read_edid(ArrayView<uint8_t>(out.data(), out.size()), &blocks).error == HdmiError::None && blocks == 3);
  for (uint32_t i = 0; i < 3 * 128; ++i) CHECK(out[i] == bus.edid[i]);
  CHECK(out[3 * 128] == 0);   // the fourth block is not read
  CHECK(bus.gos == 3);
  stop = true;
  time.advance(1000);

  // Polled, the output holds only block 0 and one extension.
  HdmiDdc polled(regs, time, false);
  std::vector<uint8_t> small(2 * 128 + 5, 0);
  CHECK(polled.read_edid(ArrayView<uint8_t>(small.data(), small.size()), &blocks).error == HdmiError::None && blocks == 2);
  // A failure after block 0 keeps block 0.
  bus.nack_addresses = {0x30};
  CHECK(polled.read_edid(ArrayView<uint8_t>(out.data(), out.size()), &blocks).error == HdmiError::Nack && blocks == 2);
  CHECK(polled.read_edid_block(256, ArrayView<uint8_t>(out.data(), 128)).error == HdmiError::BadArgument);
  CHECK(polled.read_edid_block(0, ArrayView<uint8_t>(out.data(), 127)).error == HdmiError::BadArgument);
  CHECK(polled.read_edid(ArrayView<uint8_t>(out.data(), 100), &blocks).error == HdmiError::BadArgument && blocks == 0);
  CHECK(regs.violations().empty());
}

int main() {
  test_hpd_enable();
  test_hpd_interrupt();
  test_ddc_init_and_write();
  test_ddc_reads_and_errors();
  test_edid_and_delivered();
  if (g_failed) {
    printf("QcomDisplayHdmiDdcTest: %d failures\n", g_failed);
    return 1;
  }
  printf("QcomDisplayHdmiDdcTest: passed\n");
  return 0;
}
