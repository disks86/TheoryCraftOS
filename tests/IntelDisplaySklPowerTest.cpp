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

// Power wells (document 15.1, the PowerWells companion) and DC states (15.2) against FakeIntelDisplaySklPower: the generated tables,
// exact request/state sequences per well kind, fuse waits, every timeout and its roll-back, other requesters, BIOS take-over,
// sanitize, TC-cold through pcode, AUX wells of every generation, PICA, the DC_STATE_EN rewrite loop, DC5/DC6/DC3CO/DC9 sequences and
// their preconditions, the delayed re-allow of the DC-off well, the target choice, and a device that answers all-ones.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklPower;
using drivertest::RegisterModel;
using power::Domain;
using power::WellId;
using power::WellKind;
using Pw = IntelDisplaySklPowerWells;
using Dc = IntelDisplaySklDcStates;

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

struct Hooks final : IPowerWellHooks, IDcStateHooks {
  std::vector<uint8_t> restored, reset;
  uint32_t vga = 0;
  std::vector<int> dpio;         // phy * 2 + on
  bool dpio_ok = true;
  bool dpio_on[3] = {};
  bool edp_on_aux[9] = {};
  bool legacy[6] = {};
  bool verify_ok = true;
  uint32_t verified = 0;
  std::vector<bool> psr;
  uint32_t pps_reset = 0, pps_unlocked = 0;

  void pipe_interrupts_restore(uint8_t mask) override { restored.push_back(mask); }
  void pipe_interrupts_reset(uint8_t mask) override { reset.push_back(mask); }
  void vga_disable() override { ++vga; }
  bool dpio_common_power(uint8_t phy, bool on) override {
    dpio.push_back(phy * 2 + on);
    if (dpio_ok && phy < 3) dpio_on[phy] = on;
    return dpio_ok;
  }
  bool dpio_common_enabled(uint8_t phy) override { return phy < 3 && dpio_on[phy]; }
  bool aux_drives_edp(uint8_t aux) override { return aux < 9 && edp_on_aux[aux]; }
  bool tc_port_legacy(uint8_t tc) override { return tc < 6 && legacy[tc]; }
  bool verify_after_dc_exit() override {
    ++verified;
    return verify_ok;
  }
  void psr_dc_possible(bool possible) override { psr.push_back(possible); }
  void pps_reset_all() override { ++pps_reset; }
  void pps_unlock() override { ++pps_unlocked; }
};

// Everything one platform needs, wired as the display core will wire it.
struct Rig {
  FakeIntelDisplaySklPower hw;
  FakeDriverTime time;
  DisplayInfo info;
  Hooks hooks;
  IntelDisplaySklPcode pcode{hw.r, time};
  IntelDisplaySklDekel dekel{hw.r};
  IntelDisplaySklWakelock wakelock;
  Dc dc;
  Pw wells;
  Rig(uint16_t id, uint8_t version, uint8_t release = 0, bool use_wakelock = false)
      : info(info_for(id, version, release)),
        wakelock(hw.r, time, use_wakelock),
        dc(hw.r, time, info, wakelock, hooks, dc_caps(info).default_level),
        wells(hw.r, time, info, pcode, dekel, dc, hooks) {}
  int idx(const char* name) const {
    const int i = wells.find(name);
    CHECK(i >= 0);
    return i;
  }
};

constexpr uint32_t req(uint32_t i) { return 2u << (2 * i); }
constexpr uint32_t st(uint32_t i) { return 1u << (2 * i); }

// ---------------------------------------------------------------- tables

void test_tables() {
  using L = power::WellList;
  CHECK(well_list_of(info_for(0x1916, 9)) == L::Skl);
  CHECK(well_list_of(info_for(0x5A84, 9)) == L::Bxt);
  CHECK(well_list_of(info_for(0x8A52, 11)) == L::Icl);
  CHECK(well_list_of(info_for(0x9A49, 12)) == L::Tgl);
  CHECK(well_list_of(info_for(0x56A0, 13)) == L::Xehpd);
  CHECK(well_list_of(info_for(0x7D41, 14)) == L::Xelpdp);
  CHECK(well_list_of(info_for(0xFD80, 30, 2)) == L::Wcl);
  CHECK(well_list_of(info_for(0xD750, 35)) == L::Xe3plpd);
  for (uint8_t l = 0; l <= uint8_t(L::Xe3plpd); ++l) {
    const auto wells = power::wells_of(L(l));
    CHECK(wells.size() >= 4 && wells.size() <= Pw::kMaxWells);
    CHECK(wells[0].kind == WellKind::AlwaysOn);
    CHECK(wells[1].id == WellId::Pw1 && (wells[1].flags & power::kFlagHasFuses) && (wells[1].flags & power::kFlagAlwaysOn));
    CHECK(wells[2].id == WellId::MiscIo || wells[2].id == WellId::DcOff);
    for (const auto& w : wells) {
      const bool indexed = w.kind == WellKind::Hsw || w.kind == WellKind::IclAux || w.kind == WellKind::IclDdi;
      CHECK(indexed == (w.index != power::kNoIndex));
      if (indexed) CHECK(w.index < 16);
    }
  }
  // The companion's indices agree with the register header's constants.
  const auto skl = power::wells_of(L::Skl);
  CHECK(skl[1].index == reg::kSklPwCtlIdxPw1 && skl[4].id == WellId::Pw2 && skl[4].index == reg::kSklPwCtlIdxPw2);
  CHECK(skl[4].irq_pipes == 0x6);
  const auto tgl = power::wells_of(L::Tgl);
  bool tbt6 = false, pw5 = false;
  for (const auto& w : tgl) {
    if (w.kind == WellKind::IclAux && (w.flags & power::kFlagTcTbt) && w.index == reg::kTglPwCtlIdxAuxTbt6) tbt6 = true;
    if (w.kind == WellKind::Hsw && w.index == reg::kTglPwCtlIdxPw5 && w.irq_pipes == 0x8) pw5 = true;
  }
  CHECK(tbt6 && pw5);
  const auto xelpd = power::wells_of(L::Xelpd);
  bool usbc_timeout = false;
  for (const auto& w : xelpd) usbc_timeout |= w.enable_timeout_ms == 500 && (w.flags & power::kFlagFixedEnableDelay);
  CHECK(usbc_timeout);
  // Domain sets.
  Rig skl_rig(0x1916, 9);
  CHECK(skl_rig.wells.domain_switched(Domain::PipeB));
  CHECK(!skl_rig.wells.domain_switched(Domain::PipeA));   // always-on on Skylake
  CHECK(power::kDomainCount <= 128);
}

// ---------------------------------------------------------------- main wells

void test_skylake_pw2_get_put() {
  Rig rig(0x1916, 9);
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::Ok);
  // DC off needed no write (DC states were off); PW2: request bit 31 in DRIVER; state; fuse PG2.
  CHECK(rig.hw.r.wrote_exactly({{Pw::kMainDriver, req(15)}}));
  CHECK(rig.hw.state(0, 15));
  CHECK(rig.hooks.restored == std::vector<uint8_t>{0x6});
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 1);
  CHECK(rig.wells.users(uint32_t(rig.idx("DC_off"))) == 1);
  // A second user of another domain on the same wells: nothing written.
  CHECK(rig.wells.get(Domain::AudioMmio) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.write_count() == 1);
  CHECK(rig.wells.put(Domain::AudioMmio) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.write_count() == 1);
  CHECK(rig.wells.put(Domain::PipeB) == PowerWellStatus::Ok);
  CHECK(rig.hooks.reset == std::vector<uint8_t>{0x6});
  CHECK(!rig.hw.state(0, 15));
  CHECK((rig.hw.request(0, 1) & req(15)) == 0);
  // DC off: no DMC yet, so no re-allow is scheduled.
  CHECK(!rig.dc.allow_pending());
  // Unbalanced put: nothing happens.
  CHECK(rig.wells.put(Domain::PipeB) == PowerWellStatus::Ok);
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 0);
}

void test_state_timeout_rolls_back() {
  Rig rig(0x1916, 9);
  rig.hw.stuck[0] = 1u << 15;
  const uint64_t before = rig.time.now_us();
  CHECK(rig.wells.get(Domain::PipeC) == PowerWellStatus::Timeout);
  CHECK(rig.time.now_us() - before >= Pw::kStateTimeoutUs);
  CHECK((rig.hw.request(0, 1) & req(15)) == 0);   // request withdrawn
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 0);
  CHECK(rig.wells.users(uint32_t(rig.idx("DC_off"))) == 0);
  CHECK(rig.hooks.restored.empty());
}

void test_fuse_waits() {
  // PW2's own fuses missing: FuseTimeout, request withdrawn.
  {
    Rig rig(0x1916, 9);
    rig.hw.fuses_missing = 1u << 2;
    CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::FuseTimeout);
    CHECK((rig.hw.request(0, 1) & req(15)) == 0);
  }
  // PW1 waits for PG0 before requesting: nothing requested when PG0 never distributes.
  {
    Rig rig(0x1916, 9);
    rig.hw.fuses_missing = 1u << 0;
    rig.hw.r.clear_log();
    CHECK(rig.wells.enable_well(uint32_t(rig.idx("PW_1"))) == PowerWellStatus::FuseTimeout);
    CHECK(rig.hw.r.write_count() == 0);
  }
  // PW1 on Tiger Lake: index 0, PG1 = bit 26; ADL-P sets DISABLE_FLR_SRC first (Wa_16013190616).
  {
    Rig rig(0x46A6, 13);
    CHECK(rig.info.platform == Platform::AlderLakeP);
    rig.hw.r.clear_log();
    CHECK(rig.wells.enable_well(uint32_t(rig.idx("PW_1"))) == PowerWellStatus::Ok);
    CHECK(rig.hw.r.wrote_exactly({{reg::kGen8ChickenDcpr1, reg::kDisableFlrSrc.mask()}, {Pw::kMainDriver, req(0)}}));
    // PW_A (index 5) waits for its power gate 6 (bit 21).
    rig.hw.fuses_missing = 1u << 6;
    CHECK(rig.wells.get(Domain::PipeA) == PowerWellStatus::FuseTimeout);
    rig.hw.fuses_missing = 0;
    CHECK(rig.wells.get(Domain::PipeA) == PowerWellStatus::Ok);
    CHECK(rig.hooks.restored.back() == 0x1);
  }
  {
    Rig rig(0x9A49, 12);
    rig.hw.r.clear_log();
    CHECK(rig.wells.enable_well(uint32_t(rig.idx("PW_1"))) == PowerWellStatus::Ok);
    CHECK(rig.hw.r.wrote_exactly({{Pw::kMainDriver, req(0)}}));
  }
}

void test_other_requesters() {
  Rig rig(0x1916, 9);
  CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::Ok);
  for (uint32_t requester : {0u, 2u, 3u}) {
    rig.hw.foreign_request(0, requester, 15, true);
    const uint64_t delays = rig.time.delay_count();
    CHECK(rig.wells.put(Domain::PipeB) == PowerWellStatus::Ok);
    CHECK(rig.time.delay_count() == delays);   // nothing waited for
    CHECK(rig.hw.state(0, 15));                // still on
    rig.hw.foreign_request(0, requester, 15, false);
    CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::Ok);
  }
  // A well that does not go off: Timeout from put, the count still drops.
  rig.hw.stuck_on[0] = 1u << 15;
  CHECK(rig.wells.put(Domain::PipeB) == PowerWellStatus::Timeout);
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 0);
}

void test_takeover_and_sanitize() {
  Rig rig(0x8A52, 11);
  rig.hw.foreign_request(0, 0, 1, true);   // BIOS: PW_2
  rig.hw.foreign_request(1, 0, 0, true);   // BIOS: AUX_A
  rig.hw.foreign_request(2, 0, 4, true);   // BIOS: DDI_IO_E
  rig.wells.take_over_bios_requests();
  CHECK(rig.hw.request(0, 0) == 0 && (rig.hw.request(0, 1) & req(1)));
  CHECK((rig.hw.request(1, 0) & req(0)) == 0 && (rig.hw.request(1, 1) & req(0)));
  CHECK((rig.hw.request(2, 0) & req(4)) == 0 && (rig.hw.request(2, 1) & req(4)));
  CHECK(rig.wells.hardware_enabled(uint32_t(rig.idx("PW_2"))));
  CHECK(rig.wells.hardware_enabled(uint32_t(rig.idx("DDI_IO_E"))));
  // Sanitize: nobody uses them, so they go off (AUX_A: the lane enable is cleared first on Ice Lake).
  CHECK(rig.wells.sanitize() == PowerWellStatus::Ok);
  CHECK((rig.hw.request(0, 1) & req(1)) == 0);
  CHECK((rig.hw.request(1, 1) & req(0)) == 0);
  CHECK((rig.hw.request(2, 1) & req(4)) == 0);
  CHECK(!rig.wells.hardware_enabled(uint32_t(rig.idx("PW_2"))));
  // PW_1 is always-on: never sanitized.
  CHECK(rig.wells.enable_well(uint32_t(rig.idx("PW_1"))) == PowerWellStatus::Ok);
  CHECK(rig.wells.sanitize() == PowerWellStatus::Ok);
  CHECK(rig.wells.hardware_enabled(uint32_t(rig.idx("PW_1"))));
  // A well in use stays.
  CHECK(rig.wells.get(Domain::PortDdiIoB) == PowerWellStatus::Ok);
  CHECK(rig.wells.sanitize() == PowerWellStatus::Ok);
  CHECK(rig.wells.hardware_enabled(uint32_t(rig.idx("DDI_IO_B"))));
}

void test_skylake_pw1_bios_counts() {
  Rig rig(0x1916, 9);
  const uint32_t pw1 = uint32_t(rig.idx("PW_1"));
  CHECK(!rig.wells.hardware_enabled(pw1));
  rig.hw.foreign_request(0, 0, 14, true);   // the DMC set the BIOS request on DC exit
  // State comes on (any requester) and the BIOS request counts as on for PW1 on Skylake.
  CHECK(rig.wells.hardware_enabled(pw1));
  Rig icl(0x8A52, 11);
  icl.hw.foreign_request(0, 0, 0, true);
  CHECK(!icl.wells.hardware_enabled(uint32_t(icl.idx("PW_1"))));
}

// ---------------------------------------------------------------- AUX wells

void test_icelake_combo_aux() {
  Rig rig(0x8A52, 11);
  const uint32_t cl_a = phy::IclPortClDw12(kPhyA), tx_a = phy::IclPortTxDw6Aux(kPhyA);
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::AuxA) == PowerWellStatus::Ok);
  // DC off first (no write), then AUX_A: request, lane enable, state, Wa #1178 (not eDP).
  CHECK(rig.hw.r.wrote_exactly({{Pw::kAuxDriver, req(0)}, {cl_a, phy::kIclLaneEnableAux.mask()},
                                {tx_a, phy::kOFuncOvrdEn.mask() | phy::kOLdoBypassCri.mask()}}));
  rig.hw.r.clear_log();
  CHECK(rig.wells.put(Domain::AuxA) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.wrote_in_order({{cl_a, 0}, {Pw::kAuxDriver, st(0)}}));   // (the state bit is still set when the request is cleared)
  // eDP on AUX B: no Wa #1178.
  rig.hooks.edp_on_aux[1] = true;
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::AuxB) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.writes_to(phy::IclPortTxDw6Aux(kPhyB)).empty());
  // Timeout: lane and request withdrawn.
  rig.hw.stuck[1] = 1u << 0;
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::AuxA) == PowerWellStatus::Timeout);
  CHECK(rig.hw.r.peek(cl_a) == 0 && (rig.hw.request(1, 1) & req(0)) == 0);
}

void test_icelake_type_c_aux() {
  Rig rig(0x8A52, 11);
  // AUX_C is Type-C (TC1) on Ice Lake. Legacy: TC-cold exit through pcode, then a tolerated timeout.
  rig.hooks.legacy[0] = true;
  rig.hw.stuck[1] = 1u << 2;
  rig.hw.r.poke(reg::DpAuxChCtl(2), reg::kDpAuxChCtlTbtIo.mask() | 0x55);
  CHECK(rig.wells.get(Domain::AuxC) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.peek(reg::DpAuxChCtl(2)) == 0x55);   // TBT_IO cleared, the rest kept
  CHECK(rig.hw.pcode_commands.size() == 1 && rig.hw.pcode_commands[0] == pcode::kExitTcCold);
  CHECK(rig.wells.tc_cold_exit_failures() == 0);
  CHECK(rig.wells.put(Domain::AuxC) == PowerWellStatus::Ok);   // its state never came on, so it is off at once
  // Exit failing every time: 3 tries, counted, the well is still requested.
  rig.hw.stuck[1] = 0;
  rig.hw.exit_tc_cold_error = 1;
  rig.hw.pcode_commands.clear();
  CHECK(rig.wells.get(Domain::AuxC) == PowerWellStatus::Ok);
  CHECK(rig.hw.pcode_commands.size() == 3);
  CHECK(rig.wells.tc_cold_exit_failures() == 1);
  CHECK(rig.wells.put(Domain::AuxC) == PowerWellStatus::Ok);
  // Not legacy: no pcode, and a stuck state is a real timeout.
  rig.hooks.legacy[0] = false;
  rig.hw.pcode_commands.clear();
  rig.hw.stuck[1] = 1u << 2;
  CHECK(rig.wells.get(Domain::AuxC) == PowerWellStatus::Timeout);
  CHECK(rig.hw.pcode_commands.empty());
  CHECK((rig.hw.request(1, 1) & req(2)) == 0);
  // TBT1 (index 8): TBT_IO set on AUX C, a timeout is expected.
  rig.hw.stuck[1] = 1u << 8;
  CHECK(rig.wells.get(Domain::AuxTbt1) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.peek(reg::DpAuxChCtl(2)) & reg::kDpAuxChCtlTbtIo.mask());
}

void test_tigerlake_tc_aux_and_tc_cold() {
  Rig rig(0x9A49, 12);
  rig.hw.tc_cold_reply = 0;
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::AuxUsbc1) == PowerWellStatus::Ok);
  // Wells serving AUX_USBC1 in order: DC_off, PW_2, PW_3, TC_cold_off, AUX_USBC1.
  CHECK(rig.hw.pcode_commands.size() == 1 && rig.hw.pcode_commands[0] == pcode::kTcCold);
  CHECK(rig.hw.r.peek(FakeIntelDisplaySklPower::kData0) == 0);   // block request
  CHECK(rig.hw.r.wrote_in_order({{Pw::kMainDriver, req(1)}, {Pw::kMainDriver, req(1) | st(1) | req(2)}, {reg::DpAuxChCtl(3), 0},
                                 {Pw::kAuxDriver, req(3)}}));
  CHECK(rig.wells.dekel_not_ready() == 0);
  // The Dekel microcontroller never healthy: a warning, the well is on.
  rig.hw.dekel_unhealthy = true;
  CHECK(rig.wells.get(Domain::AuxUsbc2) == PowerWellStatus::Ok);
  CHECK(rig.wells.dekel_not_ready() == 1);
  CHECK(rig.wells.put(Domain::AuxUsbc2) == PowerWellStatus::Ok);
  rig.hw.pcode_commands.clear();
  CHECK(rig.wells.put(Domain::AuxUsbc1) == PowerWellStatus::Ok);
  CHECK(rig.hw.pcode_commands.size() == 1 && rig.hw.r.writes_to(FakeIntelDisplaySklPower::kData0).back() == 1);   // unblock
  // Block refused (exit failed): 3 tries 1 ms apart, then PcodeFailed and everything before it undone.
  rig.hw.tc_cold_reply = 1;
  rig.hw.pcode_commands.clear();
  const uint64_t before = rig.time.now_us();
  CHECK(rig.wells.get(Domain::AuxUsbc1) == PowerWellStatus::PcodeFailed);
  CHECK(rig.hw.pcode_commands.size() == 3);
  CHECK(rig.time.now_us() - before >= 2 * Pw::kTcColdRetryUs);
  CHECK((rig.hw.request(0, 1) & (req(1) | req(2))) == 0);
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_3"))) == 0);
  // A pcode error code also fails.
  rig.hw.tc_cold_reply = 0;
  rig.hw.pcode_error = 1;
  CHECK(rig.wells.get(Domain::TcColdOff) == PowerWellStatus::PcodeFailed);
}

void test_fixed_delay_wells() {
  Rig rig(0x46A6, 13);
  // AUX_A on ADL-P: fixed delay, no poll (even with a stuck state).
  rig.hw.stuck[1] = 1u << 0;
  const uint64_t delays = rig.time.total_delay_us();
  CHECK(rig.wells.get(Domain::AuxA) == PowerWellStatus::Ok);
  CHECK(rig.time.total_delay_us() - delays == Pw::kFixedEnableDelayUs);
  // AUX_USBC1: Type-C (TC1 = port index 3 = PHY F), TBT_IO cleared, fixed delay, Dekel health checked.
  rig.hw.r.clear_log();
  CHECK(rig.wells.get(Domain::AuxUsbc1) == PowerWellStatus::Ok);
  CHECK(rig.hw.r.wrote_in_order({{reg::DpAuxChCtl(3), 0}, {Pw::kAuxDriver, req(0) | req(3)}}));
}

void test_xelpdp_aux_and_pica() {
  for (uint8_t version : {uint8_t(14), uint8_t(20)}) {
    Rig rig(version == 14 ? 0x7D41 : 0x64A0, version);
    for (uint8_t aux = 0; aux < 6; ++aux) CHECK(rig.wells.xelpdp_aux_ctl(aux) == reg::XelpdpDpAuxChCtl(version, aux));
    CHECK(rig.wells.xelpdp_aux_ctl(6) == 0x16F810u && rig.wells.xelpdp_aux_ctl(9) == reg::kNoRegister);
    const uint32_t ctl = rig.wells.xelpdp_aux_ctl(0);
    rig.hw.r.poke(ctl, 0x123);
    uint64_t delay = rig.time.total_delay_us();
    CHECK(rig.wells.get(Domain::AuxA) == PowerWellStatus::Ok);
    CHECK((rig.hw.r.peek(ctl) & 0x80123u) == 0x80123u);
    CHECK(rig.time.total_delay_us() - delay == Pw::kAuxEnableDelayUs);
    delay = rig.time.total_delay_us();
    CHECK(rig.wells.put(Domain::AuxA) == PowerWellStatus::Ok);
    CHECK((rig.hw.r.peek(ctl) & 0x80000u) == 0 && (rig.hw.r.peek(ctl) & 0x123u) == 0x123u);
    CHECK(rig.time.total_delay_us() - delay == Pw::kAuxDisableDelayUs);
  }
  // Lunar Lake: AUX_USBC1 needs the PICA well first.
  {
    Rig rig(0x64A0, 20);
    rig.hw.r.clear_log();
    CHECK(rig.wells.get(Domain::AuxUsbc1) == PowerWellStatus::Ok);
    CHECK(rig.hw.r.wrote_in_order({{FakeIntelDisplaySklPower::kPica, 1u << 31}, {0x16F210, 1u << 19}}));
    CHECK(rig.wells.put(Domain::AuxUsbc1) == PowerWellStatus::Ok);
    CHECK((rig.hw.r.peek(FakeIntelDisplaySklPower::kPica) & (3u << 30)) == 0);
    rig.hw.pica_stuck = true;
    CHECK(rig.wells.get(Domain::AuxUsbc1) == PowerWellStatus::Timeout);
    CHECK((rig.hw.r.peek(FakeIntelDisplaySklPower::kPica) & (1u << 31)) == 0);
  }
  // Nova Lake (LT PHY): the status bit is polled both ways.
  {
    Rig rig(0xD750, 35);
    CHECK(rig.wells.get(Domain::AuxB) == PowerWellStatus::Ok);
    CHECK(rig.wells.put(Domain::AuxB) == PowerWellStatus::Ok);
    rig.hw.aux_status_stuck = true;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.wells.get(Domain::AuxB) == PowerWellStatus::Timeout);
    CHECK(rig.time.now_us() - before >= Pw::kLtAuxEnableUs);
    CHECK((rig.hw.r.peek(rig.wells.xelpdp_aux_ctl(1)) & (1u << 19)) == 0);
  }
}

void test_broxton_dpio() {
  Rig rig(0x5A84, 9);
  CHECK(rig.info.platform == Platform::Broxton);
  CHECK(rig.wells.get(Domain::AuxA) == PowerWellStatus::Ok);
  CHECK(rig.hooks.dpio == std::vector<int>{1});   // dpio-common-a on
  CHECK(rig.wells.put(Domain::AuxA) == PowerWellStatus::Ok);
  CHECK(rig.hooks.dpio == std::vector<int>({1, 0}));
  rig.hooks.dpio_ok = false;
  CHECK(rig.wells.get(Domain::AuxB) == PowerWellStatus::PhyFailed);
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 0);   // PW_2 (serves AUX_B too) rolled back
  // Sanitize uses the PHY's own state.
  rig.hooks.dpio_ok = true;
  rig.hooks.dpio_on[0] = true;
  CHECK(rig.wells.sanitize() == PowerWellStatus::Ok);
  CHECK(!rig.hooks.dpio_on[0]);
}

void test_dead_device() {
  Rig rig(0x9A49, 12);
  rig.hw.r.set_dead(true);
  CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::DeviceNotAnswering);
  CHECK(rig.wells.users(uint32_t(rig.idx("PW_2"))) == 0);
  CHECK(!rig.wells.hardware_enabled(uint32_t(rig.idx("PW_2"))));
  CHECK(rig.dc.sync() == DcStatus::DeviceNotAnswering);
  CHECK(rig.dc.set_state(0) == DcStatus::DeviceNotAnswering);
}

// ---------------------------------------------------------------- DC states

constexpr uint32_t bit_of(uint32_t value) { return 1u << (4 + value); }

void test_dc_caps() {
  const DisplayInfo skl = info_for(0x1916, 9), bxt = info_for(0x5A84, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12);
  const DisplayInfo dg1 = info_for(0x4905, 12), dg2 = info_for(0x56A0, 13), lnl = info_for(0x64A0, 20), nvl = info_for(0xD750, 35);
  CHECK(dg1.platform == Platform::Dg1);
  CHECK(dc_allowed_mask(skl, dc_caps(skl).default_level) == (bit_of(1) | bit_of(2)));
  CHECK(dc_allowed_mask(bxt, dc_caps(bxt).default_level) == (bit_of(1) | Dc::kDc9));
  CHECK(dc_allowed_mask(icl, dc_caps(icl).default_level) == (bit_of(1) | bit_of(2) | Dc::kDc9));
  CHECK(dc_allowed_mask(tgl, dc_caps(tgl).default_level) == (bit_of(1) | bit_of(2) | bit_of(3) | Dc::kDc9));
  CHECK(dc_allowed_mask(dg1, dc_caps(dg1).default_level) == (bit_of(1) | bit_of(3) | Dc::kDc9));
  CHECK(dc_allowed_mask(dg2, dc_caps(dg2).default_level) == (bit_of(1) | Dc::kDc9));
  CHECK(dc_allowed_mask(lnl, dc_caps(lnl).default_level) == (bit_of(1) | bit_of(2) | Dc::kDc9));
  CHECK(dc_allowed_mask(nvl, dc_caps(nvl).default_level) == (bit_of(1) | bit_of(2) | bit_of(3) | Dc::kDc9));
  CHECK(dc_allowed_mask(skl, 4) == (bit_of(1) | bit_of(2)));   // cut to what the register may hold
  CHECK(dc_allowed_mask(tgl, 0) == Dc::kDc9);
  // Targets.
  CHECK(dc_choose_target(skl, dc_allowed_mask(skl, 2), {}) == DcTarget::Dc6);
  CHECK(dc_choose_target(bxt, dc_allowed_mask(bxt, 1), {}) == DcTarget::Dc5);
  CHECK(dc_choose_target(tgl, dc_allowed_mask(tgl, 0), {}) == DcTarget::None);
  DcTargetInputs in;
  in.active_pipes = 1;
  in.edp = true;
  in.dc3co_trigger = true;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), in) == DcTarget::Dc3co);
  CHECK(dc_choose_target(tgl, dc_allowed_mask(tgl, 4), in) == DcTarget::Dc6);   // never on 12-13
  DcTargetInputs bad = in;
  bad.port = kPortB;   // pipe A with port B
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  bad = in;
  bad.active_pipes = 3;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  bad = in;
  bad.psr2_deep_sleep = true;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  bad = in;
  bad.as_sdp_frame_skip = true;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  bad = in;
  bad.joiner = true;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  bad = in;
  bad.dc3co_trigger = false;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), bad) == DcTarget::Dc6);
  DcTargetInputs b = in;
  b.active_pipes = 2;
  b.pipe = kPipeB;
  b.port = kPortB;
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 4), b) == DcTarget::Dc3co);
  CHECK(dc_choose_target(nvl, dc_allowed_mask(nvl, 2), in) == DcTarget::Dc6);
  CHECK(dc3co_exit_line(10'000) == 21 && dc3co_exit_line(0) == 0 && dc3co_exit_line(14'815) == 15);
}

void test_dc_rewrite_loop() {
  Rig rig(0x1916, 9);
  rig.hw.set_dc_value(1u << 20);   // another writable bit: kept
  CHECK(rig.dc.sync() == DcStatus::Ok && rig.dc.current() == 0);
  rig.hw.r.clear_log();
  CHECK(rig.dc.set_state(2) == DcStatus::Ok);
  CHECK(rig.hw.r.writes_to(reg::kDcStateEn) == std::vector<uint64_t>{(1u << 20) | 2u});
  CHECK(rig.hw.r.read_count(reg::kDcStateEn) == 1 + Dc::kMatchingReads);
  // The DMC overwrites the first three writes: four writes, then six matching reads.
  rig.hw.dc_ignore_writes = 3;
  rig.hw.r.clear_log();
  CHECK(rig.dc.set_state(0) == DcStatus::Ok);
  CHECK(rig.hw.r.writes_to(reg::kDcStateEn).size() == 4);
  CHECK(rig.hw.dc_value() == (1u << 20));
  // Read-only bits do not count as a mismatch.
  rig.hw.dc_readonly = 1u << 29;
  CHECK(rig.dc.set_state(1) == DcStatus::Ok);
  // Never sticks: 1 + 100 writes, then WriteDidNotStick.
  rig.hw.dc_stuck = true;
  rig.hw.r.clear_log();
  CHECK(rig.dc.set_state(0) == DcStatus::WriteDidNotStick);
  CHECK(rig.hw.r.writes_to(reg::kDcStateEn).size() == 1 + Dc::kMaxRewrites);
  CHECK(rig.dc.current() == 1);
  // The DMC changed the register behind the driver: counted.
  rig.hw.dc_stuck = false;
  rig.hw.set_dc_value(2);
  const uint32_t before = rig.dc.mismatches();
  CHECK(rig.dc.set_state(0) == DcStatus::Ok);
  CHECK(rig.dc.mismatches() == before + 1);
}

void test_dc_enable_preconditions() {
  Rig rig(0x1916, 9);
  CHECK(rig.dc.enable_dc6() == DcStatus::DmcNotLoaded);
  rig.dc.set_dmc_loaded(true);
  CHECK(rig.wells.get(Domain::PipeB) == PowerWellStatus::Ok);   // PW2 on
  CHECK(rig.dc.enable_dc5() == DcStatus::PowerGateOn);
  CHECK(rig.wells.put(Domain::PipeB) == PowerWellStatus::Ok);   // schedules the re-allow (17 ms)
  CHECK(rig.dc.allow_pending());
  rig.hw.r.poke(reg::kUtilPinCtl, reg::kUtilPinEnable.mask() | reg::kUtilPinModePwm.mask());
  CHECK(rig.dc.enable_dc6() == DcStatus::UtilityPinPwm);
  CHECK(rig.dc.enable_dc5() == DcStatus::Ok);   // DC5 does not care about the pin
  CHECK(rig.hw.r.peek(reg::kGen8ChickenDcpr1) & reg::kSklSelectAlternateDcExit.mask());   // Wa #1183
  CHECK(rig.dc.enable_dc3co() == DcStatus::NotSupported);
  CHECK(rig.dc.disable() == DcStatus::Ok);
  rig.hw.r.poke(reg::kUtilPinCtl, 0);
  rig.hw.r.clear_log();
  rig.hooks.psr.clear();
  CHECK(rig.dc.enable_dc6() == DcStatus::Ok);
  CHECK(rig.hw.r.wrote_exactly({{reg::kGen8ChickenDcpr1, reg::kSklSelectAlternateDcExit.mask()}, {reg::kDcStateEn, 2}}));
  CHECK(rig.hooks.psr == std::vector<bool>{true});
  // Disable: the restored state is verified.
  const uint32_t verified = rig.hooks.verified;
  CHECK(rig.dc.disable() == DcStatus::Ok);
  CHECK(rig.hooks.verified == verified + 1 && rig.hw.dc_value() == 0 && rig.hooks.psr.back() == false);
  CHECK(rig.dc.enable_dc6() == DcStatus::Ok);
  rig.hooks.verify_ok = false;
  CHECK(rig.dc.disable() == DcStatus::RestoreMismatch);
  // A write that never sticks while enabling: DC states end up off again.
  rig.hooks.verify_ok = true;
  rig.hw.dc_ignore_writes = 1 + Dc::kMaxRewrites;
  CHECK(rig.dc.enable_dc6() == DcStatus::WriteDidNotStick);
  CHECK(rig.hw.dc_value() == 0);
  // Broxton has no DC6.
  Rig bxt(0x5A84, 9);
  bxt.dc.set_dmc_loaded(true);
  CHECK(bxt.dc.enable_dc6() == DcStatus::NotSupported);
  CHECK(bxt.dc.enable_dc5() == DcStatus::Ok);
  CHECK((bxt.hw.r.peek(reg::kGen8ChickenDcpr1) & reg::kSklSelectAlternateDcExit.mask()) == 0);   // not Broxton
  // Version 12: PG3 (not PG2) blocks DC5.
  Rig tgl(0x9A49, 12);
  tgl.dc.set_dmc_loaded(true);
  tgl.hw.foreign_request(0, 1, 1, true);   // PW_2 requested by the driver
  CHECK(tgl.dc.enable_dc5() == DcStatus::Ok);
  CHECK(tgl.dc.disable() == DcStatus::Ok);
  tgl.hw.foreign_request(0, 1, 2, true);   // PW_3
  CHECK(tgl.dc.enable_dc5() == DcStatus::PowerGateOn);
}

void test_dc3co_on_version_35() {
  Rig rig(0xD750, 35, 0, true);
  // The DMC wakelock: ACK follows REQ.
  bool acks = true;
  rig.hw.r.define(IntelDisplaySklWakelock::kCtl).on_write([&](uint64_t v) {
    if (acks) rig.hw.r.poke(IntelDisplaySklWakelock::kCtl, (v & IntelDisplaySklWakelock::kReq) ? v | IntelDisplaySklWakelock::kAck : v & ~uint64_t(IntelDisplaySklWakelock::kAck));
  });
  rig.dc.set_dmc_loaded(true);
  rig.hw.r.clear_log();
  CHECK(rig.dc.enable_dc3co() == DcStatus::Ok);
  CHECK(rig.hw.r.wrote_in_order({{IntelDisplaySklWakelock::kCfg, IntelDisplaySklWakelock::kCfgEnable}, {reg::kDcStateEn, 3}}));
  CHECK(rig.hooks.psr.empty());
  const uint32_t verified = rig.hooks.verified;
  rig.hw.r.clear_log();
  CHECK(rig.dc.disable() == DcStatus::Ok);
  CHECK(rig.hooks.verified == verified);   // DC3CO keeps the context
  CHECK(rig.hw.r.wrote_in_order({{IntelDisplaySklWakelock::kCtl, IntelDisplaySklWakelock::kReq}, {reg::kDcStateEn, 0},
                                 {IntelDisplaySklWakelock::kCtl, 0}, {IntelDisplaySklWakelock::kCfg, 0}}));
  // Wakelock never acknowledges: Wakelock, DC_STATE_EN untouched.
  CHECK(rig.dc.enable_dc6() == DcStatus::Ok);
  acks = false;
  rig.hw.r.clear_log();
  CHECK(rig.dc.disable() == DcStatus::Wakelock);
  CHECK(rig.hw.r.writes_to(reg::kDcStateEn).empty());
  // Exit line (PRM DC3CO step 3).
  CHECK(rig.dc.program_exit_line(kTranscoderA, 10'000, true));
  CHECK(rig.hw.r.peek(reg::TransExitline(kTranscoderA)) == (reg::kExitlineEnable.mask() | 21u));
  CHECK(rig.dc.program_exit_line(kTranscoderA, 0, false));
  CHECK(rig.hw.r.peek(reg::TransExitline(kTranscoderA)) == 0);
  CHECK(!rig.dc.program_exit_line(kTranscoderA, 10, true));   // 20001 lines: does not fit 13 bits
  CHECK(!rig.dc.program_exit_line(9, 10'000, true));
}

void test_dc9() {
  Rig bxt(0x5A84, 9);
  CHECK(bxt.dc.enable_dc9() == DcStatus::Ok);
  CHECK(bxt.hooks.pps_reset == 1 && bxt.hw.dc_value() == Dc::kDc9);
  CHECK(bxt.dc.disable_dc9() == DcStatus::Ok);
  CHECK(bxt.hooks.pps_unlocked == 1 && bxt.hw.dc_value() == 0);
  bxt.dc.set_dmc_loaded(true);
  CHECK(bxt.dc.enable_dc5() == DcStatus::Ok);
  CHECK(bxt.dc.enable_dc9() == DcStatus::DeepStateOn);
  CHECK(bxt.hw.dc_value() == 1);
  Rig icl(0x8A52, 11);
  CHECK(icl.dc.enable_dc9() == DcStatus::Ok);
  CHECK(icl.hooks.pps_reset == 0 && icl.hw.dc_value() == Dc::kDc9);
  CHECK(icl.dc.disable_dc9() == DcStatus::Ok);
  CHECK(icl.hooks.pps_unlocked == 0);
  Rig skl(0x1916, 9);
  CHECK(skl.dc.enable_dc9() == DcStatus::NotSupported);
  CHECK(skl.dc.disable_dc9() == DcStatus::NotSupported);
}

void test_dc_off_well_delay() {
  Rig rig(0x9A49, 12);
  rig.dc.set_dmc_loaded(true);
  CHECK(rig.dc.target() == DcTarget::Dc6);
  // The DC-off well's users: DC states off at once when they were allowed.
  CHECK(rig.dc.enable_dc6() == DcStatus::Ok);
  CHECK(rig.wells.get(Domain::DcOff) == PowerWellStatus::Ok);
  CHECK(rig.hw.dc_value() == 0);
  CHECK(rig.wells.put(Domain::DcOff) == PowerWellStatus::Ok);
  CHECK(rig.dc.allow_pending() && rig.hw.dc_value() == 0);
  uint64_t due = 0;
  CHECK(rig.dc.run_pending(&due) == DcStatus::Ok && due == Dc::kDc6AllowDelayUs);
  rig.time.advance(Dc::kDc6AllowDelayUs - 1);
  CHECK(rig.dc.run_pending(&due) == DcStatus::Ok && due == 1 && rig.hw.dc_value() == 0);
  // A new user before it is due cancels it.
  CHECK(rig.wells.get(Domain::DcOff) == PowerWellStatus::Ok);
  CHECK(!rig.dc.allow_pending());
  CHECK(rig.wells.put(Domain::DcOff) == PowerWellStatus::Ok);
  rig.time.advance(Dc::kDc6AllowDelayUs);
  CHECK(rig.dc.run_pending(&due) == DcStatus::Ok && due == 0);
  CHECK(rig.hw.dc_value() == 2 && !rig.dc.allow_pending());
  // Without a target nothing is scheduled.
  rig.dc.set_target(DcTarget::None);
  CHECK(rig.wells.get(Domain::DcOff) == PowerWellStatus::Ok);
  CHECK(rig.wells.put(Domain::DcOff) == PowerWellStatus::Ok);
  CHECK(!rig.dc.allow_pending());
  // A target the platform does not allow is refused (DC3CO is only in the mask on 12-13 at level 3/4: allowed, but not chosen).
  rig.dc.set_target(DcTarget::Dc3co);
  CHECK(rig.dc.target() == DcTarget::Dc3co);
  CHECK(rig.dc.allow_target() == DcStatus::NotSupported);   // enable_dc3co refuses below version 35
  Rig skl(0x1916, 9);
  skl.dc.set_target(DcTarget::Dc3co);
  CHECK(skl.dc.target() == DcTarget::None);
  // DC-off well on, DC enable failing on the way back on: the well reports DcState.
  Rig fail(0x9A49, 12);
  fail.dc.set_dmc_loaded(true);
  CHECK(fail.dc.enable_dc6() == DcStatus::Ok);
  fail.hooks.verify_ok = false;
  CHECK(fail.wells.get(Domain::DcOff) == PowerWellStatus::DcState);
  CHECK(fail.wells.users(uint32_t(fail.idx("DC_off"))) == 0);
}

}  // namespace

int main() {
  test_tables();
  test_skylake_pw2_get_put();
  test_state_timeout_rolls_back();
  test_fuse_waits();
  test_other_requesters();
  test_takeover_and_sanitize();
  test_skylake_pw1_bios_counts();
  test_icelake_combo_aux();
  test_icelake_type_c_aux();
  test_tigerlake_tc_aux_and_tc_cold();
  test_fixed_delay_wells();
  test_xelpdp_aux_and_pica();
  test_broxton_dpio();
  test_dead_device();
  test_dc_caps();
  test_dc_rewrite_loop();
  test_dc_enable_preconditions();
  test_dc3co_on_version_35();
  test_dc9();
  test_dc_off_well_delay();
  if (g_failed) {
    printf("IntelDisplaySklPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPowerTest: all passed\n");
  return 0;
}
