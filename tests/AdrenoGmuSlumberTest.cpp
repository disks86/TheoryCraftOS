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

// Stopping the GMU and changing its frequency (AdrenoGmu/AdrenoGmuSlumber and AdrenoGmuDcvs, docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.3,
// 15.5 and 15.6) against register models and the GMU firmware model: the orderly slumber of HFI v2 and legacy chips in order, every step that
// sends it to the forced-off path (KGSL's fallbacks included), forced off with every poll timing out, and DCVS v2, legacy and the host vote.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeDriverTime.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuDcvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSlumber.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kHfiGmuAddress = 0x60010000;

uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct Lines final : IAdrenoGmuLines {
  std::vector<std::pair<GmuLine, bool>> calls;
  void set_enabled(GmuLine line, bool enabled) override { calls.push_back({line, enabled}); }
};

std::vector<uint32_t> tcs_registers(const ChipInfo& chip) {
  using namespace reg::rscc;
  std::vector<uint32_t> all{kRsccTcs0Drv0Status, kRsccTcs1Drv0Status, kRsccTcs2Drv0Status, kRsccTcs3Drv0Status, kRsccTcs4Drv0Status,
                            kRsccTcs5Drv0Status, kRsccTcs6Drv0Status, kRsccTcs7Drv0Status, kRsccTcs8Drv0Status, kRsccTcs9Drv0Status};
  const bool extended = has_extended_rscc_tcs(chip);
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < (extended ? 10u : 4u); ++i) out.push_back(all[i] + (extended ? 4 : 0));
  return out;
}

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> hfi_memory = std::vector<uint32_t>(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo& info;
  PowerControl power;
  AdrenoGmuRegisterMap map;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  AdrenoGmuOob oob;
  AdrenoGmuRpmh rpmh;
  AdrenoGmuInterrupts interrupts;
  Lines lines;
  FakeAdrenoGmuFirmware firmware;
  GmuControl control;
  bool halt_answers = true;

  explicit World(uint32_t id, IdleLevel idle = IdleLevel::Active)
      : info(*find_chip(id, {})), power(info.power),
        firmware(gmu, kGmuOffset, power == PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy : FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, &cx};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    ByteView memory(reinterpret_cast<uint8_t*>(hfi_memory.data()), AdrenoGmuHfiQueues::kBufferBytes);
    if (!queues.init(memory, kHfiGmuAddress, power == PowerControl::LegacyGmu ? HfiVersion::V1 : HfiVersion::V2)) printf("init failed\n");
    firmware.set_hfi_memory(memory.data(), AdrenoGmuHfiQueues::kBufferBytes, kHfiGmuAddress);
    switch (rscc_location(info)) {
      case RsccLocation::Resource: firmware.attach_rscc(rscc, rsc_stop_status_bit(info), tcs_registers(info)); break;
      case RsccLocation::GmuWindow: firmware.attach_rscc(gmu, rsc_stop_status_bit(info), tcs_registers(info), 0x23000); break;
      case RsccLocation::GpuBlock: firmware.attach_rscc(gpu, rsc_stop_status_bit(info), tcs_registers(info), 0x50000); break;
    }
    channel.bind(map, queues, time);
    oob.bind(map, time, power);
    interrupts.bind(map);
    rpmh.mark_firmware_started();
    // The bus halt acknowledgements follow their requests.
    using namespace reg::gpu;
    const auto ack = [this](uint32_t request, uint32_t acknowledge) {
      gpu.define(uint64_t{request} * 4).on_write([this, acknowledge](uint64_t v) { if (halt_answers) gpu.poke(uint64_t{acknowledge} * 4, v); });
    };
    ack(kGbifHalt, kGbifHaltAck);
    ack(map.set().rbbm_gbif_halt, map.set().rbbm_gbif_halt_ack);
    ack(kVbifXinHaltCtrl0, kVbifXinHaltCtrl1);
    control = GmuControl{&map, &info, power, idle, &time, &channel, &queues, &oob, &rpmh, &interrupts, &lines};
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
  static uint64_t p(uint32_t r) { return uint64_t{r} * 4; }
  bool lines_quiesced(size_t from = 0) const {
    return lines.calls.size() >= from + 2 && lines.calls[from] == std::make_pair(GmuLine::Gmu, false) &&
           lines.calls[from + 1] == std::make_pair(GmuLine::Hfi, false);
  }
  // The read and write indices of every queue are 0.
  bool queues_reset() const {
    for (uint32_t q = 0; q < 3; ++q)
      if (hfi_memory[6 + q * 12 + 10] != 0 || hfi_memory[6 + q * 12 + 11] != 0) return false;
    return true;
  }
};

void test_wait_for_idle() {
  using namespace reg::gmu;
  {
    World w(0x43050a01);   // ACTIVE: RPMH_POWER_STATE 0 is the level
    CHECK(wait_for_idle(w.map, w.info, w.power, IdleLevel::Active, w.time));
  }
  {
    World w(0x43051401, IdleLevel::Ifpc);   // IFPC needs state 3 and GX off
    w.gmu.poke(w.g(w.map.set().rpmh_power_state), 3);
    uint64_t before = w.time.total_delay_us();
    CHECK(!wait_for_idle(w.map, w.info, w.power, IdleLevel::Ifpc, w.time));   // GX still on
    CHECK(w.time.total_delay_us() - before >= kIdleWaitUs && w.time.total_delay_us() - before < kIdleWaitUs + 2 * kIdlePollUs);
    w.time.at(500, [&] { w.gmu.poke(w.g(w.map.set().gx_status), 0x3); });   // GX goes off half a millisecond later
    before = w.time.total_delay_us();
    CHECK(wait_for_idle(w.map, w.info, w.power, IdleLevel::Ifpc, w.time));
    CHECK(w.time.total_delay_us() - before >= 500 && w.time.total_delay_us() - before < 520);
  }
}

void test_forced_off_a740() {
  using namespace reg::gmu;
  World w(0x43050a01);
  w.gmu.poke(w.g(w.map.set().keepalive), 1);
  w.hfi_memory[6 + 10] = 5;   // a stale command-queue read index
  const ForcedOffReport report = forced_off(w.control);
  CHECK(report.tcs == RpmhStatus::Ok && report.halt.result == HaltResult::Ok && report.rsc == RpmhStatus::Ok && report.sptprac_disabled);
  CHECK(report.reset_asserted);
  CHECK(w.queues_reset() && w.lines_quiesced());
  CHECK(w.gmu.wrote_in_order({{w.g(w.map.set().keepalive), 0}, {w.g(kGmuAoHostInterruptMask), 0xffffffff},
                              {w.g(kGmuGmu2hostIntrMask), 0xffffffff}, {w.g(w.map.set().cx_falnext_intf), 1},
                              {w.g(kGmuAhbFenceStatusClr), 7}, {w.g(kGmuAoAhbFenceCtrl), 0}, {w.g(kGmuCm3Sysreset), 1},
                              {w.g(kGmuRsccControlReq), 1}, {w.g(kGmuRsccControlReq), 0}}));
  // Every one of the ten TCS status registers (4 dwords higher on the A740) was read.
  for (uint32_t reg : tcs_registers(w.info)) CHECK(w.rscc.read_count(uint64_t{reg} * 4) >= 1);
  CHECK(has_extended_rscc_tcs(w.info) && tcs_registers(w.info).size() == 10);
  // Bus halt with GX, then the software reset held.
  using namespace reg::gpu;
  CHECK(w.gpu.wrote_in_order({{W(w.map.set().rbbm_gbif_halt), 1}, {W(kGbifHalt), 1}, {W(kGbifHalt), 2}, {W(kGbifHalt), 0},
                              {W(w.map.set().rbbm_sw_reset_cmd), 1}}));
  CHECK(w.firmware.rsc_sleeps == 1 && w.rpmh.asleep());
}

void test_forced_off_everything_times_out() {
  using namespace reg::gmu;
  World w(0x06030001);   // A630: legacy, SPTPRAC host-owned, VBIF, four TCSs
  w.firmware.busy_tcs = {reg::rscc::kRsccTcs1Drv0Status, reg::rscc::kRsccTcs3Drv0Status};
  w.firmware.rsc_answers = false;
  w.halt_answers = false;
  const uint64_t before = w.time.total_delay_us();
  const ForcedOffReport report = forced_off(w.control);
  CHECK(report.tcs == RpmhStatus::Timeout && report.first_busy_tcs == 1);
  CHECK(report.halt.result == HaltResult::Timeout && report.halt.register_offset == reg::gpu::kVbifXinHaltCtrl1);
  CHECK(report.rsc == RpmhStatus::Timeout && !report.sptprac_disabled);
  CHECK(report.reset_asserted);
  // Every wait ran to its end: SPTPRAC 10 ms, TCS1 10 ms, TCS3 1 ms, the VBIF halt 100 ms, the RSC stop 10 ms.
  const uint64_t waited = w.time.total_delay_us() - before;
  CHECK(waited >= 10'000 + 10'000 + 1'000 + 100'000 + 10'000 && waited < 133'000);
  // The core was halted and the fence opened even so.
  CHECK(w.gmu.writes_to(w.g(kGmuCm3Sysreset)) == std::vector<uint64_t>{1});
  CHECK(w.gmu.writes_to(w.g(kGmuAoAhbFenceCtrl)) == std::vector<uint64_t>{0});
  // SPTPRAC disabled through the GDSC follow bit; no GEMNoC workaround on the A630.
  CHECK(w.gmu.writes_to(w.g(kGmuGxSptpracPowerControl)) == std::vector<uint64_t>{kSptpracPowerOff});
  CHECK(w.gmu.writes_to(w.g(w.map.set().cx_falnext_intf)).empty());
  // The A610 has no software reset; A8xx neither.
  World a830(0x44050001);
  CHECK(!forced_off(a830.control).reset_asserted);
}

void test_slumber_v2_orderly() {
  using namespace reg::gmu;
  World w(0x43050a01);
  w.gmu.poke(w.g(kGpuGmuAoGpuCxBusyStatus), 1u << 30);   // busy until the firmware takes PREPARE_SLUMBER
  w.gmu.poke(w.g(w.map.set().power_counter_enable), 1);
  const SlumberReport report = slumber(w.control, {});
  CHECK(report.ok() && !report.forced && report.hfi == HfiResult::Ok && report.rsc == RpmhStatus::Ok);
  CHECK(w.firmware.received.size() == 1 && w.firmware.received[0].id == kHfiPrepareSlumber);
  CHECK(w.firmware.received[0].payload == std::vector<uint32_t>({0, 0}));
  CHECK(w.firmware.slumbers == 1 && w.firmware.held_requests.empty() && w.firmware.violations.empty());
  CHECK(w.gmu.wrote_in_order({{w.g(w.map.set().power_counter_enable), 0}, {w.g(kGmuHost2gmuIntrSet), 1}, {w.g(kGmuAoAhbFenceCtrl), 0},
                              {w.g(w.map.set().cx_falnext_intf), 1}, {w.g(kGmuAoHostInterruptMask), 0xffffffff},
                              {w.g(kGmuGmu2hostIntrMask), 0xffffffff}, {w.g(kGmuCm3Sysreset), 1}, {w.g(kGmuRsccControlReq), 1},
                              {w.g(kGmuRsccControlReq), 0}}));
  // Bus halt without GX; no software reset on the orderly path.
  using namespace reg::gpu;
  CHECK(w.gpu.writes_to(W(w.map.set().rbbm_gbif_halt)).empty());
  CHECK(w.gpu.wrote_in_order({{W(kGbifHalt), 1}, {W(kGbifHalt), 2}, {W(kGbifHalt), 0}}));
  CHECK(w.gpu.writes_to(W(w.map.set().rbbm_sw_reset_cmd)).empty());
  CHECK(w.queues_reset() && w.lines_quiesced() && w.rpmh.asleep());
  // The keepalive is the forced-off path's: not written here.
  CHECK(w.gmu.writes_to(w.g(w.map.set().keepalive)).empty());
}

void test_slumber_v2_details() {
  using namespace reg::gmu;
  {
    // A GPU that was never initialized: one GPU OOB set and clear before anything else; the perf-counter request released and forgotten.
    World w(0x43050a01);
    CHECK(w.oob.acquire_perf_counter() == OobStatus::Ok && w.oob.acquire_perf_counter() == OobStatus::Ok);
    w.firmware.oob_log.clear();
    SlumberInput input;
    input.gpu_initialized = false;
    const SlumberReport report = slumber(w.control, input);
    CHECK(report.ok() && report.perf_counter_released && w.oob.perf_counter_holders() == 0);
    CHECK(w.firmware.oob_log == std::vector<uint32_t>({30, 31, 29}));   // GPU set, GPU clear, perf-counter clear (v2 bits)
    CHECK(w.firmware.held_requests.empty());
  }
  {
    // GPU hang: the bus halt includes GX.
    World w(0x43050a01);
    SlumberInput input;
    input.gpu_hung = true;
    CHECK(slumber(w.control, input).ok());
    CHECK(w.gpu.writes_to(W(w.map.set().rbbm_gbif_halt)) == std::vector<uint64_t>({1}));
  }
  {
    // GMU hang: forced off directly, no HFI traffic.
    World w(0x43050a01);
    SlumberInput input;
    input.gmu_hung = true;
    const SlumberReport report = slumber(w.control, input);
    CHECK(report.failed == SlumberStep::GmuHung && report.forced && w.firmware.received.empty());
    CHECK(w.gmu.writes_to(w.g(w.map.set().keepalive)) == std::vector<uint64_t>({0}));
  }
  {
    // A wrapper chip and an incomplete control are refused without a register access.
    World w(0x43050a01);
    GmuControl control = w.control;
    control.lines = nullptr;
    CHECK(slumber(control, {}).failed == SlumberStep::Input && w.gmu.write_count() == 0);
    control = w.control;
    control.power = PowerControl::Wrapper;
    CHECK(slumber(control, {}).failed == SlumberStep::Input);
    control = w.control;
    control.hfi = nullptr;
    CHECK(slumber(control, {}).failed == SlumberStep::Input);
  }
}

void test_slumber_failures_go_forced_off() {
  using namespace reg::gmu;
  const auto forced = [](World& w, const SlumberReport& report, SlumberStep step) {
    return report.failed == step && report.forced && !report.ok() && w.firmware.rsc_sleeps == 1 &&
           w.gmu.writes_to(w.g(w.map.set().keepalive)) == std::vector<uint64_t>({0}) &&
           w.gmu.writes_to(w.g(kGmuAhbFenceStatusClr)) == std::vector<uint64_t>({7});
  };
  {
    World w(0x43050a01);
    w.firmware.oob_ignored = {30};
    SlumberInput input;
    input.gpu_initialized = false;
    const SlumberReport report = slumber(w.control, input);
    CHECK(forced(w, report, SlumberStep::DummyOob) && report.oob == OobStatus::Timeout && w.firmware.received.empty());
  }
  {
    World w(0x43051401, IdleLevel::Ifpc);   // never reaches IFPC
    const SlumberReport report = slumber(w.control, {});
    CHECK(forced(w, report, SlumberStep::IdleWait) && w.firmware.received.empty());
  }
  {
    World w(0x43050a01);
    w.halt_answers = false;
    const SlumberReport report = slumber(w.control, {});
    CHECK(forced(w, report, SlumberStep::BusHalt) && report.halt.register_offset == reg::gpu::kGbifHaltAck);
    CHECK(w.firmware.received.empty());
  }
  {
    World w(0x43050a01);
    w.firmware.answers[kHfiPrepareSlumber].error = 1;
    const SlumberReport report = slumber(w.control, {});
    CHECK(forced(w, report, SlumberStep::Notify) && report.hfi == HfiResult::Rejected);
  }
  {
    World w(0x43050a01);
    w.gmu.poke(w.g(kGpuGmuAoGpuCxBusyStatus), 1u << 30);
    w.gmu.poke(w.g(kGpuGmuAoGpuCxBusyStatus2), 0xabcd);
    w.firmware.stays_busy = true;
    const uint64_t before = w.time.total_delay_us();
    const SlumberReport report = slumber(w.control, {});
    CHECK(forced(w, report, SlumberStep::CxBusy) && report.cx_busy_status2 == 0xabcd);
    CHECK(w.time.total_delay_us() - before >= kCxBusyTimeoutUs);
    // The orderly CM3 halt of step 6 did not run before forced off; forced off halted the core once.
    CHECK(w.gmu.writes_to(w.g(kGmuCm3Sysreset)) == std::vector<uint64_t>({1}));
  }
}

void test_slumber_legacy() {
  using namespace reg::gmu;
  {
    World w(0x06030001);   // A630 at ACTIVE: SPTPRAC off, BOOT_SLUMBER handshake, power state 0xf
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA6xx), 0x4);   // SPTPRAC reports off at once
    const SlumberReport report = slumber(w.control, {});
    CHECK(report.ok() && report.sptprac_disabled && report.power_state == 0xf);
    CHECK(w.gmu.wrote_in_order({{w.g(w.map.set().power_counter_enable), 0}, {w.g(kGmuGxSptpracPowerControl), kSptpracPowerOff},
                                {w.g(kGmuBootSlumberOption), 1}, {w.g(kGmuHost2gmuIntrSet), 1u << 22}, {w.g(kGmuHost2gmuIntrSet), 1u << 30},
                                {w.g(kGmuAoAhbFenceCtrl), 0}, {w.g(kGmuCm3Sysreset), 1}}));
    CHECK(w.firmware.received.empty());   // no HFI on the legacy slumber
    // VBIF halt on the A630.
    CHECK(w.gpu.wrote_in_order({{W(reg::gpu::kVbifXinHaltCtrl0), 0xf}, {W(reg::gpu::kVbifXinHaltCtrl0), 0}}));
  }
  {
    World w(0x06030001);
    w.firmware.oob_ignored = {22};
    const SlumberReport report = slumber(w.control, {});
    CHECK(report.failed == SlumberStep::Notify && report.oob == OobStatus::Timeout && report.forced);
  }
  {
    World w(0x06030001);   // the handshake is answered but the power state stays wrong
    w.gmu.define(w.g(w.map.set().rpmh_power_state)).on_read([](uint64_t) -> uint64_t { return 0; });
    const SlumberReport report = slumber(w.control, {});
    CHECK(report.failed == SlumberStep::Notify && report.power_state == 0 && report.forced);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------ DCVS

struct DcvsWorld {
  World w;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  driver::PlatformDevice gpu_device;
  FrequencyTable table;
  BandwidthLevels levels;
  AdrenoGmuDcvs dcvs;

  explicit DcvsWorld(uint32_t id, bool with_resources = true) : w(id) {
    (void)gpu_device.name.assign("gpu@3d00000");
    driver::PlatformReference path;
    path.kind = driver::PlatformReferenceKind::Interconnect;
    (void)path.name.assign("gfx-mem");
    gpu_device.references[gpu_device.reference_count++] = path;
    table.count = 4;
    table.entry[1] = {300'000'000, 0, 2'000'000, 0, 0};
    table.entry[2] = {500'000'000, 0, 6'000'000, 0, 0};
    table.entry[3] = {800'000'000, 0, 12'000'000, 0, 0};
    build_bandwidth_levels(table, &levels);
    AdrenoGmuDcvs::Setup setup{&w.info, w.power, &table, &levels, &w.map, &w.channel, &w.oob,
                               with_resources ? &resources : nullptr, &gpu_device, "gfx-mem"};
    dcvs.bind(setup);
  }
};

void test_dcvs_v2() {
  {
    // A740 lists BCMs: the GMU votes bandwidth, GX_BW_PERF_VOTE carries the bandwidth index and no host vote is made.
    DcvsWorld d(0x43050a01);
    CHECK(d.dcvs.gmu_scales_bandwidth() && d.dcvs.perf_index() == 3);
    CHECK(d.dcvs.set_frequency(500'000'000, false) == DcvsStatus::Ok && d.dcvs.perf_index() == 2);
    CHECK(d.w.firmware.received.size() == 1 && d.w.firmware.received[0].id == kHfiGxBwPerfVote);
    CHECK(d.w.firmware.received[0].payload == std::vector<uint32_t>({kAckTypeBlocking, 2, 2}));
    CHECK(d.log.size() == 0);
    // The same frequency again: nothing sent.
    CHECK(d.dcvs.set_frequency(500'000'000, false) == DcvsStatus::Unchanged && d.w.firmware.received.size() == 1);
    // A frequency not in the table: the last level.
    CHECK(d.dcvs.set_frequency(123, false) == DcvsStatus::Ok && d.dcvs.perf_index() == 3);
    CHECK(d.w.firmware.received.back().payload == std::vector<uint32_t>({kAckTypeBlocking, 3, 3}));
    // Suspended: remembered, sent at resume (with the last frequency forgotten, so it is sent even though it did not change).
    CHECK(d.dcvs.set_frequency(300'000'000, true) == DcvsStatus::Deferred && d.w.firmware.received.size() == 2);
    CHECK(d.dcvs.restore_after_resume() == DcvsStatus::Ok && d.w.firmware.received.size() == 3);
    CHECK(d.w.firmware.received.back().payload == std::vector<uint32_t>({kAckTypeBlocking, 1, 1}));
    CHECK(d.dcvs.restore_after_resume() == DcvsStatus::Ok && d.w.firmware.received.size() == 4);
    // An unacknowledged vote fails, and the next call with the same frequency tries again.
    d.w.firmware.answers[kHfiGxBwPerfVote].error = 2;
    CHECK(d.dcvs.set_frequency(800'000'000, false) == DcvsStatus::HfiFailed);
    d.w.firmware.answers.clear();
    CHECK(d.dcvs.set_frequency(800'000'000, false) == DcvsStatus::Ok);
  }
  {
    // A750: the AB vote at 25 % of the level's bandwidth relative to the maximum.
    DcvsWorld d(0x43051401);
    CHECK(d.dcvs.set_frequency(500'000'000, false) == DcvsStatus::Ok);
    const uint32_t ab = static_cast<uint32_t>(uint64_t{6'000'000} * 25 / 100 * 65534 / 12'000'000);
    CHECK(d.w.firmware.received[0].payload == std::vector<uint32_t>({kAckTypeBlocking, 2, (ab << 16) | (1u << 8) | 2}));
  }
  {
    // A chip without BCMs (A650): bandwidth index 0, so the host votes the level's peak (kilobytes to kilobits).
    DcvsWorld d(0x06050002);
    CHECK(!d.dcvs.gmu_scales_bandwidth());
    CHECK(d.dcvs.set_frequency(300'000'000, false) == DcvsStatus::Ok);
    CHECK(d.w.firmware.received[0].payload == std::vector<uint32_t>({kAckTypeBlocking, 1, 0}));
    CHECK(d.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 16000000"));
    d.resources.fail("set_bandwidth", "gfx-mem", driver::ResourceStatus::Failed);
    CHECK(d.dcvs.set_frequency(500'000'000, false) == DcvsStatus::BandwidthFailed);
    DcvsWorld none(0x06050002, false);
    CHECK(none.dcvs.set_frequency(300'000'000, false) == DcvsStatus::BandwidthFailed);
  }
  {
    AdrenoGmuDcvs empty;
    CHECK(empty.set_frequency(1, false) == DcvsStatus::NotReady && empty.restore_after_resume() == DcvsStatus::NotReady);
  }
}

void test_dcvs_legacy() {
  using namespace reg::gmu;
  DcvsWorld d(0x06030001);
  CHECK(d.dcvs.set_frequency(500'000'000, false) == DcvsStatus::Ok);
  CHECK(d.w.gmu.wrote_in_order({{d.w.g(kGmuDcvsAckOption), 0}, {d.w.g(kGmuDcvsPerfSetting), (3u << 28) | 2}, {d.w.g(kGmuDcvsBwSetting), 0xff},
                                {d.w.g(kGmuHost2gmuIntrSet), 1u << 23}, {d.w.g(kGmuHost2gmuIntrSet), 1u << 31}}));
  CHECK(d.w.firmware.dcvs_requests == 1 && d.w.firmware.held_requests.empty());
  CHECK(d.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 48000000"));
  d.w.firmware.dcvs_return = 1;
  CHECK(d.dcvs.set_frequency(300'000'000, false) == DcvsStatus::Refused);
  d.w.firmware.dcvs_return = 0;
  d.w.firmware.oob_ignored = {23};
  CHECK(d.dcvs.set_frequency(800'000'000, false) == DcvsStatus::OobFailed);
  CHECK(d.w.firmware.held_requests.empty());   // cleared even without the acknowledgement
}

}  // namespace

int main() {
  test_wait_for_idle();
  test_forced_off_a740();
  test_forced_off_everything_times_out();
  test_slumber_v2_orderly();
  test_slumber_v2_details();
  test_slumber_failures_go_forced_off();
  test_slumber_legacy();
  test_dcvs_v2();
  test_dcvs_legacy();
  if (g_failed) {
    printf("AdrenoGmuSlumberTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuSlumberTest: all passed\n");
  return 0;
}
