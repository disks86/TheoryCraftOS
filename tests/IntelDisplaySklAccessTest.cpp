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

// The access patterns of document section 6 beyond the pcode mailbox: the C10/C20/LT message bus (6.3, 12.6.6) against
// FakeIntelDisplaySklCx0Phy, the Dekel index window (6.4) and the DMC wakelock (6.5) against register models. Exact write orders,
// every timeout and error response, retries, the per-version bus reset workaround, a device that reads all-ones.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWakelock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCx0Phy;
using drivertest::RegisterModel;
using Bus = IntelDisplaySklMsgBus;
using Failure = FakeIntelDisplaySklCx0Phy::Failure;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint8_t kA = 0, kB = 1, kTc1 = 3, kTc2 = 4, kTc4 = 6;

// ---------------------------------------------------------------- message bus

void test_offsets() {
  CHECK(Bus::control_offset(14, kA, 0) == 0x64040);
  CHECK(Bus::control_offset(14, kB, 1) == 0x64144);
  CHECK(Bus::control_offset(14, kTc1, 0) == 0x16F240);
  CHECK(Bus::control_offset(14, kTc4, 1) == 0x16F844);
  CHECK(Bus::control_offset(20, kA, 0) == 0x16FA40);
  CHECK(Bus::control_offset(20, kB, 1) == 0x16FC44);
  CHECK(Bus::status_offset(14, kA, 0) == 0x64048);
  CHECK(Bus::timer_offset(14, kA, 1) == 0x640DC);
  CHECK(Bus::timer_offset(14, kTc2, 0) == 0x16F458);
  CHECK(Bus::timer_offset(30, kA, 0) == 0x16FA58);
  CHECK(Bus::p2p_status_offset(35, kA, 0) == 0x16FAA0);
  CHECK(Bus::p2p_status_offset(30, kA, 0) == 0xFFFFFFFFu);
  CHECK(Bus::control_offset(14, 2, 0) == 0xFFFFFFFFu);
  CHECK(Bus::control_offset(14, 7, 0) == 0xFFFFFFFFu);
  CHECK(Bus::control_offset(14, kA, 2) == 0xFFFFFFFFu);
  // The generated companion tables agree where they list the port (0, 1 and TC1-TC3).
  for (uint8_t version : {uint8_t(14), uint8_t(20), uint8_t(30)}) {
    for (uint8_t port : {kA, kB, kTc1, kTc2, uint8_t(5)}) {
      for (uint8_t lane = 0; lane < 2; ++lane) {
        CHECK(Bus::control_offset(version, port, lane) == phy::XelpdpPortM2pMsgbusCtl(version, port, lane));
        CHECK(Bus::status_offset(version, port, lane) == phy::XelpdpPortP2mMsgbusStatus(version, port, lane));
        CHECK(Bus::timer_offset(version, port, lane) == phy::XelpdpPortMsgbusTimer(version, port, lane));
      }
    }
  }
  CHECK(Bus::p2p_status_offset(35, kTc1, 1) == phy::Xe3plpdPortP2mMsgbusStatusP2p(kTc1, 1));
  CHECK(Bus::display_lane_mask(true, true) == kCx0Lane0);
  CHECK(Bus::display_lane_mask(true, false) == kCx0BothLanes);
  CHECK(Bus::display_lane_mask(false, true) == kCx0BothLanes);
}

void test_timers() {
  RegisterModel r("bus", 0x200000);
  FakeDriverTime time;
  Bus bus(r, time, 14);
  r.poke(Bus::timer_offset(14, kA, 0), 0x80123456);
  CHECK(bus.init_timers(kA, kCx0BothLanes) == MsgBusStatus::Ok);
  CHECK(r.peek(Bus::timer_offset(14, kA, 0)) == 0x8000A000u);
  CHECK(r.peek(Bus::timer_offset(14, kA, 1)) == 0xA000u);
  CHECK(bus.init_timers(kA, 0) == MsgBusStatus::InvalidPort);
  CHECK(bus.init_timers(kA, 4) == MsgBusStatus::InvalidPort);
  CHECK(bus.init_timers(2, kCx0Lane0) == MsgBusStatus::InvalidPort);
  Bus old(r, time, 13);
  CHECK(old.init_timers(kA, kCx0Lane0) == MsgBusStatus::InvalidPort);
}

void test_read_sequence(uint8_t version) {
  RegisterModel r("bus", 0x200000);
  FakeDriverTime time;
  FakeIntelDisplaySklCx0Phy phy(r, version);
  Bus bus(r, time, version);
  phy.reg(kTc1, 0, 0xC70) = 0x5A;
  const uint32_t control = Bus::control_offset(version, kTc1, 0), status = control + 8;
  uint8_t value = 0;
  CHECK(bus.read(kTc1, kCx0Lane0, 0xC70, &value) == MsgBusStatus::Ok);
  CHECK(value == 0x5A);
  const uint32_t command = Bus::kPending | (Bus::kCommandRead << 27) | 0xC70;
  if (version < 30) {
    // Steps 2, 3, 5, then the bus reset of step 6 (reset, then the flags cleared again).
    CHECK(r.wrote_exactly({{status, Bus::kResponseReady | Bus::kErrorSet},
                           {control, command},
                           {status, Bus::kResponseReady | Bus::kErrorSet},
                           {control, Bus::kTransactionReset},
                           {status, Bus::kResponseReady | Bus::kErrorSet}}));
    CHECK(phy.resets == 1);
  } else {
    CHECK(r.wrote_exactly({{status, Bus::kResponseReady | Bus::kErrorSet}, {control, command}, {status, Bus::kResponseReady | Bus::kErrorSet}}));
    CHECK(phy.resets == 0);
  }
  CHECK((r.peek(status) & (Bus::kResponseReady | Bus::kErrorSet)) == 0);
  // The second lane of a mask with only lane 1.
  phy.reg(kTc1, 1, 0x10) = 0x77;
  CHECK(bus.read(kTc1, kCx0Lane1, 0x10, &value) == MsgBusStatus::Ok && value == 0x77);
  CHECK(bus.read(kTc1, kCx0Lane0, 0x1000, &value) == MsgBusStatus::InvalidPort);
  CHECK(r.violations().empty());
}

void test_writes() {
  RegisterModel r("bus", 0x200000);
  FakeDriverTime time;
  FakeIntelDisplaySklCx0Phy phy(r, 30);
  Bus bus(r, time, 30);
  CHECK(bus.write(kA, kCx0BothLanes, 0xC00, 0x12, false) == MsgBusStatus::Ok);
  CHECK(phy.reg(kA, 0, 0xC00) == 0x12 && phy.reg(kA, 1, 0xC00) == 0x12);
  CHECK(phy.log.size() == 2 && phy.log[0].command == Bus::kCommandWriteUncommitted && phy.log[0].lane == 0 && phy.log[1].lane == 1);
  const uint32_t control = Bus::control_offset(30, kA, 0);
  CHECK(r.writes_to(control).back() == (Bus::kPending | (1u << 27) | (0x12u << 16) | 0xC00));
  CHECK(bus.write(kA, kCx0Lane1, 0xC01, 0x34, true) == MsgBusStatus::Ok);
  CHECK(phy.log.back().command == Bus::kCommandWriteCommitted && phy.log.back().lane == 1);
  CHECK(phy.reg(kA, 1, 0xC01) == 0x34 && phy.reg(kA, 0, 0xC01) == 0);
  // rmw: written only where the value changes.
  phy.reg(kA, 0, 0xD02) = 0x03;
  phy.reg(kA, 1, 0xD02) = 0x00;
  phy.log.clear();
  CHECK(bus.rmw(kA, kCx0BothLanes, 0xD02, 0x03, 0x00, true) == MsgBusStatus::Ok);
  CHECK(phy.reg(kA, 0, 0xD02) == 0 && phy.reg(kA, 1, 0xD02) == 0);
  CHECK(phy.log.size() == 3);   // read lane 0, write lane 0, read lane 1 (unchanged: no write)
  CHECK(phy.count(Bus::kCommandRead) == 2 && phy.count(Bus::kCommandWriteCommitted) == 1);
}

void test_failures() {
  struct Case {
    Failure failure;
    MsgBusStatus read_status, committed_status, uncommitted_status;
  };
  const Case cases[] = {
      {Failure::NoResponse, MsgBusStatus::NoResponse, MsgBusStatus::NoResponse, MsgBusStatus::Ok},
      {Failure::TimerExpired, MsgBusStatus::ResponseTimeout, MsgBusStatus::ResponseTimeout, MsgBusStatus::Ok},
      {Failure::Error, MsgBusStatus::ErrorResponse, MsgBusStatus::ErrorResponse, MsgBusStatus::ErrorResponse},
      {Failure::WrongResponse, MsgBusStatus::UnexpectedResponse, MsgBusStatus::UnexpectedResponse, MsgBusStatus::Ok},
      // A read waits for the response only (step 4); a write waits for PENDING to clear first.
      {Failure::StuckPending, MsgBusStatus::NoResponse, MsgBusStatus::PendingTimeout, MsgBusStatus::PendingTimeout},
  };
  for (const Case& c : cases) {
    for (int kind = 0; kind < 3; ++kind) {
      RegisterModel r("bus", 0x200000);
      FakeDriverTime time;
      FakeIntelDisplaySklCx0Phy phy(r, 20);
      Bus bus(r, time, 20);
      phy.failure = c.failure;
      phy.fail_count = 100;
      uint8_t value = 0xEE;
      MsgBusStatus status;
      MsgBusStatus wanted;
      if (kind == 0) status = bus.read(kTc2, kCx0Lane0, 0x20, &value), wanted = c.read_status;
      else if (kind == 1) status = bus.write(kTc2, kCx0Lane0, 0x20, 1, true), wanted = c.committed_status;
      else status = bus.write(kTc2, kCx0Lane0, 0x20, 1, false), wanted = c.uncommitted_status;
      CHECK(status == wanted);
      if (wanted != MsgBusStatus::Ok) {
        // Three tries, each failure followed by a bus reset (which also clears a stuck PENDING).
        CHECK(phy.log.size() == 3u);
        CHECK(phy.resets >= 3);
        CHECK(value == 0xEE);
        CHECK(time.total_delay_us() >= (c.failure == Failure::Error || c.failure == Failure::WrongResponse ? 0u : 3 * Bus::kTimeoutUs));
      }
    }
  }
  // Two failures then success: the third try succeeds.
  {
    RegisterModel r("bus", 0x200000);
    FakeDriverTime time;
    FakeIntelDisplaySklCx0Phy phy(r, 14);
    Bus bus(r, time, 14);
    phy.reg(kA, 0, 0x40) = 9;
    phy.failure = Failure::Error;
    phy.fail_count = 2;
    uint8_t value = 0;
    CHECK(bus.read(kA, kCx0Lane0, 0x40, &value) == MsgBusStatus::Ok && value == 9);
    CHECK(phy.log.size() == 3);
  }
  // A reset that never clears: the version 14 workaround reset after a good read fails the try.
  {
    RegisterModel r("bus", 0x200000);
    FakeDriverTime time;
    FakeIntelDisplaySklCx0Phy phy(r, 14);
    Bus bus(r, time, 14);
    phy.stuck_reset = true;
    uint8_t value = 0;
    // Every try's read succeeds and its workaround reset (step 6) then times out.
    CHECK(bus.read(kA, kCx0Lane0, 0x40, &value) == MsgBusStatus::ResetTimeout);
    CHECK(phy.log.size() == 3);
    CHECK(bus.bus_reset(kA, 0) == MsgBusStatus::ResetTimeout);
    CHECK(bus.bus_reset(kA, 2) == MsgBusStatus::InvalidPort);
  }
  // A device that reads all-ones: no retries.
  {
    RegisterModel r("bus", 0x200000);
    FakeDriverTime time;
    FakeIntelDisplaySklCx0Phy phy(r, 14);
    Bus bus(r, time, 14);
    r.set_dead(true);
    uint8_t value = 0;
    CHECK(bus.read(kA, kCx0Lane0, 0x40, &value) == MsgBusStatus::DeviceNotAnswering);
    CHECK(bus.write(kA, kCx0Lane0, 0x40, 1, true) == MsgBusStatus::DeviceNotAnswering);
    CHECK(time.total_delay_us() < 2 * Bus::kTimeoutUs + 100);
  }
}

void test_c20_sram_and_c10_vdr() {
  RegisterModel r("bus", 0x200000);
  FakeDriverTime time;
  FakeIntelDisplaySklCx0Phy phy(r, 14);
  Bus bus(r, time, 14);
  CHECK(bus.c20_sram_write(kTc1, kCx0BothLanes, 0xCF2E, 0xBEEF) == MsgBusStatus::Ok);
  CHECK(phy.sram(kTc1, 0, 0xCF2E) == 0xBEEF && phy.sram(kTc1, 1, 0xCF2E) == 0xBEEF);
  // Per lane: address high, address low, data high uncommitted; data low committed.
  CHECK(phy.log.size() == 8);
  const uint16_t order[4] = {Bus::kC20WrAddressH, Bus::kC20WrAddressL, Bus::kC20WrDataH, Bus::kC20WrDataL};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(phy.log[2 * i].address == order[i] && phy.log[2 * i].lane == 0 && phy.log[2 * i + 1].lane == 1);
    CHECK(phy.log[2 * i].command == (i == 3 ? Bus::kCommandWriteCommitted : Bus::kCommandWriteUncommitted));
  }
  phy.sram(kTc1, 0, 0x303D) = 0x1234;
  phy.log.clear();
  uint16_t word = 0;
  CHECK(bus.c20_sram_read(kTc1, kCx0BothLanes, 0x303D, &word) == MsgBusStatus::Ok && word == 0x1234);
  CHECK(phy.log.size() == 4);
  CHECK(phy.log[0].address == Bus::kC20RdAddressH && phy.log[0].command == Bus::kCommandWriteUncommitted);
  CHECK(phy.log[1].address == Bus::kC20RdAddressL && phy.log[1].command == Bus::kCommandWriteCommitted);
  CHECK(phy.log[2].address == Bus::kC20RdDataH && phy.log[3].address == Bus::kC20RdDataL);
  for (const auto& t : phy.log) CHECK(t.lane == 0);
  // C10 vendor registers.
  CHECK(bus.c10_vdr_begin(kA, kCx0BothLanes) == MsgBusStatus::Ok);
  CHECK(phy.reg(kA, 0, 0xC70) == Bus::kC10VdrMsgbusAccess && phy.reg(kA, 1, 0xC70) == Bus::kC10VdrMsgbusAccess);
  CHECK(bus.c10_vdr_commit(kA, kCx0BothLanes, true) == MsgBusStatus::Ok);
  CHECK(phy.reg(kA, 0, 0xC70) == (Bus::kC10VdrMsgbusAccess | Bus::kC10VdrUpdateCfg | Bus::kC10VdrMasterLane));
  CHECK(phy.reg(kA, 1, 0xC70) == (Bus::kC10VdrMsgbusAccess | Bus::kC10VdrUpdateCfg));
  CHECK(bus.c10_vdr_commit(kB, kCx0Lane0, false) == MsgBusStatus::Ok);
  CHECK(phy.reg(kB, 0, 0xC70) == Bus::kC10VdrUpdateCfg);
  CHECK(phy::PhyC10VdrControl(1) == Bus::kC10VdrControl1);
  CHECK(phy::kPhyC20WrAddressL == Bus::kC20WrAddressL && phy::kPhyC20RdDataH == Bus::kC20RdDataH);
}

void test_p2p() {
  RegisterModel r("bus", 0x200000);
  FakeDriverTime time;
  FakeIntelDisplaySklCx0Phy phy(r, 35);
  Bus bus(r, time, 35);
  CHECK(bus.p2p_write(kA, kCx0BothLanes, 0xCC4, 1) == MsgBusStatus::Ok);
  CHECK(phy.log.size() == 2 && phy.log[0].p2p && phy.log[0].command == Bus::kCommandWriteCommitted);
  CHECK(phy.reg(kA, 0, 0xCC4) == 1 && phy.reg(kA, 1, 0xCC4) == 1);
  CHECK(time.total_delay_us() >= 2 * Bus::kP2pSettleUs);
  const uint32_t control = Bus::control_offset(35, kA, 0);
  CHECK(r.writes_to(control).back() == (Bus::kP2pPending | (2u << 27) | (1u << 16) | 0xCC4));
  // An error response clears the P2P status and resets, three times.
  phy.log.clear();
  phy.failure = Failure::Error;
  phy.fail_count = 3;
  CHECK(bus.p2p_write(kA, kCx0Lane0, 0xCC4, 1) == MsgBusStatus::ErrorResponse);
  CHECK(phy.log.size() == 3);
  CHECK(r.writes_to(Bus::p2p_status_offset(35, kA, 0)).size() == 3);
  Bus older(r, time, 30);
  CHECK(older.p2p_write(kA, kCx0Lane0, 0xCC4, 1) == MsgBusStatus::InvalidPort);
}

// ---------------------------------------------------------------- Dekel

void test_dekel() {
  RegisterModel r("dkl", 0x200000);
  IntelDisplaySklDekel dkl(r);
  r.poke(0x168000 + 0x200, 0xAABBCCDD);
  uint32_t value = 0;
  CHECK(dkl.read(0, 0x2200, &value) && value == 0xAABBCCDD);
  CHECK(r.wrote_exactly({{0x1010A0, 0x2}}));
  r.clear_log();
  CHECK(dkl.write(5, 0x32C0, 0x1234));
  CHECK(r.wrote_exactly({{0x1010A4, 0x3u << 8}, {0x168000 + 0x5000 + 0x2C0, 0x1234}}));
  r.clear_log();
  CHECK(dkl.write(3, 0x10A0, 1));
  CHECK(r.wrote_exactly({{0x1010A0, 0x1u << 24}, {0x16B0A0, 1}}));
  r.clear_log();
  r.poke(0x16A0D8, 0xF0F0);
  CHECK(dkl.rmw(2, 0x20D8, 0xF000, 0x000F));
  CHECK(r.peek(0x16A0D8) == 0x00FF);
  CHECK(r.wrote_exactly({{0x1010A0, 0x2u << 16}, {0x16A0D8, 0x00FF}}));
  r.clear_log();
  // Bad port, offset beyond 16 KiB, unaligned: nothing touched.
  CHECK(!dkl.read(6, 0, &value));
  CHECK(!dkl.write(0, 0x4000, 0));
  CHECK(!dkl.rmw(0, 0x2202, 0, 0));
  CHECK(r.write_count() == 0);
  RegisterModel small("small", 0x100000);
  IntelDisplaySklDekel cut(small);
  CHECK(!cut.read(0, 0, &value));
  // The generated companion agrees on the index register.
  for (uint32_t port = 0; port < 6; ++port) CHECK(IntelDisplaySklDekel::index_register(port) == phy::HipIndexReg(port));
}

// ---------------------------------------------------------------- wakelock

struct WakelockModel {
  RegisterModel r{"dmc", 0x200000};
  bool acks = true, releases = true;
  WakelockModel() {
    r.define(IntelDisplaySklWakelock::kCtl).read_only(IntelDisplaySklWakelock::kAck).on_write([this](uint64_t v) {
      const bool req = (v & IntelDisplaySklWakelock::kReq) != 0;
      if (req && acks) r.poke(IntelDisplaySklWakelock::kCtl, v | IntelDisplaySklWakelock::kAck);
      if (!req && releases) r.poke(IntelDisplaySklWakelock::kCtl, v & ~uint64_t{IntelDisplaySklWakelock::kAck});
    });
  }
};

using W = IntelDisplaySklWakelock;

void test_wakelock_ranges() {
  CHECK(wakelock_mode_of(0) == WakelockDcMode::None);
  CHECK(wakelock_mode_of(reg::kDcStateEnUptoDc5) == WakelockDcMode::Dc5Dc6);
  CHECK(wakelock_mode_of(reg::kDcStateEnUptoDc6 | (1u << 3)) == WakelockDcMode::Dc5Dc6);
  CHECK(wakelock_mode_of(reg::kDcStateEnUptoDc3co) == WakelockDcMode::Dc3co);
  CHECK(wakelock_mode_of(1u << 3) == WakelockDcMode::None);   // DC9 alone
  for (WakelockDcMode mode : {WakelockDcMode::Dc5Dc6, WakelockDcMode::Dc3co}) {
    CHECK(wakelock_covers(0x44400, mode) && wakelock_covers(0x4447F, mode) && !wakelock_covers(0x44480, mode));
    CHECK(wakelock_covers(0x60000, mode) && wakelock_covers(0x7FFFC, mode) && !wakelock_covers(0x80000, mode));
    CHECK(wakelock_covers(0x45504, mode) && wakelock_covers(0x454A0, mode) && wakelock_covers(0x8F000, mode));
    CHECK(wakelock_covers(0x44300, mode) && wakelock_covers(0x45008, mode) && wakelock_covers(0x46070, mode));
    CHECK(!wakelock_covers(0x45000, mode) && !wakelock_covers(0x138124, mode));
  }
  CHECK(wakelock_covers(0x45400, WakelockDcMode::Dc5Dc6) && !wakelock_covers(0x45400, WakelockDcMode::Dc3co));
  CHECK(wakelock_covers(0x457B0, WakelockDcMode::Dc5Dc6) && !wakelock_covers(0x457B4, WakelockDcMode::Dc5Dc6));
  CHECK(wakelock_covers(0x46430, WakelockDcMode::Dc5Dc6) && !wakelock_covers(0x46430, WakelockDcMode::Dc3co));
  CHECK(wakelock_covers(0x45230, WakelockDcMode::Dc5Dc6) && !wakelock_covers(0x45230, WakelockDcMode::Dc3co));
  CHECK(!wakelock_covers(0x60000, WakelockDcMode::None));
  DisplayInfo info;
  info.version = 20;
  CHECK(!wakelock_default(info));
  info.version = 30;
  CHECK(wakelock_default(info));
  CHECK(reg::kDmcWakelockCfg == W::kCfg && reg::kDmcWakelock1Ctl == W::kCtl);
}

void test_wakelock_sequences() {
  // Not in use: nothing is touched.
  {
    WakelockModel m;
    FakeDriverTime time;
    W lock(m.r, time, false);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc6) == WakelockStatus::Ok);
    CHECK(lock.get() == WakelockStatus::Ok && lock.put() == WakelockStatus::Ok);
    CHECK(lock.begin_dc_disable() == WakelockStatus::Ok && lock.end_dc_disable() == WakelockStatus::Ok);
    CHECK(m.r.write_count() == 0);
  }
  // Enable, a user, disable.
  {
    WakelockModel m;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.get() == WakelockStatus::Ok);   // no DC state yet: counted, no hardware
    CHECK(m.r.write_count() == 0);
    CHECK(lock.put() == WakelockStatus::Ok);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc6) == WakelockStatus::Ok);
    CHECK(m.r.wrote_exactly({{W::kCfg, W::kCfgEnable}}));
    CHECK(lock.mode() == WakelockDcMode::Dc5Dc6 && !lock.held());
    m.r.clear_log();
    CHECK(lock.get() == WakelockStatus::Ok && lock.held());
    CHECK(lock.get() == WakelockStatus::Ok);
    CHECK(lock.put() == WakelockStatus::Ok && lock.held());
    CHECK(lock.put() == WakelockStatus::Ok && !lock.held());
    CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {W::kCtl, 0}}));
    m.r.clear_log();
    CHECK(lock.begin_dc_disable() == WakelockStatus::Ok && lock.held());
    // (DC_STATE_EN = 0 goes here, through the raw space)
    CHECK(lock.end_dc_disable() == WakelockStatus::Ok);
    CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {W::kCtl, 0}, {W::kCfg, 0}}));
    CHECK(lock.mode() == WakelockDcMode::None && lock.users() == 0 && !lock.held());
  }
  // Wanted before the enable bit was set: taken right after setting it.
  {
    WakelockModel m;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.get() == WakelockStatus::Ok);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc3co) == WakelockStatus::Ok);
    CHECK(m.r.wrote_exactly({{W::kCfg, W::kCfgEnable}, {W::kCtl, W::kReq}}));
    CHECK(lock.held() && lock.mode() == WakelockDcMode::Dc3co);
    // Disable with the user still there: released anyway, then ENABLE cleared; the user's put() then touches nothing.
    m.r.clear_log();
    CHECK(lock.begin_dc_disable() == WakelockStatus::Ok);
    CHECK(lock.end_dc_disable() == WakelockStatus::Ok);
    CHECK(m.r.wrote_exactly({{W::kCtl, 0}, {W::kCfg, 0}}));
    CHECK(lock.users() == 1);
    m.r.clear_log();
    CHECK(lock.put() == WakelockStatus::Ok && m.r.write_count() == 0);
    CHECK(lock.put() == WakelockStatus::Ok);   // unbalanced: ignored
  }
  // A value enabling nothing changes nothing.
  {
    WakelockModel m;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.before_dc_enable(1u << 3) == WakelockStatus::Ok && m.r.write_count() == 0);
    CHECK(lock.begin_dc_disable() == WakelockStatus::Ok && m.r.write_count() == 0);
  }
}

void test_wakelock_failures() {
  {
    WakelockModel m;
    m.acks = false;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc5) == WakelockStatus::Ok);
    m.r.clear_log();
    CHECK(lock.get() == WakelockStatus::AckTimeout);
    CHECK(time.total_delay_us() >= W::kAckTimeoutUs);
    CHECK(lock.users() == 0 && !lock.held());
    CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {W::kCtl, 0}}));   // the request withdrawn
    CHECK(lock.begin_dc_disable() == WakelockStatus::AckTimeout);
    // The wrapper counts the failure and still makes the access.
    IntelDisplaySklWakelockedRegisters wrapped(m.r, lock);
    m.r.poke(0x70000, 0x1234);
    CHECK(wrapped.read32(0x70000) == 0x1234);
    CHECK(wrapped.wake_failures() == 1);
  }
  {
    WakelockModel m;
    m.releases = false;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc5) == WakelockStatus::Ok);
    CHECK(lock.get() == WakelockStatus::Ok);
    CHECK(lock.put() == WakelockStatus::ReleaseTimeout);
    CHECK(!lock.held() && lock.users() == 0);
  }
  {
    WakelockModel m;
    FakeDriverTime time;
    W lock(m.r, time, true);
    CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc5) == WakelockStatus::Ok);
    m.r.set_dead(true);
    CHECK(lock.get() == WakelockStatus::DeviceNotAnswering);
  }
}

void test_wakelocked_registers() {
  WakelockModel m;
  FakeDriverTime time;
  W lock(m.r, time, true);
  IntelDisplaySklWakelockedRegisters wrapped(m.r, lock);
  // No DC state: no lock.
  wrapped.write32(0x70000, 1);
  CHECK(m.r.wrote_exactly({{0x70000, 1}}));
  CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc6) == WakelockStatus::Ok);
  m.r.clear_log();
  wrapped.write32(0x70000, 2);
  CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {0x70000, 2}, {W::kCtl, 0}}));
  m.r.clear_log();
  CHECK(wrapped.read32(0x46430) == 0);   // CHICKEN_DCPR_1: covered with DC6
  CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {W::kCtl, 0}}));
  m.r.clear_log();
  wrapped.write32(0x138124, 0);           // pcode mailbox: never covered
  CHECK(m.r.wrote_exactly({{0x138124, 0}}));
  // Held by a user: an access inside does not cycle it.
  CHECK(lock.get() == WakelockStatus::Ok);
  m.r.clear_log();
  wrapped.write32(0x60000, 3);
  CHECK(m.r.wrote_exactly({{0x60000, 3}}));
  CHECK(lock.put() == WakelockStatus::Ok);
  // DC3CO: CHICKEN_DCPR_1 is not covered, DC_STATE_EN is.
  CHECK(lock.begin_dc_disable() == WakelockStatus::Ok && lock.end_dc_disable() == WakelockStatus::Ok);
  CHECK(lock.before_dc_enable(reg::kDcStateEnUptoDc3co) == WakelockStatus::Ok);
  m.r.clear_log();
  (void)wrapped.read32(0x46430);
  CHECK(m.r.write_count() == 0);
  (void)wrapped.read32(0x45504);
  CHECK(m.r.wrote_exactly({{W::kCtl, W::kReq}, {W::kCtl, 0}}));
  CHECK(wrapped.wake_failures() == 0);
  CHECK(wrapped.length() == m.r.length());
}

}  // namespace

int main() {
  test_offsets();
  test_timers();
  test_read_sequence(14);
  test_read_sequence(20);
  test_read_sequence(30);
  test_writes();
  test_failures();
  test_c20_sram_and_c10_vdr();
  test_p2p();
  test_dekel();
  test_wakelock_ranges();
  test_wakelock_sequences();
  test_wakelock_failures();
  test_wakelocked_registers();
  if (g_failed) {
    printf("IntelDisplaySklAccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklAccessTest: all passed\n");
  return 0;
}
