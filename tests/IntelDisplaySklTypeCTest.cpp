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

// Type-C ports (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.7) against a TCSS model written from the document
// (tests/FakeIntelDisplaySklTypeC.hpp): live status per version, mode choice, the FIA layout, TC-cold domains per platform, the
// connect and disconnect sequences of 11-12, 13 and 14+ (with the version 30 mailbox), lane counts from the lane and pin assignments,
// DFLEXDPMLE1, the read-out at load, the legacy-flag fix, links and the link reset, and every failure with its roll-back.
#include <stdint.h>
#include <stdio.h>
#include "FakeIntelDisplaySklTypeC.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeTcss;
using drivertest::FakeTcPower;
using D = power::Domain;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  return info;
}
DisplayInfo ice_lake() { return info_for(0x8A52, 11); }
DisplayInfo tiger_lake() { return info_for(0x9A49, 12); }
DisplayInfo alder_lake_p() { return info_for(0x46A6, 13); }
DisplayInfo meteor_lake() { return info_for(0x7D41, 14); }
DisplayInfo lunar_lake() { return info_for(0x64A0, 20); }
DisplayInfo panther_lake() { return info_for(0xB080, 30); }

struct Rig {
  DisplayInfo info;
  FakeTcss m;
  FakeTcPower power;
  IntelDisplaySklTypeC tc;
  Rig(const DisplayInfo& i, PchType pch) : info(i), m(i), tc(m.r, m.time, info, pch, power) {}
};

void test_helpers() {
  CHECK(tc_target_mode(0, false) == TcMode::Tbt);
  CHECK(tc_target_mode(0, true) == TcMode::Legacy);
  CHECK(tc_target_mode(kTcLiveTbt, true) == TcMode::Tbt);
  CHECK(tc_target_mode(kTcLiveTbt | kTcLiveDpAlt, false) == TcMode::DpAlt);
  CHECK(tc_target_mode(kTcLiveTbt | kTcLiveDpAlt | kTcLiveLegacy, false) == TcMode::Legacy);
  // Lane assignment nibbles of 11-13.
  CHECK(tc_lanes_from_assignment(0x1) == 1 && tc_lanes_from_assignment(0x2) == 1 && tc_lanes_from_assignment(0x4) == 1 &&
        tc_lanes_from_assignment(0x8) == 1);
  CHECK(tc_lanes_from_assignment(0x3) == 2 && tc_lanes_from_assignment(0xC) == 2 && tc_lanes_from_assignment(0xF) == 4);
  CHECK(tc_lanes_from_assignment(0x0) == 0 && tc_lanes_from_assignment(0x5) == 0 && tc_lanes_from_assignment(0x7) == 0);
  CHECK(tc_lanes_from_assignment(0x1F) == 4);   // only the nibble counts
  // Pin assignments of 14+.
  CHECK(tc_lanes_from_pin_assignment(PinAssignment::C) == 4 && tc_lanes_from_pin_assignment(PinAssignment::E) == 4);
  CHECK(tc_lanes_from_pin_assignment(PinAssignment::D) == 2);
  CHECK(tc_lanes_from_pin_assignment(PinAssignment::None) == 0 && tc_lanes_from_pin_assignment(PinAssignment::A) == 0 &&
        tc_lanes_from_pin_assignment(PinAssignment::F) == 0);
  // DFLEXDPMLE1 nibbles.
  CHECK(tc_main_link_enables(1, false) == 0x1 && tc_main_link_enables(1, true) == 0x8);
  CHECK(tc_main_link_enables(2, false) == 0x3 && tc_main_link_enables(2, true) == 0xC);
  CHECK(tc_main_link_enables(4, false) == 0xF && tc_main_link_enables(4, true) == 0xF);
  CHECK(tc_main_link_enables(3, false) == 0 && tc_main_link_enables(0, false) == 0 && tc_main_link_enables(8, false) == 0);
  for (int s = 0; s <= int(TcStatus::OutputsFailed); ++s) CHECK(tc_status_name(TcStatus(s))[0] != '?');
  for (int s = 0; s <= int(TcMode::Legacy); ++s) CHECK(tc_mode_name(TcMode(s))[0] != '?');
}

void test_ports_and_fia() {
  {
    Rig r(ice_lake(), PchType::Icp);
    CHECK(r.tc.tc_count() == 4);
    CHECK(r.tc.port_of(0) == kPortC && r.tc.port_of(3) == kPortF && r.tc.port_of(4) == kPortCount);
    CHECK(r.tc.fia_of(3) == 0 && r.tc.fia_index_of(3) == 3);
  }
  {
    Rig r(tiger_lake(), PchType::Tgp);
    CHECK(r.tc.tc_count() == 6);
    CHECK(r.tc.port_of(0) == kPortD && r.tc.port_of(5) == kPortI);
    // Not modular: FIA1 for every port.
    r.m.r.poke(0x1638A0, 0);
    CHECK(r.tc.connect(5, 0) == TcStatus::Ok);   // nothing live: TBT
    CHECK(r.tc.fia_of(5) == 0 && r.tc.fia_index_of(5) == 5);
  }
  {
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.r.poke(0x1638A0, 1u << 4);   // MODULAR_FIA
    CHECK(r.tc.connect(3, 0) == TcStatus::Ok);
    CHECK(r.tc.fia_of(3) == 1 && r.tc.fia_index_of(3) == 1);
    CHECK(r.tc.fia_of(4) == 2 && r.tc.fia_index_of(4) == 0);
  }
  {
    Rig r(alder_lake_p(), PchType::Adp);
    CHECK(r.tc.tc_count() == 4);
    CHECK(r.tc.port_of(0) == 3 && r.tc.port_of(3) == 6);
    CHECK(r.tc.fia_of(3) == 1 && r.tc.fia_index_of(3) == 1);
  }
  {
    Rig r(meteor_lake(), PchType::Mtl);
    CHECK(r.tc.tc_count() == 4);
    CHECK(r.tc.port_of(0) == kPortTc1);
  }
  {
    Rig r(info_for(0x1916, 9), PchType::Spt);
    CHECK(r.tc.tc_count() == 0);
    CHECK(r.tc.connect(0, 4) == TcStatus::NotTypeC);
    CHECK(r.tc.disconnect(0) == TcStatus::NotTypeC);
    CHECK(r.tc.readout(0) == TcStatus::NotTypeC);
    CHECK(r.tc.set_main_link_lanes(0, 4, false) == TcStatus::NotTypeC);
    CHECK(r.tc.live_status(0) == 0);
    CHECK(r.m.r.write_count() == 0);
  }
}

void test_live_status() {
  {
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(2, kTcLiveDpAlt | kTcLiveTbt);
    CHECK(r.tc.live_status(2) == (kTcLiveDpAlt | kTcLiveTbt));
    CHECK(r.tc.live_status(1) == 0);
    r.m.set_live(1, kTcLiveLegacy);   // SDEISR bit 24 + tc on ICP
    CHECK((r.m.r.peek(0xC4000) & (1u << 25)) != 0);
    CHECK(r.tc.live_status(1) == kTcLiveLegacy);
    // TC-cold (all ones) counts as nothing.
    r.m.r.poke(0x1638A0, 0xFFFFFFFFu);
    CHECK(r.tc.live_status(2) == 0);
  }
  {
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(3, kTcLiveTbt);
    CHECK(r.m.r.peek(0x44470) == (1u << 3));
    CHECK(r.tc.live_status(3) == kTcLiveTbt);
    r.m.set_live(3, kTcLiveDpAlt);
    CHECK(r.m.r.peek(0x44470) == (1u << 19));
    CHECK(r.tc.live_status(3) == kTcLiveDpAlt);
  }
  {
    // 14+: SDEISR only for a VBT legacy port.
    Rig r(meteor_lake(), PchType::Mtl);
    r.m.set_live(0, kTcLiveLegacy | kTcLiveDpAlt);
    CHECK(r.tc.live_status(0) == kTcLiveDpAlt);
    r.tc.set_vbt_legacy(0, true);
    CHECK(r.tc.live_status(0) == (kTcLiveDpAlt | kTcLiveLegacy));
    CHECK(r.m.r.peek(0x16FE50) == (1u << 16));
  }
}

// Ice Lake DP-alt: no TC-cold block, PHY ready, ownership through DFLEXDPCSSS, lanes from DFLEXDPSP, pin from DFLEXPA1.
void test_icl_dp_alt() {
  Rig r(ice_lake(), PchType::Icp);
  r.m.set_live(1, kTcLiveDpAlt);
  r.m.set_ready(1, true);
  r.m.set_lane_assignment(1, 0xF);
  r.m.set_pin(1, PinAssignment::C);
  CHECK(r.tc.connect(1, 4) == TcStatus::Ok);
  CHECK(r.tc.mode(1) == TcMode::DpAlt && r.tc.max_lanes(1) == 4 && r.tc.pin_assignment(1) == PinAssignment::C);
  CHECK(r.m.r.peek(0x163894) == (1u << 1));
  CHECK(r.power.total() == 0 && !r.tc.tc_cold_blocked(1));
  CHECK(r.tc.connect(1, 4) == TcStatus::AlreadyConnected);
  // Main-link lanes: reversal does not apply in DP-alt mode.
  r.m.r.poke(0x1638C0, 0xF00Fu);
  CHECK(r.tc.set_main_link_lanes(1, 2, true) == TcStatus::Ok);
  CHECK(r.m.r.peek(0x1638C0) == 0xF03Fu);
  CHECK(r.tc.set_main_link_lanes(1, 3, false) == TcStatus::BadLaneCount);
  CHECK(r.tc.disconnect(1) == TcStatus::Ok);
  CHECK(r.m.r.peek(0x163894) == 0 && r.tc.mode(1) == TcMode::Disconnected && r.tc.max_lanes(1) == 0);
  CHECK(r.tc.disconnect(1) == TcStatus::NotConnected);
  CHECK(r.tc.set_main_link_lanes(1, 2, false) == TcStatus::NotConnected);
}

// Ice Lake legacy: the AUX well of the port blocks TC-cold; lane reversal applies.
void test_icl_legacy() {
  Rig r(ice_lake(), PchType::Icp);
  r.tc.set_vbt_legacy(2, true);
  r.m.set_live(2, kTcLiveLegacy);
  r.m.set_ready(2, true);
  r.m.set_lane_assignment(2, 0x1);   // ignored outside DP-alt
  // The AUX well's enable asks whether the port is legacy (IPowerWellHooks::tc_port_legacy) while connect() holds its mutex.
  uint32_t hook_calls = 0;
  r.power.on_get = [&](D domain) {
    ++hook_calls;
    CHECK(domain == D::AuxE && r.tc.legacy(2));
  };
  CHECK(r.tc.connect(2, 4) == TcStatus::Ok);
  CHECK(hook_calls == 1);
  r.power.on_get = nullptr;
  CHECK(r.tc.mode(2) == TcMode::Legacy && r.tc.max_lanes(2) == 4 && r.tc.pin_assignment(2) == PinAssignment::None);
  CHECK(r.power.count(D::AuxE) == 1 && r.power.total() == 1 && r.tc.tc_cold_blocked(2));
  CHECK(r.tc.set_main_link_lanes(2, 1, true) == TcStatus::Ok);
  CHECK(r.m.r.peek(0x1638C0) == (0x8u << 8));
  CHECK(r.tc.set_main_link_lanes(2, 4, false) == TcStatus::Ok);
  CHECK(r.m.r.peek(0x1638C0) == (0xFu << 8));
  CHECK(r.tc.disconnect(2) == TcStatus::Ok);
  CHECK(r.power.total() == 0 && !r.tc.tc_cold_blocked(2));
  // The AUX well cannot be switched on: nothing owned.
  r.power.fail = D::AuxE;
  CHECK(r.tc.connect(2, 4) == TcStatus::TcColdBlockFailed);
  CHECK(r.m.r.peek(0x163894) == 0 && r.tc.mode(2) == TcMode::Disconnected);
}

void test_icl_failures() {
  {
    // PHY not ready: no ownership written.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_lane_assignment(0, 0xF);
    r.m.r.clear_log();
    CHECK(r.tc.connect(0, 4) == TcStatus::PhyNotReady);
    CHECK(r.m.r.writes_to(0x163894).empty() && r.tc.mode(0) == TcMode::Disconnected);
  }
  {
    // Two lanes assigned, four wanted: ownership taken and given back.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_ready(0, true);
    r.m.set_lane_assignment(0, 0xC);
    r.m.set_pin(0, PinAssignment::D);
    CHECK(r.tc.connect(0, 4) == TcStatus::NotEnoughLanes);
    CHECK(r.m.r.writes_to(0x163894).size() == 2 && r.m.r.peek(0x163894) == 0);
    CHECK(r.tc.connect(0, 2) == TcStatus::Ok);
    CHECK(r.tc.max_lanes(0) == 2 && r.tc.pin_assignment(0) == PinAssignment::D);
    // More lanes than the PHY gives.
    CHECK(r.tc.set_main_link_lanes(0, 4, false) == TcStatus::BadLaneCount);
  }
  {
    // An invalid lane assignment gives no lanes at all.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_ready(0, true);
    r.m.set_lane_assignment(0, 0x5);
    CHECK(r.tc.connect(0, 0) == TcStatus::NotEnoughLanes);
  }
  {
    // The sink left while ownership was taken.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(3, kTcLiveDpAlt);
    r.m.set_ready(3, true);
    r.m.set_lane_assignment(3, 0xF);
    r.m.drop_live_on_ownership = true;
    CHECK(r.tc.connect(3, 1) == TcStatus::LiveStatusLost);
    CHECK(r.m.r.peek(0x163894) == 0);
  }
  {
    // A FIA that reads all ones.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(3, kTcLiveDpAlt);
    r.m.r.poke(0x163890, 0xFFFFFFFFu);
    // The live bit is in the same FIA: make DFLEXDPSP answer while DFLEXDPPMS does not.
    CHECK(r.tc.connect(3, 1) == TcStatus::DeviceNotAnswering);
  }
}

// Tiger Lake: TC_COLD_OFF for every mode, held during the probe and for the connection.
void test_tgl() {
  {
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.r.poke(0x1638A0, 1u << 4);
    r.m.set_live(2, kTcLiveDpAlt);   // modular: FIA2 index 0
    r.m.set_ready(2, true);
    r.m.set_lane_assignment(2, 0xF);
    r.m.set_pin(2, PinAssignment::E);
    CHECK(r.tc.connect(2, 4) == TcStatus::Ok);
    CHECK(r.m.r.peek(0x16E894) == 1u && r.m.r.peek(0x163894) == 0);
    CHECK(r.power.count(D::TcColdOff) == 1 && r.power.gets == 2);   // probe + connection
    CHECK(r.power.max_depth >= 2);
    CHECK(r.tc.max_lanes(2) == 4 && r.tc.pin_assignment(2) == PinAssignment::E);
    CHECK(r.tc.set_main_link_lanes(2, 4, false) == TcStatus::Ok);
    CHECK(r.m.r.peek(0x16E8C0) == 0xFu);
    CHECK(r.tc.disconnect(2) == TcStatus::Ok);
    CHECK(r.power.total() == 0);
  }
  {
    // TBT live: no ownership, TC_COLD_OFF held, four lanes.
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.set_live(1, kTcLiveTbt);
    r.m.r.clear_log();
    CHECK(r.tc.connect(1, 4) == TcStatus::Ok);
    CHECK(r.tc.mode(1) == TcMode::Tbt && r.tc.max_lanes(1) == 4);
    CHECK(r.m.r.write_count() == 0);
    CHECK(r.power.count(D::TcColdOff) == 1);
    CHECK(r.tc.set_main_link_lanes(1, 4, false) == TcStatus::Ok);
    CHECK(r.m.r.write_count() == 0);
    CHECK(r.tc.disconnect(1) == TcStatus::Ok);
    CHECK(r.power.total() == 0 && r.m.r.write_count() == 0);
  }
  {
    // TC-cold cannot be blocked.
    Rig r(tiger_lake(), PchType::Tgp);
    r.power.fail = D::TcColdOff;
    CHECK(r.tc.connect(0, 4) == TcStatus::TcColdBlockFailed);
    CHECK(r.power.total() == 0);
  }
  {
    // TC-cold blocked but the TCSS answers all ones: the modular bit cannot be read.
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.r.poke(0x1638A0, 0xFFFFFFFFu);
    CHECK(r.tc.connect(0, 4) == TcStatus::DeviceNotAnswering);
    CHECK(r.power.total() == 0);
  }
}

// ADL-P: DDI power domain, DDI_BUF_CTL ownership, TCSS_DDI_STATUS ready, then TC-cold by the AUX_USBC domain.
void test_adlp() {
  {
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(1, kTcLiveDpAlt);
    r.m.set_lane_assignment(1, 0x3);   // FIA1 index 1
    r.m.set_pin(1, PinAssignment::D);
    r.m.ready_on_ownership = true;
    CHECK(r.tc.connect(1, 2) == TcStatus::Ok);
    CHECK((r.m.r.peek(0x64400) & (1u << 6)) != 0);
    CHECK(r.power.count(D::PortDdiLanesTc2) == 1 && r.power.count(D::AuxUsbc2) == 1 && r.power.total() == 2);
    CHECK(r.power.order.size() == 2 && r.power.order[0] == D::PortDdiLanesTc2 && r.power.order[1] == D::AuxUsbc2);
    CHECK(r.tc.max_lanes(1) == 2 && r.tc.pin_assignment(1) == PinAssignment::D);
    CHECK(r.tc.set_main_link_lanes(1, 2, false) == TcStatus::Ok);
    CHECK(r.m.r.peek(0x1638C0) == (0x3u << 4));
    CHECK(r.tc.disconnect(1) == TcStatus::Ok);
    CHECK((r.m.r.peek(0x64400) & (1u << 6)) == 0 && r.power.total() == 0);
  }
  {
    // The PHY never reports ready: 500 ms of 1 ms polls, then everything is undone.
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_lane_assignment(0, 0xF);
    const uint64_t start = r.m.time.now_us();
    CHECK(r.tc.connect(0, 4) == TcStatus::PhyNotReady);
    CHECK(r.m.time.now_us() - start >= 500'000 && r.m.time.now_us() - start < 510'000);
    CHECK((r.m.r.peek(0x64300) & (1u << 6)) == 0 && r.power.total() == 0);
  }
  {
    // The DDI domain fails: nothing written.
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.power.fail = D::PortDdiLanesTc1;
    r.m.r.clear_log();
    CHECK(r.tc.connect(0, 4) == TcStatus::PowerDomainFailed);
    CHECK(r.m.r.write_count() == 0 && r.power.total() == 0);
  }
  {
    // TC-cold fails after ownership: ownership and the DDI domain are given back.
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.ready_on_ownership = true;
    r.power.fail = D::AuxUsbc1;
    CHECK(r.tc.connect(0, 4) == TcStatus::TcColdBlockFailed);
    CHECK((r.m.r.peek(0x64300) & (1u << 6)) == 0 && r.power.total() == 0);
  }
  {
    // TBT on ADL-P: TC_COLD_OFF, no DDI domain.
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(2, kTcLiveTbt);
    CHECK(r.tc.connect(2, 4) == TcStatus::Ok);
    CHECK(r.power.count(D::TcColdOff) == 1 && r.power.total() == 1);
    CHECK(r.tc.disconnect(2) == TcStatus::Ok && r.power.total() == 0);
  }
  {
    // Legacy on ADL-P: SDEISR live, the AUX_USBC domain, four lanes, reversal in DFLEXDPMLE1.
    Rig r(alder_lake_p(), PchType::Adp);
    r.tc.set_vbt_legacy(3, true);
    r.m.set_live(3, kTcLiveLegacy);
    r.m.ready_on_ownership = true;
    CHECK(r.tc.connect(3, 4) == TcStatus::Ok);
    CHECK(r.tc.mode(3) == TcMode::Legacy && r.power.count(D::AuxUsbc4) == 1 && r.power.count(D::PortDdiLanesTc4) == 1);
    CHECK(r.tc.set_main_link_lanes(3, 2, true) == TcStatus::Ok);
    CHECK(r.m.r.peek(0x16E8C0) == (0xCu << 4));
  }
}

// Version 14+: TC-cold, TCSS power request, PHY ready, power state, ownership in PORT_BUF_CTL1; lanes from the pin assignment.
void test_xelpdp() {
  {
    Rig r(meteor_lake(), PchType::Mtl);
    r.m.set_live(1, kTcLiveDpAlt);
    r.m.set_pin(1, PinAssignment::D);
    const uint32_t ctl1 = 0x16F400;
    CHECK(r.tc.connect(1, 4) == TcStatus::NotEnoughLanes);
    CHECK((r.m.r.peek(ctl1) & 0x70u) == 0 && r.power.total() == 0);
    CHECK(r.tc.connect(1, 2) == TcStatus::Ok);
    CHECK((r.m.r.peek(ctl1) & 0x70u) == 0x70u);
    CHECK(r.power.count(D::TcColdOff) == 1);
    CHECK(r.tc.max_lanes(1) == 2 && r.tc.pin_assignment(1) == PinAssignment::D);
    r.m.r.clear_log();
    CHECK(r.tc.set_main_link_lanes(1, 2, false) == TcStatus::Ok);
    CHECK(r.m.r.write_count() == 0);
    CHECK(r.tc.disconnect(1) == TcStatus::Ok);
    CHECK((r.m.r.peek(ctl1) & 0x70u) == 0 && r.power.total() == 0);
  }
  {
    // The power state never follows: 5 ms, then the request is dropped.
    Rig r(meteor_lake(), PchType::Mtl);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_pin(0, PinAssignment::C);
    r.m.power_state_stuck = true;
    CHECK(r.tc.connect(0, 4) == TcStatus::TcssPowerTimeout);
    CHECK((r.m.r.peek(0x16F200) & 0x60u) == 0 && r.power.total() == 0);
  }
  {
    // The PHY never becomes ready.
    Rig r(meteor_lake(), PchType::Mtl);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.ready_on_power = false;
    CHECK(r.tc.connect(0, 4) == TcStatus::PhyNotReady);
    CHECK((r.m.r.peek(0x16F200) & 0x60u) == 0 && r.power.total() == 0);
  }
  {
    // Version 20 reads the pin assignment in TCSS_DDI_STATUS.
    Rig r(lunar_lake(), PchType::Lnl);
    r.m.set_live(2, kTcLiveDpAlt);
    r.m.set_pin(2, PinAssignment::E);
    CHECK(r.tc.connect(2, 4) == TcStatus::Ok);
    CHECK(((r.m.r.peek(0x161508) >> 25) & 0xFu) == 5);
    CHECK(r.m.r.peek(0x163880) == 0);
    CHECK(r.tc.pin_assignment(2) == PinAssignment::E && r.tc.max_lanes(2) == 4);
  }
  {
    // Legacy on 14+: four lanes whatever the pin assignment.
    Rig r(meteor_lake(), PchType::Mtl);
    r.tc.set_vbt_legacy(3, true);
    r.m.set_live(3, kTcLiveLegacy);
    CHECK(r.tc.connect(3, 4) == TcStatus::Ok);
    CHECK(r.tc.mode(3) == TcMode::Legacy && r.tc.max_lanes(3) == 4);
  }
}

// Version 30: the TCSS display mailbox before the power request, and its release after.
void test_mailbox() {
  {
    Rig r(panther_lake(), PchType::Lnl);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_pin(0, PinAssignment::C);
    CHECK(r.tc.connect(0, 4) == TcStatus::Ok);
    CHECK(r.m.mailbox_data.size() == 1 && r.m.mailbox_data[0] == 1);
    CHECK(r.m.mailbox_commands.size() == 1 && r.m.mailbox_commands[0] == 0x80000001u);
    CHECK(r.tc.disconnect(0) == TcStatus::Ok);
    CHECK(r.m.mailbox_data.size() == 2 && r.m.mailbox_data[1] == 0);
  }
  {
    Rig r(panther_lake(), PchType::Lnl);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.mailbox_stuck = true;
    const uint64_t start = r.m.time.now_us();
    CHECK(r.tc.connect(0, 4) == TcStatus::MailboxTimeout);
    CHECK(r.m.time.now_us() - start >= 10'000);
    CHECK(r.m.mailbox_commands.empty() && (r.m.r.peek(0x16F200) & 0x60u) == 0 && r.power.total() == 0);
  }
}

void test_readout() {
  {
    // Ice Lake: owned with DP-alt live -> DP-alt; the lanes as configured.
    Rig r(ice_lake(), PchType::Icp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.set_ready(0, true);
    r.m.r.poke(0x163894, 1u);
    r.m.set_lane_assignment(0, 0x3);
    r.m.set_pin(0, PinAssignment::D);
    r.m.r.clear_log();
    CHECK(r.tc.readout(0) == TcStatus::Ok);
    CHECK(r.m.r.write_count() == 0);
    CHECK(r.tc.mode(0) == TcMode::DpAlt && r.tc.max_lanes(0) == 2 && r.tc.pin_assignment(0) == PinAssignment::D);
    CHECK(r.tc.readout(0) == TcStatus::AlreadyConnected);
    // Not owned with TBT live -> TBT; legacy port with nothing live -> disconnected; non-legacy with nothing -> TBT.
    r.m.set_live(1, kTcLiveTbt);
    CHECK(r.tc.readout(1) == TcStatus::Ok && r.tc.mode(1) == TcMode::Tbt);
    r.tc.set_vbt_legacy(2, true);
    CHECK(r.tc.readout(2) == TcStatus::Ok && r.tc.mode(2) == TcMode::Disconnected);
    CHECK(r.tc.readout(3) == TcStatus::Ok && r.tc.mode(3) == TcMode::Tbt);
    // Owned, nothing live: legacy for a legacy port.
    r.m.set_ready(2, true);
    r.m.r.poke_bits(0x163894, 1u << 2);
    CHECK(r.tc.readout(2) == TcStatus::Ok && r.tc.mode(2) == TcMode::Legacy && r.tc.max_lanes(2) == 4);
    CHECK(r.power.count(D::AuxE) == 1);
    // Ready but not owned with DP-alt live (the firmware never took it): TBT, as 12.7 says.
  }
  {
    // The legacy flag contradicted by a single live bit is flipped.
    Rig r(ice_lake(), PchType::Icp);
    r.tc.set_vbt_legacy(1, true);
    r.m.set_live(1, kTcLiveDpAlt);
    CHECK(r.tc.readout(1) == TcStatus::Ok);
    CHECK(!r.tc.legacy(1) && r.tc.mode(1) == TcMode::Tbt);
    r.m.set_live(2, kTcLiveLegacy);
    CHECK(r.tc.readout(2) == TcStatus::Ok && r.tc.legacy(2) && r.tc.mode(2) == TcMode::Disconnected);
    // Two live bits: no change.
    r.tc.set_vbt_legacy(3, true);
    CHECK(!r.tc.fix_legacy_flag(3, kTcLiveDpAlt | kTcLiveTbt) && r.tc.legacy(3));
    CHECK(r.tc.fix_legacy_flag(3, kTcLiveTbt) && !r.tc.legacy(3));
    CHECK(!r.tc.fix_legacy_flag(3, kTcLiveTbt));
  }
  {
    // ADL-P owned: the DDI domain and the AUX_USBC block are taken over, and disconnect balances them.
    Rig r(alder_lake_p(), PchType::Adp);
    r.m.set_live(0, kTcLiveDpAlt);
    r.m.r.poke(0x161500, 1u << 2);
    r.m.r.poke(0x64300, 1u << 6);
    r.m.set_lane_assignment(0, 0xF);
    r.m.set_pin(0, PinAssignment::C);
    CHECK(r.tc.readout(0) == TcStatus::Ok);
    CHECK(r.tc.mode(0) == TcMode::DpAlt && r.tc.max_lanes(0) == 4);
    CHECK(r.power.count(D::PortDdiLanesTc1) == 1 && r.power.count(D::AuxUsbc1) == 1 && r.power.total() == 2);
    CHECK(r.tc.disconnect(0) == TcStatus::Ok);
    CHECK(r.power.total() == 0 && (r.m.r.peek(0x64300) & (1u << 6)) == 0);
  }
  {
    // 14+: a pin assignment with no lanes is read out as 4; version 20 needs only ownership.
    Rig r(lunar_lake(), PchType::Lnl);
    r.m.set_live(1, kTcLiveDpAlt);
    r.m.r.poke(0x16F400, 1u << 6 | 1u << 5 | 1u << 4);
    CHECK(r.tc.readout(1) == TcStatus::Ok);
    CHECK(r.tc.mode(1) == TcMode::DpAlt && r.tc.max_lanes(1) == 4 && r.tc.pin_assignment(1) == PinAssignment::None);
    CHECK(r.power.count(D::TcColdOff) == 1);
    CHECK(r.tc.disconnect(1) == TcStatus::Ok && (r.m.r.peek(0x16F400) & 0x70u) == 0 && r.power.total() == 0);
  }
  {
    // Meteor Lake (below 20): owned but not ready -> not owned -> TBT for a DP-alt live port.
    Rig r(meteor_lake(), PchType::Mtl);
    r.m.set_live(1, kTcLiveDpAlt);
    r.m.r.poke(0x16F400, 1u << 6);
    CHECK(r.tc.readout(1) == TcStatus::Ok && r.tc.mode(1) == TcMode::Tbt);
  }
  {
    // TC-cold cannot be blocked for the reads.
    Rig r(tiger_lake(), PchType::Tgp);
    r.power.fail = D::TcColdOff;
    CHECK(r.tc.readout(0) == TcStatus::TcColdBlockFailed && r.tc.mode(0) == TcMode::Disconnected);
  }
  {
    // A TCSS that answers all ones.
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.r.poke(0x1638A0, 0);
    r.m.r.poke(0x163890, 0xFFFFFFFFu);
    CHECK(r.tc.readout(0) == TcStatus::DeviceNotAnswering && r.tc.mode(0) == TcMode::Disconnected);
    CHECK(r.power.total() == 0);
  }
  {
    // PLL agreement.
    Rig r(tiger_lake(), PchType::Tgp);
    r.m.set_live(0, kTcLiveTbt);
    CHECK(r.tc.readout(0) == TcStatus::Ok && r.tc.mode(0) == TcMode::Tbt);
    CHECK(!r.tc.readout_needs_reset(0, true, true));
    CHECK(r.tc.readout_needs_reset(0, true, false));
    CHECK(!r.tc.readout_needs_reset(0, false, false));
    r.tc.set_vbt_legacy(1, true);
    CHECK(r.tc.readout(1) == TcStatus::Ok && r.tc.mode(1) == TcMode::Disconnected);
    CHECK(r.tc.readout_needs_reset(1, true, false) && r.tc.readout_needs_reset(1, true, true));
  }
}

struct Outputs final : ITcOutputs {
  IntelDisplaySklTypeC* tc = nullptr;
  bool ok = true, drop = true;
  uint32_t calls = 0;
  bool disable_outputs(uint8_t port) override {
    ++calls;
    if (!ok) return false;
    while (drop && tc->links(port) != 0) tc->link_put(port);
    return true;
  }
};

void test_links_and_reset() {
  Rig r(tiger_lake(), PchType::Tgp);
  r.m.set_live(0, kTcLiveDpAlt);
  r.m.set_ready(0, true);
  r.m.set_lane_assignment(0, 0xF);
  r.m.set_pin(0, PinAssignment::C);
  CHECK(!r.tc.link_get(0));   // not connected
  CHECK(r.tc.connect(0, 4) == TcStatus::Ok);
  CHECK(r.tc.link_get(0) && r.tc.link_get(0) && r.tc.links(0) == 2);
  CHECK(r.tc.disconnect(0) == TcStatus::PortInUse && r.tc.mode(0) == TcMode::DpAlt);
  CHECK(!r.tc.needs_link_reset(0));
  // The dock switched to TBT.
  r.m.set_live(0, kTcLiveTbt);
  CHECK(r.tc.needs_link_reset(0));
  Outputs outputs;
  outputs.tc = &r.tc;
  outputs.ok = false;
  CHECK(r.tc.reset_link(0, 4, outputs) == TcStatus::OutputsFailed && r.tc.mode(0) == TcMode::DpAlt);
  outputs.ok = true;
  outputs.drop = false;
  CHECK(r.tc.reset_link(0, 4, outputs) == TcStatus::PortInUse && r.tc.mode(0) == TcMode::DpAlt);
  outputs.drop = true;
  CHECK(r.tc.reset_link(0, 4, outputs) == TcStatus::Ok);
  CHECK(r.tc.mode(0) == TcMode::Tbt && r.tc.links(0) == 0 && r.m.r.peek(0x163894) == 0);
  CHECK(r.power.count(D::TcColdOff) == 1);
  CHECK(!r.tc.needs_link_reset(0));   // not DP-alt any more
  r.tc.link_put(0);                   // no link: ignored
  CHECK(r.tc.links(0) == 0);
  CHECK(r.tc.disconnect(0) == TcStatus::Ok && r.power.total() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_ports_and_fia();
  test_live_status();
  test_icl_dp_alt();
  test_icl_legacy();
  test_icl_failures();
  test_tgl();
  test_adlp();
  test_xelpdp();
  test_mailbox();
  test_readout();
  test_links_and_reset();
  if (g_failed) {
    printf("IntelDisplaySklTypeCTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklTypeCTest: all passed\n");
  return 0;
}
