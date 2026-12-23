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

// RSCC and PDC programming of the Adreno GMU unit (AdrenoGmu/AdrenoGmuRpmh, docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.6 step 4 and
// 15.8): the exact RPMh init write sequence for a host-programmed PDC (A630), an AOP-owned PDC (A650), the A740 sequencer, the skips, the
// window checks, cmd-db addresses; RSC start and stop with every poll timing out; and the TCS idle wait of the forced-off path.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuCommandDb.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRpmh.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint64_t kRsccInGmu = 0x23000;

const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel pdc{"pdc", 0x10000};
  RegisterModel pdc_seq{"pdc_seq", 0x100};
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  const ChipInfo& info;
  explicit World(uint32_t id, bool with_pdc = true, bool with_seq = true, RegisterModel* pdc_override = nullptr) : info(chip(id)) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, with_pdc ? (pdc_override ? pdc_override : &pdc) : nullptr,
                                        with_seq ? &pdc_seq : nullptr};
    const PowerControl power = info.power;
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
  // Where an RSCC register lands: in the `rscc` model, or in the `gmu` model at +0x23000 on the A630 and A640 families.
  RegisterModel& rscc_model() {
    const RsccLocation where = rscc_location(info);
    return where == RsccLocation::GmuWindow ? gmu : where == RsccLocation::GpuBlock ? gpu : rscc;
  }
  uint64_t rscc_byte(uint32_t r) const {
    const RsccLocation where = rscc_location(info);
    return (where == RsccLocation::GmuWindow ? kRsccInGmu : where == RsccLocation::GpuBlock ? 0x50000 : 0) + uint64_t{r} * 4;
  }
  uint64_t gmu_byte(uint32_t r) const { return map.gmu_byte(r); }
};

std::vector<Write> rscc_init_writes(World& w, uint32_t hidden_data, uint32_t seq, const uint32_t (&words)[5]) {
  using namespace reg::rscc;
  std::vector<Write> out = {
      {w.rscc_byte(kGpuRsccRscStatus0Drv0), 0x01000000}, {w.rscc_byte(kRsccPdcSlaveIdDrv0), 1},
      {w.rscc_byte(kRsccHiddenTcsCmd0Data), 0},          {w.rscc_byte(kRsccHiddenTcsCmd0Addr), 0},
      {w.rscc_byte(kRsccHiddenTcsCmd0Data + 2), 0},      {w.rscc_byte(kRsccHiddenTcsCmd0Addr + 2), 0},
      {w.rscc_byte(kRsccHiddenTcsCmd0Data + 4), hidden_data}, {w.rscc_byte(kRsccHiddenTcsCmd0Addr + 4), 0},
      {w.rscc_byte(kRsccOverrideStartAddr), 0},          {w.rscc_byte(kRsccPdcSeqStartAddr), 0x4520},
      {w.rscc_byte(kRsccPdcMatchValueLo), 0x4510},       {w.rscc_byte(kRsccPdcMatchValueHi), 0x4514},
  };
  for (uint32_t i = 0; i < 5; ++i) out.push_back({w.rscc_byte(seq + i), words[i]});
  return out;
}

constexpr uint32_t kA6xxSeq[5] = {0xa7a506a0, 0xa1e6a6e7, 0xa2e081e1, 0xe9a982e2, 0x0020e8a8};
constexpr uint32_t kA650Seq[5] = {0xeaaae5a0, 0xe1a1ebab, 0xa2e0a581, 0xecac82e2, 0x0020edad};

std::vector<Write> tcs_writes(uint32_t control, const uint32_t (&cmd)[3][2]) {
  std::vector<Write> out = {{uint64_t{control + 1} * 4, 7}, {uint64_t{control + 2} * 4, 0}, {uint64_t{control} * 4, 0}};
  for (uint32_t n = 0; n < 3; ++n) {
    const uint32_t msgid = control + 3 + 4 * n;
    out.push_back({uint64_t{msgid} * 4, 0x10108});
    out.push_back({uint64_t{msgid + 1} * 4, cmd[n][0]});
    out.push_back({uint64_t{msgid + 2} * 4, cmd[n][1]});
  }
  return out;
}

void test_init_a630() {
  World w(0x06030001);
  AdrenoGmuRpmh rpmh;
  CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::Ok);
  // RSCC at the GMU window + 0x23000, the A6xx sequencer.
  CHECK(w.gmu.wrote_exactly(rscc_init_writes(w, 0x80000000, reg::rscc::kRsccSeqMem0Drv0, kA6xxSeq)));
  // PDC sequencer, then TCS1 (sleep) and TCS3 (wake) with Linux's addresses, then the enable.
  CHECK(w.pdc_seq.wrote_exactly({{0, 0xfebea1e1}, {4, 0xa5a4a3a2}, {8, 0x8382a6e0}, {12, 0xbce3e284}, {16, 0x002081fc}}));
  std::vector<Write> pdc = tcs_writes(reg::pdc::kGpuTcs1Control, {{0x30010, 1}, {0x30000, 0}, {0x30080, 0}});
  const std::vector<Write> wake = tcs_writes(reg::pdc::kGpuTcs3Control, {{0x30010, 2}, {0x30000, 3}, {0x30080, 3}});
  pdc.insert(pdc.end(), wake.begin(), wake.end());
  pdc.push_back({reg::pdc::kGpuSeqStartAddr * 4, 0});
  pdc.push_back({reg::pdc::kGpuEnablePdc * 4, 0x80000001});
  CHECK(w.pdc.wrote_exactly(pdc));
  CHECK(!rpmh.asleep() && w.map.bad_accesses() == 0);
}

void test_pdc_addresses() {
  // A618: XO at 0x30090 and CX 2 in the wake TCS; A619: XO at 0x300a0; A640 family: 0x30090.
  CHECK(fixed_pdc_addresses(chip(0x06010800)).xo == 0x30090 && fixed_pdc_addresses(chip(0x06010900)).xo == 0x300a0);
  CHECK(fixed_pdc_addresses(chip(0x06040001)).xo == 0x30090 && fixed_pdc_addresses(chip(0x06030001)).xo == 0x30080);
  {
    World w(0x06010800);
    AdrenoGmuRpmh rpmh;
    CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::Ok);
    CHECK(w.pdc.wrote_in_order(tcs_writes(reg::pdc::kGpuTcs3Control, {{0x30010, 2}, {0x30000, 2}, {0x30090, 3}})));
  }
  // cmd-db addresses replace Linux's values.
  drivertest::FakeAdrenoGmuCommandDb db;
  db.add_rail("mx.lvl", 0x30020, {16, 48});
  db.add_rail("cx.lvl", 0x30040, {16, 48});
  db.add_raw("xo.lvl", 0x30060, {});
  {
    World w(0x06030001);
    AdrenoGmuRpmh rpmh;
    CHECK(rpmh.init(w.map, w.info, &db) == RpmhStatus::Ok);
    CHECK(w.pdc.wrote_in_order(tcs_writes(reg::pdc::kGpuTcs1Control, {{0x30020, 1}, {0x30040, 0}, {0x30060, 0}})));
  }
  db.resources.erase("xo.lvl");
  {
    World w(0x06030001);
    AdrenoGmuRpmh rpmh;
    CHECK(rpmh.init(w.map, w.info, &db) == RpmhStatus::NoResource);
    CHECK(w.pdc.writes().empty() && w.gmu.writes().empty());
  }
}

void test_init_aop_owned() {
  // A650: RSCC resource, the A650 sequencer, the PDC is the AOP's: only the start address and enable.
  World w(0x06050002, true, false);
  AdrenoGmuRpmh rpmh;
  CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::Ok);
  CHECK(w.rscc.wrote_exactly(rscc_init_writes(w, 0x80000000, reg::rscc::kRsccSeqMem0Drv0, kA650Seq)));
  CHECK(w.pdc.wrote_exactly({{reg::pdc::kGpuSeqStartAddr * 4, 0}, {reg::pdc::kGpuEnablePdc * 4, 0x80000001}}));
  // A740: sequencer at 0x154 and hidden command 2 data 0x80000021.
  World a740(0x43050a01, true, false);
  CHECK(rpmh.init(a740.map, a740.info, nullptr) == RpmhStatus::Ok);
  CHECK(a740.rscc.wrote_exactly(rscc_init_writes(a740, 0x80000021, reg::rscc::kRsccSeqMem0Drv0A740, kA650Seq)));
  // A730: the A7xx sequencer at the usual place.
  World a730(0x07030001, true, false);
  CHECK(rpmh.init(a730.map, a730.info, nullptr) == RpmhStatus::Ok);
  CHECK(a730.rscc.wrote_exactly(rscc_init_writes(a730, 0x80000000, reg::rscc::kRsccSeqMem0Drv0, kA650Seq)));
}

void test_init_skips_and_errors() {
  AdrenoGmuRpmh rpmh;
  {
    World w(0x44050001);   // A830: the AOP sets everything up
    CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::Skipped && w.rscc.writes().empty() && w.gpu.writes().empty());
  }
  {
    World w(0x06030001, false);   // no gmu_pdc: Linux skips it all
    CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::Skipped && w.gmu.writes().empty());
  }
  {
    World w(0x06030001, true, false);   // host-programmed PDC without its sequencer window
    CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::NoPdcSequencer && w.gmu.writes().empty());
  }
  {
    RegisterModel small("pdc", 0x5000);   // reaches the enable but not TCS3
    World w(0x06030001, true, true, &small);
    CHECK(rpmh.init(w.map, w.info, nullptr) == RpmhStatus::WindowTooSmall && w.gmu.writes().empty() && small.writes().empty());
    World aop(0x06050002, true, false, &small);   // enough for an AOP-owned PDC
    CHECK(rpmh.init(aop.map, aop.info, nullptr) == RpmhStatus::Ok);
    RegisterModel tiny("pdc", 0x100);
    World none(0x06050002, true, false, &tiny);
    CHECK(rpmh.init(none.map, none.info, nullptr) == RpmhStatus::WindowTooSmall);
  }
  CHECK(StringView(rpmh_status_name(RpmhStatus::NoPdcSequencer)).size() > 0);
}

void test_start_stop() {
  World w(0x43050a01, true, false);
  AdrenoGmuRpmh rpmh;
  const uint64_t req = w.gmu_byte(reg::gmu::kGmuRsccControlReq), ack = w.gmu_byte(reg::gmu::kGmuRsccControlAck);
  // After probe the RSC is awake and the firmware not started: both do nothing.
  CHECK(rpmh.start(w.map, w.time) == RpmhStatus::Ok && rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok);
  CHECK(w.gmu.writes().empty() && w.rscc.writes().empty());
  // Stop: request 1, wait for bit 16 of RSC_STATUS0_DRV0, request 0.
  rpmh.mark_firmware_started();
  w.rscc.poke(reg::rscc::kGpuRsccRscStatus0Drv0 * 4, 1u << 16);
  CHECK(rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok && rpmh.asleep() && !rpmh.firmware_started());
  CHECK(w.gmu.wrote_exactly({{req, 1}, {req, 0}}));
  // Start: request 2, wait for the ack bit 1 and the sequencer, request 0.
  w.gmu.poke(ack, 0x2);
  w.rscc.poke(reg::rscc::kRsccSeqBusyDrv0 * 4, 0);
  CHECK(rpmh.start(w.map, w.time) == RpmhStatus::Ok && !rpmh.asleep());
  CHECK(w.gmu.wrote_exactly({{req, 2}, {req, 0}}, 2));
  // Timeouts: the ack never comes; the sequencer stays busy; the stop bit never sets. Each waits its 10 ms and leaves the request at 0.
  rpmh.mark_firmware_started();
  w.rscc.poke(reg::rscc::kGpuRsccRscStatus0Drv0 * 4, 0);
  uint64_t before = w.time.total_delay_us();
  CHECK(rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Timeout && rpmh.asleep());
  CHECK(w.time.total_delay_us() - before >= 10'000 && w.gmu.peek(req) == 0);
  w.gmu.poke(ack, 0);
  before = w.time.total_delay_us();
  CHECK(rpmh.start(w.map, w.time) == RpmhStatus::Timeout && !rpmh.asleep() && w.gmu.peek(req) == 0);
  CHECK(w.time.total_delay_us() - before >= 10'000);
  rpmh.mark_firmware_started();
  w.rscc.poke(reg::rscc::kGpuRsccRscStatus0Drv0 * 4, 1u << 16);
  CHECK(rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok);
  w.gmu.poke(ack, 2);
  w.rscc.poke(reg::rscc::kRsccSeqBusyDrv0 * 4, 1);
  CHECK(rpmh.start(w.map, w.time) == RpmhStatus::Timeout && w.gmu.peek(req) == 0);
  // The A840 and the A850 family wait for bit 30.
  World a840(0x44050a01);
  AdrenoGmuRpmh other;
  other.mark_firmware_started();
  a840.rscc_model().poke(a840.rscc_byte(reg::rscc::kGpuRsccRscStatus0Drv0), 1u << 16);
  CHECK(other.stop(a840.map, a840.info, a840.time) == RpmhStatus::Timeout);
  other.mark_firmware_started();
  a840.rscc_model().poke(a840.rscc_byte(reg::rscc::kGpuRsccRscStatus0Drv0), 1u << 30);
  CHECK(other.stop(a840.map, a840.info, a840.time) == RpmhStatus::Ok);
}

void test_tcs_idle() {
  using namespace reg::rscc;
  {
    World w(0x06050002, true, false);   // four TCSs at their base offsets
    for (uint32_t r : {kRsccTcs0Drv0Status, kRsccTcs1Drv0Status, kRsccTcs2Drv0Status, kRsccTcs3Drv0Status}) w.rscc.poke(r * 4, 1);
    CHECK(AdrenoGmuRpmh::wait_tcs_idle(w.map, w.info, w.time) == RpmhStatus::Ok && w.time.total_delay_us() == 0);
    // TCS3 stays busy: 1 ms; the report names it.
    w.rscc.poke(kRsccTcs3Drv0Status * 4, 0);
    uint32_t busy = 99;
    CHECK(AdrenoGmuRpmh::wait_tcs_idle(w.map, w.info, w.time, &busy) == RpmhStatus::Timeout && busy == 3);
    CHECK(w.time.total_delay_us() >= 1000 && w.time.total_delay_us() < 1200);
  }
  {
    World w(0x43050a01, true, false);   // A740: ten TCSs, status 4 dwords higher
    const uint32_t status[] = {kRsccTcs0Drv0Status, kRsccTcs1Drv0Status, kRsccTcs2Drv0Status, kRsccTcs3Drv0Status, kRsccTcs4Drv0Status,
                               kRsccTcs5Drv0Status, kRsccTcs6Drv0Status, kRsccTcs7Drv0Status, kRsccTcs8Drv0Status, kRsccTcs9Drv0Status};
    for (uint32_t r : status) w.rscc.poke((r + 4) * 4, 1);
    CHECK(AdrenoGmuRpmh::wait_tcs_idle(w.map, w.info, w.time) == RpmhStatus::Ok);
    for (uint32_t r : status) CHECK(w.rscc.read_count((r + 4) * 4) == 1 && w.rscc.read_count(r * 4) == 0);
    // TCS1 (10 ms) and TCS7 (1 ms) busy: both are waited for; the first is reported.
    w.rscc.poke((kRsccTcs1Drv0Status + 4) * 4, 0);
    w.rscc.poke((kRsccTcs7Drv0Status + 4) * 4, 0);
    uint32_t busy = 99;
    CHECK(AdrenoGmuRpmh::wait_tcs_idle(w.map, w.info, w.time, &busy) == RpmhStatus::Timeout && busy == 1);
    CHECK(w.time.total_delay_us() >= 11'000 && w.time.total_delay_us() < 11'400);
    CHECK(w.rscc.read_count((kRsccTcs9Drv0Status + 4) * 4) == 2);
  }
}

}  // namespace

int main() {
  test_init_a630();
  test_pdc_addresses();
  test_init_aop_owned();
  test_init_skips_and_errors();
  test_start_stop();
  test_tcs_idle();
  if (g_failed) {
    printf("AdrenoGmuRpmhTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuRpmhTest: all passed\n");
  return 0;
}
