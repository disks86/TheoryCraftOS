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

// The DMCU of DCE 11 to DCN 2.0 (DisplayCore.md 8.3) against FakeAmdDisplayDmcu: init from state 1 and 2, the refusals of state 0 and of a
// firmware that does not come up, the command protocol (ready wait, data registers, bytes, acknowledgement, timeouts), IRAM reads and
// writes with MCP_INIT_IRAM, the version block, PSR set/enable/exit with the per-generation waits, the wait loop, the ABM commands,
// fractional PWM, PHY sync and the CRC window; DCE 11.0, 11.2, 12.0, DCN 1.0 and Navi 12, and the parts without a DMCU.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdDisplayDmcu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"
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
using C = AmdDmcuCommand;

AmdDisplayIdentity family(AmdGpuFamily f, uint8_t revision) { return amd_display_identify_by_family(uint16_t(f), revision, 0x1234); }
AmdDisplayIdentity carrizo() { return family(AmdGpuFamily::Cz, 1); }
AmdDisplayIdentity polaris() { return family(AmdGpuFamily::Vi, 80); }
AmdDisplayIdentity vega10() { return family(AmdGpuFamily::Ai, 1); }
AmdDisplayIdentity raven() { return family(AmdGpuFamily::Rv, 1); }
AmdDisplayIdentity navi12() { return family(AmdGpuFamily::Nv, 10); }

struct Rig {
  RegisterModel mmio{"dc", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayDmcu fake;
  AmdDisplayDmcu dmcu;
  Rig(AmdDisplayIdentity id, uint32_t state)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), fake(mmio, map, time, state),
        dmcu(map, time, id) {
    const uint8_t versions[5] = {3, 2, 1, 0x12, 0x34};
    for (uint32_t i = 0; i < 5; ++i) fake.iram[0xF1 + i] = versions[i];
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t reg(R r, uint32_t instance = 0) const { return uint32_t(mmio.peek(at(r, instance))); }
  uint32_t get(Fd f) const { return map.field(f).take(reg(kAmdDisplayFieldRegister[uint32_t(f)])); }
};

void test_registers_by_version() {
  // DCE 11.2 is absolute (dword 0x161C...), DCN 1.0 SEG2 0x00F9.
  Rig dce(polaris(), 1);
  CHECK(dce.at(R::MasterCommDataReg, 1) == 0x161Cu * 4 && dce.at(R::MasterCommDataReg, 3) == 0x161Eu * 4);
  CHECK(dce.at(R::MasterCommCmdReg) == 0x161Fu * 4 && dce.at(R::MasterCommCntlReg) == 0x1620u * 4 && dce.at(R::DcDmcuScratch) == 0x1618u * 4);
  CHECK(dce.at(R::DmcuIramRdData) == 0x1610u * 4 && dce.at(R::DciMemPwrStatus) == 0x0317u * 4);
  Rig dcn(raven(), 1);
  uint64_t seg2 = dcn.map.segments().base[2];
  CHECK(dcn.at(R::MasterCommDataReg, 1) == (seg2 + 0xF9) * 4 && dcn.at(R::MasterCommCntlReg) == (seg2 + 0xFD) * 4);
  CHECK(dcn.at(R::DmuMemPwrCntl) == (seg2 + 0xCC) * 4);
  CHECK(dce.dmcu.check_supported() == S::Ok && dcn.dmcu.check_supported() == S::Ok);
  CHECK(Rig(carrizo(), 1).dmcu.check_supported() == S::Ok);
  CHECK(Rig(vega10(), 1).dmcu.check_supported() == S::Ok);
  CHECK(Rig(navi12(), 1).dmcu.check_supported() == S::Ok);
}

void test_init_from_state_1() {
  for (const AmdDisplayIdentity id : {carrizo(), polaris(), vega10(), raven(), navi12()}) {
    Rig rig(id, 1);
    AmdDmcuVersions versions;
    CHECK(rig.dmcu.init(0x05, true, &versions) == S::Ok);
    CHECK(rig.dmcu.running());
    CHECK(rig.fake.commands.size() == 2);
    if (rig.fake.commands.size() != 2) continue;
    const FakeAmdDisplayDmcu::Command& init = rig.fake.commands[0];
    CHECK(init.byte0 == 0x88 && init.data1 == 0xFFFF && init.data2 == 0x0060 && init.data3 == 0x05);
    const FakeAmdDisplayDmcu::Command& pwm = rig.fake.commands[1];
    CHECK(pwm.byte0 == 0x6A && pwm.data1 == 1);
    CHECK(versions.interface_version == 3 && versions.abm_version == 2 && versions.psr_version == 1 && versions.build == 0x1234);
    CHECK(rig.dmcu.versions().build == 0x1234);
    CHECK(rig.reg(R::DcDmcuScratch) == 2 && rig.get(Fd::MasterCommCntlReg_MasterCommInterrupt) == 0);
    // Host access is handed back after the version read.
    CHECK(rig.get(Fd::DmcuRamAccessCtrl_IramHostAccessEn) == 0 && rig.get(Fd::DmcuRamAccessCtrl_IramRdAddrAutoInc) == 0);
    CHECK(rig.fake.violations == 0 && rig.fake.busy_commands == 0 && rig.mmio.violations().empty());
  }
}

void test_init_from_state_2_and_failures() {
  {
    Rig rig(raven(), 2);
    CHECK(rig.dmcu.init(0, false) == S::Ok);
    CHECK(rig.fake.commands.size() == 1 && rig.fake.commands[0].byte0 == 0x6A && rig.fake.commands[0].data1 == 0);
  }
  {
    Rig rig(raven(), 0);   // not loaded
    CHECK(rig.dmcu.init(0, true) == S::Failed && !rig.dmcu.running() && rig.fake.commands.empty());
  }
  {
    Rig rig(raven(), 7);   // a state the document does not give
    AmdDmcuState state = AmdDmcuState::Running;
    CHECK(rig.dmcu.state(&state) == S::Ok && state == AmdDmcuState::Unknown);
    CHECK(rig.dmcu.init(0, true) == S::Failed);
  }
  {
    Rig rig(polaris(), 1);
    rig.fake.init_fails = true;
    CHECK(rig.dmcu.init(0, true) == S::Failed && !rig.dmcu.running());
    CHECK(rig.fake.commands.size() == 1);
  }
  {
    Rig rig(polaris(), 1);
    rig.fake.hang = true;   // never acknowledges MCP_INIT_DMCU: 100 us x 800
    const uint64_t before = rig.time.now_us();
    CHECK(rig.dmcu.init(0, true) == S::Timeout);
    CHECK(rig.time.now_us() - before >= 80'000 && rig.time.now_us() - before < 81'000);
  }
  {
    Rig rig(polaris(), 1);
    CHECK(rig.dmcu.init(0x40, true) == S::BadArgument && rig.fake.commands.empty());   // UNIPHY G does not exist
  }
  {
    // Commands before init are refused.
    Rig rig(raven(), 2);
    CHECK(rig.dmcu.psr_enable(true, false) == S::Failed && rig.dmcu.abm_set_level(1) == S::Failed && rig.fake.commands.empty());
    uint8_t byte = 0;
    CHECK(rig.dmcu.read_iram(0, ByteView(&byte, 1)) == S::Failed);
  }
}

void test_not_supported() {
  for (const AmdDisplayIdentity id : {family(AmdGpuFamily::Nv, 0), family(AmdGpuFamily::Rv, 0x91), family(AmdGpuFamily::Ci, 1),
                                       family(AmdGpuFamily::Vi, 20), amd_display_identify_by_ip(2, 0, 3, 0, 0, 0)}) {
    Rig rig(id, 1);
    AmdDmcuState state;
    CHECK(rig.dmcu.check_supported() == S::NotSupported);
    CHECK(rig.dmcu.state(&state) == S::NotSupported);
    CHECK(rig.dmcu.init(0, true) == S::NotSupported);
    CHECK(rig.mmio.write_count() == 0);
  }
}

void test_send_protocol() {
  Rig rig(vega10(), 2);
  CHECK(rig.dmcu.init(0, true) == S::Ok);
  rig.fake.commands.clear();
  // A command waits for the previous one: raise the interrupt by hand, acknowledged 300 us later.
  rig.mmio.poke_bits(rig.at(R::MasterCommCntlReg), 1);
  rig.time.at(300, [&] { rig.mmio.poke_bits(rig.at(R::MasterCommCntlReg), 0, 1); });
  const uint32_t data[3] = {0x11111111, 0x22222222, 0x33333333};
  const uint64_t before = rig.time.now_us();
  CHECK(rig.dmcu.send(C::PsrSet, 0xAB, 0xCD, ArrayView<const uint32_t>(data), false) == S::Ok);
  CHECK(rig.time.now_us() - before >= 300);
  CHECK(rig.fake.commands.size() == 1);
  const FakeAmdDisplayDmcu::Command& c = rig.fake.commands[0];
  CHECK(c.byte0 == 0x23 && c.byte1 == 0xAB && c.byte2 == 0xCD && c.data1 == 0x11111111 && c.data2 == 0x22222222 && c.data3 == 0x33333333);
  // The interrupt is raised last: every data register and the command byte were written before it.
  const std::vector<RegisterModel::Write> writes = rig.mmio.writes();
  CHECK(!writes.empty() && writes.back().offset == rig.at(R::MasterCommCntlReg));
  CHECK(rig.dmcu.send(C::PsrSet, 0, 0, ArrayView<const uint32_t>(data, 3), true) == S::Ok);   // waits for the acknowledgement
  CHECK(rig.get(Fd::MasterCommCntlReg_MasterCommInterrupt) == 0);
  // Four data words do not exist.
  const uint32_t four[4] = {};
  CHECK(rig.dmcu.send(C::PsrSet, 0, 0, ArrayView<const uint32_t>(four), false) == S::BadArgument);
  // The DMCU never takes it.
  rig.fake.hang = true;
  CHECK(rig.dmcu.send(C::SyncPhyLock, 0, 0, {}, true) == S::Timeout);
  CHECK(rig.dmcu.send(C::SyncPhyLock, 0, 0, {}, false) == S::Timeout);   // the previous one is still pending
  CHECK(rig.fake.busy_commands == 0);
}

void test_iram() {
  Rig rig(raven(), 2);
  CHECK(rig.dmcu.init(0, true) == S::Ok);
  rig.fake.commands.clear();
  const uint8_t table[6] = {1, 2, 3, 4, 5, 6};
  CHECK(rig.dmcu.write_iram(0x100, ConstByteView(table)) == S::Ok);
  for (uint32_t i = 0; i < 6; ++i) CHECK(rig.fake.iram[0x100 + i] == table[i]);
  CHECK(rig.fake.commands.size() == 1 && rig.fake.commands[0].byte0 == 0x89);   // MCP_INIT_IRAM after the write
  CHECK(rig.get(Fd::DmcuRamAccessCtrl_IramHostAccessEn) == 0 && rig.get(Fd::DmcuRamAccessCtrl_IramWrAddrAutoInc) == 0);
  uint8_t back[6] = {};
  CHECK(rig.dmcu.read_iram(0x100, ByteView(back)) == S::Ok);
  for (uint32_t i = 0; i < 6; ++i) CHECK(back[i] == table[i]);
  // The last byte of the IRAM, and past it.
  const uint8_t one[1] = {0x5A};
  CHECK(rig.dmcu.write_iram(1023, ConstByteView(one)) == S::Ok && rig.fake.iram[1023] == 0x5A);
  const uint8_t two[2] = {};
  CHECK(rig.dmcu.write_iram(1023, ConstByteView(two)) == S::BadArgument);
  CHECK(rig.dmcu.write_iram(1024, ConstByteView(one)) == S::BadArgument);
  CHECK(rig.dmcu.write_iram(0xFFFFFFFF, ConstByteView(one)) == S::BadArgument);
  CHECK(rig.dmcu.read_iram(1020, ByteView(back)) == S::BadArgument);
  CHECK(rig.dmcu.write_iram(0, ConstByteView()) == S::BadArgument);
  CHECK(rig.fake.violations == 0);
  // The IRAM stays powered down: 2 us x 10, then host access is handed back.
  rig.mmio.poke_bits(rig.at(R::DmuMemPwrCntl), rig.map.field(Fd::DmuMemPwrCntl_DmcuIramMemPwrState).place(1));
  const size_t commands = rig.fake.commands.size();
  CHECK(rig.dmcu.write_iram(0, ConstByteView(one)) == S::Timeout);
  CHECK(rig.fake.commands.size() == commands && rig.get(Fd::DmcuRamAccessCtrl_IramHostAccessEn) == 0);
  CHECK(rig.dmcu.read_iram(0, ByteView(back, 1)) == S::Timeout);
  // DCE: the power state is in DCI_MEM_PWR_STATUS.
  Rig dce(polaris(), 2);
  CHECK(dce.dmcu.init(0, true) == S::Ok);
  dce.mmio.poke_bits(dce.at(R::DciMemPwrStatus), dce.map.field(Fd::DciMemPwrStatus_DmcuIramMemPwrState).place(1));
  uint8_t state = 0;
  CHECK(dce.dmcu.psr_state(&state) == S::Timeout);
  dce.mmio.poke(dce.at(R::DciMemPwrStatus), 0);
  dce.fake.iram[0xF0] = 3;
  CHECK(dce.dmcu.psr_state(&state) == S::Ok && state == 3);
}

void test_psr() {
  AmdDmcuPsrConfig config;
  config.hysteresis_frames = 2;
  config.hysteresis_lines = 0x7F;
  config.rfb_update_auto_enable = true;
  config.phy_number = 5;
  config.dcp_select = 3;
  config.phy_type = 1;
  config.frame_capture_indication = true;
  config.aux_channel = 4;
  config.aux_repeat = 0xF;
  config.allow_smu_optimisations = true;
  config.dig_front_end = 2;
  config.dig_back_end = 7;
  config.skip_wait_for_pll_lock = true;
  config.frame_delay = 0xA5;
  config.smu_phy_id = 9;
  config.controllers = 1;
  config.psr_level = 0xBEEF;
  config.link_rate = 6;
  uint32_t r1 = 0, r2 = 0, r3 = 0;
  CHECK(amd_dmcu_psr_config_words(config, &r1, &r2, &r3));
  CHECK(r1 == (2u | 0x7Fu << 8 | 1u << 15 | 5u << 16 | 3u << 19 | 1u << 22 | 1u << 23 | 4u << 24 | 0xFu << 27 | 1u << 31));
  CHECK(r2 == (2u | 7u << 3 | 1u << 6 | 0xA5u << 16 | 9u << 24 | 1u << 28));
  CHECK(r3 == (0xBEEFu | 6u << 16));
  {
    AmdDmcuPsrConfig bad = config;
    bad.hysteresis_lines = 0x80;
    CHECK(!amd_dmcu_psr_config_words(bad, &r1, &r2, &r3));
    bad = config;
    bad.link_rate = 16;
    CHECK(!amd_dmcu_psr_config_words(bad, &r1, &r2, &r3));
    bad = config;
    bad.controllers = 16;
    CHECK(!amd_dmcu_psr_config_words(bad, &r1, &r2, &r3));
  }
  {
    Rig rig(raven(), 2);
    CHECK(rig.dmcu.init(0, true) == S::Ok);
    rig.fake.commands.clear();
    CHECK(rig.dmcu.psr_set(config) == S::Ok);
    CHECK(rig.fake.commands.size() == 1 && rig.fake.commands[0].byte0 == 0x23 && rig.fake.commands[0].data1 == r1 &&
          rig.fake.commands[0].data2 == r2 && rig.fake.commands[0].data3 == r3);
    AmdDmcuPsrConfig bad = config;
    bad.aux_channel = 8;
    CHECK(rig.dmcu.psr_set(bad) == S::BadArgument && rig.fake.commands.size() == 1);
    // Enable and wait: the state turns non-zero 2 ms after the command; DCN polls every 500 us.
    uint64_t before = rig.time.now_us();
    CHECK(rig.dmcu.psr_enable(true, true) == S::Ok);
    CHECK(rig.fake.commands.back().byte0 == 0x20 && rig.fake.iram[0xF0] == 4);
    CHECK(rig.time.now_us() - before >= 2050 && rig.time.now_us() - before <= 2050 + 500);
    before = rig.time.now_us();
    CHECK(rig.dmcu.psr_enable(false, true) == S::Ok && rig.fake.commands.back().byte0 == 0x21 && rig.fake.iram[0xF0] == 0);
    // Without wait: only the command.
    const size_t reads = rig.mmio.read_count(rig.at(R::DmcuIramRdData));
    CHECK(rig.dmcu.psr_enable(true, false) == S::Ok && rig.mmio.read_count(rig.at(R::DmcuIramRdData)) == reads);
    // The panel never leaves PSR: 500 us x 1000.
    rig.time.advance(10'000);
    rig.fake.psr_delay_us = 10'000'000;
    before = rig.time.now_us();
    CHECK(rig.dmcu.psr_enable(false, true) == S::Timeout);
    CHECK(rig.time.now_us() - before >= 500'000 && rig.time.now_us() - before < 510'000);
    CHECK(rig.fake.violations == 0);
  }
  {
    // DCE: 10 us x 100, so 2 ms is too long.
    Rig rig(polaris(), 2);
    CHECK(rig.dmcu.init(0, true) == S::Ok);
    uint64_t before = rig.time.now_us();
    CHECK(rig.dmcu.psr_enable(true, true) == S::Timeout);
    CHECK(rig.time.now_us() - before < 2'000);
    rig.time.advance(5'000);
    rig.fake.psr_delay_us = 500;
    CHECK(rig.dmcu.psr_enable(false, true) == S::Ok && rig.fake.iram[0xF0] == 0);
  }
  {
    Rig rig(navi12(), 2);
    CHECK(rig.dmcu.init(0, true) == S::Ok);
    CHECK(rig.dmcu.psr_set_wait_loop(0x1234) == S::Ok);
    CHECK(rig.fake.commands.back().byte0 == 0x31 && rig.fake.commands.back().data1 == 0x1234);
    CHECK(rig.dmcu.psr_set_wait_loop(0x10000) == S::BadArgument);
  }
}

void test_abm_and_others() {
  Rig rig(vega10(), 2);
  CHECK(rig.dmcu.init(0, false) == S::Ok);
  rig.fake.commands.clear();
  CHECK(rig.dmcu.abm_set_level(3) == S::Ok);
  CHECK(rig.dmcu.abm_set_pipe(2) == S::Ok);
  CHECK(rig.dmcu.abm_disable_immediately() == S::Ok);
  CHECK(rig.dmcu.backlight_set(0x1F) == S::Ok);
  CHECK(rig.dmcu.set_fractional_pwm(true) == S::Ok);
  CHECK(rig.dmcu.phy_sync_lock(true) == S::Ok);
  CHECK(rig.dmcu.phy_sync_lock(false) == S::Ok);
  CHECK(rig.dmcu.crc_window_notify(10, 20, 100, 50, 1, 3) == S::Ok);
  CHECK(rig.dmcu.crc_stop_update(1, 3) == S::Ok);
  const std::vector<FakeAmdDisplayDmcu::Command>& c = rig.fake.commands;
  CHECK(c.size() == 9);
  if (c.size() == 9) {
    CHECK(c[0].byte0 == 0x65 && c[0].byte2 == 3 && c[0].byte1 == 0);
    CHECK(c[1].byte0 == 0x66 && c[1].byte1 == 3 && c[1].data1 == 0xFFFF);
    CHECK(c[2].byte0 == 0x66 && c[2].byte1 == 255 && c[2].data1 == 0xFFFF);
    CHECK(c[3].byte0 == 0x67 && c[3].data1 == 0x1F);
    CHECK(c[4].byte0 == 0x6A && c[4].data1 == 1);
    CHECK(c[5].byte0 == 0x90 && c[6].byte0 == 0x91);
    CHECK(c[7].byte0 == 0x92 && c[7].data1 == (10u << 16 | 20u) && c[7].data2 == (110u << 16 | 70u) && c[7].data3 == (1u << 16 | 3u));
    CHECK(c[8].byte0 == 0x93 && c[8].data1 == (1u << 16 | 3u));
  }
  CHECK(rig.dmcu.abm_set_pipe(254) == S::BadArgument);   // controller 255 means "off"
  CHECK(rig.dmcu.crc_window_notify(0xFFFF, 0, 1, 0, 0, 0) == S::BadArgument);
  CHECK(rig.dmcu.crc_window_notify(0, 0, 0, 0, 0x10000, 0) == S::BadArgument);
  CHECK(rig.dmcu.crc_stop_update(0, 0x10000) == S::BadArgument);
  CHECK(rig.fake.busy_commands == 0);
}

void test_dead_device() {
  Rig rig(raven(), 1);
  rig.mmio.set_dead(true);   // every read all-ones: the interrupt bit never drops
  CHECK(rig.dmcu.init(0, true) != S::Ok && !rig.dmcu.running());
}

}  // namespace

int main() {
  test_registers_by_version();
  test_init_from_state_1();
  test_init_from_state_2_and_failures();
  test_not_supported();
  test_send_protocol();
  test_iram();
  test_psr();
  test_abm_and_others();
  test_dead_device();
  if (g_failed != 0) {
    printf("AmdDisplayDmcuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDmcuTest: all passed\n");
  return 0;
}
